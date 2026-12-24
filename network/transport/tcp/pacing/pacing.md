# Pacing trong TCP (TCP pacing)

> Đọc sau [congestion.md](../congestion/congestion.md), nhất là mục 2.2 về tốc độ pacing và mục 7.2 về idle restart, và [segmentation.md](../segmentation/segmentation.md) mục 3.2 về cỡ gói TSO. Note này đi qua cách Linux dàn đều các segment của một kết nối: tốc độ pacing được tính ra sao, mỗi gói được gắn thời điểm rời đi thế nào, timer của TCP và qdisc fq giữ gói lại ra sao, và pacing đổi gì trong ba tình huống đo được.
>
> Điều đáng ngạc nhiên nhất: Linux tính tốc độ pacing cho mọi socket TCP, nhưng với CUBIC và qdisc mặc định fq_codel thì không dùng nó để dàn gói. Không có pacing, mỗi ACK cho hai segment rời máy cách nhau vài micro giây. Bật pacing lên, chúng cách nhau đúng 1448 byte chia cho tốc độ pacing, tới từng micro giây (mục 5). Riêng 10 segment đầu của kết nối thì không bao giờ được dàn đều.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8 với HZ=1000, g++ 11.4, glibc 2.35, iproute2 5.15 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` và `sch_fq` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Pacing là dàn các segment của một cửa sổ ra khắp RTT thay vì gửi một lèo. Linux tính tốc độ pacing cho mỗi socket, gắn cho mỗi gói thời điểm sớm nhất được rời máy, rồi để timer của TCP hay qdisc fq giữ gói tới đúng lúc đó. Pacing chỉ chạy khi có qdisc fq, BBR, hay option `SO_MAX_PACING_RATE`.

- **Là gì**: cách bên gửi giãn các segment theo thời gian, theo một tốc độ lớn hơn tốc độ giao dữ liệu một chút. Tốc độ do TCP tính, còn việc giữ gói do TCP hay fq làm.
- **Để làm gì**: để burst không làm tràn hàng đợi nông của router, để hàng đợi ngắn hơn, và để giới hạn tốc độ của từng socket mà không cần cấu hình `tc`.
- **Vì sao ACK không đủ để dàn đều**: ACK chỉ cho phép gửi, không chọn lúc gửi. Mỗi ACK trong slow start cho hai segment, còn sau một lúc nằm yên thì cả cwnd được phép cùng lúc. Card mạng đẩy chúng ra ở tốc độ của link đầu tiên, thường nhanh hơn chỗ hẹp nhất trên đường nhiều lần.

## 2. Burst khi không có pacing

Không có pacing, TCP gửi ngay khi cwnd cho phép, nên thời điểm gửi do ACK quyết định. Bảng dưới là những lúc cwnd mở ra cho nhiều segment cùng lúc:

<div align="center">

| Lúc | Số segment được gửi liền nhau | Đo trong note |
|:---|:---|:---|
| Vừa bắt tay xong | 10, cwnd ban đầu | Mục 5: 10 segment rời máy trong 43 tới 53 µs |
| Mỗi ACK trong slow start | 2: một thay segment vừa được ACK, một do cwnd tăng | Mục 5: hai segment cách nhau 3 tới 11 µs |
| ACK phủ nhiều segment, vì delayed ACK hay GRO ở bên nhận | Bằng số segment được ACK, cộng phần cwnd tăng | Không đo |
| Gửi lại sau lúc nằm yên, khi idle restart tắt | Cả cwnd | Mục 6: 65 segment, 15 segment bị mất |
| Ứng dụng có dữ liệu sau một lúc gửi ít | Phần cwnd chưa dùng tới | Không đo |

</div>

Router ở chỗ hẹp nhất nhận cả loạt gói ở tốc độ của link phía trước nó, nhưng chỉ chuyển đi ở tốc độ của link phía sau. Một loạt N segment vì vậy cần gần N chỗ trong hàng đợi của router. Hàng đợi nhỏ hơn thì phần dư bị bỏ, dù tốc độ trung bình của bên gửi không vượt link. Pacing đổi loạt đó thành một dòng đều, nên hàng đợi chỉ phải chứa phần chênh giữa tốc độ pacing và tốc độ link.

## 3. Tốc độ pacing

### 3.1. Công thức

Sau mỗi ACK, `tcp_cong_control` gọi `tcp_update_pacing_rate` ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L3553), [L929-L961](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L929-L961)). Hàm cũng chạy một lần khi bắt tay xong ([tcp_input.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c#L6747-L6748)). Nó đặt `sk_pacing_rate`, tính bằng byte mỗi giây:

$$
\texttt{pacing\_rate} = r \times \frac{\texttt{mss} \times \max(\texttt{cwnd},\ \texttt{packets\_out})}{\texttt{srtt}}, \qquad r = \begin{cases} 2 & \texttt{cwnd} < \texttt{ssthresh} / 2 \\ 1.2 & \text{otherwise} \end{cases}
$$

Phân số chính là tốc độ giao dữ liệu của RTT vừa qua: cwnd segment trong một srtt. Hệ số r đặt tốc độ pacing cao hơn con số đó:

- **2 lần trong slow start.** Cwnd gấp đôi mỗi RTT, nên RTT sau bên gửi phải được gửi nhanh gấp đôi. Mục `tcp_pacing_ss_ratio` của tài liệu sysctl nói đúng lý do này ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L941-L948)).
- **1.2 lần sau đó.** Dư 20% để thăm dò thêm một chút, và để pacing không bao giờ là chỗ chậm nhất ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L950-L956)).
- **Ranh giới là nửa ssthresh, không phải ssthresh.** Khi cwnd đã tới nửa ssthresh, slow start sắp dừng, nên Linux hạ hệ số sớm.

Hai hệ số là sysctl `tcp_pacing_ss_ratio` (200) và `tcp_pacing_ca_ratio` (120). Kết quả không vượt `sk_max_pacing_rate`, giới hạn do `SO_MAX_PACING_RATE` đặt (mục 7). Module có hook `cong_control`, như BBR, tự đặt tốc độ của mình và không đi qua hàm này ([congestion.md](../congestion/congestion.md) mục 8).

Lab ở mục 5 in tốc độ này mỗi 20 ms, ở lần chạy không có pacing. Lúc đầu cwnd 10 và srtt 40.2 ms, nên tốc độ là 2 × 10 × 1448 byte / 40.2 ms = 5.76 Mbit/s. Lúc 163.7 ms, HyStart đặt ssthresh 72, và cwnd không còn dưới 36. Hệ số vì vậy rơi từ 2.00 xuống 1.20: dòng 160.6 ms còn 29.56 Mbit/s, dòng 180.8 ms chỉ còn 19.00 Mbit/s. Tới 280 ms, tốc độ là 12.05 Mbit/s, tức 1.2 lần link 10 Mbit/s. Khi hàng đợi ở router đã đầy, cwnd / srtt đúng bằng tốc độ của link.

> Tốc độ này được tính cho mọi socket TCP, kể cả khi không ai dùng nó để dàn gói. `ss -tin` in nó thành `pacing_rate`, kèm giới hạn sau dấu `/` nếu socket có `SO_MAX_PACING_RATE`.

### 3.2. Những nơi dùng tốc độ pacing

<div align="center">

| Nơi dùng | Dùng thế nào | Khi nào |
|:---|:---|:---|
| Đồng hồ `tcp_wstamp_ns` (mục 4.2) | Khoảng cách giữa hai gói bằng độ dài gói chia tốc độ | Socket có pacing |
| TSO autosize ([segmentation.md](../segmentation/segmentation.md) mục 3.2) | Mỗi gói TSO chứa khoảng 1 ms dữ liệu, ít nhất 2 segment | Mọi socket |
| TCP Small Queues (mục 4.5) | Dưới TCP chỉ có khoảng 1 ms dữ liệu của socket | Mọi socket, có thêm trần khi không pacing |
| HyStart của CUBIC ([congestion.md](../congestion/congestion.md) mục 3.3) | Ngưỡng chuỗi ACK cộng thêm tối đa 1 ms | Trong slow start |
| Qdisc fq, với gói không mang thời điểm rời đi | fq tự giãn gói theo `sk_pacing_rate` | Gói UDP đi qua fq |

</div>

Dòng TSO autosize và dòng TCP Small Queues đều dùng `sk_pacing_rate >> sk_pacing_shift`, với `sk_pacing_shift` mặc định 10, tức tốc độ chia 1024, khoảng 1 ms dữ liệu ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2005-L2020), [L2597-L2642](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2597-L2642), [sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3494-L3496)). Wi-Fi hạ con số này: mac80211 đặt 7, tức khoảng 8 ms dữ liệu, để có đủ dữ liệu gom thành frame lớn ([main.c](https://github.com/torvalds/linux/blob/v6.8/net/mac80211/main.c#L767)). HyStart dùng tốc độ trong `hystart_ack_delay` ([tcp_cubic.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_cubic.c#L375-L384)), còn fq dùng nó ở nhánh gói không có thời điểm rời đi ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L724-L735)).

## 4. Thời điểm rời đi của gói

Từ kernel 4.20, TCP dùng mô hình thời điểm rời đi sớm nhất (earliest departure time, EDT, commit [ab408b6dc744](https://github.com/torvalds/linux/commit/ab408b6dc7449c0f791e9e5f8de72fa7428584f2)). TCP tự tính lúc mỗi gói được rời máy và ghi vào gói. Nơi giữ gói, timer của TCP hay fq, chỉ việc chờ tới lúc đó. Hình dưới là đường đi của một gói:

<p align="center">
  <img src="images/pacing_path.svg" alt="Sơ đồ. Bên trái là đường gửi của TCP: tcp_update_pacing_rate tính sk_pacing_rate bằng 2 hay 1.2 lần cwnd nhân MSS chia srtt mỗi ACK; tcp_write_xmit gửi khi in_flight nhỏ hơn cwnd và dưới TCP còn ít hơn 1 ms dữ liệu; __tcp_transmit_skb ghi skb tstamp bằng tcp_wstamp_ns rồi cộng độ dài chia tốc độ; qdisc của card mạng; card mạng. Bên phải là hai chỗ giữ gói: tcp_pacing_check hẹn hrtimer khi tcp_wstamp_ns còn ở tương lai, tcp_pace_kick gọi lại tcp_write_xmit; fq_dequeue giữ flow tới time_to_send bằng skb tstamp. Bảng dưới: SK_PACING_NONE với CUBIC và fq_codel thì không ai giữ gói, SK_PACING_NEEDED với BBR hay SO_MAX_PACING_RATE thì timer của TCP giữ, SK_PACING_FQ do fq đặt thì fq giữ">
</p>

### 4.1. Trạng thái pacing của socket

Mỗi socket có một trường `sk_pacing_status` với ba giá trị ([sock.h](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L533-L537)). Giá trị đó quyết định ai giữ gói:

<div align="center">

| Trạng thái | Ai đặt | Ai giữ gói |
|:---|:---|:---|
| `SK_PACING_NONE` | Mặc định của mọi socket | Không ai, đồng hồ `tcp_wstamp_ns` không tiến |
| `SK_PACING_NEEDED` | BBR khi khởi tạo, hay `setsockopt(SO_MAX_PACING_RATE)` với giá trị khác `~0U` | Timer của TCP (mục 4.3) |
| `SK_PACING_FQ` | Qdisc fq, khi gói của socket đi qua nó | fq (mục 4.4) |

</div>

BBR đổi NONE thành NEEDED khi khởi tạo ([tcp_bbr.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_bbr.c#L1078)). `SO_MAX_PACING_RATE` cũng vậy, trừ khi giá trị là `~0U`, nghĩa là không giới hạn ([sock.c](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1160-L1180)). fq đặt FQ cho mọi socket có gói đi qua, đè lên NEEDED ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L384-L391), [L437-L442](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L437-L442)). Vì vậy khi có fq, timer của TCP không chạy. CUBIC hay Reno với qdisc fq_codel, mặc định của Ubuntu, hay với noqueue của veth, ở lại NONE và không có pacing.

### 4.2. Đồng hồ tcp_wstamp_ns

Socket giữ một đồng hồ `tcp_wstamp_ns`, thời điểm sớm nhất gói kế tiếp được rời máy. Mỗi lần gửi một gói, `__tcp_transmit_skb` làm ba bước ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1298-L1300), [L1242-L1264](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1242-L1264)):

1. **Không để đồng hồ ở quá khứ.** `tcp_wstamp_ns` = max(`tcp_wstamp_ns`, bây giờ).
2. **Ghi vào gói.** `skb->tstamp` nhận giá trị đó. fq đọc trường này ở mục 4.4.
3. **Cho đồng hồ tiến**, nếu socket không ở NONE. Khoảng tiến là thời gian để gửi gói ở tốc độ pacing, trừ phần bù cho lần gửi trễ:

$$
\Delta = \frac{\texttt{len}}{\texttt{pacing\_rate}} - \min\left(\frac{\texttt{len}}{2 \times \texttt{pacing\_rate}},\ \texttt{credit}\right)
$$

Trong đó `len` là phần dữ liệu của gói, không tính header. `credit` là khoảng đồng hồ vừa phải nhảy tới ở bước 1 vì gói được gửi muộn hơn lịch, do timer hay hệ điều hành chậm. Gửi muộn bao nhiêu thì gói sau được sớm bấy nhiêu, nhưng không quá nửa khoảng.

Đồng hồ chỉ tiến khi socket đã gửi ít nhất 10 segment dữ liệu (`data_segs_out` ≥ 10), như comment trong code ghi lại cách fq gốc không pacing 10 MSS đầu. Bộ đếm tăng trước khi đồng hồ tiến ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1440)), nên segment thứ 10 là segment đầu làm đồng hồ tiến, và segment thứ 11 là segment đầu có thể phải chờ. 10 segment đầu, tức cả cwnd ban đầu, luôn đi liền nhau.

Lần chạy có pacing trong lab ở mục 5 cho thấy từng quy tắc:

- **Segment 11 đi ngay khi ACK đầu về**, lúc 41.295 ms. Đồng hồ lúc đó chỉ ở khoảng 2 ms, nên nó nhảy tới 41.295 ms, và credit gần 39 ms.
- **Segment 12 đi sau 0.917 ms**, nửa khoảng. Tốc độ lúc đó là 2 × 11 × 1448 byte / 40.2 ms, một khoảng đầy là 1.83 ms. Credit lớn nên phần trừ đạt mức trần, một nửa.
- **Segment 13 đi sau đủ 1.833 ms**, vì segment 12 đi đúng lịch và không còn credit.
- **Các khoảng ngắn dần khi cwnd tăng**, rồi đứng ở 1.148 ms khi cwnd là 20 và srtt 45.9 ms. Tốc độ lúc đó là 10.08 Mbit/s, và 1448 byte ở tốc độ đó mất đúng 1.149 ms.

### 4.3. Pacing trong TCP

Khi socket ở NEEDED, `tcp_write_xmit` hỏi `tcp_pacing_check` trước mỗi gói ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2737-L2738), [L2555-L2572](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2555-L2572)). Nếu `tcp_wstamp_ns` còn ở tương lai, hàm hẹn một hrtimer tới đúng thời điểm đó và dừng vòng gửi. Timer dùng `CLOCK_MONOTONIC`, chạy trong softirq và gắn với CPU đang chạy ([tcp_timer.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c#L859-L861)). Khi nó nổ, `tcp_pace_kick` gọi `tcp_tsq_handler`, và hàm này gọi lại `tcp_write_xmit` ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1228-L1240), [L1062-L1088](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L1062-L1088)). Mỗi gói được giữ tốn một lần hẹn timer.

Cơ chế này có từ kernel 4.13 (commit [218af599fa63](https://github.com/torvalds/linux/commit/218af599fa635b107cfe10acf3249c4dfe5e4123)). Commit đó giải thích lý do: BBR cần pacing, nhưng nhiều máy dùng fq_codel hay AQM khác thay vì fq. Nó cũng ghi một khác biệt với fq: TCP không tính header khi pacing. Mục 7 đo khác biệt đó.

### 4.4. Qdisc fq

fq (Fair Queue) là qdisc làm hai việc: chia gói theo flow, và giữ gói tới đúng thời điểm ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L15-L31)). Mỗi socket là một flow. Gói không thuộc socket nào, hay thuộc socket đang listen như SYN-ACK, được chia flow theo hash ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L345-L382)). Một gói đi qua fq theo bốn bước:

1. **Lấy thời điểm.** `fq_enqueue` đặt `time_to_send` bằng `skb->tstamp`, hay bằng bây giờ nếu gói không có ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L544-L558)). Gói hẹn xa hơn `horizon`, mặc định 10 s, bị bỏ.
2. **Xếp vào flow.** Mỗi flow giữ tối đa `flow_limit` gói, mặc định 100, gói thứ 101 bị bỏ ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L563-L566)).
3. **Giữ flow chưa tới giờ.** `fq_dequeue` đi vòng qua các flow. Gói đầu của một flow chưa tới `time_to_send` thì flow bị đưa vào cây `delayed`, sắp theo thời điểm, gọi là throttled ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L681-L691), [L217-L239](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L217-L239)). Watchdog của qdisc hẹn hrtimer tới flow sớm nhất, với độ trễ cho phép 10 µs.
4. **Chia lượt.** Mỗi lượt, một flow được gửi tới `quantum` byte, mặc định 2 lần MTU. Flow mới có sẵn `initial_quantum`, mặc định 10 lần MTU ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L1114-L1158)).

Ngoài việc tôn trọng thời điểm của TCP, fq có thêm vài option. `tc -s qdisc show` in giá trị đang dùng:

<div align="center">

| Option | Mặc định | Tác dụng |
|:---|:---|:---|
| `maxrate` | Không giới hạn | Mỗi flow không vượt tốc độ này, tính cả header (mục 7) |
| `flow_limit` | 100 gói | Số gói tối đa chờ trong một flow |
| `horizon` | 10 s | Gói hẹn xa hơn bị bỏ |
| `ce_threshold` | Tắt | Gói trễ quá ngưỡng so với lịch thì được đánh dấu CE ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L693-L696)) |
| `nopacing` | Pacing bật | Tắt việc giữ gói, chỉ còn chia flow |

</div>

### 4.5. TCP Small Queues

Pacing chỉ đúng khi dữ liệu nằm chờ ở trên, trong socket, chứ không dồn hết xuống qdisc. TCP Small Queues (TSQ) lo việc đó ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2586-L2642)). Trước mỗi gói, `tcp_write_xmit` kiểm tra số byte của socket đang ở dưới TCP, trong qdisc và driver ([tcp_output.c](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c#L2781-L2782)). Giới hạn là số lớn hơn giữa 2 gói và khoảng 1 ms dữ liệu ở tốc độ pacing:

$$
\texttt{limit} = \max(2 \times \texttt{truesize},\ \texttt{pacing\_rate} \gg 10)
$$

Socket không có pacing còn bị trần `tcp_limit_output_bytes`, mặc định 1 MiB ([ip-sysctl.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/networking/ip-sysctl.rst?plain=1#L1062-L1072)). Vượt giới hạn thì socket dừng gửi, và tiếp tục khi driver giải phóng gói. Nhờ vậy fq chỉ giữ khoảng 1 ms dữ liệu của mỗi socket. Trong lab ở mục 5, lần chạy với fq đọc `tc -s qdisc` 300 lần, và chỉ thấy 0, 1 hay 2 gói chờ trong fq.

## 5. Gửi có và không có pacing

Lab dưới đây dùng mạng văn phòng của [ip.md](../../../network/ip/ip.md) mục 2.1 với link của [congestion.md](../congestion/congestion.md): link nhà mạng về văn phòng chạy 10 Mbit/s với hàng đợi 50 packet, mỗi chiều trễ 20 ms. Độ trễ đặt ở router văn phòng, nên card mạng của web server không có hàng đợi nào, trừ khi lần chạy thêm fq. Web server gửi 4 MB ba lần: không pacing, pacing trong TCP bằng `SO_MAX_PACING_RATE`, và qua fq. Chương trình capture lấy thời điểm kernel đưa mỗi frame xuống driver, ghi tới nano giây ([dev.c](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L2279-L2284), [L2129-L2135](https://github.com/torvalds/linux/blob/v6.8/net/core/dev.c#L2129-L2135)). Một chương trình nhỏ đọc capture và đo khoảng cách giữa các segment.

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
// Capture every frame of one interface, both directions, into a pcap file
// that Wireshark opens. The interface is given as namespace:interface. Each
// frame keeps the time the kernel saw it on the interface, in nanoseconds:
// for an outgoing frame, the moment it was handed to the driver.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture web:eth0 3000 web.pcap
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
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
    setns(there, CLONE_NEWNET);                   // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof one);   // kernel time of each frame
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex = if_nametoindex(where.substr(colon + 1).c_str());
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);

    FILE* out = fopen(argv[3], "wb");
    const uint32_t file_header[] = {0xa1b23c4d, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4 in ns, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(atoi(argv[2]));
    static unsigned char frame[65536];
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        char control[64];
        iovec iov{frame, sizeof frame};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n < 14) continue;
        timespec ts{};
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) memcpy(&ts, CMSG_DATA(c), sizeof ts);
        const uint32_t record[] = {static_cast<uint32_t>(ts.tv_sec), static_cast<uint32_t>(ts.tv_nsec),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}
```

