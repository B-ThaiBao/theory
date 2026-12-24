# Kết nối tới đích (connect)

> Đọc sau [socket.md](../socket.md) mục 2 và [port.md](../port/port.md) mục 2. Note này nói về `connect()`: với TCP nó chờ gì và báo lỗi gì, cách dùng nó trên socket non-blocking, và nó làm gì trên socket UDP, nơi không có gì để bắt tay. Bắt tay ba bước nằm ở [connection.md](../../transport/tcp/connection/connection.md) mục 2.1. Lỗi ICMP tới socket UDP đã connect nằm ở [error.md](../error/error.md).
>
> Điều đáng ngạc nhiên nhất: `connect()` tới một port bị firewall bỏ gói chặn thread 136 s rồi mới báo `ETIMEDOUT`. Port không ai nghe thì báo `ECONNREFUSED` sau đúng một RTT, 20 ms (mục 2). Trong 136 s đó, Linux 6.8 gửi 11 SYN, năm lần gửi lại đầu tiên cách nhau đều 1 s (mục 3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> `connect()` của TCP gửi SYN rồi chờ. SYN-ACK tới thì thành công, RST tới thì `ECONNREFUSED`, ICMP tới thì lỗi tương ứng, còn im lặng thì kernel gửi lại SYN tới khi hết lượt. Ứng dụng cần giới hạn thời gian chờ thì dùng socket non-blocking với `poll()`. `connect()` của UDP không gửi gì: nó chỉ ghi địa chỉ đích, chọn địa chỉ nguồn, lọc datagram tới, và cho socket nhận lỗi ICMP.

- **Là gì**: lời gọi gắn socket với một đích. Với TCP, nó mở kết nối bằng bắt tay ba bước. Với UDP, nó chỉ ghi nhớ đích.
- **Để làm gì**: TCP phải `connect()` thì mới gửi được dữ liệu. UDP thì không bắt buộc, nhưng socket đã connect gửi được bằng `send()`, chỉ nhận từ đúng đích đó, và biết khi đích không có ai nghe.
- **Vì sao phải biết thời gian chờ**: với giá trị mặc định, một `connect()` có thể chặn thread hơn hai phút. Ứng dụng mạng nào cũng cần tự đặt giới hạn.

## 2. connect() của TCP

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều, nên RTT giữa laptop và web server là 20 ms. Web server nghe port 8080, không có gì trên port 8081, và bỏ mọi packet tới port 8082 bằng iptables. Router của nhà mạng trả ICMP host unreachable cho địa chỉ `198.51.100.99`. Laptop gọi `connect()` blocking tới các đích đó, rồi gọi `connect()` non-blocking ở mục 4. Lần `connect()` cuối dùng giá trị mặc định, và capture ở laptop ghi lại các SYN của nó.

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
// connect() on TCP: what it waits for and how it fails. "serve" runs on the
// web server and accepts on port 8080. Port 8081 has no listener, the script
// drops everything sent to port 8082, and the ISP's router answers
// 198.51.100.99 with ICMP host unreachable. On the laptop, "block" makes
// blocking connect() calls, "nonblock" makes non-blocking ones and waits with
// poll() for at most 2 s, and "long" makes one blocking connect() to port
// 8082 with the default number of SYN retries.
//   g++ -std=c++17 -O2 -Wall -Wextra dial.cpp -o dial
//   ./dial serve, then ./dial block, ./dial nonblock, ./dial long
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>

using Clock = std::chrono::steady_clock;

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

static const char* result(int r) { return r == 0 ? "OK" : strerrorname_np(errno); }

static void blocking(const char* ip, int port, const char* how = "", int syncnt = 0, int timeout_ms = 0) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (syncnt) setsockopt(fd, IPPROTO_TCP, TCP_SYNCNT, &syncnt, sizeof syncnt);
    timeval tv{timeout_ms / 1000, timeout_ms % 1000 * 1000};
    if (timeout_ms) setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_in a = address(ip, port);
    auto t0 = Clock::now();
    int r = connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    printf("   connect() to %s:%d%s: %s after %.1f ms\n", ip, port, how, result(r), ms_since(t0));
    close(fd);
}

