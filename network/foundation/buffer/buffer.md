# Bộ đệm packet (packet buffer)

> Đọc sau [packet.md](../packet/packet.md), note nói về bản thân packet, và [tcp-ip.md](../model/tcp-ip/tcp-ip.md), nhất là mục 3 về đóng gói và mục 7 về stack trên Linux. Note này nói về cấu trúc mà kernel dùng để giữ một packet. Hai note con mổ từng hệ điều hành: [sk_buff.md](sk_buff/sk_buff.md) cho Linux và [net_buffer.md](net_buffer/net_buffer.md) cho Windows.
>
> Điều đáng ngạc nhiên nhất: chi phí của stack mạng tính theo số packet buffer, không theo số byte hay số lần gọi hệ thống. Gửi 2 triệu datagram UDP 1400 byte tốn 535 ns mỗi datagram khi mỗi datagram là một skb. Gom 32 datagram vào một lần gọi `sendmmsg` gần như không đổi gì (530 ns). Để một skb chở cả 32 datagram thì chỉ còn 51 ns (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, CPU Intel Core Ultra 7 165H, chạy trên một P-core. Lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> Stack mạng không chuyền byte mà chuyền packet buffer: một descriptor mang metadata, trỏ vào vùng nhớ có chừa sẵn chỗ trống phía trước. Cấu trúc đó quyết định thêm header có phải chép dữ liệu không và một packet có chia sẻ được không. Nó cũng quyết định mỗi packet tốn bao nhiêu CPU.

- **Là gì**: cấu trúc mà kernel dùng để giữ một packet khi nó đi qua các tầng. Linux dùng `sk_buff`, Windows dùng `NET_BUFFER_LIST` và `NET_BUFFER`, các hệ BSD dùng `mbuf`.
- **Để làm gì**: để các tầng ở [tcp-ip.md](../model/tcp-ip/tcp-ip.md) chuyền packet cho nhau bằng con trỏ. Mỗi tầng thêm hoặc bỏ header, đọc metadata, rồi đưa cùng một vùng nhớ cho tầng kế tiếp.
- **Vì sao cần cấu trúc riêng**: một máy chủ xử lý hàng triệu packet mỗi giây. Chép dữ liệu ở mỗi tầng, hay cấp phát một buffer cho mỗi header, sẽ tốn hơn chính công việc của giao thức.

## 2. Sáu việc của một packet buffer

Cả ba hệ điều hành giải cùng một bài toán, với cùng sáu yêu cầu. Bảng dưới ghi mỗi yêu cầu bằng một tình huống cụ thể, và cách từng hệ điều hành đáp ứng:

<div align="center">

| Việc | Tình huống cụ thể | Linux `sk_buff` | Windows `NET_BUFFER` | FreeBSD `mbuf` |
|:---|:---|:---|:---|:---|
| Thêm header không chép | TCP, IP rồi Ethernet ghi 66 byte trước 1448 byte dữ liệu | `skb_push` vào headroom | `NdisRetreatNetBufferDataStart` vào phần chưa dùng | `M_PREPEND` vào chỗ trống phía trước |
| Bỏ header không chép | Bên nhận bỏ dần 14, 20 rồi 32 byte header | `skb_pull` | `NdisAdvanceNetBufferDataStart` | `m_adj` |
| Metadata đi cùng packet | Card mạng cần biết còn phải tính checksum nào | Các field trong `sk_buff` | `NET_BUFFER_LIST_INFO` | `m_pkthdr` |
| Dữ liệu không nằm liền | Header nằm ở một vùng, dữ liệu user ở các page khác | `frags`, `frag_list` | Chuỗi MDL | Chuỗi mbuf, cluster |
| Chia sẻ một packet | `tcpdump` và hàng đợi gửi lại của TCP cùng cần packet | `skb_clone` | `NdisAllocateCloneNetBufferList` | Bộ đếm tham chiếu của cluster |
| Gom nhiều packet | Giảm chi phí cố định của mỗi packet | GSO, GRO, danh sách skb | Chuỗi NBL mỗi lời gọi, nhiều `NET_BUFFER` mỗi NBL khi gửi | Chuỗi `m_nextpkt` |

</div>

Mục 3 và 4 nói về hai việc đầu và về hình dạng của ba cấu trúc. Mục 5 đo việc cuối cùng, vì nó quyết định hiệu năng.

## 3. Headroom

Bài toán của tầng gửi là ghi header vào trước dữ liệu đã có. Với request HTTP ở [tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 3.1, 68 byte dữ liệu nhận thêm 32 byte TCP, 20 byte IP và 14 byte Ethernet. Nếu mỗi tầng cấp một vùng nhớ mới rồi chép phần cũ sang, một segment 1448 byte sẽ bị chép ba lần chỉ để thêm 66 byte header.

Cả ba hệ điều hành tránh việc đó bằng cùng một ý: cấp buffer với một khoảng trống phía trước, gọi là headroom. Mỗi tầng chỉ lùi con trỏ đầu dữ liệu rồi ghi header vào khoảng trống đó. Lượng headroom chừa sẵn khác nhau theo chỗ:

<div align="center">

| Chỗ | Headroom chừa sẵn | Nguồn |
|:---|---:|:---|
| Linux, skb dữ liệu TCP | 320 B | `MAX_TCP_HEADER` ([sk_buff.md](sk_buff/sk_buff.md) mục 3) |
| Linux, driver cấp skb để nhận | 64 B | `NET_SKB_PAD` ([skbuff.h](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L3054)) |
| Linux XDP | 256 B | `XDP_PACKET_HEADROOM` ([bpf.h](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/bpf.h#L6313)) |
| DPDK | 128 B | `RTE_PKTMBUF_HEADROOM` ([rte_config.h](https://github.com/DPDK/dpdk/blob/v23.11/config/rte_config.h#L54)) |

</div>

Ba thiết kế khác nhau rõ nhất ở chỗ khi headroom không đủ, ví dụ khi một tunnel thêm header ngoài:

- **Linux** cần header nằm liền trong vùng head, nên `skb_cow_head` cấp vùng head mới lớn hơn và chép dữ liệu sang. Vì vậy device tunnel khai báo `needed_headroom` để stack chừa đủ ngay từ đầu.
- **Windows** mô tả dữ liệu bằng chuỗi MDL. Khi thiếu chỗ, NDIS cấp một MDL mới và nối vào phía trước, không chép dữ liệu cũ ([net_buffer.md](net_buffer/net_buffer.md)).
- **FreeBSD** cũng nối thêm một mbuf vào đầu chuỗi: `M_PREPEND` chỉ lùi `m_data` khi còn chỗ, nếu không thì gọi `m_prepend` để cấp mbuf mới ([mbuf.h](https://github.com/freebsd/freebsd-src/blob/release/14.0.0/sys/sys/mbuf.h#L1264-L1279)).

> Đổi lại, Linux được một điều: header luôn nằm liền nhau trong head. Các tầng đọc header bằng con trỏ thường, không phải ghép từ nhiều mảnh. Windows và FreeBSD phải có hàm riêng để lấy một header nằm vắt qua hai buffer, như `NdisGetDataBuffer` hay `m_pullup`.

## 4. Ba thiết kế

Hình dưới đặt ba cấu trúc cạnh nhau theo ba cấp: metadata, phần mô tả vị trí dữ liệu, và bộ nhớ chứa byte.

<p align="center">
  <img src="images/designs.svg" alt="Linux: sk_buff trỏ vào vùng head có headroom, dữ liệu và shared_info, shared_info trỏ tới các page. Windows: NET_BUFFER_LIST chứa nhiều NET_BUFFER, mỗi NET_BUFFER trỏ tới chuỗi MDL. FreeBSD: chuỗi mbuf nối bằng m_next, mbuf cuối trỏ tới cluster 2 KiB">
</p>

- **Linux `sk_buff`**: một descriptor 232 byte cho một packet. Descriptor giữ metadata và bốn con trỏ vào vùng head. Phần dữ liệu không vừa trong head nằm ở các page, liệt kê trong `skb_shared_info` cuối vùng head. Chi tiết và số đo ở [sk_buff.md](sk_buff/sk_buff.md).
- **Windows `NET_BUFFER_LIST`**: một NBL là một danh sách packet dùng chung metadata, gọi là out-of-band data (OOB). Mỗi packet là một `NET_BUFFER`, chỉ ghi offset và độ dài trên một chuỗi MDL. MDL (memory descriptor list) là cấu trúc chung của Windows để mô tả một vùng nhớ. Chi tiết ở [net_buffer.md](net_buffer/net_buffer.md).
- **FreeBSD `mbuf`**: mỗi mbuf dài 256 byte ([param.h](https://github.com/freebsd/freebsd-src/blob/release/14.0.0/sys/sys/param.h#L195-L202)). Mbuf đầu của packet mang `m_pkthdr` chứa metadata. Dữ liệu nhỏ nằm ngay trong mbuf, dữ liệu lớn nằm trong cluster 2 KiB mà mbuf trỏ tới. Một packet là một chuỗi mbuf nối bằng `m_next`, và các packet nối nhau bằng `m_nextpkt` ([mbuf.h](https://github.com/freebsd/freebsd-src/blob/release/14.0.0/sys/sys/mbuf.h#L330-L349)).

Hai cấu trúc chạy ngoài stack thường của kernel đi theo cùng ý tưởng nhưng gọn hơn:

- **DPDK `rte_mbuf`** gom descriptor vào đúng hai cache line và chừa 128 byte headroom. Ứng dụng nhận và gửi mảng mbuf, mỗi lần cả chục packet ([rte_mbuf_core.h](https://github.com/DPDK/dpdk/blob/v23.11/lib/mbuf/rte_mbuf_core.h#L466)).
- **Linux `xdp_buff`** chỉ có bốn con trỏ quanh dữ liệu và không mang metadata của skb ([xdp.h](https://github.com/torvalds/linux/blob/v6.8/include/net/xdp.h#L80-L89)). Chương trình XDP chạy trước khi kernel cấp skb, nên bỏ qua được chi phí ở mục 5.

## 5. Chi phí mỗi packet

Chương trình dưới đây gửi 2 triệu datagram UDP 1400 byte theo ba cách. Cách đầu gửi mỗi datagram bằng một lần `sendto()`. Cách thứ hai gom 32 datagram vào một lần `sendmmsg()`, nên số lần gọi hệ thống giảm 32 lần, nhưng mỗi datagram vẫn là một skb. Cách thứ ba bật `UDP_SEGMENT` và gửi 32 datagram trong một lần `sendto()`, nên kernel chỉ dựng một skb cho cả 32 cái. Đích là một interface `dummy`, loại interface giải phóng mọi packet nó nhận, nên chỉ đường gửi được đo.

<details>
<summary>Code</summary>

```cpp
// The per-packet cost of the Linux send path: the same 2 million UDP datagrams
// of 1400 bytes sent one per sendto(), 32 per sendmmsg(), and 32 per sendto()
// with UDP_SEGMENT, where one sk_buff carries all 32 until the device.
//   g++ -std=c++17 -O2 -Wall -Wextra udp_batch.cpp -o udp_batch
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <vector>

#ifndef UDP_SEGMENT
#define UDP_SEGMENT 103
#endif

constexpr int total = 2'000'000, size = 1400, batch = 32;

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    inet_pton(AF_INET, argv[1], &to.sin_addr);
    std::vector<char> data(size * batch, 'x');

    for (int mode = 0; mode < 3; mode++) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof to);
        if (mode == 2) {
            int gso = size;
            setsockopt(fd, SOL_UDP, UDP_SEGMENT, &gso, sizeof gso);
        }
        std::vector<mmsghdr> msgs(batch);
        std::vector<iovec> iov(batch);
        for (int i = 0; i < batch; i++) {
            iov[i] = {data.data() + i * size, size};
            msgs[i].msg_hdr = {};
            msgs[i].msg_hdr.msg_iov = &iov[i];
            msgs[i].msg_hdr.msg_iovlen = 1;
        }
        auto t0 = std::chrono::steady_clock::now();
        long calls = 0;
        for (int sent = 0; sent < total; calls++) {
            if (mode == 0) sent += send(fd, data.data(), size, 0) == size;
            else if (mode == 1) sent += sendmmsg(fd, msgs.data(), batch, 0);
            else sent += send(fd, data.data(), size * batch, 0) / size;
        }
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const char* name[] = {"sendto, 1 datagram", "sendmmsg, 32 datagrams", "UDP_SEGMENT, 32 datagrams"};
        printf("%-27s %8ld calls  %6.0f ns per datagram  %5.2f M datagrams/s\n",
               name[mode], calls, s * 1e9 / total, total / s / 1e6);
        close(fd);
    }
}
```

```bash
#!/bin/bash
# Send into a dummy device, which frees every packet it gets: only the
# send path is measured. Needs no root:
#   unshare --user --map-root-user --net bash udp_batch.sh
set -eu
ip link set lo up
ip link add d0 type dummy
ip addr add 10.9.0.1/24 dev d0
ip link set d0 up
taskset -c 2 ./udp_batch 10.9.0.2
ip -s link show d0 | sed -n '/TX:/,+1p'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra udp_batch.cpp -o udp_batch
unshare --user --map-root-user --net bash udp_batch.sh
# -> sendto, 1 datagram           2000000 calls     535 ns per datagram   1.87 M datagrams/s
# -> sendmmsg, 32 datagrams         62500 calls     530 ns per datagram   1.89 M datagrams/s
# -> UDP_SEGMENT, 32 datagrams      62500 calls      51 ns per datagram  19.45 M datagrams/s
# ->     TX:  bytes packets errors dropped carrier collsns
# ->     8570625070 4062501      0       0       0       0
```

</details>

<div align="center">

| Cách gửi | Lần gọi hệ thống | skb tới driver | Thời gian mỗi datagram |
|:---|---:|---:|---:|
| `sendto`, 1 datagram mỗi lần | 2 000 000 | 2 000 000 | 535 ns |
| `sendmmsg`, 32 datagram mỗi lần | 62 500 | 2 000 000 | 530 ns |
| `UDP_SEGMENT`, 32 datagram mỗi lần | 62 500 | 62 500 | 51 ns |

</div>

Bộ đếm của `d0` xác nhận cột thứ ba. Interface đếm 4 062 501 packet: 2 triệu skb cho mỗi cách đầu, 62 500 skb cho cách thứ ba. Packet còn lại là một packet IPv6 do chính interface gửi khi bật lên.

Hai điều rút ra:

- **Lần gọi hệ thống gần như không tốn gì so với skb.** Bớt 31 trên 32 lần gọi chỉ tiết kiệm 5 ns mỗi datagram. Gần 530 ns còn lại là việc làm cho mỗi skb: cấp phát, tìm route, đi qua netfilter và qdisc, gọi driver, rồi giải phóng.
- **Bớt skb mới giảm được chi phí.** Với `UDP_SEGMENT`, cả 32 datagram đi qua stack như một skb có `gso_size` bằng 1400 ([sk_buff.md](sk_buff/sk_buff.md) mục 4). Việc cắt thành 32 datagram dời xuống sát driver, hoặc vào card mạng nếu card có UDP segmentation offload.

> Windows giải cùng bài toán bằng chính hình dạng của API: mỗi lời gọi NDIS nhận cả một chuỗi `NET_BUFFER_LIST`, và khi gửi, mỗi NBL chở được nhiều packet ([net_buffer.md](net_buffer/net_buffer.md)). DPDK làm điều đó bằng hàm nhận và gửi theo mảng. Bài học chung: muốn nhanh thì giảm số packet buffer, không phải giảm số lần gọi.

## 6. Packet buffer trong MDD

MDD là code user space và không thao tác trực tiếp với `sk_buff`. Nhưng có hai chỗ hành vi của MDD phụ thuộc vào cách kernel giữ packet:

<div align="center">

| Chỗ trong MDD | Packet buffer liên quan | Đọc ở |
|:---|:---|:---|
| `DiskMonitor` nghe uevent USB qua netlink | Mỗi uevent là một skb, và bộ đệm socket tính theo truesize | [sk_buff.md](sk_buff/sk_buff.md) mục 8.1 |
| Link USB NCM tới SMC | Driver `cdc_ncm` chép mỗi frame trong NTB ra một skb riêng | [sk_buff.md](sk_buff/sk_buff.md) mục 8.2 |

</div>

Phía Windows, DTK chỉ dùng socket qua Boost.Asio và không viết driver mạng. Các ví dụ thật cho `NET_BUFFER` vì vậy lấy từ driver mã nguồn mở ([net_buffer.md](net_buffer/net_buffer.md)).

## 7. Sai lầm thường gặp

1. **Tối ưu số lần gọi hệ thống thay vì số packet.** `sendmmsg` bớt lời gọi nhưng không bớt skb, nên gần như không nhanh hơn. GSO bớt skb và nhanh hơn 10 lần (mục 5).
2. **Nghĩ thêm header luôn rẻ.** Trên Linux, thiếu headroom nghĩa là cấp lại vùng head và chép cả packet. Device thêm header phải khai báo `needed_headroom` (mục 3).
3. **Đọc dữ liệu packet như một vùng nhớ liền.** Dữ liệu có thể nằm trong `frags` của skb, trong nhiều MDL hay nhiều mbuf. Mỗi hệ điều hành có hàm riêng để lấy một header liền mạch.
4. **Sửa hoặc giải phóng packet không thuộc về mình.** Linux dùng bộ đếm tham chiếu và copy-on-write. Windows bắt người nhận trả NBL lại cho người tạo ra nó. Cả hai đều phạt việc sửa thẳng vào buffer dùng chung.
5. **So cấu trúc giữa các hệ điều hành theo tên.** Một `NET_BUFFER_LIST` không tương ứng với một `sk_buff`: nó là một danh sách packet. Thứ gần với skb hơn là cặp NBL và một `NET_BUFFER` của nó.

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| | Linux `sk_buff` | Windows NBL, NB | FreeBSD `mbuf` | DPDK `rte_mbuf` |
|:---|:---|:---|:---|:---|
| Một descriptor cho | Một packet | NBL: nhiều packet. NB: một packet | Một mảnh của packet | Một mảnh của packet |
| Metadata | Trong descriptor | OOB của NBL, chung cho mọi NB | `m_pkthdr` của mbuf đầu | Trong mbuf đầu |
| Thêm header | `skb_push` | `NdisRetreatNetBufferDataStart` | `M_PREPEND` | `rte_pktmbuf_prepend` |
| Khi thiếu headroom | Cấp head mới và chép | Nối MDL mới vào trước | Nối mbuf mới vào trước | Báo lỗi |
| Dữ liệu rời rạc | `frags`, `frag_list` | Chuỗi MDL | Chuỗi mbuf | Chuỗi mbuf |
| Gom nhiều packet | GSO, GRO | NBL chở nhiều NB, chuỗi NBL | `m_nextpkt` | Mảng mbuf mỗi lần gọi |

</div>

- Chi phí của stack tính theo số packet buffer. Trên máy đo, mỗi skb trên đường gửi UDP tốn khoảng 530 ns. Gom lời gọi hệ thống chỉ bớt được 5 ns.
- Headroom chừa sẵn: TCP trên Linux 320 B, XDP 256 B, DPDK 128 B, driver Linux 64 B.

## 9. Nguồn tham khảo

- Linux v6.8: [`include/linux/skbuff.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L852), [`include/net/xdp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/xdp.h#L80), [`net/ipv4/ip_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/ip_output.c#L951) (`__ip_append_data`, UDP GSO).
- Tài liệu kernel, [Segmentation Offloads](https://docs.kernel.org/networking/segmentation-offloads.html) (GSO, UDP segmentation).
- FreeBSD 14.0: [`sys/sys/mbuf.h`](https://github.com/freebsd/freebsd-src/blob/release/14.0.0/sys/sys/mbuf.h#L330), [`sys/sys/param.h`](https://github.com/freebsd/freebsd-src/blob/release/14.0.0/sys/sys/param.h#L195), và man page [mbuf(9)](https://man.freebsd.org/cgi/man.cgi?query=mbuf&sektion=9).
- DPDK 23.11: [`lib/mbuf/rte_mbuf_core.h`](https://github.com/DPDK/dpdk/blob/v23.11/lib/mbuf/rte_mbuf_core.h#L466) và [Mbuf Library](https://doc.dpdk.org/guides-23.11/prog_guide/mbuf_lib.html).
- Microsoft, [NET_BUFFER architecture](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-architecture).
- Man page [udp(7)](https://man7.org/linux/man-pages/man7/udp.7.html) (`UDP_SEGMENT`) và [sendmmsg(2)](https://man7.org/linux/man-pages/man2/sendmmsg.2.html).
