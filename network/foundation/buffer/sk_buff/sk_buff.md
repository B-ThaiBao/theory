# sk_buff (socket buffer)

> Đọc sau [buffer.md](../buffer.md), note giải thích vì sao kernel cần một cấu trúc riêng cho packet. Note này mổ cấu trúc của Linux và đo nó trên kernel đang chạy.
>
> Điều đáng ngạc nhiên nhất: một datagram UDP 1 byte chiếm 896 byte trong bộ đệm nhận của socket, vì kernel tính cả descriptor lẫn vùng nhớ đã cấp. Bộ đệm mặc định 208 KiB vì vậy chỉ giữ được 238 datagram như thế (mục 6). Socket nhận uevent của MDD bị giới hạn bởi đúng phép tính này (mục 8.1).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8.0-40 x86-64, g++ 11.4, glibc 2.35 và bpftool 7.4. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Mỗi packet trong kernel Linux là một `struct sk_buff`: một descriptor 232 byte trỏ vào một vùng nhớ gọi là head. Head chừa sẵn chỗ trống phía trước để các tầng ghi header mà không chép dữ liệu. Cuối head là `skb_shared_info`, nơi giữ danh sách page cho phần dữ liệu không vừa trong head.

- **Là gì**: cấu trúc mà mọi tầng của stack mạng Linux dùng để giữ một packet, từ socket xuống tới driver. Tên đầy đủ là socket buffer, thường gọi tắt là skb.
- **Để làm gì**: để chuyền packet qua các tầng bằng con trỏ. Thêm header bằng `skb_push`, bỏ header bằng `skb_pull`, chia sẻ bằng `skb_clone`, và mang metadata như trạng thái checksum đi theo packet.
- **Vì sao kỹ sư user space cần biết**: nhiều hành vi thấy được đến từ nó. Bộ đệm socket đầy nhanh hơn số byte nhận được. `tcpdump` thấy checksum sai và gói lớn hơn MTU. Một socket netlink mất uevent khi `SO_RCVBUF` nhỏ.

## 2. Cấu trúc

### 2.1. Descriptor và vùng head

Một skb gồm hai khối nhớ cấp riêng. Descriptor `struct sk_buff` lấy từ slab cache `skbuff_head_cache`. Vùng head chứa dữ liệu liền mạch, và cuối vùng là `struct skb_shared_info`. Kernel của Ubuntu bật `CONFIG_DEBUG_INFO_BTF`, nên có BTF: bảng mô tả kiểu dữ liệu của chính kernel, đọc được ở `/sys/kernel/btf/vmlinux` mà không cần root. Chương trình dưới đây biên dịch với header sinh ra từ BTF đó, rồi in kích thước và offset thật của các field quan trọng.

<details>
<summary>Code</summary>

```c
// Print the layout of struct sk_buff on the running kernel, read from its BTF.
//   bpftool btf dump file /sys/kernel/btf/vmlinux format c > vmlinux.h
//   gcc -O2 -w skb_layout.c -o skb_layout && ./skb_layout
#include "vmlinux.h"

int printf(const char *fmt, ...);

#define FIELD(t, f) printf("  %-16s offset %3lu  size %2lu\n", #f, \
    (unsigned long)__builtin_offsetof(struct t, f), (unsigned long)sizeof(((struct t *)0)->f))

int main(void)
{
    printf("struct sk_buff: %lu bytes\n", (unsigned long)sizeof(struct sk_buff));
    FIELD(sk_buff, next);
    FIELD(sk_buff, sk);
    FIELD(sk_buff, dev);
    FIELD(sk_buff, cb);
    FIELD(sk_buff, len);
    FIELD(sk_buff, data_len);
    FIELD(sk_buff, protocol);
    FIELD(sk_buff, tail);
    FIELD(sk_buff, end);
    FIELD(sk_buff, head);
    FIELD(sk_buff, data);
    FIELD(sk_buff, truesize);
    FIELD(sk_buff, users);
    printf("struct skb_shared_info: %lu bytes\n", (unsigned long)sizeof(struct skb_shared_info));
    FIELD(skb_shared_info, nr_frags);
    FIELD(skb_shared_info, gso_size);
    FIELD(skb_shared_info, frag_list);
    FIELD(skb_shared_info, dataref);
    FIELD(skb_shared_info, frags);
    printf("one frag (skb_frag_t): %lu bytes\n", (unsigned long)sizeof(skb_frag_t));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
bpftool btf dump file /sys/kernel/btf/vmlinux format c > vmlinux.h
gcc -O2 -w skb_layout.c -o skb_layout && ./skb_layout
# -> struct sk_buff: 232 bytes
# ->   next             offset   0  size  8
# ->   sk               offset  24  size  8
# ->   dev              offset  16  size  8
# ->   cb               offset  40  size 48
# ->   len              offset 112  size  4
# ->   data_len         offset 116  size  4
# ->   protocol         offset 180  size  2
# ->   tail             offset 188  size  4
# ->   end              offset 192  size  4
# ->   head             offset 200  size  8
# ->   data             offset 208  size  8
# ->   truesize         offset 216  size  4
# ->   users            offset 220  size  4
# -> struct skb_shared_info: 320 bytes
# ->   nr_frags         offset   2  size  1
# ->   gso_size         offset   4  size  2
# ->   frag_list        offset   8  size  8
# ->   dataref          offset  32  size  4
# ->   frags            offset  48  size 272
# -> one frag (skb_frag_t): 16 bytes
```

