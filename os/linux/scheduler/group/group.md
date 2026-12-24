# Group scheduling

> Note này đọc sau [EEVDF](../eevdf/eevdf.md) và mục 7 của [cgroup.md](../../cgroup/cgroup.md) về controller cpu. Lớp fair không chia CPU thẳng cho từng task: nó chia cho các nhóm task trước, rồi mới chia trong mỗi nhóm. Điều đáng ngạc nhiên nhất: một nhóm có `cpu.weight` 100 không mang weight 1024 trên mỗi CPU. Kernel chia weight của nhóm cho các CPU theo load của nhóm ở từng CPU. Trên kernel 6.8, phép chia này còn có thể lệch vì load cũ vẫn được tính ở CPU mà nhóm đã rời đi.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic` (bản 6.8.12 cộng bản vá Ubuntu), systemd 249, gcc 11.4. CPU là Intel Core Ultra 7 165H, 22 luồng. Các lab ghim task vào CPU 7 và CPU 8, tạo cgroup bằng `systemd-run --scope` và đọc debugfs, nên cần root. Mã nguồn trích từ kernel `v6.8`.

## 1. Ý chính cần nắm

**Group scheduling** là cách lớp fair lập lịch theo cây task group. Mỗi cgroup có controller cpu là một task group. Kernel bật cơ chế này qua `CONFIG_FAIR_GROUP_SCHED`, và Ubuntu bật sẵn.

> Mỗi task group có một runqueue riêng trên mỗi CPU, và một entity đại diện trong runqueue cha. EEVDF chọn ở từng tầng, từ gốc xuống. Vì vậy nice chỉ so các task trong cùng một nhóm. Giữa các nhóm, weight của nhóm quyết định, và weight đó được chia cho các CPU theo load.

- **Là gì**: lập lịch theo hai tầng trở lên. Tầng trên chia CPU giữa các nhóm, tầng dưới chia phần của nhóm cho các task trong nhóm.
- **Để làm gì**: chia CPU giữa service, user và container, để một nhóm không giành thêm CPU chỉ bằng cách chạy thêm process.
- **Vì sao cần hiểu**: kết quả của `nice`, `Nice=`, `CPUWeight=` và autogroup phụ thuộc vào việc task nằm ở nhóm nào. Đặt sai tầng thì cấu hình không có tác dụng, và không có lỗi nào báo ra.

## 2. Task group và runqueue lồng nhau

Một cgroup có controller cpu khi cgroup cha ghi `cpu` trong `cgroup.subtree_control`. Mỗi cgroup như vậy là một task group. Task thuộc task group của cgroup tổ tiên gần nhất có controller cpu. Cgroup gốc ứng với `root_task_group`. Trên Ubuntu, chỉ kernel thread còn nằm ở gốc.

`struct task_group` giữ hai mảng, mỗi CPU một phần tử ([`sched.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/sched.h?h=v6.8#n377) dòng 377-388):

<div align="center">

| Trường | Mỗi CPU một | Vai trò |
|:---|:---|:---|
| `cfs_rq` | Runqueue của nhóm | Chứa entity của các task và nhóm con trên CPU đó |
| `se` | Entity của nhóm | Đại diện cả nhóm trong runqueue của nhóm cha |
| `shares` | Một giá trị chung | Weight của nhóm, đặt từ `cpu.weight` |

</div>

Máy 22 CPU vì vậy có 22 runqueue và 22 entity cho mỗi nhóm. Hình dưới vẽ ba tầng runqueue trên CPU 7 và CPU 8 trong lab ở mục 4.2:

<p align="center">
  <img src="images/group_runqueues.svg" alt="Runqueue gốc chứa entity của system.slice, runqueue của system.slice chứa entity của hai scope, mỗi scope có runqueue chứa task; weight của grp-a trên mỗi CPU chỉ khoảng 512">
</p>

