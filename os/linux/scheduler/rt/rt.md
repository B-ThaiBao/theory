# Lập lịch real-time (SCHED_FIFO, SCHED_RR)

> Note này đọc sau mục 4 và mục 8 của [scheduler.md](../scheduler.md). Lớp realtime đứng trên lớp fair: task `SCHED_FIFO` hay `SCHED_RR` còn chạy được thì task thường trên CPU đó phải chờ. Điều đáng ngạc nhiên nhất: cái chờ đó không kéo dài mãi. Mặc định kernel chỉ cho task real-time dùng 950 ms mỗi giây trên mỗi CPU. 50 ms còn lại dành cho task thường, kể cả khi task real-time vẫn muốn chạy.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic` (bản 6.8.12 cộng bản vá Ubuntu), `CONFIG_HZ=1000`, gcc 11.4. CPU là Intel Core Ultra 7 165H, 22 luồng. Các chương trình ghim task vào CPU 7 và cần root để đặt policy real-time. Mã nguồn trích từ kernel `v6.8`.

## 1. Ý chính cần nắm

**Lớp realtime** lập lịch theo ưu tiên cố định. Mỗi task có `rt_priority` từ 1 tới 99, số càng lớn càng được ưu tiên, và task ưu tiên cao luôn chạy trước task ưu tiên thấp.

> Mỗi CPU có 100 danh sách chờ, mỗi mức ưu tiên một danh sách. Kernel luôn chạy task đầu tiên của mức cao nhất đang có task. `SCHED_FIFO` chạy tới khi tự nhường CPU. `SCHED_RR` chia lượt 100 ms giữa các task cùng mức. Throttling giữ lại 5% CPU cho task thường.

- **Là gì**: hai policy `SCHED_FIFO` và `SCHED_RR`, cùng thuộc lớp realtime, đứng trên mọi task của lớp fair.
- **Để làm gì**: cho việc cần phản hồi tức thì, như xử lý ngắt dạng thread hay luồng âm thanh, chạy trước mọi việc thường, bất kể máy đang tải nặng thế nào.
- **Vì sao cần hiểu**: một task real-time chạy vòng lặp không ngủ sẽ chiếm gần trọn CPU của nó. Muốn dùng an toàn phải biết luật xếp hàng, luật chia lượt và giới hạn của throttling.

## 2. Hàng đợi theo mức ưu tiên

Mỗi CPU có một `rt_prio_array`: 100 danh sách, cộng một bitmap 101 bit đánh dấu danh sách nào có task ([`sched.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/sched.h?h=v6.8#n262) dòng 262-265). Chỉ số của danh sách là `prio` của kernel, bằng 99 trừ `rt_priority`. Vì vậy bit 0 ứng với mức 99, bit 49 ứng với mức 50. Bit 100 luôn bằng 1, để việc tìm bit có chỗ dừng.

<p align="center">
  <img src="images/rt_queues.svg" alt="Bitmap 101 bit của rt_prio_array, bit 49 và 79 bằng 1, kernel chọn task đầu danh sách ở bit 49, kèm bốn luật xếp hàng">
</p>

Chọn task chỉ là tìm bit 1 đầu tiên rồi lấy task đầu danh sách ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1721) dòng 1721-1727). Trên máy 64-bit, bitmap chỉ có hai word, nên việc chọn tốn thời gian như nhau dù có bao nhiêu task:

```c
	idx = sched_find_first_bit(array->bitmap);
	BUG_ON(idx >= MAX_RT_PRIO);

	queue = array->queue + idx;
	if (SCHED_WARN_ON(list_empty(queue)))
		return NULL;
	next = list_entry(queue->next, struct sched_rt_entity, run_list);
```

Vị trí của một task trong danh sách theo các luật sau:

<div align="center">

