# Gửi lại trong TCP (TCP retransmission)

> Đọc sau [tcp.md](../tcp.md) và [connection.md](../connection/connection.md) mục 2. Note này đi qua toàn bộ cơ chế gửi lại của Linux: bên gửi ghi gì cho từng segment, bên nhận báo mất bằng gì, ba cách kernel kết luận một segment đã mất, RTO được tính thế nào, và cách kernel nhận ra mình đã gửi lại thừa. Mất SYN lúc bắt tay nằm ở connection.md mục 2.2. Chi tiết của SACK nằm ở [sack.md](../sack/sack.md). Cách TCP giảm tốc độ sau khi mất nằm ở [congestion.md](../congestion/congestion.md).
>
> Điều đáng ngạc nhiên nhất: Linux không đếm ACK lặp. Nó đếm segment được SACK và so thời gian. Mất segment thứ 50 trong 100 segment thì được gửi lại sau 20.1 ms. Mất segment thứ 98 thì sau 29.2 ms, chỉ vì phía sau nó còn hai segment (mục 4.2). Còn RTO trên đường có RTT 20 ms là 221 ms, không phải 200 ms (mục 6.1).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8 với HZ=1000, g++ 11.4, glibc 2.35, iproute2 5.15, iptables 1.8.7 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Bên gửi giữ mọi segment chưa được ACK, kèm vài cờ cho biết segment đó đã được SACK, bị coi là mất, hay đã được gửi lại. Mỗi ACK cập nhật các cờ đó. Linux kết luận một segment đã mất theo ba cách: một segment gửi sau nó đã tới nơi từ đủ lâu (RACK), một probe ở cuối lượt gửi cho thấy nó mất (TLP), hoặc quá RTO mà không có ACK nào. Cách đầu tốn khoảng một RTT, hai cách sau tốn hơn 200 ms.

- **Là gì**: phần của TCP giữ dữ liệu chưa được ACK, phát hiện segment mất và gửi lại nó (RFC 9293, RFC 6298, RFC 8985). Bên nhận góp phần bằng ACK cộng dồn, SACK và DSACK.
- **Để làm gì**: để luồng byte tới đủ và đúng thứ tự trên một tầng IP có thể làm mất, lặp hay đảo thứ tự packet ([ip.md](../../../network/ip/ip.md) mục 2.2).
- **Vì sao không gửi lại ngay khi ACK chậm**: packet có thể chỉ tới chậm hay sai thứ tự. Gửi lại thừa tốn băng thông, làm đường đang nghẽn càng nghẽn, và làm cwnd giảm oan. TCP chờ bằng chứng rồi mới gửi lại, và rút lại quyết định khi bằng chứng hóa ra sai (mục 7).

## 2. Hàng đợi gửi lại

### 2.1. Cờ và bộ đếm của từng segment

Mỗi segment đã gửi mà chưa được ACK cộng dồn nằm trong hàng đợi gửi lại (retransmission queue) của socket, sắp theo sequence. Linux ghi cho mỗi segment thời điểm gửi gần nhất và ba cờ ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L908-L913)):

<div align="center">

| Cờ | Bật khi | Tắt khi |
|:---|:---|:---|
| `TCPCB_SACKED_ACKED` | Một khối SACK phủ segment | ACK cộng dồn xóa segment khỏi hàng đợi |
| `TCPCB_LOST` | Thuật toán phát hiện mất kết luận segment đã mất | Segment được SACK, hay được undo (mục 7) |
| `TCPCB_SACKED_RETRANS` | Segment được gửi lại | Bản gửi lại được SACK, hay cũng bị coi là mất |

</div>

Bản gửi lại cũng có thể mất. Khi đó Linux tắt cờ `TCPCB_SACKED_RETRANS`, tăng bộ đếm `TCPLostRetransmit`, và segment lại chờ được gửi lại lần nữa ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1118-L1140)).

Bốn bộ đếm tóm tắt cả hàng đợi. Chương trình đọc được chúng qua `TCP_INFO`, và `ss -ti` cũng in ra:

<div align="center">

| Bộ đếm trong kernel | Trường của `tcp_info` | Ý nghĩa |
|:---|:---|:---|
| `packets_out` | `tcpi_unacked` | Segment đã gửi, chưa được ACK cộng dồn |
| `sacked_out` | `tcpi_sacked` | Trong số đó, số đã được SACK |
| `lost_out` | `tcpi_lost` | Trong số đó, số bị coi là mất |
| `retrans_out` | `tcpi_retrans` | Bản gửi lại đang trên đường |

</div>

Từ bốn số đó, kernel tính số segment thật sự còn trên đường. RFC 6675 gọi con số này là pipe ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1253-L1256)):

$$
\texttt{in\_flight} = \texttt{packets\_out} - \texttt{sacked\_out} - \texttt{lost\_out} + \texttt{retrans\_out}
$$

Bên gửi chỉ gửi thêm khi `in_flight` nhỏ hơn cwnd. Segment đã được SACK hay bị coi là mất không còn chiếm chỗ trên đường, nên bên gửi vẫn gửi tiếp được trong lúc ACK cộng dồn đứng yên. Hình dưới là hàng đợi của web server trong lab ở mục 4.3, đúng lúc nó vào trạng thái Recovery:

<p align="center">
  <img src="images/rtx_queue.svg" alt="Hàng đợi gửi lại chia thành bốn khối. Segment 1 tới 99 đã được ACK và đã xóa. Segment 100 có cờ LOST và SACKED_RETRANS, bắt đầu ở snd_una 143353. Segment 101 tới 103 có cờ SACKED_ACKED, kết thúc ở SACK cao nhất 149145. Segment 104 tới 174 chưa có tin gì, kết thúc ở snd_nxt 251953. Bốn bộ đếm packets_out 75, sacked_out 3, lost_out 1, retrans_out 1, nên đang trên đường là 75 trừ 3 trừ 1 cộng 1 bằng 72, đúng bằng cwnd 72">
</p>

### 2.2. Trạng thái của bên gửi

Ngoài cờ của từng segment, kết nối có một trạng thái chung, đọc được qua `tcpi_ca_state` ([uapi tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/tcp.h#L185-L218)):

<div align="center">

| Trạng thái | Nghĩa | Vào khi |
|:---|:---|:---|
| Open | Không có gì bất thường | Mặc định, và khi phục hồi xong |
| Disorder | Có SACK hay ACK lặp, chưa kết luận mất | ACK đầu tiên báo có lỗ hổng |
| CWR | Đang giảm cwnd mà không gửi lại | Nhận ECN, hàng đợi trên máy gửi đầy, hay probe của TLP sửa được mất |
| Recovery | Phục hồi nhanh, gửi lại theo nhịp ACK | Có segment bị đánh dấu mất trong lúc ACK vẫn về |
| Loss | Phục hồi sau timeout | RTO hết hạn |

</div>

Trạng thái quyết định kernel làm gì với mỗi ACK tới ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2999-L3117)). Mục 4.3 và mục 7 cho thấy kết nối đi qua các trạng thái này, đọc từ `TCP_INFO`.

## 3. Vị trí của segment mất

