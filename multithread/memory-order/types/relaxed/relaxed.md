# memory_order_relaxed

> Note này đọc sau [memory-order.md](../../memory-order.md), nhất là mục 3 về thứ tự sửa đổi và happens-before. Điều đáng ngạc nhiên nhất: `relaxed` không hứa gì về thứ tự giữa các biến, nhưng vẫn hứa một thứ tự cho từng biến. Ba thread đọc một biến đang bị ghi 50 triệu lần chưa lần nào thấy giá trị lùi lại (mục 4).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Mã máy ARM64 lấy từ cross compiler GCC `11.4` trong container Ubuntu 22.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK dùng chung bản chép trong [`code/`](../../code/) của memory-order và [`code/`](../../../atomic/code/) của atomic, giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**`memory_order_relaxed`** là memory order yếu nhất. Phép atomic vẫn nguyên tử và vẫn theo thứ tự sửa đổi của biến, nhưng không tạo thứ tự nào với các lần đọc ghi khác.

> `relaxed` giữ cho một biến đúng. Nó không giữ cho thread khác thấy những gì mình làm trước hay sau phép đó.

Ba điều quan trọng nhất:

- **Là gì**: atomic không kèm thứ tự. Trên x86, load và store `relaxed` là `mov`, phép đọc rồi ghi là một lệnh `lock`. Trên ARM64, load và store là `LDR` và `STR` thường (mục 3).
- **Để làm gì**: bộ đếm, số thứ tự, cờ dừng, tức những giá trị mà bên đọc không dựa vào để đọc tiếp dữ liệu khác (mục 7).
- **Vì sao phải hiểu kỹ**: store `relaxed` không công bố được dữ liệu. Code dùng nó để truyền dữ liệu vẫn chạy đúng trên x86, rồi hỏng trên ARM (mục 5).

## 2. Bảo đảm

`relaxed` giữ đúng ba điều:

- **Nguyên tử.** Không thread nào đọc ra giá trị dở dang, và phép đọc rồi ghi không làm mất lần cộng nào (mục 2.1 của [atomic.md](../../../atomic/atomic.md)).
- **Coherence.** Mọi lần ghi vào biến nằm trên một thứ tự sửa đổi mà mọi thread cùng thấy. Một thread không bao giờ đọc ra giá trị cũ hơn giá trị nó đã đọc (mục 3.1 của [memory-order.md](../../memory-order.md)).
- **Không có giá trị từ hư không.** Chuẩn cấm các giá trị out-of-thin-air, tức giá trị mà lần đọc tự sinh ra cho chính nó qua một vòng phụ thuộc ([atomics.order]/8 trong [bản nháp chuẩn](https://eel.is/c++draft/atomics.order#8)).

Ngoài ra, chuẩn khuyến nghị lần ghi atomic hiện ra với các lần đọc sau một khoảng thời gian hợp lý ([atomics.order]/13). Nhờ khuyến nghị này, một vòng lặp đọc cờ `relaxed` rồi sẽ thấy cờ được bật, còn vòng lặp đọc cờ thường thì có thể quay mãi (mục 2.2 của [atomic.md](../../../atomic/atomic.md)).

`relaxed` không cho hai điều:

- **Thứ tự với biến khác.** Thread A ghi `x` rồi ghi `y` bằng `relaxed`, thread B vẫn có thể thấy `y` mới trong khi `x` còn cũ. Compiler được đổi thứ tự hai lần ghi đó, và CPU ARM cũng vậy.
- **Synchronizes-with.** Store `relaxed` không tạo happens-before với bên đọc, nên không công bố được dữ liệu đã ghi trước nó (mục 5).

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của load, store và `fetch_add()` với `relaxed`. Bản x86 build trên máy đo. Ba bản ARM64 build trong container Ubuntu 22.04 có gói `g++-aarch64-linux-gnu`:

<details>
<summary>Code</summary>

```cpp
// What relaxed operations compile to. Compile only, then disassemble:
//   g++ -std=c++17 -O2 -c relaxed_codegen.cpp && objdump -d --no-show-raw-insn -C relaxed_codegen.o

#include <atomic>

std::atomic<int> a;

int load_relaxed() { return a.load(std::memory_order_relaxed); }
void store_relaxed(int v) { a.store(v, std::memory_order_relaxed); }
int add_relaxed() { return a.fetch_add(1, std::memory_order_relaxed); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c relaxed_codegen.cpp && objdump -d --no-show-raw-insn -C relaxed_codegen.o
# -> relaxed_codegen.o:     file format elf64-x86-64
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
# -> 0000000000000010 <store_relaxed(int)>:
# ->   10:   endbr64
# ->   14:   mov    %edi,0x0(%rip)        # 1a <store_relaxed(int)+0xa>
# ->   1a:   ret
# ->   1b:   nopl   0x0(%rax,%rax,1)
# ->
# -> 0000000000000020 <add_relaxed()>:
# ->   20:   endbr64
# ->   24:   mov    $0x1,%eax
# ->   29:   lock xadd %eax,0x0(%rip)        # 31 <add_relaxed()+0x11>
# ->   31:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c relaxed_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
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
# -> 0000000000000010 <store_relaxed(int)>:
# ->   10:   adrp    x1, 0 <load_relaxed()>
# ->   14:   add     x1, x1, #0x0
# ->   18:   str     w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_relaxed()>:
# ->   20:   stp     x29, x30, [sp, #-16]!
# ->   24:   adrp    x1, 0 <load_relaxed()>
# ->   28:   mov     w0, #0x1                        // #1
# ->   2c:   mov     x29, sp
# ->   30:   add     x1, x1, #0x0
# ->   34:   bl      0 <__aarch64_ldadd4_relax>
# ->   38:   ldp     x29, x30, [sp], #16
# ->   3c:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c relaxed_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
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
# -> 0000000000000010 <store_relaxed(int)>:
# ->   10:   adrp    x1, 0 <load_relaxed()>
# ->   14:   add     x1, x1, #0x0
# ->   18:   str     w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_relaxed()>:
# ->   20:   adrp    x1, 0 <load_relaxed()>
# ->   24:   add     x1, x1, #0x0
# ->   28:   ldxr    w0, [x1]
# ->   2c:   add     w2, w0, #0x1
# ->   30:   stxr    w3, w2, [x1]
# ->   34:   cbnz    w3, 28 <add_relaxed()+0x8>
# ->   38:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c relaxed_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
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
# -> 0000000000000010 <store_relaxed(int)>:
# ->   10:   adrp    x1, 0 <load_relaxed()>
# ->   14:   add     x1, x1, #0x0
# ->   18:   str     w0, [x1]
# ->   1c:   ret
# ->
# -> 0000000000000020 <add_relaxed()>:
# ->   20:   adrp    x1, 0 <load_relaxed()>
# ->   24:   mov     w0, #0x1                        // #1
# ->   28:   add     x1, x1, #0x0
# ->   2c:   ldadd   w0, w0, [x1]
# ->   30:   ret
```

</details>

<div align="center">

| Phép `relaxed` | x86-64 | ARM64 mặc định | ARM64 ARMv8.0 | ARM64 LSE |
|:---|:---|:---|:---|:---|
| `load()` | `mov` | `LDR` | `LDR` | `LDR` |
| `store()` | `mov` | `STR` | `STR` | `STR` |
| `fetch_add()` | `lock xadd` | Gọi `__aarch64_ldadd4_relax` | `LDXR`, `STXR`, `cbnz` | `LDADD` |

</div>

- **Load và store `relaxed` là lệnh đọc ghi thường.** Phần "atomic" nằm ở compiler: nó không được bỏ, gộp hay tách các lần đọc ghi đó. Trên cả hai kiến trúc, một lần đọc ghi căn lề tới 8 byte vốn đã nguyên tử.
- **`fetch_add()` vẫn cần lệnh nguyên tử.** Trên x86, `lock xadd` là một rào đầy đủ dù order là `relaxed`, nên ở đây `relaxed` không rẻ hơn `seq_cst`. Trên ARM64 thì khác: `relaxed` dùng `LDADD`, còn `seq_cst` dùng `LDADDAL`, bản kèm cả acquire lẫn release.

## 4. Coherence

Chương trình dưới đây cho một thread ghi `1, 2, 3, ...` vào `x` bằng store `relaxed`, trong lúc ba thread khác đọc `x` liên tục bằng load `relaxed` và đếm số lần thấy giá trị lùi lại:

<details>
<summary>Code</summary>

```cpp
// Relaxed still keeps one order per variable (coherence). A writer stores
// 1, 2, 3, ... into x with relaxed stores while three readers load x with
// relaxed loads. A reader may skip values, but it never sees x go back to an
// older one.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread relaxed_coherence.cpp -o /tmp/relaxed_coherence && /tmp/relaxed_coherence

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

constexpr long writes = 50000000;

static std::atomic<long> x{0};
static std::atomic<bool> done{false};

int main() {
    std::vector<long> changes(3), backwards(3);
    std::vector<std::thread> readers;
    for (int r = 0; r < 3; ++r)
        readers.emplace_back([&, r] {
            long last = 0;
            while (!done.load(std::memory_order_relaxed)) {
                long now = x.load(std::memory_order_relaxed);
                if (now < last)
                    ++backwards[r];
                if (now != last)
                    ++changes[r];
                last = now;
            }
        });
    std::thread writer([] {
        for (long i = 1; i <= writes; ++i)
            x.store(i, std::memory_order_relaxed);
        done.store(true, std::memory_order_relaxed);
    });
    writer.join();
    for (auto& t : readers)
        t.join();
    for (int r = 0; r < 3; ++r)
        std::printf("reader %d: saw x change %8ld times, saw it go backwards %ld times\n", r, changes[r], backwards[r]);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread relaxed_coherence.cpp -o /tmp/relaxed_coherence && /tmp/relaxed_coherence
# -> reader 0: saw x change    58559 times, saw it go backwards 0 times
# -> reader 1: saw x change    69103 times, saw it go backwards 0 times
# -> reader 2: saw x change    72586 times, saw it go backwards 0 times
```

</details>

Qua bốn lần chạy, không thread nào thấy `x` lùi lại. Mỗi thread thấy `x` đổi từ 58559 tới 130243 lần, tức bỏ qua phần lớn trong 50 triệu giá trị, vì một lần đọc chỉ lấy giá trị mới nhất lúc đó. Coherence không bắt phần cứng làm thêm việc gì: cache coherence của x86 và ARM64 vốn đã giữ một thứ tự cho mỗi địa chỉ. Compiler cũng không được gộp hai lần đọc atomic thành một, nên thứ tự đó đi nguyên tới chương trình.

## 5. Không có happens-before

Mẫu sai hay gặp nhất là dùng một cờ `relaxed` để báo dữ liệu đã sẵn sàng:

```cpp
box.id = 7;                                    // plain write
ready.store(true, std::memory_order_relaxed);  // BUG: does not publish box
```

Bên đọc thấy `ready` là `true` vẫn chưa chắc thấy `box` mới. Compiler được đẩy lần ghi `box` xuống sau lần ghi `ready` (mục 2.1 của [memory-order.md](../../memory-order.md)), và CPU ARM được cho lần ghi `ready` hiện ra trước. Trên x86, CPU không đổi thứ tự hai lần ghi, nên chương trình thường vẫn in đúng. ThreadSanitizer vẫn báo data race cho mẫu này, vì không có happens-before nào giữa lần ghi và lần đọc `box` (mục 3.2 của [memory-order.md](../../memory-order.md)). Muốn công bố dữ liệu thì dùng store [`release`](../release/release.md) và load [`acquire`](../acquire/acquire.md).

## 6. Ứng dụng trên DTK và MDD

### 6.1. Vé hủy thao tác trên ổ

**Bài toán.** Khi một ổ được cắm vào, DTK chạy một chuỗi việc dài với Central Management: kiểm tra ổ đã enroll chưa, gửi report, rồi đồng bộ setting ([`FlashManager.cpp`, dòng 1568-1625](../../../atomic/code/dtk/FlashManager.cpp#L1568-L1625)). Giữa chừng, ổ có thể bị rút, hoặc người dùng bấm Confirm trên UI để enroll ổ. Bên đó phải bảo thao tác dừng, rồi chờ nó buông `USBProcess` của ổ trước khi xóa hay dùng lại. Bản cũ được chép tay vào năm chỗ, và bên chờ giữ `_mUsbProcess` của `FlashManager` suốt lúc thao tác kia chạy, nên mọi việc khác cần khóa đó đều đứng lại ([`DriveOperations.h`, dòng 11-23](../../code/dtk/DriveOperations.h#L11-L23)).

**Cách làm.** `drive_op::Registry` giữ thao tác đang chạy của từng ổ. Nó có mutex riêng và không biết gì về khóa của `FlashManager`. Mỗi thao tác có một `State` gồm `std::atomic<bool> cancel` và `bool released`, trong đó `released` được mutex của registry bảo vệ ([dòng 28-31](../../code/dtk/DriveOperations.h#L28-L31)):

- **Lấy ổ** bằng `TryBegin()`, nhận về một `Scope`. Destructor của `Scope` gọi `End()`, nên ổ được trả ở mọi đường thoát ([dòng 34-90](../../code/dtk/DriveOperations.h#L34-L90)).
- **Yêu cầu dừng** là `cancel.store(true, relaxed)` ([dòng 93-102](../../code/dtk/DriveOperations.h#L93-L102)). Thao tác gọi `Cancelled()`, một load `relaxed`, giữa các bước ([dòng 58](../../code/dtk/DriveOperations.h#L58)). Phần việc dài chạy mà không giữ `_mUsbProcess` ([`FlashManager.cpp`, dòng 1579-1622](../../../atomic/code/dtk/FlashManager.cpp#L1579-L1622)).
- **Chờ kết thúc** là chờ condition variable tới khi `released` thành `true` ([dòng 106-113](../../code/dtk/DriveOperations.h#L106-L113)). `End()` đặt `released = true` dưới mutex rồi `notify_all()`, và không lấy khóa nào khác ([dòng 122-133](../../code/dtk/DriveOperations.h#L122-L133)).

`relaxed` đủ cho `cancel` vì cờ không chở dữ liệu nào. Thấy cờ trễ chỉ làm thao tác chạy thêm một bước rồi mới dừng. Thứ cần thứ tự là "thao tác đã buông `USBProcess`", vì eject chờ xong là xóa ngay `USBProcess` đó ([`FlashManager.cpp`, dòng 799-805](../../../atomic/code/dtk/FlashManager.cpp#L799-L805)). Thứ tự này đi qua mutex của registry: `End()` ghi `released` rồi mở khóa, `WaitReleased()` khóa lại rồi mới đọc. Vì vậy mọi việc thao tác đã làm với `USBProcess` happens-before lúc eject xóa nó. Eject có thể đang giữ `_mUsbProcess` trong lúc chờ ([dòng 766](../../../atomic/code/dtk/FlashManager.cpp#L766)), nhưng `End()` không cần khóa đó, nên không có deadlock.

### 6.2. Hai cách viết cờ hủy

MDD có một cờ hủy cùng vai trò cho lượt cập nhật engine. `CooperativeCancellationToken` chỉ ghi nhận yêu cầu hủy, và bên làm việc tự kiểm cờ giữa các gói, các lần thử lại và các pha ([`CooperativeCancellationToken.h`, dòng 3-6](../../code/mdd/CooperativeCancellationToken.h#L3-L6)). Khác với DTK, nó ghi cờ bằng `release` và đọc bằng `acquire` ([dòng 14-21](../../code/mdd/CooperativeCancellationToken.h#L14-L21)).

Cả hai cách đều đúng, và khác nhau ở chỗ cờ có chở dữ liệu hay không:

- **Cờ không chở gì thì `relaxed` là đủ.** Bên làm việc chỉ cần biết có yêu cầu dừng, không đọc thêm gì do bên hủy ghi.
- **Cờ chở dữ liệu thì cần `release` và `acquire`.** Ví dụ bên hủy ghi lý do hủy rồi mới bật cờ, và bên làm việc đọc lý do sau khi thấy cờ. Chỉ cặp `release`, `acquire` bảo đảm bên làm việc thấy đúng lý do đó.
- **Trên x86, hai cách là cùng một mã máy.** Load và store đều là `mov` (mục 3). Trên ARM64, cách của MDD dùng `LDAR` và `STLR` thay cho `LDR` và `STR`.

Các bộ đếm trong MDD là ứng dụng `relaxed` hay gặp nhất: giới hạn số handler của `MsgServer` và tổng byte kết quả của `TaskProcessor` (mục 6 của [atomic.md](../../../atomic/atomic.md)).

## 7. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Có dùng `relaxed` được không |
|:---|:---|
| Bộ đếm thống kê, số thứ tự, tiến độ | Được |
| Cờ dừng mà bên đọc không đọc thêm gì | Được |
| Tìm max, giới hạn tần suất bằng vòng CAS | Được ([cas.md](../../../atomic/cas/cas.md)) |
| Cờ báo dữ liệu đã sẵn sàng | Không. Dùng `release` và `acquire` |
| Con trỏ tới object vừa dựng xong | Không. Dùng `release` và `acquire` |
| Giảm bộ đếm tham chiếu khi bên về 0 xóa object | Không. Dùng [`acq_rel`](../acq_rel/acq_rel.md) |

</div>

## 8. Sai lầm thường gặp

- **Dùng `relaxed` để báo dữ liệu đã sẵn sàng.** Bên đọc thấy cờ mà chưa chắc thấy dữ liệu (mục 5).
- **Tin rằng hai biến `relaxed` được thấy theo thứ tự ghi.** Coherence chỉ áp dụng cho từng biến (mục 2).
- **Nghĩ `fetch_add()` với `relaxed` rẻ hơn trên x86.** Nó vẫn là `lock xadd`, cùng lệnh với `seq_cst` (mục 3).
- **Kiểm code `relaxed` bằng cách chạy trên x86.** x86 không đổi thứ tự hai lần ghi, nên lỗi công bố dữ liệu không lộ ra. Dùng ThreadSanitizer.

## 9. Tóm tắt nhanh (cheat sheet)

- **Bảo đảm**: nguyên tử, coherence cho từng biến, không có giá trị từ hư không.
- **Không bảo đảm**: thứ tự với biến khác, synchronizes-with.
- **x86**: load và store là `mov`, phép đọc rồi ghi là `lock xadd` như mọi order khác.
- **ARM64**: `LDR`, `STR`, và `LDADD` hay cặp `LDXR`, `STXR` cho phép đọc rồi ghi.
- **Dùng cho**: bộ đếm, số thứ tự, cờ không chở dữ liệu.
- **Mẫu dùng thật**: vé hủy thao tác của DTK (`DriveOperations.h`), đặt cạnh cờ hủy `release`, `acquire` của MDD (`CooperativeCancellationToken.h`).

## 10. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (relaxed ordering, modification order).
- Bản nháp chuẩn C++: [[atomics.order]](https://eel.is/c++draft/atomics.order) (đoạn 8 về giá trị out-of-thin-air, đoạn 13 về thời gian hiện ra).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html).
- DTK, repo `mdd-drive-toolkit` commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/DriveOperations.h` trong [`code/dtk/`](../../code/dtk/) của memory-order, và `NewMetaDefender-Drive-Creator/FlashManager.cpp` trong [`code/dtk/`](../../../atomic/code/dtk/) của atomic.
- MDD, submodule `mdd-drive-backend` commit `375c98f2`: `update/infrastructure/CooperativeCancellationToken.h`, chép nguyên văn vào [`code/mdd/`](../../code/mdd/) của memory-order.