</details>

<div align="center">

| Field | Offset | Ý nghĩa |
|:---|---:|:---|
| `head`, `data` | 200, 208 | Con trỏ 8 byte: đầu vùng head, và đầu phần dữ liệu đang dùng |
| `tail`, `end` | 188, 192 | Offset 4 byte tính từ `head`: cuối dữ liệu, và cuối vùng dùng được |
| `len`, `data_len` | 112, 116 | Tổng số byte của packet, và số byte nằm ngoài head |
| `truesize` | 216 | Số byte bộ nhớ tính cho socket đang giữ skb (mục 6) |
| `users` | 220 | Số chỗ đang giữ descriptor này |
| `cb[48]` | 40 | Vùng riêng cho tầng đang giữ skb. TCP cất sequence number ở đây |
| `dev`, `sk` | 16, 24 | Interface và socket của packet |
| `protocol` | 180 | EtherType, dùng để chọn tầng trên khi nhận |

</div>

`tail` và `end` là offset 4 byte chứ không phải con trỏ. Trên máy 64 bit, kernel bật `NET_SKBUFF_DATA_USES_OFFSET` để tiết kiệm 8 byte mỗi skb ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L691)). Hình dưới vẽ một skb chở một segment TCP 1448 byte lúc tới driver, với số đo của kernel này.

<p align="center">
  <img src="images/skb_layout.svg" alt="Descriptor sk_buff 232 byte trỏ vào vùng head 640 byte: 254 byte headroom, 66 byte header, rồi skb_shared_info 320 byte; frags[0] trỏ tới page chứa 1448 byte dữ liệu">
</p>

### 2.2. skb_shared_info

`skb_shared_info` nằm ngay sau `end`, trong cùng vùng head ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L581)). Nó dài 320 byte và giữ những thứ mà mọi bản clone của skb dùng chung:

- `frags[17]`: tối đa 17 mảnh dữ liệu nằm trong page, mỗi mảnh 16 byte gồm page, offset và độ dài. Con số 17 đến từ `CONFIG_MAX_SKB_FRAGS` của kernel Ubuntu.
- `frag_list`: một chuỗi skb khác nối tiếp phần dữ liệu, dùng khi GRO gộp packet hay khi ráp lại fragment IP.
- `gso_size`, `gso_segs`: kích thước và số segment khi một skb chở nhiều segment (mục 4).
- `dataref`: số descriptor đang dùng chung vùng head này (mục 7).

> Vì `skb_shared_info` nằm trong mọi vùng head, mỗi skb trả thêm 320 byte, kể cả skb chỉ chở 1 byte dữ liệu. Đó là một phần của con số 896 ở mục 6.

## 3. Thêm và bỏ header

Bốn thao tác đổi bốn con trỏ, và không thao tác nào chép dữ liệu:

<div align="center">

| Hàm | Làm gì | Ví dụ trong Linux v6.8 |
|:---|:---|:---|
| `skb_reserve(skb, n)` | Dời `data` và `tail` về sau `n` byte để chừa headroom, khi skb còn rỗng | TCP chừa `MAX_TCP_HEADER` là 320 byte ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L884)) |
| `skb_put(skb, n)` | Nới `tail` thêm `n` byte để ghi dữ liệu vào cuối | Driver chép frame nhận được vào skb mới (mục 8.2) |
| `skb_push(skb, n)` | Lùi `data` `n` byte để ghi header phía trước | TCP, IP rồi Ethernet lần lượt ghi header khi gửi |
| `skb_pull(skb, n)` | Tiến `data` `n` byte để bỏ qua header đã đọc | Ethernet rồi IP lần lượt bỏ header khi nhận |

</div>

Hình dưới vẽ con trỏ `data` của segment TCP ở mục 2.1 qua từng bước. Khi gửi, [`__tcp_transmit_skb`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1364) ghi 32 byte header TCP, [`__ip_queue_xmit`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L509) ghi 20 byte IP, và [`eth_header`](https://github.com/torvalds/linux/blob/v6.8/net/ethernet/eth.c#L83) ghi 14 byte Ethernet. Khi nhận, [`eth_type_trans`](https://github.com/torvalds/linux/blob/v6.8/net/ethernet/eth.c#L165) và [`ip_local_deliver_finish`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_input.c#L230) làm ngược lại bằng `skb_pull`.

<p align="center">
  <img src="images/skb_pushpull.svg" alt="Khi gửi, headroom 320 byte giảm dần còn 288, 268, 254 byte khi TCP, IP, Ethernet ghi header; khi nhận, con trỏ data tiến qua header Ethernet rồi IP">
</p>

TCP chừa 320 byte headroom trong khi header thật chỉ có 66 byte. Phần dư dành cho các header có thể thêm sau, như header của tunnel. `MAX_TCP_HEADER` bằng 128 cộng `MAX_HEADER`, và `MAX_HEADER` đã cộng sẵn 48 byte khi kernel có tunnel IPIP, GRE hay SIT ([tcp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L57), [netdevice.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/netdevice.h#L158-L175)).

> Khi headroom không đủ, `skb_push` không tự nới: nó gọi `skb_under_panic` và làm kernel dừng. Code muốn thêm header phải gọi `skb_cow_head` trước. Hàm này cấp vùng head mới và chép dữ liệu sang khi thiếu chỗ ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L3628)). Vì thế device tunnel khai báo `needed_headroom`, để stack chừa đủ chỗ ngay từ đầu.

## 4. Dữ liệu không nằm liền

Một skb chỉ giữ phần đầu packet trong head. Phần còn lại nằm trong `frags` hoặc `frag_list`, và `data_len` đếm số byte đó. `skb_headlen()` bằng `len` trừ `data_len`. Khi `data_len` lớn hơn 0, skb là nonlinear ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L2408-L2416)).

