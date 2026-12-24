# Mô hình OSI (Open Systems Interconnection)

> Note nền của thư mục `network/`, không cần đọc note nào trước. Note đi tiếp là [tcp-ip.md](../tcp-ip/tcp-ip.md), mô hình mà Internet thật sự chạy.
>
> Điều đáng ngạc nhiên nhất: bộ giao thức OSI đã thua TCP/IP từ đầu thập niên 1990, nhưng số tầng của OSI thì vẫn sống khắp nơi. Kỹ sư nói "switch L2", "load balancer L4", "firewall L7", và đó là số tầng OSI chứ không phải số tầng TCP/IP. Mục 4 kiểm tra đúng điều mà con số đó hứa: thiết bị tầng N chỉ đọc và sửa header tới tầng N, và để nguyên phần còn lại.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, curl 7.81 và OpenSSL 3.0.2. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Mô hình OSI chia việc truyền dữ liệu thành bảy tầng. Mỗi tầng nói chuyện với tầng cùng số ở máy bên kia bằng header của riêng nó, và chỉ dùng dịch vụ của tầng ngay dưới. Giá trị lớn nhất của mô hình hôm nay là từ vựng chung: biết thiết bị hay lỗi nằm ở tầng nào là biết nó đọc được gì và hỏng ở đâu.

- **Là gì**: mô hình tham chiếu (reference model) chuẩn hóa trong ISO/IEC 7498-1, cùng nội dung với ITU-T X.200. Nó chia giao tiếp giữa hai hệ thống thành bảy tầng, từ tín hiệu trên dây (tầng 1) tới ứng dụng (tầng 7).
- **Để làm gì**: để nói chính xác một việc thuộc về đâu. "Switch L2" chỉ đọc địa chỉ MAC. "Load balancer L7" đọc được URL nhưng phải giải mã TLS. "Lỗi tầng 3" nghĩa là đi kiểm tra route, chưa cần nhìn vào ứng dụng.
- **Vì sao chia tầng**: để thay một tầng mà không sửa tầng khác. Laptop chuyển từ cáp mạng sang Wi-Fi mà trình duyệt không hay biết. Router không cần cập nhật khi web chuyển từ HTTP/1.1 sang HTTP/2.

## 2. Bảy tầng

Mỗi tầng giải quyết một vấn đề mà tầng dưới để lại. Tầng 1 đưa được bit sang máy bên cạnh. Tầng 2 gom bit thành frame có địa chỉ. Tầng 3 đưa packet qua nhiều mạng. Tầng 4 đưa dữ liệu tới đúng process và sửa lỗi mất gói. Tầng 5 tới 7 lo phần còn lại cho ứng dụng.

### 2.1. Trách nhiệm từng tầng

<div align="center">

| Tầng | Tên | Trách nhiệm | Đơn vị dữ liệu | Ví dụ cụ thể |
|:---:|:---|:---|:---|:---|
| 7 | Application (ứng dụng) | Giao thức mà ứng dụng nói | message | `GET /index.html HTTP/1.1` |
| 6 | Presentation (trình bày) | Biểu diễn dữ liệu: mã ký tự, cú pháp, nén, mã hóa | message | certificate mã hóa DER, body nén gzip |
| 5 | Session (phiên) | Mở, duy trì và đồng bộ một cuộc hội thoại | message | tải tiếp file từ byte thứ 1 000 000 |
| 4 | Transport (giao vận) | Từ process tới process, tin cậy, điều khiển luồng | segment, datagram | TCP gửi lại segment bị mất tới port 443 |
| 3 | Network (mạng) | Địa chỉ toàn cục, định tuyến qua nhiều mạng | packet | packet tới `10.0.2.2` đi qua router |
| 2 | Data link (liên kết dữ liệu) | Frame trong một link, địa chỉ MAC, phát hiện lỗi | frame | frame tới `02:00:00:00:00:02`, CRC-32 ở cuối |
| 1 | Physical (vật lý) | Biến bit thành tín hiệu: điện áp, ánh sáng, sóng vô tuyến | bit | 1000BASE-T gửi bit trên cả 4 cặp dây cùng lúc |

</div>

> Đơn vị dữ liệu có tên riêng theo tầng để nói cho chính xác. "Frame bị sai CRC" là lỗi tầng 2. "Packet bị router bỏ" là chuyện tầng 3. "Segment bị gửi lại" là chuyện tầng 4. Tên gọi chung theo chuẩn là PDU (protocol data unit), mục 3.2.

### 2.2. Tầng của host và tầng của đường truyền

Ba tầng dưới chạy ở mọi máy trên đường đi, bốn tầng trên chỉ chạy ở hai đầu. X.200 gọi máy ở giữa là relay system tầng N: máy dùng các tầng tới N và chuyển tiếp dữ liệu ở tầng N. Switch là relay tầng 2, router là relay tầng 3. Mục 7.4.2.3 của chuẩn ghi rõ giao thức tầng 4 có "ý nghĩa đầu cuối" (end-to-end significance), tức chỉ chạy giữa hai end system.

Hình dưới cho thấy dữ liệu đi xuống hết stack ở máy gửi, lên tới tầng 2 ở switch, lên tới tầng 3 ở router, rồi đi lên hết stack ở máy nhận. Đường gạch là giao thức giữa hai thực thể cùng tầng. Cột ngoặc bên phải cho biết trên Linux mỗi tầng của máy B chạy ở user space, kernel space hay card mạng (mục 2.3).

<p align="center">
  <img src="images/relay.svg" alt="Hai máy chạy đủ bảy tầng, switch chỉ xử lý tầng 1 và 2, router xử lý tầng 1 tới 3; giao thức tầng 4 tới 7 nối thẳng hai máy; trên Linux tầng 5 tới 7 ở user space, tầng 2 tới 4 ở kernel space, tầng 1 và một phần tầng 2 ở card mạng">
</p>

Ba tầng dưới gọi chung là media layers, bốn tầng trên là host layers. Cách chia này có hai hệ quả thực tế:

- Router không biết có kết nối TCP nào đi qua nó. Đổi cách tầng 4 hoạt động, như thêm một TCP option mới, chỉ cần sửa hai đầu.
- Ngoại lệ là các thiết bị đọc lấn lên tầng trên, như NAT và firewall có trạng thái. Chính chúng làm TCP option mới khó triển khai (mục 4.2).

### 2.3. User space và kernel space

Trên một end system chạy Linux, bảy tầng nằm ở ba chỗ. Ranh giới giữa user space và kernel space là socket API, tức interface giữa tầng 7 và tầng 4 ở mục 3.1. Ranh giới giữa kernel và phần cứng thì nằm giữa tầng 2.

