# Subnet (mạng con)

> Đọc sau [lan.md](../lan.md). LAN quyết định frame tới được những máy nào. Note này nói về địa chỉ IP trên một LAN: subnet là gì, máy quyết định gửi thẳng hay qua router ra sao, và route được chọn theo prefix thế nào. Phần cuối nói về cách chia một khối địa chỉ thành nhiều subnet.
>
> Điều đáng ngạc nhiên nhất: đặt sai prefix hiếm khi làm máy mất mạng hẳn. Trong lab ở mục 3.2, laptop có prefix /16 thay vì /24 vẫn vào được Internet và vẫn tới được máy in cùng LAN. Chỉ server ở subnet bên cạnh là không tới được, sau 3.1 s chờ ARP. Bật proxy ARP trên router thì lỗi biến mất, nên prefix sai có thể tồn tại rất lâu mà không ai để ý.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215, socat 1.7.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Subnet là một khối địa chỉ IP có chung phần đầu, gọi là prefix, và thường gắn với đúng một LAN. Máy so địa chỉ đích với prefix của mình: cùng subnet thì hỏi ARP rồi gửi thẳng, khác subnet thì gửi cho gateway. Khi nhiều route cùng khớp một đích, route có prefix dài nhất thắng (longest prefix match).

- **Là gì**: một khối địa chỉ viết dạng `192.168.1.0/24`. 24 bit đầu là phần mạng, giống nhau ở mọi máy trong subnet. 8 bit còn lại là phần host.
- **Để làm gì**: để route theo khối thay vì theo từng địa chỉ. Router chỉ cần một route cho cả 256 địa chỉ của `192.168.1.0/24`, còn máy chỉ cần prefix để biết gửi thẳng hay qua gateway.
- **Vì sao prefix dài ngắn tùy ý**: các lớp A, B, C cũ cố định prefix 8, 16 và 24 bit, vừa phí địa chỉ vừa làm bảng route của Internet phình to. Từ năm 1993, CIDR (Classless Inter-Domain Routing) cho mỗi mạng nhận đúng cỡ nó cần, và cho gộp nhiều mạng liền nhau thành một route (mục 2.2).

## 2. Prefix

### 2.1. Đọc một prefix

Địa chỉ IPv4 dài 32 bit, và prefix `/n` nói rằng n bit đầu là phần mạng. Netmask là một cách viết khác của cùng thông tin: n bit 1 rồi 32 - n bit 0. Ví dụ `/26` là `255.255.255.192`. Từ địa chỉ và prefix tính ra ba giá trị:

$$
\text{network} = \text{addr} \land \text{mask}, \qquad \text{broadcast} = \text{network} \lor \lnot\,\text{mask}, \qquad \text{hosts} = 2^{32-n} - 2
$$

Hình dưới làm phép tính đó cho `192.168.10.37/26`.

<p align="center">
  <img src="images/prefix_bits.svg" alt="Địa chỉ 192.168.10.37 viết ở dạng nhị phân, 26 bit đầu là phần mạng và 6 bit cuối là phần host; netmask 255.255.255.192; địa chỉ mạng 192.168.10.0 có phần host toàn 0, broadcast 192.168.10.63 có phần host toàn 1">
</p>

Địa chỉ đầu của subnet là địa chỉ mạng, địa chỉ cuối là địa chỉ broadcast. Không máy nào được gán hai địa chỉ này, nên một /26 có 62 địa chỉ dùng được. Có một mẹo tính nhẩm: lấy 256 trừ byte cuối cùng khác 255 của netmask, được cỡ của khối, ở đây là 256 - 192 = 64. Các subnet /26 bắt đầu ở bội của 64: `.0`, `.64`, `.128`, `.192`. Địa chỉ `.37` rơi vào khối từ `.0` tới `.63`.

<div align="center">

| Prefix | Netmask | Số địa chỉ | Địa chỉ dùng được | Thường gặp ở |
|:---|:---|---:|---:|:---|
| /8 | `255.0.0.0` | 16 777 216 | 16 777 214 | `10.0.0.0/8` của mạng riêng |
| /16 | `255.255.0.0` | 65 536 | 65 534 | `172.17.0.0/16` của Docker, `169.254.0.0/16` |
| /22 | `255.255.252.0` | 1 024 | 1 022 | Khối cấp cho một văn phòng nhỏ |
| /24 | `255.255.255.0` | 256 | 254 | Hầu hết LAN văn phòng và LAN ở nhà |
| /25 | `255.255.255.128` | 128 | 126 | Nửa của một /24 |
| /26 | `255.255.255.192` | 64 | 62 | |
| /27 | `255.255.255.224` | 32 | 30 | |
| /28 | `255.255.255.240` | 16 | 14 | |
| /29 | `255.255.255.248` | 8 | 6 | |
| /30 | `255.255.255.252` | 4 | 2 | Link điểm-điểm kiểu cũ |
| /31 | `255.255.255.254` | 2 | 2 | Link điểm-điểm (mục 6.1) |
| /32 | `255.255.255.255` | 1 | 1 | Một địa chỉ đơn lẻ: loopback của router, IP ảo |

</div>

### 2.2. Từ lớp địa chỉ tới CIDR

IPv4 ban đầu chia địa chỉ thành lớp, nhận ra từ vài bit đầu (RFC 791, 1981). Độ dài prefix suy ra từ chính địa chỉ:

<div align="center">

| Lớp | Bit đầu | Byte đầu | Prefix | Số host mỗi mạng |
|:---|:---|:---|:---|---:|
| A | `0` | 0 tới 127 | /8 | 16 777 214 |
| B | `10` | 128 tới 191 | /16 | 65 534 |
| C | `110` | 192 tới 223 | /24 | 254 |
| D | `1110` | 224 tới 239 | Multicast | - |
| E | `1111` | 240 tới 255 | Dành riêng | - |

</div>

Cách chia này hỏng theo hai hướng. Một công ty có 300 máy không vừa lớp C, nên nhận cả một lớp B với 65 534 địa chỉ, và lớp B cạn dần. Còn các công ty chọn nhiều lớp C thì mỗi lớp C là một route riêng trong bảng route của Internet. RFC 950 (1985) đã cho chia nhỏ một mạng bên trong tổ chức bằng netmask. RFC 1519 (1993), nay là RFC 4632, bỏ hẳn lớp: prefix dài bao nhiêu cũng được, và nhiều khối liền nhau gộp được thành một route.

