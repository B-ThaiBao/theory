# Linux scheduler

> Note này đọc sau [process.md](../../../multithread/process/process.md) và [thread.md](../../../multithread/thread/thread.md): scheduler quyết định thread nào được chạy trên CPU nào, vào lúc nào. Điều đáng ngạc nhiên nhất: từ Linux 6.6, lớp fair không còn là CFS mà là EEVDF. Thêm nữa, `nice` chỉ so các task trong cùng một nhóm CPU, nên một service đặt `Nice=-3` chưa chắc thắng được một process nice 0 nằm ở cgroup khác.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic` (bản 6.8.12 cộng bản vá Ubuntu), `CONFIG_HZ=1000`, chế độ preemption voluntary, gcc 11.4. CPU là Intel Core Ultra 7 165H, 22 luồng, gồm P-core và E-core. Mã nguồn trích từ kernel `v6.8`. Code MDD được chép nguyên file vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

**Scheduler** là phần kernel chọn task nào chạy trên mỗi CPU ở mỗi thời điểm. Task là đơn vị được lập lịch: mỗi thread của user space là một task.

> Mỗi CPU có một runqueue riêng. Khi cần chọn task kế tiếp, kernel hỏi năm lớp lập lịch theo thứ tự cố định: stop, deadline, realtime, fair, idle. Gần như mọi process thường nằm trong lớp fair, nơi thuật toán EEVDF chia CPU theo weight suy ra từ `nice`.

- **Là gì**: bộ quy tắc trong kernel quyết định task nào được CPU, trong bao lâu, và khi nào bị lấy lại.
- **Để làm gì**: chia CPU công bằng giữa các task thường, giữ độ trễ thấp cho task vừa thức dậy, và bảo đảm thời hạn cho task real-time.
- **Vì sao cần hiểu**: `nice`, `chrt`, `CPUWeight=` và cách chạy engine trên MDD đều là cách điều khiển scheduler. Dùng sai thì service vẫn chậm, và không có lỗi nào báo ra.

## 2. Bài toán chia CPU

Một máy thường có hàng trăm thread đang sống nhưng chỉ vài chục CPU. Phần lớn thread đang ngủ chờ I/O, chỉ một số ít muốn chạy cùng lúc. Scheduler phải cân năm mục tiêu kéo nhau:

<div align="center">

| Mục tiêu | Nghĩa | Cơ chế lo việc đó |
|:---|:---|:---|
| Công bằng | Task cùng mức ưu tiên được phần CPU như nhau | Lớp fair, EEVDF |
| Độ trễ thấp | Task vừa thức dậy được chạy sớm | Wakeup preemption, lag của EEVDF |
| Thông lượng | Ít chuyển task, cache còn nóng | Time slice vài ms, ghim task vào CPU |
| Ưu tiên | Việc quan trọng chạy trước | `nice`, `SCHED_FIFO`, `SCHED_RR` |
| Bảo đảm thời hạn | Việc định kỳ xong trước deadline | `SCHED_DEADLINE` |

</div>

Không mục tiêu nào thắng tuyệt đối. Slice ngắn thì độ trễ thấp nhưng chuyển task nhiều. Ưu tiên cứng cho real-time thì task thường có thể đói CPU. Vì vậy Linux chia task thành các lớp, mỗi lớp một luật riêng (mục 4).

## 3. Runqueue và trạng thái task

Mỗi CPU có một runqueue (`struct rq`) chứa các task đang chờ chạy trên CPU đó. Task chỉ nằm trong runqueue khi nó chạy được:

<div align="center">

| Trạng thái trong `ps` | Nghĩa | Nằm trong runqueue |
|:---|:---|:---:|
| `R` | Đang chạy, hoặc sẵn sàng chạy và đang chờ tới lượt | Có |
| `S` | Ngủ, có thể bị signal đánh thức (chờ socket, timer, futex) | Không |
| `D` | Ngủ không ngắt được, thường là chờ I/O đĩa | Không |
| `T`, `Z` | Bị dừng, hoặc đã chết nhưng chưa được `wait` | Không |

</div>

Cột `R` gộp cả task đang chạy và task đang chờ CPU. Task ngủ không tốn gì của scheduler. Vì vậy một máy có hàng trăm thread vẫn nhàn: thứ đáng đếm là số task `R` trên mỗi CPU. Cân tải giữa các runqueue (load balancing) là một cơ chế riêng, sẽ viết ở `os/linux/scheduler/smp/`.

## 4. Lớp lập lịch và policy

Mỗi lần cần chọn task, `pick_next_task()` hỏi các lớp theo thứ tự từ trên xuống. Lớp đầu tiên có task chạy được sẽ thắng:

<p align="center">
  <img src="images/sched_classes.svg" alt="Năm lớp lập lịch stop, deadline, realtime, fair, idle theo thứ tự ưu tiên, kèm policy của từng lớp">
</p>

Thứ tự này cố định lúc build. Mỗi lớp nằm trong một section ELF riêng, và linker xếp các section theo đúng thứ tự ưu tiên. So sánh hai lớp chỉ là so sánh hai địa chỉ ([`sched.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/sched.h?h=v6.8#n2354) dòng 2354-2360):

