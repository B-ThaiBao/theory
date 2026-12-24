# cgroup (Control Groups)

> Note này đọc sau [process.md](../../../multithread/process/process.md). Ở đó process là "cái hộp chứa tài nguyên". Ở đây ta lên thêm một tầng: ai quyết định một nhóm process được dùng bao nhiêu tài nguyên. Điều đáng ngạc nhiên nhất: giới hạn áp lên tổng của cả nhóm, và process không trốn ra được, kể cả khi `setsid` hay daemonize. Một ngưỡng tưởng là mềm như `memory.high` lại có thể làm cả nhóm đứng yên mãi mà không ai bị giết.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic`, systemd 249, cgroup v2, gcc 11.4. Lab memory và pids chạy bằng user thường trong scope `systemd-run --user`, vì user manager được giao (delegate) hai controller này. Lab cpu và io chạy trong scope hệ thống qua `sudo`. Code MDD được chép nguyên file vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

**cgroup (control group)** là cơ chế của kernel để gom các process thành nhóm, rồi đo và giới hạn tài nguyên của cả nhóm: RAM, CPU, disk I/O, số task.

> `nice` và `ulimit` gắn lên từng process. cgroup là cái hộp chứa process. Hộp có trần, và process bên trong không tự trèo ra được.

- **Là gì**: một nhóm có tên, tồn tại độc lập với process, hiện ra dưới dạng một thư mục trong `/sys/fs/cgroup`. Ghi PID vào file `cgroup.procs` là đưa process vào nhóm.
- **Để làm gì**: đặt trần cho cả nhóm (`memory.max`, `cpu.max`, `io.max`, `pids.max`) và đo mức dùng thật (`memory.current`, `cpu.stat`, PSI).
- **Vì sao mạnh hơn `nice` và `ulimit`**: giới hạn áp lên tổng của nhóm, và process không trốn ra được. `fork`, `setsid` hay daemonize đều vẫn nằm trong nhóm.

cgroup là một nửa của công nghệ container. Nửa còn lại là namespace (mục 13).

## 2. Bài toán giới hạn nhóm process

Một service quét virus sinh nhiều process con để chạy engine. Yêu cầu là cả cụm không được dùng quá 8 GB RAM và không được làm đơ giao diện. Các công cụ cũ đều không đáp ứng được:

<div align="center">

| Cách thử | Kết quả | Vì sao không đủ |
|:---|:---|:---|
| `ulimit -v 8G` (RLIMIT_AS) cho process cha | Mỗi process con cũng được 8 GB, 10 process con dùng tới 80 GB | `RLIMIT_*` là giới hạn của từng process, không có khái niệm tổng của nhóm |
| `nice` | Chỉ đổi thứ tự CPU, không đụng tới RAM hay disk I/O | Kể cả với CPU, `nice` so process với process: service 20 process vẫn lấn service 1 process |
| Tự duyệt `/proc` rồi cộng RSS | Đếm sai và mất dấu | Process sinh ra và chết giữa hai lần đọc, process daemonize đổi cha, shared memory bị đếm hai lần |

</div>

> Ba thất bại trên quy về một thiếu sót: kernel không có khái niệm "nhóm process" để tính tổng. cgroup sinh ra để lấp chỗ đó.

## 3. Mô hình nhóm process

cgroup là một cái hộp tồn tại độc lập, không phải quan hệ cha con. Hiểu nhầm phổ biến nhất là "cgroup giới hạn một process và các process con của nó":

<div align="center">

| Hiểu sai | Đúng |
|:---|:---|
| cgroup gắn vào process cha | cgroup tồn tại độc lập, process được đưa vào |
| Process con bị giới hạn vì là con | Process con bị giới hạn vì `fork()` mặc định đặt nó vào cgroup của cha |
| Không đổi được | Ghi PID vào `cgroup.procs` của nhóm khác là chuyển nhóm, nếu có quyền |

</div>

```bash
# Create a group: it is just a directory
mkdir /sys/fs/cgroup/myapp

# Move a running process into the group
echo 1234 > /sys/fs/cgroup/myapp/cgroup.procs

