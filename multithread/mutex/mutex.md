# Mutex (mutual exclusion)

> Note này đọc sau [thread.md](../thread/thread.md), mục 15-16 của [posix_thread.md](../thread/posix_thread/posix_thread.md), [atomic.md](../atomic/atomic.md) và [memory-order.md](../memory-order/memory-order.md). Ở đây là mutex dựng trên các thứ đó: nó bảo đảm gì, bên dưới chạy ra sao, dùng sai thì hỏng thế nào. Điều đáng ngạc nhiên nhất: một mutex tự dựng từ `std::atomic<int>` và syscall futex, nếu chỉ có hai trạng thái, gọi vào kernel 2 triệu lần cho 2 triệu cặp lock và unlock dù không ai tranh chấp. Thêm một trạng thái thứ ba là số lần đó còn 0 (mục 3.2).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35` (bản `2.35-0ubuntu3.15`), GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H với 22 CPU. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng, hoặc dùng chung bản chép của atomic.md và memory-order.md. Mutex thường, loại `std::mutex` dùng trên Linux, là chủ đề của chính note này. Mỗi loại khác có note riêng trong [`types/`](types/) (mục 7).

## 1. Ý chính cần nắm

**Mutex** (mutual exclusion) là khóa mà tại mỗi thời điểm chỉ một thread giữ được. Thread khác muốn lấy thì phải chờ. Trên Linux, mutex thường là một biến atomic 4 byte, cộng với một hàng chờ mà kernel giữ cho địa chỉ của biến đó (futex).

> Mutex không bảo vệ dữ liệu. Nó bảo vệ đoạn code nằm giữa `lock` và `unlock`. Dữ liệu chỉ an toàn khi mọi chỗ đụng vào nó đều đi qua cùng một mutex.

Ba điều quan trọng nhất:

- **Là gì**: một khóa có chủ. Lock là một lệnh compare-and-swap với `acquire` trên futex word, unlock là một lệnh exchange với `release`. Chỉ khi phải chờ, hay phải đánh thức thread đang chờ, mutex mới gọi vào kernel (mục 3).
- **Để làm gì**: biến đoạn code đụng vào dữ liệu chung (critical section) thành chỗ mỗi lúc chỉ một thread chạy, và bảo đảm thread sau thấy những gì thread trước đã ghi (mục 2). Đó là cách sửa data race ở mục 6.1 của thread.md.
- **Vì sao phải hiểu kỹ**: dùng sai không ra kết quả sai ngay, mà treo cả chương trình (deadlock, mục 5), hoặc làm nhiều thread chạy chậm như một thread (tranh chấp, mục 6). Mutex cũng không giữ thứ tự: thread đến trước chưa chắc được vào trước (mục 3.6).

## 2. Bảo đảm của mutex

Mutex đưa ra hai lời hứa, kèm một luật mà người dùng phải giữ:

<div align="center">

| Điều | Nghĩa là | Không có nghĩa là |
|:---|:---|:---|
| Loại trừ lẫn nhau (mutual exclusion) | Mỗi lúc chỉ một thread giữ khóa | Dữ liệu tự an toàn: chỗ nào quên lock vẫn là data race |
| Nhìn thấy thứ đã ghi | `unlock` đồng bộ hóa với (synchronizes-with) lần `lock` kế tiếp | Thấy được lần ghi mà thread khác làm ngoài khóa |
| Có chủ, là luật cho người dùng | Thread nào lock thì thread đó unlock | Công bằng, hay giữ thứ tự đến |

</div>

- **Loại trừ lẫn nhau đến từ một phép đọc, sửa, ghi nguyên tử.** Lock đổi futex word từ 0 thành 1 bằng compare-and-swap. Hai thread cùng thử thì chỉ một lần CAS thấy 0 (mục 2 của [cas.md](../atomic/cas/cas.md)). Thread kia thấy 1 và phải chờ.
- **Nhìn thấy thứ đã ghi đến từ memory order.** CAS của lock dùng `acquire`, exchange của unlock dùng `release`. Store `release` synchronizes-with load `acquire` đọc được giá trị của nó (mục 3.2 của [memory-order.md](../memory-order/memory-order.md)). Vì vậy thread sau, khi lock xong, thấy mọi thứ thread trước đã ghi trước lúc unlock. Thiếu điều này, compiler vẫn được giữ biến trong thanh ghi (mục 2.2 của [atomic.md](../atomic/atomic.md)), và cả compiler lẫn CPU đều được đổi thứ tự đọc ghi (mục 2 của memory-order.md).
- **Có chủ, nhưng mutex thường không kiểm tra.** Unlock không kiểm tra thread gọi nó có phải chủ không ([`pthread_mutex_unlock.c`, dòng 57-72](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L72)), nên thread khác unlock vẫn nhận `0`, và mutex thật sự được unlock. Mutex cũng không có hàng chờ FIFO: thread vừa unlock lấy lại khóa được trước thread đang chờ (mục 3.6).

Unlock một mutex mà thread khác đang giữ, lock lại mutex mình đang giữ, unlock khi chưa lock: với `std::mutex`, cả ba đều là undefined behavior. Mỗi loại mutex xử lý ba trường hợp này khác nhau (mục 7).

## 3. Cài đặt trên Linux bằng futex

`std::mutex` của libstdc++ là một `pthread_mutex_t` 40 byte ([`bits/std_mutex.h`, dòng 56-63](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L56-L63), [`pthreadtypes-arch.h`, dòng 23-25](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/pthreadtypes-arch.h#L23-L25)). Phần quyết định khóa hay không chỉ là 4 byte đầu, gọi là futex word. Các field còn lại, như TID của chủ, là sổ sách.

### 3.1. Futex word và ba trạng thái

Futex (fast userspace mutex) là một syscall với hai thao tác chính ([`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html)):

- **`FUTEX_WAIT(addr, val)`**: nếu `*addr` vẫn bằng `val` thì cho thread ngủ trên `addr`. Kernel đọc, so và cho ngủ trong một bước nguyên tử với các thao tác futex khác trên cùng địa chỉ. Giá trị đã khác thì syscall trả `EAGAIN` ngay.
- **`FUTEX_WAKE(addr, n)`**: đánh thức tối đa `n` thread đang ngủ trên `addr`.

Kernel không biết giá trị trong futex word nghĩa là gì. Ý nghĩa do user space đặt. glibc dùng ba giá trị ([`lowlevellock.h`, dòng 26-40](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L26-L40)):

<div align="center">

| Giá trị | Nghĩa |
|---:|:---|
| 0 | Tự do |
| 1 | Đang bị giữ, không thread nào chờ |
| 2 | Đang bị giữ, có thể có thread đang ngủ chờ |

</div>

Hình dưới đây là mọi lần đổi giá trị. Chỉ các mũi tên đỏ có syscall:

<p align="center">
  <img src="images/futex_states.svg" alt="Ba trạng thái của futex word: lock đổi 0 thành 1 bằng CAS, lock gặp khóa đang giữ thì đổi thành 2 rồi futex_wait, unlock đổi về 0 và chỉ gọi futex_wake khi giá trị cũ là 2">
</p>

Trạng thái 2 có để unlock biết có ai đang ngủ hay không. Unlock đổi futex word về 0 và nhận lại giá trị cũ. Giá trị cũ là 1 thì không ai chờ, unlock xong mà không vào kernel. Giá trị cũ là 2 thì mới gọi `futex_wake`.

### 3.2. Tự dựng mutex từ atomic

Chương trình dưới đây dựng hai mutex từ một `std::atomic<int>` và syscall futex, theo bài *Futexes Are Tricky* của Drepper. Bản hai trạng thái chỉ có 0 và 1, nên unlock không biết có ai ngủ và phải gọi `futex_wake` mỗi lần. Bản ba trạng thái làm đúng như hình ở mục 3.1. Chương trình tự đếm số lần nó gọi futex, và đếm số lần thread thật sự ngủ, tức số context switch tự nguyện. `std::mutex` chạy cùng vòng lặp để so:

<details>
<summary>Code</summary>

```cpp
// A mutex built from one std::atomic<int> and the futex system call, two
// ways (Drepper, "Futexes Are Tricky"). The two-state version keeps 0 for free
// and 1 for locked. Its unlock cannot tell whether a thread sleeps, so it calls
// futex_wake every time. The three-state version, the protocol glibc uses,
// also has 2 for "locked, a thread may sleep", and its unlock calls futex_wake
// only when it sees 2. Each version runs 2 million lock + add + unlock on one
// thread, then split across four threads on four P-cores. The program counts
// its own futex calls, and counts how often a thread really went to sleep
// (voluntary context switches). std::mutex runs the same loop; its futex calls
// happen inside glibc, so only its sleeps are counted.
// With arguments, it runs one version: futex_mutex three-state 4, futex_mutex std 1
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_mutex.cpp -o /tmp/futex_mutex && /tmp/futex_mutex

#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

constexpr long total = 2000000;
constexpr int cpus[] = {1, 3, 6, 8};

static std::atomic<long> futex_calls{0};

static void futex_wait(std::atomic<int>& word, int expected) {
    futex_calls.fetch_add(1, std::memory_order_relaxed);
    syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);
}

static void futex_wake(std::atomic<int>& word) {
    futex_calls.fetch_add(1, std::memory_order_relaxed);
    syscall(SYS_futex, &word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

class two_state_mutex {
public:
    void lock() {
        while (word_.exchange(1, std::memory_order_acquire) != 0)
            futex_wait(word_, 1);
    }
    void unlock() {
        word_.store(0, std::memory_order_release);
        futex_wake(word_);
    }

private:
    std::atomic<int> word_{0};
};

class three_state_mutex {
public:
    void lock() {
        int c = 0;
        if (word_.compare_exchange_strong(c, 1, std::memory_order_acquire))
            return;
        if (c != 2)
            c = word_.exchange(2, std::memory_order_acquire);
        while (c != 0) {
            futex_wait(word_, 2);
            c = word_.exchange(2, std::memory_order_acquire);
        }
    }
    void unlock() {
        if (word_.exchange(0, std::memory_order_release) == 2)
            futex_wake(word_);
    }

private:
    std::atomic<int> word_{0};
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static long sleeps() {
    rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_nvcsw;
}

template <typename Mutex>
static void run(const char* name, int threads) {
    Mutex m;
    long counter = 0;
    futex_calls = 0;
    std::vector<std::thread> pool;
    long sleeps_before = sleeps();
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&, i] {
            pin(cpus[i]);
            for (long k = 0; k < total / threads; ++k) {
                std::lock_guard<Mutex> lock(m);
                ++counter;
            }
        });
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-12s %d thread%s: %5.1f ns per lock+unlock, sleeps %6ld", name, threads, threads == 1 ? " " : "s",
                ns / total, sleeps() - sleeps_before);
    if constexpr (std::is_same_v<Mutex, std::mutex>)
        std::printf("\n");
    else
        std::printf(", futex calls %7ld\n", futex_calls.load());
}

static void run_one(const char* name, int threads) {
    if (std::strcmp(name, "two-state") == 0)
        run<two_state_mutex>(name, threads);
    else if (std::strcmp(name, "three-state") == 0)
        run<three_state_mutex>(name, threads);
    else
        run<std::mutex>("std::mutex", threads);
}

int main(int argc, char** argv) {
    if (argc == 3) {
        run_one(argv[1], std::atoi(argv[2]));
        return 0;
    }
    for (int threads : {1, 4})
        for (const char* name : {"two-state", "three-state", "std::mutex"})
            run_one(name, threads);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_mutex.cpp -o /tmp/futex_mutex && /tmp/futex_mutex
# -> two-state    1 thread :  95.5 ns per lock+unlock, sleeps      1, futex calls 2000000
# -> three-state  1 thread :   9.6 ns per lock+unlock, sleeps      1, futex calls       0
# -> std::mutex   1 thread :  11.1 ns per lock+unlock, sleeps      1
# -> two-state    4 threads:  63.0 ns per lock+unlock, sleeps   2306, futex calls 2157871
# -> three-state  4 threads:  43.0 ns per lock+unlock, sleeps  16547, futex calls  634934
# -> std::mutex   4 threads:  80.3 ns per lock+unlock, sleeps  88997
strace -f -c -e trace=futex /tmp/futex_mutex std 1 2>&1 | grep -E "lock|calls|futex$"
# -> std::mutex   1 thread :  12.2 ns per lock+unlock, sleeps     44
# -> % time     seconds  usecs/call     calls    errors syscall
# ->   0,00    0,000000           0         1           futex
/tmp/futex_mutex three-state 4
# -> three-state  4 threads:  48.1 ns per lock+unlock, sleeps  17243, futex calls  645004
strace -f -c -e trace=futex /tmp/futex_mutex three-state 4 2>&1 | grep -E "lock|calls|futex$"
# -> three-state  4 threads:  24.5 ns per lock+unlock, sleeps  10934, futex calls    5405
# -> % time     seconds  usecs/call     calls    errors syscall
# -> 100,00    0,018790           3      5406      1893 futex
```

</details>

Qua bốn lần chạy, với 2 triệu cặp lock và unlock:

<div align="center">

| Mutex | 1 thread | Lời gọi futex | 4 thread | Lời gọi futex | Lần ngủ, 4 thread |
|:---|---:|---:|---:|---:|---:|
| Hai trạng thái | 91.3-95.5 ns | 2 000 000 | 46.7-75.7 ns | 2.04-2.19 triệu | 2.3-3.4 nghìn |
| Ba trạng thái | 9.5-9.8 ns | 0 | 43.0-44.5 ns | 0.62-0.64 triệu | 15.9-19.9 nghìn |
| `std::mutex` | 11.1-11.9 ns | | 76.4-89.0 ns | | 86.9-93.2 nghìn |