static void nonblocking(int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    sockaddr_in a = address("198.51.100.10", port);
    auto t0 = Clock::now();
    int r = connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    const char* first = result(r);
    double ms = ms_since(t0);
    r = connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    printf("   non-blocking connect() to :%d: %s after %.1f ms, called again: %s\n", port, first, ms, result(r));
    pollfd p{fd, POLLOUT, 0};
    int n = poll(&p, 1, 2000), err = 0;
    socklen_t len = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (n == 0) printf("     poll(): nothing after %.1f ms, the program gives up\n", ms_since(t0));
    else printf("     poll(): writable after %.1f ms, SO_ERROR %s\n", ms_since(t0), err ? strerrorname_np(err) : "0");
    close(fd);
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "serve")) {
        int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a = address("0.0.0.0", 8080);
        bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        listen(fd, 16);
        for (;;) accept(fd, nullptr, nullptr);              // keep every connection open
    }
    if (!strcmp(argv[1], "block")) {
        blocking("198.51.100.10", 8080);
        blocking("198.51.100.10", 8081);
        blocking("198.51.100.99", 8080);
        blocking("198.51.100.10", 8082, ", TCP_SYNCNT 2", 2);
        blocking("198.51.100.10", 8082, ", SO_SNDTIMEO 1 s", 0, 1000);
    }
    if (!strcmp(argv[1], "nonblock")) {
        nonblocking(8080);
        nonblocking(8081);
        nonblocking(8082);
    }
    if (!strcmp(argv[1], "long")) blocking("198.51.100.10", 8082, ", default SYN retries");
}
```

```bash
#!/bin/bash
# The network of office.sh, with 10 ms of delay each way between the router
# and the ISP. The web server drops TCP port 8082, and the ISP's router
# answers 198.51.100.99 with ICMP host unreachable. The laptop runs the
# connect() calls of dial.cpp; frames of the last, long one are saved in
# syn.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash dial.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec isp ip route add unreachable 198.51.100.99/32
ip netns exec web iptables -A INPUT -p tcp --dport 8082 -j DROP
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null   # fill the ARP caches first
ip netns exec web ./dial serve & server=$!
sleep 0.2
ip netns exec laptop ./dial block
ip netns exec laptop ./dial nonblock
./capture laptop:eth0 140000 syn.pcap & capture=$!
sleep 0.2
ip netns exec laptop ./dial long
wait $capture
kill $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra dial.cpp -o dial
unshare --user --map-root-user --net --mount bash dial.sh
# ->    connect() to 198.51.100.10:8080: OK after 20.2 ms
# ->    connect() to 198.51.100.10:8081: ECONNREFUSED after 20.1 ms
# ->    connect() to 198.51.100.99:8080: EHOSTUNREACH after 20.2 ms
# ->    connect() to 198.51.100.10:8082, TCP_SYNCNT 2: ETIMEDOUT after 7173.5 ms
# ->    connect() to 198.51.100.10:8082, SO_SNDTIMEO 1 s: EINPROGRESS after 1024.0 ms
# ->    non-blocking connect() to :8080: EINPROGRESS after 0.1 ms, called again: EALREADY
# ->      poll(): writable after 20.1 ms, SO_ERROR 0
# ->    non-blocking connect() to :8081: EINPROGRESS after 0.0 ms, called again: EALREADY
# ->      poll(): writable after 20.1 ms, SO_ERROR ECONNREFUSED
# ->    non-blocking connect() to :8082: EINPROGRESS after 0.0 ms, called again: EALREADY
# ->      poll(): nothing after 2002.1 ms, the program gives up
# ->    connect() to 198.51.100.10:8082, default SYN retries: ETIMEDOUT after 135988.1 ms
```

</details>

Bảng dưới gom các lần `connect()` blocking:

<div align="center">

| Đích | Kết quả | Thời gian | Vì sao |
|:---|:---|---:|:---|
| `:8080`, có server nghe | `OK` | 20.2 ms | SYN-ACK về sau một RTT |
| `:8081`, không ai nghe | `ECONNREFUSED` | 20.1 ms | Web server trả RST |
| `198.51.100.99:8080` | `EHOSTUNREACH` | 20.2 ms | Router của nhà mạng trả ICMP host unreachable |
| `:8082` bị bỏ gói, `TCP_SYNCNT` 2 | `ETIMEDOUT` | 7.2 s | Hết thời gian cho phép của 2 lần gửi lại |
| `:8082` bị bỏ gói, mặc định | `ETIMEDOUT` | 136 s | 11 SYN không có trả lời |

</div>

- **`connect()` thành công sau một RTT.** Nó trả về khi SYN-ACK tới và ACK cuối đã gửi. Lúc đó server chưa cần gọi `accept()` ([accept.md](../accept/accept.md)).
- **RST và ICMP báo lỗi ngay.** Trong trạng thái SYN-SENT, mọi lỗi ICMP unreachable đều kết thúc `connect()` ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L596-L616)). Cùng ICMP đó tới một kết nối đã mở thì chỉ là lỗi mềm, ghi lại chờ báo khi timeout ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L635-L641)), như [error.md](../error/error.md) giải thích.
- **Im lặng thì phải chờ hết lượt gửi lại.** Firewall bỏ gói không báo gì, nên client không phân biệt được với một đường mạng đang nghẽn. Mục 3 cho biết kernel chờ bao lâu.

> `ETIMEDOUT` từ `connect()` thường có nghĩa là có firewall bỏ gói ở đâu đó, không phải máy đích đã tắt. Máy đích tắt mà nằm sau một router thì router thường trả ICMP, và lỗi là `EHOSTUNREACH` sau vài RTT. Bảng lỗi theo từng tầng nằm ở [osi.md](../../foundation/model/osi/osi.md) mục 5.1.

## 3. Lịch gửi lại SYN

Hình dưới là 11 SYN của lần `connect()` cuối, cột Khoảng cách là thời gian từ SYN trước:

<p align="center">
  <img src="images/connect_syn.svg" alt="Cửa sổ Wireshark mở syn.pcap với filter tcp. Mười một SYN từ 192.168.1.10 port 42816 tới 198.51.100.10 port 8082. SYN đầu ở giây 0, mười SYN sau được Wireshark đánh dấu TCP Retransmission, nền đen chữ đỏ. Khoảng cách giữa các SYN là 1.012, 1.024, 1.024, 1.024, 1.024 giây, rồi 2.048, 4.032, 8.064, 16.384 và 32.256 giây. SYN cuối ở giây 67.9">
</p>

Lịch đó có hai phần:

- **Năm khoảng đầu đều 1 s.** Timeout đầu tiên là 1 s ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L150)). Từ Linux 6.5, sysctl `net.ipv4.tcp_syn_linear_timeouts`, mặc định 4, giữ timeout không đổi cho 4 lần gửi lại đầu tiên ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L648-L656)). Tài liệu kernel ghi đúng lịch đó: 1, 1, 1, 1, 1, 2, 4, ... giây.
- **Sau đó timeout nhân đôi**: 2, 4, 8, 16, 32 s, rồi 64 s chờ cho SYN cuối. Số đo dài hơn một chút, như 1.024 thay vì 1 s, vì kernel làm tròn timer lên theo độ mịn của timer wheel.

Tổng thời gian trên lý thuyết là:

$$
1 + 1 + 1 + 1 + 1 + 2 + 4 + 8 + 16 + 32 + 64 = 131 \text{ s}
$$

Với phần làm tròn, lab đo được 136 s.

Kernel dừng ở giới hạn nào tới trước trong hai giới hạn ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L251-L262), [L283-L285](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L283-L285)):

1. **Số lần gửi lại**: `tcp_syn_retries` cộng `tcp_syn_linear_timeouts`, mặc định 6 + 4 = 10. Option `TCP_SYNCNT` thay `tcp_syn_retries` cho từng socket.
2. **Thời gian**: thời gian mà `tcp_syn_retries` lần gửi lại sẽ tốn nếu timeout nhân đôi ngay từ đầu, tức $2^{n+1} - 1$ giây với $n$ lần gửi lại ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L188-L201)). Với $n = 6$ là 127 s, với $n = 2$ là 7 s. `TCP_USER_TIMEOUT` cũng là một giới hạn thời gian kiểu này.

Với giá trị mặc định, hai giới hạn tới gần như cùng lúc, sau SYN thứ 11. Với `TCP_SYNCNT` bằng 2, giới hạn thời gian 7 s tới trước, khi client mới gửi 6 SYN. Đó là dòng 7.2 s của lab.

> Tài liệu và note cũ hay ghi lịch 1, 2, 4, ..., 64 s với 7 SYN. Đó là lịch trước Linux 6.5, khi chưa có `tcp_syn_linear_timeouts`. Tổng thời gian gần như không đổi, nhưng số SYN và thời điểm của chúng đã khác.

## 4. connect() non-blocking

Trên socket non-blocking, `connect()` của TCP trả `EINPROGRESS` ngay sau khi gửi SYN ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L687-L691)). Ứng dụng chờ socket ghi được (writable) bằng `poll()`, rồi đọc kết quả bằng `getsockopt(SO_ERROR)`. Phần `nonblock` của lab ở mục 2 cho thấy ba kết quả:

- **`:8080`**: `poll()` báo ghi được sau 20.1 ms, và `SO_ERROR` là 0.
- **`:8081`**: `poll()` cũng báo ghi được sau 20.1 ms, nhưng `SO_ERROR` là `ECONNREFUSED`. Ghi được chỉ nghĩa là việc kết nối đã xong, thành công hay thất bại.
- **`:8082`**: `poll()` hết 2 s mà không có gì, và chương trình tự bỏ cuộc rồi đóng socket. Đây là cách đặt giới hạn thời gian cho `connect()` mà không phụ thuộc lịch SYN của kernel.

Gọi lại `connect()` trong lúc đang kết nối thì nhận `EALREADY`, sau khi đã kết nối thì nhận `EISCONN` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L653-L666)). Chuyện chờ socket sẵn sàng nói chung nằm ở [poll.md](../poll/poll.md).

`connect()` blocking cũng bị giới hạn bởi `SO_SNDTIMEO`, nhưng kết quả dễ gây hiểu lầm. Lab đặt `SO_SNDTIMEO` 1 s cho `:8082`, và `connect()` trả về sau 1024 ms với lỗi `EINPROGRESS`, không phải `ETIMEDOUT` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L695-L705)). Kết nối vẫn tiếp tục ở phía sau, và kernel vẫn gửi lại SYN. Một signal cắt ngang `connect()` blocking cũng vậy: lời gọi trả `EINTR`, còn kết nối thì tiếp tục ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L707-L709)).

Thư viện mạng nào cũng phải tự lo chuyện này. `net.Dialer` của Go mặc định không có timeout, và tài liệu của nó nhắc rằng hệ điều hành thường cắt ở khoảng 3 phút ([dial.go](https://github.com/golang/go/blob/go1.22.0/src/net/dial.go#L72-L84)). Khi tên miền có cả địa chỉ IPv6 và IPv4, Go gọi hai `connect()` non-blocking lệch nhau 300 ms và lấy kết nối nào xong trước ([dial.go](https://github.com/golang/go/blob/go1.22.0/src/net/dial.go#L107-L115)). Cách đó gọi là Happy Eyeballs (RFC 8305), và chỉ làm được với `connect()` non-blocking.

## 5. connect() của UDP

Lab dưới đây làm việc với các socket UDP của laptop. Chương trình tự chuyển vào namespace của laptop hay của router văn phòng trước mỗi bước, nên đóng được cả hai vai. Lab dùng lại `office.sh` ở mục 2.

<details>
<summary>Code</summary>

```cpp
// What connect() changes on a UDP socket of the laptop. One program plays
// every side: it moves into the namespace of the laptop or of the office
// router before each step, and reads the counters of the laptop.
//   g++ -std=c++17 -O2 -Wall -Wextra udpconn.cpp -o udpconn
//   ./udpconn, inside the network of office.sh
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

