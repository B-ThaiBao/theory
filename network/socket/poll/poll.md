# Chờ socket sẵn sàng (poll và epoll)

> Đọc sau [send.md](../send/send.md) mục 3 về lúc socket bị chặn khi gửi, và [receive.md](../receive/receive.md) mục 2 về thứ `recv()` trả về. Note này nói về cách chờ: socket blocking và non-blocking, lúc mỗi loại socket được coi là đọc được hay ghi được, `poll()` và `epoll`, hai chế độ level-triggered và edge-triggered, và chuyện nhiều thread cùng chờ một socket listen. Cấu trúc bên trong của epoll, như danh sách sẵn sàng và các wait queue, sẽ nằm ở note riêng `os/linux/epoll/`.
>
> Điều đáng ngạc nhiên nhất: với epoll edge-triggered, đọc thiếu một lần là kết nối đứng im. 4000 byte vẫn nằm trong socket, nhưng `epoll_wait()` không báo gì nữa cho tới khi bên kia gửi thêm (mục 5). Còn tám thread chờ một socket listen bằng epoll bị đánh thức 375 lần cho 100 kết nối, và 275 lần `accept()` không lấy được gì (mục 6).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Socket blocking giữ thread trong lời gọi tới khi việc xong. Socket non-blocking trả `EAGAIN` ngay, và ứng dụng chờ nhiều socket một lúc bằng `poll()` hay `epoll`. Mỗi giao thức tự quyết định lúc socket đọc được hay ghi được. Epoll level-triggered báo chừng nào socket còn sẵn sàng, còn edge-triggered chỉ báo khi có thay đổi, nên ứng dụng phải đọc tới `EAGAIN`. Nhiều thread chờ một socket listen bằng epoll thì bị đánh thức thừa, trừ khi dùng `EPOLLEXCLUSIVE` hay `SO_REUSEPORT`.

- **Là gì**: một socket sẵn sàng (ready) khi lời gọi tiếp theo trên nó sẽ không phải chờ. `poll()` và `epoll` cho một thread biết socket nào trong rất nhiều socket đang sẵn sàng.
- **Để làm gì**: để một thread phục vụ hàng nghìn kết nối, thay vì một thread bị chặn cho mỗi kết nối.
- **Vì sao cần hiểu kỹ**: "sẵn sàng" có ngưỡng riêng cho từng loại socket, và hai chế độ của epoll đặt hai hợp đồng khác nhau lên ứng dụng. Hiểu sai thì kết nối treo hay CPU bị đốt vào những lần đánh thức thừa.

## 2. Blocking và non-blocking

Bốn lời gọi có thể chặn thread, mỗi lời gọi chờ một thứ khác:

<div align="center">

| Lời gọi | Chờ gì | Non-blocking trả về | Giới hạn thời gian khi blocking |
|:---|:---|:---|:---|
| `accept()` | Hàng accept có kết nối | `EAGAIN` | `SO_RCVTIMEO` |
| `connect()` của TCP | Bắt tay xong | `EINPROGRESS` | `SO_SNDTIMEO` ([connect.md](../connect/connect.md)) |
| `recv()` | Có dữ liệu, đủ `SO_RCVLOWAT` | `EAGAIN` | `SO_RCVTIMEO` |
| `send()` | Bộ đệm gửi có chỗ | Số byte đã chép, hay `EAGAIN` | `SO_SNDTIMEO` |

</div>

Có ba cách làm một lời gọi không chặn: `SOCK_NONBLOCK` khi tạo socket, `fcntl(fd, F_SETFL, O_NONBLOCK)` sau đó, hay cờ `MSG_DONTWAIT` cho riêng một lần `send()` hay `recv()`. `O_NONBLOCK` là cờ của file, nên mọi fd trỏ tới cùng socket, sau `dup()` hay `fork()`, đều thấy nó ([socket.md](../socket.md) mục 3). `EWOULDBLOCK` và `EAGAIN` là cùng một giá trị trên Linux.

