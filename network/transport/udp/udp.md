# UDP (User Datagram Protocol)

> Đọc sau [ip.md](../../network/ip/ip.md) và [tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 3 và 4. Note này là phần chung của UDP: dịch vụ datagram, header, và đường đi của một datagram qua tầng UDP. Hai cơ chế có note riêng:
>
> 1. [demux.md](demux/demux.md): datagram tới được giao cho socket nào, broadcast và multicast, và UDP làm gì khi không ai nhận.
> 2. [checksum.md](checksum/checksum.md): checksum được tính, sửa và kiểm ở đâu, vào lúc nào.
>
> Các note UDP không nói về socket. Cách ứng dụng gửi và nhận qua socket, bộ đệm, `connect()` và cách lỗi tới ứng dụng nằm ở [socket.md](../../socket/socket.md) và các note con của nó, chung cho TCP và UDP. Vài phần khác của UDP đã có ở note khác: phân mảnh và path MTU ở [packet.md](../../foundation/packet/packet.md) mục 5 và 6, chi phí gửi theo lô với `UDP_SEGMENT` ở [buffer.md](../../foundation/buffer/buffer.md) mục 5, timeout của mapping NAT ở [nat.md](../../foundation/nat/nat.md) mục 4.
>
> Điều đáng ngạc nhiên nhất: UDP giữ đúng ranh giới của từng datagram, kể cả một datagram 0 byte, nhưng ngoài ra không giữ gì. Qua một đường mất 2% packet, 1000 datagram tới thành 985 datagram: có cái mất, có cái tới hai lần, có cái tới sau một datagram gửi sau nó (mục 2). Còn checksum mà capture ở máy gửi cho thấy không phải checksum thật (mục 3.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, dnsmasq 2.91, dig 9.18 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> UDP thêm đúng hai thứ vào IP: port để datagram tới đúng ứng dụng, và checksum phủ cả dữ liệu. Mỗi datagram tới nguyên vẹn hoặc không tới, vì UDP không gộp và không tách datagram. UDP không bắt tay, không ACK, không gửi lại, không giữ thứ tự và không điều khiển tốc độ.

- **Là gì**: giao thức tầng transport với protocol number 17 trong header IP (RFC 768). Header chỉ có 8 byte, và kernel không giữ trạng thái kết nối nào cho nó.
- **Để làm gì**: cho ứng dụng tự chọn phần nào cần làm. DNS cần một câu hỏi, một câu trả lời, và hỏi lại khi quá lâu. Cuộc gọi thoại chịu mất gói hơn là chịu trễ. QUIC tự làm phần tin cậy và điều khiển tắc nghẽn ngay trên UDP.
- **Vì sao không gửi thẳng packet IP**: IP không có port, nên máy nhận không biết giao packet cho ứng dụng nào. Checksum của IP cũng chỉ phủ header IP, không phủ dữ liệu. UDP là lớp mỏng nhất thêm đúng hai thứ đó.

## 2. Dịch vụ datagram

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Trước hết, router văn phòng chạy dnsmasq, và laptop tra tên `web.office` bằng `dig`: việc dùng UDP thường gặp nhất. Sau đó laptop gửi datagram cho web server. Năm datagram đầu đi qua đường sạch: ba datagram 100 byte, một datagram rỗng và một datagram 3000 byte. Rồi router văn phòng bắt đầu bỏ 2%, lặp 1% và làm lệch độ trễ mỗi packet 1 ms, và laptop gửi 1000 datagram đánh số, cách nhau 1 ms.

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
// that Wireshark opens. The interface is given as namespace:interface. Each
// frame keeps the time the kernel saw it on the interface, in nanoseconds:
// for an outgoing frame, the moment it was handed to the driver.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture web:eth0 3000 web.pcap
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
    sll.sll_ifindex = if_nametoindex(where.substr(colon + 1).c_str());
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

```cpp
// What UDP keeps and what it does not. "first" sends three 100-byte
// datagrams, an empty one and a 3000-byte one. "numbered" sends COUNT numbered
// datagrams 1 ms apart. The server prints the size of the first five
// datagrams it gets, then counts how many numbered datagrams were lost,
// arrived twice or arrived after a later one.
//   g++ -std=c++17 -O2 -Wall -Wextra dgram.cpp -o dgram
//   ./dgram server 198.51.100.10 COUNT, then ./dgram first 198.51.100.10 and ./dgram numbered 198.51.100.10 COUNT
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(7000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int count = argc > 3 ? atoi(argv[3]) : 0;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);

    if (!strcmp(argv[1], "first")) {
        static char buf[3000];
        memset(buf, 'x', sizeof buf);
        for (int i = 1; i <= 3; i++) {
            int n = snprintf(buf, sizeof buf, "message %d", i);
            memset(buf + n, '.', 100 - n);
            sendto(fd, buf, 100, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        }
        sendto(fd, buf, 0, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        sendto(fd, buf, 3000, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        return 0;
    }
    if (!strcmp(argv[1], "numbered")) {
        for (int i = 0; i < count; i++) {
            uint32_t seq = htonl(i);
            sendto(fd, &seq, sizeof seq, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
            usleep(1000);
        }
        return 0;
    }

    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    static char buf[65536];
    for (int i = 0; i < 5; i++) {
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n > 0 && n <= 100)
            printf("   datagram of %zd bytes: \"%.9s\"\n", n, buf);
        else
            printf("   datagram of %zd bytes\n", n);
    }
    timeval tv{2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::vector<int> seen(count, 0);
    int received = 0, late = 0, highest = -1;
    uint32_t seq;
    while (recv(fd, &seq, sizeof seq, 0) == sizeof seq) {
        int i = ntohl(seq);
        if (i < 0 || i >= count) continue;
        received++;
        if (seen[i]++) continue;
        if (i < highest) late++;
        else highest = i;
    }
    int lost = 0, twice = 0;
    for (int s : seen) {
        lost += s == 0;
        twice += s > 1;
    }
    printf("   %d numbered datagrams sent, %d received: %d lost, %d twice, %d after a later one\n", count, received,
           lost, twice, late);
}
```

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# office router runs dnsmasq, and the laptop looks up web.office with dig;
# the laptop's frames are saved in dns.pcap. Then the web server reads
# datagrams from the laptop: first five over a clean path, saved at the web
# server in first.pcap, then 1000 numbered ones after the office router
# starts to lose 2%, duplicate 1% and delay each packet by 10 ms plus or
# minus 1 ms. Needs no root:
#   unshare --user --map-root-user --net --mount bash udp.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec router dnsmasq -d -C /dev/null -u root -g root --no-resolv --no-hosts --bind-interfaces \
    --listen-address=192.168.1.1 --address=/web.office/198.51.100.10 2>/dev/null & dns=$!
sleep 0.5
./capture laptop:eth0 1500 dns.pcap & capture=$!
sleep 0.2
echo "== dig @192.168.1.1 web.office"
ip netns exec laptop dig +time=1 +tries=1 @192.168.1.1 web.office | grep -E '^web.office|Query time|MSG SIZE' | sed 's/^/   /'
wait $capture
kill $dns
echo "== datagrams"
ip netns exec web ./dgram server 198.51.100.10 1000 & server=$!
./capture web:eth0 600 first.pcap & capture=$!
sleep 0.2
ip netns exec laptop ./dgram first 198.51.100.10
wait $capture
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms 1ms loss 2% duplicate 1%
ip netns exec laptop ./dgram numbered 198.51.100.10 1000
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra dgram.cpp -o dgram
unshare --user --map-root-user --net --mount bash udp.sh
# -> == dig @192.168.1.1 web.office
# ->    web.office.		0	IN	A	198.51.100.10
# ->    ;; Query time: 0 msec
# ->    ;; MSG SIZE  rcvd: 55
# -> == datagrams
# ->    datagram of 100 bytes: "message 1"
# ->    datagram of 100 bytes: "message 2"
# ->    datagram of 100 bytes: "message 3"
# ->    datagram of 0 bytes
# ->    datagram of 3000 bytes
# ->    1000 numbered datagrams sent, 985 received: 21 lost, 6 twice, 123 after a later one
```

</details>

Hình dưới là hai capture của lab. Địa chỉ nguồn 203.0.113.2 ở capture dưới là địa chỉ của router văn phòng sau NAT:

<p align="center">
  <img src="images/udp_wireshark.svg" alt="Hai cửa sổ Wireshark. Trên, dns.pcap với filter dns: frame 3 là query từ 192.168.1.10 tới 192.168.1.1, 93 byte, Standard query A web.office; frame 4 là response 97 byte, A 198.51.100.10. Dưới, first.pcap với filter ip.src == 203.0.113.2: frame 3, 4, 5 là UDP 142 byte, Len=100; frame 6 là UDP 42 byte, Len=0; frame 7 và 8 là fragment IPv4 1514 byte ở offset 0 và 1480; frame 9 là UDP 82 byte ở offset 2960, Len=3000">
</p>

- **Một câu hỏi, một câu trả lời.** Tra tên chỉ tốn hai frame, query 93 byte và response 97 byte. Không có bắt tay, nên câu trả lời về ngay khi router xử lý xong. Query đi từ port tạm 48426 của laptop tới port 53, và response đi ngược lại giữa đúng hai port đó. Cặp port là thứ duy nhất nối hai datagram với nhau.
- **Ranh giới được giữ.** Ba datagram 100 byte tới thành ba datagram 100 byte. Với TCP, ba lần gửi như vậy tới thành một khối 300 byte ([tcp.md](../tcp/tcp.md) mục 2).
- **Datagram rỗng vẫn là một datagram.** Frame 6 chỉ có 8 byte header UDP, Length bằng 8, và vẫn được giao như mọi datagram khác.
- **Datagram lớn đi thành fragment.** Datagram 3000 byte cộng 8 byte header không vừa MTU 1500, nên máy gửi cắt thành ba fragment IP 1480, 1480 và 48 byte. Chỉ fragment đầu mang header UDP. Bên nhận ghép lại ở `ip_local_deliver` trước khi tới UDP ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L242-L257)), nên UDP vẫn thấy một datagram 3000 byte. Mất một fragment là mất cả datagram ([packet.md](../../foundation/packet/packet.md) mục 5.2).
- **Không gì được sửa.** 1000 datagram đánh số tới thành 985 datagram: 21 datagram mất, 6 datagram tới hai lần, 123 datagram tới sau một datagram gửi sau nó. TCP che hết những chuyện này. Với UDP, ứng dụng thấy tất cả.

Bảng dưới là những việc TCP làm mà UDP không làm, và cách các giao thức trên UDP tự làm thay:

<div align="center">

| Việc | TCP | UDP | Làm thay trên UDP |
|:---|:---|:---|:---|
| Bắt tay | 3 bước, mất 1 RTT | Không | DNS gửi query ngay |
| Gửi lại khi mất | Có | Không | DNS hỏi lại sau timeout, QUIC gửi lại frame bị mất |
| Thứ tự | Giữ | Không | RTP và QUIC đánh số từng packet |
| Bỏ bản lặp | Có | Không, giao cả hai bản | ID của message DNS ghép câu trả lời với câu hỏi |
| Ranh giới message | Không giữ | Giữ | Không cần làm gì |
| Điều khiển tắc nghẽn | Có, [congestion.md](../tcp/congestion/congestion.md) | Không | QUIC tự chạy CUBIC hay BBR, RFC 8085 mục 3.1 khuyên mọi ứng dụng UDP tự giới hạn tốc độ |

</div>

## 3. Header và checksum

### 3.1. Từng byte của query và response DNS

Header UDP chỉ có bốn trường, mỗi trường 2 byte. Hình dưới là header của query và response DNS trong `dns.pcap`, kèm pseudo-header dùng để tính checksum:

<p align="center">
  <img src="images/udp_header.svg" alt="Bảng các trường của header UDP. Query từ laptop: Source Port bd 2a là 48426 ngẫu nhiên, Destination Port 00 35 là 53, Length 00 3b là 59 bằng 8 cộng 51 byte, Checksum 83 a8 là tổng pseudo-header. Response từ router: Source Port 53, Destination Port 48426, Length 63, Checksum 83 ac. Pseudo-header gồm IP nguồn, IP đích, zero và protocol 17, UDP Length. Dữ liệu là message DNS bắt đầu từ byte 8. Chú thích: checksum thật do Wireshark tính là 0xb8a1 cho query và 0x2679 cho response">
</p>

- **Port** chọn ứng dụng. Source Port của query là port tạm của laptop, còn response đảo hai port.
- **Length** là độ dài cả header lẫn dữ liệu, nên ít nhất là 8. Field 16 bit cho phép tới 65 535 byte, trừ 20 byte header IP và 8 byte header UDP thì một datagram IPv4 chứa được tối đa 65 507 byte dữ liệu. Linux từ chối datagram lớn hơn ngay trên máy gửi ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L987-L995)).
- **Checksum** phủ pseudo-header, header UDP và dữ liệu (mục 3.2).

### 3.2. Checksum

Checksum của UDP là tổng bù một (one's complement) của các từ 16 bit, như checksum của header IP ([ip.md](../../network/ip/ip.md) mục 3.3), nhưng phủ nhiều hơn. Nó cộng một pseudo-header gồm IP nguồn, IP đích, protocol và độ dài UDP, rồi header UDP, rồi dữ liệu (RFC 768). Nhờ pseudo-header, một datagram bị giao nhầm tới máy khác hay protocol khác cũng bị phát hiện, dù header IP không có lỗi.

Field checksum của query trong capture ở laptop là `0x83a8`, trong khi Wireshark tính ra checksum thật là `0xb8a1`. Kernel chỉ điền tổng của pseudo-header, rồi để card mạng cộng nốt header và dữ liệu, gọi là checksum offload. Checksum 0 nghĩa là không có checksum. Checksum sai thì datagram bị bỏ im lặng, không ICMP nào báo lại. [checksum.md](checksum/checksum.md) đi qua cách tính, ai sửa checksum trên đường đi, và máy nhận kiểm nó lúc nào.

## 4. Đường đi qua tầng UDP

Hình dưới là những gì tầng UDP làm với một datagram, ở máy gửi và máy nhận. Phía trên UDP là socket, phía dưới là tầng IP:

<p align="center">
  <img src="images/udp_path.svg" alt="Sơ đồ hai cột. Bên gửi đi xuống: socket giao dữ liệu của ứng dụng và địa chỉ đích, udp_send_skb điền port, Length và checksum, tầng IP thêm header và cắt fragment nếu quá MTU, card mạng cộng nốt checksum nếu kernel giao lại. Bên nhận đi lên: card mạng và tầng IP ghép fragment rồi giao cho UDP, __udp4_lib_rcv kiểm Length và chuẩn bị kiểm checksum, tìm nơi nhận theo địa chỉ và port, rồi hàng đợi nhận của socket được chọn. Bốn chỗ UDP bỏ datagram: không ai nhận thì gửi ICMP và tăng UdpNoPorts, broadcast hay multicast không ai nhận thì tăng UdpIgnoredMulti, Length sai thì tăng UdpInErrors, checksum sai thì tăng UdpInCsumErrors">
</p>

Bên gửi, socket giao cho UDP dữ liệu của ứng dụng và địa chỉ đích. `udp_send_skb` điền port, Length và checksum, rồi đưa datagram xuống tầng IP ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L886-L975)). Tầng IP thêm header, cắt fragment nếu datagram dài hơn MTU, và card mạng tính nốt checksum nếu kernel giao việc đó.

Bên nhận, tầng IP ghép fragment rồi giao datagram cho `__udp4_lib_rcv`. Hàm này kiểm Length, chuẩn bị kiểm checksum, rồi tìm socket nhận theo địa chỉ và port ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2360-L2467)). Không có socket nào thì UDP tăng `UdpNoPorts` và gửi ICMP port unreachable cho bên gửi ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2423-L2441)). [demux.md](demux/demux.md) đi qua cách tìm socket.

Mỗi chỗ bỏ để lại dấu trong bộ đếm UDP của kernel, xem bằng `nstat -az 'Udp*'` ([proc.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/proc.c#L162-L173)). Vài bộ đếm thuộc về socket hơn là về UDP:

<div align="center">

| Bộ đếm | Tăng khi | Chi tiết |
|:---|:---|:---|
| `UdpNoPorts` | Datagram unicast không có socket nào nhận | [demux.md](demux/demux.md) |
| `UdpIgnoredMulti` | Datagram broadcast hay multicast không có socket nào nhận | [demux.md](demux/demux.md) |
| `UdpInCsumErrors` | Checksum sai | [checksum.md](checksum/checksum.md) |
| `UdpInErrors` | Mọi datagram bị bỏ ở bên nhận, trừ trường hợp không có socket | [checksum.md](checksum/checksum.md), [receive.md](../../socket/receive/receive.md) |
| `UdpOutDatagrams`, `UdpInDatagrams` | Datagram xuống tới tầng IP, và datagram ứng dụng đã đọc | [send.md](../../socket/send/send.md), [receive.md](../../socket/receive/receive.md) |
| `UdpSndbufErrors`, `UdpRcvbufErrors`, `UdpMemErrors` | Bộ đệm của socket đầy, hay hết bộ nhớ dành cho UDP | [send.md](../../socket/send/send.md), [receive.md](../../socket/receive/receive.md) |

</div>

## 5. Giao thức chạy trên UDP

Mỗi giao thức chọn UDP vì một lý do, và tự bù phần UDP thiếu theo cách riêng:

<div align="center">

| Giao thức | Port | Vì sao chọn UDP | Tự bù thêm gì |
|:---|---:|:---|:---|
| DNS | 53 | Một câu hỏi, một câu trả lời, không cần bắt tay | Hỏi lại khi quá hạn. Câu trả lời quá dài thì đặt cờ TC để client hỏi lại qua TCP ([message.md](../../application/dns/message/message.md)) |
| DHCP | 67, 68 | Máy chưa có địa chỉ IP vẫn gửi được broadcast | ID của giao dịch, gửi lại theo timer |
| NTP | 123 | Một packet là đủ, và độ trễ phải ổn định | Dấu thời gian trong message |
| RTP, WebRTC | Tùy cấu hình | Âm thanh đến trễ thì cũng vô dụng như mất | Số thứ tự và dấu thời gian, bộ đệm jitter |
| QUIC, HTTP/3 | 443 | Đổi được giao thức mà không chờ kernel và middlebox | Tin cậy, mã hóa, điều khiển tắc nghẽn ở user space |
| WireGuard | 51820 | Tunnel không được làm chậm TCP chạy bên trong | Không gì cả, TCP bên trong tự gửi lại |

</div>

> RFC 8085 (BCP 145) là hướng dẫn chung cho ứng dụng dùng UDP. Ba điều quan trọng nhất nằm ở mục 3.1, 3.2 và 3.5 của RFC: tự điều khiển tắc nghẽn, giữ datagram nhỏ hơn path MTU để không bị phân mảnh, và gửi keepalive nếu cần giữ mapping NAT.

## 6. Sai lầm thường gặp

1. **Nghĩ UDP giữ thứ tự khi đường đi ngắn.** Chỉ cần độ trễ lệch 1 ms, 123 trong 1000 datagram đã tới sau một datagram gửi sau nó (mục 2).
2. **Coi datagram lặp là không thể xảy ra.** Mạng có thể giao một datagram hai lần, và UDP giao cả hai. Ứng dụng phải tự nhận ra bản lặp, như DNS dùng ID của message (mục 2).
3. **Gửi datagram lớn hơn path MTU.** Datagram thành nhiều fragment, mất một fragment là mất cả, và NAT hay firewall có thể bỏ fragment ([packet.md](../../foundation/packet/packet.md) mục 5.2).
4. **Thấy checksum sai trong capture ở máy gửi rồi nghi card mạng.** Đó chỉ là tổng pseudo-header chờ card mạng cộng nốt (mục 3.2).
5. **Chờ câu trả lời mà không hẹn giờ hỏi lại.** Một datagram mất là câu trả lời không bao giờ tới. Ứng dụng phải tự hỏi lại sau một khoảng, như DNS.

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Header UDP | 8 byte: Source Port, Destination Port, Length, Checksum |
| Protocol number trong header IP | 17 |
| Dữ liệu tối đa của một datagram IPv4 | 65 507 byte |
| Datagram vừa một packet trên Ethernet | 1472 byte dữ liệu với MTU 1500 |
| Bộ đếm UDP | `nstat -az 'Udp*'`, hay `/proc/net/snmp` |
| Xem checksum thật trong Wireshark | Preferences, Protocols, UDP, Validate the UDP checksum if possible |

</div>

- Một datagram tới đủ hay không tới, không bao giờ bị gộp hay tách.
- UDP không sửa mất, lặp hay sai thứ tự. Ứng dụng phải tự làm, hay chấp nhận chúng.
- Datagram bị bỏ ở bên nhận chỉ để lại bộ đếm, nên khi nghi mất gói thì xem `nstat` trước.

## 8. Nguồn tham khảo

- J. Postel, RFC 768, *User Datagram Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc768)
- R. Braden, RFC 1122, *Requirements for Internet Hosts, Communication Layers*, mục 4.1 về UDP. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- L. Eggert, G. Fairhurst, G. Shepherd, RFC 8085 (BCP 145), *UDP Usage Guidelines*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8085)
- Linux v6.8: [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c), [`net/ipv4/ip_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c), [`net/ipv4/proc.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/proc.c).
- Man page [dnsmasq(8)](https://thekelleys.org.uk/dnsmasq/docs/dnsmasq-man.html), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html).
