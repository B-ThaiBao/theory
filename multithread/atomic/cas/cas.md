# CAS (compare-and-swap)

> Note này đọc sau [atomic.md](../atomic.md), nhất là mục 3.3 về tiền tố `lock`. Điều đáng ngạc nhiên nhất: compare-and-swap có thể thành công dù cấu trúc dữ liệu đã bị đổi rồi đổi lại (vấn đề ABA). Và khi sáu core tranh nhau một biến, có lần một phép cộng viết bằng CAS phải thử lại 256 lần mới xong.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), libatomic của GCC `12.3`, CPU Intel Core Ultra 7 165H. Thread trong các phép đo thời gian được ghim vào các P-core khác nhau. Mã máy ARM64 lấy từ cross compiler GCC `11.4` (`aarch64-linux-gnu`) trong container Ubuntu 22.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng của bản gốc. Riêng `FlashManager` của DTK dùng chung bản chép trong [`../code/dtk/`](../code/dtk/).

## 1. Ý chính cần nắm

**Compare-and-swap** (CAS) là phép đọc rồi ghi có điều kiện: chỉ ghi giá trị mới khi giá trị hiện tại vẫn bằng giá trị mình đã thấy. Trong C++, đó là `compare_exchange_weak()` và `compare_exchange_strong()` của `std::atomic`.

> CAS không khóa ai. Nó chỉ cho biết lần ghi của mình có đè lên thay đổi của thread khác hay không, rồi để mình quyết định làm gì tiếp.

Ba điều quan trọng nhất:

- **Là gì**: một lệnh nguyên tử so sánh rồi ghi. Trên x86 là `lock cmpxchg`, trên ARM64 là cặp `LDAXR`, `STLXR` hoặc lệnh `CASAL` (mục 2, mục 4).
- **Để làm gì**: dựng phép đọc rồi ghi không có lệnh riêng, như tìm max hay cộng có trần (mục 3). Và chọn ra đúng một thread làm một việc: khóa thử, single-flight, giới hạn tần suất (mục 7, mục 8).
- **Vì sao phải hiểu kỹ**: vòng CAS chậm dần khi tranh chấp (mục 3.2), `expected` bị ghi đè khi thất bại (mục 3.3), bản `weak` được phép thất bại vô cớ (mục 4), và CAS trên con trỏ dính vấn đề ABA (mục 6).

## 2. Ngữ nghĩa của compare_exchange

`a.compare_exchange_strong(expected, desired)` làm một bước không chia được:

<div align="center">

| Giá trị hiện tại của `a` | Ghi vào `a` | `expected` sau lệnh | Trả về |
|:---|:---|:---|:---:|
| Bằng `expected` | `desired` | Không đổi | `true` |
| Khác `expected` | Không ghi gì | Giá trị hiện tại của `a` | `false` |

</div>

- **`expected` là tham chiếu.** Khi thất bại, nó nhận giá trị mới nhất, nên lần thử sau không cần `load()` lại. Đây cũng là nguồn của một lỗi hay gặp (mục 3.3).
- **So sánh theo từng bit.** Hàm so biểu diễn bộ nhớ của hai giá trị như `memcmp`, không gọi `operator==` ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange)).
- **Trên x86 là một lệnh `cmpxchg`, và GCC luôn gắn `lock` cho nó.** Lệnh so thanh ghi `eax` với ô nhớ. Bằng thì ghi giá trị mới vào ô nhớ, khác thì nạp ô nhớ vào `eax`, rồi cờ ZF cho biết kết quả. Vì có `lock`, lệnh giữ cache line suốt từ lúc đọc tới lúc ghi và là một rào bộ nhớ (mục 3.3 của [atomic.md](../atomic.md)). Mã máy đầy đủ ở mục 4.

## 3. Vòng lặp CAS

### 3.1. Dựng phép đọc rồi ghi

x86 có lệnh riêng cho cộng (`lock xadd`), OR (`lock or`) hay đổi giá trị (`xchg`). Phép nào không có lệnh riêng thì dựng bằng một vòng CAS: đọc giá trị, tính giá trị mới, rồi CAS. Thất bại nghĩa là thread khác vừa đổi biến, và `expected` đã giữ giá trị mới đó, nên vòng lặp tính lại rồi thử tiếp:

```cpp
void update_max(std::atomic<int>& m, int v) {
    int cur = m.load(std::memory_order_relaxed);
    while (cur < v && !m.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
        // cur now holds the value another thread wrote; compare again
    }
}
```

- **Điều kiện dừng được kiểm lại mỗi vòng.** Nếu thread khác đã ghi một giá trị lớn hơn `v`, `cur < v` thành sai và vòng lặp dừng mà không ghi gì.
- **Mọi phép dùng chung một khuôn.** Cộng có trần, nhân, hay chuyển trạng thái có điều kiện chỉ khác dòng tính giá trị mới.
- Chương trình ở mục 7.1 dùng đúng vòng này để đo số lần refresh chạy cùng lúc nhiều nhất.

### 3.2. Giá khi có tranh chấp

Vòng CAS là lock-free: lần thử nào thất bại cũng là vì một thread khác vừa thành công, nên cả hệ thống luôn tiến lên. Nhưng nó không wait-free: một thread riêng lẻ có thể thất bại nhiều lần liền. Chương trình dưới đây so một phép cộng viết bằng vòng CAS với `fetch_add()` trên cùng một biến:

<details>
<summary>Code</summary>

```cpp
// An increment written as a compare-and-swap loop, next to fetch_add, on one
// shared counter. A failed compare_exchange is a locked instruction that did
// no useful work, and the loop has to read and try again. Threads are pinned
// to different P-cores.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cas_contention.cpp -o /tmp/cas_contention && /tmp/cas_contention

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

constexpr long per_thread = 20000000;
constexpr int cpus[] = {1, 3, 6, 8, 10, 0};

alignas(64) static std::atomic<long> counter;

struct tally {
    long failures = 0;
    long worst = 0;
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static tally cas_loop() {
    tally t;
    for (long j = 0; j < per_thread; ++j) {
        long seen = counter.load(std::memory_order_relaxed);
        long failed = 0;
        while (!counter.compare_exchange_weak(seen, seen + 1, std::memory_order_relaxed))
            ++failed;
        t.failures += failed;
        t.worst = std::max(t.worst, failed);
    }
    return t;
}

static tally fetch_add() {
    for (long j = 0; j < per_thread; ++j)
        counter.fetch_add(1, std::memory_order_relaxed);
    return {};
}

static void run(const char* name, int threads, tally (*work)()) {
    counter = 0;
    std::atomic<int> ready{0};
    std::vector<tally> tallies(threads);
    std::vector<std::thread> pool;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&, i] {
            pin(cpus[i]);
            ready.fetch_add(1);
            while (ready.load() < threads) {
            }
            tallies[i] = work();
        });
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    long failures = 0, worst = 0;
    for (auto& t : tallies) {
        failures += t.failures;
        worst = std::max(worst, t.worst);
    }
    std::printf("%-10s %d thread%s %6.1f ns per increment, %5.2f failed CAS per increment, worst %3ld\n", name,
                threads, threads == 1 ? ": " : "s:", ns / per_thread, double(failures) / (per_thread * threads), worst);
}

int main() {
    for (int threads : {1, 2, 4, 6})
        run("CAS loop,", threads, cas_loop);
    for (int threads : {1, 2, 4, 6})
        run("fetch_add,", threads, fetch_add);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cas_contention.cpp -o /tmp/cas_contention && /tmp/cas_contention
# -> CAS loop,  1 thread:     7.1 ns per increment,  0.00 failed CAS per increment, worst   0
# -> CAS loop,  2 threads:   54.8 ns per increment,  0.26 failed CAS per increment, worst  42
# -> CAS loop,  4 threads:  146.1 ns per increment,  0.45 failed CAS per increment, worst 149
# -> CAS loop,  6 threads:  249.5 ns per increment,  0.56 failed CAS per increment, worst 256
# -> fetch_add, 1 thread:     4.8 ns per increment,  0.00 failed CAS per increment, worst   0
# -> fetch_add, 2 threads:   20.3 ns per increment,  0.00 failed CAS per increment, worst   0
# -> fetch_add, 4 threads:   54.7 ns per increment,  0.00 failed CAS per increment, worst   0
# -> fetch_add, 6 threads:   87.2 ns per increment,  0.00 failed CAS per increment, worst   0
```