Ba chỗ skb nonlinear xuất hiện thường xuyên:

<div align="center">

| Chỗ | Head chứa gì | Phần còn lại ở đâu |
|:---|:---|:---|
| TCP gửi | Chỉ header | `tcp_sendmsg_locked` chép dữ liệu user vào page fragment rồi gắn vào `frags` ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L1179-L1216)) |
| UDP với `UDP_SEGMENT` | Header của segment đầu | Dữ liệu cả 32 datagram nằm trong `frags`, vì `__ip_append_data` chuyển sang chế độ page khi có `gso_size` ([ip_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L983)) |
| GRO khi nhận | Header của segment đầu | Payload của các segment gộp vào, trong `frags` hoặc `frag_list` |

</div>

Một skb có `gso_size` khác 0 chở nhiều segment, và chỉ bị cắt ở sát driver hoặc trong card mạng. Lab ở [buffer.md](../buffer.md) mục 5 đếm được: 2 triệu datagram gửi bằng `UDP_SEGMENT` tới driver dưới dạng 62 500 skb. Super-packet 65226 byte ở [tcp-ip.md](../../model/tcp-ip/tcp-ip.md) mục 7.2 cũng là một skb như vậy.

> Code đọc skb không được giả định cả packet nằm sau `skb->data`. Header có thể nằm vắt qua ranh giới giữa head và `frags`. Code kernel và chương trình eBPF dùng `pskb_may_pull` hoặc `skb_header_pointer` để chắc phần cần đọc đã nằm liền.

## 5. Metadata

Descriptor mang theo những gì các tầng cần biết về packet mà không phải đọc lại header:

<div align="center">

| Field | Chứa gì | Ai dùng |
|:---|:---|:---|
| `protocol` | EtherType | Tách gói ở tầng link ([tcp-ip.md](../../model/tcp-ip/tcp-ip.md) mục 4.1) |
| `dev`, `skb_iif` | Interface gửi, interface nhận | Routing, firewall, `SO_BINDTODEVICE` |
| `ip_summed`, `csum_start`, `csum_offset` | Trạng thái checksum | Card mạng, tầng nhận |
| `mark` | Số do iptables hay `SO_MARK` gắn vào | Policy routing, qdisc |
| `priority` | Mức ưu tiên | Qdisc chọn hàng đợi |
| `tstamp` | Thời điểm gửi hoặc nhận | `SO_TIMESTAMP`, pacing của TCP |
| `hash` | Hash của luồng | RPS, RFS chọn CPU xử lý |
| `cb[48]` | Dữ liệu riêng của tầng đang giữ skb | TCP cất sequence number và cờ |

</div>

`ip_summed` có bốn giá trị ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L246-L249)):

- `CHECKSUM_NONE`: checksum đã nằm sẵn trong packet khi gửi. Khi nhận, card mạng chưa kiểm gì.
- `CHECKSUM_UNNECESSARY`: khi nhận, card mạng đã kiểm và checksum đúng.
- `CHECKSUM_COMPLETE`: khi nhận, card mạng tính tổng của cả packet và để trong `csum`.
- `CHECKSUM_PARTIAL`: khi gửi, checksum chưa tính xong. Ai đó phía dưới phải tính từ `csum_start` và ghi vào `csum_offset`.

User space đọc được trạng thái này. `AF_PACKET` báo nó kèm mỗi frame trong `PACKET_AUXDATA`: `TP_STATUS_CSUMNOTREADY` khi skb là `CHECKSUM_PARTIAL` ([af_packet.c](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L3525-L3531)). Chương trình dưới đây bắt mọi frame trên một interface veth trong lúc chạy `ping` và gửi một chuỗi qua TCP, rồi in cờ đó.

<details>
<summary>Code</summary>