# List the processes in the group
cat /sys/fs/cgroup/myapp/cgroup.procs
```

Process trong cùng nhóm không cần có quan hệ gì với nhau. Ba process không liên quan có thể dùng chung một trần RAM.

Điểm mạnh thật sự là process không trốn ra được. Lệnh dưới đây chạy một shell trong scope `lab-escape`. Shell đó daemonize một `sleep`: tạo session mới bằng `setsid`, chạy `sleep` nền, rồi thoát để `sleep` mồ côi:

<details>
<summary>Output</summary>

```bash
systemd-run --user --scope -q --unit=lab-escape sh -c '
setsid sh -c "sleep 31 & echo \$! > pid"; sleep 0.5; p=$(cat pid)
echo "shell: sid $(ps -o sid= -p $$ | tr -d " ") cgroup $(basename $(cut -d: -f3 /proc/$$/cgroup))"
echo "sleep: sid $(ps -o sid= -p $p | tr -d " ") parent $(ps -o comm= -p $(ps -o ppid= -p $p)) cgroup $(basename $(cut -d: -f3 /proc/$p/cgroup))"
kill $p'
# -> shell: sid 448421 cgroup lab-escape.scope
# -> sleep: sid 448439 parent systemd cgroup lab-escape.scope
```

</details>

`sleep` đã sang session khác, cha của nó giờ là `systemd`, nhưng nó vẫn nằm trong `lab-escape.scope`. Ngược lại, `nice` là thuộc tính riêng của từng process: process tự gọi `setpriority()` để đổi được, và process con sửa giá trị của nó không ảnh hưởng tới cha.

> Vì process không trốn được, systemd bỏ PID file và dùng cgroup để theo dõi service. Trước cgroup, không có cách đáng tin để biết mọi process thuộc một service: daemon fork hai lần là mất dấu. Với cgroup, chỉ cần đọc `cgroup.procs`.

## 4. Cây cgroup

cgroup v2 mount tại `/sys/fs/cgroup` dưới dạng một filesystem riêng. Mỗi thư mục là một cgroup, và tạo cgroup chỉ là `mkdir`. Hình dưới là cây quen thuộc trên một máy dùng systemd:

<p align="center">
  <img src="images/cgroup_tree.svg" alt="Cây cgroup: gốc, init.scope, system.slice chứa các service, user.slice chứa user slice, session scope và user manager">
</p>

Vài file có ở mọi cgroup:

<div align="center">

| File | Ý nghĩa |
|:---|:---|
| `cgroup.procs` | Danh sách PID trong cgroup. Ghi PID vào là chuyển process vào |
| `cgroup.controllers` | Controller mà cgroup này được phép dùng, do cha quyết định |
| `cgroup.subtree_control` | Controller mà cgroup này bật cho các con (`+memory`, `-cpu`) |
| `cgroup.events` | `populated 0` hay `1`: còn process nào không |
| `cgroup.stat` | `nr_descendants`, `nr_dying_descendants` |
| `cgroup.kill` | Ghi `1` để giết cả cây con, từ kernel 5.14 |
| `cgroup.freeze` | Ghi `1` để đóng băng mọi process trong cây, từ kernel 5.2 |

</div>

Hai quy tắc dễ vấp:

**Con không bao giờ vượt cha.** Nếu `system.slice` có `memory.max = 4G` còn `nginx.service` có `memory.max = 8G`, nginx vẫn chỉ được 4G. Trần thực tế là giá trị nhỏ nhất trên cả đường đi từ gốc xuống.

**Không có process ở nút trong (no internal processes).** Một cgroup không phải gốc không được vừa chứa process vừa bật controller kiểu domain (như `memory`) cho các con. Process chỉ nằm ở lá. Lệnh dưới đây tạo một scope có quyền tự quản cây con (`Delegate=yes`), rồi thử bật `memory` cho con hai lần:

<details>
<summary>Output</summary>

```bash
systemd-run --user --scope -q -p Delegate=yes bash -c '
cg=/sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)
mkdir $cg/leaf
echo +memory > $cg/cgroup.subtree_control
echo $$ > $cg/leaf/cgroup.procs
echo +memory > $cg/cgroup.subtree_control && cat $cg/cgroup.subtree_control'
# -> /usr/bin/bash: line 4: echo: write error: Device or resource busy
# -> memory
```

</details>

Lần đầu thất bại với `EBUSY`, vì shell vẫn nằm ở chính scope đó. Chuyển shell xuống lá `leaf` rồi thì lần thứ hai thành công. Đây là lý do systemd luôn dựng cấu trúc slice rồi service, không đặt process thẳng vào slice.

## 5. Các controller

`memory` chỉ là một trong nhiều controller:

<div align="center">

| Controller | Kiểm soát | File chính | Directive của systemd |
|:---|:---|:---|:---|
| `memory` | RAM, swap, page cache | `memory.max`, `memory.high` | `MemoryMax=`, `MemoryHigh=` |
| `cpu` | Thời gian CPU | `cpu.weight`, `cpu.max` | `CPUWeight=`, `CPUQuota=` |
| `io` | Băng thông đĩa | `io.max`, `io.weight` | `IOReadBandwidthMax=`, `IOWeight=` |
| `pids` | Số task | `pids.max` | `TasksMax=` |
| `cpuset` | Ghim vào CPU hay NUMA node | `cpuset.cpus`, `cpuset.mems` | `AllowedCPUs=` |
| `hugetlb` | Huge page | `hugetlb.*.max` | Không có |
| `rdma` | Tài nguyên RDMA | `rdma.max` | Không có |
| `misc` | Tài nguyên đếm được khác | `misc.max` | Không có |

</div>

Controller phải được bật từ cha xuống thì con mới dùng được:

```bash
# Enable memory and cpu for the children of this cgroup
echo "+memory +cpu" > /sys/fs/cgroup/myapp/cgroup.subtree_control
```

## 6. Controller memory

### 6.1. Bốn ngưỡng

Controller memory có hai ngưỡng bảo vệ và hai ngưỡng giới hạn:

<p align="center">
  <img src="images/memory_thresholds.svg" alt="Trục mức dùng RAM với memory.min, memory.low bảo vệ, memory.high phanh và memory.max là tường">
</p>

<div align="center">

| File | Loại | Khi chạm ngưỡng |
|:---|:---|:---|
| `memory.min` | Bảo vệ cứng | Kernel không bao giờ lấy lại RAM của nhóm xuống dưới mức này |
| `memory.low` | Bảo vệ mềm | Chỉ lấy lại khi không còn lựa chọn nào khác |
| `memory.high` | Giới hạn mềm | Throttle và ép reclaim, không giết process nào |
| `memory.max` | Giới hạn cứng | Reclaim không đủ thì OOM kill ngay trong nhóm |

</div>

### 6.2. Giới hạn memory.max

Chạm `memory.max` thì kernel chỉ chọn nạn nhân trong nhóm, không chọn trên toàn máy. Đây là điểm giá trị nhất của controller memory. Chương trình dưới đây xin RAM từng bước 16 MiB, ghi vào từng trang để RAM thật sự được dùng, và in thời gian của mỗi bước:

<details>
<summary>Code</summary>

```cpp
// Allocate memory in 16 MiB steps and touch every page, printing how long
// each step took. Under memory.high the steps slow down; under memory.max
// the kernel kills the process.
// Build: g++ -std=c++17 -O2 -Wall -o eat eat.cpp
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char **argv)
{
    int total = argc > 1 ? atoi(argv[1]) : 160;
    const int step = 16;
    auto last = std::chrono::steady_clock::now();
    for (int done = step; done <= total; done += step) {
        char *p = static_cast<char *>(malloc(step << 20));
        memset(p, 1, step << 20);  // touch every page so it really uses RAM
        auto now = std::chrono::steady_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count();
        printf("%4d MiB  step %5lld ms\n", done, static_cast<long long>(ms));
        fflush(stdout);
        last = now;
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o eat eat.cpp
systemd-run --user --scope -q -p MemoryMax=64M -p MemorySwapMax=0 bash -c '
./eat 160; echo "exit $?"
cat /sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)/memory.events'
# ->   16 MiB  step     8 ms
# ->   32 MiB  step     6 ms
# ->   48 MiB  step     5 ms
# -> /usr/bin/bash: line 2: 448475 Killed                  ./eat 160
# -> exit 137
# -> low 0
# -> high 0
# -> max 37
# -> oom 1
# -> oom_kill 1
# -> oom_group_kill 0
```

</details>

Chương trình bị giết khi gần chạm 64 MiB, mã thoát 137 là `SIGKILL`. Shell `bash` cùng nhóm vẫn sống và in được `memory.events`. Phần còn lại của máy không hề hay biết. Một service ngốn RAM giờ chỉ tự làm hại nó, không làm sập cả máy.

Trong nhóm, kernel vẫn chọn nạn nhân theo `oom_score_adj` (thang `-1000` tới `1000`), nên vẫn điều khiển được process nào chết trước. Đặt `memory.oom.group = 1` thì luật đổi: kernel giết cả nhóm cùng lúc. Cách này hợp với các process phụ thuộc nhau, khi mất một process là cả cụm hỏng.

### 6.3. Ngưỡng memory.high

`memory.high` là phanh, không phải tường. Khi nhóm vượt ngưỡng, kernel làm hai việc và không giết process nào:

- Ép reclaim trực tiếp ngay trong task đang xin RAM: task phải tự dọn trang trước khi được cấp thêm.
- Cho task ngủ một khoảng phạt (allocation stall) tỉ lệ với mức vượt, tối đa khoảng 2 giây mỗi lần.

Cùng chương trình, đặt `memory.high = 64M` và không cho swap:

<details>
<summary>Output</summary>

```bash
systemd-run --user --scope -q -p MemoryHigh=64M -p MemorySwapMax=0 bash -c '
timeout 20 ./eat 112; echo "exit $?"
cg=/sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)
cat $cg/memory.events $cg/memory.pressure'
# ->   16 MiB  step     8 ms
# ->   32 MiB  step     9 ms
# ->   48 MiB  step     7 ms
# ->   64 MiB  step  1161 ms
# -> exit 124
# -> low 0
# -> high 4391
# -> max 0
# -> oom 0
# -> oom_kill 0
# -> oom_group_kill 0
# -> some avg10=47.74 avg60=14.81 avg300=3.43 total=10684954
# -> full avg10=47.74 avg60=14.81 avg300=3.43 total=10684954
```

</details>

Ba bước đầu mất vài mili giây. Bước chạm 64 MiB mất 1161 ms, rồi chương trình không tiến thêm bước nào cho tới khi `timeout` giết nó sau 20 giây (mã 124). `memory.events` ghi 4391 lần chạm `high` nhưng `oom_kill` bằng 0. Nhóm không chết, nó chỉ đứng yên.

> **Cạm bẫy:** nếu working set thật lớn hơn `memory.high` mà không có `memory.max`, nhóm rơi vào thrashing vô hạn. Nó chậm dần mãi mà không ai giết để thoát ra. Đặt `memory.high` thì nên có `memory.max` làm lưới an toàn.

### 6.4. Swap trong cgroup v2

cgroup v2 đếm swap riêng ở `memory.swap.max`. Đây là khác biệt giữa v1 và v2 gây nhầm nhiều nhất:

<div align="center">

| Điểm | cgroup v1 | cgroup v2 |
|:---|:---|:---|
| Cách đếm | `memsw` gộp RAM và swap | Hai counter tách hẳn |
| `memory.max` đếm | Không có file này | Chỉ RAM (anon và page cache) |
| `memory.swap.max` đếm | Không có file này | Chỉ swap |

</div>

Vì vậy `memory.max = 8G` cộng `memory.swap.max = 4G` nghĩa là nhóm được 8G RAM và thêm 4G swap, không phải tổng 8G. Khi swap của nhóm cạn, trang anon không đẩy ra được nữa. Reclaim thất bại, áp lực dồn về `memory.max`, nên OOM đến sớm hơn.

### 6.5. File memory.events

`memory.events` là file chẩn đoán tốt nhất của controller memory. Hai lần đo ở trên cho thấy cách đọc nó:

<div align="center">

| Trường | Đếm gì | `memory.max` (mục 6.2) | `memory.high` (mục 6.3) |
|:---|:---|---:|---:|
| `high` | Số lần vượt `memory.high` và bị throttle | 0 | 4391 |
| `max` | Số lần chạm `memory.max` | 37 | 0 |
| `oom` | Số lần nhóm gặp OOM | 1 | 0 |
| `oom_kill` | Số process bị giết | 1 | 0 |

</div>

- `high` tăng đều còn `oom_kill` bằng 0: nhóm đang thrashing ở ngưỡng mềm, chậm nhưng không chết. Cần tăng `memory.high` hoặc giảm tải.
- `oom_kill` lớn hơn 0: đã có process bị giết. Đối chiếu với log của ứng dụng.

## 7. Controller cpu

Controller cpu có hai cơ chế khác hẳn nhau:

<div align="center">

| File | Kiểu | Ý nghĩa |
|:---|:---|:---|
| `cpu.weight` | Tương đối | Chia CPU theo tỉ lệ khi có tranh chấp. Từ 1 tới 10000, mặc định 100 |
| `cpu.max` | Tuyệt đối | Trần cứng, áp dụng cả khi CPU đang rảnh |

</div>

```bash
# Weight: twice the default share
echo 200 > cpu.weight