<div align="center">

| Tầng | Chạy ở | Trên Linux là |
|:---:|:---|:---|
| 7 | User space | Code của ứng dụng: curl, nginx, backend MDD |
| 6 | User space | Thư viện trong process: OpenSSL cho TLS, zlib cho nén, thư viện JSON |
| 5 | User space | Ứng dụng và thư viện TLS, ví dụ khi nối lại phiên TLS |
| 4 | Kernel space | TCP, UDP. QUIC là ngoại lệ: nó chạy trong user space, trên một socket UDP |
| 3 | Kernel space | IP, ICMP, bảng route, iptables |
| 2 | Kernel space và card mạng | Kernel ghi header Ethernet và làm ARP. Card mạng thêm FCS và điều khiển việc truy cập đường truyền |
| 1 | Card mạng | PHY biến bit thành tín hiệu điện, ánh sáng hay sóng vô tuyến |

</div>

Process chỉ đưa cho kernel dữ liệu của tầng 7, còn mọi header bên dưới do kernel viết. [tcp-ip.md](../tcp-ip/tcp-ip.md) mục 7.1 đo điều này bằng `strace`: với request HTTP ở mục 4.1, curl gọi `sendto()` với đúng 68 byte, còn 66 byte header là của kernel. Với HTTPS, thứ curl đưa xuống kernel đã là bản mã, vì TLS chạy trong process.

## 3. Service, protocol và PDU

Phần này làm OSI thành một mô hình chứ không chỉ là danh sách bảy cái tên. Ba khái niệm được tách rời: tầng hứa làm gì (service), hai đầu làm việc đó bằng cách nào (protocol), và tầng trên gọi vào bằng gì (interface).

### 3.1. Thực thể ngang hàng và service

Mỗi tầng N có một thực thể (entity) ở mỗi đầu. Hai thực thể cùng tầng là ngang hàng (peer), và trao đổi với nhau theo giao thức tầng N. Chúng không gửi trực tiếp cho nhau: dữ liệu luôn đi xuống tầng dưới, qua đường truyền, rồi đi lên ở đầu kia. Tầng N cung cấp service cho tầng N+1 qua điểm truy cập dịch vụ (SAP, service access point).

Bảng dưới tách ba khái niệm cho hai tầng quen thuộc:

<div align="center">

| Khái niệm | Tầng 4 với TCP | Tầng 2 với Ethernet |
|:---|:---|:---|
| Service: tầng hứa gì | Dòng byte tin cậy, đúng thứ tự, giữa hai process | Đưa frame tới một MAC trong cùng link, có thể mất |
| Protocol: hai peer làm gì | SYN, ACK, sequence number, gửi lại khi quá hạn chờ | Header 14 byte, CRC-32 ở cuối frame |
| Interface: tầng trên gọi gì | `connect()`, `send()`, `recv()` | Kernel giao frame cho driver qua `ndo_start_xmit` |
| SAP: số để chọn tầng trên | Port, ví dụ 443 | EtherType, ví dụ `0x0800` cho IPv4 |

</div>

Giữ nguyên service mà đổi protocol là chuyện thường ngày:

- Linux đổi thuật toán congestion control của TCP từ CUBIC sang BBR bằng một sysctl. Ứng dụng vẫn gọi `send()` như cũ.
- Wi-Fi (802.11) thay Ethernet (802.3) ở tầng 2. IP phía trên không đổi một dòng.
- HTTP/3 chạy trên QUIC thay vì TCP. QUIC vẫn cho các dòng byte tin cậy, nên ngữ nghĩa của HTTP giữ nguyên.

### 3.2. PDU, PCI và SDU

X.200 mục 5.6 định nghĩa ba đơn vị dữ liệu:

- **PCI** (protocol control information): thông tin điều khiển mà hai peer trao đổi để phối hợp. Trong thực tế đó là header.
- **SDU** (service data unit): dữ liệu tầng trên giao xuống. Tầng N chuyển nó nguyên vẹn và không diễn giải nó.
- **PDU** (protocol data unit): đơn vị mà giao thức tầng N gửi đi, gồm PCI và có thể kèm dữ liệu của tầng trên.

$$
(N)\text{-PDU} = (N)\text{-PCI} + (N)\text{-SDU}, \qquad (N)\text{-PDU} \;\longrightarrow\; (N-1)\text{-SDU}
$$

Mũi tên thứ hai là đóng gói (encapsulation): PDU của tầng trên trở thành SDU của tầng dưới. Với request HTTP đo ở mục 4.1, các con số thật là:

<div align="center">

| Tầng | PCI (header) | SDU (từ tầng trên) | PDU |
|:---|---:|---:|---:|
| 4, TCP | 32 B | 68 B request HTTP | 100 B segment |
| 3, IPv4 | 20 B | 100 B | 120 B packet |
| 2, Ethernet | 14 B, cộng 4 B FCS ở cuối | 120 B | 138 B frame |

</div>

Bản bắt ở mục 4.1 chỉ dài 134 B. FCS do card mạng thêm khi gửi, kiểm rồi bỏ đi khi nhận, nên bản bắt gói thường không có nó. Cặp veth trong lab thì không có FCS nào.

Hình dưới vẽ quan hệ đó giữa hai hệ thống. Ở máy gửi, tầng N+1 giao PDU qua SAP, tầng N thêm PCI rồi giao tiếp xuống. Ở máy nhận, mỗi tầng bỏ PCI của mình rồi giao SDU lên. Đường gạch ngang là giao thức giữa hai peer.

<p align="center">
  <img src="images/service_protocol.svg" alt="Tầng N nhận SDU từ tầng N+1 qua SAP, thêm PCI thành PDU, PDU đó thành SDU của tầng N-1; ở máy nhận làm ngược lại">
</p>

Ghi chú của hình 9 trong X.200 nói một PDU thành đúng một SDU chỉ là trường hợp đơn giản nhất. Tầng 4 thường làm cả hai chiều khác:

- **Segmenting** (X.200 mục 5.8.1.9): một SDU thành nhiều PDU. Một lần `send()` 1 MiB thành hàng trăm segment TCP.
- **Blocking** (mục 5.8.1.11): nhiều SDU vào chung một PDU. Hai lần `send()` 10 byte liên tiếp có thể đi chung một segment.

> Vì có blocking và segmenting nên TCP không giữ ranh giới message. Giao thức tầng trên phải tự đánh dấu chỗ kết thúc, như `Content-Length` của HTTP hay frame của WebSocket. Note [anonymous_pipe.md](../../../../multithread/process/ipc/pipe/types/anonymous_pipe/anonymous_pipe.md) mục 4.3 đo hiện tượng tương tự trên pipe.