```cpp
// Read one piece of sk_buff metadata from user space: the checksum state
// (skb->ip_summed) that AF_PACKET reports with each frame in PACKET_AUXDATA.
//   g++ -std=c++17 -O2 -Wall -Wextra csum_state.cpp -o csum_state
//   ./csum_state c0
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <cstdint>
#include <cstdio>

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    sockaddr_ll a{};
    a.sll_family = AF_PACKET;
    a.sll_protocol = htons(ETH_P_ALL);
    a.sll_ifindex = if_nametoindex(argv[1]);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    int on = 1;
    setsockopt(fd, SOL_PACKET, PACKET_AUXDATA, &on, sizeof on);

    pollfd p{fd, POLLIN, 0};
    while (poll(&p, 1, 2000) > 0) {             // stop after 2 s of silence
        uint8_t f[2048];
        char ctl[CMSG_SPACE(sizeof(tpacket_auxdata))];
        sockaddr_ll from{};
        iovec iov{f, sizeof f};
        msghdr m{&from, sizeof from, &iov, 1, ctl, sizeof ctl, 0};
        ssize_t n = recvmsg(fd, &m, 0);
        auto* aux = reinterpret_cast<tpacket_auxdata*>(CMSG_DATA(CMSG_FIRSTHDR(&m)));
        unsigned type = f[12] << 8 | f[13];
        const char* what = type == ETH_P_ARP ? "ARP" : f[23] == 1 ? "ICMP" : f[23] == 6 ? "TCP" : "other";
        printf("%-3s %-5s %4zd B  %s\n", from.sll_pkttype == PACKET_OUTGOING ? "out" : "in", what, n,
               aux->tp_status & TP_STATUS_CSUMNOTREADY ? "TP_STATUS_CSUMNOTREADY"
               : aux->tp_status & TP_STATUS_CSUM_VALID ? "TP_STATUS_CSUM_VALID" : "-");
    }
}
```

```bash
#!/bin/bash
# Which frames leave and arrive with their checksum still to be computed.
#   unshare --user --map-root-user --net --mount bash csum_state.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in c s; do
    ip netns add $n; ip -n $n link set lo up
    ip netns exec $n sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
done
ip link add c0 netns c type veth peer name s0 netns s
ip -n c addr add 10.0.1.2/24 dev c0; ip -n c link set c0 up
ip -n s addr add 10.0.1.3/24 dev s0; ip -n s link set s0 up
ip netns exec s socat -u TCP-LISTEN:5001,reuseaddr /dev/null &
sleep 0.5
ip netns exec c ./csum_state c0 & sleep 0.5
ip netns exec c ping -c1 -q 10.0.1.3 >/dev/null
echo hello | ip netns exec c socat -u - TCP:10.0.1.3:5001
wait %2
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra csum_state.cpp -o csum_state
unshare --user --map-root-user --net --mount bash csum_state.sh
# -> out ARP     42 B  -
# -> in  ARP     42 B  -
# -> out ICMP    98 B  -
# -> in  ICMP    98 B  -
# -> out TCP     74 B  TP_STATUS_CSUMNOTREADY
# -> in  TCP     74 B  TP_STATUS_CSUMNOTREADY
# -> out TCP     66 B  TP_STATUS_CSUMNOTREADY
# -> out TCP     72 B  TP_STATUS_CSUMNOTREADY
# -> in  TCP     66 B  TP_STATUS_CSUMNOTREADY
# -> out TCP     66 B  TP_STATUS_CSUMNOTREADY
# -> in  TCP     66 B  TP_STATUS_CSUMNOTREADY
# -> out TCP     66 B  TP_STATUS_CSUMNOTREADY
```

</details>

Mọi frame TCP mang `TP_STATUS_CSUMNOTREADY`, ở cả hai chiều. ARP không có checksum, còn ICMP được tính bằng phần mềm ngay khi tạo, nên hai loại đó không có cờ. Gốc của cờ nằm ở chỗ cấp phát: `tcp_stream_alloc_skb` đặt `ip_summed = CHECKSUM_PARTIAL` cho mọi skb dữ liệu TCP ([tcp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L872-L885)). Veth không tính checksum và đưa nguyên skb sang namespace bên kia. Đó là lý do field checksum trong bản bắt ở [tcp-ip.md](../../model/tcp-ip/tcp-ip.md) mục 3.1 chỉ là tổng của pseudo-header.

## 6. Bộ nhớ và truesize

Socket không đếm byte dữ liệu mà đếm `truesize`: bộ nhớ thật mà skb chiếm. Kernel tính nó bằng `SKB_TRUESIZE` ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L271)) lúc dựng skb ([skbuff.c](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L345-L353)):

$$
\text{truesize} = \text{head} + \text{align}_{64}(232) = \text{head} + 256
$$

Trong đó head là cả vùng đã cấp, gồm 320 byte `skb_shared_info`. Head nhỏ lấy từ một cache riêng 640 byte, `skb_small_head_cache`. Head lớn hơn thì cấp bằng kmalloc, nên bị làm tròn lên lũy thừa của 2 ([skbuff.c](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L98-L110), [kmalloc_reserve](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L550-L577)).

Chương trình dưới đây gửi 1000 datagram UDP cùng kích thước tới một socket loopback không đọc, rồi hỏi kernel đã tính bao nhiêu bằng `SO_MEMINFO`. Nó chạy được ngay, không cần namespace.

<details>
<summary>Code</summary>

