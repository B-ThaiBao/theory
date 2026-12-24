# Mô hình TCP/IP (Internet protocol suite)

> Đọc sau [osi.md](../osi/osi.md), note giải thích tầng, PDU và relay. Note này nói về kiến trúc mà Internet thật sự chạy, và đo nó trên Linux.
>
> Điều đáng ngạc nhiên nhất: mỗi tầng có cuộc bắt tay riêng, và thời gian của chúng cộng dồn. Một request HTTPS mới phải chờ bốn lượt khứ hồi trước khi nhận byte đầu tiên: DNS, TCP, TLS, rồi mới tới HTTP (mục 6). Khi MDD gọi OCM ở bên kia Thái Bình Dương, phần chờ đó tốn 0.5 tới 0.9 s mỗi request, trong khi bản thân request chỉ mất 0.25 s (mục 8.3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, curl 7.81, OpenSSL 3.0.2 và dnsmasq 2.91. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> TCP/IP là kiến trúc của Internet: bốn tầng, với IP ở giữa làm điểm hẹp chung. Mọi ứng dụng chạy trên IP, IP chạy trên mọi loại link, còn những việc khó như tin cậy, thứ tự và mã hóa được đẩy về hai đầu.

- **Là gì**: bộ giao thức Internet (Internet protocol suite) cùng mô hình bốn tầng mô tả nó trong RFC 1122: link, internet, transport và application. Tên gọi lấy từ hai giao thức chính là TCP và IP.
- **Để làm gì**: nối các mạng khác nhau thành một liên mạng (internetwork). Ứng dụng chỉ cần một địa chỉ IP và một port, không cần biết gói đi qua Ethernet, Wi-Fi hay cáp USB.
- **Vì sao chỉ bốn tầng**: giao thức có trước, mô hình được viết sau để mô tả cái đang chạy. Việc của tầng 5 và 6 trong OSI không đủ nhiều để thành giao thức riêng, nên nằm trong ứng dụng. Tầng 1 và 2 đã có chuẩn của từng loại mạng như IEEE 802.3, nên TCP/IP gom chúng vào một tầng link.

## 2. Bốn tầng

### 2.1. Trách nhiệm từng tầng

RFC 1122 mục 1.1.3 mô tả bốn tầng như bảng dưới. Cột cuối cho biết trên Linux tầng đó chạy ở user space hay kernel space (chi tiết ở mục 7.1).

<div align="center">

| Tầng | Trách nhiệm | Giao thức | Đơn vị | Địa chỉ | Trên Linux chạy ở |
|:---|:---|:---|:---|:---|:---|
| Application | Giao thức của ứng dụng, gồm cả biểu diễn dữ liệu | HTTP, DNS, TLS, SSH, WebSocket | message | tên miền, URL | User space: process và thư viện, như curl và OpenSSL |
| Transport | Từ process tới process. TCP thêm tin cậy, thứ tự và điều khiển luồng | TCP, UDP | segment, datagram | port | Kernel space |
| Internet | Đưa packet từ host nguồn tới host đích qua nhiều mạng | IPv4, IPv6, ICMP | packet | địa chỉ IP | Kernel space |
| Link | Đưa frame tới máy bên cạnh trong cùng một mạng | Ethernet, Wi-Fi, ARP | frame | MAC | Kernel space, driver và card mạng |

</div>

Ba câu trong RFC 1122 tóm được tinh thần của kiến trúc:

- Tầng application "gộp chức năng của hai tầng trên cùng của OSI", tức Presentation và Application.
- IP là dịch vụ datagram "không bảo đảm giao tới đích". Datagram có thể tới nơi bị hỏng, bị lặp, sai thứ tự, hoặc không tới. Tầng trên lo phần tin cậy khi cần.
- ICMP "được coi là một phần của IP", dù nó chạy trên IP giống như TCP và UDP.

### 2.2. Đối chiếu với OSI

Hình dưới đặt hai mô hình cạnh nhau, kèm mô hình năm tầng mà sách giáo khoa hay dùng. Mô hình năm tầng tách tầng link thành physical và data link, vì kỹ sư vẫn cần tên riêng cho hai việc đó.

<p align="center">
  <img src="images/models.svg" alt="OSI bảy tầng, mô hình năm tầng và TCP/IP bốn tầng đặt cạnh nhau, kèm giao thức ví dụ của từng tầng">
</p>

Khác biệt quan trọng không nằm ở số tầng, mà ở cách hai mô hình ra đời:

<div align="center">

| Tiêu chí | OSI | TCP/IP |
|:---|:---|:---|
| Ra đời | Mô hình có trước (ISO 7498, 1984), giao thức viết theo sau | Giao thức có trước (Cerf và Kahn 1974, RFC 791 và 793 năm 1981), mô hình viết sau (RFC 1122, 1989) |
| Tầng mạng | Có cả kiểu có kết nối và kiểu không kết nối | Chỉ không kết nối: IP gửi từng datagram độc lập |
| Tầng 5 và 6 | Có giao thức riêng | Nằm trong ứng dụng |
| Tầng 1 và 2 | Có chuẩn riêng của OSI | Dùng chuẩn sẵn có của từng loại mạng |
| Cách chuẩn hóa | Ủy ban của ISO và CCITT | IETF, theo nguyên tắc "rough consensus and running code" |
| Hôm nay | Từ vựng: L2, L3, L4, L7 | Thứ đang chạy trên mọi máy |

</div>

> Số tầng trong ngành vẫn là số của OSI. Trong mô hình TCP/IP, transport là tầng thứ ba tính từ dưới, nhưng không ai gọi load balancer TCP là "L3" ([osi.md](../osi/osi.md) mục 9).

## 3. Đóng gói (encapsulation)

Khi gửi, mỗi tầng đặt header của mình trước dữ liệu của tầng trên. Khi nhận, mỗi tầng đọc header của mình, bỏ nó đi, rồi giao phần còn lại lên trên. [osi.md](../osi/osi.md) mục 3.2 gọi đó là PDU tầng trên trở thành SDU tầng dưới. Mục này xem chuyện đó trên từng byte.

### 3.1. Từng byte của một frame HTTP

Lab nối hai namespace `c` và `s` bằng một cặp veth, rồi cho `curl` gửi một request HTTP. Chương trình dưới đây chờ segment TCP đầu tiên có dữ liệu trên interface `c0`, in frame dạng hex, rồi bóc từng header như kernel bên nhận làm.

<details>
<summary>Code</summary>

```cpp
// Wait for the first TCP segment with data on an interface, then print the
// frame in hex and peel off one header per layer, as the receiving kernel does.
//   g++ -std=c++17 -O2 -Wall -Wextra decap.cpp -o decap
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/socket.h>
#include <cstdint>
#include <cstdio>

static unsigned be16(const uint8_t* p) { return p[0] << 8 | p[1]; }
static unsigned be32(const uint8_t* p) { return be16(p) << 16 | be16(p + 2); }

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll a{};
    a.sll_family = AF_PACKET;
    a.sll_protocol = htons(ETH_P_ALL);
    a.sll_ifindex = if_nametoindex(argv[1]);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);

    static uint8_t f[65536];
    const uint8_t *ip, *tcp, *data;
    ssize_t n;
    for (;;) {                                       // skip ARP, SYN, ACK, ...
        n = recv(fd, f, sizeof f, 0);
        if (n < 54 || be16(f + 12) != 0x0800 || f[23] != 6) continue;   // IPv4, TCP
        ip = f + 14;
        tcp = ip + (ip[0] & 0x0f) * 4;
        data = tcp + (tcp[12] >> 4) * 4;
        if (data < ip + be16(ip + 2)) break;         // this segment carries data
    }

    for (ssize_t i = 0; i < n; i++) {
        if (i % 16 == 0) printf("%04zx ", size_t(i));
        printf(" %02x", f[i]);
        if (i % 16 == 15 || i == n - 1) printf("\n");
    }
    printf("\nethernet  0-13   dst %02x:%02x:%02x:%02x:%02x:%02x  src %02x:%02x:%02x:%02x:%02x:%02x"
           "  type 0x%04x -> IPv4\n", f[0], f[1], f[2], f[3], f[4], f[5],
           f[6], f[7], f[8], f[9], f[10], f[11], be16(f + 12));
    printf("ipv4     14-%td   header %td B  total %u B  ttl %u  %u.%u.%u.%u -> %u.%u.%u.%u"
           "  protocol %u -> TCP\n", tcp - f - 1, tcp - ip, be16(ip + 2), ip[8],
           ip[12], ip[13], ip[14], ip[15], ip[16], ip[17], ip[18], ip[19], ip[9]);
    printf("tcp      %td-%td   header %td B  port %u -> %u  seq %u  ack %u  flags 0x%02x\n",
           tcp - f, data - f - 1, data - tcp, be16(tcp), be16(tcp + 2),
           be32(tcp + 4), be32(tcp + 8), tcp[13]);
    printf("http     %td-%zd  %zd B  \"%.14s\"\n", data - f, n - 1, f + n - data, data);
}
```

```bash
#!/bin/bash
# Capture one HTTP request between two namespaces and take it apart.
#   unshare --user --map-root-user --net --mount bash frame.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 address 02:00:00:00:00:01 netns c type veth \
    peer name s0 address 02:00:00:00:00:02 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n s addr add 10.0.1.3/24 dev s0; ip -n s link set s0 up
ip netns exec s python3 -m http.server 80 --bind 10.0.1.3 --directory "$(mktemp -d)" 2>/dev/null &
sleep 1
ip netns exec c ./decap c0 & sleep 0.5      # starts listening before curl
ip netns exec c curl -s -o /dev/null -H 'Host: demo' http://10.0.1.3/
wait %2
kill %1
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra decap.cpp -o decap
unshare --user --map-root-user --net --mount bash frame.sh
# -> 0000  02 00 00 00 00 02 02 00 00 00 00 01 08 00 45 00
# -> 0010  00 78 df c0 40 00 40 06 44 bb 0a 00 01 02 0a 00
# -> 0020  01 03 a0 3e 00 50 07 e1 22 73 8f 64 98 09 80 18
# -> 0030  01 f6 16 6f 00 00 01 01 08 0a 3f 97 0e f2 b1 cb
# -> 0040  da 8d 47 45 54 20 2f 20 48 54 54 50 2f 31 2e 31
# -> 0050  0d 0a 48 6f 73 74 3a 20 64 65 6d 6f 0d 0a 55 73
# -> 0060  65 72 2d 41 67 65 6e 74 3a 20 63 75 72 6c 2f 37
# -> 0070  2e 38 31 2e 30 0d 0a 41 63 63 65 70 74 3a 20 2a
# -> 0080  2f 2a 0d 0a 0d 0a
# ->
# -> ethernet  0-13   dst 02:00:00:00:00:02  src 02:00:00:00:00:01  type 0x0800 -> IPv4
# -> ipv4     14-33   header 20 B  total 120 B  ttl 64  10.0.1.2 -> 10.0.1.3  protocol 6 -> TCP
# -> tcp      34-65   header 32 B  port 41022 -> 80  seq 132194931  ack 2405734409  flags 0x18
# -> http     66-133  68 B  "GET / HTTP/1.1"
```

</details>

Frame dài 134 byte, gồm ba header và 68 byte HTTP. Bảng dưới đọc các byte quan trọng:

<div align="center">

| Byte | Tầng | Field | Giá trị trong frame |
|:---|:---|:---|:---|
| 0-5 | Link | MAC đích | `02 00 00 00 00 02` |
| 6-11 | Link | MAC nguồn | `02 00 00 00 00 01` |
| 12-13 | Link | EtherType | `08 00`: tầng trên là IPv4 |
| 14 | Internet | Version và độ dài header | `45`: IPv4, header 5 word 32 bit, tức 20 byte |
| 16-17 | Internet | Tổng độ dài | `00 78`, tức 120 byte |
| 22 | Internet | TTL | `40`, tức 64 |
| 23 | Internet | Protocol | `06`: tầng trên là TCP |
| 24-25 | Internet | Checksum của header | `44 bb` |
| 26-33 | Internet | IP nguồn, IP đích | `0a 00 01 02`, `0a 00 01 03` |
| 34-37 | Transport | Port nguồn, port đích | `a0 3e` là 41022, `00 50` là 80 |
| 38-45 | Transport | Sequence, acknowledgment | `07 e1 22 73`, `8f 64 98 09` |
| 46 | Transport | Độ dài header | `80`: 8 word, tức 32 byte |
| 47 | Transport | Cờ | `18`: PSH và ACK |
| 50-51 | Transport | Checksum | `16 6f`, chưa phải checksum thật |
| 54-65 | Transport | Option | NOP, NOP, Timestamps |
| 66-133 | Application | Request HTTP | `GET / HTTP/1.1` cùng ba dòng header |

</div>

Ba field trong bảng là chỗ bên nhận đọc để biết đi tiếp đâu: EtherType ở byte 12-13, protocol ở byte 23 và port đích ở byte 36-37. Mục 4 xem kernel dùng chúng thế nào.

Field checksum TCP là `16 6f` ở mọi lần chạy, dù port và sequence number đổi mỗi lần. Đó chưa phải checksum thật, mà mới là tổng của pseudo-header: hai địa chỉ IP, số protocol và độ dài segment.

$$
\texttt{0x0a00} + \texttt{0x0102} + \texttt{0x0a00} + \texttt{0x0103} + 6 + 100 = \texttt{0x166f}
$$

Phần còn lại của checksum được để cho card mạng tính khi gửi (mục 7.2). Hình dưới vẽ cùng frame đó như các lớp lồng nhau, kèm kích thước của từng PDU.

<p align="center">
  <img src="images/encapsulation.svg" alt="Request HTTP 68 byte được TCP bọc thành segment 100 byte, IPv4 bọc thành packet 120 byte, Ethernet bọc thành frame 134 byte cộng 4 byte FCS">
</p>

### 3.2. Chi phí header

Header gần như có kích thước cố định, nên tỉ lệ dữ liệu trong frame phụ thuộc vào lượng dữ liệu mỗi gói. Một segment không thể dài hơn MTU của link trừ đi header IP và TCP. Phần dữ liệu tối đa đó là MSS (maximum segment size):

$$
\text{MSS} = \text{MTU} - 20_{\text{IPv4}} - 20_{\text{TCP}} = 1500 - 40 = 1460
$$

Linux bật TCP timestamps mặc định, nên mỗi segment còn mang 12 byte option, và dữ liệu thật mỗi segment là 1448 byte. Lab ở mục 7.2 đo được đúng con số này.

<div align="center">

| Gói | Dữ liệu | Header Ethernet, IPv4, TCP | Tỉ lệ dữ liệu trong frame |
|:---|---:|---:|---:|
| Request ở mục 3.1 | 68 B | 14 + 20 + 32 = 66 B | 51% |
| Segment đầy, MTU 1500 | 1448 B | 66 B | 96% |

</div>

> MSS là chỗ tầng transport phải biết về tầng link. TCP đọc MTU của interface để chọn kích thước segment, vì segment lớn hơn MTU sẽ bị cắt nhỏ ở tầng IP, hoặc bị bỏ nếu gói mang cờ "không được cắt". Hai trường hợp đó được đo ở [packet.md](../../packet/packet.md) mục 5 và 6.

## 4. Tách gói (demultiplexing)

Khi đóng gói, mỗi tầng ghi vào header một con số cho biết tầng trên là ai. Bên nhận đọc con số đó để chọn đường đi tiếp. Đó là tách gói (demultiplexing). Nhờ nó, một card mạng phục vụ được hàng trăm process cùng lúc.

### 4.1. Ba khóa chọn tầng trên

<div align="center">

| Bước | Khóa | Ví dụ | Linux v6.8 chọn ở đâu |
|:---|:---|:---|:---|
| Link sang internet | EtherType | `0x0800` IPv4, `0x0806` ARP, `0x86dd` IPv6 | `__netif_receive_skb_core` tìm handler đã đăng ký bằng `dev_add_pack` |
| Internet sang transport | Protocol number | 1 ICMP, 6 TCP, 17 UDP | `ip_protocol_deliver_rcu` tra bảng `inet_protos` |
| Transport sang process | Port, với TCP là bộ bốn | `10.0.1.2:41022 > 10.0.1.3:80` | `tcp_v4_rcv` gọi `__inet_lookup_skb` |

</div>

Code tương ứng trong Linux v6.8:

- IPv4 đăng ký EtherType `0x0800` qua [`ip_packet_type`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1947) và [`dev_add_pack`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L2062). Khi frame tới, [`__netif_receive_skb_core`](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L5480-L5487) tra EtherType trong bảng `ptype_base`.
- TCP và UDP đăng ký protocol 6 và 17 qua [`inet_add_protocol`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1995-L1997). [`ip_protocol_deliver_rcu`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L187-L225) lấy handler từ `inet_protos[protocol]`.
- [`tcp_v4_rcv`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L2203) tìm socket theo bộ bốn: IP nguồn, port nguồn, IP đích, port đích.

TCP chọn socket theo cả bộ bốn, không chỉ theo port đích. Nhờ vậy một server nghe port 443 giữ được hàng nghìn kết nối cùng lúc, vì mỗi kết nối khác nhau ở IP hoặc port của client. Socket đang listen chỉ được chọn khi không có kết nối nào khớp đủ bốn giá trị.

Hình dưới vẽ ba bước đó thành một cây. Nhánh màu đỏ là chỗ không tìm thấy ai, xem tiếp mục 4.2.

<p align="center">
  <img src="images/demux.svg" alt="Frame được chọn theo EtherType tới IPv4, ARP hoặc IPv6; IPv4 chọn theo protocol tới ICMP, TCP hoặc UDP; TCP và UDP chọn theo port tới socket; mỗi bước có nhánh không ai nhận">
</p>

### 4.2. Gói không có nơi nhận

Mỗi bước tách gói đều có thể không tìm thấy ai. Chương trình dưới đây gửi bốn thứ mà bên nhận không chờ: một frame có EtherType lạ `0x88b5`, một packet IP có protocol 253, một datagram UDP tới port 9999 và một SYN tới port 81. Script in các bộ đếm của kernel bên nhận ngay sau đó.

<details>
<summary>Code</summary>

```cpp
// Send one probe that no one on the receiver is waiting for at each layer:
// a TCP port, a UDP port, an IP protocol number and an EtherType.
//   g++ -std=c++17 -O2 -Wall -Wextra demux_miss.cpp -o demux_miss
//   ./demux_miss c0 10.0.1.3 02:00:00:00:00:02
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/ip.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>

static sockaddr_in peer(const char* ip, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static bool readable(int fd, int ms) {
    pollfd p{fd, POLLIN, 0};
    return poll(&p, 1, ms) > 0;
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    const char *dev = argv[1], *ip = argv[2];
    sockaddr_in a = peer(ip, 81);
    auto sa = reinterpret_cast<sockaddr*>(&a);

    int tcp = socket(AF_INET, SOCK_STREAM, 0);         // TCP port 81: nobody listens
    connect(tcp, sa, sizeof a);
    printf("tcp port 81        -> %s\n", strerrorname_np(errno));

    int udp = socket(AF_INET, SOCK_DGRAM, 0);          // UDP port 9999: nobody bound
    a = peer(ip, 9999);
    connect(udp, sa, sizeof a);
    send(udp, "x", 1, 0);
    char b[2048];
    recv(udp, b, sizeof b, readable(udp, 1000) ? 0 : MSG_DONTWAIT);
    printf("udp port 9999      -> %s\n", strerrorname_np(errno));

    int icmp = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP); // IP protocol 253: no handler
    int raw = socket(AF_INET, SOCK_RAW, 253);
    sendto(raw, "x", 1, 0, sa, sizeof a);
    if (readable(icmp, 1000) && recv(icmp, b, sizeof b, 0) > 0) {
        auto h = reinterpret_cast<iphdr*>(b);
        const unsigned char* m = reinterpret_cast<unsigned char*>(b) + h->ihl * 4;
        printf("ip protocol 253    -> ICMP type %u code %u\n", m[0], m[1]);
    }

    int pkt = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL)); // EtherType 0x88b5: no handler
    sockaddr_ll l{};
    l.sll_family = AF_PACKET;
    l.sll_ifindex = if_nametoindex(dev);
    l.sll_halen = 6;
    sscanf(argv[3], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx",
           &l.sll_addr[0], &l.sll_addr[1], &l.sll_addr[2], &l.sll_addr[3], &l.sll_addr[4], &l.sll_addr[5]);
    bind(pkt, reinterpret_cast<sockaddr*>(&l), sizeof l);
    unsigned char f[60] = {};
    memcpy(f, l.sll_addr, 6);                          // dst MAC; src MAC is left zero
    f[12] = 0x88, f[13] = 0xb5;
    sendto(pkt, f, sizeof f, 0, reinterpret_cast<sockaddr*>(&l), sizeof l);
    int frames = 0;
    while (readable(pkt, 1000)) {
        sockaddr_ll from{};
        socklen_t len = sizeof from;
        recvfrom(pkt, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &len);
        frames += from.sll_pkttype != PACKET_OUTGOING;
    }
    printf("ethertype 0x88b5   -> %d frames back in 1 s\n", frames);
}
```

```bash
#!/bin/bash
# What the receiver does with a frame no one at the next layer is waiting for.
#   unshare --user --map-root-user --net --mount bash demux.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c s; do
    ip netns add $n; ip -n $n link set lo up
    ip netns exec $n sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
done
ip link add c0 address 02:00:00:00:00:01 netns c type veth \
    peer name s0 address 02:00:00:00:00:02 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n s addr add 10.0.1.3/24 dev s0; ip -n s link set s0 up
sleep 0.5
ip netns exec c ./demux_miss c0 10.0.1.3 02:00:00:00:00:02
echo "-- receiver counters"
ip netns exec s nstat -az TcpOutRsts UdpNoPorts IpInUnknownProtos IcmpOutDestUnreachs | tail -n +2
printf "%-31s %s\n" rx_dropped "$(ip netns exec s cat /sys/class/net/s0/statistics/rx_dropped)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra demux_miss.cpp -o demux_miss
unshare --user --map-root-user --net --mount bash demux.sh
# -> tcp port 81        -> ECONNREFUSED
# -> udp port 9999      -> ECONNREFUSED
# -> ip protocol 253    -> ICMP type 3 code 2
# -> ethertype 0x88b5   -> 0 frames back in 1 s
# -> -- receiver counters
# -> IpInUnknownProtos               1                  0.0
# -> IcmpOutDestUnreachs             2                  0.0
# -> TcpOutRsts                      1                  0.0
# -> UdpNoPorts                      1                  0.0
# -> rx_dropped                      1
```

</details>

Mỗi tầng phản ứng một kiểu, và mỗi kiểu để lại một bộ đếm:

<div align="center">

| Gửi tới | Bước không ai nhận | Bên nhận làm gì | Bộ đếm tăng | Bên gửi thấy |
|:---|:---|:---|:---|:---|
| EtherType `0x88b5` | Link sang internet | Bỏ im lặng | `rx_dropped` của interface | Không gì cả |
| IP protocol 253 | Internet sang transport | Gửi ICMP protocol unreachable, type 3 code 2 | `IpInUnknownProtos` | Gói ICMP |
| UDP port 9999 | Transport sang process | Gửi ICMP port unreachable, type 3 code 3 | `UdpNoPorts` | `ECONNREFUSED` ở lần `recv()` sau |
| TCP port 81 | Transport sang process | Gửi RST | `TcpOutRsts` | `ECONNREFUSED` ngay ở `connect()` |

</div>

Mỗi dòng ứng với một đoạn code trong Linux v6.8: [`__netif_receive_skb_core`](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L5502-L5508) tăng `rx_dropped` rồi bỏ frame, [`ip_protocol_deliver_rcu`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L212-L219) gửi `ICMP_PROT_UNREACH`, [`__udp4_lib_rcv`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2433-L2434) gửi `ICMP_PORT_UNREACH`, còn [`tcp_v4_rcv`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L2342-L2357) gửi RST.

> Tầng link không có cách báo lỗi. Frame lạ bị bỏ mà không ai được báo, ngoài một bộ đếm. Từ tầng internet trở lên mới có ICMP để nói "không ai nhận". Đó cũng là lý do `ECONNREFUSED` đáng tin: nó chứng minh gói đã tới tận tầng transport của máy đích.

## 5. Nguyên tắc thiết kế

### 5.1. Thắt lưng hẹp IP

Kiến trúc TCP/IP có hình đồng hồ cát. Phía trên có hàng nghìn giao thức ứng dụng, phía dưới có hàng chục loại link, còn ở giữa chỉ có IP. Ứng dụng nào chạy trên IP cũng chạy được trên mọi loại link mà IP chạy được.

<p align="center">
  <img src="images/hourglass.svg" alt="Hình đồng hồ cát: nhiều giao thức ứng dụng ở trên, TCP, UDP và QUIC ở giữa trên, chỉ IP ở eo, nhiều loại link ở dưới gồm Ethernet, Wi-Fi, USB NCM, mạng di động">
</p>

Clark (1988) liệt kê các mục tiêu của kiến trúc theo thứ tự ưu tiên, và "chứa được nhiều loại mạng khác nhau" đứng thứ ba. IP chỉ đòi tầng link một điều: chở được một datagram có kích thước vừa phải, mất cũng được. Đòi ít nên link nào cũng đáp ứng được: cáp đồng, Wi-Fi, mạng di động, và cả cáp USB giữa SMC và MDD (mục 8.1).

Cái giá của thắt lưng hẹp là chính IP rất khó đổi. Muốn thay IP thì mọi host và mọi router phải đổi cùng nhau. IPv6 được chuẩn hóa từ năm 1998, và tới nay vẫn chạy song song với IPv4 chứ chưa thay được nó.

### 5.2. Nguyên lý end-to-end

Saltzer, Reed và Clark (1984) lập luận rằng một chức năng như "dữ liệu tới nơi đúng và đủ" chỉ làm đúng được ở hai đầu, vì chỉ hai đầu biết thế nào là đúng. Mạng ở giữa có thể kiểm thêm để chạy nhanh hơn, nhưng không thay được kiểm tra ở hai đầu.

Ví dụ cụ thể là checksum. Ethernet đã có CRC-32 cho mỗi frame, nên tưởng như TCP không cần checksum riêng. Stone và Partridge (2000) đo trên traffic thật và thấy cứ 1 100 tới 32 000 packet thì có 1 packet sai checksum TCP. Trong khi đó CRC của tầng link lẽ ra chỉ để lọt 1 lỗi trong 4 tỉ. Lỗi sinh ra ở chỗ CRC không phủ tới: bộ nhớ của router, bus, phần mềm trên host. Chỉ checksum từ đầu này tới đầu kia mới bắt được chúng.

Hệ quả thứ hai là trạng thái của kết nối chỉ nằm ở hai đầu. Clark gọi đó là fate-sharing: mất trạng thái của một kết nối là chấp nhận được, nếu cái máy giữ trạng thái đó cũng mất theo. Router không giữ gì về kết nối TCP, nên router khởi động lại thì kết nối vẫn sống, miễn là route có lại trước khi TCP bỏ cuộc.

NAT và firewall có trạng thái phá nguyên tắc này. NAT khởi động lại là mọi kết nối đi qua nó chết, vì bảng ánh xạ port nằm trong NAT chứ không nằm ở hai đầu. [osi.md](../osi/osi.md) mục 4.1 đo được NAT sửa header tầng 3 và 4 của một kết nối đang chạy.

### 5.3. Best effort

IP không hứa gì: gói có thể mất, lặp, sai thứ tự, hoặc hỏng. Lab ở [ip.md](../../../network/ip/ip.md) mục 2.2 đo cả ba chuyện đầu trên một link xấu. Đây là lựa chọn có chủ ý. Không hứa gì thì router đơn giản và rẻ, còn mỗi ứng dụng tự chọn mức tin cậy nó cần:

<div align="center">

| Ứng dụng cần | Chọn | Ví dụ |
|:---|:---|:---|
| Mọi byte, đúng thứ tự | TCP | HTTP/1.1, SSH, tải file |
| Một câu hỏi, một câu trả lời, mất thì tự hỏi lại | UDP | DNS |
| Dữ liệu mới quan trọng hơn dữ liệu cũ | UDP | gọi thoại, video trực tiếp |
| Nhiều dòng độc lập, mất gói ở dòng này không chặn dòng kia | QUIC trên UDP | HTTP/3 |

</div>

### 5.4. Những chỗ phá vỡ phân tầng

RFC 3439 có hẳn một mục tên "Layering Considered Harmful". Phân tầng chặt giúp hiểu và thay thế từng phần, nhưng có lúc tầng này buộc phải biết về tầng kia:

<div align="center">

| Chỗ phá vỡ | Tầng nào biết về tầng nào | Vì sao phải làm |
|:---|:---|:---|
| MSS | Transport đọc MTU của link | Để segment TCP vừa một frame, khỏi bị cắt ở tầng IP (mục 3.2) |
| Pseudo-header trong checksum TCP | Transport tính cả địa chỉ IP | Để phát hiện segment bị giao nhầm host |
| NAT | Router sửa port của transport | Để nhiều máy dùng chung một địa chỉ IP |
| Offload checksum và TSO | Card mạng làm việc của transport | Để CPU không phải tính checksum và cắt segment (mục 7.2) |

</div>

## 6. Bắt tay ở từng tầng

Mỗi tầng có thể có một cuộc hội thoại mở đầu riêng, và chúng chạy nối tiếp nhau. Bắt tay ba bước của TCP được vẽ qua từng chặng ở [connection.md](../../../transport/tcp/connection/connection.md) mục 2.1. Phải có địa chỉ IP mới mở được kết nối TCP. Phải có kết nối TCP mới bắt tay được TLS. Phải xong TLS mới gửi được HTTP. Vì vậy thời gian chờ cộng dồn theo số tầng.

Lab dưới đây đặt router `r` giữa client `c` và server `s`. Router trễ 25 ms mỗi chiều, nên RTT là 50 ms. Server chạy dnsmasq cho tên `demo.lab`, một web server HTTP/1.1 ở port 80, một server TLS 1.3 ở port 443 và một server TLS 1.2 ở port 8443. `curl -w` in thời điểm xong từng giai đoạn, tính từ lúc bắt đầu request.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Time each layer's handshake for one request over a 50 ms round trip.
#   unshare --user --map-root-user --net --mount bash rtt.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done

# c --- r --- s, and r delays every packet by 25 ms each way: RTT 50 ms
ip link add c0 netns c type veth peer name r1 netns r
ip link add r2 netns r type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n c route add default via 10.0.1.1
ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 up
ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 up
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
for d in r1 r2; do ip netns exec r tc qdisc add dev $d root netem delay 25ms; done

# s: DNS for demo.lab, HTTP/1.1 on 80, TLS 1.3 on 443, TLS 1.2 on 8443
mkdir -p /run/systemd/resolve
echo "nameserver 10.0.2.2" > /run/systemd/resolve/stub-resolv.conf
ip netns exec s dnsmasq -d --no-resolv --no-hosts --bind-interfaces \
    --listen-address=10.0.2.2 --address=/demo.lab/10.0.2.2 2>/dev/null &
ip netns exec s python3 -c 'import http.server as h; h.test(HandlerClass=h.SimpleHTTPRequestHandler,
    protocol="HTTP/1.1", port=80, bind="10.0.2.2")' >/dev/null 2>&1 &
