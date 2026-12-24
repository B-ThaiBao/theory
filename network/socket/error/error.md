# Lỗi trên socket (socket error)

> Đọc sau [connect.md](../connect/connect.md) mục 2 về lỗi của `connect()`, và [send.md](../send/send.md) mục 5 về datagram bị bỏ trên máy gửi. Note này nói về đường lỗi đi tới ứng dụng: lỗi nào được trả ngay, lỗi nào được ghi lại chờ lần gọi sau, TCP biến RST và timeout thành `errno` nào, lỗi ICMP tới socket UDP nào, và hàng đợi lỗi của `IP_RECVERR`. Bảng đổi type và code của ICMP thành `errno` nằm ở [demux.md](../../transport/udp/demux/demux.md) mục 7. Note riêng về ICMP sẽ nằm ở `network/network/icmp/`.
>
> Điều đáng ngạc nhiên nhất: gửi tiếp vào một kết nối mà bên kia đã đóng làm process chết ngay, không một dòng log. Lần `send()` đầu thành công, lần thứ hai gửi SIGPIPE cho process (mục 3). Còn socket UDP chưa connect thì không bao giờ biết datagram của nó tới một port đóng (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Lỗi tới ứng dụng theo hai đường. Lời gọi đang chạy trả lỗi ngay, như `connect()` bị từ chối. Lỗi xảy ra trong lúc ứng dụng làm việc khác, như RST hay ICMP, được ghi vào socket và báo đúng một lần, ở lần gọi kế tiếp hay qua `SO_ERROR`. TCP coi phần lớn lỗi ICMP là lỗi mềm: chỉ ghi lại, và báo khi kết nối hết giờ. Socket UDP chưa connect bỏ qua mọi lỗi ICMP, trừ khi bật `IP_RECVERR`.

- **Là gì**: `errno` của lời gọi, lỗi chờ báo `sk_err` của socket, lỗi mềm `sk_err_soft`, và hàng đợi lỗi chứa chi tiết của từng lỗi ICMP.
- **Để làm gì**: cho ứng dụng biết kết nối đã hỏng, và vì sao, dù lỗi xảy ra lúc ứng dụng không gọi gì trên socket.
- **Vì sao dễ hiểu sai**: lỗi được báo trễ, đúng một lần, và có khi ở một lời gọi không liên quan. Một lỗi còn gửi kèm signal giết process.

## 2. Hai đường báo lỗi

Đường thứ nhất là lỗi của chính lời gọi: `connect()` trả `ECONNREFUSED`, `send()` trên socket non-blocking trả `EAGAIN`. Đường thứ hai là lỗi không đồng bộ. Giao thức ghi lỗi vào `sk_err` của socket rồi đánh thức các thread đang chờ nó, nên `poll()` báo `POLLERR` ([poll.md](../poll/poll.md) mục 3). Lời gọi kế tiếp có kiểm lỗi, như `recv()` hay `send()`, lấy lỗi đó ra và xóa nó ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2470-L2482)). Vì vậy mỗi lỗi chỉ được báo một lần.

TCP ghi `errno` tùy theo việc gì xảy ra:

<div align="center">

| Sự kiện | `errno` | Báo lúc nào |
|:---|:---|:---|
| RST khi đang chờ SYN-ACK | `ECONNREFUSED` | Ngay ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4449-L4451)) |
| RST sau khi bên kia đã gửi FIN | `EPIPE` | Ngay ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4452-L4454)) |
| RST trong các trạng thái khác | `ECONNRESET` | Ngay ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L4457-L4458)) |
| Lỗi ICMP khi đang chờ SYN-ACK | `errno` của ICMP | Ngay ([connect.md](../connect/connect.md) mục 2) |
| Lỗi ICMP khi đã kết nối | Ghi vào `sk_err_soft` | Khi hết giờ ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L635-L641)) |
| Gửi lại hết lượt, hay hết `TCP_USER_TIMEOUT` | Lỗi mềm cuối cùng nếu có, không thì `ETIMEDOUT` | Khi hết giờ ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L74-L82)) |

</div>