```c
#define for_each_class(class) \
	for_class_range(class, __sched_class_highest, __sched_class_lowest)

#define sched_class_above(_a, _b)	((_a) < (_b))
```

Khi mọi task chạy được trên CPU đều thuộc lớp fair, kernel đi đường tắt: gọi thẳng `pick_next_task_fair()` mà không hỏi các lớp trên. Đó là trường hợp phổ biến nhất trên máy desktop và server.

User chọn lớp qua policy:

<div align="center">

| Policy | Lớp | Luật | Dùng khi | Note riêng |
|:---|:---|:---|:---|:---|
| `SCHED_OTHER` | fair | Chia CPU theo weight từ `nice` | Mọi process thường | [EEVDF](eevdf/eevdf.md) |
| `SCHED_BATCH` | fair | Như OTHER, nhưng không giành CPU khi vừa thức dậy | Việc chạy lâu, không cần phản hồi nhanh | [EEVDF](eevdf/eevdf.md) |
| `SCHED_IDLE` | fair | Weight 3, gần như chỉ chạy khi CPU rảnh | Việc nền thấp nhất | [EEVDF](eevdf/eevdf.md) |
| `SCHED_FIFO` | realtime | Ưu tiên 1 tới 99, chạy tới khi tự nhường | Việc cần phản hồi tức thì | [real-time](rt/rt.md) |
| `SCHED_RR` | realtime | Như FIFO, cộng slice 100 ms giữa các task cùng mức | Nhiều task real-time cùng mức | [real-time](rt/rt.md) |
| `SCHED_DEADLINE` | deadline | Runtime, deadline, period; deadline sớm nhất chạy trước | Việc định kỳ có thời hạn | [deadline](deadline/deadline.md) |

</div>

Ba điều hay bị nhầm:

- **`SCHED_IDLE` không nằm trong lớp idle.** Nó là task lớp fair với weight 3. Lớp idle chỉ chứa một task idle riêng của mỗi CPU.
- **Lớp stop trông như FIFO 99 từ user space.** Các thread `migration/N` thật ra thuộc lớp stop, nhưng `ps` và `chrt` in chúng là `SCHED_FIFO` ưu tiên 99.
- **Nhóm task cũng được lập lịch.** Trong lớp fair, kernel chia CPU giữa các cgroup trước, rồi mới chia giữa các task trong nhóm. Cơ chế này có note riêng: [group scheduling](group/group.md).

## 5. Thời điểm chuyển task

