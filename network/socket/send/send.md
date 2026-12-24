# Gửi qua socket (send)

> Đọc sau [socket.md](../socket.md) mục 2, nơi `send()` của cả TCP lẫn UDP trả về sau 0.1 ms, và [sk_buff.md](../../foundation/buffer/sk_buff/sk_buff.md) mục 6 về truesize. Note này nói về đường gửi ở lớp socket: `send()` trả về lúc nào, bộ đệm gửi được tính và lớn lên ra sao, ứng dụng bị chặn và được đánh thức lúc nào, dữ liệu nằm chờ trong kernel bao lâu, và datagram bị bỏ ngay trên máy gửi ở đâu. Bên nhận đọc chậm làm `send()` của TCP bị chặn theo cửa sổ nhận, như [flow-control.md](../../transport/tcp/flow-control/flow-control.md) đo. Nagle và `TCP_CORK` nằm ở [nagle.md](../../transport/tcp/nagle/nagle.md). Gửi nhiều datagram trong một lần gọi bằng `sendmmsg()` hay `UDP_SEGMENT` nằm ở [buffer.md](../../foundation/buffer/buffer.md) mục 5.
>
> Điều đáng ngạc nhiên nhất: một tin khẩn ghi ngay sau 4 MiB dữ liệu tới chậm 1 s, dù `send()` của nó trả về tức thì. Gần 1 MB dữ liệu đã nằm chờ trước nó trong kernel của máy gửi (mục 4). Còn với UDP, `sendto()` trả thành công cho cả 1000 datagram, mà chỉ 50 datagram rời máy (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> `send()` trả về khi dữ liệu đã được chép vào kernel, không phải khi nó đã đi. TCP giữ dữ liệu trong bộ đệm gửi cho tới khi bên kia ACK. UDP dựng xong datagram ngay trong lời gọi, giao nó cho tầng IP, rồi không theo dõi nữa. Bộ đệm gửi chặn ứng dụng khi đầy, và chỉ thả ra khi đã trống đáng kể. Dữ liệu nằm chờ trong bộ đệm là độ trễ của mọi thứ ghi sau nó.

- **Là gì**: đường từ `send()` tới card mạng. Nó đi qua bộ đệm gửi của socket, rồi qua tầng IP và qdisc.
- **Để làm gì**: để ứng dụng ghi xong rồi làm việc khác. Kernel gửi dữ liệu theo tốc độ của mạng và của bên nhận.
- **Vì sao cần hiểu**: `send()` thành công không có nghĩa là bên kia đã nhận, bộ đệm lớn che giấu độ trễ, và một số chỗ bỏ datagram không báo lỗi cho ứng dụng.

## 2. Lúc send() trả về

TCP và UDP làm hai việc khác nhau trong `send()`:

- **TCP chép dữ liệu vào hàng đợi ghi rồi trả về.** Dữ liệu được gửi khi cửa sổ tắc nghẽn và cửa sổ nhận cho phép, và nằm lại trong hàng đợi tới khi được ACK, để gửi lại nếu mất. Hàng đợi đầy thì socket blocking chờ ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1292-L1301)), còn socket non-blocking trả số byte đã chép được, hay `EAGAIN` nếu chưa chép được byte nào.
- **UDP dựng và giao datagram ngay trong lời gọi.** `udp_sendmsg` chọn route, chép dữ liệu vào skb, điền header và đưa skb xuống tầng IP ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1038-L1314)). Kernel không giữ bản sao nào để gửi lại.

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN 10 Mbit/s trễ 10 ms mỗi chiều. Router văn phòng giữ tối đa 100 packet chờ link đó. Laptop gửi 4 MiB cho web server bằng 64 lần `send()` blocking, mỗi lần 64 KiB, rồi gửi một tin khẩn mang thời điểm nó được ghi. Sau vài lần `send()`, chương trình in thời gian lời gọi đó chờ, `SO_SNDBUF`, số byte chưa được ACK (`SIOCOUTQ`) và số byte chưa gửi (`SIOCOUTQNSD`) ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L623-L641)). Lần chạy thứ hai đặt `TCP_NOTSENT_LOWAT`, dùng ở mục 4.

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
// What send() on TCP waits for. "send plain|lowat" runs on the laptop: it
// writes 4 MiB to the web server in 64 KiB send() calls, then one urgent
// message that carries the time it was written. "lowat" first sets
// TCP_NOTSENT_LOWAT to 128 KiB. After chosen calls it prints how long the
// call took and what the kernel holds for the socket. "serve" runs on the web
// server, reads everything, and prints how late the urgent message is.
//   g++ -std=c++17 -O2 -Wall -Wextra bulk.cpp -o bulk
//   ./bulk serve, then ./bulk send plain, ./bulk send lowat
#include <arpa/inet.h>
#include <linux/sockios.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <string>

static const int CHUNK = 64 * 1024, BULK = 4 * 1024 * 1024;

