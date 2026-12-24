# IP (Internet Protocol)

> Đọc sau [tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md), nhất là mục 5 về thắt lưng hẹp IP và best effort, và sau [subnet.md](../../foundation/lan/subnet/subnet.md) về địa chỉ và prefix. Note này nói về chính giao thức IP. Nó trả lời bốn câu hỏi: IP hứa gì với tầng trên, header mang gì, máy gửi làm gì trước khi giao packet xuống tầng 2, và máy nhận kiểm tra những gì. Phân mảnh và path MTU nằm ở [packet.md](../../foundation/packet/packet.md) mục 5 và 6. Việc của router nằm ở [router.md](../../foundation/router/router.md). Note chỉ nói về IPv4. IPv6 và ICMP sẽ viết ở `network/network/ipv6/` và `network/network/icmp/`.
>
> Điều đáng ngạc nhiên nhất: một trang web trên laptop chỉ nghe ở địa chỉ VPN `10.8.0.2`, vậy mà một máy lạ trong LAN văn phòng vẫn mở được nó. Máy lạ chỉ cần một route trỏ `10.8.0.2` về laptop, vì Linux nhận packet gửi tới mọi địa chỉ của nó, trên mọi interface (mục 4.5). Router và NAT cũng không xóa hết dấu vết của LAN. Option Record Route mang địa chỉ riêng `192.168.1.10` của laptop tới tận web server, dù NAT đã đổi IP nguồn (mục 6).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215, iptables 1.8.7, curl 7.81, socat 1.7.4, Python 3.10 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> IP đưa từng packet từ host nguồn tới host đích, qua nhiều mạng nối tiếp nhau. Mỗi packet tự mang địa chỉ của hai đầu, và mỗi router chỉ chọn chặng kế tiếp cho nó. IP không hứa gì: packet có thể mất, lặp hay tới sai thứ tự, còn packet có header hỏng bị bỏ mà không ai được báo.

- **Là gì**: giao thức tầng 3 của Internet, phiên bản 4 định nghĩa trong RFC 791. IP quy định địa chỉ, header của packet, và việc mỗi host và mỗi router làm với một packet.
- **Để làm gì**: để nối các mạng khác loại thành một mạng chung. Ứng dụng chỉ cần IP của đích. Ethernet, Wi-Fi hay cáp quang của từng chặng là việc của tầng dưới ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 5.1).
- **Vì sao IP không hứa gì**: hứa ít thì router chỉ cần chuyển từng packet và không phải nhớ kết nối nào, nên router đơn giản và nhanh. Tin cậy và thứ tự do TCP lo ở hai đầu. Lab ở mục 2.2 đo cái giá của cách chia việc đó.

## 2. Dịch vụ của IP

### 2.1. Đường đi qua nhiều mạng

IP giao packet cho một host, không cho một process. Header IP chỉ có địa chỉ của hai host. Port và việc chọn socket thuộc tầng transport ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 4). Mỗi chặng trên đường có header tầng 2 riêng, còn header IP đi suốt từ đầu tới cuối.

Lab dưới đây dựng mạng mà mọi lab trong note dùng lại. Mạng gồm một laptop trong LAN văn phòng, một switch, router văn phòng có NAT, router của nhà mạng và một web server. Laptop mở trang web rồi ping server một lần. Bốn điểm bắt gói nằm ở hai phía của switch, trên link WAN của router, và ở server.

Chương trình bắt gói ghi mọi frame của một interface ra file pcap để mở bằng Wireshark. Script `office.sh` dựng mạng, còn `path.sh` chạy lab.

<details>
<summary>Code</summary>

```cpp
// Capture every frame of one interface, both directions, into a pcap file
// that Wireshark opens. The interface is given as namespace:interface.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture laptop:eth0 3000 laptop.pcap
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
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string where = argv[1];
    auto colon = where.find(':');
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);                   // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex = if_nametoindex(where.substr(colon + 1).c_str());
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);

    FILE* out = fopen(argv[3], "wb");
    const uint32_t file_header[] = {0xa1b2c3d4, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(atoi(argv[2]));
    static unsigned char frame[65536];
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        ssize_t n = recv(fd, frame, sizeof frame, 0);
        if (n < 14) continue;
        timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        const uint32_t record[] = {static_cast<uint32_t>(now.tv_sec), static_cast<uint32_t>(now.tv_nsec / 1000),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}
```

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

```bash
#!/bin/bash
# The laptop opens http://198.51.100.10/ and pings the server once. Frames are
# saved on both sides of the switch (laptop.pcap, lan.pcap), on the router's
# WAN link (wan.pcap) and at the server (web.pcap). Needs no root:
#   unshare --user --map-root-user --net --mount bash path.sh
. ./office.sh
ip netns exec web python3 -m http.server 80 --bind 198.51.100.10 --directory "$(mktemp -d)" 2>/dev/null & web=$!
sleep 1
captures=""
for c in laptop:eth0:laptop router:eth0:lan router:eth1:wan web:eth0:web; do   # namespace:interface:file name
    ./capture ${c%:*} 2000 ${c##*:}.pcap & captures="$captures $!"
done
sleep 0.2
echo "== the laptop opens http://198.51.100.10/"
ip netns exec laptop curl -s -o /dev/null -w '   HTTP %{http_code}, %{size_download} bytes\n' http://198.51.100.10/
echo "== the laptop pings the web server"
ip netns exec laptop ping -c 1 198.51.100.10 | sed -n 2p | sed 's/^/   /'
wait $captures
kill $web
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash path.sh
# -> == the laptop opens http://198.51.100.10/
# ->    HTTP 200, 297 bytes
# -> == the laptop pings the web server
# ->    64 bytes from 198.51.100.10: icmp_seq=1 ttl=62 time=0.068 ms
```

</details>

Hình dưới vẽ SYN đầu tiên của kết nối đi qua từng thiết bị. Giá trị trên mỗi link đọc từ file pcap của link đó:

<p align="center">
  <img src="images/ip_path.svg" alt="Laptop 192.168.1.10 gửi SYN qua switch, router văn phòng có NAT, router nhà mạng tới web server 198.51.100.10. Trên LAN, trước và sau switch, frame giống hệt nhau: MAC đích của router, IP nguồn 192.168.1.10, TTL 64. Trên link WAN: MAC mới, IP nguồn đổi thành 203.0.113.2, TTL 63. Trên link tới server: MAC mới, TTL 62. IP đích 198.51.100.10 không đổi suốt đường đi">
</p>

Bốn điều rút ra:

- **IP đích không đổi.** Cả bốn capture đều mang `198.51.100.10`. Mỗi thiết bị chọn đường theo địa chỉ này, nhưng chỉ chọn chặng kế tiếp ([router.md](../../foundation/router/router.md) mục 2).
- **Header Ethernet đổi ở mỗi router.** MAC chỉ có nghĩa trong một link, nên router dựng frame mới cho chặng sau. Laptop chỉ cần MAC của router, không cần MAC của server ([arp.md](../../foundation/lan/arp/arp.md) mục 2).
- **TTL giảm 1 qua mỗi router.** Laptop gửi 64, server nhận 62. Chiều về cũng vậy, nên ping in `ttl=62`.
- **NAT đổi IP nguồn.** Server thấy `203.0.113.2`, không thấy `192.168.1.10`. NAT không thuộc giao thức IP. Nó là một thiết bị ở giữa, sửa header của packet đi qua nó ([nat.md](../../foundation/nat/nat.md)).

Switch không để lại dấu vết nào trong header: `lan.pcap`, bắt sau switch, giống hệt `laptop.pcap`.

IP không mở kết nối trước khi gửi. Không router nào biết có một kết nối TCP đi qua nó, và mỗi packet được chọn đường riêng. Khi route đổi giữa chừng, hay khi router chia tải qua nhiều link, hai packet của cùng một kết nối có thể đi hai đường khác nhau và tới sai thứ tự.

### 2.2. Best effort

IP chỉ cố gắng giao packet (best effort), và không bảo đảm gì ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 5.3). Lab dưới đây đo điều đó trên mạng của mục 2.1. Link từ router nhà mạng về văn phòng mất 10% packet, lặp 5%, và trễ ngẫu nhiên từ 5 tới 35 ms. Trễ ngẫu nhiên làm hai packet gửi cách nhau 10 ms có thể tới ngược thứ tự. Các lỗi này do `netem` giả lập, vì cặp veth không bao giờ mất packet.

Laptop ping server 100 lần, rồi tải một file 4 MiB qua HTTP trên cùng link. Script in số thứ tự của từng reply theo thứ tự nó tới laptop.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh, but the ISP's link toward the office loses 10% of
# the packets, duplicates 5% and delays each one by 5 to 35 ms, which
# reorders packets sent less than 30 ms apart. The laptop pings the web
# server, then downloads a 4 MiB file over HTTP. Needs no root:
#   unshare --user --map-root-user --net --mount bash flaky.sh
. ./office.sh
ip -n web link set eth0 gso_max_segs 1        # one TCP segment per packet, as on a real link
ip netns exec isp tc qdisc add dev eth0 root netem delay 20ms 15ms loss 10% duplicate 5%
site=$(mktemp -d)
head -c 4M /dev/urandom > $site/update.bin
ip netns exec web python3 -m http.server 80 --bind 198.51.100.10 --directory $site 2>/dev/null & web=$!
sleep 1