# Quota: at most 2 CPUs (200000 us in every 100000 us period)
echo "200000 100000" > cpu.max

# No limit
echo "max 100000" > cpu.max
```

### 7.1. Chia CPU theo nhóm

`cpu.weight` so nhóm với nhóm, còn `nice` so process với process. Chương trình dưới đây quay vòng trên CPU trong một khoảng thời gian, rồi in lượng CPU thật nó nhận được:

<details>
<summary>Code</summary>

```cpp
// Spin on the CPU for a number of seconds of wall time, then print how much
// CPU time this process really got.
// Build: g++ -std=c++17 -O2 -Wall -o burn burn.cpp
#include <cstdio>
#include <cstdlib>
#include <ctime>

static double now(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "burn";
    double secs = argc > 2 ? atof(argv[2]) : 5;
    double start = now(CLOCK_MONOTONIC);
    while (now(CLOCK_MONOTONIC) - start < secs) {
    }
    double cpu = now(CLOCK_PROCESS_CPUTIME_ID);
    printf("%s: cpu %.2f s of %.2f s (%.0f%%)\n", name, cpu, secs, 100 * cpu / secs);
    return 0;
}
```

</details>

Ba lần đo dưới đây đều ghim mọi process vào CPU 16. Nhóm A có 1 process, nhóm B có 4 process:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o burn burn.cpp
taskset -c 16 sudo systemd-run --scope -q --uid=$(id -u) -p CPUWeight=100 ./burn A 5 &
taskset -c 16 sudo systemd-run --scope -q --uid=$(id -u) -p CPUWeight=100 sh -c 'for n in B1 B2 B3 B4; do ./burn $n 5 & done; wait'
wait
# -> A: cpu 2.50 s of 5.00 s (50%)
# -> B1: cpu 0.62 s of 5.00 s (12%)
# -> B2: cpu 0.63 s of 5.00 s (13%)
# -> B3: cpu 0.63 s of 5.00 s (13%)
# -> B4: cpu 0.64 s of 5.00 s (13%)
taskset -c 16 sudo systemd-run --scope -q --uid=$(id -u) sh -c 'for n in A B1 B2 B3 B4; do ./burn $n 5 & done; wait'
# -> A: cpu 1.00 s of 5.00 s (20%)
# -> B3: cpu 1.00 s of 5.00 s (20%)
# -> B1: cpu 1.00 s of 5.00 s (20%)
# -> B2: cpu 1.00 s of 5.00 s (20%)
# -> B4: cpu 1.01 s of 5.00 s (20%)
taskset -c 16 sudo systemd-run --scope -q --uid=$(id -u) -p CPUWeight=100 ./burn A 5 &
taskset -c 16 sudo systemd-run --scope -q --uid=$(id -u) -p CPUWeight=300 sh -c 'for n in B1 B2 B3 B4; do ./burn $n 5 & done; wait'
wait
# -> A: cpu 1.25 s of 5.00 s (25%)
# -> B2: cpu 0.94 s of 5.00 s (19%)
# -> B1: cpu 0.94 s of 5.00 s (19%)
# -> B3: cpu 0.94 s of 5.00 s (19%)
# -> B4: cpu 0.94 s of 5.00 s (19%)
```

