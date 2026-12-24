# TCP (Transmission Control Protocol)

> Đọc sau [ip.md](../../network/ip/ip.md) và [tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 3 và 4. Note này là phần chung của TCP: dịch vụ luồng byte, header và option. Mỗi cơ chế có note riêng, nên đọc theo thứ tự:
>
> 1. [connection.md](connection/connection.md): mở và đóng kết nối, TIME-WAIT, RST.
> 2. [segmentation.md](segmentation/segmentation.md): cắt luồng byte thành segment, MSS, TSO và GSO.
> 3. [retransmission.md](retransmission/retransmission.md): phát hiện segment mất và gửi lại.
> 4. [sack.md](sack/sack.md): SACK và DSACK, bên nhận báo đoạn nào đã tới và bên gửi dùng thông tin đó.
> 5. [flow-control.md](flow-control/flow-control.md): cửa sổ nhận, khi ứng dụng bên nhận đọc chậm.
> 6. [congestion.md](congestion/congestion.md): cửa sổ tắc nghẽn, slow start và HyStart, Reno và CUBIC, PRR và ECN.
> 7. [pacing.md](pacing/pacing.md): dàn đều các segment theo tốc độ pacing, qdisc fq và `SO_MAX_PACING_RATE`.
> 8. [nagle.md](nagle/nagle.md): thuật toán Nagle, delayed ACK và khoảng chờ 40 ms.
> 9. [keepalive.md](keepalive/keepalive.md): kết nối nhàn rỗi đi qua NAT.
>
> Chi phí RTT của các lần bắt tay nằm ở tcp-ip.md mục 6, offload ở mục 7.2, path MTU và black hole ở [packet.md](../../foundation/packet/packet.md) mục 6.
>
> Điều đáng ngạc nhiên nhất: TCP không giữ ranh giới giữa các lần ghi. Ba lần `send()` 100 byte tới bên kia thành một lần `recv()` 300 byte, còn một lần `send()` 1 MiB tới thành 12 lần `recv()` (mục 2). Code chỉ gọi `recv()` một lần để lấy một message thường chạy đúng trong LAN, rồi hỏng khi đi qua mạng chậm.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root.

## 1. Ý chính cần nắm

> TCP chạy ở hai đầu, không chạy ở router. Mỗi đầu đánh số từng byte, giữ byte đã gửi cho tới khi được ACK, và gửi lại byte bị mất. Bên nhận báo nó còn chứa được bao nhiêu byte, còn bên gửi tự đoán mạng chịu được bao nhiêu. Ứng dụng chỉ thấy một luồng byte đúng thứ tự, không thấy ranh giới giữa các lần `send()`.

- **Là gì**: giao thức tầng 4 tạo một kết nối giữa hai socket, định nghĩa trong RFC 9293. Kết nối được nhận diện bằng bốn giá trị: IP và port của hai đầu ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 4.1).
- **Để làm gì**: để ứng dụng gửi dữ liệu tin cậy qua IP, trong khi IP có thể làm mất, lặp hay đảo thứ tự packet ([ip.md](../../network/ip/ip.md) mục 2.2). HTTP, TLS, SSH và phần lớn database chạy trên TCP.
- **Vì sao chỉ hai đầu giữ trạng thái**: router không phải nhớ kết nối nào, nên router đơn giản, và kết nối vẫn sống khi một router khởi động lại ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 5.2). Ngoại lệ là NAT và firewall có trạng thái, và [keepalive.md](keepalive/keepalive.md) cho thấy chúng làm hỏng kết nối nhàn rỗi thế nào.

## 2. Luồng byte tin cậy

TCP giải quyết từng điểm yếu của IP bằng một cơ chế riêng, và mỗi cơ chế có một note:

<div align="center">

| Cơ chế | Giải quyết chuyện gì | Note |
|:---|:---|:---|
| Bắt tay ba bước, số thứ tự ban đầu ngẫu nhiên, FIN, TIME-WAIT | Hai đầu chưa biết nhau, segment cũ có thể tới muộn, byte cuối không được mất khi đóng | [connection.md](connection/connection.md) |
| MSS, cắt luồng byte thành segment | Packet IP không được lớn hơn MTU của đường đi | [segmentation.md](segmentation/segmentation.md) |
| Sequence, ACK, gửi lại | Packet mất, lặp, sai thứ tự | [retransmission.md](retransmission/retransmission.md) |
| SACK, DSACK | Bên gửi cần biết chính xác đoạn nào đã tới, đoạn nào tới hai lần | [sack.md](sack/sack.md) |
| Cửa sổ nhận | Ứng dụng bên nhận đọc chậm hơn bên gửi | [flow-control.md](flow-control/flow-control.md) |
| Cửa sổ tắc nghẽn | Đường ở giữa chậm hơn hai đầu | [congestion.md](congestion/congestion.md) |
| Pacing | Cả cửa sổ rời máy một lèo và làm tràn hàng đợi nông | [pacing.md](pacing/pacing.md) |
| Nagle, delayed ACK | Không gửi hàng nghìn packet nhỏ, không ACK từng packet | [nagle.md](nagle/nagle.md) |
| Keepalive | Kết nối nhàn rỗi bị thiết bị ở giữa quên mất | [keepalive.md](keepalive/keepalive.md) |