Scheduler không chạy liên tục. Muốn đổi task, kernel bật cờ `TIF_NEED_RESCHED` trên task đang chạy, rồi `__schedule()` chạy ở điểm kiểm tra kế tiếp. Có bốn tình huống chính:

<div align="center">

| Tình huống | Ai bật cờ hay gọi `schedule()` | Loại switch được đếm |
|:---|:---|:---|
| Task ngủ: chờ I/O, mutex, `sleep` | Chính task gọi `schedule()` | Tự nguyện (voluntary) |
| Task hết phần CPU của nó | Tick gọi `task_tick()` của lớp, lớp bật cờ | Bị ép (involuntary) |
| Một task ưu tiên hơn vừa thức dậy | `wakeup_preempt()` lúc đánh thức | Bị ép |
| Task gọi `sched_yield()` | Chính task, khi vẫn chạy được | Bị ép |

</div>

Một switch được đếm là tự nguyện chỉ khi task rời CPU vì nó đang chuyển sang ngủ. Mọi trường hợp khác đều đếm là bị ép, kể cả `sched_yield()` và `cond_resched()` ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n6651) dòng 6651-6693). Hai bộ đếm nằm trong `/proc/PID/status`.

Chương trình dưới đây ghim các thread vào CPU 18, mỗi lần đo 2 giây, rồi in số switch của từng thread. Lần thứ nhất là một thread ngủ 1 ms mỗi vòng, lần thứ hai là hai thread quay vòng, lần thứ ba là hai thread gọi `sched_yield()` liên tục:

<details>
<summary>Code</summary>

```cpp
// Count voluntary and involuntary context switches of threads pinned to one
// CPU: a thread that sleeps, two threads that spin, two that call sched_yield.
// Build: g++ -std=c++17 -O2 -Wall -pthread -o switches switches.cpp
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sched.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

struct counts {
    long vol = 0;
    long invol = 0;
};

// Read the two counters of the calling thread.
static counts read_counts()
{
    std::ifstream f("/proc/thread-self/status");
    std::string line;
    counts c;
    while (std::getline(f, line)) {
        sscanf(line.c_str(), "voluntary_ctxt_switches: %ld", &c.vol);
        sscanf(line.c_str(), "nonvoluntary_ctxt_switches: %ld", &c.invol);
    }
    return c;
}

static void run(const char *name, int kind, int cpu, double secs)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    counts a = read_counts();
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(secs);
    while (std::chrono::steady_clock::now() < end) {
        if (kind == 0)
            usleep(1000);
        else if (kind == 2)
            sched_yield();
    }
    counts b = read_counts();
    printf("%-8s voluntary %6ld  involuntary %8ld\n", name, b.vol - a.vol, b.invol - a.invol);
}

int main()
{
    const int cpu = 18;
    const double secs = 2.0;
    struct test {
        const char *name;
        int kind;
        int threads;
    };
    for (test t : {test{"sleep", 0, 1}, test{"spin", 1, 2}, test{"yield", 2, 2}}) {
        std::vector<std::thread> pool;
        for (int i = 0; i < t.threads; ++i)
            pool.emplace_back(run, t.name, t.kind, cpu, secs);
        for (auto &th : pool)
            th.join();
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -pthread -o switches switches.cpp && ./switches
# -> sleep    voluntary   1889  involuntary        0
# -> spin     voluntary      0  involuntary      263
# -> spin     voluntary      0  involuntary      266
# -> yield    voluntary      0  involuntary  1223040
# -> yield    voluntary      0  involuntary  1223040
```

</details>

<div align="center">

| Lần đo | Tự nguyện | Bị ép | Vì sao |
|:---|---:|---:|:---|
| Một thread ngủ 1 ms | 1889 | 0 | Mỗi lần ngủ là một lần tự rời CPU |
| Hai thread quay vòng | 0 | 263 và 266 | Hết phần CPU thì bị lấy lại |
| Hai thread `sched_yield()` | 0 | khoảng 1.2 triệu | Mỗi lần yield là một lần đổi task |