</div>

- **Trạng thái thứ ba bỏ được syscall ở mỗi unlock.** Một thread chạy một mình, bản hai trạng thái vẫn gọi `futex_wake` 2 triệu lần, nên mỗi cặp tốn 91-96 ns. Bản ba trạng thái không gọi lần nào và chỉ tốn 9.5-9.8 ns, ngang `std::mutex`.
- **Có tranh chấp thì cả ba đều vào kernel.** Bốn thread trên bốn P-core làm bản ba trạng thái gọi futex 0.62-0.64 triệu lần, nhưng thread chỉ thật sự ngủ 16-20 nghìn lần. Phần còn lại là `futex_wake`, và `futex_wait` trả `EAGAIN` vì futex word đã đổi trước khi thread kịp ngủ. `std::mutex` cũng ngủ, 87-93 nghìn lần.
- **strace đếm sai khi có tranh chấp.** Chạy dưới strace, cùng bản ba trạng thái chỉ còn 4.1-7.1 nghìn lời gọi futex, và còn chạy nhanh hơn, 19-25 ns so với 43-48 ns. Bộ đếm trong chương trình và số của strace vẫn khớp nhau, tức strace không đếm sót. Chính chương trình đã chạy khác, vì strace dừng thread ở mỗi syscall nên cuộc tranh khóa đổi hẳn. strace chỉ đáng tin khi không có tranh chấp, như dòng `std::mutex` một thread: đúng 1 lời gọi futex, của `join`.

### 3.3. Lock và unlock trong glibc 2.35

glibc làm đúng giao thức trên:

- **Lock**: `__lll_lock` chạy một CAS với `acquire`, đổi 0 thành 1. Thành công là xong ([`lowlevellock.h`, dòng 94-106](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L94-L106)). Hỏng thì vào `__lll_lock_wait`: đổi futex word thành 2 bằng exchange, rồi `futex_wait` chừng nào giá trị vẫn là 2 ([`lowlevellock.c`, dòng 39-51](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L39-L51)).
- **Unlock**: `__lll_unlock` chạy exchange với `release`, đổi về 0. Giá trị cũ lớn hơn 1 thì gọi `futex_wake` cho một thread ([`lowlevellock.h`, dòng 145-158](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L145-L158)).
- **Process chỉ có một thread**: không thread nào khác thấy futex word, nên lock và unlock ghi thường, không cần lệnh atomic ([`pthread_mutex_lock.c`, dòng 34-49](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L34-L49), [`pthread_mutex_unlock.c`, dòng 33-44](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L33-L44)). Mutex dùng chung giữa các process thì không được đi đường này. Mutex đang bị giữ cũng vậy, vì *"POSIX requires that pthread_mutex_lock deadlocks for normal mutexes"*: lock lại vẫn phải treo.

Mã máy của `pthread_mutex_lock` và `pthread_mutex_unlock` trong libc của máy đo cho thấy đúng các lệnh đó:

<details>
<summary>Output</summary>

```bash
objdump -d --no-show-raw-insn --start-address=0x97eed --stop-address=0x97f3e /lib/x86_64-linux-gnu/libc.so.6 | tail -n +7
# -> 0000000000097eed <__pthread_mutex_lock@GLIBC_2.2.5+0x3d>:
# ->    97eed:       mov    %fs:0x18,%eax
# ->    97ef5:       test   %eax,%eax
# ->    97ef7:       je     97f30 <__pthread_mutex_lock@GLIBC_2.2.5+0x80>
# ->    97ef9:       xor    %eax,%eax
# ->    97efb:       mov    $0x1,%edx
# ->    97f00:       lock cmpxchg %edx,(%rdi)
# ->    97f04:       jne    97fb8 <__pthread_mutex_lock@GLIBC_2.2.5+0x108>
# ->    97f0a:       mov    0x8(%rdi),%ecx
# ->    97f0d:       test   %ecx,%ecx
# ->    97f0f:       jne    98071 <__pthread_mutex_lock@GLIBC_2.2.5+0x1c1>
# ->    97f15:       mov    %fs:0x2d0,%eax
# ->    97f1d:       mov    %eax,0x8(%rdi)
# ->    97f20:       addl   $0x1,0xc(%rdi)
# ->    97f24:       nop
# ->    97f25:       xor    %eax,%eax
# ->    97f27:       add    $0x10,%rsp
# ->    97f2b:       pop    %rbx
# ->    97f2c:       ret
# ->    97f2d:       nopl   (%rax)
# ->    97f30:       mov    (%rdi),%r8d
# ->    97f33:       test   %r8d,%r8d
# ->    97f36:       jne    97ef9 <__pthread_mutex_lock@GLIBC_2.2.5+0x49>
# ->    97f38:       movl   $0x1,(%rdi)
objdump -d --no-show-raw-insn --start-address=0x99a4c --stop-address=0x99a8a /lib/x86_64-linux-gnu/libc.so.6 | tail -n +7
# -> 0000000000099a4c <__pthread_mutex_unlock@GLIBC_2.2.5+0x1c>:
# ->    99a4c:       subl   $0x1,0xc(%rdi)
# ->    99a50:       movl   $0x0,0x8(%rdi)
# ->    99a57:       mov    0x10(%rdi),%esi
# ->    99a5a:       and    $0x80,%esi
# ->    99a60:       je     99a78 <__pthread_mutex_unlock@GLIBC_2.2.5+0x48>
# ->    99a62:       xor    %edx,%edx
# ->    99a64:       xchg   %edx,(%rdi)
# ->    99a66:       cmp    $0x1,%edx
# ->    99a69:       jg     99ac0 <__pthread_mutex_unlock@GLIBC_2.2.5+0x90>
# ->    99a6b:       nop
# ->    99a6c:       add    $0x18,%rsp
# ->    99a70:       ret
# ->    99a71:       nopl   0x0(%rax)
# ->    99a78:       mov    %fs:0x18,%edx
# ->    99a80:       test   %edx,%edx
# ->    99a82:       jne    99a62 <__pthread_mutex_unlock@GLIBC_2.2.5+0x32>
# ->    99a84:       movl   $0x0,(%rdi)
```

</details>

<div align="center">

| Địa chỉ | Lệnh | Ý nghĩa |
|:---|:---|:---|
| `97eed`-`97ef7` | `mov %fs:0x18`, `test`, `je` | Đọc cờ "process có nhiều thread". Chưa có thread thứ hai thì rẽ sang `97f30` |
| `97ef9`-`97f00` | `lock cmpxchg %edx,(%rdi)` | CAS futex word từ 0 thành 1 (mục 2 của cas.md) |
| `97f04` | `jne 97fb8` | CAS hỏng: sang đường chờ trong `__lll_lock_wait` |
| `97f15`-`97f20` | `mov %fs:0x2d0`, `addl $0x1,0xc(%rdi)` | Sổ sách: `__owner` là TID của thread, `__nusers` tăng 1 |
| `97f38` | `movl $0x1,(%rdi)` | Bản một thread: ghi thường số 1 |
| `99a4c`-`99a50` | `subl`, `movl $0x0,0x8(%rdi)` | `__nusers` giảm 1, `__owner` về 0 |
| `99a62`-`99a69` | `xchg %edx,(%rdi)`, `cmp $0x1`, `jg` | Exchange về 0. Giá trị cũ lớn hơn 1 thì sang đánh thức |
| `99a84` | `movl $0x0,(%rdi)` | Bản một thread: ghi thường số 0 |

</div>

Mỗi cặp lock và unlock vì vậy là hai lệnh có `lock`: `lock cmpxchg` và `xchg`, vì `xchg` với bộ nhớ luôn ngầm có `lock`. Trên x86, hai lệnh đó còn là full barrier (mục 3.3 của atomic.md). Ngoài hai lệnh đó, `std::mutex` còn kiểm type và ghi sổ sách ở mỗi lần lock và unlock, phần việc mà bản tự dựng ở mục 3.2 không có.

### 3.4. Giá khi không tranh chấp

Một cặp lock và unlock không ai tranh chấp tốn khoảng 11 ns trên P-core. Để biết 11 ns đó đi đâu, chương trình dưới đây dựng lại đường nhanh của glibc từng lệnh một, trên một thread ghim vào CPU 1. Mỗi hàng chạy 10 triệu cặp lock và unlock, giữa hai bên không làm gì:

<details>
<summary>Code</summary>

```cpp
// Where the time of an uncontended lock + unlock goes. One thread on CPU 1 runs
// 10 million lock + unlock pairs with nothing in between, five times, and
// prints the median time per pair. The first rows build the fast path from its
// locked instructions: none, one (CAS to lock, a plain store to unlock, as a
// spinlock does), and two (CAS to lock, xchg to unlock, as glibc does). Then
// glibc itself: pthread_mutex_lock and pthread_mutex_unlock, and std::mutex.
// The last row is std::mutex measured first, before the process had a second
// thread, when glibc stores plain values instead.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_parts.cpp -o /tmp/lock_parts && /tmp/lock_parts

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

constexpr long pairs = 10000000;

static std::atomic<int> word{0};
static pthread_mutex_t pthread_lock = PTHREAD_MUTEX_INITIALIZER;
static std::mutex std_lock;

template <typename Body>
static double median_ns(Body body) {
    std::vector<double> runs;
    for (int r = 0; r < 5; ++r) {
        auto t0 = std::chrono::steady_clock::now();
        for (long i = 0; i < pairs; ++i) {
            body();
            asm volatile("" ::: "memory");
        }
        runs.push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / pairs);
    }
    std::sort(runs.begin(), runs.end());
    return runs[2];
}

static void nothing() {}

static void cas_then_store() {
    int expected = 0;
    word.compare_exchange_strong(expected, 1, std::memory_order_acquire);
    word.store(0, std::memory_order_release);
}

static void cas_then_xchg() {
    int expected = 0;
    word.compare_exchange_strong(expected, 1, std::memory_order_acquire);
    word.exchange(0, std::memory_order_release);
}

static void pthread_pair() {
    pthread_mutex_lock(&pthread_lock);
    pthread_mutex_unlock(&pthread_lock);
}

static void std_pair() {
    std::lock_guard<std::mutex> guard(std_lock);
}

static void row(const char* name, double ns) {
    std::printf("%-44s %5.1f ns\n", name, ns);
}

int main() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);

    double single = median_ns(std_pair);
    std::thread([] {}).join();

    row("no locked instruction (loop and call):", median_ns(nothing));
    row("one: lock cmpxchg, then a plain mov:", median_ns(cas_then_store));
    row("two: lock cmpxchg, then xchg:", median_ns(cas_then_xchg));
    row("pthread_mutex_lock + pthread_mutex_unlock:", median_ns(pthread_pair));
    row("std::mutex lock + unlock:", median_ns(std_pair));
    row("std::mutex, before a second thread:", single);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_parts.cpp -o /tmp/lock_parts && /tmp/lock_parts
# -> no locked instruction (loop and call):         0.9 ns
# -> one: lock cmpxchg, then a plain mov:           5.3 ns
# -> two: lock cmpxchg, then xchg:                 10.4 ns
# -> pthread_mutex_lock + pthread_mutex_unlock:    10.4 ns
# -> std::mutex lock + unlock:                     10.5 ns
# -> std::mutex, before a second thread:            4.4 ns
```

</details>

Qua bốn lần chạy:

<div align="center">

| Vòng lặp | Lệnh có `lock` | Mỗi cặp |
|:---|---:|---:|
| Chỉ vòng lặp và lời gọi hàm | 0 | 0.9 ns |
| `lock cmpxchg`, rồi một lệnh `mov` thường | 1 | 5.2-5.3 ns |
| `lock cmpxchg`, rồi `xchg` | 2 | 9.1-10.4 ns |
| `pthread_mutex_lock` và `pthread_mutex_unlock` | 2 | 10.4-10.7 ns |
| `std::mutex` | 2 | 10.5 ns |
| `std::mutex`, khi process chưa có thread thứ hai | 0 | 4.4-4.5 ns |

</div>

- **Mỗi lệnh có `lock` tốn khoảng 4-5 ns, dù không ai tranh.** Cache line chứa futex word nằm sẵn trong L1 của core, ở trạng thái M, nên không phải hỏi core nào (mục 5.1 của [mesi.md](../../memory/cache/coherence/mesi/mesi.md)). Thời gian đó là của chính tiền tố `lock`: lệnh phải chờ store buffer xả hết, rồi giữ cache line từ lúc đọc tới lúc ghi (mục 3.3 của atomic.md).
- **Hai lệnh có `lock` gần như là toàn bộ giá.** Chỉ hai lệnh đó đã tốn 9.1-10.4 ns, còn cả đường của glibc tốn 10.4-10.7 ns. Phần còn lại của glibc gồm lời gọi qua PLT, kiểm type, kiểm cờ nhiều thread, ghi `__owner` và `__nusers` (mục 3.3). Đứng một mình, phần đó tốn khoảng 3.5 ns, như hàng cuối của bảng. Đặt cạnh hai lệnh có `lock` thì nó gần như không làm chậm thêm.
- **Process một thread không trả giá đó.** Khi chưa có thread thứ hai, glibc ghi thường số 1 và số 0, nên cùng `std::mutex` chỉ tốn 4.4-4.5 ns. Khoảng 6 ns chênh lệch là giá của hai lệnh có `lock`, thứ chỉ cần khi có thread khác cùng thấy futex word. Lối tắt không bật lại khi thread thứ hai đã kết thúc: hàng `std::mutex` 10.5 ns được đo trên chính main thread, sau khi một thread rỗng đã được tạo rồi join. Benchmark mutex trong process chưa tạo thread nào vì vậy cho số chưa bằng một nửa số thật.
- **Spinlock chỉ cần một lệnh có `lock`.** Unlock của spinlock là một lệnh ghi thường, vì nó không phải biết có thread nào đang ngủ ([spinlock.md](types/spinlock/spinlock.md)). Đó là hàng thứ hai của bảng, 5.2-5.3 ns. Mutex phải unlock bằng exchange để đọc được giá trị cũ, nên trả thêm một lệnh có `lock`. Đó là giá của việc cho thread chờ được ngủ (mục 3.1).