echo "== ping, 100 echo requests 10 ms apart: replies in the order they came, * = duplicate"
ip netns exec laptop ping -c 100 -i 0.01 198.51.100.10 | awk '
    /icmp_seq=/   { split($5, s, "="); n++
                    printf "%s %s%s", (n == 1 ? "  " : n % 20 == 1 ? "\n  " : ""), s[2], (/DUP/ ? "*" : "") }
    /transmitted/ { print "\n   " $0 }'
echo "== HTTP download of update.bin, 4 MiB"
ip netns exec laptop curl -s -o $site/got.bin -w '   %{size_download} bytes in %{time_total} s\n' http://198.51.100.10/update.bin
echo "   sha256 sent: $(sha256sum < $site/update.bin | cut -c1-16)"
echo "   sha256 got:  $(sha256sum < $site/got.bin | cut -c1-16)"
counters() { ip netns exec $1 nstat -saz "${@:2}" | awk 'NR>1 {printf "  %s %s", $1, $2}'; }
echo "   web:   $(counters web TcpOutSegs TcpRetransSegs)"
echo "   laptop:$(counters laptop TcpExtTCPOFOQueue TcpExtTCPDSACKOldSent)"
kill $web
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash flaky.sh
# -> == ping, 100 echo requests 10 ms apart: replies in the order they came, * = duplicate
# ->    1 3 2 4 5 6 7 9 10 8 12 13 14 13* 15 16 19 20 18 21
# ->    22 23 24 25 26 28 27 29 29* 32 31 34 33 34* 35 36 38 39 37 41
# ->    40 42 44 43 45 46 47 49 49* 48 50 51 51* 52 53 54 57 56 59 58
# ->    60 61 62 64 63 65 66 67 68 69 70 71 72 73 74 75 78 79 80 81
# ->    82 83 85 86 89 88 87 90 91 92 93 94 95 96 97 98 99 100
# ->    100 packets transmitted, 93 received, +5 duplicates, 7% packet loss, time 1192ms
# -> == HTTP download of update.bin, 4 MiB
# ->    4194304 bytes in 25.797366 s
# ->    sha256 sent: aec5265eb58207d3
# ->    sha256 got:  aec5265eb58207d3
# ->    web:     TcpOutSegs 2901  TcpRetransSegs 476
# ->    laptop:  TcpExtTCPDSACKOldSent 173  TcpExtTCPOFOQueue 1610
```

</details>

Ngay dòng đầu của output đã có đủ ba chuyện:

- **Sai thứ tự.** Reply 3 tới trước reply 2, còn reply 9 và 10 tới trước reply 8. IP giao packet theo thứ tự tới, không theo thứ tự gửi.
- **Lặp.** Reply 13 tới hai lần, và cả 100 lần ping có 5 bản lặp. IP không nhận ra hai packet giống nhau.
- **Mất.** 7 reply không bao giờ tới, như reply 11 và 17. Không ai báo cho laptop, vì mất packet không sinh ra ICMP nào. Ping biết là nhờ nó tự đánh số từng echo request.

Ứng dụng dùng UDP thấy đúng những gì ping thấy. DNS vì vậy tự hỏi lại khi hết giờ, còn giao thức thoại tự đánh số từng gói. TCP trên cùng link giao đủ 4 194 304 byte, và sha256 ở hai đầu khớp nhau. Cái giá nằm ở bộ đếm của TCP:

<div align="center">

| Chuyện xảy ra | IP làm gì | TCP làm gì | Bộ đếm trong lab |
|:---|:---|:---|:---|
| Mất packet | Không báo ai | Gửi lại | `TcpRetransSegs` 476, so với 2901 segment mới |
| Lặp packet | Giao cả hai bản | Bỏ bản thừa, báo bên gửi bằng D-SACK | `TcpExtTCPDSACKOldSent` 173 |
| Sai thứ tự | Giao theo thứ tự tới | Xếp lại rồi mới giao cho ứng dụng | `TcpExtTCPOFOQueue` 1610 |

</div>

File 4 MiB mất 25.8 s để tải. TCP hiểu mất packet là mạng nghẽn nên giảm tốc độ gửi, dù ở đây packet mất vì link xấu. Cách TCP phát hiện mất và gửi lại nằm ở [retransmission.md](../../transport/tcp/retransmission/retransmission.md), cách nó giảm tốc độ nằm ở [congestion.md](../../transport/tcp/congestion/congestion.md).

> IP chỉ báo lỗi khi một thiết bị biết rõ vì sao nó bỏ packet, như hết TTL hay không có route. Thông báo đó là ICMP, giao thức mà RFC 1122 mục 3.2.2 coi là phần bắt buộc của IP. Packet mất trên dây, hay bị bỏ vì header hỏng, thì không có thông báo nào (mục 4.3).

## 3. Header IPv4

[packet.md](../../foundation/packet/packet.md) mục 3.1 đã vẽ vị trí từng bit trong header, và việc router làm với từng field. Mục này đọc byte thật của một packet, rồi xem Linux lấy giá trị cho từng field ở đâu.

### 3.1. Từng byte qua ba link

Hình dưới đặt frame chở SYN ở mục 2.1 trên ba link cạnh nhau, đủ 14 byte header Ethernet và 20 byte header IPv4:

<p align="center">
  <img src="images/ip_header.svg" alt="Bảng từng trường của frame chở SYN trên ba link. Header Ethernet đổi ở mỗi router: MAC đích là router, rồi router nhà mạng, rồi web server. Trong header IPv4, các byte 45, 00, 00 3c, 2a 3d, 40 00, 06 và IP đích c6 33 64 0a giữ nguyên. TTL 40, 3f, 3e tức 64, 63, 62. Checksum 24 8f, ab 3e, ac 3e. IP nguồn c0 a8 01 0a đổi thành cb 00 71 02 ở NAT">
</p>

Đọc hình theo từng nhóm hàng:

- **Header Ethernet thay hẳn ở mỗi router.** Chỉ Type `08 00` giữ nguyên, vì tầng trên vẫn là IPv4.
- **Byte `45`** gồm version 4 và độ dài header 5 từ 32 bit, tức 20 byte. Header có option thì nửa sau lớn hơn 5, như `4f` ở mục 6.
- **Total Length `00 3c`** là 60 byte, gồm 20 byte header IP và 40 byte header TCP của SYN. Frame Ethernet ngắn nhất dài 60 byte chưa kể FCS, nên packet nhỏ được đệm thêm byte 0. Máy nhận dựa vào Total Length để cắt phần đệm ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L522-L529)).
- **Identification `2a 3d` và cờ DF giống nhau trên cả ba link.** Router không đụng tới chúng khi không phải cắt packet.
- **TTL và Header Checksum đổi ở mỗi router.** Mục 3.3 tính checksum từ chính các byte này.
- **IP nguồn đổi ở NAT, IP đích giữ nguyên.**

### 3.2. Giá trị Linux đặt vào header

Mở `laptop.pcap` trong Wireshark, rồi biến ba field của header IP thành cột bằng Apply as Column: Identification, Time to Live và Don't fragment. Hình dưới là cửa sổ đó với filter `ip`:

<p align="center">
  <img src="images/ip_id_wireshark.svg" alt="Cửa sổ Wireshark mở laptop.pcap với filter ip và ba cột IP ID, TTL, DF. Segment TCP của laptop có ID 0x2a3d, 0x2a3e, 0x2a3f tăng dần, TTL 64, DF bật. SYN-ACK của server có ID 0x0000. Segment của server có ID 0xf165 trở đi, TTL 62. Echo request có ID 0x99d2 và DF bật, echo reply có ID 0x9298 và DF tắt">
</p>

Ba cột này cho thấy Linux điền header theo từng loại socket, không theo một quy tắc chung cho cả máy. Bảng dưới ghi nguồn gốc của từng giá trị:

<div align="center">

| Field | Trong lab | Linux lấy từ đâu | Đổi bằng |
|:---|:---|:---|:---|
| Time to Live | 64 ở mọi packet laptop gửi | `IP_TTL` của socket, rồi `hoplimit` của route, rồi sysctl `ip_default_ttl` ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L135-L143), [route.h](https://github.com/torvalds/linux/blob/v6.8/include/net/route.h#L351-L358)) | `setsockopt(IP_TTL)`, `ping -t` |
| Don't fragment | Bật cho TCP và echo request, tắt ở echo reply | Socket mặc định dò path MTU khi `ip_no_pmtu_disc` bằng 0 ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L347-L350), [ip.h](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L432-L439)) | `setsockopt(IP_MTU_DISCOVER)`, `ping -M` |
| Identification | Ba kiểu, xem dưới bảng | Bộ đếm của socket, số 0, hoặc bộ đếm chọn theo hash ([ip.h](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L542-L572)) | Socket thường không đặt được |
| DSCP, ECN | `00` | `IP_TOS` của socket, mặc định 0 | `setsockopt(IP_TOS)`, `ping -Q` |
| Total Length, Header Checksum | 60, `24 8f` | Điền ngay trước khi packet rời tầng IP ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L100-L107)) | Kernel luôn tự điền |

</div>

Identification có ba kiểu trong cùng một capture:

- **Segment TCP dùng bộ đếm riêng của socket.** Laptop bắt đầu ở `0x2a3d` rồi tăng 1 mỗi segment. Số đầu được chọn ngẫu nhiên lúc `connect()` ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L317)). Server cũng vậy, bắt đầu từ `0xf165` lúc nhận kết nối ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L1773)).
- **SYN-ACK mang số 0.** Linux gửi SYN-ACK với cờ DF. Packet có DF không bao giờ bị cắt, nên ID của nó để bằng 0 ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L169-L172)).
- **Echo request và echo reply dùng bộ đếm chọn theo hash.** Socket không gắn với một đích cố định lấy ID từ một trong nhiều bộ đếm. Bộ đếm được chọn theo hash của IP nguồn, IP đích và protocol ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L483-L498)).

RFC 6864 mục 4.1 giới hạn ID vào đúng một việc: ghép fragment. Packet có DF và chưa bị cắt gọi là atomic datagram, và ID của nó mang giá trị gì cũng được. Linux tránh dùng một bộ đếm chung cho cả máy, vì bộ đếm chung cho người ngoài biết máy gửi bao nhiêu packet. Comment trong code ghi rõ lý do: "We had many attacks based on IPID" ([ip.h](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L547-L549)).

TTL của packet tới cho biết nó đã qua bao nhiêu router, khi biết máy gửi bắt đầu từ bao nhiêu. Linux bắt đầu từ 64 ([ip.h](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/ip.h#L70)). Reply tới laptop với TTL 62, tức đã qua hai router.

Byte Differentiated Services gồm 6 bit DSCP chọn lớp dịch vụ cho QoS (RFC 2474) và 2 bit ECN báo nghẽn (RFC 3168). Mọi packet trong lab có byte này bằng 0. ICMP error do Linux gửi thì mang DSCP CS6, tức `0xc0`, như frame 5 của capture ở mục 5.2 ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L711-L713)). ECN chỉ bật khi TCP ở hai đầu cùng đồng ý, và Linux mặc định không đề nghị trước (`tcp_ecn` bằng 2, [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L409-L426)).

### 3.3. Checksum của header

Header Checksum là phần bù một (one's complement) của tổng các từ 16 bit trong header. Phép cộng cũng theo kiểu phần bù một: số nhớ tràn khỏi 16 bit được cộng vòng lại vào bit thấp (RFC 1071). Lúc tính, field checksum được coi là 0. Với SYN của laptop ở mục 3.1:

$$
\begin{aligned}
S &= \texttt{4500} + \texttt{003c} + \texttt{2a3d} + \texttt{4000} + \texttt{4006} + \texttt{c0a8} + \texttt{010a} + \texttt{c633} + \texttt{640a} = \texttt{2db6e} \\
S' &= \texttt{2} + \texttt{db6e} = \texttt{db70} \\
\text{checksum} &= \texttt{ffff} - S' = \texttt{248f}
\end{aligned}
$$

Máy nhận cộng cả mười từ, kể cả checksum. Header đúng thì tổng sau khi cộng vòng bằng `ffff`:

$$
\texttt{2db6e} + \texttt{248f} = \texttt{2fffd}, \qquad \texttt{2} + \texttt{fffd} = \texttt{ffff}
$$

Router không tính lại từ đầu. TTL nằm chung một từ 16 bit với Protocol, ở đây là `40 06`. Trừ TTL đi 1 làm từ đó giảm `0x0100`, nên checksum chỉ cần tăng `0x0100` (RFC 1624). Router nhà mạng đổi `ab 3e` thành `ac 3e` đúng như vậy, bằng hàm [`ip_decrease_ttl`](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L416-L422). Router văn phòng đổi thêm IP nguồn khi NAT, và sửa checksum theo cùng cách cho hai từ của địa chỉ: `24 8f` thành `ab 3e`.

> Checksum IP chỉ phủ 20 byte header, không phủ dữ liệu. Dữ liệu hỏng do checksum của TCP hay UDP bắt ở máy đích ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 5.2). IPv6 bỏ hẳn checksum của header vì lý do đó ([packet.md](../../foundation/packet/packet.md) mục 3.2).

## 4. Xử lý packet trong Linux

### 4.1. Ba đường đi trong kernel

Mọi packet IPv4 trong Linux đi theo một trong ba đường: nhận cho chính máy, chuyển tiếp sang máy khác, hoặc gửi đi từ một socket. Hình dưới vẽ các hàm chính trên ba đường đó. Năm ô vàng là hook của netfilter, chỗ iptables và nftables chạy rule:

<p align="center">
  <img src="images/ip_stack.svg" alt="Ba đường đi của packet IPv4 trong Linux v6.8. Nhận: ip_rcv kiểm header, hook PREROUTING, ip_route_input_noref tra route, ip_local_deliver ghép fragment, hook INPUT, tcp_v4_rcv và udp_rcv, rồi tới socket. Chuyển tiếp: từ ip_route_input_noref sang ip_forward trừ TTL, hook FORWARD, rồi ip_output. Gửi: ip_queue_xmit hay ip_make_skb dựng header, ip_local_out điền checksum, hook OUTPUT, rồi ip_output. Sau ip_output là hook POSTROUTING, ip_finish_output cắt fragment, ip_finish_output2 tìm MAC chặng kế, rồi ra card mạng">
</p>

Vị trí của các hook giải thích vài hành vi hay gặp:

- **DNAT nằm ở PREROUTING, trước khi tra route.** Route được tra theo địa chỉ đích đã đổi, nên port forwarding chuyển được packet sang máy khác ([nat.md](../../foundation/nat/nat.md) mục 5).
- **SNAT và MASQUERADE nằm ở POSTROUTING**, sau khi đã chọn interface ra. Rule vì vậy biết packet rời máy qua interface nào.
- **Packet chuyển tiếp không đi qua INPUT hay OUTPUT.** Rule ở INPUT không bảo vệ được máy phía sau router. Muốn lọc traffic đi qua thì đặt rule ở FORWARD.

Mục 4.2 đi lần lượt từng bước của đường gửi. Mục 4.3 tới 4.5 đi theo đường nhận.

Mỗi chỗ bỏ packet đều tăng một bộ đếm, xem bằng `nstat -az 'Ip*'`. Khi packet biến mất mà capture không giải thích được, các bộ đếm dưới đây cho biết nó chết ở bước nào:

<div align="center">

| Bộ đếm | Tăng khi | Chỗ tăng trong Linux v6.8 |
|:---|:---|:---|
| `IpInReceives` | Có packet IPv4 tới, kể cả packet hỏng | [`ip_rcv_core`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L471) |
| `IpInHdrErrors` | Header sai, hay TTL hết khi chuyển tiếp | [`ip_rcv_core`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L550), [`ip_forward`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L175) |
| `IpExtInCsumErrors` | Sai checksum | [`ip_rcv_core`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L544-L546) |
| `IpExtInTruncatedPkts` | Total Length dài hơn frame | [`ip_rcv_core`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L514-L518) |
| `IpInAddrErrors` | Đích không phải của máy, và máy không chuyển tiếp | [`ip_error`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L966-L971) |
| `IpInUnknownProtos` | Không ai nhận protocol đó | [`ip_protocol_deliver_rcu`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L212-L219) |
| `IpInDelivers` | Giao lên tầng trên | [`ip_protocol_deliver_rcu`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L211) |
| `IpForwDatagrams` | Chuyển tiếp | [`ip_forward`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L131) |
| `IpOutRequests` | Packet do chính máy tạo ra | [`__ip_local_out`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L104) |
| `IpOutNoRoutes` | Gửi mà không có route | [`__ip_queue_xmit`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L539-L543) |

</div>

### 4.2. Đường gửi xuống tầng 2

Tầng trên chỉ đưa cho IP một segment và một địa chỉ đích. Trước khi tầng 2 nhận được gì, IP phải chọn interface ra, chọn chặng kế tiếp, dựng header, và tìm MAC của chặng kế tiếp. Hình dưới đi theo SYN của laptop ở mục 2.1 qua từng bước của Linux, với giá trị thật của lab:

<p align="center">
  <img src="images/ip_send.svg" alt="Bảy bước của tầng 3 khi laptop gửi SYN. TCP giao segment 40 byte. Bước 1 tra route được via 192.168.1.1 dev eth0 src 192.168.1.10, kết quả này không nằm trong packet. Bước 2 đặt header IP 20 byte trước segment: TTL 64, DF, ID 2a3d, 192.168.1.10 tới 198.51.100.10. Bước 3 điền Total Length 60 và checksum 248f. Bước 4 chạy hook OUTPUT và POSTROUTING. Bước 5 so 60 byte với MTU 1500. Bước 6 tra bảng ARP cho chặng kế 192.168.1.1, được 02:00:00:00:00:01; địa chỉ 192.168.1.1 chỉ dùng để tìm MAC. Bước 7 đặt header Ethernet 14 byte, frame 74 byte vào hàng đợi của eth0">
</p>

Từng bước làm việc sau:

1. **Tra route.** Kernel tìm route có prefix dài nhất chứa IP đích ([subnet.md](../../foundation/lan/subnet/subnet.md) mục 4). Kết quả gồm interface ra, chặng kế tiếp và IP nguồn (mục 5.1). TCP tra một lần lúc `connect()` rồi giữ kết quả trong socket ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L233-L242), [L302](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L302)). Socket UDP chưa `connect()` thì tra lại ở mỗi lần gửi ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1216)).
2. **Dựng header.** IP đặt 20 byte header trước segment: version, TTL, DF, ID, protocol và hai địa chỉ, theo các luật ở mục 3.2 ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L512-L528)).
3. **Điền độ dài và checksum.** Total Length và Header Checksum được tính khi header đã đủ ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L104-L107)).
4. **Chạy hook OUTPUT và POSTROUTING.** Rule firewall và NAT của chính máy gửi chạy ở đây ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L118), [L433](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L433)).
5. **So với MTU.** Packet lớn hơn MTU của interface ra thì bị cắt, hoặc bị từ chối nếu có DF ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L310-L311), [packet.md](../../foundation/packet/packet.md) mục 5 và 6).
6. **Tìm MAC của chặng kế tiếp.** Kernel tra bảng ARP. Chưa có thì nó giữ packet lại và gửi ARP request ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L229-L235), [arp.md](../../foundation/lan/arp/arp.md) mục 2).
7. **Giao cho tầng 2.** Header Ethernet được chép lên đầu packet, rồi frame vào hàng đợi của card mạng ([neighbour.h](https://github.com/torvalds/linux/blob/v6.8/include/net/neighbour.h#L529-L543)).

Tầng 2 nhận ba thứ: packet đã đủ header IP, interface ra, và MAC của chặng kế tiếp. Router chuyển tiếp packet cũng đi qua bước 4 tới bước 7, với hook FORWARD thay cho OUTPUT ([router.md](../../foundation/router/router.md) mục 2.1).

> Địa chỉ của chặng kế tiếp không được ghi vào packet. IP đích trong header luôn là máy đích cuối cùng, `198.51.100.10`. Địa chỉ `192.168.1.1` của gateway chỉ là tham số mà IP đưa xuống để tìm MAC. Vì vậy capture của laptop có MAC của router trong SYN, nhưng không có IP của router.

Lab dưới đây in quyết định của bước 1, 5 và 6 trên laptop, mở trang web, rồi lần lượt làm hỏng từng bước để xem ứng dụng nhận được gì:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh. The laptop prints what the IP send path decides
# for http://198.51.100.10/, then breaks one step at a time and prints what
# the application sees. Needs no root:
#   unshare --user --map-root-user --net --mount bash send.sh
. ./office.sh
export LC_ALL=C                               # times are printed with a decimal point
ip netns exec web python3 -m http.server 80 --bind 198.51.100.10 --directory "$(mktemp -d)" 2>/dev/null & web=$!
sleep 1
open_page() {                                 # the laptop opens URL $1 with curl
    ip netns exec laptop curl -sS -m 5 -o /dev/null -w '%{http_code} %{time_total}' "$1" 2>&1 |
        awk '/^curl:/ { sub(/^curl: \([0-9]+\) /, ""); sub(/ after [0-9]+ m[a-z]*/, ""); err = $0; next }
             { printf "%s, %.3f s", err ? err : "HTTP " $1, $2 }'
}
echo "== step 1, route:    $(ip -n laptop route get 198.51.100.10 | head -1 | sed 's/ *uid 0.*//')"
echo "== step 5, MTU:      eth0 $(ip -n laptop link show eth0 | grep -o 'mtu [0-9]*')"
echo "== step 6, ARP:      $(ip -n laptop neigh show dev eth0 | wc -l) entries"
echo "== the laptop opens the page: $(open_page http://198.51.100.10/)"
echo "   ARP table now:    $(ip -n laptop neigh show dev eth0)"
echo "== one step fails at a time"
ip -n laptop route del default
echo "   1, no route:            $(open_page http://198.51.100.10/)"
ip -n laptop route add default via 192.168.1.1
ip netns exec laptop iptables -A OUTPUT -d 198.51.100.10 -j DROP
echo "   4, OUTPUT drops it:     $(open_page http://198.51.100.10/)"
ip netns exec laptop iptables -F OUTPUT
echo "   5, DF, 1628 B > MTU:    $(ip netns exec laptop ping -c 1 -M do -s 1600 198.51.100.10 2>&1 | grep -o 'local error.*')"
echo "   6, no ARP answer:       $(open_page http://192.168.1.99/)"
kill $web
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash send.sh
# -> == step 1, route:    198.51.100.10 via 192.168.1.1 dev eth0 src 192.168.1.10
# -> == step 5, MTU:      eth0 mtu 1500
# -> == step 6, ARP:      0 entries
# -> == the laptop opens the page: HTTP 200, 0.002 s
# ->    ARP table now:    192.168.1.1 lladdr 02:00:00:00:00:01 REACHABLE
# -> == one step fails at a time
# ->    1, no route:            Couldn't connect to server, 0.000 s
# ->    4, OUTPUT drops it:     Connection timed out, 5.002 s
# ->    5, DF, 1628 B > MTU:    local error: message too long, mtu=1500
# ->    6, no ARP answer:       Failed to connect to 192.168.1.99 port 80: No route to host, 3.061 s
```