```cpp
// The server sends SIZE bytes. MODE "none" leaves the socket as it is, MODE
// "paced" turns on pacing inside TCP with SO_MAX_PACING_RATE, and MODE "max=N"
// also caps the pacing rate at N bytes per second. Every millisecond the
// server writes TCP_INFO into a CSV file. If PERIOD and UNTIL are given, it
// prints every PERIOD ms until UNTIL ms: cwnd, ssthresh, RTT, the pacing rate,
// and that rate divided by cwnd * MSS / RTT. The client reads everything.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread pace.cpp -o pace
//   ./pace server 198.51.100.10 SIZE MODE CSV [PERIOD UNTIL]    and    ./pace client 198.51.100.10
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static tcp_info read_info(int fd) {
    tcp_info a{}, b{};
    socklen_t len = sizeof a;
    do {                                          // cwnd is read without the socket lock
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &a, &len);
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &b, &len);
    } while (a.tcpi_snd_cwnd != b.tcpi_snd_cwnd);
    return b;
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (!strcmp(argv[1], "client")) {
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        static char buf[1 << 16];
        while (recv(fd, buf, sizeof buf, 0) > 0) {}
        return 0;
    }

    if (argc < 6) return 1;
    const char* mode = argv[4];
    int period = argc > 7 ? atoi(argv[6]) : 0;
    double until = argc > 7 ? atof(argv[7]) : 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    if (strcmp(mode, "none")) {
        unsigned rate = 0xfffffffe;               // any value but ~0U asks TCP to pace
        if (!strncmp(mode, "max=", 4)) rate = strtoul(mode + 4, nullptr, 10);
        setsockopt(conn, SOL_SOCKET, SO_MAX_PACING_RATE, &rate, sizeof rate);
    }
    auto t0 = std::chrono::steady_clock::now();
    std::atomic<bool> done{false};
    double max_rtt = 0;
    std::thread sampler([&] {
        FILE* csv = fopen(argv[5], "w");
        fprintf(csv, "ms,state,cwnd,ssthresh,srtt_us,unacked,pacing_rate,total_retrans,delivered\n");
        double next_print = 0;
        while (!done) {
            tcp_info ti = read_info(conn);
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            unsigned ssthresh = ti.tcpi_snd_ssthresh < 100000 ? ti.tcpi_snd_ssthresh : 0;
            fprintf(csv, "%.2f,%u,%u,%u,%u,%u,%llu,%u,%u\n", ms, ti.tcpi_ca_state, ti.tcpi_snd_cwnd, ssthresh,
                    ti.tcpi_rtt, ti.tcpi_unacked, static_cast<unsigned long long>(ti.tcpi_pacing_rate),
                    ti.tcpi_total_retrans, ti.tcpi_delivered);
            max_rtt = std::max(max_rtt, ti.tcpi_rtt / 1000.0);
            if (period && ms >= next_print && ms < until && ti.tcpi_rtt) {
                double cwnd_rate = std::max(ti.tcpi_snd_cwnd, ti.tcpi_unacked) * ti.tcpi_snd_mss * 1e6 / ti.tcpi_rtt;
                char st[16] = "-";
                if (ssthresh) snprintf(st, sizeof st, "%u", ssthresh);
                printf("   %6.1f ms  cwnd %3u  ssthresh %3s  rtt %5.1f ms  pacing %6.2f Mbit/s  = %.2f x cwnd/rtt\n", ms,
                       ti.tcpi_snd_cwnd, st, ti.tcpi_rtt / 1000.0, ti.tcpi_pacing_rate * 8 / 1e6,
                       ti.tcpi_pacing_rate / cwnd_rate);
                next_print += period;
            }
            usleep(1000);
        }
        fclose(csv);
    });
    static char chunk[1 << 20];
    memset(chunk, 'x', sizeof chunk);
    for (long left = atol(argv[3]); left > 0;) {
        ssize_t n = send(conn, chunk, std::min<long>(left, sizeof chunk), 0);
        if (n <= 0) break;
        left -= n;
    }
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                         // the client has read everything
    done = true;
    sampler.join();
    tcp_info ti = read_info(conn);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    printf("   %s: %ld bytes in %.0f ms, %.2f Mbit/s, %u segments resent, rtt up to %.1f ms\n", mode, atol(argv[3]), ms,
           atol(argv[3]) * 8 / ms / 1000, ti.tcpi_total_retrans, max_rtt);
}
```

