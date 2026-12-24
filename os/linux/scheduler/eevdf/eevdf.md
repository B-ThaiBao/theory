# EEVDF (Earliest Eligible Virtual Deadline First)

> Note này đọc sau [scheduler.md](../scheduler.md). Note đó nói kernel hỏi các lớp lập lịch theo thứ tự, còn note này đi vào lớp fair, nơi gần như mọi process chạy. Từ Linux 6.6, lớp fair dùng EEVDF thay cho CFS. Điều đáng ngạc nhiên nhất: kernel không còn chọn task có vruntime nhỏ nhất, và nice không làm mỗi lượt chạy dài ra. Task nào cũng xin CPU theo từng request 3 ms. Mức nice chỉ đổi tốc độ tăng của vruntime, nhờ đó đổi thứ tự các deadline ảo.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic` (bản 6.8.12 cộng bản vá Ubuntu), `CONFIG_HZ=1000`, gcc 11.4. CPU là Intel Core Ultra 7 165H, 22 luồng. Mọi chương trình ghim task vào CPU 7, một luồng của P-core. Mã nguồn trích từ kernel `v6.8`. Các hàm chọn task, đặt task và preemption của bản 6.8.12 giống hệt `v6.8`.

## 1. Ý chính cần nắm

**EEVDF** là luật chọn task của lớp fair. Nó chia CPU theo weight suy ra từ nice, và chọn task kế tiếp bằng hai phép thử: task có đang bị nợ CPU không, và deadline ảo của nó có sớm nhất không.

> Mỗi task có một vruntime, tăng chậm khi weight lớn. V là trung bình có trọng số của các vruntime. Task có vruntime chưa vượt V là task đang bị nợ CPU, gọi là eligible. Trong các task eligible, task có deadline ảo sớm nhất được chạy, mỗi lần một request 3 ms.

- **Là gì**: thuật toán chọn task cho `SCHED_OTHER`, `SCHED_BATCH` và `SCHED_IDLE` từ Linux 6.6, thay cho CFS.
- **Để làm gì**: chia CPU đúng tỉ lệ weight, và cho task vừa thức dậy chạy ngay khi nó đang bị nợ CPU, không cần heuristic riêng cho task tương tác.
- **Vì sao cần hiểu**: tỉ lệ CPU khi đặt nice, độ dài mỗi lượt chạy và độ trễ khi thread thức dậy đều tính được từ bốn đại lượng: weight, vruntime, lag và deadline ảo. Tài liệu viết cho CFS mô tả một luật chọn khác.

## 2. Weight

Mỗi task lớp fair có một weight. Kernel đổi nice ra weight bằng bảng `sched_prio_to_weight` ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n11497) dòng 11497-11506). Mức nice 0 có weight 1024, và mỗi mức nice đổi weight khoảng 1.25 lần:

$$w(\mathrm{nice}) \approx \frac{1024}{1.25^{\mathrm{nice}}}$$

Khi nhiều task cùng chạy liên tục trên một runqueue, mỗi task nhận phần CPU tỉ lệ với weight của nó:

$$\mathrm{share}_i = \frac{w_i}{\sum_j w_j}$$

<div align="center">

| Nice | Weight | Phần CPU khi tranh với một task nice 0 |
|---:|---:|---:|
| -20 | 88761 | 98.9% |
| -5 | 3121 | 75.3% |
| -3 | 1991 | 66.0% |
| 0 | 1024 | 50.0% |
| 1 | 820 | 44.5% |
| 2 | 655 | 39.0% |
| 5 | 335 | 24.7% |
| 19 | 15 | 1.4% |
| `SCHED_IDLE` | 3 | 0.3% |

</div>

Weight là tỉ số, nên chỉ khoảng cách giữa hai mức nice là quan trọng. Cặp nice -3 và 2 có tỉ lệ weight 1991/655 = 3.04, gần bằng cặp 0 và 5 với 1024/335 = 3.06. Task tăng một mức nice mất khoảng 10% CPU so với task giữ nguyên mức cũ.

`SCHED_IDLE` bỏ qua nice và nhận weight 3 ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n1327) dòng 1327-1339). `SCHED_BATCH` dùng đúng weight của nice như `SCHED_OTHER`.

Kernel 64-bit lưu weight nhân thêm 1024 (`scale_load`) để phép chia chính xác hơn. Vì vậy `/proc/PID/sched` in 1048576 cho nice 0 và 3072 cho `SCHED_IDLE`:

<details>
<summary>Output</summary>

```bash
for n in 0 5 19; do nice -n $n grep load.weight /proc/self/sched; done
# -> se.load.weight                               :              1048576
# -> se.load.weight                               :               343040
# -> se.load.weight                               :                15360
chrt -i 0 grep load.weight /proc/self/sched
# -> se.load.weight                               :                 3072
```

</details>

Chương trình dưới đây ghim hai vòng lặp bận vào CPU 7, một vòng nice 0 và một vòng nice N. Sau 1 giây khởi động, nó đo 3 giây và in phần CPU của mỗi vòng cạnh phần tính từ weight. Cột cuối là vruntime tăng thêm, mục 3 giải thích cột này:

<details>
<summary>Code</summary>

```cpp
// Two busy loops pinned to one CPU, one at nice 0 and one at nice N.
// After 1 s of warm-up, measure 3 s and print for each loop the CPU time
// it got, the share predicted from the weights, and how far its vruntime
// moved. Values come from /proc/PID/sched. A negative N needs root.
// Build: g++ -std=c++17 -O2 -Wall -o share share.cpp
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

// sched_prio_to_weight[] from kernel/sched/core.c, indexed by nice + 20
static const double weights[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
    9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
    1024,  820,   655,   526,   423,   335,   272,   215,   172,   137,
    110,   87,    70,    56,    45,    36,    29,    23,    18,    15,
};

// Value of one "name : value" line of /proc/PID/sched (times are in ms)
static double sched_field(pid_t pid, const char *name)
{
    char path[64];
    char line[256];
    snprintf(path, sizeof path, "/proc/%d/sched", pid);
    FILE *f = fopen(path, "r");
    double value = -1;
    size_t len = strlen(name);
    while (f && fgets(line, sizeof line, f)) {
        if (strncmp(line, name, len) == 0 && line[len] == ' ') {
            sscanf(strchr(line, ':') + 1, "%lf", &value);
            break;
        }
    }
    if (f)
        fclose(f);
    return value;
}

// Fork a child that spins on one CPU at the given nice and dies after 30 s
static pid_t spawn_spinner(int cpu, int nice_value)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    setpriority(PRIO_PROCESS, 0, nice_value);
    alarm(30);
    volatile unsigned long spins = 0;
    for (;;)
        spins = spins + 1;
}