```cpp
// What a UDP datagram really costs in a receive buffer: send 1000 datagrams of
// one size to a socket that does not read, then ask the kernel what it charged.
//   g++ -std=c++17 -O2 -Wall -Wextra truesize.cpp -o truesize && ./truesize
#include <arpa/inet.h>
#include <linux/sock_diag.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <vector>

int main() {
    for (int size : {1, 100, 500, 1000, 1400, 4000, 16000}) {
        int rx = socket(AF_INET, SOCK_DGRAM, 0), tx = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t al = sizeof a;
        bind(rx, reinterpret_cast<sockaddr*>(&a), al);            // port 0: any free port
        getsockname(rx, reinterpret_cast<sockaddr*>(&a), &al);
        std::vector<char> buf(size, 'x');
        for (int i = 0; i < 1000; i++)
            sendto(tx, buf.data(), size, 0, reinterpret_cast<sockaddr*>(&a), al);

        unsigned int mem[SK_MEMINFO_VARS];
        socklen_t ml = sizeof mem;
        getsockopt(rx, SOL_SOCKET, SO_MEMINFO, mem, &ml);
        int queued = 0;
        while (recv(rx, buf.data(), size, MSG_DONTWAIT) > 0) queued++;
        printf("payload %5d B: queued %4d, rmem_alloc %6u B, %5u B each, rcvbuf %u, drops %u\n",
               size, queued, mem[SK_MEMINFO_RMEM_ALLOC], mem[SK_MEMINFO_RMEM_ALLOC] / queued,
               mem[SK_MEMINFO_RCVBUF], mem[SK_MEMINFO_DROPS]);
        close(rx);
        close(tx);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra truesize.cpp -o truesize && ./truesize
# -> payload     1 B: queued  238, rmem_alloc 213248 B,   896 B each, rcvbuf 212992, drops 762
# -> payload   100 B: queued  238, rmem_alloc 213248 B,   896 B each, rcvbuf 212992, drops 762
# -> payload   500 B: queued  167, rmem_alloc 213760 B,  1280 B each, rcvbuf 212992, drops 833
# -> payload  1000 B: queued   93, rmem_alloc 214272 B,  2304 B each, rcvbuf 212992, drops 907
# -> payload  1400 B: queued   93, rmem_alloc 214272 B,  2304 B each, rcvbuf 212992, drops 907
# -> payload  4000 B: queued   26, rmem_alloc 219648 B,  8448 B each, rcvbuf 212992, drops 974
# -> payload 16000 B: queued   13, rmem_alloc 216320 B, 16640 B each, rcvbuf 212992, drops 987
```

</details>

<div align="center">

| Dữ liệu mỗi datagram | Head được cấp | truesize | Datagram giữ được trong 208 KiB |
|---:|:---|---:|---:|
| 1 B, 100 B | 640 B từ `skb_small_head_cache` | 896 B | 238 |
| 500 B | kmalloc 1 KiB | 1280 B | 167 |
| 1000 B, 1400 B | kmalloc 2 KiB | 2304 B | 93 |
| 4000 B | kmalloc 8 KiB | 8448 B | 26 |
| 16000 B | 16 KiB | 16640 B | 13 |

</div>

UDP bỏ datagram mới khi `rmem_alloc` đã vượt `rcvbuf` ([udp.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1502-L1504)). Datagram 1 byte vì vậy cần 896 byte chỗ trống, và datagram 4000 byte cần hơn gấp đôi kích thước của nó, do bị làm tròn lên 8 KiB.

> `setsockopt(SO_RCVBUF, n)` đặt bộ đệm thành `2n`, chính là để chừa chỗ cho phần overhead này ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L957-L975)). Giá trị `n` bị chặn ở `net.core.rmem_max`, mặc định 212992. Muốn vượt mức đó phải dùng `SO_RCVBUFFORCE`, và cần `CAP_NET_ADMIN`.

## 7. Clone và copy

Có ba cách nhân một skb, khác nhau ở phần nào được chép:

<div align="center">

| Hàm | Descriptor | Vùng head | `frags` | Dùng khi |
|:---|:---|:---|:---|:---|
| `skb_clone` | Mới | Dùng chung, `dataref` tăng | Dùng chung | Chỉ đọc packet, như `tcpdump` |
| `pskb_copy` | Mới | Chép | Dùng chung | Cần sửa header, giữ nguyên payload |
| `skb_copy` | Mới | Chép | Chép vào head mới | Cần sửa cả packet |

</div>

Hai bộ đếm tham chiếu khác nhau. `users` đếm số chỗ giữ cùng một descriptor. `dataref` trong `skb_shared_info` đếm số descriptor dùng chung một vùng head. `skb_shared()` xem `users`, còn `skb_cloned()` xem `dataref` ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L1911-L1995)).

Ba chỗ clone xảy ra trên mọi máy:

- **TCP clone mọi segment trước khi gửi.** Bản gốc nằm lại trong hàng đợi gửi lại, bản clone đi xuống driver ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1301-L1309)). Vì biết trước sẽ clone, TCP cấp skb bằng `alloc_skb_fclone`: hai descriptor cấp liền nhau, nên clone không phải cấp thêm.
- **`tcpdump` thấy packet gửi đi qua một bản clone.** `dev_queue_xmit_nit` clone skb cho mỗi socket `AF_PACKET` đang nghe ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L2254-L2280)). Đó là lý do bản bắt thấy checksum chưa tính: clone được tạo trước khi card mạng điền checksum.
- **`tcpdump` nhận packet bằng cách chép.** Với packet đi vào, mọi handler cùng giữ một skb bằng `users` ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L2197-L2203)). `packet_rcv` clone nó khi cần giữ lại ([af_packet.c](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L2170-L2171)). Còn `tpacket_rcv`, đường mà libpcap dùng qua ring `PACKET_MMAP`, chép byte vào ring bằng `skb_copy_bits` ([af_packet.c](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L2397)).

> Code muốn sửa một skb có thể đang được clone phải gọi `skb_cow` hoặc `skb_cow_head` trước. Nếu `dataref` lớn hơn 1, hàm này chép vùng head ra một bản riêng ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L3587-L3630)). Sửa thẳng vào head dùng chung sẽ làm hỏng bản mà TCP giữ để gửi lại.

## 8. Ứng dụng trong MDD

### 8.1. Socket uevent của DiskMonitor

**Bài toán.** MDD cần biết khi nào một USB disk hay một partition được cắm vào hoặc rút ra. Kernel báo việc đó bằng uevent: một chuỗi `KEY=value` gửi qua netlink tới mọi socket `NETLINK_KOBJECT_UEVENT` đang nghe. Mỗi uevent là một skb, và skb đó nằm trong hàng đợi của socket cho tới khi process đọc. Một lần cắm USB disk sinh ra cả loạt uevent liên tiếp: cho thiết bị USB, interface, SCSI host, disk, rồi từng partition.

