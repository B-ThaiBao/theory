# Router (bộ định tuyến)

> Đọc sau [lan.md](../lan/lan.md) và [subnet.md](../lan/subnet/subnet.md). Note này nói về router, thiết bị nối các LAN với nhau: nó nhận packet thế nào, chọn đường ra sao, sửa gì trong packet, và khi nào nó bỏ packet. Lab ở [osi.md](../model/osi/osi.md) mục 4.1 đã đo những byte mà router sửa: MAC nguồn và MAC đích, TTL, checksum.
>
> Điều đáng ngạc nhiên nhất: router bỏ packet mà thường không báo ai. Trong lab ở mục 4, một máy Linux tắt `ip_forward` bỏ mọi packet cần chuyển tiếp, và `rp_filter` ở chế độ strict bỏ ping tới một máy có hai đường mạng. Không có ICMP nào trong cả hai trường hợp, chỉ có một bộ đếm tăng lên. Ngược lại, một vòng lặp route giữa hai router tự hết sau 63 lần chuyển nhờ TTL (mục 2.3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, iproute2 5.15 và iputils 20211215. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Router nối các LAN với nhau. Nó nhận frame gửi tới MAC của chính nó, tra bảng route theo IP đích, trừ TTL đi 1, rồi gửi packet trong một frame mới tới máy kế tiếp. Router không chuyển broadcast, nên mỗi interface của nó là một LAN riêng.

- **Là gì**: relay tầng 3 ([osi.md](../model/osi/osi.md) mục 2.2). Mỗi interface của router thuộc một subnet, và router là gateway của subnet đó.
- **Để làm gì**: để packet đi được giữa các LAN, từ LAN văn phòng ra Internet hay giữa các VLAN. Mỗi router chỉ chọn chặng kế tiếp. Cả đường đi là chuỗi lựa chọn của từng router.
- **Vì sao packet có TTL**: bảng route của các router có thể sai và tạo thành vòng. TTL giới hạn số chặng một packet được đi, nên vòng lặp route chỉ giữ mỗi packet trong một khoảng ngắn, khác với vòng lặp giữa các switch ([stp.md](../lan/stp/stp.md) mục 2).

## 2. Chuyển tiếp một packet

### 2.1. Các bước

Với mỗi packet không gửi cho chính nó, router làm các bước dưới đây ([ip_forward.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L83-L180)). Mỗi bước có một cách hỏng riêng, và hầu hết đều báo lại cho máy gửi bằng ICMP:

<div align="center">

| Bước | Router làm gì | Hỏng thì |
|:---|:---|:---|
| Nhận | Frame phải gửi tới MAC của router. Router bỏ header Ethernet | Không phải việc của router |
| Tra route | Tìm route có prefix dài nhất chứa IP đích ([subnet.md](../lan/subnet/subnet.md) mục 4) | Không có route: ICMP network unreachable |
| Trừ TTL | Trừ 1 rồi sửa checksum. Nhận packet có TTL bằng 1 thì bỏ nó | ICMP time exceeded (mục 2.2) |
| So với MTU | Packet lớn hơn MTU của interface ra thì cắt hoặc bỏ | Có cờ DF: ICMP fragmentation needed ([packet.md](../packet/packet.md) mục 6.1) |
| Tìm MAC kế tiếp | ARP hỏi MAC của next hop, hay của chính đích nếu đích nằm trên link ra ([arp.md](../lan/arp/arp.md)) | Không ai trả lời: ICMP host unreachable |
| Gửi | Gửi packet trong frame mới, với MAC nguồn là MAC của router | - |

</div>

Hình dưới vẽ một packet đi qua `r1` trong lab ở mục 2.2. Header Ethernet được thay hoàn toàn, TTL giảm 1, còn hai địa chỉ IP giữ nguyên.

<p align="center">
  <img src="images/router.svg" alt="Frame từ c tới r1 mang MAC đích của r1, IP 10.0.1.2 tới 10.0.4.2, TTL 64. r1 tra route default via 10.0.2.2, trừ TTL, hỏi ARP MAC của r2, rồi gửi frame mới với MAC nguồn của r1, MAC đích của r2, cùng hai địa chỉ IP, TTL 63">
</p>

### 2.2. TTL và traceroute

Router nhận một packet có TTL bằng 1 thì không chuyển tiếp nó. Router bỏ packet và gửi về nguồn ICMP time exceeded, type 11 code 0, mang địa chỉ của chính router (RFC 1812 mục 5.3.1, [ip_forward.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L118-L119), [L173-L176](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L173-L176)). Traceroute dựa vào chính điều đó: gửi packet với TTL 1, 2, 3 và ghi lại router nào trả lời.

Script dưới đây nối `c` tới `s` qua ba router `r1`, `r2`, `r3`. `c` gửi ping với TTL từ 1 tới 4, rồi chạy `tracepath`. Phần cuối của script dùng ở mục 2.3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# c --- r1 --- r2 --- r3 --- s. First c sends pings with a small TTL and runs
# tracepath, then r2 points its default route back at r1. Needs no root:
#   unshare --user --map-root-user --net --mount bash hops.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r1 r2 r3 s; do ip netns add $n; ip -n $n link set lo up; done
link() {                                      # link <ns> <dev> <address> <ns> <dev> <address>
    ip link add $2 netns $1 type veth peer name $5 netns $4
    ip -n $1 addr add $3 dev $2; ip -n $1 link set $2 up
    ip -n $4 addr add $6 dev $5; ip -n $4 link set $5 up
}
link c eth0 10.0.1.2/24  r1 eth1 10.0.1.1/24
link r1 eth2 10.0.2.1/24 r2 eth1 10.0.2.2/24
link r2 eth2 10.0.3.1/24 r3 eth1 10.0.3.2/24
link r3 eth2 10.0.4.1/24 s eth0 10.0.4.2/24
ip -n c route add default via 10.0.1.1
ip -n r1 route add default via 10.0.2.2
ip -n r2 route add 10.0.1.0/24 via 10.0.2.1
ip -n r2 route add default via 10.0.3.2
ip -n r3 route add default via 10.0.3.1
ip -n s route add default via 10.0.4.1
for n in c s; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
for n in r1 r2 r3; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
sleep 1.5                                     # carrier changes reach the stack up to 1 s late
count() { ip netns exec $1 nstat -az $2 | awk 'NR > 1 { print $2 }'; }

echo "== ping from c to s with TTL 1 to 4"
for ttl in 1 2 3 4; do
    echo "   TTL $ttl: $(ip netns exec c ping -c 1 -W 1 -t $ttl 10.0.4.2 | grep -o 'From .*\|[0-9]* bytes from.*')"
done
echo "== tracepath from c to s"
ip netns exec c tracepath -n 10.0.4.2 | sed 's/ *$//'
echo "== r2 sends everything it has no route for back to r1"
ip -n r2 route replace default via 10.0.2.1
f1=$(count r1 IpForwDatagrams); f2=$(count r2 IpForwDatagrams)
ip netns exec c ping -c 1 -W 2 198.51.100.7 | grep -o 'From .*' || true
echo "   one echo request: r1 forwarded $(( $(count r1 IpForwDatagrams) - f1 )) packets, r2 forwarded $(( $(count r2 IpForwDatagrams) - f2 ))"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash hops.sh
# -> == ping from c to s with TTL 1 to 4
# ->    TTL 1: From 10.0.1.1 icmp_seq=1 Time to live exceeded
# ->    TTL 2: From 10.0.2.2 icmp_seq=1 Time to live exceeded
# ->    TTL 3: From 10.0.3.2 icmp_seq=1 Time to live exceeded
# ->    TTL 4: 64 bytes from 10.0.4.2: icmp_seq=1 ttl=61 time=0.054 ms
# -> == tracepath from c to s
# ->  1?: [LOCALHOST]                      pmtu 1500
# ->  1:  10.0.1.1                                              0.037ms
# ->  1:  10.0.1.1                                              0.011ms
# ->  2:  10.0.2.2                                              0.018ms
# ->  3:  10.0.3.2                                              0.018ms
# ->  4:  10.0.4.2                                              0.025ms reached
# ->      Resume: pmtu 1500 hops 4 back 4
# -> == r2 sends everything it has no route for back to r1
# -> From 10.0.2.2 icmp_seq=1 Time to live exceeded
# ->    one echo request: r1 forwarded 33 packets, r2 forwarded 31
```

</details>

Phần đầu của output cho thấy:

- **Mỗi TTL dừng ở một router.** TTL 1 hết ở `r1`, TTL 2 ở `r2`, TTL 3 ở `r3`. Mỗi router trả lời bằng địa chỉ của interface hướng về `c`: `10.0.1.1`, `10.0.2.2`, `10.0.3.2`.
- **TTL 4 tới được `s`.** Reply của `s` tới `c` với `ttl=61`: nó bắt đầu từ 64 và đi qua ba router.
- **`tracepath` làm đúng việc đó một cách tự động**, và in thêm path MTU của đường đi ([packet.md](../packet/packet.md) mục 6).

### 2.3. Vòng lặp route

Phần cuối của script cho default route của `r2` trỏ ngược về `r1`, trong khi default route của `r1` vẫn trỏ tới `r2`. Một packet tới địa chỉ mà cả hai không có route riêng, như `198.51.100.7`, sẽ đi qua lại giữa hai router:

- **Packet chết sau 63 lần chuyển.** `c` gửi với TTL 64. `r1` chuyển 32 lần, `r2` chuyển 31 lần, rồi `r2` nhận packet có TTL 1, bỏ nó và gửi time exceeded. `r1` chuyển ICMP đó về `c`, nên bộ đếm của `r1` ghi 33.
- **Máy gửi biết có chuyện.** Ping in `Time to live exceeded` từ `10.0.2.2`, chứ không treo tới timeout.

Ethernet không có TTL, nên vòng lặp ở tầng 2 giữ frame mãi mãi ([stp.md](../lan/stp/stp.md) mục 2). Vòng lặp route vẫn có hại: mỗi packet tốn tới 63 lần chuyển trên cùng một link, và traffic lớn làm link đó đầy. Nhưng mỗi packet đều có hạn.

## 3. Bảng route

Mỗi máy có IP đều có bảng route, không riêng router. Linux xem bằng `ip route`. Route đến từ bốn nguồn:

<div align="center">

| Nguồn | Ví dụ trong `ip route` | Ai tạo |
|:---|:---|:---|
| Subnet của interface | `10.0.1.0/24 dev eth1 proto kernel scope link src 10.0.1.1` | Kernel, khi gán địa chỉ ([subnet.md](../lan/subnet/subnet.md) mục 3.1) |
| Route tĩnh | `default via 10.0.2.2 dev eth2` | Quản trị, bằng `ip route add` |
| DHCP | `default via 192.168.1.1 dev wlan0 proto dhcp metric 600` | DHCP client |
| Giao thức định tuyến | Route có `proto` là `ospf` hay `bgp` | Daemon chạy OSPF trong một tổ chức, BGP giữa các mạng trên Internet |

</div>

Route có prefix dài nhất chứa đích sẽ thắng ([subnet.md](../lan/subnet/subnet.md) mục 4). Default route `0.0.0.0/0` là lựa chọn cuối cùng. Ngoài route chuyển packet tới next hop, Linux còn có route chỉ để bỏ packet:

<div align="center">

| Loại route | Packet khớp route | Máy gửi thấy |
|:---|:---|:---|
| `blackhole` | Bị bỏ im lặng | Chờ tới timeout: `connect()` mất 7.2 s trong lab ở [osi.md](../model/osi/osi.md) mục 5.1, và 133 s với số lần gửi lại SYN mặc định |
| `unreachable` | Bị bỏ, kèm ICMP host unreachable | Lỗi `EHOSTUNREACH` sau một RTT, 2.1 ms trong cùng lab |
| `prohibit` | Bị bỏ, kèm ICMP communication administratively prohibited | Lỗi sau một RTT, như `unreachable` |

</div>

> Một máy có thể có nhiều bảng route, chọn theo địa chỉ nguồn hay theo mark của packet (`ip rule`). Đó là policy routing, dùng khi một máy có hai đường ra Internet. Mục 4.2 cho thấy vì sao máy có hai đường mạng dễ gặp chuyện.

## 4. Linux làm router

### 4.1. Bật chuyển tiếp

Linux mặc định không chuyển tiếp packet: `ip_forward` bằng 0 ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L10-L18)). Một packet tới MAC của máy nhưng có IP đích là máy khác bị bỏ, không có ICMP nào. Kernel chỉ tăng bộ đếm `IpInAddrErrors` ([route.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2329-L2332), [L966-L979](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L966-L979)). Bật `ip_forward` còn đổi vài mặc định khác sang kiểu router, ví dụ thôi nhận ICMP redirect ([subnet.md](../lan/subnet/subnet.md) mục 3.2).

Script dưới đây nối `c` tới `s` qua router `r`, và `s` có thêm một link thứ hai tới `r`. Phần đầu thử `ip_forward` của `r`. Phần sau dùng ở mục 4.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# c --- r --- s, and s has a second link to r. First r has forwarding off, then
# c pings the address of the second link while s tries three rp_filter modes.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash forward.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
link() {                                      # link <ns> <dev> <address> <ns> <dev> <address>
    ip link add $2 netns $1 type veth peer name $5 netns $4
    ip -n $1 addr add $3 dev $2; ip -n $1 link set $2 up
    ip -n $4 addr add $6 dev $5; ip -n $4 link set $5 up
}
link c eth0 10.0.1.2/24 r eth1 10.0.1.1/24
link r eth2 10.0.2.1/24 s eth0 10.0.2.2/24
link r eth3 10.0.3.1/24 s eth1 10.0.3.2/24
ip -n c route add default via 10.0.1.1
ip -n s route add default via 10.0.2.1        # the way back to c is eth0
for n in c s; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec r sysctl -qw net.ipv4.conf.all.rp_filter=0
sleep 1.5                                     # carrier changes reach the stack up to 1 s late
count() { ip netns exec $1 nstat -az $2 | awk 'NR > 1 { print $2 }'; }
ping2() { ip netns exec c ping -c 2 -i 0.2 -W 1 $1 2>&1 | grep -o 'From .*\|[0-9]* received' | tr '\n' ' '; }

for fwd in 0 1; do
    ip netns exec r sysctl -qw net.ipv4.ip_forward=$fwd
    e0=$(count r IpInAddrErrors)
    echo "== ip_forward $fwd on r: c pings 10.0.2.2: $(ping2 10.0.2.2)| r IpInAddrErrors +$(( $(count r IpInAddrErrors) - e0 ))"
done
echo "== s routes 10.0.1.2 via $(ip -n s route get 10.0.1.2 | grep -o 'dev [a-z0-9]*'), c pings 10.0.3.2 on eth1 of s"
for mode in 0 1 2; do
    ip netns exec s sysctl -qw net.ipv4.conf.all.rp_filter=0 net.ipv4.conf.eth1.rp_filter=$mode
    d0=$(count s TcpExtIPReversePathFilter)
    echo "   rp_filter $mode on eth1: $(ping2 10.0.3.2)| s IPReversePathFilter +$(( $(count s TcpExtIPReversePathFilter) - d0 ))"
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash forward.sh
# -> == ip_forward 0 on r: c pings 10.0.2.2: 0 received | r IpInAddrErrors +2
# -> == ip_forward 1 on r: c pings 10.0.2.2: 2 received | r IpInAddrErrors +0
# -> == s routes 10.0.1.2 via dev eth0, c pings 10.0.3.2 on eth1 of s
# ->    rp_filter 0 on eth1: 2 received | s IPReversePathFilter +0
# ->    rp_filter 1 on eth1: 0 received | s IPReversePathFilter +2
# ->    rp_filter 2 on eth1: 2 received | s IPReversePathFilter +0
```

</details>

Với `ip_forward` bằng 0, cả hai ping đều mất, ping không in lỗi nào, và `IpInAddrErrors` của `r` tăng đúng 2. Bật lên thì cả hai có reply. Từ phía `c`, router tắt chuyển tiếp trông giống hệt một đường truyền chết.

### 4.2. Lọc theo đường về (rp_filter)

Reverse path filtering kiểm địa chỉ nguồn của mỗi packet đi vào. Ở chế độ strict, packet chỉ được nhận nếu route tốt nhất về địa chỉ nguồn đi ra đúng interface mà packet vừa vào (RFC 3704 mục 2.2). Ở chế độ loose, chỉ cần có một route nào đó về địa chỉ nguồn (mục 2.4). Mục đích là bỏ packet mang địa chỉ nguồn giả.

Linux bật việc này bằng `rp_filter`: 0 là tắt, 1 là strict, 2 là loose, và giá trị lớn hơn giữa `all` và interface được dùng ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L1717-L1736), [fib_frontend.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_frontend.c#L344-L418)). Mặc định của kernel là 0, nhưng systemd đặt 2 cho mọi interface ([50-default.conf](https://github.com/systemd/systemd/blob/v249/sysctl.d/50-default.conf#L25-L26)), và Ubuntu cũng vậy.

Phần sau của lab dựng đúng trường hợp hay gặp: một máy có hai đường mạng. `c` ping địa chỉ `10.0.3.2` trên `eth1` của `s`, trong khi route của `s` về `c` đi qua `eth0`:

<div align="center">

| `rp_filter` trên `eth1` của `s` | Ping có reply | `IPReversePathFilter` của `s` |
|:---|---:|---:|
| 0, tắt | 2 trên 2 | 0 |
| 1, strict | 0 trên 2 | 2 |
| 2, loose | 2 trên 2 | 0 |

</div>

Ở chế độ strict, `eth1` không phải đường tốt nhất về `10.0.1.2`, nên `s` bỏ cả hai echo request. Một lần nữa, không có ICMP nào, chỉ có bộ đếm tăng ([ip_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L427-L431)). Ở chế độ loose, `s` nhận echo request và trả lời qua `eth0`: đường đi và đường về khác nhau, và một firewall có trạng thái đặt trên một trong hai đường chỉ thấy một nửa kết nối.

> Máy có hai đường mạng, VPN và policy routing là ba chỗ `rp_filter` strict hay bỏ nhầm packet. Khi traffic biến mất không lý do trên những máy đó, xem `nstat -az TcpExtIPReversePathFilter` trước tiên.

## 5. Router gia đình, switch tầng 3 và NAT

Chiếc "router" ở nhà là nhiều thiết bị trong một hộp:

<div align="center">

| Chức năng | Làm gì | Đọc thêm |
|:---|:---|:---|
| Router | Chuyển packet giữa LAN ở nhà và mạng của nhà mạng | Note này |
| NAT | Đổi địa chỉ riêng của LAN thành một địa chỉ public | [nat.md](../nat/nat.md) |
| Switch | Vài port LAN | [switch.md](../lan/switch/switch.md) |
| Access point | Đưa máy Wi-Fi vào cùng LAN | [lan.md](../lan/lan.md) mục 5 |
| DHCP server | Cấp địa chỉ, prefix và gateway cho máy trong LAN | - |
| DNS forwarder | Nhận câu hỏi DNS của LAN và hỏi tiếp ra ngoài ([dns.md](../../application/dns/dns.md) mục 4) | - |

</div>

Switch tầng 3 là router làm bằng phần cứng của switch: nó route giữa các VLAN ngay trong switch ([vlan.md](../lan/vlan/vlan.md) mục 4). NAT có cơ chế riêng, gồm bảng conntrack và việc sửa port, viết ở [nat.md](../nat/nat.md).

## 6. Sai lầm thường gặp

1. **Quên bật `ip_forward`.** Packet bị bỏ im lặng, không có ICMP, và từ phía máy gửi trông như đường truyền chết (mục 4.1).
2. **Để `rp_filter` strict trên máy có hai đường mạng.** Packet đi vào qua đường không phải đường về tốt nhất bị bỏ im lặng (mục 4.2).
3. **Chặn ICMP time exceeded trên firewall.** Traceroute không còn thấy router đó, và vòng lặp route trông như timeout (mục 2.2, 2.3).
4. **Nghĩ router chuyển broadcast.** DHCP request là broadcast, nên DHCP server ở subnet khác chỉ nhận được nó nhờ DHCP relay trên router (RFC 1542).
5. **Cho default route của hai router trỏ vào nhau.** Mỗi packet không có route riêng chạy qua lại 63 lần trước khi chết (mục 2.3).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Bật chuyển tiếp | `sysctl -w net.ipv4.ip_forward=1` |
| Xem bảng route, route của một đích | `ip route`, `ip route get <dst>` |
| Thêm route tĩnh | `ip route add 10.20.0.0/22 via 10.0.2.2` |
| Route chỉ để bỏ packet | `ip route add <prefix> blackhole`, `unreachable`, `prohibit` |
| Dò đường đi | `tracepath -n <dst>`, `ping -t <ttl> <dst>` |
| TTL mặc định của Linux | 64 (`ip_default_ttl`) |
| Bộ đếm cần xem khi packet biến mất | `nstat -az IpForwDatagrams IpInAddrErrors TcpExtIPReversePathFilter` |
| `rp_filter` | 0 tắt, 1 strict, 2 loose. Dùng giá trị lớn hơn giữa `all` và interface |

</div>

- Router giữ địa chỉ IP, thay header Ethernet, trừ TTL.
- `ip_forward` tắt và `rp_filter` strict đều bỏ packet im lặng. Hãy xem bộ đếm.

## 8. Nguồn tham khảo

- F. Baker, RFC 1812, *Requirements for IP Version 4 Routers*, mục 5.3.1 (TTL). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1812)
- J. Postel, RFC 792, *Internet Control Message Protocol* (time exceeded, destination unreachable). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc792)
- F. Baker, P. Savola, RFC 3704, *Ingress Filtering for Multihomed Networks*, mục 2.2 và 2.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3704)
- W. Wimer, RFC 1542, *Clarifications and Extensions for the Bootstrap Protocol* (relay agent). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1542)
- Linux v6.8: [`net/ipv4/ip_forward.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_forward.c#L83), [`net/ipv4/route.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/route.c#L2329), [`net/ipv4/fib_frontend.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/fib_frontend.c#L344), [`net/ipv4/ip_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L427).
- systemd v249, [`sysctl.d/50-default.conf`](https://github.com/systemd/systemd/blob/v249/sysctl.d/50-default.conf#L25-L26).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`ip_forward`, `ip_default_ttl`, `rp_filter`).
- Man page [ip-route(8)](https://man7.org/linux/man-pages/man8/ip-route.8.html), [ip-rule(8)](https://man7.org/linux/man-pages/man8/ip-rule.8.html), [tracepath(8)](https://man7.org/linux/man-pages/man8/tracepath.8.html), [nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html).
