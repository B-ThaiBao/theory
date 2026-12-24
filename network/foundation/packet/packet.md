# Packet (gói tin)

> Đọc sau [tcp-ip.md](../model/tcp-ip/tcp-ip.md), nhất là mục 3 về đóng gói. Note này nói về bản thân packet: vì sao mạng chuyển dữ liệu theo từng packet, vì sao packet có giới hạn kích thước, và chuyện gì xảy ra khi packet lớn hơn một chặng trên đường đi. Cấu trúc mà kernel dùng để giữ packet nằm ở [buffer.md](../buffer/buffer.md).
>
> Điều đáng ngạc nhiên nhất: packet quá lớn hiếm khi làm kết nối báo lỗi, mà làm kết nối treo. Trong lab ở mục 6.2, kết nối TCP vẫn mở được, và request 1000 byte xong trong 0.1 ms. Upload 1 MiB trên cùng đường đi thì sau 15 s không có byte nào được ACK, chỉ vì firewall của máy gửi bỏ thông báo ICMP báo packet quá lớn. Cắt packet nhỏ ra cũng không an toàn hơn: qua một link mất 10% packet, datagram bị cắt thành 6 fragment chỉ tới nơi 53% (mục 5.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215 và iptables 1.8.7. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Packet là đơn vị mà mạng chuyển đi: một header mang đủ địa chỉ để mỗi router tự chọn đường, cộng một phần dữ liệu có kích thước giới hạn. Mỗi link có MTU riêng. Packet lớn hơn MTU của một chặng thì bị cắt nhỏ, hoặc bị bỏ kèm một thông báo ICMP. Phần lớn sự cố về kích thước packet xảy ra khi thông báo đó không về tới máy gửi.

- **Là gì**: một khối byte gồm header và payload, đi qua mạng như một đơn vị độc lập. Ở tầng 3 gọi là packet, ở tầng 2 là frame, ở tầng 4 là segment hay datagram ([osi.md](../model/osi/osi.md) mục 2.1).
- **Để làm gì**: để nhiều luồng dữ liệu dùng chung đường truyền. Router không giữ chỗ cho ai: packet nào tới thì xếp hàng rồi đi tiếp (mục 2).
- **Vì sao packet có giới hạn kích thước**: packet càng lớn thì chiếm link càng lâu, cần càng nhiều bộ nhớ ở mỗi chặng, và hỏng một bit là mất cả packet. Mỗi loại link chọn một giới hạn, gọi là MTU (maximum transmission unit) (mục 4).

## 2. Chuyển mạch gói (packet switching)

### 2.1. So với chuyển mạch kênh

Mạng điện thoại cổ điển dùng chuyển mạch kênh (circuit switching). Trước khi hai bên nói, các tổng đài dành riêng một kênh 64 kbit/s suốt cuộc gọi. Internet dùng chuyển mạch gói: dữ liệu được cắt thành packet, mỗi packet mang địa chỉ đích, và mỗi router chuyển tiếp từng packet một.

<div align="center">

| Tiêu chí | Chuyển mạch kênh | Chuyển mạch gói |
|:---|:---|:---|
| Tài nguyên | Giữ một kênh cố định suốt cuộc gọi | Không giữ gì, packet xếp hàng ở mỗi chặng |
| Lúc không có dữ liệu | Kênh bỏ trống, người khác không dùng được | Link phục vụ packet của luồng khác |
| Trước khi gửi | Phải thiết lập kênh qua mọi tổng đài | Gửi ngay, mỗi packet tự mang địa chỉ |
| Độ trễ | Cố định | Thay đổi theo độ dài hàng đợi |
| Khi quá tải | Cuộc gọi mới bị từ chối | Hàng đợi dài ra, rồi packet bị bỏ |
| Một chặng hỏng | Cuộc gọi đứt | Packet sau đi đường khác |

</div>

Lợi ích lớn nhất là ghép kênh thống kê (statistical multiplexing). Traffic của máy tính đến theo từng đợt: trình duyệt tải một trang trong một giây rồi nằm yên cả phút. Dành riêng một kênh cho nó thì kênh trống gần hết thời gian. Chia link theo packet thì một link 1 Gbit/s phục vụ được rất nhiều người, miễn là họ không cùng gửi một lúc.

Cái giá nằm ở hai dòng "Độ trễ" và "Khi quá tải". Khi nhiều luồng cùng gửi, packet phải chờ trong hàng đợi của router, nên độ trễ dao động. Hàng đợi đầy thì packet bị bỏ. IP không che giấu điều đó mà để tầng trên tự xử lý ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 5.3).

### 2.2. Store-and-forward

Router nhận trọn một packet rồi mới chuyển nó đi. Nó cần đủ packet để kiểm FCS của frame, đọc header và chọn đường ra. Cách làm đó gọi là store-and-forward. Hệ quả là mỗi chặng tốn thêm đúng thời gian đẩy cả packet lên dây, gọi là serialization delay:

$$
d = \frac{L}{R}, \qquad \frac{1500 \times 8 \text{ bit}}{10 \text{ Mbit/s}} = 1.2 \text{ ms}
$$

<div align="center">

| Tốc độ link | Thời gian đẩy 1500 byte lên dây |
|:---|---:|
| 10 Mbit/s | 1.2 ms |
| 100 Mbit/s | 120 µs |
| 1 Gbit/s | 12 µs |
| 10 Gbit/s | 1.2 µs |

</div>

Nếu gửi cả message thành một khối, mỗi chặng phải chờ nhận đủ message rồi mới gửi tiếp. Cắt message thành packet thì các chặng làm việc song song như một dây chuyền: chặng sau gửi packet đầu trong lúc chặng trước còn gửi packet thứ hai. Với $h$ chặng, một message $M$ byte gửi nguyên khối, hay $n$ packet $L$ byte:

$$
T_{\text{message}} = h \cdot \frac{M}{R}, \qquad T_{\text{packets}} = (n + h - 1) \cdot \frac{L}{R}
$$

Chương trình dưới đây đo điều đó trên hai chặng 10 Mbit/s. Tốc độ link được giả lập bằng `netem rate`, vì cặp veth không có tốc độ thật. Chương trình gửi cùng 8832 byte dữ liệu theo hai cách: một datagram UDP 8860 byte trên link có MTU 9000, hoặc sáu datagram 1500 byte. Nó đo thời gian từ lúc gửi tới lúc byte cuối cùng tới nơi, lấy trung vị của 5 lần.

<details>
<summary>Code</summary>

```cpp
// Time for 8832 bytes of data to cross two store-and-forward hops of 10 Mbit/s,
// sent as one 8860-byte packet or as six 1500-byte packets.
//   g++ -std=c++17 -O2 -Wall -Wextra pipeline.cpp -o pipeline
//   ./pipeline c s 10.0.2.2      (sender namespace, receiver namespace, receiver)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

static int socket_in(const std::string& ns) {
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + ns).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);               // the socket stays in this namespace
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    setns(home, CLONE_NEWNET);
    close(there);
    close(home);
    return fd;
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    int tx = socket_in(argv[1]), rx = socket_in(argv[2]);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9000);
    inet_pton(AF_INET, argv[3], &to.sin_addr);
    bind(rx, reinterpret_cast<sockaddr*>(&to), sizeof to);
    connect(tx, reinterpret_cast<sockaddr*>(&to), sizeof to);

    const int total = 8832;
    std::vector<char> buf(65536, 'x');
    for (int size : {total, total / 6}) {
        std::vector<double> runs;
        for (int run = 0; run < 5; run++) {
            auto t0 = std::chrono::steady_clock::now();
            for (int sent = 0; sent < total; sent += size) send(tx, buf.data(), size, 0);
            for (int got = 0; got < total;) got += recv(rx, buf.data(), buf.size(), 0);
            auto t1 = std::chrono::steady_clock::now();
            runs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            usleep(100'000);
        }
        std::sort(runs.begin(), runs.end());
        printf("%d packet(s) of %d B: last byte after %.2f ms (median of 5)\n",
               total / size, size + 28, runs[2]);
    }
}
```

