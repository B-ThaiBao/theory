# STP (Spanning Tree Protocol)

> Đọc sau [switch.md](../switch/switch.md). Note này nói về vòng lặp giữa các switch: vì sao một vòng cáp làm hỏng cả LAN, STP chặn vòng lặp thế nào, và vì sao nó chậm khi có sự cố.
>
> Điều đáng ngạc nhiên nhất: frame Ethernet không có TTL. Trong lab ở mục 2, ba switch của một văn phòng nối thành vòng tròn, và một gratuitous ARP duy nhất của laptop tới file server 366 522 lần trong một giây. Nó chỉ dừng khi một link bị cắt. Bật STP thì hết vòng lặp, nhưng khi một link đứt, laptop mất kết nối tới server 51.9 s dù có sẵn đường dự phòng (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15, iputils 20211215 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Switch flood broadcast ra mọi port trừ port nhận, và frame Ethernet không có TTL. Trên một vòng cáp, một frame broadcast chạy mãi và nhân bản. STP cho các switch chọn ra một cây, rồi chặn những port không thuộc cây. Cái giá là thời gian: port mới chờ 30 s, và một link đứt có thể làm mạng mất kết nối khoảng 50 s.

- **Là gì**: giao thức của IEEE 802.1D, theo thuật toán Radia Perlman công bố năm 1985. Các switch trao đổi BPDU (Bridge Protocol Data Unit) để thống nhất một cây bao trùm (spanning tree) mọi switch.
- **Để làm gì**: để nối các switch thành vòng cho có đường dự phòng, mà không sinh ra bão broadcast. Link dự phòng bị chặn, và chỉ mở lại khi một link trong cây đứt.
- **Vì sao chậm**: STP cổ điển dựa vào timer. Một port phải chờ đủ hai giai đoạn 15 s trước khi chuyển frame, để chắc rằng mọi switch đã biết cây mới và không còn vòng tạm thời nào.

## 2. Bão broadcast (broadcast storm)

Người ta hay nối các switch thành vòng để có đường dự phòng: một link đứt thì frame đi đường còn lại. Nhưng frame Ethernet không có TTL như packet IP, và switch flood broadcast ra mọi port trừ port nhận ([switch.md](../switch/switch.md) mục 2.1). Trên một vòng tròn, frame broadcast không bao giờ chết.

Lab dưới đây dựng ba switch của một văn phòng: `core` ở phòng server, `floor1` và `floor2` ở hai tầng. Ba switch nối thành tam giác, với file server (`192.168.1.5`) trên `core` và laptop (`192.168.1.10`) trên `floor1`. Mỗi switch đặt tên port theo switch ở đầu kia, như port `f1` của `core` nối tới `floor1`.

Phần đầu không bật STP. Laptop gửi đúng một gratuitous ARP, như khi nó vừa cắm dây và báo địa chỉ của mình ([arp.md](../arp/arp.md) mục 4). Script đếm số frame laptop và server nhận trong 1 s bằng bộ đếm RX của `ip -s link`, và đo CPU của cả máy. Sau đó nó theo dõi bảng MAC của `core`, rồi bắt 20 ms frame ở server. Chương trình gửi ARP và bắt gói là chương trình `arp` của [arp.md](../arp/arp.md) mục 2. Hai phần sau của script bật STP, và dùng ở mục 3 và 4.

<details>
<summary>Code</summary>

```cpp
// Capture every frame of one interface into a pcap file for tcpdump -r, or send
// one ARP packet. Interfaces are given as namespace:interface.
//   g++ -std=c++17 -O2 -Wall -Wextra arp.cpp -o arp
//   ./arp capture laptop:eth0 3000 laptop.pcap   both directions, for 3000 ms
//   ./arp spoof evil:eth0 192.168.1.10 02:00:00:00:00:10 192.168.1.1
//       tell 192.168.1.10, at 02:00:00:00:00:10, that 192.168.1.1 is at the MAC of evil:eth0
//   ./arp announce srv2:eth0 192.168.1.100
//       tell everyone that 192.168.1.100 is at the MAC of srv2:eth0 (gratuitous ARP)
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int open_on(const std::string& where) {   // a packet socket on namespace:interface
    auto colon = where.find(':');
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex = if_nametoindex(where.substr(colon + 1).c_str());
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);
    close(there);
    close(home);
    return fd;
}

static void capture(const std::string& where, int ms, const char* path) {
    int fd = open_on(where);
    FILE* out = fopen(path, "wb");
    const uint32_t file_header[] = {0xa1b2c3d4, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        static unsigned char frame[65536];
        ssize_t n = recv(fd, frame, sizeof frame, 0);   // outgoing frames come too, like tcpdump
        if (n <= 0) continue;
        timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        const uint32_t record[] = {static_cast<uint32_t>(now.tv_sec), static_cast<uint32_t>(now.tv_nsec / 1000),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}

// One ARP packet from namespace:interface, with the MAC of that interface as the sender.
static void send_arp(const std::string& where, int op, const unsigned char* to, const char* sender_ip,
                     const unsigned char* target_mac, const char* target_ip) {
    int fd = open_on(where);
    ifreq ifr{};
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", where.substr(where.find(':') + 1).c_str());
    ioctl(fd, SIOCGIFHWADDR, &ifr);
    unsigned char f[60] = {};                    // Ethernet header, then a 28-byte ARP packet
    memcpy(f, to, 6);
    memcpy(f + 6, ifr.ifr_hwaddr.sa_data, 6);
    const unsigned char head[] = {0x08, 0x06, 0, 1, 0x08, 0x00, 6, 4, 0, static_cast<unsigned char>(op)};
    memcpy(f + 12, head, sizeof head);           // ARP over Ethernet for IPv4, then the opcode
    memcpy(f + 22, ifr.ifr_hwaddr.sa_data, 6);
    inet_pton(AF_INET, sender_ip, f + 28);
    memcpy(f + 32, target_mac, 6);
    inet_pton(AF_INET, target_ip, f + 38);
    send(fd, f, sizeof f, 0);
}

int main(int argc, char** argv) {
    if (argc == 5 && !strcmp(argv[1], "capture")) capture(argv[2], atoi(argv[3]), argv[4]);
    if (argc == 6 && !strcmp(argv[1], "spoof")) {   // a reply that claims the address of someone else
        unsigned char victim[6];
        sscanf(argv[4], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &victim[0], &victim[1], &victim[2], &victim[3],
               &victim[4], &victim[5]);
        send_arp(argv[2], 2, victim, argv[5], victim, argv[3]);
    }
    if (argc == 4 && !strcmp(argv[1], "announce")) {   // a request for its own address, to everyone
        const unsigned char everyone[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, unknown[6] = {};
        send_arp(argv[2], 1, everyone, argv[3], unknown, argv[3]);
    }
}
```

```bash
#!/bin/bash
# Three office switches in a triangle: core in the server room, floor1 and
# floor2. The laptop is on floor1, the file server on core. First without STP,
# then with the STP of the Linux bridge and its default timers, with core made
# the root by a lower priority. Needs no root:
#   unshare --user --map-root-user --net --mount bash loop.sh
set -eu
export LC_ALL=C                                # '.' as the decimal point in printf and awk
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
build() {                                     # build <stp_state>
    local n=1
    for s in core floor1 floor2; do
        quiet $s
        ip -n $s link add br0 type bridge stp_state $1
        ip -n $s link set br0 address 02:00:00:00:01:0$n up
        n=$((n + 1))
    done
    ip -n core link set br0 type bridge priority 4096   # 32768 by default: core wins the root election
    # each switch names a port after the switch at the other end
    ip link add f1 netns core type veth peer name core netns floor1
    ip link add f2 netns floor1 type veth peer name f1 netns floor2
    ip link add core netns floor2 type veth peer name f2 netns core
    for h in laptop:floor1:10 server:core:05; do # name:switch:last byte of the MAC and IP addresses
        quiet ${h%%:*}
        ip link add p${h%%:*} netns $(echo $h | cut -d: -f2) type veth peer name eth0 netns ${h%%:*}
        ip -n ${h%%:*} link set eth0 address 02:00:00:00:00:${h##*:} up
        ip -n ${h%%:*} addr add 192.168.1.$((10#${h##*:}))/24 dev eth0
    done
    for p in core:f1 core:f2 core:pserver floor1:core floor1:f2 floor1:plaptop floor2:core floor2:f1; do
        ip -n ${p%:*} link set ${p#*:} master br0 up
    done
}
states() {                                    # how many ports are in each STP state
    for s in core floor1 floor2; do bridge -n $s link show; done |
        awk '{ for (i = 1; i < NF; i++) if ($i == "state") n[$(i + 1)]++ }
             END { split("disabled blocking listening learning forwarding", o)
                   for (i = 1; i <= 5; i++) if (n[o[i]]) s = s (s ? "  " : "") o[i] " " n[o[i]]
                   print s }'
}
busy() { awk '/^cpu / { print $2 + $3 + $4 + $7 + $8 }' /proc/stat; }   # all CPUs, in 1/100 s
got() { ip -n $1 -s link show eth0 | awk '/RX:/ { getline; print $2 }'; }   # frames a host has received
timeline() {                                  # timeline <seconds>: print the port states when they change
    local t0=$(date +%s%N) last="" now el
    while el=$(( ($(date +%s%N) - t0) / 100000000 )); [ $el -lt $(( $1 * 10 )) ]; do
        now=$(states)
        [ "$now" != "$last" ] && printf '%4d.%d s  %s\n' $((el / 10)) $((el % 10)) "$now"
        last=$now
        sleep 0.2
    done
}

echo "== no STP: the laptop sends one gratuitous ARP"
build 0
for s in core floor1 floor2; do while bridge -n $s link show | grep -q 'state disabled'; do sleep 0.1; done; done
b0=$(busy); sleep 1
echo "CPU time of all cores in 1 s before it: $(( $(busy) - b0 ))0 ms"
b0=$(busy) l0=$(got laptop) s0=$(got server)
./arp announce laptop:eth0 192.168.1.10
sleep 1
echo "in the 1 s after it: CPU time $(( $(busy) - b0 ))0 ms, frames received by the laptop $(( $(got laptop) - l0 )), by the server $(( $(got server) - s0 ))"
echo "in the next second, core moves the MAC of the laptop to another port" $(timeout 1 bridge -n core monitor fdb 2>/dev/null |
    awk '$1 == "02:00:00:00:00:10" { n++; if (n <= 6) p = p " " $3 } END { print n " times:" p " ..." }')
./arp capture server:eth0 20 storm.pcap
ip -n floor2 link set f1 down                 # cut the loop, or the frame never dies
sleep 0.5
s0=$(got server)
./arp announce laptop:eth0 192.168.1.10
sleep 1
echo "with the link floor1 - floor2 cut, one more gratuitous ARP: frames received by the server $(( $(got server) - s0 ))"
for n in core floor1 floor2 laptop server; do ip netns del $n; done

echo "== STP: hello 2 s, max age 20 s, forward delay 15 s"
build 1
timeline 35
echo "blocking:" $(for s in core floor1 floor2; do bridge -n $s link show |
                   awk -v s=$s '/state blocking/ { sub(/@.*/, "", $2); print s ":" $2 }'; done)
./arp capture server:eth0 3000 stp.pcap & capture=$!
sleep 1
./arp announce laptop:eth0 192.168.1.10   # the capture of the server shows it once
wait $capture

echo "== link core - floor1 goes down while the laptop pings the server every 0.1 s"
ip netns exec laptop ping -D -i 0.1 -c 620 192.168.1.5 > ping.log 2>&1 & pinger=$!
sleep 2
ip -n core link set f1 down
cut=$(date +%s.%N)
timeline 60
wait $pinger || true
awk -v cut=$cut '/bytes from/ { t = substr($1, 2, length($1) - 2) + 0; if (t < cut) before = t; else if (!after) after = t }
                 END { printf "last reply %.1f s before the cut, next one %.1f s after it\n", cut - before, after - cut }' ping.log
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra arp.cpp -o arp
unshare --user --map-root-user --net --mount bash loop.sh
# -> == no STP: the laptop sends one gratuitous ARP
# -> CPU time of all cores in 1 s before it: 450 ms
# -> in the 1 s after it: CPU time 1380 ms, frames received by the laptop 365324, by the server 366522
# -> in the next second, core moves the MAC of the laptop to another port 274369 times: f1 f2 f1 f2 f1 f2 ...
# -> with the link floor1 - floor2 cut, one more gratuitous ARP: frames received by the server 1
# -> == STP: hello 2 s, max age 20 s, forward delay 15 s
# ->    0.0 s  disabled 2  listening 6
# ->    1.0 s  listening 8
# ->    2.9 s  blocking 1  listening 7
# ->   15.1 s  blocking 1  listening 2  learning 5
# ->   16.2 s  blocking 1  learning 7
# ->   30.5 s  blocking 1  learning 2  forwarding 5
# ->   31.6 s  blocking 1  forwarding 7
# -> blocking: floor2:f1
# -> == link core - floor1 goes down while the laptop pings the server every 0.1 s
# ->    0.0 s  disabled 2  blocking 1  forwarding 5
# ->   20.2 s  disabled 2  listening 1  forwarding 5
# ->   35.6 s  disabled 2  learning 1  forwarding 5
# ->   50.8 s  disabled 2  forwarding 6
# -> last reply 0.0 s before the cut, next one 51.9 s after it
```

</details>

Hình dưới vẽ tam giác của lab, khi chưa có STP và khi STP đã chặn một port.

<p align="center">
  <img src="images/loop.svg" alt="Ba switch core, floor1, floor2 nối thành tam giác, server ở core, laptop ở floor1, mỗi port mang tên switch ở đầu kia. Bên trái không có STP: hai bản sao của frame chạy vòng theo hai chiều, server nhận 366 522 bản sao trong 1 s. Bên phải có STP: core là root, port f1 của floor2 bị chặn, cây còn lại không có vòng">
</p>

Mở `storm.pcap` bằng Wireshark thì thấy cơn bão từ phía server:

<p align="center">
  <img src="images/storm_wireshark.svg" alt="Cửa sổ Wireshark mở storm.pcap: 5933 frame trong 20 ms, frame nào cũng là ARP Announcement for 192.168.1.10 từ 02:00:00:00:00:10 tới Broadcast, dài 60 byte, cách nhau vài micro giây. Thanh trạng thái ghi Packets 5933, Displayed 5933">
</p>

Phần đầu của output và capture cho thấy:

- **Một frame thành 366 nghìn bản sao mỗi giây.** Tam giác có hai chiều vòng, nên có đúng hai bản sao chạy mãi. Mỗi lần qua một switch, bản sao lại được flood thêm một bản cho host gắn ở đó. Server nhận 366 522 bản sao, còn laptop nhận lại chính frame nó gửi 365 324 lần. Trong Wireshark, các bản sao giống hệt nhau và cách nhau chỉ vài µs.
- **CPU bận liên tục.** CPU của cả máy tăng từ 450 ms lên 1380 ms trong một giây, tức gần trọn một core chỉ để chuyển hai frame vòng quanh. Trên switch thật, link bị lấp đầy.
- **Bảng MAC hỏng.** `core` thấy MAC của laptop lúc từ port `f1`, lúc từ port `f2`, và sửa bảng 274 369 lần trong giây kế tiếp.
- **Cắt một link là hết.** Sau khi tắt port `f1` của `floor2`, gratuitous ARP kế tiếp tới server đúng một lần.

Tam giác chỉ có hai bản sao vì mỗi switch có đúng hai port nằm trên vòng. Switch có ba port trên vòng thì mỗi bản sao đi vào sinh ra hai bản sao đi ra, và số frame tăng theo cấp số nhân cho tới khi link đầy. Router không gặp chuyện này, vì packet IP có TTL ([router.md](../../router/router.md) mục 2.3).

## 3. Cách STP chọn cây

Các switch trao đổi BPDU 2 s một lần để làm ba việc:

1. Chọn **root bridge**: switch có bridge ID nhỏ nhất. Bridge ID gồm priority, mặc định 32768, rồi tới MAC của switch.
2. Ở mỗi switch còn lại, chọn **root port**: port có đường tới root rẻ nhất.
3. Ở mỗi đoạn cáp, chọn **designated port**: port của switch gần root hơn, nếu ngang nhau thì của switch có ID nhỏ hơn. Port không thuộc hai loại trên bị chặn (blocking).

Port bị chặn vẫn nhận BPDU nhưng không chuyển frame. Trước khi chuyển frame, một port phải qua hai giai đoạn, mỗi giai đoạn dài một forward delay, mặc định 15 s ([br_stp.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp.c#L447-L467), [br_stp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_timer.c#L79-L101)):

<div align="center">

| Trạng thái | Nhận BPDU | Học MAC | Chuyển frame | Kéo dài |
|:---|:---:|:---:|:---:|:---|
| Blocking | có | không | không | Tới khi STP chọn port này |
| Listening | có | không | không | 15 s |
| Learning | có | có | không | 15 s |
| Forwarding | có | có | có | - |

</div>

Linux bridge chạy STP ngay trong kernel khi không có chương trình STP ở user space, và luôn như vậy trong network namespace con ([br_stp_if.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_if.c#L152-L170)). Phần thứ hai của lab bật STP với timer mặc định ([br_device.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_device.c#L530-L533)):

- **`core` là root** vì có priority 4096, nhỏ hơn 32768 mặc định của hai switch kia. Port `f1` của `floor2` bị chặn, vì đoạn `floor1`-`floor2` đã có designated port ở phía `floor1`: hai switch cách root như nhau, và `floor1` có bridge ID nhỏ hơn.
- **Port chỉ chuyển frame sau khoảng 30 s**, kể cả port nối host: 15 s listening rồi 15 s learning. Port cuối cùng sang forwarding ở giây thứ 31.6.
- **Gratuitous ARP của laptop tới server đúng một lần**, là frame 2 trong capture dưới đây.

Capture 3 s ở server sau khi cây đã hội tụ cho thấy BPDU mà `core` gửi ra port của server:

<p align="center">
  <img src="images/bpdu_wireshark.svg" alt="Cửa sổ Wireshark mở stp.pcap: frame 1 và 3 là BPDU STP cách nhau 2 s, Conf. TC + Root = 4096/0/02:00:00:00:01:01 Cost = 0, frame 2 là ARP Announcement for 192.168.1.10. Khung chi tiết mở Spanning Tree Protocol của frame 1: BPDU flags Topology Change, Root Identifier 4096 / 0 / 02:00:00:00:01:01, Root Path Cost 0, Max Age 20, Hello Time 2, Forward Delay 15">
</p>

BPDU mang đủ những gì switch cần để chọn cây: bridge ID của root, chi phí đường tới root, bridge ID của switch gửi, và ba timer. Cờ TC (topology change) bật vì cây vừa đổi: root giữ cờ này 35 s sau mỗi thay đổi ([br_stp.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp.c#L380-L383)). Trong lúc cờ bật, Linux bridge hạ ageing time xuống hai lần forward delay, tức 30 s, để bảng MAC sớm bỏ các port cũ ([L672-L677](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp.c#L672-L677)).

> 30 s chờ ở mỗi port mới là cái giá lớn nhất của STP đối với máy trạm. Máy vừa cắm dây xin DHCP ngay, và có thể hết thời gian chờ trước khi port cho frame đi qua. Boot qua mạng (PXE) hỏng vì cùng lý do. Switch có quản lý cho đánh dấu port nối máy trạm là edge port, Cisco gọi là PortFast, để port đó chuyển frame ngay.

## 4. Hội tụ sau sự cố link

Phần cuối của lab tắt link `core`-`floor1` trong lúc laptop ping server mỗi 0.1 s. Đường dự phòng `floor1`-`floor2`-`core` có sẵn, chỉ cần mở port `f1` của `floor2`. Nhưng `floor2` không mở ngay. `floor1` mất đường tới root nên tự nhận là root, và gửi BPDU kém hơn BPDU cũ. `floor2` bỏ qua BPDU đó cho tới khi thông tin cũ của port hết hạn max age, 20 s ([br_stp.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp.c#L530-L554), [br_stp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_timer.c#L46-L77)). Output cho thấy port đó đi qua các trạng thái sau:

<div align="center">

| Sau khi link đứt | Port `f1` của `floor2` | Lý do |
|:---|:---|:---|
| 0 tới 20.2 s | Blocking | Chờ thông tin cũ hết hạn max age |
| 20.2 tới 35.6 s | Listening | Port vừa được chọn làm designated port |
| 35.6 tới 50.8 s | Learning | Học MAC, chưa chuyển frame |
| Từ 50.8 s | Forwarding | Ping có reply trở lại ở giây thứ 51.9 |

</div>

Một link đứt làm mất kết nối 51.9 s. Khoảng 30 tới 50 s là đặc điểm của STP cổ điển: 30 s cho hai giai đoạn, cộng thêm tới 20 s khi switch phải chờ thông tin cũ hết hạn.

## 5. RSTP và bảo vệ port

RSTP (IEEE 802.1w, nay nằm trong 802.1D-2004) thay các timer bằng một lượt bắt tay giữa hai switch kề nhau, nên port dự phòng mở mà không phải chờ. Kernel Linux chỉ có STP cổ điển. Muốn RSTP thì chạy một chương trình ở user space, và kernel nhường việc chọn cây cho nó qua `/sbin/bridge-stp` ([br_private.h](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_private.h#L54), [br_stp_if.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_if.c#L127-L135)).

Một switch lạ cắm vào mạng có thể phá cây: nếu nó có bridge ID nhỏ hơn, nó thành root và mọi switch tính lại cây. Linux bridge có hai cờ cho mỗi port để chặn việc này (bridge(8)):

<div align="center">

| Cờ | Lệnh | Tác dụng |
|:---|:---|:---|
| BPDU guard | `bridge link set dev p1 guard on` | Port nhận BPDU thì bị tắt. Dùng cho port nối máy trạm |
| Root block | `bridge link set dev p1 root_block on` | Port không bao giờ được làm root port. Dùng cho port nối ra ngoài vùng quản lý |

</div>

Mạng lớn ngày nay còn tránh dựa vào vòng ở tầng 2: chúng chia nhỏ LAN, và để router, vốn có TTL, lo đường dự phòng.

## 6. Sai lầm thường gặp

1. **Nối thêm một dây "dự phòng" giữa hai switch không có STP**, kể cả switch nhỏ không quản lý trên bàn làm việc. Một frame broadcast là đủ để tạo bão (mục 2).
2. **Bật STP mà quên edge port cho máy trạm.** Máy chờ 30 s mới có mạng, nên DHCP và PXE dễ hết thời gian chờ (mục 3).
3. **Trông vào STP cổ điển để chịu lỗi.** Một link đứt làm mất kết nối 30 tới 50 s (mục 4). Dùng RSTP, hoặc lo đường dự phòng ở tầng 3.
4. **Để priority mặc định ở mọi switch.** Root khi đó là switch có MAC nhỏ nhất, có thể là switch yếu nhất ở góc phòng. Đặt priority nhỏ cho switch trung tâm để chọn root có chủ đích (mục 3).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Timer của STP | hello 2 s, max age 20 s, forward delay 15 s |
| Port mới bật | 30 s mới chuyển frame |
| Link đứt | 30 tới 50 s mất kết nối |
| Bật STP trên Linux bridge | `ip link set br0 type bridge stp_state 1` |
| Đặt priority để chọn root | `ip link set br0 type bridge priority 4096` |
| Xem trạng thái các port | `bridge link show` |
| Chặn BPDU ở port máy trạm | `bridge link set dev p1 guard on` |
| Xem BPDU trong Wireshark | filter `stp` |

</div>

- Ethernet không có TTL. Một vòng cáp không có STP là một cơn bão chờ một frame broadcast.
- STP cổ điển an toàn nhưng chậm. RSTP mở port dự phòng mà không chờ timer.

## 8. Nguồn tham khảo

- R. Perlman, "An Algorithm for Distributed Computation of a Spanning Tree in an Extended LAN", SIGCOMM 1985. [doi](https://doi.org/10.1145/319056.319004)
- IEEE 802.1D-2004, *MAC Bridges* (STP, RSTP). [standards.ieee.org](https://standards.ieee.org/ieee/802.1D/3387/)
- Linux v6.8: [`net/bridge/br_stp.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp.c#L380), [`net/bridge/br_stp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_timer.c#L46), [`net/bridge/br_stp_if.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_stp_if.c#L148), [`net/bridge/br_device.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_device.c#L530).
- Tài liệu kernel, [Ethernet Bridging](https://docs.kernel.org/networking/bridge.html).
- Wireshark, [User's Guide](https://www.wireshark.org/docs/wsug_html_chunked/) và [Display Filter Reference: Spanning Tree Protocol](https://www.wireshark.org/docs/dfref/s/stp.html).
- Man page [bridge(8)](https://man7.org/linux/man-pages/man8/bridge.8.html) (`guard`, `root_block`), [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html) (`stp_state`, `priority`).
