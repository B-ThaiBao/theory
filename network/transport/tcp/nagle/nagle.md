# Thuật toán Nagle (Nagle's algorithm)

> Đọc sau [tcp.md](../tcp.md) và [retransmission.md](../retransmission/retransmission.md) mục 4.1 về ACK. Note này nói về hai cơ chế giảm số packet nhỏ: thuật toán Nagle ở bên gửi và delayed ACK ở bên nhận. Mỗi cơ chế hợp lý khi đứng riêng, nhưng gộp lại chúng thêm 40 ms vào mỗi request nhỏ.
>
> Điều đáng ngạc nhiên nhất: chỉ cần ghi một request 100 byte bằng hai lần `send()`, request đó mất 41 ms thay vì 0.02 ms, dù hai máy nối chung một switch (mục 3). Request đầu tiên trên kết nối lại không bị chờ, nên lỗi này dễ lọt qua test.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Nagle giữ segment nhỏ lại khi segment nhỏ gửi trước đó chưa được ACK. Delayed ACK giữ ACK lại để gửi chung với câu trả lời. Khi ứng dụng ghi một request bằng hai lần `send()`, phần sau chờ ACK, ACK chờ câu trả lời, còn câu trả lời chờ phần sau. Vòng chờ chỉ dứt khi timer delayed ACK hết hạn, sau khoảng 40 ms.

- **Là gì**: hai cơ chế cũ của TCP, và Linux bật cả hai mặc định. Nagle (RFC 896) chạy ở bên gửi, delayed ACK (RFC 1122 mục 4.2.3.2) chạy ở bên nhận.
- **Để làm gì**: để bớt packet nhỏ. Nagle gom các lần ghi nhỏ, như từng phím gõ trong một phiên telnet, vào ít segment hơn. Delayed ACK cho ACK đi chung với dữ liệu trả lời, thay vì thành một packet riêng.
- **Vì sao gộp lại thành chậm**: mỗi cơ chế chờ đúng thứ mà cơ chế kia đang giữ (mục 3). Cách sửa nằm ở ứng dụng: ghi cả request bằng một lần gọi (mục 4).

## 2. Nagle và delayed ACK

RFC 896 đưa ra con số gốc: một ký tự gõ từ bàn phím đi thành packet 41 byte, gồm 1 byte dữ liệu và 40 byte header, tức phí 4000%. Hai cơ chế dưới đây sinh ra để giảm loại packet đó:

- **Thuật toán Nagle.** Segment nhỏ hơn MSS chỉ được gửi ngay khi không còn segment nhỏ nào chưa được ACK. Nếu còn, bên gửi giữ nó lại, chờ ACK hoặc chờ gom đủ một MSS. Linux dùng biến thể của Minshall: chỉ segment nhỏ chưa được ACK mới chặn, còn segment đầy thì không ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1976-L1989)).
- **ACK trễ (delayed ACK).** Bên nhận không ACK từng segment ngay, mà chờ một chút để gửi ACK chung với dữ liệu trả lời. RFC 1122 mục 4.2.3.2 yêu cầu chờ dưới 0.5 s, và ACK ít nhất mỗi hai segment đầy. Linux chờ ít nhất 40 ms, trừ khi đã nhận hơn một segment đầy hay đang ở chế độ ACK nhanh (quickack) ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L138), [tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5666-L5694)).

RFC 1122 mục 4.2.3.4 cũng yêu cầu ứng dụng tắt được Nagle cho từng kết nối. Trên Linux, việc đó là option `TCP_NODELAY`.