Khi chọn task, `pick_task_fair()` bắt đầu từ runqueue gốc. Entity được chọn là một nhóm thì kernel đi xuống runqueue của nhóm đó và chọn tiếp, cho tới khi gặp một task ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n8370) dòng 8370-8375):

```c
		se = pick_next_entity(cfs_rq);
		cfs_rq = group_cfs_rq(se);
	} while (cfs_rq);

	return task_of(se);
```

Mỗi tầng chạy EEVDF độc lập, với weight và vruntime của các entity ở tầng đó. Entity của nhóm có vruntime tăng theo thời gian CPU mà cả nhóm đã dùng trên CPU đó.

Trên Ubuntu 22.04, gốc bật controller cpu cho các con, nhưng `user.slice` thì không:

<details>
<summary>Output</summary>

```bash
cat /sys/fs/cgroup/cgroup.subtree_control /sys/fs/cgroup/user.slice/cgroup.subtree_control
# -> cpuset cpu io memory hugetlb pids rdma misc
# -> memory pids
```

</details>

Mọi process của phiên desktop, từ terminal, IDE tới trình duyệt, vì vậy nằm chung task group `user.slice`. Chúng so với nhau bằng nice. Mỗi service trong `system.slice` thì là một task group riêng.

## 3. nice chỉ so trong một nhóm

Chương trình dưới đây ghim chính nó vào một CPU, đặt nice, quay vòng trong một số giây, rồi in thời gian CPU nhận được:

<details>
<summary>Code</summary>

```cpp
// Spin on one CPU at a given nice for a number of seconds of wall time,
// then print how much CPU time this process got.
// Usage: ./spin NAME CPU NICE SECONDS
// Build: g++ -std=c++17 -O2 -Wall -o spin spin.cpp
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sched.h>
#include <sys/resource.h>

static double now(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: spin NAME CPU NICE SECONDS\n");
        return 1;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(atoi(argv[2]), &set);
    sched_setaffinity(0, sizeof set, &set);
    setpriority(PRIO_PROCESS, 0, atoi(argv[3]));
    double secs = atof(argv[4]);
    double start = now(CLOCK_MONOTONIC);
    double cpu_start = now(CLOCK_PROCESS_CPUTIME_ID);
    while (now(CLOCK_MONOTONIC) - start < secs) {
    }
    double cpu = now(CLOCK_PROCESS_CPUTIME_ID) - cpu_start;
    printf("%s: cpu %s, nice %d, %.2f s of %.0f s (%.0f%%)\n", argv[1], argv[2], getpriority(PRIO_PROCESS, 0), cpu,
           secs, 100 * cpu / secs);
    return 0;
}
```

</details>