Lỗi mềm (soft error) là lỗi có thể tự hết, như router báo host unreachable trong lúc đường đi đang đổi. TCP không cắt kết nối vì nó. TCP chỉ ghi lại, và nếu kết nối rốt cuộc hết giờ thì dùng nó làm lý do thay cho `ETIMEDOUT`. `getsockopt(SO_ERROR)` trả lỗi chờ báo, và khi không có thì lấy luôn lỗi mềm ra rồi xóa nó ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1664-L1668)). Một vòng lặp đọc `SO_ERROR` trong lúc chờ có thể làm mất lý do thật của lỗi.

## 3. Lỗi của TCP

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Chương trình đóng cả hai vai và chạy bốn ca, mỗi ca một kết nối mới từ laptop tới web server. Ca `reset` cho server đóng với `SO_LINGER` 0 để gửi RST. Ca `closed` cho server đóng bình thường trong khi laptop vẫn gửi. Hai ca cuối đặt `TCP_USER_TIMEOUT` 2 s, rồi cho web server bắt đầu bỏ mọi packet của kết nối, hay cho router của nhà mạng bắt đầu trả ICMP host unreachable cho web server.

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
// How TCP errors reach the application on the laptop. One program plays both
// sides: listening sockets live in the namespace of the web server, client
// sockets in the namespace of the laptop. Each case uses a new connection:
//   reset: the server closes with SO_LINGER 0, which sends RST
//   closed: the server closes normally, and the laptop keeps sending
//   timeout: the web server starts dropping the connection, TCP_USER_TIMEOUT 2 s
//   unreachable: the ISP's router starts answering host unreachable for the
//   web server, TCP_USER_TIMEOUT 2 s
//   g++ -std=c++17 -O2 -Wall -Wextra tcperr.cpp -o tcperr
//   ./tcperr, inside the network of office.sh
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

static void enter(const char* ns) {                       // move this process into /run/netns/<ns>
    int fd = open((std::string("/run/netns/") + ns).c_str(), O_RDONLY);
    setns(fd, CLONE_NEWNET);
    close(fd);
}

static void pause_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int listen_on(int port) {                          // a listening socket of the web server
    enter("web");
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, 4);
    enter("laptop");
    return fd;
}

static int dial(int port, int user_timeout_ms = 0) {      // a connected socket of the laptop
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (user_timeout_ms) setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &user_timeout_ms, sizeof user_timeout_ms);
    sockaddr_in web = address("198.51.100.10", port);
    connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web);
    return fd;
}

static std::string result(ssize_t n) { return n >= 0 ? std::to_string(n) : std::string("-1 ") + strerrorname_np(errno); }

static int so_error(int fd) {
    int err = 0;
    socklen_t len = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    return err;
}

