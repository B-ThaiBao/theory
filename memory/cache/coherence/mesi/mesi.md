# MESI (Modified, Exclusive, Shared, Invalid)

> Note này đọc sau [atomic.md](../../../../multithread/atomic/atomic.md), nhất là mục 3.3 về tiền tố `lock` và mục 5 về tranh chấp cache line. Ở đó, core giành cache line về để ghi. Ở đây là quy tắc các core dùng để giữ và chuyển cache line cho nhau. Điều đáng ngạc nhiên nhất: ghi vào một line mà một core khác chỉ đang đọc tốn khoảng 50 ns, gấp hơn mười lần ghi vào line chỉ mình đang giữ (3.4 ns), dù core kia không sửa gì (mục 5.1).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), perf `6.8.12`, CPU Intel Core Ultra 7 165H, cache line 64 byte. CPU này có 6 P-core, mỗi core hai hyper-thread (CPU 0-11), 8 E-core chia hai cụm (CPU 12-19) và 2 LP E-core (CPU 20-21), hình ở mục 5.2. Mỗi thread được ghim vào một CPU cố định. Máy cắm sạc, governor `powersave`, EPP `balance_performance`, turbo bật. `kernel.perf_event_paranoid` đặt là 1 để `perf` đếm được mà không cần root. Mỗi lab chạy ít nhất năm lần, và bảng ghi median kèm khoảng min-max. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output.

## 1. Ý chính cần nắm

**MESI** là giao thức cache coherence (nhất quán cache). Mỗi cache line trong cache của mỗi core mang một trong bốn trạng thái: Modified, Exclusive, Shared, Invalid. Core chỉ đọc hay ghi line khi trạng thái cho phép, và muốn đổi trạng thái thì phải hỏi các core khác. Intel dùng MESI cho L1 data cache, L2 và L3 (Intel SDM tập 3A, mục 14.4).

> Nhiều core được cùng giữ bản đọc của một line. Muốn ghi, core phải là core duy nhất giữ line đó, nên bản sao ở mọi core khác bị hủy trước. Vì vậy dữ liệu chỉ đọc chia sẻ được mà không sinh lưu lượng giữa các core, còn dữ liệu bị nhiều core thay nhau ghi thì line của nó phải chuyển qua lại giữa các core.

Ba điều quan trọng nhất:

- **Là gì**: bốn trạng thái cho mỗi line trong mỗi cache, cùng quy tắc đổi trạng thái khi chính core đó đọc ghi và khi core khác đọc ghi cùng line (mục 3, mục 4).
- **Để làm gì**: cho mỗi core giữ bản sao riêng trong cache nhanh của mình, mà mọi core vẫn thấy một giá trị duy nhất cho mỗi địa chỉ. Phần mềm không phải tự xả hay đồng bộ cache (mục 2).
- **Vì sao phải hiểu kỹ**: nó quyết định giá của dữ liệu dùng chung. Trên máy đo, đọc line trong L1 của mình mất khoảng 1 ns, một lần đọc line đang ở core khác mất 61-66 ns, đọc từ RAM mất 126 ns (mục 5.1). Hai thread chuyền một line qua lại thì mỗi lượt tốn 17-98 ns tùy cặp core (mục 5.2). Hai biến khác nhau nằm chung một line cũng tranh nhau như một biến (mục 6).

## 2. Bài toán coherence

Mỗi core có cache riêng vì RAM quá xa. Trên máy đo, đọc một line đang nằm trong L1 của chính core mất khoảng 1 ns, còn đọc từ RAM mất khoảng 126 ns (mục 5.1). Mỗi P-core có L1 data 48 KiB và L2 2 MiB của riêng nó (Output ở mục 5.2), nên đa số lần đọc ghi không phải rời khỏi core.

Cache riêng sinh ra bản sao. Khi hai core cùng dùng một biến, mỗi core giữ một bản trong cache của mình. Nếu không có gì can thiệp, chuyện sau sẽ xảy ra:

<div align="center">

| Bước | Core 0 | Core 1 | RAM |
|:---|:---|:---|:---|
| 1. Cả hai đọc `x` | L1 có `x = 0` | L1 có `x = 0` | `x = 0` |
| 2. Core 0 ghi `x = 1` | L1 có `x = 1` | L1 vẫn có `x = 0` | `x = 0` |
| 3. Core 1 đọc `x` | | Đọc ra 0 từ L1 của mình | |

</div>