### 3.3. Nguyên tắc chọn ranh giới tầng

Bảy không phải con số tự nhiên. X.200 mục 6.2 liệt kê các nguyên tắc đã dùng để đặt ranh giới, và mỗi nguyên tắc ứng với một ranh giới thật:

<div align="center">

| Nguyên tắc trong X.200 mục 6.2 | Ranh giới nó tạo ra |
|:---|:---|
| (b) Đặt ranh giới ở chỗ service mô tả ngắn và ít tương tác qua lại | Tầng 3 với tầng 4: service chỉ là "gửi packet tới địa chỉ này" |
| (c) Tách tầng khi chức năng hoặc công nghệ khác hẳn nhau | Tầng 1 với tầng 2: điều chế tín hiệu khác hẳn đóng frame |
| (f) Gom chức năng dễ khoanh vùng, để thiết kế lại cả tầng mà không đổi service | Tầng 2: Ethernet 10 Mbit/s và 400 Gbit/s cùng chở IP |
| (h) Tách tầng khi dữ liệu cần mức trừu tượng khác: cú pháp, ngữ nghĩa | Tầng 6 (cú pháp) với tầng 7 (ngữ nghĩa) |
| (k) Mỗi tầng chỉ có ranh giới với tầng ngay trên và ngay dưới | Ứng dụng không gọi thẳng driver |

</div>

> Nguyên tắc (a) là "đừng tạo quá nhiều tầng". Tanenbaum nhận xét chính OSI vi phạm nó: tầng 5 và 6 gần như rỗng, còn tầng 2 và 3 nhiều việc tới mức về sau phải chia thành các tầng con. Trên Internet, việc của tầng 5 và 6 nằm trong ứng dụng và thư viện (mục 6).

## 4. Thiết bị theo tầng

Số tầng của một thiết bị cho biết nó đọc và sửa header nào. Thiết bị tầng N đọc header từ tầng 1 tới tầng N để quyết định chuyển gói đi đâu, và được phép sửa chúng. Các tầng trên N đi qua nguyên vẹn. Mục này kiểm tra lời hứa đó bằng cách bắt cùng một request ở hai phía của bốn thiết bị.

### 4.1. Một request qua bốn thiết bị

Lab dựng bốn network namespace nối bằng các cặp veth: client `c`, bridge `b`, router `r` và web server `s`. Router `r` đóng thêm hai vai. NAT đổi đích `10.0.1.1:8081` thành `10.0.2.2:80`. Proxy nhận kết nối ở `10.0.1.1:8080` rồi tự mở kết nối khác tới `10.0.2.2:80`. Hình dưới vẽ topology và ba điểm bắt gói `b1`, `b2`, `r2`.

<p align="center">
  <img src="images/hops.svg" alt="Client c nối bridge b, bridge nối router r, router nối server s; router còn chạy NAT ở port 8081 và proxy ở port 8080; ba điểm bắt gói b1, b2, r2">
</p>

Chương trình dưới đây mở một socket `AF_PACKET` ở mỗi điểm bắt gói, chờ segment TCP đầu tiên có dữ liệu, rồi in các field của từng tầng. Script đi kèm dựng topology và gửi cùng một request HTTP qua ba đường: route thường, NAT và proxy. Cột cuối là hash FNV-1a của phần dữ liệu HTTP.

<details>
<summary>Code</summary>

```cpp
// Listen on several interfaces, each in its own network namespace, and print
// the header fields of the first TCP segment that carries data on each one.
//   g++ -std=c++17 -O2 -Wall -Wextra fields.cpp -o fields
//   ./fields b:b1 b:b2 r:r2        (namespace:interface, from ip netns add)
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
static unsigned be32(const uint8_t* p) { return be16(p) << 16 | be16(p + 2); }

static int open_tap(const std::string& ns, const std::string& dev) {
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + ns).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);               // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll a{};
    a.sll_family = AF_PACKET;
    a.sll_protocol = htons(ETH_P_ALL);
    a.sll_ifindex = if_nametoindex(dev.c_str());
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    setns(home, CLONE_NEWNET);
    close(there);
    close(home);
    return fd;
}

static std::string mac(const uint8_t* p) {
    char s[18];
    snprintf(s, sizeof s, "%02x:%02x:%02x:%02x:%02x:%02x", p[0], p[1], p[2], p[3], p[4], p[5]);
    return s;
}

static std::string addr(const uint8_t* ip, const uint8_t* port) {
    char s[24];
    snprintf(s, sizeof s, "%u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], be16(port));
    return s;
}

static unsigned fnv1a(const uint8_t* p, size_t n) {
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

// Returns the printed line, or "" when the frame is not a TCP segment with data.
static std::string fields(const std::string& dev, const uint8_t* f, size_t n) {
    if (n < 54 || be16(f + 12) != 0x0800) return "";    // EtherType: IPv4 only
    const uint8_t* ip = f + 14;
    if (ip[9] != 6) return "";                           // protocol: TCP only
    const uint8_t* tcp = ip + (ip[0] & 0x0f) * 4;
    const uint8_t* data = tcp + (tcp[12] >> 4) * 4;
    size_t len = ip + be16(ip + 2) - data;
    if (len == 0) return "";                             // SYN, ACK, FIN
    char s[256];
    snprintf(s, sizeof s, "%-3s %s > %s  ttl %u  ip_sum %04x  %s > %s  seq %u  data %zu B #%08x",
             dev.c_str(), mac(f + 6).c_str(), mac(f).c_str(), ip[8], be16(ip + 10),
             addr(ip + 12, tcp).c_str(), addr(ip + 16, tcp + 2).c_str(),
             be32(tcp + 4), len, fnv1a(data, len));
    return s;
}

int main(int argc, char** argv) {
    std::vector<pollfd> taps;
    std::vector<std::string> devs, lines;
    for (int i = 1; i < argc; i++) {
        std::string spec = argv[i];
        devs.push_back(spec.substr(spec.find(':') + 1));
        taps.push_back({open_tap(spec.substr(0, spec.find(':')), devs.back()), POLLIN, 0});
        lines.emplace_back();
    }
    uint8_t f[65536];
    while (poll(taps.data(), taps.size(), 3000) > 0) {   // stop after 3 s of silence
        for (size_t i = 0; i < taps.size(); i++) {
            if (!(taps[i].revents & POLLIN)) continue;
            ssize_t n = recv(taps[i].fd, f, sizeof f, 0);
            if (n > 0 && lines[i].empty()) lines[i] = fields(devs[i], f, n);
        }
    }
    for (auto& l : lines) printf("%s\n", l.c_str());
}
```

