# memory_order_acq_rel

> Note này đọc sau [`acquire`](../acquire/acquire.md) và [`release`](../release/release.md). Điều đáng ngạc nhiên nhất: giảm bộ đếm tham chiếu bằng `relaxed` vẫn ra đúng con số, và object vẫn chỉ bị xóa một lần. Nhưng thread xóa object chưa chắc thấy những gì thread khác vừa ghi vào nó, và ThreadSanitizer báo data race (mục 4). Trên x86, đổi sang `acq_rel` không đổi một lệnh máy nào (mục 3).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64). Mã máy ARM64 lấy từ cross compiler GCC `11.4` trong container Ubuntu 22.04, không chạy trên máy ARM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Mã nguồn Chromium và libstdc++ tra online ở tag cố định.

## 1. Ý chính cần nắm

**`memory_order_acq_rel`** dùng cho phép đọc rồi ghi (read-modify-write) và cho fence. Phần đọc của phép là `acquire`, phần ghi là `release`.

> Một phép đọc rồi ghi vừa nhận vừa công bố: nó thấy những gì các thread trước đã công bố, rồi công bố tiếp cho thread sau.

Ba điều quan trọng nhất:

- **Là gì**: `acquire` cộng `release` trên cùng một phép nguyên tử, như `fetch_sub()`, `exchange()` hay compare-and-swap. Không dùng được cho load hay store đơn (mục 2).
- **Để làm gì**: bộ đếm tham chiếu, nơi thread đưa bộ đếm về 0 sẽ xóa object, và mọi chỗ một phép đọc rồi ghi chuyển dữ liệu từ thread này sang thread khác (mục 5).
- **Vì sao phải hiểu kỹ**: phép đọc rồi ghi với `relaxed` vẫn nguyên tử, nên bộ đếm luôn đúng, nhưng dữ liệu đi kèm thì không được công bố (mục 4).

## 2. Bảo đảm

Một phép đọc rồi ghi với `acq_rel` có hai nửa:

- **Phần đọc là `acquire`.** Nếu nó đọc giá trị do một phép `release` ghi, hay giá trị nằm trong release sequence của phép đó, thì mọi thứ thread kia ghi trước phép `release` đều thấy được sau phép này.
- **Phần ghi là `release`.** Mọi thứ thread này ghi trước phép đều được công bố cho phép `acquire` nào đọc được giá trị nó ghi, hay một giá trị nằm sau nó trong release sequence.

Hai nửa này nối các thread thành một chuỗi. Bốn thread lần lượt `fetch_sub(1, acq_rel)` trên cùng một bộ đếm thì phép cuối cùng thấy được mọi lần ghi của ba thread trước. Mỗi phép đọc giá trị phép trước ghi, và mọi phép đều nằm trong release sequence của nhau (mục 5 của note [`release`](../release/release.md)).