```cpp
// Read a pcap file written by capture and take the data segments that
// 198.51.100.10:9000 sent. Print how long the first 10 segments took to
// leave, then the median gap between the later segments and how the gaps
// are spread.
//   g++ -std=c++17 -O2 -Wall -Wextra gaps.cpp -o gaps
//   ./gaps web_none.pcap
#include <arpa/inet.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    FILE* in = fopen(argv[1], "rb");
    uint32_t file_header[6];
    if (!in || fread(file_header, sizeof file_header, 1, in) != 1) return 1;
    std::vector<double> sent;                     // departure times of data segments, in us
    uint32_t record[4];
    static unsigned char frame[65536];
    while (fread(record, sizeof record, 1, in) == 1 && fread(frame, record[2], 1, in) == 1) {
        const unsigned char* ip = frame + 14;
        if (record[2] < 54 || frame[12] != 0x08 || frame[13] != 0x00 || ip[9] != 6) continue;
        uint32_t src;
        memcpy(&src, ip + 12, 4);
        int ip_len = (ip[0] & 15) * 4, total = ip[2] << 8 | ip[3];
        const unsigned char* tcp = ip + ip_len;
        int payload = total - ip_len - (tcp[12] >> 4) * 4;
        if (src != inet_addr("198.51.100.10") || (tcp[0] << 8 | tcp[1]) != 9000 || payload <= 0) continue;
        sent.push_back(record[0] * 1e6 + record[1] / 1e3);
    }
    if (sent.size() < 12) return 1;
    int counts[4] = {0, 0, 0, 0};
    const double edges[] = {20, 400, 1600};       // us
    std::vector<double> gaps;
    for (size_t i = 11; i < sent.size(); i++) {
        double gap = sent[i] - sent[i - 1];
        int b = 0;
        while (b < 3 && gap >= edges[b]) b++;
        counts[b]++;
        gaps.push_back(gap);
    }
    std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
    double later = gaps.size();
    printf("   %s: %zu data segments, the first 10 left within %.0f us\n", argv[1], sent.size(), sent[9] - sent[0]);
    printf("      later gaps: median %.2f ms, under 20 us %4.1f%%, 20-400 us %4.1f%%, 0.4-1.6 ms %4.1f%%, longer %4.1f%%\n",
           gaps[gaps.size() / 2] / 1000, 100 * counts[0] / later, 100 * counts[1] / later, 100 * counts[2] / later,
           100 * counts[3] / later);
}
```