| Sự kiện | Vị trí mới | Nguồn |
|:---|:---|:---|
| Task thức dậy hay được thêm vào | Cuối danh sách | [`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1394) |
| Task bị task mức cao hơn lấy CPU | Vẫn đứng đầu danh sách | [`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1774) |
| Task RR hết lượt 100 ms | Cuối danh sách, nếu có task khác cùng mức | [`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n2604) |
| Task gọi `sched_yield()` | Cuối danh sách | [`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1535) |
| Task bị hạ mức bằng `sched_setscheduler()` | Đầu danh sách của mức mới | [`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7875) |
| Task được nâng mức | Cuối danh sách của mức mới | [`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7875) |

</div>

Task thức dậy chỉ lấy CPU khi mức của nó cao hơn hẳn task đang chạy ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1663) dòng 1663-1668). Cùng mức thì nó xếp cuối hàng và chờ. Không có lag, không có weight: ưu tiên là tuyệt đối.

> `sched_yield()` của task real-time chỉ nhường cho task real-time cùng mức. Nếu mức đó không còn ai, task vừa yield được chọn lại ngay, và task thường vẫn không có CPU.

## 3. FIFO và RR

`SCHED_FIFO` không có time slice. Task chạy cho tới khi nó ngủ, tự yield, hay bị task mức cao hơn lấy CPU. `SCHED_RR` giống FIFO, cộng thêm một lượt 100 ms giữa các task cùng mức. Lượt được tính bằng jiffy: `RR_TIMESLICE` bằng `100 * HZ / 1000` ([`rt.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/include/linux/sched/rt.h?h=v6.8#n57) dòng 57-61), tức 100 tick ở `HZ=1000`.

Mỗi tick, `task_tick_rt()` trừ một đơn vị lượt của task RR đang chạy ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n2598) dòng 2598-2618). Hết lượt thì task được nạp lượt mới, và chỉ bị chuyển xuống cuối danh sách khi mức đó còn task khác:

```c
	if (p->policy != SCHED_RR)
		return;

	if (--p->rt.time_slice)
		return;

	p->rt.time_slice = sched_rr_timeslice;

	/*
	 * Requeue to the end of queue if we (and all of our ancestors) are not
	 * the only element on the queue
	 */
	for_each_sched_rt_entity(rt_se) {
		if (rt_se->run_list.prev != rt_se->run_list.next) {
			requeue_task_rt(rq, p, 0);
```

Lượt không được nạp lại khi task ngủ hay bị lấy CPU. Task RR bị ngắt giữa chừng sẽ chạy nốt phần lượt còn lại khi quay lại.

Chương trình dưới đây chạy hai vòng lặp cùng policy, cùng mức 50, ghim vào CPU 7. Mỗi vòng cần một lượng CPU cho trước. Một lần nhảy đồng hồ quá 1 ms nghĩa là vòng lặp vừa mất CPU, và chương trình in từng lượt chạy:

<details>
<summary>Code</summary>

```cpp
// Two busy loops with the same real-time policy and priority 50, pinned to
// one CPU. Each loop needs WORK_MS of CPU time. Print every turn the loops
// get: who ran, when the turn started and how long it lasted. Needs root.
// Usage: ./rt_turns CPU fifo|rr WORK_MS
// Build: g++ -std=c++17 -O2 -Wall -o rt_turns rt_turns.cpp
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

struct turn {
    char who;
    double from_ms, to_ms;
};

struct shared_state {
    double t0_ms;
    std::atomic<int> count;
    turn turns[128];
};

static double now_ms(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void add_turn(shared_state *st, char who, double from, double to)
{
    int i = st->count++;
    if (i < 128)
        st->turns[i] = {who, from - st->t0_ms, to - st->t0_ms};
}

// Fork a loop that waits until go_fd is closed, then spins until it has
// used work_ms of CPU time; a clock jump of more than 1 ms ends a turn
static pid_t spawn(int cpu, int policy, char who, double work_ms, int go_fd, int go_write_fd, shared_state *st)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    close(go_write_fd);
    alarm(20);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    sched_param param = {50};
    if (sched_setscheduler(0, policy, &param) != 0) {
        perror("sched_setscheduler");
        _exit(1);
    }
    char c;
    if (read(go_fd, &c, 1) != 0)
        _exit(1);
    double cpu_start = now_ms(CLOCK_THREAD_CPUTIME_ID);
    double from = now_ms(CLOCK_MONOTONIC);
    double last = from;
    while (now_ms(CLOCK_THREAD_CPUTIME_ID) - cpu_start < work_ms) {
        double t = now_ms(CLOCK_MONOTONIC);
        if (t - last > 1) {
            add_turn(st, who, from, last);
            from = t;
        }
        last = t;
    }
    add_turn(st, who, from, last);
    _exit(0);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: rt_turns CPU fifo|rr WORK_MS\n");
        return 1;
    }
    int cpu = atoi(argv[1]);
    int policy = strcmp(argv[2], "rr") == 0 ? SCHED_RR : SCHED_FIFO;
    double work_ms = atof(argv[3]);
    void *mem = mmap(nullptr, sizeof(shared_state), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    shared_state *st = new (mem) shared_state();
    int go[2];
    if (pipe(go) != 0)
        return 1;
    pid_t pid[2];
    for (int i = 0; i < 2; ++i)
        pid[i] = spawn(cpu, policy, 'a' + i, work_ms, go[0], go[1], st);
    cpu_set_t set;
    sched_getaffinity(0, sizeof set, &set);
    CPU_CLR(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    usleep(200000);
    timespec slice;
    sched_rr_get_interval(pid[0], &slice);
    st->t0_ms = now_ms(CLOCK_MONOTONIC);
    close(go[1]);
    for (pid_t p : pid)
        waitpid(p, nullptr, 0);
    printf("%s 50, %.0f ms of work each, sched_rr_get_interval %.0f ms\n", argv[2], work_ms,
           slice.tv_sec * 1e3 + slice.tv_nsec / 1e6);
    int n = std::min(st->count.load(), 128);
    std::sort(st->turns, st->turns + n, [](const turn &x, const turn &y) { return x.from_ms < y.from_ms; });
    for (int i = 0; i < n; ++i)
        printf("turn %2d: %c from %7.1f ms for %6.1f ms\n", i + 1, st->turns[i].who, st->turns[i].from_ms,
               st->turns[i].to_ms - st->turns[i].from_ms);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o rt_turns rt_turns.cpp
sudo ./rt_turns 7 fifo 1000
# -> fifo 50, 1000 ms of work each, sched_rr_get_interval 0 ms
# -> turn  1: a from     0.1 ms for 1000.0 ms
# -> turn  2: b from  1000.3 ms for  784.5 ms
# -> turn  3: b from  1835.1 ms for  215.5 ms
sudo ./rt_turns 7 rr 400
# -> rr 50, 400 ms of work each, sched_rr_get_interval 100 ms
# -> turn  1: b from     0.1 ms for   99.2 ms
# -> turn  2: a from    99.4 ms for  100.0 ms
# -> turn  3: b from   199.3 ms for  100.0 ms
# -> turn  4: a from   299.3 ms for  100.0 ms
# -> turn  5: b from   399.3 ms for  100.0 ms
# -> turn  6: a from   499.3 ms for  100.0 ms
# -> turn  7: b from   599.3 ms for  100.0 ms
# -> turn  8: a from   699.3 ms for  100.9 ms
# -> turn  9: b from   799.3 ms for    0.8 ms
```

</details>

Với FIFO, vòng `a` chạy liền 1000 ms tới khi xong việc. Vòng `b` chỉ được chạy sau đó. Lượt của `b` bị cắt một lần 50 ms ở giữa: đó là throttling của mục 4, không phải việc chia lượt. Với RR, hai vòng thay nhau đúng 100 ms một lượt, khớp `sched_rr_get_interval()`. FIFO thì hàm này trả về 0, nghĩa là không giới hạn.

## 4. RT throttling

Hai sysctl giới hạn tổng thời gian của task real-time trên mỗi CPU ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n15) dòng 15-25). Trong mỗi chu kỳ `sched_rt_period_us`, task real-time chỉ được dùng `sched_rt_runtime_us`:

<details>
<summary>Output</summary>

```bash
sysctl kernel.sched_rt_period_us kernel.sched_rt_runtime_us kernel.sched_rr_timeslice_ms
# -> kernel.sched_rt_period_us = 1000000
# -> kernel.sched_rt_runtime_us = 950000
# -> kernel.sched_rr_timeslice_ms = 100
```

</details>

Cơ chế gồm ba bước:

- **Tính giờ.** `update_curr_rt()` cộng thời gian chạy của task real-time vào `rt_time` của runqueue ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n1017) dòng 1017-1031). Thời gian của task `SCHED_DEADLINE` cũng cộng vào cùng biến này.
- **Chặn.** Khi `rt_time` vượt 950 ms, runqueue realtime bị đánh dấu throttled và bị gỡ khỏi việc chọn task ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n969) dòng 969-978). Task real-time vẫn nằm trong hàng đợi, nhưng kernel chạy task lớp fair, hoặc để CPU rảnh nếu không có task nào. Lần đầu xảy ra, kernel in `sched: RT throttling activated` vào log.
- **Mở lại.** Một hrtimer chạy theo chu kỳ 1 giây trừ `rt_time` đi 950 ms và bỏ đánh dấu throttled ([`rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8#n898) dòng 898-909).

Mỗi CPU tính riêng. Tính năng `RT_RUNTIME_SHARE` cho phép mượn thời gian của CPU khác, nhưng tắt mặc định từ lâu, và `/sys/kernel/debug/sched/features` trên máy đo ghi `NO_RT_RUNTIME_SHARE`. Vì vậy 50 ms của mỗi CPU luôn dành cho task thường của chính CPU đó.

Chương trình dưới đây chạy một vòng `SCHED_FIFO` mức 50 và một vòng nice 0 trên CPU 7, cùng bắt đầu, trong 5 giây. Vòng FIFO ghi lại mọi lần nó mất CPU quá 10 ms:

<details>
<summary>Code</summary>

```cpp
// A SCHED_FIFO 50 busy loop and a nice 0 busy loop pinned to one CPU, both
// from the same start time for 5 s. Print the CPU time each loop got, then
// every stop of the FIFO loop longer than 10 ms. Needs root.
// Build: g++ -std=c++17 -O2 -Wall -o rt_share rt_share.cpp
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

struct shared_state {
    double t0_ms;
    double cpu_ms[2];
    int stops;
    double stop_at_ms[32];
    double stop_len_ms[32];
};

static double now_ms(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// Fork a loop pinned to one CPU. It waits until go_fd is closed, then spins
// until t0 + 5 s; the FIFO loop records every gap of more than 10 ms
static pid_t spawn(int cpu, bool fifo, int go_fd, int go_write_fd, shared_state *st)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    close(go_write_fd);
    alarm(20);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    sched_param param = {50};
    if (fifo && sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
        perror("sched_setscheduler");
        _exit(1);
    }
    char c;
    if (read(go_fd, &c, 1) != 0)
        _exit(1);
    double cpu_start = now_ms(CLOCK_THREAD_CPUTIME_ID);
    double last = now_ms(CLOCK_MONOTONIC);
    while (last - st->t0_ms < 5000) {
        double t = now_ms(CLOCK_MONOTONIC);
        if (fifo && t - last > 10 && st->stops < 32) {
            st->stop_at_ms[st->stops] = last - st->t0_ms;
            st->stop_len_ms[st->stops] = t - last;
            st->stops++;
        }
        last = t;
    }
    st->cpu_ms[fifo ? 0 : 1] = now_ms(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    _exit(0);
}

int main(int argc, char **argv)
{
    int cpu = argc > 1 ? atoi(argv[1]) : 7;
    void *mem = mmap(nullptr, sizeof(shared_state), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    shared_state *st = static_cast<shared_state *>(mem);
    int go[2];
    if (pipe(go) != 0)
        return 1;
    pid_t fifo_loop = spawn(cpu, true, go[0], go[1], st);
    pid_t normal_loop = spawn(cpu, false, go[0], go[1], st);
    cpu_set_t set;
    sched_getaffinity(0, sizeof set, &set);
    CPU_CLR(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    usleep(200000);
    st->t0_ms = now_ms(CLOCK_MONOTONIC);
    close(go[1]);
    waitpid(fifo_loop, nullptr, 0);
    waitpid(normal_loop, nullptr, 0);
    double total = st->cpu_ms[0] + st->cpu_ms[1];
    printf("FIFO 50: cpu %.1f ms (%.1f%%)\n", st->cpu_ms[0], 100 * st->cpu_ms[0] / total);
    printf("nice 0:  cpu %.1f ms (%.1f%%)\n", st->cpu_ms[1], 100 * st->cpu_ms[1] / total);
    for (int i = 0; i < st->stops; ++i)
        printf("FIFO loop stopped at %.1f ms for %.1f ms\n", st->stop_at_ms[i], st->stop_len_ms[i]);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o rt_share rt_share.cpp
sudo ./rt_share 7
# -> FIFO 50: cpu 4800.5 ms (96.0%)
# -> nice 0:  cpu 199.5 ms (4.0%)
# -> FIFO loop stopped at 1436.4 ms for 50.1 ms
# -> FIFO loop stopped at 2437.4 ms for 49.1 ms
# -> FIFO loop stopped at 3436.4 ms for 50.1 ms
# -> FIFO loop stopped at 4436.4 ms for 50.1 ms
```

</details>

Vòng FIFO nhận 96% CPU. Mỗi giây nó dừng đúng một lần, khoảng 50 ms, và vòng nice 0 chỉ chạy trong những khoảng đó: bốn lần 50 ms là 200 ms. Lần dừng đầu không rơi vào giây thứ nhất, vì chu kỳ 1 giây của hrtimer không bắt đầu cùng lúc với chương trình.

> Đặt `sched_rt_runtime_us` bằng -1 sẽ tắt throttling, và tắt luôn kiểm soát nhận task của `SCHED_DEADLINE`. Khi đó một vòng lặp real-time không ngủ chiếm trọn CPU của nó, kể cả các kernel thread thường cần chạy trên CPU đó.

## 5. Quyền và giới hạn

Mục 8 của [scheduler.md](../scheduler.md) liệt kê quyền cần có để vào lớp realtime. Bốn điều riêng cho real-time:

- **`RLIMIT_RTPRIO`** cho phép user không có `CAP_SYS_NICE` chọn FIFO hay RR, tới đúng mức giới hạn ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7635) dòng 7635-7646). Ubuntu đặt giới hạn này bằng 0 cho user thường.
- **Task con kế thừa policy.** Process sinh từ task FIFO cũng là task FIFO. Cờ `SCHED_RESET_ON_FORK` làm task con quay về `SCHED_OTHER` nice 0 ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n4768) dòng 4768-4778). Bỏ cờ này đi cần `CAP_SYS_NICE`.
- **`RLIMIT_RTTIME`** giới hạn số micro giây CPU một task real-time được dùng liên tục mà không gọi system call nào chặn. Hết giới hạn mềm thì task nhận `SIGXCPU`, hết giới hạn cứng thì nhận `SIGKILL`.
- **systemd** đặt các giá trị trên cho service qua `CPUSchedulingPolicy=`, `CPUSchedulingPriority=`, `CPUSchedulingResetOnFork=` và `LimitRTPRIO=`, `LimitRTTIME=`.

## 6. Real-time trên một máy Linux thường

Trên máy đo, mọi thread real-time của kernel đều là FIFO. Lệnh dưới đây đếm chúng theo tên, thay số trong tên bằng `N`:

<details>
<summary>Output</summary>

```bash
ps --ppid 2 -o cls=,rtprio=,comm= | awk '$1 != "TS" {c = $3; gsub(/[0-9]+/, "N", c); print $1, $2, c}' | sort | uniq -c | sort -rn
# ->      22 FF 99 migration/N
# ->      22 FF 50 idle_inject/N
# ->      14 FF 50 irq/N-iwlwifi:queue_N
# ->       4 FF 50 cardN-crtcN
# ->       2 FF 50 irq/N-pciehp
# ->       1 FF 50 watchdogd
# ->       1 FF 50 irq/N-VEN_NCB:N
# ->       1 FF 50 irq/N-processor_thermal_device_pci
# ->       1 FF 50 irq/N-mei_me
# ->       1 FF 50 irq/N-iwlwifi:exception
# ->       1 FF 50 irq/N-iwlwifi:default_queue
# ->       1 FF 50 irq/N-intel_vpu
# ->       1 FF 50 irq/N-acpi
```

</details>

<div align="center">

| Thread | Mức | Việc |
|:---|---:|:---|
| `migration/N` | 99 | Chuyển task giữa các CPU. Thật ra thuộc lớp stop, `ps` chỉ in nó là FIFO 99 |
| `irq/N-...` | 50 | Ngắt dạng thread (threaded IRQ) của wifi, PCIe, ACPI và các driver khác |
| `idle_inject/N` | 50 | Chèn thời gian rảnh để hạ nhiệt độ hay công suất CPU |
| `cardN-crtcN` | 50 | Việc theo nhịp màn hình của driver đồ hoạ |
| `watchdogd` | 50 | Gửi tín hiệu sống cho watchdog phần cứng |

</div>

User space có 7 thread `SCHED_RR`, mức 5 tới 99. Cả 7 đều mang cờ reset-on-fork và có `RLIMIT_RTTIME` cứng 200 ms:

<details>
<summary>Output</summary>

```bash
for t in $(ps -eLo ppid=,tid=,cls= | awk '$1 != 2 && $3 == "RR" {print $2}'); do
    echo "$(chrt -p $t | head -1 | sed 's/^pid [0-9]*.s //') | rttime $(awk '/Max realtime timeout/ {print $4, $5, $6}' /proc/$t/limits)"
done | sort | uniq -c
# ->       5 current scheduling policy: SCHED_RR|SCHED_RESET_ON_FORK | rttime 200000 200000 us
# ->       2 current scheduling policy: SCHED_RR|SCHED_RESET_ON_FORK | rttime 50000 200000 us
```

</details>

Bộ ba RR, reset-on-fork và `RLIMIT_RTTIME` đúng là điều kiện mà rtkit, daemon cấp quyền real-time của desktop Linux, đặt ra khi cấp RR cho một thread, thường là thread âm thanh. Thread âm thanh nhận RR để không bị giật tiếng khi máy tải nặng. Cờ reset-on-fork chặn quyền đó lan sang process con. `RLIMIT_RTTIME` giết thread nếu nó chạy liền hơn 200 ms mà không ngủ.

Từ đó có bốn cách dùng real-time an toàn:

- **Giữ việc real-time ngắn và có điểm ngủ.** Task phải chặn trên I/O, futex hay timer sau mỗi đơn vị việc. Vòng lặp bận chỉ được cứu bằng throttling, mà throttling vẫn để task real-time chiếm 95% CPU.
- **Chọn mức dưới 50 nếu không có lý do khác.** Thread ngắt của kernel chạy ở mức 50. Task user space ở mức cao hơn có thể làm ngắt của wifi hay đĩa phải chờ.
- **Bật reset-on-fork.** Process con của task real-time ít khi cần quyền đó.
- **Đặt `RLIMIT_RTTIME`.** Lỗi vòng lặp vô hạn biến thành một signal, thay vì một CPU treo 95%.

## 7. Kế thừa ưu tiên

Thread real-time có thể bị chặn bởi một mutex mà thread mức thấp đang giữ. Nếu một thread mức trung bình chiếm CPU của thread mức thấp, thread mức cao phải chờ không giới hạn. Đó là đảo ngược ưu tiên (priority inversion). Kernel chống lại bằng kế thừa ưu tiên: `rt_mutex_setprio()` nâng `prio` hiệu dụng của thread đang giữ khoá lên bằng thread cao nhất đang chờ nó ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7103) dòng 7103-7109). Mutex `PTHREAD_PRIO_INHERIT` của user space đi qua đúng đường này nhờ futex PI. Chi tiết nằm ở note [mutex có giao thức ưu tiên](../../../../multithread/mutex/types/priority/priority.md).