```bash
#!/bin/bash
# c --- r --- s, and each hop is a 10 Mbit/s link: the sender's c0 and the
# router's r2 both send at that rate. Needs no root:
#   unshare --user --map-root-user --net --mount bash pipeline.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 netns c type veth peer name r1 netns r
ip link add r2 netns r type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0
ip -n r addr add 10.0.1.1/24 dev r1
ip -n r addr add 10.0.2.1/24 dev r2
ip -n s addr add 10.0.2.2/24 dev s0
for d in c:c0 r:r1 r:r2 s:s0; do ip -n ${d%:*} link set ${d#*:} mtu 9000 up; done
ip -n c route add default via 10.0.1.1
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
ip netns exec c tc qdisc add dev c0 root netem rate 10mbit
ip netns exec r tc qdisc add dev r2 root netem rate 10mbit
ip netns exec c ping -c1 -q 10.0.2.2 >/dev/null   # fill the ARP caches first
./pipeline c s 10.0.2.2
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pipeline.cpp -o pipeline
unshare --user --map-root-user --net --mount bash pipeline.sh
# -> 1 packet(s) of 8860 B: last byte after 14.27 ms (median of 5)
# -> 6 packet(s) of 1500 B: last byte after 8.62 ms (median of 5)
```

</details>

<div align="center">

| Cách gửi | Theo công thức | Đo được |
|:---|---:|---:|
| Một packet 8860 B | 2 × 7.10 = 14.20 ms | 14.27 ms |
| Sáu packet 1500 B | 7 × 1.21 = 8.48 ms | 8.62 ms |

</div>

Công thức tính theo frame, tức cộng thêm 14 byte header Ethernet mà netem cũng tính. Phần dư dưới 0.2 ms là độ trễ của timer và của việc xử lý trong kernel. Hình dưới vẽ hai trường hợp trên cùng một trục thời gian.

<p align="center">
  <img src="images/store_forward.svg" alt="Một packet 8860 byte chiếm link thứ nhất 7.1 ms rồi link thứ hai thêm 7.1 ms, xong ở 14.2 ms; sáu packet 1500 byte chạy như dây chuyền trên hai link và xong ở 8.5 ms">
</p>

> Đây là một lý do để giữ packet nhỏ: dây chuyền ngắn hơn, và packet của luồng khác không phải chờ lâu. Trên uplink 1 Mbit/s, một packet thoại 200 byte xếp sau một packet 1500 byte phải chờ thêm 12 ms. Một số switch tầng 2 dùng cut-through, tức chuyển frame đi ngay khi đọc xong MAC đích. Router thì gần như luôn store-and-forward.

## 3. Header của packet

Mỗi packet gồm header và payload. Header cho mạng biết phải làm gì với packet. Payload là dữ liệu của tầng trên, mạng chuyển nó đi mà không đọc. Một số giao thức tầng 2 còn thêm trailer ở cuối, như FCS 4 byte của Ethernet ([osi.md](../model/osi/osi.md) mục 3.2).

### 3.1. Header IPv4

Header IPv4 dài 20 byte khi không có option. Hình dưới vẽ các field theo đúng vị trí bit, tô màu theo việc mà field đó phục vụ.

<p align="center">
  <img src="images/ipv4_header.svg" alt="Header IPv4 năm hàng 32 bit: Version, IHL, DSCP và ECN, Total Length; Identification, Flags, Fragment Offset; TTL, Protocol, Header Checksum; Source Address; Destination Address">
</p>

Bảng dưới ghi mỗi field để làm gì, và router làm gì với nó khi chuyển tiếp packet:

<div align="center">

| Field | Số bit | Để làm gì | Router làm gì |
|:---|---:|:---|:---|
| Version, IHL | 4 + 4 | Phiên bản 4. Độ dài header tính theo từ 4 byte, 5 là 20 byte | Đọc |
| DSCP, ECN | 6 + 2 | Lớp dịch vụ cho QoS. ECN báo nghẽn thay vì bỏ packet | Có thể đánh dấu ECN khi hàng đợi dài |
| Total Length | 16 | Độ dài cả packet, tối đa 65 535 byte | Đặt lại khi cắt packet |
| Identification | 16 | Số chung của mọi fragment cắt từ một datagram | Giữ nguyên |
| Flags | 3 | DF cấm cắt packet, MF báo còn fragment phía sau | Đọc DF, đặt MF khi cắt |
| Fragment Offset | 13 | Vị trí của fragment trong datagram, đơn vị 8 byte | Đặt khi cắt |
| TTL | 8 | Số chặng còn được đi, để packet không chạy vòng mãi | Trừ 1. Về 0 thì bỏ packet và gửi ICMP |
| Protocol | 8 | Tầng trên là ai: 1 ICMP, 6 TCP, 17 UDP | Chỉ firewall và NAT đọc |
| Header Checksum | 16 | Phát hiện header bị hỏng | Tính lại sau khi trừ TTL |
| Source, Destination | 32 + 32 | Địa chỉ nguồn và đích | Chọn đường theo đích. NAT sửa một trong hai |

</div>

> Router đọc và sửa header của mọi packet, nhưng không đụng tới payload. Ba field ở hàng thứ hai của hình chỉ phục vụ phân mảnh. Mục 5 cho thấy chúng hoạt động thế nào, và vì sao IPv6 bỏ chúng khỏi header chính.

Byte thật của một packet qua ba link, và giá trị mà Linux đặt vào từng field, nằm ở [ip.md](../../network/ip/ip.md) mục 3.

### 3.2. Header IPv6

Header IPv6 dài gấp đôi nhưng bắt router làm ít việc hơn:

<div align="center">

| Khác biệt | IPv4 | IPv6 |
|:---|:---|:---|
| Độ dài header | 20 tới 60 byte | 40 byte cố định, option nằm trong extension header |
| Checksum của header | Có, tính lại ở mỗi chặng | Không có. Tầng 2 và tầng 4 đã có checksum riêng |
| Ai được cắt packet | Máy gửi và router | Chỉ máy gửi, bằng Fragment extension header |
| Đếm chặng | TTL | Hop Limit, cùng ý nghĩa |
| MTU tối thiểu của link | 68 byte | 1280 byte |

</div>

Hai thay đổi đầu giúp router chạy nhanh hơn: header có độ dài cố định, và không phải tính lại checksum ở mỗi chặng. Thay đổi thứ ba đẩy việc cắt packet về máy gửi, nên mọi máy IPv6 đều phải tìm path MTU (mục 6).

## 4. Kích thước packet

### 4.1. MTU

MTU là số byte lớn nhất mà một link chở được trong một frame, không tính header tầng 2. Đường đi qua nhiều link, nên packet lớn nhất đi được từ đầu này tới đầu kia bằng MTU nhỏ nhất trên đường. Giá trị đó gọi là path MTU.

<div align="center">