</details>

<div align="center">

| Cách chia | A (1 process) | Mỗi process của B | Cả nhóm B |
|:---|---:|---:|---:|
| Hai nhóm, weight 100 và 100 | 50% | 12-13% | 50% |
| Cả năm process trong một nhóm | 20% | 20% | 80% |
| Hai nhóm, weight 100 và 300 | 25% | 19% | 75% |

</div>

Với hai nhóm cùng weight, mỗi nhóm được một nửa CPU, bất kể nhóm có bao nhiêu process. Bốn process của B chia nhau phần của B. Khi mọi process chung một nhóm, kernel chia đều theo process, và B chiếm 80% chỉ vì có nhiều process hơn. Đây là lý do service nên dùng `CPUWeight=` thay vì `Nice=`: chia theo tầng, nên một service không giành được CPU chỉ bằng cách sinh thêm process.

Lab ghim CPU bằng `taskset` đặt ở ngoài `sudo`, để mọi process sinh ra đã ở sẵn CPU 16. Nếu process sinh ở CPU khác rồi mới bị chuyển sang, kernel 6.8 có thể giữ load cũ của nhóm ở CPU cũ, và tỉ lệ đo được lệch hẳn khỏi 50/50 suốt lần đo ([group scheduling](../scheduler/group/group.md), mục 5).

### 7.2. Trần cpu.max

`cpu.max` là trần cứng tính theo chu kỳ, mặc định 100 ms. Đặt `CPUQuota=20%` cho một process quay vòng 3 giây:

<details>
<summary>Output</summary>

```bash
sudo systemd-run --scope -q --uid=$(id -u) -p CPUQuota=20% sh -c '
taskset -c 16 ./burn Q 3
cat /sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)/cpu.stat'
# -> Q: cpu 0.60 s of 3.00 s (20%)
# -> usage_usec 606358
# -> user_usec 601453
# -> system_usec 4905
# -> core_sched.force_idle_usec 0
# -> nr_periods 31
# -> nr_throttled 30
# -> throttled_usec 2398070
# -> nr_bursts 0
# -> burst_usec 0
```

