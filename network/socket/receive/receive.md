# Nhận qua socket (recv)

> Đọc sau [send.md](../send/send.md) mục 3 về bộ đệm gửi, [sk_buff.md](../../foundation/buffer/sk_buff/sk_buff.md) mục 6 về truesize, và [flow-control.md](../../transport/tcp/flow-control/flow-control.md) mục 2 về cửa sổ nhận của TCP. Note này nói về đường nhận ở lớp socket: `recv()` trả về gì trên TCP và UDP, bộ đệm nhận được tính và đặt cỡ ra sao, chuyện gì xảy ra khi ứng dụng đọc chậm, và dữ liệu bị bỏ để lại dấu vết ở đâu. Kernel giao datagram cho socket nào nằm ở [demux.md](../../transport/udp/demux/demux.md). Kernel kiểm checksum lúc ứng dụng đọc nằm ở [checksum.md](../../transport/udp/checksum/checksum.md) mục 4. Chờ socket đọc được nằm ở [poll.md](../poll/poll.md).
>
> Điều đáng ngạc nhiên nhất: một đợt 1000 datagram 100 byte chỉ có 238 datagram vào được socket, dù bộ đệm 212 992 byte đủ chứa 2129 lần 100 byte. Mỗi datagram bị tính 896 byte, và Wireshark vẫn thấy đủ cả 1000 datagram (mục 3.1). Với TCP thì ngược lại: không byte nào mất, nhưng một lần `recv()` có thể gộp ba lần `send()` của bên kia (mục 2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> `recv()` của TCP trả về những byte đang có, không giữ ranh giới của các lần `send()`. `recv()` của UDP trả về đúng một datagram, và cắt phần thừa nếu buffer nhỏ. Dữ liệu chờ đọc nằm trong hàng đợi nhận, tính theo bộ nhớ thật của skb chứ không theo số byte. Khi ứng dụng đọc chậm, TCP thu hẹp cửa sổ để bên gửi chậm lại, còn UDP bỏ datagram mới và chỉ để lại bộ đếm.

- **Là gì**: đường từ hàng đợi nhận của socket tới buffer của ứng dụng, cùng các quy tắc quyết định dữ liệu nào được vào hàng đợi.
- **Để làm gì**: để dữ liệu tới lúc ứng dụng đang bận vẫn được giữ lại, trong một giới hạn bộ nhớ cho mỗi socket.
- **Vì sao cần hiểu**: hai lỗi kinh điển nằm ở đây. Ứng dụng TCP đọc mà không tự tách message thì hỏng khi dữ liệu tới theo cách khác. Ứng dụng UDP gặp một đợt tải thì mất datagram mà không có lỗi nào.

## 2. Thứ recv() trả về

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Trên một kết nối TCP, laptop gửi 100 byte ba lần, chờ 100 ms, gửi 5000 byte rồi đóng. Tới port UDP của web server, laptop gửi ba datagram 100 byte, một datagram 5000 byte và một datagram rỗng. Web server đọc cả hai, và in từng lần `recv()` trả về gì.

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
// What one recv() returns on TCP and on UDP. "send" runs on the laptop: on a
// TCP connection to port 8080 it sends 100 bytes three times, waits 100 ms,
// sends 5000 bytes and closes; to UDP port 5000 it sends three datagrams of
// 100 bytes, one of 5000 bytes and an empty one. "serve" runs on the web
// server and reads both, printing what each call returns.
//   g++ -std=c++17 -O2 -Wall -Wextra reads.cpp -o reads
//   ./reads serve, then ./reads send
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

static void pause_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int bound(int type, int port) {
    int fd = socket(AF_INET, type, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    return fd;
}

static ssize_t show(const char* call, int fd, size_t len, int flags = 0) {   // one recvmsg(), and what it says
    static char buf[8192];
    iovec iov{buf, len};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    ssize_t n = recvmsg(fd, &msg, flags);
    printf("   %-34s returns %4zd%s\n", call, n, msg.msg_flags & MSG_TRUNC ? ", MSG_TRUNC in msg_flags" : "");
    return n;
}

static void serve() {
    int tcp = bound(SOCK_STREAM, 8080), udp = bound(SOCK_DGRAM, 5000), avail = 0;
    listen(tcp, 4);
    int c = accept(tcp, nullptr, nullptr);
    pause_ms(50);                                           // the three sends of 100 bytes are here
    ioctl(c, FIONREAD, &avail);
    printf("   TCP, FIONREAD at 50 ms: %d\n", avail);
    show("TCP, recv(4096)", c, 4096);
    pause_ms(200);                                          // the 5000 bytes are here too
    ioctl(c, FIONREAD, &avail);
    printf("   TCP, FIONREAD at 250 ms: %d\n", avail);
    while (show("TCP, recv(4096)", c, 4096) > 0) {}

    ioctl(udp, FIONREAD, &avail);
    printf("   UDP, FIONREAD: %d\n", avail);
    for (int i = 0; i < 3; i++) show("UDP, recv(4096)", udp, 4096);
    show("UDP, recv(1000, MSG_PEEK | MSG_TRUNC)", udp, 1000, MSG_PEEK | MSG_TRUNC);
    show("UDP, recv(1000)", udp, 1000);
    show("UDP, recv(4096)", udp, 4096);
}

static void send_all() {
    int tcp = socket(AF_INET, SOCK_STREAM, 0), udp = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in web = address("198.51.100.10", 8080), web_udp = address("198.51.100.10", 5000);
    connect(tcp, reinterpret_cast<sockaddr*>(&web), sizeof web);
    connect(udp, reinterpret_cast<sockaddr*>(&web_udp), sizeof web_udp);
    static char data[5000];
    memset(data, 'x', sizeof data);
    for (int i = 0; i < 3; i++) send(tcp, data, 100, 0);
    pause_ms(100);
    send(tcp, data, 5000, 0);
    close(tcp);
    for (int i = 0; i < 3; i++) send(udp, data, 100, 0);
    send(udp, data, 5000, 0);
    send(udp, data, 0, 0);
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "serve")) serve();
    if (!strcmp(argv[1], "send")) send_all();
}
```

```bash
#!/bin/bash
# The network of office.sh. The laptop sends the data of reads.cpp, and the
# web server prints what each recv() returns. Needs no root:
#   unshare --user --map-root-user --net --mount bash reads.sh
. ./office.sh
ip netns exec web ./reads serve & server=$!
sleep 0.2
ip netns exec laptop ./reads send
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra reads.cpp -o reads
unshare --user --map-root-user --net --mount bash reads.sh
# ->    TCP, FIONREAD at 50 ms: 300
# ->    TCP, recv(4096)                    returns  300
# ->    TCP, FIONREAD at 250 ms: 5000
# ->    TCP, recv(4096)                    returns 4096
# ->    TCP, recv(4096)                    returns  904
# ->    TCP, recv(4096)                    returns    0
# ->    UDP, FIONREAD: 100
# ->    UDP, recv(4096)                    returns  100
# ->    UDP, recv(4096)                    returns  100
# ->    UDP, recv(4096)                    returns  100
# ->    UDP, recv(1000, MSG_PEEK | MSG_TRUNC) returns 5000, MSG_TRUNC in msg_flags
# ->    UDP, recv(1000)                    returns 1000, MSG_TRUNC in msg_flags
# ->    UDP, recv(4096)                    returns    0
```

</details>

Hai giao thức trả về những thứ khác hẳn nhau:

<div align="center">

| Việc | TCP | UDP |
|:---|:---|:---|
| Một lần `recv()` trả về | Những byte đang có, tối đa bằng buffer: 300 byte từ ba lần `send()`, rồi 4096 và 904 byte từ một lần | Đúng một datagram |
| Buffer nhỏ hơn dữ liệu | Phần còn lại chờ lần đọc sau | Phần thừa mất, và `msg_flags` có `MSG_TRUNC` |
| `recv()` trả 0 | Bên kia đã đóng chiều gửi | Một datagram rỗng, socket vẫn dùng được |
| `FIONREAD` | Tổng số byte đọc được: 300, rồi 5000 | Cỡ của datagram đầu hàng đợi: 100 |

</div>

Mỗi dòng có một chỗ trong code. TCP chép đến khi hết dữ liệu hay đầy buffer, và chỉ chờ khi chưa có đủ `SO_RCVLOWAT` byte, mặc định 1 ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2606-L2611)). UDP chép một datagram, bật `MSG_TRUNC` khi buffer nhỏ hơn nó ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1809-L1814)), và trả độ dài thật nếu ứng dụng truyền cờ `MSG_TRUNC` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1878-L1879)). `FIONREAD` của TCP trả số byte chưa đọc ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L611-L618)), của UDP thì trả cỡ datagram đầu tiên ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1674-L1677)).

> TCP là một dòng byte. Ứng dụng phải tự tách message, bằng độ dài ghi ở đầu hay bằng ký tự phân cách, và phải gọi `recv()` lặp lại tới khi đủ. `MSG_WAITALL` bắt `recv()` chờ đủ số byte của buffer, trừ khi kết nối đóng hay có signal.

Với UDP, cách đọc đúng là dùng buffer đủ cho datagram lớn nhất, hay hỏi cỡ thật trước bằng `recv(..., MSG_PEEK | MSG_TRUNC)` như dòng thứ năm của phần UDP trong lab.

## 3. Bộ đệm nhận

### 3.1. Một đợt 1000 datagram

Lab dưới đây cho laptop gửi liền 1000 datagram 100 byte tới web server, trong lúc chương trình trên web server chưa đọc gì. Tình huống này giống một server log hay DNS gặp một đợt request dồn dập đúng lúc nó đang bận. Chương trình in `ss` và bộ đếm UDP trước khi đọc, rồi đọc hết hàng đợi. Sau đó lab lặp lại với datagram 3000 byte, với vài cỡ `SO_RCVBUF`, và cuối cùng đọc sysctl `net.core.rmem_max` trong namespace của web server. Chương trình capture ghi lại mọi frame tới card mạng của web server. Lab dùng lại `office.sh` ở mục 2.

<details>
<summary>Code</summary>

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
// How many datagrams a receive buffer holds. "server" binds port 7000 on the
// web server, asks for SO_RCVBUF if given one, and reads nothing until it gets
// SIGUSR1. It then reads every queued datagram and prints one line: the
// datagram size, the buffer, how many datagrams were queued, the memory each
// one was charged and how many were dropped. "detail" does the same with the
// default buffer, then also prints FIONREAD, the charged memory and Recv-Q
// just before and after the charged memory first falls while reading, and
// the drop counts that SO_RXQ_OVFL delivers. "send" sends COUNT datagrams of
// SIZE bytes as fast as it can, "one" sends one datagram.
//   g++ -std=c++17 -O2 -Wall -Wextra queue.cpp -o queue
//   ./queue server [RCVBUF] or ./queue detail, then ./queue send COUNT SIZE and ./queue one
#include <arpa/inet.h>
#include <linux/sock_diag.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static uint32_t meminfo(int fd, int which) {
    uint32_t mem[SK_MEMINFO_VARS] = {};
    socklen_t len = sizeof mem;
    getsockopt(fd, SOL_SOCKET, SO_MEMINFO, mem, &len);   // the numbers ss -m prints as skmem
    return mem[which];
}

static unsigned long recv_q() {                          // rx_queue of 198.51.100.10:7000 in /proc/net/udp, as ss shows
    FILE* f = fopen("/proc/net/udp", "r");
    char line[256], local[64];
    unsigned long tx = 0, rx = 0, found = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%*s %63s %*s %*s %lx:%lx", local, &tx, &rx) == 3 && !strcmp(local, "0A6433C6:1B58"))
            found = rx;
    fclose(f);
    return found;
}

static ssize_t receive(int fd, int flags, uint32_t* dropped) {
    static char data[65536];
    char control[64];
    iovec iov{data, sizeof data};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t n = recvmsg(fd, &msg, flags);
    *dropped = 0;                                        // the kernel adds no cmsg while the count is 0
    for (cmsghdr* c = CMSG_FIRSTHDR(&msg); n >= 0 && c; c = CMSG_NXTHDR(&msg, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SO_RXQ_OVFL)
            memcpy(dropped, CMSG_DATA(c), sizeof *dropped);
    return n;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(7000);
    inet_pton(AF_INET, "198.51.100.10", &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);

    if (!strcmp(argv[1], "send") && argc == 4) {
        int count = atoi(argv[2]), size = atoi(argv[3]);
        static char data[65507];
        for (int i = 0; i < count; i++)
            sendto(fd, data, size, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        return 0;
    }
    if (!strcmp(argv[1], "one")) {
        sendto(fd, "x", 1, 0, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        return 0;
    }

    bool detail = !strcmp(argv[1], "detail");
    sigset_t usr1;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    sigprocmask(SIG_BLOCK, &usr1, nullptr);
    int one = 1, got = 0, want = -1;
    socklen_t len = sizeof got;
    char asked[80] = "";
    if (argc > 2 && !detail) {
        want = atoi(argv[2]);
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &want, sizeof want);
        snprintf(asked, sizeof asked, "asked %7d, ", want);
    }
    getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &got, &len);
    setsockopt(fd, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof one);   // drop count with every datagram
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);

    int signal;
    sigwait(&usr1, &signal);
    uint32_t charged = meminfo(fd, SK_MEMINFO_RMEM_ALLOC), drops = meminfo(fd, SK_MEMINFO_DROPS);
    int first = 0;
    ioctl(fd, FIONREAD, &first);
    int queued = 0, falls = 0;
    uint32_t dropped = 0, before = charged, after = 0;
    unsigned long queue_before = 0, queue_after = 0, queue = 0;
    ssize_t size = 0, n;
    while ((n = receive(fd, MSG_DONTWAIT, &dropped)) >= 0) {
        size = n;
        queued++;
        uint32_t now = meminfo(fd, SK_MEMINFO_RMEM_ALLOC);
        unsigned long q = detail ? recv_q() : 0;
        if (!falls && now < before) {
            falls = queued;
            after = now;
            queue_before = queue;
            queue_after = q;
        }
        queue = q;
    }
    printf("   size %4zd, %sSO_RCVBUF %6d: %3d queued, %4u bytes each, %3u dropped", size, asked, got, queued,
           queued ? charged / queued : 0, drops);
    if (want > got / 2 && setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &want, sizeof want) < 0)
        printf("; SO_RCVBUFFORCE: %s", strerror(errno));   // the request was cut down
    printf("\n");
    if (!detail) return 0;
    printf("   FIONREAD before reading: %d\n", first);
    printf("   after %d reads: charged %u, Recv-Q %lu\n", falls - 1, before, queue_before);
    printf("   after %d reads: charged %u, Recv-Q %lu\n", falls, after, queue_after);
    printf("   SO_RXQ_OVFL with the last queued datagram: %u\n", dropped);
    timeval tv{2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (receive(fd, 0, &dropped) >= 0) printf("   SO_RXQ_OVFL with the next datagram: %u\n", dropped);
}
```