int main(int argc, char **argv)
{
    int cpu = argc > 1 ? atoi(argv[1]) : 7;
    int wanted[2] = {0, argc > 2 ? atoi(argv[2]) : 5};
    pid_t pid[2];
    for (int i = 0; i < 2; ++i)
        pid[i] = spawn_spinner(cpu, wanted[i]);
    sleep(1);
    double exec_start[2];
    double vrun_start[2];
    for (int i = 0; i < 2; ++i) {
        exec_start[i] = sched_field(pid[i], "se.sum_exec_runtime");
        vrun_start[i] = sched_field(pid[i], "se.vruntime");
    }
    sleep(3);
    double exec_ms[2];
    double vrun_ms[2];
    int nice_value[2];
    double w[2];
    for (int i = 0; i < 2; ++i) {
        exec_ms[i] = sched_field(pid[i], "se.sum_exec_runtime") - exec_start[i];
        vrun_ms[i] = sched_field(pid[i], "se.vruntime") - vrun_start[i];
        nice_value[i] = getpriority(PRIO_PROCESS, pid[i]);
        w[i] = weights[nice_value[i] + 20];
    }
    printf("nice  weight  cpu_ms  share  expected  vruntime_ms\n");
    for (int i = 0; i < 2; ++i)
        printf("%4d  %6.0f  %6.1f  %4.1f%%  %7.1f%%  %11.1f\n", nice_value[i], w[i], exec_ms[i],
               100 * exec_ms[i] / (exec_ms[0] + exec_ms[1]), 100 * w[i] / (w[0] + w[1]), vrun_ms[i]);
    for (pid_t p : pid)
        kill(p, SIGKILL);
    for (pid_t p : pid)
        waitpid(p, nullptr, 0);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o share share.cpp
./share 7 1
# -> nice  weight  cpu_ms  share  expected  vruntime_ms
# ->    0    1024  1667.0  55.6%     55.5%       1667.0
# ->    1     820  1332.8  44.4%     44.5%       1664.4
./share 7 5
# -> nice  weight  cpu_ms  share  expected  vruntime_ms
# ->    0    1024  2258.9  75.3%     75.3%       2258.9
# ->    5     335   740.8  24.7%     24.7%       2264.3
./share 7 19
# -> nice  weight  cpu_ms  share  expected  vruntime_ms
# ->    0    1024  2956.5  98.6%     98.6%       2957.5
# ->   19      15    43.0   1.4%      1.4%       2935.5
```

</details>

<div align="center">

| Cặp nice | CPU đo được | Tính từ weight |
|:---|---:|---:|
| 0 và 1 | 55.6% và 44.4% | 55.5% và 44.5% |
| 0 và 5 | 75.3% và 24.7% | 75.3% và 24.7% |
| 0 và 19 | 98.6% và 1.4% | 98.6% và 1.4% |

</div>

Số đo khớp công thức tới 0.1%.

> Tỉ lệ này chỉ đúng giữa các task trong cùng một task group. Task ở cgroup khác được chia CPU theo `cpu.weight` của nhóm trước ([group scheduling](../group/group.md)).

## 3. vruntime

**vruntime** (virtual runtime) là thời gian CPU task đã dùng, quy đổi theo weight. Mỗi lần kernel tính giờ cho task đang chạy, nó cộng thêm vào vruntime:

$$\Delta v_i = \Delta t \cdot \frac{1024}{w_i}$$

Ở đây $\Delta t$ là thời gian CPU thật. Task nice 0 có vruntime tăng đúng bằng thời gian thật. Task nice 5 có vruntime tăng nhanh gấp 3.06 lần, task nice -5 chỉ tăng bằng 0.33 lần.

Phép cộng nằm trong `update_curr()` ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n1156) dòng 1156-1170). Hàm này chạy ở mỗi tick, khi task ngủ, khi task bị lấy CPU và khi có task khác thức dậy:

```c
	delta_exec = update_curr_se(rq_of(cfs_rq), curr);
	if (unlikely(delta_exec <= 0))
		return;

	curr->vruntime += calc_delta_fair(delta_exec, curr);
	update_deadline(cfs_rq, curr);
	update_min_vruntime(cfs_rq);
```

Cột `vruntime_ms` ở mục 2 cho thấy chữ "fair" nghĩa là gì. Với cặp nice 0 và 5, vòng nice 0 dùng 2258.9 ms CPU, vòng nice 5 chỉ dùng 740.8 ms. Nhưng vruntime của cả hai cùng tăng khoảng 2260 ms. Chia CPU theo weight chính là giữ vruntime của mọi task chạy liên tục tăng cùng nhịp.

> Muốn so thời gian CPU thật của hai task thì đọc `se.sum_exec_runtime`, không đọc `se.vruntime`. Hai task chia CPU đúng tỉ lệ luôn có vruntime gần bằng nhau.

Một mình vruntime không quyết định task nào chạy. CFS chọn task có vruntime nhỏ nhất. EEVDF dùng vruntime để tính hai thứ khác: lag (mục 4) và deadline ảo (mục 6).

## 4. V và lag

Gọi V là trung bình có trọng số của vruntime các task trên runqueue:

$$V = \frac{\sum_i w_i v_i}{\sum_i w_i}$$

V là đồng hồ ảo của runqueue. Một task lý tưởng, luôn nhận đúng phần CPU của nó, có vruntime bằng V. **Lag** đo một task lệch khỏi lý tưởng bao nhiêu:

$$\mathrm{lag}_i = w_i \, (V - v_i)$$

Chia cho 1024, lag là số ms CPU mà task đang được nợ (lag dương) hay đã dùng quá phần (lag âm). Từ định nghĩa của V, tổng lag trên runqueue luôn bằng 0 ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n572) dòng 572-594):

$$\sum_i \mathrm{lag}_i = V \sum_i w_i - \sum_i w_i v_i = 0$$

Kernel không cộng lại cả tổng mỗi lần cần V. Nó giữ hai biến chạy, tính theo mốc $v_0$ là `min_vruntime` để số không tràn ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n613) dòng 613-617):

<div align="center">

| Biến | Giá trị | Cập nhật khi |
|:---|:---|:---|
| `avg_vruntime` | $\sum_i (v_i - v_0)\, w_i$ | Task vào hay rời cây, mốc $v_0$ dịch |
| `avg_load` | $\sum_i w_i$ | Task vào hay rời cây |

</div>

Task đang chạy được tách khỏi cây, nên `avg_vruntime()` cộng nó vào lúc tính ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n666) dòng 666-680). Phép chia làm tròn xuống, nên task đứng đúng tại V vẫn được tính là eligible.

## 5. Eligible

Task **eligible** là task có lag không âm, tức vruntime chưa vượt V:

$$\mathrm{lag}_i \ge 0 \iff v_i \le V$$

Chỉ task eligible mới được chọn. Task đã chạy quá phần phải đợi các task khác chạy tiếp, cho tới khi V đuổi kịp vruntime của nó.

Kernel kiểm điều kiện này mà không cần phép chia. Thay vì so $v_i$ với $V$, nó so $\sum_j (v_j - v_0)\, w_j$ với $(v_i - v_0) \sum_j w_j$ ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n727) dòng 727-741):

```c
static int vruntime_eligible(struct cfs_rq *cfs_rq, u64 vruntime)
{
	struct sched_entity *curr = cfs_rq->curr;
	s64 avg = cfs_rq->avg_vruntime;
	long load = cfs_rq->avg_load;

	if (curr && curr->on_rq) {
		unsigned long weight = scale_load_down(curr->load.weight);

		avg += entity_key(cfs_rq, curr) * weight;
		load += weight;
	}

	return avg >= (s64)(vruntime - cfs_rq->min_vruntime) * load;
}
```

> **Eligible chỉ được kiểm lúc chọn task.** Task đang chạy có thể vượt V mà vẫn chạy tiếp tới hết request của nó. Lần đo ở mục 7 bắt được đúng trạng thái này.

## 6. Request và deadline ảo

Task không xin CPU vô hạn. Mỗi lần được chọn, nó xin một **request** dài `base_slice` thời gian thật. Giá trị mặc định là 0.75 ms nhân $1 + \log_2 \min(n_{cpu}, 8)$ ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n200) dòng 200-214). Máy từ 8 CPU trở lên có hệ số 4, nên request dài 3 ms:

<details>
<summary>Output</summary>

```bash
sudo cat /sys/kernel/debug/sched/base_slice_ns
# -> 3000000
```

</details>

Mỗi request có một **deadline ảo** (virtual deadline): vruntime lúc request bắt đầu, cộng độ dài request quy ra thời gian ảo:

$$vd_i = v_i + \mathrm{slice} \cdot \frac{1024}{w_i}$$

Mọi task xin cùng 3 ms thời gian thật. Weight chỉ đổi khoảng cách tới deadline trên trục ảo:

<div align="center">

| Nice | Weight | Request 3 ms trên trục ảo |
|---:|---:|---:|
| -5 | 3121 | 0.98 ms |
| -3 | 1991 | 1.54 ms |
| 0 | 1024 | 3 ms |
| 2 | 655 | 4.69 ms |
| 5 | 335 | 9.17 ms |
| 19 | 15 | 204.8 ms |
| `SCHED_IDLE` | 3 | 1024 ms |

</div>

`update_curr()` gọi `update_deadline()` sau mỗi lần cộng vruntime ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n978) dòng 978-1001). Khi vruntime chạm deadline, request đã xong. Task nhận request mới, và kernel bật cờ đổi task nếu runqueue có từ hai task trở lên:

```c
	if ((s64)(se->vruntime - se->deadline) < 0)
		return;

	se->slice = sysctl_sched_base_slice;
	se->deadline = se->vruntime + calc_delta_fair(se->slice, se);

	if (cfs_rq->nr_running > 1) {
		resched_curr(rq_of(cfs_rq));
		clear_buddies(cfs_rq, se);
	}
```

Tính năng `HRTICK` tắt mặc định (`/sys/kernel/debug/sched/features` ghi `NO_HRTICK`), nên việc kiểm này chỉ xảy ra ở tick 1 ms. Request 3 ms vì vậy thường kết thúc sau 3 tới 4 ms chạy thật. Task một mình trên runqueue thì không bao giờ bị đổi vì hết request.

Chương trình dưới đây đo độ dài các lượt chạy. Hai vòng lặp bận ghim vào CPU 7, mỗi vòng đọc đồng hồ liên tục. Đồng hồ nhảy hơn 0.1 ms nghĩa là vòng lặp vừa mất CPU. Chương trình đếm các lượt chạy kết thúc trong 3 giây, rồi in độ dài trung bình và histogram làm tròn theo ms:

<details>
<summary>Code</summary>

```cpp
// Two busy loops pinned to one CPU, one at nice 0 and one at nice N. Each
// loop reads the clock without pause, so a jump of more than 0.1 ms means
// it lost the CPU. After 0.5 s of warm-up, record the runs that end within
// the next 3 s and print per loop the number of runs, their average length
// and a histogram of run lengths rounded to whole ms.
// Build: g++ -std=c++17 -O2 -Wall -o slice slice.cpp
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

const int max_ms = 16;

struct run_stats {
    long runs;
    long long total_ns;
    long histogram[max_ms + 1];
};

static long long now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// Spin on one CPU and record into st every run that ends in [from, to)
static void spin_and_record(int cpu, int nice_value, long long from, long long to, run_stats *st)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    setpriority(PRIO_PROCESS, 0, nice_value);
    alarm(30);
    long long run_start = now_ns();
    long long last = run_start;
    for (;;) {
        long long t = now_ns();
        if (t - last > 100000) {
            if (last >= from && last < to) {
                long long len = last - run_start;
                long ms = (len + 500000) / 1000000;
                st->runs++;
                st->total_ns += len;
                st->histogram[ms < max_ms ? ms : max_ms]++;
            }
            run_start = t;
        }
        last = t;
    }
}