static double now_ms() {                                   // CLOCK_MONOTONIC is shared by every namespace
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static void serve() {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", 8080);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, 4);
    for (int round = 0; round < 2; round++) {
        int c = accept(fd, nullptr, nullptr);
        static char buf[CHUNK];
        std::string tail;
        long total = 0;
        ssize_t n;
        while ((n = recv(c, buf, sizeof buf, 0)) > 0) {
            if (total + n > BULK) tail.append(buf + std::max(0L, BULK - total), buf + n);
            total += n;
        }
        printf("   server: urgent message arrives %.0f ms after its send()\n", now_ms() - std::stod(tail.substr(1)));
        close(c);
    }
}

static void report(int fd, int call, double took, double t0) {
    int sndbuf = 0, unacked = 0, unsent = 0;
    socklen_t len = sizeof sndbuf;
    getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, &len);
    ioctl(fd, SIOCOUTQ, &unacked);                          // bytes written but not yet acknowledged
    ioctl(fd, SIOCOUTQNSD, &unsent);                        // bytes written but not yet sent
    printf("   call %2d at %5.0f ms: took %4.0f ms, SO_SNDBUF %7d, unacked %7d, unsent %7d\n", call, now_ms() - t0,
           took, sndbuf, unacked, unsent);
}

static void send_all(bool lowat) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), limit = 128 * 1024;
    if (lowat) setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &limit, sizeof limit);
    sockaddr_in web = address("198.51.100.10", 8080);
    connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web);
    static char data[CHUNK];
    memset(data, 'x', sizeof data);
    double t0 = now_ms();
    for (int call = 1; call <= BULK / CHUNK; call++) {
        double start = now_ms();
        send(fd, data, sizeof data, 0);                     // blocking: returns once all 64 KiB are copied
        if (call == 1 || call == 2 || call == 8 || call == 32 || call == BULK / CHUNK)
            report(fd, call, now_ms() - start, t0);
    }
    std::string urgent = "!" + std::to_string(now_ms());
    send(fd, urgent.data(), urgent.size(), 0);
    shutdown(fd, SHUT_WR);
    char c;
    while (recv(fd, &c, 1, 0) > 0) {}                       // the server closes once it has read everything
    printf("   all data delivered at %.0f ms\n", now_ms() - t0);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 2 && !strcmp(argv[1], "serve")) serve();
    if (argc == 3 && !strcmp(argv[1], "send")) send_all(!strcmp(argv[2], "lowat"));
}
```

```bash
#!/bin/bash
# The network of office.sh, with a 10 Mbit/s WAN link that delays 10 ms each
# way and queues at most 100 packets at the office router. The laptop runs
# the sender of bulk.cpp twice, without and with TCP_NOTSENT_LOWAT. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash bulk.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem rate 10mbit delay 10ms limit 100
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec web ./bulk serve & server=$!
sleep 0.2
for mode in plain lowat; do
    echo "== ./bulk send $mode"
    ip netns exec laptop ./bulk send $mode
    sleep 0.5
