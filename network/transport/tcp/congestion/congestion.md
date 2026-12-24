# Điều khiển tắc nghẽn (congestion control)

> Đọc sau [tcp.md](../tcp.md) và [retransmission.md](../retransmission/retransmission.md) mục 2, vì điều khiển tắc nghẽn dùng chính `in_flight` và các trạng thái Open, Disorder, CWR, Recovery, Loss ở đó. Note này đi qua cách Linux tăng và giảm cửa sổ tắc nghẽn: kernel giữ biến nào, mỗi ACK đi qua đâu, slow start và HyStart, hàm bậc ba của CUBIC, bốn kiểu tín hiệu làm cwnd giảm, ECN, và cwnd khi ứng dụng gửi ít. Giới hạn do bên nhận đặt ra nằm ở [flow-control.md](../flow-control/flow-control.md). Cỡ của từng segment nằm ở [segmentation.md](../segmentation/segmentation.md).
>
> Điều đáng ngạc nhiên nhất: CUBIC không tăng cwnd theo số ACK mà theo đồng hồ. Sau lần mất ở cwnd 88, nó tính trước rằng cwnd sẽ quay lại 88 sau K = 4.07 s, và cwnd đo được bám đường cong đó, sai không quá 1.5 segment (mục 4.3). Reno, không có HyStart, kết thúc slow start bằng việc gửi lại 84 segment, còn CUBIC thoát slow start ở cwnd 70 trước khi mất gì (mục 3.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8 với HZ=1000, g++ 11.4, glibc 2.35, iproute2 5.15, nftables 1.0.2 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Không ai báo cho bên gửi biết đường ở giữa còn chứa được bao nhiêu. Bên gửi tự đoán bằng cửa sổ tắc nghẽn (congestion window, cwnd): số segment tối đa được phép trên đường cùng lúc. Lõi TCP quyết định lúc nào tăng và lúc nào giảm. Module như Reno hay CUBIC quyết định tăng bao nhiêu và giảm còn bao nhiêu.

- **Là gì**: phần của bên gửi giữ hai số cwnd và ssthresh, rồi chỉnh chúng theo từng ACK và từng tín hiệu tắc nghẽn (RFC 5681). Linux tách phần tính toán thành module. Mặc định là CUBIC (RFC 9438), còn Reno luôn có sẵn.
- **Để làm gì**: để nhiều kết nối chia nhau một link mà không làm nó sụp. Bên gửi chỉ có tối đa min(cwnd, cửa sổ nhận) segment chưa được ACK, nên khi đường ở giữa chậm hơn hai đầu, tốc độ gửi là khoảng cwnd × MSS / RTT.
- **Vì sao dựa vào mất packet**: router nào cũng bỏ packet khi hàng đợi tràn, nên mất packet là tín hiệu có trên mọi đường. ECN cho router báo sớm mà không bỏ packet (mục 6). CUBIC dùng thêm việc RTT tăng để thoát slow start sớm (mục 3.3).

## 2. Trạng thái của bên gửi

### 2.1. Cwnd, ssthresh và BDP

Bên gửi giữ trạng thái tắc nghẽn trong `struct tcp_sock`. Bảng dưới là các biến chính và trường `TCP_INFO` đọc được chúng:

<div align="center">

| Biến trong kernel | Trường của `tcp_info` | Ý nghĩa |
|:---|:---|:---|
| `snd_cwnd` | `tcpi_snd_cwnd` | Số segment tối đa trên đường, ban đầu 10 |
| `snd_ssthresh` | `tcpi_snd_ssthresh` | Ngưỡng giữa slow start và congestion avoidance, ban đầu 0x7fffffff |
| `snd_cwnd_cnt` | Không có | Đếm segment được ACK để cộng cwnd thêm 1 (mục 4.1) |
| `prior_cwnd`, `high_seq` | Không có | Cwnd và `snd_nxt` lúc bắt đầu giảm (mục 5.1) |
| `prr_delivered`, `prr_out` | Không có | Hai bộ đếm của PRR (mục 5.3) |
| `max_packets_out`, `is_cwnd_limited` | Không có | Ứng dụng có dùng hết cwnd không (mục 7.1) |
| `lsndtime` | `tcpi_last_data_sent` | Lần gửi dữ liệu gần nhất (mục 7.2) |

</div>

Mỗi lần gửi, bên gửi so cwnd với số segment còn trên đường, `in_flight` ([retransmission.md](../retransmission/retransmission.md) mục 2.1). Segment mới chỉ đi khi `in_flight` nhỏ hơn cwnd. Ssthresh chia kết nối thành hai pha ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1271-L1274)): cwnd nhỏ hơn ssthresh là slow start (mục 3), còn lại là congestion avoidance (mục 4).

Cwnd ban đầu là 10 segment ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L241), RFC 6928). Kernel đặt nó khi bắt tay xong. Nếu SYN hay SYN-ACK phải gửi lại hơn một lần, cwnd bắt đầu từ 1 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L6196-L6206)). Option `initcwnd` của route thay được con số 10 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L993-L1000)). Ssthresh ban đầu là 0x7fffffff, tức vô hạn ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L443)), nên `ss` chưa in nó cho tới lần giảm đầu.

Cwnd bao nhiêu thì link không rảnh được tính bằng tích băng thông nhân độ trễ (bandwidth-delay product, BDP). Link của các lab trong note, trừ mục 4.4, chạy 10 Mbit/s. Mỗi frame 1514 byte mất 1.21 ms trên link đó, và RTT khi hàng đợi trống là 40.3 ms:

$$
\text{BDP} = \frac{40.3\ \text{ms}}{1.21\ \text{ms}} \approx 33\ \text{segment}
$$

Cwnd nhỏ hơn 33 thì link có lúc rảnh. Cwnd lớn hơn 33 thì phần dư nằm trong hàng đợi của router và chỉ làm RTT tăng. Hàng đợi chứa 50 packet, nên khi cwnd vượt khoảng 33 + 50 = 83, router bắt đầu bỏ packet.

### 2.2. Đường đi của một ACK

Linux tách điều khiển tắc nghẽn làm hai phần. Lõi TCP chạy máy trạng thái của [retransmission.md](../retransmission/retransmission.md) mục 2.2 và quyết định lúc nào tăng, lúc nào giảm. Module cài một `struct tcp_congestion_ops` gồm các hook ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1098-L1148)) và chỉ tính con số. Hình dưới là đường đi của một ACK, cùng lối vào riêng của RTO:

<p align="center">
  <img src="images/ack_path.svg" alt="Sơ đồ hai cột. Cột trái là lõi TCP: tcp_ack nhận ACK, tcp_clean_rtx_queue xóa segment đã được ACK và lấy mẫu RTT, tcp_fastretrans_alert đổi trạng thái, tcp_cong_control rẽ hai nhánh: tcp_cwnd_reduction với PRR khi đang CWR hay Recovery, tcp_cong_avoid khi Open hay Disorder; sau đó tcp_update_pacing_rate và tcp_write_xmit gửi khi in_flight nhỏ hơn cwnd. Cột phải là hook của module: pkts_acked cho HyStart, ssthresh khi bắt đầu giảm, cong_avoid khi tăng. Phía dưới đường kẻ, tcp_enter_loss khi RTO hết hạn gọi ssthresh và set_state">
</p>

- **Lấy mẫu RTT.** `tcp_clean_rtx_queue` xóa segment đã được ACK, rồi gọi hook `pkts_acked` với RTT vừa đo ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3450-L3456)). CUBIC dùng hook này để giữ RTT nhỏ nhất và chạy HyStart (mục 3.3).
- **Đổi trạng thái.** `tcp_fastretrans_alert` chạy máy trạng thái. Khi bắt đầu vào Recovery, hay vào CWR vì ACK mang ECE, kernel gọi `tcp_init_cwnd_reduction` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2649-L2661)). Hàm này ghi `prior_cwnd`, đặt `high_seq` bằng `snd_nxt`, và lấy ssthresh mới từ hook `ssthresh`.
- **Giảm hay tăng.** `tcp_cong_control` chọn một trong hai nhánh ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3536-L3554)). Đang CWR hay Recovery thì PRR hạ cwnd dần (mục 5.3). Còn lại, nếu ACK báo dữ liệu mới tới nơi, kernel gọi hook `cong_avoid` để tăng cwnd ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3516-L3529)). ACK lặp không làm cwnd tăng.
- **Tốc độ pacing.** Cuối cùng kernel tính lại tốc độ pacing ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L929-L961)). Nó bằng 2 lần cwnd × MSS / srtt khi cwnd chưa tới nửa ssthresh, và 1.2 lần sau đó. Con số này quyết định cỡ gói TSO ([segmentation.md](../segmentation/segmentation.md) mục 3.2). Packet chỉ thật sự được dàn đều theo nó khi có qdisc fq hay pacing trong TCP, chi tiết ở [pacing.md](../pacing/pacing.md).
- **RTO.** Timer không đi qua ACK. `tcp_enter_loss` gọi hook `ssthresh`, đặt cwnd bằng `in_flight` + 1, rồi chuyển sang Loss ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2174-L2209)). Hook `set_state` chạy trước mỗi lần đổi trạng thái ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L37-L46)). CUBIC dùng nó để xóa trạng thái của mình khi vào Loss (mục 5.2).

Bảng dưới so các hook của Reno ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L533-L540)) và CUBIC ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L476-L486)):

<div align="center">

| Hook | Kernel gọi khi | Reno | CUBIC |
|:---|:---|:---|:---|
| `ssthresh` | Bắt đầu giảm: Recovery, CWR hay Loss | cwnd / 2, ít nhất 2 | cwnd × 717/1024, ít nhất 2, và ghi W_max |
| `cong_avoid` | ACK báo dữ liệu mới, không trong CWR hay Recovery | Slow start, rồi +1 mỗi RTT | Slow start, rồi hàm bậc ba |
| `pkts_acked` | ACK xóa segment khỏi hàng đợi gửi lại | Không dùng | RTT nhỏ nhất và HyStart |
| `set_state` | Trước mỗi lần đổi trạng thái | Không dùng | Vào Loss thì xóa hết trạng thái |
| `cwnd_event` | Gửi lại sau lúc đường trống, và vài sự kiện khác | Không dùng | Dời mốc thời gian của hàm bậc ba (mục 7.2) |
| `undo_cwnd` | Một lần giảm hóa ra oan | max(cwnd, prior_cwnd) | Như Reno |
| `cong_control` | Thay cả hai nhánh giảm và tăng | Không dùng | Không dùng, BBR dùng (mục 8) |

</div>

## 3. Khởi động chậm (slow start)