```bash
#!/bin/bash
# The network of office.sh. The laptop sends bursts of 1000 datagrams to a
# socket on the web server that reads nothing until the burst is over, as
# queue.cpp says. First 100-byte datagrams in detail, saved at the web server
# in burst.pcap, then 3000-byte datagrams, which travel as three fragments,
# then 100-byte datagrams with four sizes asked through SO_RCVBUF, and
# 1472-byte datagrams with the largest one. Last, the web server reads the
# sysctl that caps SO_RCVBUF. Needs no root:
#   unshare --user --map-root-user --net --mount bash burst.sh
. ./office.sh
burst() {                                     # burst SIZE MODE [RCVBUF]
    ip netns exec web ./queue $2 ${3:-} & server=$!
    sleep 0.2
    ip netns exec laptop ./queue send 1000 $1
    sleep 0.1
    if [ $2 = detail ]; then
        echo "== ss -uamn 'sport = :7000' and nstat -a 'Udp*' on the web server, before reading"
        ip netns exec web ss -uamn 'sport = :7000' | expand | sed 's/^/   /; s/ *$//'
        ip netns exec web nstat -a 'Udp*' | expand | sed 's/^/   /; s/ *$//'
        echo "== reading"
    fi
    kill -USR1 $server
    sleep 0.2
    ip netns exec laptop ./queue one
    wait $server
}
./capture web:eth0 1000 burst.pcap & capture=$!
sleep 0.2
burst 100 detail
wait $capture
echo "== nstat -a 'Udp*' on the web server, after reading"
ip netns exec web nstat -a 'Udp*' | expand | sed 's/^/   /; s/ *$//'
echo "== 3000-byte datagrams"
burst 3000 server
echo "== 100-byte datagrams, SO_RCVBUF asked"
for rcvbuf in 0 4096 65536 4194304; do burst 100 server $rcvbuf; done
echo "== 1472-byte datagrams, SO_RCVBUF asked"
burst 1472 server 4194304
echo "== sysctl net.core.rmem_max on the web server"
ip netns exec web sysctl net.core.rmem_max 2>&1 | sed 's/^/   /'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra queue.cpp -o queue
unshare --user --map-root-user --net --mount bash burst.sh
# -> == ss -uamn 'sport = :7000' and nstat -a 'Udp*' on the web server, before reading
# ->    State  Recv-Q Send-Q Local Address:Port Peer Address:PortProcess
# ->    UNCONN 213248 0      198.51.100.10:7000      0.0.0.0:*
# ->             skmem:(r213248,rb212992,t0,tb212992,f3840,w0,o0,bl0,d762)
# ->    #kernel
# ->    UdpInErrors                     762                0.0
# ->    UdpRcvbufErrors                 762                0.0
# -> == reading
# ->    size  100, SO_RCVBUF 212992: 238 queued,  896 bytes each, 762 dropped
# ->    FIONREAD before reading: 100
# ->    after 59 reads: charged 213248, Recv-Q 160384
# ->    after 60 reads: charged 159488, Recv-Q 159488
# ->    SO_RXQ_OVFL with the last queued datagram: 0
# ->    SO_RXQ_OVFL with the next datagram: 762
# -> == nstat -a 'Udp*' on the web server, after reading
# ->    #kernel
# ->    UdpInDatagrams                  239                0.0
# ->    UdpInErrors                     762                0.0
# ->    UdpRcvbufErrors                 762                0.0
# -> == 3000-byte datagrams
# ->    size 3000, SO_RCVBUF 212992:  39 queued, 5504 bytes each, 961 dropped
# -> == 100-byte datagrams, SO_RCVBUF asked
# ->    size  100, asked       0, SO_RCVBUF   2304:   3 queued,  896 bytes each, 997 dropped
# ->    size  100, asked    4096, SO_RCVBUF   8192:  10 queued,  896 bytes each, 990 dropped
# ->    size  100, asked   65536, SO_RCVBUF 131072: 147 queued,  896 bytes each, 853 dropped
# ->    size  100, asked 4194304, SO_RCVBUF 425984: 476 queued,  896 bytes each, 524 dropped; SO_RCVBUFFORCE: Operation not permitted
# -> == 1472-byte datagrams, SO_RCVBUF asked
# ->    size 1472, asked 4194304, SO_RCVBUF 425984: 185 queued, 2304 bytes each, 815 dropped; SO_RCVBUFFORCE: Operation not permitted
# -> == sysctl net.core.rmem_max on the web server
# ->    sysctl: cannot stat /proc/sys/net/core/rmem_max: No such file or directory
```

