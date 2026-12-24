# Switch (bộ chuyển mạch)

> Đọc sau [lan.md](../lan.md). Note này nói về switch: nó học vị trí của các máy thế nào, gửi frame ra port nào, và vì sao nó vẫn gửi frame tới những máy không phải đích. Switch chỉ đọc header tầng 2 và không sửa byte nào của frame, như lab ở [osi.md](../../model/osi/osi.md) mục 4.1 đã đo.
>
> Điều đáng ngạc nhiên nhất: switch thường xuyên gửi frame tới máy không phải đích. Trong lab ở mục 2.1, máy của một đồng nghiệp bắt được gói SYN của một lệnh in gửi tới máy in, chỉ vì máy in im lặng lâu hơn ageing time. Multicast còn rõ hơn: switch đã biết đầu ghi hình là máy duy nhất xem camera, nhưng vẫn gửi luồng video tới laptop cho tới khi nó làm querier được 10 s (mục 3).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, socat 1.7.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Switch học MAC nguồn của mọi frame để biết máy nào nằm sau port nào, rồi gửi frame ra đúng port của MAC đích. Khi chưa biết MAC đích, hay khi frame là broadcast hoặc multicast, nó gửi ra mọi port trừ port nhận, gọi là flood. Switch không bao giờ hỏi một máy ở đâu, và quên máy đó sau 300 s im lặng.

- **Là gì**: một bridge nhiều port, chuẩn hóa trong IEEE 802.1D. Nó là relay tầng 2: chuyển frame trong một LAN mà không đổi byte nào.
- **Để làm gì**: để mỗi frame chỉ đi tới port cần đến, thay vì tới mọi máy như hub. Mỗi port là một đường riêng, gửi và nhận cùng lúc, không có va chạm ([lan.md](../lan.md) mục 4).
- **Vì sao vẫn phải flood**: switch chỉ biết vị trí của một máy khi máy đó gửi frame. Trước lúc đó, cách duy nhất để frame tới đích là gửi ra mọi port.

## 2. Bảng MAC

### 2.1. Học và chuyển tiếp

Switch giữ một bảng MAC (filtering database, hay FDB, còn gọi là MAC address table) ghi máy nào nằm sau port nào. Với mỗi frame đi vào, switch làm hai việc:

1. **Học** từ MAC nguồn: ghi rằng MAC đó nằm sau port vừa nhận frame ([br_input.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_input.c#L136-L138)).
2. **Chuyển tiếp** theo MAC đích: MAC đã có trong bảng thì gửi ra đúng port đó. Broadcast, multicast và unicast tới MAC chưa biết thì flood ra mọi port trừ port vừa nhận ([br_input.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_input.c#L192-L213), [br_forward.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_forward.c#L21-L30)).

Mỗi dòng trong bảng hết hạn sau ageing time, mặc định 300 s, cả trong IEEE 802.1D lẫn Linux ([if_bridge.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/if_bridge.h#L65)). Hình dưới vẽ hai trường hợp khi laptop gửi một frame tới máy in: switch chưa biết máy in, và switch đã biết máy in.

<p align="center">
  <img src="images/learning.svg" alt="Hai trường hợp trên một switch có ba port nối laptop, máy in và pc. Bên trái bảng MAC chỉ có laptop: SYN từ laptop tới MAC của máy in bị flood tới cả máy in và pc. Bên phải bảng MAC có laptop và máy in: SYN chỉ ra port của máy in">
</p>

Lab dưới đây dựng một switch văn phòng bằng Linux bridge, nối laptop (`192.168.1.10`), máy in (`192.168.1.20`) và máy `pc` của một đồng nghiệp (`192.168.1.30`). Laptop gửi lệnh in tới port 9100 của máy in hai lần, cách nhau 17 s. Chương trình dưới đây bắt mọi frame trên một interface và ghi ra file pcap, thứ mà tcpdump và Wireshark đọc được. Script dùng nó để ghi lại mọi frame tới port của `pc`. Script cũng tắt IPv6 để các máy không tự gửi gì, và đặt ageing time 10 s cho lab ngắn.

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
# An office switch, a Linux bridge, with a laptop, a printer and a coworker's pc.
# The laptop prints twice, 17 s apart. The pc records every frame that reaches
# its port into pc.pcap. The switch forgets a MAC address after 10 s instead of
# the default 300 s. Needs no root:
#   unshare --user --map-root-user --net --mount bash learning.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge ageing_time 1000
ip -n sw link set br0 up
for h in laptop:10 printer:20 pc:30; do       # name:last byte of the MAC and IP addresses
    quiet ${h%:*}
    ip link add p${h%:*} netns sw type veth peer name eth0 netns ${h%:*}
    ip -n sw link set p${h%:*} master br0 up
    ip -n ${h%:*} link set eth0 address 02:00:00:00:00:${h#*:} up
    ip -n ${h%:*} addr add 192.168.1.${h#*:}/24 dev eth0
done
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
ip netns exec printer socat -u TCP-LISTEN:9100,fork,reuseaddr OPEN:/dev/null & printer=$!
sleep 0.3
table() {
    echo "   table of the switch:" $(bridge -n sw fdb show br br0 |
                                     awk '!/permanent/ { print $1, "->", $3 }' | grep . || echo "empty")
}
print_page() { echo "page $1" | ip netns exec laptop socat -u - TCP:192.168.1.20:9100; }

./capture pc:eth0 18000 pc.pcap & capture=$!
sleep 0.2
echo "== the laptop prints page 1"
print_page 1
table
echo "== 17 s of silence"
sleep 17
table
echo "== the laptop prints page 2"
print_page 2
table
wait $capture
kill $printer
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash learning.sh
# -> == the laptop prints page 1
# ->    table of the switch: 02:00:00:00:00:10 -> plaptop 02:00:00:00:00:20 -> pprinter
# -> == 17 s of silence
# ->    table of the switch: empty
# -> == the laptop prints page 2
# ->    table of the switch: 02:00:00:00:00:10 -> plaptop 02:00:00:00:00:20 -> pprinter
```

</details>

Mở `pc.pcap` bằng Wireshark. Hình dưới vẽ lại cửa sổ đó, với chữ và màu do Wireshark giải mã:

<p align="center">
  <img src="images/learning_wireshark.svg" alt="Cửa sổ Wireshark mở pc.pcap, không filter, chỉ có hai frame: frame 1 lúc 0 s là ARP Who has 192.168.1.20? Tell 192.168.1.10 gửi broadcast, frame 2 lúc 17.0 s là SYN từ 192.168.1.10 tới port 9100 của 192.168.1.20. Khung chi tiết mở Ethernet II của frame 2: Destination là 02:00:00:00:00:20, MAC của máy in chứ không phải của pc">
</p>

Bảng dưới gom các frame của hai lệnh in, và cho biết frame nào tới được `pc`:

<div align="center">

| Frame | Bảng của switch lúc nhận | MAC đích | Tới `pc` |
|:---|:---|:---|:---|
| ARP request của laptop, lệnh in 1 | Trống | Broadcast | Có, frame 1 |
| ARP reply của máy in | Laptop | Laptop | Không |
| Các frame TCP của lệnh in 1 | Laptop, máy in | Laptop hay máy in | Không |
| SYN của lệnh in 2, sau 17 s im lặng | Trống | Máy in | Có, frame 2 |
| Các frame TCP còn lại của lệnh in 2 | Laptop, máy in | Laptop hay máy in | Không |

</div>

Ba điều rút ra:

- **Broadcast tới mọi máy.** ARP request của laptop tới cả `pc` (frame 1), như mọi broadcast.
- **Một frame từ máy in là đủ để switch học.** ARP reply của máy in cho switch biết port của máy in. Từ đó mọi frame của lệnh in 1 chỉ đi giữa hai port, và `pc` không thấy frame nào.
- **Máy im lặng lâu hơn ageing time thì bị quên.** Khoảng 5 s sau lệnh in 1, máy in gửi một ARP request unicast để kiểm lại MAC của laptop ([arp.md](../arp/arp.md) mục 3). Switch vì vậy nhớ cả hai máy thêm 10 s, và script chờ 17 s chứ không phải 11 s. Tới lệnh in 2, bảng của switch đã trống. Laptop vẫn nhớ MAC của máy in trong bảng ARP nên gửi thẳng SYN, và switch flood SYN đó tới `pc` (frame 2).

Hiện tượng ở frame 2 gọi là unknown unicast flooding. Máy nào bắt gói trên LAN cũng đọc được những frame đó. Ngoài đời nó hay gặp ở máy ít nói như máy in hay camera, vì máy gửi thường nhớ MAC của chúng lâu hơn 300 s ageing time của switch.

### 2.2. Giới hạn của bảng MAC

Bảng MAC sửa theo frame mới nhất. Một máy chuyển sang port khác thì switch sửa bảng ngay ở frame đầu tiên máy đó gửi từ port mới ([br_fdb.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_fdb.c#L918-L923)). Máy ảo di chuyển giữa hai host vì vậy giữ được MAC cũ, miễn là nó gửi một frame ngay sau khi chuyển. Cũng chính quy tắc này làm bảng MAC rối loạn khi mạng có vòng lặp ([stp.md](../stp/stp.md) mục 2).

Bảng của Linux bridge không giới hạn số dòng, trừ khi đặt `fdb_max_learned` ([br_fdb.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_fdb.c#L400-L407)). Switch phần cứng thì có bảng cố định. Một máy gửi frame với hàng nghìn MAC nguồn giả có thể làm đầy bảng, và từ đó switch flood mọi unicast mới (MAC flooding). Switch có quản lý chặn việc này bằng cách giới hạn số MAC trên mỗi port (port security).

> Switch không giữ bí mật cho ai. Unicast tới máy chưa biết bị flood, và kẻ gian có thể ép switch flood mọi thứ. Muốn traffic riêng tư trong LAN thì phải mã hóa, không trông vào switch.

## 3. Multicast

Frame multicast có MAC đích như `01:00:5e:01:01:01` ([lan.md](../lan.md) mục 2.2). Switch không biết máy nào muốn nhận nhóm đó, nên mặc định flood frame multicast như broadcast. Camera IP thường gửi luồng video tới một nhóm multicast, để nhiều máy xem cùng lúc mà camera chỉ gửi một lần. Khi switch flood, mọi port đều nhận luồng đó, kể cả port của máy không xem.

IGMP snooping sửa điều này. Máy muốn nhận nhóm gửi IGMP membership report, và switch đọc report đó để lập bảng nhóm: nhóm nào có thành viên ở port nào (RFC 4541). Nhưng bảng nhóm chỉ đúng khi có một querier, tức một router hay switch hỏi lại các máy định kỳ, mặc định 125 s một lần (RFC 3376 mục 8.2). Không có querier thì không ai làm mới bảng, nên Linux bridge chỉ dùng bảng nhóm khi biết mạng có querier, và flood trong mọi trường hợp còn lại ([br_input.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_input.c#L176-L190), [br_private.h](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_private.h#L1147-L1164)).

Lab dưới đây nối camera IP (`192.168.1.40`), đầu ghi hình (NVR, network video recorder, `192.168.1.50`) và laptop (`192.168.1.10`) vào một switch. Switch là Linux bridge có IGMP snooping bật sẵn như mặc định, với địa chỉ quản lý `192.168.1.2`. Đầu ghi tham gia nhóm `239.1.1.1`, rồi camera gửi 5 datagram tới port 5004 của nhóm ba lần: khi chưa có querier, ngay sau khi switch tự làm querier, và 11 s sau. Script đếm số frame switch gửi ra port của đầu ghi và port của laptop. Laptop ghi mọi frame nó nhận vào `laptop.pcap`, bằng chương trình `capture` ở mục 2.1.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# An IP camera streams video to the multicast group 239.1.1.1, and only the video
# recorder (nvr) watches it. The switch, a Linux bridge with IGMP snooping on by
# default, has the management address 192.168.1.2. The camera sends 5 datagrams
# three times: with no querier, right after the switch becomes the querier, and
# 11 s later. The laptop records what reaches it into laptop.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash snoop.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge mcast_snooping 1 mcast_querier 0 mcast_query_use_ifaddr 1
ip -n sw addr add 192.168.1.2/24 dev br0      # queries come from this address
ip -n sw link set br0 address 02:00:00:00:00:02 up
for h in laptop:10 camera:40 nvr:50; do       # name:last byte of the MAC and IP addresses
    quiet ${h%:*}
    ip link add p${h%:*} netns sw type veth peer name eth0 netns ${h%:*}
    ip -n sw link set p${h%:*} master br0 up
    ip -n ${h%:*} link set eth0 address 02:00:00:00:00:${h#*:} up
    ip -n ${h%:*} addr add 192.168.1.${h#*:}/24 dev eth0
done
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 2                                       # the switch finishes its own IGMP reports
sent() { ip -n sw -s link show $1 | awk '/TX:/ { getline; print $2 }'; }   # frames out of a switch port
stream() {
    local n0=$(sent pnvr) l0=$(sent plaptop)
    for i in 1 2 3 4 5; do
        echo "frame $i" | ip netns exec camera socat -u - UDP4-DATAGRAM:239.1.1.1:5004,bind=192.168.1.40:5004,ip-multicast-if=192.168.1.40
    done
    sleep 0.3
    echo "   5 datagrams from the camera: to nvr $(( $(sent pnvr) - n0 )), to laptop $(( $(sent plaptop) - l0 ))"
}

./capture laptop:eth0 15500 laptop.pcap & capture=$!
sleep 0.2
ip netns exec nvr socat -u UDP4-RECV:5004,ip-add-membership=239.1.1.1:eth0 OPEN:/dev/null & member=$!
sleep 2                                       # nvr reports twice, the second time within 1 s
echo "== nvr joins 239.1.1.1, group table of the switch"
bridge -n sw mdb show | sed 's/ *$//; s/^/   /'
echo "== snooping, no querier"
stream
echo "== the switch becomes the querier"
ip -n sw link set br0 type bridge mcast_querier 1
stream
sleep 11                                      # mcast_query_response_interval, 10 s by default
echo "== 11 s later"
stream
wait $capture
kill $member
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash snoop.sh
# -> == nvr joins 239.1.1.1, group table of the switch
# ->    dev br0 port pnvr grp 239.1.1.1 temp
# -> == snooping, no querier
# ->    5 datagrams from the camera: to nvr 5, to laptop 5
# -> == the switch becomes the querier
# ->    5 datagrams from the camera: to nvr 5, to laptop 5
# -> == 11 s later
# ->    5 datagrams from the camera: to nvr 5, to laptop 0
```

</details>

<div align="center">

| Lúc camera gửi | Bảng nhóm | Port của đầu ghi | Port của laptop |
|:---|:---|---:|---:|
| Chưa có querier | `239.1.1.1` ở port `pnvr` | 5 | 5 |
| Vừa bật querier | `239.1.1.1` ở port `pnvr` | 5 | 5 |
| 11 s sau | `239.1.1.1` ở port `pnvr` | 5 | 0 |

</div>

Trong `laptop.pcap`, Wireshark cho thấy cả các message IGMP mà switch đọc:

<p align="center">
  <img src="images/snoop_wireshark.svg" alt="Cửa sổ Wireshark mở laptop.pcap, không filter. Frame 1 và 2 là IGMPv3 Membership Report của 192.168.1.50 xin vào nhóm 239.1.1.1. Frame 3 tới 7 và 9 tới 13 là UDP từ 192.168.1.40 tới 239.1.1.1 port 5004. Frame 8 lúc 2.34 s là IGMPv2 Membership Query, general của 192.168.1.2. Frame 14 lúc 7.09 s là IGMPv2 Membership Report của 192.168.1.50. Khung chi tiết mở IGMP của frame 8: Max Resp Time 10.0 sec, Multicast Address 0.0.0.0">
</p>

Ba điều rút ra:

- **Bảng nhóm có ngay, nhưng chưa được dùng.** Switch thêm đầu ghi vào bảng nhóm ngay từ report đầu tiên (frame 1). Không có querier, switch flood cả report đó lẫn 5 datagram của camera tới laptop (frame 3 tới 7).
- **Querier mới bật chưa có tác dụng.** Query đầu tiên của switch (frame 8) cho các máy 10 s để trả lời. Switch chờ hết 10 s đó, gọi là query response interval, rồi mới dùng bảng nhóm ([br_multicast.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_multicast.c#L4637-L4657), [L4042-L4046](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_multicast.c#L4042-L4046)). Mỗi máy trả lời ở một thời điểm ngẫu nhiên trong 10 s đó, như đầu ghi trả lời sau 4.7 s (frame 14), nên trước lúc hết hạn bảng nhóm có thể còn thiếu thành viên. Trong lúc chờ, laptop vẫn nhận luồng video (frame 9 tới 13).
- **Sau đó chỉ thành viên nhận.** Lô datagram thứ ba không tới laptop, nên laptop không phải xử lý luồng mà nó không cần.

> Mạng có multicast thì phải có querier. Router multicast làm việc đó, còn trong LAN không có router multicast thì bật querier trên một switch. Không có querier, IGMP snooping không giúp gì.

## 4. Store-and-forward và cut-through

Switch có hai cách chuyển một frame. Store-and-forward nhận trọn frame, kiểm FCS, rồi mới gửi đi, nên mỗi chặng tốn thêm thời gian đẩy cả frame lên dây ([packet.md](../../packet/packet.md) mục 2.2). Cut-through bắt đầu gửi ngay khi đọc xong MAC đích, tức sau 14 byte đầu, nên độ trễ thấp hơn.

<div align="center">

| Tiêu chí | Store-and-forward | Cut-through |
|:---|:---|:---|
| Bắt đầu gửi | Sau khi nhận đủ frame | Sau khi đọc xong MAC đích |
| Frame hỏng | Bị bỏ ở switch | Vẫn được chuyển, máy đích mới phát hiện |
| Port ra chậm hơn port vào | Chạy bình thường | Phải quay về store-and-forward |
| Thường gặp ở | Hầu hết switch, mọi bridge phần mềm | Switch độ trễ thấp trong data center |

</div>

Linux bridge luôn là store-and-forward, vì kernel chỉ thấy frame khi card mạng đã nhận trọn nó.

## 5. Sai lầm thường gặp

1. **Tin rằng switch giữ traffic riêng tư.** Unicast tới máy chưa biết bị flood ra mọi port (mục 2.1), và MAC flooding ép switch flood mọi thứ (mục 2.2). Muốn riêng tư thì mã hóa.
2. **Bật IGMP snooping mà không có querier.** Switch vẫn flood multicast ra mọi port (mục 3).
3. **Nghĩ switch chia nhỏ broadcast.** Switch flood broadcast ra mọi port. Muốn chia LAN thì dùng VLAN ([vlan.md](../vlan/vlan.md)) hay router ([router.md](../../router/router.md)).
4. **Nối hai switch bằng hai sợi cáp.** Không có STP, một frame broadcast là đủ tạo bão ([stp.md](../stp/stp.md) mục 2).

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Tạo Linux bridge, gắn port | `ip link add br0 type bridge`, rồi `ip link set eth0 master br0` |
| Xem bảng MAC | `bridge fdb show br br0` |
| Tìm port của một MAC | `bridge fdb get <mac> br br0` |
| Theo dõi bảng MAC thay đổi | `bridge monitor fdb` |
| Ageing time | 300 s mặc định, `ip link set br0 type bridge ageing_time <centi-giây>` |
| Xem bảng nhóm multicast | `bridge mdb show` |
| Cho bridge làm querier | `ip link set br0 type bridge mcast_querier 1` |
| Querier mới bật có tác dụng sau | 10 s, query response interval |

</div>

- Học từ MAC nguồn, chuyển theo MAC đích, flood khi chưa biết.
- Multicast cần IGMP snooping và một querier, thiếu một trong hai là flood.

## 7. Nguồn tham khảo

- IEEE 802.1D-2004, *MAC Bridges*. [standards.ieee.org](https://standards.ieee.org/ieee/802.1D/3387/)
- M. Christensen, K. Kimball, F. Solensky, RFC 4541, *Considerations for Internet Group Management Protocol (IGMP) and Multicast Listener Discovery (MLD) Snooping Switches*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4541)
- B. Cain và cộng sự, RFC 3376, *Internet Group Management Protocol, Version 3*, mục 8. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3376)
- Linux v6.8: [`net/bridge/br_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_input.c#L136), [`net/bridge/br_forward.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_forward.c#L200), [`net/bridge/br_fdb.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_fdb.c#L893), [`net/bridge/br_multicast.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_multicast.c#L4637), [`net/bridge/br_private.h`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_private.h#L1147).
- Tài liệu kernel, [Ethernet Bridging](https://docs.kernel.org/networking/bridge.html).
- Wireshark, [User's Guide](https://www.wireshark.org/docs/wsug_html_chunked/) và [Display Filter Reference: IGMP](https://www.wireshark.org/docs/dfref/i/igmp.html).
- Man page [bridge(8)](https://man7.org/linux/man-pages/man8/bridge.8.html), [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html), [socat(1)](https://man7.org/linux/man-pages/man1/socat.1.html).
