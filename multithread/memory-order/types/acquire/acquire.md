# memory_order_acquire

> Note này đọc sau [memory-order.md](../../memory-order.md), và thường đọc cùng note [`release`](../release/release.md). Điều đáng ngạc nhiên nhất: trên x86, load `acquire` chỉ là một lệnh `mov`, giống hệt load `relaxed` (mục 3). Vậy mà đổi load `acquire` thành `relaxed` ở bên đọc thì ThreadSanitizer báo data race, dù bên ghi vẫn dùng `release` (mục 4).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Mã máy ARM64 lấy từ cross compiler GCC `11.4` trong container Ubuntu 22.04 và GCC `13.3` trong container Ubuntu 24.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD dùng chung bản chép trong [`code/mdd/`](../../code/mdd/) của memory-order, giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**`memory_order_acquire`** dùng cho load và phép đọc rồi ghi. Nó cấm mọi lần đọc ghi viết sau nó trong cùng thread bị thực hiện trước nó.

> `acquire` là nửa đọc của một cặp. Nó chỉ tạo happens-before khi đọc được giá trị do một phép `release` ghi.

Ba điều quan trọng nhất:

- **Là gì**: một load kèm rào một chiều. Trên x86 là `mov`, trên ARM64 là `LDAR`, và từ GCC 13 trên ARMv8.3 là `LDAPR` (mục 3).
- **Để làm gì**: nhận dữ liệu đã được công bố. Đọc một cờ hay một con trỏ, rồi đọc dữ liệu đi kèm nó (mục 5).
- **Vì sao phải hiểu kỹ**: thiếu nửa `release` ở bên ghi, hay dùng `relaxed` ở bên đọc, thì không có happens-before (mục 4). `acquire` cũng không chặn một lần ghi phía trước tụt xuống sau nó, nên không thay được `seq_cst` (mục 2).

## 2. Bảo đảm

Một load `acquire` hứa hai điều:

- **Rào một chiều.** Không lần đọc ghi nào viết sau load trong cùng thread được thực hiện trước load. Compiler không được kéo chúng lên, và CPU cũng vậy (hình ở mục 4 của [memory-order.md](../../memory-order.md)).
- **Synchronizes-with.** Load đọc được giá trị do một store `release` ghi, hay giá trị của một release sequence bắt đầu từ store đó, thì mọi thứ thread kia ghi trước store `release` đều thấy được sau load ([cppreference](https://en.cppreference.com/w/cpp/atomic/memory_order)).

Load `acquire` không hứa điều ngược lại. Lần đọc ghi viết trước nó vẫn có thể bị thực hiện sau nó. Vì vậy cặp "store `x`, rồi load `acquire` `y`" vẫn có thể bị đổi chỗ, và đó là lý do phép thử store buffer vẫn thấy cả hai thread cùng đọc 0 với `release` và `acquire` (mục 2.2 của [memory-order.md](../../memory-order.md)).

Ba dạng khác của `acquire`:

- **Phép đọc rồi ghi với `acquire`**, như `fetch_add(1, acquire)`: phần đọc là `acquire`, phần ghi là `relaxed`. Khóa thử bằng compare-and-swap dùng dạng này khi thành công ([cas.md](../../../atomic/cas/cas.md)).
- **Fence `acquire`**, `std::atomic_thread_fence(std::memory_order_acquire)`, đặt sau một load `relaxed`. Nó cho mọi load `relaxed` trước fence tác dụng như load `acquire`.
- **Lấy mutex.** `lock()` có ngữ nghĩa `acquire`, nên thread vừa lấy mutex thấy mọi thứ thread trước đã ghi trước `unlock()`.

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của load `relaxed`, load `acquire`, `fetch_add()` với `acquire`, và fence `acquire`:

<details>
<summary>Code</summary>

```cpp
// What acquire operations compile to, next to a relaxed load. Compile only,
// then disassemble:
//   g++ -std=c++17 -O2 -c acquire_codegen.cpp && objdump -d --no-show-raw-insn -C acquire_codegen.o

#include <atomic>

std::atomic<int> a;

int load_relaxed() { return a.load(std::memory_order_relaxed); }
int load_acquire() { return a.load(std::memory_order_acquire); }
int add_acquire() { return a.fetch_add(1, std::memory_order_acquire); }
void fence_acquire() { std::atomic_thread_fence(std::memory_order_acquire); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c acquire_codegen.cpp && objdump -d --no-show-raw-insn -C acquire_codegen.o
# -> acquire_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load_relaxed()>:
# ->    0:   endbr64
# ->    4:   mov    0x0(%rip),%eax        # a <load_relaxed()+0xa>
# ->    a:   ret
# ->    b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000010 <load_acquire()>:
# ->   10:   endbr64
# ->   14:   mov    0x0(%rip),%eax        # 1a <load_acquire()+0xa>
# ->   1a:   ret
# ->   1b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000020 <add_acquire()>:
# ->   20:   endbr64
# ->   24:   mov    $0x1,%eax
# ->   29:   lock xadd %eax,0x0(%rip)        # 31 <add_acquire()+0x11>
# ->   31:   ret
# ->   32:   data16 cs nopw 0x0(%rax,%rax,1)
# ->   3d:   nopl   (%rax)
# ->
# -> 0000000000000040 <fence_acquire()>:
# ->   40:   endbr64
# ->   44:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c acquire_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load_relaxed()>:
# ->    0:   adrp    x0, 0 <load_relaxed()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldr     w0, [x0]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_acquire()>:
# ->   10:   adrp    x0, 0 <load_relaxed()>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_acquire()>:
# ->   20:   stp     x29, x30, [sp, #-16]!
# ->   24:   adrp    x1, 0 <load_relaxed()>
# ->   28:   mov     w0, #0x1                        // #1
# ->   2c:   mov     x29, sp
# ->   30:   add     x1, x1, #0x0
# ->   34:   bl      0 <__aarch64_ldadd4_acq>
# ->   38:   ldp     x29, x30, [sp], #16
# ->   3c:   ret
# ->
# -> 0000000000000040 <fence_acquire()>:
# ->   40:   dmb     ishld
# ->   44:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c acquire_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load_relaxed()>:
# ->    0:   adrp    x0, 0 <load_relaxed()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldr     w0, [x0]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_acquire()>:
# ->   10:   adrp    x0, 0 <load_relaxed()>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_acquire()>:
# ->   20:   adrp    x1, 0 <load_relaxed()>
# ->   24:   add     x1, x1, #0x0
# ->   28:   ldaxr   w0, [x1]
# ->   2c:   add     w2, w0, #0x1
# ->   30:   stxr    w3, w2, [x1]
# ->   34:   cbnz    w3, 28 <add_acquire()+0x8>
# ->   38:   ret
# ->   3c:   nop
# ->
# -> 0000000000000040 <fence_acquire()>:
# ->   40:   dmb     ishld
# ->   44:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c acquire_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load_relaxed()>:
# ->    0:   adrp    x0, 0 <load_relaxed()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldr     w0, [x0]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_acquire()>:
# ->   10:   adrp    x0, 0 <load_relaxed()>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldar    w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_acquire()>:
# ->   20:   adrp    x1, 0 <load_relaxed()>
# ->   24:   mov     w0, #0x1                        // #1
# ->   28:   add     x1, x1, #0x0
# ->   2c:   ldadda  w0, w0, [x1]
# ->   30:   ret
# ->
# -> 0000000000000034 <fence_acquire()>:
# ->   34:   dmb     ishld
# ->   38:   ret

# This build ran inside ubuntu:24.04 with g++-aarch64-linux-gnu (GCC 13.3) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.3-a -c acquire_codegen.cpp -o gcc13.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C gcc13.o
# -> gcc13.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <load_relaxed()>:
# ->    0:   adrp    x0, 0 <load_relaxed()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldr     w0, [x0]
# ->    c:   ret
# ->
# -> 0000000000000010 <load_acquire()>:
# ->   10:   adrp    x0, 0 <load_relaxed()>
# ->   14:   add     x0, x0, #0x0
# ->   18:   ldapr   w0, [x0]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_acquire()>:
# ->   20:   adrp    x1, 0 <load_relaxed()>
# ->   24:   mov     w0, #0x1                        // #1
# ->   28:   add     x1, x1, #0x0
# ->   2c:   ldadda  w0, w0, [x1]
# ->   30:   ret
# ->
# -> 0000000000000034 <fence_acquire()>:
# ->   34:   dmb     ishld
# ->   38:   ret
```

</details>

<div align="center">

| Phép | x86-64 | ARM64 mặc định | ARM64 ARMv8.0 | ARM64 LSE | GCC 13, ARMv8.3 |
|:---|:---|:---|:---|:---|:---|
| Load `relaxed` | `mov` | `LDR` | `LDR` | `LDR` | `LDR` |
| Load `acquire` | `mov` | `LDAR` | `LDAR` | `LDAR` | `LDAPR` |
| `fetch_add()` với `acquire` | `lock xadd` | Gọi `__aarch64_ldadd4_acq` | `LDAXR`, `STXR`, `cbnz` | `LDADDA` | `LDADDA` |
| Fence `acquire` | Không sinh lệnh | `DMB ISHLD` | `DMB ISHLD` | `DMB ISHLD` | `DMB ISHLD` |

</div>

- **Trên x86, `acquire` chỉ là một ràng buộc cho compiler.** CPU x86 không bao giờ cho lần đọc ghi phía sau một load chạy trước nó, nên không cần lệnh nào. Load `acquire` và load `relaxed` ra cùng một `mov`.
- **Trên ARM64, `acquire` là một lệnh load riêng.** `LDAR` tự mang rào một chiều, không cần lệnh `DMB` đi kèm. Chỉ fence `acquire` mới sinh `DMB ISHLD`.
- **`LDAPR` yếu hơn `LDAR`, đúng ở chỗ `acquire` được phép yếu hơn `seq_cst`.** `LDAR` không được thực hiện trước một `STLR` viết trước nó, kể cả khi hai lệnh tới hai địa chỉ khác nhau. `LDAPR` thì được ([Arm, Load-Acquire and Store-Release instructions](https://developer.arm.com/documentation/102336/0100/Load-Acquire-and-Store-Release-instructions)). C++ không đòi hỏi điều đó ở `acquire`, nên từ GCC 13 và LLVM 16, compiler dùng `LDAPR` khi CPU có tính năng RCpc ([Arm, Enabling RCpc in GCC and LLVM](https://developer.arm.com/community/arm-community-blogs/b/tools-software-ides-blog/posts/enabling-rcpc-in-gcc-and-llvm)). Load `seq_cst` vẫn là `LDAR` (note [`seq_cst`](../seq_cst/seq_cst.md)).

## 4. Một nửa của cặp

Chương trình dưới đây cho một thread ghi dữ liệu vào một struct thường rồi bật cờ bằng store `release`. Thread kia chờ cờ rồi đọc struct. Bên ghi luôn dùng `release`, còn bên đọc lần lượt dùng load `relaxed` và load `acquire`:

<details>
<summary>Code</summary>

```cpp
// Half of a release/acquire pair is not enough. A producer fills a plain
// struct, then sets a flag; a consumer waits for the flag, then reads the
// struct. The store is always release; the load is relaxed or acquire.
// Only the full pair gives the consumer's reads a happens-before edge to the
// producer's writes, and ThreadSanitizer reports a data race without it.
//
// Build and run (GCC 11's ThreadSanitizer needs ASLR off on recent kernels):
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./acquire_half.cpp -o /tmp/acquire_half
//   setarch -R /tmp/acquire_half relaxed
//   setarch -R /tmp/acquire_half acquire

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
    std::memory_order load_order = relaxed ? std::memory_order_relaxed : std::memory_order_acquire;

    std::thread producer([&] {
        box.id = 7;
        std::strcpy(box.text, "hello");
        ready.store(true, std::memory_order_release);
    });
    while (!ready.load(load_order)) {
    }
    std::printf("%s load: got message %d '%s'\n", relaxed ? "relaxed" : "acquire", box.id, box.text);
    producer.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./acquire_half.cpp -o /tmp/acquire_half
setarch -R /tmp/acquire_half relaxed 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> WARNING: ThreadSanitizer: data race (pid=288429)
# -> SUMMARY: ThreadSanitizer: data race acquire_half.cpp:36 in main
# -> relaxed load: got message 7 'hello'
setarch -R /tmp/acquire_half acquire 2>&1 | grep -E "WARNING|SUMMARY|got message"
# -> acquire load: got message 7 'hello'
```

</details>

- **Load `relaxed`**: chương trình vẫn in đúng message, vì trên x86 không có gì đổi thứ tự. ThreadSanitizer vẫn báo data race ở dòng 36, dòng đọc `box`, vì store `release` chỉ synchronizes-with một load `acquire`.
- **Load `acquire`**: không còn báo cáo nào. Store `release` synchronizes-with load `acquire`, nên lần ghi `box` happens-before lần đọc `box`.

Note [`release`](../release/release.md) chạy phép thử ngược lại: bên đọc giữ `acquire`, bên ghi đổi sang `relaxed`. Kết quả cũng là một data race.

## 5. Ứng dụng trong MDD

**Bài toán.** Trang Engines của UI hỏi trạng thái engine mỗi 2 giây, và mỗi lần lại cần biết My OPSWAT Central Management (CM) có đủ mới không. Câu hỏi đó là một HTTP GET tới CM, chạy dưới `_op_mutex`, mutex mà đồng bộ report, tải firmware và enrollment cũng cần. Comment trong code ghi lại chuyện xảy ra khi CM không trả lời ([`OcmService.cpp`, dòng 780-793](../../code/mdd/OcmService.cpp#L780-L793)):

- Mỗi lần hỏi chờ hết timeout 10 giây trong lúc giữ `_op_mutex`.
- Mỗi phút chỉ 6 lần hỏi được phục vụ, trong khi 30 lần kéo tới.
- Các handler đứng chờ, mỗi cái giữ một chỗ trong giới hạn 256 của `MsgServer` (mục 6.1 của [atomic.md](../../../atomic/atomic.md)).
- Mười phút sau, `MsgServer` từ chối bốn trên năm message, và danh sách engine trên màn hình nhấp nháy.

**Cách làm.** Bản sửa có ba phần, mỗi phần một việc ([dòng 794-813](../../code/mdd/OcmService.cpp#L794-L813)):

- **Hỏi supervisor trước.** Supervisor kết nối đã biết CM không tới được thì hàm trả `false` ngay, không chờ, không khóa. Phần này sửa đúng lỗi ở trên.
- **Cache 60 giây.** CM còn kết nối thì trả lời trong vài mili giây, nhưng không có cache thì mỗi phút vẫn lấy `_op_mutex` 30 lần.
- **Mỗi lúc chỉ một lần hỏi.** CM còn được coi là kết nối mà ngừng trả lời thì chỉ một thread chờ hết timeout ([cas.md](../../../atomic/cas/cas.md)).

Cache dùng atomic và cố ý không nằm dưới `_op_mutex`. Đọc cache qua chính mutex đó thì người đọc lại xếp hàng sau đúng lần hỏi mà cache sinh ra để tránh ([`OcmService.h`, dòng 89-99](../../code/mdd/OcmService.h#L89-L99)). Cache gồm một cờ và hai trường:

- **Bên ghi** ghi kết quả và mốc thời gian bằng `relaxed`, rồi mới store `release` cờ `_cm_version_known = true` ([`OcmService.cpp`, dòng 842-861](../../code/mdd/OcmService.cpp#L842-L861)).
- **Bên đọc** load `acquire` cờ đó. Thấy `true` thì đọc hai trường kia bằng `relaxed`, và dùng kết quả nếu nó chưa quá 60 giây ([dòng 820-828](../../code/mdd/OcmService.cpp#L820-L828)).

Load `acquire` của cờ là thứ làm cho hai lần đọc `relaxed` phía sau có nghĩa. Bên đọc thấy cờ `true` thì chắc chắn thấy kết quả và mốc thời gian của lần hỏi đã bật cờ, hoặc của một lần mới hơn. Nếu cờ được đọc bằng `relaxed`, bên đọc có thể thấy cờ `true` mà kết quả vẫn là `false` lúc khởi tạo, tức coi nhầm CM là quá cũ. Hai trường còn lại không cần `acquire`, vì chúng được đọc sau cờ, và rào của load `acquire` đã giữ chúng ở phía sau.

## 6. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Đọc cờ hay con trỏ, rồi đọc dữ liệu đi kèm | Load `acquire`, ghép với store `release` |
| Đọc nhiều giá trị `relaxed`, rồi mới cần thứ tự | Các load `relaxed`, rồi một fence `acquire` |
| Khóa thử bằng compare-and-swap | `acquire` khi thành công, `relaxed` khi thất bại |
| Ghi biến của mình rồi đọc biến của thread khác | Không đủ. Dùng [`seq_cst`](../seq_cst/seq_cst.md) |
| Đọc một bộ đếm thống kê | Không cần. Dùng [`relaxed`](../relaxed/relaxed.md) |

</div>

## 7. Sai lầm thường gặp

- **Đọc cờ bằng `relaxed` vì bên ghi đã dùng `release`.** Synchronizes-with cần cả hai nửa (mục 4).
- **Đặt fence `acquire` trước load thay vì sau.** Fence chỉ có tác dụng với các load `relaxed` nằm trước nó.
- **Dùng `acquire` để chặn "ghi rồi đọc".** Lần ghi phía trước vẫn được tụt xuống sau load `acquire` (mục 2).
- **Nghĩ `acquire` tốn kém trên x86.** Nó là `mov`. Trên ARM64 nó là `LDAR` hay `LDAPR`, vẫn không cần `DMB` (mục 3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Bảo đảm**: lần đọc ghi phía sau không được thực hiện trước load. Đọc được giá trị của một phép `release` thì thấy mọi thứ ghi trước phép đó.
- **Không bảo đảm**: lần đọc ghi phía trước vẫn có thể tụt xuống sau.
- **x86**: `mov`. Fence `acquire` không sinh lệnh nào.
- **ARM64**: `LDAR`, hoặc `LDAPR` với GCC 13 trên ARMv8.3. Fence `acquire` là `DMB ISHLD`.
- **Dùng cho**: bên đọc của mọi mẫu công bố dữ liệu, và khóa thử.
- **Mẫu dùng thật**: cache phiên bản CM của MDD (`OcmService`), cờ `release`, `acquire` chở theo hai trường `relaxed`.

## 9. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (acquire operation, release-acquire ordering, release sequence).
- Arm: [Load-Acquire and Store-Release instructions](https://developer.arm.com/documentation/102336/0100/Load-Acquire-and-Store-Release-instructions) (`LDAR`, `LDAPR`), [Enabling RCpc in GCC and LLVM](https://developer.arm.com/community/arm-community-blogs/b/tools-software-ides-blog/posts/enabling-rcpc-in-gcc-and-llvm).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html).
- MDD, submodule `mdd-drive-backend` commit `66ecb5ef`: `OCM/service/OcmService.cpp`, `OCM/service/OcmService.h`, chép nguyên văn vào [`code/mdd/`](../../code/mdd/) của memory-order.