</details>

Hàng đợi giữ 238 datagram và bỏ 762. Mỗi datagram 100 byte bị tính 896 byte, đúng con số của [sk_buff.md](../../foundation/buffer/sk_buff/sk_buff.md) mục 6: bộ đệm đếm truesize, tức bộ nhớ thật của skb, không đếm byte dữ liệu. Ba điều còn lại:

- **Datagram 3000 byte bị tính 5504 byte.** Nó đi thành ba fragment ([packet.md](../../foundation/packet/packet.md) mục 5), và web server ghép lại thành một skb mang hai skb kia theo. Truesize của skb ghép là tổng của ba fragment ([inet_fragment.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_fragment.c#L556-L558)): 2304 + 2304 + 896.
- **Capture thấy đủ cả đợt.** `burst.pcap` có 1001 datagram tới port 7000, gồm datagram gửi thêm ở cuối. Chương trình capture nhận bản sao của frame ngay khi card mạng đưa nó lên, trước tầng IP và socket ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L5376-L5386)). Thấy datagram trong Wireshark không có nghĩa là ứng dụng nhận được nó.
- **`UdpInDatagrams` chưa có trước khi đọc.** Kernel đếm datagram lúc ứng dụng đọc, không phải lúc nó tới (mục 4.3).

### 3.2. Quy tắc nhận hay bỏ

