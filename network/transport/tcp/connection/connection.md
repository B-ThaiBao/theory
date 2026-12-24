# Kết nối TCP (TCP connection)

> Đọc sau [tcp.md](../tcp.md), nhất là mục 3 về header. Note này nói về vòng đời của một kết nối TCP: mở bằng bắt tay ba bước, các trạng thái ở hai đầu, đóng bằng FIN, TIME-WAIT và RST. Kết nối nhàn rỗi bị NAT cắt nằm ở [keepalive.md](../keepalive/keepalive.md).
>
> Điều đáng ngạc nhiên nhất: khởi động lại một server vẫn có thể gặp `Address already in use` dù bản mới đã đặt `SO_REUSEADDR`. Kernel đòi cả socket cũ đang ở TIME-WAIT cũng có cờ đó (mục 3.2). Còn một SYN bị mất làm `connect()` chậm thêm đúng khoảng 1 s (mục 2.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215, iptables 1.8.7, curl 7.81, Python 3.10 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Kết nối TCP là trạng thái nằm ở hai đầu, không nằm trong mạng. Mở kết nối tốn ba segment và một RTT. Đóng kết nối cần mỗi chiều một FIN, và bên đóng trước giữ TIME-WAIT 60 s. RST hủy kết nối ngay khi một bên không thể hay không muốn tiếp tục.

- **Là gì**: hai socket ở hai đầu cùng nhớ bốn giá trị IP và port, số thứ tự ban đầu của mỗi chiều và các option đã thỏa thuận. Mỗi đầu đi qua các trạng thái của RFC 9293 mục 3.3.2, như SYN-SENT, ESTABLISHED, FIN-WAIT-2, TIME-WAIT.
- **Để làm gì**: để hai đầu thống nhất số thứ tự trước khi gửi dữ liệu, và để đóng kết nối mà không mất byte cuối của chiều nào.
- **Vì sao phải có TIME-WAIT**: segment của kết nối cũ có thể tới muộn, và ACK cuối cùng có thể mất. TIME-WAIT giữ trạng thái đủ lâu để xử lý cả hai trường hợp (mục 3.2).

## 2. Mở kết nối

### 2.1. Bắt tay ba bước

Trước khi gửi dữ liệu, hai đầu thống nhất số thứ tự ban đầu (initial sequence number, ISN) của mỗi chiều và các option. Việc đó tốn ba segment, nên gọi là bắt tay ba bước (three-way handshake). Client gửi SYN, server trả SYN-ACK, client gửi ACK, và client được gửi dữ liệu ngay sau ACK đó (RFC 9293 mục 3.5).

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều, tức RTT 20 ms. Laptop mở trang web hai lần. Ở lần thứ hai, router văn phòng bỏ SYN đầu tiên (mục 2.2). Chương trình bắt gói ghi frame ở ba điểm: laptop, link WAN của router và web server. Cả ba file dùng chung một đồng hồ, nên đặt được các frame lên một trục thời gian.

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

```bash
#!/bin/bash
# The network of office.sh, with 10 ms of delay each way between the office
# router and the ISP, so a round trip takes 20 ms. The laptop opens
# http://198.51.100.10/ twice. On the second visit the router drops the first
# SYN. Frames are saved at the laptop (laptop.pcap), on the router's WAN link
# (wan.pcap) and at the server (web.pcap).
# Needs no root:
#   unshare --user --map-root-user --net --mount bash conn.sh
. ./office.sh
export LC_ALL=C                               # times are printed with a decimal point
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec web python3 -m http.server 80 --bind 198.51.100.10 --directory "$(mktemp -d)" 2>/dev/null & web=$!
sleep 1
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
captures=""
for c in laptop:eth0:laptop router:eth1:wan web:eth0:web; do   # namespace:interface:file name
    ./capture ${c%:*} 3000 ${c##*:}.pcap & captures="$captures $!"
done
sleep 0.2
visit() {
    ip netns exec laptop curl -s -o /dev/null \
        -w '   connected after %{time_connect} s, first byte after %{time_starttransfer} s\n' http://198.51.100.10/
}
echo "== first visit"
visit
echo "== sockets in TIME-WAIT"
echo "   web:    $(ip netns exec web ss -tanoH state time-wait | awk '{print $3, $4, $5}')"
echo "   laptop: $(ip netns exec laptop ss -tanoH state time-wait | wc -l) sockets"
echo "== second visit, the router drops the first SYN"
ip netns exec router iptables -I FORWARD -p tcp --syn -m statistic --mode nth --every 2 --packet 0 -j DROP
visit
wait $captures
kill $web
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash conn.sh
# -> == first visit
# ->    connected after 0.020279 s, first byte after 0.041581 s
# -> == sockets in TIME-WAIT
# ->    web:    198.51.100.10:80 203.0.113.2:43550 timer:(timewait,59sec,0)
# ->    laptop: 0 sockets
# -> == second visit, the router drops the first SYN
# ->    connected after 1.075609 s, first byte after 1.097070 s
```

</details>

Hình dưới vẽ lần mở trang đầu tiên qua cả năm thiết bị. Thời điểm của từng segment lấy từ ba file pcap, và mũi tên nét đứt là ACK rỗng, không mang dữ liệu:

<p align="center">
  <img src="images/tcp_handshake.svg" alt="Laptop gửi SYN lúc 0 ms qua switch, router NAT, router nhà mạng tới web server lúc 10.1 ms. Web server trả SYN-ACK, tới laptop lúc 20.1 ms, connect() trả về. Laptop gửi ACK rỗng, rồi GET 77 byte trong một segment riêng, ACK tới server lúc 30.2 ms. Server trả ACK rỗng cho GET, rồi lúc 31.4 ms gửi response 453 byte trong 2 segment, byte đầu tiên tới laptop lúc 41.4 ms. Laptop ở SYN-SENT rồi ESTABLISHED, server ở LISTEN, SYN-RECEIVED rồi ESTABLISHED. Switch chỉ đọc MAC, router NAT đổi IP nguồn và ghi kết nối vào conntrack, router nhà mạng chuyển tiếp với 10 ms mỗi chiều">
</p>

Năm điều rút ra:

- **`connect()` mất đúng một RTT.** SYN-ACK về sau 20.1 ms, và curl báo kết nối xong sau 20.3 ms. Byte đầu tiên của response tới sau hai RTT. Chi phí đó cộng dồn với bắt tay TLS ([tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 6).
- **ACK cuối của bắt tay là segment rỗng.** GET 77 byte đi sau nó chưa tới 0.1 ms, trong một segment riêng. Nhận SYN-ACK là laptop đã ở ESTABLISHED, nên nó gửi dữ liệu ngay mà không chờ gì thêm. ACK không chiếm số thứ tự, nên GET mang cùng Seq với ACK (RFC 9293 mục 3.5). Chiều về cũng vậy: server ACK GET ngay, rồi gửi response 453 byte trong 2 segment sau 1.2 ms. Mỗi cặp segment đi gần như cùng lúc, nên hình vẽ tách chúng ra cho dễ đọc.
- **Server trả SYN-ACK ngay trong kernel.** Ứng dụng chưa cần gọi `accept()`. Kết nối đã bắt tay xong nằm chờ trong hàng đợi của `listen()`, và `accept()` chỉ lấy nó ra.
- **ISN là số ngẫu nhiên.** Laptop chọn `fd 0c 5f fd`, server chọn `52 15 79 bf` ([tcp.md](../tcp.md) mục 3.1). Linux tính ISN từ hash có khóa bí mật của bốn giá trị IP và port, cộng một đồng hồ ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L305-L311), [secure_seq.c](https://github.com/torvalds/linux/blob/v6.8/net/core/secure_seq.c#L136-L146)). Người ngoài vì vậy không đoán được ISN để chèn segment giả, và segment muộn của một kết nối cũ khó rơi vào cửa sổ của kết nối mới (RFC 9293 mục 3.4.1).
- **Thiết bị ở giữa không tham gia bắt tay.** Switch không đổi byte nào. Router NAT đổi IP nguồn và ghi kết nối vào bảng conntrack ([nat.md](../../../foundation/nat/nat.md) mục 3.1). Router nhà mạng chỉ chuyển tiếp. Trạng thái SYN-SENT, SYN-RECEIVED, ESTABLISHED chỉ tồn tại ở hai đầu.

> ACK và byte dữ liệu đầu tiên chỉ đi chung một segment khi kernel cố ý giữ ACK lại. Linux giữ ACK tối đa 200 ms khi đã có thread chờ trong `send()`, khi socket đặt `TCP_DEFER_ACCEPT`, hoặc khi ứng dụng đặt `TCP_QUICKACK` bằng 0 ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L6463-L6480)). curl chờ `poll()` báo ghi được rồi mới gọi `send()`, nên lúc SYN-ACK tới chưa có gì để gộp.