Chỗ mất quyết định cơ chế nào được dùng. Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Web server gửi 100 segment đầy, 144 800 byte, tới laptop năm lần. Router nhà mạng lần lượt không bỏ gì, bỏ segment thứ 50, thứ 98, thứ 100, rồi bỏ cả segment thứ 100 lẫn lần gửi lại đầu tiên của nó. Mỗi lần chạy, script in thời gian tải ở laptop và các bộ đếm TCP của server.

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
// The server sends SIZE bytes on one connection and closes. The client reads
// everything, optionally after a pause, and prints how long it took. The
// server prints how long its one send() call blocked.
//   g++ -std=c++17 -O2 -Wall -Wextra bulk.cpp -o bulk
//   ./bulk server 198.51.100.10 144800    and    ./bulk client 198.51.100.10 [pause_ms]
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (!strcmp(argv[1], "server")) {
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        listen(fd, 1);
        int conn = accept(fd, nullptr, nullptr);
        std::vector<char> data(atol(argv[3]), 'x');
        auto t0 = std::chrono::steady_clock::now();
        send(conn, data.data(), data.size(), 0);  // returns once the last byte is in the send buffer
        printf("   server: send() of %zu bytes returned after %.0f ms\n", data.size(), ms_since(t0));
        shutdown(conn, SHUT_WR);
        char c;
        recv(conn, &c, 1, 0);                     // wait until the client has everything and closes
        close(conn);
        return 0;
    }

    auto t0 = std::chrono::steady_clock::now();
    connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    if (argc == 4) usleep(atoi(argv[3]) * 1000);  // the application is busy and does not read
    static char buf[1 << 16];
    long total = 0;
    for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;) total += n;
    printf("   client: %ld bytes in %.1f ms\n", total, ms_since(t0));
    close(fd);
}
```

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# web server sends 100 full segments (144 800 bytes) to the laptop five times.
# The ISP's router drops nothing, the 50th segment, the 98th, the last one, or
# the last one and its first resend. Frames are saved at the server: none.pcap,
# mid.pcap, late.pcap, tail.pcap, tail2.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash loss.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
drop() {                                      # drop the n-th full-size packet from the web server, once
    ip netns exec isp iptables -A FORWARD -i eth1 -m length --length 1500 \
        -m statistic --mode nth --every 1000000 --packet $(($1 - 1)) -j DROP
}
moved() {                                     # TCP counters of the web server that changed since the last call
    ip netns exec web env NSTAT_HISTORY=/run/web.nstat nstat "$@" |
        awk 'NR > 1 {printf "%s%s +%s", (NR > 2 ? ", " : ""), $1, $2}'
}
run() {                                       # $1: file for the capture at the server
    ./capture web:eth0 1200 $1 & capture=$!
    sleep 0.2
    ip netns exec web ./bulk server 198.51.100.10 144800 > /dev/null & server=$!
    sleep 0.3
    ip netns exec laptop ./bulk client 198.51.100.10
    wait $server $capture
    echo "   web: $(moved TcpRetransSegs TcpExtTCPSackRecovery TcpExtTCPLossProbes TcpExtTCPTimeouts)"
    ip netns exec isp iptables -F FORWARD
}
moved -n
echo "== no loss"
run none.pcap
echo "== the 50th segment is lost"
drop 50
run mid.pcap
echo "== the 98th segment is lost, only two segments follow it"
drop 98
run late.pcap
echo "== the 100th segment, the last one, is lost"
drop 100
run tail.pcap
echo "== the last segment and its first resend are lost"
drop 100; drop 100
run tail2.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra bulk.cpp -o bulk
unshare --user --map-root-user --net --mount bash loss.sh
# -> == no loss
# ->    client: 144800 bytes in 120.8 ms
# ->    web:
# -> == the 50th segment is lost
# ->    client: 144800 bytes in 120.9 ms
# ->    web: TcpRetransSegs +1, TcpExtTCPSackRecovery +1
# -> == the 98th segment is lost, only two segments follow it
# ->    client: 144800 bytes in 130.7 ms
# ->    web: TcpRetransSegs +1, TcpExtTCPSackRecovery +1
# -> == the 100th segment, the last one, is lost
# ->    client: 144800 bytes in 350.7 ms
# ->    web: TcpRetransSegs +1, TcpExtTCPLossProbes +1
# -> == the last segment and its first resend are lost
# ->    client: 144800 bytes in 570.3 ms
# ->    web: TcpRetransSegs +2, TcpExtTCPTimeouts +1, TcpExtTCPLossProbes +1
```

</details>

Thời điểm gửi lại đo từ capture ở web server, tính từ lần gửi gốc của segment bị mất:

<div align="center">

| Mất gì | Gửi lại sau | Tải 144 800 byte | Bộ đếm tăng | Cơ chế |
|:---|---:|---:|:---|:---|
| Không mất | | 120.8 ms | | |
| Segment 50 | 20.1 ms | 120.9 ms | `TCPSackRecovery` | RACK, đủ 3 segment được SACK (mục 4.2) |
| Segment 98 | 29.2 ms | 130.7 ms | `TCPSackRecovery` | RACK, chờ cửa sổ đảo thứ tự (mục 4.2) |
| Segment 100 | 249.4 ms | 350.7 ms | `TCPLossProbes` | Tail loss probe (mục 5) |
| Segment 100 và lần gửi lại đầu | 244.7 ms, rồi 469.0 ms | 570.3 ms | `TCPLossProbes`, `TCPTimeouts` | TLP, rồi RTO (mục 6) |

</div>

Mất ở giữa gần như miễn phí: dữ liệu mới vẫn chảy trong lúc chờ bản gửi lại. Mất ở cuối thì tốn thêm hơn 200 ms, vì không còn segment nào phía sau để báo mất.

> Giao thức hỏi đáp với message nhỏ chịu thiệt nhiều nhất. Mỗi request chỉ có một hai segment, nên mất segment nào cũng là mất segment cuối, và tốn hơn 200 ms. Đó là gốc của các đỉnh trễ 200 ms hay gặp trong log của dịch vụ nội bộ.

## 4. Phục hồi nhanh

### 4.1. ACK, SACK và DSACK

Bên nhận báo cho bên gửi bằng ba thứ. Định dạng của SACK, cách bên nhận chọn khối và cách bên gửi ghi nhận khối nằm ở [sack.md](../sack/sack.md):

- **ACK cộng dồn.** Số ACK là byte kế tiếp mà bên nhận đang chờ. Segment tới sau một lỗ hổng không làm số này tăng, nên mọi ACK sau đó đều lặp lại cùng một số. Đó là ACK lặp (duplicate ACK).
- **SACK** (Selective Acknowledgment, RFC 2018). Option trong ACK, liệt kê các khối byte đã nhận phía sau lỗ hổng, tối đa 3 khối khi có Timestamps, khối mới nhất đứng đầu ([sack.md](../sack/sack.md) mục 4 và 5).
- **DSACK** (duplicate SACK, RFC 2883). Khối SACK đầu tiên báo một segment nhận trùng. Mục 7 dùng nó để phát hiện gửi lại thừa ([sack.md](../sack/sack.md) mục 7).

Bên nhận Linux ACK ngay mỗi segment tới sai thứ tự. Ba ACK lặp đầu đi ngay, các ACK sau được gom lại trong tối đa 1 ms ([sack.md](../sack/sack.md) mục 5). Đây là quy tắc bên nhận dùng để quyết định lúc gửi ACK. Bên gửi kết luận mất theo cách riêng, ở mục 4.2. Hình dưới là capture ở web server trong lab ở mục 4.3, lúc segment `Seq=143353` vừa mất:

<p align="center">
  <img src="images/sack_wireshark.svg" alt="Cửa sổ Wireshark mở board.pcap với các cột Len, Seq, Ack, SACK từ, SACK tới. Frame 266 là ACK tới 143353. Frame 268, 270, 272 vẫn ACK 143353, kèm khối SACK từ 144801 tới 146249, 147697, 149145, Wireshark gọi là TCP Window Update. Frame 273 tô đen là server gửi lại Seq=143353, Wireshark gọi là TCP Out-Of-Order. Frame 269, 271, 275, 277, 280 là dữ liệu mới. Frame 274, 276, 278, 279 là TCP Dup ACK với khối SACK dài dần">
</p>

- **Frame 266 là ACK cuối trước lỗ hổng.** Nó ACK tới 143353, tức laptop đã có đủ 99 segment đầu.
- **Frame 268, 270 và 272 là ba ACK lặp đầu tiên.** Cả ba vẫn ACK 143353, và khối SACK dài thêm một segment mỗi lần, nên số segment được SACK lần lượt là 1, 2 và 3. Wireshark gọi chúng là `TCP Window Update`, vì cửa sổ nhận của laptop lớn dần nên các ACK không giống hệt nhau.
- **Frame 273 gửi lại `Seq=143353`, 3 µs sau ACK lặp thứ ba, đúng lúc số segment được SACK chạm 3.** Ở capture này hai con số trùng nhau, vì mỗi ACK lặp chỉ SACK thêm một segment. Linux đếm segment được SACK, không đếm ACK lặp (mục 4.2). Wireshark thì đếm ACK lặp giống hệt nhau, không thấy đủ ba, nên gọi frame này là `TCP Out-Of-Order`.
- **Giữa các ACK lặp, server vẫn gửi dữ liệu mới** (frame 269, 271, 275, 277). Từ frame 278 có ACK lặp không kéo theo segment mới nào. Đó là PRR bắt đầu giảm tốc (mục 4.3).

Số ACK lặp không cố định. Ở ca mất segment 50 của lab mục 3, laptop chỉ gửi một ACK lặp, với một khối SACK phủ 20 segment. Với Linux, một ACK như vậy là đủ, vì kernel đếm segment được SACK chứ không đếm ACK lặp (mục 4.2).

### 4.2. Đánh dấu mất bằng RACK

Trên kết nối có SACK, Linux không đếm ACK lặp để kết luận mất. Nó dùng RACK (Recent ACKnowledgment, RFC 8985), bật bằng `tcp_recovery` = 1 ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L629-L644)). RACK so thời gian thay vì đếm. Một segment bị coi là mất khi có segment gửi sau nó đã được ACK hay SACK, và từ lúc nó được gửi đã qua một khoảng ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L58-L93)):

$$
t_{\text{now}} - t_{\text{sent}} \ge \text{RTT}_{\text{rack}} + \text{reo\_wnd}
$$

Trong đó $\text{RTT}_{\text{rack}}$ là RTT của segment vừa được giao, gửi gần đây nhất. Cửa sổ đảo thứ tự (reordering window, `reo_wnd`) có hai giá trị ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L5-L30)):

- **Bằng 0** khi kết nối chưa từng thấy đảo thứ tự, và đã có ít nhất 3 segment được SACK (`tcp_reordering`) hay đang trong Recovery. Con số 3 lấy từ ngưỡng ba ACK lặp của RFC 5681, nhưng Linux đếm segment được SACK chứ không đếm ACK. Một ACK SACK 20 segment là đủ, còn hai ACK lặp chỉ SACK 2 segment thì chưa.
- **Bằng min_RTT/4** trong các trường hợp còn lại, và không quá SRTT. Mỗi lần nhận DSACK, cửa sổ rộng thêm một bậc min_RTT/4 (RFC 8985 mục 6.2).

Khi segment chưa đủ điều kiện, RACK hẹn timer cho phần thời gian còn thiếu, cộng thêm 2 ms ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L105-L110)). Ba ca dưới đây cho thấy số ACK lặp không quyết định gì, chỉ số segment được SACK mới quyết định:

<div align="center">

| Ca | ACK lặp tới server | Segment được SACK | `reo_wnd` | Gửi lại |
|:---|:---|---:|:---|:---|
| Mất segment 100, lab mục 4.3 | 3 ACK, mỗi ACK SACK thêm 1 segment | 1, 2, rồi 3 | khoảng 5 ms, về 0 khi đủ 3 | 3 µs sau ACK lặp thứ ba |
| Mất segment 50, lab mục 3 | 1 ACK lúc 80.717 ms | 20 | 0 | 25 µs sau ACK đó |
| Mất segment 98, lab mục 3 | 2 ACK lúc 101.508 và 101.509 ms | 2 | khoảng 5 ms | 8.9 ms sau ACK đầu |

</div>

- **Mất segment 100**: hai ACK lặp đầu mới SACK 1 rồi 2 segment, nên RACK còn chờ cửa sổ khoảng 5 ms. ACK lặp thứ ba đưa con số lên 3, cửa sổ về 0, và segment 100 bị đánh dấu mất ngay. Kết quả trông như luật ba ACK lặp, chỉ vì mỗi ACK SACK đúng một segment.
- **Mất segment 50**: chỉ một ACK lặp, nhưng nó báo 20 segment phía sau đã tới, vượt ngưỡng 3. Cửa sổ bằng 0, nên segment 50 bị đánh dấu mất ngay lúc ACK đó tới.
- **Mất segment 98**: phía sau chỉ có segment 99 và segment 100 mang FIN, nên chỉ 2 segment được SACK. Cửa sổ là min_RTT/4, khoảng 5 ms với RTT 20 ms. Cộng thêm 2 ms rồi làm tròn lên theo tick 1 ms, timer nổ 8.9 ms sau ACK lặp đầu.

Luật ba ACK lặp của RFC 5681 không xử lý được ca segment 98: chỉ có hai ACK lặp, nên bên gửi phải chờ RTO, hơn 200 ms. Trên kết nối không có SACK, Linux vẫn đếm ACK lặp theo cách đó ([sack.md](../sack/sack.md) mục 2). RACK còn một lợi thế nữa. Nó dựa trên thời điểm gửi, nên phát hiện được cả bản gửi lại bị mất, điều mà cách đếm ACK lặp không làm được.

### 4.3. Gửi lại trong lúc phục hồi

Để thấy từng bước, lab dưới đây cho link từ nhà mạng về văn phòng chạy 10 Mbit/s. Segment tới laptop cách nhau 1.2 ms, nên ACK về server cũng cách nhau 1.2 ms. Web server gửi 300 segment, router nhà mạng bỏ segment thứ 100. Một thread trên server đọc `TCP_INFO` mỗi 50 µs, và in một dòng mỗi khi trạng thái hay bộ đếm đổi. Lab dùng lại `office.sh` và `capture.cpp` ở mục 3.

<details>
<summary>Code</summary>