int main(int argc, char **argv)
{
    int cpu = argc > 1 ? atoi(argv[1]) : 7;
    int wanted[2] = {0, argc > 2 ? atoi(argv[2]) : 0};
    void *mem = mmap(nullptr, 2 * sizeof(run_stats), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    run_stats *stats = static_cast<run_stats *>(mem);
    long long from = now_ns() + 500000000LL;
    long long to = from + 3000000000LL;
    pid_t pid[2];
    int nice_value[2];
    for (int i = 0; i < 2; ++i) {
        pid[i] = fork();
        if (pid[i] == 0)
            spin_and_record(cpu, wanted[i], from, to, &stats[i]);
    }
    usleep(200000);
    for (int i = 0; i < 2; ++i)
        nice_value[i] = getpriority(PRIO_PROCESS, pid[i]);
    timespec end = {(to + 100000000LL) / 1000000000LL, (to + 100000000LL) % 1000000000LL};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &end, nullptr);
    for (pid_t p : pid)
        kill(p, SIGKILL);
    for (pid_t p : pid)
        waitpid(p, nullptr, 0);
    printf("nice  runs  avg_ms\n");
    for (int i = 0; i < 2; ++i)
        printf("%4d  %4ld  %6.2f\n", nice_value[i], stats[i].runs, stats[i].total_ns / 1e6 / stats[i].runs);
    printf("len_ms  runs_of_nice_%d  runs_of_nice_%d\n", nice_value[0], nice_value[1]);
    for (int ms = 0; ms <= max_ms; ++ms) {
        if (stats[0].histogram[ms] == 0 && stats[1].histogram[ms] == 0)
            continue;
        printf("%s%5d  %14ld  %14ld\n", ms == max_ms ? ">=" : "  ", ms, stats[0].histogram[ms], stats[1].histogram[ms]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o slice slice.cpp
./slice 7 0
# -> nice  runs  avg_ms
# ->    0   386    3.88
# ->    0   386    3.89
# -> len_ms  runs_of_nice_0  runs_of_nice_0
# ->       2               2               0
# ->       3             140             149
# ->       4             205             199
# ->       5               3               0
# ->       6              10               9
# ->       7              26              29
./slice 7 5
# -> nice  runs  avg_ms
# ->    0   213   10.61
# ->    5   213    3.47
# -> len_ms  runs_of_nice_0  runs_of_nice_5
# ->       1               0               1
# ->       2               0               2
# ->       3               0             106
# ->       4               1             104
# ->       7              30               0
# ->       8              26               0
# ->       9               3               0
# ->      10              35               0
# ->      11              54               0
# ->      12              16               0
# ->      13               7               0
# ->      14              31               0
# ->      15              10               0
```

</details>

Lần đo đầu là hai vòng nice 0. Mỗi vòng có 386 lượt, trung bình 3.88 ms. Phần lớn lượt dài 3 hoặc 4 ms: request 3 ms cộng phần chờ tới tick kế tiếp. Khoảng một lượt trong mười dài 6 tới 7 ms. Đó là lúc một vòng chạy hai request liền nhau, vì sau request đầu nó vẫn eligible và có deadline sớm hơn vòng kia.

Lần đo thứ hai là nice 0 với nice 5. Vòng nice 5 vẫn chạy từng lượt khoảng 3.5 ms, đúng một request. Vòng nice 0 lại chạy liền 7 tới 15 ms, trung bình 10.61 ms, tức khoảng ba request mỗi lượt. Mục 7 giải thích vì sao.

> Mức nice không đổi độ dài request. Task nice thấp có lượt chạy dài hơn chỉ vì nó được chọn lại nhiều request liền nhau.

## 7. Chọn task kế tiếp

`pick_eevdf()` chọn theo hai bước: lọc các task eligible, rồi lấy task có deadline ảo sớm nhất ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n878) dòng 878-941). Hình dưới là một ví dụ với bốn task, V = 101.66 ms:

<p align="center">
  <img src="images/eevdf_pick.svg" alt="Bốn task trên trục thời gian ảo, V là vruntime trung bình có trọng số, task D eligible có deadline sớm nhất nên được chọn">
</p>

Task B có vruntime 104, đã vượt V nên bị loại, dù deadline 107 của nó sớm hơn deadline 110.17 của C. Trong ba task còn lại, D có deadline 102.48 sớm nhất nên được chọn. D có nice -5, nên request 3 ms của nó chỉ dài 0.98 ms trên trục ảo. Weight lớn làm deadline đến sớm, nhờ đó task được chọn thường hơn.

Thứ tự đầy đủ trong hàm:

<div align="center">

| Bước | Việc |
|---:|:---|
| 1 | Runqueue chỉ có một task thì chọn task đó |
| 2 | Task đang chạy không còn eligible thì bị loại khỏi danh sách ứng viên |
| 3 | `RUN_TO_PARITY`: task đang chạy còn eligible và chưa xong request thì chạy tiếp |
| 4 | Task có deadline sớm nhất trong cây mà eligible thì chọn ngay |
| 5 | Ngược lại, tìm trong cây task eligible có deadline sớm nhất |
| 6 | Task đang chạy có deadline sớm hơn kết quả thì giữ task đang chạy |

</div>

Từ 6.8, cây đỏ đen (red-black tree) của runqueue sắp theo deadline ảo. Mỗi nút lưu thêm vruntime nhỏ nhất trong nhánh của nó ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n803) dòng 803-816). Bước 5 đi từ gốc xuống: nhánh trái có vruntime nhỏ nhất chưa vượt V thì chứa task eligible có deadline sớm hơn, nên đi sang trái. Nếu không, nút hiện tại eligible thì chọn nó, còn không thì đi sang phải. Việc tìm tốn $O(\log n)$. Bước 4 chỉ tốn $O(1)$ vì kernel giữ sẵn nút ngoài cùng bên trái.

> Kernel 6.6 và 6.7 làm ngược lại: cây sắp theo vruntime, mỗi nút lưu deadline nhỏ nhất của nhánh. Bài viết về EEVDF cho 6.6 vì vậy mô tả một cấu trúc khác với 6.8.

Bước 3 là tính năng `RUN_TO_PARITY`, bật mặc định. Lúc chọn một task, kernel lưu tạm deadline của nó vào trường `vlag`, vì trường này chưa được dùng tới khi task rời runqueue ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n5418) dòng 5418-5422). Deadline còn bằng giá trị đã lưu nghĩa là request chưa xong. Khi `pick_eevdf()` được gọi giữa chừng, ví dụ lúc có task thức dậy, task đang chạy còn eligible và chưa xong request thì được giữ lại, kể cả khi task khác có deadline sớm hơn. Tính năng này giảm số lần chuyển task. [Commit đưa nó vào](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=63304558ba5dcaaff9e052ee43cfdcc7f9c29e85) đo bằng `perf bench sched messaging`: số context switch giảm từ 3.7 triệu xuống 2.6 triệu.

Chương trình dưới đây chụp lại các đại lượng trên ngay trong kernel. Nó ghim ba vòng lặp nice 0, 0 và 5 vào CPU 7, rồi đọc `/sys/kernel/debug/sched/debug` ba lần, cách nhau 0.3 giây. File này cần root. Nó in V (`avg_vruntime`) của từng runqueue, cùng vruntime, deadline, slice và cờ eligible của từng task ([`debug.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/debug.c?h=v6.8#n575) dòng 575-603). Chạy chương trình trong một scope mới của systemd, để runqueue của nhóm chỉ chứa ba vòng lặp:

<details>
<summary>Code</summary>

```cpp
// Three busy loops pinned to one CPU at nice 0, 0 and 5. Three times,
// 0.3 s apart, read /sys/kernel/debug/sched/debug and print V (avg_vruntime)
// of this cgroup's run queue on that CPU, then for each loop its vruntime
// and virtual deadline relative to V, its slice and whether it is eligible.
// Needs root for debugfs. Run it in a fresh cgroup so that the run queue
// holds only the three loops:
//   sudo systemd-run --scope -q ./eligible 7
// Build: g++ -std=c++17 -O2 -Wall -o eligible eligible.cpp
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sched.h>
#include <string>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

struct task_row {
    char state[3];
    char comm[16];
    double vruntime, deadline, slice;
    char eligible;
    int prio;
};

static pid_t spawn_spinner(int cpu, int nice_value, const char *name)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    prctl(PR_SET_NAME, name);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    setpriority(PRIO_PROCESS, 0, nice_value);
    alarm(30);
    volatile unsigned long spins = 0;
    for (;;)
        spins = spins + 1;
}

// "0::/system.slice/run-xyz.scope" -> "/system.slice/run-xyz.scope"
static std::string own_cgroup()
{
    char line[512] = "";
    FILE *f = fopen("/proc/self/cgroup", "r");
    if (f) {
        if (!fgets(line, sizeof line, f))
            line[0] = 0;
        fclose(f);
    }
    std::string s = line;
    s = s.substr(s.find("::") + 2);
    return s.substr(0, s.find('\n'));
}

static void snapshot(int number, int cpu, const std::string &header)
{
    FILE *f = fopen("/sys/kernel/debug/sched/debug", "r");
    if (!f) {
        perror("debugfs");
        exit(1);
    }
    char line[1024];
    bool in_block = false;
    double v_avg = 0;
    int nr_running = 0;
    task_row rows[3];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, header.c_str(), header.size()) == 0 && line[header.size()] == '\n')
            in_block = true;
        else if (line[0] == '\n')
            in_block = false;
        if (in_block) {
            sscanf(line, "  .avg_vruntime : %lf", &v_avg);
            sscanf(line, "  .nr_running : %d", &nr_running);
        }
        task_row r;
        if (n < 3 && strstr(line, " hog_") &&
            sscanf(line + 2, "%15s %*d %lf %c %lf %lf %*f %*d %d", r.comm, &r.vruntime, &r.eligible,
                   &r.deadline, &r.slice, &r.prio) == 6) {
            r.state[0] = line[0];
            rows[n++] = r;
        }
    }
    fclose(f);
    printf("snapshot %d: V = %.3f ms, nr_running %d (cpu %d)\n", number, v_avg, nr_running, cpu);
    printf("task   nice  v - V  eligible  deadline - V  slice  running\n");
    for (int i = 0; i < n; ++i)
        printf("%-5s  %4d  %6.3f  %-8s  %12.3f  %5.3f  %s\n", rows[i].comm, rows[i].prio - 120,
               rows[i].vruntime - v_avg, rows[i].eligible == 'E' ? "yes" : "no", rows[i].deadline - v_avg,
               rows[i].slice, rows[i].state[0] == '>' ? "yes" : "");
}

int main(int argc, char **argv)
{
    int cpu = argc > 1 ? atoi(argv[1]) : 7;
    const int nice_of[3] = {0, 0, 5};
    const char *names[3] = {"hog_a", "hog_b", "hog_c"};
    pid_t pid[3];
    for (int i = 0; i < 3; ++i)
        pid[i] = spawn_spinner(cpu, nice_of[i], names[i]);
    cpu_set_t set;
    sched_getaffinity(0, sizeof set, &set);
    CPU_CLR(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    std::string header = "cfs_rq[" + std::to_string(cpu) + "]:" + own_cgroup();
    sleep(1);
    for (int k = 1; k <= 3; ++k) {
        snapshot(k, cpu, header);
        usleep(300000);
    }
    for (pid_t p : pid)
        kill(p, SIGKILL);
    for (pid_t p : pid)
        waitpid(p, nullptr, 0);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o eligible eligible.cpp
sudo systemd-run --scope -q ./eligible 7
# -> snapshot 1: V = 430.428 ms, nr_running 3 (cpu 7)
# -> task   nice  v - V  eligible  deadline - V  slice  running
# -> hog_a     0  -0.813  yes              2.186  3.000
# -> hog_b     0  -0.416  yes              1.584  3.000  yes
# -> hog_c     5   3.756  no              12.923  3.000
# -> snapshot 2: V = 564.494 ms, nr_running 3 (cpu 7)
# -> task   nice  v - V  eligible  deadline - V  slice  running
# -> hog_a     0   0.128  no               1.128  3.000  yes
# -> hog_b     0  -0.495  yes              2.504  3.000
# -> hog_c     5   1.123  no              10.283  3.000
# -> snapshot 3: V = 699.422 ms, nr_running 3 (cpu 7)
# -> task   nice  v - V  eligible  deadline - V  slice  running
# -> hog_a     0   1.210  no               4.209  3.000
# -> hog_b     0   0.568  no               3.567  3.000
# -> hog_c     5  -5.433  yes              3.735  3.000  yes
```

</details>

Ba lần chụp cho thấy:

- **Tổng lag bằng 0.** Ở lần 1, $1024 \cdot (-0.813) + 1024 \cdot (-0.416) + 335 \cdot 3.756 \approx 0$. Hai vòng nice 0 đang bị nợ CPU, vòng nice 5 đã chạy quá phần.
- **Deadline cách vruntime đúng một request ảo.** Ở lần 1, `hog_a` chưa bắt đầu request, deadline của nó cách vruntime 3 ms. `hog_c` cách 9.167 ms, đúng 3 ms nhân 1024/335.
- **Task đang chạy có thể không eligible.** Ở lần 2, `hog_a` đang chạy dù đã vượt V 0.128 ms. Deadline cách vruntime 1 ms, tức nó còn 1 ms request và sẽ chạy hết phần đó.
- **Task nice 5 chỉ chạy khi chỉ còn nó eligible.** Ở lần 3, hai vòng nice 0 đều đã vượt V, nên `hog_c` được chọn với một request mới.

Lượt chạy dài của vòng nice 0 ở mục 6 cũng giải thích bằng cơ chế này. Vòng nice 5 xong một request thì vruntime tăng 9.17 ms, nằm xa bên phải V. Với hai task, V chỉ vượt qua vruntime của vòng nice 5 khi vòng nice 0 đuổi kịp nó. Vòng nice 0 phải chạy thêm khoảng 9 ms, tức ba request, và trong lúc đó chỉ có nó eligible.

## 8. Lag khi ngủ và khi thức dậy

Task ngủ thì rời runqueue, và V tiếp tục đi mà không có nó. EEVDF nhớ task đó đang được nợ hay đang nợ bao nhiêu, để trả đúng phần khi nó quay lại.

**Lúc ngủ.** `update_entity_lag()` lưu lag ảo `vlag`, bằng V trừ vruntime của task ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n699) dòng 699-708). Giá trị bị kẹp trong khoảng hai request, tính theo thời gian CPU thật:

```c
	lag = avg_vruntime(cfs_rq) - se->vruntime;

	limit = calc_delta_fair(max_t(u64, 2*se->slice, TICK_NSEC), se);
	se->vlag = clamp(lag, -limit, limit);
```

Với request 3 ms, một task được nợ hay đang nợ tối đa 6 ms CPU, dù nice là bao nhiêu.

**Lúc thức dậy.** `place_entity()` đặt task về đúng vị trí cũ so với V ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n5158) dòng 5158-5255). Đặt thẳng $v = V - vl$ thì chưa đủ: thêm task vào sẽ kéo V lệch đi, và lag thật sau khi thêm nhỏ hơn lag đã lưu. Kernel bù bằng cách nhân lag lên trước khi đặt. Với W là tổng weight đang có trên runqueue và w là weight của task vừa thức:

$$v = V - vl \cdot \frac{W + w}{W}$$

Ví dụ: runqueue có hai task nice 0 (W = 2048), một task nice 0 thức dậy với vl = 2 ms. Kernel đặt nó ở V - 3 ms. V mới bằng V - 1 ms, nên lag sau khi thêm vào đúng bằng 2 ms.

Ba điều cần nhớ về lag ở kernel 6.8:

- **Lag không đổi theo thời gian ngủ.** Ngủ 1 ms hay 1 giờ, task quay lại với đúng lag lúc ngủ. Task ngủ trong lúc đang nợ CPU thì thức dậy vẫn nợ.
- **Runqueue trống thì lag bị bỏ.** Task thức dậy trên runqueue không có task nào được đặt ngay tại V.
- **Task mới bắt đầu với lag 0**, tức được đặt tại V của runqueue mà nó được đưa vào.

> Tài liệu `sched-eevdf.rst` mô tả lag giảm dần trong lúc task ngủ, qua cơ chế delayed dequeue. Cơ chế đó có từ 6.12, không có ở 6.8.

CFS làm khác. Nó cho task thức dậy một khoản ưu tiên cố định: vruntime lùi nửa `sched_latency` so với `min_vruntime`, bất kể task được nợ bao nhiêu. [Commit chuyển sang đặt task theo lag](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=76cae9dbe185b82aeb0640aa2b73da4a8e0088ce) nêu một ví dụ. Task ngủ một nửa thời gian tranh với task chạy liên tục thì CFS chia 50/50, trong khi chia đúng phải là 33/67.

