# Nhiều socket chung một port (SO_REUSEPORT)

> Đọc sau [port.md](../port/port.md) mục 3, nơi `SO_REUSEADDR` cho thấy nó không chia được port cho hai socket TCP. Note này nói về `SO_REUSEPORT` trên TCP và UDP: nhóm socket chung port được tạo thế nào, kernel chia kết nối và datagram cho các socket trong nhóm ra sao, chuyện gì xảy ra khi một socket đóng, và cách chọn socket bằng BPF. Cách làm ngược lại, nhiều thread cùng chờ trên một socket listen, nằm ở [poll.md](../poll/poll.md).
>
> Điều đáng ngạc nhiên nhất: đóng một trong bốn listener TCP để khởi động lại một worker làm 278 client đang chờ trong hàng đợi của nó nhận RST, dù ba listener kia vẫn chạy (mục 4.1). Còn với UDP, đóng một trong bốn socket làm hai phần ba số flow đổi socket, chứ không phải một phần tư (mục 4.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35 và iproute2 5.15. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> `SO_REUSEPORT` cho nhiều socket bind cùng một địa chỉ và port. Mỗi socket trong nhóm có hàng đợi riêng: hàng đợi accept với TCP, hàng đợi nhận với UDP. Kernel chọn socket cho mỗi kết nối hay datagram mới bằng hash của địa chỉ và port hai đầu, không theo tải. Một socket đóng thì kết nối đang chờ trong nó bị RST, và phần lớn flow đổi socket. Một chương trình BPF có thể thay hash bằng quy tắc riêng.

- **Là gì**: option cho nhiều socket của cùng một user bind chung một địa chỉ và port. Các socket đó thành một nhóm, và mỗi kết nối hay datagram mới tới đúng một socket trong nhóm.
- **Để làm gì**: để nhiều worker, mỗi worker một socket và một hàng đợi, nhận trên cùng một port thay vì tranh nhau một socket. Nhờ vậy tải được chia cho nhiều CPU, và bản mới của server chạy được song song với bản cũ.
- **Vì sao chia theo hash**: hash không cần bảng trạng thái nào, và giữ mọi packet của một flow ở cùng một socket. Server UDP giữ trạng thái theo phiên, như QUIC hay DTLS, cần đúng điều đó.

## 2. Nhóm SO_REUSEPORT

Một socket vào nhóm của socket khác trên cùng port khi đủ các điều kiện sau ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L705-L725) cho TCP, [udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L208-L229) cho UDP):

1. **Mọi socket đặt `SO_REUSEPORT` trước `bind()`**, kể cả socket đầu tiên.
2. **Mọi socket thuộc cùng một user.** Đây là chỗ khác `SO_REUSEADDR` của UDP: process của user khác không chen được vào nhóm, nên không cướp được kết nối hay datagram ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L192-L196), [udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L157-L159)).
3. **Mọi socket bind đúng cùng một địa chỉ.** Socket bind `0.0.0.0` và socket bind địa chỉ cụ thể thuộc hai nhóm khác nhau.
4. **Cùng family, cùng `IPV6_V6ONLY`, cùng card mạng** nếu có `SO_BINDTODEVICE`.

