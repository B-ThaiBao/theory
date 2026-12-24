# Producer-consumer (bounded-buffer problem)

> Note này đọc sau [mutex.md](../mutex/mutex.md). Lời giải ở đây dùng condition variable, nhưng chỉ dùng hai thao tác `wait` và `notify`. Cơ chế bên trong của condition variable nằm ở [condition_variable.md](../condition_variable/condition_variable.md). Semaphore và futex chưa có note riêng, hai note đó sẽ nằm ở `multithread/semaphore/` và `multithread/futex/`.
>
> Điều đáng ngạc nhiên nhất: cách producer chờ chỗ trống có thể quyết định tốc độ của cả pipeline. Producer ngủ 100 ms rồi mới nhìn lại hàng đầy thì mỗi lần ngủ chỉ đổ đầy hàng được một lần. Với hàng 200 phần tử và bốn consumer, đo được khoảng 2065 phần tử mỗi giây. Cũng bốn consumer đó làm được khoảng 185000 phần tử mỗi giây khi producer chờ bằng condition variable (mục 7.2).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35 (bản `2.35-0ubuntu3.19`), GCC 11.4 với libstdc++ 11 (x86-64), Boost 1.74, Python 3.10, strace 5.16, CPU Intel Core Ultra 7 165H với 22 CPU (P-core là CPU 0-11). Lab đo thời gian ghim các thread làm việc vào P-core và giữ một file khóa chung bằng `flock` để không chạy chồng lên nhau. Lab Boost.Asio ở mục 8.3 không ghim thread, vì nó chỉ đếm việc và so thời gian hủy pool với độ dài 1 ms của một việc. Mỗi lab in điều kiện đo trong Output: máy cắm sạc hay chạy pin, governor `powersave`, EPP `balance_performance`, tải của máy. Kết luận chỉ đúng cho các điều kiện đó. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code của hai sản phẩm dùng làm ví dụ, MDD (mục 9) và DTK (mục 10), được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng.

## 1. Ý chính cần nắm

**Producer-consumer** là bài toán một hay nhiều thread sinh việc (producer) và một hay nhiều thread làm việc (consumer), nối với nhau qua một bộ đệm (buffer) có sức chứa giới hạn. Producer đặt phần tử vào bộ đệm, consumer lấy phần tử ra và xử lý. Hai bên chạy song song, mỗi bên theo tốc độ của mình.

> Bộ đệm có giới hạn là chỗ hai bên chờ nhau: producer chờ khi bộ đệm đầy, consumer chờ khi bộ đệm rỗng. Lời giải đúng giữ bốn điều. Mỗi phần tử được lấy đúng một lần. Không thread nào ngủ tiếp khi điều nó chờ đã xảy ra. Thread chờ không tốn CPU và thức dậy kịp. Hết việc thì mọi thread dừng được.

Ba điều quan trọng nhất:

- **Là gì**: một hàng đợi có sức chứa `cap`, một mutex bảo vệ hàng đợi, và hai điều kiện chờ là "còn chỗ" và "có phần tử" (mục 2, mục 3). Semaphore giải cùng bài toán bằng hai bộ đếm (mục 4).
- **Để làm gì**: tách việc sinh và việc xử lý ra các thread khác nhau, và giữ bộ nhớ có trần khi bên xử lý chậm hơn. Hàng đầy thì bên sinh phải chờ. Bên sau chặn ngược bên trước như vậy gọi là backpressure (mục 6, mục 8.2).
- **Vì sao phải có giới hạn và hai condition variable**: không có giới hạn thì hàng đợi giữ gần hết dữ liệu đầu vào, 89.9% ở lab của mục 6.1. Dùng một condition variable chung cho hai điều kiện với `notify_one` thì cả ba thread cùng ngủ ở 199-200 trên 200 vòng của lab ở mục 3.3 (`cap` = 1, hai consumer).

## 2. Bài toán

### 2.1. Bộ đệm có giới hạn

OSTEP phát biểu bài toán như sau: một hay nhiều producer sinh phần tử và đặt vào bộ đệm, một hay nhiều consumer lấy phần tử ra và xử lý ([OSTEP chương 30, mục 30.2, trang 6](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)). Dijkstra đã giải bài toán này bằng semaphore trong [EWD123, mục 4.3 "The Bounded Buffer", trang EWD123-39](https://pure.tue.nl/ws/files/4279816/344354178746665.pdf#page=43), và mục 4.1 của note này trình bày lại lời giải đó. Ví dụ quen thuộc nhất là pipe. Kernel giữ bộ đệm, `write` chờ khi bộ đệm đầy, và `read` chờ khi bộ đệm rỗng ([pipe.md mục 2.1](../process/ipc/pipe/pipe.md)).

Bộ đệm thường là một mảng vòng ([ring buffer](ring-buffer/ring-buffer.md)) gồm `cap` ô, kèm ba biến:

<div align="center">

| Biến | Ý nghĩa | Đổi khi |
|:---|:---|:---|
| `tail` | Ô producer ghi tiếp theo | Push: `tail = (tail + 1) % cap` |
| `head` | Ô consumer đọc tiếp theo | Pop: `head = (head + 1) % cap` |
| `count` | Số phần tử đang nằm trong bộ đệm | Push tăng 1, pop giảm 1 |

</div>

`count` không thừa. Khi bộ đệm rỗng và khi bộ đệm đầy, `head` đều bằng `tail`, nên chỉ `count` phân biệt được hai trạng thái này. Lab ở mục 3.1 in ra cả hai lúc đó. Ring buffer còn ba cách khác, đổi cách giữ `head` và `tail` để khỏi cần `count` ([ring-buffer.md mục 2.2](ring-buffer/ring-buffer.md)).

Hình dưới đây là bộ đệm 4 ô đang chứa hai phần tử. Producer ghi vào ô `tail`, consumer đọc ô `head`. Producer chờ trên condition variable `not_full` khi `count == cap`, consumer chờ trên `not_empty` khi `count == 0`:

<p align="center">
  <img src="images/bounded_queue.svg" alt="Bộ đệm vòng 4 ô với head, tail, count, hai producer, ba consumer và hai condition variable">
</p>

### 2.2. Bốn yêu cầu

Lời giải phải giữ bốn yêu cầu. Bảng dưới đây ghi mỗi yêu cầu, điều xảy ra khi thiếu nó, và mục có lab chạy thật lỗi đó:

<div align="center">

| Yêu cầu | Thiếu thì | Mục |
|:---|:---|:---|
| Mỗi phần tử được lấy đúng một lần, `0 <= count <= cap` | `if` thay cho `while` quanh `wait`: mất 204896 giá trị trong 5 lần chạy với 1 producer, 4 consumer, `cap` = 4 | 3.2 |
| Không ngủ tiếp khi điều đang chờ đã xảy ra | Một condition variable chung với `notify_one`: kẹt ở 199-200 trên 200 vòng với `cap` = 1 và hai consumer | 3.3, 7.3 |
| Chờ không tốn CPU, và thức dậy kịp | Spin tốn trọn một CPU, polling mỗi 100 ms trễ trung vị 49.8 ms | 7.1 |
| Dừng được khi hết việc | Không có cờ đóng: 10 trên 10 lần chạy bị treo | 5.1 |

</div>

## 3. Lời giải bằng condition variable

### 3.1. Hàng đợi và ba thao tác

Lời giải chuẩn dùng một mutex `m` và hai condition variable (condvar): `not_full` cho producer, `not_empty` cho consumer. Condvar là hàng chờ của các thread đợi một điều kiện trên dữ liệu do mutex bảo vệ. Điều kiện đó, như "còn chỗ" (`count < cap`) của producer, gọi là vị từ (predicate): thread chỉ đi tiếp khi vị từ đúng. `wait(lk)` unlock mutex và ngủ trong một bước, rồi lock lại mutex trước khi trả về. `notify_one` đánh thức một thread đang chờ, `notify_all` đánh thức tất cả. Không ai chờ thì notify không để lại gì ([condition_variable.md mục 2.2](../condition_variable/condition_variable.md)).

Push và pop như sau:

```cpp
void push(long v) {
    std::unique_lock<std::mutex> lk(m);
    while (count == cap) not_full.wait(lk);   // full: sleep until a pop
    buf[tail] = v;
    tail = (tail + 1) % cap;
    ++count;
    lk.unlock();
    not_empty.notify_one();                   // one new item: wake one consumer
}

bool pop(long& v) {
    std::unique_lock<std::mutex> lk(m);
    while (count == 0 && !closed) not_empty.wait(lk);
    if (count == 0) return false;             // closed and empty: no more items
    v = buf[head];
    head = (head + 1) % cap;
    --count;
    lk.unlock();
    not_full.notify_one();                    // one free slot: wake one producer
    return true;
}
```

Thao tác thứ ba là `close()`. Nó đặt `closed = true` khi giữ mutex, rồi gọi `notify_all` trên cả hai condvar (mục 5.1).

Ba quy tắc làm nên lời giải, mỗi quy tắc có một mục: chờ trong `while` (mục 3.2), mỗi điều kiện một condvar (mục 3.3), đổi `count`, `head`, `tail` khi giữ mutex (mục 3.4). Mục 3.5 thêm một quy tắc về hiệu năng: việc nặng làm ngoài mutex.

Chương trình dưới đây chạy đúng hàng đợi này. Chế độ `trace` ghi mọi thay đổi trạng thái của một lần chạy nhỏ: 1 producer, 2 consumer, `cap` = 2, 8 phần tử, mỗi consumer nghỉ 1 ms sau mỗi lần lấy. Chế độ `run` cho P producer đẩy các giá trị khác nhau và C consumer đánh dấu từng giá trị lấy được, rồi đếm giá trị bị mất và giá trị bị lấy hai lần. Hai biến thể `if` và `while_in` dùng ở mục 3.2. Mỗi tổ hợp (biến thể, P, C, `cap`) chạy 5 lần, mỗi lần 200000 phần tử:

<details>
<summary>Code (queue_check.cpp)</summary>

```cpp
// queue_check.cpp: a bounded queue (ring buffer, one mutex, condition
// variables not_full and not_empty) whose wait is guarded by `while` (the
// classic solution) or by `if` (the bug); `while_in` is `while` with the
// notify moved before the unlock. P producers push distinct values,
// C consumers mark every value they take. One line per run: lost and
// duplicated values, the range of count, and every wait that returned while
// its predicate was still false, split by who took the item or slot first,
// and the wall time of the run in ms.
// `trace` prints every state change of one small run (P=1, C=2, cap=2).
//
// build: g++ -std=c++17 -O2 -Wall -Wextra -pthread queue_check.cpp -o queue_check
// run:   ./queue_check header
//        ./queue_check run while|while_in|if P C cap items run_no
//        ./queue_check trace
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

struct event {
    long seq;
    std::string who, what;
    long count, head, tail, pw, cw;
};

struct queue {
    queue(long cap, bool use_if, bool notify_in, bool trace)
        : buf(cap, -1), unread(cap, 0), cap(cap), use_if(use_if), notify_in(notify_in),
          trace(trace) {}

    std::vector<long> buf;
    std::vector<char> unread;  // slot written and not read yet
    long cap, head = 0, tail = 0, count = 0;
    bool closed = false;
    bool use_if, notify_in, trace;
    std::mutex m;
    std::condition_variable not_full, not_empty;

    // all counters below are changed only under m
    long pw = 0, cw = 0;                      // threads inside wait now
    long wait_f = 0, wait_e = 0;              // waits started
    long woke_f = 0, woke_e = 0;              // waits returned
    long false_f = 0, false_e = 0;            // returned with predicate false
    long ff_new = 0, ff_woken = 0, ff_none = 0;
    long fe_new = 0, fe_woken = 0, fe_none = 0;
    long push_new = 0, push_woken = 0;        // pushes by calls that did not / did wait
    long pop_new = 0, pop_woken = 0;
    long overwrite = 0, stale = 0;            // slot level: wrote unread slot, read empty slot
    long ow_false = 0, st_false = 0;          // of those, steps taken with the predicate false
    long min_count = 0, max_count = 0;
    std::vector<event> log;

    void note(const char* who, const std::string& what) {
        if (trace)
            log.push_back({(long)log.size() + 1, who, what, count, head, tail, pw, cw});
    }

    void track() {
        if (count < min_count) min_count = count;
        if (count > max_count) max_count = count;
    }

    void wait_full(std::unique_lock<std::mutex>& lk, const char* who, bool& waited) {
        long n0 = push_new, w0 = push_woken;
        ++wait_f;
        ++pw;
        note(who, "wait not_full");
        not_full.wait(lk);
        --pw;
        ++woke_f;
        waited = true;
        note(who, "woke");
        if (count >= cap) {
            ++false_f;
            if (push_new != n0) ++ff_new;
            else if (push_woken != w0) ++ff_woken;
            else ++ff_none;
        }
    }

    void wait_empty(std::unique_lock<std::mutex>& lk, const char* who, bool& waited) {
        long n0 = pop_new, w0 = pop_woken;
        ++wait_e;
        ++cw;
        note(who, "wait not_empty");
        not_empty.wait(lk);
        --cw;
        ++woke_e;
        waited = true;
        note(who, "woke");
        if (count <= 0 && !closed) {
            ++false_e;
            if (pop_new != n0) ++fe_new;
            else if (pop_woken != w0) ++fe_woken;
            else ++fe_none;
        }
    }

    void push(long v, const char* who) {
        std::unique_lock<std::mutex> lk(m);
        bool waited = false;
        if (use_if) {
            if (count >= cap) wait_full(lk, who, waited);
        } else {
            while (count == cap) wait_full(lk, who, waited);
        }
        if (unread[tail]) {
            ++overwrite;
            if (count >= cap) ++ow_false;
        }
        buf[tail] = v;
        unread[tail] = 1;
        tail = (tail + 1) % cap;
        ++count;
        if (waited) ++push_woken;
        else ++push_new;
        track();
        note(who, "push " + std::to_string(v));
        if (notify_in) {
            not_empty.notify_one();
            return;
        }
        lk.unlock();
        not_empty.notify_one();
    }

    bool pop(long& v, const char* who) {
        std::unique_lock<std::mutex> lk(m);
        bool waited = false;
        if (use_if) {
            if (count <= 0 && !closed) wait_empty(lk, who, waited);
            if (count <= 0 && closed) {
                note(who, "exit");
                return false;
            }
        } else {
            while (count == 0 && !closed) wait_empty(lk, who, waited);
            if (count == 0) {
                note(who, "exit");
                return false;
            }
        }
        if (!unread[head]) {
            ++stale;
            if (count <= 0) ++st_false;
        }
        v = buf[head];
        unread[head] = 0;
        head = (head + 1) % cap;
        --count;
        if (waited) ++pop_woken;
        else ++pop_new;
        track();
        note(who, "pop " + std::to_string(v));
        if (notify_in) {
            not_full.notify_one();
            return true;
        }
        lk.unlock();
        not_full.notify_one();
        return true;
    }

    void close(const char* who) {
        {
            std::lock_guard<std::mutex> lk(m);
            closed = true;
            note(who, "close");
        }
        not_full.notify_all();
        not_empty.notify_all();
    }
};

// exits the process if the run is not done after 5 s
struct watchdog {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::thread t;

    explicit watchdog(queue& q) {
        t = std::thread([this, &q] {
            std::unique_lock<std::mutex> lk(m);
            if (cv.wait_for(lk, std::chrono::seconds(5), [this] { return done; })) return;
            std::unique_lock<std::mutex> ql(q.m, std::defer_lock);
            for (int i = 0; i < 100 && !ql.try_lock(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (ql.owns_lock())
                std::printf("HANG after 5 s: count=%ld head=%ld tail=%ld closed=%d "
                            "producers_waiting=%ld consumers_waiting=%ld pushes=%ld pops=%ld\n",
                            q.count, q.head, q.tail, (int)q.closed, q.pw, q.cw,
                            q.push_new + q.push_woken, q.pop_new + q.pop_woken);
            else
                std::printf("HANG after 5 s: queue mutex held\n");
            std::fflush(stdout);
            _exit(3);
        });
    }

    void finish() {
        {
            std::lock_guard<std::mutex> lk(m);
            done = true;
        }
        cv.notify_one();
        t.join();
    }
};

static const char* header =
    "variant P C cap run pushed popped once lost dup extra init min max "
    "wait_f wait_e woke_f woke_e false_f false_e ff_new ff_woken ff_none "
    "fe_new fe_woken fe_none overwrite stale ow_false st_false left final ms";

static int run(const char* variant, long np, long nc, long cap, long items, long run_no) {
    queue q(cap, !std::strcmp(variant, "if"), !std::strcmp(variant, "while_in"), false);
    long per = items / np;
    long total = per * np;
    std::vector<std::atomic<int>> taken(total);
    std::atomic<long> init{0};
    watchdog wd(q);
    auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> cons, prods;
    for (long c = 0; c < nc; ++c)
        cons.emplace_back([&] {
            long v;
            while (q.pop(v, nullptr)) {
                if (v < 0) init.fetch_add(1, std::memory_order_relaxed);
                else taken[v].fetch_add(1, std::memory_order_relaxed);
            }
        });
    for (long p = 0; p < np; ++p)
        prods.emplace_back([&, p] {
            for (long i = 0; i < per; ++i) q.push(p * per + i, nullptr);
        });
    for (auto& t : prods) t.join();
    q.close(nullptr);
    for (auto& t : cons) t.join();
    long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0).count();
    wd.finish();

    long once = 0, lost = 0, dup = 0, extra = 0, left = 0;
    for (long v = 0; v < total; ++v) {
        int n = taken[v].load();
        if (n == 0) ++lost;
        else if (n == 1) ++once;
        else {
            ++dup;
            extra += n - 1;
        }
    }
    for (char u : q.unread) left += u;
    std::printf("%s %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld "
                "%ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld\n",
                variant, np, nc, cap, run_no,
                q.push_new + q.push_woken, q.pop_new + q.pop_woken, once, lost, dup, extra,
                init.load(), q.min_count, q.max_count, q.wait_f, q.wait_e, q.woke_f, q.woke_e,
                q.false_f, q.false_e, q.ff_new, q.ff_woken, q.ff_none, q.fe_new, q.fe_woken,
                q.fe_none, q.overwrite, q.stale, q.ow_false, q.st_false, left, q.count, ms);
    return 0;
}

static int trace() {
    queue q(2, false, false, true);
    watchdog wd(q);
    auto consumer = [&](const char* who) {
        long v;
        while (q.pop(v, who)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    std::thread c1(consumer, "C1"), c2(consumer, "C2");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::thread p([&] {
        for (long v = 1; v <= 8; ++v) q.push(v, "P");
    });
    p.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.close("M");
    c1.join();
    c2.join();
    wd.finish();
    std::printf("seq thread event          count head tail p_wait c_wait\n");
    for (const event& e : q.log)
        std::printf("%3ld %-6s %-14s %5ld %4ld %4ld %6ld %6ld\n", e.seq, e.who.c_str(),
                    e.what.c_str(), e.count, e.head, e.tail, e.pw, e.cw);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "header")) {
        std::printf("%s\n", header);
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "trace")) return trace();
    if (argc == 8 && !std::strcmp(argv[1], "run")) {
        return run(argv[2], std::atol(argv[3]), std::atol(argv[4]), std::atol(argv[5]),
                   std::atol(argv[6]), std::atol(argv[7]));
    }
    std::fprintf(stderr, "usage: %s header | trace | run while|while_in|if P C cap items run_no\n", argv[0]);
    return 2;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: 5 runs of every (variant, setting) of queue_check, interleaved,
# 200000 items per run, no work per item; run lines go to runs.txt.
# Correctness counts, not timings: no pinning, no lock.
set -euo pipefail
items=200000
runs=5
echo "ac_online=$(cat /sys/class/power_supply/AC/online) no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo) cpus=$(nproc)"
echo "governor: $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort | uniq -c | xargs)"
echo "epp: $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort | uniq -c | xargs)"
echo "loadavg before: $(cut -d' ' -f1-3 /proc/loadavg)"
./queue_check header | tee runs.txt
for r in $(seq 1 "${runs}"); do
    for v in while while_in if; do
        for s in "1 1 1" "1 4 4" "4 4 16" "4 1 4"; do
            read -r p c cap <<< "${s}"
            ./queue_check run "${v}" "${p}" "${c}" "${cap}" "${items}" "${r}" | tee -a runs.txt
        done
    done
done
echo "all runs: ${SECONDS} s"
echo "loadavg after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: per (variant, setting) the median and min-max of every counter of
# runs.txt, the totals of lost and duplicated values, identity checks, and
# one observed equality of the if runs.
# run: python3 -I sum.py runs.txt
import statistics
import sys

rows = [line.split() for line in open(sys.argv[1])]
names = rows[0]
runs = [dict(zip(names, [r[0]] + [int(x) for x in r[1:]])) for r in rows[1:]]

bad = []
for r in runs:
    checks = {
        "popped == once + dup + extra + init":
            r["popped"] == r["once"] + r["dup"] + r["extra"] + r["init"],
        "lost == overwrite + left": r["lost"] == r["overwrite"] + r["left"],
        "extra + init == stale": r["extra"] + r["init"] == r["stale"],
        "overwrite - stale == final - left":
            r["overwrite"] - r["stale"] == r["final"] - r["left"],
        "wait == woke": r["wait_f"] == r["woke_f"] and r["wait_e"] == r["woke_e"],
    }
    bad += [(r["variant"], r["P"], r["C"], r["cap"], r["run"], k)
            for k, ok in checks.items() if not ok]
print(f"identity checks over {len(runs)} runs: "
      + ("all hold" if not bad else f"{len(bad)} failed"))
for b in bad:
    print("  failed:", *b)
ifs = [r for r in runs if r["variant"] == "if"]
same = sum(r["stale"] == r["ow_false"] + r["st_false"] for r in ifs)
print(f"observed, not an identity: stale == ow_false + st_false in {same} of {len(ifs)} if runs")

settings = []
for r in runs:
    key = (r["P"], r["C"], r["cap"])
    if key not in settings:
        settings.append(key)
counters = names[5:]

for variant in dict.fromkeys(r["variant"] for r in runs):
    groups = {s: [r for r in runs if r["variant"] == variant
                  and (r["P"], r["C"], r["cap"]) == s] for s in settings}
    print()
    print(f"variant={variant}: median [min-max] over runs")
    print(f"{'(P,C,cap)':>10}" + "".join(f"{'(%d,%d,%d)' % s:>24}" for s in settings))
    print(f"{'runs':>10}" + "".join(f"{len(groups[s]):>24}" for s in settings))
    for c in counters:
        cells = []
        for s in settings:
            v = [r[c] for r in groups[s]]
            cells.append(f"{statistics.median(v):g} [{min(v)}-{max(v)}]")
        print(f"{c:>10}" + "".join(f"{x:>24}" for x in cells))
    for c in ("lost", "dup"):
        tot = [sum(r[c] for r in groups[s]) for s in settings]
        print(f"{c + ' sum':>10}" + "".join(f"{t:>24}" for t in tot))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread queue_check.cpp -o queue_check
./queue_check trace
# -> seq thread event          count head tail p_wait c_wait
# ->   1 C1     wait not_empty     0    0    0      0      1
# ->   2 C2     wait not_empty     0    0    0      0      2
# ->   3 P      push 1             1    0    1      0      2
# ->   4 P      push 2             2    0    0      0      2
# ->   5 P      wait not_full      2    0    0      1      2
# ->   6 C2     woke               2    0    0      1      1
# ->   7 C2     pop 1              1    1    0      1      1
# ->   8 C1     woke               1    1    0      1      0
# ->   9 C1     pop 2              0    0    0      1      0
# ->  10 P      woke               0    0    0      0      0
# ->  11 P      push 3             1    0    1      0      0
# ->  12 P      push 4             2    0    0      0      0
# ->  13 P      wait not_full      2    0    0      1      0
# ->  14 C2     pop 3              1    1    0      1      0
# ->  15 P      woke               1    1    0      0      0
# ->  16 P      push 5             2    1    1      0      0
# ->  17 P      wait not_full      2    1    1      1      0
# ->  18 C1     pop 4              1    0    1      1      0
# ->  19 P      woke               1    0    1      0      0
# ->  20 P      push 6             2    0    0      0      0
# ->  21 P      wait not_full      2    0    0      1      0
# ->  22 C2     pop 5              1    1    0      1      0
# ->  23 C1     pop 6              0    0    0      1      0
# ->  24 P      woke               0    0    0      0      0
# ->  25 P      push 7             1    0    1      0      0
# ->  26 P      push 8             2    0    0      0      0
# ->  27 C2     pop 7              1    1    0      0      0
# ->  28 C1     pop 8              0    0    0      0      0
# ->  29 C2     wait not_empty     0    0    0      0      1
# ->  30 C1     wait not_empty     0    0    0      0      2
# ->  31 M      close              0    0    0      0      2
# ->  32 C2     woke               0    0    0      0      1
# ->  33 C2     exit               0    0    0      0      1
# ->  34 C1     woke               0    0    0      0      0
# ->  35 C1     exit               0    0    0      0      0
chmod +x run.sh
./run.sh
# -> ac_online=1 no_turbo=0 cpus=22
# -> governor: 22 powersave
# -> epp: 22 balance_performance
# -> loadavg before: 3.92 3.64 2.94
# -> variant P C cap run pushed popped once lost dup extra init min max wait_f wait_e woke_f woke_e false_f false_e ff_new ff_woken ff_none fe_new fe_woken fe_none overwrite stale ow_false st_false left final ms
# -> while 1 1 1 1 200000 200000 200000 0 0 0 0 0 1 199963 199970 199963 199970 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1097
# -> while 1 4 4 1 200000 200000 200000 0 0 0 0 0 4 12227 172269 12227 172269 138 71235 0 0 138 68321 930 1984 0 0 0 0 0 0 390
# -> while 4 4 16 1 200000 200000 200000 0 0 0 0 0 16 28705 29198 28705 29198 7255 7944 6245 116 894 7154 90 700 0 0 0 0 0 0 190
# -> while 4 1 4 1 200000 200000 200000 0 0 0 0 0 4 169361 9345 169361 9345 69148 146 66077 977 2094 0 0 146 0 0 0 0 0 0 416
# -> while_in 1 1 1 1 200000 200000 200000 0 0 0 0 0 1 199712 199695 199712 199695 0 0 0 0 0 0 0 0 0 0 0 0 0 0 967
# -> while_in 1 4 4 1 200000 200000 200000 0 0 0 0 0 4 31539 107294 31539 107294 0 28907 0 0 0 26674 2233 0 0 0 0 0 0 0 343
# -> while_in 4 4 16 1 200000 200000 200000 0 0 0 0 0 16 16088 11446 16088 11446 1946 1319 1844 102 0 1256 63 0 0 0 0 0 0 0 161
# -> while_in 4 1 4 1 200000 200000 200000 0 0 0 0 0 4 107202 28334 107202 28334 27968 0 25908 2060 0 0 0 0 0 0 0 0 0 0 323
# -> if 1 1 1 1 200000 200000 200000 0 0 0 0 0 1 199932 199963 199932 199963 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1108
# -> if 1 4 4 1 200000 200003 111573 44221 44206 44224 0 -4 5 14176 153185 14176 153185 76 100710 0 0 76 40081 56447 4182 44221 44224 76 44148 0 -3 346
# -> if 4 4 16 1 200000 200002 168646 15773 15581 15774 1 -5 20 31383 24040 31383 24040 11744 9366 5740 5039 965 4151 4406 809 15773 15775 8998 6777 0 -2 199
# -> if 4 1 4 1 200000 200000 124573 37733 37694 37733 0 -1 8 157765 10478 157765 10478 93559 123 34830 54841 3888 0 0 123 37733 37733 37611 122 0 0 385
# -> while 1 1 1 2 200000 200000 200000 0 0 0 0 0 1 199950 199959 199950 199959 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1063
# -> while 1 4 4 2 200000 200000 200000 0 0 0 0 0 4 19351 166145 19351 166145 256 67162 0 0 256 64010 999 2153 0 0 0 0 0 0 372
# -> while 4 4 16 2 200000 200000 200000 0 0 0 0 0 16 31848 22870 31848 22870 8430 5590 7382 90 958 4804 75 711 0 0 0 0 0 0 192
# -> while 4 1 4 2 200000 200000 200000 0 0 0 0 0 4 170012 12129 170012 12129 68878 204 66302 835 1741 0 0 204 0 0 0 0 0 0 400
# -> while_in 1 1 1 2 200000 200000 200000 0 0 0 0 0 1 199986 199986 199986 199986 0 0 0 0 0 0 0 0 0 0 0 0 0 0 822
# -> while_in 1 4 4 2 200000 200000 200000 0 0 0 0 0 4 29787 110718 29787 110718 0 30010 0 0 0 27489 2521 0 0 0 0 0 0 0 349
# -> while_in 4 4 16 2 200000 200000 200000 0 0 0 0 0 16 12735 15858 12735 15858 1404 2024 1347 57 0 1920 104 0 0 0 0 0 0 0 161
# -> while_in 4 1 4 2 200000 200000 200000 0 0 0 0 0 4 101715 28047 101715 28047 25185 0 23419 1766 0 0 0 0 0 0 0 0 0 0 295
# -> if 1 1 1 2 200000 200000 199998 1 1 1 0 0 2 199935 199935 199935 199935 6 0 0 0 6 0 0 0 1 1 1 0 0 0 1021
# -> if 1 4 4 2 200000 200003 129314 35351 35335 35354 0 -4 5 8997 163707 8997 163707 92 108022 0 0 92 30064 74019 3939 35350 35354 92 35262 1 -3 398
# -> if 4 4 16 2 200000 200003 169365 15451 15184 15452 2 -4 20 33091 21172 33091 21172 12542 7797 5820 5718 1004 3705 3379 713 15438 15454 9637 5817 13 -3 191
# -> if 4 1 4 2 200000 200000 150354 24828 24818 24828 0 -1 8 174399 5582 174399 5582 123275 33 20487 99940 2848 0 0 33 24828 24828 24795 33 0 0 397
# -> while 1 1 1 3 200000 200000 200000 0 0 0 0 0 1 199920 199915 199920 199915 4 0 0 0 4 0 0 0 0 0 0 0 0 0 902
# -> while 1 4 4 3 200000 200000 200000 0 0 0 0 0 4 15210 170042 15210 170042 203 69285 0 0 203 66322 1050 1913 0 0 0 0 0 0 403
# -> while 4 4 16 3 200000 200000 200000 0 0 0 0 0 16 31635 20374 31635 20374 8023 4895 6854 116 1053 4148 76 671 0 0 0 0 0 0 199
# -> while 4 1 4 3 200000 200000 200000 0 0 0 0 0 4 169374 22275 169374 22275 71637 118 69224 913 1500 0 0 118 0 0 0 0 0 0 373
# -> while_in 1 1 1 3 200000 200000 200000 0 0 0 0 0 1 199716 199724 199716 199724 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1045
# -> while_in 1 4 4 3 200000 200000 200000 0 0 0 0 0 4 28558 103601 28558 103601 0 25939 0 0 0 24111 1828 0 0 0 0 0 0 0 330
# -> while_in 4 4 16 3 200000 200000 200000 0 0 0 0 0 16 16704 11705 16704 11705 2036 1442 1946 90 0 1396 46 0 0 0 0 0 0 0 170
# -> while_in 4 1 4 3 200000 200000 200000 0 0 0 0 0 4 102026 29041 102026 29041 26027 0 24234 1793 0 0 0 0 0 0 0 0 0 0 321
# -> if 1 1 1 3 200000 200000 199994 3 3 3 0 -1 2 199920 199937 199920 199937 2 1 0 0 2 0 0 1 3 3 2 1 0 0 974
# -> if 1 4 4 3 200000 200003 110279 44875 44846 44878 0 -4 5 14576 146652 14576 146652 131 81386 0 0 131 42168 33524 5694 44875 44878 131 44747 0 -3 350
# -> if 4 4 16 3 200000 200003 166852 16655 16493 16658 0 -4 21 32417 26330 32417 26330 12050 12038 6404 4575 1071 3945 7344 749 16650 16658 9638 7020 5 -3 210
# -> if 4 1 4 3 200000 200000 120029 39996 39975 39996 0 -1 8 152314 13317 152314 13317 87278 48 38117 45671 3490 0 0 48 39996 39996 39948 48 0 0 357
# -> while 1 1 1 4 200000 200000 200000 0 0 0 0 0 1 199955 199971 199955 199971 0 0 0 0 0 0 0 0 0 0 0 0 0 0 953
# -> while 1 4 4 4 200000 200000 200000 0 0 0 0 0 4 21769 167412 21769 167412 189 70760 0 0 189 67944 890 1926 0 0 0 0 0 0 392
# -> while 4 4 16 4 200000 200000 200000 0 0 0 0 0 16 30893 26118 30893 26118 7847 6979 6756 115 976 6198 82 699 0 0 0 0 0 0 195
# -> while 4 1 4 4 200000 200000 200000 0 0 0 0 0 4 167902 17697 167902 17697 69401 120 67291 717 1393 0 0 120 0 0 0 0 0 0 393
# -> while_in 1 1 1 4 200000 200000 200000 0 0 0 0 0 1 199870 199869 199870 199869 0 0 0 0 0 0 0 0 0 0 0 0 0 0 974
# -> while_in 1 4 4 4 200000 200000 200000 0 0 0 0 0 4 30324 101420 30324 101420 0 25801 0 0 0 24000 1801 0 0 0 0 0 0 0 319
# -> while_in 4 4 16 4 200000 200000 200000 0 0 0 0 0 16 17173 11821 17173 11821 2017 1322 1915 102 0 1271 51 0 0 0 0 0 0 0 166
# -> while_in 4 1 4 4 200000 200000 200000 0 0 0 0 0 4 99804 29735 99804 29735 25633 0 23863 1770 0 0 0 0 0 0 0 0 0 0 322
# -> if 1 1 1 4 200000 200000 200000 0 0 0 0 0 1 199962 199969 199962 199969 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1078
# -> if 1 4 4 4 200000 200002 125351 37346 37303 37348 0 -4 6 9823 156717 9823 156717 224 97974 0 0 224 33144 60135 4695 37345 37348 224 37124 1 -2 396
# -> if 4 4 16 4 200000 200003 168059 16098 15843 16101 0 -4 21 32434 21879 32434 21879 12228 7606 5823 5328 1077 4054 2713 839 16095 16101 9687 6414 3 -3 198
# -> if 4 1 4 4 200000 200000 113441 43302 43257 43302 0 -1 8 151541 13524 151541 13524 88964 127 39931 45097 3936 0 0 127 43302 43302 43175 127 0 0 354
# -> while 1 1 1 5 200000 200000 200000 0 0 0 0 0 1 199954 199932 199954 199932 2 0 0 0 2 0 0 0 0 0 0 0 0 0 1041
# -> while 1 4 4 5 200000 200000 200000 0 0 0 0 0 4 14342 175254 14342 175254 156 75185 0 0 156 73229 670 1286 0 0 0 0 0 0 430
# -> while 4 4 16 5 200000 200000 200000 0 0 0 0 0 16 34411 23173 34411 23173 9109 6020 7943 121 1045 5231 63 726 0 0 0 0 0 0 209
# -> while 4 1 4 5 200000 200000 200000 0 0 0 0 0 4 165502 14616 165502 14616 64414 177 62194 662 1558 0 0 177 0 0 0 0 0 0 409
# -> while_in 1 1 1 5 200000 200000 200000 0 0 0 0 0 1 199139 199162 199139 199162 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1109
# -> while_in 1 4 4 5 200000 200000 200000 0 0 0 0 0 4 28640 103298 28640 103298 0 25775 0 0 0 23860 1914 1 0 0 0 0 0 0 325
# -> while_in 4 4 16 5 200000 200000 200000 0 0 0 0 0 16 16277 11461 16277 11461 1928 1252 1831 97 0 1202 50 0 0 0 0 0 0 0 159
# -> while_in 4 1 4 5 200000 200000 200000 0 0 0 0 0 4 103220 26613 103220 26613 25830 0 24089 1741 0 0 0 0 0 0 0 0 0 0 328
# -> if 1 1 1 5 200000 200000 199998 1 1 1 0 -1 1 199902 199923 199902 199923 0 4 0 0 0 0 0 4 1 1 0 1 0 0 999
# -> if 1 4 4 5 200000 200003 113813 43103 43084 43106 0 -4 5 13588 152133 13588 152133 110 90562 0 0 110 42432 44246 3884 43102 43106 110 42996 1 -3 360
# -> if 4 4 16 5 200000 200003 168501 15858 15641 15861 0 -5 21 27524 27642 27524 27642 9134 11342 5374 2858 902 4603 5940 799 15857 15861 8021 7840 1 -3 192
# -> if 4 1 4 5 200000 200000 132354 33838 33808 33838 0 -1 8 161102 7462 161102 7462 98753 111 29392 64822 4539 0 0 111 33838 33838 33727 111 0 0 348
# -> all runs: 29 s
# -> loadavg after: 4.21 3.72 2.98
python3 -I sum.py runs.txt
# -> identity checks over 60 runs: all hold
# -> observed, not an identity: stale == ow_false + st_false in 20 of 20 if runs
# -> 
# -> variant=while: median [min-max] over runs
# ->  (P,C,cap)                 (1,1,1)                 (1,4,4)                (4,4,16)                 (4,1,4)
# ->       runs                       5                       5                       5                       5
# ->     pushed  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->     popped  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->       once  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->       lost                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        dup                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      extra                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->       init                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        min                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        max                 1 [1-1]                 4 [4-4]              16 [16-16]                 4 [4-4]
# ->     wait_f  199954 [199920-199963]     15210 [12227-21769]     31635 [28705-34411]  169361 [165502-170012]
# ->     wait_e  199959 [199915-199971]  170042 [166145-175254]     23173 [20374-29198]      14616 [9345-22275]
# ->     woke_f  199954 [199920-199963]     15210 [12227-21769]     31635 [28705-34411]  169361 [165502-170012]
# ->     woke_e  199959 [199915-199971]  170042 [166145-175254]     23173 [20374-29198]      14616 [9345-22275]
# ->    false_f                 0 [0-4]           189 [138-256]        8023 [7255-9109]     69148 [64414-71637]
# ->    false_e                 0 [0-0]     70760 [67162-75185]        6020 [4895-7944]           146 [118-204]
# ->     ff_new                 0 [0-0]                 0 [0-0]        6854 [6245-7943]     66302 [62194-69224]
# ->   ff_woken                 0 [0-0]                 0 [0-0]            116 [90-121]           835 [662-977]
# ->    ff_none                 0 [0-4]           189 [138-256]          976 [894-1053]        1558 [1393-2094]
# ->     fe_new                 0 [0-0]     67944 [64010-73229]        5231 [4148-7154]                 0 [0-0]
# ->   fe_woken                 0 [0-0]          930 [670-1050]              76 [63-90]                 0 [0-0]
# ->    fe_none                 0 [0-0]        1926 [1286-2153]           700 [671-726]           146 [118-204]
# ->  overwrite                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      stale                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->   ow_false                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->   st_false                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->       left                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      final                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->         ms         1041 [902-1097]           392 [372-430]           195 [190-209]           400 [373-416]
# ->   lost sum                       0                       0                       0                       0
# ->    dup sum                       0                       0                       0                       0
# -> 
# -> variant=while_in: median [min-max] over runs
# ->  (P,C,cap)                 (1,1,1)                 (1,4,4)                (4,4,16)                 (4,1,4)
# ->       runs                       5                       5                       5                       5
# ->     pushed  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->     popped  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->       once  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->       lost                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        dup                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      extra                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->       init                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        min                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->        max                 1 [1-1]                 4 [4-4]              16 [16-16]                 4 [4-4]
# ->     wait_f  199716 [199139-199986]     29787 [28558-31539]     16277 [12735-17173]   102026 [99804-107202]
# ->     wait_e  199724 [199162-199986]  103601 [101420-110718]     11705 [11446-15858]     28334 [26613-29735]
# ->     woke_f  199716 [199139-199986]     29787 [28558-31539]     16277 [12735-17173]   102026 [99804-107202]
# ->     woke_e  199724 [199162-199986]  103601 [101420-110718]     11705 [11446-15858]     28334 [26613-29735]
# ->    false_f                 0 [0-0]                 0 [0-0]        1946 [1404-2036]     25830 [25185-27968]
# ->    false_e                 0 [0-0]     25939 [25775-30010]        1322 [1252-2024]                 0 [0-0]
# ->     ff_new                 0 [0-0]                 0 [0-0]        1844 [1347-1946]     24089 [23419-25908]
# ->   ff_woken                 0 [0-0]                 0 [0-0]             97 [57-102]        1770 [1741-2060]
# ->    ff_none                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->     fe_new                 0 [0-0]     24111 [23860-27489]        1271 [1202-1920]                 0 [0-0]
# ->   fe_woken                 0 [0-0]        1914 [1801-2521]             51 [46-104]                 0 [0-0]
# ->    fe_none                 0 [0-0]                 0 [0-1]                 0 [0-0]                 0 [0-0]
# ->  overwrite                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      stale                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->   ow_false                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->   st_false                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->       left                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->      final                 0 [0-0]                 0 [0-0]                 0 [0-0]                 0 [0-0]
# ->         ms          974 [822-1109]           330 [319-349]           161 [159-170]           322 [295-328]
# ->   lost sum                       0                       0                       0                       0
# ->    dup sum                       0                       0                       0                       0
# -> 
# -> variant=if: median [min-max] over runs
# ->  (P,C,cap)                 (1,1,1)                 (1,4,4)                (4,4,16)                 (4,1,4)
# ->       runs                       5                       5                       5                       5
# ->     pushed  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]  200000 [200000-200000]
# ->     popped  200000 [200000-200000]  200003 [200002-200003]  200003 [200002-200003]  200000 [200000-200000]
# ->       once  199998 [199994-200000]  113813 [110279-129314]  168501 [166852-169365]  124573 [113441-150354]
# ->       lost                 1 [0-3]     43103 [35351-44875]     15858 [15451-16655]     37733 [24828-43302]
# ->        dup                 1 [0-3]     43084 [35335-44846]     15641 [15184-16493]     37694 [24818-43257]
# ->      extra                 1 [0-3]     43106 [35354-44878]     15861 [15452-16658]     37733 [24828-43302]
# ->       init                 0 [0-0]                 0 [0-0]                 0 [0-2]                 0 [0-0]
# ->        min                0 [-1-0]              -4 [-4--4]              -4 [-5--4]              -1 [-1--1]
# ->        max                 1 [1-2]                 5 [5-6]              21 [20-21]                 8 [8-8]
# ->     wait_f  199932 [199902-199962]      13588 [8997-14576]     32417 [27524-33091]  157765 [151541-174399]
# ->     wait_e  199937 [199923-199969]  153185 [146652-163707]     24040 [21172-27642]      10478 [5582-13524]
# ->     woke_f  199932 [199902-199962]      13588 [8997-14576]     32417 [27524-33091]  157765 [151541-174399]
# ->     woke_e  199937 [199923-199969]  153185 [146652-163707]     24040 [21172-27642]      10478 [5582-13524]
# ->    false_f                 0 [0-6]            110 [76-224]      12050 [9134-12542]    93559 [87278-123275]
# ->    false_e                 0 [0-4]    97974 [81386-108022]       9366 [7606-12038]            111 [33-127]
# ->     ff_new                 0 [0-0]                 0 [0-0]        5820 [5374-6404]     34830 [20487-39931]
# ->   ff_woken                 0 [0-0]                 0 [0-0]        5039 [2858-5718]     54841 [45097-99940]
# ->    ff_none                 0 [0-6]            110 [76-224]         1004 [902-1077]        3888 [2848-4539]
# ->     fe_new                 0 [0-0]     40081 [30064-42432]        4054 [3705-4603]                 0 [0-0]
# ->   fe_woken                 0 [0-0]     56447 [33524-74019]        4406 [2713-7344]                 0 [0-0]
# ->    fe_none                 0 [0-4]        4182 [3884-5694]           799 [713-839]            111 [33-127]
# ->  overwrite                 1 [0-3]     43102 [35350-44875]     15857 [15438-16650]     37733 [24828-43302]
# ->      stale                 1 [0-3]     43106 [35354-44878]     15861 [15454-16658]     37733 [24828-43302]
# ->   ow_false                 0 [0-2]            110 [76-224]        9637 [8021-9687]     37611 [24795-43175]
# ->   st_false                 0 [0-1]     42996 [35262-44747]        6777 [5817-7840]            111 [33-127]
# ->       left                 0 [0-0]                 1 [0-1]                3 [0-13]                 0 [0-0]
# ->      final                 0 [0-0]              -3 [-3--2]              -3 [-3--2]                 0 [0-0]
# ->         ms         1021 [974-1108]           360 [346-398]           198 [191-210]           357 [348-397]
# ->   lost sum                       5                  204896                   79835                  179697
# ->    dup sum                       5                  204774                   78742                  179552
```

</details>

Phần `trace` của Output cho thấy trạng thái đổi ra sao. Cột `p_wait` và `c_wait` đếm số producer và consumer đang nằm trong `wait`:

- **Dòng 1-2.** Hàng rỗng, hai consumer chờ trên `not_empty`.
- **Dòng 3-4.** Producer đẩy hai phần tử. `tail` quay về 0, nên lúc hàng đầy `head == tail == 0`, giống hệt lúc hàng rỗng ở dòng 1. Chỉ `count` khác: 2 thay vì 0.
- **Dòng 5.** Producer chờ trên `not_full`. Lúc đó `c_wait` vẫn là 2: hai consumer đã được notify ở dòng 3-4, nhưng chưa lock lại được mutex nên vẫn nằm trong `wait`.
- **Dòng 6-10.** Hai consumer lần lượt lấy mutex, lấy hết hai phần tử. Producer thức khi `count` là 0 và đổ đầy lại ở dòng 11-12.
- **Dòng 29-35.** Hàng rỗng, hai consumer chờ. Main gọi `close` ở dòng 31. Mỗi consumer thức, thấy `closed` và hàng rỗng, rồi thoát.

Trong lần chạy này, mọi lần `woke` đều gặp vị từ đúng. Phần `run` ở mục 3.2 cho thấy điều đó không phải lúc nào cũng xảy ra.

### 3.2. Chờ trong vòng lặp

`wait` trả về không có nghĩa điều kiện đang đúng. OSTEP gọi notify là một gợi ý rằng trạng thái đã đổi: khi thread được đánh thức chạy tới, trạng thái có thể đã đổi lại. Cách hiểu này gọi là ngữ nghĩa Mesa (Mesa semantics). Quy tắc OSTEP rút ra là "always use while loops" ([OSTEP chương 30, trang 9-10](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)). Hoare viết bộ đệm năm 1974 với `if` ([Hoare 1974, mục 4, trang 553](https://pages.cs.wisc.edu/~remzi/Classes/736/Spring2000/Papers/hoare-monitors.pdf#page=5)), vì trong monitor của Hoare thread được signal chạy ngay, trước mọi thread khác. Condvar của POSIX và C++ theo ngữ nghĩa Mesa ([condition_variable.md mục 2.3](../condition_variable/condition_variable.md)).

Với `while`, cả 20 lần chạy của lab ở mục 3.1 đều đúng. Mỗi giá trị trong 200000 giá trị được lấy đúng một lần (`once` là 200000, `lost` và `dup` là 0), và `count` luôn nằm trong `[0, cap]`. Nhưng `wait` vẫn trả về khi vị từ còn sai rất nhiều lần. Bảng dưới đây lấy trung vị của 5 lần chạy:

<div align="center">

| (P, C, `cap`) | Consumer gọi `wait` | Consumer thức khi hàng còn rỗng | Producer gọi `wait` | Producer thức khi hàng còn đầy |
|:---|---:|---:|---:|---:|
| (1, 1, 1) | 199959 | 0 | 199954 | 0 |
| (1, 4, 4) | 170042 | 70760 | 15210 | 189 |
| (4, 4, 16) | 23173 | 6020 | 31635 | 8023 |
| (4, 1, 4) | 14616 | 146 | 169361 | 69148 |

</div>

Trong Output, tiền tố `ff_` là lần producer thức khi hàng còn đầy, `fe_` là lần consumer thức khi hàng còn rỗng. Chương trình chia các lần thức sai theo điều đã xảy ra giữa lúc bắt đầu chờ và lúc thức, nên ba loại dưới đây cộng lại đúng bằng `false_f` và `false_e`:

- **Bị lấy mất (`_new`).** Một phần tử mới đã tới, nhưng một consumer khác, không nằm trong `wait`, lấy nó trước khi consumer được đánh thức lock lại được mutex. Ở (1, 4, 4), lần chạy 4 có 67944 lần như vậy trong 70760 lần consumer thức sai (`fe_new`). Phía producer gặp đúng điều này ở (4, 1, 4): lần chạy 1 có 66077 trong 69148 lần (`ff_new`). [condition_variable.md mục 7.2](../condition_variable/condition_variable.md) gọi hiện tượng này là stolen wakeup.
- **Bị thread vừa thức lấy trước (`_woken`).** Thread lấy trước cũng vừa ra khỏi `wait`. Ví dụ hai consumer cùng ra khỏi `wait` khi hàng chỉ có một phần tử: consumer lock được mutex trước lấy phần tử đó, consumer sau thấy hàng vẫn rỗng. Ở (1, 4, 4), lần chạy 4 có 890 lần như vậy (`fe_woken`).
- **Notify muộn (`_none`).** `notify_one` chạy sau unlock. Giữa unlock và notify của producer, một consumer có thể đã lấy hết phần tử rồi bắt đầu một lần chờ mới. Lệnh notify muộn đánh thức lần chờ mới này, dù từ lúc nó bắt đầu không có push hay pop nào. Ở (1, 4, 4), lần chạy 4 có 1926 lần như vậy (`fe_none`). Phía producer cũng vậy, với unlock và notify của consumer.

Biến thể `while_in` chỉ đổi một chỗ: notify trước unlock. Khi đó `ff_none` là 0 trong cả 20 lần chạy, và `fe_none` là 0 trong 19 lần. Lần còn lại là lần chạy 5 của (1, 4, 4). Ở đó một consumer thức khi từ lúc nó bắt đầu chờ không có push hay pop nào, nên đó không phải stolen wakeup hay notify muộn. Chương trình không dùng `wait_for`, không cancel thread, không gửi signal POSIX, và chỉ gọi `notify_all` lúc đóng hàng, nên các nguồn đó cũng bị loại. Trong bảng của [condition_variable.md mục 7.3](../condition_variable/condition_variable.md), còn lại hai nguồn thức giả của glibc 2.35: waiter trả lại một signal nó nghi đã lấy mất của nhóm mới hơn, và bản vá Ubuntu broadcast mọi waiter. Lab không ghi trạng thái condvar quanh lần thức đó, nên không biết là nguồn nào.

Biến thể `if` chỉ đổi một chữ: `if` thay cho `while`. Thread thức khi vị từ còn sai vẫn đi tiếp. Producer ghi đè một ô chưa ai đọc, consumer đọc lại một ô đã đọc rồi. Kết quả của 5 lần chạy mỗi tổ hợp:

<div align="center">

| (P, C, `cap`) | Giá trị bị mất (tổng 5 lần) | Giá trị bị lấy lặp (tổng 5 lần) | `count` thấp nhất | `count` cao nhất |
|:---|---:|---:|---:|---:|
| (1, 1, 1) | 5 | 5 | -1 | 2 |
| (1, 4, 4) | 204896 | 204774 | -4 | 6 |
| (4, 4, 16) | 79835 | 78742 | -5 | 21 |
| (4, 1, 4) | 179697 | 179552 | -1 | 8 |

</div>

- **Một producer và một consumer cũng hỏng.** Ở (1, 1, 1), lần chạy 2, 3 và 5 mất 1, 3 và 1 giá trị. Không có thread thứ hai cùng vai trò, nên chỉ notify muộn gây ra lần thức sai. Ví dụ: producer đẩy phần tử rồi unlock. Trước khi producer gọi `notify_one`, consumer lấy phần tử đó, gọi pop lần nữa, thấy hàng rỗng và chờ. Lệnh notify muộn đánh thức đúng lần chờ này. Với `if`, consumer đọc ô ở `head` dù hàng rỗng.
- **Một bước sai làm hỏng tiếp các bước sau.** Sau lần hỏng đầu tiên, `count` không còn bằng số ô chưa đọc. Từ đó, bước có vị từ đúng cũng có thể ghi đè hay đọc lặp. Ở (1, 4, 4), chỉ 110 lần producer đi tiếp khi hàng còn đầy, nhưng có 43102 lần ghi đè ô chưa đọc (trung vị).

Các cột còn lại của dòng `if` trong Output ghi dấu vết của những bước sai đó:

<div align="center">

| Cột | Nghĩa |
|:---|:---|
| `popped` | Số lần pop đi tiếp, kể cả lần đọc ô cũ |
| `final` | `count` lúc kết thúc, bằng `pushed - popped` |
| `extra` | Số lần lấy thừa của các giá trị bị lấy lặp |
| `init` | Số lần đọc ô chưa từng được ghi, giữ giá trị khởi tạo -1 |
| `overwrite`, `stale` | Số lần ghi vào ô chưa ai đọc, số lần đọc ô không có giá trị mới |
| `ow_false`, `st_false` | Phần của hai số trên xảy ra khi vị từ còn sai: ghi khi hàng đầy, đọc khi hàng rỗng |
| `left` | Số ô đã ghi mà chưa ai đọc lúc kết thúc |

</div>

Ở (1, 4, 4), `popped` là 200003 so với 200000 lần push (trung vị). Consumer đi tiếp khi hàng rỗng và đọc lại ô cũ, nên số lần pop vượt số lần push, và `final` = 200000 - 200003 = -3. Dòng `identity checks` cho biết năm đẳng thức đúng ở cả 60 lần chạy. Ví dụ `lost == overwrite + left`: giá trị bị mất là giá trị bị ghi đè, hay còn nằm trong hàng lúc kết thúc. `extra + init == stale`: mỗi lần đọc ô cũ trả về một giá trị đã lấy rồi, hay giá trị khởi tạo.

Dòng `observed, not an identity` là một quan hệ thấy được nhưng không được bảo đảm: `stale` bằng `ow_false + st_false` ở cả 20 lần chạy `if`. Đọc khi hàng rỗng là một lần đọc ô cũ ngay. Ghi đè khi hàng đầy làm `count` lớn hơn số ô chưa đọc, nên về sau có một lần đọc ô cũ khi `count` vẫn dương. Không quy tắc nào buộc hai loại này cộng lại đúng bằng `stale`, nên chương trình chỉ in số lần chạy thấy nó đúng.

`while` sửa mọi loại lần thức sai mà không cần biết loại nào. Lần thức sai chỉ tốn một lần kiểm lại vị từ.

### 3.3. Hai condition variable

Mỗi điều kiện chờ cần một condvar riêng. Producer chờ "còn chỗ" trên `not_full`, consumer chờ "có phần tử" trên `not_empty`. Nhờ vậy, khi một consumer lấy phần tử, lệnh `not_full.notify_one()` chỉ có thể đánh thức producer.

Nếu cả hai bên dùng chung một condvar `cv`, `notify_one` có thể đánh thức nhầm thread. OSTEP dựng ca này với 1 producer, 2 consumer và bộ đệm 1 ô, rồi kết luận: "All three threads are left sleeping, a clear bug" ([OSTEP chương 30, trang 11-12](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)). Hình dưới đây là chuỗi sự kiện của lần kẹt đầu tiên trong lab bên dưới, đúng như dòng `last_events` của Output:

<p align="center">
  <img src="images/one_cv_stall.svg" alt="Chuỗi sự kiện khiến producer và hai consumer cùng ngủ trên một condition variable">
</p>

Lệnh `notify_one` của C1 là để đánh thức P, vì C1 vừa tạo ra một chỗ trống. Nhưng cả P và C2 đều đang ngủ trên `cv`, và glibc chọn C2. C2 thấy hàng rỗng nên chờ lại. Không còn ai notify, nên P ngủ mãi dù `count < cap`. Quy tắc khiến glibc chọn C2, và điều kiện để kẹt, nằm sau bảng kết quả của lab dưới đây.

Chương trình dưới đây chạy đúng tình huống đó. Mặc định có 1 producer, 2 consumer, `cap` = 1. Mỗi vòng, producer đẩy 30 phần tử rồi một dấu kết thúc cho mỗi consumer. Mọi lệnh `wait` nằm trong vòng `while`, và mọi lệnh notify chạy khi giữ mutex. Các cấu hình:

- **Biến thể chính.** Chỉ cách notify đổi. `one` dùng một `cv` với `notify_one`. `all` dùng một `cv` với `notify_all`. `two` dùng `not_full` và `not_empty` với `notify_one`. Cả ba chạy thêm với một consumer.
- **Đổi `cap` và số consumer.** `one` chạy thêm với `cap` từ 1 tới 3 và 1 tới 6 consumer, để tìm điều kiện kẹt.
- **Biến thể kiểm soát (control).** Mỗi biến thể thêm vào `two` một kiểu đánh thức thừa của `all`. `two_pw` cho mỗi lần pop đánh thức thêm mọi consumer đang ngủ. `two_pa` cho mỗi lần push đánh thức mọi consumer đang ngủ. `two_both` làm cả hai, nên nó chỉ khác `all` ở chỗ producer ngủ trên condvar riêng.

Khi giữ mutex, chương trình đọc trạng thái condvar của glibc 2.35 trong `pthread_cond_t`: vị trí mỗi waiter lấy trong bộ đếm `__wseq`, khoảng của nhóm G1, và mỗi lệnh `notify_one` gửi signal cho G1 hay đổi G2 thành G1. Nó còn đếm số lần gọi `wait` của từng vai, và số lần push hay pop đi qua ngay ở lần kiểm đầu (`push_no_wait`, `pop_no_wait`). Một watchdog coi 50 ms không có push hay pop là một lần kẹt. Nó ghi lại ai đang chờ theo thứ tự bắt đầu chờ, vị từ của từng thread, và trạng thái của thread trong `/proc/self/task/<tid>/stat` và `/proc/self/task/<tid>/syscall`. Sau đó nó gọi `notify_all` để vòng chạy tiếp. Mỗi lần chạy có 200 vòng (50 vòng với `cap` = 1 và 3 consumer), mỗi cấu hình chạy 5 lần. Lab chỉ đếm, không đo thời gian, nên thread không được ghim:

<details>
<summary>Code (one_cv.cpp)</summary>

```cpp
// One condition variable for both sides of a bounded queue: with notify_one
// the queue can reach a state where every thread sleeps although the producer
// could go on (OSTEP chapter 30, section 30.2).
// Setting: 1 producer, <consumers> consumers (default 2), capacity <cap>
// (default 1), no work per item. Every wait is a while loop, every notify is
// called under the mutex. The notify scheme is the input that changes:
//   one  one condvar cv for both sides, notify_one after push and after pop
//   all  the same single cv, notify_all instead
//   two  not_full and not_empty, notify_one on the other side's condvar
// Controls for the wake-up counts, each one change against two:
//   two_pw    two, and a pop also calls not_empty.notify_all(): a pop wakes
//             the sleeping consumers as well as P, as it does in all
//   two_pa    two, but a push calls not_empty.notify_all(): a push wakes
//             every sleeping consumer, as it does in all
//   two_both  both changes: all, except that P sleeps on its own condvar
// A run is many rounds; each round has a fresh queue and fresh threads. The
// producer pushes 1..items, then one end marker (-1) per consumer.
// glibc 2.35 condvar state (read under the mutex from pthread_cond_t, so it
// cannot change while we read it, because every wait and notify here runs
// under the mutex): a waiter takes position __wseq >> 1 and joins G2; a
// signal goes to G1 while G1 has waiters that got no signal (__g_size), else
// G2 becomes G1 and gets the signal. The program records each waiter's
// position, and for every notify_one whether it went to G1, to G2 turned G1
// (switch), or to nobody.
// A watchdog sees a stall when no push or pop happened for stall_ms. Before
// it touches anything it records, under the mutex, the queue count, who is
// inside wait and in which order they began waiting, each waiter's own
// predicate, and for each live thread its state in /proc/self/task/<tid>/stat
// and the syscall it sleeps in (/proc/self/task/<tid>/syscall: 202 = futex on
// x86-64, first argument = futex address, matched against the condvars).
// Then it breaks the stall with notify_all, so the round can finish.
// Wake-ups: every return from wait not caused by a watchdog break counts;
// it is wasted when the thread's predicate is still false.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread one_cv.cpp -o one_cv
// Run:   ./one_cv <variant> <run> <rounds> <items> <stall_ms> [cap] [consumers]

#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;

const int max_cons = 8;
const int max_threads = 1 + max_cons;  // 0 = producer P, 1.. = consumers
const int max_cap = 16;
const int ring_size = 12;

int cap = 1;
int n_cons = 2;
int n_threads = 3;
char names[max_threads][12];

enum scheme_t { one, all, two, two_pw, two_pa, two_both };
const char* scheme_names[] = {"one", "all", "two", "two_pw", "two_pa",
                              "two_both"};
enum kind_t { push_ev, pop_ev, wait_ev, wake_ev, wasted_ev, watchdog_ev,
              notify_one_ev, notify_all_ev };
const char* kind_names[] = {"push", "pop", "wait", "wake", "wake_wasted",
                            "woken_by_watchdog", "notify_one", "notify_all"};
enum target_t { to_nobody, to_g1, to_switch };
const char* target_names[] = {"nobody", "G1", "G2_now_G1"};

struct event {
  int who;
  kind_t kind;
  int count;  // queue count after the event
  long pos;   // wait: position in the condvar's waiter sequence
  target_t target;
};

// What glibc 2.35 keeps in pthread_cond_t, as positions.
struct cv_view {
  unsigned long long next_pos;  // position the next waiter takes
  unsigned long long g1_start;  // first position of G1
  unsigned long long g2_start;  // first position of G2
  unsigned g1_unsignaled;       // waiters of G1 that got no signal yet
};

cv_view peek(std::condition_variable& c) {
  auto& d = c.native_handle()->__data;
  unsigned long long wseq =
      __atomic_load_n(&d.__wseq.__value64, __ATOMIC_RELAXED);
  cv_view v;
  v.next_pos = wseq >> 1;
  v.g1_start = __atomic_load_n(&d.__g1_start.__value64, __ATOMIC_RELAXED) >> 1;
  v.g2_start =
      v.g1_start + (__atomic_load_n(&d.__g1_orig_size, __ATOMIC_RELAXED) >> 2);
  v.g1_unsignaled = d.__g_size[(wseq & 1) ^ 1];
  return v;
}

const char* group_of(const cv_view& v, unsigned long long pos) {
  if (pos < v.g1_start) return "old";
  return pos < v.g2_start ? "G1" : "G2";
}

struct queue {
  scheme_t scheme;
  std::mutex m;
  std::condition_variable cv;         // one, all
  std::condition_variable not_full;   // two and its controls
  std::condition_variable not_empty;  // two and its controls
  int buf[max_cap];
  int head = 0;
  int count = 0;
  int pushed = 0;
  int popped = 0;
  long push_no_wait = 0;  // pushes that found room at their first check
  long pop_no_wait = 0;   // pops that found an item at their first check
  bool waiting[max_threads] = {};
  bool done[max_threads] = {};
  pid_t tid[max_threads] = {};
  long wait_no[max_threads] = {};  // order in which the current waits began
  long wait_pos[max_threads] = {};  // position in the condvar's sequence
  long n_waits_begun = 0;
  int n_wait_prod = 0;
  int n_wait_cons = 0;
  long breaks = 0;
  long waits[2] = {};    // [0] producer, [1] consumers
  long wakeups[2] = {};
  long wasted[2] = {};
  long wasted_taken = 0;    // the other side made the predicate true, but
                            // a thread of our side used it first
  long wasted_nothing = 0;  // the other side did nothing since the wait began
  long notifies = 0;
  long notifies_to[3] = {};
  long break_wakeups = 0;
  // State when P last began to wait.
  long p_notifies = 0;
  long p_notifies_to[3] = {};
  long p_c_wakes = 0;
  int p_count = 0;
  int p_cons_waiting = 0;
  cv_view p_view = {};
  long p_older = 0;  // waiters older than P that got no signal
  int p_snap_n = 0;
  int p_snap_who[max_threads];
  long p_snap_pos[max_threads];
  long p_waits_older_ge_cap = 0;
  long max_p_older = 0;
  event ring[ring_size];
  long n_events = 0;
  std::atomic<long> progress{0};
};

void log_event(queue& q, int who, kind_t kind, int count, long pos = -1,
               target_t target = to_nobody) {
  q.ring[q.n_events % ring_size] = {who, kind, count, pos, target};
  q.n_events++;
}

std::condition_variable& cv_of(queue& q, bool producer) {
  if (q.scheme >= two) return producer ? q.not_full : q.not_empty;
  return q.cv;
}

void notify(queue& q, int who, bool to_consumers, bool every = false) {
  q.notifies++;
  if (q.scheme == all) {
    q.cv.notify_all();
    log_event(q, who, notify_all_ev, q.count);
    return;
  }
  std::condition_variable& c = cv_of(q, !to_consumers);
  if (every) {
    c.notify_all();
    log_event(q, who, notify_all_ev, q.count);
    return;
  }
  cv_view v = peek(c);
  target_t t = to_nobody;
  if (v.g1_unsignaled != 0)
    t = to_g1;
  else if (v.next_pos > v.g2_start)
    t = to_switch;
  q.notifies_to[t]++;
  c.notify_one();
  log_event(q, who, notify_one_ev, q.count, -1, t);
}

void wait_once(queue& q, std::unique_lock<std::mutex>& lk, int who,
               bool producer) {
  long breaks_before = q.breaks;
  int other_before = producer ? q.popped : q.pushed;
  std::condition_variable& c = cv_of(q, producer);
  cv_view v = peek(c);
  if (producer) {
    q.p_notifies = q.notifies;
    for (int t = 0; t < 3; t++) q.p_notifies_to[t] = q.notifies_to[t];
    q.p_c_wakes = q.wakeups[1];
    q.p_count = q.count;
    q.p_cons_waiting = q.n_wait_cons;
    q.p_view = v;
    q.p_older = v.g1_unsignaled + (long)(v.next_pos - v.g2_start);
    if (q.p_older >= cap) q.p_waits_older_ge_cap++;
    q.max_p_older = std::max(q.max_p_older, q.p_older);
    q.p_snap_n = 0;
    for (int i = 1; i < n_threads; i++)
      if (q.waiting[i]) {
        q.p_snap_who[q.p_snap_n] = i;
        q.p_snap_pos[q.p_snap_n] = q.wait_pos[i];
        q.p_snap_n++;
      }
  }
  int side = producer ? 0 : 1;
  q.waits[side]++;
  q.waiting[who] = true;
  q.wait_no[who] = q.n_waits_begun++;
  q.wait_pos[who] = (long)v.next_pos;
  (producer ? q.n_wait_prod : q.n_wait_cons)++;
  log_event(q, who, wait_ev, q.count, (long)v.next_pos);
  c.wait(lk);
  q.waiting[who] = false;
  (producer ? q.n_wait_prod : q.n_wait_cons)--;
  if (q.breaks != breaks_before) {
    q.break_wakeups++;
    log_event(q, who, watchdog_ev, q.count);
    return;
  }
  q.wakeups[side]++;
  bool pred = producer ? q.count < cap : q.count > 0;
  if (!pred) {
    q.wasted[side]++;
    if ((producer ? q.popped : q.pushed) != other_before)
      q.wasted_taken++;
    else
      q.wasted_nothing++;
  }
  log_event(q, who, pred ? wake_ev : wasted_ev, q.count);
}

void push(queue& q, int v) {
  std::unique_lock<std::mutex> lk(q.m);
  if (q.count < cap) q.push_no_wait++;
  while (q.count == cap) wait_once(q, lk, 0, true);
  q.buf[(q.head + q.count) % cap] = v;
  q.count++;
  q.pushed++;
  q.progress.fetch_add(1, std::memory_order_relaxed);
  log_event(q, 0, push_ev, q.count);
  notify(q, 0, true, q.scheme == two_pa || q.scheme == two_both);
}

int pop(queue& q, int who) {
  std::unique_lock<std::mutex> lk(q.m);
  if (q.count > 0) q.pop_no_wait++;
  while (q.count == 0) wait_once(q, lk, who, false);
  int v = q.buf[q.head];
  q.head = (q.head + 1) % cap;
  q.count--;
  q.popped++;
  q.progress.fetch_add(1, std::memory_order_relaxed);
  log_event(q, who, pop_ev, q.count);
  notify(q, who, false);
  if (q.scheme == two_pw || q.scheme == two_both) notify(q, who, true, true);
  return v;
}

// Reads state and syscall of one thread; names the condvar it sleeps on.
std::string proc_state(queue& q, int who, bool& asleep_on_cv) {
  char path[64], buf[512];
  snprintf(path, sizeof path, "/proc/self/task/%d/stat", (int)q.tid[who]);
  FILE* f = fopen(path, "r");
  char state = '?';
  if (f) {
    if (fgets(buf, sizeof buf, f)) {
      char* p = strrchr(buf, ')');
      if (p && p[1] == ' ') state = p[2];
    }
    fclose(f);
  }
  snprintf(path, sizeof path, "/proc/self/task/%d/syscall", (int)q.tid[who]);
  f = fopen(path, "r");
  long nr = -2;
  unsigned long addr = 0;
  if (f) {
    if (fscanf(f, "%ld %lx", &nr, &addr) < 1) nr = -2;
    fclose(f);
  }
  const char* on = "other";
  auto inside = [addr](std::condition_variable& c) {
    unsigned long b = (unsigned long)&c;
    return addr >= b && addr < b + sizeof c;
  };
  if (nr == SYS_futex) {
    if (inside(q.cv)) on = "cv";
    if (inside(q.not_full)) on = "not_full";
    if (inside(q.not_empty)) on = "not_empty";
    if (addr == (unsigned long)&q.m) on = "mutex";
  }
  asleep_on_cv = state == 'S' && nr == SYS_futex && strcmp(on, "other") != 0 &&
                 strcmp(on, "mutex") != 0;
  char out[96];
  snprintf(out, sizeof out, "state=%c,syscall=%ld,futex=%s", state, nr, on);
  return out;
}

struct run_stats {
  long rounds_stalled = 0;
  long stalls = 0;
  long stalls_all_live = 0;  // no thread had finished
  long live_at_stalls = 0;   // sum over stalls of the live threads
  long stalls_all_asleep = 0;
  long stalls_prod_pred_true = 0;
  long stalls_p_slept_through = 0;  // P slept through >= 1 consumer notify
  long notifies_p_slept_through = 0;
  long stalls_p_stayed_g2 = 0;    // every such notify went to G1, none
                                  // turned P's group into G1
  long stalls_older_ge_cap = 0;   // P began to wait behind >= cap waiters
                                  // that had no signal
  bool printed = false;
};

void print_events(queue& q) {
  printf("  last_events:");
  long first = q.n_events > ring_size ? q.n_events - ring_size : 0;
  for (long e = first; e < q.n_events; e++) {
    const event& ev = q.ring[e % ring_size];
    if (ev.kind == wait_ev)
      printf(" %s.wait(c=%d,pos=%ld)", names[ev.who], ev.count, ev.pos);
    else if (ev.kind == notify_one_ev)
      printf(" %s.notify_one(to=%s)", names[ev.who], target_names[ev.target]);
    else if (ev.kind == notify_all_ev)
      printf(" %s.notify_all", names[ev.who]);
    else
      printf(" %s.%s(c=%d)", names[ev.who], kind_names[ev.kind], ev.count);
  }
  printf("\n");
}

void record_and_break(queue& q, run_stats& rs, int run, int round, int items,
                      int stall_ms, bool& round_stalled) {
  std::lock_guard<std::mutex> lk(q.m);
  bool all_asleep = true;
  bool prod_pred_true = false;
  std::string who_line;
  int live = 0;
  for (int i = 0; i < n_threads; i++) {
    if (q.done[i]) continue;
    live++;
    bool producer = i == 0;
    bool pred = producer ? q.count < cap : q.count > 0;
    bool asleep = false;
    std::string st = proc_state(q, i, asleep);
    if (!q.waiting[i] || !asleep) all_asleep = false;
    if (producer && q.waiting[i] && pred) prod_pred_true = true;
    char part[160];
    snprintf(part, sizeof part, " %s:%s,pred=%d,%s", names[i],
             q.waiting[i] ? "in_wait" : "not_in_wait", pred ? 1 : 0,
             st.c_str());
    who_line += part;
  }
  rs.stalls++;
  if (live == n_threads) rs.stalls_all_live++;
  rs.live_at_stalls += live;
  if (!round_stalled) rs.rounds_stalled++;
  round_stalled = true;
  if (all_asleep) rs.stalls_all_asleep++;
  if (prod_pred_true) rs.stalls_prod_pred_true++;
  // While P waits only consumers call notify, so every notify since P began
  // its current wait came from a consumer's pop, and P slept through it.
  long since_n = q.waiting[0] ? q.notifies - q.p_notifies : 0;
  long since_to[3] = {};
  for (int t = 0; t < 3 && q.waiting[0]; t++)
    since_to[t] = q.notifies_to[t] - q.p_notifies_to[t];
  long since_cw = q.waiting[0] ? q.wakeups[1] - q.p_c_wakes : 0;
  if (since_n > 0) rs.stalls_p_slept_through++;
  rs.notifies_p_slept_through += since_n;
  if (q.waiting[0] && since_to[to_switch] == 0) rs.stalls_p_stayed_g2++;
  if (q.waiting[0] && q.p_older >= cap) rs.stalls_older_ge_cap++;
  if (!rs.printed) {
    rs.printed = true;
    printf("first_stall run=%d round=%d cap=%d consumers=%d pushed=%d/%d "
           "count=%d/%d in_wait=P%d+C%d live=%d idle_ms>=%d%s\n",
           run, round, cap, n_cons, q.pushed, items + n_cons, q.count, cap,
           q.n_wait_prod, q.n_wait_cons, live, stall_ms, who_line.c_str());
    int order[max_threads], n = 0;
    for (int i = 0; i < n_threads; i++)
      if (q.waiting[i]) order[n++] = i;
    std::sort(order, order + n,
              [&q](int a, int b) { return q.wait_no[a] < q.wait_no[b]; });
    cv_view now = peek(q.cv);
    printf("  wait_order now (oldest first):");
    for (int k = 0; k < n; k++)
      printf(" %s(pos=%ld,%s)", names[order[k]], q.wait_pos[order[k]],
             group_of(now, q.wait_pos[order[k]]));
    printf("; cv now: G1=[%llu,%llu) no_signal_yet=%u, G2 from %llu, "
           "next pos=%llu\n",
           now.g1_start, now.g2_start, now.g1_unsignaled, now.g2_start,
           now.next_pos);
    const cv_view& pv = q.p_view;
    printf("  when P began to wait (pos=%llu, G2): count=%d/%d, consumers "
           "in wait (oldest first):",
           pv.next_pos, q.p_count, cap);
    int snap[max_threads];
    for (int k = 0; k < q.p_snap_n; k++) snap[k] = k;
    std::sort(snap, snap + q.p_snap_n,
              [&q](int a, int b) { return q.p_snap_pos[a] < q.p_snap_pos[b]; });
    for (int k = 0; k < q.p_snap_n; k++)
      printf(" %s(pos=%ld,%s)", names[q.p_snap_who[snap[k]]],
             q.p_snap_pos[snap[k]], group_of(pv, q.p_snap_pos[snap[k]]));
    printf("; cv: G1=[%llu,%llu) no_signal_yet=%u, G2 from %llu; older "
           "waiters with no signal=%ld\n",
           pv.g1_start, pv.g2_start, pv.g1_unsignaled, pv.g2_start,
           q.p_older);
    printf("  since P began to wait: notify calls by consumers=%ld "
           "(to G1=%ld, to G2_now_G1=%ld, to nobody=%ld), consumer "
           "wake-ups=%ld, P wake-ups=0\n",
           since_n, since_to[to_g1], since_to[to_switch], since_to[to_nobody],
           since_cw);
    print_events(q);
  }
  q.breaks++;
  q.cv.notify_all();
  q.not_full.notify_all();
  q.not_empty.notify_all();
}

int main(int argc, char** argv) {
  if (argc != 6 && argc != 8) {
    fprintf(stderr,
            "usage: %s <one|all|two|two_pw|two_pa|two_both> <run> <rounds> "
            "<items> <stall_ms> [cap] [consumers]\n",
            argv[0]);
    return 2;
  }
  std::string name = argv[1];
  int scheme_no = 0;
  while (scheme_no < 6 && name != scheme_names[scheme_no]) scheme_no++;
  if (scheme_no == 6) return 2;
  scheme_t scheme = (scheme_t)scheme_no;
  int run = atoi(argv[2]);
  int rounds = atoi(argv[3]);
  int items = atoi(argv[4]);
  int stall_ms = atoi(argv[5]);
  if (argc == 8) {
    cap = atoi(argv[6]);
    n_cons = atoi(argv[7]);
  }
  if (cap < 1 || cap > max_cap || n_cons < 1 || n_cons > max_cons) return 2;
  n_threads = 1 + n_cons;
  snprintf(names[0], sizeof names[0], "P");
  for (int i = 1; i < n_threads; i++)
    snprintf(names[i], sizeof names[i], "C%d", i);

  setvbuf(stdout, nullptr, _IOLBF, 0);
  run_stats rs;
  long waits[2] = {}, wakeups[2] = {}, wasted[2] = {}, taken = 0, nothing = 0;
  long break_wakeups = 0, bad_rounds = 0, push_no_wait = 0, pop_no_wait = 0;
  long pushes = 0, pops = 0, p_waits_older_ge_cap = 0, max_p_older = 0;
  auto t0 = clk::now();
  for (int round = 1; round <= rounds; round++) {
    queue q;
    q.scheme = scheme;
    long sum[max_threads] = {}, got[max_threads] = {};

    std::thread prod([&] {
      {
        std::lock_guard<std::mutex> lk(q.m);
        q.tid[0] = (pid_t)syscall(SYS_gettid);
      }
      for (int i = 1; i <= items; i++) push(q, i);
      for (int i = 0; i < n_cons; i++) push(q, -1);
      std::lock_guard<std::mutex> lk(q.m);
      q.done[0] = true;
    });
    auto consumer = [&](int who) {
      {
        std::lock_guard<std::mutex> lk(q.m);
        q.tid[who] = (pid_t)syscall(SYS_gettid);
      }
      for (;;) {
        int v = pop(q, who);
        if (v < 0) break;
        sum[who] += v;
        got[who]++;
      }
      std::lock_guard<std::mutex> lk(q.m);
      q.done[who] = true;
    };
    std::vector<std::thread> cons;
    for (int i = 1; i <= n_cons; i++) cons.emplace_back(consumer, i);

    std::mutex wd_m;
    std::condition_variable wd_cv;
    bool round_done = false;
    bool round_stalled = false;
    std::thread wd([&] {
      std::unique_lock<std::mutex> lk(wd_m);
      long last = q.progress.load();
      auto t_last = clk::now();
      while (!round_done) {
        wd_cv.wait_for(lk, std::chrono::milliseconds(2));
        long p = q.progress.load();
        auto now = clk::now();
        if (p != last) {
          last = p;
          t_last = now;
        } else if (now - t_last >= std::chrono::milliseconds(stall_ms)) {
          record_and_break(q, rs, run, round, items, stall_ms, round_stalled);
          t_last = clk::now();
        }
      }
    });

    prod.join();
    for (auto& t : cons) t.join();
    {
      std::lock_guard<std::mutex> lk(wd_m);
      round_done = true;
    }
    wd_cv.notify_one();
    wd.join();

    long total = 0, n = 0;
    for (int i = 1; i <= n_cons; i++) {
      total += sum[i];
      n += got[i];
    }
    if (n != items || total != (long)items * (items + 1) / 2) bad_rounds++;
    for (int side = 0; side < 2; side++) {
      waits[side] += q.waits[side];
      wakeups[side] += q.wakeups[side];
      wasted[side] += q.wasted[side];
    }
    taken += q.wasted_taken;
    nothing += q.wasted_nothing;
    break_wakeups += q.break_wakeups;
    push_no_wait += q.push_no_wait;
    pop_no_wait += q.pop_no_wait;
    pushes += q.pushed;
    pops += q.popped;
    p_waits_older_ge_cap += q.p_waits_older_ge_cap;
    max_p_older = std::max(max_p_older, q.max_p_older);
  }
  double secs = std::chrono::duration<double>(clk::now() - t0).count();
  long wake_all = wakeups[0] + wakeups[1], wasted_all = wasted[0] + wasted[1];
  printf("run variant=%s cap=%d consumers=%d run=%d rounds=%d items=%d "
         "stall_ms=%d rounds_stalled=%ld stalls=%ld stalls_all_live=%ld "
         "live_at_stalls=%ld all_asleep_on_cv=%ld prod_pred_true=%ld "
         "p_slept_through_notify=%ld notifies_p_slept_through=%ld "
         "p_stayed_g2=%ld stalls_older_ge_cap=%ld p_waits_older_ge_cap=%ld "
         "max_p_older=%ld pushes=%ld push_no_wait=%ld pops=%ld pop_no_wait=%ld "
         "waits_p=%ld waits_c=%ld wakeups=%ld wakeups_p=%ld wakeups_c=%ld "
         "wasted=%ld wasted_p=%ld wasted_c=%ld wasted_pct=%.1f "
         "wasted_taken=%ld wasted_nothing=%ld watchdog_wakeups=%ld "
         "bad_rounds=%ld elapsed_s=%.1f\n",
         name.c_str(), cap, n_cons, run, rounds, items, stall_ms,
         rs.rounds_stalled, rs.stalls, rs.stalls_all_live, rs.live_at_stalls,
         rs.stalls_all_asleep, rs.stalls_prod_pred_true,
         rs.stalls_p_slept_through, rs.notifies_p_slept_through,
         rs.stalls_p_stayed_g2, rs.stalls_older_ge_cap, p_waits_older_ge_cap,
         max_p_older,
         pushes, push_no_wait, pops, pop_no_wait, waits[0], waits[1],
         wake_all, wakeups[0], wakeups[1], wasted_all, wasted[0], wasted[1],
         wake_all ? 100.0 * wasted_all / wake_all : 0.0, taken, nothing,
         break_wakeups, bad_rounds, secs);
  return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs every configuration of one_cv 5 times, round-robin (run 1 of every
# configuration, then run 2, ...), prints the conditions and appends every
# output line to runs.txt.
# Untimed correctness runs: no lab lock, threads not pinned.
# A configuration is: variant cap consumers rounds. Every stall costs the
# 50 ms watchdog, so cap 1 with 3 consumers (about 12 stalls per round) gets
# 50 rounds per run instead of 200.
# Usage: ./run.sh   (after building one_cv)
set -u
items=30
stall_ms=50
out=runs.txt
configs=(
  "one 1 2 200" "all 1 2 200" "two 1 2 200"
  "two_pw 1 2 200" "two_pa 1 2 200" "two_both 1 2 200"
  "one 1 1 200" "all 1 1 200" "two 1 1 200"
  "one 1 3 50"
  "one 2 2 200" "one 2 3 200" "one 2 4 200"
  "one 3 5 200" "one 3 6 200"
)
: > "${out}"
echo "ac_online=$(cat /sys/class/power_supply/AC/online)" \
  "no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)" \
  "cpus=$(nproc) threads=not_pinned"
echo "governor: $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | sort | uniq -c | xargs)"
echo "epp: $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | sort | uniq -c | xargs)"
echo "kernel=$(uname -r) $(ldd --version | head -1 | sed 's/^ldd //')"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
for run in 1 2 3 4 5; do
  for c in "${configs[@]}"; do
    read -r v cap cons rounds <<< "${c}"
    ./one_cv "${v}" "${run}" "${rounds}" "${items}" "${stall_ms}" "${cap}" \
      "${cons}" | tee -a "${out}"
  done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the run lines of one_cv from runs.txt and prints, per configuration
# (variant, cap, consumers), the number of runs and rounds, the median
# [min-max] over runs of each count, then the checks summed over all runs.
# Usage: python3 sum.py runs.txt
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    if not line.startswith("run "):
        continue
    kv = dict(f.split("=", 1) for f in line.split()[1:])
    key = "%s cap=%s cons=%s" % (kv["variant"], kv["cap"], kv["consumers"])
    runs.setdefault(key, []).append(kv)


def med(rows, key, fmt="%.0f"):
    vals = [float(r[key]) for r in rows]
    return "%s [%s-%s]" % (fmt % statistics.median(vals), fmt % min(vals),
                           fmt % max(vals))


def total(rows, key):
    return sum(int(r[key]) for r in rows)


first = next(iter(runs.values()))[0]
print("median [min-max] over runs; rounds of %s items + 1 end marker per "
      "consumer, stall after %s ms" % (first["items"], first["stall_ms"]))
print("%-22s %4s %6s %6s  %-14s %-18s %-13s %s" %
      ("config", "runs", "rounds", "total", "rounds_stalled", "stalls",
       "P_waits_older", "max_older"))
for k, rows in runs.items():
    print("%-22s %4d %6s %6d  %-14s %-18s %-13d %d" %
          (k, len(rows), rows[0]["rounds"], total(rows, "rounds"),
           med(rows, "rounds_stalled"), med(rows, "stalls"),
           total(rows, "p_waits_older_ge_cap"),
           max(int(r["max_p_older"]) for r in rows)))
print("P_waits_older = P waits begun behind >= cap older waiters with no "
      "signal (sum); max_older = largest such count (max)")
cols = [("wakeups_p", "%.0f"), ("wakeups_c", "%.0f"), ("waits_p", "%.0f"),
        ("waits_c", "%.0f"), ("push_no_wait", "%.0f"),
        ("pop_no_wait", "%.0f"), ("wasted_pct", "%.1f")]
print("%-22s %6s  %-19s %-19s %-19s %-19s %-19s %-19s %s" %
      ("config", "pushes", "wakeups_p", "wakeups_c", "waits_p", "waits_c",
       "push_no_wait", "pop_no_wait", "wasted_%_of_wakeups"))
for k, rows in runs.items():
    cells = [med(rows, c, f) for c, f in cols]
    print("%-22s %6s  %-19s %-19s %-19s %-19s %-19s %-19s %s" %
          (k, rows[0]["pushes"], *cells))
print("wakeups = wakeups_p + wakeups_c, median [min-max]:")
for k, rows in runs.items():
    print("  %-22s %s" % (k, med(rows, "wakeups")))
print("checks summed over all runs:")
for k, rows in runs.items():
    s = total(rows, "stalls")
    if s == 0:
        print("%s: stalls=0 rounds=%d" % (k, total(rows, "rounds")))
    else:
        print("%s: stalls=%d all_live=%d all_live_threads_asleep_on_cv=%d "
              "producer_pred_true=%d producer_slept_through_consumer_notify=%d "
              "notifies_p_slept_through=%d p_stayed_in_g2=%d "
              "p_began_behind_ge_cap_older=%d watchdog_wakeups=%d "
              "live_threads_at_stalls=%d" %
              (k, s, total(rows, "stalls_all_live"),
               total(rows, "all_asleep_on_cv"), total(rows, "prod_pred_true"),
               total(rows, "p_slept_through_notify"),
               total(rows, "notifies_p_slept_through"),
               total(rows, "p_stayed_g2"), total(rows, "stalls_older_ge_cap"),
               total(rows, "watchdog_wakeups"), total(rows, "live_at_stalls")))
    print("%s: wasted=%d wasted_by_producer=%d wasted_item_taken_by_other=%d "
          "wasted_nothing_arrived=%d bad_rounds=%d" %
          (k, total(rows, "wasted"), total(rows, "wasted_p"),
           total(rows, "wasted_taken"), total(rows, "wasted_nothing"),
           total(rows, "bad_rounds")))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread one_cv.cpp -o one_cv
chmod +x run.sh
./run.sh
# -> ac_online=1 no_turbo=0 cpus=22 threads=not_pinned
# -> governor: 22 powersave
# -> epp: 22 balance_performance
# -> kernel=6.8.0-40-generic (Ubuntu GLIBC 2.35-0ubuntu3.19) 2.35
# -> loadavg_before=3.39 3.03 2.64
# -> first_stall run=1 round=1 cap=1 consumers=2 pushed=19/32 count=0/1 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=28,G2) C1(pos=29,G2) C2(pos=30,G2); cv now: G1=[26,28) no_signal_yet=0, G2 from 28, next pos=31
# ->   when P began to wait (pos=28, G2): count=1/1, consumers in wait (oldest first): C1(pos=26,G1) C2(pos=27,G1); cv: G1=[26,28) no_signal_yet=1, G2 from 28; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C1.wait(c=0,pos=26) C2.wait(c=0,pos=27) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=28) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=29) C2.wake_wasted(c=0) C2.wait(c=0,pos=30)
# -> run variant=one cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=199 stalls=1785 stalls_all_live=1716 live_at_stalls=5286 all_asleep_on_cv=1785 prod_pred_true=1785 p_slept_through_notify=1785 notifies_p_slept_through=1785 p_stayed_g2=1785 stalls_older_ge_cap=1785 p_waits_older_ge_cap=1785 max_p_older=1 pushes=6400 push_no_wait=766 pops=6400 pop_no_wait=525 waits_p=5634 waits_c=10527 wakeups=10875 wakeups_p=3849 wakeups_c=7026 wasted=2440 wasted_p=0 wasted_c=2440 wasted_pct=22.4 wasted_taken=2440 wasted_nothing=0 watchdog_wakeups=5286 bad_rounds=0 elapsed_s=96.0
# -> run variant=all cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=2469 pops=6400 pop_no_wait=1838 waits_p=3931 waits_c=5831 wakeups=9762 wakeups_p=3931 wakeups_c=5831 wasted=1269 wasted_p=0 wasted_c=1269 wasted_pct=13.0 wasted_taken=1269 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=377 pops=6400 pop_no_wait=476 waits_p=6023 waits_c=6055 wakeups=12078 wakeups_p=6023 wakeups_c=6055 wasted=131 wasted_p=0 wasted_c=131 wasted_pct=1.1 wasted_taken=131 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pw cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=796 pops=6400 pop_no_wait=805 waits_p=5604 waits_c=7932 wakeups=13536 wakeups_p=5604 wakeups_c=7932 wasted=2337 wasted_p=0 wasted_c=2337 wasted_pct=17.3 wasted_taken=2337 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pa cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1550 pops=6400 pop_no_wait=1466 waits_p=4850 waits_c=7494 wakeups=12344 wakeups_p=4850 wakeups_c=7494 wasted=2560 wasted_p=0 wasted_c=2560 wasted_pct=20.7 wasted_taken=2560 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two_both cap=1 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1300 pops=6400 pop_no_wait=1302 waits_p=5100 waits_c=7881 wakeups=12981 wakeups_p=5100 wakeups_c=7881 wasted=2783 wasted_p=0 wasted_c=2783 wasted_pct=21.4 wasted_taken=2783 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=1 consumers=1 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=201 pops=6200 pop_no_wait=200 waits_p=5999 waits_c=6000 wakeups=11999 wakeups_p=5999 wakeups_c=6000 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=all cap=1 consumers=1 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=201 pops=6200 pop_no_wait=203 waits_p=5999 waits_c=5997 wakeups=11996 wakeups_p=5999 wakeups_c=5997 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two cap=1 consumers=1 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=200 pops=6200 pop_no_wait=203 waits_p=6000 waits_c=5997 wakeups=11997 wakeups_p=6000 wakeups_c=5997 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=1 round=1 cap=1 consumers=3 pushed=5/33 count=0/1 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): C2(pos=9,G1) P(pos=10,G2) C1(pos=11,G2) C3(pos=12,G2); cv now: G1=[7,10) no_signal_yet=1, G2 from 10, next pos=13
# ->   when P began to wait (pos=10, G2): count=1/1, consumers in wait (oldest first): C1(pos=7,G1) C3(pos=8,G1) C2(pos=9,G1); cv: G1=[7,10) no_signal_yet=2, G2 from 10; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wake_wasted(c=0) C2.wait(c=0,pos=9) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=10) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=11) C3.wake_wasted(c=0) C3.wait(c=0,pos=12)
# -> run variant=one cap=1 consumers=3 run=1 rounds=50 items=30 stall_ms=50 rounds_stalled=50 stalls=572 stalls_all_live=539 live_at_stalls=2242 all_asleep_on_cv=572 prod_pred_true=572 p_slept_through_notify=572 notifies_p_slept_through=572 p_stayed_g2=571 stalls_older_ge_cap=572 p_waits_older_ge_cap=572 max_p_older=2 pushes=1650 push_no_wait=283 pops=1650 pop_no_wait=171 waits_p=1367 waits_c=3614 wakeups=2739 wakeups_p=795 wakeups_c=1944 wasted=886 wasted_p=0 wasted_c=886 wasted_pct=32.3 wasted_taken=886 wasted_nothing=0 watchdog_wakeups=2242 bad_rounds=0 elapsed_s=30.7
# -> run variant=one cap=2 consumers=2 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=4207 pops=6400 pop_no_wait=3508 waits_p=2193 waits_c=3313 wakeups=5506 wakeups_p=2193 wakeups_c=3313 wasted=421 wasted_p=0 wasted_c=421 wasted_pct=7.6 wasted_taken=421 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=2 consumers=3 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=1 pushes=6600 push_no_wait=4167 pops=6600 pop_no_wait=2924 waits_p=2433 waits_c=4533 wakeups=6966 wakeups_p=2433 wakeups_c=4533 wasted=857 wasted_p=0 wasted_c=857 wasted_pct=12.3 wasted_taken=857 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=1 round=1 cap=2 consumers=4 pushed=12/34 count=0/2 in_wait=P1+C4 live=5 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=14,G2) C3(pos=15,G2) C2(pos=16,G2) C4(pos=17,G2) C1(pos=18,G2); cv now: G1=[10,14) no_signal_yet=0, G2 from 14, next pos=19
# ->   when P began to wait (pos=14, G2): count=2/2, consumers in wait (oldest first): C3(pos=10,G1) C4(pos=11,G1) C2(pos=12,G1) C1(pos=13,G1); cv: G1=[10,14) no_signal_yet=2, G2 from 14; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=2 (to G1=2, to G2_now_G1=0, to nobody=0), consumer wake-ups=4, P wake-ups=0
# ->   last_events: C3.wake(c=2) C3.pop(c=1) C3.notify_one(to=G1) C3.pop(c=0) C3.notify_one(to=G1) C3.wait(c=0,pos=15) C2.wake_wasted(c=0) C2.wait(c=0,pos=16) C4.wake_wasted(c=0) C4.wait(c=0,pos=17) C1.wake_wasted(c=0) C1.wait(c=0,pos=18)
# -> run variant=one cap=2 consumers=4 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=122 stalls=240 stalls_all_live=228 live_at_stalls=1180 all_asleep_on_cv=240 prod_pred_true=240 p_slept_through_notify=240 notifies_p_slept_through=480 p_stayed_g2=238 stalls_older_ge_cap=240 p_waits_older_ge_cap=240 max_p_older=2 pushes=6800 push_no_wait=4050 pops=6800 pop_no_wait=3181 waits_p=2750 waits_c=5826 wakeups=7396 wakeups_p=2510 wakeups_c=4886 wasted=1612 wasted_p=0 wasted_c=1612 wasted_pct=21.8 wasted_taken=1612 wasted_nothing=0 watchdog_wakeups=1180 bad_rounds=0 elapsed_s=13.0
# -> run variant=one cap=3 consumers=5 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=2 pushes=7000 push_no_wait=5377 pops=7000 pop_no_wait=4203 waits_p=1623 waits_c=3766 wakeups=5389 wakeups_p=1623 wakeups_c=3766 wasted=969 wasted_p=0 wasted_c=969 wasted_pct=18.0 wasted_taken=969 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> first_stall run=1 round=15 cap=3 consumers=6 pushed=22/36 count=0/3 in_wait=P1+C6 live=7 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv C5:in_wait,pred=0,state=S,syscall=202,futex=cv C6:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=25,G2) C5(pos=26,G2) C3(pos=27,G2) C2(pos=28,G2) C1(pos=29,G2) C6(pos=30,G2) C4(pos=31,G2); cv now: G1=[19,25) no_signal_yet=0, G2 from 25, next pos=32
# ->   when P began to wait (pos=25, G2): count=3/3, consumers in wait (oldest first): C6(pos=19,G1) C4(pos=20,G1) C5(pos=21,G1) C3(pos=22,G1) C1(pos=23,G1) C2(pos=24,G1); cv: G1=[19,25) no_signal_yet=3, G2 from 25; older waiters with no signal=3
# ->   since P began to wait: notify calls by consumers=3 (to G1=3, to G2_now_G1=0, to nobody=0), consumer wake-ups=6, P wake-ups=0
# ->   last_events: C3.pop(c=0) C3.notify_one(to=G1) C5.wake_wasted(c=0) C5.wait(c=0,pos=26) C3.wait(c=0,pos=27) C2.wake_wasted(c=0) C2.wait(c=0,pos=28) C1.wake_wasted(c=0) C1.wait(c=0,pos=29) C6.wake_wasted(c=0) C6.wait(c=0,pos=30) C4.wait(c=0,pos=31)
# -> run variant=one cap=3 consumers=6 run=1 rounds=200 items=30 stall_ms=50 rounds_stalled=33 stalls=41 stalls_all_live=30 live_at_stalls=265 all_asleep_on_cv=41 prod_pred_true=41 p_slept_through_notify=41 notifies_p_slept_through=123 p_stayed_g2=38 stalls_older_ge_cap=41 p_waits_older_ge_cap=41 max_p_older=3 pushes=7200 push_no_wait=5336 pops=7200 pop_no_wait=4409 waits_p=1864 waits_c=4005 wakeups=5604 wakeups_p=1823 wakeups_c=3781 wasted=1095 wasted_p=0 wasted_c=1095 wasted_pct=19.5 wasted_taken=1095 wasted_nothing=0 watchdog_wakeups=265 bad_rounds=0 elapsed_s=2.3
# -> first_stall run=2 round=1 cap=1 consumers=2 pushed=9/32 count=0/1 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=14,G2) C1(pos=15,G2) C2(pos=16,G2); cv now: G1=[12,14) no_signal_yet=0, G2 from 14, next pos=17
# ->   when P began to wait (pos=14, G2): count=1/1, consumers in wait (oldest first): C1(pos=12,G1) C2(pos=13,G1); cv: G1=[12,14) no_signal_yet=1, G2 from 14; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C1.wake_wasted(c=0) C1.wait(c=0,pos=12) C2.wait(c=0,pos=13) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=14) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=15) C2.wake_wasted(c=0) C2.wait(c=0,pos=16)
# -> run variant=one cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=200 stalls=2052 stalls_all_live=1984 live_at_stalls=6088 all_asleep_on_cv=2052 prod_pred_true=2052 p_slept_through_notify=2052 notifies_p_slept_through=2052 p_stayed_g2=2052 stalls_older_ge_cap=2052 p_waits_older_ge_cap=2052 max_p_older=1 pushes=6400 push_no_wait=975 pops=6400 pop_no_wait=642 waits_p=5425 waits_c=10903 wakeups=10240 wakeups_p=3373 wakeups_c=6867 wasted=2769 wasted_p=0 wasted_c=2769 wasted_pct=27.0 wasted_taken=2769 wasted_nothing=0 watchdog_wakeups=6088 bad_rounds=0 elapsed_s=109.9
# -> run variant=all cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=2565 pops=6400 pop_no_wait=1831 waits_p=3835 waits_c=5727 wakeups=9562 wakeups_p=3835 wakeups_c=5727 wasted=1158 wasted_p=0 wasted_c=1158 wasted_pct=12.1 wasted_taken=1158 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=355 pops=6400 pop_no_wait=445 waits_p=6045 waits_c=6094 wakeups=12139 wakeups_p=6045 wakeups_c=6094 wasted=139 wasted_p=0 wasted_c=139 wasted_pct=1.1 wasted_taken=139 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pw cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=886 pops=6400 pop_no_wait=952 waits_p=5514 waits_c=7861 wakeups=13375 wakeups_p=5514 wakeups_c=7861 wasted=2413 wasted_p=0 wasted_c=2413 wasted_pct=18.0 wasted_taken=2413 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pa cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1509 pops=6400 pop_no_wait=1292 waits_p=4891 waits_c=7595 wakeups=12486 wakeups_p=4891 wakeups_c=7595 wasted=2487 wasted_p=0 wasted_c=2487 wasted_pct=19.9 wasted_taken=2487 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two_both cap=1 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1329 pops=6400 pop_no_wait=1235 waits_p=5071 waits_c=8010 wakeups=13081 wakeups_p=5071 wakeups_c=8010 wasted=2845 wasted_p=0 wasted_c=2845 wasted_pct=21.7 wasted_taken=2845 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=one cap=1 consumers=1 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=203 pops=6200 pop_no_wait=200 waits_p=5997 waits_c=6000 wakeups=11997 wakeups_p=5997 wakeups_c=6000 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=all cap=1 consumers=1 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=203 pops=6200 pop_no_wait=206 waits_p=5997 waits_c=5994 wakeups=11991 wakeups_p=5997 wakeups_c=5994 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two cap=1 consumers=1 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=204 pops=6200 pop_no_wait=201 waits_p=5996 waits_c=5999 wakeups=11995 wakeups_p=5996 wakeups_c=5999 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=2 round=1 cap=1 consumers=3 pushed=7/33 count=0/1 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=12,G2) C3(pos=13,G2) C2(pos=14,G2) C1(pos=15,G2); cv now: G1=[10,12) no_signal_yet=0, G2 from 12, next pos=16
# ->   when P began to wait (pos=12, G2): count=1/1, consumers in wait (oldest first): C1(pos=10,G1) C2(pos=11,G1); cv: G1=[10,12) no_signal_yet=1, G2 from 12; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wake_wasted(c=0) C2.wait(c=0,pos=11) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=12) C3.pop(c=0) C3.notify_one(to=G1) C3.wait(c=0,pos=13) C2.wake_wasted(c=0) C2.wait(c=0,pos=14) C1.wake_wasted(c=0) C1.wait(c=0,pos=15)
# -> run variant=one cap=1 consumers=3 run=2 rounds=50 items=30 stall_ms=50 rounds_stalled=50 stalls=586 stalls_all_live=564 live_at_stalls=2314 all_asleep_on_cv=586 prod_pred_true=586 p_slept_through_notify=586 notifies_p_slept_through=586 p_stayed_g2=585 stalls_older_ge_cap=586 p_waits_older_ge_cap=586 max_p_older=2 pushes=1650 push_no_wait=307 pops=1650 pop_no_wait=187 waits_p=1343 waits_c=3633 wakeups=2662 wakeups_p=757 wakeups_c=1905 wasted=903 wasted_p=0 wasted_c=903 wasted_pct=33.9 wasted_taken=903 wasted_nothing=0 watchdog_wakeups=2314 bad_rounds=0 elapsed_s=31.4
# -> run variant=one cap=2 consumers=2 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=4280 pops=6400 pop_no_wait=3431 waits_p=2120 waits_c=3377 wakeups=5497 wakeups_p=2120 wakeups_c=3377 wasted=408 wasted_p=0 wasted_c=408 wasted_pct=7.4 wasted_taken=408 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=2 consumers=3 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=1 pushes=6600 push_no_wait=4169 pops=6600 pop_no_wait=2977 waits_p=2431 waits_c=4474 wakeups=6905 wakeups_p=2431 wakeups_c=4474 wasted=851 wasted_p=0 wasted_c=851 wasted_pct=12.3 wasted_taken=851 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=2 round=1 cap=2 consumers=4 pushed=32/34 count=0/2 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=32,G2) C1(pos=33,G2) C4(pos=34,G2); cv now: G1=[28,32) no_signal_yet=0, G2 from 32, next pos=35
# ->   when P began to wait (pos=32, G2): count=2/2, consumers in wait (oldest first): C3(pos=28,G1) C2(pos=29,G1) C1(pos=30,G1) C4(pos=31,G1); cv: G1=[28,32) no_signal_yet=2, G2 from 32; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=2 (to G1=2, to G2_now_G1=0, to nobody=0), consumer wake-ups=4, P wake-ups=0
# ->   last_events: P.notify_one(to=G1) P.wait(c=2,pos=32) C3.wake(c=2) C3.pop(c=1) C3.notify_one(to=G1) C2.wake(c=1) C2.pop(c=0) C2.notify_one(to=G1) C1.wake_wasted(c=0) C1.wait(c=0,pos=33) C4.wake_wasted(c=0) C4.wait(c=0,pos=34)
# -> run variant=one cap=2 consumers=4 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=137 stalls=252 stalls_all_live=238 live_at_stalls=1236 all_asleep_on_cv=252 prod_pred_true=252 p_slept_through_notify=252 notifies_p_slept_through=504 p_stayed_g2=251 stalls_older_ge_cap=252 p_waits_older_ge_cap=252 max_p_older=2 pushes=6800 push_no_wait=4042 pops=6800 pop_no_wait=3181 waits_p=2758 waits_c=6027 wakeups=7549 wakeups_p=2506 wakeups_c=5043 wasted=1785 wasted_p=0 wasted_c=1785 wasted_pct=23.6 wasted_taken=1785 wasted_nothing=0 watchdog_wakeups=1236 bad_rounds=0 elapsed_s=13.7
# -> run variant=one cap=3 consumers=5 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=2 pushes=7000 push_no_wait=5410 pops=7000 pop_no_wait=4186 waits_p=1590 waits_c=3738 wakeups=5328 wakeups_p=1590 wakeups_c=3738 wasted=924 wasted_p=0 wasted_c=924 wasted_pct=17.3 wasted_taken=924 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=2 round=2 cap=3 consumers=6 pushed=12/36 count=0/3 in_wait=P1+C6 live=7 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv C5:in_wait,pred=0,state=S,syscall=202,futex=cv C6:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=14,G2) C2(pos=15,G2) C1(pos=16,G2) C5(pos=17,G2) C4(pos=18,G2) C3(pos=19,G2) C6(pos=20,G2); cv now: G1=[9,14) no_signal_yet=0, G2 from 14, next pos=21
# ->   when P began to wait (pos=14, G2): count=3/3, consumers in wait (oldest first): C3(pos=8,old) C5(pos=9,G1) C1(pos=10,G1) C2(pos=11,G1) C6(pos=12,G1) C4(pos=13,G1); cv: G1=[9,14) no_signal_yet=3, G2 from 14; older waiters with no signal=3
# ->   since P began to wait: notify calls by consumers=3 (to G1=3, to G2_now_G1=0, to nobody=0), consumer wake-ups=6, P wake-ups=0
# ->   last_events: C2.pop(c=0) C2.notify_one(to=G1) C2.wait(c=0,pos=15) C1.wake_wasted(c=0) C1.wait(c=0,pos=16) C5.wake_wasted(c=0) C5.wait(c=0,pos=17) C4.wake_wasted(c=0) C4.wait(c=0,pos=18) C3.wait(c=0,pos=19) C6.wake_wasted(c=0) C6.wait(c=0,pos=20)
# -> run variant=one cap=3 consumers=6 run=2 rounds=200 items=30 stall_ms=50 rounds_stalled=36 stalls=42 stalls_all_live=37 live_at_stalls=284 all_asleep_on_cv=42 prod_pred_true=42 p_slept_through_notify=42 notifies_p_slept_through=126 p_stayed_g2=38 stalls_older_ge_cap=42 p_waits_older_ge_cap=42 max_p_older=3 pushes=7200 push_no_wait=5447 pops=7200 pop_no_wait=4265 waits_p=1753 waits_c=4439 wakeups=5908 wakeups_p=1711 wakeups_c=4197 wasted=1352 wasted_p=0 wasted_c=1352 wasted_pct=22.9 wasted_taken=1352 wasted_nothing=0 watchdog_wakeups=284 bad_rounds=0 elapsed_s=2.4
# -> first_stall run=3 round=1 cap=1 consumers=2 pushed=4/32 count=0/1 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=7,G2) C1(pos=8,G2) C2(pos=9,G2); cv now: G1=[5,7) no_signal_yet=0, G2 from 7, next pos=10
# ->   when P began to wait (pos=7, G2): count=1/1, consumers in wait (oldest first): C1(pos=5,G1) C2(pos=6,G1); cv: G1=[5,7) no_signal_yet=1, G2 from 7; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C1.wait(c=0,pos=5) C2.wait(c=0,pos=6) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=7) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=8) C2.wake_wasted(c=0) C2.wait(c=0,pos=9)
# -> run variant=one cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=199 stalls=1893 stalls_all_live=1824 live_at_stalls=5610 all_asleep_on_cv=1893 prod_pred_true=1893 p_slept_through_notify=1893 notifies_p_slept_through=1893 p_stayed_g2=1893 stalls_older_ge_cap=1893 p_waits_older_ge_cap=1893 max_p_older=1 pushes=6400 push_no_wait=1037 pops=6400 pop_no_wait=704 waits_p=5363 waits_c=10610 wakeups=10363 wakeups_p=3470 wakeups_c=6893 wasted=2564 wasted_p=0 wasted_c=2564 wasted_pct=24.7 wasted_taken=2564 wasted_nothing=0 watchdog_wakeups=5610 bad_rounds=0 elapsed_s=101.5
# -> run variant=all cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=2348 pops=6400 pop_no_wait=1644 waits_p=4052 waits_c=6027 wakeups=10079 wakeups_p=4052 wakeups_c=6027 wasted=1271 wasted_p=0 wasted_c=1271 wasted_pct=12.6 wasted_taken=1271 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=310 pops=6400 pop_no_wait=389 waits_p=6090 waits_c=6122 wakeups=12212 wakeups_p=6090 wakeups_c=6122 wasted=111 wasted_p=0 wasted_c=111 wasted_pct=0.9 wasted_taken=111 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pw cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1031 pops=6400 pop_no_wait=924 waits_p=5369 waits_c=7585 wakeups=12954 wakeups_p=5369 wakeups_c=7585 wasted=2109 wasted_p=0 wasted_c=2109 wasted_pct=16.3 wasted_taken=2109 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pa cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1411 pops=6400 pop_no_wait=1289 waits_p=4989 waits_c=7797 wakeups=12786 wakeups_p=4989 wakeups_c=7797 wasted=2686 wasted_p=0 wasted_c=2686 wasted_pct=21.0 wasted_taken=2686 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two_both cap=1 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1413 pops=6400 pop_no_wait=1332 waits_p=4987 waits_c=7631 wakeups=12618 wakeups_p=4987 wakeups_c=7631 wasted=2563 wasted_p=0 wasted_c=2563 wasted_pct=20.3 wasted_taken=2563 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=1 consumers=1 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=202 pops=6200 pop_no_wait=201 waits_p=5998 waits_c=5999 wakeups=11997 wakeups_p=5998 wakeups_c=5999 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=all cap=1 consumers=1 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=204 pops=6200 pop_no_wait=206 waits_p=5996 waits_c=5994 wakeups=11990 wakeups_p=5996 wakeups_c=5994 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two cap=1 consumers=1 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=203 pops=6200 pop_no_wait=200 waits_p=5997 waits_c=6000 wakeups=11997 wakeups_p=5997 wakeups_c=6000 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=3 round=1 cap=1 consumers=3 pushed=2/33 count=0/1 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=3,G2) C1(pos=4,G2) C2(pos=5,G2) C3(pos=6,G2); cv now: G1=[1,3) no_signal_yet=0, G2 from 3, next pos=7
# ->   when P began to wait (pos=3, G2): count=1/1, consumers in wait (oldest first): C1(pos=1,G1) C2(pos=2,G1); cv: G1=[1,3) no_signal_yet=1, G2 from 3; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wait(c=0,pos=2) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=3) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=4) C2.wake_wasted(c=0) C2.wait(c=0,pos=5) C3.wait(c=0,pos=6)
# -> run variant=one cap=1 consumers=3 run=3 rounds=50 items=30 stall_ms=50 rounds_stalled=50 stalls=561 stalls_all_live=532 live_at_stalls=2209 all_asleep_on_cv=561 prod_pred_true=561 p_slept_through_notify=561 notifies_p_slept_through=561 p_stayed_g2=561 stalls_older_ge_cap=561 p_waits_older_ge_cap=561 max_p_older=2 pushes=1650 push_no_wait=316 pops=1650 pop_no_wait=218 waits_p=1334 waits_c=3499 wakeups=2624 wakeups_p=773 wakeups_c=1851 wasted=920 wasted_p=0 wasted_c=920 wasted_pct=35.1 wasted_taken=920 wasted_nothing=0 watchdog_wakeups=2209 bad_rounds=0 elapsed_s=30.1
# -> run variant=one cap=2 consumers=2 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=4381 pops=6400 pop_no_wait=3525 waits_p=2019 waits_c=3357 wakeups=5376 wakeups_p=2019 wakeups_c=3357 wasted=482 wasted_p=0 wasted_c=482 wasted_pct=9.0 wasted_taken=482 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=2 consumers=3 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=1 pushes=6600 push_no_wait=4302 pops=6600 pop_no_wait=2997 waits_p=2298 waits_c=4505 wakeups=6803 wakeups_p=2298 wakeups_c=4505 wasted=902 wasted_p=0 wasted_c=902 wasted_pct=13.3 wasted_taken=902 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=3 round=1 cap=2 consumers=4 pushed=23/34 count=0/2 in_wait=P1+C4 live=5 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=28,G2) C4(pos=29,G2) C3(pos=30,G2) C2(pos=31,G2) C1(pos=32,G2); cv now: G1=[25,28) no_signal_yet=0, G2 from 28, next pos=33
# ->   when P began to wait (pos=28, G2): count=2/2, consumers in wait (oldest first): C3(pos=23,old) C1(pos=25,G1) C4(pos=26,G1) C2(pos=27,G1); cv: G1=[25,28) no_signal_yet=2, G2 from 28; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=2 (to G1=2, to G2_now_G1=0, to nobody=0), consumer wake-ups=4, P wake-ups=0
# ->   last_events: C1.wake(c=2) C1.pop(c=1) C1.notify_one(to=G1) C3.wake(c=1) C3.pop(c=0) C3.notify_one(to=G1) C4.wake_wasted(c=0) C4.wait(c=0,pos=29) C3.wait(c=0,pos=30) C2.wake_wasted(c=0) C2.wait(c=0,pos=31) C1.wait(c=0,pos=32)
# -> run variant=one cap=2 consumers=4 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=120 stalls=269 stalls_all_live=251 live_at_stalls=1319 all_asleep_on_cv=269 prod_pred_true=269 p_slept_through_notify=269 notifies_p_slept_through=538 p_stayed_g2=269 stalls_older_ge_cap=269 p_waits_older_ge_cap=269 max_p_older=2 pushes=6800 push_no_wait=4024 pops=6800 pop_no_wait=3229 waits_p=2776 waits_c=6074 wakeups=7531 wakeups_p=2507 wakeups_c=5024 wasted=1811 wasted_p=0 wasted_c=1811 wasted_pct=24.0 wasted_taken=1811 wasted_nothing=0 watchdog_wakeups=1319 bad_rounds=0 elapsed_s=14.6
# -> run variant=one cap=3 consumers=5 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=2 pushes=7000 push_no_wait=5396 pops=7000 pop_no_wait=4209 waits_p=1604 waits_c=3759 wakeups=5363 wakeups_p=1604 wakeups_c=3759 wasted=968 wasted_p=0 wasted_c=968 wasted_pct=18.0 wasted_taken=968 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=3 round=22 cap=3 consumers=6 pushed=33/36 count=0/3 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C5:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=32,G2) C2(pos=33,G2) C3(pos=34,G2) C5(pos=35,G2); cv now: G1=[26,32) no_signal_yet=0, G2 from 32, next pos=36
# ->   when P began to wait (pos=32, G2): count=3/3, consumers in wait (oldest first): C6(pos=26,G1) C2(pos=27,G1) C1(pos=28,G1) C5(pos=29,G1) C4(pos=30,G1) C3(pos=31,G1); cv: G1=[26,32) no_signal_yet=3, G2 from 32; older waiters with no signal=3
# ->   since P began to wait: notify calls by consumers=3 (to G1=3, to G2_now_G1=0, to nobody=0), consumer wake-ups=6, P wake-ups=0
# ->   last_events: C1.wake(c=2) C1.pop(c=1) C1.notify_one(to=G1) C4.wake(c=1) C4.pop(c=0) C4.notify_one(to=G1) C2.wake_wasted(c=0) C2.wait(c=0,pos=33) C3.wake_wasted(c=0) C3.wait(c=0,pos=34) C5.wake_wasted(c=0) C5.wait(c=0,pos=35)
# -> run variant=one cap=3 consumers=6 run=3 rounds=200 items=30 stall_ms=50 rounds_stalled=34 stalls=41 stalls_all_live=28 live_at_stalls=256 all_asleep_on_cv=41 prod_pred_true=41 p_slept_through_notify=41 notifies_p_slept_through=123 p_stayed_g2=40 stalls_older_ge_cap=41 p_waits_older_ge_cap=41 max_p_older=3 pushes=7200 push_no_wait=5399 pops=7200 pop_no_wait=4307 waits_p=1801 waits_c=4163 wakeups=5708 wakeups_p=1760 wakeups_c=3948 wasted=1157 wasted_p=0 wasted_c=1157 wasted_pct=20.3 wasted_taken=1157 wasted_nothing=0 watchdog_wakeups=256 bad_rounds=0 elapsed_s=2.3
# -> first_stall run=4 round=1 cap=1 consumers=2 pushed=8/32 count=0/1 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=13,G2) C2(pos=14,G2) C1(pos=15,G2); cv now: G1=[11,13) no_signal_yet=0, G2 from 13, next pos=16
# ->   when P began to wait (pos=13, G2): count=1/1, consumers in wait (oldest first): C2(pos=11,G1) C1(pos=12,G1); cv: G1=[11,13) no_signal_yet=1, G2 from 13; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wait(c=0,pos=11) C1.wait(c=0,pos=12) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=13) C2.wake(c=1) C2.pop(c=0) C2.notify_one(to=G1) C2.wait(c=0,pos=14) C1.wake_wasted(c=0) C1.wait(c=0,pos=15)
# -> run variant=one cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=199 stalls=1866 stalls_all_live=1809 live_at_stalls=5541 all_asleep_on_cv=1866 prod_pred_true=1866 p_slept_through_notify=1866 notifies_p_slept_through=1866 p_stayed_g2=1866 stalls_older_ge_cap=1866 p_waits_older_ge_cap=1866 max_p_older=1 pushes=6400 push_no_wait=1110 pops=6400 pop_no_wait=801 waits_p=5290 waits_c=10459 wakeups=10208 wakeups_p=3424 wakeups_c=6784 wasted=2617 wasted_p=0 wasted_c=2617 wasted_pct=25.6 wasted_taken=2617 wasted_nothing=0 watchdog_wakeups=5541 bad_rounds=0 elapsed_s=100.0
# -> run variant=all cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=2279 pops=6400 pop_no_wait=1637 waits_p=4121 waits_c=6026 wakeups=10147 wakeups_p=4121 wakeups_c=6026 wasted=1263 wasted_p=0 wasted_c=1263 wasted_pct=12.4 wasted_taken=1263 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=371 pops=6400 pop_no_wait=430 waits_p=6029 waits_c=6077 wakeups=12106 wakeups_p=6029 wakeups_c=6077 wasted=107 wasted_p=0 wasted_c=107 wasted_pct=0.9 wasted_taken=107 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pw cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=786 pops=6400 pop_no_wait=917 waits_p=5614 waits_c=7949 wakeups=13563 wakeups_p=5614 wakeups_c=7949 wasted=2466 wasted_p=0 wasted_c=2466 wasted_pct=18.2 wasted_taken=2466 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pa cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1575 pops=6400 pop_no_wait=1437 waits_p=4825 waits_c=7464 wakeups=12289 wakeups_p=4825 wakeups_c=7464 wasted=2501 wasted_p=0 wasted_c=2501 wasted_pct=20.4 wasted_taken=2501 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two_both cap=1 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1448 pops=6400 pop_no_wait=1400 waits_p=4952 waits_c=7719 wakeups=12671 wakeups_p=4952 wakeups_c=7719 wasted=2719 wasted_p=0 wasted_c=2719 wasted_pct=21.5 wasted_taken=2719 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=1 consumers=1 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=223 pops=6200 pop_no_wait=223 waits_p=5977 waits_c=5977 wakeups=11954 wakeups_p=5977 wakeups_c=5977 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=all cap=1 consumers=1 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=202 pops=6200 pop_no_wait=202 waits_p=5998 waits_c=5998 wakeups=11996 wakeups_p=5998 wakeups_c=5998 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two cap=1 consumers=1 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=200 pops=6200 pop_no_wait=201 waits_p=6000 waits_c=5999 wakeups=11999 wakeups_p=6000 wakeups_c=5999 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=4 round=1 cap=1 consumers=3 pushed=7/33 count=0/1 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=13,G2) C1(pos=14,G2) C2(pos=15,G2) C3(pos=16,G2); cv now: G1=[11,13) no_signal_yet=0, G2 from 13, next pos=17
# ->   when P began to wait (pos=13, G2): count=1/1, consumers in wait (oldest first): C1(pos=11,G1) C2(pos=12,G1); cv: G1=[11,13) no_signal_yet=1, G2 from 13; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wait(c=0,pos=12) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=13) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=14) C2.wake_wasted(c=0) C2.wait(c=0,pos=15) C3.wait(c=0,pos=16)
# -> run variant=one cap=1 consumers=3 run=4 rounds=50 items=30 stall_ms=50 rounds_stalled=50 stalls=578 stalls_all_live=553 live_at_stalls=2278 all_asleep_on_cv=578 prod_pred_true=578 p_slept_through_notify=578 notifies_p_slept_through=578 p_stayed_g2=578 stalls_older_ge_cap=578 p_waits_older_ge_cap=578 max_p_older=2 pushes=1650 push_no_wait=305 pops=1650 pop_no_wait=197 waits_p=1345 waits_c=3581 wakeups=2648 wakeups_p=767 wakeups_c=1881 wasted=954 wasted_p=0 wasted_c=954 wasted_pct=36.0 wasted_taken=954 wasted_nothing=0 watchdog_wakeups=2278 bad_rounds=0 elapsed_s=31.0
# -> run variant=one cap=2 consumers=2 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=4215 pops=6400 pop_no_wait=3416 waits_p=2185 waits_c=3538 wakeups=5723 wakeups_p=2185 wakeups_c=3538 wasted=554 wasted_p=0 wasted_c=554 wasted_pct=9.7 wasted_taken=554 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=2 consumers=3 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=1 pushes=6600 push_no_wait=4190 pops=6600 pop_no_wait=3043 waits_p=2410 waits_c=4373 wakeups=6783 wakeups_p=2410 wakeups_c=4373 wasted=816 wasted_p=0 wasted_c=816 wasted_pct=12.0 wasted_taken=816 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=4 round=1 cap=2 consumers=4 pushed=27/34 count=0/2 in_wait=P1+C4 live=5 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=28,G2) C1(pos=29,G2) C4(pos=30,G2) C2(pos=31,G2) C3(pos=32,G2); cv now: G1=[24,28) no_signal_yet=0, G2 from 28, next pos=33
# ->   when P began to wait (pos=28, G2): count=2/2, consumers in wait (oldest first): C1(pos=24,G1) C3(pos=25,G1) C4(pos=26,G1) C2(pos=27,G1); cv: G1=[24,28) no_signal_yet=2, G2 from 28; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=2 (to G1=2, to G2_now_G1=0, to nobody=0), consumer wake-ups=4, P wake-ups=0
# ->   last_events: C1.wake(c=2) C1.pop(c=1) C1.notify_one(to=G1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=29) C4.wake_wasted(c=0) C4.wait(c=0,pos=30) C2.wake_wasted(c=0) C2.wait(c=0,pos=31) C3.wake_wasted(c=0) C3.wait(c=0,pos=32)
# -> run variant=one cap=2 consumers=4 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=128 stalls=258 stalls_all_live=239 live_at_stalls=1264 all_asleep_on_cv=258 prod_pred_true=258 p_slept_through_notify=258 notifies_p_slept_through=516 p_stayed_g2=255 stalls_older_ge_cap=258 p_waits_older_ge_cap=258 max_p_older=2 pushes=6800 push_no_wait=3993 pops=6800 pop_no_wait=3223 waits_p=2807 waits_c=6002 wakeups=7545 wakeups_p=2549 wakeups_c=4996 wasted=1784 wasted_p=0 wasted_c=1784 wasted_pct=23.6 wasted_taken=1784 wasted_nothing=0 watchdog_wakeups=1264 bad_rounds=0 elapsed_s=14.0
# -> run variant=one cap=3 consumers=5 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=2 pushes=7000 push_no_wait=5344 pops=7000 pop_no_wait=4188 waits_p=1656 waits_c=3853 wakeups=5509 wakeups_p=1656 wakeups_c=3853 wasted=1041 wasted_p=0 wasted_c=1041 wasted_pct=18.9 wasted_taken=1041 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> first_stall run=4 round=3 cap=3 consumers=6 pushed=33/36 count=0/3 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=32,G2) C2(pos=33,G2) C1(pos=34,G2) C3(pos=35,G2); cv now: G1=[26,32) no_signal_yet=0, G2 from 32, next pos=36
# ->   when P began to wait (pos=32, G2): count=3/3, consumers in wait (oldest first): C2(pos=26,G1) C4(pos=27,G1) C6(pos=28,G1) C1(pos=29,G1) C5(pos=30,G1) C3(pos=31,G1); cv: G1=[26,32) no_signal_yet=3, G2 from 32; older waiters with no signal=3
# ->   since P began to wait: notify calls by consumers=3 (to G1=3, to G2_now_G1=0, to nobody=0), consumer wake-ups=6, P wake-ups=0
# ->   last_events: C4.wake(c=2) C4.pop(c=1) C4.notify_one(to=G1) C5.wake(c=1) C5.pop(c=0) C5.notify_one(to=G1) C2.wake_wasted(c=0) C2.wait(c=0,pos=33) C1.wake_wasted(c=0) C1.wait(c=0,pos=34) C3.wake_wasted(c=0) C3.wait(c=0,pos=35)
# -> run variant=one cap=3 consumers=6 run=4 rounds=200 items=30 stall_ms=50 rounds_stalled=31 stalls=41 stalls_all_live=33 live_at_stalls=268 all_asleep_on_cv=41 prod_pred_true=41 p_slept_through_notify=41 notifies_p_slept_through=123 p_stayed_g2=40 stalls_older_ge_cap=41 p_waits_older_ge_cap=41 max_p_older=3 pushes=7200 push_no_wait=5412 pops=7200 pop_no_wait=4316 waits_p=1788 waits_c=4184 wakeups=5704 wakeups_p=1747 wakeups_c=3957 wasted=1175 wasted_p=0 wasted_c=1175 wasted_pct=20.6 wasted_taken=1175 wasted_nothing=0 watchdog_wakeups=268 bad_rounds=0 elapsed_s=2.3
# -> first_stall run=5 round=1 cap=1 consumers=2 pushed=7/32 count=0/1 in_wait=P1+C2 live=3 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=13,G2) C2(pos=14,G2) C1(pos=15,G2); cv now: G1=[11,13) no_signal_yet=0, G2 from 13, next pos=16
# ->   when P began to wait (pos=13, G2): count=1/1, consumers in wait (oldest first): C2(pos=11,G1) C1(pos=12,G1); cv: G1=[11,13) no_signal_yet=1, G2 from 13; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C1.wake_wasted(c=0) C1.wait(c=0,pos=12) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=13) C2.wake(c=1) C2.pop(c=0) C2.notify_one(to=G1) C2.wait(c=0,pos=14) C1.wake_wasted(c=0) C1.wait(c=0,pos=15)
# -> run variant=one cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=200 stalls=1809 stalls_all_live=1750 live_at_stalls=5368 all_asleep_on_cv=1809 prod_pred_true=1809 p_slept_through_notify=1809 notifies_p_slept_through=1809 p_stayed_g2=1809 stalls_older_ge_cap=1809 p_waits_older_ge_cap=1809 max_p_older=1 pushes=6400 push_no_wait=821 pops=6400 pop_no_wait=583 waits_p=5579 waits_c=10567 wakeups=10778 wakeups_p=3770 wakeups_c=7008 wasted=2546 wasted_p=0 wasted_c=2546 wasted_pct=23.6 wasted_taken=2546 wasted_nothing=0 watchdog_wakeups=5368 bad_rounds=0 elapsed_s=97.1
# -> run variant=all cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=2128 pops=6400 pop_no_wait=1491 waits_p=4272 waits_c=6421 wakeups=10693 wakeups_p=4272 wakeups_c=6421 wasted=1512 wasted_p=0 wasted_c=1512 wasted_pct=14.1 wasted_taken=1512 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=310 pops=6400 pop_no_wait=399 waits_p=6090 waits_c=6120 wakeups=12210 wakeups_p=6090 wakeups_c=6120 wasted=119 wasted_p=0 wasted_c=119 wasted_pct=1.0 wasted_taken=119 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pw cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=812 pops=6400 pop_no_wait=836 waits_p=5588 waits_c=8020 wakeups=13608 wakeups_p=5588 wakeups_c=8020 wasted=2456 wasted_p=0 wasted_c=2456 wasted_pct=18.0 wasted_taken=2456 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two_pa cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1475 pops=6400 pop_no_wait=1268 waits_p=4925 waits_c=7688 wakeups=12613 wakeups_p=4925 wakeups_c=7688 wasted=2556 wasted_p=0 wasted_c=2556 wasted_pct=20.3 wasted_taken=2556 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=two_both cap=1 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=1098 pops=6400 pop_no_wait=1088 waits_p=5302 waits_c=8293 wakeups=13595 wakeups_p=5302 wakeups_c=8293 wasted=2981 wasted_p=0 wasted_c=2981 wasted_pct=21.9 wasted_taken=2981 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=one cap=1 consumers=1 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=201 pops=6200 pop_no_wait=200 waits_p=5999 waits_c=6000 wakeups=11999 wakeups_p=5999 wakeups_c=6000 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=all cap=1 consumers=1 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=206 pops=6200 pop_no_wait=201 waits_p=5994 waits_c=5999 wakeups=11993 wakeups_p=5994 wakeups_c=5999 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> run variant=two cap=1 consumers=1 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6200 push_no_wait=203 pops=6200 pop_no_wait=203 waits_p=5997 waits_c=5997 wakeups=11994 wakeups_p=5997 wakeups_c=5997 wasted=0 wasted_p=0 wasted_c=0 wasted_pct=0.0 wasted_taken=0 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> first_stall run=5 round=1 cap=1 consumers=3 pushed=2/33 count=0/1 in_wait=P1+C3 live=4 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=3,G2) C1(pos=4,G2) C2(pos=5,G2) C3(pos=6,G2); cv now: G1=[1,3) no_signal_yet=0, G2 from 3, next pos=7
# ->   when P began to wait (pos=3, G2): count=1/1, consumers in wait (oldest first): C1(pos=1,G1) C2(pos=2,G1); cv: G1=[1,3) no_signal_yet=1, G2 from 3; older waiters with no signal=1
# ->   since P began to wait: notify calls by consumers=1 (to G1=1, to G2_now_G1=0, to nobody=0), consumer wake-ups=2, P wake-ups=0
# ->   last_events: C2.wait(c=0,pos=2) P.wake(c=0) P.push(c=1) P.notify_one(to=G2_now_G1) P.wait(c=1,pos=3) C1.wake(c=1) C1.pop(c=0) C1.notify_one(to=G1) C1.wait(c=0,pos=4) C2.wake_wasted(c=0) C2.wait(c=0,pos=5) C3.wait(c=0,pos=6)
# -> run variant=one cap=1 consumers=3 run=5 rounds=50 items=30 stall_ms=50 rounds_stalled=50 stalls=613 stalls_all_live=580 live_at_stalls=2403 all_asleep_on_cv=613 prod_pred_true=613 p_slept_through_notify=613 notifies_p_slept_through=613 p_stayed_g2=612 stalls_older_ge_cap=613 p_waits_older_ge_cap=613 max_p_older=2 pushes=1650 push_no_wait=278 pops=1650 pop_no_wait=186 waits_p=1372 waits_c=3772 wakeups=2741 wakeups_p=759 wakeups_c=1982 wasted=868 wasted_p=0 wasted_c=868 wasted_pct=31.7 wasted_taken=868 wasted_nothing=0 watchdog_wakeups=2403 bad_rounds=0 elapsed_s=32.9
# -> run variant=one cap=2 consumers=2 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=0 pushes=6400 push_no_wait=4121 pops=6400 pop_no_wait=3407 waits_p=2279 waits_c=3470 wakeups=5749 wakeups_p=2279 wakeups_c=3470 wasted=477 wasted_p=0 wasted_c=477 wasted_pct=8.3 wasted_taken=477 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> run variant=one cap=2 consumers=3 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=1 pushes=6600 push_no_wait=4172 pops=6600 pop_no_wait=3040 waits_p=2428 waits_c=4381 wakeups=6809 wakeups_p=2428 wakeups_c=4381 wasted=821 wasted_p=0 wasted_c=821 wasted_pct=12.1 wasted_taken=821 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.0
# -> first_stall run=5 round=1 cap=2 consumers=4 pushed=17/34 count=0/2 in_wait=P1+C4 live=5 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=21,G2) C3(pos=22,G2) C4(pos=23,G2) C1(pos=24,G2) C2(pos=25,G2); cv now: G1=[17,21) no_signal_yet=0, G2 from 21, next pos=26
# ->   when P began to wait (pos=21, G2): count=2/2, consumers in wait (oldest first): C3(pos=17,G1) C4(pos=18,G1) C1(pos=19,G1) C2(pos=20,G1); cv: G1=[17,21) no_signal_yet=2, G2 from 21; older waiters with no signal=2
# ->   since P began to wait: notify calls by consumers=2 (to G1=2, to G2_now_G1=0, to nobody=0), consumer wake-ups=4, P wake-ups=0
# ->   last_events: C3.wake(c=2) C3.pop(c=1) C3.notify_one(to=G1) C3.pop(c=0) C3.notify_one(to=G1) C3.wait(c=0,pos=22) C4.wake_wasted(c=0) C4.wait(c=0,pos=23) C1.wake_wasted(c=0) C1.wait(c=0,pos=24) C2.wake_wasted(c=0) C2.wait(c=0,pos=25)
# -> run variant=one cap=2 consumers=4 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=122 stalls=217 stalls_all_live=201 live_at_stalls=1054 all_asleep_on_cv=217 prod_pred_true=217 p_slept_through_notify=217 notifies_p_slept_through=434 p_stayed_g2=215 stalls_older_ge_cap=217 p_waits_older_ge_cap=217 max_p_older=2 pushes=6800 push_no_wait=4125 pops=6800 pop_no_wait=3209 waits_p=2675 waits_c=5769 wakeups=7390 wakeups_p=2458 wakeups_c=4932 wasted=1638 wasted_p=0 wasted_c=1638 wasted_pct=22.2 wasted_taken=1638 wasted_nothing=0 watchdog_wakeups=1054 bad_rounds=0 elapsed_s=11.8
# -> run variant=one cap=3 consumers=5 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=0 stalls=0 stalls_all_live=0 live_at_stalls=0 all_asleep_on_cv=0 prod_pred_true=0 p_slept_through_notify=0 notifies_p_slept_through=0 p_stayed_g2=0 stalls_older_ge_cap=0 p_waits_older_ge_cap=0 max_p_older=2 pushes=7000 push_no_wait=5274 pops=7000 pop_no_wait=4316 waits_p=1726 waits_c=3678 wakeups=5404 wakeups_p=1726 wakeups_c=3678 wasted=994 wasted_p=0 wasted_c=994 wasted_pct=18.4 wasted_taken=994 wasted_nothing=0 watchdog_wakeups=0 bad_rounds=0 elapsed_s=0.1
# -> first_stall run=5 round=1 cap=3 consumers=6 pushed=22/36 count=0/3 in_wait=P1+C6 live=7 idle_ms>=50 P:in_wait,pred=1,state=S,syscall=202,futex=cv C1:in_wait,pred=0,state=S,syscall=202,futex=cv C2:in_wait,pred=0,state=S,syscall=202,futex=cv C3:in_wait,pred=0,state=S,syscall=202,futex=cv C4:in_wait,pred=0,state=S,syscall=202,futex=cv C5:in_wait,pred=0,state=S,syscall=202,futex=cv C6:in_wait,pred=0,state=S,syscall=202,futex=cv
# ->   wait_order now (oldest first): P(pos=32,G2) C1(pos=33,G2) C3(pos=34,G2) C6(pos=35,G2) C5(pos=36,G2) C2(pos=37,G2) C4(pos=38,G2); cv now: G1=[26,32) no_signal_yet=0, G2 from 32, next pos=39
# ->   when P began to wait (pos=32, G2): count=3/3, consumers in wait (oldest first): C2(pos=26,G1) C1(pos=27,G1) C5(pos=28,G1) C3(pos=29,G1) C4(pos=30,G1) C6(pos=31,G1); cv: G1=[26,32) no_signal_yet=3, G2 from 32; older waiters with no signal=3
# ->   since P began to wait: notify calls by consumers=3 (to G1=3, to G2_now_G1=0, to nobody=0), consumer wake-ups=6, P wake-ups=0
# ->   last_events: C1.notify_one(to=G1) C1.wait(c=0,pos=33) C3.wake_wasted(c=0) C3.wait(c=0,pos=34) C6.wake_wasted(c=0) C6.wait(c=0,pos=35) C5.wake_wasted(c=0) C5.wait(c=0,pos=36) C2.wake_wasted(c=0) C2.wait(c=0,pos=37) C4.wake_wasted(c=0) C4.wait(c=0,pos=38)
# -> run variant=one cap=3 consumers=6 run=5 rounds=200 items=30 stall_ms=50 rounds_stalled=19 stalls=24 stalls_all_live=17 live_at_stalls=150 all_asleep_on_cv=24 prod_pred_true=24 p_slept_through_notify=24 notifies_p_slept_through=72 p_stayed_g2=24 stalls_older_ge_cap=24 p_waits_older_ge_cap=24 max_p_older=3 pushes=7200 push_no_wait=5413 pops=7200 pop_no_wait=4407 waits_p=1787 waits_c=3811 wakeups=5448 wakeups_p=1763 wakeups_c=3685 wasted=950 wasted_p=0 wasted_c=950 wasted_pct=17.4 wasted_taken=950 wasted_nothing=0 watchdog_wakeups=150 bad_rounds=0 elapsed_s=1.4
# -> loadavg_after=4.34 3.38 3.00
python3 -I sum.py runs.txt
# -> median [min-max] over runs; rounds of 30 items + 1 end marker per consumer, stall after 50 ms
# -> config                 runs rounds  total  rounds_stalled stalls             P_waits_older max_older
# -> one cap=1 cons=2          5    200   1000  199 [199-200]  1866 [1785-2052]   9405          1
# -> all cap=1 cons=2          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> two cap=1 cons=2          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> two_pw cap=1 cons=2       5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> two_pa cap=1 cons=2       5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> two_both cap=1 cons=2     5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> one cap=1 cons=1          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> all cap=1 cons=1          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> two cap=1 cons=1          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> one cap=1 cons=3          5     50    250  50 [50-50]     578 [561-613]      2910          2
# -> one cap=2 cons=2          5    200   1000  0 [0-0]        0 [0-0]            0             0
# -> one cap=2 cons=3          5    200   1000  0 [0-0]        0 [0-0]            0             1
# -> one cap=2 cons=4          5    200   1000  122 [120-137]  252 [217-269]      1236          2
# -> one cap=3 cons=5          5    200   1000  0 [0-0]        0 [0-0]            0             2
# -> one cap=3 cons=6          5    200   1000  33 [19-36]     41 [24-42]         189           3
# -> P_waits_older = P waits begun behind >= cap older waiters with no signal (sum); max_older = largest such count (max)
# -> config                 pushes  wakeups_p           wakeups_c           waits_p             waits_c             push_no_wait        pop_no_wait         wasted_%_of_wakeups
# -> one cap=1 cons=2         6400  3470 [3373-3849]    6893 [6784-7026]    5425 [5290-5634]    10567 [10459-10903] 975 [766-1110]      642 [525-801]       24.7 [22.4-27.0]
# -> all cap=1 cons=2         6400  4052 [3835-4272]    6026 [5727-6421]    4052 [3835-4272]    6026 [5727-6421]    2348 [2128-2565]    1644 [1491-1838]    12.6 [12.1-14.1]
# -> two cap=1 cons=2         6400  6045 [6023-6090]    6094 [6055-6122]    6045 [6023-6090]    6094 [6055-6122]    355 [310-377]       430 [389-476]       1.0 [0.9-1.1]
# -> two_pw cap=1 cons=2      6400  5588 [5369-5614]    7932 [7585-8020]    5588 [5369-5614]    7932 [7585-8020]    812 [786-1031]      917 [805-952]       18.0 [16.3-18.2]
# -> two_pa cap=1 cons=2      6400  4891 [4825-4989]    7595 [7464-7797]    4891 [4825-4989]    7595 [7464-7797]    1509 [1411-1575]    1292 [1268-1466]    20.4 [19.9-21.0]
# -> two_both cap=1 cons=2    6400  5071 [4952-5302]    7881 [7631-8293]    5071 [4952-5302]    7881 [7631-8293]    1329 [1098-1448]    1302 [1088-1400]    21.5 [20.3-21.9]
# -> one cap=1 cons=1         6200  5998 [5977-5999]    6000 [5977-6000]    5998 [5977-5999]    6000 [5977-6000]    202 [201-223]       200 [200-223]       0.0 [0.0-0.0]
# -> all cap=1 cons=1         6200  5997 [5994-5999]    5997 [5994-5999]    5997 [5994-5999]    5997 [5994-5999]    203 [201-206]       203 [201-206]       0.0 [0.0-0.0]
# -> two cap=1 cons=1         6200  5997 [5996-6000]    5999 [5997-6000]    5997 [5996-6000]    5999 [5997-6000]    203 [200-204]       201 [200-203]       0.0 [0.0-0.0]
# -> one cap=1 cons=3         1650  767 [757-795]       1905 [1851-1982]    1345 [1334-1372]    3614 [3499-3772]    305 [278-316]       187 [171-218]       33.9 [31.7-36.0]
# -> one cap=2 cons=2         6400  2185 [2019-2279]    3377 [3313-3538]    2185 [2019-2279]    3377 [3313-3538]    4215 [4121-4381]    3431 [3407-3525]    8.3 [7.4-9.7]
# -> one cap=2 cons=3         6600  2428 [2298-2433]    4474 [4373-4533]    2428 [2298-2433]    4474 [4373-4533]    4172 [4167-4302]    2997 [2924-3043]    12.3 [12.0-13.3]
# -> one cap=2 cons=4         6800  2507 [2458-2549]    4996 [4886-5043]    2758 [2675-2807]    6002 [5769-6074]    4042 [3993-4125]    3209 [3181-3229]    23.6 [21.8-24.0]
# -> one cap=3 cons=5         7000  1623 [1590-1726]    3759 [3678-3853]    1623 [1590-1726]    3759 [3678-3853]    5377 [5274-5410]    4203 [4186-4316]    18.0 [17.3-18.9]
# -> one cap=3 cons=6         7200  1760 [1711-1823]    3948 [3685-4197]    1788 [1753-1864]    4163 [3811-4439]    5412 [5336-5447]    4316 [4265-4409]    20.3 [17.4-22.9]
# -> wakeups = wakeups_p + wakeups_c, median [min-max]:
# ->   one cap=1 cons=2       10363 [10208-10875]
# ->   all cap=1 cons=2       10079 [9562-10693]
# ->   two cap=1 cons=2       12139 [12078-12212]
# ->   two_pw cap=1 cons=2    13536 [12954-13608]
# ->   two_pa cap=1 cons=2    12486 [12289-12786]
# ->   two_both cap=1 cons=2  12981 [12618-13595]
# ->   one cap=1 cons=1       11997 [11954-11999]
# ->   all cap=1 cons=1       11993 [11990-11996]
# ->   two cap=1 cons=1       11997 [11994-11999]
# ->   one cap=1 cons=3       2662 [2624-2741]
# ->   one cap=2 cons=2       5506 [5376-5749]
# ->   one cap=2 cons=3       6809 [6783-6966]
# ->   one cap=2 cons=4       7531 [7390-7549]
# ->   one cap=3 cons=5       5389 [5328-5509]
# ->   one cap=3 cons=6       5704 [5448-5908]
# -> checks summed over all runs:
# -> one cap=1 cons=2: stalls=9405 all_live=9083 all_live_threads_asleep_on_cv=9405 producer_pred_true=9405 producer_slept_through_consumer_notify=9405 notifies_p_slept_through=9405 p_stayed_in_g2=9405 p_began_behind_ge_cap_older=9405 watchdog_wakeups=27893 live_threads_at_stalls=27893
# -> one cap=1 cons=2: wasted=12936 wasted_by_producer=0 wasted_item_taken_by_other=12936 wasted_nothing_arrived=0 bad_rounds=0
# -> all cap=1 cons=2: stalls=0 rounds=1000
# -> all cap=1 cons=2: wasted=6473 wasted_by_producer=0 wasted_item_taken_by_other=6473 wasted_nothing_arrived=0 bad_rounds=0
# -> two cap=1 cons=2: stalls=0 rounds=1000
# -> two cap=1 cons=2: wasted=607 wasted_by_producer=0 wasted_item_taken_by_other=607 wasted_nothing_arrived=0 bad_rounds=0
# -> two_pw cap=1 cons=2: stalls=0 rounds=1000
# -> two_pw cap=1 cons=2: wasted=11781 wasted_by_producer=0 wasted_item_taken_by_other=11781 wasted_nothing_arrived=0 bad_rounds=0
# -> two_pa cap=1 cons=2: stalls=0 rounds=1000
# -> two_pa cap=1 cons=2: wasted=12790 wasted_by_producer=0 wasted_item_taken_by_other=12790 wasted_nothing_arrived=0 bad_rounds=0
# -> two_both cap=1 cons=2: stalls=0 rounds=1000
# -> two_both cap=1 cons=2: wasted=13891 wasted_by_producer=0 wasted_item_taken_by_other=13891 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=1 cons=1: stalls=0 rounds=1000
# -> one cap=1 cons=1: wasted=0 wasted_by_producer=0 wasted_item_taken_by_other=0 wasted_nothing_arrived=0 bad_rounds=0
# -> all cap=1 cons=1: stalls=0 rounds=1000
# -> all cap=1 cons=1: wasted=0 wasted_by_producer=0 wasted_item_taken_by_other=0 wasted_nothing_arrived=0 bad_rounds=0
# -> two cap=1 cons=1: stalls=0 rounds=1000
# -> two cap=1 cons=1: wasted=0 wasted_by_producer=0 wasted_item_taken_by_other=0 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=1 cons=3: stalls=2910 all_live=2768 all_live_threads_asleep_on_cv=2910 producer_pred_true=2910 producer_slept_through_consumer_notify=2910 notifies_p_slept_through=2910 p_stayed_in_g2=2907 p_began_behind_ge_cap_older=2910 watchdog_wakeups=11446 live_threads_at_stalls=11446
# -> one cap=1 cons=3: wasted=4531 wasted_by_producer=0 wasted_item_taken_by_other=4531 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=2 cons=2: stalls=0 rounds=1000
# -> one cap=2 cons=2: wasted=2342 wasted_by_producer=0 wasted_item_taken_by_other=2342 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=2 cons=3: stalls=0 rounds=1000
# -> one cap=2 cons=3: wasted=4247 wasted_by_producer=0 wasted_item_taken_by_other=4247 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=2 cons=4: stalls=1236 all_live=1157 all_live_threads_asleep_on_cv=1236 producer_pred_true=1236 producer_slept_through_consumer_notify=1236 notifies_p_slept_through=2472 p_stayed_in_g2=1228 p_began_behind_ge_cap_older=1236 watchdog_wakeups=6053 live_threads_at_stalls=6053
# -> one cap=2 cons=4: wasted=8630 wasted_by_producer=0 wasted_item_taken_by_other=8630 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=3 cons=5: stalls=0 rounds=1000
# -> one cap=3 cons=5: wasted=4896 wasted_by_producer=0 wasted_item_taken_by_other=4896 wasted_nothing_arrived=0 bad_rounds=0
# -> one cap=3 cons=6: stalls=189 all_live=145 all_live_threads_asleep_on_cv=189 producer_pred_true=189 producer_slept_through_consumer_notify=189 notifies_p_slept_through=567 p_stayed_in_g2=180 p_began_behind_ge_cap_older=189 watchdog_wakeups=1223 live_threads_at_stalls=1223
# -> one cap=3 cons=6: wasted=5729 wasted_by_producer=0 wasted_item_taken_by_other=5729 wasted_nothing_arrived=0 bad_rounds=0
```

</details>

Kết quả với `cap` = 1 và hai consumer, trung vị và khoảng min-max của 5 lần chạy:

<div align="center">

| Biến thể | Vòng bị kẹt (trên 200) | Số lần kẹt mỗi lần chạy | Lần thức phí (% số lần thức) |
|:---|---:|---:|---:|
| `one`: một `cv`, `notify_one` | 199 [199-200] | 1866 [1785-2052] | 24.7 [22.4-27.0] |
| `all`: một `cv`, `notify_all` | 0 | 0 | 12.6 [12.1-14.1] |
| `two`: `not_full` và `not_empty`, `notify_one` | 0 | 0 | 1.0 [0.9-1.1] |

</div>

- **`one` kẹt gần như mọi vòng.** Ở cả 9405 lần kẹt của 5 lần chạy, mọi thread còn sống đều ngủ trong futex trên `cv` (trạng thái `S`, syscall 202), và vị từ của producer đang đúng. `notifies_p_slept_through` bằng số lần kẹt ở mọi lần chạy: mỗi lần kẹt, producer đã ngủ qua đúng một lệnh notify của consumer.
- **`all` không kẹt, nhưng 12.6% số lần thức là phí.** `notify_all` đánh thức mọi thread đang chờ, kể cả thread không đi tiếp được. Khi cả hai consumer đang chờ lúc producer đẩy, cả hai cùng thức và chỉ một lấy được phần tử. Lệnh `notify_all` sau một lần pop cũng đánh thức consumer đang chờ cùng với producer, và consumer đó thấy hàng rỗng nếu producer chưa kịp đẩy. Thêm riêng từng kiểu đánh thức này vào `two` đều gây lần thức phí: 20.4% với `two_pa`, 18.0% với `two_pw`.
- **`two` không kẹt và ít lần thức phí nhất.** 1.0% lần thức phí còn lại đều là consumer thức sau một lần đẩy, nhưng consumer kia đã lấy mất phần tử.

Ở mọi cấu hình, mọi lần thức phí đều là của consumer, và lúc đó đã có một phần tử tới rồi bị consumer khác lấy trước. Producer không thức phí lần nào, vì chỉ một lần pop mới làm vị từ của nó đúng.

**Quy tắc chọn waiter của glibc 2.35.** Mỗi waiter lấy vị trí kế tiếp trong `__wseq` và luôn vào nhóm G2 ([`pthread_cond_wait.c`, dòng 401-405](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L401-L405)). `notify_one` gửi signal cho nhóm cũ hơn, G1, khi G1 còn waiter chưa nhận signal. Chỉ khi G1 không còn waiter như vậy, signal mới đổi G2 thành G1 mới ([`pthread_cond_signal.c`, dòng 66-88](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L66-L88), [condition_variable.md mục 6.3](../condition_variable/condition_variable.md)). Vì vậy `notify_one` không tới một waiter của G2 khi còn waiter cũ hơn trong G1 chưa nhận signal, dù waiter đó chờ điều kiện gì. Lần kẹt đầu tiên của lần chạy 1 đi đúng như vậy:

1. C1 và C2 bắt đầu chờ ở vị trí 26 và 27, trong G2.
2. P đẩy một phần tử. G1 lúc đó không còn waiter chưa nhận signal, nên `notify_one` của P đổi nhóm (`to=G2_now_G1`). G1 thành {C1, C2}, và một trong hai nhận signal.
3. P thấy hàng đầy và bắt đầu chờ ở vị trí 28, trong G2 mới. G1 còn một waiter chưa nhận signal (`no_signal_yet=1`).
4. C1 thức, lấy phần tử, rồi `notify_one`. Signal đi tới G1 (`to=G1`), tức tới C2, thread bắt đầu chờ trước P. C2 thấy hàng rỗng và chờ lại.

Không còn ai notify, nên P ở vị trí 28 không bao giờ nhận được signal.

**Điều kiện kẹt.** Khi P chờ thì không ai push, nên sau đó có nhiều nhất `cap` lần pop, mỗi lần một `notify_one`. Mỗi signal tới nhóm cũ nhất còn waiter chưa nhận signal. Vì vậy P kẹt khi nó bắt đầu chờ sau ít nhất `cap` waiter cũ hơn chưa nhận signal: `cap` signal đều dùng hết trước lượt của P. Lab đếm các lần P bắt đầu chờ như vậy. Ở mọi cấu hình, số đó bằng đúng số lần kẹt (tổng của 5 lần chạy):

<div align="center">

| `cap` | Số consumer | Số vòng | Waiter cũ hơn chưa nhận signal, nhiều nhất | Số lần kẹt |
|---:|---:|---:|---:|---:|
| 1 | 1 | 1000 | 0 | 0 |
| 1 | 2 | 1000 | 1 | 9405 |
| 1 | 3 | 250 | 2 | 2910 |
| 2 | 2 | 1000 | 0 | 0 |
| 2 | 3 | 1000 | 1 | 0 |
| 2 | 4 | 1000 | 2 | 1236 |
| 3 | 5 | 1000 | 2 | 0 |
| 3 | 6 | 1000 | 3 | 189 |

</div>

Khớp với lập luận này, số lệnh notify mà P ngủ qua bằng đúng `cap` nhân số lần kẹt: 2472 = 2 × 1236 và 567 = 3 × 189. Số waiter cũ hơn chưa nhận signal nhiều nhất là số consumer trừ `cap`. P đẩy `cap` phần tử vào hàng rỗng, mỗi lần đẩy gửi signal cho một consumer đang chờ, nên chỉ các consumer còn lại có thể đứng trước P mà chưa có signal. Vì vậy kẹt cần ít nhất 2 × `cap` consumer.

Với `cap` = 2, hai hay ba consumer không kẹt vòng nào trong 1000 vòng. Bốn consumer kẹt ở 122 [120-137] trên 200 vòng mỗi lần chạy. Lỗi hiếm hơn khi `cap` lớn không có nghĩa là lời giải đúng: nó chỉ cần nhiều consumer cùng chờ hơn. Lab không đếm số lần đủ 2 × `cap` consumer cùng chờ, nên chưa giải thích được vì sao `cap` = 2 và 3 kẹt ít vòng hơn `cap` = 1. Ở 3 trên 2910, 8 trên 1236 và 9 trên 189 lần kẹt của ba cấu hình còn lại, một signal đã đổi nhóm trong lúc P chờ, nên P nằm trong G1 mà vẫn không được đánh thức. Lab không ghi signal đó tới thread nào.

**Vì sao producer của `all` chờ ít hơn.** Tổng số lần thức của `two`, 12139 [12078-12212] mỗi lần chạy, cao hơn của `all`, 10079 [9562-10693]. Phần chênh nằm ở producer: 6045 lần thức với `two`, 4052 với `all` (trung vị, mỗi lần chạy có 6400 lần đẩy). Producer không thức phí, nên mỗi lần đẩy phải chờ thì chờ đúng một lần. Số lần thức của producer vì vậy bằng 6400 trừ số lần đẩy thấy còn chỗ ngay ở lần kiểm đầu (`push_no_wait`): 6400 - 2348 = 4052 với `all`, 6400 - 355 = 6045 với `two`. Lần đẩy như vậy chỉ có khi một consumer pop xong trong khoảng giữa lần đẩy trước của P và lúc P lock lại mutex. Hai đối chứng chỉ ra một phần nguyên nhân:

- Với một consumer, `push_no_wait` là 202, 203 và 203 ở `one`, `all` và `two`, khoảng một lần mỗi vòng. Chênh lệch cần consumer thứ hai.
- Thêm vào `two` từng kiểu đánh thức thừa của `all` làm `push_no_wait` tăng từ 355 lên 812 (`two_pw`), 1509 (`two_pa`) và 1329 (`two_both`). Consumer bị `notify_all` đánh thức mà không có phần tử để lấy vẫn đang thức, nên có thể lock mutex và pop trong khoảng đó.

Các lần đánh thức thừa giải thích khoảng một nửa chênh lệch. Phần còn lại, từ 1329 của `two_both` tới 2348 của `all`, đến từ đầu vào duy nhất khác nhau giữa hai biến thể: producer ngủ trên condvar riêng hay condvar chung. Lab chưa giải thích được vì sao điều đó đổi `push_no_wait`, và vì sao `two_pa` một mình cho nhiều hơn `two_both`.

`queue.Queue` của Python cũng dùng một condvar riêng cho mỗi điều kiện. Ba condition `not_empty`, `not_full` và `all_tasks_done` dùng chung một mutex ([`queue.py`, dòng 38-54](https://github.com/python/cpython/blob/v3.10.12/Lib/queue.py#L38-L54)). `put()` chờ trên `not_full` rồi notify `not_empty` ([dòng 133-152](https://github.com/python/cpython/blob/v3.10.12/Lib/queue.py#L133-L152)), `get()` làm ngược lại ([dòng 165-183](https://github.com/python/cpython/blob/v3.10.12/Lib/queue.py#L165-L183)).

Với hai condvar, mỗi thao tác chọn notify theo số waiter có thể đi tiếp. Quy tắc chung nằm ở [condition_variable.md mục 8](../condition_variable/condition_variable.md): `notify_one` chỉ đủ khi mọi waiter chờ cùng một điều kiện và mỗi lần đổi chỉ cho một waiter đi tiếp.

<div align="center">

| Thao tác | Notify | Lý do |
|:---|:---|:---|
| Push một phần tử | `not_empty.notify_one()` | Một phần tử chỉ cho một consumer đi tiếp |
| Pop một phần tử | `not_full.notify_one()` | Một chỗ trống chỉ cho một producer đi tiếp |
| Push cả lô k phần tử | `not_empty.notify_all()` | Tới k consumer có thể đi tiếp (mục 8.1) |
| `close()` | `notify_all()` trên cả hai | Mọi waiter phải thấy cờ `closed` (mục 5.1) |

</div>

Notify sau unlock là mặc định, như trong push và pop ở mục 3.1. Nó gây ra các lần notify muộn ở mục 3.2, nhưng vòng `while` xử lý được chúng. Chi phí của notify khi còn giữ mutex và sau khi unlock được đo ở [condition_variable.md mục 10.2](../condition_variable/condition_variable.md).

### 3.4. Mất tín hiệu đánh thức

Bên chờ kiểm vị từ khi giữ mutex. Nếu vị từ chưa đúng, `wait` đưa thread vào hàng chờ của condvar rồi mới unlock mutex. Vì vậy bên kia phải đổi `count`, `head`, `tail` khi giữ cùng mutex đó. Nếu bên kia đổi trạng thái mà không lock mutex, lệnh notify có thể rơi vào khoảng giữa lúc bên chờ kiểm vị từ và lúc nó ngủ. Bên chờ khi đó ngủ tiếp dù điều nó chờ đã xảy ra. Lỗi này gọi là mất tín hiệu đánh thức (lost wakeup).

[condition_variable.md mục 4.2](../condition_variable/condition_variable.md) đo lỗi này với ba biến thể của bên notify. Đổi cờ ngoài mutex rồi notify thì mất 224-343 trong 2000 vòng mỗi lần chạy. Đổi cờ ngoài mutex, rồi lock và unlock mutex một lần trước khi notify (biến thể `empty_lock`), thì không mất vòng nào. Đổi cờ trong mutex cũng không mất vòng nào. MDD (MetaDefender Drive, sản phẩm quét file trên ổ đĩa, mục 9) dùng biến thể `empty_lock` khi trả chỗ chứa kết quả (mục 9.2).

### 3.5. Việc nặng trong và ngoài mutex

Consumer lấy phần tử khi giữ mutex, nhưng phải unlock trước khi xử lý nó. Nếu xử lý trong lúc giữ mutex, mỗi lúc chỉ một consumer làm việc, và producer cũng không đẩy thêm được.

Chương trình dưới đây đo điều đó. Hàng đợi có `cap` = 64, một producer, C = 1, 2, 4 hay 8 consumer:

- **Biến thể chính.** Đầu vào duy nhất đổi là chỗ xử lý: `inside` xử lý trước `unlock()`, `outside` unlock, notify `not_full`, rồi mới xử lý.
- **Loại việc.** Việc `io` là `sleep_for(1ms)`, giống một worker chờ server trả lời. Việc `cpu` là vòng lặp bận 200 µs.
- **Dự đoán.** Gọi t là thời gian một lần xử lý, ghi vào chương trình trước khi chạy: 1055 µs cho `io` (1 ms ngủ cộng khoảng 55 µs thức muộn, xem cuối mục) và 200 µs cho `cpu`. `inside` được một phần tử mỗi t bất kể C, `outside` được C phần tử mỗi t. Chương trình in kèm throughput dự đoán này.
- **Biến thể kiểm soát (control).** Mỗi biến thể kiểm soát đổi đúng một đầu vào so với biến thể chính. `inside_prefill` cho mọi phần tử vào hàng từ trước và bỏ producer. `cpu_fixed` thay vòng 200 µs bằng một lượng phép tính cố định.
- **Điều kiện chạy.** Producer chạy trên CPU 11, consumer trên CPU 0, 1, 3, 6, 8, 10, 5, 2. Lab này chạy khi máy dùng pin (`AC online: 0` ở đầu Output), mỗi cấu hình 5 lần.

<details>
<summary>Code (work_in_lock.cpp)</summary>

```cpp
// Heavy work inside vs outside the queue lock (bounded buffer).
// One producer pushes N items into a queue of capacity 64 (one mutex,
// not_full / not_empty, while loops); C consumers pop and process them.
// The only input that changes between the two main variants is where the
// work runs:
//   inside          lock, pop, work, unlock, notify not_full
//   outside         lock, pop, unlock, notify not_full, work
// Control:
//   inside_prefill  inside, but the queue holds all N items before the
//                   consumers start (capacity N + C) and no producer runs,
//                   so the consumers never compete with the producer
// Work kinds:
//   io         std::this_thread::sleep_for(1 ms): a wait on a server
//   cpu        busy loop reading steady_clock until 200 us have passed
//   cpu_fixed  control: a fixed amount of computation, 230000 steps of four
//              independent 64-bit multiply-add chains (about 200 us on one
//              P-core); four multiplies per step keep the core's one 64-bit
//              multiplier busy, so two threads on one core share it
// Producer on CPU 11, consumer i on cons_cpus[i] = 0 1 3 6 8 10 5 2 (one per
// physical P-core first, then SMT siblings); shared_cores names the threads
// that share a physical core.
// Per run: wall time, throughput and the prediction fixed before measuring;
// for the consumers (summed) and the producer: time in lock(), in wait()
// (the relock after the wake-up included) and number of waits; the
// consumers' time in the work and the rest of their lifetime (queue
// operations, notify calls, clock reads).
// queue_at_pop_avg: mean number of items in the queue at a pop, the popped
// one included; streak_avg: mean number of items popped in a row by the same
// consumer; items and work_us_each: per consumer; mhz_each (cpu_fixed only):
// each consumer's CPU frequency read once from cpufreq, after half its share.
//
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread work_in_lock.cpp -o work_in_lock
// Run:   ./work_in_lock <io|cpu|cpu_fixed> <inside|outside|inside_prefill> <consumers> <items> <run>

#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono;
using clk = steady_clock;

static const int queue_capacity = 64;
static const int prod_cpu = 11;
static const int cons_cpus[] = {0, 1, 3, 6, 8, 10, 5, 2};
static const int max_consumers = 8;
static const long fixed_steps = 230000;

// Predicted time of one work call, fixed before the first run:
// io = 1000 us asked + 50 us default timer slack + about 5 us wake-up,
// cpu and cpu_fixed = 200 us (the queue operations add well under 1 us);
// outside with cpu_fixed scales with the physical cores, not the consumers.
static const double io_pred_us = 1055.0;
static const double cpu_pred_us = 200.0;

enum class work_kind { io, cpu, cpu_fixed };

struct bounded_queue {
    std::mutex m;
    std::condition_variable not_full, not_empty;
    std::vector<int> buf;
    int head = 0;
    int count = 0;
};

static bounded_queue q;

struct stats {
    long long lock_ns = 0, wait_ns = 0, work_ns = 0, life_ns = 0;
    long long sum = 0, end_ns = 0, qsum = 0;
    long items = 0, waits = 0;
    int cpu_start = -1, cpu_end = -1, mhz = 0;
};

static work_kind kind = work_kind::io;
static bool inside = false;
static std::atomic<bool> go{false};
static std::atomic<long> produced{0}, consumed{0};
static std::atomic<unsigned long long> sink{0};
static int last_consumer = -1;  // under q.m: who popped the previous item
static long streaks = 0;        // under q.m: pops by another consumer than the previous pop

static long long now_ns() {
    return duration_cast<nanoseconds>(clk::now().time_since_epoch()).count();
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
        std::fprintf(stderr, "pin to cpu %d failed\n", cpu);
        _exit(2);
    }
}

static void wait_for_go(stats* s, int cpu) {
    pin(cpu);
    s->cpu_start = sched_getcpu();
    while (!go.load()) std::this_thread::yield();
}

static void do_work(stats* s, int item) {
    long long t = now_ns();
    if (kind == work_kind::io) {
        std::this_thread::sleep_for(milliseconds(1));
    } else if (kind == work_kind::cpu) {
        clk::time_point end = clk::now() + microseconds(200);
        while (clk::now() < end) {
        }
    } else {
        const unsigned long long m = 6364136223846793005ULL, k = 1442695040888963407ULL;
        unsigned long long a = item, b = a + 1, c = a + 2, d = a + 3;
        for (long i = 0; i < fixed_steps; ++i) {
            a = a * m + k;
            b = b * m + k;
            c = c * m + k;
            d = d * m + k;
        }
        sink.fetch_add(a ^ b ^ c ^ d, std::memory_order_relaxed);
    }
    s->work_ns += now_ns() - t;
}

static void finish(stats* s, long long start) {
    s->end_ns = now_ns();
    s->life_ns = s->end_ns - start;
    s->cpu_end = sched_getcpu();
}

// Recent average clock frequency of a CPU, in MHz (cpufreq sysfs).
static int cpu_mhz(int cpu) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/scaling_cur_freq");
    long khz = 0;
    f >> khz;
    return (int)(khz / 1000);
}

static void consumer(int idx, long mid, stats* s) {
    wait_for_go(s, cons_cpus[idx]);
    long long start = now_ns();
    std::unique_lock<std::mutex> lk(q.m, std::defer_lock);
    for (;;) {
        long long t = now_ns();
        lk.lock();
        s->lock_ns += now_ns() - t;
        while (q.count == 0) {
            t = now_ns();
            ++s->waits;
            q.not_empty.wait(lk);
            s->wait_ns += now_ns() - t;
        }
        int item = q.buf[q.head];
        if (item >= 0) {
            s->qsum += q.count;
            if (last_consumer != idx) ++streaks;
            last_consumer = idx;
        }
        q.head = (q.head + 1) % q.buf.size();
        --q.count;
        if (item >= 0 && inside) do_work(s, item);
        lk.unlock();
        q.not_full.notify_one();
        if (item < 0) break;
        if (!inside) do_work(s, item);
        ++s->items;
        if (kind == work_kind::cpu_fixed && s->items == mid) s->mhz = cpu_mhz(cons_cpus[idx]);
        s->sum += item;
        consumed.fetch_add(1, std::memory_order_relaxed);
    }
    finish(s, start);
}

static void push(int item) {
    q.buf[(q.head + q.count) % q.buf.size()] = item;
    ++q.count;
}

static void producer(int n, int consumers, stats* s) {
    wait_for_go(s, prod_cpu);
    long long start = now_ns();
    std::unique_lock<std::mutex> lk(q.m, std::defer_lock);
    for (int i = 0; i < n + consumers; ++i) {
        long long t = now_ns();
        lk.lock();
        s->lock_ns += now_ns() - t;
        while (q.count == (int)q.buf.size()) {
            t = now_ns();
            ++s->waits;
            q.not_full.wait(lk);
            s->wait_ns += now_ns() - t;
        }
        push(i < n ? i : -1);  // -1: one stop item per consumer
        lk.unlock();
        q.not_empty.notify_one();
        produced.fetch_add(1, std::memory_order_relaxed);
    }
    finish(s, start);
}

static std::string siblings(int cpu) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/thread_siblings_list");
    std::string s;
    f >> s;
    return s;
}

int main(int argc, char** argv) {
    if (argc != 6) {
        std::fprintf(stderr, "usage: %s <io|cpu|cpu_fixed> <inside|outside|inside_prefill> <consumers> <items> <run>\n",
                     argv[0]);
        return 1;
    }
    std::string work = argv[1], variant = argv[2];
    kind = work == "io" ? work_kind::io : work == "cpu" ? work_kind::cpu : work_kind::cpu_fixed;
    inside = variant != "outside";
    bool prefill = variant == "inside_prefill";
    int consumers = std::atoi(argv[3]);
    int n = std::atoi(argv[4]);
    int run = std::atoi(argv[5]);
    if (consumers < 1 || consumers > max_consumers || n < 1) return 1;

    std::mutex wd_m;
    std::condition_variable wd_cv;
    bool done = false;
    std::thread watchdog([&] {
        std::unique_lock<std::mutex> lk(wd_m);
        if (!wd_cv.wait_for(lk, seconds(60), [&] { return done; })) {
            std::printf("HANG run=%d produced=%ld consumed=%ld of %d\n", run, produced.load(), consumed.load(), n);
            std::fflush(stdout);
            _exit(3);
        }
    });

    stats ps;
    std::vector<stats> cs(consumers);
    std::vector<std::thread> threads;
    if (prefill) {
        q.buf.resize(n + consumers);
        for (int i = 0; i < n + consumers; ++i) push(i < n ? i : -1);
    } else {
        q.buf.resize(queue_capacity);
        threads.emplace_back(producer, n, consumers, &ps);
    }
    long mid = std::max(1, n / (2 * consumers));
    for (int i = 0; i < consumers; ++i) threads.emplace_back(consumer, i, mid, &cs[i]);
    std::this_thread::sleep_for(milliseconds(50));
    long long t0 = now_ns();
    go.store(true);
    for (auto& t : threads) t.join();
    {
        std::lock_guard<std::mutex> lk(wd_m);
        done = true;
    }
    wd_cv.notify_one();
    watchdog.join();

    long long end = 0, lock_ns = 0, wait_ns = 0, work_ns = 0, life_ns = 0, sum = 0, qsum = 0;
    long items = 0, waits = 0;
    bool pinned = prefill || (ps.cpu_start == prod_cpu && ps.cpu_end == prod_cpu);
    std::string cpus, counts, each, mhz;
    for (int i = 0; i < consumers; ++i) {
        const stats& s = cs[i];
        end = std::max(end, s.end_ns);
        lock_ns += s.lock_ns;
        wait_ns += s.wait_ns;
        work_ns += s.work_ns;
        life_ns += s.life_ns;
        waits += s.waits;
        items += s.items;
        sum += s.sum;
        qsum += s.qsum;
        pinned = pinned && s.cpu_start == cons_cpus[i] && s.cpu_end == cons_cpus[i];
        const char* sep = i ? "," : "";
        cpus += sep + std::to_string(s.cpu_start);
        counts += sep + std::to_string(s.items);
        char b[32];
        std::snprintf(b, sizeof(b), "%s%.1f", sep, s.items ? s.work_ns / 1e3 / s.items : 0.0);
        each += b;
        mhz += sep + std::to_string(s.mhz);
    }
    bool ok = items == n && sum == (long long)n * (n - 1) / 2;
    double wall_ms = (end - t0) / 1e6;
    double tput = n / (wall_ms / 1e3);
    std::vector<std::string> cores;
    for (int i = 0; i < consumers; ++i)
        if (std::find(cores.begin(), cores.end(), siblings(cons_cpus[i])) == cores.end())
            cores.push_back(siblings(cons_cpus[i]));
    int parallel = inside ? 1 : kind == work_kind::cpu_fixed ? (int)cores.size() : consumers;
    double pred = parallel * 1e6 / (kind == work_kind::io ? io_pred_us : cpu_pred_us);

    std::vector<int> all_cpus;
    std::vector<std::string> names;
    if (!prefill) {
        all_cpus.push_back(prod_cpu);
        names.push_back("p");
    }
    for (int i = 0; i < consumers; ++i) {
        all_cpus.push_back(cons_cpus[i]);
        names.push_back("c" + std::to_string(i));
    }
    std::string shared;
    for (size_t i = 0; i < all_cpus.size(); ++i)
        for (size_t j = i + 1; j < all_cpus.size(); ++j)
            if (siblings(all_cpus[i]) == siblings(all_cpus[j]))
                shared += (shared.empty() ? "" : ",") + names[i] + "+" + names[j];
    if (shared.empty()) shared = "none";

    std::printf("run=%d work=%s variant=%s C=%d N=%d wall_ms=%.1f items_per_s=%.0f pred_items_per_s=%.0f "
                "ratio=%.2f work_us=%.1f c_lock_ms=%.1f c_wait_ms=%.1f c_waits=%ld c_work_ms=%.1f c_rest_ms=%.1f "
                "p_lock_ms=%.1f p_wait_ms=%.1f p_waits=%ld check=%s\n",
                run, work.c_str(), variant.c_str(), consumers, n, wall_ms, tput, pred, tput / pred,
                work_ns / 1e3 / n, lock_ns / 1e6, wait_ns / 1e6, waits, work_ns / 1e6,
                (life_ns - lock_ns - wait_ns - work_ns) / 1e6, ps.lock_ns / 1e6, ps.wait_ns / 1e6, ps.waits,
                ok ? "ok" : "BAD");
    std::printf("  p_cpu=%s c_cpu=%s pinned=%s shared_cores=%s slack_ns=%d queue_at_pop_avg=%.1f streak_avg=%.1f "
                "items=%s work_us_each=%s\n",
                prefill ? "none" : std::to_string(ps.cpu_start).c_str(), cpus.c_str(), pinned ? "yes" : "NO",
                shared.c_str(), prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0), (double)qsum / n, (double)n / streaks,
                counts.c_str(), each.c_str());
    if (kind == work_kind::cpu_fixed) std::printf("  mhz_each=%s\n", mhz.c_str());
    return ok && pinned ? 0 : 4;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs every work_in_lock configuration 5 times, round-robin, each run under
# the shared lab lock; prints the conditions and appends the run lines to
# runs.txt. Main grid: io and cpu work, inside and outside, 1 2 4 8
# consumers. Controls: inside_prefill (io, cpu; 1 4 8 consumers) and
# cpu_fixed outside (1 2 4 8 consumers).
set -u
lock=${LOCK:-/tmp/lab.lock}
cpus="0 1 2 3 5 6 8 10 11"
echo "AC online: $(cat /sys/class/power_supply/AC/online)"
echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo), timer slack of this shell: $(cat /proc/self/timerslack_ns) ns"
for c in ${cpus}; do
    f=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c}: governor $(cat "${f}/cpufreq/scaling_governor"), EPP $(cat "${f}/cpufreq/energy_performance_preference"), max $(( $(cat "${f}/cpufreq/cpuinfo_max_freq") / 1000 )) MHz, core siblings $(cat "${f}/topology/thread_siblings_list")"
done
line="cpu0 idle states (exit latency/target residency):"
for s in /sys/devices/system/cpu/cpu0/cpuidle/state*; do
    line="${line} $(cat "${s}/name") $(cat "${s}/latency")/$(cat "${s}/residency") us,"
done
echo "${line%,}"
echo "load before: $(cut -d' ' -f1-3 /proc/loadavg)"
one() {
    flock "${lock}" ./work_in_lock "$@" | tee -a runs.txt
}
: > runs.txt
start=$(date +%s)
for run in 1 2 3 4 5; do
    for work in io cpu; do
        if [ "${work}" = io ]; then n=2000; else n=10000; fi
        for variant in inside outside; do
            for c in 1 2 4 8; do
                one "${work}" "${variant}" "${c}" "${n}" "${run}"
            done
        done
        for c in 1 4 8; do
            one "${work}" inside_prefill "${c}" "${n}" "${run}"
        done
    done
    for c in 1 2 4 8; do
        one cpu_fixed outside "${c}" 10000 "${run}"
    done
done
echo "elapsed: $(( $(date +%s) - start )) s"
echo "load after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summary of the work_in_lock runs in runs.txt.
# Table 1: per (work, variant, consumers) the number of runs, median and
#   min-max throughput, the prediction, median/prediction, and the speedup
#   over 1 consumer of the same work and variant (median / median).
# Table 2: medians of the internal values: one work call, consumer time
#   blocked (lock + wait, summed over consumers), producer time in lock() and
#   in wait(), queue length at a pop, items popped in a row by one consumer,
#   and for inside variants the time no consumer was working
#   (wall - summed work; works cannot overlap there) per item.
# Table 3 (cpu_fixed): clock cycles per step of the work loop, from each
#   consumer's time per item and its CPU's frequency, for consumers alone on
#   a physical core and consumers that share one with another consumer.
# Run: python3 -I sum.py runs.txt
import statistics
import sys

steps = 230000  # fixed_steps in work_in_lock.cpp
med = statistics.median


def parse(path):
    runs = []
    for line in open(path):
        fields = dict(kv.split("=", 1) for kv in line.split())
        if "run" in fields:
            runs.append(fields)
        elif runs:
            runs[-1].update(fields)
    return runs


def f(r, key):
    return float(r[key])


def main():
    groups = {}
    for r in parse(sys.argv[1]):
        groups.setdefault((r["work"], r["variant"], int(r["C"])), []).append(r)
    order = {"io": 0, "cpu": 1, "cpu_fixed": 2}
    keys = sorted(groups, key=lambda k: (order[k[0]], k[1], k[2]))

    print("work      variant        C runs items_per_s median [min-max]  pred  ratio speedup")
    for k in keys:
        rs = groups[k]
        tput = [f(r, "items_per_s") for r in rs]
        base = med(f(r, "items_per_s") for r in groups[(k[0], k[1], 1)])
        pred = f(rs[0], "pred_items_per_s")
        rng = f"[{min(tput):.0f}-{max(tput):.0f}]"
        print(f"{k[0]:9} {k[1]:14} {k[2]} {len(rs):4} {med(tput):18.0f} {rng:13} {pred:5.0f} {med(tput) / pred:6.2f} "
              f"{med(tput) / base:7.2f}")

    print()
    print("work      variant        C work_us c_blocked_ms p_lock_ms p_wait_ms queue streak no_work_us_per_item")
    for k in keys:
        rs = groups[k]
        no_work = "-"
        if k[1] != "outside":
            no_work = f"{med((f(r, 'wall_ms') - f(r, 'c_work_ms')) * 1e3 / f(r, 'N') for r in rs):.1f}"
        print(f"{k[0]:9} {k[1]:14} {k[2]} {med(f(r, 'work_us') for r in rs):7.1f} "
              f"{med(f(r, 'c_lock_ms') + f(r, 'c_wait_ms') for r in rs):12.1f} "
              f"{med(f(r, 'p_lock_ms') for r in rs):9.1f} {med(f(r, 'p_wait_ms') for r in rs):9.1f} "
              f"{med(f(r, 'queue_at_pop_avg') for r in rs):5.1f} {med(f(r, 'streak_avg') for r in rs):6.1f} "
              f"{no_work:>19}")

    print()
    print("cpu_fixed outside: cycles per step = work_us_each * mhz_each / steps, median over runs and consumers")
    print("C  alone: consumers cycles/step MHz   shared: consumers cycles/step MHz")
    for k in keys:
        if k[0] != "cpu_fixed":
            continue
        cls = {"alone": [], "shared": []}
        for r in groups[k]:
            pairs = [p.split("+") for p in r["shared_cores"].split(",") if "+" in p]
            shared = {t for p in pairs if all(x.startswith("c") for x in p) for t in p}
            us = [float(x) for x in r["work_us_each"].split(",")]
            mhz = [float(x) for x in r["mhz_each"].split(",")]
            for i, (u, m) in enumerate(zip(us, mhz)):
                cls["shared" if f"c{i}" in shared else "alone"].append((u * m / steps, m))
        line = f"{k[2]}"
        for name in ("alone", "shared"):
            v = cls[name]
            if v:
                line += f"  {name}: {len(v) // len(groups[k]):9} {med(c for c, _ in v):11.2f} {med(m for _, m in v):4.0f}"
        print(line)


main()
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread work_in_lock.cpp -o work_in_lock
chmod +x run.sh
./run.sh
# -> AC online: 0
# -> no_turbo: 0, timer slack of this shell: 50000 ns
# -> cpu0: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 0,5
# -> cpu1: governor powersave, EPP balance_performance, max 5000 MHz, core siblings 1-2
# -> cpu2: governor powersave, EPP balance_performance, max 5000 MHz, core siblings 1-2
# -> cpu3: governor powersave, EPP balance_performance, max 5000 MHz, core siblings 3-4
# -> cpu5: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 0,5
# -> cpu6: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 6-7
# -> cpu8: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 8-9
# -> cpu10: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 10-11
# -> cpu11: governor powersave, EPP balance_performance, max 4700 MHz, core siblings 10-11
# -> cpu0 idle states (exit latency/target residency): POLL 0/0 us, C1E 1/1 us, C6 140/420 us, C10 310/930 us
# -> load before: 2.38 2.70 2.72
# -> run=1 work=io variant=inside C=1 N=2000 wall_ms=2113.1 items_per_s=946 pred_items_per_s=948 ratio=1.00 work_us=1054.7 c_lock_ms=0.1 c_wait_ms=0.8 c_waits=74 c_work_ms=2109.4 c_rest_ms=2.8 p_lock_ms=2098.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=16.5 streak_avg=2000.0 items=2000 work_us_each=1054.7
# -> run=1 work=io variant=inside C=2 N=2000 wall_ms=2118.3 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1054.4 c_lock_ms=21.4 c_wait_ms=2103.7 c_waits=175 c_work_ms=2108.7 c_rest_ms=2.8 p_lock_ms=2113.3 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=9.9 streak_avg=30.3 items=1143,857 work_us_each=1054.3,1054.5
# -> run=1 work=io variant=inside C=4 N=2000 wall_ms=2151.6 items_per_s=930 pred_items_per_s=948 ratio=0.98 work_us=1059.5 c_lock_ms=16.2 c_wait_ms=6467.7 c_waits=1522 c_work_ms=2119.0 c_rest_ms=3.3 p_lock_ms=2139.8 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=3.9 streak_avg=3.4 items=548,499,475,478 work_us_each=1053.3,1074.9,1054.9,1055.1
# -> run=1 work=io variant=inside C=8 N=2000 wall_ms=2181.2 items_per_s=917 pred_items_per_s=948 ratio=0.97 work_us=1054.6 c_lock_ms=28.5 c_wait_ms=15308.0 c_waits=1782 c_work_ms=2109.3 c_rest_ms=3.2 p_lock_ms=2142.9 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.3 streak_avg=3.6 items=285,170,98,64,96,579,336,372 work_us_each=1053.8,1054.4,1053.8,1055.0,1054.6,1052.7,1053.4,1059.6
# -> run=1 work=io variant=outside C=1 N=2000 wall_ms=2112.4 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.5 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2109.0 c_rest_ms=3.3 p_lock_ms=0.1 p_wait_ms=2043.9 p_waits=1936 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=2000.0 items=2000 work_us_each=1054.5
# -> run=1 work=io variant=outside C=2 N=2000 wall_ms=1056.8 items_per_s=1892 pred_items_per_s=1896 ratio=1.00 work_us=1055.2 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=1 c_work_ms=2110.4 c_rest_ms=3.1 p_lock_ms=0.1 p_wait_ms=1020.8 p_waits=1829 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=1.0 items=1001,999 work_us_each=1054.1,1056.3
# -> run=1 work=io variant=outside C=4 N=2000 wall_ms=529.4 items_per_s=3778 pred_items_per_s=3791 ratio=1.00 work_us=1056.7 c_lock_ms=0.2 c_wait_ms=0.1 c_waits=3 c_work_ms=2113.5 c_rest_ms=3.0 p_lock_ms=0.1 p_wait_ms=511.4 p_waits=1751 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.9 streak_avg=1.0 items=501,500,500,499 work_us_each=1054.9,1057.2,1057.2,1057.6
# -> run=1 work=io variant=outside C=8 N=2000 wall_ms=268.4 items_per_s=7451 pred_items_per_s=7583 ratio=0.98 work_us=1067.9 c_lock_ms=2.1 c_wait_ms=2.0 c_waits=8 c_work_ms=2135.8 c_rest_ms=2.7 p_lock_ms=0.5 p_wait_ms=258.6 p_waits=1525 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.9 streak_avg=1.0 items=253,252,239,250,250,253,253,250 work_us_each=1053.9,1060.7,1116.7,1066.9,1068.1,1056.3,1057.9,1065.2
# -> run=1 work=io variant=inside_prefill C=1 N=2000 wall_ms=2108.2 items_per_s=949 pred_items_per_s=948 ratio=1.00 work_us=1053.9 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2107.8 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1001.5 streak_avg=2000.0 items=2000 work_us_each=1053.9
# -> run=1 work=io variant=inside_prefill C=4 N=2000 wall_ms=2114.7 items_per_s=946 pred_items_per_s=948 ratio=1.00 work_us=1055.9 c_lock_ms=6344.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2111.8 c_rest_ms=2.7 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1004.5 streak_avg=1000.0 items=1383,0,617,0 work_us_each=1054.7,0.0,1058.5,0.0
# -> run=1 work=io variant=inside_prefill C=8 N=2000 wall_ms=2118.6 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1057.7 c_lock_ms=14828.6 c_wait_ms=0.0 c_waits=0 c_work_ms=2115.5 c_rest_ms=2.6 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=1008.5 streak_avg=2000.0 items=0,0,0,0,2000,0,0,0 work_us_each=0.0,0.0,0.0,0.0,1057.7,0.0,0.0,0.0
# -> run=1 work=cpu variant=inside C=1 N=10000 wall_ms=2013.9 items_per_s=4966 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=4.9 c_waits=712 c_work_ms=2000.5 c_rest_ms=8.3 p_lock_ms=1982.4 p_wait_ms=25.9 p_waits=2 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.4 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=1 work=cpu variant=inside C=2 N=10000 wall_ms=2033.5 items_per_s=4918 pred_items_per_s=5000 ratio=0.98 work_us=200.8 c_lock_ms=0.3 c_wait_ms=2048.6 c_waits=1352 c_work_ms=2008.4 c_rest_ms=9.6 p_lock_ms=2025.5 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=9.8 streak_avg=33.2 items=5092,4908 work_us_each=201.6,200.1
# -> run=1 work=cpu variant=inside C=4 N=10000 wall_ms=2120.2 items_per_s=4717 pred_items_per_s=5000 ratio=0.94 work_us=200.1 c_lock_ms=8.3 c_wait_ms=6455.5 c_waits=8275 c_work_ms=2001.3 c_rest_ms=15.6 p_lock_ms=2037.5 p_wait_ms=12.9 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=3.6 streak_avg=3.1 items=2596,2272,2539,2593 work_us_each=200.1,200.2,200.1,200.1
# -> run=1 work=cpu variant=inside C=8 N=10000 wall_ms=2115.9 items_per_s=4726 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=14.1 c_wait_ms=14895.8 c_waits=8846 c_work_ms=2001.2 c_rest_ms=15.6 p_lock_ms=2078.2 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.1 streak_avg=3.7 items=1272,886,1040,1306,1105,2300,1131,960 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=1 work=cpu variant=outside C=1 N=10000 wall_ms=2010.5 items_per_s=4974 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.5 c_rest_ms=9.9 p_lock_ms=0.5 p_wait_ms=1992.9 p_waits=9902 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=1 work=cpu variant=outside C=2 N=10000 wall_ms=1003.6 items_per_s=9965 pred_items_per_s=10000 ratio=1.00 work_us=200.0 c_lock_ms=0.4 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.5 c_rest_ms=6.2 p_lock_ms=0.4 p_wait_ms=994.3 p_waits=4966 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.3 streak_avg=1.9 items=5000,5000 work_us_each=200.0,200.0
# -> run=1 work=cpu variant=outside C=4 N=10000 wall_ms=502.8 items_per_s=19890 pred_items_per_s=20000 ratio=0.99 work_us=200.0 c_lock_ms=0.4 c_wait_ms=0.6 c_waits=4 c_work_ms=2000.5 c_rest_ms=9.3 p_lock_ms=0.4 p_wait_ms=495.6 p_waits=8017 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.5 streak_avg=1.0 items=2501,2502,2500,2497 work_us_each=200.0,200.0,200.0,200.0
# -> run=1 work=cpu variant=outside C=8 N=10000 wall_ms=251.3 items_per_s=39788 pred_items_per_s=40000 ratio=0.99 work_us=200.1 c_lock_ms=1.1 c_wait_ms=0.1 c_waits=5 c_work_ms=2000.7 c_rest_ms=7.9 p_lock_ms=0.3 p_wait_ms=247.4 p_waits=5608 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=1.0 items=1250,1250,1250,1249,1249,1251,1250,1251 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=1 work=cpu variant=inside_prefill C=1 N=10000 wall_ms=2001.0 items_per_s=4998 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.4 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5001.5 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=1 work=cpu variant=inside_prefill C=4 N=10000 wall_ms=2009.1 items_per_s=4977 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=6027.5 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=8.5 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5004.5 streak_avg=10000.0 items=10000,0,0,0 work_us_each=200.0,0.0,0.0,0.0
# -> run=1 work=cpu variant=inside_prefill C=8 N=10000 wall_ms=2008.8 items_per_s=4978 pred_items_per_s=5000 ratio=1.00 work_us=200.1 c_lock_ms=14061.6 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.8 c_rest_ms=7.8 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=5008.5 streak_avg=10000.0 items=0,10000,0,0,0,0,0,0 work_us_each=0.0,200.1,0.0,0.0,0.0,0.0,0.0,0.0
# -> run=1 work=cpu_fixed variant=outside C=1 N=10000 wall_ms=2021.8 items_per_s=4946 pred_items_per_s=5000 ratio=0.99 work_us=201.2 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2012.0 c_rest_ms=9.6 p_lock_ms=0.4 p_wait_ms=2004.0 p_waits=9935 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=201.2
# ->   mhz_each=4700
# -> run=1 work=cpu_fixed variant=outside C=2 N=10000 wall_ms=1009.2 items_per_s=9909 pred_items_per_s=10000 ratio=0.99 work_us=200.8 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2008.2 c_rest_ms=9.9 p_lock_ms=0.4 p_wait_ms=998.4 p_waits=9710 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=4993,5007 work_us_each=201.1,200.5
# ->   mhz_each=4344,4700
# -> run=1 work=cpu_fixed variant=outside C=4 N=10000 wall_ms=549.4 items_per_s=18202 pred_items_per_s=20000 ratio=0.91 work_us=218.7 c_lock_ms=0.3 c_wait_ms=0.0 c_waits=2 c_work_ms=2187.5 c_rest_ms=9.6 p_lock_ms=0.4 p_wait_ms=541.8 p_waits=8649 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.5 streak_avg=1.0 items=2415,2583,2588,2414 work_us_each=226.4,211.8,211.3,226.5
# ->   mhz_each=4164,4450,4299,4164
# -> run=1 work=cpu_fixed variant=outside C=8 N=10000 wall_ms=394.8 items_per_s=25331 pred_items_per_s=30000 ratio=0.84 work_us=314.5 c_lock_ms=0.5 c_wait_ms=0.1 c_waits=7 c_work_ms=3145.4 c_rest_ms=11.0 p_lock_ms=0.7 p_wait_ms=387.7 p_waits=8713 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.6 streak_avg=1.0 items=816,879,1752,1626,1626,1605,816,880 work_us_each=482.1,447.2,224.2,241.6,241.7,245.1,482.2,447.0
# ->   mhz_each=3943,4171,4200,3699,3700,3700,3943,4171
# -> run=2 work=io variant=inside C=1 N=2000 wall_ms=2111.2 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1053.7 c_lock_ms=0.1 c_wait_ms=0.8 c_waits=66 c_work_ms=2107.5 c_rest_ms=2.8 p_lock_ms=2109.8 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=18.5 streak_avg=2000.0 items=2000 work_us_each=1053.7
# -> run=2 work=io variant=inside C=2 N=2000 wall_ms=2119.3 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1053.8 c_lock_ms=0.1 c_wait_ms=2127.8 c_waits=159 c_work_ms=2107.7 c_rest_ms=2.9 p_lock_ms=2037.4 p_wait_ms=67.6 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=11.8 streak_avg=36.4 items=1080,920 work_us_each=1054.3,1053.3
# -> run=2 work=io variant=inside C=4 N=2000 wall_ms=2147.3 items_per_s=931 pred_items_per_s=948 ratio=0.98 work_us=1058.0 c_lock_ms=7.1 c_wait_ms=6462.6 c_waits=1784 c_work_ms=2116.0 c_rest_ms=3.3 p_lock_ms=2133.9 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=2.8 streak_avg=2.9 items=570,631,404,395 work_us_each=1056.4,1053.3,1072.1,1053.3
# -> run=2 work=io variant=inside C=8 N=2000 wall_ms=2194.5 items_per_s=911 pred_items_per_s=948 ratio=0.96 work_us=1057.9 c_lock_ms=70.8 c_wait_ms=15364.5 c_waits=1889 c_work_ms=2115.9 c_rest_ms=3.3 p_lock_ms=2152.8 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=2.9 streak_avg=3.3 items=270,251,166,39,202,422,327,323 work_us_each=1053.1,1065.7,1090.3,1054.3,1052.7,1053.3,1053.1,1053.8
# -> run=2 work=io variant=outside C=1 N=2000 wall_ms=2112.2 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.4 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=1 c_work_ms=2108.8 c_rest_ms=3.3 p_lock_ms=0.1 p_wait_ms=2043.6 p_waits=1937 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=2000.0 items=2000 work_us_each=1054.4
# -> run=2 work=io variant=outside C=2 N=2000 wall_ms=1078.2 items_per_s=1855 pred_items_per_s=1896 ratio=0.98 work_us=1076.6 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2153.1 c_rest_ms=3.0 p_lock_ms=0.1 p_wait_ms=1043.5 p_waits=1613 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.8 streak_avg=1.1 items=1006,994 work_us_each=1070.3,1082.9
# -> run=2 work=io variant=outside C=4 N=2000 wall_ms=535.6 items_per_s=3734 pred_items_per_s=3791 ratio=0.98 work_us=1068.3 c_lock_ms=0.3 c_wait_ms=0.1 c_waits=2 c_work_ms=2136.6 c_rest_ms=3.0 p_lock_ms=0.1 p_wait_ms=517.7 p_waits=1547 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.7 streak_avg=1.0 items=503,493,502,502 work_us_each=1063.2,1083.0,1063.9,1063.4
# -> run=2 work=io variant=outside C=8 N=2000 wall_ms=266.0 items_per_s=7518 pred_items_per_s=7583 ratio=0.99 work_us=1059.7 c_lock_ms=0.4 c_wait_ms=0.1 c_waits=6 c_work_ms=2119.4 c_rest_ms=2.6 p_lock_ms=0.1 p_wait_ms=256.0 p_waits=1287 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.5 streak_avg=1.0 items=251,249,248,250,251,251,251,249 work_us_each=1054.3,1064.1,1071.1,1059.6,1054.2,1055.2,1054.2,1065.2
# -> run=2 work=io variant=inside_prefill C=1 N=2000 wall_ms=2130.0 items_per_s=939 pred_items_per_s=948 ratio=0.99 work_us=1064.6 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2129.3 c_rest_ms=0.6 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1001.5 streak_avg=2000.0 items=2000 work_us_each=1064.6
# -> run=2 work=io variant=inside_prefill C=4 N=2000 wall_ms=2111.2 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.1 c_lock_ms=6333.4 c_wait_ms=0.0 c_waits=0 c_work_ms=2108.2 c_rest_ms=2.6 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1004.5 streak_avg=1000.0 items=1925,75,0,0 work_us_each=1054.1,1055.4,0.0,0.0
# -> run=2 work=io variant=inside_prefill C=8 N=2000 wall_ms=2114.0 items_per_s=946 pred_items_per_s=948 ratio=1.00 work_us=1055.5 c_lock_ms=14797.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2111.1 c_rest_ms=2.5 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=1008.5 streak_avg=2000.0 items=0,0,0,0,2000,0,0,0 work_us_each=0.0,0.0,0.0,0.0,1055.5,0.0,0.0,0.0
# -> run=2 work=cpu variant=inside C=1 N=10000 wall_ms=2014.8 items_per_s=4963 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=5.8 c_waits=623 c_work_ms=2000.4 c_rest_ms=8.4 p_lock_ms=1986.8 p_wait_ms=25.9 p_waits=2 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=11.9 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=2 work=cpu variant=inside C=2 N=10000 wall_ms=2030.7 items_per_s=4924 pred_items_per_s=5000 ratio=0.98 work_us=200.1 c_lock_ms=0.4 c_wait_ms=2050.1 c_waits=1316 c_work_ms=2001.2 c_rest_ms=9.6 p_lock_ms=2008.6 p_wait_ms=12.9 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.0 streak_avg=39.4 items=3966,6034 work_us_each=200.1,200.1
# -> run=2 work=cpu variant=inside C=4 N=10000 wall_ms=2110.1 items_per_s=4739 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=0.9 c_wait_ms=6422.7 c_waits=8718 c_work_ms=2001.2 c_rest_ms=15.6 p_lock_ms=2054.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=3.2 streak_avg=2.9 items=2553,2326,2466,2655 work_us_each=200.1,200.1,200.1,200.1
# -> run=2 work=cpu variant=inside C=8 N=10000 wall_ms=2110.6 items_per_s=4738 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=3.0 c_wait_ms=14865.0 c_waits=8587 c_work_ms=2001.2 c_rest_ms=15.5 p_lock_ms=2069.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.5 streak_avg=3.7 items=1151,974,1036,1567,1229,2111,1072,860 work_us_each=200.1,200.1,200.1,200.1,200.2,200.1,200.1,200.1
# -> run=2 work=cpu variant=outside C=1 N=10000 wall_ms=2010.3 items_per_s=4974 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.5 c_rest_ms=9.6 p_lock_ms=0.4 p_wait_ms=1992.8 p_waits=9896 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=2 work=cpu variant=outside C=2 N=10000 wall_ms=1003.6 items_per_s=9965 pred_items_per_s=10000 ratio=1.00 work_us=200.0 c_lock_ms=0.4 c_wait_ms=0.0 c_waits=2 c_work_ms=2000.4 c_rest_ms=6.3 p_lock_ms=0.5 p_wait_ms=994.2 p_waits=4965 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.3 streak_avg=1.9 items=5000,5000 work_us_each=200.0,200.0
# -> run=2 work=cpu variant=outside C=4 N=10000 wall_ms=502.7 items_per_s=19894 pred_items_per_s=20000 ratio=0.99 work_us=200.1 c_lock_ms=0.6 c_wait_ms=1.6 c_waits=5 c_work_ms=2001.1 c_rest_ms=7.1 p_lock_ms=0.4 p_wait_ms=496.3 p_waits=5450 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=1.0 items=2501,2500,2498,2501 work_us_each=200.0,200.2,200.1,200.1
# -> run=2 work=cpu variant=outside C=8 N=10000 wall_ms=251.3 items_per_s=39793 pred_items_per_s=40000 ratio=0.99 work_us=200.1 c_lock_ms=1.4 c_wait_ms=0.8 c_waits=8 c_work_ms=2000.6 c_rest_ms=7.0 p_lock_ms=0.3 p_wait_ms=247.6 p_waits=4480 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.7 streak_avg=1.0 items=1251,1250,1251,1250,1247,1251,1250,1250 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=2 work=cpu variant=inside_prefill C=1 N=10000 wall_ms=2001.0 items_per_s=4997 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.4 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5001.5 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=2 work=cpu variant=inside_prefill C=4 N=10000 wall_ms=2009.3 items_per_s=4977 pred_items_per_s=5000 ratio=1.00 work_us=200.1 c_lock_ms=6028.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.8 c_rest_ms=8.3 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5004.5 streak_avg=5000.0 items=1,9999,0,0 work_us_each=200.1,200.1,0.0,0.0
# -> run=2 work=cpu variant=inside_prefill C=8 N=10000 wall_ms=2012.0 items_per_s=4970 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=14073.9 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.4 c_rest_ms=8.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=5008.5 streak_avg=10000.0 items=10000,0,0,0,0,0,0,0 work_us_each=200.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0
# -> run=2 work=cpu_fixed variant=outside C=1 N=10000 wall_ms=2006.2 items_per_s=4985 pred_items_per_s=5000 ratio=1.00 work_us=199.6 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=1996.3 c_rest_ms=9.7 p_lock_ms=0.4 p_wait_ms=1988.1 p_waits=9932 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=199.6
# ->   mhz_each=4700
# -> run=2 work=cpu_fixed variant=outside C=2 N=10000 wall_ms=1005.9 items_per_s=9941 pred_items_per_s=10000 ratio=0.99 work_us=200.2 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2001.7 c_rest_ms=9.9 p_lock_ms=0.4 p_wait_ms=994.8 p_waits=9760 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=5047,4953 work_us_each=198.3,202.1
# ->   mhz_each=4700,4600
# -> run=2 work=cpu_fixed variant=outside C=4 N=10000 wall_ms=558.9 items_per_s=17894 pred_items_per_s=20000 ratio=0.89 work_us=222.3 c_lock_ms=0.2 c_wait_ms=1.4 c_waits=4 c_work_ms=2223.3 c_rest_ms=10.2 p_lock_ms=0.4 p_wait_ms=551.0 p_waits=9238 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.5 streak_avg=1.0 items=2430,2559,2588,2423 work_us_each=228.9,216.8,214.8,229.6
# ->   mhz_each=4099,4273,4393,4100
# -> run=2 work=cpu_fixed variant=outside C=8 N=10000 wall_ms=410.2 items_per_s=24379 pred_items_per_s=30000 ratio=0.81 work_us=326.9 c_lock_ms=0.6 c_wait_ms=0.0 c_waits=1 c_work_ms=3268.7 c_rest_ms=11.2 p_lock_ms=0.9 p_wait_ms=401.8 p_waits=8531 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.7 streak_avg=1.0 items=809,894,1781,1612,1609,1592,809,894 work_us_each=505.4,457.0,229.2,253.4,253.8,256.8,505.2,457.2
# ->   mhz_each=3700,4099,3900,3700,3700,3682,3700,4097
# -> run=3 work=io variant=inside C=1 N=2000 wall_ms=2111.9 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.1 c_lock_ms=0.1 c_wait_ms=0.8 c_waits=78 c_work_ms=2108.2 c_rest_ms=2.8 p_lock_ms=2098.9 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=16.0 streak_avg=2000.0 items=2000 work_us_each=1054.1
# -> run=3 work=io variant=inside C=2 N=2000 wall_ms=2127.2 items_per_s=940 pred_items_per_s=948 ratio=0.99 work_us=1059.1 c_lock_ms=0.1 c_wait_ms=2133.3 c_waits=160 c_work_ms=2118.1 c_rest_ms=2.9 p_lock_ms=2021.9 p_wait_ms=67.6 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=12.4 streak_avg=40.0 items=1132,868 work_us_each=1053.8,1065.9
# -> run=3 work=io variant=inside C=4 N=2000 wall_ms=2148.8 items_per_s=931 pred_items_per_s=948 ratio=0.98 work_us=1057.5 c_lock_ms=32.9 c_wait_ms=6444.2 c_waits=590 c_work_ms=2115.0 c_rest_ms=2.8 p_lock_ms=2138.6 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=9.8 streak_avg=11.3 items=595,981,305,119 work_us_each=1053.8,1055.1,1058.4,1093.3
# -> run=3 work=io variant=inside C=8 N=2000 wall_ms=2181.2 items_per_s=917 pred_items_per_s=948 ratio=0.97 work_us=1055.7 c_lock_ms=1.2 c_wait_ms=15332.6 c_waits=1619 c_work_ms=2111.5 c_rest_ms=3.1 p_lock_ms=2142.2 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=4.1 streak_avg=4.3 items=445,186,127,52,139,566,309,176 work_us_each=1053.4,1066.3,1054.3,1054.9,1053.6,1055.8,1055.1,1054.2
# -> run=3 work=io variant=outside C=1 N=2000 wall_ms=2114.5 items_per_s=946 pred_items_per_s=948 ratio=1.00 work_us=1055.6 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=1 c_work_ms=2111.2 c_rest_ms=3.2 p_lock_ms=0.1 p_wait_ms=2045.9 p_waits=1937 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=2000.0 items=2000 work_us_each=1055.6
# -> run=3 work=io variant=outside C=2 N=2000 wall_ms=1060.2 items_per_s=1886 pred_items_per_s=1896 ratio=1.00 work_us=1058.3 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2116.5 c_rest_ms=3.1 p_lock_ms=0.1 p_wait_ms=1025.5 p_waits=1686 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.9 streak_avg=1.1 items=1004,996 work_us_each=1054.4,1062.2
# -> run=3 work=io variant=outside C=4 N=2000 wall_ms=530.1 items_per_s=3773 pred_items_per_s=3791 ratio=1.00 work_us=1057.6 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=2 c_work_ms=2115.2 c_rest_ms=3.1 p_lock_ms=0.1 p_wait_ms=512.1 p_waits=1773 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=1.0 items=502,499,498,501 work_us_each=1053.8,1060.8,1061.4,1054.5
# -> run=3 work=io variant=outside C=8 N=2000 wall_ms=264.9 items_per_s=7550 pred_items_per_s=7583 ratio=1.00 work_us=1054.7 c_lock_ms=0.4 c_wait_ms=0.1 c_waits=7 c_work_ms=2109.3 c_rest_ms=2.5 p_lock_ms=0.1 p_wait_ms=255.6 p_waits=1066 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.4 streak_avg=1.0 items=250,250,249,251,250,250,250,250 work_us_each=1054.4,1054.6,1058.0,1053.9,1053.9,1054.0,1054.3,1054.2
# -> run=3 work=io variant=inside_prefill C=1 N=2000 wall_ms=2105.8 items_per_s=950 pred_items_per_s=948 ratio=1.00 work_us=1052.7 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2105.4 c_rest_ms=0.3 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1001.5 streak_avg=2000.0 items=2000 work_us_each=1052.7
# -> run=3 work=io variant=inside_prefill C=4 N=2000 wall_ms=2124.3 items_per_s=941 pred_items_per_s=948 ratio=0.99 work_us=1060.6 c_lock_ms=6372.8 c_wait_ms=0.0 c_waits=0 c_work_ms=2121.3 c_rest_ms=2.7 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1004.5 streak_avg=2000.0 items=0,2000,0,0 work_us_each=0.0,1060.6,0.0,0.0
# -> run=3 work=io variant=inside_prefill C=8 N=2000 wall_ms=2118.1 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1057.7 c_lock_ms=14826.6 c_wait_ms=0.0 c_waits=0 c_work_ms=2115.5 c_rest_ms=2.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=1008.5 streak_avg=2000.0 items=0,0,2000,0,0,0,0,0 work_us_each=0.0,0.0,1057.7,0.0,0.0,0.0,0.0,0.0
# -> run=3 work=cpu variant=inside C=1 N=10000 wall_ms=2015.8 items_per_s=4961 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=6.6 c_waits=627 c_work_ms=2000.5 c_rest_ms=8.5 p_lock_ms=1957.4 p_wait_ms=51.5 p_waits=4 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=11.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=3 work=cpu variant=inside C=2 N=10000 wall_ms=2020.6 items_per_s=4949 pred_items_per_s=5000 ratio=0.99 work_us=200.1 c_lock_ms=0.3 c_wait_ms=2030.3 c_waits=1208 c_work_ms=2000.6 c_rest_ms=9.9 p_lock_ms=2003.3 p_wait_ms=12.9 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.5 streak_avg=44.1 items=4806,5194 work_us_each=200.1,200.1
# -> run=3 work=cpu variant=inside C=4 N=10000 wall_ms=2113.6 items_per_s=4731 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=1.9 c_wait_ms=6435.3 c_waits=9489 c_work_ms=2001.2 c_rest_ms=15.9 p_lock_ms=2050.7 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=2.3 streak_avg=2.6 items=2543,2207,2678,2572 work_us_each=200.1,200.1,200.1,200.1
# -> run=3 work=cpu variant=inside C=8 N=10000 wall_ms=2129.9 items_per_s=4695 pred_items_per_s=5000 ratio=0.94 work_us=200.1 c_lock_ms=3.9 c_wait_ms=15017.8 c_waits=9111 c_work_ms=2001.3 c_rest_ms=15.7 p_lock_ms=2090.4 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=2.9 streak_avg=3.4 items=1127,738,1211,1394,1042,2121,1259,1108 work_us_each=200.1,200.1,200.1,200.2,200.1,200.1,200.1,200.1
# -> run=3 work=cpu variant=outside C=1 N=10000 wall_ms=2010.4 items_per_s=4974 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.5 c_rest_ms=9.8 p_lock_ms=0.4 p_wait_ms=1992.8 p_waits=9919 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=3 work=cpu variant=outside C=2 N=10000 wall_ms=1003.6 items_per_s=9964 pred_items_per_s=10000 ratio=1.00 work_us=200.0 c_lock_ms=0.4 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.5 c_rest_ms=6.3 p_lock_ms=0.4 p_wait_ms=994.3 p_waits=4930 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.2 streak_avg=1.9 items=5000,5000 work_us_each=200.0,200.0
# -> run=3 work=cpu variant=outside C=4 N=10000 wall_ms=502.5 items_per_s=19899 pred_items_per_s=20000 ratio=0.99 work_us=200.1 c_lock_ms=0.6 c_wait_ms=0.4 c_waits=4 c_work_ms=2000.5 c_rest_ms=8.0 p_lock_ms=0.4 p_wait_ms=495.9 p_waits=6278 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.1 streak_avg=1.0 items=2498,2500,2500,2502 work_us_each=200.1,200.1,200.1,200.1
# -> run=3 work=cpu variant=outside C=8 N=10000 wall_ms=251.2 items_per_s=39806 pred_items_per_s=40000 ratio=1.00 work_us=200.1 c_lock_ms=0.9 c_wait_ms=0.6 c_waits=7 c_work_ms=2000.7 c_rest_ms=6.6 p_lock_ms=0.3 p_wait_ms=247.7 p_waits=4443 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.1 streak_avg=1.0 items=1250,1250,1251,1248,1250,1251,1250,1250 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=3 work=cpu variant=inside_prefill C=1 N=10000 wall_ms=2001.1 items_per_s=4997 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5001.5 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=3 work=cpu variant=inside_prefill C=4 N=10000 wall_ms=2009.5 items_per_s=4976 pred_items_per_s=5000 ratio=1.00 work_us=200.1 c_lock_ms=6028.8 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=8.8 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5004.5 streak_avg=10000.0 items=0,0,10000,0 work_us_each=0.0,0.0,200.1,0.0
# -> run=3 work=cpu variant=inside_prefill C=8 N=10000 wall_ms=2008.9 items_per_s=4978 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=14062.3 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.4 c_rest_ms=8.2 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=5008.5 streak_avg=10000.0 items=0,0,0,0,10000,0,0,0 work_us_each=0.0,0.0,0.0,0.0,200.0,0.0,0.0,0.0
# -> run=3 work=cpu_fixed variant=outside C=1 N=10000 wall_ms=2000.6 items_per_s=4999 pred_items_per_s=5000 ratio=1.00 work_us=199.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=1990.4 c_rest_ms=10.0 p_lock_ms=0.4 p_wait_ms=1982.6 p_waits=9924 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=199.0
# ->   mhz_each=4700
# -> run=3 work=cpu_fixed variant=outside C=2 N=10000 wall_ms=1016.5 items_per_s=9838 pred_items_per_s=10000 ratio=0.98 work_us=202.3 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2023.0 c_rest_ms=9.6 p_lock_ms=0.4 p_wait_ms=1005.4 p_waits=9670 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.7 streak_avg=1.0 items=5039,4961 work_us_each=200.7,203.9
# ->   mhz_each=4699,4543
# -> run=3 work=cpu_fixed variant=outside C=4 N=10000 wall_ms=566.3 items_per_s=17659 pred_items_per_s=20000 ratio=0.88 work_us=225.5 c_lock_ms=0.3 c_wait_ms=0.2 c_waits=7 c_work_ms=2255.0 c_rest_ms=9.4 p_lock_ms=0.4 p_wait_ms=558.7 p_waits=8693 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.2 streak_avg=1.0 items=2419,2582,2580,2419 work_us_each=233.1,218.2,218.5,233.2
# ->   mhz_each=4099,4375,4374,4100
# -> run=3 work=cpu_fixed variant=outside C=8 N=10000 wall_ms=412.1 items_per_s=24268 pred_items_per_s=30000 ratio=0.81 work_us=328.4 c_lock_ms=0.6 c_wait_ms=0.1 c_waits=4 c_work_ms=3284.3 c_rest_ms=10.6 p_lock_ms=0.6 p_wait_ms=405.2 p_waits=8299 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.6 streak_avg=1.0 items=810,890,1771,1616,1616,1596,810,891 work_us_each=507.4,461.3,231.5,253.9,253.9,257.2,507.2,461.1
# ->   mhz_each=3500,4028,4100,3699,3700,3700,3500,4028
# -> run=4 work=io variant=inside C=1 N=2000 wall_ms=2112.1 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.0 c_lock_ms=0.1 c_wait_ms=0.9 c_waits=58 c_work_ms=2108.1 c_rest_ms=3.0 p_lock_ms=2035.6 p_wait_ms=67.7 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=21.1 streak_avg=2000.0 items=2000 work_us_each=1054.0
# -> run=4 work=io variant=inside C=2 N=2000 wall_ms=2119.2 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1056.5 c_lock_ms=0.1 c_wait_ms=2122.5 c_waits=144 c_work_ms=2112.9 c_rest_ms=3.0 p_lock_ms=2113.4 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=12.8 streak_avg=44.4 items=1122,878 work_us_each=1054.4,1059.1
# -> run=4 work=io variant=inside C=4 N=2000 wall_ms=2158.9 items_per_s=926 pred_items_per_s=948 ratio=0.98 work_us=1059.5 c_lock_ms=0.1 c_wait_ms=6512.8 c_waits=1157 c_work_ms=2118.9 c_rest_ms=3.1 p_lock_ms=2064.0 p_wait_ms=67.7 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=7.2 streak_avg=4.7 items=499,752,466,283 work_us_each=1055.5,1058.9,1068.0,1053.8
# -> run=4 work=io variant=inside C=8 N=2000 wall_ms=2193.0 items_per_s=912 pred_items_per_s=948 ratio=0.96 work_us=1053.9 c_lock_ms=1.0 c_wait_ms=15430.9 c_waits=1829 c_work_ms=2107.8 c_rest_ms=3.2 p_lock_ms=2154.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=2.9 streak_avg=3.7 items=242,189,278,144,15,459,425,248 work_us_each=1052.9,1052.6,1054.1,1054.3,1058.0,1054.9,1053.2,1054.5
# -> run=4 work=io variant=outside C=1 N=2000 wall_ms=2112.4 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.5 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=1 c_work_ms=2109.0 c_rest_ms=3.3 p_lock_ms=0.1 p_wait_ms=2043.8 p_waits=1936 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=2000.0 items=2000 work_us_each=1054.5
# -> run=4 work=io variant=outside C=2 N=2000 wall_ms=1056.9 items_per_s=1892 pred_items_per_s=1896 ratio=1.00 work_us=1055.2 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2110.4 c_rest_ms=3.1 p_lock_ms=0.1 p_wait_ms=1022.1 p_waits=1775 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.9 streak_avg=1.1 items=1001,999 work_us_each=1054.2,1056.2
# -> run=4 work=io variant=outside C=4 N=2000 wall_ms=528.8 items_per_s=3782 pred_items_per_s=3791 ratio=1.00 work_us=1054.7 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=3 c_work_ms=2109.3 c_rest_ms=3.1 p_lock_ms=0.1 p_wait_ms=511.0 p_waits=1473 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.8 streak_avg=1.0 items=501,500,499,500 work_us_each=1054.1,1054.1,1056.2,1054.3
# -> run=4 work=io variant=outside C=8 N=2000 wall_ms=264.4 items_per_s=7564 pred_items_per_s=7583 ratio=1.00 work_us=1054.3 c_lock_ms=0.6 c_wait_ms=0.8 c_waits=7 c_work_ms=2108.6 c_rest_ms=2.5 p_lock_ms=0.2 p_wait_ms=255.2 p_waits=877 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.2 streak_avg=1.0 items=250,250,250,250,250,250,250,250 work_us_each=1054.6,1054.3,1054.1,1054.1,1054.0,1054.5,1054.6,1054.0
# -> run=4 work=io variant=inside_prefill C=1 N=2000 wall_ms=2106.5 items_per_s=949 pred_items_per_s=948 ratio=1.00 work_us=1053.0 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2106.1 c_rest_ms=0.3 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1001.5 streak_avg=2000.0 items=2000 work_us_each=1053.0
# -> run=4 work=io variant=inside_prefill C=4 N=2000 wall_ms=2118.7 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1057.9 c_lock_ms=6355.8 c_wait_ms=0.0 c_waits=0 c_work_ms=2115.8 c_rest_ms=2.6 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1004.5 streak_avg=666.7 items=1460,540,0,0 work_us_each=1053.8,1069.1,0.0,0.0
# -> run=4 work=io variant=inside_prefill C=8 N=2000 wall_ms=2116.1 items_per_s=945 pred_items_per_s=948 ratio=1.00 work_us=1056.6 c_lock_ms=14811.8 c_wait_ms=0.0 c_waits=0 c_work_ms=2113.3 c_rest_ms=2.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=1008.5 streak_avg=1000.0 items=0,0,0,0,1208,0,0,792 work_us_each=0.0,0.0,0.0,0.0,1054.9,0.0,0.0,1059.3
# -> run=4 work=cpu variant=inside C=1 N=10000 wall_ms=2014.1 items_per_s=4965 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=4.9 c_waits=718 c_work_ms=2000.4 c_rest_ms=8.6 p_lock_ms=1972.4 p_wait_ms=38.6 p_waits=3 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.4 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=4 work=cpu variant=inside C=2 N=10000 wall_ms=2019.3 items_per_s=4952 pred_items_per_s=5000 ratio=0.99 work_us=200.1 c_lock_ms=0.3 c_wait_ms=2027.7 c_waits=1160 c_work_ms=2000.7 c_rest_ms=9.8 p_lock_ms=2003.4 p_wait_ms=12.9 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.6 streak_avg=45.7 items=4989,5011 work_us_each=200.1,200.1
# -> run=4 work=cpu variant=inside C=4 N=10000 wall_ms=2120.4 items_per_s=4716 pred_items_per_s=5000 ratio=0.94 work_us=200.1 c_lock_ms=17.3 c_wait_ms=6447.2 c_waits=9557 c_work_ms=2001.1 c_rest_ms=15.7 p_lock_ms=2060.8 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=2.1 streak_avg=2.6 items=2557,2184,2623,2636 work_us_each=200.1,200.1,200.1,200.1
# -> run=4 work=cpu variant=inside C=8 N=10000 wall_ms=2134.2 items_per_s=4686 pred_items_per_s=5000 ratio=0.94 work_us=200.1 c_lock_ms=4.9 c_wait_ms=15052.0 c_waits=8826 c_work_ms=2001.2 c_rest_ms=15.3 p_lock_ms=2080.9 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.1 streak_avg=3.7 items=1197,1017,1123,1410,1179,2002,1153,919 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=4 work=cpu variant=outside C=1 N=10000 wall_ms=2010.2 items_per_s=4975 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.4 c_rest_ms=9.5 p_lock_ms=0.4 p_wait_ms=1992.6 p_waits=9933 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=4 work=cpu variant=outside C=2 N=10000 wall_ms=1004.6 items_per_s=9954 pred_items_per_s=10000 ratio=1.00 work_us=200.1 c_lock_ms=0.3 c_wait_ms=0.0 c_waits=1 c_work_ms=2001.0 c_rest_ms=7.7 p_lock_ms=0.4 p_wait_ms=994.6 p_waits=6966 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.5 streak_avg=1.4 items=5001,4999 work_us_each=200.0,200.1
# -> run=4 work=cpu variant=outside C=4 N=10000 wall_ms=502.3 items_per_s=19910 pred_items_per_s=20000 ratio=1.00 work_us=200.0 c_lock_ms=0.6 c_wait_ms=0.6 c_waits=4 c_work_ms=2000.5 c_rest_ms=6.9 p_lock_ms=0.4 p_wait_ms=496.1 p_waits=5243 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.2 streak_avg=1.0 items=2501,2501,2497,2501 work_us_each=200.1,200.0,200.0,200.1
# -> run=4 work=cpu variant=outside C=8 N=10000 wall_ms=251.1 items_per_s=39829 pred_items_per_s=40000 ratio=1.00 work_us=200.1 c_lock_ms=1.0 c_wait_ms=0.1 c_waits=5 c_work_ms=2000.6 c_rest_ms=6.4 p_lock_ms=0.3 p_wait_ms=247.7 p_waits=3762 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=1.0 items=1250,1250,1250,1250,1250,1250,1250,1250 work_us_each=200.1,200.1,200.0,200.1,200.1,200.1,200.1,200.1
# -> run=4 work=cpu variant=inside_prefill C=1 N=10000 wall_ms=2001.0 items_per_s=4997 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.4 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5001.5 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=4 work=cpu variant=inside_prefill C=4 N=10000 wall_ms=2009.2 items_per_s=4977 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=6027.7 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=8.5 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5004.5 streak_avg=10000.0 items=10000,0,0,0 work_us_each=200.0,0.0,0.0,0.0
# -> run=4 work=cpu variant=inside_prefill C=8 N=10000 wall_ms=2009.0 items_per_s=4977 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=14063.3 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=8.3 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=5008.5 streak_avg=5000.0 items=0,3982,0,0,6018,0,0,0 work_us_each=0.0,200.0,0.0,0.0,200.0,0.0,0.0,0.0
# -> run=4 work=cpu_fixed variant=outside C=1 N=10000 wall_ms=2023.7 items_per_s=4941 pred_items_per_s=5000 ratio=0.99 work_us=201.4 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2013.9 c_rest_ms=9.7 p_lock_ms=0.4 p_wait_ms=2006.3 p_waits=9934 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=201.4
# ->   mhz_each=4700
# -> run=4 work=cpu_fixed variant=outside C=2 N=10000 wall_ms=1022.2 items_per_s=9783 pred_items_per_s=10000 ratio=0.98 work_us=203.4 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2034.4 c_rest_ms=9.6 p_lock_ms=0.4 p_wait_ms=1011.1 p_waits=9744 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=5074,4926 work_us_each=200.4,206.5
# ->   mhz_each=4678,4489
# -> run=4 work=cpu_fixed variant=outside C=4 N=10000 wall_ms=554.9 items_per_s=18022 pred_items_per_s=20000 ratio=0.90 work_us=220.9 c_lock_ms=0.2 c_wait_ms=0.1 c_waits=4 c_work_ms=2209.2 c_rest_ms=9.7 p_lock_ms=0.4 p_wait_ms=546.8 p_waits=9416 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=2427,2573,2574,2426 work_us_each=227.6,214.6,214.5,227.7
# ->   mhz_each=4094,4299,4328,4094
# -> run=4 work=cpu_fixed variant=outside C=8 N=10000 wall_ms=410.6 items_per_s=24355 pred_items_per_s=30000 ratio=0.81 work_us=327.2 c_lock_ms=0.6 c_wait_ms=0.1 c_waits=7 c_work_ms=3271.9 c_rest_ms=10.9 p_lock_ms=0.8 p_wait_ms=402.8 p_waits=8165 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.6 streak_avg=1.0 items=811,891,1770,1614,1616,1596,811,891 work_us_each=504.5,459.4,230.7,253.3,252.8,256.4,504.5,459.4
# ->   mhz_each=3700,4100,4093,3700,3700,3700,3700,4100
# -> run=5 work=io variant=inside C=1 N=2000 wall_ms=2111.3 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1053.7 c_lock_ms=0.1 c_wait_ms=0.7 c_waits=60 c_work_ms=2107.4 c_rest_ms=3.1 p_lock_ms=1963.3 p_wait_ms=135.1 p_waits=2 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=20.5 streak_avg=2000.0 items=2000 work_us_each=1053.7
# -> run=5 work=io variant=inside C=2 N=2000 wall_ms=2114.9 items_per_s=946 pred_items_per_s=948 ratio=1.00 work_us=1054.4 c_lock_ms=0.1 c_wait_ms=2117.8 c_waits=149 c_work_ms=2108.8 c_rest_ms=3.0 p_lock_ms=2045.8 p_wait_ms=67.5 p_waits=1 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=13.5 streak_avg=43.5 items=1131,869 work_us_each=1053.3,1055.9
# -> run=5 work=io variant=inside C=4 N=2000 wall_ms=2144.9 items_per_s=932 pred_items_per_s=948 ratio=0.98 work_us=1054.8 c_lock_ms=24.5 c_wait_ms=6442.0 c_waits=892 c_work_ms=2109.6 c_rest_ms=2.8 p_lock_ms=2138.1 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=8.0 streak_avg=7.4 items=428,907,230,435 work_us_each=1053.1,1053.0,1054.6,1060.2
# -> run=5 work=io variant=inside C=8 N=2000 wall_ms=2199.9 items_per_s=909 pred_items_per_s=948 ratio=0.96 work_us=1061.4 c_lock_ms=0.8 c_wait_ms=15470.9 c_waits=1701 c_work_ms=2122.7 c_rest_ms=3.1 p_lock_ms=2161.5 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.5 streak_avg=4.0 items=490,169,170,44,87,441,546,53 work_us_each=1052.7,1096.5,1074.7,1054.4,1054.3,1053.3,1059.1,1094.1
# -> run=5 work=io variant=outside C=1 N=2000 wall_ms=2111.2 items_per_s=947 pred_items_per_s=948 ratio=1.00 work_us=1054.0 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2107.9 c_rest_ms=3.2 p_lock_ms=0.1 p_wait_ms=2042.7 p_waits=1936 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.0 streak_avg=2000.0 items=2000 work_us_each=1054.0
# -> run=5 work=io variant=outside C=2 N=2000 wall_ms=1055.5 items_per_s=1895 pred_items_per_s=1896 ratio=1.00 work_us=1054.0 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=1 c_work_ms=2107.9 c_rest_ms=3.0 p_lock_ms=0.1 p_wait_ms=1020.7 p_waits=1736 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.9 streak_avg=1.1 items=1000,1000 work_us_each=1053.9,1054.0
# -> run=5 work=io variant=outside C=4 N=2000 wall_ms=531.2 items_per_s=3765 pred_items_per_s=3791 ratio=0.99 work_us=1060.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=2 c_work_ms=2120.0 c_rest_ms=2.8 p_lock_ms=0.1 p_wait_ms=513.4 p_waits=1436 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=62.8 streak_avg=1.0 items=502,495,501,502 work_us_each=1055.1,1069.8,1058.7,1056.6
# -> run=5 work=io variant=outside C=8 N=2000 wall_ms=264.9 items_per_s=7549 pred_items_per_s=7583 ratio=1.00 work_us=1054.8 c_lock_ms=0.4 c_wait_ms=0.6 c_waits=7 c_work_ms=2109.5 c_rest_ms=2.6 p_lock_ms=0.1 p_wait_ms=255.6 p_waits=1141 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.4 streak_avg=1.0 items=250,250,250,251,249,250,250,250 work_us_each=1054.2,1054.2,1054.0,1053.9,1058.5,1054.4,1054.5,1054.4
# -> run=5 work=io variant=inside_prefill C=1 N=2000 wall_ms=2106.4 items_per_s=949 pred_items_per_s=948 ratio=1.00 work_us=1053.0 c_lock_ms=0.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2106.0 c_rest_ms=0.3 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1001.5 streak_avg=2000.0 items=2000 work_us_each=1053.0
# -> run=5 work=io variant=inside_prefill C=4 N=2000 wall_ms=2120.9 items_per_s=943 pred_items_per_s=948 ratio=0.99 work_us=1059.1 c_lock_ms=6362.4 c_wait_ms=0.0 c_waits=0 c_work_ms=2118.2 c_rest_ms=2.5 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=1004.5 streak_avg=1000.0 items=352,0,1648,0 work_us_each=1054.2,0.0,1060.1,0.0
# -> run=5 work=io variant=inside_prefill C=8 N=2000 wall_ms=2119.2 items_per_s=944 pred_items_per_s=948 ratio=1.00 work_us=1058.0 c_lock_ms=14833.1 c_wait_ms=0.0 c_waits=0 c_work_ms=2116.1 c_rest_ms=2.6 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=1008.5 streak_avg=1000.0 items=0,219,0,0,0,0,0,1781 work_us_each=0.0,1055.5,0.0,0.0,0.0,0.0,0.0,1058.3
# -> run=5 work=cpu variant=inside C=1 N=10000 wall_ms=2013.4 items_per_s=4967 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=4.3 c_waits=640 c_work_ms=2000.5 c_rest_ms=8.4 p_lock_ms=1958.3 p_wait_ms=51.5 p_waits=4 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=11.4 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=5 work=cpu variant=inside C=2 N=10000 wall_ms=2021.7 items_per_s=4946 pred_items_per_s=5000 ratio=0.99 work_us=200.1 c_lock_ms=0.3 c_wait_ms=2032.7 c_waits=1307 c_work_ms=2000.6 c_rest_ms=9.9 p_lock_ms=2018.3 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=10.3 streak_avg=40.2 items=6086,3914 work_us_each=200.1,200.1
# -> run=5 work=cpu variant=inside C=4 N=10000 wall_ms=2107.9 items_per_s=4744 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=12.1 c_wait_ms=6403.0 c_waits=8765 c_work_ms=2001.1 c_rest_ms=15.4 p_lock_ms=2046.3 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=3.1 streak_avg=2.9 items=2550,2283,2566,2601 work_us_each=200.1,200.1,200.1,200.1
# -> run=5 work=cpu variant=inside C=8 N=10000 wall_ms=2113.3 items_per_s=4732 pred_items_per_s=5000 ratio=0.95 work_us=200.1 c_lock_ms=2.4 c_wait_ms=14887.5 c_waits=8860 c_work_ms=2001.2 c_rest_ms=15.4 p_lock_ms=2076.2 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=3.1 streak_avg=3.6 items=1179,1093,1050,1412,1120,1979,1066,1101 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=5 work=cpu variant=outside C=1 N=10000 wall_ms=2010.3 items_per_s=4974 pred_items_per_s=5000 ratio=0.99 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2000.4 c_rest_ms=9.7 p_lock_ms=0.4 p_wait_ms=1992.8 p_waits=9920 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=5 work=cpu variant=outside C=2 N=10000 wall_ms=1003.6 items_per_s=9964 pred_items_per_s=10000 ratio=1.00 work_us=200.0 c_lock_ms=0.4 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=6.3 p_lock_ms=0.4 p_wait_ms=994.3 p_waits=4972 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.3 streak_avg=1.9 items=5000,5000 work_us_each=200.0,200.1
# -> run=5 work=cpu variant=outside C=4 N=10000 wall_ms=502.3 items_per_s=19908 pred_items_per_s=20000 ratio=1.00 work_us=200.1 c_lock_ms=0.9 c_wait_ms=0.1 c_waits=2 c_work_ms=2000.5 c_rest_ms=7.3 p_lock_ms=0.4 p_wait_ms=496.0 p_waits=5288 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.1 streak_avg=1.0 items=2499,2500,2501,2500 work_us_each=200.1,200.1,200.0,200.0
# -> run=5 work=cpu variant=outside C=8 N=10000 wall_ms=251.3 items_per_s=39799 pred_items_per_s=40000 ratio=0.99 work_us=200.1 c_lock_ms=1.4 c_wait_ms=0.1 c_waits=7 c_work_ms=2000.6 c_rest_ms=7.0 p_lock_ms=0.3 p_wait_ms=247.6 p_waits=4365 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=62.7 streak_avg=1.0 items=1250,1250,1250,1250,1250,1251,1249,1250 work_us_each=200.1,200.1,200.1,200.1,200.1,200.1,200.1,200.1
# -> run=5 work=cpu variant=inside_prefill C=1 N=10000 wall_ms=2001.1 items_per_s=4997 pred_items_per_s=5000 ratio=1.00 work_us=200.0 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.5 c_rest_ms=0.4 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5001.5 streak_avg=10000.0 items=10000 work_us_each=200.0
# -> run=5 work=cpu variant=inside_prefill C=4 N=10000 wall_ms=2009.8 items_per_s=4976 pred_items_per_s=5000 ratio=1.00 work_us=200.1 c_lock_ms=6029.6 c_wait_ms=0.0 c_waits=0 c_work_ms=2000.7 c_rest_ms=8.9 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=5004.5 streak_avg=5000.0 items=0,7769,2231,0 work_us_each=0.0,200.1,200.1,0.0
# -> run=5 work=cpu variant=inside_prefill C=8 N=10000 wall_ms=2017.1 items_per_s=4958 pred_items_per_s=5000 ratio=0.99 work_us=200.9 c_lock_ms=14119.9 c_wait_ms=0.0 c_waits=0 c_work_ms=2008.7 c_rest_ms=8.2 p_lock_ms=0.0 p_wait_ms=0.0 p_waits=0 check=ok
# ->   p_cpu=none c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=5008.5 streak_avg=10000.0 items=0,0,10000,0,0,0,0,0 work_us_each=0.0,0.0,200.9,0.0,0.0,0.0,0.0,0.0
# -> run=5 work=cpu_fixed variant=outside C=1 N=10000 wall_ms=2024.0 items_per_s=4941 pred_items_per_s=5000 ratio=0.99 work_us=201.4 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=0 c_work_ms=2014.1 c_rest_ms=9.7 p_lock_ms=0.4 p_wait_ms=2006.0 p_waits=9936 check=ok
# ->   p_cpu=11 c_cpu=0 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=10000.0 items=10000 work_us_each=201.4
# ->   mhz_each=4699
# -> run=5 work=cpu_fixed variant=outside C=2 N=10000 wall_ms=1040.4 items_per_s=9611 pred_items_per_s=10000 ratio=0.96 work_us=207.1 c_lock_ms=0.2 c_wait_ms=0.0 c_waits=1 c_work_ms=2070.7 c_rest_ms=9.9 p_lock_ms=0.4 p_wait_ms=1028.7 p_waits=9713 check=ok
# ->   p_cpu=11 c_cpu=0,1 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=5018,4982 work_us_each=206.3,207.8
# ->   mhz_each=4700,4499
# -> run=5 work=cpu_fixed variant=outside C=4 N=10000 wall_ms=561.5 items_per_s=17808 pred_items_per_s=20000 ratio=0.89 work_us=223.5 c_lock_ms=0.7 c_wait_ms=0.0 c_waits=2 c_work_ms=2235.2 c_rest_ms=9.8 p_lock_ms=0.4 p_wait_ms=553.6 p_waits=9355 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6 pinned=yes shared_cores=none slack_ns=50000 queue_at_pop_avg=63.8 streak_avg=1.0 items=2427,2571,2573,2429 work_us_each=230.3,217.3,217.1,230.1
# ->   mhz_each=4050,4384,4384,4050
# -> run=5 work=cpu_fixed variant=outside C=8 N=10000 wall_ms=426.4 items_per_s=23454 pred_items_per_s=30000 ratio=0.78 work_us=339.4 c_lock_ms=0.6 c_wait_ms=3.7 c_waits=14 c_work_ms=3394.2 c_rest_ms=10.9 p_lock_ms=0.7 p_wait_ms=419.0 p_waits=8063 check=ok
# ->   p_cpu=11 c_cpu=0,1,3,6,8,10,5,2 pinned=yes shared_cores=p+c5,c0+c6,c1+c7 slack_ns=50000 queue_at_pop_avg=63.4 streak_avg=1.0 items=814,886,1748,1624,1625,1604,814,885 work_us_each=522.2,479.4,240.8,261.4,261.3,264.8,522.4,479.6
# ->   mhz_each=3551,3975,3933,3607,3607,3640,3551,3975
# -> elapsed: 211 s
# -> load after: 2.99 2.89 2.79
python3 -I sum.py runs.txt
# -> work      variant        C runs items_per_s median [min-max]  pred  ratio speedup
# -> io        inside         1    5                947 [946-947]       948   1.00    1.00
# -> io        inside         2    5                944 [940-946]       948   1.00    1.00
# -> io        inside         4    5                931 [926-932]       948   0.98    0.98
# -> io        inside         8    5                912 [909-917]       948   0.96    0.96
# -> io        inside_prefill 1    5                949 [939-950]       948   1.00    1.00
# -> io        inside_prefill 4    5                944 [941-947]       948   1.00    0.99
# -> io        inside_prefill 8    5                944 [944-946]       948   1.00    0.99
# -> io        outside        1    5                947 [946-947]       948   1.00    1.00
# -> io        outside        2    5               1892 [1855-1895]    1896   1.00    2.00
# -> io        outside        4    5               3773 [3734-3782]    3791   1.00    3.98
# -> io        outside        8    5               7549 [7451-7564]    7583   1.00    7.97
# -> cpu       inside         1    5               4965 [4961-4967]    5000   0.99    1.00
# -> cpu       inside         2    5               4946 [4918-4952]    5000   0.99    1.00
# -> cpu       inside         4    5               4731 [4716-4744]    5000   0.95    0.95
# -> cpu       inside         8    5               4726 [4686-4738]    5000   0.95    0.95
# -> cpu       inside_prefill 1    5               4997 [4997-4998]    5000   1.00    1.00
# -> cpu       inside_prefill 4    5               4977 [4976-4977]    5000   1.00    1.00
# -> cpu       inside_prefill 8    5               4977 [4958-4978]    5000   1.00    1.00
# -> cpu       outside        1    5               4974 [4974-4975]    5000   0.99    1.00
# -> cpu       outside        2    5               9964 [9954-9965]   10000   1.00    2.00
# -> cpu       outside        4    5              19899 [19890-19910] 20000   0.99    4.00
# -> cpu       outside        8    5              39799 [39788-39829] 40000   0.99    8.00
# -> cpu_fixed outside        1    5               4946 [4941-4999]    5000   0.99    1.00
# -> cpu_fixed outside        2    5               9838 [9611-9941]   10000   0.98    1.99
# -> cpu_fixed outside        4    5              17894 [17659-18202] 20000   0.89    3.62
# -> cpu_fixed outside        8    5              24355 [23454-25331] 30000   0.81    4.92
# -> 
# -> work      variant        C work_us c_blocked_ms p_lock_ms p_wait_ms queue streak no_work_us_per_item
# -> io        inside         1  1054.0          0.9    2098.0       0.0  18.5 2000.0                 1.9
# -> io        inside         2  1054.4       2125.1    2045.8      67.5  12.4   40.0                 4.5
# -> io        inside         4  1058.0       6477.1    2138.1       0.0   7.2    4.7                16.9
# -> io        inside         8  1055.7      15431.9    2152.8       0.0   3.3    3.7                38.6
# -> io        inside_prefill 1  1053.0          0.1       0.0       0.0 1001.5 2000.0                 0.2
# -> io        inside_prefill 4  1057.9       6355.8       0.0       0.0 1004.5 1000.0                 1.4
# -> io        inside_prefill 8  1057.7      14826.6       0.0       0.0 1008.5 2000.0                 1.5
# -> io        outside        1  1054.5          0.1       0.1    2043.8  63.0 2000.0                   -
# -> io        outside        2  1055.2          0.1       0.1    1022.1  62.9    1.1                   -
# -> io        outside        4  1057.6          0.2       0.1     512.1  62.8    1.0                   -
# -> io        outside        8  1054.8          1.0       0.1     255.6  62.4    1.0                   -
# -> cpu       inside         1   200.0          5.1    1972.4      38.6  11.4 10000.0                 1.4
# -> cpu       inside         2   200.1       2033.0    2008.6      12.9  10.3   40.2                 2.1
# -> cpu       inside         4   200.1       6437.2    2050.7       0.0   3.1    2.9                11.2
# -> cpu       inside         8   200.1      14909.9    2078.2       0.0   3.1    3.7                11.5
# -> cpu       inside_prefill 1   200.0          0.2       0.0       0.0 5001.5 10000.0                 0.1
# -> cpu       inside_prefill 4   200.1       6028.1       0.0       0.0 5004.5 10000.0                 0.9
# -> cpu       inside_prefill 8   200.0      14063.3       0.0       0.0 5008.5 10000.0                 0.8
# -> cpu       outside        1   200.0          0.2       0.4    1992.8  63.8 10000.0                   -
# -> cpu       outside        2   200.0          0.4       0.4     994.3  63.3    1.9                   -
# -> cpu       outside        4   200.1          1.0       0.4     496.0  63.1    1.0                   -
# -> cpu       outside        8   200.1          1.5       0.3     247.6  63.0    1.0                   -
# -> cpu_fixed outside        1   201.2          0.2       0.4    2004.0  63.8 10000.0                   -
# -> cpu_fixed outside        2   202.3          0.2       0.4    1005.4  63.8    1.0                   -
# -> cpu_fixed outside        4   222.3          0.5       0.4     551.0  63.5    1.0                   -
# -> cpu_fixed outside        8   327.2          0.7       0.7     402.8  63.6    1.0                   -
# -> 
# -> cpu_fixed outside: cycles per step = work_us_each * mhz_each / steps, median over runs and consumers
# -> C  alone: consumers cycles/step MHz   shared: consumers cycles/step MHz
# -> 1  alone:         1        4.11 4700
# -> 2  alone:         2        4.06 4639
# -> 4  alone:         4        4.10 4218
# -> 8  alone:         4        4.09 3700  shared:         4        8.12 3959
```

</details>

Bảng đầu của phần tổng hợp trong Output là kết quả chính. Speedup là throughput chia cho throughput khi C = 1:

<div align="center">

| Việc | Biến thể | C = 1 | C = 2 | C = 4 | C = 8 |
|:---|:---|---:|---:|---:|---:|
| `io` | `inside` | 1.00 | 1.00 | 0.98 | 0.96 |
| `io` | `outside` | 1.00 | 2.00 | 3.98 | 7.97 |
| `cpu` | `inside` | 1.00 | 1.00 | 0.95 | 0.95 |
| `cpu` | `outside` | 1.00 | 2.00 | 4.00 | 8.00 |
| `cpu_fixed` | `outside` | 1.00 | 1.99 | 3.62 | 4.92 |

</div>

- **`outside` tăng theo số consumer.** Mọi dòng `outside` của `io` và `cpu` đạt 0.99-1.00 so với dự đoán. Hàng gần như luôn đầy (62.4-63.8 phần tử lúc pop), vì consumer là chỗ chậm nhất. Producer gần như cả đời nằm trong `wait` trên `not_full`. Ở `io` khi C = 8, nó chờ khoảng 256 ms trong tổng thời gian khoảng 265 ms (2000 phần tử chia cho khoảng 7550 phần tử/s). Đó chính là backpressure.
- **`inside` không tăng.** Ngoài consumer đang làm việc, các consumer khác đều bị chặn: `c_blocked_ms` xấp xỉ (C - 1) lần thời gian chạy, ví dụ khoảng 15430 ms ở `io` khi C = 8. Producer cũng gần như cả đời nằm trong `lock()` (`p_lock_ms` 1970-2150 ms), dù hàng còn chỗ.
- **`inside` còn chậm đi 2-5% khi C = 4 và 8.** Giả thuyết là producer tranh mutex với consumer. Producer chỉ lock được mutex khi hàng đã cạn, nên hàng cạn liên tục: một consumer phải chờ, producer được đánh thức để đẩy, rồi một consumer được đánh thức. Mỗi lần như vậy, không consumer nào làm việc cho tới khi một thread đang ngủ thức dậy. `inside_prefill` bỏ producer đi, và tỉ lệ so với dự đoán trở về 1.00 ở cả C = 4 và 8. Giả thuyết đúng trong điều kiện đo.
- **Mỗi lần `sleep_for(1ms)` mất 1053-1058 µs (trung vị của từng cấu hình `io`).** Timer slack mặc định 50 µs (mục 7.2) có thể là phần lớn của 53-58 µs dư. Lab này không có lần chạy đặt slack 1 ns, nên không tách được phần đó khỏi đường thức dậy.

`outside` với việc tính toán thật (`cpu_fixed`) chỉ đạt speedup 4.92 khi C = 8, vì hai lý do. Thứ nhất, 8 consumer chỉ có 6 core vật lý. Hai thread chung một core cần 8.12 cycle cho mỗi bước tính, gấp đôi 4.06-4.11 cycle khi chạy một mình. Mỗi bước có bốn phép nhân 64-bit độc lập. Nếu mỗi core chỉ bắt đầu được một phép nhân 64-bit mỗi cycle, thì một thread cần khoảng 4 cycle mỗi bước, còn hai thread chung core chia nhau bộ nhân nên cần khoảng 8. Số đo khớp với giả thuyết này, nhưng lab không kiểm riêng bộ nhân. Thứ hai, tần số của consumer chạy một mình giảm từ 4700 MHz khi C = 1 xuống khoảng 4640, 4220 rồi 3700 MHz khi C = 2, 4, 8 (trung vị, dòng `mhz_each` trong Output). Lab chạy bằng pin, và không tách giới hạn turbo khi nhiều core cùng bận khỏi giới hạn công suất. Vòng 200 µs của `cpu` dừng theo đồng hồ, nên che mất cả hai giới hạn này.

## 4. Lời giải bằng semaphore

### 4.1. Hai semaphore đếm

Semaphore là một số nguyên không âm với hai thao tác. Dijkstra định nghĩa chúng trong [EWD123, mục 3.2, trang EWD123-29](https://pure.tue.nl/ws/files/4279816/344354178746665.pdf#page=33). P chờ tới khi giá trị lớn hơn 0, rồi giảm đi 1. V tăng semaphore lên 1. Mỗi thao tác là một bước không chia cắt được. C++20 có `std::counting_semaphore` với `acquire()` là P và `release()` là V ([N4861 thread.sema.cnt, đoạn 9 và 15](https://timsong-cpp.github.io/cppwp/n4861/thread.sema.cnt#9)).

Khác condvar, semaphore nhớ: `release()` khi không ai chờ vẫn tăng bộ đếm, và lần `acquire()` sau đi qua ngay. Vì vậy hai bộ đếm tự giữ được trạng thái của bộ đệm. Lời giải của Dijkstra ở EWD123 mục 4.3 dùng ba semaphore. "number of empty positions" bắt đầu từ N, "number of queuing portions" bắt đầu từ 0, và "buffer manipulation" bằng 1 đóng vai mutex ([EWD123, trang EWD123-39](https://pure.tue.nl/ws/files/4279816/344354178746665.pdf#page=43)). Viết lại bằng C++:

```cpp
std::counting_semaphore<> free_slots(cap);   // empty positions
std::counting_semaphore<> items(0);          // queued portions
std::mutex m;                                // buffer manipulation

void push(long v) {
    free_slots.acquire();                    // wait for a free slot
    { std::lock_guard<std::mutex> g(m); buf[tail] = v; tail = (tail + 1) % cap; }
    items.release();                         // one more item
}

long pop() {
    items.acquire();                         // wait for an item
    long v;
    { std::lock_guard<std::mutex> g(m); v = buf[head]; head = (head + 1) % cap; }
    free_slots.release();                    // one more free slot
    return v;
}
```

Không cần `count` và không cần vòng `while`: `acquire()` chỉ trả về sau khi đã giảm được bộ đếm. Mutex vẫn cần, vì nhiều producer có thể cùng qua `free_slots` và ghi vào cùng một ô `tail` ([OSTEP chương 31, trang 9](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-sema.pdf)).

Bên trong libstdc++ 11, `counting_semaphore` là một `int` atomic ([`semaphore`, dòng 44-72](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/semaphore#L44-L72), [`semaphore_base.h`, dòng 270-276](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/semaphore_base.h#L270-L276)):

- **`acquire()`** đọc bộ đếm. Nếu bộ đếm lớn hơn 0, nó giảm bằng compare-and-swap ([`semaphore_base.h`, dòng 200-219](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/semaphore_base.h#L200-L219)). Nếu không, nó thử lại 16 lần: 12 lần đầu kèm lệnh `pause`, 4 lần sau kèm `sched_yield` ([`atomic_wait.h`, dòng 127-169](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L127-L169)). Sau đó nó ngủ bằng futex wait trên chính bộ đếm ([dòng 435-452](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L435-L452)).
- **`release()`** cộng bộ đếm bằng `fetch_add`. Nếu giá trị cũ lớn hơn 0, nó trả về ngay mà không gọi futex. Nếu giá trị cũ là 0, nó gọi futex wake với tham số "đánh thức tất cả", ở cả hai nhánh. Comment `FIXME` ngay dưới ghi rằng chưa rõ vì sao bản chỉ đánh thức một thread lại không đánh thức được thread đang chờ ([`semaphore_base.h`, dòng 251-262](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/semaphore_base.h#L251-L262), [`atomic_wait.h`, dòng 104-124](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L104-L124)).

Chương trình dưới đây chạy lời giải này với biến thể `ordered`: acquire semaphore trước, lock mutex sau. Mỗi biến thể khác đổi đúng một chỗ. `no_mutex` bỏ mutex quanh lần ghi và đọc bộ đệm, giữ nguyên hai semaphore. `lock_first` lock `m` trước rồi mới acquire, và dùng ở mục 4.2. P producer đẩy các giá trị 0..99999, C consumer đánh dấu từng giá trị lấy được. Khi các producer xong, main đẩy cho mỗi consumer một giá trị -1 để consumer đó thoát. `head`, `tail` và các ô là atomic relaxed, và mỗi lần dời `head` hay `tail` là một lần đọc rồi một lần ghi riêng, như code thường. Vì vậy lỗi của `no_mutex` là lỗi của thuật toán, không phải data race của C++. Watchdog coi 300 ms không có lần ghi hay đọc nào là treo. Khi đó nó in ai giữ `m`, mỗi thread đang chờ ở đâu, giá trị thật của hai bộ đếm, và syscall của từng thread. Đầu Output kiểm macro futex trong `c++config.h` của libstdc++. Phần cuối chạy dưới `strace` hai chương trình nhỏ: một chương trình thử `release()` khi bộ đếm là 0 hay 1 và khi có hay không có thread ngủ, và một lần `ordered` nhỏ để đếm các lệnh futex:

<details>
<summary>Code (sem_queue.cpp)</summary>

```cpp
// sem_queue.cpp: Dijkstra's bounded buffer. A ring buffer of cap slots,
// two counting semaphores (free_slots = cap, items = 0) and one mutex m
// around the buffer update.
//   ordered:    acquire the semaphore first, then lock m (correct).
//   lock_first: lock m first, then acquire the semaphore (the only change).
//   no_mutex:   the same semaphores, no m around the buffer update.
// head and tail count positions (the slot is pos % cap); the buffer update
// is a separate load and store of tail (or head), as the plain code compiles
// to. They are relaxed atomics so that no_mutex has no C++ data race, only
// the race of the algorithm: two producers that read the same tail write the
// same slot and move tail by one (two consumers: the same head).
// P producers push the distinct values 0..n-1, C consumers mark every value
// they take in a per-value counter; after the producers end, main pushes one
// sentinel (-1) per consumer through the same push (stored and taken count
// the sentinels too, so a finished run has stored = taken = n + C).
// One line per run; tail and head are the final positions.
// A watchdog thread prints the state when stored + taken has not moved for
// 300 ms (who holds m, where each thread waits, the kernel state of each
// thread, the two semaphore counters; for no_mutex also tail, head and the
// values counted so far) and ends the process with _exit(3).
// Each thread field is name:where:first_lock=R@S:state:syscall[:futex(...)]:
// R = rank of the thread's first call to lock(m), S = stored at that call
// (none: never called lock),
// state = letter from /proc/self/task/<tid>/stat, syscall = first field of
// /proc/self/task/<tid>/syscall (202 = futex), then the futex word (named
// when it is m, free_slots or items), the futex op and the expected value.
//
// build: g++ -std=c++20 -O2 -Wall -Wextra -pthread sem_queue.cpp -o sem_queue
// run:   ./sem_queue ordered|lock_first|no_mutex P C cap n run_no [cfirst] [addr]
//        cfirst: start the consumer threads before the producers
//        addr:   print the addresses of m, free_slots, items and, at the end,
//                each thread's tid and pthread_t (for strace)
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <semaphore>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

enum where_t { w_run, w_lock, w_acq_free, w_acq_items, w_join, w_done };
const char* where_name[] = {"run",  "lock(m)", "acquire(free_slots)", "acquire(items)",
                            "join", "done"};

struct actor {
    std::string name;
    std::atomic<int> tid{0};
    std::atomic<int> where{w_run};
    std::atomic<int> first_rank{0};       // order of the first call to lock(m)
    std::atomic<long> first_stored{-1};   // stored at that first call
};

// Diagnostic only: in libstdc++ 11 std::counting_semaphore<> holds only
// __atomic_semaphore, whose only member is the int counter _M_counter
// (bits/semaphore_base.h). Reading it this way relies on that layout.
static_assert(sizeof(std::counting_semaphore<>) == sizeof(int));
int sem_value(std::counting_semaphore<>& s) {
    return __atomic_load_n(reinterpret_cast<int*>(&s), __ATOMIC_SEQ_CST);
}

const auto rlx = std::memory_order_relaxed;

struct queue {
    explicit queue(long cap) : buf(cap), cap(cap), free_slots(cap), items(0) {}

    std::vector<std::atomic<long>> buf;
    long cap;
    std::atomic<long> head{0}, tail{0};     // positions, guarded by m (not in no_mutex)
    std::atomic<long> max_used{0};
    std::counting_semaphore<> free_slots, items;
    std::mutex m;
    bool lock_first = false, use_m = true;
    std::atomic<int> holder{-1};            // actor index holding m
    std::atomic<long> stored{0}, taken{0};  // read by the watchdog
    std::atomic<int> lockers{0};            // threads that have called lock(m)

    void lock(int me, actor& a) {
        if (a.first_rank == 0) {
            a.first_stored = stored.load();
            a.first_rank = ++lockers;
        }
        a.where = w_lock;
        m.lock();
        holder = me;
        a.where = w_run;
    }
    void wait(std::counting_semaphore<>& s, where_t w, actor& a) {
        a.where = w;
        s.acquire();
        a.where = w_run;
    }
    void enter(std::counting_semaphore<>& s, where_t w, int me, actor& a) {
        if (lock_first) {
            lock(me, a);
            wait(s, w, a);
        } else {
            wait(s, w, a);
            if (use_m) lock(me, a);
        }
    }
    void leave() {
        if (!use_m) return;
        holder = -1;
        m.unlock();
    }

    void push(long v, int me, actor& a) {
        enter(free_slots, w_acq_free, me, a);
        long t = tail.load(rlx);
        buf[t % cap].store(v, rlx);
        tail.store(t + 1, rlx);
        long used = stored.fetch_add(1) + 1 - taken.load();
        if (used > max_used.load(rlx)) max_used.store(used, rlx);
        leave();
        items.release();
    }

    long pop(int me, actor& a) {
        enter(items, w_acq_items, me, a);
        long h = head.load(rlx);
        long v = buf[h % cap].load(rlx);
        head.store(h + 1, rlx);
        taken.fetch_add(1);
        leave();
        free_slots.release();
        return v;
    }
};

std::string read_file(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "";
    char b[512];
    size_t k = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[k] = 0;
    return b;
}

// kernel state of one thread: stat state letter and the syscall it sleeps in
std::string kernel_state(int tid, queue& q, const std::vector<actor>& acts) {
    std::string base = "/proc/self/task/" + std::to_string(tid);
    std::string st = read_file(base + "/stat");
    size_t rp = st.rfind(')');
    std::string out = rp == std::string::npos ? "?" : st.substr(rp + 2, 1);
    std::string sc = read_file(base + "/syscall");
    long nr = -1;
    unsigned long a0 = 0, a1 = 0, a2 = 0;
    if (sscanf(sc.c_str(), "%ld %lx %lx %lx", &nr, &a0, &a1, &a2) < 1) return out + ":?";
    out += ":" + std::to_string(nr);
    if (nr == 202) {
        std::string obj = "other";
        if (a0 == (uintptr_t)&q.m) obj = "m";
        if (a0 == (uintptr_t)&q.free_slots) obj = "free_slots";
        if (a0 == (uintptr_t)&q.items) obj = "items";
        std::string val = std::to_string(a2);
        for (auto& a : acts)
            if (obj == "other" && a2 == (unsigned long)a.tid.load()) val = "tid(" + a.name + ")";
        char b[128];
        snprintf(b, sizeof b, ":futex(%s,op=0x%lx,val=%s)", obj.c_str(), a1, val.c_str());
        out += b;
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 7) {
        fprintf(stderr, "usage: %s ordered|lock_first|no_mutex P C cap n run_no [cfirst] [addr]\n",
                argv[0]);
        return 2;
    }
    std::string variant = argv[1];
    int np = atoi(argv[2]), nc = atoi(argv[3]);
    long cap = atol(argv[4]), n = atol(argv[5]);
    int run_no = atoi(argv[6]);
    bool show_addr = false, cons_first = false;
    for (int i = 7; i < argc; i++) {
        if (strcmp(argv[i], "addr") == 0) show_addr = true;
        if (strcmp(argv[i], "cfirst") == 0) cons_first = true;
    }

    queue q(cap);
    q.lock_first = variant == "lock_first";
    q.use_m = variant != "no_mutex";
    std::vector<actor> acts(np + nc + 1);
    for (int i = 0; i < np; i++) acts[i].name = "P" + std::to_string(i);
    for (int i = 0; i < nc; i++) acts[np + i].name = "C" + std::to_string(i);
    int main_id = np + nc;
    acts[main_id].name = "M";
    acts[main_id].tid = gettid();
    std::vector<std::atomic<int>> seen(n);
    std::atomic<long> bad{0};
    std::atomic<bool> finished{false};
    std::atomic<int> wd_tid{0};

    // lost, duplicated and out-of-range values among the values taken so far
    auto count_seen = [&] {
        long lost = 0, dup = 0;
        for (long v = 0; v < n; v++) {
            int k = seen[v].load();
            if (k == 0) lost++;
            if (k > 1) dup += k - 1;
        }
        return " lost=" + std::to_string(lost) + " dup=" + std::to_string(dup) +
               " bad=" + std::to_string(bad.load());
    };

    char head[160];
    snprintf(head, sizeof head, "variant=%s P=%d C=%d cap=%ld n=%ld start=%s run=%d",
             variant.c_str(), np, nc, cap, n, cons_first ? "C_first" : "P_first", run_no);
    if (show_addr)
        printf("addr m=%p free_slots=%p items=%p\n", (void*)&q.m, (void*)&q.free_slots,
               (void*)&q.items);
    fflush(stdout);

    std::thread watchdog([&] {
        wd_tid = gettid();
        using clk = std::chrono::steady_clock;
        long last = -1;
        auto last_t = clk::now();
        while (!finished) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            long now = q.stored.load() + q.taken.load();
            if (now != last) {
                last = now;
                last_t = clk::now();
                continue;
            }
            if (clk::now() - last_t < std::chrono::milliseconds(300)) continue;
            long s = q.stored.load(), t = q.taken.load();
            int h = q.holder.load();
            std::string line = std::string("run ") + head;
            if (q.use_m) {
                line += " result=deadlock";
            } else {
                line += " result=hang";
            }
            line += " stored=" + std::to_string(s) + " taken=" + std::to_string(t) +
                    " buffer=" + std::to_string(s - t) +
                    " m_holder=" + (h < 0 ? std::string("none") : acts[h].name) +
                    " free_slots=" + std::to_string(sem_value(q.free_slots)) +
                    " items=" + std::to_string(sem_value(q.items));
            if (!q.use_m)
                line += " tail=" + std::to_string(q.tail.load()) +
                        " head=" + std::to_string(q.head.load()) + count_seen();
            line += " threads=";
            for (size_t i = 0; i < acts.size(); i++) {
                int w = acts[i].where.load();
                int r = acts[i].first_rank.load();
                line += (i ? " " : "") + acts[i].name + ":" + where_name[w] + ":first_lock=";
                if (r == 0) line += "none";
                else line += std::to_string(r) + "@" + std::to_string(acts[i].first_stored.load());
                if (w != w_done) line += ":" + kernel_state(acts[i].tid.load(), q, acts);
            }
            printf("%s\n", line.c_str());
            fflush(stdout);
            _exit(3);
        }
    });

    std::vector<std::thread> prod, cons;
    std::vector<std::pair<std::string, pthread_t>> handles = {
        {"W", watchdog.native_handle()}, {"M", pthread_self()}};
    auto start_producers = [&] {
        for (int p = 0; p < np; p++) {
            prod.emplace_back([&, p] {
                actor& a = acts[p];
                a.tid = gettid();
                for (long v = p; v < n; v += np) q.push(v, p, a);
                a.where = w_done;
            });
            handles.push_back({acts[p].name, prod.back().native_handle()});
        }
    };
    if (!cons_first) start_producers();
    for (int c = 0; c < nc; c++) {
        cons.emplace_back([&, c] {
            int me = np + c;
            actor& a = acts[me];
            a.tid = gettid();
            for (;;) {
                long v = q.pop(me, a);
                if (v < 0) break;
                if (v >= n) bad++;
                else seen[v].fetch_add(1, rlx);
            }
            a.where = w_done;
        });
        handles.push_back({acts[np + c].name, cons.back().native_handle()});
    }
    if (cons_first) start_producers();

    actor& ma = acts[main_id];
    ma.where = w_join;
    for (auto& t : prod) t.join();
    ma.where = w_run;
    for (int c = 0; c < nc; c++) q.push(-1, main_id, ma);
    ma.where = w_join;
    for (auto& t : cons) t.join();
    ma.where = w_run;
    finished = true;
    watchdog.join();

    if (show_addr)
        for (auto& [name, pt] : handles) {
            int tid = name == "W" ? wd_tid.load() : 0;
            for (auto& a : acts)
                if (a.name == name) tid = a.tid.load();
            printf("thread %s tid=%d pthread_t=0x%lx\n", name.c_str(), tid, (unsigned long)pt);
        }
    printf("run %s result=done stored=%ld taken=%ld tail=%ld head=%ld%s max_used=%ld "
           "free_slots_end=%d items_end=%d\n",
           head, q.stored.load(), q.taken.load(), q.tail.load(), q.head.load(),
           count_seen().c_str(), q.max_used.load(), sem_value(q.free_slots),
           sem_value(q.items));
    return 0;
}
```

</details>

<details>
<summary>Code (sem_probe.cpp)</summary>

```cpp
// sem_probe.cpp: which release() of a libstdc++ 11 std::counting_semaphore
// makes a futex call. Run it under strace -f -e trace=futex,write: each step
// first writes one marker line (the counter value before the step), so the
// strace log shows the futex calls that belong to each step.
//   step 1: release with the counter at 0 and no thread waiting
//   step 2: release with the counter at 1
//   step 3: release with the counter at 0 and one thread asleep in acquire
// then main joins that thread and prints its tid and pthread_t.
// build: g++ -std=c++20 -O2 -Wall -Wextra -pthread sem_probe.cpp -o sem_probe
// run:   strace -f -qq -s 64 -e trace=futex,write -o probe.txt ./sem_probe > /dev/null
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <pthread.h>
#include <semaphore>
#include <string>
#include <thread>
#include <unistd.h>

static_assert(sizeof(std::counting_semaphore<>) == sizeof(int));
int sem_value(std::counting_semaphore<>& s) {
    return __atomic_load_n(reinterpret_cast<int*>(&s), __ATOMIC_SEQ_CST);
}

void mark(const char* step, std::counting_semaphore<>& s) {
    std::string line = std::string(step) + " counter=" + std::to_string(sem_value(s)) + "\n";
    if (write(1, line.data(), line.size()) < 0) _exit(1);
}

// true when thread tid sleeps in futex() on the word at addr
bool in_futex(int tid, const void* addr) {
    std::string path = "/proc/self/task/" + std::to_string(tid) + "/syscall";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    long nr = -1;
    unsigned long a0 = 0;
    int k = fscanf(f, "%ld %lx", &nr, &a0);
    fclose(f);
    return k == 2 && nr == 202 && a0 == (uintptr_t)addr;
}

int main() {
    std::counting_semaphore<> s(0);
    mark("step1 release, no waiter", s);
    s.release();
    mark("step2 release", s);
    s.release();
    s.acquire();
    s.acquire();

    std::atomic<int> tid{0};
    std::thread t([&] {
        tid = gettid();
        s.acquire();
    });
    while (tid == 0 || !in_futex(tid, &s)) usleep(1000);
    mark("step3 release, one thread asleep", s);
    s.release();
    pthread_t pt = t.native_handle();
    t.join();
    std::string end = "joined tid=" + std::to_string(tid.load()) + " pthread_t=0x";
    char hex[32];
    snprintf(hex, sizeof hex, "%lx", (unsigned long)pt);
    end += hex;
    mark(end.c_str(), s);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: all runs of sem_queue (run from the lab directory: ./run.sh).
# Correctness runs only (no timing), so no lock and no pinning.
# Every run line goes to runs.txt and to the screen.
# Part 0 shows which futex flags this libstdc++ build uses.
# Part 4 runs sem_probe under strace (futex calls of release() at counter 0
# and 1) and prints its log, then one small ordered case under strace into
# futex.txt (the program prints the addresses of m, free_slots, items and
# each thread's tid and pthread_t into addr.txt).
echo "g++: $(g++ --version | head -1)  kernel: $(uname -r)  cpus: $(nproc)"
c=/sys/devices/system/cpu
echo "ac_online=$(cat /sys/class/power_supply/AC/online) governor=$(cat "${c}/cpu0/cpufreq/scaling_governor")" \
    "epp=$(cat "${c}/cpu0/cpufreq/energy_performance_preference") no_turbo=$(cat "${c}/intel_pstate/no_turbo")" \
    "load=$(cut -d' ' -f1-3 /proc/loadavg)"
# 0. futex flavour of libstdc++ 11 (grep -c exits 1 when the count is 0)
h=/usr/include/x86_64-linux-gnu/c++/11/bits/c++config.h
echo "grep -c _GLIBCXX_HAVE_LINUX_FUTEX_PRIVATE c++config.h: $(grep -c _GLIBCXX_HAVE_LINUX_FUTEX_PRIVATE "${h}" || true)"
echo "grep -n 'define _GLIBCXX_HAVE_LINUX_FUTEX ' c++config.h: $(grep -n "define _GLIBCXX_HAVE_LINUX_FUTEX " "${h}")"
: > runs.txt
n=100000
# 1. ordered, 5 runs per setting, settings interleaved
for r in 1 2 3 4 5; do
    for s in "1 1 1" "1 4 4" "4 4 16" "4 1 4"; do
        read -r np nc cap <<< "${s}"
        ./sem_queue ordered "${np}" "${nc}" "${cap}" "${n}" "${r}" | tee -a runs.txt
    done
done
# 2. no_mutex, the setting of ordered (4, 4, 16), 5 runs
for r in 1 2 3 4 5; do
    ./sem_queue no_mutex 4 4 16 "${n}" "${r}" | tee -a runs.txt
done
# 3. lock_first, 10 runs per setting; control: consumers started first
for r in 1 2 3 4 5 6 7 8 9 10; do
    for s in "1 1 4" "2 2 4"; do
        read -r np nc cap <<< "${s}"
        ./sem_queue lock_first "${np}" "${nc}" "${cap}" "${n}" "${r}" | tee -a runs.txt
        ./sem_queue lock_first "${np}" "${nc}" "${cap}" "${n}" "${r}" cfirst | tee -a runs.txt
    done
done
# 4. futex calls under strace: the probe, then one small ordered run
strace -f -qq -s 64 -e trace=futex,write -o probe.txt ./sem_probe > /dev/null
cat probe.txt
strace -f -qq -e trace=futex -o futex.txt ./sem_queue ordered 1 4 4 2000 1 addr | tee addr.txt
echo "load=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: per variant and setting, the number of runs and the count of each
# outcome (done, deadlocked, hung), with the median and min-max of the
# numbers that vary: lost and duplicated values, the tail and head moves
# lost to the race (stored - tail, taken - head), and the stuck states (who
# holds m, who waits where, which thread called lock(m) first, how many items
# were stored when each consumer first called lock(m)).
# run: python3 -I sum.py runs.txt
import statistics
import sys
from collections import Counter, defaultdict

groups = defaultdict(list)
for line in open(sys.argv[1]):
    if not line.startswith("run "):
        continue
    kv = {}
    rest = line.split(" threads=")
    for tok in rest[0].split()[1:]:
        k, v = tok.split("=", 1)
        kv[k] = v
    kv["threads"] = rest[1].split() if len(rest) > 1 else []
    key = (kv["variant"], kv["P"], kv["C"], kv["cap"], kv["start"])
    groups[key].append(kv)


def rng(vals):
    vals = [int(v) for v in vals]
    return f"median {statistics.median(vals):g} (min {min(vals)} max {max(vals)})"


def race(runs):
    return (f"lost per run {rng([r['lost'] for r in runs])}"
            f"  dup per run {rng([r['dup'] for r in runs])}"
            f"  out of range={sum(int(r['bad']) for r in runs)}"
            f"  stored-tail {rng([int(r['stored']) - int(r['tail']) for r in runs])}"
            f"  taken-head {rng([int(r['taken']) - int(r['head']) for r in runs])}")


for key, runs in groups.items():
    variant, p, c, cap, start = key
    head = f"{variant} P={p} C={c} cap={cap} start={start}: runs={len(runs)}"
    done = [r for r in runs if r["result"] == "done"]
    dead = [r for r in runs if r["result"] == "deadlock"]
    hung = [r for r in runs if r["result"] == "hang"]
    print(f"{head} done={len(done)} deadlocked={len(dead)} hung={len(hung)}")
    if done:
        ok_end = sum(r["free_slots_end"] == cap and r["items_end"] == "0" for r in done)
        print(f"  done runs: {race(done)}"
              f"  stored per run {rng([r['stored'] for r in done])}"
              f"  max_used {rng([r['max_used'] for r in done])}"
              f"  runs ending with free_slots=cap and items=0: {ok_end}")
    if hung:
        print(f"  hung runs: {race(hung)}")
    stuck = dead + hung
    if stuck:
        print(f"  items stored before the stop: {rng([r['stored'] for r in stuck])}"
              f"  taken: {rng([r['taken'] for r in stuck])}")
        states = defaultdict(list)
        for r in stuck:
            parts = [t.split(":") for t in r["threads"]]
            # name:where:state:syscall, without first_lock and the futex word
            waits = " ".join(sorted(":".join(x[i] for i in (0, 1, 3, 4) if i < len(x))
                                    for x in parts))
            states[(r["m_holder"], r["buffer"], r["free_slots"], r["items"], waits)].append(parts)
        for (h, b, f, i, w), lst in states.items():
            print(f"  runs={len(lst)}: m_holder={h} buffer={b} free_slots={f} items={i} | {w}")
            if variant == "no_mutex":
                continue
            first = Counter()
            cons_at = Counter()
            for parts in lst:
                for x in parts:
                    if x[2] == "first_lock=1@0":
                        first[x[0]] += 1
                    if x[0].startswith("C"):
                        cons_at[x[2].split("@")[1]] += 1
            print("    first thread to call lock(m) (thread:runs): "
                  + " ".join(f"{k}:{v}" for k, v in sorted(first.items()))
                  + "  | stored when each consumer first called lock(m) (stored:consumers): "
                  + " ".join(f"{k}:{v}" for k, v in sorted(cons_at.items())))
```

</details>

<details>
<summary>Code (futex.py)</summary>

```python
# futex.py: count the futex calls of one strace -f log by the futex word, the
# op and the value argument, and their return values.
# Futex words: m, free_slots, items (from the program's addr line), or
# tid(X)@pthread_t+0xNNN when the word lies in thread X's struct pthread
# (from the program's thread lines: tid and pthread_t of every thread).
# Value argument: for a wait the expected value (tid(X) when it equals X's
# tid), for a wake how many threads to wake at most (2147483647 = INT_MAX =
# all). Return value: for a wake how many threads it woke; for a wait 0 =
# woken, EAGAIN = the word no longer held the expected value.
# by = which threads made the calls. Then, per semaphore word, the threads
# woken in total against the waits that returned 0, and the log lines of
# the words with few calls (strace pid -> thread name, address -> word name).
# run: python3 -I futex.py addr.txt futex.txt
import re
import sys
from collections import Counter, defaultdict

addr = {}      # address -> m, free_slots, items
names = {}     # tid (as text) -> thread name
handles = []   # (name, pthread_t)
for line in open(sys.argv[1]):
    if line.startswith("addr "):
        for tok in line.split()[1:]:
            k, v = tok.split("=")
            addr[int(v, 16)] = k
    if line.startswith("thread "):
        _, name, tid, pt = line.split()
        names[tid.split("=")[1]] = name
        handles.append((name, int(pt.split("=")[1], 16)))


def word(a):
    if a in addr:
        return addr[a]
    for name, pt in handles:
        if 0 <= a - pt < 0x1000:
            return f"tid({name})@pthread_t+0x{a - pt:x}"
    return "other"


calls = Counter()             # (word, op, arg) -> number of calls
rets = Counter()              # (word, op, arg, return value) -> number of calls
by = defaultdict(Counter)     # (word, op, arg) -> caller -> number of calls
pending = {}                  # pid -> key of an unfinished call
shown = defaultdict(list)     # word -> rendered log lines
call_re = re.compile(r"^(\d+) +futex\((0x[0-9a-f]+), ([\w|]+), (\d+)")
lines = open(sys.argv[2]).read().splitlines()
for no, line in enumerate(lines, 1):
    m = call_re.match(line)
    if m:
        pid, a, op, arg = m.groups()
        w = word(int(a, 16))
        argv = names.get(arg)
        key = (w, op, f"tid({argv})" if argv and w not in addr.values() else arg)
        calls[key] += 1
        by[key][names.get(pid, pid)] += 1
        line = line.replace(a, w)
        if "<unfinished" in line:
            pending[pid] = key
    else:
        r = re.match(r"^(\d+) +<\.\.\. futex resumed>", line)
        if not r or r.group(1) not in pending:
            continue
        pid = r.group(1)
        key = pending.pop(pid)
    shown[key[0]].append(f"#{no} {names.get(pid, pid)}" + line[len(pid):])
    if "<unfinished" in line:
        continue
    ret = re.search(r"= (-?\d+)(?: (\w+))?", line)
    if ret:
        rets[key + (ret.group(2) or ret.group(1),)] += 1

print(f"log lines={len(lines)}")
used = {k[0] for k in calls}
for w in ("m", "free_slots", "items"):
    if w not in used:
        print(f"{w}: no futex call")
for key, k in sorted(calls.items(), key=str):
    w, op, arg = key
    r = sorted((v, n) for (o, p, a, v), n in rets.items() if (o, p, a) == key)
    who = ",".join(f"{t}:{n}" for t, n in sorted(by[key].items()))
    print(f"{w} {op} arg={arg} calls={k} by={who} returned: "
          + " ".join(f"{v}:{n}" for v, n in r))
for w in ("m", "free_slots", "items"):
    if w not in used:
        continue
    woken = sum(int(v) * n for (o, p, a, v), n in rets.items()
                if o == w and p == "FUTEX_WAKE" and v.isdigit())
    waits0 = sum(n for (o, p, a, v), n in rets.items()
                 if o == w and p.startswith("FUTEX_WAIT") and v == "0")
    print(f"{w}: threads woken by its FUTEX_WAKE calls={woken},"
          f" its waits that returned 0={waits0}")
for w in sorted(used, key=str):
    if len(shown[w]) <= 12:
        print(f"log lines on {w}:")
        for s in shown[w]:
            print("  " + re.sub(r" +", " ", s))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra -pthread sem_queue.cpp -o sem_queue
g++ -std=c++20 -O2 -Wall -Wextra -pthread sem_probe.cpp -o sem_probe
chmod +x run.sh
./run.sh
# -> g++: g++ (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0  kernel: 6.8.0-40-generic  cpus: 22
# -> ac_online=1 governor=powersave epp=balance_performance no_turbo=0 load=2.21 2.66 3.16
# -> grep -c _GLIBCXX_HAVE_LINUX_FUTEX_PRIVATE c++config.h: 0
# -> grep -n 'define _GLIBCXX_HAVE_LINUX_FUTEX ' c++config.h: 1002:#define _GLIBCXX_HAVE_LINUX_FUTEX 1
# -> run variant=ordered P=1 C=1 cap=1 n=100000 start=P_first run=1 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=1 free_slots_end=1 items_end=0
# -> run variant=ordered P=1 C=4 cap=4 n=100000 start=P_first run=1 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=4 C=4 cap=16 n=100000 start=P_first run=1 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=16 free_slots_end=16 items_end=0
# -> run variant=ordered P=4 C=1 cap=4 n=100000 start=P_first run=1 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=1 C=1 cap=1 n=100000 start=P_first run=2 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=1 free_slots_end=1 items_end=0
# -> run variant=ordered P=1 C=4 cap=4 n=100000 start=P_first run=2 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=4 C=4 cap=16 n=100000 start=P_first run=2 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=16 free_slots_end=16 items_end=0
# -> run variant=ordered P=4 C=1 cap=4 n=100000 start=P_first run=2 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=1 C=1 cap=1 n=100000 start=P_first run=3 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=1 free_slots_end=1 items_end=0
# -> run variant=ordered P=1 C=4 cap=4 n=100000 start=P_first run=3 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=4 C=4 cap=16 n=100000 start=P_first run=3 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=16 free_slots_end=16 items_end=0
# -> run variant=ordered P=4 C=1 cap=4 n=100000 start=P_first run=3 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=1 C=1 cap=1 n=100000 start=P_first run=4 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=1 free_slots_end=1 items_end=0
# -> run variant=ordered P=1 C=4 cap=4 n=100000 start=P_first run=4 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=4 C=4 cap=16 n=100000 start=P_first run=4 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=16 free_slots_end=16 items_end=0
# -> run variant=ordered P=4 C=1 cap=4 n=100000 start=P_first run=4 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=1 C=1 cap=1 n=100000 start=P_first run=5 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=1 free_slots_end=1 items_end=0
# -> run variant=ordered P=1 C=4 cap=4 n=100000 start=P_first run=5 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=ordered P=4 C=4 cap=16 n=100000 start=P_first run=5 result=done stored=100004 taken=100004 tail=100004 head=100004 lost=0 dup=0 bad=0 max_used=16 free_slots_end=16 items_end=0
# -> run variant=ordered P=4 C=1 cap=4 n=100000 start=P_first run=5 result=done stored=100001 taken=100001 tail=100001 head=100001 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> run variant=no_mutex P=4 C=4 cap=16 n=100000 start=P_first run=1 result=hang stored=100004 taken=100004 buffer=0 m_holder=none free_slots=16 items=0 tail=72589 head=87801 lost=27763 dup=27767 bad=0 threads=P0:done:first_lock=none P1:done:first_lock=none P2:done:first_lock=none P3:done:first_lock=none C0:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C1:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C2:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C3:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(C0))
# -> run variant=no_mutex P=4 C=4 cap=16 n=100000 start=P_first run=2 result=hang stored=100004 taken=100004 buffer=0 m_holder=none free_slots=16 items=0 tail=76112 head=85797 lost=25613 dup=25617 bad=0 threads=P0:done:first_lock=none P1:done:first_lock=none P2:done:first_lock=none P3:done:first_lock=none C0:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C1:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C2:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C3:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(C0))
# -> run variant=no_mutex P=4 C=4 cap=16 n=100000 start=P_first run=3 result=hang stored=100004 taken=100004 buffer=0 m_holder=none free_slots=16 items=0 tail=94597 head=94795 lost=9485 dup=9489 bad=0 threads=P0:done:first_lock=none P1:done:first_lock=none P2:done:first_lock=none P3:done:first_lock=none C0:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C1:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C2:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C3:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(C0))
# -> run variant=no_mutex P=4 C=4 cap=16 n=100000 start=P_first run=4 result=hang stored=100004 taken=100004 buffer=0 m_holder=none free_slots=16 items=0 tail=87610 head=86904 lost=18285 dup=18287 bad=0 threads=P0:done:first_lock=none P1:done:first_lock=none P2:done:first_lock=none P3:done:first_lock=none C0:done:first_lock=none C1:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C2:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C3:done:first_lock=none M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(C1))
# -> run variant=no_mutex P=4 C=4 cap=16 n=100000 start=P_first run=5 result=hang stored=100004 taken=100004 buffer=0 m_holder=none free_slots=16 items=0 tail=70829 head=87262 lost=28859 dup=28863 bad=0 threads=P0:done:first_lock=none P1:done:first_lock=none P2:done:first_lock=none P3:done:first_lock=none C0:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C1:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C2:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) C3:acquire(items):first_lock=none:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(C0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=1 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=1 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=1 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=1 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=2 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=2 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=2 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=2 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=3 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=3 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=3 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=3 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=4 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=4 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=4 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=4 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=5 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=5 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=5 result=deadlock stored=4 taken=0 buffer=4 m_holder=P1 free_slots=0 items=4 threads=P0:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) P1:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=5 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=6 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=6 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=6 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=6 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=7 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=7 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=7 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=7 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=8 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=8 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=8 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=8 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=9 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=9 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=9 result=deadlock stored=4 taken=0 buffer=4 m_holder=P1 free_slots=0 items=4 threads=P0:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) P1:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=9 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=P_first run=10 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) C0:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=1 C=1 cap=4 n=100000 start=C_first run=10 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=P_first run=10 result=deadlock stored=4 taken=0 buffer=4 m_holder=P0 free_slots=0 items=4 threads=P0:acquire(free_slots):first_lock=1@0:S:202:futex(free_slots,op=0x0,val=0) P1:lock(m):first_lock=2@4:S:202:futex(m,op=0x80,val=2) C0:lock(m):first_lock=3@4:S:202:futex(m,op=0x80,val=2) C1:lock(m):first_lock=4@4:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> run variant=lock_first P=2 C=2 cap=4 n=100000 start=C_first run=10 result=deadlock stored=0 taken=0 buffer=0 m_holder=C0 free_slots=4 items=0 threads=P0:lock(m):first_lock=3@0:S:202:futex(m,op=0x80,val=2) P1:lock(m):first_lock=4@0:S:202:futex(m,op=0x80,val=2) C0:acquire(items):first_lock=1@0:S:202:futex(items,op=0x0,val=0) C1:lock(m):first_lock=2@0:S:202:futex(m,op=0x80,val=2) M:join:first_lock=none:S:202:futex(other,op=0x109,val=tid(P0))
# -> 51809 write(1, "step1 release, no waiter counter=0\n", 35) = 35
# -> 51809 futex(0x7fff182924d8, FUTEX_WAKE, 2147483647) = 0
# -> 51809 write(1, "step2 release counter=1\n", 24) = 24
# -> 51810 futex(0x7fff182924d8, FUTEX_WAIT, 0, NULL <unfinished ...>
# -> 51809 write(1, "step3 release, one thread asleep counter=0\n", 43) = 43
# -> 51809 futex(0x7fff182924d8, FUTEX_WAKE, 2147483647) = 1
# -> 51810 <... futex resumed>)              = 0
# -> 51809 futex(0x795c15600910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 51810, NULL, FUTEX_BITSET_MATCH_ANY) = 0
# -> 51809 write(1, "joined tid=51810 pthread_t=0x795c15600640 counter=0\n", 52) = 52
# -> addr m=0x7fff4de81c40 free_slots=0x7fff4de81c38 items=0x7fff4de81c3c
# -> thread W tid=51817 pthread_t=0x7b62e3600640
# -> thread M tid=51816 pthread_t=0x7b62e369d3c0
# -> thread P0 tid=51818 pthread_t=0x7b62e2c00640
# -> thread C0 tid=51819 pthread_t=0x7b62e2200640
# -> thread C1 tid=51820 pthread_t=0x7b62e1800640
# -> thread C2 tid=51821 pthread_t=0x7b62e0e00640
# -> thread C3 tid=51822 pthread_t=0x7b62e0400640
# -> run variant=ordered P=1 C=4 cap=4 n=2000 start=P_first run=1 result=done stored=2004 taken=2004 tail=2004 head=2004 lost=0 dup=0 bad=0 max_used=4 free_slots_end=4 items_end=0
# -> load=2.72 2.76 3.18
python3 -I sum.py runs.txt
# -> ordered P=1 C=1 cap=1 start=P_first: runs=5 done=5 deadlocked=0 hung=0
# ->   done runs: lost per run median 0 (min 0 max 0)  dup per run median 0 (min 0 max 0)  out of range=0  stored-tail median 0 (min 0 max 0)  taken-head median 0 (min 0 max 0)  stored per run median 100001 (min 100001 max 100001)  max_used median 1 (min 1 max 1)  runs ending with free_slots=cap and items=0: 5
# -> ordered P=1 C=4 cap=4 start=P_first: runs=5 done=5 deadlocked=0 hung=0
# ->   done runs: lost per run median 0 (min 0 max 0)  dup per run median 0 (min 0 max 0)  out of range=0  stored-tail median 0 (min 0 max 0)  taken-head median 0 (min 0 max 0)  stored per run median 100004 (min 100004 max 100004)  max_used median 4 (min 4 max 4)  runs ending with free_slots=cap and items=0: 5
# -> ordered P=4 C=4 cap=16 start=P_first: runs=5 done=5 deadlocked=0 hung=0
# ->   done runs: lost per run median 0 (min 0 max 0)  dup per run median 0 (min 0 max 0)  out of range=0  stored-tail median 0 (min 0 max 0)  taken-head median 0 (min 0 max 0)  stored per run median 100004 (min 100004 max 100004)  max_used median 16 (min 16 max 16)  runs ending with free_slots=cap and items=0: 5
# -> ordered P=4 C=1 cap=4 start=P_first: runs=5 done=5 deadlocked=0 hung=0
# ->   done runs: lost per run median 0 (min 0 max 0)  dup per run median 0 (min 0 max 0)  out of range=0  stored-tail median 0 (min 0 max 0)  taken-head median 0 (min 0 max 0)  stored per run median 100001 (min 100001 max 100001)  max_used median 4 (min 4 max 4)  runs ending with free_slots=cap and items=0: 5
# -> no_mutex P=4 C=4 cap=16 start=P_first: runs=5 done=0 deadlocked=0 hung=5
# ->   hung runs: lost per run median 25613 (min 9485 max 28859)  dup per run median 25617 (min 9489 max 28863)  out of range=0  stored-tail median 23892 (min 5407 max 29175)  taken-head median 12742 (min 5209 max 14207)
# ->   items stored before the stop: median 100004 (min 100004 max 100004)  taken: median 100004 (min 100004 max 100004)
# ->   runs=4: m_holder=none buffer=0 free_slots=16 items=0 | C0:acquire(items):S:202 C1:acquire(items):S:202 C2:acquire(items):S:202 C3:acquire(items):S:202 M:join:S:202 P0:done P1:done P2:done P3:done
# ->   runs=1: m_holder=none buffer=0 free_slots=16 items=0 | C0:done C1:acquire(items):S:202 C2:acquire(items):S:202 C3:done M:join:S:202 P0:done P1:done P2:done P3:done
# -> lock_first P=1 C=1 cap=4 start=P_first: runs=10 done=0 deadlocked=10 hung=0
# ->   items stored before the stop: median 4 (min 0 max 4)  taken: median 0 (min 0 max 0)
# ->   runs=7: m_holder=P0 buffer=4 free_slots=0 items=4 | C0:lock(m):S:202 M:join:S:202 P0:acquire(free_slots):S:202
# ->     first thread to call lock(m) (thread:runs): P0:7  | stored when each consumer first called lock(m) (stored:consumers): 4:7
# ->   runs=3: m_holder=C0 buffer=0 free_slots=4 items=0 | C0:acquire(items):S:202 M:join:S:202 P0:lock(m):S:202
# ->     first thread to call lock(m) (thread:runs): C0:3  | stored when each consumer first called lock(m) (stored:consumers): 0:3
# -> lock_first P=1 C=1 cap=4 start=C_first: runs=10 done=0 deadlocked=10 hung=0
# ->   items stored before the stop: median 0 (min 0 max 4)  taken: median 0 (min 0 max 0)
# ->   runs=9: m_holder=C0 buffer=0 free_slots=4 items=0 | C0:acquire(items):S:202 M:join:S:202 P0:lock(m):S:202
# ->     first thread to call lock(m) (thread:runs): C0:9  | stored when each consumer first called lock(m) (stored:consumers): 0:9
# ->   runs=1: m_holder=P0 buffer=4 free_slots=0 items=4 | C0:lock(m):S:202 M:join:S:202 P0:acquire(free_slots):S:202
# ->     first thread to call lock(m) (thread:runs): P0:1  | stored when each consumer first called lock(m) (stored:consumers): 4:1
# -> lock_first P=2 C=2 cap=4 start=P_first: runs=10 done=0 deadlocked=10 hung=0
# ->   items stored before the stop: median 4 (min 0 max 4)  taken: median 0 (min 0 max 0)
# ->   runs=7: m_holder=P0 buffer=4 free_slots=0 items=4 | C0:lock(m):S:202 C1:lock(m):S:202 M:join:S:202 P0:acquire(free_slots):S:202 P1:lock(m):S:202
# ->     first thread to call lock(m) (thread:runs): P0:7  | stored when each consumer first called lock(m) (stored:consumers): 4:14
# ->   runs=2: m_holder=P1 buffer=4 free_slots=0 items=4 | C0:lock(m):S:202 C1:lock(m):S:202 M:join:S:202 P0:lock(m):S:202 P1:acquire(free_slots):S:202
# ->     first thread to call lock(m) (thread:runs): P1:2  | stored when each consumer first called lock(m) (stored:consumers): 4:4
# ->   runs=1: m_holder=C0 buffer=0 free_slots=4 items=0 | C0:acquire(items):S:202 C1:lock(m):S:202 M:join:S:202 P0:lock(m):S:202 P1:lock(m):S:202
# ->     first thread to call lock(m) (thread:runs): C0:1  | stored when each consumer first called lock(m) (stored:consumers): 0:2
# -> lock_first P=2 C=2 cap=4 start=C_first: runs=10 done=0 deadlocked=10 hung=0
# ->   items stored before the stop: median 0 (min 0 max 0)  taken: median 0 (min 0 max 0)
# ->   runs=10: m_holder=C0 buffer=0 free_slots=4 items=0 | C0:acquire(items):S:202 C1:lock(m):S:202 M:join:S:202 P0:lock(m):S:202 P1:lock(m):S:202
# ->     first thread to call lock(m) (thread:runs): C0:10  | stored when each consumer first called lock(m) (stored:consumers): 0:20
python3 -I futex.py addr.txt futex.txt
# -> log lines=5711
# -> m: no futex call
# -> free_slots FUTEX_WAIT arg=0 calls=1 by=P0:1 returned: 0:1
# -> free_slots FUTEX_WAKE arg=2147483647 calls=2 by=C0:1,C3:1 returned: 0:1 1:1
# -> items FUTEX_WAIT arg=0 calls=1314 by=C0:344,C1:391,C2:366,C3:213 returned: 0:888 EAGAIN:426
# -> items FUTEX_WAKE arg=2147483647 calls=1998 by=M:1,P0:1997 returned: 0:1252 1:609 2:133 3:3 4:1
# -> tid(C0)@pthread_t+0x2d0 FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME arg=tid(C0) calls=1 by=M:1 returned: 0:1
# -> tid(P0)@pthread_t+0x2d0 FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME arg=tid(P0) calls=1 by=M:1 returned: 0:1
# -> tid(W)@pthread_t+0x2d0 FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME arg=tid(W) calls=1 by=M:1 returned: 0:1
# -> free_slots: threads woken by its FUTEX_WAKE calls=1, its waits that returned 0=1
# -> items: threads woken by its FUTEX_WAKE calls=888, its waits that returned 0=888
# -> log lines on free_slots:
# ->   #2 P0 futex(free_slots, FUTEX_WAIT, 0, NULL <unfinished ...>
# ->   #3 C0 futex(free_slots, FUTEX_WAKE, 2147483647) = 1
# ->   #4 P0 <... futex resumed>) = 0
# ->   #5709 C3 futex(free_slots, FUTEX_WAKE, 2147483647) = 0
# -> log lines on tid(C0)@pthread_t+0x2d0:
# ->   #5708 M futex(tid(C0)@pthread_t+0x2d0, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 51819, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# ->   #5710 M <... futex resumed>) = 0
# -> log lines on tid(P0)@pthread_t+0x2d0:
# ->   #20 M futex(tid(P0)@pthread_t+0x2d0, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 51818, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# ->   #5702 M <... futex resumed>) = 0
# -> log lines on tid(W)@pthread_t+0x2d0:
# ->   #5711 M futex(tid(W)@pthread_t+0x2d0, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 51817, NULL, FUTEX_BITSET_MATCH_ANY) = 0
```

</details>

`ordered` đúng ở cả 20 lần chạy: không giá trị nào bị mất hay bị lấy hai lần. Số phần tử trong bộ đệm có lúc chạm `cap` nhưng không bao giờ vượt (`max_used`). Khi chạy xong, `free_slots` trở về `cap` và `items` về 0.

**`no_mutex` treo cả 5 lần chạy** (P = 4, C = 4, `cap` = 16). Hai semaphore vẫn đúng: lúc treo, mỗi lần chạy có 100004 lần ghi và 100004 lần đọc, `free_slots` là 16 và `items` là 0. Nhưng vị trí ghi và vị trí đọc lệch nhau. Hai producer cùng qua `free_slots` có thể đọc cùng một `tail`, ghi vào cùng một ô, và chỉ dời `tail` một bước. Giá trị ghi trước bị ghi đè và mất. Hai consumer đọc cùng một `head` thì lấy cùng một giá trị. Mỗi lần chạy mất 9485-28859 giá trị (trung vị 25613), và số giá trị bị lấy lặp gần bằng số đó. Lần chạy treo vì main ghi các giá trị -1 vào các ô ở `tail`, còn consumer đọc ở `head`, nên consumer không lấy được -1 ngủ mãi trong `acquire(items)`.

Phần `strace` cho thấy hai cái giá của `release()` trong libstdc++ 11: nó gọi futex wake cả khi không ai ngủ, và mỗi lệnh wake đánh thức mọi thread đang ngủ. Chương trình thử in đúng hai điều đó. `release()` từ 0 khi không thread nào ngủ vẫn gọi `FUTEX_WAKE` với tham số 2147483647 (`INT_MAX`), và lệnh đó trả về 0. `release()` từ 1 không gọi futex. Khi có một thread đang ngủ, lệnh wake trả về 1. Trong lần `ordered` nhỏ, mọi lệnh `FUTEX_WAKE` trên hai semaphore có tham số `INT_MAX`, không lệnh nào có tham số 1. Trên `items` có 1998 lệnh wake:

- 1252 lệnh không đánh thức ai. libstdc++ 11 không đếm số thread đang ngủ, nên mỗi lần `release()` từ 0 đều gọi futex.
- 609 lệnh đánh thức 1 thread, 133 lệnh đánh thức 2, 3 lệnh đánh thức 3, 1 lệnh đánh thức cả 4 consumer.
- Tổng số thread được đánh thức là 888, bằng đúng số lệnh `FUTEX_WAIT` trên `items` trả về 0. 426 lệnh wait khác trả về `EAGAIN`, vì bộ đếm đã khác 0 lúc kernel kiểm.

Các dòng còn lại của phần đếm futex:

- **`free_slots` có 2 lệnh wake.** Lệnh thứ nhất đánh thức producer đang ngủ vì hàng đầy. Lệnh thứ hai không đánh thức ai: producer đã thoát và main đã nằm trong `pthread_join`, nên không ai còn chờ `free_slots`. Đó vẫn là cùng một cơ chế, release từ 0 luôn gọi futex wake.
- **3 lệnh `FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME` đều của main**, trong `pthread_join` của P0, C0 và watchdog. Mỗi lệnh chờ trên word `tid` của thread được join, nằm ở `pthread_t` + 0x2d0, với giá trị là tid của thread đó ([`pthread_join_common.c`, dòng 94-112](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join_common.c#L94-L112)). Kernel xóa word này và đánh thức main khi thread thoát, nên log không có lệnh wake nào trên các word đó.
- **`m` không có lệnh futex nào.** Lock mutex của glibc chỉ gọi futex khi compare-and-swap từ 0 sang 1 thất bại ([`lowlevellock.h`, dòng 94-106](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L94-L106)). Vậy trong lần chạy này, không lần `lock(m)` nào thấy `m` đang bị giữ.

Futex ở đây là bản không private (`FUTEX_WAIT`, không phải `FUTEX_WAIT_PRIVATE`). Dòng `grep` đầu Output cho thấy libstdc++ này không định nghĩa `_GLIBCXX_HAVE_LINUX_FUTEX_PRIVATE`, nên `__private_flag` là 0 ([`atomic_wait.h`, dòng 84-92](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L84-L92)). Với futex private, kernel dựng futex key chỉ từ địa chỉ ảo. Futex không private phải tìm trang nhớ thật, nên đắt hơn một chút ([robust.md mục 5.5](../mutex/types/robust/robust.md)). `strace` làm chậm mọi lệnh futex, nên các con số này chỉ mô tả lần chạy có strace.

### 4.2. Thứ tự acquire

Phải acquire semaphore đếm trước, rồi mới lock mutex. Dijkstra ghi ở [EWD123 mục 4.1, trang EWD123-34](https://pure.tue.nl/ws/files/4279816/344354178746665.pdf#page=38): "the order of the two P-operations in the consumer is essential". OSTEP mục 31.4 dựng lại lỗi khi đảo thứ tự: "The consumer holds the mutex and is waiting for the someone to signal full. The producer could signal full but is waiting for the mutex" ([OSTEP chương 31, trang 10](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-sema.pdf)).

Biến thể `lock_first` của lab ở mục 4.1 lock `m` trước, rồi acquire semaphore khi đang giữ `m`. Cả 40 lần chạy đều deadlock, mỗi lần ở một trong hai trạng thái:

<div align="center">

| Trạng thái | Ai giữ `m` | Thread giữ `m` đang chờ | `free_slots` | `items` | Các thread khác |
|:---|:---|:---|---:|---:|:---|
| Bộ đệm đầy | Producer | `acquire(free_slots)` | 0 | 4 | Chờ trong `lock(m)` |
| Bộ đệm rỗng | Consumer | `acquire(items)` | 4 | 0 | Chờ trong `lock(m)` |

</div>

Ở trạng thái đầy, consumer có thể qua `items` ngay vì `items` là 4. Nhưng với `lock_first`, consumer phải lock `m` trước khi tới `items.acquire()`, và `m` đang bị producer giữ. Chỗ trống mà producer chờ chỉ tới từ `free_slots.release()` của một consumer. Đó là một vòng chờ: producer chờ consumer, consumer chờ producer. Mọi thread đều ở trạng thái `S` trong syscall 202. Thread giữ `m` ngủ trên futex của chính bộ đếm, các thread khác ngủ trên futex của `m`.

Thread nào lock `m` đầu tiên thì quyết định trạng thái. Producer tới trước thì đẩy được 4 phần tử. Ở lần đẩy thứ 5, nó lock `m` rồi ngủ trong `acquire(free_slots)`. Consumer tới trước thì nó ngủ ngay vì `items` là 0. Thứ tự tạo thread chỉ làm lệch xác suất. Tạo producer trước thì dạng đầy xảy ra 7 trên 10 lần (P = 1) và 9 trên 10 lần (P = 2). Tạo consumer trước thì dạng rỗng xảy ra 9 trên 10 và 10 trên 10 lần.

### 4.3. So với condition variable

Hai lời giải giữ cùng bốn yêu cầu, nhưng mỗi cách có chỗ mạnh riêng:

<div align="center">

| Tiêu chí | Semaphore | Condition variable |
|:---|:---|:---|
| Trạng thái | Nằm trong hai bộ đếm | Nằm trong `count`, do mutex bảo vệ |
| Vòng `while` | Không cần, `acquire()` tự kiểm | Bắt buộc (mục 3.2) |
| Điều kiện chờ | Chỉ "bộ đếm lớn hơn 0" | Bất kỳ vị từ nào trên dữ liệu chung |
| Đóng hàng | Không có sẵn, phải gửi phần tử đặc biệt (mục 5.2) | Cờ `closed` và `notify_all` (mục 5.1) |
| Lỗi hay gặp | Đảo thứ tự acquire và lock (mục 4.2) | `if` thay `while`, chung một condvar (mục 3.2, 3.3) |
| Đánh thức trong libstdc++ 11 | Release từ 0 đánh thức mọi thread đang ngủ | `notify_one` đánh thức một thread |

</div>

Semaphore hợp khi điều kiện đúng là một bộ đếm, như số chỗ trống hay số lượt được chạy cùng lúc. Khi điều kiện phức tạp hơn, như "hàng có phần tử hoặc đã đóng", condvar dễ viết đúng hơn.

## 5. Đóng hàng đợi

### 5.1. Cờ đóng

Consumer chờ trên `not_empty` cho tới khi có phần tử. Khi mọi producer đã xong, không còn ai push, nên cũng không còn ai notify `not_empty`. Consumer cần một cách để biết đã hết việc. Không có cách đó thì nó chờ mãi.

Cách chuẩn là cờ `closed`. `close()` đặt cờ khi giữ mutex, như mọi lần đổi trạng thái (mục 3.4). Sau đó nó đánh thức mọi thread đang chờ trên cả hai condvar, vì thread nào cũng phải thấy cờ:

```cpp
void close() {
    {
        std::lock_guard<std::mutex> g(m);
        closed = true;                        // under m, like every state change
    }
    not_empty.notify_all();                   // every waiting consumer must see it
    not_full.notify_all();                    // and every producer blocked on a full queue
}

bool push(long v) {
    std::unique_lock<std::mutex> lk(m);
    while (count == cap && !closed) not_full.wait(lk);
    if (closed) return false;                 // refused: no consumer may be left to take it
    // ... store v as in 3.1
}
```

Pop ở mục 3.1 chờ khi `count == 0 && !closed`, và chỉ trả "hết phần tử" khi hàng rỗng. Vì vậy sau khi đóng, consumer vẫn lấy tiếp các phần tử còn trong hàng. Cách dừng này gọi là lấy cạn (drain). Push sau khi đóng bị từ chối, vì có thể không còn consumer nào lấy phần tử đó. Producer đang chờ trên `not_full` cũng thức và nhận lời từ chối.

Cách thứ hai là dừng ngay (abort). Pop trả "hết phần tử" ngay khi thấy `closed`, dù hàng còn phần tử. Chỉ dòng sau vòng `while` của pop đổi thành `if (closed) return false;`. Các phần tử còn trong hàng bị bỏ.

Chương trình dưới đây so sánh chín cách dừng trên cùng một hàng đợi `cap` = 8. Producer thứ p đẩy 5000 giá trị riêng của nó, và mỗi giá trị lấy được đều được đánh dấu, nên mỗi lần chạy biết giá trị nào bị mất hay bị lấy hai lần. Consumer xử lý mỗi phần tử 200 µs ngoài khóa, producer không làm gì. Consumer là chỗ chậm, nên lúc dừng hàng gần như luôn đầy. Năm cách dừng sau khi mọi producer đã xong:

- `none`: không ai báo cho consumer.
- `close`: main chờ mọi producer xong rồi gọi `close()` với drain. Sau đó main thử push một lần, và lần đó phải bị từ chối.
- `abort`: cùng `close()`, nhưng pop trả "hết phần tử" ngay khi thấy `closed`.
- `pill_main` và `pill_each`: dùng ở mục 5.2.

Bốn cách dừng khi producer còn đang đẩy. Consumer lấy phần tử thứ 1000 gọi `close()` sau khi làm xong phần tử đó, lúc hàng đầy và các producer đang chờ trên `not_full`:

- `close_early` và `abort_early`: như `close` và `abort`.
- `close_no_full` và `abort_no_full`: như hai cách trên, nhưng `close()` quên `not_full.notify_all()` và chỉ notify `not_empty`.

Mỗi cách chạy 5 lần với 4 producer và 2 consumer, và 5 lần với 2 producer và 4 consumer. Mỗi producer và consumer được ghim vào một P-core vật lý riêng (CPU 0, 1, 3, 6, 8, 10). Main và watchdog không ghim. Mỗi lần chạy giữ file khóa chung. Lúc `close()`, chương trình ghi producer nào đang nằm trong `wait` trên `not_full` và trạng thái kernel của nó. Lần push bị từ chối được đếm theo chỗ: trong `wait`, hay ngay ở đầu push. Watchdog coi 300 ms không có push, pop hay thread nào thoát là treo. Khi đó nó in trạng thái hàng, ai đang chờ trên condvar nào, và trạng thái kernel của từng thread. Phần kiểm soát chạy lại `close` và `abort`, mỗi lần đổi một đầu vào: việc 100 µs thay vì 200 µs, hay một thread `SCHED_IDLE` quay vòng trên CPU logic thứ hai của mỗi P-core đó, để core không bao giờ rảnh:

<details>
<summary>Code (close_pill.cpp)</summary>

```cpp
// How consumers of a bounded queue learn that the work is over, what each
// stop scheme guarantees about the items still queued, and how the wrong
// schemes hang.
// Queue: one mutex, not_full / not_empty, while loops, ring of capacity 8.
// Producer p pushes the values p*items .. p*items+items-1. Every value a
// consumer takes is counted in taken[value], so the program checks that each
// item was taken exactly once. A consumer spins work_us per item outside the
// lock, so the consumers are the bottleneck and the queue is full or nearly
// full when the stop comes. The only input that changes is the stop scheme:
//   none       the producers end, nobody tells the consumers
//   close      main joins the producers, then close(): closed=true under the
//              mutex, then notify_all on both condvars; pop says "no item"
//              only when the queue is empty and closed (drain); push after
//              close fails (main tries one push after the stop)
//   abort      the same close(), but pop says "no item" as soon as closed is
//              set, even when items remain
//   pill_main  main joins the producers, then pushes one pill per consumer
//   pill_each  each producer pushes one pill when it ends
//   close_early    the consumer that took item number close_after calls
//                  close() after its work on that item, while the producers
//                  are still pushing; pop drains
//   abort_early    the same early close(), pop returns at once
//   close_no_full  early close() that notifies only not_empty; pop drains
//   abort_no_full  early close() that notifies only not_empty; pop returns
//                  at once
// The stop starts at close(), at main's first pill, or at the first
// producer's pill (pill_each). left_at_stop = items queued at that moment
// = count_at_last_push - pops_to_stop (pops between the last item pushed
// and the stop, which took last_push_to_stop_us).
// close() records, under the mutex and before it sets closed, the state of
// every producer: inside the not_full wait or not, and its kernel state
// (read just before without the lock, kept only if the producer did not
// enter or leave its wait meanwhile).
// A refused push counts as refused_in_wait when the producer was inside the
// not_full wait when closed was set, as refused_at_entry otherwise.
// stop_to_exit_us = stop to the last consumer's exit. For that consumer the
// program also prints the items it took after the stop and, from a sample
// just after the stop to its exit, its CPU time, its time runnable but
// waiting for its CPU (schedstat run_delay), the rest (asleep) and the time
// it spent acquiring the mutex. cycle_us = the slowest consumer's mean time
// per item over the run.
// Producer and consumer thread i runs pinned to the i-th CPU of <cpus>; it
// prints the CPU it ran on (sched_getcpu) at start and at exit.
// A watchdog sees a hang when nothing was pushed, popped or exited for
// hang_ms. It prints the state under the mutex and, for each live thread,
// the kernel state from /proc/self/task/<tid>/stat and syscall (202 = futex
// on x86-64; the futex address is matched against the condvars), then
// calls _exit(3).
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread close_pill.cpp -o close_pill
// Run:   ./close_pill <variant> <P> <C> <items> <work_us> <hang_ms>
//                     <close_after> <cpus> <awake> <run>
//        e.g. ./close_pill close_early 4 2 5000 200 300 1000 0,1,3,6,8,10 - 1
// <awake> is "-" or a CPU list: one SCHED_IDLE thread spins on each listed
// CPU for the whole run (used to keep the pinned CPUs' cores awake).

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using clk = std::chrono::steady_clock;

const int cap = 8;
const int pill = -1;
const int hang_code = 3;

enum scheme_t {
  none,
  close_drain,
  abort_now,
  pill_main,
  pill_each,
  close_early,
  abort_early,
  close_no_full,
  abort_no_full,
  n_schemes
};
const char* scheme_names[] = {"none",        "close",         "abort",
                              "pill_main",   "pill_each",     "close_early",
                              "abort_early", "close_no_full", "abort_no_full"};
enum state_t { no_wait, wait_not_full, wait_not_empty, exited };
const char* state_names[] = {"no_wait", "wait_not_full", "wait_not_empty",
                             "exited"};

bool drains(scheme_t s) {
  return s != abort_now && s != abort_early && s != abort_no_full;
}
bool early(scheme_t s) {
  return s == close_early || s == abort_early || s == close_no_full ||
         s == abort_no_full;
}
bool notifies_full(scheme_t s) {
  return s != close_no_full && s != abort_no_full;
}

struct thread_info {
  bool producer;
  int index;
  int pin = -1;
  int cpu_start = -1;
  int cpu_end = -1;
  pid_t tid = 0;
  state_t state = no_wait;
  long left = 0;  // producer: items not pushed yet
  long got = 0;   // consumer: items taken
  pthread_t handle;
  clk::time_point first_pop;
  clk::time_point exit_time;
  // producer: +1 when it enters and when it leaves the not_full wait;
  // its /proc stat and syscall files, opened at start
  long wait_seq = 0;
  int fd_stat = -1, fd_sys = -1;
  // consumer: items taken at the stop; CPU time and run_delay (time
  // runnable but not running) sampled just after the stop and at the exit;
  // (asked, got) times of each mutex lock that ended after the stop
  long got_at_stop = -1;
  bool sampled = false;
  clk::time_point sample_time, sample_end, exit_read_time;
  double cpu_ns_at_sample = 0, delay_ns_at_sample = 0;
  double cpu_ns_at_exit = 0, delay_ns_at_exit = 0;
  std::vector<std::pair<clk::time_point, clk::time_point>> locks_after_stop;
};

struct queue {
  scheme_t scheme;
  long close_after = 0;
  std::mutex m;
  std::condition_variable not_full;
  std::condition_variable not_empty;
  int buf[cap];
  int head = 0;
  int count = 0;
  int pills_queued = 0;
  bool closed = false;
  bool stopped = false;
  clk::time_point stop_time;
  clk::time_point last_push_time;
  int count_at_last_push = 0;
  long popped_at_last_push = 0;
  long popped_at_stop = 0;
  int left_at_stop = -1;
  long taken_after_stop = 0;
  long pushed = 0;  // items, pills not counted
  long popped = 0;
  long refused = 0;            // every refused push, main's included
  long refused_in_wait = 0;    // producers only
  long refused_at_entry = 0;   // producers only
  int pills_taken = 0;
  int n_wait_not_full = 0;
  int n_wait_not_empty = 0;
  std::string closer = "-";
  std::string at_close = "-";
  int close_tries = 0;
  int wait_not_full_at_close = -1;
  int asleep_not_full_at_close = -1;
  const char* main_phase = "join_producers";
  state_t main_state = no_wait;
  pid_t main_tid = 0;
  std::vector<int> taken;
  std::vector<thread_info> threads;
  std::atomic<long> progress{0};
};

struct kstate {
  char st = '?';
  long nr = -2;  // -2: no syscall number (the thread is running)
  const char* on = "other";
};

// Kernel view of one thread from its /proc stat and syscall files: state
// letter, syscall number, futex object.
kstate read_kstate_fd(queue& q, int fd_stat, int fd_sys) {
  kstate k;
  char buf[512];
  ssize_t n = pread(fd_stat, buf, sizeof buf - 1, 0);
  if (n > 0) {
    buf[n] = 0;
    char* p = strrchr(buf, ')');
    if (p && p[1] == ' ') k.st = p[2];
  }
  unsigned long addr = 0;
  n = pread(fd_sys, buf, sizeof buf - 1, 0);
  if (n > 0) {
    buf[n] = 0;
    if (sscanf(buf, "%ld %lx", &k.nr, &addr) < 1) k.nr = -2;
  }
  auto inside = [addr](void* obj, size_t size) {
    unsigned long b = (unsigned long)obj;
    return addr >= b && addr < b + size;
  };
  if (inside(&q.not_full, sizeof q.not_full)) k.on = "not_full";
  if (inside(&q.not_empty, sizeof q.not_empty)) k.on = "not_empty";
  if (inside(&q.m, sizeof q.m)) k.on = "mutex";
  return k;
}

int open_task_file(pid_t tid, const char* name) {
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/%s", (int)tid, name);
  return open(path, O_RDONLY);
}

kstate read_kstate(queue& q, pid_t tid) {
  int fs = open_task_file(tid, "stat"), fy = open_task_file(tid, "syscall");
  kstate k = read_kstate_fd(q, fs, fy);
  if (fs >= 0) close(fs);
  if (fy >= 0) close(fy);
  return k;
}

std::string proc_state(queue& q, pid_t tid) {
  kstate k = read_kstate(q, tid);
  char out[64];
  if (k.nr == SYS_futex)
    snprintf(out, sizeof out, "%c,futex=%s", k.st, k.on);
  else
    snprintf(out, sizeof out, "%c,syscall=%ld", k.st, k.nr);
  return out;
}

// CPU time of a thread (its CPU clock) and its run_delay from schedstat.
bool cpu_time(pthread_t h, double& cpu_ns) {
  clockid_t cid;
  timespec ts{};
  if (pthread_getcpuclockid(h, &cid) != 0 || clock_gettime(cid, &ts) != 0)
    return false;
  cpu_ns = ts.tv_sec * 1e9 + ts.tv_nsec;
  return true;
}
bool run_delay(pid_t tid, double& delay_ns) {
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", (int)tid);
  unsigned long long run = 0, delay = 0;
  bool ok = false;
  if (FILE* f = fopen(path, "r")) {
    ok = fscanf(f, "%llu %llu", &run, &delay) == 2;
    fclose(f);
  }
  delay_ns = (double)delay;
  return ok;
}

// Caller holds q.m. The live consumers, to sample after the stop.
std::vector<int> live_consumers(queue& q) {
  std::vector<int> v;
  for (size_t i = 0; i < q.threads.size(); i++)
    if (!q.threads[i].producer && q.threads[i].state != exited &&
        q.threads[i].tid != 0)
      v.push_back((int)i);
  return v;
}

// Called by the thread that stopped, without the lock. Only print_run reads
// these fields, after joining every thread.
void sample_consumers(queue& q, const std::vector<int>& idx) {
  for (int i : idx) {
    auto& t = q.threads[i];
    t.sample_time = clk::now();
    t.sampled = cpu_time(t.handle, t.cpu_ns_at_sample) &&
                run_delay(t.tid, t.delay_ns_at_sample);
    t.sample_end = clk::now();
  }
}

// Caller holds q.m.
void mark_stop(queue& q) {
  if (q.stopped) return;
  for (auto& t : q.threads)
    if (!t.producer && t.state != exited) t.got_at_stop = t.got;
  q.stopped = true;
  q.stop_time = clk::now();
  q.left_at_stop = q.count - q.pills_queued;
  q.popped_at_stop = q.popped;
}

// who < 0 is main.
void set_state(queue& q, int who, state_t st) {
  if (who < 0)
    q.main_state = st;
  else
    q.threads[who].state = st;
}

bool push(queue& q, int who, int v) {
  std::unique_lock<std::mutex> lk(q.m);
  if (v == pill && q.scheme == pill_each) mark_stop(q);
  bool waited = false;
  while (q.count == cap && !q.closed) {
    set_state(q, who, wait_not_full);
    if (who >= 0) q.threads[who].wait_seq++;
    q.n_wait_not_full++;
    waited = true;
    q.not_full.wait(lk);
    q.n_wait_not_full--;
    if (who >= 0) q.threads[who].wait_seq++;
    set_state(q, who, no_wait);
  }
  if (q.closed) {
    q.refused++;
    if (who >= 0) (waited ? q.refused_in_wait : q.refused_at_entry)++;
    return false;
  }
  q.buf[(q.head + q.count) % cap] = v;
  q.count++;
  if (v == pill) {
    q.pills_queued++;
  } else {
    q.pushed++;
    q.last_push_time = clk::now();
    q.count_at_last_push = q.count;
    q.popped_at_last_push = q.popped;
    if (who >= 0) q.threads[who].left--;
  }
  q.progress.fetch_add(1, std::memory_order_relaxed);
  q.not_empty.notify_one();
  return true;
}

// closer is set when this pop took item number close_after (early schemes).
bool pop(queue& q, int who, int& v, bool& closer) {
  auto asked = clk::now();
  std::unique_lock<std::mutex> lk(q.m);
  if (q.stopped)
    q.threads[who].locks_after_stop.emplace_back(asked, clk::now());
  while (q.count == 0 && !q.closed) {
    q.threads[who].state = wait_not_empty;
    q.n_wait_not_empty++;
    q.not_empty.wait(lk);
    q.n_wait_not_empty--;
    q.threads[who].state = no_wait;
  }
  if (q.closed && (!drains(q.scheme) || q.count == 0)) return false;
  v = q.buf[q.head];
  q.head = (q.head + 1) % cap;
  q.count--;
  if (v == pill) {
    q.pills_queued--;
    q.pills_taken++;
  } else {
    q.popped++;
    q.taken[v]++;
    if (q.threads[who].got++ == 0) q.threads[who].first_pop = clk::now();
    if (q.stopped) q.taken_after_stop++;
    if (early(q.scheme) && q.popped == q.close_after) closer = true;
  }
  q.progress.fetch_add(1, std::memory_order_relaxed);
  q.not_full.notify_one();
  return true;
}

// Caller holds q.m. Records each producer's state at the close. ks[i] is
// the kernel state of producer i read just before, without the lock; it is
// valid at the close only if the producer's wait_seq is still seq0[i] (it
// stayed inside the same not_full wait), else it is printed as "moved".
void record_at_close(queue& q, const std::vector<kstate>& ks,
                     const std::vector<long>& seq0) {
  std::string s;
  int waiting = 0, asleep = 0;
  for (auto& t : q.threads) {
    if (!t.producer) continue;
    char one[96];
    const kstate& k = ks[t.index];
    if (t.state == exited) {
      snprintf(one, sizeof one, "P%d:exited", t.index);
    } else if (t.wait_seq != seq0[t.index] || t.state != wait_not_full) {
      snprintf(one, sizeof one, "P%d:%s/moved", t.index, state_names[t.state]);
    } else {
      const char* what = k.nr == SYS_futex ? k.on : "running";
      if (k.nr != SYS_futex && k.nr != -2) what = "syscall";
      snprintf(one, sizeof one, "P%d:%s/%c/%s", t.index, state_names[t.state],
               k.st, what);
      if (k.st == 'S' && k.nr == SYS_futex && strcmp(k.on, "not_full") == 0)
        asleep++;
    }
    if (t.state == wait_not_full) waiting++;
    if (!s.empty()) s += ",";
    s += one;
  }
  q.at_close = s;
  q.wait_not_full_at_close = waiting;
  q.asleep_not_full_at_close = asleep;
}

// who < 0 is main.
void close_queue(queue& q, int who) {
  // The producers' kernel state is read without the lock, then the lock is
  // taken again; if a producer left or entered its wait in between, the
  // read is repeated (at most max_tries times) so that the recorded kernel
  // state is the state at the close.
  const int max_tries = 20;
  std::vector<int> cons;
  for (int tries = 1;; tries++) {
    std::vector<int> fds;
    std::vector<long> seq0;
    {
      std::lock_guard<std::mutex> lk(q.m);
      for (auto& t : q.threads) {
        if (!t.producer) continue;
        fds.push_back(t.state == exited ? -1 : t.fd_stat);
        fds.push_back(t.state == exited ? -1 : t.fd_sys);
        seq0.push_back(t.wait_seq);
      }
    }
    std::vector<kstate> ks;
    for (size_t i = 0; i < fds.size(); i += 2)
      ks.push_back(fds[i] >= 0 ? read_kstate_fd(q, fds[i], fds[i + 1])
                               : kstate());
    std::lock_guard<std::mutex> lk(q.m);
    bool same = true;
    for (auto& t : q.threads)
      if (t.producer && t.wait_seq != seq0[t.index]) same = false;
    if (!same && tries < max_tries) continue;
    cons = live_consumers(q);
    record_at_close(q, ks, seq0);
    q.close_tries = tries;
    mark_stop(q);
    q.closed = true;
    if (who < 0)
      q.closer = "main";
    else
      q.closer = "C" + std::to_string(q.threads[who].index);
    break;
  }
  if (notifies_full(q.scheme)) q.not_full.notify_all();
  q.not_empty.notify_all();
  sample_consumers(q, cons);
}

void spin_us(int us) {
  auto end = clk::now() + std::chrono::microseconds(us);
  while (clk::now() < end) {
  }
}

struct config {
  scheme_t scheme;
  int n_prod, n_cons, items, work_us, hang_ms, close_after, run;
  std::vector<int> cpus;
  std::vector<int> awake;
  std::string awake_arg;
};

// Caller holds q.m. Prints the run line used by sum.py.
void print_run(queue& q, const config& c, const char* outcome,
               clk::time_point t0, const char* push_after_close) {
  long total = (long)c.n_prod * c.items;
  long once = 0, lost = 0, dup = 0;
  for (int n : q.taken) {
    if (n == 1) once++;
    if (n == 0) lost++;
    if (n > 1) dup++;
  }
  int prod_exited = 0, cons_exited = 0;
  clk::time_point last_exit = q.stop_time;
  const thread_info* last = nullptr;
  double cycle_us = 0;
  std::string cpu;
  for (auto& t : q.threads) {
    char one[48];
    if (t.cpu_end >= 0)
      snprintf(one, sizeof one, "%c%d:%d/%d", t.producer ? 'P' : 'C', t.index,
               t.cpu_start, t.cpu_end);
    else
      snprintf(one, sizeof one, "%c%d:%d/-", t.producer ? 'P' : 'C', t.index,
               t.cpu_start);
    if (!cpu.empty()) cpu += ",";
    cpu += one;
    if (t.state != exited) continue;
    (t.producer ? prod_exited : cons_exited)++;
    if (t.producer) continue;
    if (t.exit_time > last_exit) {
      last_exit = t.exit_time;
      last = &t;
    }
    if (t.got > 0) {
      double cy =
          std::chrono::duration<double, std::micro>(t.exit_time - t.first_pop)
              .count() /
          t.got;
      if (cy > cycle_us) cycle_us = cy;
    }
  }
  std::string pin;
  for (int i = 0; i < c.n_prod + c.n_cons; i++)
    pin += (i ? "," : "") + std::to_string(c.cpus[i]);
  bool finished = strcmp(outcome, "finished") == 0;
  auto us = [](clk::time_point a, clk::time_point b) {
    return (long)std::chrono::duration_cast<std::chrono::microseconds>(b - a)
        .count();
  };
  // "-" when the value does not exist for this run
  char stop_us[32] = "-", left_at_stop[32] = "-", push_to_stop_us[32] = "-",
       count_at_push[32] = "-", pops_to_stop[32] = "-", dropped[32] = "-",
       wait_at_close[32] = "-", asleep_at_close[32] = "-";
  // the consumer that exited last: items it took after the stop; from the
  // sample just after the stop to its exit: CPU time, time runnable but
  // waiting for its CPU, and the rest (asleep)
  char last_c[200] =
      "last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- "
      "last_sleep_us=- last_lock_us=-";
  if (finished && q.stopped)
    snprintf(stop_us, sizeof stop_us, "%ld", us(q.stop_time, last_exit));
  // valid only when the sample was read before the exit values
  if (finished && q.stopped && last && last->sampled &&
      last->sample_end < last->exit_read_time) {
    auto dus = [](clk::duration d) {
      return std::chrono::duration<double, std::micro>(d).count();
    };
    double wall = dus(last_exit - last->sample_time);
    double cpu_us = (last->cpu_ns_at_exit - last->cpu_ns_at_sample) / 1e3;
    double wait_us = (last->delay_ns_at_exit - last->delay_ns_at_sample) / 1e3;
    double lock_us = 0;
    for (auto& w : last->locks_after_stop) {
      auto from = std::max(w.first, last->sample_time);
      auto to = std::min(w.second, last_exit);
      if (to > from) lock_us += dus(to - from);
    }
    snprintf(last_c, sizeof last_c,
             "last=C%d last_items=%ld sample_us=%ld last_cpu_us=%.0f "
             "last_wait_cpu_us=%.0f last_sleep_us=%.0f last_lock_us=%.0f",
             last->index, last->got - last->got_at_stop,
             us(q.stop_time, last->sample_time), cpu_us, wait_us,
             wall - cpu_us - wait_us, lock_us);
  }
  if (q.stopped)
    snprintf(left_at_stop, sizeof left_at_stop, "%d", q.left_at_stop);
  if (q.stopped && q.pushed > 0 && q.stop_time >= q.last_push_time) {
    snprintf(push_to_stop_us, sizeof push_to_stop_us, "%ld",
             us(q.last_push_time, q.stop_time));
    snprintf(count_at_push, sizeof count_at_push, "%d", q.count_at_last_push);
    snprintf(pops_to_stop, sizeof pops_to_stop, "%ld",
             q.popped_at_stop - q.popped_at_last_push);
  }
  if (finished)
    snprintf(dropped, sizeof dropped, "%d", q.count - q.pills_queued);
  if (q.wait_not_full_at_close >= 0) {
    snprintf(wait_at_close, sizeof wait_at_close, "%d",
             q.wait_not_full_at_close);
    snprintf(asleep_at_close, sizeof asleep_at_close, "%d",
             q.asleep_not_full_at_close);
  }
  char cycle[32] = "-";
  if (cycle_us > 0) snprintf(cycle, sizeof cycle, "%.1f", cycle_us);
  double elapsed_ms =
      std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  printf("run variant=%s P=%d C=%d items=%d work_us=%d close_after=%d run=%d "
         "outcome=%s closer=%s close_tries=%s at_close=%s "
         "wait_not_full_at_close=%s "
         "asleep_not_full_at_close=%s "
         "count_at_last_push=%s last_push_to_stop_us=%s pops_to_stop=%s "
         "left_at_stop=%s taken_after_stop=%ld "
         "taken=%ld once=%ld lost=%ld dup=%ld never_pushed=%ld refused=%ld "
         "refused_in_wait=%ld refused_at_entry=%ld "
         "dropped=%s pills_left=%d stop_to_exit_us=%s push_after_close=%s "
         "exited=P%d+C%d %s cycle_us=%s pin=%s awake=%s cpu=%s "
         "elapsed_ms=%.0f",
         scheme_names[c.scheme], c.n_prod, c.n_cons, c.items, c.work_us,
         early(c.scheme) ? c.close_after : 0, c.run, outcome, q.closer.c_str(),
         q.close_tries ? std::to_string(q.close_tries).c_str() : "-",
         q.at_close.c_str(), wait_at_close, asleep_at_close, count_at_push,
         push_to_stop_us, pops_to_stop, left_at_stop, q.taken_after_stop,
         q.popped, once, lost, dup, total - q.pushed, q.refused,
         q.refused_in_wait, q.refused_at_entry, dropped, q.pills_queued,
         stop_us, push_after_close, prod_exited, cons_exited, last_c,
         cycle, pin.c_str(), c.awake_arg.c_str(),
         cpu.c_str(), elapsed_ms);
}

void watchdog(queue& q, const config& c, std::atomic<bool>& done,
              clk::time_point t0) {
  long last = -1;
  auto last_change = clk::now();
  while (!done.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    long now_p = q.progress.load(std::memory_order_relaxed);
    if (now_p != last) {
      last = now_p;
      last_change = clk::now();
      continue;
    }
    auto idle = clk::now() - last_change;
    if (idle < std::chrono::milliseconds(c.hang_ms)) continue;
    std::lock_guard<std::mutex> lk(q.m);
    if (q.progress.load() != last || done.load()) continue;
    int prod_exited = 0, cons_exited = 0;
    for (auto& t : q.threads)
      if (t.state == exited) (t.producer ? prod_exited : cons_exited)++;
    printf("hang variant=%s P=%d C=%d run=%d idle_ms>=%d count=%d/%d "
           "items_queued=%d pills_queued=%d closed=%d in_wait: "
           "not_full=P%d not_empty=C%d taken=%ld never_pushed=%ld "
           "pills_taken=%d exited=P%d+C%d main=%s,%s(%s) threads:",
           scheme_names[c.scheme], c.n_prod, c.n_cons, c.run, c.hang_ms,
           q.count, cap, q.count - q.pills_queued, q.pills_queued,
           q.closed ? 1 : 0, q.n_wait_not_full, q.n_wait_not_empty, q.popped,
           (long)c.n_prod * c.items - q.pushed, q.pills_taken, prod_exited,
           cons_exited, q.main_phase, state_names[q.main_state],
           proc_state(q, q.main_tid).c_str());
    for (auto& t : q.threads) {
      if (t.state == exited) {
        printf(" %c%d:exited", t.producer ? 'P' : 'C', t.index);
        continue;
      }
      std::string ks = proc_state(q, t.tid);
      if (t.producer)
        printf(" P%d:%s(%s,left=%ld)", t.index, state_names[t.state],
               ks.c_str(), t.left);
      else
        printf(" C%d:%s(%s,got=%ld)", t.index, state_names[t.state],
               ks.c_str(), t.got);
    }
    printf("\n");
    print_run(q, c, "hung", t0, "-");
    printf("\n");
    fflush(stdout);
    _exit(hang_code);
  }
}

int main(int argc, char** argv) {
  const char* usage =
      "usage: %s <none|close|abort|pill_main|pill_each|close_early|"
      "abort_early|close_no_full|abort_no_full> <P> <C> <items> <work_us> "
      "<hang_ms> <close_after> <cpus> <awake> <run>\n";
  if (argc != 11) {
    fprintf(stderr, usage, argv[0]);
    return 2;
  }
  config c;
  int s = -1;
  for (int i = 0; i < n_schemes; i++)
    if (strcmp(argv[1], scheme_names[i]) == 0) s = i;
  if (s < 0) {
    fprintf(stderr, usage, argv[0]);
    return 2;
  }
  c.scheme = (scheme_t)s;
  c.n_prod = atoi(argv[2]);
  c.n_cons = atoi(argv[3]);
  c.items = atoi(argv[4]);
  c.work_us = atoi(argv[5]);
  c.hang_ms = atoi(argv[6]);
  c.close_after = atoi(argv[7]);
  for (char* p = argv[8]; *p;) {
    c.cpus.push_back((int)strtol(p, &p, 10));
    if (*p == ',') p++;
  }
  c.awake_arg = argv[9];
  if (c.awake_arg != "-")
    for (char* p = argv[9]; *p;) {
      c.awake.push_back((int)strtol(p, &p, 10));
      if (*p == ',') p++;
    }
  c.run = atoi(argv[10]);
  if ((int)c.cpus.size() < c.n_prod + c.n_cons) {
    fprintf(stderr, "need one CPU per producer and consumer\n");
    return 2;
  }

  queue q;
  q.scheme = c.scheme;
  q.close_after = c.close_after;
  q.main_tid = (pid_t)syscall(SYS_gettid);
  q.taken.assign((size_t)c.n_prod * c.items, 0);
  for (int i = 0; i < c.n_prod + c.n_cons; i++) {
    thread_info t;
    t.producer = i < c.n_prod;
    t.index = t.producer ? i : i - c.n_prod;
    t.pin = c.cpus[i];
    if (t.producer) t.left = c.items;
    q.threads.push_back(t);
  }

  std::atomic<bool> spin_stop{false};
  std::vector<std::thread> spinners;
  for (int cpu : c.awake)
    spinners.emplace_back([cpu, &spin_stop] {
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(cpu, &set);
      sched_param sp{};
      if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0 ||
          pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp) != 0) {
        fprintf(stderr, "awake thread setup failed\n");
        _exit(2);
      }
      while (!spin_stop.load(std::memory_order_relaxed)) {
      }
    });

  auto t0 = clk::now();
  std::atomic<bool> done{false};
  std::thread dog(watchdog, std::ref(q), std::cref(c), std::ref(done), t0);

  auto start = [&q](int who) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(q.threads[who].pin, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
      fprintf(stderr, "pthread_setaffinity_np failed\n");
      _exit(2);
    }
    std::lock_guard<std::mutex> lk(q.m);
    q.threads[who].tid = (pid_t)syscall(SYS_gettid);
    q.threads[who].handle = pthread_self();
    if (q.threads[who].producer) {
      q.threads[who].fd_stat = open_task_file(q.threads[who].tid, "stat");
      q.threads[who].fd_sys = open_task_file(q.threads[who].tid, "syscall");
    }
    q.threads[who].cpu_start = sched_getcpu();
  };
  auto finish = [&q](int who) {
    int cpu = sched_getcpu();
    thread_info& t = q.threads[who];
    auto asked = clk::now();
    std::unique_lock<std::mutex> lk(q.m);
    t.state = exited;
    t.cpu_end = cpu;
    t.exit_read_time = clk::now();
    if (!t.producer) cpu_time(pthread_self(), t.cpu_ns_at_exit);
    t.exit_time = clk::now();
    if (q.stopped && !t.producer)
      t.locks_after_stop.emplace_back(asked, t.exit_time);
    q.progress.fetch_add(1, std::memory_order_relaxed);
    lk.unlock();
    if (!t.producer) run_delay(t.tid, t.delay_ns_at_exit);
  };

  std::vector<std::thread> prods, conss;
  for (int p = 0; p < c.n_prod; p++)
    prods.emplace_back([&, p] {
      start(p);
      for (int i = 0; i < c.items; i++)
        if (!push(q, p, p * c.items + i)) break;
      if (c.scheme == pill_each) push(q, p, pill);
      finish(p);
    });
  for (int k = 0; k < c.n_cons; k++)
    conss.emplace_back([&, k] {
      int who = c.n_prod + k;
      start(who);
      int v;
      bool closer = false;
      while (pop(q, who, v, closer) && v != pill) {
        spin_us(c.work_us);
        if (closer) {
          close_queue(q, who);
          closer = false;
        }
      }
      finish(who);
    });

  for (auto& t : prods) t.join();
  {
    std::lock_guard<std::mutex> lk(q.m);
    q.main_phase = "stop";
  }
  const char* push_after_close = "-";
  if (c.scheme == close_drain || c.scheme == abort_now) close_queue(q, -1);
  if (c.scheme != none && c.scheme != pill_main && c.scheme != pill_each)
    push_after_close = push(q, -1, 0) ? "accepted" : "refused";
  if (c.scheme == pill_main) {
    std::vector<int> cons;
    {
      std::lock_guard<std::mutex> lk(q.m);
      cons = live_consumers(q);
      mark_stop(q);
    }
    sample_consumers(q, cons);
    for (int k = 0; k < c.n_cons; k++) push(q, -1, pill);
  }
  {
    std::lock_guard<std::mutex> lk(q.m);
    q.main_phase = "join_consumers";
  }
  for (auto& t : conss) t.join();
  done = true;
  spin_stop = true;
  for (auto& t : spinners) t.join();
  for (auto& t : q.threads) {
    if (t.fd_stat >= 0) close(t.fd_stat);
    if (t.fd_sys >= 0) close(t.fd_sys);
  }
  dog.join();
  std::lock_guard<std::mutex> lk(q.m);
  print_run(q, c, "finished", t0, push_after_close);
  printf("\n");
  return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs close_pill 5 times for each stop scheme and each setting (4 producers
# + 2 consumers, 2 producers + 4 consumers), round-robin, with 200 us of
# consumer work per item; then a control that changes only the consumer work
# to 100 us, for close and abort; then a control that changes only the
# sibling CPUs: a SCHED_IDLE thread spins on each sibling of a pinned CPU, so
# each pinned core always has a busy hardware thread, for close and abort at
# 200 us. The early schemes close after the 1000th item taken. Producer and
# consumer threads are pinned one per physical P-core (CPUs 0,1,3,6,8,10);
# the siblings 5,2,4,7,9,11 run no lab thread except in the last control;
# main and the watchdog are not pinned. Every output line goes to runs.txt.
# The exit status of each run is appended to its run line as rc= (0 =
# finished, 3 = hang found by the watchdog). Each run holds the lab lock
# because the stop-to-exit times are timings.
# Usage: ./run.sh
lock=${LOCK:-/tmp/lab.lock}
items=5000
hang_ms=300
close_after=1000
cpus=0,1,3,6,8,10
siblings=5,2,4,7,9,11
out=runs.txt
: > "${out}"

one_run() {  # variant producers consumers work_us run awake
  local res rc
  res=$(flock "${lock}" ./close_pill "$1" "$2" "$3" "${items}" "$4" \
    "${hang_ms}" "${close_after}" "${cpus}" "${6:--}" "$5")
  rc=$?
  printf '%s rc=%d\n' "${res}" "${rc}" | tee -a "${out}"
}

used=""
for c in ${cpus//,/ }; do
  used="${used} /sys/devices/system/cpu/cpu${c}"
done
echo "ac_online=$(cat /sys/class/power_supply/AC/online)" \
  "no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)" \
  "cpus=$(nproc) pinned=${cpus}"
for c in ${cpus//,/ }; do
  printf 'cpu%s siblings=%s ' "${c}" \
    "$(cat "/sys/devices/system/cpu/cpu${c}/topology/thread_siblings_list")"
done
echo
echo "governor: $(for p in ${used}; do cat "${p}/cpufreq/scaling_governor"; done |
  sort | uniq -c | xargs)"
echo "epp: $(for p in ${used}; do
  cat "${p}/cpufreq/energy_performance_preference"; done | sort | uniq -c | xargs)"
echo "cpuidle exit latency us: $(for p in ${used}; do
  for st in "${p}"/cpuidle/state*; do
    printf '%s=%s ' "$(cat "${st}/name")" "$(cat "${st}/latency")"
  done
  echo
done | sort | uniq -c | xargs)"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
for run in 1 2 3 4 5; do
  for setting in "4 2" "2 4"; do
    read -r np nc <<< "${setting}"
    for v in none close abort pill_main pill_each close_early abort_early \
      close_no_full abort_no_full; do
      one_run "${v}" "${np}" "${nc}" 200 "${run}"
    done
  done
done
echo "control: consumer work 100 us instead of 200 us"
for run in 1 2 3 4 5; do
  for setting in "4 2" "2 4"; do
    read -r np nc <<< "${setting}"
    for v in close abort; do
      one_run "${v}" "${np}" "${nc}" 100 "${run}"
    done
  done
done
echo "control: SCHED_IDLE spinners on the siblings ${siblings}"
for run in 1 2 3 4 5; do
  for setting in "4 2" "2 4"; do
    read -r np nc <<< "${setting}"
    for v in close abort; do
      one_run "${v}" "${np}" "${nc}" 200 "${run}" "${siblings}"
    done
  done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the lines of close_pill from runs.txt. Prints, per stop scheme,
# setting, consumer work and awake control, the number of runs, the outcome
# counts and the median [min-max] over runs of the stop values (over the runs
# where the value exists); the producers' state at close() and the refused
# pushes; the state the watchdog saw in hung runs; the stop-to-exit model
# check with the last consumer's time after the stop; every run that misses
# the model; then checks that tie the counters together over all runs.
# Usage: python3 sum.py runs.txt
import re
import statistics
import sys

runs, hangs = {}, {}
for line in open(sys.argv[1]):
    if line.startswith("run "):
        kv = dict(f.split("=", 1) for f in line.split()[1:])
        name = kv["variant"] + ("+awake" if kv["awake"] != "-" else "")
        key = (name, "P=%s,C=%s" % (kv["P"], kv["C"]), kv["work_us"])
        runs.setdefault(key, []).append(kv)
    elif line.startswith("hang "):
        head, threads = line.split(" threads: ")
        kv = dict(f.split("=", 1) for f in head.split()[1:] if "=" in f)
        kv["threads"] = threads.split()
        key = (kv["variant"], "P=%s,C=%s" % (kv["P"], kv["C"]))
        hangs.setdefault(key, []).append(kv)


def med(vals, f="%g"):
    vals = [float(v) for v in vals if v != "-"]
    if not vals:
        return "-"
    return (f + " [" + f + "-" + f + "]") % (statistics.median(vals),
                                             min(vals), max(vals))


def outcome(r):
    if r["outcome"] == "hung" and r["rc"] == "3":
        return "hung"
    if r["outcome"] == "finished" and r["rc"] == "0":
        # fin_ok: every item that was pushed was taken
        if int(r["lost"]) == int(r["never_pushed"]):
            return "fin_ok"
        return "fin_drop"
    return "bad_rc"


order = ("none", "close", "abort", "pill_main", "pill_each", "close_early",
         "abort_early", "close_no_full", "abort_no_full", "close+awake",
         "abort+awake")
drain = ("close", "pill_main", "close_early", "close_no_full", "close+awake")
early = ("close_early", "abort_early", "close_no_full", "abort_no_full")
skey = lambda k: ("+" in k[0], -int(k[2]), order.index(k[0]),
                  k[1] != "P=4,C=2")
fmt = "%-13s %-7s %-4s %4s %4s %4s %4s %-14s %-8s %-8s %-8s %-15s %s"
print("items per producer %s, capacity 8; median [min-max] over runs" %
      next(iter(runs.values()))[0]["items"])
print(fmt % ("variant", "setting", "work", "runs", "fin", "fin", "hung",
             "last_push_to", "pops_to", "left_at", "dropped", "stop_to_exit",
             "max_dup"))
print(fmt % ("", "", "us", "", "ok", "drop", "", "stop_us", "stop", "stop",
             "", "us", ""))
for key in sorted(runs, key=skey):
    rs = runs[key]
    oc = [outcome(r) for r in rs]
    print(fmt % (key[0], key[1], key[2], len(rs), oc.count("fin_ok"),
                 oc.count("fin_drop"), oc.count("hung"),
                 med(r["last_push_to_stop_us"] for r in rs),
                 med(r["pops_to_stop"] for r in rs),
                 med(r["left_at_stop"] for r in rs),
                 med(r["dropped"] for r in rs),
                 med(r["stop_to_exit_us"] for r in rs),
                 max(int(r["dup"]) for r in rs)))
    if oc.count("bad_rc"):
        print("  %d runs whose outcome does not match rc" % oc.count("bad_rc"))

print("producers at close() and refused pushes (producers only), "
      "median [min-max] over runs")
fmt2 = "%-13s %-7s %-4s %-7s %-9s %-9s %-9s %-9s %-9s %-13s %s"
print(fmt2 % ("variant", "setting", "work", "closer", "wait_nf", "asleep_nf",
              "refused", "refused", "taken", "never_pushed", "exited"))
print(fmt2 % ("", "", "us", "", "at_close", "at_close", "in_wait", "at_entry",
              "after_stop", "", ""))
for key in sorted(runs, key=skey):
    rs = runs[key]
    if rs[0]["closer"] == "-":
        continue
    print(fmt2 % (key[0], key[1], key[2],
                  "/".join(sorted({re.sub(r"\d", "", r["closer"])
                                   for r in rs})),
                  med(r["wait_not_full_at_close"] for r in rs),
                  med(r["asleep_not_full_at_close"] for r in rs),
                  med(r["refused_in_wait"] for r in rs),
                  med(r["refused_at_entry"] for r in rs),
                  med(r["taken_after_stop"] for r in rs),
                  med(r["never_pushed"] for r in rs),
                  "/".join(sorted({r["exited"] for r in rs}))))

print("hung runs: state seen by the watchdog, median [min-max] over runs")
for key in sorted(hangs, key=lambda k: (order.index(k[0]), k[1] != "P=4,C=2")):
    hs = hangs[key]
    asleep_ok = 0
    for h in hs:
        waiting = [t for t in h["threads"] if ":wait_" in t]
        ok = all(re.search(r":wait_(not_\w+)\(S,futex=\1,", t) for t in waiting)
        asleep_ok += ok
    left = [re.search(r"left=(\d+)", t).group(1)
            for h in hs for t in h["threads"] if "left=" in t]
    print("%s %s: hangs=%d count=%s items_queued=%s closed=%s "
          "wait_not_full=%s wait_not_empty=%s exited=%s main=%s "
          "never_pushed=%s blocked_producer_left=%s "
          "waiters_asleep_on_own_condvar=%d/%d" %
          (key[0], key[1], len(hs), med(h["count"].split("/")[0] for h in hs),
           med(h["items_queued"] for h in hs),
           med(h["closed"] for h in hs),
           "/".join(sorted(set(h["not_full"] for h in hs))),
           "/".join(sorted(set(h["not_empty"] for h in hs))),
           "/".join(sorted(set(h["exited"] for h in hs))),
           "/".join(sorted(set(h["main"].split(",")[0] for h in hs))),
           med(h["never_pushed"] for h in hs), med(left), asleep_ok, len(hs)))


# Model of stop_to_exit: each consumer first ends the item in hand (at most
# work_us); with a drain the left_at_stop items are shared among C
# consumers, so the last one ends after ceil(left/C) more items.
def share(r):
    if r["_name"] in drain:
        return -(-int(r["left_at_stop"]) // int(r["C"]))
    return 0


def fits(r):
    lo = share(r) * int(r["work_us"])
    return lo <= int(r["stop_to_exit_us"]) <= lo + int(r["work_us"])


for key, rs in runs.items():
    for r in rs:
        r["_name"] = key[0]
print("stop to last exit: model = ceil(left_at_stop/C) items (0 for abort) "
      "+ the item in hand, at most work_us each; last = the consumer that "
      "exited last, from just after the stop (sample) to its exit; "
      "median [min-max]")
fmt3 = "%-13s %-7s %-4s %-7s %-19s %-12s %-14s %-12s %s"
print(fmt3 % ("variant", "setting", "work", "model", "cycle_us", "last_cpu",
              "last_sleep", "last_lock", "last_items"))
print(fmt3 % ("", "", "us", "fits", "(per item)", "us", "us", "us",
              "- share"))
for key in sorted(runs, key=skey):
    rs = [r for r in runs[key] if r["stop_to_exit_us"] != "-"]
    if not rs or key[0] in ("pill_each", "none"):
        continue
    print(fmt3 % (key[0], key[1], key[2],
                  "%d/%d" % (sum(fits(r) for r in rs), len(rs)),
                  med((r["cycle_us"] for r in rs), "%.1f"),
                  med(r["last_cpu_us"] for r in rs),
                  med(r["last_sleep_us"] for r in rs),
                  med(r["last_lock_us"] for r in rs),
                  med(int(r["last_items"]) - share(r) for r in rs
                      if r["last_items"] != "-")))
fin = [r for rs in runs.values() for r in rs if r["outcome"] == "finished"]
mod = [r for r in fin if r["stop_to_exit_us"] != "-" and
       r["_name"] not in ("pill_each", "none")]
print("model fits in %d/%d finished runs" % (sum(fits(r) for r in mod),
                                             len(mod)))
miss = [r for r in fin if r["stop_to_exit_us"] != "-" and
        r["_name"] not in ("pill_each", "none") and not fits(r)]
print("runs outside the model: excess = stop_to_exit_us - (share + 1) * "
      "work_us; rest = excess - last_sleep - (last_items - share) * work_us")


def rest(r):
    return (int(r["stop_to_exit_us"]) - (share(r) + 1) * int(r["work_us"]) -
            int(r["last_sleep_us"]) -
            (int(r["last_items"]) - share(r)) * int(r["work_us"]))


for r in sorted(miss, key=lambda r: (order.index(r["_name"]), r["P"] != "4",
                                     -int(r["work_us"]), r["run"])):
    excess = int(r["stop_to_exit_us"]) - (share(r) + 1) * int(r["work_us"])
    print("  %s P=%s,C=%s work=%s run=%s: left=%s stop_to_exit=%s excess=%d "
          "last_items=%s share=%d sample_us=%s last_cpu=%s last_wait_cpu=%s "
          "last_sleep=%s last_lock=%s rest=%s cycle_us=%s" %
          (r["_name"], r["P"], r["C"], r["work_us"], r["run"],
           r["left_at_stop"], r["stop_to_exit_us"], excess, r["last_items"],
           share(r), r["sample_us"], r["last_cpu_us"], r["last_wait_cpu_us"],
           r["last_sleep_us"], r["last_lock_us"],
           rest(r) if r["last"] != "-" else "-", r["cycle_us"]))
mb = [r for r in miss if r["last"] != "-"]
print("  %d runs outside the model, %d with the last consumer sampled; of "
      "these: last_lock >= last_sleep in %d/%d; rest: %s" %
      (len(miss), len(mb),
       sum(int(r["last_lock_us"]) >= int(r["last_sleep_us"]) for r in mb),
       len(mb), med(rest(r) for r in mb)))

print("checks over all runs:")
allr = [r for rs in runs.values() for r in rs]
st = [r for r in allr if r["pops_to_stop"] != "-"]
ok = sum(int(r["left_at_stop"]) ==
         int(r["count_at_last_push"]) - int(r["pops_to_stop"]) for r in st)
print("left_at_stop = count_at_last_push - pops_to_stop: %d/%d runs; "
      "count_at_last_push: %s" %
      (ok, len(st), " ".join("%s:%d" % (c, sum(r["count_at_last_push"] == c
                                               for r in st))
                             for c in sorted({r["count_at_last_push"]
                                              for r in st}))))
ok = sum(int(r["lost"]) == int(r["dropped"]) + int(r["never_pushed"])
         for r in fin)
print("finished: lost = dropped + never_pushed: %d/%d runs; "
      "dup=0 in %d/%d runs (all)" %
      (ok, len(fin), sum(r["dup"] == "0" for r in allr), len(allr)))
rs = [r for r in fin if r["_name"] in drain]
ok = sum(r["taken_after_stop"] == r["left_at_stop"] and
         r["lost"] == r["never_pushed"] for r in rs)
print("drain (%s): taken_after_stop = left_at_stop and lost = never_pushed: "
      "%d/%d runs" % (", ".join(drain), ok, len(rs)))
ab = ("abort", "abort_early", "abort+awake")
rs = [r for r in fin if r["_name"] in ab]
ok = sum(r["taken_after_stop"] == "0" and r["dropped"] == r["left_at_stop"]
         for r in rs)
print("%s: taken_after_stop=0 and dropped = left_at_stop: %d/%d runs, "
      "dropped>0 in %d/%d" % (", ".join(ab), ok, len(rs),
                              sum(int(r["dropped"]) > 0 for r in rs), len(rs)))
rs = [r for r in fin if r["push_after_close"] != "-"]
print("main's push after the stop: refused in %d/%d finished runs (%s)" %
      (sum(r["push_after_close"] == "refused" for r in rs), len(rs),
       ", ".join(sorted({r["_name"] for r in rs}, key=order.index))))
rs = [r for r in allr if r["closer"] == "main"]
print("close, abort (main closes): every producer had exited at close() in "
      "%d/%d runs" %
      (sum(r["at_close"].count("exited") == int(r["P"]) for r in rs),
       len(rs)))
rs = [r for r in fin if r["_name"] in early]
ok = sum(r["refused_in_wait"] == r["wait_not_full_at_close"] and
         int(r["refused_in_wait"]) + int(r["refused_at_entry"]) == int(r["P"])
         and r["exited"] == "P%s+C%s" % (r["P"], r["C"]) for r in rs)
print("early, finished: refused_in_wait = wait_not_full_at_close, "
      "refused_in_wait + refused_at_entry = P, all threads exited: %d/%d runs"
      % (ok, len(rs)))
rs = [r for r in allr if r["_name"] in early]
moved = sum(r["at_close"].count("/moved") for r in rs)
states = {}
for r in rs:
    for t in r["at_close"].split(","):
        st = t.split(":", 1)[1]
        states[st] = states.get(st, 0) + 1
print("early: producer states at close() over %d runs: %s; close_tries: %s" %
      (len(rs), " ".join("%s:%d" % kv for kv in sorted(states.items())),
       " ".join("%s:%d" % (n, sum(r["close_tries"] == n for r in rs))
                for n in sorted({r["close_tries"] for r in rs}, key=int))))
hung = {(h["variant"], h["P"], h["C"], h["run"]): h
        for hs in hangs.values() for h in hs}
hr = [r for r in allr if r["outcome"] == "hung"]
ok = sum(int(r["lost"]) == int(hung[(r["variant"], r["P"], r["C"],
                                     r["run"])]["items_queued"]) +
         int(r["never_pushed"]) for r in hr)
print("hung: lost = items_queued + never_pushed: %d/%d runs" % (ok, len(hr)))
rs = [r for r in hr if r["variant"] == "abort_no_full"]
ok = sum(hung[(r["variant"], r["P"], r["C"], r["run"])]["not_full"] ==
         "P" + r["wait_not_full_at_close"] for r in rs)
print("abort_no_full hung: producers in the not_full wait at the hang = "
      "at close(): %d/%d runs" % (ok, len(rs)))
n_thr = n_ok = 0
for r in allr:
    pins = r["pin"].split(",")
    for i, t in enumerate(r["cpu"].split(",")):
        n_thr += 1
        a, b = t.split(":")[1].split("/")
        n_ok += a == pins[i] and b in (pins[i], "-")
print("cpu: start and exit CPU = pinned CPU for %d/%d threads (%d runs)" %
      (n_ok, n_thr, len(allr)))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread close_pill.cpp -o close_pill
chmod +x run.sh
./run.sh
# -> ac_online=1 no_turbo=0 cpus=22 pinned=0,1,3,6,8,10
# -> cpu0 siblings=0,5 cpu1 siblings=1-2 cpu3 siblings=3-4 cpu6 siblings=6-7 cpu8 siblings=8-9 cpu10 siblings=10-11 
# -> governor: 6 powersave
# -> epp: 6 balance_performance
# -> cpuidle exit latency us: 6 POLL=0 C1E=1 C6=140 C10=310
# -> loadavg_before=5.33 4.53 3.73
# -> hang variant=none P=4 C=2 run=1 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=20000 never_pushed=0 pills_taken=0 exited=P4+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:exited P3:exited C0:wait_not_empty(S,futex=not_empty,got=10001) C1:wait_not_empty(S,futex=not_empty,got=9999)
# -> run variant=none P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P4+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/-,C1:10/- elapsed_ms=2362 rc=3
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=34 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=981 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=2 last_cpu_us=977 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=205.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2053 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=42 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=191 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=43 last_cpu_us=147 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=202.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2026 rc=0
# -> run variant=pill_main P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=115 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=907 push_after_close=- exited=P4+C2 last=C0 last_items=4 sample_us=0 last_cpu_us=902 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=2 cycle_us=204.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2056 rc=0
# -> hang variant=pill_each P=4 C=2 run=1 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=0 in_wait: not_full=P2 not_empty=C0 taken=19931 never_pushed=61 pills_taken=2 exited=P2+C2 main=join_producers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:wait_not_full(S,futex=not_full,left=49) P3:wait_not_full(S,futex=not_full,left=12) C0:exited C1:exited
# -> run variant=pill_each P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=150 taken=19931 once=19931 lost=69 dup=0 never_pushed=61 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=205.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=2367 rc=3
# -> run variant=close_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=168 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=909 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=4 last_cpu_us=827 last_wait_cpu_us=0 last_sleep_us=78 last_lock_us=79 cycle_us=205.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=abort_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C0 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=46 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=120 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=36 last_cpu_us=84 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=208.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=close_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=65 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=937 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=19 last_cpu_us=916 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=203.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> hang variant=abort_no_full P=4 C=2 run=1 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P4 not_empty=C0 taken=1001 never_pushed=18991 pills_taken=0 exited=P0+C2 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4740) P1:wait_not_full(S,futex=not_full,left=4753) P2:wait_not_full(S,futex=not_full,left=4749) P3:wait_not_full(S,futex=not_full,left=4749) C0:exited C1:exited
# -> run variant=abort_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=1 outcome=hung closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=90 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=201.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=415 rc=3
# -> hang variant=none P=2 C=4 run=1 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C4 taken=10000 never_pushed=0 pills_taken=0 exited=P2+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2503) C1:wait_not_empty(S,futex=not_empty,got=2496) C2:wait_not_empty(S,futex=not_empty,got=2499) C3:wait_not_empty(S,futex=not_empty,got=2502)
# -> run variant=none P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/-,C3:10/- elapsed_ms=817 rc=3
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=43 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=582 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=3 last_cpu_us=577 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=201.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=103 pops_to_stop=2 left_at_stop=6 taken_after_stop=0 taken=9994 once=9994 lost=6 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=6 pills_left=0 stop_to_exit_us=180 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=91 last_cpu_us=88 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=203.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=pill_main P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=27 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=633 push_after_close=- exited=P2+C4 last=C3 last_items=3 sample_us=68 last_cpu_us=563 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=204.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> hang variant=pill_each P=2 C=4 run=1 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=10000 never_pushed=0 pills_taken=2 exited=P2+C2 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2491) C1:wait_not_empty(S,futex=not_empty,got=2508) C2:exited C3:exited
# -> run variant=pill_each P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=45 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=206.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/8,C3:10/10 elapsed_ms=826 rc=3
# -> run variant=close_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=26 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1012 once=1012 lost=8988 dup=0 never_pushed=8988 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=642 push_after_close=refused exited=P2+C4 last=C1 last_items=2 sample_us=35 last_cpu_us=423 last_wait_cpu_us=0 last_sleep_us=183 last_lock_us=186 cycle_us=207.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=abort_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=161 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=220 push_after_close=refused exited=P2+C4 last=C0 last_items=0 sample_us=3 last_cpu_us=40 last_wait_cpu_us=0 last_sleep_us=177 last_lock_us=179 cycle_us=208.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=close_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=1 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=96 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=647 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=40 last_cpu_us=471 last_wait_cpu_us=0 last_sleep_us=135 last_lock_us=144 cycle_us=201.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> hang variant=abort_no_full P=2 C=4 run=1 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P2 not_empty=C0 taken=1003 never_pushed=8989 pills_taken=0 exited=P0+C4 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4463) P1:wait_not_full(S,futex=not_full,left=4526) C0:exited C1:exited C2:exited C3:exited
# -> run variant=abort_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=1 outcome=hung closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=51 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=225.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=364 rc=3
# -> hang variant=none P=4 C=2 run=2 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=20000 never_pushed=0 pills_taken=0 exited=P4+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:exited P3:exited C0:wait_not_empty(S,futex=not_empty,got=9999) C1:wait_not_empty(S,futex=not_empty,got=10001)
# -> run variant=none P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P4+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/-,C1:10/- elapsed_ms=2340 rc=3
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=168 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=852 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=74 last_cpu_us=777 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=203.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2035 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=42 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=157 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=4 last_cpu_us=151 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=1 cycle_us=203.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2037 rc=0
# -> run variant=pill_main P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=22 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=1000 push_after_close=- exited=P4+C2 last=C1 last_items=4 sample_us=56 last_cpu_us=943 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=205.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2057 rc=0
# -> hang variant=pill_each P=4 C=2 run=2 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=0 in_wait: not_full=P2 not_empty=C0 taken=19780 never_pushed=212 pills_taken=2 exited=P2+C2 main=join_producers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:wait_not_full(S,futex=not_full,left=117) P3:wait_not_full(S,futex=not_full,left=95) C0:exited C1:exited
# -> run variant=pill_each P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=121 taken=19780 once=19780 lost=220 dup=0 never_pushed=212 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=204.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=2348 rc=3
# -> run variant=close_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=207 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=942 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=13 last_cpu_us=809 last_wait_cpu_us=0 last_sleep_us=120 last_lock_us=126 cycle_us=211.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=abort_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=39 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1002 once=1002 lost=18998 dup=0 never_pushed=18990 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=161 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=13 last_cpu_us=144 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=2 cycle_us=205.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=close_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=195 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=838 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=2 last_cpu_us=834 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=1 cycle_us=203.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> hang variant=abort_no_full P=4 C=2 run=2 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P4 not_empty=C0 taken=1002 never_pushed=18990 pills_taken=0 exited=P0+C2 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4739) P1:wait_not_full(S,futex=not_full,left=4751) P2:wait_not_full(S,futex=not_full,left=4754) P3:wait_not_full(S,futex=not_full,left=4746) C0:exited C1:exited
# -> run variant=abort_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=2 outcome=hung closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=40 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1002 once=1002 lost=18998 dup=0 never_pushed=18990 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=203.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=416 rc=3
# -> hang variant=none P=2 C=4 run=2 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C4 taken=10000 never_pushed=0 pills_taken=0 exited=P2+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2502) C1:wait_not_empty(S,futex=not_empty,got=2497) C2:wait_not_empty(S,futex=not_empty,got=2501) C3:wait_not_empty(S,futex=not_empty,got=2500)
# -> run variant=none P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/-,C3:10/- elapsed_ms=817 rc=3
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=73 pops_to_stop=2 left_at_stop=6 taken_after_stop=6 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=550 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=103 last_cpu_us=445 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=205.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=115 pops_to_stop=2 left_at_stop=6 taken_after_stop=0 taken=9994 once=9994 lost=6 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=6 pills_left=0 stop_to_exit_us=158 push_after_close=refused exited=P2+C4 last=C2 last_items=0 sample_us=85 last_cpu_us=72 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=206.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=pill_main P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=25 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=594 push_after_close=- exited=P2+C4 last=C2 last_items=2 sample_us=52 last_cpu_us=541 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=208.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=524 rc=0
# -> hang variant=pill_each P=2 C=4 run=2 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=10000 never_pushed=0 pills_taken=2 exited=P2+C2 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:exited C1:wait_not_empty(S,futex=not_empty,got=2513) C2:exited C3:wait_not_empty(S,futex=not_empty,got=2516)
# -> run variant=pill_each P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=173 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=205.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/-,C2:8/8,C3:10/- elapsed_ms=827 rc=3
# -> run variant=close_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C2 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=33 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=614 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=46 last_cpu_us=426 last_wait_cpu_us=0 last_sleep_us=142 last_lock_us=148 cycle_us=202.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=abort_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C3 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=57 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=220 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=41 last_cpu_us=8 last_wait_cpu_us=0 last_sleep_us=171 last_lock_us=174 cycle_us=245.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=71 rc=0
# -> run variant=close_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=2 outcome=finished closer=C2 close_tries=3 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=12 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1014 once=1014 lost=8986 dup=0 never_pushed=8986 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=647 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=34 last_cpu_us=576 last_wait_cpu_us=25 last_sleep_us=13 last_lock_us=16 cycle_us=204.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> hang variant=abort_no_full P=2 C=4 run=2 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P2 not_empty=C0 taken=1003 never_pushed=8989 pills_taken=0 exited=P0+C4 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4488) P1:wait_not_full(S,futex=not_full,left=4501) C0:exited C1:exited C2:exited C3:exited
# -> run variant=abort_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=2 outcome=hung closer=C3 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=66 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=201.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=364 rc=3
# -> hang variant=none P=4 C=2 run=3 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=20000 never_pushed=0 pills_taken=0 exited=P4+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:exited P3:exited C0:wait_not_empty(S,futex=not_empty,got=10000) C1:wait_not_empty(S,futex=not_empty,got=10000)
# -> run variant=none P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P4+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/-,C1:10/- elapsed_ms=2342 rc=3
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=51 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=969 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=53 last_cpu_us=916 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=204.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2053 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=153 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=75 push_after_close=refused exited=P4+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=202.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2026 rc=0
# -> run variant=pill_main P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=24 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=999 push_after_close=- exited=P4+C2 last=C1 last_items=4 sample_us=57 last_cpu_us=941 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=204.9 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2055 rc=0
# -> hang variant=pill_each P=4 C=2 run=3 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=0 in_wait: not_full=P2 not_empty=C0 taken=19811 never_pushed=181 pills_taken=2 exited=P2+C2 main=join_producers,no_wait(S,futex=other) threads: P0:exited P1:wait_not_full(S,futex=not_full,left=106) P2:wait_not_full(S,futex=not_full,left=75) P3:exited C0:exited C1:exited
# -> run variant=pill_each P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=204 taken=19811 once=19811 lost=189 dup=0 never_pushed=181 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=202.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/-,P2:3/-,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2329 rc=3
# -> run variant=close_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=158 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=891 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=4 last_cpu_us=885 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=203.9 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=abort_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=18 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1002 once=1002 lost=18998 dup=0 never_pushed=18990 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=171 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=12 last_cpu_us=158 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=1 cycle_us=207.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=close_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C0 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=22 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1010 once=1010 lost=18990 dup=0 never_pushed=18990 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=979 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=20 last_cpu_us=959 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=202.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> hang variant=abort_no_full P=4 C=2 run=3 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P4 not_empty=C0 taken=1002 never_pushed=18990 pills_taken=0 exited=P0+C2 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4746) P1:wait_not_full(S,futex=not_full,left=4746) P2:wait_not_full(S,futex=not_full,left=4749) P3:wait_not_full(S,futex=not_full,left=4749) C0:exited C1:exited
# -> run variant=abort_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=3 outcome=hung closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=27 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1002 once=1002 lost=18998 dup=0 never_pushed=18990 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=204.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=416 rc=3
# -> hang variant=none P=2 C=4 run=3 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C4 taken=10000 never_pushed=0 pills_taken=0 exited=P2+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2499) C1:wait_not_empty(S,futex=not_empty,got=2498) C2:wait_not_empty(S,futex=not_empty,got=2501) C3:wait_not_empty(S,futex=not_empty,got=2502)
# -> run variant=none P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/-,C3:10/- elapsed_ms=827 rc=3
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=185 pops_to_stop=2 left_at_stop=6 taken_after_stop=6 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=445 push_after_close=refused exited=P2+C4 last=C2 last_items=2 sample_us=90 last_cpu_us=354 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=3 cycle_us=207.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=523 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=142 pops_to_stop=2 left_at_stop=5 taken_after_stop=0 taken=9995 once=9995 lost=5 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=5 pills_left=0 stop_to_exit_us=238 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=103 last_cpu_us=9 last_wait_cpu_us=0 last_sleep_us=126 last_lock_us=133 cycle_us=205.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=515 rc=0
# -> run variant=pill_main P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=7 last_push_to_stop_us=42 pops_to_stop=0 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=583 push_after_close=- exited=P2+C4 last=C0 last_items=2 sample_us=0 last_cpu_us=574 last_wait_cpu_us=0 last_sleep_us=9 last_lock_us=9 cycle_us=205.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=524 rc=0
# -> hang variant=pill_each P=2 C=4 run=3 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=10000 never_pushed=0 pills_taken=2 exited=P2+C2 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:exited C1:wait_not_empty(S,futex=not_empty,got=2502) C2:wait_not_empty(S,futex=not_empty,got=2502) C3:exited
# -> run variant=pill_each P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=29 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=204.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/-,C2:8/-,C3:10/10 elapsed_ms=816 rc=3
# -> run variant=close_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=284 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=1064 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=7 last_cpu_us=555 last_wait_cpu_us=0 last_sleep_us=502 last_lock_us=523 cycle_us=207.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=abort_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C3 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=115 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=107 push_after_close=refused exited=P2+C4 last=C0 last_items=0 sample_us=22 last_cpu_us=63 last_wait_cpu_us=0 last_sleep_us=21 last_lock_us=23 cycle_us=201.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=close_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=3 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=77 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=530 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=37 last_cpu_us=487 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=8 cycle_us=205.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> hang variant=abort_no_full P=2 C=4 run=3 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P2 not_empty=C0 taken=1004 never_pushed=8988 pills_taken=0 exited=P0+C4 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4488) P1:wait_not_full(S,futex=not_full,left=4500) C0:exited C1:exited C2:exited C3:exited
# -> run variant=abort_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=3 outcome=hung closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=33 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1004 once=1004 lost=8996 dup=0 never_pushed=8988 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=212.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=364 rc=3
# -> hang variant=none P=4 C=2 run=4 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=20000 never_pushed=0 pills_taken=0 exited=P4+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:exited P3:exited C0:wait_not_empty(S,futex=not_empty,got=10000) C1:wait_not_empty(S,futex=not_empty,got=10000)
# -> run variant=none P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P4+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/-,C1:10/- elapsed_ms=2341 rc=3
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=144 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=856 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=85 last_cpu_us=769 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=204.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2053 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=179 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=44 push_after_close=refused exited=P4+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=202.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2036 rc=0
# -> run variant=pill_main P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=27 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=994 push_after_close=- exited=P4+C2 last=C1 last_items=4 sample_us=69 last_cpu_us=924 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=202.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2036 rc=0
# -> hang variant=pill_each P=4 C=2 run=4 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=0 in_wait: not_full=P2 not_empty=C0 taken=19918 never_pushed=74 pills_taken=2 exited=P2+C2 main=join_producers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:wait_not_full(S,futex=not_full,left=59) P3:wait_not_full(S,futex=not_full,left=15) C0:exited C1:exited
# -> run variant=pill_each P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=49 taken=19918 once=19918 lost=82 dup=0 never_pushed=74 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=202.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=2335 rc=3
# -> run variant=close_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=67 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=934 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=17 last_cpu_us=915 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=201.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=abort_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=106 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=93 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=31 last_cpu_us=61 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=201.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=close_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=198 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=837 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=27 last_cpu_us=810 last_wait_cpu_us=0 last_sleep_us=0 last_lock_us=1 cycle_us=204.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> hang variant=abort_no_full P=4 C=2 run=4 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P4 not_empty=C0 taken=1001 never_pushed=18991 pills_taken=0 exited=P0+C2 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4760) P1:wait_not_full(S,futex=not_full,left=4736) P2:wait_not_full(S,futex=not_full,left=4756) P3:wait_not_full(S,futex=not_full,left=4739) C0:exited C1:exited
# -> run variant=abort_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=4 outcome=hung closer=C0 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=41 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=206.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=415 rc=3
# -> hang variant=none P=2 C=4 run=4 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C4 taken=10000 never_pushed=0 pills_taken=0 exited=P2+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2498) C1:wait_not_empty(S,futex=not_empty,got=2501) C2:wait_not_empty(S,futex=not_empty,got=2502) C3:wait_not_empty(S,futex=not_empty,got=2499)
# -> run variant=none P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/-,C3:10/- elapsed_ms=818 rc=3
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=67 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=571 push_after_close=refused exited=P2+C4 last=C2 last_items=2 sample_us=79 last_cpu_us=476 last_wait_cpu_us=0 last_sleep_us=17 last_lock_us=19 cycle_us=206.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=525 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=137 pops_to_stop=3 left_at_stop=5 taken_after_stop=0 taken=9995 once=9995 lost=5 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=5 pills_left=0 stop_to_exit_us=146 push_after_close=refused exited=P2+C4 last=C0 last_items=0 sample_us=5 last_cpu_us=137 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=2 cycle_us=202.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=pill_main P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=36 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=606 push_after_close=- exited=P2+C4 last=C1 last_items=2 sample_us=50 last_cpu_us=554 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=208.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=524 rc=0
# -> hang variant=pill_each P=2 C=4 run=4 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=10000 never_pushed=0 pills_taken=2 exited=P2+C2 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2503) C1:exited C2:wait_not_empty(S,futex=not_empty,got=2511) C3:exited
# -> run variant=pill_each P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=138 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=204.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/6,C2:8/-,C3:10/10 elapsed_ms=827 rc=3
# -> run variant=close_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C3 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=55 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=560 push_after_close=refused exited=P2+C4 last=C2 last_items=2 sample_us=43 last_cpu_us=516 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=1 cycle_us=208.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=abort_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C2 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=38 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1004 once=1004 lost=8996 dup=0 never_pushed=8988 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=162 push_after_close=refused exited=P2+C4 last=C0 last_items=0 sample_us=8 last_cpu_us=151 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=2 cycle_us=239.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=71 rc=0
# -> run variant=close_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=4 outcome=finished closer=C3 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=199 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=576 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=2 last_cpu_us=410 last_wait_cpu_us=0 last_sleep_us=163 last_lock_us=171 cycle_us=209.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> hang variant=abort_no_full P=2 C=4 run=4 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P2 not_empty=C0 taken=1004 never_pushed=8988 pills_taken=0 exited=P0+C4 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4484) P1:wait_not_full(S,futex=not_full,left=4504) C0:exited C1:exited C2:exited C3:exited
# -> run variant=abort_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=4 outcome=hung closer=C2 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=20 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1004 once=1004 lost=8996 dup=0 never_pushed=8988 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=210.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=363 rc=3
# -> hang variant=none P=4 C=2 run=5 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=20000 never_pushed=0 pills_taken=0 exited=P4+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:exited P3:exited C0:wait_not_empty(S,futex=not_empty,got=9999) C1:wait_not_empty(S,futex=not_empty,got=10001)
# -> run variant=none P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P4+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/-,C1:10/- elapsed_ms=2340 rc=3
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=52 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=966 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=50 last_cpu_us=915 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=204.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2043 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=48 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=151 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=51 last_cpu_us=99 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=203.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2037 rc=0
# -> run variant=pill_main P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=7 last_push_to_stop_us=30 pops_to_stop=0 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=972 push_after_close=- exited=P4+C2 last=C1 last_items=4 sample_us=52 last_cpu_us=919 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=202.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2037 rc=0
# -> hang variant=pill_each P=4 C=2 run=5 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=0 in_wait: not_full=P2 not_empty=C0 taken=19827 never_pushed=165 pills_taken=2 exited=P2+C2 main=join_producers,no_wait(S,futex=other) threads: P0:exited P1:exited P2:wait_not_full(S,futex=not_full,left=148) P3:wait_not_full(S,futex=not_full,left=17) C0:exited C1:exited
# -> run variant=pill_each P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=7 taken_after_stop=491 taken=19827 once=19827 lost=173 dup=0 never_pushed=165 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=203.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=2377 rc=3
# -> run variant=close_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C0 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=256 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1009 once=1009 lost=18991 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=919 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=38 last_cpu_us=862 last_wait_cpu_us=0 last_sleep_us=20 last_lock_us=27 cycle_us=201.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=abort_early P=4 C=2 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=191 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=76 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=27 last_cpu_us=10 last_wait_cpu_us=0 last_sleep_us=38 last_lock_us=42 cycle_us=205.7 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> run variant=close_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=44 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1010 once=1010 lost=18990 dup=0 never_pushed=18990 refused=5 refused_in_wait=4 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=957 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=2 last_cpu_us=953 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=201.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=111 rc=0
# -> hang variant=abort_no_full P=4 C=2 run=5 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P4 not_empty=C0 taken=1001 never_pushed=18991 pills_taken=0 exited=P0+C2 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4740) P1:wait_not_full(S,futex=not_full,left=4748) P2:wait_not_full(S,futex=not_full,left=4756) P3:wait_not_full(S,futex=not_full,left=4747) C0:exited C1:exited
# -> run variant=abort_no_full P=4 C=2 items=5000 work_us=200 close_after=1000 run=5 outcome=hung closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full,P2:wait_not_full/S/not_full,P3:wait_not_full/S/not_full wait_not_full_at_close=4 asleep_not_full_at_close=4 count_at_last_push=8 last_push_to_stop_us=154 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1001 once=1001 lost=18999 dup=0 never_pushed=18991 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=201.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,P2:3/-,P3:6/-,C0:8/8,C1:10/10 elapsed_ms=405 rc=3
# -> hang variant=none P=2 C=4 run=5 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C4 taken=10000 never_pushed=0 pills_taken=0 exited=P2+C0 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2500) C1:wait_not_empty(S,futex=not_empty,got=2500) C2:wait_not_empty(S,futex=not_empty,got=2500) C3:wait_not_empty(S,futex=not_empty,got=2500)
# -> run variant=none P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=- taken_after_stop=0 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C0 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=- pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/-,C2:8/-,C3:10/- elapsed_ms=815 rc=3
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=87 pops_to_stop=0 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=526 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=90 last_cpu_us=435 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=204.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=56 pops_to_stop=3 left_at_stop=5 taken_after_stop=0 taken=9995 once=9995 lost=5 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=5 pills_left=0 stop_to_exit_us=198 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=67 last_cpu_us=118 last_wait_cpu_us=0 last_sleep_us=13 last_lock_us=15 cycle_us=202.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=pill_main P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=8 last_push_to_stop_us=165 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=602 push_after_close=- exited=P2+C4 last=C3 last_items=2 sample_us=106 last_cpu_us=428 last_wait_cpu_us=0 last_sleep_us=67 last_lock_us=75 cycle_us=210.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=524 rc=0
# -> hang variant=pill_each P=2 C=4 run=5 idle_ms>=300 count=0/8 items_queued=0 pills_queued=0 closed=0 in_wait: not_full=P0 not_empty=C2 taken=10000 never_pushed=0 pills_taken=2 exited=P2+C2 main=join_consumers,no_wait(S,futex=other) threads: P0:exited P1:exited C0:wait_not_empty(S,futex=not_empty,got=2527) C1:exited C2:wait_not_empty(S,futex=not_empty,got=2528) C3:exited
# -> run variant=pill_each P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=hung closer=- close_tries=- at_close=- wait_not_full_at_close=- asleep_not_full_at_close=- count_at_last_push=- last_push_to_stop_us=- pops_to_stop=- left_at_stop=8 taken_after_stop=330 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P2+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=203.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/-,C1:6/6,C2:8/-,C3:10/10 elapsed_ms=817 rc=3
# -> run variant=close_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C1 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=15 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1012 once=1012 lost=8988 dup=0 never_pushed=8988 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=584 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=9 last_cpu_us=572 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=2 cycle_us=206.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=abort_early P=2 C=4 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C1 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=72 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1003 once=1003 lost=8997 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=124 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=42 last_cpu_us=80 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=208.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> run variant=close_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=5 outcome=finished closer=C2 close_tries=1 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=61 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=1011 once=1011 lost=8989 dup=0 never_pushed=8989 refused=3 refused_in_wait=2 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=562 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=37 last_cpu_us=523 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=3 cycle_us=205.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=61 rc=0
# -> hang variant=abort_no_full P=2 C=4 run=5 idle_ms>=300 count=8/8 items_queued=8 pills_queued=0 closed=1 in_wait: not_full=P2 not_empty=C0 taken=1004 never_pushed=8988 pills_taken=0 exited=P0+C4 main=join_producers,no_wait(S,futex=other) threads: P0:wait_not_full(S,futex=not_full,left=4477) P1:wait_not_full(S,futex=not_full,left=4511) C0:exited C1:exited C2:exited C3:exited
# -> run variant=abort_no_full P=2 C=4 items=5000 work_us=200 close_after=1000 run=5 outcome=hung closer=C2 close_tries=2 at_close=P0:wait_not_full/S/not_full,P1:wait_not_full/S/not_full wait_not_full_at_close=2 asleep_not_full_at_close=2 count_at_last_push=8 last_push_to_stop_us=29 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=1004 once=1004 lost=8996 dup=0 never_pushed=8988 refused=0 refused_in_wait=0 refused_at_entry=0 dropped=- pills_left=0 stop_to_exit_us=- push_after_close=- exited=P0+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=206.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/-,P1:1/-,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=364 rc=3
# -> control: consumer work 100 us instead of 200 us
# -> run variant=close P=4 C=2 items=5000 work_us=100 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=143 pops_to_stop=2 left_at_stop=6 taken_after_stop=6 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=372 push_after_close=refused exited=P4+C2 last=C0 last_items=3 sample_us=4 last_cpu_us=364 last_wait_cpu_us=0 last_sleep_us=4 last_lock_us=2 cycle_us=103.8 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1048 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=100 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=48 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=72 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=4 last_cpu_us=65 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=1 cycle_us=101.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1019 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=100 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=156 pops_to_stop=4 left_at_stop=3 taken_after_stop=3 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=161 push_after_close=refused exited=P2+C4 last=C0 last_items=1 sample_us=6 last_cpu_us=152 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=2 cycle_us=105.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=100 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=41 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=9992 once=9992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=59 push_after_close=refused exited=P2+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=102.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=100 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=135 pops_to_stop=2 left_at_stop=6 taken_after_stop=6 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=383 push_after_close=refused exited=P4+C2 last=C0 last_items=3 sample_us=5 last_cpu_us=374 last_wait_cpu_us=0 last_sleep_us=4 last_lock_us=1 cycle_us=102.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1028 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=100 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=53 pops_to_stop=0 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=67 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=3 last_cpu_us=59 last_wait_cpu_us=0 last_sleep_us=6 last_lock_us=6 cycle_us=103.5 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1038 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=100 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=43 pops_to_stop=1 left_at_stop=6 taken_after_stop=6 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=354 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=68 last_cpu_us=11 last_wait_cpu_us=0 last_sleep_us=274 last_lock_us=281 cycle_us=102.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=100 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=184 pops_to_stop=5 left_at_stop=3 taken_after_stop=0 taken=9997 once=9997 lost=3 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=3 pills_left=0 stop_to_exit_us=54 push_after_close=refused exited=P2+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=104.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=100 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=152 pops_to_stop=3 left_at_stop=5 taken_after_stop=5 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=344 push_after_close=refused exited=P4+C2 last=C1 last_items=3 sample_us=78 last_cpu_us=264 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=101.9 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1026 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=100 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=51 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=66 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=4 last_cpu_us=60 last_wait_cpu_us=0 last_sleep_us=3 last_lock_us=1 cycle_us=103.6 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1038 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=100 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=36 pops_to_stop=1 left_at_stop=6 taken_after_stop=6 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=282 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=59 last_cpu_us=222 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=102.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=100 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=173 pops_to_stop=6 left_at_stop=2 taken_after_stop=0 taken=9998 once=9998 lost=2 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=2 pills_left=0 stop_to_exit_us=84 push_after_close=refused exited=P2+C4 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=102.0 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=100 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=171 pops_to_stop=3 left_at_stop=5 taken_after_stop=5 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=330 push_after_close=refused exited=P4+C2 last=C1 last_items=3 sample_us=81 last_cpu_us=248 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=103.3 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1038 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=100 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=48 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=51 push_after_close=refused exited=P4+C2 last=- last_items=- sample_us=- last_cpu_us=- last_wait_cpu_us=- last_sleep_us=- last_lock_us=- cycle_us=102.2 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1029 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=100 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=41 pops_to_stop=0 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=274 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=3 last_cpu_us=268 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=102.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=100 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=46 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=9993 once=9993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=112 push_after_close=refused exited=P2+C4 last=C0 last_items=0 sample_us=3 last_cpu_us=77 last_wait_cpu_us=0 last_sleep_us=32 last_lock_us=33 cycle_us=106.9 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=272 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=100 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=45 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=455 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=2 last_cpu_us=451 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=102.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1028 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=100 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=47 pops_to_stop=0 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=70 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=3 last_cpu_us=60 last_wait_cpu_us=0 last_sleep_us=6 last_lock_us=8 cycle_us=103.1 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=1038 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=100 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=146 pops_to_stop=4 left_at_stop=4 taken_after_stop=4 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=173 push_after_close=refused exited=P2+C4 last=C1 last_items=1 sample_us=60 last_cpu_us=111 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=102.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=100 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=55 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=9992 once=9992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=87 push_after_close=refused exited=P2+C4 last=C1 last_items=0 sample_us=50 last_cpu_us=26 last_wait_cpu_us=0 last_sleep_us=11 last_lock_us=14 cycle_us=102.4 pin=0,1,3,6,8,10 awake=- cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=262 rc=0
# -> control: SCHED_IDLE spinners on the siblings 5,2,4,7,9,11
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=46 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=981 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=5 last_cpu_us=970 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=5 cycle_us=201.6 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2025 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=72 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=162 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=8 last_cpu_us=150 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=2 cycle_us=201.3 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=72 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=674 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=108 last_cpu_us=451 last_wait_cpu_us=0 last_sleep_us=115 last_lock_us=119 cycle_us=201.9 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=1 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=139 pops_to_stop=2 left_at_stop=6 taken_after_stop=0 taken=9994 once=9994 lost=6 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=6 pills_left=0 stop_to_exit_us=169 push_after_close=refused exited=P2+C4 last=C2 last_items=0 sample_us=84 last_cpu_us=76 last_wait_cpu_us=0 last_sleep_us=9 last_lock_us=8 cycle_us=201.4 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=506 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=121 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=908 push_after_close=refused exited=P4+C2 last=C0 last_items=4 sample_us=6 last_cpu_us=898 last_wait_cpu_us=0 last_sleep_us=4 last_lock_us=2 cycle_us=201.2 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2017 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=128 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=164 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=7 last_cpu_us=151 last_wait_cpu_us=0 last_sleep_us=6 last_lock_us=2 cycle_us=201.2 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=184 pops_to_stop=3 left_at_stop=5 taken_after_stop=5 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=426 push_after_close=refused exited=P2+C4 last=C3 last_items=2 sample_us=104 last_cpu_us=312 last_wait_cpu_us=0 last_sleep_us=10 last_lock_us=13 cycle_us=201.7 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=2 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=153 pops_to_stop=2 left_at_stop=5 taken_after_stop=0 taken=9995 once=9995 lost=5 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=5 pills_left=0 stop_to_exit_us=164 push_after_close=refused exited=P2+C4 last=C1 last_items=0 sample_us=73 last_cpu_us=6 last_wait_cpu_us=0 last_sleep_us=85 last_lock_us=89 cycle_us=201.9 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=124 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=878 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=68 last_cpu_us=808 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=201.2 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=53 pops_to_stop=1 left_at_stop=7 taken_after_stop=0 taken=19993 once=19993 lost=7 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=7 pills_left=0 stop_to_exit_us=182 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=6 last_cpu_us=159 last_wait_cpu_us=0 last_sleep_us=18 last_lock_us=8 cycle_us=201.5 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2015 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=138 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=506 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=5 last_cpu_us=491 last_wait_cpu_us=0 last_sleep_us=10 last_lock_us=11 cycle_us=202.0 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=506 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=3 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=60 pops_to_stop=1 left_at_stop=6 taken_after_stop=0 taken=9994 once=9994 lost=6 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=6 pills_left=0 stop_to_exit_us=212 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=116 last_cpu_us=83 last_wait_cpu_us=0 last_sleep_us=14 last_lock_us=17 cycle_us=201.6 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=504 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=141 pops_to_stop=0 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=859 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=75 last_cpu_us=782 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=2 cycle_us=201.3 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=63 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=139 push_after_close=refused exited=P4+C2 last=C1 last_items=0 sample_us=76 last_cpu_us=61 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=3 cycle_us=201.2 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=7 last_push_to_stop_us=161 pops_to_stop=2 left_at_stop=5 taken_after_stop=5 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=443 push_after_close=refused exited=P2+C4 last=C0 last_items=2 sample_us=5 last_cpu_us=433 last_wait_cpu_us=0 last_sleep_us=4 last_lock_us=2 cycle_us=201.4 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=4 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=132 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=9992 once=9992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=133 push_after_close=refused exited=P2+C4 last=C3 last_items=0 sample_us=98 last_cpu_us=34 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=201.8 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=507 rc=0
# -> run variant=close P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=171 pops_to_stop=1 left_at_stop=7 taken_after_stop=7 taken=20000 once=20000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=829 push_after_close=refused exited=P4+C2 last=C1 last_items=4 sample_us=59 last_cpu_us=768 last_wait_cpu_us=0 last_sleep_us=1 last_lock_us=2 cycle_us=201.5 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2016 rc=0
# -> run variant=abort P=4 C=2 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited,P2:exited,P3:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=52 pops_to_stop=0 left_at_stop=8 taken_after_stop=0 taken=19992 once=19992 lost=8 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=8 pills_left=0 stop_to_exit_us=171 push_after_close=refused exited=P4+C2 last=C0 last_items=0 sample_us=6 last_cpu_us=160 last_wait_cpu_us=0 last_sleep_us=5 last_lock_us=2 cycle_us=201.2 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,P2:3/3,P3:6/6,C0:8/8,C1:10/10 elapsed_ms=2017 rc=0
# -> run variant=close P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=164 pops_to_stop=0 left_at_stop=8 taken_after_stop=8 taken=10000 once=10000 lost=0 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=0 pills_left=0 stop_to_exit_us=500 push_after_close=refused exited=P2+C4 last=C2 last_items=2 sample_us=71 last_cpu_us=427 last_wait_cpu_us=0 last_sleep_us=2 last_lock_us=6 cycle_us=201.8 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> run variant=abort P=2 C=4 items=5000 work_us=200 close_after=0 run=5 outcome=finished closer=main close_tries=1 at_close=P0:exited,P1:exited wait_not_full_at_close=0 asleep_not_full_at_close=0 count_at_last_push=8 last_push_to_stop_us=116 pops_to_stop=3 left_at_stop=5 taken_after_stop=0 taken=9995 once=9995 lost=5 dup=0 never_pushed=0 refused=1 refused_in_wait=0 refused_at_entry=0 dropped=5 pills_left=0 stop_to_exit_us=246 push_after_close=refused exited=P2+C4 last=C2 last_items=0 sample_us=70 last_cpu_us=36 last_wait_cpu_us=0 last_sleep_us=140 last_lock_us=143 cycle_us=201.6 pin=0,1,3,6,8,10 awake=5,2,4,7,9,11 cpu=P0:0/0,P1:1/1,C0:3/3,C1:6/6,C2:8/8,C3:10/10 elapsed_ms=514 rc=0
# -> loadavg_after=6.54 4.99 3.98
python3 -I sum.py runs.txt
# -> items per producer 5000, capacity 8; median [min-max] over runs
# -> variant       setting work runs  fin  fin hung last_push_to   pops_to  left_at  dropped  stop_to_exit    max_dup
# ->                       us          ok drop      stop_us        stop     stop              us              
# -> none          P=4,C=2 200     5    0    0    5 -              -        -        -        -               0
# -> none          P=2,C=4 200     5    0    0    5 -              -        -        -        -               0
# -> close         P=4,C=2 200     5    5    0    0 52 [34-168]    0 [0-1]  8 [7-8]  0 [0-0]  966 [852-981]   0
# -> close         P=2,C=4 200     5    5    0    0 73 [43-185]    0 [0-2]  7 [6-8]  0 [0-0]  550 [445-582]   0
# -> abort         P=4,C=2 200     5    0    5    0 48 [42-179]    0 [0-1]  8 [7-8]  8 [7-8]  151 [44-191]    0
# -> abort         P=2,C=4 200     5    0    5    0 115 [56-142]   2 [2-3]  5 [5-6]  5 [5-6]  180 [146-238]   0
# -> pill_main     P=4,C=2 200     5    5    0    0 27 [22-115]    0 [0-0]  8 [7-8]  0 [0-0]  994 [907-1000]  0
# -> pill_main     P=2,C=4 200     5    5    0    0 36 [25-165]    0 [0-1]  7 [7-8]  0 [0-0]  602 [583-633]   0
# -> pill_each     P=4,C=2 200     5    0    0    5 -              -        8 [7-8]  -        -               0
# -> pill_each     P=2,C=4 200     5    0    0    5 -              -        8 [8-8]  -        -               0
# -> close_early   P=4,C=2 200     5    5    0    0 168 [67-256]   0 [0-0]  8 [8-8]  0 [0-0]  919 [891-942]   0
# -> close_early   P=2,C=4 200     5    5    0    0 33 [15-284]    0 [0-0]  8 [8-8]  0 [0-0]  614 [560-1064]  0
# -> abort_early   P=4,C=2 200     5    0    5    0 46 [18-191]    0 [0-0]  8 [8-8]  8 [8-8]  120 [76-171]    0
# -> abort_early   P=2,C=4 200     5    0    5    0 72 [38-161]    0 [0-0]  8 [8-8]  8 [8-8]  162 [107-220]   0
# -> close_no_full P=4,C=2 200     5    5    0    0 65 [22-198]    0 [0-0]  8 [8-8]  0 [0-0]  937 [837-979]   0
# -> close_no_full P=2,C=4 200     5    5    0    0 77 [12-199]    0 [0-0]  8 [8-8]  0 [0-0]  576 [530-647]   0
# -> abort_no_full P=4,C=2 200     5    0    0    5 41 [27-154]    0 [0-0]  8 [8-8]  -        -               0
# -> abort_no_full P=2,C=4 200     5    0    0    5 33 [20-66]     0 [0-0]  8 [8-8]  -        -               0
# -> close         P=4,C=2 100     5    5    0    0 143 [45-171]   2 [1-3]  6 [5-7]  0 [0-0]  372 [330-455]   0
# -> close         P=2,C=4 100     5    5    0    0 43 [36-156]    1 [0-4]  6 [3-7]  0 [0-0]  274 [161-354]   0
# -> abort         P=4,C=2 100     5    0    5    0 48 [47-53]     0 [0-0]  8 [7-8]  8 [7-8]  67 [51-72]      0
# -> abort         P=2,C=4 100     5    0    5    0 55 [41-184]    1 [0-6]  7 [2-8]  7 [2-8]  84 [54-112]     0
# -> close+awake   P=4,C=2 200     5    5    0    0 124 [46-171]   0 [0-1]  7 [7-8]  0 [0-0]  878 [829-981]   0
# -> close+awake   P=2,C=4 200     5    5    0    0 161 [72-184]   1 [0-3]  7 [5-8]  0 [0-0]  500 [426-674]   0
# -> abort+awake   P=4,C=2 200     5    0    5    0 63 [52-128]    1 [0-1]  7 [7-8]  7 [7-8]  164 [139-182]   0
# -> abort+awake   P=2,C=4 200     5    0    5    0 132 [60-153]   2 [0-3]  6 [5-8]  6 [5-8]  169 [133-246]   0
# -> producers at close() and refused pushes (producers only), median [min-max] over runs
# -> variant       setting work closer  wait_nf   asleep_nf refused   refused   taken     never_pushed  exited
# ->                       us           at_close  at_close  in_wait   at_entry  after_stop               
# -> close         P=4,C=2 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   8 [7-8]   0 [0-0]       P4+C2
# -> close         P=2,C=4 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   7 [6-8]   0 [0-0]       P2+C4
# -> abort         P=4,C=2 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P4+C2
# -> abort         P=2,C=4 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P2+C4
# -> close_early   P=4,C=2 200  C       4 [4-4]   4 [4-4]   4 [4-4]   0 [0-0]   8 [8-8]   18991 [18991-18991] P4+C2
# -> close_early   P=2,C=4 200  C       2 [2-2]   2 [2-2]   2 [2-2]   0 [0-0]   8 [8-8]   8989 [8988-8989] P2+C4
# -> abort_early   P=4,C=2 200  C       4 [4-4]   4 [4-4]   4 [4-4]   0 [0-0]   0 [0-0]   18991 [18990-18991] P4+C2
# -> abort_early   P=2,C=4 200  C       2 [2-2]   2 [2-2]   2 [2-2]   0 [0-0]   0 [0-0]   8989 [8988-8989] P2+C4
# -> close_no_full P=4,C=2 200  C       4 [4-4]   4 [4-4]   4 [4-4]   0 [0-0]   8 [8-8]   18991 [18990-18991] P4+C2
# -> close_no_full P=2,C=4 200  C       2 [2-2]   2 [2-2]   2 [2-2]   0 [0-0]   8 [8-8]   8989 [8986-8989] P2+C4
# -> abort_no_full P=4,C=2 200  C       4 [4-4]   4 [4-4]   0 [0-0]   0 [0-0]   0 [0-0]   18991 [18990-18991] P0+C2
# -> abort_no_full P=2,C=4 200  C       2 [2-2]   2 [2-2]   0 [0-0]   0 [0-0]   0 [0-0]   8988 [8988-8989] P0+C4
# -> close         P=4,C=2 100  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   6 [5-7]   0 [0-0]       P4+C2
# -> close         P=2,C=4 100  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   6 [3-7]   0 [0-0]       P2+C4
# -> abort         P=4,C=2 100  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P4+C2
# -> abort         P=2,C=4 100  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P2+C4
# -> close+awake   P=4,C=2 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   7 [7-8]   0 [0-0]       P4+C2
# -> close+awake   P=2,C=4 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   7 [5-8]   0 [0-0]       P2+C4
# -> abort+awake   P=4,C=2 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P4+C2
# -> abort+awake   P=2,C=4 200  main    0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]   0 [0-0]       P2+C4
# -> hung runs: state seen by the watchdog, median [min-max] over runs
# -> none P=4,C=2: hangs=5 count=0 [0-0] items_queued=0 [0-0] closed=0 [0-0] wait_not_full=P0 wait_not_empty=C2 exited=P4+C0 main=join_consumers never_pushed=0 [0-0] blocked_producer_left=- waiters_asleep_on_own_condvar=5/5
# -> none P=2,C=4: hangs=5 count=0 [0-0] items_queued=0 [0-0] closed=0 [0-0] wait_not_full=P0 wait_not_empty=C4 exited=P2+C0 main=join_consumers never_pushed=0 [0-0] blocked_producer_left=- waiters_asleep_on_own_condvar=5/5
# -> pill_each P=4,C=2: hangs=5 count=8 [8-8] items_queued=8 [8-8] closed=0 [0-0] wait_not_full=P2 wait_not_empty=C0 exited=P2+C2 main=join_producers never_pushed=165 [61-212] blocked_producer_left=67 [12-148] waiters_asleep_on_own_condvar=5/5
# -> pill_each P=2,C=4: hangs=5 count=0 [0-0] items_queued=0 [0-0] closed=0 [0-0] wait_not_full=P0 wait_not_empty=C2 exited=P2+C2 main=join_consumers never_pushed=0 [0-0] blocked_producer_left=- waiters_asleep_on_own_condvar=5/5
# -> abort_no_full P=4,C=2: hangs=5 count=8 [8-8] items_queued=8 [8-8] closed=1 [1-1] wait_not_full=P4 wait_not_empty=C0 exited=P0+C2 main=join_producers never_pushed=18991 [18990-18991] blocked_producer_left=4748.5 [4736-4760] waiters_asleep_on_own_condvar=5/5
# -> abort_no_full P=2,C=4: hangs=5 count=8 [8-8] items_queued=8 [8-8] closed=1 [1-1] wait_not_full=P2 wait_not_empty=C0 exited=P0+C4 main=join_producers never_pushed=8988 [8988-8989] blocked_producer_left=4494 [4463-4526] waiters_asleep_on_own_condvar=5/5
# -> stop to last exit: model = ceil(left_at_stop/C) items (0 for abort) + the item in hand, at most work_us each; last = the consumer that exited last, from just after the stop (sample) to its exit; median [min-max]
# -> variant       setting work model   cycle_us            last_cpu     last_sleep     last_lock    last_items
# ->                       us   fits    (per item)          us           us             us           - share
# -> close         P=4,C=2 200  5/5     204.5 [203.2-205.0] 915 [769-977] 1 [1-2]        2 [1-2]      0 [0-0]
# -> close         P=2,C=4 200  5/5     205.1 [201.7-207.6] 445 [354-577] 1 [1-17]       2 [2-19]     0 [0-0]
# -> abort         P=4,C=2 200  5/5     202.7 [202.2-203.6] 147 [99-151] 1 [1-2]        1 [1-2]      0 [0-0]
# -> abort         P=2,C=4 200  4/5     203.4 [202.0-206.0] 88 [9-137]   5 [1-126]      2 [1-133]    0 [0-0]
# -> pill_main     P=4,C=2 200  5/5     204.8 [202.8-205.1] 924 [902-943] 1 [1-5]        2 [2-2]      0 [0-0]
# -> pill_main     P=2,C=4 200  2/5     208.2 [204.8-210.1] 554 [428-574] 1 [1-67]       2 [1-75]     0 [0-1]
# -> close_early   P=4,C=2 200  5/5     203.9 [201.3-211.8] 862 [809-915] 20 [2-120]     27 [2-126]   0 [0-0]
# -> close_early   P=2,C=4 200  2/5     207.1 [202.1-208.3] 516 [423-572] 142 [1-502]    148 [1-523]  0 [0-0]
# -> abort_early   P=4,C=2 200  5/5     205.7 [201.2-208.7] 84 [10-158]  2 [1-38]       2 [1-42]     0 [0-0]
# -> abort_early   P=2,C=4 200  3/5     208.0 [201.6-245.4] 63 [8-151]   21 [1-177]     23 [2-179]   0 [0-0]
# -> close_no_full P=4,C=2 200  5/5     203.3 [201.2-204.1] 916 [810-959] 1 [0-2]        1 [1-2]      0 [0-0]
# -> close_no_full P=2,C=4 200  3/5     205.7 [201.7-209.0] 487 [410-576] 13 [2-163]     16 [3-171]   0 [0-0]
# -> close         P=4,C=2 100  5/5     102.4 [101.9-103.8] 364 [248-451] 2 [1-4]        2 [1-2]      0 [0-0]
# -> close         P=2,C=4 100  4/5     102.4 [102.2-105.0] 152 [11-268] 2 [1-274]      2 [2-281]    0 [-2-0]
# -> abort         P=4,C=2 100  5/5     103.1 [101.5-103.6] 60 [59-65]   4.5 [3-6]      3.5 [1-8]    0 [0-0]
# -> abort         P=2,C=4 100  4/5     102.4 [102.0-106.9] 51.5 [26-77] 21.5 [11-32]   23.5 [14-33] 0 [0-0]
# -> close+awake   P=4,C=2 200  5/5     201.3 [201.2-201.6] 808 [768-970] 2 [1-5]        2 [2-5]      0 [0-0]
# -> close+awake   P=2,C=4 200  4/5     201.8 [201.4-202.0] 433 [312-491] 10 [2-115]     11 [2-119]   0 [0-0]
# -> abort+awake   P=4,C=2 200  5/5     201.2 [201.2-201.5] 151 [61-160] 5 [2-18]       2 [2-8]      0 [0-0]
# -> abort+awake   P=2,C=4 200  3/5     201.6 [201.4-201.9] 36 [6-83]    14 [1-140]     17 [2-143]   0 [0-0]
# -> model fits in 84/100 finished runs
# -> runs outside the model: excess = stop_to_exit_us - (share + 1) * work_us; rest = excess - last_sleep - (last_items - share) * work_us
# ->   close P=2,C=4 work=100 run=2: left=6 stop_to_exit=354 excess=54 last_items=0 share=2 sample_us=68 last_cpu=11 last_wait_cpu=0 last_sleep=274 last_lock=281 rest=-20 cycle_us=102.2
# ->   abort P=2,C=4 work=200 run=3: left=5 stop_to_exit=238 excess=38 last_items=0 share=0 sample_us=103 last_cpu=9 last_wait_cpu=0 last_sleep=126 last_lock=133 rest=-88 cycle_us=205.5
# ->   abort P=2,C=4 work=100 run=4: left=7 stop_to_exit=112 excess=12 last_items=0 share=0 sample_us=3 last_cpu=77 last_wait_cpu=0 last_sleep=32 last_lock=33 rest=-20 cycle_us=106.9
# ->   pill_main P=2,C=4 work=200 run=1: left=8 stop_to_exit=633 excess=33 last_items=3 share=2 sample_us=68 last_cpu=563 last_wait_cpu=0 last_sleep=1 last_lock=2 rest=-168 cycle_us=204.8
# ->   pill_main P=2,C=4 work=200 run=4: left=7 stop_to_exit=606 excess=6 last_items=2 share=2 sample_us=50 last_cpu=554 last_wait_cpu=0 last_sleep=1 last_lock=2 rest=5 cycle_us=208.5
# ->   pill_main P=2,C=4 work=200 run=5: left=7 stop_to_exit=602 excess=2 last_items=2 share=2 sample_us=106 last_cpu=428 last_wait_cpu=0 last_sleep=67 last_lock=75 rest=-65 cycle_us=210.1
# ->   close_early P=2,C=4 work=200 run=1: left=8 stop_to_exit=642 excess=42 last_items=2 share=2 sample_us=35 last_cpu=423 last_wait_cpu=0 last_sleep=183 last_lock=186 rest=-141 cycle_us=207.1
# ->   close_early P=2,C=4 work=200 run=2: left=8 stop_to_exit=614 excess=14 last_items=2 share=2 sample_us=46 last_cpu=426 last_wait_cpu=0 last_sleep=142 last_lock=148 rest=-128 cycle_us=202.1
# ->   close_early P=2,C=4 work=200 run=3: left=8 stop_to_exit=1064 excess=464 last_items=2 share=2 sample_us=7 last_cpu=555 last_wait_cpu=0 last_sleep=502 last_lock=523 rest=-38 cycle_us=207.3
# ->   abort_early P=2,C=4 work=200 run=1: left=8 stop_to_exit=220 excess=20 last_items=0 share=0 sample_us=3 last_cpu=40 last_wait_cpu=0 last_sleep=177 last_lock=179 rest=-157 cycle_us=208.0
# ->   abort_early P=2,C=4 work=200 run=2: left=8 stop_to_exit=220 excess=20 last_items=0 share=0 sample_us=41 last_cpu=8 last_wait_cpu=0 last_sleep=171 last_lock=174 rest=-151 cycle_us=245.4
# ->   close_no_full P=2,C=4 work=200 run=1: left=8 stop_to_exit=647 excess=47 last_items=2 share=2 sample_us=40 last_cpu=471 last_wait_cpu=0 last_sleep=135 last_lock=144 rest=-88 cycle_us=201.7
# ->   close_no_full P=2,C=4 work=200 run=2: left=8 stop_to_exit=647 excess=47 last_items=2 share=2 sample_us=34 last_cpu=576 last_wait_cpu=25 last_sleep=13 last_lock=16 rest=34 cycle_us=204.3
# ->   close+awake P=2,C=4 work=200 run=1: left=8 stop_to_exit=674 excess=74 last_items=2 share=2 sample_us=108 last_cpu=451 last_wait_cpu=0 last_sleep=115 last_lock=119 rest=-41 cycle_us=201.9
# ->   abort+awake P=2,C=4 work=200 run=3: left=6 stop_to_exit=212 excess=12 last_items=0 share=0 sample_us=116 last_cpu=83 last_wait_cpu=0 last_sleep=14 last_lock=17 rest=-2 cycle_us=201.6
# ->   abort+awake P=2,C=4 work=200 run=5: left=5 stop_to_exit=246 excess=46 last_items=0 share=0 sample_us=70 last_cpu=36 last_wait_cpu=0 last_sleep=140 last_lock=143 rest=-94 cycle_us=201.6
# ->   16 runs outside the model, 16 with the last consumer sampled; of these: last_lock >= last_sleep in 16/16; rest: -76.5 [-168-34]
# -> checks over all runs:
# -> left_at_stop = count_at_last_push - pops_to_stop: 110/110 runs; count_at_last_push: 7:14 8:96
# -> finished: lost = dropped + never_pushed: 100/100 runs; dup=0 in 130/130 runs (all)
# -> drain (close, pill_main, close_early, close_no_full, close+awake): taken_after_stop = left_at_stop and lost = never_pushed: 60/60 runs
# -> abort, abort_early, abort+awake: taken_after_stop=0 and dropped = left_at_stop: 40/40 runs, dropped>0 in 40/40
# -> main's push after the stop: refused in 90/90 finished runs (close, abort, close_early, abort_early, close_no_full, close+awake, abort+awake)
# -> close, abort (main closes): every producer had exited at close() in 60/60 runs
# -> early, finished: refused_in_wait = wait_not_full_at_close, refused_in_wait + refused_at_entry = P, all threads exited: 30/30 runs
# -> early: producer states at close() over 40 runs: wait_not_full/S/not_full:120; close_tries: 1:24 2:15 3:1
# -> hung: lost = items_queued + never_pushed: 30/30 runs
# -> abort_no_full hung: producers in the not_full wait at the hang = at close(): 10/10 runs
# -> cpu: start and exit CPU = pinned CPU for 780/780 threads (130 runs)
```

</details>

Kết quả của ba cách đầu khi mỗi phần tử tốn 200 µs, trung vị và min-max của 5 lần chạy:

<div align="center">

| Cách dừng | (P, C) | Kết quả | Còn trong hàng lúc dừng | Bị bỏ | Từ lúc dừng tới lúc consumer cuối thoát (µs) |
|:---|:---|:---|---:|---:|---:|
| `none` | (4, 2) | Treo 5/5 | - | - | - |
| `none` | (2, 4) | Treo 5/5 | - | - | - |
| `close` | (4, 2) | Xong 5/5 | 8 [7-8] | 0 | 966 [852-981] |
| `close` | (2, 4) | Xong 5/5 | 7 [6-8] | 0 | 550 [445-582] |
| `abort` | (4, 2) | Xong 5/5 | 8 [7-8] | 8 [7-8] | 151 [44-191] |
| `abort` | (2, 4) | Xong 5/5 | 5 [5-6] | 5 [5-6] | 180 [146-238] |

</div>

- **`none` treo cả 10 lần, dù việc đã xong.** Mọi phần tử đều được lấy đúng một lần. Mọi producer đã thoát, mọi consumer nằm trong `wait` trên `not_empty`, và kernel cho thấy từng consumer đang ngủ trên futex của `not_empty`. Chỉ push mới notify `not_empty`, mà không còn producer nào để push.
- **`close` lấy hết phần tử còn lại.** Ở cả 60 lần chạy lấy cạn (`close`, `pill_main`, `close_early`, `close_no_full`, kể cả phần kiểm soát), số phần tử lấy sau lúc dừng bằng đúng số phần tử còn trong hàng lúc đó. Không phần tử nào đã push bị mất. Lần push thử của main sau khi dừng bị từ chối ở cả 90 lần chạy có lần thử đó.
- **`abort` bỏ đúng các phần tử còn trong hàng.** Ở cả 40 lần chạy dừng ngay (`abort`, `abort_early`, kể cả phần kiểm soát), số phần tử bị bỏ bằng số phần tử còn trong hàng lúc dừng, và luôn lớn hơn 0.
Kết quả của bốn cách đóng sớm, cũng 5 lần chạy mỗi cấu hình. Hai cột giữa không đổi giữa các lần chạy:

<div align="center">

| Cách dừng | (P, C) | Kết quả | Producer chờ trên `not_full` lúc đóng | Bị từ chối trong `wait` | Từ lúc dừng tới lúc consumer cuối thoát (µs) |
|:---|:---|:---|---:|---:|---:|
| `close_early` | (4, 2) | Xong 5/5 | 4 | 4 | 919 [891-942] |
| `close_early` | (2, 4) | Xong 5/5 | 2 | 2 | 614 [560-1064] |
| `abort_early` | (4, 2) | Xong 5/5 | 4 | 4 | 120 [76-171] |
| `abort_early` | (2, 4) | Xong 5/5 | 2 | 2 | 162 [107-220] |
| `close_no_full` | (4, 2) | Xong 5/5 | 4 | 4 | 937 [837-979] |
| `close_no_full` | (2, 4) | Xong 5/5 | 2 | 2 | 576 [530-647] |
| `abort_no_full` | (4, 2) | Treo 5/5 | 4 | 0 | - |
| `abort_no_full` | (2, 4) | Treo 5/5 | 2 | 0 | - |

</div>

- **Producer đang chờ lúc `close()` nhận lời từ chối.** Ở cả bốn cách đóng sớm, lúc `close()` mọi producer đều nằm trong `wait` trên `not_full`. Cả 120 trạng thái kernel đọc được ở 40 lần chạy đều là ngủ trên futex của `not_full`. Ở `close_early` và `abort_early`, `close()` đánh thức chúng. Mỗi producer thấy `closed`, nhận lời từ chối ngay trong `wait`, rồi thoát. Ở cả 30 lần chạy đóng sớm có kết thúc, số lần bị từ chối trong `wait` bằng số producer đang chờ lúc đóng, và mọi thread đều thoát. `close_early` vẫn lấy cạn 8 phần tử còn trong hàng, `abort_early` bỏ cả 8.
- **Quên `not_full.notify_all()` thì producer ngủ mãi.** `abort_no_full` treo cả 10 lần. Watchdog thấy `closed` = 1, hàng đầy 8 phần tử, mọi consumer đã thoát, và mọi producer vẫn ngủ trên futex của `not_full`. Ở cả 10 lần, đó đúng là các producer đã chờ lúc `close()`. `close()` không đánh thức chúng. Sau khi đóng, pop trả "hết phần tử" ngay, nên cũng không lần pop nào gọi `not_full.notify_one()`. Mỗi producer còn 4463-4760 phần tử chưa đẩy.
- **Drain che lỗi đó.** `close_no_full` kết thúc cả 10 lần, dù `close()` cũng không đánh thức producer. 8 lần pop sau khi đóng gọi `not_full.notify_one()` 8 lần, nhiều hơn 4 hay 2 producer đang ngủ. Mỗi producer thức, thấy `closed`, nhận lời từ chối và thoát. Lab không chạy trường hợp hàng còn ít phần tử hơn số producer đang ngủ, nên lỗi chỉ được che ở cấu hình này.

Thời gian từ lúc dừng tới lúc consumer cuối thoát theo một mô hình đơn giản. Mỗi consumer làm xong phần tử đang cầm, tốn tối đa 200 µs. Với drain, C consumer chia nhau `left` phần tử còn lại, nên consumer cuối làm thêm $\lceil \mathrm{left} / C \rceil$ phần tử. Ví dụ 8 phần tử và 2 consumer: mỗi consumer làm thêm 4 phần tử, tức 800 µs, cộng tối đa 200 µs. Đo được 966 µs (trung vị). Với `abort`, consumer chỉ làm xong phần tử đang cầm, nên không quá 200 µs. Khi việc giảm còn 100 µs, `close` còn 372 µs ở (4, 2) và 274 µs ở (2, 4), `abort` còn 67 và 84 µs.

Mô hình đúng ở 84 trên 100 lần chạy có kết thúc: cả 50 lần với (4, 2), và 34 trên 50 lần với (2, 4). Ở 13 trong 16 lần lệch, phần vượt mô hình nằm trong lúc consumer cuối ngủ khi lock mutex sau khi dừng, 14-502 µs. Ba lần còn lại: một lần consumer cuối làm 3 phần tử thay vì 2. Hai lần kia, mỗi phần tử tốn thêm 4-8 µs ngoài 200 µs, và một lần consumer cuối còn chờ CPU của nó 25 µs. Lab chưa giải thích được vì sao consumer cuối ngủ lâu như vậy khi lock mutex. Phần kiểm soát giữ cho core luôn bận vẫn lệch 3 trên 20 lần, nên ở các lần đó trạng thái nghỉ của core không phải nguyên nhân.

Cái giá của drain là phần việc còn trong hàng chia cho số consumer. Abort dừng nhanh hơn, nhưng bỏ việc. Chọn cách nào tùy theo phần tử còn lại còn có ý nghĩa hay không. `thread_pool` của Boost.Asio có cả hai: `join()` là drain, `stop()` là abort (mục 8.3).

### 5.2. Poison pill

Hàng đợi bằng semaphore không có vị từ để thêm cờ `closed`: consumer chỉ chờ bộ đếm `items` lớn hơn 0 (mục 4.3). Cách thường dùng là đẩy vào hàng một phần tử đặc biệt nghĩa là "dừng", gọi là poison pill. Consumer lấy được pill thì thoát. Lab ở mục 4.1 làm đúng như vậy với giá trị -1.

Hàng đợi là FIFO, nên pill đứng sau mọi phần tử thật đã có trong hàng. Mỗi consumer lấy hết phần tử đứng trước pill của nó, như drain ở mục 5.1. Nhưng cách này chỉ đúng khi giữ hai quy tắc. Thứ nhất, mỗi consumer cần đúng một pill. Thứ hai, pill chỉ được đẩy sau khi mọi producer đã xong, bởi một thread điều phối. `pill_main` của lab ở mục 5.1 giữ cả hai: main chờ mọi producer xong, rồi đẩy cho mỗi consumer một pill. `pill_each` phá cả hai: mỗi producer đẩy một pill khi nó xong.

<div align="center">

| Cách dừng | (P, C) | Kết quả | Từ lúc dừng tới lúc consumer cuối thoát (µs) | Trạng thái lúc treo |
|:---|:---|:---|---:|:---|
| `pill_main` | (4, 2) | Xong 5/5 | 994 [907-1000] | - |
| `pill_main` | (2, 4) | Xong 5/5 | 602 [583-633] | - |
| `pill_each` | (4, 2) | Treo 5/5 | - | Hàng đầy, hai consumer đã thoát, hai producer chờ trên `not_full` |
| `pill_each` | (2, 4) | Treo 5/5 | - | Hàng rỗng, hai consumer đã thoát, hai consumer chờ trên `not_empty` |

</div>

- **`pill_main` đúng cả 10 lần.** Mọi phần tử được lấy đúng một lần. Thời gian dừng gần với `close` ở mục 5.1, vì cả hai đều lấy cạn hàng.
- **Nhiều producer hơn consumer thì producer kẹt.** Ở (4, 2), hai producer xong trước đẩy hai pill, và mỗi pill dừng một consumer. Hai producer còn lại mỗi cái vẫn còn 12-148 phần tử, nhưng không còn ai pop. Hàng đầy, hai producer ngủ trên futex của `not_full`, main chờ các producer. Trung vị 165 phần tử (61-212) chưa kịp push, và chúng cùng 8 phần tử còn trong hàng đều mất.
- **Ít producer hơn consumer thì consumer kẹt.** Ở (2, 4), hai pill chỉ dừng hai consumer. Mọi phần tử đã được lấy, nhưng hai consumer còn lại chờ một lần push không bao giờ tới.

Không lần nào trong cả 130 lần chạy của lab đưa một phần tử cho hai consumer. Hai cách sai làm chương trình không dừng được, và `pill_each` còn làm mất phần tử khi có nhiều producer hơn consumer.

## 6. Dung lượng hàng đợi

### 6.1. Bộ nhớ

Hàng không giới hạn thì producer không bao giờ chờ. Nếu producer nhanh hơn consumer, phần chênh lệch nằm hết trong hàng. `queue.Queue` của Python với `maxsize <= 0` là hàng không giới hạn ([`queue.py`, dòng 28-31](https://github.com/python/cpython/blob/v3.10.12/Lib/queue.py#L28-L31)). Hàng việc của `thread_pool` trong Boost.Asio cũng vậy (mục 8.3).

Chương trình dưới đây có ba phần, mỗi phần chỉ đổi `cap`. Một producer ghim vào CPU 2, một consumer ghim vào CPU 4, trên hai core vật lý khác nhau. Thời gian xử lý là vòng lặp bận trên `steady_clock`, nên chính xác. Lab này chạy khi máy dùng pin (`AC online 0` ở dòng `before` của Output), mỗi cấu hình 5 lần:

- **`memory` (mục này).** Producer đẩy nhanh hết mức 1000000 đường dẫn `std::string` dài 33 ký tự. Consumer mất 2 µs mỗi phần tử. So sánh `cap` = 1000 với hàng không giới hạn.
- **`latency` (mục 6.2).** Consumer mất S = 100 µs mỗi phần tử, `cap` = 1, 10, 100 và 1000. Mỗi phần tử được đóng dấu thời gian lúc push và lúc pop.
- **`fluct` (mục 6.3).** Hai bên đều mất trung bình 50 µs mỗi phần tử. Thời gian lấy từ phân phối mũ (exponential distribution), hoặc cố định 50 µs làm đối chứng, với `cap` từ 1 tới 256.

<details>
<summary>Code (capacity.cpp)</summary>

```cpp
// capacity.cpp: what the capacity of a bounded queue changes, one producer and one consumer.
//   memory  N cap run          consumer 2 us per item, producer as fast as it can: peak queue, VmHWM, total time
//   latency cap run            consumer 100 us per item: time W each item spends in the buffer, Little's law
//   fluct   exp|fixed cap run  both sides 50 us per item on average: throughput
// cap 0 means unbounded. Producer pinned to CPU 2, consumer to CPU 4 (different physical cores).
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread capacity.cpp -o capacity
// Run:   ./capacity memory 1000000 1000 1   (run.sh runs every configuration)
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

const int producer_cpu = 2;
const int consumer_cpu = 4;

static long now_ns() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static void spin_ns(long ns) {
    long end = now_ns() + ns;
    while (now_ns() < end) {
    }
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::printf("cannot pin to cpu %d\n", cpu);
        _exit(1);
    }
}

// ns this thread has spent runnable but waiting for a CPU (second field of schedstat)
static long runq_wait_ns() {
    std::ifstream f("/proc/thread-self/schedstat");
    long on_cpu = 0, waiting = 0;
    f >> on_cpu >> waiting;
    return waiting;
}

static double vm_hwm_mib() {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("VmHWM:", 0) == 0)
            return std::stol(line.substr(6)) / 1024.0;
    return -1;
}

// The classic queue: one mutex, two condition variables, wait in a while loop.
template <class T>
struct bounded_queue {
    explicit bounded_queue(size_t c) : cap(c), last_ns(now_ns()) {}

    std::mutex mtx;
    std::condition_variable not_full, not_empty;
    std::deque<T> items;
    size_t cap;
    bool closed = false;

    // statistics, guarded by mtx
    size_t peak = 0;
    long producer_waits = 0, consumer_waits = 0;
    long producer_blocked_ns = 0, consumer_blocked_ns = 0;
    long consumer_notify_ns = 0;  // time pop() spends in not_full.notify_one()
    long last_ns;
    double area = 0;  // integral of items.size() over time, in item*ns

    void account(long t) {
        area += double(items.size()) * double(t - last_ns);
        last_ns = t;
    }

    // t_in: when the item was put into the buffer
    bool push(T value, long* t_in = nullptr) {
        std::unique_lock<std::mutex> lock(mtx);
        if (!closed && cap != 0 && items.size() >= cap) {
            long t0 = now_ns();
            while (!closed && cap != 0 && items.size() >= cap) {
                producer_waits++;
                not_full.wait(lock);
            }
            producer_blocked_ns += now_ns() - t0;
        }
        if (closed)
            return false;
        long t = now_ns();
        account(t);
        items.push_back(std::move(value));
        peak = std::max(peak, items.size());
        if (t_in)
            *t_in = t;
        not_empty.notify_one();
        return true;
    }

    // t_out: when the item was taken out; area_out: the integral at that moment
    bool pop(T& out, long* t_out = nullptr, double* area_out = nullptr) {
        std::unique_lock<std::mutex> lock(mtx);
        if (!closed && items.empty()) {
            long t0 = now_ns();
            while (!closed && items.empty()) {
                consumer_waits++;
                not_empty.wait(lock);
            }
            consumer_blocked_ns += now_ns() - t0;
        }
        if (items.empty())
            return false;
        long t = now_ns();
        account(t);
        out = std::move(items.front());
        items.pop_front();
        if (t_out)
            *t_out = t;
        if (area_out)
            *area_out = area;
        long tn = now_ns();
        not_full.notify_one();
        consumer_notify_ns += now_ns() - tn;
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mtx);
            closed = true;
        }
        not_full.notify_all();
        not_empty.notify_all();
    }
};

// Starts producer and consumer pinned, releases them together, prints the state if they hang.
struct run_pair {
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<long> pushed{0}, popped{0};
    int cpu_p = -1, cpu_c = -1;
    long runq_p = 0, runq_c = 0;
    long t_start = 0;

    template <class P, class C>
    void run(P producer, C consumer, int limit_s) {
        std::mutex wd_mtx;
        std::condition_variable wd_cv;
        bool done = false;
        std::thread wd([&] {
            std::unique_lock<std::mutex> lock(wd_mtx);
            if (!wd_cv.wait_for(lock, std::chrono::seconds(limit_s), [&] { return done; })) {
                std::printf("watchdog: hang after %d s, pushed %ld, popped %ld\n", limit_s,
                            pushed.load(), popped.load());
                std::fflush(stdout);
                _exit(2);
            }
        });
        std::thread tp([&] {
            pin(producer_cpu);
            long r0 = runq_wait_ns();
            ready++;
            while (!go.load()) {
            }
            producer();
            cpu_p = sched_getcpu();
            runq_p = runq_wait_ns() - r0;
        });
        std::thread tc([&] {
            pin(consumer_cpu);
            long r0 = runq_wait_ns();
            ready++;
            while (!go.load()) {
            }
            consumer();
            cpu_c = sched_getcpu();
            runq_c = runq_wait_ns() - r0;
        });
        while (ready.load() < 2) {
        }
        t_start = now_ns();
        go = true;
        tp.join();
        tc.join();
        {
            std::lock_guard<std::mutex> lock(wd_mtx);
            done = true;
        }
        wd_cv.notify_one();
        wd.join();
    }
};

static void mode_memory(long n, size_t cap, int run) {
    double hwm_start = vm_hwm_mib();
    bounded_queue<std::string> q(cap);
    run_pair rp;
    long t_prod_done = 0, t_end = 0, sum_len = 0, pop_ns = 0;
    rp.run(
        [&] {
            char buf[64];
            for (long i = 0; i < n; i++) {
                std::snprintf(buf, sizeof buf, "scan/vol0/d%04ld/file_%08ld.bin", i % 10000, i);
                q.push(std::string(buf));
                rp.pushed++;
            }
            t_prod_done = now_ns();
            q.close();
        },
        [&] {
            std::string s;
            for (;;) {
                long ta = now_ns();
                if (!q.pop(s))
                    break;
                pop_ns += now_ns() - ta;
                spin_ns(2000);
                sum_len += long(s.size());
                rp.popped++;
            }
            t_end = now_ns();
        },
        120);
    std::printf("memory cap %zu run %d: producer cpu %d, consumer cpu %d, items %ld, item chars %.1f, "
                "peak queue %zu items, VmHWM start %.1f MiB, VmHWM %.1f MiB, producer done %.3f s, "
                "total %.3f s, producer waits %ld, consumer waits %ld, pop %.3f us/item, notify %.3f us/item, "
                "producer runq %.1f ms, consumer runq %.1f ms\n",
                cap, run, rp.cpu_p, rp.cpu_c, rp.popped.load(), double(sum_len) / n, q.peak, hwm_start,
                vm_hwm_mib(), (t_prod_done - rp.t_start) / 1e9, (t_end - rp.t_start) / 1e9, q.producer_waits,
                q.consumer_waits, pop_ns / 1e3 / n, q.consumer_notify_ns / 1e3 / n, rp.runq_p / 1e6, rp.runq_c / 1e6);
}

static void mode_latency(size_t cap, int run) {
    const long service_ns = 100000;
    const long warm = long(cap) + 1000, meas = 10000, total = warm + meas + long(cap);
    bounded_queue<long> q(cap);
    run_pair rp;
    std::vector<long> t_in(total), t_out(total);
    double area0 = 0, area1 = 0;
    rp.run(
        [&] {
            for (long i = 0; i < total; i++) {
                q.push(i, &t_in[i]);
                rp.pushed++;
            }
        },
        [&] {
            long id = 0, t = 0;
            double a = 0;
            for (long k = 0; k < total; k++) {
                q.pop(id, &t, &a);
                t_out[id] = t;
                if (id == warm - 1)
                    area0 = a;
                if (id == warm + meas - 1)
                    area1 = a;
                rp.popped++;
                spin_ns(service_ns);
            }
        },
        60);
    double t0 = double(t_out[warm - 1]), t1 = double(t_out[warm + meas - 1]);
    std::vector<double> w, refill;
    double w_sum = 0;
    for (long i = warm; i < warm + meas; i++) {
        w.push_back((t_out[i] - t_in[i]) / 1e3);
        w_sum += w.back();
        refill.push_back((t_in[i] - t_out[i - long(cap)]) / 1e3);
    }
    std::sort(w.begin(), w.end());
    std::sort(refill.begin(), refill.end());
    double lambda = meas / ((t1 - t0) / 1e9);
    double period_us = (t1 - t0) / 1e3 / meas;
    double w_mean = w_sum / meas;
    double l = (area1 - area0) / (t1 - t0);
    double refill_med = refill[refill.size() / 2], refill_max = refill.back(), refill_mean = 0;
    for (double r : refill)
        refill_mean += r / meas;
    std::printf("latency cap %zu run %d: producer cpu %d, consumer cpu %d, throughput %.0f items/s, period %.2f us, "
                "W median %.1f us, W mean %.1f us, L %.3f items, lambda*W %.3f items, cap*S %.1f us, "
                "refill median %.2f us, refill mean %.2f us, refill max %.1f us, cap*period-refill mean %.1f us, "
                "consumer waits %ld, notify %.2f us/item, producer runq %.1f ms, consumer runq %.1f ms\n",
                cap, run, rp.cpu_p, rp.cpu_c, lambda, period_us, w[w.size() / 2], w_mean, l, lambda * w_mean / 1e6,
                cap * service_ns / 1e3, refill_med, refill_mean, refill_max, cap * period_us - refill_mean,
                q.consumer_waits, q.consumer_notify_ns / 1e3 / total, rp.runq_p / 1e6, rp.runq_c / 1e6);
}

static void mode_fluct(const std::string& kind, size_t cap, int run) {
    const int seed = 100 + run;
    const long n = 20000;
    const double mean_ns = 50000;
    std::vector<long> tp(n), tc(n);
    std::mt19937_64 gen_p(2 * seed), gen_c(2 * seed + 1);
    std::exponential_distribution<double> expo(1.0 / mean_ns);
    double sum_p = 0, sum_c = 0;
    for (long i = 0; i < n; i++) {
        tp[i] = kind == "exp" ? long(expo(gen_p)) : long(mean_ns);
        tc[i] = kind == "exp" ? long(expo(gen_c)) : long(mean_ns);
        sum_p += tp[i];
        sum_c += tc[i];
    }
    bounded_queue<long> q(cap);
    run_pair rp;
    long t_end = 0;
    rp.run(
        [&] {
            for (long i = 0; i < n; i++) {
                spin_ns(tp[i]);
                q.push(i);
                rp.pushed++;
            }
        },
        [&] {
            long id = 0;
            for (long i = 0; i < n; i++) {
                q.pop(id);
                rp.popped++;
                spin_ns(tc[id]);
            }
            t_end = now_ns();
        },
        60);
    std::string seed_field = kind == "exp" ? "seed " + std::to_string(seed) + ", " : "";
    std::printf("fluct %s cap %zu run %d: %sproducer cpu %d, consumer cpu %d, producer mean %.2f us, "
                "consumer mean %.2f us, throughput %.0f items/s, producer waits %ld, consumer waits %ld, "
                "producer blocked %.1f ms, consumer blocked %.1f ms, producer runq %.1f ms, consumer runq %.1f ms\n",
                kind.c_str(), cap, run, seed_field.c_str(), rp.cpu_p, rp.cpu_c, sum_p / n / 1e3, sum_c / n / 1e3,
                n / ((t_end - rp.t_start) / 1e9), q.producer_waits, q.consumer_waits, q.producer_blocked_ns / 1e6,
                q.consumer_blocked_ns / 1e6, rp.runq_p / 1e6, rp.runq_c / 1e6);
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "memory" && argc == 5)
        mode_memory(std::atol(argv[2]), std::strtoul(argv[3], nullptr, 10), std::atoi(argv[4]));
    else if (mode == "latency" && argc == 4)
        mode_latency(std::strtoul(argv[2], nullptr, 10), std::atoi(argv[3]));
    else if (mode == "fluct" && argc == 5)
        mode_fluct(argv[2], std::strtoul(argv[3], nullptr, 10), std::atoi(argv[4]));
    else {
        std::printf("usage: capacity memory N cap run | latency cap run | fluct exp|fixed cap run\n");
        return 1;
    }
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: every timed configuration of capacity.cpp, 5 runs each, configurations interleaved.
# Each run takes the shared lock. Run lines go to stdout and to runs.txt.
# Usage: ./run.sh   (after building ./capacity)
set -euo pipefail
lock=${LOCK:-/tmp/lab.lock}
runs=5
cond() {
    echo "AC online $(cat /sys/class/power_supply/AC/online), no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo), loadavg $(cut -d' ' -f1-3 /proc/loadavg)"
}
for c in 2 4; do
    p=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c}: governor $(cat "${p}/cpufreq/scaling_governor"), EPP $(cat "${p}/cpufreq/energy_performance_preference"), core siblings $(cat "${p}/topology/thread_siblings_list")"
done
echo "before: $(cond)"
: > runs.txt
for r in $(seq 1 "${runs}"); do
    for cap in 1000 0; do
        flock "${lock}" ./capacity memory 1000000 "${cap}" "${r}" | tee -a runs.txt
    done
done
for r in $(seq 1 "${runs}"); do
    for cap in 1 10 100 1000; do
        flock "${lock}" ./capacity latency "${cap}" "${r}" | tee -a runs.txt
    done
done
for r in $(seq 1 "${runs}"); do
    for kind in exp fixed; do
        for cap in 1 2 4 16 64 256; do
            flock "${lock}" ./capacity fluct "${kind}" "${cap}" "${r}" | tee -a runs.txt
        done
    done
done
echo "after: $(cond)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: median and min-max over runs of every value in the run lines of capacity.cpp.
# Usage: python3 sum.py runs.txt
import re
import statistics
import sys

line_re = re.compile(r"^(memory|latency|fluct) (.*?) run (\d+): (.*)$")
field_re = re.compile(r"^(.*?) (-?\d+(?:\.\d+)?)(?: (\S+))?$")

groups = {}
for line in open(sys.argv[1]):
    m = line_re.match(line.strip())
    if not m:
        continue
    key = (m.group(1), m.group(2))
    runs = groups.setdefault(key, [])
    fields = []
    for f in m.group(4).split(", "):
        fm = field_re.match(f)
        fields.append((fm.group(1), fm.group(2), fm.group(3) or ""))
    runs.append(fields)


def decimals(text):
    return len(text.split(".")[1]) if "." in text else 0


def fmt(x, d):
    return f"{x:.{d}f}"


def stat(runs, name):
    vals = [float(v) for fields in runs for n, v, u in fields if n == name]
    return statistics.median(vals), min(vals), max(vals)


print("value = median [min-max] over runs")
fixed_tput = {}
for (part, cfg), runs in groups.items():
    if part == "fluct" and cfg.startswith("fixed"):
        fixed_tput[cfg.split()[-1]] = stat(runs, "throughput")[0]

for (part, cfg), runs in groups.items():
    cpus = sorted({f"{n} {v}" for fields in runs for n, v, u in fields if n.endswith("cpu")}, reverse=True)
    seeds = [v for fields in runs for n, v, u in fields if n == "seed"]
    head = f"{part} {cfg}: {len(runs)} runs, {', '.join(cpus)}"
    if seeds:
        head += f", seeds {' '.join(seeds)}"
    print(head)
    cells = []
    for n, v, u in runs[0]:
        if n.endswith("cpu") or n == "seed":
            continue
        med, lo, hi = stat(runs, n)
        d = max(decimals(val) for fields in runs for nn, val, uu in fields if nn == n)
        unit = f" {u}" if u else ""
        if lo == hi:
            cells.append(f"{n} {fmt(med, d)}{unit}")
        else:
            cells.append(f"{n} {fmt(med, d)} [{fmt(lo, d)}-{fmt(hi, d)}]{unit}")
    for i in range(0, len(cells), 3):
        print("  " + ", ".join(cells[i:i + 3]))
    if part == "memory":
        items = stat(runs, "items")[0]
        med, lo, hi = stat(runs, "peak queue")
        print(f"  peak queue / items {100 * med / items:.1f} [{100 * lo / items:.1f}-{100 * hi / items:.1f}] %")
    if part == "fluct" and cfg.startswith("exp"):
        cap = int(cfg.split()[-1])
        fixed = fixed_tput[str(cap)]
        ratio = (cap + 2) / (cap + 3)
        med = stat(runs, "throughput")[0]
        print(f"  model (cap+2)/(cap+3) {ratio:.3f} x fixed median {fixed:.0f} = {ratio * fixed:.0f} items/s, "
              f"measured exp/fixed {med / fixed:.3f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread capacity.cpp -o capacity
chmod +x run.sh
./run.sh
# -> cpu2: governor powersave, EPP balance_performance, core siblings 1-2
# -> cpu4: governor powersave, EPP balance_performance, core siblings 3-4
# -> before: AC online 0, no_turbo 0, loadavg 3.74 3.03 2.60
# -> memory cap 1000 run 1: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 1000 items, VmHWM start 2.8 MiB, VmHWM 3.3 MiB, producer done 2.793 s, total 2.796 s, producer waits 802932, consumer waits 1, pop 0.704 us/item, notify 0.461 us/item, producer runq 1.0 ms, consumer runq 3.8 ms
# -> memory cap 0 run 1: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 885231 items, VmHWM start 2.8 MiB, VmHWM 71.8 MiB, producer done 0.364 s, total 2.265 s, producer waits 0, consumer waits 1, pop 0.190 us/item, notify 0.017 us/item, producer runq 0.2 ms, consumer runq 0.2 ms
# -> memory cap 1000 run 2: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 1000 items, VmHWM start 2.8 MiB, VmHWM 3.1 MiB, producer done 2.798 s, total 2.800 s, producer waits 792304, consumer waits 1, pop 0.705 us/item, notify 0.462 us/item, producer runq 1.3 ms, consumer runq 0.2 ms
# -> memory cap 0 run 2: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 905321 items, VmHWM start 2.8 MiB, VmHWM 73.5 MiB, producer done 0.288 s, total 2.238 s, producer waits 0, consumer waits 1, pop 0.169 us/item, notify 0.017 us/item, producer runq 0.1 ms, consumer runq 0.1 ms
# -> memory cap 1000 run 3: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 1000 items, VmHWM start 2.4 MiB, VmHWM 3.1 MiB, producer done 2.870 s, total 2.872 s, producer waits 816345, consumer waits 1, pop 0.711 us/item, notify 0.476 us/item, producer runq 1.5 ms, consumer runq 0.1 ms
# -> memory cap 0 run 3: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 899236 items, VmHWM start 2.8 MiB, VmHWM 73.0 MiB, producer done 0.304 s, total 2.239 s, producer waits 0, consumer waits 1, pop 0.170 us/item, notify 0.017 us/item, producer runq 0.1 ms, consumer runq 0.1 ms
# -> memory cap 1000 run 4: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 1000 items, VmHWM start 2.6 MiB, VmHWM 3.1 MiB, producer done 2.922 s, total 2.924 s, producer waits 801240, consumer waits 1, pop 0.762 us/item, notify 0.510 us/item, producer runq 2.5 ms, consumer runq 0.3 ms
# -> memory cap 0 run 4: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 887404 items, VmHWM start 2.6 MiB, VmHWM 71.9 MiB, producer done 0.360 s, total 2.269 s, producer waits 0, consumer waits 1, pop 0.191 us/item, notify 0.017 us/item, producer runq 0.1 ms, consumer runq 0.5 ms
# -> memory cap 1000 run 5: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 1000 items, VmHWM start 2.4 MiB, VmHWM 3.1 MiB, producer done 2.943 s, total 2.945 s, producer waits 795788, consumer waits 1, pop 0.789 us/item, notify 0.536 us/item, producer runq 1.1 ms, consumer runq 0.1 ms
# -> memory cap 0 run 5: producer cpu 2, consumer cpu 4, items 1000000, item chars 33.0, peak queue 908190 items, VmHWM start 2.4 MiB, VmHWM 73.4 MiB, producer done 0.287 s, total 2.240 s, producer waits 0, consumer waits 1, pop 0.167 us/item, notify 0.017 us/item, producer runq 0.1 ms, consumer runq 0.4 ms
# -> latency cap 1 run 1: producer cpu 2, consumer cpu 4, throughput 9733 items/s, period 102.75 us, W median 96.5 us, W mean 97.0 us, L 0.944 items, lambda*W 0.944 items, cap*S 100.0 us, refill median 4.65 us, refill mean 5.77 us, refill max 3079.3 us, cap*period-refill mean 97.0 us, consumer waits 20, notify 0.93 us/item, producer runq 13.2 ms, consumer runq 6.4 ms
# -> latency cap 10 run 1: producer cpu 2, consumer cpu 4, throughput 9893 items/s, period 101.08 us, W median 1005.8 us, W mean 1004.3 us, L 9.936 items, lambda*W 9.936 items, cap*S 1000.0 us, refill median 4.91 us, refill mean 6.47 us, refill max 968.3 us, cap*period-refill mean 1004.3 us, consumer waits 1, notify 0.85 us/item, producer runq 6.6 ms, consumer runq 0.0 ms
# -> latency cap 100 run 1: producer cpu 2, consumer cpu 4, throughput 9884 items/s, period 101.17 us, W median 10113.3 us, W mean 10087.4 us, L 99.708 items, lambda*W 99.707 items, cap*S 10000.0 us, refill median 3.88 us, refill mean 29.57 us, refill max 3889.6 us, cap*period-refill mean 10087.4 us, consumer waits 0, notify 0.89 us/item, producer runq 24.5 ms, consumer runq 0.1 ms
# -> latency cap 1000 run 1: producer cpu 2, consumer cpu 4, throughput 9880 items/s, period 101.21 us, W median 101209.7 us, W mean 101192.7 us, L 999.755 items, lambda*W 999.793 items, cap*S 100000.0 us, refill median 3.86 us, refill mean 23.34 us, refill max 3041.2 us, cap*period-refill mean 101190.2 us, consumer waits 1, notify 0.87 us/item, producer runq 25.1 ms, consumer runq 0.1 ms
# -> latency cap 1 run 2: producer cpu 2, consumer cpu 4, throughput 9748 items/s, period 102.58 us, W median 97.5 us, W mean 96.8 us, L 0.944 items, lambda*W 0.944 items, cap*S 100.0 us, refill median 3.58 us, refill mean 5.75 us, refill max 2412.8 us, cap*period-refill mean 96.8 us, consumer waits 21, notify 0.91 us/item, producer runq 12.0 ms, consumer runq 5.4 ms
# -> latency cap 10 run 2: producer cpu 2, consumer cpu 4, throughput 9807 items/s, period 101.96 us, W median 1007.1 us, W mean 1001.7 us, L 9.824 items, lambda*W 9.824 items, cap*S 1000.0 us, refill median 3.42 us, refill mean 17.97 us, refill max 3881.3 us, cap*period-refill mean 1001.7 us, consumer waits 9, notify 0.87 us/item, producer runq 21.8 ms, consumer runq 0.6 ms
# -> latency cap 100 run 2: producer cpu 2, consumer cpu 4, throughput 9887 items/s, period 101.14 us, W median 10111.6 us, W mean 10107.8 us, L 99.935 items, lambda*W 99.935 items, cap*S 10000.0 us, refill median 3.43 us, refill mean 6.61 us, refill max 1245.4 us, cap*period-refill mean 10107.8 us, consumer waits 0, notify 0.88 us/item, producer runq 4.9 ms, consumer runq 0.1 ms
# -> latency cap 1000 run 2: producer cpu 2, consumer cpu 4, throughput 9888 items/s, period 101.13 us, W median 101141.8 us, W mean 101117.1 us, L 999.873 items, lambda*W 999.841 items, cap*S 100000.0 us, refill median 3.47 us, refill mean 12.77 us, refill max 3267.8 us, cap*period-refill mean 101120.4 us, consumer waits 1, notify 0.82 us/item, producer runq 13.2 ms, consumer runq 0.1 ms
# -> latency cap 1 run 3: producer cpu 2, consumer cpu 4, throughput 9816 items/s, period 101.87 us, W median 97.6 us, W mean 96.4 us, L 0.946 items, lambda*W 0.946 items, cap*S 100.0 us, refill median 3.56 us, refill mean 5.51 us, refill max 2411.6 us, cap*period-refill mean 96.4 us, consumer waits 21, notify 0.93 us/item, producer runq 18.7 ms, consumer runq 3.8 ms
# -> latency cap 10 run 3: producer cpu 2, consumer cpu 4, throughput 9887 items/s, period 101.15 us, W median 1007.0 us, W mean 1005.1 us, L 9.937 items, lambda*W 9.937 items, cap*S 1000.0 us, refill median 3.48 us, refill mean 6.38 us, refill max 1148.8 us, cap*period-refill mean 1005.1 us, consumer waits 4, notify 0.91 us/item, producer runq 11.2 ms, consumer runq 0.6 ms
# -> latency cap 100 run 3: producer cpu 2, consumer cpu 4, throughput 9886 items/s, period 101.15 us, W median 10112.5 us, W mean 10103.4 us, L 99.881 items, lambda*W 99.882 items, cap*S 10000.0 us, refill median 3.54 us, refill mean 12.08 us, refill max 3376.9 us, cap*period-refill mean 10103.3 us, consumer waits 0, notify 0.89 us/item, producer runq 9.5 ms, consumer runq 0.1 ms
# -> latency cap 1000 run 3: producer cpu 2, consumer cpu 4, throughput 9888 items/s, period 101.14 us, W median 101134.5 us, W mean 101119.8 us, L 999.862 items, lambda*W 999.847 items, cap*S 100000.0 us, refill median 3.46 us, refill mean 13.45 us, refill max 2850.3 us, cap*period-refill mean 101121.8 us, consumer waits 0, notify 0.80 us/item, producer runq 14.8 ms, consumer runq 0.1 ms
# -> latency cap 1 run 4: producer cpu 2, consumer cpu 4, throughput 9740 items/s, period 102.67 us, W median 97.7 us, W mean 97.3 us, L 0.947 items, lambda*W 0.947 items, cap*S 100.0 us, refill median 3.35 us, refill mean 5.41 us, refill max 3408.6 us, cap*period-refill mean 97.3 us, consumer waits 13, notify 0.86 us/item, producer runq 10.5 ms, consumer runq 6.3 ms
# -> latency cap 10 run 4: producer cpu 2, consumer cpu 4, throughput 9879 items/s, period 101.23 us, W median 1007.7 us, W mean 1006.0 us, L 9.938 items, lambda*W 9.938 items, cap*S 1000.0 us, refill median 3.54 us, refill mean 6.24 us, refill max 1091.0 us, cap*period-refill mean 1006.0 us, consumer waits 3, notify 0.93 us/item, producer runq 3.6 ms, consumer runq 0.2 ms
# -> latency cap 100 run 4: producer cpu 2, consumer cpu 4, throughput 9884 items/s, period 101.17 us, W median 10111.4 us, W mean 10110.9 us, L 99.939 items, lambda*W 99.939 items, cap*S 10000.0 us, refill median 3.44 us, refill mean 6.20 us, refill max 1181.0 us, cap*period-refill mean 10110.9 us, consumer waits 1, notify 0.88 us/item, producer runq 5.3 ms, consumer runq 0.5 ms
# -> latency cap 1000 run 4: producer cpu 2, consumer cpu 4, throughput 9888 items/s, period 101.13 us, W median 101139.9 us, W mean 101118.4 us, L 999.923 items, lambda*W 999.867 items, cap*S 100000.0 us, refill median 3.34 us, refill mean 14.39 us, refill max 3486.9 us, cap*period-refill mean 101117.5 us, consumer waits 1, notify 0.80 us/item, producer runq 11.4 ms, consumer runq 0.3 ms
# -> latency cap 1 run 5: producer cpu 2, consumer cpu 4, throughput 9767 items/s, period 102.38 us, W median 97.7 us, W mean 96.5 us, L 0.943 items, lambda*W 0.943 items, cap*S 100.0 us, refill median 3.35 us, refill mean 5.88 us, refill max 3638.7 us, cap*period-refill mean 96.5 us, consumer waits 20, notify 0.89 us/item, producer runq 14.6 ms, consumer runq 1.1 ms
# -> latency cap 10 run 5: producer cpu 2, consumer cpu 4, throughput 9845 items/s, period 101.57 us, W median 1006.6 us, W mean 1003.1 us, L 9.876 items, lambda*W 9.876 items, cap*S 1000.0 us, refill median 3.38 us, refill mean 12.62 us, refill max 3768.4 us, cap*period-refill mean 1003.1 us, consumer waits 6, notify 0.86 us/item, producer runq 17.1 ms, consumer runq 0.1 ms
# -> latency cap 100 run 5: producer cpu 2, consumer cpu 4, throughput 9887 items/s, period 101.14 us, W median 10111.7 us, W mean 10108.1 us, L 99.938 items, lambda*W 99.938 items, cap*S 10000.0 us, refill median 3.42 us, refill mean 6.28 us, refill max 1015.1 us, cap*period-refill mean 10108.1 us, consumer waits 1, notify 0.87 us/item, producer runq 7.1 ms, consumer runq 0.1 ms
# -> latency cap 1000 run 5: producer cpu 2, consumer cpu 4, throughput 9898 items/s, period 101.03 us, W median 101022.7 us, W mean 100985.4 us, L 999.565 items, lambda*W 999.575 items, cap*S 100000.0 us, refill median 3.33 us, refill mean 44.52 us, refill max 3890.2 us, cap*period-refill mean 100983.8 us, consumer waits 0, notify 0.77 us/item, producer runq 41.4 ms, consumer runq 0.2 ms
# -> fluct exp cap 1 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 14568 items/s, producer waits 6816, consumer waits 6921, producer blocked 359.3 ms, consumer blocked 363.5 ms, producer runq 5.5 ms, consumer runq 7.1 ms
# -> fluct exp cap 2 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 15574 items/s, producer waits 4794, consumer waits 4854, producer blocked 273.3 ms, consumer blocked 277.0 ms, producer runq 9.0 ms, consumer runq 9.6 ms
# -> fluct exp cap 4 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 16957 items/s, producer waits 3193, consumer waits 3192, producer blocked 170.2 ms, consumer blocked 174.0 ms, producer runq 0.6 ms, consumer runq 1.8 ms
# -> fluct exp cap 16 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 18845 items/s, producer waits 998, consumer waits 1117, producer blocked 53.8 ms, consumer blocked 58.2 ms, producer runq 0.6 ms, consumer runq 0.2 ms
# -> fluct exp cap 64 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 19655 items/s, producer waits 186, consumer waits 309, producer blocked 9.8 ms, consumer blocked 15.4 ms, producer runq 0.1 ms, consumer runq 0.4 ms
# -> fluct exp cap 256 run 1: seed 101, producer cpu 2, consumer cpu 4, producer mean 50.15 us, consumer mean 49.93 us, throughput 19773 items/s, producer waits 0, consumer waits 190, producer blocked 0.0 ms, consumer blocked 9.4 ms, producer runq 0.0 ms, consumer runq 0.1 ms
# -> fluct fixed cap 1 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19877 items/s, producer waits 83, consumer waits 1, producer blocked 0.8 ms, consumer blocked 0.5 ms, producer runq 0.1 ms, consumer runq 0.5 ms
# -> fluct fixed cap 2 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19890 items/s, producer waits 84, consumer waits 1, producer blocked 0.4 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 4 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19875 items/s, producer waits 60, consumer waits 2, producer blocked 0.3 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 16 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19896 items/s, producer waits 15, consumer waits 2, producer blocked 0.1 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.0 ms
# -> fluct fixed cap 64 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19880 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 256 run 1: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19897 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.5 ms
# -> fluct exp cap 1 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 14658 items/s, producer waits 6996, consumer waits 6781, producer blocked 362.4 ms, consumer blocked 347.3 ms, producer runq 4.1 ms, consumer runq 1.9 ms
# -> fluct exp cap 2 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 15520 items/s, producer waits 5021, consumer waits 4742, producer blocked 288.3 ms, consumer blocked 273.3 ms, producer runq 14.9 ms, consumer runq 7.7 ms
# -> fluct exp cap 4 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 16891 items/s, producer waits 3276, consumer waits 3111, producer blocked 185.1 ms, consumer blocked 170.4 ms, producer runq 5.3 ms, consumer runq 5.1 ms
# -> fluct exp cap 16 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 18907 items/s, producer waits 1113, consumer waits 834, producer blocked 61.3 ms, consumer blocked 47.0 ms, producer runq 0.0 ms, consumer runq 0.1 ms
# -> fluct exp cap 64 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 19576 items/s, producer waits 413, consumer waits 248, producer blocked 23.9 ms, consumer blocked 11.8 ms, producer runq 0.1 ms, consumer runq 0.0 ms
# -> fluct exp cap 256 run 2: seed 102, producer cpu 2, consumer cpu 4, producer mean 49.62 us, consumer mean 50.29 us, throughput 19765 items/s, producer waits 139, consumer waits 41, producer blocked 7.2 ms, consumer blocked 2.1 ms, producer runq 0.1 ms, consumer runq 0.0 ms
# -> fluct fixed cap 1 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19862 items/s, producer waits 77, consumer waits 1, producer blocked 0.2 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.0 ms
# -> fluct fixed cap 2 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19892 items/s, producer waits 51, consumer waits 3, producer blocked 0.4 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 4 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19878 items/s, producer waits 62, consumer waits 1, producer blocked 0.5 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 16 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19889 items/s, producer waits 44, consumer waits 1, producer blocked 0.1 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 64 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19897 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 256 run 2: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19889 items/s, producer waits 0, consumer waits 2, producer blocked 0.0 ms, consumer blocked 0.4 ms, producer runq 0.1 ms, consumer runq 0.4 ms
# -> fluct exp cap 1 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 14559 items/s, producer waits 6840, consumer waits 6792, producer blocked 359.2 ms, consumer blocked 357.7 ms, producer runq 2.4 ms, consumer runq 2.1 ms
# -> fluct exp cap 2 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 15665 items/s, producer waits 4863, consumer waits 4868, producer blocked 264.1 ms, consumer blocked 262.9 ms, producer runq 0.6 ms, consumer runq 0.8 ms
# -> fluct exp cap 4 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 16591 items/s, producer waits 3233, consumer waits 3226, producer blocked 194.3 ms, consumer blocked 193.0 ms, producer runq 8.2 ms, consumer runq 11.7 ms
# -> fluct exp cap 16 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 18711 items/s, producer waits 1061, consumer waits 1067, producer blocked 59.3 ms, consumer blocked 59.3 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct exp cap 64 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 19494 items/s, producer waits 249, consumer waits 291, producer blocked 15.7 ms, consumer blocked 17.0 ms, producer runq 0.1 ms, consumer runq 2.6 ms
# -> fluct exp cap 256 run 3: seed 103, producer cpu 2, consumer cpu 4, producer mean 50.25 us, consumer mean 50.25 us, throughput 19761 items/s, producer waits 0, consumer waits 68, producer blocked 0.0 ms, consumer blocked 3.6 ms, producer runq 0.1 ms, consumer runq 0.4 ms
# -> fluct fixed cap 1 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19880 items/s, producer waits 107, consumer waits 1, producer blocked 0.6 ms, consumer blocked 0.1 ms, producer runq 0.0 ms, consumer runq 0.5 ms
# -> fluct fixed cap 2 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19874 items/s, producer waits 102, consumer waits 1, producer blocked 0.6 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.6 ms
# -> fluct fixed cap 4 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19882 items/s, producer waits 74, consumer waits 1, producer blocked 0.6 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.5 ms
# -> fluct fixed cap 16 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19894 items/s, producer waits 18, consumer waits 1, producer blocked 0.2 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.3 ms
# -> fluct fixed cap 64 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19897 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 256 run 3: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19889 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.0 ms
# -> fluct exp cap 1 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 14420 items/s, producer waits 6911, consumer waits 6980, producer blocked 366.4 ms, consumer blocked 373.5 ms, producer runq 8.0 ms, consumer runq 3.5 ms
# -> fluct exp cap 2 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 15519 items/s, producer waits 4853, consumer waits 4969, producer blocked 270.5 ms, consumer blocked 277.9 ms, producer runq 10.6 ms, consumer runq 1.6 ms
# -> fluct exp cap 4 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 16813 items/s, producer waits 3188, consumer waits 3315, producer blocked 173.2 ms, consumer blocked 180.5 ms, producer runq 0.2 ms, consumer runq 3.2 ms
# -> fluct exp cap 16 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 18745 items/s, producer waits 837, consumer waits 1141, producer blocked 52.7 ms, consumer blocked 61.1 ms, producer runq 0.6 ms, consumer runq 0.3 ms
# -> fluct exp cap 64 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 19486 items/s, producer waits 221, consumer waits 307, producer blocked 13.1 ms, consumer blocked 21.5 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct exp cap 256 run 4: seed 104, producer cpu 2, consumer cpu 4, producer mean 50.49 us, consumer mean 50.05 us, throughput 19741 items/s, producer waits 0, consumer waits 61, producer blocked 0.0 ms, consumer blocked 8.4 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 1 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19877 items/s, producer waits 73, consumer waits 2, producer blocked 0.5 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.4 ms
# -> fluct fixed cap 2 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19885 items/s, producer waits 56, consumer waits 2, producer blocked 0.3 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 4 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19879 items/s, producer waits 51, consumer waits 1, producer blocked 0.2 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 16 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19892 items/s, producer waits 5, consumer waits 1, producer blocked 0.2 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 64 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19886 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 256 run 4: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19871 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 1.0 ms
# -> fluct exp cap 1 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 13587 items/s, producer waits 6980, consumer waits 6763, producer blocked 471.0 ms, consumer blocked 464.5 ms, producer runq 64.1 ms, consumer runq 56.1 ms
# -> fluct exp cap 2 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 15553 items/s, producer waits 4895, consumer waits 4679, producer blocked 287.2 ms, consumer blocked 280.6 ms, producer runq 18.1 ms, consumer runq 12.0 ms
# -> fluct exp cap 4 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 17058 items/s, producer waits 3223, consumer waits 3006, producer blocked 176.1 ms, consumer blocked 169.6 ms, producer runq 7.6 ms, consumer runq 0.5 ms
# -> fluct exp cap 16 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 19015 items/s, producer waits 1071, consumer waits 984, producer blocked 56.4 ms, consumer blocked 51.7 ms, producer runq 1.6 ms, consumer runq 0.4 ms
# -> fluct exp cap 64 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 19728 items/s, producer waits 271, consumer waits 304, producer blocked 18.5 ms, consumer blocked 15.2 ms, producer runq 0.0 ms, consumer runq 0.9 ms
# -> fluct exp cap 256 run 5: seed 105, producer cpu 2, consumer cpu 4, producer mean 49.49 us, consumer mean 49.74 us, throughput 19963 items/s, producer waits 40, consumer waits 32, producer blocked 2.3 ms, consumer blocked 3.4 ms, producer runq 0.0 ms, consumer runq 2.1 ms
# -> fluct fixed cap 1 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19900 items/s, producer waits 61, consumer waits 1, producer blocked 0.3 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 ms
# -> fluct fixed cap 2 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19881 items/s, producer waits 60, consumer waits 3, producer blocked 0.3 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 4 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19898 items/s, producer waits 52, consumer waits 1, producer blocked 0.3 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 16 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19901 items/s, producer waits 12, consumer waits 1, producer blocked 0.1 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 64 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19740 items/s, producer waits 0, consumer waits 3, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> fluct fixed cap 256 run 5: producer cpu 2, consumer cpu 4, producer mean 50.00 us, consumer mean 50.00 us, throughput 19896 items/s, producer waits 0, consumer waits 1, producer blocked 0.0 ms, consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 ms
# -> after: AC online 0, no_turbo 0, loadavg 4.65 3.70 2.92
python3 -I sum.py runs.txt
# -> value = median [min-max] over runs
# -> memory cap 1000: 5 runs, producer cpu 2, consumer cpu 4
# ->   items 1000000, item chars 33.0, peak queue 1000 items
# ->   VmHWM start 2.6 [2.4-2.8] MiB, VmHWM 3.1 [3.1-3.3] MiB, producer done 2.870 [2.793-2.943] s
# ->   total 2.872 [2.796-2.945] s, producer waits 801240 [792304-816345], consumer waits 1
# ->   pop 0.711 [0.704-0.789] us/item, notify 0.476 [0.461-0.536] us/item, producer runq 1.3 [1.0-2.5] ms
# ->   consumer runq 0.2 [0.1-3.8] ms
# ->   peak queue / items 0.1 [0.1-0.1] %
# -> memory cap 0: 5 runs, producer cpu 2, consumer cpu 4
# ->   items 1000000, item chars 33.0, peak queue 899236 [885231-908190] items
# ->   VmHWM start 2.8 [2.4-2.8] MiB, VmHWM 73.0 [71.8-73.5] MiB, producer done 0.304 [0.287-0.364] s
# ->   total 2.240 [2.238-2.269] s, producer waits 0, consumer waits 1
# ->   pop 0.170 [0.167-0.191] us/item, notify 0.017 us/item, producer runq 0.1 [0.1-0.2] ms
# ->   consumer runq 0.2 [0.1-0.5] ms
# ->   peak queue / items 89.9 [88.5-90.8] %
# -> latency cap 1: 5 runs, producer cpu 2, consumer cpu 4
# ->   throughput 9748 [9733-9816] items/s, period 102.58 [101.87-102.75] us, W median 97.6 [96.5-97.7] us
# ->   W mean 96.8 [96.4-97.3] us, L 0.944 [0.943-0.947] items, lambda*W 0.944 [0.943-0.947] items
# ->   cap*S 100.0 us, refill median 3.56 [3.35-4.65] us, refill mean 5.75 [5.41-5.88] us
# ->   refill max 3079.3 [2411.6-3638.7] us, cap*period-refill mean 96.8 [96.4-97.3] us, consumer waits 20 [13-21]
# ->   notify 0.91 [0.86-0.93] us/item, producer runq 13.2 [10.5-18.7] ms, consumer runq 5.4 [1.1-6.4] ms
# -> latency cap 10: 5 runs, producer cpu 2, consumer cpu 4
# ->   throughput 9879 [9807-9893] items/s, period 101.23 [101.08-101.96] us, W median 1007.0 [1005.8-1007.7] us
# ->   W mean 1004.3 [1001.7-1006.0] us, L 9.936 [9.824-9.938] items, lambda*W 9.936 [9.824-9.938] items
# ->   cap*S 1000.0 us, refill median 3.48 [3.38-4.91] us, refill mean 6.47 [6.24-17.97] us
# ->   refill max 1148.8 [968.3-3881.3] us, cap*period-refill mean 1004.3 [1001.7-1006.0] us, consumer waits 4 [1-9]
# ->   notify 0.87 [0.85-0.93] us/item, producer runq 11.2 [3.6-21.8] ms, consumer runq 0.2 [0.0-0.6] ms
# -> latency cap 100: 5 runs, producer cpu 2, consumer cpu 4
# ->   throughput 9886 [9884-9887] items/s, period 101.15 [101.14-101.17] us, W median 10111.7 [10111.4-10113.3] us
# ->   W mean 10107.8 [10087.4-10110.9] us, L 99.935 [99.708-99.939] items, lambda*W 99.935 [99.707-99.939] items
# ->   cap*S 10000.0 us, refill median 3.44 [3.42-3.88] us, refill mean 6.61 [6.20-29.57] us
# ->   refill max 1245.4 [1015.1-3889.6] us, cap*period-refill mean 10107.8 [10087.4-10110.9] us, consumer waits 0 [0-1]
# ->   notify 0.88 [0.87-0.89] us/item, producer runq 7.1 [4.9-24.5] ms, consumer runq 0.1 [0.1-0.5] ms
# -> latency cap 1000: 5 runs, producer cpu 2, consumer cpu 4
# ->   throughput 9888 [9880-9898] items/s, period 101.13 [101.03-101.21] us, W median 101139.9 [101022.7-101209.7] us
# ->   W mean 101118.4 [100985.4-101192.7] us, L 999.862 [999.565-999.923] items, lambda*W 999.841 [999.575-999.867] items
# ->   cap*S 100000.0 us, refill median 3.46 [3.33-3.86] us, refill mean 14.39 [12.77-44.52] us
# ->   refill max 3267.8 [2850.3-3890.2] us, cap*period-refill mean 101120.4 [100983.8-101190.2] us, consumer waits 1 [0-1]
# ->   notify 0.80 [0.77-0.87] us/item, producer runq 14.8 [11.4-41.4] ms, consumer runq 0.1 [0.1-0.3] ms
# -> fluct exp cap 1: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 14559 [13587-14658] items/s
# ->   producer waits 6911 [6816-6996], consumer waits 6792 [6763-6980], producer blocked 362.4 [359.2-471.0] ms
# ->   consumer blocked 363.5 [347.3-464.5] ms, producer runq 5.5 [2.4-64.1] ms, consumer runq 3.5 [1.9-56.1] ms
# ->   model (cap+2)/(cap+3) 0.750 x fixed median 19877 = 14908 items/s, measured exp/fixed 0.732
# -> fluct exp cap 2: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 15553 [15519-15665] items/s
# ->   producer waits 4863 [4794-5021], consumer waits 4854 [4679-4969], producer blocked 273.3 [264.1-288.3] ms
# ->   consumer blocked 277.0 [262.9-280.6] ms, producer runq 10.6 [0.6-18.1] ms, consumer runq 7.7 [0.8-12.0] ms
# ->   model (cap+2)/(cap+3) 0.800 x fixed median 19885 = 15908 items/s, measured exp/fixed 0.782
# -> fluct exp cap 4: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 16891 [16591-17058] items/s
# ->   producer waits 3223 [3188-3276], consumer waits 3192 [3006-3315], producer blocked 176.1 [170.2-194.3] ms
# ->   consumer blocked 174.0 [169.6-193.0] ms, producer runq 5.3 [0.2-8.2] ms, consumer runq 3.2 [0.5-11.7] ms
# ->   model (cap+2)/(cap+3) 0.857 x fixed median 19879 = 17039 items/s, measured exp/fixed 0.850
# -> fluct exp cap 16: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 18845 [18711-19015] items/s
# ->   producer waits 1061 [837-1113], consumer waits 1067 [834-1141], producer blocked 56.4 [52.7-61.3] ms
# ->   consumer blocked 58.2 [47.0-61.1] ms, producer runq 0.6 [0.0-1.6] ms, consumer runq 0.2 [0.1-0.4] ms
# ->   model (cap+2)/(cap+3) 0.947 x fixed median 19894 = 18847 items/s, measured exp/fixed 0.947
# -> fluct exp cap 64: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 19576 [19486-19728] items/s
# ->   producer waits 249 [186-413], consumer waits 304 [248-309], producer blocked 15.7 [9.8-23.9] ms
# ->   consumer blocked 15.4 [11.8-21.5] ms, producer runq 0.1 [0.0-0.1] ms, consumer runq 0.4 [0.0-2.6] ms
# ->   model (cap+2)/(cap+3) 0.985 x fixed median 19886 = 19589 items/s, measured exp/fixed 0.984
# -> fluct exp cap 256: 5 runs, producer cpu 2, consumer cpu 4, seeds 101 102 103 104 105
# ->   producer mean 50.15 [49.49-50.49] us, consumer mean 50.05 [49.74-50.29] us, throughput 19765 [19741-19963] items/s
# ->   producer waits 0 [0-139], consumer waits 61 [32-190], producer blocked 0.0 [0.0-7.2] ms
# ->   consumer blocked 3.6 [2.1-9.4] ms, producer runq 0.1 [0.0-0.1] ms, consumer runq 0.2 [0.0-2.1] ms
# ->   model (cap+2)/(cap+3) 0.996 x fixed median 19889 = 19812 items/s, measured exp/fixed 0.994
# -> fluct fixed cap 1: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19877 [19862-19900] items/s
# ->   producer waits 77 [61-107], consumer waits 1 [1-2], producer blocked 0.5 [0.2-0.8] ms
# ->   consumer blocked 0.1 [0.1-0.5] ms, producer runq 0.1 [0.0-0.1] ms, consumer runq 0.4 [0.0-0.5] ms
# -> fluct fixed cap 2: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19885 [19874-19892] items/s
# ->   producer waits 60 [51-102], consumer waits 2 [1-3], producer blocked 0.4 [0.3-0.6] ms
# ->   consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.2 [0.1-0.6] ms
# -> fluct fixed cap 4: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19879 [19875-19898] items/s
# ->   producer waits 60 [51-74], consumer waits 1 [1-2], producer blocked 0.3 [0.2-0.6] ms
# ->   consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 [0.1-0.5] ms
# -> fluct fixed cap 16: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19894 [19889-19901] items/s
# ->   producer waits 15 [5-44], consumer waits 1 [1-2], producer blocked 0.1 [0.1-0.2] ms
# ->   consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 [0.0-0.3] ms
# -> fluct fixed cap 64: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19886 [19740-19897] items/s
# ->   producer waits 0, consumer waits 1 [1-3], producer blocked 0.0 ms
# ->   consumer blocked 0.1 ms, producer runq 0.1 ms, consumer runq 0.1 [0.1-0.2] ms
# -> fluct fixed cap 256: 5 runs, producer cpu 2, consumer cpu 4
# ->   producer mean 50.00 us, consumer mean 50.00 us, throughput 19889 [19871-19897] items/s
# ->   producer waits 0, consumer waits 1 [1-2], producer blocked 0.0 ms
# ->   consumer blocked 0.1 [0.1-0.4] ms, producer runq 0.1 ms, consumer runq 0.4 [0.0-1.0] ms
```

</details>

Phần `memory`, trung vị và min-max của 5 lần chạy. `VmHWM` trong `/proc/self/status` là bộ nhớ vật lý (RSS) lớn nhất mà process từng dùng:

<div align="center">

| Đại lượng | `cap` = 1000 | Không giới hạn |
|:---|---:|---:|
| Hàng dài nhất (phần tử) | 1000 | 899236 [885231-908190] |
| Bộ nhớ đỉnh `VmHWM` (MiB) | 3.1 [3.1-3.3] | 73.0 [71.8-73.5] |
| Producer đẩy xong lúc (s) | 2.87 [2.79-2.94] | 0.304 [0.287-0.364] |
| Tổng thời gian (s) | 2.87 [2.80-2.95] | 2.24 [2.24-2.27] |
| Số lần producer chờ trên `not_full` | 801240 [792304-816345] | 0 |

</div>

- **Không giới hạn thì hàng giữ 89.9% đầu vào.** Producer đẩy xong ở giây thứ 0.304. Lúc đó consumer mới lấy khoảng 100000 phần tử, tức 1000000 trừ 899236. Với `cap` = 1000, producer bị `not_full` giữ lại và chỉ xong trước consumer 2 ms.
- **Mỗi phần tử trong hàng tốn khoảng 82 byte.** VmHWM lúc bắt đầu là 2.8 MiB, nên:

$$
\frac{(73.0 - 2.8) \times 1048576 \text{ byte}}{899236} \approx 82 \text{ byte}
$$

  Ngoài 33 ký tự của chuỗi, mỗi phần tử còn tốn chỗ cho chính đối tượng `std::string` trong `std::deque` và cho phần quản lý của malloc. Phần cuối mục này tách con số đó ra từng phần.
- **Hàng có giới hạn chậm hơn 28%** (2.87 / 2.24 = 1.28). Cả hai cấu hình đều bị consumer chặn, nên chênh lệch nằm ở mỗi phần tử: (2.87 - 2.24) s chia cho 1000000 phần tử là khoảng 0.63 µs. Pop của consumer tốn 0.711 µs mỗi phần tử khi có giới hạn, 0.170 µs khi không. Trong đó `not_full.notify_one()` chiếm 0.476 µs so với 0.017 µs. Với `cap` = 1000, producer chờ 801240 lần cho 1000000 phần tử, tức nó đang ngủ ở 80% số lần pop. Khi đó `notify_one()` phải đánh thức nó. Không giới hạn thì không ai chờ trên `not_full`, và `notify_one()` trả về ngay. Pop chênh 0.711 - 0.170 = 0.541 µs, nên còn khoảng 0.63 - 0.54 = 0.09 µs mỗi phần tử chưa giải thích.

Giới hạn giữ bộ nhớ phẳng. Cái giá là một lần đánh thức producer cho gần mỗi phần tử, và cái giá đó lộ ra ở đây vì việc của mỗi phần tử chỉ 2 µs.

Khoảng 82 byte mỗi phần tử tách được ra từng phần theo quy tắc của libstdc++ 11 và malloc của glibc 2.35:

- **Đối tượng chuỗi.** `sizeof(std::string)` là 32 byte: con trỏ, độ dài và bộ đệm cục bộ 16 byte. Chuỗi 33 ký tự không vừa bộ đệm đó, nên ký tự nằm trên heap.
- **Bộ đệm trên heap.** Chuỗi xin malloc 34 byte, gồm 33 ký tự và ký tự kết thúc. malloc cộng 8 byte header rồi làm tròn lên bội của 16, được chunk 48 byte ([`request2size`, malloc.c dòng 1300-1334](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L1300-L1334)).
- **Node của deque.** `std::deque` gom 512 / 32 = 16 chuỗi vào một node 512 byte ([`__deque_buf_size`, stl_deque.h dòng 91-98](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h#L91-L98)). Node được chunk 528 byte. Đối tượng `std::string` 32 byte nằm ngay trong node, nên mỗi phần tử tốn 528 / 16 = 33 byte của node.
- **Map của deque.** Mỗi node có một con trỏ 8 byte trong map, tức 8 / 16 = 0.5 byte mỗi phần tử.

Tổng là 33 + 48 + 0.5 = 81.5 byte. Chương trình dưới đây đọc các kích thước đó từ đối tượng thật, cả byte kích thước trong header của chunk. Sau đó nó đẩy 899236 chuỗi như vậy vào một `std::deque` và đo bộ nhớ của malloc trước và sau. 899236 là hàng dài nhất ở lần chạy trung vị của phần `memory`. Mỗi lần đẩy là một process riêng: 5 lần trong main thread, 5 lần trong một thread thứ hai như producer ở trên. Chương trình không đo thời gian, nên không ghim thread và không giữ file khóa:

<details>
<summary>Code (string_size.cpp)</summary>

```cpp
// string_size.cpp: bytes per element of a std::deque<std::string> that holds 33-character paths
// (libstdc++ 11, glibc 2.35 malloc, x86-64). First the parts, read from real objects and computed
// with glibc's request2size; then a fill of N strings measured with mallinfo2() and VmHWM.
//   parts     sizes of the string, its buffer and a deque node; the computed bytes per element
//   main N    fill N strings in the main thread (main arena)
//   thread N  fill N strings in a second thread, like the producer of the capacity lab (thread arena)
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread string_size.cpp -o string_size
// Run:   ./string_size parts; ./string_size main 899236; ./string_size thread 899236
#include <malloc.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <new>
#include <string>
#include <thread>

// glibc 2.35 on x86-64: SIZE_SZ 8, MALLOC_ALIGNMENT 16, MINSIZE 32
const size_t size_sz = 8;
const size_t align_mask = 15;
const size_t min_size = 32;

// malloc.c request2size: chunk size for a request of req bytes
static size_t request2size(size_t req) {
    if (req + size_sz + align_mask < min_size)
        return min_size;
    return (req + size_sz + align_mask) & ~align_mask;
}

// the size field of the chunk header just below a malloc'ed pointer
static size_t size_field(const void* p) {
    return static_cast<const size_t*>(p)[-1];
}

// every operator new call is counted: string buffers (34 bytes), deque nodes (512 bytes), the rest
static long new_34 = 0, new_512 = 0, new_other = 0;
static size_t last_other_size = 0;
static void* last_other = nullptr;

void* operator new(size_t size) {
    void* p = std::malloc(size);
    if (!p)
        throw std::bad_alloc();
    if (size == 34)
        new_34++;
    else if (size == 512)
        new_512++;
    else {
        new_other++;
        last_other_size = size;
        last_other = p;
    }
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

// the same path the producer of the capacity lab built
static std::string make_path(long i) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "scan/vol0/d%04ld/file_%08ld.bin", i % 10000, i);
    return std::string(buf);
}

static double vm_hwm_mib() {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("VmHWM:", 0) == 0)
            return std::stol(line.substr(6)) / 1024.0;
    return -1;
}

static void show_parts() {
    std::string s = make_path(0);
    size_t buf_req = s.capacity() + 1;
    std::printf("sizeof(std::string) %zu bytes\n", sizeof(std::string));
    std::printf("string \"%s\": size %zu, capacity %zu, buffer request %zu bytes, malloc_usable_size %zu bytes, "
                "chunk size field %zu bytes, request2size(%zu) %zu bytes\n",
                s.c_str(), s.size(), s.capacity(), buf_req, malloc_usable_size(s.data()), size_field(s.data()) & ~7ul,
                buf_req, request2size(buf_req));

    size_t per_node = std::__deque_buf_size(sizeof(std::string));
    size_t node_req = per_node * sizeof(std::string);
    {
        std::deque<std::string> d;
        d.push_back(make_path(1));
        void* node = d.begin()._M_first;
        std::printf("deque node: %zu elements per node, node request %zu bytes, malloc_usable_size %zu bytes, "
                    "chunk size field %zu bytes, request2size(%zu) %zu bytes\n",
                    per_node, node_req, malloc_usable_size(node), size_field(node) & ~7ul, node_req,
                    request2size(node_req));
    }
    void* p = std::malloc(512);
    std::printf("malloc(512): malloc_usable_size %zu bytes, chunk size field %zu bytes\n", malloc_usable_size(p),
                size_field(p) & ~7ul);
    std::free(p);

    double node_share = double(request2size(node_req)) / double(per_node);
    double buf_chunk = double(request2size(buf_req));
    double map_share = double(sizeof(void*)) / double(per_node);
    std::printf("computed per element: node chunk share %zu/%zu = %.2f bytes (holds the %zu-byte string object), "
                "string buffer chunk %.0f bytes, map pointer share %zu/%zu = %.2f bytes, total %.2f bytes\n",
                request2size(node_req), per_node, node_share, sizeof(std::string), buf_chunk, sizeof(void*), per_node,
                map_share, node_share + buf_chunk + map_share);
}

// fill a deque with n paths by push_back, as the producer did, and keep it alive until measured
static void fill(long n, const char* where) {
    struct mallinfo2 m0 = mallinfo2();
    double hwm0 = vm_hwm_mib();
    long c34 = new_34, c512 = new_512, cother = new_other;
    std::deque<std::string> d;
    auto body = [&] {
        for (long i = 0; i < n; i++)
            d.push_back(make_path(i));
    };
    if (std::strcmp(where, "thread") == 0) {
        std::thread t(body);
        t.join();
    } else {
        body();
    }
    long d34 = new_34 - c34, d512 = new_512 - c512, dother = new_other - cother;
    size_t map_bytes = last_other_size;
    size_t map_field = size_field(last_other);
    struct mallinfo2 m1 = mallinfo2();
    double hwm1 = vm_hwm_mib();

    long per_node = long(std::__deque_buf_size(sizeof(std::string)));
    long nodes = (n + per_node - 1) / per_node;
    double used = double(m1.uordblks) - double(m0.uordblks);
    double mapped = double(m1.hblkhd) - double(m0.hblkhd);
    double predicted = double(n) * double(request2size(34)) + double(nodes) * double(request2size(512));
    std::printf("fill %s: N %ld, nodes needed %ld; operator new calls in the fill: 34 bytes x %ld, 512 bytes x %ld, "
                "other x %ld (the map; the last one %zu bytes = %zu pointers, chunk %zu bytes, mmapped %s)\n",
                where, n, nodes, d34, d512, dother, map_bytes, map_bytes / sizeof(void*), map_field & ~7ul,
                (map_field & 2) ? "yes" : "no");
    std::printf("fill %s: uordblks delta %.0f bytes = %.2f bytes/element; predicted N*%zu + nodes*%zu = %.0f bytes "
                "= %.2f bytes/element; hblkhd (mmapped) delta %.0f bytes = %.2f bytes/element\n",
                where, used, used / double(n), request2size(34), request2size(512), predicted, predicted / double(n),
                mapped, mapped / double(n));
    std::printf("fill %s: VmHWM %.1f -> %.1f MiB, (VmHWM - start) / N = %.2f bytes/element\n", where, hwm0, hwm1,
                (hwm1 - hwm0) * 1048576.0 / double(n));
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "parts";
    long n = argc > 2 ? std::atol(argv[2]) : 899236;
    if (std::strcmp(mode, "parts") == 0)
        show_parts();
    else
        fill(n, mode);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: the parts once, then each fill 5 times, modes interleaved (separate processes, untimed)
./string_size parts
for run in 1 2 3 4 5; do
    for mode in main thread; do
        ./string_size "${mode}" 899236
    done
done | tee runs.txt
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: median and min-max of the per-element numbers of every fill line in runs.txt
# Run: python3 sum.py runs.txt
import re
import statistics
import sys

vals = {}
for line in open(sys.argv[1]):
    m = re.match(r"fill (\w+): uordblks delta \d+ bytes = ([\d.]+) bytes/element", line)
    if m:
        vals.setdefault((m.group(1), "uordblks"), []).append(float(m.group(2)))
    m = re.match(r"fill (\w+): VmHWM ([\d.]+) -> ([\d.]+) MiB, \(VmHWM - start\) / N = ([\d.]+)", line)
    if m:
        for key, v in (("VmHWM start MiB", m.group(2)), ("VmHWM MiB", m.group(3)),
                       ("(VmHWM - start) / N bytes/element", m.group(4))):
            vals.setdefault((m.group(1), key), []).append(float(v))
for mode in ("main", "thread"):
    for key in ("uordblks", "VmHWM start MiB", "VmHWM MiB", "(VmHWM - start) / N bytes/element"):
        v = vals[(mode, key)]
        label = "uordblks delta / N bytes/element" if key == "uordblks" else key
        print(f"{mode}: {len(v)} runs, {label} median {statistics.median(v):.2f} [{min(v):.2f}-{max(v):.2f}]")
# the capacity lab, run 3 of "memory cap 0": VmHWM start 2.8 MiB, VmHWM 73.0 MiB, peak queue 899236 items,
# both MiB values printed with one decimal, so each may be up to 0.05 MiB off
n = 899236
mid = (73.0 - 2.8) * 1048576 / n
low = (72.95 - 2.85) * 1048576 / n
high = (73.05 - 2.75) * 1048576 / n
print(f"capacity lab run 3: (73.0 - 2.8) MiB x 1048576 / {n} = {mid:.2f} bytes/element, "
      f"with the 0.1-MiB rounding {low:.2f}-{high:.2f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread string_size.cpp -o string_size
chmod +x run.sh
./run.sh
# -> sizeof(std::string) 32 bytes
# -> string "scan/vol0/d0000/file_00000000.bin": size 33, capacity 33, buffer request 34 bytes, malloc_usable_size 40 bytes, chunk size field 48 bytes, request2size(34) 48 bytes
# -> deque node: 16 elements per node, node request 512 bytes, malloc_usable_size 520 bytes, chunk size field 528 bytes, request2size(512) 528 bytes
# -> malloc(512): malloc_usable_size 520 bytes, chunk size field 528 bytes
# -> computed per element: node chunk share 528/16 = 33.00 bytes (holds the 32-byte string object), string buffer chunk 48 bytes, map pointer share 8/16 = 0.50 bytes, total 81.50 bytes
# -> fill main: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 15 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill main: uordblks delta 72840240 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill main: VmHWM 2.4 -> 72.4 MiB, (VmHWM - start) / N = 81.67 bytes/element
# -> fill thread: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 16 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill thread: uordblks delta 72841728 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill thread: VmHWM 2.8 -> 72.4 MiB, (VmHWM - start) / N = 81.18 bytes/element
# -> fill main: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 15 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill main: uordblks delta 72840240 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill main: VmHWM 2.8 -> 72.7 MiB, (VmHWM - start) / N = 81.52 bytes/element
# -> fill thread: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 16 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill thread: uordblks delta 72841728 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill thread: VmHWM 2.4 -> 72.6 MiB, (VmHWM - start) / N = 81.91 bytes/element
# -> fill main: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 15 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill main: uordblks delta 72840240 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill main: VmHWM 2.8 -> 72.5 MiB, (VmHWM - start) / N = 81.33 bytes/element
# -> fill thread: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 16 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill thread: uordblks delta 72841728 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill thread: VmHWM 2.8 -> 72.5 MiB, (VmHWM - start) / N = 81.32 bytes/element
# -> fill main: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 15 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill main: uordblks delta 72840240 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill main: VmHWM 2.8 -> 72.8 MiB, (VmHWM - start) / N = 81.63 bytes/element
# -> fill thread: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 16 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill thread: uordblks delta 72841728 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill thread: VmHWM 2.6 -> 72.7 MiB, (VmHWM - start) / N = 81.74 bytes/element
# -> fill main: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 15 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill main: uordblks delta 72840240 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill main: VmHWM 2.8 -> 72.7 MiB, (VmHWM - start) / N = 81.57 bytes/element
# -> fill thread: N 899236, nodes needed 56203; operator new calls in the fill: 34 bytes x 899236, 512 bytes x 56203, other x 16 (the map; the last one 1310704 bytes = 163838 pointers, chunk 1314816 bytes, mmapped yes)
# -> fill thread: uordblks delta 72841728 bytes = 81.00 bytes/element; predicted N*48 + nodes*528 = 72838512 bytes = 81.00 bytes/element; hblkhd (mmapped) delta 1314816 bytes = 1.46 bytes/element
# -> fill thread: VmHWM 2.6 -> 72.6 MiB, (VmHWM - start) / N = 81.63 bytes/element
python3 sum.py runs.txt
# -> main: 5 runs, uordblks delta / N bytes/element median 81.00 [81.00-81.00]
# -> main: 5 runs, VmHWM start MiB median 2.80 [2.40-2.80]
# -> main: 5 runs, VmHWM MiB median 72.70 [72.40-72.80]
# -> main: 5 runs, (VmHWM - start) / N bytes/element median 81.57 [81.33-81.67]
# -> thread: 5 runs, uordblks delta / N bytes/element median 81.00 [81.00-81.00]
# -> thread: 5 runs, VmHWM start MiB median 2.60 [2.40-2.80]
# -> thread: 5 runs, VmHWM MiB median 72.60 [72.40-72.70]
# -> thread: 5 runs, (VmHWM - start) / N bytes/element median 81.63 [81.18-81.91]
# -> capacity lab run 3: (73.0 - 2.8) MiB x 1048576 / 899236 = 81.86 bytes/element, with the 0.1-MiB rounding 81.74-81.98
```

</details>

- **Các kích thước khớp quy tắc.** Chuỗi có `capacity()` 33, xin 34 byte, và header của chunk ghi 48 byte. Node xin 512 byte, header ghi 528 byte.
- **Bộ nhớ của malloc tăng đúng 81.00 byte mỗi phần tử, ở cả 10 lần.** `uordblks` của `mallinfo2()` là số byte trong các chunk đang dùng. Nó tăng bằng 899236 × 48 + 56203 × 528 byte, lệch dưới 0.004 byte mỗi phần tử. 56203 là số node cho 899236 chuỗi.
- **Map nằm ngoài con số đó.** Map cuối cùng có 163838 con trỏ, tức 1310704 byte. Output ghi malloc cấp nó bằng mmap, nên nó không nằm trong `uordblks`. Phần mmap tăng 1314816 byte, tức 1.46 byte mỗi phần tử.
- **VmHWM tăng khoảng 81.6 byte mỗi phần tử.** Trung vị là 81.57 byte trong main thread và 81.63 byte trong thread thứ hai, cả 10 lần nằm trong 81.18-81.91. Con số thấp hơn 81.00 + 1.46, vì VmHWM chỉ tính các page đã được dùng tới. Map có 163838 chỗ, nhưng chỉ 56203 chỗ ở giữa chứa con trỏ, tức 0.5 byte mỗi phần tử. Độ lệch giữa các lần chạy đến từ VmHWM lúc bắt đầu: 2.4-2.8 MiB giữa các process giống hệt nhau. Riêng khoảng 0.4 MiB đó đã đổi kết quả 0.47 byte mỗi phần tử. Lab chưa giải thích vì sao giá trị lúc bắt đầu thay đổi.

Lần chạy trung vị của phần `memory` cho khoảng 81.9 byte mỗi phần tử. Đó là 81.5 byte dữ liệu malloc tính ở trên, cộng khoảng 0.4 byte của VmHWM. Phần dư đó nhỏ hơn độ lệch 0.47 byte do VmHWM lúc bắt đầu, và lab không tách tiếp.

### 6.2. Độ trễ khi hàng đầy

Khi consumer chậm hơn producer, hàng gần như luôn đầy. Phần tử mới phải đứng sau `cap` phần tử khác. Gọi W là thời gian một phần tử nằm trong hàng. Dự đoán đơn giản nhất là W = `cap` × S: phần tử đứng sau `cap` phần tử, mỗi phần tử tốn S.

Phần `latency` của lab đo W trực tiếp, và dự đoán đó phải sửa hai chỗ. Thứ nhất, consumer tốn hơn S cho mỗi phần tử. Gọi period là thời gian consumer tốn cho mỗi phần tử, gồm S và chi phí của hàng. Thứ hai, khi hàng đầy, phần tử mới vào hàng một khoảng ngắn sau lần pop đã giải phóng chỗ của nó. Khoảng này gọi là refill: thời gian producer thức dậy và lấy mutex. Phần tử rời hàng sau khi consumer xử lý xong `cap` phần tử đứng trước nó. Khi đó:

$$
W = \mathrm{cap} \times \mathrm{period} - \mathrm{refill}
$$

Mỗi dòng của bảng là lần chạy có W trung vị trong 5 lần chạy, nên mọi cột của một dòng đến từ cùng một lần chạy. Các cột giữ nhiều chữ số để thấy hai cách tính khớp nhau trong một lần chạy, không phải để nói độ chính xác giữa các lần chạy. L là số phần tử trung bình trong hàng, λ là tốc độ phần tử vào hàng:

<div align="center">

| `cap` | Throughput (phần tử/s) | Period (µs) | Refill trung bình (µs) | W trung bình (µs) | cap × period - refill (µs) | L (phần tử) | λW (phần tử) |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 9748 | 102.58 | 5.75 | 96.8 | 96.8 | 0.944 | 0.944 |
| 10 | 9893 | 101.08 | 6.47 | 1004.3 | 1004.3 | 9.936 | 9.936 |
| 100 | 9887 | 101.14 | 6.61 | 10107.8 | 10107.8 | 99.935 | 99.935 |
| 1000 | 9888 | 101.13 | 14.39 | 101118.4 | 101117.5 | 999.923 | 999.867 |

</div>

Period in ra hai chữ số thập phân, nên ở `cap` = 1000, tích `cap` × period tính lại từ bảng chỉ đúng tới khoảng 5 µs.

- **Tăng `cap` chỉ tăng độ trễ.** Từ `cap` = 10 tới 1000, throughput gần như không đổi, còn W tăng khoảng 100 lần. Ở `cap` = 1000, mỗi phần tử nằm trong hàng khoảng 101 ms.
- **Dự đoán `cap` × S sai theo hai hướng.** Với `cap` từ 10 tới 1000, period là khoảng 101.1-101.2 µs (trung vị của 5 lần chạy) chứ không phải 100 µs. Trong phần dư ra, 0.80-0.88 µs là `notify_one()` đánh thức producer. Dự đoán đó cũng bỏ qua refill, phần lớn nhất ở `cap` = 1. Khi đó W trung bình chỉ 96.8 µs, nhỏ hơn S, vì phần tử vào hàng trung bình 5.75 µs sau lần pop trước.
- **`cap` = 1 mất throughput.** Chỉ đạt 9748 phần tử/s, vì consumer phải chờ producer 13-21 lần mỗi lần chạy. Mỗi lần producer thức muộn làm consumer đứng chờ. Khi hàng có từ 10 phần tử trở lên, các lần thức muộn đó bị che đi.
- **L và λW khớp, đúng như định luật Little.** Định luật Little (Little's law) nói rằng số phần tử trung bình trong hàng bằng tốc độ vào hàng nhân thời gian trung bình mỗi phần tử nằm trong hàng, $L = \lambda W$ ([Little 1961](https://doi.org/10.1287/opre.9.3.383)). Đó là một định lý, nên sự khớp này chỉ kiểm sổ sách của chương trình. L tính từ kích thước hàng theo thời gian, còn W tính từ dấu thời gian của từng phần tử. L thấp hơn `cap` một chút vì hàng thiếu một phần tử trong mỗi lần refill. Với `cap` = 1, L = 1 - 5.75 / 102.58 = 0.944.

Công thức của W cho cách chọn `cap` theo độ trễ: muốn mỗi phần tử chờ không quá $W_{\max}$ thì `cap` không nên vượt $W_{\max} / \mathrm{period}$.

### 6.3. Tốc độ dao động

Hai bên có cùng tốc độ trung bình vẫn có thể phải chờ nhau. Producer chờ khi nó làm xong một phần tử ngắn trong lúc consumer đang ở một phần tử dài. Consumer chờ trong trường hợp ngược lại. Hàng lớn hơn hấp thụ các đợt chênh lệch đó.

Phần `fluct` của lab ở mục 6.1 đo điều này với 20000 phần tử mỗi lần chạy. Với thời gian mũ, mỗi lần chạy dùng một seed riêng, và cùng một dãy thời gian được dùng cho mọi `cap`. Bảng ghi trung vị của 5 lần chạy. Cột Mũ / cố định tính từ trung vị chưa làm tròn trong Output:

<div align="center">

| `cap` | Cố định (phần tử/s) | Mũ (phần tử/s) | Mũ / cố định | Mô hình (cap + 2) / (cap + 3) |
|---:|---:|---:|---:|---:|
| 1 | 19880 | 14600 | 0.732 | 0.750 |
| 2 | 19890 | 15550 | 0.782 | 0.800 |
| 4 | 19880 | 16900 | 0.850 | 0.857 |
| 16 | 19890 | 18800 | 0.947 | 0.947 |
| 64 | 19890 | 19600 | 0.984 | 0.985 |
| 256 | 19890 | 19800 | 0.994 | 0.996 |

</div>

Với thời gian cố định, mọi `cap` đều đạt khoảng 19880-19890 phần tử/s: hai bên chạy đều nhau, nên một ô là đủ. Với thời gian mũ, throughput tăng theo `cap`. Ở `cap` = 1, một lần chạy kéo dài khoảng 20000 / 14600 = 1.37 s. Trong đó mỗi bên chờ khoảng 6800-6900 lần và bị chặn khoảng 363 ms, tức 26%. Ở `cap` = 16, mỗi bên chỉ chờ khoảng 1060 lần.

Cột mô hình là mô hình của người viết, được kiểm bằng số đo. Gọi n là số phần tử đã làm ra mà chưa xử lý xong: phần tử trong hàng, phần tử consumer đang xử lý, và phần tử producer đang cầm khi bị chặn. n đi từ 0 tới cap + 2. Producer làm xong một phần tử thì n tăng 1, consumer xử lý xong thì n giảm 1.

Thời gian mũ không có trí nhớ (memoryless): phần việc còn lại của một phần tử không phụ thuộc nó đã chạy bao lâu. Vì vậy bước kế tiếp của n chỉ phụ thuộc n hiện tại, và n là một quá trình sinh-tử (birth-death process) với tốc độ tăng λ và tốc độ giảm μ. Ở trạng thái ổn định, số lần n đi từ n lên n + 1 bằng số lần đi từ n + 1 xuống n:

$$
p(n)\,\lambda = p(n+1)\,\mu
$$

Hai bên có cùng trung bình nên λ = μ, và p(n) = p(n + 1). Vậy cap + 3 trạng thái có cùng xác suất 1 / (cap + 3). Với thời gian cố định hay phân phối khác, bước kế tiếp còn phụ thuộc phần tử đang làm đã chạy bao lâu, nên mô hình này không dùng được. Consumer chỉ rảnh khi n = 0, nên:

$$
\frac{\text{throughput}_{\text{exp}}}{\text{throughput}_{\text{fixed}}} = 1 - \frac{1}{\mathrm{cap} + 3} = \frac{\mathrm{cap} + 2}{\mathrm{cap} + 3}
$$

Tính từ trung vị trong Output, số đo thấp hơn mô hình 2.3% ở `cap` = 1, 2.2% ở `cap` = 2 và 0.9% ở `cap` = 4. Ở `cap` = 1, phần thiếu đó là khoảng 32 ms trong mỗi lần chạy 1.37 s. Ở các `cap` nhỏ, mỗi lần chặn tốn thêm một lần đánh thức. Refill trung bình ở `cap` = 1 của mục 6.2 là 5.75 µs, và khoảng 6800-6900 lần chờ nhân 5.75 µs là khoảng 39-40 ms. Hai con số cùng bậc, nhưng chưa có đối chứng tách riêng phần này. Mô hình cũng khớp thời gian consumer bị chặn: ở `cap` = 1, consumer bị chặn khoảng 363 ms trong 1.37 s, tức 26%, còn mô hình cho 1 / (1 + 3) = 25%.

Vậy `cap` nhỏ đủ cho hai bên đều tốc độ, còn hai bên dao động cần `cap` lớn hơn. Với thời gian mũ, `cap` = 16 đạt 94.7% throughput của trường hợp không dao động, `cap` = 64 đạt 98.4%.

## 7. Cách chờ

### 7.1. Bốn cách chờ

Thread không có việc có bốn cách chờ việc tới:

- **Spin.** Đọc lại một biến trong vòng lặp, không ngủ.
- **Polling ngắn.** Ngủ một khoảng ngắn rồi nhìn lại. `wait_for(100 µs)` khi không ai notify cũng là polling.
- **Polling dài.** Như trên, với khoảng 100 ms.
- **Condvar.** Ngủ trong `wait` cho tới khi bên kia notify.

Chương trình dưới đây đo cái giá của từng cách. Thread chờ ghim vào CPU 4, thread gửi việc ghim vào CPU 2, trên hai core vật lý khác nhau. Đầu vào duy nhất đổi giữa các biến thể là cách chờ. `spin` đọc lại một bộ đếm atomic. `poll_100us` lặp `cv.wait_for(lock, 100us)` mà không ai notify. `poll_100ms` lặp `sleep_for(100ms)`. `cv` chờ trong `cv.wait`, còn bên gửi tăng bộ đếm khi giữ mutex rồi gọi `notify_one`. Hai biến thể kiểm soát đổi thêm một đầu vào. `poll_100us_slack1` đặt timer slack của thread chờ về 1 ns bằng `prctl(PR_SET_TIMERSLACK, 1)`. `cv_busy` cho một thread `SCHED_IDLE` chạy vòng lặp bận trên CPU 4 trong lúc gửi việc. Mỗi lần chạy có hai pha. Pha nghỉ kéo dài 2 s không có việc, đo CPU mà thread chờ tiêu và chu kỳ giữa hai lần kiểm. Pha trễ gửi 300 phần tử cách nhau ngẫu nhiên 1-20 ms, và đo từ lúc gửi tới lúc thread chờ thấy. Ở cả hai pha, lab đếm số lần CPU 4 vào từng trạng thái nghỉ (C-state), đọc từ sysfs. CPU này có các trạng thái nghỉ C1E, C6 và C10: số càng lớn thì càng tiết kiệm điện và thoát ra càng lâu. Output in độ trễ thoát (exit latency) sysfs ghi cho chúng, 1, 140 và 310 µs, tức thời gian tối đa để CPU chạy lại lệnh đầu tiên sau khi thức ([cpuidle.rst, dòng 133-145](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst?plain=1#L133-L145)). Note về trạng thái nghỉ của CPU sẽ nằm ở `os/linux/cpuidle/`. Mỗi biến thể chạy 5 lần:

<details>
<summary>Code (wait_cost.cpp)</summary>

```cpp
// Four ways one consumer thread waits for work: what the wait costs while
// idle and how late the consumer notices work posted at random times.
// The only input that changes between variants is how the waiter waits:
//   spin               re-read an atomic counter in a loop, never sleep
//   poll_100us         cv.wait_for(lock, 100 us) in a loop, nobody notifies
//   poll_100us_slack1  the same, after prctl(PR_SET_TIMERSLACK, 1)
//   poll_100ms         sleep_for(100 ms) in a loop
//   cv                 cv.wait(lock, pred), the poster calls notify_one
//   cv_busy            cv, plus a SCHED_IDLE spinner on the waiter's CPU
//                      during the delay phase only, so that CPU never idles
// Waiter on CPU 4, poster on CPU 2 (separate physical P-cores).
// Idle phase: nothing is posted for 2 s, then item 0 ends the phase.
//   CPU time, checks (loop iterations or wait returns), context switches of
//   the waiter, and how often CPU 4 entered each idle state.
// Delay phase: items 1..300 posted with random gaps of 1-20 ms (seed = run).
//   delay = steady_clock time the waiter noticed - time the item was posted.
//   worst_rq_wait_us: of the slowest item, how long the waiter was runnable
//   but not running (schedstat run_delay, read by the poster before the post
//   and by the waiter after noticing; the kernel adds a runnable stretch when
//   the thread gets the CPU, so a stretch that began before the post counts
//   whole); rq_wait_ms: the same over the whole phase.
//   cv variants: the idle state CPU 4 woke from for each item. cpuidle
//   counts an idle period when it ends, so if exactly one period ended
//   between the waiter blocking and noticing the item, the wake-up came out
//   of that state; "multi" = more than one period, "none" = no idle period
//   (the CPU was running something). Count and median delay per class.
//
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread wait_cost.cpp -o wait_cost
// Run:   ./wait_cost <variant> <run>

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono;

enum class mode { spin, poll_100us, poll_100ms, cv };

static const int waiter_cpu = 4;
static const int poster_cpu = 2;
static const int items = 300;

static std::mutex mtx;
static std::condition_variable cond;
static std::atomic<int> posted{0};
static std::atomic<int> seen{0};
static std::vector<long long> post_ns(items + 1), seen_ns(items + 1);
static std::vector<long long> rq_before(items + 1), rq_after(items + 1);
static std::vector<int> wake_from(items + 1);

static long long now_ns() {
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static double thread_cpu_ms() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
        std::fprintf(stderr, "pin to cpu %d failed\n", cpu);
        _exit(2);
    }
}

static long long read_num(int fd, int field) {
    char buf[128];
    ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return -1;
    buf[n] = 0;
    long long v[3] = {0, 0, 0};
    std::sscanf(buf, "%lld %lld %lld", &v[0], &v[1], &v[2]);
    return v[field];
}

// Time a thread spent runnable but waiting for a CPU, in ns: the second
// field of its schedstat file.
static long long run_delay(int fd) { return read_num(fd, 1); }

// Entry counts of every idle state of one CPU (cpuidle sysfs).
struct idle_states {
    std::vector<std::string> names;
    std::vector<int> fds;

    explicit idle_states(int cpu) {
        for (int s = 0;; ++s) {
            std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpuidle/state" +
                              std::to_string(s) + "/";
            int fd = open((dir + "usage").c_str(), O_RDONLY);
            if (fd < 0) break;
            fds.push_back(fd);
            char buf[64] = {0};
            int nfd = open((dir + "name").c_str(), O_RDONLY);
            ssize_t n = read(nfd, buf, sizeof(buf) - 1);
            close(nfd);
            names.push_back(std::string(buf, n > 0 ? n - 1 : 0));
        }
    }
    ~idle_states() {
        for (int fd : fds) close(fd);
    }
    std::vector<long long> usage() const {
        std::vector<long long> u;
        for (int fd : fds) u.push_back(read_num(fd, 0));
        return u;
    }
    std::string delta(const std::vector<long long>& a, const std::vector<long long>& b) const {
        std::string s;
        for (size_t i = 0; i < names.size(); ++i) s += " " + names[i] + "=" + std::to_string(b[i] - a[i]);
        return s;
    }
    // Index of the only idle period that ended between a and b, -1 if none
    // ended, -2 if more than one did.
    int only_period(const std::vector<long long>& a, const std::vector<long long>& b) const {
        long long total = 0;
        int state = -1;
        for (size_t i = 0; i < names.size(); ++i) {
            total += b[i] - a[i];
            if (b[i] > a[i]) state = static_cast<int>(i);
        }
        if (total == 0) return -1;
        return total == 1 ? state : -2;
    }
};

// Blocks until posted > have, waiting the way `m` says. Returns posted.
static int wait_more(mode m, int have, long& checks) {
    int p;
    if (m == mode::spin) {
        while ((p = posted.load(std::memory_order_acquire)) <= have)
            ++checks;
    } else if (m == mode::poll_100us) {
        std::unique_lock<std::mutex> lock(mtx);
        while ((p = posted.load(std::memory_order_acquire)) <= have) {
            cond.wait_for(lock, microseconds(100));
            ++checks;
        }
    } else if (m == mode::poll_100ms) {
        while ((p = posted.load(std::memory_order_acquire)) <= have) {
            std::this_thread::sleep_for(milliseconds(100));
            ++checks;
        }
    } else {
        std::unique_lock<std::mutex> lock(mtx);
        cond.wait(lock, [&] {
            ++checks;
            return posted.load(std::memory_order_acquire) > have;
        });
        p = posted.load(std::memory_order_acquire);
    }
    return p;
}

static void post(mode m, int i) {
    post_ns[i] = now_ns();
    if (m == mode::cv) {
        {
            std::lock_guard<std::mutex> lock(mtx);
            posted.store(i + 1, std::memory_order_release);
        }
        cond.notify_one();
    } else {
        posted.store(i + 1, std::memory_order_release);
    }
}

static void wait_seen(int n) {
    while (seen.load(std::memory_order_acquire) < n)
        std::this_thread::sleep_for(milliseconds(1));
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

struct waiter_stats {
    int cpu_start = -1, cpu_end = -1;
    long tid = 0;
    long slack_ns = 0;
    double wall_ms = 0, cpu_ms = 0;
    long checks = 0, vcsw = 0, ivcsw = 0, delay_ivcsw = 0;
    long long rq_end = 0;
};

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s spin|poll_100us|poll_100us_slack1|poll_100ms|cv|cv_busy <run>\n", argv[0]);
        return 2;
    }
    std::string name = argv[1];
    int run = std::atoi(argv[2]);
    mode m;
    if (name == "spin") m = mode::spin;
    else if (name == "poll_100us" || name == "poll_100us_slack1") m = mode::poll_100us;
    else if (name == "poll_100ms") m = mode::poll_100ms;
    else if (name == "cv" || name == "cv_busy") m = mode::cv;
    else {
        std::fprintf(stderr, "unknown variant %s\n", name.c_str());
        return 2;
    }
    bool slack1 = name == "poll_100us_slack1";
    bool busy = name == "cv_busy";

    // Watchdog: a run that takes over 60 s is a hang; print the state and exit.
    std::atomic<bool> done{false};
    std::thread([&] {
        for (int s = 0; s < 600 && !done.load(); ++s)
            std::this_thread::sleep_for(milliseconds(100));
        if (!done.load()) {
            std::printf("HANG %s run=%d posted=%d seen=%d\n", name.c_str(), run, posted.load(), seen.load());
            std::fflush(stdout);
            _exit(3);
        }
    }).detach();

    pin(poster_cpu);
    int poster_cpu_seen = sched_getcpu();
    idle_states cstates(waiter_cpu);

    waiter_stats ws;
    std::atomic<bool> waiter_ready{false};
    std::thread waiter([&] {
        pin(waiter_cpu);
        if (slack1) prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
        ws.slack_ns = prctl(PR_GET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL);
        ws.tid = syscall(SYS_gettid);
        ws.cpu_start = sched_getcpu();
        int fd = open("/proc/thread-self/schedstat", O_RDONLY);
        rusage r0, r1, r2;
        getrusage(RUSAGE_THREAD, &r0);
        double c0 = thread_cpu_ms();
        long long t0 = now_ns();
        waiter_ready.store(true);
        int have = wait_more(m, 0, ws.checks);
        long long t1 = now_ns();
        ws.cpu_ms = thread_cpu_ms() - c0;
        getrusage(RUSAGE_THREAD, &r1);
        ws.wall_ms = (t1 - t0) / 1e6;
        ws.vcsw = r1.ru_nvcsw - r0.ru_nvcsw;
        ws.ivcsw = r1.ru_nivcsw - r0.ru_nivcsw;
        for (int j = 0; j < have; ++j) seen_ns[j] = t1;
        seen.store(have, std::memory_order_release);
        long delay_checks = 0;
        while (have < items + 1) {
            std::vector<long long> u0;
            if (m == mode::cv) u0 = cstates.usage();
            int p = wait_more(m, have, delay_checks);
            long long t = now_ns();
            long long rq = run_delay(fd);
            int w = m == mode::cv ? cstates.only_period(u0, cstates.usage()) : -1;
            for (int j = have; j < p; ++j) {
                seen_ns[j] = t;
                rq_after[j] = rq;
                wake_from[j] = w;
            }
            have = p;
            seen.store(have, std::memory_order_release);
        }
        getrusage(RUSAGE_THREAD, &r2);
        ws.delay_ivcsw = r2.ru_nivcsw - r1.ru_nivcsw;
        ws.rq_end = run_delay(fd);
        close(fd);
        ws.cpu_end = sched_getcpu();
    });

    while (!waiter_ready.load()) std::this_thread::sleep_for(milliseconds(1));
    std::string stat_path = "/proc/self/task/" + std::to_string(ws.tid) + "/schedstat";
    int waiter_fd = open(stat_path.c_str(), O_RDONLY);
    std::vector<long long> u0 = cstates.usage();
    std::this_thread::sleep_for(seconds(1));
    long long mhz = -1;
    if (m == mode::spin) {
        int ffd = open("/sys/devices/system/cpu/cpu4/cpufreq/scaling_cur_freq", O_RDONLY);
        mhz = read_num(ffd, 0) / 1000;
        close(ffd);
    }
    std::this_thread::sleep_for(seconds(1));
    post(m, 0);
    wait_seen(1);
    std::vector<long long> u1 = cstates.usage();

    std::atomic<bool> stop_spinner{false};
    std::atomic<int> spinner_cpu{-1};
    std::thread spinner;
    double spinner_cpu_ms = 0;
    int spinner_policy = -1;
    if (busy) {
        spinner = std::thread([&] {
            pin(waiter_cpu);
            sched_param sp{};
            if (sched_setscheduler(0, SCHED_IDLE, &sp) != 0) {
                std::fprintf(stderr, "SCHED_IDLE failed\n");
                _exit(2);
            }
            spinner_policy = sched_getscheduler(0);
            double c0 = thread_cpu_ms();
            spinner_cpu.store(sched_getcpu());
            while (!stop_spinner.load(std::memory_order_relaxed)) {
            }
            spinner_cpu_ms = thread_cpu_ms() - c0;
        });
        while (spinner_cpu.load() < 0) std::this_thread::sleep_for(milliseconds(1));
    }

    std::vector<long long> u2 = cstates.usage();
    long long rq_start = run_delay(waiter_fd);
    std::mt19937 rng(run);
    std::uniform_int_distribution<int> gap_us(1000, 20000);
    long long d0 = now_ns();
    for (int i = 1; i <= items; ++i) {
        std::this_thread::sleep_for(microseconds(gap_us(rng)));
        rq_before[i] = run_delay(waiter_fd);
        post(m, i);
    }
    wait_seen(items + 1);
    long long d1 = now_ns();
    std::vector<long long> u3 = cstates.usage();
    if (busy) {
        stop_spinner.store(true);
        spinner.join();
    }
    waiter.join();
    close(waiter_fd);
    done.store(true);

    std::vector<double> all;
    std::vector<std::vector<double>> by_class(cstates.names.size() + 2);
    int worst = 1;
    for (int i = 1; i <= items; ++i) {
        double us = (seen_ns[i] - post_ns[i]) / 1e3;
        all.push_back(us);
        by_class[wake_from[i] + 2].push_back(us);
        if (seen_ns[i] - post_ns[i] > seen_ns[worst] - post_ns[worst]) worst = i;
    }
    std::vector<double> sorted = all;
    std::sort(sorted.begin(), sorted.end());
    double p90 = sorted[(9 * sorted.size() + 9) / 10 - 1];

    char period[32] = "-";
    if (m == mode::poll_100us || m == mode::poll_100ms)
        std::snprintf(period, sizeof(period), "%.1f", ws.wall_ms * 1e3 / ws.checks);
    std::printf("idle  %-17s run=%d waiter_cpu=%d/%d poster_cpu=%d slack_ns=%ld idle_ms=%.1f cpu_ms=%.1f "
                "checks=%ld period_us=%s vcsw=%ld ivcsw=%ld",
                name.c_str(), run, ws.cpu_start, ws.cpu_end, poster_cpu_seen, ws.slack_ns, ws.wall_ms, ws.cpu_ms,
                ws.checks, period, ws.vcsw, ws.ivcsw);
    if (m == mode::spin) std::printf(" cpu4_mhz=%lld", mhz);
    std::printf(" cpu4_entries:%s\n", cstates.delta(u0, u1).c_str());

    std::printf("delay %-17s run=%d items=%d phase_ms=%.0f min_us=%.1f med_us=%.1f p90_us=%.1f max_us=%.1f "
                "worst_item=%d worst_rq_wait_us=%.1f rq_wait_ms=%.2f ivcsw=%ld cpu4_entries:%s",
                name.c_str(), run, items, (d1 - d0) / 1e6, sorted.front(), median(all), p90, sorted.back(),
                worst, (rq_after[worst] - rq_before[worst]) / 1e3, (ws.rq_end - rq_start) / 1e6, ws.delay_ivcsw,
                cstates.delta(u2, u3).c_str());
    if (m == mode::cv) {
        std::printf(" wake_from:");
        for (size_t c = 0; c < by_class.size(); ++c) {
            if (by_class[c].empty()) continue;
            std::string label;
            if (c == 0)
                label = "multi";
            else if (c == 1)
                label = "none";
            else
                label = cstates.names[c - 2];
            std::printf(" %s_items=%zu %s_med_us=%.1f", label.c_str(), by_class[c].size(), label.c_str(),
                        median(by_class[c]));
        }
    }
    if (busy)
        std::printf(" spinner_cpu=%d spinner_policy=%s spinner_cpu_ms=%.0f", spinner_cpu.load(),
                    spinner_policy == SCHED_IDLE ? "SCHED_IDLE" : "other", spinner_cpu_ms);
    std::printf("\n");
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs every wait_cost variant 5 times, round-robin, each run under the shared
# lab lock, prints the conditions and appends the run lines to runs.txt.
set -u
lock=${LOCK:-/tmp/lab.lock}
variants="spin poll_100us poll_100us_slack1 poll_100ms cv cv_busy"
echo "AC online: $(cat /sys/class/power_supply/AC/online)"
for c in 2 4; do
    f=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c}: governor $(cat "${f}/cpufreq/scaling_governor"), EPP $(cat "${f}/cpufreq/energy_performance_preference"), core siblings $(cat "${f}/topology/thread_siblings_list")"
done
echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
line="cpu4 idle states (exit latency/target residency):"
for s in /sys/devices/system/cpu/cpu4/cpuidle/state*; do
    line="${line} $(cat "${s}/name") $(cat "${s}/latency")/$(cat "${s}/residency") us,"
done
echo "${line%,}"
echo "load before: $(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
for run in 1 2 3 4 5; do
    for v in ${variants}; do
        flock "${lock}" ./wait_cost "${v}" "${run}" | tee -a runs.txt
    done
done
echo "load after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the run lines of wait_cost from runs.txt and prints, per variant and
# phase, the number of runs and the median and min-max over runs of each value.
# For the cv variants it prints the same for each wake_from class (a class
# missing from a run is counted as "k of n runs").
# For the polling variants it also compares the delay with a uniform
# distribution on [0, period]: median/period 0.50 and p90/period 0.90.
# Run: python3 sum.py runs.txt
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    f = line.split()
    if len(f) < 3 or f[0] not in ("idle", "delay"):
        continue
    vals = {}
    for kv in f[2:]:
        if "=" not in kv:
            continue
        k, v = kv.split("=", 1)
        try:
            vals[k] = float(v)
        except ValueError:
            pass
    runs.setdefault(f[1], {}).setdefault(f[0], []).append(vals)

keys = {
    "idle": ["idle_ms", "cpu_ms", "checks", "period_us", "vcsw", "ivcsw", "cpu4_mhz", "POLL", "C1E", "C6", "C10"],
    "delay": ["min_us", "med_us", "p90_us", "max_us", "worst_rq_wait_us", "rq_wait_ms", "ivcsw", "POLL", "C1E", "C6", "C10"],
}


def fmt(x):
    if abs(x) >= 1e6:
        return "%.3g" % x
    if x == int(x):
        return "%d" % x
    return "%.1f" % x


for v, phases in runs.items():
    for ph in ("idle", "delay"):
        rows = phases.get(ph, [])
        parts = []
        for k in keys[ph]:
            xs = [r[k] for r in rows if k in r]
            if len(xs) != len(rows) or not xs:
                continue
            parts.append("%s %s [%s-%s]" % (k, fmt(statistics.median(xs)), fmt(min(xs)), fmt(max(xs))))
        print("%-17s %-5s runs=%d  %s" % (v, ph, len(rows), ", ".join(parts)))
    idle, delay = phases.get("idle", []), phases.get("delay", [])
    classes = []
    for r in delay:
        for k in r:
            c = k.rsplit("_items", 1)[0]
            if k.endswith("_items") and c not in classes:
                classes.append(c)
    parts = []
    for c in classes:
        n = [r[c + "_items"] for r in delay if c + "_items" in r]
        med = [r[c + "_med_us"] for r in delay if c + "_items" in r]
        parts.append("%s items %s [%s-%s] med_us %s [%s-%s] (%d of %d runs)" % (
            c, fmt(statistics.median(n)), fmt(min(n)), fmt(max(n)),
            fmt(statistics.median(med)), fmt(min(med)), fmt(max(med)), len(n), len(delay)))
    if parts:
        print("%-17s wake_from: %s" % (v, "; ".join(parts)))
    if idle and "period_us" in idle[0]:
        med = [d["med_us"] / i["period_us"] for i, d in zip(idle, delay)]
        p90 = [d["p90_us"] / i["period_us"] for i, d in zip(idle, delay)]
        print("%-17s uniform check: med/period %.2f [%.2f-%.2f] (uniform 0.50), p90/period %.2f [%.2f-%.2f] (uniform 0.90)"
              % (v, statistics.median(med), min(med), max(med), statistics.median(p90), min(p90), max(p90)))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread wait_cost.cpp -o wait_cost
chmod +x run.sh
./run.sh
# -> AC online: 1
# -> cpu2: governor powersave, EPP balance_performance, core siblings 1-2
# -> cpu4: governor powersave, EPP balance_performance, core siblings 3-4
# -> no_turbo: 0
# -> cpu4 idle states (exit latency/target residency): POLL 0/0 us, C1E 1/1 us, C6 140/420 us, C10 310/930 us
# -> load before: 2.16 2.79 2.78
# -> idle  spin              run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.4 cpu_ms=2001.4 checks=8036276771 period_us=- vcsw=0 ivcsw=7 cpu4_mhz=4300 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0
# -> delay spin              run=1 items=300 phase_ms=3097 min_us=0.2 med_us=0.2 p90_us=0.3 max_us=1.4 worst_item=152 worst_rq_wait_us=0.0 rq_wait_ms=0.09 ivcsw=13 cpu4_entries: POLL=0 C1E=2 C6=0 C10=0
# -> idle  poll_100us        run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2002.6 cpu_ms=39.7 checks=13126 period_us=152.6 vcsw=13126 ivcsw=0 cpu4_entries: POLL=28 C1E=14783 C6=0 C10=0
# -> delay poll_100us        run=1 items=300 phase_ms=3094 min_us=0.6 med_us=76.2 p90_us=135.7 max_us=209.3 worst_item=50 worst_rq_wait_us=188.7 rq_wait_ms=4.57 ivcsw=0 cpu4_entries: POLL=60 C1E=22794 C6=0 C10=0
# -> idle  poll_100us_slack1 run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=1 idle_ms=2003.9 cpu_ms=58.6 checks=19356 period_us=103.5 vcsw=19356 ivcsw=0 cpu4_entries: POLL=53 C1E=21122 C6=0 C10=0
# -> delay poll_100us_slack1 run=1 items=300 phase_ms=3097 min_us=0.6 med_us=46.9 p90_us=93.8 max_us=1935.4 worst_item=105 worst_rq_wait_us=3245.7 rq_wait_ms=15.72 ivcsw=0 cpu4_entries: POLL=109 C1E=32620 C6=0 C10=0
# -> idle  poll_100ms        run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2003.5 cpu_ms=0.6 checks=20 period_us=100172.8 vcsw=20 ivcsw=0 cpu4_entries: POLL=0 C1E=14 C6=10 C10=168
# -> delay poll_100ms        run=1 items=300 phase_ms=3206 min_us=1058.5 med_us=48725.6 p90_us=89331.6 max_us=99717.0 worst_item=39 worst_rq_wait_us=0.0 rq_wait_ms=0.00 ivcsw=0 cpu4_entries: POLL=1 C1E=115 C6=73 C10=358
# -> idle  cv                run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.4 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=5 C6=6 C10=66
# -> delay cv                run=1 items=300 phase_ms=3136 min_us=5.1 med_us=96.8 p90_us=131.9 max_us=166.2 worst_item=193 worst_rq_wait_us=0.0 rq_wait_ms=0.16 ivcsw=0 cpu4_entries: POLL=0 C1E=29 C6=69 C10=451 wake_from: multi_items=86 multi_med_us=94.4 C10_items=214 C10_med_us=97.9
# -> idle  cv_busy           run=1 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2002.0 cpu_ms=0.1 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=3 C6=23 C10=67
# -> delay cv_busy           run=1 items=300 phase_ms=3106 min_us=3.1 med_us=6.0 p90_us=6.9 max_us=1779.5 worst_item=2 worst_rq_wait_us=1776.8 rq_wait_ms=1.78 ivcsw=0 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0 wake_from: multi_items=1 multi_med_us=11.7 none_items=299 none_med_us=6.0 spinner_cpu=4 spinner_policy=SCHED_IDLE spinner_cpu_ms=3103
# -> idle  spin              run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2002.6 cpu_ms=2002.3 checks=7926380260 period_us=- vcsw=3 ivcsw=13 cpu4_mhz=4263 cpu4_entries: POLL=0 C1E=0 C6=0 C10=3
# -> delay spin              run=2 items=300 phase_ms=3200 min_us=0.2 med_us=0.2 p90_us=0.3 max_us=1.0 worst_item=228 worst_rq_wait_us=0.0 rq_wait_ms=0.10 ivcsw=14 cpu4_entries: POLL=0 C1E=2 C6=0 C10=0
# -> idle  poll_100us        run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.3 cpu_ms=39.6 checks=13068 period_us=153.1 vcsw=13068 ivcsw=0 cpu4_entries: POLL=35 C1E=14702 C6=0 C10=0
# -> delay poll_100us        run=2 items=300 phase_ms=3204 min_us=0.9 med_us=72.9 p90_us=136.9 max_us=2237.2 worst_item=17 worst_rq_wait_us=3541.8 rq_wait_ms=53.29 ivcsw=0 cpu4_entries: POLL=85 C1E=23347 C6=0 C10=0
# -> idle  poll_100us_slack1 run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=1 idle_ms=2001.2 cpu_ms=58.6 checks=19245 period_us=104.0 vcsw=19245 ivcsw=0 cpu4_entries: POLL=51 C1E=20917 C6=0 C10=0
# -> delay poll_100us_slack1 run=2 items=300 phase_ms=3272 min_us=0.6 med_us=48.2 p90_us=92.8 max_us=2223.5 worst_item=200 worst_rq_wait_us=3681.8 rq_wait_ms=111.28 ivcsw=0 cpu4_entries: POLL=139 C1E=32838 C6=1 C10=0
# -> idle  poll_100ms        run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2007.9 cpu_ms=0.4 checks=20 period_us=100397.4 vcsw=20 ivcsw=0 cpu4_entries: POLL=7 C1E=364 C6=162 C10=457
# -> delay poll_100ms        run=2 items=300 phase_ms=3307 min_us=2086.3 med_us=52151.8 p90_us=90254.1 max_us=101300.4 worst_item=10 worst_rq_wait_us=2854.6 rq_wait_ms=2.86 ivcsw=0 cpu4_entries: POLL=3 C1E=287 C6=251 C10=217
# -> idle  cv                run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.2 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=1 C1E=108 C6=18 C10=114
# -> delay cv                run=2 items=300 phase_ms=3239 min_us=4.9 med_us=96.0 p90_us=128.1 max_us=2431.2 worst_item=286 worst_rq_wait_us=2416.7 rq_wait_ms=2.48 ivcsw=0 cpu4_entries: POLL=0 C1E=150 C6=58 C10=407 wake_from: multi_items=74 multi_med_us=89.2 C10_items=226 C10_med_us=97.5
# -> idle  cv_busy           run=2 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2000.8 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=24 C6=54 C10=115
# -> delay cv_busy           run=2 items=300 phase_ms=3204 min_us=3.0 med_us=6.2 p90_us=7.1 max_us=2738.5 worst_item=2 worst_rq_wait_us=2732.2 rq_wait_ms=2.74 ivcsw=0 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0 wake_from: multi_items=1 multi_med_us=13.6 none_items=299 none_med_us=6.2 spinner_cpu=4 spinner_policy=SCHED_IDLE spinner_cpu_ms=3202
# -> idle  spin              run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.6 cpu_ms=2001.5 checks=7859695681 period_us=- vcsw=1 ivcsw=10 cpu4_mhz=4324 cpu4_entries: POLL=0 C1E=0 C6=0 C10=1
# -> delay spin              run=3 items=300 phase_ms=3146 min_us=0.1 med_us=0.2 p90_us=0.3 max_us=1.0 worst_item=136 worst_rq_wait_us=0.0 rq_wait_ms=0.60 ivcsw=25 cpu4_entries: POLL=0 C1E=2 C6=0 C10=0
# -> idle  poll_100us        run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.5 cpu_ms=40.2 checks=13116 period_us=152.6 vcsw=13116 ivcsw=0 cpu4_entries: POLL=45 C1E=14751 C6=0 C10=0
# -> delay poll_100us        run=3 items=300 phase_ms=3142 min_us=0.6 med_us=72.1 p90_us=137.1 max_us=1872.2 worst_item=299 worst_rq_wait_us=2829.1 rq_wait_ms=7.63 ivcsw=0 cpu4_entries: POLL=59 C1E=23145 C6=0 C10=0
# -> idle  poll_100us_slack1 run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=1 idle_ms=2001.3 cpu_ms=58.8 checks=19353 period_us=103.4 vcsw=19353 ivcsw=0 cpu4_entries: POLL=44 C1E=21109 C6=0 C10=0
# -> delay poll_100us_slack1 run=3 items=300 phase_ms=3141 min_us=0.7 med_us=51.1 p90_us=91.7 max_us=2073.9 worst_item=69 worst_rq_wait_us=3868.4 rq_wait_ms=17.01 ivcsw=1 cpu4_entries: POLL=76 C1E=33052 C6=0 C10=0
# -> idle  poll_100ms        run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2003.2 cpu_ms=0.5 checks=20 period_us=100161.9 vcsw=20 ivcsw=0 cpu4_entries: POLL=0 C1E=6 C6=0 C10=61
# -> delay poll_100ms        run=3 items=300 phase_ms=3207 min_us=215.2 med_us=52959.0 p90_us=90892.8 max_us=100257.5 worst_item=248 worst_rq_wait_us=0.0 rq_wait_ms=0.01 ivcsw=0 cpu4_entries: POLL=0 C1E=119 C6=29 C10=136
# -> idle  cv                run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.4 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=2 C6=9 C10=44
# -> delay cv                run=3 items=300 phase_ms=3179 min_us=4.8 med_us=94.2 p90_us=123.2 max_us=820.5 worst_item=123 worst_rq_wait_us=799.4 rq_wait_ms=0.96 ivcsw=0 cpu4_entries: POLL=0 C1E=75 C6=85 C10=528 wake_from: multi_items=153 multi_med_us=95.7 C10_items=147 C10_med_us=93.2
# -> idle  cv_busy           run=3 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.3 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=11 C6=23 C10=174
# -> delay cv_busy           run=3 items=300 phase_ms=3145 min_us=2.7 med_us=6.1 p90_us=7.1 max_us=3976.6 worst_item=2 worst_rq_wait_us=3973.3 rq_wait_ms=3.97 ivcsw=0 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0 wake_from: multi_items=1 multi_med_us=10.6 none_items=299 none_med_us=6.1 spinner_cpu=4 spinner_policy=SCHED_IDLE spinner_cpu_ms=3142
# -> idle  spin              run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.6 cpu_ms=2001.6 checks=7930967846 period_us=- vcsw=0 ivcsw=15 cpu4_mhz=4299 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0
# -> delay spin              run=4 items=300 phase_ms=3225 min_us=0.1 med_us=0.2 p90_us=0.3 max_us=2.4 worst_item=144 worst_rq_wait_us=0.0 rq_wait_ms=0.12 ivcsw=19 cpu4_entries: POLL=0 C1E=2 C6=0 C10=0
# -> idle  poll_100us        run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.3 cpu_ms=39.6 checks=13091 period_us=152.9 vcsw=13091 ivcsw=0 cpu4_entries: POLL=35 C1E=14751 C6=0 C10=0
# -> delay poll_100us        run=4 items=300 phase_ms=3225 min_us=0.6 med_us=81.8 p90_us=137.8 max_us=529.8 worst_item=116 worst_rq_wait_us=708.5 rq_wait_ms=6.85 ivcsw=0 cpu4_entries: POLL=77 C1E=23749 C6=0 C10=0
# -> idle  poll_100us_slack1 run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=1 idle_ms=2002.4 cpu_ms=58.8 checks=19348 period_us=103.5 vcsw=19348 ivcsw=0 cpu4_entries: POLL=53 C1E=21114 C6=0 C10=0
# -> delay poll_100us_slack1 run=4 items=300 phase_ms=3227 min_us=0.6 med_us=54.4 p90_us=87.6 max_us=1226.7 worst_item=146 worst_rq_wait_us=3935.3 rq_wait_ms=15.85 ivcsw=0 cpu4_entries: POLL=78 C1E=33925 C6=0 C10=0
# -> idle  poll_100ms        run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.9 cpu_ms=0.5 checks=20 period_us=100096.1 vcsw=20 ivcsw=0 cpu4_entries: POLL=0 C1E=37 C6=36 C10=216
# -> delay poll_100ms        run=4 items=300 phase_ms=3305 min_us=228.1 med_us=47410.8 p90_us=90965.8 max_us=99485.2 worst_item=162 worst_rq_wait_us=0.0 rq_wait_ms=0.12 ivcsw=0 cpu4_entries: POLL=0 C1E=57 C6=90 C10=481
# -> idle  cv                run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.8 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=4 C1E=41 C6=88 C10=200
# -> delay cv                run=4 items=300 phase_ms=3271 min_us=5.1 med_us=98.3 p90_us=125.8 max_us=168.1 worst_item=109 worst_rq_wait_us=27.5 rq_wait_ms=0.03 ivcsw=0 cpu4_entries: POLL=0 C1E=62 C6=94 C10=587 wake_from: multi_items=200 multi_med_us=98.2 C10_items=100 C10_med_us=98.3
# -> idle  cv_busy           run=4 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.4 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=27 C6=39 C10=191
# -> delay cv_busy           run=4 items=300 phase_ms=3226 min_us=3.1 med_us=6.0 p90_us=6.9 max_us=3468.6 worst_item=2 worst_rq_wait_us=3466.3 rq_wait_ms=3.48 ivcsw=0 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0 wake_from: multi_items=1 multi_med_us=7.8 none_items=299 none_med_us=6.0 spinner_cpu=4 spinner_policy=SCHED_IDLE spinner_cpu_ms=3223
# -> idle  spin              run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.3 cpu_ms=2001.2 checks=7911762616 period_us=- vcsw=0 ivcsw=14 cpu4_mhz=4263 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0
# -> delay spin              run=5 items=300 phase_ms=3247 min_us=0.2 med_us=0.2 p90_us=0.3 max_us=0.8 worst_item=263 worst_rq_wait_us=0.0 rq_wait_ms=0.12 ivcsw=18 cpu4_entries: POLL=0 C1E=0 C6=1 C10=1
# -> idle  poll_100us        run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2002.2 cpu_ms=40.1 checks=13090 period_us=153.0 vcsw=13090 ivcsw=0 cpu4_entries: POLL=34 C1E=14759 C6=0 C10=0
# -> delay poll_100us        run=5 items=300 phase_ms=3248 min_us=1.4 med_us=76.4 p90_us=138.9 max_us=153.8 worst_item=203 worst_rq_wait_us=0.0 rq_wait_ms=2.73 ivcsw=0 cpu4_entries: POLL=69 C1E=23939 C6=0 C10=0
# -> idle  poll_100us_slack1 run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=1 idle_ms=2001.5 cpu_ms=59.2 checks=19322 period_us=103.6 vcsw=19322 ivcsw=0 cpu4_entries: POLL=47 C1E=21116 C6=0 C10=0
# -> delay poll_100us_slack1 run=5 items=300 phase_ms=3249 min_us=1.5 med_us=52.9 p90_us=95.1 max_us=105.8 worst_item=212 worst_rq_wait_us=0.0 rq_wait_ms=2.78 ivcsw=0 cpu4_entries: POLL=106 C1E=34268 C6=0 C10=0
# -> idle  poll_100ms        run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2002.8 cpu_ms=0.6 checks=20 period_us=100141.4 vcsw=20 ivcsw=0 cpu4_entries: POLL=0 C1E=20 C6=35 C10=96
# -> delay poll_100ms        run=5 items=300 phase_ms=3306 min_us=522.9 med_us=49772.1 p90_us=89841.6 max_us=99983.1 worst_item=38 worst_rq_wait_us=0.0 rq_wait_ms=0.00 ivcsw=0 cpu4_entries: POLL=0 C1E=9 C6=26 C10=170
# -> idle  cv                run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.2 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=1 C1E=37 C6=82 C10=125
# -> delay cv                run=5 items=300 phase_ms=3288 min_us=4.9 med_us=94.9 p90_us=125.5 max_us=284.5 worst_item=286 worst_rq_wait_us=246.6 rq_wait_ms=0.29 ivcsw=0 cpu4_entries: POLL=0 C1E=29 C6=67 C10=436 wake_from: multi_items=95 multi_med_us=88.1 C10_items=205 C10_med_us=96.5
# -> idle  cv_busy           run=5 waiter_cpu=4/4 poster_cpu=2 slack_ns=50000 idle_ms=2001.1 cpu_ms=0.0 checks=2 period_us=- vcsw=1 ivcsw=0 cpu4_entries: POLL=0 C1E=11 C6=44 C10=140
# -> delay cv_busy           run=5 items=300 phase_ms=3253 min_us=3.0 med_us=6.0 p90_us=7.2 max_us=1564.0 worst_item=2 worst_rq_wait_us=1558.0 rq_wait_ms=1.57 ivcsw=0 cpu4_entries: POLL=0 C1E=0 C6=0 C10=0 wake_from: multi_items=1 multi_med_us=13.3 none_items=299 none_med_us=6.0 spinner_cpu=4 spinner_policy=SCHED_IDLE spinner_cpu_ms=3250
# -> load after: 2.45 2.71 2.75
python3 -I sum.py runs.txt
# -> spin              idle  runs=5  idle_ms 2001.6 [2001.3-2002.6], cpu_ms 2001.5 [2001.2-2002.3], checks 7.93e+09 [7.86e+09-8.04e+09], vcsw 0 [0-3], ivcsw 13 [7-15], cpu4_mhz 4299 [4263-4324], POLL 0 [0-0], C1E 0 [0-0], C6 0 [0-0], C10 0 [0-3]
# -> spin              delay runs=5  min_us 0.2 [0.1-0.2], med_us 0.2 [0.2-0.2], p90_us 0.3 [0.3-0.3], max_us 1 [0.8-2.4], worst_rq_wait_us 0 [0-0], rq_wait_ms 0.1 [0.1-0.6], ivcsw 18 [13-25], POLL 0 [0-0], C1E 2 [0-2], C6 0 [0-1], C10 0 [0-1]
# -> poll_100us        idle  runs=5  idle_ms 2001.5 [2001.3-2002.6], cpu_ms 39.7 [39.6-40.2], checks 13091 [13068-13126], period_us 152.9 [152.6-153.1], vcsw 13091 [13068-13126], ivcsw 0 [0-0], POLL 35 [28-45], C1E 14751 [14702-14783], C6 0 [0-0], C10 0 [0-0]
# -> poll_100us        delay runs=5  min_us 0.6 [0.6-1.4], med_us 76.2 [72.1-81.8], p90_us 137.1 [135.7-138.9], max_us 529.8 [153.8-2237.2], worst_rq_wait_us 708.5 [0-3541.8], rq_wait_ms 6.8 [2.7-53.3], ivcsw 0 [0-0], POLL 69 [59-85], C1E 23347 [22794-23939], C6 0 [0-0], C10 0 [0-0]
# -> poll_100us        uniform check: med/period 0.50 [0.47-0.53] (uniform 0.50), p90/period 0.90 [0.89-0.91] (uniform 0.90)
# -> poll_100us_slack1 idle  runs=5  idle_ms 2001.5 [2001.2-2003.9], cpu_ms 58.8 [58.6-59.2], checks 19348 [19245-19356], period_us 103.5 [103.4-104], vcsw 19348 [19245-19356], ivcsw 0 [0-0], POLL 51 [44-53], C1E 21114 [20917-21122], C6 0 [0-0], C10 0 [0-0]
# -> poll_100us_slack1 delay runs=5  min_us 0.6 [0.6-1.5], med_us 51.1 [46.9-54.4], p90_us 92.8 [87.6-95.1], max_us 1935.4 [105.8-2223.5], worst_rq_wait_us 3681.8 [0-3935.3], rq_wait_ms 15.8 [2.8-111.3], ivcsw 0 [0-1], POLL 106 [76-139], C1E 33052 [32620-34268], C6 0 [0-1], C10 0 [0-0]
# -> poll_100us_slack1 uniform check: med/period 0.49 [0.45-0.53] (uniform 0.50), p90/period 0.89 [0.85-0.92] (uniform 0.90)
# -> poll_100ms        idle  runs=5  idle_ms 2003.2 [2001.9-2007.9], cpu_ms 0.5 [0.4-0.6], checks 20 [20-20], period_us 100161.9 [100096.1-100397.4], vcsw 20 [20-20], ivcsw 0 [0-0], POLL 0 [0-7], C1E 20 [6-364], C6 35 [0-162], C10 168 [61-457]
# -> poll_100ms        delay runs=5  min_us 522.9 [215.2-2086.3], med_us 49772.1 [47410.8-52959], p90_us 90254.1 [89331.6-90965.8], max_us 99983.1 [99485.2-101300.4], worst_rq_wait_us 0 [0-2854.6], rq_wait_ms 0.0 [0-2.9], ivcsw 0 [0-0], POLL 0 [0-3], C1E 115 [9-287], C6 73 [26-251], C10 217 [136-481]
# -> poll_100ms        uniform check: med/period 0.50 [0.47-0.53] (uniform 0.50), p90/period 0.90 [0.89-0.91] (uniform 0.90)
# -> cv                idle  runs=5  idle_ms 2001.4 [2001.2-2001.8], cpu_ms 0 [0-0], checks 2 [2-2], vcsw 1 [1-1], ivcsw 0 [0-0], POLL 1 [0-4], C1E 37 [2-108], C6 18 [6-88], C10 114 [44-200]
# -> cv                delay runs=5  min_us 4.9 [4.8-5.1], med_us 96 [94.2-98.3], p90_us 125.8 [123.2-131.9], max_us 284.5 [166.2-2431.2], worst_rq_wait_us 246.6 [0-2416.7], rq_wait_ms 0.3 [0.0-2.5], ivcsw 0 [0-0], POLL 0 [0-0], C1E 62 [29-150], C6 69 [58-94], C10 451 [407-587]
# -> cv                wake_from: multi items 95 [74-200] med_us 94.4 [88.1-98.2] (5 of 5 runs); C10 items 205 [100-226] med_us 97.5 [93.2-98.3] (5 of 5 runs)
# -> cv_busy           idle  runs=5  idle_ms 2001.3 [2000.8-2002], cpu_ms 0 [0-0.1], checks 2 [2-2], vcsw 1 [1-1], ivcsw 0 [0-0], POLL 0 [0-0], C1E 11 [3-27], C6 39 [23-54], C10 140 [67-191]
# -> cv_busy           delay runs=5  min_us 3 [2.7-3.1], med_us 6 [6-6.2], p90_us 7.1 [6.9-7.2], max_us 2738.5 [1564-3976.6], worst_rq_wait_us 2732.2 [1558-3973.3], rq_wait_ms 2.7 [1.6-4.0], ivcsw 0 [0-0], POLL 0 [0-0], C1E 0 [0-0], C6 0 [0-0], C10 0 [0-0]
# -> cv_busy           wake_from: multi items 1 [1-1] med_us 11.7 [7.8-13.6] (5 of 5 runs); none items 299 [299-299] med_us 6 [6-6.2] (5 of 5 runs)
```

</details>

Trung vị của 5 lần chạy:

<div align="center">

| Cách chờ | CPU trong 2 s nghỉ (ms) | Chu kỳ kiểm (µs) | Trễ trung vị (µs) | Trễ p90 (µs) |
|:---|---:|---:|---:|---:|
| `spin` | 2001.5 | - | 0.2 | 0.3 |
| `poll_100us` | 39.7 | 152.9 | 76.2 | 137 |
| `poll_100us_slack1` | 58.8 | 103.5 | 51.1 | 92.8 |
| `poll_100ms` | 0.5 | 100200 | 49800 | 90300 |
| `cv` | 0.0 | - | 96.0 | 126 |
| `cv_busy` | 0.0 | - | 6.0 | 7.1 |

</div>

- **Spin nhanh nhất nhưng giữ trọn một CPU.** Thread chờ tiêu 2001.5 ms CPU trong 2 s nghỉ. Trong 2 s đó, CPU 4 vào C10 trung vị 0 lần, nhiều nhất 3 lần trong một lần chạy. Trong pha trễ, nó vào C1E trung vị 2 lần. Lab này không tách trễ 0.2 µs. [mesi.md mục 5.1](../../memory/cache/coherence/mesi/mesi.md) đo trên cùng máy hai phần có thể nằm trong đó: một lần đọc line vừa bị P-core khác ghi tốn 65.8 ns, và một lần gọi đồng hồ tốn 13 ns.
- **Polling trễ phân bố đều trên một chu kỳ.** Phần tử tới vào lúc ngẫu nhiên, nên phải chờ tới lần kiểm kế tiếp. Trễ trung vị chia chu kỳ là 0.50, p90 chia chu kỳ là 0.90, đúng như phân phối đều. Mỗi lần kiểm tốn khoảng 3 µs CPU: 39.7 ms chia cho 13091 lần kiểm. Chu kỳ ngắn thì trễ ít nhưng tốn CPU. Chu kỳ 100 ms gần như không tốn CPU, nhưng trễ trung vị là 49.8 ms.
- **Chu kỳ là 152.9 µs, không phải 100 µs.** Kernel được phép cho timer của `wait_for` nổ muộn tối đa một khoảng gọi là timer slack, mặc định 50 µs ([condition_variable.md mục 9.2](../condition_variable/condition_variable.md)). `poll_100us_slack1` đặt slack về 1 ns, và chu kỳ còn 103.5 µs. Chênh lệch 152.9 - 103.5 = 49.4 µs chính là slack. Phần 103.5 - 100 = 3.5 µs còn lại là đường thức dậy, lab không tách nhỏ hơn.
- **Condvar không tốn CPU, nhưng thức chậm khi CPU đang nghỉ sâu.** Trễ trung vị là 96.0 µs. Giả thuyết là lúc phần tử tới, CPU 4 đang ở trạng thái nghỉ sâu, và đánh thức thread phải đưa CPU ra khỏi trạng thái đó. Bằng chứng thứ nhất: với mỗi phần tử, lab đọc bộ đếm trạng thái nghỉ của CPU 4 trước khi thread chờ ngủ và sau khi nó thấy phần tử. Ở trung vị 205 trong 300 phần tử mỗi lần chạy, đúng một lần nghỉ kết thúc giữa hai lần đọc đó, tức thread được đánh thức từ chính lần nghỉ đó. Lần nghỉ đó luôn là C10, và trễ trung vị của 205 phần tử này là 97.5 µs. Bằng chứng thứ hai: `cv_busy` giữ CPU 4 bận, nên CPU 4 không vào trạng thái nghỉ nào, và trễ trung vị còn 6.0 µs. Vậy khoảng 96.0 - 6.0 = 90 µs là thời gian đánh thức CPU 4 khỏi trạng thái nghỉ.

Độ trễ thoát 310 µs của C10 là giá trị tối đa, nên lớn hơn 90 µs đo được. Lab không tách 90 µs đó thành thời gian ra khỏi C10 và phần còn lại của đường thức dậy.

Polling 100 µs có trễ trung vị thấp hơn condvar (76.2 so với 96.0 µs), vì nó thức mỗi 152.9 µs và giữ CPU 4 ở trạng thái nghỉ nông C1E. Trong pha trễ, CPU 4 vào C1E 23347 lần và không vào C6 hay C10 lần nào. Cái giá là 39.7 ms CPU trong mỗi 2 s không có việc, khoảng 2% một CPU. Condvar là mặc định: không tốn CPU khi chờ, và thức sau 6.0 µs (trung vị) khi CPU đang bận. Spin chỉ hợp khi có CPU dành riêng và thời gian chờ ngắn hơn đường thức của condvar: 6.0 µs khi CPU đang bận, 96.0 µs khi CPU đang nghỉ sâu. Polling hợp khi điều đang chờ không có ai notify, như dung lượng đĩa ở mục 9.2.

### 7.2. Polling ở producer

Producer thấy hàng đầy. Nếu nó ngủ T rồi mới nhìn lại thay vì chờ trên `not_full`, consumer lấy hết hàng trong thời gian ngắn rồi ngồi chờ tới lần producer nhìn lại. Mỗi lần ngủ T, hàng chỉ được đổ đầy một lần. Vì vậy, không tính lô đầu được đẩy trước lần ngủ đầu tiên, throughput không vượt $\mathrm{cap} / T$, dù consumer nhanh cỡ nào.

Chương trình dưới đây có một producer trên CPU 2 và C = 4 consumer trên CPU 4, 6, 8 và 10, trên năm core vật lý khác nhau. Consumer xử lý mỗi phần tử 20 µs ngoài khóa, nên bốn consumer làm được tối đa 4 / 20 µs = 200000 phần tử/s. Đầu vào duy nhất đổi là cách producer chờ khi hàng đầy. `poll` unlock, gọi `sleep_for(T)` rồi nhìn lại. `cv` chờ bằng `while (count == cap) not_full.wait(lk)`. `poll` chạy với (`cap`, T) là (200, 100 ms), (100, 100 ms) và (200, 50 ms), mỗi lần 30 hay 60 lô. `cv` chạy với `cap` = 200 và 400000 phần tử. Mỗi cấu hình chạy 5 lần:

<details>
<summary>Code (poll_producer.cpp)</summary>

```cpp
// poll_producer.cpp: a producer that polls a full queue with sleep_for(T) is capped at about cap / T
// items/s however fast the consumers are; a producer that waits on not_full has no such cap.
//   poll cap T_ms N run when the queue is full: unlock, sleep_for(T), look again
//   cv   cap 0    N run when the queue is full: while (count == cap) not_full.wait(lk)
// One mutex, a ring buffer of capacity cap, C = 4 consumers that wait on not_empty in a while loop
// and spin 20 us per item outside the lock. Producer pinned to CPU 2, consumers to CPUs 4 6 8 10
// (five different physical cores). The consumers are the same in both variants.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread poll_producer.cpp -o poll_producer
// Run:   ./poll_producer poll 200 100 6000 1   (run.sh runs every configuration)
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

const int consumers = 4;
const long work_ns = 20000;
const int producer_cpu = 2;
const int consumer_cpus[consumers] = {4, 6, 8, 10};

static long now_ns() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static void spin_ns(long ns) {
    long end = now_ns() + ns;
    while (now_ns() < end) {
    }
}

// ns this thread has spent runnable but waiting for a CPU (second field of schedstat)
static long runq_wait_ns() {
    std::ifstream f("/proc/thread-self/schedstat");
    long on_cpu = 0, waiting = 0;
    f >> on_cpu >> waiting;
    return waiting;
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::printf("cannot pin to cpu %d\n", cpu);
        _exit(1);
    }
}

struct ring_queue {
    explicit ring_queue(int c) : cap(c), buf(c) {}

    std::mutex mtx;
    std::condition_variable not_full, not_empty;
    int cap;
    std::vector<long> buf;
    int head = 0, count = 0;
    bool closed = false;

    void put(long v) {  // caller holds mtx and count < cap
        buf[(head + count) % cap] = v;
        count++;
    }
};

struct consumer_stat {
    long items = 0;
    long wait_ns = 0;          // time inside the not_empty wait loop, for waits that got an item
    long last_wait_start = 0;  // start of the final wait (ended by close)
    long last_done = 0;        // when the work of its last item ended
    long pop_ns = 0;           // lock, take, notify and unlock, without the not_empty wait
    long runq_ns = 0;
    int cpu = -1;
};

static std::atomic<long> popped{0};
static std::atomic<bool> go{false};

static void consumer(ring_queue& q, consumer_stat& st, int cpu) {
    pin(cpu);
    while (!go.load())
        std::this_thread::yield();
    long runq0 = runq_wait_ns();
    for (;;) {
        long v;
        long tb = now_ns(), waited = 0;
        {
            std::unique_lock<std::mutex> lk(q.mtx);
            long t0 = now_ns();
            while (q.count == 0 && !q.closed)
                q.not_empty.wait(lk);
            if (q.count == 0) {
                st.last_wait_start = t0;
                break;
            }
            waited = now_ns() - t0;
            st.wait_ns += waited;
            v = q.buf[q.head];
            q.head = (q.head + 1) % q.cap;
            q.count--;
            q.not_full.notify_one();
        }
        st.pop_ns += now_ns() - tb - waited;
        (void)v;
        spin_ns(work_ns);
        st.items++;
        st.last_done = now_ns();
        popped.fetch_add(1);
    }
    st.runq_ns = runq_wait_ns() - runq0;
    st.cpu = sched_getcpu();
}

int main(int argc, char** argv) {
    if (argc != 6) {
        std::printf("usage: %s poll|cv cap T_ms N run\n", argv[0]);
        return 2;
    }
    std::string mode = argv[1];
    bool poll = mode == "poll";
    int cap = std::atoi(argv[2]);
    long t_ms = std::atol(argv[3]);
    long n = std::atol(argv[4]);
    int run = std::atoi(argv[5]);

    ring_queue q(cap);
    std::vector<consumer_stat> st(consumers);
    std::vector<std::thread> threads;
    for (int i = 0; i < consumers; i++)
        threads.emplace_back(consumer, std::ref(q), std::ref(st[i]), consumer_cpus[i]);

    // the watchdog exits the process if no item is popped for 5 s
    std::atomic<long> pushed{0};
    std::atomic<bool> done{false};
    std::thread watchdog([&] {
        long last = -1;
        for (;;) {
            for (int i = 0; i < 50 && !done.load(); i++)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (done.load())
                return;
            long p = popped.load();
            if (p == last) {
                std::printf("HANG %s cap %d run %d: pushed %ld, popped %ld, no progress for 5 s\n",
                            mode.c_str(), cap, run, pushed.load(), p);
                std::fflush(stdout);
                _exit(1);
            }
            last = p;
        }
    });

    pin(producer_cpu);
    long polls = 0, sleep_ns = 0, sleep_max = 0;
    long full_waits = 0, full_wait_ns = 0;
    int queue_at_wake_max = 0;
    long pushed_before_last_sleep = 0, active_before_last_sleep = 0, active_ns = 0;
    long first_batch = 0, first_sleep = 0;
    long runq0 = runq_wait_ns();
    long t_start = now_ns();
    long seg_start = t_start;
    go.store(true);
    for (long i = 0; i < n; i++) {
        std::unique_lock<std::mutex> lk(q.mtx);
        if (poll) {
            while (q.count == q.cap) {
                lk.unlock();
                long t0 = now_ns();
                active_ns += t0 - seg_start;
                pushed_before_last_sleep = i;
                if (polls == 0) {
                    first_batch = i;
                    first_sleep = t0;
                }
                active_before_last_sleep = active_ns;
                std::this_thread::sleep_for(std::chrono::milliseconds(t_ms));
                long t1 = now_ns();
                polls++;
                sleep_ns += t1 - t0;
                sleep_max = std::max(sleep_max, t1 - t0);
                seg_start = t1;
                lk.lock();
                queue_at_wake_max = std::max(queue_at_wake_max, q.count);
            }
        } else if (q.count == q.cap) {
            long t0 = now_ns();
            while (q.count == q.cap) {
                full_waits++;
                q.not_full.wait(lk);
            }
            full_wait_ns += now_ns() - t0;
        }
        q.put(i);
        pushed.store(i + 1);
        q.not_empty.notify_one();
    }
    long t_last_push = now_ns();
    long producer_runq = runq_wait_ns() - runq0;
    int producer_ran_on = sched_getcpu();
    {
        std::lock_guard<std::mutex> lk(q.mtx);
        q.closed = true;
    }
    q.not_empty.notify_all();
    for (auto& t : threads)
        t.join();
    done.store(true);
    watchdog.join();

    long t_end = 0, items = 0, idle_ns = 0, pop_ns = 0, consumer_runq = 0;
    for (auto& s : st)
        t_end = std::max(t_end, s.last_done);
    std::string cpus;
    for (auto& s : st) {
        items += s.items;
        pop_ns += s.pop_ns;
        consumer_runq += s.runq_ns;
        idle_ns += s.wait_ns + std::max(0L, t_end - std::max(s.last_wait_start, t_start));
        cpus += " " + std::to_string(s.cpu);
    }
    if (items != n) {
        std::printf("ERROR: pushed %ld, popped %ld\n", n, items);
        return 1;
    }
    double wall = (t_end - t_start) / 1e9;
    double thr = n / wall;
    double idle = 100.0 * idle_ns / (consumers * (t_end - t_start));
    double busy_us = (consumers * double(t_end - t_start) - idle_ns) / n / 1e3;
    std::printf("%s cap %d T %ld ms run %d: producer cpu %d, consumer cpus%s, items %ld, wall %.3f s, "
                "throughput %.1f items/s, ",
                mode.c_str(), cap, t_ms, run, producer_ran_on, cpus.c_str(), n, wall, thr);
    if (poll) {
        double s_ms = sleep_ns / 1e6 / polls;
        double refill_ms = active_before_last_sleep / 1e6 / polls;
        double per_refill = double(pushed_before_last_sleep) / polls;
        double tail_ms = (t_end - t_last_push) / 1e6;  // last push to end of last item
        std::printf("cap/T %.1f items/s, polls %ld, sleep %.3f ms/poll, sleep max %.3f ms, "
                    "refill %.3f ms, items/refill %.1f, refined %.1f items/s, queue at wake max %d items, "
                    "first batch %ld items, steady throughput %.1f items/s, tail %.3f ms, ",
                    cap * 1000.0 / t_ms, polls, s_ms, sleep_max / 1e6, refill_ms, per_refill,
                    per_refill / ((s_ms + refill_ms) / 1e3), queue_at_wake_max, first_batch,
                    (n - first_batch) / ((t_end - first_sleep) / 1e9), tail_ms);
    } else {
        std::printf("consumer limit C/work %.1f items/s, refined C/busy %.1f items/s, "
                    "producer full waits %ld, producer waiting %.1f %%, ",
                    consumers * 1e9 / work_ns, consumers / (busy_us / 1e6), full_waits,
                    100.0 * full_wait_ns / (t_end - t_start));
    }
    std::printf("consumer idle %.2f %%, consumer busy %.2f us/item, pop %.2f us/item, "
                "producer runq %.1f ms, consumer runq %.1f ms\n",
                idle, busy_us, pop_ns / 1e3 / n, producer_runq / 1e6, consumer_runq / 1e6);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: every timed configuration of poll_producer.cpp, 5 runs each, configurations interleaved.
# N is chosen so that a poll run lasts about 3 s (30 periods of T); the cv run lasts about 2 s.
# Each run takes the shared lock. Run lines go to stdout and to runs.txt.
# Usage: ./run.sh   (after building ./poll_producer)
set -euo pipefail
lock=${LOCK:-/tmp/lab.lock}
runs=5
cond() {
    echo "AC online $(cat /sys/class/power_supply/AC/online), no_turbo $(cat /sys/devices/system/cpu/intel_pstate/no_turbo), loadavg $(cut -d' ' -f1-3 /proc/loadavg)"
}
for c in 2 4 6 8 10; do
    p=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c}: governor $(cat "${p}/cpufreq/scaling_governor"), EPP $(cat "${p}/cpufreq/energy_performance_preference"), core siblings $(cat "${p}/topology/thread_siblings_list")"
done
echo "timer slack $(cat /proc/self/timerslack_ns) ns"
echo "before: $(cond)"
: > runs.txt
for r in $(seq 1 "${runs}"); do
    flock "${lock}" ./poll_producer poll 200 100 6000 "${r}" | tee -a runs.txt
    flock "${lock}" ./poll_producer poll 100 100 3000 "${r}" | tee -a runs.txt
    flock "${lock}" ./poll_producer poll 200 50 12000 "${r}" | tee -a runs.txt
    flock "${lock}" ./poll_producer cv 200 0 400000 "${r}" | tee -a runs.txt
done
echo "after: $(cond)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: per configuration of poll_producer.cpp, the number of runs, median and min-max
# of the measured values, next to the simple (cap/T) and the refined predictions.
# Usage: python3 sum.py runs.txt
import re
import statistics
import sys

line_re = re.compile(r"^(poll|cv) cap (\d+) T (\d+) ms run \d+: (.*)$")
field_re = re.compile(r"^(.*?) (-?\d+(?:\.\d+)?)(?: (\S+))?$")
show = ["throughput", "cap/T", "refined", "steady throughput", "consumer limit C/work",
        "refined C/busy", "consumer idle", "consumer busy", "pop", "polls", "sleep", "sleep max",
        "refill", "items/refill", "tail", "producer full waits", "producer waiting", "producer runq",
        "consumer runq"]

groups = {}
for line in open(sys.argv[1]):
    m = line_re.match(line.strip())
    if not m:
        continue
    key = "%s cap %s T %s ms" % (m.group(1), m.group(2), m.group(3))
    runs = groups.setdefault(key, [])
    fields = {}
    for f in m.group(4).split(", "):
        fm = field_re.match(f)
        if fm:
            fields[fm.group(1)] = (float(fm.group(2)), fm.group(3) or "")
    runs.append(fields)

for key, runs in groups.items():
    print("%s: runs %d" % (key, len(runs)))
    for name in show:
        if name not in runs[0]:
            continue
        unit = runs[0][name][1]
        vals = [r[name][0] for r in runs]
        digits = 1
        if name in ("polls", "producer full waits"):
            digits = 0
        elif unit in ("%", "us/item"):
            digits = 2
        elif unit.startswith("ms") and not name.endswith("runq"):
            digits = 3
        fmt = "  %-22s median %." + str(digits) + "f, min %." + str(digits) + "f, max %." + str(digits) + "f %s"
        print((fmt % (name, statistics.median(vals), min(vals), max(vals), unit)).rstrip())
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread poll_producer.cpp -o poll_producer
chmod +x run.sh
./run.sh
# -> cpu2: governor powersave, EPP balance_performance, core siblings 1-2
# -> cpu4: governor powersave, EPP balance_performance, core siblings 3-4
# -> cpu6: governor powersave, EPP balance_performance, core siblings 6-7
# -> cpu8: governor powersave, EPP balance_performance, core siblings 8-9
# -> cpu10: governor powersave, EPP balance_performance, core siblings 10-11
# -> timer slack 50000 ns
# -> before: AC online 1, no_turbo 0, loadavg 2.45 3.26 3.49
# -> poll cap 200 T 100 ms run 1: producer cpu 2, consumer cpus 4 6 8 10, items 6000, wall 2.905 s, throughput 2065.5 items/s, cap/T 2000.0 items/s, polls 29, sleep 100.108 ms/poll, sleep max 100.325 ms, refill 0.027 ms, items/refill 200.8, refined 2005.6 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 1996.7 items/s, tail 0.892 ms, consumer idle 98.93 %, consumer busy 20.78 us/item, pop 0.25 us/item, producer runq 0.0 ms, consumer runq 0.0 ms
# -> poll cap 100 T 100 ms run 1: producer cpu 2, consumer cpus 4 6 8 10, items 3000, wall 2.903 s, throughput 1033.4 items/s, cap/T 1000.0 items/s, polls 29, sleep 100.074 ms/poll, sleep max 100.100 ms, refill 0.008 ms, items/refill 100.0, refined 999.2 items/s, queue at wake max 0 items, first batch 100 items, steady throughput 999.0 items/s, tail 0.615 ms, consumer idle 99.37 %, consumer busy 24.32 us/item, pop 0.27 us/item, producer runq 0.0 ms, consumer runq 0.0 ms
# -> poll cap 200 T 50 ms run 1: producer cpu 2, consumer cpus 4 6 8 10, items 12000, wall 2.957 s, throughput 4057.6 items/s, cap/T 4000.0 items/s, polls 59, sleep 50.092 ms/poll, sleep max 51.897 ms, refill 0.017 ms, items/refill 200.7, refined 4004.5 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 3990.0 items/s, tail 0.924 ms, consumer idle 97.92 %, consumer busy 20.55 us/item, pop 0.21 us/item, producer runq 1.8 ms, consumer runq 0.0 ms
# -> cv cap 200 T 0 ms run 1: producer cpu 2, consumer cpus 4 6 8 10, items 400000, wall 2.355 s, throughput 169885.7 items/s, consumer limit C/work 200000.0 items/s, refined C/busy 186313.8 items/s, producer full waits 157178, producer waiting 98.1 %, consumer idle 8.82 %, consumer busy 21.47 us/item, pop 1.29 us/item, producer runq 312.7 ms, consumer runq 44.9 ms
# -> poll cap 200 T 100 ms run 2: producer cpu 2, consumer cpus 4 6 8 10, items 6000, wall 2.906 s, throughput 2064.5 items/s, cap/T 2000.0 items/s, polls 29, sleep 100.158 ms/poll, sleep max 100.352 ms, refill 0.023 ms, items/refill 200.3, refined 1999.5 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 1995.6 items/s, tail 1.088 ms, consumer idle 98.91 %, consumer busy 21.11 us/item, pop 0.27 us/item, producer runq 0.0 ms, consumer runq 0.8 ms
# -> poll cap 100 T 100 ms run 2: producer cpu 2, consumer cpus 4 6 8 10, items 3000, wall 2.905 s, throughput 1032.6 items/s, cap/T 1000.0 items/s, polls 29, sleep 100.141 ms/poll, sleep max 100.327 ms, refill 0.018 ms, items/refill 100.2, refined 1000.5 items/s, queue at wake max 0 items, first batch 100 items, steady throughput 998.2 items/s, tail 0.558 ms, consumer idle 99.46 %, consumer busy 21.05 us/item, pop 0.30 us/item, producer runq 0.0 ms, consumer runq 0.0 ms
# -> poll cap 200 T 50 ms run 2: producer cpu 2, consumer cpus 4 6 8 10, items 12000, wall 2.963 s, throughput 4050.4 items/s, cap/T 4000.0 items/s, polls 59, sleep 50.169 ms/poll, sleep max 50.359 ms, refill 0.028 ms, items/refill 200.4, refined 3993.1 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 3982.9 items/s, tail 1.035 ms, consumer idle 97.90 %, consumer busy 20.76 us/item, pop 0.27 us/item, producer runq 0.0 ms, consumer runq 0.4 ms
# -> cv cap 200 T 0 ms run 2: producer cpu 2, consumer cpus 4 6 8 10, items 400000, wall 2.153 s, throughput 185805.9 items/s, consumer limit C/work 200000.0 items/s, refined C/busy 186282.2 items/s, producer full waits 149797, producer waiting 97.2 %, consumer idle 0.26 %, consumer busy 21.47 us/item, pop 1.30 us/item, producer runq 4.8 ms, consumer runq 12.2 ms
# -> poll cap 200 T 100 ms run 3: producer cpu 2, consumer cpus 4 6 8 10, items 6000, wall 2.907 s, throughput 2063.9 items/s, cap/T 2000.0 items/s, polls 29, sleep 100.177 ms/poll, sleep max 100.346 ms, refill 0.031 ms, items/refill 200.4, refined 2000.0 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 1995.1 items/s, tail 1.110 ms, consumer idle 98.92 %, consumer busy 20.84 us/item, pop 0.28 us/item, producer runq 0.0 ms, consumer runq 0.0 ms
# -> poll cap 100 T 100 ms run 3: producer cpu 2, consumer cpus 4 6 8 10, items 3000, wall 2.906 s, throughput 1032.5 items/s, cap/T 1000.0 items/s, polls 29, sleep 100.149 ms/poll, sleep max 100.312 ms, refill 0.022 ms, items/refill 100.3, refined 1001.4 items/s, queue at wake max 0 items, first batch 100 items, steady throughput 998.1 items/s, tail 0.543 ms, consumer idle 99.46 %, consumer busy 20.95 us/item, pop 0.36 us/item, producer runq 0.1 ms, consumer runq 0.1 ms
# -> poll cap 200 T 50 ms run 3: producer cpu 2, consumer cpus 4 6 8 10, items 12000, wall 2.962 s, throughput 4051.8 items/s, cap/T 4000.0 items/s, polls 59, sleep 50.152 ms/poll, sleep max 50.362 ms, refill 0.028 ms, items/refill 200.2, refined 3989.7 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 3984.2 items/s, tail 1.037 ms, consumer idle 97.89 %, consumer busy 20.85 us/item, pop 0.29 us/item, producer runq 0.1 ms, consumer runq 0.6 ms
# -> cv cap 200 T 0 ms run 3: producer cpu 2, consumer cpus 4 6 8 10, items 400000, wall 2.151 s, throughput 185923.8 items/s, consumer limit C/work 200000.0 items/s, refined C/busy 186373.3 items/s, producer full waits 148363, producer waiting 97.2 %, consumer idle 0.24 %, consumer busy 21.46 us/item, pop 1.32 us/item, producer runq 2.9 ms, consumer runq 0.9 ms
# -> poll cap 200 T 100 ms run 4: producer cpu 2, consumer cpus 4 6 8 10, items 6000, wall 2.905 s, throughput 2065.4 items/s, cap/T 2000.0 items/s, polls 29, sleep 100.101 ms/poll, sleep max 100.267 ms, refill 0.029 ms, items/refill 200.3, refined 2000.1 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 1996.6 items/s, tail 1.150 ms, consumer idle 98.92 %, consumer busy 20.86 us/item, pop 0.29 us/item, producer runq 0.0 ms, consumer runq 0.0 ms
# -> poll cap 100 T 100 ms run 4: producer cpu 2, consumer cpus 4 6 8 10, items 3000, wall 2.907 s, throughput 1032.1 items/s, cap/T 1000.0 items/s, polls 29, sleep 100.183 ms/poll, sleep max 100.331 ms, refill 0.022 ms, items/refill 100.3, refined 1001.0 items/s, queue at wake max 0 items, first batch 100 items, steady throughput 997.7 items/s, tail 0.602 ms, consumer idle 99.46 %, consumer busy 20.95 us/item, pop 0.34 us/item, producer runq 0.0 ms, consumer runq 0.1 ms
# -> poll cap 200 T 50 ms run 4: producer cpu 2, consumer cpus 4 6 8 10, items 12000, wall 2.963 s, throughput 4049.4 items/s, cap/T 4000.0 items/s, polls 59, sleep 50.178 ms/poll, sleep max 50.345 ms, refill 0.031 ms, items/refill 200.2, refined 3988.1 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 3981.9 items/s, tail 1.074 ms, consumer idle 97.89 %, consumer busy 20.80 us/item, pop 0.28 us/item, producer runq 0.1 ms, consumer runq 0.1 ms
# -> cv cap 200 T 0 ms run 4: producer cpu 2, consumer cpus 4 6 8 10, items 400000, wall 2.160 s, throughput 185195.3 items/s, consumer limit C/work 200000.0 items/s, refined C/busy 186290.4 items/s, producer full waits 148305, producer waiting 97.2 %, consumer idle 0.59 %, consumer busy 21.47 us/item, pop 1.33 us/item, producer runq 12.5 ms, consumer runq 1.5 ms
# -> poll cap 200 T 100 ms run 5: producer cpu 2, consumer cpus 4 6 8 10, items 6000, wall 2.905 s, throughput 2065.4 items/s, cap/T 2000.0 items/s, polls 29, sleep 100.105 ms/poll, sleep max 100.311 ms, refill 0.034 ms, items/refill 200.9, refined 2006.5 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 1996.6 items/s, tail 0.929 ms, consumer idle 98.92 %, consumer busy 20.83 us/item, pop 0.29 us/item, producer runq 0.0 ms, consumer runq 0.1 ms
# -> poll cap 100 T 100 ms run 5: producer cpu 2, consumer cpus 4 6 8 10, items 3000, wall 2.905 s, throughput 1032.6 items/s, cap/T 1000.0 items/s, polls 29, sleep 100.141 ms/poll, sleep max 100.328 ms, refill 0.021 ms, items/refill 100.2, refined 1000.5 items/s, queue at wake max 0 items, first batch 100 items, steady throughput 998.2 items/s, tail 0.607 ms, consumer idle 99.46 %, consumer busy 21.04 us/item, pop 0.35 us/item, producer runq 0.0 ms, consumer runq 0.1 ms
# -> poll cap 200 T 50 ms run 5: producer cpu 2, consumer cpus 4 6 8 10, items 12000, wall 2.962 s, throughput 4051.1 items/s, cap/T 4000.0 items/s, polls 59, sleep 50.160 ms/poll, sleep max 50.469 ms, refill 0.030 ms, items/refill 200.6, refined 3996.4 items/s, queue at wake max 0 items, first batch 200 items, steady throughput 3983.6 items/s, tail 0.966 ms, consumer idle 97.90 %, consumer busy 20.75 us/item, pop 0.28 us/item, producer runq 0.4 ms, consumer runq 4.1 ms
# -> cv cap 200 T 0 ms run 5: producer cpu 2, consumer cpus 4 6 8 10, items 400000, wall 2.189 s, throughput 182745.4 items/s, consumer limit C/work 200000.0 items/s, refined C/busy 187327.0 items/s, producer full waits 180321, producer waiting 97.6 %, consumer idle 2.45 %, consumer busy 21.35 us/item, pop 1.20 us/item, producer runq 76.7 ms, consumer runq 4.3 ms
# -> after: AC online 1, no_turbo 0, loadavg 2.79 3.23 3.46
python3 -I sum.py runs.txt
# -> poll cap 200 T 100 ms: runs 5
# ->   throughput             median 2065.4, min 2063.9, max 2065.5 items/s
# ->   cap/T                  median 2000.0, min 2000.0, max 2000.0 items/s
# ->   refined                median 2000.1, min 1999.5, max 2006.5 items/s
# ->   steady throughput      median 1996.6, min 1995.1, max 1996.7 items/s
# ->   consumer idle          median 98.92, min 98.91, max 98.93 %
# ->   consumer busy          median 20.84, min 20.78, max 21.11 us/item
# ->   pop                    median 0.28, min 0.25, max 0.29 us/item
# ->   polls                  median 29, min 29, max 29
# ->   sleep                  median 100.108, min 100.101, max 100.177 ms/poll
# ->   sleep max              median 100.325, min 100.267, max 100.352 ms
# ->   refill                 median 0.029, min 0.023, max 0.034 ms
# ->   items/refill           median 200.4, min 200.3, max 200.9
# ->   tail                   median 1.088, min 0.892, max 1.150 ms
# ->   producer runq          median 0.0, min 0.0, max 0.0 ms
# ->   consumer runq          median 0.0, min 0.0, max 0.8 ms
# -> poll cap 100 T 100 ms: runs 5
# ->   throughput             median 1032.6, min 1032.1, max 1033.4 items/s
# ->   cap/T                  median 1000.0, min 1000.0, max 1000.0 items/s
# ->   refined                median 1000.5, min 999.2, max 1001.4 items/s
# ->   steady throughput      median 998.2, min 997.7, max 999.0 items/s
# ->   consumer idle          median 99.46, min 99.37, max 99.46 %
# ->   consumer busy          median 21.04, min 20.95, max 24.32 us/item
# ->   pop                    median 0.34, min 0.27, max 0.36 us/item
# ->   polls                  median 29, min 29, max 29
# ->   sleep                  median 100.141, min 100.074, max 100.183 ms/poll
# ->   sleep max              median 100.327, min 100.100, max 100.331 ms
# ->   refill                 median 0.021, min 0.008, max 0.022 ms
# ->   items/refill           median 100.2, min 100.0, max 100.3
# ->   tail                   median 0.602, min 0.543, max 0.615 ms
# ->   producer runq          median 0.0, min 0.0, max 0.1 ms
# ->   consumer runq          median 0.1, min 0.0, max 0.1 ms
# -> poll cap 200 T 50 ms: runs 5
# ->   throughput             median 4051.1, min 4049.4, max 4057.6 items/s
# ->   cap/T                  median 4000.0, min 4000.0, max 4000.0 items/s
# ->   refined                median 3993.1, min 3988.1, max 4004.5 items/s
# ->   steady throughput      median 3983.6, min 3981.9, max 3990.0 items/s
# ->   consumer idle          median 97.90, min 97.89, max 97.92 %
# ->   consumer busy          median 20.76, min 20.55, max 20.85 us/item
# ->   pop                    median 0.28, min 0.21, max 0.29 us/item
# ->   polls                  median 59, min 59, max 59
# ->   sleep                  median 50.160, min 50.092, max 50.178 ms/poll
# ->   sleep max              median 50.362, min 50.345, max 51.897 ms
# ->   refill                 median 0.028, min 0.017, max 0.031 ms
# ->   items/refill           median 200.4, min 200.2, max 200.7
# ->   tail                   median 1.035, min 0.924, max 1.074 ms
# ->   producer runq          median 0.1, min 0.0, max 1.8 ms
# ->   consumer runq          median 0.4, min 0.0, max 4.1 ms
# -> cv cap 200 T 0 ms: runs 5
# ->   throughput             median 185195.3, min 169885.7, max 185923.8 items/s
# ->   consumer limit C/work  median 200000.0, min 200000.0, max 200000.0 items/s
# ->   refined C/busy         median 186313.8, min 186282.2, max 187327.0 items/s
# ->   consumer idle          median 0.59, min 0.24, max 8.82 %
# ->   consumer busy          median 21.47, min 21.35, max 21.47 us/item
# ->   pop                    median 1.30, min 1.20, max 1.33 us/item
# ->   producer full waits    median 149797, min 148305, max 180321
# ->   producer waiting       median 97.20, min 97.20, max 98.10 %
# ->   producer runq          median 12.5, min 2.9, max 312.7 ms
# ->   consumer runq          median 4.3, min 0.9, max 44.9 ms
```

</details>

Trung vị của 5 lần chạy:

<div align="center">

| Cách chờ | `cap` | T (ms) | `cap` / T (phần tử/s) | Throughput (phần tử/s) | Throughput bỏ lô đầu (phần tử/s) | Consumer rảnh (%) |
|:---|---:|---:|---:|---:|---:|---:|
| `poll` | 200 | 100 | 2000 | 2065.4 | 1996.6 | 98.92 |
| `poll` | 100 | 100 | 1000 | 1033 | 998.2 | 99.46 |
| `poll` | 200 | 50 | 4000 | 4051 | 3984 | 97.90 |
| `cv` | 200 | - | - | 185000 | - | 0.59 |

</div>

- **Throughput tỉ lệ với `cap` / T.** Mỗi lần thức, producer thấy hàng rỗng, ở cả 15 lần chạy `poll`. Nó đẩy `cap` phần tử trong khoảng 0.03 ms, thấy hàng đầy và ngủ tiếp. Giảm `cap` một nửa thì throughput giảm một nửa: 1033 / 2065.4 = 0.500. Giảm T một nửa thì throughput bỏ lô đầu gấp đôi: 3984 / 1996.6 = 1.995.
- **Throughput cao hơn `cap` / T 3% là nhờ lô đầu** (2065.4 / 2000 = 1.033). `cap` phần tử đầu tiên được đẩy trước lần ngủ đầu tiên, nên 6000 phần tử chỉ cần 29 lần ngủ thay vì 30. Throughput bỏ lô đầu chỉ đếm phần tử đẩy sau lần ngủ đầu tiên, và ở cả 15 lần chạy nó nằm dưới `cap` / T. Ở (200, 100 ms), nó là 1996.6 phần tử/s, thấp hơn `cap` / T 0.2%, vì mỗi lần ngủ dài hơn T: `sleep_for(100 ms)` trả về sau 100.108 ms (trung vị).
- **Phần ngủ dư 0.108 ms chưa được tách.** Producer gần như không phải chờ CPU: tổng thời gian nó chờ CPU 2 dưới 0.1 ms mỗi lần chạy, tức dưới 3.5 µs mỗi lần ngủ. `sleep_for` của libstdc++ 11 gọi `nanosleep` ([`this_thread_sleep.h`, dòng 67-86](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/this_thread_sleep.h#L67-L86)), và kernel áp timer slack 50 µs cho cả `nanosleep` ([`hrtimer.c`, dòng 2087-2101](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L2087-L2101)). Vì vậy slack có lẽ là một phần của 0.108 ms. Lab không có lần chạy với slack 1 ns, nên không tách phần dư thành slack và đường thức dậy.
- **Consumer rảnh gần hết thời gian.** Bốn consumer làm hết 200 phần tử trong 200 × 20.8 µs / 4 = 1.04 ms, rồi chờ tới lần đổ đầy kế tiếp. Một lần ngủ cùng lần đổ đầy sau nó kéo dài 100.108 + 0.029 = 100.14 ms. Vậy consumer bận 1.04 / 100.14 = 1.04% thời gian, còn đo được 100 - 98.92 = 1.08%.
- **Producer chờ bằng condvar thì không có trần.** Throughput trung vị là khoảng 185000 phần tử/s, gấp khoảng 90 lần `poll` với `cap` = 200 và T = 100 ms. Consumer giờ là chỗ chậm: trung vị chỉ rảnh 0.59%, còn producer nằm trong `wait` trên `not_full` 97.2-98.1% thời gian. Mỗi consumer tốn 21.47 µs cho một phần tử (trung vị), gồm 20 µs xử lý, 1.30 µs pop và 0.17 µs chưa quy cho phần nào. Chương trình in dự đoán C chia cho thời gian đó, trung vị khoảng 186300 phần tử/s. Số đo thấp hơn dự đoán 0.6%, bằng phần consumer rảnh, vì theo định nghĩa của hai cột, throughput bằng dự đoán nhân (1 - tỉ lệ rảnh).
- **Lần chạy `cv` chậm nhất chờ CPU.** Lần chạy 1 chỉ đạt khoảng 170000 phần tử/s, với consumer rảnh 8.82%. Đó là lần producer phải chờ CPU 2 lâu nhất, 312.7 ms, vì việc khác trên máy chiếm CPU đó. Trong lúc producer chờ, bốn consumer lấy hết 200 phần tử trong khoảng 1 ms rồi ngồi chờ.

Trần `cap` / T không phụ thuộc consumer, nên thêm consumer hay dùng máy nhanh hơn đều không giúp. Ví dụ hàng việc của MDD chứa tối đa `cap` = 2000 file (mục 9.1). Nếu thread duyệt file nhìn lại mỗi T = 1 s, trần là 2000 / 1 s = 2000 file mỗi giây, bất kể máy nhanh cỡ nào. Comment ở khai báo `WaitForScheduleSlot` của MDD nêu đúng con số đó ([`TaskProcessor.h`, dòng 21-24](code/mdd/TaskProcessor.h#L21-L24)).

### 7.3. Event count

Đôi khi vị từ chờ đọc dữ liệu do nhiều mutex bảo vệ. Ví dụ producer chờ tới khi `size(a) + size(b) < 8`, với hàng việc `a` thuộc mutex `ma` và danh sách kết quả `b` thuộc mutex `mb`. Condvar phải đi với đúng mutex bảo vệ vị từ (mục 3.4), nhưng ở đây không có một mutex nào bảo vệ cả vị từ. Nếu waiter chỉ kiểm vị từ rồi chờ trên một condvar riêng, thay đổi và lệnh notify có thể rơi vào giữa hai bước đó. Waiter khi đó ngủ qua đúng thay đổi nó chờ.

Event count giải quyết việc này bằng một bộ đếm số lần báo, có mutex và condvar riêng. Bên thay đổi trạng thái gọi `signal()` sau khi đổi xong. `signal()` tăng bộ đếm rồi gọi `notify_all`. Bên chờ đi ba bước theo đúng thứ tự sau:

```cpp
struct event_count {
    std::mutex m;
    std::condition_variable cv;
    uint64_t n = 0;

    uint64_t seen() { std::lock_guard<std::mutex> g(m); return n; }
    void signal() {                           // call after the state change
        { std::lock_guard<std::mutex> g(m); ++n; }
        cv.notify_all();
    }
    bool wait_for_change(uint64_t seen, clk::time_point deadline) {
        std::unique_lock<std::mutex> lk(m);
        return cv.wait_until(lk, deadline, [&] { return n != seen; });
    }
};

while (true) {
    uint64_t s = ec.seen();                   // 1. read the counter first
    if (ready()) break;                       // 2. look at the state (locks ma, then mb)
    ec.wait_for_change(s, clk::now() + 50ms); // 3. returns at once if n moved since step 1
}
```

Gọi thứ tự ba bước ở trên là `ordered`. Một thay đổi xảy ra sau bước 1 chỉ có hai khả năng. Nó xảy ra trước bước 2, nên `ready()` thấy nó. Hoặc nó xảy ra sau bước 2, và lệnh `signal()` đi kèm làm `n` khác `s`, nên bước 3 trả về ngay. Thứ tự `naive` đảo bước 1 và bước 2: nhìn trạng thái trước, đọc bộ đếm sau. Nếu thay đổi và `signal()` cùng rơi vào giữa hai bước đó, `s` đã chứa lần báo này, và waiter ngủ tới deadline. Hình dưới đây vẽ cả hai thứ tự:

<p align="center">
  <img src="images/event_count.svg" alt="Thứ tự naive mất tín hiệu khi thay đổi rơi giữa ready và seen, thứ tự ordered không mất">
</p>

Bên báo cũng phải giữ thứ tự của nó: đổi trạng thái trước, rồi mới `signal()`. Nếu `signal()` đi trước, phép tăng bộ đếm có thể rơi trước bước 1, còn thay đổi rơi sau bước 2. Khi đó `s` đã chứa lần báo, `ready()` chưa thấy thay đổi, và waiter ngủ tới deadline. Bên báo được gọi `signal()` khi đang giữ lock của chính nó mà không gây deadlock: `signal()` chỉ giữ `m` trong lúc tăng bộ đếm, còn waiter không giữ lock nào khác trong lúc chờ trên `m`. Comment của `Signal()` trong MDD ghi đúng hai quy tắc này ([`WakeSignal.h`, dòng 25-26](code/mdd/WakeSignal.h#L25-L26)).

Tên event count (eventcount) đến từ [bài báo của Reed và Kanodia năm 1979](https://doi.org/10.1145/359060.359076) về đồng bộ bằng eventcount và sequencer. Deadline 50 ms ở bước 3 không cần cho tính đúng. Nó chỉ để waiter thấy được những điều không ai báo, như một cờ dừng.

Chương trình dưới đây chạy đúng vị từ hai mutex ở trên. Mỗi vòng bắt đầu với hàng đầy, 5 phần tử trong `a` và 3 trong `b`. Waiter trên CPU 2 bắt đầu vòng lặp chờ lúc t0. Thread giải phóng chỗ trên CPU 4 pop một phần tử khỏi `a` lúc t0 + off, với off phân bố đều trên [-1000, +1000] ns, rồi gọi `signal()`. Biến thể `signal_first` giữ thứ tự `ordered` ở waiter, nhưng cho thread giải phóng chỗ gọi `signal()` trước khi pop. Kết quả mỗi vòng xác định bằng giá trị trả về và giá trị bộ đếm, không bằng thời gian. Vòng mất tín hiệu là vòng mà lần `wait_for_change` đầu tiên chạy tới deadline. Với mỗi vòng như vậy, chương trình kiểm thêm bốn điều: `s` đã chứa lần báo, phần tử đã được pop trước lúc chờ, lần `ready()` đầu tiên còn thấy 5 phần tử, và waiter thật sự ngủ tới deadline. Không có gì chen vào thì hai bước đầu của waiter chỉ tốn khoảng 100-200 ns. Vì vậy cấu hình thứ hai chèn 500 ns chờ bận giữa hai bước đó ở cả ba biến thể, và thứ tự vẫn là khác biệt duy nhất. Phần kiểm soát chạy `naive` có chèn 500 ns, với timer slack 1 ns. Mỗi cấu hình chạy 5 lần, 10000 vòng mỗi lần khi không chèn và 2000 vòng khi chèn 500 ns:

<details>
<summary>Code (event_count.cpp)</summary>

```cpp
// An event count and the order of its steps. The producer waits until
// size(a) + size(b) < limit, where a (task queue) is guarded by mutex ma and
// b (result list) by mutex mb, so no single mutex covers the predicate. The
// event count is a counter of signals under its own mutex plus a condvar:
// seen() returns the counter, signal() increments it under the mutex and
// then calls notify_all, wait_for_change(seen, deadline) waits until the
// counter differs from seen or the deadline passes.
// Variants (one input changes against ordered):
//   ordered       waiter: seen = ec.seen(); if (ready()) return;
//                 wait_for_change(seen, d); freer: pop, then signal()
//   naive         waiter order changed: if (ready()) return;
//                 seen = ec.seen(); wait_for_change(seen, d)
//   signal_first  freer order changed: signal(), then pop; waiter as ordered
// A round starts full (a holds 5, b holds 3, limit 8). The waiter starts its
// loop at time t0; the freer thread starts its first action (pop of one item
// from a under ma, or signal() in signal_first) at t0 + off (off uniform in
// [-span_ns, +span_ns]) and does its second action right after.
// pause_ns > 0 puts a fixed busy pause between the waiter's first two steps
// in every variant (between seen() and ready() in ordered and signal_first,
// between ready() and seen() in naive); it widens the gap between the two
// steps, the order stays the only difference.
// Outcomes per round, decided from return values and counter values:
//   ready_first  the first ready() was true, no wait (seen_old: seen did
//                not yet include the freer's signal)
//   by_signal    the first wait_for_change returned true (counter changed)
//                and the round ended without a timed-out wait
//   late         the first wait_for_change returned true, but a later one
//                ran to the deadline (woken before the pop; late_noblk: the
//                first wait returned at once, the waiter did not sleep)
//   lost         the first wait_for_change ran to the deadline; checked:
//                seen_has_sig   seen already included the freer's signal
//                freed_before_sleep  the pop happened before the wait began
//                pop_after_ready  the first ready() read 5 items in a
//                               under ma: the pop had not happened yet
//                blocked        the waiter really slept in the condvar
// A wait is "blocked" when its predicate was evaluated more than once (the
// waiter really slept in the condvar), "noblk" when the counter had already
// changed as wait_for_change began.
// Per run: steps_ns = time of the first two steps of the first pass;
// delay = waiter returned - slot freed (pop), over rounds that called
// wait_for_change; blk_signal = pop -> signal() returned on the freer
// (ordered, naive); act_span = start of the freer's first action -> end of
// its second; over = how late the waiter returned after wait begin + recheck
// in lost rounds; lost_act_gt_steps = lost rounds in which the freer's
// act_span was longer than the waiter's steps_ns; rq = the waiter's runqueue
// wait in that round (run_delay in /proc/thread-self/schedstat): runnable,
// but another task had its CPU.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread event_count.cpp -o event_count
// Run:   ./event_count <ordered|naive|signal_first> <run> <rounds> <span_ns>
//        <pause_ns> <recheck_ms> <waiter_cpu> <freer_cpu> <slack_ns>
// slack_ns is the waiter's timer slack (prctl PR_SET_TIMERSLACK), a control
// for how late the deadline of a lost round fires.

#include <pthread.h>
#include <sched.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;
using ns = std::chrono::nanoseconds;

class event_count {
 public:
  uint64_t seen() {
    std::lock_guard<std::mutex> lk(m_);
    return n_;
  }
  uint64_t signal() {
    uint64_t v;
    {
      std::lock_guard<std::mutex> lk(m_);
      v = ++n_;
    }
    cv_.notify_all();
    return v;
  }
  uint64_t checks = 0;  // predicate evaluations; only the waiter touches it
  bool wait_for_change(uint64_t seen, clk::time_point deadline) {
    std::unique_lock<std::mutex> lk(m_);
    return cv_.wait_until(lk, deadline, [&] {
      checks++;
      return n_ != seen;
    });
  }

 private:
  std::mutex m_;
  std::condition_variable cv_;
  uint64_t n_ = 0;
};

const size_t limit = 8;
const int a_full = 5;
const int b_full = 3;

struct shared_state {
  std::mutex ma;
  std::deque<int> a;  // task queue
  std::mutex mb;
  std::vector<int> b;  // result list
  event_count ec;
};

// na: size of a read under ma (5 means the freer's pop had not happened yet)
bool ready(shared_state& s, size_t& na) {
  size_t nb;
  {
    std::lock_guard<std::mutex> lk(s.ma);
    na = s.a.size();
  }
  {
    std::lock_guard<std::mutex> lk(s.mb);
    nb = s.b.size();
  }
  return na + nb < limit;
}

void spin_until(clk::time_point t) {
  while (clk::now() < t) {
  }
}

void spin_ns(long n) {
  if (n > 0) spin_until(clk::now() + ns(n));
}

void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

struct round_rec {
  bool first_ready;
  uint64_t seen;       // seen at the first check
  uint64_t sig;        // counter value written by the freer's signal()
  size_t na;           // size of a read by the first ready()
  int waits;           // calls to wait_for_change
  bool first_changed;  // result of the first wait_for_change
  bool timed_out;      // some wait_for_change ran to the deadline
  bool blocked;        // the first wait really slept
  clk::time_point t_act, t_pop, t_sig, t_wait, t_ret;
  double steps_ns;  // duration of the first two steps of the first pass
  double rq_us;  // time the waiter was runnable but not running this round
};

long run_delay_ns(int fd) {
  char buf[128];
  ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
  if (n <= 0) return 0;
  buf[n] = 0;
  long run_ns = 0, wait_ns = 0;
  sscanf(buf, "%ld %ld", &run_ns, &wait_ns);
  return wait_ns;
}

double med(std::vector<double> v) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  size_t n = v.size();
  return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

double vmax(const std::vector<double>& v) {
  return v.empty() ? 0 : *std::max_element(v.begin(), v.end());
}

double us(clk::duration d) {
  return std::chrono::duration<double, std::micro>(d).count();
}

int main(int argc, char** argv) {
  if (argc != 10) {
    fprintf(stderr,
            "usage: %s <ordered|naive|signal_first> <run> <rounds> <span_ns> "
            "<pause_ns> <recheck_ms> <waiter_cpu> <freer_cpu> <slack_ns>\n",
            argv[0]);
    return 2;
  }
  const bool naive = strcmp(argv[1], "naive") == 0;
  const bool signal_first = strcmp(argv[1], "signal_first") == 0;
  if (!naive && !signal_first && strcmp(argv[1], "ordered") != 0) return 2;
  const bool ordered = !naive;  // waiter order: seen() before ready()
  const int run = atoi(argv[2]);
  const int rounds = atoi(argv[3]);
  const long span_ns = atol(argv[4]);
  const long pause_ns = atol(argv[5]);
  const auto recheck = std::chrono::milliseconds(atoi(argv[6]));
  const int waiter_cpu = atoi(argv[7]);
  const int freer_cpu = atoi(argv[8]);
  const long slack_ns = atol(argv[9]);

  shared_state s;
  std::vector<round_rec> recs(rounds);
  std::atomic<int> go{0}, done{0};
  clk::time_point t0;
  long off = 0;
  int freer_cpu_seen[2] = {-1, -1};

  std::thread freer([&] {
    pin(freer_cpu);
    freer_cpu_seen[0] = sched_getcpu();
    for (int r = 1; r <= rounds; r++) {
      round_rec& rec = recs[r - 1];
      while (go.load(std::memory_order_acquire) != r) {
      }
      spin_until(t0 + ns(off));
      rec.t_act = clk::now();
      if (signal_first) {
        rec.sig = s.ec.signal();
        rec.t_sig = clk::now();
      }
      {
        std::lock_guard<std::mutex> lk(s.ma);
        s.a.pop_front();
      }
      rec.t_pop = clk::now();
      if (!signal_first) {
        rec.sig = s.ec.signal();
        rec.t_sig = clk::now();
      }
      done.store(r, std::memory_order_release);
    }
    freer_cpu_seen[1] = sched_getcpu();
  });

  pin(waiter_cpu);
  prctl(PR_SET_TIMERSLACK, slack_ns);
  int sched_fd = open("/proc/thread-self/schedstat", O_RDONLY);
  int waiter_cpu_start = sched_getcpu();
  std::mt19937_64 rng(1000 + run);
  std::uniform_int_distribution<long> dist(-span_ns, span_ns);
  int bad = 0;
  auto t_start = clk::now();
  for (int r = 1; r <= rounds; r++) {
    round_rec& rec = recs[r - 1];
    s.a.assign(a_full, 1);
    s.b.assign(b_full, 1);
    off = dist(rng);
    long rq0 = run_delay_ns(sched_fd);
    t0 = clk::now() + std::chrono::microseconds(20);
    go.store(r, std::memory_order_release);
    spin_until(t0);
    bool first = true;
    rec.waits = 0;
    rec.timed_out = false;
    for (;;) {
      uint64_t seen;
      bool rd;
      size_t na;
      auto t_a = clk::now();
      if (ordered) {
        seen = s.ec.seen();
        spin_ns(pause_ns);  // same fixed pause between the steps, all variants
        rd = ready(s, na);
      } else {
        rd = ready(s, na);
        spin_ns(pause_ns);  // same fixed pause between the steps, all variants
        seen = s.ec.seen();
      }
      if (first) {
        rec.steps_ns = std::chrono::duration<double, std::nano>(clk::now() - t_a)
                           .count();
        rec.first_ready = rd;
        rec.seen = seen;
        rec.na = na;
        first = false;
      }
      if (rd) break;
      if (rec.waits == 0) rec.t_wait = clk::now();
      uint64_t c0 = s.ec.checks;
      bool changed = s.ec.wait_for_change(seen, clk::now() + recheck);
      if (rec.waits == 0) {
        rec.first_changed = changed;
        rec.blocked = s.ec.checks - c0 > 1;
      }
      if (!changed) rec.timed_out = true;
      rec.waits++;
    }
    rec.t_ret = clk::now();
    rec.rq_us = (run_delay_ns(sched_fd) - rq0) / 1000.0;
    while (done.load(std::memory_order_acquire) != r) {
    }
    if (s.a.size() + s.b.size() != limit - 1) bad++;
  }
  double elapsed_s =
      std::chrono::duration<double>(clk::now() - t_start).count();
  int waiter_cpu_end = sched_getcpu();
  freer.join();

  int ready_first = 0, ready_first_seen_old = 0, slept = 0, by_signal = 0;
  int sig_blocked = 0, late = 0, late_noblk = 0, lost = 0, lost_blocked = 0;
  int lost_seen_has_sig = 0, lost_freed_before_sleep = 0;
  int lost_pop_after_ready = 0, lost_act_gt_steps = 0, extra_waits = 0;
  std::vector<double> d_all_us, d_blk_us, d_noblk_us, sig_us, d_lost_ms;
  std::vector<double> d_late_ms, over_us, act_ns, lost_act_ns, lost_steps_ns;
  double blk_max_rq_us = 0, over_max_rq_us = 0;
  std::vector<double> steps_ns;
  for (const round_rec& rec : recs) {
    steps_ns.push_back(rec.steps_ns);
    double act = 1000 * us(std::max(rec.t_pop, rec.t_sig) - rec.t_act);
    act_ns.push_back(act);
    if (rec.first_ready) {
      ready_first++;
      if (rec.seen < rec.sig) ready_first_seen_old++;
      continue;
    }
    slept++;
    double d = us(rec.t_ret - rec.t_pop);
    d_all_us.push_back(d);
    if (rec.waits > 1) extra_waits++;
    if (rec.first_changed && rec.timed_out) {
      late++;
      if (!rec.blocked) late_noblk++;
      d_late_ms.push_back(d / 1000);
      continue;
    }
    if (rec.first_changed) {
      by_signal++;
      if (!rec.blocked) {
        d_noblk_us.push_back(d);
        continue;
      }
      sig_blocked++;
      if (d > vmax(d_blk_us)) blk_max_rq_us = rec.rq_us;
      d_blk_us.push_back(d);
      if (!signal_first) sig_us.push_back(us(rec.t_sig - rec.t_pop));
      continue;
    }
    lost++;
    d_lost_ms.push_back(d / 1000);
    if (rec.blocked) lost_blocked++;
    if (rec.seen == rec.sig) lost_seen_has_sig++;
    if (rec.t_pop < rec.t_wait) lost_freed_before_sleep++;
    if (rec.na == a_full) lost_pop_after_ready++;
    lost_act_ns.push_back(act);
    lost_steps_ns.push_back(rec.steps_ns);
    if (act > rec.steps_ns) lost_act_gt_steps++;
    double over = us(rec.t_ret - rec.t_wait - recheck);
    if (over > vmax(over_us)) over_max_rq_us = rec.rq_us;
    over_us.push_back(over);
  }
  printf(
      "run variant=%s run=%d rounds=%d span_ns=%ld pause_ns=%ld recheck_ms=%d "
      "slack_ns=%d ready_first=%d ready_first_seen_old=%d slept=%d "
      "by_signal=%d sig_blocked=%d late=%d late_noblk=%d lost=%d "
      "lost_blocked=%d lost_seen_has_sig=%d lost_freed_before_sleep=%d "
      "lost_pop_after_ready=%d lost_act_gt_steps=%d lost_act_med_ns=%.0f "
      "lost_steps_med_ns=%.0f extra_waits=%d bad_rounds=%d steps_med_ns=%.0f "
      "act_span_med_ns=%.0f delay_med_us=%.1f delay_max_us=%.1f "
      "noblk_med_us=%.1f noblk_max_us=%.1f blk_med_us=%.1f blk_max_us=%.1f "
      "blk_max_rq_us=%.1f blk_signal_med_us=%.1f late_med_ms=%.3f "
      "lost_med_ms=%.3f lost_max_ms=%.3f over_med_us=%.1f over_max_us=%.1f "
      "over_max_rq_us=%.1f waiter_cpu=%d/%d freer_cpu=%d/%d elapsed_s=%.1f\n",
      argv[1], run, rounds, span_ns, pause_ns, (int)recheck.count(),
      (int)prctl(PR_GET_TIMERSLACK), ready_first, ready_first_seen_old, slept,
      by_signal, sig_blocked, late, late_noblk, lost, lost_blocked,
      lost_seen_has_sig, lost_freed_before_sleep, lost_pop_after_ready,
      lost_act_gt_steps, med(lost_act_ns), med(lost_steps_ns), extra_waits,
      bad, med(steps_ns), med(act_ns), med(d_all_us), vmax(d_all_us),
      med(d_noblk_us), vmax(d_noblk_us), med(d_blk_us), vmax(d_blk_us),
      blk_max_rq_us, med(sig_us), med(d_late_ms), med(d_lost_ms),
      vmax(d_lost_ms), med(over_us), vmax(over_us), over_max_rq_us,
      waiter_cpu_start, waiter_cpu_end, freer_cpu_seen[0], freer_cpu_seen[1],
      elapsed_s);
  return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs the event_count configurations 5 times each, round-robin, each run
# under the shared lab lock (the delays are timings), prints the conditions
# and appends the run lines to runs.txt.
# Waiter pinned to CPU 2, freer to CPU 4 (different physical cores).
# Arguments of event_count: variant run rounds span_ns pause_ns recheck_ms
# waiter_cpu freer_cpu slack_ns.
set -u
lock=${LOCK:-/tmp/lab.lock}
echo "AC online: $(cat /sys/class/power_supply/AC/online)"
for c in 2 4; do
    f=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c}: governor $(cat "${f}/cpufreq/scaling_governor"), EPP $(cat "${f}/cpufreq/energy_performance_preference"), core siblings $(cat "${f}/topology/thread_siblings_list")"
done
echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
echo "load before: $(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
for run in 1 2 3 4 5; do
    # natural gap, no pause
    for v in ordered naive signal_first; do
        flock "${lock}" ./event_count "${v}" "${run}" 10000 1000 0 50 2 4 50000 | tee -a runs.txt
    done
    # gap widened by a 500 ns pause between the waiter's two steps
    for v in ordered naive signal_first; do
        flock "${lock}" ./event_count "${v}" "${run}" 2000 1000 500 50 2 4 50000 | tee -a runs.txt
    done
    # control: timer slack 1 ns instead of 50 us
    flock "${lock}" ./event_count naive "${run}" 2000 1000 500 50 2 4 1 | tee -a runs.txt
done
echo "load after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the event_count run lines from runs.txt and prints, per configuration
# (variant, pause_ns, slack_ns), the number of runs, the lost rounds of every
# run, and the median [min-max] over runs of each count and delay, plus
# totals of the outcome counts and checks.
# window = count / rounds x (2 * span_ns + 1) ns: the width of the range of
# freer start times (off is uniform over 2 * span_ns + 1 ns) that gives
# that outcome.
# Usage: python3 sum.py runs.txt
import statistics
import sys


def parse(path):
    runs = []
    with open(path) as f:
        for line in f:
            if not line.startswith("run "):
                continue
            kv = dict(t.split("=", 1) for t in line.split()[1:])
            runs.append(kv)
    return runs


def mr(v, fmt):
    return (fmt % statistics.median(v)) + " [" + (fmt % min(v)) + "-" + (fmt % max(v)) + "]"


def stat(rs, key, fmt):
    return mr([float(r[key]) for r in rs], fmt)


def total(rs, key):
    return sum(int(r[key]) for r in rs)


def window(rs, key):
    return [int(r[key]) / int(r["rounds"]) * (2 * int(r["span_ns"]) + 1) for r in rs]


def per_run(rs, key):
    return ",".join(r[key] for r in rs)


runs = parse(sys.argv[1])
configs = []
for r in runs:
    c = (r["variant"], r["pause_ns"], r["slack_ns"])
    if c not in configs:
        configs.append(c)
for c in configs:
    rs = [r for r in runs if (r["variant"], r["pause_ns"], r["slack_ns"]) == c]
    rounds = sorted(set(r["rounds"] for r in rs))
    print("%s pause_ns=%s slack_ns=%s: runs=%d rounds/run=%s" % (c[0], c[1], c[2], len(rs), ",".join(rounds)))
    print("  steps_ns (median per run): %s; freer act_span_ns (median per run): %s"
          % (stat(rs, "steps_med_ns", "%.0f"), stat(rs, "act_span_med_ns", "%.0f")))
    print("  ready_first: %s; seen_old per run: %s, median %s, total=%d, window %s ns"
          % (stat(rs, "ready_first", "%d"), per_run(rs, "ready_first_seen_old"), stat(rs, "ready_first_seen_old", "%d"),
             total(rs, "ready_first_seen_old"), mr(window(rs, "ready_first_seen_old"), "%.1f")))
    print("  waited: %s; by_signal: %s (blocked %s); late per run: %s (noblk total=%d); extra_waits=%d bad_rounds=%d"
          % (stat(rs, "slept", "%d"), stat(rs, "by_signal", "%d"), stat(rs, "sig_blocked", "%d"), per_run(rs, "late"),
             total(rs, "late_noblk"), total(rs, "extra_waits"), total(rs, "bad_rounds")))
    print("  lost per run: %s; median %s; total=%d of %d rounds; window %s ns"
          % (per_run(rs, "lost"), stat(rs, "lost", "%d"), total(rs, "lost"), total(rs, "rounds"),
             mr(window(rs, "lost"), "%.1f")))
    print("  lost checks: seen_has_sig=%d freed_before_sleep=%d pop_after_ready=%d blocked=%d act_gt_steps=%d"
          % (total(rs, "lost_seen_has_sig"), total(rs, "lost_freed_before_sleep"), total(rs, "lost_pop_after_ready"),
             total(rs, "lost_blocked"), total(rs, "lost_act_gt_steps")))
    print("  delay all waited rounds: median %s us, max %s us" % (stat(rs, "delay_med_us", "%.1f"), stat(rs, "delay_max_us", "%.1f")))
    sig = "" if c[0] == "signal_first" else "; pop->signal() median %s us" % stat(rs, "blk_signal_med_us", "%.1f")
    print("  delay signal blocked: median %s us, max %s us; noblk median %s us%s"
          % (stat(rs, "blk_med_us", "%.1f"), stat(rs, "blk_max_us", "%.1f"), stat(rs, "noblk_med_us", "%.1f"), sig))
    lr = [r for r in rs if int(r["lost"]) > 0]
    if lr:
        print("  lost rounds (runs with lost>0: %d): act_span median %s ns, steps median %s ns"
              % (len(lr), stat(lr, "lost_act_med_ns", "%.0f"), stat(lr, "lost_steps_med_ns", "%.0f")))
        print("  delay lost: median %s ms, max %s ms; late after deadline: median %s us, max %s us"
              % (stat(lr, "lost_med_ms", "%.3f"), stat(lr, "lost_max_ms", "%.3f"),
                 stat(lr, "over_med_us", "%.1f"), stat(lr, "over_max_us", "%.1f")))
    tr = [r for r in rs if int(r["late"]) > 0]
    if tr:
        print("  delay late (runs with late>0: %d): median %s ms" % (len(tr), stat(tr, "late_med_ms", "%.3f")))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread event_count.cpp -o event_count
chmod +x run.sh
./run.sh
# -> AC online: 1
# -> cpu2: governor powersave, EPP balance_performance, core siblings 1-2
# -> cpu4: governor powersave, EPP balance_performance, core siblings 3-4
# -> no_turbo: 0
# -> load before: 3.38 2.61 2.42
# -> run variant=ordered run=1 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5123 ready_first_seen_old=185 slept=4877 by_signal=4877 sig_blocked=4607 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=102 act_span_med_ns=372 delay_med_us=2.1 delay_max_us=16.0 noblk_med_us=0.5 noblk_max_us=2.4 blk_med_us=2.1 blk_max_us=16.0 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.2
# -> run variant=naive run=1 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5368 ready_first_seen_old=7 slept=4632 by_signal=4526 sig_blocked=3892 late=0 late_noblk=0 lost=106 lost_blocked=106 lost_seen_has_sig=106 lost_freed_before_sleep=106 lost_pop_after_ready=106 lost_act_gt_steps=1 lost_act_med_ns=362 lost_steps_med_ns=528 extra_waits=0 bad_rounds=0 steps_med_ns=200 act_span_med_ns=244 delay_med_us=3.6 delay_max_us=52074.8 noblk_med_us=0.6 noblk_max_us=6.6 blk_med_us=3.7 blk_max_us=100.9 blk_max_rq_us=93.9 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.069 lost_max_ms=52.075 over_med_us=68.7 over_max_us=2073.7 over_max_rq_us=2011.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=5.5
# -> run variant=signal_first run=1 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5365 ready_first_seen_old=33 slept=4635 by_signal=4562 sig_blocked=3775 late=6 late_noblk=3 lost=67 lost_blocked=67 lost_seen_has_sig=67 lost_freed_before_sleep=42 lost_pop_after_ready=67 lost_act_gt_steps=63 lost_act_med_ns=658 lost_steps_med_ns=404 extra_waits=6 bad_rounds=0 steps_med_ns=141 act_span_med_ns=328 delay_med_us=2.6 delay_max_us=50447.6 noblk_med_us=0.4 noblk_max_us=9.0 blk_med_us=2.8 blk_max_us=3603.7 blk_max_rq_us=3599.4 blk_signal_med_us=0.0 late_med_ms=50.067 lost_med_ms=50.069 lost_max_ms=50.448 over_med_us=68.8 over_max_us=447.5 over_max_rq_us=388.5 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=3.9
# -> run variant=ordered run=1 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1574 ready_first_seen_old=608 slept=426 by_signal=426 sig_blocked=342 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=665 act_span_med_ns=268 delay_med_us=2.4 delay_max_us=10.6 noblk_med_us=1.2 noblk_max_us=2.2 blk_med_us=2.7 blk_max_us=10.6 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=1 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1065 ready_first_seen_old=0 slept=935 by_signal=431 sig_blocked=245 late=0 late_noblk=0 lost=504 lost_blocked=504 lost_seen_has_sig=504 lost_freed_before_sleep=504 lost_pop_after_ready=504 lost_act_gt_steps=2 lost_act_med_ns=202 lost_steps_med_ns=704 extra_waits=0 bad_rounds=0 steps_med_ns=714 act_span_med_ns=202 delay_med_us=50060.2 delay_max_us=51768.2 noblk_med_us=1.1 noblk_max_us=10.6 blk_med_us=2.2 blk_max_us=18.8 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=50.069 lost_max_ms=51.768 over_med_us=68.1 over_max_us=1767.8 over_max_rq_us=1706.7 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=25.3
# -> run variant=signal_first run=1 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1493 ready_first_seen_old=478 slept=507 by_signal=506 sig_blocked=314 late=1 late_noblk=1 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=1 bad_rounds=0 steps_med_ns=658 act_span_med_ns=184 delay_med_us=0.9 delay_max_us=50053.4 noblk_med_us=0.8 noblk_max_us=2.5 blk_med_us=1.6 blk_max_us=7.5 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.053 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.1
# -> run variant=naive run=1 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=1 ready_first=1057 ready_first_seen_old=0 slept=943 by_signal=416 sig_blocked=241 late=0 late_noblk=0 lost=527 lost_blocked=527 lost_seen_has_sig=527 lost_freed_before_sleep=527 lost_pop_after_ready=527 lost_act_gt_steps=2 lost_act_med_ns=218 lost_steps_med_ns=723 extra_waits=0 bad_rounds=0 steps_med_ns=734 act_span_med_ns=217 delay_med_us=50011.0 delay_max_us=52423.7 noblk_med_us=1.1 noblk_max_us=2.3 blk_med_us=2.3 blk_max_us=18.0 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=50.018 lost_max_ms=52.424 over_med_us=17.9 over_max_us=2423.2 over_max_rq_us=2412.2 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=26.4
# -> run variant=ordered run=2 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5286 ready_first_seen_old=425 slept=4714 by_signal=4714 sig_blocked=4451 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=125 act_span_med_ns=294 delay_med_us=2.0 delay_max_us=13.2 noblk_med_us=0.5 noblk_max_us=2.4 blk_med_us=2.1 blk_max_us=13.2 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.2
# -> run variant=naive run=2 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5130 ready_first_seen_old=14 slept=4870 by_signal=4804 sig_blocked=4281 late=0 late_noblk=0 lost=66 lost_blocked=66 lost_seen_has_sig=66 lost_freed_before_sleep=66 lost_pop_after_ready=66 lost_act_gt_steps=0 lost_act_med_ns=370 lost_steps_med_ns=622 extra_waits=0 bad_rounds=0 steps_med_ns=197 act_span_med_ns=394 delay_med_us=3.7 delay_max_us=50125.5 noblk_med_us=0.8 noblk_max_us=4.5 blk_med_us=3.8 blk_max_us=31.4 blk_max_rq_us=0.0 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.069 lost_max_ms=50.126 over_med_us=69.0 over_max_us=125.3 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=3.5
# -> run variant=signal_first run=2 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5104 ready_first_seen_old=2 slept=4896 by_signal=4870 sig_blocked=4074 late=11 late_noblk=7 lost=15 lost_blocked=15 lost_seen_has_sig=15 lost_freed_before_sleep=9 lost_pop_after_ready=15 lost_act_gt_steps=15 lost_act_med_ns=761 lost_steps_med_ns=608 extra_waits=11 bad_rounds=0 steps_med_ns=117 act_span_med_ns=224 delay_med_us=1.7 delay_max_us=50107.8 noblk_med_us=0.3 noblk_max_us=10.1 blk_med_us=2.4 blk_max_us=19.4 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.068 lost_med_ms=50.068 lost_max_ms=50.096 over_med_us=68.2 over_max_us=95.6 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=1.5
# -> run variant=ordered run=2 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1601 ready_first_seen_old=632 slept=399 by_signal=399 sig_blocked=347 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=685 act_span_med_ns=242 delay_med_us=2.6 delay_max_us=8.5 noblk_med_us=1.1 noblk_max_us=2.8 blk_med_us=2.7 blk_max_us=8.5 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=2 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1073 ready_first_seen_old=0 slept=927 by_signal=442 sig_blocked=262 late=0 late_noblk=0 lost=485 lost_blocked=485 lost_seen_has_sig=485 lost_freed_before_sleep=485 lost_pop_after_ready=485 lost_act_gt_steps=3 lost_act_med_ns=207 lost_steps_med_ns=708 extra_waits=0 bad_rounds=0 steps_med_ns=719 act_span_med_ns=209 delay_med_us=50061.4 delay_max_us=53301.5 noblk_med_us=1.1 noblk_max_us=2.1 blk_med_us=2.3 blk_max_us=10.1 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=50.069 lost_max_ms=53.302 over_med_us=68.7 over_max_us=3300.9 over_max_rq_us=3237.2 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=24.3
# -> run variant=signal_first run=2 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1517 ready_first_seen_old=439 slept=483 by_signal=481 sig_blocked=294 late=1 late_noblk=1 lost=1 lost_blocked=1 lost_seen_has_sig=1 lost_freed_before_sleep=0 lost_pop_after_ready=1 lost_act_gt_steps=1 lost_act_med_ns=4389 lost_steps_med_ns=675 extra_waits=1 bad_rounds=0 steps_med_ns=675 act_span_med_ns=222 delay_med_us=1.0 delay_max_us=50057.7 noblk_med_us=0.8 noblk_max_us=1.2 blk_med_us=1.3 blk_max_us=9.0 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.058 lost_med_ms=50.054 lost_max_ms=50.054 over_med_us=57.0 over_max_us=57.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.1
# -> run variant=naive run=2 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=1 ready_first=1077 ready_first_seen_old=0 slept=923 by_signal=407 sig_blocked=232 late=0 late_noblk=0 lost=516 lost_blocked=516 lost_seen_has_sig=516 lost_freed_before_sleep=516 lost_pop_after_ready=516 lost_act_gt_steps=1 lost_act_med_ns=223 lost_steps_med_ns=728 extra_waits=0 bad_rounds=0 steps_med_ns=737 act_span_med_ns=222 delay_med_us=50014.1 delay_max_us=52523.1 noblk_med_us=1.2 noblk_max_us=2.3 blk_med_us=2.3 blk_max_us=23.1 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=50.017 lost_max_ms=52.523 over_med_us=16.7 over_max_us=2522.4 over_max_rq_us=2510.4 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=25.9
# -> run variant=ordered run=3 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5059 ready_first_seen_old=316 slept=4941 by_signal=4941 sig_blocked=4766 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=85 act_span_med_ns=389 delay_med_us=2.1 delay_max_us=15.9 noblk_med_us=0.4 noblk_max_us=4.7 blk_med_us=2.1 blk_max_us=15.9 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.2
# -> run variant=naive run=3 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5247 ready_first_seen_old=3 slept=4753 by_signal=4660 sig_blocked=4070 late=0 late_noblk=0 lost=93 lost_blocked=93 lost_seen_has_sig=93 lost_freed_before_sleep=93 lost_pop_after_ready=93 lost_act_gt_steps=0 lost_act_med_ns=362 lost_steps_med_ns=502 extra_waits=0 bad_rounds=0 steps_med_ns=140 act_span_med_ns=254 delay_med_us=3.6 delay_max_us=50096.6 noblk_med_us=0.5 noblk_max_us=1.4 blk_med_us=3.6 blk_max_us=30.4 blk_max_rq_us=22.7 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.066 lost_max_ms=50.097 over_med_us=65.2 over_max_us=96.4 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=4.9
# -> run variant=signal_first run=3 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5175 ready_first_seen_old=6 slept=4825 by_signal=4780 sig_blocked=3846 late=14 late_noblk=11 lost=31 lost_blocked=31 lost_seen_has_sig=31 lost_freed_before_sleep=23 lost_pop_after_ready=31 lost_act_gt_steps=30 lost_act_med_ns=696 lost_steps_med_ns=312 extra_waits=14 bad_rounds=0 steps_med_ns=138 act_span_med_ns=232 delay_med_us=2.1 delay_max_us=50113.5 noblk_med_us=0.2 noblk_max_us=0.7 blk_med_us=2.6 blk_max_us=122.7 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.065 lost_med_ms=50.065 lost_max_ms=50.113 over_med_us=65.0 over_max_us=113.5 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=2.5
# -> run variant=ordered run=3 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1590 ready_first_seen_old=695 slept=410 by_signal=410 sig_blocked=377 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=666 act_span_med_ns=279 delay_med_us=2.2 delay_max_us=10.3 noblk_med_us=1.2 noblk_max_us=2.5 blk_med_us=2.3 blk_max_us=10.3 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=3 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1039 ready_first_seen_old=0 slept=961 by_signal=428 sig_blocked=256 late=0 late_noblk=0 lost=533 lost_blocked=533 lost_seen_has_sig=533 lost_freed_before_sleep=533 lost_pop_after_ready=533 lost_act_gt_steps=3 lost_act_med_ns=241 lost_steps_med_ns=760 extra_waits=0 bad_rounds=0 steps_med_ns=760 act_span_med_ns=242 delay_med_us=50059.9 delay_max_us=50134.5 noblk_med_us=1.3 noblk_max_us=2.2 blk_med_us=2.3 blk_max_us=10.8 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=50.067 lost_max_ms=50.135 over_med_us=66.6 over_max_us=134.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=26.7
# -> run variant=signal_first run=3 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1536 ready_first_seen_old=530 slept=464 by_signal=463 sig_blocked=305 late=1 late_noblk=1 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=1 bad_rounds=0 steps_med_ns=675 act_span_med_ns=203 delay_med_us=1.2 delay_max_us=50056.5 noblk_med_us=0.8 noblk_max_us=1.1 blk_med_us=1.9 blk_max_us=6.6 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.057 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.1
# -> run variant=naive run=3 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=1 ready_first=1075 ready_first_seen_old=0 slept=925 by_signal=362 sig_blocked=182 late=0 late_noblk=0 lost=563 lost_blocked=563 lost_seen_has_sig=563 lost_freed_before_sleep=563 lost_pop_after_ready=563 lost_act_gt_steps=3 lost_act_med_ns=214 lost_steps_med_ns=729 extra_waits=0 bad_rounds=0 steps_med_ns=773 act_span_med_ns=210 delay_med_us=50014.9 delay_max_us=51206.0 noblk_med_us=1.1 noblk_max_us=2.4 blk_med_us=2.4 blk_max_us=13.4 blk_max_rq_us=0.0 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.018 lost_max_ms=51.206 over_med_us=17.0 over_max_us=1204.7 over_max_rq_us=1195.3 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=28.2
# -> run variant=ordered run=4 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5113 ready_first_seen_old=184 slept=4887 by_signal=4887 sig_blocked=4615 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=101 act_span_med_ns=387 delay_med_us=2.0 delay_max_us=144.8 noblk_med_us=0.6 noblk_max_us=2.5 blk_med_us=2.1 blk_max_us=144.8 blk_max_rq_us=122.6 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.2
# -> run variant=naive run=4 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5383 ready_first_seen_old=6 slept=4617 by_signal=4516 sig_blocked=3897 late=0 late_noblk=0 lost=101 lost_blocked=101 lost_seen_has_sig=101 lost_freed_before_sleep=101 lost_pop_after_ready=101 lost_act_gt_steps=1 lost_act_med_ns=380 lost_steps_med_ns=581 extra_waits=0 bad_rounds=0 steps_med_ns=200 act_span_med_ns=223 delay_med_us=3.0 delay_max_us=53353.1 noblk_med_us=0.6 noblk_max_us=3.5 blk_med_us=3.6 blk_max_us=1576.8 blk_max_rq_us=1571.9 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.067 lost_max_ms=53.353 over_med_us=66.5 over_max_us=3352.3 over_max_rq_us=3292.3 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=5.3
# -> run variant=signal_first run=4 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5495 ready_first_seen_old=0 slept=4505 by_signal=4491 sig_blocked=3704 late=10 late_noblk=9 lost=4 lost_blocked=4 lost_seen_has_sig=4 lost_freed_before_sleep=4 lost_pop_after_ready=4 lost_act_gt_steps=3 lost_act_med_ns=682 lost_steps_med_ns=653 extra_waits=10 bad_rounds=0 steps_med_ns=133 act_span_med_ns=220 delay_med_us=1.4 delay_max_us=50096.9 noblk_med_us=0.3 noblk_max_us=1.5 blk_med_us=1.9 blk_max_us=15.3 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.065 lost_med_ms=50.064 lost_max_ms=50.069 over_med_us=63.5 over_max_us=69.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.9
# -> run variant=ordered run=4 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1633 ready_first_seen_old=663 slept=367 by_signal=367 sig_blocked=292 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=698 act_span_med_ns=215 delay_med_us=2.2 delay_max_us=8.9 noblk_med_us=1.2 noblk_max_us=2.5 blk_med_us=2.6 blk_max_us=8.9 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=4 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1070 ready_first_seen_old=0 slept=930 by_signal=408 sig_blocked=226 late=0 late_noblk=0 lost=522 lost_blocked=522 lost_seen_has_sig=522 lost_freed_before_sleep=522 lost_pop_after_ready=522 lost_act_gt_steps=2 lost_act_med_ns=223 lost_steps_med_ns=728 extra_waits=0 bad_rounds=0 steps_med_ns=731 act_span_med_ns=221 delay_med_us=50064.1 delay_max_us=52221.7 noblk_med_us=1.1 noblk_max_us=2.2 blk_med_us=2.3 blk_max_us=18.7 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=50.068 lost_max_ms=52.222 over_med_us=67.2 over_max_us=2220.9 over_max_rq_us=2156.9 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=26.2
# -> run variant=signal_first run=4 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1499 ready_first_seen_old=469 slept=501 by_signal=500 sig_blocked=317 late=1 late_noblk=1 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=1 bad_rounds=0 steps_med_ns=660 act_span_med_ns=184 delay_med_us=0.9 delay_max_us=50064.2 noblk_med_us=0.7 noblk_max_us=1.3 blk_med_us=1.2 blk_max_us=12.7 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.064 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.1
# -> run variant=naive run=4 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=1 ready_first=1075 ready_first_seen_old=0 slept=925 by_signal=409 sig_blocked=226 late=0 late_noblk=0 lost=516 lost_blocked=516 lost_seen_has_sig=516 lost_freed_before_sleep=516 lost_pop_after_ready=516 lost_act_gt_steps=1 lost_act_med_ns=225 lost_steps_med_ns=720 extra_waits=0 bad_rounds=0 steps_med_ns=736 act_span_med_ns=224 delay_med_us=50012.8 delay_max_us=50184.1 noblk_med_us=1.2 noblk_max_us=10.9 blk_med_us=2.3 blk_max_us=27.9 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=50.016 lost_max_ms=50.184 over_med_us=15.5 over_max_us=183.7 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=25.9
# -> run variant=ordered run=5 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5337 ready_first_seen_old=396 slept=4663 by_signal=4663 sig_blocked=4375 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=115 act_span_med_ns=219 delay_med_us=2.1 delay_max_us=12.0 noblk_med_us=0.4 noblk_max_us=2.5 blk_med_us=2.1 blk_max_us=12.0 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.2
# -> run variant=naive run=5 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5209 ready_first_seen_old=8 slept=4791 by_signal=4718 sig_blocked=4129 late=0 late_noblk=0 lost=73 lost_blocked=73 lost_seen_has_sig=73 lost_freed_before_sleep=73 lost_pop_after_ready=73 lost_act_gt_steps=0 lost_act_med_ns=307 lost_steps_med_ns=498 extra_waits=0 bad_rounds=0 steps_med_ns=130 act_span_med_ns=261 delay_med_us=3.6 delay_max_us=50111.8 noblk_med_us=0.5 noblk_max_us=2.1 blk_med_us=3.6 blk_max_us=448.7 blk_max_rq_us=438.7 blk_signal_med_us=0.7 late_med_ms=0.000 lost_med_ms=50.065 lost_max_ms=50.112 over_med_us=64.7 over_max_us=111.4 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=3.9
# -> run variant=signal_first run=5 rounds=10000 span_ns=1000 pause_ns=0 recheck_ms=50 slack_ns=50000 ready_first=5130 ready_first_seen_old=12 slept=4870 by_signal=4829 sig_blocked=4001 late=15 late_noblk=15 lost=26 lost_blocked=26 lost_seen_has_sig=26 lost_freed_before_sleep=19 lost_pop_after_ready=26 lost_act_gt_steps=26 lost_act_med_ns=456 lost_steps_med_ns=255 extra_waits=15 bad_rounds=0 steps_med_ns=137 act_span_med_ns=250 delay_med_us=2.2 delay_max_us=50105.7 noblk_med_us=0.3 noblk_max_us=6.3 blk_med_us=2.6 blk_max_us=15.4 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=50.066 lost_med_ms=50.064 lost_max_ms=50.073 over_med_us=64.5 over_max_us=73.1 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=2.3
# -> run variant=ordered run=5 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1548 ready_first_seen_old=605 slept=452 by_signal=452 sig_blocked=384 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=672 act_span_med_ns=295 delay_med_us=2.5 delay_max_us=15.4 noblk_med_us=1.3 noblk_max_us=5.5 blk_med_us=2.6 blk_max_us=15.4 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=5 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1042 ready_first_seen_old=0 slept=958 by_signal=430 sig_blocked=268 late=0 late_noblk=0 lost=528 lost_blocked=528 lost_seen_has_sig=528 lost_freed_before_sleep=528 lost_pop_after_ready=528 lost_act_gt_steps=1 lost_act_med_ns=219 lost_steps_med_ns=724 extra_waits=0 bad_rounds=0 steps_med_ns=731 act_span_med_ns=216 delay_med_us=50060.0 delay_max_us=51971.1 noblk_med_us=1.1 noblk_max_us=2.8 blk_med_us=2.3 blk_max_us=113.7 blk_max_rq_us=0.0 blk_signal_med_us=0.6 late_med_ms=0.000 lost_med_ms=50.067 lost_max_ms=51.971 over_med_us=66.7 over_max_us=1970.7 over_max_rq_us=1910.4 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=26.5
# -> run variant=signal_first run=5 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=50000 ready_first=1515 ready_first_seen_old=456 slept=485 by_signal=485 sig_blocked=274 late=0 late_noblk=0 lost=0 lost_blocked=0 lost_seen_has_sig=0 lost_freed_before_sleep=0 lost_pop_after_ready=0 lost_act_gt_steps=0 lost_act_med_ns=0 lost_steps_med_ns=0 extra_waits=0 bad_rounds=0 steps_med_ns=696 act_span_med_ns=174 delay_med_us=1.1 delay_max_us=6.7 noblk_med_us=0.9 noblk_max_us=4.4 blk_med_us=1.8 blk_max_us=6.7 blk_max_rq_us=0.0 blk_signal_med_us=0.0 late_med_ms=0.000 lost_med_ms=0.000 lost_max_ms=0.000 over_med_us=0.0 over_max_us=0.0 over_max_rq_us=0.0 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=0.0
# -> run variant=naive run=5 rounds=2000 span_ns=1000 pause_ns=500 recheck_ms=50 slack_ns=1 ready_first=1043 ready_first_seen_old=0 slept=957 by_signal=436 sig_blocked=276 late=0 late_noblk=0 lost=521 lost_blocked=521 lost_seen_has_sig=521 lost_freed_before_sleep=521 lost_pop_after_ready=521 lost_act_gt_steps=0 lost_act_med_ns=236 lost_steps_med_ns=770 extra_waits=0 bad_rounds=0 steps_med_ns=761 act_span_med_ns=238 delay_med_us=50011.0 delay_max_us=52786.7 noblk_med_us=1.3 noblk_max_us=10.4 blk_med_us=2.2 blk_max_us=21.1 blk_max_rq_us=0.0 blk_signal_med_us=0.5 late_med_ms=0.000 lost_med_ms=50.017 lost_max_ms=52.787 over_med_us=16.9 over_max_us=2786.1 over_max_rq_us=2779.6 waiter_cpu=2/2 freer_cpu=4/4 elapsed_s=26.1
# -> load after: 3.09 3.03 2.68
python3 -I sum.py runs.txt
# -> ordered pause_ns=0 slack_ns=50000: runs=5 rounds/run=10000
# ->   steps_ns (median per run): 102 [85-125]; freer act_span_ns (median per run): 372 [219-389]
# ->   ready_first: 5123 [5059-5337]; seen_old per run: 185,425,316,184,396, median 316 [184-425], total=1506, window 63.2 [36.8-85.0] ns
# ->   waited: 4877 [4663-4941]; by_signal: 4877 [4663-4941] (blocked 4607 [4375-4766]); late per run: 0,0,0,0,0 (noblk total=0); extra_waits=0 bad_rounds=0
# ->   lost per run: 0,0,0,0,0; median 0 [0-0]; total=0 of 50000 rounds; window 0.0 [0.0-0.0] ns
# ->   lost checks: seen_has_sig=0 freed_before_sleep=0 pop_after_ready=0 blocked=0 act_gt_steps=0
# ->   delay all waited rounds: median 2.1 [2.0-2.1] us, max 15.9 [12.0-144.8] us
# ->   delay signal blocked: median 2.1 [2.1-2.1] us, max 15.9 [12.0-144.8] us; noblk median 0.5 [0.4-0.6] us; pop->signal() median 0.5 [0.5-0.6] us
# -> naive pause_ns=0 slack_ns=50000: runs=5 rounds/run=10000
# ->   steps_ns (median per run): 197 [130-200]; freer act_span_ns (median per run): 254 [223-394]
# ->   ready_first: 5247 [5130-5383]; seen_old per run: 7,14,3,6,8, median 7 [3-14], total=38, window 1.4 [0.6-2.8] ns
# ->   waited: 4753 [4617-4870]; by_signal: 4660 [4516-4804] (blocked 4070 [3892-4281]); late per run: 0,0,0,0,0 (noblk total=0); extra_waits=0 bad_rounds=0
# ->   lost per run: 106,66,93,101,73; median 93 [66-106]; total=439 of 50000 rounds; window 18.6 [13.2-21.2] ns
# ->   lost checks: seen_has_sig=439 freed_before_sleep=439 pop_after_ready=439 blocked=439 act_gt_steps=2
# ->   delay all waited rounds: median 3.6 [3.0-3.7] us, max 50125.5 [50096.6-53353.1] us
# ->   delay signal blocked: median 3.6 [3.6-3.8] us, max 100.9 [30.4-1576.8] us; noblk median 0.6 [0.5-0.8] us; pop->signal() median 0.7 [0.7-0.7] us
# ->   lost rounds (runs with lost>0: 5): act_span median 362 [307-380] ns, steps median 528 [498-622] ns
# ->   delay lost: median 50.067 [50.065-50.069] ms, max 50.126 [50.097-53.353] ms; late after deadline: median 66.5 [64.7-69.0] us, max 125.3 [96.4-3352.3] us
# -> signal_first pause_ns=0 slack_ns=50000: runs=5 rounds/run=10000
# ->   steps_ns (median per run): 137 [117-141]; freer act_span_ns (median per run): 232 [220-328]
# ->   ready_first: 5175 [5104-5495]; seen_old per run: 33,2,6,0,12, median 6 [0-33], total=53, window 1.2 [0.0-6.6] ns
# ->   waited: 4825 [4505-4896]; by_signal: 4780 [4491-4870] (blocked 3846 [3704-4074]); late per run: 6,11,14,10,15 (noblk total=45); extra_waits=56 bad_rounds=0
# ->   lost per run: 67,15,31,4,26; median 26 [4-67]; total=143 of 50000 rounds; window 5.2 [0.8-13.4] ns
# ->   lost checks: seen_has_sig=143 freed_before_sleep=97 pop_after_ready=143 blocked=143 act_gt_steps=137
# ->   delay all waited rounds: median 2.1 [1.4-2.6] us, max 50107.8 [50096.9-50447.6] us
# ->   delay signal blocked: median 2.6 [1.9-2.8] us, max 19.4 [15.3-3603.7] us; noblk median 0.3 [0.2-0.4] us
# ->   lost rounds (runs with lost>0: 5): act_span median 682 [456-761] ns, steps median 404 [255-653] ns
# ->   delay lost: median 50.065 [50.064-50.069] ms, max 50.096 [50.069-50.448] ms; late after deadline: median 65.0 [63.5-68.8] us, max 95.6 [69.0-447.5] us
# ->   delay late (runs with late>0: 5): median 50.066 [50.065-50.068] ms
# -> ordered pause_ns=500 slack_ns=50000: runs=5 rounds/run=2000
# ->   steps_ns (median per run): 672 [665-698]; freer act_span_ns (median per run): 268 [215-295]
# ->   ready_first: 1590 [1548-1633]; seen_old per run: 608,632,695,663,605, median 632 [605-695], total=3203, window 632.3 [605.3-695.3] ns
# ->   waited: 410 [367-452]; by_signal: 410 [367-452] (blocked 347 [292-384]); late per run: 0,0,0,0,0 (noblk total=0); extra_waits=0 bad_rounds=0
# ->   lost per run: 0,0,0,0,0; median 0 [0-0]; total=0 of 10000 rounds; window 0.0 [0.0-0.0] ns
# ->   lost checks: seen_has_sig=0 freed_before_sleep=0 pop_after_ready=0 blocked=0 act_gt_steps=0
# ->   delay all waited rounds: median 2.4 [2.2-2.6] us, max 10.3 [8.5-15.4] us
# ->   delay signal blocked: median 2.6 [2.3-2.7] us, max 10.3 [8.5-15.4] us; noblk median 1.2 [1.1-1.3] us; pop->signal() median 0.6 [0.6-0.6] us
# -> naive pause_ns=500 slack_ns=50000: runs=5 rounds/run=2000
# ->   steps_ns (median per run): 731 [714-760]; freer act_span_ns (median per run): 216 [202-242]
# ->   ready_first: 1065 [1039-1073]; seen_old per run: 0,0,0,0,0, median 0 [0-0], total=0, window 0.0 [0.0-0.0] ns
# ->   waited: 935 [927-961]; by_signal: 430 [408-442] (blocked 256 [226-268]); late per run: 0,0,0,0,0 (noblk total=0); extra_waits=0 bad_rounds=0
# ->   lost per run: 504,485,533,522,528; median 522 [485-533]; total=2572 of 10000 rounds; window 522.3 [485.2-533.3] ns
# ->   lost checks: seen_has_sig=2572 freed_before_sleep=2572 pop_after_ready=2572 blocked=2572 act_gt_steps=11
# ->   delay all waited rounds: median 50060.2 [50059.9-50064.1] us, max 51971.1 [50134.5-53301.5] us
# ->   delay signal blocked: median 2.3 [2.2-2.3] us, max 18.7 [10.1-113.7] us; noblk median 1.1 [1.1-1.3] us; pop->signal() median 0.5 [0.5-0.6] us
# ->   lost rounds (runs with lost>0: 5): act_span median 219 [202-241] ns, steps median 724 [704-760] ns
# ->   delay lost: median 50.068 [50.067-50.069] ms, max 51.971 [50.135-53.302] ms; late after deadline: median 67.2 [66.6-68.7] us, max 1970.7 [134.0-3300.9] us
# -> signal_first pause_ns=500 slack_ns=50000: runs=5 rounds/run=2000
# ->   steps_ns (median per run): 675 [658-696]; freer act_span_ns (median per run): 184 [174-222]
# ->   ready_first: 1515 [1493-1536]; seen_old per run: 478,439,530,469,456, median 469 [439-530], total=2372, window 469.2 [439.2-530.3] ns
# ->   waited: 485 [464-507]; by_signal: 485 [463-506] (blocked 305 [274-317]); late per run: 1,1,1,1,0 (noblk total=4); extra_waits=4 bad_rounds=0
# ->   lost per run: 0,1,0,0,0; median 0 [0-1]; total=1 of 10000 rounds; window 0.0 [0.0-1.0] ns
# ->   lost checks: seen_has_sig=1 freed_before_sleep=0 pop_after_ready=1 blocked=1 act_gt_steps=1
# ->   delay all waited rounds: median 1.0 [0.9-1.2] us, max 50056.5 [6.7-50064.2] us
# ->   delay signal blocked: median 1.6 [1.2-1.9] us, max 7.5 [6.6-12.7] us; noblk median 0.8 [0.7-0.9] us
# ->   lost rounds (runs with lost>0: 1): act_span median 4389 [4389-4389] ns, steps median 675 [675-675] ns
# ->   delay lost: median 50.054 [50.054-50.054] ms, max 50.054 [50.054-50.054] ms; late after deadline: median 57.0 [57.0-57.0] us, max 57.0 [57.0-57.0] us
# ->   delay late (runs with late>0: 4): median 50.058 [50.053-50.064] ms
# -> naive pause_ns=500 slack_ns=1: runs=5 rounds/run=2000
# ->   steps_ns (median per run): 737 [734-773]; freer act_span_ns (median per run): 222 [210-238]
# ->   ready_first: 1075 [1043-1077]; seen_old per run: 0,0,0,0,0, median 0 [0-0], total=0, window 0.0 [0.0-0.0] ns
# ->   waited: 925 [923-957]; by_signal: 409 [362-436] (blocked 232 [182-276]); late per run: 0,0,0,0,0 (noblk total=0); extra_waits=0 bad_rounds=0
# ->   lost per run: 527,516,563,516,521; median 521 [516-563]; total=2643 of 10000 rounds; window 521.3 [516.3-563.3] ns
# ->   lost checks: seen_has_sig=2643 freed_before_sleep=2643 pop_after_ready=2643 blocked=2643 act_gt_steps=7
# ->   delay all waited rounds: median 50012.8 [50011.0-50014.9] us, max 52423.7 [50184.1-52786.7] us
# ->   delay signal blocked: median 2.3 [2.2-2.4] us, max 21.1 [13.4-27.9] us; noblk median 1.2 [1.1-1.3] us; pop->signal() median 0.6 [0.5-0.7] us
# ->   lost rounds (runs with lost>0: 5): act_span median 223 [214-236] ns, steps median 728 [720-770] ns
# ->   delay lost: median 50.017 [50.016-50.018] ms, max 52.424 [50.184-52.787] ms; late after deadline: median 16.9 [15.5-17.9] us, max 2423.2 [183.7-2786.1] us
```

</details>

Số vòng mất tín hiệu của từng lần chạy và tổng của 5 lần chạy. Hai cột thời gian là trung vị của 5 lần chạy:

<div align="center">

| Thứ tự | Chèn giữa hai bước (ns) | Số vòng | Vòng mất tín hiệu, từng lần chạy | Tổng | Trễ khi thức nhờ `signal()` (µs) | Trễ của vòng mất tín hiệu (ms) |
|:---|---:|---:|:---|---:|---:|---:|
| `ordered` | 0 | 50000 | 0, 0, 0, 0, 0 | 0 | 2.1 | - |
| `naive` | 0 | 50000 | 106, 66, 93, 101, 73 | 439 | 3.6 | 50.067 |
| `signal_first` | 0 | 50000 | 67, 15, 31, 4, 26 | 143 | 2.6 | 50.065 |
| `ordered` | 500 | 10000 | 0, 0, 0, 0, 0 | 0 | 2.6 | - |
| `naive` | 500 | 10000 | 504, 485, 533, 522, 528 | 2572 | 2.3 | 50.068 |
| `signal_first` | 500 | 10000 | 0, 1, 0, 0, 0 | 1 | 1.6 | 50.054 |

</div>

- **`ordered` không mất vòng nào.** Ở cả 10 lần chạy, mọi lần gọi `wait_for_change` đều kết thúc nhờ `signal()`.
- **`naive` mất vòng ở mọi lần chạy.** Ở mọi vòng mất, các điều kiểm đều đúng: `s` đã chứa lần báo, lần `ready()` đầu tiên còn thấy 5 phần tử, phần tử đã được pop trước lúc chờ, và waiter thật sự ngủ trong condvar tới deadline. Tức pop và `signal()` cùng rơi vào giữa `ready()` và `seen()`. Vòng mất không treo, vì sau deadline lần kiểm lại thấy vị từ đúng. Cái giá là trễ 50.067 ms thay vì vài µs. Trễ khi thức nhờ `signal()` của `naive` là 3.6 µs, cao hơn 2.1 µs của `ordered` trong cùng phiên đo, và lab chưa giải thích chênh lệch này.
- **Cửa sổ thua đổi giữa các lần chạy.** off phân bố đều trên 2001 ns, nên số vòng mất chia số vòng, nhân 2001 ns, là độ rộng của khoảng thời điểm pop gây mất. Không chèn, khoảng đó là 13.2-21.2 ns tùy lần chạy, trung vị 18.6 ns. Chèn 500 ns thì nó là 485-533 ns, trung vị 522 ns. Thời gian chèn giữa hai bước gần như cộng thẳng vào cửa sổ.
- **`signal_first` cũng mất vòng, dù waiter đi đúng thứ tự `ordered`.** Không chèn, nó mất 4-67 vòng mỗi lần chạy, tổng 143 trên 50000. Ở mọi vòng mất, `s` đã chứa lần báo, còn lần `ready()` đầu tiên vẫn thấy 5 phần tử. Để thua, khoảng từ `signal()` tới lúc pop xong của bên báo phải phủ cả hai bước đầu của waiter. Điều đó đúng ở 137 trên 143 vòng mất, với trung vị 682 ns so với 404 ns. Thêm 56 vòng khác, lần chờ đầu trả về vì bộ đếm đã đổi, nhưng pop chưa xảy ra, nên lần chờ thứ hai chạy tới deadline. Tổng cộng 199 trên 50000 vòng thức muộn 50 ms. Chèn 500 ns làm hai bước của waiter dài 675 ns, hơn khoảng 184 ns của bên báo, nên chỉ còn 1 vòng mất và 4 vòng thức muộn trên 10000.
- **`ordered` bắt được đúng những vòng mà `naive` sẽ mất.** Có những vòng thay đổi rơi vào giữa `seen()` và `ready()`: `s` chưa chứa lần báo, nhưng `ready()` thấy vị từ đúng nên không cần chờ. `ordered` có trung vị 316 vòng như vậy trên 10000 khi không chèn, và 632 trên 2000 khi chèn 500 ns.
- **Vòng mất trễ hơn deadline khoảng 67 µs, phần lớn là timer slack.** Trễ 50.067 ms của `naive` gồm 50 ms deadline và 66.5 µs nổ muộn (trung vị). Với timer slack 1 ns, trễ còn 50.017 ms và nổ muộn 16.9 µs. Số vòng mất gần như không đổi (2643 so với 2572 trên 10000), vì slack chỉ tác động lên deadline.

MDD dùng đúng thứ tự `ordered` này cho thread duyệt file. Vị từ của nó đọc hai container thuộc hai mutex khác nhau (mục 9.1).

## 8. Biến thể

### 8.1. Lấy cả lô

Consumer có thể lấy mọi phần tử đang có trong một lần giữ mutex, bằng cách đổi container rỗng của nó với container của hàng:

```cpp
std::vector<long> take_all() {
    std::unique_lock<std::mutex> lk(m);
    while (items.empty() && !closed) not_empty.wait(lk);
    std::vector<long> out;
    out.swap(items);                          // every queued item in one lock
    lk.unlock();
    not_full.notify_all();                    // many slots freed: wake every producer
    return out;
}
```

Mỗi lô chỉ tốn một lần lock thay vì một lần cho mỗi phần tử. Việc xử lý cả lô diễn ra ngoài khóa. Vì một lần lấy giải phóng nhiều chỗ, mọi producer đang chờ đều có thể đi tiếp, nên lệnh notify là `notify_all`. Đẩy cả lô k phần tử cũng vậy: tới k consumer có thể đi tiếp, nên dùng `not_empty.notify_all()`. Quy tắc chọn notify này nằm ở [condition_variable.md mục 8](../condition_variable/condition_variable.md), nên mục này không có lab riêng. MDD lấy cả lô ở hai chỗ: mdproxy trả cả danh sách kết quả trong một lần gọi (mục 9.2), và backend đẩy cả lô kết quả cho các thread xử lý (mục 9.4).

### 8.2. Pipeline nhiều chặng

Pipeline là chuỗi hàng đợi. Mỗi chặng là consumer của hàng trước và producer của hàng sau. Khi mọi hàng đều có giới hạn, chặng cuối chậm làm hàng của nó đầy. Chặng trước nó bị chặn trên `not_full`, rồi tới lượt hàng của chặng trước đầy. Backpressure cứ thế lan ngược về nguồn. Số phần tử trong cả pipeline không vượt tổng sức chứa các hàng, cộng một phần tử cho mỗi thread của các chặng: phần tử nó đang xử lý, hay đang cầm khi bị chặn trên push. Đó cũng là cách đếm n ở mục 6.3. Chỉ một hàng không giới hạn trong chuỗi cũng đủ cắt đường lan đó. Phần việc tồn đọng khi đó dồn vào hàng ấy, như ở mục 6.1. Mục này không có lab riêng. Pipeline quét file của MDD ở mục 9 là một chuỗi như vậy, đi qua hai process.

### 8.3. Thread pool

Thread pool là producer-consumer với phần tử là việc cần chạy. Bên gửi đẩy một hàm vào hàng, các thread của pool lấy ra và chạy. `boost::asio::thread_pool` ở tag `boost-1.91.0`, bản mà DTK dùng, làm như sau:

- **Mỗi thread chạy vòng lặp của scheduler.** Exception thoát khỏi một việc làm cả process gọi `std::terminate()` ([`thread_pool.ipp`, dòng 29-47](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L29-L47)). Pool mặc định có số thread bằng 2 lần `hardware_concurrency` ([dòng 53-67](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L53-L67)).
- **`post` là push không bao giờ chờ.** Nó lock `mutex_`, thêm việc vào `op_queue_` rồi đánh thức một thread đang rảnh ([`scheduler.ipp`, dòng 354-375](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/impl/scheduler.ipp#L354-L375), [dòng 670-682](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/impl/scheduler.ipp#L670-L682)). `op_queue_` là danh sách liên kết không có sức chứa ([`op_queue.hpp`, dòng 104-117](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/op_queue.hpp#L104-L117)), nên pool không có backpressure.
- **Thread rảnh chờ trên `wakeup_event_`.** Đó là một event bọc condvar, `posix_event` trên Linux và `win_event` trên Windows ([`scheduler.ipp`, dòng 457-527](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/impl/scheduler.ipp#L457-L527), [`event.hpp`, dòng 35-43](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/event.hpp#L35-L43)). Trước khi chạy một việc, thread đánh thức thêm một thread khác nếu hàng còn việc.
- **`join()` là drain.** `outstanding_work_` đếm việc chưa xong. Pool tự cộng thêm một đơn vị lúc bắt đầu, nên thread vẫn chờ khi hàng rỗng. `join()` trả đơn vị đó, và scheduler dừng khi bộ đếm về 0 ([`thread_pool.ipp`, dòng 128-136](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L128-L136), [`scheduler.hpp`, dòng 95-110](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/scheduler.hpp#L95-L110)).
- **`stop()` là abort.** Nó đặt `stopped_` rồi đánh thức mọi thread ([`scheduler.ipp`, dòng 318-322](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/impl/scheduler.ipp#L318-L322)). Tài liệu ghi rõ: "pending function objects may be never be invoked" ([`thread_pool.hpp`, dòng 174-179](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/thread_pool.hpp#L174-L179)).
- **Destructor gọi `stop()` trước `join()`.** Việc còn trong hàng khi pool bị hủy mà chưa `join()` có thể không bao giờ chạy ([`thread_pool.ipp`, dòng 102-107](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L102-L107)).

Các quy tắc trên chạy được trên một pool thật. Máy đo chỉ có header của Boost 1.74 (Asio 1.18.0), không phải 1.91, nên lab chạy với 1.74. Bốn phần mà các quy tắc dựa vào gần như giống nhau ở hai bản:

<div align="center">

| Phần của `thread_pool` | Boost 1.74 | Boost 1.91 |
|:---|:---|:---|
| Destructor | [`stop(); join();`, dòng 98-102](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/thread_pool.ipp#L98-L102) | [`stop(); join(); shutdown();`, dòng 102-107](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L102-L107) |
| `stop()` | [`scheduler_.stop();`, dòng 104-107](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/thread_pool.ipp#L104-L107) | [`scheduler_.stop();`, dòng 116-119](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L116-L119) |
| `join()` | [dòng 116-123](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/thread_pool.ipp#L116-L123) | [dòng 128-136](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L128-L136) |
| Hàm mỗi thread của pool chạy | [dòng 28-48](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/thread_pool.ipp#L28-L48) | [dòng 29-49](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L29-L49) |

</div>

Destructor của 1.91 tự gọi `shutdown()`. Ở 1.74, lời gọi đó chạy ngay sau, từ destructor của lớp cha `execution_context` ([`execution_context.ipp`, dòng 32-37](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/execution_context.ipp#L32-L37)). Ở cả hai bản, `stop()` đi trước `join()`. `join()` khác điều kiện kiểm, nhưng cùng thân: trả đơn vị việc thêm rồi join các thread. Hàm của mỗi thread giống hệt: `run()` nằm trong `try`, và `catch (...)` gọi `std::terminate()`.

Chương trình dưới đây tạo pool 2 thread rồi post 100 việc. Mỗi việc ngủ 1 ms rồi tăng bộ đếm `done`. Mỗi việc mang một đối tượng đếm, nên việc bị hủy mà chưa chạy được đếm vào `dropped`. Ngay trước destructor, chương trình ghi số việc đã bắt đầu và đã xong, rồi đo thời gian hủy pool. Mỗi biến thể đổi một đầu vào:

- `join`: gọi `join()` trước destructor.
- `destroy`: để destructor chạy ngay sau lần post cuối.
- `destroy_warm`: như `destroy`, nhưng chờ 5 ms giữa lúc tạo pool và lần post đầu, để cả hai thread đã chờ sẵn.
- `destroy_late`: như `destroy`, nhưng chờ 20 ms giữa lần post cuối và destructor.
- `throw`: như `join`, nhưng việc thứ 50 ném `std::runtime_error`.

Mỗi biến thể chạy 5 lần, riêng `throw` chạy 2 lần. Thêm một lần `throw` chạy trong gdb để thấy frame nào gọi `std::terminate()`:

<details>
<summary>Code (asio_pool.cpp)</summary>

```cpp
// asio_pool.cpp: what happens to the jobs queued in a boost::asio::thread_pool
// when the pool is joined, when it is destroyed without join(), and when a
// job throws. A pool of 2 threads gets 100 jobs; each job sleeps 1 ms, then
// increments the counter "done".
// A job destroyed without having run is counted in "dropped" (a tracker
// object owned by the job's lambda).
// Variants (one input changes):
//   join         pool.join(), then the destructor
//   destroy      the destructor right after the last post, no join()
//   destroy_late as destroy, but main sleeps 20 ms after the last post
//   destroy_warm as destroy, but main sleeps 5 ms between the pool's
//                construction and the first post (threads already waiting)
//   throw        as join, but job 50 throws std::runtime_error
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread asio_pool.cpp -o asio_pool
// Run:   ./asio_pool join | destroy | destroy_warm | destroy_late | throw
// Control for throw: the same build with -g (-o asio_pool_g) run under gdb
// shows the frame that calls std::terminate.
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/version.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>

using clk = std::chrono::steady_clock;

static std::atomic<int> started{0};
static std::atomic<int> done{0};
static std::atomic<int> dropped{0};

// Owned by a job; counts the job as dropped if it is destroyed before it ran.
struct tracker {
  bool armed = true;
  tracker() = default;
  tracker(tracker&& o) noexcept : armed(o.armed) { o.armed = false; }
  tracker(const tracker&) = delete;
  ~tracker() {
    if (armed) dropped++;
  }
};

static double us_since(clk::time_point t) {
  return std::chrono::duration<double, std::micro>(clk::now() - t).count();
}

int main(int argc, char** argv) {
  const char* variant = argc > 1 ? argv[1] : "join";
  const bool do_join = !std::strcmp(variant, "join") || !std::strcmp(variant, "throw");
  const bool do_throw = !std::strcmp(variant, "throw");
  const bool late = !std::strcmp(variant, "destroy_late");
  const bool warm = !std::strcmp(variant, "destroy_warm");
  const int jobs = 100;
  std::printf("boost=%s variant=%s threads=2 jobs=%d\n", BOOST_LIB_VERSION, variant, jobs);
  std::fflush(stdout);

  double post_us = 0, join_ms = 0, age_us = 0, dtor_us = 0;
  int started_at_dtor = 0, done_at_dtor = 0;
  clk::time_point t_dtor;
  clk::time_point t_pool = clk::now();
  {
    boost::asio::thread_pool pool(2);
    if (warm) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    clk::time_point t0 = clk::now();
    for (int i = 0; i < jobs; i++) {
      boost::asio::post(pool, [t = tracker{}, i, do_throw]() mutable {
        t.armed = false;
        started++;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (do_throw && i == 50) {
          std::fprintf(stderr, "job 50 throws; done=%d\n", done.load());
          throw std::runtime_error("job 50 failed");
        }
        done++;
      });
    }
    post_us = us_since(t0);
    if (late) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (do_join) {
      clk::time_point tj = clk::now();
      pool.join();
      join_ms = us_since(tj) / 1000.0;
    }
    started_at_dtor = started.load();
    done_at_dtor = done.load();
    t_dtor = clk::now();
    age_us = std::chrono::duration<double, std::micro>(t_dtor - t_pool).count();
  }  // ~thread_pool and ~execution_context run here
  dtor_us = us_since(t_dtor);

  std::printf("variant=%s post_us=%.0f join_ms=%.1f age_us=%.0f started_at_dtor=%d "
              "done_at_dtor=%d dtor_us=%.0f done=%d dropped=%d done+dropped=%d\n",
              variant, post_us, join_ms, age_us, started_at_dtor, done_at_dtor, dtor_us,
              done.load(), dropped.load(), done.load() + dropped.load());
  return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: runs asio_pool round-robin, 5 runs of join, destroy, destroy_warm and
# destroy_late, then 2 runs of throw. Every run line goes to runs.txt for sum.py.
# Run: ./run.sh
# Each run holds the shared lab lock (dtor_us and join_ms are times).
lock=${LOCK:-/tmp/lab.lock}
cpu=/sys/devices/system/cpu
echo "ac_online=$(cat /sys/class/power_supply/AC/online)" \
  "governor=$(sort -u "${cpu}"/cpu*/cpufreq/scaling_governor | paste -sd,)" \
  "epp=$(sort -u "${cpu}"/cpu*/cpufreq/energy_performance_preference | paste -sd,)" \
  "no_turbo=$(cat "${cpu}/intel_pstate/no_turbo")"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
rm -f runs.txt
for r in 1 2 3 4 5; do
  for v in join destroy destroy_warm destroy_late; do
    flock "${lock}" ./asio_pool "${v}" | sed "s/^/run=${r} /" | tee -a runs.txt
  done
done
for r in 1 2; do
  flock "${lock}" ./asio_pool throw 2>&1 | sed "s/^/run=${r} /"
  st=${PIPESTATUS[0]}
  echo "run=${r} variant=throw exit=${st}" | tee -a runs.txt
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# sum.py: per variant, the number of runs, the count of each outcome
# ("done" jobs for the pool variants, the exit status for throw) and the
# median [min-max] of done, dtor_us and join_ms; also how many runs account
# for every job (done+dropped=100) and how many ran exactly the jobs that had
# started before the destructor (done=started_at_dtor).
# Run: python3 sum.py runs.txt
import statistics
import sys
from collections import Counter, defaultdict

rows = defaultdict(list)
for line in open(sys.argv[1]):
    kv = dict(f.split("=", 1) for f in line.split() if "=" in f)
    if "exit" in kv or "done" in kv:
        rows[kv["variant"]].append(kv)

def med(vals):
    return "%g [%g-%g]" % (statistics.median(vals), min(vals), max(vals))

for v in ["join", "destroy", "destroy_warm", "destroy_late", "throw"]:
    rs = rows[v]
    if v == "throw":
        c = Counter(r["exit"] for r in rs)
        print("%-12s runs=%d exit: %s" % (v, len(rs), ", ".join("%s x%d" % kv for kv in sorted(c.items()))))
        continue
    done = [int(r["done"]) for r in rs]
    c = Counter(done)
    total_ok = sum(1 for r in rs if r["done+dropped"] == "100")
    same = sum(1 for r in rs if r["done"] == r["started_at_dtor"])
    print("%-12s runs=%d done: %s | done median %s | dtor_us %s | join_ms %s"
          % (v, len(rs), ", ".join("%d x%d" % kv for kv in sorted(c.items())), med(done),
             med([float(r["dtor_us"]) for r in rs]), med([float(r["join_ms"]) for r in rs])))
    print("%-12s done+dropped=100 in %d/%d, done=started_at_dtor in %d/%d"
          % ("", total_ok, len(rs), same, len(rs)))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread asio_pool.cpp -o asio_pool
chmod +x run.sh
./run.sh
# -> ac_online=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg_before=2.54 2.99 3.35
# -> run=1 boost=1_74 variant=join threads=2 jobs=100
# -> run=1 variant=join post_us=35 join_ms=53.2 age_us=53352 started_at_dtor=100 done_at_dtor=100 dtor_us=43 done=100 dropped=0 done+dropped=100
# -> run=1 boost=1_74 variant=destroy threads=2 jobs=100
# -> run=1 variant=destroy post_us=15 join_ms=0.0 age_us=82 started_at_dtor=1 done_at_dtor=0 dtor_us=1082 done=1 dropped=99 done+dropped=100
# -> run=1 boost=1_74 variant=destroy_warm threads=2 jobs=100
# -> run=1 variant=destroy_warm post_us=35 join_ms=0.0 age_us=5175 started_at_dtor=2 done_at_dtor=0 dtor_us=1172 done=2 dropped=98 done+dropped=100
# -> run=1 boost=1_74 variant=destroy_late threads=2 jobs=100
# -> run=1 variant=destroy_late post_us=33 join_ms=0.0 age_us=20180 started_at_dtor=38 done_at_dtor=36 dtor_us=204 done=38 dropped=62 done+dropped=100
# -> run=2 boost=1_74 variant=join threads=2 jobs=100
# -> run=2 variant=join post_us=23 join_ms=53.0 age_us=53072 started_at_dtor=100 done_at_dtor=100 dtor_us=1 done=100 dropped=0 done+dropped=100
# -> run=2 boost=1_74 variant=destroy threads=2 jobs=100
# -> run=2 variant=destroy post_us=12 join_ms=0.0 age_us=79 started_at_dtor=1 done_at_dtor=0 dtor_us=1073 done=1 dropped=99 done+dropped=100
# -> run=2 boost=1_74 variant=destroy_warm threads=2 jobs=100
# -> run=2 variant=destroy_warm post_us=36 join_ms=0.0 age_us=5178 started_at_dtor=2 done_at_dtor=0 dtor_us=1186 done=2 dropped=98 done+dropped=100
# -> run=2 boost=1_74 variant=destroy_late threads=2 jobs=100
# -> run=2 variant=destroy_late post_us=27 join_ms=0.0 age_us=20183 started_at_dtor=38 done_at_dtor=36 dtor_us=177 done=38 dropped=62 done+dropped=100
# -> run=3 boost=1_74 variant=join threads=2 jobs=100
# -> run=3 variant=join post_us=12 join_ms=53.1 age_us=53146 started_at_dtor=100 done_at_dtor=100 dtor_us=1 done=100 dropped=0 done+dropped=100
# -> run=3 boost=1_74 variant=destroy threads=2 jobs=100
# -> run=3 variant=destroy post_us=15 join_ms=0.0 age_us=78 started_at_dtor=1 done_at_dtor=0 dtor_us=1085 done=1 dropped=99 done+dropped=100
# -> run=3 boost=1_74 variant=destroy_warm threads=2 jobs=100
# -> run=3 variant=destroy_warm post_us=22 join_ms=0.0 age_us=5149 started_at_dtor=2 done_at_dtor=0 dtor_us=1165 done=2 dropped=98 done+dropped=100
# -> run=3 boost=1_74 variant=destroy_late threads=2 jobs=100
# -> run=3 variant=destroy_late post_us=12 join_ms=0.0 age_us=20138 started_at_dtor=38 done_at_dtor=36 dtor_us=179 done=38 dropped=62 done+dropped=100
# -> run=4 boost=1_74 variant=join threads=2 jobs=100
# -> run=4 variant=join post_us=16 join_ms=53.0 age_us=53078 started_at_dtor=100 done_at_dtor=100 dtor_us=1 done=100 dropped=0 done+dropped=100
# -> run=4 boost=1_74 variant=destroy threads=2 jobs=100
# -> run=4 variant=destroy post_us=24 join_ms=0.0 age_us=93 started_at_dtor=2 done_at_dtor=0 dtor_us=1177 done=2 dropped=98 done+dropped=100
# -> run=4 boost=1_74 variant=destroy_warm threads=2 jobs=100
# -> run=4 variant=destroy_warm post_us=21 join_ms=0.0 age_us=5165 started_at_dtor=2 done_at_dtor=0 dtor_us=1144 done=2 dropped=98 done+dropped=100
# -> run=4 boost=1_74 variant=destroy_late threads=2 jobs=100
# -> run=4 variant=destroy_late post_us=17 join_ms=0.0 age_us=20143 started_at_dtor=38 done_at_dtor=36 dtor_us=93 done=38 dropped=62 done+dropped=100
# -> run=5 boost=1_74 variant=join threads=2 jobs=100
# -> run=5 variant=join post_us=16 join_ms=53.1 age_us=53169 started_at_dtor=100 done_at_dtor=100 dtor_us=1 done=100 dropped=0 done+dropped=100
# -> run=5 boost=1_74 variant=destroy threads=2 jobs=100
# -> run=5 variant=destroy post_us=13 join_ms=0.0 age_us=106 started_at_dtor=1 done_at_dtor=0 dtor_us=1103 done=1 dropped=99 done+dropped=100
# -> run=5 boost=1_74 variant=destroy_warm threads=2 jobs=100
# -> run=5 variant=destroy_warm post_us=33 join_ms=0.0 age_us=5152 started_at_dtor=1 done_at_dtor=0 dtor_us=1106 done=1 dropped=99 done+dropped=100
# -> run=5 boost=1_74 variant=destroy_late threads=2 jobs=100
# -> run=5 variant=destroy_late post_us=9 join_ms=0.0 age_us=20135 started_at_dtor=38 done_at_dtor=36 dtor_us=400 done=38 dropped=62 done+dropped=100
# -> run=1 boost=1_74 variant=throw threads=2 jobs=100
# -> run=1 job 50 throws; done=50
# -> run=1 terminate called after throwing an instance of 'std::runtime_error'
# -> run=1   what():  job 50 failed
# -> run=1 variant=throw exit=134
# -> run=2 boost=1_74 variant=throw threads=2 jobs=100
# -> run=2 job 50 throws; done=50
# -> run=2 terminate called after throwing an instance of 'std::runtime_error'
# -> run=2   what():  job 50 failed
# -> run=2 variant=throw exit=134
# -> loadavg_after=2.54 2.99 3.35
python3 -I sum.py runs.txt
# -> join         runs=5 done: 100 x5 | done median 100 [100-100] | dtor_us 1 [1-43] | join_ms 53.1 [53-53.2]
# ->              done+dropped=100 in 5/5, done=started_at_dtor in 5/5
# -> destroy      runs=5 done: 1 x4, 2 x1 | done median 1 [1-2] | dtor_us 1085 [1073-1177] | join_ms 0 [0-0]
# ->              done+dropped=100 in 5/5, done=started_at_dtor in 5/5
# -> destroy_warm runs=5 done: 1 x1, 2 x4 | done median 2 [1-2] | dtor_us 1165 [1106-1186] | join_ms 0 [0-0]
# ->              done+dropped=100 in 5/5, done=started_at_dtor in 5/5
# -> destroy_late runs=5 done: 38 x5 | done median 38 [38-38] | dtor_us 179 [93-400] | join_ms 0 [0-0]
# ->              done+dropped=100 in 5/5, done=started_at_dtor in 5/5
# -> throw        runs=2 exit: 134 x2
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread asio_pool.cpp -o asio_pool_g
gdb -q -batch -ex run -ex bt --args ./asio_pool_g throw 2>&1 | grep -E 'called after|what|SIGABRT|^#'
# -> terminate called after throwing an instance of 'std::runtime_error'
# ->   what():  job 50 failed
# -> Thread 3 "asio_pool_g" received signal SIGABRT, Aborted.
# -> #0  __pthread_kill_implementation (no_tid=0, signo=6, threadid=140737337361984) at ./nptl/pthread_kill.c:44
# -> #1  __pthread_kill_internal (signo=6, threadid=140737337361984) at ./nptl/pthread_kill.c:78
# -> #2  __GI___pthread_kill (threadid=140737337361984, signo=signo@entry=6) at ./nptl/pthread_kill.c:89
# -> #3  0x00007ffff7b74406 in __GI_raise (sig=sig@entry=6) at ../sysdeps/posix/raise.c:26
# -> #4  0x00007ffff7b5a7f3 in __GI_abort () at ./stdlib/abort.c:79
# -> #5  0x00007ffff7e1db9e in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #6  0x00007ffff7e2920c in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #7  0x00007ffff7e29277 in std::terminate() () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #8  0x000055555555cba7 in boost::asio::thread_pool::thread_function::operator() (this=<optimized out>) at /usr/include/boost/asio/impl/thread_pool.ipp:44
# -> #9  boost::asio::detail::posix_thread::func<boost::asio::thread_pool::thread_function>::run (this=<optimized out>) at /usr/include/boost/asio/detail/posix_thread.hpp:86
# -> #10 0x0000555555559d74 in boost::asio::detail::boost_asio_detail_posix_thread_function (arg=0x5555555781b0) at /usr/include/boost/asio/detail/impl/posix_thread.ipp:74
# -> #11 0x00007ffff7bc69b3 in start_thread (arg=<optimized out>) at ./nptl/pthread_create.c:442
# -> #12 0x00007ffff7c58720 in clone3 () at ../sysdeps/unix/sysv/linux/x86_64/clone3.S:81
```

</details>

- **`join()` chạy hết 100 việc ở cả 5 lần.** 100 việc trên 2 thread mất 53.1 ms, tức 1.062 ms mỗi việc.
- **Destructor không có `join()` bỏ gần hết hàng.** `destroy` chạy 1 việc ở 4 lần và 2 việc ở 1 lần. 98-99 việc còn lại bị hủy mà không chạy. Ở cả 15 lần chạy của ba biến thể `destroy`, số việc xong bằng số việc đã bắt đầu lúc destructor chạy: việc đang làm được làm xong, và không việc nào bắt đầu sau đó. Destructor mất 1.09 ms (trung vị), gần bằng một việc, vì nó chờ việc đang làm.
- **Số việc chạy được tùy pool sống bao lâu.** `destroy_warm` chạy 2 việc ở 4 trên 5 lần, so với 1 việc ở 4 trên 5 lần của `destroy`. Điều này hợp với giả thuyết là ở `destroy`, thread thứ hai thường chưa kịp tới hàng, vì destructor chạy chỉ 78-106 µs sau khi pool được tạo. `destroy_late` sống thêm 20 ms và chạy đúng 38 việc ở cả 5 lần: 20 ms chia 1.062 ms là khoảng 19 việc mỗi thread. Phần còn lại vẫn bị bỏ.
- **Exception thoát khỏi một việc kết thúc cả process.** `throw` thoát với mã 134 ở cả 2 lần, tức 128 + 6, với 6 là SIGABRT. Thư viện in "terminate called after throwing an instance of 'std::runtime_error'". gdb cho thấy `std::terminate()` được gọi từ `thread_function` ở dòng 44 của `thread_pool.ipp`, đúng lệnh trong `catch (...)`. Bản 1.91 có cùng `catch` đó ([dòng 43-46](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp#L43-L46)).

Bảng dưới đây đặt các phần của pool cạnh hàng đợi của mục 3 và mục 5:

<div align="center">

| Hàng đợi có giới hạn | `boost::asio::thread_pool` |
|:---|:---|
| Push, chờ trên `not_full` khi đầy | `post`, không bao giờ chờ |
| Pop, chờ trên `not_empty` khi rỗng | Thread rảnh chờ trên `wakeup_event_` |
| `not_empty.notify_one()` sau push | Đánh thức một thread rảnh |
| `close()` rồi drain (mục 5.1) | `join()` |
| Abort (mục 5.1) | `stop()`, hoặc destructor khi chưa `join()` |
| Sức chứa `cap` | Không có |

</div>

Muốn pool có backpressure thì bên gửi phải tự giới hạn số việc đang chờ, ví dụ bằng một semaphore đếm (mục 4.1). Thread pool chưa có note riêng, và note đó sẽ nằm ở `multithread/thread_pool/`.

### 8.4. Hàng đợi giữa hai process

Producer và consumer có thể ở hai process khác nhau. Pipe là một bộ đệm có giới hạn do kernel giữ: bộ đệm mặc định gồm 16 page 4 KiB, `write` chờ khi bộ đệm đầy, `read` chờ khi bộ đệm rỗng ([pipe.md mục 2.1](../process/ipc/pipe/pipe.md)).

### 8.5. Ring buffer không khóa

Với đúng một producer và một consumer, ring buffer không cần mutex. Chỉ producer ghi `tail`, chỉ consumer ghi `head`, nên hai biến atomic với cặp release và acquire là đủ ([ring-buffer.md mục 5.1](ring-buffer/ring-buffer.md)). Chi phí còn lại là cache line của hai index đi qua lại giữa hai core, và [mesi.md mục 8.3](../../memory/cache/coherence/mesi/mesi.md) đo chi phí đó. Hàng đợi lock-free nhiều producer và nhiều consumer khó hơn nhiều, vì các thread phải giành ô bằng một phép nguyên tử như CAS. [ring-buffer.md mục 5.2](ring-buffer/ring-buffer.md) chia ring thành bốn loại theo số producer và consumer, và thuật toán của từng loại có note riêng trong `multithread/producer-consumer/ring-buffer/types/`. Ring SPSC nằm ở [spsc.md](ring-buffer/types/spsc/spsc.md), ring MPSC ở [mpsc.md](ring-buffer/types/mpsc/mpsc.md), hai loại còn lại sẽ viết sau.

## 9. Ứng dụng trên Linux (MDD)

MetaDefender Drive (MDD) quét các file trên ổ đĩa bằng MD Core. MD Core là server quét. Khi MD Core chạy trên cùng máy, MDD gửi đường dẫn file cho nó bằng request HTTP `POST`, kèm địa chỉ webhook, và MD Core gọi webhook đó khi quét xong ([`FileScanWorker.cpp`, dòng 957-976](code/mdd/FileScanWorker.cpp#L957-L976), mục 9.3). Một ổ có thể có rất nhiều file, nên không thể đưa tất cả vào bộ nhớ hay vào MD Core cùng lúc. Bên duyệt thư mục, MD Core và bên lưu kết quả chạy với tốc độ khác nhau, và tốc độ quét đổi theo từng file. Mỗi chặng phải có trần bộ nhớ, và chặng chậm nhất phải làm các chặng trước chờ.

MDD giải bài toán đó bằng một chuỗi hàng đợi có giới hạn, trải qua hai process (mục 8.2). Backend `mdd` chạy `mdproxy` làm process con, và gửi request JSON qua stdin của nó ([`Mdproxy_proxy.cpp`, dòng 155](code/mdd/Mdproxy_proxy.cpp#L155), [dòng 338-351](code/mdd/Mdproxy_proxy.cpp#L338-L351)). Request lấy kết quả quét là method 180005 ([`MdproxyShared.h`, dòng 37-50](code/mdd/MdproxyShared.h#L37-L50)). Hình dưới đây là cả chuỗi. Mũi tên liền là đường đi của file và kết quả, mũi tên đứt là tín hiệu đánh thức bên đang chờ:

<p align="center">
  <img src="images/mdproxy_pipeline.svg" alt="Pipeline quét file của MDD qua mdproxy, MD Core và backend, với giới hạn và cách chờ ở mỗi chặng">
</p>

Mỗi chỗ chứa trong chuỗi có một giới hạn và một cách chờ riêng:

<div align="center">

| Chỗ chứa | Ai đẩy vào | Ai lấy ra | Giới hạn | Bên đẩy chờ bằng |
|:---|:---|:---|:---|:---|
| `_taskQueue` (mdproxy) | Thread duyệt file | Worker | `_taskQueue` + `_finishedTasks` < 2000 phần tử, kết quả chưa lấy < 20 MiB | `WakeSignal` (mục 9.1) |
| File đang ở MD Core | Worker | MD Core | Mỗi worker một file, mặc định 10 worker | `future.get()` (mục 9.3) |
| `_finishedTasks` (mdproxy) | Worker | Backend, qua method 180005 | 20 MiB kết quả | Condvar, timeout 50 ms (mục 9.2) |
| `_workloads` (backend) | Thread poll | 5 thread xử lý | Quá 2000 file thì thôi poll | Bỏ lượt poll (mục 9.4) |

</div>

Thread duyệt file đi qua từng đường dẫn và gọi `Schedule()` cho từng file ([`FileSystemWorker.cpp`, dòng 94-101](code/mdd/FileSystemWorker.cpp#L94-L101), [dòng 110-145](code/mdd/FileSystemWorker.cpp#L110-L145)). `TaskProcessor::Schedule()` đẩy file vào `_taskQueue` khi giữ `_taskMutex`, rồi notify main thread của pool ([`TaskProcessor.cpp`, dòng 219-225](code/mdd/TaskProcessor.cpp#L219-L225)). Worker không sống suốt job. Main thread tạo thêm worker khi hàng có file và số worker còn dưới `thread_count` ([dòng 174-199](code/mdd/TaskProcessor.cpp#L174-L199)). Worker thấy hàng rỗng thì giảm bộ đếm rồi thoát ([dòng 70-76](code/mdd/TaskProcessor.cpp#L70-L76)). `thread_count` lấy từ mô tả job, mặc định 10, và comment gọi nó là số file mdproxy giữ trong MD Core cùng lúc ([`ScanWorkerCount.h`, dòng 5-16](code/mdd/ScanWorkerCount.h#L5-L16), [`FileScanJob.cpp`, dòng 15-17](code/mdd/FileScanJob.cpp#L15-L17)).

Backpressure lan ngược như ở mục 8.2. Năm thread xử lý của backend chậm thì `_workloads` vượt 2000, và thread poll thôi hỏi mdproxy. Kết quả dồn ở `_finishedTasks` tới 20 MiB, và worker dừng trước file kế tiếp. `_taskQueue` cộng `_finishedTasks` đạt 2000 thì thread duyệt file dừng. Mỗi chặng chờ chặng sau, nên bộ nhớ của cả chuỗi có trần dù ổ có bao nhiêu file.

### 9.1. Chờ chỗ trống bằng WakeSignal

**Bài toán.** Trước mỗi file, thread duyệt file chờ chỗ trống trong `WaitForScheduleSlot()` ([`FileSystemWorker.cpp`, dòng 122-123](code/mdd/FileSystemWorker.cpp#L122-L123)). Vị từ `ScheduleSlotAvailable()` đọc hai container: số phần tử của `_taskQueue` cộng `_finishedTasks` phải dưới `_maxTaskCount`, và kết quả chưa lấy phải dưới 20 MiB ([`TaskProcessor.cpp`, dòng 300-309](code/mdd/TaskProcessor.cpp#L300-L309)). Job quét file đặt `_maxTaskCount` là 2000 ([`FileScanJob.cpp`, dòng 22](code/mdd/FileScanJob.cpp#L22)). Worker sửa `_taskQueue` dưới `_taskMutex`, còn worker và backend sửa `_finishedTasks` dưới `_finishedTaskMutex`. Không có mutex nào bảo vệ cả vị từ, nên không có condvar nào đúng để chờ (mục 7.3). Nhìn lại theo chu kỳ thì gặp trần `cap` / T (mục 7.2).

**Cách làm.** `WakeSignal` là event count của mục 7.3 ([`WakeSignal.h`, dòng 16-45](code/mdd/WakeSignal.h#L16-L45)). Comment đầu file nói vì sao bên chờ đọc bộ đếm trước: thay đổi xảy ra sau `Seen()` hoặc hiện ra ở lần nhìn kế tiếp, hoặc chính tín hiệu của nó kết thúc lần chờ ngay ([dòng 3-8](code/mdd/WakeSignal.h#L3-L8)). Vòng chờ đi đúng thứ tự `ordered` của lab ở mục 7.3 ([dòng 47-59](code/mdd/WakeSignal.h#L47-L59)):

```cpp
template <typename Ready>
bool WaitUntilReady(WakeSignal &signal, const std::atomic<bool> &stop, Ready ready, WakeSignal::Clock::duration recheck) {
    while (true) {
        const auto seen = signal.Seen();
        if (stop)
            return false;
        if (ready())
            return true;
        signal.WaitForChange(seen, WakeSignal::Clock::now() + recheck);
    }
}
```

- **Báo ở đúng hai chỗ giải phóng chỗ trống.** Worker gọi `_scheduleSlotFreed.Signal()` ngay sau khi lấy file khỏi hàng ([`TaskProcessor.cpp`, dòng 70-81](code/mdd/TaskProcessor.cpp#L70-L81)). `PullScanResults()` gọi nó sau khi lấy hết kết quả ([dòng 394](code/mdd/TaskProcessor.cpp#L394)). Comment ở khai báo `WaitForScheduleSlot` nói đó là hai việc duy nhất làm có thêm chỗ ([`TaskProcessor.h`, dòng 21-24](code/mdd/TaskProcessor.h#L21-L24)).
- **Deadline 1 s chỉ để thấy cờ dừng.** Cờ `stop` là của bên gọi, và không ai báo khi nó đổi, nên vòng chờ nhìn lại mỗi giây ([`TaskProcessor.cpp`, dòng 294-298](code/mdd/TaskProcessor.cpp#L294-L298)). Mọi thay đổi của vị từ đều có `Signal()` đi kèm, nên deadline này không quyết định tốc độ.
- **Không có trần `cap` / T.** Thread duyệt file thức ngay khi một worker lấy file, như producer `cv` của lab ở mục 7.2. Mục 7.2 tính trần mà polling mỗi giây sẽ gây ra với hàng 2000 file.

### 9.2. Giới hạn kết quả theo byte

**Bài toán.** Worker quét xong một file thì đẩy kết quả JSON vào `_finishedTasks`. Backend lấy cả danh sách qua method 180005, lúc đó mdproxy gọi `PullScanResults()` ([`JobController.cpp`, dòng 280-299](code/mdd/JobController.cpp#L280-L299)). Kết quả của các file dài ngắn khác nhau, nên giới hạn theo số phần tử không đủ chặn bộ nhớ. Worker còn phải dừng khi phân vùng `/os` dùng quá 90%, mà không ai báo khi mức dùng đó đổi ([`TaskProcessor.cpp`, dòng 60-61](code/mdd/TaskProcessor.cpp#L60-L61)).

**Cách làm.** Giới hạn theo byte: `_maxBytes` là 20 MiB ([dòng 13](code/mdd/TaskProcessor.cpp#L13)). Mỗi worker gọi `WaitForResultSlot()` trước mỗi file ([dòng 272-292](code/mdd/TaskProcessor.cpp#L272-L292)):

```cpp
if (!ResultSlotsFull() && !StorageFull())
    return;

std::unique_lock<std::mutex> lock(_resultSlotMutex);
while (!_allStop && (ResultSlotsFull() || StorageFull())) {
    // Woken by PullScanResults() the moment the backlog is drained. The
    // timeout is only a safety net: nothing signals a change in /os usage,
    // and it also bounds the wait if a notify is ever missed.
    _resultSlotFreed.wait_for(lock, std::chrono::milliseconds(50));
}
```

- **Kiểm trước khi lấy file.** Worker gọi `WaitForResultSlot()` trước khi lấy file kế tiếp khỏi `_taskQueue` ([dòng 61](code/mdd/TaskProcessor.cpp#L61), [dòng 69-79](code/mdd/TaskProcessor.cpp#L69-L79)). Quét xong, nó đẩy kết quả vào `_finishedTasks` mà không kiểm lại ([dòng 135-153](code/mdd/TaskProcessor.cpp#L135-L153)). Vì vậy tổng kết quả có thể vượt 20 MiB tối đa `thread_count` kết quả, mỗi worker đã qua lần kiểm một kết quả.
- **Đếm byte không cần khóa.** `_finishedBytes` là atomic. Worker cộng kích thước kết quả khi đẩy, và `PullScanResults()` đưa nó về 0 khi lấy hết, nên `ResultSlotsFull()` chỉ là một lần đọc atomic ([dòng 238-246](code/mdd/TaskProcessor.cpp#L238-L246)). Con số này đúng chính xác, vì mỗi lần lấy luôn lấy cả vector.
- **Việc nặng nằm ngoài khóa.** Worker chuyển kết quả thành chuỗi JSON trước khi lock `_finishedTaskMutex`. Trong khóa chỉ còn `push_back` và cộng số byte ([dòng 135-153](code/mdd/TaskProcessor.cpp#L135-L153)). Comment gọi mutex này là "the throat of the pipeline", vì mọi worker và mọi lần lấy kết quả đều đi qua nó. Đó là quy tắc của mục 3.5, và [mutex.md mục 10.1](../mutex/mutex.md) giải thích vì sao việc trong mutex này phải O(1).
- **Timeout cho điều không ai báo.** Không ai notify khi mức dùng `/os` đổi, nên `wait_for` có timeout 50 ms. Với điều kiện này, worker thực chất polling, như kết luận ở mục 7.1. Riêng `StorageFull()` gọi `statvfs` và nhớ kết quả trong 1 s ([dòng 249-270](code/mdd/TaskProcessor.cpp#L249-L270)), nên mức dùng đĩa thật được đọc lại tối đa mỗi giây một lần.

`PullScanResults()` là bên giải phóng chỗ ([dòng 369-395](code/mdd/TaskProcessor.cpp#L369-L395)). Khi giữ `_finishedTaskMutex`, nó chép rồi xóa cả `_finishedTasks` và đưa `_finishedBytes` về 0, tức lấy cả lô (mục 8.1). Sau đó nó lock rồi unlock `_resultSlotMutex` mà không làm gì bên trong, gọi `_resultSlotFreed.notify_all()`, rồi `_scheduleSlotFreed.Signal()`:

- **Lock rỗng chặn mất tín hiệu.** `_finishedBytes` đổi dưới `_finishedTaskMutex`, không dưới `_resultSlotMutex` mà worker dùng để chờ. Worker kiểm vị từ khi giữ `_resultSlotMutex`. Lock và unlock mutex này sau lệnh đổi buộc bên báo chờ tới khi worker hoặc chưa kiểm vị từ, hoặc đã nằm trong `wait`. Comment nói đúng điều đó ([dòng 387-392](code/mdd/TaskProcessor.cpp#L387-L392)). Đây là biến thể `empty_lock` ở mục 3.4, biến thể không mất vòng nào trong phép đo nêu ở đó.
- **`notify_all` vì cả lô được giải phóng.** Số byte về 0, nên mọi worker đang chờ đều đi tiếp được (mục 8.1).

### 9.3. Kênh một phần tử cho mỗi file

**Bài toán.** Worker gửi file cho MD Core rồi chờ kết quả của đúng file đó. MD Core quét xong thì gọi webhook `/result/<id>` trên server HTTP của mdproxy. Lời gọi đó chạy trên thread của server, không phải trên worker. Mỗi file cần một chỗ để thread server đặt kết quả vào và worker của file đó lấy ra. Đó là một hàng đợi một phần tử, với một producer và một consumer.

**Cách làm.** Mỗi file một cặp `std::promise` và `std::future`. Promise nằm trong map `_resultsPromises` theo một id, và map có mutex riêng ([`FileResultQuery.h`, dòng 113-115](code/mdd/FileResultQuery.h#L113-L115)). Id là thời điểm tạo tính bằng giây, nối thêm các chữ số ngẫu nhiên, rồi cắt còn 32 ký tự ([dòng 129-140](code/mdd/FileResultQuery.h#L129-L140)). Một file đi qua ba bước:

1. Worker gọi `GetFuture()`. Hàm này tạo promise khi giữ mutex của map, rồi trả về id và future ([dòng 148-163](code/mdd/FileResultQuery.h#L148-L163)).
2. Worker gắn id vào task, gửi file, rồi gọi `get()` trên future ([`FileScanWorker.cpp`, dòng 607-618](code/mdd/FileScanWorker.cpp#L607-L618), [dòng 643-647](code/mdd/FileScanWorker.cpp#L643-L647)). `get()` chờ tới khi shared state sẵn sàng rồi lấy giá trị, và chỉ gọi được một lần ([N4861 futures.unique.future, đoạn 15-18](https://timsong-cpp.github.io/cppwp/n4861/futures.unique.future#15)).
3. Thread server nhận `/result/<id>`. Khi giữ mutex của map, nó tìm promise theo id, gọi `set_value` rồi xóa promise khỏi map ([`FileResultQuery.h`, dòng 193-225](code/mdd/FileResultQuery.h#L193-L225)).

- **Mỗi promise chỉ hoàn thành một lần.** Gọi `set_value` lần hai sẽ ném `promise_already_satisfied` ([N4861 futures.promise, đoạn 16-18](https://timsong-cpp.github.io/cppwp/n4861/futures.promise#16)). Ngoài webhook, `FulfilPromise()` cũng hoàn thành promise, ví dụ khi người dùng bỏ qua một file hay khi gửi file thất bại ([`FileResultQuery.h`, dòng 165-191](code/mdd/FileResultQuery.h#L165-L191), [`FileScanWorker.cpp`, dòng 620-636](code/mdd/FileScanWorker.cpp#L620-L636)). Comment giải thích vì sao không có lần thứ hai: cả hai hàm đều xóa promise khi giữ cùng một mutex, nên bên đến trước không để lại gì cho bên đến sau.
- **MD Core không phản hồi thì mọi worker được thả.** Khi lần gửi file thấy MD Core không phản hồi, `SendFileLocal()` đặt lỗi vào mọi promise đang chờ rồi xóa chúng ([`FileScanWorker.cpp`, dòng 1001-1015](code/mdd/FileScanWorker.cpp#L1001-L1015)). Mọi worker đang nằm trong `get()` thức với kết quả lỗi, thay vì chờ một webhook không bao giờ tới.
- **Số consumer là giới hạn.** Mỗi worker giữ đúng một file trong MD Core cho tới khi `get()` trả về. Vì vậy số file trong MD Core không vượt số worker, như comment của `ScanWorkerCount.h` nói (mục 9).

Khi không có webhook, id rỗng, và worker hỏi MD Core định kỳ bằng `PollingQuery` ([`FileScanWorker.cpp`, dòng 648-655](code/mdd/FileScanWorker.cpp#L648-L655)).

### 9.4. Polling kết quả ở backend

**Bài toán.** Backend lấy kết quả bằng cách hỏi mdproxy, vì mdproxy không tự báo khi có kết quả mới. Hỏi dày thì mỗi lần là một vòng hỏi đáp với mdproxy, cả khi không có gì mới, và lệnh hủy hay kết thúc lượt quét phải chờ vòng đó ([`ScanFileProcess.cpp`, dòng 298](code/mdd/ScanFileProcess.cpp#L298)). Hỏi thưa thì kết quả dồn ở mdproxy, và thread duyệt file dừng khi số phần tử chưa lấy đạt 2000. Đó là trần `cap` / T của mục 7.2, với backend trong vai bên polling. Kết quả lấy về còn phải chia cho 5 thread xử lý.

**Cách làm.** Một thread poll gọi `PullData()` rồi `Sleep()` trong vòng lặp ([`Process.h`, dòng 30-41](code/mdd/Process.h#L30-L41)), và `ScanFile` chạy thêm 5 thread xử lý ([`ScanFileProcess.cpp`, dòng 53-61](code/mdd/ScanFileProcess.cpp#L53-L61), [`session.cpp`, dòng 45](code/mdd/session.cpp#L45), [dòng 842](code/mdd/session.cpp#L842)).

Khoảng giữa hai lần poll bắt đầu ở 250 ms ([`ScanFileProcess.cpp`, dòng 46](code/mdd/ScanFileProcess.cpp#L46)), rồi đổi theo câu trả lời của lần poll trước ([dòng 8-18](code/mdd/ScanFileProcess.cpp#L8-L18)). Code xét các dòng của bảng dưới đây từ trên xuống, và dùng dòng đầu tiên khớp ([dòng 25-36](code/mdd/ScanFileProcess.cpp#L25-L36)):

<div align="center">

| Lần poll trước | Khoảng poll kế tiếp |
|:---|:---|
| Mang về từ 1000 file xong trở lên | max(min(hiện tại, 250 ms) / 2, 25 ms) |
| Không có tin gì mới | min(max(hiện tại, 250 ms) × 2, 1 s) |
| Có tin mới, mang về 250-999 file xong | min(hiện tại, 250 ms): giữ khoảng hiện tại, tối đa 250 ms |
| Có tin mới, dưới 250 file xong | min(max(hiện tại, 25 ms) × 2, 250 ms) |

</div>

Comment ở các hằng số giải thích ngưỡng 1000. mdproxy ngừng xếp file khi 2000 file đang chờ hay đã xong mà chưa được lấy, nên một lần lấy mang về nửa số đó nghĩa là mdproxy sắp phải chờ lần poll này ([dòng 12-15](code/mdd/ScanFileProcess.cpp#L12-L15)). Đây là bài học của mục 7.2: chu kỳ polling đặt trần throughput, nên chu kỳ ngắn lại khi trần sắp chạm.

- **Bỏ lượt poll là backpressure.** Khi hơn 2000 file đang chờ thread xử lý, `PullData()` trả về mà không hỏi ([dòng 19-20](code/mdd/ScanFileProcess.cpp#L19-L20), [dòng 254-256](code/mdd/ScanFileProcess.cpp#L254-L256)). Kết quả chưa lấy nằm lại ở mdproxy, nơi chúng tính vào giới hạn 2000 phần tử và 20 MiB.
- **Đẩy cả lô.** `EnqueueFinished()` thêm mọi file xong của một câu trả lời vào `_workloads` trong một lần giữ khóa, rồi `notify_all` ([dòng 209-217](code/mdd/ScanFileProcess.cpp#L209-L217)). Một lô có thể cho cả 5 thread đi tiếp (mục 8.1).
- **Ngủ theo từng bước ngắn.** `Sleep()` ngủ từng bước tối đa 250 ms, và kiểm hủy, kết thúc hay tạm dừng trước mỗi bước ([dòng 138-148](code/mdd/ScanFileProcess.cpp#L138-L148)). Khoảng 1 s không làm lệnh hủy phải chờ cả giây.

Thread xử lý lấy từng file bằng `TakeWorkload()` ([dòng 219-232](code/mdd/ScanFileProcess.cpp#L219-L232)):

```cpp
std::unique_lock<std::mutex> lock(_lockWorkload);
if (_workloads.empty()) {
    _workloadChanged.wait_for(lock, wait, [this]() { return !_workloads.empty() || _finished; });
}
if (_workloads.empty()) {
    return false;
}
workload = std::move(_workloads.back());
_workloads.pop_back();
return true;
```

- **`if` ở đây không phải lỗi của mục 3.2.** Bản `wait_for` nhận vị từ tự lặp tới khi vị từ đúng hoặc hết hạn ([N4861 thread.condition.condvar, đoạn 36 và 30](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-36)). Dòng `if (_workloads.empty())` ngay sau đó kiểm lại trước khi lấy.
- **Chờ trên condvar, không ngủ cố định.** Comment giải thích: ngủ cả giây bất kể có gì tới thì một loạt kết quả sẽ gặp thread xử lý đang ngủ. Thread xử lý gọi hàm này với `wait` là 1 s, và gọi lại khi nó trả `false` ([dòng 306-322](code/mdd/ScanFileProcess.cpp#L306-L322)).
- **Lấy từ cuối danh sách.** `back()` và `pop_back()` lấy file mới nhất trước, nên thứ tự xử lý không phải FIFO.
- **Cờ kết thúc và drain.** Câu trả lời cuối của mdproxy bật `_finished`. `ApplyStatus()` khi đó lock `_lockWorkload` rồi `notify_all`, để thread đang chờ thấy cờ ([dòng 169-200](code/mdd/ScanFileProcess.cpp#L169-L200)). Vòng của thread xử lý chỉ dừng khi đã kết thúc và danh sách rỗng, nên mọi file đã lấy về đều được xử lý ([dòng 309](code/mdd/ScanFileProcess.cpp#L309)). Đây là cờ đóng với drain của mục 5.1.

Mỗi file lấy ra được `ParsingResult()` xử lý, ví dụ ghi vào database của lượt quét ([`session.cpp`, dòng 1256-1307](code/mdd/session.cpp#L1256-L1307)).

## 10. Ứng dụng trên Windows (DTK)

### 10.1. Đọc báo cáo bằng hai pool

**Bài toán.** MetaDefender Drive Toolkit (DTK) tóm tắt các báo cáo quét `.rpt` có trên một ổ MDD. Báo cáo chưa có trong cache phải được giải nén `database.db3` bằng 7-Zip vào một thư mục tạm, rồi mở database để tóm tắt ([`ScanReport.cpp`, dòng 201-231](code/dtk/ScanReport.cpp#L201-L231)). Một ổ có thể có nhiều báo cáo, và mỗi báo cáo đang đọc cần một lần chạy 7-Zip và một thư mục tạm.

**Cách làm.** Hai `boost::asio::thread_pool`: `_small_rpt_worker` có 5 thread và `_large_rpt_worker` có 1 thread ([`ScanReport.h`, dòng 14-18](code/dtk/ScanReport.h#L14-L18), [`ScanReport.cpp`, dòng 11](code/dtk/ScanReport.cpp#L11)). `GetInfo()` chạy ba bước ([dòng 284-318](code/dtk/ScanReport.cpp#L284-L318)):

1. Duyệt thư mục `reports`. Báo cáo dưới 150 MiB được post ngay vào pool 5 thread, báo cáo lớn hơn được gom vào một danh sách.
2. `_small_rpt_worker.join()` chờ pool nhỏ làm hết hàng, tức drain (mục 8.3).
3. Post từng báo cáo lớn vào pool 1 thread, rồi `join()`.

- **Số thread giới hạn việc đang chạy, không phải hàng.** `post` không bao giờ chờ (mục 8.3), nên mọi báo cáo nhỏ vào hàng của pool ngay. Hàng chỉ giữ đường dẫn. Phần tốn tài nguyên là giải nén và đọc database, và mỗi lúc có tối đa 5 báo cáo nhỏ, hoặc 1 báo cáo lớn, đang được đọc. Báo cáo lớn không chạy cùng báo cáo nhỏ, vì chúng chỉ được post sau khi pool nhỏ đã `join()`.
- **Kết quả gom dưới một mutex.** Mỗi task đẩy bản tóm tắt vào `_reports` khi giữ `_mResult` ([dòng 194-197](code/dtk/ScanReport.cpp#L194-L197), [dòng 224-227](code/dtk/ScanReport.cpp#L224-L227)).
- **Giải nén lỗi thì dừng ngay.** Task bật `_interrupt` rồi gọi `stop()` trên cả hai pool ([dòng 238-243](code/dtk/ScanReport.cpp#L238-L243)). Task còn trong hàng có thể không bao giờ chạy, tức abort (mục 8.3). Task nào bắt đầu sau đó thấy `_interrupt` và trả về ngay ([dòng 183-185](code/dtk/ScanReport.cpp#L183-L185)). Khi UI đóng, task đầu tiên thấy cờ cũng dừng cả hai pool ([dòng 177-180](code/dtk/ScanReport.cpp#L177-L180)).
- **Không exception nào thoát khỏi task.** `ReadDB()` bọc `ReadOneReport()` trong `try`/`catch`. Comment ghi lý do: exception thoát khỏi một task của pool làm cả Toolkit dừng ([dòng 164-174](code/dtk/ScanReport.cpp#L164-L174)). Đó là lệnh `std::terminate()` trong vòng lặp thread của pool (mục 8.3).
- **Destructor gọi `stop()` rồi `join()`.** Hai pool được khai báo trước `_mResult` và `_reports`, nên bị hủy sau chúng. Comment giải thích: phải chờ ngay trong destructor, để task đang chạy không ghi vào `_reports` đã bị hủy ([dòng 14-22](code/dtk/ScanReport.cpp#L14-L22)).

### 10.2. Tải gói engine

**Bài toán.** DTK tải các gói engine và database cho MDD từ server cập nhật. Có nhiều gói, mỗi gói tải lâu, và người dùng có thể dừng tải bất cứ lúc nào. Mỗi phần tử trong danh sách gói Linux có tới hai URL: gói engine và gói database ([`OnlineUpdater.cpp`, dòng 419-429](code/dtk/OnlineUpdater.cpp#L419-L429)).

**Cách làm.** `DownloadLinuxEnginePackages()` tạo một pool 10 thread, post mỗi phần tử một task, rồi chờ bằng `join()` ([dòng 394-479](code/dtk/OnlineUpdater.cpp#L394-L479)). `DownloadWindowsEnginePackages()` làm tương tự với pool 3 thread ([dòng 556-584](code/dtk/OnlineUpdater.cpp#L556-L584)).

- **Dừng bằng cờ, không bằng `stop()` của pool.** `StopDownload()` chỉ bật `_stopDownload` ([dòng 162-164](code/dtk/OnlineUpdater.cpp#L162-L164)). Vòng post thấy cờ thì thôi post ([dòng 405-406](code/dtk/OnlineUpdater.cpp#L405-L406)). Task đã vào hàng kiểm cờ trước khi làm gì ([dòng 412-414](code/dtk/OnlineUpdater.cpp#L412-L414)), và kiểm lại trước mỗi gói engine hay database ([dòng 426-429](code/dtk/OnlineUpdater.cpp#L426-L429)). Bộ tải cũng nhận cờ này ([dòng 152](code/dtk/OnlineUpdater.cpp#L152)). Pool vẫn kết thúc bằng `join()`, nên mọi task đã vào hàng đều chạy, nhưng trả về ngay khi cờ đã bật. Đó là abort dựng trên drain: phần việc còn lại bị bỏ, nhưng mọi task đều kết thúc trước khi hàm trả về.
- **Biến cục bộ dùng chung sống tới `join()`.** Task giữ tham chiếu tới `failedPackages`, một biến cục bộ của hàm ([dòng 403](code/dtk/OnlineUpdater.cpp#L403), [dòng 411](code/dtk/OnlineUpdater.cpp#L411)). Hàm chỉ trả về sau `workers.join()` ([dòng 471-472](code/dtk/OnlineUpdater.cpp#L471-L472)), nên mọi task đã xong trước khi biến đó hết hạn. Biến là atomic vì nhiều task cùng tăng nó ([dòng 402](code/dtk/OnlineUpdater.cpp#L402)).
- **Mỗi task giữ bản sao của phần tử.** Lambda chụp `ele` theo giá trị. Comment giải thích: biến của vòng range-for được gán lại mỗi vòng và hết hạn sau vòng lặp, nên chụp theo tham chiếu thì task đọc nhầm phần tử ([dòng 407-410](code/dtk/OnlineUpdater.cpp#L407-L410)).

Hai hàm tải giữ `_mlinux` và `_mwindows` suốt thời gian chạy ([dòng 396](code/dtk/OnlineUpdater.cpp#L396), [dòng 557](code/dtk/OnlineUpdater.cpp#L557)). `WaitDownload()` chờ cả hai lần tải xong chỉ bằng cách lock hai mutex đó ([dòng 165-167](code/dtk/OnlineUpdater.cpp#L165-L167)).

## 11. Sai lầm thường gặp

- **Dùng `if` thay cho `while` quanh `wait`.** Thread thức khi vị từ còn sai vẫn đi tiếp, nên ghi đè ô chưa đọc hay đọc lại ô đã đọc. Lab mất 204896 giá trị trong 5 lần chạy với 1 producer, 4 consumer, `cap` = 4, và hỏng cả với một producer, một consumer (mục 3.2).
- **Dùng một condvar cho cả "còn chỗ" và "có phần tử" với `notify_one`.** Lệnh notify của consumer đánh thức consumer khác thay vì producer, và mọi thread cùng ngủ. Lab kẹt ở 199-200 trên 200 vòng với `cap` = 1 và hai consumer. Với `cap` = 2, lỗi chỉ hiện khi có từ bốn consumer, nên test nhỏ dễ bỏ sót (mục 3.3). Dùng hai condvar.
- **Đổi `count` hay cờ ngoài mutex rồi notify.** Lệnh notify rơi vào giữa lúc bên chờ kiểm vị từ và lúc nó ngủ (mục 3.4). Đổi khi giữ mutex, hoặc lock rồi unlock mutex trước khi notify như MDD ở mục 9.2.
- **Xử lý phần tử khi còn giữ mutex.** Mỗi lúc chỉ một consumer làm việc: 8 consumer vẫn chỉ đạt speedup 0.96 (mục 3.5).
- **Lock mutex trước khi acquire semaphore đếm.** Cả 40 lần chạy đều deadlock (mục 4.2).
- **Không có cách báo hết việc.** Consumer chờ mãi trên `not_empty` dù mọi phần tử đã xong (mục 5.1). Đóng bằng cờ `closed` đặt khi giữ mutex, rồi `notify_all` trên cả hai condvar.
- **Mỗi producer gửi một poison pill.** Số pill khác số consumer thì producer hay consumer kẹt (mục 5.2). Một thread gửi đúng một pill cho mỗi consumer, sau khi mọi producer đã xong.
- **Để hàng không giới hạn khi producer nhanh hơn.** Hàng giữ gần hết đầu vào, 89.9% ở lab của mục 6.1. `post` của `boost::asio::thread_pool` cũng không bao giờ chờ (mục 8.3).
- **Tăng `cap` để chạy nhanh hơn.** Khi tốc độ hai bên đều, `cap` lớn chỉ tăng độ trễ: ở `cap` = 1000, mỗi phần tử nằm trong hàng khoảng 101 ms (mục 6.2). `cap` chỉ giúp throughput khi tốc độ dao động (mục 6.3).
- **Producer ngủ T rồi mới nhìn lại hàng đầy.** Sau lô đầu, throughput bị chặn ở `cap` / T, bất kể consumer nhanh cỡ nào. Lab với `cap` = 200 và T = 100 ms chỉ đạt khoảng 2000 phần tử/s (mục 7.2).
- **Nhìn trạng thái trước khi đọc bộ đếm của event count.** Thay đổi rơi giữa hai bước bị bỏ lỡ, và bên chờ ngủ tới deadline (mục 7.3).
- **Hủy `boost::asio::thread_pool` mà chưa `join()`.** Destructor gọi `stop()` trước `join()`, nên việc chưa bắt đầu bị bỏ. Lab post 100 việc rồi hủy pool ngay, và chỉ 1-2 việc chạy (mục 8.3). Exception thoát khỏi một việc làm cả process dừng với SIGABRT.

## 12. Tóm tắt nhanh (cheat sheet)

- **Khuôn chuẩn.** Một mutex, `count` và hai condvar. Push chờ `while (count == cap)` trên `not_full`, pop chờ `while (count == 0 && !closed)` trên `not_empty`. Đổi trạng thái khi giữ mutex, unlock, rồi notify bên kia.
- **Notify.** Một phần tử cho một bên chờ thì `notify_one`. Cả lô hay `close()` thì `notify_all` (mục 3.3).
- **Việc nặng ngoài mutex.** Lấy phần tử khi giữ mutex, xử lý sau khi unlock (mục 3.5).
- **Semaphore.** `free_slots` bắt đầu bằng `cap`, `items` bắt đầu bằng 0. Acquire semaphore trước, lock mutex sau. `release()` của libstdc++ 11 từ 0 đánh thức mọi thread đang chờ (mục 4).
- **Đóng hàng.** Cờ `closed` với drain lấy hết phần tử còn lại. Abort bỏ chúng và dừng trong thời gian một phần tử. Poison pill chỉ đúng khi mỗi consumer có đúng một pill, gửi sau khi mọi producer xong (mục 5).
- **Sức chứa.** Giới hạn giữ bộ nhớ phẳng. Khi hàng đầy, mỗi phần tử chờ khoảng `cap` × period, với period là thời gian consumer tốn cho mỗi phần tử (mục 6.2). Hai bên dao động thì cần `cap` lớn hơn: với thời gian mũ, throughput bằng $(\mathrm{cap} + 2) / (\mathrm{cap} + 3)$ lần mức không dao động (mục 6.3).
- **Cách chờ.** Spin giữ trọn một CPU. Polling trễ trung vị nửa chu kỳ, và mỗi chu kỳ dài thêm tới 50 µs timer slack. Condvar không tốn CPU, nhưng thức chậm khoảng 90 µs khi CPU đang nghỉ sâu (mục 7.1). Producer polling bị chặn ở `cap` / T sau lô đầu (mục 7.2).
- **Vị từ qua nhiều mutex.** Dùng event count: đọc bộ đếm, nhìn trạng thái, rồi chờ bộ đếm đổi (mục 7.3).
- **Thread pool.** `boost::asio::thread_pool` là hàng không giới hạn: `join()` là drain, `stop()` là abort (mục 8.3).

## 13. Nguồn tham khảo

- E. W. Dijkstra, *Cooperating Sequential Processes*, EWD123, in năm 1968 trong F. Genuys (biên tập), *Programming Languages*, Academic Press, trang 43-112: mục 3.2 về P và V, mục 4.1 về thứ tự hai lệnh P, mục 4.3 *The Bounded Buffer*. [Bản scan của TU Eindhoven](https://pure.tue.nl/ws/files/4279816/344354178746665.pdf)
- C. A. R. Hoare, *Monitors: An Operating System Structuring Concept*, Communications of the ACM 17(10), 1974, mục 4 *Example: Bounded Buffer*, trang 552-553. [doi.org](https://doi.org/10.1145/355620.361161), [bản đọc tự do](https://pages.cs.wisc.edu/~remzi/Classes/736/Spring2000/Papers/hoare-monitors.pdf)
- R. H. Arpaci-Dusseau, A. C. Arpaci-Dusseau, *Operating Systems: Three Easy Pieces*, bản 1.10, 2025: chương 30 *Condition Variables*, mục 30.2 về bài toán, ngữ nghĩa Mesa, vòng `while` và một condvar dùng chung ([pages.cs.wisc.edu](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)). Chương 31 *Semaphores*, mục 31.4 về bộ đệm bằng semaphore và deadlock khi đảo thứ tự ([pages.cs.wisc.edu](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-sema.pdf)).
- J. D. C. Little, *A Proof for the Queuing Formula: L = λW*, Operations Research 9(3), 1961, trang 383-387, phát biểu L = λW. [doi.org](https://doi.org/10.1287/opre.9.3.383)
- D. P. Reed, R. K. Kanodia, *Synchronization with Eventcounts and Sequencers*, Communications of the ACM 22(2), 1979, trang 115-123, nguồn của tên eventcount. [doi.org](https://doi.org/10.1145/359060.359076)
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020: [[thread.sema.cnt]](https://timsong-cpp.github.io/cppwp/n4861/thread.sema.cnt#9) đoạn 9 và 15 (`release`, `acquire`), [[futures.unique.future]](https://timsong-cpp.github.io/cppwp/n4861/futures.unique.future#15) đoạn 15-18 (`get`), [[futures.promise]](https://timsong-cpp.github.io/cppwp/n4861/futures.promise#16) đoạn 16-18 (`set_value`), [[thread.condition.condvar]](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-36) đoạn 30 và 36 (`wait_until` và `wait_for` nhận vị từ).
- GCC 11.4, *libstdc++*, 2023: [`include/std/semaphore`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/semaphore) (`counting_semaphore`), [`include/bits/semaphore_base.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/semaphore_base.h) (`__atomic_semaphore`, acquire và release), [`include/bits/atomic_wait.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h) (spin rồi futex), [`include/bits/this_thread_sleep.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/this_thread_sleep.h) (`sleep_for` gọi `nanosleep`), [`include/bits/stl_deque.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h) (`__deque_buf_size`, cỡ node của `std::deque`).
- GNU C Library, *glibc 2.35*, 2022: [`nptl/pthread_cond_wait.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c) và [`nptl/pthread_cond_signal.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c) (nhóm G1, G2 và waiter nhận signal), [`nptl/pthread_join_common.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join_common.c) (`pthread_join` chờ trên word `tid`), [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h) (lock mutex chỉ gọi futex khi tranh chấp), [`malloc/malloc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c) (`request2size`, cỡ chunk).
- Python Software Foundation, *CPython 3.10.12*, 2023: [`Lib/queue.py`](https://github.com/python/cpython/blob/v3.10.12/Lib/queue.py), `queue.Queue` với một mutex và ba condition, `put` và `get`, `maxsize`.
- Boost, *Boost.Asio*, tag `boost-1.91.0` (Asio 1.38.1), 2026: [`thread_pool.hpp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/thread_pool.hpp) (destructor, `stop`, `join`), [`impl/thread_pool.ipp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/impl/thread_pool.ipp) (thread của pool, số thread mặc định), [`detail/impl/scheduler.ipp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/impl/scheduler.ipp) (post, chờ, dừng), [`detail/scheduler.hpp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/scheduler.hpp) (`outstanding_work_`), [`detail/op_queue.hpp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/op_queue.hpp) (hàng việc), [`detail/event.hpp`](https://github.com/boostorg/asio/blob/boost-1.91.0/include/boost/asio/detail/event.hpp) (event theo nền tảng). DTK dùng đúng bản này.
- Boost, *Boost.Asio*, tag `boost-1.74.0` (Asio 1.18.0), 2020: [`impl/thread_pool.ipp`](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/thread_pool.ipp) (destructor, `stop`, `join`, thread của pool), [`impl/execution_context.ipp`](https://github.com/boostorg/asio/blob/boost-1.74.0/include/boost/asio/impl/execution_context.ipp) (`shutdown` trong destructor). Lab ở mục 8.3 chạy với header của bản này.
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/prctl.2.html#PR_SET_TIMERSLACK), phần `PR_SET_TIMERSLACK`.
- Linux kernel, *Linux v6.8*, 2024: [`kernel/time/hrtimer.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c) (slack của `nanosleep`), [`kernel/futex/waitwake.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c) (slack của futex wait), [`Documentation/admin-guide/pm/cpuidle.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst?plain=1) (exit latency của trạng thái nghỉ).
- OPSWAT, *MetaDefender Drive*, 2026: submodule `xplat` commit `73271b55`: `client/infection/WakeSignal.h`, `TaskProcessor.h`, `TaskProcessor.cpp`, `FileSystemWorker.cpp`, `FileScanJob.cpp`, `ScanWorkerCount.h`, `FileResultQuery.h`, `FileScanWorker.cpp`, `JobController.cpp`, và `client/Mdproxy_proxy.cpp`, `client/MdproxyShared.h`. Submodule `mdd-drive-backend` commit `0f8b2df3`: `ScanFileProcess.cpp`, `ScanFileProcess.h`, `Process.h`, `session.cpp`. Tất cả chép ở [`code/mdd/`](code/mdd/).
- OPSWAT, *MetaDefender Drive Toolkit* (DTK), 2026: repo `mdd-drive-toolkit` commit `2c166fc6`: `NewMetaDefender-Drive-Creator/ScanReport.cpp`, `ScanReport.h`, `OnlineUpdater.cpp`, chép ở [`code/dtk/`](code/dtk/). Trong đoạn code đã comment của `OnlineUpdater.cpp`, đường dẫn mạng nội bộ ở dòng 115 và 246 và mật khẩu ở dòng 117 được thay bằng `"<redacted>"`. Mọi dòng khác giống hệt bản gốc.