### 2.2. Mất SYN

Lần mở trang thứ hai mất 1.076 s thay vì 20 ms. Capture ở laptop có hai SYN cùng số thứ tự, cách nhau 1.055 s, và Wireshark đánh dấu SYN thứ hai là `TCP Retransmission`. Khi chưa có mẫu RTT nào, timeout gửi lại (retransmission timeout, RTO) ban đầu là 1 s ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L150), RFC 6298 mục 2.1). Phần dư 55 ms là do timer của kernel được làm tròn lên.

> Kết nối thỉnh thoảng mất thêm đúng khoảng 1 s là dấu hiệu của SYN bị mất. SYN có thể mất trên đường, hoặc bị bỏ vì hàng đợi `listen()` của server đã đầy. Nếu SYN tiếp tục mất, Linux 6.8 gửi lại thêm bốn lần cách nhau 1 s, rồi mới nhân đôi khoảng chờ: 2, 4, 8, 16, 32 s. Kernel bỏ cuộc sau 11 SYN, khoảng 130 s ([connect.md](../../../socket/connect/connect.md) mục 3).

Gửi lại khi segment dữ liệu bị mất, sau khi kết nối đã mở, nằm ở [retransmission.md](../retransmission/retransmission.md).

## 3. Đóng kết nối

### 3.1. FIN và các trạng thái