## 3. Lúc socket đọc được, ghi được

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Chương trình đóng cả hai vai: nó mở socket của server trong namespace của web server, mở socket của client trong namespace của laptop, rồi dùng `poll()` với thời gian chờ 0 để xem socket của server báo gì trong từng tình huống. Hai phần sau của chương trình dùng ở mục 5 và 6.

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
// When a socket is ready, and who gets woken. One program plays both sides:
// server sockets live in the namespace of the web server, client sockets in
// the namespace of the laptop. "events" prints what poll() reports in a
// series of situations. "edge" reads 1000 bytes per wakeup from a socket
// holding 5000, with edge-triggered and then level-triggered epoll. "herd"
// lets eight threads wait on one listening socket while the laptop opens 100
// connections, in three ways: blocking accept(), epoll, and epoll with
// EPOLLEXCLUSIVE.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread ready.cpp -o ready
//   ./ready events, ./ready edge, ./ready herd, inside the network of office.sh
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void enter(const char* ns) {                       // move this thread into /run/netns/<ns>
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

static int listener(int port, int flags = 0) {
    int fd = socket(AF_INET, SOCK_STREAM | flags, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, 128);
    return fd;
}

static int dial(int type, int port) {                     // a client socket of the laptop, connected
    int fd = socket(AF_INET, type, 0);
    sockaddr_in web = address("198.51.100.10", port);
    connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web);
    return fd;
}

static void show(const char* what, int fd) {
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    std::string s;
    for (auto [bit, name] : {std::pair{POLLIN, "POLLIN"}, {POLLOUT, "POLLOUT"}, {POLLRDHUP, "POLLRDHUP"},
                             {POLLERR, "POLLERR"}, {POLLHUP, "POLLHUP"}})
        if (p.revents & bit) s += s.empty() ? name : std::string(" ") + name;
    printf("   %-45s %s\n", what, s.empty() ? "nothing" : s.c_str());
}

