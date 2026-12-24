# Phân phối datagram theo port (UDP demultiplexing)

> Đọc sau [udp.md](../udp.md) mục 4, và [tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 4 về demultiplexing nói chung. Note này nói về bước cuối của đường nhận UDP. Nó trả lời ba câu hỏi: datagram tới được giao cho socket nào khi nhiều socket cùng nghe một port, broadcast và multicast được chép ra sao, và UDP làm gì khi không ai nhận. Socket ở đây chỉ là nơi nhận. Cách ứng dụng tạo nơi nhận bằng `bind()`, `connect()` và các option như `SO_REUSEADDR` hay `SO_REUSEPORT` nằm ở [port.md](../../../socket/port/port.md), [connect.md](../../../socket/connect/connect.md) và [reuseport.md](../../../socket/reuseport/reuseport.md).
>
> Điều đáng ngạc nhiên nhất: một datagram tới đúng địa chỉ và port mà một socket đã bind vẫn có thể đi sang socket khác. Socket đã `connect()` tới đúng bên gửi thắng nó (mục 2). Còn một dịch vụ nghe ở `127.0.0.1:5002` không nhận được gì từ mạng: datagram tới `198.51.100.10:5002` bị coi như không ai nhận, và bên gửi nhận về ICMP port unreachable (mục 6).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Mỗi datagram unicast tới được giao cho đúng một socket. UDP tìm theo địa chỉ và port đích, rồi theo địa chỉ và port nguồn nếu socket đã `connect()`. Nhiều socket cùng khớp thì socket cụ thể nhất thắng, bằng điểm thì socket bind sau thắng. Broadcast và multicast được chép cho mọi socket khớp. Không ai nhận thì UDP gửi ICMP port unreachable cho datagram unicast, và im lặng với broadcast hay multicast.

- **Là gì**: phân phối theo port (demultiplexing), bước tìm nơi nhận cho một datagram dựa vào địa chỉ và port trong header của nó.
- **Để làm gì**: một địa chỉ IP phục vụ nhiều ứng dụng cùng lúc, và port tách chúng ra. Header IP chỉ đưa datagram tới máy, header UDP mới đưa nó tới ứng dụng.
- **Vì sao phải chấm điểm**: nhiều socket có thể cùng khớp một datagram. Một socket bind `0.0.0.0`, một socket bind địa chỉ cụ thể, một socket đã `connect()` tới đúng bên gửi đều nghe port 5000. UDP phải chọn một, và chọn socket mô tả datagram cụ thể nhất.

## 2. Năm socket trên web server

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1. Web server mở năm socket, như năm chương trình khác nhau:

<div align="center">

| Socket | Cách tạo |
|:---|:---|
| `any` | Bind `0.0.0.0:5000` |
| `web` | Bind `198.51.100.10:5000` |
| `peer` | Bind `0.0.0.0:5000`, rồi `connect()` tới `203.0.113.2:6000`, địa chỉ của văn phòng sau NAT |
| `late` | Bind `0.0.0.0:5000`, sau ba socket trên |
| `local` | Bind `127.0.0.1:5002`, một dịch vụ chỉ dành cho chính web server |

</div>

Mọi socket đặt `SO_REUSEADDR`, chỉ để bốn socket bind được cùng port 5000. Laptop gửi tới port 5000 từ port 6000 và 6001, và router văn phòng giữ nguyên hai port đó khi dịch địa chỉ. Web server tự gửi một datagram tới `127.0.0.1:5000`, và router của nhà mạng gửi một broadcast tới `198.51.100.255:5000`. Sau đó port 5002 nhận ba datagram: một từ chính web server, một từ laptop, và một broadcast.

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
// Which socket gets a datagram. "server" runs on the web server and binds
// five sockets: any on 0.0.0.0:5000, web on 198.51.100.10:5000, peer on
// 0.0.0.0:5000 and then connected to 203.0.113.2:6000, late on 0.0.0.0:5000,
// bound last, and local on 127.0.0.1:5002, a service meant only for the
// server itself. The sockets set SO_REUSEADDR so that four of them may share
// port 5000. The server prints which socket reads each datagram, with the
// destination address from the IP header. "send" sends one datagram.
//   g++ -std=c++17 -O2 -Wall -Wextra demux.cpp -o demux
//   ./demux server, then ./demux send FROM_PORT ADDRESS TO_PORT
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int bound(const char* ip, int port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &one, sizeof one);   // report the destination address
    sockaddr_in a = address(ip, port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    return fd;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int one = 1;

    if (!strcmp(argv[1], "send") && argc == 5) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
        sockaddr_in from = address("0.0.0.0", atoi(argv[2]));
        bind(fd, reinterpret_cast<sockaddr*>(&from), sizeof from);
        sockaddr_in to = address(argv[3], atoi(argv[4]));
        sendto(fd, "hello", 5, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
        return 0;
    }

    int any = bound("0.0.0.0", 5000);
    int web = bound("198.51.100.10", 5000);
    int peer = bound("0.0.0.0", 5000);
    sockaddr_in office = address("203.0.113.2", 6000);
    connect(peer, reinterpret_cast<sockaddr*>(&office), sizeof office);
    int late = bound("0.0.0.0", 5000);
    int local = bound("127.0.0.1", 5002);

    pollfd fds[5] = {{any, POLLIN, 0}, {web, POLLIN, 0}, {peer, POLLIN, 0}, {late, POLLIN, 0}, {local, POLLIN, 0}};
    const char* names[5] = {"any", "web", "peer", "late", "local"};
    while (poll(fds, 5, 1500) > 0) {
        for (int i = 0; i < 5; i++) {
            if (!(fds[i].revents & POLLIN)) continue;
            char data[64], control[64];
            sockaddr_in from{};
            iovec iov{data, sizeof data};
            msghdr msg{};
            msg.msg_name = &from;
            msg.msg_namelen = sizeof from;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control;
            msg.msg_controllen = sizeof control;
            recvmsg(fds[i].fd, &msg, 0);
            in_addr to{};
            for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
                if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO)
                    to = reinterpret_cast<in_pktinfo*>(CMSG_DATA(c))->ipi_addr;
            sockaddr_in me{};
            socklen_t len = sizeof me;
            getsockname(fds[i].fd, reinterpret_cast<sockaddr*>(&me), &len);
            char f[INET_ADDRSTRLEN], t[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, f, sizeof f);
            inet_ntop(AF_INET, &to, t, sizeof t);
            printf("   from %s:%d to %s:%d -> %s\n", f, ntohs(from.sin_port), t, ntohs(me.sin_port), names[i]);
        }
    }
}
```

```bash
#!/bin/bash
# The network of office.sh. The web server opens the five sockets of
# demux.cpp. Datagrams to port 5000 come from the laptop's ports 6000 and
# 6001, which the office router keeps when it translates the address, from
# the web server itself, and as a broadcast from the ISP's router. Then port
# 5002 gets a datagram from the web server itself, one from the laptop and a
# broadcast. Frames reaching the web server are saved in demux.pcap. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash demux.sh
. ./office.sh
ip netns exec web ./demux server & server=$!
./capture web:eth0 3000 demux.pcap & capture=$!
sleep 0.2
echo "== ss -uan on the web server"
ip netns exec web ss -uan | expand | sed 's/^/   /; s/ *$//'
echo "== datagrams"
ip netns exec laptop ./demux send 6000 198.51.100.10 5000
ip netns exec laptop ./demux send 6001 198.51.100.10 5000
ip netns exec web ./demux send 6002 127.0.0.1 5000
ip netns exec isp ./demux send 6003 198.51.100.255 5000
ip netns exec web ./demux send 6004 127.0.0.1 5002
ip netns exec laptop ./demux send 6005 198.51.100.10 5002
ip netns exec isp ./demux send 6006 198.51.100.255 5002
wait $server $capture
echo "== nstat on the web server"
ip netns exec web nstat -az UdpNoPorts UdpIgnoredMulti IcmpOutDestUnreachs | sed 's/^/   /; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra demux.cpp -o demux
unshare --user --map-root-user --net --mount bash demux.sh
# -> == ss -uan on the web server
# ->    State  Recv-Q Send-Q Local Address:Port Peer Address:PortProcess
# ->    UNCONN 0      0            0.0.0.0:5000      0.0.0.0:*
# ->    ESTAB  0      0      198.51.100.10:5000  203.0.113.2:6000
# ->    UNCONN 0      0      198.51.100.10:5000      0.0.0.0:*
# ->    UNCONN 0      0            0.0.0.0:5000      0.0.0.0:*
# ->    UNCONN 0      0          127.0.0.1:5002      0.0.0.0:*
# -> == datagrams
# ->    from 203.0.113.2:6000 to 198.51.100.10:5000 -> peer
# ->    from 203.0.113.2:6001 to 198.51.100.10:5000 -> web
# ->    from 127.0.0.1:6002 to 127.0.0.1:5000 -> late
# ->    from 198.51.100.1:6003 to 198.51.100.255:5000 -> any
# ->    from 198.51.100.1:6003 to 198.51.100.255:5000 -> late
# ->    from 127.0.0.1:6004 to 127.0.0.1:5002 -> local
# -> == nstat on the web server
# ->    #kernel
# ->    IcmpOutDestUnreachs             1                  0.0
# ->    UdpNoPorts                      1                  0.0
# ->    UdpIgnoredMulti                 1                  0.0
```

</details>

Mỗi datagram cho thấy một quy tắc:

- **`peer` nhận datagram từ `203.0.113.2:6000`**, dù `web` bind đúng địa chỉ đích. Socket đã `connect()` tới đúng bên gửi thắng mọi socket khác.
- **Datagram từ port 6001 tới `web`.** Nó không khớp `peer`, và socket bind địa chỉ cụ thể thắng socket bind `0.0.0.0`.
- **Datagram tới `127.0.0.1:5000` tới `late`** chứ không tới `any`, dù hai socket bind giống hệt nhau. Bằng điểm thì socket bind sau thắng.
- **Broadcast tới cả `any` lẫn `late`.** Broadcast không chọn một socket mà được chép cho mọi socket khớp.
- **`local` chỉ nhận datagram gửi tới `127.0.0.1`.** Datagram của laptop tới `198.51.100.10:5002` không tới đâu cả: `UdpNoPorts` tăng 1, và web server gửi một ICMP. Broadcast tới port 5002 cũng không tới đâu, nhưng chỉ `UdpIgnoredMulti` tăng, không có ICMP nào.

Trong output của `ss`, `peer` có địa chỉ local là `198.51.100.10:5000`, dù nó bind `0.0.0.0`. Khi socket `connect()`, kernel điền địa chỉ nguồn mà route chọn vào địa chỉ local ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L64-L70)). Mục 3 cho thấy việc đó đổi chỗ của `peer` trong bảng tìm kiếm.

## 3. Hai lượt tìm

UDP giữ socket trong hai bảng hash ([udp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h#L73-L78)). Bảng `hash` chia socket theo port local. Bảng `hash2` chia theo cặp địa chỉ local và port local. Socket bind `0.0.0.0:5000` nằm ở ô `(0.0.0.0, 5000)`, còn socket bind một địa chỉ cụ thể nằm ở ô của địa chỉ đó. Khi `peer` gọi `connect()`, kernel điền địa chỉ local cho nó rồi chuyển nó sang ô `(198.51.100.10, 5000)`, cạnh `web`.

`__udp4_lib_lookup` tìm socket cho một datagram unicast trong tối đa hai lượt ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L472-L520)):

1. Lượt 1 xét ô của địa chỉ đích và port đích. Thấy socket khớp thì dừng.
2. Lượt 2 xét ô `(0.0.0.0, port đích)`, chỉ khi lượt 1 không thấy socket nào.
3. Không lượt nào thấy socket thì datagram không có nơi nhận (mục 6).

Trong mỗi ô, `udp4_lib_lookup2` chấm điểm từng socket và giữ socket điểm cao nhất ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L423-L467)). Socket thắng thuộc một nhóm `SO_REUSEPORT` thì kernel chọn tiếp một socket trong nhóm ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L446-L455)). Cách chọn đó nằm ở [reuseport.md](../../../socket/reuseport/reuseport.md).

Socket đã `connect()` còn được tìm sớm hơn. Ngay khi tầng IP nhận packet, trước cả lúc tra route cho packet đó, early demux xem socket đầu tiên trong ô có khớp đúng cả bốn giá trị địa chỉ và port không ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2503-L2532)). Khớp thì kernel dùng luôn route mà socket đã giữ, bỏ qua bước tra route ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2534-L2600)).

## 4. Điểm của mỗi socket

`compute_score` cho mỗi socket một số điểm, hay -1 nếu socket không được nhận datagram này ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L366-L408)):

<div align="center">

| Điều kiện | Không khớp | Khớp |
|:---|:---|:---|
| Port local bằng port đích, địa chỉ local bằng địa chỉ của ô | Loại | 2 điểm, hay 1 với socket IPv6 nhận cả IPv4 |
| Socket đã `connect()`: địa chỉ bên kia bằng địa chỉ nguồn | Loại | Thêm 4 |
| Socket đã `connect()`: port bên kia bằng port nguồn | Loại | Thêm 4 |
| Socket gắn với một card mạng bằng `SO_BINDTODEVICE` | Loại nếu khác card nhận | Thêm 4 |
| Datagram trước của socket được xử lý trên chính CPU này | Không thêm | Thêm 1 |

</div>

Socket chưa `connect()` không qua hai dòng giữa, nên không bị loại mà cũng không được thêm điểm. Điểm CPU chỉ có nghĩa với socket đã `connect()`. Kernel chỉ ghi CPU nhận cho socket đã `connect()` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2029-L2035)), còn socket mới tạo mang giá trị -1 ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3497)). Hai socket chưa `connect()` cùng bind một địa chỉ vì vậy luôn bằng điểm.

Bằng điểm thì socket đứng trước trong ô thắng, vì kernel chỉ đổi kết quả khi gặp điểm cao hơn hẳn ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L438)). Socket mới bind được thêm vào đầu ô ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L335-L341)). `late` bind sau `any`, nên đứng trước và nhận datagram tới `127.0.0.1:5000`. Hình dưới chấm điểm cho ba datagram unicast tới port 5000 của lab:

<p align="center">
  <img src="images/demux_scores.svg" alt="Ba cột, mỗi cột một datagram. Datagram từ 203.0.113.2:6000 tới 198.51.100.10:5000: lượt 1 ở ô 198.51.100.10:5000, peer được 2 cộng 4 cộng 4 bằng 10 điểm, web 2 điểm, socket đã connect thắng nên dừng, lượt 2 không được xét, peer nhận. Datagram từ port 6001: ở lượt 1 peer bị loại vì port khác, web 2 điểm, đã có socket nên dừng, web nhận. Datagram từ 127.0.0.1:6002 tới 127.0.0.1:5000: ô 127.0.0.1:5000 trống, lượt 2 ở ô 0.0.0.0:5000 có late bind sau cùng và any, cùng 2 điểm, late đứng đầu ô nên thắng">
</p>

> Hai chương trình bind giống hệt nhau không chia nhau datagram unicast. Chương trình bind sau nhận hết, chương trình kia không nhận gì. Muốn chia datagram cho nhiều socket thì dùng `SO_REUSEPORT`, như [reuseport.md](../../../socket/reuseport/reuseport.md) mục 3 đo.

## 5. Broadcast và multicast

Datagram tới địa chỉ broadcast hay multicast không đi qua hai lượt tìm. UDP duyệt mọi socket trên port đích và chép datagram cho từng socket khớp ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2218-L2286)). Socket khớp khi thỏa cả hai điều kiện ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L566-L584)):

- Socket chưa bind địa chỉ cụ thể, hay bind đúng địa chỉ đích.
- Socket chưa `connect()`, hay `connect()` tới đúng bên gửi.

Trong lab, `web` bind `198.51.100.10` còn `peer` đã `connect()` tới văn phòng, nên chỉ `any` và `late` nhận broadcast.

Với multicast, máy chỉ nhận datagram của nhóm mà card mạng đang tham gia, do một socket nào đó trên máy đã xin vào nhóm. Socket đã tham gia nhóm thì còn phải qua bộ lọc nguồn của nhóm. Socket chưa tham gia vẫn nhận, vì Linux bật `IP_MULTICAST_ALL` cho mọi socket mới ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L364), [igmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/igmp.c#L2658-L2666)). Một socket bind `0.0.0.0` trên port đó vì vậy nhận multicast của mọi nhóm mà máy đang tham gia.

Không socket nào khớp thì UDP bỏ datagram, tăng `UdpIgnoredMulti`, và không gửi ICMP ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2277-L2284)). Đó là quy tắc của RFC 1122 mục 3.2.2: không bao giờ gửi lỗi ICMP cho datagram gửi tới địa chỉ broadcast hay multicast. `icmp_send` cũng tự kiểm lại quy tắc này ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L633-L634)). Nếu không có quy tắc đó, một broadcast tới port không ai nghe sẽ làm mọi máy trong mạng cùng gửi ICMP về một lúc.

## 6. Không có nơi nhận

Datagram unicast không có socket nào nhận đi qua ba bước ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2423-L2441)):

1. **Kiểm checksum trước.** Datagram hỏng bị bỏ im lặng ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2428-L2430)). Một bit lật ở port đích không làm máy nhận gửi ICMP về cho một port mà bên gửi chưa từng dùng.
2. **Tăng `UdpNoPorts`.**
3. **Gửi ICMP destination unreachable, code 3 (port unreachable).** ICMP mang theo header IP và phần đầu của datagram gốc, tổng cộng không quá 576 byte ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L745-L749)).

Hình dưới là capture ở web server. Frame 7 là ICMP trả lời datagram của laptop tới port 5002, và phần chi tiết cho thấy header UDP của datagram gốc nằm ngay trong ICMP:

<p align="center">
  <img src="images/demux_wireshark.svg" alt="Cửa sổ Wireshark mở demux.pcap với filter udp or icmp. Frame 3 và 4 là UDP từ 203.0.113.2 port 6000 và 6001 tới 198.51.100.10 port 5000. Frame 5 là broadcast từ 198.51.100.1 port 6003 tới 198.51.100.255 port 5000. Frame 6 là UDP từ 203.0.113.2 port 6005 tới 198.51.100.10 port 5002. Frame 7 là ICMP Destination unreachable, Port unreachable, từ 198.51.100.10 về 203.0.113.2. Frame 8 là broadcast từ 198.51.100.1 port 6006 tới 198.51.100.255 port 5002, không có ICMP nào sau nó. Phần chi tiết của frame 7 mở Internet Control Message Protocol: Type 3, Code 3, rồi header IPv4 từ 203.0.113.2 tới 198.51.100.10 và header UDP Source Port 6005, Destination Port 5002 của datagram gốc">
</p>

Dịch vụ `local` có chạy, nhưng datagram của laptop không bao giờ tới được nó. Lượt 1 tìm ở ô `(198.51.100.10, 5002)`, lượt 2 ở ô `(0.0.0.0, 5002)`, và cả hai đều trống. Socket bind `127.0.0.1` chỉ nằm ở ô của `127.0.0.1`. `compute_score` cũng loại socket có địa chỉ local khác địa chỉ đích ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L380-L381)).

Máy gửi ICMP còn giới hạn số lỗi nó gửi cho mỗi máy, mặc định 6 lỗi liền nhau rồi 1 lỗi mỗi giây ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L307-L332), [inetpeer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inetpeer.c#L269-L290)). Vì vậy một client gửi dồn dập tới port đóng chỉ nhận về vài ICMP. Note về ICMP sẽ ở `network/network/icmp/`.

## 7. Lỗi ICMP quay về

ICMP port unreachable của mục 6 đi về laptop. Ở đó UDP lại phải tìm socket, lần này cho một lỗi. `__udp4_lib_err` đọc header UDP của datagram gốc trong ICMP, rồi chạy đúng hàm tìm socket của mục 3 với địa chỉ và port đổi chiều ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L713-L715)). Socket được tìm thấy là socket sẽ nhận reply từ đích đó. Đó cũng chính là socket đã gửi datagram, nếu nó còn mở.

UDP đổi type và code của ICMP thành một `errno`, kèm cờ hard hay soft ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L739-L769)). Lỗi destination unreachable được tra trong bảng `icmp_err_convert` ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L113-L181)):

<div align="center">

| ICMP | `errno` | Hard |
|:---|:---|:---:|
| 3/0, network unreachable | `ENETUNREACH` | Không |
| 3/1, host unreachable | `EHOSTUNREACH` | Không |
| 3/2, protocol unreachable | `ENOPROTOOPT` | Có |
| 3/3, port unreachable | `ECONNREFUSED` | Có |
| 3/4, fragmentation needed | `EMSGSIZE` | Có. Socket tắt PMTU discovery thì bỏ qua lỗi này |
| 3/13, administratively prohibited | `EHOSTUNREACH` | Có |
| 11, time exceeded | `EHOSTUNREACH` | Không |
| 12, parameter problem | `EPROTO` | Có |

</div>

Lỗi soft là lỗi có thể tự hết. Comment trên bảng `icmp_err_convert` dẫn RFC 1122 mục 3.2.2.1: network unreachable và host unreachable phải được coi là lỗi tạm thời, vì router có thể đang đổi đường. Port đóng hay bị firewall chặn thì gửi lại vẫn vậy, nên đó là lỗi hard.

Ứng dụng có thấy lỗi này hay không, và thấy ở lần gọi nào, phụ thuộc vào trạng thái của socket và option `IP_RECVERR`. Phần đó nằm ở [error.md](../../../socket/error/error.md) mục 4.

## 8. Sai lầm thường gặp

1. **Bind dịch vụ vào `127.0.0.1` rồi chờ datagram từ mạng.** Socket chỉ khớp datagram gửi tới đúng địa chỉ nó bind. Datagram tới địa chỉ của card mạng bị coi như không ai nhận, và bên gửi nhận ICMP port unreachable (mục 6).
2. **Nghĩ socket bind địa chỉ cụ thể luôn thắng socket bind `0.0.0.0`.** Socket đã `connect()` tới đúng bên gửi thắng cả nó (mục 2, 4).
3. **Nghĩ hai socket bind giống hệt nhau sẽ chia nhau datagram.** Socket bind sau nhận hết datagram unicast. Chỉ broadcast và multicast tới cả hai (mục 4, 5).
4. **Chờ ICMP báo lỗi khi gửi broadcast hay multicast.** Không máy nào được trả ICMP cho chúng, và máy nhận chỉ tăng `UdpIgnoredMulti` (mục 5).
5. **Nghĩ socket chỉ nhận multicast của nhóm mà chính nó tham gia.** Mặc định, socket bind `0.0.0.0` nhận multicast của mọi nhóm mà máy đang tham gia trên port đó (mục 5).
6. **Đọc `UdpNoPorts` như số datagram mất vì ứng dụng nhận chậm.** Bộ đếm này chỉ đếm datagram không có socket nào nhận (mục 6). Datagram bị bỏ vì hàng đợi của socket đầy được đếm ở `UdpRcvbufErrors`.
7. **Mong một ICMP cho mỗi datagram gửi tới port đóng.** Máy nhận giới hạn tốc độ gửi ICMP, nên chỉ vài datagram đầu được báo lỗi (mục 6).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Thứ tự tìm socket cho unicast | Ô `(địa chỉ đích, port)`, rồi ô `(0.0.0.0, port)` |
| Điểm của một socket | 2 cho socket IPv4; thêm 4 nếu địa chỉ bên kia khớp, 4 nếu port bên kia khớp, 4 nếu card mạng khớp; thêm 1 nếu đúng CPU |
| Hai socket bằng điểm | Socket bind sau thắng |
| Broadcast, multicast | Chép cho mọi socket khớp. Không ai nhận thì tăng `UdpIgnoredMulti`, không gửi ICMP |
| Multicast tới socket chưa tham gia nhóm | Vẫn tới, vì `IP_MULTICAST_ALL` bật mặc định |
| Unicast không ai nhận | Tăng `UdpNoPorts`, gửi ICMP 3/3 |
| Socket đang nghe trên máy | `ss -uan` |
| Bộ đếm | `nstat -az UdpNoPorts UdpIgnoredMulti IcmpOutDestUnreachs` |

</div>

- Mỗi datagram unicast tới đúng một socket, chọn theo socket mô tả datagram cụ thể nhất.
- Địa chỉ local của socket phải khớp đúng địa chỉ đích, hoặc là `0.0.0.0`.
- ICMP port unreachable mang header của datagram gốc, nên máy gửi biết lỗi thuộc socket nào.

## 10. Nguồn tham khảo

- J. Postel, RFC 768, *User Datagram Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc768)
- J. Postel, RFC 792, *Internet Control Message Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc792)
- R. Braden, RFC 1122, *Requirements for Internet Hosts, Communication Layers*, mục 3.2.2 về khi nào không gửi ICMP và mục 3.2.2.1 về lỗi tạm thời. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- Linux v6.8: [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`include/net/udp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h), [`net/ipv4/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c), [`net/ipv4/icmp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c), [`net/ipv4/igmp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/igmp.c), [`net/ipv4/inetpeer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inetpeer.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c).
- Man page [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