```cpp
// The server sends SIZE bytes and, every 50 us, reads the loss recovery state
// of the connection with TCP_INFO. It prints a line each time the state, the
// lost or resent counts, the first few SACKed counts, or the congestion window
// (every 5 segments) change, from the first sign of trouble until the
// connection is back to normal. The client reads all.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread scoreboard.cpp -o scoreboard
//   ./scoreboard server 198.51.100.10 434400    and    ./scoreboard client 198.51.100.10
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

struct sample {
    double ms;
    tcp_info info;
};

static const char* state_name(int s) {
    static const char* names[] = {"Open", "Disorder", "CWR", "Recovery", "Loss"};
    return s >= 0 && s <= 4 ? names[s] : "?";
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (!strcmp(argv[1], "client")) {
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
    auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> done{false};
    std::vector<sample> log;
    auto read = [conn] {
        tcp_info info{};
        socklen_t len = sizeof info;
        getsockopt(conn, IPPROTO_TCP, TCP_INFO, &info, &len);
        return info;
    };
    auto same = [](const tcp_info& a, const tcp_info& b) {
        return a.tcpi_ca_state == b.tcpi_ca_state && a.tcpi_unacked == b.tcpi_unacked &&
               a.tcpi_sacked == b.tcpi_sacked && a.tcpi_lost == b.tcpi_lost && a.tcpi_retrans == b.tcpi_retrans &&
               a.tcpi_snd_cwnd == b.tcpi_snd_cwnd && a.tcpi_snd_ssthresh == b.tcpi_snd_ssthresh;
    };
    std::thread watch([&] {
        tcp_info last{};
        bool first = true;
        while (!done) {
            tcp_info info = read(), again = read();
            for (int tries = 0; tries < 3 && !same(info, again); tries++) {
                info = again;                 // the kernel reads tcpi_snd_cwnd without the socket lock,
                again = read();               // so keep reading until two samples agree
            }
            info = again;
            bool changed = first || info.tcpi_ca_state != last.tcpi_ca_state || info.tcpi_lost != last.tcpi_lost ||
                           info.tcpi_retrans != last.tcpi_retrans || info.tcpi_sacked != last.tcpi_sacked ||
                           info.tcpi_snd_cwnd != last.tcpi_snd_cwnd;
            if (changed)
                log.push_back({std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                               info});
            last = info;
            first = false;
            timespec pause{0, 50'000};
            nanosleep(&pause, nullptr);
        }
    });
    std::vector<char> data(atol(argv[3]), 'x');
    send(conn, data.data(), data.size(), 0);
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                     // the client has everything and closes
    done = true;
    watch.join();

    printf("   %8s  %-8s %7s %6s %4s %7s %9s %4s %8s\n", "t ms", "state", "unacked", "sacked", "lost", "retrans",
           "in flight", "cwnd", "ssthresh");
    auto print = [](const sample& s) {
        const tcp_info& i = s.info;
        char ssthresh[16] = "-";
        if (i.tcpi_snd_ssthresh < 0x7fffffff) snprintf(ssthresh, sizeof ssthresh, "%u", i.tcpi_snd_ssthresh);
        printf("   %8.2f  %-8s %7u %6u %4u %7u %9u %4u %8s\n", s.ms, state_name(i.tcpi_ca_state), i.tcpi_unacked,
               i.tcpi_sacked, i.tcpi_lost, i.tcpi_retrans,
               i.tcpi_unacked - i.tcpi_sacked - i.tcpi_lost + i.tcpi_retrans, i.tcpi_snd_cwnd, ssthresh);
    };
    const sample* prev = nullptr;
    bool trouble = false;
    for (const sample& s : log) {
        const tcp_info& i = s.info;
        bool open = i.tcpi_ca_state == 0 && i.tcpi_lost == 0 && i.tcpi_retrans == 0 && i.tcpi_sacked == 0;
        if (!trouble && !open) {
            trouble = true;
            if (prev) print(*prev);           // the last normal sample
        }
        if (trouble && (i.tcpi_ca_state != prev->info.tcpi_ca_state || i.tcpi_lost != prev->info.tcpi_lost ||
                        i.tcpi_retrans != prev->info.tcpi_retrans || open ||
                        (i.tcpi_sacked != prev->info.tcpi_sacked && i.tcpi_sacked <= 4) ||
                        (i.tcpi_snd_cwnd != prev->info.tcpi_snd_cwnd && i.tcpi_snd_cwnd % 5 == 0)))
            print(s);
        if (trouble && open) break;
        prev = &s;
    }
}
```

```bash
#!/bin/bash
# The network of office.sh, but the ISP's link toward the office carries
# 10 Mbit/s, and each direction has 10 ms of delay. Segments then reach the
# laptop 1.2 ms apart, and so do the ACKs that come back. The web server sends
# 300 full segments, the ISP's router drops the 100th, and the server prints
# how its loss recovery state changes. Needs no root:
#   unshare --user --map-root-user --net --mount bash scoreboard.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms rate 10mbit limit 1000
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec isp iptables -A FORWARD -i eth1 -m length --length 1500 \
    -m statistic --mode nth --every 1000000 --packet 99 -j DROP
./capture web:eth0 2000 board.pcap & capture=$!
sleep 0.2
ip netns exec web ./scoreboard server 198.51.100.10 434400 & server=$!
sleep 0.3
ip netns exec laptop ./scoreboard client 198.51.100.10
wait $server $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread scoreboard.cpp -o scoreboard
unshare --user --map-root-user --net --mount bash scoreboard.sh
# ->        t ms  state    unacked sacked lost retrans in flight cwnd ssthresh
# ->      128.90  Open          73      0    0       0        73   73       72
# ->      150.79  Disorder      74      1    0       0        73   73       72
# ->      151.95  Disorder      75      2    0       0        73   73       72
# ->      153.16  Recovery      75      3    1       1        72   72       51
# ->      154.37  Recovery      76      4    1       1        72   72       51
# ->      161.58  Recovery      79      9    1       1        70   70       51
# ->      182.16  Recovery      91     26    1       1        65   65       51
# ->      201.48  Recovery     102     42    1       1        60   60       51
# ->      222.06  Recovery     114     59    1       1        55   55       51
# ->      240.61  Open          51      0    0       0        51   51       51
```

</details>

Đọc output theo từng dòng:

- **128.90 ms, Open.** 73 segment chưa được ACK, cwnd 73. `ssthresh` 72 do HyStart đặt từ trước ([congestion.md](../congestion/congestion.md) mục 3.3).
- **150.79 và 151.95 ms, Disorder.** SACK thứ nhất rồi thứ hai tới. Chưa đủ 3 segment được SACK, nên RACK còn chờ cửa sổ đảo thứ tự. Mỗi SACK làm `in_flight` giảm 1, nên server gửi thêm 1 segment mới, và `unacked` tăng theo.
- **153.16 ms, Recovery.** SACK thứ ba tới, RACK đánh dấu segment 100 là mất (`lost` 1), và kernel gửi lại nó ngay (`retrans` 1). `ssthresh` giảm còn 51, tức 0.7 lần cwnd 73 của CUBIC. Hình ở mục 2.1 vẽ đúng thời điểm này.
- **Từ 154 tới 222 ms, cwnd giảm dần từ 72 xuống 55.** Cùng lúc, `unacked` tăng từ 75 lên 114 và `sacked` từ 3 lên 59, vì ACK cộng dồn còn dừng ở lỗ hổng.
- **240.61 ms, Open.** Bản gửi lại tới nơi, ACK cộng dồn nhảy qua mọi segment đã SACK, và cwnd chốt ở `ssthresh` 51.

