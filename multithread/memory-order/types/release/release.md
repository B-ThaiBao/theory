# memory_order_release

> Note này đọc sau [memory-order.md](../../memory-order.md), và thường đọc cùng note [`acquire`](../acquire/acquire.md). Điều đáng ngạc nhiên nhất: trên x86, store `release` chỉ là một lệnh `mov`, không có lệnh rào nào (mục 3). Vậy mà đổi nó thành store `relaxed` thì ThreadSanitizer báo data race, dù chương trình vẫn in đúng ở mọi lần chạy (mục 4).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Mã máy ARM64 lấy từ cross compiler GCC `11.4` trong container Ubuntu 22.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD dùng chung bản chép trong [`code/mdd/`](../../code/mdd/) của memory-order, giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**`memory_order_release`** dùng cho store và phép đọc rồi ghi. Nó cấm mọi lần đọc ghi viết trước nó trong cùng thread bị thực hiện sau nó.

> `release` là nửa ghi của một cặp. Thread nào đọc được giá trị nó ghi bằng một phép `acquire` sẽ thấy mọi thứ đã ghi trước nó.

Ba điều quan trọng nhất:

- **Là gì**: một store kèm rào một chiều. Trên x86 là `mov`, trên ARM64 là `STLR` (mục 3).
- **Để làm gì**: công bố dữ liệu. Dựng xong dữ liệu, rồi mới store `release` một cờ hay một con trỏ tới nó (mục 6).
- **Vì sao phải hiểu kỹ**: store `relaxed` không công bố được gì (mục 4). Ngược lại, một store `release` vẫn công bố được dù sau đó thread khác còn đọc rồi ghi vào cùng biến, nhờ release sequence (mục 5).

## 2. Bảo đảm

Một store `release` hứa hai điều:

- **Rào một chiều.** Không lần đọc ghi nào viết trước store trong cùng thread được thực hiện sau store. Compiler không được đẩy chúng xuống, và CPU cũng vậy.
- **Synchronizes-with.** Load `acquire` nào đọc được giá trị store này ghi, hay giá trị của một release sequence bắt đầu từ nó, thì mọi thứ ghi trước store đều happens-before mọi thứ đọc sau load đó ([cppreference](https://en.cppreference.com/w/cpp/atomic/memory_order)).

Store `release` không hứa điều ngược lại. Lần đọc ghi viết sau nó vẫn có thể bị thực hiện trước nó. Nhất là lần đọc ngay sau một store `release` có thể chạy trước store đó, và cặp `release`, `acquire` không chặn được kiểu "ghi rồi đọc" (mục 2.2 của [memory-order.md](../../memory-order.md)).

Ba dạng khác của `release`:

- **Phép đọc rồi ghi với `release`**, như `fetch_add(1, release)`: phần ghi là `release`, phần đọc là `relaxed`.
- **Fence `release`**, `std::atomic_thread_fence(std::memory_order_release)`, đặt trước một store `relaxed`. Thread nào đọc được store đó rồi chạy `acquire` sẽ thấy mọi thứ ghi trước fence.
- **Mở mutex.** `unlock()` có ngữ nghĩa `release`, nên thread lấy mutex sau đó thấy mọi thứ đã ghi trong critical section.

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của store `relaxed`, store `release`, `fetch_add()` với `release`, và fence `release`:

<details>
<summary>Code</summary>

```cpp
// What release operations compile to, next to a relaxed store. Compile only,
// then disassemble:
//   g++ -std=c++17 -O2 -c release_codegen.cpp && objdump -d --no-show-raw-insn -C release_codegen.o

#include <atomic>

std::atomic<int> a;

void store_relaxed(int v) { a.store(v, std::memory_order_relaxed); }
void store_release(int v) { a.store(v, std::memory_order_release); }
int add_release() { return a.fetch_add(1, std::memory_order_release); }
void fence_release() { std::atomic_thread_fence(std::memory_order_release); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c release_codegen.cpp && objdump -d --no-show-raw-insn -C release_codegen.o
# -> release_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_relaxed(int)>:
# ->    0:   endbr64
# ->    4:   mov    %edi,0x0(%rip)        # a <store_relaxed(int)+0xa>
# ->    a:   ret
# ->    b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000010 <store_release(int)>:
# ->   10:   endbr64
# ->   14:   mov    %edi,0x0(%rip)        # 1a <store_release(int)+0xa>
# ->   1a:   ret
# ->   1b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000020 <add_release()>:
# ->   20:   endbr64
# ->   24:   mov    $0x1,%eax
# ->   29:   lock xadd %eax,0x0(%rip)        # 31 <add_release()+0x11>
# ->   31:   ret
# ->   32:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   3d:   nopl   (%rax)
# ->
# -> 0000000000000040 <fence_release()>:
# ->   40:   endbr64
# ->   44:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c release_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_relaxed(int)>:
# ->    0:   adrp    x1, 0 <store_relaxed(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   str     w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <store_release(int)>:
# ->   10:   adrp    x1, 0 <store_relaxed(int)>
# ->   14:   add     x1, x1, #0x0
# ->   18:   stlr    w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_release()>:
# ->   20:   stp     x29, x30, [sp, #-16]!
# ->   24:   adrp    x1, 0 <store_relaxed(int)>
# ->   28:   mov     w0, #0x1                        // #1
# ->   2c:   mov     x29, sp
# ->   30:   add     x1, x1, #0x0
# ->   34:   bl      0 <__aarch64_ldadd4_rel>
# ->   38:   ldp     x29, x30, [sp], #16
# ->   3c:   ret
# ->
# -> 0000000000000040 <fence_release()>:
# ->   40:   dmb     ish
# ->   44:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c release_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_relaxed(int)>:
# ->    0:   adrp    x1, 0 <store_relaxed(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   str     w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <store_release(int)>:
# ->   10:   adrp    x1, 0 <store_relaxed(int)>
# ->   14:   add     x1, x1, #0x0
# ->   18:   stlr    w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_release()>:
# ->   20:   adrp    x1, 0 <store_relaxed(int)>
# ->   24:   add     x1, x1, #0x0
# ->   28:   ldxr    w0, [x1]
# ->   2c:   add     w2, w0, #0x1
# ->   30:   stlxr   w3, w2, [x1]
# ->   34:   cbnz    w3, 28 <add_release()+0x8>
# ->   38:   ret
# ->   3c:   nop
# ->
# -> 0000000000000040 <fence_release()>:
# ->   40:   dmb     ish
# ->   44:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c release_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <store_relaxed(int)>:
# ->    0:   adrp    x1, 0 <store_relaxed(int)>
# ->    4:   add     x1, x1, #0x0
# ->    8:   str     w0, [x1]
# ->    c:   ret
# ->
# -> 0000000000000010 <store_release(int)>:
# ->   10:   adrp    x1, 0 <store_relaxed(int)>
# ->   14:   add     x1, x1, #0x0
# ->   18:   stlr    w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_release()>:
# ->   20:   adrp    x1, 0 <store_relaxed(int)>
# ->   24:   mov     w0, #0x1                        // #1
# ->   28:   add     x1, x1, #0x0
# ->   2c:   ldaddl  w0, w0, [x1]
# ->   30:   ret
# ->
# -> 0000000000000034 <fence_release()>:
# ->   34:   dmb     ish
# ->   38:   ret
```

</details>

<div align="center">

| Phép | x86-64 | ARM64 mặc định | ARM64 ARMv8.0 | ARM64 LSE |
|:---|:---|:---|:---|:---|
| Store `relaxed` | `mov` | `STR` | `STR` | `STR` |
| Store `release` | `mov` | `STLR` | `STLR` | `STLR` |
| `fetch_add()` với `release` | `lock xadd` | Gọi `__aarch64_ldadd4_rel` | `LDXR`, `STLXR`, `cbnz` | `LDADDL` |
| Fence `release` | Không sinh lệnh | `DMB ISH` | `DMB ISH` | `DMB ISH` |

</div>

- **Trên x86, `release` chỉ là một ràng buộc cho compiler.** CPU x86 không bao giờ cho hai lần ghi hiện ra khác thứ tự trong code, và không cho lần đọc phía trước chạy sau một lần ghi. Store `release` và store `relaxed` ra cùng một `mov`.
- **Trên ARM64, `release` là một lệnh store riêng.** `STLR` tự mang rào một chiều. Fence `release` thì phải dùng `DMB ISH`, một rào đầy đủ, vì nó áp dụng cho mọi store phía sau chứ không cho một store cụ thể.

## 4. Một nửa của cặp

Chương trình dưới đây cho một thread ghi dữ liệu vào một struct thường rồi bật cờ. Thread kia chờ cờ bằng load `acquire` rồi đọc struct. Bên đọc luôn dùng `acquire`, còn bên ghi lần lượt dùng store `relaxed` và store `release`:

<details>
<summary>Code</summary>

```cpp
// Half of a release/acquire pair is not enough. A producer fills a plain
// struct, then sets a flag; a consumer waits for the flag, then reads the
// struct. The load is always acquire; the store is relaxed or release.
// Only the full pair gives the consumer's reads a happens-before edge to the
// producer's writes, and ThreadSanitizer reports a data race without it.
//
// Build and run (GCC 11's ThreadSanitizer needs ASLR off on recent kernels):
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./release_half.cpp -o /tmp/release_half
//   setarch -R /tmp/release_half relaxed
//   setarch -R /tmp/release_half release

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

    std::thread producer([&] {
        box.id = 7;
        std::strcpy(box.text, "hello");
        ready.store(true, store_order);
    });
    while (!ready.load(std::memory_order_acquire)) {
    }
    std::printf("%s store: got message %d '%s'\n", relaxed ? "relaxed" : "release", box.id, box.text);
    producer.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./release_half.cpp -o /tmp/release_half
setarch -R /tmp/release_half relaxed 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> WARNING: ThreadSanitizer: data race (pid=288437)
# -> SUMMARY: ThreadSanitizer: data race release_half.cpp:36 in main
# -> relaxed store: got message 7 'hello'
setarch -R /tmp/release_half release 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> release store: got message 7 'hello'
```

</details>

- **Store `relaxed`**: chương trình vẫn in đúng message, vì CPU x86 giữ thứ tự hai lần ghi. ThreadSanitizer vẫn báo data race ở dòng đọc `box`: load `acquire` chỉ synchronizes-with một phép `release`. Trên ARM64, `STR` thường cho phép lần ghi cờ hiện ra trước lần ghi `box`.
- **Store `release`**: không còn báo cáo nào.

## 5. Release sequence

Một store `release` vẫn công bố được dữ liệu dù sau nó, thread khác còn đọc rồi ghi vào cùng biến. Release sequence bắt đầu từ store `release` gồm mọi phép đọc rồi ghi nối tiếp nó trong thứ tự sửa đổi, ở bất kỳ thread nào và với bất kỳ order nào ([cppreference](https://en.cppreference.com/w/cpp/atomic/memory_order)). Load `acquire` đọc được giá trị do một phép trong chuỗi đó ghi vẫn synchronizes-with store `release` đầu chuỗi.

Ví dụ: thread A ghi dữ liệu rồi `flag.store(1, release)`. Thread B chạy `flag.fetch_add(1, relaxed)`. Thread C đọc `flag` bằng `acquire` và thấy 2. C vẫn thấy dữ liệu A đã ghi, dù giá trị 2 là do B ghi, vì `fetch_add()` của B nằm trong release sequence của A. Nếu B dùng `store(2, relaxed)` thay vì `fetch_add()`, chuỗi bị cắt, và C không còn synchronizes-with A.

Release sequence là lý do bộ đếm tham chiếu đúng được khi mỗi thread giảm bộ đếm bằng một phép đọc rồi ghi. Thread cuối cùng thấy được mọi lần ghi của các thread giảm trước nó (note [`acq_rel`](../acq_rel/acq_rel.md)).

## 6. Ứng dụng trong MDD

**Bài toán.** Người vận hành có một danh sách Skip by Hash: file nào khớp thì mdproxy không tải lên MD Core để quét ([`SkipByHashLookup.h`, dòng 11-18](../../code/mdd/SkipByHashLookup.h#L11-L18)). Bảng được nạp một lần mỗi job, rồi tới 20 worker tra nó cho từng file. Danh sách thường rỗng, nên trường hợp đó phải gần như miễn phí, và đường tra không được lấy khóa nào ([dòng 34-40](../../code/mdd/SkipByHashLookup.h#L34-L40)).

**Cách làm.** Bên nạp dựng bảng mới xong rồi mới công bố con trỏ tới nó bằng store `release`. Worker đọc con trỏ bằng load `acquire` rồi mới dùng bảng:

<p align="center">
  <img src="../../images/snapshot_publish.svg" alt="Load() dựng bảng hash, ghi cờ sha1, cất bảng vào danh sách giữ lại, rồi store release con trỏ; worker load acquire con trỏ rồi tra bảng không khóa">
</p>

- **Bên nạp**, `Load()`, dựng `HashMap` từ SQLite rồi gọi `Publish()` ([`SkipByHashLookup.cpp`, dòng 73-187](../../code/mdd/SkipByHashLookup.cpp#L73-L187)). `Publish()` ghi `_hasSha1` bằng `relaxed`, cất bảng vào `_retired`, rồi mới store `release` con trỏ `_active` ([dòng 43-71](../../code/mdd/SkipByHashLookup.cpp#L43-L71)).
- **Worker** load `acquire` con trỏ. Null nghĩa là danh sách rỗng, nên đường tra lúc đó chỉ tốn một lệnh đọc và một lệnh so sánh ([dòng 193-208](../../code/mdd/SkipByHashLookup.cpp#L193-L208)).
- **Cờ `_hasSha1` đi kèm con trỏ.** Nó được ghi trước store `release` và đọc sau load `acquire`, nên `relaxed` là đủ ([dòng 210-218](../../code/mdd/SkipByHashLookup.cpp#L210-L218)). Comment ở dòng 51-53 nói đúng điều này: chính store `release` giữ thứ tự cho cả hai.

Store `release` là thứ làm cho mọi node và bucket `Load()` đã dựng hiện ra với worker trước khi worker dùng con trỏ. Nếu store con trỏ chỉ là `relaxed`, ARM64 được phép cho lần ghi con trỏ hiện ra trước các lần ghi node, và worker đọc phải bucket chưa khởi tạo. CPU x86 không làm vậy, nhưng compiler vẫn được phép đổi thứ tự.

Bảng cũ được giữ trong `_retired` tới khi process thoát, mỗi lần quét thêm một bảng ([`SkipByHashLookup.h`, dòng 138-143](../../code/mdd/SkipByHashLookup.h#L138-L143)). Lý do: một worker có thể vẫn đang tra bảng cũ, và không có cách rẻ để biết lúc nó rời đi. Đổi lại, không bao giờ có use-after-free.

Baseline của diff scan, đối tượng `HashDbLookup` trong [`database.cpp`](../../code/mdd/database.cpp#L228-L246), chọn cách ngược lại: công bố một `shared_ptr` bằng `atomic_store_explicit()` với `release` và `atomic_load_explicit()` với `acquire`. Mỗi worker giữ bản sao `shared_ptr` trong lúc tra, nên đối tượng cũ tự giải phóng khi tham chiếu cuối cùng mất đi. Cái giá là các phép atomic trên `shared_ptr` không lock-free. Chương trình dưới đây hỏi thẳng điều này:

<details>
<summary>Code</summary>

```cpp
// Whether the atomic functions on std::shared_ptr are lock-free, next to a raw pointer.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread shared_ptr_lock_free.cpp -o /tmp/shared_ptr_lock_free && /tmp/shared_ptr_lock_free

#include <atomic>
#include <cstdio>
#include <memory>

int main() {
    auto shared = std::make_shared<int>(1);
    std::atomic<const int *> raw{ shared.get() };

    std::printf("shared_ptr atomics lock-free:  %d\n", static_cast<int>(std::atomic_is_lock_free(&shared)));
    std::printf("raw pointer atomic lock-free:  %d\n", static_cast<int>(raw.is_lock_free()));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread shared_ptr_lock_free.cpp -o /tmp/shared_ptr_lock_free && /tmp/shared_ptr_lock_free
# -> shared_ptr atomics lock-free:  0
# -> raw pointer atomic lock-free:  1
```

</details>

libstdc++ thực hiện các phép này bằng một bảng khóa dùng chung, mà 20 worker sẽ đụng vào ở mỗi file. Đó là lý do `SkipByHashLookup` chọn con trỏ thường ([`SkipByHashLookup.h`, dòng 128-132](../../code/mdd/SkipByHashLookup.h#L128-L132)).

## 7. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Công bố dữ liệu qua một cờ hay một con trỏ | Store `release`, ghép với load `acquire` |
| Công bố nhiều lần ghi `relaxed` cùng lúc | Fence `release`, rồi một store `relaxed` |
| Mở khóa tự viết, như spinlock | Store `release` |
| Phép đọc rồi ghi vừa công bố vừa nhận | [`acq_rel`](../acq_rel/acq_rel.md) |
| Ghi biến của mình rồi đọc biến của thread khác | Không đủ. Dùng [`seq_cst`](../seq_cst/seq_cst.md) |

</div>

## 8. Sai lầm thường gặp

- **Công bố dữ liệu bằng store `relaxed`.** Trên x86 thường vẫn chạy đúng, nên lỗi chỉ lộ ra trên ARM hay dưới TSan (mục 4).
- **Ghi dữ liệu sau store `release`.** Rào chỉ giữ những lần ghi viết trước store. Lần ghi sau store không được công bố.
- **Cắt release sequence bằng một store thường.** Một `store()` chen vào giữa, kể cả từ thread khác, làm load `acquire` đọc giá trị sau đó không còn synchronizes-with store `release` ban đầu (mục 5).
- **Đặt fence `release` sau store.** Fence chỉ có tác dụng với các store nằm sau nó.

## 9. Tóm tắt nhanh (cheat sheet)

- **Bảo đảm**: lần đọc ghi phía trước không được thực hiện sau store. Load `acquire` đọc được giá trị của store thì thấy mọi thứ ghi trước nó.
- **Không bảo đảm**: lần đọc ghi phía sau vẫn có thể chạy trước store.
- **Release sequence**: mọi phép đọc rồi ghi nối tiếp store `release` vẫn giữ quan hệ công bố của nó.
- **x86**: `mov`. Fence `release` không sinh lệnh nào.
- **ARM64**: `STLR`. Fence `release` là `DMB ISH`.
- **Mẫu dùng thật**: công bố snapshot bảng hash của mdproxy (`SkipByHashLookup`), đặt cạnh cách công bố bằng `shared_ptr` của baseline diff scan.

## 10. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (release operation, release sequence, release-acquire ordering), [`std::atomic_thread_fence`](https://en.cppreference.com/w/cpp/atomic/atomic_thread_fence).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html).
- MDD, submodule `xplat` commit `ef72e483`: `client/infection/SkipByHashLookup.cpp`, `client/infection/SkipByHashLookup.h`, `client/infection/database.cpp`, chép nguyên văn vào [`code/mdd/`](../../code/mdd/) của memory-order.