Socket TCP vào nhóm lúc `listen()`, socket UDP lúc `bind()`. Nhóm giữ các socket trong một mảng, theo thứ tự vào nhóm ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L124-L132)). Kernel vẫn tìm socket như thường lệ, theo địa chỉ và port đích. Socket tìm được thuộc một nhóm thì kernel chọn tiếp một socket trong nhóm ([inet_hashtables.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c#L352-L368)).

Không có `SO_REUSEPORT`, nhiều worker vẫn dùng chung được một socket, chẳng hạn cùng gọi `accept()` trên một socket listen. Khi đó mọi worker lấy từ một hàng đợi, nên một worker rảnh luôn lấy được kết nối tiếp theo. Cái giá là tranh nhau một lock, và nhiều worker bị đánh thức cho cùng một kết nối ([poll.md](../poll/poll.md)).

## 3. Chia theo hash

Lab dưới đây dùng mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1. Web server mở bốn listener TCP trên port 8080 và bốn socket UDP trên port 5000, mỗi bộ bốn socket là một nhóm `SO_REUSEPORT`, như bốn worker. Laptop mở 1000 kết nối TCP, rồi gửi một datagram từ mỗi port trong 1000 port, tức 1000 flow UDP. Router văn phòng giữ nguyên port nguồn khi dịch địa chỉ, nên mỗi port của laptop là một flow ở web server. Chương trình đóng cả hai vai: nó mở socket của server trong namespace của web server, mở socket của client trong namespace của laptop, và xem server ngay sau mỗi bước của client. Các phần sau của lab dùng ở mục 4 và 5.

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
// SO_REUSEPORT groups on the web server: four TCP listeners on port 8080,
// four UDP sockets on port 5000, and four more on port 5001 for a BPF filter.
// One program plays both sides. It opens the server sockets inside the
// namespace of the web server and the client sockets inside the namespace of
// the laptop, so that it can look at the server right after each client step.
//   g++ -std=c++17 -O2 -Wall -Wextra group.cpp -o group
//   ./group, inside the network of office.sh
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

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

static std::vector<int> group(int type, int port) {       // four SO_REUSEPORT sockets on 0.0.0.0:port
    std::vector<int> fds;
    for (int i = 0; i < 4; i++) {
        int fd = socket(AF_INET, type | SOCK_NONBLOCK, 0), one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
        sockaddr_in a = address("0.0.0.0", port);
        bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        if (type == SOCK_STREAM) listen(fd, 1024);
        fds.push_back(fd);
    }
    return fds;
}

static std::string queues(const std::vector<int>& listeners) {   // accept queue lengths, "-" if closed
    std::string s;
    for (int fd : listeners) {
        tcp_info info{};
        socklen_t len = sizeof info;
        if (fd >= 0) getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &len);
        s += fd < 0 ? " -" : " " + std::to_string(info.tcpi_unacked);
    }
    return s;
}

static long tcp_ext(const char* field) {                  // a TcpExt counter of /proc/net/netstat
    std::ifstream netstat("/proc/net/netstat");
    std::string names, values, name, value;
    while (std::getline(netstat, names) && std::getline(netstat, values)) {
        std::istringstream n(names), v(values);
        while (names.rfind("TcpExt:", 0) == 0 && n >> name && v >> value)
            if (name == field) return std::stol(value);
    }
    return -1;
}

// Sends one datagram with the byte k from each client socket, then reads
// every server socket and returns which one got the datagram of each client.
static std::vector<int> send_all(const std::vector<int>& clients, const std::vector<int>& servers, int port,
                                 char k = 'x') {
    sockaddr_in web = address("198.51.100.10", port);
    std::map<int, int> socket_of_port;
    for (size_t i = 0; i < clients.size(); i++) {
        sendto(clients[i], &k, 1, 0, reinterpret_cast<sockaddr*>(&web), sizeof web);
        if (i % 100 != 99 && i + 1 != clients.size()) continue;
        pause_ms(10);                                       // let a batch arrive, then empty the queues
        for (size_t s = 0; s < servers.size(); s++) {
            sockaddr_in from{};
            socklen_t len = sizeof from;
            char buf[8];
            while (servers[s] >= 0 && recvfrom(servers[s], buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len) > 0)
                socket_of_port[ntohs(from.sin_port)] = s, len = sizeof from;
        }
    }
    std::vector<int> got;
    for (int fd : clients) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        getsockname(fd, reinterpret_cast<sockaddr*>(&me), &len);
        got.push_back(socket_of_port.count(ntohs(me.sin_port)) ? socket_of_port[ntohs(me.sin_port)] : -1);
    }
    return got;
}

static std::string per_socket(const std::vector<int>& got) {
    int n[4] = {};
    for (int s : got) if (s >= 0) n[s]++;
    return std::to_string(n[0]) + " " + std::to_string(n[1]) + " " + std::to_string(n[2]) + " " + std::to_string(n[3]);
}