static void enter(const char* ns) {                       // move this process into /run/netns/<ns>
    int fd = open((std::string("/run/netns/") + ns).c_str(), O_RDONLY);
    setns(fd, CLONE_NEWNET);
    close(fd);
}

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static std::string local(int fd) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

static long frames_sent() {                                // tx_packets of eth0 in the current namespace
    std::ifstream f("/sys/class/net/eth0/statistics/tx_packets");
    long n = 0;
    f >> n;
    return n;
}

static long udp_counter(const char* field) {               // a Udp counter of /proc/net/snmp
    std::ifstream snmp("/proc/net/snmp");
    std::string names, values, name, value;
    while (std::getline(snmp, names) && std::getline(snmp, values)) {
        std::istringstream n(names), v(values);
        while (names.rfind("Udp:", 0) == 0 && n >> name && v >> value)
            if (name == field) return std::stol(value);
    }
    return -1;
}

static int connect_to(int fd, const char* ip, int port) {
    sockaddr_in a = address(ip, port);
    return connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
}

static int bound(int port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    return fd;
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    enter("laptop");
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    printf("   new socket: local %s\n", local(fd).c_str());
    long before = frames_sent();
    connect_to(fd, "198.51.100.10", 5000);
    printf("   connect() to 198.51.100.10:5000: local %s, eth0 sent %ld frames\n", local(fd).c_str(),
           frames_sent() - before);

    int open_ = bound(6000), peer = bound(6001);
    connect_to(peer, "198.51.100.10", 5000);
    long no_ports = udp_counter("NoPorts");
    enter("router");                                        // the office router sends to both ports
    int router = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in me = address("192.168.1.1", 7000);
    bind(router, reinterpret_cast<sockaddr*>(&me), sizeof me);
    for (int port : {6000, 6001}) {
        sockaddr_in laptop = address("192.168.1.10", port);
        sendto(router, "x", 1, 0, reinterpret_cast<sockaddr*>(&laptop), sizeof laptop);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    enter("laptop");
    char buf[8];
    printf("   datagram from 192.168.1.1:7000 to port 6000, socket not connected: %s\n",
           recv(open_, buf, sizeof buf, 0) > 0 ? "received" : "not received");
    printf("   datagram from 192.168.1.1:7000 to port 6001, socket connected to the web server: %s\n",
           recv(peer, buf, sizeof buf, 0) > 0 ? "received" : "not received");
    printf("   UdpNoPorts of the laptop: %ld -> %ld\n", no_ports, udp_counter("NoPorts"));

    sockaddr unspec{};
    unspec.sa_family = AF_UNSPEC;
    connect(fd, &unspec, sizeof unspec);
    printf("   connect(AF_UNSPEC) on the first socket: local %s\n", local(fd).c_str());
    connect(peer, &unspec, sizeof unspec);
    printf("   connect(AF_UNSPEC) on the socket bound to port 6001: local %s\n", local(peer).c_str());

    int lan = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
    printf("   connect() to 192.168.1.255:9: %s\n", connect_to(lan, "192.168.1.255", 9) ? strerrorname_np(errno) : "OK");
    setsockopt(lan, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    printf("   same with SO_BROADCAST: %s\n", connect_to(lan, "192.168.1.255", 9) ? strerrorname_np(errno) : "OK");
}
```

```bash
#!/bin/bash
# The network of office.sh. udpconn.cpp works on UDP sockets of the laptop.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash udpconn.sh
. ./office.sh
./udpconn
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra udpconn.cpp -o udpconn
unshare --user --map-root-user --net --mount bash udpconn.sh
# ->    new socket: local 0.0.0.0:0
# ->    connect() to 198.51.100.10:5000: local 192.168.1.10:41023, eth0 sent 0 frames
# ->    datagram from 192.168.1.1:7000 to port 6000, socket not connected: received
# ->    datagram from 192.168.1.1:7000 to port 6001, socket connected to the web server: not received
# ->    UdpNoPorts of the laptop: 0 -> 1
# ->    connect(AF_UNSPEC) on the first socket: local 0.0.0.0:0
# ->    connect(AF_UNSPEC) on the socket bound to port 6001: local 0.0.0.0:6001
# ->    connect() to 192.168.1.255:9: EACCES
# ->    same with SO_BROADCAST: OK
```

</details>

Mỗi dòng cho thấy một việc mà `connect()` làm trên socket UDP:

- **Không frame nào rời máy.** UDP không có bắt tay, nên `connect()` thành công dù web server không có gì trên port 5000.
- **Socket có địa chỉ và port.** Kernel tự bind một port tạm ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L591-L593)), rồi lấy địa chỉ nguồn theo route tới đích ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L64-L70)).
- **Socket chỉ nhận từ đúng đích.** Datagram của router tới port 6001 không vào socket đã connect tới web server, vì địa chỉ nguồn không khớp ([demux.md](../../transport/udp/demux/demux.md) mục 4). Laptop coi như không ai nhận: `UdpNoPorts` tăng 1, và router nhận về ICMP port unreachable. Socket chưa connect ở port 6000 thì nhận bình thường.
- **`connect()` với `AF_UNSPEC` gỡ connect** ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L582-L583)). Port được bind tự động thì bị trả lại, port do ứng dụng bind thì giữ ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1911-L1936)).
- **`connect()` tới địa chỉ broadcast cần `SO_BROADCAST`**, giống `sendto()` ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L59-L63)).

Socket UDP đã connect còn có hai lợi ích nằm ở note khác: `send()` không phải tra route lại cho mỗi datagram ([send.md](../send/send.md)), và lỗi ICMP như port unreachable tới được ứng dụng ([error.md](../error/error.md)).

Resolver của glibc dùng đúng lợi ích thứ hai. Nó connect socket UDP tới DNS server, để server không chạy thì lần đọc sau trả `ECONNREFUSED` ngay, thay vì chờ hết timeout 5 s ([res_send.c](https://github.com/bminor/glibc/blob/glibc-2.35/resolv/res_send.c#L832-L855)). [stub.md](../../application/dns/stub/stub.md) mục 4 đo hai trường hợp này từ phía DNS.

> Đừng connect socket UDP khi câu trả lời có thể tới từ một địa chỉ hay port khác. Ví dụ server TFTP trả lời từ một port mới cho mỗi lần truyền (RFC 1350 mục 4). Socket đã connect bỏ câu trả lời đó, như datagram của router ở dòng thứ tư của lab.

## 6. Sai lầm thường gặp

1. **Gọi `connect()` blocking mà không có giới hạn thời gian.** Với đích bị bỏ gói, thread bị chặn 136 s (mục 3).
2. **Đọc `ETIMEDOUT` là máy đích đã tắt.** Thường đó là firewall bỏ gói. Máy tắt sau một router thường làm router trả ICMP, và lỗi là `EHOSTUNREACH` (mục 2).
3. **Coi `EINPROGRESS` là lỗi.** Với socket non-blocking, đó là kết quả bình thường. Kết quả thật nằm ở `SO_ERROR` sau khi `poll()` báo ghi được (mục 4).
4. **Giới hạn `connect()` bằng `SO_SNDTIMEO` rồi dùng tiếp socket.** Lời gọi trả `EINPROGRESS`, còn kết nối vẫn tiếp tục ở phía sau. Đóng socket đó đi (mục 4).
5. **Tin rằng `connect()` UDP thành công nghĩa là có server.** Nó không gửi gì, nên thành công cả khi đích không tồn tại (mục 5).
6. **Connect socket UDP khi câu trả lời tới từ địa chỉ khác.** Câu trả lời bị bỏ, và ứng dụng chờ tới timeout (mục 5).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| `connect()` tới đích bị bỏ gói, mặc định Linux 6.8 | 11 SYN, `ETIMEDOUT` sau 136 s đo được |
| Lịch SYN | 1, 1, 1, 1, 1, rồi 2, 4, 8, 16, 32 s, chờ thêm 64 s |
| Giảm thời gian chờ cho một socket | `TCP_SYNCNT`, `TCP_USER_TIMEOUT` |
| Giảm cho cả network namespace | `net.ipv4.tcp_syn_retries`, `net.ipv4.tcp_syn_linear_timeouts` |
| Giới hạn trong ứng dụng | Socket non-blocking, `poll(POLLOUT, timeout)`, rồi `SO_ERROR` |
| `ECONNREFUSED` | RST, hay ICMP port unreachable |
| `EHOSTUNREACH`, `ENETUNREACH` | ICMP từ router |
| `EINPROGRESS`, `EALREADY`, `EISCONN` | Đang kết nối, gọi lại khi đang kết nối, đã kết nối |
| Gỡ connect của socket UDP | `connect()` với `sa_family = AF_UNSPEC` |

</div>

- `connect()` của TCP chờ một RTT khi thành công, và có thể chờ hơn hai phút khi bị bỏ gói.
- Giới hạn thời gian thật sự nằm trong ứng dụng: non-blocking và `poll()`.
- `connect()` của UDP không gửi gì, nhưng đổi cách socket nhận và báo lỗi.

## 8. Nguồn tham khảo

- W. Eddy, RFC 9293, *Transmission Control Protocol (TCP)*, mục 3.5 về bắt tay. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- V. Paxson và cộng sự, RFC 6298, *Computing TCP's Retransmission Timer*, mục 2.1 về timeout đầu tiên 1 s. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6298)
- R. Braden, RFC 1122, *Requirements for Internet Hosts, Communication Layers*, mục 4.2.3.9 về lỗi ICMP của TCP. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- D. Schinazi, T. Pauly, RFC 8305, *Happy Eyeballs Version 2: Better Connectivity Using Concurrency*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8305)
- K. Sollins, RFC 1350, *The TFTP Protocol (Revision 2)*, mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1350)
- Linux v6.8: [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c), [`net/ipv4/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_syn_retries`, `tcp_syn_linear_timeouts`).
- Man page [connect(2)](https://man7.org/linux/man-pages/man2/connect.2.html), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_SYNCNT`, `TCP_USER_TIMEOUT`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_ERROR`, `SO_SNDTIMEO`).
- glibc 2.35, [`resolv/res_send.c`](https://github.com/bminor/glibc/blob/glibc-2.35/resolv/res_send.c). Go 1.22, [`src/net/dial.go`](https://github.com/golang/go/blob/go1.22.0/src/net/dial.go).