> Lớp địa chỉ đã chết từ 1993 nhưng vẫn còn trong thói quen. `10.x.x.x` không có nghĩa là phải dùng /8, và `192.168.x.x` không có nghĩa là phải dùng /24. Độ dài prefix là một con số cấu hình riêng, không suy ra được từ địa chỉ.

### 2.3. Dải địa chỉ đặc biệt

Một số khối có công dụng riêng, ghi trong registry của IANA (RFC 6890):

<div align="center">

| Khối | Dùng cho | Router trên Internet |
|:---|:---|:---|
| `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16` | Mạng riêng (RFC 1918) | Không chuyển. Ra Internet phải qua NAT ([nat.md](../../nat/nat.md)) |
| `100.64.0.0/10` | NAT của nhà mạng, CGNAT (RFC 6598) | Không chuyển ra ngoài nhà mạng |
| `169.254.0.0/16` | Link-local, máy tự gán khi không có DHCP (RFC 3927) | Không chuyển qua bất kỳ router nào |
| `127.0.0.0/8` | Loopback | Không rời khỏi máy |
| `192.0.2.0/24`, `198.51.100.0/24`, `203.0.113.0/24` | Ví dụ trong tài liệu (RFC 5737) | Không chuyển |
| `224.0.0.0/4` | Multicast | Chuyển theo nhóm |
| `255.255.255.255` | Broadcast trong LAN hiện tại | Không chuyển |

</div>

Các lab dưới đây dùng `198.51.100.0/24` cho máy đóng vai Internet, đúng mục đích của khối đó.

## 3. Gửi thẳng hay qua gateway

### 3.1. Route của subnet