</details>

Bảng ARP trống trước khi mở trang, và có đúng một dòng cho `192.168.1.1` sau đó. Bước 6 hỏi MAC của gateway, không hỏi MAC của web server. Mỗi bước hỏng một kiểu, và ứng dụng nhận lỗi khác nhau:

<div align="center">

| Bước hỏng | Cách làm hỏng trong lab | Ứng dụng thấy | Sau bao lâu |
|:---|:---|:---|---:|
| 1. Tra route | Xóa default route của laptop | Lỗi ngay, kernel trả `ENETUNREACH` | 0.000 s |
| 4. Hook OUTPUT | Rule DROP cho `198.51.100.10` | Không lỗi gì, curl chờ tới giới hạn của nó | 5.002 s |
| 5. So với MTU | Ping 1628 byte có cờ DF | `message too long, mtu=1500` | ngay |
| 6. Tìm MAC | Gửi tới `192.168.1.99`, không có máy này | `No route to host` | 3.061 s |

</div>

Bước 1 và 5 hỏng ngay trên máy gửi, nên lỗi tới ngay. Với bước 1, `connect()` trả lỗi ngay khi tra route thất bại ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L236-L240)). Bước 6 phải chờ ARP hỏi hết lượt, khoảng 3 s ([arp.md](../../foundation/lan/arp/arp.md) mục 2). Bước 4 khó nhận ra nhất. Packet bị bỏ ngay trên laptop, nhưng ứng dụng không nhận lỗi nào: TCP gửi lại SYN như khi packet mất trên đường, tới khi bỏ cuộc. Khi một kết nối treo mà mạng vẫn thông, hãy xem bộ đếm của từng rule bằng `iptables -L OUTPUT -v` trên chính máy gửi.

