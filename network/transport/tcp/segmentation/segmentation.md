# Cắt luồng byte thành segment (TCP segmentation)

> Đọc sau [tcp.md](../tcp.md) mục 2 về luồng byte và mục 3 về header. Note này đi theo một lần `send()` từ ứng dụng xuống tới dây: kernel chọn kích thước segment thế nào, cắt luồng byte ở những bước nào, dựng header TCP lúc nào, và ai cắt lần cuối. Khái niệm TSO và GSO có ở [tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 7.2. Khi nào một segment nhỏ được phép đi nằm ở [nagle.md](../nagle/nagle.md).
>
> Điều đáng ngạc nhiên nhất: TCP không tự cắt dữ liệu thành từng segment 1448 byte. Trong lab ở mục 2, một lần `send()` 10000 byte rời TCP thành bốn gói, ba gói 2896 byte và một gói 1312 byte, mỗi gói chỉ có một header TCP. Bảy segment trên dây chỉ xuất hiện ở bước cuối, khi GSO hay card mạng chép header cho từng segment (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Ứng dụng ghi luồng byte, không ghi segment. Kernel cắt luồng đó ba lần: khi chép vào hàng đợi gửi, khi chọn mỗi gói chở bao nhiêu theo cwnd, tốc độ gửi và cửa sổ nhận, rồi lần cuối thành các segment vừa MSS. Header TCP được dựng một lần cho cả gói ở lần cắt thứ hai. Lần cắt cuối chép header đó cho từng segment rồi sửa số thứ tự.

- **Là gì**: phần đường gửi của TCP biến byte ứng dụng ghi thành các segment, mỗi segment chở không quá MSS (Maximum Segment Size) byte dữ liệu (RFC 9293 mục 3.7.1).
- **Để làm gì**: để mỗi segment vừa một packet IP trên đường mà không phải phân mảnh ([packet.md](../../../foundation/packet/packet.md) mục 5), và để TCP đánh số, gửi lại, điều tiết từng phần nhỏ của luồng.
- **Vì sao cắt muộn**: xử lý một gói 64 KiB một lần tốn ít CPU hơn xử lý 45 segment riêng. Card mạng có TSO làm nốt việc cắt, nên CPU không phải làm.

## 2. Kích thước segment

Mỗi bên báo trong SYN một con số MSS: số byte dữ liệu lớn nhất nó muốn nhận trong một segment. Theo RFC 6691 mục 2, con số này bằng MTU trừ header IP và header TCP cố định, không trừ option: 1500 - 20 - 20 = 1460. Nếu SYN không có option này, bên kia phải coi MSS là 536 (RFC 9293 mục 3.7.1). Bên gửi tính MSS thật theo bốn bước ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1742-L1772)):

1. Lấy path MTU trừ 40 byte header cố định.
2. Không vượt quá MSS bên kia báo trong SYN, và giá trị `TCP_MAXSEG` nếu ứng dụng có đặt.
3. Trừ các option có trong mọi segment. Với Timestamps, đó là 12 byte, nên còn 1448.
4. Segment nào mang thêm option, như khối SACK, thì chở ít dữ liệu hơn đúng chừng đó ([L1852-L1881](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1852-L1881)).

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Web server gửi 10000 byte bằng một lần `send()`, bốn lần: cấu hình mặc định, tắt Timestamps ở laptop, laptop đặt `TCP_MAXSEG` 1000, và bỏ độ trễ WAN. Script capture ở cả web server lẫn laptop. Cổng LAN của router chỉ nhận gói một segment (`gso_max_segs` 1), lý do ở mục 4. Server in MSS mà kernel dùng, và số segment dữ liệu TCP đếm được cho lần `send()` đó.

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

