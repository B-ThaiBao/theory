# Đóng socket (close và shutdown)

> Đọc sau [socket.md](../socket.md) mục 3 về chuyện `close()` chỉ bỏ một tham chiếu tới socket, và [connection.md](../../transport/tcp/connection/connection.md) mục 3 về FIN, TIME-WAIT và RST của TCP. Note này nói về những gì ứng dụng thấy khi đóng: dữ liệu còn trong bộ đệm gửi và hàng đợi nhận đi đâu, `shutdown()` khác `close()` ở chỗ nào, và cách dừng một thread đang chặn trên socket.
>
> Điều đáng ngạc nhiên nhất: `close()` từ một thread không đánh thức thread khác đang chặn trong `recv()` trên cùng socket. Thread đó chờ tiếp, và một socket listen đã bị `close()` vẫn `accept()` được thêm một kết nối (mục 5). Còn `close()` trả về sau 0 ms khi 800 KB chưa gửi, và kernel gửi nốt sau khi process đã thoát (mục 2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> `close()` bỏ một tham chiếu tới socket, và socket chỉ đóng khi tham chiếu cuối cùng mất, kể cả tham chiếu của một lời gọi đang chạy ở thread khác. Với TCP, `close()` trả về ngay. Kernel gửi nốt bộ đệm gửi rồi gửi FIN, trừ khi còn dữ liệu chưa đọc: khi đó nó gửi RST. `shutdown()` tác động lên chính socket: nó đóng một chiều và đánh thức mọi thread đang chờ. Với UDP, `close()` trả port ngay và bỏ các datagram chưa đọc.

- **Là gì**: `close()` giải phóng fd. `shutdown()` báo cho giao thức rằng một chiều, hay cả hai, đã xong, mà không giải phóng fd nào.
- **Để làm gì**: kết thúc kết nối sao cho bên kia nhận đủ dữ liệu, biết kết nối đã xong, và tài nguyên được trả lại.
- **Vì sao dễ sai**: `close()` thành công không có nghĩa là dữ liệu đã tới, đóng khi còn dữ liệu chưa đọc làm hỏng câu trả lời vừa gửi, và `close()` không dừng được thread đang chặn.

## 2. close() và dữ liệu đang gửi

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN 10 Mbit/s trễ 10 ms mỗi chiều. Phần đầu cho laptop ghi 2 MiB rồi `close()` và thoát ngay. Script xem socket còn lại trên laptop bằng `ss`, và web server in số byte nhận được. Phần sau của lab dùng ở mục 3.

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
// What happens to data when a TCP socket is closed. "sink" runs on the web
// server: it reads one connection on port 8080 to the end and prints how much
// arrived and when. "send" runs on the laptop: it writes 2 MiB, closes the
// socket and exits at once. "reject" runs on the web server on port 8081: it
// reads only the first 100 bytes of an upload, answers "413 Too Large" and
// closes; with "linger" it first stops sending with shutdown(SHUT_WR), then
// reads and drops the rest of the upload for up to 2 s, then closes.
// "upload" runs on the laptop: it sends 1 MiB to port 8081, then reads the
// answer.
//   g++ -std=c++17 -O2 -Wall -Wextra closing.cpp -o closing
//   ./closing sink, then ./closing send; ./closing reject [linger], then ./closing upload
#include <arpa/inet.h>
#include <linux/sockios.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

static double now_ms() {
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

static int accept_one(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = address("0.0.0.0", port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, 4);
    return accept(fd, nullptr, nullptr);
}

static int dial(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in web = address("198.51.100.10", port);
    connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web);
    return fd;
}

static std::string result(ssize_t n) { return n >= 0 ? std::to_string(n) : std::string("-1 ") + strerrorname_np(errno); }

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string mode = argv[1];
    static char buf[1 << 20];
    if (mode == "sink") {
        int c = accept_one(8080);
        long total = 0;
        ssize_t n;
        double start = 0;
        while ((n = recv(c, buf, sizeof buf, 0)) > 0) {
            if (!total) start = now_ms();
            total += n;
        }
        printf("   web server: %ld bytes, the last %.0f ms after the first, then %s\n", total, now_ms() - start,
               n == 0 ? "end of stream" : strerrorname_np(errno));
    }
    if (mode == "send") {
        int fd = dial(8080), unsent = 0;
        for (int i = 0; i < 32; i++) send(fd, buf, 64 * 1024, 0);
        ioctl(fd, SIOCOUTQNSD, &unsent);
        double t0 = now_ms();
        close(fd);
        printf("   laptop: close() returns after %.1f ms with %d bytes not yet sent, and the process exits\n",
               now_ms() - t0, unsent);
    }
    if (mode == "reject") {
        bool linger = argc > 2;
        int c = accept_one(8081);
        recv(c, buf, 100, MSG_WAITALL);
        send(c, "413 Too Large\n", 14, 0);
        if (linger) {                                     // lingering close: let the client see the answer
            shutdown(c, SHUT_WR);
            pollfd p{c, POLLIN, 0};
            double end = now_ms() + 2000;
            while (now_ms() < end && poll(&p, 1, static_cast<int>(end - now_ms())) > 0 &&
                   recv(c, buf, sizeof buf, 0) > 0) {}
        }
        close(c);
    }
    if (mode == "upload") {
        int fd = dial(8081);
        long sent = 0;
        ssize_t n = 0;
        while (sent < (1 << 20) && (n = send(fd, buf + sent, (1 << 20) - sent, MSG_NOSIGNAL)) > 0) sent += n;
        printf("   laptop: sent %ld of 1048576 bytes%s\n", sent, n < 0 ? (", then " + result(n)).c_str() : "");
        n = recv(fd, buf, sizeof buf, 0);
        if (n > 0) printf("   laptop: recv() returns \"%.*s\"\n", static_cast<int>(n - 1), buf);
        else printf("   laptop: recv() returns %s\n", result(n).c_str());
    }
}
```

```bash
#!/bin/bash
# The network of office.sh, with a 10 Mbit/s WAN link that delays 10 ms each
# way. First the laptop writes 2 MiB, closes and exits, and ss shows what is
# left on the laptop. Then the laptop uploads 1 MiB to a server that answers
# after 100 bytes, once with a plain close() and once with a lingering close.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash closing.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem rate 10mbit delay 10ms limit 100
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
echo "== write 2 MiB, then close()"
ip netns exec web ./closing sink & server=$!
sleep 0.2
ip netns exec laptop ./closing send
ip netns exec laptop ss -tanH 'dport = :8080' | awk '{print "   laptop, after the process exits: " $1 ", Send-Q " $3}'
wait $server
for mode in "" linger; do
    echo "== upload 1 MiB, the server answers after 100 bytes${mode:+, lingering close}"
    ip netns exec web ./closing reject $mode & server=$!
    sleep 0.2
    ip netns exec laptop ./closing upload
    wait $server
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra closing.cpp -o closing
unshare --user --map-root-user --net --mount bash closing.sh
# -> == write 2 MiB, then close()
# ->    laptop: close() returns after 0.0 ms with 822912 bytes not yet sent, and the process exits
# ->    laptop, after the process exits: FIN-WAIT-1, Send-Q 974953
# ->    web server: 2097152 bytes, the last 1762 ms after the first, then end of stream
# -> == upload 1 MiB, the server answers after 100 bytes
# ->    laptop: sent 110048 of 1048576 bytes, then -1 ECONNRESET
# ->    laptop: recv() returns "413 Too Large"
# -> == upload 1 MiB, the server answers after 100 bytes, lingering close
# ->    laptop: sent 1048576 of 1048576 bytes
# ->    laptop: recv() returns "413 Too Large"
```

</details>

Ba dòng đầu cho thấy `close()` của TCP không chờ gì:

- **`close()` trả về sau 0 ms**, khi 822 912 byte chưa gửi. Process thoát ngay sau đó.
- **Socket vẫn sống không có process nào.** `ss` thấy nó ở FIN-WAIT-1, với 974 953 byte chưa được ACK. Kernel đã tách socket khỏi file và tiếp tục gửi ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2812-L2850)). Socket như vậy gọi là orphan.
- **Web server nhận đủ 2 097 152 byte** trong 1.76 s, rồi tới FIN.

Kernel giới hạn tổng số orphan bằng `net.ipv4.tcp_max_orphans`, và số lần gửi lại cho orphan bằng `tcp_orphan_retries`. Vượt giới hạn thì kết nối bị cắt bằng RST, và dữ liệu còn lại mất.

> Ứng dụng muốn biết bên kia đã nhận đủ thì không thể dựa vào `close()`. Cách chắc chắn là `shutdown(SHUT_WR)`, rồi đọc tới khi `recv()` trả 0: bên kia chỉ gửi FIN sau khi đã đọc hết, nếu giao thức của ứng dụng quy định vậy. `SO_LINGER` với thời gian khác 0 làm `close()` chờ tới khi dữ liệu được ACK hay hết giờ ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L432-L436)), nhưng ACK chỉ nói dữ liệu đã tới kernel của bên kia, không nói ứng dụng bên kia đã đọc.

`close()` của UDP đơn giản hơn: không gửi gì, trả port ngay, và bỏ mọi datagram chưa đọc mà không tăng bộ đếm nào ([receive.md](../receive/receive.md) mục 4.3).

## 3. close() và dữ liệu chưa đọc

Đóng socket TCP khi hàng đợi nhận còn dữ liệu thì kernel gửi RST thay cho FIN ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2777-L2807)). Comment trong code dẫn RFC 2525 mục 2.17: dữ liệu đã mất, nên bên kia phải được báo. [connection.md](../../transport/tcp/connection/connection.md) mục 3.3 kể các trường hợp sinh ra RST.

Phần sau của lab ở mục 2 dựng tình huống hay gặp nhất: client upload 1 MiB, còn server chỉ đọc 100 byte đầu, trả "413 Too Large" rồi đóng. Lần đầu server gọi `close()` ngay. Lần sau server đóng theo kiểu lingering close: `shutdown(SHUT_WR)`, đọc rồi bỏ phần còn lại của upload trong tối đa 2 s, rồi mới `close()`.

- **`close()` ngay**: upload gãy ở byte 110 048 với `ECONNRESET`. Trên Linux, câu trả lời 413 vẫn nằm trong hàng đợi nhận của laptop và đọc được, vì RST không xóa hàng đợi đó. Nhưng client nào dừng ở lỗi của `send()` sẽ không bao giờ thấy 413, và RFC 9112 mục 9.6 cảnh báo rằng RST có thể xóa câu trả lời trước khi client kịp đọc.
- **Lingering close**: upload chạy đủ 1 048 576 byte, và client đọc được 413. Server không đóng khi còn dữ liệu chưa đọc, nên không có RST.

nginx bật lingering close mặc định, với directive `lingering_close` ([tài liệu nginx](https://nginx.org/en/docs/http/ngx_http_core_module.html#lingering_close)). RFC 9112 mô tả đúng cách đó: đóng chiều gửi trước, đọc tiếp tới khi client đóng hay tới khi chắc client đã nhận câu trả lời, rồi mới đóng hẳn.

## 4. shutdown()

`shutdown(fd, how)` đóng một chiều, hay cả hai, của chính socket ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L890-L943)):

<div align="center">

| `how` | TCP | Ai thấy |
|:---|:---|:---|
| `SHUT_WR` | Gửi FIN sau dữ liệu còn trong bộ đệm. Socket vẫn nhận tiếp được | Bên kia: `recv()` trả 0 |
| `SHUT_RD` | `recv()` trả 0 thay vì chờ, thread đang chờ được đánh thức | Chỉ máy này |
| `SHUT_RDWR` | Cả hai | |
| `SHUT_RD` trên socket listen | Socket thôi listen, `accept()` trả `EINVAL` | Chỉ máy này |

</div>

Ba điểm khác `close()`:

- **`shutdown()` tác động lên socket, không lên fd.** Mọi fd trỏ tới socket, ở mọi process, cùng thấy nó. `close()` chỉ bỏ một tham chiếu ([socket.md](../socket.md) mục 3).
- **`shutdown(SHUT_WR)` gửi FIN ngay**, kể cả khi process con còn giữ một fd của socket. Đây là cách đóng chiều gửi khi socket được dùng chung.
- **`shutdown()` đánh thức mọi thread đang chờ socket** ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L939-L940)). Socket UDP chưa connect trả `ENOTCONN`, nhưng vẫn ghi cờ đóng và vẫn đánh thức các thread đang chờ ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L914-L918)).

## 5. Dừng một thread đang chặn

Lab dưới đây cho một thread chặn trong `recv()` hay `accept()` trên loopback của web server. 200 ms sau, thread chính gọi `close()` hay `shutdown()` trên cùng fd. Nếu thread kia vẫn chặn sau 1 s, thread chính cho đầu kia hành động: client đóng kết nối, hay một client mới kết nối tới. Lab dùng lại `office.sh` ở mục 2.

<details>
<summary>Code</summary>

```cpp
// Waking a thread that is blocked on a socket, on the loopback interface of
// the web server. In each case a worker thread blocks in recv() or accept(),
// and 200 ms later the main thread calls close() or shutdown() on the same
// fd. If the worker is still blocked 1 s later, the main thread makes the
// other end act: the client closes, or a new client connects.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread wake.cpp -o wake
//   ./wake
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