Khi gán `192.168.1.10/24` cho `eth0`, kernel tạo ba route ([fib_frontend.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_frontend.c#L1126-L1152)):

- `local 192.168.1.10` trong bảng `local`: packet tới địa chỉ này là của máy, không gửi ra ngoài.
- `broadcast 192.168.1.255` trong bảng `local`: packet tới địa chỉ này là broadcast của subnet.
- `192.168.1.0/24 dev eth0 scope link` trong bảng `main`: mọi địa chỉ trong subnet nằm ngay trên link, gọi là on-link.

Phần cuối của lab ở mục 6.1 in ra hai route đầu cho một địa chỉ `/24`. Quyết định "gửi thẳng hay qua gateway" chỉ là việc tra bảng route (RFC 1122 mục 3.3.1.1). Đích khớp route on-link thì máy hỏi ARP chính địa chỉ đích. Đích chỉ khớp route có `via` thì máy hỏi ARP địa chỉ gateway, và gửi frame tới MAC của gateway. Địa chỉ IP đích trong packet vẫn giữ nguyên, và gateway chuyển tiếp packet đi tiếp ([router.md](../../router/router.md) mục 2).

<p align="center">
  <img src="images/on_link.svg" alt="Laptop 192.168.1.10/24 gửi tới máy in 192.168.1.200 trong cùng subnet: hỏi ARP máy in, frame tới MAC của máy in. Gửi tới server 192.168.2.20 ở subnet khác: hỏi ARP gateway 192.168.1.1, frame tới MAC của router, IP đích vẫn là 192.168.2.20">
</p>

### 3.2. Prefix sai

Prefix của một máy phải khớp với prefix thật của LAN. Lab dưới đây cho thấy chuyện gì xảy ra khi nó không khớp. Laptop và máy in nằm trên LAN văn phòng `192.168.1.0/24` sau router. Router còn nối tới server ở subnet `192.168.2.0/24`, và tới web server `198.51.100.10` đóng vai Internet. Mọi máy có prefix đúng, trừ laptop, như khi ai đó gõ sai prefix lúc đặt IP tĩnh.

Script cho laptop thử bốn cấu hình và ping cả ba đích. Với mỗi cấu hình, nó in route mà kernel chọn, bộ đếm của router và bảng ARP của laptop. Ở cấu hình cuối, laptop ghi frame của nó vào `laptop.pcap` bằng chương trình `capture` của [switch.md](../switch/switch.md) mục 2.1.

<details>
<summary>Code</summary>

```cpp
// Capture every frame of one interface, both directions, into a pcap file that
// tcpdump -r and Wireshark open. The interface is given as namespace:interface.
// A VLAN tag that the kernel moved out of the frame is put back, as libpcap does.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture pc:eth0 15000 pc.pcap
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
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
    setns(there, CLONE_NEWNET);
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    int one = 1;
    setsockopt(fd, SOL_PACKET, PACKET_AUXDATA, &one, sizeof one);   // tells us about VLAN tags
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
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        static unsigned char frame[65536 + 4];
        char ctl[256];
        iovec iov{frame, 65536};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n < 14) continue;
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            auto* aux = reinterpret_cast<tpacket_auxdata*>(CMSG_DATA(c));
            if (c->cmsg_type != PACKET_AUXDATA || !(aux->tp_status & TP_STATUS_VLAN_VALID)) continue;
            uint16_t tag[2] = {htons((aux->tp_status & TP_STATUS_VLAN_TPID_VALID) ? aux->tp_vlan_tpid : ETH_P_8021Q),
                               htons(aux->tp_vlan_tci)};
            memmove(frame + 16, frame + 12, n - 12);   // make room after the two MAC addresses
            memcpy(frame + 12, tag, 4);
            n += 4;
        }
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
# The office LAN 192.168.1.0/24 has a laptop, a printer and the router. The
# router also reaches the server subnet 192.168.2.0/24 and a web server at
# 198.51.100.10 that stands for the Internet. Everyone has the right prefix but
# the laptop, which tries four settings. With the last one, the laptop records
# its frames into laptop.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash mask.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in sw router laptop printer server web; do ip netns add $n; ip -n $n link set lo up; done
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for d in router:eth1:00:01 laptop:eth0:00:10 printer:eth0:02:00; do   # name:interface:end of the MAC
    IFS=: read n dev mac <<< ${d%:*:*}:${d#*:*:}
    ip link add p$n netns sw type veth peer name $dev netns $n
    ip -n sw link set p$n master br0 up
    ip -n $n link set $dev address 02:00:00:00:$mac up
done
ip link add eth2 netns router type veth peer name eth0 netns server
ip link add eth3 netns router type veth peer name eth0 netns web
ip -n router addr add 192.168.1.1/24 dev eth1
ip -n router addr add 192.168.2.1/24 dev eth2;   ip -n router link set eth2 up
ip -n router addr add 198.51.100.1/24 dev eth3;  ip -n router link set eth3 up
ip -n printer addr add 192.168.1.200/24 dev eth0; ip -n printer route add default via 192.168.1.1
ip -n server addr add 192.168.2.20/24 dev eth0;  ip -n server link set eth0 up
ip -n server route add default via 192.168.2.1
ip -n web addr add 198.51.100.10/24 dev eth0;    ip -n web link set eth0 up
ip -n web route add default via 198.51.100.1
ip netns exec router sysctl -qw net.ipv4.ip_forward=1
for n in laptop printer server web; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec laptop sysctl -qw net.ipv4.conf.all.accept_redirects=1   # the kernel default for a host
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
count() { ip netns exec router nstat -az $1 | awk 'NR > 1 { print $2 }'; }
counters() {
    echo "   the router forwarded $(( $(count IpForwDatagrams) - fwd )) packets, sent $(( $(count IcmpOutRedirects) - red )) redirects"
}

try() {                                       # try <prefix length of the laptop> <proxy_arp on the router>
    ip -n laptop addr flush dev eth0
    ip -n laptop addr add 192.168.1.10/$1 dev eth0
    ip -n laptop route add default via 192.168.1.1
    ip -n laptop neigh flush dev eth0
    ip netns exec router sysctl -qw net.ipv4.conf.eth1.proxy_arp=$2
    echo "== the laptop has 192.168.1.10/$1, proxy_arp on the router: $2"
    fwd=$(count IpForwDatagrams); red=$(count IcmpOutRedirects)
    for t in printer:192.168.1.200 server:192.168.2.20 web:198.51.100.10; do
        route=$(ip -n laptop route get ${t#*:} | awk 'NR == 1 { for (i = 1; i < NF; i++) if ($i == "via") { print "via", $(i + 1); exit }
                                                              print "on-link" }')
        t0=$(date +%s%N)
        out=$(ip netns exec laptop ping -c 1 -W 4 ${t#*:} | grep -o 'time=.*\|Destination Host Unreachable' || echo "no reply")
        printf '   %-7s %-14s %-16s %s, after %d ms\n' ${t%:*} ${t#*:} "$route" "$out" $(( ($(date +%s%N) - t0) / 1000000 ))
    done
    counters
    ip -n laptop neigh show dev eth0 | sed 's/^/   ARP table of the laptop: /'
}
try 24 0                                      # right
try 16 0                                      # too short a prefix: the other subnets look local
try 16 1                                      # the same, with proxy ARP on the router
./capture laptop:eth0 2500 laptop.pcap & capture=$!
sleep 0.2
try 25 0                                      # too long a prefix: half of the LAN looks remote
sleep 0.5
echo "== the laptop, still with /25, pings the printer 3 more times, 0.5 s apart"
fwd=$(count IpForwDatagrams); red=$(count IcmpOutRedirects)
ip netns exec laptop ping -c 3 -i 0.5 192.168.1.200 | grep -o 'icmp_seq.*'
counters
ip -n laptop route get 192.168.1.200 | sed 's/ *$//; s/^/   /'
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash mask.sh
# -> == the laptop has 192.168.1.10/24, proxy_arp on the router: 0
# ->    printer 192.168.1.200  on-link          time=0.062 ms, after 5 ms
# ->    server  192.168.2.20   via 192.168.1.1  time=0.060 ms, after 4 ms
# ->    web     198.51.100.10  via 192.168.1.1  time=0.046 ms, after 4 ms
# ->    the router forwarded 4 packets, sent 0 redirects
# ->    ARP table of the laptop: 192.168.1.1 lladdr 02:00:00:00:00:01 REACHABLE
# ->    ARP table of the laptop: 192.168.1.200 lladdr 02:00:00:00:02:00 REACHABLE
# -> == the laptop has 192.168.1.10/16, proxy_arp on the router: 0
# ->    printer 192.168.1.200  on-link          time=0.066 ms, after 5 ms
# ->    server  192.168.2.20   on-link          Destination Host Unreachable, after 3061 ms
# ->    web     198.51.100.10  via 192.168.1.1  time=0.090 ms, after 6 ms
# ->    the router forwarded 2 packets, sent 0 redirects
# ->    ARP table of the laptop: 192.168.1.1 lladdr 02:00:00:00:00:01 REACHABLE
# ->    ARP table of the laptop: 192.168.2.20  FAILED
# ->    ARP table of the laptop: 192.168.1.200 lladdr 02:00:00:00:02:00 REACHABLE
# -> == the laptop has 192.168.1.10/16, proxy_arp on the router: 1
# ->    printer 192.168.1.200  on-link          time=0.054 ms, after 4 ms
# ->    server  192.168.2.20   on-link          time=435 ms, after 440 ms
# ->    web     198.51.100.10  via 192.168.1.1  time=0.094 ms, after 6 ms
# ->    the router forwarded 4 packets, sent 0 redirects
# ->    ARP table of the laptop: 192.168.1.1 lladdr 02:00:00:00:00:01 REACHABLE
# ->    ARP table of the laptop: 192.168.2.20 lladdr 02:00:00:00:00:01 REACHABLE
# ->    ARP table of the laptop: 192.168.1.200 lladdr 02:00:00:00:02:00 REACHABLE
# -> == the laptop has 192.168.1.10/25, proxy_arp on the router: 0
# ->    printer 192.168.1.200  via 192.168.1.1  time=0.099 ms, after 5 ms
# ->    server  192.168.2.20   via 192.168.1.1  time=0.041 ms, after 5 ms
# ->    web     198.51.100.10  via 192.168.1.1  time=0.045 ms, after 4 ms
# ->    the router forwarded 5 packets, sent 1 redirects
# ->    ARP table of the laptop: 192.168.1.1 lladdr 02:00:00:00:00:01 REACHABLE
# ->    ARP table of the laptop: 192.168.1.200 lladdr 02:00:00:00:02:00 REACHABLE
# -> == the laptop, still with /25, pings the printer 3 more times, 0.5 s apart
# -> icmp_seq=1 Redirect Host(New nexthop: 192.168.1.200)
# -> icmp_seq=1 ttl=64 time=0.059 ms
# -> icmp_seq=2 ttl=64 time=0.061 ms
# -> icmp_seq=3 ttl=64 time=0.059 ms
# ->    the router forwarded 1 packets, sent 1 redirects
# ->    192.168.1.200 via 192.168.1.200 dev eth0 src 192.168.1.10 uid 0
# ->        cache <redirected> expires 298sec
```

</details>

<div align="center">

| Prefix của laptop | Tới máy in, cùng LAN | Tới server, subnet bên cạnh | Tới web server, Internet |
|:---|:---|:---|:---|
| /24, đúng | Thẳng, 0.06 ms | Qua router, 0.06 ms | Qua router, 0.05 ms |
| /16 | Thẳng | `Destination Host Unreachable` sau 3061 ms | Qua router, 0.09 ms |
| /16, router bật proxy ARP | Thẳng | Qua router mà laptop không biết, lần đầu 435 ms | Qua router, 0.09 ms |
| /25 | Qua router, rồi thẳng sau một ICMP redirect | Qua router | Qua router |

</div>

Hình dưới đặt ba prefix đó lên trục địa chỉ, cạnh hai subnet thật.

<p align="center">
  <img src="images/wrong_prefix.svg" alt="Trục địa chỉ với hai subnet thật 192.168.1.0/24 (laptop .10, máy in .200) và 192.168.2.0/24 (server .20). Prefix /16 của laptop phủ cả hai subnet nên laptop tưởng server ở cùng LAN. Prefix /25 của laptop chỉ phủ nửa đầu của 192.168.1.0/24 nên laptop tưởng máy in ở xa">
</p>

Bốn điều rút ra:

- **Prefix quá ngắn làm subnet bên cạnh biến mất.** Với /16, laptop tưởng server `192.168.2.20` nằm trên LAN của mình. Nó hỏi ARP, không ai trả lời, và sau 3 lần hỏi thì báo lỗi ([arp.md](../arp/arp.md) mục 3). Internet vẫn chạy, vì `198.51.100.10` nằm ngoài `192.168.0.0/16` nên vẫn đi qua gateway. Triệu chứng đặc trưng là "Internet vào được, nhưng vài server nội bộ thì không".
- **Proxy ARP che lỗi đó.** Khi bật `proxy_arp`, router trả lời ARP thay cho mọi địa chỉ mà nó route qua một interface khác ([arp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/arp.c#L473-L497), [L859-L882](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/arp.c#L859-L882)). Bảng ARP của laptop ghi `192.168.2.20` ở MAC `02:00:00:00:00:01` của router. Với request broadcast, Linux trả lời proxy sau một khoảng ngẫu nhiên dưới `proxy_delay`, mặc định 0.8 s, để máy thật có cơ hội trả lời trước ([neighbour.c](https://github.com/torvalds/linux/blob/v6.8/net/core/neighbour.c#L1657-L1666)). Ping đầu vì vậy mất 435 ms.
- **Prefix quá dài làm nửa LAN thành ở xa.** Với /25, máy in ở `.200` nằm ngoài `192.168.1.0/25`, nên laptop gửi cho router. Router chuyển packet ra đúng interface vừa nhận, và gửi ICMP redirect báo laptop gửi thẳng ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L1821-L1829)). Máy in có prefix đúng nên trả lời thẳng cho laptop. Đường đi và đường về khác nhau, và một firewall có trạng thái trên router chỉ thấy một nửa kết nối.
- **Redirect không sửa ngay.** Laptop chỉ ghi redirect khi đã có MAC của gateway mới, nên redirect đầu tiên chỉ làm laptop hỏi ARP máy in ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L787-L797)). Ping đầu của lượt sau vì vậy vẫn đi qua router, nhận redirect thứ hai, và in `Redirect Host`. Router còn giới hạn tốc độ gửi redirect ([L118-L120](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L118-L120)), nên script nghỉ 0.5 s trước lượt đó. Route tới máy in trong cache của laptop khi đó có cờ `redirected` và hết hạn sau 300 s.

