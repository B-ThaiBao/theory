# Gắn port cho socket (bind)

> Đọc sau [socket.md](../socket.md) mục 3. Note này nói về địa chỉ và port local của một socket: socket nhận chúng lúc nào, khi nào `bind()` bị từ chối, và kernel chọn port tạm (ephemeral port) ra sao. Nhiều socket chia nhau một port bằng `SO_REUSEPORT` nằm ở [reuseport.md](../reuseport/reuseport.md). Datagram tới được giao cho socket UDP nào nằm ở [demux.md](../../transport/udp/demux/demux.md). TIME-WAIT chặn server khởi động lại nằm ở [connection.md](../../transport/tcp/connection/connection.md) mục 3.2.
>
> Điều đáng ngạc nhiên nhất: một laptop chỉ được dùng 10 port tạm vẫn mở được 20 kết nối, 10 kết nối tới mỗi port của server. Port tạm chỉ cần khác nhau với cùng một đích. Nhưng chỉ cần gọi `bind()` để chọn địa chỉ nguồn trước `connect()`, kernel báo hết port, dù `connect()` vẫn còn chỗ (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Mỗi socket có một địa chỉ và một port local. Ứng dụng tự đặt chúng bằng `bind()`, hoặc kernel tự chọn lúc `connect()`, `listen()` hay lần gửi đầu tiên. Hai socket TCP không bao giờ cùng nghe một địa chỉ và port, kể cả khi có `SO_REUSEADDR`. Hai socket UDP thì được, nếu cả hai đặt cờ đó. Port tạm của `connect()` được dùng lại cho mọi đích khác nhau, nên hết port chỉ xảy ra với từng đích.

- **Là gì**: `bind()` gắn socket với một địa chỉ IP của máy và một port. Địa chỉ `0.0.0.0` nghĩa là mọi địa chỉ của máy.
- **Để làm gì**: server cần một port cố định để client tìm tới. Client thường để kernel chọn một port tạm.
- **Vì sao `bind()` hay bị từ chối**: kernel phải đảm bảo mỗi packet tới chỉ thuộc về một socket rõ ràng. `Address already in use`, `Cannot assign requested address` và `Permission denied` đều là các quy tắc giữ điều đó.

## 2. Địa chỉ và port của socket

Socket mới tạo chưa có địa chỉ hay port. Nó nhận hai thứ đó theo một trong bốn cách:

<div align="center">

| Cách | Địa chỉ local | Port local |
|:---|:---|:---|
| `bind(ip, port)` | Địa chỉ đã cho, hay mọi địa chỉ nếu là `0.0.0.0` | Port đã cho |
| `bind(ip, 0)` | Như trên | Kernel chọn ngay trong `bind()` |
| `connect()` khi chưa bind | Địa chỉ mà route tới đích chọn | Kernel chọn trong `connect()` |
| `listen()` của TCP, `sendto()` của UDP khi chưa bind | `0.0.0.0` | Kernel chọn |

</div>

`connect()` của TCP tra route tới đích rồi lấy địa chỉ nguồn của route đó ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L233-L261)), sau đó mới chọn port ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L286)). `connect()` của UDP cũng điền địa chỉ nguồn theo route ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L64-L70)). `listen()` và lần gửi đầu tiên của UDP chỉ chọn port ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L1256), [af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L173-L188)). `getsockname()` cho biết kết quả cuối cùng.

Địa chỉ local cũng quyết định socket nhận được packet nào. Socket bind `127.0.0.1` không nhận gì từ mạng, như lab ở [demux.md](../../transport/udp/demux/demux.md) mục 6 cho thấy với UDP. Socket TCP listen theo đúng quy tắc đó.

## 3. Lỗi của bind()

`bind()` kiểm ba điều theo thứ tự ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L503-L541)):