</details>

Qua ba lần chạy:

- **Một thread: vòng CAS tốn 7.1 tới 7.9 ns, `fetch_add()` tốn 4.0 tới 4.8 ns.** Vòng CAS có thêm một lần `load()` và một nhánh so sánh trước lệnh `lock cmpxchg`.
- **Bốn tới sáu thread: vòng CAS chậm gấp 2.4 tới 3 lần.** Mỗi lần thử cần cache line hai lần. Lần `load()` lấy line về ở dạng chia sẻ, rồi `lock cmpxchg` phải lấy lại ở dạng độc quyền. Kể cả khi so sánh thất bại, x86 vẫn ghi lại giá trị cũ vào ô nhớ (Intel SDM, phần CMPXCHG), nên lần thử hỏng cũng đắt như lần thành công.
- **Với bốn tới sáu thread, cứ khoảng hai lần cộng thì có một lần CAS thất bại.** Có lần một thread thất bại 256 lần liền mới cộng được.

Phép nào có lệnh riêng thì dùng lệnh đó: `fetch_add()`, `fetch_or()` hay `exchange()` không bao giờ phải thử lại. Việc cache line đi qua lại giữa các core là cache coherence, chủ đề của [mesi.md](../../../memory/cache/coherence/mesi/mesi.md).

### 3.3. Biến expected bị ghi đè

Khi thất bại, `compare_exchange` ghi giá trị hiện tại vào `expected`. Một vòng lặp dựng khóa thử mà quên đặt lại `expected` sẽ so sánh nhầm ở lần sau:

```cpp
bool expected = false;
while (!locked.compare_exchange_weak(expected, true)) {
    // BUG: after a failure expected is true, so the next try compares true with true
}
```

Lần đầu thất bại vì khóa đang bị giữ, nên `expected` thành `true`. Lần sau so `true` với `true`, thấy bằng, nên CAS ghi `true` và báo thành công trong khi thread kia vẫn đang giữ khóa. Chương trình dưới đây cho bốn thread dùng khóa này, mỗi thread một triệu lần, rồi đếm số lần hai thread cùng ở bên trong:

<details>
<summary>Code</summary>

```cpp
// A spin lock built on compare_exchange_weak, written twice. The broken one
// forgets that a failed compare_exchange stores the current value, true, into
// expected. The next attempt then compares true with true and succeeds while
// another thread still holds the lock. Four threads count how often two of
// them were inside at the same time.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread expected_reset.cpp -o /tmp/expected_reset && /tmp/expected_reset

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

static std::atomic<bool> locked{false};
static std::atomic<int> inside{0};
static std::atomic<long> overlaps{0};

static void lock_broken() {
    bool expected = false;
    while (!locked.compare_exchange_weak(expected, true)) {
    }
}

static void lock_fixed() {
    bool expected = false;
    while (!locked.compare_exchange_weak(expected, true))
        expected = false;
}

static void run(const char* name, void (*lock)()) {
    overlaps = 0;
    std::vector<std::thread> pool;
    for (int i = 0; i < 4; ++i)
        pool.emplace_back([lock] {
            for (int j = 0; j < 1000000; ++j) {
                lock();
                if (inside.fetch_add(1) != 0)
                    overlaps.fetch_add(1);
                inside.fetch_sub(1);
                locked.store(false);
            }
        });
    for (auto& t : pool)
        t.join();
    std::printf("%-28s two threads inside together %7ld times\n", name, overlaps.load());
}

int main() {
    run("expected not reset (broken):", lock_broken);
    run("expected reset to false:", lock_fixed);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread expected_reset.cpp -o /tmp/expected_reset && /tmp/expected_reset
# -> expected not reset (broken): two threads inside together 1774641 times
# -> expected reset to false:     two threads inside together       0 times
```

</details>

Qua năm lần chạy, bản lỗi để hai thread cùng vào 1704490 tới 1946082 lần. Bản đặt lại `expected = false` sau mỗi lần thất bại thì luôn là 0. Vòng `update_max` ở mục 3.1 thì lại cần đúng hành vi ghi đè này, vì giá trị mới nhất chính là thứ nó phải so tiếp.

## 4. Weak và strong

`compare_exchange_weak()` được phép thất bại dù giá trị bằng `expected` (spurious failure). `compare_exchange_strong()` chỉ thất bại khi giá trị thật sự khác ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange)). Khác biệt này đến từ các CPU dùng cặp lệnh load-exclusive và store-exclusive, như ARM:

- `LDXR` đọc ô nhớ và đặt monitor của core vào trạng thái exclusive cho địa chỉ đó.
- `STXR` chỉ ghi được khi monitor vẫn còn ở trạng thái exclusive, và báo kết quả trong một thanh ghi ([Arm, ARMv8-A Synchronization primitives](https://documentation-service.arm.com/static/5efa1989dbdee951c1ccdea1)).
- Kiến trúc không hứa monitor giữ nguyên trạng thái chỉ vì giá trị chưa đổi. Vì vậy `STXR` có thể thất bại dù không thread nào ghi vào biến.

Chương trình dưới đây chỉ compile rồi xem mã máy của bốn hàm: `strong`, `weak`, `strong` với `acquire` và `strong` với `relaxed`. Bản x86 build trên máy đo. Ba bản ARM64 build trong container Ubuntu 22.04 có gói `g++-aarch64-linux-gnu`:

<details>
<summary>Code</summary>

```cpp
// What compare_exchange compiles to: strong and weak with the default order,
// and strong with acquire and with relaxed. Compile only, then disassemble:
//   g++ -std=c++17 -O2 -c cas_codegen.cpp && objdump -d --no-show-raw-insn -C cas_codegen.o

#include <atomic>

std::atomic<int> a;

bool cas_strong(int expected, int desired) { return a.compare_exchange_strong(expected, desired); }
bool cas_weak(int expected, int desired) { return a.compare_exchange_weak(expected, desired); }

bool cas_acquire(int expected, int desired) {
    return a.compare_exchange_strong(expected, desired, std::memory_order_acquire, std::memory_order_relaxed);
}

bool cas_relaxed(int expected, int desired) {
    return a.compare_exchange_strong(expected, desired, std::memory_order_relaxed);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c cas_codegen.cpp && objdump -d --no-show-raw-insn -C cas_codegen.o
# -> cas_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <cas_strong(int, int)>:
# ->    0:   endbr64
# ->    4:   mov    %edi,%eax
# ->    6:   lock cmpxchg %esi,0x0(%rip)        # e <cas_strong(int, int)+0xe>
# ->    e:   sete   %al
# ->   11:   ret
# ->   12:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   1d:   nopl   (%rax)
# ->
# -> 0000000000000020 <cas_weak(int, int)>:
# ->   20:   endbr64
# ->   24:   mov    %edi,%eax
# ->   26:   lock cmpxchg %esi,0x0(%rip)        # 2e <cas_weak(int, int)+0xe>
# ->   2e:   sete   %al
# ->   31:   ret
# ->   32:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   3d:   nopl   (%rax)
# ->
# -> 0000000000000040 <cas_acquire(int, int)>:
# ->   40:   endbr64
# ->   44:   mov    %edi,%eax
# ->   46:   lock cmpxchg %esi,0x0(%rip)        # 4e <cas_acquire(int, int)+0xe>
# ->   4e:   sete   %al
# ->   51:   ret
# ->   52:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   5d:   nopl   (%rax)
# ->
# -> 0000000000000060 <cas_relaxed(int, int)>:
# ->   60:   endbr64
# ->   64:   mov    %edi,%eax
# ->   66:   lock cmpxchg %esi,0x0(%rip)        # 6e <cas_relaxed(int, int)+0xe>
# ->   6e:   sete   %al
# ->   71:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c cas_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <cas_strong(int, int)>:
# ->    0:   stp     x29, x30, [sp, #-32]!
# ->    4:   adrp    x2, 0 <cas_strong(int, int)>
# ->    8:   add     x2, x2, #0x0
# ->    c:   mov     x29, sp
# ->   10:   str     x19, [sp, #16]
# ->   14:   mov     w19, w0
# ->   18:   bl      0 <__aarch64_cas4_acq_rel>
# ->   1c:   cmp     w0, w19
# ->   20:   cset    w0, eq  // eq = none
# ->   24:   ldr     x19, [sp, #16]
# ->   28:   ldp     x29, x30, [sp], #32
# ->   2c:   ret
# ->
# -> 0000000000000030 <cas_weak(int, int)>:
# ->   30:   stp     x29, x30, [sp, #-32]!
# ->   34:   adrp    x2, 0 <cas_strong(int, int)>
# ->   38:   add     x2, x2, #0x0
# ->   3c:   mov     x29, sp
# ->   40:   str     x19, [sp, #16]
# ->   44:   mov     w19, w0
# ->   48:   bl      0 <__aarch64_cas4_acq_rel>
# ->   4c:   cmp     w0, w19
# ->   50:   cset    w0, eq  // eq = none
# ->   54:   ldr     x19, [sp, #16]
# ->   58:   ldp     x29, x30, [sp], #32
# ->   5c:   ret
# ->
# -> 0000000000000060 <cas_acquire(int, int)>:
# ->   60:   stp     x29, x30, [sp, #-32]!
# ->   64:   adrp    x2, 0 <cas_strong(int, int)>
# ->   68:   add     x2, x2, #0x0
# ->   6c:   mov     x29, sp
# ->   70:   str     x19, [sp, #16]
# ->   74:   mov     w19, w0
# ->   78:   bl      0 <__aarch64_cas4_acq>
# ->   7c:   cmp     w0, w19
# ->   80:   cset    w0, eq  // eq = none
# ->   84:   ldr     x19, [sp, #16]
# ->   88:   ldp     x29, x30, [sp], #32
# ->   8c:   ret
# ->
# -> 0000000000000090 <cas_relaxed(int, int)>:
# ->   90:   stp     x29, x30, [sp, #-32]!
# ->   94:   adrp    x2, 0 <cas_strong(int, int)>
# ->   98:   add     x2, x2, #0x0
# ->   9c:   mov     x29, sp
# ->   a0:   str     x19, [sp, #16]
# ->   a4:   mov     w19, w0
# ->   a8:   bl      0 <__aarch64_cas4_relax>
# ->   ac:   cmp     w0, w19
# ->   b0:   cset    w0, eq  // eq = none
# ->   b4:   ldr     x19, [sp, #16]
# ->   b8:   ldp     x29, x30, [sp], #32
# ->   bc:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c cas_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <cas_strong(int, int)>:
# ->    0:   adrp    x2, 0 <cas_strong(int, int)>
# ->    4:   add     x2, x2, #0x0
# ->    8:   ldaxr   w3, [x2]
# ->    c:   cmp     w3, w0
# ->   10:   b.ne    1c <cas_strong(int, int)+0x1c>  // b.any
# ->   14:   stlxr   w4, w1, [x2]
# ->   18:   cbnz    w4, 8 <cas_strong(int, int)+0x8>
# ->   1c:   cset    w0, eq  // eq = none
# ->   20:   ret
# ->
# -> 0000000000000024 <cas_weak(int, int)>:
# ->   24:   adrp    x2, 0 <cas_strong(int, int)>
# ->   28:   add     x2, x2, #0x0
# ->   2c:   ldaxr   w3, [x2]
# ->   30:   cmp     w3, w0
# ->   34:   b.ne    40 <cas_weak(int, int)+0x1c>  // b.any
# ->   38:   stlxr   w4, w1, [x2]
# ->   3c:   cmp     w4, #0x0
# ->   40:   cset    w0, eq  // eq = none
# ->   44:   ret
# ->   48:   nop
# ->   4c:   nop
# ->
# -> 0000000000000050 <cas_acquire(int, int)>:
# ->   50:   adrp    x2, 0 <cas_strong(int, int)>
# ->   54:   add     x2, x2, #0x0
# ->   58:   ldaxr   w3, [x2]
# ->   5c:   cmp     w3, w0
# ->   60:   b.ne    6c <cas_acquire(int, int)+0x1c>  // b.any
# ->   64:   stxr    w4, w1, [x2]
# ->   68:   cbnz    w4, 58 <cas_acquire(int, int)+0x8>
# ->   6c:   cset    w0, eq  // eq = none
# ->   70:   ret
# ->
# -> 0000000000000074 <cas_relaxed(int, int)>:
# ->   74:   adrp    x2, 0 <cas_strong(int, int)>
# ->   78:   add     x2, x2, #0x0
# ->   7c:   ldxr    w3, [x2]
# ->   80:   cmp     w3, w0
# ->   84:   b.ne    90 <cas_relaxed(int, int)+0x1c>  // b.any
# ->   88:   stxr    w4, w1, [x2]
# ->   8c:   cbnz    w4, 7c <cas_relaxed(int, int)+0x8>
# ->   90:   cset    w0, eq  // eq = none
# ->   94:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c cas_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <cas_strong(int, int)>:
# ->    0:   mov     w3, w0
# ->    4:   adrp    x2, 0 <cas_strong(int, int)>
# ->    8:   add     x2, x2, #0x0
# ->    c:   casal   w3, w1, [x2]
# ->   10:   cmp     w3, w0
# ->   14:   cset    w0, eq  // eq = none
# ->   18:   ret
# ->   1c:   nop
# ->
# -> 0000000000000020 <cas_weak(int, int)>:
# ->   20:   mov     w3, w0
# ->   24:   adrp    x2, 0 <cas_strong(int, int)>
# ->   28:   add     x2, x2, #0x0
# ->   2c:   casal   w3, w1, [x2]
# ->   30:   cmp     w3, w0
# ->   34:   cset    w0, eq  // eq = none
# ->   38:   ret
# ->   3c:   nop
# ->
# -> 0000000000000040 <cas_acquire(int, int)>:
# ->   40:   mov     w3, w0
# ->   44:   adrp    x2, 0 <cas_strong(int, int)>
# ->   48:   add     x2, x2, #0x0
# ->   4c:   casa    w3, w1, [x2]
# ->   50:   cmp     w3, w0
# ->   54:   cset    w0, eq  // eq = none
# ->   58:   ret
# ->   5c:   nop
# ->
# -> 0000000000000060 <cas_relaxed(int, int)>:
# ->   60:   mov     w3, w0
# ->   64:   adrp    x2, 0 <cas_strong(int, int)>
# ->   68:   add     x2, x2, #0x0
# ->   6c:   cas     w3, w1, [x2]
# ->   70:   cmp     w3, w0
# ->   74:   cset    w0, eq  // eq = none
# ->   78:   ret
```

</details>

<div align="center">

| Build | `strong` | `weak` |
|:---|:---|:---|
| x86-64 | `lock cmpxchg` | `lock cmpxchg` |
| ARM64, `-mno-outline-atomics` (ARMv8.0) | `LDAXR`, `STLXR`, rồi `cbnz` quay lại khi `STLXR` thất bại | `LDAXR`, `STLXR`, không quay lại |
| ARM64, `-march=armv8.1-a` (LSE) | `CASAL` | `CASAL` |
| ARM64, mặc định | Gọi `__aarch64_cas4_acq_rel` | Gọi `__aarch64_cas4_acq_rel` |

</div>

- **Trên x86 và trên ARM có LSE, hai bản giống hệt nhau.** `lock cmpxchg` và `CASAL` là một lệnh, không có kiểu thất bại vô cớ.
- **Trên ARMv8.0, `strong` có thêm một vòng lặp.** Nó tự thử lại khi `STLXR` thất bại mà giá trị vẫn bằng. `weak` thì trả `false` luôn.
- **Bản mặc định chọn cách làm lúc chạy.** GCC trên AArch64 bật `-moutline-atomics`, nên mỗi phép atomic gọi một hàm nhỏ trong libgcc. Hàm đó dùng lệnh LSE nếu CPU có, không thì dùng cặp exclusive ([GCC](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html)). Ở mức này `weak` và `strong` là một.

Quy tắc chọn rút ra từ bảng trên:

- **Trong vòng lặp thì dùng `weak`.** Vòng lặp đằng nào cũng thử lại, nên vòng thử lại bên trong `strong` là thừa.
- **Chỉ thử một lần thì dùng `strong`.** Khóa thử, single-flight hay nhận việc mà thất bại vô cớ thì thread bỏ qua một việc nó đáng được làm. Mọi chỗ trong MDD và DTK ở mục 7 và mục 8 đều chỉ thử một lần, và đều dùng `strong`.

## 5. Memory order của CAS

CAS nhận hai memory order. `success` áp dụng cho cả phép đọc rồi ghi khi CAS thành công. `failure` áp dụng cho lần đọc khi CAS thất bại, và không được là `release` hay `acq_rel`, vì khi thất bại không có lần ghi nào ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange)). Bản chỉ nhận một order thì tự suy ra `failure`: `acq_rel` thành `acquire`, `release` thành `relaxed`.