openssl req -x509 -newkey rsa:2048 -nodes -subj /CN=demo.lab -days 1 \
    -keyout key.pem -out cert.pem 2>/dev/null
ip netns exec s openssl s_server -quiet -www -accept 443 -cert cert.pem -key key.pem &
ip netns exec s openssl s_server -quiet -www -accept 8443 -tls1_2 -cert cert.pem -key key.pem &
sleep 1
ip netns exec c ping -c1 -q 10.0.2.2 >/dev/null   # fill the ARP caches first

w='dns %{time_namelookup}  tcp %{time_connect}  tls %{time_appconnect}  first byte %{time_starttransfer}\n'
for url in http://demo.lab/ https://demo.lab/ https://demo.lab:8443/; do
    echo "== $url"
    ip netns exec c curl -sk -o /dev/null -w "$w" $url
done
echo "== http://demo.lab/ twice on one connection"
ip netns exec c curl -s -o /dev/null -o /dev/null -w "$w" http://demo.lab/ http://demo.lab/
kill $(jobs -p)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash rtt.sh
# -> == http://demo.lab/
# -> dns 0.051051  tcp 0.101241  tls 0.000000  first byte 0.153659
# -> == https://demo.lab/
# -> dns 0.050958  tcp 0.101134  tls 0.157909  first byte 0.208433
# -> == https://demo.lab:8443/
# -> dns 0.051144  tcp 0.101400  tls 0.208385  first byte 0.258664
# -> == http://demo.lab/ twice on one connection
# -> dns 0.050953  tcp 0.101289  tls 0.000000  first byte 0.153312
# -> dns 0.000048  tcp 0.000048  tls 0.000000  first byte 0.051197
```

</details>

<div align="center">

| Request | DNS xong | TCP xong | TLS xong | Byte đầu tiên | Số RTT |
|:---|---:|---:|---:|---:|---:|
| HTTP, kết nối mới | 51 ms | 101 ms | - | 154 ms | 3 |
| HTTPS TLS 1.3, kết nối mới | 51 ms | 101 ms | 158 ms | 208 ms | 4 |
| HTTPS TLS 1.2, kết nối mới | 51 ms | 101 ms | 208 ms | 259 ms | 5 |
| HTTP, request thứ hai trên cùng kết nối | 0 ms | 0 ms | - | 51 ms | 1 |

</div>

Với HTTPS và TLS 1.3, mỗi tầng tốn đúng một RTT:

$$
t_{\text{first byte}} \approx (1_{\text{DNS}} + 1_{\text{TCP}} + 1_{\text{TLS}} + 1_{\text{HTTP}}) \times \text{RTT} = 4 \times 50 = 200 \text{ ms}
$$

Đo được 208 ms. Phần dư 8 ms là thời gian xử lý ở hai đầu, phần lớn rơi vào bước bắt tay TLS: TLS xong ở 158 ms thay vì 151 ms. Hình dưới vẽ các message của trường hợp này theo thời gian.

<p align="center">
  <img src="images/handshakes.svg" alt="Client hỏi DNS, bắt tay TCP, bắt tay TLS 1.3, gửi HTTP GET; mỗi bước tốn một RTT 50 ms; byte đầu tiên về ở 208 ms">
</p>

Có ba cách bỏ bớt các vòng chờ đó:

- **Giữ kết nối** (keep-alive, connection pool): request sau bỏ qua DNS, TCP và TLS, chỉ còn 1 RTT. MDD dùng cách này khi gọi OCM (mục 8.3).
- **Dùng TLS 1.3 thay TLS 1.2**: bớt 1 RTT, đo được 208 so với 259 ms.
- **Dùng QUIC**: gộp bắt tay transport và TLS vào một RTT, và khi nối lại phiên cũ thì gửi được dữ liệu ngay trong gói đầu tiên (0-RTT).

## 7. TCP/IP trong Linux

### 7.1. User space và kernel space

Trên Linux, ranh giới giữa user space và kernel space trùng với ranh giới giữa tầng application và tầng transport. Process giữ tầng application, kể cả TLS, vì OpenSSL là thư viện chạy trong process. Kernel giữ TCP, IP và phần lớn tầng link. Card mạng làm phần còn lại của tầng link. Hình dưới vẽ request HTTP của mục 3.1 đi qua ba vùng đó, kèm tên hàm kernel trên đường gửi.

<p align="center">
  <img src="images/user_kernel.svg" alt="Ứng dụng HTTP và thư viện TLS ở user space; TCP, IPv4, neighbour và Ethernet, qdisc và driver ở kernel space; MAC và PHY ở card mạng; system call là ranh giới trên, DMA là ranh giới dưới">
</p>

Các hàm trong hình là đường gửi của Linux v6.8:

- [`tcp_sendmsg`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1336) nhận dữ liệu từ system call.
- [`__tcp_transmit_skb`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1281) ghi header TCP.
- [`__ip_queue_xmit`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L456) ghi header IP.
- [`neigh_output`](https://github.com/torvalds/linux/blob/v6.8/include/net/neighbour.h#L529) ghi header Ethernet, với MAC lấy từ bảng ARP.
- [`__dev_queue_xmit`](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L4259) đưa frame qua qdisc xuống driver.

Process chỉ chạm vào kernel qua system call của socket API. Script dưới đây dùng `strace` ghi lại các system call mà curl dùng để gửi một request HTTP và một request HTTPS.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What a process hands to the kernel for one HTTP and one HTTPS request.
#   unshare --user --map-root-user --net --mount bash syscalls.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 netns c type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n s addr add 10.0.1.3/24 dev s0; ip -n s link set s0 up
openssl req -x509 -newkey rsa:2048 -nodes -subj /CN=demo -days 1 \
    -keyout key.pem -out cert.pem 2>/dev/null
ip netns exec s python3 -m http.server 80 --bind 10.0.1.3 --directory "$(mktemp -d)" 2>/dev/null &
ip netns exec s openssl s_server -quiet -www -accept 443 -cert cert.pem -key key.pem &
sleep 1
for url in http://10.0.1.3/ https://10.0.1.3/; do
    echo "== $url"
    ip netns exec c strace -e trace=connect,sendto,write -s 20 -x \
        curl -sk -o /dev/null -H 'Host: demo' $url 2>&1 | grep -E '^(connect|sendto|write)\(5,'
done
kill $(jobs -p)
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash syscalls.sh
# -> == http://10.0.1.3/
# -> connect(5, {sa_family=AF_INET, sin_port=htons(80), sin_addr=inet_addr("10.0.1.3")}, 16) = -1 EINPROGRESS (Operation now in progress)
# -> sendto(5, "GET / HTTP/1.1\r\nHost"..., 68, MSG_NOSIGNAL, NULL, 0) = 68
# -> == https://10.0.1.3/
# -> connect(5, {sa_family=AF_INET, sin_port=htons(443), sin_addr=inet_addr("10.0.1.3")}, 16) = -1 EINPROGRESS (Operation now in progress)
# -> write(5, "\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03\x78\x70\xa4\x9c\xc4\xac\xfa\x76\xe4"..., 517) = 517
# -> write(5, "\x14\x03\x03\x00\x01\x01\x17\x03\x03\x00\x45\x9c\x96\xb2\xdd\x8a\x74\x65\xd7\x24"..., 80) = 80
# -> write(5, "\x17\x03\x03\x00\x55\x24\x53\x0f\x35\xb0\x11\x15\xa4\x9e\x20\x17\xd6\xd6\x66\x5f"..., 90) = 90
# -> write(5, "\x17\x03\x03\x00\x13\x81\x26\x6f\x3c\xf1\x6c\x8b\x7b\x5f\x41\x9f\x92\xde\xc2\xf4"..., 24) = 24
```