Hai lần đo dưới đây cùng chạy một vòng nice 0 và một vòng nice 19 trên CPU 7. Lần đầu, cả hai nằm trong một scope. Lần sau, mỗi vòng nằm trong một scope riêng, hai scope cùng `cpu.weight` 100. `taskset` đặt ở ngoài `sudo` để mọi process sinh ra đã ở sẵn CPU 7 (lý do ở mục 5):

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o spin spin.cpp
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) sh -c "./spin a 7 0 4 & ./spin b 7 19 4 & wait"
# -> a: cpu 7, nice 0, 3.94 s of 4 s (98%)
# -> b: cpu 7, nice 19, 0.06 s of 4 s (2%)
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) ./spin a 7 0 4 &
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) ./spin b 7 19 4 &
wait
# -> b: cpu 7, nice 19, 2.00 s of 4 s (50%)
# -> a: cpu 7, nice 0, 2.00 s of 4 s (50%)
```

</details>

<div align="center">

| Cách đặt | Vòng nice 0 | Vòng nice 19 |
|:---|---:|---:|
| Cùng một nhóm | 98% | 2% |
| Hai nhóm cùng weight | 50% | 50% |

</div>

Trong cùng một nhóm, hai vòng chia CPU theo weight 1024 và 15 ([EEVDF](../eevdf/eevdf.md), mục 2). Khi tách ra hai nhóm, runqueue của `system.slice` trên CPU 7 chỉ thấy hai entity của hai scope. Mỗi entity có weight 1024, vì mỗi nhóm có toàn bộ load ở CPU 7. nice 19 chỉ còn đổi weight của vòng lặp trong nhóm riêng của nó, nơi nó không tranh với ai.

> `Nice=` trong một service chỉ xếp các process của chính service đó. Muốn đổi phần CPU giữa các service thì dùng `CPUWeight=`.

## 4. Weight của nhóm

### 4.1. Từ cpu.weight sang shares

`cpu.weight` của cgroup v2 nhận giá trị từ 1 tới 10000, mặc định 100. Kernel đổi nó ra `shares` theo thang của nice, với 100 ứng với 1024 ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n11295) dòng 11295-11300):

$$\mathrm{shares} = \mathrm{round}\left(\mathrm{cpu.weight} \cdot \frac{1024}{100}\right)$$

<div align="center">

| `cpu.weight` | `shares` | Tương đương |
|---:|---:|:---|
| 1 | 10 | Dưới nice 19, vốn là 15 |
| 50 | 512 | Giữa nice 3 và 4 |
| 100 | 1024 | nice 0 |
| 200 | 2048 | Giữa nice -3 và -4 |
| 10000 | 102400 | Gấp 1.15 lần nice -20 |

</div>

File `cpu.weight.nice` đặt cùng giá trị đó theo thang nice: ghi -5 thì `shares` bằng 3121, đúng weight của nice -5. Directive `CPUWeight=` của systemd ghi vào `cpu.weight`. Cgroup gốc không có hai file này.

### 4.2. Chia weight cho từng CPU

Một nhóm chạy trên nhiều CPU không mang đủ `shares` ở mỗi CPU. `calc_group_shares()` chia `shares` theo phần load của nhóm nằm ở từng CPU ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n3920) dòng 3920-3952):

```c
	tg_shares = READ_ONCE(tg->shares);

	load = max(scale_load_down(cfs_rq->load.weight), cfs_rq->avg.load_avg);

	tg_weight = atomic_long_read(&tg->load_avg);

	/* Ensure tg_weight >= load */
	tg_weight -= cfs_rq->tg_load_avg_contrib;
	tg_weight += load;

	shares = (tg_shares * load);
	if (tg_weight)
		shares /= tg_weight;