### 4.3. Kiểm tra header

Trước mọi việc khác, `ip_rcv_core` kiểm bốn điều ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L496-L521)):

1. Version bằng 4 và IHL ít nhất là 5.
2. Checksum đúng.
3. Total Length không dài hơn frame.
4. Total Length không ngắn hơn header.

Packet sai bị bỏ im lặng. Với checksum, RFC 1122 mục 3.2.1.2 bắt buộc làm vậy, và "silently discard" ở đó nghĩa là không gửi cả ICMP.

Lab dưới đây cho laptop gửi năm echo request tới web server qua router: một packet hợp lệ và bốn packet có header hỏng. Chương trình tự dựng cả frame và gửi qua socket `AF_PACKET`, nên stack của laptop không sửa lại header. Sau mỗi packet, script in các bộ đếm đã tăng trên router, và cho biết web server có nhận được không.

<details>
<summary>Code</summary>

```cpp
// Send one hand-made IPv4 packet, an ICMP echo request, from an interface to
// a MAC address. Its header is valid, or broken in one of four ways.
//   g++ -std=c++17 -O2 -Wall -Wextra craft.cpp -o craft
//   ./craft laptop:eth0 02:00:00:00:00:01 192.168.1.10 198.51.100.10 checksum
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

static uint16_t checksum(const uint8_t* p, int len) {   // RFC 1071
    uint32_t sum = 0;
    for (int i = 0; i < len; i += 2) sum += p[i] << 8 | p[i + 1];
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

static void put16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xff; }

int main(int argc, char** argv) {
    if (argc != 6) return 1;
    std::string where = argv[1], kind = argv[5];
    const char* kinds[] = {"ok", "checksum", "version", "ihl", "length"};
    int seq = 0;
    while (seq < 5 && kind != kinds[seq]) seq++;
    if (seq == 5) return 1;

    auto colon = where.find(':');
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    ifreq ifr{};
    strncpy(ifr.ifr_name, where.substr(colon + 1).c_str(), IFNAMSIZ - 1);
    ioctl(fd, SIOCGIFHWADDR, &ifr);

    uint8_t f[14 + 20 + 8 + 56] = {};
    sscanf(argv[2], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &f[0], &f[1], &f[2], &f[3], &f[4], &f[5]);
    memcpy(f + 6, ifr.ifr_hwaddr.sa_data, 6);
    put16(f + 12, ETH_P_IP);
    uint8_t* ip = f + 14;
    uint8_t* icmp = ip + 20;
    ip[0] = 0x45;                                 // version 4, header 5 x 4 bytes
    put16(ip + 2, 84);                            // total length
    put16(ip + 4, 0x1000 + seq);                  // identification
    ip[8] = 64;                                   // TTL
    ip[9] = 1;                                    // ICMP
    inet_pton(AF_INET, argv[3], ip + 12);
    inet_pton(AF_INET, argv[4], ip + 16);
    icmp[0] = 8;                                  // echo request
    put16(icmp + 4, 0x1234);
    put16(icmp + 6, seq + 1);
    put16(icmp + 2, checksum(icmp, 64));

    if (kind == "version") ip[0] = 0x55;          // version 5
    if (kind == "ihl") ip[0] = 0x44;              // header of 16 bytes, less than the minimum 20
    if (kind == "length") put16(ip + 2, 1500);    // claims 1500 bytes, the frame holds 84
    put16(ip + 10, checksum(ip, 20));
    if (kind == "checksum") ip[8] ^= 0x01;        // one bit of the TTL flips on the way, the checksum stays

    sockaddr_ll to{};
    to.sll_family = AF_PACKET;
    to.sll_ifindex = if_nametoindex(ifr.ifr_name);
    to.sll_halen = 6;
    memcpy(to.sll_addr, f, 6);
    sendto(fd, f, sizeof f, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
}
```

