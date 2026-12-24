# TCP keepalive

> Đọc sau [tcp.md](../tcp.md) và [nat.md](../../../foundation/nat/nat.md) mục 4 về hạn của mapping NAT. Note này nói về kết nối TCP nhàn rỗi: vì sao nó hỏng khi đi qua NAT hay firewall, và cách keepalive giữ nó sống hoặc phát hiện bên kia đã mất.
>
> Điều đáng ngạc nhiên nhất: kết nối hỏng mà không bên nào được báo. Trong lab ở mục 2, router xóa mapping NAT sau 10 s im lặng và bỏ tin mà server gửi ở giây thứ 15. Laptop vẫn thấy kết nối mở, còn server cứ gửi lại mà không nhận lỗi nào.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và iptables 1.8.7. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> TCP không gửi gì khi không có dữ liệu, nên hai đầu không biết thiết bị ở giữa còn nhớ kết nối hay không. NAT và firewall có trạng thái thì xóa kết nối lâu không thấy packet. Keepalive gửi một segment rỗng sau mỗi khoảng im lặng. Bên kia ACK lại, và trạng thái ở giữa được làm mới.

- **Là gì**: segment không mang dữ liệu, với sequence lùi 1 byte, nên bên kia buộc phải trả lời bằng ACK (RFC 1122 mục 4.2.3.6). Ứng dụng bật nó cho từng socket bằng `SO_KEEPALIVE`.
- **Để làm gì**: để giữ mapping NAT và trạng thái của firewall, và để phát hiện bên kia đã mất khi không có gì để gửi. Bên kia đã khởi động lại thì trả lời bằng RST. Bên kia tắt hẳn thì không trả lời, và kết nối bị hủy sau vài probe.
- **Vì sao mặc định tắt**: RFC 1122 yêu cầu keepalive mặc định tắt, và khoảng im lặng mặc định trước probe đầu không dưới hai giờ. Lý do là probe có thể cắt một kết nối còn tốt trong lúc mạng gián đoạn ngắn, và tốn băng thông cho kết nối không ai dùng.

## 2. Kết nối nhàn rỗi qua NAT