### 3.5. Giá khi có tranh chấp

Khi nhiều thread cùng cần khóa, giá đổi hẳn. Chương trình dưới đây đo 10 triệu cặp lock, tăng biến, unlock, chia đều cho 1, 2, 4, 8 rồi 22 thread. Thread không bị ghim, scheduler đặt chúng ở đâu tùy ý, như với chương trình thật:

<details>
<summary>Code</summary>

```cpp
// Wall-clock cost of one lock + increment + unlock on a std::mutex: 10 million
// of them, split across 1, 2, 4, 8 and 22 threads that the scheduler places
// anywhere on the 22 CPUs, as it does for a real program.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_cost.cpp -o /tmp/lock_cost && /tmp/lock_cost

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

constexpr long total = 10000000;

static double ns_per_op(int threads) {
    std::mutex m;
    long counter = 0;
    std::vector<std::thread> pool;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&] {
            for (long k = 0; k < total / threads; ++k) {
                std::lock_guard<std::mutex> lock(m);
                ++counter;
            }
        });
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    return ns / static_cast<double>(counter);
}

int main() {
    for (int threads : {1, 2, 4, 8, 22})
        std::printf("threads = %2d: %6.1f ns per lock+unlock\n", threads, ns_per_op(threads));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_cost.cpp -o /tmp/lock_cost && /tmp/lock_cost
# -> threads =  1:   11.3 ns per lock+unlock
# -> threads =  2:   53.2 ns per lock+unlock
# -> threads =  4:   86.3 ns per lock+unlock
# -> threads =  8:   96.2 ns per lock+unlock
# -> threads = 22:  120.4 ns per lock+unlock
```

</details>

Qua bốn lần chạy:

<div align="center">

| Số thread | Mỗi cặp lock và unlock |
|---:|---:|
| 1 | 11.3-14.5 ns |
| 2 | 43.4-55.3 ns |
| 4 | 66.2-86.3 ns |
| 8 | 71.7-96.5 ns |
| 22 | 92.8-126.9 ns |

</div>

Chỉ cần thêm một thread là mỗi cặp lock và unlock đắt lên bốn lần. Mutex buộc các lần cộng đi qua từng lần một, nên thêm thread không bao giờ làm được nhiều việc hơn. Nó chỉ thêm giá cho mỗi lần khóa đổi tay. Hai thread cùng làm được ít việc hơn một thread chạy một mình khoảng ba tới năm lần.

Một lần tranh khóa đi qua đúng code glibc ở mục 3.3. Giả sử thread A đang giữ khóa trên một P-core, và thread B ở P-core khác gọi lock:

<div align="center">

| Bước | Ai | Việc | Futex word | Cache line của futex word |
|---:|:---|:---|:---:|:---|
| 1 | B | `lock cmpxchg` 0 thành 1 thất bại, vì thấy 1 | 1 | Chuyển sang core của B, vì `lock cmpxchg` luôn ghi |
| 2 | B | `xchg` đổi thành 2, nhận lại 1 | 2 | Ở core của B |
| 3 | B | `futex_wait(addr, 2)`: vào kernel. Giá trị vẫn là 2 thì ngủ, đã khác thì trả `EAGAIN` | 2 | |
| 4 | A | Unlock: `xchg` đổi về 0, nhận lại 2 | 0 | Chuyển về core của A |
| 5 | A | `futex_wake(addr, 1)`: vào kernel, đánh thức B nếu B đang ngủ | 0 | |
| 6 | A | Lock lần sau: `lock cmpxchg` 0 thành 1, thành công ngay | 1 | Ở core của A |
| 7 | B | Quay lại từ kernel, `xchg` đổi thành 2. Nhận lại 0 thì B có khóa, nhận lại 1 thì về bước 3 | 2 | Chuyển sang core của B |

</div>

Mỗi bước đều có giá. Một lần chuyển cache line giữa hai P-core tốn khoảng 37 ns (mục 5.2 của mesi.md). Một syscall futex, dù không ai ngủ, cũng tốn khoảng 80 ns, như bản hai trạng thái ở mục 3.2. Bước 6 là chỗ quyết định ai có khóa. A chỉ cần vài nano giây để lock lại, còn B phải quay về từ kernel.

Chương trình dưới đây kiểm điều đó. Nó ghim thread vào từng nhóm CPU, cho chạy 300 ms, và đếm ba thứ: số lần khóa đổi chủ, số lần thread phải ngủ, và phần số lần lock mà mỗi thread lấy được:

<details>
<summary>Code</summary>

```cpp
// What changes when threads fight over one std::mutex. For 300 ms, every
// thread runs lock, add 1, unlock as fast as it can and counts its own locks.
// Inside the lock, a thread also checks who held the lock before it. When that
// was another thread, the lock has just changed owner and the program counts a
// handoff. getrusage counts the times a thread fell asleep in futex_wait. Each
// row puts the threads on a different set of CPUs; the last row leaves 22
// threads to the scheduler.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_handoff.cpp -o /tmp/lock_handoff && /tmp/lock_handoff

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

static std::mutex m;
static long counter;
static int last_owner;
static long handoffs;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static long sleeps() {
    rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_nvcsw;
}

static void run(const char* name, int threads, std::vector<int> cpus) {
    counter = 0;
    last_owner = -1;
    handoffs = 0;
    std::atomic<bool> stop{false};
    std::vector<long> locks(threads);
    std::vector<std::thread> pool;
    long sleeps_before = sleeps();
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&, i] {
            if (!cpus.empty())
                pin(cpus[i]);
            long mine = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lock(m);
                ++counter;
                if (last_owner != i) {
                    ++handoffs;
                    last_owner = i;
                }
                ++mine;
            }
            locks[i] = mine;
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    stop = true;
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / counter;
    auto [least, most] = std::minmax_element(locks.begin(), locks.end());
    std::printf("%-33s %5.1f ns per lock+unlock, owner changed in %4.1f%%, %6ld sleeps, one thread got %4.1f-%4.1f%%\n",
                name, ns, 100.0 * handoffs / counter, sleeps() - sleeps_before, 100.0 * *least / counter,
                100.0 * *most / counter);
}

int main() {
    run("1 thread, CPU 1:", 1, {1});
    run("2 threads, two P-cores:", 2, {1, 3});
    run("4 threads, four P-cores:", 4, {1, 3, 6, 8});
    run("4 threads, one E-core cluster:", 4, {12, 13, 14, 15});
    run("2 threads, P-core and LP E-core:", 2, {1, 20});
    run("22 threads, not pinned:", 22, {});
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_handoff.cpp -o /tmp/lock_handoff && /tmp/lock_handoff
# -> 1 thread, CPU 1:                   10.7 ns per lock+unlock, owner changed in  0.0%,      2 sleeps, one thread got 100.0-100.0%
# -> 2 threads, two P-cores:            48.7 ns per lock+unlock, owner changed in 32.1%,   1294 sleeps, one thread got 44.0-56.0%
# -> 4 threads, four P-cores:           64.0 ns per lock+unlock, owner changed in 33.7%,  92498 sleeps, one thread got 22.1-28.7%
# -> 4 threads, one E-core cluster:     70.0 ns per lock+unlock, owner changed in 28.7%,  74091 sleeps, one thread got 24.9-25.2%
# -> 2 threads, P-core and LP E-core:  109.8 ns per lock+unlock, owner changed in 22.5%,   5967 sleeps, one thread got 30.2-69.8%
# -> 22 threads, not pinned:           102.2 ns per lock+unlock, owner changed in 28.3%, 109356 sleeps, one thread got  4.1- 5.5%
```

</details>

Qua bốn lần chạy:

<div align="center">

| Thread và CPU | Mỗi cặp | Đổi chủ | Lần ngủ trong 300 ms | Phần của một thread |
|:---|---:|---:|---:|---:|
| 1 thread, CPU 1 | 10.7-10.9 ns | 0% | 2 | 100% |
| 2 thread, hai P-core | 48.7-52.3 ns | 31.2-34.0% | 881-1294 | 38.7-61.3% |
| 4 thread, bốn P-core | 63.7-67.8 ns | 33.7-35.5% | 88.9-92.5 nghìn | 22.1-30.1% |
| 4 thread, một cụm E-core | 64.1-75.0 ns | 28.7-33.2% | 69.4-80.9 nghìn | 24.6-25.3% |
| 2 thread, P-core và LP E-core | 109.8-136.4 ns | 16.9-25.0% | 4.0-11.6 nghìn | 20.1-79.9% |
| 22 thread, không ghim | 97.8-102.3 ns | 28.3-29.9% | 109.4-124.5 nghìn | 3.9-5.5% |

</div>

Hai lần ngủ ở hàng một thread là của chính main thread, lúc `sleep_for` và lúc `join`.

- **Khóa chỉ đổi chủ ở 28-36% số lần lock, từ 2 tới 22 thread, trừ cặp P-core và LP E-core.** Phần còn lại, thread vừa unlock lock lại được ngay, như bước 6. Cache line vẫn ở core của nó, còn thread chờ phải kéo line về, hay phải đi qua kernel.
- **Hai thread gần như không ngủ.** Khoảng 1000 lần ngủ trong 300 ms, trong khi có gần 6 triệu lần lock. Phần giá thêm, khoảng 40 ns mỗi cặp, vì vậy không phải của việc ngủ. Nó là các lần cache line chạy giữa hai core, và các lời gọi futex mà thread không ngủ: `futex_wait` trả `EAGAIN` vì futex word đã đổi, hay `futex_wake` không có ai để đánh thức. Mục 3.2 đếm được đúng loại lời gọi này ở bản tự dựng: 0.62-0.64 triệu lời gọi futex, mà thread chỉ ngủ 16-20 nghìn lần.
- **Từ bốn thread, thread bắt đầu ngủ thật.** Mỗi 300 ms có 69-93 nghìn lần ngủ. Mỗi lần như vậy gồm một `futex_wait`, một context switch, một `futex_wake` và một lần đánh thức.
- **Vị trí của core quyết định giá.** Bốn E-core cùng cụm tốn gần bằng bốn P-core. Một P-core với một LP E-core thì tốn 110-136 ns mỗi cặp, vì mỗi lần chuyển line giữa hai core đó mất khoảng 98 ns (mục 5.2 của mesi.md). Hai mươi hai thread không ghim rơi vào cả P-core, E-core và LP E-core, nên mỗi cặp tốn khoảng 100 ns.
- **Mutex không chia khóa đều.** Hai P-core tranh nhau có lần chia 39 và 61%. Khi một bên là LP E-core, phần lệch lên tới 20 và 80%. Mutex không hứa công bằng (mục 3.6), và ở mỗi lần tranh, thread vừa unlock có lợi thế của bước 6.

Mutex rẻ khi không ai tranh, đắt khi bị tranh. Cách giảm tranh chấp nằm ở mục 6.

### 3.6. Tính công bằng

**Mutex thường không công bằng.** Thread chờ trước chưa chắc được vào trước, và thread vừa unlock thường lấy lại mutex ngay. Thread đến sau mà lấy được mutex trước thread đã chờ sẵn gọi là barging. POSIX không quy định hàng đợi (queue) nào: *"the scheduling policy shall determine which thread shall acquire the mutex"*. C++ cũng vậy.

Unlock của glibc không chuyển mutex cho thread đang chờ (không có handoff). Bước 6 và bước 7 của bảng ở mục 3.5 là một cuộc đua không cân sức. A chỉ cần một lệnh CAS. B thì phải được kernel đánh thức, được xếp lên CPU, rồi mới quay về user space để exchange. Tới lúc đó A thường đã lock lại, nên B nhận lại 1 và phải ngủ tiếp.

Chương trình dưới đây đo cuộc đua đó. Mỗi lần thử, main giữ mutex, tạo một thread cũng muốn lock nó, và đợi thread đó ngủ hẳn trong kernel. Sau đó main unlock rồi lock lại ngay. Nếu có handoff theo thứ tự, main phải thua cả 1000 lần:

<details>
<summary>Code</summary>

```cpp
// No FIFO handoff: a thread already asleep on the mutex does not get it when
// the owner unlocks. In each trial main holds the lock, waits until a second
// thread is asleep in the kernel on it, then unlocks and at once locks again.
// The program counts how often main wins that race against the thread that
// waited.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread barging.cpp -o /tmp/barging
//   for run in 1 2 3 4 5; do /tmp/barging; done

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

constexpr int trials = 1000;

static std::mutex m;
static std::atomic<pid_t> waiter_tid{0};
static bool waiter_got_lock = false;

static bool is_waiting_on_futex(pid_t tid) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/self/task/%d/wchan", tid);
    FILE* file = std::fopen(path, "r");
    if (file == nullptr)
        return false;
    char wchan[64] = {};
    std::size_t length = std::fread(wchan, 1, sizeof wchan - 1, file);
    std::fclose(file);
    wchan[length] = '\0';
    return std::strncmp(wchan, "futex_wait", 10) == 0;
}

int main() {
    int main_wins = 0;
    for (int trial = 0; trial < trials; ++trial) {
        m.lock();
        waiter_got_lock = false;
        waiter_tid = 0;
        std::thread waiter([] {
            waiter_tid = gettid();
            m.lock();
            waiter_got_lock = true;
            m.unlock();
        });
        while (waiter_tid == 0 || !is_waiting_on_futex(waiter_tid)) {
        }
        m.unlock();
        m.lock();
        if (!waiter_got_lock)
            ++main_wins;
        m.unlock();
        waiter.join();
    }
    std::printf("main took the lock back before the waiting thread: %d / %d trials\n", main_wins, trials);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread barging.cpp -o /tmp/barging
for run in 1 2 3 4 5; do /tmp/barging; done
# -> main took the lock back before the waiting thread: 1000 / 1000 trials
# -> main took the lock back before the waiting thread: 1000 / 1000 trials
# -> main took the lock back before the waiting thread: 1000 / 1000 trials
# -> main took the lock back before the waiting thread: 1000 / 1000 trials
# -> main took the lock back before the waiting thread: 1000 / 1000 trials
for run in $(seq 1 40); do /tmp/barging; done | awk '{print $(NF-3)}' | sort -n | uniq -c
# ->       1 998
# ->       7 999
# ->      32 1000
```