## 8. Sai lầm thường gặp

- **"Task FIFO 99 chiếm được 100% CPU."** Throttling mặc định chỉ cho task real-time 95% mỗi CPU (mục 4).
- **"Hai task FIFO cùng mức sẽ chia nhau CPU."** Task đến trước chạy tới khi xong hay tự ngủ. Muốn chia lượt thì dùng RR (mục 3).
- **"Lượt RR được nạp lại mỗi lần task thức dậy."** Lượt chỉ được nạp khi hết. Task bị ngắt chạy nốt phần còn lại (mục 3).
- **"`sched_yield()` của task real-time nhường CPU cho task thường."** Nó chỉ nhường cho task real-time cùng mức (mục 2).
- **"Throttling chia 5% của cả máy cho task thường."** Mỗi CPU tính riêng, không mượn của nhau (mục 4).
- **"Đặt `sched_rt_runtime_us` bằng -1 cho real-time chuẩn hơn."** Việc đó bỏ lưới an toàn cuối cùng, và tắt luôn kiểm soát nhận task của `SCHED_DEADLINE` (mục 4).
- **"Mức real-time càng cao càng tốt."** Task trên mức 50 vượt qua cả thread ngắt của kernel (mục 6).
- **"Process con của task real-time là process thường."** Nó kế thừa policy, trừ khi bật reset-on-fork (mục 5).

