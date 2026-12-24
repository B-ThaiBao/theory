# NET_BUFFER (NDIS)

> Đọc sau [buffer.md](../buffer.md) và [sk_buff.md](../sk_buff/sk_buff.md). Note này nói về cấu trúc packet trong kernel Windows: phần NDIS (Network Driver Interface Specification), lớp nối TCPIP.sys với driver của card mạng.
>
> Điều đáng ngạc nhiên nhất: Windows không dùng bộ đếm tham chiếu cho packet như Linux. Driver nào tạo ra một `NET_BUFFER_LIST` thì sở hữu nó, và driver nhận được nó phải trả lại chứ không được tự giải phóng (mục 4). Nhờ luật đó, driver TUN của WireGuard đưa packet từ user space vào stack mà không chép một byte nào. Packet nằm ngay trong ring buffer của process, và chỗ trong ring chỉ được dùng lại khi NDIS trả packet về (mục 8.1).
>
> Note này không có lab chạy được, vì cần kernel Windows. Mọi chi tiết lấy từ tài liệu Microsoft Learn và từ source driver mã nguồn mở ở tag cố định: Wintun 0.14.1, tap-windows6 9.27.0 và Windows-driver-samples ở commit `bb68ed5e`.

## 1. Ý chính cần nắm

> NDIS 6 giữ packet ở ba cấp. `NET_BUFFER_LIST` (NBL) mang metadata chung, gọi là OOB. `NET_BUFFER` (NB) là một packet, chỉ ghi offset và độ dài trên một chuỗi MDL. MDL mô tả vùng nhớ chứa byte. Mỗi lời gọi NDIS chuyền cả một chuỗi NBL, và quyền sở hữu đi theo lời gọi: bên nhận phải trả NBL về cho bên tạo.

- **Là gì**: cấu trúc packet của NDIS từ bản 6.0, tức từ Windows Vista. Nó thay `NDIS_PACKET` của NDIS 5, và mọi thành phần của stack mạng Windows đều dùng nó, kể cả TCPIP.sys và Winsock ([NET_BUFFER Data Packaging](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-data-packaging)).
- **Để làm gì**: chuyền packet giữa ba loại driver. Protocol driver như TCPIP.sys tạo và dùng packet. Filter driver nằm giữa để xem hoặc sửa packet. Miniport driver điều khiển card mạng.
- **Vì sao ba cấp**: NB tách "packet nào" khỏi "byte nằm ở đâu", nên thêm header không phải chép dữ liệu (mục 3). NBL gom các packet có chung metadata, nên một lời gọi chở được nhiều packet (mục 2). MDL là cách chung của kernel Windows để mô tả bộ nhớ, nên driver dùng thẳng được buffer của user hay buffer DMA (mục 8).

## 2. Ba cấp NBL, NB và MDL

Hình dưới vẽ một chuỗi NBL. NBL 1 chở hai packet. Packet đầu dài 1514 byte, nằm vắt qua hai MDL, và có 40 byte trống phía trước.

<p align="center">
  <img src="images/nbl_structure.svg" alt="NET_BUFFER_LIST 1 nối tới NET_BUFFER_LIST 2; NBL 1 chở NET_BUFFER 1 và 2; NET_BUFFER 1 có DataOffset 40, DataLength 1514, trỏ vào chuỗi MDL a 256 byte và MDL b 2048 byte">
</p>

Các field quan trọng của từng cấp ([NET_BUFFER_LIST](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer_list), [NET_BUFFER](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer), [MDL](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ns-wdm-_mdl)):

<div align="center">