Mã máy ở mục 4 cho thấy order đổi lệnh trên ARM64, còn trên x86 thì không:

<div align="center">

| Order (`success`) | ARMv8.0 | LSE | x86-64 |
|:---|:---|:---|:---|
| `seq_cst`, mặc định | `LDAXR`, `STLXR` | `CASAL` | `lock cmpxchg` |
| `acquire` | `LDAXR`, `STXR` | `CASA` | `lock cmpxchg` |
| `relaxed` | `LDXR`, `STXR` | `CAS` | `lock cmpxchg` |

</div>

Chọn order theo cùng quy tắc với mọi phép atomic khác ([memory-order.md](../../memory-order/memory-order.md)):

- **Khóa thử**: `acquire` khi thành công, `relaxed` khi thất bại. Bên mở khóa dùng store `release`.
- **Đếm, tìm max, giới hạn tần suất**: `relaxed`, vì con số không chở dữ liệu nào khác.
- **Công bố một node mới bằng CAS**, như `push` của stack không khóa: `release` khi thành công, để thread `pop` bằng `acquire` thấy đủ nội dung node.

MDD và DTK để mặc định `seq_cst` ở mọi chỗ. Trên x86, mọi order đều ra cùng một lệnh `lock cmpxchg`, nên chọn order chặt hơn cần thiết không tốn gì.

## 6. Vấn đề ABA

CAS chỉ so giá trị, không biết giá trị đó đã đổi bao nhiêu lần. Nếu biến đổi từ A sang B rồi về lại A trong lúc một thread đang chuẩn bị CAS, thread đó vẫn thấy A và CAS thành công. Với số đếm thì không sao. Với con trỏ thì nguy hiểm, vì cùng một con trỏ không có nghĩa là cấu trúc dữ liệu vẫn ở trạng thái cũ.