**Cách làm.** `DiskMonitor` mở socket uevent, đặt `SO_RCVBUF` 16 KiB, rồi cho một thread dùng `select()` và `recv()` đọc từng uevent ([DiskMonitor.cpp](code/mdd/DiskMonitor.cpp#L61-L75), [L115-L118](code/mdd/DiskMonitor.cpp#L115-L118)). `ListenForever` mở một socket thứ hai với cùng cấu hình ([L161-L172](code/mdd/DiskMonitor.cpp#L161-L172)). Comment trong code đã ghi lý do chọn kích thước: kernel có thể trả `ENOBUFS`.

Con số 16 KiB được tính bằng truesize, không bằng độ dài chuỗi. Chương trình dưới đây dựng một socket giống hệt của `DiskMonitor`, rồi bắn 100 uevent add partition, mỗi cái 301 byte, trong lúc chưa ai đọc. Uevent được tiêm thẳng vào network namespace của lab. Kernel cho làm việc đó khi process có `CAP_SYS_ADMIN` trong user namespace sở hữu namespace đó, nên không cần root ([kobject_uevent.c](https://github.com/torvalds/linux/blob/v6.8/lib/kobject_uevent.c#L725-L740)).

<details>
<summary>Code</summary>

```cpp
// A burst of uevents against a listener set up like MDD's DiskMonitor:
// NETLINK_KOBJECT_UEVENT, SO_RCVBUF 16 KiB, nobody reading during the burst.
// The uevents are injected into this network namespace, which needs
// CAP_SYS_ADMIN only in the namespace's own user namespace:
//   g++ -std=c++17 -O2 -Wall -Wextra uevent_burst.cpp -o uevent_burst
//   unshare --user --map-root-user --net ./uevent_burst
#include <linux/netlink.h>
#include <linux/sock_diag.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

// A partition add event as the kernel sends it for a USB disk.
static const std::string devpath =
    "/devices/pci0000:00/0000:00:14.0/usb2/2-1/2-1:1.0/host6/target6:0:0/6:0:0:0/block/sdb/sdb1";
static const char* env[] = {"ACTION=add", "SUBSYSTEM=block", "DEVNAME=sdb1", "DEVTYPE=partition",
                            "DISKSEQ=12", "PARTN=1", "MAJOR=8", "MINOR=17"};

static void burst(int rcvbuf, int count) {
    int rx = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    setsockopt(rx, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    sockaddr_nl group{AF_NETLINK, 0, 0, 1};                  // same as DiskMonitor
    bind(rx, reinterpret_cast<sockaddr*>(&group), sizeof group);

    std::string msg = "add@" + devpath + '\0' + "DEVPATH=" + devpath + '\0';
    for (const char* e : env) msg += std::string(e) + '\0';
    int tx = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    sockaddr_nl kernel{AF_NETLINK, 0, 0, 0};
    std::string pkt(NLMSG_SPACE(msg.size()), '\0');
    auto* h = reinterpret_cast<nlmsghdr*>(pkt.data());
    h->nlmsg_len = NLMSG_LENGTH(msg.size());
    h->nlmsg_type = NLMSG_MIN_TYPE;
    h->nlmsg_flags = NLM_F_REQUEST;
    memcpy(NLMSG_DATA(h), msg.data(), msg.size());
    for (int i = 0; i < count; i++)
        sendto(tx, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&kernel), sizeof kernel);

    unsigned int mem[SK_MEMINFO_VARS];
    socklen_t ml = sizeof mem;
    getsockopt(rx, SOL_SOCKET, SO_MEMINFO, mem, &ml);
    int queued = 0, enobufs = 0;
    ssize_t len = 0;
    char buf[4096];
    for (;;) {
        ssize_t n = recv(rx, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0) queued++, len = n;
        else if (n < 0 && errno == ENOBUFS) enobufs++;
        else break;
    }
    printf("SO_RCVBUF %6d -> rcvbuf %6u: %3d of %d queued, %zd B each, rmem_alloc %6u B (%u B per uevent),"
           " drops %u, recv() returned ENOBUFS %d time\n",
           rcvbuf, mem[SK_MEMINFO_RCVBUF], queued, count, len, mem[SK_MEMINFO_RMEM_ALLOC],
           queued ? mem[SK_MEMINFO_RMEM_ALLOC] / queued : 0, mem[SK_MEMINFO_DROPS], enobufs);
    close(tx);
    close(rx);
}

int main() {
    burst(16 * 1024, 100);      // MDD DiskMonitor
    burst(212992, 100);         // net.core.rmem_max, the most an unprivileged process may ask
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra uevent_burst.cpp -o uevent_burst
unshare --user --map-root-user --net ./uevent_burst
# -> SO_RCVBUF  16384 -> rcvbuf  32768:  37 of 100 queued, 301 B each, rmem_alloc  33152 B (896 B per uevent), drops 63, recv() returned ENOBUFS 1 time
# -> SO_RCVBUF 212992 -> rcvbuf 425984: 100 of 100 queued, 301 B each, rmem_alloc  89600 B (896 B per uevent), drops 0, recv() returned ENOBUFS 0 time
```

</details>

Đọc kết quả:

- `SO_RCVBUF` 16 KiB thành `rcvbuf` 32 KiB, vì kernel nhân đôi.
- Mỗi uevent 301 byte bị tính 896 byte, cùng hạng với datagram nhỏ ở mục 6. Uevent thật do kernel tạo cũng có cỡ đó: `alloc_uevent_skb` cấp skb vừa đúng độ dài chuỗi ([kobject_uevent.c](https://github.com/torvalds/linux/blob/v6.8/lib/kobject_uevent.c#L279-L290)).
- Hàng đợi vì vậy chứa được 37 uevent. Netlink nhận thêm khi `rmem_alloc` còn chưa vượt `rcvbuf` ([af_netlink.c](https://github.com/torvalds/linux/blob/v6.8/net/netlink/af_netlink.c#L1411-L1415)). Khi vượt, nó bỏ uevent và đặt lỗi `ENOBUFS` cho socket ([af_netlink.c](https://github.com/torvalds/linux/blob/v6.8/net/netlink/af_netlink.c#L350-L355)).
- Lần `recv()` kế tiếp trả `ENOBUFS` một lần, rồi các lần sau đọc tiếp 37 uevent còn trong hàng đợi. `DiskMonitor` xử lý lần trả lỗi đó bằng `continue` và đọc tiếp.
- Với `SO_RCVBUF` 212992, mức cao nhất mà process thường được đặt, cả 100 uevent đều vào hàng đợi.

### 8.2. Link NCM tới SMC

**Bài toán.** Phía MDD của link USB tới SMC dùng driver `cdc_ncm` ([tcp-ip.md](../../model/tcp-ip/tcp-ip.md) mục 8.1). NCM gom nhiều frame Ethernet vào một khối truyền gọi là NTB, dài tới 64 KiB và chứa tới 40 frame ([cdc_ncm.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/usb/cdc_ncm.h#L56-L83)). Mỗi lần USB nhận xong, driver có một skb chứa cả NTB. Stack thì cần mỗi frame một skb.

**Cách làm khi nhận.** `cdc_ncm_rx_fixup` duyệt bảng vị trí các frame trong NTB. Với mỗi frame, nó cấp một skb mới vừa đúng kích thước, chép frame vào bằng `skb_put_data`, rồi đưa lên stack ([cdc_ncm.c](https://github.com/torvalds/linux/blob/v6.8/drivers/net/usb/cdc_ncm.c#L1810-L1816)). Comment trong code ghi rõ lý do: "create a fresh copy to reduce truesize". Một bản clone sẽ trỏ vào cả NTB và mang theo truesize của nó, vì `__skb_clone` chép nguyên field đó ([skbuff.c](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L1488)). Theo mục 6, mỗi message WebSocket nhỏ tới port 8081 khi đó sẽ bị tính hàng chục KiB vào bộ đệm của socket. Chép một frame 1514 byte rẻ hơn nhiều so với làm đầy bộ đệm của mọi socket.

**Cách làm khi gửi.** `cdc_ncm_fill_tx_frame` chép từng skb đi ra vào NTB đang dựng, rồi giải phóng skb gốc ([cdc_ncm.c](https://github.com/torvalds/linux/blob/v6.8/drivers/net/usb/cdc_ncm.c#L1357-L1359)). NTB được gửi khi đầy 40 frame, hoặc khi timer hết hạn. Timer chạy 400 µs mỗi lượt. Khi NTB có ít hơn 3 frame, driver chờ thêm hai lượt nữa trước khi gửi ([cdc_ncm.c](https://github.com/torvalds/linux/blob/v6.8/drivers/net/usb/cdc_ncm.c#L1385-L1392), [L1497-L1516](https://github.com/torvalds/linux/blob/v6.8/drivers/net/usb/cdc_ncm.c#L1497-L1516)). Khoảng chờ này chỉnh được qua `/sys/class/net/<interface>/cdc_ncm/tx_timer_usecs`.

## 9. Sai lầm thường gặp

1. **Tính bộ đệm socket theo byte dữ liệu.** Socket đếm truesize. Một socket nhận nhiều message nhỏ, như uevent hay datagram UDP, đầy nhanh hơn nhiều so với tổng số byte (mục 6).
2. **Nghĩ `SO_RCVBUF` đặt bao nhiêu được bấy nhiêu.** Kernel nhân đôi giá trị, và chặn nó ở `net.core.rmem_max`. Đọc lại bằng `getsockopt` để biết con số thật.
3. **Đọc `skb->data` như thể cả packet nằm liền.** Với TCP, GSO và GRO, phần lớn dữ liệu nằm trong `frags`. Dùng `skb_header_pointer` hoặc `pskb_may_pull` (mục 4).
4. **Sửa skb mà không `skb_cow`.** Vùng head có thể đang được TCP hay `tcpdump` dùng chung (mục 7).
5. **Gọi `skb_push` khi headroom có thể thiếu.** Kernel dừng ở `skb_under_panic`. Gọi `skb_cow_head` trước, và khai báo `needed_headroom` cho device thêm header (mục 3).
6. **Giữ clone của một skb lớn để lấy một mảnh nhỏ.** Clone mang theo truesize của cả vùng head. Chép mảnh cần dùng ra skb mới, như `cdc_ncm` làm (mục 8.2).
7. **Tin checksum trong bản bắt ở phía gửi.** Skb TCP mang `CHECKSUM_PARTIAL`, và bản clone cho `tcpdump` được tạo trước khi card mạng tính checksum (mục 5).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Thứ | Giá trị trên kernel 6.8 x86-64 |
|:---|:---|
| `struct sk_buff` | 232 B, cấp từ `skbuff_head_cache` |
| `struct skb_shared_info` | 320 B, nằm cuối vùng head |
| Số frag tối đa | 17, mỗi frag 16 B |
| Head nhỏ nhất | 640 B từ `skb_small_head_cache` |
| truesize | head + 256, nhỏ nhất 896 B |
| Headroom TCP chừa sẵn | `MAX_TCP_HEADER`, 320 B |
| `SO_RCVBUF n` | Thành `2n`, `n` tối đa là `rmem_max` (212992) |

</div>

- `skb_reserve` chừa headroom, `skb_put` thêm vào cuối, `skb_push` thêm header phía trước, `skb_pull` bỏ header. Không hàm nào chép dữ liệu.
- `len` = dữ liệu trong head + `data_len`. Skb nonlinear khi `data_len` lớn hơn 0.
- `skb_clone` dùng chung vùng head (`dataref`), `skb_copy` chép tất cả, `pskb_copy` chép head và dùng chung `frags`.
- `ip_summed` cho biết checksum đã tính chưa. User space đọc được qua `PACKET_AUXDATA`.

## 11. Nguồn tham khảo

- Linux v6.8, [`include/linux/skbuff.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L852) (`struct sk_buff`, `struct skb_shared_info`, các thao tác con trỏ, `SKB_TRUESIZE`, `ip_summed`) và [`net/core/skbuff.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L622) (`__alloc_skb`, `skb_clone`, `skb_copy`).
- Linux v6.8, [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L867), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1281), [`net/ipv4/udp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/udp.c#L1492), [`net/netlink/af_netlink.c`](https://github.com/torvalds/linux/blob/v6.8/net/netlink/af_netlink.c#L1411), [`lib/kobject_uevent.c`](https://github.com/torvalds/linux/blob/v6.8/lib/kobject_uevent.c#L682), [`net/packet/af_packet.c`](https://github.com/torvalds/linux/blob/v6.8/net/packet/af_packet.c#L2121), [`drivers/net/usb/cdc_ncm.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/net/usb/cdc_ncm.c#L1721).
- Tài liệu kernel, [Networking: struct sk_buff](https://docs.kernel.org/networking/skbuff.html) và [Checksum offloads](https://docs.kernel.org/networking/checksum-offloads.html).
- D. S. Miller, [How SKBs work](http://vger.kernel.org/~davem/skb.html).
- Man page [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html) (`SO_RCVBUF`, `SO_MEMINFO`), [netlink(7)](https://man7.org/linux/man-pages/man7/netlink.7.html) (`ENOBUFS`), [packet(7)](https://man7.org/linux/man-pages/man7/packet.7.html) (`PACKET_AUXDATA`).
- Kernel BTF: [BPF Type Format](https://docs.kernel.org/bpf/btf.html).
- Code MDD chép nguyên file từ mdd-drive-backend `375c98f2`: [`code/mdd/DiskMonitor.cpp`](code/mdd/DiskMonitor.cpp).
