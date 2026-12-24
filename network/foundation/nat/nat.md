# NAT (Network Address Translation)

> Đọc sau [router.md](../router/router.md) và [subnet.md](../lan/subnet/subnet.md) mục 2.3, nơi có các dải địa chỉ riêng. Note này nói về NAT: router sửa địa chỉ và port của packet đi qua nó, nhớ từng luồng trong bảng conntrack, và những gì hỏng vì việc sửa đó. Lab ở [osi.md](../model/osi/osi.md) mục 4.1 đã đo những byte mà NAT sửa trong một kết nối TCP.
>
> Điều đáng ngạc nhiên nhất: NAT quên một luồng UDP chỉ sau 30 s im lặng. Trong lab ở mục 4, server gửi lại sau 25 s thì tới máy trong LAN, sau 35 s thì mất, dù RFC 4787 yêu cầu ít nhất 2 phút. Còn một server trong LAN đã mở port ra Internet lại không vào được từ chính LAN qua địa chỉ public (mục 5.2).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iptables 1.8.7 và socat 1.7.4. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> NAT sửa địa chỉ IP, và thường cả port, của packet đi qua router. SNAT cho nhiều máy trong LAN dùng chung một địa chỉ public khi đi ra Internet. DNAT đưa packet từ ngoài vào một máy trong LAN. Router nhớ mỗi luồng trong bảng conntrack để sửa ngược packet trả lời. Packet từ ngoài không khớp luồng nào thì router không biết đưa cho ai.

- **Là gì**: một chức năng của router, chuẩn hóa ở RFC 3022. Trên Linux, NAT là một phần của netfilter, cấu hình bằng iptables hay nftables, và dựa trên conntrack.
- **Để làm gì**: để cả một LAN dùng địa chỉ riêng của RFC 1918 mà vẫn ra được Internet qua một địa chỉ public. Ngược lại, DNAT cho máy ngoài vào được một dịch vụ trong LAN.
- **Vì sao NAT phải nhớ trạng thái**: packet trả lời mang đích là địa chỉ public của router. Chỉ bảng conntrack cho biết packet đó thuộc về máy nào trong LAN, và nó có hạn: luồng im lặng quá lâu thì bị xóa.

## 2. Lý do ra đời

IPv4 chỉ có $2^{32}$, tức khoảng 4.3 tỉ địa chỉ. Kho địa chỉ chung của IANA cạn ngày 3 tháng 2 năm 2011, khi năm khối /8 cuối cùng được chia đều cho năm tổ chức cấp phát địa chỉ khu vực (NRO). Từ trước đó, LAN đã dùng các dải riêng `10.0.0.0/8`, `172.16.0.0/12` và `192.168.0.0/16` ([subnet.md](../lan/subnet/subnet.md) mục 2.3), và đi ra Internet qua NAT trên router.

Ngày nay nhiều nhà mạng còn đặt thêm một tầng NAT nữa (CGNAT), với dải `100.64.0.0/10` giữa router của khách hàng và Internet (RFC 6598). Packet của một máy ở nhà khi đó qua hai lần NAT.

NAT có cái giá của nó. Nguyên lý end-to-end giả định mọi máy gọi thẳng được máy khác bằng địa chỉ của nó ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 5.2). Sau NAT, máy ngoài không gọi vào được máy trong LAN, trừ khi router được cấu hình riêng (mục 5).

## 3. SNAT

### 3.1. Bảng conntrack

Khi packet đầu tiên của một luồng đi ra, router ghi vào bảng conntrack hai tuple. Tuple gốc là packet như máy trong LAN gửi. Tuple trả lời là packet trả lời như router sẽ nhận, tức đích là địa chỉ public của router. Packet ra bị sửa nguồn cho khớp tuple trả lời. Packet vào khớp tuple trả lời thì bị sửa đích về địa chỉ trong LAN.

<p align="center">
  <img src="images/nat.svg" alt="c1 10.0.1.2 gửi từ port 5000 tới s1 203.0.113.10:9000; router r đổi nguồn thành 203.0.113.1:5000 và ghi tuple gốc và tuple trả lời vào conntrack; reply của s1 tới 203.0.113.1:5000 được đổi đích về 10.0.1.2:5000; packet từ s2 port 7000 không khớp tuple nào nên không vào được">
</p>