```bash
#!/bin/bash
# The network of office.sh. The laptop sends five hand-made echo requests to the
# web server through the router: one valid, four with a broken header. After
# each one the script prints the IP counters that moved on the router, and
# whether the web server got the packet. Frames are saved to router.pcap.
#   unshare --user --map-root-user --net --mount bash checks.sh
. ./office.sh
moved() {                                     # counters of namespace $1 that changed since the last call
    ip netns exec $1 env NSTAT_HISTORY=/run/$1.nstat nstat "${@:2}" |
        awk 'NR > 1 {printf "%s%s +%s", (NR > 2 ? "  " : ""), $1, $2}'
}
moved router -n; moved web -n
./capture router:eth0 2500 router.pcap & capture=$!
sleep 0.2
for kind in ok checksum version ihl length; do
    ./craft laptop:eth0 02:00:00:00:00:01 192.168.1.10 198.51.100.10 $kind
    sleep 0.3
    router=$(moved router IpInReceives IpForwDatagrams IpInHdrErrors IpExtInCsumErrors IpExtInTruncatedPkts)
    web=$(moved web IcmpInEchos)
    printf "== %-9s router: %-58s web: %s\n" $kind "$router" "${web:--}"
done
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra craft.cpp -o craft
unshare --user --map-root-user --net --mount bash checks.sh
# -> == ok        router: IpInReceives +2  IpForwDatagrams +2                        web: IcmpInEchos +1
# -> == checksum  router: IpInReceives +1  IpInHdrErrors +1  IpExtInCsumErrors +1    web: -
# -> == version   router: IpInReceives +1  IpInHdrErrors +1                          web: -
# -> == ihl       router: IpInReceives +1  IpInHdrErrors +1                          web: -
# -> == length    router: IpInReceives +1  IpExtInTruncatedPkts +1                   web: -
```

</details>

Kết quả theo từng packet:

<div align="center">

| Packet | Router làm gì | Bộ đếm tăng trên router | Web server |
|:---|:---|:---|:---|
| Hợp lệ | Chuyển request đi, rồi chuyển reply về | `IpForwDatagrams` +2 | Nhận và trả lời |
| Một bit của TTL bị lật, checksum giữ nguyên | Bỏ | `IpInHdrErrors`, `IpExtInCsumErrors` | Không thấy gì |
| Version 5 | Bỏ | `IpInHdrErrors` | Không thấy gì |
| IHL 4, tức header 16 byte | Bỏ | `IpInHdrErrors` | Không thấy gì |
| Total Length 1500, frame chỉ chở 84 byte | Bỏ | `IpExtInTruncatedPkts` | Không thấy gì |

</div>

Wireshark mặc định không kiểm checksum IPv4, vì trên máy gửi checksum có thể do card mạng tính sau khi capture (checksum offload). Bật lại trong Edit, Preferences, Protocols, IPv4, ô "Validate the IPv4 checksum if possible". Hình dưới là `router.pcap` sau khi bật, chọn packet bị lật bit:

<p align="center">
  <img src="images/checks_wireshark.svg" alt="Cửa sổ Wireshark mở router.pcap với filter not arp: echo request và reply hợp lệ, echo request có ttl=65, frame Bogus IPv4 version 5, frame Bogus IP header length 16, echo request có total length 1500. Khung chi tiết của frame 5 tô đỏ dòng Header Checksum: 0x7eb8 incorrect, should be 0x7db8, Time to Live 65 trong khi gửi đi là 64">
</p>

Packet hỏng chết ngay ở router đầu tiên, và không ai báo cho máy gửi. Từ phía laptop, nó giống hệt một packet bị mất. Khi card mạng, driver hay một thiết bị ở giữa làm hỏng header, dấu vết duy nhất là các bộ đếm này trên máy nhận.

### 4.4. Phân loại theo IP đích

Packet qua được bước kiểm tra thì được tra route theo IP đích ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L365-L366)). Bảng `local` được tra trước tiên, nên câu hỏi đầu tiên là địa chỉ đó có phải của máy không ([subnet.md](../../foundation/lan/subnet/subnet.md) mục 3.1):

<div align="center">

| IP đích | Linux làm gì | Code |
|:---|:---|:---|
| Một địa chỉ của máy, trên bất kỳ interface nào | Nhận, giao lên tầng trên | [route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2321-L2327) |
| Broadcast của subnet, hay `255.255.255.255` | Nhận | [route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2312-L2319) |
| Địa chỉ khác, `ip_forward` bằng 1 | Chuyển tiếp ([router.md](../../foundation/router/router.md) mục 2) | [route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2329-L2337) |
| Địa chỉ khác, `ip_forward` bằng 0 | Bỏ im lặng, tăng `IpInAddrErrors` ([router.md](../../foundation/router/router.md) mục 4.1) | [route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2329-L2332) |
| Loopback tới từ card mạng, hay IP nguồn là loopback, `0.0.0.0/8` hoặc multicast | Bỏ như địa chỉ martian | [route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2254-L2280) |

</div>

Martian là packet mang địa chỉ không thể xuất hiện trên dây (RFC 1812 mục 5.3.7), như IP nguồn `127.0.0.1` đi vào từ card mạng. Linux bỏ chúng mà không tăng bộ đếm nào của `nstat`. Bật sysctl `log_martians` thì kernel ghi log cho từng packet như vậy.

> Sysctl `route_localnet` tắt luật về loopback. kube-proxy của Kubernetes từng đặt `net.ipv4.conf.all.route_localnet=1`, nên kernel không còn bỏ packet tới `127.0.0.1` đến từ máy khác. Máy cùng LAN vì vậy gửi được tới các service chỉ nghe ở `127.0.0.1` trên node (CVE-2020-8558, sửa trong kubelet 1.16.11, 1.17.7 và 1.18.4).

### 4.5. Mô hình host yếu (weak host)

RFC 1122 mục 3.3.4.2 mô tả hai cách một máy nhiều interface nhận packet:

- **Mô hình host mạnh (strong host)**: máy chỉ nhận packet đi vào qua đúng interface mang địa chỉ đích.
- **Mô hình host yếu (weak host)**: địa chỉ nào của máy cũng nhận được trên mọi interface.

RFC không chọn bên nào. Linux theo mô hình host yếu, như dòng đầu của bảng ở mục 4.4: tra bảng `local` không xét packet vào qua interface nào. Windows từ Vista và Server 2008 thì mặc định theo mô hình host mạnh, cho cả IPv4 lẫn IPv6.