```

Viết thành công thức, với $L_{cpu}$ là load của runqueue của nhóm trên CPU đó, $L_{tg}$ là tổng load của nhóm trên mọi CPU (`tg->load_avg`), và $c_{cpu}$ là phần CPU này đã cộng vào tổng:

$$w_{cpu} = \mathrm{shares} \cdot \frac{L_{cpu}}{L_{tg} - c_{cpu} + L_{cpu}}$$

Load ở đây là trung bình PELT (Per-Entity Load Tracking) của thời gian task chạy hoặc chờ chạy, quy theo weight. Một task nice 0 luôn chạy được có load khoảng 1024. PELT sẽ có note riêng ở `os/linux/scheduler/pelt/`. Khi mọi phần đều mới, $c_{cpu} = L_{cpu}$ và công thức gọn lại thành $\mathrm{shares} \cdot L_{cpu} / L_{tg}$: mỗi CPU nhận phần weight đúng bằng phần load của nhóm ở đó.

Lab dưới đây dùng lại chương trình ở mục 3. Nhóm `grp-a` có một vòng trên CPU 7 và một vòng trên CPU 8, nhóm `grp-b` có một vòng trên CPU 7. Giữa lúc chạy, lệnh `awk` lọc từ `/sys/kernel/debug/sched/debug` bốn giá trị của runqueue mỗi nhóm trên từng CPU: load, phần đã cộng vào tổng, tổng load của nhóm và weight của entity nhóm. Weight trong debugfs được nhân 1024:

<details>
<summary>Output</summary>

```bash
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-a sh -c "./spin a7 7 0 6 & ./spin a8 8 0 6 & wait" &
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-b ./spin b7 7 0 6 &
sleep 3
sudo awk '/^cfs_rq\[[78]\]:\/system.slice\/grp-/ {q = $1} /^$/ {q = ""} q && /^  \.(load_avg|tg_load_avg_contrib|tg_load_avg|se->load\.weight) / {print q, $1, $3}' /sys/kernel/debug/sched/debug
# -> cfs_rq[7]:/system.slice/grp-a.scope .load_avg 1024
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg_contrib 1040
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg 2063
# -> cfs_rq[7]:/system.slice/grp-a.scope .se->load.weight 524544
# -> cfs_rq[7]:/system.slice/grp-b.scope .load_avg 1024
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg_contrib 1022
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg 1022
# -> cfs_rq[7]:/system.slice/grp-b.scope .se->load.weight 1048576
# -> cfs_rq[8]:/system.slice/grp-a.scope .load_avg 1024
# -> cfs_rq[8]:/system.slice/grp-a.scope .tg_load_avg_contrib 1023
# -> cfs_rq[8]:/system.slice/grp-a.scope .tg_load_avg 2063
# -> cfs_rq[8]:/system.slice/grp-a.scope .se->load.weight 520223
wait
# -> b7: cpu 7, nice 0, 3.99 s of 6 s (67%)
# -> a7: cpu 7, nice 0, 2.01 s of 6 s (33%)
# -> a8: cpu 8, nice 0, 6.00 s of 6 s (100%)
```

</details>

<div align="center">

| Runqueue | $L_{cpu}$ | $c_{cpu}$ | $L_{tg}$ | Weight tính theo công thức | Weight trong debugfs | CPU đo được |
|:---|---:|---:|---:|---:|---:|---:|
| `grp-a` trên CPU 7 | 1024 | 1040 | 2063 | 512.2 | 524544 / 1024 = 512.2 | a7 33% |
| `grp-b` trên CPU 7 | 1024 | 1022 | 1022 | 1024 | 1048576 / 1024 = 1024 | b7 67% |
| `grp-a` trên CPU 8 | 1024 | 1023 | 2063 | 508.0 | 520223 / 1024 = 508.0 | a8 100% |

</div>

Hai nhóm có cùng `cpu.weight`, nhưng trên CPU 7 thì `grp-b` thắng 2 so với 1. Load của `grp-a` chia đều cho hai CPU, nên weight của nó ở mỗi CPU chỉ còn khoảng một nửa. Tính trên cả máy, `grp-a` dùng 1.33 CPU, còn `grp-b` dùng 0.67 CPU.

> `cpu.weight` bằng nhau không có nghĩa là tổng CPU bằng nhau. Nhóm chạy trên ít CPU mạnh hơn ở mỗi CPU đó. Nhóm trải trên nhiều CPU yếu hơn ở từng CPU, nhưng được bù bằng số CPU nó chiếm.

Task nằm ở gốc thì khác. `root_task_group` không có entity, nên task của nó ngồi thẳng trong runqueue gốc, ngang hàng với entity của các nhóm con ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n9988) dòng 9988-9997). Ví dụ trong comment của kernel: 10 task nice 0 ở gốc cùng hai nhóm con weight 1024, thì mỗi nhóm con chỉ nhận $1024 / (10 \cdot 1024 + 2 \cdot 1024) = 8.33\%$.

## 5. Load cũ ở CPU khác

$L_{tg}$ là tổng của phần mỗi CPU đã cộng vào. Mỗi runqueue chỉ cập nhật phần của mình tối đa một lần mỗi 1 ms ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n4092) dòng 4092-4121). Giới hạn này có từ kernel 6.7 ([commit giới hạn tần suất](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=1528c661c24b407e92194426b0adbb43de859ce0)) để giảm tranh chấp trên biến dùng chung:

```c
	now = sched_clock_cpu(cpu_of(rq_of(cfs_rq)));
	if (now - cfs_rq->last_update_tg_load_avg < NSEC_PER_MSEC)
		return;