## 9. Wakeup preemption

EEVDF lấy CPU khỏi task đang chạy ở hai chỗ. Chỗ thứ nhất là tick, khi task xong request (mục 6). Chỗ thứ hai là lúc một task khác thức dậy, qua `check_preempt_wakeup_fair()` ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n8268) dòng 8268-8343):

<div align="center">

| Task đang chạy | Task vừa thức | Kết quả |
|:---|:---|:---|
| `SCHED_IDLE` | Không phải `SCHED_IDLE` | Luôn lấy CPU |
| Không phải `SCHED_IDLE` | `SCHED_BATCH` hay `SCHED_IDLE` | Không lấy CPU, chờ task đang chạy xong request |
| `SCHED_OTHER` hay `SCHED_BATCH` | `SCHED_OTHER` | Lấy CPU khi `pick_eevdf()` chọn đúng task vừa thức |

</div>

Dòng cuối là luật chính. Do `RUN_TO_PARITY`, `pick_eevdf()` giữ task đang chạy chừng nào nó còn eligible và chưa xong request. Vì vậy task vừa thức chỉ lấy được CPU khi việc nó gia nhập làm task đang chạy mất eligible. Thêm một task có lag ảo vl dương kéo V lùi lại:

$$V' = V - \frac{w \cdot vl}{W}$$