| Cấp | Field | Ý nghĩa |
|:---|:---|:---|
| NBL | `Next` | NBL kế tiếp trong chuỗi |
| NBL | `FirstNetBuffer` | NB đầu tiên mà NBL chở |
| NBL | `NetBufferListInfo[]` | Metadata OOB, áp dụng cho mọi NB trong NBL (mục 5) |
| NBL | `Context` | Vùng riêng của các driver, nới thêm được khi NBL đi qua stack |
| NBL | `SourceHandle` | NDIS dùng nó để biết phải trả NBL về driver nào |
| NBL | `Status` | Kết quả gửi, do miniport ghi trước khi trả NBL |
| NB | `Next` | NB kế tiếp trong cùng NBL |
| NB | `MdlChain` | Chuỗi MDL chứa byte của packet |
| NB | `DataOffset` | Số byte từ đầu chuỗi MDL tới đầu dữ liệu, cũng là số byte trống phía trước |
| NB | `DataLength` | Số byte đang dùng |
| NB | `CurrentMdl`, `CurrentMdlOffset` | MDL chứa byte đầu tiên đang dùng, và offset trong MDL đó |
| NB | `ProtocolReserved[6]`, `MiniportReserved[4]` | Vùng riêng của protocol driver và miniport driver |
| MDL | `Next`, `ByteCount` | MDL kế tiếp, và độ dài của buffer mà MDL mô tả |

</div>

Ba luật đi kèm:

- **Mọi NB trong một NBL dùng chung metadata.** Tài liệu ghi rằng mọi `NET_BUFFER` của một NBL có cùng thuộc tính trong `NetBufferListInfo` và `Context`. Khi gửi Ethernet, các NB của một NBL phải cùng loại frame, cùng MAC nguồn và đích, và cùng một kết nối TCP hay UDP ([Sending Ethernet Frames](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/sending-ethernet-frames)).
- **Khi nhận Ethernet, mỗi NBL chỉ chở một NB.** Miniport Ethernet phải gán đúng một `NET_BUFFER` cho mỗi NBL khi báo packet nhận được ([Indicating Received Ethernet Frames](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/indicating-received-ethernet-frames)). Lý do là mỗi packet nhận có thể đi tới một protocol khác nhau, và NDIS phải trả từng NBL về miniport độc lập với nhau.
- **Chỉ người tạo được sửa danh sách NB.** Driver nào đang giữ thì được nối hay tách các NBL, nhưng chỉ driver tạo ra NB mới được đổi `Next` của NB ([Network Data Structures](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/network-data-structures)).

> So với Linux: một skb là một packet và mang metadata riêng. Trên Windows, cặp NBL với một NB của nó mới tương ứng với một skb. Metadata nằm ở NBL, nên nhiều packet cùng kết nối dùng chung một bản.

## 3. Used data space và backfill

Tài liệu chia vùng dữ liệu của một NB làm hai phần ([NET_BUFFER Structure](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-structure)). Used data space là phần driver hiện tại đang dùng, dài `DataLength` byte. Unused data space là phần trước nó, dài `DataOffset` byte. Phần trống đó vẫn có thể chứa dữ liệu hợp lệ: khi nhận, nó giữ header mà driver tầng dưới đã đọc xong.

Hai thao tác đổi ranh giới, tương ứng với `skb_push` và `skb_pull` của Linux:

<div align="center">

| Thao tác | Làm gì | Dùng khi |
|:---|:---|:---|
| `NdisRetreatNetBufferDataStart(nb, n, backfill, alloc)` | Giảm `DataOffset` và tăng `DataLength` `n` byte | Gửi: thêm header phía trước |
| `NdisAdvanceNetBufferDataStart(nb, n, free_mdl, free)` | Tăng `DataOffset` và giảm `DataLength` `n` byte | Nhận: bỏ qua header đã đọc |

</div>

Khi phần trống không đủ, retreat không chép dữ liệu cũ. NDIS cấp một buffer mới cùng một MDL mô tả nó, rồi nối MDL đó vào đầu chuỗi ([NdisRetreatNetBufferDataStart](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisretreatnetbufferdatastart)). Buffer mới dài `n` cộng `backfill` byte, để lần retreat sau khỏi phải cấp nữa. Driver có thể truyền hàm cấp MDL của riêng mình, hoặc để NDIS dùng cách mặc định. Advance với `free_mdl` bằng `TRUE` thì giải phóng những MDL mà retreat đã cấp ([NdisAdvanceNetBufferDataStart](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisadvancenetbufferdatastart)).

Để ít khi phải cấp, NDIS báo cho protocol driver tổng số byte header mà các driver bên dưới cần, qua `DataBackFillSize` của `NDIS_BIND_PARAMETERS`. Protocol driver cấp sẵn chừng đó backfill khi tạo NB để gửi ([NET_BUFFER Data Packaging](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-data-packaging)). Đây là bản Windows của `needed_headroom` trên Linux.

Vì một header có thể nằm vắt qua hai MDL, driver đọc header bằng `NdisGetDataBuffer` ([NdisGetDataBuffer](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisgetdatabuffer)):

- Nếu các byte cần đọc nằm liền, hàm trả con trỏ thẳng vào buffer.
- Nếu không liền và driver đưa vào một vùng `Storage`, NDIS chép các byte đó vào `Storage` rồi trả con trỏ tới `Storage`.
- Nếu không liền mà không có `Storage`, hoặc `DataLength` nhỏ hơn số byte cần, hàm trả `NULL`.

**Ví dụ: bỏ VLAN tag khi nhận.** Driver mẫu MUX của Microsoft nhận frame Ethernet có VLAN tag 4 byte. Nó dời 12 byte địa chỉ MAC lên 4 byte, chép thông tin tag vào OOB, rồi advance 4 byte. Stack phía trên thấy một frame không còn tag, mà không có byte payload nào bị chép ([protocol.c](https://github.com/microsoft/Windows-driver-samples/blob/bb68ed5e770bce04dc5395ec9258dafab034184d/network/ndis/mux/driver/60/protocol.c#L3174-L3183)):

```c
pDst = (PVOID)((PUCHAR)pFrame + VLAN_TAG_HEADER_SIZE);

RtlMoveMemory(pDst, pFrame, 2 * ETH_LENGTH_OF_ADDRESS);

NET_BUFFER_LIST_INFO(NetBufferList, Ieee8021QNetBufferListInfo) = NdisPacket8021qInfo->Value;

NdisAdvanceNetBufferDataStart(NET_BUFFER_LIST_FIRST_NB(NetBufferList),
                              VLAN_TAG_HEADER_SIZE,
                              FALSE,
                              NULL);
```

Khi NBL được trả về, driver retreat lại đúng 4 byte trước khi trả cho miniport ([protocol.c](https://github.com/microsoft/Windows-driver-samples/blob/bb68ed5e770bce04dc5395ec9258dafab034184d/network/ndis/mux/driver/60/protocol.c#L3301-L3307)). Bước này bắt buộc vì luật ở mục 4: NBL phải về tay người tạo trong đúng hình dạng ban đầu.

## 4. Quyền sở hữu

Linux chia sẻ skb bằng bộ đếm tham chiếu, và ai giữ tham chiếu cuối thì giải phóng. NDIS làm khác: mỗi NBL luôn có đúng một chủ, và quyền sở hữu chuyển theo lời gọi hàm. Hình dưới vẽ hai chiều.

<p align="center">
  <img src="images/ownership.svg" alt="Khi gửi, NBL đi từ protocol driver qua filter xuống miniport, rồi được trả ngược lên qua các hàm complete; khi nhận, NBL đi từ miniport lên protocol, rồi được trả xuống qua các hàm return">
</p>

**Gửi.** Protocol driver gọi `NdisSendNetBufferLists`, và ngay lúc đó mất quyền với NBL, các NB, các MDL và metadata OOB ([NET_BUFFER_LIST](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer_list)). Nó không được đọc lại chúng cho tới khi NDIS gọi `ProtocolSendNetBufferListsComplete` ([NdisSendNetBufferLists](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ndis/nf-ndis-ndissendnetbufferlists)). Ba chi tiết đáng nhớ:

- Miniport giữ NBL tới khi gọi `NdisMSendNetBufferListsComplete`, và được complete theo thứ tự bất kỳ, gộp NBL của nhiều lần gửi vào một lần gọi.
- Complete không có nghĩa là packet đã lên dây. Dữ liệu có thể còn nằm trong hàng đợi của card mạng ([NdisMSendNetBufferListsComplete](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ndis/nf-ndis-ndismsendnetbufferlistscomplete)).
- Kết quả gửi nằm trong `Status` của từng NBL, không nằm trong giá trị trả về.

**Nhận.** Miniport gọi `NdisMIndicateReceiveNetBufferLists`. Protocol driver giữ NBL cho tới khi gọi `NdisReturnNetBufferLists`, và NDIS khi đó gọi `MiniportReturnNetBufferLists` để trả nó về miniport ([Receiving Network Data](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/receiving-network-data)). Trong lúc đó, buffer nhận ấy chưa dùng lại được cho packet mới.

> Nếu miniport sắp hết buffer nhận, nó báo packet với cờ `NDIS_RECEIVE_FLAGS_RESOURCES`. Khi đó NDIS lấy lại NBL ngay khi hàm nhận của protocol driver trả về. Protocol driver phải chép dữ liệu cần giữ, và không được giữ NBL ([ProtocolReceiveNetBufferLists](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ndis/nc-ndis-protocol_receive_net_buffer_lists)). Vì vậy một driver giữ NBL nhận được quá lâu có thể làm miniport cạn buffer, và khi đó mọi protocol phải chép dữ liệu.

`SourceHandle` cho NDIS biết phải trả NBL về đâu. Protocol driver đặt nó bằng handle của binding, còn miniport đặt nó bằng handle của adapter ([Sending Network Data](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/sending-network-data)). Filter driver chuyển tiếp NBL thì phải trả nó về trong đúng hình dạng đã nhận. Driver mẫu filter của Microsoft ghi luật đó ngay trong hàm complete ([filter.c](https://github.com/microsoft/Windows-driver-samples/blob/bb68ed5e770bce04dc5395ec9258dafab034184d/network/ndis/filter/filter.c#L1214-L1220)):

```c
//
// If your filter has modified any NBLs (or NBs, MDLs, etc) in your
// FilterSendNetBufferLists handler, you must undo the modifications here.
// In general, NBLs must be returned in the same condition in which you had
// you received them.  (Exceptions: the NBLs can be re-ordered on the linked
// list, and the scratch fields are don't-care).
//
```

## 5. Metadata OOB

Metadata của một NBL nằm trong mảng `NetBufferListInfo[]`, đọc và ghi bằng macro `NET_BUFFER_LIST_INFO(nbl, id)` ([NET_BUFFER_LIST_INFO](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblaccessors/nf-nblaccessors-net_buffer_list_info)). Mỗi ô dài đúng một con trỏ, và giá trị nằm ngay trong ô, không phải con trỏ tới một struct khác. Các ô hay gặp, kèm field tương ứng của Linux:

<div align="center">

| `id` | Chứa gì | Tương ứng trong `sk_buff` |
|:---|:---|:---|
| `TcpIpChecksumNetBufferListInfo` | Gửi: checksum nào card mạng phải tính. Nhận: kết quả card mạng đã kiểm | `ip_summed`, `csum_start`, `csum_offset` |
| `TcpLargeSendNetBufferListInfo` | MSS và vị trí header TCP cho large send offload (LSO) | `gso_size` của skb TCP |
| `UdpSegmentationOffloadInfo` | MSS cho UDP segmentation offload (USO) | `gso_size` của skb UDP |
| `TcpRecvSegCoalesceInfo` | Thông tin khi card mạng gộp segment lúc nhận (RSC) | GRO |
| `Ieee8021QNetBufferListInfo` | VLAN ID và priority | `vlan_tci` |
| `NetBufferListHashValue` | Hash RSS do card mạng hay TCP/IP tính | `hash` |
| `NetBufferListFrameType` | EtherType của frame nhận | `protocol` |

</div>

Các field trên lấy từ [NDIS_NET_BUFFER_LIST_INFO](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblinfo/ne-nblinfo-ndis_net_buffer_list_info). Một NBL mang thông tin LSO hay USO chỉ chở đúng một NB ([LSO](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbllso/ns-nbllso-ndis_tcp_large_send_offload_net_buffer_list_info), [USO](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbluso/ns-nbluso-ndis_udp_segmentation_offload_net_buffer_list_info)). NB đó là một super-packet, giống skb có `gso_size` trên Linux.

Dữ liệu riêng của từng driver nằm ở hai chỗ. `ProtocolReserved` và `MiniportReserved` là các ô cố định trong NBL và NB. `NET_BUFFER_LIST_CONTEXT` là một vùng nới thêm được, dùng cùng mô hình với dữ liệu: phần trống nằm phía trước, và `Offset` là số byte trống ([NET_BUFFER_LIST_CONTEXT](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer_list_context)). Vai trò của nó giống `cb[48]` trong skb, nhưng mỗi driver xin thêm chỗ được bằng `NdisAllocateNetBufferListContext`.

## 6. Cấp phát, clone và fragment

NBL và NB phải lấy từ pool của NDIS. Driver không được tự dựng chúng trong bộ nhớ riêng hay trên stack ([NdisAllocateNetBufferPool](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisallocatenetbufferpool)). Khi tạo pool bằng `NdisAllocateNetBufferListPool`, driver chọn có cấp sẵn một NB, một MDL và buffer dữ liệu cho mỗi NBL hay không ([NdisAllocateNetBufferListPool](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisallocatenetbufferlistpool)). Hàm `NdisAllocateNetBufferAndNetBufferList` nhận thẳng một chuỗi MDL có sẵn. Cả hai driver ở mục 8 dùng hàm này để gói buffer của chính mình thành packet.

Ba hàm tạo NBL con từ một NBL có sẵn, và cả ba đều không chép dữ liệu ([Derived NET_BUFFER_LIST Structures](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/derived-net-buffer-list-structures)):

<div align="center">

| Hàm | Tạo ra | Tương ứng trên Linux |
|:---|:---|:---|
| `NdisAllocateCloneNetBufferList` | Bản sao trỏ vào cùng buffer. MDL chỉ dùng chung khi truyền `NDIS_CLONE_FLAGS_USE_ORIGINAL_MDLS`, còn không thì NDIS cấp MDL mới trỏ vào buffer cũ | `skb_clone` |
| `NdisAllocateFragmentNetBufferList` | Các NB con, mỗi cái dài tối đa `MaximumLength`, có chừa sẵn chỗ cho header mới | Cắt GSO bằng phần mềm |
| `NdisAllocateReassembledNetBufferList` | Một NB nối dữ liệu của nhiều NB | Ráp fragment, `frag_list` |

</div>

Khác với `dataref` của Linux, NDIS không tự đếm số bản con. Driver tạo bản con phải tự đặt `ParentNetBufferList` cho con và tự tăng giảm `ChildRefCount` của cha. Nó chỉ được giải phóng cha khi mọi con đã được trả về, và NDIS không kiểm tra luật này ([Relationships Between NET_BUFFER_LIST Generations](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/relationships-between-net-buffer-list-generations)).

## 7. So sánh với sk_buff

<div align="center">

| | Linux `sk_buff` | Windows NBL và NB |
|:---|:---|:---|
| Một descriptor chở | Một packet | NBL: nhiều packet. NB: một packet |
| Metadata | Trong mỗi skb | Trong NBL, chung cho mọi NB của nó |
| Byte của packet | Vùng head liền, cộng `frags` | Chuỗi MDL, bắt đầu từ `DataOffset` |
| Thêm header | `skb_push`. Thiếu headroom thì cấp lại head và chép | `NdisRetreatNetBufferDataStart`. Thiếu backfill thì nối MDL mới, không chép |
| Đọc header liền mạch | `skb_header_pointer`, `pskb_may_pull` | `NdisGetDataBuffer` |
| Chừa chỗ cho header | `MAX_TCP_HEADER`, `needed_headroom` | `DataBackFillSize` |
| Vùng riêng của từng tầng | `cb[48]` | `ProtocolReserved`, `MiniportReserved`, context |
| Chia sẻ | `skb_clone`, bộ đếm `users` và `dataref` | Clone NBL, chủ duy nhất, trả về người tạo |
| Ai giải phóng | Ai giữ tham chiếu cuối cùng | Chỉ người tạo, sau khi được trả về |
| Gom packet | GSO, GRO, danh sách skb | Chuỗi NBL, nhiều NB mỗi NBL, LSO, USO, RSC |

</div>

## 8. Ứng dụng trong driver mã nguồn mở

DTK và MDD không viết driver mạng cho Windows, nên ví dụ thật ở đây lấy từ hai driver TUN/TAP mà VPN dùng. Cả hai giải cùng bài toán ở [tcp-ip.md](../../model/tcp-ip/tcp-ip.md) mục 7.1: đưa packet qua lại giữa stack mạng và một process. Cách mỗi driver dùng NBL quyết định nó chép bao nhiêu lần.

### 8.1. Wintun

**Bài toán.** Wintun là driver TUN tầng 3 mà WireGuard dùng trên Windows ([README.md](https://github.com/WireGuard/wintun/blob/0.14.1/README.md#L4)). Process VPN cần đọc packet mà stack Windows gửi ra, và đưa packet đã giải mã vào stack. Nếu mỗi packet là một lần `ReadFile` hay `WriteFile`, mỗi packet tốn một IRP và một lần chuyển giữa user space và kernel.

**Cách làm.** Process cấp hai ring trong một lần `VirtualAlloc`, rồi đăng ký chúng với driver qua IOCTL ([session.c](https://github.com/WireGuard/wintun/blob/0.14.1/api/session.c#L85-L86), [L117-L125](https://github.com/WireGuard/wintun/blob/0.14.1/api/session.c#L117-L125)). Driver khóa các trang đó bằng `MmProbeAndLockPages` và map chúng vào không gian kernel ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L642-L653)). Từ đó hai bên đọc và ghi cùng một vùng nhớ, mỗi bên tiến con trỏ `Head` hay `Tail` của mình.

<p align="center">
  <img src="images/wintun.svg" alt="Stack Windows gửi NBL xuống TunSendNetBufferLists, hàm này chép packet vào Send ring rồi trả NBL ngay; TunProcessReceiveData dựng NBL có MDL trỏ vào Receive ring và gửi lên stack, NBL được trả về sau">
</p>

- **Stack gửi ra, process đọc: chép một lần.** `TunSendNetBufferLists` giữ chỗ trong ring cho cả lô NBL, rồi chép từng NB vào ô của nó bằng `NdisGetDataBuffer`, với `Storage` chính là ô trong ring ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L316-L330)). Byte vào ring xong là driver complete NBL ngay, theo đúng thứ tự trong ring ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L347-L357)). NBL vì vậy không phải chờ process đọc, và process đọc packet ngay tại chỗ trong ring.
- **Process ghi vào, stack nhận: không chép.** Thread nhận của driver dựng một partial MDL trỏ đúng vào packet trong ring, rồi gói nó thành NBL với `DataOffset` bằng 0 ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L527-L540)):

```c
VOID *PacketAddr =
    (UCHAR *)MmGetMdlVirtualAddress(Ctx->Device.Receive.Mdl) + (ULONG)(Packet->Data - (UCHAR *)Ring);
MDL *Mdl = IoAllocateMdl(PacketAddr, PacketSize, FALSE, FALSE, NULL);
if (!Mdl)
    goto skipNbl;
IoBuildPartialMdl(Ctx->Device.Receive.Mdl, Mdl, PacketAddr, PacketSize);
NET_BUFFER_LIST *Nbl = NdisAllocateNetBufferAndNetBufferList(Ctx->NblPool, 0, 0, Mdl, 0, PacketSize);
if (!Nbl)
    goto cleanupMdl;
Nbl->SourceHandle = Ctx->MiniportAdapterHandle;
```

Luật sở hữu của mục 4 là thứ làm việc không chép này an toàn. Byte trong ring thuộc về NBL cho tới khi NDIS trả NBL về `TunReturnNetBufferLists`. Chỉ lúc đó driver mới tiến `Head` của ring, theo đúng thứ tự, để process ghi đè chỗ đó ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L419-L431)). Khi đóng session, driver chờ mọi NBL trở về rồi mới mở khóa các trang của ring ([wintun.c](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c#L579-L581)).

### 8.2. tap-windows6

**Bài toán.** tap-windows6 là driver TAP của OpenVPN, thiết kế cũ hơn. Process đọc và ghi từng packet bằng `ReadFile` và `WriteFile`, mỗi packet một IRP.

**Cách làm khi stack gửi ra.** Driver chép hai lần. Lần đầu chép NB vào một `TAP_PACKET` trong bộ nhớ kernel bằng `NdisGetDataBuffer` ([txpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/txpath.c#L542-L556)), để complete NBL được ngay. Lần sau chép `TAP_PACKET` vào buffer của `ReadFile` khi process đọc ([txpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/txpath.c#L331-L343)). Comment trong code tự nhận lần chép đầu là "unnecessary performance bottleneck", và cho rằng chấp nhận được vì adapter đang chạy ở 100 Mbps ([txpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/txpath.c#L450-L458)).

**Cách làm khi process ghi vào.** Với frame từ 60 byte trở lên, driver không chép. NB dùng luôn MDL của IRP `WriteFile`, tức chính các trang bộ nhớ của process, với `DataOffset` trỏ tới đầu frame ([rxpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/rxpath.c#L538-L552)). IRP được giữ ở trạng thái pending ([rxpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/rxpath.c#L580-L590)), và chỉ hoàn tất khi NDIS trả NBL về ([rxpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/rxpath.c#L297-L317)). Process vì vậy không được dùng lại buffer đó cho tới khi `WriteFile` xong. Frame ngắn hơn 60 byte phải chép vào buffer mới để đệm cho đủ độ dài tối thiểu của Ethernet ([rxpath.c](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/rxpath.c#L422-L507)).

<div align="center">

| | Wintun 0.14.1 | tap-windows6 9.27.0 |
|:---|:---|:---|
| Kênh với process | Hai ring dùng chung, khóa trang một lần | Một IRP cho mỗi packet |
| Stack gửi ra | Chép 1 lần, vào ring | Chép 2 lần |
| Process ghi vào | Không chép: MDL trỏ vào ring | Không chép với frame từ 60 byte: MDL của IRP |
| Khi nào trả chỗ cho process | Khi NDIS trả NBL, theo thứ tự ring | Khi NDIS trả NBL, IRP hoàn tất |

</div>

## 9. Sai lầm thường gặp

1. **Giải phóng NBL nhận được.** NBL thuộc về miniport đã tạo ra nó. Bên nhận chỉ được trả về bằng `NdisReturnNetBufferLists` (mục 4).
2. **Đọc NBL sau khi đã gửi.** Gọi `NdisSendNetBufferLists` xong là mất quyền. Phải chờ hàm complete mới được đọc lại hay giải phóng.
3. **Giữ NBL khi có `NDIS_RECEIVE_FLAGS_RESOURCES`.** Cờ đó nghĩa là miniport sắp cạn buffer. Chép dữ liệu cần giữ rồi trả về ngay.
4. **Trả NBL mà không khôi phục.** Retreat hay advance lúc xử lý thì phải làm ngược lại trước khi trả. Nối hay tách MDL thì phải nối lại như cũ (mục 3).
5. **Giả định header nằm trọn trong MDL đầu.** Header có thể vắt qua nhiều MDL. Đọc bằng `NdisGetDataBuffer` với một vùng `Storage`.
6. **Gom packet khác kết nối vào cùng một NBL.** Mọi NB trong NBL dùng chung OOB. Packet của kết nối khác cần NBL riêng (mục 2).
7. **Tự dựng NBL hay NB ngoài pool của NDIS.** Chúng phải đến từ pool cấp bằng `NdisAllocateNetBufferListPool` hay `NdisAllocateNetBufferPool` (mục 6).
8. **Tin complete nghĩa là packet đã lên dây.** Complete chỉ nghĩa là miniport đã nhận xong việc. Dữ liệu có thể còn trong hàng đợi của card mạng.

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Hàm hoặc field |
|:---|:---|
| Packet tiếp theo trong NBL | `NET_BUFFER_NEXT_NB(nb)` |
| NBL tiếp theo trong chuỗi | `NET_BUFFER_LIST_NEXT_NBL(nbl)` |
| Thêm header | `NdisRetreatNetBufferDataStart` |
| Bỏ header | `NdisAdvanceNetBufferDataStart` |
| Đọc header liền mạch | `NdisGetDataBuffer` với `Storage` |
| Đọc hay ghi metadata | `NET_BUFFER_LIST_INFO(nbl, id)` |
| Gửi, rồi lấy lại | `NdisSendNetBufferLists`, `ProtocolSendNetBufferListsComplete` |
| Nhận, rồi trả | `NdisMIndicateReceiveNetBufferLists`, `NdisReturnNetBufferLists` |
| Gói buffer có sẵn thành packet | `NdisAllocateNetBufferAndNetBufferList` với chuỗi MDL |
| Clone không chép dữ liệu | `NdisAllocateCloneNetBufferList` |

</div>

- NBL mang metadata, NB là một packet, MDL mô tả bộ nhớ.
- `DataOffset` là số byte trống phía trước. Tổng vùng dữ liệu bằng `DataOffset` cộng `DataLength`.
- Mỗi NBL có đúng một chủ. Gửi thì chờ complete, nhận thì phải trả về.
- Khi nhận Ethernet, mỗi NBL chở đúng một NB.

## 11. Nguồn tham khảo

- Microsoft Learn, cấu trúc: [NET_BUFFER_LIST](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer_list), [NET_BUFFER](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer), [NET_BUFFER_LIST_CONTEXT](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nbl/ns-nbl-net_buffer_list_context), [MDL](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ns-wdm-_mdl), [Using MDLs](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/using-mdls).
- Microsoft Learn, khái niệm: [NET_BUFFER Structure](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-structure), [Retreat and Advance Operations](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/retreat-and-advance-operations), [NET_BUFFER Data Packaging](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/net-buffer-data-packaging), [Sending Network Data](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/sending-network-data), [Receiving Network Data](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/receiving-network-data), [Derived NET_BUFFER_LIST Structures](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/derived-net-buffer-list-structures).
- Microsoft Learn, hàm: [NdisRetreatNetBufferDataStart](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisretreatnetbufferdatastart), [NdisGetDataBuffer](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblapi/nf-nblapi-ndisgetdatabuffer), [NdisMIndicateReceiveNetBufferLists](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ndis/nf-ndis-ndismindicatereceivenetbufferlists), [NDIS_NET_BUFFER_LIST_INFO](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/nblinfo/ne-nblinfo-ndis_net_buffer_list_info).
- Wintun 0.14.1: [`driver/wintun.c`](https://github.com/WireGuard/wintun/blob/0.14.1/driver/wintun.c) và [`api/session.c`](https://github.com/WireGuard/wintun/blob/0.14.1/api/session.c).
- tap-windows6 9.27.0: [`src/txpath.c`](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/txpath.c) và [`src/rxpath.c`](https://github.com/OpenVPN/tap-windows6/blob/9.27.0/src/rxpath.c).
- Windows-driver-samples `bb68ed5e`: [NDIS filter](https://github.com/microsoft/Windows-driver-samples/blob/bb68ed5e770bce04dc5395ec9258dafab034184d/network/ndis/filter/filter.c) và [MUX](https://github.com/microsoft/Windows-driver-samples/blob/bb68ed5e770bce04dc5395ec9258dafab034184d/network/ndis/mux/driver/60/protocol.c).
