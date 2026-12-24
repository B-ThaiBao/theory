# VLAN (Virtual LAN)

> Đọc sau [lan.md](../lan.md) và [switch.md](../switch/switch.md). Note này nói về cách chia một switch thành nhiều LAN: tag 802.1Q, access port và trunk port, và cách các VLAN nói chuyện với nhau qua router.
>
> Điều đáng ngạc nhiên nhất: máy của khách cắm vào cùng hệ thống switch, có địa chỉ trong cùng subnet `192.168.1.0/24` với máy in, mà vẫn không gửi được lệnh in nếu khác VLAN. Trong lab ở mục 3, ARP request của máy khách không bao giờ tới máy in, và lệnh in báo `No route to host` sau 3.1 s.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, socat 1.7.4 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> VLAN chia một switch thành nhiều LAN độc lập: frame, kể cả broadcast, chỉ đi tới các port cùng VLAN. Khi một sợi cáp chở nhiều VLAN, mỗi frame mang số VLAN của nó trong một tag 4 byte. Hai VLAN chỉ nói chuyện được với nhau qua router.

- **Là gì**: một LAN được định nghĩa bằng cấu hình của switch, không bằng dây cáp. Mỗi port thuộc một hay nhiều VLAN, đánh số từ 1 tới 4094 (IEEE 802.1Q).
- **Để làm gì**: để tách máy văn phòng, Wi-Fi khách và camera thành các LAN riêng mà không cần nhiều bộ switch. Broadcast của nhóm này không tới nhóm kia, và mọi traffic giữa các nhóm phải đi qua router, nơi đặt được firewall.
- **Vì sao cần tag**: sợi cáp nối hai switch chở frame của mọi VLAN. Nếu không đánh dấu, switch bên kia không biết một frame thuộc VLAN nào.

## 2. Tag 802.1Q

Khi một sợi cáp chở nhiều VLAN, mỗi frame mang số VLAN của nó trong một tag 4 byte, chèn ngay sau MAC nguồn ([lan.md](../lan.md) mục 2.1):

<div align="center">

| Phần của tag | Số bit | Nội dung |
|:---|---:|:---|
| TPID | 16 | `0x8100`, nằm đúng chỗ của EtherType để card mạng biết frame có tag |
| PCP | 3 | Độ ưu tiên từ 0 tới 7, dùng cho QoS |
| DEI | 1 | Đánh dấu frame được bỏ trước tiên khi nghẽn |
| VID | 12 | Số VLAN, từ 1 tới 4094. Giá trị 0 và 4095 dành riêng |

</div>

Frame dài nhất vì vậy là 1522 byte thay vì 1518. Mỗi port của switch đóng một trong hai vai:

- **Access port** nối tới một máy. Frame ra vào port không có tag, và máy không biết mình ở VLAN nào. Switch gán VLAN của port (PVID, port VLAN ID) cho mọi frame đi vào ([br_vlan.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_vlan.c#L578-L592)), và gỡ tag trước khi gửi frame ra ([L520-L522](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_vlan.c#L520-L522)).
- **Trunk port** nối hai switch với nhau, hay switch với router. Frame giữ tag để bên kia biết nó thuộc VLAN nào. Switch chỉ gửi một frame ra port nào là thành viên của VLAN đó ([L659-L676](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_vlan.c#L659-L676)).

Hình dưới vẽ văn phòng hai tầng của lab ở mục 3. Hai switch nối bằng một trunk, và mỗi switch có một máy ở VLAN 10 của nhân viên, một máy ở VLAN 20 của khách.

<p align="center">
  <img src="images/vlan.svg" alt="Switch sw1 có laptop ở VLAN 10 và máy khách ở VLAN 20, switch sw2 có máy in ở VLAN 10 và TV ở VLAN 20, cả bốn trong 192.168.1.0/24; trunk t1 t2 nối hai switch, ARP request của máy khách đi trên trunk với tag 8100 VID 20, chỉ tới TV và không tới máy in">
</p>

## 3. Cô lập giữa hai VLAN

Script dưới đây dựng đúng hình trên bằng hai Linux bridge có bật `vlan_filtering`. Laptop của nhân viên rồi máy của khách lần lượt gửi lệnh in tới port 9100 của máy in. Với mỗi lần, script đếm số frame `sw2` gửi ra port của máy in và port của TV. Cả bốn máy nằm trong `192.168.1.0/24`, để thấy VLAN tách các máy ở tầng 2, bất kể địa chỉ IP.

Chương trình bắt gói là chương trình `capture` của [switch.md](../switch/switch.md) mục 2.1, ở đây đặt trên port trunk của `sw2`. Kernel đưa frame cho socket mà không kèm tag 802.1Q, và báo tag riêng trong `PACKET_AUXDATA` ([af_packet.c](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L3539-L3546)). Chương trình vì vậy gắn tag trở lại vào frame trước khi ghi file pcap, như libpcap vẫn làm.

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
# Two floors of an office, each with a switch, joined by a trunk that carries
# VLAN 10 for staff and VLAN 20 for guests. Floor 1 has the laptop of an employee
# (VLAN 10) and the laptop of a guest (VLAN 20), floor 2 the printer (VLAN 10)
# and the TV of the meeting room (VLAN 20). All four are in 192.168.1.0/24. The
# trunk port of sw2 records every frame into trunk.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash vlan.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
for s in sw1 sw2; do
    quiet $s
    ip -n $s link add br0 type bridge vlan_filtering 1 vlan_default_pvid 0
    ip -n $s link set br0 up
done
ip link add t1 netns sw1 type veth peer name t2 netns sw2
for t in sw1:t1 sw2:t2; do                    # trunk port: frames of both VLANs keep their tag
    ip -n ${t%:*} link set ${t#*:} master br0 up
    bridge -n ${t%:*} vlan add dev ${t#*:} vid 10
    bridge -n ${t%:*} vlan add dev ${t#*:} vid 20
done
host() {                                      # host <name> <switch> <VLAN> <last byte of the MAC and IP addresses>
    quiet $1
    ip link add p$1 netns $2 type veth peer name eth0 netns $1
    ip -n $2 link set p$1 master br0 up
    bridge -n $2 vlan add dev p$1 vid $3 pvid untagged   # access port: untagged on the host side
    ip -n $1 link set eth0 address 02:00:00:00:00:$4 up
    ip -n $1 addr add 192.168.1.$4/24 dev eth0
}
host laptop sw1 10 10
host guest sw1 20 30
host printer sw2 10 20
host tv sw2 20 40
for s in sw1 sw2; do                          # a port works once the bridge sees its carrier
    while bridge -n $s link show | grep -q 'state disabled'; do sleep 0.1; done
done
ip netns exec printer socat -u TCP-LISTEN:9100,fork,reuseaddr OPEN:/dev/null & printer=$!
sleep 0.3
sent() { ip -n sw2 -s link show $1 | awk '/TX:/ { getline; print $2 }'; }   # frames out of a port of sw2
print_from() {
    local p0=$(sent pprinter) v0=$(sent ptv) t0=$(date +%s%N) out
    out=$(echo "page 1" | ip netns exec $1 socat -u - TCP:192.168.1.20:9100 2>&1) && out="printed" || out=${out##*: }
    echo "   $out after $(( ($(date +%s%N) - t0) / 1000000 )) ms"
    echo "   frames out of sw2 meanwhile: to the printer $(( $(sent pprinter) - p0 )), to the TV $(( $(sent ptv) - v0 ))"
}

echo "== VLANs of the ports on sw1"
bridge -n sw1 vlan show | sed 's/ *$//'
./capture sw2:t2 4500 trunk.pcap & capture=$!
sleep 0.2
echo "== the laptop prints to 192.168.1.20"
print_from laptop
echo "== the guest prints to 192.168.1.20"
print_from guest
wait $capture
kill $printer
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash vlan.sh
# -> == VLANs of the ports on sw1
# -> port              vlan-id
# -> t1                10
# ->                   20
# -> plaptop           10 PVID Egress Untagged
# -> pguest            20 PVID Egress Untagged
# -> == the laptop prints to 192.168.1.20
# ->    printed after 7 ms
# ->    frames out of sw2 meanwhile: to the printer 6, to the TV 0
# -> == the guest prints to 192.168.1.20
# ->    No route to host after 3117 ms
# ->    frames out of sw2 meanwhile: to the printer 0, to the TV 3
```

</details>

Mở `trunk.pcap` bằng Wireshark, rồi thêm cột VLAN: chuột phải vào dòng `ID` của 802.1Q trong khung chi tiết, chọn Apply as Column. Hình dưới vẽ lại cửa sổ đó:

<p align="center">
  <img src="images/vlan_wireshark.svg" alt="Cửa sổ Wireshark mở trunk.pcap, không filter, có thêm cột VLAN. Frame 1 tới 10 ở VLAN 10: ARP giữa 192.168.1.10 và 192.168.1.20 rồi lệnh in TCP tới port 9100. Frame 11, 12, 13 ở VLAN 20, cách nhau khoảng 1 s: Who has 192.168.1.20? Tell 192.168.1.30, không có reply. Khung chi tiết mở frame 11: Ethernet II có Type 802.1Q Virtual LAN 0x8100, 802.1Q Virtual LAN có ID 20">
</p>

Ba điều rút ra:

- **Trên trunk, mỗi frame mang số VLAN của nó.** Frame của laptop và máy in mang tag VLAN 10 (frame 1 tới 10), còn ARP request của máy khách mang tag VLAN 20 (frame 11 tới 13). Tag làm frame dài thêm 4 byte: ARP request dài 46 byte trên trunk, so với 42 byte trong `pc.pcap` ở [switch.md](../switch/switch.md) mục 2.1.
- **Cùng subnet vẫn không thấy nhau.** Laptop in xong sau 7 ms, và lúc đó `sw2` không gửi frame nào ra port của TV. Máy khách nhận `No route to host` sau 3.1 s: `sw2` gửi cả 3 ARP request của nó ra port của TV, và không gửi frame nào ra port của máy in ([arp.md](../arp/arp.md) mục 3).
- **Máy không biết mình ở VLAN nào.** Interface `eth0` của bốn máy không có cấu hình VLAN nào. Chỉ port của switch quyết định, nên laptop của khách cắm vào port của nhân viên là vào VLAN 10.

## 4. Định tuyến giữa các VLAN

Hai VLAN là hai LAN, nên traffic giữa chúng phải qua router ([router.md](../../router/router.md)). Mỗi VLAN thường là một subnet riêng, và router là gateway của từng subnet ([subnet.md](../subnet/subnet.md) mục 3). Có hai cách nối router vào các VLAN:

- **Router-on-a-stick**: router có một cổng nối vào trunk, với mỗi VLAN một interface con. Trên Linux, interface con là `ip link add link eth0 name eth0.10 type vlan id 10`. Một packet từ VLAN 10 sang VLAN 20 đi qua trunk hai lần: tới router với tag 10, rồi quay về với tag 20. Trunk vì vậy dễ thành nút cổ chai.
- **Switch tầng 3**: switch tự route giữa các VLAN bằng phần cứng, nên packet không phải ra trunk rồi quay về. Đây là cách phổ biến trong mạng văn phòng lớn.

> Router giữa các VLAN là nơi tự nhiên để đặt firewall. Wi-Fi khách chỉ được ra Internet, camera chỉ được nói chuyện với máy ghi hình. Các luật đó chỉ có tác dụng khi mọi traffic giữa hai nhóm buộc phải đi qua router.

## 5. Sai lầm thường gặp

1. **Nghĩ cùng switch hay cùng subnet là cùng LAN.** VLAN tách được hai máy cùng subnet, trên cùng hệ thống switch (mục 3).
2. **Đặt hai VLAN vào cùng một subnet.** Máy hai bên tưởng nhau ở cùng LAN và hỏi ARP trực tiếp, nên không bao giờ đi qua router. Mỗi VLAN một subnet.
3. **Quên thêm VLAN vào trunk.** Switch chỉ gửi frame ra port là thành viên của VLAN đó, nên VLAN thiếu trên trunk không sang được switch bên kia (mục 2).
4. **Dồn mọi traffic giữa VLAN qua một trunk tới router.** Mỗi packet đi trunk hai lần (mục 4). Khi traffic lớn, dùng switch tầng 3.

## 6. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Tag VLAN | 4 byte sau MAC nguồn, TPID `0x8100`, VID 12 bit |
| Số VLAN dùng được | 1 tới 4094 |
| Frame dài nhất khi có tag | 1522 byte |
| Bật VLAN trên Linux bridge | `ip link add br0 type bridge vlan_filtering 1` |
| Access port | `bridge vlan add dev plaptop vid 10 pvid untagged` |
| Trunk port | `bridge vlan add dev t1 vid 10`, mỗi VLAN một lệnh |
| Xem VLAN của các port | `bridge vlan show` |
| Interface con cho router | `ip link add link eth0 name eth0.10 type vlan id 10` |
| Lọc theo VLAN trong Wireshark | `vlan.id == 20` |

</div>

- Access port: không tag, một VLAN. Trunk port: có tag, nhiều VLAN.
- Một VLAN, một subnet, và router ở giữa.

## 7. Nguồn tham khảo

- IEEE 802.1Q-2022, *Bridges and Bridged Networks*. [standards.ieee.org](https://standards.ieee.org/ieee/802.1Q/10323/)
- Linux v6.8: [`net/bridge/br_vlan.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_vlan.c#L534), [`net/bridge/br_forward.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_forward.c#L21), [`net/packet/af_packet.c`](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L3539).
- Tài liệu kernel, [Ethernet Bridging](https://docs.kernel.org/networking/bridge.html).
- Wireshark, [User's Guide](https://www.wireshark.org/docs/wsug_html_chunked/) và [Display Filter Reference: 802.1Q Virtual LAN](https://www.wireshark.org/docs/dfref/v/vlan.html).
- Man page [bridge(8)](https://man7.org/linux/man-pages/man8/bridge.8.html) (`bridge vlan`), [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html) (`type vlan`, `vlan_filtering`).