1. **Địa chỉ phải thuộc máy.** Địa chỉ không nằm trên interface nào thì lời gọi trả `EADDRNOTAVAIL`, trừ khi socket đặt `IP_FREEBIND` hay sysctl `net.ipv4.ip_nonlocal_bind` bật.
2. **Port dưới 1024 cần quyền `CAP_NET_BIND_SERVICE`.** Thiếu quyền thì lời gọi trả `EACCES`. Ngưỡng 1024 là sysctl `net.ipv4.ip_unprivileged_port_start` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1877)).
3. **Port không bị socket khác chiếm.** Có xung đột thì lời gọi trả `EADDRINUSE`. Quy tắc xung đột khác nhau giữa TCP và UDP.

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Chương trình chạy trên web server, có địa chỉ `198.51.100.10`. Mỗi ca mở socket mới, in kết quả lời gọi cuối, rồi đóng hết. Ca port 80 chạy riêng, trong một process đã bỏ quyền `CAP_NET_BIND_SERVICE` bằng `setpriv`.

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
// When bind() and listen() refuse a port. Runs on the web server; each case
// opens fresh sockets, prints the result of its calls, and closes them.
// "lowport" runs only the case of port 80, for a process started without
// CAP_NET_BIND_SERVICE.
//   g++ -std=c++17 -O2 -Wall -Wextra bindrules.cpp -o bindrules
//   ./bindrules, or ./bindrules lowport
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <initializer_list>

static int sock(int type, bool reuse) {
    int fd = socket(AF_INET, type, 0), one = 1;
    if (reuse) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    return fd;
}

static int bind_to(int fd, const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
}

static int local_port(int fd) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    return ntohs(a.sin_port);
}

static void report(const char* what, int r) {
    printf("   %-62s -> %s\n", what, r == 0 ? "OK" : strerror(errno));
}

static void done(std::initializer_list<int> fds) {
    for (int fd : fds) close(fd);
}