Lab dưới đây cho thấy hệ quả trên một laptop có VPN. Interface `vpn0` mang địa chỉ `10.8.0.2`, và một trang web trên laptop chỉ nghe ở `10.8.0.2:8080`, dành cho đồng nghiệp qua VPN. Máy `evil` cắm vào cùng switch văn phòng và thử mở trang đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh plus two hosts. An attacker "evil" joins the office
# switch. The laptop is also on a VPN: vpn0 has 10.8.0.2, and the VPN gateway
# 10.8.0.1 stands for a colleague. A web page on the laptop listens only on
# 10.8.0.2 port 8080, meant for people on the VPN. Needs no root:
#   unshare --user --map-root-user --net --mount bash weakhost.sh
. ./office.sh
quiet evil
ip link add pevil netns sw type veth peer name eth0 netns evil
ip -n sw link set pevil master br0 up
ip -n evil link set eth0 address 02:00:00:00:00:66 up
ip -n evil addr add 192.168.1.66/24 dev eth0
ip -n evil route add default via 192.168.1.1
quiet vpn
ip link add vpn0 netns laptop type veth peer name eth0 netns vpn
ip -n laptop addr add 10.8.0.2/24 dev vpn0;     ip -n laptop link set vpn0 up
ip -n vpn addr add 10.8.0.1/24 dev eth0;        ip -n vpn link set eth0 up
for n in evil vpn; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1
ip netns exec laptop python3 -m http.server 8080 --bind 10.8.0.2 --directory "$(mktemp -d)" 2>/dev/null & page=$!
sleep 1

get() {                                       # namespace $1 opens http://10.8.0.2:8080/
    ip netns exec $1 curl -sS -m 3 -o /dev/null -w 'HTTP %{http_code}' http://10.8.0.2:8080/ 2>&1 |
        sed 's/HTTP 000//; s/curl: ([0-9]*) //; s/ after [0-9]* m[a-z]*//; s/ with 0 bytes received//'
}
echo "== colleague 10.8.0.1, over the VPN:   $(get vpn)"
echo "== evil, with its usual routes:       $(get evil)"
ip -n evil route add 10.8.0.2/32 via 192.168.1.10
echo "== evil adds 10.8.0.2 via 192.168.1.10: $(get evil)"
ip -n evil route replace 10.8.0.2/32 dev eth0
echo "== evil puts 10.8.0.2 on its own link: $(get evil)"
echo "   ARP table of evil: $(ip -n evil neigh show 10.8.0.2)"
ip netns exec laptop sysctl -qw net.ipv4.conf.all.arp_ignore=1
ip -n evil neigh flush all
echo "== the laptop sets arp_ignore=1"
echo "   evil, 10.8.0.2 on its own link: $(get evil)"
ip -n evil route replace 10.8.0.2/32 via 192.168.1.10
echo "   evil, 10.8.0.2 via 192.168.1.10: $(get evil)"
ip netns exec laptop iptables -A INPUT -d 10.8.0.2 ! -i vpn0 -j DROP
echo "== the laptop drops packets for 10.8.0.2 that do not come in on vpn0"
echo "   evil:      $(get evil)"
echo "   colleague: $(get vpn)"
kill $page
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash weakhost.sh
# -> == colleague 10.8.0.1, over the VPN:   HTTP 200
# -> == evil, with its usual routes:       Failed to connect to 10.8.0.2 port 8080: Network is unreachable
# -> == evil adds 10.8.0.2 via 192.168.1.10: HTTP 200
# -> == evil puts 10.8.0.2 on its own link: HTTP 200
# ->    ARP table of evil: 10.8.0.2 dev eth0 lladdr 02:00:00:00:00:10 REACHABLE
# -> == the laptop sets arp_ignore=1
# ->    evil, 10.8.0.2 on its own link: Connection timed out
# ->    evil, 10.8.0.2 via 192.168.1.10: HTTP 200
# -> == the laptop drops packets for 10.8.0.2 that do not come in on vpn0
# ->    evil:      Connection timed out
# ->    colleague: HTTP 200
```

</details>

Hình dưới vẽ hai đường vào trang web:

<p align="center">
  <img src="images/weak_host.svg" alt="Laptop có eth0 192.168.1.10 nối switch văn phòng và vpn0 10.8.0.2 nối đồng nghiệp 10.8.0.1 qua VPN. Trang web nghe ở 10.8.0.2:8080. Đồng nghiệp vào qua vpn0 đúng ý định. Máy evil 192.168.1.66 có route 10.8.0.2 via 192.168.1.10, vào qua eth0 và Linux vẫn nhận, vì bảng local không xét interface. Host yếu là mặc định của Linux, host mạnh là mặc định của Windows. Cách chặn: iptables -A INPUT -d 10.8.0.2 ! -i vpn0 -j DROP">
</p>

Bốn điều rút ra:

- **Bình thường evil không tới được.** Packet tới `10.8.0.2` đi theo default route của evil ra router văn phòng, và router nhà mạng trả về `Network is unreachable`.
- **Một route là đủ.** Với `10.8.0.2/32 via 192.168.1.10`, evil gửi SYN tới MAC của laptop. Laptop thấy `10.8.0.2` trong bảng `local` và nhận kết nối, dù packet vào qua `eth0`.
- **Laptop trả lời cả ARP cho địa chỉ VPN trên LAN văn phòng.** Khi evil coi `10.8.0.2` là máy trên link của mình, laptop báo `10.8.0.2` ở MAC `02:00:00:00:00:10`. `arp_ignore` mặc định bằng 0, tức trả lời cho mọi địa chỉ của máy, trên interface nào cũng được ([arp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/arp.c#L396-L430)). Đặt `arp_ignore=1` chặn được đường này, nhưng không chặn được đường qua `via`.
- **Chặn theo interface thì được.** Rule `iptables -A INPUT -d 10.8.0.2 ! -i vpn0 -j DROP` bỏ mọi packet tới địa chỉ VPN mà không vào qua `vpn0`. Đồng nghiệp vẫn mở được trang.

> Bind vào một địa chỉ chỉ lọc theo IP đích, không lọc theo interface. Socket đang listen chỉ so địa chỉ đã bind với IP đích của SYN, và chỉ xét interface khi socket có `SO_BINDTODEVICE` ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L320-L326)). Muốn một service chỉ nhận từ một interface thì dùng firewall như trên, dùng `SO_BINDTODEVICE`, hoặc đưa interface đó vào một VRF riêng. Địa chỉ của bridge Docker, của VPN hay của interface quản trị đều có chung rủi ro này.

## 5. Địa chỉ nguồn

### 5.1. Chọn địa chỉ nguồn

Máy có nhiều địa chỉ phải chọn một địa chỉ nguồn cho mỗi packet gửi đi. Máy bên kia thấy địa chỉ này, ghi nó vào log và đối chiếu nó với allowlist. Linux chọn theo thứ tự sau:

1. Socket đã bind một địa chỉ thì dùng địa chỉ đó. Kết nối mà một server TCP nhận dùng đúng địa chỉ client đã gửi SYN tới.
2. Route có thuộc tính `src` thì dùng `src` ([fib_semantics.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_semantics.c#L1342-L1358)).
3. Còn lại, kernel lấy địa chỉ primary đầu tiên của interface ra, ưu tiên địa chỉ cùng subnet với gateway. Địa chỉ secondary không bao giờ được chọn ([devinet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/devinet.c#L1325-L1356)).

`ip route get <đích>` in đúng kết quả của bước 2 và 3. Địa chỉ thứ hai cùng subnet trên một interface trở thành secondary, và `ip addr` ghi chữ `secondary` cạnh nó.

Lab dưới đây dựng một web server có hai địa chỉ trên `eth0`: `198.51.100.10`, rồi `198.51.100.11` được thêm sau cho site thứ hai. Server gọi API của một đối tác ở `192.0.2.50`, và API trả về địa chỉ mà nó thấy. Phần sau của lab dùng ở mục 5.2: một pc ở `203.0.113.77` hỏi một service UDP trên server. Service đó trả lời `pong` cho mọi câu hỏi, và chỉ dùng `IP_PKTINFO` khi được chạy với chữ `pktinfo`.

<details>
<summary>Code</summary>

```cpp
// Answer every UDP datagram that arrives on a port with "pong". With the word
// pktinfo, the answer leaves from the address the question was sent to.
//   g++ -std=c++17 -O2 -Wall -Wextra udp_pong.cpp -o udp_pong
//   ./udp_pong 5300 pktinfo
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    bool pktinfo = argc == 3 && !strcmp(argv[2], "pktinfo");
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int one = 1;
    if (pktinfo) setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &one, sizeof one);   // tell recvmsg the address asked
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_port = htons(atoi(argv[1]));
    bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof any);             // every address of the host

    for (;;) {
        char buf[512], ctl[CMSG_SPACE(sizeof(in_pktinfo))];
        sockaddr_in peer{};
        iovec iov{buf, sizeof buf};
        msghdr msg{};
        msg.msg_name = &peer;
        msg.msg_namelen = sizeof peer;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        if (recvmsg(fd, &msg, 0) < 0) continue;

        iovec answer{const_cast<char*>("pong\n"), 5};
        msg.msg_iov = &answer;
        if (cmsghdr* c = pktinfo ? CMSG_FIRSTHDR(&msg) : nullptr) {
            auto* info = reinterpret_cast<in_pktinfo*>(CMSG_DATA(c));
            info->ipi_ifindex = 0;                // keep ipi_spec_dst, the local address that was asked
        } else {
            msg.msg_control = nullptr;            // the kernel picks the source address
            msg.msg_controllen = 0;
        }
        sendmsg(fd, &msg, 0);
    }
}
```

```bash
#!/bin/bash
# A web server with two addresses on eth0: 198.51.100.10, then 198.51.100.11
# added later for a second site. Through the ISP's router it reaches a
# partner API at 192.0.2.50, and a user's pc at 203.0.113.77 reaches it.
# The API answers each TCP connection with the address it sees. Needs no root:
#   unshare --user --map-root-user --net --mount bash srcaddr.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet isp
for h in web:1:198.51.100 api:2:192.0.2 pc:3:203.0.113; do   # namespace:ISP port:subnet
    IFS=: read n port net <<< $h
    quiet $n
    ip link add eth$port netns isp type veth peer name eth0 netns $n
    ip -n isp addr add $net.1/24 dev eth$port
    ip -n isp link set eth$port address 02:00:00:00:0$port:01 up
    ip -n $n link set eth0 address 02:00:00:00:0$port:02 up
