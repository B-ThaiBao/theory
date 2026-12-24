# Memory order

> Note này đọc sau [atomic.md](../atomic/atomic.md). Atomic bảo đảm một biến không bị đọc dở. Memory order quyết định các lần đọc ghi khác quanh phép atomic đó được thread khác thấy theo thứ tự nào. Điều đáng ngạc nhiên nhất: kể cả trên x86, hai thread cùng ghi một biến rồi đọc biến của nhau có thể cùng đọc ra giá trị cũ. Cặp `release` và `acquire` không ngăn được điều đó, chỉ `seq_cst` ngăn được (mục 2.2).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Thread trong các phép đo được ghim vào các P-core khác nhau. Mã máy ARM64 lấy từ cross compiler GCC `11.4` và `13.3` trong container Ubuntu, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Sáu memory order có note riêng trong [`types/`](types/). Code MDD và DTK mà các note dùng được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**Memory order** là tham số `std::memory_order` đi kèm mỗi phép atomic. Nó quy định các lần đọc ghi khác quanh phép đó, kể cả lần đọc ghi trên biến thường, được thread khác thấy theo thứ tự nào.

> Atomic chỉ bảo đảm một biến không bị đọc dở. Muốn thread khác thấy đủ dữ liệu mình đã chuẩn bị, phải ghép một store `release` với một load `acquire` đọc được đúng giá trị của store đó.

Ba điều quan trọng nhất:

- **Là gì**: sáu giá trị, từ yếu tới mạnh: `relaxed`, `consume`, `acquire` và `release`, `acq_rel`, `seq_cst`. Không ghi gì thì mặc định là `seq_cst` (mục 4).
- **Để làm gì**: công bố dữ liệu cho thread khác bằng `release` và `acquire`, đếm hay bật cờ không kèm dữ liệu bằng `relaxed`, và dùng `seq_cst` cho thuật toán cần mọi thread thấy chung một thứ tự (mục 6).
- **Vì sao phải hiểu kỹ**: compiler và CPU đều đổi thứ tự đọc ghi (mục 2). Code chọn sai order thường vẫn chạy đúng trên x86 rồi hỏng trên ARM, và trên x86 chỉ công cụ như ThreadSanitizer mới phát hiện được (mục 3.2).

## 2. Đổi thứ tự đọc ghi

Một thread luôn thấy các lần đọc ghi của chính nó đúng như thứ tự trong code. Thread khác thì không được hứa như vậy. Compiler và CPU đều được đổi thứ tự lần đọc ghi tới các biến khác nhau, miễn là kết quả của từng thread riêng lẻ không đổi. Cả hai làm vậy để lõi CPU không phải đứng chờ. Compiler sắp lại lệnh để lệnh sau không phải chờ kết quả của lệnh trước (mục 2.1). CPU cho lệnh chạy tiếp trong lúc một lần ghi còn chờ bộ nhớ (mục 2.2).

Compiler còn được bỏ hay gộp lần đọc ghi tới cùng một biến thường, ví dụ đọc cờ dừng một lần rồi quay mãi. Đó là chuyện của atomic, không phải của memory order: biến atomic, kể cả với `relaxed`, đã ngăn được (mục 2.2 của [atomic.md](../atomic/atomic.md)).

### 2.1. Compiler

Lấy đoạn code công bố dữ liệu quen thuộc: tính `data`, rồi bật cờ để thread khác biết `data` đã có.

```cpp
data = x * y + 7;
ready = 1;
```

Lần ghi `ready` chỉ ghi một hằng số, không phải chờ phép nhân. Nếu chỉ có một thread, ghi `ready` trước hay sau `data` đều cho cùng kết quả, nên compiler được ghi nó trước. Thread khác đang chờ `ready` thì thấy cờ đã bật trong khi `data` chưa có.

Chương trình dưới đây chỉ compile rồi xem mã máy của đoạn code đó, viết theo ba cách: cờ là `int` thường, cờ là atomic ghi bằng `relaxed`, và cờ là atomic ghi bằng `release`:

<details>
<summary>Code</summary>