</details>

Với HTTP, curl gọi `connect()` rồi `sendto()` với đúng 68 byte, chính là request ở mục 3.1. 66 byte header TCP, IP và Ethernet do kernel viết, và process không bao giờ thấy chúng. `connect()` trả về `EINPROGRESS` vì curl dùng socket non-blocking: bắt tay TCP do kernel làm, process chỉ chờ kết quả.

Với HTTPS, thứ curl đưa xuống kernel đã là các record TLS, do OpenSSL ghi bằng `write()`. Record đầu tiên mở đầu bằng `16 03 01`: record handshake chứa `ClientHello`, đúng version giả mà [handshake.md](../../../application/tls/handshake/handshake.md) mục 2 mô tả. Record 90 byte là chính request 68 byte sau khi mã hóa:

$$
90 = 5_{\text{record header}} + 68_{\text{HTTP}} + 1_{\text{content type}} + 16_{\text{AEAD tag}}
$$

Hai record còn lại là `ChangeCipherSpec` đi cùng `Finished` (80 byte) và alert `close_notify` khi đóng kết nối (24 byte). Kernel chỉ thấy bản mã: TLS nằm trên ranh giới, trong user space.

Loại socket quyết định process tự ghi tới tầng nào:

<div align="center">

| Socket | Ứng dụng tự ghi | Kernel ghi | Dùng ở đâu |
|:---|:---|:---|:---|
| `socket(AF_INET, SOCK_STREAM, 0)` | Dữ liệu | TCP, IP, Ethernet | curl, nginx |
| `socket(AF_INET, SOCK_DGRAM, 0)` | Dữ liệu | UDP, IP, Ethernet | DNS resolver |
| `socket(AF_INET, SOCK_RAW, 253)` | Header tầng transport và dữ liệu | IP, Ethernet | Probe protocol 253 ở mục 4.2 |
| `SOCK_RAW` kèm option `IP_HDRINCL` | Cả header IP | Ethernet | Công cụ quét mạng |
| `socket(AF_PACKET, SOCK_RAW, ...)` | Cả frame Ethernet | Không ghi gì | `tcpdump`, DHCP client, các lab trong note |