```bash
#!/bin/bash
# One HTTP request through a bridge, a router, a NAT and a proxy, seen on both
# sides of each device. Needs no root:
#   unshare --user --map-root-user --net --mount bash hops.sh
set -eu
mount -t tmpfs tmpfs /run                      # private /run/netns for this lab
for n in c b r s; do ip netns add $n; ip -n $n link set lo up; done

# c --- b (bridge br0) --- r (router, NAT, proxy) --- s (web server)
ip link add c0 address 02:00:00:00:00:01 netns c type veth peer name b1 netns b
ip link add r1 address 02:00:00:00:00:02 netns r type veth peer name b2 netns b
ip link add r2 address 02:00:00:00:00:03 netns r type veth peer name s0 address 02:00:00:00:00:04 netns s
ip -n b link add br0 type bridge
ip -n b link set b1 master br0; ip -n b link set b2 master br0
for d in b1 b2 br0; do ip -n b link set $d up; done

ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n c route add default via 10.0.1.1
ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 up
ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 up
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1

# NAT: 10.0.1.1:8081 becomes 10.0.2.2:80. Proxy: 10.0.1.1:8080 relays to 10.0.2.2:80.
ip netns exec r iptables -t nat -A PREROUTING -d 10.0.1.1 -p tcp --dport 8081 \
    -j DNAT --to-destination 10.0.2.2:80
ip netns exec r socat TCP-LISTEN:8080,bind=10.0.1.1,fork,reuseaddr TCP:10.0.2.2:80 &
ip netns exec s python3 -m http.server 80 --bind 10.0.2.2 --directory "$(mktemp -d)" 2>/dev/null &
sleep 1

for t in "route http://10.0.2.2/ b:b1 b:b2 r:r2" \
         "nat http://10.0.1.1:8081/ b:b2 r:r2" \
         "proxy http://10.0.1.1:8080/ b:b2 r:r2"; do
    set -- $t
    echo "== $1"
    ./fields "${@:3}" & sleep 0.5
    ip netns exec c curl -s -o /dev/null -H 'Host: demo' "$2"
    wait $!
done
kill $(jobs -p)
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fields.cpp -o fields
unshare --user --map-root-user --net --mount bash hops.sh
# -> == route
# -> b1  02:00:00:00:00:01 > 02:00:00:00:00:02  ttl 64  ip_sum 70d5  10.0.1.2:46194 > 10.0.2.2:80  seq 170319711  data 68 B #8e71ffb8
# -> b2  02:00:00:00:00:01 > 02:00:00:00:00:02  ttl 64  ip_sum 70d5  10.0.1.2:46194 > 10.0.2.2:80  seq 170319711  data 68 B #8e71ffb8
# -> r2  02:00:00:00:00:03 > 02:00:00:00:00:04  ttl 63  ip_sum 71d5  10.0.1.2:46194 > 10.0.2.2:80  seq 170319711  data 68 B #8e71ffb8
# -> == nat
# -> b2  02:00:00:00:00:01 > 02:00:00:00:00:02  ttl 64  ip_sum db8b  10.0.1.2:39708 > 10.0.1.1:8081  seq 4037931198  data 68 B #8e71ffb8
# -> r2  02:00:00:00:00:03 > 02:00:00:00:00:04  ttl 63  ip_sum db8a  10.0.1.2:39708 > 10.0.2.2:80  seq 4037931198  data 68 B #8e71ffb8
# -> == proxy
# -> b2  02:00:00:00:00:01 > 02:00:00:00:00:02  ttl 64  ip_sum c3dc  10.0.1.2:56020 > 10.0.1.1:8080  seq 3702524888  data 68 B #8e71ffb8
# -> r2  02:00:00:00:00:03 > 02:00:00:00:00:04  ttl 64  ip_sum ba7c  10.0.2.1:56336 > 10.0.2.2:80  seq 175893095  data 68 B #8e71ffb8
```

</details>

Đọc output theo từng thiết bị:

<div align="center">

| Field | Bridge, `b1` với `b2` | Router, `b2` với `r2` | NAT, `b2` với `r2` | Proxy, `b2` với `r2` |
|:---|:---:|:---:|:---:|:---:|
| MAC nguồn và đích | giữ | đổi | đổi | đổi |
| TTL | giữ 64 | 64 thành 63 | 64 thành 63 | mới, 64 |
| Checksum IP | giữ | `70d5` thành `71d5` | `db8b` thành `db8a` | mới |
| IP và port nguồn | giữ | giữ | giữ | mới, `10.0.2.1:56336` |
| IP và port đích | giữ | giữ | `10.0.1.1:8081` thành `10.0.2.2:80` | mới |
| Sequence number TCP | giữ | giữ | giữ | mới |
| 68 byte HTTP, hash `8e71ffb8` | giữ | giữ | giữ | giữ |

</div>

Bốn điều rút ra:

- **Bridge là relay tầng 2.** Nó chỉ đọc MAC đích để chọn port ra, và không sửa byte nào. Hai bản bắt ở `b1` và `b2` giống hệt nhau.
- **Router là relay tầng 3.** Header tầng 2 bị thay toàn bộ, vì địa chỉ MAC chỉ có nghĩa trong một link. Header IP giữ nguyên địa chỉ, chỉ giảm TTL và sửa checksum. Kernel cộng `0x0100` vào checksum khi trừ TTL đi 1 ([`ip_decrease_ttl`](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L416-L422)), khớp với `70d5` thành `71d5`. Header TCP không ai đụng tới.
- **NAT sửa header tầng 3 và 4 nhưng giữ nguyên kết nối.** Sequence number không đổi, nên client và server vẫn ở trong cùng một kết nối TCP. Load balancer L4 kiểu NAT làm đúng như vậy, ví dụ IPVS hay kube-proxy ở chế độ iptables. Cơ chế của NAT nằm ở [nat.md](../../nat/nat.md).
- **Proxy kết thúc kết nối TCP.** Phía server thấy một kết nối khác hẳn, từ địa chỉ của proxy, với sequence number riêng. Chỉ 68 byte HTTP còn nguyên. X.200 mục 6.5.2.6 nói đúng điều này: thực thể tầng 4 chỉ có mặt ở end system, hoặc ở relay chuyển tiếp ở tầng 7.

### 4.2. Switch, router, load balancer và firewall

Từ kết quả trên suy ra được mỗi loại thiết bị làm được gì. Đây là cách dùng số tầng hằng ngày:

<div align="center">