Khi CPU chỉ có một task đang chạy, V chính là vruntime của task đó. V lùi bất kỳ chút nào là task đó mất eligible. Vậy task thức dậy với lag dương lấy được CPU ngay. Task thức dậy với lag bằng 0 hay âm phải chờ task đang chạy xong request, tới 3 ms cộng một tick.

Chương trình dưới đây đo độ trễ đó. Một thread thức dậy mỗi 1 ms, ghi lại nó được CPU trễ bao lâu so với hẹn giờ, rồi ngủ tiếp. Thread chia CPU 7 với một vòng lặp bận. Timer slack được đặt 1 ns để bản thân timer đúng giờ. Sau 3000 lần thức, chương trình in trung vị, phân vị 99 và độ trễ lớn nhất. Nó cũng in số lần phải chờ (trễ hơn 0.1 ms) và thời gian CPU thread dùng mỗi lần thức:

<details>
<summary>Code</summary>

```cpp
// A thread that wakes every 1 ms, records how late it got the CPU and
// sleeps again, sharing one CPU with a busy loop. Over 3000 wake-ups,
// print the median, 99th percentile and maximum lateness, how many
// wake-ups had to wait (more than 0.1 ms late), and the average CPU time
// the thread used per wake-up, from /proc/self/schedstat.
// Usage: ./wakeup CPU SLEEPER_NICE HOG, where HOG is the loop's nice value
// or "idle" for a SCHED_IDLE loop. Negative nice values need root.
// Build: g++ -std=c++17 -O2 -Wall -o wakeup wakeup.cpp
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static long long now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// First field of /proc/self/schedstat: CPU time used so far, in ns
static long long cpu_used_ns()
{
    long long ns = 0;
    FILE *f = fopen("/proc/self/schedstat", "r");
    if (f) {
        if (fscanf(f, "%lld", &ns) != 1)
            ns = 0;
        fclose(f);
    }
    return ns;
}

static void pin(int cpu)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: wakeup CPU SLEEPER_NICE HOG_NICE|idle\n");
        return 1;
    }
    int cpu = atoi(argv[1]);
    bool idle_hog = strcmp(argv[3], "idle") == 0;
    pid_t hog = fork();
    if (hog == 0) {
        pin(cpu);
        sched_param param = {};
        if (idle_hog)
            sched_setscheduler(0, SCHED_IDLE, &param);
        else
            setpriority(PRIO_PROCESS, 0, atoi(argv[3]));
        alarm(30);
        volatile unsigned long spins = 0;
        for (;;)
            spins = spins + 1;
    }
    pin(cpu);
    setpriority(PRIO_PROCESS, 0, atoi(argv[2]));
    prctl(PR_SET_TIMERSLACK, 1);  // fire timers on time; the default slack is 50 us
    usleep(200000);
    std::vector<double> late_us;
    long long used_before = cpu_used_ns();
    long long next = now_ns();
    while (late_us.size() < 3000) {
        next += 1000000;
        long long now = now_ns();
        while (next <= now)
            next += 1000000;
        timespec ts = {next / 1000000000LL, next % 1000000000LL};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
        late_us.push_back((now_ns() - next) / 1e3);
    }
    double run_us = (cpu_used_ns() - used_before) / 1e3 / late_us.size();
    char hog_desc[32];
    if (idle_hog)
        snprintf(hog_desc, sizeof hog_desc, "SCHED_IDLE");
    else
        snprintf(hog_desc, sizeof hog_desc, "nice %d", getpriority(PRIO_PROCESS, hog));
    kill(hog, SIGKILL);
    waitpid(hog, nullptr, 0);
    std::sort(late_us.begin(), late_us.end());
    size_t n = late_us.size();
    long waited = std::count_if(late_us.begin(), late_us.end(), [](double v) { return v > 100; });
    printf("sleeper nice %d, loop %s: p50 %.1f us, p99 %.1f us, max %.1f us, waited %ld of %zu, run %.2f us\n",
           getpriority(PRIO_PROCESS, 0), hog_desc, late_us[n / 2], late_us[n * 99 / 100], late_us[n - 1], waited, n,
           run_us);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o wakeup wakeup.cpp
./wakeup 7 0 0
# -> sleeper nice 0, loop nice 0: p50 1.3 us, p99 2.5 us, max 3912.2 us, waited 2 of 3000, run 1.32 us
./wakeup 7 5 0
# -> sleeper nice 5, loop nice 0: p50 1.3 us, p99 2.4 us, max 3926.7 us, waited 5 of 3000, run 1.27 us
./wakeup 7 19 0
# -> sleeper nice 19, loop nice 0: p50 1.3 us, p99 2936.1 us, max 3936.5 us, waited 100 of 3000, run 1.29 us
./wakeup 7 0 idle
# -> sleeper nice 0, loop SCHED_IDLE: p50 1.3 us, p99 2.4 us, max 19.1 us, waited 0 of 3000, run 1.29 us
```