</div>

Ranh giới này không cố định. Có những cách dời nó lên hoặc xuống:

<div align="center">

| Cách | Ranh giới dời tới đâu | Dùng ở đâu |
|:---|:---|:---|
| QUIC | Tầng transport chạy trong user space, trên một socket UDP | HTTP/3 trong trình duyệt |
| kTLS | Phần mã hóa record TLS xuống kernel, phần bắt tay vẫn ở user space | nginx gửi file qua HTTPS bằng `sendfile()` |
| TSO, checksum offload | Một phần việc của TCP xuống card mạng (mục 7.2) | Mặc định trên card mạng hiện nay |
| TUN, TAP | Kernel giao packet IP (TUN) hay frame Ethernet (TAP) lên cho một process | VPN như OpenVPN, bản user space của WireGuard |
| DPDK, AF_XDP | Card mạng giao frame thẳng cho process, stack mạng chạy trong user space | Router phần mềm, load balancer tốc độ cao |

</div>

### 7.2. Offload

Kernel không nhất thiết tự cắt segment và tự tính checksum. Nó có thể giao cho card mạng một "segment" lớn tới 64 KiB với checksum để trống. Card mạng cắt nó thành các frame vừa MTU và điền checksum cho từng frame. Đó là TSO (TCP segmentation offload) và checksum offload. GSO (generic segmentation offload) là cùng ý tưởng, nhưng việc cắt dời xuống sát driver khi card mạng không tự cắt được.