| Thiết bị | Đọc tới | Làm được | Không làm được |
|:---|:---|:---|:---|
| Switch L2 | MAC | Chuyển frame trong một LAN, tách VLAN | Chặn theo IP hay port |
| Router L3 | IP | Chọn đường giữa các mạng | Biết có kết nối TCP nào đi qua |
| Load balancer L4 | IP, port | Chia kết nối TCP hay UDP cho nhiều server | Chia theo URL, vì không đọc HTTP |
| Load balancer L7 | HTTP | Chia theo đường dẫn, header, cookie | Đọc HTTPS khi không giữ certificate và private key |
| Firewall L3/L4 | IP, port, trạng thái kết nối | Chặn port 22 từ Internet | Phân biệt hai web site trên cùng IP và port 443 |
| WAF (firewall L7) | HTTP | Chặn request chứa SQL injection | Đọc HTTPS khi không kết thúc TLS |

</div>

Ba điều cần nhớ khi dùng bảng này:

- **Số tầng mô tả chức năng, không mô tả cái hộp.** Router ở nhà vừa route (tầng 3) vừa NAT (sửa port, tầng 4). Switch L3 vừa chuyển frame vừa route.
- **Firewall L3/L4 và NAT phải nhớ trạng thái kết nối** (conntrack) để nhận ra gói trả lời. Thiết bị có trạng thái thì hiểu một phần tầng 4, và chặn những gì nó không hiểu. Đó là lý do TCP option mới khó triển khai, và TLS 1.3 phải giả làm TLS 1.2 để đi qua middlebox ([handshake.md](../../../application/tls/handshake/handshake.md) mục 2).
- **Load balancer L4 vẫn biết tên miền của HTTPS** nhờ SNI (Server Name Indication) gửi rõ trong `ClientHello` của TLS. Đó là một lần nhìn trộm tầng trên, không phải tầng 4 thuần.

## 5. Chẩn đoán theo tầng

Khi kết nối hỏng, đi từ tầng dưới lên giúp loại trừ nhanh. Link chưa lên thì chưa cần xem DNS. Mỗi tầng hỏng theo một kiểu riêng, với mã lỗi riêng và thời gian chờ riêng.

### 5.1. Lỗi kết nối ở từng tầng

Lab dựng client `c`, router `r` và server `s`. Client chỉ có route tới `10.0.0.0/8` qua `r`. Router có route `unreachable` tới `10.0.3.0/24`, nên trả lời bằng ICMP. Router có route `blackhole` tới `10.0.4.0/24`, nên bỏ gói im lặng. Link của client trễ 1 ms như một LAN thật. Chương trình dưới đây gọi `connect()` tới từng địa chỉ, rồi in mã lỗi và thời gian chờ. Hai lệnh `curl` cuối thử lỗi TLS và lỗi HTTP.

<details>
<summary>Code</summary>

```cpp
// Connect to each ip:port given on the command line and print how the
// attempt ends and how long it takes.
//   g++ -std=c++17 -O2 -Wall -Wextra connect_errors.cpp -o connect_errors
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    int syn_retries = getenv("SYN_RETRIES") ? atoi(getenv("SYN_RETRIES")) : 2;
    for (int i = 1; i < argc; i++) {
        std::string target = argv[i];
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(atoi(target.substr(target.find(':') + 1).c_str()));
        inet_pton(AF_INET, target.substr(0, target.find(':')).c_str(), &a.sin_addr);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(fd, IPPROTO_TCP, TCP_SYNCNT, &syn_retries, sizeof syn_retries);
        auto t0 = std::chrono::steady_clock::now();
        int rc = connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        int err = errno;
        std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - t0;
        printf("%-13s %-12s %9.1f ms\n", argv[i], rc == 0 ? "connected" : strerrorname_np(err), ms.count());
        close(fd);
    }
}
```

```bash
#!/bin/bash
# How a connection fails at each layer. Needs no root:
#   unshare --user --map-root-user --net --mount bash errors.sh
# LONG=1 also waits out the blackhole with the default 6 SYN retries.
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done

# c --- r --- s, with 1 ms of delay on the client link as on a LAN
ip link add c0 netns c type veth peer name r1 netns r
ip link add r2 netns r type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n c route add 10.0.0.0/8 via 10.0.1.1     # no default route on the client
ip netns exec c tc qdisc add dev c0 root netem delay 1ms
ip -n r addr add 10.0.1.1/24 dev r1; ip -n r link set r1 up
ip -n r addr add 10.0.2.1/24 dev r2; ip -n r link set r2 up
ip -n s addr add 10.0.2.2/24 dev s0; ip -n s link set s0 up
ip -n s route add default via 10.0.2.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
ip -n r route add unreachable 10.0.3.0/24     # the router answers with ICMP
ip -n r route add blackhole 10.0.4.0/24       # the router drops without a word

openssl req -x509 -newkey rsa:2048 -nodes -subj /CN=demo -days 1 \
    -keyout key.pem -out cert.pem 2>/dev/null
ip netns exec s openssl s_server -quiet -www -accept 443 -cert cert.pem -key key.pem &
ip netns exec s python3 -m http.server 80 --bind 10.0.2.2 --directory "$(mktemp -d)" 2>/dev/null &
sleep 1

ip netns exec c ./connect_errors 192.0.2.1:80 10.0.1.99:80 10.0.3.1:80 10.0.4.1:80 \
    10.0.2.2:81 10.0.2.2:80
ip netns exec c curl -sS -o /dev/null https://10.0.2.2/ 2>&1 | head -1
ip netns exec c curl -sS -o /dev/null -f http://10.0.2.2/missing 2>&1 | head -1
if [ "${LONG:-0}" = 1 ]; then SYN_RETRIES=6 ip netns exec c ./connect_errors 10.0.4.1:80; fi
kill $(jobs -p)
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra connect_errors.cpp -o connect_errors
LONG=1 unshare --user --map-root-user --net --mount bash errors.sh
# -> 192.0.2.1:80  ENETUNREACH        0.0 ms
# -> 10.0.1.99:80  EHOSTUNREACH    3060.7 ms
# -> 10.0.3.1:80   EHOSTUNREACH       2.1 ms
# -> 10.0.4.1:80   ETIMEDOUT       7165.8 ms
# -> 10.0.2.2:81   ECONNREFUSED       1.1 ms
# -> 10.0.2.2:80   connected          1.0 ms
# -> curl: (60) SSL certificate problem: self-signed certificate
# -> curl: (22) The requested URL returned error: 404
# -> 10.0.4.1:80   ETIMEDOUT     132597.3 ms
```

</details>

Gom lại theo tầng:

<div align="center">