| Link | MTU | Từ đâu ra |
|:---|---:|:---|
| Ethernet | 1500 | RFC 894, giữ nguyên từ thập niên 1980 |
| Jumbo frame trong data center | 9000 | Không có trong chuẩn IEEE, phải bật trên mọi card mạng và switch |
| PPPoE trên cáp quang, DSL | 1492 | Header PPPoE và PPP lấy 8 byte của frame Ethernet (RFC 2516) |
| WireGuard | 1420 | Chừa 80 byte cho IPv6, UDP và header WireGuard ([device.c](https://github.com/torvalds/linux/blob/v6.8/drivers/net/wireguard/device.c#L282-L298)) |
| Loopback của Linux | 65536 | Không có dây, chỉ giới hạn bởi bộ nhớ ([loopback.c](https://github.com/torvalds/linux/blob/v6.8/drivers/net/loopback.c#L203)) |
| Tối thiểu của IPv6 | 1280 | Mọi link chở IPv6 phải đạt (RFC 8200 mục 5) |
| Tối thiểu của IPv4 | 68 | Mọi router phải chuyển được packet cỡ này mà không cắt (RFC 791 mục 3.2) |

</div>

TCP biết MTU của interface của chính nó và chọn MSS theo đó ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 3.2). Nó không biết MTU của những link ở xa. Mục 6 nói về cách tìm ra path MTU.

### 4.2. Packet lớn và packet nhỏ

Kích thước packet là một sự đánh đổi. Mỗi yếu tố dưới đây kéo về một phía:

<div align="center">

| Yếu tố | Packet lớn | Packet nhỏ | Số đo |
|:---|:---|:---|:---|
| Header | Phần lớn frame là dữ liệu | Header chiếm phần đáng kể | Dữ liệu chiếm 96% frame với segment 1448 byte, 51% với request 68 byte ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 3.2) |
| CPU | Ít packet cho cùng lượng dữ liệu | Nhiều packet, nhiều lần xử lý | Khoảng 530 ns cho mỗi skb trên đường gửi UDP ([buffer.md](../buffer/buffer.md) mục 5) |
| Độ trễ mỗi chặng | Chiếm link lâu, packet khác phải chờ | Dây chuyền ngắn | 14.27 so với 8.62 ms ở mục 2.2 |
| Lỗi bit | Hỏng một bit là mất nhiều dữ liệu | Mỗi lần hỏng mất ít dữ liệu | - |
| Path MTU | Vượt path MTU thì bị cắt hoặc bị bỏ | Đi qua mọi link | Mục 5 và 6 |

</div>

Con số dễ quên nhất là số packet mỗi giây. Trên dây, mỗi frame Ethernet tốn thêm 20 byte cho preamble và khoảng nghỉ giữa hai frame (inter-frame gap). Frame nhỏ nhất dài 64 byte, frame thường lớn nhất dài 1518 byte:

$$
\text{pps} = \frac{R}{(\text{frame} + 20) \times 8}, \qquad \frac{10^{10}}{(64 + 20) \times 8} \approx 14.88 \times 10^{6}
$$

<div align="center">

| Link | Frame 64 B | Frame 1518 B |
|:---|---:|---:|
| 1 Gbit/s | 1.49 triệu | 81 274 |
| 10 Gbit/s | 14.88 triệu | 812 744 |
| 100 Gbit/s | 148.81 triệu | 8.13 triệu |

</div>

> Ở 10 Gbit/s với frame nhỏ nhất, mỗi packet chỉ có 67 ns. Một core chạy stack thường của Linux gửi được khoảng 1.9 triệu skb mỗi giây ([buffer.md](../buffer/buffer.md) mục 5). Muốn đạt tốc độ packet cao hơn thì phải gom packet (GSO, GRO) hoặc đi vòng qua stack (XDP, DPDK).

## 5. Phân mảnh (fragmentation)

Khi một packet IPv4 lớn hơn MTU của link kế tiếp và không có cờ DF, nút đang giữ nó cắt nó thành nhiều fragment. Nút đó có thể là máy gửi hoặc một router ở giữa. Chỉ máy đích ghép các fragment lại.

### 5.1. Cách IPv4 cắt packet

Mỗi fragment là một packet IPv4 đầy đủ, với header chép từ packet gốc. Ba field của header cho máy đích biết cách ghép:

- **Identification** giống nhau ở mọi fragment của cùng một datagram.
- **Fragment Offset** ghi vị trí của phần dữ liệu trong datagram gốc, tính theo đơn vị 8 byte.
- **MF** (more fragments) bằng 1 ở mọi fragment, trừ fragment cuối.

Vì offset tính theo 8 byte, dữ liệu của mọi fragment trừ fragment cuối phải là bội của 8:

$$
\text{data} = \left\lfloor \frac{\text{MTU} - 20}{8} \right\rfloor \times 8, \qquad 1500 \to 1480, \qquad 1400 \to 1376
$$

Linux tính đúng như vậy khi dựng fragment ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L988)).

Chương trình dưới đây gửi một datagram UDP 3000 byte từ `c` tới `s` qua router `r`. Link của `c` có MTU 1500, link từ `r` tới `s` có MTU 1400. Chương trình mở một socket `AF_PACKET` trên cả hai link và in mọi packet mang một phần của datagram. Script đi kèm in thêm bộ đếm phân mảnh của kernel ở ba namespace.

<details>
<summary>Code</summary>

```cpp
// Send one 3000-byte UDP datagram and print every IPv4 packet that carries a
// piece of it, on each link given as namespace:interface.
//   g++ -std=c++17 -O2 -Wall -Wextra frags.cpp -o frags
//   ./frags c s 10.0.2.2 c:c0 s:s0     (sender, receiver, receiver address, taps)
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

static unsigned be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

// Runs make() inside network namespace ns; the socket it returns stays there.
template <class F> static int in_ns(const std::string& ns, F make) {
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + ns).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);
    int fd = make();
    setns(home, CLONE_NEWNET);
    close(there);
    close(home);
    return fd;
}

static int open_tap(const std::string& dev) {
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll a{};
    a.sll_family = AF_PACKET;
    a.sll_protocol = htons(ETH_P_ALL);
    a.sll_ifindex = if_nametoindex(dev.c_str());
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    return fd;
}

static void print_fragment(const std::string& dev, const uint8_t* f, size_t n) {
    if (n < 34 || be16(f + 12) != 0x0800) return;      // IPv4 only
    const uint8_t* ip = f + 14;
    if (ip[9] != 17) return;                            // UDP and its fragments only
    unsigned hlen = (ip[0] & 0x0f) * 4, total = be16(ip + 2), flags = be16(ip + 6);
    unsigned offset = (flags & 0x1fff) * 8;
    printf("%-3s id 0x%04x  total %4u  offset %4u  DF %u  MF %u  data %4u",
           dev.c_str(), be16(ip + 4), total, offset, flags >> 14 & 1, flags >> 13 & 1, total - hlen);
    if (offset == 0) printf("  (UDP header: length %u)", be16(ip + hlen + 4));
    printf("\n");
}

int main(int argc, char** argv) {
    if (argc < 5) return 1;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9000);
    inet_pton(AF_INET, argv[3], &to.sin_addr);
    int rx = in_ns(argv[2], [] { return socket(AF_INET, SOCK_DGRAM, 0); });
    bind(rx, reinterpret_cast<sockaddr*>(&to), sizeof to);
    int tx = in_ns(argv[1], [] { return socket(AF_INET, SOCK_DGRAM, 0); });

    std::vector<pollfd> taps;
    std::vector<std::string> devs;
    std::vector<std::vector<std::string>> seen;
    for (int i = 4; i < argc; i++) {
        std::string spec = argv[i], ns = spec.substr(0, spec.find(':'));
        devs.push_back(spec.substr(spec.find(':') + 1));
        taps.push_back({in_ns(ns, [&] { return open_tap(devs.back()); }), POLLIN, 0});
    }

    std::vector<char> data(3000, 'x');
    sendto(tx, data.data(), data.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    uint8_t f[65536];
    std::vector<std::vector<std::vector<uint8_t>>> frames(taps.size());
    while (poll(taps.data(), taps.size(), 500) > 0) {   // stop after 0.5 s of silence
        for (size_t i = 0; i < taps.size(); i++) {
            if (!(taps[i].revents & POLLIN)) continue;
            ssize_t n = recv(taps[i].fd, f, sizeof f, 0);
            if (n > 0) frames[i].emplace_back(f, f + n);
        }
    }
    for (size_t i = 0; i < taps.size(); i++)
        for (auto& fr : frames[i]) print_fragment(devs[i], fr.data(), fr.size());
    ssize_t got = recv(rx, data.data(), data.size(), MSG_DONTWAIT);
    printf("receiver: recv() returned %zd B\n", got);
}
```

