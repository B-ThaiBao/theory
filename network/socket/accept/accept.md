# Hàng đợi của socket listen (listen và accept)

> Đọc sau [connect.md](../connect/connect.md) mục 2 và [connection.md](../../transport/tcp/connection/connection.md) mục 2.1 về bắt tay ba bước. Note này nói về phía server: `listen()` tạo ra những hàng đợi nào, chuyện gì xảy ra khi ứng dụng gọi `accept()` không kịp, và socket do `accept()` trả về mang theo gì từ socket listen. Chia kết nối cho nhiều socket listen nằm ở [reuseport.md](../reuseport/reuseport.md). Nhiều thread cùng chờ một socket listen nằm ở [poll.md](../poll/poll.md).
>
> Điều đáng ngạc nhiên nhất: client `connect()` thành công sau một RTT, gửi request, rồi chờ 3.8 s mới có câu trả lời, trong khi server chỉ chậm `accept()` 3 s. Hàng đợi của socket listen đã đầy, nên server lặng lẽ bỏ ACK cuối của bắt tay, rồi bỏ luôn request mà client tưởng đã gửi tới (mục 3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Kernel của server tự bắt tay với client, không cần ứng dụng. Kết nối đang bắt tay nằm trong hàng SYN, kết nối đã bắt tay xong nằm trong hàng accept, và `accept()` chỉ lấy kết nối đầu hàng accept ra. Hàng accept giữ tối đa backlog + 1 kết nối, với backlog bị chặn ở `net.core.somaxconn`. Khi hàng đầy, kernel bỏ cả SYN mới lẫn ACK cuối, và client chỉ thấy độ trễ tăng từng giây.

- **Là gì**: `listen()` biến socket thành socket listen, kèm hai hàng đợi do kernel giữ. `accept()` lấy một kết nối đã sẵn sàng và trả về một socket mới cho nó.
- **Để làm gì**: để client kết nối được cả lúc ứng dụng đang bận. Kết nối chờ trong kernel thay vì bị từ chối.
- **Vì sao phải canh hàng đợi**: hàng đầy không sinh lỗi nào ở server. Hai bộ đếm tăng, còn client thì chậm đi theo lịch gửi lại của TCP, từng giây một.

## 2. Hai hàng đợi

Hình dưới là đường đi của một kết nối qua socket listen:

<p align="center">
  <img src="images/accept_queues.svg" alt="Sơ đồ ngang. Client gửi SYN tới hàng SYN, nơi kernel giữ request sock ở trạng thái SYN-RECV, trả SYN-ACK và gửi lại sau 1, 2, 4 giây. ACK cuối chuyển kết nối sang hàng accept, nơi socket con ở trạng thái ESTAB, nhận và ACK dữ liệu của client, giữ tối đa backlog cộng 1 socket. accept của ứng dụng lấy socket đầu hàng. Hai khối đỏ bên dưới: hàng accept đầy thì bỏ SYN, client gửi lại sau 1 giây; hàng accept đầy thì bỏ ACK cuối, client tưởng đã kết nối và gửi dữ liệu, dữ liệu đó cũng bị bỏ. Cả hai đều tăng ListenOverflows và ListenDrops">
</p>

- **Hàng SYN** giữ các request sock, mỗi cái cho một kết nối đã nhận SYN và đã trả SYN-ACK. Kernel gửi lại SYN-ACK nếu ACK cuối không tới, tối đa `tcp_synack_retries` lần, mặc định 5 ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L3412)).
- **Hàng accept** giữ các socket con đã bắt tay xong, ở trạng thái ESTABLISHED. Kết nối trong hàng này đã nhận và ACK được dữ liệu của client, dù ứng dụng chưa gọi `accept()`.