int main(int argc, char**) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1) {
        int fd = sock(SOCK_STREAM, false);
        report("TCP bind 0.0.0.0:80 without CAP_NET_BIND_SERVICE", bind_to(fd, "0.0.0.0", 80));
        return 0;
    }
    int a = sock(SOCK_STREAM, false), b, one = 1;
    report("TCP bind 198.51.100.99:8080, an address of no interface", bind_to(a, "198.51.100.99", 8080));
    done({a});
    a = sock(SOCK_STREAM, false);
    setsockopt(a, IPPROTO_IP, IP_FREEBIND, &one, sizeof one);
    report("same with IP_FREEBIND", bind_to(a, "198.51.100.99", 8080));
    done({a});

    a = sock(SOCK_STREAM, false), b = sock(SOCK_STREAM, false);
    bind_to(a, "0.0.0.0", 8080), listen(a, 16);
    report("TCP listen 0.0.0.0:8080, then bind 198.51.100.10:8080", bind_to(b, "198.51.100.10", 8080));
    done({a, b});
    a = sock(SOCK_STREAM, false), b = sock(SOCK_STREAM, false);
    bind_to(a, "198.51.100.10", 8080), listen(a, 16);
    report("TCP listen 198.51.100.10:8080, then bind 127.0.0.1:8080", bind_to(b, "127.0.0.1", 8080));
    done({a, b});
    a = sock(SOCK_STREAM, true), b = sock(SOCK_STREAM, true);
    bind_to(a, "0.0.0.0", 8080), listen(a, 16);
    report("TCP, both SO_REUSEADDR: listen 0.0.0.0:8080, then bind it", bind_to(b, "0.0.0.0", 8080));
    done({a, b});
    a = sock(SOCK_STREAM, true), b = sock(SOCK_STREAM, true);
    report("TCP, both SO_REUSEADDR: bind 0.0.0.0:8080 twice, no listen", bind_to(a, "0.0.0.0", 8080) | bind_to(b, "0.0.0.0", 8080));
    report("  then listen() on the first socket", listen(a, 16));
    report("  then listen() on the second socket", listen(b, 16));
    done({a, b});

    a = sock(SOCK_STREAM, false), b = sock(SOCK_STREAM, true);
    int c = sock(SOCK_STREAM, false);
    bind_to(a, "127.0.0.1", 9000), listen(a, 16);
    sockaddr_in to{};
    to.sin_family = AF_INET, to.sin_port = htons(9000), to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    connect(c, reinterpret_cast<sockaddr*>(&to), sizeof to);
    char what[96];
    snprintf(what, sizeof what, "TCP connect() gets port %d, then bind it with SO_REUSEADDR", local_port(c));
    report(what, bind_to(b, "0.0.0.0", local_port(c)));
    done({a, b, c});
    a = sock(SOCK_STREAM, false);
    listen(a, 16);
    snprintf(what, sizeof what, "TCP listen() without bind() gets port %d", local_port(a));
    report(what, 0);
    done({a});

    a = sock(SOCK_DGRAM, false), b = sock(SOCK_DGRAM, false);
    bind_to(a, "0.0.0.0", 5000);
    report("UDP bind 0.0.0.0:5000, then bind 198.51.100.10:5000", bind_to(b, "198.51.100.10", 5000));
    done({a, b});
    a = sock(SOCK_DGRAM, true), b = sock(SOCK_DGRAM, true);
    bind_to(a, "0.0.0.0", 5000);
    report("UDP, both SO_REUSEADDR: bind 0.0.0.0:5000 twice", bind_to(b, "0.0.0.0", 5000));
    done({a, b});
}
```

```bash
#!/bin/bash
# The network of office.sh. bindrules.cpp runs its cases on the web server,
# then once more without CAP_NET_BIND_SERVICE for the case of port 80. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash bindrules.sh
. ./office.sh
ip netns exec web ./bindrules
ip netns exec web setpriv --inh-caps=-net_bind_service --bounding-set=-net_bind_service ./bindrules lowport
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra bindrules.cpp -o bindrules
unshare --user --map-root-user --net --mount bash bindrules.sh
# ->    TCP bind 198.51.100.99:8080, an address of no interface        -> Cannot assign requested address
# ->    same with IP_FREEBIND                                          -> OK
# ->    TCP listen 0.0.0.0:8080, then bind 198.51.100.10:8080          -> Address already in use
# ->    TCP listen 198.51.100.10:8080, then bind 127.0.0.1:8080        -> OK
# ->    TCP, both SO_REUSEADDR: listen 0.0.0.0:8080, then bind it      -> Address already in use
# ->    TCP, both SO_REUSEADDR: bind 0.0.0.0:8080 twice, no listen     -> OK
# ->      then listen() on the first socket                            -> OK
# ->      then listen() on the second socket                           -> Address already in use
# ->    TCP connect() gets port 57356, then bind it with SO_REUSEADDR  -> Address already in use
# ->    TCP listen() without bind() gets port 46963                    -> OK
# ->    UDP bind 0.0.0.0:5000, then bind 198.51.100.10:5000            -> Address already in use
# ->    UDP, both SO_REUSEADDR: bind 0.0.0.0:5000 twice                -> OK
# ->    TCP bind 0.0.0.0:80 without CAP_NET_BIND_SERVICE               -> Permission denied
```

</details>

Bảng dưới gom các quy tắc xung đột mà lab cho thấy ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L172-L200), [udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L141-L165)):

<div align="center">

| Socket cũ | Socket mới | TCP | UDP |
|:---|:---|:---:|:---:|
| `0.0.0.0:P` | `198.51.100.10:P` | Từ chối | Từ chối |
| `198.51.100.10:P` | `127.0.0.1:P` | Được | Được |
| Cùng địa chỉ, cả hai `SO_REUSEADDR`, socket cũ đang LISTEN | Cùng địa chỉ | Từ chối | Không áp dụng |
| Cùng địa chỉ, cả hai `SO_REUSEADDR`, socket cũ chưa listen | Cùng địa chỉ | Được, nhưng chỉ một socket listen được | Được, cả hai cùng nhận |
| Kết nối đi ra đang dùng port P | `0.0.0.0:P`, kể cả có `SO_REUSEADDR` | Từ chối | Không áp dụng |

</div>

- **`0.0.0.0` phủ mọi địa chỉ.** Socket bind `0.0.0.0:8080` xung đột với mọi socket bind một địa chỉ cụ thể ở port 8080. Hai địa chỉ cụ thể khác nhau thì không xung đột.
- **`SO_REUSEADDR` của TCP không cho hai socket cùng listen.** Nó chỉ nới quy tắc khi socket cũ không ở trạng thái LISTEN: socket cũ ở TIME-WAIT ([connection.md](../../transport/tcp/connection/connection.md) mục 3.2), hay mới bind mà chưa listen. Hai socket bind chung được, nhưng `listen()` kiểm lại port ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L1256)), lần này với socket đã ở trạng thái LISTEN nên `SO_REUSEADDR` không còn tác dụng ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L508)). Socket listen sau vì vậy nhận `EADDRINUSE`.
- **`SO_REUSEADDR` của UDP chia port thật sự.** Hai socket cùng nhận datagram tới port đó, và [demux.md](../../transport/udp/demux/demux.md) mục 4 cho biết socket nào nhận datagram unicast.
- **Port của một kết nối đi ra cũng bị chiếm.** Socket do `connect()` tạo ra không có `SO_REUSEADDR`, nên mọi `bind()` vào port đó đều bị từ chối. Server dùng port nằm trong dải port tạm vì vậy có thể không khởi động được, nếu đúng lúc đó một kết nối đi ra đã lấy port của nó. Sysctl `net.ipv4.ip_local_reserved_ports` loại các port đó khỏi dải port tạm ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L365), [inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L1047)).
- **`IP_FREEBIND` cho server khởi động trước khi có địa chỉ.** Ví dụ địa chỉ ảo do keepalived gắn sau, hay địa chỉ DHCP chưa cấp xong.

Server TCP nên đặt `SO_REUSEADDR` cho socket listen. Go làm việc này cho mọi listener ([sockopt_linux.go](https://github.com/golang/go/blob/go1.22.0/src/net/sockopt_linux.go#L26-L29)), nginx cũng vậy ([ngx_connection.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/core/ngx_connection.c#L498-L503)).

> Trên Windows, `SO_REUSEADDR` mang nghĩa khác: nó cho một socket chiếm port mà socket khác đang listen. Một chương trình lạ có thể cướp port của server theo cách đó. Server trên Windows dùng `SO_EXCLUSIVEADDRUSE` để chặn chuyện này ([Microsoft Learn](https://learn.microsoft.com/en-us/windows/win32/winsock/using-so-reuseaddr-and-so-exclusiveaddruse)).

## 4. Port tạm

Port tạm lấy từ sysctl `net.ipv4.ip_local_port_range`, mặc định 32768 tới 60999, tức 28232 port ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1856)). Mỗi network namespace có dải riêng. Kernel chọn port tạm theo hai cách khác nhau:

- **`connect()` của TCP** bắt đầu từ một vị trí tính bằng hash của địa chỉ nguồn, địa chỉ đích và port đích, rồi đi tiếp tới khi gặp port dùng được ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L1022-L1044)). Đây là thuật toán 4 của RFC 6056 ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L981)). Lượt đầu chỉ thử các port cùng chẵn lẻ với đầu dải, tức port chẵn với dải mặc định. Lượt sau mới thử nửa còn lại.
- **`bind(ip, 0)` và `listen()` khi chưa bind** thử port lẻ trước ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L354-L358)). Lab ở mục 3 cho thấy cả hai: `connect()` lấy port chẵn 57356, `listen()` lấy port lẻ 46963. Hai nửa tách nhau để `bind()` không lấy mất port mà `connect()` có thể dùng chung.

Port dùng chung được vì một kết nối TCP được nhận diện bằng cả bốn giá trị: địa chỉ và port hai đầu. `connect()` chấp nhận một port đã có kết nối khác, miễn bộ bốn mới chưa tồn tại ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L562-L573)). Port mà một socket đã `bind()` thì bị bỏ qua ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L1056-L1066)), vì socket đó có thể dùng nó với bất kỳ đích nào.

Lab dưới đây thu dải port tạm của laptop còn 10 port, 40000 tới 40009. Web server nghe ba port 8080, 8081, 8082, và chỉ đóng kết nối sau khi laptop đóng, nên TIME-WAIT nằm ở laptop. Laptop đi qua các bước: mở kết nối tới :8080 tới khi hết port, làm lại với :8081, thử `bind()` trước `connect()`, đóng hết rồi kết nối lại. Bước cuối mở socket UDP chưa bind và gửi một datagram từ mỗi socket. Lab dùng lại `office.sh` ở mục 3.

<details>
<summary>Code</summary>

```cpp
// Ephemeral ports of a laptop allowed only ten of them (40000-40009).
// "serve" runs on the web server: it listens on ports 8080, 8081 and 8082
// and closes each connection once the laptop has closed it, so that TIME-WAIT
// stays on the laptop. "client" runs on the laptop and goes through the
// steps below, printing the local port of each connection.
//   g++ -std=c++17 -O2 -Wall -Wextra ports.cpp -o ports
//   ./ports serve, then ./ports client
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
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
#include <vector>