Mở `laptop.pcap` với filter `icmp && ip.addr == 192.168.1.200`, rồi thêm cột MAC đích bằng Apply as Column trên dòng `Destination` của Ethernet II. Hình dưới vẽ lại cửa sổ đó:

<p align="center">
  <img src="images/redirect_wireshark.svg" alt="Cửa sổ Wireshark mở laptop.pcap với filter icmp và ip.addr bằng 192.168.1.200, có thêm cột Hw dest addr. Frame 3 và 13 là echo request tới 192.168.1.200 nhưng MAC đích 02:00:00:00:00:01 của router, frame 4 và 14 là Redirect for host từ 192.168.1.1, tô nền tối. Frame 16 và 24 là echo request với MAC đích 02:00:00:00:02:00 của máy in. Khung chi tiết mở ICMP của frame 4: Type 5 Redirect, Code 1 Redirect for host, Gateway Address 192.168.1.200, rồi header IPv4 từ 192.168.1.10 tới 192.168.1.200 của packet vừa đi vòng">
</p>

IP đích của mọi echo request là `192.168.1.200`, nhưng frame 3 và 13 đi tới MAC `02:00:00:00:00:01` của router. Mỗi frame đó kéo theo một redirect, với `Gateway Address` là chính máy in. Redirect còn chép lại header IP của packet vừa đi vòng, để laptop biết redirect áp cho đích nào. Từ frame 16, echo request đi thẳng tới MAC `02:00:00:00:02:00` của máy in. Reply của máy in thì luôn đi thẳng, vì máy in có prefix đúng.