done
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra bulk.cpp -o bulk
unshare --user --map-root-user --net --mount bash bulk.sh
# -> == ./bulk send plain
# ->    call  1 at     0 ms: took    0 ms, SO_SNDBUF   87040, unacked   65536, unsent   51056
# ->    call  2 at    33 ms: took   32 ms, SO_SNDBUF  174080, unacked  116592, unsent   87632
# ->    call  8 at   116 ms: took   34 ms, SO_SNDBUF  696320, unacked  422928, unsent  309984
# ->    call 32 at   960 ms: took    0 ms, SO_SNDBUF  992256, unacked  986536, unsent  822912
# ->    call 64 at  2526 ms: took    0 ms, SO_SNDBUF 1558016, unacked 1211424, unsent  953680
# ->    server: urgent message arrives 1003 ms after its send()
# ->    all data delivered at 3539 ms
# -> == ./bulk send lowat
# ->    call  1 at     0 ms: took    0 ms, SO_SNDBUF   87040, unacked   65536, unsent   51056
# ->    call  2 at    45 ms: took   45 ms, SO_SNDBUF  191488, unacked  113696, unsent   81840
# ->    call  8 at   209 ms: took    0 ms, SO_SNDBUF  722432, unacked  311432, unsent  192696
# ->    call 32 at  1560 ms: took  105 ms, SO_SNDBUF 1209856, unacked  268328, unsent   68504
# ->    call 64 at  3221 ms: took  103 ms, SO_SNDBUF 1810432, unacked  380272, unsent   80536
# ->    server: urgent message arrives 323 ms after its send()
# ->    all data delivered at 3554 ms
```

</details>

Lần chạy đầu cho thấy `send()` của TCP chỉ là chép dữ liệu:

- **Lời gọi đầu trả về ngay**, dù mới có 14 480 byte rời máy: 65 536 byte chưa ACK, trong đó 51 056 byte chưa gửi. Đó đúng là 10 segment của cửa sổ tắc nghẽn ban đầu.
- **Lời gọi chỉ chờ khi bộ đệm đầy.** Lời gọi 2 và 8 chờ hơn 30 ms, lời gọi 32 và 64 trả về ngay vì lúc đó bộ đệm vừa được nới.
- **Ứng dụng xong trước dữ liệu 1 s.** Lời gọi cuối trả về ở giây 2.5, khi 953 680 byte còn chưa gửi. Bên kia nhận đủ dữ liệu ở giây 3.5.

> Đếm số byte đã `send()` không cho biết bên kia nhận được bao nhiêu. Muốn biết thì ứng dụng ở bên kia phải trả lời. Trên máy gửi, `SIOCOUTQ` và `SIOCOUTQNSD` cho biết bao nhiêu byte còn nằm trong kernel.

## 3. Bộ đệm gửi

`setsockopt(SO_SNDBUF, n)` đặt bộ đệm thành `2n`, chặn ở `net.core.wmem_max` ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1226-L1243)). Phần nhân đôi là chỗ cho overhead của skb ([sk_buff.md](../../foundation/buffer/sk_buff/sk_buff.md) mục 6). Ngoài chuyện đó, TCP và UDP khác nhau ở cả cỡ bộ đệm lẫn thứ được tính vào nó:

<div align="center">

| Đặc điểm | TCP | UDP |
|:---|:---|:---|
| Cỡ ban đầu | 87 040 byte sau bắt tay, tức 2 × 10 segment, mỗi segment tính 4352 byte | `net.core.wmem_default`, 212 992 byte |
| Tự lớn lên | Theo cửa sổ tắc nghẽn, tới `tcp_wmem[2]` là 4 MiB | Không |
| Được tính | Truesize của skb trong hàng đợi ghi, cả chưa gửi lẫn chưa ACK | Truesize của skb chưa được giải phóng, tức chưa rời card mạng |
| Socket blocking được đánh thức khi | Chỗ trống ít nhất bằng nửa phần đang dùng | Bộ đệm còn dưới một nửa `SO_SNDBUF` |

</div>

Bộ đệm gửi của TCP lớn theo cửa sổ tắc nghẽn: gấp đôi số segment trong cửa sổ, nhân với bộ nhớ một segment chiếm ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L415-L445)). Lab ở mục 2 thấy nó tăng từ 87 040 lên 1 558 016 byte. Ứng dụng tự đặt `SO_SNDBUF` thì kernel không nới nữa ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5589-L5590)), như với `SO_RCVBUF` ở [flow-control.md](../../transport/tcp/flow-control/flow-control.md) mục 2.

Hai ngưỡng đánh thức đều cố ý để trễ. TCP đánh thức khi chỗ trống ít nhất bằng nửa phần đang dùng, tức khi bộ đệm xuống dưới khoảng 2/3 ([stream.c](https://github.com/torvalds/linux/blob/v6.8/net/core/stream.c#L30-L47), [sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L1012-L1020)). UDP đánh thức khi bộ đệm còn dưới một nửa ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2581-L2584), [sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3374-L3391)). Nhờ vậy ứng dụng thức dậy với đủ chỗ để làm việc đáng kể, thay vì thức dậy cho từng packet. `poll()` báo `POLLOUT` theo đúng các ngưỡng đó ([poll.md](../poll/poll.md)).

Với UDP, mỗi skb được tính vào bộ đệm cho tới khi nó được giải phóng, trên card mạng thật là lúc driver gửi xong ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2753-L2794)). Lab dưới đây làm card mạng của laptop chậm lại bằng một hàng đợi netem chỉ cho 4 packet đi mỗi 20 ms. Lab dùng `slot` chứ không dùng `rate` hay `delay`. Netem có `rate` hay `delay` thì gỡ skb khỏi socket ngay khi xếp vào hàng đợi ([sch_netem.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_netem.c#L476-L480)), và bộ đệm gửi không bao giờ đầy. Laptop gửi 300 datagram 100 byte từ một socket blocking, rồi từ một socket non-blocking. Chương trình `udps` cũng được dùng ở mục 5 và 6. Lab dùng lại `office.sh` ở mục 2.

<details>
<summary>Code</summary>

```cpp
// The sending side of the labs in this note, plus a receiver. Datagrams carry
// 100 bytes unless said otherwise.
//   "cost DEST COUNT": the time per datagram of sendto() on an unconnected
//     socket and of send() on a connected one, three runs each.
//   "cork DEST": one datagram built from three send() calls, first with
//     MSG_MORE, then with UDP_CORK.
//   "fill DEST COUNT block|nonblock": COUNT datagrams as fast as the socket
//     takes them, with the bytes in the send buffer when it first is full.
//   "flood DEST COUNT plain|recverr": COUNT datagrams, counting failed sends.
//   "recv": print every datagram that arrives on port 9 until 1 s of silence.
//   g++ -std=c++17 -O2 -Wall -Wextra udps.cpp -o udps
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/sockios.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static double ns_per_datagram(bool connected, const sockaddr_in& to, int count) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (connected) connect(fd, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    char data[100] = {};
    auto start = Clock::now();
    for (int i = 0; i < count; i++) {
        if (connected)
            send(fd, data, sizeof data, 0);
        else
            sendto(fd, data, sizeof data, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    }
    double ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count() / count;
    close(fd);
    return ns;
}

static void cost(const sockaddr_in& to, int count) {
    std::vector<double> plain, connected;
    for (int run = 0; run < 3; run++) {
        plain.push_back(ns_per_datagram(false, to, count));
        connected.push_back(ns_per_datagram(true, to, count));
    }
    for (auto* v : {&plain, &connected}) std::sort(v->begin(), v->end());
    printf("   sendto(), unconnected socket: %4.0f %4.0f %4.0f ns per datagram\n", plain[0], plain[1], plain[2]);
    printf("   send(), connected socket:     %4.0f %4.0f %4.0f ns per datagram\n", connected[0], connected[1],
           connected[2]);
}

static void cork(const sockaddr_in& to) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    connect(fd, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    send(fd, "head-", 5, MSG_MORE);
    send(fd, "body-", 5, MSG_MORE);
    send(fd, "tail", 4, 0);
    int on = 1, off = 0;
    setsockopt(fd, IPPROTO_UDP, UDP_CORK, &on, sizeof on);
    send(fd, "one-", 4, 0);
    send(fd, "two-", 4, 0);
    send(fd, "three", 5, 0);
    setsockopt(fd, IPPROTO_UDP, UDP_CORK, &off, sizeof off);
}

static void fill(const sockaddr_in& to, int count, bool nonblock) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (nonblock) fcntl(fd, F_SETFL, O_NONBLOCK);
    char data[100] = {};
    int first = -1, full = 0, queued = 0;
    double waited = 0;
    for (int i = 0; i < count; i++) {
        int before = 0;
        ioctl(fd, SIOCOUTQ, &before);                    // bytes charged to the send buffer
        auto start = Clock::now();
        ssize_t n = sendto(fd, data, sizeof data, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
        double us = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        if (nonblock ? n < 0 && errno == EAGAIN : us > 200) {
            full++;
            if (first < 0) {
                first = i;
                queued = before;
                waited = us;
            }
        }
    }
    int sndbuf = 0;
    socklen_t len = sizeof sndbuf;
    getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, &len);
    if (nonblock)
        printf("   non-blocking, SO_SNDBUF %d: first EAGAIN at datagram %d, %d bytes queued; %d EAGAIN in all\n",
               sndbuf, first, queued, full);
    else
        printf("   blocking, SO_SNDBUF %d: first wait at datagram %d, %.1f ms, %d bytes queued; %d waits in all\n",
               sndbuf, first, waited / 1000, queued, full);
}