Bản gửi lại đi ngay vì hàm `tcp_xmit_retransmit_queue` duyệt hàng đợi từ đầu. Nó gửi lại mọi segment có cờ `TCPCB_LOST` mà chưa được SACK và chưa gửi lại, chừng nào `in_flight` còn nhỏ hơn cwnd ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L3437-L3509)). Segment mất luôn được ưu tiên trước dữ liệu mới.

Cwnd giảm dần nhờ PRR (Proportional Rate Reduction, RFC 6937). Khi `in_flight` còn lớn hơn `ssthresh`, mỗi segment được giao chỉ cho phép gửi `ssthresh / prior_cwnd` segment, tức 51/73, khoảng 0.7 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2663-L2687)). Từ 153.16 tới 222.06 ms, thêm 56 segment được SACK, còn server gửi 39 segment mới và 1 bản gửi lại. Tỉ lệ 40/56 khớp với 0.7. Nhờ vậy ACK vẫn về đều, và cwnd hạ xuống `ssthresh` sau đúng một RTT thay vì cắt một lần.

Recovery kết thúc khi ACK cộng dồn vượt `high_seq`, tức `snd_nxt` lúc vào Recovery ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2649-L2661), [L3029-L3048](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3029-L3048)). Ở đây việc đó mất 87 ms. Lúc gửi lại có 72 segment trên đường, trong khi đường 20 ms ở 10 Mbit/s chỉ chứa khoảng 17. Bản gửi lại vì vậy phải xếp hàng sau khoảng 55 segment ở link 10 Mbit/s, mỗi segment 1.2 ms.

## 5. Tail loss probe

Khi segment cuối của một lượt gửi bị mất, không còn segment nào phía sau để sinh SACK, và RACK không có gì để so. Không có cơ chế khác, bên gửi chỉ còn chờ RTO. Thăm dò mất segment cuối (tail loss probe, TLP, RFC 8985 mục 7) gửi thêm một segment để kích một ACK có SACK:

- **Hẹn khi nào.** Mỗi khi có ACK, nếu kết nối đang ở Open hay CWR và còn dữ liệu chưa được ACK ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2843-L2850)).
- **Hẹn bao lâu.** PTO (probe timeout) bằng 2 SRTT. Khi chỉ còn đúng một segment chưa được ACK, Linux cộng thêm 200 ms để bên nhận kịp gửi delayed ACK. PTO không được muộn hơn thời điểm RTO hết hạn ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2852-L2874)).
- **Gửi gì.** Segment mới nếu còn dữ liệu và cửa sổ cho phép, không thì gửi lại segment cuối. Mỗi lúc chỉ có tối đa một probe ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2900-L2961)).
- **Sau đó.** ACK của probe mang SACK, và RACK đánh dấu mất như ở mục 4.2. Nếu ACK cho thấy cả bản gốc lẫn probe đều tới nơi, nhờ DSACK, thì không có gì mất ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3764-L3792)).

Ca mất segment 100 của lab mục 3 diễn ra như sau. Segment 100, mang cả FIN, đi lúc 81.131 ms. ACK cuối tới lúc 101.679 ms, ACK tới 143353, tức chỉ còn segment 100 chưa được ACK. PTO lúc đó là 2 × 20 + 200 ≈ 240 ms. Probe đi lúc 330.522 ms, 228.8 ms sau ACK cuối, sớm hơn PTO vì thời điểm RTO đến trước. Không còn dữ liệu mới, nên probe là bản gửi lại của segment 100, và `TCPLossProbes` tăng 1.

Khác biệt với RTO nằm ở chỗ probe không phải timeout. Kết nối không vào trạng thái Loss, cwnd không về 1, và RTO không nhân đôi. Ở ca cuối của lab, probe cũng mất. Khi đó RTO thật hết hạn 224.3 ms sau probe, và đó là nội dung của mục 6.

## 6. Timeout gửi lại

### 6.1. Ước lượng RTT và RTO

RTO phải lớn hơn RTT, nếu không bên gửi sẽ gửi lại khi ACK còn đang trên đường. RFC 6298 tính RTO từ hai đại lượng làm mượt: SRTT là RTT trung bình, RTTVAR là độ dao động. Với mỗi mẫu RTT mới $R$:

$$
\begin{aligned}
\text{RTTVAR} &\leftarrow \tfrac{3}{4}\,\text{RTTVAR} + \tfrac{1}{4}\,\lvert \text{SRTT} - R \rvert \\
\text{SRTT} &\leftarrow \tfrac{7}{8}\,\text{SRTT} + \tfrac{1}{8}\,R \\
\text{RTO} &\leftarrow \max\left(1\ \text{s},\ \text{SRTT} + \max(G,\ 4 \cdot \text{RTTVAR})\right)
\end{aligned}
$$

$G$ là độ mịn của đồng hồ. RFC 6298 mục 2.4 nói RTO nhỏ hơn 1 s thì nên làm tròn lên 1 s. Linux giữ cách làm mượt của Jacobson nhưng khác RFC ở ba điểm ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L861-L927)):

- **Không có mức sàn 1 s.** Thay vào đó, phần dao động không nhỏ hơn `tcp_rto_min`, mặc định 200 ms. RTO vì vậy luôn ít nhất bằng SRTT + 200 ms ([L903-L912](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L903-L912)).
- **Phần dao động lấy giá trị lớn nhất trong RTT vừa qua**, rồi chỉ giảm dần một phần tư mỗi RTT. Một mẫu RTT bất thường làm RTO tăng ngay, nhưng phải vài RTT mới hạ xuống.
- **Khi mẫu RTT nhỏ hơn SRTT, độ dao động chỉ tăng với hệ số nhỏ hơn 8 lần** ([L886-L898](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L886-L898)). RTT giảm đột ngột vì vậy không làm RTO tăng theo.

Lab dưới đây cho link WAN trễ 1, 10 và 50 ms mỗi chiều. Web server gửi 20 request, client trả lời mỗi request một byte, rồi server in SRTT, độ dao động và RTO mà kernel tính. Phần sau của lab dùng ở mục 6.2 và 6.3.

<details>
<summary>Code</summary>