`__udp_enqueue_schedule_skb` quyết định mỗi datagram được vào hàng đợi hay bị bỏ ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1492-L1557)). Nó làm năm bước theo thứ tự:

1. Bộ nhớ hàng đợi đang giữ đã vượt `SO_RCVBUF` thì bỏ ngay ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1499-L1504)). Con số này là `sk_rmem_alloc`, cột `r` trong `skmem` của `ss -m`.
2. Vượt một nửa `SO_RCVBUF` thì kernel gọi `skb_condense()` để thu nhỏ skb nếu được, và lấy thêm một busylock để các CPU cùng nhận xếp hàng ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1506-L1516)).
3. Cộng truesize vào `sk_rmem_alloc`. Kết quả vượt `SO_RCVBUF` cộng chính truesize đó thì bỏ ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1520-L1525)). Bước này bắt trường hợp nhiều CPU cùng qua bước 1 một lúc.
4. Xin bộ nhớ trong hạn mức chung của mọi socket UDP, `net.ipv4.udp_mem`. Hết hạn mức thì bỏ và tăng `UdpMemErrors` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1527-L1532)).
5. Ghi vào skb số datagram socket đã bỏ cho tới lúc đó, xếp skb vào cuối hàng đợi, và đánh thức ứng dụng đang chờ ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1539-L1545)).