| Thử tới | Kết quả | Thời gian | Tầng | Chuyện gì đã xảy ra |
|:---|:---|---:|:---:|:---|
| `192.0.2.1:80` | `ENETUNREACH` | 0 ms | 3 | Client không có route, báo lỗi ngay mà không gửi gì |
| `10.0.1.99:80` | `EHOSTUNREACH` | 3061 ms | 2 | Không ai trả lời ARP sau 3 lần hỏi, mỗi lần cách 1 s |
| `10.0.3.1:80` | `EHOSTUNREACH` | 2.1 ms | 3 | Router trả ICMP host unreachable |
| `10.0.4.1:80` | `ETIMEDOUT` | 7166 ms | 3 | Router bỏ gói im lặng, client gửi lại SYN tới khi bỏ cuộc |
| `10.0.2.2:81` | `ECONNREFUSED` | 1.1 ms | 4 | Server trả RST vì không process nào nghe port 81 |
| `https://10.0.2.2/` | curl 60 | | 6 | Certificate tự ký, client không tin |
| `http://10.0.2.2/missing` | curl 22, HTTP 404 | | 7 | Server hiểu request nhưng không có tài nguyên đó |

</div>

> Router từ chối có lời, bằng ICMP, thì lỗi đến sau một RTT. Router hay firewall bỏ gói im lặng thì client phải chờ hết số lần gửi lại SYN. Lab đặt `TCP_SYNCNT` bằng 2, và kernel bỏ cuộc sau 7 s, giới hạn thời gian ứng với 2 lần gửi lại. Với giá trị mặc định, lần chạy `LONG=1` đo được 133 s. Lịch gửi lại SYN của Linux 6.8 nằm ở [connect.md](../../../socket/connect/connect.md) mục 3. Hơn hai phút cho một lỗi mà route sai chỉ mất 0 ms để báo.

Hai chi tiết đáng nhớ:

- `ECONNREFUSED` đến nhanh và chắc chắn. Gói đã tới máy đích và máy đó còn sống, chỉ là không có process nào nghe port đó. Đây là lỗi tầng 4, không phải lỗi mạng.
- Lỗi ARP mất 3 s vì kernel hỏi 3 lần, mỗi lần cách 1 s (`mcast_solicit` bằng 3, `retrans_time_ms` bằng 1000). Nó cùng mã `EHOSTUNREACH` với ICMP của router, nhưng thời gian chờ thì khác hẳn. Các trạng thái của bảng ARP nằm ở [arp.md](../../lan/arp/arp.md) mục 3.

### 5.2. Công cụ theo tầng

<div align="center">

| Tầng | Câu hỏi | Lệnh | Dấu hiệu hỏng |
|:---:|:---|:---|:---|
| 1 | Có tín hiệu không | `ip link show eth0` | `NO-CARRIER`, thiếu `LOWER_UP` |
| 2 | Có thấy máy bên cạnh không | `ip neigh` | Trạng thái `FAILED` hoặc `INCOMPLETE` |
| 3 | Có địa chỉ và route không | `ip addr`, `ip route get 1.1.1.1` | `Network is unreachable` |
| 3 | Packet có tới đích không | `ping`, `tracepath` | Mất gói, `Destination Host Unreachable` |
| 7 | Tên có phân giải được không | `getent hosts example.com`, `dig` | `Could not resolve host` |
| 4 | Port có mở không | `nc -vz host 443`, `ss -tlnp` | `Connection refused`, hoặc treo tới timeout |
| 6 | TLS có bắt tay được không | `openssl s_client -connect host:443` | `verify error`, `alert` |
| 7 | Ứng dụng trả lời gì | `curl -v https://host/` | Mã HTTP 4xx, 5xx |

</div>

DNS đứng giữa tầng 3 và tầng 4 trong thứ tự kiểm tra, dù nó là giao thức tầng 7. Lý do là phải có địa chỉ IP thì mới mở được kết nối.

> `ping` thành công chỉ chứng minh tầng 3. Server vẫn có thể từ chối port 443. Ngược lại, `ping` thất bại chưa chắc máy đích chết: nhiều mạng chặn ICMP nhưng vẫn cho TCP đi qua.

## 6. Tầng 5 và tầng 6 trong Internet

Internet không có tầng 5 và tầng 6 riêng. RFC 1122 mục 1.1.3 viết rằng tầng application của bộ giao thức Internet "gộp chức năng của hai tầng trên cùng của OSI", tức Presentation và Application. Việc của tầng Session thì nằm rải ở TCP và ở ứng dụng. Các chức năng đó vẫn tồn tại, chỉ là không có header riêng:

<div align="center">

| Chức năng theo OSI | Tầng | Trên Internet nằm ở |
|:---|:---:|:---|
| Mở và đóng hội thoại | 5 | Bắt tay TCP, header `Connection: close` của HTTP |
| Điểm đồng bộ, tải tiếp từ chỗ dừng | 5 | HTTP `Range: bytes=1000000-` |
| Nối lại phiên cũ | 5 | TLS session resumption, cookie phiên của HTTP |
| Mã ký tự | 6 | `Content-Type: text/html; charset=utf-8` |
| Cú pháp dữ liệu | 6 | JSON, protobuf, ASN.1 DER trong certificate |
| Nén | 6 | `Content-Encoding: gzip` |
| Mã hóa | 6 | TLS |

</div>

TLS cho thấy ép một giao thức vào đúng một tầng là câu hỏi sai:

- TLS chạy trên TCP, nên ở trên tầng 4.
- Nó đưa cho ứng dụng một dòng byte đã mã hóa, nên ở dưới tầng 7.
- Nó vừa bắt tay và nối lại phiên (việc của tầng 5), vừa mã hóa (việc của tầng 6).
- Trong code, TLS là một thư viện mà ứng dụng link vào, như OpenSSL trong curl.

QUIC còn xóa luôn ranh giới. Nó chở các message bắt tay của TLS 1.3 trong frame `CRYPTO` của chính nó, và mã hóa luôn thông tin điều khiển của tầng 4 như số packet và ACK, những thứ TCP để lộ trong header (RFC 9001).

> Hỏi "TLS ở tầng mấy" thì trả lời "tầng 5 và 6 nếu ánh xạ sang OSI, tầng application nếu theo TCP/IP" là đủ. Điều quan trọng là hệ quả: thiết bị muốn đọc nội dung HTTPS phải kết thúc TLS, tức phải là relay tầng 7.

## 7. Bộ giao thức OSI