```cpp
// The server sends 20 requests of 100 bytes and the client answers each with
// one byte, so the server's kernel gets 20 RTT samples. The server prints its
// smoothed RTT, RTT variation and RTO. With "dead", the server waits until
// 2 s after the connection opened, sends one more request into a path that
// has died, and prints each resend until TCP gives up or 8 s pass. A third
// argument sets TCP_USER_TIMEOUT in milliseconds.
//   g++ -std=c++17 -O2 -Wall -Wextra rto.cpp -o rto
//   ./rto server 198.51.100.10 PORT [dead [user_timeout_ms]]    and    ./rto client 198.51.100.10 PORT
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static tcp_info info_of(int fd) {
    tcp_info info{};
    socklen_t len = sizeof info;
    getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &len);
    return info;
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(atoi(argv[3]));
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    char buf[100] = {};

    if (!strcmp(argv[1], "client")) {
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        while (recv(fd, buf, sizeof buf, MSG_WAITALL) == sizeof buf) send(fd, buf, 1, 0);
        return 0;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; i++) {
        send(conn, buf, sizeof buf, 0);
        recv(conn, buf, 1, MSG_WAITALL);
    }
    tcp_info info = info_of(conn);
    printf("   srtt %.1f ms, rttvar %.2f ms, rto %.0f ms\n", info.tcpi_rtt / 1000.0, info.tcpi_rttvar / 1000.0,
           info.tcpi_rto / 1000.0);
    if (argc < 5) return 0;

    if (argc == 6) {
        unsigned timeout = atoi(argv[5]);
        setsockopt(conn, IPPROTO_TCP, TCP_USER_TIMEOUT, &timeout, sizeof timeout);
    }
    std::this_thread::sleep_until(t0 + std::chrono::seconds(2));
    auto sent = std::chrono::steady_clock::now();
    send(conn, buf, sizeof buf, 0);
    unsigned resends = 0;
    for (;;) {
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - sent).count();
        info = info_of(conn);
        if (info.tcpi_total_retrans != resends) {
            resends = info.tcpi_total_retrans;
            printf("   resend %u after %.3f s, rto now %.0f ms, backoff %u\n", resends, s, info.tcpi_rto / 1000.0,
                   info.tcpi_backoff);
        }
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(conn, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err) {
            printf("   gave up after %.3f s: %s\n", s, strerror(err));
            return 0;
        }
        if (s > 8) {
            printf("   still trying after 8 s\n");
            return 0;
        }
        timespec pause{0, 1'000'000};
        nanosleep(&pause, nullptr);
    }
}
```

```bash
#!/bin/bash
# The network of office.sh. First the WAN link gets 1, 10 and 50 ms of delay
# each way, and the web server prints the RTO its kernel computes for each
# round trip. Then, on the 10 ms path, the ISP's router starts dropping
# everything just before the server sends one more request: once with the
# default settings and once with TCP_USER_TIMEOUT set to 3 s. Needs no root:
#   unshare --user --map-root-user --net --mount bash rto.sh
. ./office.sh
export LC_ALL=C
port=9100
run() {                                       # $@: extra arguments for the server
    ip netns exec web ./rto server 198.51.100.10 $port "$@" & server=$!
    sleep 0.2
    ip netns exec laptop ./rto client 198.51.100.10 $port & client=$!
    if [ $# -gt 0 ]; then
        sleep 1.5
        ip netns exec isp iptables -A FORWARD -j DROP
    fi
    wait $server
    kill $client 2>/dev/null || true
    wait $client 2>/dev/null || true
    ip netns exec isp iptables -F FORWARD
    port=$((port + 1))
}
for d in 1 10 50; do
    ip netns exec router tc qdisc replace dev eth1 root netem delay ${d}ms
    ip netns exec isp tc qdisc replace dev eth0 root netem delay ${d}ms
    echo "== round trip $((2 * d)) ms"
    run
done
ip netns exec router tc qdisc replace dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc replace dev eth0 root netem delay 10ms
echo "== round trip 20 ms, then the path dies"
run dead
echo "== the same, with TCP_USER_TIMEOUT 3000 ms"
run dead 3000
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra rto.cpp -o rto
unshare --user --map-root-user --net --mount bash rto.sh
# -> == round trip 2 ms
# ->    srtt 2.0 ms, rttvar 0.02 ms, rto 203 ms
# -> == round trip 20 ms
# ->    srtt 20.2 ms, rttvar 0.06 ms, rto 221 ms
# -> == round trip 100 ms
# ->    srtt 100.2 ms, rttvar 0.22 ms, rto 301 ms
# -> == round trip 20 ms, then the path dies
# ->    srtt 20.2 ms, rttvar 0.07 ms, rto 221 ms
# ->    resend 1 after 0.223 s, rto now 221 ms, backoff 0
# ->    resend 2 after 0.447 s, rto now 442 ms, backoff 1
# ->    resend 3 after 0.895 s, rto now 884 ms, backoff 2
# ->    resend 4 after 1.823 s, rto now 1768 ms, backoff 3
# ->    resend 5 after 3.615 s, rto now 3536 ms, backoff 4
# ->    resend 6 after 7.199 s, rto now 7072 ms, backoff 5
# ->    still trying after 8 s
# -> == the same, with TCP_USER_TIMEOUT 3000 ms
# ->    srtt 20.1 ms, rttvar 0.06 ms, rto 221 ms
# ->    resend 1 after 0.228 s, rto now 221 ms, backoff 0
# ->    resend 2 after 0.451 s, rto now 442 ms, backoff 1
# ->    resend 3 after 0.899 s, rto now 884 ms, backoff 2
# ->    resend 4 after 1.820 s, rto now 1768 ms, backoff 3
# ->    gave up after 3.484 s: Connection timed out
```

</details>

So với RTO mà RFC 6298 cho ra:

<div align="center">

| RTT của đường | SRTT | Độ dao động | RTO của Linux | RTO theo RFC 6298 |
|---:|---:|---:|---:|---:|
| 2 ms | 2.0 ms | 0.02 ms | 203 ms | 1 s |
| 20 ms | 20.2 ms | 0.06 ms | 221 ms | 1 s |
| 100 ms | 100.2 ms | 0.22 ms | 301 ms | 1 s |

</div>

Độ dao động rất nhỏ, nên phần dao động luôn nằm ở mức sàn 200 ms, và RTO bằng SRTT + 200 ms. RTO tối thiểu thực tế vì vậy phụ thuộc RTT: đường 100 ms có RTO 301 ms. Đường LAN 2 ms có RTO 203 ms, gấp 100 lần RTT. Đó là lý do quản trị data center hay hạ `rto_min` theo từng route bằng `ip route change ... rto_min 10ms`.

Mẫu RTT phải lấy đúng. Thuật toán Karn (RFC 6298 mục 3) cấm lấy mẫu từ segment đã gửi lại, vì không biết ACK là cho bản nào. Linux ưu tiên đo từ thời điểm gửi ghi trong hàng đợi. Với segment đã gửi lại, nó dùng option Timestamps: ACK mang lại TSval của segment đã kích nó (TSecr), nên mẫu không mơ hồ ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3141-L3157)).

### 6.2. Khi RTO hết hạn

Timer gửi lại được hẹn lại một RTO sau mỗi ACK làm ACK cộng dồn tiến lên ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3200-L3226)). Một RTO trôi qua mà không có ACK như vậy thì timer hết hạn, và Linux làm năm việc ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L576-L658), [tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2174-L2218)):

1. Tăng `TCPTimeouts`, và kiểm tra đã quá giới hạn chưa (mục 6.3).
2. Chuyển sang trạng thái Loss. Mọi segment chưa được SACK bị đánh dấu mất, trừ những segment RACK thấy còn quá mới.
3. Đặt `ssthresh` bằng 0.7 lần cwnd, và cwnd bằng `in_flight` + 1. Mọi segment đều bị coi là mất, nên `in_flight` bằng 0 và cwnd còn 1.
4. Gửi lại đúng một segment: segment đầu hàng đợi. Các segment khác được gửi lại theo nhịp ACK, với cwnd tăng lại từ 1 như slow start.
5. Nhân đôi RTO (backoff), tối đa 120 s, rồi hẹn lại timer ([L654-L655](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L654-L655)).