</details>

Process chỉ nhận đúng 20% dù CPU 16 không có ai tranh. Trong 31 chu kỳ thì 30 chu kỳ bị chặn, tổng thời gian bị chặn là 2.4 giây. `nr_throttled` cao là triệu chứng kinh điển của một ứng dụng chậm bất thường trong khi CPU của máy vẫn rảnh.

## 8. Controller io

`nice` chỉ điều tiết CPU, không có tác dụng gì với disk I/O. Một process `nice 19` vẫn có thể đọc đĩa ồ ạt và làm đơ mọi thứ khác. Controller io có các file sau:

<div align="center">

| File | Cơ chế | Yêu cầu |
|:---|:---|:---|
| `io.max` | Trần tuyệt đối (blk-throttle) | Mọi I/O scheduler |
| `io.weight` | Chia theo tỉ lệ | Scheduler BFQ hoặc iocost |
| `io.latency` | Mục tiêu độ trễ | Không có |
| `io.stat` | Số liệu đọc và ghi | Không có |

</div>

Lệnh dưới đây tạo một loop device từ file 256 MiB, rồi đọc 50 MiB trực tiếp (`iflag=direct`) có và không có `IOReadBandwidthMax=`:

<details>
<summary>Output</summary>

```bash
truncate -s 256M disk.img && dev=$(sudo losetup -f --show disk.img) && echo $dev
# -> /dev/loop29
cat /sys/block/$(basename $dev)/queue/scheduler
# -> [none] mq-deadline
sudo systemd-run --scope -q -p "IOReadBandwidthMax=$dev 10M" dd if=$dev of=/dev/null bs=1M count=50 iflag=direct 2>&1 | tail -1
# -> 52428800 bytes (52 MB, 50 MiB) copied, 5.24792 s, 10.0 MB/s
sudo dd if=$dev of=/dev/null bs=1M count=50 iflag=direct 2>&1 | tail -1
# -> 52428800 bytes (52 MB, 50 MiB) copied, 0.0750042 s, 699 MB/s
sudo losetup -d $dev && rm disk.img
```

</details>

`io.max` giữ đúng 10 MB/s, dù scheduler của thiết bị là `none`. Bỏ giới hạn thì cùng lệnh đạt 699 MB/s.

> **Cạm bẫy:** `io.weight`, tức `IOWeight=` của systemd, không có tác dụng gì nếu scheduler là `mq-deadline` hay `none`, và không có cảnh báo nào. Đó lại là mặc định cho NVMe trên nhiều distro. Ổ NVMe của máy đo cũng vậy: `cat /sys/block/nvme0n1/queue/scheduler` in ra `[none] mq-deadline`. Muốn `io.weight` có tác dụng thì đổi sang `bfq`, hoặc cấu hình iocost. `io.max` thì luôn có tác dụng.

## 9. Controller pids

Controller `pids` giới hạn số task, nên chặn được fork bomb. Đây là controller rẻ nhất, hiệu quả nhất, và hay bị quên nhất. Chương trình dưới đây fork các process con ngủ chờ, dừng ở lần fork lỗi đầu tiên, rồi in các bộ đếm pids của nhóm:

<details>
<summary>Code</summary>

```cpp
// Fork children that sleep until killed, stopping at the first fork error,
// then print the pids counters of this process's cgroup.
// Build: g++ -std=c++17 -O2 -Wall -o forks forks.cpp
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static std::string cgroup_dir()
{
    std::ifstream f("/proc/self/cgroup");
    std::string line;
    std::getline(f, line);  // "0::/user.slice/..."
    return "/sys/fs/cgroup" + line.substr(3);
}

int main(int argc, char **argv)
{
    int want = argc > 1 ? atoi(argv[1]) : 20;
    std::vector<pid_t> kids;
    for (int i = 1; i <= want; ++i) {
        pid_t pid = fork();
        if (pid == 0) {
            pause();
            _exit(0);
        }
        if (pid < 0) {
            printf("fork %d failed: %s\n", i, strerror(errno));
            break;
        }
        kids.push_back(pid);
    }
    printf("children running: %zu\n", kids.size());
    std::string dir = cgroup_dir();
    for (const char *name : {"pids.max", "pids.current", "pids.events"}) {
        std::ifstream f(dir + "/" + name);
        std::string line;
        while (std::getline(f, line))
            printf("%s: %s\n", name, line.c_str());
    }
    for (pid_t pid : kids)
        kill(pid, SIGKILL);
    for (pid_t pid : kids)
        waitpid(pid, nullptr, 0);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -o forks forks.cpp
systemd-run --user --scope -q -p TasksMax=10 ./forks 20
# -> fork 10 failed: Resource temporarily unavailable
# -> children running: 9
# -> pids.max: 10
# -> pids.current: 10
# -> pids.events: max 1
```

</details>

Chín process con cộng chính chương trình là đủ 10 task. Lần fork thứ 10 nhận `EAGAIN`, và `pids.events` đếm một lần chạm trần.

Fork bomb làm sập máy không phải vì hết RAM mà vì hết PID và hết chỗ trong bảng process. `pids.max` chặn đứng chuyện đó. systemd đặt `TasksMax=` mặc định cho mọi service bằng 15% của giá trị nhỏ nhất giữa `kernel.pid_max` và `kernel.threads-max`:

```bash
systemctl show -p DefaultTasksMax && cat /proc/sys/kernel/threads-max
# -> DefaultTasksMax=37622
# -> 250815
```

37622 đúng bằng 15% của 250815. Vì vậy trên distro hiện đại, fork bomb thường chỉ làm hỏng session của user chứ không làm sập máy.