### 3.1. Quy tắc tăng

Trong slow start, mỗi segment được ACK làm cwnd tăng 1 ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L458-L466)):

$$
\texttt{cwnd} \leftarrow \min(\texttt{cwnd} + \texttt{acked},\ \texttt{ssthresh})
$$

Trong đó `acked` là số segment vừa được ACK hay SACK. Một ACK phủ 2 segment cộng 2, nên cwnd vẫn gấp đôi mỗi RTT dù bên nhận dùng delayed ACK. Khi cwnd chạm ssthresh, phần `acked` còn dư được chuyển sang congestion avoidance. Ba điều kiện khác quyết định cwnd có tăng hay không:

- **ACK phải báo dữ liệu mới tới nơi**, và kết nối không ở CWR hay Recovery (mục 2.2).
- **Ứng dụng phải dùng cwnd.** Trong slow start, Linux chỉ cho cwnd tăng tới gấp đôi số segment trên đường nhiều nhất trong cửa sổ trước ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1323-L1348)). Mục 7.1 đo quy tắc này.
- **Ssthresh ban đầu vô hạn**, nên slow start chỉ dừng khi mất packet, hay khi HyStart đặt ssthresh (mục 3.3).

Gấp đôi mỗi RTT nghĩa là sau n RTT cwnd là 10 × 2ⁿ. Với BDP 33, chỉ 2 RTT là đủ. Nhưng bên gửi không biết BDP, nên nếu không có gì khác, nó gấp đôi tới khi hàng đợi tràn.

### 3.2. Slow start trên link 10 Mbit/s

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1. Link từ nhà mạng về văn phòng chạy 10 Mbit/s với hàng đợi 50 packet, và mỗi chiều trễ 20 ms. Web server gửi 12.5 MB cho laptop hai lần, lần đầu bằng CUBIC, lần sau bằng Reno. Một thread đọc `TCP_INFO` mỗi mili giây và ghi vào file CSV. Nó in một dòng mỗi 40 ms trong 800 ms đầu, rồi chỉ in lúc bắt đầu và kết thúc mỗi lần giảm cwnd.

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
// The server sends SIZE bytes with the congestion control ALGO. Every
// millisecond it reads TCP_INFO and writes one CSV row: time, state, cwnd,
// ssthresh, smoothed RTT, unacked, lost and resent segments, CE marks. It
// prints a line when ssthresh changes, when the connection starts or ends a
// reduction (CWR, Recovery, Loss), and every PERIOD ms until UNTIL ms if both
// are given. The client reads everything.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cwnd.cpp -o cwnd
//   ./cwnd server 198.51.100.10 SIZE ALGO CSV [PERIOD UNTIL]    and    ./cwnd client 198.51.100.10
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static const char* state_name(int s) {
    static const char* names[] = {"Open", "Disorder", "CWR", "Recovery", "Loss"};
    return s >= 0 && s <= 4 ? names[s] : "?";
}

static tcp_info read_info(int fd) {
    tcp_info a{}, b{};
    socklen_t len = sizeof a;
    do {                                          // cwnd is read without the socket lock
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &a, &len);
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &b, &len);
    } while (a.tcpi_snd_cwnd != b.tcpi_snd_cwnd || a.tcpi_ca_state != b.tcpi_ca_state);
    return b;
}

