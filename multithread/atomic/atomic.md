# Atomic

> Note này đọc sau [thread.md](../thread/thread.md) và [mutex.md](../mutex/mutex.md). Điều đáng ngạc nhiên nhất: bản thân lệnh atomic rẻ, khoảng 4 ns. Thứ đắt là nhiều core cùng ghi vào một cache line. Bốn thread ghi bốn biến khác nhau nhưng nằm chung một cache line chậm y như bốn thread ghi chung một biến.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), libatomic của GCC `12.3`, CPU Intel Core Ultra 7 165H (6 P-core, 10 E-core, cache line 64 byte). Thread trong các phép đo thời gian được ghim vào P-core. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**Atomic** (phép toán nguyên tử, atomic operation) là phép toán mà thread khác chỉ thấy ở hai trạng thái: chưa làm, hoặc đã làm xong. Không thread nào thấy nó làm dở. Trong C++, `std::atomic<T>` cho một biến kiểu `T` các phép đọc, ghi, đổi giá trị và cộng dồn như vậy.

> Atomic chỉ giữ đúng cho một biến. Nhiều biến phải đổi cùng nhau thì dùng mutex. Còn thứ tự giữa biến atomic và các biến khác là chủ đề của [memory-order.md](../memory-order/memory-order.md).

Ba điều quan trọng nhất:

- **Là gì**: `load()`, `store()`, `exchange()`, `compare_exchange_weak()`, `fetch_add()` trên `std::atomic<T>`, mỗi phép là một bước không chia được. Trên x86, đọc biến không quá 8 byte là một lệnh `mov`, còn phép đọc rồi ghi là một lệnh có tiền tố `lock` (mục 3).
- **Để làm gì**: chia sẻ một biến giữa các thread mà không cần mutex. Ví dụ bộ đếm, cờ dừng, số thứ tự, bộ đếm tham chiếu, hay con trỏ tới dữ liệu dùng chung.
- **Vì sao phải hiểu kỹ**: `++count` trên `int` thường làm mất cập nhật, `volatile` không sửa được, và vòng lặp chờ một cờ thường có thể không bao giờ dừng (mục 2). Atomic chỉ rẻ khi không có nhiều core cùng ghi một cache line (mục 5).

## 2. Biến thường giữa nhiều thread

Biến thường mà nhiều thread cùng đọc ghi hỏng theo hai cách. Phép `++` trên nó gồm ba bước, nên thread này ghi đè kết quả của thread kia (mục 2.1). Compiler còn tối ưu nó như thể chỉ có một thread, nên thread khác có thể không bao giờ thấy một lần ghi nào (mục 2.2). `std::atomic` sửa được cả hai.

### 2.1. Cập nhật bị mất

`++count` gồm ba bước: đọc giá trị, cộng 1 trong thanh ghi, rồi ghi lại. Thread khác có thể chạy xen vào giữa các bước đó:

<p align="center">
  <img src="images/lost_update.svg" alt="Hai thread cùng đọc 5, cùng tính ra 6, cùng ghi 6: một lần cộng bị mất">
</p>

