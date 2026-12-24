# memory_order_seq_cst

> Note này đọc sau [memory-order.md](../../memory-order.md), cùng note [`acquire`](../acquire/acquire.md) và [`release`](../release/release.md). Điều đáng ngạc nhiên nhất: một khóa Peterson viết bằng store `release` và load `acquire` để hai thread cùng vào critical section trong 831 tới 166213 trên một triệu vòng. Viết bằng `seq_cst` thì không vòng nào (mục 4). Trên x86, cái giá dồn hết vào store: một store `seq_cst` tốn khoảng 3.6 ns, gấp hơn 20 lần một store `release` (mục 5).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Thread trong các phép đo được ghim vào các P-core khác nhau. Mã máy ARM64 lấy từ cross compiler GCC `11.4` trong container Ubuntu 22.04 và GCC `13.3` trong container Ubuntu 24.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Mã nguồn Linux tra online ở tag `v6.8`.

## 1. Ý chính cần nắm

**`memory_order_seq_cst`** (sequentially consistent) là memory order mạnh nhất, và là mặc định khi không ghi order. Nó có mọi bảo đảm của `acquire` và `release`, cộng một thứ tự chung: mọi phép `seq_cst` trong chương trình nằm trên một hàng duy nhất mà mọi thread cùng thấy.

> Chỉ `seq_cst` chặn được kiểu "ghi biến của mình, rồi đọc biến của thread khác" bị đổi chỗ.

Ba điều quan trọng nhất:

- **Là gì**: load `seq_cst` là `acquire`, store `seq_cst` là `release`, cộng một thứ tự chung. Trên x86, load là `mov` còn store là `xchg`. Trên ARM64 là `LDAR` và `STLR` (mục 3).
- **Để làm gì**: những thuật toán mà mỗi thread ghi một biến rồi đọc biến của thread khác, như khóa Dekker, khóa Peterson, hay cơ chế ngủ và đánh thức thread (mục 4, mục 6).
- **Vì sao phải hiểu kỹ**: nó là lựa chọn an toàn khi chưa chắc, nhưng trên x86 mỗi store `seq_cst` là một lệnh `lock` (mục 5). Bảo đảm của nó cũng chỉ giữ khi mọi phép tham gia thuật toán đều là `seq_cst` (mục 2).

## 2. Bảo đảm