Một kết nối TCP không có gì để gửi thì không gửi gì. Hai đầu không có timer nào hết hạn, nên kết nối nhàn rỗi có thể sống nhiều ngày. Thiết bị ở giữa thì khác. NAT và firewall có trạng thái giữ mỗi kết nối trong một bảng, và xóa dòng nào lâu không thấy packet ([nat.md](../../../foundation/nat/nat.md) mục 4). Conntrack của Linux giữ kết nối ESTABLISHED tới 5 ngày ([nf_conntrack_proto_tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_tcp.c#L64)). RFC 5382 mục 5 (REQ-5) yêu cầu NAT giữ ít nhất 2 giờ 4 phút, nhưng nhiều router gia đình và firewall giữ ngắn hơn.

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1. Router văn phòng xóa mapping NAT sau 10 s không có traffic, và bỏ mọi packet từ Internet gửi thẳng tới chính router, như phần lớn router gia đình. Một server trên máy web server im lặng 15 s, rồi đẩy tin "news" xuống laptop. Lab chạy hai lần: không có keepalive, và có keepalive mỗi 5 s.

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
// A server pushes a message to an idle client. The server accepts a
// connection, stays silent for 15 s, then sends "news". The client waits up
// to 20 s. With "keepalive" the client sends a TCP keepalive every 5 s.
//   g++ -std=c++17 -O2 -Wall -Wextra idle.cpp -o idle
//   ./idle server 198.51.100.10    and    ./idle client 198.51.100.10 [keepalive]
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(atoi(argv[3]));
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;

    if (!strcmp(argv[1], "server")) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        listen(fd, 1);
        int conn = accept(fd, nullptr, nullptr);
        sleep(15);
        send(conn, "news\n", 5, 0);
        sleep(6);                                 // keep the connection open while the client waits
        return 0;
    }

    if (argc == 5 && !strcmp(argv[4], "keepalive")) {
        int idle = 5, interval = 5, count = 3;
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);         // first probe after 5 s of silence
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof interval);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof count);
    }
    auto t0 = std::chrono::steady_clock::now();
    connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    pollfd p{fd, POLLIN, 0};
    char buf[16] = {};
    if (poll(&p, 1, 20'000) > 0 && recv(fd, buf, sizeof buf - 1, 0) > 0)
        printf("   client: got \"news\" after %.1f s\n",
               std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    else
        printf("   client: nothing after 20 s, the connection still looks open\n");
}
```

```bash
#!/bin/bash
# The network of office.sh. The office router forgets a NAT mapping after 10 s
# without traffic, and drops whatever the Internet sends to the router itself,
# as most home routers do. A server on the web host pushes "news" to the
# laptop after 15 s of silence, without and with TCP keepalive. Needs no root:
#   unshare --user --map-root-user --net --mount bash idle.sh
. ./office.sh
ip netns exec router sysctl -qw net.netfilter.nf_conntrack_tcp_timeout_established=10
ip netns exec router iptables -A INPUT -i eth1 -j DROP
echo "== the client does not use keepalive"
ip netns exec web ./idle server 198.51.100.10 9100 & server=$!
sleep 0.3
ip netns exec laptop ./idle client 198.51.100.10 9100
echo "   web: $(ip netns exec web ss -tniH sport = :9100 | grep -oE ' (unacked|retrans):[0-9/]+' | tr -d '\n')"
wait $server
echo "== the client sends a keepalive every 5 s"
ip netns exec web ./idle server 198.51.100.10 9101 & server=$!
sleep 0.3
ip netns exec laptop ./idle client 198.51.100.10 9101 keepalive
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra idle.cpp -o idle
unshare --user --map-root-user --net --mount bash idle.sh
# -> == the client does not use keepalive
# ->    client: nothing after 20 s, the connection still looks open
# ->    web:  unacked:1 retrans:1/5
# -> == the client sends a keepalive every 5 s
# ->    client: got "news" after 15.0 s
```

</details>

Hình dưới đặt hai lần chạy trên cùng trục thời gian:

<p align="center">
  <img src="images/tcp_keepalive.svg" alt="Hai dòng thời gian từ 0 tới 20 s. Không keepalive: mapping NAT còn tới 10 s rồi bị xóa, news ở giây 15 bị router bỏ, client vẫn chờ. Keepalive mỗi 5 s: keepalive ở giây 5 và 10 làm mới mapping, news tới laptop lúc 15.0 s">
</p>

- **Không keepalive, tin không bao giờ tới.** Ở giây thứ 15, mapping đã bị xóa từ giây thứ 10. Packet của server gửi tới `203.0.113.2` bị router bỏ, vì nó không thuộc kết nối nào mà router còn nhớ. Server vẫn gửi lại (`unacked:1`, đã gửi lại 5 lần), và chỉ bỏ cuộc sau khoảng 15 phút ([retransmission.md](../retransmission/retransmission.md) mục 6.3). Laptop không nhận lỗi gì: với nó, kết nối vẫn mở.
- **Keepalive giữ mapping sống.** Cứ 5 s im lặng, laptop gửi một segment rỗng, và server ACK lại ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L741)). Mỗi lượt như vậy làm mới dòng conntrack trên router, nên "news" tới đúng lúc 15.0 s.

Segment keepalive mang sequence lùi 1 byte so với byte kế tiếp, như RFC 1122 mô tả ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L4269)). Wireshark gọi nó là `TCP Keep-Alive`, cùng tên với segment thăm dò cửa sổ ở [flow-control.md](../flow-control/flow-control.md) mục 3, vì Linux dùng chung một hàm cho cả hai.

## 3. Cấu hình keepalive

Keepalive mặc định tắt. Sau khi bật bằng `SO_KEEPALIVE`, ba giá trị quyết định khi nào probe đi và khi nào kết nối bị hủy. Mỗi giá trị có một sysctl cho cả máy và một socket option cho từng socket ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L161-L163), [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L495-L507)):

<div align="center">

| Giá trị | Socket option | Sysctl | Mặc định | Trong lab |
|:---|:---|:---|---:|---:|
| Im lặng bao lâu thì gửi probe đầu | `TCP_KEEPIDLE` | `tcp_keepalive_time` | 7200 s | 5 s |
| Khoảng cách giữa các probe | `TCP_KEEPINTVL` | `tcp_keepalive_intvl` | 75 s | 5 s |
| Số probe không được trả lời trước khi hủy | `TCP_KEEPCNT` | `tcp_keepalive_probes` | 9 | 3 |

</div>

Với giá trị mặc định, bên kia đã mất chỉ được phát hiện sau 7200 + 9 × 75 = 7875 s, tức hơn 2 giờ 11 phút. Khi probe cuối không được trả lời, kernel gửi RST, và `recv()` hay `send()` trên socket trả lỗi `ETIMEDOUT` ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L793-L801)).

Hai giờ dài hơn hạn của nhiều NAT và firewall. NAT gateway của AWS cắt kết nối im lặng từ 350 s, rồi trả RST khi máy phía trong gửi tiếp. Tài liệu của AWS khuyên bật keepalive với thời gian dưới 350 s. Ứng dụng giữ kết nối lâu như SSH, kết nối tới database, hay WebSocket nên đặt `TCP_KEEPIDLE` cỡ một phút, hoặc tự gửi heartbeat ở tầng ứng dụng.

Keepalive có hai giới hạn cần biết:

- **Keepalive chỉ chạy khi không còn gì chờ ACK.** Còn dữ liệu chưa được ACK thì timer gửi lại lo việc đó, không phải keepalive ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L781-L783)). Server trong lần chạy đầu của lab ở mục 2 rơi vào trường hợp này, nên nó chỉ bỏ cuộc sau khoảng 15 phút. `TCP_USER_TIMEOUT` đặt giới hạn đó theo mili giây: dữ liệu chưa được ACK quá lâu thì kernel hủy kết nối với `ETIMEDOUT` ([tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)).
- **Keepalive chỉ cho biết kernel bên kia còn sống.** Ứng dụng bên kia treo thì kernel của nó vẫn ACK probe. Muốn biết ứng dụng còn trả lời, phải có heartbeat ở tầng ứng dụng, như frame PING của HTTP/2 hay frame Ping của WebSocket.

## 4. Sai lầm thường gặp

1. **Nghĩ kết nối nhàn rỗi thì không hỏng.** NAT xóa mapping, packet của server bị bỏ im lặng, và client chờ mãi (mục 2).
2. **Chỉ bật `SO_KEEPALIVE`.** Probe đầu đi sau 2 giờ, muộn hơn hạn của nhiều NAT và firewall (mục 3).
3. **Trông vào keepalive khi còn dữ liệu chưa được ACK.** Keepalive không chạy lúc đó, nên cần `TCP_USER_TIMEOUT` để kết nối không treo tới 15 phút (mục 3).
4. **Coi probe được trả lời là ứng dụng bên kia còn sống.** Kernel bên kia trả lời probe kể cả khi ứng dụng đã treo (mục 3).

## 5. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Keepalive mặc định | tắt, khi bật là 7200 s, 75 s, 9 probe |
| Bật cho một socket | `setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one)` |
| Đổi thời gian cho một socket | `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT` |
| Giới hạn thời gian dữ liệu chưa được ACK | `TCP_USER_TIMEOUT`, tính bằng ms |
| Xem timer keepalive của socket | `ss -to`, cột `timer:(keepalive,...)` |
| Hạn của conntrack Linux cho TCP đã thiết lập | 5 ngày |
| Hạn tối thiểu cho TCP theo RFC 5382 | 2 giờ 4 phút |
| Hạn của NAT gateway AWS | 350 s |

</div>

- TCP không gửi gì khi nhàn rỗi, nên thiết bị ở giữa có thể quên kết nối mà hai đầu không biết.
- Keepalive phải chạy thường hơn hạn ngắn nhất trên đường đi.
- Keepalive không thay cho heartbeat ở tầng ứng dụng.

## 6. Nguồn tham khảo

- R. Braden, RFC 1122, *Requirements for Internet Hosts - Communication Layers*, mục 4.2.3.6 (TCP Keep-Alives). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- S. Guha và cộng sự, RFC 5382, *NAT Behavioral Requirements for TCP*, mục 5 (REQ-5). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5382)
- I. Fette, A. Melnikov, RFC 6455, *The WebSocket Protocol*, mục 5.5.2 (Ping). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6455)
- M. Thomson, C. Benfield (biên tập), RFC 9113, *HTTP/2*, mục 6.7 (PING). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9113)
- Linux v6.8: [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L741) (timer keepalive), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L4252) (segment probe), [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L161), [`net/netfilter/nf_conntrack_proto_tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_tcp.c#L64).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_keepalive_*`), [Netfilter Conntrack Sysfs variables](https://docs.kernel.org/networking/nf_conntrack-sysctl.html) (`nf_conntrack_tcp_timeout_established`).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT`, `TCP_USER_TIMEOUT`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_KEEPALIVE`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
- AWS, *Troubleshoot NAT gateways*, mục "Internet connection drops after 350 seconds". [docs.aws.amazon.com](https://docs.aws.amazon.com/vpc/latest/userguide/nat-gateway-troubleshooting.html)