```cpp
// The server sends SIZE bytes with one send() call. After the client has read
// everything, the server prints the MSS its kernel used and how many data
// segments TCP counted for that one call. With "maxseg N" the client asks for
// an MSS of N bytes before it connects. The client reads everything.
//   g++ -std=c++17 -O2 -Wall -Wextra segs.cpp -o segs
//   ./segs server 198.51.100.10 10000    and    ./segs client 198.51.100.10 [maxseg N]
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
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
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (!strcmp(argv[1], "client")) {
        if (argc == 5 && !strcmp(argv[3], "maxseg")) {
            int mss = atoi(argv[4]);
            setsockopt(fd, IPPROTO_TCP, TCP_MAXSEG, &mss, sizeof mss);
        }
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        static char buf[1 << 16];
        while (recv(fd, buf, sizeof buf, 0) > 0) {
        }
        return 0;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    std::vector<char> data(atol(argv[3]), 'x');
    send(conn, data.data(), data.size(), 0);
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                     // the client has everything and closes
    tcp_info info{};
    socklen_t len = sizeof info;
    getsockopt(conn, IPPROTO_TCP, TCP_INFO, &info, &len);
    printf("   server: mss %u, one send() of %zu bytes, %u data segments\n", info.tcpi_snd_mss, data.size(),
           info.tcpi_data_segs_out);
}
```

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# router's LAN port takes one segment per packet, so the router's kernel cuts
# bigger packets with GSO, as a host does for a network card without TSO. The
# web server sends 10000 bytes with one send() call four times: as configured,
# with timestamps off on the laptop, with the laptop asking for an MSS of 1000
# bytes, and without the WAN delay. Frames are saved at the web server
# (web_ts.pcap ...) and at the laptop (laptop_ts.pcap ...). Needs no root:
#   unshare --user --map-root-user --net --mount bash segs.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms limit 10000
ip -n router link set eth0 gso_max_segs 1
run() {                                       # $1: name of the run, then the client's arguments
    name=$1
    shift
    ./capture web:eth0 1000 web_$name.pcap & web=$!
    ./capture laptop:eth0 1000 laptop_$name.pcap & laptop=$!
    sleep 0.2
    ip netns exec web ./segs server 198.51.100.10 10000 & server=$!
    sleep 0.2
    ip netns exec laptop ./segs client 198.51.100.10 "$@"
    wait $server $web $laptop
}
echo "== timestamps on, the default"
run ts
echo "== timestamps off on the laptop"
ip netns exec laptop sysctl -qw net.ipv4.tcp_timestamps=0
run nots
ip netns exec laptop sysctl -qw net.ipv4.tcp_timestamps=1
echo "== the laptop asks for an MSS of 1000 bytes"
run maxseg maxseg 1000
echo "== no delay on the WAN link"
ip netns exec router tc qdisc del dev eth1 root
ip netns exec isp tc qdisc del dev eth0 root
run lan
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra segs.cpp -o segs
unshare --user --map-root-user --net --mount bash segs.sh
# -> == timestamps on, the default
# ->    server: mss 1448, one send() of 10000 bytes, 7 data segments
# -> == timestamps off on the laptop
# ->    server: mss 1460, one send() of 10000 bytes, 7 data segments
# -> == the laptop asks for an MSS of 1000 bytes
# ->    server: mss 988, one send() of 10000 bytes, 11 data segments
# -> == no delay on the WAN link
# ->    server: mss 1448, one send() of 10000 bytes, 7 data segments
```

</details>

Số liệu từ capture ở laptop, ba lần chạy đầu:

<div align="center">

| Lần chạy | MSS trong SYN của laptop | Header TCP của segment dữ liệu | MSS bên gửi | Segment tới laptop |
|:---|---:|---:|---:|:---|
| Mặc định | 1460 | 32 byte | 1448 | 6 × 1448 + 1312 |
| Tắt Timestamps | 1460 | 20 byte | 1460 | 6 × 1460 + 1240 |
| `TCP_MAXSEG` 1000 | 1000 | 32 byte | 988 | 10 × 988 + 120 |

</div>

- **Option MSS không trừ option TCP.** Hai lần chạy đầu đều báo 1460. Chỉ khi không có Timestamps, segment mới chở đủ 1460 byte.
- **Bên gửi theo MSS nhỏ hơn của hai bên.** Web server báo 1460 trong SYN-ACK, nhưng gửi cho laptop theo con số 1000 mà laptop báo. Trừ 12 byte Timestamps, còn 988.
- **Mỗi frame vừa đúng MTU.** Ở lần mặc định, mỗi frame dài 14 + 20 + 32 + 1448 = 1514 byte: header Ethernet, IP, TCP và dữ liệu.

> Path MTU nhỏ hơn 1500 thì MSS cũng nhỏ theo, nhưng kernel chỉ biết khi có ICMP báo về ([packet.md](../../../foundation/packet/packet.md) mục 6.1). Vì vậy router có link MTU nhỏ, như link PPPoE hay đường hầm VPN, thường kẹp MSS (MSS clamping): sửa option MSS trong SYN và SYN-ACK đi qua nó, để hai đầu chọn MSS nhỏ ngay từ lúc bắt tay (packet.md mục 6.2).

## 3. Đường gửi trong kernel

TCP cắt luồng byte hai lần trước khi giao cho IP, và dựng header một lần cho mỗi gói, không phải cho mỗi segment.

### 3.1. Bốn bước của đường gửi

Hình dưới theo lần chạy mặc định của lab ở mục 2, từ lúc web server gọi `send()` tới khi segment ra dây:

<p align="center">
  <img src="images/send_path.svg" alt="Năm bước. Bước 1, send() chép 10000 byte vào một skb seq 1 tới 10000, chưa có header. Bước 2, tcp_write_xmit cắt skb thành bốn gói 2896, 2896, 2896 và 1312 byte, mỗi gói tối đa 2 segment, bốn gói đi liền nhau không chờ ACK. Bước 3, __tcp_transmit_skb dựng header TCP 32 byte cho gói đầu: port 9000 tới 49982, seq 1, ack 1, cờ PSH ACK, window 65280, Timestamps, checksum chưa tính xong. Bước 4, ip_queue_xmit thêm header IP 20 byte, IP ID 0xef4c, gso_size 1448, gso_segs 2, thành gói 2962 byte trong capture ở web server. Bước 5, GSO hay TSO cắt gói thành 2 segment 1448 byte, mỗi segment có bản sao header: seq 1 với ID 0xef4c, seq 1449 với ID 0xef4d và cờ PSH">
</p>

1. **`send()` chép dữ liệu vào hàng đợi gửi** ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1134-L1170)). Dữ liệu được chép vào bộ đệm skb ([sk_buff.md](../../../foundation/buffer/sk_buff/sk_buff.md)) ở cuối hàng đợi. Mỗi skb chứa tối đa `size_goal` byte: nhỏ hơn giữa giới hạn GSO của interface, gần 64 KiB, và nửa cửa sổ lớn nhất bên kia từng báo, làm tròn xuống theo MSS ([L897-L919](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L897-L919), [tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L662-L682)). Laptop báo cửa sổ 64256 byte, nên `size_goal` là 22 × 1448 = 31856, và cả 10000 byte nằm trong một skb. Skb nhận số thứ tự ngay lúc này ([L662-L677](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L662-L677)). Khi `send()` kết thúc, skb cuối được đặt cờ PSH, trừ khi có `MSG_MORE` ([L705-L715](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L705-L715)).
2. **`tcp_write_xmit` cắt theo hạn mức gửi** ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2724-L2799)). Kernel lấy skb ở đầu hàng đợi, tính xem gói sắp gửi được chở bao nhiêu segment (mục 3.2), rồi tách phần thừa thành skb mới ([L2769-L2779](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2769-L2779)). Skb mới được xét ở vòng lặp kế tiếp. Ở lần chạy mặc định, mỗi gói chở 2 segment, nên skb 10000 byte thành bốn gói. Cwnd ban đầu 10 segment đủ cho cả 7, nên bốn gói đi liền nhau mà không chờ ACK.
3. **`__tcp_transmit_skb` dựng header TCP** ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1281-L1464)). Kernel clone skb, để bản gốc ở lại hàng đợi gửi lại ([retransmission.md](../retransmission/retransmission.md) mục 2). Rồi nó dùng `skb_push` thêm header 32 byte trước dữ liệu của bản clone ([sk_buff.md](../../../foundation/buffer/sk_buff/sk_buff.md) mục 3), và điền port, seq, ack, cờ, window và option ([L1364-L1408](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1364-L1408)). Field checksum chỉ chứa tổng của pseudo-header, phần còn lại để GSO hay card mạng tính ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L649-L656)). Kernel cũng ghi `gso_size` 1448 và `gso_segs` 2 vào skb ([L1450-L1452](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1450-L1452)).
4. **`ip_queue_xmit` thêm header IP** ([L1462-L1464](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1462-L1464)). Gói 2962 byte trong capture ở web server là skb này cộng header Ethernet: 14 + 20 + 32 + 2896 byte. Gói giữ trước một IP ID cho mỗi segment của nó ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L528-L529)), nên bốn gói mang ID 0xef4c, 0xef4e, 0xef50 và 0xef52.

Hai hệ quả cho người viết ứng dụng:

- **Một lần `send()` không phải một segment.** 10000 byte thành bốn gói và bảy segment. Ngược lại, lần ghi nhỏ được nối vào skb cuối nếu skb đó chưa gửi đi ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1137-L1141)), nên hai lần ghi có thể đi chung một segment, như cách dùng `MSG_MORE` ở [nagle.md](../nagle/nagle.md) mục 4.
- **Gói nhiều segment luôn mang cờ PSH** ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1328-L1337)). Kernel làm vậy để bên nhận gộp gói (GRO) xong sớm hơn. Trong lab, ba gói đầu mang PSH vì quy tắc này, còn gói cuối mang PSH vì nó kết thúc lần `send()`.

### 3.2. Số segment trong một gói

Ở bước 2, mỗi gói chở số segment nhỏ nhất trong ba giới hạn ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2724-L2779)):

- **Cwnd**: không quá phần cwnd còn trống, và không quá nửa cwnd, "để luôn có ít nhất hai gói GSO trên đường" ([L2088-L2092](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2088-L2092)).
- **Tốc độ gửi**: không quá lượng dữ liệu đi hết khoảng 1 ms ở tốc độ pacing, và không dưới 2 segment (`tcp_min_tso_segs`). Khi RTT nhỏ, kernel cộng thêm tới 64 KiB, giảm một nửa sau mỗi 512 µs RTT ([L1991-L2020](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1991-L2020)).
- **Cửa sổ nhận**: không quá phần cửa sổ bên nhận còn trống ([L2048-L2057](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2048-L2057)).

Pacing là giãn các gói của một kết nối ra theo thời gian thay vì gửi dồn, và có note riêng ở [pacing.md](../pacing/pacing.md). Ở đây chỉ cần tốc độ pacing mà TCP ước lượng. Trong slow start, tốc độ đó bằng 2 × cwnd × MSS / RTT, và được tính ngay khi bắt tay xong ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L929-L961), [L6747-L6748](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L6747-L6748)). Hai lần chạy cùng MSS 1448 của lab cho thấy giới hạn nào quyết định:

<div align="center">

| Lần chạy | RTT | Gói dữ liệu rời web server | Giới hạn quyết định |
|:---|---:|:---|:---|
| Mặc định | 20 ms | 2896, 2896, 2896 và 1312 byte | Tốc độ gửi, 2 segment |
| Bỏ độ trễ WAN | dưới 0.1 ms | 7240 và 2760 byte | Nửa cwnd, 5 segment |

</div>

- **RTT 20 ms.** Tốc độ pacing lúc đầu là 2 × 10 × 1448 byte trong 20 ms, khoảng 1.4 MB/s. Trong 1 ms, tốc độ đó chưa gửi hết một segment, nên mỗi gói nhận mức tối thiểu 2 segment.
- **RTT gần 0.** Phần cộng thêm cho RTT nhỏ nâng giới hạn tốc độ lên gần 64 KiB, tức 45 segment. Giới hạn nhỏ nhất còn lại là nửa cwnd ban đầu, 5 segment.

> Khi kết nối chạy lâu hơn, cwnd và tốc độ pacing tăng, nên mỗi gói chở nhiều segment hơn, tới giới hạn GSO gần 64 KiB.

## 4. Lần cắt cuối bằng GSO và TSO

Gói 2962 byte vẫn lớn hơn MTU 1500. Lần cắt cuối xảy ra khi gói tới interface ra ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L3612-L3634)):

- **Card mạng có TSO** nhận nguyên gói, tự cắt, và tự tính checksum cho từng segment. CPU không làm gì thêm.
- **Interface không nhận được gói lớn**, vì không có TSO hay vì `gso_max_segs` nhỏ hơn số segment trong gói ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L3465-L3475)). Khi đó kernel cắt bằng phần mềm (GSO) ngay trước driver.

GSO cắt dữ liệu theo `gso_size`, rồi sửa từng bản header:

- **Header IP**: tổng độ dài của từng segment, IP ID tăng dần, checksum IP tính lại ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1428-L1460)).
- **Header TCP**: seq của mỗi segment cộng thêm `gso_size`. PSH và FIN chỉ giữ ở segment cuối, CWR chỉ giữ ở segment đầu, và checksum được hoàn tất cho từng segment ([tcp_offload.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_offload.c#L125-L145)).

Trong lab, veth chuyển nguyên gói lớn sang namespace bên kia, nên không ai cắt ([tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 7.2). Cổng LAN của router được đặt `gso_max_segs` 1, nên kernel của router cắt gói bằng đúng hàm GSO mà máy gửi dùng khi card mạng không có TSO. Hình dưới là hai đầu của lần chạy mặc định:

<p align="center">
  <img src="images/gso_wireshark.svg" alt="Hai cửa sổ Wireshark. web_ts.pcap ở web server có bốn frame dữ liệu: ba frame 2962 byte với IP ID 0xef4c, 0xef4e, 0xef50, seq 1, 2897, 5793, Len 2896, và một frame 1378 byte với IP ID 0xef52, seq 8689, Len 1312, cả bốn mang PSH ACK. laptop_ts.pcap ở laptop có bảy frame dữ liệu 1514 byte, trừ frame cuối 1378 byte, IP ID 0xef4c tới 0xef52, seq 1, 1449, 2897, 4345, 5793, 7241, 8689, PSH ở segment seq 1449, 4345, 7241 và 8689">
</p>

- **Ở web server có bốn gói**, ba gói 2896 byte và một gói 1312 byte, gói nào cũng mang cờ PSH.
- **Ở laptop có bảy segment.** Seq tăng đúng 1448 mỗi segment, và IP ID chạy liền từ 0xef4c tới 0xef52. GSO dùng đúng các ID mà mỗi gói đã giữ trước ở bước 4 của mục 3.1.
- **PSH chỉ còn ở segment cuối của mỗi gói**: seq 1449, 4345, 7241 và 8689. Laptop thấy bốn cờ PSH cho một lần `send()`.
- **Bảy segment cũng là con số server báo ở mục 2.** Kernel cộng số segment của mỗi gói vào bộ đếm ngay trước khi giao gói cho IP ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1438-L1442)), nên bộ đếm không phụ thuộc vào nơi cắt gói.

> Capture ở máy gửi thấy gói trước lần cắt cuối, nên hay có frame lớn hơn MTU và checksum TCP sai. Muốn thấy segment thật trên dây, hãy capture ở một thiết bị ở giữa, hay tắt offload như [tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 7.2 hướng dẫn.

## 5. Sai lầm thường gặp

1. **Coi một lần `send()` là một segment.** 10000 byte thành bảy segment, còn hai lần ghi nhỏ có thể đi chung một segment (mục 3.1).
2. **Tính dữ liệu mỗi segment bằng MTU - 40.** Với Timestamps, mỗi segment chỉ chở 1448 byte (mục 2).
3. **Coi frame lớn hơn MTU trong capture ở máy gửi là lỗi MTU.** Đó là gói trước GSO hay TSO, chưa phải thứ đi trên dây (mục 4).
4. **Coi cờ PSH là ranh giới message.** Một lần `send()` trong lab tới laptop với bốn cờ PSH (mục 4).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| MSS báo trong SYN | MTU - 40, tức 1460 với MTU 1500 |
| MSS khi SYN không có option MSS | 536 |
| Dữ liệu mỗi segment khi có Timestamps | 1448 byte |
| Xem MSS của một kết nối | `ss -ti`: `mss`, `advmss`, `rcvmss` |
| Đặt MSS cho một socket | `setsockopt(fd, IPPROTO_TCP, TCP_MAXSEG, ...)` trước `connect()` |
| Số segment TCP đã gửi | `TCP_INFO`: `tcpi_data_segs_out` |
| Số segment tối thiểu mỗi gói | `net.ipv4.tcp_min_tso_segs`, mặc định 2 |
| Giới hạn số segment mỗi gói GSO của một interface | `ip link set dev <dev> gso_max_segs <n>` |
| Lọc segment có dữ liệu trong Wireshark | `tcp.len > 0` |

</div>

- MSS bằng MTU trừ 40, rồi trừ tiếp option có trong mọi segment.
- TCP gom byte vào skb theo `size_goal`, cắt skb thành gói theo cwnd, tốc độ pacing và cửa sổ nhận, rồi dựng một header cho mỗi gói.
- Lần cắt thành từng segment xảy ra ở GSO hay ở card mạng, kèm việc chép và sửa header cho từng segment.

## 7. Nguồn tham khảo

- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol*, mục 3.7.1 (Maximum Segment Size Option). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- D. Borman, RFC 6691, *TCP Options and Maximum Segment Size (MSS)*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6691)
- Linux v6.8: [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1038) (`tcp_sendmsg_locked`), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2700) (`tcp_write_xmit`, `__tcp_transmit_skb`, MSS), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L929) (`tcp_update_pacing_rate`), [`net/ipv4/tcp_offload.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_offload.c#L56) (GSO cho TCP), [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1367) (GSO cho IP), [`net/core/dev.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L3612) (`validate_xmit_skb`).
- Tài liệu kernel, [Segmentation Offloads](https://docs.kernel.org/networking/segmentation-offloads.html).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_MAXSEG`, `TCP_INFO`), [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html) (`gso_max_segs`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