OSI không chỉ là một mô hình. ISO và CCITT (nay là ITU-T) còn chuẩn hóa giao thức cho từng tầng. Năm 1988, Bộ Thương mại Mỹ yêu cầu mọi máy tính mà cơ quan chính phủ mua sau tháng 8 năm 1990 phải theo chuẩn OSI. Dù vậy, tới đầu thập niên 1990 dự án gần như dừng lại. TCP/IP đã chạy được, miễn phí, và có sẵn trong BSD Unix, còn giao thức OSI vừa phức tạp vừa ra đời muộn. Một số mảnh vẫn còn sống tới hôm nay:

<div align="center">

| Thành phần OSI | Tầng | Số phận |
|:---|:---:|:---|
| X.400 (mail), FTAM (truyền file) | 7 | Thay bằng SMTP, FTP, HTTP |
| X.500 (directory) | 7 | Bản rút gọn của nó là LDAP, nền của Active Directory |
| X.509 (certificate của X.500) | 7 | Định dạng certificate của mọi kết nối HTTPS |
| ASN.1, mã hóa BER và DER | 6 | Cú pháp của certificate, SNMP, LDAP |
| TP0 tới TP4 | 4 | Thay bằng TCP và UDP |
| CLNP | 3 | Thay bằng IP. RFC 1122 ghi CLNP vốn lấy IP làm mẫu |
| IS-IS (giao thức định tuyến) | 3 | Vẫn chạy trong mạng lõi của nhiều nhà mạng, nay chở IP (RFC 1195) |

</div>

Note [certificate.md](../../../application/tls/certificate/certificate.md) đọc cấu trúc DER của một chứng chỉ X.509, tức là đọc đúng di sản tầng 6 và tầng 7 của OSI.

## 8. Ứng dụng trong MDD

### 8.1. Lý do lỗi khi đồng bộ report lên OCM

**Bài toán.** MDD đẩy report lên My OPSWAT Central Management (OCM) qua HTTPS. Khi một report không lên được, câu "không kết nối được" không giúp người dùng sửa gì. Lỗi DNS cần sửa cấu hình DNS. Lỗi route cần sửa gateway. Certificate không tin được thường do một proxy đang chặn và giải mã HTTPS. Mỗi lỗi nằm ở một tầng, và mỗi tầng chỉ ra một chỗ khác nhau để sửa.

