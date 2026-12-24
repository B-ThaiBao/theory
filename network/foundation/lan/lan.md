# LAN (Local Area Network)

> Đọc sau [osi.md](../model/osi/osi.md), nhất là mục 4, nơi bridge và router được đo như relay tầng 2 và tầng 3. Note này là điểm vào cho các note về LAN: LAN là gì, frame Ethernet và địa chỉ MAC trông thế nào, và mỗi thành phần của một LAN được viết ở note nào.
>
> Điều đáng ngạc nhiên nhất: trong một LAN, các máy tin nhau gần như tuyệt đối. Switch gửi unicast tới máy không phải đích khi chưa biết đích ([switch.md](switch/switch.md) mục 2.1). ARP tin câu trả lời của bất kỳ ai, và một reply giả là đủ để đứng giữa hai máy ([arp.md](arp/arp.md) mục 5). Frame Ethernet không có TTL, nên một vòng cáp giữ một frame broadcast chạy mãi, 366 522 lần mỗi giây trong lab ([stp.md](stp/stp.md) mục 2). Ranh giới thật sự duy nhất là router ([router.md](../router/router.md)).

## 1. Ý chính cần nắm

> LAN là một miền broadcast (broadcast domain): các máy trong đó gửi frame thẳng cho nhau bằng địa chỉ MAC, và cùng nhận mọi frame broadcast. Switch chuyển frame bên trong LAN, router nối các LAN với nhau, và VLAN chia một switch thành nhiều LAN. Với IP, mỗi LAN thường là một subnet.

- **Là gì**: một nhóm máy nối với nhau ở tầng 2, gần như luôn bằng Ethernet (IEEE 802.3) và Wi-Fi (IEEE 802.11), qua switch và access point. Giữa hai máy trong cùng một LAN không có router nào.
- **Để làm gì**: để chuyển frame giữa các máy ở gần nhau mà không cần router. Với tầng 3, cả LAN chỉ là một chặng: packet IP đi từ máy này tới máy kia trong đúng một frame ([tcp-ip.md](../model/tcp-ip/tcp-ip.md) mục 2.1).
- **Vì sao LAN phải có ranh giới**: frame broadcast tới mọi máy, nên LAN càng đông thì mỗi máy càng tốn công cho những frame không dành cho nó. Một vòng cáp hay một máy giả mạo cũng làm hỏng cả LAN. Mạng lớn vì vậy được chia thành nhiều LAN, nối với nhau bằng router.

## 2. Ethernet

Ethernet ra đời ở Xerox PARC năm 1973. Bản đầu tiên nối mọi máy vào chung một sợi cáp đồng trục (Metcalfe và Boggs, 1976). Mỗi lúc chỉ một máy được gửi, và hai máy gửi cùng lúc thì va chạm (collision). Ngày nay mỗi máy có một sợi cáp riêng tới switch, và gửi, nhận cùng lúc (full duplex). Format của frame và địa chỉ MAC thì vẫn giữ như cũ.

### 2.1. Frame Ethernet

Hình dưới vẽ một frame Ethernet theo thứ tự byte trên dây. Frame tính từ MAC đích tới FCS. Preamble và khoảng nghỉ giữa hai frame (inter-frame gap) chỉ có trên dây. Card mạng kiểm FCS rồi bỏ nó đi, nên kernel thường chỉ nhận phần từ MAC đích tới hết payload.

<p align="center">
  <img src="images/ethernet_frame.svg" alt="Frame Ethernet gồm preamble 8 byte, MAC đích 6, MAC nguồn 6, tag 802.1Q 4 byte khi có, EtherType 2, payload 46 tới 1500 và FCS 4; bên dưới là byte đầu của địa chỉ MAC với bit I/G và bit U/L">
</p>

<div align="center">

