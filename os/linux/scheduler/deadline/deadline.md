# SCHED_DEADLINE

> Note này đọc sau mục 4 của [scheduler.md](../scheduler.md) và note [real-time](../rt/rt.md). `SCHED_DEADLINE` là policy mạnh nhất mà user space dùng được, đứng trên cả FIFO 99. Task không khai báo mức ưu tiên mà khai báo ba khoảng thời gian: runtime, deadline và period. Điều đáng ngạc nhiên nhất: trên x86, runtime 10 ms không phải 10 ms thời gian thật. Kernel trừ runtime theo tần số CPU, nên khi CPU chạy chậm, task được chạy lâu gấp đôi.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic` (bản 6.8.12 cộng bản vá Ubuntu), `CONFIG_HZ=1000`, glibc 2.35, gcc 11.4. CPU là Intel Core Ultra 7 165H, 22 luồng, governor `powersave` của `intel_pstate`. Các chương trình cần root. Mã nguồn trích từ kernel `v6.8`.

## 1. Ý chính cần nắm

**`SCHED_DEADLINE`** là policy của lớp deadline. Mỗi task xin một lượng CPU (runtime) trong mỗi chu kỳ (period), và lượng đó phải được cấp xong trước một thời hạn (deadline) tính từ đầu chu kỳ.

> Kernel chỉ nhận task mới khi tổng phần CPU đã hứa không vượt 95% số CPU. Khi chạy, task có deadline tuyệt đối sớm nhất được chọn trước (EDF). Task dùng hết runtime bị chặn tới chu kỳ sau (CBS), nên nó không lấn được phần của task khác.

- **Là gì**: lập lịch theo thời hạn, gồm ba phần: kiểm soát nhận task, EDF (Earliest Deadline First) và CBS (Constant Bandwidth Server).
- **Để làm gì**: bảo đảm việc định kỳ, như xử lý một khung hình hay một vòng điều khiển, nhận đủ CPU trước thời hạn, và cô lập các việc đó với nhau.
- **Vì sao cần hiểu**: tham số sai bị từ chối ngay bằng `EINVAL`, `EBUSY` hay `EPERM`. Task deadline còn có những giới hạn lạ: không ghim được vào một CPU, không `fork()` được, và runtime đo theo tần số CPU.

## 2. Tham số

Task đặt policy bằng system call `sched_setattr()` với `struct sched_attr`, ba khoảng thời gian tính bằng ns ([`types.h`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/include/uapi/linux/sched/types.h?h=v6.8#n101) dòng 101-113). Từ đó kernel tính hai tỉ số:

$$\mathrm{bandwidth} = \frac{\mathrm{runtime}}{\mathrm{period}} \qquad \mathrm{density} = \frac{\mathrm{runtime}}{\mathrm{deadline}}$$

Kernel kiểm tham số trước mọi thứ khác ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n3053) dòng 3053-3085):

<div align="center">

| Điều kiện | Sai thì |
|:---|:---|
| runtime ≤ deadline ≤ period, period 0 nghĩa là bằng deadline | `EINVAL` |
| deadline khác 0, runtime từ 1024 ns trở lên | `EINVAL` |
| period từ 100 µs tới 4194304 µs, đặt bằng `kernel.sched_deadline_period_min_us` và `_max_us` | `EINVAL` |
| `sched_priority` bằng 0 | `EINVAL` |
| Có `CAP_SYS_NICE` | `EPERM` |
| Tổng bandwidth sau khi thêm không vượt giới hạn (mục 5) | `EBUSY` |

</div>

glibc 2.35 không có hàm bọc `sched_setattr()`. Chương trình phải tự khai báo struct và gọi `syscall(SYS_sched_setattr, ...)`, như hai chương trình ở mục 4 và 5. Từ dòng lệnh thì dùng `chrt`:

```bash
# runtime 10 ms, deadline and period 100 ms; chrt from util-linux 2.37 needs the priority 0
sudo chrt -d --sched-runtime 10000000 --sched-deadline 100000000 --sched-period 100000000 0 ./job
```

## 3. EDF và CBS

Hình dưới chạy hai task deadline cùng một task thường trên một CPU. Task A xin 10 ms mỗi 40 ms, task B xin 25 ms mỗi 100 ms:

<p align="center">
  <img src="images/edf_cbs.svg" alt="Dòng thời gian 0 tới 120 ms: A chạy 10 ms rồi bị chặn tới period sau, B chạy 25 ms rồi bị chặn tới 100 ms, task thường chạy trong các khoảng trống">
</p>

**EDF.** Các task deadline nằm trong một cây đỏ đen sắp theo deadline tuyệt đối, và task ngoài cùng bên trái được chọn ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n2075) dòng 2075-2083). Task vừa thức có deadline sớm hơn task đang chạy thì lấy CPU ngay. Trên nhiều CPU, kernel dùng EDF toàn cục: các CPU đẩy và kéo task deadline qua lại để task có deadline sớm nhất luôn được chạy.

**CBS.** Mỗi task có một ngân sách runtime cho chu kỳ hiện tại. Ngân sách giảm khi task chạy. Hết ngân sách thì task bị chặn (throttled), và một hrtimer sẽ nạp lại ngân sách ở đầu chu kỳ sau. Task chạy lố một chút trước khi tick bắt được sẽ trả phần lố đó bằng ngân sách của chu kỳ sau ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n854) dòng 854-857):

```c
	while (dl_se->runtime <= 0) {
		dl_se->deadline += pi_of(dl_se)->dl_period;
		dl_se->runtime += pi_of(dl_se)->dl_runtime;
	}