Bước 1 so bộ nhớ trước khi cộng datagram mới, nên datagram cuối cùng được nhận có thể đẩy hàng đợi vượt `SO_RCVBUF`. Datagram thứ 238 của lab tới khi hàng đợi giữ 237 × 896 = 212 352 byte, chưa vượt 212 992, nên được nhận. Nó đưa con số lên 213 248, và mọi datagram sau đó bị bỏ. Số datagram một hàng đợi rỗng nhận được là:

$$
N = \left\lfloor \frac{\text{rcvbuf}}{\text{truesize}} \right\rfloor + 1
$$

Công thức khớp mọi lần chạy của lab:

<div align="center">

| Datagram | `SO_RCVBUF` | truesize | Công thức | Đo được |
|:---|---:|---:|---:|---:|
| 100 B | 2 304 | 896 | 3 | 3 |
| 100 B | 8 192 | 896 | 10 | 10 |
| 100 B | 131 072 | 896 | 147 | 147 |
| 100 B | 212 992 | 896 | 238 | 238 |
| 100 B | 425 984 | 896 | 476 | 476 |
| 1472 B | 425 984 | 2 304 | 185 | 185 |
| 3000 B, ba fragment | 212 992 | 5 504 | 39 | 39 |

</div>

TCP dùng cùng giới hạn `sk_rmem_alloc` so với `SO_RCVBUF`, nhưng hiếm khi chạm tới nó: cửa sổ nhận mà TCP quảng cáo đã chặn bên gửi trước khi hàng đợi đầy (mục 4.1).

### 3.3. Cỡ bộ đệm

Ứng dụng đổi `SO_RCVBUF` bằng `setsockopt()`, nhưng kernel không làm đúng con số được yêu cầu. Bảng dưới là phần cuối của lab ở mục 3.1:

<div align="center">

| Yêu cầu | `getsockopt` trả về | Vì sao |
|:---|---:|:---|
| Không đặt | 212 992 | Giá trị của `net.core.rmem_default` |
| 0 | 2 304 | Mức nhỏ nhất, `SOCK_MIN_RCVBUF` |
| 4 096 | 8 192 | Kernel nhân đôi |
| 65 536 | 131 072 | Kernel nhân đôi |
| 4 194 304 | 425 984 | Bị chặn ở `net.core.rmem_max`, 212 992, rồi mới nhân đôi |

</div>

Mỗi dòng đến từ một quy tắc trong `sock.c`:

- **Nhân đôi.** Kernel đặt `2n` để chừa chỗ cho phần overhead của skb, và trả lại chính `2n` cho `getsockopt` ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L957-L976)).
- **Chặn im lặng.** Giá trị lớn hơn `rmem_max` bị cắt xuống mà không báo lỗi ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1258-L1265)).
- **Mức nhỏ nhất 2304.** `SOCK_MIN_RCVBUF` là 2048 cộng 256 byte của `struct sk_buff` ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2534-L2537)). Man page socket(7) vẫn ghi mức nhỏ nhất là 256, con số của kernel cũ.
- **Mặc định 212 992.** Đó là 256 × `SKB_TRUESIZE(256)` = 256 × 832: kernel định cỡ bộ đệm cho 256 packet, mỗi packet 256 byte ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2901-L2909), [sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L282-L285)). Một skb thật tốn 896 byte, nên chỉ vừa 238 datagram.
- **`SO_RCVBUFFORCE` cần quyền thật.** Option này bỏ qua `rmem_max`, nhưng đòi `CAP_NET_ADMIN` trong user namespace gốc ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1079-L1083)). Root trong user namespace của lab không đủ, nên lab nhận `Operation not permitted`.
- **`rmem_max` là của cả máy.** `rmem_max` và `rmem_default` chỉ có trong namespace gốc ([sysctl_net_core.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sysctl_net_core.c#L386-L409), [L750](https://github.com/torvalds/linux/blob/v6.8/net/core/sysctl_net_core.c#L750)). Container có network namespace riêng cũng vậy, nên phải tăng giá trị trên host.

Socket TCP khác ở hai chỗ. Nó bắt đầu từ `tcp_rmem[1]`, 131 072 byte, và tự nới tới `tcp_rmem[2]`, 6 MiB, khi ứng dụng đọc kịp. Đặt `SO_RCVBUF` thì cơ chế tự nới đó tắt, như [flow-control.md](../../transport/tcp/flow-control/flow-control.md) mục 2 đo.

> Kernel cắt `SO_RCVBUF` mà không báo, nên ứng dụng cần bộ đệm lớn phải đọc lại bằng `getsockopt` để biết mình được bao nhiêu.

Hai server mã nguồn mở làm đúng như vậy, theo hai cách khác nhau:

- **Unbound**, DNS resolver, có option `so-rcvbuf`. Tài liệu của nó khuyên đặt `4m` trên server bận để chịu được những đợt query ngắn, và nhắc xem bộ đếm trong `netstat -su` ([unbound.conf.5.in](https://github.com/NLnetLabs/unbound/blob/release-1.19.0/doc/unbound.conf.5.in#L305-L314)). Unbound thử `SO_RCVBUFFORCE` trước, vì khi chạy bằng root nó vượt được `rmem_max`. Bị từ chối với `EPERM` thì nó dùng `SO_RCVBUF`, đọc lại, và ghi cảnh báo nếu được ít hơn một nửa con số đã xin ([listen_dnsport.c](https://github.com/NLnetLabs/unbound/blob/release-1.19.0/services/listen_dnsport.c#L367-L409)).
- **quic-go**, thư viện QUIC và HTTP/3 cho Go, muốn bộ đệm 7 MiB ([params.go](https://github.com/quic-go/quic-go/blob/v0.48.2/internal/protocol/params.go#L5-L6)). Nó gọi `SO_RCVBUF`, đọc lại, thử `SO_RCVBUFFORCE` nếu chưa đủ, rồi báo lỗi kèm số đo ([sys_conn_buffers.go](https://github.com/quic-go/quic-go/blob/v0.48.2/sys_conn_buffers.go#L38-L67)). Chạy không có `CAP_NET_ADMIN` trên một máy để sysctl mặc định, lỗi đó là `was: 208 kiB, wanted: 7168 kiB, got: 416 kiB`, tức đúng 212 992 và 425 984 của lab. Wiki của quic-go khuyên `sysctl -w net.core.rmem_max=7500000` ([UDP Buffer Sizes](https://github.com/quic-go/quic-go/wiki/UDP-Buffer-Sizes)).

## 4. Khi ứng dụng đọc chậm

### 4.1. TCP thu hẹp cửa sổ

TCP báo chỗ trống của bộ đệm nhận cho bên gửi trong mỗi ACK, dưới dạng cửa sổ nhận. Ứng dụng đọc chậm thì cửa sổ nhỏ dần rồi về 0, và `send()` của bên kia bị chặn, như [flow-control.md](../../transport/tcp/flow-control/flow-control.md) mục 3 đo. Dữ liệu không mất: bên gửi giữ nó trong bộ đệm gửi ([send.md](../send/send.md) mục 2).

Kernel chỉ bỏ segment khi bộ nhớ nhận vẫn vượt `SO_RCVBUF` sau khi đã thu gọn hàng đợi, thường vì bên gửi gửi quá cửa sổ hay máy thiếu bộ nhớ. Segment bị bỏ thì tăng `TCPRcvQDrop`, và kernel trả ACK với cửa sổ 0 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4907-L4922), [L5185-L5195](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L5185-L5195)). Bên gửi sẽ gửi lại segment đó, nên ứng dụng vẫn nhận đủ.

### 4.2. UDP trả bộ nhớ theo đợt

Hàng đợi nhận của UDP thật ra là hai hàng đợi. Softirq thêm datagram vào cuối `sk_receive_queue`, còn ứng dụng đọc từ `reader_queue`. Khi `reader_queue` rỗng, `recvmsg()` chuyển cả `sk_receive_queue` sang trong một lần giữ lock ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1723-L1735)). Nhờ vậy ứng dụng tranh lock với softirq một lần cho cả loạt datagram.

Bộ nhớ của datagram đã đọc cũng được trả theo loạt. `udp_rmem_release` cộng truesize của từng datagram đã đọc vào biến `forward_deficit` của socket, và chỉ trừ vào `sk_rmem_alloc` khi biến này đạt một phần tư `SO_RCVBUF`, hay khi `reader_queue` đã rỗng ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1394-L1435)). Với bộ đệm 212 992 byte, ngưỡng là 53 248 byte. 59 datagram đã đọc mới là 52 864 byte, còn 60 datagram là 53 760 byte, nên lab ở mục 3.1 thấy bộ nhớ giảm lần đầu ở lần đọc thứ 60. Hình dưới vẽ hàng đợi ở ba thời điểm đó:

<p align="center">
  <img src="images/receive_queue.svg" alt="Ba thanh cùng tỉ lệ, mỗi vạch là một datagram 896 byte, cùng ba vạch dọc ở một phần tư, một nửa và toàn bộ SO_RCVBUF 212 992. Sau đợt 1000 datagram: 238 vạch, bộ nhớ bị tính 213 248, Recv-Q 213 248, vượt SO_RCVBUF nên datagram mới bị bỏ. Đã đọc 59 datagram: 59 vạch xám đã đọc nhưng kernel chưa trả, bộ nhớ bị tính vẫn là 213 248, Recv-Q 160 384, datagram mới vẫn bị bỏ. Đọc datagram thứ 60: kernel trả 60 nhân 896 bằng 53 760 byte, còn 159 488, dưới SO_RCVBUF nên datagram mới được nhận">
</p>

Hai hệ quả:

- **Hàng đợi vừa đầy cần ứng dụng đọc khoảng một phần tư bộ đệm rồi mới nhận lại.** Bước 1 ở mục 3.2 so `sk_rmem_alloc`, mà con số này chưa giảm. Trong lúc ứng dụng đọc 59 datagram đầu, mọi datagram mới tới vẫn bị bỏ.
- **Recv-Q và `skmem` r lệch nhau tới một phần tư bộ đệm.** Recv-Q của `ss` trừ đi phần chưa trả ([udp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h#L243-L246)), còn `r` trong `skmem` là con số kernel dùng để quyết định nhận hay bỏ.

### 4.3. Dấu vết của datagram bị bỏ

Kernel ghi mỗi datagram bị bỏ ở nhiều nơi, nhưng mỗi nơi trả lời một câu hỏi khác ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2025-L2059)):

<div align="center">

| Nơi xem | Đếm gì | Trong lab ở mục 3.1 |
|:---|:---|---:|
| `UdpRcvbufErrors`, cùng `UdpInErrors` | Datagram bị bỏ vì hàng đợi đầy, ở bước 1 và 3 | 762 |
| `UdpMemErrors`, cùng `UdpInErrors` | Datagram bị bỏ vì hết `udp_mem`, ở bước 4 | 0 |
| `d` trong `skmem` của `ss -m` | Mọi datagram socket này bỏ, kể cả vì checksum sai | 762 |
| `SO_RXQ_OVFL` | Số datagram socket đã bỏ, gửi kèm datagram đọc được | 0, rồi 762 |
| `UdpInDatagrams` | Datagram ứng dụng đã đọc | 0, rồi 239 |

</div>