static void print_line(double ms, const tcp_info& ti) {
    char st[16] = "-";
    if (ti.tcpi_snd_ssthresh < 100000) snprintf(st, sizeof st, "%u", ti.tcpi_snd_ssthresh);
    printf("   %7.1f ms  %-8s  cwnd %3u  ssthresh %3s  rtt %5.1f ms  unacked %3u  lost %2u  resent %u\n", ms,
           state_name(ti.tcpi_ca_state), ti.tcpi_snd_cwnd, st, ti.tcpi_rtt / 1000.0, ti.tcpi_unacked,
           ti.tcpi_lost, ti.tcpi_total_retrans);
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
        while (recv(fd, buf, sizeof buf, 0) > 0) {}
        return 0;
    }

    if (argc < 6) return 1;
    int period = argc > 7 ? atoi(argv[6]) : 0;
    double until = argc > 7 ? atof(argv[7]) : 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, argv[4], strlen(argv[4]));   // inherited by accept()
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> done{false};
    std::thread sampler([&] {
        FILE* csv = fopen(argv[5], "w");
        fprintf(csv, "ms,state,cwnd,ssthresh,srtt_ms,unacked,lost,retrans_out,total_retrans,delivered,delivered_ce\n");
        int last_state = -1;
        unsigned last_ssthresh = 0;
        double next_print = 0;
        while (!done) {
            tcp_info ti = read_info(conn);
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            unsigned ssthresh = ti.tcpi_snd_ssthresh < 100000 ? ti.tcpi_snd_ssthresh : 0;
            fprintf(csv, "%.2f,%u,%u,%u,%.2f,%u,%u,%u,%u,%u,%u\n", ms, ti.tcpi_ca_state, ti.tcpi_snd_cwnd, ssthresh,
                    ti.tcpi_rtt / 1000.0, ti.tcpi_unacked, ti.tcpi_lost, ti.tcpi_retrans, ti.tcpi_total_retrans,
                    ti.tcpi_delivered, ti.tcpi_delivered_ce);
            bool reducing = ti.tcpi_ca_state >= 2, was_reducing = last_state >= 2;
            bool changed = reducing != was_reducing || (reducing && ti.tcpi_ca_state != last_state) ||
                           ti.tcpi_snd_ssthresh != last_ssthresh;
            bool tick = period && ms >= next_print && ms < until;
            if (changed || tick) print_line(ms, ti);
            if (tick) next_print += period;
            last_state = ti.tcpi_ca_state;
            last_ssthresh = ti.tcpi_snd_ssthresh;
            usleep(1000);
        }
        fclose(csv);
    });
    static char chunk[1 << 20];
    memset(chunk, 'x', sizeof chunk);
    for (long left = atol(argv[3]); left > 0;) {
        ssize_t n = send(conn, chunk, std::min<long>(left, sizeof chunk), 0);
        if (n <= 0) break;
        left -= n;
    }
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                         // the client has read everything
    done = true;
    sampler.join();
    tcp_info ti = read_info(conn);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    printf("   %s: %ld bytes in %.0f ms, %u segments resent, %u delivered with CE\n", argv[4], atol(argv[3]), ms,
           ti.tcpi_total_retrans, ti.tcpi_delivered_ce);
}
```

```bash
#!/bin/bash
# The network of office.sh, but the ISP's link toward the office carries
# 10 Mbit/s with a queue of 50 packets, and each direction has 20 ms of delay,
# so a round trip takes 40 ms. The web server sends 12.5 MB to the laptop,
# first with CUBIC, then with Reno. It prints its congestion window every
# 40 ms for the first 800 ms, then each reduction, and keeps every sample in
# cwnd_cubic.csv and cwnd_reno.csv. Needs no root:
#   unshare --user --map-root-user --net --mount bash cwnd.sh
. ./office.sh
export LC_ALL=C NSTAT_HISTORY=/run/web.nstat
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec web tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
for algo in cubic reno; do
    echo "== $algo"
    ip netns exec web nstat -n
    ip netns exec web ./cwnd server 198.51.100.10 12500000 $algo cwnd_$algo.csv 40 800 & server=$!
    sleep 0.3
    ip netns exec laptop ./cwnd client 198.51.100.10
    wait $server
    ip netns exec web nstat TcpRetransSegs 'TcpExtTCPHystart*' | awk 'NR > 1 { printf "   %s %s\n", $1, $2 }'
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cwnd.cpp -o cwnd
unshare --user --map-root-user --net --mount bash cwnd.sh
# -> == cubic
# ->        0.6 ms  Open      cwnd  10  ssthresh   -  rtt  40.3 ms  unacked   0  lost  0  resent 0
# ->       40.2 ms  Open      cwnd  10  ssthresh   -  rtt  40.3 ms  unacked  10  lost  0  resent 0
# ->       80.8 ms  Open      cwnd  20  ssthresh   -  rtt  46.0 ms  unacked  20  lost  0  resent 0
# ->      120.2 ms  Open      cwnd  39  ssthresh   -  rtt  48.2 ms  unacked  39  lost  0  resent 0
# ->      160.6 ms  Open      cwnd  70  ssthresh   -  rtt  55.0 ms  unacked  70  lost  0  resent 0
# ->      161.7 ms  Open      cwnd  70  ssthresh  70  rtt  55.4 ms  unacked  70  lost  0  resent 0
# ->      200.9 ms  Open      cwnd  71  ssthresh  70  rtt  58.3 ms  unacked  71  lost  0  resent 0
# ->      241.1 ms  Open      cwnd  73  ssthresh  70  rtt  77.8 ms  unacked  73  lost  0  resent 0
# ->      280.3 ms  Open      cwnd  74  ssthresh  70  rtt  85.5 ms  unacked  74  lost  0  resent 0
# ->      320.5 ms  Open      cwnd  76  ssthresh  70  rtt  87.1 ms  unacked  76  lost  0  resent 0
# ->      360.6 ms  Open      cwnd  78  ssthresh  70  rtt  89.4 ms  unacked  78  lost  0  resent 0
# ->      400.7 ms  Open      cwnd  79  ssthresh  70  rtt  91.8 ms  unacked  79  lost  0  resent 0
# ->      441.0 ms  Open      cwnd  81  ssthresh  70  rtt  93.1 ms  unacked  81  lost  0  resent 0
# ->      480.2 ms  Open      cwnd  83  ssthresh  70  rtt  95.2 ms  unacked  83  lost  0  resent 0
# ->      520.4 ms  Open      cwnd  84  ssthresh  70  rtt  97.2 ms  unacked  84  lost  0  resent 0
# ->      560.7 ms  Open      cwnd  86  ssthresh  70  rtt  99.0 ms  unacked  86  lost  0  resent 0
# ->      601.0 ms  Open      cwnd  88  ssthresh  70  rtt 100.6 ms  unacked  88  lost  0  resent 0
# ->      604.3 ms  Recovery  cwnd  87  ssthresh  61  rtt 100.3 ms  unacked  90  lost  1  resent 1
# ->      640.2 ms  Recovery  cwnd  77  ssthresh  61  rtt 101.0 ms  unacked 109  lost  2  resent 2
# ->      680.5 ms  Recovery  cwnd  65  ssthresh  61  rtt 101.0 ms  unacked 130  lost  4  resent 4
# ->      720.6 ms  Recovery  cwnd  61  ssthresh  61  rtt  97.1 ms  unacked 118  lost  3  resent 5
# ->      760.9 ms  Recovery  cwnd  61  ssthresh  61  rtt  80.4 ms  unacked 107  lost  1  resent 5
# ->      772.6 ms  Open      cwnd  61  ssthresh  61  rtt  74.7 ms  unacked  61  lost  0  resent 5
# ->     2583.1 ms  Recovery  cwnd  83  ssthresh  58  rtt 101.3 ms  unacked  86  lost  1  resent 6
# ->     2683.8 ms  Open      cwnd  58  ssthresh  58  rtt 101.1 ms  unacked  58  lost  0  resent 6
# ->     7032.4 ms  Recovery  cwnd  83  ssthresh  58  rtt 101.3 ms  unacked  86  lost  1  resent 7
# ->     7132.7 ms  Open      cwnd  58  ssthresh  58  rtt 101.0 ms  unacked  58  lost  0  resent 7
# ->     9860.5 ms  Recovery  cwnd  83  ssthresh  58  rtt 101.3 ms  unacked  86  lost  1  resent 8
# ->     9961.0 ms  Open      cwnd  58  ssthresh  58  rtt 101.1 ms  unacked  58  lost  0  resent 8
# ->    cubic: 12500000 bytes in 10545 ms, 8 segments resent, 0 delivered with CE
# ->    TcpRetransSegs 8
# ->    TcpExtTCPHystartDelayDetect 1
# ->    TcpExtTCPHystartDelayCwnd 70
# -> == reno
# ->        0.5 ms  Open      cwnd  10  ssthresh   -  rtt  40.2 ms  unacked   0  lost  0  resent 0
# ->       41.0 ms  Open      cwnd  10  ssthresh   -  rtt  40.2 ms  unacked  10  lost  0  resent 0
# ->       80.2 ms  Open      cwnd  20  ssthresh   -  rtt  45.9 ms  unacked  20  lost  0  resent 0
# ->      120.4 ms  Open      cwnd  39  ssthresh   -  rtt  48.0 ms  unacked  39  lost  0  resent 0
# ->      160.8 ms  Open      cwnd  70  ssthresh   -  rtt  54.9 ms  unacked  70  lost  0  resent 0
# ->      201.0 ms  Open      cwnd 104  ssthresh   -  rtt  58.8 ms  unacked 104  lost  0  resent 0
# ->      240.2 ms  Open      cwnd 136  ssthresh   -  rtt  77.8 ms  unacked 136  lost  0  resent 0
# ->      280.6 ms  Disorder  cwnd 167  ssthresh   -  rtt  96.9 ms  unacked 169  lost  0  resent 0
# ->      281.6 ms  Recovery  cwnd 164  ssthresh  83  rtt  97.3 ms  unacked 169  lost  3  resent 1
# ->      320.9 ms  Recovery  cwnd 114  ssthresh  83  rtt 100.5 ms  unacked 169  lost 36  resent 17
# ->      360.2 ms  Recovery  cwnd  83  ssthresh  83  rtt 101.4 ms  unacked 169  lost 66  resent 47
# ->      400.4 ms  Recovery  cwnd  83  ssthresh  83  rtt  89.9 ms  unacked 152  lost 68  resent 84
# ->      440.7 ms  Recovery  cwnd  83  ssthresh  83  rtt  76.1 ms  unacked 118  lost 34  resent 84
# ->      481.0 ms  Recovery  cwnd  83  ssthresh  83  rtt  95.5 ms  unacked  85  lost  1  resent 84
# ->      482.1 ms  Open      cwnd  83  ssthresh  83  rtt  96.1 ms  unacked  83  lost  0  resent 84
# ->      520.2 ms  Open      cwnd  83  ssthresh  83  rtt 100.4 ms  unacked  83  lost  0  resent 84
# ->      560.4 ms  Open      cwnd  83  ssthresh  83  rtt 100.5 ms  unacked  83  lost  0  resent 84
# ->      600.6 ms  Open      cwnd  84  ssthresh  83  rtt 100.4 ms  unacked  84  lost  0  resent 84
# ->      640.8 ms  Open      cwnd  84  ssthresh  83  rtt 100.5 ms  unacked  84  lost  0  resent 84
# ->      681.1 ms  Open      cwnd  84  ssthresh  83  rtt 100.5 ms  unacked  84  lost  0  resent 84
# ->      685.4 ms  Recovery  cwnd  83  ssthresh  42  rtt 100.5 ms  unacked  86  lost  1  resent 85
# ->      720.3 ms  Recovery  cwnd  69  ssthresh  42  rtt 100.5 ms  unacked 100  lost  1  resent 85
# ->      760.5 ms  Recovery  cwnd  52  ssthresh  42  rtt 100.5 ms  unacked 117  lost  1  resent 85
# ->      785.9 ms  Open      cwnd  42  ssthresh  42  rtt 101.4 ms  unacked  42  lost  0  resent 85
# ->     4069.0 ms  Recovery  cwnd  84  ssthresh  42  rtt 101.3 ms  unacked  87  lost  1  resent 86
# ->     4219.2 ms  Open      cwnd  42  ssthresh  42  rtt  59.2 ms  unacked  42  lost  0  resent 87
# ->     7502.3 ms  Recovery  cwnd  84  ssthresh  42  rtt 101.3 ms  unacked  87  lost  1  resent 88
# ->     7652.6 ms  Open      cwnd  42  ssthresh  42  rtt  59.1 ms  unacked  42  lost  0  resent 89
# ->    reno: 12500000 bytes in 10544 ms, 89 segments resent, 0 delivered with CE
# ->    TcpRetransSegs 89
```

</details>

Hình dưới vẽ 800 ms đầu của hai lần chạy, lấy từ hai file CSV:

<p align="center">
  <img src="images/slow_start.svg" alt="Đồ thị cwnd theo thời gian từ 0 tới 800 ms của CUBIC và Reno. Cả hai đi 10, 20, 39, 70 trong 160 ms đầu. CUBIC dừng ở 70 khi HyStart đặt ssthresh lúc 162 ms, tăng chậm lên 88 rồi mất lần đầu lúc 604 ms. Reno tăng tiếp lên 167, vào Recovery lúc 282 ms, xuống 83, rồi giảm còn 42 lúc 685 ms. Đường BDP ở 33 và BDP cộng hàng đợi ở 83. Panel dưới là srtt, từ 40 ms lên khoảng 100 ms khi hàng đợi đầy">
</p>

- **Hai thuật toán gấp đôi y hệt nhau.** Cwnd đi 10, 20, 39 rồi 70 ở cả hai lần chạy, vì cả hai dùng chung hàm `tcp_slow_start` của lõi TCP.
- **Reno đi tiếp tới 167.** Đường chỉ chứa 83 segment, nên suốt RTT cuối của slow start, Reno gửi vào một hàng đợi đã đầy. Lúc vào Recovery ở 281.6 ms, ssthresh là 167 / 2 = 83. Có lúc 68 segment cùng bị đánh dấu mất, và Reno gửi lại 84 segment trong 200 ms Recovery.
- **CUBIC dừng ở 70 trước khi mất gì.** Lúc 161.7 ms, HyStart thấy RTT tăng và đặt ssthresh bằng cwnd hiện tại, 70. Bộ đếm `TcpExtTCPHystartDelayDetect` bằng 1 cho biết detector độ trễ đã kích hoạt (mục 3.3).
- **Sau HyStart, CUBIC tăng khoảng 5% mỗi RTT.** Cwnd đi từ 70 lên 88 trong 440 ms, rồi mất lần đầu ở 604.3 ms. Lần đó chỉ 5 segment phải gửi lại. Mục 4.2 giải thích con số 5%.

Hai lần chạy cùng xong sau 10.54 s, vì từ khi cwnd vượt 33, link luôn đầy. Khác biệt nằm ở số segment gửi lại: Reno 89, CUBIC 8.

### 3.3. HyStart

HyStart (hybrid slow start) là phần slow start riêng của CUBIC. Nó muốn thoát slow start khi cwnd vừa tới BDP, trước khi hàng đợi tràn. HyStart chạy trong hook `pkts_acked`, khi kết nối còn trong slow start và cwnd đã từ 16 segment trở lên ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L448-L474)). Nó chia thời gian thành các round. Round mới bắt đầu ở ACK đầu tiên vượt `end_seq`, và `end_seq` là `snd_nxt` lúc round trước bắt đầu ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L118-L127)). Trong mỗi round có hai detector ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L386-L446)):

<div align="center">

| Detector | Đo gì | Thoát slow start khi | Trong lab |
|:---|:---|:---|:---|
| Độ trễ (delay) | RTT nhỏ nhất của các mẫu trong round, khi đã có đủ 8 mẫu | Lớn hơn RTT nhỏ nhất từ trước, cộng clamp(RTT nhỏ nhất / 8, 4 ms, 16 ms) | Kích hoạt ở cwnd 70 |
| Chuỗi ACK (ACK train) | Thời gian từ đầu round tới ACK mới nhất, khi các ACK cách nhau không quá 2 ms | Dài hơn nửa RTT nhỏ nhất | Không kích hoạt |

</div>

Khi một detector kích hoạt, HyStart đặt ssthresh bằng cwnd, nên slow start dừng ngay ở ACK sau. Với RTT nhỏ nhất 40.3 ms của lab, ngưỡng của detector độ trễ là 40.3 / 8 ≈ 5 ms, tức 45.3 ms. Detector kích hoạt ở 161.7 ms, nghĩa là mọi mẫu RTT từ đầu round tới lúc đó đều trên 45.3 ms, vì hàng đợi ở router nhà mạng bắt đầu đầy. Srtt lúc đó là 55.4 ms.

Detector chuỗi ACK không kích hoạt, dù trong slow start laptop ACK từng segment, mỗi ACK cách nhau khoảng 1.2 ms. Lý do nằm ở cách chia round:

- **ACK tới theo từng chuỗi.** ACK của mỗi RTT tới thành một chuỗi cách nhau 1.2 ms, rồi nghỉ khoảng 30 ms trước chuỗi sau (capture ở mục 6.2).
- **Round bắt đầu giữa chuỗi.** Lúc round trước bắt đầu, bên gửi đã gửi phần đầu của lượng dữ liệu sẽ sinh ra chuỗi ACK tiếp theo. `end_seq` vì vậy rơi vào giữa chuỗi đó, và detector chỉ đo được phần đuôi của chuỗi.
- **Phần đuôi quá ngắn.** Ngưỡng là nửa RTT nhỏ nhất cộng một chút, khoảng 20.7 ms. Một khoảng nghỉ trên 2 ms thì `last_ack` không được cập nhật nữa, và detector bỏ qua cả chuỗi sau cho tới round mới ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L395-L425)).

Lab ở mục 4.4, trên link 100 Mbit/s, cũng chỉ thấy detector độ trễ, ở cwnd 520. RFC 9438 mục 4.10 khuyên dùng HyStart++ (RFC 9406), bản kế tiếp của HyStart. Linux 6.8 vẫn cài HyStart gốc của Ha và Rhee với hai detector trên.

## 4. Tránh tắc nghẽn (congestion avoidance)

### 4.1. Reno

Khi đã qua slow start, Reno cộng 1 segment cho mỗi cwnd segment được ACK ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L472-L488)). Bộ đếm `snd_cwnd_cnt` cộng dồn `acked`. Khi bộ đếm đạt cwnd, cwnd tăng 1 và bộ đếm trừ đi cwnd. Một RTT ACK đúng cwnd segment, nên cwnd tăng 1 segment mỗi RTT. Khi mất, Reno đặt ssthresh bằng nửa cwnd ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L517-L522)), và cwnd về ssthresh khi Recovery xong. Cách tăng cộng, giảm nhân này gọi là AIMD (additive increase, multiplicative decrease).

Trong lab ở mục 3.2, Reno vào Recovery ở cwnd 85, xuống 42, rồi tăng lại tới 85 trong 3.28 s. 43 segment trong 3.28 s là 76 ms mỗi segment, đúng cỡ RTT khi hàng đợi đầy dần từ 9 lên 50 packet. Hình ở mục 4.3 cho thấy hình răng cưa đó.

### 4.2. Hàm bậc ba của CUBIC

Reno cần W/2 RTT để lấy lại cwnd W sau mỗi lần mất. Ở link 1 Gbit/s với RTT 100 ms, W khoảng 8 000 segment, và việc lấy lại mất 400 s. CUBIC đổi cách tăng thành hàm của thời gian, không phải của số RTT (RFC 9438 mục 4.2):

$$
W(t) = C\,(t - K)^3 + W_{\max}, \qquad K = \sqrt[3]{\frac{W_{\max} - \texttt{cwnd}_{\text{epoch}}}{C}}
$$

Trong đó W_max là cwnd lúc mất gần nhất, cwnd_epoch là cwnd lúc bắt đầu tăng lại, t là thời gian từ lúc đó, và C = 0.4. K là thời gian để W(t) quay về W_max. Đường cong có ba đoạn: tăng nhanh rồi chậm dần khi tới gần W_max, gần như đứng yên quanh W_max, rồi tăng nhanh dần khi vượt qua. Đoạn đứng yên nằm đúng chỗ lần trước mất, nơi CUBIC đoán là sức chứa của đường.

Linux tính công thức này bằng số nguyên trong `bictcp_update` ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L214-L322)). Hàm đi qua sáu bước:

1. **Bắt đầu chu kỳ (epoch).** Lần gọi đầu sau một lần giảm ghi `epoch_start` và tính K ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L235-L251)). Chưa có W_max, hay cwnd đã vượt nó, thì K = 0 và gốc là cwnd hiện tại. C viết thành `bic_scale` = 41, nhân 10 rồi chia 1024, tức 0.4004 ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L516-L538)). Thời gian đo bằng đơn vị 1/1024 s.
2. **Đích sau một RTT.** Thời gian t được cộng thêm RTT nhỏ nhất `delay_min` ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L267-L283)). Vì vậy `bic_target` là W(t + RTT), cwnd mà CUBIC muốn có sau một RTT nữa. RFC 9438 dùng srtt ở chỗ này, còn Linux dùng RTT nhỏ nhất.
3. **Đổi đích thành nhịp tăng.** `cnt` = cwnd / (target − cwnd), và cwnd tăng 1 sau mỗi `cnt` segment được ACK ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L286-L290)). Một RTT ACK cwnd segment, nên cwnd tới đích sau đúng một RTT. Đích không lớn hơn cwnd thì `cnt` = 100 × cwnd, tức gần như đứng yên.
4. **Chưa có W_max thì 5% mỗi RTT.** Sau khi HyStart thoát slow start mà chưa mất gì, W_max bằng 0 và đường cong gần như phẳng. Linux giới hạn `cnt` ở 20, tức cwnd tăng cwnd/20 mỗi RTT ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L292-L297)). Đó là con số 5% ở mục 3.2.
5. **Không chậm hơn Reno.** CUBIC ước lượng song song cwnd mà Reno sẽ có, `tcp_cwnd`, tăng 1 sau mỗi cwnd × 15/8 segment được ACK ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L299-L316)). Đó là AIMD với bước tăng 3(1 − β)/(1 + β) ≈ 0.53 segment mỗi RTT và hệ số giảm β = 0.7. RFC 9438 mục 4.3 chỉ ra cặp này cho cwnd trung bình như Reno. Khi ước lượng lớn hơn cwnd, `cnt` nhỏ lại để cwnd theo kịp nó. Vùng này gọi là vùng thân thiện với Reno (Reno-friendly region).
6. **Không nhanh hơn 1.5 lần mỗi RTT.** `cnt` ít nhất là 2, tức cwnd tăng tối đa nửa cwnd mỗi RTT ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L318-L321)).

Khi mất, hook `ssthresh` của CUBIC làm ba việc ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L341-L356)):

- **Kết thúc chu kỳ**: `epoch_start` về 0, nên lần tăng sau tính lại K.
- **Ghi W_max.** Nếu cwnd lúc mất nhỏ hơn W_max cũ, CUBIC hạ W_max thêm, còn cwnd × (1 + β)/2 ≈ 0.85 cwnd. Đó là hội tụ nhanh (fast convergence, RFC 9438 mục 4.7): kết nối đang chiếm băng thông nhường bớt sớm hơn cho kết nối mới.
- **Trả về ssthresh** = cwnd × 717/1024 ≈ 0.7 cwnd.

Ví dụ với lần mất đầu tiên trong lab ở mục 3.2, khi cwnd là 88 và chưa có W_max cũ:

$$
\begin{aligned}
\texttt{ssthresh} &= \lfloor 88 \times 717 / 1024 \rfloor = 61 \\
K &= \sqrt[3]{(88 - 61) / 0.4} \approx 4.07\ \text{s}
\end{aligned}
$$

RFC 9438 mục 4.7 nói fast convergence nên tắt khi đường chỉ có một kết nối CUBIC. Linux bật nó mặc định (`fast_convergence` = 1), và mục 4.3 cho thấy hệ quả.

### 4.3. CUBIC trong lab

Hình dưới là 10.5 s đầu của chính lần chạy CUBIC ở mục 3.2, và lần chạy Reno ở panel dưới. Hai đường đứt là giá trị tính theo mục 4.2: hàm bậc ba W(t), và ước lượng Reno-friendly cộng dồn từ số segment được giao trong file CSV. Cwnd đo được bám đường cao hơn trong hai đường, sai không quá 1.5 segment:

<p align="center">
  <img src="images/cubic_epochs.svg" alt="Hai panel cwnd theo thời gian từ 0 tới 10.5 s. Panel trên là CUBIC: chu kỳ 1 từ 0.77 s với W_max 88, cwnd bám đường bậc ba từ 61 lên 84 rồi mất lúc 2.58 s. Chu kỳ 2 với W_max 71 nhờ fast convergence, đường bậc ba phẳng ở 71, còn cwnd bám ước lượng Reno-friendly tăng thẳng từ khoảng 4.65 s tới 84 và mất lúc 7.03 s, vùng này được tô vàng. Chu kỳ 3 với W_max 84 bám đường bậc ba và mất lúc 9.86 s. Panel dưới là Reno: slow start lên 167, rồi răng cưa từ 42 lên 85 và giảm lại, chu kỳ khoảng 3.4 s">
</p>

<div align="center">

| Chu kỳ | Bắt đầu | Cwnd lúc mất trước | ssthresh | W_max | K | Kết thúc |
|:---|---:|---:|---:|:---|---:|:---|
| 1 | 0.77 s | 88 | 61 | 88 | 4.07 s | Mất ở 2.58 s, cwnd 84 |
| 2 | 2.68 s | 84 | 58 | 71, nhờ fast convergence | 3.19 s | Mất ở 7.03 s, cwnd 84 |
| 3 | 7.13 s | 84 | 58 | 84 | 4.02 s | Mất ở 9.86 s, cwnd 84 |

</div>

- **Chu kỳ 1 dừng trước K.** W_max 88 nằm trên sức chứa 83 của đường. Cwnd chạm 84 sau 1.81 s, khi đường cong còn đang lên, và mất.
- **Chu kỳ 2 dài nhất vì fast convergence.** Lần mất ở 84 nhỏ hơn W_max 88, nên CUBIC hạ W_max còn 84 × 1741/2048 = 71. Đường bậc ba phẳng ở 71, dưới sức chứa của đường. Từ giây thứ 1.97 của chu kỳ, ước lượng Reno-friendly vượt lên và kéo cwnd tăng thẳng tới 84. Chu kỳ kéo dài 4.35 s.
- **Từ chu kỳ 3, mọi chu kỳ giống nhau.** Cwnd lúc mất, 84, không còn nhỏ hơn W_max, nên W_max là 84 và K là 4.02 s. Từ 1.36 s trước K, đường bậc ba đã cách W_max dưới 1 segment, nên đích nguyên là 84 và cwnd chạm 84 sau 2.73 s. Lần mất ở 9.86 s mở đầu một chu kỳ y hệt.

Reno ở panel dưới vẽ răng cưa từ 42 tới 85, mỗi chu kỳ 3.43 s. Cả hai giữ link đầy, vì ssthresh sau giảm, 58 với CUBIC và 42 với Reno, đều lớn hơn BDP 33. Khác nhau ở hàng đợi. Cwnd của CUBIC ở trong khoảng 58 tới 84, nên hàng đợi luôn có từ 25 tới 51 packet. Reno có lúc chỉ để 9 packet trong hàng đợi. Trong file CSV, srtt thấp nhất của mỗi chu kỳ là khoảng 71 ms với CUBIC và 51 ms với Reno.

### 4.4. Đường xa và băng thông lớn

Link 10 Mbit/s ở trên có BDP chỉ 33 segment, quá nhỏ để thấy chỗ mạnh của CUBIC. Lab dưới đây đổi link nhà mạng thành 100 Mbit/s, RTT 80 ms và hàng đợi 330 packet, bằng nửa BDP. BDP lúc này là 662 segment. Web server gửi 500 MB bằng CUBIC rồi bằng Reno. Cuối cùng script tính phần link mỗi lần chạy dùng trong từng 5 s, từ số segment được giao (`tcpi_delivered`) trong file CSV. Lab dùng lại `office.sh` và `cwnd.cpp` ở mục 3.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh, but the ISP's link toward the office carries
# 100 Mbit/s with a queue of 330 packets, and each direction has 40 ms of
# delay, so a round trip takes 80 ms. The web server sends 500 MB, about 40 s
# of data, first with CUBIC, then with Reno. Each run prints its reductions,
# and the end prints how much of the link each run used in every 5 s. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash lfn.sh
. ./office.sh
export LC_ALL=C NSTAT_HISTORY=/run/web.nstat
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec web tc qdisc add dev eth0 root netem delay 40ms limit 100000
ip netns exec router tc qdisc add dev eth1 root netem delay 40ms limit 100000
ip netns exec isp tc qdisc add dev eth0 root netem rate 100mbit limit 330
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
for algo in cubic reno; do
    echo "== $algo"
    ip netns exec web nstat -n
    ip netns exec web ./cwnd server 198.51.100.10 500000000 $algo lfn_$algo.csv & server=$!
    sleep 0.3
    ip netns exec laptop ./cwnd client 198.51.100.10
    wait $server
    ip netns exec web nstat 'TcpExtTCPHystart*' | awk 'NR > 1 { printf "   %s %s\n", $1, $2 }'
done
echo "== link used, every 5 s"
awk -F, 'FNR > 1 { a = FILENAME ~ /cubic/; s = int($1 / 5000); if (!((a, s) in first)) first[a, s] = $10; last[a, s] = $10 }
    END { for (s = 0; s < 8; s++)                 # delivered segments of 1514 bytes on the wire
        printf "   %2d-%2d s   cubic %5.1f Mbit/s   reno %5.1f Mbit/s\n", 5 * s, 5 * s + 5,
               (last[1, s] - first[1, s]) * 1514 * 8 / 5e6, (last[0, s] - first[0, s]) * 1514 * 8 / 5e6 }' lfn_cubic.csv lfn_reno.csv
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash lfn.sh
# -> == cubic
# ->        0.5 ms  Open      cwnd  10  ssthresh   -  rtt  80.2 ms  unacked   0  lost  0  resent 0
# ->      507.5 ms  Open      cwnd 520  ssthresh 520  rtt  92.4 ms  unacked 520  lost  0  resent 0
# ->     1859.7 ms  Recovery  cwnd 1039  ssthresh 728  rtt 119.9 ms  unacked 1043  lost  1  resent 1
# ->     2065.8 ms  Open      cwnd 728  ssthresh 728  rtt  87.5 ms  unacked 728  lost  0  resent 50
# ->     6446.4 ms  Recovery  cwnd 993  ssthresh 695  rtt 120.0 ms  unacked 996  lost  1  resent 51
# ->     6636.2 ms  Open      cwnd 695  ssthresh 695  rtt  92.8 ms  unacked 695  lost  0  resent 54
# ->    21150.0 ms  Recovery  cwnd 997  ssthresh 698  rtt 119.9 ms  unacked 1000  lost  1  resent 55
# ->    21345.6 ms  Open      cwnd 698  ssthresh 698  rtt  92.6 ms  unacked 698  lost  0  resent 62
# ->    27879.3 ms  Recovery  cwnd 990  ssthresh 693  rtt 119.9 ms  unacked 993  lost  1  resent 63
# ->    27999.0 ms  Open      cwnd 693  ssthresh 693  rtt 120.5 ms  unacked 693  lost  0  resent 63
# ->    cubic: 500000000 bytes in 42368 ms, 63 segments resent, 0 delivered with CE
# ->    TcpExtTCPHystartDelayDetect 1
# ->    TcpExtTCPHystartDelayCwnd 520
# -> == reno
# ->        0.5 ms  Open      cwnd  10  ssthresh   -  rtt  80.1 ms  unacked   0  lost  0  resent 0
# ->      722.8 ms  Recovery  cwnd 1287  ssthresh 968  rtt 119.5 ms  unacked 1295  lost  5  resent 2
# ->      898.8 ms  Open      cwnd 968  ssthresh 968  rtt  95.0 ms  unacked 968  lost  0  resent 626
# ->      970.9 ms  Recovery  cwnd 960  ssthresh 484  rtt 119.6 ms  unacked 970  lost  6  resent 628
# ->     1087.9 ms  Open      cwnd 484  ssthresh 484  rtt 115.9 ms  unacked 484  lost  0  resent 633
# ->    reno: 500000000 bytes in 44304 ms, 633 segments resent, 0 delivered with CE
# -> == link used, every 5 s
# ->     0- 5 s   cubic  89.3 Mbit/s   reno  71.5 Mbit/s
# ->     5-10 s   cubic 100.0 Mbit/s   reno  84.7 Mbit/s
# ->    10-15 s   cubic 100.0 Mbit/s   reno  94.2 Mbit/s
# ->    15-20 s   cubic 100.0 Mbit/s   reno  99.9 Mbit/s
# ->    20-25 s   cubic  99.8 Mbit/s   reno 100.0 Mbit/s
# ->    25-30 s   cubic 100.0 Mbit/s   reno 100.0 Mbit/s
# ->    30-35 s   cubic 100.0 Mbit/s   reno 100.0 Mbit/s
# ->    35-40 s   cubic 100.0 Mbit/s   reno 100.0 Mbit/s
```