Mỗi chiều của kết nối đóng riêng. Gọi `close()` hay `shutdown(SHUT_WR)` làm kernel gửi FIN, nghĩa là "tôi không gửi gì nữa" (RFC 9293 mục 3.6). Bên kia nhận FIN thì `recv()` trả 0, nhưng nó vẫn gửi tiếp được cho tới khi chính nó gọi `close()`. Việc đóng một chiều này gọi là đóng nửa chiều (half-close).

Trong lab dưới đây, server trên máy web server luôn đóng kết nối trước, mỗi lần theo một cách. Lab dùng lại `office.sh` ở mục 2.1. Script in trạng thái socket ở hai đầu bằng `ss`:

<details>
<summary>Code</summary>

```cpp
// What closing a TCP connection leaves behind.
//   server PORT hello [reuse]  answer "hello" at once and close, SO_REUSEADDR only with "reuse"
//   server PORT part           read 5 of the 12 bytes the client sends, answer "bye", close
//   client PORT read           read until the server closes, then close
//   client PORT lazy           the same, but keep the socket 2 s before close()
//   client PORT talk           send 12 bytes, then print what comes back
//   g++ -std=c++17 -O2 -Wall -Wextra closing.cpp -o closing
//   ./closing server 8080 hello    and    ./closing client 8080 lazy
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);          // keep the order of lines from both programs
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(atoi(argv[2]));
    inet_pton(AF_INET, "198.51.100.10", &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    char buf[64] = {};

    if (!strcmp(argv[1], "server")) {
        int one = 1;
        if (argc == 5 && !strcmp(argv[4], "reuse")) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
            printf("   server: bind() failed: %s\n", strerror(errno));
            return 1;
        }
        listen(fd, 1);
        int conn = accept(fd, nullptr, nullptr);
        if (!strcmp(argv[3], "part")) {
            recv(conn, buf, 5, MSG_WAITALL);      // 7 bytes stay unread in the socket
            send(conn, "bye\n", 4, 0);
        } else {
            send(conn, "hello\n", 6, 0);
        }
        close(conn);
        return 0;
    }

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        printf("   client: connect() failed: %s\n", strerror(errno));
        return 1;
    }
    if (!strcmp(argv[3], "talk")) {
        send(fd, "hello world\n", 12, MSG_NOSIGNAL);
        usleep(200'000);
    }
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
        if (n > 0) {
            buf[n] = 0;
            printf("   client: got %zd bytes: %s", n, buf);
        } else {
            printf("   client: recv() = %zd, %s\n", n, n == 0 ? "end of stream, the server sent FIN" : strerror(errno));
            break;
        }
    }
    if (!strcmp(argv[3], "lazy")) sleep(2);       // a bug: the program forgets to close the socket
    close(fd);
}
```

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link.
# Servers on the web server's host close their connections first, in the ways
# that closing.cpp lists. Needs no root:
#   unshare --user --map-root-user --net --mount bash close.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
states() {                                    # TCP sockets of namespace $1 on port $2, with their timers
    ip netns exec $1 ss -tanoH "( sport = :$2 or dport = :$2 )" | awk '{print "      " $1, $4, $5, $6}'
}
echo "== the server answers and closes first, the laptop's program forgets close()"
ip netns exec web ./closing server 8080 hello & server=$!
sleep 0.3
ip netns exec laptop ./closing client 8080 lazy & client=$!
sleep 1
echo "   laptop:"; states laptop 8080
echo "   web:";    states web 8080
wait $client $server
sleep 0.1                                     # the laptop's FIN takes 10 ms to cross the WAN
echo "== 2 s later the laptop's program closes its socket"
echo "   web:";    states web 8080
echo "== a new server on port 8080 while the old connection is in TIME-WAIT"
ip netns exec web ./closing server 8080 hello reuse || true
echo "== the same with a server that sets SO_REUSEADDR every time, on port 8082"
ip netns exec web ./closing server 8082 hello reuse & server=$!
sleep 0.3
ip netns exec laptop ./closing client 8082 read
wait $server
sleep 0.1
states web 8082
ip netns exec web ./closing server 8082 hello reuse & server=$!
sleep 0.3
ip netns exec laptop ./closing client 8082 read
wait $server
echo "== the server reads only 5 of the 12 bytes, answers and closes"
ip netns exec web nstat -n
ip netns exec web ./closing server 8083 part & server=$!
sleep 0.3
ip netns exec laptop ./closing client 8083 talk
wait $server
echo "   web: $(ip netns exec web nstat TcpExtTCPAbortOnClose | awk 'NR>1 {print $1, $2}')"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra closing.cpp -o closing
unshare --user --map-root-user --net --mount bash close.sh
# -> == the server answers and closes first, the laptop's program forgets close()
# ->    client: got 6 bytes: hello
# ->    client: recv() = 0, end of stream, the server sent FIN
# ->    laptop:
# ->       CLOSE-WAIT 192.168.1.10:52274 198.51.100.10:8080
# ->    web:
# ->       FIN-WAIT-2 198.51.100.10:8080 203.0.113.2:52274 timer:(timewait,59sec,0)
# -> == 2 s later the laptop's program closes its socket
# ->    web:
# ->       TIME-WAIT 198.51.100.10:8080 203.0.113.2:52274 timer:(timewait,59sec,0)
# -> == a new server on port 8080 while the old connection is in TIME-WAIT
# ->    server: bind() failed: Address already in use
# -> == the same with a server that sets SO_REUSEADDR every time, on port 8082
# ->    client: got 6 bytes: hello
# ->    client: recv() = 0, end of stream, the server sent FIN
# ->       TIME-WAIT 198.51.100.10:8082 203.0.113.2:35316 timer:(timewait,59sec,0)
# ->    client: got 6 bytes: hello
# ->    client: recv() = 0, end of stream, the server sent FIN
# -> == the server reads only 5 of the 12 bytes, answers and closes
# ->    client: got 4 bytes: bye
# ->    client: recv() = -1, Connection reset by peer
# ->    web: TcpExtTCPAbortOnClose 1
```

</details>

Hình dưới vẽ trường hợp đầu tiên: server trả "hello" rồi đóng, còn chương trình trên laptop 2 s sau mới gọi `close()`:

<p align="center">
  <img src="images/tcp_close.svg" alt="Web server gửi hello kèm FIN, chuyển từ ESTABLISHED sang FIN-WAIT-1. Laptop trả ACK và chuyển sang CLOSE-WAIT vì recv() trả 0 nhưng chương trình chưa close(). Server sang FIN-WAIT-2, chờ FIN tối đa 60 s. Sau 2 s laptop gửi FIN và sang LAST-ACK. Server trả ACK và sang TIME-WAIT 60 s rồi mới xóa. Laptop về CLOSED. Bên gọi close() trước giữ TIME-WAIT">
</p>

- **Laptop ở CLOSE-WAIT chừng nào chương trình chưa `close()`.** Trạng thái này không có timer. Một chương trình quên `close()` để lại socket ở CLOSE-WAIT tới khi process chết. Hàng trăm socket CLOSE-WAIT trong `ss -tan` gần như luôn là lỗi của ứng dụng, không phải lỗi mạng.
- **Server ở FIN-WAIT-2 với timer 59 s.** Socket của server đã được `close()`, không còn ứng dụng nào giữ nó. Kernel chỉ chờ FIN của laptop tối đa `tcp_fin_timeout`, 60 s, rồi xóa ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2877-L2891), [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L441-L448)).
- **FIN của laptop đưa server sang TIME-WAIT.** Timer lại đếm từ 59 s, vì TIME-WAIT là một bộ đếm riêng.

### 3.2. TIME-WAIT

Bên gọi `close()` trước giữ bốn giá trị IP và port của kết nối ở trạng thái TIME-WAIT. RFC 9293 mục 3.6.1 muốn 2 lần MSL (Maximum Segment Lifetime), tức 4 phút. Linux chỉ giữ 60 s, và con số này là hằng số trong code, không phải sysctl ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L124)). TIME-WAIT có hai việc:

- Nếu ACK cuối cùng bị mất, bên kia gửi lại FIN, và bên TIME-WAIT còn trạng thái để ACK lại.
- Segment muộn của kết nối vừa đóng không lọt vào một kết nối mới có cùng bốn giá trị.

TIME-WAIT nằm ở bên đóng trước, không nhất thiết là client. Trong lab ở mục 2.1, web server Python gửi response rồi đóng trước, nên TIME-WAIT nằm ở server chứ không nằm ở laptop. Server bận đóng trước hàng nghìn kết nối mỗi giây thì giữ hàng chục nghìn socket TIME-WAIT, mỗi socket chiếm một bộ bốn giá trị trong 60 s.

TIME-WAIT còn gây lỗi khi khởi động lại server. Trong lab ở mục 3.1, server mới trên port 8080 không `bind()` được: `Address already in use`. Kernel chỉ cho `bind()` khi cả socket mới lẫn socket cũ đang ở TIME-WAIT đều có `SO_REUSEADDR` ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L185-L186)). Socket TIME-WAIT thừa hưởng cờ đó từ socket listen cũ. Server trên port 8082 đặt `SO_REUSEADDR` ở mọi lần chạy, nên lần thứ hai `bind()` được dù TIME-WAIT của lần đầu còn 59 s.

> Socket listen nên luôn đặt `SO_REUSEADDR`, ngay từ phiên bản đầu tiên. Đặt cờ này ở bản sửa lỗi là chưa đủ, vì kết nối do bản cũ để lại vẫn chặn `bind()` thêm 60 s. Cờ này không cho hai server cùng nghe một port: việc đó cần `SO_REUSEPORT`.

### 3.3. RST

RST hủy kết nối ngay, không qua FIN và không có TIME-WAIT. Ba trường hợp hay gặp:

- **Không có ai nghe port đó.** Kernel trả RST cho SYN, và `connect()` trả `ECONNREFUSED` ([tcp-ip.md](../../../foundation/model/tcp-ip/tcp-ip.md) mục 4.2).
- **Đóng khi còn dữ liệu chưa đọc.** Trường hợp cuối của lab ở mục 3.1: server đọc 5 trong 12 byte, trả "bye", rồi `close()`. Kernel bỏ 7 byte chưa đọc, tăng `TcpExtTCPAbortOnClose`, và gửi RST thay cho FIN ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2803-L2807), RFC 9293 mục 3.6.1). Laptop vẫn đọc được "bye", nhưng lần đọc sau gặp `Connection reset by peer`.
- **`SO_LINGER` với thời gian 0.** `close()` gửi RST để bỏ qua TIME-WAIT. Cách này làm mất dữ liệu còn trên đường, và chỉ nên dùng khi chắc chắn bên kia không cần byte nào nữa.

> Server trả lỗi rồi đóng ngay khi client còn đang upload, ví dụ trả 413 cho file quá lớn, rơi đúng vào trường hợp thứ hai. Client có thể thấy `Connection reset` thay vì mã lỗi. Server nên đọc nốt phần còn lại, hoặc gọi `shutdown(SHUT_WR)` và đọc thêm một lúc trước khi `close()`.

## 4. Sai lầm thường gặp

1. **Coi kết nối chậm thêm đúng 1 s là server chậm.** Đó thường là SYN bị mất và được gửi lại sau RTO ban đầu (mục 2.2).
2. **Quên `close()`.** Socket nằm ở CLOSE-WAIT tới khi process chết, và không có timer nào dọn nó (mục 3.1).
3. **Không đặt `SO_REUSEADDR` cho socket listen.** Khởi động lại server gặp `Address already in use` trong 60 s, kể cả khi bản mới có đặt cờ (mục 3.2).
4. **Đóng socket khi chưa đọc hết request.** Kernel gửi RST thay cho FIN, và client thấy `Connection reset by peer` (mục 3.3).
5. **Dùng `SO_LINGER` với thời gian 0 để tránh TIME-WAIT.** Kết nối kết thúc bằng RST, và byte còn trên đường bị mất (mục 3.3).

## 5. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Xem trạng thái các kết nối, kèm timer | `ss -tano`, `ss -tan state time-wait`, `ss -tan state close-wait` |
| Thời gian của bắt tay | 1 RTT tới khi `connect()` trả về |
| Gửi lại SYN | sau 1, 1, 1, 1, 1, 2, 4, 8, 16, 32 s, tối đa 10 lần (`tcp_syn_retries` cộng `tcp_syn_linear_timeouts`) |
| TIME-WAIT | 60 s, hằng số trong code, ở bên đóng trước |
| FIN-WAIT-2 không còn ứng dụng giữ | 60 s (`tcp_fin_timeout`) |
| CLOSE-WAIT | không có timer, chờ ứng dụng gọi `close()` |
| Khởi động lại server ngay | `setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, ...)` trên socket listen, từ bản đầu tiên |
| Đếm RST do đóng khi còn dữ liệu chưa đọc | `nstat -az TcpExtTCPAbortOnClose` |

</div>

- Bắt tay tốn một RTT, và ISN của mỗi chiều là số ngẫu nhiên.
- Bên đóng trước giữ TIME-WAIT 60 s. Bên quên `close()` kẹt ở CLOSE-WAIT.
- RST hủy kết nối ngay, không có TIME-WAIT, và có thể làm mất byte cuối.

## 6. Nguồn tham khảo

- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol*, mục 3.3.2 (trạng thái), 3.4.1 (ISN), 3.5 (bắt tay), 3.6 và 3.6.1 (đóng kết nối, TIME-WAIT). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- V. Paxson và cộng sự, RFC 6298, *Computing TCP's Retransmission Timer*, mục 2.1 (RTO ban đầu). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6298)
- F. Gont, S. Bellovin, RFC 6528, *Defending against Sequence Number Attacks*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6528)
- Linux v6.8: [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L201), [`net/core/secure_seq.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/secure_seq.c#L136), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2760), [`net/ipv4/inet_connection_sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L172), [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L124).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_syn_retries`, `tcp_fin_timeout`, `tcp_tw_reuse`).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_REUSEADDR`, `SO_LINGER`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html).