Ba dòng cuối cần đọc kỹ:

- **`SO_RXQ_OVFL` báo trễ.** Kernel ghi số đếm vào skb lúc datagram vào hàng đợi ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2638-L2643)). 238 datagram trong hàng đợi đều vào trước các lần bỏ, nên mang số 0. Ứng dụng chỉ biết 762 datagram đã mất khi đọc datagram đầu tiên tới sau đó.
- **`UdpInDatagrams` đếm lúc đọc** ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1852-L1854)). Trước khi đọc, `nstat` không in dòng đó. Sau khi đọc là 239, gồm cả datagram gửi thêm.
- **Datagram chưa đọc khi socket đóng không vào bộ đếm nào.** Kernel giải phóng chúng mà không tăng gì ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1560-L1573)). So `UdpInDatagrams` của bên nhận với số datagram bên gửi đã gửi vì vậy không ra số datagram bị mất.

## 5. Sai lầm thường gặp

1. **Coi một lần `recv()` của TCP là một message.** Một lần đọc có thể gộp nhiều lần `send()` hay chỉ chứa một phần của một lần (mục 2).
2. **Đọc datagram UDP bằng buffer nhỏ.** Phần thừa mất và chỉ còn cờ `MSG_TRUNC` (mục 2).
3. **Coi `recv()` trả 0 trên socket UDP là bên kia đã đóng.** Đó là một datagram rỗng (mục 2).
4. **Tính số datagram vừa bộ đệm bằng cỡ dữ liệu.** Mỗi datagram nhỏ tốn 896 byte (mục 3.1).
5. **Đặt `SO_RCVBUF` lớn mà không đọc lại.** Kernel chặn im lặng ở `rmem_max`, và `rmem_max` chỉ đổi được trên host (mục 3.3).
6. **Tìm datagram bị bỏ bằng capture.** Capture thấy datagram trước khi socket bỏ nó. Xem `UdpRcvbufErrors` hay `d` trong `ss -m` (mục 3.1, 4.3).
7. **Đếm datagram mất bằng hiệu số giữa bên gửi và `UdpInDatagrams`.** Datagram chưa đọc khi socket đóng không vào bộ đếm nào (mục 4.3).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Byte đọc được, TCP | `ioctl(fd, FIONREAD)`, hay Recv-Q của `ss -tn` |
| Cỡ datagram kế tiếp, UDP | `ioctl(fd, FIONREAD)`, hay `recv(fd, buf, 1, MSG_PEEK \| MSG_TRUNC)` |
| Chờ đủ byte, TCP | `MSG_WAITALL`, hay `SO_RCVLOWAT` |
| Bộ đệm nhận mặc định | TCP 131 072, tự nới tới 6 MiB. UDP 212 992 |
| Số datagram vừa bộ đệm | Phần nguyên của rcvbuf / truesize, cộng 1. Datagram 100 byte tính 896 byte |
| Bộ nhớ hàng đợi | `ss -uamn`, `ss -tm`: `r` là bộ nhớ đang tính, `rb` là `SO_RCVBUF`, `d` là số lần bỏ |
| Datagram bị bỏ vì hàng đợi đầy | `nstat -az UdpRcvbufErrors`, hay `SO_RXQ_OVFL` trên socket |
| Tăng giới hạn | `sysctl -w net.core.rmem_max=...` trên host, rồi `SO_RCVBUF` và đọc lại |

</div>

- TCP trả byte, UDP trả datagram. Ranh giới message của TCP là việc của ứng dụng.
- Bộ đệm nhận tính bộ nhớ thật của skb, không tính byte dữ liệu.
- Đọc chậm làm TCP chậm lại, và làm UDP mất datagram.

## 7. Nguồn tham khảo

- L. Eggert, G. Fairhurst, G. Shepherd, RFC 8085 (BCP 145), *UDP Usage Guidelines*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8085)
- W. Eddy, RFC 9293, *Transmission Control Protocol (TCP)*, mục 3.8.6 về quản lý cửa sổ. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- Linux v6.8: [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c), [`include/net/sock.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h), [`include/net/udp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`udp_mem`, `udp_rmem_min`, `tcp_rmem`).
- Man page [recv(2)](https://man7.org/linux/man-pages/man2/recv.2.html) (`MSG_PEEK`, `MSG_TRUNC`, `MSG_WAITALL`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_RCVBUF`, `SO_RCVLOWAT`, `SO_RXQ_OVFL`), [udp(7)](https://man7.org/linux/man-pages/man7/udp.7.html) (`FIONREAD`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
- Unbound 1.19.0, [`doc/unbound.conf.5.in`](https://github.com/NLnetLabs/unbound/blob/release-1.19.0/doc/unbound.conf.5.in). quic-go v0.48.2, [`sys_conn_buffers.go`](https://github.com/quic-go/quic-go/blob/v0.48.2/sys_conn_buffers.go).