Tham số `backlog` của `listen()` bị chặn ở `net.core.somaxconn` ([socket.c](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L1875-L1877)), mặc định 4096 từ Linux 5.4 ([net_namespace.c](https://github.com/torvalds/linux/blob/v6.8/net/core/net_namespace.c#L374)). Hàng accept bị coi là đầy khi số kết nối trong đó lớn hơn backlog ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L1004-L1007)), nên nó giữ được backlog + 1 kết nối. Hàng SYN cũng dùng backlog làm giới hạn ([inet_connection_sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/inet_connection_sock.h#L284-L287)). Khi hàng SYN đầy, thường do SYN flood, kernel chuyển sang SYN cookie: nó trả SYN-ACK mà không giữ request sock nào ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L7115-L7119)).

`ss -ltn` in hai hàng số cho socket listen: Recv-Q là số kết nối đang nằm trong hàng accept, Send-Q là backlog ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L3792-L3793)). Recv-Q chạm Send-Q nghĩa là hàng đã đầy.

Mỗi server chọn backlog một kiểu. nginx dùng 511 trên Linux ([ngx_linux_config.h](https://github.com/nginx/nginx/blob/release-1.26.0/src/os/unix/ngx_linux_config.h#L111)). Go đọc thẳng `somaxconn` và dùng giá trị đó ([sock_linux.go](https://github.com/golang/go/blob/go1.22.0/src/net/sock_linux.go#L34-L54)). Redis mặc định 511, và in cảnh báo khi `somaxconn` nhỏ hơn, vì kernel sẽ lặng lẽ chặn con số đó ([server.c](https://github.com/redis/redis/blob/7.2.4/src/server.c#L2353-L2364)).

## 3. Khi hàng đợi đầy

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều, nên RTT là 20 ms. Web server nghe port 8080 với backlog 3, rồi bận 3.2 s mà không gọi `accept()`, như một server đang chạy một request nặng. Laptop mở tám kết nối non-blocking theo lịch cố định. Kết nối 4 và 5 gửi SYN cùng lúc, và kết nối nào xong bắt tay thì gửi "hello" ngay. Server trả "hi" khi đã `accept()`. Ở giây 1.5, script xem hai đầu bằng `ss`. Phần `options` ở cuối dùng cho mục 4.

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
// A listening socket whose queue fills up. "serve" runs on the web server:
// it listens on port 8080 with a backlog of 3, stays busy for 3.2 s without
// calling accept(), then accepts and answers every "hello" with "hi". It also
// listens on port 8090 with a backlog of 100000 and prints what it got.
// "client" runs on the laptop: eight non-blocking connections start at the
// times in START (ms), and each one sends "hello" as soon as it is connected.
// "options" shows which settings an accepted socket inherits.
//   g++ -std=c++17 -O2 -Wall -Wextra backlog.cpp -o backlog
//   ./backlog serve, then ./backlog client; ./backlog options
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
static const int START[8] = {0, 50, 100, 150, 150, 200, 250, 300};

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int listener(int port, int backlog, int flags = 0) {
    int fd = socket(AF_INET, SOCK_STREAM | flags, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, backlog);
    return fd;
}

static void serve() {
    int fd = listener(8080, 3), big = listener(8090, 100000);
    tcp_info info{};
    socklen_t len = sizeof info;
    getsockopt(big, IPPROTO_TCP, TCP_INFO, &info, &len);
    printf("   server: listen(fd, 100000) on port 8090 gives a backlog of %u\n", info.tcpi_sacked);
    std::this_thread::sleep_for(std::chrono::milliseconds(3200));     // busy, no accept()
    std::vector<pollfd> fds{{fd, POLLIN, 0}};
    auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end) {
        poll(fds.data(), fds.size(), 100);
        for (size_t i = 0; i < fds.size(); i++) {
            if (!(fds[i].revents & POLLIN)) continue;
            char buf[16];
            if (i == 0) fds.push_back({accept(fd, nullptr, nullptr), POLLIN, 0});
            else if (recv(fds[i].fd, buf, sizeof buf, 0) > 0) send(fds[i].fd, "hi", 2, 0);
        }
    }
}

static void client() {
    auto t0 = Clock::now();
    auto ms = [&] { return static_cast<long>(std::chrono::duration<double, std::milli>(Clock::now() - t0).count()); };
    std::vector<pollfd> fds(8, pollfd{-1, 0, 0});
    long connected[8] = {}, answered[8] = {};
    sockaddr_in web = address("198.51.100.10", 8080);
    int done = 0, started = 0;
    while (done < 8 && ms() < 8000) {
        while (started < 8 && ms() >= START[started]) {
            fds[started] = {socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), POLLOUT, 0};
            connect(fds[started].fd, reinterpret_cast<sockaddr*>(&web), sizeof web);
            started++;
        }
        poll(fds.data(), fds.size(), 5);
        for (int i = 0; i < 8; i++) {
            if (fds[i].revents & POLLOUT) {
                connected[i] = ms();
                send(fds[i].fd, "hello", 5, 0);
                fds[i].events = POLLIN;
            } else if (fds[i].revents & POLLIN) {
                char buf[16];
                recv(fds[i].fd, buf, sizeof buf, 0);
                answered[i] = ms();
                fds[i].events = 0;
                done++;
            }
        }
    }
    for (int i = 0; i < 8; i++)
        printf("   connection %d: SYN at %d ms, connect() done at %ld ms, answer at %ld ms\n", i + 1, START[i],
               connected[i], answered[i]);
}