static sockaddr_in address(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int local_port(int fd) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    return ntohs(a.sin_port);
}

// Connects to the web server; bind_mode 1 binds the laptop address with
// port 0 first, bind_mode 2 does the same with IP_BIND_ADDRESS_NO_PORT.
static int open_to(int port, int bind_mode = 0) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (bind_mode == 2) setsockopt(fd, IPPROTO_IP, IP_BIND_ADDRESS_NO_PORT, &one, sizeof one);
    sockaddr_in me = address("192.168.1.10", 0), web = address("198.51.100.10", port);
    if ((bind_mode && bind(fd, reinterpret_cast<sockaddr*>(&me), sizeof me) < 0) ||
        connect(fd, reinterpret_cast<sockaddr*>(&web), sizeof web) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

static void fill(int port, std::vector<int>& open) {   // connect until the ports run out
    printf("   connect() to 198.51.100.10:%d:", port);
    int fd, n = 0;
    while ((fd = open_to(port)) >= 0) {
        printf(" %d", local_port(fd));
        open.push_back(fd), n++;
    }
    printf("\n   connect() number %d: %s\n", n + 1, strerror(errno));
}

static void one(const char* what, int port, int bind_mode = 0) {
    int fd = open_to(port, bind_mode);
    if (fd < 0) printf("   %s: %s\n", what, strerror(errno));
    else printf("   %s: port %d\n", what, local_port(fd));
}

static int count_time_wait() {                        // state 06 in /proc/net/tcp
    std::ifstream tcp("/proc/net/tcp");
    std::string line, sl, local, remote, st;
    int n = 0;
    std::getline(tcp, line);
    while (std::getline(tcp, line)) {
        std::istringstream(line) >> sl >> local >> remote >> st;
        n += st == "06";
    }
    return n;
}

static long tw_recycled() {                           // TWRecycled in the TcpExt lines of /proc/net/netstat
    std::ifstream netstat("/proc/net/netstat");
    std::string names, values;
    while (std::getline(netstat, names) && std::getline(netstat, values)) {
        if (names.rfind("TcpExt:", 0) != 0) continue;
        std::istringstream n(names), v(values);
        std::string name, value;
        while (n >> name && v >> value)
            if (name == "TWRecycled") return std::stol(value);
    }
    return -1;
}

static void serve() {
    std::vector<pollfd> fds;
    for (int port : {8080, 8081, 8082}) {
        int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a = address("0.0.0.0", port);
        bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        listen(fd, 64);
        fds.push_back({fd, POLLIN, 0});
    }
    for (;;) {
        poll(fds.data(), fds.size(), -1);
        for (size_t i = 0; i < fds.size(); i++) {
            if (!(fds[i].revents & POLLIN)) continue;
            char buf[64];
            if (i < 3) fds.push_back({accept(fds[i].fd, nullptr, nullptr), POLLIN, 0});
            else if (recv(fds[i].fd, buf, sizeof buf, 0) <= 0) close(fds[i].fd), fds[i].fd = -1;
        }
    }
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!strcmp(argv[1], "serve")) serve();
    std::vector<int> open;
    fill(8080, open);
    fill(8081, open);
    one("bind(192.168.1.10:0), then connect() to :8082", 8082, 1);
    one("same with IP_BIND_ADDRESS_NO_PORT", 8082, 2);
    for (int fd : open) close(fd);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    printf("   close() the 20 connections to :8080 and :8081: %d sockets in TIME-WAIT\n", count_time_wait());
    one("connect() to 198.51.100.10:8080", 8080);
    one("connect() to 198.51.100.10:8082", 8082);
    std::ofstream("/proc/sys/net/ipv4/tcp_tw_reuse") << 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    long before = tw_recycled();
    one("tcp_tw_reuse = 1, 1 s later, connect() to :8080", 8080);
    printf("   TWRecycled goes from %ld to %ld\n", before, tw_recycled());

    printf("   UDP sendto() from unbound sockets:");
    sockaddr_in web = address("198.51.100.10", 5000);
    for (int n = 1;; n++) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (sendto(fd, "x", 1, 0, reinterpret_cast<sockaddr*>(&web), sizeof web) < 0) {
            printf("\n   sendto() number %d: %s\n", n, strerror(errno));
            break;
        }
        printf(" %d", local_port(fd));
    }
}
```

```bash
#!/bin/bash
# The network of office.sh, with the ephemeral ports of the laptop cut down
# to 40000-40009. The laptop runs the client of ports.cpp against the server
# on the web server. Needs no root:
#   unshare --user --map-root-user --net --mount bash ports.sh
taskset -cp 0 $$ > /dev/null   # one CPU keeps frames in order on the veth links: a late ACK would
                               # make the server answer RST, which ends a TIME-WAIT socket early
