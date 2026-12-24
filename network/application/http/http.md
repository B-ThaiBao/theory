# HTTP (Hypertext Transfer Protocol)

> Đọc sau [tcp.md](../../transport/tcp/tcp.md) và [connection.md](../../transport/tcp/connection/connection.md), vì HTTP/1.1 và HTTP/2 chạy trên một kết nối TCP. [tls.md](../tls/tls.md) cần cho `https` và ALPN, còn [dns.md](../dns/dns.md) cho bước đổi tên thành địa chỉ. Các lab dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Note này nói về phần chung của mọi phiên bản HTTP: kiến trúc, thông điệp, phương thức, status, nội dung, request có điều kiện, request theo khoảng, và cách hai bên chọn phiên bản. Cách đóng khung của từng phiên bản nằm ở các note riêng:
>
> 1. [1.1.md](version/1.1/1.1.md): dòng đầu, field trên dây, độ dài body, chunked và việc giữ kết nối.
> 2. [2.md](version/2/2.md): frame, stream và flow control. Nén header HPACK nằm ở [hpack.md](version/2/hpack/hpack.md).
> 3. `network/application/http/version/3/`: HTTP trên QUIC, viết sau note `network/transport/quic/`.
>
> Điều đáng ngạc nhiên nhất: RFC 9110 khuyên client không tự gửi lại POST, vậy mà curl 7.81 và Chrome 159 đều làm vậy. Khi kết nối đang dùng lại bị đóng trước byte đầu của response, cả hai gửi lại POST, và server áp dụng cùng một đơn hàng hai lần (mục 4.3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, CPU Intel Core Ultra 7 165H, nginx 1.30.9, curl 7.81.0 với nghttp2 1.43.0, OpenSSL 3.0.2, zlib 1.2.11, Chrome 159, Python 3.10 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> HTTP là giao thức request và response. Client gửi một request gồm phương thức, target URI, các field và có thể có content. Server trả một response gồm mã status, các field và có thể có content. Ngữ nghĩa đó được định nghĩa một lần ở RFC 9110 và giống nhau ở mọi phiên bản. HTTP/1.1, HTTP/2 và HTTP/3 chỉ khác nhau ở cách đóng khung thông điệp trên dây và cách dùng kết nối.

- **Là gì**: giao thức tầng ứng dụng để lấy và thay đổi tài nguyên, mỗi tài nguyên được chỉ bằng một URI. Ngữ nghĩa nằm ở RFC 9110, còn cách đóng khung nằm ở RFC 9112 (HTTP/1.1), RFC 9113 (HTTP/2) và RFC 9114 (HTTP/3). HTTP chạy trên TCP, trên TLS cho `https`, hoặc trên QUIC.
- **Để làm gì**: trình duyệt tải trang và gọi API, ứng dụng di động nói chuyện với server, công cụ như curl tải file. Proxy, cache và CDN đứng giữa để chuyển tiếp hay lưu lại response. Vì mọi bên theo cùng một bộ quy tắc, những chương trình chưa từng biết nhau vẫn hiểu request và response của nhau.
- **Vì sao cần hiểu cơ chế bên trong**: nhiều lỗi khó hiểu đến từ HTTP, như một POST bị áp dụng hai lần, cache trả bản cũ, file tải tiếp bị hỏng hay trang chậm vì phải chờ kết nối. Mỗi lỗi bắt nguồn từ một quy tắc cụ thể của RFC, và từ cách client hay server thật thực hiện nó. Note này đặt từng quy tắc cạnh hành vi đo được của nginx, curl và Chrome.

## 2. Kiến trúc

### 2.1. Client, server và bên trung gian

HTTP là giao thức client/server chạy trên một kết nối tin cậy ([RFC 9110 mục 3.3](https://www.rfc-editor.org/rfc/rfc9110#section-3.3)). Client là chương trình mở kết nối để gửi request. Server là chương trình nhận kết nối và trả response. Hai vai này chỉ tính trên một kết nối: cùng một chương trình có thể là server ở kết nối này và là client ở kết nối khác.

HTTP không giữ trạng thái (stateless). Mỗi request được hiểu riêng, không phụ thuộc request trước nó hay kết nối chở nó. RFC 9110 mục 3.3 rút ra hệ quả: server "MUST NOT assume that two requests on the same connection are from the same user agent", trừ khi kết nối được bảo mật và chỉ dành cho client đó. Nhờ vậy một proxy được dùng chung một kết nối tới server cho request của nhiều người.

Các vai mà RFC 9110 đặt tên:

- **User agent** là chương trình khởi tạo request: trình duyệt, curl, app di động, script cập nhật firmware ([RFC 9110 mục 3.5](https://www.rfc-editor.org/rfc/rfc9110#section-3.5)).
- **Origin server** là chương trình có quyền tạo response chính thức (authoritative) cho một tài nguyên ([RFC 9110 mục 3.6](https://www.rfc-editor.org/rfc/rfc9110#section-3.6)).
- **Bên trung gian (intermediary)** đứng giữa hai bên trên ([RFC 9110 mục 3.7](https://www.rfc-editor.org/rfc/rfc9110#section-3.7)). Có ba loại. *Proxy* do client chọn, thường qua cấu hình, như proxy của văn phòng. *Gateway*, còn gọi là *reverse proxy*, đóng vai origin server với client nhưng chuyển request vào một server khác phía sau. *Tunnel* chỉ chuyển byte giữa hai kết nối, không đọc và không sửa thông điệp.
- **Cache** là kho lưu response cũ để trả cho request tương đương sau này ([RFC 9110 mục 3.8](https://www.rfc-editor.org/rfc/rfc9110#section-3.8)). Client, proxy hay gateway đều có thể có cache, trừ khi đang làm tunnel. Quy tắc cache nằm ở RFC 9111 và sẽ có note riêng ở `network/application/http/cache/`.

RFC 9110 mục 3.7 dùng hai cặp từ chỉ hướng. *Inbound* là hướng về phía origin server, *outbound* là hướng về phía user agent. *Upstream* và *downstream* đi theo dòng chảy của thông điệp: mọi thông điệp chảy từ upstream xuống downstream. Với request thì upstream là phía client, với response thì ngược lại.

Hình dưới đây là mạng lab của note này và vai của từng máy. Router của văn phòng làm NAT, tức là đổi địa chỉ IP nguồn, nhưng không đọc HTTP, nên nó không phải bên trung gian theo nghĩa của RFC 9110.

<p align="center">
  <img src="images/http_roles.svg" alt="Mạng lab: laptop, proxy văn phòng, router NAT, ISP và web server chạy nginx trước một ứng dụng">
</p>

### 2.2. URI và origin

Tài nguyên được gọi tên bằng URI. Hai scheme của HTTP có cùng cú pháp ([RFC 9110 mục 4.2.1](https://www.rfc-editor.org/rfc/rfc9110#section-4.2.1) và [mục 4.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-4.2.2)):

$$
\begin{aligned}
\texttt{http-URI} &= \texttt{"http" "://" authority path-abempty [ "?" query ]} \\
\texttt{https-URI} &= \texttt{"https" "://" authority path-abempty [ "?" query ]}
\end{aligned}
$$

Authority gồm host và port tùy chọn. Thiếu port thì `http` dùng TCP port 80, còn `https` dùng port 443. Với `https`, client phải bảo đảm request đi trên một kết nối đã được bảo mật (secured) trước khi gửi. "Secured" nghĩa là server đã được xác thực là đại diện cho authority đó, và dữ liệu được bảo vệ cả tính bí mật lẫn tính toàn vẹn. Trên thực tế đó là TLS ([tls.md](../tls/tls.md)).

**Origin** là bộ ba scheme, host và port, sau khi đổi scheme và host sang chữ thường và điền port mặc định ([RFC 9110 mục 4.3.1](https://www.rfc-editor.org/rfc/rfc9110#section-4.3.1)). Ví dụ của RFC: `https://Example.Com/happy.js` có origin `{ "https", "example.com", "443" }`. Hai origin khác nhau khi khác một trong ba thành phần. Vì vậy `http://www.example.net` và `https://www.example.net` là hai origin, dù cùng một máy phục vụ.

URI mà client muốn tác động gọi là *target URI*. Client bỏ phần fragment (sau `#`), vì fragment chỉ dùng ở phía client ([RFC 9110 mục 7.1](https://www.rfc-editor.org/rfc/rfc9110#section-7.1)). Phần còn lại không đi nguyên khối trong request. Vì lý do lịch sử, nó được tách làm hai: *request target* nằm trong dòng đầu của request, còn host và port nằm trong field `Host`. HTTP/1.1 có bốn dạng request target ([RFC 9112 mục 3.2](https://www.rfc-editor.org/rfc/rfc9112#section-3.2)):

<div align="center">

| Dạng | Ví dụ | Dùng khi |
|:---|:---|:---|
| origin-form | `GET /index.html?lang=en HTTP/1.1` | Gửi thẳng tới origin server, kèm `Host` |
| absolute-form | `GET http://www.example.net/ HTTP/1.1` | Gửi qua proxy |
| authority-form | `CONNECT www.example.net:443 HTTP/1.1` | Chỉ với CONNECT, để mở tunnel |
| asterisk-form | `OPTIONS * HTTP/1.1` | Chỉ với OPTIONS cho cả server |

</div>

HTTP/2 không có dòng đầu dạng chữ. Nó chở các thành phần này trong pseudo-header `:method`, `:scheme`, `:authority` và `:path`. Chi tiết nằm ở [2.md mục 4.3](version/2/2.md#43-headers-đầu-tiên), nơi note HTTP/2 giải mã HEADERS đầu tiên của curl.

Mục 2.5 và 2.6 dùng trước vài khái niệm mà mục 3 và mục 5 mới nói kỹ. Một request HTTP/1.1 gồm dòng đầu, các dòng field dạng `Name: value`, một dòng trống, rồi có thể có content. Response bắt đầu bằng mã trạng thái ba chữ số: 2xx là thành công, 3xx là chuyển hướng, 4xx là lỗi phía client, còn 5xx là lỗi phía server.

### 2.3. Môi trường lab

Mọi lab của note chạy trên mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, trong network namespace và không cần root. Laptop có địa chỉ 192.168.1.10. Router văn phòng NAT địa chỉ đó thành 203.0.113.2. Web server có địa chỉ 198.51.100.10. Link WAN trễ 10 ms mỗi chiều, nên RTT giữa laptop và web server là 20 ms. PKI giống [tls.md](../tls/tls.md) mục 3: Example Root CA ký Example Issuing CA 1, và CA này ký chứng chỉ cho `www.example.net` và `example.net`. Laptop phân giải hai tên đó qua `/etc/hosts` riêng của lab, không qua DNS.

Web server chạy nginx 1.30.9, bản stable mới nhất lúc viết. Script dưới đây tải mã nguồn nginx và PCRE2, in SHA-256 của hai file tải về, rồi build ra `./nginx` mà không cài vào hệ thống. Cấu hình bật HTTP/2, TLS trên OpenSSL 3.0.2 của hệ thống, các phương thức WebDAV và debug log.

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

Hai lệnh cuối cho thấy nginx dùng thư viện zlib 1.2.11 của hệ thống, thư viện nén gzip ở mục 6.

**Đường đi của một request trong nginx.** Nhiều lab sau giải thích kết quả bằng thứ tự mà nginx xử lý một request. Thứ tự đó có năm bước:

1. **Đọc request.** nginx đọc dòng request ([ngx_http_request.c dòng 1109](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1109)), rồi đọc từng dòng field tới dòng trống ([dòng 1395](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1395)).
2. **Chọn cấu hình.** nginx chọn block `server` theo `Host` ([dòng 2388](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2388)), rồi chọn block `location` theo đường dẫn ([ngx_http_core_module.c dòng 1417](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1417)).
3. **Chạy các phase.** Request đi qua một dãy phase, trong đó có rewrite, access và content ([ngx_http_core_module.c dòng 884](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L884)). Ở phase content, location có handler riêng như `proxy_pass` thì handler đó tạo response ([dòng 1280-1284](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1280-L1284)). Nếu không, nginx thử các handler theo thứ tự ngược với thứ tự đăng ký ([ngx_http.c dòng 551-556](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http.c#L551-L556)). Module đăng ký theo danh sách ở [auto/modules dòng 110-116](https://github.com/nginx/nginx/blob/release-1.30.9/auto/modules#L110-L116), nên thứ tự thử là index, autoindex, dav rồi static. Handler không nhận request thì trả `NGX_DECLINED`, và nginx thử handler kế tiếp ([ngx_http_core_module.c dòng 1289-1303](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1289-L1303)).
4. **Gửi header rồi body.** Handler đưa status và các field của response qua chuỗi header filter ([dòng 1870](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1870)), rồi đưa body qua chuỗi body filter ([dòng 1916](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1916)). Mỗi filter làm một việc, như nén gzip, cắt theo `Range` hay đổi response thành 304, rồi gọi filter kế tiếp.
5. **Thứ tự filter.** Lúc khởi động, mỗi filter tự đặt mình lên đầu chuỗi và giữ filter cũ làm filter kế tiếp, như filter gzip ([ngx_http_gzip_filter_module.c dòng 1130-1131](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L1130-L1131)). Filter đăng ký sau vì vậy chạy trước. Danh sách ở [auto/modules dòng 122-143](https://github.com/nginx/nginx/blob/release-1.30.9/auto/modules#L122-L143) xếp filter theo thứ tự đăng ký, nên filter đứng sau trong danh sách chạy trước. Ví dụ, filter not-modified đứng gần cuối danh sách, nên chạy trước filter range và filter gzip.

Mỗi lab nạp ba script dùng chung theo thứ tự. Script thứ nhất dựng mạng văn phòng. Script thứ hai thêm độ trễ WAN và PKI. Script thứ ba chạy nginx trên web server với phần cấu hình `server { ... }` mà lab đưa vào. Mã của chúng nằm ở lab đầu tiên dùng tới, mục 2.4. Request mà curl không gửi được, như request thiếu `Host` hay field sai cú pháp, được gửi bằng một chương trình Python nhỏ ở mục 2.5.

### 2.4. Một request từ đầu tới cuối

Lab dưới đây đo thời gian của một request ở từng pha. nginx phục vụ một trang 1123 byte trên port 80 và 443, chỉ bằng HTTP/1.1. curl trên laptop tải trang 5 lần qua HTTP trên kết nối mới, 5 lần qua HTTPS trên kết nối mới, và 5 lần làm request thứ hai trên một kết nối HTTPS vừa dùng. Mỗi lần là một process curl mới. curl ghi lúc mỗi bước xong, tính từ đầu lần tải. Script tính năm pha từ các mốc đó, rồi chương trình thống kê dùng chung in số lần chạy, trung vị (median) và khoảng min-max. Cả lab chạy trên một CPU (`taskset -c 2`). Lần tải HTTP đầu tiên được bắt ở laptop vào `arch.pcap`, bằng chương trình capture của [tls.md](../tls/tls.md) mục 3.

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

<details>
<summary>Code (stats.py)</summary>

```python
#!/usr/bin/env python3
# Summarize repeated runs. Reads one run per line, whitespace-separated
# numbers, with an optional first line of column names, and prints for each
# column the number of runs n, the median and the min-max, with as many
# decimals as the input has. For an even n the median is the mean of the two
# middle values.
#   python3 stats.py < runs.txt
import statistics
import sys


def is_number(word):
    try:
        float(word)
        return True
    except ValueError:
        return False


rows = [line.split() for line in sys.stdin if line.strip()]
names = ['col%d' % (i + 1) for i in range(len(rows[0]))]
if not all(is_number(w) for w in rows[0]):
    names = rows.pop(0)
width = max(len(n) for n in names)
print('%-*s %3s %8s  %s' % (width, 'column', 'n', 'median', 'min-max'))
for i, name in enumerate(names):
    words = [r[i] for r in rows]
    values = [float(w) for w in words]
    places = max(len(w.partition('.')[2]) for w in words)
    print('%-*s %3d %8.*f  %.*f-%.*f' % (width, name, len(values), places, statistics.median(values),
                                         places, min(values), places, max(values)))
```

</details>

<details>
<summary>Code (timing.sh)</summary>

```bash
#!/bin/bash
# Where the time of one HTTP request goes, on the office network with 20 ms
# of RTT between the laptop and the web server. nginx serves one page of
# www.example.net on port 80 (HTTP) and 443 (HTTPS, HTTP/1.1 only). curl on
# the laptop fetches it 5 times on a new connection over HTTP, 5 times on a
# new connection over HTTPS, and 5 times as the second request on an HTTPS
# connection it has just used. Times are in ms from the start of the
# transfer: first the curl timers of every run, then the median and min-max
# of each phase: lookup (name lookup), tcp (connect - lookup), tls
# (appconnect - connect), request (starttransfer - pretransfer: request out
# to first byte in) and body (total - starttransfer). One HTTP fetch is
# captured at the laptop into arch.pcap. Needs no root:
#   taskset -c 2 unshare --user --map-root-user --net --mount bash timing.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
cat > /run/www/index.html <<'EOF'
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Example Net - Network services for small offices</title>
<link rel="stylesheet" href="/css/site.css">
</head>
<body>
<header>
<h1>Example Net</h1>
<nav><a href="/">Home</a> <a href="/services/">Services</a> <a href="/support/">Support</a> <a href="/contact/">Contact</a></nav>
</header>
<main>
<h2>Network services for small offices</h2>
<p>We plan, install and run the network of offices with five to fifty
people: cabling, Wi-Fi, the router and firewall, and the link to the
internet. One contract covers the equipment, the monitoring and the
support.</p>
<h2>Support</h2>
<p>Our support desk answers from 8:00 to 18:00, Monday to Friday. Outside
these hours, call the emergency number in your contract.</p>
<ul>
<li><a href="/support/status/">Service status</a></li>
<li><a href="/support/guides/">Setup guides</a></li>
<li><a href="/support/ticket/">Open a ticket</a></li>
</ul>
</main>
<footer>
<p>Example Net Ltd. 100 Example Street, Example City.</p>
</footer>
</body>
</html>
EOF
web_start <<'EOF'
server {
    listen 80;
    listen 443 ssl;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    root /run/www;
}
EOF
echo "index.html: $(wc -c < /run/www/index.html) bytes"

fetch() { ip netns exec laptop curl -s --http1.1 --cacert /run/tls/root.pem -o /dev/null "$@"; }
./capture laptop:eth0 1000 arch.pcap & capture=$!
sleep 0.2
fetch http://www.example.net/
wait $capture

times='%{time_namelookup} %{time_connect} %{time_appconnect} %{time_pretransfer} %{time_starttransfer} %{time_total} %{num_connects} %{http_version}\n'
show() {                                      # show NAME: the runs of /run/runs.txt in ms, then the phases
    echo "== $1"
    awk 'BEGIN { print "run namelookup connect appconnect pretransfer starttransfer total num_connects http_version" }
        { printf "%d %.1f %.1f %.1f %.1f %.1f %.1f %d %s\n", NR, $1 * 1000, $2 * 1000, $3 * 1000, $4 * 1000, $5 * 1000, $6 * 1000, $7, $8 }' \
        /run/runs.txt | column -t
    awk 'BEGIN { print "lookup tcp tls request body" }
        { tls = 0; if ($3 > 0) tls = $3 - $2
          printf "%.1f %.1f %.1f %.1f %.1f\n", $1 * 1000, ($2 - $1) * 1000, tls * 1000, ($5 - $4) * 1000, ($6 - $5) * 1000 }' \
        /run/runs.txt | python3 stats.py
}
: > /run/runs.txt
for run in 1 2 3 4 5; do
    fetch http://www.example.net/ -w "$times" >> /run/runs.txt
    sleep 0.2
done
show 'http://, new connection'
: > /run/runs.txt
for run in 1 2 3 4 5; do
    fetch https://www.example.net/ -w "$times" >> /run/runs.txt
    sleep 0.2
done
show 'https://, new connection'
: > /run/runs.txt
for run in 1 2 3 4 5; do
    fetch https://www.example.net/ https://www.example.net/ -o /dev/null -w "$times" | sed -n 2p >> /run/runs.txt
    sleep 0.2
done
show 'https://, second request on the same connection'
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
taskset -c 2 unshare --user --map-root-user --net --mount bash timing.sh
# -> index.html: 1123 bytes
# -> == http://, new connection
# -> run  namelookup  connect  appconnect  pretransfer  starttransfer  total  num_connects  http_version
# -> 1    0.3         20.5     0.0         20.5         40.6           40.7   1             1.1
# -> 2    0.2         20.4     0.0         20.5         40.6           40.6   1             1.1
# -> 3    0.2         20.4     0.0         20.4         40.6           40.6   1             1.1
# -> 4    0.3         20.4     0.0         20.5         40.7           40.7   1             1.1
# -> 5    0.2         20.4     0.0         20.4         40.6           40.6   1             1.1
# -> column    n   median  min-max
# -> lookup    5      0.2  0.2-0.3
# -> tcp       5     20.2  20.2-20.2
# -> tls       5      0.0  0.0-0.0
# -> request   5     20.1  20.1-20.2
# -> body      5      0.1  0.0-0.1
# -> == https://, new connection
# -> run  namelookup  connect  appconnect  pretransfer  starttransfer  total  num_connects  http_version
# -> 1    0.1         20.3     46.7        46.7         67.0           67.1   1             1.1
# -> 2    0.3         20.5     46.4        46.4         66.9           67.0   1             1.1
# -> 3    0.3         20.4     46.1        46.1         66.6           66.6   1             1.1
# -> 4    0.3         20.4     45.9        45.9         66.2           66.2   1             1.1
# -> 5    0.3         20.4     46.2        46.2         66.4           66.4   1             1.1
# -> column    n   median  min-max
# -> lookup    5      0.3  0.1-0.3
# -> tcp       5     20.2  20.2-20.2
# -> tls       5     25.7  25.4-26.4
# -> request   5     20.3  20.2-20.6
# -> body      5      0.0  0.0-0.1
# -> == https://, second request on the same connection
# -> run  namelookup  connect  appconnect  pretransfer  starttransfer  total  num_connects  http_version
# -> 1    0.0         0.0      0.0         0.1          20.2           20.3   0             1.1
# -> 2    0.0         0.0      0.0         0.1          20.6           20.7   0             1.1
# -> 3    0.0         0.0      0.0         0.1          20.4           20.5   0             1.1
# -> 4    0.0         0.0      0.0         0.1          20.5           20.6   0             1.1
# -> 5    0.0         0.0      0.0         0.1          20.2           20.3   0             1.1
# -> column    n   median  min-max
# -> lookup    5      0.0  0.0-0.0
# -> tcp       5      0.0  0.0-0.0
# -> tls       5      0.0  0.0-0.0
# -> request   5     20.3  20.2-20.5
# -> body      5      0.1  0.0-0.1
```

</details>

Bảng dưới đây gom phần thống kê của Output. Mỗi ô là median và khoảng min-max của 5 lần chạy, đơn vị ms.

<div align="center">

| Pha | Cách tính từ mốc của curl | HTTP, kết nối mới | HTTPS, kết nối mới | HTTPS, kết nối dùng lại |
|:---|:---|---:|---:|---:|
| lookup | `namelookup` | 0.2 (0.2-0.3) | 0.3 (0.1-0.3) | 0.0 (0.0-0.0) |
| tcp | `connect` - `namelookup` | 20.2 (20.2-20.2) | 20.2 (20.2-20.2) | 0.0 (0.0-0.0) |
| tls | `appconnect` - `connect` | 0.0 (0.0-0.0) | 25.7 (25.4-26.4) | 0.0 (0.0-0.0) |
| request | `starttransfer` - `pretransfer` | 20.1 (20.1-20.2) | 20.3 (20.2-20.6) | 20.3 (20.2-20.5) |
| body | `total` - `starttransfer` | 0.1 (0.0-0.1) | 0.0 (0.0-0.1) | 0.1 (0.0-0.1) |

</div>

Mỗi pha khớp với một việc trên đường truyền:

- **lookup** dưới 0.5 ms vì tên được đọc từ `/etc/hosts`, không có gói DNS nào. Khi phải hỏi DNS, pha này dài thêm thời gian tra cứu ([dns.md](../dns/dns.md) mục 5).
- **tcp** là một RTT cho SYN và SYN-ACK ([connection.md](../../transport/tcp/connection/connection.md) mục 2). curl ghi mốc `connect` khi socket báo đã kết nối ([connect.c dòng 838-841](https://github.com/curl/curl/blob/curl-7_81_0/lib/connect.c#L838-L841)).
- **tls** là một RTT của handshake TLS 1.3, cộng 25.7 - 20 = 5.7 ms còn lại ngoài RTT (lệnh `python3` ở dưới). Lab của [tls.md](../tls/tls.md) mục 3 dùng cùng curl và cùng mạng, nhưng server là `openssl s_server`. Ở đó, curl mất 3.1 ms trước khi gửi ClientHello và 2.2 ms để xử lý thông điệp của server, còn server mất dưới 1 ms. Không có TLS thì curl không ghi mốc `appconnect` ([vtls.c dòng 362-365](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/vtls.c#L362-L365)), nên pha tls bằng 0.
- **request** là một RTT từ lúc gửi request tới byte đầu tiên của response. curl ghi mốc `starttransfer` khi đọc được byte đầu tiên đó ([transfer.c dòng 622-623](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L622-L623)).
- **body** gần 0 vì cả response nằm trong một segment, frame 6 của hình dưới đây. Segment đó chở 1362 byte payload, gồm 239 byte phần đầu và 1123 byte trang (Output ở mục 3.1).

Request thứ hai trên kết nối cũ chỉ còn pha request. Trường `num_connects` bằng 0 xác nhận curl không mở kết nối mới. Nó bỏ được trọn hai pha tcp (median 20.2 ms) và tls (median 25.7 ms). Lệnh dưới đây cộng hai median đó, và tính median của cột `total` cho kết nối HTTPS mới và kết nối dùng lại:

<details>
<summary>Output</summary>

```bash
python3 -c 'import statistics as s; print(round(20.2 + 25.7, 1), round(25.7 - 20, 1), s.median([67.1, 67.0, 66.6, 66.2, 66.4]), s.median([20.3, 20.7, 20.5, 20.6, 20.3]))'
# -> 45.9 5.7 66.6 20.5
```

</details>

Trong lab này, dùng lại kết nối HTTPS bớt được 45.9 ms, và một lần tải giảm từ median 66.6 ms xuống 20.5 ms. Cách mỗi phiên bản giữ và dùng chung kết nối nằm ở mục 9.4.

Hình dưới đây vẽ lại `arch.pcap` theo thời gian, mỗi mũi tên là một segment. Thời điểm ở phía laptop lấy từ capture. Thời điểm ở phía web server suy ra từ độ trễ 10 ms mỗi chiều của netem.

<p align="center">
  <img src="images/http_exchange.svg" alt="Một request HTTP/1.1 trên kết nối mới: bắt tay TCP, GET, response và đóng kết nối">
</p>

Ba chi tiết trong hình cần giải thích:

- Web server gửi một ACK thuần (frame 5) trước response (frame 6) 0.17 ms. GET là dữ liệu đầu tiên trên kết nối, và Linux bắt đầu phía nhận ở chế độ quickack ([tcp_input.c dòng 820-825](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L820-L825)). Kernel ACK ngay, trước khi nginx kịp đọc request và ghi response.
- Laptop đóng kết nối trước (frame 8), vì curl đóng socket khi thoát. nginx đọc được EOF và đóng phía của nó, nên FIN của web server tới laptop sau đúng một RTT (frame 9).
- Không có gói DNS nào trước SYN, khớp với pha lookup ở trên.

### 2.5. Chọn site theo Host

Request target ở dạng origin-form chỉ có đường dẫn, nên tên site đi trong field `Host`. Nhờ đó nhiều site dùng chung một địa chỉ IP và một port. Mỗi site là một *virtual host*, trong nginx là một block `server`. Các quy tắc liên quan:

- `Host` mang host và port của target URI ([RFC 9110 mục 7.2](https://www.rfc-editor.org/rfc/rfc9110#section-7.2)).
- [RFC 9112 mục 3.2](https://www.rfc-editor.org/rfc/rfc9112#section-3.2): "A client MUST send a Host header field ... in all HTTP/1.1 request messages." Server "MUST respond with a 400 (Bad Request)" cho request HTTP/1.1 thiếu `Host`, và cho mọi request có từ hai dòng `Host` trở lên hay có `Host` sai cú pháp.
- Request ở absolute-form thì origin server "MUST ignore the received Host header field (if any) and instead use the host information of the request-target" ([RFC 9112 mục 3.2.2](https://www.rfc-editor.org/rfc/rfc9112#section-3.2.2)).
- Với `https`, request "MUST be rejected unless it has been received over a connection that has been secured via a certificate valid for that target URI's origin" ([RFC 9110 mục 7.4](https://www.rfc-editor.org/rfc/rfc9110#section-7.4)). Mã từ chối là 421 (Misdirected Request), và client được thử lại trên một kết nối khác ([RFC 9110 mục 15.5.20](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.20)).

Lab dưới đây dựng hai site trên web server. `www.example.net` phục vụ trang. `example.net` chuyển mọi request sang `https://www.example.net` bằng 301. Mỗi ca đổi đúng một đầu vào của ca 1, tức `GET / HTTP/1.1` kèm `Host: www.example.net` trên port 80. Chương trình Python thứ nhất gửi nguyên văn các byte request đọc từ stdin trên một kết nối, rồi in response với `\r\n` hiện rõ. Script thứ hai chạy ba cấu hình nginx. Với mỗi ca, nó in dòng trạng thái, cách kết nối kết thúc, dòng access log và dòng error log của nginx. Trong access log, `server=` là block đã trả lời, còn `name=` là biến `$host` của nginx.

<details>
<summary>Code (raw.py)</summary>

```python
#!/usr/bin/env python3
# Send request bytes exactly as given and print every response that comes
# back, for the requests curl cannot make. The request bytes come from stdin
# and go out unchanged on one connection. Run it on the laptop:
#   printf 'GET / HTTP/1.1\r\nHost: www.example.net\r\n\r\n' |
#       ip netns exec laptop python3 raw.py www.example.net 80
# Options:
#   --tls SNI    TLS with this server name, trusting /run/tls/root.pem
#   --alpn LIST  ALPN protocols to offer, comma separated (with --tls)
#   --idle SEC   stop after SEC seconds without data (default 1)
#   --body N     print the first N bytes of each body (default 64)
#   --hex        print the received bytes as hex, without parsing them
# Each line of a response head is printed with its line end visible: \r\n
# for CRLF, \n alone for a bare LF. A tab shows as \t, a backslash as \\,
# other bytes outside printable ASCII as \xHH. A body is printed as its
# length and first bytes, with the same escapes. Every response
# on the connection is printed, 1xx ones included, in the order received.
# The last line tells how the connection ended.
import argparse
import re
import socket
import ssl
import sys


def show(data):
    out = []
    for b in data:
        if b == 0x0d:
            out.append('\\r')
        elif b == 0x0a:
            out.append('\\n')
        elif b == 0x09:
            out.append('\\t')
        elif b == 0x5c:
            out.append('\\\\')
        elif 0x20 <= b < 0x7f:
            out.append(chr(b))
        else:
            out.append('\\x%02x' % b)
    return ''.join(out)


class stream:
    def __init__(self, sock, idle):
        self.sock = sock
        self.idle = idle
        self.buf = b''
        self.end = None

    def more(self):                           # one more recv; False once the connection is done
        if self.end:
            return False
        try:
            data = self.sock.recv(65536)
        except socket.timeout:
            self.end = 'no data for %g s, connection still open' % self.idle
            return False
        except ConnectionResetError:
            self.end = 'connection reset by the server'
            return False
        except ssl.SSLEOFError:
            self.end = 'server closed the connection without close_notify'
            return False
        if not data:
            self.end = 'server closed the connection'
            return False
        self.buf += data
        return True

    def line(self):                           # up to and including the next \n, or what is left
        while b'\n' not in self.buf:
            if not self.more():
                break
        i = self.buf.find(b'\n')
        if i < 0:
            i = len(self.buf) - 1
        out = self.buf[:i + 1]
        self.buf = self.buf[i + 1:]
        return out

    def take(self, n):                        # n bytes, or fewer if the connection ends
        while len(self.buf) < n and self.more():
            pass
        out = self.buf[:n]
        self.buf = self.buf[n:]
        return out

    def rest(self):                           # everything until the connection ends
        while self.more():
            pass
        out = self.buf
        self.buf = b''
        return out


def hex_dump(data):
    for i in range(0, len(data), 16):
        row = data[i:i + 16]
        text = ''.join(chr(b) if 0x20 <= b < 0x7f else '.' for b in row)
        print('%04x  %-47s  %s' % (i, row.hex(' '), text))


def read_chunked(s):
    sizes = []
    body = b''
    while True:
        size_line = s.line()
        m = re.match(rb'([0-9a-fA-F]+)', size_line)
        if not m:
            print('bad chunk size line: ' + show(size_line))
            return sizes, body
        size = int(m.group(1), 16)
        sizes.append(size)
        if size == 0:
            break
        body += s.take(size)
        s.take(2)                             # the CRLF after the chunk data
    while True:                               # trailer section, ends with an empty line
        t = s.line()
        if t in (b'\r\n', b'\n', b''):
            break
        print('trailer: ' + show(t))
    return sizes, body


def main():
    p = argparse.ArgumentParser()
    p.add_argument('host')
    p.add_argument('port', type=int)
    p.add_argument('--tls', metavar='SNI')
    p.add_argument('--alpn')
    p.add_argument('--idle', type=float, default=1.0)
    p.add_argument('--body', type=int, default=64)
    p.add_argument('--hex', action='store_true')
    a = p.parse_args()
    request = sys.stdin.buffer.read()
    methods = re.findall(rb'^([A-Z]+) \S+ HTTP/', request, re.M)

    try:
        sock = socket.create_connection((a.host, a.port))
        if a.tls:
            ctx = ssl.create_default_context(cafile='/run/tls/root.pem')
            if a.alpn:
                ctx.set_alpn_protocols(a.alpn.split(','))
            sock = ctx.wrap_socket(sock, server_hostname=a.tls)
            print('tls: %s, alpn %s' % (sock.version(), sock.selected_alpn_protocol()))
    except OSError as e:                      # refused, reset, or a TLS error (ssl.SSLError)
        print('error: %s' % e)
        sys.exit(1)
    sock.sendall(request)
    sock.settimeout(a.idle)
    s = stream(sock, a.idle)

    if a.hex:
        hex_dump(s.rest())
        print('-- ' + s.end)
        return

    while s.buf or s.more():
        head = [s.line()]
        print(show(head[0]))
        while head[-1] not in (b'\r\n', b'\n', b''):
            head.append(s.line())             # header lines up to the empty line
            if head[-1]:
                print(show(head[-1]))
        m = re.match(rb'HTTP/\d\.\d (\d{3})', head[0])
        code = int(m.group(1)) if m else 0
        if code == 101:
            rest = s.rest()
            print('-- switched protocols, %d bytes after the head:' % len(rest))
            hex_dump(rest)
            break
        if 100 <= code < 200:
            continue
        fields = {}
        for h in head[1:]:
            name, colon, value = h.partition(b':')
            if colon:
                fields[name.strip().lower()] = value.strip()
        method = methods.pop(0) if methods else b'GET'
        if method == b'HEAD' or code in (204, 304):
            print('body: none (%s)' % ('HEAD' if method == b'HEAD' else code))
            continue
        if fields.get(b'transfer-encoding', b'').lower() == b'chunked':
            sizes, body = read_chunked(s)
            how = 'chunked, chunk sizes %s' % ' '.join(str(n) for n in sizes)
        elif re.fullmatch(rb'[0-9]+', fields.get(b'content-length', b'')):
            want = int(fields[b'content-length'])
            body = s.take(want)
            how = 'Content-Length %d' % want
        else:
            body = s.rest()
            how = 'until the connection ended'
        more = ''
        if len(body) > a.body:
            more = '...'
        print('body: %d bytes, %s: %s%s' % (len(body), how, show(body[:a.body]), more))
        if not m:
            break
    print('-- ' + (s.end or 'done'))


if __name__ == '__main__':
    main()
```

</details>

<details>
<summary>Code (vhost.sh)</summary>

```bash
#!/bin/bash
# How nginx picks the site of a request from Host. Two sites share the web
# server's address: www.example.net serves the page, and example.net
# redirects every request to https://www.example.net. Each case sends one
# request with raw.py and changes one input of the first case. It prints the
# status line (and Location), how the connection ended, the access log line
# (server= is the server block that answered) and any error log line. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash vhost.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
echo '<h1>Example Net</h1>' > /run/www/index.html
sites() {                                     # sites [EXTRA]: the two sites; EXTRA goes into example.net
    cat <<EOF
ssl_certificate /run/tls/chain.pem;
ssl_certificate_key /run/tls/www.key;
server {
    listen 80;
    listen 443 ssl;
    server_name www.example.net;
    root /run/www;
}
server {
    listen 80;
    listen 443 ssl;
    server_name example.net;
    ${1:-}
    return 301 https://www.example.net\$request_uri;
}
EOF
}
send() {                                      # send LABEL [RAW_OPTIONS] < REQUEST
    echo "== $1"
    shift
    errors=$(wc -l < /run/nginx/error.log)
    : > /run/nginx/access.log
    ip netns exec laptop python3 raw.py www.example.net "${@:-80}" --idle 0.3 | grep -E '^(HTTP/|Location:|-- )' || true
    for wait in $(seq 50); do                 # a lingering close logs when the laptop's FIN arrives
        [ -s /run/nginx/access.log ] && break
        sleep 0.02
    done
    sed 's/^/log: /' /run/nginx/access.log
    tail -n +$((errors + 1)) /run/nginx/error.log | grep -v 'keepalive connection' |
        sed -E 's/^[0-9/]+ [0-9:]+ \[([a-z]+)\] [0-9]+#[0-9]+: \*[0-9]+ /error: [\1] /' || true
}

web_start < <(sites)
printf 'GET / HTTP/1.1\r\nHost: www.example.net\r\n\r\n' | send '1 Host: www.example.net'
printf 'GET / HTTP/1.1\r\nHost: example.net\r\n\r\n' | send '2 Host: example.net'
printf 'GET / HTTP/1.1\r\nHost: 198.51.100.10\r\n\r\n' | send '3a Host: 198.51.100.10, no default_server'
printf 'GET / HTTP/1.1\r\n\r\n' | send '4 HTTP/1.1, no Host'
printf 'GET / HTTP/1.0\r\n\r\n' | send '5 HTTP/1.0, no Host'
printf 'GET / HTTP/1.1\r\nHost: www.example.net\r\nHost: example.net\r\n\r\n' | send '6 two Host lines'
printf 'GET / HTTP/1.1\r\nHost: www.example.net/admin\r\n\r\n' | send '7 Host: www.example.net/admin'
printf 'GET / HTTP/1.1\r\nHost: WWW.Example.NET.:8080\r\n\r\n' | send '8 Host: WWW.Example.NET.:8080'
printf 'GET http://example.net/ HTTP/1.1\r\nHost: www.example.net\r\n\r\n' | send '9 absolute-form http://example.net/'
printf 'GET / HTTP/1.1\r\nHost: example.net\r\n\r\n' |
    send '10a TLS, SNI www.example.net, Host: example.net' 443 --tls www.example.net --alpn http/1.1
web_stop

web_start < <(sites; echo 'server { listen 80 default_server; server_name _; return 444; }')
printf 'GET / HTTP/1.1\r\nHost: 198.51.100.10\r\n\r\n' | send '3b Host: 198.51.100.10, catch-all default_server'
web_stop

web_start < <(sites 'ssl_verify_client optional_no_ca;')
printf 'GET / HTTP/1.1\r\nHost: example.net\r\n\r\n' |
    send '10b as 10a, example.net with ssl_verify_client' 443 --tls www.example.net --alpn http/1.1
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash vhost.sh
# -> == 1 Host: www.example.net
# -> HTTP/1.1 200 OK\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 200 host="www.example.net" name=www.example.net server=www.example.net ua="-"
# -> == 2 Host: example.net
# -> HTTP/1.1 301 Moved Permanently\r\n
# -> Location: https://www.example.net/\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 301 host="example.net" name=example.net server=example.net ua="-"
# -> == 3a Host: 198.51.100.10, no default_server
# -> HTTP/1.1 200 OK\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 200 host="198.51.100.10" name=198.51.100.10 server=www.example.net ua="-"
# -> == 4 HTTP/1.1, no Host
# -> HTTP/1.1 400 Bad Request\r\n
# -> -- server closed the connection
# -> log: GET / 400 host="-" name=www.example.net server=www.example.net ua="-"
# -> error: [info] client sent HTTP/1.1 request without "Host" header while reading client request headers, client: 203.0.113.2, server: www.example.net, request: "GET / HTTP/1.1"
# -> == 5 HTTP/1.0, no Host
# -> HTTP/1.1 200 OK\r\n
# -> -- server closed the connection
# -> log: GET / 200 host="-" name=www.example.net server=www.example.net ua="-"
# -> == 6 two Host lines
# -> HTTP/1.1 400 Bad Request\r\n
# -> -- server closed the connection
# -> log: GET / 400 host="www.example.net" name=www.example.net server=www.example.net ua="-"
# -> error: [info] client sent duplicate host header: "Host: example.net", previous value: "Host: www.example.net" while reading client request headers, client: 203.0.113.2, server: www.example.net, request: "GET / HTTP/1.1", host: "www.example.net"
# -> == 7 Host: www.example.net/admin
# -> HTTP/1.1 400 Bad Request\r\n
# -> -- server closed the connection
# -> log: GET / 400 host="www.example.net/admin" name=www.example.net server=www.example.net ua="-"
# -> error: [info] client sent invalid host header while reading client request headers, client: 203.0.113.2, server: www.example.net, request: "GET / HTTP/1.1", host: "www.example.net/admin"
# -> == 8 Host: WWW.Example.NET.:8080
# -> HTTP/1.1 200 OK\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 200 host="WWW.Example.NET.:8080" name=www.example.net server=www.example.net ua="-"
# -> == 9 absolute-form http://example.net/
# -> HTTP/1.1 301 Moved Permanently\r\n
# -> Location: https://www.example.net/\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 301 host="www.example.net" name=example.net server=example.net ua="-"
# -> == 10a TLS, SNI www.example.net, Host: example.net
# -> HTTP/1.1 301 Moved Permanently\r\n
# -> Location: https://www.example.net/\r\n
# -> -- no data for 0.3 s, connection still open
# -> log: GET / 301 host="example.net" name=example.net server=example.net ua="-"
# -> == 3b Host: 198.51.100.10, catch-all default_server
# -> -- server closed the connection
# -> log: GET / 444 host="198.51.100.10" name=198.51.100.10 server=_ ua="-"
# -> == 10b as 10a, example.net with ssl_verify_client
# -> HTTP/1.1 421 Misdirected Request\r\n
# -> -- server closed the connection
# -> log: GET / 421 host="example.net" name=www.example.net server=www.example.net ua="-"
# -> error: [info] client attempted to request the server name different from the one that was negotiated while reading client request headers, client: 203.0.113.2, server: www.example.net, request: "GET / HTTP/1.1", host: "example.net"
```

</details>

<div align="center">

| Ca | Đầu vào khác ca 1 | Kết quả | Block trả lời |
|:---|:---|:---|:---|
| 1 | không | 200 | `www.example.net` |
| 2 | `Host: example.net` | 301, `Location: https://www.example.net/` | `example.net` |
| 3a | `Host: 198.51.100.10` | 200 | `www.example.net`, block mặc định |
| 3b | như 3a, thêm block `default_server` trả 444 | đóng kết nối, không có response | block `_` |
| 4 | HTTP/1.1 không có `Host` | 400 | `www.example.net` |
| 5 | HTTP/1.0 không có `Host` | 200, rồi đóng kết nối | `www.example.net` |
| 6 | hai dòng `Host` | 400 | `www.example.net` |
| 7 | `Host: www.example.net/admin` | 400 | `www.example.net` |
| 8 | `Host: WWW.Example.NET.:8080` | 200 | `www.example.net` |
| 9 | absolute-form `GET http://example.net/` | 301 | `example.net` |
| 10a | TLS, SNI `www.example.net`, `Host: example.net` | 301 | `example.net` |
| 10b | như 10a, `example.net` đòi chứng chỉ client | 421 | `www.example.net` |

</div>

Hình dưới đây là thứ tự nginx đi qua để chọn block cho một request. Mỗi nhánh lỗi có ca tương ứng trong bảng trên.

<p align="center">
  <img src="images/http_vhost.svg" alt="Cách nginx chọn block server: SNI, request target, Host, tra tên và block mặc định">
</p>

Từng bước trong hình, với dòng mã nguồn nginx 1.30.9:

1. **Block mặc định.** Khi kết nối mới tới, request dùng block mặc định của cặp địa chỉ và port ([ngx_http_request.c dòng 302-303](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L302-L303)). Đó là block đầu tiên có `listen` trên cặp đó ([ngx_http.c dòng 1441](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http.c#L1441)), trừ khi một block ghi `listen ... default_server` ([ngx_http.c dòng 1307-1317](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http.c#L1307-L1317)). Ca 3a rơi vào block đầu. Ca 3b thêm block `server { listen 80 default_server; server_name _; return 444; }`, và request rơi vào block đó. `_` chỉ là một tên không khớp host nào, nên block này chỉ nhận request không khớp block nào khác. Mã 444 chỉ có trong nginx: `return 444` đóng kết nối mà không gửi gì ([ngx_http_request.c dòng 2705-2708](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2705-L2708)).
2. **SNI.** Với TLS, tên trong SNI chọn block ngay lúc handshake, trước khi có request ([ngx_http_request.c dòng 959-966](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L959-L966)). Đây là lý do một site HTTPS cần SNI khi dùng chung địa chỉ ([tls.md](../tls/tls.md) mục 4).
3. **Absolute-form.** Host trong request target được kiểm rồi dùng để chọn block ([ngx_http_request.c dòng 1172-1197](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1172-L1197)). Field `Host` sau đó vẫn được kiểm cú pháp nhưng không chọn block nữa ([dòng 1897-1899](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1897-L1899)). Ca 9 vì vậy trả 301 của `example.net`.
4. **Field `Host`.** Dòng `Host` thứ hai bị từ chối ngay ([dòng 1868-1876](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1868-L1876)). Giá trị được kiểm từng ký tự ([dòng 2190-2384](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2190-L2384)). Chữ cái, chữ số, `-`, `.`, `_`, `~`, `%` và các sub-delim được nhận. Ký tự `/` thì không, nên ca 7 nhận 400. Bộ kiểm cũng đổi tên sang chữ thường, bỏ một dấu chấm ở cuối và cắt port. Ca 8 vì vậy tìm ra `www.example.net`, và port 8080 không đóng vai trò gì dù kết nối đi tới port 80.
5. **Tra tên.** Trên kết nối TLS, tên trong `Host` trùng tên SNI thì block giữ nguyên ([dòng 2403-2418](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2403-L2418)). Ngoài trường hợp đó, nginx tra tên trong bảng băm các tên chính xác, rồi tới tên có ký tự đại diện (wildcard), rồi tới regex ([dòng 2471-2552](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2471-L2552)). Không khớp tên nào thì request ở lại block hiện tại ([dòng 2455-2457](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2455-L2457)).
6. **Block khác block SNI.** Khi `Host` dẫn tới một block khác block mà SNI đã chọn, nginx kiểm block mới ([dòng 2434-2451](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2434-L2451)). Block mới đòi chứng chỉ client thì nginx trả 421, như ca 10b. Lý do là chứng chỉ client đã được kiểm theo cấu hình của block SNI lúc handshake, nên phục vụ block mới sẽ bỏ qua bước kiểm đó. Block mới không đòi chứng chỉ client thì nginx chuyển sang nó, như ca 10a. Chứng chỉ của lab có cả hai tên, nên ca 10a vẫn đúng RFC 9110 mục 7.4.
7. **Hết header section.** Request HTTP/1.1 không có `Host` bị từ chối ở bước này ([dòng 2005-2019](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2005-L2019)). Điều kiện là phiên bản lớn hơn 1.0, nên request HTTP/1.0 ở ca 5 được phục vụ bằng block mặc định.

Mọi request bị từ chối khi đang đọc các field đều làm nginx đóng kết nối, như các ca 4, 6, 7 và 10b. Cờ giữ kết nối (`r->keepalive`) chỉ được bật sau khi nhận hết header section ([ngx_http_core_module.c dòng 847-860](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L847-L860)). Ca 5 cũng bị đóng, vì request HTTP/1.0 không có `Connection: keep-alive`.

### 2.6. Proxy, gateway và tunnel

Mỗi loại bên trung gian sửa thông điệp theo một cách riêng. Hình dưới đây tóm tắt ba lab của mục này. Mỗi hàng là một loại, và chữ trên mũi tên là các dòng đầu của thông điệp đúng như bên nhận ghi lại.

<p align="center">
  <img src="images/http_intermediaries.svg" alt="Ba loại bên trung gian: forward proxy, tunnel CONNECT và gateway, với request trước và sau khi qua">
</p>

**Gateway.** Lab đầu đặt nginx trên web server làm gateway (`proxy_pass`) trước một ứng dụng ở `127.0.0.1:8080`. Ứng dụng là chương trình Python thứ nhất dưới đây: nó ghi lại từng dòng của request đúng như nhận được. Script thứ hai chạy hai cấu hình nginx. Cấu hình D (direct) chuyển request thẳng tới địa chỉ của ứng dụng, với mọi directive proxy để mặc định. Cấu hình K (keepalive) giống D, nhưng đặt địa chỉ đó trong một block `upstream`. Ca 1 là một GET thường. Ca 2 chỉ đổi các field laptop gửi. Ca 3 chỉ đổi response của ứng dụng. Ca 4 gửi hai request trên một kết nối của laptop. Trong Output, `sent` là request laptop gửi, `got` là response laptop nhận, `app` là những gì ứng dụng nhận.

<details>
<summary>Code (proxy_echo.py)</summary>

```python
#!/usr/bin/env python3
# The application server behind the gateway: a small HTTP/1.1 server that
# logs every request head exactly as it arrived, one line per field line,
# and answers 200 with a short body. Connections are numbered in the order
# they were accepted, requests in the order they came on each connection,
# so the log shows whether the gateway reused a connection. For a path that
# contains /hop it adds hop-by-hop fields to its response. Run it on the web
# server next to nginx:
#   ip netns exec web python3 proxy_echo.py 8080 >> /run/echo.log &
import socket
import sys
import threading

count = 0
lock = threading.Lock()


def log(text):
    with lock:
        print(text, flush=True)


def serve(conn, number):
    buf = b''
    served = 0
    while True:
        while b'\r\n\r\n' not in buf:
            data = conn.recv(65536)
            if not data:
                log('conn %d closed by the gateway after %d request(s)' % (number, served))
                conn.close()
                return
            buf += data
        head, buf = buf.split(b'\r\n\r\n', 1)
        lines = head.decode('latin-1').split('\r\n')
        served += 1
        out = ['conn %d req %d' % (number, served)] + ['  ' + x for x in lines]
        log('\n'.join(out))
        fields = {}
        for x in lines[1:]:
            name, _, value = x.partition(':')
            fields[name.strip().lower()] = value.strip()
        size = int(fields.get('content-length', '0'))
        while len(buf) < size:
            buf += conn.recv(65536)
        buf = buf[size:]
        body = b'hello from the app\n'
        extra = ''
        if '/hop' in lines[0]:
            extra = 'Connection: X-Backend-Hop\r\nX-Backend-Hop: 1\r\nKeep-Alive: timeout=5\r\n'
        conn.sendall(('HTTP/1.1 200 OK\r\nServer: proxy_echo\r\nContent-Type: text/plain\r\n'
                      'Content-Length: %d\r\n%s\r\n' % (len(body), extra)).encode() + body)
        if 'close' in fields.get('connection', '').lower():
            log('conn %d closed by the app after %d request(s)' % (number, served))
            conn.close()
            return


def main():
    global count
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', int(sys.argv[1])))
    s.listen(16)
    while True:
        conn, _ = s.accept()
        count += 1
        threading.Thread(target=serve, args=(conn, count), daemon=True).start()


main()
```

</details>

<details>
<summary>Code (proxy_gateway.sh)</summary>

```bash
#!/bin/bash
# nginx on the web server as a gateway (reverse proxy) in front of an
# application server on 127.0.0.1:8080 that logs each request head as it
# arrived. Each case prints the field lines the laptop sent (sent), the
# response lines the laptop got back (got) and the request the application
# received (app; conn = connection number in accept order, req = request
# number on that connection). Two nginx configurations:
#   D  proxy_pass to the address, nginx defaults     cases 1-4a
#   K  as D, through an upstream block               case 4b
# Needs no root:
#   unshare --user --map-root-user --net --mount bash proxy_gateway.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 proxy_echo.py 8080 >> /run/echo.log &
until ip netns exec web ss -Htln 'sport = :8080' | grep -q LISTEN; do sleep 0.05; done

app() {                                       # app: the application's log since the last call
    sleep 0.2                                 # the close of a connection is logged just after the response
    sed 's/^/app   /' /run/echo.log
    : > /run/echo.log                         # the application appends, so it writes from the new end
}
send() {                                      # send LABEL < REQUEST
    echo "== $1"
    cat > /run/req.txt
    tr -d '\r' < /run/req.txt | sed '/^$/d; s/^/sent  /'
    ip netns exec laptop python3 raw.py www.example.net 80 --idle 0.3 < /run/req.txt |
        grep -E '^(HTTP/|Server:|Connection:|Keep-Alive:|X-Backend-Hop:)' | sed 's/\\r\\n$//; s/^/got   /'
    app
}
crlf() { sed 's/$/\r/'; }                     # crlf < LINES: the request with CRLF line ends
twice() {                                     # twice LABEL: two GETs on one connection with curl
    echo "== $1"
    ip netns exec laptop curl -s -o /dev/null -o /dev/null -w 'got   %{http_code} num_connects=%{num_connects}\n' \
        http://www.example.net/1 http://www.example.net/2
}

web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    location / { proxy_pass http://127.0.0.1:8080; }
}
EOF
crlf <<'EOF' | send '1 D: plain GET'
GET /a?x=1 HTTP/1.1
Host: www.example.net
User-Agent: lab

EOF
crlf <<'EOF' | send '2 D: hop-by-hop fields from the laptop'
GET /a HTTP/1.1
Host: www.example.net
Connection: keep-alive, X-Trace
X-Trace: 1
Keep-Alive: timeout=5
TE: trailers
Upgrade: websocket
Proxy-Connection: keep-alive
X-End: 1

EOF
crlf <<'EOF' | send '3 D: hop-by-hop fields from the app'
GET /hop HTTP/1.1
Host: www.example.net

EOF
twice '4a D: two requests on one laptop connection'
app | grep -v -E '^app     (User-Agent|Accept):'
web_stop

WEB_LOG=debug web_start <<'EOF'
upstream app { server 127.0.0.1:8080; }
server {
    listen 80;
    server_name www.example.net;
    location / { proxy_pass http://app; }
}
EOF
twice '4b K: two requests on one laptop connection'
grep -o -E '(get|free) keepalive peer: .*' /run/nginx/error.log | sed -E 's/ [0-9A-F]+$//; s/^/debug /'
web_stop
app | grep -v -E '^app     (User-Agent|Accept):'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash proxy_gateway.sh
# -> == 1 D: plain GET
# -> sent  GET /a?x=1 HTTP/1.1
# -> sent  Host: www.example.net
# -> sent  User-Agent: lab
# -> got   HTTP/1.1 200 OK
# -> got   Server: nginx/1.30.9
# -> got   Connection: keep-alive
# -> app   conn 1 req 1
# -> app     GET /a?x=1 HTTP/1.1
# -> app     Host: 127.0.0.1:8080
# -> app     User-Agent: lab
# -> app   conn 1 closed by the gateway after 1 request(s)
# -> == 2 D: hop-by-hop fields from the laptop
# -> sent  GET /a HTTP/1.1
# -> sent  Host: www.example.net
# -> sent  Connection: keep-alive, X-Trace
# -> sent  X-Trace: 1
# -> sent  Keep-Alive: timeout=5
# -> sent  TE: trailers
# -> sent  Upgrade: websocket
# -> sent  Proxy-Connection: keep-alive
# -> sent  X-End: 1
# -> got   HTTP/1.1 200 OK
# -> got   Server: nginx/1.30.9
# -> got   Connection: keep-alive
# -> app   conn 2 req 1
# -> app     GET /a HTTP/1.1
# -> app     Host: 127.0.0.1:8080
# -> app     X-Trace: 1
# -> app     Proxy-Connection: keep-alive
# -> app     X-End: 1
# -> app   conn 2 closed by the gateway after 1 request(s)
# -> == 3 D: hop-by-hop fields from the app
# -> sent  GET /hop HTTP/1.1
# -> sent  Host: www.example.net
# -> got   HTTP/1.1 200 OK
# -> got   Server: nginx/1.30.9
# -> got   Connection: keep-alive
# -> got   X-Backend-Hop: 1
# -> app   conn 3 req 1
# -> app     GET /hop HTTP/1.1
# -> app     Host: 127.0.0.1:8080
# -> app   conn 3 closed by the gateway after 1 request(s)
# -> == 4a D: two requests on one laptop connection
# -> got   200 num_connects=1
# -> got   200 num_connects=0
# -> app   conn 4 req 1
# -> app     GET /1 HTTP/1.1
# -> app     Host: 127.0.0.1:8080
# -> app   conn 4 closed by the gateway after 1 request(s)
# -> app   conn 5 req 1
# -> app     GET /2 HTTP/1.1
# -> app     Host: 127.0.0.1:8080
# -> app   conn 5 closed by the gateway after 1 request(s)
# -> == 4b K: two requests on one laptop connection
# -> got   200 num_connects=1
# -> got   200 num_connects=0
# -> debug free keepalive peer: saving connection
# -> debug get keepalive peer: using connection
# -> debug free keepalive peer: saving connection
# -> app   conn 6 req 1
# -> app     GET /1 HTTP/1.1
# -> app     Host: app
# -> app   conn 6 req 2
# -> app     GET /2 HTTP/1.1
# -> app     Host: app
# -> app   conn 6 closed by the gateway after 2 request(s)
```

</details>

Kết quả của cấu hình D:

- **Host bị thay.** Ứng dụng nhận `Host: 127.0.0.1:8080`, không phải `www.example.net`. Bảng header mặc định của nginx đặt `Host` bằng địa chỉ trong `proxy_pass` ([ngx_http_proxy_module.c dòng 747-757](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L747-L757)). Ứng dụng phía sau vì vậy không biết laptop hỏi site nào, trừ khi cấu hình đặt lại `Host`.
- **HTTP/1.1 tới ứng dụng, không có `Connection`.** Đây là mặc định từ nginx 1.29.7 ([CHANGES dòng 338-340](https://github.com/nginx/nginx/blob/release-1.30.9/CHANGES#L338-L340)). Hướng dẫn cũ nói nginx gửi HTTP/1.0 kèm `Connection: close` tới backend chỉ đúng với các bản trước đó.
- **Field hop-by-hop.** Field `Connection` liệt kê các field chỉ dành cho kết nối hiện tại (hop-by-hop). [RFC 9110 mục 7.6.1](https://www.rfc-editor.org/rfc/rfc9110#section-7.6.1) bắt bên trung gian "MUST parse a received Connection header field before a message is forwarded" và xóa mọi field có tên trong đó. Ở ca 2, nginx xóa `Connection`, `Keep-Alive`, `TE` và `Upgrade`, vì chúng nằm trong bảng cố định của nó. Nhưng `X-Trace`, field mà laptop đã liệt kê trong `Connection`, vẫn tới ứng dụng. nginx không đọc các token trong `Connection` của client ([dòng 1462-1496](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L1462-L1496)). Chiều response cũng vậy: ở ca 3, `X-Backend-Hop` mà ứng dụng liệt kê trong `Connection` vẫn tới laptop. `Proxy-Connection` cũng lọt qua, dù RFC 9110 mục 7.6.1 xếp nó vào nhóm SHOULD xóa.
- **Không có Via.** [RFC 9110 mục 7.6.3](https://www.rfc-editor.org/rfc/rfc9110#section-7.6.3) viết: "An HTTP-to-HTTP gateway MUST send an appropriate Via header field in each inbound request message". nginx không gửi. Biến `$proxy_add_via` của nó chỉ là một chỗ để sẵn bị tắt bằng `#if 0` ([dòng 807-809](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L807-L809)).
- **Dùng lại kết nối tới ứng dụng.** Ở ca 4a, hai request của laptop đi trên một kết nối, nhưng ứng dụng thấy hai kết nối. `proxy_pass` tới một địa chỉ tạo upstream ngầm, và module keepalive bỏ qua upstream ngầm ([ngx_http_upstream_keepalive_module.c dòng 536-539](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_upstream_keepalive_module.c#L536-L539)). Ca 4b chỉ đổi sang block `upstream`, và hai request đi trên một kết nối. Debug log cho thấy kết nối được cất vào cache (`saving connection`) rồi lấy ra cho request sau (`using connection`).

Lab thứ hai dùng lại ứng dụng trên, với cấu hình chuyển tiếp hay gặp. `Host` lấy từ request. Địa chỉ client đi trong `X-Forwarded-For`, `X-Real-IP` và `Forwarded` của [RFC 7239](https://www.rfc-editor.org/rfc/rfc7239#section-4). Scheme đi trong `X-Forwarded-Proto`, và `Via` do cấu hình thêm vào. Ca 5 là request thường. Ca 6 chỉ đổi một điều: laptop tự gửi các field chuyển tiếp giả. Ca 7 chỉ đổi scheme sang HTTPS.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The gateway of proxy_gateway.sh with the usual forwarding configuration:
# Host from the request, the client address in X-Forwarded-For, X-Real-IP
# and Forwarded (RFC 7239), the scheme in X-Forwarded-Proto, and a Via
# entry. The laptop (192.168.1.10) reaches the web server through the
# office router, which NATs it to 203.0.113.2. Each case prints the field
# lines the laptop sent (sent), the status line it got (got) and the
# request the application received (app). Needs no root:
#   unshare --user --map-root-user --net --mount bash proxy_forwarded.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 proxy_echo.py 8080 >> /run/echo.log &
until ip netns exec web ss -Htln 'sport = :8080' | grep -q LISTEN; do sleep 0.05; done

send() {                                      # send LABEL [RAW_OPTIONS] < REQUEST
    echo "== $1"
    shift
    cat > /run/req.txt
    tr -d '\r' < /run/req.txt | sed '/^$/d; s/^/sent  /'
    ip netns exec laptop python3 raw.py www.example.net "${@:-80}" --idle 0.3 < /run/req.txt |
        grep -E '^(tls:|HTTP/)' | sed 's/\\r\\n$//; s/^/got   /'
    grep -v -E '^conn ' /run/echo.log | sed 's/^/app   /'
    : > /run/echo.log                         # the application appends, so it writes from the new end
}
crlf() { sed 's/$/\r/'; }                     # crlf < LINES: the request with CRLF line ends

web_start <<'EOF'
ssl_certificate /run/tls/chain.pem;
ssl_certificate_key /run/tls/www.key;
map $http_forwarded $fwd_prev { "" ""; default "$http_forwarded, "; }
map $http_via $via_prev { "" ""; default "$http_via, "; }
map $server_protocol $via_version { HTTP/1.0 1.0; HTTP/2.0 2; default 1.1; }
server {
    listen 80;
    listen 443 ssl;
    server_name www.example.net;
    location / {
        proxy_pass http://127.0.0.1:8080;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-Proto $scheme;
        proxy_set_header Forwarded "${fwd_prev}for=$remote_addr;proto=$scheme;host=$host";
        proxy_set_header Via "${via_prev}${via_version} www.example.net";
    }
}
EOF
crlf <<'EOF' | send '5 plain GET'
GET /a HTTP/1.1
Host: www.example.net

EOF
crlf <<'EOF' | send '6 the laptop sends its own forwarding fields'
GET /a HTTP/1.1
Host: www.example.net
X-Forwarded-For: 10.6.6.6
X-Real-IP: 10.6.6.6
Forwarded: for=10.6.6.6
Via: 1.1 fake-proxy

EOF
crlf <<'EOF' | send '7 plain GET over TLS' 443 --tls www.example.net --alpn http/1.1
GET /a HTTP/1.1
Host: www.example.net

EOF
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash proxy_forwarded.sh
# -> == 5 plain GET
# -> sent  GET /a HTTP/1.1
# -> sent  Host: www.example.net
# -> got   HTTP/1.1 200 OK
# -> app     GET /a HTTP/1.1
# -> app     Host: www.example.net
# -> app     X-Forwarded-For: 203.0.113.2
# -> app     X-Real-IP: 203.0.113.2
# -> app     X-Forwarded-Proto: http
# -> app     Forwarded: for=203.0.113.2;proto=http;host=www.example.net
# -> app     Via: 1.1 www.example.net
# -> == 6 the laptop sends its own forwarding fields
# -> sent  GET /a HTTP/1.1
# -> sent  Host: www.example.net
# -> sent  X-Forwarded-For: 10.6.6.6
# -> sent  X-Real-IP: 10.6.6.6
# -> sent  Forwarded: for=10.6.6.6
# -> sent  Via: 1.1 fake-proxy
# -> got   HTTP/1.1 200 OK
# -> app     GET /a HTTP/1.1
# -> app     Host: www.example.net
# -> app     X-Forwarded-For: 10.6.6.6, 203.0.113.2
# -> app     X-Real-IP: 203.0.113.2
# -> app     X-Forwarded-Proto: http
# -> app     Forwarded: for=10.6.6.6, for=203.0.113.2;proto=http;host=www.example.net
# -> app     Via: 1.1 fake-proxy, 1.1 www.example.net
# -> == 7 plain GET over TLS
# -> sent  GET /a HTTP/1.1
# -> sent  Host: www.example.net
# -> got   tls: TLSv1.3, alpn http/1.1
# -> got   HTTP/1.1 200 OK
# -> app     GET /a HTTP/1.1
# -> app     Host: www.example.net
# -> app     X-Forwarded-For: 203.0.113.2
# -> app     X-Real-IP: 203.0.113.2
# -> app     X-Forwarded-Proto: https
# -> app     Forwarded: for=203.0.113.2;proto=https;host=www.example.net
# -> app     Via: 1.1 www.example.net
```

</details>

Địa chỉ client trong `X-Real-IP`, `X-Forwarded-For` và `Forwarded` là 203.0.113.2, địa chỉ router đã NAT, không phải 192.168.1.10 của laptop. Ở ca 6, nginx giữ nguyên `10.6.6.6` mà laptop tự ghi trong `X-Forwarded-For`, và nối 203.0.113.2 vào bên phải ([dòng 2757-2800](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L2757-L2800)). `X-Real-IP` thì bị thay hẳn, vì nó là một field mà cấu hình đặt bằng `proxy_set_header`. Ứng dụng không phân biệt được một proxy thật phía trước với một dòng do client tự viết. [RFC 7239 mục 8.1](https://www.rfc-editor.org/rfc/rfc7239#section-8.1) nói rõ: "the chain of IP addresses listed before the request came to the proxy cannot be trusted". Chỉ tin được các phần tử bên phải do những proxy mình kiểm soát thêm vào. Ở ca 7, kết nối tới ứng dụng vẫn là HTTP thường, nên ứng dụng chỉ biết request gốc dùng HTTPS nhờ `X-Forwarded-Proto: https` và `proto=https`.

**Forward proxy và tunnel.** Lab thứ ba thêm một máy proxy 192.168.1.3 vào switch văn phòng. Nó chạy một forward proxy viết bằng Python trên port 3128, và curl chọn proxy này bằng `-x`. Ca a tải một URL `http://`. Ca b tải một URL `https://`, nên curl mở tunnel bằng CONNECT, và lab bắt các frame ở laptop. Ca c bật xác thực Basic trên proxy. Ca d gửi OPTIONS với `Max-Forwards` bằng 0 và 1. Chương trình Python thứ hai đếm lại byte của tunnel từ capture và tách các record TLS. Trong Output, `proxy` là log của proxy, `nginx` là access log, `check` và `pcap` là các phép tính lại.

<details>
<summary>Code (proxy_forward.py)</summary>

```python
#!/usr/bin/env python3
# The office's forward proxy: an HTTP/1.1 proxy that the client chooses.
# Each client connection carries one request, logged as it arrived:
#   absolute-form  GET http://host[:port]/path HTTP/1.1
#                  forwarded to the origin in origin-form, with a new Host
#                  from the target URI, the hop-by-hop fields removed, Via
#                  added, Max-Forwards decremented for OPTIONS and TRACE
#   authority-form CONNECT host:port HTTP/1.1
#                  a TCP connection to host:port, "200 Connection
#                  established", then a blind relay of bytes both ways;
#                  only the byte counts are logged
# With --auth USER:PASS every request needs Proxy-Authorization with Basic
# credentials, else the answer is 407 with a Basic challenge. Run it on the
# proxy host:
#   ip netns exec proxy python3 proxy_forward.py 3128 [--auth USER:PASS] >> /run/proxy.log &
import argparse
import base64
import socket
import threading
import urllib.parse

hop = {'connection', 'proxy-connection', 'keep-alive', 'te', 'transfer-encoding',
       'upgrade', 'proxy-authorization', 'proxy-authenticate', 'trailer'}
lock = threading.Lock()


def log(text):
    with lock:
        print('proxy: ' + text, flush=True)


def read_head(sock):
    buf = b''
    while b'\r\n\r\n' not in buf:
        data = sock.recv(65536)
        if not data:
            return None, b''
        buf += data
    head, rest = buf.split(b'\r\n\r\n', 1)
    return head.decode('latin-1').split('\r\n'), rest


def answer(conn, status, fields=''):
    conn.sendall(('HTTP/1.1 %s\r\n%sContent-Length: 0\r\nConnection: close\r\n\r\n'
                  % (status, fields)).encode())


def pump(src, dst, counts, key):
    while True:
        data = src.recv(65536)
        if not data:
            break
        counts[key] += len(data)
        dst.sendall(data)
    dst.shutdown(socket.SHUT_WR)


def tunnel(conn, target, rest):
    host, _, port = target.rpartition(':')
    server = socket.create_connection((host, int(port)))
    for x in (conn, server):                  # relay each read at once, without Nagle's wait for an ACK
        x.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    log('tunnel from %s to %s' % (server.getsockname()[0], target))
    conn.sendall(b'HTTP/1.1 200 Connection established\r\n\r\n')
    counts = {'up': 0, 'down': 0}
    if rest:
        counts['up'] += len(rest)
        server.sendall(rest)
    down = threading.Thread(target=pump, args=(server, conn, counts, 'down'))
    down.start()
    pump(conn, server, counts, 'up')
    down.join()
    server.close()
    log('tunnel %s closed: client to server %d bytes, server to client %d bytes'
        % (target, counts['up'], counts['down']))


def forward(conn, lines, rest, version):
    method, target, _ = lines[0].split(' ')
    url = urllib.parse.urlsplit(target)
    path = url.path or '/'
    if url.query:
        path += '?' + url.query
    listed = set()
    out = []
    via = ''
    for line in lines[1:]:
        name, _, value = line.partition(':')
        if name.lower() == 'connection':
            listed |= {x.strip().lower() for x in value.split(',')}
    for line in lines[1:]:
        name, _, value = line.partition(':')
        key = name.lower()
        value = value.strip()
        if key in hop or key in listed or key == 'host':
            continue
        if key == 'via':
            via = value + ', '
            continue
        if key == 'max-forwards' and method in ('OPTIONS', 'TRACE'):
            if int(value) == 0:
                log('Max-Forwards: 0, answered here')
                answer(conn, '200 OK', 'Allow: GET, HEAD, OPTIONS, CONNECT\r\n')
                return
            value = str(int(value) - 1)
        out.append('%s: %s' % (name, value))
    head = ['%s %s HTTP/1.1' % (method, path), 'Host: ' + url.netloc] + out
    head += ['Via: %s%s proxy' % (via, version), 'Connection: close']
    server = socket.create_connection((url.hostname, url.port or 80))
    log('forwarded from %s as: %s' % (server.getsockname()[0], head[0]))
    server.sendall(('\r\n'.join(head) + '\r\n\r\n').encode('latin-1') + rest)
    reply, body = read_head(server)
    log('response: ' + reply[0])
    keep = [x for x in reply if x.partition(':')[0].lower() not in hop]
    conn.sendall(('\r\n'.join(keep) + '\r\nVia: 1.1 proxy\r\nConnection: close\r\n\r\n')
                 .encode('latin-1') + body)
    while True:
        data = server.recv(65536)
        if not data:
            break
        conn.sendall(data)
    server.close()


def serve(conn, auth):
    lines, rest = read_head(conn)
    if lines is None:
        conn.close()
        return
    log(lines[0])
    for line in lines[1:]:
        log('  ' + line)
    method, target, version = lines[0].split(' ')
    if auth:
        given = ''
        for line in lines[1:]:
            name, _, value = line.partition(':')
            if name.lower() == 'proxy-authorization':
                given = value.strip()
        if given != 'Basic ' + base64.b64encode(auth.encode()).decode():
            log('407, no valid credentials')
            answer(conn, '407 Proxy Authentication Required', 'Proxy-Authenticate: Basic realm="office"\r\n')
            conn.close()
            return
    if method == 'CONNECT':
        tunnel(conn, target, rest)
    else:
        forward(conn, lines, rest, version.split('/')[1])
    conn.close()


def main():
    p = argparse.ArgumentParser()
    p.add_argument('port', type=int)
    p.add_argument('--auth', default='')
    a = p.parse_args()
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('0.0.0.0', a.port))
    s.listen(16)
    while True:
        conn, _ = s.accept()
        threading.Thread(target=serve, args=(conn, a.auth), daemon=True).start()


main()
```

</details>

<details>
<summary>Code (proxy_bytes.py)</summary>

```python
#!/usr/bin/env python3
# Recount, from a capture at the laptop, the bytes that went through the
# office proxy on port 3128: the TCP payload in each direction, split into
# the HTTP head (the CONNECT request, the 200 response) and the tunnel after
# it, and the TLS records the tunnel carried (type and length from each
# 5-byte record header, and their sum, which must equal the tunnel). Reads
# the pcap files of capture.cpp (ns timestamps, Ethernet).
#   python3 proxy_bytes.py proxy_connect.pcap
import struct
import sys

names = {20: 'change_cipher_spec', 21: 'alert', 22: 'handshake', 23: 'application_data'}


def streams(path):
    data = open(path, 'rb').read()
    pos = 24
    seen = {'up': {}, 'down': {}}
    while pos + 16 <= len(data):
        size = struct.unpack('<I', data[pos + 8:pos + 12])[0]
        frame = data[pos + 16:pos + 16 + size]
        pos += 16 + size
        if frame[12:14] != b'\x08\x00' or frame[23] != 6:
            continue
        ip = frame[14:]
        ihl = (ip[0] & 15) * 4
        total = struct.unpack('>H', ip[2:4])[0]
        tcp = ip[ihl:total]
        sport, dport, seq = struct.unpack('>HHI', tcp[:8])
        payload = tcp[(tcp[12] >> 4) * 4:]
        if payload and dport == 3128:
            seen['up'][seq] = payload
        elif payload and sport == 3128:
            seen['down'][seq] = payload
    return {k: b''.join(v[s] for s in sorted(v)) for k, v in seen.items()}


def records(data):
    out = []
    pos = 0
    while pos + 5 <= len(data):
        kind, length = data[pos], struct.unpack('>H', data[pos + 3:pos + 5])[0]
        out.append('%s %d' % (names.get(kind, str(kind)), length))
        pos += 5 + length
    return out, pos


for key, label in (('up', 'client to proxy'), ('down', 'proxy to client')):
    data = streams(sys.argv[1])[key]
    head = data.index(b'\r\n\r\n') + 4
    print('%s: %d bytes = head %d (%s) + tunnel %d'
          % (label, len(data), head, data[:data.index(b'\r\n')].decode(), len(data) - head))
    found, size = records(data[head:])
    print('  TLS records: %s; with their 5-byte headers %d bytes' % (', '.join(found), size))
```

</details>

<details>
<summary>Code (proxy_office.sh)</summary>

```bash
#!/bin/bash
# A forward proxy chosen by the client: the office's proxy host 192.168.1.3,
# on the office switch next to the laptop, runs proxy_forward.py on port
# 3128, and curl on the laptop uses it with -x. The web server runs nginx
# with one site on ports 80 and 443 and logs, for each request, the client
# address it saw, the request line and the fields a proxy may add or
# should consume. Each case prints the response heads curl got (curl), the
# proxy's log (proxy) and nginx's log line (nginx). Case b is captured at
# laptop:eth0 into proxy_connect.pcap, with the TLS secrets in
# proxy_connect.keys.
# Needs ./capture (capture.cpp) and no root:
#   unshare --user --map-root-user --net --mount bash proxy_office.sh
. ./office.sh
quiet proxy                                   # the proxy host, attached like the laptop
ip link add pproxy netns sw type veth peer name eth0 netns proxy
ip -n sw link set pproxy master br0 up
ip -n proxy link set eth0 address 02:00:00:00:00:03 up
ip -n proxy addr add 192.168.1.3/24 dev eth0
ip -n proxy route add default via 192.168.1.1
ip netns exec proxy sysctl -qw net.ipv4.ip_forward=0
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1                                       # veth links reach the stack up to 1 s late
. ./tlsnet.sh
. ./web.sh
ip netns exec proxy ping -c 1 -q 198.51.100.10 > /dev/null
ip netns exec laptop ping -c 1 -q 192.168.1.3 > /dev/null
echo '<h1>Example Net</h1>' > /run/www/index.html

web_start <<'EOF'
log_format seen 'from=$remote_addr "$request" $status host="$http_host" via="$http_via" proxy_auth="$http_proxy_authorization" max_forwards="$http_max_forwards"';
server {
    listen 80;
    listen 443 ssl;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    root /run/www;
    access_log /run/nginx/seen.log seen;
}
EOF
proxy_start() {                               # proxy_start [OPTIONS]: (re)start the office proxy
    if [ -n "${proxy_pid:-}" ]; then
        kill $proxy_pid
        wait $proxy_pid || true
    fi
    : > /run/proxy.log
    ip netns exec proxy python3 proxy_forward.py 3128 "$@" >> /run/proxy.log &
    proxy_pid=$!
    until ip netns exec proxy ss -Htln 'sport = :3128' | grep -q LISTEN; do sleep 0.05; done
}
logs() {                                      # logs [all]: the proxy's and nginx's lines since the last call
    sleep 0.2                                 # the proxy logs a tunnel after both of its ends closed
    if [ "${1:-}" = all ]; then
        sed 's/^proxy: /proxy  /' /run/proxy.log
    else                                      # without the fields cases a and b showed
        grep -v -E '^proxy:   (Host|User-Agent|Accept|Proxy-Connection):' /run/proxy.log | sed 's/^proxy: /proxy  /'
    fi
    sed 's/^/nginx  /' /run/nginx/seen.log
    : > /run/proxy.log
    : > /run/nginx/seen.log
}
via() {                                       # via [CURL_OPTIONS] URL: curl on the laptop through the proxy
    ip netns exec laptop curl -s -o /dev/null -D /run/head.txt --cacert /run/tls/root.pem \
        -x http://192.168.1.3:3128 "$@" || true
    grep -i -E '^(HTTP/|Proxy-Authenticate|Via|Allow|Server)' /run/head.txt | tr -d '\r' | sed 's/^/curl   /'
}

proxy_start
echo '== a http://www.example.net/ through the proxy'
via http://www.example.net/
logs all
echo '== b https://www.example.net/ through the proxy (CONNECT)'
: > proxy_connect.keys                         # curl appends to a key log
./capture laptop:eth0 1500 proxy_connect.pcap & capture=$!
sleep 0.2
SSLKEYLOGFILE=proxy_connect.keys via https://www.example.net/
wait $capture
size=$(sed -n '/CONNECT/,/Proxy-Connection/p' /run/proxy.log | sed -E 's/^proxy: +//' |
    awk '{ s = s (length($0) + 2) " + "; n += length($0) + 2 } END { print s "2 = " n + 2 }')   # each logged line + CRLF, then the empty line
logs all
echo "check  CONNECT head lines: $size bytes"
python3 proxy_bytes.py proxy_connect.pcap | sed 's/^/pcap   /'

proxy_start --auth office:secret
echo '== c1 the proxy wants credentials, curl sends none'
via http://www.example.net/
logs
echo '== c2 wrong password'
via --proxy-user office:guess http://www.example.net/
logs
echo '== c3 right password'
via --proxy-user office:secret http://www.example.net/
credentials=$(grep -o 'Basic .*' /run/proxy.log | cut -d ' ' -f 2)
logs
echo "check  base64 -d of $credentials: $(echo $credentials | base64 -d)"

proxy_start
echo '== d1 OPTIONS with Max-Forwards: 0'
via -X OPTIONS -H 'Max-Forwards: 0' http://www.example.net/
logs
echo '== d2 OPTIONS with Max-Forwards: 1'
via -X OPTIONS -H 'Max-Forwards: 1' http://www.example.net/
logs
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash proxy_office.sh
# -> == a http://www.example.net/ through the proxy
# -> curl   HTTP/1.1 200 OK
# -> curl   Server: nginx/1.30.9
# -> curl   Via: 1.1 proxy
# -> proxy  GET http://www.example.net/ HTTP/1.1
# -> proxy    Host: www.example.net
# -> proxy    User-Agent: curl/7.81.0
# -> proxy    Accept: */*
# -> proxy    Proxy-Connection: Keep-Alive
# -> proxy  forwarded from 192.168.1.3 as: GET / HTTP/1.1
# -> proxy  response: HTTP/1.1 200 OK
# -> nginx  from=203.0.113.2 "GET / HTTP/1.1" 200 host="www.example.net" via="1.1 proxy" proxy_auth="-" max_forwards="-"
# -> == b https://www.example.net/ through the proxy (CONNECT)
# -> curl   HTTP/1.1 200 Connection established
# -> curl   HTTP/1.1 200 OK
# -> curl   Server: nginx/1.30.9
# -> proxy  CONNECT www.example.net:443 HTTP/1.1
# -> proxy    Host: www.example.net:443
# -> proxy    User-Agent: curl/7.81.0
# -> proxy    Proxy-Connection: Keep-Alive
# -> proxy  tunnel from 192.168.1.3 to www.example.net:443
# -> proxy  tunnel www.example.net:443 closed: client to server 722 bytes, server to client 2293 bytes
# -> nginx  from=203.0.113.2 "GET / HTTP/1.1" 200 host="www.example.net" via="-" proxy_auth="-" max_forwards="-"
# -> check  CONNECT head lines: 38 + 27 + 25 + 30 + 2 = 122 bytes
# -> pcap   client to proxy: 844 bytes = head 122 (CONNECT www.example.net:443 HTTP/1.1) + tunnel 722
# -> pcap     TLS records: handshake 512, change_cipher_spec 1, application_data 69, application_data 96, application_data 19; with their 5-byte headers 722 bytes
# -> pcap   proxy to client: 2332 bytes = head 39 (HTTP/1.1 200 Connection established) + tunnel 2293
# -> pcap     TLS records: handshake 122, change_cipher_spec 1, application_data 42, application_data 1047, application_data 97, application_data 69, application_data 298, application_data 298, application_data 274; with their 5-byte headers 2293 bytes
# -> == c1 the proxy wants credentials, curl sends none
# -> curl   HTTP/1.1 407 Proxy Authentication Required
# -> curl   Proxy-Authenticate: Basic realm="office"
# -> proxy  GET http://www.example.net/ HTTP/1.1
# -> proxy  407, no valid credentials
# -> == c2 wrong password
# -> curl   HTTP/1.1 407 Proxy Authentication Required
# -> curl   Proxy-Authenticate: Basic realm="office"
# -> proxy  GET http://www.example.net/ HTTP/1.1
# -> proxy    Proxy-Authorization: Basic b2ZmaWNlOmd1ZXNz
# -> proxy  407, no valid credentials
# -> == c3 right password
# -> curl   HTTP/1.1 200 OK
# -> curl   Server: nginx/1.30.9
# -> curl   Via: 1.1 proxy
# -> proxy  GET http://www.example.net/ HTTP/1.1
# -> proxy    Proxy-Authorization: Basic b2ZmaWNlOnNlY3JldA==
# -> proxy  forwarded from 192.168.1.3 as: GET / HTTP/1.1
# -> proxy  response: HTTP/1.1 200 OK
# -> nginx  from=203.0.113.2 "GET / HTTP/1.1" 200 host="www.example.net" via="1.1 proxy" proxy_auth="-" max_forwards="-"
# -> check  base64 -d of b2ZmaWNlOnNlY3JldA==: office:secret
# -> == d1 OPTIONS with Max-Forwards: 0
# -> curl   HTTP/1.1 200 OK
# -> curl   Allow: GET, HEAD, OPTIONS, CONNECT
# -> proxy  OPTIONS http://www.example.net/ HTTP/1.1
# -> proxy    Max-Forwards: 0
# -> proxy  Max-Forwards: 0, answered here
# -> == d2 OPTIONS with Max-Forwards: 1
# -> curl   HTTP/1.1 405 Not Allowed
# -> curl   Server: nginx/1.30.9
# -> curl   Via: 1.1 proxy
# -> proxy  OPTIONS http://www.example.net/ HTTP/1.1
# -> proxy    Max-Forwards: 1
# -> proxy  forwarded from 192.168.1.3 as: OPTIONS / HTTP/1.1
# -> proxy  response: HTTP/1.1 405 Not Allowed
# -> nginx  from=203.0.113.2 "OPTIONS / HTTP/1.1" 405 host="www.example.net" via="1.1 proxy" proxy_auth="-" max_forwards="0"
```

</details>

Từng ca cho thấy một quy tắc:

- **Ca a, absolute-form.** curl gửi cả URL trong request target, vì [RFC 9112 mục 3.2.2](https://www.rfc-editor.org/rfc/rfc9112#section-3.2.2) bắt client làm vậy khi nói với proxy. Proxy chuyển request đi ở origin-form `GET / HTTP/1.1`, với `Host` lấy từ target URI. Nó thêm `Via: 1.1 proxy` vào cả request lẫn response, đúng câu "A proxy MUST send an appropriate Via header field ... in each message that it forwards" của RFC 9110 mục 7.6.3. nginx thấy địa chỉ 203.0.113.2 như mọi request khác từ văn phòng, nên chỉ `Via` cho biết có proxy ở giữa.
- **Ca b, tunnel.** Request CONNECT dùng authority-form `www.example.net:443`. Không có port mặc định, client phải ghi port ([RFC 9110 mục 9.3.6](https://www.rfc-editor.org/rfc/rfc9110#section-9.3.6)). Phần đầu CONNECT dài 122 byte. Dòng `check` cộng độ dài bốn dòng mà proxy ghi lại, mỗi độ dài đã gồm CRLF 2 byte, rồi cộng dòng trống 2 byte cuối: 38 + 27 + 25 + 30 + 2 = 122. Dòng `pcap` đầu tiên đếm lại từ capture, cũng ra 122. Proxy trả `HTTP/1.1 200 Connection established`, 39 byte. Theo RFC 9110 mục 9.3.6, mọi response 2xx nghĩa là bên gửi "will switch to tunnel mode immediately after the response header section". Sau đó proxy chuyển 722 byte theo chiều lên và 2293 byte theo chiều xuống. Hai con số này bằng đúng tổng các record TLS kèm header 5 byte của chúng, nên proxy chỉ thấy record TLS mà không đọc được. Proxy không đọc được request bên trong, nên request đó không có `Via`. Tổng chiều xuống đổi giữa các lần chạy lab, và phần ngay dưới danh sách này giải thích vì sao.
- **Ca c, xác thực với proxy.** Không có thông tin đăng nhập thì proxy trả 407 kèm `Proxy-Authenticate: Basic realm="office"` ([RFC 9110 mục 11.7.1](https://www.rfc-editor.org/rfc/rfc9110#section-11.7.1)). curl gửi `Proxy-Authorization` ngay ở request đầu, không chờ challenge. Giá trị Basic chỉ là base64 của `user:password`: dòng `check` giải mã ra `office:secret` bằng `base64 -d`. Ai đọc được đoạn mạng giữa laptop và proxy thì đọc được mật khẩu. Proxy dùng xong thì xóa field này, nên nginx không thấy nó ([RFC 9110 mục 11.7.2](https://www.rfc-editor.org/rfc/rfc9110#section-11.7.2)).
- **Ca d, Max-Forwards.** Với TRACE và OPTIONS, bên trung gian nhận `Max-Forwards: 0` thì "MUST NOT forward the request" và tự trả lời ([RFC 9110 mục 7.6.2](https://www.rfc-editor.org/rfc/rfc9110#section-7.6.2)). Giá trị lớn hơn 0 thì nó giảm đi 1 rồi chuyển tiếp. Ca d1 được proxy trả lời. Ca d2 tới nginx với `Max-Forwards: 0`, và nginx trả 405 vì location tĩnh không nhận OPTIONS (mục 4.2).

**Độ dài record qua nhiều lần chạy.** Script dưới đây chạy lại cả lab của ca a tới d 20 lần. Chương trình Python đi kèm giải mã các record của web server trong capture của mỗi lần, bằng key log của curl. Nó in thông điệp TLS 1.3 nằm trong từng record, độ dài ba chữ ký ECDSA của mỗi lần, và số lần gặp mỗi kết quả. Lệnh cuối tính vài con số mà phần giải thích dùng.

<details>
<summary>Code (proxy_runs.sh)</summary>

```bash
#!/bin/bash
# Run the forward-proxy lab proxy_office.sh N times (default 20), each time
# with a new PKI from tlsnet.sh, and keep what each run left behind in
# proxy_runs/: the lab's output (N.out), the capture of case b (N.pcap)
# and curl's TLS key log of case b (N.keys). proxy_sigs.py reads them.
# Needs ./capture (capture.cpp) and no root:
#   bash proxy_runs.sh 20
runs=${1:-20}
mkdir -p proxy_runs
for i in $(seq $runs); do
    unshare --user --map-root-user --net --mount bash proxy_office.sh > proxy_runs/$i.out 2>&1
    cp proxy_connect.pcap proxy_runs/$i.pcap
    cp proxy_connect.keys proxy_runs/$i.keys
done
echo "runs: $runs"
```

</details>

<details>
<summary>Code (proxy_sigs.py)</summary>

```python
#!/usr/bin/env python3
# Explain why the TLS bytes through the office proxy's tunnel change from
# run to run of proxy_office.sh. For each run that proxy_runs.sh kept, it
# takes the TLS records that proxy_bytes.py found in the run's output, and
# it has sharkd decrypt the server's records of the capture with the run's
# key log, to read three ECDSA signatures, each a DER SEQUENCE of the two
# INTEGERs r and s:
#   leaf     the issuing CA's signature on the www.example.net certificate
#   issuing  the root's signature on the Example Issuing CA 1 certificate
#   verify   the web server's signature in CertificateVerify
# Output:
#   map      the server's records of the first run: type, length and what
#            the record carries (decrypted length + 1 inner type byte + 16
#            bytes of AEAD tag)
#   run      per run: the record lengths proxy to client and their total
#            with headers (down), the total client to proxy (up), each
#            signature as its DER length (r length, s length), the lengths
#            of the serial numbers of the two certificates, and two
#            remainders: the Certificate record minus both certificate
#            signatures, and the CertificateVerify record minus its signature
#   count    the number of runs for each distinct value, also of the
#            downstream total minus the three signatures
#   integer  the lengths of all r and s, and their first bytes
#   python3 proxy_sigs.py proxy_runs
import collections
import json
import os
import re
import subprocess
import sys

kinds = {'20': 'change_cipher_spec', '21': 'alert', '22': 'handshake', '23': 'application_data'}
messages = {'2': 'ServerHello', '4': 'NewSessionTicket', '8': 'EncryptedExtensions',
            '11': 'Certificate', '15': 'CertificateVerify', '20': 'Finished'}


class Shark:                                  # one sharkd process with a pcap loaded
    def __init__(self, pcap, keys):
        self.p = subprocess.Popen(['sharkd', '-'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True)
        self.n = 0
        self.call('setconf', name='tls.keylog_file', value=os.path.abspath(keys))
        self.call('load', file=os.path.abspath(pcap))

    def call(self, method, **params):
        self.n += 1
        self.p.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': self.n, 'method': method,
                                       'params': params}) + '\n')
        self.p.stdin.flush()
        return json.loads(self.p.stdout.readline())['result']

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def fields(node, out):                        # (field, value) pairs of a proto tree, in order
    if ' == ' in node.get('f', ''):
        out.append(tuple(node['f'].split(' == ', 1)))
    for child in node.get('n', []):
        fields(child, out)
    return out


def server_records(pcap, keys):               # the decrypted records the proxy sent to the laptop
    sk = Shark(pcap, keys)
    found = []
    for f in sk.call('frames', filter='tcp.srcport == 3128 && tls'):
        for top in sk.call('frame', frame=f['num'], proto=True)['tree']:
            if top.get('f') != 'tls':
                continue
            for rec in top.get('n', []):
                pairs = fields(rec, [])
                get = collections.defaultdict(list)
                for k, v in pairs:
                    get[k].append(v)
                if 'tls.record.length' in get:
                    found.append(get)
    sk.close()
    return found


def der(data, pos):                           # (start, end) of the contents of the element at pos
    size = data[pos + 1]
    pos += 2
    if size & 0x80:
        count = size & 0x7f
        size = int.from_bytes(data[pos:pos + count], 'big')
        pos += count
    return pos, pos + size


def ecdsa(sig):                               # (r, s) contents of an ECDSA-Sig-Value
    start, _ = der(sig, 0)
    r_start, r_end = der(sig, start)
    s_start, s_end = der(sig, r_end)
    return sig[r_start:r_end], sig[s_start:s_end]


def cert_parts(cert):                         # (serial contents, signature) of an X.509 certificate
    start, _ = der(cert, 0)
    ts, te = der(cert, start)                 # tbsCertificate
    pos = ts
    if cert[pos] == 0xa0:                     # [0] version
        pos = der(cert, pos)[1]
    ss, se = der(cert, pos)
    _, alg_end = der(cert, te)                # signatureAlgorithm
    bs, be = der(cert, alg_end)               # signatureValue BIT STRING: unused bits, then the DER signature
    return cert[ss:se], cert[bs + 1:be]


def byte_range(b):
    if b == 0:
        return '00'
    if b < 0x80:
        return '01-7f'
    return '80-ff'


def show(sig):
    r, s = ecdsa(sig)
    return '%d (%d %d)' % (len(sig), len(r), len(s))


def run(base):
    out = open(base + '.out').read()
    lists = re.findall(r'TLS records: (.*); with their 5-byte headers (\d+) bytes', out)
    up_total = int(lists[0][1])
    down = [int(x.split()[1]) for x in lists[1][0].split(', ')]
    down_total = int(lists[1][1])
    recs = server_records(base + '.pcap', base + '.keys')
    sigs, serials, ints = {}, [], []
    lines = []
    for get in recs:
        length = int(get['tls.record.length'][0])
        outer = kinds[(get.get('tls.record.opaque_type') or get['tls.record.content_type'])[0]]
        names = [messages.get(t, t) for t in get.get('tls.handshake.type', [])]
        sizes = [int(x) + 4 for x in get.get('tls.handshake.length', [])]
        if 'tls.record.opaque_type' in get:
            inner = kinds[get['tls.record.content_type'][0]]
            if inner == 'handshake':
                what = ' + '.join('%s %d' % x for x in zip(names, sizes))
            else:
                what = '%s %d' % (inner, length - 17)
            lines.append('%s %d = %s + 1 + 16' % (outer, length, what))
        elif names:
            lines.append('%s %d = %s' % (outer, length, ' + '.join('%s %d' % x for x in zip(names, sizes))))
        else:
            lines.append('%s %d' % (outer, length))
        if 'Certificate' in names:
            cert_record = length
            for i, hexed in enumerate(get['tls.handshake.certificate']):
                serial, sig = cert_parts(bytes.fromhex(hexed.replace(':', '')))
                sigs[('leaf', 'issuing')[i]] = sig
                serials.append(len(serial))
        if 'CertificateVerify' in names:
            verify_record = length
            sigs['verify'] = bytes.fromhex(get['tls.handshake.client_cert_vrfy.sig'][0].replace(':', ''))
    for sig in sigs.values():
        ints.extend(ecdsa(sig))
    cert_rest = cert_record - len(sigs['leaf']) - len(sigs['issuing'])
    verify_rest = verify_record - len(sigs['verify'])
    return {'down': down, 'down_total': down_total, 'up_total': up_total, 'sigs': sigs,
            'serials': serials, 'cert_rest': cert_rest, 'verify_rest': verify_rest,
            'ints': ints, 'map': lines}


def counted(title, values):
    print('count  ' + title)
    for value, n in sorted(collections.Counter(values).items()):
        print('%5d  %s' % (n, value))


def main():
    folder = sys.argv[1]
    names = sorted((int(x[:-4]) for x in os.listdir(folder) if x.endswith('.out')))
    runs = [run(os.path.join(folder, str(i))) for i in names]
    print('map    records proxy to client in run %d:' % names[0])
    for line in runs[0]['map']:
        print('map      ' + line)
    print('run  down records                              down  up   leaf        issuing     verify'
          '      serials  cert-sigs  verify-sig')
    for i, r in zip(names, runs):
        print('%-4d %-41s %-5d %-4d %-11s %-11s %-11s %-8s %-10d %d'
              % (i, ' '.join(map(str, r['down'])), r['down_total'], r['up_total'],
                 show(r['sigs']['leaf']), show(r['sigs']['issuing']), show(r['sigs']['verify']),
                 ' '.join(map(str, r['serials'])), r['cert_rest'], r['verify_rest']))
    counted('downstream record lengths', [' '.join(map(str, r['down'])) for r in runs])
    counted('downstream total', [r['down_total'] for r in runs])
    counted('upstream total', [r['up_total'] for r in runs])
    for kind in ('leaf', 'issuing', 'verify'):
        counted('%s signature length' % kind, [len(r['sigs'][kind]) for r in runs])
    counted('downstream total minus the three signatures',
            [r['down_total'] - sum(len(x) for x in r['sigs'].values()) for r in runs])
    counted('Certificate record minus both certificate signatures', [r['cert_rest'] for r in runs])
    counted('CertificateVerify record minus its signature', [r['verify_rest'] for r in runs])
    ints = [x for r in runs for x in r['ints']]
    print('integer  %d INTEGERs r and s in %d signatures' % (len(ints), len(ints) // 2))
    for size in sorted(set(len(x) for x in ints)):
        group = [x for x in ints if len(x) == size]
        first = collections.Counter(byte_range(x[0]) for x in group)
        second = collections.Counter(byte_range(x[1]) for x in group if x[0] == 0)
        text = ', '.join('%s %d' % kv for kv in sorted(first.items()))
        if second:
            text += '; after a leading 00 the next byte is ' + ', '.join('%s %d' % kv for kv in sorted(second.items()))
        print('integer  %d bytes: %d, first byte %s' % (size, len(group), text))


main()
```

</details>

<details>
<summary>Output</summary>

```bash
bash proxy_runs.sh 20
# -> runs: 20
python3 proxy_sigs.py proxy_runs
# -> map    records proxy to client in run 1:
# -> map      handshake 122 = ServerHello 122
# -> map      change_cipher_spec 1
# -> map      application_data 42 = EncryptedExtensions 25 + 1 + 16
# -> map      application_data 1045 = Certificate 1028 + 1 + 16
# -> map      application_data 96 = CertificateVerify 79 + 1 + 16
# -> map      application_data 69 = Finished 52 + 1 + 16
# -> map      application_data 298 = NewSessionTicket 281 + 1 + 16
# -> map      application_data 298 = NewSessionTicket 281 + 1 + 16
# -> map      application_data 274 = application_data 257 + 1 + 16
# -> run  down records                              down  up   leaf        issuing     verify      serials  cert-sigs  verify-sig
# -> 1    122 1 42 1045 96 69 298 298 274           2290  722  70 (32 32)  71 (32 33)  71 (32 33)  20 20    904        25
# -> 2    122 1 42 1045 96 69 298 298 274           2290  722  71 (32 33)  70 (32 32)  71 (32 33)  20 20    904        25
# -> 3    122 1 42 1046 96 69 298 298 274           2291  722  70 (32 32)  72 (33 33)  71 (33 32)  20 20    904        25
# -> 4    122 1 42 1045 97 69 298 298 274           2291  722  70 (32 32)  71 (33 32)  72 (33 33)  20 20    904        25
# -> 5    122 1 42 1047 97 69 298 298 274           2293  722  71 (32 33)  72 (33 33)  72 (33 33)  20 20    904        25
# -> 6    122 1 42 1045 96 69 298 298 274           2290  722  70 (32 32)  71 (32 33)  71 (33 32)  20 20    904        25
# -> 7    122 1 42 1047 96 69 298 298 274           2292  722  72 (33 33)  71 (33 32)  71 (32 33)  20 20    904        25
# -> 8    122 1 42 1047 96 69 298 298 274           2292  722  72 (33 33)  71 (33 32)  71 (32 33)  20 20    904        25
# -> 9    122 1 42 1047 96 69 298 298 274           2292  722  71 (33 32)  72 (33 33)  71 (32 33)  20 20    904        25
# -> 10   122 1 42 1045 97 69 298 298 274           2291  722  71 (32 33)  70 (32 32)  72 (33 33)  20 20    904        25
# -> 11   122 1 42 1046 96 69 298 298 274           2291  722  71 (33 32)  71 (33 32)  71 (32 33)  20 20    904        25
# -> 12   122 1 42 1048 96 69 298 298 274           2293  722  72 (33 33)  72 (33 33)  71 (32 33)  20 20    904        25
# -> 13   122 1 42 1045 96 69 298 298 274           2290  722  71 (32 33)  70 (32 32)  71 (32 33)  20 20    904        25
# -> 14   122 1 42 1047 96 69 298 298 274           2292  722  71 (32 33)  72 (33 33)  71 (32 33)  20 20    904        25
# -> 15   122 1 42 1046 96 69 298 298 274           2291  722  71 (33 32)  71 (32 33)  71 (32 33)  20 20    904        25
# -> 16   122 1 42 1045 96 69 298 298 274           2290  722  71 (32 33)  70 (32 32)  71 (32 33)  20 20    904        25
# -> 17   122 1 42 1047 96 69 298 298 274           2292  722  71 (32 33)  72 (33 33)  71 (32 33)  20 20    904        25
# -> 18   122 1 42 1046 96 69 298 298 274           2291  722  72 (33 33)  70 (32 32)  71 (32 33)  20 20    904        25
# -> 19   122 1 42 1047 95 69 298 298 274           2291  722  72 (33 33)  71 (33 32)  70 (32 32)  20 20    904        25
# -> 20   122 1 42 1045 97 69 298 298 274           2291  722  71 (33 32)  70 (32 32)  72 (33 33)  20 20    904        25
# -> count  downstream record lengths
# ->     5  122 1 42 1045 96 69 298 298 274
# ->     3  122 1 42 1045 97 69 298 298 274
# ->     4  122 1 42 1046 96 69 298 298 274
# ->     1  122 1 42 1047 95 69 298 298 274
# ->     5  122 1 42 1047 96 69 298 298 274
# ->     1  122 1 42 1047 97 69 298 298 274
# ->     1  122 1 42 1048 96 69 298 298 274
# -> count  downstream total
# ->     5  2290
# ->     8  2291
# ->     5  2292
# ->     2  2293
# -> count  upstream total
# ->    20  722
# -> count  leaf signature length
# ->     4  70
# ->    11  71
# ->     5  72
# -> count  issuing signature length
# ->     6  70
# ->     8  71
# ->     6  72
# -> count  verify signature length
# ->     1  70
# ->    15  71
# ->     4  72
# -> count  downstream total minus the three signatures
# ->    20  2078
# -> count  Certificate record minus both certificate signatures
# ->    20  904
# -> count  CertificateVerify record minus its signature
# ->    20  25
# -> integer  120 INTEGERs r and s in 60 signatures
# -> integer  32 bytes: 56, first byte 01-7f 56
# -> integer  33 bytes: 64, first byte 00 64; after a leading 00 the next byte is 80-ff 64
grep -h 'check  CONNECT' proxy_runs/*.out | sort | uniq -c
# ->      20 check  CONNECT head lines: 38 + 27 + 25 + 30 + 2 = 122 bytes
python3 -c 'print(4 + 2 + 2 + 1 + 16, 2078 + 3 * 70, 2078 + 3 * 72)'
# -> 25 2288 2294
```

</details>

Số lần đếm được đổi giữa các lần chạy lab, còn các phần dư nói dưới đây thì không:

- **Thông điệp trong từng record.** Dòng `map` là của lần chạy 1. Record handshake 122 byte là ServerHello, gửi không mã hóa. Bảy record `application_data` lần lượt chở EncryptedExtensions, Certificate, CertificateVerify, Finished, hai NewSessionTicket và response HTTP. Mỗi record dài hơn thông điệp bên trong 17 byte: 1 byte cho content type bên trong và 16 byte mà thuật toán AEAD thêm vào ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)).
- **Chỉ hai record đổi độ dài.** Đó là record Certificate và record CertificateVerify. Chiều lên luôn là 722 byte, vì phía client không ký gì.
- **Ba chữ ký tạo ra mọi khác biệt.** Phần dư sau khi trừ chữ ký giữ nguyên trong cả 20 lần. Record Certificate trừ hai chữ ký trong hai chứng chỉ còn 904 byte. Record CertificateVerify trừ chữ ký của nó còn 25 byte, tức 4 byte header handshake, 2 byte mã thuật toán, 2 byte độ dài, rồi 1 + 16 byte của record. Tổng chiều xuống trừ ba chữ ký còn 2078 byte. Hai chữ ký trong chứng chỉ, của chứng chỉ web server và của CA trung gian, đổi mỗi lần vì script dùng chung dựng PKI (mục 2.3) tạo khóa và ký chứng chỉ mới ở mỗi lần chạy. Chữ ký CertificateVerify đổi ở mỗi handshake, kể cả khi chứng chỉ giữ nguyên, vì nó ký lên transcript chứa giá trị ngẫu nhiên của hai bên ([RFC 8446 mục 4.4.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.4.3)).
- **Độ dài chữ ký đổi vì DER.** Chữ ký ECDSA trong TLS là một SEQUENCE DER gồm hai INTEGER `r` và `s` ([RFC 8446 mục 4.2.3](https://www.rfc-editor.org/rfc/rfc8446#section-4.2.3), [RFC 3279 mục 2.2.3](https://www.rfc-editor.org/rfc/rfc3279#section-2.2.3)). X.690 mục 8.3.2 bắt INTEGER dùng ít byte nhất, và mục 8.3.3 ghi giá trị theo bù hai. Một số 256 bit có bit cao nhất bằng 1 vì vậy cần thêm byte `00` ở đầu để vẫn là số dương, và thành 33 byte. Dòng `integer` kiểm điều đó trên 120 INTEGER của 60 chữ ký. Mỗi chữ ký thường dài 2 + (2 + 32 hoặc 33) + (2 + 32 hoặc 33), tức 70, 71 hay 72 byte, như [message.md](../tls/message/message.md) mục 2 đã nói. Lệnh cuối tính khoảng mà tổng chiều xuống có thể nhận: 2078 + 3 × 70 = 2288 tới 2078 + 3 × 72 = 2294.

## 3. Thông điệp

### 3.1. Bốn phần của một thông điệp

Mọi phiên bản HTTP dùng chung một mô hình thông điệp ([RFC 9110 mục 6](https://www.rfc-editor.org/rfc/rfc9110#section-6)). Request và response đều gồm bốn phần, gửi theo thứ tự sau:

1. **Control data** cho biết thông điệp làm gì. Với request là phương thức, request target và phiên bản. Với response là mã trạng thái, cụm lý do (reason phrase) tùy chọn và phiên bản ([RFC 9110 mục 6.2](https://www.rfc-editor.org/rfc/rfc9110#section-6.2)).
2. **Header section** là một dãy field, mỗi field là một cặp tên và giá trị. Field mô tả bên gửi, nội dung hay ngữ cảnh của thông điệp ([RFC 9110 mục 6.3](https://www.rfc-editor.org/rfc/rfc9110#section-6.3)).
3. **Content** là dòng byte đi sau header section, có thể dài không giới hạn ([RFC 9110 mục 6.4](https://www.rfc-editor.org/rfc/rfc9110#section-6.4)). Response cho HEAD, response 2xx cho CONNECT, và mọi response 1xx, 204, 304 không có content. Mọi response khác đều có, dù content có thể dài 0 byte ([RFC 9110 mục 6.4.1](https://www.rfc-editor.org/rfc/rfc9110#section-6.4.1)).
4. **Trailer section** là các field gửi sau content, cho thông tin chỉ biết được khi đã gửi xong content, như checksum hay thời gian xử lý ([RFC 9110 mục 6.5](https://www.rfc-editor.org/rfc/rfc9110#section-6.5)).

Bốn phần này là mô hình trừu tượng. Cách đánh dấu chỗ bắt đầu và kết thúc của mỗi thông điệp trên kết nối gọi là *framing*, và mỗi phiên bản chính tự định nghĩa framing của mình ([RFC 9110 mục 6.1](https://www.rfc-editor.org/rfc/rfc9110#section-6.1)). HTTP/0.9 và các bản HTTP/1.0 đầu tiên kết thúc response bằng cách đóng kết nối. Cách đó không phân biệt được response đủ với response bị cắt giữa chừng, nên các bản cài đặt hiện nay dùng độ dài tường minh. Bảng dưới đây so sánh cách HTTP/1.1 và HTTP/2 chở từng phần:

<div align="center">

| Phần | HTTP/1.1 ([RFC 9112](https://www.rfc-editor.org/rfc/rfc9112)) | HTTP/2 ([RFC 9113 mục 8.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.1)) |
|:---|:---|:---|
| Control data | Dòng đầu bằng chữ: `GET / HTTP/1.1`, `HTTP/1.1 200 OK` | Pseudo-header `:method`, `:scheme`, `:authority`, `:path`, `:status` trong frame HEADERS |
| Header section | Mỗi field một dòng `name: value` kết thúc bằng CRLF, rồi một dòng trống | Field block trong frame HEADERS, nén bằng HPACK, tên viết thường |
| Content | Byte sau dòng trống, độ dài theo `Content-Length` hoặc mã hóa chunked | Một hay nhiều frame DATA |
| Trailer section | Các dòng field sau chunk cuối `0` của mã hóa chunked | Frame HEADERS thứ hai, mang cờ END_STREAM |

</div>

Content là dữ liệu sau khi đã gỡ framing. Trên dây HTTP/1.1, mọi byte sau dòng trống gọi là *body* (message body, [RFC 9112 mục 6](https://www.rfc-editor.org/rfc/rfc9112#section-6)). Body trùng với content, trừ khi có mã hóa truyền như chunked. Với chunked, body gồm cả độ dài từng chunk, chunk cuối dài 0 và trailer, còn content chỉ gồm dữ liệu của các chunk (RFC 9110 mục 6.4). Dòng đầu, header section và dòng trống gọi chung là *phần đầu* của thông điệp. Chi tiết byte của framing HTTP/1.1 nằm ở note sẽ viết ở `network/application/http/version/1.1/`. Frame HTTP/2 và HPACK nằm ở `network/application/http/version/2/` và `network/application/http/version/2/hpack/`. Mục 9.2 đặt cùng một request ở hai dạng này cạnh nhau.

Hình dưới đây là request và response của lab ở mục 2.4 trong khung chi tiết của Wireshark. Dòng đầu là control data. Mỗi dòng sau là một field. Dòng trống `\r\n` kết thúc header section.

<p align="center">
  <img src="images/http_message.svg" alt="Khung chi tiết Wireshark của request GET và response 200 trong arch.pcap">
</p>

Chương trình dưới đây tách lại hai thông điệp đó từ `arch.pcap`, độc lập với Wireshark. Nó đọc file pcap, ghép payload TCP của mỗi chiều, rồi in từng dòng của phần đầu kèm offset và độ dài, tính từ byte đầu tiên của payload.

<details>
<summary>Code</summary>

```python
#!/usr/bin/env python3
# Split the HTTP/1.1 request and response of a capture into the parts of an
# HTTP message (RFC 9110 section 6): the control data line, the header field
# lines, the empty line that ends the header section, and the content. Reads
# the pcap that capture.cpp wrote (Ethernet, IPv4, TCP), joins the TCP
# payload of each direction, and prints every line with its offset and
# length in bytes, offsets counted from the first payload byte:
#   python3 message_parts.py arch.pcap
import struct
import sys


def payloads(path):
    data = open(path, 'rb').read()
    magic = struct.unpack('<I', data[:4])[0]
    if magic not in (0xa1b2c3d4, 0xa1b23c4d):
        sys.exit('not a little-endian pcap file')
    off = 24
    while off < len(data):
        incl = struct.unpack('<I', data[off + 8:off + 12])[0]
        frame = data[off + 16:off + 16 + incl]
        off += 16 + incl
        if frame[12:14] != b'\x08\x00' or frame[23] != 6:
            continue
        ip = frame[14:]
        ihl = (ip[0] & 15) * 4
        total = struct.unpack('>H', ip[2:4])[0]
        tcp = ip[ihl:total]
        thl = (tcp[12] >> 4) * 4
        if len(tcp) > thl:
            yield struct.unpack('>H', tcp[0:2])[0], tcp[thl:]


def show(line):
    return line.decode('latin-1').replace('\r', '\\r').replace('\n', '\\n')


def split(name, msg):
    head_end = msg.index(b'\r\n\r\n') + 4
    print('%s: %d bytes of TCP payload' % (name, len(msg)))
    print('  offset  length  part')
    off, length = 0, None
    while off < head_end:
        end = msg.index(b'\r\n', off) + 2
        line = msg[off:end]
        if off == 0:
            part = 'control data'
        elif line == b'\r\n':
            part = 'end of header'
        else:
            part = 'field line'
            if line.lower().startswith(b'content-length:'):
                length = int(line.split(b':')[1])
        print('  %6d  %6d  %-13s  %s' % (off, len(line), part, show(line)))
        off = end
    if head_end < len(msg):
        print('  %6d  %6d  content        Content-Length says %s' % (head_end, len(msg) - head_end, length))


request, response = b'', b''
for sport, data in payloads(sys.argv[1]):
    if sport in (80, 443):
        response += data
    else:
        request += data
split('request', request)
split('response', response)
```

</details>

<details>
<summary>Output</summary>

```bash
python3 message_parts.py arch.pcap
# -> request: 79 bytes of TCP payload
# ->   offset  length  part
# ->        0      16  control data   GET / HTTP/1.1\r\n
# ->       16      23  field line     Host: www.example.net\r\n
# ->       39      25  field line     User-Agent: curl/7.81.0\r\n
# ->       64      13  field line     Accept: */*\r\n
# ->       77       2  end of header  \r\n
# -> response: 1362 bytes of TCP payload
# ->   offset  length  part
# ->        0      17  control data   HTTP/1.1 200 OK\r\n
# ->       17      22  field line     Server: nginx/1.30.9\r\n
# ->       39      37  field line     Date: Mon, 21 Dec 2026 18:49:51 GMT\r\n
# ->       76      25  field line     Content-Type: text/html\r\n
# ->      101      22  field line     Content-Length: 1123\r\n
# ->      123      46  field line     Last-Modified: Mon, 21 Dec 2026 18:49:50 GMT\r\n
# ->      169      24  field line     Connection: keep-alive\r\n
# ->      193      22  field line     ETag: "6b2974ce-463"\r\n
# ->      215      22  field line     Accept-Ranges: bytes\r\n
# ->      237       2  end of header  \r\n
# ->      239    1123  content        Content-Length says 1123
```

</details>

Request dài 79 byte và chỉ có phần đầu: GET không có content. Response có phần đầu 239 byte, gồm dòng status, các field và dòng trống, nên content bắt đầu ở offset 239. Content dài 1123 byte, đúng giá trị `Content-Length`. Đó là cách HTTP/1.1 biết response kết thúc ở đâu mà không cần đóng kết nối.

### 3.2. Field

Tên field là một token và không phân biệt chữ hoa chữ thường ([RFC 9110 mục 5.1](https://www.rfc-editor.org/rfc/rfc9110#section-5.1)). Token gồm chữ cái, chữ số và các ký tự `` !#$%&'*+-.^_`|~ `` ([RFC 9110 mục 5.6.2](https://www.rfc-editor.org/rfc/rfc9110#section-5.6.2)). Giá trị không gồm khoảng trắng ở đầu và cuối: bên đọc "MUST exclude such whitespace prior to evaluating the field value" ([RFC 9110 mục 5.5](https://www.rfc-editor.org/rfc/rfc9110#section-5.5)). Giá trị gồm ký tự in được, SP, HTAB, và các byte 0x80-0xFF gọi là obs-text. Bên nhận nên coi obs-text là chuỗi byte opaque, không diễn giải.

Một tên có thể xuất hiện trên nhiều dòng. Giá trị gộp (combined field value) của nó là các giá trị dòng "concatenated in order, with each field line value separated by a comma" ([RFC 9110 mục 5.2](https://www.rfc-editor.org/rfc/rfc9110#section-5.2)). [RFC 9110 mục 5.3](https://www.rfc-editor.org/rfc/rfc9110#section-5.3) thêm ba quy tắc:

- Bên nhận được phép gộp các dòng thành một, nối bằng dấu phẩy và một khoảng trắng.
- Thứ tự các dòng có nghĩa, nên proxy "MUST NOT change the order of these field line values when forwarding a message".
- Bên gửi chỉ được tạo nhiều dòng cùng tên khi field đó được định nghĩa là danh sách phân cách bằng dấu phẩy. Ngoại lệ duy nhất hay gặp là `Set-Cookie` (mục 3.5).

Proxy phải chuyển tiếp field nó không biết, trừ khi tên field nằm trong `Connection` hoặc proxy được cấu hình để chặn (RFC 9110 mục 5.1). Trên dây, HTTP/1.1 viết mỗi field thành một dòng `field-name ":" OWS field-value OWS` ([RFC 9112 mục 5](https://www.rfc-editor.org/rfc/rfc9112#section-5)), trong đó OWS là khoảng trắng tùy chọn, tức SP hoặc HTAB. HTTP/2 bắt tên field phải viết thường và cấm các field chỉ dành cho một kết nối như `Connection` hay `Keep-Alive` ([RFC 9113 mục 8.2.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.1) và [mục 8.2.2](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.2)).

Lab dưới đây cho thấy nginx áp các quy tắc trên. Mỗi ca bắt đầu từ request `GET / HTTP/1.1` với `Host: www.example.net` và `X-Tag: a`, rồi đổi đúng một đầu vào: cách viết tên, thêm một dòng, khoảng trắng quanh giá trị, hay một byte của tên hoặc giá trị. nginx chuyển request tới một ứng dụng phía sau. Ứng dụng là chương trình Python dưới đây: nó trả lại nguyên văn các dòng field nó nhận được. Script đi kèm gửi từng ca bằng chương trình gửi byte thô ở mục 2.5. Với mỗi ca, script in dòng trạng thái và `X-Var`, một field mà nginx thêm vào response với giá trị của biến `$http_x_tag`, hay của biến cho field `Cookie` ở ca 2b, đặt trong ngoặc vuông để lộ khoảng trắng. Dòng `body:` là những gì ứng dụng nhận được, và dòng `error:` là dòng error log của nginx. Đối số `values` chọn các ca hợp lệ, đối số `syntax` chọn các ca sai cú pháp ở mục 3.3.

<details>
<summary>Code (fields_echo.py)</summary>

```python
#!/usr/bin/env python3
# The application behind nginx in the field labs. It answers every request
# with the header lines it received, byte for byte and in order, except Host
# and Connection, which nginx writes itself. Runs on the web server:
#   ip netns exec web python3 fields_echo.py &
import socket

srv = socket.create_server(('127.0.0.1', 8080))
while True:
    conn, _ = srv.accept()
    data = b''
    while b'\r\n\r\n' not in data:
        more = conn.recv(65536)
        if not more:
            break
        data += more
    lines = data.split(b'\r\n\r\n')[0].split(b'\r\n')[1:]
    body = b''
    for line in lines:
        name = line.split(b':')[0].lower()
        if name not in (b'host', b'connection'):
            body += line + b'\r\n'
    conn.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n' % len(body) + body)
    conn.close()
```

</details>

<details>
<summary>Code (fields.sh)</summary>

```bash
#!/bin/bash
# How nginx parses the field lines of a request. Each case sends one request
# with raw.py and changes one input of "X-Tag: a". It prints the status line,
# X-Var (what nginx's variable $http_x_tag, or $http_cookie on /cookie, gives
# for the request, in brackets), the body of a 200 (the header lines the
# application behind nginx received; empty for none) and nginx's error log
# line, if any. Port 81 is the same site with underscores_in_headers on, port
# 82 with ignore_invalid_headers off. The argument picks the cases: "values"
# for valid lines, "syntax" for broken ones. Needs no root:
#   unshare --user --map-root-user --net --mount bash fields.sh values
#   unshare --user --map-root-user --net --mount bash fields.sh syntax
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 fields_echo.py &
until ip netns exec web ss -Htln 'sport = :8080' | grep -q LISTEN; do sleep 0.05; done
web_start <<'CONF'
server {
    listen 80;
    server_name www.example.net;
    location / {
        proxy_pass http://127.0.0.1:8080;
        add_header X-Var "[$http_x_tag]";
    }
    location /cookie {
        proxy_pass http://127.0.0.1:8080;
        add_header X-Var "[$http_cookie]";
    }
}
server {
    listen 81;
    server_name www.example.net;
    underscores_in_headers on;
    location / {
        proxy_pass http://127.0.0.1:8080;
        add_header X-Var "[$http_x_tag]";
    }
}
server {
    listen 82;
    server_name www.example.net;
    ignore_invalid_headers off;
    location / {
        proxy_pass http://127.0.0.1:8080;
        add_header X-Var "[$http_x_tag]";
    }
}
CONF
send() {                                      # send LABEL [PORT [PATH]] < FIELD_LINES
    echo "== $1"
    errors=$(wc -l < /run/nginx/error.log)
    { printf 'GET %s HTTP/1.1\r\nHost: www.example.net\r\n' "${3:-/}"; cat; printf '\r\n'; } |
        ip netns exec laptop python3 raw.py www.example.net ${2:-80} --idle 0.3 |
        grep -E '^(HTTP/|X-Var:|body: [0-9]+ bytes, Content-Length [0-9]+: [^<]*$)' |
        sed -E 's/^body: [0-9]+ bytes, Content-Length /body: /; s/ $//' || true
    tail -n +$((errors + 1)) /run/nginx/error.log | grep -v 'keepalive connection' |
        sed -E 's/^[0-9/]+ [0-9:]+ \[([a-z]+)\] [0-9]+#[0-9]+: \*[0-9]+ /error: [\1] /; s/ while reading .*//' |
        perl -pe 's/([^\x20-\x7e\n])/sprintf("\\x%02x", ord($1))/ge' || true
}
case $1 in
values)
    printf 'X-Tag: a\r\n' | send '1a X-Tag: a'
    printf 'x-tag: a\r\n' | send '1b x-tag: a'
    printf 'X-TAG: a\r\n' | send '1c X-TAG: a'
    printf 'X-Tag: a\r\nX-Tag: b\r\n' | send '2a X-Tag: a, then X-Tag: b'
    printf 'Cookie: lang=en\r\nCookie: sid=1\r\n' | send '2b Cookie: lang=en, then Cookie: sid=1' 80 /cookie
    printf 'X-Tag:   a   \r\n' | send '3a SP SP SP a SP SP SP'
    printf 'X-Tag:\ta\t\r\n' | send '3b HTAB a HTAB'
    printf 'X_Tag: a\r\n' | send '4a X_Tag: a'
    printf 'X_Tag: a\r\n' | send '4b X_Tag: a, underscores_in_headers on' 81
    printf 'X-Tag: a\r\nX_Tag: b\r\n' | send '4c X-Tag: a, then X_Tag: b, underscores_in_headers on' 81
    printf 'X-Tag: caf\xc3\xa9\r\n' | send '8a UTF-8 in the value'
    ;;
syntax)
    printf 'X-Tag : a\r\n' | send '5a X-Tag SP colon'
    printf 'X@Tag: a\r\n' | send '5b X@Tag: a'
    printf 'X@Tag: a\r\n' | send '5c X@Tag: a, ignore_invalid_headers off' 82
    printf 'X-T\xc3\xa9g: a\r\n' | send '5d UTF-8 in the name'
    printf 'X-Tag: a\x00b\r\n' | send '6a NUL in the value'
    printf 'X-Tag: a\rb\r\n' | send '6b bare CR in the value'
    printf 'X-Tag: a\r\r\n' | send '6c CR CR LF'
    printf 'X-Tag: a\n' | send '6d LF alone ends the line'
    printf 'X-Tag: a\r\n b\r\n' | send '7a obs-fold, SP'
    printf 'X-Tag: a\r\n\tb\r\n' | send '7b obs-fold, HTAB'
    ;;
esac
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash fields.sh values
# -> == 1a X-Tag: a
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X-Tag: a\r\n
# -> == 1b x-tag: a
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: x-tag: a\r\n
# -> == 1c X-TAG: a
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X-TAG: a\r\n
# -> == 2a X-Tag: a, then X-Tag: b
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a, b]\r\n
# -> body: 20: X-Tag: a\r\nX-Tag: b\r\n
# -> == 2b Cookie: lang=en, then Cookie: sid=1
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [lang=en; sid=1]\r\n
# -> body: 32: Cookie: lang=en\r\nCookie: sid=1\r\n
# -> == 3a SP SP SP a SP SP SP
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X-Tag: a\r\n
# -> == 3b HTAB a HTAB
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [\ta\t]\r\n
# -> body: 12: X-Tag: \ta\t\r\n
# -> == 4a X_Tag: a
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: []\r\n
# -> body: 0:
# -> error: [info] client sent invalid header line: "X_Tag: a"
# -> == 4b X_Tag: a, underscores_in_headers on
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X_Tag: a\r\n
# -> == 4c X-Tag: a, then X_Tag: b, underscores_in_headers on
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a, b]\r\n
# -> body: 20: X-Tag: a\r\nX_Tag: b\r\n
# -> == 8a UTF-8 in the value
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [caf\xc3\xa9]\r\n
# -> body: 14: X-Tag: caf\xc3\xa9\r\n
```

</details>

Bảng dưới đây tóm tắt Output. Ca 5a tới 7b là ca sai cú pháp, nằm ở mục 3.3.

<div align="center">

| Ca | Đầu vào khác ca 1a | `X-Var` (biến `$http_*`) | Ứng dụng nhận | Đúng RFC |
|:---|:---|:---|:---|:---:|
| 1a | không đổi | `a` | `X-Tag: a` | có |
| 1b, 1c | `x-tag`, `X-TAG` | `a` | dòng giữ nguyên cách viết tên | có |
| 2a | thêm dòng `X-Tag: b` | `a, b` | hai dòng, đúng thứ tự | có |
| 2b | hai dòng `Cookie` | `lang=en; sid=1` | hai dòng | có |
| 3a | ba SP mỗi bên giá trị | `a` | `X-Tag: a` | có |
| 3b | một HTAB mỗi bên giá trị | `\ta\t` | `X-Tag: \ta\t` | không |
| 4a | tên `X_Tag` | rỗng | không có dòng nào | chặn theo cấu hình |
| 4b | như 4a, bật `underscores_in_headers` | `a` | `X_Tag: a` | có |
| 4c | thêm dòng `X_Tag: b`, bật `underscores_in_headers` | `a, b` | hai dòng `X-Tag: a`, `X_Tag: b` | có khi chuyển tiếp, không ở biến |
| 8a | UTF-8 trong giá trị | `caf\xc3\xa9` | giữ nguyên byte | có |

</div>

Cơ chế ở từng ca:

- **Tên không phân biệt hoa thường (1a-1c).** nginx đổi mọi byte của tên sang chữ thường để tra bảng băm ([ngx_http_parse.c dòng 875-883](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L875-L883)), nhưng vẫn chuyển tiếp tên với cách viết đã nhận.
- **Gộp dòng trùng tên (2a, 2b).** Biến `$http_x_tag` nối giá trị các dòng cùng tên bằng `, ` theo thứ tự nhận ([ngx_http_variables.c dòng 1024-1030](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_variables.c#L1024-L1030)). Riêng `Cookie` được nối bằng `; ` ([dòng 831-835](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_variables.c#L831-L835)), dấu phân cách mà [RFC 9113 mục 8.2.3](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.3) quy định khi ghép cookie. Ứng dụng vẫn nhận đủ hai dòng: nginx không gộp dòng khi chuyển tiếp.
- **Khoảng trắng quanh giá trị (3a, 3b).** Bộ parse chỉ so với SP ([ngx_http_parse.c dòng 1013-1016](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L1013-L1016)). SP được cắt, còn HTAB thành một phần của giá trị và được chuyển tiếp tới ứng dụng. Đây là chỗ nginx 1.30.9 lệch khỏi RFC 9110 mục 5.5, vì OWS gồm cả HTAB.
- **Dấu gạch dưới trong tên (4a-4c).** `_` là ký tự hợp lệ của token, nên `X_Tag` là một tên đúng. Nhưng mặc định nginx bỏ dòng đó, chỉ ghi một dòng log mức info. Khi bật `underscores_in_headers`, hai tên `X-Tag` và `X_Tag` thành một đối với biến `$http_*`, vì biến này đổi `-` thành `_` trước khi so tên ([ngx_http_variables.c dòng 1058-1059](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_variables.c#L1058-L1059)). Ca 4c của Output cho thấy điều đó: biến của `X-Tag` gộp hai dòng `X-Tag: a` và `X_Tag: b` thành `a, b`.
- **Byte ngoài ASCII trong giá trị (8a).** Hai byte UTF-8 của `é` đi qua nguyên vẹn, đúng cách xử lý obs-text.

### 3.3. Field sai cú pháp

Ba quy tắc của RFC buộc server từ chối request:

- Khoảng trắng giữa tên và dấu hai chấm: server "MUST reject, with a response status code of 400 (Bad Request)" ([RFC 9112 mục 5.1](https://www.rfc-editor.org/rfc/rfc9112#section-5.1)). Nếu không, hai bên có thể đọc ra hai tên khác nhau, như `Host` và `Host `.
- CR, LF hay NUL trong giá trị: bên nhận "MUST either reject the message or replace each of those characters with SP" (RFC 9110 mục 5.5). CR đứng một mình cũng vậy ([RFC 9112 mục 2.2](https://www.rfc-editor.org/rfc/rfc9112#section-2.2)).
- Dòng nối tiếp (obs-fold), tức dòng bắt đầu bằng SP hay HTAB để nối vào field trước: server phải trả 400 hoặc thay bằng SP ([RFC 9112 mục 5.2](https://www.rfc-editor.org/rfc/rfc9112#section-5.2)).

Các quy tắc này tồn tại vì hai bản cài đặt đọc khác nhau cùng một byte lạ là gốc của tấn công request smuggling. Khi một proxy và server phía sau chia ranh giới request khác nhau, kẻ tấn công giấu được một request bên trong request khác. Chi tiết nằm ở note HTTP/1.1.

Lần chạy thứ hai của script ở mục 3.2, với đối số `syntax`, gửi các ca sai cú pháp:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash fields.sh syntax
# -> == 5a X-Tag SP colon
# -> HTTP/1.1 400 Bad Request\r\n
# -> error: [info] client sent invalid header line: "X-Tag\x20..."
# -> == 5b X@Tag: a
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: []\r\n
# -> body: 0:
# -> error: [info] client sent invalid header line: "X@Tag: a"
# -> == 5c X@Tag: a, ignore_invalid_headers off
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: []\r\n
# -> body: 10: X@Tag: a\r\n
# -> == 5d UTF-8 in the name
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: []\r\n
# -> body: 0:
# -> error: [info] client sent invalid header line: "X-T\xc3\xa9g: a"
# -> == 6a NUL in the value
# -> HTTP/1.1 400 Bad Request\r\n
# -> error: [info] client sent invalid header line: "X-Tag: a\x00..."
# -> == 6b bare CR in the value
# -> HTTP/1.1 400 Bad Request\r\n
# -> error: [info] client sent invalid header line: "X-Tag: a\x0d..."
# -> == 6c CR CR LF
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X-Tag: a\r\n
# -> == 6d LF alone ends the line
# -> HTTP/1.1 200 OK\r\n
# -> X-Var: [a]\r\n
# -> body: 10: X-Tag: a\r\n
# -> == 7a obs-fold, SP
# -> HTTP/1.1 400 Bad Request\r\n
# -> error: [info] client sent invalid header line: "\x20..."
# -> == 7b obs-fold, HTAB
# -> HTTP/1.1 400 Bad Request\r\n
# -> error: [info] client sent invalid header line: "\x09..."
```

</details>

nginx đọc một dòng field bằng một state machine đi từng byte ([ngx_http_parse.c dòng 857-1131](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L857-L1131)). Hình dưới đây là các trạng thái của nó, byte làm nó chuyển trạng thái, và chỗ mỗi ca của lab rẽ ra.

<p align="center">
  <img src="images/http_field_parser.svg" alt="State machine đọc một dòng field của nginx và các nhánh lỗi">
</p>

Có hai loại lỗi, xử lý khác nhau:

- **Byte làm dòng không đọc tiếp được** thì nginx trả 400 ngay ([ngx_http_request.c dòng 1578-1586](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1578-L1586)). Đó là byte từ 0x20 trở xuống trong tên (ca 5a), NUL trong giá trị (6a), CR không có LF theo sau (6b), và SP hay HTAB ở đầu dòng (7a, 7b). Dòng log in tên tới byte lỗi, rồi mã hex của byte đó: `\x20` là SP, `\x00` là NUL, `\x0d` là CR, `\x09` là HTAB.
- **Byte lạ trong tên nhưng vẫn đọc hết được dòng**, như `@` (5b) hay byte UTF-8 (5d), chỉ bật cờ `invalid_header`. Với `ignore_invalid_headers` mặc định bật, nginx ghi log rồi bỏ dòng đó và vẫn phục vụ request ([ngx_http_request.c dòng 1484-1493](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1484-L1493)). Tắt nó đi thì dòng được chuyển tiếp nguyên văn (5c). RFC không quy định phải làm gì với tên sai cú pháp kiểu này.

Hai ca được nhận dù không đúng dạng chuẩn. `X-Tag: a\r\r\n` (6c) cho giá trị `a`, vì trạng thái sau CR bỏ qua mọi CR tiếp theo. Kết quả giống như thay CR thừa bằng SP rồi cắt khoảng trắng cuối. Một LF đứng riêng (6d) kết thúc dòng, và RFC 9112 mục 2.2 cho phép điều này: "a recipient MAY recognize a single LF as a line terminator".

### 3.4. Giới hạn kích thước

HTTP không đặt giới hạn cho độ dài một field hay cả header section. Nhưng server nhận header section lớn hơn mức nó muốn xử lý thì "MUST respond with an appropriate 4xx (Client Error) status code" ([RFC 9110 mục 5.4](https://www.rfc-editor.org/rfc/rfc9110#section-5.4)). Request target quá dài thì mã là 414 ([RFC 9112 mục 3](https://www.rfc-editor.org/rfc/rfc9112#section-3)). RFC 9112 khuyến nghị mọi bên hỗ trợ dòng request dài ít nhất 8000 byte.

nginx đọc phần đầu request vào bộ đệm theo ba tham số mặc định ([ngx_http_core_module.c dòng 3558-3571](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3558-L3571)). Đó là một bộ đệm đầu 1 KiB (`client_header_buffer_size`), tối đa 4 bộ đệm lớn 8 KiB (`large_client_header_buffers 4 8k`), và tối đa 1000 dòng field (`max_headers`). Mỗi khi đọc tới cuối bộ đệm hiện tại, nginx quyết định theo hai quy tắc ([ngx_http_request.c dòng 1651-1815](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1651-L1815)):

1. Đang ở giữa một dòng và phần dòng đã đọc đủ 8192 byte thì từ chối.
2. Ngoài ra, lấy thêm một bộ đệm 8 KiB nếu chưa dùng hết 4 bộ, không thì từ chối.

Khi lấy bộ đệm mới giữa một dòng, nginx chép phần dòng chưa xong sang đầu bộ đệm đó, để mỗi dòng luôn nằm liền trong một bộ đệm. Khi dòng trước kết thúc đúng ở cuối bộ đệm, nginx vẫn lấy bộ đệm mới nhưng không chép gì ([dòng 1723-1733](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1723-L1733)).

Lab dưới đây đổi từng kích thước một và đọc quyết định của nginx từ debug log. `large buffers` là số bộ đệm 8 KiB nginx đã lấy. `copied` là số byte của dòng dở dang được chép sang mỗi bộ đệm mới. Ba dòng `computed` cuối tính lại các con số đó bằng bash, độc lập với nginx.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The size limits of nginx's request head, with the defaults
# client_header_buffer_size 1k, large_client_header_buffers 4 8k and
# max_headers 1000. Each case sends one request with raw.py and changes one
# size. It prints the status line, the <title> of an error page, the large
# buffers nginx took and how many bytes of an unfinished line it copied into
# each (from the debug log), and the error log line, with each run of "a"
# written as <N x a>. The last lines compute the same sizes from the
# defaults. Needs no root:
#   unshare --user --map-root-user --net --mount bash fields_size.sh
export WEB_LOG=debug
. ./office.sh
. ./tlsnet.sh
. ./web.sh
web_start <<'CONF'
server {
    listen 80;
    server_name www.example.net;
    location / {
        return 200 "ok\n";
    }
}
CONF
a() { head -c $1 /dev/zero | tr '\0' a; }     # a N: N times "a"
field() { printf 'X-Big: %s\r\n' $(a $(($1 - 9))); }   # field LEN: one field line of LEN bytes with its CRLF
send() {                                      # send LABEL < REQUEST
    echo "== $1"
    : > /run/nginx/error.log
    ip netns exec laptop python3 raw.py www.example.net 80 --idle 0.3 --body 100 |
        grep -E '^(HTTP/|body:)' | sed -E 's/^body: .*<title>([^<]*)<.*/title: \1/; /^body:/d' || true
    echo "large buffers: $(grep -c 'large header alloc:' /run/nginx/error.log)," \
        "copied:" $(grep -o -E 'large header copy: [0-9]+' /run/nginx/error.log | sed 's/.* //')
    grep '\[info\]' /run/nginx/error.log | grep -v 'keepalive connection' |
        sed -E 's/^.* \[info\] [0-9]+#[0-9]+: \*[0-9]+ /error: /; s/ while reading .*//' |
        perl -pe 's/(a{20,})/"<" . length($1) . " x a>"/ge' || true
}
head1='GET / HTTP/1.1\r\nHost: www.example.net\r\n'
{ printf "$head1"; field 8192; printf '\r\n'; } | send '9a one field line of 8192 bytes'
{ printf "$head1"; field 8193; printf '\r\n'; } | send '9b one field line of 8193 bytes'
{ printf "$head1"; for i in $(seq 32); do field 1000; done; printf '\r\n'; } | send '9c 32 field lines of 1000 bytes'
{ printf "$head1"; for i in $(seq 33); do field 1000; done; printf '\r\n'; } | send '9d 33 field lines of 1000 bytes'
{ printf "$head1"; for i in $(seq 999); do printf 'X-N: 1\r\n'; done; printf '\r\n'; } | send '9e Host and 999 more lines'
{ printf "$head1"; for i in $(seq 1000); do printf 'X-N: 1\r\n'; done; printf '\r\n'; } | send '9f Host and 1000 more lines'
printf 'GET /%s HTTP/1.1\r\nHost: www.example.net\r\n\r\n' $(a $((8192 - 16))) | send '9g request line of 8192 bytes'
printf 'GET /%s HTTP/1.1\r\nHost: www.example.net\r\n\r\n' $(a $((8193 - 16))) | send '9h request line of 8193 bytes'
web_stop
n=$(printf "$head1" | wc -c)
echo "computed: request line and Host $n bytes, the 1k buffer keeps $((1024 - n)) bytes of the next line"
echo "computed: $((1024 - n)) = $(((1024 - n) / 8)) x 8 + $(((1024 - n) % 8)) for 8-byte lines;" \
    "an 8k buffer holds $((8192 / 1000)) lines of 1000 and $((8192 % 1000)) bytes of the next"
echo "computed: 4 large buffers hold $((4 * (8192 / 1000))) lines of 1000;" \
    "log text cap $((2048 - 300)) = 7 + $((2048 - 300 - 7)); $((8192 % 1000)) = 7 + $((8192 % 1000 - 7))"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash fields_size.sh
# -> == 9a one field line of 8192 bytes
# -> HTTP/1.1 200 OK\r\n
# -> large buffers: 2, copied: 985
# -> == 9b one field line of 8193 bytes
# -> HTTP/1.1 400 Bad Request\r\n
# -> title: 400 Request Header Or Cookie Too Large
# -> large buffers: 1, copied: 985
# -> error: client sent too long header line: "X-Big: <1741 x a>..."
# -> == 9c 32 field lines of 1000 bytes
# -> HTTP/1.1 200 OK\r\n
# -> large buffers: 4, copied: 985 192 192 192
# -> == 9d 33 field lines of 1000 bytes
# -> HTTP/1.1 400 Bad Request\r\n
# -> title: 400 Request Header Or Cookie Too Large
# -> large buffers: 4, copied: 985 192 192 192
# -> error: client sent too long header line: "X-Big: <185 x a>..."
# -> == 9e Host and 999 more lines
# -> HTTP/1.1 200 OK\r\n
# -> large buffers: 1, copied: 1
# -> == 9f Host and 1000 more lines
# -> HTTP/1.1 400 Bad Request\r\n
# -> title: 400 Request Header Or Cookie Too Large
# -> large buffers: 1, copied: 1
# -> error: client sent too many header lines
# -> == 9g request line of 8192 bytes
# -> HTTP/1.1 200 OK\r\n
# -> large buffers: 2, copied: 1024
# -> == 9h request line of 8193 bytes
# -> HTTP/1.1 414 Request-URI Too Large\r\n
# -> title: 414 Request-URI Too Large
# -> large buffers: 1, copied: 1024
# -> error: client sent too long URI
# -> computed: request line and Host 39 bytes, the 1k buffer keeps 985 bytes of the next line
# -> computed: 985 = 123 x 8 + 1 for 8-byte lines; an 8k buffer holds 8 lines of 1000 and 192 bytes of the next
# -> computed: 4 large buffers hold 32 lines of 1000; log text cap 1748 = 7 + 1741; 192 = 7 + 185
```

</details>

Từ hai quy tắc và cách chép trên suy ra các giới hạn thật:

- **Một dòng field tối đa 8192 byte, kể cả CRLF** (9a và 9b). Giới hạn không phụ thuộc chỗ dòng bắt đầu, vì dòng dở dang luôn được chép sang đầu một bộ đệm mới. Ở 9a, dòng 8192 byte lấp đúng bộ đệm lớn thứ nhất. Dòng trống cuối phần đầu cần chỗ mới, nên nginx lấy bộ đệm thứ hai mà không chép gì, và Output chỉ có một số `copied`.
- **Giới hạn của cả phần đầu không phải một số byte cố định** (9c và 9d). Mỗi bộ đệm 8 KiB chứa 8 dòng 1000 byte và 192 byte đầu của dòng thứ chín. 192 byte này được chép sang bộ đệm sau, nên phần cuối mỗi bộ đệm bị bỏ phí. 32 dòng vừa đủ 4 bộ đệm, còn dòng thứ 33 cần bộ thứ năm. Dòng log ghi "too long header line" dù dòng đó chỉ dài 1000 byte, vì cả hai quy tắc dẫn tới cùng một dòng log ([dòng 1438-1464](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1438-L1464)).
- **Dòng log chỉ in tối đa 1748 byte của dòng bị từ chối** (9b và 9d). nginx cắt phần in ra ở `NGX_MAX_ERROR_STR - 300` byte ([ngx_http_request.c dòng 1451-1455](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1451-L1455)), với `NGX_MAX_ERROR_STR` bằng 2048 ([ngx_log.h dòng 79](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_log.h#L79)). Ở 9b, 1748 byte đó là 7 byte `X-Big: ` và 1741 chữ `a`. Ở 9d, bộ đệm cuối chỉ có 192 byte đầu của dòng thứ 33, tức `X-Big: ` và 185 chữ `a`.
- **Tối đa 1000 dòng field** (9e và 9f), tính cả `Host`. Mỗi dòng `X-N: 1` dài 8 byte, nên 985 byte còn trống của bộ đệm 1 KiB chứa 123 dòng và 1 byte của dòng kế tiếp, đúng `copied: 1`.
- **Dòng request tối đa 8192 byte** (9g và 9h). Dài hơn thì nginx trả 414. Bộ đệm 1 KiB chỉ chứa 1024 byte đầu của dòng request, nên nginx chép cả 1024 byte sang bộ đệm lớn. Ở 9g, dòng request lấp đúng bộ đệm đó, nên dòng `Host` cần bộ đệm thứ hai, lấy mà không chép gì.

Khi header section quá lớn, nginx dùng mã nội bộ 494 ([ngx_http_request.h dòng 119](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.h#L119)). Trên dây mã này thành 400, với trang lỗi tên "Request Header Or Cookie Too Large" ([ngx_http_special_response.c dòng 513-524](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_special_response.c#L513-L524)). [RFC 6585 mục 5](https://www.rfc-editor.org/rfc/rfc6585#section-5) có mã riêng 431 (Request Header Fields Too Large) cho trường hợp này, nhưng server không bắt buộc phải dùng.

### 3.5. Set-Cookie và trailer

Hai loại field ở response không theo quy tắc chung của mục 3.2. `Set-Cookie` không gộp được thành một dòng. Trailer đi sau content nên chỉ tồn tại khi framing có chỗ cho nó.

`Set-Cookie` là ngoại lệ mà RFC 9110 mục 5.3 nêu tên: "Since it cannot be combined into a single field value, recipients ought to handle "Set-Cookie" as a special case". Lý do nằm ở cú pháp ngày của thuộc tính `Expires`, vốn có dấu phẩy ngay sau tên thứ trong tuần ([RFC 9110 mục 5.6.7](https://www.rfc-editor.org/rfc/rfc9110#section-5.6.7)). [RFC 6265 mục 3](https://www.rfc-editor.org/rfc/rfc6265#section-3) vì vậy viết: "Origin servers SHOULD NOT fold multiple Set-Cookie header fields into a single header field". Cookie sẽ có note riêng ở `network/application/http/cookie/`.

Lab dưới đây cho nginx gửi hai dòng `Set-Cookie` ở `/login`. Chương trình Python thứ nhất đọc hai dòng đó theo hai cách để so sánh. Cách thứ nhất đọc từng dòng một, như trình duyệt làm theo [RFC 6265 mục 5.2](https://www.rfc-editor.org/rfc/rfc6265#section-5.2). Cách thứ hai gộp hai dòng bằng `, `, tách lại theo dấu phẩy, rồi đọc từng mảnh theo cùng thuật toán. Ở `/report`, nginx gửi một trailer bằng `add_trailer`. Script in các byte cuối của response đó, cách curl hiển thị nó, và điều xảy ra khi request dùng HTTP/1.0.

<details>
<summary>Code (fields_cookie.py)</summary>

```python
#!/usr/bin/env python3
# Why two Set-Cookie field lines cannot be combined into one field value.
# Reads Set-Cookie lines as raw.py prints them and parses each value as a
# user agent does (RFC 6265 section 5.2; of the attributes only Expires,
# with the date rules of section 5.1.1). Then it joins the values with ", "
# as RFC 9110 section 5.3 allows for a list field, splits the result on ","
# as a list parser would, and parses each piece again.
#   ... | grep '^Set-Cookie:' | python3 fields_cookie.py
import re
import sys

months = 'jan feb mar apr may jun jul aug sep oct nov dec'.split()


def cookie_date(s):                           # True if s parses as a cookie-date
    found = set()
    for t in re.split(r'[\x09\x20-\x2f\x3b-\x40\x5b-\x60\x7b-\x7e]+', s):
        if 'time' not in found and re.match(r'\d{1,2}:\d{1,2}:\d{1,2}(\D|$)', t):
            found.add('time')
        elif 'day' not in found and re.match(r'\d{1,2}(\D|$)', t):
            found.add('day')
        elif 'month' not in found and t[:3].lower() in months:
            found.add('month')
        elif 'year' not in found and re.match(r'\d{2,4}(\D|$)', t):
            found.add('year')
    return len(found) == 4


def parse(s):                                 # one set-cookie-string
    pair, _, attrs = s.partition(';')
    name, eq, value = pair.partition('=')
    if not eq or not name.strip():
        return 'ignored, no cookie name before "="'
    out = 'cookie %s=%s' % (name.strip(), value.strip())
    expires = 'session cookie'
    for av in attrs.split(';'):
        key, _, val = av.partition('=')
        if key.strip().lower() != 'expires':
            continue
        if cookie_date(val.strip()):
            expires = 'expires ' + val.strip()
        else:
            expires = 'Expires=%s ignored, session cookie' % val.strip()
    return out + ', ' + expires


values = []
for line in sys.stdin:
    value = line.split(':', 1)[1].strip()
    values.append(re.sub(r'\\r\\n$', '', value))
print('%d field lines, parsed one by one:' % len(values))
for v in values:
    print('  ' + parse(v))
pieces = ', '.join(values).split(',')
print('joined with ", ", split on ",": %d pieces' % len(pieces))
for p in pieces:
    print('  "%s"' % p.strip())
    print('    ' + parse(p))
```

</details>

<details>
<summary>Code (fields_out.sh)</summary>

```bash
#!/bin/bash
# Two kinds of response fields that do not follow the plain header rules.
# /login sends two Set-Cookie field lines (add_header twice); fields_cookie.py
# shows what combining them would do. /report has a trailer field
# (add_trailer): raw.py shows the response parsed and the last bytes of it,
# then curl -i shows it, then the same request as HTTP/1.0. The debug log
# lines are nginx's chunked filter writing the chunk and the trailer. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash fields_out.sh
export WEB_LOG=debug
. ./office.sh
. ./tlsnet.sh
. ./web.sh
web_start <<'CONF'
server {
    listen 80;
    server_name www.example.net;
    location /login {
        add_header Set-Cookie "lang=en-US; Expires=Wed, 21 Oct 2026 07:28:00 GMT";
        add_header Set-Cookie "sid=31d4d96e407aad42; Path=/; HttpOnly";
        return 200 "welcome\n";
    }
    location /report {
        add_trailer X-Request-Time $request_time;
        return 200 "report\n";
    }
}
CONF
get() {                                       # get PATH VERSION [RAW_OPTIONS]: one request with raw.py
    printf 'GET %s HTTP/%s\r\nHost: www.example.net\r\n\r\n' $1 $2 |
        ip netns exec laptop python3 raw.py www.example.net 80 --idle 0.3 "${@:3}"
}
debug() {                                     # the chunk and trailer lines of the debug log
    lines=$(grep -E 'http (chunk|trailer):' /run/nginx/error.log | sed -E 's/^.* \*[0-9]+ /debug: /')
    echo "${lines:-debug: no chunk or trailer line}"
    : > /run/nginx/error.log
}
echo '== 10 GET /login'
get /login 1.1 | grep -E '^(HTTP/|Set-Cookie:)'
get /login 1.1 | grep '^Set-Cookie:' | python3 fields_cookie.py
: > /run/nginx/error.log
echo '== 11a GET /report HTTP/1.1'
get /report 1.1 | grep -E '^(HTTP/|Content-Length:|Transfer-Encoding:|Trailer|trailer:|body:)'
debug
echo '== 11b the same, the last bytes'
get /report 1.1 --hex | tail -n 5 | head -n 4
echo '== 11c curl -si'
ip netns exec laptop curl -si http://www.example.net/report | tr -d '\r' | grep -v -E '^(Server|Date|Content-Type):'
echo '== 11d GET /report HTTP/1.0'
: > /run/nginx/error.log
get /report 1.0 | grep -E '^(HTTP/|Content-Length:|Transfer-Encoding:|Trailer|trailer:|body:)'
debug
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash fields_out.sh
# -> == 10 GET /login
# -> HTTP/1.1 200 OK\r\n
# -> Set-Cookie: lang=en-US; Expires=Wed, 21 Oct 2026 07:28:00 GMT\r\n
# -> Set-Cookie: sid=31d4d96e407aad42; Path=/; HttpOnly\r\n
# -> 2 field lines, parsed one by one:
# ->   cookie lang=en-US, expires Wed, 21 Oct 2026 07:28:00 GMT
# ->   cookie sid=31d4d96e407aad42, session cookie
# -> joined with ", ", split on ",": 3 pieces
# ->   "lang=en-US; Expires=Wed"
# ->     cookie lang=en-US, Expires=Wed ignored, session cookie
# ->   "21 Oct 2026 07:28:00 GMT"
# ->     ignored, no cookie name before "="
# ->   "sid=31d4d96e407aad42; Path=/; HttpOnly"
# ->     cookie sid=31d4d96e407aad42, session cookie
# -> == 11a GET /report HTTP/1.1
# -> HTTP/1.1 200 OK\r\n
# -> Transfer-Encoding: chunked\r\n
# -> trailer: X-Request-Time: 0.000\r\n
# -> body: 7 bytes, chunked, chunk sizes 7 0: report\n
# -> debug: http chunk: 7
# -> debug: http trailer: "X-Request-Time: 0.000"
# -> == 11b the same, the last bytes
# -> 00a0  2d 61 6c 69 76 65 0d 0a 0d 0a 37 0d 0a 72 65 70  -alive....7..rep
# -> 00b0  6f 72 74 0a 0d 0a 30 0d 0a 58 2d 52 65 71 75 65  ort...0..X-Reque
# -> 00c0  73 74 2d 54 69 6d 65 3a 20 30 2e 30 30 30 0d 0a  st-Time: 0.000..
# -> 00d0  0d 0a                                            ..
# -> == 11c curl -si
# -> HTTP/1.1 200 OK
# -> Transfer-Encoding: chunked
# -> Connection: keep-alive
# ->
# -> report
# -> X-Request-Time: 0.000
# -> == 11d GET /report HTTP/1.0
# -> HTTP/1.1 200 OK\r\n
# -> Content-Length: 7\r\n
# -> body: 7 bytes, Content-Length 7: report\n
# -> debug: no chunk or trailer line
```

</details>

Đọc từng dòng thì ra hai cookie: `lang` có hạn dùng và `sid` là session cookie. Gộp lại rồi tách theo dấu phẩy thì ra ba mảnh, vì ngày trong `Expires` có dấu phẩy sau `Wed`. Mảnh đầu giữ được `lang` nhưng mất hạn dùng, nên `lang` thành session cookie mà không có lỗi nào được báo. Mảnh thứ hai không có dấu `=`, nên bị bỏ theo RFC 6265 mục 5.2. nginx tránh được lỗi này vì nó ghi mỗi `add_header` thành một dòng riêng ([ngx_http_header_filter_module.c dòng 587-610](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L587-L610)).

Trailer cần framing có chỗ sau content. Với HTTP/1.1, `add_trailer` buộc nginx bỏ `Content-Length` và chuyển sang mã hóa chunked, dù nó biết trước độ dài 7 byte. Việc đổi này nằm ở header filter chunked, một filter trong chuỗi ở mục 2.3 ([ngx_http_chunked_filter_module.c dòng 76-88](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_chunked_filter_module.c#L76-L88)). Hex dump ở ca 11b cho thấy thứ tự trên dây:

<div align="center">

| Offset | Byte | Ý nghĩa |
|:---|:---|:---|
| `0xa6`-`0xa9` | `0d 0a 0d 0a` | CRLF cuối dòng field cuối, rồi dòng trống kết thúc header section |
| `0xaa`-`0xac` | `37 0d 0a` | Kích thước chunk, viết bằng hex: 7 byte |
| `0xad`-`0xb3` | `72 65 70 6f 72 74 0a` | 7 byte content `report\n` |
| `0xb4`-`0xb5` | `0d 0a` | Kết thúc chunk |
| `0xb6`-`0xb8` | `30 0d 0a` | Chunk cuối, kích thước 0 |
| `0xb9`-`0xcf` | `X-Request-Time: 0.000` + `0d 0a` | Trailer field |
| `0xd0`-`0xd1` | `0d 0a` | Dòng trống kết thúc trailer section |

</div>

nginx không gửi field `Trailer` báo trước tên trailer, dù [RFC 9110 mục 6.6.2](https://www.rfc-editor.org/rfc/rfc9110#section-6.6.2) viết rằng bên gửi trailer "SHOULD generate a Trailer header field in the header section". curl 7.81 với `-i` in trailer ngay sau content, không có gì phân cách (ca 11c). Với request HTTP/1.0, không có mã hóa chunked nên nginx gửi `Content-Length: 7` và bỏ trailer mà không báo gì (ca 11d). Ở đây chính origin server bỏ trailer, vì framing của HTTP/1.0 không có chỗ cho nó. Trailer còn có thể bị bỏ trên đường đi, nên [RFC 9110 mục 6.5.1](https://www.rfc-editor.org/rfc/rfc9110#section-6.5.1) viết: "a server SHOULD NOT generate trailer fields that it believes are necessary for the user agent to receive".

## 4. Phương thức

Phương thức (method) là token đầu tiên của request, cho biết client muốn server làm gì với tài nguyên đích ([RFC 9110 mục 9.1](https://www.rfc-editor.org/rfc/rfc9110#section-9.1)). Token này phân biệt hoa thường, nên `GET` và `get` là hai phương thức khác nhau. Theo quy ước, các phương thức chuẩn viết hoa toàn bộ. RFC chỉ bắt buộc hai phương thức: "All general-purpose servers MUST support the methods GET and HEAD. All other methods are OPTIONAL."

### 4.1. An toàn, idempotent và cache được

Mỗi phương thức mang theo vài lời hứa về tác động của nó. Phần mềm tự động dựa vào các lời hứa đó để biết việc nào nó được làm mà không cần hỏi người dùng. RFC 9110 định nghĩa ba lời hứa:

- **An toàn (safe).** Ngữ nghĩa của phương thức về cơ bản là chỉ đọc: client không yêu cầu và không chờ server đổi trạng thái ([RFC 9110 mục 9.2.1](https://www.rfc-editor.org/rfc/rfc9110#section-9.2.1)). Nhờ vậy crawler và cơ chế tải trước (pre-fetching) gửi được request mà không sợ gây hại. Server vẫn có thể ghi access log, hay tính tiền quảng cáo khi có người bấm vào. RFC chỉ cần client không yêu cầu những việc đó.
- **Idempotent.** Gửi nhiều request giống hệt nhau có cùng tác động dự định lên server như gửi một lần ([RFC 9110 mục 9.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-9.2.2)). Lời hứa này cho phép client tự gửi lại request khi kết nối hỏng trước lúc nó đọc được response. Mục 4.3 cho thấy client thật dùng quyền này ra sao.
- **Cache được (cacheable).** Định nghĩa của phương thức cho phép cache lưu response và dùng lại ([RFC 9110 mục 9.2.3](https://www.rfc-editor.org/rfc/rfc9110#section-9.2.3)). RFC 9110 định nghĩa việc cache cho GET, HEAD và POST, "although the overwhelming majority of cache implementations only support GET and HEAD".

Bảng dưới đây dùng chữ *representation*. Đó là thông tin phản ánh trạng thái của một tài nguyên, ở dạng gửi được qua giao thức, gồm metadata và dữ liệu ([RFC 9110 mục 3.2](https://www.rfc-editor.org/rfc/rfc9110#section-3.2)). Một file HTML và bản nén gzip của nó là hai representation của cùng một tài nguyên. Tám phương thức đầu thuộc RFC 9110 mục 9.3, còn PATCH thuộc [RFC 5789 mục 2](https://www.rfc-editor.org/rfc/rfc5789#section-2). Cột cuối lấy từ câu về cache trong mục của từng phương thức, như "Responses to the PUT method are not cacheable" ([RFC 9110 mục 9.3.4](https://www.rfc-editor.org/rfc/rfc9110#section-9.3.4)).

<div align="center">

| Phương thức | Yêu cầu server | An toàn | Idempotent | Response cache được |
|:---|:---|:---:|:---:|:---|
| GET | Gửi representation hiện tại của tài nguyên | có | có | có |
| HEAD | Như GET, nhưng không gửi content | có | có | có |
| POST | Xử lý content của request theo ngữ nghĩa riêng của tài nguyên | không | không | chỉ khi có thời hạn dùng tường minh và `Content-Location` bằng target URI |
| PUT | Thay mọi representation hiện tại bằng content của request | không | có | không |
| DELETE | Gỡ liên kết giữa tài nguyên và chức năng hiện tại của nó | không | có | không |
| CONNECT | Mở tunnel tới server mà target chỉ tới | không | không | không |
| OPTIONS | Mô tả các tùy chọn giao tiếp của tài nguyên | có | có | không |
| TRACE | Gửi lại chính request đã nhận, để kiểm tra đường đi | có | có | không |
| PATCH | Áp một tập thay đổi lên tài nguyên | không | không | như POST |

</div>

Ba điểm trong bảng hay bị hiểu sai:

1. **Idempotent nói về trạng thái của server, không về response.** Lab ở mục 4.2 xóa cùng một file hai lần và nhận 204 rồi 404. Sau cả hai lần, file đều không còn. RFC 9110 mục 9.2.2 nói rõ lần lặp có cùng tác động, "though the response might differ".
2. **Idempotent không có nghĩa là an toàn.** PUT và DELETE vẫn đổi trạng thái của server, chỉ là đổi giống nhau dù gửi bao nhiêu lần. PUT mang toàn bộ trạng thái mới, nên gửi lại vẫn ra cùng kết quả. POST nhờ tài nguyên xử lý content theo cách riêng của nó, chẳng hạn đặt một đơn hàng, nên gửi lại có thể tạo đơn thứ hai.
3. **Ứng dụng phải giữ lời hứa an toàn.** Ứng dụng làm việc xóa qua một URL như `page?do=delete` thì "MUST disable or disallow that action when it is accessed using a safe request method" (RFC 9110 mục 9.2.1). Nếu không, một chương trình đi qua mọi link để kiểm tra hay đánh chỉ mục sẽ xóa dữ liệu.

### 4.2. Cách nginx xử lý từng phương thức

Lab dưới đây gửi request dạng byte thô từ laptop tới nginx, bằng chương trình gửi byte của mục 2.5. Mỗi ca chỉ đổi phương thức hoặc target của `GET /index.html HTTP/1.1`. Cấu hình nginx chia URI thành các block `location` theo tiền tố. Location `/` phục vụ file tĩnh. Location `/app/` tự trả 204 cho OPTIONS và thêm field `Allow` vào mọi response. Với mỗi ca, script in dòng status, field `Allow`, trạng thái kết nối sau 0.3 giây, dòng access log và các dòng error log của request. File helper đầu tiên được cả ba lab của mục này dùng chung. Lần chạy cuối lặp lại ca `FOO` với debug log.

<details>
<summary>Code (methods_send.sh)</summary>

```bash
#!/bin/bash
# Helpers of the method labs, sourced after office.sh, tlsnet.sh and web.sh.
#   req METHOD TARGET [FIELD_LINES]   print one request for www.example.net;
#                                     FIELD_LINES is extra header lines with \r\n
#   send LABEL [GREP_PATTERN] < REQUEST
# send sends the request from the laptop with raw.py and prints the response
# lines that match GREP_PATTERN (default: the status line). Then one line:
# the Allow field (or "Allow: (none)"), whether the connection was still
# open 0.3 s after the last response, and the method, target and status of
# each access log line. Last come the error log lines nginx wrote for this
# request, without the date, pid and client.
req() {
    printf '%s %s HTTP/1.1\r\nHost: www.example.net\r\n%b\r\n' "$1" "$2" "${3:-}"
}
send() {
    echo "== $1"
    errors=$(wc -l < /run/nginx/error.log)
    : > /run/nginx/access.log
    ip netns exec laptop python3 raw.py www.example.net 80 --idle 0.3 > /run/reply
    grep -E "${2:-^HTTP/}" /run/reply || true
    allow=$(grep -E '^Allow:' /run/reply || echo 'Allow: (none)')
    conn=closed
    if grep -q '^-- no data' /run/reply; then
        conn=open
    fi
    for wait in $(seq 50); do                 # a lingering close logs when the laptop's FIN arrives
        [ -s /run/nginx/access.log ] && break
        sleep 0.02
    done
    log=$(awk '{ printf "%s%s %s %s", (NR > 1 ? "; " : ""), $1, $2, $3 }' /run/nginx/access.log)
    echo "$allow | connection $conn | log: $log"
    tail -n +$((errors + 1)) /run/nginx/error.log | grep -v 'keepalive connection' |
        sed -E 's/^[0-9/]+ [0-9:]+ \[([a-z]+)\] [0-9]+#[0-9]+: \*[0-9]+ /error: [\1] /; s/, client: .*//' || true
}
```

</details>

<details>
<summary>Code (methods.sh)</summary>

```bash
#!/bin/bash
# Which status nginx gives each request method, and whether a 405 carries
# Allow. The web server has one static page, /index.html, in a location
# without WebDAV, and a location /app/ that answers OPTIONS itself and adds
# Allow to every response. Each case sends one request and changes only the
# method or the target of "GET /index.html HTTP/1.1". The last run repeats
# FOO with the debug log and prints the lines of the content phase. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash methods.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
. ./methods_send.sh
mkdir -p /run/www/app
printf '<h1>Example Net</h1>\n' > /run/www/index.html
printf '<h1>App</h1>\n' > /run/www/app/page.html
site() {
    cat <<'CONF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /app/ {
        add_header Allow "GET, HEAD, OPTIONS" always;
        if ($request_method = OPTIONS) {
            return 204;
        }
    }
}
CONF
}

web_start < <(site)
for m in GET HEAD POST PUT DELETE OPTIONS PATCH FOO get 'G(ET' TRACE; do
    req "$m" /index.html | send "$m /index.html"
done
printf 'CONNECT www.example.net:443 HTTP/1.1\r\nHost: www.example.net:443\r\n\r\n' |
    send 'CONNECT www.example.net:443'
req OPTIONS '*' | send 'OPTIONS *'
for m in OPTIONS PUT GET; do
    req $m /app/page.html | send "$m /app/page.html"
done
web_stop

WEB_LOG=debug web_start < <(site)
req FOO /index.html | send 'FOO /index.html, debug log' > /dev/null
grep -E 'http request line|content phase|finalize request: 405|special response' /run/nginx/error.log |
    sed -E 's/^.*\*[0-9]+ /debug: /'
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash methods.sh
# -> == GET /index.html
# -> HTTP/1.1 200 OK\r\n
# -> Allow: (none) | connection open | log: GET /index.html 200
# -> == HEAD /index.html
# -> HTTP/1.1 200 OK\r\n
# -> Allow: (none) | connection open | log: HEAD /index.html 200
# -> == POST /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: POST /index.html 405
# -> == PUT /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: PUT /index.html 405
# -> == DELETE /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: DELETE /index.html 405
# -> == OPTIONS /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: OPTIONS /index.html 405
# -> == PATCH /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: PATCH /index.html 405
# -> == FOO /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection open | log: FOO /index.html 405
# -> == get /index.html
# -> HTTP/1.1 400 Bad Request\r\n
# -> Allow: (none) | connection closed | log: - - 400
# -> error: [info] client sent invalid method while reading client request line
# -> == G(ET /index.html
# -> HTTP/1.1 400 Bad Request\r\n
# -> Allow: (none) | connection closed | log: - - 400
# -> error: [info] client sent invalid method while reading client request line
# -> == TRACE /index.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection closed | log: TRACE /index.html 405
# -> error: [info] client sent TRACE method while reading client request headers
# -> == CONNECT www.example.net:443
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: (none) | connection closed | log: CONNECT / 405
# -> error: [info] client sent CONNECT method while reading client request headers
# -> == OPTIONS *
# -> HTTP/1.1 400 Bad Request\r\n
# -> Allow: (none) | connection closed | log: - - 400
# -> error: [info] client sent invalid request while reading client request line
# -> == OPTIONS /app/page.html
# -> HTTP/1.1 204 No Content\r\n
# -> Allow: GET, HEAD, OPTIONS\r\n | connection open | log: OPTIONS /app/page.html 204
# -> == PUT /app/page.html
# -> HTTP/1.1 405 Not Allowed\r\n
# -> Allow: GET, HEAD, OPTIONS\r\n | connection open | log: PUT /app/page.html 405
# -> == GET /app/page.html
# -> HTTP/1.1 200 OK\r\n
# -> Allow: GET, HEAD, OPTIONS\r\n | connection open | log: GET /app/page.html 200
# -> debug: http request line: "FOO /index.html HTTP/1.1"
# -> debug: content phase: 11
# -> debug: content phase: 12
# -> debug: content phase: 13
# -> debug: content phase: 14
# -> debug: http finalize request: 405, "/index.html?" a:1, c:1
# -> debug: http special response: 405, "/index.html?"
```

</details>

Bảng dưới đây so kết quả với điều [RFC 9110 mục 9.1](https://www.rfc-editor.org/rfc/rfc9110#section-9.1) muốn. Mục này chỉ khuyên (SHOULD): 501 cho phương thức lạ hay chưa cài, 405 cho phương thức đã cài mà target không cho phép. Riêng field `Allow` trong response 405 là bắt buộc (MUST, mục 15.5.6). Mọi response 405 của lab đều thiếu `Allow`, trừ ở location `/app/`.

<div align="center">

| Ca | Status | Kết nối | RFC muốn | Khớp RFC |
|:---|:---|:---|:---|:---:|
| `GET`, `HEAD` | 200 | giữ | phải hỗ trợ | có |
| `POST` | 405 | giữ | 405 kèm `Allow`, vì file tĩnh không xử lý content | thiếu `Allow` |
| `PUT`, `DELETE` | 405 | giữ | 405 kèm `Allow`, vì nginx có cài nhưng location không cho phép | thiếu `Allow` |
| `OPTIONS`, `PATCH` | 405 | giữ | tùy cách đọc: 501 nếu coi là chưa cài cho file tĩnh, hoặc 405 kèm `Allow` | không, theo cả hai cách |
| `FOO` | 405 | giữ | 501, vì server không nhận ra phương thức | không |
| `get` | 400 | đóng | 501, vì `get` là token hợp lệ của một phương thức lạ | không |
| `G(ET` | 400 | đóng | 400, vì `(` không thuộc token ([RFC 9112 mục 3](https://www.rfc-editor.org/rfc/rfc9112#section-3)) | có |
| `TRACE` | 405 | đóng | RFC cho phép từ chối vì là phương thức tùy chọn, nhưng 405 phải kèm `Allow` | thiếu `Allow` |
| `CONNECT` | 405 | đóng | RFC cho phép từ chối, vì CONNECT "is intended for use in requests to a proxy" ([RFC 9110 mục 9.3.6](https://www.rfc-editor.org/rfc/rfc9110#section-9.3.6)) | thiếu `Allow` |
| `OPTIONS *` | 400 | đóng | không phải 400, vì asterisk-form là dạng hợp lệ dành cho OPTIONS hỏi cả server | không |
| `/app/` với OPTIONS, PUT, GET | 204, 405, 200 | giữ | `Allow` trong 405, nên có trong response OPTIONS | có |

</div>

nginx trả lời ở một trong bốn tầng, theo thứ tự request đi qua. Hình dưới đây là bốn tầng đó và các ca của lab dừng ở mỗi tầng.

<p align="center">
  <img src="images/http_method_layers.svg" alt="Bốn tầng nginx quyết định theo phương thức: parser dòng request, kiểm tra trước khi chọn location, rewrite phase của location, và các handler của content phase">
</p>

Cơ chế của từng tầng:

- **Parser dòng request.** Byte đầu của phương thức chỉ được là `A`-`Z`, `_` hoặc `-` ([ngx_http_parse.c dòng 155-157](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L155-L157)), các byte sau cũng vậy ([dòng 282-284](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L282-L284)). Tới dấu cách, nginx so token với bảng 16 tên nó biết, từ GET tới PROPPATCH ([dòng 162-279](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L162-L279)). Token không khớp tên nào, như `FOO`, mang giá trị `NGX_HTTP_UNKNOWN` ([ngx_http_request.c dòng 647](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L647)) và vẫn đi tiếp. `get` bị chặn vì chữ thường, `G(ET` vì dấu ngoặc. Token của RFC rộng hơn, gồm cả chữ thường, chữ số và các dấu như `!`, `+`, `.`, `~`. Sau phương thức, parser chỉ nhận `/`, chữ cái đầu của một scheme, hoặc dấu cách ([ngx_http_parse.c dòng 289-309](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L289-L309)). Vì vậy `OPTIONS *` cũng bị chặn ở đây, dù [RFC 9112 mục 3.2.4](https://www.rfc-editor.org/rfc/rfc9112#section-3.2.4) định nghĩa asterisk-form đúng cho request này.
- **Kiểm tra sau phần đầu, trước khi chọn location.** TRACE luôn bị từ chối ở đây ([ngx_http_request.c dòng 2086-2091](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2086-L2091)). CONNECT bị từ chối trừ khi request là HTTP/1.1 và cờ `allow_connect` được bật ([dòng 2077-2084](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2077-L2084)), mà không module nào của 1.30.9 bật cờ này. Vì vậy không cấu hình nào mở được hai phương thức này. Kết nối bị đóng vì cờ giữ kết nối chưa được bật ở thời điểm đó, giống các request bị từ chối ở mục 2.5.
- **Rewrite phase của location.** Directive `if` và `return` của module rewrite chạy ở phase này, trước content phase ([ngx_http_rewrite_module.c dòng 286-291](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_rewrite_module.c#L286-L291)). Ở `/app/`, `return 204` trả lời OPTIONS ngay tại đây, nên ca `OPTIONS /app/page.html` nhận 204 mà không tới content phase.
- **Content phase của location.** Location không có `return` hay `proxy_pass` thì nginx thử các handler theo thứ tự ở mục 2.3, bước 3: index, autoindex, dav, static. Handler nào không nhận request thì trả `NGX_DECLINED`, và nginx thử handler kế tiếp. Debug log của ca `FOO` cho thấy bốn bước đó, từ `content phase: 11` tới `14`. index và autoindex bỏ qua URI không kết thúc bằng `/`. dav bỏ qua phương thức không có trong `dav_methods`, mà directive này mặc định tắt ([ngx_http_dav_module.c dòng 150-152](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L150-L152)). Cuối cùng, static trả 405 cho mọi phương thức trừ GET, HEAD và POST ([ngx_http_static_module.c dòng 63-65](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L63-L65)). Nó cũng trả 405 cho POST khi target là một file thường ([dòng 217-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L217-L219)).

So với RFC 9110, nginx 1.30.9 lệch ở hai điểm. Thứ nhất, nó không bao giờ trả 501 cho một phương thức. Mục 9.1 khuyên 501 cho phương thức "unrecognized or not implemented", như `FOO` hay `get`. nginx trả 405 cho `FOO`, vì static handler chỉ kiểm tra "không phải GET, HEAD hay POST", và 400 cho `get`, vì parser chỉ nhận chữ hoa. Với PATCH hay OPTIONS trên file tĩnh, 405 cũng là một cách đọc được, nếu coi nginx đã biết hai tên này. Thứ hai, nginx không tự thêm `Allow` vào response 405 nào, dù [RFC 9110 mục 15.5.6](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.6) viết "The origin server MUST generate an Allow header field in a 405 response". Yêu cầu này bắt buộc, nên mọi 405 của lab ngoài `/app/` đều sai, dù đọc mục 9.1 theo cách nào. Tìm trong mã nguồn HTTP của nginx sẽ thấy cả hai điều:

<details>
<summary>Output</summary>

```bash
tar xzf nginx-1.30.9.tar.gz
grep -rn '"Allow"\|"allow"' nginx-1.30.9/src/http | LC_ALL=C sort
# -> nginx-1.30.9/src/http/modules/ngx_http_access_module.c:70:    { ngx_string("allow"),
# -> nginx-1.30.9/src/http/v2/ngx_http_v2_table.c:42:    { ngx_string("allow"), ngx_string("") },
grep -rn 'NGX_HTTP_NOT_IMPLEMENTED\|NGX_HTTP_LENGTH_REQUIRED' nginx-1.30.9/src/http | LC_ALL=C sort
# -> nginx-1.30.9/src/http/modules/ngx_http_dav_module.c:167:            return NGX_HTTP_NOT_IMPLEMENTED;
# -> nginx-1.30.9/src/http/ngx_http_request.c:2062:            ngx_http_finalize_request(r, NGX_HTTP_NOT_IMPLEMENTED);
# -> nginx-1.30.9/src/http/ngx_http_request.h:102:#define NGX_HTTP_LENGTH_REQUIRED           411
# -> nginx-1.30.9/src/http/ngx_http_request.h:142:#define NGX_HTTP_NOT_IMPLEMENTED           501
# -> nginx-1.30.9/src/http/ngx_http_special_response.c:445:            case NGX_HTTP_NOT_IMPLEMENTED:
```

</details>

Chữ `allow` chỉ có trong bảng tĩnh của HPACK và trong directive `allow` của module access, nên không chỗ nào tạo field `Allow`. Mã 501 chỉ được trả ở hai nơi: Transfer-Encoding lạ ([ngx_http_request.c dòng 2058-2063](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2058-L2063)) và PUT kèm `Content-Range` của dav ([ngx_http_dav_module.c dòng 164-168](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L164-L168)). Dòng 445 của `ngx_http_special_response.c` chỉ tắt việc giữ kết nối sau một 501. Mã 411 được định nghĩa nhưng không nơi nào trả nó. Phần WebDAV dưới đây dùng lại kết quả này.

Location `/app/` cho thấy cách sửa: `add_header Allow "GET, HEAD, OPTIONS" always`. Chữ `always` là bắt buộc. Không có nó, module headers chỉ thêm field vào response 200, 201, 204, 206, 301, 302, 303, 304, 307 và 308 ([ngx_http_headers_filter_module.c dòng 217-249](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_headers_filter_module.c#L217-L249)). Giá trị của `Allow` do người viết cấu hình tự khai, nginx không tự tính ra. Còn dòng status `405 Not Allowed` dùng reason phrase riêng của nginx ([ngx_http_header_filter_module.c dòng 92](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L92)), không phải "Method Not Allowed" của RFC. Điều này không hại gì, vì "A client SHOULD ignore the reason-phrase content" ([RFC 9112 mục 4](https://www.rfc-editor.org/rfc/rfc9112#section-4)).

Phần thứ hai đặt HEAD cạnh GET cho cùng một trang, rồi gửi GET có content. Script tính lại `Content-Length`, `Last-Modified` và `ETag` từ file bằng `stat`, `date` và `printf`. Một đoạn Python nhỏ trong script gửi HEAD lần nữa và đọc mọi byte tới khi server đóng kết nối.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# HEAD next to GET on the same page, and GET with content. Part 1 sends GET
# and then HEAD for /index.html with "Connection: close", prints the
# representation fields of both, and recomputes Content-Length,
# Last-Modified and ETag from the file. A second program then sends HEAD
# again, reads every byte until the server closes, and prints the length of
# each head line and the number of bytes after the head. Part 2 sends a GET
# with 5 bytes of content and a second GET behind it on one connection,
# then the same bytes without Content-Length, then the first case again
# with the debug log.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash methods_head.sh
export LC_ALL=C
. ./office.sh
. ./tlsnet.sh
. ./web.sh
. ./methods_send.sh
printf '<h1>Example Net</h1>\n' > /run/www/index.html
touch -d '2026-12-01 08:00:00 UTC' /run/www/index.html
site() {
    echo 'server { listen 80; server_name www.example.net; root /run/www; }'
}

web_start < <(site)
echo '# part 1: HEAD next to GET'
for m in GET HEAD; do
    echo "== $m /index.html"
    req $m /index.html 'Connection: close\r\n' |
        ip netns exec laptop python3 raw.py www.example.net 80 |
        grep -E '^(HTTP/|Content-Type|Content-Length|Last-Modified|ETag|Accept-Ranges|body|--)'
done
echo '== recomputed from the file'
size=$(stat -c %s /run/www/index.html)
mtime=$(stat -c %Y /run/www/index.html)
echo "size $size, mtime $mtime"
echo "Last-Modified: $(date -u -d @$mtime '+%a, %d %b %Y %H:%M:%S GMT')"
printf 'ETag: "%x-%x"\n' $mtime $size
echo '== HEAD, every byte until the server closes'
req HEAD /index.html 'Connection: close\r\n' | ip netns exec laptop python3 -c '
import socket, sys
s = socket.create_connection(("www.example.net", 80))
s.sendall(sys.stdin.buffer.read())
data = b""
while True:
    chunk = s.recv(65536)
    if not chunk:
        break
    data += chunk
head = data.index(b"\r\n\r\n") + 4
for line in data[:head].split(b"\r\n")[:-1]:
    print("%3d  %s" % (len(line) + 2, line.decode() or "(empty line)"))
print("received %d bytes, head %d bytes, after the head %d bytes" % (len(data), head, len(data) - head))
'

echo '# part 2: GET with content'
{ req GET /index.html 'Content-Length: 5\r\n'; printf hello; req GET /index.html; } |
    send 'GET, Content-Length: 5, hello, then GET' '^(HTTP/|body)'
{ req GET /index.html; printf hello; req GET /index.html; } |
    send 'GET, no Content-Length, hello, then GET' '^(HTTP/|body)'
web_stop

WEB_LOG=debug web_start < <(site)
{ req GET /index.html 'Content-Length: 5\r\n'; printf hello; req GET /index.html; } |
    send 'GET, Content-Length: 5, hello, then GET, debug log' > /dev/null
grep -E 'http request line|http header: "Content-Length|set discard body' /run/nginx/error.log |
    sed -E 's/^.*\*[0-9]+ /debug: /'
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash methods_head.sh
# -> # part 1: HEAD next to GET
# -> == GET /index.html
# -> HTTP/1.1 200 OK\r\n
# -> Content-Type: text/html\r\n
# -> Content-Length: 21\r\n
# -> Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT\r\n
# -> ETag: "6b0e7e80-15"\r\n
# -> Accept-Ranges: bytes\r\n
# -> body: 21 bytes, Content-Length 21: <h1>Example Net</h1>\n
# -> -- server closed the connection
# -> == HEAD /index.html
# -> HTTP/1.1 200 OK\r\n
# -> Content-Type: text/html\r\n
# -> Content-Length: 21\r\n
# -> Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT\r\n
# -> ETag: "6b0e7e80-15"\r\n
# -> Accept-Ranges: bytes\r\n
# -> body: none (HEAD)
# -> -- server closed the connection
# -> == recomputed from the file
# -> size 21, mtime 1796112000
# -> Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# -> ETag: "6b0e7e80-15"
# -> == HEAD, every byte until the server closes
# ->  17  HTTP/1.1 200 OK
# ->  22  Server: nginx/1.30.9
# ->  37  Date: Mon, 21 Dec 2026 19:23:58 GMT
# ->  25  Content-Type: text/html
# ->  20  Content-Length: 21
# ->  46  Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->  19  Connection: close
# ->  21  ETag: "6b0e7e80-15"
# ->  22  Accept-Ranges: bytes
# ->   2  (empty line)
# -> received 231 bytes, head 231 bytes, after the head 0 bytes
# -> # part 2: GET with content
# -> == GET, Content-Length: 5, hello, then GET
# -> HTTP/1.1 200 OK\r\n
# -> body: 21 bytes, Content-Length 21: <h1>Example Net</h1>\n
# -> HTTP/1.1 200 OK\r\n
# -> body: 21 bytes, Content-Length 21: <h1>Example Net</h1>\n
# -> Allow: (none) | connection open | log: GET /index.html 200; GET /index.html 200
# -> == GET, no Content-Length, hello, then GET
# -> HTTP/1.1 200 OK\r\n
# -> body: 21 bytes, Content-Length 21: <h1>Example Net</h1>\n
# -> HTTP/1.1 400 Bad Request\r\n
# -> body: 157 bytes, Content-Length 157: <html>\r\n<head><title>400 Bad Request</title></head>\r\n<body>\r\n<ce...
# -> Allow: (none) | connection closed | log: GET /index.html 200; - - 400
# -> error: [info] client sent invalid method while reading client pipelined request line
# -> debug: http request line: "GET /index.html HTTP/1.1"
# -> debug: http header: "Content-Length: 5"
# -> debug: http set discard body
# -> debug: http request line: "GET /index.html HTTP/1.1"
# -> debug: http set discard body
```

</details>

Kết quả của phần HEAD:

- **Năm field `Content-Type`, `Content-Length`, `Last-Modified`, `ETag` và `Accept-Ranges` giống hệt nhau giữa GET và HEAD.** RFC 9110 mục 9.3.2 muốn vậy: server "SHOULD send the same header fields" như khi phương thức là GET. Static handler đặt các field này trước khi gửi phần đầu, cho cả hai phương thức ([ngx_http_static_module.c dòng 229-241](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L229-L241)). Ba dòng tính lại từ file khớp với response: kích thước 21 byte là 0x15, mtime 1796112000 là 0x6b0e7e80, nên ETag là `"6b0e7e80-15"`. Mục 7 nói kỹ về ETag.
- **Không có byte content nào.** Header filter chính, filter chạy cuối trong chuỗi header filter ở mục 2.3, đánh dấu request HEAD là chỉ cần phần đầu ([ngx_http_header_filter_module.c dòng 190-192](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L190-L192)). Static handler trả về ngay sau khi gửi phần đầu ([ngx_http_static_module.c dòng 255-259](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L255-L259)), nên file không được đọc. Đoạn Python đọc tới khi đóng kết nối nhận 231 byte, tất cả là phần đầu. 231 là tổng độ dài các dòng nó in, mỗi dòng tính cả CRLF.
- **`Content-Length: 21` của HEAD là độ dài content mà GET sẽ gửi.** [RFC 9110 mục 8.6](https://www.rfc-editor.org/rfc/rfc9110#section-8.6) chỉ cho server gửi field này trong response HEAD khi giá trị đúng bằng con số đó. Client biết response HEAD kết thúc ở dòng trống, bất kể field nào có mặt ([RFC 9112 mục 6.3](https://www.rfc-editor.org/rfc/rfc9112#section-6.3) quy tắc 1).

Kết quả của phần GET có content:

- **Có `Content-Length: 5`: hai response 200 trên cùng kết nối.** Static handler gọi hàm bỏ content của request trước khi gửi file ([ngx_http_static_module.c dòng 221-225](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L221-L225)). Dòng debug `http set discard body` đến từ hàm đó ([ngx_http_request_body.c dòng 660](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request_body.c#L660)). 5 byte `hello` đã nằm sẵn trong bộ đệm và bị đọc bỏ ([dòng 670-682](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request_body.c#L670-L682)), nên request kế tiếp được đọc đúng là `GET /index.html HTTP/1.1`. RFC 9110 mục 9.3.1 cho phép cả cách này lẫn việc từ chối: content trong GET "has no generally defined semantics", và có thể khiến server từ chối vì nguy cơ request smuggling.
- **Bỏ `Content-Length`: 200 rồi 400.** Request không có `Content-Length` lẫn `Transfer-Encoding` thì không có content (RFC 9112 mục 6.3 quy tắc 7). Vì vậy `hello` là đầu của request kế tiếp, và byte `h` không qua được kiểm tra byte đầu của phương thức. Chỉ bớt một field mà ranh giới giữa hai request đổi theo. Framing quyết định request sau bắt đầu ở đâu, không phải phương thức.

Phần thứ ba bật WebDAV, phần mở rộng của HTTP để sửa file trên server, cho location `/upload/` (`dav_methods PUT DELETE`). Script theo một file từ lúc tạo tới lúc xóa. Sau mỗi thay đổi, nó in file trên đĩa của server: kích thước, quyền và các byte.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# PUT and DELETE on a WebDAV location of nginx: the life of one file,
# /upload/notes/todo.txt, from creation to deletion, then PUT with empty
# content (no Content-Length, Content-Length: 0) and chunked content, PUT to
# a collection, and a method the location does not allow. Each request goes from the laptop with raw.py; after each change
# the script prints the file as it is on the server's disk. Needs no root:
#   unshare --user --map-root-user --net --mount bash methods_dav.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
. ./methods_send.sh
mkdir -p /run/www/upload
on_disk() {                                   # on_disk PATH: size, mode and bytes of the file, or "absent"
    if [ -e "$1" ]; then
        echo "disk: $(stat -c '%s bytes, mode %a' "$1"), $(python3 -c 'import sys; print(open(sys.argv[1], "rb").read())' "$1")"
    else
        echo 'disk: absent'
    fi
}
put() {                                       # put TARGET CONTENT: PUT with Content-Length
    printf 'PUT %s HTTP/1.1\r\nHost: www.example.net\r\nContent-Length: %d\r\n\r\n%s' "$1" ${#2} "$2"
}
show='^(HTTP/|Location|body)'
file=/run/www/upload/notes/todo.txt
web_start <<'CONF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /upload/ {
        dav_methods PUT DELETE;
        create_full_put_path on;
    }
}
CONF
put /upload/notes/todo.txt 'buy milk
' | send 'PUT, file absent' "$show"
on_disk $file
put /upload/notes/todo.txt 'buy bread
' | send 'PUT again, file present' "$show"
on_disk $file
req GET /upload/notes/todo.txt | send 'GET' "$show"
req DELETE /upload/notes/todo.txt | send 'DELETE' "$show"
on_disk $file
req GET /upload/notes/todo.txt | send 'GET after DELETE' "$show"
req DELETE /upload/notes/todo.txt | send 'DELETE again' "$show"
req PUT /upload/notes/todo.txt | send 'PUT, no Content-Length, no content' "$show"
on_disk $file
put /upload/notes/todo.txt '' | send 'PUT, Content-Length: 0' "$show"
on_disk $file
req PUT /upload/notes/todo.txt 'Transfer-Encoding: chunked\r\n' | { cat; printf '4\r\nbuy \r\n5\r\neggs\n\r\n0\r\n\r\n'; } |
    send 'PUT, chunked, no Content-Length' "$show"
on_disk $file
put /upload/notes/ 'x' | send 'PUT to a collection' "$show"
req POST /upload/notes/todo.txt | send 'POST, not in dav_methods' "$show"
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash methods_dav.sh
# -> == PUT, file absent
# -> HTTP/1.1 201 Created\r\n
# -> Location: http://www.example.net/upload/notes/todo.txt\r\n
# -> body: 0 bytes, Content-Length 0: 
# -> Allow: (none) | connection open | log: PUT /upload/notes/todo.txt 201
# -> disk: 9 bytes, mode 600, b'buy milk\n'
# -> == PUT again, file present
# -> HTTP/1.1 204 No Content\r\n
# -> body: none (204)
# -> Allow: (none) | connection open | log: PUT /upload/notes/todo.txt 204
# -> disk: 10 bytes, mode 600, b'buy bread\n'
# -> == GET
# -> HTTP/1.1 200 OK\r\n
# -> body: 10 bytes, Content-Length 10: buy bread\n
# -> Allow: (none) | connection open | log: GET /upload/notes/todo.txt 200
# -> == DELETE
# -> HTTP/1.1 204 No Content\r\n
# -> body: none (204)
# -> Allow: (none) | connection open | log: DELETE /upload/notes/todo.txt 204
# -> disk: absent
# -> == GET after DELETE
# -> HTTP/1.1 404 Not Found\r\n
# -> body: 153 bytes, Content-Length 153: <html>\r\n<head><title>404 Not Found</title></head>\r\n<body>\r\n<cent...
# -> Allow: (none) | connection open | log: GET /upload/notes/todo.txt 404
# -> error: [error] open() "/run/www/upload/notes/todo.txt" failed (2: No such file or directory)
# -> == DELETE again
# -> HTTP/1.1 404 Not Found\r\n
# -> body: 153 bytes, Content-Length 153: <html>\r\n<head><title>404 Not Found</title></head>\r\n<body>\r\n<cent...
# -> Allow: (none) | connection open | log: DELETE /upload/notes/todo.txt 404
# -> error: [error] lstat() "/run/www/upload/notes/todo.txt" failed (2: No such file or directory)
# -> == PUT, no Content-Length, no content
# -> HTTP/1.1 500 Internal Server Error\r\n
# -> body: 177 bytes, Content-Length 177: <html>\r\n<head><title>500 Internal Server Error</title></head>\r\n<...
# -> Allow: (none) | connection closed | log: PUT /upload/notes/todo.txt 500
# -> error: [error] PUT request body must be in a file
# -> disk: absent
# -> == PUT, Content-Length: 0
# -> HTTP/1.1 201 Created\r\n
# -> Location: http://www.example.net/upload/notes/todo.txt\r\n
# -> body: 0 bytes, Content-Length 0: 
# -> Allow: (none) | connection open | log: PUT /upload/notes/todo.txt 201
# -> disk: 0 bytes, mode 600, b''
# -> == PUT, chunked, no Content-Length
# -> HTTP/1.1 204 No Content\r\n
# -> body: none (204)
# -> Allow: (none) | connection open | log: PUT /upload/notes/todo.txt 204
# -> disk: 9 bytes, mode 600, b'buy eggs\n'
# -> == PUT to a collection
# -> HTTP/1.1 409 Conflict\r\n
# -> body: 151 bytes, Content-Length 151: <html>\r\n<head><title>409 Conflict</title></head>\r\n<body>\r\n<cente...
# -> Allow: (none) | connection open | log: PUT /upload/notes/ 409
# -> error: [error] cannot PUT to a collection
# -> == POST, not in dav_methods
# -> HTTP/1.1 405 Not Allowed\r\n
# -> body: 157 bytes, Content-Length 157: <html>\r\n<head><title>405 Not Allowed</title></head>\r\n<body>\r\n<ce...
# -> Allow: (none) | connection open | log: POST /upload/notes/todo.txt 405
```

</details>

Đi theo file qua từng bước:

- **PUT khi file chưa có: 201, `Location` tuyệt đối, `Content-Length: 0`.** RFC 9110 mục 9.3.4 buộc server trả 201 khi PUT tạo representation mới. Module dav đọc content vào một file tạm ([ngx_http_dav_module.c dòng 170-180](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L170-L180)), rồi chọn 201 hay 204 tùy file đích đã có hay chưa ([dòng 242-246](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L242-L246)). Với 201, nó thêm `Location` là URI của file ([dòng 287-294](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L287-L294)). Header filter đổi `Location` bắt đầu bằng `/` thành URI tuyệt đối dựng từ `Host`, vì `absolute_redirect` mặc định bật ([ngx_http_header_filter_module.c dòng 331-345](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L331-L345)). Thư mục `notes/` chưa có, và `create_full_put_path on` cho phép tạo nó. Quyền 600 là mặc định của `dav_access` ([ngx_http_dav_module.c dòng 1165](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L1165)).
- **PUT lần hai: 204, file mang nội dung mới.** RFC cho phép 200 hoặc 204 khi PUT thay representation đã có. nginx luôn trả 204.
- **DELETE: 204, rồi DELETE lần nữa: 404.** Lần đầu xóa file ([ngx_http_dav_module.c dòng 395-399](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L395-L399)). Lần hai không thấy file (`lstat() ... failed`), nên trả 404. Đây là ví dụ idempotent của mục 4.1: response khác nhau, trạng thái như nhau.
- **PUT không có `Content-Length` lẫn content: 500.** Theo RFC 9112 mục 6.3 quy tắc 7, request này có content dài 0. Nó giống hệt ca `Content-Length: 0` ngay sau đó, vốn nhận 201 và một file rỗng. nginx không đọc content khi request không khai độ dài, nên không tạo file tạm ([ngx_http_request_body.c dòng 82-86](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request_body.c#L82-L86)). Module dav lại chỉ nhận content nằm trong file, nên ghi `PUT request body must be in a file` và trả 500 ([ngx_http_dav_module.c dòng 223-227](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L223-L227)). Đây là một chỗ lệch nhỏ của nginx. Cũng không phải 411 (Length Required), vì như lệnh tìm ở trên cho thấy, không nơi nào trả mã đó.
- **PUT chunked, không có `Content-Length`: 204, file 9 byte.** Hai chunk 4 byte `buy ` và 5 byte `eggs\n` ghép thành file. RFC 9112 mục 6.3 cho server quyền trả 411 cho request có content mà thiếu `Content-Length`. nginx không dùng quyền đó.
- **PUT vào một collection: 409** ([ngx_http_dav_module.c dòng 158-162](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L158-L162)). Collection là khái niệm thư mục của WebDAV, ở đây là target kết thúc bằng `/`.
- **POST: 405, không có `Allow`.** POST không nằm trong `dav_methods`, nên dav bỏ qua và static handler từ chối như ở phần thứ nhất. Module dav cũng không thêm `Allow`.

### 4.3. Tự động gửi lại request

RFC 9110 mục 9.2.2 đặt ba quy tắc cho việc tự gửi lại:

- Client "SHOULD NOT automatically retry a request with a non-idempotent method", trừ khi nó biết request thật ra idempotent, hoặc biết request gốc chưa được áp dụng.
- Proxy "MUST NOT automatically retry non-idempotent requests".
- Client "SHOULD NOT automatically retry a failed automatic retry".

Client muốn gửi lại vì kết nối được giữ để dùng cho nhiều request (persistent connection, hay keep-alive). [RFC 9112 mục 9.5](https://www.rfc-editor.org/rfc/rfc9112#section-9.5) viết: "A client, server, or proxy MAY close the transport connection at any time". Client có thể bắt đầu gửi request đúng lúc server quyết định đóng kết nối đang rảnh. Khi đó client chỉ thấy kết nối chết, không biết server đã xử lý request hay chưa. RFC 9110 mục 9.2.2 mô tả một "riskier approach" mà vài client chọn: tự gửi lại cả POST nếu kết nối đóng trước khi nhận được byte nào của response, "particularly if an idle persistent connection was used".

Lab dưới đây dựng ca xấu nhất của tình huống đó. Server là một chương trình Python nhỏ trên máy web, port 80. Nó trả lời mọi request trừ `/b`. Với `/b`, nó đọc hết request, ghi log là đã xử lý, rồi đóng kết nối mà không gửi byte nào. Log của server, mỗi request một dòng, là bằng chứng request nào đã được áp dụng. Nhãn của mỗi ca trong Output ghi ca gốc của nó, như `as 2`, hay `same` cho ca ngay trước. Ca đó chỉ đổi một đầu vào so với ca gốc. Các đầu vào là phương thức của `/b`, loại kết nối chở `/b` (dùng lại hay mới), lần gửi lại có chết nữa không, và cách server đóng kết nối (FIN hay RST).

Phần thứ nhất dùng curl. Mỗi ca chạy một tiến trình curl trên laptop, gửi `GET /a` rồi `GET /b` hoặc `POST /b` với content `order=42`. Vì vậy `/b` đi trên kết nối mà `/a` để lại, trừ khi server đã đóng kết nối đó.

<details>
<summary>Code (retry_server.py)</summary>

```python
#!/usr/bin/env python3
# A web server on port 80 that answers every request except the one for
# /b, which it reads completely, logs as processed, and then drops: it
# closes the connection without sending a single byte of a response.
#   python3 retry_server.py MODE CLOSE
#   MODE  reused: /b is dropped only when it arrives on a connection that
#                 already carried a request; responses keep the connection
#                 open (Content-Length, no Connection: close)
#         always: /b is dropped on every connection, also on a new one
#         close:  like always, and every response carries Connection: close,
#                 so every request comes on a new connection
#   CLOSE fin: close() sends FIN; rst: SO_LINGER 0, so close() sends RST
# One log line per request on stdout, written before the server answers or
# drops it: connection number, the client's port, request number on that
# connection, method, path, body, and what the server did with it.
# GET / is a page whose script fetches /a, then /b (POST with ?m=POST).
import socket
import socketserver
import struct
import sys
import threading

mode, close_how = sys.argv[1], sys.argv[2]
lock = threading.Lock()
conn_count = 0

page = b"""<!DOCTYPE html>
<html><head><title>orders</title><link rel="icon" href="data:,"></head>
<body><p id="out">running</p>
<script>
const method = new URLSearchParams(location.search).get('m');
async function get(name, opt) {
  try {
    const r = await fetch(name, opt);
    return name + ': ' + r.status + ' ' + (await r.text()).trim();
  } catch (e) {
    return name + ': ' + e;
  }
}
async function run() {
  const a = await get('/a', {});
  let opt = {};
  if (method === 'POST') {
    opt = {method: 'POST', body: 'order=42'};
  }
  const b = await get('/b', opt);
  document.getElementById('out').textContent = a + ' | ' + b;
}
run();
</script></body></html>
"""


def log(text):
    with lock:
        print(text, flush=True)


def read_request(sock, buf):
    # one request (head and Content-Length body), or None at end of stream
    while b"\r\n\r\n" not in buf:
        data = sock.recv(65536)
        if not data:
            return None
        buf += data
    head, buf = buf.split(b"\r\n\r\n", 1)
    lines = head.decode("latin-1").split("\r\n")
    method, target, _ = lines[0].split(" ", 2)
    length = 0
    for line in lines[1:]:
        name, value = line.split(":", 1)
        if name.strip().lower() == "content-length":
            length = int(value)
    while len(buf) < length:
        buf += sock.recv(65536)
    return method, target.split("?")[0], buf[:length], buf[length:]


class handler(socketserver.BaseRequestHandler):
    def handle(self):
        global conn_count
        with lock:
            conn_count += 1
            conn = conn_count
        sock = self.request
        buf = b""
        req = 0
        while True:
            got = read_request(sock, buf)
            if got is None:
                return
            method, path, body, buf = got
            req += 1
            text = (f"conn {conn} port {self.client_address[1]} req {req} "
                    f"{method} {path} body={body.decode()!r}")
            if path == "/b" and (mode != "reused" or req >= 2):
                log(f"{text} -> processed, closed ({close_how.upper()}) without a response")
                if close_how == "rst":
                    sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                    struct.pack("ii", 1, 0))
                sock.close()
                return
            status = "200 OK"
            content = f"{method} {path} served on conn {conn} req {req}\n".encode()
            kind = "text/plain"
            if path == "/":
                content = page
                kind = "text/html"
            elif path not in ("/a", "/b"):
                status = "404 Not Found"
                content = b"not found\n"
            extra = ""
            if mode == "close":
                extra = "Connection: close\r\n"
            log(f"{text} -> {status.split()[0]}")
            sock.sendall(f"HTTP/1.1 {status}\r\nContent-Type: {kind}\r\n"
                         f"Content-Length: {len(content)}\r\n{extra}\r\n".encode()
                         + content)
            if mode == "close":
                sock.close()
                return


class server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


server(("0.0.0.0", 80), handler).serve_forever()
```

</details>

<details>
<summary>Code (retry_curl.sh)</summary>

```bash
#!/bin/bash
# What curl does when a request dies before any byte of its response:
# retry or not, by method and by whether the connection was reused. Each
# case starts a fresh retry_server.py on the web server, runs one curl
# process on the laptop, prints curl's own decision lines (-v), the
# server's log (what it read and applied), and a summary.
#   unshare --user --map-root-user --net --mount bash retry_curl.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir -p /run/retry
url=http://www.example.net

case_run() {                                  # case_run TITLE MODE CLOSE CURL_ARGS...
    echo "== $1"
    ip netns exec web python3 retry_server.py $2 $3 > /run/retry/server.log &
    srv=$!
    until ip netns exec web ss -Htln 'sport = :80' | grep -q LISTEN; do sleep 0.05; done
    shift 3
    rc=0
    ip netns exec laptop curl -sS -v "$@" 2> /run/retry/curl.err || rc=$?
    grep -E '^(\* (Re-using|Connection died|Recv failure|Empty reply)|curl: \()' /run/retry/curl.err || true
    kill $srv
    wait $srv || true
    cat /run/retry/server.log
    echo "summary: curl exit $rc, retries $(grep -c 'retrying a fresh connect' /run/retry/curl.err)," \
        "server read /b $(grep -c ' /b ' /run/retry/server.log) times"
}

case_run '1. GET /a, GET /b; /b dropped on a reused connection, FIN' reused fin \
    -o /dev/null $url/a -o /dev/null $url/b
case_run '2. same, POST /b' reused fin \
    -o /dev/null $url/a --next -o /dev/null -d order=42 $url/b
case_run '3. same, every request on a new connection' close fin \
    -o /dev/null $url/a --next -o /dev/null -d order=42 $url/b
case_run '4. as 2, /b dropped on the new connection too' always fin \
    -o /dev/null $url/a --next -o /dev/null -d order=42 $url/b
case_run '5. as 2, RST' reused rst \
    -o /dev/null $url/a --next -o /dev/null -d order=42 $url/b
case_run '6. as 3, RST' close rst \
    -o /dev/null $url/a --next -o /dev/null -d order=42 $url/b
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash retry_curl.sh
# -> == 1. GET /a, GET /b; /b dropped on a reused connection, FIN
# -> * Re-using existing connection! (#0) with host www.example.net
# -> * Connection died, retrying a fresh connect (retry count: 1)
# -> conn 1 port 50506 req 1 GET /a body='' -> 200
# -> conn 1 port 50506 req 2 GET /b body='' -> processed, closed (FIN) without a response
# -> conn 2 port 50512 req 1 GET /b body='' -> 200
# -> summary: curl exit 0, retries 1, server read /b 2 times
# -> == 2. same, POST /b
# -> * Re-using existing connection! (#0) with host www.example.net
# -> * Connection died, retrying a fresh connect (retry count: 1)
# -> conn 1 port 50520 req 1 GET /a body='' -> 200
# -> conn 1 port 50520 req 2 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> conn 2 port 50522 req 1 POST /b body='order=42' -> 200
# -> summary: curl exit 0, retries 1, server read /b 2 times
# -> == 3. same, every request on a new connection
# -> * Empty reply from server
# -> curl: (52) Empty reply from server
# -> conn 1 port 50536 req 1 GET /a body='' -> 200
# -> conn 2 port 50552 req 1 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> summary: curl exit 52, retries 0, server read /b 1 times
# -> == 4. as 2, /b dropped on the new connection too
# -> * Re-using existing connection! (#0) with host www.example.net
# -> * Connection died, retrying a fresh connect (retry count: 1)
# -> * Empty reply from server
# -> curl: (52) Empty reply from server
# -> conn 1 port 50570 req 1 GET /a body='' -> 200
# -> conn 1 port 50570 req 2 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> conn 2 port 50572 req 1 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> summary: curl exit 52, retries 1, server read /b 2 times
# -> == 5. as 2, RST
# -> * Re-using existing connection! (#0) with host www.example.net
# -> * Recv failure: Connection reset by peer
# -> * Connection died, retrying a fresh connect (retry count: 1)
# -> conn 1 port 50582 req 1 GET /a body='' -> 200
# -> conn 1 port 50582 req 2 POST /b body='order=42' -> processed, closed (RST) without a response
# -> conn 2 port 50586 req 1 POST /b body='order=42' -> 200
# -> summary: curl exit 0, retries 1, server read /b 2 times
# -> == 6. as 3, RST
# -> * Recv failure: Connection reset by peer
# -> curl: (56) Recv failure: Connection reset by peer
# -> conn 1 port 50600 req 1 GET /a body='' -> 200
# -> conn 2 port 50608 req 1 POST /b body='order=42' -> processed, closed (RST) without a response
# -> summary: curl exit 56, retries 0, server read /b 1 times
```

</details>

Ca 1 và ca 2 chỉ khác phương thức, và kết quả giống hệt nhau. curl gửi lại `POST /b` trên kết nối mới, server áp dụng `order=42` hai lần, còn curl thoát với mã 0. Người dùng không có cách nào biết đơn hàng đã được đặt hai lần. Quyết định nằm trong `Curl_retry_request()` ([lib/transfer.c dòng 1797-1866](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1797-L1866)). Điều kiện ở dòng 1809-1813 có bốn vế, nhưng hai vế luôn đúng với HTTP. Vế thứ ba đúng vì giao thức thuộc `PROTO_FAMILY_HTTP`. Vế thứ tư so `rtspreq` với `RTSPREQ_RECEIVE`, mà với HTTP `rtspreq` giữ giá trị mặc định `RTSPREQ_OPTIONS` ([lib/url.c dòng 522](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L522)). Hai vế có tác dụng là:

- chưa nhận byte nào của response (`data->req.bytecount + data->req.headerbytecount == 0`);
- kết nối là kết nối dùng lại (`conn->bits.reuse`).

Hàm không xem phương thức ở đâu cả. Comment trong mã nói rõ ý định: kết nối "was left alive when we were done using it before, but that was closed when we wanted to read from it again. Bad luck. Retry the same request on a fresh connect!" Content của POST được gửi lại từ cùng bộ đệm, vì hàm tua lại dữ liệu gửi đi không làm gì với content truyền qua `-d` ([lib/transfer.c dòng 436-437](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L436-L437)).

Các ca còn lại:

- **Ca 3, kết nối mới.** Server gửi `Connection: close` sau `/a`, nên `/b` đi trên kết nối mới và curl không gửi lại. Nó thoát với mã 52, `Empty reply from server` ([lib/http.c dòng 1641-1654](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L1641-L1654)). Server áp dụng một lần, còn người dùng thấy lỗi và tự quyết định có gửi lại hay không. Đây là cách RFC muốn.
- **Ca 4, lần gửi lại cũng chết.** Lần gửi lại của curl luôn đi trên kết nối mới, và curl không gửi lại request chết trên kết nối mới. curl dừng ở mã 52 sau khi server đã áp dụng POST hai lần. Đây là kết quả tệ nhất cho người dùng: thao tác đã xảy ra hai lần, còn màn hình báo lỗi.
- **Ca 5 và 6, RST thay cho FIN.** Chỉ thông báo lỗi đổi thành `Recv failure: Connection reset by peer` ([lib/sendf.c dòng 461-466](https://github.com/curl/curl/blob/curl-7_81_0/lib/sendf.c#L461-L466)), với mã 56 ở ca 6. Quyết định gửi lại vẫn như với FIN.

Phần thứ hai lặp lại các ca đó với Chrome. Mỗi ca chạy một Chrome headless mới trên laptop và mở trang `/` của server bằng địa chỉ `http://198.51.100.10/`, không bằng tên `www.example.net`. Lab ngắn dưới đây cho thấy lý do. Nó mở `http://NAME/` bằng một Chrome mới cho mỗi tên. Mọi tên trỏ về web server qua `/etc/hosts` của lab, và nginx chỉ nghe port 80. Bảy ca đầu chỉ đổi tên. Ba ca cuối giữ `www.example.net` và tắt một hay cả hai tính năng của Chrome. Mỗi ca in dòng lỗi Chrome ghi ra stderr, các request của main frame trong NetLog kèm `net_error`, các request nginx ghi log và `<title>` của trang.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What headless Chrome does with http://NAME/ for host names that all
# resolve to the web server 198.51.100.10 through the lab's /etc/hosts, and
# for the address itself. nginx listens on port 80 only. One fresh Chrome
# per case. Per case it prints:
#   stderr:  the "Page load failed" line of Chrome, or "-"
#   netlog:  each main-frame request in the NetLog, with its net_error
#   nginx:   the requests nginx logged (scheme, Host, URI, status)
#   dom:     the <title> of the dumped DOM, or "none"
# The last three cases repeat www.example.net with one Chrome feature off
# (HTTPS-First balanced mode, then HTTPS-Upgrades), then with both off.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash chrome_names.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
printf '198.51.100.10 www.example.com www.example.org www.example.lab web.example\n' >> /run/hosts
mkdir -p /run/names
printf '<!DOCTYPE html>\n<title>Example Net</title>\n<link rel="icon" href="data:,">\n<h1>Example Net</h1>\n' \
    > /run/www/index.html
web_start <<'EOF'
log_format names '$scheme $host $request_uri $status';
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    access_log /run/nginx/access.log names;
}
EOF

n=0
open_name() {                                 # open_name NAME [CHROME_OPTIONS]
    n=$((n + 1))
    echo "== http://$1/${2:+ $2}"
    : > /run/nginx/access.log
    ip netns exec laptop google-chrome --headless=new --no-sandbox ${2:-} \
        --user-data-dir=/run/names/profile$n --log-net-log=/run/names/net$n.json \
        --virtual-time-budget=10000 --dump-dom "http://$1/" > /run/names/dom.html 2> /run/names/chrome.err
    echo "stderr: $(grep -o 'Page load failed: .*' /run/names/chrome.err || echo -)"
    python3 - /run/names/net$n.json <<'EOF'
import json, sys
log = json.load(open(sys.argv[1]))
names = {v: k for k, v in log['constants']['logEventTypes'].items()}
errors = {v: k for k, v in log['constants']['netError'].items()}
main = {}                                     # source id -> url of a main-frame request
for e in log['events']:
    p = e.get('params', {})
    if names[e['type']] == 'URL_REQUEST_START_JOB' and e['phase'] == 1 and p.get('request_type') == 'main frame':
        main[e['source']['id']] = p['url']
    if names[e['type']] == 'REQUEST_ALIVE' and e['phase'] == 2 and e['source']['id'] in main:
        err = p.get('net_error', 0)
        print('netlog: main frame %s %s' % (main[e['source']['id']], 'OK' if err == 0 else errors[err]))
if not main:
    print('netlog: main frame -')
EOF
    sleep 0.2
    sed 's/^/nginx: /' /run/nginx/access.log
    title=$(sed -n 's/.*<title>\([^<]*\).*/\1/p' /run/names/dom.html)
    echo "dom: ${title:-none}"
}

for name in www.example.net example.net www.example.com www.example.org www.example.lab web.example 198.51.100.10; do
    open_name $name
done
open_name www.example.net --disable-features=HttpsFirstBalancedMode
open_name www.example.net --disable-features=HttpsUpgrades
open_name www.example.net --disable-features=HttpsFirstBalancedMode,HttpsUpgrades
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash chrome_names.sh
# -> == http://www.example.net/
# -> stderr: Page load failed: net::ERR_BLOCKED_BY_CLIENT
# -> netlog: main frame https://www.example.net/ ERR_CONNECTION_REFUSED
# -> dom: none
# -> == http://example.net/
# -> stderr: Page load failed: net::ERR_BLOCKED_BY_CLIENT
# -> netlog: main frame https://example.net/ ERR_CONNECTION_REFUSED
# -> dom: none
# -> == http://www.example.com/
# -> stderr: Page load failed: net::ERR_BLOCKED_BY_CLIENT
# -> netlog: main frame https://www.example.com/ ERR_CONNECTION_REFUSED
# -> dom: none
# -> == http://www.example.org/
# -> stderr: Page load failed: net::ERR_BLOCKED_BY_CLIENT
# -> netlog: main frame https://www.example.org/ ERR_CONNECTION_REFUSED
# -> dom: none
# -> == http://www.example.lab/
# -> stderr: -
# -> netlog: main frame http://www.example.lab/ OK
# -> nginx: http www.example.lab / 200
# -> dom: Example Net
# -> == http://web.example/
# -> stderr: -
# -> netlog: main frame http://web.example/ OK
# -> nginx: http web.example / 200
# -> dom: Example Net
# -> == http://198.51.100.10/
# -> stderr: -
# -> netlog: main frame http://198.51.100.10/ OK
# -> nginx: http 198.51.100.10 / 200
# -> dom: Example Net
# -> == http://www.example.net/ --disable-features=HttpsFirstBalancedMode
# -> stderr: -
# -> netlog: main frame https://www.example.net/ ERR_CONNECTION_REFUSED
# -> netlog: main frame http://www.example.net/ OK
# -> nginx: http www.example.net / 200
# -> dom: Example Net
# -> == http://www.example.net/ --disable-features=HttpsUpgrades
# -> stderr: Page load failed: net::ERR_BLOCKED_BY_CLIENT
# -> netlog: main frame https://www.example.net/ ERR_CONNECTION_REFUSED
# -> dom: none
# -> == http://www.example.net/ --disable-features=HttpsFirstBalancedMode,HttpsUpgrades
# -> stderr: -
# -> netlog: main frame http://www.example.net/ OK
# -> nginx: http www.example.net / 200
# -> dom: Example Net
```

</details>

Chrome 159 không chặn tên `example.*`. Tính năng HTTPS-Upgrades, bật mặc định ([chrome/common/chrome_features.cc dòng 1245](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/common/chrome_features.cc#1245)), đổi URL `http://` của main frame thành `https://` khi host có public suffix như `.net`, `.com` hay `.org`. Port 443 của lab không có ai nghe, nên lần thử HTTPS nhận `ERR_CONNECTION_REFUSED`. Chrome định quay về `http://`, nhưng chế độ HTTPS-First balanced, cũng bật mặc định ([dòng 1219](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/common/chrome_features.cc#1219)), hủy lần quay về đó bằng `ERR_BLOCKED_BY_CLIENT` ([chrome/browser/ssl/https_upgrades_navigation_throttle.cc dòng 214-227](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/browser/ssl/https_upgrades_navigation_throttle.cc#214)). nginx vì vậy không nhận request nào. Chrome không đổi URL khi host là "non-unique" ([chrome/browser/ssl/https_upgrades_interceptor.cc dòng 383](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/browser/ssl/https_upgrades_interceptor.cc#383)). Đó là tên không có public suffix, như `www.example.lab` và `web.example` ([net/base/url_util.cc dòng 460](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/base/url_util.cc#460)), hay địa chỉ không định tuyến công khai được ([dòng 442](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/base/url_util.cc#442)). 198.51.100.10 nằm trong dải 198.51.100.0/24 dành cho tài liệu ([net/base/ip_address.cc dòng 117](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/base/ip_address.cc#117)). Ba ca cuối khớp với điều kiện ở [https_upgrades_interceptor.cc dòng 653-654](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/browser/ssl/https_upgrades_interceptor.cc#653): Chrome chỉ không đổi URL khi cả hai tính năng đều tắt. Lab không thử tên có server nghe ở port 443.

Trong lab gửi lại, script trong trang gọi `fetch('/a')` rồi `fetch('/b')` và ghi kết quả vào trang. Chrome ghi mọi sự kiện mạng vào NetLog. Chrome giữ kết nối trong một socket pool. Pool chia socket thành nhóm (group), mỗi nhóm ứng với một đích gồm scheme, host, port và vài thuộc tính khác ([net/socket/client_socket_pool.cc dòng 123-138](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/client_socket_pool.cc#123)). Request lấy socket từ nhóm của đích nó cần. Chương trình thứ nhất dưới đây tóm tắt NetLog thành mỗi lần thử một dòng: port nguồn, loại socket mà socket pool giao ra, độ dài content gửi đi và kết quả.

<details>
<summary>Code (retry_netlog.py)</summary>

```python
#!/usr/bin/env python3
# Summarize a Chrome NetLog (--log-net-log): first the preconnects, then one
# line per attempt of the requests to /a and /b with the socket it went out
# on (local port, and the reuse type the socket pool gave it), the request
# body sent (did_merge: in the same write as the headers), and how the
# attempt ended: the status line, or the net error and whether Chrome
# restarted the transaction.
#   python3 retry_netlog.py netlog.json
import json
import sys

log = json.load(open(sys.argv[1]))
names = {v: k for k, v in log["constants"]["logEventTypes"].items()}
errors = {v: k for k, v in log["constants"]["netError"].items()}
events = log["events"]


def name(e):
    return names[e["type"]]


def dep(e):
    return e["params"]["source_dependency"]["id"]


by_source = {}
for e in events:
    by_source.setdefault(e["source"]["id"], []).append(e)

# local port of every socket, from the end of its TCP_CONNECT
port = {}
for src, evs in by_source.items():
    for e in evs:
        if name(e) == "TCP_CONNECT" and "local_address" in e.get("params", {}):
            port[src] = e["params"]["local_address"].rsplit(":", 1)[1]


def socket_of(job):
    # the pool logs REUSED_AN_EXISTING_SOCKET only for kReusedIdle, and
    # BOUND_TO_CONNECT_JOB only when the job waited for a new connection
    how = "kUnusedIdle (preconnected, never used)"
    sock = None
    for e in by_source[job]:
        if name(e) == "SOCKET_POOL_REUSED_AN_EXISTING_SOCKET":
            how = f"kReusedIdle (idle {e['params']['idle_ms']} ms)"
        if name(e) == "SOCKET_POOL_BOUND_TO_CONNECT_JOB":
            how = "kUnused (new connection)"
        if name(e) == "SOCKET_POOL_BOUND_TO_SOCKET":
            sock = dep(e)
    return port[sock], how


# a preconnect asks the pool to have N sockets in the group, connected or
# connecting, before a request needs them
pre_url = ""
pre = []
for e in events:
    if name(e) == "HTTP_STREAM_JOB_CONTROLLER" and e.get("params", {}).get("is_preconnect"):
        pre_url = e["params"]["url"]
    if name(e) == "SOCKET_POOL_CONNECTING_N_SOCKETS" and e["phase"] == 1:
        pre.append(f"{pre_url} up to {e['params']['num_sockets']}")
print("preconnect:", ", ".join(pre))

for src, evs in by_source.items():
    start = [e for e in evs if name(e) == "URL_REQUEST_START_JOB" and e["phase"] == 1]
    if not start:
        continue
    method = start[0]["params"]["method"]
    path = "/" + start[0]["params"]["url"].split("/", 3)[3]
    if path not in ("/a", "/b"):
        continue
    attempt = 0
    line = ""
    for e in evs:
        n = name(e)
        p = e.get("params", {})
        if n == "HTTP_STREAM_REQUEST_BOUND_TO_JOB":
            attempt += 1
            sock_port, how = socket_of(dep(e))
            line = f"{method} {path} try {attempt}: port {sock_port} {how}"
        elif n == "HTTP_TRANSACTION_SEND_REQUEST_BODY":
            merged = str(p["did_merge"]).lower()
            line += f", body {p['length']} bytes did_merge={merged}"
        elif n == "HTTP_TRANSACTION_READ_RESPONSE_HEADERS":
            print(f"{line} -> {p['headers'][0]}")
        elif n == "HTTP_STREAM_PARSER_READ_HEADERS" and p.get("net_error"):
            line += f" -> {errors[p['net_error']]}"
        elif n == "HTTP_TRANSACTION_RESTART_AFTER_ERROR":
            print(f"{line}, HTTP_TRANSACTION_RESTART_AFTER_ERROR")
        elif n == "URL_REQUEST_START_JOB" and e["phase"] == 2 and p.get("net_error"):
            print(f"{line}, request failed")
```

</details>

<details>
<summary>Code (retry_chrome.sh)</summary>

```bash
#!/bin/bash
# The same failures as retry_curl.sh, seen by Chrome. Each case starts a
# fresh retry_server.py and a fresh headless Chrome on the laptop that loads
# the server's page; the page's script fetches /a, then /b. Prints what the
# page saw (the DOM after the fetches), what the NetLog recorded for each
# attempt of /a and /b (retry_netlog.py), the server's log, and a summary.
#   unshare --user --map-root-user --net --mount bash retry_chrome.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir -p /run/retry
n=0

case_run() {                                  # case_run TITLE MODE CLOSE METHOD
    n=$((n + 1))
    echo "== $1"
    ip netns exec web python3 retry_server.py $2 $3 > /run/retry/server.log &
    srv=$!
    until ip netns exec web ss -Htln 'sport = :80' | grep -q LISTEN; do sleep 0.05; done
    # by address: this Chrome refuses www.example.net with
    # net::ERR_BLOCKED_BY_CLIENT; --virtual-time-budget makes --dump-dom wait
    # until the page's fetches are done
    ip netns exec laptop google-chrome --headless=new --no-sandbox \
        --user-data-dir=/run/retry/profile$n --log-net-log=/run/retry/net$n.json \
        --virtual-time-budget=10000 --dump-dom "http://198.51.100.10/?m=$4" \
        > /run/retry/dom.html 2> /run/retry/chrome.err
    sed -n 's/.*<p id="out">\([^<]*\).*/page: \1/p' /run/retry/dom.html
    python3 retry_netlog.py /run/retry/net$n.json | tee /run/retry/tries.txt
    kill $srv
    wait $srv || true
    cat /run/retry/server.log
    echo "summary: restarts $(grep -c RESTART_AFTER_ERROR /run/retry/tries.txt)," \
        "server read /b $(grep -c ' /b ' /run/retry/server.log) times"
}

case_run '1. GET /a, POST /b; /b dropped on a reused connection, FIN' reused fin POST
case_run '2. same, GET /b' reused fin GET
case_run '3. as 1, every request on a new connection' close fin POST
case_run '4. as 1, /b dropped on a new connection too' always fin POST
case_run '5. as 1, RST' reused rst POST
case_run '6. as 3, RST' close rst POST
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash retry_chrome.sh
# -> == 1. GET /a, POST /b; /b dropped on a reused connection, FIN
# -> page: /a: 200 GET /a served on conn 1 req 2 | /b: 200 POST /b served on conn 2 req 1
# -> preconnect: http://198.51.100.10/?m=POST up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50618 kReusedIdle (idle 6 ms) -> HTTP/1.1 200 OK
# -> POST /b try 1: port 50618 kReusedIdle (idle 1 ms), body 8 bytes did_merge=true -> ERR_CONNECTION_CLOSED, HTTP_TRANSACTION_RESTART_AFTER_ERROR
# -> POST /b try 2: port 50632 kUnusedIdle (preconnected, never used), body 8 bytes did_merge=true -> HTTP/1.1 200 OK
# -> conn 1 port 50618 req 1 GET / body='' -> 200
# -> conn 1 port 50618 req 2 GET /a body='' -> 200
# -> conn 1 port 50618 req 3 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> conn 2 port 50632 req 1 POST /b body='order=42' -> 200
# -> summary: restarts 1, server read /b 2 times
# -> == 2. same, GET /b
# -> page: /a: 200 GET /a served on conn 1 req 2 | /b: 200 GET /b served on conn 2 req 1
# -> preconnect: http://198.51.100.10/?m=GET up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50644 kReusedIdle (idle 7 ms) -> HTTP/1.1 200 OK
# -> GET /b try 1: port 50644 kReusedIdle (idle 1 ms) -> ERR_CONNECTION_CLOSED, HTTP_TRANSACTION_RESTART_AFTER_ERROR
# -> GET /b try 2: port 50658 kUnusedIdle (preconnected, never used) -> HTTP/1.1 200 OK
# -> conn 1 port 50644 req 1 GET / body='' -> 200
# -> conn 1 port 50644 req 2 GET /a body='' -> 200
# -> conn 1 port 50644 req 3 GET /b body='' -> processed, closed (FIN) without a response
# -> conn 2 port 50658 req 1 GET /b body='' -> 200
# -> summary: restarts 1, server read /b 2 times
# -> == 3. as 1, every request on a new connection
# -> page: /a: 200 GET /a served on conn 2 req 1 | /b: TypeError: Failed to fetch
# -> preconnect: http://198.51.100.10/?m=POST up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50682 kUnusedIdle (preconnected, never used) -> HTTP/1.1 200 OK
# -> POST /b try 1: port 50694 kUnused (new connection), body 8 bytes did_merge=true -> ERR_EMPTY_RESPONSE, request failed
# -> conn 1 port 50668 req 1 GET / body='' -> 200
# -> conn 2 port 50682 req 1 GET /a body='' -> 200
# -> conn 3 port 50694 req 1 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> summary: restarts 0, server read /b 1 times
# -> == 4. as 1, /b dropped on a new connection too
# -> page: /a: 200 GET /a served on conn 1 req 2 | /b: TypeError: Failed to fetch
# -> preconnect: http://198.51.100.10/?m=POST up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50698 kReusedIdle (idle 8 ms) -> HTTP/1.1 200 OK
# -> POST /b try 1: port 50698 kReusedIdle (idle 1 ms), body 8 bytes did_merge=true -> ERR_CONNECTION_CLOSED, HTTP_TRANSACTION_RESTART_AFTER_ERROR
# -> POST /b try 2: port 50706 kUnusedIdle (preconnected, never used), body 8 bytes did_merge=true -> ERR_EMPTY_RESPONSE, HTTP_TRANSACTION_RESTART_AFTER_ERROR
# -> POST /b try 3: port 50712 kUnused (new connection), body 8 bytes did_merge=true -> ERR_EMPTY_RESPONSE, request failed
# -> conn 1 port 50698 req 1 GET / body='' -> 200
# -> conn 1 port 50698 req 2 GET /a body='' -> 200
# -> conn 1 port 50698 req 3 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> conn 2 port 50706 req 1 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> conn 3 port 50712 req 1 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> summary: restarts 2, server read /b 3 times
# -> == 5. as 1, RST
# -> page: /a: 200 GET /a served on conn 1 req 2 | /b: 200 POST /b served on conn 2 req 1
# -> preconnect: http://198.51.100.10/?m=POST up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50714 kReusedIdle (idle 8 ms) -> HTTP/1.1 200 OK
# -> POST /b try 1: port 50714 kReusedIdle (idle 1 ms), body 8 bytes did_merge=true -> ERR_CONNECTION_RESET, HTTP_TRANSACTION_RESTART_AFTER_ERROR
# -> POST /b try 2: port 50726 kUnusedIdle (preconnected, never used), body 8 bytes did_merge=true -> HTTP/1.1 200 OK
# -> conn 1 port 50714 req 1 GET / body='' -> 200
# -> conn 1 port 50714 req 2 GET /a body='' -> 200
# -> conn 1 port 50714 req 3 POST /b body='order=42' -> processed, closed (RST) without a response
# -> conn 2 port 50726 req 1 POST /b body='order=42' -> 200
# -> summary: restarts 1, server read /b 2 times
# -> == 6. as 3, RST
# -> page: /a: 200 GET /a served on conn 2 req 1 | /b: TypeError: Failed to fetch
# -> preconnect: http://198.51.100.10/?m=POST up to 1, http://198.51.100.10/ up to 2
# -> GET /a try 1: port 50744 kUnusedIdle (preconnected, never used) -> HTTP/1.1 200 OK
# -> POST /b try 1: port 50756 kUnused (new connection), body 8 bytes did_merge=true -> ERR_CONNECTION_RESET, request failed
# -> conn 1 port 50736 req 1 GET / body='' -> 200
# -> conn 2 port 50744 req 1 GET /a body='' -> 200
# -> conn 3 port 50756 req 1 POST /b body='order=42' -> processed, closed (RST) without a response
# -> summary: restarts 0, server read /b 1 times
```

</details>

Socket pool của Chrome giao socket theo ba loại, khai báo trong [net/socket/stream_socket_handle.h dòng 26-31](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/stream_socket_handle.h#26):

<div align="center">

| Loại | Comment trong mã | Trong lab |
|:---|:---|:---|
| `kUnused` | "unused socket that just finished connecting" | kết nối mới, mở khi không còn socket rảnh |
| `kUnusedIdle` | "unused socket that has been idle for awhile" | kết nối mở sẵn lúc tải trang, chưa chở request nào |
| `kReusedIdle` | "previously used socket" | conn 1, đã chở `GET /` và `GET /a` |

</div>

Lúc tải trang, Chrome kết nối sẵn (preconnect) để có socket dùng ngay. Dòng `preconnect:` của Output cho thấy hai lần, mỗi lần kèm số socket mà Chrome muốn nhóm có, lấy từ giá trị `num_sockets` của sự kiện `SOCKET_POOL_CONNECTING_N_SOCKETS` trong NetLog. Lần đầu xin 1 socket, và request `GET /` của trang dùng socket đó. Lần hai xin 2, nên pool mở thêm socket cho tới khi nhóm có đủ hai ([net/socket/transport_client_socket_pool.cc dòng 388-389](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#388)). Socket thứ hai nằm rảnh, chưa dùng, và đó là conn 2 trong log của server.

Ca 1 và 2 giống curl. Lần thử 1 trên conn 1 nhận `ERR_CONNECTION_CLOSED`, và Chrome khởi động lại transaction (`HTTP_TRANSACTION_RESTART_AFTER_ERROR`). Lần thử 2 lấy socket preconnect và nhận 200. Script trong trang nhận 200 và không biết gì về lần gửi lại. Quyết định nằm ở `HandleIOError()` ([net/http/http_network_transaction.cc dòng 2205](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#2205)). Với lỗi đóng hay reset kết nối, hàm chỉ hỏi `ShouldResendRequest()`, tức `stream_->IsConnectionReused() && !HasReceivedResponse()` ([dòng 2438-2445](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#2438)). Như curl, Chrome không xem phương thức. Phép kiểm tra idempotent duy nhất trong file này quyết định có gửi dữ liệu sớm 0-RTT của TLS hay không ([dòng 460-464](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#460)).

Ca 4 là chỗ Chrome đi xa hơn curl. Lần thử 2 trên socket preconnect cũng chết, với `ERR_EMPTY_RESPONSE`. Chrome vẫn gửi lại lần ba, vì hai chỗ trong mã hiểu chữ "dùng lại" khác nhau:

- Parser chỉ coi `kReusedIdle` là dùng lại ([net/http/http_basic_state.cc dòng 43-48](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_basic_state.cc#43)). Trên socket `kUnusedIdle`, đọc được 0 byte nên thành `ERR_EMPTY_RESPONSE`.
- Transaction coi cả `kReusedIdle` lẫn `kUnusedIdle` là dùng lại ([http_basic_state.cc dòng 86-90](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_basic_state.cc#86)), nên `ShouldResendRequest()` vẫn đúng.

Chromium cố ý làm vậy. Comment ở nhánh `ERR_EMPTY_RESPONSE` của `HandleIOError()` viết: "This may still be close/reuse race if the socket was preconnected but failed to be used before the server timed it out" ([http_network_transaction.cc dòng 2224-2238](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#2224)). Lần thử 3 không còn socket rảnh, phải mở kết nối mới (`kUnused`), và chết như hai lần trước. Lúc này `ShouldResendRequest()` sai, nên trang nhận `TypeError: Failed to fetch`. Một lần `fetch()` POST thành ba lần server áp dụng, và người dùng vẫn thấy lỗi. Điều này trái với câu "A client SHOULD NOT automatically retry a failed automatic retry". Hình dưới đây vẽ ca 4 ở mức thông điệp HTTP: mỗi mũi tên là một request, một response hay một FIN, còn bắt tay TCP và các ACK được bỏ qua.

<p align="center">
  <img src="images/http_retry.svg" alt="Chrome gửi một POST ba lần trên ba kết nối: kết nối đã dùng, kết nối mở sẵn và kết nối mới">
</p>

Chrome có giới hạn 50 lần gửi lại vì lỗi kết nối ([http_network_transaction.cc dòng 113](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#113)), quá thì trả `ERR_TOO_MANY_RETRIES` ([dòng 2240-2249](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#2240)). Trên thực tế nó dừng sớm hơn nhiều, vì mỗi lần gửi lại tiêu một socket rảnh. Comment ở dòng 2441-2443 viết: "This automatically prevents an infinite resend loop because we'll run out of the cached keep-alive connections eventually". Ở ca 3 và 6 không có socket rảnh nào, nên Chrome không gửi lại, giống curl. RST chỉ đổi tên lỗi thành `ERR_CONNECTION_RESET` (ca 5 và 6).

Bảng dưới đây tóm tắt hai client:

<div align="center">

| Tình huống | curl 7.81.0 | Chrome 159 | Server áp dụng POST |
|:---|:---|:---|:---:|
| Kết nối dùng lại chết, lần gửi lại thành công (curl ca 2 và 5, Chrome ca 1 và 5) | gửi lại một lần, mã 0 | gửi lại một lần, trang nhận 200 | 2 lần |
| Kết nối mới chết (ca 3, 6) | không gửi lại, mã 52 hoặc 56 | không gửi lại, trang nhận lỗi | 1 lần |
| Lần gửi lại cũng chết (ca 4) | dừng, mã 52 | gửi lại trên socket preconnect, rồi lần nữa trên kết nối mới, rồi báo lỗi | 2 lần với curl, 3 lần với Chrome |

</div>

**Gateway gửi lại request.** Với proxy, RFC 9110 mục 9.2.2 viết chặt hơn: "A proxy MUST NOT automatically retry non-idempotent requests". Phần thứ ba đặt nginx làm gateway trên máy web, port 8080, trước chính chương trình server ở port 80. Block `upstream` khai báo server hai lần, bằng 127.0.0.1:80 và 127.0.0.2:80. Hai địa chỉ tới cùng một chương trình, nhưng nginx coi chúng là hai server. nginx 1.30.9 mặc định giữ kết nối tới upstream ([CHANGES dòng 335-340](https://github.com/nginx/nginx/blob/release-1.30.9/CHANGES#L335-L340)). `hash $host` đưa mọi request của `www.example.net` tới cùng một server trước, nên `/b` đi trên kết nối mà `/a` để lại. Kết nối từ laptop tới nginx không chết, nên mọi lần gửi lại là quyết định của nginx. Ca 1 là `PUT /b` với hai server. Ca 2 chỉ đổi phương thức thành POST. Ca 3 thêm `proxy_next_upstream error timeout non_idempotent` vào ca 2. Ca 4 là ca 1 với một server. Mỗi ca chạy nginx và server mới, nên cache kết nối rỗng và chưa server nào bị đánh dấu hỏng. Chương trình Python thứ hai tính lại lựa chọn của `hash`, độc lập với nginx.

<details>
<summary>Code (retry_gateway.sh)</summary>

```bash
#!/bin/bash
# What a gateway does when the request it forwarded dies before any byte of
# the response: nginx on the web server, port 8080, in front of
# retry_server.py (mode reused, port 80), through an upstream block. The
# block names the server as 127.0.0.1:80 and 127.0.0.2:80, two addresses of
# the same program, and picks one with "hash $host", so every request for
# www.example.net goes to the same server first. nginx 1.30.9 keeps upstream
# connections alive by default. The laptop sends GET /a, then /b with
# body order=42, on one curl connection; nginx sends /b on the connection
# /a left in its cache, and the server drops it after applying it. Each
# case starts a fresh nginx (empty connection cache, no failed server) and
# a fresh server, then prints:
#   laptop  the status curl got for each request
#   nginx   the access log: status, every upstream address tried for the
#           request and the status nginx recorded for each try
#   [level] the error-log and debug lines of the /b request that show the
#           decision (timestamp, pid, connection number, pointers and the
#           client part of error lines cut)
#   server  the server's log: what it read and applied
#   summary status of /b at the laptop, times the server applied /b
#   unshare --user --map-root-user --net --mount bash retry_gateway.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir -p /run/retry
url=http://www.example.net:8080
two='server 127.0.0.1:80; server 127.0.0.2:80;'
one='server 127.0.0.1:80;'

case_run() {                                  # case_run TITLE SERVERS NEXT_UPSTREAM CURL_ARGS...
    echo "== $1"
    ip netns exec web python3 retry_server.py reused fin > /run/retry/server.log &
    srv=$!
    until ip netns exec web ss -Htln 'sport = :80' | grep -q LISTEN; do sleep 0.05; done
    WEB_LOG=debug web_start <<EOF
log_format gw '\$request_method \$request_uri \$status upstream=\$upstream_addr upstream_status=\$upstream_status';
upstream app {
    hash \$host;
    $2
}
server {
    listen 8080;
    server_name www.example.net;
    access_log /run/nginx/access.log gw;
    location / {
        proxy_pass http://app;
        $3
    }
}
EOF
    shift 3
    ip netns exec laptop curl -sS -o /dev/null -w 'laptop  GET /a -> %{http_code}\n' $url/a \
        --next -o /dev/null -w 'laptop  %{method} /b -> %{http_code}\n' "$@" $url/b \
        | tee /run/retry/laptop.txt
    web_stop
    kill $srv
    wait $srv || true
    sed 's/^/nginx   /' /run/nginx/access.log
    # the /b request starts at the second "init keepalive peer"
    awk '/init keepalive peer/ { n++ } n >= 2' /run/nginx/error.log |
        grep -E 'get (hash|rr) peer|keepalive peer: using|\[(error|warn)\]|next upstream|free rr peer [0-9]|connect to|finalize http upstream' |
        sed -E 's/^[0-9/]+ [0-9:]+ (\[[a-z]+\]) [0-9]+#[0-9]+: \*[0-9]+ /\1 /;
                s/, client: .*(upstream: "[^"]*").*/, \1/; s/ [0-9A-F]{16}$//; s/, fd:[0-9]+ #[0-9]+$//'
    sed 's/^/server  /' /run/retry/server.log
    echo "summary: /b -> $(grep -o '[0-9]*$' /run/retry/laptop.txt | tail -1)," \
        "server applied /b $(grep -c ' /b ' /run/retry/server.log) times"
}

case_run '1. two servers, PUT /b' "$two" '' -X PUT -d order=42
case_run '2. same, POST /b' "$two" '' -d order=42
case_run '3. same, POST /b, proxy_next_upstream error timeout non_idempotent' \
    "$two" 'proxy_next_upstream error timeout non_idempotent;' -d order=42
case_run '4. as 1, one server' "$one" '' -X PUT -d order=42
```

</details>

<details>
<summary>Code (retry_hash.py)</summary>

```python
#!/usr/bin/env python3
# Recompute the peer choice of nginx's "hash KEY" balancer for equal-weight
# servers: each round adds ((crc32([REHASH] KEY) >> 16) & 0x7fff) to a sum,
# with REHASH = the round number written in decimal, left out in round 0,
# and picks server sum % PEERS. A server already tried by this request is
# skipped and the next round runs; after 20 skipped rounds nginx falls back
# to round robin. One line per round, for PEERS tries of one request:
#   python3 retry_hash.py KEY PEERS
#   try T: round R, crc C, sum S -> peer P (chosen | already tried)
import sys
import zlib

key, peers = sys.argv[1].encode(), int(sys.argv[2])
total = 0
rnd = 0
skipped = 0
tried = set()
for t in range(1, peers + 1):
    while True:
        prefix = b""
        if rnd > 0:
            prefix = str(rnd).encode()
        crc = (zlib.crc32(prefix + key) >> 16) & 0x7fff
        total += crc
        rnd += 1
        peer = total % peers
        if peer not in tried:
            print(f"try {t}: round {rnd - 1}, crc {crc}, sum {total} -> peer {peer} (chosen)")
            tried.add(peer)
            break
        print(f"try {t}: round {rnd - 1}, crc {crc}, sum {total} -> peer {peer} (already tried)")
        skipped += 1
        if skipped > 20:
            print(f"try {t}: more than 20 rounds, round robin")
            sys.exit(0)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash retry_gateway.sh
# -> == 1. two servers, PUT /b
# -> laptop  GET /a -> 200
# -> laptop  PUT /b -> 200
# -> nginx   GET /a 200 upstream=127.0.0.1:80 upstream_status=200
# -> nginx   PUT /b 200 upstream=127.0.0.1:80, 127.0.0.2:80 upstream_status=502, 200
# -> [debug] get hash peer, try: 2
# -> [debug] get hash peer, value:14474, peer:0
# -> [debug] get keepalive peer: using connection
# -> [error] upstream prematurely closed connection while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] http next upstream, 2
# -> [debug] free rr peer 2 4
# -> [warn] upstream server temporarily disabled while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] get hash peer, try: 2
# -> [debug] get hash peer, value:101491, peer:1
# -> [debug] connect to 127.0.0.2:80
# -> [debug] finalize http upstream request: 0
# -> [debug] free rr peer 2 0
# -> server  conn 1 port 58408 req 1 GET /a body='' -> 200
# -> server  conn 1 port 58408 req 2 PUT /b body='order=42' -> processed, closed (FIN) without a response
# -> server  conn 2 port 54954 req 1 PUT /b body='order=42' -> 200
# -> summary: /b -> 200, server applied /b 2 times
# -> == 2. same, POST /b
# -> laptop  GET /a -> 200
# -> laptop  POST /b -> 502
# -> nginx   GET /a 200 upstream=127.0.0.1:80 upstream_status=200
# -> nginx   POST /b 502 upstream=127.0.0.1:80 upstream_status=502
# -> [debug] get hash peer, try: 2
# -> [debug] get hash peer, value:14474, peer:0
# -> [debug] get keepalive peer: using connection
# -> [error] upstream prematurely closed connection while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] http next upstream, 2
# -> [debug] free rr peer 2 4
# -> [warn] upstream server temporarily disabled while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] finalize http upstream request: 502
# -> server  conn 1 port 58418 req 1 GET /a body='' -> 200
# -> server  conn 1 port 58418 req 2 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> summary: /b -> 502, server applied /b 1 times
# -> == 3. same, POST /b, proxy_next_upstream error timeout non_idempotent
# -> laptop  GET /a -> 200
# -> laptop  POST /b -> 200
# -> nginx   GET /a 200 upstream=127.0.0.1:80 upstream_status=200
# -> nginx   POST /b 200 upstream=127.0.0.1:80, 127.0.0.2:80 upstream_status=502, 200
# -> [debug] get hash peer, try: 2
# -> [debug] get hash peer, value:14474, peer:0
# -> [debug] get keepalive peer: using connection
# -> [error] upstream prematurely closed connection while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] http next upstream, 2
# -> [debug] free rr peer 2 4
# -> [warn] upstream server temporarily disabled while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] get hash peer, try: 2
# -> [debug] get hash peer, value:101491, peer:1
# -> [debug] connect to 127.0.0.2:80
# -> [debug] finalize http upstream request: 0
# -> [debug] free rr peer 2 0
# -> server  conn 1 port 58420 req 1 GET /a body='' -> 200
# -> server  conn 1 port 58420 req 2 POST /b body='order=42' -> processed, closed (FIN) without a response
# -> server  conn 2 port 54966 req 1 POST /b body='order=42' -> 200
# -> summary: /b -> 200, server applied /b 2 times
# -> == 4. as 1, one server
# -> laptop  GET /a -> 200
# -> laptop  PUT /b -> 200
# -> nginx   GET /a 200 upstream=127.0.0.1:80 upstream_status=200
# -> nginx   PUT /b 200 upstream=127.0.0.1:80, 127.0.0.1:80 upstream_status=502, 200
# -> [debug] get hash peer, try: 1
# -> [debug] get rr peer, try: 1
# -> [debug] get keepalive peer: using connection
# -> [error] upstream prematurely closed connection while reading response header from upstream, upstream: "http://127.0.0.1:80/b"
# -> [debug] http next upstream, 2
# -> [debug] free rr peer 1 4
# -> [debug] get hash peer, try: 1
# -> [debug] get rr peer, try: 1
# -> [debug] connect to 127.0.0.1:80
# -> [debug] finalize http upstream request: 0
# -> [debug] free rr peer 1 0
# -> server  conn 1 port 58424 req 1 GET /a body='' -> 200
# -> server  conn 1 port 58424 req 2 PUT /b body='order=42' -> processed, closed (FIN) without a response
# -> server  conn 2 port 58430 req 1 PUT /b body='order=42' -> 200
# -> summary: /b -> 200, server applied /b 2 times
python3 retry_hash.py www.example.net 2
# -> try 1: round 0, crc 14474, sum 14474 -> peer 0 (chosen)
# -> try 2: round 1, crc 23698, sum 38172 -> peer 0 (already tried)
# -> try 2: round 2, crc 30042, sum 68214 -> peer 0 (already tried)
# -> try 2: round 3, crc 23346, sum 91560 -> peer 0 (already tried)
# -> try 2: round 4, crc 9931, sum 101491 -> peer 1 (chosen)
```

</details>

Dòng `nginx` là access log, với mọi upstream đã thử và status nginx ghi cho mỗi lần thử. 502 là status nginx gán cho lần thử thất bại ([ngx_http_upstream.c dòng 4661-4671](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4661-L4671)). Ở mọi ca, dòng `get keepalive peer: using connection` cho thấy `/b` đi trên kết nối đã dùng, và server đóng nó sau khi áp dụng `/b`. nginx ghi loại lỗi 2, tức `NGX_HTTP_UPSTREAM_FT_ERROR` ([ngx_http_upstream.h dòng 20](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.h#L20)), rồi trả peer với trạng thái 4, tức `NGX_PEER_FAILED` ([ngx_event_connect.h dòng 19](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event_connect.h#L19)). Số đứng trước trạng thái trong dòng `free rr peer` là số lần thử còn lại. Dòng `finalize http upstream request: 0` và dòng `free rr peer` có trạng thái 0 là kết thúc bình thường của lần thử sau. Từng ca:

- **Ca 1, PUT: gửi lại sang server kia.** nginx gửi lại PUT tới 127.0.0.2:80 trên kết nối mới. Laptop nhận 200, còn server áp dụng PUT hai lần. RFC cho phép điều này, vì PUT idempotent.
- **Ca 2, POST: 502.** Với POST, LOCK và PATCH đã gửi đi, nginx thêm cờ non-idempotent vào loại lỗi ([ngx_http_upstream.c dòng 4675-4679](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4675-L4679)). Mặc định `proxy_next_upstream` chỉ gồm `error` và `timeout` ([ngx_http_proxy_module.c dòng 3810-3814](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L3810-L3814)), nên điều kiện dừng đúng và nginx trả 502 ([ngx_http_upstream.c dòng 4681-4684](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4681-L4684)). Đây là điều RFC muốn ở proxy. Cái giá là laptop nhận 502 cho một POST mà server đã áp dụng một lần, giống ca 3 của curl.
- **Ca 3, thêm `non_idempotent`: POST được gửi lại.** Một dòng cấu hình đưa cờ đó vào danh sách lỗi được gửi lại ([ngx_http_proxy_module.c dòng 163](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L163)). nginx gửi lại POST như ca 1, và server áp dụng hai lần. Cấu hình này làm nginx vi phạm đúng câu MUST NOT ở trên.
- **Ca 4, một server: vẫn gửi lại.** Khi upstream chỉ có một server, hàm trả peer của round robin đặt số lần thử còn lại về 0 ([ngx_http_upstream_round_robin.c dòng 1026-1042](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream_round_robin.c#L1026-L1042)). Ngay sau đó, `ngx_http_upstream_next()` cộng lại một lần thử, vì lỗi xảy ra trên kết nối lấy từ cache ([ngx_http_upstream.c dòng 4624-4627](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4624-L4627)). Với một server, `hash` chuyển việc chọn cho round robin ([ngx_http_upstream_hash_module.c dòng 186-189](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_upstream_hash_module.c#L186-L189)), nên mỗi lần chọn có hai dòng `get hash peer` và `get rr peer`. Dòng `free rr peer 1 4` ghi 1 lần thử còn lại trước khi trả peer, và dòng `get rr peer, try: 1` sau đó cho thấy lần thử đã được cộng lại. nginx gửi lại PUT tới chính server đó trên kết nối mới. Ở ca 1 và 3 cũng vậy: số lần thử đi từ 2 xuống 1 rồi lên lại 2, nên lần thử thứ hai vẫn ghi `try: 2`.
- **Server được chọn khi gửi lại (ca 1 và 3).** Mỗi vòng, `hash` tính CRC-32 của khóa, từ vòng 1 thì có số vòng ghi trước khóa, rồi cộng 15 bit `(crc32 >> 16) & 0x7fff` vào một tổng. Server được chọn là tổng đó chia lấy dư cho số server ([ngx_http_upstream_hash_module.c dòng 216-237](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_upstream_hash_module.c#L216-L237)). Vòng nào rơi vào server đã thử thì bị bỏ qua ([dòng 250-252](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_upstream_hash_module.c#L250-L252)). Output của chương trình tính lại lựa chọn server ở trên cho thấy vòng 0 cho 14474, tức server 0. Ba vòng sau cũng rơi vào server 0, và vòng 4 cho 101491, tức server 1. Hai số đó khớp với hai dòng `value:` trong debug log.
- **Server khỏe bị đánh dấu hỏng (ca 1-3).** Dòng `[warn] upstream server temporarily disabled` cho thấy nginx vẫn tính kết nối chết là một lỗi của server, dù lần thử đã được cộng lại ([ngx_http_upstream_round_robin.c dòng 1044-1057](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream_round_robin.c#L1044-L1057)). Mặc định `max_fails=1` và `fail_timeout=10` ([ngx_http_upstream.c dòng 6462-6463](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L6462-L6463)), nên server 127.0.0.1:80 bị bỏ qua 10 giây chỉ vì đóng một kết nối rảnh. Comment ở dòng 4625 cho thấy chính nginx coi cách cộng lại lần thử là tạm: "TODO: inform balancer instead". Ca 4 không có dòng này, vì nhánh một server đặt lại số lỗi về 0.

Giữa các lần chạy, Output chỉ khác ở các số `port` của server.

HTTP/2 cho client cách biết chắc request chưa được xử lý. Frame GOAWAY báo số stream lớn nhất có thể đã được xử lý, và mã lỗi REFUSED_STREAM báo stream bị đóng trước mọi xử lý. [RFC 9113 mục 8.7](https://www.rfc-editor.org/rfc/rfc9113#section-8.7) kết luận rằng request chưa được xử lý thì "have not failed; clients MAY automatically retry them, even those with non-idempotent methods". curl ([lib/transfer.c dòng 1822-1832](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1822-L1832)) và Chrome ([http_network_transaction.cc dòng 2335-2346](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_network_transaction.cc#2335)) có nhánh riêng cho các ca này. Note này không chạy chúng. Chúng thuộc note HTTP/2 sẽ viết ở `network/application/http/version/2/`.

Bài học cho người viết server: một POST có thể đến hai hay ba lần, ngay cả khi mọi client đều chạy đúng như thiết kế. Muốn chống trùng, ứng dụng phải tự nhận ra request lặp lại. Ví dụ, client gửi kèm một mã đơn hàng nó tự sinh, và server bỏ qua mã đã xử lý. Đó là "some means to know that the request semantics are actually idempotent" mà RFC 9110 mục 9.2.2 nhắc tới.

## 5. Mã trạng thái

Mã trạng thái (status code) là số nguyên ba chữ số ở đầu response, cho biết kết quả của request ([RFC 9110 mục 15](https://www.rfc-editor.org/rfc/rfc9110#section-15)). Mọi mã hợp lệ nằm trong khoảng 100 tới 599. Chữ số đầu là lớp của mã, còn hai chữ số sau không mang nghĩa phân loại. Một request có thể nhận không hoặc nhiều response tạm (interim) với mã 1xx, rồi đúng một response cuối (final) với mã thuộc lớp khác.

### 5.1. Năm lớp và mã lạ

<div align="center">

| Lớp | Nghĩa theo RFC 9110 | Mã lạ trong lớp được hiểu như |
|:---|:---|:---:|
| 1xx | Thông tin: request đã được nhận, việc xử lý đang tiếp tục | 100 |
| 2xx | Thành công: request đã được nhận, hiểu và chấp nhận | 200 |
| 3xx | Chuyển hướng: cần làm thêm một bước để hoàn tất request | 300 |
| 4xx | Lỗi client: request sai cú pháp hoặc không thể đáp ứng | 400 |
| 5xx | Lỗi server: server không đáp ứng được một request có vẻ hợp lệ | 500 |

</div>

Cột cuối đến từ quy tắc mở rộng của HTTP. Client không cần biết mọi mã đã đăng ký, nhưng "a client MUST understand the class of any status code ... and treat an unrecognized status code as being equivalent to the x00 status code of that class". Ví dụ của RFC: client nhận mã lạ 471 thì biết request của nó có vấn đề và xử lý như 400. Giá trị ngoài khoảng 100..599 là không hợp lệ, và client "SHOULD process the response as if it had a 5xx (Server Error) status code".

Lab dưới đây cho nginx trả các mã mà client không biết, rồi xem curl xử lý chúng ra sao. Chương trình Python thứ nhất là backend nhỏ trên máy web, dùng chung cho mọi lab của mục 5. Nó trả lời mỗi request bằng một dòng kể lại những gì nó nhận: phương thức, đường dẫn, độ dài content và `Content-Type`. Script thứ hai thử `return 1000`, rồi cho mỗi mã một location. Với mỗi mã, nó in dòng status mà chương trình gửi byte của mục 2.5 đọc được, mã mà curl ghi nhận, và mã thoát của `curl --fail`. Cuối cùng nó gửi một POST qua mã lạ 399 có `Location`, và đọc ba response không có content.

<details>
<summary>Code (status_echo.py)</summary>

```python
#!/usr/bin/env python3
# A small backend on the web server for the status code labs. It answers
# every request with one line that tells what it received:
#   POST /target length=11 ctype=application/x-www-form-urlencoded
# Paths with a special meaning:
#   ?delay=N   wait N seconds before answering (for proxy_read_timeout)
#   /hints     send 103 Early Hints with a Link field first, then 200
# With --no-100 it never sends 100 Continue: it reads the body only when the
# client sends it, as a server that ignores Expect does.
#   python3 status_echo.py ADDR PORT [--no-100]
import http.server
import sys
import time
import urllib.parse

hint = '</style.css>; rel=preload; as=style'


class echo(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'             # so http.server answers Expect: 100-continue
    disable_nagle_algorithm = True            # head and body leave at once, in two writes
    no_100 = False

    def handle_expect_100(self):
        if self.no_100:
            return True                       # go on without sending 100 Continue
        return super().handle_expect_100()

    def answer(self):
        size = int(self.headers.get('Content-Length', 0))
        self.rfile.read(size)
        url = urllib.parse.urlsplit(self.path)
        delay = urllib.parse.parse_qs(url.query).get('delay', ['0'])[0]
        time.sleep(float(delay))
        if url.path == '/hints':
            self.send_response_only(103)
            self.send_header('Link', hint)
            self.end_headers()                # writes the 103 now
            time.sleep(0.2)
        ctype = self.headers.get('Content-Type', '-')
        body = ('%s %s length=%d ctype=%s\n' % (self.command, self.path, size, ctype)).encode()
        try:
            self.send_response(200)
            if url.path == '/hints':
                self.send_header('Link', hint)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            if self.command != 'HEAD':
                self.wfile.write(body)
        except BrokenPipeError:               # the proxy stopped waiting (504) and closed
            self.close_connection = True

    do_GET = do_HEAD = do_POST = do_PUT = do_DELETE = answer

    def log_message(self, *args):
        pass


echo.no_100 = '--no-100' in sys.argv
http.server.ThreadingHTTPServer((sys.argv[1], int(sys.argv[2])), echo).serve_forever()
```

</details>

<details>
<summary>Code (status_class.sh)</summary>

```bash
#!/bin/bash
# Status codes a client does not know, and 204. nginx answers each path with
# one code; curl on the laptop prints the status line it got, its exit code
# with --fail, and for 3xx where -L took a POST. Then 204 and 200 with no
# body, sent by raw.py so every byte of the response is visible.
#   unshare --user --map-root-user --net --mount bash status_class.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &

echo '== nginx refuses a code above 999'
if ! web_start > /run/bad.txt <<'EOF'
server { listen 80; location / { return 1000; } }
EOF
then
    grep -o 'invalid return code.*' /run/nginx/error.log
fi

web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    location = /c299 { return 299 "ok\n"; }
    location = /c399 { add_header Location /target always; return 399; }
    location = /c452 { return 452; }
    location = /c599 { return 599; }
    location = /c600 { return 600; }
    location = /c999 { return 999; }
    location = /c099 { return 99; }
    location = /target { proxy_pass http://127.0.0.1:8080; }
    location = /c204 { return 204; }
    location = /c204text { return 204 "hello\n"; }
    location = /c200empty { return 200 ""; }
}
EOF
lap() { ip netns exec laptop "$@"; }

echo '== unknown codes: status line, curl --fail exit code'
for c in 299 399 452 599 600 999 099; do
    line=$(printf 'GET /c%s HTTP/1.1\r\nHost: www.example.net\r\nConnection: close\r\n\r\n' $c |
        lap python3 raw.py www.example.net 80 | sed -n 1p)
    code=$(lap curl -s -o /dev/null -w '%{http_code}' http://www.example.net/c$c || true)
    rc=0
    lap curl -s -o /dev/null --fail http://www.example.net/c$c || rc=$?
    echo "c$c: $line http_code=$code --fail exit=$rc"
done
printf 'GET /c399 HTTP/1.1\r\nHost: www.example.net\r\nConnection: close\r\n\r\n' |
    lap python3 raw.py www.example.net 80 | grep -E '^(HTTP|Location|Content-Length|body)'
lap curl -sS -o /dev/null http://www.example.net/c099 || true
lap curl -sS -o /dev/null --fail http://www.example.net/c452 || true

echo '== 399 with Location, curl -L with a POST body'
: > /run/nginx/access.log
lap curl -s -L -d 'name=laptop' -w '%{http_code} redirects=%{num_redirects}\n' http://www.example.net/c399
grep -E '^(POST|GET) /(c399|target) ' /run/nginx/access.log | cut -d' ' -f1-3

echo '== 204 and 200 with an empty body'
for p in c204 c204text c200empty; do
    echo "-- GET /$p"
    printf 'GET /%s HTTP/1.1\r\nHost: www.example.net\r\n\r\n' $p |
        lap python3 raw.py www.example.net 80
    lap curl -s -o /dev/null -w 'curl: %{http_code} size_download=%{size_download} size_header=%{size_header}\n' \
        http://www.example.net/$p
done
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_class.sh
# -> == nginx refuses a code above 999
# -> invalid return code "1000" in /run/nginx/nginx.conf:10
# -> == unknown codes: status line, curl --fail exit code
# -> c299: HTTP/1.1 299 \r\n http_code=299 --fail exit=0
# -> c399: HTTP/1.1 399 \r\n http_code=399 --fail exit=0
# -> c452: HTTP/1.1 452 \r\n http_code=452 --fail exit=22
# -> c599: HTTP/1.1 599 \r\n http_code=599 --fail exit=22
# -> c600: HTTP/1.1 600 \r\n http_code=600 --fail exit=22
# -> c999: HTTP/1.1 999 \r\n http_code=999 --fail exit=22
# -> c099: HTTP/1.1 099 \r\n http_code=000 --fail exit=1
# -> HTTP/1.1 399 \r\n
# -> Content-Length: 0\r\n
# -> Location: /target\r\n
# -> body: 0 bytes, Content-Length 0: 
# -> curl: (1) Unsupported response code in HTTP response
# -> curl: (22) The requested URL returned error: 452
# -> == 399 with Location, curl -L with a POST body
# -> POST /target length=11 ctype=application/x-www-form-urlencoded
# -> 200 redirects=1
# -> POST /c399 399
# -> POST /target 200
# -> == 204 and 200 with an empty body
# -> -- GET /c204
# -> HTTP/1.1 204 No Content\r\n
# -> Server: nginx/1.30.9\r\n
# -> Date: Mon, 21 Dec 2026 19:28:23 GMT\r\n
# -> Connection: keep-alive\r\n
# -> \r\n
# -> body: none (204)
# -> -- no data for 1 s, connection still open
# -> curl: 204 size_download=0 size_header=110
# -> -- GET /c204text
# -> HTTP/1.1 204 No Content\r\n
# -> Server: nginx/1.30.9\r\n
# -> Date: Mon, 21 Dec 2026 19:28:24 GMT\r\n
# -> Connection: keep-alive\r\n
# -> \r\n
# -> body: none (204)
# -> -- no data for 1 s, connection still open
# -> curl: 204 size_download=0 size_header=110
# -> -- GET /c200empty
# -> HTTP/1.1 200 OK\r\n
# -> Server: nginx/1.30.9\r\n
# -> Date: Mon, 21 Dec 2026 19:28:25 GMT\r\n
# -> Content-Type: application/octet-stream\r\n
# -> Content-Length: 0\r\n
# -> Connection: keep-alive\r\n
# -> \r\n
# -> body: 0 bytes, Content-Length 0: 
# -> -- no data for 1 s, connection still open
# -> curl: 200 size_download=0 size_header=161
```

</details>

Từng dòng của Output:

- **nginx nhận mọi mã tới 999.** `return` đọc mã bằng `ngx_atoi` và chỉ từ chối giá trị lớn hơn 999 ([ngx_http_rewrite_module.c dòng 465-497](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_rewrite_module.c#L465-L497)). Vì vậy 99 và 600..999 đều được gửi đi, dù RFC coi chúng là không hợp lệ.
- **Mã lạ không có reason phrase.** nginx tra reason phrase trong một bảng ([ngx_http_header_filter_module.c dòng 58-134](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L58-L134)). Mã không có trong bảng đi vào nhánh `else` ([dòng 224-285](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L224-L285)) và được in bằng `"%03ui "` ([dòng 451-456](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L451-L456)): ba chữ số, một dấu cách, hết. RFC 9112 mục 4 cho phép đúng dạng này: server "MUST send the space that separates the status-code from the reason-phrase even when the reason-phrase is absent". Mã 99 được đệm thành `099`.
- **curl áp quy tắc lớp theo chữ số đầu.** `--fail` thoát với mã 22 khi mã từ 400 trở lên ([lib/http.c dòng 1087-1154](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L1087-L1154)), nên 452 được xử lý như 400. 600 và 999 cũng bị coi là lỗi, dù curl giữ nguyên con số chứ không đổi thành 5xx. Riêng `099` bị từ chối hẳn. Parser dòng status của curl nhận ba chữ số bất kỳ rồi loại mã nhỏ hơn 100 ([lib/http.c dòng 4213-4250](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L4213-L4250)), nên curl thoát với mã 1, `Unsupported response code`.
- **curl theo `Location` của mã lạ 399 và giữ nguyên POST.** curl lấy `Location` từ mọi mã 3xx ([lib/http.c dòng 3623-3645](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3623-L3645)). Với mã nó không biết, hàm đổi phương thức khi chuyển hướng đi vào nhánh `default` và không đổi gì ([lib/transfer.c dòng 1690-1700](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1690-L1700)). RFC 9110 mục 15.4 cho phép điều này: user agent "MAY automatically redirect its request to the URI referenced by the Location field value, even if the specific status code is not understood". `return` của nginx chỉ tạo `Location` cho 301, 302, 303, 307 và 308 ([ngx_http_core_module.c dòng 1794-1815](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1794-L1815)), nên với 399 lab phải thêm field bằng `add_header ... always`.
- **204 không có content, kể cả khi cấu hình đưa text.** Với 204, header filter đánh dấu response chỉ có phần đầu và xóa `Content-Type`, `Last-Modified`, `Content-Length` ([ngx_http_header_filter_module.c dòng 230-237](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L230-L237)). 6 byte `hello\n` của `return 204 "hello\n"` vì thế bị bỏ. [RFC 9110 mục 15.3.5](https://www.rfc-editor.org/rfc/rfc9110#section-15.3.5) viết: "A 204 response is terminated by the end of the header section; it cannot contain content or trailers". Dòng `no data for 1 s` cho thấy không byte nào theo sau dòng trống. Ngược lại, response 200 với content rỗng phải mang `Content-Length: 0`, vì đó là framing của nó. Phần đầu của 204 dài 110 byte, còn của 200 dài 161 byte, đúng hai giá trị `size_header` của curl. Lệnh dưới đây cộng độ dài từng dòng trong Output, kể cả CRLF, theo thứ tự từ dòng status tới dòng trống. Chênh lệch 51 byte là hai field mà 204 không có, `Content-Type` 40 byte và `Content-Length: 0` 19 byte, trừ đi 8 byte mà dòng status của 204 dài hơn.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(25 + 22 + 37 + 24 + 2, 17 + 22 + 37 + 40 + 19 + 24 + 2, 40 + 19 - (25 - 17))'
# -> 110 161 51
```

</details>

### 5.2. Response 1xx

RFC 9110 mục 15.2 đặt các quy tắc chung cho response tạm:

- Response 1xx kết thúc ngay sau phần đầu, không có content hay trailer.
- HTTP/1.0 không định nghĩa mã 1xx nào, nên server "MUST NOT send a 1xx response to an HTTP/1.0 client".
- Client "MUST be able to parse one or more 1xx responses received prior to a final response, even if the client does not expect one". User agent được phép bỏ qua response 1xx mà nó không chờ.
- Proxy phải chuyển tiếp response 1xx, trừ khi chính nó đã yêu cầu server tạo ra response đó.

Ba mã 1xx hay gặp là 100 Continue, 101 Switching Protocols và 103 Early Hints. 101 dùng để đổi sang giao thức khác trên cùng kết nối qua field `Upgrade` ([RFC 9110 mục 15.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-15.2.2)), và mục 9.3 gặp lại nó khi bàn cách chọn phiên bản HTTP. Phần còn lại của mục này chạy hai mã kia.

**100 Continue.** Client sắp gửi content lớn có thể hỏi trước xem server có muốn nhận không, bằng field `Expect: 100-continue` ([RFC 9110 mục 10.1.1](https://www.rfc-editor.org/rfc/rfc9110#section-10.1.1)). Server muốn nhận thì trả 100, không muốn thì trả ngay một mã cuối như 413. Nhờ vậy client không phí băng thông cho content sẽ bị từ chối. RFC không buộc client chờ mãi. Bên trung gian HTTP/1.0 không chuyển được 100, nên client "SHOULD NOT wait for an indefinite period before sending the content".

Lab dưới đây chạy nginx với debug log, một location WebDAV và một location chuyển tiếp tới backend của mục 5.1. Hai backend khác chạy thẳng trên máy web: một cái trả 100 như bình thường, một cái không bao giờ trả 100. Script cho thấy khi nào curl thêm `Expect`, nginx trả lời gì khi chỉ nhận phần đầu request, và curl chờ bao lâu khi không có 100. Thời gian là `time_total` của curl qua 5 lần chạy, tóm tắt bằng chương trình thống kê của mục 2.4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Expect: 100-continue. When curl adds it, what nginx answers to it (and to
# an HTTP/1.0 request or another expectation), and what a client waits when
# the server never sends 100 Continue.
#   unshare --user --map-root-user --net --mount bash status_continue.sh
export LC_ALL=C
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &
ip netns exec web python3 status_echo.py 198.51.100.10 8081 &
ip netns exec web python3 status_echo.py 198.51.100.10 8082 --no-100 &
mkdir -p /run/www/up
WEB_LOG=debug web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    client_max_body_size 1m;
    location /up/ { root /run/www; dav_methods PUT; }
    location /echo { client_max_body_size 4m; proxy_pass http://127.0.0.1:8080; }
}
EOF
lap() { ip netns exec laptop "$@"; }
head -c 1048576 /dev/zero > /run/body_1m
head -c 1048577 /dev/zero > /run/body_1m1
head -c 100 /dev/zero > /run/body_100

echo '== when curl adds Expect: 100-continue'
for f in body_1m body_1m1; do
    echo "-- POST --data-binary @$f"
    lap curl -sv -o /run/resp.txt --data-binary @/run/$f http://www.example.net/echo 2>&1 |
        grep -E '^(> Content-Length|> Expect|< HTTP/)' | tr -d '\r'
    cat /run/resp.txt
done
echo '-- PUT -T body_100'
lap curl -sv -o /dev/null -T /run/body_100 http://www.example.net/up/a.bin 2>&1 |
    grep -E '^(> PUT|> Content-Length|> Expect|< HTTP/)' | tr -d '\r'
echo "nginx debug log: $(grep -c 'send 100 Continue' /run/nginx/error.log) x send 100 Continue"

echo '== what nginx answers in 1 s to the head of a PUT, body not sent'
put() {                                       # put VERSION CONTENT_LENGTH EXPECT
    printf 'PUT /up/b.bin HTTP/%s\r\nHost: www.example.net\r\nContent-Length: %s\r\nExpect: %s\r\n\r\n' "$@" |
        lap python3 raw.py www.example.net 80 | grep -E -v '^(Server|Date|Content-Type|Connection): |^<|^body: '
}
for c in '1.1 100 100-continue' '1.0 100 100-continue' '1.1 100 foo' '1.1 2097152 100-continue'; do
    set -- $c
    echo "-- HTTP/$1, Content-Length: $2, Expect: $3"
    put $1 $2 $3
done
echo '-- HTTP/1.1, Content-Length: 100, Expect: foo, then the 100-byte body'
{ printf 'PUT /up/c.bin HTTP/1.1\r\nHost: www.example.net\r\nContent-Length: 100\r\nExpect: foo\r\n\r\n'; cat /run/body_100; } |
    lap python3 raw.py www.example.net 80 | grep -E -v '^(Server|Date|Content-Type|Connection): |^<|^body: '
grep -o 'client intended to send too large body.*' /run/nginx/error.log | sed 's/, client.*//'

echo '== a server that never sends 100 Continue'
lap curl -sv -o /dev/null -T /run/body_100 http://www.example.net:8082/up 2>&1 |
    grep -E '^(> Expect|< HTTP/|\* Done waiting)' | tr -d '\r'
for i in 1 2 3 4 5; do
    for c in '8081' '8082' '8082 --expect100-timeout 0.3'; do
        set -- $c
        t=$(lap curl -s -o /dev/null -w '%{time_total}' -T /run/body_100 "http://www.example.net:$1/up" ${2:-} ${3:-})
        awk -v t=$t 'BEGIN { printf "%.0f ", t * 1000 }'
    done
    echo
done > /run/runs.txt
(echo 'sends_100_ms no_100_ms no_100_t300_ms'; cat /run/runs.txt) | tee /run/runs_named.txt
python3 stats.py < /run/runs_named.txt
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_continue.sh
# -> == when curl adds Expect: 100-continue
# -> -- POST --data-binary @body_1m
# -> > Content-Length: 1048576
# -> < HTTP/1.1 200 OK
# -> POST /echo length=1048576 ctype=application/x-www-form-urlencoded
# -> -- POST --data-binary @body_1m1
# -> > Content-Length: 1048577
# -> > Expect: 100-continue
# -> < HTTP/1.1 100 Continue
# -> < HTTP/1.1 200 OK
# -> POST /echo length=1048577 ctype=application/x-www-form-urlencoded
# -> -- PUT -T body_100
# -> > PUT /up/a.bin HTTP/1.1
# -> > Content-Length: 100
# -> > Expect: 100-continue
# -> < HTTP/1.1 100 Continue
# -> < HTTP/1.1 201 Created
# -> nginx debug log: 2 x send 100 Continue
# -> == what nginx answers in 1 s to the head of a PUT, body not sent
# -> -- HTTP/1.1, Content-Length: 100, Expect: 100-continue
# -> HTTP/1.1 100 Continue\r\n
# -> \r\n
# -> -- no data for 1 s, connection still open
# -> -- HTTP/1.0, Content-Length: 100, Expect: 100-continue
# -> -- no data for 1 s, connection still open
# -> -- HTTP/1.1, Content-Length: 100, Expect: foo
# -> -- no data for 1 s, connection still open
# -> -- HTTP/1.1, Content-Length: 2097152, Expect: 100-continue
# -> HTTP/1.1 413 Request Entity Too Large\r\n
# -> Content-Length: 183\r\n
# -> \r\n
# -> -- no data for 1 s, connection still open
# -> -- HTTP/1.1, Content-Length: 100, Expect: foo, then the 100-byte body
# -> HTTP/1.1 201 Created\r\n
# -> Content-Length: 0\r\n
# -> Location: http://www.example.net/up/c.bin\r\n
# -> \r\n
# -> -- no data for 1 s, connection still open
# -> client intended to send too large body: 2097152 bytes
# -> == a server that never sends 100 Continue
# -> > Expect: 100-continue
# -> * Done waiting for 100-continue
# -> < HTTP/1.1 200 OK
# -> sends_100_ms no_100_ms no_100_t300_ms
# -> 62 1042 341 
# -> 62 1043 342 
# -> 62 1042 341 
# -> 62 1043 342 
# -> 62 1042 341 
# -> column           n   median  min-max
# -> sends_100_ms     5       62  62-62
# -> no_100_ms        5     1042  1042-1043
# -> no_100_t300_ms   5      341  341-342
```

</details>

Từng phần của Output:

- **Khi nào curl thêm `Expect`.** Với POST, curl thêm field khi content lớn hơn 1048576 byte, tức 1 MiB ([lib/http.c dòng 2552-2569](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L2552-L2569), [lib/http.h dòng 154](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.h#L154)). File 1048576 byte chưa qua ngưỡng, file 1048577 byte thì qua. Với PUT, curl thêm field cho mọi content khác rỗng ([lib/http.c dòng 2389-2409](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L2389-L2409)). curl không bao giờ thêm nó cho HTTP/1.0 hay HTTP/2 ([dòng 1704-1729](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L1704-L1729)).
- **nginx trả 100 khi bắt đầu đọc content.** Hàm gửi 100 được gọi lúc một handler bắt đầu đọc content ([ngx_http_request_body.c dòng 938-983](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request_body.c#L938-L983)). Nó ghi thẳng chuỗi cố định `HTTP/1.1 100 Continue` cùng một dòng trống ra socket. Debug log có hai lần gửi, ứng với hai request mang `Expect`.
- **Phần đầu request không kèm content.** Với HTTP/1.1 và `100-continue`, nginx trả 100 Continue rồi chờ phần content mà `Content-Length: 100` báo. Với HTTP/1.0, nginx không gửi 100, vì hàm trên trả về sớm khi phiên bản dưới 1.1, đúng quy tắc server "MUST ignore that expectation". Request `Expect: foo` cũng không nhận được 100: nginx chỉ so giá trị với `100-continue`, và không dùng quyền trả 417 mà RFC cho phép. Khi gửi kèm content, request `Expect: foo` nhận 201 bình thường.
- **413 ngay lập tức.** `Content-Length: 2097152` lớn hơn `client_max_body_size` 1 MiB, nên nginx trả 413 mà không gửi 100 ([ngx_http_core_module.c dòng 1002-1019](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1002-L1019)). Đây là nhánh đầu của RFC 9110 mục 10.1.1: "an immediate response with a final status code, if that status can be determined by examining just the method, target URI, and header fields".
- **Thời gian chờ.** Khi không có 100, curl chờ hết timer mặc định 1 giây ([lib/url.c dòng 625](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L625)), rồi gửi content và ghi `Done waiting for 100-continue` ([lib/transfer.c dòng 1259-1267](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1259-L1267)). Bảng dưới đây tách ba con số. Chúng do RTT và timer quyết định, nên lab không ghim CPU.

<div align="center">

| Ca | Trung vị (ms) | Min-max (ms) | Gồm |
|:---|---:|:---|:---|
| Server trả 100 | 62 | 62-62 | 3 RTT: bắt tay TCP, phần đầu tới 100, content tới 200; 62 - 3 × 20 = 2 ms còn lại ngoài RTT |
| Không có 100, timer 1 s | 1042 | 1042-1043 | bắt tay TCP, timer 1000 ms, content tới 200; 1042 - 1000 - 2 × 20 = 2 ms còn lại ngoài RTT và timer |
| Không có 100, `--expect100-timeout 0.3` | 341 | 341-342 | như trên với timer 300 ms; 341 - 300 - 2 × 20 = 1 ms còn lại |

</div>

Lệnh dưới đây tính phần còn lại của ba hàng:

<details>
<summary>Output</summary>

```bash
python3 -c 'print(62 - 3 * 20, 1042 - 1000 - 2 * 20, 341 - 300 - 2 * 20)'
# -> 2 2 1
```

</details>

**103 Early Hints.** 103 cho client biết trước vài field mà response cuối nhiều khả năng sẽ có, thường là `Link` với `rel=preload` ([RFC 8297 mục 2](https://www.rfc-editor.org/rfc/rfc8297#section-2)). Trình duyệt nhờ đó tải trước CSS hay script trong lúc server còn đang tạo trang. Field trong 103 chỉ là gợi ý: chúng "do not replace the header fields on the final response". [RFC 8297 mục 3](https://www.rfc-editor.org/rfc/rfc8297#section-3) cảnh báo một rủi ro. Client HTTP/1.1 nào hiểu nhầm response tạm thành response cuối sẽ ghép nhầm mọi response sau đó trên cùng kết nối. Vì vậy server "might refrain from sending 103 (Early Hints) responses over HTTP/1.1 unless the client is known to handle informational responses correctly".

Lab dưới đây cho backend gửi 103 kèm một field `Link`, chờ 0.2 giây, rồi gửi 200 với cùng field đó. Ba location chuyển tiếp tới backend và chỉ khác nhau ở directive `early_hints`: không có, `1`, và `$http2`. Script gọi chúng qua HTTP/1.1 và HTTP/1.0 bằng byte thô, rồi bằng curl qua HTTP/1.1 và HTTP/2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# 103 Early Hints through nginx: the backend (status_echo.py, path /hints)
# sends 103 with a Link field, waits 0.2 s, then sends 200. Each location
# changes one input: no early_hints, early_hints 1, early_hints $http2.
#   unshare --user --map-root-user --net --mount bash status_hints.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &
WEB_LOG=debug web_start <<'X'
server {
    listen 80;
    listen 443 ssl;
    http2 on;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    proxy_http_version 1.1;
    location = /off { proxy_pass http://127.0.0.1:8080/hints; }
    location = /on { early_hints 1; proxy_pass http://127.0.0.1:8080/hints; }
    location = /h2only { early_hints $http2; proxy_pass http://127.0.0.1:8080/hints; }
}
X
lap() { ip netns exec laptop "$@"; }
get() {                                       # get PATH VERSION: raw request, response heads
    printf 'GET %s HTTP/%s\r\nHost: www.example.net\r\nConnection: close\r\n\r\n' $1 $2 |
        lap python3 raw.py www.example.net 80 | grep -E '^(HTTP/|Link|body|--)'
}
for c in '/off 1.1' '/on 1.1' '/on 1.0' '/h2only 1.1'; do
    set -- $c
    echo "== GET $1 HTTP/$2"
    get $1 $2
done
echo '== curl http://www.example.net/on'
lap curl -sv -o /dev/null http://www.example.net/on 2>&1 | grep -E '^< (HTTP|Link)' | tr -d '\r'
echo '== curl --http2 https://www.example.net/h2only'
https -v -o /dev/null --http2 https://www.example.net/h2only 2>&1 | grep -E '^< (HTTP|link)' | tr -d '\r'
echo '== nginx debug log'
grep -o -E 'http upstream early hints|http send early hints "[^"]*"' /run/nginx/error.log | sort | uniq -c
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_hints.sh
# -> == GET /off HTTP/1.1
# -> HTTP/1.1 200 OK\r\n
# -> Link: </style.css>; rel=preload; as=style\r\n
# -> body: 28 bytes, Content-Length 28: GET /hints length=0 ctype=-\n
# -> -- server closed the connection
# -> == GET /on HTTP/1.1
# -> HTTP/1.1 103 Early Hints\r\n
# -> Link: </style.css>; rel=preload; as=style\r\n
# -> HTTP/1.1 200 OK\r\n
# -> Link: </style.css>; rel=preload; as=style\r\n
# -> body: 28 bytes, Content-Length 28: GET /hints length=0 ctype=-\n
# -> -- server closed the connection
# -> == GET /on HTTP/1.0
# -> HTTP/1.1 200 OK\r\n
# -> Link: </style.css>; rel=preload; as=style\r\n
# -> body: 28 bytes, Content-Length 28: GET /hints length=0 ctype=-\n
# -> -- server closed the connection
# -> == GET /h2only HTTP/1.1
# -> HTTP/1.1 200 OK\r\n
# -> Link: </style.css>; rel=preload; as=style\r\n
# -> body: 28 bytes, Content-Length 28: GET /hints length=0 ctype=-\n
# -> -- server closed the connection
# -> == curl http://www.example.net/on
# -> < HTTP/1.1 103 Early Hints
# -> < Link: </style.css>; rel=preload; as=style
# -> < HTTP/1.1 200 OK
# -> < Link: </style.css>; rel=preload; as=style
# -> == curl --http2 https://www.example.net/h2only
# -> < HTTP/2 103 
# -> < link: </style.css>; rel=preload; as=style
# -> < HTTP/2 200 
# -> < link: </style.css>; rel=preload; as=style
# -> == nginx debug log
# ->       1 http send early hints "/h2only?"
# ->       3 http send early hints "/on?"
# ->       6 http upstream early hints
```

</details>

nginx 1.30.9 không tự tạo 103 từ cấu hình. Từ bản 1.29.0, nó chỉ chuyển tiếp 103 của backend ([CHANGES dòng 491-492](https://github.com/nginx/nginx/blob/release-1.30.9/CHANGES#L491-L492)), khi điều kiện của `early_hints` cho phép. Điều kiện đúng khi có một giá trị khác rỗng và khác `0`, còn thiếu directive thì không gửi ([ngx_http_script.c dòng 355-378](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_script.c#L355-L378), [ngx_http_core_module.c dòng 1875-1902](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1875-L1902)). Từng location:

- **`/off` chỉ nhận 200**, dù dòng `http upstream early hints` cho thấy backend đã gửi 103 cho cả sáu request. Mặc định nginx bỏ 103.
- **`/on` qua HTTP/1.1** nhận dòng `HTTP/1.1 103 Early Hints`, field `Link`, dòng trống, rồi tới 200. nginx viết dòng status cố định và các field đã gom ([ngx_http_header_filter_module.c dòng 633-731](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L633-L731)). curl gặp mã 1xx khác 100 và 101 thì quay lại đọc phần đầu tiếp theo ([lib/http.c dòng 3966-3971](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3966-L3971)), đúng quy tắc client phải đọc được nhiều response 1xx.
- **`/on` qua HTTP/1.0 chỉ nhận 200.** Điều kiện vẫn đúng, nhưng bộ lọc HTTP/1.x bỏ 103 khi request có phiên bản dưới 1.1 ([dòng 646-648](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L646-L648)), đúng quy tắc không gửi 1xx cho client HTTP/1.0.
- **`/h2only` chỉ gửi 103 qua HTTP/2.** Biến của điều kiện rỗng trên kết nối HTTP/1.x và bằng `h2` trên HTTP/2 qua TLS ([ngx_http_v2_module.c dòng 245-274](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_module.c#L245-L274)). curl qua HTTP/2 nhận 103, với tên field viết thường `link`. Cấu hình này là cách người vận hành làm theo lời khuyên của RFC 8297 mục 3: chỉ gửi 103 cho client chắc chắn xử lý đúng.

### 5.3. Chuyển hướng

Với các mã chuyển hướng, field `Location` chứa URI mà client nên gửi request tới. RFC 9110 mục 15.4 đặt các quy tắc cho user agent tự đi theo:

- User agent được tự chuyển hướng, kể cả khi không hiểu mã. Với phương thức không an toàn thì phải cẩn thận, vì người dùng có thể không muốn gửi request đó tới chỗ khác.
- Request mới là request gốc với vài thay đổi. Target URI mới là `Location` sau khi phân giải theo target URI cũ. Phương thức đổi theo ngữ nghĩa của mã. Nếu phương thức đổi thành GET hay HEAD, client bỏ các field mô tả content như `Content-Type` và `Content-Length`.
- Client "SHOULD detect and intervene in cyclical redirections". Một phiên bản cũ của chuẩn khuyên tối đa năm lần chuyển hướng.

<div align="center">

| Mã | Tên | URI mới | Phương thức của request mới |
|:---|:---|:---|:---|
| 301 | Moved Permanently | lâu dài | giữ, nhưng user agent MAY đổi POST thành GET |
| 302 | Found | tạm thời | giữ, nhưng user agent MAY đổi POST thành GET |
| 303 | See Other | một tài nguyên khác, làm câu trả lời gián tiếp | GET hoặc HEAD |
| 307 | Temporary Redirect | tạm thời | user agent MUST NOT đổi |
| 308 | Permanent Redirect | lâu dài | giữ, không được đổi POST thành GET |

</div>

Hai dòng đầu là di sản lịch sử. HTTP/1.0 định nghĩa 301 và 302 là giữ phương thức, nhưng các trình duyệt đầu tiên chia làm hai phe, và "Prevailing practice eventually converged on changing the method to GET". 307 và 308 ra đời sau, để có mã giữ phương thức một cách rõ ràng (ghi chú trong [RFC 9110 mục 15.4](https://www.rfc-editor.org/rfc/rfc9110#section-15.4)).

Lab dưới đây cho nginx trả từng mã chuyển hướng tới `/target`, một location chuyển tiếp tới backend của mục 5.1. curl gửi POST `-d name=laptop`, tức 11 byte content, với `-L`. Mỗi dòng cho thấy target nhận được gì và dòng quyết định của curl. Sau đó script đổi từng đầu vào mà nginx dùng để viết `Location` cho `return 302 /new`: `Host`, port, phiên bản HTTP và hai directive. Nó phân giải bốn `Location` tương đối bằng curl và bằng hàm `urljoin` của Python, rồi chạy một vòng chuyển hướng.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Redirects. curl -L sends a POST through 301, 302, 303, 307 and 308; the
# target (status_echo.py behind nginx) prints the method, body length and
# Content-Type it received. Then the Location nginx writes for "return 302
# /new", how curl resolves relative Locations, and a redirect loop.
#   unshare --user --map-root-user --net --mount bash status_redirect.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &
web_start <<'EOF'
server {
    listen 80;
    listen 8000;
    server_name www.example.net example.net;
    location = /r301 { return 301 /target; }
    location = /r302 { return 302 /target; }
    location = /r303 { return 303 /target; }
    location = /r307 { return 307 /target; }
    location = /r308 { return 308 /target; }
    location = /target { proxy_pass http://127.0.0.1:8080; }
    location = /loc { return 302 /new; }
    location = /loc_name { server_name_in_redirect on; return 302 /new; }
    location = /loc_rel { absolute_redirect off; return 302 /new; }
    location = /a/b/c1 { return 302 ../x; }
    location = /a/b/c2 { return 302 x?y=1; }
    location = /a/b/c3 { absolute_redirect off; return 302 //example.net/z; }
    location = /a/b/c4 { return 302 //example.net/z; }
    location = /loop { return 302 /loop; }
    location / { return 200 "$request_uri\n"; }
}
EOF
lap() { ip netns exec laptop "$@"; }

echo '== curl -L -d name=laptop: what the target receives'
for c in 301 302 303 307 308; do
    for opt in '' '--post301 --post302 --post303'; do
        out=$(lap curl -sv -L -d 'name=laptop' $opt http://www.example.net/r$c 2>&1)
        seen=$(echo "$out" | grep -E '^(GET|POST) /target')
        note=$(echo "$out" | tr -d '\r' | grep -E '^\* Switch' || true)
        label=default
        if [ -n "$opt" ]; then
            label=--post30x
        fi
        printf '%s %-9s  %-62s %s\n' $c $label "$seen" "$note"
    done
done

echo '== Location written by nginx for "return 302 /new"'
loc() {                                       # loc PORT REQUEST_HEAD: print the Location line
    printf "$2"'\r\n' | lap python3 raw.py www.example.net $1 | grep -E '^Location' || true
}
for c in \
    '80 GET /loc HTTP/1.1\r\nHost: www.example.net\r\n' \
    '80 GET /loc HTTP/1.1\r\nHost: example.net\r\n' \
    '80 GET /loc HTTP/1.1\r\nHost: example.net:8080\r\n' \
    '8000 GET /loc HTTP/1.1\r\nHost: www.example.net:8000\r\n' \
    '80 GET /loc HTTP/1.0\r\n' \
    '80 GET /loc_name HTTP/1.1\r\nHost: example.net\r\n' \
    '80 GET /loc_rel HTTP/1.1\r\nHost: www.example.net\r\n'; do
    port=${c%% *}
    head=${c#* }
    printf '%-5s %-52s ' $port "$(echo "$head" | sed 's/\\r\\n/ | /g')"
    loc $port "$head"
done

echo '== relative Location, resolved by curl and by urljoin'
for p in /a/b/c1 /a/b/c2 /a/b/c3 /a/b/c4; do
    raw=$(lap curl -s -o /dev/null -D - http://www.example.net$p | grep -i '^Location' | tr -d '\r')
    eff=$(lap curl -s -L -o /dev/null -w '%{url_effective}' http://www.example.net$p)
    ref=$(python3 -c 'import sys, urllib.parse; print(urllib.parse.urljoin(*sys.argv[1:]))' \
        http://www.example.net$p "${raw#*: }")
    echo "$p  $raw  curl: $eff  urljoin: $ref"
done

echo '== redirect loop'
: > /run/nginx/access.log
rc=0
lap curl -sS -L -o /dev/null http://www.example.net/loop || rc=$?
echo "exit=$rc requests=$(grep -c '^GET /loop 302' /run/nginx/access.log)"
: > /run/nginx/access.log
rc=0
lap curl -sS -L --max-redirs 5 -o /dev/null http://www.example.net/loop || rc=$?
echo "exit=$rc requests=$(grep -c '^GET /loop 302' /run/nginx/access.log)"
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_redirect.sh
# -> == curl -L -d name=laptop: what the target receives
# -> 301 default    GET /target length=0 ctype=-                                   * Switch from POST to GET
# -> 301 --post30x  POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 302 default    GET /target length=0 ctype=-                                   * Switch from POST to GET
# -> 302 --post30x  POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 303 default    GET /target length=0 ctype=-                                   * Switch to GET
# -> 303 --post30x  POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 307 default    POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 307 --post30x  POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 308 default    POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> 308 --post30x  POST /target length=11 ctype=application/x-www-form-urlencoded 
# -> == Location written by nginx for "return 302 /new"
# -> 80    GET /loc HTTP/1.1 | Host: www.example.net |          Location: http://www.example.net/new\r\n
# -> 80    GET /loc HTTP/1.1 | Host: example.net |              Location: http://example.net/new\r\n
# -> 80    GET /loc HTTP/1.1 | Host: example.net:8080 |         Location: http://example.net/new\r\n
# -> 8000  GET /loc HTTP/1.1 | Host: www.example.net:8000 |     Location: http://www.example.net:8000/new\r\n
# -> 80    GET /loc HTTP/1.0 |                                  Location: http://198.51.100.10/new\r\n
# -> 80    GET /loc_name HTTP/1.1 | Host: example.net |         Location: http://www.example.net/new\r\n
# -> 80    GET /loc_rel HTTP/1.1 | Host: www.example.net |      Location: /new\r\n
# -> == relative Location, resolved by curl and by urljoin
# -> /a/b/c1  Location: ../x  curl: http://www.example.net/a/x  urljoin: http://www.example.net/a/x
# -> /a/b/c2  Location: x?y=1  curl: http://www.example.net/a/b/x?y=1  urljoin: http://www.example.net/a/b/x?y=1
# -> /a/b/c3  Location: //example.net/z  curl: http://example.net/z  urljoin: http://example.net/z
# -> /a/b/c4  Location: http://www.example.net//example.net/z  curl: http://www.example.net//example.net/z  urljoin: http://www.example.net//example.net/z
# -> == redirect loop
# -> curl: (47) Maximum (50) redirects followed
# -> exit=47 requests=51
# -> curl: (47) Maximum (5) redirects followed
# -> exit=47 requests=6
```

</details>

Từng phần của Output:

- **301, 302, 303 đổi POST thành GET; 307, 308 giữ POST.** curl đổi POST thành GET cho 301 và 302 ([lib/transfer.c dòng 1704-1754](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1704-L1754)), và đổi mọi phương thức khác GET thành GET cho 303 ([dòng 1755-1771](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1755-L1771)). Hàm không có nhánh cho 307 và 308, nên phương thức và content được giữ. GET sau 301 không mang `Content-Type` (`ctype=-`), đúng bước bỏ field ở trên. Các tùy chọn `--post301 --post302 --post303` giữ POST cho cả ba mã. Với 303, đó là cố ý làm trái chuẩn: tài liệu của curl viết "Tells curl to violate RFC 7231/6.4.4" ([docs/cmdline-opts/post303.d dòng 9-12](https://github.com/curl/curl/blob/curl-7_81_0/docs/cmdline-opts/post303.d#L9-L12)).
- **`Location` do nginx viết.** Với `absolute_redirect` mặc định bật, nginx ghép `http://`, host, port nếu khác mặc định, và đường dẫn ([ngx_http_header_filter_module.c dòng 331-379](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L331-L379), [dòng 524-551](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L524-L551)). Host lấy từ field `Host` nhưng bỏ phần port. Port lấy từ socket đang nghe, không lấy từ `Host`. Vì vậy request gửi tới port 80 với `Host: example.net:8080` nhận `Location: http://example.net/new`, còn request tới port 8000 mới có `:8000`. Request HTTP/1.0 không có `Host` nhận địa chỉ IP của server. `server_name_in_redirect on` dùng tên đầu tiên của `server_name` thay cho `Host`. `absolute_redirect off` gửi nguyên `/new`, một tham chiếu tương đối mà [RFC 9110 mục 10.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-10.2.2) cho phép. Khi nginx đứng sau một thiết bị chuyển port, URL tuyệt đối nó tự dựng có thể sai port, và `absolute_redirect off` tránh được điều đó.
- **`Location` tương đối.** Dạng tương đối được phân giải theo target URI, bằng thuật toán của [RFC 3986 mục 5.2](https://www.rfc-editor.org/rfc/rfc3986#section-5.2). Với `../x` từ `/a/b/c1`, đường dẫn gốc được cắt tới dấu `/` cuối rồi ghép thành `/a/b/../x`, sau đó đoạn `..` bị bỏ cùng đoạn trước nó, còn `/a/x`. `//example.net/z` là tham chiếu theo mạng: giữ scheme cũ, lấy authority mới. curl và `urljoin` cho cùng kết quả ở cả bốn ca.
- **Bẫy ở ca `c4`.** Với `absolute_redirect` bật, nginx chỉ xét byte đầu có phải `/` không ([dòng 331-334](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L331-L334)), rồi ghép scheme và host vào trước. Tham chiếu theo mạng `//example.net/z` vì thế thành đường dẫn `//example.net/z` trên chính host cũ.
- **Vòng chuyển hướng.** curl dừng sau 50 lần với mã 47, `Maximum (50) redirects followed` ([lib/transfer.c dòng 1580-1585](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1580-L1585), [dòng 1666-1669](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L1666-L1669)). Access log có 51 request: request đầu cộng 50 lần đi theo. 50 là mặc định của công cụ curl ([src/tool_main.h dòng 26](https://github.com/curl/curl/blob/curl-7_81_0/src/tool_main.h#L26)), và `--max-redirs 5` hạ nó xuống còn 5.

Script tiếp theo lặp lại năm mã chuyển hướng và mã lạ 399 bằng `fetch()` có content POST, từ một trang trên web server. Như ở mục 4.3, Chrome mở trang bằng địa chỉ IP.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The same POST redirects in a browser: a page on the web server calls
# fetch() with a POST body to 301, 302, 303, 307, 308 and an unknown 399
# with Location; the target (status_echo.py) tells what it received.
# Headless Chrome on the laptop loads the page and prints the results.
#   unshare --user --map-root-user --net --mount bash status_chrome.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &
cat > /run/www/fetch.html <<'EOF'
<!doctype html>
<link rel="icon" href="data:,">
<pre id="out"></pre>
<script>
(async () => {
    const lines = [];
    for (const c of [301, 302, 303, 307, 308, 399]) {
        const r = await fetch('/r' + c, {method: 'POST', body: 'name=laptop'});
        const text = (await r.text()).trim() || '(empty body)';
        lines.push(c + ' status=' + r.status + ' redirected=' + r.redirected + ' ' + text);
    }
    document.getElementById('out').textContent = lines.join('\n');
})();
</script>
EOF
web_start <<'EOF'
server {
    listen 80;
    root /run/www;
    location = /r301 { return 301 /target; }
    location = /r302 { return 302 /target; }
    location = /r303 { return 303 /target; }
    location = /r307 { return 307 /target; }
    location = /r308 { return 308 /target; }
    location = /r399 { add_header Location /target always; return 399; }
    location = /target { proxy_pass http://127.0.0.1:8080; }
}
EOF
ip netns exec laptop google-chrome --version
ip netns exec laptop google-chrome --headless=new --no-sandbox --user-data-dir=/run/chrome \
    --virtual-time-budget=10000 --dump-dom http://198.51.100.10/fetch.html > /run/dom.html 2> /run/chrome.err
sed 's/<[^>]*>//g' /run/dom.html | grep -E '^[0-9]{3} status='
grep -E '^(POST|GET) /r[0-9]+ |^(POST|GET) /target ' /run/nginx/access.log | cut -d' ' -f1-3
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_chrome.sh
# -> Google Chrome 159.0.8154.112 
# -> 301 status=200 redirected=true GET /target length=0 ctype=-
# -> 302 status=200 redirected=true GET /target length=0 ctype=-
# -> 303 status=200 redirected=true GET /target length=0 ctype=-
# -> 307 status=200 redirected=true POST /target length=11 ctype=text/plain;charset=UTF-8
# -> 308 status=200 redirected=true POST /target length=11 ctype=text/plain;charset=UTF-8
# -> 399 status=399 redirected=false (empty body)
# -> POST /r301 301
# -> GET /target 200
# -> POST /r302 302
# -> GET /target 200
# -> POST /r303 303
# -> GET /target 200
# -> POST /r307 307
# -> POST /target 200
# -> POST /r308 308
# -> POST /target 200
# -> POST /r399 399
```

</details>

Chrome đổi phương thức giống curl. Quyết định nằm ở `ComputeMethodForRedirect()` ([net/url_request/redirect_info.cc dòng 29-33](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/url_request/redirect_info.cc#29)): 303 với mọi phương thức trừ HEAD, và POST gặp 301 hay 302, đều thành GET. Chuẩn Fetch của WHATWG, chuẩn mà `fetch()` hiện thực, có cùng quy tắc ([Fetch, HTTP-redirect fetch](https://fetch.spec.whatwg.org/commit-snapshots/a6bf6049c21a475a4eb11e747021201174f1d683/#http-redirect-fetch)). `text/plain;charset=UTF-8` là `Content-Type` mặc định của `fetch()` khi content là một chuỗi. Khác curl, Chrome không theo mã 399. Nó chỉ coi 301, 302, 303, 307 và 308 là chuyển hướng ([net/http/http_response_headers.cc dòng 1235-1242](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_response_headers.cc#1235)), nên trang nhận chính response 399. Cả hai client đều đúng, vì RFC chỉ nói MAY.

### 5.4. Lỗi 4xx và 5xx

Mã 4xx báo lỗi ở phía client, mã 5xx báo lỗi ở phía server. Lab cuối của mục này cho nginx tự tạo các mã lỗi hay gặp: 401 với xác thực Basic, 429 từ giới hạn tốc độ, 503 kèm `Retry-After`, 413 khi content quá lớn, 502 và 504 khi làm gateway. Mỗi ca in dòng status, field liên quan và dòng error log của nginx. File mật khẩu được tạo trong script bằng `openssl passwd -apr1` với salt cố định, để dòng của nó giống nhau ở mọi lần chạy.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# 401 with Basic authentication, then the error codes nginx makes itself:
# 429 from limit_req, 503 with Retry-After, 413, 502 and 504 from a proxy.
# Each case prints the status line, the header in question and the line
# nginx wrote to its error log. The three requests to /limited.txt, all on
# one connection, also go to an access log of their own with
# $connection_time, which counts from the accept of the connection on the
# clock that limit_req uses. From it the script prints when nginx handled
# each request, in ms after the first, and the excess that limit_req
# computes from those times. The 504 case runs five more times, timed in ms.
#   unshare --user --map-root-user --net --mount bash status_errors.sh
export LC_ALL=C
. ./office.sh
. ./tlsnet.sh
. ./web.sh
ip netns exec web python3 status_echo.py 127.0.0.1 8080 &
mkdir -p /run/www/private
echo 'payroll' > /run/www/private/index.html
echo 'ok' > /run/www/limited.txt
printf 'laptop:%s\n' "$(openssl passwd -apr1 -salt Kz0b2x7Q s3cret)" > /run/nginx/htpasswd
cat /run/nginx/htpasswd
web_start <<'EOF'
limit_req_zone $binary_remote_addr zone=one:1m rate=1r/s;
map $status $retry_after { 429 1; default ""; }
log_format conn_time '$connection_time $status';
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /private/ { auth_basic "Office"; auth_basic_user_file /run/nginx/htpasswd; }
    location = /limited.txt {
        limit_req zone=one;
        limit_req_status 429;
        add_header Retry-After $retry_after always;
        access_log /run/nginx/limited.log conn_time;
    }
    location = /maint { add_header Retry-After 120 always; return 503; }
    location = /upload { client_max_body_size 1k; proxy_pass http://127.0.0.1:8080; }
    location = /down { proxy_pass http://127.0.0.1:8099; }
    location = /slow { proxy_read_timeout 1s; proxy_pass http://127.0.0.1:8080/slow?delay=3; }
}
EOF
lap() { ip netns exec laptop "$@"; }
heads() {                                     # heads REGEX CURL_ARGS: status line and chosen fields
    local re=$1
    shift
    lap curl -s -o /dev/null -D - "$@" | grep -E "^HTTP/|$re" | tr -d '\r'
}
errlog() {                                    # error-log lines matching REGEX, without date and pid
    grep -E "$1" /run/nginx/error.log |
        sed -E 's/^.*\[(error|info|warn)\] [0-9]+#[0-9]+: \*[0-9]+ /[\1] /; s/, server: .*//'
}
URL=http://www.example.net

echo '== 401 and Basic authentication'
echo '-- no credentials'
heads '^WWW-Authenticate' $URL/private/
errlog 'no user/password'
echo '-- -u laptop:wrong'
heads '^WWW-Authenticate' -u laptop:wrong $URL/private/
errlog 'password mismatch'
echo '-- -u guest:s3cret'
heads '^WWW-Authenticate' -u guest:s3cret $URL/private/
errlog 'was not found'
echo '-- -u laptop:s3cret'
auth=$(lap curl -sv -o /dev/null -u laptop:s3cret $URL/private/ 2>&1 | tr -d '\r' | grep -E '^> Authorization|^< HTTP/')
echo "$auth"
echo "$auth" | grep -o -E '[A-Za-z0-9+/=]{8,}$' | base64 -d
echo

echo '== 429 from limit_req, three requests on one connection'
lap curl -s -D /run/h.txt -o /dev/null $URL/limited.txt -o /dev/null $URL/limited.txt -o /dev/null $URL/limited.txt
grep -E '^HTTP/|^Retry-After' /run/h.txt | tr -d '\r'
errlog 'limiting requests'
python3 - /run/nginx/limited.log <<'PY'
import sys
t = [float(line.split()[0]) for line in open(sys.argv[1])]
ms = [round((x - t[0]) * 1000) for x in t]
print('handled at, ms after the first:', *ms)
print('excess = 1000 - ms:', *[1000 - m for m in ms[1:]])
PY

echo '== 503 with Retry-After'
heads '^Retry-After' $URL/maint

echo '== 413: 2048-byte POST, client_max_body_size 1k'
head -c 2048 /dev/zero > /run/body_2k
heads '^Content-Length' --data-binary @/run/body_2k $URL/upload
errlog 'too large body'

echo '== 502: upstream port closed'
heads '^Content-Length' $URL/down
errlog 'connect\(\) failed'

echo '== 504: proxy_read_timeout 1s, backend answers after 3 s'
heads '^Content-Length' $URL/slow
errlog 'timed out'
for i in 1 2 3 4 5; do
    lap curl -s -o /dev/null -w '%{http_code} %{time_total}\n' $URL/slow
done | awk '{ printf "%s %.0f\n", $1, $2 * 1000 }' | tee /run/slow.txt
(echo 'status time_total_ms'; cat /run/slow.txt) | python3 stats.py
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash status_errors.sh
# -> laptop:$apr1$Kz0b2x7Q$JStwer0ABF5hur2f2zw4..
# -> == 401 and Basic authentication
# -> -- no credentials
# -> HTTP/1.1 401 Unauthorized
# -> WWW-Authenticate: Basic realm="Office"
# -> [info] no user/password was provided for basic authentication, client: 203.0.113.2
# -> -- -u laptop:wrong
# -> HTTP/1.1 401 Unauthorized
# -> WWW-Authenticate: Basic realm="Office"
# -> [error] user "laptop": password mismatch, client: 203.0.113.2
# -> -- -u guest:s3cret
# -> HTTP/1.1 401 Unauthorized
# -> WWW-Authenticate: Basic realm="Office"
# -> [error] user "guest" was not found in "/run/nginx/htpasswd", client: 203.0.113.2
# -> -- -u laptop:s3cret
# -> > Authorization: Basic bGFwdG9wOnMzY3JldA==
# -> < HTTP/1.1 200 OK
# -> laptop:s3cret
# -> == 429 from limit_req, three requests on one connection
# -> HTTP/1.1 200 OK
# -> HTTP/1.1 429 Too Many Requests
# -> Retry-After: 1
# -> HTTP/1.1 429 Too Many Requests
# -> Retry-After: 1
# -> [error] limiting requests, excess: 0.980 by zone "one", client: 203.0.113.2
# -> [error] limiting requests, excess: 0.959 by zone "one", client: 203.0.113.2
# -> handled at, ms after the first: 0 20 41
# -> excess = 1000 - ms: 980 959
# -> == 503 with Retry-After
# -> HTTP/1.1 503 Service Temporarily Unavailable
# -> Retry-After: 120
# -> == 413: 2048-byte POST, client_max_body_size 1k
# -> HTTP/1.1 413 Request Entity Too Large
# -> Content-Length: 183
# -> [error] client intended to send too large body: 2048 bytes, client: 203.0.113.2
# -> == 502: upstream port closed
# -> HTTP/1.1 502 Bad Gateway
# -> Content-Length: 157
# -> [error] connect() failed (111: Connection refused) while connecting to upstream, client: 203.0.113.2
# -> == 504: proxy_read_timeout 1s, backend answers after 3 s
# -> HTTP/1.1 504 Gateway Time-out
# -> Content-Length: 167
# -> [error] upstream timed out (110: Connection timed out) while reading response header from upstream, client: 203.0.113.2
# -> 504 1042
# -> 504 1042
# -> 504 1042
# -> 504 1042
# -> 504 1042
# -> column          n   median  min-max
# -> status          5      504  504-504
# -> time_total_ms   5     1042  1042-1042
```

</details>

**401 và xác thực Basic.** HTTP xác thực theo kiểu thách thức và trả lời (challenge-response) ([RFC 9110 mục 11](https://www.rfc-editor.org/rfc/rfc9110#section-11)). Server từ chối bằng 401 và "MUST send a WWW-Authenticate header field ... containing at least one challenge" ([RFC 9110 mục 15.5.2](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.2)). Client gửi lại request kèm field `Authorization` mang thông tin xác thực. Với scheme Basic, `Authorization` mang user, dấu `:` và mật khẩu, mã hóa Base64. Challenge Basic trong `WWW-Authenticate` bắt buộc có tham số `realm` ([RFC 7617 mục 2](https://www.rfc-editor.org/rfc/rfc7617#section-2)). Output cho thấy ba điều:

- Ba ca thất bại nhận cùng một 401 với `WWW-Authenticate: Basic realm="Office"` ([ngx_http_auth_basic_module.c dòng 319-345](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_auth_basic_module.c#L319-L345)). Chỉ error log phân biệt được chúng: thiếu thông tin xác thực ghi ở mức info ([dòng 122-129](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_auth_basic_module.c#L122-L129)), sai mật khẩu ([dòng 310-314](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_auth_basic_module.c#L310-L314)) và user không tồn tại ([dòng 266-270](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_auth_basic_module.c#L266-L270)) ghi ở mức error. Client không đoán được user nào tồn tại.
- `base64 -d` giải `bGFwdG9wOnMzY3JldA==` ra `laptop:s3cret`. Base64 chỉ là cách mã hóa, không phải mật mã: ai đọc được request là đọc được mật khẩu. Vì vậy Basic chỉ an toàn trên HTTPS.
- nginx không lưu mật khẩu gốc. Dòng đầu Output là chuỗi băm MD5 kiểu Apache (định dạng `apr1`, salt `Kz0b2x7Q`). nginx băm lại mật khẩu nhận được với salt đó rồi so hai chuỗi ([dòng 286-314](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_auth_basic_module.c#L286-L314)). Địa chỉ client trong log là 203.0.113.2, địa chỉ WAN của router, vì router NAT laptop.

**429 và 503 kèm `Retry-After`.** 429 (Too Many Requests) báo client đã gửi quá nhiều request trong một khoảng thời gian, và "MAY include a Retry-After header" ([RFC 6585 mục 4](https://www.rfc-editor.org/rfc/rfc6585#section-4)). Module `limit_req` với `rate=1r/s` cho request đầu qua và từ chối hai request sau trên cùng kết nối. Mã từ chối mặc định của module là 503, lab đổi thành 429 bằng `limit_req_status` ([ngx_http_limit_req_module.c dòng 823-824](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_limit_req_module.c#L823-L824)). Con số `excess` trong log là lượng vượt, tính theo phần nghìn request. Với client đã biết, nó bằng lượng vượt cũ trừ đi lượng đã giảm theo tốc độ `rate` kể từ request được nhận gần nhất, cộng 1000 cho request mới. Request bị từ chối khi kết quả lớn hơn `burst`, ở đây là 0 ([dòng 445-464](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_limit_req_module.c#L445-L464)). Dòng `handled at` cho biết nginx xử lý mỗi request lúc nào, tính bằng ms sau request đầu. Script lấy số đó từ biến `$connection_time`, vốn đo bằng cùng đồng hồ với `limit_req` ([ngx_http_variables.c dòng 2419](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_variables.c#L2419), [ngx_http_limit_req_module.c dòng 416](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_limit_req_module.c#L416)). Ba request đi trên cùng kết nối, và curl chờ response trước rồi mới gửi request sau, nên chúng cách nhau khoảng một RTT. Request bị từ chối không cập nhật mốc thời gian ([dòng 462-471](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_limit_req_module.c#L462-L471)), nên cả request thứ hai lẫn thứ ba đều tính từ mốc của request đầu. Dòng `excess` tính 1000 - 20 = 980 và 1000 - 41 = 959, đúng hai số `0.980` và `0.959` trong log. Giữa các lần chạy, hai khoảng thời gian có thể lệch 1 ms, và lượng vượt đổi theo.

`Retry-After` có hai dạng: một ngày HTTP, hoặc số giây phải chờ ([RFC 9110 mục 10.2.3](https://www.rfc-editor.org/rfc/rfc9110#section-10.2.3)). `Retry-After: 120` của 503 nghĩa là 2 phút, và khi đi với 503 nó "indicates how long the service is expected to be unavailable to the client". Lab dùng `add_header ... always` vì không có `always` thì field không vào được response lỗi, như ở mục 4.2. Một `map` theo mã status chỉ đặt giá trị cho 429, và `add_header` bỏ qua giá trị rỗng ([ngx_http_headers_filter_module.c dòng 573](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_headers_filter_module.c#L573)), nên response 200 không có `Retry-After`.

**413, 502 và 504.**

- **413.** POST 2048 byte vào location có `client_max_body_size 1k`. nginx so `Content-Length` khai báo với giới hạn ngay khi chọn location ([ngx_http_core_module.c dòng 1002-1019](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1002-L1019)), giống ca 2 MiB ở mục 5.2, nên không đọc byte content nào.
- **502.** nginx làm gateway tới một port không có chương trình nào nghe. `connect()` trả lỗi 111 (ECONNREFUSED), và nginx đổi lỗi không phải timeout thành 502 ([ngx_http_upstream.c dòng 3042-3051](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L3042-L3051), [dòng 4661-4662](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4661-L4662)). [RFC 9110 mục 15.6.3](https://www.rfc-editor.org/rfc/rfc9110#section-15.6.3) định nghĩa 502 cho trường hợp gateway "received an invalid response from an inbound server". nginx dùng nó cả khi không có response nào.
- **504.** `proxy_read_timeout 1s`, còn backend trả lời sau 3 giây. Timer đọc của nginx hết hạn khi đang chờ phần đầu response ([ngx_http_upstream.c dòng 2455-2459](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L2455-L2459)), và nginx đổi timeout thành 504 ([dòng 4618-4633](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L4618-L4633)). Lỗi 110 (ETIMEDOUT) do nginx tự đặt cho timer của nó, không phải TCP hết giờ. Trung vị của 5 lần là 1042 ms. Con số đó gồm bắt tay TCP 20 ms, request 10 ms, timer 1000 ms và response 10 ms, còn 1042 - 20 - 10 - 1000 - 10 = 2 ms là phần còn lại ngoài RTT và timer. Giữa các lần chạy, min-max có thể rộng thêm 1-2 ms.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(1042 - 20 - 10 - 1000 - 10)'
# -> 2
```

</details>

Reason phrase của nginx lệch khỏi RFC 9110 ở vài mã. RFC đổi tên 413 thành "Content Too Large" ([RFC 9110 mục 15.5.14](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.14)), còn nginx vẫn gửi `Request Entity Too Large` của RFC 2616. Tương tự, nginx gửi `Service Temporarily Unavailable` cho 503 và `Gateway Time-out` cho 504 ([ngx_http_header_filter_module.c dòng 100-125](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L100-L125)). Như mục 4.2 đã nói, client bỏ qua reason phrase, nên chỉ mã số có nghĩa.

## 6. Nội dung

Content của một response thường mang một representation của tài nguyên (mục 4.1). Representation gồm dữ liệu và metadata cho biết cách hiểu dữ liệu đó ([RFC 9110 mục 8](https://www.rfc-editor.org/rfc/rfc9110#section-8)). Một tài nguyên có thể có nhiều representation, khác nhau ở định dạng, ngôn ngữ hay cách nén. Server chọn một representation cho mỗi request, dựa trên các field `Accept-*` mà client gửi ([RFC 9110 mục 12](https://www.rfc-editor.org/rfc/rfc9110#section-12)). Mục 6.1 nói về metadata, mục 6.2 nói về cách chọn. Mục 6.3 cho nginx chọn giữa bản gốc và bản gzip của một trang, còn mục 6.4 giải nén lại một response gzip từ byte trên dây.

### 6.1. Metadata của representation

[RFC 9110 mục 8.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.1) mô tả dữ liệu của representation theo hai lớp có thứ tự: `representation-data := Content-Encoding( Content-Type( data ) )`. Lớp trong là định dạng của dữ liệu, do `Content-Type` cho biết. Lớp ngoài là các phép mã hóa áp lên dữ liệu, thường là nén, do `Content-Encoding` cho biết. Bên nhận gỡ lớp ngoài trước, rồi mới xử lý dữ liệu theo lớp trong.

Bảng dưới đây tóm tắt năm field metadata của RFC 9110 mục 8. Cột ví dụ lấy giá trị từ lab ở mục 6.3, trừ hai field mà lab không dùng.

<div align="center">

| Field | Cho biết | Ví dụ | Nguồn |
|:---|:---|:---|:---|
| `Content-Type` | Media type: định dạng của dữ liệu và cách xử lý nó sau khi gỡ content coding | `text/html; charset=utf-8` | [RFC 9110 mục 8.3](https://www.rfc-editor.org/rfc/rfc9110#section-8.3) |
| `Content-Encoding` | Các content coding đã áp lên representation, theo thứ tự áp | `gzip` | [RFC 9110 mục 8.4](https://www.rfc-editor.org/rfc/rfc9110#section-8.4) |
| `Content-Language` | Ngôn ngữ của người đọc mà representation nhắm tới; vắng mặt nghĩa là dành cho mọi ngôn ngữ | `da`, ví dụ của RFC | [RFC 9110 mục 8.5](https://www.rfc-editor.org/rfc/rfc9110#section-8.5) |
| `Content-Length` | Số byte của content, hoặc độ dài hiện tại của representation khi response không mang content | `44143` | [RFC 9110 mục 8.6](https://www.rfc-editor.org/rfc/rfc9110#section-8.6) |
| `Content-Location` | URI mà một GET tới đó sẽ nhận đúng representation này | lab không dùng | [RFC 9110 mục 8.7](https://www.rfc-editor.org/rfc/rfc9110#section-8.7) |

</div>

**Content-Type.** Media type có dạng `type/subtype`, có thể kèm tham số sau dấu chấm phẩy ([RFC 9110 mục 8.3.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.3.1)). RFC ghi rõ "The type and subtype tokens are case-insensitive". Tham số `charset` cho biết cách mã hóa ký tự của văn bản ([RFC 9110 mục 8.3.2](https://www.rfc-editor.org/rfc/rfc9110#section-8.3.2)). Bên gửi một thông điệp có content "SHOULD generate a Content-Type header field", trừ khi chính nó không biết media type. Khi field này vắng mặt, bên nhận "MAY either assume a media type of "application/octet-stream" ... or examine the data to determine its type". Cách thứ hai gọi là MIME sniffing. RFC 9110 mục 8.3 cảnh báo rằng nó "risks drawing incorrect conclusions about the data". Mục 6.3 cho thấy Chrome dùng MIME sniffing với một trang thiếu `Content-Type`.

**Content-Encoding.** RFC 9110 mục 8.4.1 đăng ký ba content coding. `compress` là mã LZW, `deflate` là định dạng zlib chứa một luồng deflate, còn `gzip` là mã LZ77 kèm CRC 32 bit, định dạng mà chương trình nén file gzip tạo ra ([RFC 9110 mục 8.4.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.4.1)). Coding `br` (Brotli) được đăng ký sau, ở [RFC 7932 mục 13](https://www.rfc-editor.org/rfc/rfc7932#section-13). Tên coding không phân biệt hoa thường. Bên nhận "SHOULD consider" `x-gzip` tương đương với `gzip` ([RFC 9110 mục 8.4.1.3](https://www.rfc-editor.org/rfc/rfc9110#section-8.4.1.3)). Bên đã áp coding "MUST generate a Content-Encoding header field that lists the content codings in the order in which they were applied" ([RFC 9110 mục 8.4](https://www.rfc-editor.org/rfc/rfc9110#section-8.4)). Tên `identity` nghĩa là không mã hóa. Nó dành riêng cho `Accept-Encoding`, nên "SHOULD NOT be included" trong `Content-Encoding`.

**Content coding và transfer coding.** Mã hóa chunked ở mục 3.1 là một transfer coding, báo bằng field `Transfer-Encoding` của HTTP/1.1 ([RFC 9112 mục 6.1](https://www.rfc-editor.org/rfc/rfc9112#section-6.1)). RFC 9112 viết rằng "Transfer-Encoding is a property of the message, not of the representation". Bất kỳ bên nhận nào trên đường đi cũng "MAY decode the received transfer coding(s)", miễn là sửa field cho khớp. HTTP/2 không dùng được mã hóa chunked ([RFC 9113 mục 8.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.1)) và cấm field `Transfer-Encoding` ([RFC 9113 mục 8.2.2](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.2)). Content coding thì thuộc về representation. RFC 9110 mục 8.4 viết rằng "the representation is defined in terms of the coded form, and all other metadata about the representation is about the coded form". Vì vậy bản gzip và bản gốc là hai representation khác nhau của cùng tài nguyên. `ETag` và `Content-Length` của bản gzip nói về byte đã nén. Bản nén thường chỉ được giải nén "just prior to rendering or analogous usage".

**Content-Length.** Khi response mang content, `Content-Length` là số byte của content và dùng để phân định thông điệp (mục 3.1). Ngoài trường hợp đó, nó là "the selected representation's current length" ([RFC 9110 mục 8.6](https://www.rfc-editor.org/rfc/rfc9110#section-8.6)). Response cho HEAD được mang field này, nhưng giá trị phải bằng số byte mà response cho GET sẽ mang. Response 304 cũng vậy, so với response 200. Response 1xx, 204 và response 2xx cho CONNECT thì không được mang `Content-Length`. Mục 6.3 kiểm tra quy tắc HEAD trên một response gzip, khi nginx không biết trước độ dài bản nén.

Hình dưới đây xếp các lớp của response gzip ở mục 6.4, với số byte đo được trên dây.

<p align="center">
  <img src="images/http_content_layers.svg" alt="Năm lớp của một response gzip: dữ liệu 44143 byte, gzip 3825 byte, chunked 3837 byte, thông điệp 4125 byte, ba segment TCP">
</p>

nginx đi từ trên xuống. Nó nén file 44143 byte thành content gzip 3825 byte, bọc content vào khung chunk thành body 3837 byte, rồi thêm phần đầu 288 byte. TCP chia 4125 byte đó thành ba segment. Bên nhận đi ngược lên. curl trong lab ở mục 6.3 dừng ở hàng thứ hai, vì lab không yêu cầu nó giải nén. Hàng thứ hai là representation, nên `ETag` và cache nói về nó. Hàng thứ ba chỉ thuộc về một chặng HTTP/1.1.

### 6.2. Thương lượng nội dung

Việc chọn representation gọi là thương lượng nội dung (content negotiation). [RFC 9110 mục 12](https://www.rfc-editor.org/rfc/rfc9110#section-12) nêu ba kiểu thương lượng thấy được trong giao thức.

<div align="center">

| Kiểu | Bên chọn | Dựa vào | Ví dụ |
|:---|:---|:---|:---|
| Proactive, còn gọi là server-driven ([RFC 9110 mục 12.1](https://www.rfc-editor.org/rfc/rfc9110#section-12.1)) | Server | Các field `Accept-*` của request, có thể cả địa chỉ client hay `User-Agent` | nginx gửi bản gzip cho request có `Accept-Encoding: gzip` |
| Reactive, còn gọi là agent-driven ([RFC 9110 mục 12.2](https://www.rfc-editor.org/rfc/rfc9110#section-12.2)) | User agent | Danh sách representation trong response đầu tiên | Response 300 hoặc 406 kèm danh sách để chọn |
| Request content ([RFC 9110 mục 12.3](https://www.rfc-editor.org/rfc/rfc9110#section-12.3)) | User agent, cho các request sau | Field mà server gửi trong response trước | `Accept-Encoding` trong response cho biết server nhận content nén theo coding nào |

</div>

Mục này chỉ xét kiểu proactive, kiểu mà nginx dùng để chọn gzip. Client nêu ý muốn qua bốn field: `Accept` cho media type, `Accept-Charset` cho charset, `Accept-Encoding` cho content coding và `Accept-Language` cho ngôn ngữ. `Accept-Charset` nay đã bị bỏ (deprecated). Lý do là UTF-8 gần như có ở mọi nơi, còn một danh sách charset chi tiết khiến passive fingerprinting "far too easy" ([RFC 9110 mục 12.5.2](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.2)). Fingerprinting là cách nhận ra cùng một user agent qua thời gian từ tập đặc điểm riêng của nó ([RFC 9110 mục 17.13](https://www.rfc-editor.org/rfc/rfc9110#section-17.13)). Trong các mặt trái của kiểu proactive mà RFC 9110 mục 12.1 nêu, có hai điều liên quan tới mục này. Mô tả khả năng của client trong mọi request vừa tốn vừa hại quyền riêng tư, và kiểu này "limits the reusability of responses for shared caching".

**Quality value.** Mỗi giá trị trong các field `Accept-*` có thể kèm trọng số `q`, gọi là quality value (qvalue) ([RFC 9110 mục 12.4.2](https://www.rfc-editor.org/rfc/rfc9110#section-12.4.2)). Trọng số là số thực từ 0 tới 1, "where 0.001 is the least preferred and 1 is the most preferred". Riêng 0 nghĩa là không chấp nhận, và thiếu `q` thì trọng số là 1. Bên gửi không được viết quá ba chữ số sau dấu chấm. Ví dụ của RFC là `Accept: audio/*; q=0.2, audio/basic`. Nó nghĩa là "I prefer audio/basic, but send me any audio type if it is the best available after an 80% markdown in quality" ([RFC 9110 mục 12.5.1](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.1)).

**Accept-Encoding.** Server dùng ba quy tắc của [RFC 9110 mục 12.5.3](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.3) để biết một coding có chấp nhận được không:

1. Request không có `Accept-Encoding` thì mọi coding đều chấp nhận được.
2. Representation không có coding (identity) chấp nhận được, trừ khi field ghi `identity;q=0`, hoặc ghi `*;q=0` mà không có mục riêng cho `identity`.
3. Coding có tên trong field thì chấp nhận được, trừ khi đi kèm `q=0`.

Thêm bốn chi tiết. Dấu `*` "matches any available content coding not explicitly listed in the field". Coding không có tên trong field và không khớp `*` thì không chấp nhận được ([RFC 9110 mục 12.4.3](https://www.rfc-editor.org/rfc/rfc9110#section-12.4.3)). Giá trị rỗng nghĩa là user agent không muốn coding nào. Khi có nhiều coding cùng mục đích, "the acceptable content coding with the highest non-zero qvalue is preferred".

**Khi không có representation nào chấp nhận được.** Server có hai lựa chọn: "either honor the header field by sending a 406 (Not Acceptable) response or disregard the header field" ([RFC 9110 mục 12.4.1](https://www.rfc-editor.org/rfc/rfc9110#section-12.4.1)). Vì vậy client không thể trông vào việc server luôn theo ý muốn của nó. RFC 9110 mục 12.1 nói server có thể thấy một response trái ý client "is better than sending a 406 (Not Acceptable) response".

**Vary.** Response được chọn theo request cần cho cache biết nó đã chọn theo những field nào. Field `Vary` liệt kê các field của request "that might have had a role in selecting the representation for this response" ([RFC 9110 mục 12.5.5](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.5)). Mục đích đầu tiên của nó là để cache "MUST NOT use this response to satisfy a later request unless the later request has the same values for the listed header fields". Nói cách khác, `Vary` thêm các field đó vào khóa tra cache. [RFC 9111 mục 4.1](https://www.rfc-editor.org/rfc/rfc9111#section-4.1) đặt cùng quy tắc ở phía cache. `Vary: *` nghĩa là cache không tự quyết được và phải chuyển request tới origin server. Origin server "SHOULD generate a Vary header field on a cacheable response when it wishes that response to be selectively reused for subsequent requests".

**Một origin server thương lượng theo RFC.** RFC 9110 mục 12.1 không quy định thuật toán chọn. Nó chỉ nói các field của request "encourage an algorithm located at the server to select the preferred representation". [RFC 9110 mục 12](https://www.rfc-editor.org/rfc/rfc9110#section-12) viết thêm rằng sự nhất quán giữa các representation "is determined entirely by whatever entity or algorithm selects or generates those responses". nginx chỉ thương lượng việc nén (mục 6.3), nên lab dưới đây dùng một origin server nhỏ viết bằng Python. Thuật toán của nó là một cách đọc các quy tắc ở trên, không phải cách duy nhất.

Origin server Python là chương trình thứ nhất dưới đây. Nó phục vụ một tài nguyên, `/status`, là báo cáo trạng thái dịch vụ của Example Net, trên port 80 của web server. Tài nguyên có 12 representation, đủ mọi tổ hợp của ba media type, hai ngôn ngữ `en-US`, `vi` và hai coding identity, gzip. Mỗi field chọn một chiều, độc lập với hai field kia:

- `Accept` chọn media type. Trọng số của một type lấy từ media range cụ thể nhất khớp với nó, vì [RFC 9110 mục 12.5.1](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.1) viết "If more than one media range applies to a given type, the most specific reference has precedence".
- `Accept-Language` chọn ngôn ngữ bằng basic filtering của [RFC 4647 mục 3.3.1](https://www.rfc-editor.org/rfc/rfc4647#section-3.3.1), cách so khớp mà [RFC 9110 mục 12.5.4](https://www.rfc-editor.org/rfc/rfc9110#section-12.5.4) nhắc tới. Một language range khớp một tag khi nó bằng tag, hoặc bằng một tiền tố của tag mà ký tự ngay sau là `-`, không phân biệt hoa thường.
- `Accept-Encoding` chọn coding theo ba quy tắc ở trên.

Trọng số cao nhất thắng, và khi bằng nhau thì thứ tự mà server liệt kê quyết định. Request thiếu một field thì mọi giá trị của chiều đó nhận trọng số 1. Khi một chiều không còn giá trị nào chấp nhận được, origin server trả 406. Đây là lựa chọn của nó, vì như đoạn trên, RFC 9110 mục 12.4.1 cũng cho phép bỏ qua field. Mọi response, kể cả 406, mang `Vary: Accept, Accept-Language, Accept-Encoding`.

Script thứ hai chạy origin server, rồi dùng curl trên laptop gửi bảy request. Request gốc (ca 1) có `Accept: text/html, application/json;q=0.9`, `Accept-Language: en` và không có `Accept-Encoding`. Mỗi ca khác đổi đúng một trong ba field đó. Với mỗi ca, script in status, số byte content mà curl nhận, các field của response và dòng quyết định của origin server. Dòng quyết định được tách thành ba dòng `type:`, `lang:` và `coding:`. Trong đó `X q [R]` nghĩa là giá trị X nhận trọng số q từ range R, `[-]` là không range nào khớp, còn `[absent]` là request không có field đó.

<details>
<summary>Code (nego_origin.py)</summary>

```python
#!/usr/bin/env python3
# A small origin server with proactive content negotiation (RFC 9110
# section 12.1) for one resource, /status: the service status report of
# Example Net. It offers 12 representations, every combination of
#   media type  text/html, application/json, text/plain (charset utf-8 for text)
#   language    en-US, vi
#   coding      identity, gzip
# and chooses each dimension from one request field:
#   Accept           the most specific matching media range gives the
#                    qvalue (section 12.5.1)
#   Accept-Language  basic filtering of RFC 4647 section 3.3.1 decides which
#                    ranges match a tag; the most specific of them gives the
#                    qvalue
#   Accept-Encoding  the three rules of section 12.5.3; an identity that the
#                    field does not mention is acceptable, but ranks below
#                    every listed coding with q > 0
# A missing q is 1 and q=0 means not acceptable (section 12.4.2); a value
# no range matches is not acceptable (section 12.4.3); a missing field
# makes every value acceptable with q 1 (section 12.4.1). The highest qvalue
# wins; a tie goes to the first value in the server's order above. If a
# dimension has no acceptable value the answer is 406 (section 12.4.1 also
# allows ignoring the field). Every response has
#   Vary: Accept, Accept-Language, Accept-Encoding
# Each request writes one decision line to stderr: for each field, every
# candidate with its qvalue and, in brackets, the range that gave it, then
# the choice, then the status.
#   python3 nego_origin.py PORT
import gzip
import http.server
import json
import re
import sys

port = int(sys.argv[1])
types = ['text/html', 'application/json', 'text/plain']
langs = ['en-US', 'vi']
codings = ['identity', 'gzip']
vary = 'Accept, Accept-Language, Accept-Encoding'

text = {                                      # the report; Vietnamese as \u escapes, sent as UTF-8
    'en-US': ('Example Net service status', 'running'),
    'vi': ('Tr\u1ea1ng th\u00e1i d\u1ecbch v\u1ee5 Example Net', '\u0111ang ch\u1ea1y'),
}
services = ['Web www.example.net', 'Mail mail.example.net', 'DNS ns1.example.net',
            'VPN vpn.example.net', 'Backup backup.example.net']


def body(mtype, lang):                        # the bytes of one representation before any coding
    title, state = text[lang]
    if mtype == 'application/json':
        doc = {'title': title, 'updated': '2026-12-22T08:00:00Z',
               'services': {s.split()[0]: state for s in services}}
        return (json.dumps(doc, ensure_ascii=False, indent=1) + '\n').encode()
    if mtype == 'text/plain':
        lines = [title, 'updated 2026-12-22 08:00 UTC'] + ['%s: %s' % (s, state) for s in services]
        return ('\n'.join(lines) + '\n').encode()
    rows = ''.join('<tr><td>%s<td>%s\n' % (s, state) for s in services)
    return ('<!DOCTYPE html>\n<html lang="%s">\n<title>%s</title>\n<h1>%s</h1>\n'
            '<p>Updated 2026-12-22 08:00 UTC</p>\n<table>\n%s</table>\n</html>\n'
            % (lang, title, title, rows)).encode()


def members(value):                           # field value -> [(item, {param: value}, q)]
    out = []
    for m in value.split(','):
        parts = [p.strip() for p in m.split(';')]
        if not parts[0]:
            continue                          # empty list element (section 5.6.1.2)
        params = {}
        q = 1.0                               # no "q" parameter: weight 1 (section 12.4.2)
        ok = True
        for p in parts[1:]:
            k, _, v = p.partition('=')
            k = k.strip().lower()
            v = v.strip().strip('"').lower()
            if k == 'q':                      # "q" is case-insensitive, any position (12.4.2, 12.5.1)
                ok = re.fullmatch(r'0(\.\d{0,3})?|1(\.0{0,3})?', v) is not None
                q = float(v) if ok else 0.0
            elif k:
                params[k] = v
        if ok:                                # a member with an invalid qvalue is ignored
            out.append((parts[0].lower(), params, q))
    return out


def type_q(ranges, mtype):                    # section 12.5.1: most specific matching range
    params = {'charset': 'utf-8'} if mtype.startswith('text/') else {}
    best = None
    for r, rparams, q in ranges:
        if r == '*/*':
            level = 0
        elif r == mtype.split('/')[0] + '/*':
            level = 1
        elif r == mtype:
            level = 2
        else:
            continue
        if any(params.get(k) != v for k, v in rparams.items()):
            continue                          # the range names a parameter the type lacks
        spec = (level, len(rparams))
        if best is None or spec > best[0]:    # equally specific: the first listed range
            label = r + ''.join(';%s=%s' % kv for kv in rparams.items())
            best = (spec, q, label)
    if best is None:
        return 0.0, '-'                       # section 12.4.3: not mentioned, not acceptable
    return best[1], best[2]


def lang_q(ranges, tag):                      # RFC 4647 section 3.3.1 match, most specific range
    t = tag.lower()
    best = None
    for r, _, q in ranges:
        if r == '*':
            spec = 0
        elif t == r or t.startswith(r + '-'):
            spec = r.count('-') + 1
        else:
            continue
        if best is None or spec > best[0]:
            best = (spec, q, r)
    if best is None:
        return 0.0, '-'
    return best[1], best[2]


def coding_q(entries, coding):                # section 12.5.3; None = identity not mentioned
    named = {c: q for c, _, q in reversed(entries)}  # a repeated name: the first one counts
    if coding in named:
        return named[coding], coding
    if '*' in named:                          # "*" matches what the field does not name
        return named['*'], '*'
    if coding == 'identity':                  # rule 2: acceptable by default
        return None, 'rule 2'
    return 0.0, '-'


def choose(name, field, offered, q_of):       # one dimension: (choice or None, log text)
    if field is None:                         # section 12.4.1: no preference
        cands = [(v, 1.0, 'absent') for v in offered]
    else:
        cands = [(v,) + q_of(members(field), v) for v in offered]
    ok = [c for c in cands if c[1] is None or c[1] > 0]
    rank = [(c[1] is not None, c[1] or 0) for c in ok]
    shown = ', '.join('%s %s [%s]' % (v, '-' if q is None else '%g' % q, src) for v, q, src in cands)
    if not ok:
        return None, '%s: %s -> none' % (name, shown)
    top = max(rank)
    pick = ok[rank.index(top)][0]             # index() finds the first: ties follow the offer order
    tie = ' (tie, server order)' if rank.count(top) > 1 else ''
    return pick, '%s: %s -> %s%s' % (name, shown, pick, tie)


class handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def field(self, name):                    # all lines of a field joined with ", " (section 5.3)
        lines = self.headers.get_all(name)
        return None if lines is None else ', '.join(lines)

    def do_GET(self):
        if self.path != '/status':
            self.send_error(404)
            return
        mtype, t_log = choose('type', self.field('Accept'), types, type_q)
        lang, l_log = choose('lang', self.field('Accept-Language'), langs, lang_q)
        coding, c_log = choose('coding', self.field('Accept-Encoding'), codings, coding_q)
        status = 200 if mtype and lang and coding else 406
        print('GET /status | %s | %s | %s | status %d' % (t_log, l_log, c_log, status), file=sys.stderr)
        if status == 406:                     # section 15.5.7: list what is available
            data = ('No acceptable representation of /status.\nAvailable: %s; %s; %s.\n'
                    % (', '.join(types), ', '.join(langs), ', '.join(codings))).encode()
            ctype = 'text/plain; charset=utf-8'
        else:
            data = body(mtype, lang)
            ctype = mtype + ('; charset=utf-8' if mtype.startswith('text/') else '')
        self.send_response(status)
        self.send_header('Content-Type', ctype)
        if status == 200:
            self.send_header('Content-Language', lang)
            if coding == 'gzip':
                data = gzip.compress(data, mtime=0)   # mtime 0: the same bytes on every run
                self.send_header('Content-Encoding', 'gzip')
        self.send_header('Vary', vary)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, fmt, *args):        # no access log; the decision lines are enough
        pass


http.server.HTTPServer(('', port), handler).serve_forever()
```

</details>

<details>
<summary>Code (nego.sh)</summary>

```bash
#!/bin/bash
# Proactive content negotiation on the web server: nego_origin.py serves
# /status, the service status report of Example Net, on port 80, and curl
# on the laptop asks for it seven times. The base request has
#   Accept: text/html, application/json;q=0.9
#   Accept-Language: en
# and no Accept-Encoding; each other case changes one of these three fields.
# For each case the script prints the field it changed, then
#   status, bytes of content curl received (curl does not decode gzip)
#   Content-Type, Content-Language, Content-Encoding (- when absent)
#   Vary
#   the server's decision line, one dimension per line: each candidate
#   with its qvalue and [the range that gave it], the choice, the status
# A gzip answer is also decoded and compared with the base answer, and the
# content of a 406 is printed. Needs no root:
#   unshare --user --map-root-user --net --mount bash nego.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
ip netns exec web python3 nego_origin.py 80 2> /run/nego.log &
origin=$!
until ip netns exec web ss -Htln 'sport = :80' | grep -q LISTEN; do sleep 0.05; done

hdr() {                                       # hdr NAME: a field of the last response, or -
    local v
    v=$(grep -i "^$1:" /run/head | cut -d' ' -f2- | tr -d '\r')
    echo "${v:--}"
}
ask() {                                       # ask N [FIELD VALUE]: the base request, FIELD set to VALUE
    local accept='text/html, application/json;q=0.9' lang=en coding= out
    local field=${2:-} value=${3:-}
    case $field in
        Accept) accept=$value ;;
        Accept-Language) lang=$value ;;
        Accept-Encoding) coding=$value ;;
    esac
    local h=(-H "Accept: $accept" -H "Accept-Language: $lang")
    if [ -n "$coding" ]; then
        h+=(-H "Accept-Encoding: $coding")
    fi
    if [ -n "$field" ]; then
        echo "== $1. $field: $value"
    else
        echo "== $1. base"
    fi
    out=$(ip netns exec laptop curl -s -o /run/body -D /run/head -w '%{http_code}, %{size_download} bytes' \
        "${h[@]}" http://www.example.net/status)
    echo "  $out"
    echo "  Content-Type: $(hdr Content-Type), Content-Language: $(hdr Content-Language)," \
        "Content-Encoding: $(hdr Content-Encoding)"
    echo "  Vary: $(hdr Vary)"
    tail -n 1 /run/nego.log | sed 's/^GET \/status | /  /; s/ | /\n  /g'
    if [ "$(hdr Content-Encoding)" = gzip ]; then
        echo "  gunzip: $(gunzip -c < /run/body | wc -c) bytes," \
            "$(gunzip -c < /run/body | cmp -s - /run/base && echo same || echo not the same) bytes as case 1"
    fi
    if [ "${out%%,*}" = 406 ]; then
        sed 's/^/    | /' /run/body
    fi
}

ask 1
cp /run/body /run/base
ask 2 Accept-Language 'vi;q=0.9, en;q=0.8'
ask 3 Accept-Language 'en-GB'
ask 4 Accept 'text/*;q=0.5, text/html;q=0'
ask 5 Accept 'image/png'
ask 6 Accept-Encoding 'br;q=1, gzip;q=0.5'
ask 7 Accept-Encoding '*;q=0'
kill $origin
wait $origin || true
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash nego.sh
# -> == 1. base
# ->   200, 378 bytes
# ->   Content-Type: text/html; charset=utf-8, Content-Language: en-US, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 1 [text/html], application/json 0.9 [application/json], text/plain 0 [-] -> text/html
# ->   lang: en-US 1 [en], vi 0 [-] -> en-US
# ->   coding: identity 1 [absent], gzip 1 [absent] -> identity (tie, server order)
# ->   status 200
# -> == 2. Accept-Language: vi;q=0.9, en;q=0.8
# ->   200, 422 bytes
# ->   Content-Type: text/html; charset=utf-8, Content-Language: vi, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 1 [text/html], application/json 0.9 [application/json], text/plain 0 [-] -> text/html
# ->   lang: en-US 0.8 [en], vi 0.9 [vi] -> vi
# ->   coding: identity 1 [absent], gzip 1 [absent] -> identity (tie, server order)
# ->   status 200
# -> == 3. Accept-Language: en-GB
# ->   406, 120 bytes
# ->   Content-Type: text/plain; charset=utf-8, Content-Language: -, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 1 [text/html], application/json 0.9 [application/json], text/plain 0 [-] -> text/html
# ->   lang: en-US 0 [-], vi 0 [-] -> none
# ->   coding: identity 1 [absent], gzip 1 [absent] -> identity (tie, server order)
# ->   status 406
# ->     | No acceptable representation of /status.
# ->     | Available: text/html, application/json, text/plain; en-US, vi; identity, gzip.
# -> == 4. Accept: text/*;q=0.5, text/html;q=0
# ->   200, 209 bytes
# ->   Content-Type: text/plain; charset=utf-8, Content-Language: en-US, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 0 [text/html], application/json 0 [-], text/plain 0.5 [text/*] -> text/plain
# ->   lang: en-US 1 [en], vi 0 [-] -> en-US
# ->   coding: identity 1 [absent], gzip 1 [absent] -> identity (tie, server order)
# ->   status 200
# -> == 5. Accept: image/png
# ->   406, 120 bytes
# ->   Content-Type: text/plain; charset=utf-8, Content-Language: -, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 0 [-], application/json 0 [-], text/plain 0 [-] -> none
# ->   lang: en-US 1 [en], vi 0 [-] -> en-US
# ->   coding: identity 1 [absent], gzip 1 [absent] -> identity (tie, server order)
# ->   status 406
# ->     | No acceptable representation of /status.
# ->     | Available: text/html, application/json, text/plain; en-US, vi; identity, gzip.
# -> == 6. Accept-Encoding: br;q=1, gzip;q=0.5
# ->   200, 205 bytes
# ->   Content-Type: text/html; charset=utf-8, Content-Language: en-US, Content-Encoding: gzip
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 1 [text/html], application/json 0.9 [application/json], text/plain 0 [-] -> text/html
# ->   lang: en-US 1 [en], vi 0 [-] -> en-US
# ->   coding: identity - [rule 2], gzip 0.5 [gzip] -> gzip
# ->   status 200
# ->   gunzip: 378 bytes, same bytes as case 1
# -> == 7. Accept-Encoding: *;q=0
# ->   406, 120 bytes
# ->   Content-Type: text/plain; charset=utf-8, Content-Language: -, Content-Encoding: -
# ->   Vary: Accept, Accept-Language, Accept-Encoding
# ->   type: text/html 1 [text/html], application/json 0.9 [application/json], text/plain 0 [-] -> text/html
# ->   lang: en-US 1 [en], vi 0 [-] -> en-US
# ->   coding: identity 0 [*], gzip 0 [*] -> none
# ->   status 406
# ->     | No acceptable representation of /status.
# ->     | Available: text/html, application/json, text/plain; en-US, vi; identity, gzip.
```

</details>

Bảng dưới đây tóm tắt Output.

<div align="center">

| Ca | Field đổi | Kết quả | Lý do |
|:---|:---|:---|:---|
| 1 | không đổi | 200, `text/html`, `en-US`, không nén, 378 byte | `en` là tiền tố của `en-US`; thiếu `Accept-Encoding` nên hai coding bằng nhau, và identity đứng trước |
| 2 | `Accept-Language: vi;q=0.9, en;q=0.8` | 200, `vi`, 422 byte | `vi` có 0.9, lớn hơn 0.8 mà `en-US` nhận từ `en` |
| 3 | `Accept-Language: en-GB` | 406 | `en-GB` không bằng `en-US` và không là tiền tố của nó |
| 4 | `Accept: text/*;q=0.5, text/html;q=0` | 200, `text/plain`, 209 byte | `text/html;q=0` cụ thể hơn `text/*`, nên `text/html` bị loại; JSON không khớp range nào |
| 5 | `Accept: image/png` | 406 | không media type nào khớp |
| 6 | `Accept-Encoding: br;q=1, gzip;q=0.5` | 200, gzip, 205 byte | server không có br; gzip 0.5 thắng identity, coding mà field không nhắc tới |
| 7 | `Accept-Encoding: *;q=0` | 406 | `*;q=0` loại gzip, và loại cả identity vì field không có mục riêng cho nó |

</div>

- **`Vary` có đủ ba tên ở mọi response.** Origin server đọc cả ba field ở mọi request, và việc một field vắng mặt cũng quyết định lựa chọn. Ví dụ của RFC 9110 mục 12.5.5 nói origin server có thể đã dùng hai field "(or lack thereof)". Vì vậy ca 1 tới 5 vẫn có `Accept-Encoding` trong `Vary`, dù request không có field đó.
- **Ca 3 là trường hợp RFC cảnh báo.** Không ngôn ngữ nào khớp `en-GB`, dù site có tiếng Anh. RFC 9110 mục 12.5.4 viết người dùng "might assume that on selecting "en-gb", they will be served any kind of English document if British English is not available". RFC khuyên user agent gợi ý thêm `en` vào danh sách.
- **Ca 6 và 7 đi theo quy tắc 2.** Ở ca 6, field không nhắc tới identity nên identity vẫn chấp nhận được, nhưng RFC không cho nó trọng số nào. Origin server xếp nó dưới mọi coding có tên với q lớn hơn 0, nên gzip 0.5 thắng. 205 byte là bản gzip của 378 byte ở ca 1. Dòng `gunzip` giải nén nó và nhận lại đúng các byte của ca 1, theo thứ tự lớp `Content-Encoding( Content-Type( data ) )` ở mục 6.1. Ở ca 7, `*;q=0` loại cả gzip lẫn identity.
- **Content của 406 không được thương lượng.** 120 byte là hai dòng liệt kê các đặc điểm có sẵn, như [RFC 9110 mục 15.5.7](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.7) khuyên (SHOULD). Content này luôn là `text/plain` không nén, dù `Accept` của cả ba ca 406 không chấp nhận `text/plain`, và ca 7 còn loại cả identity. RFC 9110 mục 12.1 viết các ý muốn trong những field này "apply to any content in the response", kể cả content báo lỗi. Không theo chúng ở đây cũng là lựa chọn của origin server.

### 6.3. Quyết định nén của nginx

Lab dưới đây cho nginx phục vụ trang trạng thái dịch vụ của Example Net. Chương trình Python thứ nhất tạo site với byte cố định. Site gồm trang `index.html` 44143 byte, một file CSS, một file JavaScript, hai câu trả lời JSON, một logo SVG, một file license không có đuôi và một trang ghi chú trong `raw/`. Mọi file mang cùng thời điểm sửa, nên ETag giống nhau ở mọi lần chạy.

Script thứ hai chạy nginx với `gzip on`, thêm CSS, JavaScript và JSON vào `gzip_types`, bật `gzip_vary` và đặt `charset utf-8`. Các directive gzip khác giữ mặc định: mức nén 1 ([ngx_http_gzip_filter_module.c dòng 1109](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L1109)), độ dài tối thiểu 20 byte ([dòng 1113](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L1113)) và phiên bản HTTP tối thiểu 1.1 ([ngx_http_core_module.c dòng 3996-3997](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3996-L3997)). `text/html` luôn nằm trong `gzip_types` ([ngx_http.c dòng 2049-2066](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http.c#L2049-L2066), [dòng 80-83](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http.c#L80-L83)). Port 81 là cùng server đó với `gzip_http_version 1.0`.

Request gốc là `GET /index.html HTTP/1.1` kèm `Accept-Encoding: gzip`, và mỗi hàng của Output chỉ đổi một đầu vào. Phần 1 đổi giá trị `Accept-Encoding`, phần 2 đổi file, phần 3 đổi phương thức, phần 4 đổi phiên bản HTTP. Phần 5 so ETag và phần 7 so `Content-Type`. Phần 6 là capture ở mục 6.4.

curl trên laptop gửi request mà không có `--compressed`, nên nó không giải nén gì. Mỗi hàng in status, `Content-Encoding`, cách báo độ dài (`CL` là `Content-Length`, `TE` là `Transfer-Encoding`), `Vary` và số byte content mà curl nhận. Cột `filter` cho biết quyết định bên trong nginx. Nó là `yes` khi log debug có dòng `http gzip filter`, tức body filter gzip đã chạy cho request đó. Phần 4 gửi request HTTP/1.0 bằng chương trình gửi byte của mục 2.5. Phần 7 còn cho Chrome trên laptop mở cùng một trang HTML hai lần, không kèm `Content-Type` và kèm `text/plain`. Như ở mục 4.3, Chrome mở trang bằng địa chỉ IP.

<details>
<summary>Code (content_page.py)</summary>

```python
#!/usr/bin/env python3
# Write the web site of the content labs into a directory: the service
# status page of Example Net (index.html, about 43 KiB, the same bytes on
# every run), its style sheet, script and logo, two JSON answers, a license
# file without an extension, and a notes page in raw/ that nginx serves
# without a Content-Type. Every file gets the same modification time, so
# the ETag nginx derives from it is the same on every run.
#   python3 content_page.py /run/www
import os
import sys

root = sys.argv[1]
offices = ['Head office', 'Warehouse', 'Branch North', 'Branch South', 'Clinic', 'Law office', 'Print shop']
services = ['Internet link', 'Wi-Fi', 'Firewall', 'VPN', 'Mail relay', 'DNS resolver', 'Backup']
events = [
    ('Planned maintenance', 'Firmware update of the router, done in the maintenance window.'),
    ('Degraded', 'Packet loss on the link to the ISP, traffic moved to the backup line.'),
    ('Outage', 'The access switch lost power; the UPS battery was replaced.'),
    ('Resolved', 'Certificate of the VPN gateway renewed before it expired.'),
    ('Degraded', 'Slow name resolution after a change at the upstream resolver.'),
    ('Planned maintenance', 'New access points installed on the second floor.'),
]

rows = []
for i in range(240):
    day = 1 + (i * 7) % 28
    month = 1 + (i * 5) % 12
    office = offices[(i * 3) % len(offices)]
    service = services[(i * 5 + 1) % len(services)]
    state, text = events[(i * 11) % len(events)]
    minutes = 5 + (i * 37) % 180
    rows.append('<tr><td>2026-%02d-%02d</td><td>%s</td><td>%s</td><td class="s%d">%s</td>'
                '<td>%d min</td><td>%s</td></tr>' % (month, day, office, service, (i * 11) % len(events),
                                                     state, minutes, text))

page = '''<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Service status - Example Net</title>
<link rel="stylesheet" href="/css/site.css">
<script src="/js/app.js" defer></script>
</head>
<body>
<header>
<h1>Example Net</h1>
<nav><a href="/">Home</a> <a href="/services/">Services</a> <a href="/support/">Support</a> <a href="/contact/">Contact</a></nav>
</header>
<main>
<h2>Service status</h2>
<p>Every event on the networks we run in 2026: planned work, outages and
their cause. The table is updated by the support desk; times are local.</p>
<table id="events">
<thead><tr><th>Date</th><th>Office</th><th>Service</th><th>State</th><th>Duration</th><th>Note</th></tr></thead>
<tbody>
%s
</tbody>
</table>
</main>
<footer>
<p>Example Net Ltd. 100 Example Street, Example City.</p>
</footer>
</body>
</html>
''' % '\n'.join(rows)

css = '''body { margin: 0; font-family: system-ui, sans-serif; color: #1d2330; background: #ffffff; }
header { padding: 16px 32px; background: #12355b; color: #ffffff; }
header h1 { margin: 0 0 8px 0; font-size: 24px; }
nav a { margin-right: 16px; color: #d8e6f5; text-decoration: none; }
nav a:hover { text-decoration: underline; }
main { max-width: 1100px; margin: 0 auto; padding: 24px 32px; }
table { width: 100%; border-collapse: collapse; font-size: 14px; }
th { text-align: left; border-bottom: 2px solid #12355b; padding: 6px 8px; }
td { border-bottom: 1px solid #d5dbe5; padding: 6px 8px; vertical-align: top; }
td.s0, td.s5 { color: #2f6db5; }
td.s1, td.s4 { color: #a26a00; }
td.s2 { color: #b3261e; font-weight: 600; }
td.s3 { color: #2e7d32; }
footer { padding: 16px 32px; color: #5b6475; font-size: 13px; border-top: 1px solid #d5dbe5; }
'''

js = '''// Filter the event table by the text typed in the search box.
document.addEventListener('DOMContentLoaded', function () {
  var table = document.getElementById('events');
  var box = document.createElement('input');
  box.placeholder = 'Filter events';
  table.parentNode.insertBefore(box, table);
  box.addEventListener('input', function () {
    var word = box.value.toLowerCase();
    var rows = table.tBodies[0].rows;
    for (var i = 0; i < rows.length; i++) {
      rows[i].hidden = rows[i].textContent.toLowerCase().indexOf(word) < 0;
    }
  });
});
'''

status = '{"updated":"2026-12-01T08:00:00Z","services":[%s]}\n' % ','.join(
    '{"name":"%s","state":"operational","uptime_30d":%d.%02d}' % (s, 99, 90 + k) for k, s in enumerate(services))

svg = '''<svg xmlns="http://www.w3.org/2000/svg" width="120" height="32" viewBox="0 0 120 32">
<rect width="120" height="32" rx="4" fill="#12355b"/>
<text x="60" y="21" font-family="sans-serif" font-size="14" fill="#ffffff" text-anchor="middle">Example Net</text>
</svg>
'''

license_text = '''Example Net site content license

The text and images of this site may be copied for internal use by our
customers. Any other use needs the written permission of Example Net Ltd.
'''

notes = '''<!DOCTYPE html>
<html lang="en">
<head><title>Release notes</title></head>
<body><h1>Release notes</h1><p>Router firmware 2.4.1: fixes the DHCP lease renewal.</p></body>
</html>
'''

files = {
    'index.html': page,
    'css/site.css': css,
    'js/app.js': js,
    'api/status.json': status,
    'api/ping.json': '{"ok":true}\n',
    'img/logo.svg': svg,
    'LICENSE': license_text,
    'raw/notes': notes,
}
stamp = 1796112000                            # 2026-12-01 08:00:00 UTC
for name in sorted(files):
    path = os.path.join(root, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='ascii') as f:
        f.write(files[name])
    os.utime(path, (stamp, stamp))
    print('%-16s %6d bytes' % (name, os.path.getsize(path)))
```

</details>

<details>
<summary>Code (content.sh)</summary>

```bash
#!/bin/bash
# Content negotiation of nginx's gzip filter, one request field changed per
# row. The web server serves the site of content_page.py with gzip on for
# text/html (always), text/css, application/javascript and application/json,
# Vary on, and charset utf-8; port 81 is the same server with
# gzip_http_version 1.0. curl on the laptop sends each request without
# decoding the body. Each row shows the status, Content-Encoding, how the
# body length is given (CL = Content-Length, TE = Transfer-Encoding), Vary,
# the body bytes curl received, and whether nginx ran its gzip body filter
# for that request (the debug line "http gzip filter"). The last part shows
# the Content-Type of each file, and how Chrome on the laptop handles the
# same HTML bytes sent without a Content-Type (/raw/) and as text/plain
# (/plain/). Needs no root:
#   unshare --user --map-root-user --net --mount bash content.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
python3 content_page.py /run/www
WEB_LOG=debug web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    charset utf-8;
    gzip on;
    gzip_types text/css application/javascript application/json;
    gzip_vary on;
    location /raw/ { default_type ""; }
    location /plain/ { alias /run/www/raw/; default_type text/plain; }
}
server {
    listen 81;
    server_name www.example.net;
    root /run/www;
    charset utf-8;
    gzip on;
    gzip_types text/css application/javascript application/json;
    gzip_vary on;
    gzip_http_version 1.0;
}
EOF

field() {                                     # field NAME: value of a response field in /run/head, or -
    local v
    v=$(grep -i "^$1:" /run/head | head -1 | cut -d' ' -f2- | tr -d '\r')
    echo "${v:--}"
}
row() {                                       # row LABEL CURL_ARGS...: one request, one table row
    local label=$1 code size length filter
    shift
    : > /run/nginx/error.log
    read -r code size < <(ip netns exec laptop curl -s -o /dev/null -D /run/head -w '%{http_code} %{size_download}\n' "$@")
    length=-
    if grep -qi '^Content-Length:' /run/head; then
        length="CL $(field Content-Length)"
    fi
    if grep -qi '^Transfer-Encoding:' /run/head; then
        length="TE $(field Transfer-Encoding)"
    fi
    filter=no
    if grep -q 'http gzip filter' /run/nginx/error.log; then
        filter=yes
    fi
    echo "$label|$code|$(field Content-Encoding)|$length|$(field Vary)|$size|$filter"
}
page=http://www.example.net/index.html

echo '== 1. Accept-Encoding on index.html (GET, HTTP/1.1)'
{
    echo 'accept-encoding|status|content-encoding|length|vary|body|filter'
    row '(absent)' $page
    for ae in 'gzip' 'gzip;q=0' 'gzip;q=0.001' 'GZIP' 'x-gzip' 'deflate' 'br' 'br, gzip;q=0.5' '*' \
        'identity;q=0' 'identity;q=0, *;q=0'; do
        row "[$ae]" -H "Accept-Encoding: $ae" $page
    done
    row '[] (empty)' -H 'Accept-Encoding;' $page
} | column -t -s '|'

echo '== 2. Vary by file, Accept-Encoding: gzip'
{
    echo 'file|status|content-encoding|length|vary|body|filter'
    for f in index.html css/site.css js/app.js api/status.json api/ping.json img/logo.svg LICENSE; do
        row "$f" -H 'Accept-Encoding: gzip' http://www.example.net/$f
    done
} | column -t -s '|'

echo '== 3. HEAD and GET of index.html'
{
    echo 'request|status|content-encoding|length|vary|body|filter'
    row 'GET, gzip' -H 'Accept-Encoding: gzip' $page
    row 'HEAD, gzip' -I -H 'Accept-Encoding: gzip' $page
    row 'HEAD, no AE' -I $page
    row 'GET, no AE' $page
} | column -t -s '|'

echo '== 4. HTTP/1.0 request, Accept-Encoding: gzip'
for port in 80 81; do
    echo "-- port $port"
    printf 'GET /index.html HTTP/1.0\r\nHost: www.example.net\r\nAccept-Encoding: gzip\r\n\r\n' |
        ip netns exec laptop python3 raw.py www.example.net $port --body 0 |
        grep -E '^(HTTP/|Content-Encoding|Content-Length|Transfer-Encoding|Vary|Connection|body|--)' |
        sed 's/: \.\.\.$//'
done

echo '== 5. ETag of index.html'
for ae in identity gzip; do
    ip netns exec laptop curl -s -o /dev/null -D /run/head -H "Accept-Encoding: $ae" $page
    echo "Accept-Encoding: $ae -> ETag: $(field ETag)"
done
printf 'recomputed from stat: "%x-%x"\n' $(stat -c '%Y %s' /run/www/index.html)

echo '== 7. Content-Type by file'
for f in index.html css/site.css js/app.js api/status.json img/logo.svg LICENSE raw/notes; do
    ip netns exec laptop curl -s -o /dev/null -D /run/head http://www.example.net/$f
    echo "$f|$(field Content-Type)"
done | column -t -s '|'
for f in raw/notes plain/notes; do                # same bytes; Chrome is refused www.example.net, so the address
    ip netns exec laptop google-chrome --headless=new --no-sandbox --user-data-dir=/run/chrome-${f%/*} \
        --virtual-time-budget=2000 --dump-dom http://198.51.100.10/$f > /run/dom.html 2> /run/chrome.err
    echo "Chrome, $f: $(grep -o -E '<h1>[^<]*</h1>|<pre[^>]*>&lt;!DOCTYPE html&gt;' /run/dom.html)"
done
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash content.sh
# -> LICENSE             179 bytes
# -> api/ping.json        12 bytes
# -> api/status.json     476 bytes
# -> css/site.css        843 bytes
# -> img/logo.svg        262 bytes
# -> index.html        44143 bytes
# -> js/app.js           559 bytes
# -> raw/notes           178 bytes
# -> == 1. Accept-Encoding on index.html (GET, HTTP/1.1)
# -> accept-encoding        status  content-encoding  length      vary             body   filter
# -> (absent)               200     -                 CL 44143    Accept-Encoding  44143  no
# -> [gzip]                 200     gzip              TE chunked  Accept-Encoding  3825   yes
# -> [gzip;q=0]             200     -                 CL 44143    Accept-Encoding  44143  no
# -> [gzip;q=0.001]         200     gzip              TE chunked  Accept-Encoding  3825   yes
# -> [GZIP]                 200     gzip              TE chunked  Accept-Encoding  3825   yes
# -> [x-gzip]               200     -                 CL 44143    Accept-Encoding  44143  no
# -> [deflate]              200     -                 CL 44143    Accept-Encoding  44143  no
# -> [br]                   200     -                 CL 44143    Accept-Encoding  44143  no
# -> [br, gzip;q=0.5]       200     gzip              TE chunked  Accept-Encoding  3825   yes
# -> [*]                    200     -                 CL 44143    Accept-Encoding  44143  no
# -> [identity;q=0]         200     -                 CL 44143    Accept-Encoding  44143  no
# -> [identity;q=0, *;q=0]  200     -                 CL 44143    Accept-Encoding  44143  no
# -> [] (empty)             200     -                 CL 44143    Accept-Encoding  44143  no
# -> == 2. Vary by file, Accept-Encoding: gzip
# -> file             status  content-encoding  length      vary             body  filter
# -> index.html       200     gzip              TE chunked  Accept-Encoding  3825  yes
# -> css/site.css     200     gzip              TE chunked  Accept-Encoding  418   yes
# -> js/app.js        200     gzip              TE chunked  Accept-Encoding  331   yes
# -> api/status.json  200     gzip              TE chunked  Accept-Encoding  195   yes
# -> api/ping.json    200     -                 CL 12       -                12    no
# -> img/logo.svg     200     -                 CL 262      -                262   no
# -> LICENSE          200     -                 CL 179      -                179   no
# -> == 3. HEAD and GET of index.html
# -> request      status  content-encoding  length      vary             body   filter
# -> GET, gzip    200     gzip              TE chunked  Accept-Encoding  3825   yes
# -> HEAD, gzip   200     gzip              -           Accept-Encoding  0      no
# -> HEAD, no AE  200     -                 CL 44143    Accept-Encoding  0      no
# -> GET, no AE   200     -                 CL 44143    Accept-Encoding  44143  no
# -> == 4. HTTP/1.0 request, Accept-Encoding: gzip
# -> -- port 80
# -> HTTP/1.1 200 OK\r\n
# -> Content-Length: 44143\r\n
# -> Connection: close\r\n
# -> Vary: Accept-Encoding\r\n
# -> body: 44143 bytes, Content-Length 44143
# -> -- server closed the connection
# -> -- port 81
# -> HTTP/1.1 200 OK\r\n
# -> Connection: close\r\n
# -> Vary: Accept-Encoding\r\n
# -> Content-Encoding: gzip\r\n
# -> body: 3825 bytes, until the connection ended
# -> -- server closed the connection
# -> == 5. ETag of index.html
# -> Accept-Encoding: identity -> ETag: "6b0e7e80-ac6f"
# -> Accept-Encoding: gzip -> ETag: W/"6b0e7e80-ac6f"
# -> recomputed from stat: "6b0e7e80-ac6f"
# -> == 7. Content-Type by file
# -> index.html       text/html; charset=utf-8
# -> css/site.css     text/css
# -> js/app.js        application/javascript; charset=utf-8
# -> api/status.json  application/json
# -> img/logo.svg     image/svg+xml
# -> LICENSE          application/octet-stream
# -> raw/notes        -
# -> Chrome, raw/notes: <h1>Release notes</h1>
# -> Chrome, plain/notes: <pre style="word-wrap: break-word; white-space: pre-wrap;">&lt;!DOCTYPE html&gt;
```

</details>

**Phần 1, giá trị `Accept-Encoding`.** Bảng dưới đây đặt kết quả của nginx cạnh điều RFC 9110 mục 12.5.3 cho phép. Hai cột giữa áp ba quy tắc ở mục 6.2 cho từng giá trị.

<div align="center">

| `Accept-Encoding` | gzip chấp nhận được | identity chấp nhận được | nginx gửi | Nhận xét |
|:---|:---:|:---:|:---:|:---|
| không có | có | có | identity | Quy tắc 1, server tự chọn |
| `gzip` | có | có | gzip | Khớp |
| `gzip;q=0` | không | có | identity | Khớp quy tắc 3 |
| `gzip;q=0.001` | có | có | gzip | Khớp: 0.001 vẫn khác 0 |
| `GZIP` | có | có | gzip | Khớp: tên coding không phân biệt hoa thường |
| `x-gzip` | có | có | identity | Được phép, nhưng bỏ qua SHOULD của RFC 9110 mục 8.4.1.3 |
| `deflate` | không | có | identity | Khớp: nginx chỉ tạo được gzip |
| `br` | không | có | identity | Khớp: bản nginx này không có br |
| `br, gzip;q=0.5` | có | có | gzip | Khớp: gzip là coding tốt nhất mà server có |
| `*` | có | có | identity | Được phép, nhưng bỏ lỡ việc nén |
| `identity;q=0` | không | không | identity, 200 | Bỏ qua field thay vì trả 406, được phép theo RFC 9110 mục 12.4.1 |
| `identity;q=0, *;q=0` | không | không | identity, 200 | Như hàng trên |
| rỗng | không | có | identity | Khớp: client không muốn coding nào |

</div>

Quyết định nằm ở hàm `ngx_http_gzip_ok` ([ngx_http_core_module.c dòng 2082-2238](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2082-L2238)). Header filter gzip gọi hàm này khi bản thân response đủ điều kiện nén ([ngx_http_gzip_filter_module.c dòng 257-264](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L257-L264)). Hàm đi qua các bước sau:

1. Field vắng mặt, hoặc giá trị ngắn hơn 4 byte, thì trả `NGX_DECLINED`, tức không nén ([dòng 2095-2102](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2095-L2102)). `br`, `*` và giá trị rỗng dừng ở đây.
2. Giá trị bắt đầu bằng `gzip,` đi đường tắt. Giá trị khác qua hàm `ngx_http_gzip_accept_encoding` ([dòng 2113-2117](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2113-L2117)). Hàm này tìm chuỗi `gzip` không phân biệt hoa thường ([ngx_string.c dòng 753-776](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_string.c#L753-L776)). Nó chỉ nhận chỗ tìm thấy nằm ở đầu giá trị, hoặc ngay sau dấu phẩy hay dấu cách ([dòng 2256-2267](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2256-L2267)). Trong `x-gzip`, byte trước `gzip` là `-`, nên không có chỗ nào hợp lệ.
3. Sau `gzip`, dấu `;` dẫn tới phần `q=`. Hàm `ngx_http_gzip_quantity` ([dòng 2317-2367](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2317-L2367)) trả 0 cho `q=0`, cho hơn ba chữ số thập phân và cho mọi giá trị sai cú pháp. Trả 0 nghĩa là không nén.
4. Phiên bản HTTP của request phải từ `gzip_http_version` trở lên ([dòng 2125-2127](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2125-L2127)). Bước này chỉ có tác dụng ở phần 4.

nginx không xếp hạng coding theo `q`, nó chỉ hỏi `q` có bằng 0 không. Hàm đọc `q` cộng các chữ số thập phân lại thay vì nhân theo vị trí (`q += c - '0'`, [dòng 2353-2356](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L2353-L2356)). Vì vậy `0.5` thành 5 và `0.001` thành 1. Cách tính này vô hại chỉ vì không chỗ nào dùng giá trị đó ngoài phép so với 0.

Ba hàng đáng chú ý là các hàng mà nginx làm khác điều client mong, dù RFC cho phép. Với `x-gzip`, RFC muốn bên nhận coi tên này như `gzip`, còn nginx chỉ tìm đúng chữ `gzip` đứng riêng. Với `*`, gzip chấp nhận được nhưng nginx dừng ở kiểm tra độ dài, nên client nhận 44143 byte thay vì 3825 byte. Với `identity;q=0`, không representation nào chấp nhận được. nginx chọn bỏ qua field và trả 200, đúng một trong hai lựa chọn của RFC 9110 mục 12.4.1.

Cột `length` và `body` cho thấy cái giá của việc nén. Khi nén, filter gzip thêm `Content-Encoding: gzip`, xóa `Content-Length` và `Accept-Ranges`, rồi đổi ETag thành weak ([ngx_http_gzip_filter_module.c dòng 278-293](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L278-L293)). nginx không biết trước độ dài bản nén, nên với HTTP/1.1, chunked filter chuyển sang mã hóa chunked ([ngx_http_chunked_filter_module.c dòng 76-88](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_chunked_filter_module.c#L76-L88)). Cột `body` đếm content, không phải body trên dây: với response chunked, curl đếm dữ liệu sau khi gỡ khung chunk ([curl transfer.c dòng 740-749](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L740-L749), [dòng 804](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L804)). Ở hàng `[gzip]`, cột này là 3825 byte. Vì curl không giải nén, đó là kích thước content gzip, đúng bằng con số mà mục 6.4 đọc từ capture.

**Phần 2, `Vary` theo từng file.** Header filter gzip kiểm tra response trước khi nhìn tới request ([ngx_http_gzip_filter_module.c dòng 229-241](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L229-L241)). Response phải có status 200, 403 hoặc 404 và chưa có `Content-Encoding`. Độ dài phải chưa biết hoặc từ `gzip_min_length` trở lên, kiểu phải nằm trong `gzip_types`, và response không được chỉ có header. Qua được các điều kiện đó thì nginx bật cờ `gzip_vary` ([dòng 243](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L243)), trước khi đọc `Accept-Encoding` ở dòng 257-264. Header filter chính viết `Vary: Accept-Encoding` khi có cờ này và `gzip_vary on` ([ngx_http_header_filter_module.c dòng 408-416](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L408-L416), [dòng 580-585](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L580-L585)). Từ đó ra các hàng của phần 2:

- **CSS, JavaScript và JSON trạng thái được nén.** 843 byte thành 418, 559 thành 331, 476 thành 195. Kiểu của chúng nằm trong `gzip_types`, nên chúng mang cả `Content-Encoding: gzip` lẫn `Vary`.
- **JSON 12 byte không nén và không có `Vary`.** 12 nhỏ hơn 20, nên filter trả về trước dòng 243. Response giữ `Content-Length: 12`.
- **Logo SVG và file license không có `Vary`.** Kiểu `image/svg+xml` và `application/octet-stream` không nằm trong `gzip_types`.
- **Response không nén của `index.html` vẫn có `Vary`.** Mười ba hàng của phần 1 đều có nó, kể cả hàng không có `Accept-Encoding`. Response HTTP/1.0 ở phần 4 cũng vậy.

Quy tắc của nginx suy ra từ các dòng này: `Vary` đánh dấu đúng những response mà byte của nó phụ thuộc vào `Accept-Encoding`. Thiếu nó, một cache dùng chung lưu response 3825 byte của hàng `[gzip]` sẽ trả bản gzip đó cho client của hàng `[] (empty)`, client vốn nói không muốn coding nào. Ngược lại, nếu cache lưu bản identity, mọi client gzip sau đó nhận 44143 byte. RFC 9110 mục 8.8.3.3 cho đúng ví dụ này: hai response của cùng URI, một có gzip, một không, cả hai mang `Vary: Accept-Encoding`.

**Phần 3, HEAD.** Với HEAD, nginx bật cờ `header_only` trong header filter chính ([ngx_http_header_filter_module.c dòng 190-192](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L190-L192)). Theo thứ tự filter ở mục 2.3, bước 5, filter này chạy cuối chuỗi header filter, sau header filter gzip. Vì vậy filter gzip quyết định cho HEAD giống hệt GET:

- **`HEAD, gzip` có `Content-Encoding: gzip` nhưng không có độ dài.** `Content-Length` đã bị xóa như ở GET. Chunked filter bỏ qua HEAD ([ngx_http_chunked_filter_module.c dòng 65-74](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_chunked_filter_module.c#L65-L74)), nên `Transfer-Encoding` cũng không có. Cột `filter` là `no`. Static handler trả về ngay sau khi gửi header nếu `header_only` bật ([ngx_http_static_module.c dòng 257-259](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L257-L259)), nên body filter gzip không bao giờ chạy.
- **`HEAD, no AE` có `Content-Length: 44143`.** Giá trị này bằng đúng response GET không nén ở hàng cuối.

Cả hai hàng giữ quy tắc MUST của RFC 9110 mục 8.6. Response GET bản gzip không có `Content-Length`, nên HEAD tương ứng cũng không có. Theo RFC 9110 mục 8.2, field representation trong response cho HEAD mô tả dữ liệu mà GET sẽ gửi. Vì thế `Content-Encoding: gzip` ở HEAD là đúng. RFC 9110 mục 9.3.2 muốn HEAD có cùng các field như GET, và chỉ `Transfer-Encoding: chunked` bị thiếu. [RFC 9112 mục 6.1](https://www.rfc-editor.org/rfc/rfc9112#section-6.1) cho phép điều đó: "This indication is not required".

**Phần 4, request HTTP/1.0.** Trên port 80, `ngx_http_gzip_ok` dừng ở kiểm tra phiên bản, vì 1.0 nhỏ hơn mức tối thiểu 1.1. Response là bản identity có `Content-Length: 44143`. Nó vẫn mang `Vary`, vì cờ `gzip_vary` đã bật ở dòng 243. Request 1.0 không có `Connection: keep-alive` nên nginx không giữ kết nối ([ngx_http_core_module.c dòng 848-851](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L848-L851)) và gửi `Connection: close`. Dòng status vẫn ghi `HTTP/1.1` ([ngx_http_header_filter_module.c dòng 447-448](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L447-L448)); mục 9.1 giải thích vì sao.

Port 81 đặt `gzip_http_version 1.0`, nên kiểm tra phiên bản qua được và body được nén. Mã hóa chunked cần HTTP/1.1. Với request 1.0, chunked filter chỉ tắt việc giữ kết nối ([ngx_http_chunked_filter_module.c dòng 76-99](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_chunked_filter_module.c#L76-L99)). Response không có cả `Content-Length` lẫn `Transfer-Encoding`. Chương trình gửi byte đọc được 3825 byte cho tới khi server đóng kết nối, đúng quy tắc 8 của [RFC 9112 mục 6.3](https://www.rfc-editor.org/rfc/rfc9112#section-6.3). 3825 byte này bằng body chunked của HTTP/1.1, nên bản gzip không phụ thuộc vào framing. RFC 9112 mục 6.3 cũng cảnh báo rằng không có cách nào phân biệt response kết thúc bằng đóng kết nối với "a partially received message interrupted by network failure". Đó là lý do server "SHOULD generate encoding or length-delimited messages whenever possible".

**Phần 5, ETag.** ETag `"6b0e7e80-ac6f"` là mtime và độ dài file viết theo hệ 16 ([ngx_http_core_module.c dòng 1722-1725](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1722-L1725)). 0x6b0e7e80 là 1796112000, tức 2026-12-01 08:00:00 UTC mà chương trình tạo site đặt, còn 0xac6f là 44143. Dòng `recomputed from stat` tính lại giá trị này bằng `stat` và `printf`. Trên response gzip, filter gọi `ngx_http_weak_etag` ([ngx_http_gzip_filter_module.c dòng 293](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L293)). Hàm này thêm `W/` vào ETag mạnh và giữ nguyên ETag đã yếu ([dòng 1733-1772](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1733-L1772)). nginx làm vậy từ bản 1.7.3, năm 2014: "strong ones are changed to weak" ([CHANGES dòng 3069-3072](https://github.com/nginx/nginx/blob/release-1.30.9/CHANGES#L3069-L3072)).

RFC 9110 mục 8.8.3.3 nêu lý do. Content coding là thuộc tính của representation, nên ETag mạnh của bản nén "has to be distinct from the entity tag of an unencoded representation". Nếu không, cache và request theo khoảng có thể lẫn hai bản. nginx giữ nguyên chuỗi bên trong nhưng đổi sang ETag yếu. ETag yếu không còn hứa hai bản giống nhau từng byte ([RFC 9110 mục 8.8.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.1)). Mục 7 nói kỹ về ETag yếu và mạnh.

**Phần 7, `Content-Type`.** nginx lấy kiểu từ đuôi của URI, tra trong bảng `types` của file `mime.types`. Không có đuôi thì nó dùng `default_type` ([ngx_http_core_module.c dòng 1616-1668](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1616-L1668)). Filter charset chỉ thêm `charset=utf-8` khi kiểu nằm trong `charset_types` ([ngx_http_charset_filter_module.c dòng 358-362](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_charset_filter_module.c#L358-L362)). Danh sách mặc định có `text/html`, `text/plain` và `application/javascript`, nhưng không có `text/css` hay `application/json` ([dòng 126-134](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_charset_filter_module.c#L126-L134)). File license không có đuôi nên nhận `application/octet-stream`, giá trị `default_type` trong cấu hình chung ở mục 2.4. Ở `raw/`, `default_type ""` làm kiểu rỗng, và header filter chỉ viết `Content-Type` khi kiểu khác rỗng ([ngx_http_header_filter_module.c dòng 484-497](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L484-L497)).

Hai dòng cuối là Chrome 159 với cùng byte HTML. Trang không có `Content-Type` thành một DOM có `<h1>Release notes</h1>`, nghĩa là Chrome đã dùng MIME sniffing và phân tích nó như HTML. Cùng byte đó với `text/plain; charset=utf-8` thành một khối `<pre>` chứa mã HTML đã escape. Byte không đổi, chỉ `Content-Type` đổi, và cách xử lý đổi theo. Đó đúng là vai trò mà RFC 9110 mục 8.3 giao cho field này: nó quyết định "how that data is intended to be processed".

### 6.4. Giải nén lại response từ capture

Lab cuối của mục 6 kiểm tra rằng byte gzip trên dây giải ra đúng file trên server. Script thứ nhất cho curl tải `index.html` kèm `Accept-Encoding: gzip` một lần, trong khi chương trình capture của mục 2.4 ghi lại tại laptop. Nó in kích thước và SHA-256 của file trên web server để so sánh. Script đặt `gso_max_segs 1` trên card mạng của web server, để capture thấy từng segment như trên một đường truyền thật. Phần cuối mục này cho thấy capture khi thiếu dòng đó.

Chương trình Python thứ hai chỉ đọc file pcap, không tin curl hay nginx. Nó ráp lại luồng byte từ server theo số thứ tự TCP và tách phần đầu với body ở dòng trống đầu tiên. Sau đó nó gỡ khung chunk, kiểm 10 byte header gzip và giải nén luồng deflate bằng zlib. Cuối cùng nó so trailer 8 byte với CRC32 và độ dài mà nó tự tính.

<details>
<summary>Code (content_gzip.sh)</summary>

```bash
#!/bin/bash
# One gzip response on the wire: the laptop fetches index.html with
# Accept-Encoding: gzip from the gzip server of content.sh, and the
# capture program records the connection at the laptop into
# content_gzip.pcap. The script also prints the size and SHA-256 of the
# file on the web server, for content_gunzip.py to compare with. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash content_gzip.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
python3 content_page.py /run/www > /dev/null
web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    charset utf-8;
    gzip on;
    gzip_types text/css application/javascript application/json;
    gzip_vary on;
}
EOF
ip -n web link set dev eth0 gso_max_segs 1   # one frame per TCP segment, as on a real link
./capture laptop:eth0 1000 content_gzip.pcap & capture=$!
sleep 0.2
ip netns exec laptop curl -s -o /dev/null -H 'Accept-Encoding: gzip' -w 'curl: %{http_code}, %{size_download} body bytes\n' \
    http://www.example.net/index.html
wait $capture
echo "file on the server: $(wc -c < /run/www/index.html) bytes, sha256 $(sha256sum < /run/www/index.html | cut -d' ' -f1)"
web_stop
```

</details>

<details>
<summary>Code (content_gunzip.py)</summary>

```python
#!/usr/bin/env python3
# Recompute a gzip response from the capture, without trusting curl or
# nginx: read the pcap of content_gzip.sh, put the server's TCP payload back
# in sequence order, split the response head from the body, undo the
# chunked framing, check the gzip member header and trailer of RFC 1952
# against values computed here, and decompress the body with zlib.
#   python3 content_gunzip.py content_gzip.pcap
import hashlib
import struct
import sys
import zlib

data = open(sys.argv[1], 'rb').read()
segments = {}                                 # seq -> payload, server to laptop
isn = None
pos = 24                                      # pcap file header
while pos < len(data):
    _, _, incl, _ = struct.unpack('<IIII', data[pos:pos + 16])
    frame = data[pos + 16:pos + 16 + incl]
    pos += 16 + incl
    if frame[12:14] != b'\x08\x00' or frame[23] != 6:
        continue                              # IPv4 TCP only
    ihl = (frame[14] & 0x0f) * 4
    total = struct.unpack('>H', frame[16:18])[0]
    tcp = frame[14 + ihl:14 + total]
    sport, dport, seq = struct.unpack('>HHI', tcp[:8])
    flags = tcp[13]
    if sport != 80:
        continue
    if flags & 0x02:                          # SYN-ACK: initial sequence number
        isn = seq
        continue
    payload = tcp[(tcp[12] >> 4) * 4:]
    if payload:
        segments[seq] = payload

stream = bytearray()
for seq in sorted(segments, key=lambda s: (s - isn - 1) & 0xffffffff):
    rel = (seq - isn - 1) & 0xffffffff        # offset in the byte stream
    if rel > len(stream):
        sys.exit('gap in the server stream')
    stream[rel:rel + len(segments[seq])] = segments[seq]   # a retransmission rewrites the same bytes
stream = bytes(stream)
print('server to laptop: %d TCP segments with data, %d bytes' % (len(segments), len(stream)))

head, _, rest = stream.partition(b'\r\n\r\n')
lines = head.split(b'\r\n')
print('head: %d bytes, %s' % (len(head) + 4, lines[0].decode()))
for line in lines[1:]:
    if line.split(b':')[0].lower() in (b'content-type', b'content-encoding', b'transfer-encoding', b'vary', b'etag'):
        print('  ' + line.decode())

body = b''
sizes = []
while True:                                   # chunk-size CRLF chunk-data CRLF ... 0 CRLF CRLF
    size_line, _, rest = rest.partition(b'\r\n')
    size = int(size_line, 16)
    sizes.append(size)
    if size == 0:
        break
    body += rest[:size]
    rest = rest[size + 2:]
print('chunks: %d, sizes %s' % (len(sizes), ' '.join(str(n) for n in sizes)))
print('gzip body: %d bytes' % len(body))

id1, id2, cm, flg, mtime, xfl, os_code = struct.unpack('<BBBBIBB', body[:10])
print('header bytes: %s' % body[:10].hex(' '))
print('header: ID1 0x%02x ID2 0x%02x CM %d FLG 0x%02x MTIME %d XFL %d OS %d'
      % (id1, id2, cm, flg, mtime, xfl, os_code))
if (id1, id2, cm) != (0x1f, 0x8b, 8) or flg != 0:
    sys.exit('not a plain gzip member')
inflate = zlib.decompressobj(-15)             # raw deflate: header and trailer are checked here
plain = inflate.decompress(body[10:]) + inflate.flush()
trailer = inflate.unused_data
crc, isize = struct.unpack('<II', trailer[:8])
print('deflate data: %d bytes, then %d trailer bytes' % (len(body) - 10 - len(trailer), len(trailer)))
print('trailer bytes: %s' % trailer.hex(' '))
print('trailer: CRC32 0x%08x, computed 0x%08x' % (crc, zlib.crc32(plain)))
print('trailer: ISIZE %d, computed %d' % (isize, len(plain) % 2**32))
print('decompressed: %d bytes, sha256 %s' % (len(plain), hashlib.sha256(plain).hexdigest()))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash content_gzip.sh
# -> curl: 200, 3825 body bytes
# -> file on the server: 44143 bytes, sha256 1cddf02f0c5527db56aba25f0aebcd182ffbfc54810245c18daab9d442974c75
python3 content_gunzip.py content_gzip.pcap
# -> server to laptop: 3 TCP segments with data, 4125 bytes
# -> head: 288 bytes, HTTP/1.1 200 OK
# ->   Content-Type: text/html; charset=utf-8
# ->   Transfer-Encoding: chunked
# ->   Vary: Accept-Encoding
# ->   ETag: W/"6b0e7e80-ac6f"
# ->   Content-Encoding: gzip
# -> chunks: 2, sizes 3825 0
# -> gzip body: 3825 bytes
# -> header bytes: 1f 8b 08 00 00 00 00 00 04 03
# -> header: ID1 0x1f ID2 0x8b CM 8 FLG 0x00 MTIME 0 XFL 4 OS 3
# -> deflate data: 3807 bytes, then 8 trailer bytes
# -> trailer bytes: bf 60 62 75 6f ac 00 00
# -> trailer: CRC32 0x756260bf, computed 0x756260bf
# -> trailer: ISIZE 44143, computed 44143
# -> decompressed: 44143 bytes, sha256 1cddf02f0c5527db56aba25f0aebcd182ffbfc54810245c18daab9d442974c75
```

</details>

Hình dưới đây là cùng capture đó trong Wireshark: danh sách frame, cây giải mã của frame 10, và byte đầu, byte cuối của content gzip.

<p align="center">
  <img src="images/http_gzip.svg" alt="Wireshark mở content_gzip.pcap: frame 10 ráp ba segment thành response 4125 byte, gỡ chunked và gzip; header và trailer gzip được tô">
</p>

Các con số của Output khớp với hình:

- **3 segment, 4125 byte.** 1448 + 1448 + 1229 = 4125. SYN báo MSS 1460, tức MTU 1500 trừ 20 byte header IPv4 và 20 byte header TCP. Mỗi segment đầy còn trừ 12 byte option timestamp, nên mang 1448 byte.
- **Phần đầu 288 byte.** Dòng `head` của Output đếm phần đầu, gồm dòng status, 9 dòng field và dòng trống. Phần còn lại là 4125 = 288 + 5 + 3825 + 2 + 5. Năm byte đầu là dòng kích thước `ef1\r\n`, với 0xef1 = 3825. Hai byte sau dữ liệu là CRLF kết thúc chunk, và năm byte cuối là chunk cuối `0\r\n\r\n`.
- **Một chunk dữ liệu.** Cả 3825 byte content gzip đi trong một chunk. Lý do không phải là 3825 nhỏ hơn một buffer 4096 byte của filter gzip. Lab ở cuối mục này cho thấy một trang nén thành 15055 byte vẫn đi trong một chunk.
- **Content gzip 3825 byte.** Dòng `gzip body` của Output đếm content sau khi gỡ khung chunk, gồm 10 byte header gzip, 3807 byte dữ liệu deflate và 8 byte trailer.

Lệnh dưới đây tính lại các phép trừ và phép cộng ở các gạch đầu dòng trên, và đổi `ef1` sang hệ 10.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(1500 - 20 - 20, 1460 - 12, 1448 + 1448 + 1229, 288 + 5 + 3825 + 2 + 5, 0xef1, 10 + 3807 + 8)'
# -> 1460 1448 4125 4125 3825 3825
```

</details>

Bảng dưới đây giải mã 10 byte header theo [RFC 1952 mục 2.3.1](https://www.rfc-editor.org/rfc/rfc1952#section-2.3.1).

<div align="center">

| Byte | Field | Giá trị | Nghĩa |
|:---:|:---|:---:|:---|
| 0 | ID1 | `1f` | Hằng số nhận dạng gzip, 31 |
| 1 | ID2 | `8b` | Hằng số nhận dạng gzip, 139 |
| 2 | CM | `08` | 8 là deflate; 0 tới 7 được dành riêng |
| 3 | FLG | `00` | Không có tên file, chú thích, field phụ hay CRC của header, nên header dài đúng 10 byte |
| 4-7 | MTIME | `00 00 00 00` | 0 nghĩa là "no time stamp is available" |
| 8 | XFL | `04` | "compressor used fastest algorithm" |
| 9 | OS | `03` | Unix |

</div>

nginx không tự viết các byte này. Nó gọi `deflateInit2` với `windowBits + 16` ([ngx_http_gzip_filter_module.c dòng 626-627](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L626-L627)), cách mà tài liệu của zlib dành cho việc bọc gzip quanh dữ liệu nén ([zlib.h dòng 570-576](https://github.com/madler/zlib/blob/v1.2.11/zlib.h#L570-L576)). Tài liệu đó hứa header "no file name, no extra data, no comment, no modification time (set to zero)". zlib 1.2.11 viết 31, 139, 8, rồi cờ 0 và bốn byte MTIME 0 ([deflate.c dòng 849-864](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L849-L864)). XFL là 4 khi mức nén nhỏ hơn 2, và nginx dùng mức 1. OS lấy `OS_CODE`, mặc định là 3 với chú thích "assume Unix" ([zutil.h dòng 197-199](https://github.com/madler/zlib/blob/v1.2.11/zutil.h#L197-L199)).

Trailer `bf 60 62 75 6f ac 00 00` gồm hai số 4 byte. Theo [RFC 1952 mục 2.1](https://www.rfc-editor.org/rfc/rfc1952#section-2.1), số nhiều byte được lưu "with the least-significant byte first".

<div align="center">

| Byte | Field | Trên dây | Giá trị | Chương trình tự tính |
|:---:|:---|:---:|:---:|:---:|
| 0-3 | CRC32 | `bf 60 62 75` | 0x756260bf | 0x756260bf |
| 4-7 | ISIZE | `6f ac 00 00` | 44143 | 44143 |

</div>

CRC32 tính trên dữ liệu chưa nén, còn ISIZE là độ dài dữ liệu chưa nén modulo 2^32 (RFC 1952 mục 2.3.1). Chương trình tính cả hai từ kết quả giải nén, và cả hai khớp với trailer. Dòng cuối của Output cho SHA-256 của 44143 byte đã giải nén, bằng đúng dòng `sha256sum` của file trên server. Vậy dữ liệu sau khi gỡ coding gzip chính là file. Khung chunk đã được gỡ trước đó và không thuộc representation, đúng như RFC 9110 mục 8.4 tách content coding khỏi transfer coding.

**Capture khi thiếu `gso_max_segs 1`.** Script dưới đây chạy lại đúng server, trang và lần tải ở trên, theo ba chế độ. Mỗi chế độ đổi một thiết lập của web server. Chế độ `default` giữ thiết lập của mạng lab, chế độ `min3` đặt `net.ipv4.tcp_min_tso_segs` thành 3, còn chế độ `one` đặt `gso_max_segs 1` như script ở trên. Mỗi chế độ tải 10 lần. Trước đó, script đọc trạng thái socket của web server ngay sau bắt tay bằng `ss`. Chương trình Python tách độ dài mỗi frame từ web server thành header Ethernet, header IPv4, header TCP và payload.

<details>
<summary>Code (content_gso.sh)</summary>

```bash
#!/bin/bash
# The gzip response of content_gzip.sh, captured at the laptop in three
# modes, one setting of the web server changed in each: as the lab network
# creates it (default), with net.ipv4.tcp_min_tso_segs 3 (min3), and with
# gso_max_segs 1 on its eth0, as content_gzip.sh sets it (one). Ten
# downloads per mode show whether the frames are the same every time; the
# first capture of each mode is kept as gso_<mode>.pcap for
# content_frames.py. Needs no root:
#   unshare --user --map-root-user --net --mount bash content_gso.sh
# Before the downloads, the laptop opens one idle connection, and ss on the
# web server prints the state TCP sizes its first packets from: smoothed
# RTT, MSS, cwnd and pacing rate. The script turns the pacing rate into the
# segments per packet of tcp_tso_autosize (pacing rate in bytes >> 10,
# divided by the MSS, at least tcp_min_tso_segs).
# Output: that state line and the computed segments, then per mode the two
# settings and the lengths of the frames from the web server that carry
# payload, after the number of downloads that gave them.
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
python3 content_page.py /run/www > /dev/null
web_start <<'X'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    charset utf-8;
    gzip on;
    gzip_types text/css application/javascript application/json;
    gzip_vary on;
}
X
ip netns exec laptop python3 -c 'import socket, time; s = socket.create_connection(("www.example.net", 80)); time.sleep(1)' &
idle=$!
sleep 0.5
ip netns exec web ss -tin state established > /run/ss.txt
wait $idle
awk '/pacing_rate/ {
    for (i = 1; i <= NF; i++) {
        if ($i ~ /^(rtt|mss|cwnd):/) { state = state " " $i }
        if ($i ~ /^mss:/) { mss = substr($i, 5) }
        if ($i == "pacing_rate") { rate = $(i + 1) / 8; state = state " pacing_rate " $(i + 1) }
    }
    bytes = int(rate / 1024)
    segs = int(bytes / mss)
    if (segs < 2) { segs = 2 }
    print "server socket after the handshake:" state
    printf "pacing %d B/s, >> 10 = %d bytes = %d MSS, segments per packet %d\n", rate, bytes, int(bytes / mss), segs
}' /run/ss.txt
for mode in default min3 one; do
    if [ $mode = min3 ]; then
        ip netns exec web sysctl -qw net.ipv4.tcp_min_tso_segs=3
    fi
    if [ $mode = one ]; then
        ip netns exec web sysctl -qw net.ipv4.tcp_min_tso_segs=2
        ip -n web link set dev eth0 gso_max_segs 1
    fi
    segs=$(ip -n web -d link show dev eth0 | grep -o 'gso_max_segs [0-9]*')
    echo "== $mode: eth0 $segs, tcp_min_tso_segs $(ip netns exec web sysctl -n net.ipv4.tcp_min_tso_segs)"
    for run in 1 2 3 4 5 6 7 8 9 10; do
        ./capture laptop:eth0 1000 /run/gso.pcap & capture=$!
        sleep 0.2
        ip netns exec laptop curl -s -o /dev/null -H 'Accept-Encoding: gzip' http://www.example.net/index.html
        wait $capture
        if [ $run = 1 ]; then
            cp /run/gso.pcap gso_$mode.pcap
        fi
        python3 content_frames.py --data /run/gso.pcap
    done | sort | uniq -c | sed -E 's/^ *([0-9]+) /\1 runs: /'
done
web_stop
```

</details>

<details>
<summary>Code (content_frames.py)</summary>

```python
#!/usr/bin/env python3
# Print the frames the web server sent in a capture of content_gso.sh, with
# each frame length split into its parts: Ethernet header, IPv4 header
# (IHL x 4), TCP header (data offset x 4) and TCP payload. A frame that
# carries more than one MSS of payload is a GSO packet that was never cut
# into segments.
#   python3 content_frames.py gso.pcap           one line per frame
#   python3 content_frames.py --data gso.pcap    payload frame lengths only
# Each line: frame length = 14 + IPv4 header + TCP header + payload, the
# TCP flags, and for a payload frame the payload in MSS-sized segments.
import struct
import sys

web = bytes([198, 51, 100, 10])
mss = 1448                                    # MSS 1460 minus 12 bytes of timestamp option
data_only = sys.argv[1] == '--data'
data = open(sys.argv[-1], 'rb').read()
pos = 24                                      # pcap file header
lines = []
sizes = []
while pos < len(data):
    _, _, incl, orig = struct.unpack('<IIII', data[pos:pos + 16])
    frame = data[pos + 16:pos + 16 + incl]
    pos += 16 + incl
    if frame[12:14] != b'\x08\x00' or frame[23] != 6 or frame[26:30] != web:
        continue                              # IPv4 TCP from the web server only
    ihl = (frame[14] & 0x0f) * 4
    total = struct.unpack('>H', frame[16:18])[0]
    tcp = frame[14 + ihl:]
    thl = (tcp[12] >> 4) * 4
    payload = total - ihl - thl
    flags = ' '.join(name for bit, name in ((0x02, 'SYN'), (0x01, 'FIN'), (0x08, 'PSH'), (0x10, 'ACK'))
                     if tcp[13] & bit)
    line = '%5d = 14 + %d + %d + %4d  %-11s' % (orig, ihl, thl, payload, flags)
    if payload:
        sizes.append(orig)
        full, rest = divmod(payload, mss)
        parts = ['%d' % mss] * full
        if rest:
            parts.append('%d' % rest)
        line += ' payload %s' % ' + '.join(parts)
    lines.append(line.rstrip())
if data_only:
    print(' '.join(str(n) for n in sizes))
else:
    print('\n'.join(lines))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash content_gso.sh
# -> server socket after the handshake: rtt:20.061/10.03 mss:1448 cwnd:10 pacing_rate 11548776bps
# -> pacing 1443597 B/s, >> 10 = 1409 bytes = 0 MSS, segments per packet 2
# -> == default: eth0 gso_max_segs 65535, tcp_min_tso_segs 2
# -> 10 runs: 2962 1295
# -> == min3: eth0 gso_max_segs 65535, tcp_min_tso_segs 3
# -> 10 runs: 4191
# -> == one: eth0 gso_max_segs 1, tcp_min_tso_segs 2
# -> 10 runs: 1514 1514 1295
python3 content_frames.py gso_default.pcap
# ->    74 = 14 + 20 + 40 +    0  SYN ACK
# ->    66 = 14 + 20 + 32 +    0  ACK
# ->  2962 = 14 + 20 + 32 + 2896  PSH ACK     payload 1448 + 1448
# ->  1295 = 14 + 20 + 32 + 1229  PSH ACK     payload 1229
# ->    66 = 14 + 20 + 32 +    0  FIN ACK
python3 content_frames.py gso_min3.pcap
# ->    74 = 14 + 20 + 40 +    0  SYN ACK
# ->    66 = 14 + 20 + 32 +    0  ACK
# ->  4191 = 14 + 20 + 32 + 4125  PSH ACK     payload 1448 + 1448 + 1229
# ->    66 = 14 + 20 + 32 +    0  FIN ACK
python3 content_frames.py gso_one.pcap
# ->    74 = 14 + 20 + 40 +    0  SYN ACK
# ->    66 = 14 + 20 + 32 +    0  ACK
# ->  1514 = 14 + 20 + 32 + 1448  ACK         payload 1448
# ->  1514 = 14 + 20 + 32 + 1448  ACK         payload 1448
# ->  1295 = 14 + 20 + 32 + 1229  PSH ACK     payload 1229
# ->    66 = 14 + 20 + 32 +    0  FIN ACK
```

</details>

Lệnh dưới đây tính lại độ dài các frame và một số hạng mà kernel dùng.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(14 + 20 + 32 + 2 * 1448, 14 + 20 + 32 + 1448, 1448 + 1448 + 1229, 14 + 20 + 32 + 4125, 20000 >> 9)'
# -> 2962 1514 4125 4191 39
```

</details>

- **Hai segment trong một frame.** Ở chế độ `default`, cả 10 lần tải đều cho frame 2962 byte và 1295 byte. 2962 = 14 + 20 + 32 + 2 × 1448: header Ethernet, header IPv4, header TCP có option timestamp, rồi hai segment đầy. Đó là một gói GSO mà TCP dựng sẵn với hai segment. veth chuyển nguyên gói sang namespace bên kia, nên capture tại laptop thấy nó như một frame. Một đường truyền thật với MTU 1500 không chở được frame này. Frame 1295 byte chở 1229 byte còn lại.
- **Vì sao là hai segment.** TCP chọn số segment mỗi gói trong `tcp_tso_autosize` ([net/ipv4/tcp_output.c dòng 2005-2020](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2005-L2020)). Hàm lấy pacing rate dịch phải 10 bit, chia cho MSS, và không lấy ít hơn `tcp_min_tso_segs`, mặc định là 2 ([net/ipv4/tcp_ipv4.c dòng 3450](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L3450)). Khi bắt tay xong và TCP đang ở slow start, kernel đặt pacing rate bằng 200% của MSS × cwnd / srtt ([net/ipv4/tcp_input.c dòng 929-961](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L929-L961)). Dòng đầu của Output là socket ngay sau bắt tay: srtt 20.061 ms, độ lệch 10.03 ms, MSS 1448, cwnd 10 và pacing rate theo bit/s. Dòng thứ hai đổi pacing rate sang 1443597 byte/s, rồi dịch phải 10 bit, còn 1409 byte, chưa tới một MSS. Vì vậy số segment là mức tối thiểu 2. Hàm chỉ cộng thêm một phần theo RTT khi RTT nhỏ nhất tính bằng micro giây, dịch phải 9 bit, còn nhỏ hơn 32. Ở đây 20000 >> 9 = 39, nên không cộng gì.
- **`min3` xác nhận nguyên nhân.** Với `tcp_min_tso_segs` bằng 3, cả response thành một frame 4191 byte = 14 + 20 + 32 + 4125, tức cả ba segment trong một gói.
- **`one` cho đúng các segment trên dây.** Linux chép `gso_max_segs` của card mạng vào socket ([net/core/sock.c dòng 2441-2444](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2441-L2444)), và số segment mỗi gói không vượt giá trị đó ([tcp_output.c dòng 2035](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2035)). Với `gso_max_segs 1`, TCP tự dựng gói một segment, nên frame là 1514, 1514 và 1295 byte, với 1514 = 14 + 20 + 32 + 1448. Ba payload 1448 + 1448 + 1229 = 4125 đúng bằng luồng byte mà lab ở trên ráp lại.
- **Các frame khác.** SYN-ACK dài 74 byte vì header TCP của nó mang thêm option của bắt tay, 40 byte. Frame ACK và FIN-ACK chỉ có header, 66 byte.
- **Khác biệt giữa các lần chạy.** Giá trị `rtt:` và `pacing_rate` ở dòng đầu, cùng các số byte ở dòng thứ hai, đổi chút ít theo RTT đo được. Số segment mỗi gói và mọi độ dài frame giống nhau ở cả 10 lần tải của mỗi chế độ.

**Số chunk khi trang lớn hơn.** Response ở trên chỉ có một chunk dữ liệu. Lab dưới đây đổi một đầu vào, độ dài trang, để tìm điều quyết định số chunk. Script chạy chương trình tạo site của mục 6.3 với 240 hàng bảng, đúng trang ở trên, rồi với 1500 và 16000 hàng. Mỗi trang được tải 10 lần bằng chương trình gửi byte của mục 2.5. Dòng `body` của chương trình đó đếm content đã gỡ khung chunk, kèm kích thước từng chunk. nginx ghi log debug, và chương trình Python thứ nhất tóm tắt log của mỗi request. Bản tóm tắt cho biết zlib xin bao nhiêu bộ nhớ, file được đọc mấy lần, filter gzip chạy mấy lần, và mỗi lần chunked filter chạy thì nhận những buffer nào. Chương trình Python thứ hai tính lại kích thước chunk chỉ bằng zlib, gọi zlib đúng như filter gzip gọi. Sau đó nó giải mã chính output đó và đếm symbol trong từng block deflate.

<details>
<summary>Code (content_chunks.sh)</summary>

```bash
#!/bin/bash
# Chunk sizes of a gzip response of nginx for three sizes of the status
# page of content_page.py: 240 table rows (its own page), 1500 and 16000
# rows. Everything else is the gzip server of content.sh. The laptop sends
# the same HTTP/1.1 request with Accept-Encoding: gzip ten times per size,
# and raw.py prints the chunk sizes it received. The debug log of each
# request is summarized by content_chunklog.py, and content_chunks.py
# recomputes the chunk sizes from the file with zlib alone. Needs no root:
#   unshare --user --map-root-user --net --mount bash content_chunks.sh
# Output: the memory page size and the default gzip_buffers derived from
# it; then per size the page length, the distinct raw.py body lines with the
# number of runs that gave them, the log summary of the first run and in how
# many runs it was the same, and the output of content_chunks.py.
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
page=$(getconf PAGESIZE)
echo "memory page: $page bytes, default gzip_buffers $((128 * 1024 / page)) x $page"
WEB_LOG=debug web_start <<'X'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    charset utf-8;
    gzip on;
    gzip_types text/css application/javascript application/json;
    gzip_vary on;
}
X
for rows in 240 1500 16000; do
    sed "s/range(240)/range($rows)/" content_page.py > /run/page.py
    python3 /run/page.py /run/www > /dev/null
    echo "== $rows rows: index.html $(wc -c < /run/www/index.html) bytes"
    : > /run/bodies
    same=0
    for run in 1 2 3 4 5 6 7 8 9 10; do
        : > /run/nginx/error.log
        printf 'GET /index.html HTTP/1.1\r\nHost: www.example.net\r\nAccept-Encoding: gzip\r\nConnection: close\r\n\r\n' |
            ip netns exec laptop python3 raw.py www.example.net 80 --body 0 | grep '^body' | sed 's/: \.\.\.$//' >> /run/bodies
        python3 content_chunklog.py /run/nginx/error.log > /run/log.$run
        if cmp -s /run/log.1 /run/log.$run; then
            same=$((same + 1))
        fi
    done
    sort /run/bodies | uniq -c | sed -E 's/^ *([0-9]+) /\1 runs: /'
    echo "-- debug log, run 1 (same in $same of 10 runs)"
    cat /run/log.1
    echo '-- zlib alone'
    python3 content_chunks.py /run/www/index.html
done
web_stop
```

</details>

<details>
<summary>Code (content_chunklog.py)</summary>

```python
#!/usr/bin/env python3
# Summarize nginx's debug log of one gzip response (error.log at level
# debug, emptied before the request): how the copy filter read the file,
# how often the gzip body filter ran, and which buffers each call of the
# chunked body filter got.
#   python3 content_chunklog.py /run/nginx/error.log
# Output: the memory zlib asked for (items x size per allocation; the last
# one holds the symbol buffer), the file reads (count, sizes, distinct
# buffers), the calls of the gzip body filter, one line per call of the
# chunked body filter (the read after which it ran, the sizes of the
# buffers it got, their sum = the chunk size), and the number of distinct
# 4096-byte gzip buffers written.
import re
import sys

allocs = []
reads = []
read_bufs = set()
gzip_calls = 0
calls = []                                    # (reads so far, [buffer sizes])
in_call = False
out_bufs = set()
for line in open(sys.argv[1]):
    m = re.search(r'gzip alloc: n:(\d+) s:(\d+) ', line)
    if m:
        allocs.append('%s x %s' % m.groups())
    m = re.search(r' read: \d+, (\w+), (\d+), (\d+)$', line)
    if m:
        read_bufs.add(m.group(1))
        reads.append(int(m.group(2)))
    if line.rstrip().endswith('http gzip filter'):
        gzip_calls += 1
    m = re.search(r'http chunk: (\d+)$', line)
    if m:
        if not in_call:
            calls.append((len(reads), []))
        calls[-1][1].append(int(m.group(1)))
    in_call = m is not None
    m = re.search(r'write (?:new|old) buf t:1 f:0 (\w+), pos \w+, size: 4096 ', line)
    if m:
        out_bufs.add(m.group(1))

print('zlib allocations: %s' % ', '.join(allocs))
sizes = {}
for n in reads:
    sizes[n] = sizes.get(n, 0) + 1
print('file reads: %d (%s), distinct buffers %d' % (
    len(reads), ' + '.join('%d x %d' % (k, v) for v, k in sorted(sizes.items(), reverse=True)), len(read_bufs)))
print('gzip body filter calls: %d' % gzip_calls)
for done, bufs in calls:
    full = sum(1 for b in bufs if b == 4096)
    rest = [str(b) for b in bufs if b != 4096]
    parts = ['4096 x %d' % full] if full else []
    print('chunked filter after read %d: %s = chunk %d' % (done, ' + '.join(parts + rest), sum(bufs)))
print('distinct 4096-byte gzip buffers: %d' % len(out_bufs))
```

</details>

<details>
<summary>Code (content_chunks.py)</summary>

```python
#!/usr/bin/env python3
# Recompute the chunk sizes of a gzip response of nginx without nginx: feed
# a file to zlib the way nginx's gzip filter does (level 1, window 2^15,
# memLevel 8, the gzip wrapper, one 32768-byte piece per call, Z_FINISH
# with the last piece), and cut the output the way the filter passes it on:
# after each piece only full 4096-byte buffers, after the last piece the
# rest. Then walk the deflate blocks of that output and count their
# symbols, to show when zlib emits a block.
#   python3 content_chunks.py /run/www/index.html
# A piece is what one file read of the copy filter gives nginx.
# Output: one line per read after which a chunk is sent (the zlib output for
# that piece and the chunk size), the chunk sizes, then one line per deflate
# block: symbols (literals plus length-distance pairs), the input byte at
# which it ends, and the read that brought that byte.
import sys
import zlib

piece = 32768                                 # output_buffers 2 32k: one file read
size = 4096                                   # gzip_buffers 32 4k: one output buffer
data = open(sys.argv[1], 'rb').read()
z = zlib.compressobj(1, zlib.DEFLATED, 16 + 15, 8)
gz = b''
held = 0                                      # bytes in the partly filled buffer
chunks = []
pieces = (len(data) + piece - 1) // piece
for n in range(pieces):
    got = z.compress(data[n * piece:(n + 1) * piece])
    if n == pieces - 1:
        got += z.flush()
    gz += got
    held += len(got)
    if n == pieces - 1:
        out = held
    else:
        out = held // size * size
    held -= out
    if out:
        chunks.append(out)
        print('after read %d of %d: zlib output %d bytes, chunk %d' % (n + 1, pieces, len(got), out))
print('gzip %d bytes, chunk sizes %s' % (len(gz), ' '.join(str(c) for c in chunks)))


class bits:
    def __init__(self, raw):
        self.raw = raw
        self.pos = 0                          # bit position, least significant bit first

    def get(self, n):
        v = 0
        for i in range(n):
            v |= ((self.raw[self.pos >> 3] >> (self.pos & 7)) & 1) << i
            self.pos += 1
        return v


def table(lengths):                           # canonical Huffman code (RFC 1951 3.2.2) -> {(len, code): symbol}
    count = [0] * 16
    for n in lengths:
        count[n] += 1
    count[0] = 0
    code = 0
    first = [0] * 16
    for n in range(1, 16):
        code = (code + count[n - 1]) << 1
        first[n] = code
    out = {}
    for sym, n in enumerate(lengths):
        if n:
            out[(n, first[n])] = sym
            first[n] += 1
    return out


def decode(b, t):
    code = 0
    for n in range(1, 16):
        code = (code << 1) | b.get(1)
        if (n, code) in t:
            return t[(n, code)]
    raise ValueError('bad code')


len_base = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
            131, 163, 195, 227, 258]
len_extra = [0] * 8 + [1] * 4 + [2] * 4 + [3] * 4 + [4] * 4 + [5] * 4 + [0]
dist_extra = [0, 0, 0, 0] + [k // 2 for k in range(2, 28)]
order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]

b = bits(gz[10:])                             # after the 10-byte gzip header
covered = 0
block = 0
last = 0
while not last:
    last = b.get(1)
    kind = b.get(2)
    if kind == 1:
        lit = table([8] * 144 + [9] * 112 + [7] * 24 + [8] * 8)
        dist = table([5] * 30)
    elif kind == 2:
        nlit, ndist, nclen = b.get(5) + 257, b.get(5) + 1, b.get(4) + 4
        clen = [0] * 19
        for i in range(nclen):
            clen[order[i]] = b.get(3)
        ct = table(clen)
        lengths = []
        while len(lengths) < nlit + ndist:
            s = decode(b, ct)
            if s < 16:
                lengths.append(s)
            elif s == 16:
                lengths += [lengths[-1]] * (3 + b.get(2))
            elif s == 17:
                lengths += [0] * (3 + b.get(3))
            else:
                lengths += [0] * (11 + b.get(7))
        lit = table(lengths[:nlit])
        dist = table(lengths[nlit:])
    else:
        sys.exit('stored block: not expected at level 1')
    symbols = 0
    while True:
        s = decode(b, lit)
        if s == 256:
            break
        symbols += 1
        if s < 256:
            covered += 1
        else:
            covered += len_base[s - 257] + b.get(len_extra[s - 257])
            b.get(dist_extra[decode(b, dist)])
    block += 1
    print('block %d: %d symbols, input to byte %d, ends in read %d' % (block, symbols, covered,
                                                                       (covered + piece - 1) // piece))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash content_chunks.sh
# -> memory page: 4096 bytes, default gzip_buffers 32 x 4096
# -> == 240 rows: index.html 44143 bytes
# -> 10 runs: body: 3825 bytes, chunked, chunk sizes 3825 0
# -> -- debug log, run 1 (same in 10 of 10 runs)
# -> zlib allocations: 1 x 5952, 32768 x 2, 32768 x 2, 32768 x 2, 16384 x 4
# -> file reads: 2 (1 x 32768 + 1 x 11375), distinct buffers 1
# -> gzip body filter calls: 2
# -> chunked filter after read 2: 3825 = chunk 3825
# -> distinct 4096-byte gzip buffers: 0
# -> -- zlib alone
# -> after read 2 of 2: zlib output 3815 bytes, chunk 3825
# -> gzip 3825 bytes, chunk sizes 3825
# -> block 1: 2178 symbols, input to byte 44143, ends in read 2
# -> == 1500 rows: index.html 271263 bytes
# -> 10 runs: body: 15055 bytes, chunked, chunk sizes 15055 0
# -> -- debug log, run 1 (same in 10 of 10 runs)
# -> zlib allocations: 1 x 5952, 32768 x 2, 32768 x 2, 32768 x 2, 16384 x 4
# -> file reads: 9 (8 x 32768 + 1 x 9119), distinct buffers 1
# -> gzip body filter calls: 9
# -> chunked filter after read 9: 4096 x 3 + 2767 = chunk 15055
# -> distinct 4096-byte gzip buffers: 3
# -> -- zlib alone
# -> after read 9 of 9: zlib output 15045 bytes, chunk 15055
# -> gzip 15055 bytes, chunk sizes 15055
# -> block 1: 6912 symbols, input to byte 271263, ends in read 9
# -> == 16000 rows: index.html 2884954 bytes
# -> 10 runs: body: 139929 bytes, chunked, chunk sizes 36864 36864 36864 29337 0
# -> -- debug log, run 1 (same in 10 of 10 runs)
# -> zlib allocations: 1 x 5952, 32768 x 2, 32768 x 2, 32768 x 2, 16384 x 4
# -> file reads: 89 (88 x 32768 + 1 x 1370), distinct buffers 1
# -> gzip body filter calls: 89
# -> chunked filter after read 23: 4096 x 9 = chunk 36864
# -> chunked filter after read 47: 4096 x 9 = chunk 36864
# -> chunked filter after read 71: 4096 x 9 = chunk 36864
# -> chunked filter after read 89: 4096 x 7 + 665 = chunk 29337
# -> distinct 4096-byte gzip buffers: 10
# -> -- zlib alone
# -> after read 23 of 89: zlib output 36989 bytes, chunk 36864
# -> after read 47 of 89: zlib output 37634 bytes, chunk 36864
# -> after read 71 of 89: zlib output 37609 bytes, chunk 36864
# -> after read 89 of 89: zlib output 27687 bytes, chunk 29337
# -> gzip 139929 bytes, chunk sizes 36864 36864 36864 29337
# -> block 1: 16383 symbols, input to byte 730458, ends in read 23
# -> block 2: 16383 symbols, input to byte 1519808, ends in read 47
# -> block 3: 16383 symbols, input to byte 2308302, ends in read 71
# -> block 4: 12059 symbols, input to byte 2884954, ends in read 89
```

</details>

Lệnh dưới đây tính các số mà phần giải thích dùng tới.

<details>
<summary>Output</summary>

```bash
python3 -c 'print((1 << 14) - 262, (1 << (8 + 6)) - 1, 10 + 3815, 10 + 15045, 3 * 4096 + 2767, 9 * 4096, 7 * 4096 + 665, 3 * 36864 + 29337)'
# -> 16122 16383 3825 15055 15055 36864 29337 139929
python3 -c 'print(22 * 32768, 23 * 32768, 10 + 36989 - 36864, 135 + 37634 - 36864, 905 + 37609 - 36864, 1650 + 27687)'
# -> 720896 753664 135 905 1650 29337
```

</details>

Quy tắc rút ra từ Output: **mỗi lần filter gzip chạy mà zlib viết đầy ít nhất một buffer 4096 byte thì có một chunk, và lần chạy cuối có thêm một chunk.** Độ dài bản gzip không quyết định số chunk.

- **Buffer và lần đọc.** Dòng đầu cho thấy `gzip_buffers` mặc định là 32 buffer, mỗi buffer một trang bộ nhớ 4096 byte ([ngx_http_gzip_filter_module.c dòng 1104-1105](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L1104-L1105)). Copy filter đọc file từng đoạn 32768 byte, cỡ mặc định của `output_buffers` ([ngx_http_copy_filter_module.c dòng 419](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_copy_filter_module.c#L419)), và luôn dùng lại một buffer (`distinct buffers 1`). Mỗi đoạn là một lần chạy filter gzip, nên số lần chạy bằng số lần đọc: 2, 9 và 89.
- **zlib chỉ viết khi đủ một block.** zlib gom symbol, tức một byte giữ nguyên hay một cặp độ dài và khoảng cách, vào một buffer `lit_bufsize` = 1 << (memLevel + 6) phần tử ([zlib deflate.c dòng 327](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L327)). Khi buffer có `lit_bufsize - 1` symbol ([deflate.h dòng 326-342](https://github.com/madler/zlib/blob/v1.2.11/deflate.h#L326-L342)), zlib đóng block và đẩy byte ra ([deflate.c dòng 1908](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L1908), [dòng 1605-1614](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L1605-L1614)). Ngoài lúc đó, zlib chỉ viết khi nhận `Z_FINISH`. nginx dùng mức nén 1 và memLevel 8 ([ngx_http_gzip_filter_module.c dòng 1109-1112](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L1109-L1112)), nên giới hạn là 16383 symbol, số thứ hai của lệnh tính. Số thứ nhất, 16122, là ngưỡng mà dưới đó nginx giảm window và memLevel ([dòng 483](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L483)). Cả ba trang đều lớn hơn ngưỡng này.
- **Bộ nhớ của zlib.** Dòng `zlib allocations` cho thấy nginx thật dùng các tham số đó ([deflate.c dòng 304-329](https://github.com/madler/zlib/blob/v1.2.11/deflate.c#L304-L329)). `1 x 5952` là struct trạng thái của zlib. Ba lần `32768 x 2` là window và hai bảng hash, mỗi bảng 32768 phần tử 2 byte. `16384 x 4` là buffer symbol 16384 phần tử.
- **Trang 240 và 1500 hàng có một chunk.** Hai trang này chỉ có 2178 và 6912 symbol, chưa đủ một block. Trước lần chạy cuối, zlib nhận dữ liệu mà không viết gì, trừ 10 byte header gzip ở lần đầu. Filter gzip không có buffer đầy để chuyển, nên trả về mà không gọi chunked filter ([ngx_http_gzip_filter_module.c dòng 424-428](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L424-L428)). Lần chạy cuối mang `Z_FINISH` ([dòng 689-690](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L689-L690)). Filter chuyển mọi buffer đầy cùng buffer dở cuối cùng ([dòng 906](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L906)) trong một lần gọi. Chunked filter cộng mọi buffer nhận được trong một lần gọi thành một chunk ([ngx_http_chunked_filter_module.c dòng 128-221](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_chunked_filter_module.c#L128-L221)). Vì vậy trang 1500 hàng có một chunk 15055 byte, gồm ba buffer đầy và 2767 byte. Chunk đầu gồm cả 10 byte header gzip, nên 10 + 3815 = 3825 và 10 + 15045 = 15055.
- **Trang 16000 hàng có bốn chunk.** Block 1 đầy ở byte 730458 của file. Byte này nằm giữa 22 × 32768 = 720896 và 23 × 32768 = 753664, tức trong lần đọc thứ 23, và log của nginx có chunk đầu ngay sau lần đọc 23. Ở lần đó zlib viết 36989 byte, nhưng filter chỉ chuyển 9 buffer đầy, 36864 byte. Buffer dở giữ 10 + 36989 - 36864 = 135 byte. Block 2 và 3 kết thúc ở lần đọc 47 và 71, mỗi lần cũng chuyển 9 buffer, và phần giữ lại thành 905 rồi 1650 byte. Lần cuối chuyển 1650 + 27687 = 29337 byte, tức 7 buffer đầy và 665 byte. Tổng 3 × 36864 + 29337 = 139929 byte bằng dòng `body`.
- **Buffer được dùng lại.** Dòng cuối của mỗi bản tóm tắt đếm số buffer 4096 byte khác nhau đã được ghi ra: 0, 3 và 10. Với trang 16000 hàng, mỗi đợt dùng 9 buffer đầy và một buffer dở. Buffer đã ghi xong trở về danh sách rảnh ([ngx_http_gzip_filter_module.c dòng 438-439](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L438-L439)) và được dùng lại trước khi xin buffer mới ([dòng 716-724](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L716-L724)). Vì vậy chỉ có 10 trong 32 buffer được phép.
- **Chương trình thứ hai cho cùng kết quả.** Chỉ dùng zlib, nó ra cùng danh sách chunk cho cả ba trang, và độ dài gzip bằng dòng `body`. Cả 10 lần tải của mỗi trang cho cùng kích thước chunk và cùng bản tóm tắt log.

## 7. Request có điều kiện

Request có điều kiện (conditional request) mang một hay nhiều field nêu điều kiện tiên quyết (precondition). Server phải kiểm tra điều kiện trước khi áp phương thức lên tài nguyên ([RFC 9110 mục 13](https://www.rfc-editor.org/rfc/rfc9110#section-13)). Mỗi điều kiện so một validator mà client đã nhận trước đó với validator hiện tại của representation. Theo RFC, GET có điều kiện là "the most efficient mechanism for HTTP cache updates". Điều kiện cũng dùng được với PUT hay DELETE để tránh mất cập nhật (lost update), tức "one client accidentally overwriting the work of another client that has been acting in parallel". Mục 7.1 nói về validator. Mục 7.2 nói về bốn field điều kiện và thứ tự đánh giá chúng, còn mục 7.3 chạy bài toán mất cập nhật.

### 7.1. Validator

Validator là metadata của representation dùng được trong một điều kiện ([RFC 9110 mục 8.8](https://www.rfc-editor.org/rfc/rfc9110#section-8.8)). HTTP có hai validator. `Last-Modified` là thời điểm mà origin server tin là representation đổi lần cuối, viết dạng HTTP-date nên chỉ chính xác tới giây ([RFC 9110 mục 8.8.2](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.2)). `ETag` là một chuỗi opaque trong dấu nháy kép, có thể có tiền tố `W/` ([RFC 9110 mục 8.8.3](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.3)). Ví dụ của RFC là `"xyzzy"`, `W/"xyzzy"` và `""`. Origin server "SHOULD send" từng field khi giá trị của nó "can be reasonably and consistently determined" ([RFC 9110 mục 8.8.2.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.2.1) và [mục 8.8.3.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.3.1)).

**Mạnh và yếu.** Validator mạnh (strong) là metadata "that changes value whenever a change occurs to the representation data that would be observable in the content of a 200 (OK) response to GET" ([RFC 9110 mục 8.8.1](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.1)). Validator yếu (weak) có thể không đổi khi dữ liệu đổi. Một lý do mà RFC nêu là "limitations in how the value is calculated (e.g., clock resolution)". Validator mạnh dùng được cho mọi điều kiện, kể cả request theo khoảng và việc chống mất cập nhật. Validator yếu chỉ dùng được khi client không cần dữ liệu giống hệt từng byte, như khi kiểm lại một bản trong cache. ETag mặc định là mạnh. Nếu cách tạo ETag không đạt đủ tính chất của validator mạnh, origin server "MUST mark the entity tag as weak by prefixing its opaque value with "W/"".

**Hai hàm so sánh.** [RFC 9110 mục 8.8.3.2](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.3.2) định nghĩa hai cách so ETag. So sánh mạnh coi hai tag là một khi cả hai không yếu và phần trong dấu nháy giống từng ký tự. So sánh yếu chỉ đòi phần trong dấu nháy giống nhau, "regardless of either or both being tagged as "weak"". Bảng 3 của RFC cho bốn cặp:

<div align="center">

| ETag 1 | ETag 2 | So sánh mạnh | So sánh yếu |
|:---:|:---:|:---:|:---:|
| `W/"1"` | `W/"1"` | không khớp | khớp |
| `W/"1"` | `W/"2"` | không khớp | không khớp |
| `W/"1"` | `"1"` | không khớp | khớp |
| `"1"` | `"1"` | khớp | khớp |

</div>

Lab dưới đây đo hai validator mà nginx gửi cho một file tĩnh, và tìm xem cái gì làm chúng đổi. Web server phục vụ trang chủ 97 byte của Example Net với mtime cố định 2026-12-01 08:00:00 UTC. Port 80 dùng `etag on` mặc định, port 81 dùng `etag off`. Ca 1 hỏi port 80. Mỗi ca sau đổi một thứ so với ca 1: ca 2 hỏi port 81, ca 3 chỉ đổi mtime, ca 4 chỉ đổi byte, giữ kích thước và lưu lại trong cùng giây với ca 1. Sau mỗi ca, script in hai field mà curl nhận (`got:`), rồi mtime, kích thước và 16 chữ số hex đầu của SHA-256 file (`stat:`). Nó cũng tính lại hai field mà không cần nginx (`calc:`): `Last-Modified` bằng `date -u`, `ETag` bằng `printf` từ mtime và kích thước.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The two validators nginx sends for a static file, ETag and Last-Modified,
# and what changes them. The web server serves the home page of Example Net
# (index.html, fixed bytes, mtime 2026-12-01 08:00:00 UTC) on port 80 with
# the default "etag on", and on port 81 with "etag off". Each step changes
# one thing: the server (etag off), the mtime alone (touch, same bytes),
# then the bytes alone (same size, saved again within the same second).
# After each step the script prints the two fields curl received, and the
# values recomputed from the file's stat with printf and date. Needs no root:
#   unshare --user --map-root-user --net --mount bash cond_valid.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C TZ=UTC
page=/run/www/index.html
printf '<!DOCTYPE html>\n<title>Example Net</title>\n<h1>Example Net</h1>\n<p>All services are running.</p>\n' > $page
touch -d '2026-12-01 08:00:00 UTC' $page
web_start <<'EOF'
server { listen 80; server_name www.example.net; root /run/www; }
server { listen 81; server_name www.example.net; root /run/www; etag off; }
EOF

fields() {                                    # fields PORT: status and validators curl received
    ip netns exec laptop curl -s -o /dev/null -D /run/head http://www.example.net:$1/index.html
    grep -E '^(HTTP/|Last-Modified|ETag)' /run/head | tr -d '\r' | sed 's/^/  got:  /'
}
recompute() {                                 # the same two fields from stat, without nginx
    local mtime size
    read -r mtime size < <(stat -c '%Y %s' $page)
    echo "  stat: mtime $(stat -c '%y' $page), $size bytes, sha256 $(sha256sum $page | cut -c1-16)"
    echo "  calc: Last-Modified: $(date -u -d @$mtime '+%a, %d %b %Y %H:%M:%S GMT')"
    printf '  calc: ETag: "%x-%x"\n' $mtime $size
}

echo '== 1. etag on (port 80)'
fields 80
recompute
echo '== 2. etag off (port 81)'
fields 81
echo '== 3. touch: new mtime, same bytes'
touch -d '2026-12-01 09:00:00 UTC' $page
fields 80
recompute
echo '== 4. new bytes, same size, saved again within the same second'
touch -d '2026-12-01 08:00:00 UTC' $page
ip netns exec laptop curl -s -o /dev/null -D /run/head http://www.example.net/index.html
etag=$(grep ETag /run/head | cut -d' ' -f2 | tr -d '\r')
sed -i 's/running/stopped/' $page
touch -d '2026-12-01 08:00:00.600 UTC' $page
fields 80
recompute
echo "  If-None-Match: $etag (the ETag before the change) -> $(ip netns exec laptop curl -s -o /dev/null \
    -w '%{http_code}' -H "If-None-Match: $etag" http://www.example.net/index.html)"
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cond_valid.sh
# -> == 1. etag on (port 80)
# ->   got:  HTTP/1.1 200 OK
# ->   got:  Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   got:  ETag: "6b0e7e80-61"
# ->   stat: mtime 2026-12-01 08:00:00.000000000 +0000, 97 bytes, sha256 13774e75db78e091
# ->   calc: Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   calc: ETag: "6b0e7e80-61"
# -> == 2. etag off (port 81)
# ->   got:  HTTP/1.1 200 OK
# ->   got:  Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# -> == 3. touch: new mtime, same bytes
# ->   got:  HTTP/1.1 200 OK
# ->   got:  Last-Modified: Tue, 01 Dec 2026 09:00:00 GMT
# ->   got:  ETag: "6b0e8c90-61"
# ->   stat: mtime 2026-12-01 09:00:00.000000000 +0000, 97 bytes, sha256 13774e75db78e091
# ->   calc: Last-Modified: Tue, 01 Dec 2026 09:00:00 GMT
# ->   calc: ETag: "6b0e8c90-61"
# -> == 4. new bytes, same size, saved again within the same second
# ->   got:  HTTP/1.1 200 OK
# ->   got:  Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   got:  ETag: "6b0e7e80-61"
# ->   stat: mtime 2026-12-01 08:00:00.600000000 +0000, 97 bytes, sha256 de680c67ac74d30a
# ->   calc: Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   calc: ETag: "6b0e7e80-61"
# ->   If-None-Match: "6b0e7e80-61" (the ETag before the change) -> 304
```

</details>

- **ETag là mtime và kích thước viết theo hệ 16.** Static handler lấy mtime và kích thước của file ([ngx_http_static_module.c dòng 228-235](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L228-L235)), rồi in chúng theo dạng `"%xT-%xO"` ([ngx_http_core_module.c dòng 1722-1725](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1722-L1725)). 0x6b0e7e80 là 1796112000 giây, tức 2026-12-01 08:00:00 UTC, còn 0x61 là 97 byte. mtime là `st_mtime` tính bằng giây ([ngx_open_file_cache.c dòng 936](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_open_file_cache.c#L936), [ngx_files.h dòng 192](https://github.com/nginx/nginx/blob/release-1.30.9/src/os/unix/ngx_files.h#L192)), nên phần nano giây mà `stat` in ra bị bỏ. `Last-Modified` lấy từ cùng mtime đó ([ngx_http_header_filter_module.c dòng 515-522](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L515-L522)), và dòng `calc:` cho đúng chuỗi ấy.
- **`etag off` bỏ ETag, giữ Last-Modified.** Hàm tạo ETag trả về sớm khi cờ `etag` tắt ([ngx_http_core_module.c dòng 1703-1705](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L1703-L1705)). Server vẫn còn một validator, nhưng mất validator chính xác hơn.
- **`touch` đổi cả hai validator mà byte không đổi.** 0x6b0e8c90 - 0x6b0e7e80 = 0xe10 = 3600 giây, và SHA-256 vẫn là `13774e75db78e091`. RFC 9110 mục 8.8.1 cho phép validator mạnh đổi vì lý do khác. Nhưng RFC khuyên chỉ đổi khi cần "to invalidate the stored responses held by remote caches and authoring tools". Sau một lần `touch`, mọi cache đang giữ trang sẽ tải lại 97 byte thay vì nhận 304.
- **Byte mới cùng kích thước, trong cùng giây, không đổi validator nào.** Chữ `running` thành `stopped`, cùng 7 ký tự, và mtime chỉ lệch 0.6 giây. SHA-256 đổi thành `de680c67ac74d30a`, nhưng ETag và Last-Modified giữ nguyên. Request mang ETag cũ nhận 304. Cache đang giữ chữ "running" được báo là còn mới, trong khi file đã ghi "stopped".

Lệnh dưới đây đổi hai phần của ETag `"6b0e7e80-61"` sang hệ 10, rồi tính khoảng cách giữa mtime của ca 3 và ca 1.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(0x6b0e7e80, 0x61, hex(0x6b0e8c90 - 0x6b0e7e80), 0x6b0e8c90 - 0x6b0e7e80)'
# -> 1796112000 97 0xe10 3600
```

</details>

Theo định nghĩa ở RFC 9110 mục 8.8.1, ETag của nginx vì vậy là validator yếu, do độ phân giải của đồng hồ. RFC 9110 mục 8.8.3 bắt đánh dấu nó bằng `W/`, còn nginx gửi nó như tag mạnh. Hai lần lưu trong một giây với cùng kích thước là chuyện có thể gặp, ví dụ một công cụ deploy ghi file rồi sửa một ký tự ngay sau đó. Một server cần ETag mạnh thật thì tính nó từ nội dung, như origin server ở mục 7.3.

### 7.2. Bốn điều kiện và thứ tự đánh giá

RFC 9110 mục 13.1 định nghĩa bốn field điều kiện chính. Hai field so ETag, hai field so ngày với `Last-Modified`. Field thứ năm, `If-Range`, chỉ đi cùng `Range` và thuộc về mục 8.

<div align="center">

| Field | So với | Cách so | Điều kiện sai khi | Điều kiện sai thì |
|:---|:---|:---|:---|:---|
| `If-Match` ([RFC 9110 mục 13.1.1](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.1)) | ETag | Mạnh | Không tag nào khớp, hoặc `*` mà tài nguyên chưa có representation | Không được thực hiện phương thức; MAY trả 412 |
| `If-None-Match` ([RFC 9110 mục 13.1.2](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.2)) | ETag | Yếu | Một tag khớp, hoặc `*` mà tài nguyên đã có representation | 304 với GET, HEAD; 412 với phương thức khác |
| `If-Modified-Since` ([RFC 9110 mục 13.1.3](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.3)) | Last-Modified | Ngày | Last-Modified sớm hơn hoặc bằng ngày trong field | SHOULD trả 304 |
| `If-Unmodified-Since` ([RFC 9110 mục 13.1.4](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.4)) | Last-Modified | Ngày | Last-Modified muộn hơn ngày trong field | Không được thực hiện phương thức; MAY trả 412 |

</div>

Hai field so ngày có quy tắc bỏ qua. Bên nhận "MUST ignore If-Modified-Since if the request contains an If-None-Match header field". Tương tự, nó phải bỏ qua `If-Unmodified-Since` khi request có `If-Match`. Lý do là field so ETag "is considered to be a more accurate replacement", và hai field chỉ đi cùng nhau để làm việc với các bên trung gian cũ. Ngày sai cú pháp cũng làm field bị bỏ qua. `If-Modified-Since` chỉ có nghĩa với GET và HEAD.

**Lúc đánh giá.** Server đánh giá điều kiện sau các kiểm tra thông thường, và "just before it would process the request content (if any) or perform the action associated with the request method" ([RFC 9110 mục 13.2.1](https://www.rfc-editor.org/rfc/rfc9110#section-13.2.1)). Nếu bỏ điều kiện đi mà request sẽ nhận một status không thuộc 2xx và không phải 412, server phải bỏ qua mọi điều kiện. Nói cách khác, chuyển hướng và lỗi phát hiện sớm được ưu tiên hơn điều kiện. Proxy không phải cache thì không đánh giá điều kiện mà chuyển tiếp chúng. Các phương thức không chọn hay sửa representation, như CONNECT, OPTIONS và TRACE, cũng bỏ qua điều kiện.

**Thứ tự.** Khi request mang nhiều điều kiện, [RFC 9110 mục 13.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-13.2.2) cho một thứ tự cố định. Hình dưới đây đặt thứ tự đó cạnh thứ tự của nginx mà lab tiếp theo đo được.

<p align="center">
  <img src="images/http_preconditions.svg" alt="Thứ tự đánh giá điều kiện của RFC 9110 mục 13.2.2 bên trái và của filter not-modified nginx bên phải">
</p>

Bên trái, field so ETag luôn thắng field so ngày. Bên phải, nginx đòi mọi field có mặt đều qua. Hai cách cho cùng kết quả khi không field nào phải bị bỏ qua, và lab dưới đây tìm đúng những chỗ chúng khác nhau.

Lab phục vụ cùng trang 97 byte, nên ETag hiện tại là E = `"6b0e7e80-61"` và Last-Modified là LM = `Tue, 01 Dec 2026 08:00:00 GMT`. Ba port chỉ khác nhau ở directive `if_modified_since`. Port 80 giữ mặc định `exact` và bật thêm gzip cho các hàng gzip, port 81 dùng `before`, port 82 dùng `off`. Port 80 còn có hai location proxy cho nhóm 4b: `/cache/` có `proxy_cache`, `/api/` thì không. Cả hai chuyển request tới một server thứ hai ở `127.0.0.1:8080`, server này trả 20 byte kèm ETag yếu `W/"v1"` đặt bằng `add_header`. Script in trước phần đầu của một response 200 và một response 304. Sau đó mỗi hàng là một request curl, với log debug được xóa trước mỗi request. Ở nhóm 4b, dòng `upstream:` dưới mỗi hàng cho biết server thứ hai nhận `If-Match` nào, trả status gì và có dòng `http im:` không.

Nhãn hàng viết tắt tên field: INM là `If-None-Match`, IMS là `If-Modified-Since`, IM là `If-Match`, IUS là `If-Unmodified-Since`. `other` là `"6b0e7e80-60"`, một tag khác E ở chữ số cuối. LM-1s và LM+1s là một giây trước và sau LM. `A + B` là hai field trong cùng request. Cột `rfc` là status mà RFC 9110 mục 13 cho request đó, viết sẵn trong script theo các quy tắc ở trên. Cột `nginx` là status nhận được, `same` cho biết hai cột có khớp không, và `body` là số byte content. Cột cuối là dòng log debug nơi nginx so validator, hoặc dòng log lỗi khi request bị từ chối.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Conditional GET and HEAD against nginx's static files, one request field
# changed per row. The page is the one of cond_valid.sh: 97 bytes, mtime
# 2026-12-01 08:00:00 UTC, so E = "6b0e7e80-61" and LM = Tue, 01 Dec 2026
# 08:00:00 GMT. Port 80 has the defaults (if_modified_since exact) plus gzip
# for text/html; port 81 has "if_modified_since before", port 82
# "if_modified_since off". Each row prints the request fields, the status RFC
# 9110 section 13 requires, the status nginx sent, whether the two agree,
# the body bytes curl got, and the debug-log lines in
# which nginx compared the validators (http im:, http ims:, http iums:) or
# the error-log line of a rejected request. Case 4b sends If-Match to
# /cache/ and /api/ on port 80, two proxies in front of a second server on
# 127.0.0.1:8080 that answers with the weak ETag W/"v1" (added by
# add_header) and 20 bytes; /cache/ has proxy_cache on, /api/ does not. The
# second server logs to its own debug log, and the line under each row says
# what it received and sent and its http im: lines. Needs no root:
#   unshare --user --map-root-user --net --mount bash cond.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C TZ=UTC
page=/run/www/index.html
printf '<!DOCTYPE html>\n<title>Example Net</title>\n<h1>Example Net</h1>\n<p>All services are running.</p>\n' > $page
touch -d '2026-12-01 08:00:00 UTC' $page
WEB_LOG=debug web_start <<'EOF'
proxy_cache_path /run/nginx/cache keys_zone=api:1m;
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    gzip on;
    location /api/ { proxy_pass http://127.0.0.1:8080/; }
    location /cache/ { proxy_pass http://127.0.0.1:8080/; proxy_cache api; proxy_cache_valid 200 1m; }
}
server { listen 81; server_name www.example.net; root /run/www; if_modified_since before; }
server { listen 82; server_name www.example.net; root /run/www; if_modified_since off; }
server {
    listen 127.0.0.1:8080;
    error_log /run/nginx/up.log debug;
    add_header ETag 'W/"v1"';
    return 200 "0123456789abcdefghij";
}
EOF
E='"6b0e7e80-61"'
lm='Tue, 01 Dec 2026 08:00:00 GMT'
lm_1='Tue, 01 Dec 2026 07:59:59 GMT'           # one second before LM
lm1='Tue, 01 Dec 2026 08:00:01 GMT'            # one second after LM
other='"6b0e7e80-60"'

row() {                                       # row LABEL RFC PORT PATH [CURL_ARGS]: one request, one row
    local label=$1 rfc=$2 port=$3 path=$4 code size log
    shift 4
    : > /run/nginx/error.log
    read -r code size < <(ip netns exec laptop curl -s -o /dev/null -D /run/head \
        -w '%{http_code} %{size_download}\n' "$@" http://www.example.net:$port$path)
    log=$(grep -o -E 'http (im|ims|iums):.*|client sent duplicate header line[^,]*' /run/nginx/error.log |
        paste -s -d ';' -)
    same=yes
    if [ $rfc != $code ]; then
        same=NO
    fi
    printf '%-24s %-4s %-5s %-4s %-4s %s\n' "$label" $rfc $code $same $size "${log:--}"
}
api() {                                       # api LABEL RFC PATH [CURL_ARGS]: row on port 80, then the upstream's side
    local label=$1 rfc=$2 path=$3 status im cmp
    shift 3
    : > /run/nginx/up.log
    : > /run/nginx/access.log
    row "$label" $rfc 80 $path "$@"
    status=$(grep 'host="127.0.0.1:8080"' /run/nginx/access.log | cut -d' ' -f3)
    if [ -z "$status" ]; then
        echo '  upstream: no request'
        return
    fi
    im=$(grep -o 'http header: "If-Match: .*"' /run/nginx/up.log | sed -e 's/^http header: "//' -e 's/"$//')
    cmp=$(grep -o 'http im:.*' /run/nginx/up.log | paste -s -d ';' -)
    echo "  upstream: ${im:-no If-Match}, status $status, ${cmp:-no http im line}"
}
show_head() {                                 # show_head CURL_ARGS: the response head, Date value hidden
    ip netns exec laptop curl -s -o /dev/null -D - "$@" http://www.example.net/index.html |
        tr -d '\r' | sed -e 's/^Date: .*/Date: (time of the response)/' -e '/^$/d' -e 's/^/  /'
}

echo "== 200 and 304 heads (E = $E)"
show_head
show_head -H "If-None-Match: $E"
printf '%-24s %-4s %-5s %-4s %-4s %s\n' request rfc nginx same body 'nginx debug log'
echo '== 2. If-None-Match (GET, port 80)'
row 'INM: E' 304 80 /index.html -H "If-None-Match: $E"
row 'INM: other' 200 80 /index.html -H "If-None-Match: $other"
row 'INM: W/E' 304 80 /index.html -H "If-None-Match: W/$E"
row 'INM: *' 304 80 /index.html -H 'If-None-Match: *'
row 'INM: other, E' 304 80 /index.html -H "If-None-Match: $other, $E"
row 'INM: other + INM: E' 304 80 /index.html -H "If-None-Match: $other" -H "If-None-Match: $E"
row 'HEAD, INM: E' 304 80 /index.html -I -H "If-None-Match: $E"
row 'gzip, INM: W/E' 304 80 /index.html -H 'Accept-Encoding: gzip' -H "If-None-Match: W/$E"
echo "  ETag of that 304: $(grep ETag /run/head | cut -d' ' -f2 | tr -d '\r')"
row 'gzip' 200 80 /index.html -H 'Accept-Encoding: gzip'
echo "  ETag of that 200: $(grep ETag /run/head | cut -d' ' -f2 | tr -d '\r')"
echo '== 3. If-Modified-Since (GET)'
row 'IMS: LM' 304 80 /index.html -H "If-Modified-Since: $lm"
row 'IMS: LM-1s' 200 80 /index.html -H "If-Modified-Since: $lm_1"
row 'IMS: LM+1s' 304 80 /index.html -H "If-Modified-Since: $lm1"
row 'IMS: LM+1s, before' 304 81 /index.html -H "If-Modified-Since: $lm1"
row 'IMS: LM-1s, before' 200 81 /index.html -H "If-Modified-Since: $lm_1"
row 'IMS: LM, off' 304 82 /index.html -H "If-Modified-Since: $lm"
row 'IMS: yesterday' 200 80 /index.html -H 'If-Modified-Since: yesterday'
row 'INM: other + IMS: LM' 200 80 /index.html -H "If-None-Match: $other" -H "If-Modified-Since: $lm"
echo '== 4. If-Match, If-Unmodified-Since (GET)'
row 'IM: E' 200 80 /index.html -H "If-Match: $E"
row 'IM: other' 412 80 /index.html -H "If-Match: $other"
row 'IM: W/E' 412 80 /index.html -H "If-Match: W/$E"
row 'IM: *' 200 80 /index.html -H 'If-Match: *'
row 'IUS: LM-1s' 412 80 /index.html -H "If-Unmodified-Since: $lm_1"
row 'IUS: LM' 200 80 /index.html -H "If-Unmodified-Since: $lm"
row 'IUS: LM+1s' 200 80 /index.html -H "If-Unmodified-Since: $lm1"
row 'IUS: yesterday' 200 80 /index.html -H 'If-Unmodified-Since: yesterday'
row 'IM: E + IUS: LM-1s' 200 80 /index.html -H "If-Match: $E" -H "If-Unmodified-Since: $lm_1"
echo '== 4b. If-Match through a proxy, upstream ETag W/"v1" (GET)'
api 'cache miss, IM: W/"v1"' 412 /cache/ -H 'If-Match: W/"v1"'
api 'cache hit, IM: W/"v1"' 412 /cache/ -H 'If-Match: W/"v1"'
api 'cache hit, IM: "v1"' 412 /cache/ -H 'If-Match: "v1"'
api 'no cache, IM: W/"v1"' 412 /api/ -H 'If-Match: W/"v1"'
api 'no cache, IM: "v1"' 412 /api/ -H 'If-Match: "v1"'
echo '== 5. Two preconditions (GET)'
row 'IM: other + INM: E' 412 80 /index.html -H "If-Match: $other" -H "If-None-Match: $E"
row 'IM: E + INM: E' 304 80 /index.html -H "If-Match: $E" -H "If-None-Match: $E"
row 'IUS: LM-1s + INM: E' 412 80 /index.html -H "If-Unmodified-Since: $lm_1" -H "If-None-Match: $E"
row 'INM: E + IMS: LM-1s' 304 80 /index.html -H "If-None-Match: $E" -H "If-Modified-Since: $lm_1"
row 'IM: * on a missing page' 404 80 /missing.html -H 'If-Match: *'
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cond.sh
# -> == 200 and 304 heads (E = "6b0e7e80-61")
# ->   HTTP/1.1 200 OK
# ->   Server: nginx/1.30.9
# ->   Date: (time of the response)
# ->   Content-Type: text/html
# ->   Content-Length: 97
# ->   Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   Connection: keep-alive
# ->   ETag: "6b0e7e80-61"
# ->   Accept-Ranges: bytes
# ->   HTTP/1.1 304 Not Modified
# ->   Server: nginx/1.30.9
# ->   Date: (time of the response)
# ->   Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   Connection: keep-alive
# ->   ETag: "6b0e7e80-61"
# -> request                  rfc  nginx same body nginx debug log
# -> == 2. If-None-Match (GET, port 80)
# -> INM: E                   304  304   yes  0    http im:""6b0e7e80-61"" etag:"6b0e7e80-61"
# -> INM: other               200  200   yes  97   http im:""6b0e7e80-60"" etag:"6b0e7e80-61"
# -> INM: W/E                 304  304   yes  0    http im:"W/"6b0e7e80-61"" etag:"6b0e7e80-61"
# -> INM: *                   304  304   yes  0    -
# -> INM: other, E            304  304   yes  0    http im:""6b0e7e80-60", "6b0e7e80-61"" etag:"6b0e7e80-61"
# -> INM: other + INM: E      304  400   NO   157  client sent duplicate header line: "If-None-Match: "6b0e7e80-61""
# -> HEAD, INM: E             304  304   yes  0    http im:""6b0e7e80-61"" etag:"6b0e7e80-61"
# -> gzip, INM: W/E           304  304   yes  0    http im:"W/"6b0e7e80-61"" etag:"6b0e7e80-61"
# ->   ETag of that 304: "6b0e7e80-61"
# -> gzip                     200  200   yes  99   -
# ->   ETag of that 200: W/"6b0e7e80-61"
# -> == 3. If-Modified-Since (GET)
# -> IMS: LM                  304  304   yes  0    http ims:1796112000 lm:1796112000
# -> IMS: LM-1s               200  200   yes  97   http ims:1796111999 lm:1796112000
# -> IMS: LM+1s               304  200   NO   97   http ims:1796112001 lm:1796112000
# -> IMS: LM+1s, before       304  304   yes  0    http ims:1796112001 lm:1796112000
# -> IMS: LM-1s, before       200  200   yes  97   http ims:1796111999 lm:1796112000
# -> IMS: LM, off             304  200   NO   97   -
# -> IMS: yesterday           200  200   yes  97   http ims:-1 lm:1796112000
# -> INM: other + IMS: LM     200  200   yes  97   http ims:1796112000 lm:1796112000;http im:""6b0e7e80-60"" etag:"6b0e7e80-61"
# -> == 4. If-Match, If-Unmodified-Since (GET)
# -> IM: E                    200  200   yes  97   http im:""6b0e7e80-61"" etag:"6b0e7e80-61"
# -> IM: other                412  412   yes  173  http im:""6b0e7e80-60"" etag:"6b0e7e80-61"
# -> IM: W/E                  412  412   yes  173  http im:"W/"6b0e7e80-61"" etag:"6b0e7e80-61"
# -> IM: *                    200  200   yes  97   -
# -> IUS: LM-1s               412  412   yes  173  http iums:1796111999 lm:1796112000
# -> IUS: LM                  200  200   yes  97   http iums:1796112000 lm:1796112000
# -> IUS: LM+1s               200  200   yes  97   http iums:1796112001 lm:1796112000
# -> IUS: yesterday           200  412   NO   173  http iums:-1 lm:1796112000
# -> IM: E + IUS: LM-1s       200  412   NO   173  http iums:1796111999 lm:1796112000
# -> == 4b. If-Match through a proxy, upstream ETag W/"v1" (GET)
# -> cache miss, IM: W/"v1"   412  200   NO   20   http im:"W/"v1"" etag:W/"v1"
# ->   upstream: no If-Match, status 200, no http im line
# -> cache hit, IM: W/"v1"    412  200   NO   20   http im:"W/"v1"" etag:W/"v1"
# ->   upstream: no request
# -> cache hit, IM: "v1"      412  412   yes  173  http im:""v1"" etag:W/"v1"
# ->   upstream: no request
# -> no cache, IM: W/"v1"     412  412   yes  173  -
# ->   upstream: If-Match: W/"v1", status 412, no http im line
# -> no cache, IM: "v1"       412  412   yes  173  -
# ->   upstream: If-Match: "v1", status 412, no http im line
# -> == 5. Two preconditions (GET)
# -> IM: other + INM: E       412  412   yes  173  http im:""6b0e7e80-60"" etag:"6b0e7e80-61"
# -> IM: E + INM: E           304  304   yes  0    http im:""6b0e7e80-61"" etag:"6b0e7e80-61";http im:""6b0e7e80-61"" etag:"6b0e7e80-61"
# -> IUS: LM-1s + INM: E      412  412   yes  173  http iums:1796111999 lm:1796112000
# -> INM: E + IMS: LM-1s      304  200   NO   97   http ims:1796111999 lm:1796112000
# -> IM: * on a missing page  404  404   yes  153  -
```

</details>

**Phần đầu của 304.** Response 304 giữ `Server`, `Date`, `Last-Modified`, `Connection` và `ETag`. Nó bỏ `Content-Type`, `Content-Length` và `Accept-Ranges` ([ngx_http_not_modified_filter_module.c dòng 94-98](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L94-L98)), và cả `Content-Encoding` nếu có ([dòng 100-103](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L100-L103)). Header filter chính đặt cờ chỉ gửi header cho 304 ([ngx_http_header_filter_module.c dòng 244-250](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L244-L250)), nên cột `body` của mọi hàng 304 là 0. Điều này khớp [RFC 9110 mục 15.4.5](https://www.rfc-editor.org/rfc/rfc9110#section-15.4.5). Response 304 phải mang các field trong danh sách của RFC, như `Date` và `ETag`, mà response 200 cho cùng request sẽ có. Nó không nên mang metadata khác, và "is terminated by the end of the header section".

**Cách đọc cột log.** Dòng `http im:` in giá trị field và ETag hiện tại, cho cả If-Match lẫn If-None-Match ([ngx_http_not_modified_filter_module.c dòng 190-191](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L190-L191)). Dòng log đặt giá trị field trong một cặp nháy nữa, nên ETag `"6b0e7e80-61"` hiện thành `""6b0e7e80-61""`. Dòng `http ims:` và `http iums:` in ngày của field và Last-Modified, tính bằng giây từ 1970 ([dòng 154-155](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L154-L155), [dòng 124-125](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L124-L125)). 1796112000 là LM, 1796111999 là LM-1s, 1796112001 là LM+1s, còn -1 là ngày không đọc được. Hàng không có dòng log là hàng mà nginx quyết định trước khi so.

**Thứ tự của nginx.** Toàn bộ việc đánh giá nằm trong filter not-modified ([ngx_http_not_modified_filter_module.c dòng 54-109](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L54-L109)). Filter này chỉ xét response 200 của request chính (dòng 57-62). Sau đó IUS sai thì trả 412 (dòng 64-69), rồi IM sai thì trả 412 (dòng 71-76). Nếu có IMS hoặc INM, IMS nói đã đổi thì response đi tiếp (dòng 80-84), INM không khớp cũng vậy (dòng 86-90), còn lại là 304 (dòng 92-105). Hình ở trên vẽ đúng các bước này.

Các hàng khớp RFC cho thấy hai hàm so sánh. `INM: W/E` nhận 304, vì với If-None-Match, nginx bỏ tiền tố `W/` ở cả hai phía trước khi so ([dòng 193-213](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L193-L213)). `IM: W/E` nhận 412, vì với If-Match nó không bỏ `W/`, nên `W/"6b0e7e80-61"` không bao giờ bằng `"6b0e7e80-61"`. Giá trị `*` khớp ngay mà không so ([dòng 180-182](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L180-L182)), và danh sách `other, E` khớp ở phần tử thứ hai ([dòng 240-252](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L240-L252)). Hàng `IM: * on a missing page` nhận 404 vì filter chỉ xét response 200, đúng quy tắc của RFC 9110 mục 13.2.1.

Tám hàng `NO` là những chỗ nginx khác RFC:

<div align="center">

| Hàng | RFC | nginx | Vì sao |
|:---|:---:|:---:|:---|
| `INM: other + INM: E` | 304 | 400 | nginx không nhận hai dòng của field điều kiện ([ngx_http_request.c dòng 1836-1857](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1836-L1857)); RFC 9110 mục 5.3 cho gộp thành `other, E` (mục 3.2) |
| `IMS: LM+1s` | 304 | 200 | Với `exact` mặc định, mọi ngày khác LM đều là đã đổi ([ngx_http_not_modified_filter_module.c dòng 161-165](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L161-L165)); RFC dùng "earlier or equal", và việc đánh giá IMS chỉ là SHOULD |
| `IMS: LM, off` | 304 | 200 | `off` bỏ qua IMS ([ngx_http_not_modified_filter_module.c dòng 147-149](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L147-L149)), được phép vì đây là SHOULD |
| `IUS: yesterday` | 200 | 412 | Ngày sai thành -1, nhỏ hơn LM, nên sai ([ngx_http_not_modified_filter_module.c dòng 127-131](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L127-L131)); RFC 9110 mục 13.1.4 bắt bỏ qua ngày sai |
| `IM: E + IUS: LM-1s` | 200 | 412 | nginx xét IUS trước và dừng ở đó; RFC bắt bỏ qua IUS khi có If-Match |
| `cache miss, IM: W/"v1"` | 412 | 200 | Với `proxy_cache`, front server tự xét If-Match và so từng byte, coi `W/` là hai byte của tag ([ngx_http_not_modified_filter_module.c dòng 215-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L215-L219)); RFC dùng so sánh mạnh, mà tag yếu không bao giờ khớp mạnh |
| `cache hit, IM: W/"v1"` | 412 | 200 | Như hàng trên, với response lấy từ cache |
| `INM: E + IMS: LM-1s` | 304 | 200 | nginx cho qua ngay khi IMS nói đã đổi; RFC bắt bỏ qua IMS khi có If-None-Match |

</div>

Với ETag của chính nginx, hai hàng `IM: E + IUS: LM-1s` và `INM: E + IMS: LM-1s` hiếm gặp, vì ETag chứa mtime nên ETag và Last-Modified thường đổi cùng nhau. Chúng thành chuyện thường khi ETag là hash nội dung, như ở mục 7.3, và file được lưu lại với cùng byte. Khi đó Last-Modified đổi còn ETag giữ nguyên, và nginx trả 200 với toàn bộ content cho một cache lẽ ra chỉ cần 304.

**Nhóm 4b, If-Match qua proxy.** Theo [RFC 9110 mục 13.1.1](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.1), origin server "MUST use the strong comparison function" cho If-Match. Theo bảng ở mục 7.1, tag yếu không bao giờ khớp mạnh. Vì vậy một representation chỉ có ETag yếu không qua được If-Match nào trừ `*`, và cột `rfc` là 412 ở cả năm hàng. Output cho thấy ba cách nginx xử lý:

- **Có cache, front server tự so.** Khi location có cache, nginx đánh dấu response là cache được ([ngx_http_upstream.c dòng 902](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L902)), và nhờ đó filter not-modified xét nó ([dòng 3193](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L3193)). Hàng `cache miss` có dòng `http im:` trong log của front server, còn server thứ hai không nhận If-Match. Với If-Match, filter gọi hàm so với `weak = 0` ([ngx_http_not_modified_filter_module.c dòng 71-76](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L71-L76)). Hàm chỉ bỏ `W/` khi `weak` bật ([dòng 193-213](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L193-L213)), rồi so từng byte ([dòng 215-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L215-L219)). Vì vậy 6 byte `W/"v1"` bằng chính nó, và request nhận 200 cùng 20 byte của server thứ hai. Cache hit đi qua cùng hàm ([ngx_http_upstream.c dòng 1119](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L1119)), nên cũng nhận 200. `"v1"` dài 4 byte, ngắn hơn `W/"v1"`, nên nhận 412.
- **Cache bỏ If-Match khỏi request gửi lên.** Với cache, proxy dựng request gửi lên từ một danh sách field riêng ([ngx_http_proxy_module.c dòng 1198](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L1198)). Danh sách đó đặt `If-Match` thành rỗng, tức xóa field ([dòng 775-789](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L775-L789)). [RFC 9111 mục 4.3.2](https://www.rfc-editor.org/rfc/rfc9111#section-4.3.2) viết "A cache MUST NOT evaluate conditional header fields that only apply to an origin server", và nói rõ If-Match "not applicable to a cache". nginx với `proxy_cache` tự xét field này rồi bỏ nó, nên server phía sau không bao giờ thấy điều kiện.
- **Không cache, server thứ hai trả 412 mà không so.** Front server bỏ qua điều kiện, vì dòng 3193 ở trên tắt filter not-modified cho response không cache được. Nó chuyển If-Match nguyên vẹn, vì danh sách field thường không nhắc tới field này ([ngx_http_proxy_module.c dòng 747-757](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L747-L757)). Ở server thứ hai, filter not-modified chạy trước filter headers, nơi `add_header` đặt ETag (thứ tự filter ở mục 2.3, bước 5; [auto/modules dòng 172-175](https://github.com/nginx/nginx/blob/release-1.30.9/auto/modules#L172-L175)). Lúc so, response chưa có ETag, nên mọi giá trị trừ `*` đều sai ngay ([ngx_http_not_modified_filter_module.c dòng 184-186](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_not_modified_filter_module.c#L184-L186)), trước cả dòng `http im:`. Status khớp RFC chỉ vì tag yếu không bao giờ qua được so sánh mạnh. 173 byte là trang lỗi 412 của server thứ hai, được chuyển nguyên.

**Hàng gzip.** Request `gzip, INM: W/E` nhận 304 đúng, nhưng 304 đó mang ETag mạnh `"6b0e7e80-61"`. Response 200 cho cùng request mang `W/"6b0e7e80-61"`. Theo thứ tự filter ở mục 2.3, bước 5, filter not-modified chạy trước filter gzip, nên so với tag mạnh. Filter gzip bỏ qua mọi status trừ 200, 403 và 404 ([ngx_http_gzip_filter_module.c dòng 229-240](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L229-L240)), nên không bao giờ đổi tag của 304 thành yếu. Status đúng vì so sánh yếu khớp cả hai dạng. Nhưng RFC 9110 mục 15.4.5 muốn 304 mang ETag "that would have been sent in a 200 (OK) response to the same request", tức tag yếu.

### 7.3. Tránh mất cập nhật

Mất cập nhật xảy ra khi hai client cùng đọc một tài nguyên, cùng sửa, rồi cùng ghi. Bản ghi sau đè bản ghi trước mà không ai biết. `If-Match` chặn điều đó: client gửi kèm ETag của bản nó đã đọc, và server chỉ ghi khi ETag đó còn là ETag hiện tại. RFC 9110 mục 13.1.1 viết origin server "MUST evaluate the If-Match condition per Section 13.2 prior to performing the method". Nếu điều kiện sai, server "MUST NOT perform the requested method". `If-None-Match: *` là dạng ngược lại, chỉ cho tạo mới. RFC 9110 mục 13.1.2 viết nó dùng "to prevent an unsafe request method (e.g., PUT) from inadvertently modifying an existing representation".

Lab dưới đây cho hai người cùng sửa bản kế hoạch họp của nhóm trên web server. Cả hai đọc bản kế hoạch và ETag của nó, cùng thêm một dòng, rồi cùng lưu bằng PUT kèm `If-Match` với ETag đã đọc. Các bước chạy hai lần. Lần đầu với nginx và module WebDAV trên port 80. Lần sau với một origin server nhỏ viết bằng Python trên port 8080, làm đúng các bước của RFC 9110 mục 13.2.2.

Origin server Python là chương trình thứ nhất dưới đây. Hàm đánh giá của nó đi theo từng bước của RFC, dùng so sánh mạnh cho If-Match và so sánh yếu cho If-None-Match. ETag của nó là 16 chữ số hex đầu của SHA-256 nội dung file, nên đổi theo mọi thay đổi của byte, kể cả trường hợp ở mục 7.1. Server không hỗ trợ `Range`, nên bỏ qua `If-Range` theo RFC 9110 mục 13.1.5. Nó xử lý từng request một, nên phần kiểm tra và phần ghi của một PUT không xen với PUT khác. Mỗi quyết định được ghi thành một dòng. Script thứ hai chạy hai biên tập viên, rồi gửi một PUT chỉ-tạo-mới kèm `If-None-Match: *`. Cuối cùng nó hỏi origin server bốn cặp field mà nginx trả khác RFC ở mục 7.2.

<details>
<summary>Code (cond_origin.py)</summary>

```python
#!/usr/bin/env python3
# A small origin server that evaluates the preconditions of RFC 9110
# section 13 in the order of section 13.2.2, for GET, HEAD and PUT on the
# files of one directory. The ETag is strong: the first 16 hex digits of the
# SHA-256 of the file's bytes, so it changes with every change of the bytes,
# even two saves in one second with the same size. Last-Modified is the
# file's mtime in whole seconds. Range is not supported, so If-Range is
# ignored (section 13.1.5). The server handles one request at a time, so a
# precondition and the write it guards cannot interleave with another PUT;
# a threaded server would need one lock around both. Each decision goes to
# stderr as one line.
#   python3 cond_origin.py DIR PORT
import calendar
import email.utils
import hashlib
import http.server
import os
import re
import sys
import time

root = sys.argv[1]
port = int(sys.argv[2])


def current(path):                            # (etag, mtime) of the file, or None if there is none
    try:
        with open(path, 'rb') as f:
            data = f.read()
        mtime = int(os.stat(path).st_mtime)
    except FileNotFoundError:
        return None
    return '"%s"' % hashlib.sha256(data).hexdigest()[:16], mtime


def parse_date(value):                        # HTTP-date (section 5.6.7) to seconds, or None if invalid
    for fmt in ('%a, %d %b %Y %H:%M:%S GMT',  # IMF-fixdate
                '%A, %d-%b-%y %H:%M:%S GMT',  # obsolete RFC 850 format
                '%a %b %d %H:%M:%S %Y'):      # obsolete asctime format
        try:
            return calendar.timegm(time.strptime(value, fmt))
        except ValueError:
            pass
    return None


def tags(value):                              # entity tags of a field value: [(weak, opaque-tag)]
    return [(w == 'W/', '"%s"' % t) for w, t in re.findall(r'(W/)?"([^"]*)"', value)]


def strong_match(value, etag):                # If-Match: "*" or a tag equal by strong comparison
    if value.strip() == '*':
        return True
    return any(not weak and t == etag for weak, t in tags(value))


def weak_match(value, etag):                  # If-None-Match: "*" or a tag equal by weak comparison
    if value.strip() == '*':
        return True
    return any(t == etag for weak, t in tags(value))


def evaluate(method, h, cur):                 # section 13.2.2: (status or None to go on, reason)
    etag = cur[0] if cur else None
    mtime = cur[1] if cur else None
    im = h.get('If-Match')
    ius = h.get('If-Unmodified-Since')
    inm = h.get('If-None-Match')
    ims = h.get('If-Modified-Since')
    if im is not None:                        # step 1
        if cur is None or not strong_match(im, etag):
            return 412, 'step 1: If-Match false'
    elif ius is not None and cur is not None:  # step 2; an invalid date is ignored (13.1.4)
        t = parse_date(ius)
        if t is not None and mtime > t:
            return 412, 'step 2: If-Unmodified-Since false'
    if inm is not None:                       # step 3
        if cur is not None and weak_match(inm, etag):
            if method in ('GET', 'HEAD'):
                return 304, 'step 3: If-None-Match false'
            return 412, 'step 3: If-None-Match false'
    elif ims is not None and method in ('GET', 'HEAD'):  # step 4; invalid date ignored (13.1.3)
        t = parse_date(ims)
        if t is not None and mtime <= t:
            return 304, 'step 4: If-Modified-Since false'
    return None, 'step 6: perform %s' % method


class handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def answer(self, status, cur, body=b''):
        self.send_response(status)
        if cur:
            self.send_header('ETag', cur[0])
            self.send_header('Last-Modified', email.utils.formatdate(cur[1], usegmt=True))
        if status not in (204, 304):
            self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def decide(self):                         # common start: the file, then the preconditions
        path = os.path.join(root, self.path.lstrip('/'))
        cur = current(path)
        if cur is None and self.command != 'PUT':
            print('%s %s: 404, no file, preconditions ignored (13.2.1)' % (self.command, self.path),
                  file=sys.stderr)
            self.answer(404, None)
            return None, None
        status, reason = evaluate(self.command, self.headers, cur)
        print('%s %s: %s -> %s' % (self.command, self.path, reason, status or 'go on'), file=sys.stderr)
        if status is not None:
            self.answer(status, cur)
            return None, None
        return path, cur

    def do_GET(self):
        path, cur = self.decide()
        if path:
            with open(path, 'rb') as f:
                self.answer(200, cur, f.read())

    do_HEAD = do_GET

    def do_PUT(self):                         # the body is read first, but written only if allowed
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        path, cur = self.decide()
        if path:
            with open(path + '.tmp', 'wb') as f:
                f.write(body)
            os.replace(path + '.tmp', path)   # readers see the old or the new bytes, never a mix
            self.answer(204 if cur else 201, current(path))

    def log_message(self, fmt, *args):        # no access log; the decision lines are enough
        pass


http.server.HTTPServer(('', port), handler).serve_forever()
```

</details>

<details>
<summary>Code (cond_put.sh)</summary>

```bash
#!/bin/bash
# The lost update of RFC 9110 section 13.1.1, with two editors of the team's
# meeting plan /docs/plan.txt on the web server. Both read the plan and its
# ETag, both change it, both save it with PUT and If-Match: <that ETag>.
# The same steps run twice: against nginx with WebDAV PUT (port 80), then
# against cond_origin.py (port 8080), which evaluates the preconditions of
# section 13.2.2. Then each server gets a create-only PUT (If-None-Match: *)
# for the existing plan and, on the origin, for a new file; last, the origin
# answers the GET pairs on which nginx departs from section 13. Each step
# prints the status and the ETag in the response; the plan is printed after
# the two saves. Needs no root:
#   unshare --user --map-root-user --net --mount bash cond_put.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C TZ=UTC
mkdir -p /run/www/docs /run/origin/docs
WEB_LOG=debug web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /docs/ { dav_methods PUT; }
}
EOF
ip netns exec web python3 cond_origin.py /run/origin 8080 2> /run/origin.log &
origin=$!
until ip netns exec web ss -Htln 'sport = :8080' | grep -q LISTEN; do sleep 0.05; done

etag() {                                      # the ETag of the last response, or -
    local v
    v=$(grep -i '^ETag:' /run/head | cut -d' ' -f2 | tr -d '\r')
    echo "${v:--}"
}
req() {                                       # req WHO URL [CURL_ARGS]: one request, one line
    local who=$1 url=$2 code
    shift 2
    code=$(ip netns exec laptop curl -s -o /run/body -D /run/head -w '%{http_code}' "$@" $url)
    echo "  $who -> $code, ETag $(etag)"
}
put() {                                       # put WHO URL TEXT [CURL_ARGS]: PUT of TEXT
    local who=$1 url=$2 text=$3
    shift 3
    req "$who" $url -X PUT -H 'Content-Type: text/plain' --data-binary "$text" "$@"
}
editors() {                                   # editors BASE_URL: the two editors and the create-only PUT
    local plan=$1/docs/plan.txt e0
    put 'seed PUT' $plan $'Agenda\n1. budget\n'
    req 'editor 1 GET' $plan
    e0=$(etag)
    req 'editor 2 GET' $plan
    put "editor 1 PUT, If-Match: $e0" $plan $'Agenda\n1. budget\n2. hiring\n' -H "If-Match: $e0"
    put "editor 2 PUT, If-Match: $e0" $plan $'Agenda\n1. budget\n2. office move\n' -H "If-Match: $e0"
    req 'GET' $plan
    sed 's/^/    | /' /run/body
    put 'create-only PUT, If-None-Match: *' $plan $'Agenda\n' -H 'If-None-Match: *'
}

echo '== nginx, dav_methods PUT'
editors http://www.example.net
echo "  nginx debug log: $(grep -c 'http put filename' /run/nginx/error.log) PUTs written," \
    "$(grep -c -E 'http (im|ims|iums):' /run/nginx/error.log) precondition checks"
echo '== cond_origin.py'
editors http://www.example.net:8080
put 'create-only PUT, If-None-Match: *' http://www.example.net:8080/docs/minutes.txt $'Minutes\n' \
    -H 'If-None-Match: *'
echo "  sha256 of the seed text:          $(printf 'Agenda\n1. budget\n' | sha256sum | cut -c1-16)"
echo "  sha256 of the plan on the origin: $(sha256sum /run/origin/docs/plan.txt | cut -c1-16)"
echo '== cond_origin.py, GET pairs on which nginx departs from RFC 9110'
touch -d '2026-12-01 08:00:00 UTC' /run/origin/docs/plan.txt
plan=http://www.example.net:8080/docs/plan.txt
req 'GET' $plan
e=$(etag)
lm_1='Tue, 01 Dec 2026 07:59:59 GMT'
req 'IMS: LM+1s' $plan -H 'If-Modified-Since: Tue, 01 Dec 2026 08:00:01 GMT'
req 'IUS: yesterday' $plan -H 'If-Unmodified-Since: yesterday'
req 'IM: E + IUS: LM-1s' $plan -H "If-Match: $e" -H "If-Unmodified-Since: $lm_1"
req 'INM: E + IMS: LM-1s' $plan -H "If-None-Match: $e" -H "If-Modified-Since: $lm_1"
kill $origin
wait $origin || true
echo '== decisions of cond_origin.py'
sed 's/^/  /' /run/origin.log
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cond_put.sh
# -> == nginx, dav_methods PUT
# ->   seed PUT -> 201, ETag -
# ->   editor 1 GET -> 200, ETag "6b298211-11"
# ->   editor 2 GET -> 200, ETag "6b298211-11"
# ->   editor 1 PUT, If-Match: "6b298211-11" -> 204, ETag -
# ->   editor 2 PUT, If-Match: "6b298211-11" -> 204, ETag -
# ->   GET -> 200, ETag "6b298212-20"
# ->     | Agenda
# ->     | 1. budget
# ->     | 2. office move
# ->   create-only PUT, If-None-Match: * -> 204, ETag -
# ->   nginx debug log: 4 PUTs written, 0 precondition checks
# -> == cond_origin.py
# ->   seed PUT -> 201, ETag "7accf52a8ce6c65a"
# ->   editor 1 GET -> 200, ETag "7accf52a8ce6c65a"
# ->   editor 2 GET -> 200, ETag "7accf52a8ce6c65a"
# ->   editor 1 PUT, If-Match: "7accf52a8ce6c65a" -> 204, ETag "8d58863bfeed70c6"
# ->   editor 2 PUT, If-Match: "7accf52a8ce6c65a" -> 412, ETag "8d58863bfeed70c6"
# ->   GET -> 200, ETag "8d58863bfeed70c6"
# ->     | Agenda
# ->     | 1. budget
# ->     | 2. hiring
# ->   create-only PUT, If-None-Match: * -> 412, ETag "8d58863bfeed70c6"
# ->   create-only PUT, If-None-Match: * -> 201, ETag "d3861f81752d08ff"
# ->   sha256 of the seed text:          7accf52a8ce6c65a
# ->   sha256 of the plan on the origin: 8d58863bfeed70c6
# -> == cond_origin.py, GET pairs on which nginx departs from RFC 9110
# ->   GET -> 200, ETag "8d58863bfeed70c6"
# ->   IMS: LM+1s -> 304, ETag "8d58863bfeed70c6"
# ->   IUS: yesterday -> 200, ETag "8d58863bfeed70c6"
# ->   IM: E + IUS: LM-1s -> 200, ETag "8d58863bfeed70c6"
# ->   INM: E + IMS: LM-1s -> 304, ETag "8d58863bfeed70c6"
# -> == decisions of cond_origin.py
# ->   PUT /docs/plan.txt: step 6: perform PUT -> go on
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   PUT /docs/plan.txt: step 6: perform PUT -> go on
# ->   PUT /docs/plan.txt: step 1: If-Match false -> 412
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   PUT /docs/plan.txt: step 3: If-None-Match false -> 412
# ->   PUT /docs/minutes.txt: step 6: perform PUT -> go on
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   GET /docs/plan.txt: step 4: If-Modified-Since false -> 304
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   GET /docs/plan.txt: step 6: perform GET -> go on
# ->   GET /docs/plan.txt: step 3: If-None-Match false -> 304
```

</details>

**nginx làm mất bản sửa thứ nhất.** Cả hai PUT nhận 204. GET sau đó chỉ còn dòng `2. office move` của người thứ hai, và kích thước 0x20 = 32 byte là đúng bản của người đó. Dòng `2. hiring` của người thứ nhất mất. PUT chỉ-tạo-mới cũng ghi đè bản kế hoạch đang có. Dòng log cuối cho thấy lý do: bốn PUT được ghi, không một lần so điều kiện nào. Module dav không đọc bốn field điều kiện ([ngx_http_dav_module.c dòng 206-299](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L206-L299)). Filter not-modified thì có đọc, nhưng trả về ngay vì status là 201 hay 204, không phải 200. Kể cả với 200 cũng đã muộn: filter chạy lúc gửi header ([dòng 299](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L299)), sau khi file đã được thay ([dòng 282](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_dav_module.c#L282)). RFC 9110 mục 13.2.1 lại muốn điều kiện được xét trước khi thực hiện phương thức.

Tám chữ số hex đầu của ETag nginx là giây mà nginx ghi file, nên chúng đổi giữa các lần chạy. Phần sau dấu gạch là kích thước: 0x11 = 17 byte của bản đầu, 0x20 = 32 byte của bản cuối, theo lệnh đổi hệ dưới đây. nginx không gửi ETag trong response cho PUT. RFC 9110 mục 9.3.4 cho phép điều đó, nhưng mỗi người phải GET lại để biết tag mới.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(0x11, 0x20)'
# -> 17 32
```

</details>

**Origin server giữ được cả hai.** PUT đầu tiên, tạo bản kế hoạch ban đầu (seed), nhận 201 kèm ETag, giá trị mà RFC 9110 mục 8.8 nói "can be used as a validator in later conditional requests to prevent the "lost update" problem". Người thứ nhất qua bước 1, được ghi, và nhận tag mới `"8d58863bfeed70c6"`. Người thứ hai trượt bước 1 và nhận 412 kèm tag hiện tại. Người đó biết bản kế hoạch đã đổi, có thể GET lại để gộp, và dòng `2. hiring` còn nguyên. Hai dòng `sha256` tính lại hai tag từ nội dung. PUT chỉ-tạo-mới nhận 412 với bản kế hoạch đang có (bước 3), và 201 với file `minutes.txt` chưa có.

Bốn cặp field ở cuối nhận 304, 200, 200 và 304, đúng cột `rfc` của mục 7.2. nginx trả 200, 412, 412 và 200 cho cùng bốn cặp. Mười ba dòng quyết định ứng với mười ba request theo thứ tự, mỗi dòng ghi bước của RFC 9110 mục 13.2.2 đã quyết định.

Origin server này an toàn vì xử lý từng request một. Một server nhiều luồng cần một khóa bao cả bước kiểm tra lẫn bước ghi.

## 8. Request theo khoảng

Request theo khoảng (range request) xin một hay nhiều đoạn của representation thay vì cả representation ([RFC 9110 mục 14](https://www.rfc-editor.org/rfc/rfc9110#section-14)). Nó giúp tải tiếp một file bị đứt giữa chừng, hay chỉ đọc một đoạn của file lớn. RFC gọi đây là tính năng "OPTIONAL": server không hỗ trợ thì cứ trả lời như một GET thường. Response một phần có mã riêng, 206 Partial Content. Nhờ vậy một cache chưa hỗ trợ request theo khoảng sẽ không nhầm nó với response đầy đủ.

### 8.1. Range và response 206

Field `Range` của request gồm tên đơn vị, dấu `=` và một danh sách khoảng ([RFC 9110 mục 14.1](https://www.rfc-editor.org/rfc/rfc9110#section-14.1)). Đơn vị được dùng rộng rãi là `bytes`, và tên đơn vị không phân biệt hoa thường. Với một file 10000 byte, các dạng khoảng có nghĩa như sau:

<div align="center">

| Dạng | Ví dụ | Nghĩa |
|:---|:---|:---|
| int-range | `bytes=0-99` | Byte 0 tới byte 99, tính cả hai đầu: 100 byte |
| int-range không có vị trí cuối (last-pos) | `bytes=9900-` | Từ byte 9900 tới hết |
| suffix-range | `bytes=-100` | 100 byte cuối, tức byte 9900 tới 9999 |
| Nhiều khoảng | `bytes=0-9,20-29` | Hai đoạn, trả trong một body multipart |

</div>

[RFC 9110 mục 14.1.2](https://www.rfc-editor.org/rfc/rfc9110#section-14.1.2) đặt các quy tắc tính cho `bytes`:

- **Vị trí tính từ 0 và tính cả hai đầu.** RFC viết "the byte positions specified are inclusive".
- **Vị trí cuối thiếu, hoặc lớn hơn hay bằng độ dài, thì lấy tới hết.** Server thay vị trí cuối bằng độ dài trừ 1.
- **Suffix dài hơn representation thì lấy cả representation.**
- **Khoảng tính trên byte đã mã hóa.** Khi representation có content coding, như gzip ở mục 6, khoảng được tính trên byte đã nén, không phải byte sau khi giải nén.
- **Satisfiable.** Với GET, một khoảng đáp ứng được (satisfiable) khi vị trí đầu (first-pos) nhỏ hơn độ dài, hoặc khi nó là suffix có độ dài khác 0. Cả danh sách là satisfiable khi có ít nhất một khoảng như vậy ([RFC 9110 mục 14.1.1](https://www.rfc-editor.org/rfc/rfc9110#section-14.1.1)).

Một int-range có vị trí cuối nhỏ hơn vị trí đầu, như `5-2`, là không hợp lệ (RFC 9110 mục 14.1.1).

Server có nhiều quyền với `Range` ([RFC 9110 mục 14.2](https://www.rfc-editor.org/rfc/rfc9110#section-14.2)). Nó "MAY ignore the Range header field". Nó phải bỏ qua `Range` với phương thức chưa có định nghĩa cho khoảng, và "GET is the only method for which range handling is defined". Origin server phải bỏ qua đơn vị nó không hiểu. Server được bỏ qua hay từ chối danh sách không hợp lệ, danh sách có hơn hai khoảng chồng nhau, hay nhiều khoảng nhỏ không theo thứ tự tăng. Đó là dấu hiệu của client hỏng, hoặc của tấn công từ chối dịch vụ ([RFC 9110 mục 17.15](https://www.rfc-editor.org/rfc/rfc9110#section-17.15)). `Range` được xét sau các điều kiện của mục 7, và chỉ khi request, nếu không có `Range`, sẽ nhận 200. Vì vậy một GET có điều kiện ra 304 thì bỏ qua `Range`.

Ba loại response trả lời `Range`:

- **206 một đoạn** phải có `Content-Range` dạng `bytes 0-99/10000`: đoạn được gửi và độ dài đầy đủ ([RFC 9110 mục 15.3.7.1](https://www.rfc-editor.org/rfc/rfc9110#section-15.3.7.1)).
- **206 nhiều đoạn** phải có content kiểu `multipart/byteranges`, với tham số `boundary` trong `Content-Type` ([RFC 9110 mục 15.3.7.2](https://www.rfc-editor.org/rfc/rfc9110#section-15.3.7.2)). Phần đầu của response không được có `Content-Range`. Mỗi phần của body phải có `Content-Range` riêng, và nên có `Content-Type` mà response 200 sẽ có.
- **416 Range Not Satisfiable** khi không khoảng nào đáp ứng được. Response này nên có `Content-Range: bytes */10000` để báo độ dài hiện tại ([RFC 9110 mục 15.5.17](https://www.rfc-editor.org/rfc/rfc9110#section-15.5.17)).

Server báo nó nhận `Range` bằng `Accept-Ranges: bytes` ([RFC 9110 mục 14.3](https://www.rfc-editor.org/rfc/rfc9110#section-14.3)). Field này chỉ là lời khuyên. Client được gửi `Range` dù chưa thấy nó, và "MUST NOT assume" rằng các request sau sẽ nhận response một phần.

Lab dưới đây cho nginx phục vụ `/data.txt`, 1000 dòng 10 byte, tổng 10000 byte. Mỗi dòng là vị trí byte đầu của chính nó, viết đủ 9 chữ số. Dòng `000000020\n` bắt đầu ở byte 20, nên người đọc kiểm được mọi đoạn bằng mắt. Chương trình Python thứ nhất kiểm một response so với file trên server. Nó in một dòng cho biết body chứa gì, và mọi byte có đúng với file ở vị trí mà response nêu không. Với body multipart, nó tách các phần theo ngữ pháp của RFC 2046, lấy boundary từ `Content-Type`. Nó cũng tính lại độ dài body từ header của các phần và các số trong `Content-Range`. Với cờ `--table`, nó in từng trường của body kèm offset và độ dài.

Script thứ hai tạo file dữ liệu và một file thứ hai 500 byte, `/collide.txt`, chứa sẵn boundary mà nginx sẽ dùng. Sau đó nó gửi mỗi giá trị `Range` một GET, và in status cùng các field liên quan.

<details>
<summary>Code (range_parts.py)</summary>

```python
#!/usr/bin/env python3
# Check one response to a range request against the file on the server.
# HEAD is the response head as curl -D wrote it, BODY the body curl saved,
# FILE the file the server sends. Prints one line: what the body holds and
# whether every byte equals the file at the offsets the response names.
# A multipart/byteranges body is split with the RFC 2046 section 5.1.1
# grammar (boundary taken from Content-Type), and its length is rebuilt
# from the part headers and the ranges. With --table it also prints the
# multipart body field by field.
#   python3 range_parts.py HEAD BODY FILE [--table]
import re
import sys


def read_head(path):
    lines = open(path, 'rb').read().decode('latin-1').split('\r\n')
    status = int(lines[0].split()[1])
    fields = {}
    for line in lines[1:]:
        if ':' in line:
            name, value = line.split(':', 1)
            fields[name.strip().lower()] = value.strip()
    return status, fields


def parse_range(value):
    m = re.fullmatch(r'bytes (\d+)-(\d+)/(\d+)', value)
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def show(data):
    text = data.decode('latin-1')
    return text.replace('\r', '\\r').replace('\n', '\\n')


def split_parts(body, boundary):
    # Returns rows (offset, length, bytes, meaning) and parts (headers, data)
    dash = b'--' + boundary
    rows = []
    parts = []
    pos = body.index(dash)
    if pos > 0:
        rows.append((0, pos, body[:pos], 'preamble CRLF (RFC 9110 14.6 note 1)'))
    while True:
        line_end = body.index(b'\r\n', pos) + 2
        line = body[pos:line_end]
        if line.rstrip(b' \t\r\n') == dash + b'--':
            rows.append((pos, len(line), line, 'close-delimiter + CRLF'))
            pos = line_end
            break
        rows.append((pos, len(line), line, 'dash-boundary + CRLF'))
        head_end = body.index(b'\r\n\r\n', line_end)
        headers = body[line_end:head_end].split(b'\r\n')
        off = line_end
        for h in headers:
            rows.append((off, len(h) + 2, h + b'\r\n', 'part header field'))
            off += len(h) + 2
        rows.append((off, 2, b'\r\n', 'empty line: end of part headers'))
        data_start = off + 2
        next_delim = body.index(b'\r\n' + dash, data_start)
        data = body[data_start:next_delim]
        rows.append((data_start, len(data), data, 'part data'))
        rows.append((next_delim, 2, b'\r\n', 'CRLF that starts the next delimiter'))
        parts.append((headers, data))
        pos = next_delim + 2
    if pos < len(body):
        rows.append((pos, len(body) - pos, body[pos:], 'epilogue'))
    return rows, parts


def main():
    head_path, body_path, file_path = sys.argv[1:4]
    table = '--table' in sys.argv[4:]
    status, fields = read_head(head_path)
    body = open(body_path, 'rb').read()
    whole = open(file_path, 'rb').read()
    ctype = fields.get('content-type', '')
    if status == 200:
        print(f'  body {len(body)} bytes, equal to the whole file: {body == whole}')
        return
    if status != 206:
        print(f'  body {len(body)} bytes (error page, not file data)')
        return
    if not ctype.startswith('multipart/byteranges'):
        first, last, total = parse_range(fields['content-range'])
        ok = body == whole[first:last + 1] and total == len(whole)
        print(f'  body {len(body)} bytes = file[{first}..{last}]: {ok}, starts "{show(body[:10])}" ends "{show(body[-10:])}"')
        return
    boundary = re.search(r'boundary=([^;\s]+)', ctype).group(1).encode()
    rows, parts = split_parts(body, boundary)
    checks = []
    expect = 0
    for headers, data in parts:
        values = dict(h.decode().split(': ', 1) for h in headers)
        first, last, total = parse_range(values['Content-Range'])
        if data == whole[first:last + 1]:
            checks.append(f'{first}-{last} True')
        else:
            checks.append(f'{first}-{last} False ({len(data)} of {last - first + 1} bytes)')
        expect += len(b'\r\n--' + boundary + b'\r\n')
        expect += sum(len(h) + 2 for h in headers) + 2 + (last - first + 1)
    expect += len(b'\r\n--' + boundary + b'--\r\n')
    if len(checks) > 4:
        good = sum(c.endswith('True') for c in checks)
        checks = [checks[0], '...', checks[-1], f'{good} of {len(checks)} True']
    print(f'  body {len(body)} bytes, parts found: {len(parts)}, each part = file slice: ' + ', '.join(checks)
          + f'; length from the parts {expect}')
    if not table:
        return
    print('  offset  len  bytes' + ' ' * 38 + 'meaning')
    for off, length, data, meaning in rows:
        print(f'  {off:6d} {length:4d}  {show(data):43s}  {meaning}')


main()
```

</details>

<details>
<summary>Code (range.sh)</summary>

```bash
#!/bin/bash
# Range requests against a static file of nginx, one Range value per line.
# The web server holds data.txt: 1000 lines of 10 bytes, each line the
# zero-padded offset of its own first byte ("000000020\n" starts at byte
# 20), 10000 bytes in all. curl on the laptop sends GET with one Range
# value; each line shows the status, Content-Range, Content-Length and
# Content-Type nginx sent, then range_parts.py compares every body byte
# with the file at the offsets the response names. The two-range request
# at the end is dissected field by field. The last request asks for two
# ranges of collide.txt, whose bytes 100-127 hold the boundary nginx will
# pick for that response. Needs no root:
#   unshare --user --map-root-user --net --mount bash range.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "%09d\n", i }' > /run/www/data.txt
touch -d '2026-12-01 08:00:00 UTC' /run/www/data.txt
{                                             # 500 bytes; at 100 the boundary of the 2nd multipart answer
    head -c 100 /dev/zero | tr '\0' A
    printf '\r\n--00000000000000000002--\r\n'
    head -c 372 /dev/zero | tr '\0' B
} > /run/www/collide.txt
web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
}
EOF

field() {                                     # field NAME: value of a response field in /run/head
    grep -i "^$1:" /run/head | head -1 | cut -d' ' -f2- | tr -d '\r'
}
get() {                                       # get RANGE [--table] [FILE]: one GET with that Range
    local f v file=${3:-data.txt}
    ip netns exec laptop curl -s -D /run/head -o /run/body -H "Range: $1" http://www.example.net/$file
    local line="$1 -> $(head -1 /run/head | cut -d' ' -f2- | tr -d '\r')"
    for f in Content-Range Content-Length Content-Type Accept-Ranges; do
        v=$(field $f)
        if [ -n "$v" ]; then
            line="$line | $f: $v"
        fi
    done
    echo "$line"
    python3 range_parts.py /run/head /run/body /run/www/$file ${2:-}
}

f=/run/www/data.txt
echo "data.txt: $(wc -c < $f) bytes, $(wc -l < $f) lines, first $(head -1 $f), last $(tail -1 $f)"
echo "== case 1: one range"
get bytes=0-99
echo "== case 2: open, suffix, last-pos past the end, suffix longer than the file"
get bytes=9900-
get bytes=-100
get bytes=9900-20000
get bytes=-20000
echo "== case 3: two ranges"
get bytes=0-9,20-29 --table
echo "== case 3, error branch: the boundary inside the data (collide.txt, $(wc -c < /run/www/collide.txt) bytes)"
get bytes=0-199,300-399 '' collide.txt
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash range.sh
# -> data.txt: 10000 bytes, 1000 lines, first 000000000, last 000009990
# -> == case 1: one range
# -> bytes=0-99 -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100 | Content-Type: text/plain
# ->   body 100 bytes = file[0..99]: True, starts "000000000\n" ends "000000090\n"
# -> == case 2: open, suffix, last-pos past the end, suffix longer than the file
# -> bytes=9900- -> 206 Partial Content | Content-Range: bytes 9900-9999/10000 | Content-Length: 100 | Content-Type: text/plain
# ->   body 100 bytes = file[9900..9999]: True, starts "000009900\n" ends "000009990\n"
# -> bytes=-100 -> 206 Partial Content | Content-Range: bytes 9900-9999/10000 | Content-Length: 100 | Content-Type: text/plain
# ->   body 100 bytes = file[9900..9999]: True, starts "000009900\n" ends "000009990\n"
# -> bytes=9900-20000 -> 206 Partial Content | Content-Range: bytes 9900-9999/10000 | Content-Length: 100 | Content-Type: text/plain
# ->   body 100 bytes = file[9900..9999]: True, starts "000009900\n" ends "000009990\n"
# -> bytes=-20000 -> 206 Partial Content | Content-Range: bytes 0-9999/10000 | Content-Length: 10000 | Content-Type: text/plain
# ->   body 10000 bytes = file[0..9999]: True, starts "000000000\n" ends "000009990\n"
# -> == case 3: two ranges
# -> bytes=0-9,20-29 -> 206 Partial Content | Content-Length: 222 | Content-Type: multipart/byteranges; boundary=00000000000000000001
# ->   body 222 bytes, parts found: 2, each part = file slice: 0-9 True, 20-29 True; length from the parts 222
# ->   offset  len  bytes                                      meaning
# ->        0    2  \r\n                                         preamble CRLF (RFC 9110 14.6 note 1)
# ->        2   24  --00000000000000000001\r\n                   dash-boundary + CRLF
# ->       26   26  Content-Type: text/plain\r\n                 part header field
# ->       52   32  Content-Range: bytes 0-9/10000\r\n           part header field
# ->       84    2  \r\n                                         empty line: end of part headers
# ->       86   10  000000000\n                                  part data
# ->       96    2  \r\n                                         CRLF that starts the next delimiter
# ->       98   24  --00000000000000000001\r\n                   dash-boundary + CRLF
# ->      122   26  Content-Type: text/plain\r\n                 part header field
# ->      148   34  Content-Range: bytes 20-29/10000\r\n         part header field
# ->      182    2  \r\n                                         empty line: end of part headers
# ->      184   10  000000020\n                                  part data
# ->      194    2  \r\n                                         CRLF that starts the next delimiter
# ->      196   26  --00000000000000000001--\r\n                 close-delimiter + CRLF
# -> == case 3, error branch: the boundary inside the data (collide.txt, 500 bytes)
# -> bytes=0-199,300-399 -> 206 Partial Content | Content-Length: 502 | Content-Type: multipart/byteranges; boundary=00000000000000000002
# ->   body 502 bytes, parts found: 1, each part = file slice: 0-199 False (100 of 200 bytes); length from the parts 314
```

</details>

- **`bytes=0-99` nhận đúng 100 byte.** nginx đổi vị trí cuối thành vị trí ngay sau đoạn ([ngx_http_range_filter_module.c dòng 365-370](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L365-L370)). Khi in `Content-Range`, nó dùng vị trí đầu, vị trí cuối trừ 1 và độ dài đầy đủ ([dòng 465-469](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L465-L469)). `Content-Length` là hiệu hai đầu, 100 ([dòng 471](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L471)). `Content-Type` giữ nguyên như response 200.
- **Ba cách viết khác nhau cho cùng đoạn 9900-9999.** Thiếu vị trí cuối thì nginx lấy tới hết file ([dòng 332-335](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L332-L335)). Với suffix, vị trí đầu là 10000 - 100 = 9900 ([dòng 360-363](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L360-L363)). Vị trí cuối 20000 vượt độ dài nên bị cắt về 9999 ([dòng 365-367](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L365-L367)).
- **`bytes=-20000` nhận 206 với cả file.** Suffix dài hơn file nên vị trí đầu thành 0 ([dòng 361](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L361)). nginx vẫn trả 206 với `Content-Range: bytes 0-9999/10000`, không đổi sang 200.
- **Hai khoảng nhận `multipart/byteranges`, không có `Content-Range` chung.** nginx thay `Content-Type` ([dòng 561-567](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L561-L567)) và xóa `Content-Range` khỏi phần đầu ([dòng 604-607](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L604-L607)), đúng MUST NOT của RFC 9110 mục 15.3.7.2. Nó tính trước độ dài cả body ([dòng 573-597](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L573-L597)), nên response có `Content-Length: 222` thay vì dùng chunked.
- **Boundary là một bộ đếm.** nginx lấy boundary từ `ngx_next_temp_number(0)` ([dòng 509](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L509)). Hàm này cộng 1 vào một bộ đếm rồi trả giá trị mới ([ngx_file.c dòng 349-358](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_file.c#L349-L358)). Bộ đếm nằm trong vùng nhớ chung mà nginx tạo lúc khởi động ([ngx_event.c dòng 598](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event.c#L598)). Vì vậy response multipart đầu tiên của nginx trong lab nhận 1, response sau nhận 2. Số được in đủ 20 chữ số, thêm số 0 ở đầu ([ngx_http_range_filter_module.c dòng 561-564](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L561-L564)). [RFC 2046 mục 5.1.1](https://www.rfc-editor.org/rfc/rfc2046#section-5.1.1) cho boundary dài tới 70 ký tự, và chữ số là ký tự hợp lệ.

Bảng 14 dòng trong Output là body 222 byte, đọc theo ngữ pháp `multipart-body` của RFC 2046 mục 5.1.1. Comment ở đầu filter range vẽ đúng bố cục này ([ngx_http_range_filter_module.c dòng 25-44](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L25-L44)):

- **Hai byte đầu là CRLF đứng trước boundary đầu tiên.** RFC 9110 mục 14.6 có ghi chú cho trường hợp này: "Additional CRLFs might precede the first boundary string in the body".
- **Mỗi phần mở đầu bằng `--`, boundary và CRLF.** Sau đó là các dòng header của phần, một dòng trống, rồi dữ liệu. Mỗi phần mang `Content-Type` và `Content-Range` riêng.
- **Dữ liệu không có CRLF riêng ở cuối.** Ngay sau `000000000\n` là CRLF ở offset 96, và CRLF này thuộc về dòng phân cách kế tiếp. RFC 2046 viết "the initial CRLF is considered to be attached to the boundary delimiter line rather than part of the preceding part". Nhờ vậy một phần có thể kết thúc mà không cần xuống dòng.
- **Dòng cuối là boundary kèm thêm hai dấu `--`.** Nó báo không còn phần nào.

Phần thứ hai giống phần thứ nhất, chỉ có dòng `Content-Range` dài 34 byte thay vì 32, vì `20-29` dài hơn `0-9` hai ký tự. Chương trình kiểm tính lại độ dài body từ các phần nó tìm thấy, được 222, đúng `Content-Length`.

**Nhánh lỗi: boundary nằm trong dữ liệu.** RFC 2046 mục 5.1.1 viết "Boundary delimiters must not appear within the encapsulated material". nginx không nhìn dữ liệu khi chọn boundary, nó chỉ lấy số kế tiếp của bộ đếm. Response multipart thứ hai của nginx này dùng `00000000000000000002`. Script đã ghi sẵn `\r\n--00000000000000000002--\r\n` ngay sau 100 byte đầu của `/collide.txt`. nginx vẫn gửi đúng 502 byte như `Content-Length` báo. Nhưng chương trình kiểm, vốn làm theo ngữ pháp RFC 2046, gặp dòng kết thúc sau 100 byte dữ liệu của phần thứ nhất. Nó chỉ thấy một phần, với 100 trên 200 byte. Độ dài dựng lại, 314, là độ dài mà body sẽ có nếu chỉ chứa phần đó, với đủ 200 byte như `Content-Range` của phần đó nêu. Lệnh dưới đây cộng dòng phân cách 26 byte, hai dòng header của phần 58 byte, dòng trống 2 byte, 200 byte dữ liệu và dòng kết thúc 28 byte. 314 khác 502 byte của `Content-Length`, vì phần thứ hai, `300-399`, không được tìm thấy.

<details>
<summary>Output</summary>

```bash
python3 -c 'd = len("\r\n--" + "0" * 20 + "\r\n"); h = len("Content-Type: text/plain\r\n") + len("Content-Range: bytes 0-199/500\r\n"); c = len("\r\n--" + "0" * 20 + "--\r\n"); print(d, h, c, d + h + 2 + 200 + c)'
# -> 26 58 28 314
```

</details>

### 8.2. Khoảng chồng nhau, quá nhiều khoảng và lỗi

Lab tiếp theo gửi các giá trị `Range` mà nginx không trả bằng một 206 bình thường: khoảng chồng nhau, sai thứ tự, kề nhau, quá nhiều khoảng, khoảng không đáp ứng được, cú pháp sai và đơn vị lạ. Location `/one/` và `/none/` phục vụ cùng file với `max_ranges 1` và `max_ranges 0`. Location `/api/` và `/api-plain/` chuyển request tới một server thứ hai trên chính máy web. Server này trả 200 với body 20 byte cho mọi phương thức. Chỉ `/api/` bật `proxy_force_ranges on`. Script dùng lại chương trình kiểm ở mục 8.1.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Range values nginx does not answer with a plain 206: overlapping,
# unordered and many ranges, the max_ranges directive, unsatisfiable and
# invalid values, other methods. Same data.txt as range.sh (10000 bytes,
# each 10-byte line holds its own offset). /one/ and /none/ serve the same
# file with max_ranges 1 and 0. /api/ and /api-plain/ pass the request to
# a second server on 127.0.0.1:8080 that answers any method with 200 and a
# 20-byte body; /api/ has proxy_force_ranges on. Each line: the request,
# the status, Content-Range, Content-Length, Content-Type, Accept-Ranges,
# then range_parts.py checks the body against the file. Needs no root:
#   unshare --user --map-root-user --net --mount bash range_edge.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "%09d\n", i }' > /run/www/data.txt
touch -d '2026-12-01 08:00:00 UTC' /run/www/data.txt
printf '0123456789abcdefghij' > /run/api.txt
web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /one/ { alias /run/www/; max_ranges 1; }
    location /none/ { alias /run/www/; max_ranges 0; }
    location /api/ { proxy_pass http://127.0.0.1:8080/; proxy_force_ranges on; }
    location /api-plain/ { proxy_pass http://127.0.0.1:8080/; }
}
server {
    listen 127.0.0.1:8080;
    return 200 "0123456789abcdefghij";
}
EOF

field() {                                     # field NAME: value of a response field in /run/head
    grep -i "^$1:" /run/head | head -1 | cut -d' ' -f2- | tr -d '\r'
}
get() {                                       # get LABEL RANGE PATH [CURL_ARGS]: one request with that Range
    local label=$1 range=$2 path=$3 file=/run/www/data.txt
    shift 3
    ip netns exec laptop curl -s -D /run/head -o /run/body -H "Range: $range" "$@" http://www.example.net$path
    local line="$label -> $(head -1 /run/head | cut -d' ' -f2- | tr -d '\r')"
    local f v
    for f in Content-Range Content-Length Content-Type Accept-Ranges; do
        v=$(field $f)
        if [ -n "$v" ]; then
            line="$line | $f: $v"
        fi
    done
    echo "$line"
    case $path in /api*) file=/run/api.txt ;; esac
    if [ "${1:-}" != -I ]; then
        python3 range_parts.py /run/head /run/body $file
    fi
}
many() {                                      # many N: bytes= and N one-byte ranges 0-0,2-2,4-4,...
    awk -v n=$1 'BEGIN { printf "bytes="; for (i = 0; i < n; i++) printf "%s%d-%d", (i ? "," : ""), 2 * i, 2 * i }'
}

echo "== case 4: overlapping, unordered, many ranges"
get 'GET bytes=0-50,25-75' bytes=0-50,25-75 /data.txt
get 'GET bytes=0-10,0-10,0-10' bytes=0-10,0-10,0-10 /data.txt
get 'GET bytes=50-60,0-10' bytes=50-60,0-10 /data.txt
get 'GET bytes=0-4999,5000-9999' bytes=0-4999,5000-9999 /data.txt
get 'GET bytes=0-9999,0-9999' bytes=0-9999,0-9999 /data.txt
get 'GET 54 ranges 0-0,...,106-106' $(many 54) /data.txt
get 'GET 55 ranges 0-0,...,108-108' $(many 55) /data.txt
get 'GET /one/ bytes=0-9' bytes=0-9 /one/data.txt
get 'GET /one/ bytes=0-9,20-29' bytes=0-9,20-29 /one/data.txt
get 'GET /none/ bytes=0-9' bytes=0-9 /none/data.txt
echo "== case 5: unsatisfiable, invalid, other units, other methods"
get 'GET bytes=20000-' bytes=20000- /data.txt
get 'GET bytes=-0' bytes=-0 /data.txt
get 'GET bytes=0-9,20000-' bytes=0-9,20000- /data.txt
get 'GET bytes=5-2' bytes=5-2 /data.txt
get 'GET bytes=abc' bytes=abc /data.txt
get 'GET items=0-1' items=0-1 /data.txt
get 'GET Bytes=0-9' Bytes=0-9 /data.txt
get 'HEAD bytes=0-9' bytes=0-9 /data.txt -I
get 'POST bytes=0-9' bytes=0-9 /data.txt -d x=1
get 'POST /api/ bytes=0-9' bytes=0-9 /api/ -d x=1
get 'POST /api-plain/ bytes=0-9' bytes=0-9 /api-plain/ -d x=1
get 'GET /api-plain/ bytes=0-9' bytes=0-9 /api-plain/
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash range_edge.sh
# -> == case 4: overlapping, unordered, many ranges
# -> GET bytes=0-50,25-75 -> 206 Partial Content | Content-Length: 305 | Content-Type: multipart/byteranges; boundary=00000000000000000001
# ->   body 305 bytes, parts found: 2, each part = file slice: 0-50 True, 25-75 True; length from the parts 305
# -> GET bytes=0-10,0-10,0-10 -> 206 Partial Content | Content-Length: 322 | Content-Type: multipart/byteranges; boundary=00000000000000000002
# ->   body 322 bytes, parts found: 3, each part = file slice: 0-10 True, 0-10 True, 0-10 True; length from the parts 322
# -> GET bytes=50-60,0-10 -> 206 Partial Content | Content-Length: 225 | Content-Type: multipart/byteranges; boundary=00000000000000000003
# ->   body 225 bytes, parts found: 2, each part = file slice: 50-60 True, 0-10 True; length from the parts 225
# -> GET bytes=0-4999,5000-9999 -> 206 Partial Content | Content-Length: 10209 | Content-Type: multipart/byteranges; boundary=00000000000000000004
# ->   body 10209 bytes, parts found: 2, each part = file slice: 0-4999 True, 5000-9999 True; length from the parts 10209
# -> GET bytes=0-9999,0-9999 -> 200 OK | Content-Length: 10000 | Content-Type: text/plain | Accept-Ranges: bytes
# ->   body 10000 bytes, equal to the whole file: True
# -> GET 54 ranges 0-0,...,106-106 -> 206 Partial Content | Content-Length: 4832 | Content-Type: multipart/byteranges; boundary=00000000000000000005
# ->   body 4832 bytes, parts found: 54, each part = file slice: 0-0 True, ..., 106-106 True, 54 of 54 True; length from the parts 4832
# -> GET 55 ranges 0-0,...,108-108 -> 200 OK | Content-Length: 10000 | Content-Type: text/plain | Accept-Ranges: bytes
# ->   body 10000 bytes, equal to the whole file: True
# -> GET /one/ bytes=0-9 -> 206 Partial Content | Content-Range: bytes 0-9/10000 | Content-Length: 10 | Content-Type: text/plain
# ->   body 10 bytes = file[0..9]: True, starts "000000000\n" ends "000000000\n"
# -> GET /one/ bytes=0-9,20-29 -> 200 OK | Content-Length: 10000 | Content-Type: text/plain | Accept-Ranges: bytes
# ->   body 10000 bytes, equal to the whole file: True
# -> GET /none/ bytes=0-9 -> 200 OK | Content-Length: 10000 | Content-Type: text/plain
# ->   body 10000 bytes, equal to the whole file: True
# -> == case 5: unsatisfiable, invalid, other units, other methods
# -> GET bytes=20000- -> 416 Requested Range Not Satisfiable | Content-Range: bytes */10000 | Content-Length: 197 | Content-Type: text/html
# ->   body 197 bytes (error page, not file data)
# -> GET bytes=-0 -> 416 Requested Range Not Satisfiable | Content-Range: bytes */10000 | Content-Length: 197 | Content-Type: text/html
# ->   body 197 bytes (error page, not file data)
# -> GET bytes=0-9,20000- -> 206 Partial Content | Content-Range: bytes 0-9/10000 | Content-Length: 10 | Content-Type: text/plain
# ->   body 10 bytes = file[0..9]: True, starts "000000000\n" ends "000000000\n"
# -> GET bytes=5-2 -> 416 Requested Range Not Satisfiable | Content-Range: bytes */10000 | Content-Length: 197 | Content-Type: text/html
# ->   body 197 bytes (error page, not file data)
# -> GET bytes=abc -> 416 Requested Range Not Satisfiable | Content-Range: bytes */10000 | Content-Length: 197 | Content-Type: text/html
# ->   body 197 bytes (error page, not file data)
# -> GET items=0-1 -> 200 OK | Content-Length: 10000 | Content-Type: text/plain | Accept-Ranges: bytes
# ->   body 10000 bytes, equal to the whole file: True
# -> GET Bytes=0-9 -> 206 Partial Content | Content-Range: bytes 0-9/10000 | Content-Length: 10 | Content-Type: text/plain
# ->   body 10 bytes = file[0..9]: True, starts "000000000\n" ends "000000000\n"
# -> HEAD bytes=0-9 -> 206 Partial Content | Content-Range: bytes 0-9/10000 | Content-Length: 10 | Content-Type: text/plain
# -> POST bytes=0-9 -> 405 Not Allowed | Content-Length: 157 | Content-Type: text/html
# ->   body 157 bytes (error page, not file data)
# -> POST /api/ bytes=0-9 -> 206 Partial Content | Content-Range: bytes 0-9/20 | Content-Length: 10 | Content-Type: application/octet-stream
# ->   body 10 bytes = file[0..9]: True, starts "0123456789" ends "0123456789"
# -> POST /api-plain/ bytes=0-9 -> 200 OK | Content-Length: 20 | Content-Type: application/octet-stream
# ->   body 20 bytes, equal to the whole file: True
# -> GET /api-plain/ bytes=0-9 -> 200 OK | Content-Length: 20 | Content-Type: application/octet-stream
# ->   body 20 bytes, equal to the whole file: True
```

</details>

Mọi quyết định nằm trong header filter range ([ngx_http_range_filter_module.c dòng 146-266](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L146-L266)). Filter này chỉ xét response 200 có độ dài biết trước, khi content handler cho phép cắt ([dòng 155-162](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L155-L162)). Nó tách giá trị `Range` thành các khoảng ([dòng 269-424](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L269-L424)), với ba kết quả: 206, 416, hoặc bỏ qua `Range` và trả 200 đầy đủ ([dòng 229-251](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L229-L251)). Một khoảng chỉ được giữ khi nó không rỗng sau khi cắt về độ dài file ([dòng 374-395](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L374-L395)). Các hàng của Output rơi vào ba nhóm.

**Nhiều khoảng.** nginx không gộp khoảng, không kiểm khoảng chồng nhau, và giữ thứ tự của request ([dòng 374-387](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L374-L387)). Vì vậy `0-10` ba lần thành ba phần, `50-60,0-10` trả phần 50-60 trước, và hai nửa kề nhau `0-4999,5000-9999` cho body 10209 byte, lớn hơn cả file. RFC 9110 mục 15.3.7.2 cho server "MAY coalesce" các khoảng chồng nhau hay cách nhau một khe nhỏ. RFC cũng nói server "SHOULD send the parts in the same order that the corresponding range-spec appeared". nginx không dùng quyền thứ nhất, và làm đúng điều thứ hai. Khi còn từ hai khoảng trở lên, nó chỉ kiểm hai điều kiện về kích thước:

- **Tổng các khoảng lớn hơn file thì trả 200.** `0-9999,0-9999` có tổng 20000 byte, lớn hơn 10000 ([dòng 410-412](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L410-L412)).
- **Tổng độ dài các khoảng, cộng 256 byte cho mỗi khoảng, lớn hơn độ dài file cộng 4096 byte thì trả 200.** Quy tắc này chỉ áp khi location không đặt `max_ranges` ([dòng 414-421](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L414-L421)). RFC 9110 mục 15.3.7.2 ước lượng mỗi phần tốn "around 80 bytes", và 256 gấp 3.2 lần con số đó. Với n khoảng một byte, tổng là 257n. Lệnh dưới đây tính tổng cho 54 và 55 khoảng, giới hạn 10000 + 4096, rồi tỉ số 256 / 80.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(257 * 54, 257 * 55, 10000 + 4096, 256 / 80)'
# -> 13878 14135 14096 3.2
```

</details>

54 khoảng cho 13878, không vượt 14096, nên nhận 206. 55 khoảng cho 14135, vượt 14096, nên nhận 200. Hai quy tắc này là câu trả lời của nginx cho "many small ranges" ở RFC 9110 mục 17.15. Directive `max_ranges` thay quy tắc thứ hai bằng một giới hạn số khoảng. Với `max_ranges 1`, request hai khoảng nhận 200 ([dòng 389-391](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L389-L391)), không phải 416 hay chỉ đoạn đầu. `max_ranges 0` tắt hẳn tính năng, kể cả field `Accept-Ranges` ([dòng 166-168](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L166-L168)).

**Khoảng không đáp ứng được và cú pháp sai.** `20000-` bắt đầu sau cuối file, còn `-0` là suffix có độ dài 0. RFC 9110 mục 14.1.2 coi cả hai là không đáp ứng được. nginx bỏ cả hai, không còn khoảng nào, nên trả 416 ([dòng 402-404](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L402-L404)). Response mang `Content-Range: bytes */10000` ([dòng 643-646](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L643-L646)), đúng SHOULD của RFC 9110 mục 15.5.17. Body 197 byte là trang lỗi 416 dựng sẵn của nginx ([ngx_http_special_response.c dòng 228-233](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_special_response.c#L228-L233)). `0-9,20000-` chỉ mất khoảng thứ hai. Còn một khoảng, nên nginx trả 206 một đoạn thay vì multipart ([ngx_http_range_filter_module.c dòng 237-239](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L237-L239)), điều RFC 9110 mục 15.3.7.2 cho phép.

`5-2` không hợp lệ theo RFC 9110 mục 14.1.1, còn `abc` không phải cú pháp của đơn vị `bytes`. nginx không nhận ra `5-2` là sai, nó coi đó là khoảng rỗng và bỏ đi. Với `abc`, nó dừng ngay ở byte đầu ([dòng 311-313](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L311-L313)). Cả hai nhận 416. RFC 9110 mục 14.2 cho phép cả bỏ qua lẫn từ chối. Nhưng ghi chú ở mục 15.5.17 nói nhiều server chọn trả 200, nên client "cannot depend on receiving a 416".

**Đơn vị và phương thức.** `items=0-1` không bắt đầu bằng `bytes=`, nên bị bỏ qua và nhận 200 ([dòng 170-177](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L170-L177)), đúng MUST của RFC 9110 mục 14.2 với đơn vị lạ. `Bytes=0-9` vẫn được hiểu, vì nginx so tiền tố không phân biệt hoa thường ([dòng 172-173](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L172-L173)). Ba hàng còn lại cho thấy content handler quyết định, không phải phương thức:

- **HEAD nhận 206.** Filter range không kiểm phương thức. Static handler nhận HEAD ([ngx_http_static_module.c dòng 63-65](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L63-L65)), cho phép cắt ([dòng 241](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L241)) và dừng sau phần đầu ([dòng 257](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L257)). Vì vậy HEAD nhận đúng phần đầu của 206 mà GET sẽ nhận. RFC 9110 mục 14.2 chỉ định nghĩa `Range` cho GET và bắt bỏ qua nó với phương thức khác. Mặt khác, mục 9.3.2 muốn HEAD nhận cùng các field như GET. Hai yêu cầu này kéo về hai hướng, và nginx chọn hướng thứ hai.
- **POST tới file tĩnh nhận 405.** Static handler từ chối POST tới một file thường, trước khi tới logic khoảng ([ngx_http_static_module.c dòng 217-219](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_static_module.c#L217-L219)). Body 157 byte là trang lỗi 405 dựng sẵn ([ngx_http_special_response.c dòng 140-145](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_special_response.c#L140-L145)).
- **POST qua `/api/` nhận 206.** Với `proxy_force_ranges on`, nginx cho phép cắt response từ upstream ([ngx_http_upstream.c dòng 3195-3204](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L3195-L3204)). Filter range không kiểm phương thức, nên cắt cả response cho POST, còn 10 trong 20 byte. Điều này trái MUST của RFC 9110 mục 14.2, nhưng chỉ xảy ra sau một directive bật rõ ràng. Không có directive đó và không có cache, nginx không tự cắt response từ upstream. Nó chỉ chép field `Accept-Ranges` nếu upstream gửi ([ngx_http_upstream.c dòng 5834-5870](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_upstream.c#L5834-L5870)). Upstream ở đây luôn trả 200 và không gửi field đó, nên `/api-plain/` trả 200 cho cả GET.

### 8.3. If-Range và nén

Client có một phần file và muốn phần còn lại, nhưng chỉ khi file chưa đổi. Nếu dùng `If-Match`, client nhận 412 khi file đã đổi, rồi phải gửi thêm một request để lấy cả file. `If-Range` gộp hai bước đó: validator còn khớp thì server gửi các đoạn được xin, không thì gửi cả representation mới ([RFC 9110 mục 13.1.5](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.5)). Giá trị của nó là một ETag hoặc một ngày, và RFC phân biệt hai dạng bằng dấu `"` trong ba ký tự đầu. Quy tắc đánh giá:

- **ETag:** điều kiện đúng khi ETag khớp theo so sánh mạnh ở mục 7.1. Client "MUST NOT generate" một `If-Range` mang tag yếu.
- **Ngày:** điều kiện đúng khi ngày là validator mạnh và "exactly matches the Last-Modified field value".
- **Điều kiện sai:** bên nhận "MUST ignore the Range header field". Kết quả là 200 với cả representation, không phải 412.

Lab dưới đây gửi `Range: bytes=0-99` kèm một giá trị `If-Range` mỗi hàng. Các giá trị là ETag hiện tại, ETag mà file sẽ có nếu mtime sớm hơn một ngày, ETag hiện tại có thêm `W/`, và bốn giá trị ngày. Script tính lại ETag từ mtime và kích thước của file, rồi tính ETag cũ theo cùng cách. nginx chạy với log debug, nên script lấy được dòng `http ir:` nơi nginx so validator. Location `/api/` chuyển request tới một upstream gửi ETag yếu `W/"v1"`, với `proxy_force_ranges on`. Location `/gz/` phục vụ cùng file với gzip bật cho `text/plain`. Ca 8 lưu `data.txt` hai lần trong cùng một giây: bản 1 với cùng byte lúc 08:00:00.200, rồi bản 2 cùng kích thước, với các dòng `v2-000100\n`, lúc 08:00:00.700. Laptop đọc byte 0-99 của bản 1, rồi xin byte 100-199 với `If-Range` là `Last-Modified` nó đã nhận. Request cuối xin lại đoạn đó với `If-Range` là ETag.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# If-Range and gzip against nginx's range filter. Same data.txt as
# range.sh (10000 bytes, mtime 2026-12-01 08:00:00 UTC). Case 6 sends
# Range: bytes=0-99 with one If-Range value per line (the current ETag, the
# ETag the file had with an mtime one day earlier, the current ETag marked
# weak, dates) and prints the status and the debug line in which nginx
# compares the validators ("http ir:"). The last two lines go to /api/,
# a proxy with proxy_force_ranges on in front of a second server on
# 127.0.0.1:8080 that answers with the weak ETag W/"v1" and 20 bytes.
# Case 7 serves the file from /gz/ with gzip on for text/plain and changes
# Accept-Encoding and Range. Case 8 saves data.txt twice within one
# second: v1 (the same bytes) at 08:00:00.200, then v2 (same size, lines
# "v2-000100\n") at 08:00:00.700. The laptop reads bytes 0-99 of v1, then
# asks for bytes 100-199 with If-Range set to the Last-Modified it got,
# then once more with If-Range set to the ETag it got. The lines print the
# statuses and validators, the debug line "http ir:", the first line of each
# part and the line v1 has at offset 100. Needs no root:
#   unshare --user --map-root-user --net --mount bash range_cond.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C TZ=UTC
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "%09d\n", i }' > /run/www/data.txt
touch -d '2026-12-01 08:00:00 UTC' /run/www/data.txt
WEB_LOG=debug web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
    location /gz/ { alias /run/www/; gzip on; gzip_types text/plain; }
    location /api/ { proxy_pass http://127.0.0.1:8080/; proxy_force_ranges on; }
}
server {
    listen 127.0.0.1:8080;
    add_header ETag 'W/"v1"';
    return 200 "0123456789abcdefghij";
}
EOF

field() {                                     # field NAME: value of a response field in /run/head
    grep -i "^$1:" /run/head | head -1 | cut -d' ' -f2- | tr -d '\r'
}
get() {                                       # get LABEL PATH [CURL_ARGS]: one GET, one line
    local label=$1 path=$2
    shift 2
    : > /run/nginx/error.log
    ip netns exec laptop curl -s -D /run/head -o /run/body "$@" http://www.example.net$path
    local line="$label -> $(head -1 /run/head | cut -d' ' -f2- | tr -d '\r')"
    local f v
    for f in Content-Range Content-Encoding Content-Length Transfer-Encoding Accept-Ranges; do
        v=$(field $f)
        if [ -n "$v" ]; then
            line="$line | $f: $v"
        fi
    done
    echo "$line"
}
ir() {                                        # ir VALUE [PATH]: Range bytes=0-99 with If-Range VALUE
    get "${2:+$2 }If-Range: $1" ${2:-/data.txt} -H 'Range: bytes=0-99' -H "If-Range: $1"
    echo "  nginx: $(grep -o 'http ir:.*' /run/nginx/error.log || echo 'no http ir line')"
}

get 'HEAD /data.txt' /data.txt -I
etag=$(field ETag)
echo "  ETag: $etag | Last-Modified: $(field Last-Modified)"
read -r mtime size < <(stat -c '%Y %s' /run/www/data.txt)
echo "  recomputed: \"$(printf '%x-%x' $mtime $size)\" (hex mtime - hex size), mtime $mtime s"
old=$(printf '"%x-%x"' $(( mtime - 86400 )) $size)
echo "== case 6: If-Range with Range: bytes=0-99"
ir "$etag"
ir "$old"
ir "W/$etag"
ir 'Tue, 01 Dec 2026 08:00:00 GMT'
ir 'Tue, 01 Dec 2026 08:00:01 GMT'
ir 'Tuesday, 01-Dec-26 08:00:00 GMT'
ir 'yesterday'
ir 'W/"v1"' /api/
ir '"v1"' /api/
echo "== case 7: Range and gzip (/gz/: gzip on, gzip_types text/plain)"
get 'no Range, identity' /gz/data.txt
get 'no Range, Accept-Encoding: gzip' /gz/data.txt -H 'Accept-Encoding: gzip'
get 'bytes=0-99, identity' /gz/data.txt -H 'Range: bytes=0-99'
get 'bytes=0-99, Accept-Encoding: gzip' /gz/data.txt -H 'Range: bytes=0-99' -H 'Accept-Encoding: gzip'
same=no
if gzip -dc < /run/body | cmp -s - /run/www/data.txt; then
    same=yes
fi
echo "  body $(wc -c < /run/body) bytes, ETag $(field ETag), gunzip of body equals the whole file: $same"
echo "== case 8: If-Range date, data.txt saved twice within 08:00:00"
touch -d '2026-12-01 08:00:00.200 UTC' /run/www/data.txt
get 'v1, Range: bytes=0-99' /data.txt -H 'Range: bytes=0-99'
v1_etag=$(field ETag)
lm=$(field Last-Modified)
gap=$(( $(date -d "$(field Date)" +%s) - $(date -d "$lm" +%s) ))
later=no
if [ $gap -ge 1 ]; then
    later=yes
fi
echo "  mtime $(stat -c %y /run/www/data.txt) | ETag: $v1_etag | Last-Modified: $lm"
echo "  Date at least 1 s after Last-Modified: $later | part 1 starts with: $(head -1 /run/body)"
v1_100=$(tail -c +101 /run/www/data.txt | head -1)
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "v2-%06d\n", i }' > /run/www/data.txt
touch -d '2026-12-01 08:00:00.700 UTC' /run/www/data.txt
get "v2, Range: bytes=100-199, If-Range: $lm" /data.txt -H 'Range: bytes=100-199' -H "If-Range: $lm"
echo "  nginx: $(grep -o 'http ir:.*' /run/nginx/error.log || echo 'no http ir line')"
same=no
if [ "$(field ETag)" = "$v1_etag" ]; then
    same=yes
fi
echo "  mtime $(stat -c %y /run/www/data.txt) | ETag: $(field ETag) | same as v1: $same"
echo "  part 2 starts with: $(head -1 /run/body) | v1 at offset 100: $v1_100"
echo "  RFC 9110 section 13.1.5: 200 OK with all of v2 (the date is not strong, data.txt changed twice in that second)"
get "v2, Range: bytes=100-199, If-Range: $v1_etag" /data.txt -H 'Range: bytes=100-199' -H "If-Range: $v1_etag"
echo "  nginx: $(grep -o 'http ir:.*' /run/nginx/error.log || echo 'no http ir line') | part starts with: $(head -1 /run/body)"
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash range_cond.sh
# -> HEAD /data.txt -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# ->   ETag: "6b0e7e80-2710" | Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   recomputed: "6b0e7e80-2710" (hex mtime - hex size), mtime 1796112000 s
# -> == case 6: If-Range with Range: bytes=0-99
# -> If-Range: "6b0e7e80-2710" -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100
# ->   nginx: http ir:"6b0e7e80-2710" etag:"6b0e7e80-2710"
# -> If-Range: "6b0d2d00-2710" -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# ->   nginx: http ir:"6b0d2d00-2710" etag:"6b0e7e80-2710"
# -> If-Range: W/"6b0e7e80-2710" -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# ->   nginx: http ir:W/"6b0e7e80-2710" etag:"6b0e7e80-2710"
# -> If-Range: Tue, 01 Dec 2026 08:00:00 GMT -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100
# ->   nginx: http ir:1796112000 lm:1796112000
# -> If-Range: Tue, 01 Dec 2026 08:00:01 GMT -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# ->   nginx: http ir:1796112001 lm:1796112000
# -> If-Range: Tuesday, 01-Dec-26 08:00:00 GMT -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100
# ->   nginx: http ir:1796112000 lm:1796112000
# -> If-Range: yesterday -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# ->   nginx: http ir:-1 lm:1796112000
# -> /api/ If-Range: W/"v1" -> 206 Partial Content | Content-Range: bytes 0-19/20 | Content-Length: 20
# ->   nginx: http ir:W/"v1" etag:W/"v1"
# -> /api/ If-Range: "v1" -> 200 OK | Content-Length: 20 | Accept-Ranges: bytes
# ->   nginx: http ir:"v1" etag:W/"v1"
# -> == case 7: Range and gzip (/gz/: gzip on, gzip_types text/plain)
# -> no Range, identity -> 200 OK | Content-Length: 10000 | Accept-Ranges: bytes
# -> no Range, Accept-Encoding: gzip -> 200 OK | Content-Encoding: gzip | Transfer-Encoding: chunked
# -> bytes=0-99, identity -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100
# -> bytes=0-99, Accept-Encoding: gzip -> 200 OK | Content-Encoding: gzip | Transfer-Encoding: chunked
# ->   body 1964 bytes, ETag W/"6b0e7e80-2710", gunzip of body equals the whole file: yes
# -> == case 8: If-Range date, data.txt saved twice within 08:00:00
# -> v1, Range: bytes=0-99 -> 206 Partial Content | Content-Range: bytes 0-99/10000 | Content-Length: 100
# ->   mtime 2026-12-01 08:00:00.200000000 +0000 | ETag: "6b0e7e80-2710" | Last-Modified: Tue, 01 Dec 2026 08:00:00 GMT
# ->   Date at least 1 s after Last-Modified: yes | part 1 starts with: 000000000
# -> v2, Range: bytes=100-199, If-Range: Tue, 01 Dec 2026 08:00:00 GMT -> 206 Partial Content | Content-Range: bytes 100-199/10000 | Content-Length: 100
# ->   nginx: http ir:1796112000 lm:1796112000
# ->   mtime 2026-12-01 08:00:00.700000000 +0000 | ETag: "6b0e7e80-2710" | same as v1: yes
# ->   part 2 starts with: v2-000100 | v1 at offset 100: 000000100
# ->   RFC 9110 section 13.1.5: 200 OK with all of v2 (the date is not strong, data.txt changed twice in that second)
# -> v2, Range: bytes=100-199, If-Range: "6b0e7e80-2710" -> 206 Partial Content | Content-Range: bytes 100-199/10000 | Content-Length: 100
# ->   nginx: http ir:"6b0e7e80-2710" etag:"6b0e7e80-2710" | part starts with: v2-000100
```

</details>

Dòng `recomputed` khớp ETag mà nginx gửi: mtime và kích thước viết theo hệ 16, như ở mục 7.1. nginx coi giá trị `If-Range` kết thúc bằng `"` là ETag ([ngx_http_range_filter_module.c dòng 183](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L183)), tức nó nhìn byte cuối chứ không nhìn ba ký tự đầu như RFC. Nó so độ dài rồi so từng byte với ETag của response ([dòng 194-198](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L194-L198)). Giá trị khác được coi là ngày: nginx đọc nó ra số giây và so với mtime của file ([dòng 203-215](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L203-L215)). Theo cách đó:

- **ETag hiện tại nhận 206, ETag cũ nhận 200.** ETag cũ cho thấy file đã đổi, nên client nhận cả bản mới trong cùng một request.
- **ETag có `W/` nhận 200.** Chuỗi có `W/` dài hơn ETag của response, nên phép so thất bại ngay ở độ dài. Kết quả đúng với RFC, nhưng chỉ vì ETag của file là tag mạnh.
- **Ngày đúng bằng Last-Modified nhận 206, ngày sau một giây nhận 200.** Dòng debug cho thấy nginx so hai con số giây. Ngày viết theo dạng cũ của RFC 850 cũng nhận 206, vì nginx đọc được cả ba dạng ngày của HTTP ([ngx_parse_time.c dòng 21-26](https://github.com/nginx/nginx/blob/release-1.30.9/src/core/ngx_parse_time.c#L21-L26)) rồi so thời điểm, không so chuỗi. Giá trị `yesterday` không đọc được, cho ra -1, và nhận 200. nginx cũng không kiểm ngày đó có phải validator mạnh theo RFC 9110 mục 8.8.2.2 không, và ca 8 cho thấy hậu quả.
- **`W/"v1"` qua `/api/` nhận 206.** Response từ upstream mang `W/"v1"`, và phép so từng byte thấy hai chuỗi bằng nhau. So sánh mạnh của RFC 9110 mục 8.8.3.2 cho kết quả không khớp, vì cả hai tag đều yếu, nên lẽ ra là 200. `"v1"` khác `W/"v1"` ở byte, nên nhận 200. Khoảng `0-99` bị cắt về `bytes 0-19/20`, vì body chỉ có 20 byte.

**Range bị bỏ qua khi nén.** Request có `Accept-Encoding: gzip` nhận 200 nén gzip, chunked, không có `Accept-Ranges`. Cùng khoảng đó không kèm gzip thì nhận 206. Header filter gzip, khi quyết định nén, xóa độ dài, xóa `Accept-Ranges`, tắt quyền cắt và đổi ETag thành yếu ([ngx_http_gzip_filter_module.c dòng 291-293](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_gzip_filter_module.c#L291-L293)). Theo thứ tự filter ở mục 2.3, bước 5, filter gzip chạy trước filter range. Filter range vì vậy thấy độ dài chưa biết và để response 200 đi qua ([ngx_http_range_filter_module.c dòng 158-159](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L158-L159)). RFC 9110 mục 14.1.2 tính khoảng trên byte đã nén, mà nginx chỉ biết các byte đó sau khi nén xong. nginx dùng quyền bỏ qua `Range` của mục 14.2. Body 1964 byte giải nén ra đúng cả file.

**Hai lần lưu trong một giây.** Với `If-Range` mang ngày, bước đầu của RFC 9110 mục 13.1.5 là "If the HTTP-date validator provided is not a strong validator in the sense defined by Section 8.8.2.2, the condition is false". Theo [RFC 9110 mục 8.8.2.2](https://www.rfc-editor.org/rfc/rfc9110#section-8.8.2.2), origin server chỉ coi ngày là validator mạnh khi nó "reliably knows that the associated representation did not change twice during the second covered by the presented validator". Ở ca 8, `data.txt` đổi hai lần trong giây 08:00:00, nên RFC muốn 200 với cả bản 2. Dòng `RFC 9110 section 13.1.5` trong Output ghi kết quả đó, viết sẵn trong script. Output cho thấy nginx làm khác:

- **Ngày nhận 206 với byte của bản 2.** Dòng `http ir:1796112000 lm:1796112000` cho thấy nginx so hai số giây và thấy bằng nhau ([ngx_http_range_filter_module.c dòng 203-215](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_range_filter_module.c#L203-L215)). mtime 08:00:00.200 và 08:00:00.700 cùng thành giây 1796112000, vì nginx chỉ giữ `st_mtime` tính bằng giây (mục 7.1). Đoạn thứ nhất bắt đầu bằng `000000000` của bản 1. Đoạn thứ hai bắt đầu bằng `v2-000100`, trong khi bản 1 có `000000100` ở offset 100. Client ghép hai đoạn thành một file chưa từng có trên server.
- **ETag cũng không cứu được.** Hai bản có cùng ETag `"6b0e7e80-2710"`, vì ETag của nginx chỉ gồm mtime tính bằng giây và kích thước (mục 7.1). RFC 9110 mục 13.1.5 cấm client đã có ETag gửi ngày trong `If-Range`: "A client MUST NOT generate an If-Range header field containing an HTTP-date unless the client has no entity tag for the corresponding representation". Request cuối làm đúng quy tắc đó và vẫn nhận 206 với byte của bản 2. Lỗi nằm ở ETag: nginx gửi nó như tag mạnh, nhưng nó không đổi khi byte đổi.
- **Phía client không có dấu hiệu nào.** Dòng `Date at least 1 s after Last-Modified: yes` cho thấy `Date` của response cách `Last-Modified` ít nhất một giây. Theo quy tắc phía client của RFC 9110 mục 8.8.2.2, client khi đó được coi ngày là validator mạnh. Lab đặt mtime lùi về quá khứ bằng `touch -d`, giống một file được deploy mà giữ nguyên mtime. Chỉ server biết file đã đổi hai lần trong giây đó, và nginx không kiểm điều này.

### 8.4. Tải tiếp một file

curl tải tiếp một file bằng `-C -`. Nó lấy kích thước file đang có trên đĩa, rồi xin phần còn lại bằng một khoảng không có vị trí cuối. Lab dưới đây có hai bản của `/data.txt`, cùng 10000 byte. Bản 1 là file của mục 8.1. Bản 2 có cùng bố cục, với các dòng dạng `v2-004000\n`. Lần tải đầu dùng `curl -r 0-3999` thay cho một lần tải bị đứt ở byte 4000, và giữ lại phần đầu của response.

Script chạy năm phần. Phần 1 không đổi file. Phần 2 đặt bản 2 lên server trước khi tải tiếp. Phần 3 làm như phần 2, nhưng lần tải tiếp có thêm `If-Range` mang ETag của lần tải đầu. Phần 4 đặt bản 2 với đúng mtime của bản 1. Phần 5 tải tiếp một file đã đủ. Mỗi phần in các dòng `Range` và `If-Range` mà curl gửi, status và các field nhận về, mã thoát của curl, kích thước và SHA-256 của kết quả. Cuối cùng nó in hai dòng ở offset 3990 và 4000, quanh chỗ nối.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Resumed downloads with curl -C - against nginx. The server holds
# data.txt version 1 (each 10-byte line is its own offset, "000004000\n")
# or version 2 (same size, lines "v2-004000\n"). The laptop first gets the
# first 4000 bytes only (curl -r 0-3999 stands for a transfer cut at 4000
# bytes) and keeps the response head, then resumes with curl -C -. Part 1:
# the file does not change. Part 2: the server gets version 2 between the
# two transfers. Part 3: the same with If-Range carrying the first ETag.
# Part 4: version 2 with the same size and the same mtime second as
# version 1. Part 5: resume on a complete file (version 2 still served).
# Each part prints the Range line curl sent, the status, curl's exit
# status, the size and SHA-256 of the result, and the lines at offsets 3990
# and 4000. Needs no root:
#   unshare --user --map-root-user --net --mount bash range_resume.sh
set -e
. ./office.sh
. ./tlsnet.sh
. ./web.sh
export LC_ALL=C
mkdir -p /run/laptop /run/v1 /run/v2
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "%09d\n", i }' > /run/v1/data.txt
awk 'BEGIN { for (i = 0; i < 10000; i += 10) printf "v2-%06d\n", i }' > /run/v2/data.txt
web_start <<'EOF'
server {
    listen 80;
    server_name www.example.net;
    root /run/www;
}
EOF
url=http://www.example.net/data.txt

serve() {                                     # serve VERSION MTIME: put that version on the server
    cp /run/$1/data.txt /run/www/data.txt
    touch -d "$2" /run/www/data.txt
}
sha() {                                       # sha FILE: first 16 hex digits of its SHA-256
    sha256sum $1 | cut -c1-16
}
first() {                                     # first: the cut transfer, 4000 bytes and the response head
    ip netns exec laptop curl -s -D /run/laptop/head1 -r 0-3999 -o /run/laptop/data.txt $url
    local status=$(head -1 /run/laptop/head1 | tr -d '\r') etag=$(grep -i '^ETag:' /run/laptop/head1 | tr -d '\r')
    echo "  first transfer: $status, $(wc -c < /run/laptop/data.txt) bytes kept, $etag"
}
resume() {                                    # resume [CURL_ARGS]: curl -C - on the partial file
    local rc=0
    ip netns exec laptop curl -sSv -C - -o /run/laptop/data.txt "$@" $url 2> /run/laptop/err || rc=$?
    grep -E '^> (Range|If-Range):|^< HTTP/|^< (Content-Range|ETag):|^curl:' /run/laptop/err | tr -d '\r' | sed 's/^/  /'
    echo "  curl exit $rc, result $(wc -c < /run/laptop/data.txt) bytes, sha256 $(sha /run/laptop/data.txt)"
    echo "  bytes 3990-4009: $(dd if=/run/laptop/data.txt bs=1 skip=3990 count=20 status=none | tr '\n' '|')"
}

echo "v1 sha256 $(sha /run/v1/data.txt), v2 sha256 $(sha /run/v2/data.txt), both $(wc -c < /run/v1/data.txt) bytes"
echo "== part 1: file unchanged"
serve v1 '2026-12-01 08:00:00 UTC'
first
resume
echo "== part 2: v2 on the server before the resume, curl -C - alone"
first
serve v2 '2026-12-01 09:00:00 UTC'
resume
head -c 4000 /run/v1/data.txt > /run/mix.txt
tail -c +4001 /run/v2/data.txt >> /run/mix.txt
echo "  v1 bytes 0-3999 + v2 bytes 4000-9999: sha256 $(sha /run/mix.txt)"
echo "== part 3: same, the resume carries If-Range with the first ETag"
serve v1 '2026-12-01 08:00:00 UTC'
first
serve v2 '2026-12-01 09:00:00 UTC'
etag1=$(grep -i '^ETag:' /run/laptop/head1 | cut -d' ' -f2 | tr -d '\r')
resume -H "If-Range: $etag1"
head -c 4000 /run/v1/data.txt > /run/head4000.txt
echo "  v1 bytes 0-3999: sha256 $(sha /run/head4000.txt)"
ip netns exec laptop curl -s -o /run/laptop/data.txt $url
echo "  new transfer without -C -: $(wc -c < /run/laptop/data.txt) bytes, sha256 $(sha /run/laptop/data.txt)"
echo "== part 4: v2 with the same size and mtime as v1, If-Range as in part 3"
serve v1 '2026-12-01 08:00:00 UTC'
first
serve v2 '2026-12-01 08:00:00 UTC'
resume -H "If-Range: $etag1"
echo "== part 5: resume on a complete file"
ip netns exec laptop curl -s -o /run/laptop/data.txt $url
resume
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash range_resume.sh
# -> v1 sha256 92f98c45f5f98b9d, v2 sha256 1846c21572595f0f, both 10000 bytes
# -> == part 1: file unchanged
# ->   first transfer: HTTP/1.1 206 Partial Content, 4000 bytes kept, ETag: "6b0e7e80-2710"
# ->   > Range: bytes=4000-
# ->   < HTTP/1.1 206 Partial Content
# ->   < ETag: "6b0e7e80-2710"
# ->   < Content-Range: bytes 4000-9999/10000
# ->   curl exit 0, result 10000 bytes, sha256 92f98c45f5f98b9d
# ->   bytes 3990-4009: 000003990|000004000|
# -> == part 2: v2 on the server before the resume, curl -C - alone
# ->   first transfer: HTTP/1.1 206 Partial Content, 4000 bytes kept, ETag: "6b0e7e80-2710"
# ->   > Range: bytes=4000-
# ->   < HTTP/1.1 206 Partial Content
# ->   < ETag: "6b0e8c90-2710"
# ->   < Content-Range: bytes 4000-9999/10000
# ->   curl exit 0, result 10000 bytes, sha256 e9df4cf24950e4e5
# ->   bytes 3990-4009: 000003990|v2-004000|
# ->   v1 bytes 0-3999 + v2 bytes 4000-9999: sha256 e9df4cf24950e4e5
# -> == part 3: same, the resume carries If-Range with the first ETag
# ->   first transfer: HTTP/1.1 206 Partial Content, 4000 bytes kept, ETag: "6b0e7e80-2710"
# ->   > Range: bytes=4000-
# ->   > If-Range: "6b0e7e80-2710"
# ->   < HTTP/1.1 200 OK
# ->   < ETag: "6b0e8c90-2710"
# ->   curl: (33) HTTP server doesn't seem to support byte ranges. Cannot resume.
# ->   curl exit 33, result 4000 bytes, sha256 fe1f0b2fff98d475
# ->   bytes 3990-4009: 000003990|
# ->   v1 bytes 0-3999: sha256 fe1f0b2fff98d475
# ->   new transfer without -C -: 10000 bytes, sha256 1846c21572595f0f
# -> == part 4: v2 with the same size and mtime as v1, If-Range as in part 3
# ->   first transfer: HTTP/1.1 206 Partial Content, 4000 bytes kept, ETag: "6b0e7e80-2710"
# ->   > Range: bytes=4000-
# ->   > If-Range: "6b0e7e80-2710"
# ->   < HTTP/1.1 206 Partial Content
# ->   < ETag: "6b0e7e80-2710"
# ->   < Content-Range: bytes 4000-9999/10000
# ->   curl exit 0, result 10000 bytes, sha256 e9df4cf24950e4e5
# ->   bytes 3990-4009: 000003990|v2-004000|
# -> == part 5: resume on a complete file
# ->   > Range: bytes=10000-
# ->   < HTTP/1.1 416 Requested Range Not Satisfiable
# ->   < Content-Range: bytes */10000
# ->   curl exit 0, result 10000 bytes, sha256 1846c21572595f0f
# ->   bytes 3990-4009: v2-003990|v2-004000|
```

</details>

Hình dưới đây cho thấy byte nào của kết quả đến từ bản nào, ở phần 2 tới phần 4.

<p align="center">
  <img src="images/http_resume.svg" alt="Tải tiếp với curl -C -: không có If-Range thì file trộn hai bản; có If-Range thì curl dừng với mã 33; bản 2 mang mtime cũ thì If-Range vẫn qua và file lại trộn">
</p>

- **Phần 1 nối đúng.** `-C -` bảo curl tiếp tục từ kích thước hiện tại của file ([src/tool_getparam.c dòng 1359-1370](https://github.com/curl/curl/blob/curl-7_81_0/src/tool_getparam.c#L1359-L1370)). Công cụ curl đọc kích thước file, 4000 byte, và mở file để ghi nối ([src/tool_operate.c dòng 1060-1090](https://github.com/curl/curl/blob/curl-7_81_0/src/tool_operate.c#L1060-L1090)). libcurl đổi vị trí đó thành khoảng `4000-` ([lib/url.c dòng 2146-2152](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L2146-L2152)) và gửi `Range: bytes=4000-` ([lib/http.c dòng 2772-2777](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L2772-L2777)). Khi nhận response, nó chỉ kiểm số đầu của `Content-Range` có bằng vị trí đã xin không ([lib/http.c dòng 3533-3561](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3533-L3561)). Kết quả có SHA-256 của bản 1.
- **Phần 2 cho ra một file không có trên server.** Bản 2 được đặt mtime 09:00, nên có ETag mới, `"6b0e8c90-2710"`. curl không so ETag mới với ETag cũ, và không gửi `If-Range`. Nó nối byte 4000-9999 của bản 2 vào sau 4000 byte đầu của bản 1, rồi thoát với mã 0. Dòng ở offset 4000 là `v2-004000`. Script ghép hai đoạn đó một cách độc lập, bằng `head` và `tail`, và được cùng SHA-256 `e9df4cf24950e4e5`, khác cả hai bản.
- **Phần 3 an toàn nhưng chưa xong việc.** Với `If-Range`, nginx thấy ETag không khớp và trả 200 với cả bản 2. curl đã xin tải tiếp mà không nhận được `Content-Range` đúng vị trí, nên báo lỗi `CURLE_RANGE_ERROR`, mã 33 ([lib/http.c dòng 2918-2939](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L2918-L2939), [include/curl/curl.h dòng 541](https://github.com/curl/curl/blob/curl-7_81_0/include/curl/curl.h#L541)). Phép kiểm này chạy ngay trước khi ghi byte đầu tiên của body ([lib/transfer.c dòng 710-718](https://github.com/curl/curl/blob/curl-7_81_0/lib/transfer.c#L710-L718)). File vì vậy vẫn là 4000 byte đầu của bản 1, đúng SHA-256 mà script tính riêng. Lần tải mới không có `-C -` lấy được bản 2.
- **Phần 4 trộn lại dù có `If-Range`.** Bản 2 được đặt cùng mtime 08:00:00 và có cùng kích thước, nên ETag của nginx không đổi. Đây là trường hợp ở mục 7.1: hai nội dung khác nhau mang cùng một ETag "mạnh". `If-Range` qua, nginx trả 206, và file lại trộn hai bản. Trong thực tế, điều này xảy ra khi file được thay trong cùng một giây bằng file cùng kích thước, hay khi công cụ sao chép giữ lại mtime cũ.
- **Phần 5 nhận 416 và curl coi là xong.** Vị trí 10000 không nhỏ hơn độ dài file, nên khoảng `10000-` không đáp ứng được và nginx trả 416, như ở mục 8.2. Với lần tải tiếp bằng GET, curl coi 416 là không còn gì để tải và bỏ qua body ([lib/http.c dòng 3721-3726](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3721-L3726)). `Content-Range: bytes */10000` đưa vị trí tải tiếp về 0 ([lib/http.c dòng 3559-3560](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3559-L3560)), nên phép kiểm của phần 3 không chạy, và curl thoát với mã 0.

Lệnh dưới đây kiểm câu "curl không gửi `If-Range`" trên mã nguồn curl 7.81.0. Dòng duy nhất tạo `Range` nằm trong `lib/http.c`, còn chuỗi `If-Range` không xuất hiện ở đâu trong `lib` và `src`.

<details>
<summary>Output</summary>

```bash
curl -sO https://curl.se/download/curl-7.81.0.tar.gz
sha256sum curl-7.81.0.tar.gz
# -> ac8e1087711084548d788ef18b9b732c8de887457b81f616fc681d1044b32f98  curl-7.81.0.tar.gz
tar xzf curl-7.81.0.tar.gz
grep -n 'Range: bytes=' curl-7.81.0/lib/http.c
# -> 2776:      data->state.aptr.rangeline = aprintf("Range: bytes=%s\r\n",
grep -rci 'if-range' curl-7.81.0/lib curl-7.81.0/src | awk -F: '{n += $2} END {print n}'
# -> 0
```

</details>

Người dùng curl vì vậy nên gửi `-H 'If-Range: <ETag của lần tải đầu>'` khi tải tiếp, và tải lại từ đầu khi curl thoát với mã 33. Phía server, `If-Range` chỉ an toàn khi ETag mạnh thật. ETag của nginx, dựng từ mtime theo giây và kích thước, không bảo vệ được phần 4.

## 9. Phiên bản HTTP

Mục 2 tới mục 8 nói về ngữ nghĩa (semantics) của HTTP: vai trò, thông điệp, phương thức, status, nội dung, điều kiện và khoảng. [RFC 9110 mục 2.5](https://www.rfc-editor.org/rfc/rfc9110#section-2.5) viết: "HTTP's core semantics don't change between protocol versions", chỉ cách biểu diễn "on the wire" là đổi. Mục này xem số phiên bản hứa gì, cùng một request trông ra sao ở từng phiên bản, hai bên chọn phiên bản thế nào, và mỗi phiên bản dùng kết nối ra sao. Cách đóng khung chi tiết nằm ở các note sẽ viết: `network/application/http/version/1.1/`, `network/application/http/version/2/` và `network/application/http/version/3/`.

<div align="center">

| Phiên bản | Đặc tả | Thông điệp trên dây | Chạy trên |
|:---|:---|:---|:---|
| HTTP/0.9 | Dạng Simple-Request, RFC 1945 mục 4.1 | Một dòng `GET /path`, response chỉ có body | TCP |
| HTTP/1.0 | RFC 1945 (1996) | Text: dòng đầu, field, dòng trống, body | TCP |
| HTTP/1.1 | RFC 9112 (2022) | Text như HTTP/1.0, kết nối mặc định được giữ | TCP, hoặc TLS trên TCP |
| HTTP/2 | RFC 9113 (2022), thay RFC 7540 (2015) | Frame nhị phân, nhiều stream trên một kết nối | TCP, hoặc TLS trên TCP |
| HTTP/3 | RFC 9114 (2022) | Frame trên các stream của QUIC | QUIC |

</div>

### 9.1. Số phiên bản

Theo RFC 9110 mục 2.5, số phiên bản gồm hai chữ số cách nhau bởi dấu chấm. Chữ số đầu (major) chỉ cú pháp thông điệp. Chữ số sau (minor) là "the highest minor version within that major version to which the sender is conformant". Major tăng khi cú pháp thông điệp đổi tới mức không tương thích. Vì vậy HTTP/1.0 và HTTP/1.1 chung cú pháp, còn HTTP/2 đổi hẳn. HTTP/1.x ghi phiên bản trong dòng đầu theo ngữ pháp `HTTP-name "/" DIGIT "." DIGIT`, và "HTTP-version is case-sensitive" ([RFC 9112 mục 2.3](https://www.rfc-editor.org/rfc/rfc9112#section-2.3)). HTTP/2 không có dòng đầu, nên request của nó "implicitly have a protocol version of "2.0"" ([RFC 9113 mục 8.3.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.3.1)).

[RFC 9110 mục 6.2](https://www.rfc-editor.org/rfc/rfc9110#section-6.2) đặt quy tắc cho hai bên:

- **Client** "SHOULD send a request version equal to the highest version to which the client is conformant", với major không cao hơn major của server nếu biết.
- **Server** "SHOULD send a response version equal to the highest version to which the server is conformant that has a major version less than or equal to the one received in the request". Phiên bản trong response vì vậy nói server làm được gì, chứ không chép lại phiên bản của request.
- **Bên nhận** thấy minor cao hơn mức nó hỗ trợ thì xử lý thông điệp như minor cao nhất nó hỗ trợ trong cùng major.
- **505.** Server "can send a 505 (HTTP Version Not Supported) response if it wishes, for any reason, to refuse service of the client's major protocol version".

Lab dưới đây dùng chương trình gửi byte thô ở mục 2.5, mỗi ca một kết nối tới port 80. Ca 1 là `GET / HTTP/1.1` kèm `Host`. Mỗi ca sau chỉ đổi một thứ: phần phiên bản của dòng request, dòng `Host`, `Connection: keep-alive`, hay `http2` trong cấu hình nginx. Script in dòng status, field `Connection` và cách kết nối kết thúc. Ca không có dòng status thì nó in 32 byte đầu dạng hex. Sau đó là dòng access log, trong đó `proto` là phiên bản mà nginx đọc được, và dòng error log nếu có.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What nginx does with the HTTP version of a request line. Each case sends
# one request with raw.py on a new connection to port 80 of www.example.net
# and changes one input of case 1 (GET / HTTP/1.1 with Host): the version
# text, the Host line, Connection: keep-alive, or "http2" in nginx's config.
# It prints, on one line, the status line (or the first 32 bytes as hex
# when there is none), the Connection field and how the connection ended;
# then the access log line (proto= is the version text as nginx read it)
# and nginx's error log line. Needs no root:
#   unshare --user --map-root-user --net --mount bash ver_odd.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
echo '<h1>Example Net</h1>' > /run/www/index.html
site() {                                      # site on|off: the site on port 80, HTTP/2 (h2c) on or off
    cat <<EOF
log_format ver '\$request_method \$status proto="\$server_protocol"';
server {
    listen 80;
    http2 $1;
    server_name www.example.net;
    root /run/www;
    access_log /run/nginx/access.log ver;
}
EOF
}
send() {                                      # send LABEL [RAW_OPTIONS] < REQUEST
    echo "== $1"
    shift
    errors=$(wc -l < /run/nginx/error.log)
    : > /run/nginx/access.log
    ip netns exec laptop python3 raw.py www.example.net 80 --idle 0.3 "$@" |
        grep -E '^(HTTP/|Connection:|-- |00[01]0 )' | paste -sd '|' | sed 's/|/ | /g'
    for wait in $(seq 25); do                 # a lingering close logs when the laptop's FIN arrives
        [ -s /run/nginx/access.log ] && break
        sleep 0.02
    done
    sed 's/^/log: /' /run/nginx/access.log
    tail -n +$((errors + 1)) /run/nginx/error.log | grep -v 'keepalive connection' |
        sed -E 's/^[0-9/]+ [0-9:]+ \[([a-z]+)\] [0-9]+#[0-9]+: \*[0-9]+ /error: [\1] /; s/, client: .*//' || true
}
host='Host: www.example.net\r\n'

web_start < <(site on)
printf "GET / HTTP/1.1\r\n$host\r\n" | send '1 HTTP/1.1'
printf "GET / HTTP/1.2\r\n$host\r\n" | send '2 HTTP/1.2'
printf 'GET / HTTP/1.2\r\n\r\n' | send '3 HTTP/1.2 without Host'
printf "GET / HTTP/1.10\r\n$host\r\n" | send '4 HTTP/1.10'
printf "GET / HTTP/01.1\r\n$host\r\n" | send '5 HTTP/01.1'
printf "GET / http/1.1\r\n$host\r\n" | send '6 http/1.1'
printf "GET / HTTP/2.0\r\n$host\r\n" | send '7 HTTP/2.0'
printf "GET / HTTP/3.0\r\n$host\r\n" | send '8 HTTP/3.0'
printf 'GET /\r\n' | send '9 HTTP/0.9 GET /' --hex
printf 'HEAD /\r\n' | send '10 HTTP/0.9 HEAD /' --hex
printf "GET / HTTP/1.0\r\n$host\r\n" | send '11 HTTP/1.0'
printf "GET / HTTP/1.0\r\n${host}Connection: keep-alive\r\n\r\n" | send '12 HTTP/1.0, Connection: keep-alive'
printf 'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n' | send '13 HTTP/2 preface, http2 on' --hex
web_stop

web_start < <(site off)
printf 'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n' | send '14 HTTP/2 preface, http2 off'
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ver_odd.sh
# -> == 1 HTTP/1.1
# -> HTTP/1.1 200 OK\r\n | Connection: keep-alive\r\n | -- no data for 0.3 s, connection still open
# -> log: GET 200 proto="HTTP/1.1"
# -> == 2 HTTP/1.2
# -> HTTP/1.1 200 OK\r\n | Connection: keep-alive\r\n | -- no data for 0.3 s, connection still open
# -> log: GET 200 proto="HTTP/1.2"
# -> == 3 HTTP/1.2 without Host
# -> HTTP/1.1 400 Bad Request\r\n | Connection: close\r\n | -- server closed the connection
# -> log: GET 400 proto="HTTP/1.2"
# -> error: [info] client sent HTTP/1.1 request without "Host" header while reading client request headers
# -> == 4 HTTP/1.10
# -> HTTP/1.1 200 OK\r\n | Connection: keep-alive\r\n | -- no data for 0.3 s, connection still open
# -> log: GET 200 proto="HTTP/1.10"
# -> == 5 HTTP/01.1
# -> HTTP/1.1 400 Bad Request\r\n | Connection: close\r\n | -- server closed the connection
# -> log: - 400 proto=""
# -> error: [info] client sent invalid request while reading client request line
# -> == 6 http/1.1
# -> HTTP/1.1 400 Bad Request\r\n | Connection: close\r\n | -- server closed the connection
# -> log: - 400 proto="-"
# -> error: [info] client sent invalid request while reading client request line
# -> == 7 HTTP/2.0
# -> HTTP/1.1 505 HTTP Version Not Supported\r\n | Connection: close\r\n | -- server closed the connection
# -> log: - 505 proto=""
# -> error: [info] client sent invalid version while reading client request line
# -> == 8 HTTP/3.0
# -> HTTP/1.1 505 HTTP Version Not Supported\r\n | Connection: close\r\n | -- server closed the connection
# -> log: - 505 proto=""
# -> error: [info] client sent invalid version while reading client request line
# -> == 9 HTTP/0.9 GET /
# -> 0000  3c 68 31 3e 45 78 61 6d 70 6c 65 20 4e 65 74 3c  <h1>Example Net< | 0010  2f 68 31 3e 0a                                   /h1>. | -- server closed the connection
# -> log: GET 200 proto="-"
# -> == 10 HTTP/0.9 HEAD /
# -> 0000  3c 68 74 6d 6c 3e 0d 0a 3c 68 65 61 64 3e 3c 74  <html>..<head><t | 0010  69 74 6c 65 3e 34 30 30 20 42 61 64 20 52 65 71  itle>400 Bad Req | -- server closed the connection
# -> log: - 400 proto="-"
# -> error: [info] client sent invalid method in HTTP/0.9 request while reading client request line
# -> == 11 HTTP/1.0
# -> HTTP/1.1 200 OK\r\n | Connection: close\r\n | -- server closed the connection
# -> log: GET 200 proto="HTTP/1.0"
# -> == 12 HTTP/1.0, Connection: keep-alive
# -> HTTP/1.1 200 OK\r\n | Connection: keep-alive\r\n | -- no data for 0.3 s, connection still open
# -> log: GET 200 proto="HTTP/1.0"
# -> == 13 HTTP/2 preface, http2 on
# -> 0000  00 00 12 04 00 00 00 00 00 00 03 00 00 00 80 00  ................ | 0010  04 00 01 00 00 00 05 00 ff ff ff 00 00 04 08 00  ................ | -- no data for 0.3 s, connection still open
# -> error: [info] client prematurely closed connection while processing HTTP/2 connection
# -> == 14 HTTP/2 preface, http2 off
# -> HTTP/1.1 400 Bad Request\r\n | Connection: close\r\n | -- server closed the connection
# -> log: - 400 proto="-"
# -> error: [info] client sent invalid request while reading client request line
```

</details>

nginx đọc phần phiên bản bằng một máy trạng thái trong parser của dòng request ([ngx_http_parse.c dòng 665-835](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L665-L835)). Nó nhận chữ `H` hoa, rồi `TTP/`, rồi major và minor. Xong, nó lưu phiên bản dưới dạng `major * 1000 + minor` ([dòng 845](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L845)), nên HTTP/1.0 là 1000 và HTTP/1.1 là 1001 ([ngx_http_request.h dòng 24-28](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.h#L24-L28)). Ca 1 tới 12 rơi vào năm nhóm:

- **HTTP/1.2 và HTTP/1.10 được coi như HTTP/1.1.** Minor được đọc tới ba chữ số ([ngx_http_parse.c dòng 780-805](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L780-L805)). 1.2 thành 1002, lớn hơn 1001, nên mọi kiểm tra "từ 1.1 trở lên" đều qua. Đó là quy tắc minor cao hơn của RFC 9110 mục 6.2, và nginx trả `HTTP/1.1` như ca 1. Ca 3 cho thấy 1.2 cũng chịu quy tắc `Host` của 1.1: thiếu `Host` thì nhận 400 ([ngx_http_request.c dòng 2014-2019](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L2014-L2019)). `HTTP/1.10` sai ngữ pháp một chữ số của RFC 9112 mục 2.3, nhưng nginx vẫn nhận.
- **`HTTP/01.1` và `http/1.1` nhận 400.** Chữ số major đầu tiên phải từ 1 tới 9 ([ngx_http_parse.c dòng 736-739](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L736-L739)), và chỉ chữ `H` hoa mới mở đầu phần phiên bản. RFC 9112 mục 2.3 cũng không cho hai dạng này. [RFC 1945 mục 3.1](https://www.rfc-editor.org/rfc/rfc1945#section-3.1) thì từng viết "Leading zeros should be ignored by recipients".
- **`HTTP/2.0` và `HTTP/3.0` nhận 505.** Major lớn hơn 1 cho lỗi "invalid version" ([ngx_http_parse.c dòng 743-745](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L743-L745)). nginx đổi lỗi đó thành 505, còn mọi lỗi khác của dòng request thành 400 ([ngx_http_request.c dòng 1236-1241](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1236-L1241)). Đó là câu 505 của RFC 9110 mục 6.2. HTTP/2 và HTTP/3 không có dòng request, nên `HTTP/2.0` trong một dòng request kiểu 1.x chỉ là thông điệp HTTP/1 với major lạ.
- **HTTP/0.9: response chỉ có body.** Dòng `GET /` không có phiên bản là dạng Simple-Request của [RFC 1945 mục 4.1](https://www.rfc-editor.org/rfc/rfc1945#section-4.1). Dòng kết thúc ngay sau URI thì parser đặt minor là 9 ([ngx_http_parse.c dòng 665-675](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L665-L675)), nên phiên bản là 9, hằng `NGX_HTTP_VERSION_9` ([ngx_http_request.h dòng 24](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.h#L24)). nginx bỏ qua phần field ([ngx_http_request.c dòng 1199-1210](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L1199-L1210)), và header filter không viết dòng status hay field nào ([ngx_http_header_filter_module.c dòng 186-188](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L186-L188)). Các byte nhận về chính là trang `<h1>Example Net</h1>\n`, rồi server đóng kết nối. `HEAD /` không có phiên bản nhận 400, vì Simple-Request chỉ có GET ([ngx_http_parse.c dòng 848-850](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L848-L850)), và trang lỗi cũng đi không có dòng status. [RFC 9112 phụ lục C.1](https://www.rfc-editor.org/rfc/rfc9112#appendix-C.1) viết rằng server có virtual host theo tên "ought to disable support for HTTP/0.9", vì request 0.9 không có `Host`. nginx 1.30.9 vẫn trả lời nó.
- **HTTP/1.0 nhận `HTTP/1.1 200 OK`.** Đây là câu hỏi mục 6.3 để lại. Dòng status của nginx luôn là `HTTP/1.1` ([ngx_http_header_filter_module.c dòng 447-448](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_header_filter_module.c#L447-L448)). nginx tuân theo HTTP/1.1, và major của request là 1, nên theo RFC 9110 mục 6.2 nó trả phiên bản cao nhất nó tuân theo trong major 1. Client 1.0 vẫn đọc được response, vì thông điệp HTTP/1.1 được dựng sao cho "it can be interpreted as a valid HTTP/1.0 message if all of the newer features are ignored" (RFC 9112 mục 2.3). Phiên bản của request vẫn quyết định việc giữ kết nối. Request 1.0 không có `Connection` thì nginx không giữ kết nối ([ngx_http_core_module.c dòng 848-851](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L848-L851)), nên gửi `Connection: close` rồi đóng. Thêm `Connection: keep-alive` thì nginx giữ kết nối ([dòng 857-858](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L857-L858)), đúng gạch đầu dòng thứ ba của [RFC 9112 mục 9.3](https://www.rfc-editor.org/rfc/rfc9112#section-9.3).

Ca 13 và 14 gửi preface của HTTP/2, và mục 9.3 giải thích chúng.

### 9.2. Cùng một GET theo năm cách

Lab dưới đây cho curl trên laptop lấy cùng `GET /` của `www.example.net` theo năm cách:

- HTTP/1.0 và HTTP/1.1 trên port 80.
- HTTP/2 trên TCP không mã hóa, gọi là h2c, với prior knowledge: curl biết trước server nói HTTP/2.
- HTTP/2 trên TLS, gọi là h2, chọn bằng ALPN trên port 443.
- HTTP/1.1 kèm lời mời nâng lên h2c bằng field `Upgrade`.

nginx bật `http2 on` cho cả hai port. Mỗi cách được capture ở laptop bằng chương trình capture của mục 2.4. Chương trình Python thứ hai đọc file pcap và in từng kết nối TCP: số segment và số byte dữ liệu mỗi chiều, bên nào gửi FIN trước, và mỗi bên đã gửi gì. Với HTTP/1.x, nó in phần đầu của request, hay dòng status và field `Connection` của response. Với HTTP/2, nó in preface và danh sách frame, mỗi frame ghi kiểu, stream và độ dài payload. Với port 443, nó in extension ALPN của ClientHello, rồi nhờ sharkd giải mã TLS bằng key log mà curl ghi. Lệnh cuối giải mã giá trị `HTTP2-Settings` của cách thứ năm.

<details>
<summary>Code (ver_wire.sh)</summary>

```bash
#!/bin/bash
# The same GET / of www.example.net, made by curl on the laptop in five
# ways: HTTP/1.0, HTTP/1.1, HTTP/2 over cleartext TCP with prior knowledge
# (h2c, port 80), HTTP/2 over TLS chosen by ALPN (h2, port 443), and
# HTTP/1.1 with an offer to upgrade to h2c (curl --http2 on an http URL).
# nginx serves HTTP/1.x and h2c on port 80 and h2 or HTTP/1.x over TLS on
# port 443 ("http2 on"). Each way is captured at the laptop into
# ver_<way>.pcap and summarized by ver_pcap.py, after the version and
# status curl reports. The TLS keys of the h2 way go to ver_h2.keys. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash ver_wire.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
cat > /run/www/index.html <<'EOF'
<!DOCTYPE html>
<title>Example Net</title>
<h1>Example Net</h1>
<p>Network services for small offices and shops.</p>
EOF
web_start <<'EOF'
server {
    listen 80;
    listen 443 ssl;
    http2 on;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    root /run/www;
}
EOF
echo "index.html: $(wc -c < /run/www/index.html) bytes"

way() {                                       # way NAME CURL_OPTIONS URL
    name=$1
    shift
    echo "== $name: curl $*"
    ./capture laptop:eth0 600 ver_$name.pcap & capture=$!
    sleep 0.2
    ip netns exec laptop env SSLKEYLOGFILE=${keys:-/dev/null} curl -s -o /dev/null --cacert /run/tls/root.pem \
        -w 'curl: http_version %{http_version}, response_code %{response_code}, size_download %{size_download}\n' "$@"
    wait $capture
    python3 ver_pcap.py ver_$name.pcap $keys
}
keys=
way h10 --http1.0 http://www.example.net/
way h11 --http1.1 http://www.example.net/
way h2c --http2-prior-knowledge http://www.example.net/
keys=ver_h2.keys
: > $keys                                     # curl appends to the key log
way h2 --http2 https://www.example.net/
keys=
way upg --http2 http://www.example.net/
web_stop
```

</details>

<details>
<summary>Code (ver_pcap.py)</summary>

```python
#!/usr/bin/env python3
# Summarize the HTTP connections of one capture made at the laptop by
# capture.cpp: per TCP connection, the segments and payload bytes each way,
# which side sent the first FIN, and what each side sent: the request head,
# or the status line and Connection field of the response, or, when the
# laptop's bytes start with the HTTP/2 connection preface, the preface and
# one name per HTTP/2 frame (type[stream] payload length, and the
# identifier=value pairs of a SETTINGS frame). For port 443 it
# also prints the ALPN extension of the ClientHello. With a key log written
# by curl (SSLKEYLOGFILE), sharkd decrypts the TLS application data first;
# without one, the TLS bytes are shown as records (content type and length;
# level and description for an alert).
#   python3 ver_pcap.py ver_h11.pcap
#   python3 ver_pcap.py ver_h2.pcap ver_h2.keys
import base64
import json
import os
import struct
import subprocess
import sys

laptop = '192.168.1.10'
preface = b'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n'
frame_types = ['DATA', 'HEADERS', 'PRIORITY', 'RST_STREAM', 'SETTINGS', 'PUSH_PROMISE',
               'PING', 'GOAWAY', 'WINDOW_UPDATE', 'CONTINUATION']


def show(data):
    out = []
    for b in data:
        if b == 0x0d:
            out.append('\\r')
        elif b == 0x0a:
            out.append('\\n')
        elif 0x20 <= b < 0x7f:
            out.append(chr(b))
        else:
            out.append('\\x%02x' % b)
    return ''.join(out)


def h2_frames(data):                          # names of the HTTP/2 frames in data
    names = []
    while len(data) >= 9:
        size = int.from_bytes(data[0:3], 'big')
        kind = data[3]
        stream = int.from_bytes(data[5:9], 'big') & 0x7fffffff
        name = frame_types[kind] if kind < len(frame_types) else 'type%d' % kind
        if kind == 4 and data[4] & 1:
            name += '(ACK)'
        name = '%s[%d] %d' % (name, stream, size)
        if kind == 4 and size:                # SETTINGS parameters: identifier=value
            body = data[9:9 + size]
            name += ' (%s)' % ' '.join('%d=%d' % (int.from_bytes(body[i:i + 2], 'big'),
                                                  int.from_bytes(body[i + 2:i + 6], 'big'))
                                       for i in range(0, size, 6))
        names.append(name)
        data = data[9 + size:]
    return names


def tls_records(data):                       # the TLS records in data, one name each
    names = []
    kinds = {20: 'change_cipher_spec', 21: 'alert', 22: 'handshake', 23: 'application_data'}
    while len(data) >= 5:
        size = int.from_bytes(data[3:5], 'big')
        name = '%s(%d) %d' % (kinds.get(data[0], 'type'), data[0], size)
        if data[0] == 21 and size == 2:
            name += ': level %d description %d' % (data[5], data[6])
        names.append(name)
        data = data[5 + size:]
    return 'TLS records: ' + ', '.join(names)


def hello_alpn(data):                         # the ALPN extension of the ClientHello at the start of data
    if data[:1] != b'\x16' or data[5:6] != b'\x01':
        return None
    pos = 5 + 4 + 2 + 32                      # record header, handshake header, version, random
    pos += 1 + data[pos]                      # session id
    pos += 2 + int.from_bytes(data[pos:pos + 2], 'big')   # cipher suites
    pos += 1 + data[pos]                      # compression methods
    end = pos + 2 + int.from_bytes(data[pos:pos + 2], 'big')
    pos += 2
    while pos + 4 <= end:
        kind = int.from_bytes(data[pos:pos + 2], 'big')
        size = int.from_bytes(data[pos + 2:pos + 4], 'big')
        if kind == 16:                        # application_layer_protocol_negotiation
            ext = data[pos:pos + 4 + size]
            names = []
            i = 6
            while i < len(ext):
                names.append(ext[i + 1:i + 1 + ext[i]].decode())
                i += 1 + ext[i]
            return '%s = %s' % (ext.hex(' '), ', '.join(names))
        pos += 4 + size
    return 'none'


def what(data, h2):                           # what one side sent, in one line
    if data.startswith(preface):
        return '%s (%d B), %s' % (show(preface), len(preface), ', '.join(h2_frames(data[len(preface):])))
    if h2:
        return ', '.join(h2_frames(data))
    if data[:1] in (b'\x15', b'\x16') and data[1:2] == b'\x03':
        return tls_records(data)
    if data.startswith(b'HTTP/'):            # a response: status line and Connection field
        head = data.split(b'\r\n\r\n')[0].split(b'\r\n')
        conn = [h for h in head if h.lower().startswith(b'connection:')]
        return show(b'\r\n'.join(head[:1] + conn) + b'\r\n')
    return show(data.split(b'\r\n\r\n')[0] + b'\r\n\r\n')


def read_pcap(name):                          # TCP segments as (frame, src, sport, dst, dport, flags, payload)
    raw = open(name, 'rb').read()
    pos = 24
    segs = []
    frame_no = 0
    while pos + 16 <= len(raw):
        frame_no += 1
        caplen = struct.unpack('<I', raw[pos + 8:pos + 12])[0]
        frame = raw[pos + 16:pos + 16 + caplen]
        pos += 16 + caplen
        if frame[12:14] != b'\x08\x00' or frame[23] != 6:
            continue                          # IPv4 + TCP only
        ihl = (frame[14] & 0x0f) * 4
        total = struct.unpack('!H', frame[16:18])[0]
        tcp = frame[14 + ihl:14 + total]
        src = '.'.join(str(b) for b in frame[26:30])
        dst = '.'.join(str(b) for b in frame[30:34])
        sport, dport = struct.unpack('!HH', tcp[0:4])
        off = (tcp[12] >> 4) * 4
        segs.append((frame_no, src, sport, dst, dport, tcp[13], tcp[off:]))
    return segs


def decrypt(pcap, keys, stream, ups):         # decrypted (laptop bytes, web bytes) of tcp.stream
    reqs = [
        {'jsonrpc': '2.0', 'id': 1, 'method': 'setconf',
         'params': {'name': 'tls.keylog_file', 'value': os.path.abspath(keys)}},
        {'jsonrpc': '2.0', 'id': 2, 'method': 'load', 'params': {'file': os.path.abspath(pcap)}},
        {'jsonrpc': '2.0', 'id': 3, 'method': 'follow',
         'params': {'follow': 'TLS', 'filter': 'tcp.stream eq %d' % stream}},
    ]
    text = '\n'.join(json.dumps(r) for r in reqs) + '\n'
    out = subprocess.run(['sharkd', '-'], input=text, capture_output=True, text=True).stdout
    result = json.loads(out.strip().split('\n')[-1])['result']
    up, down = b'', b''
    for p in result['payloads']:              # n: the frame that carried the record
        if p['n'] in ups:
            up += base64.b64decode(p['d'])
        else:
            down += base64.b64decode(p['d'])
    return up, down


def main():
    pcap = sys.argv[1]
    keys = sys.argv[2] if len(sys.argv) > 2 else None
    conns = {}
    ups = set()                               # frames sent by the laptop
    for frame_no, src, sport, dst, dport, flags, data in read_pcap(pcap):
        if src == laptop:
            ups.add(frame_no)
            key, way = (sport, dport), 'up'
        else:
            key, way = (dport, sport), 'down'
        c = conns.setdefault(key, {'up': [0, 0, 0, b''], 'down': [0, 0, 0, b''], 'fin': None})
        c[way][0] += 1
        c[way][1] += len(data) > 0
        c[way][2] += len(data)
        c[way][3] += data
        if flags & 0x01 and not c['fin']:
            c['fin'] = 'laptop' if way == 'up' else 'web'
    print('tcp connections: %d' % len(conns))
    for n, (key, c) in enumerate(conns.items()):
        print('conn %d to port %d, first FIN from %s' % (n + 1, key[1], c['fin']))
        for way, name in (('up', 'laptop->web'), ('down', 'web->laptop')):
            print('  %s: %d segments, %d with data, %d B of data' % ((name,) + tuple(c[way][0:3])))
        up, down = c['up'][3], c['down'][3]
        if key[1] == 443:
            print('  ClientHello ALPN extension: %s' % hello_alpn(up))
        if keys and key[1] == 443:
            up, down = decrypt(pcap, keys, n, ups)
            print('  decrypted application data: laptop->web %d B, web->laptop %d B' % (len(up), len(down)))
        h2 = up.startswith(preface)
        print('  laptop sent: ' + what(up, h2))
        print('  web sent:    ' + what(down, h2))


if __name__ == '__main__':
    main()
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash ver_wire.sh
# -> index.html: 117 bytes
# -> == h10: curl --http1.0 http://www.example.net/
# -> curl: http_version 1.1, response_code 200, size_download 117
# -> tcp connections: 1
# -> conn 1 to port 80, first FIN from web
# ->   laptop->web: 5 segments, 1 with data, 79 B of data
# ->   web->laptop: 5 segments, 1 with data, 349 B of data
# ->   laptop sent: GET / HTTP/1.0\r\nHost: www.example.net\r\nUser-Agent: curl/7.81.0\r\nAccept: */*\r\n\r\n
# ->   web sent:    HTTP/1.1 200 OK\r\nConnection: close\r\n
# -> == h11: curl --http1.1 http://www.example.net/
# -> curl: http_version 1.1, response_code 200, size_download 117
# -> tcp connections: 1
# -> conn 1 to port 80, first FIN from laptop
# ->   laptop->web: 6 segments, 1 with data, 79 B of data
# ->   web->laptop: 4 segments, 1 with data, 354 B of data
# ->   laptop sent: GET / HTTP/1.1\r\nHost: www.example.net\r\nUser-Agent: curl/7.81.0\r\nAccept: */*\r\n\r\n
# ->   web sent:    HTTP/1.1 200 OK\r\nConnection: keep-alive\r\n
# -> == h2c: curl --http2-prior-knowledge http://www.example.net/
# -> curl: http_version 2, response_code 200, size_download 117
# -> tcp connections: 1
# -> conn 1 to port 80, first FIN from laptop
# ->   laptop->web: 11 segments, 5 with data, 114 B of data
# ->   web->laptop: 9 segments, 3 with data, 291 B of data
# ->   laptop sent: PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n (24 B), SETTINGS[0] 18 (3=100 4=33554432 2=0), WINDOW_UPDATE[0] 4, HEADERS[1] 32, SETTINGS(ACK)[0] 0
# ->   web sent:    SETTINGS[0] 18 (3=128 4=65536 5=16777215), WINDOW_UPDATE[0] 4, SETTINGS(ACK)[0] 0, HEADERS[1] 107, DATA[1] 117
# -> == h2: curl --http2 https://www.example.net/
# -> curl: http_version 2, response_code 200, size_download 117
# -> tcp connections: 1
# -> conn 1 to port 443, first FIN from laptop
# ->   laptop->web: 14 segments, 8 with data, 845 B of data
# ->   web->laptop: 9 segments, 5 with data, 2310 B of data
# ->   ClientHello ALPN extension: 00 10 00 0e 00 0c 02 68 32 08 68 74 74 70 2f 31 2e 31 = h2, http/1.1
# ->   decrypted application data: laptop->web 114 B, web->laptop 291 B
# ->   laptop sent: PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n (24 B), SETTINGS[0] 18 (3=100 4=33554432 2=0), WINDOW_UPDATE[0] 4, HEADERS[1] 32, SETTINGS(ACK)[0] 0
# ->   web sent:    SETTINGS[0] 18 (3=128 4=65536 5=16777215), WINDOW_UPDATE[0] 4, SETTINGS(ACK)[0] 0, HEADERS[1] 107, DATA[1] 117
# -> == upg: curl --http2 http://www.example.net/
# -> curl: http_version 1.1, response_code 200, size_download 117
# -> tcp connections: 1
# -> conn 1 to port 80, first FIN from laptop
# ->   laptop->web: 6 segments, 1 with data, 172 B of data
# ->   web->laptop: 4 segments, 1 with data, 354 B of data
# ->   laptop sent: GET / HTTP/1.1\r\nHost: www.example.net\r\nUser-Agent: curl/7.81.0\r\nAccept: */*\r\nConnection: Upgrade, HTTP2-Settings\r\nUpgrade: h2c\r\nHTTP2-Settings: AAMAAABkAAQCAAAAAAIAAAAA\r\n\r\n
# ->   web sent:    HTTP/1.1 200 OK\r\nConnection: keep-alive\r\n
python3 -c "import base64; b = base64.urlsafe_b64decode('AAMAAABkAAQCAAAAAAIAAAAA'); print(' '.join('%d=%d' % (int.from_bytes(b[i:i + 2], 'big'), int.from_bytes(b[i + 2:i + 6], 'big')) for i in range(0, len(b), 6)))"
# -> 3=100 4=33554432 2=0
```

</details>

Hình dưới đây đặt request của cách HTTP/1.1 và cách h2 cạnh nhau trong Wireshark.

<p align="center">
  <img src="images/http_versions.svg" alt="Hai cửa sổ Wireshark. Trên: ver_h11.pcap, frame 4 là GET / HTTP/1.1, cây chi tiết có Request Method GET, Request URI / và Host www.example.net được tô. Dưới: ver_h2.pcap giải mã bằng key log, frame 12 là HEADERS[1]: GET /, cây chi tiết có sáu header, trong đó :method GET, :path /, :scheme https và :authority www.example.net được tô">
</p>

- **Cùng nội dung, khác dạng trên dây.** Cả năm cách đều nhận đủ 117 byte của trang (`size_download 117`), và HTTP/2 chở chúng trong frame `DATA[1] 117`. Request HTTP/1.x là 79 byte text: dòng request, ba field và dòng trống. HTTP/2 gửi cùng request trong frame `HEADERS[1]` có payload 32 byte. Trong hình, bốn pseudo-header `:method`, `:path`, `:scheme` và `:authority` thay cho dòng request và `Host`, như mục 2.2 đã nói. Payload ngắn vì field được nén bằng HPACK, chủ đề của note `network/application/http/version/2/hpack/`.
- **curl báo `http_version 1.1` cho cả cách HTTP/1.0.** curl đọc phiên bản từ dòng status của response ([lib/http.c dòng 4252-4264](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L4252-L4264)), không từ request nó gửi. Mà nginx luôn viết `HTTP/1.1` (mục 9.1).
- **HTTP/1.0 đóng kết nối, HTTP/1.1 giữ.** Với 1.0, response mang `Connection: close`, và web server gửi FIN trước. Response này ngắn hơn bản của 1.1, vì `close` ngắn hơn `keep-alive`. Với 1.1, nginx giữ kết nối, và FIN đầu tiên đến từ laptop khi curl thoát.
- **h2c và h2 gửi cùng các byte HTTP/2.** Dòng `laptop sent` và `web sent` của hai cách giống hệt nhau, và phần đã giải mã của h2 đúng bằng 114 và 291 byte của h2c. TLS chỉ bọc các byte đó. Trên dây, h2 tốn 845 và 2310 byte, vì có thêm bắt tay TLS, chứng chỉ và header 5 byte của mỗi record.

Mỗi frame HTTP/2 có 9 byte header cố định, theo sau là payload ([RFC 9113 mục 4.1](https://www.rfc-editor.org/rfc/rfc9113#section-4.1)). Lệnh dưới đây cộng preface 24 byte với các frame của chiều laptop, rồi cộng các frame của chiều web. Nó cũng tính phần đầu của response HTTP/1.1, bằng 354 byte trừ 117 byte trang.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(24 + (9 + 18) + (9 + 4) + (9 + 32) + (9 + 0), (9 + 18) + (9 + 4) + 9 + (9 + 107) + (9 + 117), 354 - 117)'
# -> 114 291 237
```

</details>

Phần đầu của response trong HTTP/2 là frame HEADERS có payload 107 byte, so với 237 byte text của HTTP/1.1.

**Mỗi bên mở đầu bằng SETTINGS.** Dòng `laptop sent` và `web sent` của cách h2c và h2 cho thấy thứ tự frame. Client gửi preface rồi SETTINGS. Server cũng gửi SETTINGS trước mọi frame khác ([RFC 9113 mục 3.4](https://www.rfc-editor.org/rfc/rfc9113#section-3.4)). Mỗi cặp số là mã thông số và giá trị ([RFC 9113 mục 6.5.2](https://www.rfc-editor.org/rfc/rfc9113#section-6.5.2)). Mã 3 là số stream đồng thời tối đa mà bên gửi cho phép: curl cho 100, nginx cho 128. Mã 4 là cửa sổ flow control ban đầu của mỗi stream. Mã 5 là payload frame lớn nhất mà bên gửi chịu nhận. Cặp `2=0` là curl tắt server push. Các frame còn lại thuộc note HTTP/2.

**Số segment qua 20 lần chạy.** Output đầu mục này là một lần chạy, trong đó chiều web về laptop có 9 segment ở cả h2c lẫn h2. Ở hai cách này, số segment đổi giữa các lần chạy, dù các byte HTTP/2 giữ nguyên. Script dưới đây chạy lại lab đầu mục này 20 lần và giữ capture của hai cách đó. Chương trình Python thứ nhất đếm số lần gặp mỗi dòng tóm tắt. Chương trình thứ hai viết mỗi capture thành một dãy segment, rồi đếm số lần gặp mỗi dãy.

<details>
<summary>Code (ver_runs.sh)</summary>

```bash
#!/bin/bash
# Run the five-ways lab ver_wire.sh N times (default 20) and keep what each
# run left behind in ver_runs/: the lab's output (N.out) and the captures
# of the h2c and h2 ways (N_h2c.pcap, N_h2.pcap). ver_tally.py and
# ver_split.py read them.
# Needs ./capture (capture.cpp) and no root:
#   bash ver_runs.sh 20
runs=${1:-20}
mkdir -p ver_runs
for i in $(seq $runs); do
    unshare --user --map-root-user --net --mount bash ver_wire.sh > ver_runs/$i.out 2>&1
    cp ver_h2c.pcap ver_runs/${i}_h2c.pcap
    cp ver_h2.pcap ver_runs/${i}_h2.pcap
done
echo "runs: $runs"
```

</details>

<details>
<summary>Code (ver_tally.py)</summary>

```python
#!/usr/bin/env python3
# Count what changes between the runs of ver_wire.sh that ver_runs.sh kept:
# for each way and direction, the number of runs with each distinct
# (segments, segments with data, bytes of data) of ver_pcap.py's summary,
# and the side that sent the first FIN. A line with the count of all runs
# did not change.
#   python3 ver_tally.py ver_runs
import collections
import os
import re
import sys

folder = sys.argv[1]
names = sorted(int(x[:-4]) for x in os.listdir(folder) if x.endswith('.out'))
seen = collections.defaultdict(collections.Counter)
for i in names:
    way = None
    for line in open(os.path.join(folder, '%d.out' % i)):
        m = re.match(r'== (\w+):', line)
        if m:
            way = m.group(1)
        m = re.match(r'conn \d+ to port \d+, first FIN from (\w+)', line)
        if m:
            seen[(way, 'first FIN from')][m.group(1)] += 1
        m = re.match(r'  (\S+): (\d+) segments, (\d+) with data, (\d+) B of data', line)
        if m:
            seen[(way, m.group(1))]['%s segments, %s with data, %s B' % m.groups()[1:]] += 1
print('runs: %d' % len(names))
print('way  what            runs  value')
for (way, what), values in seen.items():
    for value, n in sorted(values.items()):
        print('%-4s %-15s %4d  %s' % (way, what, n, value))
```

</details>

<details>
<summary>Code (ver_split.py)</summary>

```python
#!/usr/bin/env python3
# Show how the segments of the h2c and h2 ways of ver_wire.sh differ from
# run to run, from the captures kept in a folder as N_h2c.pcap and
# N_h2.pcap (ver_runs.sh, ver_debug.sh). Segments are tokens in capture
# order: SA the SYN+ACK, a a pure ACK, F a FIN, [...] a segment with data
# (for h2c the HTTP/2 frames in it, for h2 its length); an L in front marks
# a segment of the laptop.
#   h2c lines: run; segments of the web server; each with the number of
#            the laptop's bytes it acknowledges (105 = preface 24, SETTINGS
#            27, WINDOW_UPDATE 13 and HEADERS 41; 115 = also curl's
#            SETTINGS(ACK) 9 and the FIN 1); segments of the laptop; when
#            curl sent its four data segments, in us after the first; when
#            the web server's data segments and curl's SETTINGS(ACK) passed
#            the laptop, in us after the first web data segment. With N.log
#            (the "recv: fd" and "writev" lines of nginx's debug log) a
#            second line gives the bytes of each recv() and writev() of
#            nginx, in order.
#   h2 lines: run; segments of the web server; the length of its
#            handshake flight (ServerHello to Finished); both sides from
#            curl's Finished (L[80], with change_cipher_spec) to curl's
#            SETTINGS(ACK) record (L[31]): curl's HTTP/2 records L[46]
#            preface, L[49] SETTINGS, L[35] WINDOW_UPDATE, L[63] HEADERS,
#            the web server's [287] [287] NewSessionTicket, [187]
#            SETTINGS, WINDOW_UPDATE, SETTINGS(ACK) and HEADERS, [148] DATA;
#            both sides from curl's close_notify alert (L[24]) on; the
#            laptop's segment count. A pure ACK or FIN of the web server
#            shows in brackets the laptop segment up to which it
#            acknowledges: (24) the alert, (FIN) the laptop's FIN.
#   count:   the number of runs for each distinct value
#   python3 ver_split.py ver_runs
import collections
import os
import re
import struct
import sys

laptop = '192.168.1.10'
frame_types = ['DATA', 'HEADERS', 'PRIORITY', 'RST_STREAM', 'SETTINGS', 'PUSH_PROMISE',
               'PING', 'GOAWAY', 'WINDOW_UPDATE', 'CONTINUATION']
settings_ack = bytes.fromhex('000000040100000000')


def segments(name):                           # (time, from laptop, flags, seq, ack, payload)
    raw = open(name, 'rb').read()
    pos = 24
    out = []
    while pos + 16 <= len(raw):
        sec, nsec, caplen = struct.unpack('<III', raw[pos:pos + 12])
        frame = raw[pos + 16:pos + 16 + caplen]
        pos += 16 + caplen
        if frame[12:14] != b'\x08\x00' or frame[23] != 6:
            continue
        ihl = (frame[14] & 0x0f) * 4
        total = struct.unpack('!H', frame[16:18])[0]
        tcp = frame[14 + ihl:14 + total]
        seq, ack = struct.unpack('!II', tcp[4:12])
        up = '.'.join(str(b) for b in frame[26:30]) == laptop
        out.append((sec + nsec / 1e9, up, tcp[13], seq, ack, tcp[(tcp[12] >> 4) * 4:]))
    return out


def frames(data):                             # names of the HTTP/2 frames in data
    names = []
    while len(data) >= 9:
        size = int.from_bytes(data[0:3], 'big')
        name = frame_types[data[3]]
        if data[3] == 4 and data[4] & 1:
            name += '(ACK)'
        names.append(name)
        data = data[9 + size:]
    return names


def token(seg, h2):
    _, up, flags, _, _, data = seg
    if flags & 0x02:
        text = 'SA'
    elif flags & 0x01:
        text = 'F'
    elif not data:
        text = 'a'
    elif h2 and not data.startswith(b'PRI'):
        text = '[%s]' % ' '.join(frames(data))
    else:
        text = '[%d]' % len(data)
    if up:
        return 'L' + text
    return text


def h2c_run(name, log):
    segs = segments(name)
    base = segs[0][3] + 1                     # sequence number of the laptop's first byte
    web = [s for s in segs if not s[1]]
    seq = ' '.join(token(s, True) + ('' if s[2] & 0x02 else str(s[4] - base)) for s in web)
    data = [s for s in web if s[5]]
    t0 = data[0][0]
    curl_ack = [s for s in segs if s[1] and s[5] == settings_ack][0]
    times = ' '.join('%+.0f' % ((s[0] - t0) * 1e6) for s in data)
    times += ' / %+.0f' % ((curl_ack[0] - t0) * 1e6)
    sent = [s[0] for s in segs if s[1] and s[5]][:4]
    curl = ' '.join('%+.0f' % ((t - sent[0]) * 1e6) for t in sent)
    line = '%-3d %-80s %-3d %-15s %s' % (len(web), seq, len(segs) - len(web), curl, times)
    if os.path.exists(log):
        steps = []
        for x in open(log):
            m = re.search(r'(recv): fd:\d+ (\d+) of|(writev): (\d+) of', x)
            steps.append(' '.join(g for g in m.groups() if g))
        line += '\n         nginx: ' + ', '.join(steps)
    acks = ' '.join(str(s[4] - base) for s in web if not s[5] and not s[2] & 0x03)
    return line, '%d: %s' % (len(web), ' '.join(token(s, True) for s in web)), acks, len(segs) - len(web)


def h2_run(name):
    segs = segments(name)
    web = [s for s in segs if not s[1]]
    ends = {s[3] + len(s[5]): str(len(s[5])) for s in segs if s[1] and s[5]}
    fin = [s for s in segs if s[1] and s[2] & 0x01][0]
    ends[fin[3] + 1] = 'FIN'
    first = [i for i, s in enumerate(segs) if s[1] and len(s[5]) == 80][0]
    end = [i for i, s in enumerate(segs) if s[1] and len(s[5]) == 31][0]
    alert = [i for i, s in enumerate(segs) if s[1] and len(s[5]) == 24][-1]
    tokens = []
    for s in segs:
        text = token(s, False)
        if not s[1] and not s[5]:
            text += '(%s)' % ends.get(s[4], '?')
        tokens.append(text)
    flight = str(len([s for s in web if s[5]][0][5]))
    line = '%-3d %-5s %-68s %-32s %d' % (len(web), flight, ' '.join(tokens[first:end + 1]),
                                         ' '.join(tokens[alert:]), len(segs) - len(web))
    sizes = ' '.join(str(len(s[5])) for s in web if s[5])
    return line, sizes, ' '.join(tokens[first:end + 1]), ' '.join(tokens[alert:])


def counted(title, values):
    print('count  ' + title)
    for value, n in sorted(collections.Counter(values).items()):
        print('%5d  %s' % (n, value))


def main():
    folder = sys.argv[1]
    runs = sorted(int(x.split('_')[0]) for x in os.listdir(folder) if x.endswith('_h2c.pcap'))
    print('h2c run  web  segments of the web server, each with the laptop bytes it acknowledges'
          '         laptop  curl            web / SETTINGS(ACK)')
    h2c = []
    for i in runs:
        line, seq, acks, up = h2c_run(os.path.join(folder, '%d_h2c.pcap' % i),
                                      os.path.join(folder, '%d.log' % i))
        print('%-8d %s' % (i, line))
        h2c.append((seq, acks, up))
    counted('h2c web segments', [s for s, _, _ in h2c])
    counted('h2c laptop bytes acknowledged by the pure ACKs of the web server', [a for _, a, _ in h2c])
    counted('h2c laptop segments', [u for _, _, u in h2c])
    if not os.path.exists(os.path.join(folder, '%d_h2.pcap' % runs[0])):
        return
    print('h2 run   web flight from curl\'s Finished to its SETTINGS(ACK) record                    '
          'from its close_notify alert on    laptop')
    h2 = []
    for i in runs:
        line, sizes, response, tail = h2_run(os.path.join(folder, '%d_h2.pcap' % i))
        print('%-8d %s' % (i, line))
        h2.append((sizes, response, tail))
    counted('h2 web data segments', [s for s, _, _ in h2])
    counted('h2 from curl\'s Finished to its SETTINGS(ACK) record', [r for _, r, _ in h2])
    counted('h2 from curl\'s close_notify alert on', [t for _, _, t in h2])


main()
```

</details>

<details>
<summary>Output</summary>

```bash
bash ver_runs.sh 20
# -> runs: 20
python3 ver_tally.py ver_runs
# -> runs: 20
# -> way  what            runs  value
# -> h10  first FIN from    20  web
# -> h10  laptop->web       20  5 segments, 1 with data, 79 B
# -> h10  web->laptop       20  5 segments, 1 with data, 349 B
# -> h11  first FIN from    20  laptop
# -> h11  laptop->web       20  6 segments, 1 with data, 79 B
# -> h11  web->laptop       20  4 segments, 1 with data, 354 B
# -> h2c  first FIN from    20  laptop
# -> h2c  laptop->web        1  10 segments, 5 with data, 114 B
# -> h2c  laptop->web       19  11 segments, 5 with data, 114 B
# -> h2c  web->laptop        3  8 segments, 2 with data, 291 B
# -> h2c  web->laptop        6  8 segments, 3 with data, 291 B
# -> h2c  web->laptop       11  9 segments, 3 with data, 291 B
# -> h2   first FIN from    20  laptop
# -> h2   laptop->web       12  13 segments, 8 with data, 845 B
# -> h2   laptop->web        8  14 segments, 8 with data, 845 B
# -> h2   web->laptop        1  10 segments, 5 with data, 2306 B
# -> h2   web->laptop        1  10 segments, 5 with data, 2307 B
# -> h2   web->laptop        1  10 segments, 5 with data, 2308 B
# -> h2   web->laptop        2  10 segments, 5 with data, 2309 B
# -> h2   web->laptop        4  10 segments, 5 with data, 2310 B
# -> h2   web->laptop        4  9 segments, 5 with data, 2308 B
# -> h2   web->laptop        5  9 segments, 5 with data, 2309 B
# -> h2   web->laptop        1  9 segments, 5 with data, 2310 B
# -> h2   web->laptop        1  9 segments, 5 with data, 2311 B
# -> upg  first FIN from    20  laptop
# -> upg  laptop->web       20  6 segments, 1 with data, 172 B
# -> upg  web->laptop       20  4 segments, 1 with data, 354 B
python3 ver_split.py ver_runs
# -> h2c run  web  segments of the web server, each with the laptop bytes it acknowledges         laptop  curl            web / SETTINGS(ACK)
# -> 1        8   SA a24 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +9 +15 +38   +0 +140 +151 / +47
# -> 2        9   SA a24 a64 a51 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +13 +22 +48  +0 +70 +82 / +39
# -> 3        9   SA a24 a64 a51 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +25 +32 +57  +0 +86 +102 / +34
# -> 4        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +40  +0 +70 +80 / +32
# -> 5        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 10  +0 +10 +16 +43  +0 +70 +76 / +57
# -> 6        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +42  +0 +82 +96 / +32
# -> 7        8   SA a24 a64 a51 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +13 +25 +52  +0 +29 / +81
# -> 8        9   SA a24 a64 a51 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +12 +18 +46  +0 +63 +72 / +30
# -> 9        8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +13 +19 +43  +0 +22 / +70
# -> 10       8   SA a24 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +49  +0 +51 +65 / +30
# -> 11       8   SA a24 a51 a64 [SETTINGS WINDOW_UPDATE]64 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +14 +22 +51  +0 +74 +84 / +31
# -> 12       9   SA a24 a64 a51 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +12 +19 +47  +0 +68 +79 / +24
# -> 13       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +11 +17 +40  +0 +77 +87 / +32
# -> 14       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +30 +37 +65  +0 +20 / +135
# -> 15       8   SA a24 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +41  +0 +71 +85 / +42
# -> 16       8   SA a24 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +10 +16 +40  +0 +63 +73 / +47
# -> 17       9   SA a24 a51 a105 a64 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +13 +19 +43  +0 +69 +82 / +47
# -> 18       8   SA a24 a51 a64 [SETTINGS WINDOW_UPDATE]64 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +17 +25 +52  +0 +71 +83 / +34
# -> 19       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE]105 [SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +46  +0 +73 +87 / +30
# -> 20       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +10 +15 +38  +0 +79 +88 / +54
# -> count  h2c web segments
# ->     6  8: SA a a a [SETTINGS WINDOW_UPDATE] [SETTINGS(ACK) HEADERS] [DATA] F
# ->     3  8: SA a a a a [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS] [DATA] F
# ->     5  9: SA a a a a [SETTINGS WINDOW_UPDATE SETTINGS(ACK)] [HEADERS] [DATA] F
# ->     6  9: SA a a a a [SETTINGS WINDOW_UPDATE] [SETTINGS(ACK) HEADERS] [DATA] F
# -> count  h2c laptop bytes acknowledged by the pure ACKs of the web server
# ->     1  24 51 105 64
# ->     2  24 51 64
# ->     8  24 51 64 105
# ->     4  24 64 105
# ->     5  24 64 51 105
# -> count  h2c laptop segments
# ->     1  10
# ->    19  11
# -> h2 run   web flight from curl's Finished to its SETTINGS(ACK) record                    from its close_notify alert on    laptop
# -> 1        10  1400  L[80] L[46] L[49] L[35] L[63] a(46) [287] [287] [187] [148] L[31]    L[24] LF a(24) F(FIN) La         13
# -> 2        9   1400  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(FIN) La         14
# -> 3        10  1401  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(24) La a(FIN)   14
# -> 4        9   1399  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(FIN) La         14
# -> 5        9   1400  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(FIN) La         13
# -> 6        10  1398  L[80] L[46] L[49] L[35] L[63] a(49) [287] [287] [187] [148] L[31]    L[24] LF a(24) F(FIN) La         13
# -> 7        10  1400  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(24) La a(FIN)   14
# -> 8        10  1399  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(24) La a(FIN)   13
# -> 9        10  1401  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(24) La a(FIN)   13
# -> 10       9   1400  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(FIN) La         14
# -> 11       10  1397  L[80] L[46] L[49] L[35] L[63] a(63) [287] [287] [187] [148] L[31]    L[24] LF a(24) F(FIN) La         13
# -> 12       9   1399  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(FIN) La         13
# -> 13       9   1399  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(FIN) F(FIN) La        14
# -> 14       9   1401  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(FIN) F(FIN) La        13
# -> 15       9   1400  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(FIN) La         13
# -> 16       10  1401  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(24) La a(FIN)   14
# -> 17       9   1402  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]       L[24] LF a(24) F(FIN) La         14
# -> 18       9   1400  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(FIN) La         13
# -> 19       10  1401  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(24) La a(FIN)   13
# -> 20       9   1399  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]          L[24] LF a(24) F(FIN) La         13
# -> count  h2 web data segments
# ->     1  1397 287 287 187 148
# ->     1  1398 287 287 187 148
# ->     5  1399 287 287 187 148
# ->     7  1400 287 287 187 148
# ->     5  1401 287 287 187 148
# ->     1  1402 287 287 187 148
# -> count  h2 from curl's Finished to its SETTINGS(ACK) record
# ->     8  L[80] L[46] L[49] L[35] L[63] [287] [287] La [187] [148] L[31]
# ->     9  L[80] L[46] L[49] L[35] L[63] [287] [287] [187] [148] L[31]
# ->     1  L[80] L[46] L[49] L[35] L[63] a(46) [287] [287] [187] [148] L[31]
# ->     1  L[80] L[46] L[49] L[35] L[63] a(49) [287] [287] [187] [148] L[31]
# ->     1  L[80] L[46] L[49] L[35] L[63] a(63) [287] [287] [187] [148] L[31]
# -> count  h2 from curl's close_notify alert on
# ->     6  L[24] LF a(24) F(24) La a(FIN)
# ->    12  L[24] LF a(24) F(FIN) La
# ->     2  L[24] LF a(FIN) F(FIN) La
python3 -c 'print(24 + 27, 24 + 27 + 13, 24 + 27 + 13 + 41, 24 + 27 + 13 + 41 + 9 + 1)'
# -> 51 64 105 115
python3 -c 'print(27 + 13, 27 + 13 + 9, 9 + 107, 9 + 9 + 107, 27 + 13 + 9 + 9 + 107, 9 + 117)'
# -> 40 49 116 125 165 126
python3 -c 'print(1 + 4 + 3 + 1, 1 + 3 + 3 + 1, 1 + 4 + 2 + 1)'
# -> 9 8 8
```

</details>

Trong dãy segment, `SA` là SYN+ACK, `a` là ACK thuần, tức segment chỉ mang ACK, và `F` là FIN. Ngoặc vuông là segment có dữ liệu: ở h2c nó ghi các frame HTTP/2 bên trong, ở h2 nó ghi độ dài. Chữ `L` đứng trước đánh dấu segment của laptop. Ở h2c, số sau mỗi segment của web server là số byte của laptop mà segment đó báo nhận. Ở h2, ngoặc tròn sau `a` hoặc `F` ghi segment của laptop được báo nhận: `(24)` là alert close_notify của curl, `(FIN)` là FIN của laptop.

Cách HTTP/1.0, HTTP/1.1 và Upgrade cho cùng kết quả ở cả 20 lần. Số byte HTTP/2 cũng giữ nguyên: h2c luôn có 114 và 291 byte, chiều lên của h2 luôn có 845 byte. Phần còn lại đổi vì các lý do dưới đây.

**h2c, hai cuộc đua.** Chiều web về laptop của h2c gồm SYN+ACK, các ACK thuần, các segment dữ liệu và FIN. Bốn dãy dưới dòng `count  h2c web segments` gom thành ba tổ hợp, và lệnh cuối của Output trên cộng chúng. 4 ACK thuần với 3 segment dữ liệu cho 9 segment, 3 với 3 cho 8, còn 4 với 2 cũng cho 8. nginx quyết định số segment dữ liệu, còn kernel Linux quyết định số ACK thuần.

**Lần đọc đầu của nginx quyết định số segment dữ liệu.** curl gửi 105 byte thành bốn segment: preface 24 byte, SETTINGS 27, WINDOW_UPDATE 13 và HEADERS 41. Lệnh `python3 -c` đầu tiên của Output trên cộng dồn chúng thành 24, 51, 64 và 105. Thêm SETTINGS(ACK) 9 byte và FIN của curl, vốn tính là 1 trong dãy số thứ tự, ta được 115, số mà `F115` ở cuối mỗi dãy báo nhận. Cột `curl` ghi lúc gửi từng segment theo micro giây, ví dụ `+0 +9 +15 +38` ở lần 1. nginx đọc và ghi theo các bước sau:

- Khi kết nối có dữ liệu, nginx gọi `recv()` một lần ([ngx_http_request.c dòng 430](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L430)). Thấy preface, nó chuyển kết nối sang HTTP/2 ([dòng 498-507](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L498-L507)).
- Module HTTP/2 xếp SETTINGS và WINDOW_UPDATE của server vào hàng đợi ([ngx_http_v2.c dòng 275-286](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L275-L286)), rồi xử lý các byte đã đọc. SETTINGS(ACK) chỉ được xếp khi nginx đã đọc hết frame SETTINGS của curl ([dòng 2269-2276](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L2269-L2276)).
- Handler đọc gọi `recv()` trong vòng lặp `while (rev->ready)` ([dòng 397-440](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L397-L440)). Một lần `recv()` trả ít hơn số byte xin thì đặt `rev->ready = 0` ([ngx_recv.c dòng 160-166](https://github.com/nginx/nginx/blob/release-1.30.9/src/os/unix/ngx_recv.c#L160-L166)), và lần gọi sau trả `NGX_AGAIN` mà không đọc ([dòng 62-65](https://github.com/nginx/nginx/blob/release-1.30.9/src/os/unix/ngx_recv.c#L62-L65)). Chỉ sự kiện epoll kế tiếp mới đặt lại `rev->ready = 1` ([ngx_epoll_module.c dòng 891-892](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/modules/ngx_epoll_module.c#L891-L892)). Byte đến sau lần đọc đầu phải chờ sự kiện đó.
- Cuối lượt, nginx gửi cả hàng đợi bằng một lần `writev()` ([ngx_http_v2.c dòng 447](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L447), [dòng 546](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L546)). Đọc đủ frame HEADERS thì request chạy ngay ([dòng 1904-1905](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L1904-L1905)). Filter header của HTTP/2 xếp HEADERS của response rồi tự gửi hàng đợi ([ngx_http_v2_filter_module.c dòng 618-626](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L618-L626)). Filter body gửi DATA bằng một lần ghi riêng ([dòng 1224](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L1224), [dòng 1260](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_filter_module.c#L1260)).

Lệnh `python3 -c` thứ hai tính kích thước các lần ghi, mỗi frame gồm 9 byte header và payload. Kết quả tùy số byte mà lần đọc đầu thấy:

- **105 byte.** SETTINGS, WINDOW_UPDATE, SETTINGS(ACK) và HEADERS đi chung một lần ghi 165 byte, rồi DATA 126 byte. Có 2 segment dữ liệu.
- **51 hoặc 64 byte.** Lần ghi đầu gồm SETTINGS, WINDOW_UPDATE và SETTINGS(ACK), 49 byte. nginx đọc phần còn lại ở sự kiện sau, rồi ghi HEADERS 116 byte và DATA. Có 3 segment dữ liệu.
- **24 byte.** nginx chưa đọc SETTINGS của curl, nên lần ghi đầu chỉ có 40 byte. SETTINGS(ACK) đi chung HEADERS trong 125 byte, rồi đến DATA. Có 3 segment dữ liệu.

Ở ca 24 byte, segment `[SETTINGS WINDOW_UPDATE]` thường báo nhận 105, như ở lần 1 tới 4. Lúc nginx ghi, kernel đã có cả request, chỉ là nginx chưa đọc. Lần đọc đầu thấy bao nhiêu byte tùy vào segment nào của curl đã vào socket lúc nginx gọi `recv()`. Bốn segment rời laptop trong vài chục micro giây, nên kết quả đổi theo từng lần.

Debug log của nginx cho kiểm các bước trên. Script dưới đây chạy cách h2c 20 lần trên một nginx và giữ dòng log của từng `recv()` và `writev()`. Chương trình viết capture thành dãy segment ở trên in chúng ở dòng `nginx:` dưới mỗi lần chạy.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The h2c way of ver_wire.sh (curl --http2-prior-knowledge to port 80),
# made N times (default 20) on new connections to one nginx that writes
# its debug log. Each connection is captured at the laptop into
# ver_debug/<i>_h2c.pcap, and the debug log lines of nginx's reads and
# writes on it ("recv: fd:3 64 of 1024", "writev: 49 of 49") go to
# ver_debug/<i>.log, in order. ver_split.py reads them.
# Needs ./capture (capture.cpp) and no root:
#   unshare --user --map-root-user --net --mount bash ver_debug.sh 20
. ./office.sh
. ./tlsnet.sh
. ./web.sh
cat > /run/www/index.html <<'EOF'
<!DOCTYPE html>
<title>Example Net</title>
<h1>Example Net</h1>
<p>Network services for small offices and shops.</p>
EOF
WEB_LOG=debug
web_start <<'EOF'
server {
    listen 80;
    http2 on;
    server_name www.example.net;
    root /run/www;
}
EOF
mkdir -p ver_debug
for i in $(seq ${1:-20}); do
    : > /run/nginx/error.log
    ./capture laptop:eth0 600 ver_debug/${i}_h2c.pcap & capture=$!
    sleep 0.2
    ip netns exec laptop curl -s -o /dev/null --http2-prior-knowledge http://www.example.net/
    wait $capture
    grep -E -o '(recv: fd:[0-9]+ [0-9]+ of [0-9]+|writev: [0-9]+ of [0-9]+)' /run/nginx/error.log > ver_debug/$i.log
done
web_stop
echo "connections: ${1:-20}"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ver_debug.sh 20
# -> connections: 20
python3 ver_split.py ver_debug
# -> h2c run  web  segments of the web server, each with the laptop bytes it acknowledges         laptop  curl            web / SETTINGS(ACK)
# -> 1        8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +15 +23 +57  +0 +35 / +81
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 2        8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +13 +22 +50  +0 +29 / +57
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 3        8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +17 +41  +0 +41 / +85
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 4        8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +9 +15 +42   +0 +29 / +92
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 5        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +40  +0 +125 +146 / +32
# ->          nginx: recv 51, writev 49, recv 54, writev 116, writev 126, recv 9, recv 0
# -> 6        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +29 +36 +61  +0 +134 +156 / +107
# ->          nginx: recv 51, writev 49, recv 54, writev 116, writev 126, recv 9, recv 0
# -> 7        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +41  +0 +127 +150 / +51
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 8        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +19 +27 +52  +0 +134 +156 / +29
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 9        9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +15 +23 +48  +0 +124 +145 / +40
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 10       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +40  +0 +125 +147 / +45
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 11       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +41  +0 +27 / +71
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 12       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +15 +23 +51  +0 +28 / +72
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 13       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +14 +22 +50  +0 +35 / +62
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 14       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +14 +22 +49  +0 +126 +149 / +27
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 15       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +12 +18 +41  +0 +129 +151 / +41
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 16       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +40  +0 +29 / +53
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 17       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +41  +0 +121 +143 / +31
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> 18       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +41  +0 +29 / +71
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 19       8   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS]105 [DATA]105 F115 11  +0 +11 +18 +41  +0 +30 / +49
# ->          nginx: recv 105, writev 165, writev 126, recv 9, recv 0
# -> 20       9   SA a24 a51 a64 a105 [SETTINGS WINDOW_UPDATE SETTINGS(ACK)]105 [HEADERS]105 [DATA]105 F115 11  +0 +10 +17 +41  +0 +137 +158 / +46
# ->          nginx: recv 64, writev 49, recv 41, writev 116, writev 126, recv 9, recv 0
# -> count  h2c web segments
# ->    10  8: SA a a a a [SETTINGS WINDOW_UPDATE SETTINGS(ACK) HEADERS] [DATA] F
# ->    10  9: SA a a a a [SETTINGS WINDOW_UPDATE SETTINGS(ACK)] [HEADERS] [DATA] F
# -> count  h2c laptop bytes acknowledged by the pure ACKs of the web server
# ->    20  24 51 64 105
# -> count  h2c laptop segments
# ->    20  11
```

</details>

Mỗi kích thước đọc luôn cho cùng các lần ghi. `recv 105` cho `writev 165, writev 126`. `recv 51` và `recv 64` cho `writev 49`, rồi sau lần đọc thứ hai là `writev 116, writev 126`. `recv 9` là SETTINGS(ACK) của curl, còn `recv 0` là lúc nginx đọc thấy FIN. Ca 24 byte không có trong Output này. Debug log thêm việc ghi log vào trước lần đọc đầu, ví dụ dòng `recv: eof:%d, avail:%d` ([ngx_recv.c dòng 58-60](https://github.com/nginx/nginx/blob/release-1.30.9/src/os/unix/ngx_recv.c#L58-L60)), nên lần đọc đó đến muộn hơn. Với debug log, 10 trong 20 lần nginx đọc đủ 105 byte, so với 3 trong 20 lần khi không bật debug log. Cả 20 lần cũng có đủ bốn ACK thuần `24 51 64 105`.

**Kernel quyết định số ACK thuần.** Lúc đầu kết nối, Linux ở chế độ quickack như mục 2.4, nên mỗi segment dữ liệu được báo nhận ngay ([tcp_input.c dòng 319-326](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L319-L326), [dòng 5660-5689](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5660-L5689)). Vì vậy thường có bốn ACK thuần, mỗi segment của curl một cái. Dòng `24 51 64 105` dưới `count  h2c laptop bytes acknowledged by the pure ACKs of the web server` là ca đó, 8 lần. Dòng `24 64 51 105` và `24 51 105 64` cũng có bốn ACK, chỉ khác thứ tự đến laptop. Hai dòng còn lại có ba ACK:

- **`24 64 105`, ở lần 1, 10, 15 và 16.** SETTINGS và WINDOW_UPDATE đến lúc nginx đang trong `recv()` đầu tiên. `recv()` giữ khóa của socket trong suốt lần đọc ([tcp.c dòng 2576-2578](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2576-L2578)), nên kernel đưa segment đến lúc đó vào backlog ([tcp_ipv4.c dòng 2328-2333](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L2328-L2333)). Với socket không chặn, `recv()` trả về phần đã chép mà không chờ backlog ([tcp.c dòng 2415-2421](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2415-L2421)). Khi `recv()` mở khóa, kernel xử lý backlog, hoãn ACK tới cuối ([tcp_input.c dòng 5678-5685](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5678-L5685)), rồi gửi một ACK chung ([tcp_output.c dòng 1162-1163](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1162-L1163)). Vì vậy bốn lần này cũng là những lần nginx chỉ đọc được 24 byte.
- **`24 51 64`, ở lần 11 và 18.** Segment dữ liệu đầu của nginx chỉ báo nhận 64, tức HEADERS đến sau lần ghi đó. Lần ghi đó đi ngay sau dữ liệu vừa nhận, nên kernel đếm nó là một câu trả lời và đưa kết nối vào chế độ pingpong ([tcp_output.c dòng 172-176](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L172-L176), ngưỡng là 1 ở [tcp_ipv4.c dòng 3492](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L3492)). Chế độ pingpong tắt quickack ([tcp_input.c dòng 324-325](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L324-L325)). ACK cho HEADERS vì vậy được hoãn, và đi chung segment dữ liệu sau, `[SETTINGS(ACK) HEADERS]105`.

Tổ hợp 3 ACK thuần với 2 segment dữ liệu không xuất hiện. Muốn có 2 segment dữ liệu, cả bốn segment của curl phải vào socket trước lần đọc đầu, nên không segment nào vào backlog hay đến sau lần ghi đầu. Chiều laptop lên web của h2c có 11 segment ở 19 lần và 10 ở 1 lần, cùng 5 segment dữ liệu, nên phần chênh là một ACK thuần của laptop.

**h2, chữ ký và một ACK thuần thêm.** Chiều web về laptop có từ 2306 tới 2311 byte. Các dòng dưới `count  h2 web data segments` cho thấy chỉ segment dữ liệu đầu đổi độ dài, từ 1397 tới 1402 byte. Đó là chuyến bắt tay từ ServerHello tới Finished, chở chứng chỉ và CertificateVerify, nên đổi theo độ dài chữ ký ECDSA như mục 2.6 đã đếm. Bốn segment sau luôn dài 287, 287, 187 và 148 byte. Đó là hai record NewSessionTicket, một record chở SETTINGS, WINDOW_UPDATE, SETTINGS(ACK) và HEADERS, rồi record chở DATA. Lệnh dưới đây cộng header record 5 byte, 1 byte content type bên trong và 16 byte của AEAD ([RFC 8446 mục 5.2](https://www.rfc-editor.org/rfc/rfc8446#section-5.2)) vào 165 và 126 byte HTTP/2 của hai record cuối.

<details>
<summary>Output</summary>

```bash
python3 -c 'print(5 + 165 + 1 + 16, 5 + 126 + 1 + 16)'
# -> 187 148
```

</details>

Trong Output này, chiều web có 9 hoặc 10 segment. Segment thứ mười là một ACK thuần thêm, ở một trong hai chỗ. Chỗ thứ nhất là giữa các record của curl và hai record NewSessionTicket: `a(46)`, `a(49)` và `a(63)`, mỗi dãy một lần. Chỗ thứ hai là lúc đóng kết nối.

**Đóng kết nối h2.** curl đóng bằng alert close_notify (`L[24]`) rồi FIN (`LF`). Đọc được alert, `ngx_ssl_recv` trả 0 như khi đọc thấy FIN ([ngx_event_openssl.c dòng 2988-2994](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event_openssl.c#L2988-L2994), [dòng 2742-2745](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event_openssl.c#L2742-L2745)). Handler HTTP/2 khi đó đặt `c->error = 1` và đóng kết nối ([ngx_http_v2.c dòng 412-415](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L412-L415)). Vì `c->error` đã bật, nginx đóng TLS mà không gửi close_notify ([ngx_event_openssl.c dòng 3688-3690](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event_openssl.c#L3688-L3690)). Ba thứ tự đã gặp:

- **`a(24) F(FIN)`, 12 lần.** nginx báo nhận alert. FIN của laptop đến trước khi nginx đóng, nên socket sang CLOSE_WAIT và vào chế độ pingpong ([tcp_input.c dòng 4495-4498](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4495-L4498)). ACK cho FIN được hoãn và đi chung FIN của nginx.
- **`a(FIN) F(FIN)`, 2 lần.** FIN của laptop đến trước khi ACK cho alert rời đi, nên một ACK thuần báo nhận cả hai.
- **`a(24) F(24) La a(FIN)`, 6 lần.** FIN của nginx rời đi trước khi FIN của laptop đến. Socket của nginx khi đó ở FIN_WAIT1, và báo nhận FIN ngay ([tcp_input.c dòng 4511-4518](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4511-L4518)). Đó là ACK thuần thêm ở chỗ thứ hai.

Chiều laptop của h2 có 13 hoặc 14 segment. Dãy 14 segment có thêm một `La`, tức một ACK thuần của laptop, giữa các record của web server.

**Khác biệt khi chạy lại.** Mọi dòng theo từng lần chạy và mọi số đếm sẽ khác. Giữ nguyên là dòng `runs: 20` và `connections: 20`, các dòng h10, h11 và upg, số byte 291, 114 và 845, bốn segment 287 287 187 148, kết quả các lệnh `python3 -c`, và các lần ghi đi theo mỗi kích thước đọc trong Output có debug log. Ở Output đầu mục, các dòng số segment của h2c và h2, cùng số byte chiều xuống của h2, cũng đổi như vậy. Khi bật debug log, ca 24 byte ít gặp hơn hẳn. Nếu có, lần đó sẽ có `writev 40` rồi `writev 125`, như ca 24 byte ở trên. Ở h2, một lần chạy cũng có thể có ACK thuần thêm ở cả hai chỗ, tức 11 segment chiều web, hay có ACK thuần báo nhận một record khác của curl, như `a(35)`.

### 9.3. Chọn phiên bản

[RFC 9113 mục 3](https://www.rfc-editor.org/rfc/rfc9113#section-3) viết rằng URI `http` và `https` "do not include any indication about what HTTP versions an upstream server ... supports". Client phải chọn phiên bản trước request đầu tiên. HTTP/2 có ba cách bắt đầu, và HTTP/3 có cách riêng:

<div align="center">

| Cách | Dùng cho | Dấu hiệu |
|:---|:---|:---|
| ALPN | `https` | Client liệt kê giao thức trong ClientHello, server chọn một trong bắt tay TLS |
| Prior knowledge | `http`, client biết trước server có HTTP/2 | Client gửi ngay preface 24 byte |
| `Upgrade: h2c` | `http`, RFC 9113 đã bỏ | Request HTTP/1.1 mời server đổi giao thức, server đồng ý bằng 101 |
| Alt-Svc, bản ghi DNS HTTPS | HTTP/3 | Server hay DNS báo có endpoint QUIC với token `h3` |

</div>

**ALPN.** Theo [RFC 7301 mục 3.1](https://www.rfc-editor.org/rfc/rfc7301#section-3.1), client gửi danh sách giao thức trong extension ALPN của ClientHello, "in descending order of preference". Theo [RFC 7301 mục 3.2](https://www.rfc-editor.org/rfc/rfc7301#section-3.2), server "SHOULD select the most highly preferred protocol that it supports and that is also advertised by the client". Không có giao thức chung thì server "SHALL respond with a fatal "no_application_protocol" alert". HTTP/2 trên TLS dùng tên `h2`, còn tên `h2c` "MUST NOT be sent by a client or selected by a server" ([RFC 9113 mục 3.2](https://www.rfc-editor.org/rfc/rfc9113#section-3.2)). [tls.md](../tls/tls.md) mục 3 nói về bắt tay TLS, và mục 4 của note đó cho thấy ALPN đi dạng rõ trong ClientHello.

Lab dưới đây đổi một đầu vào mỗi ca ở phía TLS: danh sách ALPN mà client đưa ra, hay `http2` trong cấu hình nginx. Client là curl, hoặc chương trình gửi byte thô của mục 2.5 với `--alpn`. Sau bắt tay, chương trình gửi byte thô gửi `GET / HTTP/1.1`, nên ca không có ALPN cho thấy nginx nói giao thức nào. Script in các dòng ALPN của `curl -v`. Sau đó là các dòng nginx ghi về ALPN và về lúc bắt đầu HTTP/2 trong debug log, cùng dòng lỗi nếu có. Ca cuối được capture và tóm tắt bằng chương trình đọc pcap của mục 9.2, để thấy alert trên dây.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# How the laptop and www.example.net agree on the HTTP version over TLS with
# ALPN. Each case changes one input: the protocols the client offers (curl
# --http1.1, --http2, curl's default, or a raw TLS client with a given
# list), or "http2" in nginx's config. For curl it prints the ALPN lines of
# curl -v and the version curl used; for the raw client the TLS line or the
# error. Then the lines nginx's debug log wrote about ALPN for that
# connection, and its info line when the handshake or the HTTP/2 preface
# failed. The last case is captured into ver_alert.pcap and summarized by
# ver_pcap.py, to show the alert on the wire. Needs no root:
#   unshare --user --map-root-user --net --mount bash ver_alpn.sh
. ./office.sh
. ./tlsnet.sh
WEB_LOG=debug
. ./web.sh
echo '<h1>Example Net</h1>' > /run/www/index.html
site() {                                      # site on|off: the site on port 443, HTTP/2 on or off
    cat <<EOF
server {
    listen 443 ssl;
    http2 $1;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    root /run/www;
}
EOF
}
nginx_said() {                                # the ALPN lines and handshake errors of the last connection
    tail -n +$((lines + 1)) /run/nginx/error.log |
        grep -E 'SSL ALPN|init http2|SSL_do_handshake\(\) failed|preface' |
        sed -E 's/^[0-9/]+ [0-9:]+ \[([a-z]+)\] [0-9]+#[0-9]+: \*[0-9]+ /nginx [\1]: /; s/ while SSL handshaking.*//; s/, client: .*//' |
        grep . || echo 'nginx: no ALPN line'
}
with_curl() {                                 # with_curl LABEL CURL_OPTIONS
    echo "== $1"
    shift
    lines=$(wc -l < /run/nginx/error.log)
    ip netns exec laptop curl -sv -o /dev/null --cacert /run/tls/root.pem -w 'curl: http_version %{http_version}\n' \
        "$@" https://www.example.net/ 2>&1 | grep -E '^\* ALPN|^curl:' | sed 's/^\* /curl -v: /'
    sleep 0.1
    nginx_said
}
with_raw() {                                  # with_raw LABEL [--alpn LIST]: send GET / as HTTP/1.1
    echo "== $1"
    shift
    lines=$(wc -l < /run/nginx/error.log)
    printf 'GET / HTTP/1.1\r\nHost: www.example.net\r\n\r\n' |
        ip netns exec laptop python3 raw.py www.example.net 443 --tls www.example.net "$@" --idle 0.3 |
        grep -E '^(tls|error|HTTP/)' | sed -E 's/ \(_ssl\.c:[0-9]+\)//' || true
    sleep 0.1
    nginx_said
}

web_start < <(site on)
with_curl '1 curl --http1.1, http2 on' --http1.1
with_curl '2 curl --http2, http2 on' --http2
with_curl '3 curl default, http2 on'
with_raw '4 raw --alpn http/1.1,h2, http2 on' --alpn http/1.1,h2
with_raw '5 raw without ALPN, http2 on'
with_raw '6 raw --alpn h2c, http2 on' --alpn h2c
web_stop

web_start < <(site off)
with_curl '7 curl --http2, http2 off' --http2
./capture laptop:eth0 500 ver_alert.pcap & capture=$!
sleep 0.2
with_raw '8 raw --alpn h2, http2 off' --alpn h2
wait $capture
python3 ver_pcap.py ver_alert.pcap
web_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ver_alpn.sh
# -> == 1 curl --http1.1, http2 on
# -> curl -v: ALPN, offering http/1.1
# -> curl -v: ALPN, server accepted to use http/1.1
# -> curl: http_version 1.1
# -> nginx [debug]: SSL ALPN supported by client: http/1.1
# -> nginx [debug]: SSL ALPN selected: http/1.1
# -> == 2 curl --http2, http2 on
# -> curl -v: ALPN, offering h2
# -> curl -v: ALPN, offering http/1.1
# -> curl -v: ALPN, server accepted to use h2
# -> curl: http_version 2
# -> nginx [debug]: SSL ALPN supported by client: h2
# -> nginx [debug]: SSL ALPN supported by client: http/1.1
# -> nginx [debug]: SSL ALPN selected: h2
# -> nginx [debug]: init http2 connection
# -> nginx [debug]: http2 preface verified
# -> == 3 curl default, http2 on
# -> curl -v: ALPN, offering h2
# -> curl -v: ALPN, offering http/1.1
# -> curl -v: ALPN, server accepted to use h2
# -> curl: http_version 2
# -> nginx [debug]: SSL ALPN supported by client: h2
# -> nginx [debug]: SSL ALPN supported by client: http/1.1
# -> nginx [debug]: SSL ALPN selected: h2
# -> nginx [debug]: init http2 connection
# -> nginx [debug]: http2 preface verified
# -> == 4 raw --alpn http/1.1,h2, http2 on
# -> tls: TLSv1.3, alpn h2
# -> nginx [debug]: SSL ALPN supported by client: http/1.1
# -> nginx [debug]: SSL ALPN supported by client: h2
# -> nginx [debug]: SSL ALPN selected: h2
# -> nginx [debug]: init http2 connection
# -> nginx [info]: invalid connection preface while processing HTTP/2 connection
# -> == 5 raw without ALPN, http2 on
# -> tls: TLSv1.3, alpn None
# -> HTTP/1.1 200 OK\r\n
# -> nginx: no ALPN line
# -> == 6 raw --alpn h2c, http2 on
# -> error: [SSL] unknown error
# -> nginx [debug]: SSL ALPN supported by client: h2c
# -> nginx [info]: SSL_do_handshake() failed (SSL: error:0A0000EB:SSL routines::no application protocol)
# -> == 7 curl --http2, http2 off
# -> curl -v: ALPN, offering h2
# -> curl -v: ALPN, offering http/1.1
# -> curl -v: ALPN, server accepted to use http/1.1
# -> curl: http_version 1.1
# -> nginx [debug]: SSL ALPN supported by client: h2
# -> nginx [debug]: SSL ALPN supported by client: http/1.1
# -> nginx [debug]: SSL ALPN selected: http/1.1
# -> == 8 raw --alpn h2, http2 off
# -> error: [SSL] unknown error
# -> nginx [debug]: SSL ALPN supported by client: h2
# -> nginx [info]: SSL_do_handshake() failed (SSL: error:0A0000EB:SSL routines::no application protocol)
# -> tcp connections: 1
# -> conn 1 to port 443, first FIN from web
# ->   laptop->web: 5 segments, 1 with data, 517 B of data
# ->   web->laptop: 5 segments, 1 with data, 7 B of data
# ->   ClientHello ALPN extension: 00 10 00 05 00 03 02 68 32 = h2
# ->   laptop sent: TLS records: handshake(22) 512
# ->   web sent:    TLS records: alert(21) 2: level 2 description 120
```

</details>

nginx chọn giao thức trong một callback mà OpenSSL gọi khi đọc ClientHello ([ngx_http_ssl_module.c dòng 447-536](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_ssl_module.c#L447-L536)). Danh sách của nginx là `h2` rồi `http/1.1`, `http/1.0`, `http/0.9` khi `http2 on`, và bỏ `h2` khi `http2 off` ([dòng 513-522](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_ssl_module.c#L513-L522), [dòng 24](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_ssl_module.c#L24)). Callback gọi `SSL_select_next_proto` của OpenSSL ([dòng 525-530](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_ssl_module.c#L525-L530)). Hàm này duyệt danh sách của server ở vòng ngoài ([ssl_lib.c dòng 2916-2950](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/ssl_lib.c#L2916-L2950)), nên thứ tự của server thắng:

- **Ca 1 tới 3 và ca 7.** curl đưa `h2` khi được xin HTTP/2, và luôn đưa `http/1.1` ([lib/vtls/openssl.c dòng 2834-2850](https://github.com/curl/curl/blob/curl-7_81_0/lib/vtls/openssl.c#L2834-L2850)). Với `https`, mặc định của curl là xin HTTP/2 ([lib/url.c dòng 636-642](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L636-L642)), nên ca 3 giống ca 2. Với `http2 off`, nginx chọn `http/1.1` dù curl đặt `h2` lên đầu, và curl dùng HTTP/1.1.
- **Ca 4: thứ tự của client không thắng.** Client đặt `http/1.1` trước `h2`, nhưng nginx vẫn chọn `h2`. Chương trình gửi byte thô sau đó gửi text HTTP/1.1 trên kết nối mà hai bên đã chọn là HTTP/2. nginx chờ preface, thấy byte khác, và đóng kết nối với lỗi "invalid connection preface" ([ngx_http_v2.c dòng 848-853](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L848-L853)).
- **Ca 5: không có ALPN thì là HTTP/1.1.** OpenSSL chỉ gọi callback khi client có gửi ALPN ([statem_srvr.c dòng 2113](https://github.com/openssl/openssl/blob/openssl-3.0.2/ssl/statem/statem_srvr.c#L2113)), nên nginx không ghi dòng ALPN nào. Sau bắt tay, nginx chỉ chạy HTTP/2 khi giao thức được chọn đúng là `h2` ([ngx_http_request.c dòng 845-852](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L845-L852)). Ở đây nó chờ một dòng request HTTP/1, và trả `HTTP/1.1 200 OK`.
- **Ca 6 và 8: không có giao thức chung.** nginx không biết `h2c`, và với `http2 off` nó không có `h2`. Callback trả lỗi, và OpenSSL gửi alert. Capture của ca 8 cho thấy ClientHello chỉ có `h2`, và web server trả đúng một record 7 byte: alert level 2 là fatal, description 120 là `no_application_protocol` (RFC 7301 mục 3.2). Alert này không mã hóa, vì ALPN được quyết định khi xử lý ClientHello, trước khi có khóa. nginx ghi lỗi bắt tay ở mức info, vì nó xếp lỗi này vào nhóm lỗi do client ([ngx_event_openssl.c dòng 3944-3946](https://github.com/nginx/nginx/blob/release-1.30.9/src/event/ngx_event_openssl.c#L3944-L3946)).

**Prior knowledge.** Client biết trước server có HTTP/2 thì "can establish a TCP connection and send the connection preface (Section 3.4) followed by HTTP/2 frames" ([RFC 9113 mục 3.3](https://www.rfc-editor.org/rfc/rfc9113#section-3.3)). Preface của client là chuỗi 24 byte `PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n`, theo sau là một frame SETTINGS (RFC 9113 mục 3.4). Preface của server là một frame SETTINGS, frame này "MUST be the first frame the server sends". Trên port không TLS có `http2 on`, nginx so các byte đầu với preface ([ngx_http_request.c dòng 496-512](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L496-L512), [ngx_http_v2.h dòng 412-415](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.h#L412-L415)). Khớp đủ 24 byte thì nó chạy HTTP/2, không thì chạy parser HTTP/1. Một port vì vậy phục vụ được cả HTTP/1.x lẫn h2c, như cách h2c ở mục 9.2. Ca 13 và 14 của Output ở mục 9.1 gửi preface trần:

- **Ca 13, `http2 on`.** Không có dòng status. 32 byte đầu nhận về là frame SETTINGS mà mục 9.2 in là `SETTINGS[0] 18 (3=128 4=65536 5=16777215)`: 9 byte header bắt đầu bằng `00 00 12 04`, rồi ba cặp thông số. Tiếp theo là đầu một frame WINDOW_UPDATE. nginx gửi hai frame này ngay khi nhận preface ([ngx_http_v2.c dòng 275-285](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2.c#L275-L285)).
- **Ca 14, `http2 off`.** Parser HTTP/1 đọc `PRI *` như một dòng request, và từ chối target `*` trước khi tới phần phiên bản ([ngx_http_parse.c dòng 289-311](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_parse.c#L289-L311)). Kết quả là 400 và kết nối đóng, không phải 505. Ghi chú ở RFC 9113 mục 3.4 nói preface được chọn "so that a large proportion of HTTP/1.1 or HTTP/1.0 servers and intermediaries do not attempt to process further frames".

**`Upgrade: h2c`.** [RFC 9110 mục 7.8](https://www.rfc-editor.org/rfc/rfc9110#section-7.8) cho client mời server đổi sang giao thức khác trên cùng kết nối bằng field `Upgrade`. Server đồng ý thì trả 101 Switching Protocols (mục 5.2). Nhưng "A server MAY ignore a received Upgrade header field if it wishes to continue using the current protocol on that connection". RFC 7540 từng dùng cơ chế này với token `h2c` và field `HTTP2-Settings` ([RFC 7540 mục 3.2](https://www.rfc-editor.org/rfc/rfc7540#section-3.2)). RFC 9113 bỏ nó, vì cơ chế này "was never widely deployed" ([RFC 9113 phụ lục B](https://www.rfc-editor.org/rfc/rfc9113#appendix-B)).

Cách thứ năm ở mục 9.2 là lời mời đó. curl chỉ thêm ba dòng `Connection: Upgrade, HTTP2-Settings`, `Upgrade: h2c` và `HTTP2-Settings` khi được xin đúng HTTP/2 trên kết nối không TLS ([lib/http.c dòng 3218-3226](https://github.com/curl/curl/blob/curl-7_81_0/lib/http.c#L3218-L3226)). Giá trị `HTTP2-Settings` là "the payload of a SETTINGS frame (Section 6.5), encoded as a base64url string" ([RFC 7540 mục 3.2.1](https://www.rfc-editor.org/rfc/rfc7540#section-3.2.1)). Lệnh cuối của Output giải mã nó ra `3=100 4=33554432 2=0`, đúng các cặp trong frame SETTINGS của cách h2c. nginx không có code cho việc nâng lên h2c. Nó chỉ lưu field `Upgrade` như một header ([ngx_http_request.c dòng 138-140](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_request.c#L138-L140)), rồi trả `HTTP/1.1 200 OK` y như cách HTTP/1.1, cùng 354 byte. Không có 101: nginx dùng quyền "MAY ignore" của RFC 9110 mục 7.8.

**HTTP/3.** HTTP/3 mang cùng ngữ nghĩa trên một giao thức vận chuyển mới là QUIC ([RFC 9114 mục 1](https://www.rfc-editor.org/rfc/rfc9114#section-1)). Origin báo có HTTP/3 bằng field `Alt-Svc` với token ALPN `h3`, ví dụ `Alt-Svc: h3=":50781"` ([RFC 9114 mục 3.1.1](https://www.rfc-editor.org/rfc/rfc9114#section-3.1.1), [RFC 7838 mục 3](https://www.rfc-editor.org/rfc/rfc7838#section-3)). Bản ghi DNS kiểu HTTPS cũng mang được danh sách ALPN, ví dụ `alpn=h3` ([RFC 9460 mục 7.1](https://www.rfc-editor.org/rfc/rfc9460#section-7.1)). Không lập được kết nối QUIC, chẳng hạn vì UDP bị chặn, thì client "SHOULD attempt to use TCP-based versions of HTTP" ([RFC 9114 mục 3.1](https://www.rfc-editor.org/rfc/rfc9114#section-3.1)). Lab của note không chạy HTTP/3. Phần đó thuộc note `network/application/http/version/3/`, viết sau note `network/transport/quic/`.

### 9.4. Kết nối và head-of-line blocking

Head-of-line blocking, tạm dịch là chặn ở đầu hàng đợi, là khi một request hay response chậm bắt các request sau phải chờ, dù chúng không liên quan. Mỗi phiên bản xử lý nó khác nhau:

- **HTTP/1.0** chỉ cho "one request to be outstanding at a time on a given TCP connection" ([RFC 9113 mục 1](https://www.rfc-editor.org/rfc/rfc9113#section-1)).
- **HTTP/1.1** cho client gửi nhiều request liền nhau mà không chờ, gọi là pipelining. Nhưng server "MUST send the corresponding responses in the same order that the requests were received" ([RFC 9112 mục 9.3.2](https://www.rfc-editor.org/rfc/rfc9112#section-9.3.2)), nên một response chậm chặn mọi response sau nó. [RFC 9112 mục 9.4](https://www.rfc-editor.org/rfc/rfc9112#section-9.4) nói client dùng nhiều kết nối để tránh vấn đề này. Nó khuyên giới hạn số kết nối nhưng không đặt con số cụ thể.
- **HTTP/2** xen kẽ nhiều stream trên một kết nối, và "Clients SHOULD NOT open more than one HTTP/2 connection to a given host and port pair" ([RFC 9113 mục 9.1](https://www.rfc-editor.org/rfc/rfc9113#section-9.1)). Head-of-line blocking ở tầng HTTP không còn, nhưng "TCP head-of-line blocking is not addressed by this protocol" (RFC 9113 mục 1). Mất hay đảo thứ tự một gói thì mọi stream đều phải chờ ([RFC 9114 mục 1.1](https://www.rfc-editor.org/rfc/rfc9114#section-1.1)).
- **HTTP/3** dựa vào QUIC, giao thức lo "reliability at the stream level" ([RFC 9114 mục 1.2](https://www.rfc-editor.org/rfc/rfc9114#section-1.2)). Chi tiết thuộc note `network/transport/quic/`.

Lab dưới đây đếm số kết nối TCP mà client mở để lấy 20 object nhỏ cùng lúc. Trang chủ có 20 icon, mỗi icon là một file SVG riêng. Mỗi ca đổi một đầu vào: client, là curl với 20 transfer song song hay Chrome headless tải trang, hoặc phiên bản, là HTTP/1.1 trên port 80 hay HTTP/2 qua TLS trên port 443. nginx ghi mỗi request kèm số thứ tự của kết nối và số thứ tự của request trên kết nối đó. Chương trình Python thứ nhất đổi log đó thành số kết nối và số request trên mỗi kết nối. curl tự in tổng số kết nối nó mở. Với Chrome, chương trình Python thứ hai đọc NetLog. Nó in số request, số lần một request phải chờ vì nhóm đã đủ socket, và mỗi kết nối TCP được dùng mấy lần. Như ở mục 4.3, Chrome mở trang qua địa chỉ IP.

<details>
<summary>Code (ver_conns.sh)</summary>

```bash
#!/bin/bash
# How many TCP connections a client opens to fetch 20 small objects at once,
# per HTTP version. The page of www.example.net shows 20 icons, each a
# separate SVG file. Each case changes one input: the client (curl with 20
# parallel transfers, or headless Chrome loading the page) or the version
# (HTTP/1.1 on port 80, HTTP/2 over TLS on port 443). nginx logs every
# request with its connection number and the number of the request on that
# connection; ver_count.py turns the log into connections and requests per
# connection. curl prints its own count (the sum of num_connects); for
# Chrome, ver_netlog.py reads the NetLog. Needs no root:
#   unshare --user --map-root-user --net --mount bash ver_conns.sh
. ./office.sh
. ./tlsnet.sh
. ./web.sh
mkdir -p /run/www/icon /run/conns
{
    echo '<!DOCTYPE html>'
    echo '<title>Example Net</title>'
    echo '<link rel="icon" href="data:,">'
    echo '<h1>Example Net</h1>'
    for i in $(seq 20); do
        echo "<img src=\"/icon/$i.svg\" width=\"16\" height=\"16\">"
        printf '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect width="16" height="16" fill="#%02x6080"/></svg>\n' \
            $((i * 12)) > /run/www/icon/$i.svg
    done
} > /run/www/index.html
web_start <<'EOF'
log_format conns '$connection $connection_requests $server_protocol $request_uri';
server {
    listen 80;
    listen 443 ssl;
    http2 on;
    server_name www.example.net;
    ssl_certificate /run/tls/chain.pem;
    ssl_certificate_key /run/tls/www.key;
    root /run/www;
    access_log /run/nginx/access.log conns;
}
EOF

with_curl() {                                 # with_curl LABEL CURL_OPTIONS BASE_URL
    echo "== $1"
    : > /run/nginx/access.log
    ip netns exec laptop curl -s --cacert /run/tls/root.pem --parallel --parallel-max 20 \
        -o /dev/null -w '%{http_version} %{num_connects}\n' "$2" "$3/icon/[1-20].svg" |
        awk '{ n[$1]++; c += $2 } END { for (v in n) printf "curl: %d transfers over HTTP/%s, num_connects sum %d\n", n[v], v, c }'
    sleep 0.2
    python3 ver_count.py < /run/nginx/access.log
}
n=0
with_chrome() {                               # with_chrome LABEL URL [CHROME_OPTIONS]
    echo "== $1"
    n=$((n + 1))
    : > /run/nginx/access.log
    ip netns exec laptop google-chrome --headless=new --no-sandbox ${3:-} \
        --user-data-dir=/run/conns/profile$n --log-net-log=/run/conns/net$n.json \
        --virtual-time-budget=10000 --dump-dom "$2" > /run/conns/dom.html 2> /run/conns/chrome.err
    echo "chrome: dom has $(grep -o '<img' /run/conns/dom.html | wc -l) img elements"
    python3 ver_netlog.py /run/conns/net$n.json
    python3 ver_count.py < /run/nginx/access.log
}

with_curl '1 curl, HTTP/1.1' --http1.1 http://www.example.net
with_curl '2 curl, HTTP/2 over TLS' --http2 https://www.example.net
with_chrome '3 Chrome, HTTP/1.1' http://198.51.100.10/
with_chrome '4 Chrome, HTTP/2 over TLS' https://198.51.100.10/ --ignore-certificate-errors
web_stop
```

</details>

<details>
<summary>Code (ver_count.py)</summary>

```python
#!/usr/bin/env python3
# Count connections in nginx's access log of ver_conns.sh, one line per
# request: connection number, number of the request on that connection,
# protocol, URI. Prints the requests per protocol, the number of
# connections, and the requests each connection carried, largest first.
#   python3 ver_count.py < access.log
import sys

per_conn = {}
protos = {}
for line in sys.stdin:
    conn, nth, proto, uri = line.split()
    per_conn[conn] = per_conn.get(conn, 0) + 1
    if int(nth) != per_conn[conn]:
        print('note: connection %s request %s is line %d of that connection' % (conn, nth, per_conn[conn]))
    protos[proto] = protos.get(proto, 0) + 1
counts = sorted(per_conn.values(), reverse=True)
print('nginx: %s; connections %d, requests per connection: %s'
      % (', '.join('%d requests %s' % (v, k) for k, v in protos.items()),
         len(counts), ' '.join(str(c) for c in counts)))
```

</details>

<details>
<summary>Code (ver_netlog.py)</summary>

```python
#!/usr/bin/env python3
# Summarize the connections of a Chrome NetLog (--log-net-log) to the web
# server 198.51.100.10: how many sockets the navigation preconnect asked
# for, how many requests went to the server, how many times a request job
# waited because its socket group already had the maximum number of
# sockets, then one line per TCP connection: how many times a request used
# the socket (SOCKET_IN_USE) and why the socket pool let it go. For HTTP/2,
# the number of sessions and of streams (HEADERS frames) sent. Requests
# Chrome makes to its own services are left out (they fail: the lab has no
# DNS).
#   python3 ver_netlog.py net.json
import json
import sys

server = '198.51.100.10'
log = json.load(open(sys.argv[1]))
names = {v: k for k, v in log['constants']['logEventTypes'].items()}
by_source = {}
for e in log['events']:
    by_source.setdefault(e['source']['id'], []).append(e)


def events(evs, name, phase=None):            # the events of evs with this name (and phase: 1 begin)
    return [e for e in evs if names[e['type']] == name and (phase is None or e['phase'] == phase)]


every = log['events']
pre = [str(e['params']['num_sockets']) for e in events(every, 'SOCKET_POOL_CONNECTING_N_SOCKETS', 1)]
print('netlog: preconnect num_sockets %s' % ', '.join(pre))
requests = [e for e in events(every, 'URL_REQUEST_START_JOB', 1) if e['params']['url'].split('/')[2] == server]
print('netlog: requests to %s: %d, stalled at max sockets per group: %d'
      % (server, len(requests), len(events(every, 'SOCKET_POOL_STALLED_MAX_SOCKETS_PER_GROUP'))))
n = 0
for evs in by_source.values():
    connect = events(evs, 'TCP_CONNECT', 1)
    if not connect or not connect[0]['params']['address_list'][0].startswith(server + ':'):
        continue
    n += 1
    reasons = [e['params']['reason'] for e in events(evs, 'SOCKET_POOL_CLOSING_SOCKET')]
    print('netlog: tcp connection %d to %s: in use %d times, pool let it go: %s'
          % (n, connect[0]['params']['address_list'][0], len(events(evs, 'SOCKET_IN_USE', 1)),
             ', '.join(reasons) or '-'))
sessions = events(every, 'HTTP2_SESSION', 1)
if sessions:
    print('netlog: http2 sessions %d, streams sent %d'
          % (len(sessions), len(events(every, 'HTTP2_SESSION_SEND_HEADERS'))))
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ver_conns.sh
# -> == 1 curl, HTTP/1.1
# -> curl: 20 transfers over HTTP/1.1, num_connects sum 20
# -> nginx: 20 requests HTTP/1.1; connections 20, requests per connection: 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1
# -> == 2 curl, HTTP/2 over TLS
# -> curl: 20 transfers over HTTP/2, num_connects sum 1
# -> nginx: 20 requests HTTP/2.0; connections 1, requests per connection: 20
# -> == 3 Chrome, HTTP/1.1
# -> chrome: dom has 20 img elements
# -> netlog: preconnect num_sockets 1, 2
# -> netlog: requests to 198.51.100.10: 21, stalled at max sockets per group: 14
# -> netlog: tcp connection 1 to 198.51.100.10:80: in use 5 times, pool let it go: Socket pool destroyed
# -> netlog: tcp connection 2 to 198.51.100.10:80: in use 4 times, pool let it go: Socket pool destroyed
# -> netlog: tcp connection 3 to 198.51.100.10:80: in use 3 times, pool let it go: Socket pool destroyed
# -> netlog: tcp connection 4 to 198.51.100.10:80: in use 3 times, pool let it go: Socket pool destroyed
# -> netlog: tcp connection 5 to 198.51.100.10:80: in use 3 times, pool let it go: Socket pool destroyed
# -> netlog: tcp connection 6 to 198.51.100.10:80: in use 3 times, pool let it go: Socket pool destroyed
# -> nginx: 21 requests HTTP/1.1; connections 6, requests per connection: 5 4 3 3 3 3
# -> == 4 Chrome, HTTP/2 over TLS
# -> chrome: dom has 20 img elements
# -> netlog: preconnect num_sockets 1, 2
# -> netlog: requests to 198.51.100.10: 21, stalled at max sockets per group: 0
# -> netlog: tcp connection 1 to 198.51.100.10:443: in use 1 times, pool let it go: Connection was closed when it was returned to the pool
# -> netlog: tcp connection 2 to 198.51.100.10:443: in use 0 times, pool let it go: Switching to HTTP2 session
# -> netlog: http2 sessions 1, streams sent 21
# -> nginx: 21 requests HTTP/2.0; connections 1, requests per connection: 21
```

</details>

- **curl với HTTP/1.1 mở 20 kết nối.** curl 7.81 không còn pipelining cho HTTP/1.1: bit `CURLPIPE_HTTP1` "is deprecated and has no effect since version 7.62.0" ([docs/libcurl/opts/CURLMOPT_PIPELINING.3 dòng 64](https://github.com/curl/curl/blob/curl-7_81_0/docs/libcurl/opts/CURLMOPT_PIPELINING.3#L64)). Công cụ curl cũng không đặt `CURLMOPT_MAX_HOST_CONNECTIONS`, nên giới hạn kết nối cho mỗi host giữ mặc định 0. libcurl chỉ áp giới hạn này khi nó lớn hơn 0 ([lib/url.c dòng 3941-3942](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L3941-L3942)). 20 transfer song song vì vậy cần 20 kết nối TCP, mỗi kết nối một request.
- **curl với HTTP/2 dùng một kết nối.** Với `--parallel`, công cụ curl bật `CURLOPT_PIPEWAIT` ([src/tool_operate.c dòng 2195-2198](https://github.com/curl/curl/blob/curl-7_81_0/src/tool_operate.c#L2195-L2198)). Transfer nào thấy kết nối tới host chưa rõ có multiplex được không thì chờ ([lib/url.c dòng 1170-1178](https://github.com/curl/curl/blob/curl-7_81_0/lib/url.c#L1170-L1178)). Khi kết nối đầu chọn được `h2`, cả 20 request đi chung kết nối đó, đúng RFC 9113 mục 9.1.
- **Chrome với HTTP/1.1 dùng 6 kết nối.** Chromium cho mỗi nhóm socket tối đa 6 kết nối ([net/socket/client_socket_pool_manager.cc dòng 46-58](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/client_socket_pool_manager.cc#46)). 21 request, gồm trang và 20 icon, chia ra 5, 4, 3, 3, 3 và 3 trên sáu kết nối, khớp giữa log của nginx và số lần dùng trong NetLog. Có 14 lần một request phải chờ vì nhóm đã đủ 6 socket ([net/socket/transport_client_socket_pool.cc dòng 461-469](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#461)). Đó là head-of-line blocking của HTTP/1.1 nhìn từ phía trình duyệt. Phần cuối mục này cho thấy request nào phải chờ, và vì sao cách chia là 5, 4, 3, 3, 3, 3. Dòng `preconnect` giống mục 4.3: Chrome kết nối sẵn một socket cho trang, rồi bù cho nhóm đủ hai socket.
- **Chrome với HTTP/2 dùng một session.** Không request nào phải chờ. Chrome vẫn mở hai kết nối TCP lúc kết nối sẵn. Kết nối thứ nhất được pool giao cho job lập session HTTP/2, và session đó chở cả 21 stream. Lúc lập session, job đóng mọi socket đang rảnh trong nhóm, vì các request sau sẽ đi qua session ([net/http/http_stream_factory_job.cc dòng 1308-1312](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_stream_factory_job.cc#1308)). Kết nối thứ hai bị đóng như vậy khi chưa chở request nào, với lý do `Switching to HTTP2 session`, nên nginx chỉ ghi một kết nối với 21 request. Kết nối thứ nhất về lại pool khi Chrome thoát và đóng session. Lúc đó socket đã đóng, nên pool ghi lý do `Connection was closed when it was returned to the pool`. Ở một số lần chạy, dòng của kết nối thứ hai là `Socket pool destroyed`. Phần cuối mục này cho điều kiện của mỗi kết cục.

Hai client cho hai con số khác nhau với HTTP/1.1, 20 và 6, vì RFC 9112 không đặt giới hạn. Với HTTP/2, cả hai cùng ra một kết nối, đúng điều RFC 9113 mục 9.1 muốn.

**Chrome qua 40 lần chạy.** Script dưới đây chạy lại lab đầu mục này 40 lần, mỗi lần một lab mới. Nó giữ NetLog của ca 3 (Chrome, HTTP/1.1) và ca 4 (Chrome, HTTP/2). Chương trình Python thứ nhất dựng lại việc của socket pool trong NetLog ca 3 của lần 1. Với mỗi request, nó in lúc request hỏi pool, việc pool làm ngay, rồi socket mà request nhận, lúc nào và từ đâu. Chương trình thứ hai in mỗi lần chạy một dòng cho ca 3 và ca 4, rồi đếm số lần gặp mỗi kết quả. Nó dùng hàm `replay` của chương trình thứ nhất, nên hai file phải nằm cùng thư mục.

<details>
<summary>Code (ver_conns_runs.sh)</summary>

```bash
#!/bin/bash
# Run ver_conns.sh N times (default 10), each run in a new lab. Keeps what
# ver_conns.sh printed in runs/<i>/out.txt and the NetLogs of its two Chrome
# cases in runs/<i>/net1.json (case 3, HTTP/1.1) and runs/<i>/net2.json
# (case 4, HTTP/2). ver_sum.py reads them. Prints nothing. Needs no root:
#   bash ver_conns_runs.sh [N]
set -eu
for i in $(seq ${1:-10}); do
    mkdir -p runs/$i
    unshare --user --map-root-user --net --mount bash -c \
        ". ./ver_conns.sh > runs/$i/out.txt; cp /run/conns/net1.json /run/conns/net2.json runs/$i/"
done
```

</details>

<details>
<summary>Code (ver_pool.py)</summary>

```python
#!/usr/bin/env python3
# Replay the HTTP/1.1 socket pool of a Chrome NetLog from ver_conns.sh
# (case 3) for the web server 198.51.100.10. Times are ms after the page
# request asked the pool for a socket. One line per request, in the order
# the requests asked:
#   req URL PRIORITY at MS: WHAT THE POOL DID AT ONCE -> SOCKET at MS, HOW
# PRIORITY is the one the request had when it asked the pool; A>B means
# the page raised it to B later, while the request waited.
# what the pool did at once (net/socket/transport_client_socket_pool.cc):
#   idle socket, used     an idle socket that already carried a request
#   idle socket, unused   an idle socket that a preconnect opened
#   new connect job       a new TCP connection, the group had a free slot
#   wait for preconnect   a preconnect connection still connecting
#   stalled               the group already had 6 sockets
# how it got its socket: at once, "connect job done" (a connection the
# request did not open itself may finish first) or "released by URL" (the
# request that used the socket before). Then one line per TCP connection
# (S1, S2, ... in the order Chrome opened them) with the requests it
# carried and when it got each of them, and a count of each first decision.
#   python3 ver_pool.py net.json
import json
import sys

server = '198.51.100.10'
first = ['idle socket, used', 'idle socket, unused', 'new connect job',
         'wait for preconnect', 'stalled']


def replay(path):                             # requests (in asking order) and sockets of one NetLog
    log = json.load(open(path))
    names = {v: k for k, v in log['constants']['logEventTypes'].items()}
    evs = [(names[e['type']], e) for e in log['events']]
    by_source = {}
    for i, (n, e) in enumerate(evs):
        by_source.setdefault(e['source']['id'], []).append((i, n, e))
    sockets = []                              # socket source ids, S1 first
    for sid, lst in by_source.items():
        if any(n == 'TCP_CONNECT' and e['phase'] == 1 and e['params']['address_list'][0].startswith(server + ':')
               for i, n, e in lst):
            sockets.append(sid)
    users = {s: [] for s in sockets}          # socket -> stream jobs, in order of use
    for s in sockets:
        for i, n, e in by_source[s]:
            if n == 'SOCKET_IN_USE' and e['phase'] == 1:
                users[s].append(e['params']['source_dependency']['id'])
    url_of = {}                               # stream job -> url of its request
    raised = {}                               # stream job -> (time, priority) the page set later
    for sid, lst in by_source.items():
        start = [e['params']['url'] for i, n, e in lst if n == 'URL_REQUEST_START_JOB' and e['phase'] == 1]
        for i, n, e in lst:
            if start and n == 'HTTP_STREAM_REQUEST_BOUND_TO_JOB':
                job = e['params']['source_dependency']['id']
                url_of[job] = start[0]
                raised[job] = [(j, p['params']['priority']) for j, m, p in lst if m == 'URL_REQUEST_SET_PRIORITY']
    reqs = []
    for job, url in url_of.items():
        if url.split('/')[2] != server:
            continue
        lst = by_source[job]
        ask = [(i, e) for i, n, e in lst if n == 'TCP_CLIENT_SOCKET_POOL_REQUESTED_SOCKET'][0]
        kinds = [n for i, n, e in lst]
        bound = [(i, e) for i, n, e in lst if n == 'SOCKET_POOL_BOUND_TO_SOCKET'][0]
        sock = bound[1]['params']['source_dependency']['id']
        before = evs[bound[0] - 1][0]         # the event just before the binding
        if 'SOCKET_POOL_STALLED_MAX_SOCKETS_PER_GROUP' in kinds:
            what = 'stalled'
        elif bound[0] - ask[0] <= 4 and before != 'SOCKET_POOL_BOUND_TO_CONNECT_JOB':
            what = 'idle socket, used' if 'SOCKET_POOL_REUSED_AN_EXISTING_SOCKET' in kinds else 'idle socket, unused'
        elif 'SOCKET_POOL_CONNECT_JOB_CREATED' in [n for n, e in evs[ask[0] + 1:ask[0] + 5]]:
            what = 'new connect job'
        else:
            what = 'wait for preconnect'
        prev = users[sock].index(job)
        if what.startswith('idle'):
            how = 'at once'
        elif before == 'SOCKET_POOL_BOUND_TO_CONNECT_JOB':
            how = 'connect job done'
        else:
            how = 'released by /' + url_of[users[sock][prev - 1]].split('/', 3)[3]
        prio = [e['params']['priority'] for i, n, e in lst if n == 'HTTP_STREAM_JOB' and e['phase'] == 1][0]
        later = [p for j, p in raised[job] if ask[0] < j < bound[0] and p != prio]
        if later:
            prio += '>' + later[-1]
        reqs.append({'job': job, 'url': '/' + url.split('/', 3)[3], 'prio': prio, 'ask': ask, 'what': what,
                     'sock': sockets.index(sock) + 1, 'got': int(bound[1]['time']), 'how': how})
    reqs.sort(key=lambda r: r['ask'][0])
    t0 = int(reqs[0]['ask'][1]['time'])
    for r in reqs:
        r['ask'] = int(r['ask'][1]['time']) - t0
        r['got'] -= t0
    by_job = {r['job']: r for r in reqs}
    carried = {k + 1: [by_job[j] for j in users[s] if j in by_job] for k, s in enumerate(sockets)}
    return reqs, carried


if __name__ == '__main__':
    reqs, carried = replay(sys.argv[1])
    for r in reqs:
        print('req %-12s %-13s at %3d ms: %-19s -> S%d at %3d ms, %s'
              % (r['url'], r['prio'], r['ask'], r['what'], r['sock'], r['got'], r['how']))
    for k, rs in carried.items():
        print('S%d carried %d (at %s ms): %s' % (k, len(rs), ' '.join(str(r['got']) for r in rs),
                                                ' '.join(r['url'] for r in rs)))
    print('first decision: ' + ', '.join('%s %d' % (w, sum(r['what'] == w for r in reqs)) for w in first))
```

</details>

<details>
<summary>Code (ver_sum.py)</summary>

```python
#!/usr/bin/env python3
# Summarize the runs of ver_conns_runs.sh. One line per run:
#   case 3: the stall count and the requests per connection that
#     ver_conns.sh printed, and the first decision of the pool for the 21
#     requests (ver_pool.py): idle used / idle unused / new connect job /
#     wait for preconnect / stalled
#   case 4: why the pool let TCP connections 1 and 2 go (ver_conns.sh:
#     "closed" = Connection was closed when it was returned to the pool,
#     "switch" = Switching to HTTP2 session, "destroyed" = Socket pool
#     destroyed), then for connection 2, against the moment Chrome created
#     the HTTP/2 session on connection 1: when its TCP connect ended (ms),
#     whether its TLS handshake ended before or after (order of the two
#     events in the NetLog) and how many ms apart, whether its certificate
#     check joined the check that connection 1 started ("joined") or not
#     ("alone"), and how many ms after connection 1's certificate its
#     certificate arrived
# Then the count of each distinct result over all runs, in how many runs
# case 3 put the same requests on the same sockets as run 1, and the range
# of connection 2's TCP connect end against the session.
#   python3 ver_sum.py runs
import json
import os
import sys
from collections import Counter

from ver_pool import first, replay

server = '198.51.100.10'
short = {'Connection was closed when it was returned to the pool': 'closed',
         'Switching to HTTP2 session': 'switch', 'Socket pool destroyed': 'destroyed'}


def case4(path):                              # connection 2 of case 4 against the HTTP/2 session
    log = json.load(open(path))
    names = {v: k for k, v in log['constants']['logEventTypes'].items()}
    socks = []
    at = {}                                   # (socket, event) -> (index, time, params) of its first one
    for i, e in enumerate(log['events']):
        n = names[e['type']]
        sid = e['source']['id']
        if n == 'TCP_CONNECT' and e['phase'] == 1 and e['params']['address_list'][0].startswith(server + ':'):
            socks.append(sid)
        key = (sid, n, e['phase'])
        if key not in at:
            at[key] = (i, int(e['time']), e.get('params', {}))
        if n == 'HTTP2_SESSION' and e['phase'] == 1 and 'session' not in at:
            at['session'] = (i, int(e['time']))
    s1, s2 = socks[:2]
    tcp = at[(s2, 'TCP_CONNECT', 2)][1] - at['session'][1]
    done = at[(s2, 'SSL_CONNECT', 2)]
    order = 'before' if done[0] < at['session'][0] else 'after'
    job1 = at[(s1, 'CERT_VERIFIER_REQUEST_BOUND_TO_JOB', 0)][2]['source_dependency']['id']
    job2 = at.get((s2, 'CERT_VERIFIER_REQUEST_BOUND_TO_JOB', 0))
    joined = 'joined' if job2 and job2[2]['source_dependency']['id'] == job1 else 'alone'
    gap = at[(s2, 'SSL_CERTIFICATES_RECEIVED', 0)][1] - at[(s1, 'SSL_CERTIFICATES_RECEIVED', 0)][1]
    return tcp, order, done[1] - at['session'][1], joined, gap


def grab(lines, prefix):                      # the rest of the lines that start with prefix
    return [x[len(prefix):] for x in lines if x.startswith(prefix)]


c3, c4 = Counter(), Counter()
tcps = []
maps = []
runs = sorted(os.listdir(sys.argv[1]), key=int)
for r in runs:
    d = os.path.join(sys.argv[1], r)
    out = open(os.path.join(d, 'out.txt')).read().split('== ')
    three = [x for x in out if x.startswith('3 ')][0].splitlines()
    four = [x for x in out if x.startswith('4 ')][0].splitlines()
    stalls = grab(three, 'netlog: requests to %s: 21, stalled at max sockets per group: ' % server)[0]
    split = grab(three, 'nginx: 21 requests HTTP/1.1; connections 6, requests per connection: ')[0]
    reqs, carried = replay(os.path.join(d, 'net1.json'))
    decision = '/'.join(str(sum(q['what'] == w for q in reqs)) for w in first)
    maps.append([[q['url'] for q in rs] for rs in carried.values()])
    let_go = [x.split('pool let it go: ')[1] for x in four if x.startswith('netlog: tcp connection')]
    tcp, order, ms, joined, gap = case4(os.path.join(d, 'net2.json'))
    print('run %s: case 3 %s, %s, %s; case 4 %s, %s; conn 2 TCP %+d ms, TLS %s %+d ms, %s, cert +%d ms'
          % (r, stalls, split, decision, short.get(let_go[0], let_go[0]), short.get(let_go[1], let_go[1]),
             tcp, order, ms, joined, gap))
    tcps.append(tcp)
    c3['case 3: stalled %s, split %s, first decisions %s' % (stalls, split, decision)] += 1
    c4['case 4: conn 1 %s; conn 2 %s' % (let_go[0], let_go[1])] += 1
    c4['case 4: conn 2 TLS done %s session, check %s -> conn 2 %s' % (order, joined, let_go[1])] += 1
print('runs: %d' % len(runs))
for key, n in list(c3.items()) + sorted(c4.items()):
    print('%2d x %s' % (n, key))
print('case 3: same requests on the same sockets as run 1 in %d of %d runs'
      % (sum(m == maps[0] for m in maps), len(runs)))
print('case 4: conn 2 TCP connect ended %d to %d ms before the session in %d of %d runs'
      % (-max(tcps), -min(tcps), sum(x < 0 for x in tcps), len(runs)))
```

</details>

<details>
<summary>Output</summary>

```bash
bash ver_conns_runs.sh 40
python3 ver_pool.py runs/1/net1.json
# -> req /            HIGHEST       at   0 ms: wait for preconnect -> S1 at  18 ms, connect job done
# -> req /icon/1.svg  LOWEST        at  45 ms: idle socket, used   -> S1 at  45 ms, at once
# -> req /icon/2.svg  LOWEST        at  45 ms: idle socket, unused -> S2 at  45 ms, at once
# -> req /icon/3.svg  LOWEST>MEDIUM at  47 ms: new connect job     -> S3 at 110 ms, released by /icon/9.svg
# -> req /icon/4.svg  LOWEST>MEDIUM at  48 ms: new connect job     -> S4 at 111 ms, released by /icon/11.svg
# -> req /icon/5.svg  LOWEST>MEDIUM at  49 ms: new connect job     -> S5 at 111 ms, released by /icon/7.svg
# -> req /icon/6.svg  LOWEST>MEDIUM at  49 ms: new connect job     -> S6 at 111 ms, released by /icon/18.svg
# -> req /icon/12.svg MEDIUM        at  55 ms: stalled             -> S1 at  66 ms, released by /icon/1.svg
# -> req /icon/14.svg MEDIUM        at  55 ms: stalled             -> S2 at  66 ms, released by /icon/2.svg
# -> req /icon/10.svg MEDIUM        at  56 ms: stalled             -> S3 at  68 ms, connect job done
# -> req /icon/15.svg MEDIUM        at  56 ms: stalled             -> S4 at  68 ms, connect job done
# -> req /icon/17.svg MEDIUM        at  56 ms: stalled             -> S5 at  69 ms, connect job done
# -> req /icon/8.svg  MEDIUM        at  57 ms: stalled             -> S6 at  70 ms, connect job done
# -> req /icon/16.svg MEDIUM        at  57 ms: stalled             -> S1 at  87 ms, released by /icon/12.svg
# -> req /icon/13.svg MEDIUM        at  57 ms: stalled             -> S2 at  88 ms, released by /icon/14.svg
# -> req /icon/9.svg  MEDIUM        at  57 ms: stalled             -> S3 at  88 ms, released by /icon/10.svg
# -> req /icon/11.svg MEDIUM        at  57 ms: stalled             -> S4 at  89 ms, released by /icon/15.svg
# -> req /icon/7.svg  MEDIUM        at  57 ms: stalled             -> S5 at  90 ms, released by /icon/17.svg
# -> req /icon/18.svg MEDIUM        at  58 ms: stalled             -> S6 at  90 ms, released by /icon/8.svg
# -> req /icon/20.svg MEDIUM        at  58 ms: stalled             -> S1 at 108 ms, released by /icon/16.svg
# -> req /icon/19.svg MEDIUM        at  58 ms: stalled             -> S2 at 109 ms, released by /icon/13.svg
# -> S1 carried 5 (at 18 45 66 87 108 ms): / /icon/1.svg /icon/12.svg /icon/16.svg /icon/20.svg
# -> S2 carried 4 (at 45 66 88 109 ms): /icon/2.svg /icon/14.svg /icon/13.svg /icon/19.svg
# -> S3 carried 3 (at 68 88 110 ms): /icon/10.svg /icon/9.svg /icon/3.svg
# -> S4 carried 3 (at 68 89 111 ms): /icon/15.svg /icon/11.svg /icon/4.svg
# -> S5 carried 3 (at 69 90 111 ms): /icon/17.svg /icon/7.svg /icon/5.svg
# -> S6 carried 3 (at 70 90 111 ms): /icon/8.svg /icon/18.svg /icon/6.svg
# -> first decision: idle socket, used 1, idle socket, unused 1, new connect job 4, wait for preconnect 1, stalled 14
python3 ver_sum.py runs
# -> run 1: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 2: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 3: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -21 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 4: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 5: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 6: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -22 ms, TLS before +0 ms, joined, cert +4 ms
# -> run 7: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -22 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 8: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 9: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 10: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 11: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 12: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +4 ms
# -> run 13: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -22 ms, TLS before +0 ms, joined, cert +5 ms
# -> run 14: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before -1 ms, joined, cert +2 ms
# -> run 15: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 16: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before -1 ms, joined, cert +2 ms
# -> run 17: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 18: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 19: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before -1 ms, joined, cert +2 ms
# -> run 20: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 21: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -22 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 22: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 23: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 24: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 25: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 26: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before -1 ms, joined, cert +2 ms
# -> run 27: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 28: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, destroyed; conn 2 TCP -21 ms, TLS after +0 ms, alone, cert +5 ms
# -> run 29: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -22 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 30: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +5 ms
# -> run 31: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 32: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 33: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -25 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 34: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -26 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 35: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 36: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, destroyed; conn 2 TCP -20 ms, TLS after +2 ms, alone, cert +6 ms
# -> run 37: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 38: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -24 ms, TLS before +0 ms, joined, cert +3 ms
# -> run 39: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, switch; conn 2 TCP -23 ms, TLS before +0 ms, joined, cert +2 ms
# -> run 40: case 3 14, 5 4 3 3 3 3, 1/1/4/1/14; case 4 closed, destroyed; conn 2 TCP -20 ms, TLS after +1 ms, alone, cert +5 ms
# -> runs: 40
# -> 40 x case 3: stalled 14, split 5 4 3 3 3 3, first decisions 1/1/4/1/14
# ->  3 x case 4: conn 1 Connection was closed when it was returned to the pool; conn 2 Socket pool destroyed
# -> 37 x case 4: conn 1 Connection was closed when it was returned to the pool; conn 2 Switching to HTTP2 session
# ->  3 x case 4: conn 2 TLS done after session, check alone -> conn 2 Socket pool destroyed
# -> 37 x case 4: conn 2 TLS done before session, check joined -> conn 2 Switching to HTTP2 session
# -> case 3: same requests on the same sockets as run 1 in 40 of 40 runs
# -> case 4: conn 2 TCP connect ended 20 to 26 ms before the session in 40 of 40 runs
```

</details>

Tên `S1` tới `S6` đánh số kết nối TCP theo thứ tự Chrome mở chúng. Thời điểm tính bằng ms sau lúc request trang hỏi pool. Dòng `40 x case 3` và dòng `same requests on the same sockets as run 1 in 40 of 40 runs` cho thấy ca 3 giống nhau ở cả 40 lần: cùng 14 lần chờ, cùng cách chia, và mỗi request rơi vào cùng socket. Chỉ thời điểm xê dịch vài ms.

**Ai được socket ngay, ai phải chờ.** Các dòng `req` theo thứ tự request hỏi pool:

- Lúc mở trang, Chrome kết nối sẵn S1 cho trang, rồi S2 cho nhóm đủ hai socket. Request trang (HIGHEST, 0 ms) thấy S1 đang kết nối. Nó chờ S1 thay vì mở kết nối thứ ba (`wait for preconnect`, [transport_client_socket_pool.cc dòng 454-458](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#454)). S2 kết nối xong khi không có request nào chờ, nên nằm rảnh mà chưa dùng.
- Các icon hỏi pool từ 45 tới 58 ms, khi response của trang đã xong và S1 đã rảnh. Icon 1 lấy S1, vì pool chọn socket rảnh đã từng dùng trước ([dòng 596-599](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#596)). Icon 2 lấy S2, socket rảnh còn lại ([dòng 604-608](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#604)).
- Icon 3 tới 6 không còn socket rảnh. Nhóm mới có 2 socket, chưa tới 6, nên mỗi icon mở một kết nối mới, S3 tới S6 (`new connect job`).
- Icon 7 tới 20 gặp nhóm đã đủ 6 socket, nên phải chờ (`stalled`, [dòng 461-469](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#461)). Dòng `first decision` đếm 14 request như vậy, đúng con số 14 ở dòng `stalled at max sockets per group` trong Output của lab đầu mục.

**Thứ tự ưu tiên.** Icon 7 tới 20 hỏi pool với mức MEDIUM. Icon 3 tới 6 hỏi với mức LOWEST, và trang nâng chúng lên MEDIUM vài ms sau (`LOWEST>MEDIUM`). Pool không thấy lần nâng đó, vì job chỉ chuyển mức mới xuống pool khi đã nhận socket ([http_stream_factory_job.cc dòng 322-324](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_stream_factory_job.cc#322), [client_socket_handle.cc dòng 159](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/client_socket_handle.cc#159)). Hàng chờ của pool xếp "by priority and then FIFO" ([priority_queue.h dòng 26](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/base/priority_queue.h#26)), và pool luôn lấy request có mức cao nhất ([transport_client_socket_pool.cc dòng 1955](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1955), [dòng 1967](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1967)). Vì vậy 14 icon MEDIUM đứng trước icon 3 tới 6.

**Thứ tự trả socket.** Phần `-> Sk at MS, HOW` của mỗi dòng ghi socket mà request nhận, và nhận từ đâu:

1. 66 ms: icon 1 và 2 xong. S1 và S2 về danh sách rảnh, và pool phục vụ request đầu hàng chờ ([transport_client_socket_pool.cc dòng 1119-1120](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1119), [dòng 1253](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1253)). Hai socket đi tới icon 12 và 14, hai icon MEDIUM hỏi đầu tiên.
2. 68-70 ms: bốn kết nối do icon 3 tới 6 mở đã xong. Kết nối mới không thuộc request đã mở nó, mà đi tới request đầu hàng chờ ([dòng 1439](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1439)). S3 tới S6 đi tới icon 10, 15, 17 và 8 (`connect job done`).
3. 87-90 ms: sáu socket về pool và đi tới sáu icon MEDIUM kế tiếp.
4. 108-111 ms: sáu socket về pool lần nữa. S1 và S2 lấy icon 20 và 19, hai icon MEDIUM cuối. S3 tới S6 lấy icon 3 tới 6, những icon đã hỏi từ 47-49 ms nhưng nhận socket sau cùng.

**Cách chia 5, 4, 3, 3, 3, 3.** Mỗi socket chở một request mỗi lượt. S1 và S2 sẵn sàng từ 45 ms. S3 tới S6 chỉ sẵn sàng từ 68-70 ms, sau một lần bắt tay TCP, nên S1 và S2 kịp thêm một lượt. S1 chở trang và 4 icon, S2 chở 4 icon, S3 tới S6 mỗi socket 3 icon. Các dòng `S1 carried 5` tới `S6 carried 3` khớp với `5 4 3 3 3 3` mà nginx in.

**Hai kết cục của kết nối 2 ở ca 4.** Ở cả 40 lần, kết nối 1 có lý do `Connection was closed when it was returned to the pool`. Trong Output này, kết nối 2 có `Switching to HTTP2 session` 37 lần và `Socket pool destroyed` 3 lần. Điều quyết định là bắt tay TLS của kết nối 2 xong trước hay sau lúc Chrome lập session HTTP/2 trên kết nối 1. Chương trình đếm kết quả qua 40 lần chạy so thứ tự hai sự kiện đó trong NetLog: `TLS done before session` luôn đi với `switch`, còn `TLS done after session` luôn đi với `destroyed`. Bắt tay TCP không quyết định, vì nó luôn xong 20 tới 26 ms trước session.

- **Xong trước session.** Lúc lập session, job đóng mọi socket rảnh trong nhóm với lý do `Switching to HTTP2 session` ([http_stream_factory_job.cc dòng 1308-1312](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/http/http_stream_factory_job.cc#1308)). Kết nối 2 khi đó đã rảnh, nên bị đóng.
- **Xong sau session.** Lệnh đóng chỉ đi qua danh sách socket rảnh ([transport_client_socket_pool.cc dòng 1016-1025](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1016)), mà kết nối đang bắt tay TLS chưa nằm trong đó. Bắt tay xong khi không có request nào chờ, nên socket vào danh sách rảnh ([dòng 1450-1452](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1450)). Mọi request sau đi qua session, nên socket nằm rảnh tới khi Chrome thoát. Khi bị hủy, pool đóng nó với lý do `Socket pool destroyed` ([dòng 195](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#195), [dòng 67-68](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#67)).

**Vì sao thường là xong trước.** Chứng chỉ của kết nối 2 đến sau chứng chỉ của kết nối 1 từ 2 tới 6 ms (`cert +N ms`). Thường thì nó đến khi việc kiểm chứng chỉ của kết nối 1 còn chạy. Yêu cầu kiểm của kết nối 2 khi đó nhập vào việc đang chạy (`joined`, [coalescing_cert_verifier.cc dòng 413-417](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/cert/coalescing_cert_verifier.cc#413)). Khi việc kiểm xong, một vòng lặp báo kết quả cho mọi yêu cầu đã nhập ([dòng 294-307](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/cert/coalescing_cert_verifier.cc#294)), nên bắt tay của kết nối 2 xong ngay sau kết nối 1. Còn job HTTP chỉ nhận kết nối 1 qua một task đăng sau ([transport_client_socket_pool.cc dòng 1508-1519](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/socket/transport_client_socket_pool.cc#1508)). Tới lúc task đó lập session, kết nối 2 đã rảnh. Ở 3 lần `after`, chứng chỉ của kết nối 2 đến sau 5 hoặc 6 ms, được kiểm riêng (`alone`), và bắt tay xong sau session. Trong Output này `joined` luôn đi với `before`. Dù vậy, điều kiện vẫn là thứ tự hai sự kiện, còn `joined` chỉ là lý do thường gặp của thứ tự `before`.

**Khác biệt khi chạy lại.** Các giá trị ms ở dòng `req` và `S` xê dịch vài ms, còn request, quyết định, socket và thứ tự trả socket giữ nguyên. Dòng `40 x case 3` và dòng `same requests on the same sockets` cũng giữ nguyên. Ở các dòng `run`, giá trị ms, `cert +N ms`, `joined` hay `alone`, và số lần `switch` hay `destroyed` đổi theo lần chạy. `destroyed` thường chỉ chiếm vài lần trong 40. Khoảng ms ở dòng cuối cũng đổi.

## 10. Sai lầm thường gặp

1. **Tự viết request HTTP/1.1 mà quên `Host`.** Dòng request chỉ có đường dẫn, còn tên site đi trong `Host`. Thiếu field này, nginx trả 400 (mục 2.5).
2. **Lấy địa chỉ client từ phần tử đầu của `X-Forwarded-For`.** Client tự viết được field này. nginx giữ nguyên phần client gửi và chỉ nối địa chỉ thật vào bên phải. Chỉ những phần tử do proxy của chính mình thêm vào mới tin được (mục 2.6).
3. **Đặt tên field có dấu gạch dưới.** `X_Tag` là tên hợp lệ, nhưng nginx mặc định bỏ dòng đó và chỉ ghi một dòng log mức info (mục 3.2).
4. **Làm việc có tác dụng phụ bằng GET.** GET là phương thức an toàn, nên crawler và cơ chế tải trước gửi nó mà không hỏi ai. Một link kiểu `page?do=delete` sẽ bị gọi tới (mục 4.1).
5. **Tin rằng client không bao giờ tự gửi lại POST.** curl và Chrome gửi lại POST khi kết nối đang dùng lại bị đóng trước byte đầu của response. Server có thể áp dụng cùng một POST hai hay ba lần, nên ứng dụng phải tự nhận ra request lặp (mục 4.3).
6. **Dựa vào reason phrase.** Client bỏ qua phần chữ sau mã số. nginx gửi mã lạ không kèm reason phrase, và gửi tên cũ `Request Entity Too Large` cho 413 (mục 5.1, 5.4).
7. **Trả 301 hay 302 cho một POST rồi chờ POST tới địa chỉ mới.** curl và Chrome đổi POST thành GET với 301, 302 và 303. Muốn giữ phương thức và content thì dùng 307 hay 308 (mục 5.3).
8. **Coi `Content-Length` là kích thước file.** Field này đếm byte của content sau content coding. Với response gzip, nginx xóa hẳn field này và gửi chunked (mục 6.1, 6.3).
9. **Nén response mà không gửi `Vary`.** Cache phía trước không biết response được chọn theo `Accept-Encoding`, nên có thể đưa bản gzip cho client không giải nén được (mục 6.2). `gzip_vary` của nginx mặc định tắt ([ngx_http_core_module.c dòng 3995](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3995)).
10. **Bỏ `Content-Type`.** Bên nhận được phép đoán kiểu bằng MIME sniffing. Chrome dựng trang không có `Content-Type` thành DOM HTML, còn cùng byte đó với `text/plain` chỉ hiện thành văn bản (mục 6.1, 6.3).
11. **Coi ETag của nginx là validator mạnh thật.** ETag ghép từ mtime tính theo giây và kích thước file. File đổi nội dung mà giữ kích thước và giây của mtime thì ETag không đổi, và cả cache lẫn `If-Range` đều nhận nhầm (mục 7.1, 8.4).
12. **Gửi `If-Match` tới PUT của module dav.** Module dav không đọc field điều kiện nào. Hai người sửa cùng một file thì bản sửa của người thứ nhất mất (mục 7.3).
13. **Tin rằng server luôn cắt theo `Range`.** Server được bỏ qua `Range` và trả 200 với cả representation. nginx làm vậy khi tổng các khoảng lớn hơn file, khi response được nén, hay khi response từ upstream không có `proxy_force_ranges` (mục 8.2, 8.3). Client phải xem status và `Content-Range`.
14. **Tải tiếp bằng `curl -C -` mà không có `If-Range`.** curl không tự gửi `If-Range`. File trên server đã đổi thì curl nối hai bản thành một file không có ở đâu cả (mục 8.4).
15. **Gửi `Upgrade: h2c` để bật HTTP/2.** RFC 9113 đã bỏ cơ chế này, và nginx 1.30.9 trả lời bằng HTTP/1.1 như không có gì. Với `https` thì dùng ALPN, với `http` thì dùng prior knowledge (mục 9.3).
16. **Nghĩ HTTP/2 đã hết head-of-line blocking.** HTTP/2 bỏ được head-of-line blocking ở tầng HTTP, nhưng mọi stream vẫn đi chung một kết nối TCP. Mất một gói thì mọi stream cùng chờ (mục 9.4).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem request, response và bắt tay TLS | `curl -v https://www.example.net/` |
| In phần đầu response, bỏ body | `curl -s -D - -o /dev/null URL` |
| Chọn phiên bản | `--http1.0`, `--http1.1`, `--http2` (h2 qua ALPN), `--http2-prior-knowledge` (h2c) |
| In phiên bản và status mà curl nhận | `curl -s -o /dev/null -w '%{http_version} %{response_code}\n' URL` |
| Gửi tới một địa chỉ mà không hỏi DNS | `curl --resolve www.example.net:443:198.51.100.10 https://www.example.net/` |
| Đi qua proxy | `curl -x http://PROXY:PORT URL` |
| Theo chuyển hướng | `curl -L --max-redirs 5 URL` |
| Xin nén và để curl tự giải nén | `curl --compressed URL` |
| Lấy nguyên byte gzip | `curl -H 'Accept-Encoding: gzip' -o page.gz URL` |
| Request có điều kiện | `curl -H 'If-None-Match: "6b0e7e80-61"' URL` |
| Lấy một hay nhiều khoảng | `curl -r 0-99 URL`, `curl -r 0-9,20-29 URL` |
| Tải tiếp an toàn | `curl -C - -H 'If-Range: "ETAG"' -O URL`, mã thoát 33 thì tải lại từ đầu |
| PUT một file | `curl -T FILE URL` |
| Nhiều transfer song song | `curl --parallel --parallel-max 20 URL...` |

</div>

<div align="center">

| Mã | Nghĩa | Mục |
|---:|:---|:---|
| 101 | Đổi giao thức theo `Upgrade` | 5.2, 9.3 |
| 200 | Thành công; với `Range` nghĩa là server gửi cả representation | 8.1 |
| 201 | PUT tạo representation mới | 4.2 |
| 204 | Thành công, không có content, như PUT thay file hay DELETE | 4.2 |
| 206 | Một hay nhiều khoảng | 8.1 |
| 301, 302, 303 | Chuyển hướng; curl và Chrome đổi POST thành GET | 5.3 |
| 304 | Bản client đang giữ vẫn dùng được | 7.2 |
| 307, 308 | Chuyển hướng, giữ phương thức và content | 5.3 |
| 400 | Request sai cú pháp, thiếu `Host` hay có field sai | 2.5, 3.3 |
| 405 | nginx không cho phương thức này, và không gửi `Allow` | 4.2 |
| 412 | Điều kiện sai, thường là `If-Match` | 7.2, 7.3 |
| 414 | Dòng request dài hơn 8192 byte, với cấu hình mặc định của nginx | 3.4 |
| 416 | Không khoảng nào đáp ứng được | 8.2 |
| 421 | Request tới server không phục vụ origin đó | 2.5 |
| 502, 504 | Gateway không nhận được response hợp lệ, hay chờ quá lâu | 5.4 |
| 505 | Không hỗ trợ major của phiên bản trong request | 9.1 |

</div>

Bảng dưới đây gom các directive nginx mà note đã dùng. Cột mặc định lấy từ các hàm gộp cấu hình của nginx 1.30.9 ([ngx_http_core_module.c dòng 3573-3579](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3573-L3579), [dòng 3872-3875](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3872-L3875), [dòng 3959-3960](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3959-L3960), [dòng 3972](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3972), [dòng 3995](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3995), [ngx_http_proxy_module.c dòng 3683-3684](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_proxy_module.c#L3683-L3684), [ngx_http_v2_module.c dòng 342](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_module.c#L342)).

<div align="center">

| Directive | Mặc định | Tác dụng | Mục |
|:---|:---|:---|:---|
| `http2` | off | HTTP/2 trên port đó, h2 qua ALPN và h2c qua prior knowledge | 9.3 |
| `underscores_in_headers` | off | Nhận tên field có `_` | 3.2 |
| `ignore_invalid_headers` | on | Bỏ dòng field có tên lạ và vẫn phục vụ request | 3.3 |
| `absolute_redirect` | on | Viết `Location` thành URI tuyệt đối | 5.3 |
| `gzip_vary` | off | Thêm `Vary: Accept-Encoding` cho response gzip được | 6.3 |
| `etag` | on | Gửi ETag ghép từ mtime và kích thước | 7.1 |
| `if_modified_since` | exact | Cách so `If-Modified-Since` với mtime | 7.2 |
| `max_ranges` | không giới hạn | Số khoảng tối đa trong một request | 8.2 |
| `proxy_force_ranges` | off | Cho phép cắt response từ upstream | 8.2 |

</div>

- Mọi phiên bản HTTP dùng chung ngữ nghĩa của RFC 9110: phương thức, status, field và content. HTTP/1.1, HTTP/2 và HTTP/3 chỉ khác cách đóng khung và cách dùng kết nối.
- Request HTTP/1.1 phải có `Host`, vì server chọn site theo field này. HTTP/2 mang tên site trong `:authority`.
- GET, HEAD, OPTIONS và TRACE là phương thức an toàn. PUT và DELETE không an toàn nhưng idempotent. POST không có tính chất nào trong hai, vậy mà vẫn bị client tự gửi lại.
- ETag và Last-Modified cho client hỏi "bản của tôi còn mới không" (304), và chặn việc ghi đè bản mới hơn (412).
- `Range` chỉ là lời xin. Server có quyền trả cả representation với 200.
- HTTP/1.1 cần nhiều kết nối để tải song song, và Chrome mở tối đa 6 kết nối cho mỗi host. HTTP/2 chở mọi request tới một origin trên một kết nối.

## 12. Nguồn tham khảo

- R. Fielding, M. Nottingham, J. Reschke, RFC 9110, *HTTP Semantics*, 2022, gần như toàn bộ. Mục 2.5 về phiên bản, mục 3 về vai trò và bên trung gian, mục 4 về URI và origin, mục 5 và 6 về field và thông điệp, mục 7 về định tuyến và `Host`. Mục 8 về metadata và validator, mục 9 về phương thức, mục 12 về thương lượng nội dung, mục 13 về request có điều kiện, mục 14 về khoảng, mục 15 về status. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9110)
- R. Fielding, M. Nottingham, J. Reschke, RFC 9112, *HTTP/1.1*, 2022, dòng đầu và `Host` (mục 2-4), độ dài thông điệp (mục 6), kết nối và pipelining (mục 9), HTTP/0.9 (phụ lục C.1). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9112)
- R. Fielding, M. Nottingham, J. Reschke, RFC 9111, *HTTP Caching*, 2022, mục 4.1 về `Vary` và mục 4.3.2 về field điều kiện mà cache không được xét. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9111)
- M. Thomson, C. Benfield, RFC 9113, *HTTP/2*, 2022, cách bắt đầu HTTP/2 (mục 3), frame và SETTINGS (mục 4.1, 6.5.2), pseudo-header và cookie (mục 8), số kết nối (mục 9.1), việc bỏ `Upgrade: h2c` (phụ lục B). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9113)
- M. Belshe, R. Peon, M. Thomson, RFC 7540, *Hypertext Transfer Protocol Version 2 (HTTP/2)*, 2015, mục 3.2 về `Upgrade: h2c` và `HTTP2-Settings`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7540)
- M. Bishop, RFC 9114, *HTTP/3*, 2022, mục 1 và 3.1 về QUIC và cách tìm endpoint HTTP/3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9114)
- S. Friedl, A. Popov, A. Langley, E. Stephan, RFC 7301, *Transport Layer Security (TLS) Application-Layer Protocol Negotiation Extension*, 2014, mục 3.1 và 3.2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7301)
- M. Nottingham, P. McManus, J. Reschke, RFC 7838, *HTTP Alternative Services*, 2016, mục 3 về `Alt-Svc`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7838)
- B. Schwartz, M. Bishop, E. Nygren, RFC 9460, *Service Binding and Parameter Specification via the DNS (SVCB and HTTPS Resource Records)*, 2023, mục 7.1 về `alpn`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9460)
- T. Berners-Lee, R. Fielding, H. Frystyk, RFC 1945, *Hypertext Transfer Protocol -- HTTP/1.0*, 1996, mục 3.1 về số phiên bản và mục 4.1 về Simple-Request. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1945)
- T. Berners-Lee, R. Fielding, L. Masinter, RFC 3986, *Uniform Resource Identifier (URI): Generic Syntax*, 2005, mục 5.2 về phân giải tham chiếu tương đối. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3986)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4.2.3 về chữ ký ECDSA, mục 4.4.3 về CertificateVerify và mục 5.2 về record được mã hóa. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- W. Polk, R. Housley, L. Bassham, RFC 3279, *Algorithms and Identifiers for the Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2002, mục 2.2.3 về `Ecdsa-Sig-Value`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3279)
- ITU-T, X.690 (02/2021), *ASN.1 encoding rules: Specification of BER, CER and DER*, mục 8.3 về cách mã hóa INTEGER. [itu.int](https://www.itu.int/rec/T-REC-X.690-202102-I/en)
- A. Phillips, M. Davis, RFC 4647, *Matching of Language Tags*, 2006, mục 3.3.1 về basic filtering. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4647)
- A. Petersson, M. Nilsson, RFC 7239, *Forwarded HTTP Extension*, 2014, mục 4 và 8.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7239)
- L. Dusseault, J. Snell, RFC 5789, *PATCH Method for HTTP*, 2010, mục 2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5789)
- A. Barth, RFC 6265, *HTTP State Management Mechanism*, 2011, mục 3 và 5.2 về `Set-Cookie`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6265)
- M. Nottingham, R. Fielding, RFC 6585, *Additional HTTP Status Codes*, 2012, mục 4 và 5 về 429 và 431. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6585)
- J. Reschke, RFC 7617, *The 'Basic' HTTP Authentication Scheme*, 2015, mục 2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7617)
- K. Oku, RFC 8297, *An HTTP Status Code for Indicating Hints*, 2017, mục 2 và 3 về 103 Early Hints. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8297)
- N. Freed, N. Borenstein, RFC 2046, *Multipurpose Internet Mail Extensions (MIME) Part Two: Media Types*, 1996, mục 5.1.1 về boundary của multipart. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2046)
- P. Deutsch, RFC 1952, *GZIP file format specification version 4.3*, 1996, mục 2.1 về thứ tự byte và mục 2.3.1 về header và trailer của gzip. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1952)
- J. Alakuijala, Z. Szabadka, RFC 7932, *Brotli Compressed Data Format*, 2016, mục 13 về đăng ký coding `br`. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7932)
- WHATWG, *Fetch Standard*, Living Standard, bản snapshot của commit `a6bf6049c21a475a4eb11e747021201174f1d683` ngày 2026-12-21, phần [HTTP-redirect fetch](https://fetch.spec.whatwg.org/commit-snapshots/a6bf6049c21a475a4eb11e747021201174f1d683/#http-redirect-fetch) về việc trình duyệt đổi phương thức khi chuyển hướng.
- nginx 1.30.9, mã nguồn tại tag [release-1.30.9](https://github.com/nginx/nginx/tree/release-1.30.9): parser và xử lý request trong `src/http/`, các filter như header, gzip, range, not-modified và chunked, và các module như static, dav, proxy, ssl và v2.
- curl 7.81.0, mã nguồn và tài liệu tại tag [curl-7_81_0](https://github.com/curl/curl/tree/curl-7_81_0): chủ yếu `lib/http.c`, `lib/transfer.c` và `lib/url.c`, cùng tài liệu `docs/libcurl/opts/CURLMOPT_PIPELINING.3` và `docs/cmdline-opts/post303.d`.
- OpenSSL 3.0.2, mã nguồn tại tag [openssl-3.0.2](https://github.com/openssl/openssl/tree/openssl-3.0.2): `SSL_select_next_proto` trong `ssl/ssl_lib.c` và callback ALPN trong `ssl/statem/statem_srvr.c`.
- Chromium 159.0.8154.112, mã nguồn [net/](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/net/): socket pool, hàng chờ theo mức ưu tiên, việc kiểm chứng chỉ dùng chung, việc gửi lại request, chuyển hướng và đọc response header. Thêm [chrome/browser/ssl/](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/browser/ssl/) và [chrome/common/chrome_features.cc](https://chromium.googlesource.com/chromium/src/+/refs/tags/159.0.8154.112/chrome/common/chrome_features.cc) về việc nâng `http` lên `https`.
- zlib 1.2.11, mã nguồn tại tag [v1.2.11](https://github.com/madler/zlib/tree/v1.2.11): `deflate.c`, `deflate.h`, `zutil.h` và `zlib.h`.
- Linux kernel v6.8, mã nguồn. [net/ipv4/tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c) về quickack, pingpong và FIN. [net/ipv4/tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c), [net/ipv4/tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c) và [net/ipv4/tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c) về TSO, ACK hoãn và backlog. [net/core/sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c) về giới hạn GSO, và [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc `tc` tự nạp module của qdisc.
