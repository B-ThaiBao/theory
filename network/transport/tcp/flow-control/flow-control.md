# Điều khiển luồng (flow control)

> Đọc sau [tcp.md](../tcp.md), nhất là mục 3 về field Window và option Window Scale. Note này nói về cửa sổ nhận: bên nhận báo nó còn chứa được bao nhiêu byte, cửa sổ đó giới hạn thông lượng ra sao, và chuyện gì xảy ra khi ứng dụng bên nhận đọc chậm. Giới hạn do đường ở giữa gây ra nằm ở [congestion.md](../congestion/congestion.md).
>
> Điều đáng ngạc nhiên nhất: một ứng dụng không đọc có thể chặn `send()` ở máy bên kia. Trong lab ở mục 3, `send()` của web server bị chặn 2.1 s chỉ vì ứng dụng trên laptop bận 2 s. Trong lúc đó Linux thăm dò cửa sổ bằng những segment mà Wireshark gọi là `TCP Keep-Alive`.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Bên nhận ghi số byte còn trống trong buffer nhận vào field Window của mỗi segment. Bên gửi không được có nhiều byte chưa được ACK hơn con số đó. Ứng dụng đọc chậm làm cửa sổ về 0 và chặn bên gửi. Cửa sổ nhỏ so với RTT thì giới hạn thông lượng, dù link rất nhanh.

- **Là gì**: cơ chế của TCP để bên nhận điều khiển tốc độ của bên gửi, bằng field Window 16 bit nhân với hệ số của Window Scale (RFC 9293, RFC 7323).
- **Để làm gì**: để một ứng dụng đọc chậm không bị nhồi dữ liệu tới mức kernel phải bỏ đi. Dữ liệu chưa đọc nằm trong buffer nhận, còn dữ liệu chưa gửi được nằm trong buffer gửi của bên kia.
- **Vì sao bên gửi phải thăm dò**: khi cửa sổ về 0, bên gửi chỉ biết cửa sổ mở lại nhờ một segment báo cửa sổ mới. Segment đó có thể mất, nên bên gửi định kỳ gửi segment thăm dò để hỏi lại (mục 3).

## 2. Cửa sổ nhận

Field Window chỉ có 16 bit, tức tối đa 65 535 byte. Option Window Scale, thỏa thuận trong SYN, nhân giá trị đó với 2 mũ shift. Linux đề nghị shift 7, tức nhân 128 ([tcp.md](../tcp.md) mục 3.2). Bên gửi không được có nhiều byte chưa được ACK hơn cửa sổ, nên thông lượng của một kết nối bị chặn trên bởi:

$$
\text{throughput} \le \frac{\text{window}}{\text{RTT}}, \qquad \frac{65\,535 \times 8\ \text{bit}}{100\ \text{ms}} \approx 5.2\ \text{Mbit/s}
$$

Không có Window Scale, một kết nối qua đường có RTT 100 ms không thể nhanh hơn 5.2 Mbit/s, dù link có 1 Gbit/s. Muốn dùng hết 1 Gbit/s ở RTT 100 ms, cửa sổ phải khoảng 12.5 MB.

Cửa sổ lớn cần buffer nhận lớn. Linux tự nới buffer nhận (autotuning) từ 128 KiB lên tối đa 6 MiB khi ứng dụng đọc kịp (`tcp_rmem`, [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L705-L723)). Ứng dụng tự đặt `SO_RCVBUF` thì tắt autotuning cho socket đó, và buffer giữ đúng cỡ đã đặt ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L755-L756)).

> Đặt `SO_RCVBUF` nhỏ, ví dụ 64 KiB, là tự giới hạn thông lượng theo công thức trên. Chỉ đặt khi đã tính cửa sổ cần có cho RTT của đường đi.

## 3. Cửa sổ bằng 0

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Chương trình `bulk` có hai vai. Ở vai server, nó gửi một số byte bằng một lần `send()` rồi in thời gian `send()` bị chặn. Ở vai client, nó đọc hết sau một khoảng nghỉ. Web server gửi 1 MiB. Ứng dụng trên laptop mở kết nối, rồi bận 2 s mới bắt đầu đọc. Một giây sau khi kết nối, script đọc trạng thái buffer ở hai đầu.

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
# web server sends 1 MiB with one send() call. The application on the laptop
# connects, then stays busy for 2 s before it reads. Frames are saved at the
# laptop (window.pcap). Needs no root:
#   unshare --user --map-root-user --net --mount bash window.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
./capture laptop:eth0 3500 window.pcap & capture=$!
sleep 0.2
ip netns exec web ./bulk server 198.51.100.10 1048576 & server=$!
sleep 0.3
ip netns exec laptop ./bulk client 198.51.100.10 2000 & client=$!
sleep 1
echo "== 1 s after connect, the application on the laptop has not read anything"
ip netns exec laptop ss -tnmH dst 198.51.100.10 | grep -o 'skmem:([^)]*)' |
    awk -F'[(,)]' '{sub("r", "", $2); sub("rb", "", $3); print "   laptop: " $2 " of " $3 " bytes of the receive buffer in use"}'
ip netns exec web ss -tnmiH src 198.51.100.10 | tr ' ' '\n' | awk -F: '
    /^skmem/      { split($2, m, ","); sub("w", "", m[6]) }
    /^bytes_acked/ { acked = $2 }
    END           { print "   web:    " acked " bytes acked, " m[6] " bytes still in the send buffer" }'