. ./office.sh
ip netns exec laptop sysctl -qw net.ipv4.ip_local_port_range="40000 40009"
ip netns exec web ./ports serve & server=$!
sleep 0.2
ip netns exec laptop ./ports client
kill $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ports.cpp -o ports
unshare --user --map-root-user --net --mount bash ports.sh
# ->    connect() to 198.51.100.10:8080: 40002 40000 40004 40006 40008 40001 40007 40009 40003 40005
# ->    connect() number 11: Cannot assign requested address
# ->    connect() to 198.51.100.10:8081: 40004 40000 40006 40008 40002 40003 40001 40005 40007 40009
# ->    connect() number 11: Cannot assign requested address
# ->    bind(192.168.1.10:0), then connect() to :8082: Address already in use
# ->    same with IP_BIND_ADDRESS_NO_PORT: port 40004
# ->    close() the 20 connections to :8080 and :8081: 20 sockets in TIME-WAIT
# ->    connect() to 198.51.100.10:8080: Cannot assign requested address
# ->    connect() to 198.51.100.10:8082: port 40008
# ->    tcp_tw_reuse = 1, 1 s later, connect() to :8080: port 40006
# ->    TWRecycled goes from 0 to 1
# ->    UDP sendto() from unbound sockets: 40003 40004 40001 40002 40000 40005 40009 40007 40008 40006
# ->    sendto() number 11: Resource temporarily unavailable
```

</details>

Mỗi bước cho thấy một quy tắc:

- **Hết port là hết với từng đích.** Mười kết nối tới :8080 dùng hết mười port, chẵn trước lẻ sau, và lần thứ 11 trả `EADDRNOTAVAIL` (`Cannot assign requested address`). Mười kết nối tới :8081 dùng lại đúng mười port đó.
- **`bind()` trước `connect()` báo hết port quá sớm.** `bind(192.168.1.10, 0)` phải tìm một port chưa ai dùng, vì lúc đó kernel chưa biết đích. Mười port đều đang có kết nối, nên lời gọi trả `EADDRINUSE`, dù `connect()` tới :8082 vẫn còn chỗ.
- **`IP_BIND_ADDRESS_NO_PORT` sửa đúng chuyện đó.** `bind()` chỉ ghi địa chỉ nguồn, còn port được chọn lúc `connect()` như bình thường ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L535-L536)).
- **TIME-WAIT giữ bộ bốn, không giữ port.** Đóng 20 kết nối để lại 20 socket TIME-WAIT trong 60 s ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L124)). Kết nối mới tới :8080 bị từ chối, còn kết nối tới :8082 thì vẫn được.
- **`tcp_tw_reuse` cho `connect()` lấy lại bộ bốn đang TIME-WAIT.** Giá trị mặc định 2 chỉ áp cho loopback ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L117-L141)). Với giá trị 1, kernel dùng lại một bộ bốn đã im lặng ít nhất 1 s, khi timestamp của TCP chứng minh segment cũ không bị nhầm với kết nối mới ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L154-L156)). Bộ đếm `TWRecycled` ghi lại mỗi lần như vậy.
- **UDP không dùng chung port tạm.** Mỗi socket UDP chưa bind lấy một port ngẫu nhiên chưa ai dùng ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L253-L261)), không xét đích. Hết port thì `sendto()` trả `EAGAIN` ([af_inet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L180-L182)).

Một client mở rồi tự đóng kết nối liên tục tới cùng một server chỉ giữ được nhịp này lâu dài:

$$
\frac{28232 \text{ ports}}{60 \text{ s}} \approx 470 \text{ connections/s}
$$

Vượt nhịp đó thì `connect()` bắt đầu trả `EADDRNOTAVAIL`. Cách sửa, từ tốt nhất: giữ kết nối lâu (connection pool, HTTP keep-alive), để server đóng trước cho TIME-WAIT nằm ở server, bật `tcp_tw_reuse`, nới dải port, hay thêm địa chỉ nguồn. Từ Linux 6.3, `IP_LOCAL_PORT_RANGE` còn đặt được dải port riêng cho từng socket ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L130-L153)).

> Proxy chọn địa chỉ nguồn cho kết nối tới backend thì phải dùng `IP_BIND_ADDRESS_NO_PORT`. nginx tự đặt cờ này khi `proxy_bind` chỉ cho địa chỉ mà không cho port ([ngx_event_connect.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/ngx_event_connect.c#L109-L133)). Cloudflare kể chi tiết các cách tránh hết port tạm trong [bài blog này](https://blog.cloudflare.com/how-to-stop-running-out-of-ephemeral-ports-and-start-to-love-long-lived-connections/).

Hướng dẫn cũ trên mạng hay khuyên bật `tcp_tw_recycle`. Option đó đã bị xóa từ Linux 4.12, vì nó làm hỏng kết nối từ nhiều máy đứng sau cùng một NAT.

## 5. Sai lầm thường gặp

1. **Dùng `SO_REUSEADDR` để chạy hai server TCP trên cùng port.** Chỉ socket listen trước thành công (mục 3). Muốn chia kết nối cho nhiều socket thì dùng `SO_REUSEPORT` ở [reuseport.md](../reuseport/reuseport.md).
2. **Chọn port của server nằm trong dải port tạm.** Một kết nối đi ra có thể chiếm port đó trước, và server không bind được kể cả với `SO_REUSEADDR` (mục 3).
3. **`bind()` địa chỉ nguồn với port 0 trước `connect()`.** Port bị giữ cho mọi đích, nên máy hết port sớm hơn nhiều. Đặt `IP_BIND_ADDRESS_NO_PORT` trước `bind()` (mục 4).
4. **Tính số kết nối tối đa của client bằng số port tạm.** Giới hạn đó áp cho từng đích. Với nhiều đích, cùng một port được dùng lại (mục 4).
5. **Mở rồi tự đóng kết nối liên tục tới một server.** Mỗi kết nối để lại TIME-WAIT 60 s, nên client hết port ở khoảng 470 kết nối mỗi giây (mục 4).
6. **Bật `tcp_tw_recycle` theo hướng dẫn cũ.** Option này không còn từ Linux 4.12. Muốn dùng lại TIME-WAIT thì bật `tcp_tw_reuse` (mục 4).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Dải port tạm | `net.ipv4.ip_local_port_range`, mặc định 32768-60999, tức 28232 port |
| Giữ port của server khỏi dải tạm | `net.ipv4.ip_local_reserved_ports` |
| Port dưới 1024 không cần root | Quyền `CAP_NET_BIND_SERVICE`, hay hạ `net.ipv4.ip_unprivileged_port_start` |
| Bind địa chỉ chưa có trên máy | `IP_FREEBIND`, hay `net.ipv4.ip_nonlocal_bind = 1` |
| Chọn địa chỉ nguồn mà vẫn dùng chung port | `IP_BIND_ADDRESS_NO_PORT`, rồi `bind(ip, 0)` |
| Dùng lại bộ bốn đang TIME-WAIT | `net.ipv4.tcp_tw_reuse = 1` |
| Xem ai đang giữ port | `ss -tanp 'sport = :8080'` |
| `EADDRINUSE` | Port đã bị socket khác chiếm |
| `EADDRNOTAVAIL` | Địa chỉ không có trên máy, hay hết port tạm tới một đích |
| `EACCES` | Port dưới 1024 khi thiếu quyền |

</div>

- `SO_REUSEADDR` của TCP chỉ bỏ qua socket không LISTEN. Của UDP thì chia port thật sự.
- Port tạm của TCP được dùng chung giữa các đích. Của UDP thì không.
- Chọn địa chỉ nguồn bằng `bind()` thì luôn kèm `IP_BIND_ADDRESS_NO_PORT`.

## 7. Nguồn tham khảo

- M. Larsen, F. Gont, RFC 6056, *Recommendations for Transport-Protocol Port Randomization*, mục 3.3.4 về thuật toán 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6056)
- M. Cotton và cộng sự, RFC 6335, *Internet Assigned Numbers Authority (IANA) Procedures for the Management of the Service Name and Transport Protocol Port Number Registry*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6335)
- Linux v6.8: [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c), [`net/ipv4/inet_connection_sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c), [`net/ipv4/inet_hashtables.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`ip_local_port_range`, `ip_local_reserved_ports`, `ip_unprivileged_port_start`, `ip_nonlocal_bind`, `tcp_tw_reuse`).
- Man page [ip(7)](https://man7.org/linux/man-pages/man7/ip.7.html), [IP_FREEBIND(2const)](https://man7.org/linux/man-pages/man2/IP_FREEBIND.2const.html), [IP_BIND_ADDRESS_NO_PORT(2const)](https://man7.org/linux/man-pages/man2/IP_BIND_ADDRESS_NO_PORT.2const.html), [IP_LOCAL_PORT_RANGE(2const)](https://man7.org/linux/man-pages/man2/IP_LOCAL_PORT_RANGE.2const.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_REUSEADDR`).
- Microsoft Learn, *Using SO_REUSEADDR and SO_EXCLUSIVEADDRUSE*. [learn.microsoft.com](https://learn.microsoft.com/en-us/windows/win32/winsock/using-so-reuseaddr-and-so-exclusiveaddruse)
- Cloudflare, *How to stop running out of ephemeral ports and start to love long-lived connections*, 2022. [blog.cloudflare.com](https://blog.cloudflare.com/how-to-stop-running-out-of-ephemeral-ports-and-start-to-love-long-lived-connections/)