</details>

Hai đợt 40 lần chạy khác có mức thấp nhất là 998 và 998 trên 1000. **Không lần nào gần 0.** Khi nhiều thread tranh nhau liên tục, điều này vẫn đúng: ở mục 3.5, khóa chỉ đổi chủ ở 28-36% số lần lock.

Hệ quả:

- Thread lock và unlock liên tục trong vòng lặp có thể giành mutex hết lần này tới lần khác, để thread khác chết đói (starvation).
- Đổi lại, barging giúp mutex không bị bỏ trống. Không ai phải chờ thread vừa được đánh thức lên lại CPU. Có handoff thì mỗi lần đổi chủ, mutex phải chờ đúng khoảng đó.
- Cần chạy các việc theo đúng thứ tự đến thì dùng một hàng FIFO và một worker, không dùng mutex (mục 10.2). Cần thread chờ chắc chắn tới lượt thì phải tự dựng handoff bên trên mutex, như CPython ngay dưới đây. Thường cách tốt hơn là giảm tranh chấp (mục 6).

GIL (Global Interpreter Lock) của CPython 3.14.8 cho thấy cái giá của handoff tự dựng. GIL chỉ là một biến bool `locked`, được bảo vệ bằng một mutex và báo thay đổi bằng một condition variable ([`ceval_gil.c`, dòng 15-18](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L15-L18)). Trên POSIX, mutex đó được tạo bằng `pthread_mutex_init(mut, NULL)`, tức mutex thường ([`condvar.h`, dòng 57](https://github.com/python/cpython/blob/v3.14.8/Python/condvar.h#L57)).

- Thread chờ GIL ngủ trên condition variable, mỗi lần tối đa `interval`, mặc định 5000 µs ([dòng 147](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L147)). Hết hạn mà GIL chưa đổi chủ thì nó bật cờ yêu cầu thread đang giữ release GIL ([dòng 321-362](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L321-L362)).
- Thread đang giữ thấy cờ trong vòng lặp thông dịch, release GIL rồi lấy lại ngay ([dòng 1408-1416](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L1408-L1416)).
- Release GIL giống unlock ở trên: đặt `locked = 0`, đánh thức một thread chờ, rồi đi tiếp ([dòng 203-213](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L203-L213)).

Thread vừa release vẫn đang chạy, và gọi `take_gil()` ngay sau đó. Thread được đánh thức còn phải chờ lên CPU rồi lock mutex của GIL. Trên máy nhiều core, thread vừa release vì vậy thường lấy lại GIL trước, và lượt chạy của nó dài hơn `interval` nhiều. Comment ở [dòng 39-50](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L39-L50) mô tả đúng hiện tượng này. CPython chặn nó bằng `FORCE_SWITCHING`, và luôn bật cơ chế này ([`pycore_gil.h`, dòng 17-20](https://github.com/python/cpython/blob/v3.14.8/Include/internal/pycore_gil.h#L17-L20)):

- **Ghi ai vừa lấy GIL.** Thread lấy được GIL ghi mình vào `last_holder`, tăng `switch_number` nếu chủ đổi, rồi báo cho `switch_cond` ([dòng 375-392](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L375-L392)).
- **Thread release chờ tới khi chủ đổi.** Nếu đang có yêu cầu release và `last_holder` vẫn là chính nó, thread vừa release ngủ trên `switch_cond` tới khi thread lấy được GIL báo ([dòng 251-274](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L251-L274)). Nó chỉ đi lấy lại GIL sau khi thread khác đã lấy được.
- **Chỉ yêu cầu khi thật sự chưa đổi chủ.** Thread chờ chỉ bật cờ khi hết `interval` mà `switch_number` không đổi ([dòng 336-338](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L336-L338)). GIL đã đổi chủ trong lúc chờ thì không ai bị ép.

Cái giá đúng như hệ quả thứ hai ở trên: thread vừa release phải ngủ cho tới khi thread kia chạy, nên mỗi lần ép đổi chủ tốn thêm một lần ngủ và một lần đánh thức.

## 4. Khóa bằng RAII

Cách khóa đúng là RAII: destructor unlock, dù thoát khỏi scope bằng đường nào.

Gọi `lock()` rồi `unlock()` bằng tay thì mọi đường thoát ở giữa, như return sớm hay exception, đều phải nhớ unlock. Quên một chỗ là mutex bị giữ mãi. Chương trình dưới đây ném exception giữa lock và unlock, rồi cho một thread khác thử `try_lock()`:

<details>
<summary>Code</summary>

```cpp
// An exception thrown between lock() and unlock() leaves a mutex locked by
// hand locked forever. std::lock_guard unlocks it while the stack unwinds.
//
// Build and run:
//   g++ -std=c++17 -Wall -Wextra -pthread raii_exception.cpp -o /tmp/raii_exception && /tmp/raii_exception

#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>

static void parse() {
    throw std::runtime_error("parse failed");
}

static void lock_by_hand(std::mutex& m) {
    m.lock();
    parse();
    m.unlock();
}

static void lock_with_guard(std::mutex& m) {
    std::lock_guard<std::mutex> lock(m);
    parse();
}

static bool still_locked(std::mutex& m) {
    bool got = false;
    std::thread probe([&] {
        got = m.try_lock();
        if (got)
            m.unlock();
    });
    probe.join();
    return !got;
}

int main() {
    std::mutex by_hand;
    try {
        lock_by_hand(by_hand);
    } catch (const std::exception& e) {
        std::printf("lock() and unlock() by hand: caught \"%s\", mutex still locked: %s\n", e.what(),
                    still_locked(by_hand) ? "yes" : "no");
    }

    std::mutex guarded;
    try {
        lock_with_guard(guarded);
    } catch (const std::exception& e) {
        std::printf("std::lock_guard:             caught \"%s\", mutex still locked: %s\n", e.what(),
                    still_locked(guarded) ? "yes" : "no");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -Wall -Wextra -pthread raii_exception.cpp -o /tmp/raii_exception && /tmp/raii_exception
# -> lock() and unlock() by hand: caught "parse failed", mutex still locked: yes
# -> std::lock_guard:             caught "parse failed", mutex still locked: no
```

</details>

C++ có ba lớp RAII, và destructor của cả ba đều unlock:

<div align="center">

| Lớp | Dùng khi | Ghi chú |
|:---|:---|:---|
| `std::lock_guard<M>` | Khóa một mutex cho hết scope | Rẻ nhất, không mở giữa chừng được |
| `std::unique_lock<M>` | Cần mở sớm, khóa lại, `try_lock`, hẹn giờ, hay dùng với condition variable | Lưu thêm một cờ "đang giữ" |
| `std::scoped_lock<M...>` (C++17) | Khóa nhiều mutex cùng lúc | Dùng thuật toán tránh deadlock của `std::lock` (mục 5) |

</div>

`std::condition_variable` chỉ nhận `std::unique_lock<std::mutex>`. Mutex loại khác phải dùng `std::condition_variable_any`.

RAII không chỉ dành cho mutex. DTK dùng một đối tượng RAII để đánh dấu "đang có việc trên ổ này", và destructor của nó tự xóa dấu ở mọi đường thoát (mục 11.1).

## 5. Deadlock

Deadlock xảy ra khi đủ cả bốn điều kiện Coffman ([Coffman và cộng sự, 1971](https://doi.org/10.1145/356586.356588)):

<div align="center">

| Điều kiện | Nghĩa |
|:---|:---|
| Loại trừ lẫn nhau | Tài nguyên mỗi lúc chỉ một thread giữ. Mutex nào cũng vậy |
| Giữ và chờ | Đang giữ một khóa mà vẫn chờ khóa khác |
| Không bị tước | Không ai giật được khóa khỏi thread đang giữ |
| Chờ vòng tròn | A chờ B, B chờ A, hay một vòng dài hơn |

</div>

Phá được một điều kiện là hết deadlock. Hai điều kiện dễ phá nhất trong thực tế là giữ và chờ, và chờ vòng tròn. Chương trình dưới đây cho thread 1 lock A rồi B, thread 2 lock B rồi A, mỗi bên ngủ 100 ms giữa hai lần lock:

<details>
<summary>Code</summary>

```cpp
// Two threads take two mutexes in opposite order and deadlock: each holds one
// and waits for the other. Pass "fixed" to take both with std::scoped_lock.
//
// Build and run:
//   g++ -std=c++17 -g -Wall -Wextra -pthread deadlock.cpp -o /tmp/deadlock
//   timeout 3 /tmp/deadlock; echo "exit = $?"
//   /tmp/deadlock fixed

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

std::mutex account_a;
std::mutex account_b;

static void transfer_a_to_b() {
    std::lock_guard<std::mutex> first(account_a);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::lock_guard<std::mutex> second(account_b);
}

static void transfer_b_to_a() {
    std::lock_guard<std::mutex> first(account_b);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::lock_guard<std::mutex> second(account_a);
}

static void transfer_both() {
    std::scoped_lock lock(account_a, account_b);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

int main(int argc, char** argv) {
    bool fixed = argc > 1 && std::strcmp(argv[1], "fixed") == 0;
    std::thread t1(fixed ? transfer_both : transfer_a_to_b);
    std::thread t2(fixed ? transfer_both : transfer_b_to_a);
    t1.join();
    t2.join();
    std::printf("both transfers finished\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -g -Wall -Wextra -pthread deadlock.cpp -o /tmp/deadlock
timeout 3 /tmp/deadlock; echo "exit = $?"
# -> exit = 124
/tmp/deadlock fixed
# -> both transfers finished
timeout -s INT 3 gdb -q -batch -ex run -ex "thread apply all bt 6" --args /tmp/deadlock 2>&1 | grep -E "^Thread [0-9]+ \(|futex_wait \(|lll_lock_wait|clockjoin"
# -> Thread 3 (Thread 0x7ffff7000640 (LWP 405431) "deadlock"):
# -> #0  futex_wait (private=0, expected=2, futex_word=0x55555555a040 <account_a>) at ../sysdeps/nptl/futex-internal.h:146
# -> #1  __GI___lll_lock_wait (futex=futex@entry=0x55555555a040 <account_a>, private=0) at ./nptl/lowlevellock.c:49
# -> Thread 2 (Thread 0x7ffff7a00640 (LWP 405430) "deadlock"):
# -> #0  futex_wait (private=0, expected=2, futex_word=0x55555555a080 <account_b>) at ../sysdeps/nptl/futex-internal.h:146
# -> #1  __GI___lll_lock_wait (futex=futex@entry=0x55555555a080 <account_b>, private=0) at ./nptl/lowlevellock.c:49
# -> Thread 1 (Thread 0x7ffff7a4b3c0 (LWP 405427) "deadlock"):
# -> #3  0x00007ffff7bc95e4 in __pthread_clockjoin_ex (threadid=140737347847744, thread_return=0x0, clockid=0, abstime=0x0, block=<optimized out>) at ./nptl/pthread_join_common.c:105
```

</details>

`124` là mã thoát của `timeout`: chương trình không tự kết thúc. Bản `fixed` khóa cả hai bằng một `std::scoped_lock` và chạy xong. gdb cho thấy lúc treo:

- Hai worker cùng ngủ trong `futex_wait` với `expected=2`, đúng trạng thái 2 ở mục 3.1. Mỗi thread chờ mutex mà thread kia đang giữ.
- Main thread chờ trong `pthread_join`, không nằm trong vòng chờ nhưng cũng đứng theo.

`std::scoped_lock` và `std::lock` của libstdc++ không bao giờ vừa giữ một mutex vừa ngủ chờ mutex khác. Chúng lock mutex đầu tiên, rồi chỉ thử các mutex còn lại bằng `try_lock()`. Một lần thử hỏng thì unlock hết rồi làm lại từ đầu ([`<mutex>` của GCC 11.4, dòng 589-605](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L589-L605)). Đó là cách phá điều kiện giữ và chờ. Cách còn lại là quy ước mọi chỗ lấy nhiều mutex theo cùng một thứ tự, để không thể có vòng.

Deadlock chỉ lộ khi thời điểm khớp, nên chạy thử không thấy treo không chứng minh được gì. ThreadSanitizer bắt được ngay cả khi lần chạy đó không treo. Trong chương trình dưới đây, thread thứ hai chỉ bắt đầu sau khi thread thứ nhất đã xong, nhưng thứ tự khóa (lock ordering) A rồi B, sau đó B rồi A vẫn bị báo:

<details>
<summary>Code</summary>

```cpp
// The second thread starts only after the first has finished, so this run
// cannot deadlock. The lock order is still a deadlock waiting to happen: A then
// B in one thread, B then A in the other. ThreadSanitizer reports it anyway.
//
// Build and run (TSan of GCC 11 needs ASLR off on kernel 6.8):
//   g++ -std=c++17 -g -fsanitize=thread -pthread ./lock_order_tsan.cpp -o /tmp/lock_order_tsan
//   setarch "$(uname -m)" -R /tmp/lock_order_tsan

#include <cstdio>
#include <mutex>
#include <thread>

std::mutex account_a;
std::mutex account_b;

int main() {
    std::thread t1([] {
        std::lock_guard<std::mutex> first(account_a);
        std::lock_guard<std::mutex> second(account_b);
    });
    t1.join();

    std::thread t2([] {
        std::lock_guard<std::mutex> first(account_b);
        std::lock_guard<std::mutex> second(account_a);
    });
    t2.join();

    std::printf("finished without deadlock\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -g -fsanitize=thread -pthread ./lock_order_tsan.cpp -o /tmp/lock_order_tsan
setarch "$(uname -m)" -R /tmp/lock_order_tsan 2>&1 | grep -E "WARNING|Cycle|acquired here|#4 "
# -> WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock) (pid=405032)
# ->   Cycle in lock order graph: M9 (0x55555555a040) => M10 (0x55555555a080) => M9
# ->   Mutex M10 acquired here while holding mutex M9 in thread T1:
# ->     #4 operator() lock_order_tsan.cpp:19 (lock_order_tsan+0x13c9)
# ->   Mutex M9 acquired here while holding mutex M10 in thread T2:
# ->     #4 operator() lock_order_tsan.cpp:25 (lock_order_tsan+0x1483)
```

</details>

`setarch -R` tắt ASLR, vì TSan của GCC 11 không chạy được trên kernel 6.8 khi ASLR bật đủ (mục 6.1 của thread.md).

Một nguồn deadlock nữa là gọi code lạ trong lúc đang giữ khóa. Callback có thể quay lại lấy chính mutex đó, và với `std::mutex`, lock lại mutex mình đang giữ là treo trong `futex_wait` (mục 3.3). Quy tắc: lấy dữ liệu cần thiết ra khỏi critical section, unlock, rồi mới gọi callback. Mục 10.2 và mục 11.1 là hai chỗ MDD và DTK làm đúng quy tắc này.

Chromium 155.0.8059.39 làm đúng quy tắc này khi chạy một hàng task trên Android. `PreFreezeBackgroundMemoryTrimmer` giữ một hàng task giải phóng bộ nhớ, `background_tasks_`, dưới một `base::Lock` ([`pre_freeze_background_memory_trimmer.h`, dòng 257-259](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.h#L257-L259)). Khi Android sắp đóng băng (freeze) app, `OnPreFreezeInternal()` lấy lock rồi chạy mọi task đang chờ ([`pre_freeze_background_memory_trimmer.cc`, dòng 387-398](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.cc#L387-L398)). Một task có thể post thêm task, và hàm post task lấy chính lock đó ([dòng 261](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.cc#L261)).

`base::Lock` không đệ quy. Trên POSIX nó là một `pthread_mutex_t`: bản release không đặt kiểu, tức mutex thường, còn bản debug đặt `PTHREAD_MUTEX_ERRORCHECK` ([`lock_impl_posix.cc`, dòng 107-129](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L107-L129)) và kiểm chủ bằng `DCHECK` ([`lock.cc`, dòng 118-126](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock.cc#L118-L126)). Chạy task trong lúc giữ lock thì task nào post thêm task cũng lock lại chính mutex mà thread của nó đang giữ. Vì vậy `RunPreFreezeTasks()` lấy task ra khỏi hàng trong lúc giữ lock, rồi chạy nó ngoài lock ([dòng 374-384](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.cc#L374-L384)):

```cpp
size_t num_pending_tasks = background_tasks_.size();
while (num_pending_tasks-- > 0 && !background_tasks_.empty()) {
  auto background_task = std::move(background_tasks_.front());
  background_tasks_.pop_front();
  // We release the lock here for two reasons:
  // (1) To avoid holding it too long while running all the background tasks.
  // (2) To prevent a deadlock if the |background_task| needs to acquire the
  //     lock (e.g. to post another task).
  base::AutoUnlock unlocker(lock());
  BackgroundTask::RunNow(std::move(background_task));
}
```

- **Unlock quanh lời gọi.** `base::AutoUnlock` unlock trong constructor và lock lại trong destructor ([`lock.h`, dòng 166-168](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock.h#L166-L168)). Task chạy khi không ai giữ lock, nên post thêm task được. Comment trong vòng lặp nêu đúng hai lý do: không giữ lock quá lâu, và không deadlock khi task cần lock.
- **Kiểm lại sau khi lock lại.** Mỗi vòng kiểm lại `background_tasks_.empty()`. Trong lúc lock được unlock, task vừa chạy hay thread khác có thể đã thêm hoặc hủy task.
- **Giới hạn số vòng.** `num_pending_tasks` lấy số task trước vòng lặp. Task cứ post thêm task cũng không làm vòng lặp chạy mãi ([dòng 362-373](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.cc#L362-L373)).

Unlock quanh lời gọi là cách thay cho mutex đệ quy (mục 8). Cái giá là sau khi lock lại, mọi thứ đã đọc trước khi unlock đều phải coi là cũ.

## 6. Tranh chấp

Mục 3.4 và mục 3.5 cho thấy mutex rẻ khi không ai tranh, đắt khi bị tranh. Có hai cách bớt phần phải chờ: làm critical section ngắn (mục 6.1), và không chờ khi mutex đang bận (mục 6.2).

### 6.1. Kích thước critical section

Cách giảm tranh chấp hiệu quả nhất là làm critical section ngắn: việc nặng làm ngoài khóa, trong khóa chỉ còn đúng phần đụng vào dữ liệu chung.

Chương trình dưới đây cho 8 thread, mỗi thread 20000 lần tính hash một buffer 4 KiB rồi cộng vào một biến chung. Một bản tính hash trong lúc giữ khóa, một bản tính ở ngoài và chỉ khóa lúc cộng:

<details>
<summary>Code</summary>

```cpp
// The same work under the same mutex, with 8 threads: each hashes a 4 KiB
// buffer 20000 times and adds the hash to a shared total. One run hashes
// inside the critical section, the other hashes outside and locks only to add.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread critical_section.cpp -o /tmp/critical_section && /tmp/critical_section

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

constexpr int threads = 8;
constexpr int iterations = 20000;
constexpr int buffer_size = 4096;

static std::uint64_t fnv1a(const std::vector<unsigned char>& buffer, std::uint64_t seed) {
    std::uint64_t hash = 1469598103934665603ULL ^ seed;
    for (unsigned char byte : buffer) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

static double run_ms(bool hash_inside) {
    std::mutex m;
    std::uint64_t total = 0;
    std::vector<std::thread> pool;
    auto t0 = std::chrono::steady_clock::now();
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            std::vector<unsigned char> buffer(buffer_size, static_cast<unsigned char>(t));
            for (int i = 0; i < iterations; ++i) {
                if (hash_inside) {
                    std::lock_guard<std::mutex> lock(m);
                    total += fnv1a(buffer, static_cast<std::uint64_t>(i));
                } else {
                    std::uint64_t hash = fnv1a(buffer, static_cast<std::uint64_t>(i));
                    std::lock_guard<std::mutex> lock(m);
                    total += hash;
                }
            }
        });
    for (auto& t : pool)
        t.join();
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("(checksum %016llx) ", static_cast<unsigned long long>(total));
    return ms;
}

int main() {
    double inside = run_ms(true);
    std::printf("hash inside the lock:  %7.1f ms\n", inside);
    double outside = run_ms(false);
    std::printf("hash outside the lock: %7.1f ms\n", outside);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread critical_section.cpp -o /tmp/critical_section && /tmp/critical_section
# -> (checksum 426306ddba5c5780) hash inside the lock:   1437.7 ms
# -> (checksum 426306ddba5c5780) hash outside the lock:   131.1 ms
```

</details>

Qua bốn lần chạy, bản tính hash trong khóa mất 1358-1455 ms, bản tính ngoài khóa mất 118-131 ms. Cùng một việc, cùng một mutex, chỉ khác chỗ đặt khóa mà chậm hơn khoảng 11 lần. Khi hash nằm trong khóa, khóa gần như lúc nào cũng có người giữ, nên 8 thread phải làm lần lượt và chạy không khác một thread. Mục 10.1 là đúng bài toán này trong mdproxy của MDD, với số đo của chính MDD.

### 6.2. `try_lock`

`try_lock()` thử lấy mutex một lần: lấy được thì trả `true`, đang bị giữ thì trả `false`. Với mutex thường, glibc chỉ làm một lần CAS, không ngủ và không vào kernel ([`pthread_mutex_trylock.c`, dòng 69-81](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L81)). C++ còn cho phép thất bại giả (spurious failure), tức trả `false` dù không ai giữ mutex. glibc thì chỉ thất bại khi mutex đang bị giữ.

Hai cách dùng đúng:

- **Làm việc khác khi mutex bận**, ví dụ bỏ một lượt flush thống kê nếu thread khác đang flush. Dùng `std::unique_lock` với `std::try_to_lock` để vẫn có RAII (ví dụ ngay dưới). Bỏ lượt mà không làm mất yêu cầu thì cần thêm một cờ, như ca rescan USB của MDD ở mục 10.3.
- **Lock nhiều mutex mà không deadlock**, như `std::lock()` và `std::scoped_lock` ở mục 5.

```cpp
#include <mutex>

std::mutex stats_mutex;
long pending_stats = 0;

void maybe_flush() {
    std::unique_lock<std::mutex> lock(stats_mutex, std::try_to_lock);
    if (!lock.owns_lock())
        return; // someone else holds it, skip this round
    pending_stats = 0;
}

int main() {
    maybe_flush();
}
```

Cách dùng sai hay gặp nhất là busy waiting: `while (!m.try_lock()) {}` thay cho `lock()`. Chương trình dưới đây cho main giữ mutex 500 ms. Một thread chờ bằng `lock()`, một thread chờ bằng vòng `try_lock()`, và mỗi thread tự đo CPU time:

<details>
<summary>Code</summary>

```cpp
// Waiting with lock() sleeps in the kernel; waiting by looping on try_lock()
// burns a CPU for the whole wait. main holds the mutex for 500 ms while two
// waiters measure their own CPU time.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread try_lock_spin.cpp -o /tmp/try_lock_spin && /tmp/try_lock_spin

#include <time.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

constexpr int hold_ms = 500;

static double thread_cpu_ms() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1000.0 + static_cast<double>(now.tv_nsec) / 1e6;
}

int main() {
    std::mutex m;
    m.lock();

    double blocking_cpu = 0.0;
    std::thread blocking([&] {
        double start = thread_cpu_ms();
        m.lock();
        blocking_cpu = thread_cpu_ms() - start;
        m.unlock();
    });

    double spinning_cpu = 0.0;
    long failed_attempts = 0;
    std::thread spinning([&] {
        double start = thread_cpu_ms();
        while (!m.try_lock())
            ++failed_attempts;
        spinning_cpu = thread_cpu_ms() - start;
        m.unlock();
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    m.unlock();
    blocking.join();
    spinning.join();

    std::printf("main held the mutex for %d ms\n", hold_ms);
    std::printf("waiter using lock():            %7.2f ms CPU\n", blocking_cpu);
    std::printf("waiter looping on try_lock():   %7.2f ms CPU, %ld failed calls\n", spinning_cpu, failed_attempts);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread try_lock_spin.cpp -o /tmp/try_lock_spin && /tmp/try_lock_spin
# -> main held the mutex for 500 ms
# -> waiter using lock():               0.02 ms CPU
# -> waiter looping on try_lock():    499.93 ms CPU, 82580044 failed calls
```

</details>

Qua năm lần chạy khác, thread dùng `lock()` tốn 0.02-0.03 ms CPU vì nó ngủ trong kernel. Thread chạy vòng `try_lock()` tốn 499.85-500.01 ms, tức **trọn một CPU** suốt 500 ms, với 71-89 triệu lần gọi thất bại. Mỗi lần thất bại tốn khoảng 6-7 ns, cỡ giá một lệnh có `lock` cộng một lời gọi hàm (mục 3.4). Muốn spin một lúc rồi mới ngủ thì glibc đã có mutex thích nghi (adaptive mutex, [note thích nghi](types/adaptive/adaptive.md)), không cần tự viết vòng `try_lock()`.

Ba điểm dễ nhầm còn lại:

<div align="center">

| Điểm dễ nhầm | POSIX | C++ | glibc 2.35 |
|:---|:---|:---|:---|
| Chủ sở hữu gọi | Trả `EBUSY` ngay | Undefined behavior | `EBUSY`, tức `false` |
| Thất bại khi không ai giữ | Không | Được phép | Không |
| Thất bại cho biết gì về dữ liệu | Unspecified (XBD 4.12) | Không gì cả | Không có bảo đảm nào |

</div>

Hàng cuối quan trọng nhất. Không lần unlock nào đồng bộ hóa với (synchronizes-with) lần thử thất bại, nên chuẩn C++ ghi rằng sau đó *"little would be known about the state"*. `false` chỉ cho biết lúc thử có thread đang giữ mutex, không cho biết thread đó đã ghi xong dữ liệu chưa.

## 7. Các loại mutex

Các mục trên mô tả mutex thường (normal mutex), loại mà `std::mutex` dùng trên Linux. POSIX, glibc và C++ còn nhiều loại khác. Chúng khác nhau ở cách xử lý lock lại, unlock sai chủ, chủ chết, nhiều người đọc, hay hẹn giờ. Mỗi loại khác có note riêng:

<div align="center">

| Loại | C++ | POSIX, glibc | Khác mutex thường ở đâu |
|:---|:---|:---|:---|
| Thường | `std::mutex` | `PTHREAD_MUTEX_NORMAL`, `PTHREAD_MUTEX_DEFAULT` | Là mốc so sánh: lock lại thì treo, unlock sai chủ vẫn trả `0` |
| [Kiểm lỗi](types/errorcheck_mutex/errorcheck_mutex.md) | Không có | `PTHREAD_MUTEX_ERRORCHECK` | Lock lại trả `EDEADLK`, unlock sai chủ trả `EPERM` |
| [Đệ quy](types/recursive_mutex/recursive_mutex.md) | `std::recursive_mutex` | `PTHREAD_MUTEX_RECURSIVE` | Chủ lock lại được, phải unlock đủ số lần |
| [Có hẹn giờ](types/timed_mutex/timed_mutex.md) | `std::timed_mutex`, `std::recursive_timed_mutex` | `pthread_mutex_timedlock`, `pthread_mutex_clocklock` | Chờ có giới hạn thời gian |
| [Đọc-ghi](types/shared_mutex/shared_mutex.md) | `std::shared_mutex`, `std::shared_timed_mutex` | `pthread_rwlock_t` | Nhiều thread đọc cùng lúc, hoặc một thread ghi |
| [Bền vững](types/robust/robust.md) | Không có | `PTHREAD_MUTEX_ROBUST` | Chủ chết khi đang giữ: thread sau nhận `EOWNERDEAD` thay vì treo |
| [Dùng chung giữa process](types/process_shared_mutex/process_shared_mutex.md) | Không có | `PTHREAD_PROCESS_SHARED` | Đặt trong shared memory, khóa được giữa các process |
| [Có tên](types/named_mutex/named_mutex.md) | Không có | Không có, ghép từ `shm_open` và `PTHREAD_PROCESS_SHARED`, `sem_open` hoặc `flock` | Các process không liên quan tìm nhau bằng tên. Windows có sẵn `CreateMutexW` |
| [Giao thức ưu tiên](types/priority/priority.md) | Không có | `PTHREAD_PRIO_INHERIT`, `PTHREAD_PRIO_PROTECT` | Chống đảo ưu tiên (priority inversion) |
| [Thích nghi](types/adaptive/adaptive.md) | Không có | `PTHREAD_MUTEX_ADAPTIVE_NP`, riêng glibc | Quay vòng một lúc rồi mới ngủ |
| [Spinlock](types/spinlock/spinlock.md) | Không có, tự viết bằng `std::atomic` | `pthread_spinlock_t` | Không bao giờ ngủ, chờ bằng cách quay vòng |

</div>

Phần lớn thuộc tính POSIX kết hợp được với nhau. Ví dụ một mutex có thể vừa bền vững vừa dùng chung giữa process, như trong note bền vững. Có ba ngoại lệ đã đo:

- Type chỉ là một giá trị, nên kiểm lỗi, đệ quy và thích nghi loại trừ nhau.
- Bền vững cộng `PTHREAD_PRIO_PROTECT` thì `pthread_mutex_init()` trả `ENOTSUP`.
- Thích nghi cộng bền vững hay `PTHREAD_PRIO_INHERIT` thì glibc nhận, nhưng không còn quay vòng.

`std::mutex` không có cách nào đặt thuộc tính. Muốn các loại "Không có" ở cột C++ thì phải gọi thẳng pthread, trừ spinlock là tự viết được bằng `std::atomic`.

## 8. Chọn loại mutex

<div align="center">

| Bạn cần | Dùng |
|:---|:---|
| Bảo vệ dữ liệu chung thông thường | `std::mutex` với `std::lock_guard` |
| Khóa nhiều mutex cùng lúc | `std::scoped_lock` |
| Chạy các việc theo đúng thứ tự đến | Một hàng FIFO và một worker, không phải mutex (mục 10.2) |
| Chờ có giới hạn, bỏ cuộc nếu quá lâu | `std::timed_mutex` với `try_lock_for` |
| Đọc rất nhiều, ghi rất ít, và phần đọc đủ dài | `std::shared_mutex`, sau khi đã đo |
| Hàm đang giữ khóa gọi lại chính nó | Sửa thiết kế trước, hoặc unlock quanh lời gọi (mục 5). Bất đắc dĩ mới dùng `std::recursive_mutex` |
| Bắt lỗi dùng mutex sai trong lúc phát triển | `PTHREAD_MUTEX_ERRORCHECK` |
| Thread này lock, thread khác unlock | Semaphore, vì mutex có chủ (mục 2) |
| Khóa giữa nhiều process | `PTHREAD_PROCESS_SHARED` trong shared memory, thêm `PTHREAD_MUTEX_ROBUST` nếu process có thể chết giữa chừng |
| Thread realtime có độ ưu tiên khác nhau | `PTHREAD_PRIO_INHERIT` |
| Critical section cực ngắn, mỗi lúc chỉ vài thread cùng chờ | Đo `PTHREAD_MUTEX_ADAPTIVE_NP` trước, ít thread hơn số core là chưa đủ |

</div>

Ba dòng cần đo trước khi chọn:

- **`std::shared_mutex`** có thể chậm hơn `std::mutex` khi critical section ngắn. Trên glibc nó ưu tiên reader, nên reader gối đầu nhau thì writer có thể chờ mãi (mục 6 của [note đọc-ghi](types/shared_mutex/shared_mutex.md)).
- **`PTHREAD_MUTEX_ADAPTIVE_NP`** bớt được số lần ngủ với 4-8 thread. Nhưng 16 thread trên 22 CPU đã chậm hơn mutex thường 1.3-1.8 lần (mục 6.4 của [note thích nghi](types/adaptive/adaptive.md)).
- **Spinlock** chỉ đáng dùng khi có khoảng 2 thread, mỗi thread một CPU riêng. Từ 4 thread, `std::mutex` đã nhanh hơn mọi spinlock (mục 7.3 của [note spinlock](types/spinlock/spinlock.md)).

## 9. Đối chiếu trên Windows

MDD có bản Windows, và DTK chỉ chạy trên Windows. Đây là các khóa tương ứng, theo tài liệu Microsoft. Phần này không đo được trên máy Linux:

<div align="center">

| Windows | Giống loại nào | Đặc điểm |
|:---|:---|:---|
| `CRITICAL_SECTION` | Đệ quy | Chỉ dùng trong một process. Chủ lock lại không bị chặn. Đặt được spin count |
| `SRWLOCK` (Slim Reader/Writer) | Đọc-ghi | Chỉ dùng trong một process. Không lock lại được. Không công bằng, không FIFO |
| Mutex object (`CreateMutex`) | Dùng chung giữa process, bền vững, đệ quy | Là kernel object, đặt tên được. Chủ chết thì thread chờ nhận `WAIT_ABANDONED` |

</div>

- **`std::mutex` của MSVC là `SRWLOCK`.** Nó chỉ dùng chế độ exclusive, giống `base::Lock` của Chromium ([`stl/src/mutex.cpp`, dòng 76-147](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L76-L147), [`lock_impl.h`, dòng 121-129](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl.h#L121-L129)). DTK build bằng MSVC, nên mọi `std::mutex` của DTK là `SRWLOCK`.
- **MSVC giữ thêm owner.** Chủ lock lại thì `lock()` ném `std::system_error` mã `resource_deadlock_would_occur`, giống `EDEADLK` của [note kiểm lỗi](types/errorcheck_mutex/errorcheck_mutex.md). `base::Lock` của Chromium thì treo. Từ VS 2022 17.10, constructor của `std::mutex` là `constexpr` ([`stl/inc/mutex`, dòng 35-55](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L35-L55)). Build như vậy mà chạy với `msvcp140.dll` cũ hơn thì crash trong `lock()` ([STL #4730](https://github.com/microsoft/STL/issues/4730)).
- **`CRITICAL_SECTION` là đệ quy.** MariaDB dùng nó làm `pthread_mutex_t`, nên phải sửa `trylock` để chủ gọi lại thì nhận `EBUSY` ([`my_winthread.c`, dòng 33-52](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/my_winthread.c#L33-L52)). `lock` thường của chủ vẫn qua, nên lỗi lock lại bị che trên Windows mà trên Linux thì treo. LLVM lại cần đúng tính đệ quy đó: handler Ctrl-C vào critical section rồi gọi `Cleanup()`, và hàm này vào lại lần nữa ([`Signals.inc`, dòng 839-866](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/llvm/lib/Support/Windows/Signals.inc#L839-L866)).

GUI Windows của MDD (`mdd-windows/gui/MainApp.h`) dùng named mutex chỉ như một cái tên duy nhất trên toàn hệ thống, để biết đã có một bản GUI đang chạy. Named mutex có note riêng: [named_mutex.md](types/named_mutex/named_mutex.md).

## 10. Ứng dụng trên Linux (MDD)

### 10.1. Cổ chai của pipeline quét file

**Bài toán.** mdproxy quét file bằng một pool 10 worker trong `TaskProcessor`. Worker quét xong một file thì đẩy kết quả vào `_finishedTasks`, còn backend định kỳ kéo kết quả về bằng `PullScanResults()` (mục 9.2 của [producer-consumer.md](../producer-consumer/producer-consumer.md)). Cả hai phía đi qua cùng một `_finishedTaskMutex`. Trước FD-7411, `ResultSlotsFull()` duyệt cả `_finishedTasks` và gọi `dump()` trên từng kết quả trong lúc giữ mutex đó, chỉ để đo tổng độ dài. Worker nào cũng chạy hàm này trước mỗi task. Comment trong code ghi lại cái giá, đo trên một lượt diff scan: *"~3.4s of mutex-held time per second of wall clock and collapsed the effective concurrency of the 10-worker pool to ~1. Measured 348 files/s with 88% idle CPU"* ([`TaskProcessor.cpp`, dòng 181-189](../atomic/code/mdd/TaskProcessor.cpp#L181-L189)).

**Cách làm.** FD-7411 giữ mọi việc trong `_finishedTaskMutex` ở mức O(1):

- Kết quả được `dump()` ra chuỗi trước khi lấy khóa. Trong khóa chỉ còn `push_back` và cộng số byte ([dòng 97-105](../atomic/code/mdd/TaskProcessor.cpp#L97-L105)). Comment ở đó gọi mutex này là *"the throat of the pipeline"*.
- Tổng số byte nằm trong một biến atomic được cập nhật dần, nên `ResultSlotsFull()` chỉ còn một load `relaxed`, không lấy khóa ([dòng 191-199](../atomic/code/mdd/TaskProcessor.cpp#L191-L199), mục 6.2 của atomic.md).
- `PullScanResults()` lấy cả vector và xóa nó trong một lần giữ khóa, rồi đưa tổng byte về 0 ([dòng 310-325](../atomic/code/mdd/TaskProcessor.cpp#L310-L325)).

Đây đúng là hai bản của chương trình ở mục 6: việc nặng nằm trong khóa thì 10 worker chạy như một.

### 10.2. Thứ tự của các lần lưu settings

**Bài toán.** `MsgServer` của backend chạy mỗi message WebSocket trên một thread riêng (mục 6.1 của atomic.md). Người dùng lưu settings hai lần liên tiếp thì hai thread cùng chạy. Thread của lần lưu cũ có thể xong sau, và ghi đè lần lưu mới. Hai lần lưu cùng lúc còn tranh nhau file tạm `settings.json.tmp` ([`MsgServer.h`, dòng 161-165](../atomic/code/mdd/MsgServer.h#L161-L165), [`settings_v2.h`, dòng 396-400](code/mdd/settings_v2.h#L396-L400)).

**Cách làm.** FD-8221 tách hai việc mà người ta hay nghĩ một mutex làm được cả hai:

- **Loại trừ lẫn nhau bằng mutex.** `SettingsV2::Save()` lấy `_save_lock` rồi mới ghi file ([`settings_v2.h`, dòng 396-400](code/mdd/settings_v2.h#L396-L400)). Hai lần lưu không bao giờ cùng ghi file tạm, và bản được ghi là bản mới nhất lúc lấy được khóa.
- **Thứ tự bằng một hàng FIFO.** Mutex không giữ thứ tự đến (mục 2), nên `SetSettings` và `RevertSettings` được đưa vào một `SerialExecutor` thay vì một thread riêng ([`MsgServer.h`, dòng 280-284](../atomic/code/mdd/MsgServer.h#L280-L284)). `SerialExecutor` là một `std::deque` có mutex và condition variable, với một worker chạy từng task theo thứ tự đưa vào ([`SerialExecutor.h`, dòng 22-51](code/mdd/SerialExecutor.h#L22-L51)).
- **Chạy task ngoài khóa.** Worker lấy task ra trong khóa, rồi chạy nó sau khi đã unlock ([dòng 43-49](code/mdd/SerialExecutor.h#L43-L49)). Một lần lưu chậm không chặn được `Post()` của message tiếp theo.

Chương trình dưới đây làm lại bài toán: hai lần lưu, bản 1 rồi bản 2, mỗi lần phải parse message trong 0-20 µs ngẫu nhiên trước khi áp dụng dưới cùng một mutex:

<details>
<summary>Code</summary>

```cpp
// Two settings saves arrive one after the other, version 1 then version 2.
// Before FD-8221, MsgServer ran every message on a thread of its own: each
// thread parsed its message, then applied it under one mutex. The mutex keeps
// the two applies from mixing, but not in order: when the thread of version 1
// reaches the lock last, version 1 is what stays. FD-8221 posts the saves to
// one worker that runs them in the order they were posted. Parsing takes a
// random 0-20 us, as messages differ in size. Each way runs 10000 times.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread settings_order.cpp -o /tmp/settings_order && /tmp/settings_order

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <random>
#include <thread>

constexpr int trials = 10000;

static std::mutex settings_mutex;
static int saved;

static void parse_for(int us) {
    auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < end) {
    }
}

static void handle(int version, int parse_us) {
    parse_for(parse_us);
    std::lock_guard<std::mutex> lock(settings_mutex);
    saved = version;
}

class serial_executor {
public:
    serial_executor() : worker_([this] { drain(); }) {}
    ~serial_executor() {
        post({});
        worker_.join();
    }
    void post(std::function<void()> task) {
        std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(task));
        has_task_.notify_one();
    }

private:
    void drain() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                has_task_.wait(lock, [this] { return !tasks_.empty(); });
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            if (!task)
                return;
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable has_task_;
    std::deque<std::function<void()>> tasks_;
    std::thread worker_;
};

int main() {
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> parse_us(0, 20);

    int older_won = 0;
    for (int i = 0; i < trials; ++i) {
        std::thread first(handle, 1, parse_us(rng));
        std::thread second(handle, 2, parse_us(rng));
        first.join();
        second.join();
        older_won += saved == 1;
    }
    std::printf("one thread per message: version 1 stayed in %5d of %d trials\n", older_won, trials);

    older_won = 0;
    serial_executor executor;
    for (int i = 0; i < trials; ++i) {
        std::promise<void> done;
        int a = parse_us(rng);
        int b = parse_us(rng);
        executor.post([a] { handle(1, a); });
        executor.post([b] { handle(2, b); });
        executor.post([&done] { done.set_value(); });
        done.get_future().wait();
        older_won += saved == 1;
    }
    std::printf("one serial worker:      version 1 stayed in %5d of %d trials\n", older_won, trials);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread settings_order.cpp -o /tmp/settings_order && /tmp/settings_order
# -> one thread per message: version 1 stayed in   830 of 10000 trials
# -> one serial worker:      version 1 stayed in     0 of 10000 trials
```

</details>

Qua tám lần chạy, khi mỗi message có một thread riêng, bản 1 thắng ở 830-1211 trên 10000 lần thử, dù mutex vẫn giữ đúng loại trừ lẫn nhau. Qua một worker tuần tự, bản 1 không thắng lần nào.

### 10.3. Rescan USB và nút Refresh

**Bài toán.** Ở màn hình Transfer Clean Files, nút Refresh gửi message `RefreshMediaList` tới backend. Handler chạy trong một request của FSM, gọi `RescanUsbDestinations()` để dò lại ổ USB, rồi gửi danh sách ổ về UI ([`TransferApi_impl.h`, dòng 214-222](code/mdd/TransferApi_impl.h#L214-L222)). Một lần rescan tốn khoảng 2 s, và handler giữ bộ đếm của FSM suốt lúc đó ([`MediaMonitoring.h`, dòng 591-595](code/mdd/MediaMonitoring.h#L591-L595)). Trước FD-7991, mỗi lần bấm xếp hàng chờ một lần rescan của riêng nó. Bấm năm lần liên tiếp là khoảng 10 s rescan nối đuôi nhau, và lần đổi trạng thái kế tiếp, như mở lại Transfer Clean Files, phải chờ hết.

**Cách làm.** FD-7991 cho mỗi lúc chỉ một lần rescan, và gom mọi lần bấm đến trong lúc đó vào một lần rescan sau ([`MediaMonitoring.h`, dòng 596-610](code/mdd/MediaMonitoring.h#L596-L610)):

```cpp
_rescanPending = true;
while (true) {
    std::unique_lock<std::mutex> lock(_rescanMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return; // the running rescan picks this request up
    while (_rescanPending.exchange(false))
        _usbMonitor->Rescan();
    lock.unlock();
    if (!_rescanPending) // a request that came in after the last exchange and failed try_lock
        return;
}
```

- **Ghi yêu cầu trước, thử lock sau.** Cờ atomic `_rescanPending` là yêu cầu. Lần bấm nào cũng bật cờ trước khi thử lock.
- **`try_to_lock` thất bại thì return ngay.** Thread đang giữ mutex là thread đang rescan, và nó sẽ thấy cờ. Handler gửi ngay danh sách hiện có về UI.
- **Thread giữ mutex gom yêu cầu bằng `exchange`.** `exchange(false)` đọc cờ và xóa nó trong một thao tác nguyên tử. Bao nhiêu lần bấm đến trong lúc một lần rescan đang chạy cũng chỉ thành một lần rescan sau.
- **Kiểm lại cờ sau khi unlock.** Thiếu bước này thì một lần bấm có thể bị mất, theo đúng thứ tự dưới đây.

<div align="center">

| Bước | Thread đang rescan (A) | Lần bấm mới (B) | `_rescanPending` |
|---:|:---|:---|:---:|
| 1 | `exchange(false)` trả `false`, ra khỏi vòng `while` trong, vẫn giữ mutex | | `false` |
| 2 | | Bật cờ | `true` |
| 3 | | `try_to_lock` thất bại vì A còn giữ mutex, return | `true` |
| 4 | Unlock | | `true` |
| 5 | Kiểm lại cờ, thấy `true`, quay lại lock và rescan | | `false` |

</div>

Không có bước 5 thì lần rescan cuối đã bắt đầu trước lần bấm của B. Ổ USB vừa cắm lúc đó không có trong danh sách, và không ai rescan lại.

Cách làm này dựa vào hai điều chuẩn C++ không hứa (mục 6.2):

- **Không có thất bại giả.** Nếu `try_to_lock` thất bại khi không ai giữ mutex, lần bấm return mà không ai rescan cho nó. glibc chỉ thất bại khi mutex đang bị giữ.
- **A thấy cờ của B.** Ở bước 2-5, B ghi cờ rồi đọc futex word, còn A ghi futex word rồi đọc cờ. Đó đúng là phép thử store buffer ở mục 2.2 của [memory-order.md](../memory-order/memory-order.md). Chuẩn C++ không cấm cả hai cùng đọc giá trị cũ, vì unlock chỉ là `release` và lần thử thất bại không đồng bộ hóa với gì. Trên x86 thì không xảy ra, vì lock và unlock của glibc là `lock cmpxchg` và `xchg`, đều là full barrier (mục 3.3).

Chương trình dưới đây làm lại bài toán với số nhỏ hơn: mười lần bấm cách nhau 1 ms, mỗi lần rescan 20 ms. Nó đếm số lần rescan, đo lần bấm phải chờ lâu nhất, và kiểm lần rescan cuối có bắt đầu sau lần bấm cuối không:

<details>
<summary>Code</summary>

```cpp
// Ten Refresh clicks arrive 1 ms apart while one rescan takes 20 ms. Queued
// on lock(), every click waits for a rescan of its own. With try_to_lock and a
// pending flag, as in MDD's MediaMonitoring.h, a click that finds a rescan
// running returns at once, and the thread already rescanning folds those clicks
// into one more rescan. The program counts the rescans, times the slowest
// click, and checks that the last rescan started after the last click.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread rescan_coalesce.cpp -o /tmp/rescan_coalesce && /tmp/rescan_coalesce

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;

constexpr int clicks = 10;

static std::mutex rescan_mutex;
static std::atomic<bool> rescan_pending{false};
static std::atomic<int> rescans{0};
static std::atomic<clk::rep> last_rescan_start{0};

static void rescan() {
    ++rescans;
    last_rescan_start = clk::now().time_since_epoch().count();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

static void click_queued() {
    std::lock_guard<std::mutex> lock(rescan_mutex);
    rescan();
}

static void click_coalesced() {
    rescan_pending = true;
    for (;;) {
        std::unique_lock<std::mutex> lock(rescan_mutex, std::try_to_lock);
        if (!lock.owns_lock())
            return;
        while (rescan_pending.exchange(false))
            rescan();
        lock.unlock();
        if (!rescan_pending)
            return;
    }
}

template <typename Click>
static void run(const char* name, Click click) {
    rescans = 0;
    std::vector<double> waited(clicks);
    std::vector<clk::rep> clicked(clicks);
    std::vector<std::thread> pool;
    for (int i = 0; i < clicks; ++i) {
        pool.emplace_back([&, i] {
            auto t0 = clk::now();
            clicked[i] = t0.time_since_epoch().count();
            click();
            waited[i] = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (auto& t : pool)
        t.join();
    std::printf("%-26s %2d rescans, slowest click %5.1f ms, last rescan after last click: %s\n", name, rescans.load(),
                *std::max_element(waited.begin(), waited.end()),
                last_rescan_start >= *std::max_element(clicked.begin(), clicked.end()) ? "yes" : "no");
}

int main() {
    run("lock(), one rescan each:", click_queued);
    run("try_to_lock, coalesced:", click_coalesced);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread rescan_coalesce.cpp -o /tmp/rescan_coalesce && /tmp/rescan_coalesce
# -> lock(), one rescan each:   10 rescans, slowest click 190.9 ms, last rescan after last click: yes
# -> try_to_lock, coalesced:     2 rescans, slowest click  40.1 ms, last rescan after last click: yes
```

</details>

Qua năm lần chạy, xếp hàng bằng `lock()` cho 10 lần rescan, và lần bấm chờ lâu nhất mất 190.9-191.4 ms. Cách của MDD chỉ rescan 2 lần, và lần bấm chờ lâu nhất mất 40.1 ms. Đó là lần bấm đầu: nó chạy lần rescan của mình, rồi chạy thêm lần rescan gom chín lần bấm sau. Chín lần bấm kia return ngay. Ở cả hai cách, lần rescan cuối đều bắt đầu sau lần bấm cuối, tức không lần bấm nào bị mất.

## 11. Ứng dụng trên Windows (DTK)

### 11.1. Chờ một việc trên ổ mà không deadlock

**Bài toán.** DTK làm nhiều việc trên một ổ USB, như flash image, enroll vào My OPSWAT Central Management hay gửi report. Khi ổ bị rút, hoặc người dùng bấm Confirm, DTK phải yêu cầu việc đang chạy dừng lại, rồi chờ nó dừng hẳn mới dọn. Bản cũ (FD-6683) chờ trong lúc giữ `_mUsbProcess`, khóa lớn của `FlashManager`. Mọi chỗ khác cần khóa đó phải đứng chờ theo cho tới khi việc kia xong ([`DriveOperations.h`, dòng 11-15](../memory-order/code/dtk/DriveOperations.h#L11-L15)).

**Cách làm.** FD-8142 đưa việc đánh dấu, yêu cầu dừng và chờ vào một `Registry` riêng:

- **Khóa lá.** `Registry` có mutex và condition variable của riêng nó, không biết gì về các khóa của `FlashManager` ([dòng 135-137](../memory-order/code/dtk/DriveOperations.h#L135-L137)). `End()` chỉ lấy đúng mutex đó rồi notify ([dòng 122-133](../memory-order/code/dtk/DriveOperations.h#L122-L133)). Thread chờ dù đang giữ `_mUsbProcess` cũng không thể khép một vòng chờ với thread đang kết thúc, vì thread kia không bao giờ cần `_mUsbProcess` để kết thúc. Comment ở [dòng 20-21](../memory-order/code/dtk/DriveOperations.h#L20-L21) nói đúng điều đó.
- **RAII.** Việc đang chạy giữ một `Scope`, và destructor của nó gọi `Release()` ở mọi đường thoát ([dòng 54-69](../memory-order/code/dtk/DriveOperations.h#L54-L69)).
- **Yêu cầu dừng trước khi chờ.** `RequestCancel()` bật cờ của việc đang chạy, và việc đó kiểm `Cancelled()` giữa các bước của nó ([dòng 17-19](../memory-order/code/dtk/DriveOperations.h#L17-L19), [dòng 93-102](../memory-order/code/dtk/DriveOperations.h#L93-L102)). Nhờ vậy lần chờ sau đó ngắn.
- **Chờ đúng việc mình đã yêu cầu dừng.** `WaitReleased()` chờ trên condition variable tới khi cờ `released` của đúng ticket đó bật ([dòng 104-113](../memory-order/code/dtk/DriveOperations.h#L104-L113)). Nó không nhầm khi ổ đã bị một việc khác lấy lại. Cờ yêu cầu dừng là một atomic đọc bằng `relaxed` (mục 6.1 của [note `relaxed`](../memory-order/types/relaxed/relaxed.md)).

`FlashManager` gọi `RequestCancel()` rồi `WaitReleased()` ngay trong lúc giữ `_mUsbProcess` ([`FlashManager.cpp`, dòng 799-802](../atomic/code/dtk/FlashManager.cpp#L799-L802)). Khóa đó được lấy ở [dòng 765-767](../atomic/code/dtk/FlashManager.cpp#L765-L767) và chỉ unlock ở [dòng 814-816](../atomic/code/dtk/FlashManager.cpp#L814-L816). Việc chờ không thể thành deadlock nhờ khóa lá, và ngắn vì việc kia đã được yêu cầu dừng, kể cả lần gửi report đang chạy dở ([dòng 792-798](../atomic/code/dtk/FlashManager.cpp#L792-L798)).

### 11.2. Chờ hai lượt tải engine dừng hẳn

**Bài toán.** DTK tải gói engine cho Linux và cho Windows song song, mỗi loại một thread ([`OnlineUpdater.cpp`, dòng 692-701](code/dtk/OnlineUpdater.cpp#L692-L701)). Lượt Linux chạy 10 worker ([dòng 374](code/dtk/OnlineUpdater.cpp#L374)), lượt Windows chạy 3 ([dòng 502](code/dtk/OnlineUpdater.cpp#L502)). Ở chế độ kiosk, khi ổ bị rút giữa chừng, `FlashManager` phải dừng cả hai lượt tải và chờ chúng thoát hẳn, rồi mới đặt lại trạng thái của ổ ([`FlashManager.cpp`, dòng 786-789](../atomic/code/dtk/FlashManager.cpp#L786-L789)).

**Cách làm.** Mỗi lượt tải giữ mutex của mình từ đầu tới cuối, và người chờ chỉ cần lấy được cả hai mutex:

- `DownloadLinuxEnginePackages()` lấy `_mlinux` ở dòng đầu tiên ([dòng 370](code/dtk/OnlineUpdater.cpp#L370)), `DownloadWindowsEnginePackages()` lấy `_mwindows` ([dòng 473](code/dtk/OnlineUpdater.cpp#L473)). Hai mutex được khai báo ở [`OnlineUpdater.h`, dòng 157-158](code/dtk/OnlineUpdater.h#L157-L158).
- `StopDownload()` chỉ bật cờ atomic `_stopDownload` ([dòng 209-211](code/dtk/OnlineUpdater.cpp#L209-L211)). Worker kiểm cờ trước mỗi gói ([dòng 380](code/dtk/OnlineUpdater.cpp#L380), [dòng 388](code/dtk/OnlineUpdater.cpp#L388)), và callback tiến độ của curl hủy luồng tải đang chạy trong vài chục mili giây ([dòng 33-45](code/dtk/OnlineUpdater.cpp#L33-L45)).
- `WaitDownload()` lấy cả hai mutex bằng một `std::scoped_lock` rồi unlock ngay ([dòng 212-214](code/dtk/OnlineUpdater.cpp#L212-L214)). Nó chỉ trả về khi không lượt tải nào còn giữ mutex của mình. `std::scoped_lock` dùng thuật toán của `std::lock` ở mục 5, nên thứ tự hai lượt tải kết thúc không quan trọng.

`FlashManager` gọi `WaitDownload()` trong lúc giữ `_mUsbProcess` ([dòng 765-767](../atomic/code/dtk/FlashManager.cpp#L765-L767) và [dòng 786-787](../atomic/code/dtk/FlashManager.cpp#L786-L787)). Việc chờ này không thể thành deadlock: `OnlineUpdater` không gọi vào `FlashManager`, nên hai lượt tải không bao giờ cần `_mUsbProcess`. Trên Windows, hai mutex là `SRWLOCK` (mục 9), nên thread chờ ngủ cho tới khi lượt tải unlock.

## 12. Sai lầm thường gặp

- **Nghĩ mutex bảo vệ dữ liệu.** Nó chỉ bảo vệ những đoạn code chịu lock nó. Một chỗ quên lock là data race (mục 1, mục 2).
- **Nghĩ mutex chỉ để "mỗi lúc một thread".** Nó còn bảo đảm thread sau thấy thứ thread trước đã ghi, nhờ `acquire` và `release` (mục 2).
- **Nghĩ mutex giữ thứ tự đến.** Thread đến trước chưa chắc vào trước. Cần thứ tự thì dùng một hàng FIFO (mục 3.6, mục 10.2).
- **Nghĩ lock luôn tốn một system call.** Không tranh chấp thì lock là một `lock cmpxchg`, unlock là một `xchg`, cả cặp khoảng 11-15 ns (mục 3).
- **Đếm syscall của code đang tranh chấp bằng strace.** strace làm chương trình chạy khác, và số lời gọi futex giảm cả trăm lần (mục 3.2).
- **Gọi `lock()` và `unlock()` bằng tay.** Exception hay return sớm ở giữa là mutex bị giữ mãi. Dùng `std::lock_guard` (mục 4).
- **Lấy nhiều mutex theo thứ tự khác nhau ở những chỗ khác nhau.** Đó là chờ vòng tròn. Dùng `std::scoped_lock`, hoặc một thứ tự cố định (mục 5).
- **Chạy thử không treo nên nghĩ không có deadlock.** Deadlock chỉ lộ khi thời điểm khớp. Dùng ThreadSanitizer (mục 5).
- **Chờ một việc trong lúc giữ khóa mà việc đó cần chính khóa này để kết thúc.** Đó là giữ và chờ. Để việc kia báo xong qua một khóa lá (mục 11.1).
- **Gọi callback hay code lạ trong lúc giữ khóa.** Callback có thể quay lại lấy chính khóa đó (mục 5).
- **Làm việc nặng trong critical section.** Cùng một việc chậm hơn khoảng 11 lần (mục 6.1), và pool 10 worker của mdproxy từng chạy như một (mục 10.1).
- **Nghĩ thêm thread là nhanh hơn.** Khi mọi thread tranh một mutex, 22 thread làm được ít việc hơn 1 thread (mục 3.5).
- **Nghĩ `std::shared_mutex` luôn nhanh hơn `std::mutex` khi đọc nhiều.** Với critical section ngắn, nó có thể chậm hơn (mục 8, note đọc-ghi).
- **Lock lại mutex mình đang giữ.** Với `std::mutex` là undefined behavior, trên glibc thì treo (mục 2, mục 3.3).
- **Benchmark mutex trong process chưa tạo thread nào.** Số đo chỉ phản ánh lối tắt ghi thường, chưa bằng một nửa số thật (mục 3.4).
- **Busy waiting bằng `while (!m.try_lock()) {}`.** Tốn trọn một CPU suốt lúc chờ (mục 6.2).
- **Bỏ một yêu cầu khi `try_lock()` thất bại mà không kiểm lại sau khi unlock.** Yêu cầu đến sau lần kiểm cuối bị mất (mục 10.3).
- **Coi `try_lock()` thất bại là tín hiệu về dữ liệu.** Không lần unlock nào đồng bộ hóa với lần thử thất bại (mục 6.2).

## 13. Tóm tắt nhanh (cheat sheet)

- **Mutex là loại trừ lẫn nhau cộng với nhìn thấy thứ đã ghi**, kèm luật "thread lock thì thread đó unlock" mà mutex thường không kiểm tra. Không hứa công bằng, không giữ thứ tự, không tự bảo vệ dữ liệu.
- **Trên Linux, mutex thường là một futex word ba trạng thái**: 0 tự do, 1 bị giữ, 2 bị giữ và có thể có người chờ. Lock là CAS với `acquire`, unlock là exchange với `release`.
- **Chỉ vào kernel khi phải chờ hay phải đánh thức.** Không có trạng thái 2 thì mọi unlock đều phải gọi kernel.
- **Không tranh chấp: khoảng 11-15 ns, không syscall.** Có tranh chấp: cache line của futex word chạy giữa các core, và tổng lượng việc còn ít hơn một thread.
- **Luôn dùng RAII**: `std::lock_guard` mặc định, `std::unique_lock` khi cần linh hoạt hay dùng với condition variable, `std::scoped_lock` khi khóa nhiều mutex.
- **Deadlock cần đủ bốn điều kiện Coffman.** Phá giữ và chờ bằng `std::scoped_lock` hay khóa lá, phá chờ vòng tròn bằng thứ tự khóa cố định.
- **Bắt deadlock**: gdb `thread apply all bt` khi đã treo, ThreadSanitizer khi chưa treo.
- **Critical section càng ngắn càng tốt**: việc nặng làm ngoài khóa, callback gọi sau khi unlock.
- **Không có handoff**: thread vừa unlock lấy lại mutex trước thread đang chờ trong 998-1000 trên 1000 lần thử (mục 3.6).
- **`try_lock()`**: một lần CAS, `false` khi bận, đừng dùng để busy waiting. Bỏ lượt mà không mất yêu cầu thì bật cờ rồi mới thử, và kiểm lại cờ sau khi unlock (mục 6.2, mục 10.3).
- **Có 11 loại mutex** (mục 7). `std::mutex` không đặt được thuộc tính, cần thuộc tính POSIX thì gọi thẳng pthread.

## 14. Nguồn tham khảo

- cppreference: [`std::mutex`](https://en.cppreference.com/w/cpp/thread/mutex), [`std::lock_guard`](https://en.cppreference.com/w/cpp/thread/lock_guard), [`std::unique_lock`](https://en.cppreference.com/w/cpp/thread/unique_lock), [`std::scoped_lock`](https://en.cppreference.com/w/cpp/thread/scoped_lock), [`std::lock`](https://en.cppreference.com/w/cpp/thread/lock), [`std::mutex::try_lock`](https://en.cppreference.com/w/cpp/thread/mutex/try_lock), [`std::condition_variable`](https://en.cppreference.com/w/cpp/thread/condition_variable).
- POSIX: [`pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) (chính sách lập lịch, `EBUSY` của trylock), [XBD 4.12 Memory Synchronization](https://pubs.opengroup.org/onlinepubs/9699919799/basedefs/V1_chap04.html#tag_04_12) (khi hàm trả lỗi).
- Bản nháp chuẩn C++: [[thread.mutex.requirements]](https://eel.is/c++draft/thread.mutex.requirements) (`unlock` đồng bộ hóa với lần `lock` sau trên cùng mutex), [[thread.mutex.requirements.mutex]](https://eel.is/c++draft/thread.mutex.requirements.mutex) và [[thread.mutex.class]](https://eel.is/c++draft/thread.mutex.class) (điều kiện tiên quyết, thất bại giả của `try_lock()`).
- Linux man-pages: [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html), [`futex(7)`](https://man7.org/linux/man-pages/man7/futex.7.html), [`pthread_mutex_lock(3p)`](https://man7.org/linux/man-pages/man3/pthread_mutex_lock.3p.html).
- glibc 2.35: [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L26-L158) (ba trạng thái, `__lll_lock`, `__lll_unlock`), [`nptl/lowlevellock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L39-L51) (`__lll_lock_wait`), [`nptl/pthread_mutex_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L34-L49) và [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L33-L44) (đường một thread), [`pthread_mutex_unlock.c`, dòng 57-72](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L72) (unlock không kiểm chủ), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L81) (một lần CAS), [`sysdeps/x86/nptl/bits/pthreadtypes-arch.h`, dòng 23-25](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/pthreadtypes-arch.h#L23-L25) (`pthread_mutex_t` 40 byte trên x86-64).
- GCC 11.4, libstdc++: [`include/std/mutex`, dòng 589-605](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L589-L605) (`std::lock`), [`include/bits/std_mutex.h`, dòng 56-63](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L56-L63) (`std::mutex` chỉ chứa một `__gthread_mutex_t`), [`libgcc/gthr-posix.h`, dòng 50](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L50) (`__gthread_mutex_t` là `pthread_mutex_t`).
- Ulrich Drepper, [*Futexes Are Tricky*](https://www.akkadia.org/drepper/futex.pdf) (vì sao cần trạng thái thứ ba, và các cách dựng mutex trên futex).
- E. G. Coffman, M. Elphick, A. Shoshani, [*System Deadlocks*](https://doi.org/10.1145/356586.356588), ACM Computing Surveys, 1971 (bốn điều kiện của deadlock).
- Microsoft: [Critical Section Objects](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects), [Slim Reader/Writer (SRW) Locks](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks), [Mutex Objects](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects) (mutex bị bỏ rơi), [`WaitForSingleObject`](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject) (`WAIT_ABANDONED`).
- MSVC STL vs-2022-17.14: [`stl/inc/mutex`, dòng 35-55](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L35-L55), [`stl/src/mutex.cpp`, dòng 76-147](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L76-L147), [issue #4730](https://github.com/microsoft/STL/issues/4730). Chromium 155.0.8059.39: [`base/synchronization/lock_impl.h`, dòng 121-129](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl.h#L121-L129). MariaDB 10.11.6: [`mysys/my_winthread.c`, dòng 33-52](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/my_winthread.c#L33-L52). LLVM 23.1.3: [`llvm/lib/Support/Windows/Signals.inc`, dòng 839-866](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/llvm/lib/Support/Windows/Signals.inc#L839-L866).
- Chromium 155.0.8059.39, `AutoUnlock`: [`base/android/pre_freeze_background_memory_trimmer.cc`, dòng 361-398](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.cc#L361-L398) và [`pre_freeze_background_memory_trimmer.h`, dòng 257-259](https://github.com/chromium/chromium/blob/155.0.8059.39/base/android/pre_freeze_background_memory_trimmer.h#L257-L259), [`base/synchronization/lock.h`, dòng 166-168](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock.h#L166-L168), [`lock.cc`, dòng 118-126](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock.cc#L118-L126), [`lock_impl_posix.cc`, dòng 107-129](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L107-L129).
- CPython 3.14.8: [`Python/ceval_gil.c`, dòng 15-50](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L15-L50) (cách GIL chạy), [`drop_gil`, dòng 251-274](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L251-L274), [`take_gil`, dòng 321-392](https://github.com/python/cpython/blob/v3.14.8/Python/ceval_gil.c#L321-L392), [`Include/internal/pycore_gil.h`, dòng 17-20](https://github.com/python/cpython/blob/v3.14.8/Include/internal/pycore_gil.h#L17-L20), [`Python/condvar.h`, dòng 57](https://github.com/python/cpython/blob/v3.14.8/Python/condvar.h#L57).
- MDD: submodule `mdd-drive-backend` commit `66ecb5ef`: `MsgServer.h` (chép ở [`../atomic/code/mdd/`](../atomic/code/mdd/)), `SerialExecutor.h`, `settings/settings_v2.h`, `TransferFiles/MediaMonitoring.h`, `MddCoreApi/TransferApi_impl.h` (chép ở [`code/mdd/`](code/mdd/)). Submodule `xplat` commit `ef72e483`: `client/infection/TaskProcessor.cpp` (chép ở [`../atomic/code/mdd/`](../atomic/code/mdd/)).
- DTK, repo `mdd-drive-toolkit` commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/OnlineUpdater.cpp` và `OnlineUpdater.h` (chép ở [`code/dtk/`](code/dtk/)), `DriveOperations.h` (chép ở [`../memory-order/code/dtk/`](../memory-order/code/dtk/)), `FlashManager.cpp` (chép ở [`../atomic/code/dtk/`](../atomic/code/dtk/)). Trong bản chép của `OnlineUpdater.cpp`, đường dẫn mạng nội bộ và mật khẩu trong đoạn code đã comment ở dòng 180, 182 và 220 đã được che.