done
ip -n web addr add 198.51.100.10/24 dev eth0
ip -n web addr add 198.51.100.11/24 dev eth0
ip -n api addr add 192.0.2.50/24 dev eth0
ip -n pc addr add 203.0.113.77/24 dev eth0
ip -n web route add default via 198.51.100.1
ip -n api route add default via 192.0.2.1
ip -n pc route add default via 203.0.113.1
ip netns exec isp sysctl -qw net.ipv4.ip_forward=1
for n in web api pc; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
sleep 1                                       # veth links reach the stack up to 1 s late
ip netns exec api socat TCP-LISTEN:9000,fork,reuseaddr SYSTEM:'echo $SOCAT_PEERADDR' & api=$!
sleep 0.3

call_api() { echo "the API sees $(ip netns exec web socat - TCP:192.0.2.50:9000${1:-} < /dev/null)"; }
ask() {                                       # pc sends one UDP question to address $1, port 5300
    local got
    got=$(echo ping | ip netns exec pc socat -T 1 - UDP:$1:5300)
    echo "${got:-no answer}"
}
echo "== addresses of web:  $(ip -n web -br -4 addr show dev eth0 | awk '{print $3, $4}')"
echo "== route toward the API: $(ip -n web route get 192.0.2.50 | head -1 | sed "s/ *uid 0.*//")"
echo "== web calls the API: $(call_api)"
echo "== web calls the API from a socket bound to .11: $(call_api ,bind=198.51.100.11)"

ip netns exec web ./udp_pong 5300 & pong=$!
sleep 0.2
./capture pc:eth0 1500 pc.pcap & capture=$!
sleep 0.2
echo "== UDP server bound to 0.0.0.0:5300"
echo "   pc asks 198.51.100.11: $(ask 198.51.100.11)"
wait $capture
kill $pong
ip netns exec web ./udp_pong 5300 pktinfo & pong=$!
sleep 0.2
echo "== the same server with IP_PKTINFO"
echo "   pc asks 198.51.100.11: $(ask 198.51.100.11)"
echo "   pc asks 198.51.100.10: $(ask 198.51.100.10)"
kill $pong
ip netns exec web ./udp_pong 5300 & pong=$!
ip -n web route replace default via 198.51.100.1 src 198.51.100.11
sleep 0.2
echo "== the default route of web gets src 198.51.100.11, server without IP_PKTINFO"
echo "   web calls the API: $(call_api)"
echo "   pc asks 198.51.100.11: $(ask 198.51.100.11)"
echo "   pc asks 198.51.100.10: $(ask 198.51.100.10)"
kill $pong $api
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra udp_pong.cpp -o udp_pong
unshare --user --map-root-user --net --mount bash srcaddr.sh
# -> == addresses of web:  198.51.100.10/24 198.51.100.11/24
# -> == route toward the API: 192.0.2.50 via 198.51.100.1 dev eth0 src 198.51.100.10
# -> == web calls the API: the API sees 198.51.100.10
# -> == web calls the API from a socket bound to .11: the API sees 198.51.100.11
# -> == UDP server bound to 0.0.0.0:5300
# ->    pc asks 198.51.100.11: no answer
# -> == the same server with IP_PKTINFO
# ->    pc asks 198.51.100.11: pong
# ->    pc asks 198.51.100.10: pong
# -> == the default route of web gets src 198.51.100.11, server without IP_PKTINFO
# ->    web calls the API: the API sees 198.51.100.11
# ->    pc asks 198.51.100.11: pong
# ->    pc asks 198.51.100.10: no answer
```

</details>

Phần đầu của output cho thấy luật chọn địa chỉ nguồn ở trên:

- **Kernel chọn `.10`.** `ip route get` in `src 198.51.100.10`, và API thấy đúng địa chỉ đó. Nếu đối tác chỉ cho phép `.11`, mọi lời gọi đều bị chặn, dù `.11` đã gán cho server.
- **Bind vào `.11` thì API thấy `.11`.** Trong code là `bind()` trước `connect()`, với curl là `--interface 198.51.100.11`.
- **Thêm `src` cho route thì mọi kết nối đi ra qua route đó đổi địa chỉ nguồn.** Ở cuối lab, API thấy `.11` mà không cần bind.

### 5.2. Reply của server UDP

RFC 1122 mục 3.3.4.2 khuyên reply dùng làm địa chỉ nguồn chính địa chỉ đích của request. TCP tự làm điều đó, vì socket của kết nối gắn với địa chỉ mà SYN gửi tới. Socket UDP bind `0.0.0.0` thì không: mỗi lần gửi, kernel chọn nguồn theo route, như mục 5.1.

Lab ở mục 5.1 chạy một server UDP bind `0.0.0.0:5300`. pc hỏi `198.51.100.11` bằng một socket UDP đã `connect()`, như client UDP thường làm để kernel lọc hộ datagram lạ, và không nhận được gì. Capture trên pc cho thấy lý do:

<p align="center">
  <img src="images/udp_wireshark.svg" alt="Cửa sổ Wireshark mở pc.pcap với filter udp hoặc icmp: frame 3 pc 203.0.113.77 gửi UDP tới 198.51.100.11 port 5300, frame 4 reply UDP từ 198.51.100.10, frame 5 pc gửi ICMP Destination unreachable, Port unreachable, về 198.51.100.10. Khung chi tiết của frame 5 cho thấy packet bị từ chối là UDP từ 198.51.100.10 port 5300">
</p>

- **Frame 3**: pc hỏi `198.51.100.11`.
- **Frame 4**: server trả lời, nhưng từ `198.51.100.10`, địa chỉ mà route chọn.
- **Frame 5**: socket của pc chỉ nhận datagram từ `198.51.100.11:5300`. Không socket nào nhận reply từ `.10`, nên kernel của pc gửi ICMP port unreachable về `.10`.

Server không thấy lỗi nào, còn client chỉ thấy hết giờ. Có hai cách sửa:

- **Dùng `IP_PKTINFO`.** Bật option này thì `recvmsg()` trả kèm địa chỉ mà câu hỏi được gửi tới. Server đưa lại đúng thông tin đó cho `sendmsg()`, và kernel dùng nó làm địa chỉ nguồn ([ip_sockglue.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_sockglue.c#L289-L299), [udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1163-L1164)). Trong lab, server bật `pktinfo` trả lời đúng cả `.11` lẫn `.10`.
- **Mở một socket cho mỗi địa chỉ.** Mỗi socket bind một địa chỉ cụ thể, nên reply luôn đi từ địa chỉ đó. Cách này phải mở thêm socket mỗi khi máy có thêm địa chỉ.

Đổi `src` của route không sửa được lỗi này, chỉ dời nó sang địa chỉ khác. Ở cuối lab, câu hỏi tới `.11` có trả lời, nhưng câu hỏi tới `.10` lại không.

## 6. Option của IPv4

Header IPv4 dài tối đa 60 byte. 40 byte sau phần cố định 20 byte dành cho option, cách để máy gửi nhờ router làm thêm một việc, như ghi lại đường đi. Lab dưới đây cho laptop ping web server với option Record Route, và bắt packet ở server.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh. The laptop pings the web server with the Record
# Route option. Frames are saved at the server (rr.pcap). Needs no root:
#   unshare --user --map-root-user --net --mount bash rr.sh
. ./office.sh
./capture web:eth0 1500 rr.pcap & capture=$!
sleep 0.2
ip netns exec laptop ping -c 1 -R 198.51.100.10 | sed -n '2,10p' | expand
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash rr.sh
# -> 64 bytes from 198.51.100.10: icmp_seq=1 ttl=62 time=0.131 ms
# -> RR:     192.168.1.10
# ->         203.0.113.2
# ->         198.51.100.1
# ->         198.51.100.10
# ->         198.51.100.10
# ->         203.0.113.1
# ->         192.168.1.1
# ->         192.168.1.10
```