Load hay store đơn không nhận `acq_rel`: load với `release` hay `acq_rel`, store với `acquire` hay `acq_rel`, đều là undefined behavior ([cppreference](https://en.cppreference.com/w/cpp/atomic/atomic/load)). Fence `acq_rel` thì có, và có tác dụng như vừa là fence `acquire` vừa là fence `release`.

So với `seq_cst`, `acq_rel` thiếu một thứ tự chung cho mọi phép `seq_cst` (note [`seq_cst`](../seq_cst/seq_cst.md)). Với phép đọc rồi ghi, khác biệt này hầu như không lộ ra ở mã máy: trên x86 và trên ARM64 có LSE, hai order ra cùng một lệnh.

## 3. Mã máy

Chương trình dưới đây chỉ compile rồi xem mã máy của ba phép: giảm bộ đếm tham chiếu bằng `fetch_sub(1, acq_rel) == 1`, `exchange()` với `acq_rel`, và fence `acq_rel`:

<details>
<summary>Code</summary>

```cpp
// What acq_rel operations compile to: fetch_sub as a reference count
// decrement, exchange, and the acq_rel fence. Compile only, then disassemble:
//   g++ -std=c++17 -O2 -c acq_rel_codegen.cpp && objdump -d --no-show-raw-insn -C acq_rel_codegen.o

#include <atomic>

std::atomic<int> a;

bool release_ref() { return a.fetch_sub(1, std::memory_order_acq_rel) == 1; }
int exchange_acq_rel(int v) { return a.exchange(v, std::memory_order_acq_rel); }
void fence_acq_rel() { std::atomic_thread_fence(std::memory_order_acq_rel); }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -c acq_rel_codegen.cpp && objdump -d --no-show-raw-insn -C acq_rel_codegen.o
# -> acq_rel_codegen.o:     file format elf64-x86-64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <release_ref()>:
# ->    0:   endbr64
# ->    4:   lock subl $0x1,0x0(%rip)        # c <release_ref()+0xc>
# ->    c:   sete   %al
# ->    f:   ret
# ->
# -> 0000000000000010 <exchange_acq_rel(int)>:
# ->   10:   endbr64
# ->   14:   mov    %edi,%eax
# ->   16:   xchg   %eax,0x0(%rip)        # 1c <exchange_acq_rel(int)+0xc>
# ->   1c:   ret
# ->   1d:   nopl   (%rax)
# ->
# -> 0000000000000020 <fence_acq_rel()>:
# ->   20:   endbr64
# ->   24:   ret

# The ARM64 builds below ran inside ubuntu:22.04 with g++-aarch64-linux-gnu (GCC 11.4) installed.
aarch64-linux-gnu-g++ -std=c++17 -O2 -c acq_rel_codegen.cpp -o default.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C default.o
# -> default.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <release_ref()>:
# ->    0:   stp     x29, x30, [sp, #-16]!
# ->    4:   adrp    x1, 0 <release_ref()>
# ->    8:   mov     w0, #0xffffffff                 // #-1
# ->    c:   mov     x29, sp
# ->   10:   add     x1, x1, #0x0
# ->   14:   bl      0 <__aarch64_ldadd4_acq_rel>
# ->   18:   cmp     w0, #0x1
# ->   1c:   cset    w0, eq  // eq = none
# ->   20:   ldp     x29, x30, [sp], #16
# ->   24:   ret
# ->   28:   nop
# ->   2c:   nop
# ->
# -> 0000000000000030 <exchange_acq_rel(int)>:
# ->   30:   stp     x29, x30, [sp, #-16]!
# ->   34:   adrp    x1, 0 <release_ref()>
# ->   38:   add     x1, x1, #0x0
# ->   3c:   mov     x29, sp
# ->   40:   bl      0 <__aarch64_swp4_acq_rel>
# ->   44:   ldp     x29, x30, [sp], #16
# ->   48:   ret
# ->   4c:   nop
# ->
# -> 0000000000000050 <fence_acq_rel()>:
# ->   50:   dmb     ish
# ->   54:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -mno-outline-atomics -c acq_rel_codegen.cpp -o llsc.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C llsc.o
# -> llsc.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <release_ref()>:
# ->    0:   adrp    x0, 0 <release_ref()>
# ->    4:   add     x0, x0, #0x0
# ->    8:   ldaxr   w1, [x0]
# ->    c:   sub     w2, w1, #0x1
# ->   10:   stlxr   w3, w2, [x0]
# ->   14:   cbnz    w3, 8 <release_ref()+0x8>
# ->   18:   cmp     w1, #0x1
# ->   1c:   cset    w0, eq  // eq = none
# ->   20:   ret
# ->
# -> 0000000000000024 <exchange_acq_rel(int)>:
# ->   24:   adrp    x1, 0 <release_ref()>
# ->   28:   mov     w2, w0
# ->   2c:   add     x1, x1, #0x0
# ->   30:   ldaxr   w0, [x1]
# ->   34:   stlxr   w3, w2, [x1]
# ->   38:   cbnz    w3, 30 <exchange_acq_rel(int)+0xc>
# ->   3c:   ret
# ->
# -> 0000000000000040 <fence_acq_rel()>:
# ->   40:   dmb     ish
# ->   44:   ret
aarch64-linux-gnu-g++ -std=c++17 -O2 -march=armv8.1-a -c acq_rel_codegen.cpp -o lse.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn -C lse.o
# -> lse.o:     file format elf64-littleaarch64
# ->
# ->
# -> Disassembly of section .text:
# ->
# -> 0000000000000000 <release_ref()>:
# ->    0:   adrp    x0, 0 <release_ref()>
# ->    4:   mov     w1, #0xffffffff                 // #-1
# ->    8:   add     x0, x0, #0x0
# ->    c:   ldaddal w1, w1, [x0]
# ->   10:   cmp     w1, #0x1
# ->   14:   cset    w0, eq  // eq = none
# ->   18:   ret
# ->   1c:   nop
# ->
# -> 0000000000000020 <exchange_acq_rel(int)>:
# ->   20:   adrp    x1, 0 <release_ref()>
# ->   24:   add     x1, x1, #0x0
# ->   28:   swpal   w0, w0, [x1]
# ->   2c:   ret
# ->
# -> 0000000000000030 <fence_acq_rel()>:
# ->   30:   dmb     ish
# ->   34:   ret
```

</details>

<div align="center">

| Phép | x86-64 | ARM64 mặc định | ARM64 ARMv8.0 | ARM64 LSE |
|:---|:---|:---|:---|:---|
| `fetch_sub(1, acq_rel) == 1` | `lock subl`, rồi `sete` | Gọi `__aarch64_ldadd4_acq_rel` | `LDAXR`, `SUB`, `STLXR`, `cbnz` | `LDADDAL` |
| `exchange()` | `xchg` | Gọi `__aarch64_swp4_acq_rel` | `LDAXR`, `STLXR`, `cbnz` | `SWPAL` |
| Fence `acq_rel` | Không sinh lệnh | `DMB ISH` | `DMB ISH` | `DMB ISH` |

</div>

- **Trên x86, mọi phép đọc rồi ghi đều đã là `acq_rel` và hơn thế.** Lệnh `lock` là rào đầy đủ. GCC còn nhận ra biểu thức `fetch_sub(1) == 1` và dùng `lock subl` cùng cờ ZF, thay vì `lock xadd` rồi so sánh.
- **Trên ARM64, `acq_rel` chọn bản có cả acquire lẫn release của mỗi lệnh.** Đó là cặp `LDAXR`, `STLXR` trên ARMv8.0, và hậu tố `AL` của các lệnh LSE: `LDADDAL`, `SWPAL`.

## 4. Đếm tham chiếu

Chương trình dưới đây cho bốn thread dùng chung một buffer đếm tham chiếu. Mỗi thread ghi vào ô của mình rồi bỏ tham chiếu. Thread bỏ tham chiếu cuối cùng đọc mọi ô rồi xóa buffer. Lần đầu giảm bộ đếm bằng `relaxed`, lần sau bằng `acq_rel`:

<details>
<summary>Code</summary>

```cpp
// A reference-counted buffer shared by four threads. Each thread writes its
// own slot, then drops its reference; the thread that drops the last one reads
// every slot and frees the buffer. With a relaxed decrement the last thread is
// not ordered after the others' writes, and ThreadSanitizer reports a data
// race. With acq_rel each decrement releases its thread's writes, and the last
// decrement acquires all of them.
//
// Build and run (GCC 11's ThreadSanitizer needs ASLR off on recent kernels):
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./refcount.cpp -o /tmp/refcount
//   setarch -R /tmp/refcount relaxed
//   setarch -R /tmp/refcount acq_rel

#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

struct buffer {
    std::atomic<int> refs{4};
    int slot[4] = {};
};

static void drop(buffer* b, std::memory_order order, const char* name) {
    if (b->refs.fetch_sub(1, order) == 1) {
        int sum = 0;
        for (int v : b->slot)
            sum += v;
        std::printf("%s: the last owner read sum %d and freed the buffer\n", name, sum);
        delete b;
    }
}

int main(int argc, char** argv) {
    bool relaxed = argc > 1 && std::strcmp(argv[1], "relaxed") == 0;
    std::memory_order order = relaxed ? std::memory_order_relaxed : std::memory_order_acq_rel;
    const char* name = relaxed ? "relaxed" : "acq_rel";
    auto* b = new buffer;
    std::vector<std::thread> pool;
    for (int i = 0; i < 4; ++i)
        pool.emplace_back([=] {
            b->slot[i] = i + 1;
            drop(b, order, name);
        });
    for (auto& t : pool)
        t.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./refcount.cpp -o /tmp/refcount
setarch -R /tmp/refcount relaxed 2>&1 | grep -E "WARNING|SUMMARY|last owner"
# -> WARNING: ThreadSanitizer: data race (pid=288447)
# -> SUMMARY: ThreadSanitizer: data race refcount.cpp:27 in drop
# -> relaxed: the last owner read sum 10 and freed the buffer
setarch -R /tmp/refcount acq_rel 2>&1 | grep -E "WARNING|SUMMARY|last owner"
# -> acq_rel: the last owner read sum 10 and freed the buffer
```

</details>

- **`relaxed`**: tổng vẫn là 10, buffer vẫn chỉ bị xóa một lần, vì `fetch_sub()` vẫn nguyên tử. ThreadSanitizer vẫn báo data race ở dòng 27, vòng lặp đọc các ô: không có happens-before nào từ lần ghi ô của thread khác tới lần đọc của thread cuối.
- **`acq_rel`**: không còn báo cáo nào. Mỗi lần giảm công bố lần ghi ô của thread đó, và lần giảm cuối nhận tất cả qua release sequence.

Chỉ thread đưa bộ đếm về 0 mới thật sự cần phần `acquire`. Vì vậy có một cách viết rẻ hơn trên ARM: giảm bằng `release`, rồi chỉ khi bộ đếm về 0 mới chạy fence `acquire`. Chromium không dùng cách này, và comment trong code nói rõ lý do: ThreadSanitizer không hiểu tốt fence đứng riêng (mục 5.1).

## 5. Ứng dụng

MDD và DTK không viết `acq_rel` tường minh. Hai ca dưới đây lấy từ mã nguồn mở. Ca thứ hai chạy trong mọi `std::shared_ptr` của MDD.

### 5.1. Bộ đếm tham chiếu của Chromium

**Bài toán.** Object đếm tham chiếu của Chromium (`base::RefCountedThreadSafe`) được nhiều thread giữ cùng lúc, và bộ đếm của nó là một `AtomicRefCount` ([`ref_counted.h`, dòng 246](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/memory/ref_counted.h#246)). Thread bỏ tham chiếu cuối cùng gọi destructor, nên nó phải thấy mọi lần ghi mà các thread khác đã làm trên object trước khi bỏ tham chiếu.

**Cách làm.** `base::AtomicRefCount` chọn order riêng cho từng phép ([`atomic_ref_count.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/atomic_ref_count.h#25)):

- **`Increment()` dùng `relaxed`** (dòng 29-33). Thread tăng bộ đếm phải đang giữ một tham chiếu sẵn, nên object không thể bị xóa trong lúc đó, và phép tăng không cần nhận hay công bố gì.
- **`Decrement()` dùng `acq_rel`** (dòng 35-44). Comment ghi rõ mục đích: mọi trạng thái ghi trước khi bộ đếm về 0 phải hiện ra với thread vừa đưa nó về 0. Một TODO ghi thêm rằng về lý thuyết chỉ cần `acquire` khi kết quả là 1, nhưng công cụ, nhất là TSan, chưa hỗ trợ tốt cách đó.
- **`IsOne()` dùng `acquire`** (dòng 46-52). Thấy bộ đếm bằng 1 nghĩa là thread này đang giữ object một mình, và `acquire` cho nó thấy mọi thứ các chủ cũ đã ghi trước khi bỏ tham chiếu.

### 5.2. `std::shared_ptr` của libstdc++

**Bài toán.** Mỗi bản sao `std::shared_ptr` tăng bộ đếm dùng chung, mỗi lần hủy bản sao thì giảm. Bản sao cuối cùng gọi deleter.

**Cách làm.** Với libstdc++ của GCC 11.4:

- `_M_release()` giảm bộ đếm bằng `__exchange_and_add_dispatch(&_M_use_count, -1)`, và khi kết quả cũ là 1 thì gọi `_M_dispose()` ([`shared_ptr_base.h`, dòng 161-168](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/bits/shared_ptr_base.h#L161-L168)).
- Hàm đó là `__atomic_fetch_add(__mem, __val, __ATOMIC_ACQ_REL)` ([`atomicity.h`, dòng 65-66](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/ext/atomicity.h#L65-L66)). Phép tăng khi copy cũng dùng `ACQ_REL` (dòng 71), chặt hơn mức Chromium chọn.
- Khi process chỉ có một thread, `__exchange_and_add_dispatch()` bỏ hẳn lệnh atomic và cộng bằng phép tính thường ([dòng 96-101](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/ext/atomicity.h#L96-L101)). Thông tin đó lấy từ biến `__libc_single_threaded` của glibc ([dòng 47-53](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/ext/atomicity.h#L47-L53)).

MDD dùng `std::shared_ptr` ở nhiều nơi, ví dụ để công bố đối tượng `HashDbLookup` của baseline diff scan (mục 6 của note [`release`](../release/release.md)). Mỗi lần một worker bỏ bản sao của nó, đó là một `lock xadd` trên x86 với ngữ nghĩa `acq_rel`.

## 6. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Dùng |
|:---|:---|
| Giảm bộ đếm tham chiếu, bên về 0 xóa object | `fetch_sub(1, acq_rel)` |
| Tăng bộ đếm tham chiếu khi đang giữ một tham chiếu | `fetch_add(1, relaxed)` |
| Đổi chỗ một con trỏ, vừa nhận object cũ vừa công bố object mới | `exchange(p, acq_rel)` |
| Compare-and-swap vừa nhận vừa công bố | `acq_rel` khi thành công, `acquire` khi thất bại |
| Load hay store đơn | Không được. Dùng `acquire` cho load, `release` cho store |

</div>

## 7. Sai lầm thường gặp

- **Giảm bộ đếm tham chiếu bằng `relaxed`.** Con số vẫn đúng, nhưng thread xóa object không thấy chắc những gì thread khác đã ghi (mục 4).
- **Truyền `acq_rel` cho load hay store.** Đó là undefined behavior (mục 2).
- **Dùng giảm `release` cộng fence `acquire` rồi kiểm bằng TSan.** TSan không hiểu tốt fence đứng riêng, và có thể báo nhầm (mục 5.1).
- **Nghĩ `acq_rel` đắt trên x86.** Mọi phép đọc rồi ghi trên x86 đều là một lệnh `lock`, dù order nào (mục 3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Bảo đảm**: phần đọc là `acquire`, phần ghi là `release`. Các phép đọc rồi ghi nối thành một chuỗi qua release sequence.
- **Chỉ dùng cho**: phép đọc rồi ghi và fence.
- **x86**: `lock xadd`, `lock subl`, `xchg`, như mọi order khác. Fence `acq_rel` không sinh lệnh nào.
- **ARM64**: `LDAXR` và `STLXR`, hoặc lệnh LSE hậu tố `AL` như `LDADDAL`, `SWPAL`.
- **Mẫu dùng thật**: `AtomicRefCount::Decrement()` của Chromium, `_M_release()` của `std::shared_ptr` trong libstdc++.

## 9. Nguồn tham khảo

- cppreference: [`std::memory_order`](https://en.cppreference.com/w/cpp/atomic/memory_order) (acq_rel, release sequence), [`std::atomic::load`](https://en.cppreference.com/w/cpp/atomic/atomic/load) (order không hợp lệ cho load).
- Chromium tag `155.0.8059.39`: [`base/atomic_ref_count.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/atomic_ref_count.h#25), [`base/memory/ref_counted.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/memory/ref_counted.h#246).
- libstdc++ của GCC 11.4: [`include/ext/atomicity.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/ext/atomicity.h#L65-L66), [`include/bits/shared_ptr_base.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/bits/shared_ptr_base.h#L161-L168).
- C/C++11 mappings to processors, [Cambridge](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html).