</details>

- **Sau mỗi lần giảm, cwnd của CUBIC vẫn trên BDP.** Các lần mất xảy ra khi cwnd khoảng 990 tới 1040, và ssthresh 693 tới 728 đều lớn hơn 662. Từ giây thứ 5, link không lúc nào rảnh.
- **Reno xuống dưới BDP và leo lại rất chậm.** Slow start của Reno vọt tới cwnd khoảng 1 936, gấp đôi ssthresh 968, và phải gửi lại 626 segment. Lần mất thứ hai ngay sau đó đưa cwnd về 484, dưới BDP. Tăng 1 segment mỗi RTT, Reno cần 178 RTT, tức khoảng 15 s, mới làm đầy lại link: 71.5, 84.7 rồi 94.2 Mbit/s trong 15 s đầu.

Điều kiện để link không rảnh sau một lần giảm là ssthresh vẫn lớn hơn BDP. Lần mất xảy ra khi cwnd bằng BDP cộng hàng đợi Q, nên với hệ số giảm β cần β(BDP + Q) ≥ BDP. Với β = 0.7 của CUBIC, Q chỉ cần từ 0.43 BDP. Với β = 0.5 của Reno, Q phải bằng cả BDP. Hàng đợi nửa BDP của lab này nằm giữa hai mức đó.