```

**Thức dậy.** Task deadline ngủ rồi thức có thể còn ngân sách cũ. Kernel chỉ cho giữ ngân sách đó nếu dùng nó trước deadline cũ không vượt bandwidth đã xin ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n1016) dòng 1016-1027). Nếu vượt, task nhận chu kỳ mới: deadline bằng thời điểm hiện tại cộng `dl_deadline`, ngân sách đầy. Ví dụ với runtime 10 ms, period 100 ms, task ngủ lúc 5 ms với 5 ms ngân sách và deadline 100:

<div align="center">

| Thức dậy lúc | Ngân sách chia thời gian còn lại | So với 10/100 | Kết quả |
|:---|---:|:---|:---|
| 40 ms | 5 / 60 = 0.083 | Không vượt | Giữ deadline 100, ngân sách 5 ms |
| 60 ms | 5 / 40 = 0.125 | Vượt | Deadline mới 160, ngân sách 10 ms |

</div>

Quy tắc này chặn một mánh: ngủ để dồn ngân sách, rồi thức dậy sát deadline và chạy liền một mạch, lấn sang phần của task khác.

## 4. Runtime tính theo tần số CPU

Mỗi lần tính giờ, kernel không trừ thẳng thời gian đã chạy vào ngân sách. Nó nhân thời gian đó với tần số hiện tại của CPU chia cho tần số tham chiếu, rồi với capacity của CPU ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n1346) dòng 1346-1357):

```c
	if (unlikely(dl_se->flags & SCHED_FLAG_RECLAIM)) {
		scaled_delta_exec = grub_reclaim(delta_exec, rq, dl_se);
	} else {
		int cpu = cpu_of(rq);
		unsigned long scale_freq = arch_scale_freq_capacity(cpu);
		unsigned long scale_cpu = arch_scale_cpu_capacity(cpu);

		scaled_delta_exec = cap_scale(delta_exec, scale_freq);
		scaled_delta_exec = cap_scale(scaled_delta_exec, scale_cpu);
	}

	dl_se->runtime -= scaled_delta_exec;