static void flood(const sockaddr_in& to, int count, bool recverr) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int one = 1;
    if (recverr) setsockopt(fd, IPPROTO_IP, IP_RECVERR, &one, sizeof one);
    char data[100] = {};
    int failed = 0, why = 0;
    for (int i = 0; i < count; i++)
        if (sendto(fd, data, sizeof data, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to) < 0) {
            failed++;
            why = errno;
        }
    printf("   %s socket: %d sendto(), %d failed%s%s\n", recverr ? "IP_RECVERR" : "plain", count, failed,
           failed ? " with " : "", failed ? strerrorname_np(why) : "");
}

static void receive() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in any = address("0.0.0.0", 9);
    bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof any);
    timeval tv{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char buf[2048];
    int count = 0;
    ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) >= 0) {
        count++;
        if (n < 32) printf("   received %zd bytes: \"%.*s\"\n", n, static_cast<int>(n), buf);
    }
    printf("   %d datagrams received\n", count);
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string what = argv[1];
    if (what == "recv") receive();
    if (argc < 3) return 0;
    sockaddr_in to = address(argv[2], 9);
    if (what == "cost" && argc == 4) cost(to, atoi(argv[3]));
    if (what == "cork") cork(to);
    if (what == "fill" && argc == 5) fill(to, atoi(argv[3]), !strcmp(argv[4], "nonblock"));
    if (what == "flood" && argc == 5) flood(to, atoi(argv[3]), !strcmp(argv[4], "recverr"));
}
```

```bash
#!/bin/bash
# The network of office.sh. The laptop's interface gets a netem queue that
# lets 4 packets out every 20 ms; with slots, and no rate or delay, netem
# keeps the packets charged to the socket that sent them. The laptop sends
# 300 datagrams from a blocking socket, then from a non-blocking one. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash sndbuf.sh
. ./office.sh
ip netns exec laptop ping -c 1 -W 1 192.168.1.1 > /dev/null   # resolve the router's MAC first
ip netns exec laptop tc qdisc add dev eth0 root netem slot 20ms 20ms packets 4
ip netns exec laptop ./udps fill 198.51.100.10 300 block
sleep 3
ip netns exec laptop ./udps fill 198.51.100.10 300 nonblock
echo "== nstat -a 'Udp*' on the laptop"
ip netns exec laptop nstat -a 'Udp*' | sed 's/^/   /; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra udps.cpp -o udps
unshare --user --map-root-user --net --mount bash sndbuf.sh
# ->    blocking, SO_SNDBUF 212992: first wait at datagram 238, 603.5 ms, 213248 bytes queued; 1 waits in all
# ->    non-blocking, SO_SNDBUF 212992: first EAGAIN at datagram 238, 213248 bytes queued; 62 EAGAIN in all
# -> == nstat -a 'Udp*' on the laptop
# ->    #kernel
# ->    UdpOutDatagrams                 538                0.0
# ->    UdpSndbufErrors                 62                 0.0
```

</details>

Cả hai socket đều đầy ở datagram 238, khi bộ đệm giữ 213 248 byte, tức 238 × 896. Số datagram vừa bộ đệm là phần nguyên của 212 992 / 896, cộng 1, vì kernel còn cấp skb khi bộ đệm chưa vượt `SO_SNDBUF`. Socket non-blocking nhận `EAGAIN` cho cả 62 datagram còn lại, và `UdpSndbufErrors` đếm đúng 62 ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1287-L1305)).

Socket blocking chỉ chờ một lần, nhưng chờ tới 603 ms. Bộ đệm phải xuống dưới 106 496 byte, tức chỉ còn 118 datagram, nghĩa là 120 packet phải đi đã. Với 4 packet mỗi 20 ms, việc đó mất 600 ms. Hình dưới vẽ bộ đệm ở ba thời điểm:

<p align="center">
  <img src="images/send_buffer.svg" alt="Ba thanh cùng tỉ lệ, mỗi vạch là một datagram 896 byte, cùng vạch dọc ở một nửa và toàn bộ SO_SNDBUF 212 992. Sau 238 datagram: bộ đệm giữ 213 248 byte, vượt SO_SNDBUF, sendto thứ 239 phải chờ. 603 ms sau: 120 packet đã rời qdisc, còn 105 728 byte, dưới một nửa, sendto được đánh thức. Gửi nốt 62 datagram: bộ đệm giữ 161 280 byte, không phải chờ thêm">
</p>

## 4. Dữ liệu chờ trong kernel

Ở lần chạy đầu của lab ở mục 2, tin khẩn tới web server 1003 ms sau `send()` của nó. Tin đó phải xếp sau 953 680 byte chưa gửi, và sau những packet đang chờ ở router. Ở 10 Mbit/s, riêng 953 680 byte đã mất 0.76 s. Bộ đệm gửi lớn giúp thông lượng, nhưng mọi byte trong đó là độ trễ của dữ liệu ghi sau.

`TCP_NOTSENT_LOWAT` giới hạn riêng phần chưa gửi. Khi phần chưa gửi vượt giới hạn, kernel coi bộ đệm là đầy ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L3297-L3304), [sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L1358-L1366)): `send()` chặn, và `poll()` không báo ghi được. Lần chạy thứ hai đặt 128 KiB:

- **Phần chưa gửi giữ quanh mức giới hạn**: 68 504 và 80 536 byte ở hai lời gọi cuối, thay vì 822 912 và 953 680 byte.
- **Tin khẩn tới sau 323 ms thay vì 1003 ms.** Phần còn lại là các packet đã rời laptop nhưng đang chờ ở router.
- **Thông lượng không đổi.** Bên kia nhận đủ 4 MiB ở giây 3.55, so với 3.54 của lần đầu, vì TCP vẫn có đủ dữ liệu để lấp đường truyền.

Mặc định sysctl `net.ipv4.tcp_notsent_lowat` không giới hạn gì ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L3419)). Server HTTP/2 cần nó nhất: nhiều luồng dùng chung một kết nối, và luồng ưu tiên cao phải xếp sau mọi byte đã ghi cho luồng khác. Cloudflare đặt 16 KiB cho việc này ([bài blog](https://blog.cloudflare.com/http-2-prioritization-with-nginx/)).

## 5. Datagram bị bỏ trên máy gửi

### 5.1. Qdisc đầy

Qdisc đầy thì bỏ packet mới và trả `NET_XMIT_DROP` ([sch_netem.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_netem.c#L529-L534)). `ip_send_skb` đổi mã đó thành `ENOBUFS` và tăng `IpOutDiscards` ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L1488-L1501)). Tới `udp_send_skb`, lỗi bị giấu: kernel tăng `UdpSndbufErrors` rồi báo thành công, trừ khi socket bật `IP_RECVERR` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L962-L974)). TCP thì không mất gì: segment bị qdisc bỏ vẫn nằm trong hàng đợi ghi, và TCP gửi lại nó.

Lab dưới đây dùng hàng đợi netem của mục 3 nhưng chỉ chứa 50 packet. Laptop gửi liền 1000 datagram, từ một socket thường rồi từ một socket có `IP_RECVERR`. Web server đếm số datagram tới. Lab dùng lại `office.sh` ở mục 2 và `udps` ở mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh. The laptop's interface gets the netem queue of
# sndbuf.sh, but with room for only 50 packets. The laptop sends 1000
# datagrams at once, from a plain socket and then from one with IP_RECVERR,
# and the web server counts what arrives. Needs no root:
#   unshare --user --map-root-user --net --mount bash qdisc.sh
. ./office.sh
ip netns exec laptop ping -c 1 -W 1 192.168.1.1 > /dev/null   # resolve the router's MAC first
ip netns exec laptop tc qdisc add dev eth0 root netem slot 20ms 20ms packets 4 limit 50
for mode in plain recverr; do
    ip netns exec web ./udps recv & server=$!
    sleep 0.2
    ip netns exec laptop ./udps flood 198.51.100.10 1000 $mode
    wait $server
done
echo "== nstat -a 'Udp*' 'IpOut*' on the laptop"
ip netns exec laptop nstat -a 'Udp*' 'IpOut*' | sed 's/^/   /; s/ *$//'
echo "== tc -s qdisc show dev eth0 on the laptop"
ip netns exec laptop tc -s qdisc show dev eth0 | sed 's/^/   /; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash qdisc.sh
# ->    plain socket: 1000 sendto(), 0 failed
# ->    50 datagrams received
# ->    IP_RECVERR socket: 1000 sendto(), 950 failed with ENOBUFS
# ->    50 datagrams received
# -> == nstat -a 'Udp*' 'IpOut*' on the laptop
# ->    #kernel
# ->    IpOutRequests                   2001               0.0
# ->    IpOutDiscards                   1900               0.0
# ->    IpOutTransmits                  2001               0.0
# ->    UdpOutDatagrams                 100                0.0
# ->    UdpSndbufErrors                 1900               0.0
# -> == tc -s qdisc show dev eth0 on the laptop
# ->    qdisc netem 8010: root refcnt 23 limit 50 slot 20ms 20ms packets 4
# ->     Sent 14200 bytes 100 pkt (dropped 1900, overlimits 0 requeues 0)
# ->     backlog 0b 0p requeues 0
```