static std::string settings(int fd) {
    int rcvbuf = 0, nodelay = 0, keepalive = 0;
    socklen_t len = sizeof(int);
    getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &len);
    getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, &len);
    getsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, &len);
    return "SO_RCVBUF " + std::to_string(rcvbuf) + ", TCP_NODELAY " + std::to_string(nodelay) + ", SO_KEEPALIVE " +
           std::to_string(keepalive) + ", O_NONBLOCK " + ((fcntl(fd, F_GETFL) & O_NONBLOCK) ? "yes" : "no") +
           ", FD_CLOEXEC " + ((fcntl(fd, F_GETFD) & FD_CLOEXEC) ? "yes" : "no");
}

static void options() {
    int fd = listener(9000, 16, SOCK_NONBLOCK), one = 1, size = 65536;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    printf("   listener: %s\n", settings(fd).c_str());
    sockaddr_in me = address("127.0.0.1", 9000);
    for (int i = 0; i < 2; i++)
        connect(socket(AF_INET, SOCK_STREAM, 0), reinterpret_cast<sockaddr*>(&me), sizeof me);
    printf("   accept(): %s\n", settings(accept(fd, nullptr, nullptr)).c_str());
    printf("   accept4(SOCK_NONBLOCK | SOCK_CLOEXEC): %s\n",
           settings(accept4(fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)).c_str());
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "serve")) serve();
    if (!strcmp(argv[1], "client")) client();
    if (!strcmp(argv[1], "options")) options();
}
```

```bash
#!/bin/bash
# The network of office.sh, with 10 ms of delay each way between the router
# and the ISP. The server of backlog.cpp stays busy for 3.2 s while the
# laptop opens eight connections, whose frames are saved in backlog.pcap. At
# 1.5 s, ss shows both ends; afterwards nstat shows the counters of the web
# server. Needs no root:
#   unshare --user --map-root-user --net --mount bash backlog.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null   # fill the ARP caches first
ip netns exec web ./backlog serve & server=$!
sleep 0.2
./capture laptop:eth0 5000 backlog.pcap & capture=$!
ip netns exec laptop ./backlog client > client.txt & client=$!
sleep 1.5
echo "== 1.5 s after the first SYN: ss -tan on the web server, port 8080"
ip netns exec web ss -tanH 'sport = :8080' | awk '{print "   " $1, "Recv-Q " $2, "Send-Q " $3}' | sort | uniq -c
echo "== ss -tan on the laptop, port 8080"
ip netns exec laptop ss -tanH 'dport = :8080' | awk '{print "   " $1}' | sort | uniq -c
wait $client $capture
echo "== client"
cat client.txt
wait $server
echo "== nstat on the web server"
ip netns exec web nstat -az TcpExtListenOverflows TcpExtListenDrops | sed 's/^/   /; s/ *$//'
echo "== ./backlog options"
ip netns exec web ./backlog options
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra backlog.cpp -o backlog
unshare --user --map-root-user --net --mount bash backlog.sh
# ->    server: listen(fd, 100000) on port 8090 gives a backlog of 4096
# -> == 1.5 s after the first SYN: ss -tan on the web server, port 8080
# ->       4    ESTAB Recv-Q 5 Send-Q 0
# ->       1    LISTEN Recv-Q 4 Send-Q 3
# ->       1    SYN-RECV Recv-Q 0 Send-Q 0
# -> == ss -tan on the laptop, port 8080
# ->       5    ESTAB
# ->       3    SYN-SENT
# -> == client
# ->    connection 1: SYN at 0 ms, connect() done at 20 ms, answer at 3008 ms
# ->    connection 2: SYN at 50 ms, connect() done at 70 ms, answer at 3008 ms
# ->    connection 3: SYN at 100 ms, connect() done at 122 ms, answer at 3008 ms
# ->    connection 4: SYN at 150 ms, connect() done at 174 ms, answer at 3008 ms
# ->    connection 5: SYN at 150 ms, connect() done at 174 ms, answer at 3796 ms
# ->    connection 6: SYN at 200 ms, connect() done at 3284 ms, answer at 3304 ms
# ->    connection 7: SYN at 250 ms, connect() done at 3348 ms, answer at 3369 ms
# ->    connection 8: SYN at 300 ms, connect() done at 3412 ms, answer at 3432 ms
# -> == nstat on the web server
# ->    #kernel
# ->    TcpExtListenOverflows           16                 0.0
# ->    TcpExtListenDrops               16                 0.0
# -> == ./backlog options
# ->    listener: SO_RCVBUF 131072, TCP_NODELAY 1, SO_KEEPALIVE 1, O_NONBLOCK yes, FD_CLOEXEC no
# ->    accept(): SO_RCVBUF 131072, TCP_NODELAY 1, SO_KEEPALIVE 1, O_NONBLOCK no, FD_CLOEXEC no
# ->    accept4(SOCK_NONBLOCK | SOCK_CLOEXEC): SO_RCVBUF 131072, TCP_NODELAY 1, SO_KEEPALIVE 1, O_NONBLOCK yes, FD_CLOEXEC yes
```

</details>

Dòng đầu cho thấy backlog 100000 bị chặn còn 4096. Ở giây 1.5, socket listen có Recv-Q 4 với backlog 3: hàng accept đã đầy. Bốn kết nối trong hàng đều ở ESTAB và đã giữ 5 byte "hello" chưa ai đọc. Kết nối 5 nằm ở SYN-RECV, trong khi phía laptop coi nó là ESTAB. Ba kết nối cuối vẫn ở SYN-SENT. Tám kết nối chia làm ba nhóm:

<div align="center">

| Kết nối | `connect()` xong | Có câu trả lời | Chuyện xảy ra |
|:---|---:|---:|:---|
| 1 tới 4 | 20 tới 174 ms | 3008 ms | Vào hàng accept, chờ server `accept()` |
| 5 | 174 ms | 3796 ms | Server bỏ ACK cuối và cả "hello" |
| 6 tới 8 | 3284 tới 3412 ms | 3304 tới 3432 ms | Server bỏ SYN, client gửi lại mỗi giây |

</div>

- **Kết nối 1 tới 4 chỉ chờ server.** Bắt tay xong trong một RTT, "hello" nằm sẵn trong socket con, và câu trả lời về ngay khi server `accept()` ở giây thứ 3.
- **Kết nối 6 tới 8 bị bỏ SYN** ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L7121-L7124)). Client gửi lại SYN mỗi giây theo lịch ở [connect.md](../connect/connect.md) mục 3, và lần gửi lại đầu tiên sau khi server rảnh thì thành công.
- **Kết nối 5 tệ nhất.** SYN của nó tới cùng lúc với SYN của kết nối 4, khi hàng accept còn một chỗ, nên cả hai được nhận. ACK của kết nối 4 lấp chỗ cuối, và ACK của kết nối 5 bị bỏ ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L1748-L1749), [tcp_minisocks.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_minisocks.c#L874-L877)). Client không biết điều đó: `connect()` đã thành công, và nó gửi "hello".

Hình dưới là mọi segment của kết nối 5:

<p align="center">
  <img src="images/accept_overflow.svg" alt="Cửa sổ Wireshark mở backlog.pcap với filter tcp.stream == 4. Frame 16, 19, 20 là SYN, SYN-ACK và ACK giữa 192.168.1.10 port 58868 và 198.51.100.10 port 8080 ở giây 0.13 đến 0.15. Frame 22 là hello 5 byte. Frame 27, 28, 29, 35 và 70 là hello được gửi lại ở giây 0.38, 0.60, 1.05, 1.96 và 3.76, nền đen chữ đỏ. Frame 31 và 48 là SYN-ACK được server gửi lại ở giây 1.21 và 3.25, mỗi lần laptop trả một Dup ACK ở frame 32 và 49. Frame 71 và 72 ở giây 3.78 là ACK cho hello và câu trả lời 2 byte của server, rồi tới FIN">
</p>

Server không trả gì cho "hello", nên client gửi lại nó với timeout nhân đôi: giây 0.38, 0.60, 1.05, 1.96, rồi 3.76. Server thì gửi lại SYN-ACK ở giây 1.21 và 3.25. Lần thứ hai tới lúc hàng accept đã có chỗ, nên ACK trả lời của client tạo được socket con. Nhưng "hello" chỉ tới server ở lần gửi lại lúc 3.76 s, nên câu trả lời về muộn hơn kết nối 1 tới 4 gần 0.8 s. Server càng bận lâu thì khoảng chênh này càng lớn, vì timeout gửi lại của client cứ nhân đôi.

Cả hai cách bỏ đều tăng `ListenOverflows` và `ListenDrops`, lab đếm được 16 lần. Server không thấy lỗi nào khác.

> Sysctl `net.ipv4.tcp_abort_on_overflow` đổi cách bỏ ACK cuối thành gửi RST cho client ([tcp_minisocks.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_minisocks.c#L874-L877)). Client nhận `ECONNRESET` ngay thay vì chờ. Mặc định là 0, vì một server chỉ chậm vài giây vẫn phục vụ được mọi client mà không làm hỏng kết nối nào.

Hàng đầy là dấu hiệu ứng dụng gọi `accept()` không kịp. Cách sửa đúng là để một thread hay một event loop chỉ lo `accept()`, rồi giao kết nối cho chỗ khác xử lý. Tăng backlog chỉ giúp chịu được những đợt kết nối dồn ngắn, và phải tăng cả `somaxconn` mới có tác dụng.

## 4. accept()

`accept()` lấy kết nối đầu hàng accept, theo thứ tự kết nối xong bắt tay ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L654-L684)). Hàng trống thì socket blocking chờ, tối đa `SO_RCVTIMEO`, còn socket non-blocking nhận `EAGAIN`. Nhiều thread cùng chờ `accept()` blocking trên một socket thì mỗi kết nối chỉ đánh thức một thread ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L606-L649)). Chờ bằng `poll()` hay `epoll` thì khác, và [poll.md](../poll/poll.md) nói về chuyện đó.

Socket do `accept()` trả về được tạo bằng cách chép socket listen ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2275-L2286)). Phần `options` của lab ở mục 3 đặt ba option trên socket listen, rồi xem socket do `accept()` và `accept4()` trả về:

- **Option của socket được chép.** `SO_RCVBUF`, `TCP_NODELAY` và `SO_KEEPALIVE` của socket listen có mặt trên cả hai socket mới. Đặt option trên socket listen trước `listen()` là đủ cho mọi kết nối của nó.
- **Cờ của fd thì không.** `O_NONBLOCK` và `FD_CLOEXEC` thuộc về fd, không thuộc về socket, nên `accept()` trả về một fd blocking và không có close-on-exec. `accept4()` nhận hai cờ đó ngay trong lời gọi, giống `socket()` ([socket.md](../socket.md) mục 3).

> Một server dùng event loop đặt socket listen non-blocking rồi gọi `accept()` thì nhận về socket blocking. Lần `recv()` đầu tiên trên socket đó có thể chặn cả event loop. Dùng `accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)`.

Option `TCP_DEFER_ACCEPT` của socket listen đẩy kết nối vào hàng accept chỉ khi dữ liệu đầu tiên của client đã tới. Với giao thức mà client nói trước, như HTTP, ứng dụng khỏi bị đánh thức cho một kết nối chưa có gì để đọc ([tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)).

## 5. Sai lầm thường gặp

1. **Tin rằng `connect()` thành công là server đã nhận kết nối.** Server có thể đã bỏ ACK cuối vì hàng accept đầy, và request đầu tiên bị bỏ theo (mục 3).
2. **Tăng backlog mà quên `somaxconn`.** Kernel lặng lẽ chặn backlog ở `somaxconn`, như Redis cảnh báo (mục 2).
3. **Đọc độ trễ kết nối tăng từng giây là lỗi mạng.** Đó thường là SYN bị bỏ vì hàng accept đầy. Xem `ss -ltn` và `nstat -az TcpExtListenOverflows` ở server (mục 3).
4. **Gọi `accept()` trong cùng vòng lặp với việc xử lý request nặng.** Hàng accept đầy mỗi khi một request chạy lâu (mục 3).
5. **Dùng `accept()` cho event loop non-blocking.** Socket trả về là blocking. Dùng `accept4()` với `SOCK_NONBLOCK` (mục 4).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Backlog thật | `min(backlog, net.core.somaxconn)`, mặc định `somaxconn` là 4096 |
| Hàng accept giữ được | backlog + 1 kết nối |
| Xem hàng accept | `ss -ltn`: Recv-Q là số kết nối đang chờ, Send-Q là backlog |
| Xem kết nối đang bắt tay | `ss -tan state syn-recv` |
| Đếm số lần hàng đầy | `nstat -az TcpExtListenOverflows TcpExtListenDrops` |
| Hàng accept đầy | Bỏ SYN mới, bỏ ACK cuối, hay gửi RST nếu `tcp_abort_on_overflow = 1` |
| Gửi lại SYN-ACK | `net.ipv4.tcp_synack_retries`, mặc định 5 |
| Nhận kết nối cho event loop | `accept4(fd, ..., SOCK_NONBLOCK \| SOCK_CLOEXEC)` |

</div>

- Kernel bắt tay thay ứng dụng, và kết nối chờ trong hàng accept cho tới khi được `accept()`.
- Hàng accept đầy không sinh lỗi ở server. Client chỉ chậm đi, có khi chậm hơn cả thời gian server bận.
- Socket con chép option của socket listen, nhưng không chép cờ của fd.

## 7. Nguồn tham khảo

- W. Eddy, RFC 9293, *Transmission Control Protocol (TCP)*, mục 3.5 về bắt tay. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- W. Eddy, RFC 4987, *TCP SYN Flooding Attacks and Common Mitigations*, mục 3.6 về SYN cookie. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4987)
- Linux v6.8: [`net/socket.c`](https://github.com/torvalds/linux/blob/v6.8/net/socket.c), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c), [`net/ipv4/tcp_minisocks.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_minisocks.c), [`net/ipv4/inet_connection_sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`somaxconn`, `tcp_synack_retries`, `tcp_abort_on_overflow`, `tcp_syncookies`).
- Man page [listen(2)](https://man7.org/linux/man-pages/man2/listen.2.html), [accept(2)](https://man7.org/linux/man-pages/man2/accept.2.html), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`TCP_DEFER_ACCEPT`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
- nginx 1.26.0, [`src/os/unix/ngx_linux_config.h`](https://github.com/nginx/nginx/blob/release-1.26.0/src/os/unix/ngx_linux_config.h). Go 1.22, [`src/net/sock_linux.go`](https://github.com/golang/go/blob/go1.22.0/src/net/sock_linux.go). Redis 7.2.4, [`src/server.c`](https://github.com/redis/redis/blob/7.2.4/src/server.c).