Thời gian lấy lại cwnd W sau một lần mất là W/2 RTT với Reno, nhưng chỉ là K giây với CUBIC, tăng theo căn bậc ba của W. Bảng dưới tính hai con số đó cho ba đường, không phải số đo:

<div align="center">

| Đường | W khi mất | Reno: W/2 RTT | CUBIC: K |
|:---|---:|---:|---:|
| 10 Mbit/s, RTT 40 ms, lab mục 3.2 | 83 | Khoảng 3 s, đo được 3.28 s | 4.0 s |
| 100 Mbit/s, RTT 80 ms, lab này | 990 | Khoảng 50 s | 9.1 s |
| 1 Gbit/s, RTT 100 ms | 8 256 | Khoảng 413 s | 18.4 s |

</div>

Ở đường nhỏ, Reno và CUBIC ngang nhau, và CUBIC có lúc đi theo vùng Reno-friendly. Ở đường lớn, Reno mất hàng phút mới lấy lại tốc độ sau một lần mất, nên dùng không hết link. RFC 9438 mục 1 nêu đúng vấn đề này là lý do CUBIC ra đời, và CUBIC nay là mặc định của Linux, Windows và các hệ điều hành của Apple.

## 5. Giảm cwnd

### 5.1. Ba đường giảm

Lõi TCP giảm cwnd theo ba đường, tùy tín hiệu. Đường nào cũng lấy ssthresh từ cùng hook `ssthresh`:

<div align="center">

| Trạng thái | Tín hiệu | Cwnd đi về đâu | Gửi lại |
|:---|:---|:---|:---|
| Recovery | RACK đánh dấu segment mất trong lúc ACK vẫn về | Giảm dần về ssthresh bằng PRR, trong khoảng một RTT | Segment bị coi là mất |
| CWR | ACK mang ECE (mục 6), hay hàng đợi trên chính máy gửi đầy | Giảm dần bằng PRR như Recovery | Không |
| Loss | RTO hết hạn | Về `in_flight` + 1, thường là 1, rồi slow start tới ssthresh | Mọi segment chưa được ACK |

</div>

Ba hàm tương ứng là `tcp_enter_recovery` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2839-L2860)), `tcp_enter_cwr` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2706-L2716)) và `tcp_enter_loss` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2174-L2209)). Ba quy tắc chung:

- **Mỗi cửa sổ chỉ giảm một lần.** Lúc bắt đầu giảm, `high_seq` được đặt bằng `snd_nxt`. Mọi lần mất trước khi ACK vượt `high_seq` thuộc cùng một lần tắc nghẽn. `tcp_enter_recovery` chỉ giảm khi chưa ở CWR hay Recovery ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2854-L2858)), và `tcp_enter_loss` chỉ giảm ssthresh nếu chưa giảm trong cửa sổ này ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2184-L2193)).
- **Xong thì cwnd bằng ssthresh.** Khi ACK vượt `high_seq` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3026-L3048)), `tcp_end_cwnd_reduction` đặt cwnd bằng ssthresh, trừ khi lần giảm đã được undo ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2689-L2703)).
- **Giảm oan thì trả lại.** Nếu DSACK hay timestamp cho thấy segment không mất thật, kernel đặt cwnd theo hook `undo_cwnd` và trả ssthresh về giá trị cũ ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2521-L2548)). [retransmission.md](../retransmission/retransmission.md) mục 7 đo một lần undo như vậy. CWR không có undo, vì ECN là bằng chứng chắc chắn của tắc nghẽn.

### 5.2. Bốn kiểu tín hiệu