wait $client $server $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra bulk.cpp -o bulk
unshare --user --map-root-user --net --mount bash window.sh
# -> == 1 s after connect, the application on the laptop has not read anything
# ->    laptop: 125288 of 131072 bytes of the receive buffer in use
# ->    web:    106472 bytes acked, 381304 bytes still in the send buffer
# ->    server: send() of 1048576 bytes returned after 2102 ms
# ->    client: 1048576 bytes in 2183.6 ms
```

</details>

Buffer nhận của laptop đầy gần hết, 125 288 trên 131 072 byte. Server mới được ACK 106 472 byte, còn 381 304 byte nằm chờ trong buffer gửi. `send()` của server bị chặn 2102 ms, gần đúng 2 s mà ứng dụng trên laptop không đọc. Hình dưới là đoạn capture lúc cửa sổ đóng lại:

<p align="center">
  <img src="images/window_wireshark.svg" alt="Cửa sổ Wireshark mở window.pcap với cột Win. Frame 99 laptop báo Win=768. Frame 100 lúc 0.503 s server gửi 768 byte, Wireshark gọi là TCP Window Full. Frame 101 laptop báo TCP ZeroWindow, Win=0. Frame 102 và 104 server gửi segment thăm dò, Wireshark gọi là TCP Keep-Alive, lúc 0.760 s và 1.247 s. Frame 103 vẫn ZeroWindow. Frame 105 lúc 2.041 s laptop gửi TCP Window Update với Win=50176. Frame 106 dữ liệu chảy lại">
</p>

- **Cửa sổ co lại rồi đóng hẳn.** Frame 99 báo chỉ còn chỗ cho 768 byte. Server không gửi ngay mẩu nhỏ đó. Nó chờ timer thăm dò, rồi mới gửi đúng 768 byte ở frame 100, và Wireshark gọi segment này là `TCP Window Full`. Frame 101 báo cửa sổ bằng 0.
- **Bên gửi thăm dò cửa sổ.** Khoảng cách giữa các lần thăm dò tăng gấp đôi: 256 ms, rồi 488 ms. Linux thăm dò bằng một segment rỗng mang sequence lùi đi 1 byte ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L4269)), nên Wireshark gọi nó là `TCP Keep-Alive`.
- **Probe ở frame 104 không có trả lời.** Linux trả lời segment nằm ngoài cửa sổ như vậy tối đa một lần mỗi 500 ms (`tcp_invalid_ratelimit`, [tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5890-L5896)). Hai probe cách nhau 488 ms, nên probe thứ hai bị bỏ qua.
- **Ứng dụng đọc thì cửa sổ mở ngay.** Lúc 2.041 s laptop tự gửi `TCP Window Update` với 50 176 byte, không chờ probe kế tiếp. Dữ liệu chảy lại sau một RTT.

> Ứng dụng đọc chậm làm `send()` của bên kia bị chặn: đó là cơ chế đẩy ngược (backpressure) của TCP. Socket non-blocking thì nhận `EAGAIN` thay vì bị chặn. Khi thấy `TCP ZeroWindow` trong capture, lỗi nằm ở ứng dụng bên nhận, không nằm ở mạng.

## 4. Sai lầm thường gặp

1. **Đặt `SO_RCVBUF` cố định cho socket nhận.** Autotuning tắt, và thông lượng không vượt quá buffer chia cho RTT (mục 2).
2. **Thấy `TCP ZeroWindow` rồi đi tìm lỗi mạng.** Cửa sổ bằng 0 nghĩa là ứng dụng bên nhận chưa đọc (mục 3).
3. **Coi `send()` trả về là bên kia đã nhận.** `send()` chỉ chép dữ liệu vào buffer gửi. Khi buffer đầy vì bên kia không đọc, `send()` bị chặn (mục 3).

## 5. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Giới hạn thông lượng của một kết nối | window chia cho RTT |
| Field Window, Window Scale của Linux | 16 bit, nhân 2⁷ = 128 |
| Buffer nhận mặc định, tối đa với autotuning | 128 KiB, 6 MiB (`tcp_rmem`) |
| Xem buffer của một socket | `ss -tm`, field `skmem` |
| Tìm cửa sổ bằng 0 trong Wireshark | filter `tcp.analysis.zero_window` |
| Khoảng cách giữa các lần thăm dò | tăng gấp đôi, bắt đầu từ khoảng RTO |
| Giới hạn trả lời segment ngoài cửa sổ | 500 ms (`tcp_invalid_ratelimit`) |

</div>

- Bên nhận quyết định bên gửi được có bao nhiêu byte chưa được ACK.
- Ứng dụng đọc chậm làm cửa sổ về 0 và chặn `send()` của bên kia.
- Cửa sổ nhỏ so với RTT giới hạn thông lượng, dù link nhanh.

## 6. Nguồn tham khảo

- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- D. Borman và cộng sự, RFC 7323, *TCP Extensions for High Performance* (Window Scale). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7323)
- Linux v6.8: [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L4252) (thăm dò cửa sổ), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L728) (autotuning), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L378) (timer thăm dò).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_rmem`, `tcp_wmem`, `tcp_moderate_rcvbuf`, `tcp_invalid_ratelimit`).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_RCVBUF`, `SO_SNDBUF`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