using Clock = std::chrono::steady_clock;

static sockaddr_in loopback(int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

static int listener(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = loopback(port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(fd, 4);
    return fd;
}

static int dial(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a = loopback(port);
    connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    return fd;
}

// Runs call in a worker, does act at 200 ms, and if the worker is still
// blocked at 1200 ms, does other and waits for the worker.
static void run(const char* name, std::function<ssize_t()> call, std::function<void()> act, const char* act_name,
                std::function<void()> other, const char* other_name) {
    std::atomic<bool> done{false};
    std::string result;
    auto t0 = Clock::now();
    std::thread worker([&] {
        ssize_t r = call();
        long ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        result = (r < 0 ? "-1 " + std::string(strerrorname_np(errno)) : std::string(r >= 3 ? "a new fd" : std::to_string(r))) +
                 " at " + std::to_string(ms) + " ms";
        done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    act();
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    printf("   %s, %s at 200 ms: ", name, act_name);
    if (done) {
        printf("returns %s\n", result.c_str());
    } else {
        printf("still blocked at 1200 ms\n");
        other();
        worker.join();
        printf("   %s, then %s: returns %s\n", name, other_name, result.c_str());
        return;
    }
    worker.join();
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int l = listener(9000), c = dial(9000), s = accept(l, nullptr, nullptr);
    char buf[16];
    run("recv()", [&] { return recv(s, buf, sizeof buf, 0); }, [&] { close(s); }, "close()", [&] { close(c); },
        "the client closes");

    c = dial(9000), s = accept(l, nullptr, nullptr);
    run("recv()", [&] { return recv(s, buf, sizeof buf, 0); }, [&] { shutdown(s, SHUT_RD); }, "shutdown(SHUT_RD)",
        [] {}, "");
    close(s), close(c);

    int extra = -1;
    run("accept()", [&] { return static_cast<ssize_t>(accept(l, nullptr, nullptr)); }, [&] { close(l); }, "close()",
        [&] { extra = dial(9000); }, "a new client connects");
    close(extra);

    int l2 = listener(9001);
    run("accept()", [&] { return static_cast<ssize_t>(accept(l2, nullptr, nullptr)); },
        [&] { shutdown(l2, SHUT_RD); }, "shutdown(SHUT_RD)", [] {}, "");
    close(l2);
}
```

```bash
#!/bin/bash
# The network of office.sh. wake.cpp runs on the web server. Needs no root:
#   unshare --user --map-root-user --net --mount bash wake.sh
. ./office.sh
ip netns exec web ./wake
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread wake.cpp -o wake
unshare --user --map-root-user --net --mount bash wake.sh
# ->    recv(), close() at 200 ms: still blocked at 1200 ms
# ->    recv(), then the client closes: returns 0 at 1200 ms
# ->    recv(), shutdown(SHUT_RD) at 200 ms: returns 0 at 200 ms
# ->    accept(), close() at 200 ms: still blocked at 1200 ms
# ->    accept(), then a new client connects: returns a new fd at 1200 ms
# ->    accept(), shutdown(SHUT_RD) at 200 ms: returns -1 EINVAL at 200 ms
```

</details>

- **`close()` không đánh thức ai.** Thread trong `recv()` chờ tiếp tới khi client đóng kết nối. Thread trong `accept()` còn tệ hơn: socket listen vẫn sống, và lời gọi trả về một fd mới khi có client kết nối tới.
- **`shutdown(SHUT_RD)` đánh thức ngay**: `recv()` trả 0, `accept()` trả `EINVAL`, cả hai sau đúng 200 ms.

Lý do nằm ở tham chiếu. Trong process nhiều thread, mỗi lời gọi trên socket lấy thêm một tham chiếu tới file trong lúc chạy ([file.c](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L1145-L1151), [socket.c](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L553-L561)). `close()` chỉ gỡ fd khỏi bảng và bỏ tham chiếu của bảng. Socket còn sống nhờ tham chiếu của lời gọi đang chạy, nên không có gì xảy ra với nó. Comment trong `inet_shutdown` gọi nhánh xử lý socket listen là cách chữa tạm "cho close() còn thiếu trong môi trường nhiều thread" ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L925-L936)).

> Thứ tự đúng là `shutdown()`, chờ thread kia trả về, rồi mới `close()`. Gọi `close()` trước thì số fd đã bị gỡ khỏi bảng, và `shutdown()` sau đó chỉ trả `EBADF`. Tệ hơn, `open()` hay `socket()` ở thread khác có thể nhận lại đúng số fd đó, và thread vừa tỉnh dậy sẽ đọc ghi nhầm vào một file khác.

## 6. Sai lầm thường gặp

1. **Coi `close()` trả về là bên kia đã nhận đủ.** Kernel còn đang gửi, có khi sau khi process đã thoát. Dùng `shutdown(SHUT_WR)` rồi chờ `recv()` trả 0 (mục 2).
2. **Trả lỗi rồi `close()` ngay khi client còn đang gửi.** Socket còn dữ liệu chưa đọc nên kernel gửi RST, và client có thể mất câu trả lời. Dùng lingering close (mục 3).
3. **Dùng `close()` để dừng thread đang chặn trong `recv()` hay `accept()`.** Thread đó chờ tiếp. Gọi `shutdown()` trước (mục 5).
4. **Gọi `close()` rồi mới `shutdown()`.** Lời gọi sau trả `EBADF`, hay tệ hơn, tác động lên một fd mới trùng số (mục 5).
5. **Nghĩ `close()` trong một process đóng luôn kết nối mà process con còn giữ.** Chỉ `shutdown()` tác động lên socket (mục 4).
6. **Dùng `SO_LINGER` để biết ứng dụng bên kia đã đọc.** Nó chỉ chờ ACK của kernel bên kia (mục 2).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Đóng sao cho biết bên kia đã xong | `shutdown(fd, SHUT_WR)`, đọc tới khi `recv()` trả 0, rồi `close(fd)` |
| Đóng khi client có thể còn đang gửi | `shutdown(fd, SHUT_WR)`, đọc và bỏ trong vài giây, rồi `close(fd)` |
| Cắt ngay bằng RST | `SO_LINGER` với `l_onoff = 1, l_linger = 0`, rồi `close()` |
| `close()` chờ dữ liệu được ACK | `SO_LINGER` với `l_linger` khác 0 |
| Dừng thread đang chặn trên socket | `shutdown(fd, SHUT_RD)`, chờ thread, rồi `close(fd)` |
| Xem socket orphan | `ss -tan state fin-wait-1`, các socket không có process |
| Giới hạn orphan | `net.ipv4.tcp_max_orphans`, `net.ipv4.tcp_orphan_retries` |

</div>

- `close()` bỏ một tham chiếu, `shutdown()` tác động lên socket.
- Đóng khi còn dữ liệu chưa đọc là gửi RST.
- Muốn dừng một thread đang chặn thì `shutdown()` trước, `close()` sau.

## 8. Nguồn tham khảo

- R. Fielding, M. Nottingham, J. Reschke, RFC 9112, *HTTP/1.1*, mục 9.6 về đóng kết nối. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9112)
- V. Paxson và cộng sự, RFC 2525, *Known TCP Implementation Problems*, mục 2.17 về RST khi đóng với dữ liệu chưa đọc. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2525)
- W. Eddy, RFC 9293, *Transmission Control Protocol (TCP)*, mục 3.6 về đóng kết nối. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- Linux v6.8: [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c), [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c), [`net/socket.c`](https://github.com/torvalds/linux/blob/v6.8/net/socket.c), [`fs/file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_max_orphans`, `tcp_orphan_retries`).
- Man page [close(2)](https://man7.org/linux/man-pages/man2/close.2.html), [shutdown(2)](https://man7.org/linux/man-pages/man2/shutdown.2.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_LINGER`).
- nginx, [tài liệu `lingering_close`](https://nginx.org/en/docs/http/ngx_http_core_module.html#lingering_close).