> Redirect chỉ có tác dụng khi máy nhận chúng. Kernel mặc định nhận redirect trên máy không chuyển tiếp packet ([devinet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/devinet.c#L72), [inetdevice.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/inetdevice.h#L124-L128)). Nhưng bật `ip_forward` thì kernel đặt `all.accept_redirects` về 0 ([devinet.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/devinet.c#L2366-L2371)), và nhiều hướng dẫn bảo mật cũng tắt redirect. Trên những máy đó, traffic với nửa kia của LAN đi vòng qua router mãi mãi.

## 4. Chọn route theo prefix dài nhất

### 4.1. Quy tắc

Khi nhiều route cùng chứa địa chỉ đích, kernel chọn route có prefix dài nhất. Thứ tự thêm route không quan trọng. Metric chỉ dùng để chọn giữa các route có cùng prefix. Default route `0.0.0.0/0` khớp với mọi địa chỉ, nên chỉ được chọn khi không còn route nào khác.

Linux tra bảng route bằng một LC-trie (level-compressed trie), cấu trúc của Nilsson và Karlsson ([fib_trie.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_trie.c#L15-L18), [L1445](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_trie.c#L1445)). Mỗi lần tra đi xuống theo các bit của địa chỉ đích, nên thời gian tra phụ thuộc vào độ sâu của cây chứ không tăng tuyến tính theo số route.

### 4.2. Subnet chồng nhau

Quy tắc prefix dài nhất gây bất ngờ khi hai mạng dùng chung một dải địa chỉ riêng. Lab dưới đây dựng một laptop ở nhà với ba interface. `wlan0` nối LAN ở nhà `192.168.1.0/24`, `docker0` là bridge mặc định của Docker `172.17.0.0/16`, và `tun0` là VPN công ty. VPN đẩy về cả ba dải mạng riêng của RFC 1918, vì công ty dùng cả ba. Script in, với mỗi đích, các route có prefix chứa nó và interface mà kernel chọn.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# A laptop at home: Wi-Fi LAN 192.168.1.0/24, the default Docker bridge
# 172.17.0.0/16, and a VPN that sends the private ranges of the company into
# tun0. Needs no root:
#   unshare --user --map-root-user --net --mount bash lpm.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
ip netns add pc
ip netns add far                              # holds the other end of each link
for d in wlan0:192.168.1.23/24 docker0:172.17.0.1/16 tun0:10.8.0.2/24; do
    ip link add ${d%:*} netns pc type veth peer name ${d%:*} netns far
    ip -n pc addr add ${d#*:} dev ${d%:*}
    ip -n pc link set ${d%:*} up
    ip -n far link set ${d%:*} up
done
ip -n pc route add default via 192.168.1.1
for net in 10.0.0.0/8 172.16.0.0/12 192.168.0.0/16; do ip -n pc route add $net via 10.8.0.1; done
lookup() {
    for dst in 10.20.5.5 172.17.5.5 192.168.1.50 192.168.7.7 8.8.8.8; do
        printf '%-13s %-52s -> %s\n' $dst "$(ip -n pc route show match $dst | awk '{ s = s (s ? " " : "") $1 } END { print s }')" \
            "$(ip -n pc route get $dst | awk 'NR == 1 { for (i = 1; i < NF; i++) if ($i == "dev") print $(i + 1) }')"
    done
}
echo "== destination, routes whose prefix contains it, interface chosen"
lookup
echo "== after two more routes into the VPN, one of them with a large metric"
ip -n pc route add 172.17.5.0/24 via 10.8.0.1
ip -n pc route add 192.168.1.50/32 via 10.8.0.1 metric 1000
lookup
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash lpm.sh
# -> == destination, routes whose prefix contains it, interface chosen
# -> 10.20.5.5     default 10.0.0.0/8                                   -> tun0
# -> 172.17.5.5    default 172.16.0.0/12 172.17.0.0/16                  -> docker0
# -> 192.168.1.50  default 192.168.0.0/16 192.168.1.0/24                -> wlan0
# -> 192.168.7.7   default 192.168.0.0/16                               -> tun0
# -> 8.8.8.8       default                                              -> wlan0
# -> == after two more routes into the VPN, one of them with a large metric
# -> 10.20.5.5     default 10.0.0.0/8                                   -> tun0
# -> 172.17.5.5    default 172.16.0.0/12 172.17.0.0/16 172.17.5.0/24    -> tun0
# -> 192.168.1.50  default 192.168.0.0/16 192.168.1.0/24 192.168.1.50   -> tun0
# -> 192.168.7.7   default 192.168.0.0/16                               -> tun0
# -> 8.8.8.8       default                                              -> wlan0
```

</details>

Ba điều rút ra:

- **Server công ty ở `172.17.5.5` không tới được khi VPN bật.** Route `172.17.0.0/16` của Docker dài hơn route `172.16.0.0/12` của VPN, nên packet đi vào bridge của Docker trên chính laptop.
- **Server công ty ở `192.168.1.50` cũng vậy.** LAN ở nhà `192.168.1.0/24` dài hơn `192.168.0.0/16` của VPN. Hai dải `192.168.0.0/24` và `192.168.1.0/24` rất phổ biến trên router gia đình, nên công ty nào dùng chúng sẽ gặp lỗi này với nhân viên làm việc ở nhà.
- **Prefix thắng metric.** Sau khi thêm hai route dài hơn vào VPN, cả hai đích đều đi `tun0`, kể cả route `/32` có metric 1000. Nhưng route `/32` đó làm laptop không tới được máy có cùng địa chỉ trong LAN ở nhà.

> Cách sửa bền là tránh để các dải chồng nhau ngay từ khi chọn địa chỉ. Docker cho đổi dải mặc định qua `bip` và `default-address-pools` trong `daemon.json`. Công ty nên tránh những dải mà router gia đình hay dùng.

## 5. Chia subnet

### 5.1. Chia theo nhu cầu

Chia một khối thành nhiều subnet có cỡ khác nhau gọi là VLSM (Variable Length Subnet Mask). Có hai quy tắc:

- **Mỗi subnet phải thẳng hàng.** Một khối /n bắt đầu ở bội của $2^{32-n}$. `10.20.1.0/23` không phải một subnet hợp lệ, vì /23 phải bắt đầu ở byte thứ ba chẵn. Linux từ chối route đó với lỗi `Invalid prefix for given prefix length` ([fib_trie.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_trie.c#L1203-L1206)).
- **Cấp khối lớn trước.** Cấp khối nhỏ trước dễ để lại khoảng trống lẻ, không đủ thẳng hàng cho khối lớn.

Ví dụ một văn phòng nhận `10.20.0.0/22`, tức 1024 địa chỉ, và cần bốn loại mạng:

<div align="center">

| Nhu cầu | Prefix | Dải | Địa chỉ dùng được |
|:---|:---|:---|---:|
| Máy văn phòng, 300 máy | /23 | `10.20.0.0` tới `10.20.1.255` | 510 |
| Camera, 100 máy | /25 | `10.20.2.0` tới `10.20.2.127` | 126 |
| Wi-Fi khách, 50 máy | /26 | `10.20.2.128` tới `10.20.2.191` | 62 |
| Link tới router A | /31 | `10.20.2.192` tới `10.20.2.193` | 2 |
| Link tới router B | /31 | `10.20.2.194` tới `10.20.2.195` | 2 |
| Còn trống | - | `10.20.2.196` tới `10.20.3.255` | - |

</div>

Phần còn trống gồm `10.20.3.0/24` và bốn khối nhỏ hơn, đủ cho một VLAN nữa cỡ /24. Mỗi subnet ở trên thường là một VLAN riêng ([vlan.md](../vlan/vlan.md)).

### 5.2. Gộp route

Hai khối liền nhau, cùng cỡ, và khối đầu thẳng hàng với cỡ gấp đôi thì gộp được thành một khối. `10.20.0.0/24` và `10.20.1.0/24` gộp thành `10.20.0.0/23`. `10.20.1.0/24` và `10.20.2.0/24` liền nhau nhưng không gộp được, vì `10.20.1.0` không phải điểm đầu của một /23.

Nhờ gộp route, router ở biên văn phòng chỉ cần báo ra ngoài một route `10.20.0.0/22`, dù bên trong có năm subnet. Đó là lý do nên chia subnet bên trong một khối cha thẳng hàng, như ví dụ ở mục 5.1.

## 6. Prefix đặc biệt

### 6.1. /31 và /32

Link điểm-điểm giữa hai router chỉ có hai đầu, nên không cần địa chỉ mạng hay broadcast. RFC 3021 cho dùng /31 trên những link này: cả hai địa chỉ đều gán được, và tốn một nửa so với /30. Linux không tạo route broadcast cho prefix /31 và /32 ([fib_frontend.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_frontend.c#L1147-L1151)).

Một /32 là một địa chỉ đơn lẻ, không có subnet nào đi kèm. Nó hợp với loopback của router, và với IP ảo chuyển qua lại giữa nhiều máy. Hai chỗ dễ vấp: `ip addr add` không ghi prefix thì nhận /32, và gateway nằm ngoài mọi route on-link thì không thêm được default route qua nó ([fib_semantics.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_semantics.c#L1186-L1196)).

Lab dưới đây thử ba trường hợp: một /31 trên link giữa router nhà mạng và router văn phòng, một máy ảo trên cloud nhận địa chỉ không có prefix, và địa chỉ broadcast của LAN văn phòng ở mục 6.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Three corner cases of IPv4 prefixes: a /31 on the link between the office
# router and the router of the ISP, a cloud VM whose address comes with no
# prefix, and the broadcast address of the office LAN 192.168.1.0/24. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash special.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in router isp vm gw sw laptop printer pc; do ip netns add $n; ip -n $n link set lo up; done
reply() { ip netns exec $1 ping -c 1 -W 2 $2 | grep '^64 bytes' || echo "no reply"; }

echo "== /31 between the router of the ISP and the office router"
ip link add eth0 netns isp type veth peer name eth0 netns router
ip -n isp addr add 203.0.113.0/31 dev eth0;    ip -n isp link set eth0 up
ip -n router addr add 203.0.113.1/31 dev eth0; ip -n router link set eth0 up
ip -n isp addr show dev eth0 | grep -o 'inet .*'
ip -n isp route show table local dev eth0 | sed 's/ *$//'
reply isp 203.0.113.1
reply router 203.0.113.0

echo "== a cloud VM gets 10.128.0.5 with no prefix, its gateway is 10.128.0.1"
ip link add eth0 netns vm type veth peer name eth0 netns gw
ip -n gw addr add 10.128.0.1/20 dev eth0; ip -n gw link set eth0 up
ip -n vm addr add 10.128.0.5 dev eth0;    ip -n vm link set eth0 up
ip -n vm addr show dev eth0 | grep -o 'inet .*'
ip -n vm route add default via 10.128.0.1 2>&1 || true
ip -n vm route add 10.128.0.1 dev eth0        # the gateway is on this link, whatever the prefix says
ip -n vm route add default via 10.128.0.1
ip -n vm route | sed 's/ *$//'
reply vm 10.128.0.1

echo "== broadcast address of 192.168.1.0/24, with a laptop, a printer and a pc on one switch"
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for h in laptop:10 printer:20 pc:30; do       # name:last byte of the IP address
    ip link add p${h%:*} netns sw type veth peer name eth0 netns ${h%:*}
    ip -n sw link set p${h%:*} master br0 up
    ip -n ${h%:*} addr add 192.168.1.${h#*:}/24 dev eth0
    ip -n ${h%:*} link set eth0 up
done
for s in sw laptop printer pc; do while ip -n $s link show | grep -q NO-CARRIER; do sleep 0.1; done; done
ip -n laptop route show table local dev eth0 | sed 's/ *$//'
for h in printer pc; do ip netns exec $h timeout 1 socat -u UDP-RECV:9000 STDOUT | sed "s/^/$h got: /" & done
sleep 0.2
ip netns exec laptop bash -c 'echo "no SO_BROADCAST" > /dev/udp/192.168.1.255/9000' 2>&1 || true
echo "with SO_BROADCAST" | ip netns exec laptop socat -u STDIN UDP-DATAGRAM:192.168.1.255:9000,broadcast
wait
ip netns exec laptop ping -c 2 -i 0.2 -b 192.168.1.255 2>&1 | grep -o '[0-9]* received.*\|^64 bytes.*'
for h in printer pc; do ip netns exec $h sysctl -qw net.ipv4.icmp_echo_ignore_broadcasts=0; done
ip netns exec laptop ping -c 2 -i 0.2 -b 192.168.1.255 2>&1 | grep -o '[0-9]* received.*\|^64 bytes.*'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash special.sh
# -> == /31 between the router of the ISP and the office router
# -> inet 203.0.113.0/31 scope global eth0
# -> local 203.0.113.0 proto kernel scope host src 203.0.113.0
# -> 64 bytes from 203.0.113.1: icmp_seq=1 ttl=64 time=0.041 ms
# -> 64 bytes from 203.0.113.0: icmp_seq=1 ttl=64 time=0.014 ms
# -> == a cloud VM gets 10.128.0.5 with no prefix, its gateway is 10.128.0.1
# -> inet 10.128.0.5/32 scope global eth0
# -> Error: Nexthop has invalid gateway.
# -> default via 10.128.0.1 dev eth0
# -> 10.128.0.1 dev eth0 scope link
# -> 64 bytes from 10.128.0.1: icmp_seq=1 ttl=64 time=0.045 ms
# -> == broadcast address of 192.168.1.0/24, with a laptop, a printer and a pc on one switch
# -> local 192.168.1.10 proto kernel scope host src 192.168.1.10
# -> broadcast 192.168.1.255 proto kernel scope link src 192.168.1.10
# -> bash: connect: Permission denied
# -> bash: line 1: /dev/udp/192.168.1.255/9000: Permission denied
# -> pc got: with SO_BROADCAST
# -> printer got: with SO_BROADCAST
# -> 0 received, 100% packet loss, time 204ms
# -> 64 bytes from 192.168.1.30: icmp_seq=1 ttl=64 time=0.082 ms
# -> 64 bytes from 192.168.1.20: icmp_seq=1 ttl=64 time=0.083 ms
# -> 64 bytes from 192.168.1.30: icmp_seq=2 ttl=64 time=0.065 ms
# -> 2 received, +1 duplicates, 0% packet loss, time 203ms
```

</details>

Phần đầu của output cho thấy:

- **/31 chạy như mọi subnet khác.** `203.0.113.0` vốn là địa chỉ mạng trong một /24, ở đây là địa chỉ của router nhà mạng, và ping chạy cả hai chiều. Địa chỉ không có `brd`, và bảng `local` không có route broadcast.
- **Thiếu prefix thì không có subnet.** `ip addr add 10.128.0.5 dev eth0` cho ra `10.128.0.5/32`, và bảng route trống. Thêm default route qua `10.128.0.1` bị từ chối với `Nexthop has invalid gateway`, vì kernel không biết gateway nằm trên link nào. Google Cloud cấp địa chỉ cho máy ảo đúng theo kiểu này: một địa chỉ /32, cộng một route riêng tới gateway.
- **Route on-link tới gateway là đủ.** Sau `ip route add 10.128.0.1 dev eth0`, default route thêm được và ping tới gateway chạy. Prefix chỉ là cách nhanh để khai báo một dải on-link, và một route `scope link` làm được đúng việc đó.

### 6.2. Địa chỉ broadcast

Packet gửi tới địa chỉ broadcast của subnet, như `192.168.1.255`, đi trong frame tới `ff:ff:ff:ff:ff:ff` và tới mọi máy trên LAN. Phần cuối của lab ở mục 6.1 thử điều đó với laptop, máy in và một máy pc trên một switch:

- **Phải xin quyền broadcast.** Socket UDP không đặt `SO_BROADCAST` thì `connect()` tới địa chỉ broadcast trả `EACCES` ([datagram.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L59-L62)). Bash in lỗi đó thành `Permission denied`. Có `SO_BROADCAST`, một datagram tới cả máy in và pc.
- **Linux không trả lời ping broadcast.** `ping -b 192.168.1.255` không nhận reply nào, vì `icmp_echo_ignore_broadcasts` mặc định bằng 1 ([icmp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L1252-L1263)). Tắt nó trên máy in và pc thì mỗi ping nhận hai reply, và ping báo `+1 duplicates`.

Router không chuyển packet tới broadcast của một subnet ở xa (directed broadcast). Linux chỉ làm vậy khi bật `bc_forwarding` ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2312-L2319)). Mặc định này có từ RFC 2644 (1999), sau các vụ tấn công Smurf. Kẻ tấn công gửi ping tới broadcast của một subnet lớn, với địa chỉ nguồn giả là địa chỉ của nạn nhân. Mọi máy trong subnet trả lời, và hàng trăm reply dồn về nạn nhân.

> Tìm các máy trong LAN bằng `ping -b` không thấy máy Linux nào, vì chúng không trả lời ping broadcast. Dùng `ip neigh` để xem những máy đã nói chuyện gần đây, hay quét từng địa chỉ trong subnet.

## 7. Subnet trong IPv6

IPv6 giữ ý tưởng prefix và longest prefix match, nhưng đổi gần hết các con số:

<div align="center">

| Khía cạnh | IPv4 | IPv6 |
|:---|:---|:---|
| Prefix của một LAN | Tùy số máy, thường /24 | Luôn /64: 64 bit sau là interface ID (RFC 4291). SLAAC cần đúng /64 (RFC 7421) |
| Khối cấp cho một site | Thường vài địa chỉ public, bên trong dùng dải riêng qua NAT | /48 hoặc /56, tức 65 536 hoặc 256 subnet /64 (RFC 6177) |
| Broadcast | Có, địa chỉ cuối của subnet | Không có. Dùng multicast `ff02::1` |
| Tìm MAC của máy bên cạnh | ARP, request broadcast tới mọi máy | NDP (RFC 4861), request tới multicast solicited-node `ff02::1:ffXX:XXXX`, chỉ máy có 24 bit cuối trùng mới nhận |
| Địa chỉ link-local | `169.254.0.0/16`, chỉ khi không có DHCP | `fe80::/64`, luôn có trên mọi interface |
| Link điểm-điểm | /31 | /127 (RFC 6164) |
| Tiết kiệm địa chỉ | Rất quan trọng | Không cần: một /64 có $2^{64}$ địa chỉ |

</div>

> Đừng mang thói quen tiết kiệm địa chỉ của IPv4 sang IPv6. Một LAN nhận một /64 dù chỉ có hai máy. Chia nhỏ hơn /64 làm SLAAC ngừng chạy, và nhiều thiết bị không nhận được địa chỉ.

## 8. Sai lầm thường gặp

1. **Prefix quá ngắn.** Internet vẫn chạy nhưng các subnet bên cạnh không tới được, mỗi lần thử chờ 3 s rồi báo `Destination Host Unreachable` (mục 3.2).
2. **Prefix quá dài.** Traffic tới nửa kia của LAN vòng qua router, đường đi và về khác nhau, và firewall có trạng thái chặn nhầm (mục 3.2).
3. **Dựa vào proxy ARP để chữa prefix sai.** Lỗi được che đi, mỗi máy ở xa tốn một dòng ARP, và lần đầu chờ tới 0.8 s (mục 3.2).
4. **`ip addr add` không ghi prefix.** Địa chỉ thành /32, không có route subnet, và mọi máy bên cạnh đều không tới được (mục 6.1).
5. **Chọn dải riêng trùng với dải ở nơi khác.** Docker, LAN gia đình và VPN cùng dùng RFC 1918, và route dài hơn luôn thắng (mục 4.2).
6. **Nghĩ metric quyết định route.** Metric chỉ chọn giữa các route cùng prefix (mục 4.2).
7. **Viết subnet không thẳng hàng**, như `10.20.1.0/23`. Khối /23 chứa `10.20.1.0` thật ra là `10.20.0.0/23`, và kernel từ chối route viết sai như vậy (mục 5.1).
8. **Chia nhỏ hơn /64 trong IPv6.** SLAAC ngừng chạy (mục 7).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Số địa chỉ dùng được của /n | $2^{32-n} - 2$, riêng /31 là 2 và /32 là 1 |
| Cỡ khối từ netmask | 256 trừ byte cuối khác 255, ví dụ /26 là 64 |
| Mạng riêng | `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16` |
| Link-local, CGNAT, tài liệu | `169.254.0.0/16`, `100.64.0.0/10`, `192.0.2.0/24` |
| Xem route của một đích | `ip route get <dst>` |
| Xem mọi route chứa một đích | `ip route show match <dst>` |
| Xem route local và broadcast | `ip route show table local` |
| Gateway nằm ngoài prefix | `ip route add <gw> dev eth0`, rồi `ip route add default via <gw>` |
| Prefix sai quá ngắn | Subnet bên cạnh báo `Destination Host Unreachable` sau 3 s |
| Prefix sai quá dài | Router gửi ICMP redirect, route cache có `redirected` |
| Gửi broadcast từ ứng dụng | Đặt `SO_BROADCAST`, nếu không sẽ nhận `EACCES` |
| Prefix của một LAN IPv6 | /64 |

</div>

- Cùng prefix thì gửi thẳng, khác prefix thì gửi cho gateway. Prefix dài nhất thắng, metric chỉ phân xử khi prefix bằng nhau.
- Một VLAN, một subnet. Chia trong một khối cha thẳng hàng để gộp được route.

## 10. Nguồn tham khảo

- J. Postel, RFC 791, *Internet Protocol*, mục 2.3 (lớp địa chỉ). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc791)
- J. Mogul, J. Postel, RFC 950, *Internet Standard Subnetting Procedure*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc950)
- R. Braden, RFC 1122, *Requirements for Internet Hosts*, mục 3.3.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1122)
- V. Fuller, T. Li, RFC 4632, *Classless Inter-domain Routing (CIDR)*, thay cho RFC 1519. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4632)
- Y. Rekhter và cộng sự, RFC 1918, *Address Allocation for Private Internets*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1918)
- S. Carl-Mitchell, J. Quarterman, RFC 1027, *Using ARP to Implement Transparent Subnet Gateways* (proxy ARP). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1027)
- D. Senie, RFC 2644, *Changing the Default for Directed Broadcasts in Routers*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2644)
- A. Retana và cộng sự, RFC 3021, *Using 31-Bit Prefixes on IPv4 Point-to-Point Links*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3021)
- RFC 3927 (link-local), RFC 5737 (khối cho tài liệu), RFC 6598 (CGNAT), RFC 6890 (registry các khối đặc biệt). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6890)
- IANA, *IPv4 Special-Purpose Address Registry*. [iana.org](https://www.iana.org/assignments/iana-ipv4-special-registry/iana-ipv4-special-registry.xhtml)
- R. Hinden, S. Deering, RFC 4291, *IP Version 6 Addressing Architecture*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4291)
- RFC 4861 (Neighbor Discovery), RFC 4862 (SLAAC), RFC 6164 (/127), RFC 6177 (cấp địa chỉ cho site), RFC 7421 (ranh giới /64). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7421)
- S. Nilsson, G. Karlsson, "IP-address lookup using LC-tries", IEEE Journal on Selected Areas in Communications 17(6), 1999. [doi](https://doi.org/10.1109/49.772439)
- Linux v6.8: [`net/ipv4/fib_frontend.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_frontend.c#L1109), [`net/ipv4/fib_trie.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_trie.c#L1445), [`net/ipv4/fib_semantics.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_semantics.c#L1120), [`net/ipv4/route.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L738), [`net/ipv4/arp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/arp.c#L473), [`net/ipv4/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/datagram.c#L59), [`net/ipv4/icmp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/icmp.c#L1252), [`net/ipv4/devinet.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/devinet.c#L2366).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`accept_redirects`, `proxy_arp`, `proxy_delay`, `icmp_echo_ignore_broadcasts`, `bc_forwarding`).
- Wireshark, [User's Guide](https://www.wireshark.org/docs/wsug_html_chunked/) và [Display Filter Reference: ICMP](https://www.wireshark.org/docs/dfref/i/icmp.html).
- Man page [ip-address(8)](https://man7.org/linux/man-pages/man8/ip-address.8.html), [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html), [socat(1)](https://man7.org/linux/man-pages/man1/socat.1.html).