</div>

Hai thread quay vòng bị lấy CPU tổng cộng 529 lần trong 2 giây, tức mỗi lượt khoảng 3.8 ms. Con số đó là base slice 3 ms của EEVDF cộng độ trễ của tick 1 ms ([EEVDF](eevdf/eevdf.md) giải thích chi tiết).

### 5.1. Tick

Tick là ngắt timer định kỳ trên mỗi CPU. Với `CONFIG_HZ=1000`, tick đến mỗi 1 ms và gọi `scheduler_tick()`, hàm này gọi `task_tick()` của lớp đang chạy. Lớp fair dùng tick để kiểm task hiện tại đã dùng hết slice chưa. Lớp realtime dùng tick để đếm slice của `SCHED_RR`.

CPU rảnh tắt tick để tiết kiệm điện (`NO_HZ`). Trên máy đo, CPU đang chạy một vòng lặp nhận khoảng 1003 ngắt timer mỗi giây, còn CPU gần như rảnh chỉ nhận khoảng 53. Vì quyết định chỉ được kiểm ở tick, task có thể chạy lố slice tới gần 1 ms.

### 5.2. Mô hình preemption

Code ở user space luôn có thể bị lấy CPU: ở lần ngắt kế tiếp hay khi quay về từ system call, kernel thấy cờ và gọi `schedule()`. Code đang chạy trong kernel thì khác. Nó chỉ nhường CPU ở những điểm mà mô hình preemption cho phép:

<div align="center">

| Mô hình | Code trong kernel bị lấy CPU ở đâu | Đặc điểm |
|:---|:---|:---|
| `none` | Chỉ ở `schedule()` và `cond_resched()` | Thông lượng cao nhất, độ trễ kém nhất |
| `voluntary` | Thêm mọi điểm `might_sleep()` | Mặc định của Ubuntu |
| `full` | Mọi chỗ không cấm preemption, kể cả khi trả về từ ngắt | Độ trễ thấp nhất |

</div>

Kernel Ubuntu build với `CONFIG_PREEMPT_DYNAMIC`, nên chọn được mô hình lúc boot bằng `preempt=` hay lúc chạy bằng `/sys/kernel/debug/sched/preempt`. Không có tham số thì dùng mô hình chọn lúc build, ở đây là `voluntary`. Log kernel lúc boot ghi `Dynamic Preempt: voluntary`.

> **Cạm bẫy:** chữ `PREEMPT_DYNAMIC` trong `uname -v` chỉ là cờ build, không cho biết mô hình đang dùng. Muốn biết thì đọc log boot hoặc `/sys/kernel/debug/sched/preempt` bằng root.

## 6. Chuyển ngữ cảnh

`__schedule()` gọi `context_switch()` khi task được chọn khác task cũ. Các bước chính trên x86:

<div align="center">

| Bước | Việc | Chi phí |
|:---|:---|:---|
| Đổi không gian địa chỉ | Hai thread cùng process thì bỏ qua. Khác process thì nạp CR3 mới, dùng lại một trong 6 ASID của CPU | Nhẹ nếu không phải flush TLB |
| `switch_to` | Lưu thanh ghi, đổi kernel stack | Vài chục lệnh |
| Trạng thái FPU | Lưu FPU của task cũ, hoãn nạp FPU của task mới tới lúc về user space | Chỉ trả khi cần |
| `finish_task_switch` | Nhả khoá runqueue, dọn task đã chết | Nhẹ |

</div>

Phần đắt nhất không nằm trong các bước trên. Sau khi chuyển, cache, TLB và bộ dự đoán rẽ nhánh đều nguội với task mới, nhất là khi hai task thuộc hai process khác nhau. Vì vậy scheduler giữ slice ở mức vài ms, không chuyển task sau mỗi micro giây.

## 7. Số ưu tiên

Kernel dùng một số `prio` chung cho mọi policy: số càng nhỏ, ưu tiên càng cao.