```

Runtime vì vậy là lượng việc làm được ở tần số tham chiếu, không phải thời gian thật. [Commit đưa vào cách tính này](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=07881166a892fa4908ac4924660a7793f75d6544) có từ Linux 4.16.

Chương trình dưới đây tự chuyển thành task deadline với runtime 10 ms, deadline và period 100 ms, rồi quay vòng 3 giây. Nó in từng lượt chạy, phần CPU nhận được, và tốc độ vòng lặp so với một lần chạy tham chiếu 0.5 giây ngay trước đó. Chế độ `busy` chạy thêm hai vòng `SCHED_IDLE` trên hai luồng của cùng core, để core luôn bận và giữ tần số cao. Trước đó, chương trình thử luôn các luật về CPU affinity của mục 6:

<details>
<summary>Code</summary>

```cpp
// Turn this process into a SCHED_DEADLINE task with runtime 10 ms and
// deadline = period = 100 ms, spin for 3 s, and print the turns it got,
// its CPU share, and how fast its loop ran compared with a 0.5 s reference
// run just before. Mode "busy" also keeps both threads of the core busy
// with SCHED_IDLE loops. The program first tries the affinity rules.
// Usage: ./dl_run CPU alone|busy   (needs root)
// Build: g++ -std=c++17 -O2 -Wall -o dl_run dl_run.cpp
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sched.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

// Same layout as the first version of the kernel's struct sched_attr
struct dl_attr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime_ns, deadline_ns, period_ns;
};

static const char *set_deadline(double runtime_ms, double deadline_ms, double period_ms)
{
    dl_attr attr = {sizeof attr, SCHED_DEADLINE, 0, 0, 0, uint64_t(runtime_ms * 1e6), uint64_t(deadline_ms * 1e6),
                    uint64_t(period_ms * 1e6)};
    if (syscall(SYS_sched_setattr, 0, &attr, 0) == 0)
        return "ok";
    return strerrorname_np(errno);
}

static double now_ms(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// Fork a SCHED_IDLE loop pinned to one CPU; it yields to every other task
static pid_t spawn_idle_loop(int cpu)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    alarm(20);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    sched_param param = {0};
    sched_setscheduler(0, SCHED_IDLE, &param);
    volatile unsigned long spins = 0;
    for (;;)
        spins = spins + 1;
}

// The two hardware threads of the core that holds cpu, from sysfs
static void core_threads(int cpu, int out[2])
{
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
    out[0] = out[1] = cpu;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d%*c%d", &out[0], &out[1]) < 1)
            out[0] = out[1] = cpu;
        fclose(f);
    }
}