Một phép `seq_cst` có tất cả bảo đảm của order tương ứng: load là `acquire`, store là `release`, phép đọc rồi ghi là `acq_rel`. Phần thêm là thứ tự chung, gọi là S ([cppreference](https://en.cppreference.com/w/cpp/atomic/memory_order)):

- Mọi phép `seq_cst` và mọi fence `seq_cst` nằm trên S.
- S khớp với happens-before, và khớp với thứ tự sửa đổi của từng biến.
- Một load `seq_cst` đọc lần ghi `seq_cst` gần nhất đứng trước nó trên S, hoặc một lần ghi không phải `seq_cst` mới hơn.

Hệ quả rõ nhất là phép thử store buffer. Thread 1 ghi `x` rồi đọc `y`, thread 2 ghi `y` rồi đọc `x`. Trên S, một trong hai lần ghi phải đứng trước lần đọc của thread kia, nên ít nhất một thread đọc được 1. Với `release` và `acquire` thì không có S, và cả hai có thể cùng đọc 0 (mục 2.2 của [memory-order.md](../../memory-order.md)).

Bảo đảm này chỉ phủ các phép `seq_cst`. Một thuật toán cần thứ tự chung mà có một phép viết bằng `release` hay `acquire` thì kẽ hở có thể mở lại đúng ở phép đó. Trên x86, store `release` là `mov` thường, nên nó vẫn đổi chỗ được với một load phía sau, kể cả load `seq_cst`.

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của store `release` để so sánh, cùng load, store, `fetch_add()` và fence với `seq_cst`:

<details>
<summary>Code</summary>

```cpp
// What seq_cst operations compile to, next to a release store. Compile only,
// then disassemble:
//   g++ -std=c++17 -O2 -c seq_cst_codegen.cpp && objdump -d --no-show-raw-insn -C seq_cst_codegen.o

#include <atomic>

std::atomic<int> a;

void store_release(int v) { a.store(v, std::memory_order_release); }
int load_seq_cst() { return a.load(std::memory_order_seq_cst); }
void store_seq_cst(int v) { a.store(v, std::memory_order_seq_cst); }
int add_seq_cst() { return a.fetch_add(1, std::memory_order_seq_cst); }
void fence_seq_cst() { std::atomic_thread_fence(std::memory_order_seq_cst); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c seq_cst_codegen.cpp && objdump -d --no-show-raw-insn -C seq_cst_codegen.o
# -> seq_cst_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_release(int)>:
# ->    0:   endbr64
# ->    4:   mov    %edi,0x0(%rip)        # a <store_release(int)+0xa>
# ->    a:   ret
# ->    b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000010 <load_seq_cst()>:
# ->   10:   endbr64
# ->   14:   mov    0x0(%rip),%eax        # 1a <load_seq_cst()+0xa>
# ->   1a:   ret
# ->   1b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000020 <store_seq_cst(int)>:
# ->   20:   endbr64
# ->   24:   xchg   %edi,0x0(%rip)        # 2a <store_seq_cst(int)+0xa>
# ->   2a:   ret
# ->   2b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000030 <add_seq_cst()>:
# ->   30:   endbr64
# ->   34:   mov    $0x1,%eax
# ->   39:   lock xadd %eax,0x0(%rip)        # 41 <add_seq_cst()+0x11>
# ->   41:   ret
# ->   42:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   4d:   nopl   (%rax)
# ->
# -> 0000000000000050 <fence_seq_cst()>:
# ->   50:   endbr64
# ->   54:   lock orq $0x0,(%rsp)
# ->   5a:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c seq_cst_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_release(int)>:
# ->    0:   adrp    x1, 0 <store_release(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   stlr    w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_seq_cst()>:
# ->   10:   adrp    x0, 0 <store_release(int)>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <store_seq_cst(int)>:
# ->   20:   adrp    x1, 0 <store_release(int)>
# ->   24:   add     x1, x1, #0x0
# ->   28:   stlr    w0, [x1]
# ->   2c:   ret
# ->
# -> 0000000000000030 <add_seq_cst()>:
# ->   30:   stp     x29, x30, [sp, #-16]!
# ->   34:   adrp    x1, 0 <store_release(int)>
# ->   38:   mov     w0, #0x1                        // #1
# ->   3c:   mov     x29, sp
# ->   40:   add     x1, x1, #0x0
# ->   44:   bl      0 <__aarch64_ldadd4_acq_rel>
# ->   48:   ldp     x29, x30, [sp], #16
# ->   4c:   ret
# ->
# -> 0000000000000050 <fence_seq_cst()>:
# ->   50:   dmb     ish
# ->   54:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c seq_cst_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_release(int)>:
# ->    0:   adrp    x1, 0 <store_release(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   stlr    w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_seq_cst()>:
# ->   10:   adrp    x0, 0 <store_release(int)>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <store_seq_cst(int)>:
# ->   20:   adrp    x1, 0 <store_release(int)>
# ->   24:   add     x1, x1, #0x0
# ->   28:   stlr    w0, [x1]
# ->   2c:   ret
# ->
# -> 0000000000000030 <add_seq_cst()>:
# ->   30:   adrp    x1, 0 <store_release(int)>
# ->   34:   add     x1, x1, #0x0
# ->   38:   ldaxr   w0, [x1]
# ->   3c:   add     w2, w0, #0x1
# ->   40:   stlxr   w3, w2, [x1]
# ->   44:   cbnz    w3, 38 <add_seq_cst()+0x8>
# ->   48:   ret
# ->   4c:   nop
# ->
# -> 0000000000000050 <fence_seq_cst()>:
# ->   50:   dmb     ish
# ->   54:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c seq_cst_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_release(int)>:
# ->    0:   adrp    x1, 0 <store_release(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   stlr    w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_seq_cst()>:
# ->   10:   adrp    x0, 0 <store_release(int)>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <store_seq_cst(int)>:
# ->   20:   adrp    x1, 0 <store_release(int)>
# ->   24:   add     x1, x1, #0x0
# ->   28:   stlr    w0, [x1]
# ->   2c:   ret
# ->
# -> 0000000000000030 <add_seq_cst()>:
# ->   30:   adrp    x1, 0 <store_release(int)>
# ->   34:   mov     w0, #0x1                        // #1
# ->   38:   add     x1, x1, #0x0
# ->   3c:   ldaddal w0, w0, [x1]
# ->   40:   ret
# ->
# -> 0000000000000044 <fence_seq_cst()>:
# ->   44:   dmb     ish
# ->   48:   ret

# This build ran inside ubuntu:24.04 with g++-aarch64-linux-gnu (GCC 13.3) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.3-a -c seq_cst_codegen.cpp -o gcc13.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C gcc13.o
# -> gcc13.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_release(int)>:
# ->    0:   adrp    x1, 0 <store_release(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   stlr    w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_seq_cst()>:
# ->   10:   adrp    x0, 0 <store_release(int)>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <store_seq_cst(int)>:
# ->   20:   adrp    x1, 0 <store_release(int)>
# ->   24:   add     x1, x1, #0x0
# ->   28:   stlr    w0, [x1]
# ->   2c:   ret
# ->
# -> 0000000000000030 <add_seq_cst()>:
# ->   30:   adrp    x1, 0 <store_release(int)>
# ->   34:   mov     w0, #0x1                        // #1
# ->   38:   add     x1, x1, #0x0
# ->   3c:   ldaddal w0, w0, [x1]
# ->   40:   ret
# ->
# -> 0000000000000044 <fence_seq_cst()>:
# ->   44:   dmb     ish
# ->   48:   ret
```

</details>

<div align="center">

| Phép | x86-64 | ARM64 mặc định | ARM64 ARMv8.0 | ARM64 LSE | GCC 13, ARMv8.3 |
|:---|:---|:---|:---|:---|:---|
| Store `release` | `mov` | `STLR` | `STLR` | `STLR` | `STLR` |
| Load `seq_cst` | `mov` | `LDAR` | `LDAR` | `LDAR` | `LDAR` |
| Store `seq_cst` | `xchg` | `STLR` | `STLR` | `STLR` | `STLR` |
| `fetch_add()` với `seq_cst` | `lock xadd` | Gọi `__aarch64_ldadd4_acq_rel` | `LDAXR`, `STLXR`, `cbnz` | `LDADDAL` | `LDADDAL` |
| Fence `seq_cst` | `lock orq $0x0,(%rsp)` | `DMB ISH` | `DMB ISH` | `DMB ISH` | `DMB ISH` |

</div>

- **Trên x86, cái giá nằm ở store.** Kiểu đổi thứ tự duy nhất x86 cho phép là "ghi rồi đọc", do store buffer. Muốn chặn nó, phải có một lệnh `lock` giữa store và load phía sau. GCC đặt lệnh đó vào chính store, nên store `seq_cst` thành `xchg`, một lệnh luôn có `lock` ngầm, còn load vẫn là `mov`.
- **Trên ARM64, load và store `seq_cst` không cần thêm lệnh nào.** `LDAR` không được thực hiện trước một `STLR` viết trước nó, kể cả khi hai lệnh tới hai địa chỉ khác nhau ([Arm, Load-Acquire and Store-Release instructions](https://developer.arm.com/documentation/102336/0100/Load-Acquire-and-Store-Release-instructions)). Cặp `STLR`, `LDAR` vì vậy đã chặn kiểu "ghi rồi đọc".
- **Vì thế GCC 13 giữ `LDAR` cho load `seq_cst`.** Với load `acquire`, GCC 13 trên ARMv8.3 dùng `LDAPR`, lệnh không có bảo đảm trên (note [`acquire`](../acquire/acquire.md)). Đây là chỗ hai order khác nhau thành mã máy.

## 4. Khóa Peterson

Khóa Peterson cho hai thread chỉ dùng đọc và ghi thường. Mỗi thread bật cờ của mình, nhường lượt cho thread kia, rồi chờ khi thread kia đang bật cờ và đang có lượt:

```cpp
flag[me].store(true);
turn.store(other);
while (flag[other].load() && turn.load() == other) {
}
// critical section
flag[me].store(false);
```

Khóa chỉ đúng khi hai lần ghi `flag[me]` và `turn` hiện ra với thread kia trước khi thread này đọc `flag[other]`. Đó đúng là kiểu "ghi rồi đọc". Chương trình dưới đây chạy khóa này hai lần, một lần với store `release` và load `acquire`, một lần với `seq_cst`. Mỗi vòng, hai thread được thả ra cùng lúc để cùng tới khóa:

<details>
<summary>Code</summary>

```cpp
// Peterson's lock for two threads, written twice. Each thread stores its own
// flag and the turn, then loads the other thread's flag, and the lock is only
// correct if those stores are seen before that load. Release stores and
// acquire loads do not promise this: the store buffer lets the load go first,
// and both threads enter. seq_cst does promise it. Each round starts both
// threads at once, so they reach the lock together. Threads are pinned to
// different P-cores.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread peterson.cpp -o /tmp/peterson && /tmp/peterson

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstdio>
#include <thread>

constexpr int rounds = 1000000;

static std::atomic<bool> flag[2];
static std::atomic<int> turn{0};
static std::atomic<int> inside{0};
static std::atomic<long> overlaps{0};
static std::atomic<int> round_no{0};
static std::atomic<int> finished{0};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <std::memory_order store_order, std::memory_order load_order>
static void worker(int me, int cpu) {
    pin(cpu);
    int other = 1 - me;
    for (int i = 1; i <= rounds; ++i) {
        while (round_no.load(std::memory_order_acquire) != i) {
        }
        flag[me].store(true, store_order);
        turn.store(other, store_order);
        while (flag[other].load(load_order) && turn.load(load_order) == other) {
        }
        if (inside.fetch_add(1, std::memory_order_relaxed) != 0)
            overlaps.fetch_add(1, std::memory_order_relaxed);
        for (int k = 0; k < 64; ++k)
            asm volatile("pause");
        inside.fetch_sub(1, std::memory_order_relaxed);
        flag[me].store(false, store_order);
        finished.fetch_add(1, std::memory_order_acq_rel);
    }
}

template <std::memory_order store_order, std::memory_order load_order>
static void run(const char* name) {
    overlaps = 0;
    round_no = 0;
    std::thread a(worker<store_order, load_order>, 0, 1);
    std::thread b(worker<store_order, load_order>, 1, 3);
    pin(5);
    for (int i = 1; i <= rounds; ++i) {
        finished.store(0, std::memory_order_relaxed);
        round_no.store(i, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != 2) {
        }
    }
    a.join();
    b.join();
    std::printf("%-32s both threads inside together in %6ld of %d rounds\n", name, overlaps.load(), rounds);
}

int main() {
    run<std::memory_order_release, std::memory_order_acquire>("release stores, acquire loads:");
    run<std::memory_order_seq_cst, std::memory_order_seq_cst>("seq_cst stores and loads:");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread peterson.cpp -o /tmp/peterson && /tmp/peterson
# -> release stores, acquire loads:   both threads inside together in  19513 of 1000000 rounds
# -> seq_cst stores and loads:        both threads inside together in      0 of 1000000 rounds
```

</details>

Qua bốn lần chạy, bản `release` và `acquire` để hai thread cùng ở trong critical section từ 831 tới 166213 vòng, tùy lần chạy. Bản `seq_cst` luôn là 0. Với `release` và `acquire`, lần ghi `flag[me]` còn nằm trong store buffer khi thread đọc `flag[other]` từ cache. Hai thread cùng đọc ra `false`, và cùng vào. Store `seq_cst` là `xchg`, nên lần ghi xuống cache trước khi lần đọc chạy.

## 5. Giá của seq_cst

Chương trình dưới đây đo một thread ghi 100 triệu lần vào một biến atomic theo bốn cách: store `release`, store `seq_cst`, store `relaxed` kèm fence `seq_cst`, và store `relaxed` kèm `mfence`:

<details>
<summary>Code</summary>

```cpp
// What seq_cst costs one thread on x86: a loop of release stores (mov), of
// seq_cst stores (xchg), of relaxed stores each followed by a seq_cst fence
// (lock orq), and of relaxed stores each followed by mfence. The thread is
// pinned to one P-core.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread seq_cst_cost.cpp -o /tmp/seq_cst_cost && /tmp/seq_cst_cost

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>

constexpr long rounds = 100000000;

static std::atomic<long> x;

template <typename F>
static void run(const char* name, F store) {
    auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < rounds; ++i)
        store(i);
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-36s %5.2f ns per store\n", name, ns / rounds);
}

int main() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    run("release store (mov):", [](long v) { x.store(v, std::memory_order_release); });
    run("seq_cst store (xchg):", [](long v) { x.store(v, std::memory_order_seq_cst); });
    run("relaxed store + seq_cst fence:", [](long v) {
        x.store(v, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
    });
    run("relaxed store + mfence:", [](long v) {
        x.store(v, std::memory_order_relaxed);
        asm volatile("mfence" : : : "memory");
    });
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread seq_cst_cost.cpp -o /tmp/seq_cst_cost && /tmp/seq_cst_cost
# -> release store (mov):                  0.16 ns per store
# -> seq_cst store (xchg):                 3.57 ns per store
# -> relaxed store + seq_cst fence:        5.35 ns per store
# -> relaxed store + mfence:               9.48 ns per store
```

</details>

Qua bốn lần chạy:

- **Store `release` tốn 0.15 tới 0.18 ns.** Đó là một `mov` vào store buffer, CPU không phải chờ gì.
- **Store `seq_cst` tốn 3.57 tới 3.78 ns, gấp hơn 20 lần.** `xchg` là lệnh `lock`, nên nó phải chờ store buffer xả hết rồi mới chạy (mục 3.3 của [atomic.md](../../../atomic/atomic.md)).
- **Store `relaxed` kèm fence `seq_cst` tốn 5.35 tới 5.67 ns.** GCC dịch fence thành `lock orq $0x0,(%rsp)`, một lệnh `lock` nữa sau lệnh `mov`.
- **`mfence` tốn 9.41 tới 9.73 ns, chậm hơn lệnh `lock` gần gấp đôi.** Đó là lý do GCC dùng lệnh `lock` trên stack cho fence `seq_cst`, và Linux cũng làm vậy cho `smp_mb()` trên x86 ([`barrier.h`, dòng 57](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/barrier.h#L57)).

Load `seq_cst` trên x86 không tốn thêm gì, vì nó vẫn là `mov`. Một store `seq_cst` mỗi vài micro giây thì không đáng kể. Trong vòng lặp nóng, nó đáng cân nhắc.

## 6. Ứng dụng trong Linux

MDD và DTK không có thuật toán nào cần thứ tự chung. Mọi chỗ để mặc định `seq_cst` ở đó đều chạy đúng với order yếu hơn. Ca dưới đây lấy từ kernel Linux, nơi đúng mẫu "ghi rồi đọc" xuất hiện ở mỗi lần một thread đi ngủ.

**Bài toán.** Một thread muốn ngủ tới khi một điều kiện thành đúng. Nó ghi trạng thái của mình thành "đang ngủ", kiểm điều kiện, rồi mới gọi `schedule()`. Bên đánh thức ghi điều kiện, rồi kiểm trạng thái của thread kia để quyết định có đánh thức không. Mỗi bên ghi một biến rồi đọc biến của bên kia, đúng như phép thử store buffer. Nếu cả hai lần đọc cùng thấy giá trị cũ, thread ngủ mãi dù điều kiện đã đúng:

<p align="center">
  <img src="images/lost_wakeup.svg" alt="Thread ngủ ghi state vào store buffer rồi đọc CONDITION cũ; thread đánh thức ghi CONDITION vào store buffer rồi đọc state cũ; kết quả là thread ngủ mãi">
</p>

**Cách làm.** Cả hai bên đều có full barrier giữa lần ghi và lần đọc ([`sched.h`, dòng 184-219](https://elixir.bootlin.com/linux/v6.8/source/include/linux/sched.h#L184)):

- **Bên ngủ** gọi `set_current_state()`, macro ghi trạng thái bằng `smp_store_mb()` ([dòng 227-231](https://elixir.bootlin.com/linux/v6.8/source/include/linux/sched.h#L227)). Trên x86, `smp_store_mb()` là `xchg` ([`barrier.h`, dòng 61](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/barrier.h#L61)), đúng lệnh GCC dùng cho store `seq_cst`.
- **Bên đánh thức** ghi điều kiện rồi gọi `wake_up_state()`. Comment ghi rõ `try_to_wake_up()` chạy một full barrier trước khi đọc trạng thái của thread kia.
- **Khi không cần barrier.** Nếu điều kiện được kiểm và được đổi dưới cùng một khóa, khóa đó đã tạo thứ tự, và kernel dùng `__set_current_state()`, bản chỉ là một `WRITE_ONCE()` thường (dòng 198-200).

Viết lại mẫu này bằng C++ thì cả bốn phép phải là `seq_cst`: store trạng thái, load điều kiện, store điều kiện, load trạng thái. Cách khác là đặt một fence `seq_cst` giữa lần ghi và lần đọc ở mỗi bên. `std::atomic::wait()` và `notify_one()` của C++20 lo phần này giúp người dùng.

## 7. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Mỗi thread ghi biến của mình rồi đọc biến của thread khác | `seq_cst` cho mọi phép tham gia, hay fence `seq_cst` ở mỗi bên |
| Chưa chắc order nào đủ | Để mặc định `seq_cst` |
| Công bố dữ liệu qua một cờ hay con trỏ | Không cần. Dùng [`release`](../release/release.md) và [`acquire`](../acquire/acquire.md) |
| Bộ đếm hay cờ không chở dữ liệu | Không cần. Dùng [`relaxed`](../relaxed/relaxed.md) |
| Store trong vòng lặp nóng trên x86 | Chỉ khi thật sự cần thứ tự chung, vì mỗi store là một `xchg` |

</div>

## 8. Sai lầm thường gặp

- **Trộn `seq_cst` với `release`, `acquire` trong một thuật toán cần thứ tự chung.** Phép không phải `seq_cst` không nằm trên S, và kẽ hở mở lại ở đó (mục 2).
- **Nghĩ `seq_cst` làm cả chương trình chạy tuần tự.** Chỉ các phép `seq_cst` nằm trên thứ tự chung. Biến thường vẫn cần happens-before như mọi chỗ khác.
- **Dùng `release` và `acquire` cho khóa kiểu Peterson hay cơ chế ngủ, đánh thức.** Hai thread có thể cùng vào critical section, hay một thread ngủ mãi (mục 4, mục 6).
- **Tự viết `mfence` thay cho fence `seq_cst`.** Trên máy đo, `mfence` chậm hơn lệnh `lock` mà GCC sinh ra gần gấp đôi (mục 5).

## 9. Tóm tắt nhanh (cheat sheet)

- **Bảo đảm**: `acquire` cho load, `release` cho store, `acq_rel` cho phép đọc rồi ghi, cộng một thứ tự chung cho mọi phép `seq_cst`.
- **Chặn thêm**: kiểu "ghi rồi đọc" tới hai biến khác nhau.
- **x86**: load `mov`, store `xchg`, fence `lock orq`. Store `seq_cst` tốn khoảng 3.6 ns, gấp hơn 20 lần store `release`.
- **ARM64**: `LDAR` và `STLR`, cùng lệnh với `acquire` và `release` của GCC 11. Fence là `DMB ISH`.
- **Dùng cho**: Dekker, Peterson, ngủ và đánh thức thread, và mọi chỗ chưa chắc.
- **Mẫu dùng thật**: `set_current_state()` và `try_to_wake_up()` của Linux.

## 10. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (sequentially-consistent ordering, thứ tự chung S), [`std::atomic_thread_fence`](https://en.cppreference.com/w/cpp/atomic/atomic_thread_fence).
- Arm: [Load-Acquire and Store-Release instructions](https://developer.arm.com/documentation/102336/0100/Load-Acquire-and-Store-Release-instructions).
- Intel: [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html), tập 3A, phần Memory Ordering in P6 and More Recent Processor Families.
- Linux `v6.8`: [`include/linux/sched.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/sched.h#L184) (`set_current_state()`), [`arch/x86/include/asm/barrier.h`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/barrier.h#L57) (`smp_mb()`, `smp_store_mb()`).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html).