</details>

Cả hai lần đều chỉ 50 datagram tới web server, nhưng ứng dụng thấy hai chuyện khác nhau:

- **Socket thường**: 1000 lần `sendto()` đều thành công. 950 datagram mất mà ứng dụng không hề biết.
- **Socket có `IP_RECVERR`**: 950 lần `sendto()` trả `ENOBUFS`, đúng những datagram bị bỏ. Option này còn đổi cách lỗi ICMP tới socket, như [error.md](../error/error.md) giải thích.
- **Bộ đếm khớp nhau**: `IpOutDiscards`, `UdpSndbufErrors` và số `dropped` của qdisc đều là 1900, tức 950 của mỗi lần. `UdpOutDatagrams` chỉ đếm 100 datagram thật sự vào được qdisc.

Capture trên máy gửi cũng không thấy datagram bị bỏ. Chương trình capture chỉ nhận bản sao của packet khi packet ra khỏi qdisc để tới driver ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L3542-L3543)).

### 5.2. Card mạng không có carrier

Qdisc có thể trả một mã thứ ba, `NET_XMIT_CN`. Mã này báo tắc nghẽn, nghĩa là packet có thể đã mất hoặc chưa, và `ip_send_skb` không coi nó là lỗi ([netdevice.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/netdevice.h#L113-L123)). Card mạng mất carrier, như khi rút cáp hay đầu kia của veth đã tắt, thì kernel thay qdisc của card bằng `noop_qdisc` ([sch_generic.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_generic.c#L1266-L1278)). Qdisc này bỏ mọi packet và trả đúng mã đó ([sch_generic.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_generic.c#L629-L634)).

Lab ở mục 6 gửi vào đúng một card như vậy, và cho thấy hệ quả: kernel đếm 12 triệu `UdpOutDatagrams`, còn card ghi 0 packet gửi và 0 packet bỏ. `UdpSndbufErrors` cũng không tăng. Không bộ đếm UDP nào cho biết cả 12 triệu datagram đã mất, kể cả khi bật `IP_RECVERR`.

> Muốn biết datagram có tới nơi hay không, chỉ có một cách: bên nhận trả lời. Mã lỗi và bộ đếm trên máy gửi chỉ phủ một phần những chỗ datagram có thể mất.

## 6. Chi phí mỗi lời gọi

Socket UDP đã `connect()` giữ sẵn route, nên `send()` không phải tra route cho mỗi datagram ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1202-L1203)). Lab dưới đây đo phần tiết kiệm đó. Laptop gửi 2 triệu datagram 100 byte theo hai cách, mỗi cách ba lần: `sendto()` trên socket chưa connect, và `send()` trên socket đã connect. Đích là một card veth mà đầu kia đã tắt, nên kernel bỏ mọi packet ngay trước card, và lab chỉ đo đường gửi (mục 5.2). Lab dùng lại `office.sh` ở mục 2 và `udps` ở mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The laptop sends 2 million datagrams of 100 bytes, three times each way of
# udps.cpp, into a veth whose other end is down: without a carrier the kernel
# drops every packet before the device, so only the send path is timed. A
# permanent neighbour entry saves ARP. Needs no root:
#   unshare --user --map-root-user --net --mount bash cost.sh
. ./office.sh
ip -n laptop link add sink type veth peer name sink-peer
ip -n laptop addr add 10.99.0.1/24 dev sink
ip -n laptop link set sink up
ip -n laptop neigh add 10.99.0.2 lladdr 02:00:00:00:99:02 dev sink nud permanent
ip netns exec laptop ./udps cost 10.99.0.2 2000000
echo "== ip -s link show sink, and nstat -a 'Udp*' on the laptop"
ip -n laptop -s link show sink | awk '/TX:/ { getline; print "   TX packets " $2 ", dropped " $4 }'
ip netns exec laptop nstat -a 'Udp*' | sed 's/^/   /; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cost.sh
# ->    sendto(), unconnected socket:  533  546  550 ns per datagram
# ->    send(), connected socket:      443  444  444 ns per datagram
# -> == ip -s link show sink, and nstat -a 'Udp*' on the laptop
# ->    TX packets 0, dropped 0
# ->    #kernel
# ->    UdpOutDatagrams                 12000000           0.0
```

</details>

Mỗi dòng in thời gian nhỏ nhất, ở giữa và lớn nhất của ba lần. Socket đã connect gửi một datagram mất 443 tới 444 ns, socket chưa connect mất 533 tới 550 ns. Phần chênh, khoảng 100 ns, là việc tra route và dựng thông tin luồng (flow) mà socket đã connect bỏ qua ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1205-L1231)). Ở một triệu datagram mỗi giây, đó là khoảng 10% thời gian của một CPU. Đường nhanh này mất khi lời gọi kèm địa chỉ, kể cả trên socket đã connect, hay kèm cmsg như `IP_PKTINFO` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1119-L1131)).

Ghép nhiều lần gọi thành một datagram thì dùng cork. Cờ `MSG_MORE` trên một lần gọi báo rằng còn dữ liệu tiếp theo. Option `UDP_CORK` giữ mọi lần gọi lại cho tới khi option được tắt ([udp(7)](https://man7.org/linux/man-pages/man7/udp.7.html)). Lab dưới đây ghép `head-`, `body-` và `tail` bằng `MSG_MORE`, rồi `one-`, `two-` và `three` bằng `UDP_CORK`, và web server in những gì nó nhận. Lab dùng lại `office.sh` ở mục 2 và `udps` ở mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh. The laptop builds two datagrams from three send()
# calls each, first with MSG_MORE, then with UDP_CORK, and the web server
# prints what arrives. Needs no root:
#   unshare --user --map-root-user --net --mount bash cork.sh
. ./office.sh
ip netns exec web ./udps recv & server=$!
sleep 0.2
ip netns exec laptop ./udps cork 198.51.100.10
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cork.sh
# ->    received 14 bytes: "head-body-tail"
# ->    received 13 bytes: "one-two-three"
# ->    2 datagrams received
```