Chương trình dưới đây gửi 1 MiB qua TCP và đếm các frame mà stack giao cho interface `c0`. Script chạy hai lần: lần đầu với cấu hình mặc định, lần sau đặt `gso_max_size` bằng 1500 để stack không gộp segment nữa.

<details>
<summary>Code</summary>

```cpp
// Send 1 MiB over TCP, 64 KiB at a time, and look at the frames the stack hands
// to the device: how many, how large, and whether the TCP checksum is filled in.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread offload.cpp -o offload
//   ./offload c0 10.0.1.3 5001
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

static unsigned be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

// One's complement sum of pseudo-header and segment: 0xffff when the checksum is right.
static unsigned tcp_sum(const uint8_t* ip) {
    const uint8_t* tcp = ip + (ip[0] & 0x0f) * 4;
    size_t len = be16(ip + 2) - (tcp - ip);
    uint32_t s = be16(ip + 12) + be16(ip + 14) + be16(ip + 16) + be16(ip + 18) + 6 + len;
    for (size_t i = 0; i + 1 < len; i += 2) s += be16(tcp + i);
    if (len % 2) s += tcp[len - 1] << 8;
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return s;
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    int tap = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));   // ETH_P_ALL also sees outgoing frames
    sockaddr_ll l{};
    l.sll_family = AF_PACKET;
    l.sll_protocol = htons(ETH_P_ALL);
    l.sll_ifindex = if_nametoindex(argv[1]);
    bind(tap, reinterpret_cast<sockaddr*>(&l), sizeof l);

    int frames = 0, unsummed = 0;
    size_t largest = 0;
    std::thread reader([&] {
        std::vector<uint8_t> f(65536 + 14);
        pollfd p{tap, POLLIN, 0};
        while (poll(&p, 1, 500) > 0) {
            sockaddr_ll from{};
            socklen_t fl = sizeof from;
            ssize_t n = recvfrom(tap, f.data(), f.size(), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            const uint8_t* ip = f.data() + 14;
            if (n < 54 || from.sll_pkttype != PACKET_OUTGOING || be16(f.data() + 12) != 0x0800 || ip[9] != 6)
                continue;
            const uint8_t* tcp = ip + (ip[0] & 0x0f) * 4;
            if (be16(ip + 2) == (tcp - ip) + (tcp[12] >> 4) * 4) continue;   // no data
            frames++;
            largest = std::max(largest, size_t(n));
            unsummed += tcp_sum(ip) != 0xffff;
        }
    });

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(atoi(argv[3]));
    inet_pton(AF_INET, argv[2], &a.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    std::vector<char> buf(64 << 10);
    for (int i = 0; i < 16; i++) {               // pause so the capture keeps up
        for (size_t off = 0; off < buf.size();) off += write(fd, buf.data() + off, buf.size() - off);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    close(fd);
    reader.join();

    tpacket_stats st{};
    socklen_t sl = sizeof st;
    getsockopt(tap, SOL_PACKET, PACKET_STATISTICS, &st, &sl);
    printf("data frames: %d  largest: %zu B  checksum not filled in: %d  dropped by tap: %u\n",
           frames, largest, unsummed, st.tp_drops);
}
```