<div align="center">

| Policy và giá trị | `prio` của kernel | Trường 18 của `/proc/PID/stat` | `ps -o pri` |
|:---|---:|---:|---:|
| nice -20 | 100 | 0 | 39 |
| nice 0 | 120 | 20 | 19 |
| nice 19 | 139 | 39 | 0 |
| FIFO hay RR mức 1 | 98 | -2 | 41 |
| FIFO mức 50 | 49 | -51 | 90 |
| FIFO mức 99 | 0 | -100 | 139 |
| DEADLINE | -1 | -101 | 140 |

</div>

$$\mathrm{prio} = 120 + \mathrm{nice} \qquad \mathrm{prio}_{rt} = 99 - \mathrm{rt\_priority}$$

Cột `ps -o pri` bằng `139 - prio`. Các dòng nice 0, nice 19, FIFO 50 và FIFO 99 khớp output đo dưới đây, các dòng còn lại suy từ công thức. Mỗi công cụ in một phép biến đổi khác của cùng số đó:

<details>
<summary>Output</summary>

```bash
sleep 30 & a=$!; nice -n 19 sleep 30 & b=$!; chrt -b 0 sleep 30 & c=$!; chrt -i 0 sleep 30 & d=$!
ps -o pid,cls,ni,pri,rtprio,comm -p $a,$b,$c,$d,$(pgrep -x migration/0),$(pgrep -f '^irq/9-acpi')
# ->     PID CLS  NI PRI RTPRIO COMMAND
# ->      18  FF   - 139     99 migration/0
# ->     166  FF   -  90     50 irq/9-acpi
# ->  487247  TS   0  19      - sleep
# ->  487248  TS  19   0      - sleep
# ->  487249   B   0  19      0 sleep
# ->  487250 IDL   -  19      0 sleep
chrt -p $b
# -> pid 487248's current scheduling policy: SCHED_OTHER
# -> pid 487248's current scheduling priority: 0
```

</details>

- `CLS` là policy: `TS` là OTHER, `B` là BATCH, `IDL` là IDLE, `FF` là FIFO.
- `PRI` của `ps` bằng `139 - prio`, nên số càng lớn ưu tiên càng cao. Man page `ps(1)` của procps 3.3.17 ghi ngược lại.
- `migration/0` hiện là FIFO 99 nhưng thật ra thuộc lớp stop (mục 4).
- Task `SCHED_IDLE` vẫn có `prio` 120. Thứ làm nó yếu là weight 3, không phải `prio`.

> **Cạm bẫy:** zsh mặc định bật tuỳ chọn `BG_NICE`, cộng thêm nice +5 cho mọi job chạy nền bằng `&`. Chạy lệnh trên trong zsh sẽ thấy `NI 5` thay vì 0. Đo bất cứ gì liên quan tới nice thì chạy trong bash, hoặc tắt bằng `setopt NO_BG_NICE`.

## 8. Quyền đổi ưu tiên

Tăng nice, tức hạ ưu tiên của chính mình, thì luôn được. Mọi thay đổi theo hướng nâng ưu tiên đều cần quyền:

<div align="center">

| Việc | Cần gì | Lỗi khi thiếu |
|:---|:---|:---|
| Tăng nice, chuyển sang `SCHED_BATCH` hay `SCHED_IDLE` | Không cần gì | - |
| Giảm nice xuống n | `CAP_SYS_NICE`, hoặc `RLIMIT_NICE` ít nhất `20 - n` | `EACCES` qua `setpriority()` |
| Chuyển sang `SCHED_FIFO` hay `SCHED_RR` | `CAP_SYS_NICE`, hoặc `RLIMIT_RTPRIO` khác 0 và không vượt giới hạn | `EPERM` |
| Chuyển sang `SCHED_DEADLINE` | Luôn cần `CAP_SYS_NICE` | `EPERM` |
| Rời `SCHED_IDLE` | `RLIMIT_NICE` đủ cho nice hiện tại | `EPERM` |