## 9. Tóm tắt nhanh (cheat sheet)

- **Mức**: `rt_priority` từ 1 tới 99, `prio` của kernel bằng 99 trừ nó. Số `rt_priority` lớn là ưu tiên cao.
- **Chọn task**: bit 1 đầu tiên của bitmap 101 bit, rồi task đầu danh sách. Thời gian chọn không phụ thuộc số task.
- **Xếp hàng**: thức dậy thì xuống cuối, bị lấy CPU thì vẫn đứng đầu, yield hay hết lượt RR thì xuống cuối.
- **FIFO**: không có lượt. **RR**: lượt 100 ms tính bằng tick, `kernel.sched_rr_timeslice_ms`.
- **Lấy CPU**: chỉ khi mức cao hơn hẳn task đang chạy.
- **Throttling**: 950 ms trong mỗi 1 s cho mỗi CPU, đặt bằng `kernel.sched_rt_runtime_us` và `kernel.sched_rt_period_us`. Thời gian của `SCHED_DEADLINE` cũng tính vào đây.
- **An toàn**: việc ngắn có điểm ngủ, mức dưới 50, reset-on-fork, `RLIMIT_RTTIME`.
- **Lệnh**: `chrt -f 50 cmd`, `chrt -r 10 cmd`, `chrt -p PID`, `ps -eLo cls,rtprio,comm`.

## 10. Nguồn tham khảo

- Linux man-pages - [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html) - luật của `SCHED_FIFO`, `SCHED_RR` và `SCHED_RESET_ON_FORK`.
- Linux man-pages - [`getrlimit(2)`](https://man7.org/linux/man-pages/man2/getrlimit.2.html) - `RLIMIT_RTPRIO` và `RLIMIT_RTTIME`.
- Linux kernel - [*Real-Time group scheduling*](https://docs.kernel.org/scheduler/sched-rt-group.html) - `sched_rt_runtime_us`, `sched_rt_period_us` và lý do giữ 5% cho task thường.
- Linux kernel `v6.8` - [`kernel/sched/rt.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/rt.c?h=v6.8) - hàng đợi theo mức, lượt RR, throttling.
- Linux kernel `v6.8` - [`include/linux/sched/rt.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/include/linux/sched/rt.h?h=v6.8#n57) - `RR_TIMESLICE`.
- systemd - [`systemd.exec(5)`](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html) - `CPUSchedulingPolicy=`, `CPUSchedulingPriority=`, `CPUSchedulingResetOnFork=`.