```bash
#!/bin/bash
# What the TCP stack hands to the network device, with and without GSO.
#   unshare --user --map-root-user --net --mount bash offload.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 netns c type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n s addr add 10.0.1.3/24 dev s0; ip -n s link set s0 up
ip netns exec s socat -u TCP-LISTEN:5001,fork,reuseaddr /dev/null &
sleep 0.5
ip -n c link show c0 | grep -o 'mtu [0-9]*'
for size in 65536 1500; do
    ip -n c link set dev c0 gso_max_size $size
    echo "gso_max_size $size"
    ip netns exec c ./offload c0 10.0.1.3 5001
done
kill %1
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread offload.cpp -o offload
unshare --user --map-root-user --net --mount bash offload.sh
# -> mtu 1500
# -> gso_max_size 65536
# -> data frames: 38  largest: 65226 B  checksum not filled in: 38  dropped by tap: 0
# -> gso_max_size 1500
# -> data frames: 736  largest: 1514 B  checksum not filled in: 736  dropped by tap: 0
```

</details>

<div align="center">

| Cấu hình | Số frame dữ liệu | Frame lớn nhất | Frame có checksum TCP đúng |
|:---|---:|---:|---:|
| Mặc định, MTU 1500 | 38 | 65226 B | 0 |
| `gso_max_size 1500` | 736 | 1514 B | 0 |

</div>