```cpp
// Compute data, then raise a flag, written three ways. With a plain int flag
// the compiler may store the flag first: the store of a constant waits for
// nothing, so the scheduler issues it before the multiply. A relaxed store
// does not forbid that either. A release store does.
// Compile only, then disassemble with relocations, which name the variable
// each instruction reads or writes:
//   g++ -std=c++17 -O2 -c compiler_reorder.cpp && objdump -dr --no-show-raw-insn -C compiler_reorder.o

#include <atomic>

int x, y;
int data;

int plain_flag;
std::atomic<int> relaxed_flag;
std::atomic<int> release_flag;

void publish_plain() {
    data = x * y + 7;
    plain_flag = 1;
}

void publish_relaxed() {
    data = x * y + 7;
    relaxed_flag.store(1, std::memory_order_relaxed);
}

void publish_release() {
    data = x * y + 7;
    release_flag.store(1, std::memory_order_release);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c compiler_reorder.cpp && objdump -dr --no-show-raw-insn -C compiler_reorder.o
# ->
# -> compiler_reorder.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <publish_plain()>:
# ->    0:   endbr64
# ->    4:   movl   $0x1,0x0(%rip)        # e <publish_plain()+0xe>
# ->                         6: R_X86_64_PC32        plain_flag-0x8
# ->    e:   mov    0x0(%rip),%eax        # 14 <publish_plain()+0x14>
# ->                         10: R_X86_64_PC32       x-0x4
# ->   14:   imul   0x0(%rip),%eax        # 1b <publish_plain()+0x1b>
# ->                         17: R_X86_64_PC32       y-0x4
# ->   1b:   add    $0x7,%eax
# ->   1e:   mov    %eax,0x0(%rip)        # 24 <publish_plain()+0x24>
# ->                         20: R_X86_64_PC32       data-0x4
# ->   24:   ret
# ->   25:   data16 cs nopw 0x0(%rax,%rax,1)
# ->
# -> 0000000000000030 <publish_relaxed()>:
# ->   30:   endbr64
# ->   34:   mov    0x0(%rip),%eax        # 3a <publish_relaxed()+0xa>
# ->                         36: R_X86_64_PC32       x-0x4
# ->   3a:   imul   0x0(%rip),%eax        # 41 <publish_relaxed()+0x11>
# ->                         3d: R_X86_64_PC32       y-0x4
# ->   41:   add    $0x7,%eax
# ->   44:   mov    %eax,0x0(%rip)        # 4a <publish_relaxed()+0x1a>
# ->                         46: R_X86_64_PC32       data-0x4
# ->   4a:   movl   $0x1,0x0(%rip)        # 54 <publish_relaxed()+0x24>
# ->                         4c: R_X86_64_PC32       relaxed_flag-0x8
# ->   54:   ret
# ->   55:   data16 cs nopw 0x0(%rax,%rax,1)
# ->
# -> 0000000000000060 <publish_release()>:
# ->   60:   endbr64
# ->   64:   mov    0x0(%rip),%eax        # 6a <publish_release()+0xa>
# ->                         66: R_X86_64_PC32       x-0x4
# ->   6a:   imul   0x0(%rip),%eax        # 71 <publish_release()+0x11>
# ->                         6d: R_X86_64_PC32       y-0x4
# ->   71:   add    $0x7,%eax
# ->   74:   mov    %eax,0x0(%rip)        # 7a <publish_release()+0x1a>
# ->                         76: R_X86_64_PC32       data-0x4
# ->   7a:   movl   $0x1,0x0(%rip)        # 84 <publish_release()+0x24>
# ->                         7c: R_X86_64_PC32       release_flag-0x8
# ->   84:   ret
g++ -std=c++17 -O2 -fno-schedule-insns2 -c compiler_reorder.cpp && objdump -dr --no-show-raw-insn -C compiler_reorder.o | grep -A11 "<publish_plain()>:"
# -> 0000000000000000 <publish_plain()>:
# ->    0:   endbr64
# ->    4:   mov    0x0(%rip),%eax        # a <publish_plain()+0xa>
# ->                         6: R_X86_64_PC32        x-0x4
# ->    a:   imul   0x0(%rip),%eax        # 11 <publish_plain()+0x11>
# ->                         d: R_X86_64_PC32        y-0x4
# ->   11:   add    $0x7,%eax
# ->   14:   mov    %eax,0x0(%rip)        # 1a <publish_plain()+0x1a>
# ->                         16: R_X86_64_PC32       data-0x4
# ->   1a:   movl   $0x1,0x0(%rip)        # 24 <publish_plain()+0x24>
# ->                         1c: R_X86_64_PC32       plain_flag-0x8
# ->   24:   ret
```

</details>

Dòng `R_X86_64_PC32` dưới mỗi lệnh cho biết lệnh đó đọc ghi biến nào. Hai lần ghi nằm theo thứ tự sau:

<div align="center">

| Hàm | Ghi trước | Ghi sau |
|:---|:---|:---|
| `publish_plain()` | `plain_flag`, trước cả khi đọc `x` | `data` |
| `publish_relaxed()` | `data` | `relaxed_flag` |
| `publish_release()` | `data` | `release_flag` |

</div>

- **Cờ thường bị ghi trước dữ liệu.** Bước sắp lịch lệnh (instruction scheduling) của GCC làm việc này. Nó đưa lệnh không phụ thuộc vào gì lên trước, để chạy trong lúc chờ lần đọc `x`, `y` và phép nhân ([`-fschedule-insns2`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html#index-fschedule-insns2)). Build lại với `-fno-schedule-insns2` thì `data` được ghi trước, như lệnh cuối trong Output. Chuẩn cho phép đổi chỗ, vì thread khác đọc `plain_flag` trong lúc hàm này ghi nó là data race (mục 3.3).
- **`relaxed` giữ đúng thứ tự ở đây, nhưng chuẩn không hứa.** Store `relaxed` chỉ bảo đảm chính nó là atomic. Nó không cấm lần ghi `data` tụt xuống sau nó, nên compiler khác hay bản GCC khác được quyền đổi chỗ. CPU ARM cũng được cho hai lần ghi hiện ra theo thứ tự ngược (mục 2.2).
- **`release` thì chuẩn hứa.** Không lần đọc ghi nào viết trước store `release` được thực hiện sau nó (mục 4). Đó là phần memory order thêm vào cho atomic.

### 2.2. CPU và store buffer

CPU đổi thứ tự để không phải chờ bộ nhớ. Một lần ghi trúng cache chỉ mất vài chu kỳ. Ghi trượt cache thì core phải xin cache line từ L3, từ RAM hay từ một core khác, mất hàng trăm chu kỳ. Vì vậy mỗi core có một store buffer. Lần ghi vào store buffer trước, core chạy tiếp ngay, và lần ghi xuống cache sau. Nhiều lần trượt cache nhờ đó được xử lý cùng lúc.

Chương trình dưới đây đo lợi ích đó. Mỗi lần ghi rơi vào một cache line khác nhau của vùng nhớ 256 MiB, theo thứ tự xáo trộn để prefetcher không đoán trước được, nên đa số lần ghi trượt cache:

<details>
<summary>Code</summary>

```cpp
// Why CPUs have a store buffer. Each store goes to a different cache line of a
// 256 MiB buffer, in a scrambled order the prefetcher cannot follow, so most
// stores miss the cache. A plain store goes into the store buffer and the core
// moves on, so many misses are handled at the same time. mfence after each
// store, or a seq_cst store (xchg), makes the core wait for the miss first.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread store_miss.cpp -o /tmp/store_miss && /tmp/store_miss

#include <pthread.h>
#include <sched.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr size_t bytes = size_t(256) << 20;
constexpr size_t lines = bytes / 64;

template <typename F>
static void run(const char* name, std::vector<char>& buf, F store) {
    auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < lines; ++i) {
        size_t line = (i * 2654435761u) & (lines - 1);
        store(&buf[line * 64]);
    }
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-30s %6.1f ns per store\n", name, ns / lines);
}

int main() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    std::vector<char> buf(bytes);
    std::memset(buf.data(), 1, bytes);
    run("plain store (mov):", buf, [](char* p) { *reinterpret_cast<volatile char*>(p) = 2; });
    run("plain store, then mfence:", buf, [](char* p) {
        *reinterpret_cast<volatile char*>(p) = 3;
        asm volatile("mfence" : : : "memory");
    });
    run("seq_cst store (xchg):", buf, [](char* p) { __atomic_store_n(p, 4, __ATOMIC_SEQ_CST); });
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread store_miss.cpp -o /tmp/store_miss && /tmp/store_miss
# -> plain store (mov):                8.3 ns per store
# -> plain store, then mfence:        61.7 ns per store
# -> seq_cst store (xchg):            29.2 ns per store
```

</details>

Qua bốn lần chạy, store thường tốn 8.2 tới 8.3 ns. Thêm `mfence` sau mỗi store, tức buộc core chờ lần ghi xuống tới cache rồi mới chạy tiếp, thì tốn 61.4 tới 65.4 ns, chậm gấp khoảng 7 lần. Store `seq_cst` (`xchg`) cũng phải giữ được cache line rồi mới xong, nên tốn 25.8 tới 30.8 ns.

Cái giá của store buffer là thứ tự. Lần đọc phía sau không chờ lần ghi đang nằm trong store buffer, mà đọc thẳng từ cache. Vì vậy thread khác có thể thấy một lần ghi và một lần đọc tới địa chỉ khác theo thứ tự ngược với trong code:

<p align="center">
  <img src="images/store_buffer.svg" alt="Hai core cùng ghi 1 vào store buffer của mình, rồi đọc biến của core kia từ cache, nên cả hai đọc được 0">
</p>

Chương trình dưới đây chạy phép thử store buffer (litmus test SB) một triệu lần cho mỗi cặp memory order. Thread 1 ghi `x = 1` rồi đọc `y`. Thread 2 ghi `y = 1` rồi đọc `x`. Nếu mỗi thread chạy đúng thứ tự trong code, ít nhất một bên phải đọc được 1:

<details>
<summary>Code</summary>

```cpp
// The store buffer litmus test (SB). Each thread stores 1 to its own variable,
// then loads the other thread's variable. If every thread ran its steps in
// program order, at least one load would see 1. The CPU's store buffer lets
// both loads see 0, unless the stores are seq_cst.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread store_buffer.cpp -o /tmp/store_buffer && /tmp/store_buffer

#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstdio>
#include <thread>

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

template <std::memory_order store_order, std::memory_order load_order>
static void side(std::atomic<int>& mine, std::atomic<int>& other, int& result, int rounds, int cpu) {
    pin(cpu);
    for (int i = 1; i <= rounds; ++i) {
        while (round_no.load(std::memory_order_acquire) != i) {
        }
        mine.store(1, store_order);
        result = other.load(load_order);
        finished.fetch_add(1, std::memory_order_acq_rel);
    }
}

template <std::memory_order store_order, std::memory_order load_order>
static void run(const char* name, int rounds) {
    long both_zero = 0;
    std::thread a(side<store_order, load_order>, std::ref(x), std::ref(y), std::ref(r1), rounds, 1);
    std::thread b(side<store_order, load_order>, std::ref(y), std::ref(x), std::ref(r2), rounds, 3);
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
    b.join();
    round_no.store(0);
    std::printf("%-29s r1 == r2 == 0 in %6ld of %d rounds\n", name, both_zero, rounds);
}

int main() {
    const int rounds = 1000000;
    run<std::memory_order_relaxed, std::memory_order_relaxed>("relaxed store and load:", rounds);
    run<std::memory_order_release, std::memory_order_acquire>("release store, acquire load:", rounds);
    run<std::memory_order_seq_cst, std::memory_order_seq_cst>("seq_cst store and load:", rounds);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread store_buffer.cpp -o /tmp/store_buffer && /tmp/store_buffer
# -> relaxed store and load:       r1 == r2 == 0 in   7357 of 1000000 rounds
# -> release store, acquire load:  r1 == r2 == 0 in     71 of 1000000 rounds
# -> seq_cst store and load:       r1 == r2 == 0 in      0 of 1000000 rounds
```

</details>

Qua ba lần chạy, `relaxed` cho 175 tới 7357 lần cả hai cùng đọc 0, cặp `release` và `acquire` cho 71 tới 1971 lần, còn `seq_cst` luôn là 0. Đổi thứ tự "ghi rồi đọc" là kiểu duy nhất x86 cho phép (Intel SDM, phần Memory Ordering in P6 and More Recent Processor Families).

Lần đọc cũng được chạy sớm vì cùng lý do: một lần đọc trượt cache không nên chặn các lần đọc phía sau đang trúng cache. ARM64 để lộ việc này ra chương trình: khi không có lệnh rào, CPU được đổi thứ tự cả đọc lẫn ghi tới các địa chỉ khác nhau ([Cambridge](https://www.cl.cam.ac.uk/~pes20/armv8-mca/)). x86 thì vẫn chạy lần đọc sớm, nhưng kiểm lại trước khi hoàn tất. Nếu một core khác đã ghi vào cache line đó, CPU bỏ kết quả và chạy lại từ lần đọc đó. Intel gọi việc này là memory ordering machine clear, và có hẳn một performance event để đếm nó ([perfmon, `MACHINE_CLEARS.MEMORY_ORDERING`](https://github.com/intel/perfmon/blob/9020a281323a0fb26ee464b3be6e2946573cb963/MTL/events/meteorlake_redwoodcove_core.json#L5388)). Kết quả là trên x86, chỉ kiểu "ghi rồi đọc" lộ ra được:

<div align="center">

| Kiểu đổi thứ tự, hai địa chỉ khác nhau | x86-64 | ARM64 |
|:---|:---:|:---:|
| Đọc rồi đọc | Không | Có |
| Đọc rồi ghi | Không | Có |
| Ghi rồi ghi | Không | Có |
| Ghi rồi đọc | Có | Có |

</div>

Cách phần cứng x86 và ARM sắp thứ tự đọc ghi là một chủ đề riêng, sẽ viết ở `memory/cpu_memory_model/`. Note [`seq_cst`](types/seq_cst/seq_cst.md) đo giá của việc chặn kiểu "ghi rồi đọc", và cho thấy một thuật toán khóa hỏng thế nào khi thiếu nó.

## 3. Mô hình bộ nhớ của C++

Chuẩn C++ không mô tả store buffer hay cache. Nó định nghĩa một mô hình trừu tượng: khi nào một lần ghi chắc chắn hiện ra với một lần đọc ở thread khác. Mô hình dựa trên ba khái niệm: thứ tự sửa đổi cho từng biến, happens-before giữa các thread, và data race.

### 3.1. Thứ tự sửa đổi

Mỗi biến atomic có một thứ tự sửa đổi (modification order): mọi lần ghi vào biến đó xếp trên một hàng duy nhất, và mọi thread đều thấy cùng một hàng. Từ đó có bốn quy tắc coherence. Chúng đúng với mọi memory order, kể cả `relaxed`:

- Một thread đã đọc được một giá trị thì các lần đọc sau của nó không trả về giá trị cũ hơn.
- Một thread vừa ghi thì các lần đọc sau của nó thấy giá trị đó, hoặc một giá trị mới hơn.
- Hai lần ghi của cùng một thread nằm trong hàng theo đúng thứ tự trong code.
- Một phép đọc rồi ghi (`fetch_add()`, `exchange()`, compare-and-swap) luôn đọc giá trị ngay trước nó trong hàng, nên không lần cộng nào bị mất.

Thứ tự sửa đổi chỉ nói về từng biến. Nó không nói gì về thứ tự giữa hai biến khác nhau, và đó là phần việc của happens-before. Note [`relaxed`](types/relaxed/relaxed.md) đo quy tắc đầu tiên.

### 3.2. Happens-before

Thứ tự giữa các biến đến từ ba quan hệ:

- **Sequenced-before**: trong một thread, câu lệnh viết trước đi trước câu lệnh viết sau.
- **Synchronizes-with**: một store `release` đi trước một load `acquire` ở thread khác, nếu load đó đọc được giá trị store đã ghi. Load cũng có thể đọc giá trị của một release sequence bắt đầu từ store đó (note [`release`](types/release/release.md)).
- **Happens-before**: hai quan hệ trên nối tiếp nhau. Lần ghi A happens-before lần đọc B thì B chắc chắn thấy A, hoặc một lần ghi mới hơn A.

Mẫu dùng nhiều nhất là truyền dữ liệu qua một cờ (message passing):

<p align="center">
  <img src="images/release_acquire.svg" alt="Thread A ghi dữ liệu thường rồi store release cờ; thread B load acquire đọc được cờ rồi đọc dữ liệu, và luôn thấy dữ liệu A đã ghi">
</p>

Chương trình dưới đây chạy mẫu này dưới ThreadSanitizer (TSan). TSan ghi lại happens-before lúc chạy và báo mọi data race:

<details>
<summary>Code</summary>

```cpp
// Message passing: a producer fills a plain struct, then sets an atomic flag.
// The consumer waits for the flag, then reads the struct. A release store with
// an acquire load makes the struct visible to the consumer. With relaxed
// orders the program has a data race, even on x86, and ThreadSanitizer
// reports it.
//
// Build and run (GCC 11's ThreadSanitizer needs ASLR off on recent kernels):
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./message_passing.cpp -o /tmp/message_passing
//   setarch -R /tmp/message_passing relaxed
//   setarch -R /tmp/message_passing release

#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>

struct message {
    int id;
    char text[16];
};

static message box;
static std::atomic<bool> ready{false};

int main(int argc, char** argv) {
    bool relaxed = argc > 1 && std::strcmp(argv[1], "relaxed") == 0;
    std::memory_order store_order = relaxed ? std::memory_order_relaxed : std::memory_order_release;
    std::memory_order load_order = relaxed ? std::memory_order_relaxed : std::memory_order_acquire;

    std::thread producer([store_order] {
        box.id = 7;
        std::strcpy(box.text, "hello");
        ready.store(true, store_order);
    });
    while (!ready.load(load_order)) {
    }
    std::printf("%s: got message %d '%s'\n", relaxed ? "relaxed" : "release/acquire", box.id, box.text);
    producer.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./message_passing.cpp -o /tmp/message_passing
setarch -R /tmp/message_passing relaxed 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> WARNING: ThreadSanitizer: data race (pid=117333)
# -> SUMMARY: ThreadSanitizer: data race message_passing.cpp:37 in main
# -> relaxed: got message 7 'hello'
setarch -R /tmp/message_passing release 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> release/acquire: got message 7 'hello'
```

</details>

- **Bản `relaxed` vẫn in đúng message.** x86 không đổi thứ tự hai lần ghi, nên lỗi không lộ ra lúc chạy. TSan vẫn báo data race ở dòng đọc `box`, vì `relaxed` không tạo synchronizes-with. Trên ARM64, bên nhận có thể thấy cờ trước khi thấy dữ liệu.
- **Bản `release` và `acquire` sạch.** Store `release` của cờ synchronizes-with load `acquire` đọc được cờ, nên mọi thứ ghi trước cờ đều happens-before mọi thứ đọc sau cờ.
- **TSan cần tắt ASLR.** Với GCC 11 trên kernel 6.8, TSan báo `unexpected memory mapping` nếu chạy thẳng. `setarch -R` tắt ASLR cho riêng lần chạy đó.

### 3.3. Data race

Hai thread cùng truy cập một vị trí bộ nhớ, ít nhất một bên ghi, ít nhất một bên không phải atomic, và không có happens-before giữa hai lần truy cập: đó là data race. Chương trình có data race thì có undefined behavior ([cppreference](https://en.cppreference.com/w/cpp/language/multithread)). Hậu quả thường gặp là compiler ghi cờ trước dữ liệu (mục 2.1), hay đọc cờ một lần rồi quay mãi (mục 2.2 của [atomic.md](../atomic/atomic.md)). Hai lần truy cập atomic thì không bao giờ là data race, dù dùng order nào.

## 4. Sáu memory order

Mỗi order quy định phép atomic chặn những lần đọc ghi khác vượt qua nó theo chiều nào:

<p align="center">
  <img src="images/order_barriers.svg" alt="Năm cột cho relaxed, acquire, release, acq_rel và seq_cst; mũi tên xanh là đọc ghi được đổi thứ tự qua phép atomic, mũi tên đỏ là bị chặn">
</p>

<div align="center">

| Order | Dùng cho | Bảo đảm thêm so với `relaxed` | x86-64 | ARM64 |
|:---|:---|:---|:---|:---|
| [`relaxed`](types/relaxed/relaxed.md) | Mọi phép | Không có. Chỉ nguyên tử và coherence | `mov`, `lock xadd` | `LDR`, `STR` |
| [`consume`](types/consume/consume.md) | Load | Compiler nào cũng thực hiện như `acquire` | `mov` | `LDAR` |
| [`acquire`](types/acquire/acquire.md) | Load, phép đọc rồi ghi | Đọc ghi phía sau không bị kéo lên trước | `mov` | `LDAR`, hoặc `LDAPR` với GCC 13 trên ARMv8.3 |
| [`release`](types/release/release.md) | Store, phép đọc rồi ghi | Đọc ghi phía trước không bị đẩy xuống sau | `mov` | `STLR` |
| [`acq_rel`](types/acq_rel/acq_rel.md) | Phép đọc rồi ghi | Cả `acquire` lẫn `release` | `lock xadd`, `xchg` | `LDAXR` và `STLXR`, hoặc `LDADDAL` với LSE |
| [`seq_cst`](types/seq_cst/seq_cst.md) | Mọi phép | `acq_rel`, cộng một thứ tự chung cho mọi phép `seq_cst` | Load `mov`, store `xchg` | `LDAR`, `STLR` |

</div>

Mã máy trong bảng lấy từ chương trình đo ở note của từng order. Ba điều rút ra:

- **Trên x86, gần như mọi order đều không tốn thêm lệnh.** Load nào cũng là `mov`, và phép đọc rồi ghi nào cũng là một lệnh `lock`. Chỉ store `seq_cst` thành `xchg`, và fence `seq_cst` thành một lệnh `lock`.
- **Trên ARM64, `acquire` và `release` là lệnh riêng nhưng không cần lệnh rào.** Load và store `seq_cst` dùng lại đúng `LDAR` và `STLR`. Từ GCC 13, trên ARMv8.3, load `acquire` thành `LDAPR`, một lệnh yếu hơn `LDAR` đúng ở chỗ `acquire` được phép yếu hơn `seq_cst`.
- **`consume` chỉ còn trên giấy.** Không compiler nào theo dõi phụ thuộc dữ liệu như `consume` đòi hỏi, nên tất cả đều nâng nó thành `acquire`. C++26 deprecate nó.

## 5. Fence

`std::atomic_thread_fence(order)` đặt một rào cho mọi lần đọc ghi quanh nó, không gắn với biến nào:

- **Fence `release`** đặt trước một store `relaxed`. Thread đọc được store đó rồi chạy fence `acquire`, hay đọc nó bằng load `acquire`, sẽ thấy mọi thứ đã ghi trước fence.
- **Fence `acquire`** đặt sau một load `relaxed`, và có tác dụng như biến load đó thành `acquire`.
- **Fence `seq_cst`** là full barrier: nó chặn cả kiểu "ghi rồi đọc" mà cặp `release`, `acquire` không chặn.
- **`std::atomic_signal_fence()`** chỉ chặn compiler và không sinh lệnh nào. Nó dùng cho thread và signal handler của chính thread đó.

<div align="center">

| Fence | x86-64 | ARM64 |
|:---|:---|:---|
| `acquire` | Không sinh lệnh | `DMB ISHLD` |
| `release`, `acq_rel` | Không sinh lệnh | `DMB ISH` |
| `seq_cst` | `lock orq $0x0,(%rsp)` | `DMB ISH` |

</div>

GCC dùng một lệnh `lock` trên stack thay vì `mfence`, vì lệnh `lock` rẻ hơn. Linux làm đúng như vậy cho `smp_mb()` trên x86 ([`barrier.h`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/barrier.h#L57)). Note [`seq_cst`](types/seq_cst/seq_cst.md) đo hai cách này.

## 6. Chọn memory order

<div align="center">

| Tình huống | Order | Note |
|:---|:---|:---|
| Bộ đếm thống kê, số thứ tự, tiến độ | `relaxed` | [`relaxed`](types/relaxed/relaxed.md) |
| Cờ dừng mà bên đọc không cần dữ liệu nào đi kèm | `relaxed` | [`relaxed`](types/relaxed/relaxed.md) |
| Công bố dữ liệu, hay con trỏ tới dữ liệu | Store `release`, load `acquire` | [`release`](types/release/release.md), [`acquire`](types/acquire/acquire.md) |
| Giảm bộ đếm tham chiếu, bên về 0 sẽ xóa object | `acq_rel` | [`acq_rel`](types/acq_rel/acq_rel.md) |
| Mỗi thread ghi biến của mình rồi đọc biến của thread kia | `seq_cst` | [`seq_cst`](types/seq_cst/seq_cst.md) |
| Chưa chắc | Để mặc định `seq_cst` | [`seq_cst`](types/seq_cst/seq_cst.md) |

</div>

Nguyên tắc chung: chọn order yếu nhất mà vẫn tạo đủ happens-before cho dữ liệu cần thấy. Trên x86, chọn sai theo hướng chặt hơn hầu như không tốn gì. Chọn sai theo hướng lỏng hơn thì thường vẫn chạy đúng trên x86, và chỉ lộ ra trên ARM hay dưới TSan.

## 7. Ứng dụng trong MDD và DTK

Mỗi ca dưới đây được phân tích ở note của order mà nó dùng:

<div align="center">

| Ca | Order | Note |
|:---|:---|:---|
| Cờ hủy thao tác trên ổ của DTK (`DriveOperations.h`), đặt cạnh cờ hủy của MDD (`CooperativeCancellationToken.h`) | `relaxed`, và `release` với `acquire` | [`relaxed`](types/relaxed/relaxed.md) |
| Cache phiên bản Central Management của MDD (`OcmService`) | `acquire` | [`acquire`](types/acquire/acquire.md) |
| Công bố snapshot bảng hash của mdproxy (`SkipByHashLookup`) | `release` | [`release`](types/release/release.md) |
| Bộ đếm tham chiếu của Chromium (`AtomicRefCount`) và `std::shared_ptr` của libstdc++ | `acq_rel` | [`acq_rel`](types/acq_rel/acq_rel.md) |
| Đưa thread vào ngủ trong Linux (`set_current_state()`) | `seq_cst` | [`seq_cst`](types/seq_cst/seq_cst.md) |
| Đọc con trỏ được RCU bảo vệ trong Linux (`rcu_dereference()`) | `consume` | [`consume`](types/consume/consume.md) |

</div>

MDD và DTK không dùng `consume`, `acq_rel` hay `seq_cst` một cách tường minh. Ba ca cuối lấy từ mã nguồn mở, tra online ở tag hay commit cố định.

## 8. Sai lầm thường gặp

- **Công bố dữ liệu bằng cờ thường.** Compiler được ghi cờ trước dữ liệu, và GCC làm vậy ngay ở `-O2` (mục 2.1).
- **Công bố dữ liệu bằng store `relaxed`.** Bên nhận thấy cờ mà chưa chắc thấy dữ liệu. Trên x86 chương trình thường vẫn chạy đúng, nên lỗi chỉ lộ ra trên ARM hay dưới TSan (mục 3.2).
- **Tin rằng `release` và `acquire` chặn mọi kiểu đổi thứ tự.** Chúng không chặn "ghi rồi đọc" tới hai biến khác nhau. Thuật toán cần điều đó phải dùng `seq_cst` (mục 2.2).
- **Ghép store `release` với một load `relaxed`.** Synchronizes-with chỉ có khi bên đọc là `acquire`, hoặc có fence `acquire` ngay sau lần đọc.
- **Kiểm memory order bằng cách chạy thử trên x86.** x86 chỉ cho một kiểu đổi thứ tự, nên đa số lỗi không bao giờ lộ ra. Dùng TSan, hoặc chạy trên ARM64.
- **Dùng `consume` với hy vọng rẻ hơn `acquire`.** Compiler nào cũng biến nó thành `acquire` (mục 4).

## 9. Tóm tắt nhanh (cheat sheet)

- **Memory order**: quy định các lần đọc ghi quanh một phép atomic được thread khác thấy theo thứ tự nào.
- **Compiler**: được đổi chỗ lần đọc ghi tới hai biến khác nhau, như ghi cờ trước dữ liệu. `release` cấm điều đó, `relaxed` thì không.
- **CPU**: store buffer cho phép "ghi rồi đọc" bị đổi thứ tự, kể cả trên x86. ARM64 đổi được cả bốn kiểu.
- **Coherence**: mỗi biến atomic có một thứ tự sửa đổi mà mọi thread cùng thấy, kể cả với `relaxed`.
- **Happens-before**: store `release` synchronizes-with load `acquire` đọc được giá trị của nó.
- **Chọn**: đếm và cờ thì `relaxed`, công bố dữ liệu thì `release` với `acquire`, giảm tham chiếu thì `acq_rel`, "ghi rồi đọc biến của thread khác" thì `seq_cst`.
- **Giá trên x86**: chỉ store `seq_cst` và fence `seq_cst` tốn thêm lệnh. Trên ARM64, `acquire` và `release` là `LDAR` và `STLR`, không cần `DMB`.
- **Kiểm**: ThreadSanitizer, kèm `setarch -R` với GCC 11 trên kernel mới.

## 10. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (định nghĩa từng order, release sequence, `consume`), [`std::atomic_thread_fence`](https://en.cppreference.com/w/cpp/atomic/atomic_thread_fence), [Multi-threaded executions and data races](https://en.cppreference.com/w/cpp/language/multithread) (data race).
- Intel: [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html), tập 3A, phần Memory Ordering in P6 and More Recent Processor Families.
- GCC `11.4`: [Optimize Options](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html#index-fschedule-insns2) (`-fschedule-insns2`, sắp lịch lệnh sau khi cấp phát thanh ghi).
- Pulte và cộng sự, [Simplifying ARM Concurrency](https://www.cl.cam.ac.uk/~pes20/armv8-mca/) (memory model của ARMv8).
- Linux `v6.8`: [`Documentation/memory-barriers.txt`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/memory-barriers.txt), [`arch/x86/include/asm/barrier.h`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/include/asm/barrier.h#L57) (`smp_mb()` trên x86).
- MDD và DTK: các file trong [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), kèm commit, được liệt kê ở mục Nguồn tham khảo của note dùng chúng.