```bash
#!/bin/bash
# The network of office.sh, with the link of the congestion note: the ISP's
# link toward the office carries 10 Mbit/s with a queue of 50 packets, and
# each direction has 20 ms of delay. The delays sit on the office router, so
# the web server's own interface has no queue unless a run adds one. The web
# server sends 4 MB three times: without pacing, with pacing inside TCP, and
# through an fq qdisc. Frames leaving the web server are saved in
# web_none.pcap, web_paced.pcap and web_fq.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash pacing.sh
. ./office.sh
export LC_ALL=C
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec router tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
run() {                                       # $1: name of the run, $2: mode of pace, $3: PERIOD UNTIL
    echo "== $1"
    ./capture web:eth0 4000 web_$1.pcap & capture=$!
    sleep 0.2
    ip netns exec web ./pace server 198.51.100.10 4000000 $2 pace_$1.csv ${3:-} & server=$!
    sleep 0.2
    ip netns exec laptop ./pace client 198.51.100.10
    wait $server $capture
    awk -F, 'NR > 1 && $4 > 0 { printf "   HyStart set ssthresh %d at %.1f ms\n", $4, $1; exit }' pace_$1.csv
    ./gaps web_$1.pcap
}
run none none "20 300"
run paced paced
ip netns exec web tc qdisc add dev eth0 root fq
for i in $(seq 1 300); do                     # packets waiting in fq, sampled during the next run
    ip netns exec web tc -s qdisc show dev eth0 | awk '/backlog/ { print $3 }'
done > backlog.txt &
run fq none
sort backlog.txt | uniq -c | awk '{ printf "%s %s, ", $2, $1 } END { print "" }' | sed 's/^/   packets waiting in fq, in 300 samples: /; s/, $//'
ip netns exec web tc -s qdisc show dev eth0 | awk '/throttled [0-9]+ latency/ { printf "   fq held the flow back %s times, timer latency %s\n", $6, $8 }'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
g++ -std=c++17 -O2 -Wall -Wextra -pthread pace.cpp -o pace
g++ -std=c++17 -O2 -Wall -Wextra gaps.cpp -o gaps
unshare --user --map-root-user --net --mount bash pacing.sh
# -> == none
# ->       0.5 ms  cwnd  10  ssthresh   -  rtt  40.2 ms  pacing   5.76 Mbit/s  = 2.00 x cwnd/rtt
# ->      20.8 ms  cwnd  10  ssthresh   -  rtt  40.2 ms  pacing   5.76 Mbit/s  = 2.00 x cwnd/rtt
# ->      41.0 ms  cwnd  10  ssthresh   -  rtt  40.2 ms  pacing   5.76 Mbit/s  = 2.00 x cwnd/rtt
# ->      60.2 ms  cwnd  20  ssthresh   -  rtt  45.9 ms  pacing  10.08 Mbit/s  = 2.00 x cwnd/rtt
# ->      80.4 ms  cwnd  20  ssthresh   -  rtt  45.9 ms  pacing  10.08 Mbit/s  = 2.00 x cwnd/rtt
# ->     100.9 ms  cwnd  35  ssthresh   -  rtt  46.6 ms  pacing  17.42 Mbit/s  = 2.00 x cwnd/rtt
# ->     120.1 ms  cwnd  39  ssthresh   -  rtt  48.0 ms  pacing  18.81 Mbit/s  = 2.00 x cwnd/rtt
# ->     140.3 ms  cwnd  53  ssthresh   -  rtt  48.0 ms  pacing  25.56 Mbit/s  = 2.00 x cwnd/rtt
# ->     160.6 ms  cwnd  70  ssthresh   -  rtt  54.9 ms  pacing  29.56 Mbit/s  = 2.00 x cwnd/rtt
# ->     180.8 ms  cwnd  72  ssthresh  72  rtt  52.7 ms  pacing  19.00 Mbit/s  = 1.20 x cwnd/rtt
# ->     200.9 ms  cwnd  73  ssthresh  72  rtt  58.2 ms  pacing  17.45 Mbit/s  = 1.20 x cwnd/rtt
# ->     220.1 ms  cwnd  74  ssthresh  72  rtt  67.5 ms  pacing  15.23 Mbit/s  = 1.20 x cwnd/rtt
# ->     240.2 ms  cwnd  75  ssthresh  72  rtt  77.8 ms  pacing  13.39 Mbit/s  = 1.20 x cwnd/rtt
# ->     260.3 ms  cwnd  75  ssthresh  72  rtt  85.3 ms  pacing  12.22 Mbit/s  = 1.20 x cwnd/rtt
# ->     280.4 ms  cwnd  76  ssthresh  72  rtt  87.6 ms  pacing  12.05 Mbit/s  = 1.20 x cwnd/rtt
# ->    none: 4000000 bytes in 3434 ms, 9.32 Mbit/s, 6 segments resent, rtt up to 101.7 ms
# ->    HyStart set ssthresh 72 at 163.7 ms
# ->    web_none.pcap: 2769 data segments, the first 10 left within 53 us
# ->       later gaps: median 1.21 ms, under 20 us 41.6%, 20-400 us  0.2%, 0.4-1.6 ms 18.7%, longer 39.5%
# -> == paced
# ->    paced: 4000000 bytes in 3434 ms, 9.32 Mbit/s, 9 segments resent, rtt up to 101.6 ms
# ->    HyStart set ssthresh 86 at 181.2 ms
# ->    web_paced.pcap: 2772 data segments, the first 10 left within 43 us
# ->       later gaps: median 1.21 ms, under 20 us  0.0%, 20-400 us  2.0%, 0.4-1.6 ms 63.7%, longer 34.3%
# -> == fq
# ->    none: 4000000 bytes in 3434 ms, 9.32 Mbit/s, 10 segments resent, rtt up to 101.6 ms
# ->    HyStart set ssthresh 87 at 181.9 ms
# ->    web_fq.pcap: 2773 data segments, the first 10 left within 50 us
# ->       later gaps: median 1.21 ms, under 20 us  0.0%, 20-400 us  1.9%, 0.4-1.6 ms 63.1%, longer 34.9%
# ->    packets waiting in fq, in 300 samples: 0p 278, 1p 9, 2p 13
# ->    fq held the flow back 1170 times, timer latency 12.1us
```