## 10. cgroup v1 và v2

<div align="center">

| Điểm | v1 (legacy) | v2 (unified) |
|:---|:---|:---|
| Cấu trúc | Nhiều cây riêng, mỗi controller một cây | Một cây duy nhất |
| Đường dẫn | `/sys/fs/cgroup/memory/`, `/sys/fs/cgroup/cpu/` | `/sys/fs/cgroup/` |
| Đặt process | Phải đưa vào từng cây | Đưa vào một lần |
| Swap | `memory.memsw.*`, gộp RAM và swap | `memory.swap.*`, tách riêng |
| Giới hạn mềm | `memory.soft_limit_in_bytes`, gần như vô dụng | `memory.high`, hiệu quả |
| PSI | Không có | Có |
| Thread | Đưa từng thread vào được | Mặc định theo process |

</div>

v1 bị thay vì mỗi controller một cây. Cùng một process có thể nằm ở `/memory/A/` nhưng lại ở `/cpu/B/`, nên các controller không phối hợp được, và việc quản lý rất rối.

Kiểm tra phiên bản đang chạy:

```bash
stat -fc %T /sys/fs/cgroup
# -> cgroup2fs
```

`cgroup2fs` là v2 thuần, còn `tmpfs` là v1 hoặc chế độ lai. v2 là mặc định từ Fedora 31, Ubuntu 21.10, Debian 11, RHEL 9 và Arch. Tham số boot `systemd.unified_cgroup_hierarchy=1` ép dùng v2, `=0` để quay về v1.

> **Cạm bẫy:** trên v1, systemd bỏ qua mà không báo lỗi các directive chỉ có ở v2 như `MemoryHigh=` và `MemorySwapMax=`. Không cảnh báo, không lỗi, giới hạn tưởng đã đặt thật ra không tồn tại. Luôn kiểm chứng bằng `systemctl show`, đừng tin file unit.

## 11. PSI (Pressure Stall Information)

Mỗi cgroup v2 có sẵn số liệu PSI, kể cả khi không đặt giới hạn nào. PSI đo phần thời gian các task phải đứng chờ một tài nguyên. Lần đo `memory.high` ở mục 6.3 cho:

```bash
cat memory.pressure
# -> some avg10=47.74 avg60=14.81 avg300=3.43 total=10684954
# -> full avg10=47.74 avg60=14.81 avg300=3.43 total=10684954
```

<div align="center">

| Dòng | Ý nghĩa |
|:---|:---|
| `some` | Ít nhất một task đang đứng chờ tài nguyên |
| `full` | Mọi task đều đang đứng chờ, CPU bị lãng phí hoàn toàn |

</div>

Các số là phần trăm thời gian trong 10, 60 và 300 giây gần nhất. Trong 10 giây cuối của lần đo, nhóm đứng chờ RAM 47.74% thời gian. `some` bằng `full` vì nhóm chỉ có một task đang chạy.

PSI tốt hơn "phần trăm RAM đã dùng":

<div align="center">

| Chỉ số | Cho biết | Không cho biết |
|:---|:---|:---|
| RAM đã dùng 95% | Bộ nhớ gần đầy | Đó là page cache lành mạnh hay nhóm sắp chết |
| `memory.pressure` `some` 40% | 40% thời gian có task phải chờ RAM | Không cần đoán: đó là mức chậm thật |

</div>

Ngoài `memory.pressure` còn có `cpu.pressure` và `io.pressure`. Đây là tín hiệu đúng để cảnh báo và tự điều chỉnh. `systemd-oomd` dùng chính PSI để giết service trước khi kernel phải OOM.

## 12. systemd và cgroup

Trên distro hiện đại, gần như không nên `mkdir` trong `/sys/fs/cgroup` bằng tay. systemd sở hữu cây đó, đã đặt mọi process vào cgroup từ lúc boot, và sẽ ghi đè thay đổi tay. Ba loại unit ứng với cgroup:

<div align="center">

| Loại | Là gì | Ví dụ |
|:---|:---|:---|
| `.slice` | Nút gom nhóm, để đặt giới hạn chung | `system.slice`, `user.slice` |
| `.service` | Process do systemd khởi động | `nginx.service` |
| `.scope` | Process do thứ khác tạo, systemd chỉ quản lý | `session-3.scope` |

</div>

Bản đồ directive sang file cgroup:

<div align="center">

| Directive systemd | File cgroup v2 |
|:---|:---|
| `MemoryMax=` | `memory.max` |
| `MemoryHigh=` | `memory.high` |
| `MemoryMin=`, `MemoryLow=` | `memory.min`, `memory.low` |
| `MemorySwapMax=` | `memory.swap.max` |
| `CPUWeight=` | `cpu.weight` |
| `CPUQuota=` | `cpu.max` |
| `IOWeight=` | `io.weight` |
| `TasksMax=` | `pids.max` |
| `AllowedCPUs=` | `cpuset.cpus` |
| `OOMPolicy=kill` | `memory.oom.group = 1` |

</div>

Đặt directive nào thì systemd tự bật accounting tương ứng.

> `OOMPolicy=` là ngoại lệ đáng nhớ: nó không phải cgroup. Nó là chính sách của systemd cho câu hỏi "có process bị OOM kill thì làm gì với unit". `continue` cho unit chạy tiếp. `stop`, mặc định, dừng sạch unit. `kill` giết cả cgroup, và chỉ giá trị này mới tương ứng với `memory.oom.group`.

Các lệnh hay dùng:

```bash
systemd-cgls                                            # show the cgroup tree
systemd-cgtop                                           # top, per cgroup
systemctl show foo -p MemoryMax -p CPUQuota -p TasksMax
systemctl set-property foo MemoryMax=2G                 # add --runtime to not persist
systemd-run --scope -p MemoryMax=1G -- ./myprogram      # run one command in a new cgroup
```