Lab dưới đây cho bốn kiểu tín hiệu chạm vào cùng một kết nối, trên link của mục 3.2. Web server gửi 6 MB bằng CUBIC bốn lần. Ở giây 1.5, router nhà mạng làm một việc với packet của server: bỏ 1 packet, bỏ 10 packet liền nhau, bỏ mọi packet trong 1 s, hay đặt CE vào 1 packet. Rule nftables dùng `limit` để tác động đúng số packet, và một counter đếm số packet bị tác động. Lần cuối bật ECN ở laptop và lưu capture cho mục 6. Lab dùng lại `office.sh` và `cwnd.cpp` ở mục 3.2, cùng chương trình capture dưới đây:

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
# The link of cwnd.sh. The web server sends 6 MB with CUBIC four times. At
# 1.5 s the ISP's router does one thing to the server's packets: drops one,
# drops ten in a row, drops all of them for 1 s, or sets CE in one of them.
# The last run turns ECN on at the laptop and saves the laptop's frames in
# ecn.pcap. Each run prints the changes of state after 1.4 s. Needs no root:
#   unshare --user --map-root-user --net --mount bash signals.sh
. ./office.sh
export LC_ALL=C
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec web tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec isp nft add table ip lab
ip netns exec isp nft add chain ip lab forward '{ type filter hook forward priority 0; }'
ip netns exec isp nft add counter ip lab hits      # packets the rule dropped or marked
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
from_server='ip saddr 198.51.100.10 tcp sport 9000'
run() {                                       # $1: name of the run, $2: what the ISP's router does at 1.5 s
    echo "== $1"
    ip netns exec web ./cwnd server 198.51.100.10 6000000 cubic signal_$1.csv | awk '$1 >= 1400' & server=$!
    sleep 0.3
    ip netns exec laptop ./cwnd client 198.51.100.10 & client=$!
    sleep 1.5
    eval "$2"
    wait $client $server
    ip netns exec isp nft flush chain ip lab forward
    ip netns exec isp nft reset counter ip lab hits | awk '/packets/ { printf "   packets dropped or marked by the ISP router: %s\n", $2 }'
}
run drop1  "ip netns exec isp nft add rule ip lab forward $from_server limit rate 1/minute burst 1 packets counter name hits drop"
run drop10 "ip netns exec isp nft add rule ip lab forward $from_server limit rate 1/minute burst 10 packets counter name hits drop"
run outage "ip netns exec isp nft add rule ip lab forward $from_server counter name hits drop; sleep 1; ip netns exec isp nft flush chain ip lab forward"
ip netns exec laptop sysctl -qw net.ipv4.tcp_ecn=1
./capture laptop:eth0 6000 ecn.pcap & capture=$!
run ce     "ip netns exec isp nft add rule ip lab forward $from_server ip ecn ect0 limit rate 1/minute burst 1 packets counter name hits ip ecn set ce"
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash signals.sh
# -> == drop1
# ->     1513.6 ms  Recovery  cwnd  73  ssthresh  51  rtt  87.7 ms  unacked  76  lost  1  resent 6
# ->     1601.9 ms  Open      cwnd  51  ssthresh  51  rtt  89.0 ms  unacked  51  lost  0  resent 6
# ->    cubic: 6000000 bytes in 5107 ms, 6 segments resent, 0 delivered with CE
# ->    packets dropped or marked by the ISP router: 1
# -> == drop10
# ->     1511.8 ms  Recovery  cwnd  72  ssthresh  51  rtt  86.5 ms  unacked  75  lost  2  resent 6
# ->     1600.1 ms  Open      cwnd  51  ssthresh  51  rtt  75.1 ms  unacked  51  lost  0  resent 15
# ->    cubic: 6000000 bytes in 5107 ms, 15 segments resent, 0 delivered with CE
# ->    packets dropped or marked by the ISP router: 10
# -> == outage
# ->     2014.9 ms  Loss      cwnd   1  ssthresh  51  rtt  92.7 ms  unacked  75  lost 75  resent 6
# ->     2982.7 ms  Open      cwnd  52  ssthresh  51  rtt  48.0 ms  unacked  52  lost  0  resent 81
# ->     3857.7 ms  Recovery  cwnd  87  ssthresh  61  rtt 100.1 ms  unacked  90  lost  1  resent 82
# ->     4023.8 ms  Open      cwnd  61  ssthresh  61  rtt  75.5 ms  unacked  61  lost  0  resent 86
# ->     5859.7 ms  Recovery  cwnd  83  ssthresh  58  rtt 100.6 ms  unacked  86  lost  1  resent 87
# ->     5960.3 ms  Open      cwnd  58  ssthresh  58  rtt 101.0 ms  unacked  58  lost  0  resent 87
# ->    cubic: 6000000 bytes in 6487 ms, 87 segments resent, 0 delivered with CE
# ->    packets dropped or marked by the ISP router: 76
# -> == ce
# ->     1510.7 ms  CWR       cwnd  74  ssthresh  51  rtt  88.2 ms  unacked  74  lost  0  resent 5
# ->     1599.5 ms  Open      cwnd  51  ssthresh  51  rtt  90.3 ms  unacked  51  lost  0  resent 5
# ->    cubic: 6000000 bytes in 5107 ms, 5 segments resent, 73 delivered with CE
# ->    packets dropped or marked by the ISP router: 1
```

</details>

Hình dưới vẽ cwnd và ssthresh của bốn lần chạy, từ giây 1.3 tới 4.5:

<p align="center">
  <img src="images/signals.svg" alt="Bốn panel cwnd và ssthresh từ 1.3 tới 4.5 s. Bỏ 1 packet, bỏ 10 packet và đánh dấu CE 1 packet cho cùng một hình: cwnd 74 giảm dần còn 51 trong khoảng 90 ms, ssthresh 51, rồi tăng chậm lên 71. Panel bỏ mọi packet trong 1 s: thanh xám từ 1.5 tới 2.5 s, cwnd giữ 74 tới 2.01 s rồi về 1, nằm ở 1 tới 2.68 s, slow start lên 51 lúc 2.95 s, tăng thẳng 5% mỗi RTT lên 88 rồi mất lúc 3.86 s và giảm còn 61">
</p>

- **Bỏ 1 hay 10 packet cho cùng một lần giảm.** Cả hai lần chạy vào Recovery ở khoảng 1.51 s, với ssthresh 51, tức 74 × 717/1024 làm tròn xuống, và về Open sau 88 ms. Chỉ số segment gửi lại khác nhau: 1 và 10. Mười packet mất trong cùng một cửa sổ là một lần tắc nghẽn (mục 5.1).
- **Mất đường 1 s thì phải chờ RTO.** Probe TLP đi ở 1.72 s và cũng mất ([retransmission.md](../retransmission/retransmission.md) mục 5). RTO hết hạn ở 2.01 s: kết nối vào Loss, 75 segment bị coi là mất, cwnd về 1 và ssthresh về 51. Lần gửi lại theo RTO thứ hai, ở 2.64 s, mới qua được, vì đường đã thông từ 2.5 s. Từ ACK đầu ở 2.68 s, cwnd đi slow start lên 51 trong 269 ms, vừa đi vừa gửi lại 75 segment.
- **Sau RTO, CUBIC quên W_max.** Hook `set_state` gọi `bictcp_reset` khi vào Loss ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L358-L364)), xóa W_max và trạng thái HyStart ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L107-L111)). Cwnd vì vậy tăng 5% mỗi RTT như sau HyStart, lên tới 88 rồi mất ở 3.86 s, y như lần mất đầu tiên của một kết nối mới. RFC 9438 mục 4.8 cũng bắt đầu lại với K = 0 sau timeout.
- **CE giảm cwnd mà không mất gì.** Kết nối vào CWR ở 1.51 s với ssthresh 51. Cwnd hạ dần từ 74 xuống 51 trong 84 ms, và không segment nào phải gửi lại. Mục 6 đi qua các bit trong capture.

Một lần mất 1 s tốn thêm 1.38 s: lần chạy `outage` xong sau 6487 ms, ba lần kia sau 5107 ms. Phần dư đến từ RTO nhân đôi, từ 296 ms lên 625 ms, và từ slow start lại từ 1.

### 5.3. PRR

Trong Recovery và CWR, cwnd không bị cắt một lần xuống ssthresh. Proportional Rate Reduction (PRR, RFC 6937) cho bên gửi gửi theo tỉ lệ với lượng dữ liệu vừa được giao ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2663-L2687)). Mỗi ACK, kernel cộng số segment vừa được ACK hay SACK vào `prr_delivered`, tính `sndcnt` là số segment được gửi thêm, rồi đặt cwnd = `in_flight` + `sndcnt`:

- **Khi `in_flight` còn lớn hơn ssthresh**, PRR giữ tỉ lệ. Tổng số segment gửi ra trong lúc giảm, `prr_out`, không vượt quá:

$$
\texttt{prr\_out} \le \left\lceil \frac{\texttt{ssthresh}}{\texttt{prior\_cwnd}} \times \texttt{prr\_delivered} \right\rceil
$$

- **Khi `in_flight` đã xuống dưới ssthresh**, vì mất nhiều, PRR cho gửi ít nhất bằng số vừa được giao, cộng 1 nếu ACK cộng dồn tiến lên, nhưng không quá phần còn thiếu tới ssthresh. Đó là slow start ngay trong lúc giảm, để cwnd không rơi quá sâu.
- **ACK đầu tiên luôn được gửi ít nhất 1 segment.** Segment đó chính là bản gửi lại nhanh (fast retransmit).

Ở lần bỏ 10 packet trong lab mục 5.2, RACK đánh dấu cả 10 là mất ở 1.513 s. `in_flight` vẫn khoảng 64, trên ssthresh 51, nên PRR ở nhánh tỉ lệ: khoảng mỗi 3 segment được giao, cwnd giảm 1. Mười bản gửi lại đi xen giữa các ACK trong 17 ms, trước mọi dữ liệu mới. Tỉ lệ 40 segment gửi ra cho 56 segment được giao đo ở [retransmission.md](../retransmission/retransmission.md) mục 4.3 khớp với 51/73.

## 6. ECN (Explicit Congestion Notification)

### 6.1. Bit trong header và cách thỏa thuận

ECN (RFC 3168) cho router báo tắc nghẽn bằng cách đánh dấu packet thay vì bỏ. Nó dùng hai bit cuối của byte DSCP/ECN trong header IP ([ip.md](../../../network/ip/ip.md) mục 3.1), và hai cờ trong header TCP:

<div align="center">

| Bit | Ở đâu | Ai đặt | Nghĩa |
|:---|:---|:---|:---|
| ECT(0), giá trị 10 | Field ECN của IP | Bên gửi, trên segment dữ liệu mới | Packet đi được ECN |
| CE, giá trị 11 | Field ECN của IP | Router có hàng đợi đang đầy | Tắc nghẽn đã xảy ra |
| ECE | Cờ TCP | Bên nhận, trên mọi ACK sau khi thấy CE | Báo lại cho bên gửi |
| CWR | Cờ TCP | Bên gửi, trên segment mới đầu tiên sau khi giảm | Bảo bên nhận thôi bật ECE |

</div>

Hai bên thỏa thuận ECN lúc bắt tay. Bên chủ động gửi SYN có cả ECE và CWR ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L329-L351)), bên kia trả SYN-ACK có ECE ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L362-L367)). Sysctl `tcp_ecn` quyết định việc này ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L409-L426)): 1 là xin và chấp nhận, 2 là chỉ chấp nhận khi bên kia xin. Mặc định là 2. Kết nối do máy Linux mở ra vì vậy không có ECN, trừ khi bật `tcp_ecn` = 1 hay thêm `features ecn` vào route.

Sau bắt tay, ba bước nối nhau:

1. **Bên gửi đánh ECT(0)** trên segment dữ liệu mới. ACK thuần và bản gửi lại không có ECT ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L369-L394)), theo RFC 3168 mục 6.1.4 và 6.1.5.
2. **Bên nhận thấy CE** thì bật cờ `TCP_ECN_DEMAND_CWR` và ACK ngay, không chờ delayed ACK ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L353-L383)). Từ đó mọi ACK đều có ECE, cho tới khi một segment có CWR tới ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L334-L346)).
3. **Bên gửi thấy ECE** thì vào CWR ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2733-L2748)): ssthresh từ hook, PRR hạ cwnd, và cờ CWR được gắn vào segment dữ liệu mới kế tiếp ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L382-L386)). ECE trong cùng cửa sổ không làm giảm thêm (mục 5.1).

### 6.2. ECN trong capture

Hình dưới là capture ở laptop trong lần chạy cuối của lab mục 5.2. Cột "ECN trong IP" và "Cờ TCP" là hai field `ip.dsfield.ecn` và `tcp.flags.str`, thêm bằng Apply as Column:

<p align="center">
  <img src="images/ecn_wireshark.svg" alt="Hai cửa sổ Wireshark mở ecn.pcap. Trên, filter tcp.flags.syn == 1: frame 1 từ laptop là SYN với cờ ECN và CWR, frame 2 từ web server là SYN-ACK với cờ ECN, cả hai Not ECN-Capable Transport. Dưới, frame 2033 là dữ liệu ECT, frame 2034 Seq 1699953 có Congestion Experienced, frame 2035 là ACK ngay sau đó với cờ ECN, frame 2037 và 2142 vẫn là ACK có ECN, frame 2144 Seq 1805657 có cờ CWR, frame 2145 là ACK không còn ECN">
</p>

- **Bắt tay.** SYN của laptop có `[SYN, ECN, CWR]`, SYN-ACK có `[SYN, ACK, ECN]`. Wireshark gọi cờ ECE là ECN. Cả hai packet đều Not-ECT, vì SYN không được mang ECT.
- **Frame 2034 mang CE.** Rule nftables ở router nhà mạng đổi field ECN của segment `Seq=1699953` từ ECT(0) sang CE.
- **ACK có ECE ngay sau đó.** Frame 2035, ACK đầu tiên laptop gửi sau frame 2034, đã có ECE. Từ đó 37 ACK liên tiếp đều có ECE, trong 86 ms.
- **CWR tới sau 88 ms.** Frame 2144 là segment mới đầu tiên server gửi sau khi vào CWR. ACK sau nó, frame 2145, không còn ECE.

Router chỉ đánh dấu 1 packet, nhưng dòng cuối của lần chạy `ce` ghi 73 segment "delivered with CE". Kernel cộng vào `delivered_ce` mọi segment được ACK bởi một ACK có ECE, tức từ `Seq=1699953` tới `Seq=1805657`, đúng 73 segment. ECN cổ điển chỉ báo được "có tắc nghẽn trong RTT này", không báo bao nhiêu packet bị đánh dấu. DCTCP và AccECN đếm từng dấu CE để giảm cwnd theo tỉ lệ, và nằm ngoài note này.

Frame 845, lúc 0.699 s, cũng có CWR dù chưa có CE nào. Khi ECN đã bật, Linux gắn CWR sau mọi lần giảm cwnd, kể cả lần giảm vì mất packet ở 0.6 s ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L2660)).

> Router trong lab đánh dấu theo một rule đặt sẵn. Router thật dùng thuật toán quản lý hàng đợi chủ động (active queue management, AQM) như CoDel, đánh dấu khi packet nằm trong hàng đợi quá lâu. AQM sẽ viết ở `network/foundation/router/aqm/`.

## 7. Khi ứng dụng không dùng hết cwnd

### 7.1. Cwnd chỉ tăng khi được dùng

Cwnd đo sức chứa của đường. Nếu ứng dụng chỉ gửi vài segment mỗi RTT, các ACK không chứng minh được đường chịu được cwnd lớn hơn. Sau mỗi lần gửi, `tcp_cwnd_validate` ghi lại điều này ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1905-L1952)). `is_cwnd_limited` bật khi lần gửi bị cwnd chặn lại, và `max_packets_out` là số segment trên đường nhiều nhất trong cửa sổ hiện tại.

Hook `cong_avoid` của cả Reno lẫn CUBIC dừng ngay nếu `tcp_is_cwnd_limited` sai ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1323-L1348)). Trong congestion avoidance, cwnd chỉ tăng khi đã bị cwnd chặn. Trong slow start, Linux nới hơn: cwnd được tăng tới gấp đôi `max_packets_out`. Comment của hàm lấy ví dụ cwnd 10 mà ứng dụng gửi 9 segment, thì cwnd lên được 18.

Chương trình dưới đây gửi 10 đợt 5 segment, mỗi đợt cách nhau 150 ms, rồi 10 đợt 15 segment. Sau đó nó đo idle restart cho mục 7.2. Lab dùng link và `office.sh` của mục 3.2:

<details>
<summary>Code</summary>

```cpp
// The server first writes bursts of 5, then of 15 segments every 150 ms and
// prints the congestion window after each series. Then, for each idle time,
// it sends 1 MB, waits until the client has acknowledged everything, stays
// idle, and sends a 100 KB response. It prints cwnd and ssthresh before and
// right after the idle time, and how long the response took to be
// acknowledged and how many segments were resent. The client reads
// everything.
//   g++ -std=c++17 -O2 -Wall -Wextra idle.cpp -o idle
//   ./idle server 198.51.100.10    and    ./idle client 198.51.100.10
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