</div>

Kết quả là một luồng byte (byte stream), không phải một chuỗi message. Một lần `send()` không tương ứng với một segment ([segmentation.md](segmentation/segmentation.md)), cũng không tương ứng với một lần `recv()` ở bên kia. Lab dưới đây đo điều đó trên mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, với link WAN trễ 10 ms mỗi chiều. Client trên laptop gửi ba message 100 byte bằng ba lần `send()`, rồi gửi 1 MiB bằng một lần `send()`. Server trên máy web server đọc muộn 100 ms, như một server đang bận.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of the labs in this note: an office LAN behind a router that
# does NAT, the ISP's router, and a web server.
#   laptop 192.168.1.10 -- switch -- 192.168.1.1 router 203.0.113.2
#     -- 203.0.113.1 isp 198.51.100.1 -- 198.51.100.10 web
# The lab scripts start with ". ./office.sh" and run without root, e.g.
#   unshare --user --map-root-user --net --mount bash path.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for h in router:01:192.168.1.1 laptop:10:192.168.1.10; do
    IFS=: read n mac ip <<< $h
    quiet $n
    ip link add p$n netns sw type veth peer name eth0 netns $n
    ip -n sw link set p$n master br0 up
    ip -n $n link set eth0 address 02:00:00:00:00:$mac up
    ip -n $n addr add $ip/24 dev eth0