</details>

Sáu lần `send()` thành hai datagram, 14 và 13 byte. Khi đang cork, `udp_sendmsg` nối dữ liệu vào hàng đợi ghi của socket thay vì dựng datagram ngay ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1254-L1285)).

> `UDP_CORK` không có timer. Dữ liệu đã nối nằm trên máy cho tới khi ứng dụng tắt option, khác `TCP_CORK`, vốn tự đẩy dữ liệu đi sau 200 ms ([nagle.md](../../transport/tcp/nagle/nagle.md) mục 4). Quên tắt `UDP_CORK` thì datagram không bao giờ đi.

Gửi nhiều datagram trong một lần gọi chỉ rẻ hơn rõ rệt với `UDP_SEGMENT`, khoảng mười lần, vì kernel dựng một skb lớn thay cho nhiều skb. `sendmmsg()` gần như không rẻ hơn, như [buffer.md](../../foundation/buffer/buffer.md) mục 5 đo. Với dữ liệu lớn trên TCP, `MSG_ZEROCOPY` bỏ luôn bước chép dữ liệu, đổi lại ứng dụng phải chờ thông báo trên hàng đợi lỗi rồi mới được dùng lại buffer ([msg_zerocopy](https://docs.kernel.org/networking/msg_zerocopy.html), [error.md](../error/error.md)).

## 7. Sai lầm thường gặp

1. **Coi `send()` trả về là bên kia đã nhận.** Nó chỉ nói dữ liệu đã vào kernel. Lab ở mục 2 xong `send()` trước khi dữ liệu tới nơi 1 s (mục 2).
2. **Đặt `SO_SNDBUF` cố định cho socket TCP.** Kernel thôi nới bộ đệm, và thông lượng bị giới hạn bởi con số đó chia cho RTT (mục 3).
3. **Ghi dữ liệu ưu tiên sau một khối lớn mà không giới hạn phần chưa gửi.** Dữ liệu ưu tiên chờ sau cả bộ đệm. Dùng `TCP_NOTSENT_LOWAT` (mục 4).
4. **Nghĩ `send()` bị chặn sẽ chạy tiếp ngay khi có chỗ cho một packet.** Kernel chỉ đánh thức khi bộ đệm đã trống đáng kể (mục 3).
5. **Coi `sendto()` UDP thành công là datagram đã rời máy.** Qdisc đầy hay card mất carrier đều bỏ datagram mà lời gọi vẫn thành công (mục 5).
6. **Tìm datagram bị qdisc bỏ bằng capture trên máy gửi.** Capture chỉ thấy packet đã ra khỏi qdisc. Xem `tc -s qdisc` và `IpOutDiscards` (mục 5.1).
7. **Thử bộ đệm gửi UDP bằng netem có `rate` hay `delay`.** Netem gỡ skb khỏi socket lúc xếp hàng, nên socket không bao giờ bị chặn (mục 3).
8. **Quên tắt `UDP_CORK`.** Dữ liệu nằm chờ mãi (mục 6).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Byte còn trong kernel của một socket TCP | `ioctl(fd, SIOCOUTQ)` chưa ACK, `ioctl(fd, SIOCOUTQNSD)` chưa gửi, hay `ss -ti` |
| Bộ đệm gửi TCP | 87 040 byte sau bắt tay, tự lớn tới `tcp_wmem[2]`, mặc định 4 MiB |
| Bộ đệm gửi UDP | `net.core.wmem_default`, 212 992 byte |
| `SO_SNDBUF` | Kernel nhân đôi giá trị, chặn ở `net.core.wmem_max`, và tắt autotuning của TCP |
| Giới hạn phần chưa gửi | `TCP_NOTSENT_LOWAT` trên socket, hay `net.ipv4.tcp_notsent_lowat` |
| Đánh thức socket bị chặn | TCP: chỗ trống ít nhất bằng nửa phần đang dùng. UDP: bộ đệm dưới một nửa |
| Biết datagram bị qdisc bỏ | `IP_RECVERR` để nhận `ENOBUFS`, `tc -s qdisc`, `nstat -az IpOutDiscards UdpSndbufErrors` |
| Đường gửi nhanh của UDP | `send()` trên socket đã connect, không cmsg: khoảng 100 ns ít hơn mỗi datagram |
| Ghép một datagram | `MSG_MORE`, hay bật rồi tắt `UDP_CORK` |

</div>

- `send()` chép dữ liệu vào kernel rồi trả về. Việc gửi thật xảy ra sau.
- Mọi byte nằm trong bộ đệm gửi là độ trễ của dữ liệu ghi sau nó.
- Datagram UDP bị bỏ trên máy gửi thường không để lại lỗi nào cho ứng dụng.

## 9. Nguồn tham khảo

- L. Eggert, G. Fairhurst, G. Shepherd, RFC 8085 (BCP 145), *UDP Usage Guidelines*, mục 3.1 về việc bên gửi tự điều khiển tốc độ. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8085)
- Cloudflare, *Optimizing HTTP/2 prioritization with BBR and tcp_notsent_lowat*, 2018. [blog.cloudflare.com](https://blog.cloudflare.com/http-2-prioritization-with-nginx/)
- Linux v6.8: [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/core/stream.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/stream.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c), [`include/net/sock.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h), [`net/sched/sch_netem.c`](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_netem.c), [`net/sched/sch_generic.c`](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_generic.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_wmem`, `tcp_notsent_lowat`), [MSG_ZEROCOPY](https://docs.kernel.org/networking/msg_zerocopy.html).
- Man page [send(2)](https://man7.org/linux/man-pages/man2/send.2.html) (`MSG_MORE`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_SNDBUF`), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_NOTSENT_LOWAT`, `SIOCOUTQ`, `SIOCOUTQNSD`), [udp(7)](https://man7.org/linux/man-pages/man7/udp.7.html) (`UDP_CORK`), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html).