Hai thread cùng đọc được 5, cùng tính ra 6, rồi cùng ghi 6. Một lần cộng mất hẳn mà không có lỗi nào báo ra. C++ gọi tình huống này là data race: hai thread cùng truy cập một biến thường, ít nhất một bên ghi, và không có gì đồng bộ hai bên. Data race là undefined behavior ([cppreference](https://en.cppreference.com/w/cpp/language/multithread)).

Chương trình dưới đây cho bốn thread, mỗi thread cộng một triệu lần vào cùng một biến:

<details>
<summary>Code</summary>

```cpp
// Four threads each add 1 to a shared counter a million times. ++ on an int is
// a load, an add and a store, and another thread can run between those steps,
// so updates get lost. volatile does not help. std::atomic<int>::fetch_add does
// the three steps as one indivisible operation.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lost_update.cpp -o /tmp/lost_update && /tmp/lost_update

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

constexpr int threads = 4;
constexpr int per_thread = 1000000;

static int plain_count;
static volatile int volatile_count;
static std::atomic<int> atomic_count;

template <typename F>
static void run(F add) {
    std::atomic<int> ready{0};
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&] {
            ready.fetch_add(1);
            while (ready.load() < threads) {
            }
            for (int j = 0; j < per_thread; ++j)
                add();
        });
    for (auto& t : pool)
        t.join();
}

int main() {
    run([] { ++plain_count; });
    run([] { volatile_count = volatile_count + 1; });
    run([] { atomic_count.fetch_add(1); });
    std::printf("plain int:    %8d of %d\n", plain_count, threads * per_thread);
    std::printf("volatile int: %8d of %d\n", volatile_count, threads * per_thread);
    std::printf("atomic int:   %8d of %d\n", atomic_count.load(), threads * per_thread);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lost_update.cpp -o /tmp/lost_update && /tmp/lost_update
# -> plain int:     2000000 of 4000000
# -> volatile int:  1779114 of 4000000
# -> atomic int:    4000000 of 4000000
```

</details>

- **`int` thường thường ra đúng, và đó mới là chỗ nguy hiểm.** GCC gộp một triệu lần `++` thành một lệnh `addl $0xf4240` (cộng 1000000) không có `lock`, một phép tối ưu ở mục 2.2. Bốn thread chỉ đè nhau khi các lệnh cộng này chạy trùng lúc. Qua bốn lần chạy, ba lần ra đủ 4000000, một lần mất trọn hai triệu.
- **`volatile` không giúp.** `volatile` bắt compiler giữ từng lần đọc ghi, nên mỗi `++` là ba bước riêng, và 55 tới 75% số lần cộng bị mất qua bốn lần chạy. `volatile` dành cho signal handler và thanh ghi phần cứng, không dành cho việc trao đổi giữa các thread ([cppreference](https://en.cppreference.com/w/cpp/language/cv)).
- **`std::atomic<int>` luôn đúng.** `fetch_add()` làm cả ba bước trong một lệnh.

### 2.2. Compiler và biến thường

Compiler cố bớt số lần chạm vào bộ nhớ, vì tính trên thanh ghi nhanh hơn đọc ghi bộ nhớ nhiều lần. Bảng dưới đây là ba phép tối ưu mà compiler làm hằng ngày ở `-O2`. Nếu chỉ có một thread, kết quả không đổi. Nếu có thread khác cùng đọc ghi biến đó, thread kia thấy một chuyện khác hẳn:

<div align="center">

| Phép tối ưu | Code viết | Compiler thực hiện như | Thread khác thấy |
|:---|:---|:---|:---|
| Giữ biến trong thanh ghi | `for (...) sum += a[i];` | Đọc `sum` một lần, cộng trong thanh ghi, ghi `sum` một lần ở cuối | `sum` đứng yên suốt vòng lặp, rồi nhảy thẳng lên giá trị cuối |
| Đưa lần đọc ra khỏi vòng lặp | `while (!stop) ++work;` | Đọc `stop` một lần trước vòng lặp | Bật `stop` cũng không dừng được vòng lặp |
| Xóa vòng lặp không làm gì | `while (!stop) {}` | Xóa luôn vòng lặp | Hàm thoát ngay, không chờ `stop` |

</div>

Chương trình dưới đây đo xem phép đầu tiên giúp nhanh hơn bao nhiêu. Cùng một vòng lặp cộng 100 triệu số vào ba biến. Biến thứ nhất là biến global thường, compiler được giữ nó trong thanh ghi. Biến thứ hai là `volatile`, phải đọc và ghi bộ nhớ mỗi vòng. Biến thứ ba là atomic, đọc rồi ghi bằng `relaxed`:

<details>
<summary>Code</summary>

```cpp
// Why compilers keep values in registers. The same loop adds 100 million ints
// into three accumulators: a plain global the compiler may keep in a register
// for the whole loop, a volatile global it must load and store on every pass,
// and a relaxed atomic, which also goes through memory on every pass.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra register_vs_memory.cpp -o /tmp/register_vs_memory && /tmp/register_vs_memory

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>

constexpr int size = 4096;
constexpr int passes = 25000;

static int data[size];
static long plain_sum;
static volatile long volatile_sum;
static std::atomic<long> atomic_sum;

template <typename F>
static void run(const char* name, F add) {
    auto t0 = std::chrono::steady_clock::now();
    for (int p = 0; p < passes; ++p)
        for (int i = 0; i < size; ++i)
            add(data[i]);
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-34s %5.2f ns per add\n", name, ns / (double(passes) * size));
}

int main() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    for (int i = 0; i < size; ++i)
        data[i] = i & 7;
    run("plain global, kept in a register:", [](int v) { plain_sum += v; });
    run("volatile global, memory each time:", [](int v) { volatile_sum = volatile_sum + v; });
    run("relaxed atomic load, then store:", [](int v) {
        atomic_sum.store(atomic_sum.load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
    });
    std::printf("sums: %ld %ld %ld\n", plain_sum, static_cast<long>(volatile_sum), atomic_sum.load());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra register_vs_memory.cpp -o /tmp/register_vs_memory && /tmp/register_vs_memory
# -> plain global, kept in a register:   0.22 ns per add
# -> volatile global, memory each time:  1.53 ns per add
# -> relaxed atomic load, then store:    1.53 ns per add
# -> sums: 358400000 358400000 358400000
objdump -d --no-show-raw-insn -C /tmp/register_vs_memory | grep plain_sum
# ->     1162:       mov    0x2ee7(%rip),%rdx        # 4050 <plain_sum>
# ->     1194:       mov    %rdx,0x2eb5(%rip)        # 4050 <plain_sum>
# ->     12c0:       mov    0x2d89(%rip),%rdx        # 4050 <plain_sum>
```

</details>

Qua năm lần chạy, biến giữ trong thanh ghi tốn 0.21 tới 0.22 ns mỗi lần cộng. Hai biến phải đi qua bộ nhớ tốn 1.52 tới 1.55 ns, chậm gấp khoảng bảy lần. Dòng objdump cho thấy lý do: với 100 triệu lần cộng, `plain_sum` chỉ được đọc một lần trước vòng lặp và ghi một lần sau vòng lặp. Lần đọc thứ ba là để in kết quả.

Compiler được phép làm vậy nhờ hai quy tắc của chuẩn:

- **Quy tắc as-if.** Compiler được viết lại code tùy ý, miễn những gì chương trình làm ra bên ngoài vẫn như cũ: output in ra, dữ liệu ghi xuống file, và các lần đọc ghi `volatile`.
- **Data race là undefined behavior** (mục 2.1). Vì vậy compiler được giả định không thread nào khác đụng tới một biến thường trong lúc code của nó đang chạy. Chuẩn còn cho phép giả định rằng một vòng lặp không đọc ghi atomic, `volatile` hay I/O nào rồi sẽ kết thúc ([forward progress](https://en.cppreference.com/w/cpp/language/multithread#Forward_progress)).

Hàng thứ hai và thứ ba của bảng chính là lỗi của vòng lặp chờ cờ viết bằng biến thường. Chương trình dưới đây cho một thread quay vòng chờ cờ dừng, còn thread chính bật cờ ở mốc 100 ms:

<details>
<summary>Code</summary>

```cpp
// A stop flag read in a loop, set by another thread at 100 ms. With a plain
// bool the compiler assumes no other thread touches the flag: it deletes an
// empty loop outright, and in a loop that does work it reads the flag once.
// A relaxed atomic load is re-read on every pass.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread hoisted_flag.cpp -o /tmp/hoisted_flag && /tmp/hoisted_flag

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using clk = std::chrono::steady_clock;

static std::atomic<bool> atomic_stop{false};
static bool plain_stop_empty = false;
static bool plain_stop_work = false;
static long work;

static clk::time_point t0;
static std::atomic<long> left_at{-1};

static long ms_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
}

__attribute__((noinline)) static void spin_atomic() {
    while (!atomic_stop.load(std::memory_order_relaxed)) {
    }
}

__attribute__((noinline)) static void spin_plain_empty() {
    while (!plain_stop_empty) {
    }
}

__attribute__((noinline)) static void spin_plain_work() {
    while (!plain_stop_work) {
        ++work;
    }
}

template <typename Spin, typename Stop>
static void run(const char* name, Spin spin, Stop stop) {
    left_at = -1;
    t0 = clk::now();
    std::thread([spin] { spin(); left_at = ms_now(); }).detach();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stop();
    for (int i = 0; i < 100 && left_at.load() < 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (left_at.load() >= 0)
        std::printf("%-22s left the loop at %4ld ms, the flag was set at 100 ms\n", name, left_at.load());
    else
        std::printf("%-22s still in the loop at %ld ms, the flag was set at 100 ms\n", name, ms_now());
}

int main() {
    run("atomic, empty loop:", spin_atomic, [] { atomic_stop.store(true, std::memory_order_relaxed); });
    run("plain, empty loop:", spin_plain_empty, [] { plain_stop_empty = true; });
    run("plain, loop with work:", spin_plain_work, [] { plain_stop_work = true; });
    std::fflush(stdout);
    std::_Exit(0);  // a loop above may never return
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread hoisted_flag.cpp -o /tmp/hoisted_flag && /tmp/hoisted_flag
# -> atomic, empty loop:    left the loop at  100 ms, the flag was set at 100 ms
# -> plain, empty loop:     left the loop at    0 ms, the flag was set at 100 ms
# -> plain, loop with work: still in the loop at 1107 ms, the flag was set at 100 ms
```

</details>

Mã máy GCC sinh ra giải thích cả ba kết quả:

<div align="center">

| Vòng lặp | Mã máy | Kết quả |
|:---|:---|:---|
| `while (!atomic_stop.load(relaxed))` | `movzbl`, `test`, `je` về đầu vòng | Đọc lại cờ mỗi vòng, thoát đúng lúc |
| `while (!plain_stop_empty)` | Chỉ còn `ret` | Vòng lặp bị xóa, hàm thoát trước cả khi cờ được bật |
| `while (!plain_stop_work) ++work;` | `cmpb` một lần, rồi `jmp` vào chính nó | Đọc cờ một lần, rồi quay mãi |

</div>

Cả hai kiểu sai đều hợp lệ theo chuẩn, vì chương trình có data race trên cờ. Biến atomic sửa được cả hai, kể cả với `relaxed`. Vòng lặp có đọc atomic không thuộc loại vòng lặp mà compiler được giả định sẽ kết thúc, nên compiler không xóa được nó. Chuẩn còn khuyến nghị lần ghi atomic hiện ra với các lần đọc sau một khoảng thời gian hợp lý ([atomics.order]/13 trong [bản nháp chuẩn](https://eel.is/c++draft/atomics.order#13)). Vì vậy compiler đọc lại cờ ở mỗi vòng, như GCC làm ở hàng đầu của bảng trên.

Ba phép tối ưu ở đầu mục đều là chuyện của một biến. Compiler còn được đổi chỗ lần đọc ghi tới hai biến khác nhau, ví dụ ghi cờ trước khi ghi dữ liệu mà cờ báo hiệu. Atomic với `relaxed` không ngăn được chuyện đó. Phải dùng memory order mạnh hơn, như `release` (mục 2.1 của [memory-order.md](../memory-order/memory-order.md)).

## 3. Phần cứng làm phép toán nguyên tử

### 3.1. Đọc và ghi một biến

Trên x86-64, đọc hay ghi một biến không quá 8 byte, đặt đúng căn lề (aligned), vốn đã nguyên tử. CPU không bao giờ để thread khác thấy nửa giá trị cũ, nửa giá trị mới (Intel SDM, phần Guaranteed Atomic Operations). Vì vậy `load()` của `std::atomic<int>` chỉ là một lệnh `mov`, như đọc biến thường. Phần atomic thêm vào nằm ở compiler: lần đọc ghi đó phải đi tới bộ nhớ, không bị tách làm nhiều phần, và không bị đưa ra khỏi vòng lặp (mục 2.2).

### 3.2. Đọc, sửa và ghi trong một lệnh

Phép đọc rồi ghi (read-modify-write) như `fetch_add()` cần thêm một điều kiện: không core nào được chen vào giữa lúc đọc và lúc ghi. x86 có điều kiện đó nhờ tiền tố `lock` (mục 3.3).

Đoạn code dưới đây cho thấy GCC dịch từng phép ra lệnh nào:

<details>
<summary>Code</summary>

```cpp
// What atomic read-modify-write operations compile to on x86-64.
// Compile only, then disassemble:
//   g++ -std=c++17 -O2 -c rmw_codegen.cpp && objdump -d --no-show-raw-insn -C rmw_codegen.o

#include <atomic>

std::atomic<int> a;

int load() { return a.load(); }
void store(int v) { a.store(v); }
int fetch_add_used() { return a.fetch_add(1); }
void fetch_add_unused() { a.fetch_add(1); }
int exchange(int v) { return a.exchange(v); }
bool cas(int expected, int desired) { return a.compare_exchange_strong(expected, desired); }
void fetch_or_unused(int v) { a.fetch_or(v); }
int fetch_or_used(int v) { return a.fetch_or(v); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c rmw_codegen.cpp && objdump -d --no-show-raw-insn -C rmw_codegen.o
# -> rmw_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load()>:
# ->    0:   endbr64
# ->    4:   mov    0x0(%rip),%eax        # a <load()+0xa>
# ->    a:   ret
# ->    b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000010 <store(int)>:
# ->   10:   endbr64
# ->   14:   xchg   %edi,0x0(%rip)        # 1a <store(int)+0xa>
# ->   1a:   ret
# ->   1b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000020 <fetch_add_used()>:
# ->   20:   endbr64
# ->   24:   mov    $0x1,%eax
# ->   29:   lock xadd %eax,0x0(%rip)        # 31 <fetch_add_used()+0x11>
# ->   31:   ret
# ->   32:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   3d:   nopl   (%rax)
# ->
# -> 0000000000000040 <fetch_add_unused()>:
# ->   40:   endbr64
# ->   44:   lock addl $0x1,0x0(%rip)        # 4c <fetch_add_unused()+0xc>
# ->   4c:   ret
# ->   4d:   nopl   (%rax)
# ->
# -> 0000000000000050 <exchange(int)>:
# ->   50:   endbr64
# ->   54:   mov    %edi,%eax
# ->   56:   xchg   %eax,0x0(%rip)        # 5c <exchange(int)+0xc>
# ->   5c:   ret
# ->   5d:   nopl   (%rax)
# ->
# -> 0000000000000060 <cas(int, int)>:
# ->   60:   endbr64
# ->   64:   mov    %edi,%eax
# ->   66:   lock cmpxchg %esi,0x0(%rip)        # 6e <cas(int, int)+0xe>
# ->   6e:   sete   %al
# ->   71:   ret
# ->   72:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   7d:   nopl   (%rax)
# ->
# -> 0000000000000080 <fetch_or_unused(int)>:
# ->   80:   endbr64
# ->   84:   lock or %edi,0x0(%rip)        # 8b <fetch_or_unused(int)+0xb>
# ->   8b:   ret
# ->   8c:   nopl   0x0(%rax)
# ->
# -> 0000000000000090 <fetch_or_used(int)>:
# ->   90:   endbr64
# ->   94:   mov    0x0(%rip),%eax        # 9a <fetch_or_used(int)+0xa>
# ->   9a:   mov    %eax,%edx
# ->   9c:   mov    %eax,%r8d
# ->   9f:   or     %edi,%edx
# ->   a1:   lock cmpxchg %edx,0x0(%rip)        # a9 <fetch_or_used(int)+0x19>
# ->   a9:   jne    9a <fetch_or_used(int)+0xa>
# ->   ab:   mov    %r8d,%eax
# ->   ae:   ret
```

</details>

<div align="center">

| Phép trên `std::atomic<int>` | Lệnh x86-64 |
|:---|:---|
| `load()` | `mov` |
| `store(v)` | `xchg` |
| `fetch_add(1)`, có dùng kết quả | `lock xadd` |
| `fetch_add(1)`, bỏ kết quả | `lock addl` |
| `exchange(v)` | `xchg` |
| `compare_exchange_strong(e, d)` | `lock cmpxchg` |
| `fetch_or(v)`, bỏ kết quả | `lock or` |
| `fetch_or(v)`, có dùng kết quả | Vòng lặp `lock cmpxchg` |

</div>

- **`store()` là `xchg`, không phải `mov`.** Mặc định của mọi phép là `memory_order_seq_cst`, và trên x86 store `seq_cst` cần một lệnh có khóa (mục 4 của [memory-order.md](../memory-order/memory-order.md)).
- **Không có lệnh riêng thì thành vòng lặp.** x86 không có lệnh OR nào trả về giá trị cũ, nên `fetch_or()` có dùng kết quả thành vòng lặp compare-and-swap (mục 3 của [cas.md](cas/cas.md)).
- **ARM64 làm khác.** ARMv8.0 dùng cặp lệnh load-exclusive và store-exclusive (`LDXR`, `STXR`). Lệnh ghi chỉ thành công nếu không ai đụng tới địa chỉ đó từ lúc đọc, sai thì làm lại từ đầu. ARMv8.1 thêm các lệnh nguyên tử thật (LSE) như `LDADD` và `CAS`, và GCC có cờ `-moutline-atomics` để chọn một trong hai cách lúc chạy ([GCC](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html)).

### 3.3. Tiền tố `lock`

Cùng một lệnh `addl $1, (mem)`, bản có `lock` và bản không có khác nhau ở ba chỗ: có nguyên tử với core khác không, có chờ store buffer không, và tốn bao nhiêu.

**Không có `lock`.** Lệnh đọc, sửa, ghi trên bộ nhớ vẫn là một lệnh, nhưng trong core nó chạy thành ba bước: đọc ô nhớ, cộng, rồi ghi kết quả vào store buffer. Giữa lúc đọc và lúc ghi, core không giữ cache line chứa biến. Core khác lấy được line đó và ghi vào, nên một lần cộng bị mất. Interrupt thì không chen vào được, vì CPU chỉ xử lý interrupt giữa hai lệnh. Vậy lệnh không có `lock` chỉ nguyên tử với chính core đang chạy nó.

**Có `lock`.** Core lấy cache line về ở trạng thái độc quyền ngay từ bước đọc, rồi giữ line đó tới khi ghi xong. Core khác hỏi tới line đó trong lúc này phải chờ. Intel gọi cách này là cache locking (Intel SDM, phần Effects of a LOCK Operation on Internal Processor Caches). Cách các core giữ và chuyển cache line cho nhau là cache coherence, chủ đề của [mesi.md](../../memory/cache/coherence/mesi/mesi.md).

Chương trình dưới đây cho bốn thread cùng chạy lệnh `addl $1` trên một biến, mỗi thread một triệu lần, một lượt không có `lock` và một lượt có:

<details>
<summary>Code</summary>

```cpp
// The same x86 instruction, addl $1 on a shared int in memory, run a million
// times by each of four threads: once as it is, once with the lock prefix.
// Without lock the core loads, adds and stores in separate steps, and another
// core can write the int in between. With lock the core keeps the cache line
// for the whole instruction.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_prefix.cpp -o /tmp/lock_prefix && /tmp/lock_prefix

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

constexpr int threads = 4;
constexpr int per_thread = 1000000;

static int counter;

template <typename F>
static int run(F add) {
    counter = 0;
    std::atomic<int> ready{0};
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&] {
            ready.fetch_add(1);
            while (ready.load() < threads) {
            }
            for (int j = 0; j < per_thread; ++j)
                add();
        });
    for (auto& t : pool)
        t.join();
    return counter;
}

int main() {
    int plain = run([] { asm volatile("addl $1, %0" : "+m"(counter) : : "cc"); });
    int locked = run([] { asm volatile("lock addl $1, %0" : "+m"(counter) : : "cc"); });
    std::printf("addl:      %8d of %d\n", plain, threads * per_thread);
    std::printf("lock addl: %8d of %d\n", locked, threads * per_thread);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_prefix.cpp -o /tmp/lock_prefix && /tmp/lock_prefix
# -> addl:       1598281 of 4000000
# -> lock addl:  4000000 of 4000000
```

</details>

Không có `lock`, một nửa tới ba phần tư số lần cộng bị mất: qua sáu lần chạy, biến chỉ lên tới 1030058 tới 1960377. Có `lock` thì lần nào cũng đủ 4000000.

**`lock` còn là một rào bộ nhớ.** Lệnh có `lock` chờ store buffer xả hết xuống cache rồi mới chạy (Intel SDM, phần Strengthening or Weakening the Memory-Ordering Model). Không lần đọc hay ghi nào được đổi thứ tự qua nó (Intel SDM, phần Memory Ordering in P6 and More Recent Processor Families). Chương trình dưới đây chạy lại phép thử store buffer ở mục 2.2 của [memory-order.md](../memory-order/memory-order.md), với một lệnh chen giữa lần ghi và lần đọc của mỗi thread:

<details>
<summary>Code</summary>

```cpp
// The store buffer test from memory-order.md, with one instruction between
// each thread's store and load: none, addl $0 to the stack, or lock addl $0 to
// the stack. A locked instruction waits for the store buffer to drain, so only
// it stops both loads from reading 0.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_fence.cpp -o /tmp/lock_fence && /tmp/lock_fence

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstdio>
#include <thread>

enum class between { nothing, addl, lock_addl };

static std::atomic<int> x, y;
static std::atomic<int> round_no{0};
static std::atomic<int> finished{0};
static int r1, r2;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <between b>
static void middle() {
    if constexpr (b == between::addl)
        asm volatile("addl $0, (%%rsp)" : : : "memory", "cc");
    else if constexpr (b == between::lock_addl)
        asm volatile("lock addl $0, (%%rsp)" : : : "memory", "cc");
    else
        asm volatile("" : : : "memory");
}

template <between b>
static void side(std::atomic<int>& mine, std::atomic<int>& other, int& result, int rounds, int cpu) {
    pin(cpu);
    for (int i = 1; i <= rounds; ++i) {
        while (round_no.load(std::memory_order_acquire) != i) {
        }
        mine.store(1, std::memory_order_relaxed);
        middle<b>();
        result = other.load(std::memory_order_relaxed);
        finished.fetch_add(1, std::memory_order_acq_rel);
    }
}

template <between b>
static void run(const char* name, int rounds) {
    long both_zero = 0;
    std::thread a(side<b>, std::ref(x), std::ref(y), std::ref(r1), rounds, 1);
    std::thread c(side<b>, std::ref(y), std::ref(x), std::ref(r2), rounds, 3);
    pin(5);
    for (int i = 1; i <= rounds; ++i) {
        x.store(0, std::memory_order_relaxed);
        y.store(0, std::memory_order_relaxed);
        finished.store(0, std::memory_order_relaxed);
        round_no.store(i, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != 2) {
        }
        if (r1 == 0 && r2 == 0)
            ++both_zero;
    }
    a.join();
    c.join();
    round_no.store(0);
    std::printf("%-34s r1 == r2 == 0 in %6ld of %d rounds\n", name, both_zero, rounds);
}

int main() {
    const int rounds = 1000000;
    run<between::nothing>("nothing between store and load:", rounds);
    run<between::addl>("addl $0, (%rsp) between:", rounds);
    run<between::lock_addl>("lock addl $0, (%rsp) between:", rounds);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_fence.cpp -o /tmp/lock_fence && /tmp/lock_fence
# -> nothing between store and load:    r1 == r2 == 0 in    308 of 1000000 rounds
# -> addl $0, (%rsp) between:           r1 == r2 == 0 in    973 of 1000000 rounds
# -> lock addl $0, (%rsp) between:      r1 == r2 == 0 in      0 of 1000000 rounds
```

</details>

Qua bốn lần chạy, khi không có lệnh nào ở giữa, cả hai thread cùng đọc ra 0 từ 308 tới 19930 lần. Chen `addl` vào thì vẫn còn 349 tới 2990 lần, còn `lock addl` thì luôn là 0. `addl` cũng ghi vào bộ nhớ, nhưng không chờ store buffer, nên không chặn được. Đây là lý do GCC dịch fence `seq_cst` thành `lock orq $0x0,(%rsp)`, và store `seq_cst` thành `xchg`, một lệnh luôn có `lock` ngầm (note [`seq_cst`](../memory-order/types/seq_cst/seq_cst.md)).

**Giá của `lock`.** Chờ store buffer và giữ cache line đều tốn thời gian, kể cả khi không có core nào tranh chấp. Chương trình dưới đây đo một thread chạy một mình:

<details>
<summary>Code</summary>

```cpp
// What the lock prefix costs one thread with no contention: addl $1 to an int,
// the same with lock, and both again on an int that straddles two cache lines.
// A locked instruction on such an int is a split lock.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra lock_cost.cpp -o /tmp/lock_cost && /tmp/lock_cost

#include <pthread.h>
#include <sched.h>

#include <chrono>
#include <cstdio>

alignas(64) static char buffer[128];

template <typename F>
static void run(const char* name, F add, char* p, long n) {
    auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < n; ++i)
        add(p);
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-40s %9.1f ns per instruction\n", name, ns / n);
}

int main() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    auto plain = [](char* p) { asm volatile("addl $1, (%0)" : : "r"(p) : "memory", "cc"); };
    auto locked = [](char* p) { asm volatile("lock addl $1, (%0)" : : "r"(p) : "memory", "cc"); };
    run("addl, int inside one cache line:", plain, buffer, 100000000);
    run("lock addl, int inside one cache line:", locked, buffer, 100000000);
    run("addl, int across two cache lines:", plain, buffer + 62, 100000000);
    run("lock addl, int across two cache lines:", locked, buffer + 62, 1000);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra lock_cost.cpp -o /tmp/lock_cost && /tmp/lock_cost
# -> addl, int inside one cache line:               0.2 ns per instruction
# -> lock addl, int inside one cache line:          3.8 ns per instruction
# -> addl, int across two cache lines:              1.7 ns per instruction
# -> lock addl, int across two cache lines:    552509.6 ns per instruction
journalctl -k -o cat | grep split_lock | tail -1
# -> x86/split lock detection: #AC: lock_cost/387805 took a split_lock trap at address: 0x6048b68d4320
```

</details>

Qua bốn lần chạy, `addl` tốn 0.2 tới 0.3 ns, còn `lock addl` tốn 3.8 tới 3.9 ns, gấp hơn mười lần. Khi nhiều core cùng ghi một cache line, giá còn cao hơn nhiều (mục 5).

**Split lock.** Biến vắt qua hai cache line thì core không giữ gọn nó trong một line được. CPU phải khóa bus, chặn mọi core khác truy cập bộ nhớ. Tài liệu Linux ghi việc này thường chậm hơn phép atomic trong một cache line hàng nghìn chu kỳ, và kéo chậm cả hệ thống ([`buslock.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/arch/x86/buslock.rst#L16)). CPU mới báo split lock bằng exception `#AC`. Linux khi đó ghi log như dòng cuối ở output trên, bắt process ngủ 10 ms, và mỗi lúc chỉ cho một core chạy split lock ([`intel.c`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/kernel/cpu/intel.c#L1162)). Hình phạt này bật mặc định qua sysctl `kernel.split_lock_mitigate`. Trên máy đo, mỗi `lock addl` vắt qua hai cache line tốn trung bình hơn 0.5 ms, gấp hơn trăm nghìn lần bản nằm gọn trong một line. `addl` không có `lock` trên cùng biến đó chỉ tốn 1.7 tới 1.8 ns.

**Lệnh nhận `lock`.** Chỉ các lệnh đọc, sửa, ghi có đích là bộ nhớ: `add`, `adc`, `and`, `btc`, `btr`, `bts`, `cmpxchg`, `cmpxchg8b`, `cmpxchg16b`, `dec`, `inc`, `neg`, `not`, `or`, `sbb`, `sub`, `xor`, `xadd` và `xchg`. Gắn `lock` vào lệnh khác, như `mov`, thì CPU báo lệnh không hợp lệ (`#UD`). Riêng `xchg` với bộ nhớ luôn có `lock`, kể cả khi không ghi tiền tố (Intel SDM, phần Software Controlled Bus Locking).

**Khi nào không cần `lock`.** Biến chỉ một core đụng tới thì không cần. Linux đếm theo từng CPU bằng `this_cpu_inc(x)`, và trên x86 nó dịch ra đúng một lệnh `inc gs:[x]`, không có `lock`. Biến đó chỉ CPU hiện tại truy cập, còn interrupt không chen được vào giữa một lệnh, nên không cần trả giá của `lock` ([`this_cpu_ops.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/this_cpu_ops.rst#L24)).

### 3.4. Kiểu nào lock-free

`std::atomic<T>` nhận mọi kiểu `T` chép được bằng `memcpy`. Kiểu quá lớn cho một lệnh nguyên tử thì vẫn chạy, nhờ libatomic. Chương trình dưới đây hỏi từng kích thước có lock-free không, và đếm số lần libatomic khóa mutex cho 1000 lần đọc và 1000 lần ghi:

<details>
<summary>Code</summary>

```cpp
// Which std::atomic<T> sizes are lock-free with GCC on x86-64, and how many
// pthread_mutex_lock calls libatomic makes for 1000 loads and 1000 stores of
// each size. This program defines pthread_mutex_lock itself, so the calls from
// libatomic land here before they reach glibc.
//
// Build and run (sizes above 8 bytes need libatomic):
//   g++ -std=c++17 -O2 -Wall -Wextra lock_free.cpp -o /tmp/lock_free -latomic && /tmp/lock_free

#include <dlfcn.h>
#include <pthread.h>

#include <atomic>
#include <cstdio>

static unsigned long lock_calls;
static int (*real_lock)(pthread_mutex_t*);

extern "C" int pthread_mutex_lock(pthread_mutex_t* m) noexcept {
    if (!real_lock)
        real_lock = reinterpret_cast<int (*)(pthread_mutex_t*)>(dlsym(RTLD_NEXT, "pthread_mutex_lock"));
    ++lock_calls;
    return real_lock(m);
}

template <int n>
struct blob {
    char bytes[n];
};

template <int n>
static void show() {
    std::atomic<blob<n>> a{};
    lock_calls = 0;
    for (int i = 0; i < 1000; ++i)
        a.store(a.load());
    std::printf("%2d bytes: is_always_lock_free = %d, is_lock_free() = %d, mutex locks = %4lu\n", n,
                std::atomic<blob<n>>::is_always_lock_free, a.is_lock_free(), lock_calls);
}

int main() {
    show<1>();
    show<2>();
    show<4>();
    show<8>();
    show<16>();
    show<24>();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra lock_free.cpp -o /tmp/lock_free -latomic && /tmp/lock_free
# ->  1 bytes: is_always_lock_free = 1, is_lock_free() = 1, mutex locks =    0
# ->  2 bytes: is_always_lock_free = 1, is_lock_free() = 1, mutex locks =    0
# ->  4 bytes: is_always_lock_free = 1, is_lock_free() = 1, mutex locks =    0
# ->  8 bytes: is_always_lock_free = 1, is_lock_free() = 1, mutex locks =    0
# -> 16 bytes: is_always_lock_free = 0, is_lock_free() = 0, mutex locks =    0
# -> 24 bytes: is_always_lock_free = 0, is_lock_free() = 0, mutex locks = 2000
```

</details>

- **Tới 8 byte là lock-free.** Vậy là đủ cho mọi kiểu số và con trỏ.
- **16 byte không lock-free, dù CPU có lệnh `cmpxchg16b`** (cờ `cx16` trong `/proc/cpuinfo`). Đọc 16 byte bằng lệnh này thực ra là đọc rồi ghi lại, nên lỗi trên vùng nhớ chỉ đọc. Vì vậy GCC không coi kiểu 16 byte là lock-free ([GCC bug 80878](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=80878)).
- **Nhưng 16 byte cũng không dùng mutex.** libatomic chọn cách làm lúc chạy, theo CPU. CPU có AVX, như máy đo, thì đọc và ghi 16 byte bằng lệnh `vmovdqa`, vì Intel và AMD bảo đảm lệnh này nguyên tử trên địa chỉ căn lề 16 byte ([GCC bug 104688](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=104688)). CPU chỉ có `cx16` thì dùng `lock cmpxchg16b`. Compare-and-swap 16 byte thì luôn dùng lệnh này ([`host-config.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/x86/host-config.h#L57-L88)).
- **Từ 24 byte mới dùng mutex.** Mỗi lần đọc hay ghi khóa một mutex, đúng 2000 lần cho 2000 phép. libatomic giữ một bảng 64 `pthread_mutex_t` và chọn mutex theo địa chỉ của biến ([`lock.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/posix/lock.c#L48-L65)). Bảng này riêng cho từng process.
- **Kiểu không lock-free không nên nằm trong shared memory.** Chuẩn C++ chỉ khuyến nghị phép lock-free dùng được qua shared memory giữa các process ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic_is_lock_free)). Với kiểu từ 24 byte, hai process còn khóa hai mutex khác nhau.

Code cần chắc chắn thì kiểm lúc compile: `static_assert(std::atomic<T>::is_always_lock_free)`.

## 4. Compare-and-swap

`compare_exchange_weak(expected, desired)` và `compare_exchange_strong(expected, desired)` là phép đọc rồi ghi tổng quát nhất. Giá trị hiện tại bằng `expected` thì ghi `desired` và trả `true`. Khác thì không ghi gì, chép giá trị hiện tại vào `expected`, và trả `false`. Phép nào không có lệnh riêng, như `fetch_or()` có dùng kết quả ở mục 3.2, đều được dựng bằng một vòng CAS.

CAS có note riêng: [cas.md](cas/cas.md). Note đó nói về vòng CAS và giá của nó khi tranh chấp, `weak` và `strong` trên x86 và ARM64, memory order của CAS, vấn đề ABA, và các chỗ MDD, DTK dùng CAS để chọn đúng một thread làm việc.

## 5. Giá của atomic

Chương trình dưới đây đo thời gian một lần cộng trong năm tình huống, với thread ghim vào bốn P-core khác nhau:

<details>
<summary>Code</summary>

```cpp
// What one atomic increment costs: alone, when four threads hit the same
// variable, when four variables share one 64-byte cache line (false sharing),
// when each variable has its own cache line, and with a mutex instead.
// Threads are pinned to four different P-cores.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread contention.cpp -o /tmp/contention && /tmp/contention

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

constexpr long per_thread = 10000000;
constexpr int cpus[] = {1, 3, 6, 8};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <typename F>
static void run(const char* name, int threads, F work) {
    std::atomic<int> ready{0};
    std::vector<std::thread> pool;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < threads; ++i)
        pool.emplace_back([&, i] {
            pin(cpus[i]);
            ready.fetch_add(1);
            while (ready.load() < threads) {
            }
            work(i);
        });
    for (auto& t : pool)
        t.join();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-40s %6.1f ns per increment\n", name, ns / per_thread);
}

static volatile long plain_slot;
static std::atomic<long> alone;
static std::atomic<long> shared;
static struct {
    std::atomic<long> c[4];
} one_line;
static struct alignas(64) padded {
    std::atomic<long> c;
} own_line[4];
static std::mutex lock;
static long locked_count;

int main() {
    run("1 thread, volatile long (no atomic):", 1, [](int) {
        for (long j = 0; j < per_thread; ++j)
            plain_slot = plain_slot + 1;
    });
    run("1 thread, atomic fetch_add:", 1, [](int) {
        for (long j = 0; j < per_thread; ++j)
            alone.fetch_add(1);
    });
    run("4 threads, one shared atomic:", 4, [](int) {
        for (long j = 0; j < per_thread; ++j)
            shared.fetch_add(1);
    });
    run("4 threads, own atomic, same cache line:", 4, [](int i) {
        for (long j = 0; j < per_thread; ++j)
            one_line.c[i].fetch_add(1);
    });
    run("4 threads, own atomic, own cache line:", 4, [](int i) {
        for (long j = 0; j < per_thread; ++j)
            own_line[i].c.fetch_add(1);
    });
    run("4 threads, one mutex and a long:", 4, [](int) {
        for (long j = 0; j < per_thread; ++j) {
            std::lock_guard<std::mutex> guard(lock);
            ++locked_count;
        }
    });
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread contention.cpp -o /tmp/contention && /tmp/contention
# -> 1 thread, volatile long (no atomic):        2.5 ns per increment
# -> 1 thread, atomic fetch_add:                 3.9 ns per increment
# -> 4 threads, one shared atomic:              53.4 ns per increment
# -> 4 threads, own atomic, same cache line:    50.5 ns per increment
# -> 4 threads, own atomic, own cache line:      4.3 ns per increment
# -> 4 threads, one mutex and a long:          247.6 ns per increment
```

</details>

Ba lần chạy cho kết quả trong cùng khoảng: 3.9-4.2 ns khi một mình, 53-60 ns khi bốn thread ghi chung, 4.3-6.3 ns khi mỗi thread một cache line.

- **Một mình thì rẻ.** `lock xadd` không bị ai tranh chấp tốn khoảng 4 ns, chưa tới gấp đôi ba lệnh đọc, cộng, ghi của `volatile`. Phần lớn số đó là giá của tiền tố `lock` (mục 3.3).
- **Tranh chấp mới đắt.** Bốn thread cùng ghi một biến làm mỗi lần cộng đắt gấp khoảng 14 lần. Mỗi `lock xadd` phải giành cache line về core của mình, nên line bị chuyển qua lại giữa bốn core.
- **Chung cache line cũng là tranh chấp** (false sharing, mục 6 của [mesi.md](../../memory/cache/coherence/mesi/mesi.md)). Bốn thread ghi bốn biến khác nhau, nhưng bốn biến nằm trong cùng 64 byte, nên vẫn chậm như ghi chung một biến:

<p align="center">
  <img src="images/cache_line.svg" alt="Bốn biến chung một cache line làm line bị chuyển qua lại giữa bốn core; mỗi biến một line thì mỗi core giữ line của mình">
</p>

- **Tách cache line là hết chậm.** `alignas(64)` cho mỗi biến một line riêng, và thời gian quay về mức một thread.
- **Mutex đắt hơn nữa khi tranh chấp.** Bốn thread cùng một mutex tốn 248-273 ns mỗi lần, vì thread phải chờ nhau và mỗi lần lock, unlock lại là thêm phép atomic trên chính mutex.

Bộ đếm bị nhiều thread ghi liên tục nên tách ra mỗi thread một bản, mỗi bản một cache line, và chỉ cộng lại khi cần đọc.

## 6. Ứng dụng trên Linux (MDD)

### 6.1. Giới hạn số handler đang chạy

**Bài toán.** `MsgServer` của backend MDD nhận message WebSocket từ UI và LCD, và chạy mỗi message trên một thread riêng, trừ lệnh ghi setting được xếp vào một hàng đợi chạy tuần tự. Không giới hạn thì một đợt message dồn dập sinh ra hàng trăm thread, mỗi thread giữ một payload tới 64 MiB. Cần chặn ở 256 handler đang chạy và 512 MiB payload đang giữ ([`MsgServer.h`, dòng 20-26](code/mdd/MsgServer.h#L20-L26)), mà không đặt mutex nào trên đường nhận message.

**Cách làm.** Giữ chỗ trước, kiểm sau ([`MsgServer.h`, dòng 232-292](code/mdd/MsgServer.h#L232-L292)):

1. `fetch_add(1)` vào `_in_flight_handlers` và `fetch_add(frame_bytes)` vào `_in_flight_bytes`, rồi lấy luôn giá trị mới từ kết quả trả về.
2. Vượt giới hạn thì `fetch_sub()` trả lại chỗ và gửi "Server busy".
3. Được nhận thì handler chạy cùng một struct `ReleaseSlot`. Destructor của struct này trả chỗ dù handler chạy xong hay ném exception.
4. Không tạo được thread thì cũng trả lại chỗ, để client không chờ một handler không bao giờ chạy.

`fetch_add()` trả mỗi thread một giá trị riêng, nên trong ba message đến cùng lúc, chỉ những message còn nằm trong giới hạn được nhận:

<p align="center">
  <img src="images/admission.svg" alt="Ba message cùng lúc: fetch_add trả 255, 256 và 257, nên message thứ ba bị từ chối; nếu đọc trước rồi mới cộng thì cả ba đều lọt">
</p>

Đọc giá trị trước rồi mới cộng thì mọi thread đến cùng lúc đều đọc ra cùng một con số, cùng thấy còn chỗ, và cùng lọt qua. Cả hai bộ đếm dùng `relaxed`, vì chúng không chở dữ liệu nào: payload đi sang thread mới qua lambda. Trên x86, `lock xadd` là cùng một lệnh ở mọi memory order (mục 3.2). Phía LCD, `MsgClient` có một bộ đếm giống hệt, giới hạn 64 handler. Giới hạn 256 này từng bị chạm thật, ở mục 5 của note [`acquire`](../memory-order/types/acquire/acquire.md).

### 6.2. Bộ đếm cho back-pressure

**Bài toán.** mdproxy quét file bằng một nhóm 10 worker. Trước mỗi task, worker hỏi: kết quả đang chờ gửi đã quá 20 MB chưa? Luồng lên lịch cũng hỏi câu đó cho từng file. Cách cũ duyệt cả hàng đợi kết quả dưới mutex của nó và `dump()` từng kết quả ra JSON để đo độ dài. Comment trong code ghi lại số đo: với diff scan, mỗi task chỉ tốn khoảng 1 ms, nên phép hỏi này giữ mutex khoảng 3.4 giây cho mỗi giây chạy. Nhóm 10 worker chạy như một worker, được 348 file mỗi giây trong khi CPU rảnh 88% ([`TaskProcessor.cpp`, dòng 180-199](code/mdd/TaskProcessor.cpp#L180-L199)).

**Cách làm.** Giữ tổng byte trong một `std::atomic<int64_t> _finishedBytes`:

- **Ghi dưới mutex.** Worker đẩy kết quả vào hàng đợi và cộng `_finishedBytes` trong cùng một vùng khóa, còn `dump()` chạy trước, ngoài vùng khóa ([dòng 97-105](code/mdd/TaskProcessor.cpp#L97-L105)). Bên lấy kết quả xóa cả hàng đợi rồi đặt tổng về 0, cũng dưới mutex đó ([dòng 310-324](code/mdd/TaskProcessor.cpp#L310-L324)). Vì vậy tổng luôn khớp đúng với hàng đợi.
- **Đọc không khóa.** Câu hỏi "quá 20 MB chưa" chỉ còn là một load `relaxed` ([dòng 199](code/mdd/TaskProcessor.cpp#L199)).

Đây là mẫu atomic phản chiếu một giá trị do mutex bảo vệ: ghi luôn trong mutex, đọc ở đường nóng không cần khóa. `relaxed` là đủ, vì con số không chở dữ liệu nào, còn kết quả đi qua mutex. Đọc trễ một chút chỉ làm worker nhận thêm một task, hoặc chờ thêm một nhịp. Worker phải chờ thì chờ trên condition variable với timeout 50 ms, không quay vòng ([dòng 225-245](code/mdd/TaskProcessor.cpp#L225-L245)).

## 7. Ứng dụng trên Windows (DTK)

DTK dùng một `std::atomic<int>` làm cache ba trạng thái. Các chỗ DTK dùng compare-and-swap nằm ở mục 8 của [cas.md](cas/cas.md).

**Bài toán.** DTK cần biết máy đã cài Paragon, driver đọc ext4 trên Windows, hay chưa. Câu trả lời tốn một lần chạy PowerShell quét ba nhánh Uninstall trong registry, mất vài giây. Nó còn bị hỏi cho từng ổ ở mỗi lượt liệt kê ổ ([`utils.cpp`, dòng 1165-1169](code/dtk/utils.cpp#L1165-L1169)).

**Cách làm.** Một `std::atomic<int>` giữ ba trạng thái: -1 là chưa biết, 0 là không có, 1 là có ([`utils.cpp`, dòng 1170-1214](code/dtk/utils.cpp#L1170-L1214)). Đọc được 0 hay 1 thì trả ngay. Đọc được -1 thì chạy PowerShell rồi ghi kết quả. Khi DTK tự cài Paragon, nó đặt lại -1.

- **Không cần CAS hay `call_once`.** Hai thread cùng thấy -1 thì cả hai cùng chạy PowerShell và cùng ghi một đáp án. Cái giá chỉ là thêm một lần chạy, nên không đáng khóa.
- **Một `int` vừa đủ.** Ba trạng thái gói trong một biến 4 byte lock-free, không cần thêm cờ "đã có kết quả" đi kèm giá trị.
- **`relaxed` cũng đủ.** Con số không công bố dữ liệu nào khác. Code để mặc định `seq_cst`, và giá thêm của nó, store thành `xchg` trên x86, không đáng kể so với một lần chạy PowerShell (mục 4 của [memory-order.md](../memory-order/memory-order.md)).

## 8. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Một bộ đếm, một cờ, một số thứ tự | `std::atomic` |
| Nhiều biến phải đổi cùng nhau | Mutex |
| Bộ đếm bị nhiều thread ghi liên tục | Mỗi thread một bộ đếm, mỗi bộ một cache line, cộng lại khi đọc |
| Kiểu lớn hơn 8 byte | Mutex, hoặc một con trỏ atomic tới bản không đổi nữa |
| Chờ một điều kiện trở thành đúng | Condition variable, hoặc `wait()` và `notify_one()` của C++20, đừng quay vòng |
| Biến trong shared memory giữa các process | Chỉ kiểu lock-free |

</div>

## 9. Sai lầm thường gặp

- **Dùng `volatile` cho biến chia sẻ giữa các thread.** `volatile` không làm phép cộng nguyên tử (mục 2.1).
- **Dùng biến `bool` thường làm cờ dừng.** Compiler xóa vòng lặp chờ, hoặc đọc cờ một lần rồi quay mãi (mục 2.2).
- **Tách phép đọc rồi ghi thành hai lời gọi atomic.** `if (x.load() == 0) x.store(1);` không nguyên tử: thread khác chen vào được giữa hai dòng. Dùng `exchange()` hoặc `compare_exchange_strong()` (mục 4, và [cas.md](cas/cas.md)).
- **Coi nhiều biến atomic là một khối nhất quán.** Mỗi biến nguyên tử riêng. Thread khác vẫn thấy được biến này đã đổi mà biến kia chưa.
- **Để biến atomic hay bị ghi nằm chung cache line với dữ liệu khác.** Thread ghi biến này làm chậm thread ghi biến kia (mục 5).
- **Gọi `compare_exchange_weak()` ngoài vòng lặp.** Nó được phép thất bại dù giá trị khớp (mục 4 của [cas.md](cas/cas.md)).
- **Tin rằng một lệnh máy là nguyên tử.** `addl $1, (mem)` là một lệnh, nhưng bốn core cùng chạy thì mất một nửa tới ba phần tư số lần cộng (mục 3.3). Giữa các core, chỉ lệnh có `lock` mới nguyên tử.
- **Để biến atomic vắt qua hai cache line.** Struct `packed` hay con trỏ ép kiểu lệch căn lề biến phép atomic thành split lock. Trên máy đo, nó chậm hơn trăm nghìn lần, vì Linux bắt process ngủ (mục 3.3).
- **Tin dòng log `took a bus_lock trap` khi đang debug.** Kernel 6.8 khởi tạo thanh ghi DR6 sai, nên lần debug exception đầu tiên trên mỗi CPU bị báo nhầm là bus lock ([bản vá](https://patchew.org/linux/20250620231504.2676902-1-xin@zytor.com/)). Chạy lại không có debugger để biết có split lock thật hay không.
- **Đặt atomic không lock-free vào shared memory giữa các process.** Chuẩn không bảo đảm nó chạy đúng, và từ 24 byte thì mỗi process khóa mutex trong bảng riêng của mình (mục 3.4).
- **Đọc một biến atomic hai lần trong một biểu thức.** `x == 0 ? 0 : sum / x` đọc `x` hai lần. Thread khác ghi 0 vào giữa thì phép chia vẫn chạy. Đọc một lần vào biến cục bộ rồi dùng biến đó.
- **Đặt lại cờ "đang chạy" bằng tay ở từng lệnh `return`.** Một exception làm cờ kẹt mãi. Đặt lại trong destructor như `ReleaseSlot` (mục 6.1) và `AutoSyncGuard` (mục 8.2 của [cas.md](cas/cas.md)).
- **Quay vòng chờ một biến atomic.** Thread đốt trọn một core trong lúc chờ. Chờ lâu thì dùng condition variable hoặc futex (spinlock ở [spinlock.md](../mutex/types/spinlock/spinlock.md)).

## 10. Tóm tắt nhanh (cheat sheet)

- **Atomic**: thread khác chỉ thấy phép toán chưa làm hoặc đã xong. Chỉ đúng cho một biến.
- **`++` trên `int` thường**: đọc, cộng, ghi là ba bước, nên mất cập nhật. `volatile` không sửa được.
- **Compiler**: được giữ biến thường trong thanh ghi, đọc cờ một lần, hay xóa vòng lặp chờ. Biến atomic, kể cả `relaxed`, được đọc ghi bộ nhớ mỗi lần.
- **x86**: đọc tới 8 byte là `mov`. Ghi là `mov`, hoặc `xchg` với mặc định `seq_cst`. Đọc rồi ghi là lệnh có `lock`: `lock xadd`, `lock cmpxchg`, `xchg`.
- **`lock`**: giữ cache line từ lúc đọc tới lúc ghi, và chờ store buffer xả hết. Khoảng 4 ns khi chạy một mình, so với 0.2-0.3 ns của lệnh không có `lock`. Biến vắt qua hai cache line thành split lock, bị Linux phạt.
- **ARM64**: cặp `LDXR` và `STXR`, hoặc lệnh LSE từ ARMv8.1.
- **Lock-free**: tới 8 byte. 16 byte đi qua libatomic nhưng không có mutex (`vmovdqa` hoặc `lock cmpxchg16b`). Từ 24 byte libatomic dùng mutex, không dùng được qua shared memory.
- **CAS**: `compare_exchange_weak()` trong vòng lặp, `strong` khi chỉ thử một lần, cẩn thận ABA với con trỏ. Chi tiết ở [cas.md](cas/cas.md).
- **Giá**: khoảng 4 ns khi một mình, 50-60 ns khi bốn core ghi chung một cache line. Tách cache line bằng `alignas(64)`.
- **Mẫu dùng thật**: giữ chỗ bằng `fetch_add()` rồi mới kiểm (MDD `MsgServer`), atomic phản chiếu một giá trị có mutex để đọc không khóa (MDD `TaskProcessor`), cache ba trạng thái trong một `int` (DTK). Các mẫu dùng CAS nằm ở [cas.md](cas/cas.md).

## 11. Nguồn tham khảo

- cppreference: [`std::atomic`](https://en.cppreference.com/w/cpp/atomic/atomic), [Multi-threaded executions and data races](https://en.cppreference.com/w/cpp/language/multithread) (data race là undefined behavior, forward progress), [`volatile`](https://en.cppreference.com/w/cpp/language/cv) (không dành cho trao đổi giữa các thread), [`compare_exchange`](https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange), [`is_always_lock_free`](https://en.cppreference.com/w/cpp/atomic/atomic/is_always_lock_free), [`atomic_is_lock_free`](https://en.cppreference.com/w/cpp/atomic/atomic_is_lock_free) (lock-free và address-free).
- Bản nháp chuẩn C++: [[atomics.order]](https://eel.is/c++draft/atomics.order) (đoạn 13 về thời gian lần ghi atomic hiện ra).
- Intel: [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html), tập 3A, các phần Guaranteed Atomic Operations, Software Controlled Bus Locking, Effects of a LOCK Operation on Internal Processor Caches, Memory Ordering in P6 and More Recent Processor Families và Strengthening or Weakening the Memory-Ordering Model.
- GCC: [AArch64 Options](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html) (`-moutline-atomics`, LSE), [bug 80878](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=80878) (atomic 16 byte và `cmpxchg16b`), [bug 104688](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=104688) (đọc ghi 16 byte bằng SSE trên CPU có AVX), libatomic GCC 12.3 [`config/x86/host-config.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/x86/host-config.h#L57-L88) và [`config/posix/lock.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/posix/lock.c#L48-L65).
- Linux `v6.8`: [`Documentation/arch/x86/buslock.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/arch/x86/buslock.rst#L16) (split lock và bus lock), [`arch/x86/kernel/cpu/intel.c`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/kernel/cpu/intel.c#L1162) (hình phạt split lock), [`Documentation/admin-guide/sysctl/kernel.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/admin-guide/sysctl/kernel.rst#L1394) (`split_lock_mitigate`), [`Documentation/core-api/this_cpu_ops.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/this_cpu_ops.rst#L24) (lệnh đọc, sửa, ghi không có `lock` cho biến của từng CPU). Bản vá DR6 báo nhầm bus lock: [Fix DR6/DR7 initialization](https://patchew.org/linux/20250620231504.2676902-1-xin@zytor.com/).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html) (lệnh x86 và ARM64 cho từng phép atomic).
- MDD: submodule `mdd-drive-backend` commit `66ecb5ef`: `MsgServer.h`. Submodule `xplat` commit `ef72e483`: `client/infection/TaskProcessor.cpp`, `client/infection/TaskProcessor.h`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
- DTK, repo `mdd-drive-toolkit` commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/utils.cpp`, cùng `NewMetaDefender-Drive-Creator/FlashManager.h` và `NewMetaDefender-Drive-Creator/FlashManager.cpp` mà [cas.md](cas/cas.md) và [memory-order.md](../memory-order/memory-order.md) dùng chung. Bản chép nguyên văn, cả file, nằm trong [`code/dtk/`](code/dtk/). Riêng giá trị của `OTP_SECRET_KEY` trong `utils.cpp` đã được che.