</details>

Hình dưới vẽ thời điểm từng segment rời web server trong 185 ms đầu, lấy từ `web_none.pcap` và `web_paced.pcap`:

<p align="center">
  <img src="images/departures.svg" alt="Hai panel số thứ tự segment theo thời gian. Panel trên từ 0 tới 185 ms: cả hai lần chạy gửi 10 segment đầu liền nhau ở 0 ms; ở RTT thứ hai và thứ ba, chấm cam của lần không pacing đi thành từng cặp dựng đứng, chấm xanh của lần có pacing nằm trên một đường dốc đều. Panel dưới phóng to 40 tới 66 ms: 20 segment không pacing đi thành 10 cặp, mỗi cặp cách nhau 3 tới 11 µs và các cặp cách nhau khoảng 1.2 ms, xong trong 11 ms; 20 segment có pacing cách nhau 0.917 ms, rồi 1.833 ms, ngắn dần tới đều 1.148 ms, xong trong 24 ms">
</p>

Wireshark cho thấy cùng điều đó khi lọc segment dữ liệu của server và thêm cột Delta time displayed, khoảng cách tới frame hiển thị trước. Địa chỉ đích 203.0.113.2 là địa chỉ của router văn phòng sau NAT:

<p align="center">
  <img src="images/pacing_wireshark.svg" alt="Hai cửa sổ Wireshark. Trên, web_none.pcap với filter tcp.srcport == 9000 && tcp.len > 0 và frame 24 tới 40: Delta time displayed xen kẽ khoảng 3 tới 8 µs và khoảng 1.18 tới 1.21 ms, tức từng cặp segment. Dưới, web_paced.pcap, frame 32 tới 43: mọi Delta time displayed đều khoảng 1.147 tới 1.149 ms">