// Sends data, then shows when and how the error arrives. With peek, it also
// reads SO_ERROR 500 ms after send(), which takes away a soft error.
static void wait_for_error(int fd, bool peek) {
    send(fd, "hello", 5, 0);
    pause_ms(500);
    if (peek) {
        int early = so_error(fd);
        printf("   SO_ERROR 500 ms after send(): %s\n", early ? strerrorname_np(early) : "0");
    }
    auto t0 = std::chrono::steady_clock::now();
    pollfd p{fd, POLLIN, 0};
    poll(&p, 1, 10000);
    long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() + 500;
    char c;
    printf("   poll() wakes %ld ms after send(), recv() returns %s\n", ms, result(recv(fd, &c, 1, 0)).c_str());
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    char c;
    int l = listen_on(8080);

    printf("== reset: the server closes with SO_LINGER 0\n");
    int fd = dial(8080), a = accept(l, nullptr, nullptr);
    linger now{1, 0};
    setsockopt(a, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(a);
    pause_ms(50);
    printf("   recv() returns %s\n", result(recv(fd, &c, 1, 0)).c_str());
    printf("   recv() again returns %s\n", result(recv(fd, &c, 1, 0)).c_str());
    printf("   send() returns %s\n", result(send(fd, "x", 1, MSG_NOSIGNAL)).c_str());

    printf("== closed: the server closes normally\n");
    fd = dial(8080), a = accept(l, nullptr, nullptr);
    close(a);
    pause_ms(50);
    printf("   recv() returns %s\n", result(recv(fd, &c, 1, 0)).c_str());
    printf("   send() returns %s\n", result(send(fd, "a", 1, 0)).c_str());
    pause_ms(50);
    if (fork() == 0) {                                    // a child sends without MSG_NOSIGNAL
        send(fd, "b", 1, 0);
        _exit(0);
    }
    int status;
    wait(&status);
    if (WIFSIGNALED(status)) printf("   send() again, in a child process: killed by SIG%s\n", sigabbrev_np(WTERMSIG(status)));
    else printf("   send() again, in a child process: exits normally\n");
    printf("   send() again with MSG_NOSIGNAL returns %s\n", result(send(fd, "c", 1, MSG_NOSIGNAL)).c_str());

    printf("== timeout: the web server drops the connection, TCP_USER_TIMEOUT 2000 ms\n");
    int l2 = listen_on(8082);
    fd = dial(8082, 2000), a = accept(l2, nullptr, nullptr);
    if (system("ip netns exec web iptables -A INPUT -p tcp --dport 8082 -j DROP")) return 1;
    wait_for_error(fd, true);

    printf("== unreachable: the ISP's router answers host unreachable, TCP_USER_TIMEOUT 2000 ms\n");
    int l3 = listen_on(8083);
    fd = dial(8083, 2000), a = accept(l3, nullptr, nullptr);
    if (system("ip -n isp route add unreachable 198.51.100.10/32")) return 1;
    wait_for_error(fd, false);
}
```

```bash
#!/bin/bash
# The network of office.sh. tcperr.cpp runs its four cases between the laptop
# and the web server. Needs no root:
#   unshare --user --map-root-user --net --mount bash tcperr.sh
. ./office.sh
./tcperr
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra tcperr.cpp -o tcperr
unshare --user --map-root-user --net --mount bash tcperr.sh
# -> == reset: the server closes with SO_LINGER 0
# ->    recv() returns -1 ECONNRESET
# ->    recv() again returns 0
# ->    send() returns -1 EPIPE
# -> == closed: the server closes normally
# ->    recv() returns 0
# ->    send() returns 1
# ->    send() again, in a child process: killed by SIGPIPE
# ->    send() again with MSG_NOSIGNAL returns -1 EPIPE
# -> == timeout: the web server drops the connection, TCP_USER_TIMEOUT 2000 ms
# ->    SO_ERROR 500 ms after send(): 0
# ->    poll() wakes 2424 ms after send(), recv() returns -1 ETIMEDOUT
# -> == unreachable: the ISP's router answers host unreachable, TCP_USER_TIMEOUT 2000 ms
# ->    poll() wakes 2426 ms after send(), recv() returns -1 EHOSTUNREACH
```

</details>

Mỗi ca cho thấy một quy tắc:

- **RST được báo một lần.** `recv()` trả `ECONNRESET`, lần sau trả 0 như kết nối đã đóng bình thường, và `send()` trả `EPIPE`. Ứng dụng nào chỉ nhìn lần đọc thứ hai sẽ tưởng bên kia đóng tử tế.
- **Gửi vào kết nối bên kia đã đóng thì chết vì SIGPIPE.** `recv()` trả 0 vì server đã gửi FIN. Lần `send()` đầu vẫn thành công, vì dữ liệu chỉ cần vào bộ đệm gửi. Socket của server đã đóng nên trả RST, và RST tới sau FIN thành `EPIPE`. Lần `send()` thứ hai nhận `EPIPE`, kèm SIGPIPE ([stream.c](https://github.com/torvalds/linux/blob/v6.8/net/core/stream.c#L186-L193)). Hành động mặc định của SIGPIPE là kết thúc process, nên process con trong lab chết mà không in gì. Với cờ `MSG_NOSIGNAL`, lời gọi chỉ trả `EPIPE`.
- **Mất kết nối im lặng chỉ lộ ra khi hết giờ.** Web server bỏ mọi packet, nên 500 ms sau `send()` vẫn chưa có lỗi nào. `ETIMEDOUT` tới sau 2.4 s, khi `TCP_USER_TIMEOUT` hết. Với giá trị mặc định, TCP gửi lại khoảng 15 phút rồi mới bỏ cuộc ([retransmission.md](../../transport/tcp/retransmission/retransmission.md) mục 6.3).
- **Lỗi ICMP là lý do, không phải lỗi.** Router của nhà mạng trả host unreachable cho các lần gửi lại, nhưng kết nối vẫn sống tới khi hết giờ. Lúc đó lỗi là `EHOSTUNREACH` thay vì `ETIMEDOUT`, vì kernel dùng lỗi mềm cuối cùng làm lý do.

> Mọi server mạng nên tắt SIGPIPE, bằng `signal(SIGPIPE, SIG_IGN)` hay bằng `MSG_NOSIGNAL` ở mỗi lần gửi. nginx đặt `SIG_IGN` cho SIGPIPE ngay khi khởi động ([ngx_process.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/os/unix/ngx_process.c#L80), [L297-L298](https://github.com/nginx/nginx/blob/release-1.26.0/src/os/unix/ngx_process.c#L297-L298)). Runtime của Go chỉ để SIGPIPE kết thúc chương trình khi ghi vào fd 1 hay 2, còn với socket thì lời gọi chỉ trả `EPIPE` ([doc.go](https://github.com/golang/go/blob/go1.22.0/src/os/signal/doc.go#L93-L101)).

## 4. Lỗi của UDP

UDP không có kết nối để hỏng, nên lỗi duy nhất tới từ ngoài là ICMP. `__udp4_lib_err` tìm socket theo header UDP nằm trong ICMP ([demux.md](../../transport/udp/demux/demux.md) mục 7), đổi type và code thành `errno`, rồi quyết định có báo hay không ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L782-L789)):

- **Socket không bật `IP_RECVERR`** chỉ nhận lỗi hard, và chỉ khi đã `connect()`.
- **Socket bật `IP_RECVERR`** nhận mọi lỗi, cả hard lẫn soft, kể cả khi chưa connect. Chi tiết của từng lỗi vào hàng đợi lỗi (mục 5).

Hình dưới là đường đi đó:

<p align="center">
  <img src="images/error_udp_path.svg" alt="Sơ đồ từ trên xuống. ICMP tới máy gửi, chứa header IP, header UDP và đầu dữ liệu của datagram gốc. icmp_unreach kiểm tra ICMP, lấy MTU nếu là frag needed, gọi udp_err. __udp4_lib_err tìm socket theo địa chỉ và port trong header gốc, đổi type và code thành errno, đánh dấu hard hay soft. Câu hỏi socket bật IP_RECVERR: nếu không, hỏi tiếp lỗi hard và socket đã connect: không thì bỏ lỗi, ứng dụng không biết gì, có thì đặt sk_err, chỉ errno, không chi tiết. Nếu có IP_RECVERR thì ip_icmp_error xếp chi tiết vào hàng đợi lỗi rồi đặt sk_err, và recvmsg với MSG_ERRQUEUE đọc được errno, type, code, máy gửi ICMP, đích và dữ liệu gốc. Ghi chú: sk_err được trả một lần cho lần send, sendto hay recv kế tiếp, và làm poll báo POLLERR">
</p>

Lab dưới đây gửi một datagram trong năm ca, mỗi ca với ba kiểu socket: chưa connect, đã connect, và chưa connect nhưng bật `IP_RECVERR`. Năm ca là port đóng ở web server, TTL bằng 1, hai route `unreachable` và `prohibit` trên router của nhà mạng, và một datagram 1472 byte qua link có MTU 1400. Mỗi socket đọc lại sau 200 ms. Lab dùng lại `office.sh` ở mục 3.

<details>
<summary>Code</summary>

```cpp
// Which ICMP errors reach a UDP socket of the laptop. "probe" sends one
// datagram in one of three ways and prints what the socket reports 200 ms
// later: sendto() on an unconnected socket, send() on a connected socket, or
// sendto() on an unconnected socket with IP_RECVERR, whose error queue it
// then reads. With "again" it sends the datagram a second time.
//   g++ -std=c++17 -O2 -Wall -Wextra udperr.cpp -o udperr
//   ./udperr LABEL plain|connected|recverr ADDRESS PORT SIZE TTL [again]
#include <arpa/inet.h>
#include <linux/errqueue.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static std::string text(const sockaddr_in& a) {
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

static std::string outcome(ssize_t n) {
    if (n >= 0) return "ok";
    if (errno == EAGAIN) return "nothing";
    return strerrorname_np(errno);
}

// Takes one entry off the error queue: the errno, the ICMP message, who sent
// it, and the destination of the datagram it is about.
static bool error_entry(int fd, std::string& line) {
    char buf[2048], control[512];
    sockaddr_in to{};
    iovec iov{buf, sizeof buf};
    msghdr msg{};
    msg.msg_name = &to;
    msg.msg_namelen = sizeof to;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    if (recvmsg(fd, &msg, MSG_ERRQUEUE | MSG_DONTWAIT) < 0) return false;
    for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != IPPROTO_IP || c->cmsg_type != IP_RECVERR) continue;
        auto* ee = reinterpret_cast<sock_extended_err*>(CMSG_DATA(c));
        auto* from = reinterpret_cast<sockaddr_in*>(SO_EE_OFFENDER(ee));
        char who[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &from->sin_addr, who, sizeof who);
        line = std::string(strerrorname_np(ee->ee_errno)) + ", ICMP " + std::to_string(ee->ee_type) + "/" +
               std::to_string(ee->ee_code) + " from " + who + " about " + text(to);
        if (ee->ee_info) line += ", info " + std::to_string(ee->ee_info);
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc < 7) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string mode = argv[2];
    int size = atoi(argv[5]), ttl = atoi(argv[6]), one = 1;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (mode == "recverr") setsockopt(fd, IPPROTO_IP, IP_RECVERR, &one, sizeof one);
    setsockopt(fd, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl);
    sockaddr_in to = address(argv[3], atoi(argv[4]));
    static char data[65507];
    memset(data, '.', size);
    auto send_it = [&] {
        return mode == "connected" ? send(fd, data, size, 0)
                                   : sendto(fd, data, size, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    };
    if (mode == "connected") connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof to);
    send_it();
    usleep(200000);
    char buf[2048];
    std::string result = "recv() " + outcome(recv(fd, buf, sizeof buf, MSG_DONTWAIT)), line;
    if (mode == "recverr" && error_entry(fd, line)) result += "; queue: " + line;
    if (argc > 7) result += "; send again " + outcome(send_it());
    printf("   %-13s %-9s %s\n", argv[1], mode.c_str(), result.c_str());
}
```

```bash
#!/bin/bash
# The network of office.sh, with two routes on the ISP's router, unreachable
# for 198.51.100.20 and prohibit for 198.51.100.21, and an MTU of 1400 on its
# link toward the web server. The laptop sends a datagram in five cases, each
# with the three kinds of socket of udperr.cpp: to a closed port, with a TTL
# of 1, to the two routes, and 1472 bytes long toward the web server. Before
# each probe the laptop forgets the path MTU it learned, and the probes are
# 2 s apart, because the ISP's router limits how often it sends host
# unreachable to one host. Needs no root:
#   unshare --user --map-root-user --net --mount bash udperr.sh
. ./office.sh
ip -n isp route add unreachable 198.51.100.20/32
ip -n isp route add prohibit 198.51.100.21/32
ip -n isp link set eth1 mtu 1400
probe() {                                     # probe LABEL ADDRESS SIZE TTL [again]
    for mode in plain connected recverr; do
        ip netns exec laptop ip route flush cache
        ip netns exec laptop ./udperr "$1" $mode $2 9 $3 $4 ${5:-}
        sleep 2
    done
}
probe "closed port" 198.51.100.10 100 64
probe "TTL 1" 198.51.100.10 100 1
probe "unreachable" 198.51.100.20 100 64
probe "prohibit" 198.51.100.21 100 64
probe "frag needed" 198.51.100.10 1472 64 again
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra udperr.cpp -o udperr
unshare --user --map-root-user --net --mount bash udperr.sh
# ->    closed port   plain     recv() nothing
# ->    closed port   connected recv() ECONNREFUSED
# ->    closed port   recverr   recv() ECONNREFUSED; queue: ECONNREFUSED, ICMP 3/3 from 198.51.100.10 about 198.51.100.10:9
# ->    TTL 1         plain     recv() nothing
# ->    TTL 1         connected recv() nothing
# ->    TTL 1         recverr   recv() EHOSTUNREACH; queue: EHOSTUNREACH, ICMP 11/0 from 192.168.1.1 about 198.51.100.10:9
# ->    unreachable   plain     recv() nothing
# ->    unreachable   connected recv() nothing
# ->    unreachable   recverr   recv() EHOSTUNREACH; queue: EHOSTUNREACH, ICMP 3/1 from 203.0.113.1 about 198.51.100.20:9
# ->    prohibit      plain     recv() nothing
# ->    prohibit      connected recv() EHOSTUNREACH
# ->    prohibit      recverr   recv() EHOSTUNREACH; queue: EHOSTUNREACH, ICMP 3/13 from 203.0.113.1 about 198.51.100.21:9
# ->    frag needed   plain     recv() nothing; send again ok
# ->    frag needed   connected recv() EMSGSIZE; send again ok
# ->    frag needed   recverr   recv() EMSGSIZE; queue: EMSGSIZE, ICMP 3/4 from 203.0.113.1 about 198.51.100.10:9, info 1400; send again ok
```

</details>

Bảng dưới gom kết quả, đọc theo cột:

<div align="center">

| Ca | ICMP | Chưa connect | Đã connect | `IP_RECVERR` |
|:---|:---|:---|:---|:---|
| Port đóng | 3/3, hard | Không biết | `ECONNREFUSED` | `ECONNREFUSED` |
| TTL 1 | 11/0, soft | Không biết | Không biết | `EHOSTUNREACH` |
| Route `unreachable` | 3/1, soft | Không biết | Không biết | `EHOSTUNREACH` |
| Route `prohibit` | 3/13, hard | Không biết | `EHOSTUNREACH` | `EHOSTUNREACH` |
| Datagram lớn hơn MTU | 3/4, hard | Không biết | `EMSGSIZE` | `EMSGSIZE`, kèm MTU 1400 |

</div>

- **Socket chưa connect không bao giờ biết gì.** Nó có thể gửi cho nhiều đích, và kernel không coi một lỗi ICMP là lỗi của cả socket.
- **Socket đã connect chỉ biết lỗi hard.** Host unreachable và time exceeded là lỗi tạm thời theo RFC 1122, nên kernel bỏ qua chúng.
- **`IP_RECVERR` thấy mọi lỗi, và biết chính xác lỗi của datagram nào.** Hàng đợi lỗi cho biết ai gửi ICMP, type và code, và đích của datagram gốc.
- **Frag needed vẫn có tác dụng khi ứng dụng không biết.** Kernel ghi MTU 1400 cho đích đó, nên lần gửi thứ hai thành công ở cả ba kiểu socket: datagram được cắt thành fragment ngay trên laptop ([packet.md](../../foundation/packet/packet.md) mục 6).

Resolver của glibc dựa vào cột thứ hai: nó connect socket UDP tới DNS server để nhận `ECONNREFUSED` khi server không chạy ([connect.md](../connect/connect.md) mục 5).

## 5. Hàng đợi lỗi

`IP_RECVERR` cho mỗi lỗi một mục trong hàng đợi lỗi của socket ([ip_sockglue.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_sockglue.c#L412-L442)). Ứng dụng đọc nó bằng `recvmsg(fd, &msg, MSG_ERRQUEUE)`:

- **`msg_name`** là đích của datagram gốc, và phần dữ liệu là đầu datagram gốc.
- **cmsg `IP_RECVERR`** chứa `struct sock_extended_err`: `ee_errno`, `ee_origin` (ICMP hay local), `ee_type` và `ee_code` của ICMP, và `ee_info`, là MTU khi lỗi là frag needed.
- **`SO_EE_OFFENDER`** trả địa chỉ của máy gửi ICMP, như router `192.168.1.1` ở ca TTL 1 của lab.

Lỗi trong hàng đợi lỗi cũng được đặt vào `sk_err`, nên lần `sendto()` hay `recv()` kế tiếp trả `errno` đó một lần, kể cả khi lần gọi đó gửi cho một đích khác ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L786-L789)). Ứng dụng bật `IP_RECVERR` phải chờ những `errno` đó ở mọi lời gọi, và đọc hàng đợi lỗi khi `poll()` báo `POLLERR`.

Trên socket TCP, `IP_RECVERR` làm lỗi ICMP của kết nối đã mở thành lỗi cứng: lỗi được báo ngay, không chờ hết giờ ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L635-L638)). Hàng đợi lỗi còn chở hai loại thông báo không phải lỗi: thời điểm gửi của `SO_TIMESTAMPING`, và thông báo xong việc của `MSG_ZEROCOPY` ([send.md](../send/send.md) mục 6).

## 6. Sai lầm thường gặp

1. **Không tắt SIGPIPE trong server.** Một client đóng kết nối đúng lúc server đang trả lời là đủ để giết cả process (mục 3).
2. **Coi `recv()` trả 0 sau `ECONNRESET` là kết nối đóng bình thường.** Lỗi chỉ được báo một lần, ở lần đọc trước đó (mục 3).
3. **Mong lỗi ICMP cắt kết nối TCP ngay.** Lỗi ICMP chỉ được ghi lại, và kết nối chết khi hết giờ, có khi 15 phút sau. Đặt `TCP_USER_TIMEOUT` nếu cần biết sớm (mục 3).
4. **Đọc `SO_ERROR` lặp lại trong lúc chờ.** Lời gọi đó lấy mất lỗi mềm, và lỗi cuối cùng thành `ETIMEDOUT` (mục 2).
5. **Mong socket UDP chưa connect thấy lỗi ICMP.** Nó không bao giờ thấy, trừ khi bật `IP_RECVERR` (mục 4).
6. **Bật `IP_RECVERR` rồi coi `errno` của `sendto()` là lỗi của lần gửi đó.** Đó có thể là lỗi của một datagram trước, gửi cho đích khác (mục 5).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Lấy lỗi chờ báo mà không gọi gì khác | `getsockopt(fd, SOL_SOCKET, SO_ERROR, ...)`, lấy luôn lỗi mềm |
| Tắt SIGPIPE | `signal(SIGPIPE, SIG_IGN)`, hay `send(..., MSG_NOSIGNAL)` |
| `ECONNRESET` | RST trên kết nối đang mở |
| `EPIPE` | Gửi sau RST hay sau `shutdown(SHUT_WR)`, kèm SIGPIPE |
| `ETIMEDOUT`, `EHOSTUNREACH` khi đang truyền | Hết lượt gửi lại, với lỗi mềm cuối cùng làm lý do |
| Biết lỗi ICMP trên socket UDP | `connect()` cho lỗi hard, `IP_RECVERR` cho mọi lỗi |
| Đọc chi tiết lỗi | `recvmsg(fd, &msg, MSG_ERRQUEUE)`, cmsg `IP_RECVERR`, `SO_EE_OFFENDER` |
| Báo lỗi ICMP của TCP ngay | `IP_RECVERR` trên socket TCP |

</div>

- Lỗi không đồng bộ được báo đúng một lần, ở lần gọi kế tiếp.
- TCP chờ hết giờ rồi mới coi lỗi ICMP là lý do cắt kết nối.
- Socket UDP chưa connect và không có `IP_RECVERR` không thấy lỗi nào.

## 8. Nguồn tham khảo

- R. Braden, RFC 1122, *Requirements for Internet Hosts, Communication Layers*, mục 4.1.3.3 về lỗi ICMP của UDP và mục 4.2.3.9 về lỗi ICMP của TCP. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- W. Eddy, RFC 9293, *Transmission Control Protocol (TCP)*, mục 3.10.7.4 về RST. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- Linux v6.8: [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c), [`net/core/stream.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/stream.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/ip_sockglue.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_sockglue.c).
- Man page [ip(7)](https://man7.org/linux/man-pages/man7/ip.7.html) (`IP_RECVERR`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_ERROR`), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_USER_TIMEOUT`), [send(2)](https://man7.org/linux/man-pages/man2/send.2.html) (`MSG_NOSIGNAL`, `EPIPE`), [recvmsg(2)](https://man7.org/linux/man-pages/man2/recvmsg.2.html) (`MSG_ERRQUEUE`).
- nginx 1.26.0, [`src/os/unix/ngx_process.c`](https://github.com/nginx/nginx/blob/release-1.26.0/src/os/unix/ngx_process.c). Go 1.22, [`src/os/signal/doc.go`](https://github.com/golang/go/blob/go1.22.0/src/os/signal/doc.go).