Phần thứ hai của lab ở mục 6.1 cho đường 20 ms chết hẳn, ngay trước khi server gửi thêm một request. Thời điểm mỗi lần gửi lại, đọc từ `tcpi_total_retrans`:

<div align="center">

| Lần gửi lại | Sau lần gửi gốc | Cơ chế | RTO sau đó | `tcpi_backoff` |
|---:|---:|:---|---:|---:|
| 1 | 0.223 s | TLP | 221 ms | 0 |
| 2 | 0.447 s | RTO | 442 ms | 1 |
| 3 | 0.895 s | RTO | 884 ms | 2 |
| 4 | 1.823 s | RTO | 1768 ms | 3 |
| 5 | 3.615 s | RTO | 3536 ms | 4 |
| 6 | 7.199 s | RTO | 7072 ms | 5 |

</div>

Lần gửi lại đầu là TLP: chỉ còn một segment, nên PTO bằng 2 SRTT + 200 ms, nhưng bị chặn ở RTO 221 ms (mục 5). Từ lần thứ hai, mỗi lần là một RTO, và khoảng chờ nhân đôi. Các mốc trễ hơn phép nhân đôi vài chục ms, vì kernel làm tròn lên các timer dài. Khi một mẫu RTT hợp lệ tới, backoff về 0 và RTO lại tính từ SRTT ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3171-L3172)).

> Mỗi segment ở đầu hàng đợi chỉ được gửi lại một lần cho mỗi RTO. Đường chết vài giây làm mỗi lần thử sau chờ gấp đôi lần trước. Kết nối vì vậy có thể treo thêm vài giây sau khi đường đã sống lại, chờ tới lần gửi lại kế tiếp.

### 6.3. Giới hạn trước khi hủy kết nối

`tcp_retries2`, mặc định 15, không phải số lần gửi lại. Nó là một khoảng thời gian: thời gian mà 15 lần gửi lại sẽ tốn nếu RTO bắt đầu từ 200 ms và nhân đôi tới mức trần 120 s ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L188-L200), [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L683-L697)):

$$
0.2\ \text{s} \times (2^0 + 2^1 + \cdots + 2^9) + 6 \times 120\ \text{s} = 204.6\ \text{s} + 720\ \text{s} = 924.6\ \text{s}
$$

Kernel tính khoảng đó từ lần gửi lại đầu tiên, và hủy kết nối ở lần RTO đầu tiên vượt qua nó. Đường có RTT lớn có RTO lớn hơn 200 ms, nên số lần gửi lại thật ít hơn 15. Ứng dụng nhận lỗi `ETIMEDOUT` sau khoảng 15 phút.

Ba giới hạn khác:

- **`tcp_retries1`**, mặc định 3, tương ứng 3 s theo cùng cách tính. Quá mốc này, kernel nhờ tầng IP kiểm lại route, và bật dò path MTU nếu `tcp_mtu_probing` cho phép ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L264-L269)). Kết nối vẫn tiếp tục.
- **`TCP_USER_TIMEOUT`** đặt giới hạn riêng cho một socket, tính bằng mili giây (tcp(7)). Trong lab ở mục 6.1, giới hạn 3000 ms làm kết nối bị hủy sau 3.484 s với lỗi `Connection timed out`. Kernel tính 3 s từ lần gửi lại đầu tiên do RTO, lúc 0.451 s. Probe của TLP không được tính, vì nó gửi lại mà không qua hàm ghi mốc `retrans_stamp` ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L3422-L3424), [tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L26-L46)).
- **`tcp_orphan_retries`**, mặc định 8, áp cho socket mà ứng dụng đã `close()` nhưng kernel còn phải gửi nốt dữ liệu ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L618-L628)).

## 7. Gửi lại thừa

Gửi lại thừa (spurious retransmission) xảy ra khi segment không mất mà chỉ tới chậm: packet bị đảo thứ tự trên đường, hay ACK bị giữ lại ở một link Wi-Fi hay di động. Cái giá không chỉ là băng thông, mà còn là cwnd bị giảm oan. Linux có ba cách nhận ra:

- **DSACK.** Bên nhận báo bản lặp (mục 4.1, [sack.md](../sack/sack.md) mục 7). Kernel đếm số bản gửi lại chưa được DSACK. Khi con số này về 0, mọi lần gửi lại đều thừa ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2600-L2613)).
- **Timestamps** (thuật toán Eifel, RFC 3522). Nếu ACK mang TSecr cũ hơn thời điểm gửi lại đầu tiên, ACK đó là cho bản gốc, nên bản gốc không mất ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2457-L2461)).
- **F-RTO** (RFC 5682, `tcp_frto` = 2). Sau RTO, kernel gửi dữ liệu mới thay vì gửi lại thêm. Nếu ACK tiếp theo xác nhận dữ liệu chưa từng gửi lại, RTO là oan ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2883-L2907)).

Khi có bằng chứng, kernel undo: trả cwnd và `ssthresh` về giá trị trước khi giảm, xóa cờ `TCPCB_LOST`, và về Open. Bằng chứng đảo thứ tự còn làm kernel nới ngưỡng `reordering`, tối đa `tcp_max_reordering` là 300 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1065-L1093)). Mỗi DSACK cũng nới cửa sổ của RACK thêm một bậc min_RTT/4 ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L187-L210)).