</details>

Hình dưới là echo request khi tới web server:

<p align="center">
  <img src="images/rr_wireshark.svg" alt="Cửa sổ Wireshark mở rr.pcap, chọn echo request tới web server. Header Length 60 byte gồm 20 byte header và 40 byte option. Source Address 203.0.113.2 do NAT đổi. Option Record Route dài 39 byte, Pointer 16, đã ghi 192.168.1.10 là địa chỉ riêng của laptop, 203.0.113.2 là router đi ra cổng WAN, 198.51.100.1 là router nhà mạng, còn sáu chỗ trống">
</p>

- **Header dài 60 byte.** IHL bằng 15, nên byte đầu là `4f`. Record Route chiếm 39 byte, đủ chỗ cho 9 địa chỉ, cộng 1 byte NOP cho tròn 40 byte.
- **Mỗi thiết bị ghi một địa chỉ.** Máy gửi ghi địa chỉ của nó lúc tạo packet ([ip_options.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_options.c#L56-L57)). Router ghi địa chỉ của interface mà nó gửi packet ra ([ip_options.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_options.c#L538-L549)). Máy đích ghi địa chỉ của nó lúc nhận ([ip_options.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_options.c#L324-L336)). Tám địa chỉ mà ping in ra là đủ cả đường đi lẫn đường về.
- **NAT không sửa option.** Source Address đã thành `203.0.113.2`, nhưng option vẫn mang `192.168.1.10`, địa chỉ riêng của laptop.

Bốn option còn gặp được trong thực tế:

<div align="center">

| Option | Type | Để làm gì | Linux mặc định |
|:---|---:|:---|:---|
| Record Route | 7 | Ghi địa chỉ từng chặng | Ghi địa chỉ khi gửi, chuyển tiếp và nhận |
| Timestamp | 68 | Ghi thời điểm packet đi qua từng chặng | Ghi khi packet đi qua ([ip_options.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_options.c#L339)) |
| Loose, Strict Source and Record Route | 131, 137 | Máy gửi chọn trước đường đi | Bỏ packet, trừ khi bật `accept_source_route` ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L286-L297)) |
| Router Alert | 148 | Báo router xem packet dù không gửi cho nó, dùng cho IGMP | Giao cho socket raw đăng ký `IP_ROUTER_ALERT`, nếu có ([ip_forward.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L107)) |

</div>

Đừng dựa vào option trên Internet. RFC 7126 khuyên router và firewall mặc định bỏ packet có Record Route hay source route, và bỏ qua Router Alert. Source route còn cho máy gửi tự chọn đường vòng qua firewall, nên Linux tắt nó. Traceroute tìm đường đi bằng TTL thay cho Record Route ([router.md](../../foundation/router/router.md) mục 2.2). IPv6 thay option bằng extension header ([packet.md](../../foundation/packet/packet.md) mục 3.2).

## 7. Sai lầm thường gặp

1. **Nghĩ service bind vào một địa chỉ thì chỉ interface mang địa chỉ đó tới được.** Linux theo mô hình host yếu. Một route trên máy cùng LAN là đủ để tới địa chỉ VPN hay địa chỉ bridge Docker của máy (mục 4.5).
2. **Thêm địa chỉ thứ hai rồi nghĩ traffic đi ra sẽ dùng nó.** Địa chỉ secondary không bao giờ được chọn làm nguồn, trừ khi socket bind vào nó hay route có `src` (mục 5.1).
3. **Chạy server UDP bind `0.0.0.0` trên máy nhiều địa chỉ mà không dùng `IP_PKTINFO`.** Reply đi từ địa chỉ mà route chọn, và client đã `connect()` sẽ bỏ nó (mục 5.2).
4. **Chỉ dùng capture để tìm packet mất.** Packet có header hỏng, hay tới máy không chuyển tiếp, bị bỏ im lặng. Bộ đếm của `nstat` mới cho biết nó chết ở bước nào (mục 4.1, 4.3).
5. **Coi Identification là số thứ tự, hay coi ID bằng 0 là lỗi.** ID chỉ dùng để ghép fragment, và packet có DF mang ID gì cũng được (mục 3.2).
6. **Nghĩ checksum IP bảo vệ cả dữ liệu.** Nó chỉ phủ header. Dữ liệu do checksum của TCP hay UDP bảo vệ (mục 3.3).
7. **Dựa vào option IP trên Internet.** Nhiều thiết bị bỏ packet có option, và Record Route còn làm lộ địa chỉ riêng sau NAT (mục 6).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Route và địa chỉ nguồn kernel chọn cho một đích | `ip route get 192.0.2.50` |
| Xem các địa chỉ, cờ `secondary` | `ip -4 addr show dev eth0` |
| Gửi từ một địa chỉ nhất định | `bind()` trước `connect()`, `curl --interface 198.51.100.11` |
| Đổi địa chỉ nguồn của một route | `ip route replace default via 198.51.100.1 src 198.51.100.11` |
| Bộ đếm của tầng IP | `nstat -az 'Ip*'` |
| TTL mặc định của Linux | 64, `net.ipv4.ip_default_ttl` |
| Ping với TTL, byte DS, Record Route | `ping -t 5`, `ping -Q 0xb8`, `ping -R` |
| Chặn địa chỉ đi vào qua interface lạ | `iptables -A INPUT -d 10.8.0.2 ! -i vpn0 -j DROP` |
| Chỉ trả lời ARP cho địa chỉ của interface nhận | `sysctl -w net.ipv4.conf.all.arp_ignore=1` |
| Wireshark kiểm checksum IPv4 | Preferences, Protocols, IPv4, Validate the IPv4 checksum if possible |
| Độ dài header IPv4 | 20 byte, tối đa 60 byte khi có option |

</div>

- IP giao từng packet riêng lẻ và không hứa gì. Tin cậy và thứ tự là việc của TCP.
- Router thay header Ethernet, trừ TTL và sửa checksum. NAT đổi thêm địa chỉ.
- Linux nhận packet cho mọi địa chỉ của nó, trên mọi interface.
- Địa chỉ nguồn: địa chỉ đã bind, rồi `src` của route, rồi địa chỉ primary của interface ra.

## 9. Nguồn tham khảo

- J. Postel, RFC 791, *Internet Protocol*, mục 3.1 (header) và 3.2 (option, TTL). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc791)
- R. Braden, RFC 1122, *Requirements for Internet Hosts - Communication Layers*, mục 3.2.1.2 (checksum), 3.2.2 (ICMP), 3.3.4.2 (host mạnh, host yếu, địa chỉ nguồn của reply). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- F. Baker, RFC 1812, *Requirements for IP Version 4 Routers*, mục 5.3.7 (martian). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1812)
- R. Braden, D. Borman, C. Partridge, RFC 1071, *Computing the Internet Checksum*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1071)
- A. Rijsinghani, RFC 1624, *Computation of the Internet Checksum via Incremental Update*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1624)
- J. Touch, RFC 6864, *Updated Specification of the IPv4 ID Field*, mục 4 và 4.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6864)
- F. Gont, R. Atkinson, C. Pignataro, RFC 7126, *Recommendations on Filtering of IPv4 Packets Containing IPv4 Options*, mục 4.3.5, 4.4.5, 4.5.5 và 4.8.5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7126)
- K. Nichols và cộng sự, RFC 2474, *Definition of the Differentiated Services Field*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2474)
- K. Ramakrishnan, S. Floyd, D. Black, RFC 3168, *The Addition of Explicit Congestion Notification (ECN) to IP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3168)
- J. Davies, *The Cable Guy: Strong and Weak Host Models*, TechNet Magazine. [learn.microsoft.com](https://learn.microsoft.com/en-us/previous-versions/technet-magazine/cc137807%28v=msdn.10%29)
- Kubernetes issue 92315, *CVE-2020-8558: Node setting allows for neighboring hosts to bypass localhost boundary*. [github.com](https://github.com/kubernetes/kubernetes/issues/92315)
- Linux v6.8: [`net/ipv4/ip_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L456), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L456), [`net/ipv4/ip_forward.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L83), [`net/ipv4/route.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2223), [`net/ipv4/ip_options.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_options.c#L311), [`net/ipv4/devinet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/devinet.c#L1325), [`include/net/ip.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L542).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`ip_default_ttl`, `ip_no_pmtu_disc`, `accept_source_route`, `route_localnet`, `log_martians`, `arp_ignore`, `tcp_ecn`).
- Man page [ip(7)](https://man7.org/linux/man-pages/man7/ip.7.html) (`IP_PKTINFO`, `IP_TTL`, `IP_TOS`, `IP_MTU_DISCOVER`), [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html), [ping(8)](https://man7.org/linux/man-pages/man8/ping.8.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html).