`MASQUERADE` là SNAT lấy địa chỉ của interface ra làm địa chỉ nguồn mới, hợp với router có địa chỉ public do DHCP cấp ([nf_nat_masquerade.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_masquerade.c#L54)). Linux giữ nguyên port nguồn nếu tuple mới chưa bị luồng nào dùng ([nf_nat_core.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_core.c#L634-L650)). Nếu đã bị dùng, nó chọn một port tự do bắt đầu từ một vị trí ngẫu nhiên ([L551-L582](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_core.c#L551-L582)). Đổi cả port như vậy gọi là NAPT (Network Address Port Translation), và là dạng NAT phổ biến nhất.

### 3.2. Đi ra qua một địa chỉ

Chương trình dưới đây đọc bảng conntrack qua netlink, như `conntrack -L` nhưng không cần cài thêm gì. Script dựng hai máy `c1`, `c2` trong LAN `10.0.1.0/24` sau router `r`, và hai server `s1`, `s2` phía Internet. Mỗi server trả lời mọi datagram UDP tới port 9000 bằng địa chỉ và port nó thấy. `c1` và `c2` đều gửi từ port 5000, lần đầu khi `r` chưa có NAT.

<details>
<summary>Code</summary>

```cpp
// Print the TCP and UDP entries of the conntrack table in the current network
// namespace, one per line: protocol, seconds left, state, original tuple and
// reply tuple. A small stand-in for `conntrack -L`, read over netlink.
//   g++ -std=c++17 -O2 -Wall -Wextra ct.cpp -o ct
//   ip netns exec r ./ct
#include <arpa/inet.h>
#include <linux/netfilter/nf_conntrack_common.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netfilter/nfnetlink_conntrack.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <string>

static const nlattr* find(const void* data, int len, int type) {   // first attribute of that type
    auto* a = static_cast<const nlattr*>(data);
    while (len >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= len) {
        if ((a->nla_type & NLA_TYPE_MASK) == type) return a;
        len -= NLA_ALIGN(a->nla_len);
        a = reinterpret_cast<const nlattr*>(reinterpret_cast<const char*>(a) + NLA_ALIGN(a->nla_len));
    }
    return nullptr;
}

static const void* body(const nlattr* a) { return reinterpret_cast<const char*>(a) + NLA_HDRLEN; }
static int size(const nlattr* a) { return a->nla_len - NLA_HDRLEN; }

static std::string tuple(const nlattr* t) {   // "10.0.1.2:5000 > 203.0.113.10:9000"
    const nlattr* ip = find(body(t), size(t), CTA_TUPLE_IP);
    const nlattr* proto = find(body(t), size(t), CTA_TUPLE_PROTO);
    std::string out;
    for (int side : {0, 1}) {
        char addr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, body(find(body(ip), size(ip), side ? CTA_IP_V4_DST : CTA_IP_V4_SRC)), addr, sizeof addr);
        const nlattr* port = find(body(proto), size(proto), side ? CTA_PROTO_DST_PORT : CTA_PROTO_SRC_PORT);
        out += std::string(side ? " > " : "") + addr + ":" + std::to_string(ntohs(*static_cast<const uint16_t*>(body(port))));
    }
    return out;
}

int main() {
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_NETFILTER);
    struct {
        nlmsghdr nh;
        nfgenmsg nf;
    } req{};
    req.nh.nlmsg_len = sizeof req;
    req.nh.nlmsg_type = (NFNL_SUBSYS_CTNETLINK << 8) | IPCTNL_MSG_CT_GET;
    req.nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.nf.nfgen_family = AF_INET;
    req.nf.version = NFNETLINK_V0;
    if (send(fd, &req, sizeof req, 0) < 0) return perror("send"), 1;
    static char buf[1 << 16];
    for (;;) {
        int n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return 1;
        for (auto* nh = reinterpret_cast<nlmsghdr*>(buf); NLMSG_OK(nh, n); nh = NLMSG_NEXT(nh, n)) {
            if (nh->nlmsg_type == NLMSG_DONE || nh->nlmsg_type == NLMSG_ERROR) return 0;
            const char* attrs = static_cast<const char*>(NLMSG_DATA(nh)) + NLMSG_ALIGN(sizeof(nfgenmsg));
            int len = nh->nlmsg_len - NLMSG_LENGTH(NLMSG_ALIGN(sizeof(nfgenmsg)));
            const nlattr* orig = find(attrs, len, CTA_TUPLE_ORIG);
            const nlattr* reply = find(attrs, len, CTA_TUPLE_REPLY);
            const nlattr* proto = find(body(find(body(orig), size(orig), CTA_TUPLE_PROTO)),
                                       size(find(body(orig), size(orig), CTA_TUPLE_PROTO)), CTA_PROTO_NUM);
            int num = *static_cast<const uint8_t*>(body(proto));
            if (num != IPPROTO_TCP && num != IPPROTO_UDP) continue;
            uint32_t left = ntohl(*static_cast<const uint32_t*>(body(find(attrs, len, CTA_TIMEOUT))));
            uint32_t status = ntohl(*static_cast<const uint32_t*>(body(find(attrs, len, CTA_STATUS))));
            const char* state = !(status & IPS_SEEN_REPLY) ? "UNREPLIED" : (status & IPS_ASSURED) ? "ASSURED" : "replied";
            printf("%s %6u s  %-9s  %s  |  reply %s\n", num == IPPROTO_TCP ? "tcp" : "udp", left, state,
                   tuple(orig).c_str(), tuple(reply).c_str());
        }
    }
}
```

```bash
#!/bin/bash
# c1 and c2 on LAN 10.0.1.0/24 behind r, which has 203.0.113.1 toward s1 and s2.
# s1 and s2 answer each UDP datagram on port 9000 with the address they saw.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash snat.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in lan net r c1 c2 s1 s2; do ip netns add $n; ip -n $n link set lo up; done
for b in lan net; do ip -n $b link add br0 type bridge; ip -n $b link set br0 up; done
attach() {                                    # attach <bridge ns> <ns> <dev> <address>
    ip link add p$2$3 netns $1 type veth peer name $3 netns $2
    ip -n $1 link set p$2$3 master br0 up
    ip -n $2 addr add $4 dev $3
    ip -n $2 link set $3 up
}
attach lan r eth1 10.0.1.1/24
attach lan c1 eth0 10.0.1.2/24
attach lan c2 eth0 10.0.1.3/24
attach net r eth2 203.0.113.1/24
attach net s1 eth0 203.0.113.10/24
attach net s2 eth0 203.0.113.20/24
for c in c1 c2; do ip -n $c route add default via 10.0.1.1; done
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
for b in lan net; do while bridge -n $b link show | grep -q 'state disabled'; do sleep 0.1; done; done
for s in s1 s2; do                            # a reflector: the reply says what address s saw
    ip netns exec $s socat UDP-RECVFROM:9000,fork,reuseaddr \
        SYSTEM:"echo $s sees \$SOCAT_PEERADDR port \$SOCAT_PEERPORT" & done
sleep 0.3
ask() {                                       # ask <client> <server address>
    local got=$(echo hi | ip netns exec $1 socat -T 1 - UDP:$2:9000,sourceport=5000,reuseaddr || true)
    echo "   $1:5000 -> $2:9000: ${got:-no answer in 1 s}"
}

echo "== no NAT on r"
ask c1 203.0.113.10
echo "== r masquerades what leaves through eth2"
ip netns exec r iptables -t nat -A POSTROUTING -o eth2 -j MASQUERADE
ask c1 203.0.113.10
ask c1 203.0.113.20
ask c2 203.0.113.10
ask c2 203.0.113.20
echo "== conntrack table of r"
ip netns exec r ./ct | sed 's/^/   /'
echo "== s2 from port 7000, then s1 from port 9000, send to 203.0.113.1:5000"
ip netns exec c1 timeout 2 socat -u UDP-RECV:5000,reuseaddr STDOUT | sed 's/^/   c1 got: /' & sleep 0.2
echo "push from s2 port 7000" | ip netns exec s2 socat -u - UDP-SENDTO:203.0.113.1:5000,sourceport=7000
echo "push from s1 port 9000" | ip netns exec s1 socat -u - UDP-SENDTO:203.0.113.1:5000,sourceport=9000,reuseaddr
wait %3
kill %1 %2
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ct.cpp -o ct
unshare --user --map-root-user --net --mount bash snat.sh
# -> == no NAT on r
# ->    c1:5000 -> 203.0.113.10:9000: no answer in 1 s
# -> == r masquerades what leaves through eth2
# ->    c1:5000 -> 203.0.113.10:9000: s1 sees 203.0.113.1 port 5000
# ->    c1:5000 -> 203.0.113.20:9000: s2 sees 203.0.113.1 port 5000
# ->    c2:5000 -> 203.0.113.10:9000: s1 sees 203.0.113.1 port 1448
# ->    c2:5000 -> 203.0.113.20:9000: s2 sees 203.0.113.1 port 1448
# -> == conntrack table of r
# ->    udp     27 s  replied    10.0.1.2:5000 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5000
# ->    udp     29 s  replied    10.0.1.3:5000 > 203.0.113.20:9000  |  reply 203.0.113.20:9000 > 203.0.113.1:1448
# ->    udp     28 s  replied    10.0.1.3:5000 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:1448
# ->    udp     28 s  replied    10.0.1.2:5000 > 203.0.113.20:9000  |  reply 203.0.113.20:9000 > 203.0.113.1:5000
# -> == s2 from port 7000, then s1 from port 9000, send to 203.0.113.1:5000
# ->    c1 got: push from s1 port 9000
```

</details>

<div align="center">

| Máy gửi | Tới | Server thấy | Vì sao |
|:---|:---|:---|:---|
| `c1:5000`, chưa có NAT | `s1` | Không trả lời được | `s1` không có route về `10.0.1.0/24` |
| `c1:5000` | `s1` | `203.0.113.1:5000` | Port 5000 còn trống, giữ nguyên |
| `c1:5000` | `s2` | `203.0.113.1:5000` | Cùng mapping với lần trước |
| `c2:5000` | `s1` | `203.0.113.1:1448` | Tuple với port 5000 đã thuộc về `c1`, chọn port khác |
| `c2:5000` | `s2` | `203.0.113.1:1448` | Dùng lại mapping của `c2` |

</div>

Ba điều rút ra:

- **Không có NAT thì không có đường về.** Packet của `c1` tới được `s1`, nhưng `s1` không biết gửi trả lời tới `10.0.1.2` thế nào. Trên Internet thật, packet mang địa chỉ riêng không được chuyển qua biên giữa các mạng (RFC 1918 mục 3).
- **Port chỉ đổi khi phải đổi.** `c1` giữ port 5000. `c2` cũng dùng port 5000 nên bị đổi sang 1448, và bảng conntrack ghi đúng tuple trả lời đó.
- **Một máy giữ cùng mapping với mọi đích.** `c2` dùng `203.0.113.1:1448` cho cả `s1` lẫn `s2`, vì Linux tìm mapping đang có của cùng địa chỉ và port nguồn trước khi tạo mapping mới ([nf_nat_core.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_core.c#L602-L623)).

### 3.3. Mapping và filtering

RFC 4787 mô tả NAT bằng hai câu hỏi: một luồng ra được gắn vào địa chỉ public nào (mapping), và packet từ ngoài vào nào được cho qua (filtering).

<div align="center">

| Hành vi | Định nghĩa | Linux trong lab |
|:---|:---|:---|
| Endpoint-independent mapping | Cùng địa chỉ và port trong LAN luôn ra cùng một địa chỉ và port public, bất kể đích | Có, khi port còn trống: `c1` ra `5000`, `c2` ra `1448` với cả hai server |
| Address and port-dependent filtering | Chỉ đúng địa chỉ và port đã được gửi tới mới gửi ngược vào được | Có: packet từ `s2` port 7000 bị chặn, packet từ `s1` port 9000 tới `c1` |

</div>

RFC 4787 yêu cầu endpoint-independent mapping (REQ-1), vì ứng dụng peer-to-peer dựa vào nó. Hai máy sau hai NAT khác nhau không gọi thẳng được cho nhau. Chúng hỏi một server STUN xem mình có địa chỉ public nào (RFC 8489), rồi cùng gửi tới địa chỉ public của nhau để mỗi NAT có sẵn mapping cho chiều vào. Kỹ thuật đó gọi là hole punching, và ICE (RFC 8445) chọn đường đi được trong các ứng viên. Khi không có đường thẳng, traffic phải qua một server relay TURN (RFC 8656). WebRTC và nhiều ứng dụng gọi video dùng cả ba.

## 4. Timeout của mapping

Mỗi dòng trong bảng conntrack có hạn, và được làm mới mỗi khi có packet của luồng đó đi qua. Hạn mặc định của Linux:

<div align="center">

| Luồng | Hạn | Nguồn |
|:---|---:|:---|
| UDP, mới thấy một chiều hay chỉ một lượt hỏi đáp | 30 s | `nf_conntrack_udp_timeout` |
| UDP, còn trao đổi hai chiều sau 2 s đầu | 120 s | `nf_conntrack_udp_timeout_stream` |
| TCP đã thiết lập | 5 ngày | `nf_conntrack_tcp_timeout_established` |

</div>

Các giá trị nằm ở [nf_conntrack_proto_udp.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_udp.c#L27-L30), [nf_conntrack_proto_tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_tcp.c#L64) và [nf_conntrack-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/nf_conntrack-sysctl.rst?plain=1#L195-L202). Một luồng UDP chỉ được nâng lên 120 s khi nó còn traffic hai chiều sau 2 s kể từ packet đầu ([L100-L128](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_udp.c#L100-L128)). Một lượt hỏi đáp kiểu DNS thì chỉ được 30 s.

Script dưới đây cho `c` hỏi `s` một lần từ ba port. Port 5003 hỏi thêm lần nữa sau 3 s. Sau đó `s` gửi tới mapping của port 5001 ở giây thứ 25, và tới mapping của port 5002 và 5003 ở giây thứ 35. Chương trình đọc conntrack là chương trình ở mục 3.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# c, behind the NAT router r, sends one UDP datagram to s from ports 5001, 5002
# and 5003, and s answers each one. Port 5003 does it again 3 s later. Then s
# sends to each mapping 25 s or 35 s after the first datagram. Needs no root:
#   unshare --user --map-root-user --net --mount bash timeout.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c r s; do ip netns add $n; ip -n $n link set lo up; done
link() {                                      # link <ns> <dev> <address> <ns> <dev> <address>
    ip link add $2 netns $1 type veth peer name $5 netns $4
    ip -n $1 addr add $3 dev $2; ip -n $1 link set $2 up
    ip -n $4 addr add $6 dev $5; ip -n $4 link set $5 up
}
link c eth0 10.0.1.2/24 r eth1 10.0.1.1/24
link r eth2 203.0.113.1/24 s eth0 203.0.113.10/24
ip -n c route add default via 10.0.1.1
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
ip netns exec r iptables -t nat -A POSTROUTING -o eth2 -j MASQUERADE
sleep 1.5                                     # carrier changes reach the stack up to 1 s late
ip netns exec s socat UDP-RECVFROM:9000,fork,reuseaddr SYSTEM:'echo reply' & reflector=$!
sleep 0.3
ask() { echo hi | ip netns exec c socat -T 1 - UDP:203.0.113.10:9000,sourceport=$1,reuseaddr > /dev/null; }
t0=$(date +%s)
ask 5001; ask 5002; ask 5003
sleep 3
ask 5003                                      # one more exchange, more than 2 s after the first
for p in 5001 5002 5003; do                   # c listens on the three ports from now on
    ip netns exec c timeout 40 socat -u UDP-RECV:$p,reuseaddr STDOUT > got.$p &
done
echo "== conntrack table of r, $(( $(date +%s) - t0 )) s after the first datagram"
ip netns exec r ./ct | sed 's/^/   /'
push() {                                      # push <seconds after t0> <port>: s sends to that mapping
    sleep $(( $1 - ($(date +%s) - t0) ))
    echo "s after $1 s" | ip netns exec s socat -u - UDP-SENDTO:203.0.113.1:$2,sourceport=9000,reuseaddr
}
push 25 5001
push 35 5002
push 35 5003
sleep 1
echo "== what c received"
for p in 5001 5002 5003; do echo "   port $p: $(cat got.$p | grep . || echo nothing)"; done
echo "== conntrack table of r, $(( $(date +%s) - t0 )) s after the first datagram"
ip netns exec r ./ct | sed 's/^/   /'
kill $reflector
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash timeout.sh
# -> == conntrack table of r, 5 s after the first datagram
# ->    udp     25 s  replied    10.0.1.2:5002 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5002
# ->    udp    119 s  ASSURED    10.0.1.2:5003 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5003
# ->    udp     24 s  replied    10.0.1.2:5001 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5001
# -> == what c received
# ->    port 5001: s after 25 s
# ->    port 5002: nothing
# ->    port 5003: s after 35 s
# -> == conntrack table of r, 36 s after the first datagram
# ->    udp     28 s  UNREPLIED  203.0.113.10:9000 > 203.0.113.1:5002  |  reply 203.0.113.1:5002 > 203.0.113.10:9000
# ->    udp    118 s  ASSURED    10.0.1.2:5003 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5003
# ->    udp    108 s  ASSURED    10.0.1.2:5001 > 203.0.113.10:9000  |  reply 203.0.113.10:9000 > 203.0.113.1:5001
```

</details>

<div align="center">

| Port của `c` | Trao đổi | Hạn sau 5 s | `s` gửi lại | `c` nhận |
|:---|:---|---:|:---|:---|
| 5001 | Một lượt | 24 s | Ở giây thứ 25 | Có |
| 5002 | Một lượt | 25 s | Ở giây thứ 35 | Không |
| 5003 | Hai lượt, cách nhau 3 s | 119 s | Ở giây thứ 35 | Có |

</div>

Ba điều rút ra:

- **Một lượt hỏi đáp chỉ giữ mapping 30 s.** Packet của `s` ở giây thứ 35 tới router khi mapping của port 5002 đã mất. Router coi nó là một luồng mới gửi cho chính nó, ghi `UNREPLIED`, và `c` không nhận được gì.
- **Traffic làm mới mapping.** Packet của `s` ở giây thứ 25 tới khi mapping của port 5001 còn 5 s. Nó còn đẩy hạn lên 120 s, nên cuối lab dòng đó ở `ASSURED` với 108 s.
- **30 s ngắn hơn khuyến nghị.** RFC 4787 mục 4.3 (REQ-5) yêu cầu mapping UDP không hết hạn trước 2 phút, và khuyên 5 phút. Với TCP, RFC 5382 yêu cầu ít nhất 2 giờ 4 phút, và 5 ngày của Linux thỏa điều đó.

> Ứng dụng UDP chờ server gửi xuống, như VoIP, game hay VPN, phải tự gửi keepalive trước khi NAT quên mapping. Man page wg(8) gợi ý `PersistentKeepalive` 25 s cho WireGuard đứng sau NAT, ngắn hơn hạn 30 s của Linux.

Bảng conntrack cũng có giới hạn số dòng, `nf_conntrack_max` ([nf_conntrack-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/nf_conntrack-sysctl.rst?plain=1#L95-L101)). Khi bảng đầy, kernel bỏ packet của luồng mới và ghi `nf_conntrack: table full, dropping packet` ([nf_conntrack_core.c](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_core.c#L1624)). Router NAT cho nhiều máy, hay server nhận rất nhiều kết nối ngắn, cần theo dõi `nf_conntrack_count`.

## 5. DNAT

### 5.1. Port forwarding

DNAT sửa địa chỉ đích của packet đi vào. Rule thường gặp nhất là port forwarding: packet tới một port của địa chỉ public được chuyển tới một máy và port trong LAN. Server trong LAN thấy địa chỉ thật của máy ngoài, vì chỉ đích bị sửa.

Script dưới đây cho `c1` chạy một web server ở port 80, và `r` chuyển `203.0.113.1:8080` tới `10.0.1.2:80`. Server trả lời mỗi kết nối bằng địa chỉ nó thấy. `s1` ở Internet và `c2` ở cùng LAN với `c1` đều kết nối tới địa chỉ public. Chương trình đọc conntrack là chương trình ở mục 3.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# c1 runs a web server on port 80 in LAN 10.0.1.0/24, behind r. r forwards
# 203.0.113.1:8080 to it. s1 on the Internet and c2 in the same LAN connect to
# 203.0.113.1:8080, first without and then with hairpin NAT. Needs no root:
#   unshare --user --map-root-user --net --mount bash dnat.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in lan net r c1 c2 s1; do ip netns add $n; ip -n $n link set lo up; done
for b in lan net; do ip -n $b link add br0 type bridge; ip -n $b link set br0 up; done
attach() {                                    # attach <bridge ns> <ns> <dev> <address>
    ip link add p$2$3 netns $1 type veth peer name $3 netns $2
    ip -n $1 link set p$2$3 master br0 up
    ip -n $2 addr add $4 dev $3
    ip -n $2 link set $3 up
}
attach lan r eth1 10.0.1.1/24
attach lan c1 eth0 10.0.1.2/24
attach lan c2 eth0 10.0.1.3/24
attach net r eth2 203.0.113.1/24
attach net s1 eth0 203.0.113.10/24
for c in c1 c2; do ip -n $c route add default via 10.0.1.1; done
ip netns exec r sysctl -qw net.ipv4.ip_forward=1
for b in lan net; do while bridge -n $b link show | grep -q 'state disabled'; do sleep 0.1; done; done
ip netns exec c1 socat TCP-LISTEN:80,fork,reuseaddr SYSTEM:'echo c1 sees $SOCAT_PEERADDR' & server=$!
sleep 0.3
get() {                                       # get <client>: one request to the public address
    local t0=$(date +%s%N) got
    got=$(ip netns exec $1 timeout 3 socat -T 3 - TCP:203.0.113.1:8080 < /dev/null 2> /dev/null || true)
    echo "   $1 -> 203.0.113.1:8080: ${got:-no answer} ($(( ($(date +%s%N) - t0) / 1000000 )) ms)"
}

echo "== r masquerades toward the Internet and forwards 203.0.113.1:8080 to 10.0.1.2:80"
ip netns exec r iptables -t nat -A POSTROUTING -o eth2 -j MASQUERADE
ip netns exec r iptables -t nat -A PREROUTING -d 203.0.113.1 -p tcp --dport 8080 -j DNAT --to-destination 10.0.1.2:80
get s1
get c2
echo "== conntrack table of r"
ip netns exec r ./ct | sed 's/^/   /'
echo "== hairpin NAT: r also masquerades what it sends back into the LAN to c1"
ip netns exec r iptables -t nat -A POSTROUTING -s 10.0.1.0/24 -d 10.0.1.2 -p tcp --dport 80 -j MASQUERADE
get c2
kill $server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash dnat.sh
# -> == r masquerades toward the Internet and forwards 203.0.113.1:8080 to 10.0.1.2:80
# ->    s1 -> 203.0.113.1:8080: c1 sees 203.0.113.10 (9 ms)
# ->    c2 -> 203.0.113.1:8080: no answer (3005 ms)
# -> == conntrack table of r
# ->    tcp    116 s  ASSURED    203.0.113.10:53224 > 203.0.113.1:8080  |  reply 10.0.1.2:80 > 203.0.113.10:53224
# ->    tcp    116 s  UNREPLIED  10.0.1.3:46288 > 203.0.113.1:8080  |  reply 10.0.1.2:80 > 10.0.1.3:46288
# -> == hairpin NAT: r also masquerades what it sends back into the LAN to c1
# ->    c2 -> 203.0.113.1:8080: c1 sees 10.0.1.1 (10 ms)
```

</details>

Từ Internet, port forwarding chạy đúng: `s1` nhận trả lời sau 9 ms, và `c1` thấy địa chỉ thật `203.0.113.10` của `s1`. Dòng conntrack của luồng đó ở `ASSURED`, với tuple trả lời đi từ `10.0.1.2:80`.

### 5.2. Hairpin NAT

Từ chính LAN, cùng địa chỉ public đó không chạy: `c2` chờ 3 s mà không có trả lời. Hình dưới vẽ lý do.

<p align="center">
  <img src="images/hairpin.svg" alt="Bên trái không có hairpin NAT: c2 gửi SYN tới 203.0.113.1:8080, r đổi đích thành 10.0.1.2:80, c1 trả lời thẳng cho c2 từ 10.0.1.2:80 và c2 bỏ trả lời đó. Bên phải có hairpin NAT: r còn đổi nguồn thành 10.0.1.1, nên c1 trả lời cho r và r đổi ngược về 203.0.113.1:8080">
</p>

- **Trả lời không quay về router.** `r` chỉ đổi đích, nên `c1` thấy nguồn là `10.0.1.3`, cùng LAN với nó. `c1` trả lời thẳng cho `c2`, với nguồn `10.0.1.2:80`. `c2` đang chờ trả lời từ `203.0.113.1:8080`, nên bỏ packet đó. Dòng conntrack của luồng này ở `UNREPLIED`: `r` không bao giờ thấy trả lời.
- **Hairpin NAT đổi cả nguồn.** Rule `MASQUERADE` thứ hai làm `c1` thấy nguồn là `10.0.1.1` của `r`. Trả lời quay về `r`, `r` đổi ngược lại, và `c2` nhận được sau 10 ms.
- **Cái giá là mất địa chỉ thật.** Với hairpin NAT, `c1` thấy mọi kết nối từ LAN đều tới từ `r`. Log và luật theo địa chỉ nguồn trên server mất thông tin đó.

RFC 4787 mục 6 yêu cầu NAT hỗ trợ hairpinning (REQ-9). Router gia đình thường làm sẵn. Trên Linux phải tự thêm rule như trong lab. Cách khác là DNS nội bộ trả về địa chỉ riêng của server cho máy trong LAN.

## 6. Những gì NAT làm hỏng

<div align="center">

| Vấn đề | Vì sao | Cách xử lý |
|:---|:---|:---|
| Máy ngoài không gọi vào được | Packet vào không khớp mapping nào (mục 3.3) | DNAT (mục 5), hay hole punching với STUN và ICE |
| Giao thức ghi địa chỉ trong payload, như FTP và SIP | NAT chỉ sửa header, nên địa chỉ trong payload vẫn là địa chỉ riêng (RFC 3027) | ALG, tức module hiểu giao thức đó trên router. Linux có `nf_conntrack_ftp` và `nf_conntrack_sip` |
| Nhiều người dùng chung một địa chỉ public | Server không phân biệt người dùng theo IP, và chặn một IP là chặn cả nhóm | Server ghi log cả port nguồn, không chỉ địa chỉ (RFC 6302) |
| Luồng UDP im lặng bị mất | Mapping hết hạn sau 30 s (mục 4) | Keepalive ngắn hơn hạn đó |

</div>

## 7. NAT và IPv6

IPv6 có đủ địa chỉ để mọi máy có một địa chỉ public, nên không cần NAT để tiết kiệm địa chỉ. Một LAN IPv6 nhận cả một /64 ([subnet.md](../lan/subnet/subnet.md) mục 7). Việc chặn kết nối từ ngoài vào, thứ NAT làm như một hệ quả phụ, được giao cho firewall có trạng thái: nhận `ESTABLISHED,RELATED`, chặn phần còn lại ([packet.md](../packet/packet.md) mục 6.2). NPTv6 (RFC 6296) dịch prefix IPv6 một đổi một, nhưng hiếm gặp.

## 8. Sai lầm thường gặp

1. **Coi NAT là firewall.** NAT chặn kết nối từ ngoài vào như một hệ quả phụ, không phải chính sách. Một rule DNAT, hay một mapping do chính máy trong LAN tạo ra, đều mở đường vào (mục 3.3, 5.1). Luật chặn phải nằm trong firewall.
2. **Để luồng UDP im lặng quá 30 s.** Server không còn gửi xuống được (mục 4). Gửi keepalive.
3. **Quên hairpin NAT.** Server mở ra Internet chạy từ ngoài nhưng không chạy từ trong LAN (mục 5.2).
4. **Chỉ ghi địa chỉ IP vào log khi người dùng đứng sau CGNAT.** Một địa chỉ là cả nghìn người dùng. Ghi thêm port nguồn (mục 6).
5. **Để bảng conntrack đầy.** Packet của luồng mới bị bỏ, và chỉ có một dòng log của kernel báo điều đó (mục 4).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| SNAT bằng địa chỉ của interface ra | `iptables -t nat -A POSTROUTING -o eth2 -j MASQUERADE` |
| Port forwarding | `iptables -t nat -A PREROUTING -d <public> -p tcp --dport 8080 -j DNAT --to-destination 10.0.1.2:80` |
| Hairpin NAT | `iptables -t nat -A POSTROUTING -s 10.0.1.0/24 -d 10.0.1.2 -p tcp --dport 80 -j MASQUERADE` |
| Xem bảng conntrack | `conntrack -L` từ gói conntrack-tools, hay chương trình ở mục 3.2 |
| Số dòng hiện có, giới hạn | `sysctl net.netfilter.nf_conntrack_count net.netfilter.nf_conntrack_max` |
| Hạn của mapping UDP | 30 s, hay 120 s khi luồng còn trao đổi hai chiều sau 2 s |
| Hạn của kết nối TCP | 5 ngày |
| Keepalive cho luồng UDP sau NAT | Ngắn hơn 30 s, ví dụ 25 s |

</div>

- SNAT sửa nguồn của packet đi ra, DNAT sửa đích của packet đi vào. Conntrack nhớ để sửa ngược packet trả lời.
- Packet vào phải khớp một mapping. Không khớp thì không ai nhận được nó.

## 10. Nguồn tham khảo

- P. Srisuresh, K. Egevang, RFC 3022, *Traditional IP Network Address Translator (Traditional NAT)*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3022)
- M. Holdrege, P. Srisuresh, RFC 3027, *Protocol Complications with the IP Network Address Translator*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3027)
- F. Audet, C. Jennings, RFC 4787, *Network Address Translation (NAT) Behavioral Requirements for Unicast UDP*, mục 4.1, 4.3, 5 và 6. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4787)
- S. Guha và cộng sự, RFC 5382, *NAT Behavioral Requirements for TCP*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5382)
- RFC 1918 (dải riêng, mục 3), RFC 6598 (CGNAT), RFC 6302 (ghi log port nguồn), RFC 6296 (NPTv6). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1918)
- RFC 8489 (STUN), RFC 8445 (ICE), RFC 8656 (TURN). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8445)
- NRO, *Free Pool of IPv4 Address Space Depleted*, 3 tháng 2 năm 2011. [nro.net](https://www.nro.net/ipv4-free-pool-depleted)
- Linux v6.8: [`net/netfilter/nf_nat_core.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_core.c#L591), [`net/netfilter/nf_nat_masquerade.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_nat_masquerade.c#L28), [`net/netfilter/nf_conntrack_proto_udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_udp.c#L27), [`net/netfilter/nf_conntrack_proto_tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_proto_tcp.c#L64), [`net/netfilter/nf_conntrack_core.c`](https://github.com/torvalds/linux/blob/v6.8/net/netfilter/nf_conntrack_core.c#L1624).
- Tài liệu kernel, [Netfilter Conntrack Sysctl](https://docs.kernel.org/networking/nf_conntrack-sysctl.html).
- Man page [iptables-extensions(8)](https://man7.org/linux/man-pages/man8/iptables-extensions.8.html) (`MASQUERADE`, `DNAT`, `SNAT`), [wg(8)](https://man7.org/linux/man-pages/man8/wg.8.html) (`PersistentKeepalive`), [socat(1)](https://man7.org/linux/man-pages/man1/socat.1.html).