</p>

- **Tốc độ pacing có ở cả lần không pacing.** 15 dòng đầu của lần chạy `none` in tốc độ đó, đúng 2.00 rồi 1.20 lần cwnd / RTT như mục 3.1.
- **10 segment đầu đi liền nhau ở cả ba lần chạy**, trong 43 tới 53 µs. Đó là quy tắc `data_segs_out` ở mục 4.2.
- **Không pacing, 41.6% khoảng cách dưới 20 µs.** Mỗi ACK cho hai segment, đi cách nhau 3 tới 11 µs, và hai segment kế tiếp chờ ACK sau. Có pacing, không khoảng nào dưới 20 µs, và 63.7% nằm trong 0.4 tới 1.6 ms.
- **Pacing trong TCP và fq cho cùng một hình.** Hai cách chỉ khác chỗ giữ gói. fq báo đã giữ flow lại 1170 lần, với độ trễ trung bình của timer 12.1 µs, và hàng đợi của nó không bao giờ quá 2 gói nhờ TSQ (mục 4.5).
- **Thông lượng không đổi.** Cả ba lần xong sau 3434 ms, vì link 10 Mbit/s mới là chỗ hẹp. Khoảng cách trung vị là 1.21 ms ở cả ba, đúng thời gian một frame 1514 byte đi qua link đó.

Một khác biệt không mong đợi: có pacing, HyStart thoát slow start muộn hơn, ở cwnd 86 và 87 thay vì 72, và số segment gửi lại là 9 và 10 thay vì 6. Không pacing, 20 segment của RTT thứ hai tới router trong 11 ms, nhưng link cần 24 ms để chuyển chúng, nên hàng đợi phình lên từ RTT thứ hai. Có pacing, 20 segment đó đi trong 24 ms, đúng tốc độ link, và hàng đợi gần như trống. RTT chỉ tăng khi đường đã thật sự đầy, nên detector độ trễ của HyStart ([congestion.md](../congestion/congestion.md) mục 3.3) thấy tín hiệu muộn hơn. Pacing bỏ được các đỉnh hàng đợi do burst, nhưng cũng bỏ luôn tín hiệu sớm mà HyStart dựa vào.

## 6. Pacing sau khi nằm yên

[congestion.md](../congestion/congestion.md) mục 7.2 cho thấy tắt `tcp_slow_start_after_idle` làm cả cwnd đi một lèo sau lúc nằm yên, và khuyên dùng pacing nếu tắt. Man page tc-fq(8) nói cùng ý: pacing bỏ được lựa chọn slow start sau khi nằm yên. Lab dưới đây đo điều đó trên link của mục 5. Web server gửi 1 MB, nằm yên 1 s, rồi trả một response 100 KB, bốn lần: idle restart bật và không pacing, rồi idle restart tắt với không pacing, với pacing trong TCP, và với fq. Lab dùng lại `office.sh` ở mục 5.

<details>
<summary>Code</summary>

```cpp
// The server sends 1 MB, waits until the client has acknowledged all of it,
// stays idle for 1 s, then sends a 100 KB response. MODE "paced" turns on
// pacing inside TCP with SO_MAX_PACING_RATE, MODE "none" does not. It prints
// cwnd before and right after the idle time, how long the response took to be
// acknowledged, and how many segments were resent for it. The client reads
// everything.
//   g++ -std=c++17 -O2 -Wall -Wextra reply.cpp -o reply
//   ./reply server 198.51.100.10 MODE    and    ./reply client 198.51.100.10
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

static tcp_info read_info(int fd) {
    tcp_info a{}, b{};
    socklen_t len = sizeof a;
    do {                                          // cwnd is read without the socket lock
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &a, &len);
        getsockopt(fd, IPPROTO_TCP, TCP_INFO, &b, &len);
    } while (a.tcpi_snd_cwnd != b.tcpi_snd_cwnd);
    return b;
}

static void send_all(int fd, size_t n) {
    static std::vector<char> buf(1 << 20, 'x');
    while (n > 0) {
        ssize_t sent = send(fd, buf.data(), n < buf.size() ? n : buf.size(), 0);
        if (sent <= 0) return;
        n -= sent;
    }
}

static void wait_acked(int fd) {                  // until nothing is queued or in flight
    for (;;) {
        tcp_info ti = read_info(fd);
        if (ti.tcpi_unacked == 0 && ti.tcpi_notsent_bytes == 0) return;
        usleep(100);
    }
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, argv[2], &addr.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (!strcmp(argv[1], "client")) {
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        static char buf[1 << 16];
        while (recv(fd, buf, sizeof buf, 0) > 0) {}
        return 0;
    }

    if (argc < 4) return 1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    listen(fd, 1);
    int conn = accept(fd, nullptr, nullptr);
    if (!strcmp(argv[3], "paced")) {
        unsigned rate = 0xfffffffe;               // any value but ~0U asks TCP to pace
        setsockopt(conn, SOL_SOCKET, SO_MAX_PACING_RATE, &rate, sizeof rate);
    }
    send_all(conn, 1000000);
    wait_acked(conn);
    tcp_info before = read_info(conn);
    sleep(1);
    auto t0 = std::chrono::steady_clock::now();
    send_all(conn, 100000);
    tcp_info after = read_info(conn);
    wait_acked(conn);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    tcp_info done = read_info(conn);
    printf("   cwnd %u -> %u, 100 KB acked in %.0f ms, %u segments resent\n", before.tcpi_snd_cwnd,
           after.tcpi_snd_cwnd, ms, done.tcpi_total_retrans - before.tcpi_total_retrans);
    shutdown(conn, SHUT_WR);
    char c;
    recv(conn, &c, 1, 0);                         // the client has read everything
}
```

```bash
#!/bin/bash
# The link of pacing.sh. The web server sends 1 MB, stays idle for 1 s, then
# sends a 100 KB response, four times: with tcp_slow_start_after_idle at its
# default 1, then at 0 without pacing, with pacing inside TCP, and through an
# fq qdisc. Needs no root:
#   unshare --user --map-root-user --net --mount bash reply.sh
. ./office.sh
export LC_ALL=C
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec router tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
run() {                                       # $1: name of the run, $2: tcp_slow_start_after_idle, $3: mode of reply
    echo "== $1"
    ip netns exec web sysctl -qw net.ipv4.tcp_slow_start_after_idle=$2
    ip netns exec web ./reply server 198.51.100.10 $3 & server=$!
    sleep 0.2
    ip netns exec laptop ./reply client 198.51.100.10
    wait $server
}
run "restart on, no pacing" 1 none
run "restart off, no pacing" 0 none
run "restart off, pacing inside TCP" 0 paced
ip netns exec web tc qdisc add dev eth0 root fq
run "restart off, fq" 0 none
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra reply.cpp -o reply
unshare --user --map-root-user --net --mount bash reply.sh
# -> == restart on, no pacing
# ->    cwnd 65 -> 10, 100 KB acked in 170 ms, 0 segments resent
# -> == restart off, no pacing
# ->    cwnd 65 -> 65, 100 KB acked in 195 ms, 15 segments resent
# -> == restart off, pacing inside TCP
# ->    cwnd 71 -> 71, 100 KB acked in 124 ms, 0 segments resent
# -> == restart off, fq
# ->    cwnd 71 -> 71, 100 KB acked in 124 ms, 0 segments resent
```