## 3. Khoảng chờ 40 ms

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, thêm một database server `db` vào switch văn phòng. Laptop gửi 20 request trên một kết nối, mỗi request gồm 50 byte header và 50 byte body. Database trả lời 100 byte khi đã nhận đủ request. Chương trình `nagle` ghi request theo bốn cách, và lần chạy đầu ghi bằng hai lần `send()` với Nagle bật, như mặc định. Script đếm số segment TCP mà laptop gửi trong mỗi lần chạy.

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
// Small requests written in two parts. The client sends 20 requests on one
// connection, each a 50-byte header and a 50-byte body, and waits for a
// 100-byte answer. The server answers once it has the whole request. The
// client writes each request in one of four ways:
//   (none)   two send() calls, Nagle's algorithm on, the default
//   nodelay  two send() calls, Nagle's algorithm off with TCP_NODELAY
//   writev   one writev() call with both parts
//   more     MSG_MORE on the header, so the kernel waits for the body
//   g++ -std=c++17 -O2 -Wall -Wextra nagle.cpp -o nagle
//   ./nagle server 192.168.1.30    and    ./nagle client 192.168.1.30 [nodelay|writev|more]
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5432);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    char buf[100] = {};

    if (!strcmp(argv[1], "server")) {
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        listen(fd, 1);
        int conn = accept(fd, nullptr, nullptr);
        while (recv(conn, buf, sizeof buf, MSG_WAITALL) == sizeof buf) send(conn, buf, sizeof buf, 0);
        return 0;
    }

    const char* how = argc == 4 ? argv[3] : "";
    if (!strcmp(how, "nodelay")) {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
    connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    std::vector<double> ms;
    for (int i = 0; i < 20; i++) {
        auto t0 = std::chrono::steady_clock::now();
        if (!strcmp(how, "writev")) {
            iovec parts[2] = {{buf, 50}, {buf + 50, 50}};             // header and body
            if (writev(fd, parts, 2) < 0) return 1;
        } else {
            send(fd, buf, 50, !strcmp(how, "more") ? MSG_MORE : 0);   // header
            send(fd, buf + 50, 50, 0);                                 // body
        }
        recv(fd, buf, sizeof buf, MSG_WAITALL);                        // answer
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::vector<double> sorted = ms;
    std::sort(sorted.begin(), sorted.end());
    printf("   requests 1-5: %.2f %.2f %.2f %.2f %.2f ms, median of 20: %.2f ms\n", ms[0], ms[1], ms[2], ms[3], ms[4],
           sorted[10]);
}
```

```bash
#!/bin/bash
# The network of office.sh plus a database server "db" (192.168.1.30) on the
# office switch. The laptop sends it 20 small requests, writing them in the
# four ways of nagle.cpp, and counts the TCP segments it sends. Frames of the
# first run are saved at the laptop (nagle.pcap). Needs no root:
#   unshare --user --map-root-user --net --mount bash nagle.sh
. ./office.sh
export LC_ALL=C
quiet db
ip link add pdb netns sw type veth peer name eth0 netns db
ip -n sw link set pdb master br0 up
ip -n db link set eth0 address 02:00:00:00:00:30 up
ip -n db addr add 192.168.1.30/24 dev eth0
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1
ip netns exec laptop ping -c 1 -q 192.168.1.30 >/dev/null   # fill the ARP caches first
sent() {                                      # TCP segments the laptop sent since the last call
    ip netns exec laptop env NSTAT_HISTORY=/run/laptop.nstat nstat "$@" TcpOutSegs | awk 'NR > 1 {print $2}'
}
run() {                                       # $1: how the client writes, $2: file for the capture
    ip netns exec db ./nagle server 192.168.1.30 & server=$!
    sleep 0.2
    [ -n "${2:-}" ] && { ./capture laptop:eth0 1500 $2 & capture=$!; sleep 0.2; }
    ip netns exec laptop ./nagle client 192.168.1.30 $1
    wait $server ${2:+$capture}
    echo "   laptop sent $(sent) segments"
}
sent -n
echo "== two send() calls, Nagle on (the default)"
run "" nagle.pcap
echo "== two send() calls, TCP_NODELAY"
run nodelay
echo "== one writev() call"
run writev
echo "== MSG_MORE on the header"
run more
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra nagle.cpp -o nagle
unshare --user --map-root-user --net --mount bash nagle.sh
# -> == two send() calls, Nagle on (the default)
# ->    requests 1-5: 0.20 41.26 41.19 40.82 40.88 ms, median of 20: 41.01 ms
# ->    laptop sent 45 segments
# -> == two send() calls, TCP_NODELAY
# ->    requests 1-5: 0.20 0.20 0.23 0.04 0.03 ms, median of 20: 0.03 ms
# ->    laptop sent 45 segments
# -> == one writev() call
# ->    requests 1-5: 0.25 0.22 0.13 0.02 0.02 ms, median of 20: 0.02 ms
# ->    laptop sent 25 segments
# -> == MSG_MORE on the header
# ->    requests 1-5: 0.06 0.02 0.02 0.02 0.02 ms, median of 20: 0.02 ms
# ->    laptop sent 25 segments
```

</details>

Với hai lần `send()` và Nagle bật, mỗi request mất 41 ms, trừ request đầu tiên chỉ mất 0.20 ms. Hình dưới là request 1 và request 2 trong capture, với cột Delta là thời gian kể từ frame liền trước:

<p align="center">
  <img src="images/nagle_wireshark.svg" alt="Cửa sổ Wireshark mở nagle.pcap với cột Delta. Request 1 ở frame 4 tới 9: header 50 byte, db ACK ngay, body 50 byte, db ACK, trả lời 100 byte, tất cả trong 0.2 ms. Request 2: frame 10 header 50 byte, frame 11 db ACK sau 0.041126 s, frame 12 body 50 byte ngay sau ACK, frame 14 trả lời 100 byte">
</p>

- **Request 1 nhanh vì kết nối còn ở chế độ quickack.** Kết nối mới ACK ngay từng segment (frame 5 và 7), nên Nagle không phải giữ body.
- **Từ request 2, ACK trễ 41 ms.** Frame 10 gửi header. Database chưa có đủ request nên chưa trả lời, và giữ ACK lại. Trong lúc đó Nagle giữ body, vì header là segment nhỏ chưa được ACK. Hai bên chờ nhau cho tới khi timer delayed ACK hết hạn sau 41.126 ms (frame 11). Body đi ngay sau đó (frame 12), và câu trả lời tới ở frame 14.

> Độ trễ dừng đúng quanh 40 ms trong một dịch vụ nội bộ là dấu hiệu của vòng chờ này. Khi gặp nó, hãy tìm chỗ ứng dụng ghi một request bằng nhiều lần gọi liền nhau trên cùng một kết nối.

## 4. Bốn cách ghi request

Bảng dưới gom kết quả của lab ở mục 3. Số segment đã gồm 5 segment không mang dữ liệu của bắt tay, lúc đóng và ACK riêng.

<div align="center">

| Cách ghi | Trung vị một request | Segment laptop gửi cho 20 request |
|:---|---:|---:|
| Hai lần `send()`, Nagle bật | 41.01 ms | 45 |
| Hai lần `send()`, `TCP_NODELAY` | 0.03 ms | 45 |
| Một lần `writev()` | 0.02 ms | 25 |
| `MSG_MORE` cho header, rồi `send()` body | 0.02 ms | 25 |

</div>

- **`TCP_NODELAY` chỉ sửa khoảng chờ.** Header và body vẫn đi thành hai segment, nên laptop vẫn gửi 45 segment.
- **Một lần ghi sửa cả hai.** `writev()` ghi nhiều buffer bằng một system call, và kernel đóng chúng vào một segment. Chép header và body vào một buffer rồi gọi `send()` một lần cũng cho kết quả đó.
- **`MSG_MORE` báo kernel còn dữ liệu sắp tới.** Kernel giữ header lại cho tới lần `send()` không có cờ này ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L734-L735)). `TCP_CORK` làm việc tương tự cho cả socket: segment chưa đầy nằm chờ tới khi gỡ cờ, nhưng không quá 200 ms ([tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)).

> `TCP_NODELAY` vẫn nên bật cho giao thức hỏi đáp, vì không phải thư viện nào cũng gom được mỗi request vào một lần ghi. Thư viện `net` của Go bật sẵn nó cho mọi kết nối TCP, và nhiều client của database cũng bật sẵn. Ở bên nhận, `TCP_QUICKACK` cho ACK đi ngay, nhưng cờ này không giữ lâu: kernel tự quay lại delayed ACK tùy theo luồng dữ liệu (tcp(7)).

## 5. Sai lầm thường gặp

1. **Ghi một request bằng nhiều lần `send()` nhỏ.** Nagle cộng delayed ACK thêm 40 ms vào mỗi request (mục 3).
2. **Đo một request rồi kết luận là nhanh.** Request đầu tiên đi trong chế độ quickack và không bị chờ, nên phải đo nhiều request trên cùng một kết nối (mục 3).
3. **Bật `TCP_NODELAY` rồi coi như xong.** Khoảng chờ biến mất, nhưng mỗi lần ghi nhỏ vẫn thành một segment riêng (mục 4).
4. **Bật `TCP_CORK` rồi quên gỡ.** Phần cuối của response nằm chờ tới 200 ms (mục 4).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Delayed ACK tối thiểu của Linux | 40 ms |
| Delayed ACK tối đa theo RFC 1122 | dưới 0.5 s |
| Tắt Nagle | `setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one)` |
| Ghi nhiều buffer bằng một lần gọi | `writev(fd, iov, n)` |
| Báo kernel còn dữ liệu sắp tới | `send(fd, buf, len, MSG_MORE)`, hoặc `TCP_CORK` cho cả socket |
| ACK ngay, một lần | `setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof one)` |
| Tìm khoảng chờ trong Wireshark | thêm cột `frame.time_delta_displayed` |

</div>

- Nagle giữ segment nhỏ khi segment nhỏ gửi trước đó chưa được ACK.
- Delayed ACK giữ ACK ít nhất 40 ms để đi chung với câu trả lời.
- Ghi cả request bằng một lần gọi tránh được cả khoảng chờ lẫn segment thừa.

## 7. Nguồn tham khảo

- J. Nagle, RFC 896, *Congestion Control in IP/TCP Internetworks*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc896)
- R. Braden, RFC 1122, *Requirements for Internet Hosts - Communication Layers*, mục 4.2.3.2 (delayed ACK), 4.2.3.4 (Nagle). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- Linux v6.8: [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1976) (Nagle), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5666) (khi nào ACK), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L734) (`MSG_MORE`), [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L138).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_NODELAY`, `TCP_CORK`, `TCP_QUICKACK`), [send(2)](https://man7.org/linux/man-pages/man2/send.2.html) (`MSG_MORE`), [writev(2)](https://man7.org/linux/man-pages/man2/writev.2.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html).
- Go, package `net`, [`TCPConn.SetNoDelay`](https://pkg.go.dev/net#TCPConn.SetNoDelay).
