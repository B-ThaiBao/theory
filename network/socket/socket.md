# Socket (network socket)

> Đọc sau [tcp.md](../transport/tcp/tcp.md) và [udp.md](../transport/udp/udp.md). Hai note đó nói về giao thức. Note này và chín note con nói về socket, thứ ứng dụng dùng để gọi tới hai giao thức đó qua kernel. Các note con đi theo vòng đời của một socket:
>
> 1. [port.md](port/port.md): `bind()`, port tạm, và khi nào hai socket dùng chung được một port.
> 2. [reuseport.md](reuseport/reuseport.md): nhiều socket chia nhau kết nối hay datagram của một port với `SO_REUSEPORT`.
> 3. [connect.md](connect/connect.md): `connect()` của TCP và của UDP, blocking và non-blocking.
> 4. [accept.md](accept/accept.md): `listen()`, hai hàng đợi của socket listen, và `accept()`.
> 5. [send.md](send/send.md): bộ đệm gửi, lúc `send()` trả về và lúc nó bị chặn.
> 6. [receive.md](receive/receive.md): bộ đệm nhận, thứ `recv()` trả về, và dữ liệu bị bỏ khi ứng dụng đọc chậm.
> 7. [poll.md](poll/poll.md): socket non-blocking, `poll()`, `epoll`, và lúc socket được coi là đọc được hay ghi được.
> 8. [error.md](error/error.md): lỗi đi tới ứng dụng bằng đường nào, `IP_RECVERR` và hàng đợi lỗi.
> 9. [close.md](close/close.md): `close()`, `shutdown()`, và socket dùng chung giữa nhiều fd.
>
> Điều đáng ngạc nhiên nhất: server đã thoát mà port của nó vẫn ở trạng thái LISTEN. Client vẫn `connect()` thành công, gửi được dữ liệu, rồi chờ mãi không có câu trả lời. Một process con mà server chạy trước khi thoát đã thừa hưởng (inherit) socket listen (mục 3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Socket là chỗ nối giữa ứng dụng và tầng transport trong kernel. Ứng dụng chỉ cầm một file descriptor, còn kernel giữ phía sau ba lớp đối tượng: file, socket và phần của giao thức. Cùng một lời gọi như `connect()` hay `close()`, TCP và UDP làm những việc khác hẳn nhau. Socket chỉ đóng khi fd cuối cùng trỏ tới nó được đóng.

- **Là gì**: đối tượng trong kernel mà ứng dụng dùng để gửi và nhận dữ liệu qua mạng, truy cập qua một file descriptor như file thường.
- **Để làm gì**: cho mọi giao thức một API chung, API socket của BSD mà POSIX chuẩn hóa. Cùng `send()` và `recv()` dùng được cho TCP, UDP, Unix socket hay raw socket.
- **Vì sao cần hiểu riêng lớp socket**: phần lớn sự cố mạng mà ứng dụng gặp nằm ở lớp này, không nằm trong giao thức. Port bận sau khi khởi động lại, `send()` bị chặn, dữ liệu mất khi đọc chậm, kết nối treo sau `close()` đều là hành vi của socket.

## 2. Năm lời gọi trên TCP và UDP

Lab dưới đây dùng mạng văn phòng của [ip.md](../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều, nên RTT giữa laptop và web server là 20 ms. Laptop gọi năm hàm `socket()`, `connect()`, `send()`, `recv()` và `close()` trên một socket TCP, rồi đúng năm hàm đó trên một socket UDP. Mỗi lời gọi cách lời gọi trước 100 ms, và chương trình in thời gian của từng lời gọi. Trên web server, cả port TCP 8080 lẫn port UDP 5000 đều trả lời "hello" bằng "hi".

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
// The same five calls on a TCP socket and on a UDP socket, and how long each
// one takes. "server" runs on the web server: a TCP socket on port 8080 and a
// UDP socket on port 5000 both answer "hello" with "hi". "client" runs on the
// laptop and makes each call 100 ms after the previous one, so that the
// frames of each call stand apart in a capture.
//   g++ -std=c++17 -O2 -Wall -Wextra calls.cpp -o calls
//   ./calls server, then ./calls client
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

template <class F>
static long timed(const char* proto, const char* call, F f) {   // wait 100 ms, then run and time one call
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto t0 = std::chrono::steady_clock::now();
    long r = f();
    std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - t0;
    printf("   %s %-9s returns %ld after %4.1f ms\n", proto, call, r, ms.count());
    return r;
}

static void client(const char* proto, int type, int port) {
    sockaddr_in web = address("198.51.100.10", port);
    char buf[16];
    int fd = timed(proto, "socket()", [&] { return socket(AF_INET, type, 0); });
    timed(proto, "connect()", [&] { return connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web); });
    timed(proto, "send()", [&] { return send(fd, "hello", 5, 0); });
    timed(proto, "recv()", [&] { return recv(fd, buf, sizeof buf, 0); });
    timed(proto, "close()", [&] { return close(fd); });
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "client")) {
        client("TCP", SOCK_STREAM, 8080);
        client("UDP", SOCK_DGRAM, 5000);
        return 0;
    }
    int one = 1, tcp = socket(AF_INET, SOCK_STREAM, 0), udp = socket(AF_INET, SOCK_DGRAM, 0);
    setsockopt(tcp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in t = address("0.0.0.0", 8080), u = address("0.0.0.0", 5000);
    bind(tcp, reinterpret_cast<sockaddr*>(&t), sizeof t);
    listen(tcp, 16);
    bind(udp, reinterpret_cast<sockaddr*>(&u), sizeof u);
    char buf[16];
    int conn = accept(tcp, nullptr, nullptr);
    while (recv(conn, buf, sizeof buf, 0) > 0) send(conn, "hi", 2, 0);   // until the laptop closes
    close(conn);
    sockaddr_in from{};
    socklen_t len = sizeof from;
    recvfrom(udp, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
    sendto(udp, "hi", 2, 0, reinterpret_cast<sockaddr*>(&from), len);
}
```

```bash
#!/bin/bash
# The network of office.sh, with 10 ms of delay each way between the router
# and the ISP. The laptop runs the client of calls.cpp against the server on
# the web server. Frames on the laptop are saved in calls.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash calls.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null   # fill the ARP caches before the capture
ip netns exec web ./calls server & server=$!
./capture laptop:eth0 1500 calls.pcap & capture=$!
sleep 0.2
ip netns exec laptop ./calls client
wait $server $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra calls.cpp -o calls
unshare --user --map-root-user --net --mount bash calls.sh
# ->    TCP socket()  returns 3 after  0.0 ms
# ->    TCP connect() returns 0 after 20.6 ms
# ->    TCP send()    returns 5 after  0.1 ms
# ->    TCP recv()    returns 2 after  0.0 ms
# ->    TCP close()   returns 0 after  0.1 ms
# ->    UDP socket()  returns 3 after  0.0 ms
# ->    UDP connect() returns 0 after  0.0 ms
# ->    UDP send()    returns 5 after  0.1 ms
# ->    UDP recv()    returns 2 after  0.0 ms
# ->    UDP close()   returns 0 after  0.0 ms
```

</details>

Hình dưới là capture ở laptop trong lúc chạy năm lời gọi:

<p align="center">
  <img src="images/socket_calls.svg" alt="Cửa sổ Wireshark mở calls.pcap với 12 frame. Frame 1 đến 3 là SYN, SYN-ACK và ACK giữa 192.168.1.10 port 46748 và 198.51.100.10 port 8080, frame 2 tới sau 20 ms. Frame 4 là dữ liệu 5 byte từ laptop ở giây 0.12, frame 5 là ACK, frame 6 là dữ liệu 2 byte từ web server, frame 7 là ACK. Frame 8 và 9 là FIN của laptop ở giây 0.32 và FIN của web server, frame 10 là ACK. Frame 11 là datagram UDP 5 byte từ port 41314 tới port 5000 ở giây 0.62, frame 12 là datagram 2 byte trả lời sau 20 ms">
</p>

Bảng dưới ghép từng lời gọi với các frame của nó:

<div align="center">

| Lời gọi | TCP | UDP |
|:---|:---|:---|
| `socket()` | Không frame nào | Không frame nào |
| `connect()` | Frame 1-3: SYN, SYN-ACK, ACK. Lời gọi chờ 20.6 ms, đúng một RTT | Không frame nào, lời gọi trả về ngay |
| `send()` | Frame 4, rồi ACK ở frame 5 | Frame 11 |
| `recv()` | Không frame nào. "hi" ở frame 6 đã chờ sẵn trong kernel | Không frame nào. "hi" ở frame 12 đã chờ sẵn |
| `close()` | Frame 8-10: FIN của laptop, FIN của web server, ACK | Không frame nào |

</div>

Bốn điều rút ra từ bảng:

- **Chỉ `connect()` của TCP phải chờ mạng.** Nó trả về khi SYN-ACK tới, tức sau đúng một RTT. `connect()` của UDP chỉ ghi địa chỉ đích vào socket, không gửi gì ([connect.md](connect/connect.md)).
- **`send()` trả về khi dữ liệu đã vào kernel, không chờ bên kia nhận.** Cả hai lần `send()` đều mất 0.1 ms, trong khi frame cần 10 ms mới tới web server ([send.md](send/send.md)).
- **`recv()` chỉ chờ khi chưa có dữ liệu.** Câu trả lời tới sau 20 ms và nằm trong hàng đợi nhận (receive queue) của socket, nên `recv()` gọi 100 ms sau `send()` trả về ngay ([receive.md](receive/receive.md)).
- **`close()` không chờ FIN.** `close()` của TCP trả về sau 0.1 ms, và kernel tự trao đổi FIN sau đó. `close()` của UDP không gửi gì cả ([close.md](close/close.md)).

## 3. Socket và file descriptor

`socket()` trả về một file descriptor (fd), giống `open()`. Đằng sau fd là ba đối tượng trong kernel ([socket.c](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L462-L500)):

- **`struct file`** là phần mà VFS thấy. `read()`, `write()`, `poll()` và `close()` trên socket đi qua bảng `socket_file_ops` của nó, như với mọi file ([socket.c](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L154-L171)).
- **`struct socket`** là lớp socket. Nó giữ bảng `proto_ops` của loại socket, và `bind()`, `connect()`, `listen()`, `accept()` đi qua bảng này: `inet_stream_ops` cho TCP, `inet_dgram_ops` cho UDP ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1051-L1111)).
- **`struct sock`** là phần của giao thức: địa chỉ, port, trạng thái, hàng đợi, bộ đệm và lỗi đang chờ báo. Con trỏ `sk_prot` của nó trỏ tới code của giao thức, `tcp_prot` hay `udp_prot` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1151-L1185)).

Hình dưới là ba lớp đó với socket listen của lab ở cuối mục này:

<p align="center">
  <img src="images/socket_layers.svg" alt="Sơ đồ năm tầng từ trên xuống. Trên cùng là process server và process sleep, mỗi process có fd 3, hai mũi tên cùng trỏ xuống một struct file với f_count bằng 2 và f_op là socket_file_ops. Từ struct file, private_data trỏ xuống struct socket với ops là inet_stream_ops. Từ đó sk trỏ xuống struct sock với sk_prot là tcp_prot và trạng thái LISTEN, giữ địa chỉ, port, hàng đợi, bộ đệm và lỗi. Cuối cùng sk_prot trỏ tới code của TCP. Cột chú thích bên phải giải thích từng tầng, và ghi rằng socket UDP dùng inet_dgram_ops và udp_prot">
</p>

Vì socket là file, nó theo đúng quy tắc của file:

- **`fork()` chép bảng fd.** Process con nhận bản sao bảng fd của process cha, và mỗi file mở được tăng một tham chiếu ([file.c](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L382-L385)).
- **`exec()` giữ nguyên fd.** Chương trình mới vẫn có mọi fd của chương trình cũ, trừ fd mang cờ close-on-exec ([file.c](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L822-L850)).
- **`close()` chỉ bỏ một tham chiếu.** Socket chỉ thật sự đóng khi tham chiếu cuối cùng mất ([file_table.c](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L425-L427)). Lúc đó kernel mới gọi `sock_close` ([file_table.c](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L375-L376)), rồi tới hàm `close` của giao thức ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L412-L440)).

Lab dưới đây cho thấy hậu quả. Server trên web server mở socket listen ở port 8080, chạy một helper (`sleep 60`) như một daemon chạy script, rồi thoát như bị crash. Script kiểm port 8080 bằng `ss`, cho laptop thử dịch vụ, rồi khởi động lại server. Lần chạy thứ hai mở socket với cờ `SOCK_CLOEXEC`. Lab dùng lại `office.sh` ở mục 2.

<details>
<summary>Code</summary>

```cpp
// A helper process that keeps the listening socket of a dead server.
// "serve" runs on the web server: it listens on port 8080, starts a helper
// (sleep 60) the way a daemon runs a script, prints what fd 3 of the helper
// points to, and exits as if it crashed. "serve cloexec" opens the socket
// with SOCK_CLOEXEC. "client" runs on the laptop: it connects to port 8080,
// sends "hello" and waits at most 2 s for an answer.
//   g++ -std=c++17 -O2 -Wall -Wextra inherit.cpp -o inherit
//   ./inherit serve [cloexec], ./inherit client
#include <arpa/inet.h>
#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

extern char** environ;

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in web{};
    web.sin_family = AF_INET;
    web.sin_port = htons(8080);
    auto addr = reinterpret_cast<sockaddr*>(&web);

    if (!strcmp(argv[1], "client")) {
        inet_pton(AF_INET, "198.51.100.10", &web.sin_addr);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        timeval two{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &two, sizeof two);
        if (connect(fd, addr, sizeof web) < 0) {
            printf("   connect() fails: %s\n", strerror(errno));
            return 0;
        }
        printf("   connect() returns 0\n");
        send(fd, "hello", 5, 0);
        char buf[16];
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n > 0) printf("   answer \"%.*s\"\n", static_cast<int>(n), buf);
        else printf("   no answer after 2 s: %s\n", strerror(errno));
        return 0;
    }

    bool cloexec = argc > 2 && !strcmp(argv[2], "cloexec");
    int one = 1, fd = socket(AF_INET, SOCK_STREAM | (cloexec ? SOCK_CLOEXEC : 0), 0);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, addr, sizeof web) < 0) {
        printf("   bind() fails: %s\n", strerror(errno));
        return 1;
    }
    listen(fd, 16);
    struct stat st;
    fstat(fd, &st);
    printf("   server: fd %d -> socket:[%lu]\n", fd, static_cast<unsigned long>(st.st_ino));

    pid_t pid;
    char sleep_[] = "sleep", sixty[] = "60";
    char* args[] = {sleep_, sixty, nullptr};
    posix_spawnp(&pid, "sleep", nullptr, nullptr, args, environ);   // returns once sleep has been exec'd
    char link[64] = {};
    std::string path = "/proc/" + std::to_string(pid) + "/fd/" + std::to_string(fd);
    if (readlink(path.c_str(), link, sizeof link - 1) > 0) printf("   helper: fd %d -> %s\n", fd, link);
    else printf("   helper: no fd %d\n", fd);
    printf("   server exits\n");
}
```

```bash
#!/bin/bash
# The network of office.sh. The server of inherit.cpp on the web server
# starts a helper and exits, once without and once with SOCK_CLOEXEC. After
# each run, ss shows what still listens on port 8080, the laptop tries the
# service, and the server is started again. Needs no root:
#   unshare --user --map-root-user --net --mount bash inherit.sh
. ./office.sh
for mode in "" cloexec; do
    echo "== ./inherit serve${mode:+ $mode}"
    ip netns exec web ./inherit serve $mode
    echo "== ss -ltne on the web server"
    ip netns exec web ss -ltnHe 'sport = :8080' 2>/dev/null |
        awk '{for (i = 1; i <= NF; i++) if ($i ~ /^ino:/) ino = $i; print "   " $1, $4, ino} END {if (!NR) print "   nothing listens on port 8080"}'
    echo "== laptop: ./inherit client"
    ip netns exec laptop ./inherit client
    echo "== restart: ./inherit serve${mode:+ $mode}"
    ip netns exec web ./inherit serve $mode || true
    kill $(ip netns pids web) 2>/dev/null || true   # the helpers left behind
    sleep 0.5
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra inherit.cpp -o inherit
unshare --user --map-root-user --net --mount bash inherit.sh
# -> == ./inherit serve
# ->    server: fd 3 -> socket:[1464763]
# ->    helper: fd 3 -> socket:[1464763]
# ->    server exits
# -> == ss -ltne on the web server
# ->    LISTEN 0.0.0.0:8080 ino:1464763
# -> == laptop: ./inherit client
# ->    connect() returns 0
# ->    no answer after 2 s: Resource temporarily unavailable
# -> == restart: ./inherit serve
# ->    bind() fails: Address already in use
# -> == ./inherit serve cloexec
# ->    server: fd 3 -> socket:[1466617]
# ->    helper: no fd 3
# ->    server exits
# -> == ss -ltne on the web server
# ->    nothing listens on port 8080
# -> == laptop: ./inherit client
# ->    connect() fails: Connection refused
# -> == restart: ./inherit serve cloexec
# ->    server: fd 3 -> socket:[1453691]
# ->    helper: no fd 3
# ->    server exits
```

</details>

- **Không có `SOCK_CLOEXEC`, helper giữ socket listen.** fd 3 của `sleep` trỏ tới đúng `socket:[1464763]` của server, và `ss` vẫn thấy port 8080 ở trạng thái LISTEN với cùng inode.
- **Client `connect()` được nhưng không ai trả lời.** Kernel tự bắt tay thay cho socket listen, nên `connect()` trả về 0 ([accept.md](accept/accept.md)). Không process nào gọi `accept()`, nên "hello" nằm yên trong kernel của web server, và client chờ hết 2 s.
- **Server mới không `bind()` được.** Port vẫn thuộc socket listen cũ, và `SO_REUSEADDR` không cho bind chung port với một socket đang LISTEN ([port.md](port/port.md)).
- **Có `SOCK_CLOEXEC`, `exec()` đóng fd 3 trong helper.** Server thoát là socket đóng. Client nhận `Connection refused` ngay, và server khởi động lại được.

> Mở mọi socket với `SOCK_CLOEXEC`, và nhận kết nối bằng `accept4(..., SOCK_CLOEXEC)`, trừ khi chủ ý chuyển socket cho process con. Đặt cờ bằng `fcntl(FD_CLOEXEC)` sau `socket()` vẫn để hở một khoảng: thread khác có thể `fork()` rồi `exec()` đúng giữa hai lời gọi.

Các phần mềm lớn đều xử lý chuyện này, theo hai hướng ngược nhau:

- Go mở mọi socket với `SOCK_NONBLOCK | SOCK_CLOEXEC` ([sock_cloexec.go](https://github.com/golang/go/blob/go1.22.0/src/net/sock_cloexec.go#L18-L21)).
- Python 3.4 đổi mặc định để mọi fd mới đều không được thừa hưởng ([PEP 446](https://peps.python.org/pep-0446/)). Lý do được nêu chính là fd rò sang process con.
- nginx thừa hưởng socket một cách chủ ý khi nâng cấp binary. Master ghi số fd của các socket listen vào biến môi trường `NGINX`, rồi chạy binary mới ([nginx.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/core/nginx.c#L720-L740)). Binary mới đọc biến đó và dùng tiếp các socket ([nginx.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/core/nginx.c#L460-L515)), nên port không lúc nào đóng.
- systemd mở sẵn socket listen rồi giao cho service ở fd 3 ([sd_listen_fds(3)](https://www.freedesktop.org/software/systemd/man/latest/sd_listen_fds.html)). Trong lúc service khởi động lại, socket vẫn mở, nên kết nối mới nằm chờ trong kernel thay vì bị từ chối.

## 4. Loại socket

Ba tham số của `socket(domain, type, protocol)` chọn giao thức, và qua đó chọn bảng `proto_ops` cùng code phía sau:

<div align="center">

| Lời gọi | Giao thức | Gặp ở đâu |
|:---|:---|:---|
| `socket(AF_INET, SOCK_STREAM, 0)` | TCP qua IPv4 | Mọi note con |
| `socket(AF_INET, SOCK_DGRAM, 0)` | UDP qua IPv4 | Mọi note con |
| `socket(AF_INET6, SOCK_STREAM, 0)` | TCP qua IPv6, nhận cả IPv4 nếu không đặt `IPV6_V6ONLY` | Note IPv6 sẽ ở `network/network/ipv6/` |
| `socket(AF_INET, SOCK_RAW, IPPROTO_UDP)` | Ứng dụng tự dựng header UDP, kernel thêm header IP | Lab của [checksum.md](../transport/udp/checksum/checksum.md) mục 4 |
| `socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)` | ICMP echo không cần raw socket, nếu group của user nằm trong `net.ipv4.ping_group_range` | `ping` của iputils |
| `socket(AF_PACKET, SOCK_RAW, ...)` | Frame Ethernet nguyên vẹn | Chương trình `capture` của các lab |
| `socket(AF_UNIX, SOCK_STREAM, 0)` | Giữa các process trên cùng máy, không qua mạng | [socket.md của IPC](../../multithread/process/ipc/socket/socket.md) |
| `socket(AF_NETLINK, ...)` | Message giữa process và kernel | `ss` và `ip` |

</div>

Tham số `type` còn nhận hai cờ: `SOCK_NONBLOCK` để mọi lời gọi trả về ngay thay vì chờ ([poll.md](poll/poll.md)), và `SOCK_CLOEXEC` ở mục 3 ([socket.c](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L1701-L1716)).

Bảng `proto_ops` giải thích vì sao vài lời gọi chỉ có nghĩa với TCP. `inet_dgram_ops` của UDP đặt `listen` và `accept` thành `sock_no_listen` và `sock_no_accept` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1092-L1097)), nên `listen()` trên socket UDP trả `EOPNOTSUPP`. UDP không có kết nối để nhận.

## 5. Sai lầm thường gặp

1. **Mở socket không có `SOCK_CLOEXEC` trong process có chạy chương trình khác.** Process con giữ socket, nên port vẫn bận và client treo (mục 3).
2. **Coi `connect()` thành công là có ứng dụng đang chờ.** Kernel bắt tay thay cho socket listen, kể cả khi không process nào gọi `accept()` (mục 3).
3. **Coi `send()` trả về là bên kia đã nhận.** Nó chỉ nói dữ liệu đã vào kernel của máy gửi (mục 2).
4. **Nghĩ `close()` luôn đóng kết nối.** Còn fd khác trỏ tới socket, do `dup()` hay `fork()`, thì kết nối vẫn mở (mục 3).
5. **Đo đường tới server bằng `connect()` của UDP.** Nó không gửi gì, nên thành công cả khi server không tồn tại (mục 2).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Xem fd nào của process là socket | `ls -l /proc/<pid>/fd`, dòng `socket:[inode]` |
| Tìm process đang giữ một port | `ss -ltnp 'sport = :8080'` |
| Xem inode của socket | `ss -e`, cột `ino:` |
| Không cho process con thừa hưởng socket | `socket(..., SOCK_CLOEXEC)`, `accept4(..., SOCK_CLOEXEC)` |
| Lời gọi phải chờ mạng | `connect()` của TCP chờ một RTT, `recv()` chờ khi chưa có dữ liệu |
| Lời gọi không gửi frame nào | `socket()`, `bind()`, `connect()` của UDP, `close()` của UDP |

</div>

Option nào nằm ở note nào:

<div align="center">

| Option | Note |
|:---|:---|
| `SO_REUSEADDR`, `IP_BIND_ADDRESS_NO_PORT`, `IP_FREEBIND` | [port.md](port/port.md) |
| `SO_REUSEPORT` | [reuseport.md](reuseport/reuseport.md) |
| `SO_SNDBUF`, `SO_SNDTIMEO`, `TCP_NOTSENT_LOWAT` | [send.md](send/send.md) |
| `SO_RCVBUF`, `SO_RCVTIMEO`, `SO_RCVLOWAT` | [receive.md](receive/receive.md) |
| `SO_ERROR`, `IP_RECVERR` | [error.md](error/error.md) |
| `SO_LINGER` | [close.md](close/close.md), [connection.md](../transport/tcp/connection/connection.md) |
| `TCP_NODELAY`, `TCP_CORK` | [nagle.md](../transport/tcp/nagle/nagle.md) |
| `SO_KEEPALIVE`, `TCP_USER_TIMEOUT` | [keepalive.md](../transport/tcp/keepalive/keepalive.md) |

</div>

- Mỗi socket là một file: fd, `struct file`, `struct socket`, rồi `struct sock` của giao thức.
- Cùng một lời gọi, TCP và UDP có thể gửi ba frame hoặc không gửi gì.
- Socket sống tới khi fd cuối cùng trỏ tới nó được đóng, ở bất kỳ process nào.

## 7. Nguồn tham khảo

- W. R. Stevens, B. Fenner, A. M. Rudoff, *UNIX Network Programming, Volume 1: The Sockets Networking API*, 3rd ed., Addison-Wesley, 2003. [informit.com](https://www.informit.com/store/unix-network-programming-volume-1-the-sockets-networking-9780131411555)
- The Open Group, POSIX.1-2017, [socket()](https://pubs.opengroup.org/onlinepubs/9699919799/functions/socket.html), [close()](https://pubs.opengroup.org/onlinepubs/9699919799/functions/close.html).
- V. Stinner, PEP 446, *Make newly created file descriptors non-inheritable*. [peps.python.org](https://peps.python.org/pep-0446/)
- Linux v6.8: [`net/socket.c`](https://github.com/torvalds/linux/blob/v6.8/net/socket.c), [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c), [`fs/file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file.c), [`fs/file_table.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c).
- Man page [socket(2)](https://man7.org/linux/man-pages/man2/socket.2.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html), [fork(2)](https://man7.org/linux/man-pages/man2/fork.2.html), [execve(2)](https://man7.org/linux/man-pages/man2/execve.2.html), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html), [sd_listen_fds(3)](https://www.freedesktop.org/software/systemd/man/latest/sd_listen_fds.html).
