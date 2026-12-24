# memory_order_consume

> Note này đọc sau [memory-order.md](../../memory-order.md) và note [`acquire`](../acquire/acquire.md). Điều đáng ngạc nhiên nhất: `consume` được thiết kế để rẻ hơn `acquire` trên ARM, nhưng không compiler nào thực hiện nó. GCC dịch load `consume` thành đúng lệnh `LDAR` của `acquire` ở mọi bản build (mục 3), và C++26 đã deprecate nó (mục 4).
>
> Mã máy là output thật. Bản x86-64 build bằng GCC `11.4` trên Ubuntu 22.04.5. Bản ARM64 build bằng cross compiler GCC `11.4` trong container Ubuntu 22.04, không chạy trên máy ARM. Chương trình nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Mã nguồn Linux tra online ở tag `v6.8`.

## 1. Ý chính cần nắm

**`memory_order_consume`** là một load chỉ hứa thứ tự cho những lần đọc ghi phụ thuộc vào giá trị nó vừa đọc, ví dụ đọc tiếp qua con trỏ vừa load.

> Ý tưởng của `consume` là đúng: CPU ARM tự giữ thứ tự giữa lần đọc con trỏ và lần đọc qua con trỏ đó, không cần lệnh rào. Cái khó là compiler không giữ được chuỗi phụ thuộc qua các phép tối ưu, nên mọi compiler đều thay `consume` bằng `acquire`.

Ba điều quan trọng nhất:

- **Là gì**: một load có thứ tự theo phụ thuộc dữ liệu (dependency ordering). Chỉ dùng được cho load (mục 2).
- **Để làm gì**: đọc con trỏ tới dữ liệu đã được công bố, rồi đọc qua con trỏ đó mà không trả giá của `acquire`. Đây đúng là mẫu RCU của Linux (mục 5).
- **Vì sao phải biết**: viết `consume` trong C++ hôm nay thì được `acquire` (mục 3). C++17 khuyên tạm thời không dùng, C++26 deprecate (mục 4).

## 2. Định nghĩa