Ví dụ kinh điển là stack không khóa của Treiber: một danh sách liên kết mà `push` và `pop` đổi `head` bằng CAS ([Treiber stack](https://en.wikipedia.org/wiki/Treiber_stack)). Hình dưới đây là một lần `pop` gặp ABA:

<p align="center">
  <img src="images/aba.svg" alt="Thread 1 đọc head A và next B rồi dừng; thread 2 pop A, pop và free B, push A lại; compare_exchange của thread 1 vẫn thành công và đặt head thành B đã bị free">
</p>

1. Thread 1 bắt đầu `pop`: đọc `head` là A và `A->next` là B, rồi bị dừng trước khi CAS.
2. Thread 2 `pop` A, `pop` B rồi giải phóng B.
3. Thread 2 `push` A trở lại, nên `head` lại là A, còn `A->next` giờ là C.
4. Thread 1 chạy tiếp. `head` vẫn là A, nên `compare_exchange(A, B)` thành công và đặt `head` thành B, một node đã bị giải phóng.

Chương trình dưới đây dựng đúng kịch bản này với hai thread, hai lần: một lần `head` chỉ là con trỏ, một lần `head` kèm bộ đếm. Node không bị giải phóng thật mà chỉ bị đánh dấu `freed`, để chương trình không có undefined behavior:

<details>
<summary>Code</summary>

```cpp
// The ABA problem on a lock-free stack (a Treiber stack) holding A, B, C.
// Thread 1 starts a pop: it reads head A and A's next, B, then pauses. Thread 2
// pops A, pops and frees B, and pushes A back. Head is A again, so thread 1's
// compare_exchange(A -> B) succeeds and puts the freed B back on the stack.
// The second stack pairs head with a counter that every change bumps, so the
// same compare_exchange sees a new counter and fails.
//
// Build and run (the 16-byte head needs libatomic):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread aba.cpp -o /tmp/aba -latomic && /tmp/aba

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

struct node {
    char name;
    node* next;
    bool freed;
};

struct tagged {
    node* ptr;
    unsigned long tag;
};

static std::atomic<int> step{0};

// Plain head: compare_exchange compares the pointer only.
struct plain_stack {
    std::atomic<node*> head{nullptr};

    void push(node* n) {
        node* old = head.load();
        do {
            n->next = old;
        } while (!head.compare_exchange_weak(old, n));
    }

    template <typename Pause>
    node* pop(Pause pause, int& attempts) {
        node* old = head.load();
        while (old) {
            node* next = old->next;
            pause();
            ++attempts;
            if (head.compare_exchange_weak(old, next))
                return old;
        }
        return nullptr;
    }

    node* top() const { return head.load(); }
};

// Tagged head: compare_exchange compares the pointer and the counter.
struct tagged_stack {
    std::atomic<tagged> head{tagged{nullptr, 0}};

    void push(node* n) {
        tagged old = head.load();
        do {
            n->next = old.ptr;
        } while (!head.compare_exchange_weak(old, tagged{n, old.tag + 1}));
    }

    template <typename Pause>
    node* pop(Pause pause, int& attempts) {
        tagged old = head.load();
        while (old.ptr) {
            node* next = old.ptr->next;
            pause();
            ++attempts;
            if (head.compare_exchange_weak(old, tagged{next, old.tag + 1}))
                return old.ptr;
        }
        return nullptr;
    }

    node* top() const { return head.load().ptr; }
};

template <typename Stack>
static void run(const char* name) {
    static node a, b, c;
    a = {'A', nullptr, false};
    b = {'B', nullptr, false};
    c = {'C', nullptr, false};
    Stack s;
    s.push(&c);
    s.push(&b);
    s.push(&a);
    step = 0;

    int attempts = 0;
    node* popped = nullptr;
    std::thread first([&] {
        bool paused = false;
        popped = s.pop(
            [&] {
                if (paused)
                    return;
                paused = true;
                step = 1;
                while (step != 2) {
                }
            },
            attempts);
    });
    std::thread second([&] {
        while (step != 1) {
        }
        int unused = 0;
        auto no_pause = [] {};
        node* x = s.pop(no_pause, unused);
        node* y = s.pop(no_pause, unused);
        y->freed = true;
        s.push(x);
        step = 2;
    });
    first.join();
    second.join();

    std::string left;
    for (node* n = s.top(); n; n = n->next) {
        if (!left.empty())
            left += ' ';
        left += n->name;
        if (n->freed)
            left += "(freed)";
    }
    std::printf("%-15s thread 1 popped %c after %d compare_exchange, stack now: %s\n", name, popped->name, attempts,
                left.c_str());
}

int main() {
    run<plain_stack>("plain head:");
    run<tagged_stack>("tagged head:");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread aba.cpp -o /tmp/aba -latomic && /tmp/aba
# -> plain head:     thread 1 popped A after 1 compare_exchange, stack now: B(freed) C
# -> tagged head:    thread 1 popped A after 2 compare_exchange, stack now: C
```

</details>

- **Head chỉ là con trỏ**: CAS đầu tiên thành công, và stack còn `B(freed) C`. Lần `pop` kế tiếp sẽ trả về một node đã bị giải phóng.
- **Head kèm bộ đếm** (tagged pointer): mỗi lần đổi `head` thì bộ đếm tăng 1. Thread 1 đọc được `(A, 3)`, nhưng tới lúc CAS thì `head` đã là `(A, 6)`, nên CAS thất bại. Thread 1 đọc lại, `pop` A, và stack còn đúng C.

Ba cách sửa hay dùng:

- **Tagged pointer 16 byte.** Con trỏ cộng bộ đếm 8 byte cần CAS 16 byte, tức `lock cmpxchg16b` qua libatomic. `is_lock_free()` của kiểu này trả `false`, dù không có mutex nào (mục 3.4 của [atomic.md](../atomic.md)).
- **Bộ đếm trong các bit thừa của con trỏ.** Địa chỉ user space trên x86-64 thường chỉ dùng 47 bit thấp, nên 16 bit cao chứa được bộ đếm và CAS vẫn là 8 byte. Bộ đếm 16 bit có thể quay vòng, nên cách này chỉ làm ABA hiếm hơn chứ không loại bỏ được.
- **Không giải phóng node khi còn thread đang đọc nó.** Hazard pointer và epoch-based reclamation chặn đúng bước 2, nên địa chỉ của node không bị dùng lại khi thread 1 còn giữ nó. C++26 thêm `std::hazard_pointer` ([cppreference](https://en.cppreference.com/w/cpp/header/hazard_pointer), [P2530](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2023/p2530r3.pdf)).

Cấu trúc dữ liệu không khóa là một chủ đề riêng, sẽ viết ở `multithread/lock_free/`.

## 7. Ứng dụng trên Linux (MDD)

### 7.1. Một lần refresh cho nhiều lời gọi

**Bài toán.** Trang Engines của UI hỏi `EngineStatus` mỗi 2 giây, và `MsgServer` chạy mỗi message trên một thread riêng (mục 6.1 của [atomic.md](../atomic.md)). Trả lời cần refresh trạng thái engine từ MD Core bằng vài HTTP call. Comment trong code ghi lại chuyện xảy ra khi client hỏi nhanh hơn MD Core trả lời, ví dụ UI quên dọn một interval trong lúc MD Core trả lỗi 500 lúc boot: hàng nghìn thread cùng kẹt trong các HTTP call này và chiếm hết mọi core ([`EngineApi_impl.h`, dòng 212-217](code/mdd/EngineApi_impl.h#L212-L217)).

**Cách làm.** Single-flight, tức mỗi lúc chỉ một thread refresh ([dòng 218-242](code/mdd/EngineApi_impl.h#L218-L242)):

- Một cờ `static std::atomic_bool refresh_in_flight`. Thread nào CAS được cờ từ `false` sang `true` thì refresh.
- Struct `ClearFlag` đặt cờ về `false` trong destructor, nên exception trong lúc refresh cũng không làm cờ kẹt ở `true`.
- Thread thua CAS không chờ. Nó đi thẳng xuống phần dựng câu trả lời từ cache của `Engine::Instance()`, phần mà thread thắng cũng dùng sau khi refresh xong ([dòng 244-251](code/mdd/EngineApi_impl.h#L244-L251)).

Chương trình dưới đây dựng lại bài toán: 20 client hỏi mỗi 2 ms trong một giây, mỗi lần refresh mất 50 ms:

<details>
<summary>Code</summary>

```cpp
// Twenty client threads ask for the engine status every 2 ms for one second.
// Answering needs a refresh that takes 50 ms, like an HTTP call to MD Core.
// Without single-flight every caller refreshes, so refreshes pile up. With a
// compare_exchange on a flag, one caller refreshes and the others answer from
// the last result. Peak counts how many refreshes ran at the same time.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread single_flight.cpp -o /tmp/single_flight && /tmp/single_flight

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

static std::atomic<int> in_flight{0};
static std::atomic<int> peak{0};
static std::atomic<long> refreshes{0};
static std::atomic<long> cached{0};
static std::atomic<bool> refresh_in_flight{false};

static void refresh() {
    int now = in_flight.fetch_add(1) + 1;
    int seen = peak.load();
    while (now > seen && !peak.compare_exchange_weak(seen, now)) {
    }
    refreshes.fetch_add(1);
    std::this_thread::sleep_for(50ms);
    in_flight.fetch_sub(1);
}

static void status_every_caller() { refresh(); }

static void status_single_flight() {
    bool expected = false;
    if (!refresh_in_flight.compare_exchange_strong(expected, true)) {
        cached.fetch_add(1);
        return;
    }
    struct clear_flag {
        ~clear_flag() { refresh_in_flight.store(false); }
    } clear;
    refresh();
}

static void run(const char* name, void (*status)()) {
    peak = 0;
    refreshes = 0;
    cached = 0;
    std::vector<std::thread> clients;
    auto end = std::chrono::steady_clock::now() + 1s;
    for (int i = 0; i < 20; ++i)
        clients.emplace_back([&] {
            while (std::chrono::steady_clock::now() < end) {
                status();
                std::this_thread::sleep_for(2ms);
            }
        });
    for (auto& t : clients)
        t.join();
    std::printf("%-15s %4ld refreshes, at most %2d at once, %5ld answers from cache\n", name, refreshes.load(),
                peak.load(), cached.load());
}

int main() {
    run("every caller:", status_every_caller);
    run("single-flight:", status_single_flight);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread single_flight.cpp -o /tmp/single_flight && /tmp/single_flight
# -> every caller:    400 refreshes, at most 20 at once,     0 answers from cache
# -> single-flight:    20 refreshes, at most  1 at once,  9231 answers from cache
```

</details>

Qua bốn lần chạy, kết quả gần như không đổi. Không có single-flight thì có 400 lần refresh và 20 lần chạy cùng lúc, tức client nào cũng đang kẹt trong refresh. Có single-flight thì chỉ còn 20 lần refresh, mỗi lúc một lần, và hơn 9200 câu trả lời lấy ngay từ cache. Số lần gọi tới MD Core giảm từ 400 xuống 20.

CAS ở đây là `strong` vì chỉ thử một lần (mục 4). Cái giá là thread thua có thể nhận câu trả lời cũ tới một chu kỳ refresh. Với một trang hỏi lại sau 2 giây, đổi như vậy là hợp lý.

### 7.2. Câu trả lời của thread thua

**Bài toán.** Cùng file có một single-flight thứ hai, cho câu hỏi máy có tới được server tải engine của OPSWAT không. Câu trả lời quyết định nút cập nhật online trên UI có bật hay không. Lần dò mạng có thể lâu hơn chu kỳ hỏi 2 giây, nên chuyện một lời hỏi đến khi lần dò còn đang chạy là bình thường. Comment trong code ghi lại lỗi của bản cũ ([`EngineApi_impl.h`, dòng 435-452](code/mdd/EngineApi_impl.h#L435-L452)):

- Kết quả là một `bool` khởi tạo bằng `false`, và thread thua CAS nhận đúng giá trị đó.
- Lúc mới boot chưa lần dò nào xong, nên thread thua nhận `false`, nghĩa là không tới được.
- Nút cập nhật bị tô xám trên một máy khỏe ngay sau khi boot, và cả giữa lúc MD Core đang tải engine từ chính server đó.

**Cách làm.** Kết quả thành nhiều trạng thái và bắt đầu từ `Unknown` ([dòng 453-481](code/mdd/EngineApi_impl.h#L453-L481)):

- Thread thua trả về `last_verdict`, có thể vẫn là `Unknown`.
- Chỉ kết quả chắc chắn `Unreachable` mới tắt nút. `Unknown` và `Inconclusive` để nút như cũ.
- Lần dò hết thời gian (`Inconclusive`) không ghi đè kết quả đã biết, vì trên đường truyền bận, timeout là chuyện thường của một mạng khỏe.

CAS chỉ chọn ai làm việc. Thread thua trả lời gì mới là phần phải thiết kế, và "chưa biết" phải phân biệt được với "không". Lấy giá trị mặc định của kiểu (`false`, 0, chuỗi rỗng) làm câu trả lời cho thread thua là cách dễ nhất để biến "chưa biết" thành một câu trả lời sai.

### 7.3. Giới hạn tần suất ghi log

**Bài toán.** Phía LCD, `MsgClient` từ chối message khi đã có 64 handler chạy. Khi bị dồn dập, nhánh từ chối chạy cho từng frame. Ghi một dòng log cho mỗi lần thì log tràn, nên LCD chỉ ghi tối đa một dòng mỗi giây, kèm số message đã bỏ từ dòng trước ([`MsgClient.h`, dòng 164-174](code/mdd/MsgClient.h#L164-L174)).

**Cách làm.** Một mốc thời gian `_last_drop_log_ms` và một bộ đếm `_dropped_since_log`, đều atomic ([dòng 42-49](code/mdd/MsgClient.h#L42-L49)):

- `ShouldLogDropped()` đọc mốc cũ. Đã qua 1000 ms thì CAS mốc từ giá trị cũ sang thời điểm hiện tại.
- Mỗi giây chỉ một thread CAS thành công. Thread đó ghi log kèm `_dropped_since_log.exchange(0)`, vừa lấy số message bỏ từ dòng trước vừa đặt bộ đếm về 0.
- Các thread khác chỉ `fetch_add(1)` vào bộ đếm.

`WaitingResponse` của LCD dùng đúng hàm này cho các response lạ hay trùng từ phía bên kia ([`WaitingResponse.h`, dòng 35-41](code/mdd/WaitingResponse.h#L35-L41)).

CAS cần ở đây vì mốc mới chỉ được ghi khi mốc cũ vẫn là cái mình vừa kiểm. Chương trình dưới đây cho tám thread bỏ message liên tục trong ba giây, với bản CAS và bản đọc rồi `store()`:

<details>
<summary>Code</summary>

```cpp
// Eight threads drop messages as fast as they can for three seconds. Each drop
// asks whether it may write a log line, at most one a second: the winner logs
// how many drops happened since the last line, the others only count. The
// compare_exchange version lets exactly one thread through each second; the
// load-then-store version lets through every thread that saw the old time.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread log_limiter.cpp -o /tmp/log_limiter && /tmp/log_limiter

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;

static std::atomic<long long> last_log_ms{0};
static std::atomic<long> since_log{0};

static long long ms_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count();
}

static bool should_log_cas() {
    long long now = ms_now();
    long long last = last_log_ms.load();
    return now - last >= 1000 && last_log_ms.compare_exchange_strong(last, now);
}

static bool should_log_store() {
    long long now = ms_now();
    long long last = last_log_ms.load();
    if (now - last < 1000)
        return false;
    last_log_ms.store(now);
    return true;
}

static void run(const char* name, bool (*should_log)()) {
    last_log_ms = 0;
    since_log = 0;
    std::atomic<long> lines{0}, drops{0}, reported{0};
    std::vector<std::thread> pool;
    auto end = clk::now() + std::chrono::seconds(3);
    for (int i = 0; i < 8; ++i)
        pool.emplace_back([&] {
            long mine = 0;
            while (clk::now() < end) {
                ++mine;
                if (should_log()) {
                    lines.fetch_add(1);
                    reported.fetch_add(since_log.exchange(0) + 1);
                } else {
                    since_log.fetch_add(1);
                }
            }
            drops.fetch_add(mine);
        });
    for (auto& t : pool)
        t.join();
    std::printf("%-18s %3ld log lines, %ld drops = %ld reported + %ld waiting for the next line\n", name,
                lines.load(), drops.load(), reported.load(), since_log.load());
}

int main() {
    run("compare_exchange:", should_log_cas);
    run("load, then store:", should_log_store);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread log_limiter.cpp -o /tmp/log_limiter && /tmp/log_limiter
# -> compare_exchange:    4 log lines, 85642710 drops = 85634805 reported + 7905 waiting for the next line
# -> load, then store:    9 log lines, 82866755 drops = 82850393 reported + 16362 waiting for the next line
```

</details>

Qua bốn lần chạy, bản CAS luôn ghi đúng 4 dòng: một dòng lúc bắt đầu và một dòng mỗi giây. Bản đọc rồi `store()` ghi 8 tới 10 dòng, vì nhiều thread cùng thấy mốc cũ đã quá 1000 ms trước khi một thread kịp ghi mốc mới. Ở cả hai bản, số message bỏ luôn bằng số đã báo cộng số đang chờ dòng log sau, vì bộ đếm chỉ đổi bằng `fetch_add()` và `exchange()`.

## 8. Ứng dụng trên Windows (DTK)

### 8.1. Một lần tải cho nhiều ổ

**Bài toán.** DTK tải gói image MetaDefender Drive (`mdd-dd.tgz`) để cập nhật ổ. Việc tải đến từ hai phía: người dùng bấm tải trên UI, hoặc lượt đồng bộ tự động của từng ổ khi có bản mới. Cắm ba ổ cùng lúc thì ba lượt đồng bộ cùng muốn tải đúng một gói, và gói đó chỉ nên tải một lần.

**Cách làm.** `Upgrade::TrySetDownloadDriveImageRunning()` CAS cờ `_download_drive_image_running` từ `false` sang `true` ([`Upgrade.cpp`, dòng 40-43](code/dtk/Upgrade.cpp#L40-L43), [`Upgrade.h`, dòng 116-118](code/dtk/Upgrade.h#L116-L118)). Hai nơi gọi xử lý thread thua theo hai cách:

- **Báo bận.** `DownloadDriveImagePackage()` thua CAS thì trả lỗi "A MetaDefender Drive image download is already running." cho UI. Thắng thì giữ một struct RAII đặt lại cờ khi hàm thoát ([`FlashManager.cpp`, dòng 2603-2613](../code/dtk/FlashManager.cpp#L2603-L2613)).
- **Chờ rồi dùng lại kết quả.** Lượt đồng bộ của một ổ thua CAS thì cứ 500 ms đọc lại cờ một lần, tới khi lượt tải kia xong. Tải lỗi thì bỏ qua. Tải được thì chép gói đã tải sang ổ của mình thay vì tải lại. Lượt thắng bọc phần tải trong `try`, `catch`, rồi đặt lại cờ ở cuối ([dòng 5693-5718](../code/dtk/FlashManager.cpp#L5693-L5718)).

CAS chỉ chọn ra thread thắng, không có cách nào bắt thread thua chờ. Muốn thread thua chờ kết quả thì phải thêm một cơ chế chờ riêng. DTK đọc lại cờ theo chu kỳ. Condition variable hay `std::shared_future` cũng làm được, và thread thua thức dậy ngay lúc có kết quả thay vì tối đa 500 ms sau.

### 8.2. Bỏ lệnh đồng bộ trùng

**Bài toán.** Kiosk gửi lệnh đồng bộ tới DTK, và có lúc gửi lại khi lượt trước chưa xong. Khi đó hai lượt đồng bộ chạy chồng lên nhau, cùng ghi các file engine có tên cố định. Comment trong code ghi lại hậu quả: lỗi sharing violation ("error code: 32"), file đọc ra dở dang ("bad conversion"), và crash khi hai lượt cùng khởi động thread của `NetworkMonitor` ([`FlashManager.h`, dòng 320-327](../code/dtk/FlashManager.h#L320-L327), [`FlashManager.cpp`, dòng 5468-5472](../code/dtk/FlashManager.cpp#L5468-L5472)).

**Cách làm.** `AutoSyncImpl()` mở đầu bằng một khóa thử ([`FlashManager.cpp`, dòng 5468-5483](../code/dtk/FlashManager.cpp#L5468-L5483)):

```cpp
bool expected = false;
if (!_autoSyncRunning.compare_exchange_strong(expected, true)) {
    return false;  // a sync is already running: log and drop this trigger
}
struct AutoSyncGuard {
    std::atomic<bool> &flag;
    ~AutoSyncGuard() { flag.store(false); }
} autoSyncGuard{ _autoSyncRunning };
```

Hai lệnh đến cùng lúc thì chỉ một lệnh đổi được `false` thành `true`, lệnh kia ghi log rồi bỏ qua. Viết bằng `load()` rồi `store()` thì cả hai đều có thể thấy `false` và cùng chạy, như bản đọc rồi `store()` ở mục 7.3. Struct `AutoSyncGuard` đặt lại cờ khi hàm thoát bằng mọi đường, kể cả exception. Cờ đặt lại bằng tay ở từng lệnh `return` thì chỉ cần một exception là cờ kẹt ở `true`, và tính năng đồng bộ tắt luôn tới khi khởi động lại.

## 9. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Phép đọc rồi ghi đã có lệnh riêng: cộng, OR, đổi giá trị | `fetch_add()`, `fetch_or()`, `exchange()`, không viết vòng CAS |
| Giá trị mới tính từ giá trị cũ mà không có lệnh riêng | Vòng `compare_exchange_weak()` |
| Chọn đúng một thread làm việc | Một lần `compare_exchange_strong()`, kèm RAII đặt lại cờ |
| Chọn một thread và bắt các thread khác chờ kết quả | `std::call_once`, hoặc mutex với condition variable |
| Cờ `bool` chỉ cần nhận một lần | `exchange(false)` cũng đủ, không cần CAS |
| Cấu trúc dữ liệu không khóa dựa trên con trỏ | CAS kèm tagged pointer hay hazard pointer. Đa số trường hợp mutex đơn giản hơn |
| Nhiều biến phải đổi cùng nhau | Mutex |

</div>

Thread thua CAS làm gì là quyết định thiết kế quan trọng nhất của mỗi chỗ dùng:

<div align="center">

| Thread thua | Ca trong note |
|:---|:---|
| Trả lời ngay từ cache | Refresh trạng thái engine của MDD (mục 7.1) |
| Trả kết quả gần nhất, kể cả `Unknown` | Dò mạng tới server của OPSWAT (mục 7.2) |
| Chỉ đếm, để thread thắng báo một lần | Giới hạn log của LCD (mục 7.3) |
| Báo bận cho người gọi | Tải gói image từ UI của DTK (mục 8.1) |
| Chờ rồi dùng lại kết quả | Đồng bộ nhiều ổ của DTK (mục 8.1) |
| Bỏ qua việc trùng | `AutoSyncImpl` của DTK (mục 8.2) |

</div>

## 10. Sai lầm thường gặp

- **Viết vòng CAS cho phép đã có lệnh riêng.** Phép cộng bằng vòng CAS chậm gấp 2.4 tới 3 lần `fetch_add()` khi bốn tới sáu thread tranh nhau (mục 3.2).
- **Quên rằng `compare_exchange` ghi đè `expected` khi thất bại.** Khóa thử không đặt lại `expected` để hai thread cùng vào gần hai triệu lần trong demo (mục 3.3).
- **Gọi `compare_exchange_weak()` ngoài vòng lặp.** Trên ARMv8.0 nó có thể thất bại dù giá trị bằng (mục 4).
- **CAS trên con trỏ mà quên ABA.** Con trỏ giống nhau không có nghĩa là cấu trúc dữ liệu chưa đổi (mục 6).
- **Dùng CAS thay `std::call_once` cho khởi tạo một lần.** Thread thua thấy cờ đã bật và dùng tài nguyên ngay, trong khi thread thắng còn đang khởi tạo. Muốn mọi thread chờ khởi tạo xong thì dùng `std::call_once` hay biến `static` cục bộ.
- **Cho thread thua nhận giá trị mặc định như một câu trả lời thật.** "Chưa biết" bị đọc thành "không" (mục 7.2).
- **Đặt lại cờ bằng tay ở từng lệnh `return`.** Một exception làm cờ kẹt mãi ở `true`. Đặt lại trong destructor như `ClearFlag` và `AutoSyncGuard` (mục 7.1, 8.2).
- **CAS trên struct có padding.** Trước C++20, CAS so cả các bit padding, nên hai giá trị bằng nhau theo từng trường vẫn có thể làm `compare_exchange_strong()` thất bại mãi ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange)).

## 11. Tóm tắt nhanh (cheat sheet)

- **CAS**: ghi `desired` chỉ khi giá trị vẫn bằng `expected`. Thất bại thì `expected` nhận giá trị hiện tại.
- **x86**: `lock cmpxchg`, kể cả khi thất bại vẫn ghi lại ô nhớ. **ARM64**: `LDAXR`, `STLXR` trên ARMv8.0, `CASAL` với LSE, mặc định gọi `__aarch64_cas4_*` để chọn lúc chạy.
- **Vòng CAS**: dựng phép không có lệnh riêng. Khi tranh chấp, chậm 2.4 tới 3 lần `fetch_add()`, và có lần thử lại 256 lần.
- **`weak` và `strong`**: `weak` trong vòng lặp, `strong` khi chỉ thử một lần.
- **Memory order**: hai tham số `success` và `failure`. `failure` không được là `release` hay `acq_rel`.
- **ABA**: tagged pointer, bộ đếm trong bit thừa, hazard pointer hay epoch.
- **Thread thua**: quyết định nó làm gì, và đừng để "chưa biết" thành "không".
- **Mẫu dùng thật**: single-flight trả lời từ cache (MDD `GetEngineStatusHelper`), kết quả nhiều trạng thái cho thread thua (MDD `OpswatDownloadsReachabilitySingleFlight`), giới hạn tần suất log (LCD `ShouldLogDropped`), một lần tải cho nhiều ổ (DTK `TrySetDownloadDriveImageRunning`), bỏ lệnh trùng (DTK `AutoSyncImpl`).

## 12. Nguồn tham khảo

- cppreference: [`compare_exchange`](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange) (ngữ nghĩa, so sánh theo bit, spurious failure, memory order khi thất bại, padding), [`<hazard_pointer>`](https://en.cppreference.com/w/cpp/header/hazard_pointer).
- Intel: [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html), tập 2A, lệnh CMPXCHG (luôn ghi lại ô nhớ), và tập 3A, phần Effects of a LOCK Operation on Internal Processor Caches.
- Arm: [ARMv8-A Synchronization primitives](https://documentation-service.arm.com/static/5efa1989dbdee951c1ccdea1) (load-exclusive, store-exclusive, exclusive monitor).
- GCC: [AArch64 Options](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html) (`-moutline-atomics`, LSE).
- ABA và stack không khóa: [ABA problem](https://en.wikipedia.org/wiki/ABA_problem), [Treiber stack](https://en.wikipedia.org/wiki/Treiber_stack), [P2530 Hazard Pointers for C++26](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2023/p2530r3.pdf).
- MDD: submodule `mdd-drive-backend` commit `375c98f2`: `MddCoreApi/EngineApi_impl.h`. Submodule `mdd-drive-lcd` commit `1bcaa746`: `MsgClient.h`, `WaitingResponse.h`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
- DTK, repo `mdd-drive-toolkit` commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/Upgrade.cpp`, `NewMetaDefender-Drive-Creator/Upgrade.h`, chép nguyên văn vào [`code/dtk/`](code/dtk/). `FlashManager.h` và `FlashManager.cpp` cùng commit dùng chung bản chép trong [`../code/dtk/`](../code/dtk/).