```bash
#!/bin/bash
# c --- r --- s, where the r-s link has an MTU of 1400. Needs no root:
#   unshare --user --map-root-user --net --mount bash frag.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 netns c type veth peer name r1 netns r
ip link add r2 netns r type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 mtu 1400 up
ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 mtu 1400 up
ip -n c route add default via 10.0.1.1
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
ip netns exec c ping -c1 -q 10.0.2.2 >/dev/null   # fill the ARP caches first
./frags c s 10.0.2.2 c:c0 s:s0
for t in "c IpFragOKs IpFragCreates" "r IpFragOKs IpFragCreates" "s IpReasmReqds IpReasmOKs"; do
    set -- $t
    echo "-- $1:" $(ip netns exec $1 nstat -az "${@:2}" | awk 'NR > 1 { print $1, $2 }')
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra frags.cpp -o frags
unshare --user --map-root-user --net --mount bash frag.sh
# -> c0  id 0x69af  total 1500  offset    0  DF 0  MF 1  data 1480  (UDP header: length 3008)
# -> c0  id 0x69af  total 1500  offset 1480  DF 0  MF 1  data 1480
# -> c0  id 0x69af  total   68  offset 2960  DF 0  MF 0  data   48
# -> s0  id 0x69af  total 1396  offset    0  DF 0  MF 1  data 1376  (UDP header: length 3008)
# -> s0  id 0x69af  total  124  offset 1376  DF 0  MF 1  data  104
# -> s0  id 0x69af  total 1396  offset 1480  DF 0  MF 1  data 1376
# -> s0  id 0x69af  total  124  offset 2856  DF 0  MF 1  data  104
# -> s0  id 0x69af  total   68  offset 2960  DF 0  MF 0  data   48
# -> receiver: recv() returned 3000 B
# -> -- c: IpFragOKs 1 IpFragCreates 3
# -> -- r: IpFragOKs 2 IpFragCreates 4
# -> -- s: IpReasmReqds 5 IpReasmOKs 1
```

</details>

Hình dưới vẽ lại output theo đúng tỉ lệ byte.

<p align="center">
  <img src="images/fragments.svg" alt="Datagram 3008 byte được c cắt thành 1480, 1480 và 48 byte; router r cắt mỗi fragment 1480 byte thành 1376 và 104 byte; offset luôn tính từ đầu datagram gốc">
</p>

Đọc output:

- **Máy gửi cắt trước.** Datagram UDP dài 3008 byte, gồm 8 byte header UDP và 3000 byte dữ liệu. `c` cắt nó thành ba fragment 1480, 1480 và 48 byte. Cả ba chung id `0x69af`, và chỉ fragment cuối có MF bằng 0.
- **Router cắt tiếp, không ghép lại.** Mỗi fragment 1500 byte không vừa link 1400, nên `r` cắt nó thành 1376 và 104 byte. Offset vẫn tính từ đầu datagram gốc: fragment thứ hai của `c` có offset 1480, hai mảnh của nó có offset 1480 và 2856. Bộ đếm của `r` ghi 2 packet được cắt thành 4 fragment.
- **Chỉ máy đích ghép.** `s` nhận 5 fragment (`IpReasmReqds 5`), ghép được 1 datagram (`IpReasmOKs 1`), và `recv()` trả đủ 3000 byte.
- **Chỉ fragment đầu có header UDP.** Bốn fragment còn lại không mang port. Firewall hay NAT muốn lọc theo port thì phải ghép lại trước. Trên Linux, module `nf_defrag_ipv4` làm việc đó khi conntrack chạy.

> Router chỉ cắt mà không ghép, nên số packet tăng dần dọc đường. Datagram trong lab đi qua hai chặng có MTU giảm dần, và tới nơi thành 5 packet, hai trong số đó chỉ mang 104 byte.

### 5.2. Mất fragment

Máy đích chỉ giao datagram lên tầng trên khi có đủ mọi fragment. Nếu mỗi packet mất độc lập với xác suất $p$, datagram có $k$ fragment tới nơi với xác suất:

$$
P = (1 - p)^{k}
$$

Chương trình dưới đây gửi 20 000 datagram mỗi cỡ qua một link mất 10% packet, giả lập bằng `netem loss`. Datagram 1400 byte vừa một packet, datagram 4000 byte thành 3 fragment, datagram 8000 byte thành 6 fragment. Script chạy hai lần. Lần đầu, máy nhận có 512 MiB bộ nhớ ghép và bỏ fragment mồ côi sau 1 s. Lần sau dùng giá trị mặc định của kernel.

<details>
<summary>Code</summary>

```cpp
// Send 20000 UDP datagrams of each size across a link that loses 10% of its
// packets, and count how many datagrams reach the receiver whole.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread loss.cpp -o loss
//   ./loss c s 10.0.2.2      (sender namespace, receiver namespace, receiver)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

static int socket_in(const std::string& ns) {
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + ns).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);               // the socket stays in this namespace
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    setns(home, CLONE_NEWNET);
    close(there);
    close(home);
    return fd;
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    const int count = 20000, sizes[] = {1400, 4000, 8000};
    int tx = socket_in(argv[1]), rx = socket_in(argv[2]);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9000);
    inet_pton(AF_INET, argv[3], &to.sin_addr);
    bind(rx, reinterpret_cast<sockaddr*>(&to), sizeof to);
    connect(tx, reinterpret_cast<sockaddr*>(&to), sizeof to);
    timeval tv{1, 0};
    setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    std::atomic<int> got[3] = {};
    std::thread reader([&] {
        std::vector<char> buf(65536);
        for (ssize_t n; (n = recv(rx, buf.data(), buf.size(), 0)) > 0;)
            for (int i = 0; i < 3; i++) got[i] += n == sizes[i];
    });
    std::vector<char> data(8000, 'x');
    for (int size : sizes) {
        auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < count; i++) {
            send(tx, data.data(), size, 0);
            next += std::chrono::microseconds(20);  // pace, so only the link loses packets
            while (std::chrono::steady_clock::now() < next) {}
        }
    }
    reader.join();                                  // returns after 1 s of silence
    printf("%9s %10s %10s %10s %9s\n", "datagram", "fragments", "received", "delivered", "0.9^k");
    for (int i = 0; i < 3; i++) {
        int k = (sizes[i] + 8 + 1479) / 1480;       // 1480 data bytes per fragment
        printf("%7d B %10d %10d %9.1f%% %8.1f%%\n", sizes[i], k, got[i].load(),
               100.0 * got[i] / count, 100 * std::pow(0.9, k));
    }
}
```