`Delegate=yes` giao hẳn cây con cho service tự quản lý. Container runtime như Docker hay Podman dùng nó để tự tạo cgroup cho container mà systemd không đụng vào. Lab ở mục 4 dùng chính directive này.

## 13. cgroup và namespace

Hai thứ này hay bị gộp làm một vì container dùng cả hai, nhưng chúng giải hai bài toán khác nhau:

<div align="center">

| Điểm | cgroup | namespace |
|:---|:---|:---|
| Trả lời | Được dùng bao nhiêu | Nhìn thấy cái gì |
| Kiểm soát | RAM, CPU, I/O, số task | PID, network, mount, hostname, user |
| Vượt giới hạn thì sao | Bị throttle hoặc bị giết | Đơn giản là không thấy |

</div>

Một container ghép namespace để cô lập tầm nhìn, cgroup để giới hạn tài nguyên, cùng `pivot_root`, [capabilities](../capabilities/capabilities.md) và seccomp. Các loại namespace gồm `mnt`, `pid`, `net`, `ipc`, `uts`, `user`, `time` và `cgroup`. Namespace `cgroup` làm process trong container thấy cgroup của nó như là gốc, thay vì thấy đường dẫn thật.

Nói ngắn gọn: namespace làm process tưởng nó ở một mình, còn cgroup làm nó thật sự không lấn được ai. Thiếu cgroup, một container bị cô lập tầm nhìn hoàn toàn vẫn có thể dùng hết RAM của host.

## 14. Ứng dụng trong MDD

### 14.1. Giới hạn RAM cho MD Core

**Bài toán.** Trên MDD, service `ometascan` (MD Core) sinh một process cho mỗi engine. Lúc quét, các engine cùng lúc có thể dùng gần hết RAM của máy. UI của MDD chạy trên cùng máy và không được phép bị đơ hay bị giết. Máy chạy MDD có từ vài GB tới vài chục GB RAM.

**Cách làm.** Lúc boot, [`mdd-init.sh`](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L64-L105) sửa unit `ometascan.service` theo tổng RAM:

<div align="center">

| Directive | RAM tới 12 GiB | RAM trên 12 GiB |
|:---|:---|:---|
| `MemoryHigh=` | 70% RAM | Không đặt |
| `MemoryMax=` | `infinity` | 80% RAM |
| `MemorySwapMax=` | `infinity` | 12 GiB |
| `OOMPolicy=` | `continue` | `continue` |

</div>

- **Máy RAM thấp** chỉ có phanh mềm, không có tường cứng. Engine chậm lại khi nhóm vượt 70% RAM, nhưng không bao giờ bị giết vì một trần nhân tạo.
- **Máy RAM cao** có đủ RAM dư để đặt tường ở 80%. Chạm tường thì kernel OOM kill ngay trong nhóm của Core, không đụng tới UI.
- **`OOMPolicy=continue`** giữ service sống khi kernel giết một engine. Với mặc định `stop`, systemd dừng cả service khoảng 2 phút. Mọi file gửi tới Core trong lúc đó bị báo lỗi dịch vụ, trong khi Core vốn tự khởi động lại engine chết chỉ trong vòng một giây ([dòng 69-76](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L69-L76)).

### 14.2. Thứ tự chết khi OOM

**Bài toán.** Khi RAM cạn, kernel phải giết một process. Nếu nạn nhân là UI hay chính service Core thì người dùng mất phiên quét.

**Cách làm.** `mdd-init.sh` đặt `OOMScoreAdjust=400` cho `ometascan.service` ([dòng 107-113](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L107-L113)). Các engine là process con của Core nên thừa hưởng giá trị này. Electron tự đặt `oom_score_adj` 200 và 300 cho process con của nó:

<div align="center">

| Process | `oom_score_adj` | Thứ tự bị chọn |
|:---|---:|:---|
| Engine (`engineprocess`) | 400 | Trước tiên, vì dùng nhiều RAM nhất trong nhóm 400 |
| `ometascan` | 400 | Sau engine |
| Process con của Electron | 200, 300 | Sau Core |
| UI chính của MDD | 0 | Sau cùng |

</div>

Ba cơ chế phối hợp mà không thay thế nhau: cgroup đặt trần RAM cho cả nhóm Core, `oom_score_adj` xếp thứ tự chết, còn `OOMPolicy=` quyết định service sống hay dừng sau mỗi lần OOM kill.

## 15. Thực hành nhanh

```bash
# 1. Which cgroup a process is in
cat /proc/self/cgroup
cat /proc/1234/cgroup

# 2. A temporary group managed by systemd (preferred over mkdir)
systemd-run --user --scope -p MemoryMax=100M -p MemorySwapMax=0 -- ./myprogram

# 3. Diagnostics
systemd-cgtop                                    # who uses what
cd /sys/fs/cgroup/system.slice/foo.service/
cat memory.current memory.max memory.events      # memory
cat cpu.stat                                     # nr_throttled
cat io.stat                                      # I/O
cat memory.pressure cpu.pressure io.pressure     # PSI: where the real bottleneck is

# 4. Manual group, only outside the part of the tree systemd owns
mkdir /sys/fs/cgroup/test
echo 100M > /sys/fs/cgroup/test/memory.max
echo $$ > /sys/fs/cgroup/test/cgroup.procs       # move this shell into it
rmdir /sys/fs/cgroup/test                        # only works once the group is empty
```

## 16. Sai lầm thường gặp