L1 của core 1 trả lời ngay mà không hỏi ai, nên core 1 đọc giá trị cũ mãi. Cache coherence ngăn chuyện này bằng hai quy tắc ([Nagarajan và cộng sự](https://doi.org/10.1007/978-3-031-01764-3), chương 2):

- **Một core ghi, hoặc nhiều core đọc** (single-writer, multiple-reader). Tại mỗi thời điểm, một line hoặc chỉ có đúng một core được đọc và ghi, hoặc có nhiều core nhưng chỉ được đọc.
- **Lần đọc thấy lần ghi gần nhất** (data-value invariant). Khi một core vừa nhận quyền đọc hay ghi một line, giá trị nó thấy là giá trị của lần ghi cuối cùng vào line đó.

Ở bước 2 của bảng, quy tắc đầu buộc core 0 hủy bản sao ở core 1 trước khi ghi. Ở bước 3, core 1 không còn bản sao nên phải hỏi, và nhận được `x = 1`.

Đơn vị của coherence là cache line, không phải biến. Trên máy đo, mỗi line dài 64 byte (`coherency_line_size` trong `/sys/devices/system/cpu/cpu1/cache/index0/`, Output ở mục 5.2). Hai biến nằm chung một line được coi như một (mục 6).

Để giữ hai quy tắc, mỗi lần đọc hay ghi trượt cache được gửi thành yêu cầu ra mạng nối các core. Trên máy đo, P-core và E-core nối với nhau qua ring bus và L3 (hình ở mục 5.2). Yêu cầu trượt L2 tới L3 trước. Intel mô tả bộ đếm PMU của CPU này theo hai loại lần đọc trúng L3: loại "without snoops required", và loại kèm "cross-core snoop", tức phải hỏi cache của core khác ([`cache.json`, dòng 547](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L547) và [dòng 558](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L558)). Core được hỏi (snoop) trả lời theo trạng thái nó đang giữ. Cách L3 biết phải hỏi core nào (snoop filter, directory) là chủ đề riêng, sẽ viết ở `memory/cache/coherence/`.

## 3. Bốn trạng thái

Mỗi line trong L1 data cache, L2 và L3 có hai bit trạng thái (Intel SDM tập 3A, mục 14.4). Hai cột cuối của bảng dưới đây lấy từ bảng 14-4 của SDM:

<div align="center">

| Trạng thái | Ý nghĩa | Bản trong bộ nhớ | Core khác có bản sao |
|:---|:---|:---|:---|
| M (Modified) | Core này đã ghi, đây là bản duy nhất | Cũ | Không |
| E (Exclusive) | Core này giữ riêng, chưa ghi | Hợp lệ | Không |
| S (Shared) | Có thể nhiều core cùng giữ để đọc | Hợp lệ | Có thể |
| I (Invalid) | Không có dữ liệu dùng được | | Có thể |

</div>

- **M là line core này còn nợ bộ nhớ một lần ghi.** Line đã khác RAM. Core khác hỏi tới thì cache giữ M phải gửi dữ liệu ([McKenney](http://www.rdrop.com/users/paulmck/scalability/paper/whymb.2010.07.23a.pdf), mục 2.2). Line bị đẩy khỏi cache thì phải được ghi về (writeback).
- **S là trạng thái của dữ liệu chỉ đọc.** Mọi core giữ bản S đều đọc thẳng từ L1 của mình, không gửi gì cho core khác. Đọc line S tốn 1.1 ns, như đọc dữ liệu riêng (mục 5.1).
- **Nhờ E, đọc rồi ghi dữ liệu riêng không phải gửi yêu cầu nào cho core khác.** Ví dụ một thread đọc bộ đếm của riêng nó, cộng 1, rồi ghi lại. Line ở E nghĩa là không core nào khác có bản sao, nên lần ghi đổi E thành M mà không gửi gì. Nếu chỉ có M, S, I (giao thức MSI), line sau lần đọc ở S, và lần ghi phải gửi yêu cầu hủy bản sao dù không core nào có. Mục 5.1 đo hai trường hợp gần nhất: ghi vào line E tốn 3.4 ns, ghi vào line S mà một core khác đang giữ tốn 50.5 ns. Giá của lần hủy khi không core nào giữ bản sao thì note không đo.
- **I là line chưa từng được nạp, đã bị đẩy khỏi cache, hoặc đã bị core khác hủy.**

## 4. Chuyển trạng thái

Core đổi trạng thái của line bằng cách gửi yêu cầu cho các core khác rồi chờ trả lời. Mục này theo mô hình MESI của [McKenney](http://www.rdrop.com/users/paulmck/scalability/paper/whymb.2010.07.23a.pdf), mục 2.2 và 2.3: các loại yêu cầu, bảng chuyển trạng thái, một ví dụ, và chuyện hai yêu cầu đến cùng lúc. Mục 5.1 đo xem máy đo làm theo bảng này tới đâu.

### 4.1. Bốn loại yêu cầu

MESI cần bốn loại yêu cầu. Câu trả lời gồm hai loại thông điệp: dữ liệu của line (read response) và xác nhận đã hủy bản sao (invalidate acknowledge):

<div align="center">

| Yêu cầu | Core gửi khi | Ai trả lời |
|:---|:---|:---|
| Read | Đọc mà line ở I | Cache giữ line ở M phải gửi dữ liệu. Không có thì bộ nhớ hay một cache khác gửi |
| Read invalidate | Ghi mà line ở I | Như Read, kèm xác nhận đã hủy từ mọi core có bản sao |
| Invalidate | Ghi mà line ở S | Mọi core có bản sao, bằng xác nhận đã hủy |
| Writeback | Line ở M bị đẩy khỏi cache | Không cần trả lời |

</div>

Trên CPU Intel, yêu cầu đọc kèm quyền ghi này gọi là RFO (read for ownership). Intel mô tả bộ đếm `offcore_requests.demand_rfo` của CPU đo là *"demand RFO (read for ownership) requests including regular RFOs, locks"* ([`cache.json`, dòng 1069](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L1069)). Từ đây note gọi read invalidate là RFO.

### 4.2. Bảng chuyển trạng thái

Hình dưới đây gom các lần đổi trạng thái của một line trong cache của một core. Nửa trên là khi chính core đó đọc ghi, nửa dưới là khi core khác đọc ghi cùng line:

<p align="center">
  <img src="images/mesi_states.svg" alt="Sơ đồ chuyển trạng thái MESI: core này ghi thì S, E, I đều thành M; core này đọc thì I thành E hay S; core khác ghi thì mọi trạng thái thành I; core khác đọc thì M và E thành S">
</p>

Bảng dưới đây ghi đủ từng ô: trạng thái mới và việc core phải làm. Chữ trong ngoặc là tên transition trong hình 3 của McKenney (mục 2.3):

<div align="center">

| Đang ở | Core này đọc | Core này ghi | Nhận Read | Nhận RFO | Nhận Invalidate |
|:---|:---|:---|:---|:---|:---|
| M | Giữ M | Giữ M | Gửi dữ liệu, có thể ghi về, thành S (f) | Gửi dữ liệu và xác nhận, thành I (c) | Không xảy ra |
| E | Giữ E | Thành M, không gửi gì (b) | Thành S, dữ liệu từ core này hay bộ nhớ (g) | Gửi dữ liệu và xác nhận, thành I (i) | Không xảy ra |
| S | Giữ S | Gửi Invalidate, chờ đủ xác nhận, thành M (e) | Giữ S | Gửi xác nhận, thành I | Gửi xác nhận, thành I (l) |
| I | Gửi Read, chờ dữ liệu, thành S (k) hay E | Gửi RFO, chờ dữ liệu và đủ xác nhận, thành M (d) | Giữ I | Giữ I | Giữ I |

</div>

- **Invalidate chỉ đến từ core đang giữ S.** Vì vậy core giữ M hay E không bao giờ nhận nó.
- **Ô "S nhận RFO" theo định nghĩa ở mục 2.2 của McKenney.** RFO vừa đọc vừa bảo mọi cache khác hủy bản sao, nên core giữ S hủy rồi gửi xác nhận.
- **Lần ghi thường đi qua E.** Transition (d) và (e) là lệnh đọc-sửa-ghi nguyên tử. Với lệnh ghi thường, McKenney cho line I đi tới E bằng (j), line S tới E bằng (h), rồi lên M bằng (b) khi lần ghi xong. Kết quả cuối giống nhau: line ở M, không core nào khác có bản sao.
- **Đẩy line ra.** Line M bị đẩy ra thì core gửi Writeback kèm dữ liệu, rồi line thành I (McKenney mục 2.2). Transition (a) là ghi về mà vẫn giữ line và quyền ghi: M thành E. Transition (h) có thêm một đường: mọi core khác bỏ line bằng writeback, nên core cuối cùng còn giữ line S thành E.
- **Lần đọc trượt thành E hay S.** McKenney cho lần đọc trượt luôn thành S (k). Bảng 14-4 của SDM chỉ định nghĩa E là không cache nào khác có bản sao. Trên máy đo, lần đọc trượt khi không core nào khác giữ line cho line ở E: ở hàng "E ở A" của mục 5.1, lần ghi ngay sau đó tốn 3.4 ns và không gửi RFO nào.

Bảng này là mô hình trên giấy. Mục 5.1 cho thấy máy đo làm khác ở ô "M nhận Read": core đọc nhận luôn quyền ghi, không chỉ một bản S.

### 4.3. Ví dụ hai core

Ví dụ hai core cùng dùng một biến `x` cho thấy line đi qua lại thế nào, theo đúng bảng ở mục 4.2:

<div align="center">

| Bước | Lệnh | Yêu cầu và người trả lời | Core 0 | Core 1 |
|:---|:---|:---|:---:|:---:|
| 1 | Core 0 đọc `x` | Read, bộ nhớ gửi dữ liệu | E | I |
| 2 | Core 1 đọc `x` | Read, core 0 hay bộ nhớ gửi dữ liệu (g) | S | S |
| 3 | Core 0 ghi `x = 1` | Invalidate, core 1 xác nhận (l) | M | I |
| 4 | Core 1 đọc `x` | Read, core 0 gửi dữ liệu và ghi về (f) | S | S |
| 5 | Core 1 ghi `x = 2` | Invalidate, core 0 xác nhận | I | M |
| 6 | Core 0 ghi `x = 3` | RFO, core 1 gửi dữ liệu và xác nhận (c) | M | I |

</div>

Từ bước 3, mỗi lần một core ghi thì bản của core kia thành I, và lần truy cập tiếp theo của core kia phải lấy line về. Hai core ghi xen kẽ một biến thì line chạy qua lại giữa hai core ở mọi lần ghi. Ở bước 4, line M muốn thành S thì bản trong bộ nhớ phải được cập nhật, vì bảng 14-4 của SDM ghi bản trong bộ nhớ của line S là *"Valid"*. McKenney viết lần đổi (f) này kèm chữ *"possibly also writing it back to memory"*. Mục 7.2 nói về biến thể bỏ được lần ghi về này.

### 4.4. Hai yêu cầu cùng lúc

Hai core cùng giữ S có thể cùng muốn ghi, nên cùng gửi Invalidate. McKenney trả lời đúng chuyện này ở Quick Quiz 1 (đáp án ở trang 24-25): core nào giành được bus chung trước thì thắng. Core thua phải hủy bản sao của mình và gửi xác nhận cho core thắng. Ngay sau đó core thua gửi RFO, vì nó vẫn cần ghi mà không còn bản sao nào, nên chiến thắng của core kia *"will be quite ephemeral"*.

Như vậy, trong mô hình bus chung, bus là chỗ xếp thứ tự mọi yêu cầu cho cùng một line. Yêu cầu đến sau thấy kết quả của yêu cầu đến trước, nên không có lúc nào hai core cùng giữ quyền ghi. Bài của McKenney không nói CPU không có bus chung, như ring bus của máy đo, xếp thứ tự ở đâu. Note này cũng không đo chỗ đó.

## 5. Giá của từng lần chuyển

### 5.1. Một lần đọc và một lần ghi

> Ghi vào một line mà core khác chỉ đang đọc tốn khoảng 50 ns, gấp mười lăm lần ghi vào line chỉ mình đang giữ (3.4 ns). Core kia không sửa gì, nhưng bản sao của nó vẫn phải bị hủy trước.

Chương trình dưới đây đo độ trễ (latency) của một lần đọc và một lần ghi của core A (CPU 1), theo trạng thái của line ngay trước lần truy cập. Core B (CPU 3) và core C (CPU 6) là hai P-core khác, dùng để đưa line vào trạng thái cần. Mỗi lượt đo đi qua 256 line theo thứ tự xáo trộn. Mỗi line chứa con trỏ tới line kế tiếp, nên lần truy cập sau phải chờ lần trước xong, và prefetcher không đoán trước được.

Lần ghi dùng `fetch_add(0)`, tức `lock xadd`. Lệnh ghi không có `lock` chỉ đặt giá trị vào store buffer rồi chạy tiếp, nên không lộ giá của lần đổi trạng thái (mục 7.1). `lock xadd` thì chỉ xong khi core đã giữ line ở M.

Mỗi dòng in ra là median qua 1001 lượt. Mỗi lượt lấy thời gian đi hết chuỗi, trừ thời gian của chính lần gọi đồng hồ (13 ns, dòng đầu của Output), rồi chia cho số line. Chương trình cũng đọc bộ đếm PMU của thread A trong đúng vùng đo, bằng `perf_event_open` và lệnh `rdpmc`. Mỗi cột đếm là số lần xảy ra trên một lần truy cập:

<div align="center">

| Cột | Event | Intel mô tả |
|:---|:---|:---|
| `fwd` | [`mem_load_l3_hit_retired.xsnp_fwd`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L503) | *"HitM responses from shared L3"* |
| `no_fwd` | [`mem_load_l3_hit_retired.xsnp_no_fwd`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L558) | *"L3 and cross-core snoop hits in on-pkg core cache"* |
| `none` | [`mem_load_l3_hit_retired.xsnp_none`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L547) | *"hits in L3 without snoops required"* |
| `miss` | [`mem_load_l3_hit_retired.xsnp_miss`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L536) | *"L3 hit and cross-core snoop missed in on-pkg core cache"* |
| `dram` | [`mem_load_l3_miss_retired.local_dram`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L569) | *"missed L3 but serviced from local dram"* |
| `rfo` | [`offcore_requests.demand_rfo`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L1066) | *"Demand RFO requests including regular RFOs, locks, ItoM"* |

</div>

Năm cột đầu đếm lần đọc đã retire, tách theo nơi dữ liệu đến. Trong lab này, phần đọc của `lock xadd` không hiện ở các cột đó, nên lần ghi chỉ hiện qua cột `rfo`. Dòng `store` của hai hàng đầu đo lệnh ghi thường, dùng ở mục 7.1:

<details>
<summary>Code</summary>

```cpp
// What one access costs, by the MESI state its cache line is in beforehand.
// Thread A on CPU 1 touches N cache lines (256 unless given on the command
// line) in a scrambled order, so the prefetchers cannot run ahead. Each line
// holds a pointer to the next one, so every access waits for the one before
// it. A load pass reads the pointers. A write pass runs fetch_add(0) on them,
// a lock xadd that writes the line and returns the pointer. A store pass, run
// for two states only, does N plain stores that do not wait for each other,
// then one mfence. Before every pass, A, thread B on CPU 3 and, for one
// state, thread C on CPU 6 (three different P-cores) put all N lines into one
// state.
//
// The first line gives N and the clock overhead: the median time between two
// back-to-back steady_clock::now() calls. Then each line is one state and one
// kind of pass:
//   ns      median over 1001 passes of (pass time - clock overhead) / N
//   fwd ... P-core PMU counts of thread A inside the timed passes, per access.
//           fwd, no_fwd, none, miss: mem_load_l3_hit_retired.xsnp_*, loads
//           that hit L3 with the snoop response named. dram:
//           mem_load_l3_miss_retired.local_dram. rfo:
//           offcore_requests.demand_rfo. The four xsnp events are counted on
//           the first half of the passes, dram and rfo on the second half.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread state_cost.cpp -o state_cost && ./state_cost [N]

#include <linux/perf_event.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <x86intrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>

constexpr int max_lines = 256;
constexpr int stride = 128;  // one line from each 128-byte pair, so the adjacent-line prefetcher brings in nothing used here
constexpr int passes = 1001;

struct node {
    node* next;
    long value;
};

alignas(4096) static char area[max_lines * stride];
static int lines = max_lines;
static int order[max_lines];
static double clock_ns;

template <typename T>
struct alignas(64) own_line {  // sizeof is 64, so no other variable shares the line
    T v;
};
static own_line<node* volatile> sink;  // written by A only, apart from what B reads

enum : int { idle, to_write, to_read, quit };
enum : int { b, c };
static own_line<std::atomic<int>> command[2] = {{idle}, {idle}};
static own_line<std::atomic<int>> done[2] = {{0}, {0}};

static node* at(int i) { return reinterpret_cast<node*>(area + i * stride); }

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

struct event {
    const char* name;
    unsigned long config;  // umask << 8 | event, from perf list --details
    int group;
    int fd;
    perf_event_mmap_page* page;
};

constexpr int n_events = 6;
static event events[n_events] = {
    {"fwd", 0x04d2, 0, -1, nullptr},     // perf lists xsnp_hitm with the same code
    {"no_fwd", 0x02d2, 0, -1, nullptr},  // and xsnp_hit with this one
    {"none", 0x08d2, 0, -1, nullptr},
    {"miss", 0x01d2, 0, -1, nullptr},
    {"dram", 0x01d3, 1, -1, nullptr},
    {"rfo", 0x0421, 1, -1, nullptr},
};
static int leader[2] = {-1, -1};

static void open_events() {
    int type;
    FILE* f = std::fopen("/sys/bus/event_source/devices/cpu_core/type", "r");
    if (!f || std::fscanf(f, "%d", &type) != 1)
        std::exit(1);
    std::fclose(f);
    for (event& e : events) {
        perf_event_attr a{};
        a.size = sizeof(a);
        a.type = type;
        a.config = e.config;
        a.disabled = leader[e.group] == -1;
        a.exclude_kernel = 1;
        a.exclude_hv = 1;
        e.fd = syscall(SYS_perf_event_open, &a, 0, -1, leader[e.group], 0);
        if (e.fd < 0) {
            std::perror(e.name);
            std::exit(1);
        }
        if (leader[e.group] == -1)
            leader[e.group] = e.fd;
        void* m = mmap(nullptr, sysconf(_SC_PAGESIZE), PROT_READ, MAP_SHARED, e.fd, 0);
        if (m == MAP_FAILED) {
            std::perror("mmap");
            std::exit(1);
        }
        e.page = static_cast<perf_event_mmap_page*>(m);
    }
}

static void use_group(int g) {
    ioctl(leader[1 - g], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    ioctl(leader[g], PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
}

// rdpmc from user space: index is the hardware counter plus one, 0 when the event is not on a counter.
// rdpmc does not wait for older loads, so the lfence keeps a load from before the window out of it.
static void read_events(int g, unsigned long long* v) {
    _mm_lfence();
    for (int i = 0; i < n_events; ++i)
        if (events[i].group == g) {
            if (events[i].page->index == 0 || !events[i].page->cap_user_rdpmc)
                std::exit(2);
            v[i] = __rdpmc(events[i].page->index - 1);
        }
}

static void write_all() {
    for (int i = 0; i < lines; ++i)
        *static_cast<volatile long*>(&at(order[i])->value) = i;
    _mm_mfence();
}

static void read_all() {
    for (int i = 0; i < lines; ++i)
        (void)*static_cast<volatile long*>(&at(order[i])->value);
    _mm_mfence();
}

static void flush_all() {
    for (int i = 0; i < lines; ++i)
        _mm_clflush(at(i));
    _mm_mfence();
}

static void helper(int who, int cpu) {
    pin(cpu);
    for (;;) {
        int cmd;
        while ((cmd = command[who].v.load(std::memory_order_acquire)) == idle)
            _mm_pause();
        if (cmd == quit)
            return;
        if (cmd == to_write)
            write_all();
        else
            read_all();
        command[who].v.store(idle, std::memory_order_relaxed);
        done[who].v.fetch_add(1, std::memory_order_release);
    }
}

static void ask(int who, int cmd) {
    int before = done[who].v.load(std::memory_order_acquire);
    command[who].v.store(cmd, std::memory_order_release);
    while (done[who].v.load(std::memory_order_acquire) == before)
        _mm_pause();
}

static void loads() {
    node* p = at(order[0]);
    for (int i = 0; i < lines; ++i)
        p = p->next;
    sink.v = p;
}

static void writes() {
    node* p = at(order[0]);
    for (int i = 0; i < lines; ++i)
        p = reinterpret_cast<node*>(__atomic_fetch_add(reinterpret_cast<long*>(&p->next), 0, __ATOMIC_RELAXED));
    sink.v = p;
}

static double median(std::vector<double>& v) {
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

struct op {
    const char* name;
    void (*pass)();
    std::vector<double> t;
    unsigned long long count[n_events];
};

template <typename Setup>
static void row(const char* name, Setup setup, bool with_store = false) {
    op ops[] = {{"load", loads, {}, {}}, {"write", writes, {}, {}}, {"store", write_all, {}, {}}};
    int n_ops = with_store ? 3 : 2;
    int group_passes[2] = {};
    unsigned long long v0[n_events], v1[n_events];
    for (int i = 0; i < passes; ++i) {
        int g = i < passes / 2 ? 0 : 1;
        if (i == 0 || i == passes / 2)
            use_group(g);
        ++group_passes[g];
        for (int j = 0; j < n_ops; ++j) {
            op& o = ops[j];
            setup();
            read_events(g, v0);
            auto t0 = std::chrono::steady_clock::now();
            o.pass();
            auto t1 = std::chrono::steady_clock::now();
            read_events(g, v1);
            for (int k = 0; k < n_events; ++k)
                if (events[k].group == g)
                    o.count[k] += (v1[k] - v0[k]) & ((1ULL << events[k].page->pmc_width) - 1);
            o.t.push_back((std::chrono::duration<double, std::nano>(t1 - t0).count() - clock_ns) / lines);
        }
    }
    ioctl(leader[1], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    for (int j = 0; j < n_ops; ++j) {
        op& o = ops[j];
        std::printf("%-15s %-5s %6.1f", name, o.name, median(o.t));
        for (int k = 0; k < n_events; ++k)
            std::printf(" %6.2f", double(o.count[k]) / group_passes[events[k].group] / lines);
        std::printf("\n");
    }
}

int main(int argc, char** argv) {
    if (argc > 1)
        lines = std::atoi(argv[1]);
    pin(1);
    open_events();
    std::mt19937 rng(42);
    for (int i = 0; i < lines; ++i)
        order[i] = i;
    std::shuffle(order, order + lines, rng);
    for (int i = 0; i < lines; ++i)
        at(order[i])->next = at(order[(i + 1) % lines]);
    std::thread tb(helper, b, 3);
    for (auto t0 = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(200);)
        write_all();

    std::vector<double> gaps;
    for (int i = 0; i < passes; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        auto t1 = std::chrono::steady_clock::now();
        gaps.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count());
    }
    clock_ns = median(gaps);

    std::printf("lines %d, clock overhead %.1f ns\n", lines, clock_ns);
    std::printf("%-15s %-5s %6s", "state", "op", "ns");
    for (event& e : events)
        std::printf(" %6s", e.name);
    std::printf("\n");
    row("M_in_A", [] { write_all(); }, true);
    row("E_in_A", [] { flush_all(); read_all(); });
    row("S_in_A_and_B", [] { flush_all(); read_all(); ask(b, to_read); }, true);
    row("M_in_B", [] { ask(b, to_write); });
    row("M_in_B_A_read", [] { ask(b, to_write); read_all(); });
    row("E_in_B", [] { flush_all(); ask(b, to_read); });
    row("E_in_B_A_read", [] { flush_all(); ask(b, to_read); read_all(); });
    std::thread tc(helper, c, 6);  // only for this row: a third spinning core slows the rows above
    row("S_in_B_and_C", [] { flush_all(); ask(b, to_read); ask(c, to_read); });
    command[c].v.store(quit, std::memory_order_release);
    tc.join();
    row("no_cache", [] { flush_all(); });

    command[b].v.store(quit, std::memory_order_release);
    tb.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread state_cost.cpp -o state_cost
export LC_ALL=C
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online) governor $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd,) epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd,) no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
summary() { python3 -I -c '
import sys, statistics as st
runs = [open(f).read().splitlines() for f in sys.argv[1:]]
def stat(v, f):
    return f % st.median(v) + " (" + f % min(v) + "-" + f % max(v) + ")"
clock = [float(r[0].split()[4]) for r in runs]
print("N", runs[0][0].split()[1].rstrip(","), "runs", len(runs), "clock overhead", stat(clock, "%.1f"), "ns")
names = runs[0][1].split()
table = [[r[i].split() for r in runs] for i in range(2, len(runs[0]))]
shown = [k for k in range(3, len(names)) if any(float(w[k]) > 0 for row in table for w in row)]
print("counts per access, zero in every row and run:", " ".join(names[k] for k in range(3, len(names)) if k not in shown))
for row in table:
    line = "%-13s %-5s %s ns" % (row[0][0], row[0][1], stat([float(w[2]) for w in row], "%5.1f"))
    for k in shown:
        line += "  " + names[k] + " " + stat([float(w[k]) for w in row], "%.2f")
    print(line)
' "$@"; }
cat /proc/sys/kernel/perf_event_paranoid
for i in 1 2 3 4 5; do cond; ./state_cost > run$i.txt; done
summary run?.txt
# -> 1
# -> load 2.63 2.49 2.66 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.63 2.49 2.66 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.63 2.49 2.66 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.63 2.49 2.66 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> N 256 runs 5 clock overhead 13.0 (13.0-15.0) ns
# -> counts per access, zero in every row and run: no_fwd miss
# -> M_in_A        load    1.1 (  1.1-  1.3) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_A        write   3.6 (  3.6-  5.1) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_A        store   0.3 (  0.3-  0.7) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_A        load    1.0 (  1.0-  1.1) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_A        write   3.4 (  3.4-  3.6) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_A_and_B  load    1.1 (  1.1-  1.1) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_A_and_B  write  50.5 ( 50.4- 50.5) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> S_in_A_and_B  store   9.1 (  9.0-  9.2) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> M_in_B        load   65.8 ( 65.7- 65.8) ns  fwd 1.00 (1.00-1.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_B        write  70.7 ( 70.7- 70.7) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> M_in_B_A_read load    1.0 (  1.0-  1.0) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_B_A_read write   3.4 (  3.4-  3.4) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_B        load   61.0 ( 61.0- 61.1) ns  fwd 0.99 (0.98-1.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_B        write  66.0 ( 65.9- 66.0) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.99 (0.99-1.00)
# -> E_in_B_A_read load    1.1 (  1.1-  1.1) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_B_A_read write  43.2 ( 42.8- 50.5) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (0.99-1.00)
# -> S_in_B_and_C  load   14.7 ( 14.7- 14.9) ns  fwd 0.00 (0.00-0.00)  none 0.98 (0.85-0.99)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_B_and_C  write  56.8 ( 51.9- 57.1) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (0.99-1.00)
# -> no_cache      load  126.0 (125.9-126.7) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.99 (0.97-0.99)  rfo 0.00 (0.00-0.00)
# -> no_cache      write 131.3 (131.0-132.2) ns  fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.99 (0.97-1.00)
```

</details>

Qua năm lần chạy, median và min-max:

<div align="center">

| Trạng thái trước khi A truy cập | A đọc | A ghi | Bộ đếm, mỗi lần truy cập | Chuyện xảy ra |
|:---|---:|---:|:---|:---|
| M ở A | 1.1 ns (1.1-1.3) | 3.6 ns (3.6-5.1) | Mọi cột 0 | Trúng L1, không gửi gì |
| E ở A | 1.0 ns (1.0-1.1) | 3.4 ns (3.4-3.6) | Mọi cột 0 | Lần ghi đổi E thành M, không gửi gì |
| S ở A và B | 1.1 ns (1.1-1.1) | 50.5 ns (50.4-50.5) | Ghi: `rfo` 1.00 | Lần ghi gửi RFO, chờ B xác nhận |
| M ở B | 65.8 ns (65.7-65.8) | 70.7 ns (70.7-70.7) | Đọc: `fwd` 1.00. Ghi: `rfo` 1.00 | B gửi dữ liệu |
| M ở B, rồi A đọc | 1.0 ns (1.0-1.0) | 3.4 ns (3.4-3.4) | Mọi cột 0 | Lần đọc trước đã cho A quyền ghi |
| E ở B | 61.0 ns (61.0-61.1) | 66.0 ns (65.9-66.0) | Đọc: `fwd` 0.99. Ghi: `rfo` 0.99 | B gửi dữ liệu |
| E ở B, rồi A đọc | 1.1 ns (1.1-1.1) | 43.2 ns (42.8-50.5) | Ghi: `rfo` 1.00 | Lần đọc trước chỉ cho A bản S |
| S ở B và C | 14.7 ns (14.7-14.9) | 56.8 ns (51.9-57.1) | Đọc: `none` 0.98. Ghi: `rfo` 1.00 | L3 gửi dữ liệu, không hỏi core nào |
| Không cache nào có | 126.0 ns (125.9-126.7) | 131.3 ns (131.0-132.2) | Đọc: `dram` 0.99. Ghi: `rfo` 0.99 | Lấy từ RAM |

</div>

- **Ghi vào line S đắt hơn mười lần, dù không ai sửa gì.** B chỉ giữ một bản đọc, nhưng A vẫn phải gửi RFO và chờ B xác nhận. Hàng "E ở A" cho thấy E đáng giá thế nào: line chỉ mình giữ thì lần ghi chỉ tốn giá của lệnh `lock` (mục 3.3 của [atomic.md](../../../../multithread/atomic/atomic.md)).
- **Line E ở core khác đắt gần bằng line M.** B được đổi E thành M mà không báo ai, nên không ai biết line ở B còn giống RAM hay không. Lần đọc của A vẫn phải hỏi B, và B gửi dữ liệu (`fwd` 0.99). Intel mô tả `xsnp_fwd` là câu trả lời từ line đã bị sửa (HitM), nhưng trên máy đo nó cũng đếm lần đọc line E chưa bị ghi.
- **Đọc line M ở core khác thì nhận luôn quyền ghi.** Sau khi A đọc các line M ở B, lần ghi của A chỉ tốn 3.4 ns và không gửi RFO nào. Vậy A nhận line ở trạng thái ghi được, và theo quy tắc một core ghi, bản ở B không còn. Đây là chỗ máy đo làm khác ô "M nhận Read" ở mục 4.2. Với line E thì máy đo làm đúng transition (g): sau lần đọc, lần ghi của A vẫn gửi RFO và tốn 43.2 ns, vì A chỉ nhận bản S.
- **Line S ở hai core khác do L3 trả lời.** Lần đọc của A chỉ tốn 14.7 ns, và bộ đếm ghi `none`: trúng L3, không hỏi core nào. Lần đọc này nhanh gấp 61.0 / 14.7 = 4.1 lần so với đọc line E ở B. Mục 7.2 so trường hợp này với trạng thái F.
- **Đọc line S của chính mình gần như không tốn gì thêm.** 1.1 ns, ngang đọc dữ liệu riêng.
- **Line ở core khác tốn khoảng một nửa RAM.** 61.0-65.8 ns so với 126.0 ns. Cột `dram` bằng 0 ở các hàng đó: dữ liệu đi thẳng giữa hai cache, không qua RAM.

### 5.2. Đường đi giữa hai core

> Cùng một chương trình, giá mỗi lượt chuyền line chênh gần sáu lần tùy cặp CPU, từ 17 tới 98 ns. Đo code nhiều thread trên CPU hybrid thì phải ghim thread.

Mục 5.1 đo ba P-core. Line đi đường nào còn tùy hai core dùng chung cache nào. Hình dưới đây là cache của máy đo, dựng từ `/sys/devices/system/cpu/cpu*/cache/` và bài phân tích Crestmont của [Chips and Cheese](https://chipsandcheese.com/p/meteor-lakes-e-cores-crestmont-makes-incremental-progress). Bài đó đo Core Ultra 7 155H, không phải 165H như máy đo:

<p align="center">
  <img src="images/topology.svg" alt="Cache của Core Ultra 7 165H: sáu P-core và hai cụm bốn E-core dùng chung L3 qua ring bus; hai LP E-core trên SoC tile chỉ có L2 chung và nối qua Scalable Fabric">
</p>

Thông tin cache của máy đo, đọc từ `lscpu` và sysfs:

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
lscpu -C
lscpu | grep -E '^(Model name|Socket\(s\)|Core\(s\) per socket|Thread\(s\) per core):'
cd /sys/devices/system/cpu
for c in 1 12 20; do
  for i in cpu$c/cache/index*; do
    echo "cpu$c L$(cat $i/level) $(cat $i/type) $(cat $i/size) shared with $(cat $i/shared_cpu_list)"
  done
done
echo "cpu1 coherency_line_size $(cat cpu1/cache/index0/coherency_line_size)"
for c in 1 3; do echo "cpu$c thread_siblings_list $(cat cpu$c/topology/thread_siblings_list)"; done
for c in 1 12 20; do echo "cpu$c cpuinfo_max_freq $(cat cpu$c/cpufreq/cpuinfo_max_freq)"; done
# -> NAME ONE-SIZE ALL-SIZE WAYS TYPE        LEVEL  SETS PHY-LINE COHERENCY-SIZE
# -> L1d       48K     544K   12 Data            1    64        1             64
# -> L1i       64K     896K   16 Instruction     1    64        1             64
# -> L2         2M      18M   16 Unified         2  2048        1             64
# -> L3        24M      24M   12 Unified         3 32768        1             64
# -> Model name:                           Intel(R) Core(TM) Ultra 7 165H
# -> Thread(s) per core:                   2
# -> Core(s) per socket:                   16
# -> Socket(s):                            1
# -> cpu1 L1 Data 48K shared with 1-2
# -> cpu1 L1 Instruction 64K shared with 1-2
# -> cpu1 L2 Unified 2048K shared with 1-2
# -> cpu1 L3 Unified 24576K shared with 0-19
# -> cpu12 L1 Data 32K shared with 12
# -> cpu12 L1 Instruction 64K shared with 12
# -> cpu12 L2 Unified 2048K shared with 12-15
# -> cpu12 L3 Unified 24576K shared with 0-19
# -> cpu20 L1 Data 32K shared with 20
# -> cpu20 L1 Instruction 64K shared with 20
# -> cpu20 L2 Unified 2048K shared with 20-21
# -> cpu1 coherency_line_size 64
# -> cpu1 thread_siblings_list 1-2
# -> cpu3 thread_siblings_list 3-4
# -> cpu1 cpuinfo_max_freq 5000000
# -> cpu12 cpuinfo_max_freq 3800000
# -> cpu20 cpuinfo_max_freq 2500000
```

</details>

Hai hyper-thread của một P-core dùng chung L1 và L2 (CPU 1 và 2). Bốn E-core một cụm dùng chung L2 (CPU 12-15). Mọi P-core và E-core dùng chung L3 24 MiB (CPU 0-19). Hai LP E-core dùng chung L2 và không có L3. Cột `ONE-SIZE` của `lscpu -C` ghi cỡ cache của P-core; L1 data của E-core là 32 KiB, như các dòng sysfs cho thấy. `Core(s) per socket` là 16, gồm 6 P-core, 8 E-core và 2 LP E-core, và máy có một socket.

Chương trình dưới đây cho hai thread thay nhau tăng một bộ đếm. Mỗi thread chờ tới lượt mình rồi cộng 1. Mỗi lượt, line chứa bộ đếm đi từ core vừa ghi sang core sắp ghi. Số in ra là thời gian của 2 triệu lượt chia cho 2 triệu. Khác mục 5.1, core chờ ở đây quay đọc liên tục, nên số đo không phải độ trễ của một lần truy cập đứng riêng (mục 5.3):

<details>
<summary>Code</summary>

```cpp
// Two threads take turns on one counter: each waits until the counter reaches
// its turn, then adds 1. Every turn moves the counter's cache line from the
// core that wrote it last to the core that writes it next, so the time per
// turn is the cost of passing one line between the two cores.
//
// Arguments: two logical CPUs a and b, and optionally the word "pause". The
// main thread runs on CPU a, the second thread on CPU b. With "pause", the
// wait loop runs _mm_pause() on every check. The program prints the wall time
// of all turns divided by the number of turns (both threads together).
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread ping_pong.cpp -o ping_pong && ./ping_pong 1 3

#include <immintrin.h>
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

constexpr long turns = 2000000;

alignas(64) static std::atomic<long> counter;
static std::atomic<bool> ready;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <bool relax>
static void play(long first) {
    for (long t = first; t < turns; t += 2) {
        while (counter.load(std::memory_order_acquire) != t) {
            if (relax) {
                _mm_pause();
            }
        }
        counter.store(t + 1, std::memory_order_release);
    }
}

int main(int argc, char** argv) {
    int a = std::atoi(argv[1]);
    int b = std::atoi(argv[2]);
    auto game = argc > 3 ? play<true> : play<false>;
    pin(a);
    std::thread tb([=] {
        pin(b);
        ready.store(true);
        game(1);
    });
    while (!ready.load()) {
    }
    auto t0 = std::chrono::steady_clock::now();
    game(0);
    tb.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("CPU %d and %d%s: %.1f ns per turn\n", a, b, argc > 3 ? " pause" : "", ns / turns);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ping_pong.cpp -o ping_pong
export LC_ALL=C
cond() {
  echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online)" \
    "gov $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u)" \
    "epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u)" \
    "no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
}
stats() {
  python3 -I -c '
import sys, statistics
d = {}
for line in sys.stdin:
    k, v = line.split(":")
    d.setdefault(k, []).append(float(v.split()[0]))
p = int(sys.argv[1])
for k, v in d.items():
    print(f"{k}: n={len(v)} median={statistics.median(v):.{p}f} min-max={min(v):.{p}f}-{max(v):.{p}f}")
' "$1"
}
for i in 1 2 3 4 5; do
  cond
  for p in "1 2" "1 3" "1 12" "12 16" "13 17" "12 13" "16 17" "20 21" "1 20"; do ./ping_pong $p; done >> runs.txt
done
# -> load 5.16 3.70 2.88 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 5.16 3.70 2.88 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 5.07 3.71 2.89 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 5.07 3.71 2.89 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 5.07 3.71 2.89 ac 1 gov powersave epp balance_performance no_turbo 0
stats 1 < runs.txt
# -> CPU 1 and 2: n=5 median=17.3 min-max=17.0-18.8
# -> CPU 1 and 3: n=5 median=36.9 min-max=35.4-39.7
# -> CPU 1 and 12: n=5 median=39.1 min-max=36.3-47.6
# -> CPU 12 and 16: n=5 median=47.0 min-max=44.6-47.7
# -> CPU 13 and 17: n=5 median=45.4 min-max=42.4-46.7
# -> CPU 12 and 13: n=5 median=61.5 min-max=59.0-64.9
# -> CPU 16 and 17: n=5 median=54.6 min-max=54.1-70.9
# -> CPU 20 and 21: n=5 median=94.6 min-max=91.1-102.6
# -> CPU 1 and 20: n=5 median=97.5 min-max=84.3-98.4
```

</details>

Qua năm lần chạy, median và min-max:

<div align="center">

| Hai CPU | Dùng chung | Mỗi lượt |
|:---|:---|---:|
| 1 và 2, hai hyper-thread của một P-core | L1, L2 | 17.3 ns (17.0-18.8) |
| 1 và 3, hai P-core | L3 | 36.9 ns (35.4-39.7) |
| 1 và 12, P-core và E-core | L3 | 39.1 ns (36.3-47.6) |
| 12 và 16, hai E-core ở hai cụm | L3 | 47.0 ns (44.6-47.7) |
| 13 và 17, hai E-core ở hai cụm | L3 | 45.4 ns (42.4-46.7) |
| 12 và 13, hai E-core cùng cụm | L2, L3 | 61.5 ns (59.0-64.9) |
| 16 và 17, hai E-core cùng cụm | L2, L3 | 54.6 ns (54.1-70.9) |
| 20 và 21, hai LP E-core | L2 | 94.6 ns (91.1-102.6) |
| 1 và 20, P-core và LP E-core | Không có | 97.5 ns (84.3-98.4) |

</div>

- **Hai hyper-thread của một core rẻ nhất, nhưng vẫn tốn 17 ns.** Line không rời core: mọi bộ đếm L3 và offcore của cặp 1 và 2 gần 0 (Output PMU ở dưới). Mỗi lượt có 0.56 machine clear vì memory ordering, tức core xóa các lệnh đã chạy trước vì một lần đọc có thể sai thứ tự bộ nhớ của x86 ([`memory.json`, dòng 78](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/memory.json#L78)). Machine clear không phải nguồn của 17 ns. Thêm `_mm_pause()` vào vòng chờ thì machine clear về 0, mà mỗi lượt lại chậm hơn, 20.1 ns (Output pause ở dưới). Note chưa tìm ra thời gian đó đi vào đâu.
- **Hai E-core cùng cụm chậm hơn hai E-core khác cụm.** Dùng chung một L2 mà mỗi lượt tốn 55-62 ns, so với 45-47 ns khi ở hai cụm. Tính theo chu kỳ cũng vậy: 222 so với 157 chu kỳ mỗi lượt (Output xung nhịp ở dưới). Chips and Cheese thấy điều tương tự trên 155H, ở mục "Core to Core Latency". Họ ghi rằng coherence được xử lý ở ring bus, và cho rằng chuyển line trong cùng cụm có lẽ cần trọn một vòng đi về trên ring. Số đo ở đây chỉ cho thấy dùng chung L2 không làm việc chuyển line nhanh hơn.
- **LP E-core ở xa nhất.** Hai LP E-core không nối vào ring bus nên không có L3 chung với core nào, và coherence với chúng đi qua Scalable Fabric (Chips and Cheese). Mỗi lượt tốn 95-98 ns, kể cả giữa hai LP E-core dùng chung L2.
- **Xung nhịp giải thích một phần, nhưng chưa tách được.** Chương trình đếm chu kỳ của từng thread rồi chia cho thời gian. LP E-core chạy 2.49 GHz. Trong cặp 1 và 20, CPU 1 cũng chỉ chạy khoảng 2.47 GHz, dù `cpuinfo_max_freq` của nó là 5.0 GHz. Tính theo chu kỳ, một lượt giữa hai LP E-core tốn 227 chu kỳ, gần bằng hai E-core cùng cụm (222), và gấp 227 / 166 = 1.37 lần hai P-core. Cặp 1 và 12 cho thấy hai đầu có thể chạy hai xung nhịp khác nhau: 4.82 GHz ở P-core, 3.20 GHz ở E-core, nên một lượt là 189 chu kỳ của P-core hay 129 chu kỳ của E-core. Đếm chu kỳ của core không cho biết xung nhịp của Scalable Fabric, nên note không tách được phần của fabric.
- **Cùng một chương trình, giá chuyển line chênh gần sáu lần.** Từ 17.3 tới 97.5 ns, tức 97.5 / 17.3 = 5.6 lần. Thread nằm trên cặp CPU nào thì trả giá đó. Đo code nhiều thread trên CPU hybrid mà không ghim thread thì kết quả tùy vào chỗ scheduler đặt thread.

Bộ đếm PMU của cặp 1 và 3 và cặp 1 và 2, chia cho 2 triệu lượt. Hai nhóm event chạy trong hai process riêng, để mỗi event được đếm suốt lần chạy:

<details>
<summary>Output</summary>

```bash
a=cpu_core/mem_load_l3_hit_retired.xsnp_fwd/,cpu_core/mem_load_l3_hit_retired.xsnp_no_fwd/,cpu_core/mem_load_l3_hit_retired.xsnp_miss/,cpu_core/offcore_requests.demand_rfo/,cpu_core/machine_clears.memory_ordering/,cpu_core/cycles/
b=cpu_core/offcore_requests.demand_data_rd/,cpu_core/ocr.demand_data_rd.l3_hit.snoop_hitm/,cpu_core/l2_rqsts.all_rfo/,cpu_core/mem_load_retired.fb_hit/
for i in 1 2 3 4 5; do
  cond
  for p in "1 3" "1 2"; do
    for e in $a $b; do perf stat --no-scale -x, -e $e -- ./ping_pong $p 2>&1; done
  done >> pmu.txt
done
# -> load 4.87 3.91 3.01 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.87 3.91 3.01 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.87 3.91 3.01 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.87 3.91 3.01 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.87 3.91 3.01 ac 1 gov powersave epp balance_performance no_turbo 0
awk -F, '/^CPU/ { split($0, w, ":"); k = w[1]; next }
  { e = $3; gsub(/cpu_core\/|\/|mem_load_l3_hit_retired\.|mem_load_retired\./, "", e); print k, e ": " $1 / 2e6 }' pmu.txt | stats 2
# -> CPU 1 and 3 xsnp_fwd: n=5 median=0.14 min-max=0.05-0.22
# -> CPU 1 and 3 xsnp_no_fwd: n=5 median=0.00 min-max=0.00-0.01
# -> CPU 1 and 3 xsnp_miss: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 3 offcore_requests.demand_rfo: n=5 median=0.02 min-max=0.00-0.41
# -> CPU 1 and 3 machine_clears.memory_ordering: n=5 median=0.38 min-max=0.29-1.01
# -> CPU 1 and 3 cycles: n=5 median=329.93 min-max=298.94-448.16
# -> CPU 1 and 3 offcore_requests.demand_data_rd: n=5 median=1.01 min-max=1.01-1.18
# -> CPU 1 and 3 ocr.demand_data_rd.l3_hit.snoop_hitm: n=5 median=1.00 min-max=1.00-1.00
# -> CPU 1 and 3 l2_rqsts.all_rfo: n=5 median=0.01 min-max=0.00-0.18
# -> CPU 1 and 3 fb_hit: n=5 median=0.82 min-max=0.81-4.50
# -> CPU 1 and 2 xsnp_fwd: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 xsnp_no_fwd: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 xsnp_miss: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 offcore_requests.demand_rfo: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 machine_clears.memory_ordering: n=5 median=0.56 min-max=0.56-0.56
# -> CPU 1 and 2 cycles: n=5 median=148.02 min-max=147.56-149.74
# -> CPU 1 and 2 offcore_requests.demand_data_rd: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 ocr.demand_data_rd.l3_hit.snoop_hitm: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 l2_rqsts.all_rfo: n=5 median=0.01 min-max=0.00-0.01
# -> CPU 1 and 2 fb_hit: n=5 median=0.02 min-max=0.01-0.02
```

</details>

Với cặp 1 và 3, mỗi lượt có đúng một lần đọc gửi ra khỏi core ([`offcore_requests.demand_data_rd`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L1057) 1.01). Lần đọc đó lấy dữ liệu đã sửa từ core kia ([`ocr.demand_data_rd.l3_hit.snoop_hitm`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L980) 1.00). Lần ghi ngay sau gần như không gửi RFO (`demand_rfo` 0.02, [`l2_rqsts.all_rfo`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L166) 0.01), giống hàng "M ở B, rồi A đọc" ở mục 5.1. Một lần chạy chậm là ngoại lệ, với 0.41 RFO mỗi lượt. Các cột `xsnp_no_fwd` và `xsnp_miss` bằng 0, và mỗi lượt có 0.38 machine clear. `xsnp_fwd` chỉ ghi 0.14 mỗi lượt, vì nó đếm lần đọc đã retire. Phần lớn lần đọc trong vòng chờ retire thành fill buffer hit (`fb_hit` 0.82), tức trúng một line đang được nạp về ([`cache.json`, dòng 591](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L591)). Cột `cycles` là tổng của hai thread: 330 chu kỳ, khoảng 165 chu kỳ mỗi thread mỗi lượt. Với cặp 1 và 2, mọi bộ đếm ra khỏi core đều gần 0.

Biến thể có `_mm_pause()` trong vòng chờ, cho hai cặp đó:

<details>
<summary>Output</summary>

```bash
for i in 1 2 3 4 5; do
  cond
  for p in "1 2" "1 3"; do
    for v in "" pause; do perf stat --no-scale -x, -e cpu_core/machine_clears.memory_ordering/,cpu_core/br_misp_retired.all_branches/,cpu_core/cycles/ -- ./ping_pong $p $v 2>&1; done
  done >> pause.txt
done
# -> load 4.00 3.82 3.06 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.00 3.82 3.06 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.00 3.82 3.06 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.00 3.82 3.06 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.00 3.82 3.06 ac 1 gov powersave epp balance_performance no_turbo 0
awk -F, '/^CPU/ { split($0, w, ":"); k = w[1]; print; next }
  { e = $3; gsub(/cpu_core\/|\//, "", e); print k, e ": " $1 / 2e6 }' pause.txt | stats 2
# -> CPU 1 and 2: n=5 median=16.00 min-max=15.90-16.30
# -> CPU 1 and 2 machine_clears.memory_ordering: n=5 median=0.56 min-max=0.56-0.56
# -> CPU 1 and 2 br_misp_retired.all_branches: n=5 median=1.19 min-max=1.17-1.19
# -> CPU 1 and 2 cycles: n=5 median=147.01 min-max=146.35-148.16
# -> CPU 1 and 2 pause: n=5 median=20.10 min-max=20.10-20.80
# -> CPU 1 and 2 pause machine_clears.memory_ordering: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 2 pause br_misp_retired.all_branches: n=5 median=0.01 min-max=0.00-0.01
# -> CPU 1 and 2 pause cycles: n=5 median=198.71 min-max=197.60-200.06
# -> CPU 1 and 3: n=5 median=37.70 min-max=35.80-38.20
# -> CPU 1 and 3 machine_clears.memory_ordering: n=5 median=0.45 min-max=0.25-0.47
# -> CPU 1 and 3 br_misp_retired.all_branches: n=5 median=1.14 min-max=1.07-1.15
# -> CPU 1 and 3 cycles: n=5 median=332.60 min-max=319.17-342.37
# -> CPU 1 and 3 pause: n=5 median=36.30 min-max=36.00-36.60
# -> CPU 1 and 3 pause machine_clears.memory_ordering: n=5 median=0.00 min-max=0.00-0.00
# -> CPU 1 and 3 pause br_misp_retired.all_branches: n=5 median=0.00 min-max=0.00-0.01
# -> CPU 1 and 3 pause cycles: n=5 median=347.57 min-max=342.39-355.51
```

</details>

Với cặp 1 và 2, pause xóa cả machine clear (0.56 xuống 0.00) lẫn lần đoán nhánh sai ([`br_misp_retired.all_branches`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/pipeline.json#L156), 1.19 xuống 0.01 mỗi lượt). Dù vậy mỗi lượt tăng từ 16.0 lên 20.1 ns, và từ 147 lên 199 chu kỳ của hai thread. Với cặp 1 và 3, pause cũng xóa machine clear (0.45) và lần đoán nhánh sai (1.14), mà mỗi lượt gần như không đổi: 37.7 ns không có pause, 36.3 ns có pause.

Xung nhịp hiệu dụng là số chu kỳ của một thread chia cho thời gian đo. Hai thread cùng loại core thì chia đôi tổng chu kỳ:

<details>
<summary>Output</summary>

```bash
for i in 1 2 3 4 5; do
  cond
  for p in "1 3" "1 12" "12 13" "12 16" "20 21" "1 20"; do
    perf stat --no-scale -x, -e cpu_core/cycles/,cpu_atom/cycles/ -- ./ping_pong $p 2>&1
  done >> clock.txt
done
# -> load 4.96 3.94 3.02 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.96 3.94 3.02 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.96 3.94 3.02 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.96 3.94 3.02 ac 1 gov powersave epp balance_performance no_turbo 0
# -> load 4.89 3.94 3.03 ac 1 gov powersave epp balance_performance no_turbo 0
awk -F, '
/^CPU/ { split($0, w, ":"); k = w[1]; split(k, c, " "); ns = w[2]; print; next }
{
  p = $3 ~ /cpu_core/
  n = ((c[2] < 12) == p) + ((c[4] < 12) == p)
  if (n) {
    t = p ? "cpu_core" : "cpu_atom"
    printf "%s %s GHz: %f\n", k, t, $1 / n / (ns * 2e6)
    printf "%s %s cycles per turn: %f\n", k, t, $1 / n / 2e6
  }
}' clock.txt | stats 2
# -> CPU 1 and 3: n=5 median=35.80 min-max=33.90-37.70
# -> CPU 1 and 3 cpu_core GHz: n=5 median=4.46 min-max=4.44-4.71
# -> CPU 1 and 3 cpu_core cycles per turn: n=5 median=166.22 min-max=150.83-167.74
# -> CPU 1 and 12: n=5 median=40.40 min-max=37.40-43.60
# -> CPU 1 and 12 cpu_core GHz: n=5 median=4.82 min-max=4.58-4.90
# -> CPU 1 and 12 cpu_core cycles per turn: n=5 median=189.19 min-max=181.20-208.76
# -> CPU 1 and 12 cpu_atom GHz: n=5 median=3.20 min-max=3.12-3.34
# -> CPU 1 and 12 cpu_atom cycles per turn: n=5 median=128.90 min-max=124.16-139.48
# -> CPU 12 and 13: n=5 median=62.50 min-max=61.70-66.60
# -> CPU 12 and 13 cpu_atom GHz: n=5 median=3.55 min-max=3.23-3.63
# -> CPU 12 and 13 cpu_atom cycles per turn: n=5 median=221.66 min-max=215.35-228.44
# -> CPU 12 and 16: n=5 median=45.60 min-max=43.90-48.90
# -> CPU 12 and 16 cpu_atom GHz: n=5 median=3.46 min-max=3.05-3.57
# -> CPU 12 and 16 cpu_atom cycles per turn: n=5 median=157.18 min-max=149.07-165.20
# -> CPU 20 and 21: n=5 median=91.90 min-max=91.10-97.20
# -> CPU 20 and 21 cpu_atom GHz: n=5 median=2.49 min-max=2.46-2.50
# -> CPU 20 and 21 cpu_atom cycles per turn: n=5 median=226.91 min-max=225.79-242.42
# -> CPU 1 and 20: n=5 median=95.40 min-max=89.80-99.30
# -> CPU 1 and 20 cpu_core GHz: n=5 median=2.47 min-max=2.26-2.58
# -> CPU 1 and 20 cpu_core cycles per turn: n=5 median=221.61 min-max=216.22-256.19
# -> CPU 1 and 20 cpu_atom GHz: n=5 median=2.49 min-max=2.48-2.50
# -> CPU 1 and 20 cpu_atom cycles per turn: n=5 median=237.43 min-max=223.27-245.87
```

</details>

Số chu kỳ gồm cả lúc khởi động process, trước khi các lượt bắt đầu. Phần đó làm xung nhịp và số chu kỳ mỗi lượt cao lên tới khoảng 5% ở cặp có P-core, và dưới 2% ở cặp có LP E-core.

### 5.3. So sánh hai cách đo

Mục 5.1 và 5.2 cho hai con số cho cùng một việc: line đi từ P-core này sang P-core kia. Một lần đọc line M ở CPU 3 tốn 65.8 ns ở mục 5.1. Một lượt giữa CPU 1 và 3 chỉ tốn 36.9 ns ở mục 5.2.

Một lượt cũng chỉ gồm một lần chuyển. Bộ đếm PMU ở mục 5.2 ghi đúng một lần đọc lấy dữ liệu đã sửa từ core kia mỗi lượt, và gần như không có RFO. Vậy chênh lệch nằm ở giá của chính lần chuyển đó.

Giả thuyết đầu tiên là chuỗi 256 line của mục 5.1 làm mỗi lần đọc đắt thêm. Chạy lại chương trình ở mục 5.1 với 64, 16 và 4 line thì giá không giảm: đọc line M ở B vẫn tốn 65.8, 66.4 và 72.5 ns:

<details>
<summary>Output</summary>

```bash
# cond and summary as defined in the block above
for n in 64 16 4; do
  for i in 1 2 3 4 5; do cond; ./state_cost $n > lines$n-$i.txt; done
done
for n in 64 16 4; do summary lines$n-?.txt | grep -E '^N|^(S_in_A_and_B|M_in_B|E_in_B) '; done
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.74 2.51 2.67 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> load 2.84 2.54 2.68 ac 1 governor powersave epp balance_performance no_turbo 0
# -> N 64 runs 5 clock overhead 13.0 (12.0-13.0) ns
# -> S_in_A_and_B  load    0.9 (  0.9-  1.0) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_A_and_B  write  50.4 ( 42.9- 50.5) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> S_in_A_and_B  store   7.0 (  5.8-  7.3) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> M_in_B        load   65.8 ( 53.0- 65.8) ns  fwd 1.00 (1.00-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.01 (0.00-0.01)
# -> M_in_B        write  70.5 ( 57.6- 70.5) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> E_in_B        load   60.9 ( 57.8- 61.1) ns  fwd 1.00 (0.99-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_B        write  65.8 ( 62.5- 65.9) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> N 16 runs 5 clock overhead 12.0 (12.0-12.0) ns
# -> S_in_A_and_B  load    0.8 (  0.8-  0.9) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_A_and_B  write  50.9 ( 50.1- 51.0) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> S_in_A_and_B  store   8.8 (  8.5-  9.8) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> M_in_B        load   66.4 ( 61.8- 70.2) ns  fwd 1.00 (1.00-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_B        write  71.1 ( 66.4- 75.2) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> E_in_B        load   61.2 ( 60.4- 61.5) ns  fwd 1.00 (1.00-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.02)
# -> E_in_B        write  66.0 ( 65.3- 66.6) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.02)
# -> N 4 runs 5 clock overhead 12.0 (12.0-12.0) ns
# -> S_in_A_and_B  load    0.2 (  0.2-  0.5) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> S_in_A_and_B  write  52.8 ( 40.2- 55.5) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> S_in_A_and_B  store  16.5 ( 12.2- 17.8) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> M_in_B        load   72.5 ( 48.0- 72.8) ns  fwd 1.00 (0.99-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> M_in_B        write  77.2 ( 53.0- 77.8) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
# -> E_in_B        load   63.8 ( 43.5- 63.8) ns  fwd 0.99 (0.99-1.00)  no_fwd 0.00 (0.00-0.00)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 0.00 (0.00-0.00)
# -> E_in_B        write  68.2 ( 48.5- 68.5) ns  fwd 0.00 (0.00-0.00)  no_fwd 0.01 (0.00-0.01)  none 0.00 (0.00-0.00)  dram 0.00 (0.00-0.00)  rfo 1.00 (1.00-1.00)
```

</details>

Vậy chênh lệch không đến từ số line. Vài lần chạy cho giá thấp hơn hẳn, như 48.0 ns với 4 line, và note chưa tìm ra vì sao. Với 4 line, cả lượt đọc trúng L1 chỉ tốn vài ns, nhỏ hơn sai số của đồng hồ, nên cột đọc của hàng S ở A và B (0.2 ns) không có nghĩa.

Hai cách đo khác nhau ở một điểm đã biết. Ở mục 5.1, lần đọc sau chỉ bắt đầu khi lần trước xong, nên mỗi số là độ trễ trọn vẹn của một lần đọc. Ở mục 5.2, core chờ quay đọc liên tục, và số đo là khoảng cách giữa hai lần chuyển liền nhau. Note chưa đo phần nào của lần chuyển chồng lên nhau ở mục 5.2. Vì vậy mỗi số chỉ dùng cho câu hỏi của nó:

<div align="center">

| Câu hỏi | Số dùng | Mục |
|:---|:---|:---|
| Một lần đọc dữ liệu core khác vừa ghi phải chờ bao lâu | 61.0-65.8 ns giữa hai P-core | 5.1 |
| Hai thread tranh một line thì mỗi lần line đổi chủ tốn bao lâu | 17-98 ns tùy cặp CPU | 5.2 |

</div>

## 6. Chia sẻ giả (false sharing)

Coherence theo dõi từng cache line, không theo dõi từng biến. Hai biến khác nhau nằm chung một line thì với phần cứng chúng là một. Core ghi biến này cũng hủy bản sao của core đang dùng biến kia, dù hai core không dùng chung dữ liệu nào. Mục 5 của [atomic.md](../../../../multithread/atomic/atomic.md) đo bốn thread ghi bốn biến chung một line, và thấy chậm như ghi chung một biến. Mục này trả lời ba câu hỏi tiếp theo: hai biến phải cách nhau bao xa, khi một bên chỉ đọc thì sao, và tìm chia sẻ giả trong chương trình thật bằng cách nào.

### 6.1. Khoảng cách giữa hai biến

Chương trình dưới đây cho hai thread trên hai P-core, mỗi thread chạy `fetch_add` trên bộ đếm của riêng mình. Chỉ khoảng cách giữa hai bộ đếm thay đổi. Hàng nền là một thread cộng một mình.

Một số thư viện còn đệm rộng hơn một line. DPDK chèn thêm một line trống giữa dữ liệu của các core khác nhau, để phòng *"false sharing-like effects on systems with a next-N-lines hardware prefetcher"* ([`rte_common.h`, dòng 530-541](https://github.com/DPDK/dpdk/blob/v23.11/lib/eal/include/rte_common.h#L530-L541)). Phần thứ hai của chương trình kiểm điều này. Bộ đếm của CPU 6 nằm cách 64 hay 128 byte một line nóng. Line nóng hoặc bị hai core cùng ghi, hoặc bị một core ghi và một core đọc, để có cả RFO lẫn lần đọc trượt.

Mỗi số in ra là thời gian một thread tự đo quanh vòng lặp của nó, chia cho số lần cộng của nó. Hàng hai bộ đếm lấy trung bình của hai thread. Bộ đếm PMU đếm cả process cho hai cấu hình cách 8 và 64 byte, rồi chia cho tổng số lần cộng của hai thread:

<details>
<summary>Code</summary>

```cpp
// Threads pinned to P-cores run fetch_add 100 million times on a counter of
// their own. Every number printed is ns per add: the time a thread measures
// around its own loop divided by its 100 million adds. Rows with two counters
// print the average of the two threads.
//
// - one counter: a single thread on CPU 1, nothing else running. The cost of
//   an uncontended lock xadd.
// - two counters: threads on CPU 1 and 3, counters 8, 64 or 128 bytes apart.
//   8 bytes puts them in one cache line, 64 bytes in two neighboring lines
//   (one 128-byte aligned pair), 128 bytes two lines apart.
// - next to a contended line: CPU 1 and 3 keep running fetch_add on a hot
//   counter, while the thread on CPU 6 counts on its own counter 64 or 128
//   bytes away. Some libraries pad to 128 bytes in case a prefetcher pulls in
//   the neighboring line too.
// - next to a written and read line: CPU 1 keeps running fetch_add on the hot
//   counter and CPU 3 keeps loading it, so CPU 3 misses on most loads. The
//   thread on CPU 6 counts 64 or 128 bytes away.
//
// With an argument N, only the two counters row N bytes apart runs, so that
// perf stat counts that row alone.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread padding.cpp -o padding && ./padding

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>

constexpr long adds = 100000000;

alignas(256) static char area[512];

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static double count(int cpu, std::atomic<long>* c) {
    pin(cpu);
    auto t0 = std::chrono::steady_clock::now();
    for (long k = 0; k < adds; ++k)
        c->fetch_add(1, std::memory_order_relaxed);
    return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / adds;
}

static void one_counter() {
    auto* a = new (area) std::atomic<long>(0);
    double ns = 0;
    std::thread t([&] { ns = count(1, a); });
    t.join();
    std::printf("one counter, one thread:                     %5.1f ns per add\n", ns);
}

static void two_counters(int distance) {
    auto* a = new (area) std::atomic<long>(0);
    auto* b = new (area + distance) std::atomic<long>(0);
    double ns_a = 0;
    double ns_b = 0;
    std::thread t1([&] { ns_a = count(1, a); });
    std::thread t2([&] { ns_b = count(3, b); });
    t1.join();
    t2.join();
    std::printf("two counters %3d bytes apart:                %5.1f ns per add\n", distance, (ns_a + ns_b) / 2);
}

static void next_to_contended(int distance) {
    auto* hot = new (area) std::atomic<long>(0);
    auto* mine = new (area + distance) std::atomic<long>(0);
    std::atomic<bool> stop{false};
    auto fight = [&](int cpu) {
        pin(cpu);
        while (!stop.load(std::memory_order_relaxed))
            hot->fetch_add(1, std::memory_order_relaxed);
    };
    std::thread f1(fight, 1);
    std::thread f2(fight, 3);
    double ns = 0;
    std::thread t([&] { ns = count(6, mine); });
    t.join();
    stop = true;
    f1.join();
    f2.join();
    std::printf("counter %3d bytes from a contended line:     %5.1f ns per add\n", distance, ns);
}

static void next_to_read(int distance) {
    auto* hot = new (area) std::atomic<long>(0);
    auto* mine = new (area + distance) std::atomic<long>(0);
    std::atomic<bool> stop{false};
    std::thread w([&] {
        pin(1);
        while (!stop.load(std::memory_order_relaxed))
            hot->fetch_add(1, std::memory_order_relaxed);
    });
    std::thread r([&] {
        pin(3);
        while (!stop.load(std::memory_order_relaxed))
            hot->load(std::memory_order_relaxed);
    });
    double ns = 0;
    std::thread t([&] { ns = count(6, mine); });
    t.join();
    stop = true;
    w.join();
    r.join();
    std::printf("counter %3d bytes from a written, read line: %5.1f ns per add\n", distance, ns);
}

int main(int argc, char** argv) {
    if (argc > 1) {
        two_counters(std::atoi(argv[1]));
        return 0;
    }
    one_counter();
    two_counters(8);
    two_counters(64);
    two_counters(128);
    next_to_contended(64);
    next_to_contended(128);
    next_to_read(64);
    next_to_read(128);
}
```

</details>

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
g++ -std=c++17 -O2 -Wall -Wextra -pthread padding.cpp -o padding
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online) gov $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd, -) epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd, -) no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
for i in 1 2 3 4 5; do cond; ./padding; done > runs.txt
cat /proc/sys/kernel/perf_event_paranoid
# -> 1
for d in 8 64; do for i in 1 2 3 4 5; do cond; perf stat -x, -e cpu_core/offcore_requests.demand_rfo/,cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm/ -- ./padding $d; done; done > pmu.txt 2>&1
grep -h '^load' runs.txt pmu.txt | cut -d' ' -f5- | sort | uniq -c
# ->      15 ac 1 gov powersave epp balance_performance no_turbo 0
grep -h '^load' runs.txt pmu.txt | cut -d' ' -f2 | sort -n | sed -n '1p;$p' | paste -sd' ' -
# -> 3.32 5.16
python3 -I -c '
import sys, statistics as s
d = {}
for l in open(sys.argv[1]):
    if not l.startswith("load"):
        k, v = l.split(":")
        d.setdefault(k, []).append(float(v.split()[0]))
for k, v in d.items():
    print(f"{k}: n {len(v)}, median {s.median(v):.1f}, min {min(v):.1f}, max {max(v):.1f} ns per add")
' runs.txt
# -> one counter, one thread: n 5, median 3.9, min 3.8, max 4.1 ns per add
# -> two counters   8 bytes apart: n 5, median 26.2, min 18.5, max 27.6 ns per add
# -> two counters  64 bytes apart: n 5, median 4.0, min 3.9, max 4.1 ns per add
# -> two counters 128 bytes apart: n 5, median 4.0, min 4.0, max 4.1 ns per add
# -> counter  64 bytes from a contended line: n 5, median 4.2, min 4.1, max 4.4 ns per add
# -> counter 128 bytes from a contended line: n 5, median 4.1, min 4.0, max 4.3 ns per add
# -> counter  64 bytes from a written, read line: n 5, median 4.1, min 3.9, max 4.2 ns per add
# -> counter 128 bytes from a written, read line: n 5, median 4.1, min 3.9, max 4.3 ns per add
python3 -I -c '
import sys, statistics as s
d = {}
for l in open(sys.argv[1]):
    f = l.split(",")
    if l.startswith("two"):
        k = l.split(":")[0]
        ns = float(l.split(":")[1].split()[0])
        d.setdefault((k, "ns per add"), []).append(ns)
    elif len(f) > 2:
        d.setdefault((k, f[2] + " per add"), []).append(int(f[0]) / 2e8)
        if "offcore" in f[2]:
            d.setdefault((k, "ns per add / RFOs per add"), []).append(ns / (int(f[0]) / 2e8))
for (k, e), v in d.items():
    f = ".1f" if e.startswith("ns") else ".3g"
    print(f"{k}, {e}: n {len(v)}, median {s.median(v):{f}}, min {min(v):{f}}, max {max(v):{f}}")
' pmu.txt
# -> two counters   8 bytes apart, ns per add: n 5, median 27.5, min 18.6, max 28.0
# -> two counters   8 bytes apart, cpu_core/offcore_requests.demand_rfo/ per add: n 5, median 0.379, min 0.26, max 0.382
# -> two counters   8 bytes apart, ns per add / RFOs per add: n 5, median 72.5, min 71.6, max 73.4
# -> two counters   8 bytes apart, cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm/ per add: n 5, median 0.378, min 0.26, max 0.382
# -> two counters  64 bytes apart, ns per add: n 5, median 4.2, min 4.2, max 4.2
# -> two counters  64 bytes apart, cpu_core/offcore_requests.demand_rfo/ per add: n 5, median 6.86e-05, min 4.02e-05, max 7.26e-05
# -> two counters  64 bytes apart, ns per add / RFOs per add: n 5, median 61197.7, min 57831.3, max 104555.6
# -> two counters  64 bytes apart, cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm/ per add: n 5, median 4.87e-06, min 2.67e-06, max 7.26e-06
```

</details>

Qua năm lần chạy, median và min-max:

<div align="center">

| Bố cục | Mỗi lần cộng |
|:---|---:|
| Một bộ đếm, một thread | 3.9 ns (3.8-4.1) |
| Hai bộ đếm cách 8 byte, chung một line | 26.2 ns (18.5-27.6) |
| Hai bộ đếm cách 64 byte, hai line kề nhau | 4.0 ns (3.9-4.1) |
| Hai bộ đếm cách 128 byte | 4.0 ns (4.0-4.1) |
| Cách 64 byte một line bị hai core cùng ghi | 4.2 ns (4.1-4.4) |
| Cách 128 byte một line bị hai core cùng ghi | 4.1 ns (4.0-4.3) |
| Cách 64 byte một line bị một core ghi, một core đọc | 4.1 ns (3.9-4.2) |
| Cách 128 byte một line bị một core ghi, một core đọc | 4.1 ns (3.9-4.3) |

</div>

- **Cách 64 byte đã đủ trên máy đo.** Hai line kề nhau cho 4.0 ns, bằng cách 128 byte và gần bằng một thread cộng một mình. Kể cả khi line bên cạnh bị ghi hay bị đọc trượt liên tục, bộ đếm cách 64 byte vẫn chỉ tốn 4.1-4.2 ns, như cách 128 byte. Ở cấu hình cách 64 byte, chưa tới 1 trong 10000 lần cộng gửi RFO. Phép đo này không thấy hiệu ứng mà DPDK phòng. Dòng "ns per add / RFOs per add" của cấu hình này không có nghĩa, vì gần như không có RFO để chia.
- **Chung một line thì chậm 26.2 / 3.9 = 6.7 lần, nhưng không phải lần cộng nào cũng chuyển line.** Chỉ 0.38 lần cộng (0.26-0.38) gửi RFO. Gần như mọi RFO đó lấy line đang ở M từ core kia: [`ocr.demand_rfo.l3_hit.snoop_hitm`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L1020) cũng là 0.38. Mỗi lần giành được line, một thread cộng trung bình 1 / 0.38 = 2.6 lần. Vì vậy 26.2 ns mỗi lần cộng nhỏ hơn một lượt chuyển line ở mục 5.2 (36.9 ns).
- **Khoảng cách giữa hai lần giành line ổn định.** Chia thời gian mỗi lần cộng cho số RFO mỗi lần cộng thì được 72.5 ns (71.6-73.4) giữa hai lần một thread giành line, kể cả ở lần chạy nhanh. Số này gần bằng hai lượt ở mục 5.2 (2 × 36.9 = 73.8 ns): line sang core kia rồi về. Đây là suy luận từ độ khớp của hai số, không phải số đo trực tiếp. Lần chạy nhanh nhất dưới `perf stat` (18.6 ns) có 0.26 RFO mỗi lần cộng, tức mỗi lần giành line phục vụ 1 / 0.26 = 3.8 lần cộng.

Độ dài cache line thì khác nhau giữa các CPU. PartitionAlloc của Chromium đệm 64 byte, riêng trên Apple arm64 đệm 128 byte vì line ở đó dài 128 byte ([`partition_alloc_constants.h`, dòng 88-103](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_alloc_constants.h#L88-L103)).

### 6.2. Biến chỉ đọc nằm cạnh biến bị ghi

Chia sẻ giả không cần hai bên cùng ghi. Chương trình dưới đây cho ba thread đọc một biến cấu hình trong vòng lặp. Thread thứ tư liên tục chạy `fetch_add` trên một bộ đếm, như lock word bị ghi ở mỗi lần lock và unlock. Cột đọc là giá mỗi lần đọc của reader chậm nhất trong ba reader. Cột ghi là giá mỗi `fetch_add` của writer, và số cuối dòng là số lần `fetch_add` mà writer làm trong lúc reader chạy:

<details>
<summary>Code</summary>

```cpp
// Three threads read a setting in a loop while a fourth thread keeps running
// fetch_add on a counter, the way a lock word is written on every lock and
// unlock. When the counter sits in the same cache line as the setting, every
// fetch_add takes the line away from the readers, although they never read the
// counter, and every read takes it back. With the counter in a line of its
// own, the readers keep their shared copies and every read hits L1.
//
// Each line shows one layout: "read" is the time per read of the slowest of
// the three readers, "write" the time per fetch_add of the writer, and the
// last number how many fetch_add calls the writer made while the readers ran.
// With no argument the program runs all three layouts. An argument 0, 1 or 2
// runs only that layout, so a profiler sees one layout per process.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread shared_line.cpp -o shared_line && ./shared_line

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

constexpr long reads = 200000000;
constexpr int reader_cpus[] = {3, 6, 8};
constexpr int writer_cpu = 1;

struct alignas(64) same_line {
    std::atomic<long> setting{1};
    std::atomic<long> counter{0};
};

struct own_lines {
    alignas(64) std::atomic<long> setting{1};
    alignas(64) std::atomic<long> counter{0};
};

static same_line same;
static own_lines split;

static std::atomic<int> started;
static std::atomic<int> finished;
static std::atomic<long> sink;
static double read_ns[3];
static double write_ns;
static long writes;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static double since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
}

static void wait_for_all() {
    started.fetch_add(1);
    while (started.load() < 4) {
    }
}

static void reader(std::atomic<long>* setting, int k) {
    pin(reader_cpus[k]);
    wait_for_all();
    auto t0 = std::chrono::steady_clock::now();
    long sum = 0;
    for (long i = 0; i < reads; ++i)
        sum += setting->load(std::memory_order_relaxed);
    read_ns[k] = since(t0) / reads;
    sink.fetch_add(sum);
    finished.fetch_add(1);
}

static void writer(std::atomic<long>* counter) {
    pin(writer_cpu);
    wait_for_all();
    auto t0 = std::chrono::steady_clock::now();
    long n = 0;
    while (finished.load(std::memory_order_relaxed) < 3) {
        if (counter) {
            counter->fetch_add(1, std::memory_order_relaxed);
            ++n;
        }
    }
    if (n)
        write_ns = since(t0) / n;
    writes = n;
}

static void run(const char* name, std::atomic<long>* setting, std::atomic<long>* counter) {
    started = 0;
    finished = 0;
    std::vector<std::thread> pool;
    for (int k = 0; k < 3; ++k)
        pool.emplace_back(reader, setting, k);
    pool.emplace_back(writer, counter);
    for (auto& t : pool)
        t.join();
    double slowest = *std::max_element(read_ns, read_ns + 3);
    if (counter)
        std::printf("%-23s read %5.2f ns   write %5.2f ns   %ld fetch_add\n", name, slowest, write_ns, writes);
    else
        std::printf("%-23s read %5.2f ns\n", name, slowest);
}

int main(int argc, char** argv) {
    int only = argc > 1 ? std::atoi(argv[1]) : -1;
    if (only < 0 || only == 0)
        run("same line, no writer:", &same.setting, nullptr);
    if (only < 0 || only == 1)
        run("same line, one writer:", &same.setting, &same.counter);
    if (only < 0 || only == 2)
        run("own lines, one writer:", &split.setting, &split.counter);
}
```

</details>

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
g++ -std=c++17 -O2 -Wall -Wextra -pthread shared_line.cpp -o shared_line
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online) gov $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd,) epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd,) no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
for i in 1 2 3 4 5; do cond; ./shared_line; done | tee t.txt
python3 -I -c '
import re, statistics as st
v = {}
for line in open("t.txt"):
    m = re.match(r"(.+?): +read +(\S+) ns(?: +write +(\S+) ns)?", line)
    if m:
        v.setdefault(m[1], []).append([float(x) for x in m.groups()[1:] if x])
for name, runs in v.items():
    cols = [f"{k} {st.median(c):.2f} [{min(c):.2f}-{max(c):.2f}] ns" for k, c in zip(["read", "write"], zip(*runs))]
    print(f"{name}:".ljust(23), len(runs), "runs  ", "   ".join(cols))
'
# -> load 2.82 3.38 3.00 ac 1 gov powersave epp balance_performance no_turbo 0
# -> same line, no writer:   read  0.27 ns
# -> same line, one writer:  read  1.59 ns   write 30.72 ns   10376658 fetch_add
# -> own lines, one writer:  read  0.29 ns   write  3.84 ns   14935495 fetch_add
# -> load 2.82 3.38 3.00 ac 1 gov powersave epp balance_performance no_turbo 0
# -> same line, no writer:   read  0.23 ns
# -> same line, one writer:  read  1.58 ns   write 30.93 ns   10221193 fetch_add
# -> own lines, one writer:  read  0.28 ns   write  3.90 ns   14613974 fetch_add
# -> load 2.82 3.38 3.00 ac 1 gov powersave epp balance_performance no_turbo 0
# -> same line, no writer:   read  0.23 ns
# -> same line, one writer:  read  1.68 ns   write 29.44 ns   11383635 fetch_add
# -> own lines, one writer:  read  0.29 ns   write  3.85 ns   14983469 fetch_add
# -> load 2.82 3.38 3.00 ac 1 gov powersave epp balance_performance no_turbo 0
# -> same line, no writer:   read  0.23 ns
# -> same line, one writer:  read  1.50 ns   write 32.70 ns   9158916 fetch_add
# -> own lines, one writer:  read  0.29 ns   write  3.84 ns   14934576 fetch_add
# -> load 2.82 3.38 3.00 ac 1 gov powersave epp balance_performance no_turbo 0
# -> same line, no writer:   read  0.23 ns
# -> same line, one writer:  read  1.66 ns   write 30.21 ns   11000192 fetch_add
# -> own lines, one writer:  read  0.29 ns   write  3.85 ns   14814389 fetch_add
# -> same line, no writer:   5 runs   read 0.23 [0.23-0.27] ns
# -> same line, one writer:  5 runs   read 1.59 [1.50-1.68] ns   write 30.72 [29.44-32.70] ns
# -> own lines, one writer:  5 runs   read 0.29 [0.28-0.29] ns   write 3.85 [3.84-3.90] ns
```

</details>

Qua năm lần chạy, median và min-max:

<div align="center">

| Bố cục | Mỗi lần đọc cấu hình | Mỗi lần `fetch_add` |
|:---|---:|---:|
| Chung một line, không ai ghi | 0.23 ns (0.23-0.27) | |
| Chung một line, có thread ghi | 1.59 ns (1.50-1.68) | 30.7 ns (29.4-32.7) |
| Mỗi biến một line, có thread ghi | 0.29 ns (0.28-0.29) | 3.85 ns (3.84-3.90) |

</div>

Ba reader không hề đọc bộ đếm, nhưng mỗi lần đọc chậm 1.59 / 0.29 = 5.5 lần, và writer chậm 30.7 / 3.85 = 8.0 lần. Bảng chuyển trạng thái ở mục 4.2 giải thích cơ chế. Mỗi `fetch_add` cần line ở M, nên hủy bản S của ba reader. Lần đọc tiếp theo của mỗi reader trượt cache và kéo line về S. Lần `fetch_add` sau lại phải gửi RFO để đổi S thành M.

Bộ đếm PMU cho biết mỗi phía trả giá bao nhiêu lần. Mỗi bố cục chạy trong một process riêng. Phần cuối Output tách event giữa reader và writer bằng `perf record`: mỗi mẫu mang tên hàm (`reader`, `writer`) đang chạy lúc lấy mẫu:

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online) gov $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd,) epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd,) no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
cat /proc/sys/kernel/perf_event_paranoid
A=cpu_core/offcore_requests.demand_rfo/u,cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm/u,cpu_core/mem_load_l3_hit_retired.xsnp_fwd/u,cpu_core/mem_load_l3_hit_retired.xsnp_no_fwd/u
B=cpu_core/offcore_requests.demand_data_rd/u,cpu_core/ocr.demand_data_rd.l3_hit.snoop_hitm/u,cpu_core/machine_clears.memory_ordering/u,cpu_core/mem_load_retired.fb_hit/u
for l in 1 2; do for i in 1 2 3 4 5; do for e in $A $B; do
    cond >> cond.txt
    perf stat -x, -e $e -- ./shared_line $l
done; done; done > pmu.txt 2>&1
PA={cpu_core/offcore_requests.demand_rfo,period=10007/u,cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm,period=11/u,cpu_core/mem_load_l3_hit_retired.xsnp_fwd,period=101/u,cpu_core/mem_load_l3_hit_retired.xsnp_no_fwd,period=1009/u}
PB={cpu_core/offcore_requests.demand_data_rd,period=10007/u,cpu_core/ocr.demand_data_rd.l3_hit.snoop_hitm,period=10007/u,cpu_core/machine_clears.memory_ordering,period=10007/u,cpu_core/mem_load_retired.fb_hit,period=100003/u}
for i in 1 2 3 4 5; do
    cond >> cond.txt
    perf record -q -o attr.data -e $PA -e $PB -- ./shared_line 1 > /dev/null 2>&1
    perf script -i attr.data -F event,period,ip,sym 2> /dev/null | awk -v run=$i '{ e = $2; sub(/,period=[0-9]+/, "", e); c = $4; sub(/\(.*/, "", c); if (c != "reader" && c != "writer") c = "other"; s[e " " c] += $1 } END { for (k in s) print run, k, s[k] }'
done > attr.txt
cut -d' ' -f5- cond.txt | sort | uniq -c
cut -d' ' -f2 cond.txt | sort -n | sed -n '1p;$p' | paste -sd' '
python3 -I -c '
import statistics as st
writer_events = ("offcore_requests.demand_rfo", "ocr.demand_rfo.l3_hit.snoop_hitm", "mem_load_l3_hit_retired.xsnp_no_fwd")
v, running = {}, []
for line in open("pmu.txt"):
    if "fetch_add" in line:
        name, n = line.split(":")[0], int(line.split()[-2])
        write_ns = line.split()[-4]
    elif "cpu_core/" in line:
        f = line.split(",")
        ev = f[2].split("/")[1]
        running.append(float(f[4]))
        per = int(f[0]) / n if ev in writer_events else int(f[0]) / (3 * 200000000 / 1000)
        if ev == "offcore_requests.demand_rfo" and name.startswith("same"):
            print(f"{name}: write {write_ns} ns  {n} fetch_add  {f[0]} demand_rfo  {per:.3f} per fetch_add")
        v.setdefault((name, ev), []).append(per)
for (name, ev), x in v.items():
    unit = "per fetch_add" if ev in writer_events else "per 1000 reads"
    print(f"{name:22} {ev:42} {unit:15} {len(x)} runs  median {st.median(x):.3g}  [{min(x):.3g}-{max(x):.3g}]")
print("lowest running time share:", min(running), "%")
'
python3 -I -c '
s = {}
for line in open("attr.txt"):
    run, ev, side, n = line.split()
    s.setdefault(ev.split("/")[1], {}).setdefault(run, {})[side] = int(n)
for ev, runs in s.items():
    share = {k: [100 * r.get(k, 0) / sum(r.values()) for r in runs.values()] for k in ("writer", "reader", "other")}
    print(f"{ev:42} {len(runs)} runs  " + "  ".join(f"{k} {min(x):.1f}-{max(x):.1f} %" for k, x in share.items()))
'
# -> 1
# ->      25 ac 1 gov powersave epp balance_performance no_turbo 0
# -> 3.00 3.57
# -> same line, one writer: write 20.76 ns  18402799 fetch_add  4816887 demand_rfo  0.262 per fetch_add
# -> same line, one writer: write 20.42 ns  17500607 fetch_add  4503858 demand_rfo  0.257 per fetch_add
# -> same line, one writer: write 33.39 ns  9439851 fetch_add  4204883 demand_rfo  0.445 per fetch_add
# -> same line, one writer: write 33.54 ns  9037708 fetch_add  3926738 demand_rfo  0.434 per fetch_add
# -> same line, one writer: write 32.65 ns  9643766 fetch_add  4151876 demand_rfo  0.431 per fetch_add
# -> same line, one writer  offcore_requests.demand_rfo                per fetch_add   5 runs  median 0.431  [0.257-0.445]
# -> same line, one writer  ocr.demand_rfo.l3_hit.snoop_hitm           per fetch_add   5 runs  median 3.32e-06  [1.03e-06-7.1e-06]
# -> same line, one writer  mem_load_l3_hit_retired.xsnp_fwd           per 1000 reads  5 runs  median 0.00935  [0.0064-0.0229]
# -> same line, one writer  mem_load_l3_hit_retired.xsnp_no_fwd        per fetch_add   5 runs  median 0.0808  [0.0362-0.0893]
# -> same line, one writer  offcore_requests.demand_data_rd            per 1000 reads  5 runs  median 12.6  [11.2-12.7]
# -> same line, one writer  ocr.demand_data_rd.l3_hit.snoop_hitm       per 1000 reads  5 runs  median 7.74  [6.38-7.91]
# -> same line, one writer  machine_clears.memory_ordering             per 1000 reads  5 runs  median 12.6  [11.2-12.7]
# -> same line, one writer  mem_load_retired.fb_hit                    per 1000 reads  5 runs  median 602  [561-608]
# -> own lines, one writer  offcore_requests.demand_rfo                per fetch_add   5 runs  median 1.22e-05  [8.72e-06-1.33e-05]
# -> own lines, one writer  ocr.demand_rfo.l3_hit.snoop_hitm           per fetch_add   5 runs  median 3.44e-06  [3e-06-6.27e-06]
# -> own lines, one writer  mem_load_l3_hit_retired.xsnp_fwd           per 1000 reads  5 runs  median 0.000163  [0.000118-0.000445]
# -> own lines, one writer  mem_load_l3_hit_retired.xsnp_no_fwd        per fetch_add   5 runs  median 2.09e-06  [1.84e-06-3.17e-06]
# -> own lines, one writer  offcore_requests.demand_data_rd            per 1000 reads  5 runs  median 0.00291  [0.00242-0.00306]
# -> own lines, one writer  ocr.demand_data_rd.l3_hit.snoop_hitm       per 1000 reads  5 runs  median 0.000212  [0.000147-0.000253]
# -> own lines, one writer  machine_clears.memory_ordering             per 1000 reads  5 runs  median 6e-05  [3.67e-05-6.33e-05]
# -> own lines, one writer  mem_load_retired.fb_hit                    per 1000 reads  5 runs  median 0.0254  [0.0237-0.0271]
# -> lowest running time share: 99.0 %
# -> ocr.demand_rfo.l3_hit.snoop_hitm           4 runs  writer 0.0-0.0 %  reader 0.0-0.0 %  other 100.0-100.0 %
# -> offcore_requests.demand_data_rd            5 runs  writer 0.0-0.0 %  reader 100.0-100.0 %  other 0.0-0.0 %
# -> offcore_requests.demand_rfo                5 runs  writer 100.0-100.0 %  reader 0.0-0.0 %  other 0.0-0.0 %
# -> mem_load_l3_hit_retired.xsnp_fwd           5 runs  writer 0.0-0.0 %  reader 88.9-100.0 %  other 0.0-11.1 %
# -> mem_load_retired.fb_hit                    5 runs  writer 1.1-1.3 %  reader 98.7-98.9 %  other 0.0-0.0 %
# -> mem_load_l3_hit_retired.xsnp_no_fwd        5 runs  writer 99.1-100.0 %  reader 0.0-0.9 %  other 0.0-0.0 %
# -> machine_clears.memory_ordering             5 runs  writer 0.0-0.0 %  reader 100.0-100.0 %  other 0.0-0.0 %
# -> ocr.demand_data_rd.l3_hit.snoop_hitm       5 runs  writer 0.0-0.0 %  reader 100.0-100.0 %  other 0.0-0.0 %
```

</details>

- **Writer chỉ gửi RFO ở 0.43 lần `fetch_add` (0.26-0.45).** Mọi RFO là của writer. Các lần còn lại line vẫn ở M trong L1 của writer, vì chưa reader nào kịp đọc lại, nên giá như hàng tách line. Vì vậy writer trung bình chỉ tốn khoảng 31 ns mỗi `fetch_add`, ít hơn 50.5 ns của một lần ghi vào line S ở mục 5.1. RFO của writer không gặp line M ở core khác (`ocr.demand_rfo.l3_hit.snoop_hitm` khoảng 3e-6 mỗi lần), vì reader chỉ giữ bản S. Vài mẫu của event này đều rơi vào lúc chương trình khởi động (cột `other`), và một lần chạy không có mẫu nào, nên dòng đó ghi `4 runs`.
- **Mỗi reader chỉ lấy lại line 12.6 lần trong 1000 lần đọc**, tức một lần mỗi khoảng 79 lần đọc (`offcore_requests.demand_data_rd`). 7.74 lần trong số đó lấy dữ liệu đã sửa từ core của writer. Các lần đọc còn lại không ra khỏi core. Vì vậy mỗi lần đọc trung bình chỉ tốn 1.59 ns, dù mỗi lần lấy lại line tốn hàng chục ns.
- **Mỗi lần mất line, reader bị xóa pipeline một lần.** Số machine clear vì memory ordering của reader bằng đúng số lần nó lấy lại line, 12.6 lần trong 1000 lần đọc. Khoảng 600 trong 1000 lần đọc retire thành fill buffer hit (`fb_hit`), tức chờ một lần nạp line đang dở.
- **`xsnp_fwd` gần như không thấy các lần chuyển này.** Nó chỉ ghi 0.009 lần trong 1000 lần đọc, ít hơn khoảng 800 lần so với 7.74: lần đọc gửi yêu cầu thường không retire, như ở mục 5.2. `xsnp_no_fwd` thì gần như toàn bộ là của writer, 0.08 mỗi `fetch_add`. Note chưa giải thích được vì sao chỉ một phần RFO hiện ở bộ đếm này.
- **Writer có hai tốc độ giữa các lần chạy.** Khoảng 20.5 ns ứng với 0.26 RFO mỗi `fetch_add`, khoảng 33 ns ứng với 0.43-0.45. Note chưa tìm ra điều gì chọn tốc độ.

Dòng `lowest running time share` là phần thời gian thấp nhất mà một event được đếm, 99%, nên perf gần như không phải ước lượng bù. Tách bộ đếm ra line riêng thì cả hai phía quay về giá của chính mình, và mọi bộ đếm ở trên gần về 0.

### 6.3. Tìm chia sẻ giả

Trong chương trình lớn, chia sẻ giả chỉ hiện ra như một vòng lặp chậm bất thường, nhất là khi thêm thread. `perf c2c` (cache to cache) của Linux lấy mẫu các lần đọc và ghi bộ nhớ, gom theo cache line, rồi báo các line *"with highest contention - highest number of HITM accesses"* ([`perf-c2c.txt`, dòng 36-37](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-c2c.txt#L36)). HITM là lần đọc trúng line đang ở M trong cache của core khác, theo tên tín hiệu `HITM#` ở mục 14.2 của SDM. Trên Intel, `perf c2c record` mặc định lấy mẫu lần đọc với ngưỡng độ trễ 30 chu kỳ (`mem-loads,ldlat=30`) và lần ghi (`mem-stores`) ([dòng 149-153](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-c2c.txt#L149)). `ldlat` là *"desired latency for loads event"* ([`perf-mem.txt`, dòng 92-94](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-mem.txt#L92)).

Lab dưới đây chạy `perf c2c record` trên chương trình ở mục 6.2, năm lần với bố cục chung line (tham số 1) và năm lần với bố cục tách line (tham số 2). `--stats` đếm mẫu theo loại. `--stdio --show-all` in bảng cache line và các offset trong line. `perf mem report` sắp mẫu theo hàm (`sym`), biến (`symbol_daddr`), nơi dữ liệu đến (`mem`) và kết quả snoop (`snoop`) ([`perf-report.txt`, dòng 153-163](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-report.txt#L153)):

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg) ac $(cat /sys/class/power_supply/AC/online) gov $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd,) epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd,) no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
for l in 1 2; do for i in 1 2 3 4 5; do
    cond >> c2c_cond.txt
    perf c2c record -u -o c2c$l.$i.data -- ./shared_line $l 2> /dev/null
done; done
cut -d' ' -f5- c2c_cond.txt | sort | uniq -c
cut -d' ' -f2 c2c_cond.txt | sort -n | sed -n '1p;$p' | paste -sd' '
for f in c2c1.*.data c2c2.*.data; do
    perf c2c report -i $f --stats 2> /dev/null | awk -v f=$f -F: '{ gsub(/^ +| +$/, "", $1); v[$1] = $2 + 0 } END { print f, "records", v["Total records"], "lcl_hitm", v["Load Local HITM"], "fb_hit", v["Load Fill Buffer Hit"], "llc_hit", v["Load LLC hit"], "l1d_hit", v["Load L1D hit"], "stores", v["Store Operations"] }'
done > c2c_stats.txt
python3 -I -c '
import statistics as st
v = {}
for line in open("c2c_stats.txt"):
    w = line.split()
    for k, x in zip(w[1::2], w[2::2]):
        v.setdefault((w[0][:4], k), []).append(int(x))
for (layout, k), x in v.items():
    print(layout, f"{k:9}", len(x), "runs  median", st.median(x), " min-max", min(x), "-", max(x))
'
for l in 1 2; do
    echo "== c2c$l.1.data"
    perf c2c report -i c2c$l.1.data --stdio --show-all --no-source 2> /dev/null | grep -E '^# +(-+ Cacheline|Index)|^ +[0-9]+ +0x' | awk '/^#/ || $9 >= 100'
    perf c2c report -i c2c$l.1.data --stdio --show-all --no-source 2> /dev/null | grep -E '^# +(-+ HITM|Num)|\[\.\] (reader|writer)'
    perf mem report -i c2c$l.1.data --stdio --sort=sym,symbol_daddr,mem,snoop 2> /dev/null | grep -E "^# (Samples|Total weight)|\[\.\] (reader|writer)"
done | sed "s/ *$//"
# -> same line, one writer:  read  1.29 ns   write 29.38 ns   8771341 fetch_add
# -> same line, one writer:  read  1.44 ns   write 39.68 ns   7252534 fetch_add
# -> same line, one writer:  read  1.52 ns   write 28.13 ns   10798461 fetch_add
# -> same line, one writer:  read  1.58 ns   write 27.35 ns   11557979 fetch_add
# -> same line, one writer:  read  1.74 ns   write 27.33 ns   12709533 fetch_add
# -> own lines, one writer:  read  0.27 ns   write  4.40 ns   12138384 fetch_add
# -> own lines, one writer:  read  0.26 ns   write  4.50 ns   11338337 fetch_add
# -> own lines, one writer:  read  0.26 ns   write  4.76 ns   11027581 fetch_add
# -> own lines, one writer:  read  0.25 ns   write  4.42 ns   11255712 fetch_add
# -> own lines, one writer:  read  0.27 ns   write  5.19 ns   10556450 fetch_add
# ->      10 ac 1 gov powersave epp balance_performance no_turbo 0
# -> 3.10 3.10
# -> c2c1 records   5 runs  median 5304  min-max 4581 - 6143
# -> c2c1 lcl_hitm  5 runs  median 0  min-max 0 - 0
# -> c2c1 fb_hit    5 runs  median 3460  min-max 2775 - 3585
# -> c2c1 llc_hit   5 runs  median 317  min-max 180 - 400
# -> c2c1 l1d_hit   5 runs  median 717  min-max 524 - 834
# -> c2c1 stores    5 runs  median 1131  min-max 890 - 1327
# -> c2c2 records   5 runs  median 446  min-max 430 - 470
# -> c2c2 lcl_hitm  5 runs  median 0  min-max 0 - 2
# -> c2c2 fb_hit    5 runs  median 8  min-max 6 - 9
# -> c2c2 llc_hit   5 runs  median 1  min-max 0 - 4
# -> c2c2 l1d_hit   5 runs  median 216  min-max 211 - 230
# -> c2c2 stores    5 runs  median 219  min-max 204 - 223
# -> == c2c1.1.data
# -> #        ----------- Cacheline ----------      Tot  ------- Load Hitm -------    Total    Total    Total  --------- Stores --------  ----- Core Load Hit -----  - LLC Load Hit --  - RMT Load Hit --  --- Load Dram ----
# -> # Index             Address  Node  PA cnt     Hitm    Total  LclHitm  RmtHitm  records    Loads   Stores    L1Hit   L1Miss      N/A       FB       L1       L2    LclHit  LclHitm    RmtHit  RmtHitm       Lcl       Rmt
# ->       5      0x5709f42470c0     0    2772    0.00%        0        0        0     4286     3685      886      601        0        0     2771      598        0       316        0         0        0         0         0
# -> #        ----- HITM -----  ------- Store Refs ------  --------- Data address ---------                      ---------- cycles ----------    Total       cpu                                 Shared
# -> #   Num  RmtHitm  LclHitm   L1 Hit  L1 Miss      N/A              Offset  Node  PA cnt        Code address  rmt hitm  lcl hitm      load  records       cnt           Symbol                Object  Node
# ->            0.00%    0.00%  100.00%    0.00%    0.00%                 0x8     0       1      0x5709f4244640         0         0       122     1525         1  [.] writer(std::atomic<long>*)  shared_line   0
# -> # Samples: 3K of event 'cpu_core/mem-loads,ldlat=30/P'
# -> # Total weight : 1059211
# ->     89.20%          2755  [.] reader(std::atomic<long>*, int)  [.] same+0x0                   LFB/MAB hit                              None          -      -
# ->     10.04%           315  [.] writer(std::atomic<long>*)       [.] same+0x8                   L3 hit                                   Hit           -      -
# ->      0.29%            16  [.] writer(std::atomic<long>*)       [.] same+0x8                   LFB/MAB hit                              None          -      -
# ->      0.28%           593  [.] writer(std::atomic<long>*)       [.] same+0x8                   L1 hit                                   None          -      -
# ->      0.01%             1  [.] reader(std::atomic<long>*, int)  [.] same+0x0                   L3 hit                                   Hit           -      -
# ->      0.01%             5  [.] reader(std::atomic<long>*, int)  [.] same+0x0                   L1 hit                                   None          -      -
# ->      0.00%             1  [.] reader(std::atomic<long>*, int)  [.] started+0x0                L1 hit                                   None          -      -
# -> # Samples: 890  of event 'cpu_core/mem-stores/P'
# -> # Total weight : 6445
# ->     53.06%           285  [.] writer(std::atomic<long>*)  [.] same+0x8                                                     L3 hit                                   Hit           -      -
# ->     46.63%           601  [.] writer(std::atomic<long>*)  [.] same+0x8                                                     L1 hit                                   None          -      -
# -> == c2c2.1.data
# -> #        ----------- Cacheline ----------      Tot  ------- Load Hitm -------    Total    Total    Total  --------- Stores --------  ----- Core Load Hit -----  - LLC Load Hit --  - RMT Load Hit --  --- Load Dram ----
# -> # Index             Address  Node  PA cnt     Hitm    Total  LclHitm  RmtHitm  records    Loads   Stores    L1Hit   L1Miss      N/A       FB       L1       L2    LclHit  LclHitm    RmtHit  RmtHitm       Lcl       Rmt
# ->      13      0x630de0196080     0       1    0.00%        0        0        0      428      215      213      213        0        0        0      215        0         0        0         0        0         0         0
# -> #        ----- HITM -----  ------- Store Refs ------  --------- Data address ---------                      ---------- cycles ----------    Total       cpu                              Shared
# -> #   Num  RmtHitm  LclHitm   L1 Hit  L1 Miss      N/A              Offset  Node  PA cnt        Code address  rmt hitm  lcl hitm      load  records       cnt        Symbol                Object  Node
# ->            0.00%    0.00%  100.00%    0.00%    0.00%                 0x0     0       1      0x630de0193640         0         0         5      428         1  [.] writer(std::atomic<long>*)  shared_line   0
# -> # Samples: 225  of event 'cpu_core/mem-loads,ldlat=30/P'
# -> # Total weight : 2788
# ->     38.56%           215  [.] writer(std::atomic<long>*)       [.] split+0x40                      L1 hit                                   None          -      -
# ->      0.18%             1  [.] reader(std::atomic<long>*, int)  [.] split+0x0                       L1 hit                                   None          -      -
# -> # Samples: 221  of event 'cpu_core/mem-stores/P'
# -> # Total weight : 1105
# ->     96.38%           213  [.] writer(std::atomic<long>*)  [.] split+0x40               L1 hit                                   None          -      -
```

</details>

- **Trên máy đo, HITM bằng 0 ở cả năm lần chạy của bố cục chung line.** `--stats` ghi 0 HITM, trong khi median 3460 mẫu đọc trúng fill buffer. Bảng mặc định của `perf c2c report` chỉ liệt kê line có tỉ lệ HITM vượt ngưỡng. Muốn thấy line này phải thêm `--show-all`, tùy chọn *"Show all captured HITM lines, with no regard to HITM % 0.0005 limit"* ([dòng 109-110](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-c2c.txt#L109)).
- **Dấu hiệu nằm ở chỗ khác.** Ở lần chạy đầu, line nóng có 3685 mẫu đọc, trong đó 2771 mẫu trúng fill buffer (cột `FB`), và 886 mẫu ghi. Note không dùng các cột khác của bảng, như `PA cnt`. `perf mem report` cho biết ai chạm vào đâu. `reader` đọc `same+0x0`, tức `setting`, chiếm 89% tổng độ trễ (`weight`) của các mẫu đọc, và perf ghi các lần đọc đó là `LFB/MAB hit`. LFB là line fill buffer ([`perf_event.h`, dòng 1333](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/perf_event.h#L1333)). `writer` đọc và ghi `same+0x8`, tức `counter`, và các mẫu ghi trúng L3 kèm snoop (`Hit`) chính là các lần RFO.
- **Hai hàm chạm hai offset của cùng một line, một bên đọc, một bên ghi: đó là chia sẻ giả.** Bảng offset (Pareto) của `perf c2c` trong lần chạy này chỉ có dòng offset 0x8 của `writer`, không có dòng nào cho offset 0x0. Vì vậy cần thêm `perf mem report` để thấy reader.
- **Với bố cục tách line, reader gần như biến mất khỏi report.** Line của `counter` chỉ có mẫu của writer trúng L1, line của `setting` chỉ có một mẫu đọc trúng L1. Lần đọc trúng L1 nhanh hơn 30 chu kỳ nên không bị lấy mẫu.
- **Vì sao HITM bằng 0 thì note chưa kiểm trực tiếp.** Bộ đếm ở mục 6.2 cho một cách giải thích. Reader bị machine clear đúng một lần mỗi lần lấy lại line, nên lần đọc gửi yêu cầu thường bị hủy. Lần đọc retire sau đó trúng fill buffer, nên perf ghi nó là LFB, không phải HITM.

Dòng đầu Output là thời gian in ra trong lúc perf lấy mẫu. Writer ở bố cục tách line chậm hơn một chút lúc đó, 4.40-5.19 ns so với 3.85 ns ở mục 6.2.

> Tìm chia sẻ giả trên máy đo thì đừng chỉ nhìn cột HITM. Chạy `perf c2c record`, rồi `perf c2c report --stdio --show-all` để tìm line vừa có nhiều mẫu đọc (kể cả cột `FB`) vừa có mẫu ghi. Sau đó `perf mem report --sort=sym,symbol_daddr,mem,snoop` cho biết hàm nào chạm biến nào trong line đó.

## 7. MESI trên CPU thật

### 7.1. Store buffer và lệnh `lock`

Lệnh ghi không có `lock`, như `mov`, vào line đang ở S hay I không bắt core đứng chờ. Lần ghi nằm trong store buffer, core chạy tiếp, và RFO chạy song song (mục 2.2 của [memory-order.md](../../../../multithread/memory-order/memory-order.md)). Giá của lần đổi trạng thái chỉ hiện ra khi store buffer đầy, hoặc khi gặp lệnh phải chờ store buffer xả hết, như lệnh có `lock` (mục 3.3 của [atomic.md](../../../../multithread/atomic/atomic.md)). Vì vậy cột ghi ở mục 5.1 dùng `lock xadd`: lệnh đó chỉ xong khi core đã có line ở M.

Dòng `store` ở mục 5.1 đo đúng khác biệt này. A làm 256 lệnh ghi thường không phụ thuộc nhau vào 256 line đang ở S tại A và B, rồi một `mfence`. Mỗi lần ghi vẫn gửi một RFO (`rfo` 1.00), nhưng chỉ tốn 9.1 ns tính cả `mfence`, so với 50.5 ns của `lock xadd`. Với 4 line (Output ở mục 5.3), cả lượt bốn lần ghi tốn 4 × 16.5 = 66 ns, còn bốn lần `lock xadd` chạy lần lượt tốn 4 × 52.8 = 211 ns. Bốn RFO của lệnh ghi thường chạy chồng lên nhau. Ghi thường vào line đã ở M thì chỉ tốn 0.3 ns, không có RFO.

Store buffer cũng là lý do một core có thể thấy lần ghi của chính nó trước khi core khác thấy. MESI giữ cho các bản sao của từng line khớp nhau, còn thứ tự giữa các lần đọc ghi tới những line khác nhau là chủ đề của [memory-order.md](../../../../multithread/memory-order/memory-order.md).

### 7.2. Các biến thể

MESI để hở hai chỗ. Thứ nhất, line M muốn được chia sẻ thì bản trong bộ nhớ phải được cập nhật, vì ở S bản trong bộ nhớ hợp lệ (bước 4 ở mục 4.3). Thứ hai, line ở S tại nhiều core thì không core nào được chỉ định gửi dữ liệu cho lần đọc tiếp theo. Mỗi biến thể thêm một trạng thái để chữa một chỗ:

<div align="center">

| Trạng thái thêm | Chữa chỗ | Quy tắc, theo nguồn | Nguồn |
|:---|:---|:---|:---|
| O (Owned) | Thứ nhất | Giữ bản mới nhất trong khi core khác giữ S. Bản trong bộ nhớ có thể cũ. Chỉ một core giữ O | AMD, giao thức MOESI |
| F (Forward) | Thứ hai | Chỉ một bản F, và cache giữ F trả lời lần đọc. Bản vừa tạo thành F, bản F cũ thành S hay I | Intel, giao thức MESIF |

</div>

- **O.** AMD định nghĩa line Owned là line giữ *"the most recent, correct copy of the data"*, cho phép core khác giữ bản sao, trong khi *"the copy in main memory can be stale"* ([AMD64 APM tập 2, Rev. 3.46](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2), mục 7.3). Line O vẫn phải về bộ nhớ lúc nào đó, ví dụ CLFLUSH ghi cả line về bộ nhớ khi line *"dirty (in the modified or owned state)"* (mục 7.6.3). Mục 7.3 không nói core giữ O có trả lời lần đọc hay không.
- **F.** Bằng sáng chế US 6,922,756 của Intel định nghĩa F là trạng thái *"that designates a single copy of data from which further copies can be made"*, và line ở F *"is used to respond to request for a copy of the cache line"* ([Google Patents](https://patents.google.com/patent/US6922756B2/en)). Line F khớp với bộ nhớ, nên cache bỏ line F mà không phải ghi về.
- **AMD hiện gọi giao thức của mình là MOESDIF.** Rev. 3.46 thêm D (Dirty) và F (Forward) vào MOESI. AMD ghi F chỉ là *"performance hint"*, cho biết cache nào nên trả lời *"when there is a broad casted probe"*.

Máy đo, một socket Intel, xử lý chỗ thứ hai theo cách khác. Line S ở hai core khác do L3 trả lời mà không hỏi core nào: `none` 0.98, 14.7 ns (mục 5.1). Với chỗ thứ nhất, lần đọc line M ở core khác trên máy đo không tạo ra hai bản S, vì core đọc nhận luôn quyền ghi (mục 5.1). Cả hai biến thể không đổi quy tắc ở mục 2. Chúng chỉ đổi ai trả lời yêu cầu và khi nào phải ghi về.

## 8. Ứng dụng trong mã nguồn mở

Ba ca dưới đây lấy từ mã nguồn mở. Mỗi ca bớt số lần chuyển line theo một cách: tách dữ liệu đọc nhiều khỏi biến bị ghi, đếm riêng theo CPU, và giữ bản sao index của bên kia.

### 8.1. Cấu hình và lock của PartitionAlloc

**Bài toán.** PartitionAlloc là bộ cấp phát bộ nhớ của Chromium. Cấu hình của nó nằm trong class `PartitionRoot`, gọi tắt là root ([`partition_root.h`, dòng 196-199](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.h#L196-L199)). Struct `Settings` trong root giữ các cờ mà comment ghi là *"accessed on fast paths"*, như có dùng thread cache không (`with_thread_cache`), có cookie không (`use_cookie`). Cấu hình này hiếm khi đổi. Nó được ghi trong `Init()` ([`partition_root.cc`, dòng 998](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.cc#L998)), `EnableThreadCacheIfSupported()` ([dòng 1224](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.cc#L1224)), `SwitchToDenserBucketDistribution()` ([dòng 1966-1967](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.cc#L1966-L1967)) và vài hàm dùng cho test, còn mọi thread đọc nó liên tục.

Root còn có một lock, `lock_`. Comment cạnh nó ghi rằng lock *"Not used on the fastest path (thread cache allocations), but on the fast path of the central allocator"*. Tức là cấp phát từ thread cache, phần bộ nhớ riêng của mỗi thread, không lấy lock, còn cấp phát qua allocator trung tâm (central allocator) thì có. Nếu lock nằm chung line với cấu hình, mỗi lần lock và unlock hủy bản sao cấu hình ở mọi core, đúng kịch bản ở mục 6.2.

**Cách làm.** PartitionAlloc đặt hai thứ vào hai line khác nhau:

- `Settings` là struct `alignas(kPartitionCachelineSize)`. Comment ngay trên nó cảnh báo *"Careful! PartitionAlloc's performance is sensitive to its layout"* ([`partition_root.h`, dòng 223-227](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.h#L223-L227)).
- `lock_` cũng `alignas(kPartitionCachelineSize)`, nên không nằm chung line với `Settings` ([dòng 284-288](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.h#L284-L288)).
- `lock_` có kiểu `internal::Lock`, và `Lock` bọc một `SpinningMutex` ([`partition_lock.h`, dòng 23](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_lock.h#L23) và [dòng 137](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_lock.h#L137)). `Try()` đọc `state_` trước, chỉ khi thấy mở mới `compare_exchange_weak` ([`spinning_mutex.h`, dòng 194-214](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.h#L194-L214)). Lần đọc trước giữ line ở S, nên thread chờ không giành line của thread đang giữ lock (TTAS ở mục 6.2 của [spinlock.md](../../../../multithread/mutex/types/spinlock/spinlock.md)). `Release()` ghi bằng `exchange` ([dòng 249](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.h#L249)). Mỗi cặp lock và unlock vì vậy là hai lần ghi có `lock` lên line của `lock_`.

Kernel Linux làm điều tương tự cho biến global. `__read_mostly` đặt biến vào section `.data..read_mostly` ([`arch/x86/include/asm/cache.h`, dòng 11](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/cache.h#L11)), tách các biến hiếm khi đổi khỏi các biến hay bị ghi. Comment trong [`include/linux/cache.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/cache.h#L16) ghi rõ mục đích, *"to keep rarely changing variables out of frequently updated cachelines"*, và dặn chỉ dùng cho dữ liệu được dùng thường xuyên trên hot path.

### 8.2. Bộ đếm theo CPU của Linux

**Bài toán.** Kernel đếm số file đang mở trên toàn hệ thống, `nr_files`, để chặn khi vượt giới hạn `file-max`. Mỗi lần mở file, `alloc_empty_file()` cộng 1 ([`fs/file_table.c`, dòng 213](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L213)). Mỗi lần giải phóng file không mang cờ `FMODE_NOACCOUNT`, `file_free()` trừ 1 ([dòng 68](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L68)). Việc này xảy ra trên mọi CPU. Với một biến chung, line của biến đó phải chuyển qua lại giữa các CPU đang cộng trừ, mỗi lần chuyển tốn 17-98 ns trên máy đo tùy cặp CPU (mục 5.2).

**Cách làm.** `nr_files` là một `percpu_counter` ([dòng 45](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L45)):

- Mỗi CPU có một ô `s32` riêng trong vùng nhớ per-CPU, và cộng vào ô của mình ([`percpu_counter.h`, dòng 22](https://elixir.bootlin.com/linux/v6.8/source/include/linux/percpu_counter.h#L22)).
- Khi ô đạt `batch`, `percpu_counter_add_batch()` lấy spinlock, dồn ô cùng lần cộng đang làm vào `count` chung, rồi đưa ô về 0 ([`lib/percpu_counter.c`, dòng 87](https://elixir.bootlin.com/linux/v6.8/source/lib/percpu_counter.c#L87)). `batch` là `max(32, nr*2)` với `nr` là số CPU đang chạy ([dòng 224](https://elixir.bootlin.com/linux/v6.8/source/lib/percpu_counter.c#L224)), tức 44 trên máy 22 CPU.
- Đọc nhanh chỉ đọc `count` (`percpu_counter_read_positive()`, [header dòng 118](https://elixir.bootlin.com/linux/v6.8/source/include/linux/percpu_counter.h#L118)), nên có thể lệch tới gần số CPU nhân `batch`. Đọc chính xác, `__percpu_counter_sum()`, lấy spinlock rồi cộng mọi ô ([dòng 137](https://elixir.bootlin.com/linux/v6.8/source/lib/percpu_counter.c#L137)).
- `alloc_empty_file()` dùng cả hai. Nó so số gần đúng với `max_files` trước, và chỉ khi có vẻ đã chạm mới cộng chính xác, kèm comment *"percpu_counters are inaccurate. Do an expensive check before we go and fail."* ([dòng 194-200](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L194-L200)).

Chương trình dưới đây làm lại cách này với bốn thread trên bốn P-core, mỗi batch trong một process riêng. Số in ra là thời gian từ lúc tạo thread tới lúc cả bốn thread xong, chia cho 20 triệu lần cộng của mỗi thread. Bộ đếm PMU đếm cả process, rồi chia cho 80 triệu lần cộng của cả bốn thread. Event thứ tư, [`mem_inst_retired.lock_loads`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L417), đếm lệnh có `lock` đã retire:

<details>
<summary>Code</summary>

```cpp
// Four threads on four P-cores (CPUs 1, 3, 6, 8) each count 20 million
// events, the way Linux percpu_counter does it. Each thread adds to a slot in
// its own cache line and moves the slot into the shared total only when the
// slot reaches the batch, given on the command line. Batch 1 is one shared
// counter: every add is a fetch_add on the total's line. Batch 44 is what
// Linux picks on a 22-CPU machine, max(32, 2 * CPUs). The price is accuracy:
// the total may lag by up to threads * (batch - 1).
//
// Prints the wall time from creating the threads until all four have joined,
// that time divided by the adds of one thread (20 million), then the shared
// total, what is left in the slots, and their sum.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread batched_counter.cpp -o batched_counter
//   ./batched_counter 1 && ./batched_counter 44

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

constexpr int cpus[] = {1, 3, 6, 8};
constexpr int threads = 4;
constexpr long adds = 20000000;

struct alignas(64) slot {
    std::atomic<long> count{0};
};

alignas(64) static std::atomic<long> total{0};
static slot slots[threads];

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static void add(slot& s, long batch) {
    long c = s.count.load(std::memory_order_relaxed) + 1;
    if (c >= batch) {
        total.fetch_add(c, std::memory_order_relaxed);
        c = 0;
    }
    s.count.store(c, std::memory_order_relaxed);
}

int main(int, char** argv) {
    long batch = std::atol(argv[1]);
    std::atomic<int> started{0};
    std::vector<std::thread> pool;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&started, i, batch] {
            pin(cpus[i]);
            started.fetch_add(1);
            while (started.load() < threads) {
            }
            for (long k = 0; k < adds; ++k)
                add(slots[i], batch);
        });
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    long rest = 0;
    for (auto& s : slots)
        rest += s.count;
    std::printf("batch %2ld: %4.0f ms / %ld adds per thread = %4.1f ns per add, total %ld + slots %ld = %ld\n", batch,
                ns / 1e6, adds, ns / adds, total.load(), rest, total.load() + rest);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread batched_counter.cpp -o batched_counter
export LC_ALL=C
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg), ac $(cat /sys/class/power_supply/AC/online), governor $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u), epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u), no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
ev=cpu_core/offcore_requests.demand_rfo/,cpu_core/ocr.demand_rfo.l3_hit.snoop_hitm/,cpu_core/mem_load_l3_hit_retired.xsnp_fwd/,cpu_core/mem_inst_retired.lock_loads/
: > res.txt
for r in 1 2 3 4 5; do
  for b in 1 44; do
    cond
    perf stat --no-scale -x, -o pmu.csv -e $ev -- ./batched_counter $b | tee out.txt
    pa=$(awk -F, '/^[0-9]/ {printf "%s%.3f", n++ ? " " : "", $1 / 80e6}' pmu.csv)
    echo "  per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = $pa"
    echo "$b $(awk '{print $11}' out.txt) $pa" >> res.txt
  done
done
python3 -I -c '
import statistics as st
rows = [l.split() for l in open("res.txt")]
names = ["ns per add", "demand_rfo", "snoop_hitm", "xsnp_fwd", "lock_loads"]
for b in ("1", "44"):
    runs = [[float(x) for x in r[1:]] for r in rows if r[0] == b]
    for i, name in enumerate(names):
        v = [r[i] for r in runs]
        f = ".1f" if i == 0 else ".3f"
        print(f"batch {b:>2}, {len(v)} runs, {name}: median {st.median(v):{f}}, min {min(v):{f}}, max {max(v):{f}}")
'
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch  1: 1210 ms / 20000000 adds per thread = 60.5 ns per add, total 80000000 + slots 0 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.413 0.412 0.225 1.000
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch 44:   75 ms / 20000000 adds per thread =  3.8 ns per add, total 79999920 + slots 80 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.026 0.026 0.013 0.023
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch  1: 1266 ms / 20000000 adds per thread = 63.3 ns per add, total 80000000 + slots 0 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.416 0.416 0.222 1.000
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch 44:   73 ms / 20000000 adds per thread =  3.7 ns per add, total 79999920 + slots 80 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.024 0.024 0.015 0.023
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch  1: 1143 ms / 20000000 adds per thread = 57.2 ns per add, total 80000000 + slots 0 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.372 0.372 0.210 1.000
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch 44:   80 ms / 20000000 adds per thread =  4.0 ns per add, total 79999920 + slots 80 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.027 0.027 0.017 0.023
# -> load 5.02 3.62 2.85, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch  1: 1246 ms / 20000000 adds per thread = 62.3 ns per add, total 80000000 + slots 0 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.427 0.427 0.228 1.000
# -> load 5.26 3.70 2.87, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch 44:   71 ms / 20000000 adds per thread =  3.5 ns per add, total 79999920 + slots 80 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.024 0.024 0.014 0.023
# -> load 5.26 3.70 2.87, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch  1: 1289 ms / 20000000 adds per thread = 64.4 ns per add, total 80000000 + slots 0 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.413 0.412 0.214 1.001
# -> load 5.26 3.70 2.87, ac 1, governor powersave, epp balance_performance, no_turbo 0
# -> batch 44:   80 ms / 20000000 adds per thread =  4.0 ns per add, total 79999920 + slots 80 = 80000000
# ->   per add: demand_rfo snoop_hitm xsnp_fwd lock_loads = 0.028 0.028 0.017 0.023
# -> batch  1, 5 runs, ns per add: median 62.3, min 57.2, max 64.4
# -> batch  1, 5 runs, demand_rfo: median 0.413, min 0.372, max 0.427
# -> batch  1, 5 runs, snoop_hitm: median 0.412, min 0.372, max 0.427
# -> batch  1, 5 runs, xsnp_fwd: median 0.222, min 0.210, max 0.228
# -> batch  1, 5 runs, lock_loads: median 1.000, min 1.000, max 1.001
# -> batch 44, 5 runs, ns per add: median 3.8, min 3.5, max 4.0
# -> batch 44, 5 runs, demand_rfo: median 0.026, min 0.024, max 0.028
# -> batch 44, 5 runs, snoop_hitm: median 0.026, min 0.024, max 0.028
# -> batch 44, 5 runs, xsnp_fwd: median 0.015, min 0.013, max 0.017
# -> batch 44, 5 runs, lock_loads: median 0.023, min 0.023, max 0.023
```

</details>

Qua năm lần chạy, batch 1, tức một bộ đếm chung, tốn 62.3 ns mỗi lần cộng (57.2-64.4). Batch 44 tốn 3.8 ns (3.5-4.0), nhanh hơn 62.3 / 3.8 = 16 lần. Thời gian này đo trong lúc `perf stat` đếm.

- **Với batch 1, lần cộng nào cũng là một lệnh `lock` lên line của tổng chung** (`lock_loads` 1.000 mỗi lần cộng). Nhưng chỉ 0.41 lần cộng (0.37-0.43) gửi RFO, và RFO đó lấy line đang ở M từ core khác (`snoop_hitm` bằng `demand_rfo`). Các lần còn lại line vẫn ở M tại core vừa cộng. Mỗi lần giành được line, một thread cộng trung bình 1 / 0.41 = 2.4 lần.
- **Với batch 44, 43 trong 44 lần cộng chỉ chạm ô của chính thread đó.** `lock_loads` là 0.023 = 1 / 44, và RFO chỉ còn 0.026 mỗi lần cộng.
- **`xsnp_fwd` chỉ ghi 0.22 mỗi lần cộng với batch 1**, khoảng một nửa số RFO. Note chưa giải thích được vì sao phần đọc của lệnh `lock` chỉ đôi khi hiện ở bộ đếm này, nên không dựa vào nó.

Đổi lại, tổng chung lệch. Cuối mỗi lần chạy batch 44, tổng thiếu 80, phần còn nằm trong bốn ô.

### 8.3. Hàng đợi một producer, một consumer

> Đệm chỉ chữa chia sẻ giả. Hai thread vẫn đọc ghi chung một index thì line vẫn chuyển qua lại, và chỉ bớt số lần đọc index mới bớt được số lần chuyển.

**Bài toán.** Một thread đưa dữ liệu cho thread khác qua ring buffer, ví dụ giữa hai core xử lý gói tin trong DPDK. Producer ghi `tail`, consumer ghi `head`, và mỗi bên phải đọc index của bên kia để biết ring đầy hay rỗng. Mỗi lần đọc một index vừa bị bên kia ghi là một lần chuyển line.

**Cách làm 1: mỗi index một line.** `rte_ring` của DPDK đặt phần của producer (`prod`) và của consumer (`cons`) vào hai union `__rte_cache_aligned`. Nó còn chèn `RTE_CACHE_GUARD` trước, giữa và sau hai phần đó ([`rte_ring_core.h`, dòng 119-148](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L119-L148)). Mỗi guard mặc định là một line trống ([`rte_config.h`, dòng 31](https://github.com/DPDK/dpdk/blob/v23.11/config/rte_config.h#L31)).

**Cách làm 2: giữ bản sao index của bên kia.** `SPSCQueue` của Erik Rigtorp gọi `tail` là `writeIdx_` và `head` là `readIdx_`. Nó thêm `readIdxCache_` cho producer và `writeIdxCache_` cho consumer, mỗi biến một line ([`SPSCQueue.h`, dòng 215-221](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L215-L221)). Producer chỉ đọc `readIdx_` thật khi bản sao nói ring đầy ([dòng 95-110](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L95-L110)). Consumer chỉ đọc `writeIdx_` thật khi bản sao nói ring rỗng ([dòng 158-167](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L158-L167)). README giải thích bằng chính các trạng thái MESI: mỗi lần đọc index của bên kia đưa line đó về S, và lần ghi tiếp theo của bên kia phải giành lại quyền độc quyền ([README, dòng 139-159](https://github.com/rigtorp/SPSCQueue/blob/v1.1/README.md?plain=1#L139-L159)).

Chương trình dưới đây chuyển 100 triệu số qua ring 1024 ô theo ba cách, producer trên CPU 1, consumer trên CPU 3. Nó đếm luôn trạng thái bên trong: mỗi phần tử có bao nhiêu lần đọc index thật của bên kia, và bao nhiêu lần đọc thấy ring đầy (với producer) hay rỗng (với consumer). Bộ đếm PMU `fwd` và `rfo` đếm cả process. Phần thứ hai của Output lấy mẫu theo địa chỉ và theo thread, để tách line của index khỏi mảng `slot`:

<details>
<summary>Code</summary>

```cpp
// One producer passes 100 million ints to one consumer through a ring of 1024
// slots, in one of three ways chosen by the argument. Way 1: the two indices
// share one cache line. Way 2: each index has a line of its own, but every push
// reads the consumer's index and every pop reads the producer's index. Way 3:
// each side also keeps a private copy of the other side's index, and reads the
// shared index only when its copy says the ring is full or empty.
//
// Prints the way, the nanoseconds per item, and four counts per item: how many
// times the producer loaded head and how many of those loads found the ring
// full, then how many times the consumer loaded tail and how many of those
// found it empty. The sum checks that every item arrived.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread spsc_ring.cpp -o spsc_ring && ./spsc_ring 1

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

constexpr size_t slots = 1024;
constexpr long items = 100000000;

template <bool own_lines, bool copies>
struct ring {
    alignas(64) std::atomic<size_t> tail{0};
    alignas(own_lines ? 64 : 8) std::atomic<size_t> head{0};
    alignas(64) size_t head_copy = 0;
    alignas(64) size_t tail_copy = 0;
    alignas(64) int slot[slots];

    void push(int v, long& reads, long& waits) {
        size_t t = tail.load(std::memory_order_relaxed);
        if (copies) {
            while (t - head_copy == slots) {
                head_copy = head.load(std::memory_order_acquire);
                ++reads;
                waits += t - head_copy == slots;
            }
        } else {
            ++reads;
            while (t - head.load(std::memory_order_acquire) == slots) {
                ++reads;
                ++waits;
            }
        }
        slot[t % slots] = v;
        tail.store(t + 1, std::memory_order_release);
    }

    int pop(long& reads, long& waits) {
        size_t h = head.load(std::memory_order_relaxed);
        if (copies) {
            while (tail_copy == h) {
                tail_copy = tail.load(std::memory_order_acquire);
                ++reads;
                waits += tail_copy == h;
            }
        } else {
            ++reads;
            while (tail.load(std::memory_order_acquire) == h) {
                ++reads;
                ++waits;
            }
        }
        int v = slot[h % slots];
        head.store(h + 1, std::memory_order_release);
        return v;
    }
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <typename Ring>
static void run(int way) {
    static Ring r;
    long sum = 0, p_reads = 0, p_waits = 0, c_reads = 0, c_waits = 0;
    auto t0 = std::chrono::steady_clock::now();
    std::thread producer([&] {
        pin(1);
        long reads = 0, waits = 0;
        for (long i = 0; i < items; ++i)
            r.push(static_cast<int>(i & 1023), reads, waits);
        p_reads = reads;
        p_waits = waits;
    });
    std::thread consumer([&] {
        pin(3);
        long s = 0, reads = 0, waits = 0;
        for (long i = 0; i < items; ++i)
            s += r.pop(reads, waits);
        sum = s;
        c_reads = reads;
        c_waits = waits;
    });
    producer.join();
    consumer.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    double n = items;
    std::printf("way %d: %5.2f ns, head %.4f reads %.4f full, tail %.4f reads %.4f empty, sum %ld\n",
                way, ns / n, p_reads / n, p_waits / n, c_reads / n, c_waits / n, sum);
}

int main(int argc, char** argv) {
    int way = argc > 1 ? std::atoi(argv[1]) : 1;
    if (way == 1)
        run<ring<false, false>>(way);
    else if (way == 2)
        run<ring<true, false>>(way);
    else
        run<ring<true, true>>(way);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread spsc_ring.cpp -o spsc_ring
export LC_ALL=C
cond() { echo "load $(cut -d' ' -f1-3 /proc/loadavg), ac $(cat /sys/class/power_supply/AC/online), governor $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort -u | paste -sd/), epp $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort -u | paste -sd/), no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"; }
cat /proc/sys/kernel/perf_event_paranoid
# -> 1
for i in $(seq 12); do
  for w in 1 2 3; do
    cond >> cond.txt
    line=$(perf stat -x, -o pmu.csv -e cpu_core/mem_load_l3_hit_retired.xsnp_fwd/,cpu_core/offcore_requests.demand_rfo/ ./spsc_ring $w)
    echo "$line, $(awk -F, '/xsnp_fwd/ {f = $1} /demand_rfo/ {r = $1} END {printf "fwd %.3f rfo %.3f", f / 1e8, r / 1e8}' pmu.csv)"
  done
done > runs.txt
cut -d, -f2- cond.txt | sort -u
# ->  ac 1, governor powersave, epp balance_performance, no_turbo 0
cut -d, -f1 cond.txt | sort -k2 -n | sed -n '1p;$p'
# -> load 2.86 3.48 3.00
# -> load 3.32 3.54 3.03
cut -d, -f4 runs.txt | sort -u
# ->  sum 51149901696
grep 'way 1' runs.txt | sed 's/, sum [0-9]*//' | sort -k3 -n
# -> way 1:  6.51 ns, head 1.5558 reads 0.5558 full, tail 1.0435 reads 0.0435 empty, fwd 0.038 rfo 0.172
# -> way 1:  6.64 ns, head 1.5717 reads 0.5717 full, tail 1.0498 reads 0.0498 empty, fwd 0.040 rfo 0.178
# -> way 1:  8.23 ns, head 1.6531 reads 0.6531 full, tail 1.0446 reads 0.0446 empty, fwd 0.049 rfo 0.207
# -> way 1:  8.62 ns, head 1.1000 reads 0.1000 full, tail 1.0572 reads 0.0572 empty, fwd 0.051 rfo 0.250
# -> way 1:  9.12 ns, head 1.9435 reads 0.9435 full, tail 1.1201 reads 0.1201 empty, fwd 0.061 rfo 0.230
# -> way 1:  9.14 ns, head 1.9865 reads 0.9865 full, tail 1.1192 reads 0.1192 empty, fwd 0.064 rfo 0.234
# -> way 1:  9.17 ns, head 2.3050 reads 1.3050 full, tail 1.0463 reads 0.0463 empty, fwd 0.071 rfo 0.224
# -> way 1:  9.45 ns, head 2.1861 reads 1.1861 full, tail 1.1454 reads 0.1454 empty, fwd 0.070 rfo 0.240
# -> way 1: 10.13 ns, head 2.4251 reads 1.4251 full, tail 1.0518 reads 0.0518 empty, fwd 0.078 rfo 0.256
# -> way 1: 11.51 ns, head 1.1786 reads 0.1786 full, tail 1.1351 reads 0.1351 empty, fwd 0.063 rfo 0.342
# -> way 1: 12.40 ns, head 1.0991 reads 0.0991 full, tail 1.1366 reads 0.1366 empty, fwd 0.063 rfo 0.385
# -> way 1: 16.30 ns, head 1.0710 reads 0.0710 full, tail 1.2133 reads 0.2133 empty, fwd 0.094 rfo 0.529
python3 -I - <<'EOF'
import re, statistics as st
rows = [[float(x) for x in re.findall(r"[0-9.]+", l)] for l in open("runs.txt")]
cols = {"ns": 1, "head reads": 2, "full": 3, "tail reads": 4, "empty": 5, "fwd": 7, "rfo": 8}
def get(r, n):
    if n == "items/head read": return 1 / r[2]
    if n == "items/tail read": return 1 / r[4]
    if n == "fwd+rfo": return r[7] + r[8]
    if n == "ns/(fwd+rfo)": return r[1] / (r[7] + r[8])
    return r[cols[n]]
ways = [[r for r in rows if r[0] == w] for w in (1, 2, 3)]
print("%-15s" % "", "".join(("way %d, %d runs" % (w + 1, len(ways[w]))).ljust(21) for w in range(3)).rstrip())
for n in list(cols) + ["items/head read", "items/tail read", "fwd+rfo", "ns/(fwd+rfo)"]:
    cells = []
    for rs in ways:
        v = sorted(get(r, n) for r in rs)
        d = 0 if v[-1] >= 20 else 1 if v[-1] >= 1 else 3
        cells.append("%.*f (%.*f-%.*f)" % (d, st.median(v), d, v[0], d, v[-1]))
    print("%-15s" % n, "".join(c.ljust(21) for c in cells).rstrip())
ns = [r[1] for r in ways[0]]
for n in ("fwd+rfo", "fwd", "rfo", "head reads", "tail reads"):
    print("way 1: r(ns, %s) = %.2f" % (n, st.correlation(ns, [get(r, n) for r in ways[0]])))
EOF
# ->                 way 1, 12 runs       way 2, 12 runs       way 3, 12 runs
# -> ns              9.2 (6.5-16.3)       6.7 (6.2-7.9)        2.3 (1.9-2.7)
# -> head reads      1.6 (1.1-2.4)        2.8 (2.0-4.0)        0.026 (0.015-0.042)
# -> full            0.6 (0.1-1.4)        1.8 (1.0-3.0)        0.015 (0.009-0.032)
# -> tail reads      1.1 (1.0-1.2)        1.1 (1.1-1.3)        0.020 (0.008-0.041)
# -> empty           0.088 (0.043-0.213)  0.138 (0.102-0.303)  0.012 (0.005-0.027)
# -> fwd             0.063 (0.038-0.094)  0.064 (0.053-0.093)  0.019 (0.018-0.027)
# -> rfo             0.237 (0.172-0.529)  0.286 (0.262-0.335)  0.092 (0.086-0.107)
# -> items/head read 0.621 (0.412-0.934)  0.354 (0.252-0.494)  39 (24-65)
# -> items/tail read 0.920 (0.824-0.958)  0.879 (0.767-0.907)  49 (25-122)
# -> fwd+rfo         0.299 (0.210-0.623)  0.349 (0.315-0.428)  0.112 (0.104-0.134)
# -> ns/(fwd+rfo)    30 (26-32)           20 (18-21)           20 (18-22)
# -> way 1: r(ns, fwd+rfo) = 0.99
# -> way 1: r(ns, fwd) = 0.84
# -> way 1: r(ns, rfo) = 0.98
# -> way 1: r(ns, head reads) = -0.38
# -> way 1: r(ns, tail reads) = 0.83
for i in $(seq 5); do
  for w in 1 2 3; do
    cond >> cond2.txt
    perf record -q -o pmu-$w-$i.data -d -e cpu_core/mem_load_l3_hit_retired.xsnp_fwd,period=1009/pp,cpu_core/offcore_requests.demand_rfo,period=10007/ ./spsc_ring $w 2> /dev/null
  done
done > rec.txt
cut -d, -f2- cond2.txt | sort -u
# ->  ac 1, governor powersave, epp balance_performance, no_turbo 0
cut -d, -f1 cond2.txt | sort -k2 -n | sed -n '1p;$p'
# -> load 2.53 3.09 2.97
# -> load 2.76 3.12 2.98
python3 -I - <<'EOF'
import statistics as st, subprocess

def run(*args):
    return subprocess.run(args, capture_output=True, text=True).stdout.splitlines()

nm = run("nm", "-C", "spsc_ring")
throttles = 0
for w, kind in ((1, "false, false"), (2, "true, false"), (3, "true, true")):
    r = next(int(l.split()[0], 16) for l in nm if l.split(" ", 2)[2] == "run<ring<%s> >(int)::r" % kind)
    slot = 0xc0 if w == 1 else 0x100
    lines = [("tail+head line", 0, 64)] if w == 1 else [("tail line", 0, 64), ("head line", 64, 128)]
    lines.append(("slot", slot, slot + 4096))
    runs = []
    for i in range(1, 6):
        f = "pmu-%d-%d.data" % (w, i)
        throttles += sum(int(l.split()[2]) for l in run("perf", "report", "-i", f, "--stats") if "  THROTTLE events" in l)
        out = run("perf", "script", "-i", f, "--show-mmap-events", "-F", "pid,tid,event,addr")
        base = next(int(l.split("[")[1].split("(")[0], 16) for l in out if "@ 0 " in l and l.endswith("/spsc_ring"))
        samples = [l.split() for l in out if "PERF_RECORD" not in l]
        tids = sorted({s[0] for s in samples if s[0].split("/")[0] != s[0].split("/")[1]}, key=lambda t: int(t.split("/")[1]))
        n = dict.fromkeys(["fwd " + k for k, _, _ in lines] + ["fwd other", "rfo producer", "rfo consumer", "rfo other"], 0)
        for s in samples:
            if "xsnp_fwd" in s[1]:
                off = int(s[2], 16) - base - r
                n["fwd " + next((k for k, a, b in lines if a <= off < b), "other")] += 1009
            else:
                n[{tids[0]: "rfo producer", tids[1]: "rfo consumer"}.get(s[0], "rfo other")] += 10007
        runs.append(n)
    for ev in ("fwd", "rfo"):
        v = {k[4:]: sorted(n[k] / 1e8 for n in runs) for k in runs[0] if k.startswith(ev)}
        print("way %d, %d runs, %s per item:" % (w, len(runs), ev),
              ", ".join("%s %.4f (%.4f-%.4f)" % (k, st.median(x), x[0], x[-1]) for k, x in v.items()))
print("throttle events:", throttles)
EOF
# -> way 1, 5 runs, fwd per item: tail+head line 0.0046 (0.0008-0.0054), slot 0.0379 (0.0269-0.0551), other 0.0001 (0.0000-0.0001)
# -> way 1, 5 runs, rfo per item: producer 0.2295 (0.1595-0.3077), consumer 0.0176 (0.0122-0.0198), other 0.0000 (0.0000-0.0000)
# -> way 2, 5 runs, fwd per item: tail line 0.0112 (0.0083-0.0143), head line 0.0295 (0.0245-0.0326), slot 0.0234 (0.0217-0.0276), other 0.0001 (0.0001-0.0002)
# -> way 2, 5 runs, rfo per item: producer 0.2076 (0.2068-0.2124), consumer 0.0799 (0.0763-0.0826), other 0.0000 (0.0000-0.0000)
# -> way 3, 5 runs, fwd per item: tail line 0.0034 (0.0024-0.0037), head line 0.0086 (0.0047-0.0091), slot 0.0130 (0.0051-0.0179), other 0.0001 (0.0000-0.0001)
# -> way 3, 5 runs, rfo per item: producer 0.0941 (0.0760-0.1025), consumer 0.0092 (0.0077-0.0093), other 0.0000 (0.0000-0.0000)
# -> throttle events: 0
```

</details>

Qua mười hai lần chạy, median và min-max, mỗi số tính trên một phần tử:

<div align="center">

| Cách | Thời gian | Producer đọc `head` | Consumer đọc `tail` | `fwd` + `rfo` |
|:---|---:|---:|---:|---:|
| Hai index chung một line | 9.2 ns (6.5-16.3) | 1.6 (1.1-2.4) | 1.1 (1.0-1.2) | 0.30 (0.21-0.62) |
| Mỗi index một line | 6.7 ns (6.2-7.9) | 2.8 (2.0-4.0) | 1.1 (1.1-1.3) | 0.35 (0.32-0.43) |
| Mỗi index một line, kèm bản sao index của bên kia | 2.3 ns (1.9-2.7) | 0.026 (0.015-0.042) | 0.020 (0.008-0.041) | 0.11 (0.10-0.13) |

</div>

- **Tách index ra hai line chỉ giúp ít.** Median 6.7 ns so với 9.2 ns, và hai khoảng min-max chồng nhau. Đây không phải chia sẻ giả mà là chia sẻ thật. Mỗi push vẫn đọc `head` mà consumer vừa ghi, mỗi pop vẫn đọc `tail` mà producer vừa ghi. Producer nhanh hơn consumer, nên ring thường đầy: mỗi phần tử, producer đọc `head` 1.6-2.8 lần, trong đó 0.6-1.8 lần thấy ring đầy và phải đọc lại. Consumer hiếm khi thấy ring rỗng: 0.088-0.138 lần mỗi phần tử.
- **Bản sao riêng mới cắt được số lần đọc.** Mỗi lần đọc thật cho biết cả một loạt ô đã sẵn sàng: trung bình 39 phần tử (24-65) mỗi lần producer đọc `head`, và 49 phần tử (25-122) mỗi lần consumer đọc `tail`. Số sự kiện chuyển line giảm còn 0.11 mỗi phần tử, và thời gian giảm 6.7 / 2.3 = 2.9 lần so với cách 2.
- **Dao động của cách 1 đến từ số lần chuyển line.** Qua 12 lần chạy, thời gian bám theo `fwd` + `rfo` mỗi phần tử, với hệ số tương quan 0.99. Nó không bám theo số lần producer đọc `head` (hệ số -0.38). Lần chạy chậm là lần có nhiều sự kiện chuyển line hơn, không phải lần mỗi sự kiện đắt hơn: thời gian chia cho số sự kiện gần như không đổi, 26-32 ns. Số này không phải độ trễ một lần chuyển, vì hai thread chạy chồng lên nhau.
- **Mảng `slot` cũng phải đi từ producer sang consumer.** Mỗi line 64 byte của `slot` chứa 16 `int`, producer ghi rồi consumer đọc, nên cách nào cũng phải chuyển line của `slot`. RFO chủ yếu do producer gửi (0.094-0.23 mỗi phần tử), vì producer ghi cả `tail` lẫn `slot`. Ở cách 1, phần lớn `fwd` rơi vào `slot` (0.038 mỗi phần tử), không vào line index (0.0046). Số `fwd` trên `slot` ở cả ba cách đều dưới 1/16 = 0.0625, nên một phần line của `slot` đến bằng đường mà `fwd` không đếm. Note chưa kiểm đường đó.

Phần lấy mẫu không bị perf giảm tốc (`throttle events: 0`), nên số mẫu nhân chu kỳ lấy mẫu (`period`) ước lượng được số sự kiện. Hàng đợi có khóa nằm ở [producer-consumer.md](../../../../multithread/producer-consumer/producer-consumer.md), còn ring buffer không khóa nằm ở [ring-buffer.md mục 5](../../../../multithread/producer-consumer/ring-buffer/ring-buffer.md). Bản sao chỉ số và cách xếp các biến của ring SPSC vào cache line nằm ở [spsc.md mục 4 và 5](../../../../multithread/producer-consumer/ring-buffer/types/spsc/spsc.md).

## 9. Phạm vi áp dụng

Số trong bảng là của máy đo. CPU khác có topology khác, nên giá chuyển line cũng khác.

<div align="center">

| Tình huống | Cách làm |
|:---|:---|
| Dữ liệu chỉ đọc, được nhiều core đọc | Để yên: mọi core giữ bản S và đọc như dữ liệu riêng |
| Dữ liệu đọc nhiều nằm cạnh biến hay bị ghi | Tách ra line riêng bằng `alignas(64)`, hay `__read_mostly` trong kernel |
| Bộ đếm, thống kê bị nhiều core ghi | Mỗi core một ô, mỗi ô một line, gộp theo lô hay khi đọc |
| Hai thread trao đổi qua index chung | Mỗi index một line, mỗi bên giữ bản sao index của bên kia |
| Hai thread trao đổi hàng triệu lần mỗi giây | Ghim vào hai hyper-thread của một P-core hay hai P-core; trên máy đo, tránh cặp có LP E-core (mục 5.2) |
| Biến bắt buộc nhiều core cùng ghi, như lock | Chấp nhận giá chuyển line, 17-98 ns mỗi lượt trên máy đo (mục 5.2), và giảm số lần ghi |
| Chương trình chậm đi khi thêm thread | Tìm line bị chia sẻ bằng `perf c2c report --show-all` và `perf mem report` (mục 6.3) |

</div>

## 10. Sai lầm thường gặp

- **Nghĩ nhiều core cùng đọc một biến là có tranh chấp.** Mọi core giữ bản S và đọc trúng L1 của mình (mục 5.1).
- **Nghĩ ghi vào line không ai sửa là rẻ.** Line đang ở S tại core khác thì lần ghi phải hủy bản sao trước, tốn khoảng 50 ns (mục 5.1).
- **Nghĩ hai biến khác nhau thì không tranh nhau.** Phần cứng theo dõi cả line 64 byte (mục 6).
- **Chỉ đệm các biến bị ghi, quên biến chỉ đọc nằm cạnh chúng.** Reader chậm 5.5 lần, writer chậm 8 lần (mục 6.2).
- **Chỉ tìm HITM khi tìm chia sẻ giả.** Trên máy đo, `perf c2c` ghi 0 HITM cho chính chia sẻ giả ở mục 6.2. Dấu hiệu nằm ở các lần đọc trúng fill buffer (mục 6.3).
- **Nghĩ đệm xong là hết chậm.** Đệm chỉ chữa chia sẻ giả. Hai thread vẫn đọc ghi chung một index thì line vẫn đi qua lại (mục 8.3).
- **Nghĩ hai core dùng chung L2 thì chuyển line nhanh nhất.** Hai E-core cùng cụm chậm hơn hai E-core khác cụm (mục 5.2).
- **Đo code nhiều thread trên CPU hybrid mà không ghim thread.** Giá chuyển line đi từ 17 tới 98 ns tùy cặp CPU (mục 5.2).
- **Nghĩ phải xả cache thì thread khác mới thấy lần ghi.** Coherence tự đưa lần ghi tới mọi core. Thứ làm thread khác thấy muộn hay thấy sai thứ tự là store buffer và việc compiler, CPU đổi thứ tự (mục 7.1).

## 11. Tóm tắt nhanh (cheat sheet)

- **MESI**: M (đã ghi, bản duy nhất), E (giữ riêng, chưa ghi), S (bản đọc, có thể nhiều bản), I (không có dữ liệu).
- **Quy tắc**: một core ghi, hoặc nhiều core đọc. Muốn ghi thì phải hủy mọi bản sao khác trước.
- **E**: đọc rồi ghi dữ liệu riêng không phải báo ai. Lần ghi tốn 3.4 ns, so với 50 ns khi line đang ở S tại core khác (mục 5.1).
- **Một lần truy cập trên máy đo** (mục 5.1): L1 khoảng 1 ns, line S ở core khác do L3 trả 15 ns, line M hay E ở core khác 61-66 ns, RAM 126 ns.
- **Hai core chuyền một line trên máy đo** (mục 5.2): 17 ns mỗi lượt (hai hyper-thread), 37 ns (hai P-core), tới 98 ns (có LP E-core).
- **Đơn vị**: cache line 64 byte. Trên máy đo, đệm 64 byte là đủ, kể cả khi line bên cạnh bị ghi hay bị đọc trượt.
- **Chữa**: tách dữ liệu đọc nhiều khỏi biến bị ghi, mỗi core một ô đếm, giữ bản sao index của bên kia.
- **Tìm**: `perf c2c record`, `perf c2c report --stdio --show-all`, `perf mem report` (mục 6.3).
- **Biến thể**: MOESI thêm O (AMD, nay gọi là MOESDIF), MESIF thêm F (Intel).

## 12. Nguồn tham khảo

- M. S. Papamarcos, J. H. Patel, *A low-overhead coherence solution for multiprocessors with private cache memories*, ISCA 1984, trang 348-354. [doi.org](https://doi.org/10.1145/800015.808204)
- V. Nagarajan, D. J. Sorin, M. D. Hill, D. A. Wood, *A Primer on Memory Consistency and Cache Coherence*, bản thứ hai, Springer, 2020, chương 2 về hai quy tắc của coherence. [doi.org](https://doi.org/10.1007/978-3-031-01764-3)
- P. E. McKenney, *Memory Barriers: a Hardware View for Software Hackers*, 2010, mục 2.1-2.3 về trạng thái, thông điệp và các transition (a)-(l), Quick Quiz 1 về hai yêu cầu cùng lúc. [rdrop.com](http://www.rdrop.com/users/paulmck/scalability/paper/whymb.2010.07.23a.pdf)
- Intel, *Intel 64 and IA-32 Architectures Software Developer's Manual, Volume 3A*, 253668-093US, 2026, mục 14.2 về snooping và tín hiệu `HITM#`, mục 14.4 và bảng 14-4 về MESI. [intel.com](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
- H. H. J. Hum, J. R. Goodman (Intel), *Forward state for use in cache coherency in a multiprocessor system*, bằng sáng chế US 6,922,756 B2, 2005, trạng thái F của MESIF. [patents.google.com](https://patents.google.com/patent/US6922756B2/en)
- AMD, *AMD64 Architecture Programmer's Manual, Volume 2: System Programming*, 24593 Rev. 3.46, 2026, mục 7.3 về MOESDIF và mục 7.6.3 về CLFLUSH. [docs.amd.com](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2)
- C. Lam, *Meteor Lake's E-Cores: Crestmont Makes Incremental Progress*, Chips and Cheese, 2024, mục Core to Core Latency, đo trên Core Ultra 7 155H. [chipsandcheese.com](https://chipsandcheese.com/p/meteor-lakes-e-cores-crestmont-makes-incremental-progress)
- Linux kernel v6.8, 2024, mã nguồn. [`include/linux/cache.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/cache.h#L16) và [`arch/x86/include/asm/cache.h`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/cache.h#L11) về `__read_mostly`. [`include/linux/percpu_counter.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/percpu_counter.h#L22), [`lib/percpu_counter.c`](https://elixir.bootlin.com/linux/v6.8/source/lib/percpu_counter.c#L87) và [`fs/file_table.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L45) về `nr_files`. [`cache.json`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/cache.json), [`memory.json`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/memory.json) và [`pipeline.json`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/pmu-events/arch/x86/meteorlake/pipeline.json) về event PMU của Meteor Lake. [`perf-c2c.txt`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-c2c.txt), [`perf-mem.txt`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-mem.txt#L92), [`perf-report.txt`](https://elixir.bootlin.com/linux/v6.8/source/tools/perf/Documentation/perf-report.txt#L153) và [`include/uapi/linux/perf_event.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/perf_event.h#L1333) về `perf c2c`, `perf mem` và LFB.
- Chromium `155.0.8059.39`, 2026, PartitionAlloc. [`partition_root.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.h#L196-L288) về `PartitionRoot`, `Settings` và `lock_`. [`partition_root.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_root.cc#L998) về nơi ghi cấu hình. [`partition_lock.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_lock.h#L23-L137) về `Lock`. [`spinning_mutex.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.h#L194-L249) về `Try()` và `Release()`. [`partition_alloc_constants.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_alloc_constants.h#L88-L103) về `kPartitionCachelineSize`.
- DPDK `v23.11`, 2023, mã nguồn. [`lib/ring/rte_ring_core.h`](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L119-L148), [`lib/eal/include/rte_common.h`](https://github.com/DPDK/dpdk/blob/v23.11/lib/eal/include/rte_common.h#L530-L541) và [`config/rte_config.h`](https://github.com/DPDK/dpdk/blob/v23.11/config/rte_config.h#L31) về `rte_ring` và `RTE_CACHE_GUARD`.
- E. Rigtorp, SPSCQueue `v1.1`, 2021, mã nguồn. [`include/rigtorp/SPSCQueue.h`](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L215-L221) và [`README.md`](https://github.com/rigtorp/SPSCQueue/blob/v1.1/README.md?plain=1#L139-L159).