```bash
#!/bin/bash
# c --- r --- s, and the r-s link loses 10% of its packets. Runs twice: with a
# large reassembly memory that s frees after 1 s, then with the kernel defaults
# of 4 MiB and 30 s. Needs no root:
#   unshare --user --map-root-user --net --mount bash loss.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
run() {
    for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
    ip link add c0 netns c type veth peer name r1 netns r
    ip link add r2 netns r type veth peer name s0 netns s
    ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
    ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
    ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 up
    ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 up
    ip -n c route add default via 10.0.1.1
    ip -n s route add default via 10.0.2.1
    ip netns exec r sysctl -qw net.ipv4.ip_forward=1
    ip netns exec s sysctl -qw net.ipv4.ipfrag_high_thresh=$1 net.ipv4.ipfrag_time=$2
    ip netns exec c ping -c1 -q 10.0.2.2 >/dev/null   # fill the ARP caches first
    ip netns exec r tc qdisc add dev r2 root netem loss 10%
    echo "== reassembly memory $(($1 >> 20)) MiB, ipfrag_time $2 s"
    ./loss c s 10.0.2.2
    echo "-- s:" $(ip netns exec s nstat -az IpReasmOKs IpReasmFails UdpRcvbufErrors |
                   awk 'NR > 1 { print $1, $2 }')
    for n in c r s; do ip netns del $n; done
}
run $((512 << 20)) 1
run $((4 << 20)) 30
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread loss.cpp -o loss
unshare --user --map-root-user --net --mount bash loss.sh
# -> == reassembly memory 512 MiB, ipfrag_time 1 s
# ->  datagram  fragments   received  delivered     0.9^k
# ->    1400 B          1      18074      90.4%     90.0%
# ->    4000 B          3      14612      73.1%     72.9%
# ->    8000 B          6      10676      53.4%     53.1%
# -> -- s: IpReasmOKs 25288 IpReasmFails 14683 UdpRcvbufErrors 0
# -> == reassembly memory 4 MiB, ipfrag_time 30 s
# ->  datagram  fragments   received  delivered     0.9^k
# ->    1400 B          1      18029      90.1%     90.0%
# ->    4000 B          3       2509      12.5%     72.9%
# ->    8000 B          6          0       0.0%     53.1%
# -> -- s: IpReasmOKs 2509 IpReasmFails 152665 UdpRcvbufErrors 0
```

</details>

<div align="center">

| Datagram | Fragment | Theo công thức | Bộ nhớ ghép 512 MiB, 1 s | Mặc định 4 MiB, 30 s |
|:---|---:|---:|---:|---:|
| 1400 B | 1 | 90.0% | 90.4% | 90.1% |
| 4000 B | 3 | 72.9% | 73.1% | 12.5% |
| 8000 B | 6 | 53.1% | 53.4% | 0.0% |

</div>

Lần chạy đầu khớp công thức: mất 10% packet thành mất 47% datagram khi datagram có 6 fragment. Bộ đếm `IpReasmFails 14683` cũng khớp. Đó là số datagram tới được một phần rồi hết hạn, tức $1 - 0.9^{k} - 0.1^{k}$ của mỗi cỡ: 27% với 3 fragment, 46.9% với 6 fragment. Trên 20 000 datagram mỗi cỡ, công thức cho khoảng 14 771.

Lần chạy sau là hành vi của một máy Linux với giá trị mặc định. Datagram nào mất một phần thì để lại fragment mồ côi trong bộ nhớ ghép suốt `ipfrag_time`, mặc định 30 s. Khi bộ nhớ đó vượt `ipfrag_high_thresh`, mặc định 4 MiB mỗi network namespace, kernel bỏ mọi fragment mới tới, kể cả fragment của datagram còn nguyên ([inet_fragment.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_fragment.c#L359-L366), [ip_fragment.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_fragment.c#L483-L507)). Chỉ 2 509 datagram 4000 byte tới nơi, tức 72.9% của khoảng 3 440 datagram gửi trước khi bộ nhớ đầy. Không datagram 8000 byte nào tới nơi, và `IpReasmFails` lên tới 152 665 vì mỗi fragment bị bỏ đều được đếm.

Phân mảnh còn ba cái giá khác:

- **Firewall và NAT không thấy port** ở các fragment sau fragment đầu (mục 5.1).
- **Identification chỉ có 16 bit.** Mỗi bộ nguồn, đích và protocol chỉ có 65 536 giá trị id. Gửi nhanh hơn khoảng 2 200 datagram mỗi giây, tức 26 Mbit/s với packet 1500 byte, thì id quay vòng khi fragment cũ còn chờ ghép trong 30 s. Fragment của hai datagram khác nhau có thể bị ghép nhầm, và checksum 16 bit của UDP để lọt khoảng 1 trong 65 536 lần ghép nhầm (RFC 4963 mục 2).
- **Máy đích tốn công.** Mỗi datagram cần một hàng đợi ghép, một timer và bộ nhớ để giữ fragment.

> RFC 8900 (BCP 230) kết luận phân mảnh IP là "fragile" và khuyên giao thức mới tránh nó. DNS qua UDP vì vậy đặt buffer EDNS mặc định 1232 byte từ DNS Flag Day 2020: câu trả lời vừa một packet IPv6 trên link 1280 byte mà không phải cắt. Câu trả lời lớn hơn thì chuyển sang TCP ([message.md](../../application/dns/message/message.md) mục 8).

## 6. Path MTU Discovery

### 6.1. Cơ chế

Path MTU Discovery (PMTUD, RFC 1191) thay việc router cắt packet bằng việc máy gửi tự gửi packet nhỏ lại. Cơ chế có ba bước:

1. Máy gửi đặt cờ DF trên mọi packet. TCP của Linux luôn làm vậy.
2. Router không chuyển được một packet có DF thì bỏ nó, rồi gửi về nguồn ICMP type 3 code 4, "fragmentation needed and DF set". Thông báo này mang MTU của link kế tiếp ([ip_forward.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L135-L140)).
3. Máy gửi lưu path MTU cho địa chỉ đích đó, rồi gửi packet nhỏ hơn. Linux giữ giá trị này 600 s trong route cache ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L114-L115), [L1021-L1055](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L1021-L1055)). TCP hạ MSS và gửi lại ngay những segment vừa bị bỏ ([tcp_ipv4.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L563-L576), [L350-L382](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L350-L382)).

Script dưới đây dùng lại topology của mục 5.1, với link từ `r` tới `s` có MTU 1400. Nó gửi ba ping 1500 byte có cờ DF (`ping -M do`), xem route cache của `c`, rồi gửi một ping 1400 byte. Cuối cùng nó gửi lại ping 1500 byte, lần này để ping dùng cách mặc định.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# c --- r --- s, where the r-s link has an MTU of 1400. ping -M do sets DF on
# every packet. Needs no root:
#   unshare --user --map-root-user --net --mount bash pmtu.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
ip link add c0 netns c type veth peer name r1 netns r
ip link add r2 netns r type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 mtu 1400 up
ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 mtu 1400 up
ip -n c route add default via 10.0.1.1
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
ip netns exec c ping -c1 -q 10.0.2.2 >/dev/null   # fill the ARP caches first
ping() { ip netns exec c stdbuf -oL ping "$@" 2>&1 | grep -E 'bytes|From|error' || true; }