Một giá trị mang phụ thuộc (carries a dependency) từ một lần load khi nó được tính từ giá trị load đó: địa chỉ `p->value` tính từ `p`, hay một giá trị cộng thêm từ giá trị vừa đọc. Store `release` đứng trước theo phụ thuộc (dependency-ordered before) một load `consume` đọc được giá trị của nó. Khi đó, mọi lần đọc mang phụ thuộc từ load `consume` thấy được những gì đã ghi trước store `release` ([cppreference](https://en.cppreference.com/w/cpp/atomic/memory_order)).

Khác biệt với `acquire` nằm ở phạm vi:

<div align="center">

| | Load `acquire` | Load `consume` |
|:---|:---|:---|
| Lần đọc ghi phía sau được thứ tự | Tất cả | Chỉ những lần mang phụ thuộc từ giá trị vừa đọc |
| Cần gì từ phần cứng | Một lệnh acquire, như `LDAR` | Không gì trên ARM và POWER, vì CPU tự giữ thứ tự theo phụ thuộc địa chỉ |
| Compiler phải làm gì | Không đưa đọc ghi phía sau lên trước | Giữ nguyên mọi chuỗi phụ thuộc, kể cả qua lời gọi hàm |

</div>

Phần cứng làm được phần của nó. CPU ARM và POWER không đọc qua một con trỏ trước khi đọc chính con trỏ đó. x86 thì giữ thứ tự mọi lần đọc. Chỉ DEC Alpha từng cần lệnh rào riêng cho trường hợp này, và từ Linux 4.15, `READ_ONCE()` tự chèn lệnh rào đó trên Alpha ([`memory-barriers.txt`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/memory-barriers.txt#L562)).

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của hai hàm. Mỗi hàm load một con trỏ, một bằng `consume`, một bằng `acquire`, rồi đọc `value` qua con trỏ đó:

<details>
<summary>Code</summary>

```cpp
// A consume load next to an acquire load, each followed by a load that
// depends on the pointer it read. Compile only, then disassemble:
//   g++ -std=c++17 -O2 -c consume_codegen.cpp && objdump -d --no-show-raw-insn -C consume_codegen.o

#include <atomic>

struct node {
    int value;
};

std::atomic<node*> head;

int read_consume() { return head.load(std::memory_order_consume)->value; }
int read_acquire() { return head.load(std::memory_order_acquire)->value; }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c consume_codegen.cpp && objdump -d --no-show-raw-insn -C consume_codegen.o
# -> consume_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <read_consume()>:
# ->    0:   endbr64
# ->    4:   mov    0x0(%rip),%rax        # b <read_consume()+0xb>
# ->    b:   mov    (%rax),%eax
# ->    d:   ret
# ->    e:   xchg   %ax,%ax
# ->
# -> 0000000000000010 <read_acquire()>:
# ->   10:   endbr64
# ->   14:   mov    0x0(%rip),%rax        # 1b <read_acquire()+0xb>
# ->   1b:   mov    (%rax),%eax
# ->   1d:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c consume_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <read_consume()>:
# ->    0:   adrp    x0, 0 <read_consume()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldar    x0, [x0]
# ->    c:   ldr     w0, [x0]
# ->   10:   ret
# ->
# -> 0000000000000014 <read_acquire()>:
# ->   14:   adrp    x0, 0 <read_consume()>
# ->   18:   add     x0, x0, #0x0
# ->   1c:   ldar    x0, [x0]
# ->   20:   ldr     w0, [x0]
# ->   24:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c consume_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <read_consume()>:
# ->    0:   adrp    x0, 0 <read_consume()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldar    x0, [x0]
# ->    c:   ldr     w0, [x0]
# ->   10:   ret
# ->
# -> 0000000000000014 <read_acquire()>:
# ->   14:   adrp    x0, 0 <read_consume()>
# ->   18:   add     x0, x0, #0x0
# ->   1c:   ldar    x0, [x0]
# ->   20:   ldr     w0, [x0]
# ->   24:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c consume_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <read_consume()>:
# ->    0:   adrp    x0, 0 <read_consume()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldar    x0, [x0]
# ->    c:   ldr     w0, [x0]
# ->   10:   ret
# ->
# -> 0000000000000014 <read_acquire()>:
# ->   14:   adrp    x0, 0 <read_consume()>
# ->   18:   add     x0, x0, #0x0
# ->   1c:   ldar    x0, [x0]
# ->   20:   ldr     w0, [x0]
# ->   24:   ret
```

</details>

<div align="center">

| Build | `read_consume()` | `read_acquire()` |
|:---|:---|:---|
| x86-64 | `mov`, rồi `mov` qua con trỏ | `mov`, rồi `mov` qua con trỏ |
| ARM64 mặc định | `LDAR`, rồi `LDR` | `LDAR`, rồi `LDR` |
| ARM64 ARMv8.0 | `LDAR`, rồi `LDR` | `LDAR`, rồi `LDR` |
| ARM64 LSE | `LDAR`, rồi `LDR` | `LDAR`, rồi `LDR` |

</div>

Hai hàm ra cùng một mã máy ở mọi bản build. GCC đã nâng `consume` lên `acquire`. Nếu `consume` được thực hiện đúng ý tưởng, bản ARM64 chỉ cần `LDR` thường cho lần đọc con trỏ, vì lần đọc `value` phụ thuộc địa chỉ vào con trỏ đó.

## 4. Chuỗi phụ thuộc và compiler

Để `consume` rẻ hơn `acquire`, compiler phải giữ mọi chuỗi phụ thuộc từ lần load tới mọi lần đọc dùng giá trị đó. Các phép tối ưu thường ngày lại hay cắt chuỗi này. Tài liệu RCU của Linux đưa ra một ví dụ ([`rcu_dereference.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/RCU/rcu_dereference.rst#L107)):

```c
p = rcu_dereference(gp);
if (p == &default_struct)
    do_default(p->a);   /* the compiler may read default_struct.a instead */
```

Trong nhánh `if`, compiler biết `p` bằng đúng `&default_struct`, nên nó được đọc `default_struct.a` thay cho `p->a`. Lần đọc mới không còn phụ thuộc vào `p`, và trên ARM hay POWER, CPU được đọc nó trước cả lần đọc `p`. Chuỗi phụ thuộc biến mất mà không có dòng code nào sai.

Giữ chuỗi phụ thuộc qua mọi phép biến đổi như vậy, xuyên qua cả lời gọi hàm và translation unit, khó tới mức không compiler nào làm. Chuẩn C++ đã theo kịp thực tế đó:

- **C++17** khuyên tạm thời không dùng `consume`, trong lúc ủy ban tìm định nghĩa khác ([P0371R1](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2016/p0371r1.html)).
- **C++26** deprecate `consume`, định nghĩa lại nó giống hệt `acquire`, và bỏ thuộc tính `[[carries_dependency]]` ([P3475R2](https://open-std.org/JTC1/SC22/wg21/docs/papers/2025/p3475r2.pdf)).

## 5. Ứng dụng trong Linux

**Bài toán.** Linux có nhiều cấu trúc được đọc rất thường xuyên mà hiếm khi bị ghi, như bảng định tuyến hay danh sách module. Thread đọc không được trả giá của khóa, và tốt nhất là không phải chạy lệnh rào nào.

**Cách làm.** RCU (read-copy-update):

- **Bên ghi** dựng bản mới rồi công bố con trỏ bằng `rcu_assign_pointer()`, tức một `smp_store_release()` ([`rcupdate.h`, dòng 495-503](https://elixir.bootlin.com/linux/v6.8/source/include/linux/rcupdate.h#L495)). Đó là store `release`.
- **Bên đọc** lấy con trỏ bằng `rcu_dereference()`, và macro này chỉ là một `READ_ONCE()`, không có lệnh rào nào ([dòng 436-442](https://elixir.bootlin.com/linux/v6.8/source/include/linux/rcupdate.h#L436)). Thứ tự giữa lần đọc con trỏ và lần đọc qua con trỏ đến từ phụ thuộc địa chỉ mà CPU tự giữ.

Đây chính là `consume`, nhưng làm bằng tay. Kernel không có compiler nào giữ chuỗi phụ thuộc giúp, nên nó đặt quy tắc cho người viết code: phải đọc con trỏ bằng `rcu_dereference()`, cẩn thận khi so sánh con trỏ với một địa chỉ khác `NULL`, và không biến con trỏ thành giá trị mà compiler đoán được ([`rcu_dereference.rst`, dòng 6-36](https://elixir.bootlin.com/linux/v6.8/source/Documentation/RCU/rcu_dereference.rst#L6)).

Trong C++ chuẩn không có công cụ tương đương. Viết lại mẫu này một cách portable thì đọc con trỏ bằng load `acquire`, như `SkipByHashLookup` của MDD làm (note [`release`](../release/release.md)). Trên x86, cách đó không tốn thêm lệnh nào. Trên ARM64, nó là một `LDAR` thay cho `LDR`.

## 6. Phạm vi áp dụng

<div align="center">

| Định dùng `consume` cho | Dùng thay |
|:---|:---|
| Đọc con trỏ tới dữ liệu đã công bố | Load `acquire` |
| Mẫu RCU trong code C++ thường | Load `acquire` cho con trỏ, kèm một cơ chế thu hồi bộ nhớ an toàn |
| Code kernel Linux | `rcu_dereference()` và các quy tắc của RCU |

</div>

## 7. Sai lầm thường gặp

- **Dùng `consume` với hy vọng rẻ hơn `acquire`.** Compiler nào cũng biến nó thành `acquire` (mục 3).
- **Tự làm `consume` bằng load `relaxed` rồi đọc qua con trỏ.** Trong C++, `relaxed` không tạo happens-before, nên đó là data race theo chuẩn, và compiler được phép cắt chuỗi phụ thuộc như ở mục 4. Chỉ kernel, với quy tắc riêng và một compiler được kiểm soát, mới làm như vậy.
- **Thêm `[[carries_dependency]]` để giúp compiler.** Compiler không dùng nó, và C++26 bỏ thuộc tính này (mục 4).

## 8. Tóm tắt nhanh (cheat sheet)

- **Ý tưởng**: chỉ thứ tự những lần đọc phụ thuộc vào giá trị vừa load. CPU ARM và POWER tự làm được phần này.
- **Thực tế**: GCC dịch `consume` thành `acquire`, ra `LDAR` trên ARM64.
- **Lý do**: compiler không giữ được chuỗi phụ thuộc qua các phép tối ưu.
- **Chuẩn**: C++17 khuyên tạm không dùng, C++26 deprecate và định nghĩa lại như `acquire`.
- **Thay bằng**: load `acquire`. Trong kernel Linux, `rcu_dereference()`.

## 9. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (carries dependency, dependency-ordered before, release-consume ordering).
- WG21: [P0371R1, Temporarily discourage memory_order_consume](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2016/p0371r1.html), [P3475R2, Defang and deprecate memory_order::consume](https://open-std.org/JTC1/SC22/wg21/docs/papers/2025/p3475r2.pdf).
- Linux `v6.8`: [`include/linux/rcupdate.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/rcupdate.h#L436) (`rcu_dereference()`, `rcu_assign_pointer()`), [`Documentation/RCU/rcu_dereference.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/RCU/rcu_dereference.rst#L6) (quy tắc giữ phụ thuộc), [`Documentation/memory-barriers.txt`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/memory-barriers.txt#L562) (address dependency, DEC Alpha).
