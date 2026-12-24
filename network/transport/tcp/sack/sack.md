# SACK (Selective Acknowledgment)

> Đọc sau [tcp.md](../tcp.md) mục 3.2 về option, và [retransmission.md](../retransmission/retransmission.md) mục 2 về hàng đợi gửi lại. Note này đi sâu vào SACK: vì sao ACK cộng dồn không đủ, hai bên thỏa thuận SACK thế nào, option SACK chứa gì, bên nhận chọn khối nào để báo, bên gửi ghi nhận khối đó ra sao, và DSACK. Cách Linux dùng thông tin SACK để kết luận một segment đã mất (RACK) nằm ở retransmission.md mục 4.2.
>
> Điều đáng ngạc nhiên nhất: một ACK chỉ chứa được 3 khối SACK. Trong lab ở mục 2, laptop giữ 4 đoạn rời nhau, nên đoạn cũ nhất biến mất khỏi ACK, dù laptop vẫn đang giữ nó (mục 5). Cũng lab đó, 4 segment mất trong cùng một RTT được gửi lại cùng lúc khi có SACK. Tắt SACK thì lần gửi lại cuối đi sau 80 ms, vì bên gửi chỉ biết từng lỗ hổng một (mục 2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iptables 1.8.7 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> ACK cộng dồn chỉ nói "đã có đủ tới byte N", và không nói gì về các byte phía sau lỗ hổng đầu tiên. SACK là option trong ACK, liệt kê tối đa 4 khối byte đã nhận phía sau lỗ hổng, hay 3 khối khi có Timestamps. Nhờ đó bên gửi biết chính xác đoạn nào còn thiếu, và gửi lại mọi đoạn thiếu trong cùng một RTT.

- **Là gì**: phần mở rộng của TCP, định nghĩa ở RFC 2018, gồm option SACK-Permitted trong SYN và option SACK trong ACK. DSACK (RFC 2883) dùng chính option đó để báo segment nhận trùng.
- **Để làm gì**: để phục hồi nhiều segment mất trong cùng một cửa sổ chỉ trong một RTT, và để bên gửi không gửi lại segment đã tới.
- **Vì sao bên gửi vẫn giữ dữ liệu đã được SACK**: SACK chỉ là thông tin, không phải cam kết. Bên nhận được phép bỏ dữ liệu đã SACK khi thiếu bộ nhớ (RFC 2018 mục 8). Chỉ ACK cộng dồn mới cho bên gửi xóa dữ liệu (mục 6).

## 2. Giới hạn của ACK cộng dồn

Khi nhiều segment mất trong cùng một cửa sổ, ACK cộng dồn chỉ dừng ở lỗ hổng đầu tiên. Không có SACK, Linux phục hồi theo NewReno (RFC 6582). Nó gửi lại segment ở lỗ đầu sau ba ACK lặp. Khi bản gửi lại tới nơi, ACK cộng dồn tiến lên nhưng vẫn chưa qua hết dữ liệu đã gửi. ACK một phần (partial ACK) như vậy cho bên gửi biết còn một lỗ nữa, và nó gửi lại segment kế tiếp ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L212-L237)). Mỗi lỗ tốn một RTT.

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Web server gửi 200 segment đầy, và router nhà mạng bỏ segment thứ 80, 90, 100 và 110. Bốn segment này cùng nằm trong lượt gửi thứ tư của slow start, tức cùng một RTT. Lab chạy hai lần: có SACK như mặc định, và tắt SACK ở laptop để hai bên không thỏa thuận dùng nó. Chương trình `scoreboard` trên server đọc `TCP_INFO` mỗi 50 µs và in mỗi lần trạng thái phục hồi đổi ([retransmission.md](../retransmission/retransmission.md) mục 4.3).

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
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# web server sends 200 full segments to the laptop, and the ISP's router drops
# the 80th, 90th, 100th and 110th, which all leave the server in the same
# round trip. The lab runs twice: with SACK, the default, and with SACK turned
# off on the laptop, so the two hosts do not agree to use it. The server prints
# how its loss recovery state changes. Frames are saved at the server:
# sack.pcap and nosack.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash sack.sh
. ./office.sh
export LC_ALL=C
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms limit 10000
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
moved() {                                     # TCP counters of the web server that changed since the last call
    ip netns exec web env NSTAT_HISTORY=/run/web.nstat nstat "$@" |
        awk 'NR > 1 {printf "%s%s +%s", (NR > 2 ? ", " : ""), $1, $2}'
}
run() {                                       # $1: file for the capture at the server
    for n in 110 100 90 80; do                # the later rules still count every packet
        ip netns exec isp iptables -A FORWARD -i eth1 -m length --length 1500 \
            -m statistic --mode nth --every 1000000 --packet $((n - 1)) -j DROP
    done
    ./capture web:eth0 1500 $1 & capture=$!
    sleep 0.2
    ip netns exec web ./scoreboard server 198.51.100.10 289600 & server=$!
    sleep 0.3
    start=$(date +%s.%N)
    ip netns exec laptop ./scoreboard client 198.51.100.10
    echo "   the laptop has all 200 segments after $(echo "($(date +%s.%N) - $start) * 1000" | bc | cut -d. -f1) ms"
    wait $server $capture
    echo "   web: $(moved TcpRetransSegs TcpExtTCPSackRecovery TcpExtTCPRenoRecovery)"
    ip netns exec isp iptables -F FORWARD
}
moved -n
echo "== SACK on both hosts, the default"
run sack.pcap
echo "== SACK off on the laptop"
ip netns exec laptop sysctl -qw net.ipv4.tcp_sack=0
run nosack.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra -pthread scoreboard.cpp -o scoreboard
unshare --user --map-root-user --net --mount bash sack.sh
# -> == SACK on both hosts, the default
# ->    the laptop has all 200 segments after 149 ms
# ->        t ms  state    unacked sacked lost retrans in flight cwnd ssthresh
# ->       81.06  Open          82      0    0       0        82   84        -
# ->       81.17  Recovery      90     17    2       2        73   79       60
# ->       81.28  Recovery     104     32    4       4        72   72       60
# ->       81.40  Recovery     114     59    4       4        55   60       60
# ->      101.26  Recovery     101     61    2       2        40   60       60
# ->      101.36  Open          16      0    0       0        16   60       60
# ->    web: TcpRetransSegs +4, TcpExtTCPSackRecovery +1
# -> == SACK off on the laptop
# ->    the laptop has all 200 segments after 188 ms
# ->        t ms  state    unacked sacked lost retrans in flight cwnd ssthresh
# ->       80.71  Open          85      0    0       0        85   85        -
# ->       80.82  Recovery      94     18    1       1        76   84       62
# ->      161.18  Open           0      0    0       0         0   62       62
# ->    web: TcpRetransSegs +4, TcpExtTCPRenoRecovery +1
```

</details>

Thời điểm gửi lại đo từ capture ở web server, tính từ lần gửi gốc của mỗi segment:

<div align="center">

| Segment mất | Có SACK, gửi lại sau | Tắt SACK, gửi lại sau |
|---:|---:|---:|
| 80 | 20.1 ms | 20.1 ms |
| 90 | 20.1 ms | 40.0 ms |
| 100 | 20.1 ms | 60.1 ms |
| 110 | 20.1 ms | 80.2 ms |

</div>

Hình dưới vẽ cả hai lần chạy trên cùng thang đo. Mỗi điểm là một segment server gửi, và đường bậc thang là ACK cộng dồn mà server nhận:

<p align="center">
  <img src="images/sack_tseq.svg" alt="Hai đồ thị thời gian theo số thứ tự segment. Có SACK: segment được gửi theo từng lượt slow start lúc 20, 40, 60, 80 ms, bốn chấm cam là bốn lần gửi lại segment 80, 90, 100, 110 cùng lúc ở khoảng 101 ms, và ACK cộng dồn nhảy lên 200 lúc khoảng 121 ms, tải xong sau 149 ms. Tắt SACK: bốn lần gửi lại cách nhau 20 ms, lúc 101, 121, 141, 161 ms, mỗi lần sau bản gốc 20, 40, 60, 80 ms, và ACK cộng dồn leo từng bậc, tải xong sau 188 ms">
</p>

- **Có SACK, cả 4 lỗ được biết cùng lúc.** Output cho thấy server vào Recovery với `lost` 2, rồi `lost` 4 chỉ 0.1 ms sau. Mỗi lỗ bị đánh dấu mất ngay khi segment đầu tiên phía sau nó được SACK, và được gửi lại ngay. Recovery kết thúc sau khoảng một RTT.
- **Tắt SACK, mỗi RTT chỉ lấp được một lỗ.** Recovery kéo dài từ 80.82 tới 161.18 ms, tức 4 RTT, và cả lượt tải chậm hơn 39 ms. Bộ đếm cũng khác: `TCPSackRecovery` khi có SACK, `TCPRenoRecovery` khi không có.

> Không có SACK, Linux còn tắt luôn RACK và tail loss probe: TLP chỉ chạy trên kết nối có SACK ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2846-L2850)), và kết nối không SACK đánh dấu mất theo NewReno ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2975-L2984)). Mất segment cuối vì vậy luôn phải chờ RTO.

## 3. Thỏa thuận SACK

SACK chỉ được dùng khi cả hai bên đồng ý ngay lúc bắt tay:

- **Bên mở kết nối** gửi option SACK-Permitted, kind 4, length 2, trong SYN nếu sysctl `tcp_sack` bằng 1 ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L855-L856)). Trong SYN, hai byte này là `04 02` ([tcp.md](../tcp.md) mục 3.1).
- **Bên nghe** chỉ đáp SACK-Permitted trong SYN-ACK khi SYN có nó và chính nó cũng bật `tcp_sack` ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L938-L939)).
- **Option này không được gửi ngoài SYN** (RFC 2018 mục 2). Kết nối đã mở mà thiếu SACK thì thiếu suốt đời.

Trong lab ở mục 2, SYN của lần chạy đầu ghi `SACK_PERM=1`, và SYN-ACK của server đáp lại y như vậy. Ở lần chạy thứ hai, SYN của laptop không có option này, nên SYN-ACK cũng không có. `ss -tie` in chữ `sack` cho kết nối đã thỏa thuận SACK, và chỉ in `ts` cho kết nối kia.

> Một firewall hay middlebox xóa SACK-Permitted khỏi SYN sẽ làm mọi kết nối đi qua nó mất SACK, mà không có lỗi nào được báo. Khi tải xa chậm bất thường, hãy xem SYN và SYN-ACK ở cả hai đầu.

## 4. Định dạng option SACK

Option SACK có kind 5, length bằng 2 + 8n, rồi tới n khối. Mỗi khối là hai số sequence 32 bit (RFC 2018 mục 3):

- **Left edge** là byte đầu tiên của khối.
- **Right edge** là byte ngay sau byte cuối của khối. Khối 159281 tới 160729 vì vậy dài đúng 1448 byte, tức một segment.

Phần option của header TCP dài tối đa 40 byte. Một option chỉ có SACK thì chứa được 4 khối: 4 byte cho kind, length và hai NOP căn lề, cộng 4 × 8 byte. Timestamps chiếm thêm 12 byte, nên chỉ còn chỗ cho 3 khối. Linux tính đúng như vậy khi dựng ACK ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1013-L1026)). Đây là 40 byte option của frame 236 trong capture ở lab mục 2:

<div align="center">

| Byte | Giá trị | Ý nghĩa |
|---:|:---|:---|
| 0-1 | `01 01` | Hai NOP, căn lề 4 byte |
| 2-11 | `08 0a 9e e8 95 c1 61 07 2f c2` | Timestamps: kind 8, length 10, TSval, TSecr |
| 12-13 | `01 01` | Hai NOP |
| 14-15 | `05 1a` | SACK: kind 5, length 26, tức 2 + 3 × 8 |
| 16-23 | `87 e5 f7 64 87 e5 fd 0c` | Khối 1: 159281 tới 160729 |
| 24-31 | `87 e5 be d4 87 e5 f1 bc` | Khối 2: 144801 tới 157833 |
| 32-39 | `87 e5 86 44 87 e5 b9 2c` | Khối 3: 130321 tới 143353 |

</div>

Trên dây, các cạnh là sequence tuyệt đối. `87 e5 f7 64` là 2279995236, và ISN của server là 2279835955, nên Wireshark hiện số tương đối 159281. Các cạnh nằm trong không gian sequence của bên gửi, nên bên gửi so thẳng chúng với `snd_una` và `snd_nxt`.

## 5. Bên nhận chọn khối

RFC 2018 mục 4 đặt ba quy tắc cho bên nhận:

- **Khối đầu tiên phải chứa segment vừa kích ACK này.** Nhờ đó ACK luôn phản ánh thay đổi mới nhất ở bên nhận.
- **Đưa vào càng nhiều khối càng tốt**, bằng cách lặp lại các khối đã báo gần đây nhất. Một đoạn vì vậy xuất hiện trong ít nhất ba ACK liên tiếp, và mất một vài ACK không làm bên gửi mất thông tin.
- **Gửi ACK cho mỗi segment tới sai thứ tự**, và mỗi ACK đó mang SACK.

Linux giữ tối đa 4 khối trong mảng `selective_acks`, khối mới nhất ở đầu ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/tcp.h#L411-L415)). Mảng thay đổi theo hai sự kiện:

- **Segment tới sai thứ tự** ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4696-L4741)). Nếu segment nối liền một khối có sẵn, khối đó được nới ra và chuyển lên đầu, rồi gộp với khối khác nếu chạm nhau. Nếu không, một khối mới được tạo ở đầu. Mảng đã đủ 4 khối thì khối cuối, tức khối cũ nhất, bị bỏ.
- **Lỗ hổng được lấp** ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4745-L4775)). Khi `rcv_nxt` tiến lên, mọi khối nằm dưới nó bị xóa. Khi hàng đợi out-of-order rỗng, mảng được xóa hết.

Khi dựng ACK, Linux chép các khối theo thứ tự trong mảng, cho tới khi hết 40 byte. Linux nới quy tắc thứ ba của RFC: ba ACK lặp đầu tiên đi ngay, còn từ ACK thứ tư nó gom SACK lại. Nó chờ 5% RTT, tối đa 1 ms, rồi gửi một ACK cho nhiều segment ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5691-L5724)). Hình dưới là các ACK tiêu biểu trong capture ở lab mục 2, mỗi khối SACK là một cột:

<p align="center">
  <img src="images/sack_wireshark.svg" alt="Cửa sổ Wireshark mở sack.pcap với các cột Len, Seq, Ack, Khối 1, Khối 2, Khối 3. Frame 197 ACK 110049 không có khối. Frame 200 ACK 114393 với khối 130321-131769 và 115841-128873. Frame 201, 202 tô đen là server gửi lại Seq 114393 và 128873. Frame 206 và 217 khối đầu lớn dần tới 143353. Frame 218 có khối mới 144801-146249 đứng đầu, ba khối. Frame 219 gửi lại 143353. Frame 235 khối đầu lớn tới 157833. Frame 236 có khối mới 159281-160729 đứng đầu, khối 115841-128873 không còn. Frame 237 gửi lại 157833">
</p>

- **Frame 200 là ACK đầu tiên sau lỗ ở segment 80.** Nó ACK tới 114393 và mang hai khối. Khối đầu, 130321 tới 131769, là segment 91 vừa tới. Khối sau, 115841 tới 128873, là segment 81 tới 89.
- **Frame 206 tới 217: khối đầu dài dần** khi segment 92 tới 99 tới. Khối 81 tới 89 được lặp lại trong mọi ACK.
- **Frame 218: segment 101 tới, tạo khối mới ở đầu.** ACK lúc này có 3 khối, cũng là mức tối đa.
- **Frame 236: segment 111 tới, tạo đoạn thứ tư.** Khối mới đứng đầu, và khối 81 tới 89 bị đẩy ra khỏi ACK vì hết chỗ.

Hình dưới vẽ trạng thái của laptop đúng lúc frame 236:

<p align="center">
  <img src="images/sack_blocks.svg" alt="Hàng trên: laptop đã nhận đúng thứ tự segment 1 tới 79, thiếu segment 80, 90, 100, 110, và giữ bốn đoạn sai thứ tự 81 tới 89 ở vị trí 3, 91 tới 99 ở vị trí 2, 101 tới 109 ở vị trí 1, 111 ở vị trí 0 của mảng selective_acks. Hàng giữa: mảng selective_acks mới nhất ở đầu. Hàng dưới: option SACK chỉ có ba khối 159281-160729, 144801-157833, 130321-143353, ô thứ tư ghi không còn chỗ vì 40 byte đã đầy. Timestamps 12 byte cộng phần đầu SACK 4 byte cộng 3 khối 8 byte là 40 byte">
</p>

Laptop vẫn giữ đoạn 81 tới 89 trong mảng, nhưng không gửi được. Server không mất thông tin, vì nó đã ghi đoạn này từ các ACK trước, như frame 235. Nếu các ACK đó đều mất, server không biết đoạn 81 tới 89 đã tới. Nó có thể gửi lại chúng một cách thừa, và chỉ biết khi ACK cộng dồn vượt qua.

## 6. Bên gửi ghi nhận khối

Mỗi ACK có SACK đi qua hàm `tcp_sacktag_write_queue` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1842-L2035)). Hàm làm sáu việc:

1. **Đọc tối đa 4 khối, và kiểm tra khối đầu có phải DSACK không** (mục 7).
2. **Bỏ khối không hợp lệ.** Khối phải nằm trong khoảng từ `snd_una` tới `snd_nxt` và không được ngược. Khối sai bị bỏ và tăng `TCPSACKDiscard` ([L1245-L1280](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1245-L1280)). Nhờ vậy khối lỗi hay giả mạo không làm bên gửi đánh dấu nhầm segment.
3. **Sắp khối theo sequence**, để đi một lượt từ đầu tới cuối hàng đợi gửi lại ([L1919-L1930](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1919-L1930)). Khối trong ACK không theo thứ tự, vì khối mới nhất đứng đầu.
4. **Bỏ qua phần đã xử lý.** Kernel nhớ các khối của ACK trước, và chỉ duyệt phần mới ([L1936-L1997](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1936-L1997)). ACK liên tiếp lặp lại gần hết các khối, nên việc này tiết kiệm nhiều công.
5. **Đánh dấu từng segment nằm trong khối** ([L1378-L1458](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1378-L1458)). Segment được bật cờ `TCPCB_SACKED_ACKED` và tăng `sacked_out`. Nếu nó đang bị coi là mất, cờ `TCPCB_LOST` được tắt. Segment chưa từng gửi lại mà vẫn nằm dưới SACK cao nhất là bằng chứng đảo thứ tự.
6. **Gộp các segment liền nhau đã được SACK** thành một bộ đệm, để hàng đợi ngắn lại ([L1577](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1577)).

Sau bước này, RACK đọc các cờ vừa đổi để quyết định segment nào đã mất ([retransmission.md](../retransmission/retransmission.md) mục 4.2). Capture ở mục 5 cho thấy kết quả: server gửi lại segment 80 và 90 ngay sau frame 200 (frame 201, 202), segment 100 sau frame 218, segment 110 sau frame 236. Segment 90 được gửi lại khi phía sau nó mới có một segment được SACK. RACK vẫn đánh dấu được, vì tổng số segment được SACK đã vượt 3, và segment 91 gửi sau segment 90 đã tới nơi.

> Dữ liệu được SACK vẫn nằm trong hàng đợi gửi lại. Nếu ACK cộng dồn sau đó dừng ở một segment đã được SACK, bên nhận đã bỏ segment đó (reneging). Linux chờ thêm max(RTT/2, 10 ms) để ACK khác sửa lại, rồi xóa mọi dấu SACK và phục hồi như sau RTO, với bộ đếm `TCPSACKReneging` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3384-L3388), [L2230-L2244](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2230-L2244)).

## 7. DSACK

DSACK (duplicate SACK, RFC 2883) dùng chính option SACK để báo một segment nhận trùng. Quy tắc nằm ở khối đầu tiên:

- **Khối đầu là đoạn nhận trùng.** Nếu đoạn trùng đã nằm dưới ACK cộng dồn, khối đầu nằm dưới số ACK. Nếu đoạn trùng nằm trong một đoạn sai thứ tự, khối thứ hai là cả đoạn chứa nó.
- **Mỗi đoạn trùng chỉ được báo một lần.** Các khối còn lại là khối SACK bình thường.

Bên nhận Linux ghi đoạn trùng vào `duplicate_sack`, và gửi ACK ngay ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4565-L4583), [L4618-L4638](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4618-L4638)). Trong `tcp_sock`, ô `duplicate_sack` nằm ngay trước mảng `selective_acks`. Hàm dựng ACK chỉ việc chép liên tiếp từ ô đó, nên khối DSACK luôn đứng trước các khối thường, rồi bị xóa sau một ACK ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L709-L727)).

Bên gửi nhận ra DSACK khi khối đầu nằm dưới số ACK, hay nằm gọn trong khối thứ hai ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1282-L1319)). Nó dùng DSACK vào hai việc:

- **Phát hiện gửi lại thừa.** Mỗi DSACK cho một bản gửi lại làm giảm số bản gửi lại chưa được xác nhận là thừa. Khi con số này về 0, kernel undo việc giảm cwnd ([retransmission.md](../retransmission/retransmission.md) mục 7).
- **Học mức đảo thứ tự của đường.** Mỗi DSACK nới cửa sổ đảo thứ tự của RACK thêm một bậc min_RTT/4 ([tcp_recovery.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_recovery.c#L187-L210)).

Lab ở retransmission.md mục 7 có một DSACK thật: laptop ACK 108601 kèm khối 46337 tới 47785. Khối này nằm dưới số ACK, vì laptop đã có segment đó trước khi bản gửi lại tới.

## 8. Sai lầm thường gặp

1. **Tắt SACK theo hướng dẫn cũ về lỗi SACK Panic.** CVE-2019-11477 là lỗi tràn số khi Linux xử lý SACK, và cách né tạm là `tcp_sack` = 0. Lỗi đã được vá trong kernel từ 2019. Giữ SACK tắt nghĩa là mỗi RTT chỉ lấp được một lỗ (mục 2).
2. **Nghĩ ACK luôn liệt kê mọi đoạn đã nhận.** Một ACK chỉ có 3 khối khi có Timestamps, và đoạn cũ nhất bị đẩy ra (mục 5).
3. **Nghĩ bên gửi được xóa dữ liệu đã SACK.** Bên nhận được phép bỏ dữ liệu đã SACK, nên chỉ ACK cộng dồn mới cho phép xóa (mục 6).
4. **Đọc khối DSACK như khối SACK bình thường.** Khối đầu nằm dưới số ACK là báo nhận trùng, không phải dữ liệu mới (mục 7).
5. **Không kiểm SYN khi tải xa chậm.** Middlebox xóa SACK-Permitted thì cả kết nối không có SACK (mục 3).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Bật hay tắt SACK | `sysctl net.ipv4.tcp_sack`, mặc định 1 |
| Xem kết nối có SACK không | `ss -tie`: có chữ `sack` |
| SACK-Permitted | kind 4, length 2, chỉ trong SYN và SYN-ACK |
| Option SACK | kind 5, length 2 + 8n, tối đa 4 khối, 3 khối khi có Timestamps |
| Khối | left edge là byte đầu, right edge là byte ngay sau byte cuối |
| Lọc ACK có SACK trong Wireshark | `tcp.options.sack_le` |
| Bộ đếm | `nstat -az TcpExtTCPSackRecovery TcpExtTCPRenoRecovery TcpExtTCPSACKDiscard TcpExtTCPDSACKRecv TcpExtTCPSACKReneging` |
| Số segment được SACK của một kết nối | `TCP_INFO`: `tcpi_sacked` |

</div>

- ACK cộng dồn chỉ chỉ ra lỗ đầu tiên. SACK chỉ ra mọi đoạn đã tới phía sau, nên mọi lỗ được lấp trong một RTT.
- Bên nhận đặt khối mới nhất ở đầu và lặp lại các khối gần đây. Khi có hơn 3 đoạn, đoạn cũ nhất không vừa trong ACK.
- SACK chỉ là thông tin. Bên gửi giữ dữ liệu tới khi ACK cộng dồn vượt qua, và dùng DSACK để biết mình đã gửi lại thừa.

## 10. Nguồn tham khảo

- M. Mathis và cộng sự, RFC 2018, *TCP Selective Acknowledgment Options*, mục 2 (SACK-Permitted), 3 (định dạng), 4 (bên nhận), 8 (reneging). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2018)
- S. Floyd và cộng sự, RFC 2883, *An Extension to the Selective Acknowledgement (SACK) Option for TCP* (DSACK). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2883)
- E. Blanton và cộng sự, RFC 6675, *A Conservative Loss Recovery Algorithm Based on Selective Acknowledgment (SACK) for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6675)
- T. Henderson và cộng sự, RFC 6582, *The NewReno Modification to TCP's Fast Recovery Algorithm*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6582)
- E. Blanton, M. Allman, RFC 3708, *Using TCP Duplicate Selective Acknowledgement (DSACKs) and Stream Control Transmission Protocol (SCTP) Duplicate Transmission Sequence Numbers (TSNs) to Detect Spurious Retransmissions*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3708)
- Linux v6.8: [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L1842) (bên gửi), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4696) (bên nhận), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1013) (dựng option), [`include/linux/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/tcp.h#L411).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_sack`, `tcp_dsack`, `tcp_comp_sack_delay_ns`).
- Red Hat, *TCP SACK PANIC - Kernel vulnerabilities - CVE-2019-11477, CVE-2019-11478 & CVE-2019-11479*. [access.redhat.com](https://access.redhat.com/security/vulnerabilities/tcpsack)
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_INFO`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html).