echo "== 1500-byte packets with DF"
ping -c 3 -i 0.2 -M do -s 1472 10.0.2.2
echo "== route to s on c"
ip -n c route get 10.0.2.2 | sed 's/ *$//'
echo "== 1400-byte packets with DF"
ping -c 1 -M do -s 1372 10.0.2.2
echo "== 1500-byte packets, ping's default"
ping -c 2 -i 0.2 -s 1472 10.0.2.2
for t in "r IcmpOutDestUnreachs IpFragCreates" "c IpFragOKs IpFragCreates"; do
    set -- $t
    echo "-- $1:" $(ip netns exec $1 nstat -az "${@:2}" | awk 'NR > 1 { print $1, $2 }')
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash pmtu.sh
# -> == 1500-byte packets with DF
# -> PING 10.0.2.2 (10.0.2.2) 1472(1500) bytes of data.
# -> From 10.0.1.1 icmp_seq=1 Frag needed and DF set (mtu = 1400)
# -> ping: local error: message too long, mtu=1400
# -> ping: local error: message too long, mtu=1400
# -> 3 packets transmitted, 0 received, +3 errors, 100% packet loss, time 410ms
# -> == route to s on c
# -> 10.0.2.2 via 10.0.1.1 dev c0 src 10.0.1.2 uid 0
# ->     cache expires 599sec mtu 1400
# -> == 1400-byte packets with DF
# -> PING 10.0.2.2 (10.0.2.2) 1372(1400) bytes of data.
# -> 1380 bytes from 10.0.2.2: icmp_seq=1 ttl=63 time=0.034 ms
# -> == 1500-byte packets, ping's default
# -> PING 10.0.2.2 (10.0.2.2) 1472(1500) bytes of data.
# -> 1480 bytes from 10.0.2.2: icmp_seq=1 ttl=63 time=0.048 ms
# -> 1480 bytes from 10.0.2.2: icmp_seq=2 ttl=63 time=0.054 ms
# -> -- r: IpFragCreates 0 IcmpOutDestUnreachs 1
# -> -- c: IpFragOKs 2 IpFragCreates 4
```

</details>

Hình dưới vẽ lại phần đầu của output.

<p align="center">
  <img src="images/pmtud.svg" alt="c gửi ping 1500 byte có DF, r bỏ nó và trả ICMP 3/4 mtu 1400; c lưu mtu 1400 trong route cache, ping 1500 byte sau đó bị kernel từ chối bằng EMSGSIZE, ping 1400 byte đi tới s">
</p>

Output cho thấy đủ ba bước của PMTUD:

- Ping đầu tới được `r` và bị bỏ ở đó. `r` trả `Frag needed and DF set (mtu = 1400)`, và bộ đếm của nó ghi `IcmpOutDestUnreachs 1`.
- Hai ping sau không rời khỏi `c`. Kernel đã biết path MTU nên trả `EMSGSIZE` ngay khi ping gửi, và ping in `local error: message too long, mtu=1400`.
- `ip route get` cho thấy route cache tới `10.0.2.2` có `mtu 1400`, hết hạn sau 599 s.
- Ping 1400 byte đi tới nơi.

Hai ping cuối cho thấy một cái bẫy. Không có `-M do`, ping 1500 byte vẫn có trả lời, vì socket trên Linux mặc định chỉ đặt DF khi packet vừa path MTU đã biết. Packet lớn hơn thì kernel tự cắt ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L1427-L1431)). Bộ đếm của `c` ghi đúng điều đó: 2 packet thành 4 fragment. Ping kiểu này không phát hiện được vấn đề MTU nào.

UDP khác TCP ở bước 3. Kernel không biết phải gửi lại gì, nên ứng dụng phải tự chia dữ liệu thành datagram nhỏ hơn. Với socket UDP đã `connect()`, ICMP 3/4 làm lần gọi kế tiếp trả `EMSGSIZE` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L751-L759)). Datagram vừa bị bỏ thì mất hẳn.

> Kernel không tin mọi giá trị trong ICMP. MTU nhỏ hơn 552 byte (`min_pmtu`) bị nâng lên 552, để một ICMP giả không ép được kết nối xuống những packet tí hon ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L1036-L1039)). RFC 5927 mô tả kiểu tấn công đó.

### 6.2. Hố đen PMTUD (PMTU black hole)

PMTUD chỉ chạy khi ICMP về tới máy gửi. Nếu ICMP bị chặn trên đường về, máy gửi không biết packet đã bị bỏ vì quá lớn. TCP gửi lại đúng segment đó với đúng kích thước đó, và nó lại bị bỏ. RFC 2923 mục 2.1 gọi hiện tượng này là PMTUD black hole.

Triệu chứng rất dễ nhận, vì chỉ packet đầy mới bị bỏ:

- Bắt tay TCP xong bình thường, vì SYN và SYN-ACK đều nhỏ.
- Request nhỏ chạy bình thường.
- Request đầu tiên cần một segment đầy thì treo, không báo lỗi, tới khi ứng dụng hết thời gian chờ. Bản thân TCP chỉ bỏ cuộc sau khoảng 15 phút (`tcp_retries2`, [ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L683-L692)).

ICMP thường bị chặn ở ba chỗ:

- Firewall chặn hết ICMP "cho an toàn" ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 9).
- Firewall có trạng thái chỉ nhận packet `ESTABLISHED`. ICMP báo lỗi không phải một packet của kết nối, nên conntrack xếp nó vào trạng thái `RELATED` ([nf_conntrack_proto_icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_icmp.c#L106-L192)).
- Router không gửi ICMP, vì lỗi phần mềm hay vì cấu hình (RFC 2923 mục 2.1).

Có bốn cách thoát ra:

<div align="center">

| Cách | Ai làm | Hoạt động thế nào | Giới hạn |
|:---|:---|:---|:---|
| Cho ICMP 3/4 đi qua | Mọi firewall trên đường về máy gửi | Firewall có conntrack nhận trạng thái `RELATED` | Máy gửi không kiểm soát firewall của người khác |
| Kẹp MSS (MSS clamping) | Router có link MTU nhỏ | Sửa option MSS trong SYN và SYN-ACK đi qua nó, theo MTU nhỏ hơn của hai chiều ([xt_TCPMSS.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/xt_TCPMSS.c#L102-L112)) | Chỉ có tác dụng với TCP |
| PLPMTUD (RFC 4821) | TCP ở máy gửi, qua sysctl `tcp_mtu_probing` | Tự thử segment với nhiều cỡ, không cần ICMP | Mode 1 chỉ bật sau khi đã treo vài giây |
| Hạ MTU của interface | Quản trị máy gửi | Mọi packet nhỏ đi | Phải biết trước MTU của đường, và thiệt cho mọi đường khác |

</div>

`tcp_mtu_probing` có ba giá trị: 0 là tắt, 1 là chỉ bật khi phát hiện hố đen, 2 là luôn bật ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L587-L593)). Ở mode 1, Linux coi là có hố đen khi việc gửi lại kéo dài quá thời gian của `tcp_retries1` lần gửi lại với RTO bắt đầu từ 200 ms. Mặc định là 3 lần, tức 3 s ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L264-L266), [L188-L201](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L188-L201)). Khi đó nó hạ MSS về `tcp_base_mss`, mặc định 1024, rồi dò dần lên ([L166-L185](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L166-L185)).

Chương trình dưới đây đo hố đen và ba cách đầu trong bảng. Máy gửi `c` nối tới server `s` qua hai router `r1` và `r2`, và link giữa hai router có MTU 1400. Link hẹp nằm giữa đường chứ không nằm ở `s`, vì nếu link của `s` có MTU 1400 thì `s` đã báo MSS nhỏ ngay lúc bắt tay. Firewall của `c` chỉ nhận packet theo trạng thái conntrack, như firewall của một máy trạm. Mỗi lần chạy, chương trình gửi 1000 byte rồi 1 MiB tới `s` trên hai kết nối mới. Nó in MSS, path MTU và số lần gửi lại mà TCP của `c` thấy.

<details>
<summary>Code</summary>

```cpp
// Upload bytes over TCP and say how it ended, with what the sender knows about
// the path: the MSS in use, the path MTU and the retransmissions so far.
//   g++ -std=c++17 -O2 -Wall -Wextra upload.cpp -o upload
//   ./upload serve 9000                      reads each connection to EOF, answers the count
//   ./upload send 10.0.3.2 9000 1048576 15   sends that many bytes, gives up after 15 s
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void serve(int port) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(ls, 16);
    std::vector<char> buf(1 << 16);
    for (;;) {
        int c = accept(ls, nullptr, nullptr);
        long long total = 0;
        for (ssize_t n; (n = read(c, buf.data(), buf.size())) > 0;) total += n;
        if (write(c, &total, sizeof total) != sizeof total) perror("write");
        close(c);
    }
}