Lab dưới đây cho router văn phòng giữ mọi ACK 300 ms, trong 200 ms ngay sau khi web server bắt đầu gửi 4 MiB, như một link di động đôi khi làm. Không segment nào mất. Lab dùng lại `office.sh`, `capture.cpp` ở mục 3 và `scoreboard` ở mục 4.3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# web server sends 4 MiB to the laptop. Shortly after the transfer starts, the
# office router holds every ACK for 300 ms, for 200 ms, as a busy Wi-Fi or
# mobile link sometimes does. No segment is lost. The server prints its loss
# recovery state, and then the TCP counters that changed. Needs no root:
#   unshare --user --map-root-user --net --mount bash spurious.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms limit 10000   # room for every segment in flight
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
moved() {                                     # TCP counters of the web server that changed since the last call
    ip netns exec web env NSTAT_HISTORY=/run/web.nstat nstat "$@" |
        awk 'NR > 1 {printf "%s%s +%s", (NR > 2 ? ", " : ""), $1, $2}'
}
moved -n
./capture web:eth0 2000 spurious.pcap & capture=$!
sleep 0.2
ip netns exec web ./scoreboard server 198.51.100.10 4194304 & server=$!
sleep 0.3
ip netns exec laptop ./scoreboard client 198.51.100.10 & client=$!
sleep 0.1
ip netns exec router tc qdisc change dev eth1 root netem delay 300ms
sleep 0.2
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms
wait $server $client $capture
echo "   web: $(moved TcpRetransSegs TcpExtTCPTimeouts TcpExtTCPSpuriousRTOs TcpExtTCPLossUndo TcpExtTCPDSACKRecv)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash spurious.sh
# ->        t ms  state    unacked sacked lost retrans in flight cwnd ssthresh
# ->       62.28  Open          42      0    0       0        42   42        -
# ->      331.93  Loss          43      0   43       1         1    1       29
# ->      352.07  Open           9      0    0       0         9   86        -
# ->    web: TcpRetransSegs +1, TcpExtTCPLossUndo +1, TcpExtTCPTimeouts +1, TcpExtTCPDSACKRecv +1
```

</details>

Server vào Loss lúc 331.93 ms: 43 segment bị đánh dấu mất, cwnd về 1, `ssthresh` còn 29. 20 ms sau, kết nối về Open với cwnd 86 và `ssthresh` không giới hạn, như chưa có gì xảy ra. Hình dưới là đoạn capture tương ứng:

<p align="center">
  <img src="images/spurious_wireshark.svg" alt="Cửa sổ Wireshark mở spurious.pcap với các cột SACK, TSval, TSecr. Frame 101 lúc 0.082 s là ACK cuối trước khi ACK bị giữ, ACK 46337. Frame 104 lúc 0.126 s là segment cuối, TSval 3634324460. Frame 105 tô đen lúc 0.352 s là bản gửi lại Seq=46337, TSval 3634324686. Frame 106 lúc 0.372 s, laptop ACK 108601 kèm khối SACK 46337 tới 47785, tức DSACK, và TSecr 3634324460. Frame 107 tới 109 là dữ liệu mới gửi ngay sau đó">
</p>

- **Frame 105 là bản gửi lại do RTO**, 270 ms sau ACK cuối ở frame 101. Chỉ có segment đầu hàng đợi được gửi lại, vì cwnd chỉ còn 1.
- **Frame 106 mang hai bằng chứng.** Khối SACK 46337 tới 47785 nằm dưới số ACK 108601, nên là DSACK: laptop đã có segment này từ trước. TSecr 3634324460 là TSval của frame 104, cũ hơn TSval 3634324686 của bản gửi lại.
- **Frame 107 tới 109 đi ngay sau đó.** Kernel đã undo, nên server gửi tiếp với cwnd cũ thay vì slow start từ 1.

Bộ đếm cho thấy đúng một segment bị gửi lại thừa, và `TCPLossUndo` tăng 1. `TCPSpuriousRTOs` không tăng, vì kernel undo ngay ở ACK đầu nhờ DSACK và Timestamps, trước khi F-RTO kịp dùng tới.

> Tắt option Timestamps (`tcp_timestamps` = 0) hay SACK để tiết kiệm vài byte mỗi segment là đổi lấy rủi ro lớn hơn. Không có SACK, bên gửi chỉ biết lỗ hổng đầu tiên mỗi RTT. Không có Timestamps, kernel khó phân biệt gửi lại thừa, và mẫu RTT ít hơn.

## 8. Sai lầm thường gặp

1. **Coi mất packet là chậm đều.** Mất segment ở giữa gần như không tốn gì, mất segment cuối tốn hơn 200 ms (mục 3).
2. **Chỉ nhìn độ trễ trung bình.** Vài request mất segment cuối tạo đỉnh 200 ms, nhưng gần như không đổi giá trị trung bình. Hãy xem percentile cao như p99 (mục 3).
3. **Nghĩ RTO tối thiểu là 200 ms.** RTO tối thiểu là SRTT + 200 ms, nên đường 100 ms có RTO 301 ms (mục 6.1).
4. **Nghĩ `tcp_retries2` là số lần gửi lại.** Nó là một khoảng thời gian, 924.6 s với giá trị mặc định (mục 6.3).
5. **Trông vào `TCP_USER_TIMEOUT` để hủy đúng giờ.** Kernel tính từ lần gửi lại đầu do RTO, nên kết nối có thể sống lâu hơn giới hạn vài trăm ms (mục 6.3).
6. **Đọc nhãn của Wireshark theo nghĩa đen.** Bản gửi lại có thể mang nhãn `TCP Out-Of-Order`, còn ACK lặp có thể mang nhãn `TCP Window Update` (mục 4.1).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Trạng thái gửi lại của một kết nối | `ss -ti`: `rto`, `backoff`, `rtt`, `retrans`, `lost`, `sacked`, `reordering` |
| Đọc từ chương trình | `TCP_INFO`: `tcpi_ca_state`, `tcpi_unacked`, `tcpi_sacked`, `tcpi_lost`, `tcpi_retrans` |
| Bộ đếm theo cơ chế | `nstat -az TcpRetransSegs TcpExtTCPSackRecovery TcpExtTCPLossProbes TcpExtTCPTimeouts TcpExtTCPLossUndo` |
| Ngưỡng của RACK | ngay khi 3 segment được SACK, không thì chờ min_RTT/4 |
| PTO của TLP | 2 SRTT, cộng 200 ms khi chỉ còn một segment, không muộn hơn RTO |
| RTO | SRTT + max(4 lần độ dao động, 200 ms), tối đa 120 s |
| Thời gian trước khi hủy kết nối | 924.6 s (`tcp_retries2` = 15), hay `TCP_USER_TIMEOUT` |
| Hạ RTO tối thiểu cho một route | `ip route change <prefix> via <gw> rto_min 10ms` |

</div>

- Bên gửi ghi cho từng segment: đã SACK, bị coi là mất, đã gửi lại. `in_flight` tính từ các cờ đó quyết định được gửi thêm hay không.
- RACK kết luận mất theo thời gian, nên một hai segment phía sau lỗ hổng cũng đủ. Segment cuối cần TLP, và khi TLP cũng mất thì phải chờ RTO.
- RTO bằng SRTT + 200 ms trở lên, và nhân đôi sau mỗi lần hết hạn. Gửi lại thừa được undo nhờ DSACK và Timestamps.

## 10. Nguồn tham khảo

- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- V. Paxson và cộng sự, RFC 6298, *Computing TCP's Retransmission Timer*, mục 2 (RTO), 3 (Karn), 5 (backoff). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6298)
- M. Allman, V. Paxson, E. Blanton, RFC 5681, *TCP Congestion Control*, mục 3.2 (fast retransmit). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5681)
- M. Mathis và cộng sự, RFC 2018, *TCP Selective Acknowledgment Options*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2018)
- S. Floyd và cộng sự, RFC 2883, *An Extension to the Selective Acknowledgement (SACK) Option for TCP* (DSACK). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2883)
- E. Blanton và cộng sự, RFC 6675, *A Conservative Loss Recovery Algorithm Based on Selective Acknowledgment (SACK) for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6675)
- M. Mathis, N. Dukkipati, Y. Cheng, RFC 6937, *Proportional Rate Reduction for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6937)
- Y. Cheng và cộng sự, RFC 8985, *The RACK-TLP Loss Detection Algorithm for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8985)
- P. Sarolahti và cộng sự, RFC 5682, *Forward RTO-Recovery (F-RTO)*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5682)
- R. Ludwig, M. Meyer, RFC 3522, *The Eifel Detection Algorithm for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3522)
- Linux v6.8: [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2999) (trạng thái, RTO, PRR, undo), [`net/ipv4/tcp_recovery.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L58) (RACK), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2829) (TLP, gửi lại), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L506) (RTO), [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L908).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_recovery`, `tcp_early_retrans`, `tcp_frto`, `tcp_reordering`, `tcp_retries1`, `tcp_retries2`, `tcp_comp_sack_delay_ns`).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_INFO`, `TCP_USER_TIMEOUT`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html), [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html) (`rto_min`).