static void events() {
    enter("web");
    int tcp = listener(8080);
    int udp = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in any = address("0.0.0.0", 5000);
    bind(udp, reinterpret_cast<sockaddr*>(&any), sizeof any);
    show("listening socket, no connection", tcp);
    enter("laptop");
    int c = dial(SOCK_STREAM, 8080);
    pause_ms(50);
    show("listening socket, one connection queued", tcp);
    int a = accept(tcp, nullptr, nullptr), ten = 10;
    show("accepted socket, nothing received", a);
    send(c, "hello", 5, 0);
    pause_ms(50);
    show("5 bytes received", a);
    setsockopt(a, SOL_SOCKET, SO_RCVLOWAT, &ten, sizeof ten);
    show("5 bytes received, SO_RCVLOWAT 10", a);
    send(c, "world", 5, 0);
    pause_ms(50);
    show("10 bytes received, SO_RCVLOWAT 10", a);
    char buf[64];
    recv(a, buf, sizeof buf, 0);
    shutdown(c, SHUT_WR);
    pause_ms(50);
    show("laptop called shutdown(SHUT_WR)", a);
    int c2 = dial(SOCK_STREAM, 8080);
    pause_ms(50);
    int a2 = accept(tcp, nullptr, nullptr);
    linger now{1, 0};
    setsockopt(c2, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(c2);                                            // linger 0: close() sends RST
    pause_ms(50);
    show("laptop reset the connection", a2);
    show("UDP socket, nothing received", udp);
    int u = dial(SOCK_DGRAM, 5000);
    send(u, "x", 1, 0);
    pause_ms(50);
    show("UDP socket, one datagram queued", udp);
}

static void edge() {
    enter("web");
    int tcp = listener(8080);
    enter("laptop");
    int c = dial(SOCK_STREAM, 8080);
    int a = accept4(tcp, nullptr, nullptr, SOCK_NONBLOCK);
    static char buf[5000];
    for (bool et : {true, false}) {
        int ep = epoll_create1(0);
        epoll_event ev{};
        ev.events = et ? EPOLLIN | EPOLLET : EPOLLIN;
        ev.data.fd = a;
        epoll_ctl(ep, EPOLL_CTL_ADD, a, &ev);
        send(c, buf, 5000, 0);
        pause_ms(50);
        for (int round = 0; round < 4; round++) {
            if (round == 2 && et) {
                send(c, buf, 1, 0);
                printf("   the laptop sends 1 more byte\n");
            }
            auto t0 = std::chrono::steady_clock::now();
            int n = epoll_wait(ep, &ev, 1, 1000), left = 0;
            long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            ssize_t got = n > 0 ? recv(a, buf, 1000, 0) : 0;
            ioctl(a, FIONREAD, &left);
            if (n > 0) printf("   %s: epoll_wait() returns after %ld ms, recv() reads %zd, %d bytes left\n",
                              et ? "edge" : "level", ms, got, left);
            else printf("   %s: epoll_wait() returns nothing after %ld ms, %d bytes left\n", et ? "edge" : "level", ms, left);
        }
        while (recv(a, buf, sizeof buf, 0) > 0) {}        // empty the socket before the next mode
        close(ep);
    }
}

static void herd(const char* mode) {
    enter("web");
    bool blocking = !strcmp(mode, "accept"), exclusive = !strcmp(mode, "exclusive");
    int tcp = listener(8080, blocking ? 0 : SOCK_NONBLOCK);
    std::atomic<int> wakeups{0}, accepted{0}, again{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; t++)
        threads.emplace_back([&] {
            if (blocking) {
                for (int fd; (fd = accept(tcp, nullptr, nullptr)) >= 0; close(fd)) wakeups++, accepted++;
                return;
            }
            int ep = epoll_create1(0);
            epoll_event ev{};
            ev.events = exclusive ? EPOLLIN | EPOLLEXCLUSIVE : EPOLLIN;
            epoll_ctl(ep, EPOLL_CTL_ADD, tcp, &ev);
            while (!stop) {
                if (epoll_wait(ep, &ev, 1, 100) <= 0) continue;
                wakeups++;
                int fd = accept(tcp, nullptr, nullptr);
                if (fd >= 0) accepted++, close(fd);
                else again++;
            }
        });
    pause_ms(100);
    enter("laptop");
    for (int i = 0; i < 100; i++) {
        close(dial(SOCK_STREAM, 8080));
        pause_ms(10);
    }
    pause_ms(300);
    stop = true;
    shutdown(tcp, SHUT_RD);                               // wakes threads blocked in accept()
    for (auto& t : threads) t.join();
    printf("   %-9s 8 threads, 100 connections: %3d wakeups, %3d accepted, %3d EAGAIN\n", mode, wakeups.load(),
           accepted.load(), again.load());
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "events")) events();
    if (!strcmp(argv[1], "edge")) edge();
    if (!strcmp(argv[1], "herd")) herd(argc > 2 ? argv[2] : "epoll");
}
```

```bash
#!/bin/bash
# The network of office.sh. ready.cpp runs its three parts; the last one once
# for each way of waiting. Needs no root:
#   unshare --user --map-root-user --net --mount bash ready.sh
. ./office.sh
echo "== ./ready events"
./ready events
echo "== ./ready edge"
./ready edge
echo "== ./ready herd"
for mode in accept epoll exclusive; do ./ready herd $mode; done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ready.cpp -o ready
unshare --user --map-root-user --net --mount bash ready.sh
# -> == ./ready events
# ->    listening socket, no connection               nothing
# ->    listening socket, one connection queued       POLLIN
# ->    accepted socket, nothing received             POLLOUT
# ->    5 bytes received                              POLLIN POLLOUT
# ->    5 bytes received, SO_RCVLOWAT 10              POLLOUT
# ->    10 bytes received, SO_RCVLOWAT 10             POLLIN POLLOUT
# ->    laptop called shutdown(SHUT_WR)               POLLIN POLLOUT POLLRDHUP
# ->    laptop reset the connection                   POLLIN POLLOUT POLLRDHUP POLLERR POLLHUP
# ->    UDP socket, nothing received                  POLLOUT
# ->    UDP socket, one datagram queued               POLLIN POLLOUT
# -> == ./ready edge
# ->    edge: epoll_wait() returns after 0 ms, recv() reads 1000, 4000 bytes left
# ->    edge: epoll_wait() returns nothing after 1001 ms, 4000 bytes left
# ->    the laptop sends 1 more byte
# ->    edge: epoll_wait() returns after 0 ms, recv() reads 1000, 3001 bytes left
# ->    edge: epoll_wait() returns nothing after 1001 ms, 3001 bytes left
# ->    level: epoll_wait() returns after 0 ms, recv() reads 1000, 4000 bytes left
# ->    level: epoll_wait() returns after 0 ms, recv() reads 1000, 3000 bytes left
# ->    level: epoll_wait() returns after 0 ms, recv() reads 1000, 2000 bytes left
# ->    level: epoll_wait() returns after 0 ms, recv() reads 1000, 1000 bytes left
# -> == ./ready herd
# ->    accept    8 threads, 100 connections: 100 wakeups, 100 accepted,   0 EAGAIN
# ->    epoll     8 threads, 100 connections: 375 wakeups, 100 accepted, 275 EAGAIN
# ->    exclusive 8 threads, 100 connections: 108 wakeups, 100 accepted,   8 EAGAIN
```

</details>

Mười dòng đầu là quy tắc của `tcp_poll` và `datagram_poll`, hàm mà `poll()` gọi cho socket TCP và UDP:

<div align="center">

| Tình huống | `poll()` báo | Quy tắc |
|:---|:---|:---|
| Socket listen, hàng accept có kết nối | `POLLIN` | `accept()` sẽ không chặn ([inet_connection_sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/inet_connection_sock.h#L313-L317)) |
| Socket đã kết nối, chưa nhận gì | `POLLOUT` | Bộ đệm gửi còn chỗ |
| Đã nhận 5 byte | `POLLIN POLLOUT` | Có ít nhất `SO_RCVLOWAT` byte, mặc định 1 |
| 5 byte, với `SO_RCVLOWAT` 10 | `POLLOUT` | Chưa đủ ngưỡng ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L554-L563)) |
| Bên kia gọi `shutdown(SHUT_WR)` | thêm `POLLRDHUP` | Đã nhận FIN, `recv()` sẽ trả 0 ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L548-L549)) |
| Bên kia gửi RST | thêm `POLLERR POLLHUP` | Có lỗi chờ báo, và cả hai chiều đã đóng ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L546-L547), [L596-L598](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L596-L598)) |
| Socket UDP có một datagram | `POLLIN POLLOUT` | Hàng đợi nhận không rỗng ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L900-L917)) |

</div>

`POLLOUT` dùng đúng các ngưỡng đánh thức ở [send.md](../send/send.md) mục 3. Với TCP, chỗ trống phải ít nhất bằng nửa phần đang dùng, và phần chưa gửi phải dưới `TCP_NOTSENT_LOWAT`. Với UDP, bộ đệm gửi phải còn dưới một nửa. `POLLERR` và `POLLHUP` luôn được báo, kể cả khi ứng dụng không xin.

> Sẵn sàng chỉ là một gợi ý. Thread khác có thể đọc mất dữ liệu trước, và `POLLOUT` không hứa đủ chỗ cho cả buffer. Kernel còn có một chỗ chữa riêng cho UDP: trên socket blocking, `udp_poll` kiểm checksum của datagram đầu và bỏ datagram hỏng trước khi báo đọc được, để `recv()` không bị chặn ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2876-L2879)). Dùng `poll()` hay `epoll` thì luôn đặt socket non-blocking, và coi `EAGAIN` là kết quả bình thường.

## 4. poll, select và epoll

Ba API cùng trả lời một câu hỏi, với chi phí khác nhau:

<div align="center">

| API | Ứng dụng đưa vào mỗi lần chờ | Kernel làm mỗi lần chờ | Giới hạn |
|:---|:---|:---|:---|
| `select()` | Bitmap mọi fd quan tâm | Hỏi từng fd, gắn rồi gỡ khỏi wait queue của từng socket | fd phải nhỏ hơn `FD_SETSIZE`, 1024 |
| `poll()` | Mảng mọi fd quan tâm | Như `select()` | Không giới hạn số fd |
| `epoll` | Không gì, fd được đăng ký một lần bằng `epoll_ctl()` | Trả các fd đã nằm sẵn trong danh sách sẵn sàng | Không giới hạn số fd |

</div>

Với `select()` và `poll()`, mỗi lần chờ tốn thời gian tỉ lệ với số fd, dù chỉ một fd có việc. Epoll gắn một callback vào mỗi socket một lần. Khi socket đánh thức các thread đang chờ nó, callback đưa socket vào danh sách sẵn sàng, và `epoll_wait()` chỉ duyệt danh sách đó. Trước khi trả một socket, `epoll_wait()` hỏi lại socket xem nó còn sẵn sàng không ([eventpoll.c](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c#L1730-L1732)). Mục 6 cho thấy hệ quả của bước hỏi lại này.

> `select()` với fd lớn hơn 1023 ghi ra ngoài bitmap. Một server mở nhiều file trước khi tạo socket có thể chạm giới hạn đó mà không hề hay biết ([select(2)](https://man7.org/linux/man-pages/man2/select.2.html)).

## 5. Level-triggered và edge-triggered

Phần `edge` của lab ở mục 3 cho laptop gửi 5000 byte, rồi đọc 1000 byte mỗi lần `epoll_wait()` báo. Lần chạy đầu dùng `EPOLLET`, lần sau dùng chế độ mặc định:

- **Level-triggered**: `epoll_wait()` trả về ngay ở mỗi lần gọi, chừng nào socket còn dữ liệu. Sau mỗi lần báo, epoll đưa socket trở lại danh sách sẵn sàng để lần sau hỏi lại ([eventpoll.c](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c#L1745-L1759)).
- **Edge-triggered**: lần thứ hai, `epoll_wait()` chờ hết 1 s và không báo gì, dù 4000 byte còn trong socket. Socket chỉ quay lại danh sách sẵn sàng khi nó đánh thức epoll một lần nữa, tức khi có dữ liệu mới. Laptop gửi thêm 1 byte thì `epoll_wait()` báo đúng một lần, rồi lại im.

> Hợp đồng của edge-triggered là: mỗi lần được báo, ứng dụng đọc (hay ghi) tới khi gặp `EAGAIN`. Bỏ sớm thì phần còn lại nằm im tới khi bên kia gửi thêm, và với một giao thức hỏi đáp, bên kia đang chờ câu trả lời nên sẽ không gửi gì nữa.

Edge-triggered tiết kiệm được những lần báo lặp lại, nên các runtime lớn dùng nó, kèm vòng đọc tới `EAGAIN`. Netpoller của Go đăng ký mọi socket với `EPOLLET` ([netpoll_epoll.go](https://github.com/golang/go/blob/go1.22.0/src/runtime/netpoll_epoll.go#L52-L54)). Server nhiều thread thường thêm `EPOLLONESHOT`, để mỗi socket chỉ được giao cho một thread mỗi lần, tới khi thread đó đăng ký lại.

## 6. Nhiều thread chờ một socket listen

Phần `herd` của lab cho tám thread cùng chờ một socket listen, trong khi laptop mở 100 kết nối cách nhau 10 ms. Lab thử ba cách chờ:

<div align="center">

| Cách chờ | Lần đánh thức | `accept()` thành công | `accept()` trả `EAGAIN` |
|:---|---:|---:|---:|
| `accept()` blocking | 100 | 100 | 0 |
| `epoll`, mỗi thread một epoll | 375 | 100 | 275 |
| `epoll` với `EPOLLEXCLUSIVE` | 108 | 100 | 8 |

</div>

- **`accept()` blocking chỉ đánh thức một thread.** Thread chờ `accept()` nằm trong wait queue của socket ở dạng exclusive, nên mỗi kết nối đánh thức đúng một thread ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L606-L649)).
- **Epoll đánh thức cả đàn (thundering herd).** Mỗi epoll là một chỗ chờ thường trong wait queue của socket, nên mỗi kết nối đánh thức cả tám. Những thread chạy kịp trước khi kết nối bị lấy mất thì quay về và gọi `accept()`, rồi phần lớn nhận `EAGAIN`. Những thread chạy chậm hơn thấy socket đã hết sẵn sàng ở bước hỏi lại (mục 4), nên ngủ tiếp. Trung bình 3.75 thread thức dậy cho mỗi kết nối.
- **`EPOLLEXCLUSIVE`, có từ Linux 4.5, gắn epoll vào wait queue ở dạng exclusive** ([eventpoll.c](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c#L1290-L1291)). Kernel chỉ đánh thức một hay vài epoll, nên số lần đánh thức gần bằng số kết nối.

Một cách khác là bỏ hẳn socket dùng chung: mỗi thread một socket listen trong cùng một nhóm `SO_REUSEPORT` ([reuseport.md](../reuseport/reuseport.md)). Không thread nào bị đánh thức thừa, nhưng kết nối được chia theo hash chứ không theo thread nào đang rảnh. Tài liệu nginx ghi rằng `accept_mutex`, cơ chế cũ của nó để các worker lần lượt nhận kết nối, không còn cần thiết khi có `EPOLLEXCLUSIVE` hay `reuseport` ([tài liệu nginx](https://nginx.org/en/docs/ngx_core_module.html#accept_mutex)).

## 7. Sai lầm thường gặp

1. **Dùng epoll edge-triggered mà không đọc tới `EAGAIN`.** Dữ liệu còn lại nằm im, và kết nối treo (mục 5).
2. **Dùng socket blocking với `poll()` hay `epoll`.** Socket báo sẵn sàng rồi lời gọi vẫn chặn, khi thread khác đọc mất dữ liệu hay khi datagram bị bỏ (mục 3).
3. **Coi `POLLOUT` là đủ chỗ cho cả buffer.** `send()` non-blocking có thể chỉ chép một phần ([send.md](../send/send.md) mục 2) (mục 3).
4. **Bỏ qua `POLLRDHUP`, `POLLHUP` và `POLLERR`.** Bên kia đã đóng hay kết nối đã lỗi, và vòng lặp đọc mãi một socket chết (mục 3).
5. **Cho nhiều thread chờ cùng một socket listen bằng epoll thường.** Mỗi kết nối đánh thức nhiều thread. Dùng `EPOLLEXCLUSIVE` hay `SO_REUSEPORT` (mục 6).
6. **Dùng `select()` trong process có nhiều fd.** fd từ 1024 trở lên làm hỏng bộ nhớ. Dùng `poll()` hay `epoll` (mục 4).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Socket non-blocking | `socket(..., SOCK_NONBLOCK)`, `accept4(..., SOCK_NONBLOCK)`, hay `fcntl(fd, F_SETFL, O_NONBLOCK)` |
| Một lời gọi không chặn | `send()` hay `recv()` với `MSG_DONTWAIT` |
| Đọc được | Có ít nhất `SO_RCVLOWAT` byte, đã nhận FIN, có lỗi, hay hàng accept có kết nối |
| Ghi được | TCP: chỗ trống ít nhất bằng nửa phần đang dùng. UDP: bộ đệm gửi dưới một nửa |
| Bên kia đã `shutdown(SHUT_WR)` | `POLLRDHUP`, hay `EPOLLRDHUP` |
| Edge-triggered | `EPOLLET`, đọc hay ghi tới `EAGAIN` mỗi lần được báo |
| Một thread mỗi lần cho một socket | `EPOLLONESHOT`, rồi `epoll_ctl(EPOLL_CTL_MOD)` để bật lại |
| Nhiều thread chờ một socket listen | `EPOLLEXCLUSIVE`, hay mỗi thread một socket với `SO_REUSEPORT` |

</div>

- Sẵn sàng nghĩa là lời gọi tiếp theo không phải chờ, không có nghĩa là nó sẽ thành công.
- Edge-triggered chỉ báo thay đổi, nên mỗi lần được báo phải làm tới `EAGAIN`.
- Nhiều thread chờ chung một thứ thì cần một cơ chế chỉ đánh thức một thread.

## 9. Nguồn tham khảo

- J. Baron, *epoll: add EPOLLEXCLUSIVE flag*, LWN.net, 2015. [lwn.net](https://lwn.net/Articles/667087/)
- Linux v6.8: [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c), [`net/core/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`include/net/inet_connection_sock.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/inet_connection_sock.h), [`net/ipv4/inet_connection_sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c), [`fs/eventpoll.c`](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c).
- Man page [poll(2)](https://man7.org/linux/man-pages/man2/poll.2.html), [select(2)](https://man7.org/linux/man-pages/man2/select.2.html), [epoll(7)](https://man7.org/linux/man-pages/man7/epoll.7.html), [epoll_ctl(2)](https://man7.org/linux/man-pages/man2/epoll_ctl.2.html) (`EPOLLET`, `EPOLLONESHOT`, `EPOLLEXCLUSIVE`), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_RCVLOWAT`, `SO_RCVTIMEO`, `SO_SNDTIMEO`).
- nginx, [tài liệu `accept_mutex`](https://nginx.org/en/docs/ngx_core_module.html#accept_mutex). Go 1.22, [`src/runtime/netpoll_epoll.go`](https://github.com/golang/go/blob/go1.22.0/src/runtime/netpoll_epoll.go).