done
quiet isp
quiet web
ip link add eth1 netns router type veth peer name eth0 netns isp
ip link add eth1 netns isp type veth peer name eth0 netns web
ip -n router addr add 203.0.113.2/24 dev eth1;  ip -n router link set eth1 address 02:00:00:00:01:02 up
ip -n isp addr add 203.0.113.1/24 dev eth0;     ip -n isp link set eth0 address 02:00:00:00:01:01 up
ip -n isp addr add 198.51.100.1/24 dev eth1;    ip -n isp link set eth1 address 02:00:00:00:02:01 up
ip -n web addr add 198.51.100.10/24 dev eth0;   ip -n web link set eth0 address 02:00:00:00:02:10 up
ip -n laptop route add default via 192.168.1.1
ip -n router route add default via 203.0.113.1
ip -n web route add default via 198.51.100.1
for n in router isp; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
for n in laptop web; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec router iptables -t nat -A POSTROUTING -o eth1 -j MASQUERADE
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1                                       # veth links reach the stack up to 1 s late
```

```cpp
// TCP keeps no message boundaries. The client sends three 100-byte messages
// with three send() calls, then 1 MiB with one send(). The server prints the
// size of every recv() it makes.
//   g++ -std=c++17 -O2 -Wall -Wextra stream.cpp -o stream
//   ./stream server 198.51.100.10    and    ./stream client 198.51.100.10
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(7000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    static char buf[1 << 20];

    if (!strcmp(argv[1], "client")) {
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        for (int i = 1; i <= 3; i++) {
            char msg[100];
            snprintf(msg, sizeof msg, "message %d", i);
            send(fd, msg, sizeof msg, 0);         // three send() calls, 100 bytes each
        }
        recv(fd, buf, 1, 0);                      // wait until the server has read them
        send(fd, buf, sizeof buf, 0);             // one send() call, 1 MiB
        close(fd);
        return 0;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    usleep(100'000);                              // a busy server reads a little later
    for (int got = 0; got < 300;) {
        ssize_t n = recv(conn, buf, sizeof buf, 0);
        printf("   recv() returned %zd bytes: \"%s\" ...\n", n, buf);
        got += n;
    }
    send(conn, "k", 1, 0);
    std::vector<ssize_t> sizes;
    for (ssize_t n; (n = recv(conn, buf, sizeof buf, 0)) > 0;) sizes.push_back(n);
    long total = 0;
    for (ssize_t n : sizes) total += n;
    printf("   1 MiB came in %zu recv() calls, total %ld bytes, smallest %zd, largest %zd\n", sizes.size(), total,
           *std::min_element(sizes.begin(), sizes.end()), *std::max_element(sizes.begin(), sizes.end()));
}
```

```bash
#!/bin/bash
# The network of office.sh with 10 ms of delay each way on the WAN link. The
# laptop sends three 100-byte messages to a server on the web server's host,
# then 1 MiB. Needs no root:
#   unshare --user --map-root-user --net --mount bash stream.sh
. ./office.sh
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip netns exec web ./stream server 198.51.100.10 & server=$!
sleep 0.5
echo "== the client calls send() three times, 100 bytes each, then once with 1 MiB"
ip netns exec laptop ./stream client 198.51.100.10
wait $server
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra stream.cpp -o stream
unshare --user --map-root-user --net --mount bash stream.sh
# -> == the client calls send() three times, 100 bytes each, then once with 1 MiB
# ->    recv() returned 300 bytes: "message 1" ...
# ->    1 MiB came in 12 recv() calls, total 1048576 bytes, smallest 2896, largest 267072
```

</details>

Ba lần `send()` tới server thành một lần `recv()` 300 byte. Còn 1 MiB gửi bằng một lần `send()` lại tới thành 12 lần `recv()`, mỗi lần từ 2896 tới 267 072 byte. Kích thước mỗi lần đọc phụ thuộc vào lúc segment tới và lúc ứng dụng gọi `recv()`, không phụ thuộc vào cách bên gửi chia dữ liệu.

> Ranh giới message là việc của tầng ứng dụng. Có ba cách hay gặp: ghi độ dài ở đầu mỗi message (TLS record, frame của HTTP/2), dùng ký tự phân cách (dòng header của HTTP/1.1), hoặc báo trước tổng độ dài (`Content-Length`). Bên đọc phải gọi `recv()` trong vòng lặp tới khi đủ, hoặc dùng `MSG_WAITALL`.

## 3. Header TCP

### 3.1. Từng byte của SYN và SYN-ACK

Hình dưới đặt SYN và SYN-ACK cạnh nhau, đủ 40 byte header của mỗi segment. Byte lấy từ capture ở laptop trong lab mở kết nối của [connection.md](connection/connection.md) mục 2.1:

<p align="center">
  <img src="images/tcp_header.svg" alt="Bảng từng trường của header TCP trong SYN và SYN-ACK. Port 43550 và 80 đổi chỗ cho nhau. Sequence Number là ISN ngẫu nhiên fd 0c 5f fd và 52 15 79 bf. Acknowledgment Number của SYN-ACK là fd 0c 5f fe, tức ISN của laptop cộng 1. Data Offset a0 là 40 byte. Flags 02 là SYN, 12 là SYN và ACK. Window 64240 và 65160. Option gồm MSS 1460, SACK Permitted, Timestamps với TSecr của SYN-ACK bằng TSval của laptop, NOP và Window Scale 7">
</p>

Đọc hình theo từng nhóm hàng:

- **Port nằm ở 4 byte đầu.** Port nguồn của laptop là `aa 1e`, tức 43550, do kernel chọn. Port đích là 80. Chiều về đổi chỗ hai port.
- **Sequence Number là số thứ tự của byte đầu tiên trong segment.** SYN tự chiếm một số, nên byte dữ liệu đầu tiên của laptop mang số ISN + 1. ISN là số ngẫu nhiên, vì sao lại vậy nằm ở [connection.md](connection/connection.md) mục 2.1.
- **Acknowledgment Number là byte kế tiếp mà bên gửi đang chờ.** SYN-ACK ghi `fd 0c 5f fe`, tức ISN của laptop cộng 1: "đã nhận SYN, chờ byte tiếp theo". ACK cộng dồn (cumulative): ACK số N nghĩa là mọi byte trước N đã tới đủ ([retransmission.md](retransmission/retransmission.md) mục 4.1).
- **Flags cho biết loại segment.** `02` là SYN, `12` là SYN và ACK. Sau bắt tay, mọi segment đều có cờ ACK.
- **Window là số byte bên gửi còn nhận thêm được.** SYN ghi 64 240, tức 44 lần 1460. Các segment sau nhân giá trị này với hệ số của Window Scale ([flow-control.md](flow-control/flow-control.md) mục 2).
- **Checksum `ec 1e` chưa phải checksum thật.** Đó mới là tổng của pseudo-header, phần còn lại do card mạng tính sau khi capture ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 3.1 và 7.2).

Wireshark hiện Sequence Number tương đối, bắt đầu từ 0, cho dễ đọc. Giá trị thật trên dây là ISN cộng số byte đã gửi.

### 3.2. Option

Bốn option xuất hiện trong SYN, và ba trong số đó chỉ thỏa thuận được lúc bắt tay:

<div align="center">

| Option | Có trong | Để làm gì | Giá trị trong lab |
|:---|:---|:---|:---|
| Maximum Segment Size | SYN, SYN-ACK | Báo segment lớn nhất mà bên gửi option muốn nhận ([segmentation.md](segmentation/segmentation.md)) | 1460, tức MTU 1500 trừ 40 byte header IP và TCP |
| SACK Permitted | SYN, SYN-ACK | Báo bên này hiểu SACK, tức ACK cho các đoạn rời rạc ([sack.md](sack/sack.md)) | Cả hai bên bật |
| Window Scale | SYN, SYN-ACK | Nhân field Window với 2 mũ shift, vì field chỉ có 16 bit | Shift 7, nhân 128 |
| Timestamps | Mọi segment | Đo RTT trên từng ACK, và loại segment cũ khi sequence quay vòng (RFC 7323) | 10 byte mỗi segment |

</div>

Timestamps làm mỗi segment dữ liệu chỉ còn chở 1448 byte thay vì 1460 ([tcp-ip.md](../../foundation/model/tcp-ip/tcp-ip.md) mục 3.2). Thiếu Window Scale thì cửa sổ không vượt quá 64 KiB, và một kết nối qua đường có RTT 100 ms không thể nhanh hơn 5.2 Mbit/s ([flow-control.md](flow-control/flow-control.md) mục 2).

> Option chỉ thỏa thuận trong SYN. Một firewall hay middlebox bỏ Window Scale khỏi SYN sẽ làm kết nối mang cửa sổ tối đa 64 KiB suốt đời, mà không có lỗi nào được báo. Khi tải xa chậm bất thường, hãy xem SYN và SYN-ACK ở cả hai đầu trong Wireshark.

## 4. Sai lầm thường gặp

1. **Coi một lần `send()` là một message.** TCP là luồng byte. Bên nhận phải tự tìm ranh giới và đọc trong vòng lặp (mục 2).
2. **Thấy checksum TCP sai trong capture ở máy gửi rồi kết luận card mạng hỏng.** Kernel để card mạng tính checksum sau khi capture, nên field đó chỉ chứa tổng của pseudo-header (mục 3.1).
3. **Bỏ qua option trong SYN khi tải xa chậm.** Thiếu Window Scale hay SACK trong SYN thì cả kết nối chịu thiếu theo (mục 3.2).

## 5. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số | Chi tiết |
|:---|:---|:---|
| Xem kết nối và trạng thái | `ss -tan`, `ss -tan state time-wait` | [connection.md](connection/connection.md) |
| Cwnd, RTT, số lần gửi lại của một kết nối | `ss -tin dst 198.51.100.10` | [congestion.md](congestion/congestion.md) |
| Bộ đếm của TCP | `nstat -az 'Tcp*'` | [retransmission.md](retransmission/retransmission.md) |
| RTO ban đầu, tối thiểu, tối đa | 1 s, SRTT + 200 ms, 120 s | [retransmission.md](retransmission/retransmission.md) |
| Số khối SACK trong một ACK | 3 khi có Timestamps, 4 khi không | [sack.md](sack/sack.md) |
| TIME-WAIT | 60 s, hằng số trong code | [connection.md](connection/connection.md) |
| Giới hạn thông lượng của một kết nối | window chia cho RTT | [flow-control.md](flow-control/flow-control.md) |
| Cwnd ban đầu, hệ số giảm của CUBIC | 10 segment, 0.7 | [congestion.md](congestion/congestion.md) |
| Bật pacing, giới hạn tốc độ một socket | qdisc `fq`, `SO_MAX_PACING_RATE` | [pacing.md](pacing/pacing.md) |
| Delayed ACK tối thiểu, tắt Nagle | 40 ms, `TCP_NODELAY` | [nagle.md](nagle/nagle.md) |
| Keepalive mặc định | tắt, khi bật là 7200 s, 75 s, 9 probe | [keepalive.md](keepalive/keepalive.md) |
| Dữ liệu mỗi segment | MSS 1460, còn 1448 khi có Timestamps | [segmentation.md](segmentation/segmentation.md) |
| Header TCP | 20 byte, tối đa 60 byte khi có option | Mục 3 |

</div>

- TCP giữ trạng thái ở hai đầu, đánh số từng byte, và gửi lại byte chưa được ACK.
- Ứng dụng thấy luồng byte, không thấy message.
- Window Scale, SACK và MSS chỉ thỏa thuận được trong SYN.

## 6. Nguồn tham khảo

- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol*, mục 3.1 (header), 3.2 (option). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293)
- D. Borman và cộng sự, RFC 7323, *TCP Extensions for High Performance* (Window Scale, Timestamps). [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7323)
- M. Mathis và cộng sự, RFC 2018, *TCP Selective Acknowledgment Options*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2018)
- Linux v6.8: [`include/net/tcp.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/tcp.h#L81), [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L810) (option trong SYN).
- Man page [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html), [socket(7)](https://man7.org/linux/man-pages/man7/socket.7.html), [recv(2)](https://man7.org/linux/man-pages/man2/recv.2.html) (`MSG_WAITALL`), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html).