</details>

<div align="center">

| Thread thức dậy | Vòng lặp | $w_s / w_h$ | Số lần phải chờ | p99 |
|:---|:---|---:|---:|---:|
| nice 0 | nice 0 | 1 | 2 trên 3000 | 2.5 µs |
| nice 5 | nice 0 | 0.33 | 5 trên 3000 | 2.4 µs |
| nice 19 | nice 0 | 0.015 | 100 trên 3000 | 2936 µs |
| nice 0 | `SCHED_IDLE` | - | 0 trên 3000 | 2.4 µs |

</div>

Trung vị luôn khoảng 1.3 µs: phần lớn lần thức dậy lấy được CPU ngay. Khác biệt nằm ở số lần phải chờ vòng lặp xong request. Gọi $w_s$ là weight của thread và $w_h$ là weight của vòng lặp, cơ chế như sau:

- Khi thread ngủ, khoảng cách vruntime giữa nó và vòng lặp được giữ nguyên (mục 8). Ngủ lâu không làm khoảng cách lớn thêm.
- Mỗi lần thức, thread chạy $\delta \approx 1.3$ µs, nên vruntime của nó tăng $\delta \cdot 1024 / w_s$ và khoảng cách nhỏ lại.
- Khi khoảng cách về 0, thread hết lag dương và phải chờ. Trong lúc chờ, vòng lặp chạy nốt request, trung bình khoảng $r = 2$ ms, làm khoảng cách tăng lại $r \cdot 1024 / w_h$.

Số lần thức liền được chạy ngay giữa hai lần chờ vì vậy xấp xỉ:

$$N \approx \frac{r}{\delta} \cdot \frac{w_s}{w_h}$$

Cặp nice 0 và 0 cho $N \approx 1500$, tức khoảng 2 lần chờ trong 3000 lần thức. Cặp nice 19 và 0 cho $N \approx 23$, tức khoảng 130 lần chờ. Số đo là 2 và 100. Mỗi micro giây CPU làm vruntime của thread nice 19 tăng nhanh gấp 68 lần thread nice 0, nên nó đốt hết lag sau vài chục lần thức.

Vòng lặp `SCHED_IDLE` không lần nào bắt thread chờ. Theo dòng đầu của bảng trên, task thường thức dậy luôn lấy CPU của task `SCHED_IDLE`, bất kể lag.

## 10. `SCHED_BATCH`, `SCHED_IDLE` và `sched_yield()`