Frame 65226 byte trên một link có MTU 1500 không thể có trên dây thật. Đó là super-packet mà stack giao cho driver, chứa 45 segment 1448 byte. Trên card mạng thật, phần cứng cắt nó thành 45 frame 1514 byte trước khi gửi. Trên veth thì không ai cắt: super-packet đi nguyên sang namespace bên kia, vì cả hai đầu nằm chung bộ nhớ của một máy. Checksum cũng vậy: không frame nào có checksum đúng ở cả hai lần chạy, vì checksum offload không phụ thuộc vào GSO.

> Đây là lý do `tcpdump` trên máy gửi hay báo checksum `incorrect` và thấy gói lớn hơn MTU. Bản bắt ở phía gửi là thứ kernel giao cho card mạng, chưa phải thứ đi trên dây. Phía nhận cũng không chắc đúng, vì GRO gộp các frame lại trước khi `tcpdump` thấy. Muốn thấy đúng từng frame thì tắt offload bằng `ethtool -K <dev> tso off gso off gro off` trước khi bắt.

## 8. Ứng dụng trong MDD

### 8.1. SMC và MDD qua cáp USB

**Bài toán.** Trong bộ SMC (Smart Touch), máy tính boot MDD từ tablet SMC qua cổng USB. Giữa hai bên chỉ có sợi cáp USB đó. Ứng dụng trên tablet vẫn cần gọi WebSocket API của backend MDD, và đôi khi MDD cần đi Internet nhờ tablet.

**Cách làm.** MDD không viết giao thức riêng cho USB. SMC bật thêm chức năng NCM (Network Control Model) của USB, một chuẩn của USB-IF để chở frame Ethernet qua USB. Kernel phía máy tính thấy một card mạng Ethernet bình thường. Từ tầng internet trở lên mọi thứ là TCP/IP chuẩn:

- **Link.** Driver `cdc_ncm` tạo một interface có MAC `02:00:00:00:00:02`, và udev đặt tên interface theo MAC đó. Script tìm interface bằng MAC chứ không bằng tên, để đổi cách đặt tên cũng không làm hỏng link ([`setup-guest-network.sh`](code/mdd/setup-guest-network.sh#L20-L41)).
- **Internet.** Hai đầu dùng một mạng `/30` cố định: SMC là `169.254.100.1`, MDD là `169.254.100.2` ([L16-L18](code/mdd/setup-guest-network.sh#L16-L18), [L72](code/mdd/setup-guest-network.sh#L72)). Dải `169.254.0.0/16` là link-local (RFC 3927): router không chuyển tiếp nó, hợp với một link chỉ có hai máy.
- **Không DHCP.** SMC không chạy DHCP server. Nếu NetworkManager quản lý interface này, nó chạy DHCP rồi gỡ địa chỉ tĩnh sau mỗi lần chờ 45 s (FD-7777). MDD báo NetworkManager bỏ qua interface có MAC đó ([`nm-mdd-guest-link.conf`](code/mdd/nm-mdd-guest-link.conf)).
- **Transport và application.** Ứng dụng trên SMC mở kết nối TCP tới port 8081 rồi upgrade lên WebSocket. Backend có `169.254.100.1` trong danh sách địa chỉ được phép ([osi.md](../osi/osi.md) mục 8.2).

Hình dưới vẽ hai stack nối qua cáp USB, kèm đường ra Internet của mục 8.2.

<p align="center">
  <img src="images/smc_link.svg" alt="Máy tính chạy MDD và tablet SMC, mỗi bên một stack WebSocket, TCP, IPv4 169.254.100.x và NCM, nối bằng cáp USB; SMC còn có đường Wi-Fi hoặc mạng di động ra Internet">
</p>

Đây là thắt lưng hẹp của mục 5.1 trong thực tế. Code mạng của backend không cần biết link là USB: socket, TCP và WebSocket chạy y như trên Ethernet. Thứ phải thêm chỉ là cấu hình địa chỉ, route, firewall và một địa chỉ trong danh sách được phép.

### 8.2. Internet qua SMC

**Bài toán.** Có những máy boot MDD không có mạng riêng, trong khi tablet SMC có Wi-Fi hoặc mạng di động. MDD cần đi Internet qua SMC, nhưng chỉ khi đường của chính máy tính không dùng được (FD-7780).

**Cách làm.** Đây hoàn toàn là quyết định ở tầng internet, tức là chọn route ([`smc-internet-fallback.sh`](code/mdd/smc-internet-fallback.sh)):

- **Default route có metric nhỏ.** Khi bật, script thêm default route qua `169.254.100.1` với metric 50. NetworkManager đặt metric 100 cho Ethernet và 600 cho Wi-Fi, nên route qua SMC thắng ([L15-L17](code/mdd/smc-internet-fallback.sh#L15-L17), [L141-L151](code/mdd/smc-internet-fallback.sh#L141-L151)). SMC làm NAT ở phía nó, nên gói ra Internet mang địa chỉ của SMC.
- **DNS đi cùng route.** Resolver được chỉ sang `169.254.100.1`, với domain `~.` để mọi truy vấn đi qua link này ([L114-L131](code/mdd/smc-internet-fallback.sh#L114-L131)). Có route ra Internet mà DNS vẫn trỏ vào một resolver không tới được thì tên miền vẫn không phân giải được.
- **Firewall nhận gói trả lời nhờ conntrack.** Gói trả lời cho các kết nối ra Internet mang địa chỉ của server ở xa, không phải `169.254.100.1`. Chỉ conntrack, thứ nhớ kết nối nào do MDD mở, mới nhận ra chúng ([`setup-guest-network.sh`](code/mdd/setup-guest-network.sh#L87-L89)). Cùng rule đó nhận ICMP báo packet quá lớn nhờ trạng thái `RELATED`, nên Path MTU Discovery vẫn chạy khi đường qua SMC có một chặng MTU nhỏ ([packet.md](../../packet/packet.md) mục 6.2).
- **Thử đường của máy tính bằng `SO_BINDTODEVICE`.** `curl --interface` buộc gói ra đúng interface của máy tính và bỏ qua bảng route, nên route qua SMC không làm sai kết quả ([L48-L56](code/mdd/smc-internet-fallback.sh#L48-L56)).
- **Thử đường qua SMC bằng một route `/32` tạm.** Route tới `1.1.1.1` qua SMC chỉ tồn tại trong lúc thử, để không cướp traffic tới DNS server công cộng mà khách hàng có thể đang dùng ([L76-L88](code/mdd/smc-internet-fallback.sh#L76-L88)).
- **Không đổi route vì một lần chập chờn.** Script chạy lại mỗi 30 s trong vòng lặp của [`smc-link-boot.sh`](code/mdd/smc-link-boot.sh#L34-L42), và mỗi khi NetworkManager báo kết nối thay đổi. Route chỉ được bật sau 2 lần thử liên tiếp cùng kết quả, và chỉ bị gỡ sau 3 lần ([L23-L26](code/mdd/smc-internet-fallback.sh#L23-L26)).

Comment ở đầu script giải thích vì sao route được bật hoặc gỡ hẳn, chứ không để lại làm route dự phòng. Route tới một gateway không chuyển tiếp được là một hố đen, và nó "biến lỗi `ENETUNREACH` tức thì thành timeout TCP hai phút" ([L7-L10](code/mdd/smc-internet-fallback.sh#L7-L10)). Đó đúng là hai dòng `192.0.2.1` (0 ms) và `10.0.4.1` (133 s) đo ở [osi.md](../osi/osi.md) mục 5.1.

### 8.3. Pool kết nối tới OCM

**Bài toán.** Đồng bộ một report lên OCM tốn ba request nhỏ liên tiếp tới cùng một host: HEAD, PUT và POST. Trước FD-8197, mỗi request mở một kết nối riêng. Đo từ Việt Nam tới một OCM ở us-west-2, mỗi request mất 0.7 tới 1.3 s, còn request chạy trên kết nối đã mở chỉ mất khoảng 0.25 s ([`OcmService.cpp`](code/mdd/OcmService.cpp#L41-L49)). Phần chênh lệch là các cuộc bắt tay của mục 6, nhân với RTT qua Thái Bình Dương.

**Cách làm.** libcurl giữ kết nối trong cache của easy handle đã mở nó, và `curl_easy_cleanup` đóng kết nối đó. Code cũ tạo handle mới cho mỗi request rồi dọn nó, nên lần nào cũng trả lại TCP và TLS ([`EzCurl.cpp`](code/mdd/EzCurl.cpp#L286-L313)). FD-8197 thêm một pool easy handle:

- Request bật `reuseConnection` lấy handle từ pool, kèm kết nối còn mở ([L455](code/mdd/EzCurl.cpp#L455)). Report sync bật cờ này cho HEAD, PUT và POST ([`CurlOcmTransport.cpp`](../osi/code/mdd/CurlOcmTransport.cpp#L180)).
- Handle chỉ được trả về pool sau một transfer thành công. Sau lỗi, trạng thái kết nối không rõ nên handle bị đóng ([L558-L562](code/mdd/EzCurl.cpp#L558-L562)).
- Handle nằm yên quá 30 s thì bị đóng ([L327](code/mdd/EzCurl.cpp#L327)). Con số này nhỏ hơn thời gian chờ của load balancer đứng trước OCM: AWS đóng kết nối nhàn rỗi sau 60 s, nginx sau 75 s. Giữ lâu hơn thì dễ dùng lại một kết nối mà đầu kia đã đóng.
- Khi drive rời OCM, `CloseIdleConnections` đóng hết kết nối trong pool ([`OcmService.cpp`](code/mdd/OcmService.cpp#L431), [`DropIdleConnections`](code/mdd/EzCurl.cpp#L404-L413)).

Lab ở mục 6 cho thấy kỳ vọng: request chạy trên kết nối có sẵn chỉ tốn 1 RTT, thay vì 3 tới 5 RTT.

## 9. Sai lầm thường gặp

1. **Nghĩ TCP/IP chỉ có TCP và IP.** Tên gọi lấy từ hai giao thức chính, nhưng bộ giao thức còn có UDP, ICMP, ARP, DNS và hàng trăm giao thức khác.
2. **Nghĩ TCP giữ ranh giới message.** Hai lần `send()` có thể tới nơi trong một lần `recv()`, và một lần `send()` có thể bị cắt thành nhiều segment ([osi.md](../osi/osi.md) mục 3.2). Giao thức tầng trên phải tự đóng khung message.
3. **Tin bản bắt gói phía gửi là thứ đi trên dây.** Với TSO và checksum offload, `tcpdump` phía gửi thấy gói 64 KiB và checksum sai (mục 7.2). Đó không phải lỗi.
4. **Mở kết nối mới cho mỗi request.** Mỗi kết nối HTTPS mới tốn thêm 2 tới 3 RTT trước byte đầu tiên (mục 6). Với server ở xa, phần đó lớn hơn cả bản thân request (mục 8.3).
5. **Chặn hết ICMP cho an toàn.** ICMP mang các lỗi "không có đường", "không ai nhận protocol này" và "packet quá lớn". Chặn hết thì lỗi tức thì biến thành timeout dài. Path MTU Discovery cũng hỏng: kết nối qua VPN mở được nhưng treo ngay khi gửi một segment đầy ([packet.md](../../packet/packet.md) mục 6.2).
6. **Gọi tầng theo số của mô hình TCP/IP.** "Tầng 3" luôn là IP và "tầng 4" luôn là TCP hay UDP, theo số của OSI, dù mô hình TCP/IP chỉ có bốn tầng.
7. **Quên rằng DNS cũng tốn một RTT.** Lần đầu gọi một tên miền phải hỏi resolver trước khi mở được kết nối (mục 6). Kết quả được cache theo TTL của bản ghi, nên lần sau gần như miễn phí.

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Tầng TCP/IP | Tầng OSI | Giao thức | Header | Địa chỉ | Khóa chọn tầng trên | Không ai nhận thì |
|:---|:---|:---|:---|:---|:---|:---|
| Application | 5, 6, 7 | HTTP, DNS, TLS | tùy giao thức | tên miền, URL | - | Mã lỗi của giao thức, như HTTP 404 |
| Transport | 4 | TCP, UDP | TCP 20 tới 60 B, UDP 8 B | port | port, bộ bốn | TCP gửi RST, UDP gửi ICMP 3/3 |
| Internet | 3 | IPv4, IPv6, ICMP | IPv4 20 tới 60 B, IPv6 40 B | IP | protocol number | ICMP 3/2 |
| Link | 1, 2 | Ethernet, Wi-Fi | Ethernet 14 B cộng 4 B FCS | MAC | EtherType | Bỏ im lặng, tăng `rx_dropped` |

</div>

- MSS bằng MTU trừ 40, tức 1460 với MTU 1500. Có TCP timestamps thì còn 1448 byte dữ liệu mỗi segment.
- Request HTTPS mới tốn DNS, TCP, TLS 1.3 và HTTP, tức 4 RTT. TLS 1.2 tốn 5 RTT. Request trên kết nối có sẵn tốn 1 RTT.
- Linux tách gói bằng `dev_add_pack` cho EtherType, `inet_add_protocol` cho protocol, và `__inet_lookup_skb` cho bộ bốn của TCP.
- `tcpdump` phía gửi thấy super-packet trước khi card mạng cắt, và checksum TCP chưa tính.
- Trên Linux, tầng application chạy trong user space (kể cả TLS), tầng transport và internet chạy trong kernel space, tầng link chia giữa kernel và card mạng. Ranh giới user/kernel là system call của socket API.
- IP không hứa gì. Tin cậy, thứ tự và mã hóa nằm ở hai đầu.

## 11. Nguồn tham khảo

- R. Braden (ed.), RFC 1122, *Requirements for Internet Hosts - Communication Layers*, mục 1.1.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- RFC 791 (IPv4), RFC 9293 (TCP), RFC 768 (UDP), RFC 792 (ICMP), RFC 826 (ARP), RFC 894 (IP trên Ethernet). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- V. Cerf, R. Kahn, "A Protocol for Packet Network Intercommunication", IEEE Transactions on Communications 22(5), 1974. [doi](https://doi.org/10.1109/TCOM.1974.1092259)
- D. Clark, "The Design Philosophy of the DARPA Internet Protocols", SIGCOMM 1988. [pdf](http://ccr.sigcomm.org/archive/1995/jan95/ccr-9501-clark.pdf)
- J. Saltzer, D. Reed, D. Clark, "End-to-End Arguments in System Design", ACM Transactions on Computer Systems 2(4), 1984. [pdf](https://web.mit.edu/Saltzer/www/publications/endtoend/endtoend.pdf)
- J. Stone, C. Partridge, "When the CRC and TCP Checksum Disagree", SIGCOMM 2000. [pdf](https://conferences.sigcomm.org/sigcomm/2000/conf/paper/sigcomm2000-9-1.pdf)
- RFC 3439, *Some Internet Architectural Guidelines and Philosophy*, mục 3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3439)
- RFC 3927, *Dynamic Configuration of IPv4 Link-Local Addresses*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3927)
- RFC 8446 (TLS 1.3) và RFC 9000 (QUIC). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- USB-IF, *Network Control Model Devices Specification* v1.0. [usb.org](https://www.usb.org/document-library/network-control-model-devices-specification-v10-and-errata-and-adopters-agreement)
- Linux v6.8: [`net/core/dev.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L5322), [`net/ipv4/af_inet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/af_inet.c#L1947), [`net/ipv4/ip_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L187), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L2161), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L2360).
- Man page [curl(1)](https://curl.se/docs/manpage.html) (biến của `-w`), [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html) (`gso_max_size`), [packet(7)](https://man7.org/linux/man-pages/man7/packet.7.html), [raw(7)](https://man7.org/linux/man-pages/man7/raw.7.html), [udp(7)](https://man7.org/linux/man-pages/man7/udp.7.html).