static void send_bytes(const char* ip, int port, long long bytes, int deadline_s) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) return perror("connect");
    fcntl(fd, F_SETFL, O_NONBLOCK);
    auto t0 = std::chrono::steady_clock::now();
    auto spent_ms = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    std::vector<char> buf(1 << 16, 'x');
    long long sent = 0, answer = -1;
    bool shut = false;
    while (spent_ms() < deadline_s * 1000.0) {
        if (sent == bytes && !shut) shut = !shutdown(fd, SHUT_WR);   // EOF: the upload is complete
        pollfd p{fd, static_cast<short>(sent < bytes ? POLLOUT : POLLIN), 0};
        if (poll(&p, 1, static_cast<int>(deadline_s * 1000 - spent_ms()) + 1) <= 0) continue;
        if (sent < bytes) {
            ssize_t n = write(fd, buf.data(), std::min<long long>(buf.size(), bytes - sent));
            if (n > 0) sent += n;
        } else if (read(fd, &answer, sizeof answer) == sizeof answer) {
            break;
        }
    }
    tcp_info ti{};
    socklen_t len = sizeof ti;
    getsockopt(fd, IPPROTO_TCP, TCP_INFO, &ti, &len);
    if (answer == bytes)
        printf("%7lld B  delivered in %7.1f ms", bytes, spent_ms());
    else
        printf("%7lld B  no answer after %.0f ms, %lld B acked", bytes, spent_ms(),
               static_cast<long long>(ti.tcpi_bytes_acked) - 1);   // the SYN counts as one byte
    printf("  mss %u  pmtu %u  retrans %u\n", ti.tcpi_snd_mss, ti.tcpi_pmtu, ti.tcpi_total_retrans);
    close(fd);
}

int main(int argc, char** argv) {
    if (argc == 3 && !strcmp(argv[1], "serve")) serve(atoi(argv[2]));
    if (argc == 6 && !strcmp(argv[1], "send")) send_bytes(argv[2], atoi(argv[3]), atoll(argv[4]), atoi(argv[5]));
}
```

```bash
#!/bin/bash
# c --- r1 --- r2 --- s, and the r1-r2 link has an MTU of 1400. The firewall of
# c accepts only the conntrack states given to run. Needs no root:
#   unshare --user --map-root-user --net --mount bash blackhole.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab

run() {   # run <states the firewall of c accepts> <tcp_mtu_probing on c> <MSS clamping on r1>
    for n in c r1 r2 s; do ip netns add $n; ip -n $n link set lo up; done
    ip link add c0 netns c type veth peer name a0 netns r1
    ip link add a1 netns r1 type veth peer name b0 netns r2
    ip link add b1 netns r2 type veth peer name s0 netns s
    ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
    ip -n r1 addr add 10.0.1.1/24 dev a0; ip -n r1 link set a0 up
    ip -n r1 addr add 10.0.2.1/24 dev a1; ip -n r1 link set a1 mtu 1400 up
    ip -n r2 addr add 10.0.2.2/24 dev b0; ip -n r2 link set b0 mtu 1400 up
    ip -n r2 addr add 10.0.3.1/24 dev b1; ip -n r2 link set b1 up
    ip -n s addr add 10.0.3.2/24 dev s0; ip -n s link set s0 up
    ip -n c route add default via 10.0.1.1
    ip -n r1 route add default via 10.0.2.2
    ip -n r2 route add default via 10.0.2.1
    ip -n s route add default via 10.0.3.1
    for n in r1 r2; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
    ip netns exec c iptables -A INPUT -m conntrack --ctstate "$1" -j ACCEPT
    ip netns exec c iptables -A INPUT -j DROP
    ip netns exec c sysctl -qw net.ipv4.tcp_mtu_probing=$2
    if [ "$3" = yes ]; then
        ip netns exec r1 iptables -t mangle -A FORWARD -p tcp --tcp-flags SYN,RST SYN \
            -j TCPMSS --clamp-mss-to-pmtu
    fi

    echo "== c accepts $1, tcp_mtu_probing $2, MSS clamping on r1: $3"
    ip netns exec s ./upload serve 9000 & server=$!
    sleep 0.5
    ip netns exec c ./upload send 10.0.3.2 9000 1000 15
    ip netns exec c ./upload send 10.0.3.2 9000 1048576 15
    echo "route to s on c:" $(ip -n c route get 10.0.3.2 |
                              grep -o 'expires [0-9]*sec mtu [0-9]*' || echo "no PMTU cached")
    echo "-- r1:" $(ip netns exec r1 nstat -az IcmpOutDestUnreachs | awk 'NR > 1 { print $1, $2 }') \
         " c:" $(ip netns exec c nstat -az IcmpInDestUnreachs | awk 'NR > 1 { print $1, $2 }') \
         " dropped by INPUT:" $(ip netns exec c iptables -L INPUT -v -n -x | awk '$3 == "DROP" { print $1 }')
    kill $server; wait $server 2>/dev/null || true
    for n in c r1 r2 s; do ip netns del $n; done
}
run ESTABLISHED,RELATED 0 no     # the usual rule of a stateful firewall
run ESTABLISHED 0 no             # RELATED left out
run ESTABLISHED 1 no             # RELATED left out, Linux black hole detection on
run ESTABLISHED 0 yes            # RELATED left out, r1 clamps the MSS
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra upload.cpp -o upload
unshare --user --map-root-user --net --mount bash blackhole.sh
# -> == c accepts ESTABLISHED,RELATED, tcp_mtu_probing 0, MSS clamping on r1: no
# ->    1000 B  delivered in     0.1 ms  mss 1448  pmtu 1500  retrans 0
# -> 1048576 B  delivered in     0.7 ms  mss 1348  pmtu 1400  retrans 12
# -> route to s on c: expires 599sec mtu 1400
# -> -- r1: IcmpOutDestUnreachs 2  c: IcmpInDestUnreachs 2  dropped by INPUT: 0
# -> == c accepts ESTABLISHED, tcp_mtu_probing 0, MSS clamping on r1: no
# ->    1000 B  delivered in     0.1 ms  mss 1448  pmtu 1500  retrans 0
# -> 1048576 B  no answer after 15014 ms, 0 B acked  mss 1448  pmtu 1500  retrans 6
# -> route to s on c: no PMTU cached
# -> -- r1: IcmpOutDestUnreachs 9  c: IcmpInDestUnreachs 0  dropped by INPUT: 9
# -> == c accepts ESTABLISHED, tcp_mtu_probing 1, MSS clamping on r1: no
# ->    1000 B  delivered in     0.1 ms  mss 1448  pmtu 1500  retrans 0
# -> 1048576 B  delivered in  6397.6 ms  mss 1347  pmtu 1500  retrans 28
# -> route to s on c: no PMTU cached
# -> -- r1: IcmpOutDestUnreachs 10  c: IcmpInDestUnreachs 0  dropped by INPUT: 10
# -> == c accepts ESTABLISHED, tcp_mtu_probing 0, MSS clamping on r1: yes
# ->    1000 B  delivered in     0.1 ms  mss 1348  pmtu 1500  retrans 0
# -> 1048576 B  delivered in     0.8 ms  mss 1348  pmtu 1500  retrans 0
# -> route to s on c: no PMTU cached
# -> -- r1: IcmpOutDestUnreachs 0  c: IcmpInDestUnreachs 0  dropped by INPUT: 0
```

</details>

<div align="center">

| Lần | Firewall của `c` nhận | Thay đổi thêm | 1000 B | 1 MiB | MSS cuối | ICMP bị bỏ |
|---:|:---|:---|---:|:---|---:|---:|
| 1 | `ESTABLISHED,RELATED` | - | 0.1 ms | Xong sau 0.7 ms | 1348 | 0 |
| 2 | `ESTABLISHED` | - | 0.1 ms | 0 B được ACK sau 15 s | 1448 | 9 |
| 3 | `ESTABLISHED` | `tcp_mtu_probing=1` | 0.1 ms | Xong sau 6397.6 ms | 1347 | 10 |
| 4 | `ESTABLISHED` | `r1` kẹp MSS | 0.1 ms | Xong sau 0.8 ms | 1348 | 0 |

</div>

Bốn điều rút ra:

- **Lần 1 là PMTUD chạy đúng.** `r1` gửi 2 ICMP 3/4, và cả 2 tới được tầng ICMP của `c`. TCP hạ MSS từ 1448 xuống 1348, gửi lại 12 segment, và route cache ghi `mtu 1400`. Cả quá trình chỉ tốn 0.7 ms vì lab không có độ trễ. Trên đường thật, nó tốn thêm khoảng một RTT.
- **Lần 2 là hố đen.** Request 1000 byte vẫn xong trong 0.1 ms. Upload 1 MiB không được ACK byte nào sau 15 s, dù TCP đã gửi lại 6 lần. `r1` gửi 9 ICMP, rule `DROP` đếm đủ 9, và tầng ICMP của `c` không nhận được cái nào.
- **Lần 3 tự thoát ra, nhưng chậm.** TCP gửi lại sau khoảng 0.2, 0.6, 1.4 và 3.0 s, vì RTO tăng gấp đôi mỗi lần. Linux tính 3 s từ lần gửi lại đầu tiên, nên lúc gửi lại lần thứ tư mới qua được 2.8 s. Tới lần thứ năm, ở khoảng 6.2 s, nó mới coi là có hố đen và hạ MSS. Path MTU vẫn ghi 1500 vì không ICMP nào tới, còn MSS 1347 là kết quả dò của TCP.
- **Lần 4 không cần ICMP.** `r1` sửa option MSS trong SYN-ACK của `s` xuống 1360, nên `c` không bao giờ gửi segment quá lớn. `r1` không phải gửi ICMP nào.

> Firewall có trạng thái phải nhận cả `RELATED`, không chỉ `ESTABLISHED`. Thiếu nó, request nhỏ vẫn chạy còn request lớn thì treo, và lỗi khi đó trông như mạng chậm chứ không giống lỗi firewall.

## 7. Sai lầm thường gặp

1. **Chặn ICMP, hoặc chỉ nhận `ESTABLISHED`.** ICMP 3/4 là cách duy nhất để router báo packet quá lớn. Chặn nó là tạo hố đen PMTUD: request nhỏ chạy, upload lớn treo (mục 6.2).
2. **Đổ cho mạng chậm khi chỉ request lớn bị treo.** Kết nối mở được, request nhỏ chạy, request lớn treo mà không báo lỗi: đó là dấu hiệu của MTU, không phải của băng thông. Thử bằng `ping -M do -s 1472` tới đích.
3. **Thử MTU bằng ping không có `-M do`.** Kernel tự cắt packet theo path MTU đã học, nên ping 1500 byte vẫn có trả lời (mục 6.1). Vấn đề MTU bị che mất.
4. **Nghĩ MTU của interface là MTU của đường đi.** Path MTU là MTU nhỏ nhất trên đường. `ip route get` cho biết kernel đã học được gì, còn `tracepath` dò từng chặng.
5. **Gửi datagram UDP lớn hơn path MTU.** Mất một fragment là mất cả datagram, và bộ nhớ ghép 4 MiB đầy rất nhanh khi đường đi mất packet (mục 5.2). Giao thức trên UDP nên tự giữ datagram dưới path MTU, như DNS với 1232 byte.
6. **Nghĩ router ghép fragment lại.** Router chỉ cắt, nên fragment càng đi xa càng nhiều (mục 5.1). Ngoại lệ là firewall và NAT có conntrack: chúng ghép lại để đọc port, rồi cắt lại trước khi gửi đi.

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| MTU thường gặp | Ethernet 1500, PPPoE 1492, WireGuard 1420, tối thiểu của IPv6 1280 |
| Dữ liệu mỗi fragment IPv4 | MTU trừ 20, làm tròn xuống bội của 8: 1480 với MTU 1500 |
| ICMP báo packet quá lớn | Type 3 code 4, mang MTU của chặng kế |
| Linux giữ path MTU | 600 s (`mtu_expires`), không nhỏ hơn 552 (`min_pmtu`) |
| Bộ nhớ ghép fragment | 4 MiB mỗi namespace (`ipfrag_high_thresh`), 30 s (`ipfrag_time`) |
| Datagram k fragment, mỗi packet mất với xác suất p | Tới nơi với xác suất $(1 - p)^{k}$ |
| Dấu hiệu hố đen PMTUD | Kết nối mở được, request nhỏ chạy, request lớn treo |
| Thử path MTU | `ping -M do -s 1472 <dst>`, `tracepath <dst>` |
| Xem path MTU kernel đã học | `ip route get <dst>` |
| Kẹp MSS trên router | `iptables -t mangle -A FORWARD -p tcp --tcp-flags SYN,RST SYN -j TCPMSS --clamp-mss-to-pmtu` |
| Firewall có trạng thái | Nhận `ESTABLISHED,RELATED`, không chỉ `ESTABLISHED` |
| Packet mỗi giây ở 10 Gbit/s | 14.88 triệu với frame 64 B, 812 744 với frame 1518 B |

</div>

- Packet lớn thì ít header và ít việc cho CPU. Packet nhỏ thì ít trễ, và mỗi lần hỏng mất ít dữ liệu.
- Router cắt mà không ghép. IPv6 không cho router cắt, nên mọi máy IPv6 phải tìm path MTU.

## 9. Nguồn tham khảo

- J. Postel, RFC 791, *Internet Protocol*, mục 3.1 (header, 576 byte) và 3.2 (68 byte). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc791)
- J. Mogul, S. Deering, RFC 1191, *Path MTU Discovery*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1191)
- K. Lahey, RFC 2923, *TCP Problems with Path MTU Discovery*, mục 2.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2923)
- M. Mathis, J. Heffner, RFC 4821, *Packetization Layer Path MTU Discovery*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4821)
- J. Heffner, M. Mathis, B. Chandler, RFC 4963, *IPv4 Reassembly Errors at High Data Rates*, mục 2. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4963)
- F. Gont, RFC 5927, *ICMP Attacks against TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5927)
- S. Deering, R. Hinden, RFC 8200, *Internet Protocol, Version 6 (IPv6) Specification*, mục 3, 4.5 và 5. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8200)
- R. Bonica và cộng sự, RFC 8900 (BCP 230), *IP Fragmentation Considered Fragile*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8900)
- C. Kent, J. Mogul, "Fragmentation Considered Harmful", SIGCOMM 1987. [doi](https://doi.org/10.1145/55482.55524)
- RFC 894 (IP trên Ethernet) và RFC 2516 (PPPoE). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2516)
- DNS Flag Day 2020, buffer EDNS 1232 byte. [dnsflagday.net](https://www.dnsflagday.net/2020/)
- Linux v6.8: [`net/ipv4/ip_forward.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L43), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L577), [`net/ipv4/ip_fragment.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_fragment.c#L133), [`net/ipv4/inet_fragment.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/inet_fragment.c#L359), [`net/ipv4/route.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L1021), [`net/ipv4/tcp_ipv4.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_ipv4.c#L350), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L166), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L751), [`net/netfilter/nf_conntrack_proto_icmp.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_icmp.c#L106), [`net/netfilter/xt_TCPMSS.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/xt_TCPMSS.c#L43).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`ipfrag_high_thresh`, `ipfrag_time`, `mtu_expires`, `min_pmtu`, `tcp_mtu_probing`, `tcp_base_mss`, `tcp_retries1`, `tcp_retries2`).
- Man page [ping(8)](https://man7.org/linux/man-pages/man8/ping.8.html), [tracepath(8)](https://man7.org/linux/man-pages/man8/tracepath.8.html), [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html), [iptables-extensions(8)](https://man7.org/linux/man-pages/man8/iptables-extensions.8.html) (`TCPMSS`, `conntrack`).