```

Lỗi xảy ra khi task cuối cùng rời một CPU chưa tới 1 ms sau lần cập nhật trước. Lần cập nhật đưa phần của CPU đó về 0 bị bỏ qua. Ngay sau đó runqueue trống, load của nó về 0, và kernel gỡ nó khỏi danh sách runqueue cần cập nhật định kỳ ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n9334) dòng 9334-9335). Hàm kiểm runqueue đã nguội không xét phần đã cộng vào tổng ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n4064) dòng 4064-4076). Phần đó vì vậy nằm lại trong $L_{tg}$ mãi, chừng nào CPU đó chưa có task của nhóm quay lại.

Task mới sinh rồi tự ghim sang CPU khác là đúng kịch bản này. Task được đặt lên một CPU lúc fork, có thể bị chuyển tiếp lúc `exec`, rồi bị chuyển lần nữa khi tự ghim CPU, tất cả trong vòng vài trăm micro giây. Hai lần đo dưới đây lặp lại thí nghiệm một vòng của `grp-a` với ba vòng của `grp-b` trên CPU 7. Lần đầu, launcher của `grp-b` được ghim sẵn vào CPU 7. Lần sau, launcher không bị ghim, nên ba vòng sinh ở những CPU khác rồi mới tự chuyển sang CPU 7:

<details>
<summary>Output</summary>

```bash
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-a ./spin a 7 0 6 &
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-b sh -c "./spin b1 7 0 6 & ./spin b2 7 0 6 & ./spin b3 7 0 6 & wait" &
sleep 3
sudo awk '/^cfs_rq\[[0-9]+\]:\/system.slice\/grp-/ {q = $1} /^$/ {q = ""} q && /^  \.(load_avg|tg_load_avg_contrib|tg_load_avg|se->load\.weight) / {print q, $1, $3}' /sys/kernel/debug/sched/debug
# -> cfs_rq[7]:/system.slice/grp-a.scope .load_avg 1024
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg_contrib 1019
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg 1019
# -> cfs_rq[7]:/system.slice/grp-a.scope .se->load.weight 1048576
# -> cfs_rq[7]:/system.slice/grp-b.scope .load_avg 3072
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg_contrib 3119
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg 3119
# -> cfs_rq[7]:/system.slice/grp-b.scope .se->load.weight 1048576
wait
# -> a: cpu 7, nice 0, 3.00 s of 6 s (50%)
# -> b1: cpu 7, nice 0, 1.00 s of 6 s (17%)
# -> b2: cpu 7, nice 0, 1.00 s of 6 s (17%)
# -> b3: cpu 7, nice 0, 1.01 s of 6 s (17%)
taskset -c 7 sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-a ./spin a 7 0 6 &
sudo systemd-run --scope -q --uid=$(id -u) --unit=grp-b sh -c "./spin b1 7 0 6 & ./spin b2 7 0 6 & ./spin b3 7 0 6 & wait" &
sleep 3
sudo awk '/^cfs_rq\[[0-9]+\]:\/system.slice\/grp-/ {q = $1} /^$/ {q = ""} q && /^  \.(load_avg|tg_load_avg_contrib|tg_load_avg|se->load\.weight) / {print q, $1, $3}' /sys/kernel/debug/sched/debug
# -> cfs_rq[7]:/system.slice/grp-a.scope .load_avg 1024
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg_contrib 1009
# -> cfs_rq[7]:/system.slice/grp-a.scope .tg_load_avg 1009
# -> cfs_rq[7]:/system.slice/grp-a.scope .se->load.weight 1048576
# -> cfs_rq[7]:/system.slice/grp-b.scope .load_avg 3072
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg_contrib 3072
# -> cfs_rq[7]:/system.slice/grp-b.scope .tg_load_avg 7865
# -> cfs_rq[7]:/system.slice/grp-b.scope .se->load.weight 409564
wait
# -> a: cpu 7, nice 0, 4.32 s of 6 s (72%)
# -> b1: cpu 7, nice 0, 0.56 s of 6 s (9%)
# -> b2: cpu 7, nice 0, 0.57 s of 6 s (9%)
# -> b3: cpu 7, nice 0, 0.58 s of 6 s (10%)
```

</details>

Lần đầu đúng như mong đợi: mỗi nhóm một nửa CPU, ba vòng của `grp-b` chia nhau nửa của nhóm. Lần sau, `grp-b` có $L_{tg}$ là 7865, trong khi runqueue duy nhất debugfs in ra chỉ có 3072. Phần chênh 4793 là load cũ ở các CPU nơi ba vòng lặp đã sinh ra. Weight của `grp-b` trên CPU 7 vì vậy chỉ còn $1024 \cdot 3072 / 7865 = 400$, và `grp-a` nhận $1024 / (1024 + 400) = 72\%$ CPU, đúng như số đo. Lặp lại lần đo thứ hai hai lần nữa cho $L_{tg}$ 7971 và 12288, và `grp-a` nhận 72% rồi 80%.

> debugfs chỉ in các runqueue còn trong danh sách cập nhật ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n13172) dòng 13172-13180). Runqueue mang load cũ không hiện ra. Dấu hiệu duy nhất là `tg_load_avg` lớn hơn tổng các `tg_load_avg_contrib` in được.

[Bản sửa ở upstream](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=ca125231dd29fc0678dd3622e9cdea80a51dffe4), viết năm 2025, thêm điều kiện `tg_load_avg_contrib` bằng 0 vào hàm kiểm runqueue đã nguội. Kernel 6.8 của Ubuntu chưa có bản sửa này. Khi đo `cpu.weight` trên kernel như vậy, hãy cho process sinh ra ngay trên CPU nó sẽ chạy, bằng cách đặt `taskset` ở ngoài `sudo` và `systemd-run` như mục 3.

## 6. Autogroup

Autogroup là cơ chế cũ hơn cgroup của systemd. Mỗi lần một process gọi `setsid()` để mở session mới, kernel tạo một task group cho session đó, con trực tiếp của `root_task_group` ([`autogroup.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/autogroup.c?h=v6.8#n93) dòng 93-100). Mục tiêu là để một terminal chạy `make -j64` không làm chậm các terminal khác. Sysctl `kernel.sched_autogroup_enabled` bật nó, mặc định là 1.

