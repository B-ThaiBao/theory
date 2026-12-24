# Checksum của UDP (UDP checksum)

> Đọc sau [udp.md](../udp.md) mục 3, và [ip.md](../../../network/ip/ip.md) mục 3.3 về checksum của header IP. Note này đi theo checksum của một datagram: nó được tính thế nào, máy gửi điền nó ra sao, router sửa nó khi nào, máy nhận kiểm nó lúc nào, và vì sao vẫn cần nó khi mỗi link đã có CRC. Cách ứng dụng đọc datagram qua socket nằm ở [receive.md](../../../socket/receive/receive.md).
>
> Điều đáng ngạc nhiên nhất: một datagram hỏng có thể nằm trong hàng đợi của máy nhận, chiếm chỗ, mà kernel chưa biết nó hỏng. Kernel chỉ phát hiện khi chép dữ liệu cho ứng dụng (mục 4). Datagram hỏng ngắn hơn thì bị bỏ ngay lúc tới, với mốc là 76 byte kể cả header. Còn ở máy gửi, capture cho thấy checksum "sai" với datagram bình thường, vì card mạng mới là nơi cộng nốt (mục 3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Checksum UDP là tổng bù một của pseudo-header, header UDP và dữ liệu. Nó phủ từ đầu tới cuối: router chỉ kiểm header IP, và chỉ sửa checksum UDP khi chính router đổi địa chỉ hay port. Máy gửi thường giao cho card mạng tính, máy nhận thường để card mạng kiểm. Khi không có card nào làm hộ, kernel cộng checksum trong lúc chép dữ liệu, để dữ liệu chỉ bị đọc một lần.

- **Là gì**: trường 16 bit cuối của header UDP (RFC 768). Giá trị 0 nghĩa là bên gửi không tính checksum.
- **Để làm gì**: phát hiện datagram bị hỏng trên đường, hay bị giao nhầm máy, nhầm protocol.
- **Vì sao vẫn cần khi link đã có CRC**: CRC chỉ bảo vệ từng chặng. Lỗi sinh ra bên trong router hay trong máy, như bộ nhớ hỏng hay bug, đi tiếp sang chặng sau với một CRC mới và đúng. Phân tích packet bắt trên Internet trong hai năm, Stone và Partridge (2000) thấy từ 1 trong 1100 tới 1 trong 32 000 packet sai checksum TCP, dù CRC của link lẽ ra chỉ để lọt 1 lỗi trong 4 tỷ.

## 2. Cách tính

RFC 768 định nghĩa checksum, còn RFC 1071 giải thích cách tính nhanh. Có bốn bước:

1. Ghép pseudo-header, header UDP với field checksum bằng 0, rồi dữ liệu. Pseudo-header gồm IP nguồn, IP đích, một byte 0, protocol 17 và Length của UDP. Tổng số byte lẻ thì thêm một byte 0 ở cuối.
2. Cộng mọi từ 16 bit. Phần tràn ra khỏi 16 bit được cộng vòng lại vào bit thấp (end-around carry).
3. Lấy bù một của tổng. Kết quả bằng 0 thì gửi `0xffff`, vì 0 dành cho "không có checksum" ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L957-L960)).
4. Bên nhận cộng tất cả, kể cả field checksum. Datagram đúng thì tổng bằng `0xffff`.

Pseudo-header không đi trên đường truyền, hai đầu tự dựng nó từ header IP. RFC 768 thêm nó để chống datagram bị giao nhầm máy. Giả sử bộ nhớ của một router làm hỏng địa chỉ đích, rồi router tính lại checksum của header IP từ đầu sau khi giảm TTL. Header IP mới có checksum đúng, và datagram đi tới một máy khác. Checksum UDP được tính ở máy gửi với địa chỉ đích ban đầu, nên máy nhận nhầm thấy tổng sai và bỏ datagram.

Ví dụ, datagram `usual` trong lab ở mục 3 đi từ laptop `192.168.1.10` tới `198.51.100.10`, Length 108 byte. Tổng của pseudo-header là:

$$
\texttt{c0a8} + \texttt{010a} + \texttt{c633} + \texttt{640a} + \texttt{0011} + \texttt{006c} = \texttt{1}\,\texttt{ec6c} \rightarrow \texttt{ec6c} + \texttt{1} = \texttt{ec6d}
$$

Đó đúng là giá trị mà capture ở laptop thấy trong field checksum, như mục 3 giải thích.

## 3. Máy gửi điền checksum

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1. Laptop gửi cho web server ba datagram theo ba cách: 100 byte từ một socket thường, 100 byte từ một socket đặt `SO_NO_CHECK`, và 3000 byte, phải đi thành ba fragment. Web server in những gì nó nhận. Hai chương trình capture ghi lại frame ở laptop và ở web server, tức trước và sau router văn phòng, nơi chạy NAT.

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
// Three ways a sender fills in the UDP checksum. "send" sends three
// datagrams to port 7000 of the web server: 100 bytes from a usual socket,
// 100 bytes from a socket with SO_NO_CHECK, and 3000 bytes, which travel as
// three fragments. "recv" prints every datagram that arrives on port 7000
// until 1 s of silence.
//   g++ -std=c++17 -O2 -Wall -Wextra sums.cpp -o sums
//   ./sums recv, then ./sums send
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in web{};
    web.sin_family = AF_INET;
    web.sin_port = htons(7000);
    inet_pton(AF_INET, "198.51.100.10", &web.sin_addr);
    auto to = reinterpret_cast<sockaddr*>(&web);
    static char data[3000];

    if (!strcmp(argv[1], "send")) {
        int usual = socket(AF_INET, SOCK_DGRAM, 0), nocheck = socket(AF_INET, SOCK_DGRAM, 0);
        int one = 1;
        setsockopt(nocheck, SOL_SOCKET, SO_NO_CHECK, &one, sizeof one);   // checksum field 0: none
        memset(data, '.', sizeof data);
        memcpy(data, "usual", 5);
        sendto(usual, data, 100, 0, to, sizeof web);
        memcpy(data, "nocheck", 7);
        sendto(nocheck, data, 100, 0, to, sizeof web);
        memcpy(data, "large..", 7);
        sendto(usual, data, 3000, 0, to, sizeof web);
        return 0;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    bind(fd, to, sizeof web);
    timeval tv{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssize_t n;
    while ((n = recv(fd, data, sizeof data, 0)) >= 0) printf("   %zd bytes: \"%.7s\"\n", n, data);
}
```

```bash
#!/bin/bash
# The network of office.sh. The laptop sends the three datagrams of sums.cpp
# to the web server, which prints what arrives. Frames are saved on the
# laptop in sums_laptop.pcap and on the web server in sums_web.pcap. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash sums.sh
. ./office.sh
ip netns exec web ./sums recv & server=$!
./capture laptop:eth0 1500 sums_laptop.pcap & laptop=$!
./capture web:eth0 1500 sums_web.pcap & web=$!
sleep 0.2
ip netns exec laptop ./sums send
wait $server $laptop $web
echo "== nstat -a 'Udp*' on the web server"
ip netns exec web nstat -a 'Udp*' | sed 's/^/   /; s/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra sums.cpp -o sums
unshare --user --map-root-user --net --mount bash sums.sh
# ->    100 bytes: "usual.."
# ->    100 bytes: "nocheck"
# ->    3000 bytes: "large.."
# -> == nstat -a 'Udp*' on the web server
# ->    #kernel
# ->    UdpInDatagrams                  3                  0.0
```

</details>

Cả ba datagram đều tới. Hình dưới là hai capture, với kiểm checksum UDP bật trong Wireshark:

<p align="center">
  <img src="images/checksum_sums.svg" alt="Hai cửa sổ Wireshark. Trên, sums_laptop.pcap với filter udp: frame 3 từ 192.168.1.10 tới 198.51.100.10, 142 byte, checksum 0xec6d, Bad, UDP CHECKSUM INCORRECT, nền đen chữ đỏ; frame 4 checksum 0x0000, Not present. Dưới, sums_web.pcap với filter ip: frame 3 từ 203.0.113.2, checksum 0x66be, Bad; frame 4 checksum 0x0000, Not present; frame 5 và 6 là fragment IPv4 1514 byte; frame 7 là UDP 82 byte, Len=3000, checksum 0x3fbf, Good">
</p>

Field checksum của từng datagram ở hai đầu:

<div align="center">

| Datagram | Ở laptop | Ở web server | Wireshark ở web server |
|:---|---:|---:|:---|
| `usual`, 100 byte | `0xec6d` | `0x66be` | Bad: chỉ là tổng pseudo-header |
| `nocheck`, 100 byte | `0x0000` | `0x0000` | Not present: không có checksum |
| `large`, 3000 byte | `0xba0f` | `0x3fbf` | Good |

</div>

`udp_send_skb` chọn một trong ba cách điền checksum ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L939-L960)):

- **Không có checksum.** Socket đặt `SO_NO_CHECK` thì field để 0 ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L942-L945)). Đó là datagram `nocheck`.
- **Giao cho card mạng.** Kernel chỉ ghi tổng pseudo-header vào field, rồi báo cho card mạng biết checksum nằm ở đâu để card cộng nốt header và dữ liệu ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L829-L836)). Kernel chọn cách này khi datagram vừa một packet và card mạng biết tính checksum ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L1001-L1006)). Đó là datagram `usual`, và `0xec6d` chính là tổng ở mục 2.
- **Tự tính bằng CPU.** Datagram 3000 byte dài hơn MTU, mà card mạng không tính được một checksum trải trên nhiều fragment. Kernel cộng tổng của header và dữ liệu ([udp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h#L140-L149)), rồi thêm pseudo-header ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L953-L960)). Tổng của dữ liệu đã được cộng ngay lúc chép dữ liệu từ ứng dụng vào kernel ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L933-L948)), nên CPU chỉ đọc dữ liệu một lần. Tính lại từ dữ liệu của datagram cũng ra đúng `0xba0f`.

Giữa các namespace của lab không có card mạng thật. veth chuyển datagram `usual` sang router kèm cờ "checksum chưa tính", và máy nhận tin cờ đó, coi như checksum đã đúng ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L4389-L4395)). Vì vậy web server vẫn nhận datagram `usual`, dù field của nó chỉ là tổng dở dang. Trên card mạng thật, card ghi checksum thật trước khi gửi.

Checksum của `usual` và `large` khác nhau ở hai đầu vì router văn phòng đổi địa chỉ nguồn thành `203.0.113.2`. NAT không tính lại từ đầu mà cộng phần chênh của địa chỉ và port vào checksum cũ ([nf_nat_proto.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_proto.c#L38-L63)), theo cách của RFC 1624. Field của `usual` chỉ là tổng pseudo-header, nên sau NAT nó thành tổng pseudo-header với địa chỉ mới:

$$
\texttt{cb00} + \texttt{7102} + \texttt{c633} + \texttt{640a} + \texttt{0011} + \texttt{006c} = \texttt{2}\,\texttt{66bc} \rightarrow \texttt{66bc} + \texttt{2} = \texttt{66be}
$$

Field của `large` là checksum đầy đủ. Sau NAT nó thành `0x3fbf`, đúng bằng checksum tính lại từ đầu với `203.0.113.2`, nên Wireshark báo Good. Checksum 0 thì NAT để nguyên, vì 0 nghĩa là không có checksum ([nf_nat_proto.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_proto.c#L65-L79)).

> Capture ở laptop chỉ thấy fragment đầu của datagram 3000 byte với địa chỉ của laptop. Hai fragment sau mang `203.0.113.2`, nên Wireshark không ghép được datagram, và cửa sổ trên không có nó. Router ghép các fragment để làm NAT, rồi cắt lại theo đường nhanh, và ghi header mới vào vùng dữ liệu mà bản sao của capture cũng đang dùng ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L810-L826)). Chuyện này chỉ xảy ra khi các namespace chung một máy. Bảng trên lấy field checksum của datagram đó từ byte của fragment đầu.

## 4. Máy nhận kiểm checksum

Datagram tới tầng UDP kèm một trạng thái checksum, `ip_summed`, do card mạng hay đường đi trước đó đặt. Trạng thái này quyết định kernel kiểm checksum lúc nào ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L4448-L4514), [udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2293-L2333)):

<div align="center">

| `ip_summed` khi tới | Nghĩa là | Kernel kiểm |
|:---|:---|:---|
| `CHECKSUM_UNNECESSARY` | Card mạng đã kiểm và thấy đúng | Không kiểm lại |
| `CHECKSUM_COMPLETE` | Card mạng đã cộng sẵn tổng của cả packet | Lúc tới, chỉ cộng thêm pseudo-header |
| `CHECKSUM_PARTIAL` | Datagram tới qua veth, máy gửi để việc tính checksum cho card mạng | Không kiểm |
| `CHECKSUM_NONE`, tối đa 76 byte kể cả header UDP | Chưa ai kiểm | Lúc tới, vì tính rất rẻ |
| `CHECKSUM_NONE`, dài hơn | Chưa ai kiểm | Lúc dữ liệu được chép cho ứng dụng |

</div>

Ngưỡng 76 byte là `CHECKSUM_BREAK` ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L4466-L4469)). Với datagram dài hơn, kernel cộng checksum ngay trong lúc chép dữ liệu cho ứng dụng, nên dữ liệu chỉ bị đọc một lần ([core/datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L829-L861)). Kiểm lúc tới thì dữ liệu bị đọc hai lần: một lần khi packet tới, một lần lúc chép, có khi trên hai CPU khác nhau. Đây là cùng một ý với bên gửi ở mục 3, theo chiều ngược lại. Vài thao tác của socket buộc kernel kiểm sớm hơn lúc chép, như gắn filter BPF hay gọi `poll()` trên socket blocking ([poll.md](../../../socket/poll/poll.md) mục 3).

Lab dưới đây giả lập một router của nhà mạng bị hỏng RAM. Router đó lật một bit trong dữ liệu của datagram đang chuyển tiếp, còn header IP vẫn đúng, nên chặng sau vẫn cho datagram đi qua. Một chương trình trên router của nhà mạng gửi datagram qua raw socket. Datagram tốt mang chữ `hello`, datagram hỏng mang chữ `hellm` nhưng giữ checksum của `hello`. Raw socket không giao việc tính checksum cho card mạng, nên datagram tới web server với `CHECKSUM_NONE`. Chương trình trên web server đi qua hai bước. Ở mỗi bước nó in số byte mà hàng đợi đang giữ và bộ đếm `UdpInCsumErrors`. Lab dùng lại `office.sh` và `capture` ở mục 3.

<details>
<summary>Code</summary>

```cpp
// The ISP's router as a router whose memory flips one bit after the check of
// the IP header: through a raw socket it sends the web server a datagram of
// SIZE bytes, "hello" and then dots, from port 6000 to port 7000. "good" sends
// it as it is, "bad" keeps the checksum but turns "hello" into "hellm".
//   g++ -std=c++17 -O2 -Wall -Wextra forge.cpp -o forge
//   ./forge good SIZE, ./forge bad SIZE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <sys/socket.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>

static uint16_t checksum(const uint8_t* data, size_t len, uint32_t sum) {
    for (size_t i = 0; i + 1 < len; i += 2) sum += data[i] << 8 | data[i + 1];
    if (len & 1) sum += data[len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return ~sum & 0xffff;
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    size_t size = atoi(argv[2]), len = 8 + size;
    static uint8_t packet[8 + 1472];
    udphdr* udp = reinterpret_cast<udphdr*>(packet);
    udp->source = htons(6000);
    udp->dest = htons(7000);
    udp->len = htons(len);
    udp->check = 0;
    memset(packet + 8, '.', size);
    memcpy(packet + 8, "hello", 5);
    uint32_t pseudo = 0xc633 + 0x6401 + 0xc633 + 0x640a + IPPROTO_UDP + len;   // 198.51.100.1 -> .10
    udp->check = htons(checksum(packet, len, pseudo));
    if (!strcmp(argv[1], "bad")) packet[8 + 4] ^= 0x02;   // one bit: 'o' becomes 'm'
    int fd = socket(AF_INET, SOCK_RAW, IPPROTO_UDP);       // the kernel adds the IP header
    sockaddr_in web{};
    web.sin_family = AF_INET;
    inet_pton(AF_INET, "198.51.100.10", &web.sin_addr);
    return sendto(fd, packet, len, 0, reinterpret_cast<sockaddr*>(&web), sizeof web) < 0;
}
```

```cpp
// When the kernel checks the checksum of a datagram that no card checked.
// The web server binds port 7000 and waits for SIGUSR1 before each of two
// steps, while the ISP's router sends datagrams with forge. Step 1: a bad and
// a good datagram of 100 bytes wait in the queue, then the server reads once.
// Step 2: a bad datagram of 5 bytes. Each step prints the memory the queue
// holds and the counter UdpInCsumErrors.
//   g++ -std=c++17 -O2 -Wall -Wextra lazy.cpp -o lazy
//   ./lazy
#include <arpa/inet.h>
#include <linux/sock_diag.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

static long csum_errors() {                              // column InCsumErrors of the Udp lines in /proc/net/snmp
    std::ifstream snmp("/proc/net/snmp");
    std::string names, values;
    while (std::getline(snmp, names) && names.rfind("Udp: ", 0) != 0) {}
    std::getline(snmp, values);
    std::istringstream n(names), v(values);
    std::string name, value;
    while (n >> name && v >> value)
        if (name == "InCsumErrors") return std::stol(value);
    return -1;
}

static uint32_t charged(int fd) {                        // receive queue memory, skmem r in ss -m
    uint32_t mem[SK_MEMINFO_VARS] = {};
    socklen_t len = sizeof mem;
    getsockopt(fd, SOL_SOCKET, SO_MEMINFO, mem, &len);
    return mem[SK_MEMINFO_RMEM_ALLOC];
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sigset_t usr1;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    sigprocmask(SIG_BLOCK, &usr1, nullptr);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(7000);
    inet_pton(AF_INET, "198.51.100.10", &addr.sin_addr);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    int signal;
    char buf[1500];

    sigwait(&usr1, &signal);
    printf("   bad and good datagram of 100 bytes: queue holds %u bytes, UdpInCsumErrors %ld\n", charged(fd),
           csum_errors());
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    printf("   one read returns %zd bytes \"%.5s\": UdpInCsumErrors %ld\n", n, buf, csum_errors());

    sigwait(&usr1, &signal);
    printf("   bad datagram of 5 bytes: queue holds %u bytes, UdpInCsumErrors %ld\n", charged(fd), csum_errors());
}
```

```bash
#!/bin/bash
# The network of office.sh. The ISP's router sends the web server datagrams
# through forge, in the two steps of lazy.cpp. Frames reaching the web server
# are saved in lazy.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash lazy.sh
. ./office.sh
ip netns exec web ./lazy & lazy=$!
./capture web:eth0 2000 lazy.pcap & capture=$!
sleep 0.2
step() {                                      # step KIND:SIZE...: send these datagrams, then let lazy go on
    for d in "$@"; do ip netns exec isp ./forge ${d%:*} ${d#*:}; done
    sleep 0.1
    kill -USR1 $lazy
    sleep 0.7
}
step bad:100 good:100
step bad:5
wait $lazy $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra forge.cpp -o forge
g++ -std=c++17 -O2 -Wall -Wextra lazy.cpp -o lazy
unshare --user --map-root-user --net --mount bash lazy.sh
# ->    bad and good datagram of 100 bytes: queue holds 1792 bytes, UdpInCsumErrors 0
# ->    one read returns 100 bytes "hello": UdpInCsumErrors 1
# ->    bad datagram of 5 bytes: queue holds 0 bytes, UdpInCsumErrors 2
```

</details>

Hai bước cho thấy hai trường hợp của `CHECKSUM_NONE`:

- **Datagram 100 byte chờ trong hàng đợi.** Hàng đợi giữ 1792 byte, tức cả hai datagram, mỗi datagram tính 896 byte ([sk_buff.md](../../../foundation/buffer/sk_buff/sk_buff.md) mục 6). `UdpInCsumErrors` vẫn là 0, vì kernel chưa nhìn tới checksum. Lần đọc đầu tiên chép datagram hỏng, thấy tổng sai, bỏ nó, rồi lấy datagram kế tiếp ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1830-L1840), [L1884-L1895](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1884-L1895)). Ứng dụng chỉ thấy `hello`, còn bộ đếm tăng đúng lúc đó.
- **Datagram 5 byte bị bỏ ngay lúc tới.** Kể cả header nó dài 13 byte, dưới 76, nên kernel kiểm trong `__udp4_lib_rcv` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2395-L2396)). Nó không vào hàng đợi, và bộ đếm tăng trước khi ứng dụng làm gì ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2452-L2465)).

Ở cả hai trường hợp, datagram hỏng bị bỏ im lặng, như RFC 1122 mục 4.1.3.4 yêu cầu. Kernel tăng `UdpInCsumErrors` và `UdpInErrors`, và không gửi ICMP nào. Wireshark thì thấy mọi datagram hỏng, nếu bật kiểm checksum UDP ở Preferences, Protocols, UDP:

<p align="center">
  <img src="images/checksum_lazy.svg" alt="Cửa sổ Wireshark mở lazy.pcap. Hai frame ARP, rồi ba datagram UDP từ 198.51.100.1 port 6000 tới 198.51.100.10 port 7000. Frame 3 và 5 nền đen chữ đỏ với nhãn UDP CHECKSUM INCORRECT, frame 3 dài 100 byte và frame 5 dài 5 byte. Frame 4 là datagram tốt, nền xanh nhạt. Phần chi tiết của frame 3 mở User Datagram Protocol, dòng Checksum 0xb960 incorrect, should be 0xbb60 tô đỏ, Checksum Status Bad">
</p>

## 5. Checksum 0 và IPv6

Trên IPv4, checksum 0 nghĩa là bên gửi không tính checksum (RFC 768). Máy nhận vẫn nhận datagram đó ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2315-L2316)), như datagram `nocheck` ở mục 3, và NAT để nguyên giá trị 0. Mất checksum thì dữ liệu hỏng đi thẳng tới ứng dụng. Ví dụ dùng hợp lý là VXLAN: RFC 7348 khuyên gửi checksum UDP bằng 0, và bắt máy nhận chấp nhận giá trị đó. Packet bên trong tunnel vẫn mang checksum TCP hay UDP của riêng nó, nên dữ liệu hỏng vẫn bị phát hiện ở đích cuối.

IPv6 không có checksum trong header IP, nên checksum UDP trở thành bắt buộc. RFC 8200 mục 8.1 yêu cầu máy gửi luôn tính, và máy nhận bỏ mọi datagram có checksum 0. Ngoại lệ duy nhất là tunnel chạy trên UDP, theo các điều kiện của RFC 6936.

## 6. Giới hạn của checksum

Checksum UDP bắt mọi lỗi lật một bit, nhưng không bắt mọi lỗi. Phép cộng bù một có tính giao hoán (RFC 1071), nên hai từ 16 bit đổi chỗ cho nhau vẫn cho cùng một tổng. Hai bit cùng vị trí, một bit lật từ 0 lên 1 ở một từ và một bit lật từ 1 xuống 0 ở từ khác, cũng bù trừ cho nhau.

Đó là lý do lập luận end-to-end của Saltzer, Reed và Clark: kiểm tra ở từng chặng giúp phát hiện lỗi sớm, nhưng chỉ kiểm tra ở hai đầu mới chứng minh dữ liệu đúng. Ứng dụng cần chắc chắn hơn checksum 16 bit thì tự kiểm thêm. QUIC xác thực packet bằng khóa của kết nối, nên một bit lật bất kỳ làm packet đó bị bỏ.

## 7. Sai lầm thường gặp

1. **Thấy checksum sai trong capture ở máy gửi rồi nghi card mạng.** Field chỉ chứa tổng pseudo-header, chờ card mạng cộng nốt (mục 3).
2. **Thấy checksum khác nhau ở hai đầu NAT rồi kết luận datagram bị hỏng.** Router sửa checksum mỗi khi đổi địa chỉ hay port (mục 3).
3. **Tắt checksum để tiết kiệm CPU.** Card mạng thường tính hộ, còn khi CPU phải tính thì tổng được cộng ngay trong lúc chép dữ liệu (mục 3). Tắt checksum chỉ làm dữ liệu hỏng tới thẳng ứng dụng (mục 5).
4. **Nghĩ CRC của Ethernet là đủ.** CRC chỉ bảo vệ một chặng, còn lỗi trong router hay trong máy đi qua được (mục 1, 6).
5. **Chờ `UdpInCsumErrors` tăng ngay khi datagram hỏng tới.** Với datagram dài, bộ đếm chỉ tăng lúc dữ liệu được chép cho ứng dụng (mục 4).
6. **Tin checksum UDP bắt được mọi lỗi.** Hai từ 16 bit đổi chỗ cho nhau vẫn cho cùng một tổng (mục 6).
7. **Gửi checksum 0 trên IPv6.** Máy nhận phải bỏ datagram đó, trừ ở tunnel theo RFC 6936 (mục 5).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Checksum phủ gì | Pseudo-header, header UDP và dữ liệu |
| Pseudo-header IPv4 | IP nguồn, IP đích, 0, protocol 17, Length của UDP |
| Tổng tính ra bằng 0 | Gửi `0xffff` |
| Checksum 0 | IPv4: không có checksum. IPv6: bị bỏ, trừ tunnel |
| Ai tính ở máy gửi | Card mạng nếu datagram vừa một packet, CPU nếu datagram thành fragment, không ai nếu đặt `SO_NO_CHECK` |
| Máy nhận kiểm lúc nào | Card mạng đã kiểm thì thôi. Card đã cộng sẵn, hay datagram tối đa 76 byte, thì kiểm lúc tới. Còn lại kiểm lúc chép cho ứng dụng |
| Datagram sai | Bị bỏ im lặng, tăng `UdpInCsumErrors` và `UdpInErrors` |
| Xem checksum thật trong Wireshark | Preferences, Protocols, UDP, Validate the UDP checksum if possible |

</div>

- Checksum UDP là kiểm tra từ đầu tới cuối, còn CRC và checksum IP chỉ kiểm từng chặng.
- Máy gửi và máy nhận đều cộng checksum trong lúc chép dữ liệu khi không có card mạng làm hộ.
- NAT sửa checksum theo phần chênh, nên hai đầu NAT thấy hai giá trị khác nhau mà đều đúng.

## 9. Nguồn tham khảo

- J. Postel, RFC 768, *User Datagram Protocol*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc768)
- R. Braden, D. Borman, C. Partridge, RFC 1071, *Computing the Internet Checksum*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1071)
- A. Rijsinghani, RFC 1624, *Computation of the Internet Checksum via Incremental Update*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1624)
- R. Braden, RFC 1122, *Requirements for Internet Hosts, Communication Layers*, mục 4.1.3.4 về checksum UDP. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- S. Deering, R. Hinden, RFC 8200, *Internet Protocol, Version 6 (IPv6) Specification*, mục 8.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8200)
- M. Eubanks, P. Chimento, M. Westerlund, RFC 6936, *Applicability Statement for the Use of IPv6 UDP Datagrams with Zero Checksums*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6936)
- M. Mahalingam và cộng sự, RFC 7348, *Virtual eXtensible Local Area Network (VXLAN)*, mục 5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7348)
- J. Stone, C. Partridge, *When the CRC and TCP Checksum Disagree*, ACM SIGCOMM 2000. [conferences.sigcomm.org](https://conferences.sigcomm.org/sigcomm/2000/conf/paper/sigcomm2000-9-1.pdf)
- J. H. Saltzer, D. P. Reed, D. D. Clark, *End-to-End Arguments in System Design*, ACM Transactions on Computer Systems, 1984. [web.mit.edu](https://web.mit.edu/Saltzer/www/publications/endtoend/endtoend.pdf)
- Linux v6.8: [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c), [`include/net/udp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/udp.h), [`include/linux/skbuff.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c), [`net/core/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c), [`net/netfilter/nf_nat_proto.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_proto.c).