</details>

- **Idle restart bật: chậm nhưng an toàn.** Nằm yên 1 s, hơn ba RTO, nên cwnd 65 về 10 ([congestion.md](../congestion/congestion.md) mục 7.2). 100 KB, tức 70 segment, cần ba vòng slow start và mất 170 ms.
- **Tắt restart, không pacing: nhanh hơn một chút nhưng mất gói.** 65 segment rời máy một lèo vào hàng đợi 50 packet, và 15 segment bị bỏ. 100 KB mất 195 ms vì phải gửi lại.
- **Tắt restart, có pacing: nhanh nhất và không mất gì.** 100 KB mất 124 ms ở cả pacing trong TCP lẫn fq, không segment nào phải gửi lại.

Con số 124 ms là mức thấp nhất có thể. 70 frame cần 70 × 1.21 ms = 85 ms để đi qua link 10 Mbit/s, cộng RTT 40 ms là 125 ms. Pacing đạt được mức đó vì tốc độ pacing lúc nằm yên vẫn là 1.2 lần cwnd / srtt của lúc trước, tức khoảng 1.2 lần tốc độ link. Cả cwnd 71 segment vẫn được phép, nhưng chúng đi thành một dòng chỉ nhanh hơn link 20%, nên hàng đợi ở router không bao giờ đầy.

## 7. Giới hạn tốc độ một socket