| Field | Số byte | Để làm gì |
|:---|---:|:---|
| Preamble, SFD | 8 | Chuỗi bit để card mạng bắt nhịp, không tính vào frame |
| MAC đích | 6 | Card nào nhận frame. Switch chọn port ra theo field này |
| MAC nguồn | 6 | Card nào gửi. Switch học vị trí của máy từ field này ([switch.md](switch/switch.md) mục 2.1) |
| Tag 802.1Q | 4 | Chỉ có trên trunk, mang số VLAN ([vlan.md](vlan/vlan.md) mục 2) |
| EtherType | 2 | Tầng trên là ai: `0x0800` IPv4, `0x0806` ARP, `0x86dd` IPv6 |
| Payload | 46 tới 1500 | Packet của tầng trên. Ngắn hơn 46 byte thì được đệm thêm |
| FCS | 4 | CRC-32 để phát hiện frame hỏng. Frame hỏng bị bỏ, không ai báo lại |

</div>

Frame ngắn nhất dài 64 byte, dài nhất 1518 byte, hay 1522 byte khi có tag VLAN. Con số 64 là di sản của cáp chung. Máy gửi phải còn đang gửi khi tín hiệu va chạm từ đầu xa nhất của mạng quay về, nếu không nó không biết frame của mình đã hỏng. Ở 10 Mbit/s, 64 byte kéo dài 51.2 µs, đủ cho tín hiệu đi hết chiều dài tối đa của mạng rồi quay lại. Switch full duplex không còn va chạm, nhưng giới hạn 64 byte vẫn giữ để mọi card mạng hiểu nhau.

### 2.2. Địa chỉ MAC

Địa chỉ MAC dài 48 bit, viết thành 6 byte hex. Ba byte đầu là OUI (Organizationally Unique Identifier) mà IEEE cấp cho nhà sản xuất. Ba byte sau do nhà sản xuất tự đánh số. Hai bit thấp nhất của byte đầu có nghĩa riêng:

- **Bit 0, I/G (individual/group)**: bằng 1 thì đây là địa chỉ nhóm, tức multicast hoặc broadcast. Card mạng nhận mọi frame broadcast, và frame multicast của những nhóm nó đã tham gia.
- **Bit 1, U/L (universal/local)**: bằng 1 thì địa chỉ được đặt cục bộ, không do IEEE cấp. Linux bật bit này cho MAC ngẫu nhiên của veth và bridge ([`eth_random_addr`](https://github.com/torvalds/linux/blob/v6.8/include/linux/etherdevice.h#L230-L235)). Các lab của những note con đặt MAC dạng `02:00:00:00:00:0a`, cũng có bit này.

<div align="center">

| Loại địa chỉ | Ví dụ | Ai nhận frame |
|:---|:---|:---|
| Unicast do nhà sản xuất gán | Hai bit thấp của byte đầu bằng 0 | Một card |
| Unicast đặt cục bộ | `02:00:00:00:00:0a` | Một card |
| Broadcast | `ff:ff:ff:ff:ff:ff` | Mọi máy trong LAN |
| Multicast IPv4 | `01:00:5e:00:00:01`, ứng với `224.0.0.1` | Máy đã tham gia nhóm |
| Multicast IPv6 | `33:33:00:00:00:01`, ứng với `ff02::1` | Máy đã tham gia nhóm |

</div>

Multicast IPv4 ghép `01:00:5e` với 23 bit thấp của địa chỉ nhóm (RFC 1112 mục 6.4). IPv6 ghép `33:33` với 32 bit thấp (RFC 2464 mục 7). Switch không biết máy nào đã tham gia nhóm nào thì flood frame multicast như broadcast ([switch.md](switch/switch.md) mục 3).

> MAC không còn định danh được một thiết bị. Điện thoại và laptop dùng MAC ngẫu nhiên, khác nhau cho từng mạng Wi-Fi, để không bị theo dõi, và bật bit U/L khi làm vậy (RFC 9724). Cấp IP cố định theo MAC trên DHCP server, hay lọc MAC trên Wi-Fi, vì vậy dễ hỏng với các máy này.

## 3. Thành phần của một LAN

Mỗi thành phần dưới đây có note riêng, với lab đo hành vi của nó trên Linux:

<div align="center">

| Thành phần | Tầng | Làm gì | Note |
|:---|:---:|:---|:---|
| Switch | 2 | Chuyển frame theo MAC đích, flood khi chưa biết đích | [switch.md](switch/switch.md) |
| ARP | 2 và 3 | Tìm MAC của máy kế tiếp từ địa chỉ IPv4 của nó | [arp.md](arp/arp.md) |
| VLAN | 2 | Chia một switch thành nhiều LAN | [vlan.md](vlan/vlan.md) |
| STP | 2 | Chặn vòng lặp giữa các switch | [stp.md](stp/stp.md) |
| Router | 3 | Nối các LAN, chọn đường theo IP đích | [router.md](../router/router.md) |
| Subnet | 3 | Khối địa chỉ IP gắn với một LAN | [subnet.md](subnet/subnet.md) |

</div>

Hình dưới vẽ một văn phòng nhỏ với hai VLAN, và chỗ mỗi thành phần làm việc.

<p align="center">
  <img src="images/lan_map.svg" alt="Văn phòng nhỏ: router nối Internet với switch sw1; sw1 nối sw2 bằng trunk mang VLAN 10 và 20, và thêm một link dự phòng mà STP chặn; laptop 192.168.10.10 ở VLAN 10, máy khách 192.168.20.30 ở VLAN 20; mỗi VLAN là một subnet có gateway trên router, 192.168.10.1 và 192.168.20.1; ARP chạy trong từng LAN">
</p>

Khi laptop ở VLAN 10 mở một trang web, các thành phần lần lượt làm việc:

1. **Subnet**: laptop so địa chỉ đích với prefix của mình và thấy đích ở ngoài, nên gửi cho gateway ([subnet.md](subnet/subnet.md) mục 3).
2. **ARP**: laptop hỏi MAC của gateway `192.168.10.1` trong LAN của VLAN 10 ([arp.md](arp/arp.md) mục 2).
3. **Switch và VLAN**: switch chuyển frame tới router, và gắn tag VLAN 10 khi frame đi trên trunk ([vlan.md](vlan/vlan.md) mục 2).
4. **STP**: frame không bị nhân bản trên link dự phòng, vì STP đã chặn link đó ([stp.md](stp/stp.md) mục 3).
5. **Router**: router trừ TTL, chọn đường ra Internet, và gửi packet trong một frame mới ([router.md](../router/router.md) mục 2). Trên đường ra, NAT đổi địa chỉ riêng của laptop thành địa chỉ public của router ([nat.md](../nat/nat.md)).

## 4. Ranh giới của LAN

Hub, switch và router khác nhau ở chỗ frame unicast và frame broadcast đi tới đâu:

<div align="center">

| Thiết bị | Tầng | Frame unicast | Frame broadcast | Mỗi port là |
|:---|:---:|:---|:---|:---|
| Hub | 1 | Ra mọi port | Ra mọi port | Một đoạn của cáp chung, half duplex |
| Switch | 2 | Ra port của MAC đích, flood khi chưa biết | Ra mọi port | Một đường riêng, full duplex |
| Router | 3 | Không chuyển frame mà đọc packet IP, rồi gửi nó trong frame mới | Dừng lại | Một LAN riêng |

</div>

Switch chia nhỏ miền va chạm (collision domain): mỗi port là một đoạn riêng, nên không còn va chạm. Switch không chia miền broadcast: mọi port vẫn thuộc cùng một LAN. Chỉ router, hay VLAN, mới chia một LAN thành nhiều LAN.

## 5. Wi-Fi trong LAN

Access point là một bridge giữa Wi-Fi và Ethernet. Máy dùng Wi-Fi và máy cắm dây cùng nằm trong một LAN, và cùng nhận broadcast. Nhưng Wi-Fi khác Ethernet có switch ở ba điểm đáng nhớ:

<div align="center">

| Khía cạnh | Ethernet có switch | Wi-Fi |
|:---|:---|:---|
| Đường truyền | Mỗi máy một sợi cáp riêng, gửi và nhận cùng lúc | Mọi máy chung một kênh sóng, mỗi lúc một máy gửi |
| Frame broadcast và multicast | Đi như unicast | Không có ACK nên mất là mất, và gửi ở tốc độ cơ bản thấp nhất (RFC 9119 mục 3.1) |
| Cho vào một bridge | Được | Card ở chế độ station bị Linux từ chối: `Device does not allow enslaving to a bridge` |

</div>

Điểm cuối hay gặp khi cho máy ảo dùng mạng bridge qua Wi-Fi. Frame Wi-Fi từ station lên access point chỉ có chỗ cho MAC của chính station, không có chỗ cho MAC của máy ảo đứng sau. Kernel vì vậy đánh dấu interface ở chế độ station là không bridge được ([core.c](https://github.com/torvalds/linux/blob/v6.8/net/wireless/core.c#L1384-L1387), [br_if.c](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_if.c#L592-L597)). Cách thường dùng là NAT, hoặc chế độ 4 địa chỉ (WDS) khi access point hỗ trợ.

## 6. Sai lầm thường gặp

1. **Coi LAN là vùng tin cậy.** Switch flood unicast tới máy khác ([switch.md](switch/switch.md) mục 2.1), và một ARP reply giả là đủ để đứng giữa hai máy ([arp.md](arp/arp.md) mục 5). Muốn riêng tư thì mã hóa.
2. **Nghĩ cùng switch hay cùng subnet là cùng LAN.** VLAN tách được hai máy trên cùng switch, cùng subnet ([vlan.md](vlan/vlan.md) mục 3).
3. **Để LAN quá lớn.** Mỗi máy phải xử lý mọi broadcast, và bảng ARP của Linux mặc định chỉ giữ 1024 dòng ([arp.md](arp/arp.md) mục 3).
4. **Dùng MAC để định danh thiết bị.** Điện thoại và laptop đổi MAC theo từng mạng Wi-Fi (mục 2.2).
5. **Bridge card Wi-Fi cho máy ảo.** Linux từ chối, vì station không gửi được frame mang MAC của máy khác (mục 5).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Con số hay lệnh |
|:---|:---|
| Kích thước frame Ethernet | 64 tới 1518 byte, 1522 byte khi có tag VLAN |
| Payload | 46 tới 1500 byte |
| Byte đầu của MAC | Bit 0 bằng 1 là multicast hay broadcast, bit 1 bằng 1 là đặt cục bộ |
| EtherType thường gặp | `0x0800` IPv4, `0x0806` ARP, `0x86dd` IPv6, `0x8100` tag VLAN |
| Xem MAC của interface | `ip link show eth0` |
| Xem bảng MAC, bảng ARP, bảng route | `bridge fdb show`, `ip neigh`, `ip route` |

</div>

- Một LAN là một miền broadcast. Switch chia miền va chạm, router và VLAN chia miền broadcast.
- Trong LAN, các máy tin nhau. Đừng coi LAN là vùng tin cậy.

## 8. Nguồn tham khảo

- R. Metcalfe, D. Boggs, "Ethernet: Distributed Packet Switching for Local Computer Networks", Communications of the ACM 19(7), 1976. [doi](https://doi.org/10.1145/360248.360253)
- IEEE 802.3-2022, *Ethernet*. [standards.ieee.org](https://standards.ieee.org/ieee/802.3/10422/)
- S. Deering, RFC 1112, *Host Extensions for IP Multicasting*, mục 6.4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1112)
- M. Crawford, RFC 2464, *Transmission of IPv6 Packets over Ethernet Networks*, mục 7. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2464)
- D. Eastlake, J. Abley, RFC 7042, *IANA Considerations and IETF Protocol and Documentation Usage for IEEE 802 Parameters*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7042)
- C. Perkins và cộng sự, RFC 9119, *Multicast Considerations over IEEE 802 Wireless Media*, mục 3.1. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9119)
- RFC 9724, *State of Affairs for Randomized and Changing Media Access Control (MAC) Addresses*. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9724)
- Linux v6.8: [`include/linux/etherdevice.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/etherdevice.h#L230), [`net/wireless/core.c`](https://github.com/torvalds/linux/blob/v6.8/net/wireless/core.c#L1384), [`net/bridge/br_if.c`](https://github.com/torvalds/linux/blob/v6.8/net/bridge/br_if.c#L592).
- Man page [ip-link(8)](https://man7.org/linux/man-pages/man8/ip-link.8.html).