Autogroup chỉ áp dụng cho task mà task group theo cgroup là gốc ([`autogroup.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/autogroup.c?h=v6.8#n129) dòng 129-145):

```c
bool task_wants_autogroup(struct task_struct *p, struct task_group *tg)
{
	if (tg != &root_task_group)
		return false;
```

Systemd chuyển mọi process của user space ra khỏi cgroup gốc. Khi gốc bật controller cpu như mục 2, không process nào của user space còn ở `root_task_group`, nên autogroup không có tác dụng. File `/proc/PID/autogroup` vẫn in số autogroup như thường. Lần đo dưới đây mở hai session, một session chạy một vòng, session kia chạy ba vòng, tất cả trên CPU 7:

<details>
<summary>Output</summary>

```bash
cat /proc/sys/kernel/sched_autogroup_enabled
# -> 1
cat /sys/fs/cgroup/cgroup.subtree_control /sys/fs/cgroup/user.slice/cgroup.subtree_control
# -> cpuset cpu io memory hugetlb pids rdma misc
# -> memory pids
setsid sh -c 'cat /proc/self/autogroup; ./spin s1 7 0 4' &
setsid sh -c 'cat /proc/self/autogroup; for n in s2a s2b s2c; do ./spin $n 7 0 4 & done; wait' &
wait
# -> /autogroup-12733 nice 0
# -> /autogroup-12734 nice 0
# -> s1: cpu 7, nice 0, 1.00 s of 4 s (25%)
# -> s2a: cpu 7, nice 0, 1.00 s of 4 s (25%)
# -> s2c: cpu 7, nice 0, 1.00 s of 4 s (25%)
# -> s2b: cpu 7, nice 0, 1.01 s of 4 s (25%)
```

</details>

Hai session có hai autogroup khác nhau, nhưng bốn vòng chia đều 25% mỗi vòng. Nếu autogroup có tác dụng, vòng của session thứ nhất sẽ nhận 50%, còn mỗi vòng của session kia nhận khoảng 16.7%.

User manager của systemd cũng không có controller cpu trên Ubuntu 22.04, nên `systemd-run --user -p CPUWeight=` tạo được scope nhưng không đổi được gì:

<details>
<summary>Output</summary>

```bash
cat /sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/cgroup.controllers
# -> memory pids
```

</details>

Trên máy như vậy, cách chia CPU giữa các nhóm process của user là tạo scope dưới `system.slice` bằng root, như các lab ở trên.

## 7. Ứng dụng trong MDD

**Bài toán.** Khi quét, engine của MD Core chạy trên mọi CPU. UI và backend của MDD phải vẫn phản hồi được. Core chạy trong `ometascan.service`, engine là process con của Core nên nằm cùng nhóm. UI và backend của MDD chạy trong phiên X, nên nằm ở một cgroup khác `ometascan.service`. Cần biết phần CPU giữa hai bên do cơ chế nào quyết định.

**Cách làm.** MDD không đặt `CPUWeight=`, nên mọi nhóm đều có `cpu.weight` 100. Cơ chế chia CPU giữa Core và UI phụ thuộc vào việc chúng có nằm cùng một task group hay không. Trên thiết bị, ba lệnh sau cho biết điều đó:

```bash
cat /sys/fs/cgroup/system.slice/cgroup.subtree_control   # "cpu" here means each service is its own CPU group
cat /proc/$(pidof -s ometascan)/cgroup                    # the group of MD Core and its engines
cat /proc/$(pidof -s mdd)/cgroup                          # the group of the MDD process
```

Nếu Core và UI ở hai task group khác nhau, phần CPU giữa chúng do weight của hai nhóm trên từng CPU quyết định, và `Nice=-3` chỉ xếp Core với engine. Khi quét, nhóm của Core yếu đi ở từng CPU, đúng như lab ở mục 4.2. Giả sử máy có 8 CPU và engine chạy kín cả 8. Load của `ometascan.service` trải đều, nên weight của nó trên mỗi CPU chỉ còn $1024 \cdot 1024 / 8192 = 128$. Thread UI vừa thức dậy làm runqueue của nhóm UI có weight 1024 trên CPU đó, và nhóm UI ít load ở CPU khác. Vì vậy nhóm UI mang gần đủ 1024, và thread UI nhận tới khoảng $1024 / (1024 + 128) \approx 89\%$ CPU đó khi cần. Nếu nhóm UI có load đều trên hai CPU, weight ở mỗi CPU còn 512, vẫn gấp 4 lần nhóm Core.

Nếu Core và UI cùng một task group, nice quyết định như mục 12 của [EEVDF](../eevdf/eevdf.md): Core nice -3 có weight 1991, gấp khoảng 2 lần UI nice 0.

## 8. Sai lầm thường gặp

- **"`Nice=-3` cho service là ưu tiên hơn mọi service khác."** nice chỉ so các task trong cùng task group. Giữa các service, `CPUWeight=` mới có tác dụng (mục 3).
- **"`cpu.weight` 100 nghĩa là weight 1024 trên mỗi CPU."** Kernel chia weight của nhóm cho các CPU theo load. Nhóm trải trên hai CPU chỉ còn khoảng 512 ở mỗi CPU (mục 4.2).
- **"Hai nhóm cùng `cpu.weight` thì dùng tổng CPU bằng nhau."** Chỉ đúng khi hai nhóm chạy trên cùng các CPU. Trong lab ở mục 4.2, `grp-a` dùng 1.33 CPU còn `grp-b` dùng 0.67 CPU.
- **"Tỉ lệ CPU giữa các nhóm luôn khớp `cpu.weight`."** Trên kernel 6.8, load cũ ở CPU khác làm nhóm yếu đi kéo dài, ví dụ 72% so với 28% thay vì 50/50 (mục 5).
- **"debugfs in đủ mọi runqueue của nhóm."** Nó chỉ in runqueue còn trong danh sách cập nhật. Runqueue mang load cũ không hiện ra (mục 5).
- **"Autogroup giúp terminal chạy nặng không làm chậm desktop."** Trên systemd có controller cpu ở gốc, autogroup không có tác dụng dù `/proc/PID/autogroup` vẫn in số (mục 6).
- **"`systemd-run --user -p CPUWeight=` chia CPU giữa các app của user."** User manager của Ubuntu 22.04 không có controller cpu, nên giá trị đó bị bỏ qua mà không báo lỗi (mục 6).

## 9. Tóm tắt nhanh (cheat sheet)

- **Task group**: mỗi cgroup có controller cpu. Task thuộc nhóm của cgroup tổ tiên gần nhất có controller cpu.
- **Cấu trúc**: mỗi nhóm có một runqueue và một entity trên mỗi CPU. Kernel chọn từ gốc xuống, mỗi tầng chạy EEVDF riêng.
- **nice**: chỉ so trong cùng nhóm. Giữa các nhóm dùng `cpu.weight` hay `CPUWeight=`.
- **shares**: bằng `cpu.weight` nhân 1024/100. `cpu.weight.nice` đặt theo thang nice.
- **Weight trên một CPU**: $\mathrm{shares} \cdot L_{cpu} / L_{tg}$, tức nhóm trải trên N CPU đều nhau chỉ còn khoảng shares/N ở mỗi CPU.
- **Load cũ**: kernel 6.7 tới trước bản sửa năm 2025 có thể giữ load của CPU mà nhóm đã rời đi. Dấu hiệu là `tg_load_avg` lớn hơn tổng `tg_load_avg_contrib` in được. Khi đo, cho process sinh ngay trên CPU nó sẽ chạy.
- **Autogroup**: chỉ có tác dụng với task ở `root_task_group`. Trên systemd có controller cpu ở gốc thì vô tác dụng.
- **Kiểm tra**: `cgroup.subtree_control` của cgroup cha, `/proc/PID/cgroup`, và `/sys/kernel/debug/sched/debug` bằng root.

## 10. Nguồn tham khảo

- Linux kernel - [*Control Group v2*](https://docs.kernel.org/admin-guide/cgroup-v2.html) - controller cpu, `cpu.weight`, `cpu.weight.nice`, quy ước weight từ 1 tới 10000.
- Linux kernel - [*CFS Scheduler*](https://docs.kernel.org/scheduler/sched-design-CFS.html) - mục group scheduler extensions, mô tả `CONFIG_FAIR_GROUP_SCHED`.
- Linux kernel `v6.8` - [`kernel/sched/fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n3920) - `calc_group_shares()`, `update_tg_load_avg()`, `__update_blocked_fair()`.
- Linux kernel `v6.8` - [`kernel/sched/autogroup.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/autogroup.c?h=v6.8) - tạo autogroup và điều kiện áp dụng.
- Aaron Lu - commit [1528c661c24b](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=1528c661c24b407e92194426b0adbb43de859ce0) *sched/fair: Ratelimit update to tg->load_avg* (6.7) - giới hạn cập nhật 1 lần mỗi ms.
- xupengbo - commit [ca125231dd29](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=ca125231dd29fc0678dd3622e9cdea80a51dffe4) *sched/fair: Fix unfairness caused by stalled tg_load_avg_contrib when the last task migrates out* (2025) - bản sửa lỗi load cũ.
- Linux man-pages - [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html) - mục autogroup và quan hệ với cgroup.
- systemd - [`systemd.resource-control(5)`](https://www.freedesktop.org/software/systemd/man/latest/systemd.resource-control.html) - `CPUWeight=` và các directive tài nguyên khác.