`SO_MAX_PACING_RATE` đặt trần cho tốc độ pacing của một socket, tính bằng byte mỗi giây. Với TCP, đặt option này cũng bật pacing (mục 4.1), nên nó giới hạn tốc độ gửi mà không cần qdisc nào. fq có option riêng, `maxrate`, áp cho mọi flow đi qua nó. Lab dưới đây giới hạn ở 2 Mbit/s theo ba cách: `SO_MAX_PACING_RATE` 250 000 byte/s không có qdisc, cùng option đó qua fq, và `fq maxrate 2mbit`. Mỗi lần web server gửi 1 MB. Lab dùng lại `office.sh`, `capture`, `pace` và `gaps` ở mục 5.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The link of pacing.sh. The web server sends 1 MB three times, capped at
# 2 Mbit/s: by SO_MAX_PACING_RATE of 250000 bytes/s without a qdisc, by the
# same option with fq, and by fq's own maxrate. Frames leaving the web server
# are saved in cap_socket.pcap, cap_socket_fq.pcap and cap_fq_maxrate.pcap.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash cap.sh
. ./office.sh
export LC_ALL=C
ip -n web link set eth0 gso_max_segs 1        # one segment per packet, as on a real link
ip netns exec router tc qdisc add dev eth0 root netem delay 20ms limit 10000
ip netns exec router tc qdisc add dev eth1 root netem delay 20ms limit 10000
ip netns exec isp tc qdisc add dev eth0 root netem rate 10mbit limit 50
ip netns exec laptop ping -c 1 -q 198.51.100.10 >/dev/null   # fill the ARP caches first
run() {                                       # $1: name of the run, $2: mode of pace
    echo "== $1"
    ./capture web:eth0 6000 cap_$1.pcap & capture=$!
    sleep 0.2
    ip netns exec web ./pace server 198.51.100.10 1000000 $2 cap_$1.csv 1000 2500 & server=$!
    sleep 0.2
    ip netns exec laptop ./pace client 198.51.100.10
    wait $server $capture
    ./gaps cap_$1.pcap
}
run socket max=250000
ip netns exec web tc qdisc add dev eth0 root fq
run socket_fq max=250000
ip netns exec web tc qdisc change dev eth0 root fq maxrate 2mbit
run fq_maxrate none
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cap.sh
# -> == socket
# ->       0.4 ms  cwnd  10  ssthresh   -  rtt  40.1 ms  pacing   2.00 Mbit/s  = 0.69 x cwnd/rtt
# ->    1000.4 ms  cwnd  20  ssthresh   -  rtt  46.3 ms  pacing   2.00 Mbit/s  = 0.40 x cwnd/rtt
# ->    2000.6 ms  cwnd  20  ssthresh   -  rtt  46.2 ms  pacing   2.00 Mbit/s  = 0.40 x cwnd/rtt
# ->    max=250000: 1000000 bytes in 4019 ms, 1.99 Mbit/s, 0 segments resent, rtt up to 46.9 ms
# ->    cap_socket.pcap: 691 data segments, the first 10 left within 56 us
# ->       later gaps: median 5.79 ms, under 20 us  0.0%, 20-400 us  0.0%, 0.4-1.6 ms  0.0%, longer 100.0%
# -> == socket_fq
# ->       0.4 ms  cwnd  10  ssthresh   -  rtt  40.1 ms  pacing   2.00 Mbit/s  = 0.69 x cwnd/rtt
# ->    1000.3 ms  cwnd  22  ssthresh   -  rtt  45.9 ms  pacing   2.00 Mbit/s  = 0.36 x cwnd/rtt
# ->    2000.4 ms  cwnd  22  ssthresh   -  rtt  46.1 ms  pacing   2.00 Mbit/s  = 0.36 x cwnd/rtt
# ->    max=250000: 1000000 bytes in 4019 ms, 1.99 Mbit/s, 0 segments resent, rtt up to 46.9 ms
# ->    cap_socket_fq.pcap: 691 data segments, the first 10 left within 54 us
# ->       later gaps: median 5.79 ms, under 20 us  0.0%, 20-400 us  0.0%, 0.4-1.6 ms  0.0%, longer 100.0%
# -> == fq_maxrate
# ->       0.6 ms  cwnd  10  ssthresh   -  rtt  40.5 ms  pacing   5.72 Mbit/s  = 2.00 x cwnd/rtt
# ->    1000.8 ms  cwnd  18  ssthresh  18  rtt  58.9 ms  pacing   4.25 Mbit/s  = 1.20 x cwnd/rtt
# ->    2000.8 ms  cwnd  18  ssthresh  18  rtt  58.3 ms  pacing   4.29 Mbit/s  = 1.20 x cwnd/rtt
# ->    none: 1000000 bytes in 4221 ms, 1.90 Mbit/s, 0 segments resent, rtt up to 59.2 ms
# ->    cap_fq_maxrate.pcap: 691 data segments, the first 10 left within 54519 us
# ->       later gaps: median 6.06 ms, under 20 us  0.0%, 20-400 us  0.0%, 0.4-1.6 ms  0.0%, longer 100.0%
```

</details>

- **`SO_MAX_PACING_RATE` cho đúng 1.99 Mbit/s dữ liệu**, có hay không có fq. Các segment cách nhau 5.79 ms, đúng 1448 byte / 250 000 byte/s. Tốc độ pacing mà TCP tự tính chỉ còn là trần: cột cuối cho thấy nó bằng 0.40 lần cwnd / RTT.
- **Cwnd dừng ở 20 và 22.** Kết nối bị pacing chặn chứ không bị cwnd chặn, nên cwnd không tăng nữa ([congestion.md](../congestion/congestion.md) mục 7.1). RTT ở mức 46 ms, hàng đợi ở router gần như trống.
- **`fq maxrate` chỉ cho 1.90 Mbit/s dữ liệu.** Các segment cách nhau 6.06 ms, tức 1514 byte, cả header Ethernet, IP và TCP, ở 2 Mbit/s. Đây là khác biệt mà commit ở mục 4.3 ghi lại: TCP tính phần dữ liệu, fq tính cả frame.
- **`fq maxrate` giãn cả 10 segment đầu.** Chúng mất 54.5 ms, tức 9 khoảng 6.06 ms. Giới hạn của fq áp cho mọi gói, kể cả gói đã có thời điểm do TCP ghi ([sch_fq.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c#L715-L756)).
- **`fq maxrate` làm RTT tăng lên 59 ms.** TCP không biết giới hạn của fq, nên vẫn gửi theo tốc độ của mình, khoảng 4.3 Mbit/s, và gói xếp hàng trong fq. RTT tăng làm HyStart thoát ở cwnd 18.

Với UDP, TCP không có mặt để giữ gói, nên `SO_MAX_PACING_RATE` chỉ có tác dụng khi gói đi qua fq. Commit ở mục 4 ghi rằng fq vẫn giữ phần hỗ trợ `SO_MAX_PACING_RATE` cho các giao thức khác TCP.

## 8. Sai lầm thường gặp

1. **Nghĩ fq_codel có pacing.** fq_codel chia flow và quản lý hàng đợi, nhưng không giữ gói tới thời điểm nào. Với CUBIC và qdisc mặc định của Ubuntu, socket ở `SK_PACING_NONE` và không có pacing (mục 4.1).
2. **Đặt `SO_MAX_PACING_RATE` bằng `~0U` để bật pacing.** `~0U` nghĩa là không giới hạn, và là giá trị duy nhất không bật pacing (mục 4.1). Muốn bật pacing mà không giới hạn, đặt một giá trị rất lớn.
3. **Nghĩ pacing làm chậm kết nối.** Tốc độ pacing là 1.2 tới 2 lần tốc độ giao dữ liệu, nên link vẫn là chỗ hẹp: ba lần chạy ở mục 5 cùng xong sau 3434 ms.
4. **Kỳ vọng mọi segment đều được dàn đều.** 10 segment đầu của kết nối luôn đi liền nhau (mục 4.2). Chỉ `fq maxrate` giãn cả chúng (mục 7).
5. **Đo pacing bằng capture lấy giờ ở user space.** Khoảng cách cần đo chỉ cỡ micro giây tới mili giây. Đọc giờ sau `recv()` cộng thêm độ trễ của lịch chạy tiến trình, nên dùng thời điểm kernel ghi vào frame, như chương trình capture ở mục 5.
6. **Tắt idle restart mà không có pacing.** Cả cwnd đi một lèo và tràn hàng đợi (mục 6).
7. **Dùng `fq maxrate` thay cho `SO_MAX_PACING_RATE` mà không để ý RTT.** fq tính cả header và giữ gói ở máy gửi, nên thông lượng thấp hơn và RTT cao hơn (mục 7).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay con số |
|:---|:---|
| Tốc độ pacing | 2 lần cwnd × MSS / srtt khi cwnd dưới nửa ssthresh, 1.2 lần sau đó |
| Đổi hai hệ số | `sysctl net.ipv4.tcp_pacing_ss_ratio`, `net.ipv4.tcp_pacing_ca_ratio` (200, 120) |
| Xem tốc độ của một kết nối | `ss -tin`, trường `pacing_rate`, hay `tcpi_pacing_rate` trong `TCP_INFO` |
| Bật pacing bằng fq | `tc qdisc replace dev eth0 root fq` |
| Bật pacing trong TCP, kèm giới hạn | `setsockopt(fd, SOL_SOCKET, SO_MAX_PACING_RATE, &rate, sizeof rate)`, byte mỗi giây |
| Giới hạn mọi flow qua fq | `tc qdisc replace dev eth0 root fq maxrate 2mbit` |
| Thống kê của fq | `tc -s qdisc show dev eth0`: số lần `throttled` và `latency` của timer |
| Khoảng cách giữa hai gói | độ dài dữ liệu / tốc độ pacing, 10 segment đầu không giãn |
| Dữ liệu dưới TCP | khoảng 1 ms ở tốc độ pacing, ít nhất 2 gói (TSQ) |

</div>

- Linux tính tốc độ pacing cho mọi socket, nhưng chỉ fq, BBR hay `SO_MAX_PACING_RATE` mới làm nó dàn gói.
- TCP ghi vào mỗi gói thời điểm sớm nhất được rời máy, rồi fq hay timer của TCP chờ tới lúc đó.
- Pacing bỏ burst sau khi nằm yên, nhưng cũng làm HyStart thấy hàng đợi muộn hơn.

## 10. Nguồn tham khảo

- A. Aggarwal, S. Savage, T. Anderson, *Understanding the Performance of TCP Pacing*, IEEE INFOCOM 2000. [doi.org](https://doi.org/10.1109/INFCOM.2000.832483)
- E. Dumazet, commit [218af599fa63](https://github.com/torvalds/linux/commit/218af599fa635b107cfe10acf3249c4dfe5e4123), *tcp: internal implementation for pacing*, Linux 4.13.
- E. Dumazet, commit [ab408b6dc744](https://github.com/torvalds/linux/commit/ab408b6dc7449c0f791e9e5f8de72fa7428584f2), *tcp: switch tcp and sch_fq to new earliest departure time model*, Linux 4.20.
- J. Corbet, *TCP small queues*, LWN.net, 2012. [lwn.net](https://lwn.net/Articles/507065/)
- Linux v6.8: [`net/ipv4/tcp_output.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_output.c), [`net/ipv4/tcp_input.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_input.c), [`net/sched/sch_fq.c`](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_fq.c), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c), [`include/net/sock.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h), [`net/ipv4/tcp_timer.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_timer.c), [`net/ipv4/tcp_bbr.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp_bbr.c).
- Tài liệu kernel, [IP Sysctl](https://docs.kernel.org/networking/ip-sysctl.html) (`tcp_pacing_ss_ratio`, `tcp_pacing_ca_ratio`, `tcp_limit_output_bytes`).
- Man page [tc-fq(8)](https://man7.org/linux/man-pages/man8/tc-fq.8.html), [ss(8)](https://man7.org/linux/man-pages/man8/ss.8.html), [tc-netem(8)](https://man7.org/linux/man-pages/man8/tc-netem.8.html).