**Cách làm.** Sau mỗi lần libcurl thất bại, MDD đọc bốn tín hiệu, mỗi tín hiệu thuộc một tầng, rồi ánh xạ chúng thành lý do ([`MapCurlFailureDetail`](code/mdd/CurlOcmTransport.cpp#L81-L122)):

- Mã lỗi libcurl (`CURLE_*`) cho biết giai đoạn nào hỏng: phân giải tên, kết nối, hay TLS.
- `errno` của socket tách tầng 3 khỏi tầng 4 trong cùng một `CURLE_COULDNT_CONNECT`. `ECONNREFUSED` là tầng 4, còn `ENETUNREACH` và `EHOSTUNREACH` là tầng 3.
- Cờ `connected`, bật khi libcurl đo được thời gian connect ([`EzCurl.cpp`](../tcp-ip/code/mdd/EzCurl.cpp#L283)), tách timeout lúc bắt tay TCP khỏi timeout lúc đang tải.
- Mã verify của OpenSSL tách ba lỗi certificate ([`MapCertificateFailure`](code/mdd/CurlOcmTransport.cpp#L41-L61)).

Kết quả được đổi thành mã lý do ([`ClassifyReportTransferFailure`](code/mdd/OperationClassifier.cpp#L81-L140)), và UI hiện câu tương ứng cạnh report ([`reportSyncReasons.js`](code/mdd/reportSyncReasons.js#L49-L104)):

<div align="center">

| Tín hiệu | Lý do | Tầng | UI bảo người dùng kiểm tra |
|:---|:---|:---:|:---|
| `CURLE_COULDNT_RESOLVE_HOST` | `dns_failure` | 7, DNS | Cấu hình DNS của mạng |
| `CURLE_COULDNT_CONNECT` với `ENETUNREACH` hoặc `EHOSTUNREACH` | `host_unreachable` | 3 | Gateway và routing |
| `CURLE_COULDNT_CONNECT` với `ECONNREFUSED` | `connection_refused` | 4 | Firewall đang chặn |
| `CURLE_OPERATION_TIMEDOUT`, chưa kết nối | `connect_timeout` | 3, 4 | Mạng đang chặn kết nối |
| `CURLE_OPERATION_TIMEDOUT`, đã kết nối | `upload_timeout` | 7 | Mạng chậm |
| `X509_V_ERR_CERT_HAS_EXPIRED` | `certificate_date_invalid` | 6 | Ngày giờ trên MetaDefender Drive |
| `X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY` | `certificate_untrusted` | 6 | Proxy hay firewall đang soi HTTPS |

</div>

Bảng này khớp với lab ở mục 5.1. Mỗi lý do dựa trên đúng tín hiệu mà một tầng để lại: `ENETUNREACH` báo ngay, `EHOSTUNREACH` đến từ ARP hoặc ICMP, `ECONNREFUSED` là một RST, và timeout là dấu vết của gói bị bỏ im lặng. Dòng cuối là hệ quả của mục 6: proxy muốn soi HTTPS phải kết thúc TLS và ký lại certificate bằng CA của nó, nên MDD thấy một certificate không tin được.

### 8.2. Hai lớp kiểm soát trên port 8081

**Bài toán.** Backend MDD mở một WebSocket server cho UI chạy trên chính máy đó, và cho SMC (Smart Touch) nối qua cáp USB. Server lắng nghe `0.0.0.0:8081`, tức trên mọi interface ([`MsgServer.h`](../../../../multithread/atomic/code/mdd/MsgServer.h#L327-L328)). Chỉ hai nguồn đó được gọi API.

**Cách làm.** MDD kiểm ở hai tầng khác nhau:

- **Tầng 3 và 4, chỉ trên link USB tới SMC.** Chain `GUEST_NET` của iptables chỉ nhận kết nối mới từ `169.254.100.1` tới `169.254.100.2`. Gói trả lời cho các kết nối mà MDD tự mở được nhận nhờ conntrack. Mọi gói khác bị bỏ ([`setup-guest-network.sh`](../tcp-ip/code/mdd/setup-guest-network.sh#L83-L97)).
- **Tầng 7, trên mọi interface.** `OnHandshake` đọc địa chỉ IP của peer, và chỉ cho upgrade lên WebSocket khi địa chỉ đó là loopback hoặc `169.254.100.1`. Địa chỉ khác nhận HTTP 406 ([`MsgServer.h`](../../../../multithread/atomic/code/mdd/MsgServer.h#L315-L323)).

Hai lớp khác nhau đúng như bảng ở mục 4.2. Firewall tầng 3 và 4 bỏ gói trước khi có kết nối, nên backend không tốn gì. Kiểm tra tầng 7 chỉ chạy sau khi bắt tay TCP xong và server đã đọc request upgrade. Bù lại, nó nằm ngay trong code của server và áp dụng cho mọi interface.

## 9. Sai lầm thường gặp

1. **Đếm tầng theo TCP/IP khi nói "L4".** Trong mô hình TCP/IP bốn tầng, transport là tầng thứ 3 tính từ dưới. Nhưng "load balancer L4" trong ngành luôn chỉ tầng transport của OSI. Khi nói số tầng, mặc định là số của OSI.
2. **Ép mọi giao thức vào đúng một tầng.** TLS nằm giữa tầng 4 và tầng 7 (mục 6). ARP đi trong frame Ethernet nhưng phục vụ tầng 3. ICMP chạy trên IP, nhưng RFC 1122 coi nó là một phần của IP. BGP là ứng dụng chạy trên TCP, nhưng quyết định đường đi của tầng 3. Mô hình là từ vựng, không phải luật phân loại.
3. **Nghĩ một gói có bảy header.** Request HTTP ở mục 4.1 chỉ có ba header: Ethernet, IPv4 và TCP. Tầng 1 không có header, còn tầng 5 và 6 không có giao thức riêng.
4. **Coi `ping` được là dịch vụ chạy được.** `ping` chỉ thử tầng 3. Port đóng (`ECONNREFUSED`) hay certificate sai (curl 60) vẫn xảy ra khi `ping` thành công.
5. **Đọc `ECONNREFUSED` thành mất mạng.** RST đến nghĩa là gói đã tới nơi và máy đích còn sống. Cần đi tìm process không nghe port, không phải tìm lỗi route.
6. **Nghĩ load balancer L4 đọc được URL.** Nó chỉ thấy IP và port, cùng lắm là SNI. Chia theo đường dẫn cần L7, và L7 với HTTPS cần giữ certificate cùng private key.
7. **Quên cái giá của gói bị bỏ im lặng.** Route `blackhole` hay firewall `DROP` làm client chờ hết số lần gửi lại SYN, 133 s với cấu hình mặc định (mục 5.1). Vì vậy MDD gỡ default route qua SMC khi SMC không chuyển tiếp được ([tcp-ip.md](../tcp-ip/tcp-ip.md) mục 8.2).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Tầng | Tên | PDU | Địa chỉ | Relay | Lệnh kiểm tra | Lỗi điển hình |
|:---:|:---|:---|:---|:---|:---|:---|
| 7 | Application | message | URL, tên miền | proxy, load balancer L7 | `curl -v` | HTTP 404, 503 |
| 6 | Presentation | message | - | - | `openssl s_client` | certificate verify failed |
| 5 | Session | message | - | - | - | - |
| 4 | Transport | segment, datagram | port | NAT, load balancer L4 | `nc -vz`, `ss -tn` | `ECONNREFUSED`, `ETIMEDOUT` |
| 3 | Network | packet | IP | router | `ip route get`, `ping` | `ENETUNREACH`, `EHOSTUNREACH` |
| 2 | Data link | frame | MAC | switch, bridge | `ip neigh` | ARP `FAILED` |
| 1 | Physical | bit | - | hub, repeater | `ip link` | `NO-CARRIER` |

</div>

- PDU tầng N gồm PCI (header) và SDU (dữ liệu tầng trên). PDU tầng N trở thành SDU của tầng N-1.
- Thiết bị tầng N chỉ đọc và sửa header từ tầng 1 tới N, và để nguyên mọi thứ phía trên.
- Tầng 1 tới 3 chạy ở mọi máy trên đường đi, tầng 4 tới 7 chỉ chạy ở hai đầu.
- Trên Linux, tầng 5 tới 7 chạy trong user space, tầng 3 và 4 trong kernel space, tầng 2 chia giữa kernel và card mạng, tầng 1 nằm trong card mạng.
- "L4", "L7" trong ngành là số tầng của OSI.
- Lỗi có ICMP hay RST đến sau một RTT. Gói bị bỏ im lặng thì chờ tới timeout, mặc định hơn hai phút.

## 11. Nguồn tham khảo

- ITU-T X.200 (07/1994), *Information technology - Open Systems Interconnection - Basic Reference Model: The basic model*. Cùng nội dung với ISO/IEC 7498-1:1994. Các mục đã dùng: 5.6 (data unit), 5.8.1 (segmenting, blocking), 6.2 (nguyên tắc chọn tầng), 6.5 (relay system), 7.4.2 (tầng transport). [itu.int](https://www.itu.int/rec/T-REC-X.200-199407-I/en)
- ISO/IEC 7498-1:1994, bản miễn phí trong danh sách ISO Publicly Available Standards. [standards.iso.org](https://standards.iso.org/ittf/PubliclyAvailableStandards/index.html)
- H. Zimmermann, "OSI Reference Model - The ISO Model of Architecture for Open Systems Interconnection", IEEE Transactions on Communications 28(4), 1980. [doi](https://doi.org/10.1109/TCOM.1980.1094702)
- J. Day, H. Zimmermann, "The OSI reference model", Proceedings of the IEEE 71(12), 1983. [doi](https://doi.org/10.1109/PROC.1983.12775)
- R. Braden (ed.), RFC 1122, *Requirements for Internet Hosts - Communication Layers*, mục 1.1.3. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- A. Tanenbaum, D. Wetherall, *Computer Networks*, 5th ed., Pearson 2011, mục 1.4: mô hình OSI, mô hình TCP/IP và phần phê bình cả hai.
- A. L. Russell, "OSI: The Internet That Wasn't", IEEE Spectrum, 2013. [spectrum.ieee.org](https://spectrum.ieee.org/osi-the-internet-that-wasnt)
- RFC 9001, *Using TLS to Secure QUIC*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9001)
- RFC 1195, *Use of OSI IS-IS for Routing in TCP/IP and Dual Environments*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1195)
- Linux v6.8, [`include/net/ip.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/ip.h#L416-L422) (`ip_decrease_ttl`) và [`net/ipv4/route.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L941) (`ip_error`, ICMP cho route `unreachable`).
- Man page [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html) (route `unreachable`, `blackhole`), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) (`tcp_syn_retries`, `TCP_SYNCNT`), [arp(7)](https://man7.org/linux/man-pages/man7/arp.7.html) (`mcast_solicit`, `retrans_time_ms`), [packet(7)](https://man7.org/linux/man-pages/man7/packet.7.html) (`AF_PACKET`).