</div>

User thường trên Ubuntu có cả hai giới hạn bằng 0:

<details>
<summary>Output</summary>

```bash
ulimit -r; ulimit -e
# -> 0
# -> 0
chrt -f 50 true
# -> chrt: failed to set pid 0's policy: Operation not permitted
nice -n -5 true
# -> nice: cannot set niceness: Permission denied
chrt -i 0 true && echo ok
# -> ok
```

</details>

Kernel kiểm tham số trước, rồi mới kiểm quyền. Vì vậy một lời gọi sai tham số nhận `EINVAL` dù người gọi không có quyền.

## 9. Ứng dụng trong MDD

### 9.1. Ưu tiên CPU cho Core và engine

**Bài toán.** Khi quét, các engine của MD Core có thể dùng hết mọi CPU. UI và backend của MDD chạy trên cùng máy, phải phản hồi được trong suốt phiên quét. Bản thân Core cũng cần CPU để nhận file và chia việc cho engine.

**Cách làm.** MDD đặt nice ở ba chỗ:

- [`mdd-init.sh`](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L115-L117) thêm `Nice=-3` vào `ometascan.service`, và chạy `renice -n -3` cho các PID của Core sau khi service khởi động ([dòng 190-193](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L190-L193)).
- Wrapper `engineprocess` chạy engine bằng `nice -n +5` ([dòng 138](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L138)). nice là giá trị tương đối với cha, nên engine của Core nice -3 chạy ở nice 2.
- [`mdd-xstartup`](code/mdd/scripts/drive-scripts/mdd-xstartup#L18) chạy `wsclient` bằng `nice -n -1`.

Weight của từng mức, theo bảng `sched_prio_to_weight` của kernel:

<div align="center">

| Process | nice | Weight | So với nice 0 |
|:---|---:|---:|---:|
| `ometascan` (Core) | -3 | 1991 | 1.94 lần |
| `wsclient` | -1 | 1277 | 1.25 lần |
| UI và backend của MDD | 0 | 1024 | 1 lần |
| Engine | 2 | 655 | 0.64 lần |

</div>

Trong cùng một nhóm CPU, một engine nice 2 tranh với Core nice -3 thì chỉ nhận khoảng $655 / (655 + 1991) \approx 25\%$ CPU.

**Phạm vi của nice.** nice chỉ so các task trong cùng một task group ([group scheduling](group/group.md)). Nếu systemd bật controller `cpu` cho các service trong `system.slice`, thì `ometascan.service` là một nhóm riêng. Khi đó `Nice=-3` chỉ xếp Core với chính các engine của nó. Phần CPU giữa nhóm của Core và nhóm chứa X session của MDD do `cpu.weight` quyết định, không do nice. Trên thiết bị, kiểm tra như sau:

```bash
cat /sys/fs/cgroup/system.slice/cgroup.subtree_control   # "cpu" here means each service is its own CPU group
cat /proc/$(pidof -s ometascan)/cgroup                    # the group of MD Core
cat /proc/$(pidof -s mdd)/cgroup                          # the group of the MDD process
```

## 10. Sai lầm thường gặp

- **"Linux dùng CFS."** Từ 6.6, lớp fair dùng EEVDF. Các núm `sched_latency_ns`, `sched_min_granularity_ns` và `sched_wakeup_granularity_ns` đã bị bỏ ([EEVDF](eevdf/eevdf.md)).
- **"nice càng cao thì ưu tiên càng cao."** Ngược lại: nice 19 là thấp nhất, nice -20 là cao nhất.
- **"`ps -o pri` càng lớn thì ưu tiên càng thấp."** Với procps 3.3.17, `pri` bằng `139 - prio`, nên số lớn là ưu tiên cao. Man page ghi ngược (mục 7).
- **"`SCHED_IDLE` chạy trong lớp idle."** Nó nằm trong lớp fair với weight 3 (mục 4).
- **"`PREEMPT_DYNAMIC` trong `uname -v` nghĩa là kernel preempt đầy đủ."** Đó chỉ là cờ build. Ubuntu mặc định chạy `voluntary` (mục 5.2).
- **"`sched_yield()` hay `cond_resched()` là switch tự nguyện."** Cả hai đều được đếm là bị ép, vì task vẫn chạy được (mục 5).
- **"Đo nice trong zsh cho kết quả đúng."** `BG_NICE` cộng +5 cho mọi job nền, nên mọi mức nice đo được đều lệch 5 (mục 7).
- **"Đặt `Nice=` cho service là thắng các service khác."** nice chỉ so trong cùng task group. Giữa các cgroup, `cpu.weight` mới quyết định (mục 9).
- **"Task ngủ cũng làm máy chậm."** Chỉ task `R` mới tranh CPU. Hàng trăm thread ngủ không tốn gì của scheduler (mục 3).

## 11. Tóm tắt nhanh (cheat sheet)

- **Runqueue**: mỗi CPU một runqueue, chỉ chứa task `R`. Task ngủ nằm ngoài runqueue.
- **Năm lớp theo thứ tự**: stop, deadline, realtime, fair, idle. Lớp đầu tiên có task chạy được sẽ thắng.
- **Policy**: OTHER, BATCH và IDLE thuộc lớp fair. FIFO và RR thuộc realtime. DEADLINE thuộc deadline.
- **Khi nào đổi task**: task ngủ (switch tự nguyện), hết slice ở tick, task ưu tiên hơn thức dậy, `sched_yield()` (ba trường hợp sau là bị ép).
- **Tick**: `CONFIG_HZ=1000` cho tick 1 ms. CPU rảnh tắt tick.
- **Preemption**: user space luôn bị lấy CPU được. Trong kernel thì tuỳ mô hình none, voluntary hay full. Ubuntu mặc định voluntary.
- **Số ưu tiên**: `prio = 120 + nice` cho task thường, `99 - rt_priority` cho real-time, -1 cho deadline. Số nhỏ là ưu tiên cao.
- **Quyền**: hạ ưu tiên của mình thì luôn được. Nâng ưu tiên cần `CAP_SYS_NICE` hoặc `RLIMIT_NICE`, `RLIMIT_RTPRIO`.
- **Đo**: `/proc/PID/status` cho số switch, `/proc/PID/sched` cho `prio` và vruntime, `ps -o cls,ni,pri,rtprio`, `chrt -p`.
- **Nhóm**: nice chỉ so trong cùng task group. Giữa các cgroup thì dùng `cpu.weight`.

## 12. Nguồn tham khảo

- Linux man-pages - [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html) - tổng quan các policy, số ưu tiên và quyền. Phần mô tả SCHED_OTHER có từ trước EEVDF.
- Linux kernel - [*EEVDF Scheduler*](https://docs.kernel.org/scheduler/sched-eevdf.html) - tài liệu chính thức về lớp fair, viết cho 6.12, có delayed dequeue và lag giảm dần chưa có ở 6.8.
- Linux kernel `v6.8` - [`kernel/sched/core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8) - `__schedule()`, `pick_next_task()`, đếm switch, số ưu tiên, kiểm quyền.
- Linux kernel `v6.8` - [`kernel/sched/sched.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/sched.h?h=v6.8) - `DEFINE_SCHED_CLASS` và thứ tự các lớp.
- Linux kernel - [`kernel-parameters.txt`](https://docs.kernel.org/admin-guide/kernel-parameters.html) - tham số `preempt=` với ba mô hình none, voluntary, full.
- LWN - [*An EEVDF CPU scheduler for Linux*](https://lwn.net/Articles/925371/) (2023) - vì sao CFS được thay bằng EEVDF.