using clock_type = std::chrono::steady_clock;

static tcp_info read_info(int fd) {
    tcp_info a{}, b{};
    socklen_t len = sizeof a;
    do {                                          // cwnd is read without the socket lock
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &a, &len);
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &b, &len);
    } while (a.tcpi_snd_cwnd != b.tcpi_snd_cwnd);
    return b;
}

static void send_all(int fd, size_t n) {
    static std::vector<char> buf(1 << 20, 'x');
    while (n > 0) {
        ssize_t sent = send(fd, buf.data(), n < buf.size() ? n : buf.size(), 0);
        if (sent <= 0) return;
        n -= sent;
    }
}

static void wait_acked(int fd) {                  // until nothing is queued or in flight
    for (;;) {
        tcp_info ti = read_info(fd);
        if (ti.tcpi_unacked == 0 && ti.tcpi_notsent_bytes == 0) return;
        usleep(100);
    }
}

static unsigned ssthresh_of(const tcp_info& ti) { return ti.tcpi_snd_ssthresh < 100000 ? ti.tcpi_snd_ssthresh : 0; }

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
        while (recv(fd, buf, sizeof buf, 0) > 0) {}
        return 0;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    tcp_info ti = read_info(conn);
    unsigned mss = ti.tcpi_snd_mss;

    for (int segs : {5, 15}) {
        for (int i = 0; i < 10; i++) {
            send_all(conn, segs * mss);
            usleep(150000);
        }
        ti = read_info(conn);
        printf("   10 bursts of %2d segments, one every 150 ms: cwnd %u\n", segs, ti.tcpi_snd_cwnd);
    }

    for (int idle_ms : {100, 300, 600, 1200}) {
        send_all(conn, 1000000);
        wait_acked(conn);
        tcp_info before = read_info(conn);
        usleep(idle_ms * 1000);
        auto t0 = clock_type::now();
        send_all(conn, 100000);
        tcp_info after = read_info(conn);
        wait_acked(conn);
        double ms = std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
        tcp_info done = read_info(conn);
        printf("   idle %4d ms, rto %3u ms: cwnd %2u -> %2u, ssthresh %2u -> %2u, 100 KB acked in %3.0f ms, %2u resent\n",
               idle_ms, before.tcpi_rto / 1000, before.tcpi_snd_cwnd, after.tcpi_snd_cwnd, ssthresh_of(before),
               ssthresh_of(after), ms, done.tcpi_total_retrans - before.tcpi_total_retrans);
    }
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                         // the client has read everything
}
```

```bash
#!/bin/bash
# The link of cwnd.sh. The web server runs the program twice: with
# tcp_slow_start_after_idle at its default 1, then at 0. Needs no root:
#   unshare --user --map-root-user --net --mount bash idle.sh
. ./office.sh
export LC_ALL=C
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec web tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
for value in 1 0; do
    echo "== tcp_slow_start_after_idle = $value"
    ip netns exec web sysctl -qw net.ipv4.tcp_slow_start_after_idle=$value
    ip netns exec web ./idle server 198.51.100.10 & server=$!
    sleep 0.3
    ip netns exec laptop ./idle client 198.51.100.10
    wait $server
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra idle.cpp -o idle
unshare --user --map-root-user --net --mount bash idle.sh
# -> == tcp_slow_start_after_idle = 1
# ->    10 bursts of  5 segments, one every 150 ms: cwnd 10
# ->    10 bursts of 15 segments, one every 150 ms: cwnd 30
# ->    idle  100 ms, rto 280 ms: cwnd 67 -> 67, ssthresh 63 -> 63, 100 KB acked in 234 ms, 17 resent
# ->    idle  300 ms, rto 266 ms: cwnd 54 -> 27, ssthresh 47 -> 47, 100 KB acked in 132 ms,  0 resent
# ->    idle  600 ms, rto 254 ms: cwnd 44 -> 11, ssthresh 37 -> 37, 100 KB acked in 167 ms,  0 resent
# ->    idle 1200 ms, rto 263 ms: cwnd 52 -> 10, ssthresh 37 -> 39, 100 KB acked in 170 ms,  0 resent
# -> == tcp_slow_start_after_idle = 0
# ->    10 bursts of  5 segments, one every 150 ms: cwnd 10
# ->    10 bursts of 15 segments, one every 150 ms: cwnd 30
# ->    idle  100 ms, rto 280 ms: cwnd 67 -> 67, ssthresh 63 -> 63, 100 KB acked in 234 ms, 17 resent
# ->    idle  300 ms, rto 266 ms: cwnd 54 -> 54, ssthresh 47 -> 47, 100 KB acked in 148 ms,  4 resent
# ->    idle  600 ms, rto 255 ms: cwnd 45 -> 45, ssthresh 37 -> 37, 100 KB acked in 124 ms,  0 resent
# ->    idle 1200 ms, rto 266 ms: cwnd 54 -> 54, ssthresh 37 -> 37, 100 KB acked in 148 ms,  4 resent
```

</details>

- **5 segment mỗi đợt: cwnd đứng ở 10.** 10 không nhỏ hơn 2 × 5, nên không ACK nào được tăng cwnd.
- **15 segment mỗi đợt: cwnd dừng đúng ở 30 = 2 × 15**, dù cả 10 đợt đều được ACK đủ.

Nhờ quy tắc này, cwnd không phình lên khi ứng dụng gửi ít, và ssthresh tính từ cwnd vẫn có nghĩa. RFC 9438 mục 4.6 cho phép tính ssthresh từ cwnd thay vì từ lượng dữ liệu trên đường, với điều kiện có biện pháp như vậy.

### 7.2. Sau khi nằm yên

Kết nối nằm yên lâu thì cwnd cũ có thể không còn đúng với đường. Khi ứng dụng xếp dữ liệu mới vào hàng đợi gửi mà trên đường không còn gì, `tcp_slow_start_after_idle_check` đo thời gian từ lần gửi cuối ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L676), [tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1451-L1463)). Nếu đã quá một RTO, `tcp_cwnd_restart` làm hai việc ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L139-L158)):

- **Nâng ssthresh** lên ít nhất 3/4 cwnd hiện tại ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L1287-L1301)), để slow start sau đó nhanh chóng quay lại gần mức cũ.
- **Chia đôi cwnd** một lần cho mỗi RTO nằm yên, không xuống dưới cwnd ban đầu 10.

RFC 5681 mục 4.1 đưa thẳng cwnd về cwnd ban đầu. Linux nhẹ tay hơn và theo RFC 2861: chia đôi theo thời gian nằm yên. CUBIC còn dời `epoch_start` thêm một khoảng bằng thời gian nằm yên ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L142-L161)), để hàm bậc ba không tính phần thời gian không gửi (RFC 9438 mục 5.8). Nửa sau output của lab trên đo quy tắc chia đôi:

- **Nằm yên 100 ms, ít hơn RTO 280 ms**: không đổi gì.
- **Nằm yên 300 ms với RTO 266 ms**: còn dư 34 ms sau một RTO, nên chia đôi một lần, 54 còn 27.
- **Nằm yên 600 ms**: chia đôi hai lần, 44 còn 11.
- **Nằm yên 1200 ms**: 52 chạm sàn 10, và ssthresh lên 39, tức 3/4 của 52.

Cái giá là thời gian trả lời. Với cwnd 10 hay 11, 100 KB (70 segment) cần ba vòng slow start và mất 167 tới 170 ms. Tắt `tcp_slow_start_after_idle`, các lần không mất packet chỉ cần 124 ms.

Nhưng tắt nó không miễn phí. Nằm yên 100 ms thì cả hai lần chạy đều không restart, và cwnd 67 gửi một lèo 67 segment vào hàng đợi 50 packet. 17 segment mất, và 100 KB mất 234 ms. Khi tắt restart, lần nằm yên 300 ms và 1200 ms cũng gửi một lèo 54 segment và mất 4 segment. Restart tồn tại để tránh đúng loạt gửi này. Với kết nối sống lâu như HTTP/2 hay gRPC, có thể tắt restart, nhưng nên dùng qdisc fq để pacing dàn đều các segment đó. [pacing.md](../pacing/pacing.md) mục 6 đo đúng trường hợp này.

## 8. Chọn thuật toán

Linux chọn thuật toán cho từng socket:

<div align="center">

| Việc | Lệnh | Ghi chú |
|:---|:---|:---|
| Mặc định cho kết nối mới | `sysctl net.ipv4.tcp_congestion_control` | Mỗi network namespace một giá trị. Socket nhận từ listener kế thừa lựa chọn của listener |
| Các thuật toán đã nạp | `sysctl net.ipv4.tcp_available_congestion_control` | Máy đo có `reno cubic` |
| Thuật toán user thường được chọn | `sysctl net.ipv4.tcp_allowed_congestion_control` | Ngoài danh sách này cần CAP_NET_ADMIN |
| Cho một socket | `setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, "reno", 4)` | Lab ở mục 3.2 đặt trên socket listen |
| Cho một route | `ip route change default via ... congctl reno` | Thêm `lock` thì setsockopt không đổi được nữa |
| Cwnd ban đầu cho một route | `ip route change default via ... initcwnd 20` | Thay con số 10 ở mục 2.1 |

</div>

Thuật toán chưa nạp thì kernel chỉ tự nạp module `tcp_<tên>` khi tiến trình có CAP_NET_ADMIN trong network namespace gốc ([tcp_cong.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c#L49-L63)). Máy đo chỉ có `reno` và `cubic`, nên note này không đo BBR.

BBR (Bottleneck Bandwidth and RTT) đi hướng khác hẳn. Nó không dùng hook `ssthresh` hay `cong_avoid` mà cài `cong_control`, thay cả hai nhánh ở mục 2.2. Mỗi ACK, BBR cập nhật một mô hình của đường: băng thông lớn nhất trong 10 RTT gần nhất và RTT nhỏ nhất trong 10 s gần nhất. Tốc độ pacing đặt theo băng thông, còn cwnd đặt quanh hai lần tích của hai số đó ([tcp_bbr.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_bbr.c#L1-L15)). Mất packet không trực tiếp làm nó giảm. BBR sẽ có note riêng ở `tcp/bbr/`.

## 9. Sai lầm thường gặp

1. **Tăng hàng đợi ở router để chạy nhanh hơn.** Hàng đợi chỉ làm RTT tăng: trong lab ở mục 3.2, srtt lên 100 ms mà link vẫn 10 Mbit/s. Hàng đợi chỉ cần đủ để cwnd sau giảm còn trên BDP: khoảng 0.43 BDP với CUBIC, một BDP với Reno (mục 4.4).
2. **Đọc cwnd một lần bằng `ss` rồi kết luận.** Cwnd đổi theo từng ACK và có chu kỳ vài giây (mục 4.3). Đọc `TCP_INFO` nhiều lần, và xem ssthresh để biết lần giảm gần nhất.
3. **Coi mỗi lần mất packet là lỗi mạng.** Với CUBIC, hàng đợi tràn đều đặn là cách dò sức chứa: link 10 Mbit/s của lab mất 1 packet mỗi 2.83 s (mục 4.3).
4. **Nghĩ mất nhiều packet thì cwnd giảm nhiều lần.** Mất 1 hay 10 packet trong một cửa sổ đều chỉ giảm một lần (mục 5.2). Chỉ RTO mới đưa cwnd về 1.
5. **Nghĩ ECN tự bật.** `tcp_ecn` mặc định bằng 2, nên Linux chấp nhận ECN nhưng không xin cho kết nối nó mở (mục 6.1).
6. **Quên idle restart với connection pool.** Kết nối nằm yên quá một RTO mất một nửa cwnd cho mỗi RTO (mục 7.2). Nếu tắt nó, nên có pacing ([pacing.md](../pacing/pacing.md) mục 6).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Cwnd ban đầu | 10 segment, đổi bằng `ip route ... initcwnd N` |
| Slow start | cwnd + 1 mỗi segment được ACK, gấp đôi mỗi RTT |
| HyStart của CUBIC | Thoát khi RTT tăng quá clamp(RTT nhỏ nhất / 8, 4 ms, 16 ms) |
| Reno | +1 segment mỗi RTT, giảm còn 1/2 |
| CUBIC | W(t) = 0.4 (t − K)³ + W_max, giảm còn 717/1024 |
| Giảm | Mỗi cửa sổ một lần, PRR hạ dần trong một RTT, RTO đưa cwnd về 1 |
| Cwnd, ssthresh, RTT của một kết nối | `ss -tin dst 198.51.100.10`, hay `TCP_INFO`: `tcpi_snd_cwnd`, `tcpi_snd_ssthresh` |
| HyStart đã kích hoạt chưa | `nstat TcpExtTCPHystartDelayDetect TcpExtTCPHystartTrainDetect` |
| Thuật toán | `sysctl net.ipv4.tcp_congestion_control`, `setsockopt(..., TCP_CONGESTION, ...)` |
| Xin ECN cho kết nối đi ra | `sysctl net.ipv4.tcp_ecn=1` |
| Tắt idle restart | `sysctl net.ipv4.tcp_slow_start_after_idle=0` |

</div>

- Bên gửi chỉ có tối đa min(cwnd, cửa sổ nhận) segment trên đường.
- Lõi TCP quyết định lúc tăng và lúc giảm, module quyết định bao nhiêu.
- CUBIC tăng theo thời gian, nên đường lớn không làm nó chậm như Reno.

## 11. Nguồn tham khảo

- M. Allman, V. Paxson, E. Blanton, RFC 5681, *TCP Congestion Control*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5681)
- J. Chu và cộng sự, RFC 6928, *Increasing TCP's Initial Window*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6928)
- L. Xu, S. Ha, I. Rhee, V. Goel, L. Eggert, RFC 9438, *CUBIC for Fast and Long-Distance Networks*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9438)
- S. Ha, I. Rhee, *Taming the elephants: New TCP slow start*, Computer Networks 55(9), 2011, bài báo của HyStart. [doi.org](https://doi.org/10.1016/j.comnet.2011.01.014)
- P. Balasubramanian, Y. Huang, M. Olson, RFC 9406, *HyStart++: Modified Slow Start for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9406)
- M. Mathis, N. Dukkipati, Y. Cheng, RFC 6937, *Proportional Rate Reduction for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6937)
- K. Ramakrishnan, S. Floyd, D. Black, RFC 3168, *The Addition of Explicit Congestion Notification (ECN) to IP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3168)
- M. Handley, J. Padhye, S. Floyd, RFC 2861, *TCP Congestion Window Validation*, và bản thay thế RFC 7661. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2861), [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7661)
- Linux v6.8: [`net/ipv4/tcp_cong.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cong.c), [`net/ipv4/tcp_cubic.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c), [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h), [`net/ipv4/tcp_bbr.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_bbr.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_congestion_control`, `tcp_ecn`, `tcp_slow_start_after_idle`, `tcp_pacing_ss_ratio`).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_CONGESTION`, `TCP_INFO`), [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html) (`initcwnd`, `congctl`, `features ecn`), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html), [nft(8)](https://www.netfilter.org/projects/nftables/manpage.html).