- **`SCHED_BATCH`** có weight như nice tương ứng, nên nhận đúng phần CPU như `SCHED_OTHER`. Nó chỉ không lấy CPU của ai lúc thức dậy, và chỉ bị đổi khi xong request. Task thường thức dậy vẫn lấy được CPU của nó.
- **`SCHED_IDLE`** có weight 3, nên một request 3 ms dài 1024 ms trên trục ảo. Task thường thức dậy luôn lấy CPU của nó ngay. Cgroup đặt `cpu.idle` bằng 1 được đối xử giống vậy ở cấp nhóm.
- **`sched_yield()`** không đổi vruntime hay lag. Nó chỉ đẩy deadline lùi một request ([`fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8#n8572) dòng 8572), rồi gọi `schedule()`. Task khác eligible có deadline sớm hơn sẽ được chạy. Nếu không có task nào như vậy, task vừa yield chạy tiếp.

## 11. Khác biệt với CFS

<div align="center">

| Điểm | CFS, tới 6.5 | EEVDF, từ 6.6 |
|:---|:---|:---|
| Luật chọn | vruntime nhỏ nhất | Eligible, rồi deadline ảo sớm nhất |
| Độ dài lượt chạy | Chia một chu kỳ `sched_latency` theo weight | Request 3 ms cho mọi weight |
| Núm chỉnh | `latency_ns`, `min_granularity_ns`, `wakeup_granularity_ns` | Chỉ còn `base_slice_ns` |
| Task thức dậy | vruntime lùi nửa `sched_latency` | Giữ đúng lag lúc ngủ |
| Lấy CPU lúc thức dậy | vruntime nhỏ hơn task đang chạy quá `wakeup_granularity` | `pick_eevdf()` chọn task vừa thức |
| Cây | Sắp theo vruntime | 6.6 và 6.7 sắp theo vruntime, 6.8 sắp theo deadline |
| `sched_yield()` | Đánh dấu skip buddy | Deadline lùi một request |

</div>

Các núm của CFS đã rời `/proc/sys/kernel` sang debugfs từ 5.13, rồi bị bỏ hẳn ở 6.6. Trong cây kernel 6.8, tài liệu `sched-design-CFS.rst` vẫn ghi luật "vruntime nhỏ nhất", chỉ có tên núm được sửa.

## 12. Ứng dụng trong MDD

**Bài toán.** Khi quét, engine của MD Core chạy liên tục và chiếm mọi CPU. Các thread của Core thì phần lớn thời gian ngủ. Chúng thức dậy để nhận file, chia việc cho engine và gom kết quả, và mỗi lần thức cần CPU ngay. Lúc chính Core cũng bận, ví dụ khi giải nén hay tính hash, nó cần phần CPU lớn hơn từng engine.

**Cách làm.** [`mdd-init.sh`](../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L115-L117) đặt Core ở nice -3. Wrapper `engineprocess` chạy engine bằng `nice -n +5` ([dòng 138](../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L138)), nên engine ở nice 2 (mục 9 của [scheduler.md](../scheduler.md)). Engine là process con của Core, nên nằm cùng cgroup `ometascan.service` và cùng runqueue với Core. EEVDF so chúng trực tiếp:

- **Khi cả hai cùng bận**, Core nhận $1991 / (1991 + 655) \approx 75\%$ CPU, engine nhận 25% (mục 2).
- **Khi thread của Core thức dậy**, nó mang lag dương vì vừa ngủ trong lúc được nợ CPU. Engine đang chạy mất eligible, nên Core lấy CPU ngay (mục 9).

Chạy lại chương trình ở mục 9 với đúng hai mức nice đó, rồi đảo vai. Mức nice âm cần root:

<details>
<summary>Output</summary>

```bash
sudo ./wakeup 7 -3 2
# -> sleeper nice -3, loop nice 2: p50 1.4 us, p99 2.4 us, max 2826.0 us, waited 1 of 3000, run 1.31 us
sudo ./wakeup 7 2 -3
# -> sleeper nice 2, loop nice -3: p50 1.3 us, p99 2.5 us, max 3923.0 us, waited 4 of 3000, run 1.31 us
```

</details>

Thread của Core chỉ phải chờ 1 lần trong 3000 lần thức. Khi đảo vai, thread nice 2 phải chờ 4 lần, gần bằng cặp nice 5 và 0 ở mục 9. Cả hai khớp công thức N, với tỉ lệ $w_s / w_h$ là 3.04 và 0.33.

Với nice bằng nhau, thread thức dậy cũng chỉ chờ 2 lần trong 3000 (mục 9). Trong EEVDF, độ trễ lúc thức dậy chủ yếu do lag quyết định. Khoảng cách 5 mức nice giữa Core và engine quyết định phần CPU khi cả hai cùng bận, và giảm thêm số lần phải chờ.

> nice chỉ so Core với engine vì hai bên cùng một task group. Giữa Core và các process ở cgroup khác, như UI của MDD, phần CPU do nhóm quyết định trước ([group scheduling](../group/group.md)).

## 13. Sai lầm thường gặp

- **"Scheduler chọn task có vruntime nhỏ nhất."** Đúng với CFS, sai từ 6.6. EEVDF chọn task eligible có deadline ảo sớm nhất (mục 7). Tài liệu `sched-design-CFS.rst` của 6.8 vẫn ghi luật cũ.
- **"Giảm nice thì mỗi lượt chạy dài hơn."** Request luôn là 3 ms thời gian thật. nice chỉ đổi deadline ảo. Lượt 10 ms của task nice 0 khi tranh với task nice 5 là nhiều request liền nhau (mục 6 và 7).
- **"Ngủ càng lâu, thức dậy càng được ưu tiên."** Ở 6.8, task giữ đúng lag lúc ngủ, không được cộng thêm theo thời gian ngủ (mục 8).
- **"Chỉnh `sched_latency_ns` hay `sched_min_granularity_ns` để đổi slice."** Các núm đó đã bị bỏ. Chỉ còn `base_slice_ns` trong debugfs (mục 11).
- **"Task đang chạy luôn eligible."** Eligible chỉ được kiểm lúc chọn task. Task đang chạy được chạy nốt request dù đã vượt V (mục 7, lần chụp 2).
- **"So `se.vruntime` để biết task nào dùng nhiều CPU hơn."** vruntime đã chia theo weight, nên hai task chia CPU đúng tỉ lệ có vruntime tăng như nhau. Dùng `se.sum_exec_runtime` (mục 3).
- **"`SCHED_BATCH` nhận ít CPU hơn."** Nó cùng weight với nice tương ứng. Nó chỉ không lấy CPU của ai lúc thức dậy (mục 10).
- **"Đọc `sched-eevdf.rst` để hiểu kernel 6.8."** Tài liệu đó viết cho 6.12, có delayed dequeue và lag giảm dần mà 6.8 chưa có (mục 8).
- **"Thread tương tác phải có nice âm mới phản hồi nhanh."** Thread ngủ nhiều đã có lag dương, nên thức dậy là chạy ngay, kể cả ở nice 0 (2 lần chờ trong 3000). nice chỉ đáng kể khi weight chênh lớn, như thread nice 19 chờ 100 lần (mục 9).

## 14. Tóm tắt nhanh (cheat sheet)

- **Weight**: nice 0 là 1024, mỗi mức nice đổi khoảng 1.25 lần. `SCHED_IDLE` là 3. Phần CPU bằng $w_i / \sum w_j$ trong cùng runqueue của cùng task group.
- **vruntime**: tăng $\Delta t \cdot 1024 / w$ khi task chạy. Task chia CPU đúng tỉ lệ có vruntime tăng cùng nhịp.
- **V và lag**: V là trung bình có trọng số của vruntime. Lag bằng $w (V - v)$, tổng lag bằng 0.
- **Eligible**: $v \le V$, chỉ kiểm lúc chọn task.
- **Request**: 3 ms thời gian thật, bằng 0.75 ms nhân $1 + \log_2 \min(n_{cpu}, 8)$. Deadline ảo bằng $v + 3\,\mathrm{ms} \cdot 1024 / w$.
- **Chọn task**: eligible, rồi deadline ảo sớm nhất. `RUN_TO_PARITY` giữ task đang chạy tới hết request.
- **Ngủ và thức**: lag được lưu lúc ngủ, kẹp trong khoảng 2 request, không đổi theo thời gian ngủ. Lúc thức, task được đặt tại $V - vl \cdot (W + w) / W$.
- **Wakeup preemption**: task thức dậy với lag dương lấy CPU trong vài µs. Task hết lag phải chờ task đang chạy xong request, tới 4 ms.
- **Quan sát**: `/proc/PID/sched` cho `se.vruntime`, `se.sum_exec_runtime`, `se.load.weight`. Root đọc `/sys/kernel/debug/sched/debug` để thấy V, deadline, slice và cờ eligible, và `base_slice_ns`, `features` để thấy cấu hình.

## 15. Nguồn tham khảo

- Ion Stoica, Hussein Abdel-Wahab - [*Earliest Eligible Virtual Deadline First: A Flexible and Accurate Mechanism for Proportional Share Resource Allocation*](https://people.eecs.berkeley.edu/~istoica/papers/eevdf-tr-95.pdf) (1995), báo cáo kỹ thuật TR-95-22 của Old Dominion University - bài báo gốc về eligible, deadline ảo và lag.
- Linux kernel `v6.8` - [`kernel/sched/fair.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/fair.c?h=v6.8) - `update_curr()`, `avg_vruntime()`, `pick_eevdf()`, `place_entity()`, `check_preempt_wakeup_fair()`.
- Linux kernel `v6.8` - [`kernel/sched/core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n11497) - bảng `sched_prio_to_weight`.
- Linux kernel `v6.8` - [`kernel/sched/debug.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/debug.c?h=v6.8#n575) - các cột của `/sys/kernel/debug/sched/debug`.
- Peter Zijlstra - commit [147f3efaa241](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=147f3efaa24182a21706bca15eab2f3f4630b5fe) *sched/fair: Implement an EEVDF-like scheduling policy* (6.6) - phần cốt lõi của EEVDF trong Linux.
- Peter Zijlstra - commit [76cae9dbe185](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=76cae9dbe185b82aeb0640aa2b73da4a8e0088ce) *sched/fair: Commit to lag based placement* (6.6) - bỏ khoản ưu tiên cho task ngủ của CFS.
- Peter Zijlstra - commit [63304558ba5d](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=63304558ba5dcaaff9e052ee43cfdcc7f9c29e85) *sched/eevdf: Curb wakeup-preemption* (6.6) - `RUN_TO_PARITY` và số context switch đo được.
- Abel Wu - commit [2227a957e1d5](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=2227a957e1d5b1941be4e4207879ec74f4bb37f8) *sched/eevdf: Sort the rbtree by virtual deadline* (6.8) - cây sắp theo deadline.
- Linux kernel - [*EEVDF Scheduler*](https://docs.kernel.org/scheduler/sched-eevdf.html) - tài liệu chính thức, viết cho 6.12, có những phần 6.8 chưa có.
- LWN - [*An EEVDF CPU scheduler for Linux*](https://lwn.net/Articles/925371/) (2023) - vì sao CFS được thay bằng EEVDF.