- **Tưởng cgroup OOM là system OOM.** Chạm `memory.max` chỉ giết process trong nhóm đó (mục 6.2). Đọc nhầm chỗ này thì sẽ đi tìm nguyên nhân sai hoàn toàn.
- **Tưởng `memory.max` gồm cả swap.** Trên v2 thì không, swap đếm riêng ở `memory.swap.max`. Trên v1 thì có, qua `memsw`. Đây là nguồn nhầm lẫn khi chuyển cấu hình từ v1 sang v2.
- **Đặt `memory.high` mà không có `memory.max`.** Không có lưới an toàn, nhóm có thể đứng yên mãi mà không ai giết để thoát ra (mục 6.3).
- **Dùng `nice` để điều tiết disk I/O.** `nice` chỉ đổi thứ tự CPU. Cần controller io (mục 8).
- **Đặt `IOWeight=` rồi tưởng đã xong.** Nó không có tác dụng nếu scheduler không phải BFQ hay iocost, và không có cảnh báo nào (mục 8).
- **Dùng directive chỉ có ở v2 trên máy v1.** `MemoryHigh=` và `MemorySwapMax=` bị bỏ qua mà không báo lỗi. Luôn kiểm chứng bằng `systemctl show`.
- **`mkdir` trong `/sys/fs/cgroup` ở phần systemd đang quản.** Thay đổi có thể bị ghi đè hay dọn mất bất cứ lúc nào. Dùng `systemd-run`, `systemctl set-property`, hoặc `Delegate=yes`.
- **Quên quy tắc không có process ở nút trong.** Bật controller kiểu domain cho con trong khi nhóm vẫn chứa process sẽ nhận `EBUSY` (mục 4).
- **Tin `ulimit` chặn được cả cụm process.** `RLIMIT_*` áp cho từng process. N process con, mỗi process dưới trần, vẫn làm sập máy được.
- **Chỉ nhìn `memory.current`, bỏ qua `memory.events` và PSI.** Dùng nhiều RAM chưa chắc là có vấn đề. `high` hay `oom_kill` tăng và PSI cao mới là dấu hiệu thật (mục 6.5, 11).

## 17. Tóm tắt nhanh (cheat sheet)

- **Là gì**: cái hộp gom process để đo và giới hạn tài nguyên. Mỗi cgroup là một thư mục trong `/sys/fs/cgroup`. Đưa process vào bằng `echo PID > cgroup.procs`.
- **Mô hình đúng**: process được đưa vào hộp, `fork` chỉ mặc định đặt con cùng hộp với cha. Process không trốn ra được, kể cả khi `setsid` hay daemonize.
- **Không chỉ memory**: `memory`, `cpu`, `io`, `pids`, `cpuset`, `hugetlb`, `rdma`, `misc`.
- **Là cây**: con không vượt cha, process chỉ nằm ở lá.
- **Memory có bốn ngưỡng**: `min` và `low` bảo vệ, `high` là phanh không giết ai, `max` là tường gây OOM trong nhóm. v2 đếm swap riêng.
- **CPU**: `cpu.weight` chia theo tỉ lệ và so nhóm với nhóm, còn `cpu.max` là trần tuyệt đối. Xem `nr_throttled` trong `cpu.stat`.
- **I/O**: `nice` không ảnh hưởng tới disk I/O. `io.max` luôn có tác dụng, `io.weight` cần BFQ hay iocost.
- **Không chỉ giới hạn mà còn đo**: PSI (`*.pressure`) đo thời gian đứng chờ thật, tốt hơn nhiều so với phần trăm RAM đã dùng.
- **systemd là mặt tiền**: slice, service, scope. Dùng `systemctl set-property` và `systemd-run`, đừng `mkdir` tay.
- **cgroup và namespace**: cgroup quyết định dùng bao nhiêu, namespace quyết định thấy gì. Container cần cả hai.
- **Chẩn đoán**: `systemd-cgtop`, `memory.events`, `cpu.stat`, `*.pressure`.

## 18. Nguồn tham khảo

- Linux kernel - [*Control Group v2*](https://docs.kernel.org/admin-guide/cgroup-v2.html) - tài liệu chính thức, đầy đủ nhất. Đọc mục "Memory Interface Files" và "Controlling Controllers".
- Linux man-pages - [`cgroups(7)`](https://man7.org/linux/man-pages/man7/cgroups.7.html) - tổng quan v1 và v2, lịch sử và khác biệt.
- Linux kernel - [*PSI - Pressure Stall Information*](https://docs.kernel.org/accounting/psi.html) - định nghĩa `some`, `full` và cách dùng trigger.
- freedesktop - [`systemd.resource-control(5)`](https://www.freedesktop.org/software/systemd/man/systemd.resource-control.html) - bản đồ đầy đủ từ directive sang file cgroup, kèm ghi chú directive nào chỉ có ở v2.
- freedesktop - [`systemd.slice(5)`](https://www.freedesktop.org/software/systemd/man/systemd.slice.html) và [`systemd.scope(5)`](https://www.freedesktop.org/software/systemd/man/systemd.scope.html) - các loại unit ứng với cgroup.
- systemd - [*Control Group APIs and Delegation*](https://systemd.io/CGROUP_DELEGATION/) - quy tắc ai sở hữu phần nào của cây, và `Delegate=`.
- Meta - [*cgroup2 documentation*](https://facebookmicrosites.github.io/cgroup2/docs/overview) - góc nhìn vận hành ở quy mô lớn, nhất là bảo vệ memory và PSI.
- Linux kernel - [*Memory Resource Controller*](https://docs.kernel.org/admin-guide/cgroup-v1/memory.html) (v1) - tham chiếu khi phải làm việc với hệ thống cũ, nhất là `memsw`.
- Linux man-pages - [`namespaces(7)`](https://man7.org/linux/man-pages/man7/namespaces.7.html) - nửa còn lại của công nghệ container.