int main(int argc, char **argv)
{
    int cpu = argc > 1 ? atoi(argv[1]) : 7;
    bool busy = argc > 2 && strcmp(argv[2], "busy") == 0;
    cpu_set_t all, one;
    sched_getaffinity(0, sizeof all, &all);
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    sched_setaffinity(0, sizeof one, &one);

    long iterations = 0;
    double cpu_start = now_ms(CLOCK_THREAD_CPUTIME_ID);
    double stop = now_ms(CLOCK_MONOTONIC) + 500;
    while (now_ms(CLOCK_MONOTONIC) < stop)
        ++iterations;
    double reference = iterations / (now_ms(CLOCK_THREAD_CPUTIME_ID) - cpu_start);

    pid_t loops[2] = {0, 0};
    if (busy) {
        int threads[2];
        core_threads(cpu, threads);
        loops[0] = spawn_idle_loop(threads[0]);
        loops[1] = spawn_idle_loop(threads[1]);
    }
    printf("mode %s, reference %.0f loop iterations per CPU ms\n", busy ? "busy" : "alone", reference);
    printf("SCHED_DEADLINE while pinned to cpu %d: %s\n", cpu, set_deadline(10, 100, 100));
    sched_setaffinity(0, sizeof all, &all);
    printf("SCHED_DEADLINE with all CPUs allowed: %s\n", set_deadline(10, 100, 100));
    printf("pin the SCHED_DEADLINE task to cpu %d: %s\n", cpu,
           sched_setaffinity(0, sizeof one, &one) == 0 ? "ok" : strerrorname_np(errno));

    struct turn {
        double from_ms, len_ms;
        int cpu;
    } turns[6];
    int count = 0;
    iterations = 0;
    cpu_start = now_ms(CLOCK_THREAD_CPUTIME_ID);
    double t0 = now_ms(CLOCK_MONOTONIC);
    double from = t0;
    double last = t0;
    int on_cpu = sched_getcpu();
    while (last - t0 < 3000) {
        double t = now_ms(CLOCK_MONOTONIC);
        ++iterations;
        if (t - last > 1) {
            if (count < 6)
                turns[count] = {from - t0, last - from, on_cpu};
            ++count;
            on_cpu = sched_getcpu();
            from = t;
        }
        last = t;
    }
    double used = now_ms(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
    printf("3000 ms: cpu %.1f ms (%.1f%%), %d turns, loop speed %.2f of the reference\n", used, used / 30, count + 1,
           iterations / used / reference);
    for (int i = 0; i < count && i < 6; ++i)
        printf("turn %d: from %6.1f ms for %4.1f ms on cpu %d\n", i + 1, turns[i].from_ms, turns[i].len_ms, turns[i].cpu);
    printf("runtime 20 ms with deadline 10 ms: %s\n", set_deadline(20, 10, 100));
    for (pid_t p : loops) {
        if (p > 0) {
            kill(p, SIGKILL);
            waitpid(p, nullptr, 0);
        }
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o dl_run dl_run.cpp
sudo ./dl_run 7 alone
# -> mode alone, reference 56116 loop iterations per CPU ms
# -> SCHED_DEADLINE while pinned to cpu 7: EPERM
# -> SCHED_DEADLINE with all CPUs allowed: ok
# -> pin the SCHED_DEADLINE task to cpu 7: EBUSY
# -> 3000 ms: cpu 667.9 ms (22.3%), 31 turns, loop speed 0.47 of the reference
# -> turn 1: from    0.0 ms for 11.6 ms on cpu 7
# -> turn 2: from  100.0 ms for 16.5 ms on cpu 6
# -> turn 3: from  200.0 ms for 23.5 ms on cpu 7
# -> turn 4: from  300.2 ms for 22.3 ms on cpu 6
# -> turn 5: from  400.2 ms for 23.3 ms on cpu 7
# -> turn 6: from  500.0 ms for 22.5 ms on cpu 6
# -> runtime 20 ms with deadline 10 ms: EINVAL
sudo ./dl_run 7 busy
# -> mode busy, reference 55585 loop iterations per CPU ms
# -> SCHED_DEADLINE while pinned to cpu 7: EPERM
# -> SCHED_DEADLINE with all CPUs allowed: ok
# -> pin the SCHED_DEADLINE task to cpu 7: EBUSY
# -> 3000 ms: cpu 333.5 ms (11.1%), 31 turns, loop speed 0.68 of the reference
# -> turn 1: from    0.0 ms for 11.3 ms on cpu 7
# -> turn 2: from  100.0 ms for 11.3 ms on cpu 6
# -> turn 3: from  200.0 ms for 10.3 ms on cpu 7
# -> turn 4: from  300.0 ms for 11.3 ms on cpu 6
# -> turn 5: from  400.0 ms for 11.3 ms on cpu 7
# -> turn 6: from  500.0 ms for 11.3 ms on cpu 6
# -> runtime 20 ms with deadline 10 ms: EINVAL
```

</details>

<div align="center">

| Chế độ | Lượt chạy | Phần CPU | Tốc độ vòng lặp |
|:---|---:|---:|---:|
| Core rảnh ngoài task deadline | 22-23 ms | 22.3% | 0.47 |
| Core luôn bận | 10-11 ms | 11.1% | 0.68 |

</div>

Khi core rảnh 80% thời gian, CPU chạy ở tần số thấp, chỉ khoảng 0.47 lần tần số lúc chạy tham chiếu. Ngân sách 10 ms vì vậy bị trừ chậm hơn hai lần, và task được chạy khoảng 22 ms mỗi chu kỳ. Khi core luôn bận, tần số lên cao và lượt chạy về gần 10 ms. Ở chế độ này vòng lặp chỉ đạt 0.68 vì luồng anh em trên cùng core chia tài nguyên với nó. Phép tính runtime không xét tới việc đó.

> Đặt runtime theo thời gian đo ở tần số tối đa của CPU. Task sẽ nhận đủ lượng việc đó dù CPU đang chạy chậm. Đổi lại, thời gian thật của mỗi lượt thay đổi theo tần số, và phần CPU đo bằng `top` có thể gấp đôi bandwidth đã xin.

## 5. Kiểm soát nhận task

Kernel giữ tổng bandwidth của mọi task deadline trong một root domain, thường là cả máy. Giới hạn mỗi CPU lấy từ hai sysctl của real-time ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n517) dòng 517-525), dạng số nguyên với $2^{20}$ là một CPU:

$$\mathrm{bw} = \frac{\mathrm{sched\_rt\_runtime\_us} \cdot 2^{20}}{\mathrm{sched\_rt\_period\_us}} = \frac{950000 \cdot 2^{20}}{1000000} = 996147$$

Task mới bị từ chối bằng `EBUSY` khi tổng bandwidth sau khi thêm vượt giới hạn mỗi CPU nhân số CPU ([`deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8#n239) dòng 239-244). Chương trình dưới đây sinh từng task deadline 10 ms mỗi 100 ms cho tới khi bị từ chối. Mỗi task ngủ trong `pause()`, nên nó giữ phần đã xin mà không dùng CPU:

<details>
<summary>Code</summary>

```cpp
// Start SCHED_DEADLINE tasks with runtime 10 ms and deadline = period =
// 100 ms, one process each, until the kernel refuses one. Each task sleeps
// in pause(), so it reserves bandwidth without using CPU. Print the root
// domain's limit and reserved bandwidth from /sys/kernel/debug/sched/debug
// (1048576 = one whole CPU), then kill every task. Needs root.
// Build: g++ -std=c++17 -O2 -Wall -o dl_admit dl_admit.cpp
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sched.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

struct dl_attr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime_ns, deadline_ns, period_ns;
};

// First "dl_bw->bw" (limit) and "dl_bw->total_bw" (reserved) of the debug file
static void read_bandwidth(long long *limit, long long *reserved)
{
    char line[256];
    *limit = *reserved = -1;
    FILE *f = fopen("/sys/kernel/debug/sched/debug", "r");
    while (f && fgets(line, sizeof line, f) && *reserved < 0) {
        if (strstr(line, ".dl_bw->bw "))
            sscanf(strchr(line, ':') + 1, "%lld", limit);
        if (strstr(line, ".dl_bw->total_bw "))
            sscanf(strchr(line, ':') + 1, "%lld", reserved);
    }
    if (f)
        fclose(f);
}

// Fork a task that switches to SCHED_DEADLINE, reports the errno, then sleeps
static pid_t start_task(int *err)
{
    int fd[2];
    if (pipe(fd) != 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        alarm(60);
        dl_attr attr = {sizeof attr, SCHED_DEADLINE, 0, 0, 0, 10000000, 100000000, 100000000};
        int e = syscall(SYS_sched_setattr, 0, &attr, 0) == 0 ? 0 : errno;
        if (write(fd[1], &e, sizeof e) != sizeof e)
            _exit(1);
        pause();
        _exit(0);
    }
    if (read(fd[0], err, sizeof *err) != sizeof *err)
        *err = -1;
    close(fd[0]);
    close(fd[1]);
    return pid;
}

int main()
{
    long long limit, reserved;
    read_bandwidth(&limit, &reserved);
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    printf("%ld CPUs, limit %lld per CPU, %lld in total, reserved %lld\n", cpus, limit, limit * cpus, reserved);
    std::vector<pid_t> tasks;
    for (int k = 1; k <= 300; ++k) {
        int err = 0;
        pid_t pid = start_task(&err);
        if (pid < 0)
            break;
        tasks.push_back(pid);
        if (err != 0 || k <= 2 || k % 50 == 0 || k == 209) {
            read_bandwidth(&limit, &reserved);
            printf("task %3d: %s, reserved %lld\n", k, err ? strerrorname_np(err) : "ok", reserved);
        }
        if (err != 0)
            break;
    }
    for (pid_t p : tasks)
        kill(p, SIGKILL);
    for (pid_t p : tasks)
        waitpid(p, nullptr, 0);
    read_bandwidth(&limit, &reserved);
    printf("after the tasks exit: reserved %lld\n", reserved);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o dl_admit dl_admit.cpp
sudo ./dl_admit
# -> 22 CPUs, limit 996147 per CPU, 21915234 in total, reserved 0
# -> task   1: ok, reserved 104857
# -> task   2: ok, reserved 209714
# -> task  50: ok, reserved 5242850
# -> task 100: ok, reserved 10485700
# -> task 150: ok, reserved 15728550
# -> task 200: ok, reserved 20971400
# -> task 209: ok, reserved 21915113
# -> task 210: EBUSY, reserved 21915113
# -> after the tasks exit: reserved 0
```

</details>

Mỗi task chiếm 104857, tức $10/100 \cdot 2^{20}$. 209 task chiếm 21915113, vừa dưới giới hạn 21915234 của 22 CPU. Task thứ 210 bị `EBUSY`. Phần đã xin được trả lại khi task thoát.

Ba điều cần nhớ về kiểm soát nhận task:

- **Task ngủ vẫn giữ phần đã xin.** Kiểm soát tính trên bandwidth đã hứa, không tính trên CPU đang dùng.
- **Một task không xin được quá một CPU**, vì runtime không được lớn hơn period.
- **Đủ bandwidth chưa chắc kịp mọi deadline.** Trên nhiều CPU, EDF toàn cục với tổng bandwidth dưới số CPU chỉ bảo đảm task thường không bị đói, và độ trễ so với deadline có giới hạn trên ([`sched-deadline.rst`](https://docs.kernel.org/scheduler/sched-deadline.html) mục 3.3).

## 6. Giới hạn của task deadline

- **Không ghim được vào một CPU.** Đặt `SCHED_DEADLINE` cho task đang ghim CPU thì nhận `EPERM`. Ghim task đã là deadline thì nhận `EBUSY`, như output ở mục 4. Kernel đòi affinity phủ cả root domain để giữ đúng phép tính nhận task ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7805) dòng 7805-7820). Muốn ghim thì phải tách CPU thành root domain riêng bằng cpuset.
- **Không `fork()` được.** Task con của task deadline cũng là task deadline, và kernel trả `EAGAIN` để không phá phép tính nhận task ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n4786) dòng 4786-4791). `pthread_create()` cũng vậy. Cờ `SCHED_FLAG_RESET_ON_FORK` cho task con quay về `SCHED_OTHER`.
- **Luôn cần `CAP_SYS_NICE`.** `RLIMIT_RTPRIO` không có tác dụng với policy này ([`core.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c?h=v6.8#n7648) dòng 7648-7655).
- **Nằm trong ngân sách của RT throttling.** Thời gian chạy của task deadline được cộng vào `rt_time`, cùng với task FIFO và RR ([real-time](../rt/rt.md), mục 4).
- **`sched_yield()` bỏ phần ngân sách còn lại.** Task chờ tới chu kỳ sau mới chạy tiếp.

## 7. Chọn giữa deadline và FIFO

<div align="center">

| Điểm | `SCHED_FIFO` | `SCHED_DEADLINE` |
|:---|:---|:---|
| Khai báo | Một mức ưu tiên | runtime, deadline, period |
| Thứ tự chạy | Mức cao nhất trước | Deadline tuyệt đối sớm nhất trước |
| Task chạy quá dự kiến | Chiếm CPU tới khi throttling chặn | Bị chặn ngay khi hết runtime |
| Nhận task | Không kiểm | Từ chối khi vượt 95% số CPU |
| Quyền | `CAP_SYS_NICE` hoặc `RLIMIT_RTPRIO` | Luôn `CAP_SYS_NICE` |
| Ghim CPU, `fork()` | Được | Không, trừ khi tách root domain hay bật reset-on-fork |

</div>

`SCHED_DEADLINE` hợp với việc định kỳ có thời lượng biết trước, khi cần cô lập các việc với nhau. `SCHED_FIFO` đơn giản hơn cho việc ngắn, do sự kiện kích hoạt, cần chạy ngay.

## 8. Sai lầm thường gặp

- **"Runtime 10 ms là 10 ms thời gian thật."** Kernel trừ runtime theo tần số CPU. Khi CPU chạy chậm, task được chạy lâu hơn, trên máy đo là 22 ms mỗi chu kỳ (mục 4).
- **"Ghim task deadline bằng `taskset`."** Kernel trả `EPERM` hay `EBUSY` (mục 6).
- **"Task deadline đang ngủ không chiếm gì."** Phần bandwidth đã xin vẫn được giữ (mục 5).
- **"Task deadline gọi `fork()` hay tạo thread như thường."** Kernel trả `EAGAIN`, trừ khi bật reset-on-fork (mục 6).
- **"Tổng bandwidth dưới giới hạn thì mọi deadline đều kịp."** Trên nhiều CPU, kernel chỉ bảo đảm độ trễ có giới hạn (mục 5).
- **"Task deadline nằm ngoài RT throttling."** Thời gian của nó tính chung với FIFO và RR (mục 6).
- **"Ngủ để dồn ngân sách rồi chạy một mạch."** Quy tắc lúc thức dậy cấp chu kỳ mới thay vì cho dùng ngân sách cũ (mục 3).

## 9. Tóm tắt nhanh (cheat sheet)

- **Tham số**: runtime ≤ deadline ≤ period, period từ 100 µs tới khoảng 4.19 s, runtime từ 1024 ns. Gọi qua `syscall(SYS_sched_setattr)` hoặc `chrt -d`.
- **EDF**: deadline tuyệt đối sớm nhất chạy trước, toàn cục trên mọi CPU.
- **CBS**: hết runtime thì bị chặn tới đầu chu kỳ sau. Chạy lố thì trả bằng ngân sách sau.
- **Thức dậy**: giữ ngân sách cũ chỉ khi không vượt bandwidth đã xin, ngược lại nhận chu kỳ mới.
- **Runtime**: trừ theo tần số và capacity của CPU, tức là lượng việc ở tần số tham chiếu.
- **Nhận task**: tổng runtime/period không vượt 95% số CPU. Mỗi CPU 996147 trên $2^{20}$. Vượt thì `EBUSY`.
- **Giới hạn**: không ghim CPU, không `fork()`, luôn cần `CAP_SYS_NICE`, tính chung ngân sách RT throttling.

## 10. Nguồn tham khảo

- Linux kernel - [*Deadline Task Scheduling*](https://docs.kernel.org/scheduler/sched-deadline.html) - CBS, EDF, kiểm soát nhận task, giới hạn trên nhiều CPU.
- Linux man-pages - [`sched_setattr(2)`](https://man7.org/linux/man-pages/man2/sched_setattr.2.html) và [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html) - `struct sched_attr` và luật của `SCHED_DEADLINE`.
- Luca Abeni, Giorgio Buttazzo - [*Integrating Multimedia Applications in Hard Real-Time Systems*](http://retis.sssup.it/~giorgio/paps/1998/rtss98-cbs.pdf) (RTSS 1998) - bài báo gốc của CBS.
- Linux kernel `v6.8` - [`kernel/sched/deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/deadline.c?h=v6.8) - kiểm tham số, CBS, runtime theo tần số, kiểm soát nhận task.
- Juri Lelli - commit [07881166a892](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=07881166a892fa4908ac4924660a7793f75d6544) *sched/deadline: Make bandwidth enforcement scale-invariant* (4.16) - runtime tính theo tần số và capacity.