static std::vector<int> udp_clients(int n) {              // unbound UDP sockets of the laptop
    std::vector<int> fds;
    for (int i = 0; i < n; i++) fds.push_back(socket(AF_INET, SOCK_DGRAM, 0));
    return fds;
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    enter("web");
    std::vector<int> tcp = group(SOCK_STREAM, 8080), udp = group(SOCK_DGRAM, 5000), quic = group(SOCK_DGRAM, 5001);

    enter("laptop");
    sockaddr_in web = address("198.51.100.10", 8080);
    std::vector<int> conns;
    for (int i = 0; i < 1000; i++) {
        conns.push_back(socket(AF_INET, SOCK_STREAM, 0));
        connect(conns.back(), reinterpret_cast<sockaddr*>(&web), sizeof web);
    }
    pause_ms(100);
    printf("   TCP, 1000 connections: accept queues%s\n", queues(tcp).c_str());
    auto resets = [&] {                                   // clients whose connection was just reset
        int n = 0;
        char c;
        for (int fd : conns) n += recv(fd, &c, 1, MSG_DONTWAIT) < 0 && errno == ECONNRESET;
        return n;
    };
    std::string before = queues({tcp[1]});
    close(tcp[1]), tcp[1] = -1;
    pause_ms(100);
    printf("   close listener 1 with%s waiting: %d clients get ECONNRESET\n", before.c_str(), resets());

    enter("web");
    std::ofstream("/proc/sys/net/ipv4/tcp_migrate_req") << 1;
    long migrated = tcp_ext("TCPMigrateReqSuccess");
    before = queues({tcp[2]});
    close(tcp[2]), tcp[2] = -1;
    pause_ms(100);
    printf("   tcp_migrate_req = 1, close listener 2 with%s waiting: %d ECONNRESET, %ld migrated\n",
           before.c_str(), resets(), tcp_ext("TCPMigrateReqSuccess") - migrated);
    printf("   accept queues now%s\n", queues(tcp).c_str());

    enter("laptop");
    std::vector<int> flows = udp_clients(1000);
    std::vector<int> first = send_all(flows, udp, 5000);
    printf("   UDP, one datagram from each of 1000 ports: per socket %s\n", per_socket(first).c_str());
    std::vector<int> one(1000, flows[0]);
    printf("   UDP, 1000 datagrams from one port: per socket %s\n", per_socket(send_all(one, udp, 5000)).c_str());
    close(udp[1]), udp[1] = -1;
    std::vector<int> again = send_all(flows, udp, 5000);
    int kept = 0;
    for (size_t i = 0; i < flows.size(); i++) kept += again[i] == first[i];
    printf("   close socket 1, the 1000 ports again: per socket %s, %d keep their socket\n", per_socket(again).c_str(), kept);

    std::vector<int> a = udp_clients(4), b = udp_clients(4);     // session k uses port a[k], then b[k]
    std::vector<int> hash_a, hash_b, bpf_a, bpf_b;
    for (int k = 0; k < 4; k++) {
        hash_a.push_back(send_all({a[k]}, quic, 5001, k)[0]);
        hash_b.push_back(send_all({b[k]}, quic, 5001, k)[0]);
    }
    sock_filter code[] = {
        {BPF_LD | BPF_B | BPF_ABS, 0, 0, 0},              // A = first byte after the UDP header
        {BPF_ALU | BPF_AND | BPF_K, 0, 0, 3},             // A = A & 3
        {BPF_RET | BPF_A, 0, 0, 0},                       // index of the socket in the group
    };
    sock_fprog prog{3, code};
    setsockopt(quic[0], SOL_SOCKET, SO_ATTACH_REUSEPORT_CBPF, &prog, sizeof prog);
    for (int k = 0; k < 4; k++) {
        bpf_a.push_back(send_all({a[k]}, quic, 5001, k)[0]);
        bpf_b.push_back(send_all({b[k]}, quic, 5001, k)[0]);
    }
    for (int k = 0; k < 4; k++)
        printf("   session %d: by hash socket %d then %d, by BPF socket %d then %d\n", k, hash_a[k], hash_b[k],
               bpf_a[k], bpf_b[k]);
}
```

```bash
#!/bin/bash
# The network of office.sh. group.cpp opens SO_REUSEPORT groups on the web
# server and clients on the laptop. Needs no root:
#   unshare --user --map-root-user --net --mount bash group.sh
. ./office.sh
./group
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra group.cpp -o group
unshare --user --map-root-user --net --mount bash group.sh
# ->    TCP, 1000 connections: accept queues 234 278 245 243
# ->    close listener 1 with 278 waiting: 278 clients get ECONNRESET
# ->    tcp_migrate_req = 1, close listener 2 with 245 waiting: 0 ECONNRESET, 245 migrated
# ->    accept queues now 348 - - 374
# ->    UDP, one datagram from each of 1000 ports: per socket 237 242 239 282
# ->    UDP, 1000 datagrams from one port: per socket 0 0 0 1000
# ->    close socket 1, the 1000 ports again: per socket 300 0 370 330, 325 keep their socket
# ->    session 0: by hash socket 3 then 0, by BPF socket 0 then 0
# ->    session 1: by hash socket 3 then 1, by BPF socket 1 then 1
# ->    session 2: by hash socket 0 then 0, by BPF socket 2 then 2
# ->    session 3: by hash socket 3 then 2, by BPF socket 3 then 3
```

</details>

Dòng đầu và hai dòng UDP cho thấy cách chia:

- **1000 kết nối TCP chia gần đều**: hàng đợi accept của bốn listener giữ 234, 278, 245 và 243 kết nối. Chương trình đọc số đó bằng `TCP_INFO`, cũng là cột Recv-Q mà `ss -ltn` in cho socket listen ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L3792-L3793)).
- **1000 flow UDP chia gần đều**: 237, 242, 239 và 282 datagram.
- **Một flow tới đúng một socket**: cả 1000 datagram từ một port tới socket 3, ba socket kia không nhận gì.

Kernel tính hash 32 bit của địa chỉ và port hai đầu, với một khóa bí mật chọn ngẫu nhiên cho mỗi lần boot và mỗi network namespace ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L410-L420)). Hash được đổi thành chỉ số trong mảng $n$ socket bằng $\lfloor \text{hash} \times n / 2^{32} \rfloor$ ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L528-L557)). Socket UDP đã `connect()` trong nhóm bị bỏ qua. Socket nào đặt `SO_INCOMING_CPU` thì được ưu tiên khi packet được xử lý trên đúng CPU đó.

> Tải được chia theo flow, không theo việc. Một worker đang bận vẫn nhận đủ phần kết nối của nó, và chúng chờ trong hàng đợi của nó dù worker khác đang rảnh. Cloudflare đo được độ trễ đuôi tăng vì đúng chuyện này ([bài blog](https://blog.cloudflare.com/the-sad-state-of-linux-socket-balancing/)). Với UDP, một client gửi dồn dập chỉ làm bận một socket.

Nhiều server dùng một socket cho mỗi worker. nginx làm vậy khi `listen` có tham số `reuseport` ([tài liệu nginx](https://nginx.org/en/docs/http/ngx_http_core_module.html#listen)). Unbound bật `so-reuseport` mặc định để chia query DNS cho các thread ([unbound.conf.5.in](https://github.com/NLnetLabs/unbound/blob/release-1.19.0/doc/unbound.conf.5.in#L327-L332)).

## 4. Khi một socket đóng

### 4.1. Listener TCP

Đóng một listener trong nhóm thì kernel lấy từng kết nối đang chờ trong hàng đợi accept của nó ra, rồi ngắt kết nối đó bằng RST ([inet_connection_sock.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c#L1385-L1418), [tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2995-L3001)). Dòng thứ hai của lab cho thấy đúng vậy: cả 278 client có kết nối nằm trong listener 1 nhận `ECONNRESET`. Ba listener còn lại vẫn mở, nhưng không nhận hộ các kết nối đó.

Chuyện này xảy ra mỗi khi một worker có socket riêng khởi động lại. Sysctl `net.ipv4.tcp_migrate_req`, có từ Linux 5.14, sửa nó. Khi bật, socket bị đóng được giữ lại trong nhóm ở dạng đã đóng, và kết nối đang chờ của nó chuyển sang một listener khác chọn theo hash ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L465-L488), [L645-L650](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L645-L650)). Dòng thứ ba của lab: đóng listener 2 với 245 kết nối đang chờ thì không client nào nhận RST, và bộ đếm `TCPMigrateReqSuccess` tăng 245. Hàng đợi của listener 0 và 3 tăng từ 234 và 243 lên 348 và 374.

> Mặc định `tcp_migrate_req` là 0. Server dùng `SO_REUSEPORT` cho TCP nên bật nó, hoặc để worker cũ `accept()` hết hàng đợi trước khi đóng. Một chương trình BPF loại `BPF_SK_REUSEPORT_SELECT_OR_MIGRATE` gắn vào nhóm cũng tự chọn được listener nhận kết nối.

### 4.2. Socket UDP

Ở dòng thứ bảy, web server đóng socket 1, và 1000 port gửi lại. Có 242 flow thuộc socket 1 phải đổi socket. Nhưng chỉ 325 flow tới đúng socket cũ, nghĩa là nhiều flow của các socket vẫn mở cũng bị chuyển đi.

Lý do nằm ở cách kernel gỡ socket khỏi mảng. Nó chuyển socket cuối mảng vào chỗ trống rồi giảm số socket ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L134-L147)). Mọi flow sau đó được tính chỉ số với $n = 3$ thay vì 4. Hình dưới chia khoảng hash theo hai cách đó:

<p align="center">
  <img src="images/reuseport_close.svg" alt="Ba thanh theo khoảng hash từ 0 tới 1. Bốn socket: socket 0, 1, 2, 3, mỗi socket một phần tư. Đóng socket 1: ba chỗ là socket 0, 3, 2, mỗi chỗ một phần ba. Flow so với lúc đầu: từ 0 tới 1/4 giữ socket 0, từ 1/4 tới 1/2 thuộc socket 1 đã đóng, từ 1/2 tới 2/3 từ socket 2 sang 3, từ 2/3 tới 3/4 giữ socket 2, từ 3/4 tới 1 từ socket 3 sang 2. Flow giữ socket cũ: 1/4 cộng 1/12 bằng 1/3, lab đếm được 325 trên 1000 flow">
</p>

Chỉ hai khoảng giữ socket cũ: một phần tư đầu ở socket 0, và khoảng từ 2/3 tới 3/4 ở socket 2. Cộng lại là 1/3 số flow, khớp với 325 của lab. Thêm một socket vào nhóm cũng làm phần lớn flow đổi socket, vì $n$ trong phép chia đổi theo.

> Server UDP giữ trạng thái của từng client trong mỗi worker, như server QUIC, DTLS hay game, sẽ mất chỗ của khoảng hai phần ba số client khi một worker khởi động lại. Không chỉ client của worker đó bị ảnh hưởng.

## 5. Chọn socket bằng BPF

Hash còn làm hỏng một trường hợp thường gặp khác. NAT của client có thể đổi port nguồn giữa chừng, hay điện thoại chuyển từ Wi-Fi sang mạng di động. Phiên vẫn là một phiên, nhưng hash đổi, nên datagram tới socket khác. QUIC xử lý chuyện này bằng connection ID: mỗi packet mang ID của kết nối, không phụ thuộc địa chỉ và port (RFC 9000 mục 9).

`SO_ATTACH_REUSEPORT_CBPF` gắn một chương trình BPF classic vào nhóm. Kernel chạy nó trên phần dữ liệu của datagram, sau header UDP, và dùng giá trị trả về làm chỉ số socket ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L498-L526)). Chỉ số không hợp lệ thì kernel quay về chọn theo hash ([sock_reuseport.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c#L600-L603)). Chương trình trong lab chỉ có ba lệnh: lấy byte đầu của dữ liệu, giữ hai bit thấp, rồi trả về. Byte đầu đóng vai một connection ID ngắn.

Bốn dòng cuối của lab gửi bốn phiên tới một nhóm khác, trên port 5001. Mỗi phiên gửi hai datagram từ hai port khác nhau, như một NAT đã cấp port mới cho client:

<div align="center">

| Phiên | Theo hash, port đầu | Theo hash, port sau | Theo BPF, cả hai port |
|:---|---:|---:|---:|
| 0 | Socket 3 | Socket 0 | Socket 0 |
| 1 | Socket 3 | Socket 1 | Socket 1 |
| 2 | Socket 0 | Socket 0 | Socket 2 |
| 3 | Socket 3 | Socket 2 | Socket 3 |

</div>

Theo hash, ba trong bốn phiên đổi socket khi đổi port. Theo BPF, mỗi phiên luôn tới socket mang số của nó.

> Số mà chương trình BPF classic trả về là vị trí trong mảng, không phải một socket cố định. Một socket đóng thì socket cuối nhận vị trí của nó (mục 4.2), và datagram gửi cho vị trí đó tới nhầm socket.

nginx dùng đúng cơ chế này cho QUIC, với directive `quic_bpf` ([tài liệu nginx](https://nginx.org/en/docs/http/ngx_http_v3_module.html#quic_bpf)). Nó dùng BPF extended với một map, nên chọn đúng socket chứ không chọn vị trí trong mảng. nginx tạo một map `BPF_MAP_TYPE_SOCKHASH` từ connection ID tới socket của từng worker, nạp chương trình, rồi gắn bằng `SO_ATTACH_REUSEPORT_EBPF` ([ngx_event_quic_bpf.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/quic/ngx_event_quic_bpf.c#L306), [L330-L345](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/quic/ngx_event_quic_bpf.c#L330-L345)). Chương trình đọc 8 byte đầu của Destination Connection ID, tra map, và chọn socket bằng `bpf_sk_select_reuseport` ([ngx_quic_reuseport_helper.c](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/quic/bpf/ngx_quic_reuseport_helper.c#L104-L125)).

## 6. Sai lầm thường gặp

1. **Mong `SO_REUSEPORT` chia theo tải.** Nó chia theo hash của flow, nên kết nối vẫn chờ một worker bận dù worker khác rảnh (mục 3).
2. **Đóng listener để khởi động lại một worker.** Kết nối đang chờ trong listener đó bị RST, trừ khi bật `tcp_migrate_req` (mục 4.1).
3. **Nghĩ đóng một socket UDP chỉ ảnh hưởng flow của nó.** Với bốn socket, khoảng hai phần ba số flow đổi socket (mục 4.2).
4. **Chỉ đặt `SO_REUSEPORT` trên socket sau.** Socket đầu tiên không có option thì socket sau nhận `EADDRINUSE` (mục 2).
5. **Chạy các worker của một nhóm bằng những user khác nhau.** Socket của user khác không vào được nhóm (mục 2).
6. **Coi số trả về của BPF classic là một socket cố định.** Đó là vị trí trong mảng, và vị trí đổi khi một socket đóng (mục 5).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Tạo nhóm | `SO_REUSEPORT` trên mọi socket, trước `bind()`, cùng user, cùng địa chỉ |
| Socket nhận kết nối hay datagram | $\lfloor \text{hash} \times n / 2^{32} \rfloor$, hash của địa chỉ và port hai đầu |
| Xem hàng đợi của từng listener | `ss -ltn 'sport = :8080'`, cột Recv-Q, mỗi listener một dòng |
| Đóng listener mà không RST | `net.ipv4.tcp_migrate_req = 1`, từ Linux 5.14 |
| Đóng một trong bốn socket UDP | Socket cuối vào chỗ trống, khoảng 1/3 số flow giữ socket cũ |
| Chọn socket theo nội dung | `SO_ATTACH_REUSEPORT_CBPF` trả vị trí trong mảng, hay `SO_ATTACH_REUSEPORT_EBPF` với một sockmap |
| Ưu tiên socket theo CPU | `SO_INCOMING_CPU` trên từng socket |

</div>

- Mỗi socket trong nhóm có hàng đợi riêng, và mỗi flow tới đúng một socket.
- Đóng một listener TCP là RST cho mọi kết nối đang chờ trong nó, nếu không bật `tcp_migrate_req`.
- Trạng thái theo phiên cần một khóa ổn định, như connection ID, chọn bằng BPF.

## 8. Nguồn tham khảo

- J. Iyengar, M. Thomson, RFC 9000, *QUIC: A UDP-Based Multiplexed and Secure Transport*, mục 5.1 về connection ID và mục 9 về connection migration. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9000)
- M. Kerrisk, *The SO_REUSEPORT socket option*, LWN.net, 2013. [lwn.net](https://lwn.net/Articles/542629/)
- Cloudflare, *Why does one NGINX worker take all the load?*, 2017. [blog.cloudflare.com](https://blog.cloudflare.com/the-sad-state-of-linux-socket-balancing/)
- Linux v6.8: [`net/core/sock_reuseport.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock_reuseport.c), [`net/ipv4/inet_hashtables.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_hashtables.c), [`net/ipv4/inet_connection_sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_connection_sock.c), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_migrate_req`).
- nginx 1.26.0: [`src/event/quic/ngx_event_quic_bpf.c`](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/quic/ngx_event_quic_bpf.c), [`src/event/quic/bpf/ngx_quic_reuseport_helper.c`](https://github.com/nginx/nginx/blob/release-1.26.0/src/event/quic/bpf/ngx_quic_reuseport_helper.c), tài liệu [`ngx_http_core_module`](https://nginx.org/en/docs/http/ngx_http_core_module.html#listen) và [`ngx_http_v3_module`](https://nginx.org/en/docs/http/ngx_http_v3_module.html).
- Man page [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_REUSEPORT`, `SO_ATTACH_REUSEPORT_CBPF`, `SO_INCOMING_CPU`).
