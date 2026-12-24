# Virtual memory

> Note này đọc sau [process.md](../../multithread/process/process.md): process là gì, `fork()` và `execve()` dựng address space ra sao. Ở đây là address space nhìn từ phía chương trình: nó gồm những vùng nào, mỗi vùng từ đâu ra, vì sao địa chỉ đổi sau mỗi lần chạy, và cách đọc `/proc/<pid>/maps`. Cách CPU và kernel nối từng page ảo tới RAM nằm ở [paging.md](../paging/paging.md). Đối tượng kernel đứng sau mỗi dòng của maps là VMA, có note riêng là [vma.md](vma/vma.md). Điều đáng ngạc nhiên nhất: chương trình cấp 200000 khối 256 byte, rồi free tất cả trừ khối cấp sau cùng, thì RSS (lượng RAM process đang chiếm) của heap không giảm byte nào. Phần đó chỉ trả về hệ điều hành khi gọi `malloc_trim(0)`, bằng đúng một lệnh `madvise()` dài 54394880 byte (mục 5.4).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic` (dựa trên bản stable 6.8.12), glibc 2.35 (gói Ubuntu `2.35-0ubuntu3.18`, kèm `libc6-dbg` cho các lệnh gdb), GCC 11.4, binutils 2.38 và gdb 12.1. Máy đo là x86-64, CPU Intel Core Ultra 7 165H với 22 CPU logic, trong đó P-core là CPU 0-11. CPU không có cờ `la57`, nên page table có 4 tầng. Kernel build với `CONFIG_ARCH_MMAP_RND_BITS=32` và `CONFIG_LEGACY_VSYSCALL_XONLY=y`. `kernel.randomize_va_space` là 2, `vm.mmap_min_addr` là 65536, `ulimit -s` là 8192, transparent huge page ở chế độ `madvise`. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Link tới source kernel trỏ tới tag v6.8, link tới glibc trỏ tới tag `glibc-2.35`. Chỗ nào bản chạy trên máy đo khác tag, note nói rõ (mục 5.3, mục 7.2).

## 1. Ý chính cần nắm

**Virtual memory** (bộ nhớ ảo) cho mỗi process một address space riêng: một dải địa chỉ ảo mà chương trình đọc ghi như thể đó là RAM của riêng nó. Note này nói về nửa nhìn từ phía chương trình: address space chứa những vùng nào, và mỗi vùng từ đâu ra.

> Address space không phải một khối liền. Nó là một danh sách các mapping rời nhau. Mỗi mapping là một dải địa chỉ có quyền truy cập và nguồn riêng: một đoạn của một file, hoặc các page toàn số 0. `/proc/<pid>/maps` in đúng danh sách này, mỗi dòng một mapping. Truy cập vào khoảng trống giữa các mapping là SIGSEGV.

Ba điều quan trọng nhất:

- **Là gì**: trên x86-64, nửa user của address space rộng 128 TiB trừ một page. Kernel, `ld.so` và glibc lấp một phần rất nhỏ của nửa user bằng các mapping: segment của file thực thi và thư viện, heap, stack của từng thread, các page của kernel như `[vdso]`. `ld.so` là dynamic linker, nạp các thư viện `.so` trước `main()`. Mapping có file đứng sau gọi là file mapping. Mapping không có file gọi là anonymous mapping.
- **Để làm gì**: biết một địa chỉ thuộc vùng nào và vùng đó từ đâu ra. Nhờ vậy đọc được crash log và core dump, hiểu vì sao RSS không giảm sau `free()`, và vì sao mỗi thread đã gọi `malloc()` làm VSZ (tổng kích thước các mapping) tăng khoảng 72 MiB. Con số đó là 8 MiB stack cộng 64 MiB arena (mục 8).
- **Vì sao phải hiểu kỹ**: các con số trông lạ đều theo quy tắc cụ thể của kernel hay glibc. Địa chỉ đổi mỗi lần chạy theo công thức xác định (mục 4). Stack của thread có kích thước cố định, dùng quá là SIGSEGV (mục 6.2). Vài giả định quen thuộc là sai: dữ liệu `const` chứa con trỏ không nằm ở rodata (mục 3.1), và heap không chỉ là vùng `[heap]` (mục 5).

## 2. Các vùng trong address space

Trên x86-64, address space của mỗi process chia làm hai nửa: nửa user ở địa chỉ thấp và nửa kernel ở địa chỉ cao. Giữa hai nửa là một lỗ rất lớn gồm các địa chỉ không hợp lệ. Page table là bảng mà CPU tra để đổi từng page địa chỉ ảo ra RAM (mục 3.1 của [paging.md](../paging/paging.md#31-page-table-4-tầng)). Với page table 4 tầng, CPU dùng 48 bit địa chỉ ảo. Bit 63 tới bit 47 của một địa chỉ phải giống nhau, và địa chỉ như vậy gọi là canonical. Bảng dưới là bản đồ với page table 4 tầng, theo [mm.rst dòng 31-43](https://github.com/torvalds/linux/blob/v6.8/Documentation/arch/x86/x86_64/mm.rst?plain=1#L31-L43). Cột cuối là kết quả của lab ngay dưới:

<div align="center">

| Dải địa chỉ | Kích thước | Là gì | Code user đọc một byte ở đó |
|:---|---:|:---|:---|
| `0x0` - `0xffff` | 64 KiB | Dưới `vm.mmap_min_addr`, không map được | SIGSEGV `SEGV_MAPERR` |
| `0x10000` - `0x7fffffffefff` | gần 128 TiB | Nửa user, nơi chứa mọi mapping của process | Tùy quyền của mapping |
| `0x7ffffffff000` - `0x7fffffffffff` | 4 KiB | Page cuối dưới 2⁴⁷, kernel không cho map | SIGSEGV `SEGV_MAPERR` |
| `0x0000800000000000` - `0xffff7fffffffffff` | 2⁶⁴ - 2⁴⁸ byte | Địa chỉ không canonical | SIGSEGV `SI_KERNEL`, không có địa chỉ |
| `0xffff800000000000` - `0xffffffffffffffff` | 128 TiB | Nửa kernel, giống nhau ở mọi process | SIGSEGV `SEGV_MAPERR` |

</div>

Page fault là exception mà CPU báo khi truy cập một page không có trong page table hoặc sai quyền. Kernel xử lý nó: nạp page rồi cho lệnh chạy lại, hoặc gửi SIGSEGV (mục 4 của [paging.md](../paging/paging.md#4-demand-paging)). Truy cập dữ liệu bằng địa chỉ không canonical thì không gây page fault, mà gây general-protection exception (#GP). Riêng tham chiếu stack ngầm, như `push`, `pop` hay lệnh lấy `rsp` làm base, gây stack exception (#SS) ([AMD64 APM tập 2, mục 1.1.3](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2)). #GP không cho kernel biết địa chỉ nào hỏng. Vì vậy kernel gửi SIGSEGV bằng `force_sig()` ([traps.c dòng 634-641](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/traps.c#L634-L641)), hàm này đặt `si_code` là `SI_KERNEL` và không điền địa chỉ ([signal.c dòng 1662-1673](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L1662-L1673)).

Nửa user kết thúc ở `0x7ffffffff000`, thấp hơn $2^{47}$ đúng một page:

$$
\texttt{TASK\_SIZE\_MAX} = 2^{47} - 4096 = \texttt{0x7ffffffff000}
$$

Comment trong kernel nêu hai lý do bỏ page cuối ([page_64.h dòng 64-78](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/page_64.h#L64-L78)). Trên CPU Intel, nếu lệnh SYSCALL nằm ở cuối vùng canonical, thì địa chỉ trả về của nó không canonical, và SYSRET về địa chỉ đó gây lỗi nguy hiểm. Trên CPU AMD Ryzen, chạy code ở page canonical cao nhất làm CPU hoạt động sai. Hàm `task_size_max()` chọn `(1 << 47) - PAGE_SIZE`, hoặc `(1 << 56) - PAGE_SIZE` khi CPU có page table 5 tầng ([page_64.h dòng 82-93](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/page_64.h#L82-L93)).

Ở đầu dưới, kernel không cho map dưới `vm.mmap_min_addr`, trên máy đo là 65536. Lý do ghi trong phần help của option: chặn user ghi vào các page thấp giúp giảm tác hại của lỗi con trỏ null trong kernel ([mm/Kconfig dòng 726-743](https://github.com/torvalds/linux/blob/v6.8/mm/Kconfig#L726-L743)). Process không có quyền `CAP_SYS_RAWIO` xin địa chỉ thấp hơn thì nhận `EPERM` ([commoncap.c dòng 1413-1434](https://github.com/torvalds/linux/blob/v6.8/security/commoncap.c#L1413-L1434)).

Kernel bật sẵn `CONFIG_X86_5LEVEL`, nhưng page table 5 tầng chỉ dùng khi CPU có cờ `la57`. Ngay cả khi có, kernel chỉ trả địa chỉ trên 47 bit khi chương trình xin bằng một địa chỉ gợi ý (hint) cao hơn 47 bit ([5level-paging.rst dòng 34-58](https://github.com/torvalds/linux/blob/v6.8/Documentation/arch/x86/x86_64/5level-paging.rst?plain=1#L34-L58)). Nhờ vậy chương trình cũ dùng các bit cao của con trỏ vẫn chạy đúng.

Chương trình dưới đây đọc một byte ở từng địa chỉ biên, bắt SIGSEGV, rồi in `si_code` và `si_addr` mà kernel gửi. Sau đó nó xin `mmap()` một page ở biên dưới và biên trên của nửa user, và thử một hint bằng `1 << 48`:

<details>
<summary>Code</summary>

```cpp
// Probe the edges of the user address space on x86-64 (4-level paging):
// a 1-byte read at each address, with SIGSEGV caught and its si_code
// printed, then mmap(MAP_FIXED_NOREPLACE) at the lowest and highest pages.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra bounds.cpp -o /tmp/bounds && /tmp/bounds

#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>

static sigjmp_buf env;
static volatile int sig_code;
static void *volatile sig_addr;

static void on_segv(int, siginfo_t *si, void *) {
    sig_code = si->si_code;
    sig_addr = si->si_addr;
    siglongjmp(env, 1);
}

static const char *code_name(int c) {
    if (c == SEGV_MAPERR) return "SEGV_MAPERR";
    if (c == SEGV_ACCERR) return "SEGV_ACCERR";
    if (c == SI_KERNEL) return "SI_KERNEL";
    return "other";
}

// One movb load, so the compiler cannot drop or rewrite the access.
static void read_at(unsigned long a, const char *what) {
    if (sigsetjmp(env, 1) == 0) {
        unsigned char c;
        asm volatile("movb (%1), %0" : "=q"(c) : "r"(a) : "memory");
        std::printf("read %016lx %-15s no signal\n", a, what);
    } else {
        std::printf("read %016lx %-15s SIGSEGV %-11s si_addr %016lx\n", a,
                    what, code_name(sig_code), (unsigned long)sig_addr);
    }
}

static void map_at(unsigned long a, int flags, const char *what) {
    void *p = mmap((void *)a, 4096, PROT_READ | PROT_WRITE,
                   flags | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        std::printf("mmap %016lx %-15s %s\n", a, what, strerrorname_np(errno));
        return;
    }
    unsigned long got = (unsigned long)p;
    std::printf("mmap %016lx %-15s ok at %016lx, below 2^47: %s\n", a, what,
                got, got + 4096 <= (1UL << 47) ? "yes" : "no");
    munmap(p, 4096);
}

int main() {
    struct sigaction sa = {};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);

    read_at(0x0, "null page");
    read_at(0xffff, "below min_addr");
    read_at(0x00007ffffffff000, "last 47-bit pg");
    read_at(0x0000800000000000, "first noncanon");
    read_at(0xffff7fffffffffff, "last noncanon");
    read_at(0xffff800000000000, "first kernel");
    read_at(0xffffffffff600000, "vsyscall");

    const int fixed = MAP_FIXED_NOREPLACE;
    map_at(0x1000, fixed, "fixed");
    map_at(0x10000, fixed, "fixed");
    map_at(0x7ffffffff000, fixed, "fixed");
    map_at(0x7fffffffe000, fixed, "fixed");
    map_at(0, 0, "no hint");
    map_at(1UL << 48, 0, "hint 2^48");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra bounds.cpp -o /tmp/bounds && /tmp/bounds
# -> read 0000000000000000 null page       SIGSEGV SEGV_MAPERR si_addr 0000000000000000
# -> read 000000000000ffff below min_addr  SIGSEGV SEGV_MAPERR si_addr 000000000000ffff
# -> read 00007ffffffff000 last 47-bit pg  SIGSEGV SEGV_MAPERR si_addr 00007ffffffff000
# -> read 0000800000000000 first noncanon  SIGSEGV SI_KERNEL   si_addr 0000000000000000
# -> read ffff7fffffffffff last noncanon   SIGSEGV SI_KERNEL   si_addr 0000000000000000
# -> read ffff800000000000 first kernel    SIGSEGV SEGV_MAPERR si_addr ffff800000000000
# -> read ffffffffff600000 vsyscall        SIGSEGV SEGV_MAPERR si_addr ffffffffff600000
# -> mmap 0000000000001000 fixed           EPERM
# -> mmap 0000000000010000 fixed           ok at 0000000000010000, below 2^47: yes
# -> mmap 00007ffffffff000 fixed           ENOMEM
# -> mmap 00007fffffffe000 fixed           ok at 00007fffffffe000, below 2^47: yes
# -> mmap 0000000000000000 no hint         ok at 000077d977fca000, below 2^47: yes
# -> mmap 0001000000000000 hint 2^48       ok at 000077d977fca000, below 2^47: yes
```

</details>

Từng dòng:

- **`0x0`, `0xffff`**: không mapping nào chứa hai địa chỉ này, nên page fault kết thúc ở `bad_area_nosemaphore()`. Hàm này gửi `SEGV_MAPERR` kèm đúng địa chỉ lỗi ([fault.c dòng 853-858](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L853-L858)).
- **`0x7ffffffff000`**: cũng là `SEGV_MAPERR`. Với page fault, địa chỉ này đã thuộc kernel, vì `fault_in_kernel_space()` coi mọi địa chỉ từ `TASK_SIZE_MAX` trở lên là của kernel ([fault.c dòng 1138-1149](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1138-L1149)).
- **Hai địa chỉ không canonical**: `SI_KERNEL` và `si_addr` bằng 0, như đoạn trên giải thích. Vì vậy trong crash log, SIGSEGV có `si_code` 128 (`SI_KERNEL`) và `si_addr` bằng 0 không chắc là con trỏ null: lỗi có thể là một địa chỉ không canonical mà kernel không biết.
- **`0xffff800000000000`**: địa chỉ canonical đầu tiên của nửa kernel. CPU báo page fault, nên kernel biết địa chỉ và gửi `SEGV_MAPERR` kèm nó.
- **`0xffffffffff600000`**: page `[vsyscall]` ở nửa kernel. Đọc nó bị từ chối (mục 7.2).
- **`mmap` ở `0x1000`**: `EPERM`, vì thấp hơn `mmap_min_addr`. Ở `0x10000`, tức bằng `mmap_min_addr`, thì được.
- **`mmap` ở `0x7ffffffff000`**: `ENOMEM`, vì `get_unmapped_area()` từ chối mọi địa chỉ lớn hơn `TASK_SIZE - len` ([mmap.c dòng 1847-1857](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1847-L1857)). Ở `0x7fffffffe000` thì được: đây là page cao nhất map được, kết thúc đúng ở `0x7ffffffff000`.
- **Hint `1 << 48`**: CPU đo không có `la57`, nên hint bị bỏ qua và mapping nằm ở chỗ một `mmap()` không hint sẽ nằm.

Cùng một địa chỉ ảo ở hai process là hai chỗ khác nhau, vì mỗi process có page table riêng (mục 2 của [paging.md](../paging/paging.md)). Nửa kernel thì giống nhau ở mọi process, nhưng page của kernel không bật quyền cho user mode (mục 3.3 của [paging.md](../paging/paging.md)).

Hình dưới vẽ nửa user của process ở mục 2.3, cùng lỗ không canonical và nửa kernel. Địa chỉ lớn ở trên, nhỏ ở dưới. Mỗi ô là một vùng, và địa chỉ bên trái là điểm đầu của vùng. Vùng gạch chéo là khoảng trống chưa map. Mũi tên đen cho biết vùng nới ra theo hướng nào:

<p align="center">
  <img src="images/layout.svg" alt="Layout bộ nhớ của một process trên Linux x86-64: nửa kernel, lỗ không canonical, rồi từ trên xuống là vvar và vdso, stack của main thread, vùng mmap, heap và file thực thi">
</p>

Hình không vẽ theo tỉ lệ. Các khoảng trống lấy từ cột `gap KiB` của lần chạy đầu ở mục 2.3, và phép đổi ra TiB, MiB nằm ở cuối mục đó.

Stack của main thread mọc xuống khi hàm gọi sâu hơn (mục 6.1). Heap mọc lên khi `malloc()` cần thêm (mục 5.1). Mapping mới trong vùng mmap được đặt thấp dần, bắt đầu từ ngay dưới stack (mục 4.1). File thực thi nằm quanh hai phần ba nửa user, không nằm sát địa chỉ 0, vì kernel đặt file PIE (position-independent executable, file thực thi chạy được ở địa chỉ bất kỳ) từ `0x555555554000` trở lên (mục 4.1).

### 2.1. Nội dung của từng vùng

Bảng dưới liệt kê các vùng từ thấp lên cao, cùng object mà chương trình ở mục 2.3 đặt vào từng vùng:

<div align="center">

| Vùng | Chứa gì | Object trong chương trình ở mục 2.3 |
|:---|:---|:---|
| Text | Mã máy của các hàm | `probe()` |
| Rodata | Hằng và string literal | `"literal"` |
| RELRO | Dữ liệu `const` chứa con trỏ, bảng GOT | `names[]` |
| Data | Biến global và `static` có giá trị đầu khác 0 | `data` |
| BSS | Biến global và `static` bằng 0 hoặc không khởi tạo | `bss`, `big[]` |
| `[heap]` | Khối do main thread cấp bằng `malloc()` hay `new` | `malloc(64)` của `main()` |
| Vùng mmap | Thư viện `.so`, khối `malloc()` lớn, stack và arena của thread khác | `printf()`, `malloc(1 << 20)`, `malloc(64)` và `local` của worker |
| `[stack]` | Biến local, địa chỉ trả về, frame của main thread | `local` của `main()` |

</div>

Năm điều hay bị hiểu sai:

- **Biến global không khởi tạo bắt đầu bằng 0**, không phải giá trị rác. Nó nằm ở BSS, và kernel cấp BSS bằng các page toàn số 0 (mục 3.2). Biến local không khởi tạo thì khác: nó nằm trên stack, giá trị không xác định, và đọc nó là undefined behavior.
- **Biến `static` trong hàm nằm ở data hoặc BSS**, không nằm trên stack. Vì vậy nó giữ giá trị giữa các lần gọi.
- **Con trỏ và vùng nó trỏ tới nằm ở hai nơi.** Với `auto p = std::make_unique<int>(42);` trong một hàm, `p` nằm trên stack, còn số `42` nằm trên heap.
- **Tham số hàm không chắc nằm trên stack.** Trên x86-64, sáu tham số nguyên đầu tiên đi qua các thanh ghi `%rdi`, `%rsi`, `%rdx`, `%rcx`, `%r8`, `%r9` ([x86-64 psABI, mục Parameter Passing](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/e1ce098331da5dbd66e1ffc74162380bcc213236/x86-64-ABI/low-level-sys-info.tex#L697-L699)).
- **Mỗi thread có stack riêng, còn mọi vùng khác thì dùng chung.** Thread này đọc, ghi và free được khối heap do thread khác cấp (mục 6.2, và [thread.md](../../multithread/thread/thread.md)).

### 2.2. Một dòng của `/proc/<pid>/maps`

Kernel in mỗi dòng của maps bằng `show_map_vma()` trong `fs/proc/task_mmu.c`. Mỗi dòng ứng với một VMA (virtual memory area), đối tượng kernel dùng để mô tả một mapping. Cấu trúc của VMA nằm ở [mục 2 của vma.md](vma/vma.md#2-cấu-trúc-vm_area_struct), còn cách kernel gộp hay tách VMA khi `mmap()` hay `mprotect()` nằm ở [mục 4.3](vma/vma.md#43-gộp-và-tách). Mục này chỉ đọc các cột, với ví dụ là dòng (a) trong output của lab cuối mục: `71ed26e53000-71ed26e54000 r--p 00002000 00:1c 3356058 /tmp/maps_columns.dat`.

Phần đầu dòng do `show_vma_header_prefix()` in ([task_mmu.c dòng 242-258](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L242-L258)):

<div align="center">

| Cột | Ví dụ | Kernel in gì |
|:---|:---|:---|
| Dải địa chỉ | `71ed26e53000-71ed26e54000` | `vm_start` và `vm_end` ở dạng hex. `vm_end` là byte ngay sau byte cuối |
| Quyền | `r--p` | `r`, `w`, `x` từ cờ `VM_READ`, `VM_WRITE`, `VM_EXEC`. Ký tự thứ tư là `s` khi VMA có cờ `VM_MAYSHARE`, còn lại là `p` |
| Offset | `00002000` | Vị trí trong file nơi mapping bắt đầu, bằng `vm_pgoff` nhân 4096. Anonymous mapping luôn in 0 |
| Thiết bị | `00:1c` | Số major:minor của filesystem chứa file, ở dạng hex. Anonymous mapping in `00:00` |
| Inode | `3356058` | Số inode của file, ở dạng thập phân. Anonymous mapping in 0 |
| Tên | `/tmp/maps_columns.dat` | Đường dẫn file, tên do kernel đặt, hoặc trống |

</div>

`p` nghĩa là private: ghi vào mapping thì kernel chép page đó ra cho riêng process (copy-on-write, mục 5 của [paging.md](../paging/paging.md#5-copy-on-write-khi-fork)), file và process khác không thấy. `s` nghĩa là shared: mọi process map cùng file thấy cùng các page (mục 2.1 của [shared_memory.md](../../multithread/process/ipc/shared_memory/shared_memory.md)), và thay đổi được ghi về file (mục 4 của [mmap.md](../mmap/mmap.md#4-map_shared-và-ghi-về-file)). Kernel in `s` theo `VM_MAYSHARE`, không theo `VM_SHARED`. Với file mở chỉ đọc, `mmap(MAP_SHARED)` xóa `VM_SHARED` và `VM_MAYWRITE` nhưng giữ `VM_MAYSHARE` ([mmap.c dòng 1326-1331](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1326-L1331)). Vì vậy dòng vẫn in `r--s`, nhưng `mprotect()` thêm quyền ghi thì nhận `EACCES` ([mprotect.c dòng 778-782](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L778-L782)).

Phần tên do `show_map_vma()` chọn theo thứ tự sau ([task_mmu.c dòng 262-339](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L262-L339)):

1. **File mapping** in đường dẫn của file. File đã bị xóa thì thêm đuôi ` (deleted)` ([d_path.c dòng 286-290](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c#L286-L290)). Ký tự xuống dòng trong tên được in thành `\012`, còn khoảng trắng giữ nguyên ([seq_file.c dòng 430-458](https://github.com/torvalds/linux/blob/v6.8/fs/seq_file.c#L430-L458)). Anonymous mapping dùng chung (`MAP_SHARED | MAP_ANONYMOUS`) thật ra cũng có file, là `/dev/zero (deleted)` trên shmem.
2. **Mapping đặc biệt của kernel** in tên mà mapping tự khai, như `[vvar]`, `[vdso]` và `[vsyscall]` (mục 7).
3. **`[heap]`** là VMA giao với dải từ `start_brk` tới `brk` của process. **`[stack]`** là VMA chứa `start_stack`, đỉnh stack lúc chương trình bắt đầu ([mm.h dòng 887-906](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L887-L906)).
4. **`[anon:<tên>]`** là anonymous mapping được đặt tên bằng `prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, ...)`, có từ Linux 5.17. Tên chỉ gồm ký tự ASCII in được, trừ `` \ ` $ [ ] ``, dài tối đa 79 ký tự ([sys.c dòng 2322-2356](https://github.com/torvalds/linux/blob/v6.8/kernel/sys.c#L2322-L2356)). Anonymous mapping dùng chung được đặt tên thì in `[anon_shmem:<tên>]`.
5. **Còn lại là anonymous mapping không tên**: cột tên trống, và dòng kết thúc bằng một khoảng trắng.

Kernel đệm phần đầu dòng tới 72 ký tự bằng `seq_setwidth()`, rồi `seq_pad()` thêm một khoảng trắng trước tên ([seq_file.c dòng 847-860](https://github.com/torvalds/linux/blob/v6.8/fs/seq_file.c#L847-L860)). Với địa chỉ 12 chữ số hex, tên luôn bắt đầu ở chỉ số 73 của dòng.

Chương trình dưới đây tạo một mapping cho mỗi trường hợp trên, in dòng maps của từng mapping với dấu `$` đánh dấu cuối dòng, rồi parse một dòng bằng `sscanf()`:

<details>
<summary>Code</summary>

```cpp
// Show every column of a /proc/self/maps line: one mapping per variant
// (file offset, shared read-only, shared writable, deleted file, odd file
// names, anonymous, named anonymous, PROT_NONE), its maps line and a check,
// then a minimal parser of one line.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra maps_columns.cpp -o /tmp/maps_columns
//   cd /tmp && /tmp/maps_columns

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

// From linux/prctl.h (Linux 5.17+); the Ubuntu 22.04 headers lack them.
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0

static char snap[64 << 10];
static char line[512];

// Copy the maps line that contains addr into line[].
static const char *line_of(const void *addr) {
    int fd = open("/proc/self/maps", O_RDONLY);
    ssize_t len = 0, n;
    while ((n = read(fd, snap + len, sizeof snap - 1 - len)) > 0)
        len += n;
    close(fd);
    snap[len] = '\0';
    for (char *p = snap; *p; p = std::strchr(p, '\n') + 1) {
        unsigned long lo, hi;
        std::sscanf(p, "%lx-%lx", &lo, &hi);
        if ((unsigned long)addr >= lo && (unsigned long)addr < hi) {
            size_t k = std::strchr(p, '\n') - p;
            std::memcpy(line, p, k);
            line[k] = '\0';
            return line;
        }
    }
    return "not found";
}

// '$' marks the end of the line, so a trailing space stays visible.
static void show(const char *tag, const void *addr) {
    std::printf("%s %s$\n", tag, line_of(addr));
}

static int make_file(const char *path, int pages) {
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    char page[4096];
    for (int i = 0; i < pages; ++i) {
        std::memset(page, 'A' + i, sizeof page); // page i holds 'A' + i
        if (write(fd, page, sizeof page) != sizeof page)
            return -1;
    }
    return fd;
}

int main() {
    const char *file = "/tmp/maps_columns.dat";
    int rw = make_file(file, 3);
    int ro = open(file, O_RDONLY);

    // (a) private read-only mapping of file offset 8192 (page 2)
    char *a = (char *)mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, ro, 8192);
    show("(a)", a);
    struct stat st;
    fstat(ro, &st);
    std::printf("    first byte '%c'; stat: dev %02x:%02x inode %lu\n", a[0],
                major(st.st_dev), minor(st.st_dev), (unsigned long)st.st_ino);

    // (b) shared mapping through a read-only fd
    void *b = mmap(nullptr, 4096, PROT_READ, MAP_SHARED, ro, 0);
    show("(b)", b);
    int r = mprotect(b, 4096, PROT_READ | PROT_WRITE);
    std::printf("    mprotect(PROT_READ|PROT_WRITE) = %d %s\n", r,
                r ? strerrorname_np(errno) : "");

    // (c) shared writable mapping through a read-write fd
    void *c = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rw, 0);
    show("(c)", c);

    // (d) the file is unlinked while (a) still maps it
    unlink(file);
    show("(d)", a);

    // (e) a space and a newline in the file name
    const char *space = "/tmp/maps columns.dat";
    const char *newline = "/tmp/maps\ncolumns.dat";
    int fs = make_file(space, 1), fn = make_file(newline, 1);
    void *es = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fs, 0);
    void *en = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fn, 0);
    show("(e)", en);
    show("(e)", es);

    // (f) anonymous private mapping, then named with prctl
    const int anon = MAP_PRIVATE | MAP_ANONYMOUS;
    void *f = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, anon, -1, 0);
    show("(f)", f);
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, f, 4096, "demo");
    show("(f)", f);
    r = prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, f, 4096, "a]b");
    std::printf("    prctl name \"a]b\" = %d %s\n", r,
                r ? strerrorname_np(errno) : "");

    // (g) anonymous shared mapping, then named with prctl
    const int shanon = MAP_SHARED | MAP_ANONYMOUS;
    void *g = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, shanon, -1, 0);
    show("(g)", g);
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, g, 4096, "demo");
    show("(g)", g);

    // (h) PROT_NONE
    void *h = mmap(nullptr, 4096, PROT_NONE, anon, -1, 0);
    show("(h)", h);

    // Parse the line of the file whose name has a space. The name is the
    // rest of the line after the inode and the padding spaces.
    unsigned long lo, hi, off, ino;
    unsigned maj, min;
    char perms[5];
    int pos = 0;
    const char *l = line_of(es);
    std::sscanf(l, "%lx-%lx %4s %lx %x:%x %lu %n", &lo, &hi, perms, &off,
                &maj, &min, &ino, &pos);
    std::printf("parsed: start %lx end %lx size %lu perms %s offset %lx\n",
                lo, hi, hi - lo, perms, off);
    std::printf("        dev %02x:%02x inode %lu name \"%s\" (index %d)\n",
                maj, min, ino, l + pos, pos);
    unlink(space);
    unlink(newline);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra maps_columns.cpp -o /tmp/maps_columns
cd /tmp && /tmp/maps_columns
# -> (a) 71ed26e53000-71ed26e54000 r--p 00002000 00:1c 3356058                    /tmp/maps_columns.dat$
# ->     first byte 'C'; stat: dev 00:1c inode 3356058
# -> (b) 71ed26e19000-71ed26e1a000 r--s 00000000 00:1c 3356058                    /tmp/maps_columns.dat$
# ->     mprotect(PROT_READ|PROT_WRITE) = -1 EACCES
# -> (c) 71ed26e18000-71ed26e19000 rw-s 00000000 00:1c 3356058                    /tmp/maps_columns.dat$
# -> (d) 71ed26e53000-71ed26e54000 r--p 00002000 00:1c 3356058                    /tmp/maps_columns.dat (deleted)$
# -> (e) 71ed26e16000-71ed26e17000 r--p 00000000 00:1c 3356110                    /tmp/maps\012columns.dat$
# -> (e) 71ed26e17000-71ed26e18000 r--p 00000000 00:1c 3356078                    /tmp/maps columns.dat$
# -> (f) 71ed26e15000-71ed26e16000 rw-p 00000000 00:00 0 $
# -> (f) 71ed26e15000-71ed26e16000 rw-p 00000000 00:00 0                          [anon:demo]$
# ->     prctl name "a]b" = -1 EINVAL
# -> (g) 71ed26e14000-71ed26e15000 rw-s 00000000 00:01 71074                      /dev/zero (deleted)$
# -> (g) 71ed26e14000-71ed26e15000 rw-s 00000000 00:01 71074                      [anon_shmem:demo]$
# -> (h) 71ed26e13000-71ed26e14000 ---p 00000000 00:00 0 $
# -> parsed: start 71ed26e17000 end 71ed26e18000 size 4096 perms r--p offset 0
# ->         dev 00:1c inode 3356078 name "/tmp/maps columns.dat" (index 73)
```

</details>

Từng dòng:

- **(a)** Offset `00002000` là 8192, vì chương trình map từ offset 8192 của file. Byte đầu đọc qua mapping là `'C'`, tức page thứ ba của file. `stat()` cho đúng thiết bị `00:1c` và inode của dòng maps.
- **(b)** `r--s` qua fd mở chỉ đọc, và `mprotect()` thêm quyền ghi nhận `EACCES`, như đã giải thích ở trên.
- **(c)** `rw-s` qua fd mở đọc ghi.
- **(d)** Cùng mapping với (a), sau khi `unlink()` file: tên có thêm ` (deleted)`. Mapping vẫn dùng được, vì nó giữ file chứ không giữ tên.
- **(e)** Tên có ký tự xuống dòng in thành `maps\012columns.dat`, tên có khoảng trắng in nguyên.
- **(f)** Anonymous mapping in `00000000 00:00 0` rồi một khoảng trắng. Sau `prctl()` thì có tên `[anon:demo]`. Tên chứa `]` bị từ chối bằng `EINVAL`.
- **(g)** Anonymous mapping dùng chung in `/dev/zero (deleted)` trên thiết bị `00:01`, mount shmem nội bộ của kernel. Sau `prctl()` nó in `[anon_shmem:demo]`.
- **(h)** Mapping `PROT_NONE` in `---p`: không đọc, không ghi, không chạy được. Đây là vùng chỉ giữ chỗ (reserve), hoặc guard page: page không có quyền nào, đặt sát stack để lệnh tràn stack chạm vào nó là nhận SIGSEGV.
- **Dòng `parsed`**: `sscanf()` với `"%lx-%lx %4s %lx %x:%x %lu %n"` đọc năm cột đầu, `%n` cho vị trí bắt đầu tên, và tên là phần còn lại của dòng. Cách này giữ được khoảng trắng trong tên. Tách tên theo khoảng trắng thì `/tmp/maps columns.dat` thành hai cột.

Hai bẫy khi tự viết bộ parse: tên có thể chứa khoảng trắng và ` (deleted)`, và dòng không tên kết thúc bằng khoảng trắng chứ không kết thúc ngay sau inode.

### 2.3. Bản đồ đầy đủ của một process

Chương trình dưới đây đặt một object vào mỗi vùng ở mục 2.1, tạo một worker thread, rồi từ worker in `/proc/self/maps`. Mỗi dòng có thêm kích thước, khoảng trống tính từ cuối dòng trước (`gap KiB`), và các object nằm trong dòng đó. `main TCB` và `worker TCB` là `pthread_self()` của hai thread. Đó là TCB (thread control block), tức `struct pthread` mà glibc dùng để quản lý một thread:

<details>
<summary>Code</summary>

```cpp
// Print every line of /proc/self/maps with its size and the objects it holds:
// one object in each region (text, rodata, RELRO, data, BSS, heap, thread
// arena, mmap block, main stack, thread stack, libc). The worker thread takes
// the snapshot, so its stack and its malloc arena exist at that moment.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread maps.cpp -o /tmp/maps
//   cd /tmp && env -i PATH=/usr/bin:/bin /tmp/maps

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

int data = 1;                           // .data
int bss;                                // .bss
static char big[16 << 20];              // 16 MiB of .bss
const char *const names[] = {"a", "b"}; // pointers relocated at load: RELRO

struct obj {
    const char *name;
    const void *addr;
};
obj objs[20];
int nobjs;

static void add(const char *name, const void *addr) {
    objs[nobjs++] = {name, addr};
}

__attribute__((noinline)) void probe() { asm volatile(""); }

static void *worker(void *) {
    char snap[64 << 10];
    add("worker local", snap);
    add("worker TCB", (const void *)pthread_self());
    add("worker malloc(64)", std::malloc(64));

    // Snapshot first: nothing below allocates before the file is read.
    int fd = open("/proc/self/maps", O_RDONLY);
    ssize_t len = 0, n;
    while ((n = read(fd, snap + len, sizeof snap - 1 - len)) > 0)
        len += n;
    close(fd);
    snap[len] = '\0';

    long name_col = -1;
    unsigned long prev_end = 0;
    std::printf("%-12s %-4s %-8s %6s %17s %s\n", "start", "perm", "offset",
                "KiB", "gap KiB", "name, objects");
    for (char *line = snap; *line; line = std::strchr(line, '\0') + 1) {
        *std::strchr(line, '\n') = '\0';
        unsigned long lo, hi, off;
        char perms[5];
        int pos = 0;
        std::sscanf(line, "%lx-%lx %4s %lx %*x:%*x %*u %n", &lo, &hi, perms,
                    &off, &pos);
        const char *path = line + pos;
        const char *base = std::strrchr(path, '/');
        base = base ? base + 1 : path;
        if (std::strstr(path, "libc.so.6"))
            name_col = path - line;

        char tags[128] = "";
        for (int i = 0; i < nobjs; ++i) {
            unsigned long a = (unsigned long)objs[i].addr;
            if (a >= lo && a < hi)
                std::strcat(std::strcat(tags, " "), objs[i].name);
        }
        char out[256];
        int k = std::snprintf(out, sizeof out,
                              "%012lx %s %08lx %6lu %17lu %-16s%s", lo, perms,
                              off, (hi - lo) / 1024, (lo - prev_end) / 1024,
                              base, tags);
        while (k > 0 && out[k - 1] == ' ')
            out[--k] = '\0';
        std::puts(out);
        prev_end = hi;
    }
    std::printf("name column of the libc line starts at index %ld\n",
                name_col);
    unsigned long arena = (unsigned long)objs[nobjs - 1].addr;
    std::printf("worker malloc(64) at %012lx, its 64 MiB block at %012lx\n",
                arena, arena & ~((64UL << 20) - 1));
    return nullptr;
}

int main() {
    int local = 0;
    add("probe()", (const void *)&probe);
    add("\"literal\"", "literal");
    add("names[]", names);
    add("data", &data);
    add("bss", &bss);
    add("big[0]", big);
    add("big[end]", big + sizeof big - 1);
    add("malloc(64)", std::malloc(64));
    add("malloc(1MiB)", std::malloc(1 << 20));
    add("main local", &local);
    add("printf()", (const void *)&std::printf);
    add("main TCB", (const void *)pthread_self());

    pthread_t t;
    pthread_create(&t, nullptr, worker, nullptr);
    pthread_join(t, nullptr);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread maps.cpp -o /tmp/maps
cd /tmp && env -i PATH=/usr/bin:/bin /tmp/maps
# -> start        perm offset      KiB           gap KiB name, objects
# -> 57b4b0283000 r--p 00000000      4       94173399564 maps
# -> 57b4b0284000 r-xp 00001000      4                 0 maps             probe()
# -> 57b4b0285000 r--p 00002000      4                 0 maps             "literal"
# -> 57b4b0286000 r--p 00002000      4                 0 maps             names[]
# -> 57b4b0287000 rw-p 00003000      4                 0 maps             data bss big[0]
# -> 57b4b0288000 rw-p 00000000  16384                 0                  big[end]
# -> 57b4b2e3c000 rw-p 00000000    132             28368 [heap]           malloc(64)
# -> 7464f4000000 rw-p 00000000    132       30804035212                  worker malloc(64)
# -> 7464f4021000 ---p 00000000  65404                 0
# -> 7464f9a00000 ---p 00000000      4             26624
# -> 7464f9a01000 rw-p 00000000   8192                 0                  worker local worker TCB
# -> 7464fa317000 rw-p 00000000   1040              1112                  malloc(1MiB) main TCB
# -> 7464fa41b000 r--p 00000000    160                 0 libc.so.6
# -> 7464fa443000 r-xp 00028000   1620                 0 libc.so.6        printf()
# -> 7464fa5d8000 r--p 001bd000    352                 0 libc.so.6
# -> 7464fa630000 ---p 00215000      4                 0 libc.so.6
# -> 7464fa631000 r--p 00215000     16                 0 libc.so.6
# -> 7464fa635000 rw-p 00219000      8                 0 libc.so.6
# -> 7464fa637000 rw-p 00000000     52                 0
# -> 7464fa657000 rw-p 00000000      8                76
# -> 7464fa659000 r--p 00000000      8                 0 ld-linux-x86-64.so.2
# -> 7464fa65b000 r-xp 00002000    168                 0 ld-linux-x86-64.so.2
# -> 7464fa685000 r--p 0002c000     44                 0 ld-linux-x86-64.so.2
# -> 7464fa691000 r--p 00037000      8                 4 ld-linux-x86-64.so.2
# -> 7464fa693000 rw-p 00039000      8                 0 ld-linux-x86-64.so.2
# -> 7fffd5a41000 rw-p 00000000    132       12460674736 [stack]          main local
# -> 7fffd5be1000 r--p 00000000     16              1532 [vvar]
# -> 7fffd5be5000 r-xp 00000000      8                 0 [vdso]
# -> ffffffffff600000 --xp 00000000      4 18014261071210596 [vsyscall]
# -> name column of the libc line starts at index 73
# -> worker malloc(64) at 7464f4000b70, its 64 MiB block at 7464f4000000
```

</details>

Địa chỉ và vài khoảng trống đổi theo từng lần chạy, vì ASLR (mục 4). Lệnh dưới đây chạy chương trình thêm 20 lần và đo bốn khoảng trống đó:

<details>
<summary>Output</summary>

```bash
cd /tmp && for i in $(seq 20); do env -i PATH=/usr/bin:/bin /tmp/maps; done |
  awk '/\[heap\]/ {k = "heap above BSS"} / ---p .* 4 +[0-9]+$/ {k = "arena below guard"}
       /malloc\(1MiB\)/ {k = "1MiB above stack"} /\[vvar\]/ {k = "vvar above stack"}
       k {n[k]++; if (!(k in lo) || $5 < lo[k]) lo[k] = $5; if ($5 > hi[k]) hi[k] = $5;
          if ($5 % 2048 == 0) m[k]++; k = ""}
       END {for (k in n) printf "%-17s runs %d gap KiB min %d max %d, multiple of 2048: %d\n", k, n[k], lo[k], hi[k], m[k]}' |
  LC_ALL=C sort
# -> 1MiB above stack  runs 20 gap KiB min 88 max 1976, multiple of 2048: 0
# -> arena below guard runs 20 gap KiB min 4096 max 65536, multiple of 2048: 20
# -> heap above BSS    runs 20 gap KiB min 496 max 32388, multiple of 2048: 0
# -> vvar above stack  runs 20 gap KiB min 12 max 972, multiple of 2048: 0
```

</details>

`strace` của một lần chạy cho thấy system call tạo ra từng dòng. Bảng ở cuối là output của chính lần chạy đó, nên địa chỉ khớp với trace:

<details>
<summary>Output</summary>

```bash
cd /tmp && env -i PATH=/usr/bin:/bin strace -f -o /tmp/maps.trace -e trace=openat,mmap,munmap,mprotect,brk /tmp/maps > /tmp/maps.out && cat /tmp/maps.trace /tmp/maps.out
# -> 373291 brk(NULL)                        = 0x623c9b069000
# -> 373291 mmap(NULL, 8192, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7b0b240a2000
# -> 373291 openat(AT_FDCWD, "/etc/ld.so.cache", O_RDONLY|O_CLOEXEC) = 3
# -> 373291 mmap(NULL, 75084, PROT_READ, MAP_PRIVATE, 3, 0) = 0x7b0b2408f000
# -> 373291 openat(AT_FDCWD, "/lib/x86_64-linux-gnu/libc.so.6", O_RDONLY|O_CLOEXEC) = 3
# -> 373291 mmap(NULL, 2264656, PROT_READ, MAP_PRIVATE|MAP_DENYWRITE, 3, 0) = 0x7b0b23e66000
# -> 373291 mprotect(0x7b0b23e8e000, 2023424, PROT_NONE) = 0
# -> 373291 mmap(0x7b0b23e8e000, 1658880, PROT_READ|PROT_EXEC, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x28000) = 0x7b0b23e8e000
# -> 373291 mmap(0x7b0b24023000, 360448, PROT_READ, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x1bd000) = 0x7b0b24023000
# -> 373291 mmap(0x7b0b2407c000, 24576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x215000) = 0x7b0b2407c000
# -> 373291 mmap(0x7b0b24082000, 52816, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS, -1, 0) = 0x7b0b24082000
# -> 373291 mmap(NULL, 12288, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7b0b23e63000
# -> 373291 mprotect(0x7b0b2407c000, 16384, PROT_READ) = 0
# -> 373291 mprotect(0x623c98e8c000, 4096, PROT_READ) = 0
# -> 373291 mprotect(0x7b0b240dc000, 8192, PROT_READ) = 0
# -> 373291 munmap(0x7b0b2408f000, 75084)    = 0
# -> 373291 brk(NULL)                        = 0x623c9b069000
# -> 373291 brk(0x623c9b08a000)              = 0x623c9b08a000
# -> 373291 mmap(NULL, 1052672, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7b0b23d62000
# -> 373291 mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x7b0b23400000
# -> 373291 mprotect(0x7b0b23401000, 8388608, PROT_READ|PROT_WRITE) = 0
# -> 373292 mmap(NULL, 134217728, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0) = 0x7b0b1b400000
# -> 373292 munmap(0x7b0b1b400000, 12582912) = 0
# -> 373292 munmap(0x7b0b20000000, 54525952) = 0
# -> 373292 mprotect(0x7b0b1c000000, 135168, PROT_READ|PROT_WRITE) = 0
# -> 373292 openat(AT_FDCWD, "/proc/self/maps", O_RDONLY) = 3
# -> 373292 +++ exited with 0 +++
# -> 373291 +++ exited with 0 +++
# -> start        perm offset      KiB           gap KiB name, objects
# -> 623c98e89000 r--p 00000000      4      105480862244 maps
# -> 623c98e8a000 r-xp 00001000      4                 0 maps             probe()
# -> 623c98e8b000 r--p 00002000      4                 0 maps             "literal"
# -> 623c98e8c000 r--p 00002000      4                 0 maps             names[]
# -> 623c98e8d000 rw-p 00003000      4                 0 maps             data bss big[0]
# -> 623c98e8e000 rw-p 00000000  16384                 0                  big[end]
# -> 623c9b069000 rw-p 00000000    132             18284 [heap]           malloc(64)
# -> 7b0b1c000000 rw-p 00000000    132       26635943384                  worker malloc(64)
# -> 7b0b1c021000 ---p 00000000  65404                 0
# -> 7b0b23400000 ---p 00000000      4             53248
# -> 7b0b23401000 rw-p 00000000   8192                 0                  worker local worker TCB
# -> 7b0b23d62000 rw-p 00000000   1040              1412                  malloc(1MiB) main TCB
# -> 7b0b23e66000 r--p 00000000    160                 0 libc.so.6
# -> 7b0b23e8e000 r-xp 00028000   1620                 0 libc.so.6        printf()
# -> 7b0b24023000 r--p 001bd000    352                 0 libc.so.6
# -> 7b0b2407b000 ---p 00215000      4                 0 libc.so.6
# -> 7b0b2407c000 r--p 00215000     16                 0 libc.so.6
# -> 7b0b24080000 rw-p 00219000      8                 0 libc.so.6
# -> 7b0b24082000 rw-p 00000000     52                 0
# -> 7b0b240a2000 rw-p 00000000      8                76
# -> 7b0b240a4000 r--p 00000000      8                 0 ld-linux-x86-64.so.2
# -> 7b0b240a6000 r-xp 00002000    168                 0 ld-linux-x86-64.so.2
# -> 7b0b240d0000 r--p 0002c000     44                 0 ld-linux-x86-64.so.2
# -> 7b0b240dc000 r--p 00037000      8                 4 ld-linux-x86-64.so.2
# -> 7b0b240de000 rw-p 00039000      8                 0 ld-linux-x86-64.so.2
# -> 7fff93480000 rw-p 00000000    132        5320199808 [stack]          main local
# -> 7fff9354e000 r--p 00000000     16               692 [vvar]
# -> 7fff93552000 r-xp 00000000      8                 0 [vdso]
# -> ffffffffff600000 --xp 00000000      4 18014261072298672 [vsyscall]
# -> name column of the libc line starts at index 73
# -> worker malloc(64) at 7b0b1c000b70, its 64 MiB block at 7b0b1c000000
```

</details>

Program header và symbol của file thực thi:

<details>
<summary>Output</summary>

```bash
readelf -lW /tmp/maps | grep -E "LOAD|RELRO" && nm -n /tmp/maps | grep -E " (data|bss|_ZL3big|_ZL5names|_end)$"
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x000aa8 0x000aa8 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x000a15 0x000a15 R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x00037c 0x00037c R   0x1000
# ->   LOAD           0x002d20 0x0000000000003d20 0x0000000000003d20 0x0002f4 0x10004a0 RW  0x1000
# ->   GNU_RELRO      0x002d20 0x0000000000003d20 0x0000000000003d20 0x0002e0 0x0002e0 R   0x1
# -> 0000000000003d30 d _ZL5names
# -> 0000000000004010 D data
# -> 00000000000041a0 B bss
# -> 00000000000041c0 b _ZL3big
# -> 00000000010041c0 B _end
```

</details>

Lệnh dưới đây đổi các kích thước trong trace ra KiB, để so với cột `KiB` của maps:

<details>
<summary>Output</summary>

```bash
echo $(( 8392704 / 1024 )) $(( (1052672 + 12288) / 1024 )) $(( (75084 + 4095) / 4096 * 4 )) $(( (52816 + 4095) / 4096 * 4 )) $(( 135168 / 1024 )) $(( (12582912 + 54525952) / 1048576 )) $(( ((0x10041c0 + 0xfff) & ~0xfff) - 0x5000 >> 10 ))
# -> 8196 1040 76 52 132 64 16384
```

</details>

Đọc bảng từ địa chỉ thấp lên cao, tức từ dòng đầu xuống:

- **File thực thi có năm dòng file và một dòng anonymous.** File có bốn segment `LOAD`. Segment đọc ghi bị `ld.so` tách thành dòng `r--p` chứa `names[]` và dòng `rw-p` chứa `data` (mục 3.1). Dòng anonymous 16384 KiB là phần BSS nằm ngoài page cuối của file (mục 3.2). Hai dòng cùng in offset `00002000`, vì cùng một page của file được map ở hai địa chỉ (mục 3).
- **`[heap]` 132 KiB** là kết quả của `malloc(64)` đầu tiên trong main thread: strace có `brk()` nới 0x21000 byte, tức 135168 byte (mục 5.1). `[heap]` cách cuối BSS từ 496 tới 32388 KiB qua 20 lần chạy, luôn dưới 32 MiB (mục 4.1).
- **Arena của worker** gồm 132 KiB `rw-p` và 65404 KiB `---p`, bắt đầu ở một địa chỉ chia hết cho 64 MiB. Arena là heap riêng mà glibc cấp cho thread khác main thread. Strace có `mmap()` 128 MiB với `PROT_NONE`, hai `munmap()` cộng lại 64 MiB, rồi `mprotect()` mở 135168 byte (mục 5.3).
- **Stack của worker** gồm guard page 4 KiB `---p` và 8192 KiB `rw-p`, từ một lần `mmap()` 8392704 byte. `worker TCB` nằm ở đỉnh mapping này (mục 6.2).
- **Dòng 1040 KiB** là hai mapping bị kernel gộp làm một. Khối `malloc(1 << 20)` là một `mmap()` 1052672 byte. Nó nằm sát ngay dưới mapping 12 KiB mà `ld.so` tạo cho TLS (thread-local storage, vùng biến riêng của từng thread) và `struct pthread` của main thread ([rtld.c dòng 2041-2043](https://github.com/bminor/glibc/blob/glibc-2.35/elf/rtld.c#L2041-L2043), [dl-tls.c dòng 420-450](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c#L420-L450)). Hai anonymous mapping liền nhau, cùng quyền, nên kernel gộp chúng thành một VMA ([mục 4.3 của vma.md](vma/vma.md#43-gộp-và-tách)). `main TCB` trong dòng này là bằng chứng. Mục 5.2 nói thêm về khối lớn.
- **libc có sáu dòng**, gồm một page `---p` giữa hai segment, và một dòng anonymous 52 KiB là BSS của libc (mục 3).
- **Dòng 8 KiB có gap 76 KiB** là hai page mà `ld.so` cấp cho bộ cấp phát nội bộ của nó, trước khi nạp libc ([dl-minimal-malloc.c dòng 33-71](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-minimal-malloc.c#L33-L71)). Khoảng trống 76 KiB bên dưới là chỗ `/etc/ld.so.cache` dài 75084 byte từng được map rồi gỡ (`munmap()` ở cuối trace).
- **`ld.so` có năm dòng** và một lỗ 4 KiB chưa map giữa hai segment. Kernel map `ld.so`, và kernel gỡ hẳn chỗ hở thay vì để lại dòng `---p` như `ld.so` làm với libc (mục 3).
- **Vùng mmap được lấp từ trên xuống theo thứ tự tạo**: `ld.so`, các page của `ld.so`, libc, TLS của main thread, khối 1 MiB, stack của worker, rồi arena của worker. Các khoảng trống lẻ đến từ một quy tắc của kernel 6.8: anonymous mapping từ 2 MiB trở lên được căn theo 2 MiB ([mmap.c dòng 1838-1840](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1838-L1840), [huge_memory.c dòng 807-850](https://github.com/torvalds/linux/blob/v6.8/mm/huge_memory.c#L807-L850)). Mục đích là để mapping có thể dùng huge page, page 2 MiB mà CPU dịch bằng một mục duy nhất của page table (mục 3.4 của [paging.md](../paging/paging.md#34-tlb-và-huge-page)). Vì vậy guard page của stack worker luôn nằm ở một biên 2 MiB, và khoảng giữa arena với guard page là bội của 2048 KiB ở cả 20 lần chạy.
- **`[stack]` 132 KiB** gồm một page chứa tham số và biến môi trường, cộng 128 KiB kernel nới sẵn (mục 6.1).
- **`[vvar]` 16 KiB và `[vdso]` 8 KiB** nằm trên `[stack]` từ 12 tới 972 KiB qua 20 lần chạy (mục 4.1, mục 7.1).
- **`[vsyscall]`** là dòng cuối, ở nửa kernel. Khoảng trống của nó gồm cả lỗ không canonical (mục 7.2).
- **Dòng cuối của chương trình** xác nhận tên bắt đầu ở chỉ số 73 (mục 2.2), và khối 64 MiB chứa `malloc(64)` của worker bắt đầu đúng ở dòng arena.

Hai kết luận cần nhớ khi đọc maps của chương trình thật. Heap không chỉ là `[heap]`: `malloc(64)` của worker và khối 1 MiB của main thread đều nằm ở vùng mmap. Và một dòng maps không chắc ứng với một lần `mmap()`: kernel gộp các mapping liền nhau cùng thuộc tính, và `mprotect()` tách một mapping thành nhiều dòng.

Lệnh dưới đây đổi các khoảng trống của lần chạy đầu ra TiB và MiB cho hình ở mục 2. Khoảng trống trên cùng tính từ cuối `[vdso]` tới `TASK_SIZE_MAX`:

<details>
<summary>Output</summary>

```bash
for k in 94173399564 30804035212 12460674736; do LC_ALL=C awk -v k=$k 'BEGIN { printf "%.0f KiB = %.1f TiB\n", k, k / 2^30 }'; done
for k in 28368 1532 $(( (0x7ffffffff000 - 0x7fffd5be7000) / 1024 )); do LC_ALL=C awk -v k=$k 'BEGIN { printf "%.0f KiB = %.1f MiB\n", k, k / 2^10 }'; done
# -> 94173399564 KiB = 87.7 TiB
# -> 30804035212 KiB = 28.7 TiB
# -> 12460674736 KiB = 11.6 TiB
# -> 28368 KiB = 27.7 MiB
# -> 1532 KiB = 1.5 MiB
# -> 692320 KiB = 676.1 MiB
```

</details>

## 3. Mapping của file thực thi

Compiler xếp code và dữ liệu vào các **section**: `.text` chứa code, `.rodata` chứa hằng, `.data` chứa biến global có giá trị đầu khác 0, `.bss` chứa biến global bằng 0. Linker gom các section cùng quyền thành **segment** kiểu `PT_LOAD`, ghi trong program header của file ELF. Mỗi `PT_LOAD` có bốn trường quyết định mapping: `p_offset` là vị trí trong file, `p_vaddr` là địa chỉ ảo tính từ đầu file, `p_filesz` là số byte lấy từ file, `p_memsz` là số byte trong bộ nhớ.

Hai bên chia nhau việc map. Kernel map các segment của file thực thi và của `ld.so` ngay trong system call `execve()`, bằng `load_elf_binary()`. Sau đó `ld.so` chạy trong process và map từng thư viện `.so` bằng `mmap()`. Trace ở cuối mục cho thấy chương trình không có system call nào map file thực thi hay `ld.so`.

Với mỗi `PT_LOAD`, `elf_load()` gọi `elf_map()` để map phần lấy từ file ([binfmt_elf.c dòng 356-386](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L356-L386), [dòng 400-445](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L400-L445)). Mapping phải bắt đầu ở biên page, nên kernel lùi điểm đầu về biên page gần nhất và lấy thêm đúng phần lẻ đó từ file:

$$
\begin{aligned}
\text{start} &= \text{bias} + \texttt{ELF\_PAGESTART}(\texttt{p\_vaddr}) \\
\text{len} &= \texttt{ELF\_PAGEALIGN}(\texttt{p\_filesz} + \texttt{ELF\_PAGEOFFSET}(\texttt{p\_vaddr})) \\
\text{offset} &= \texttt{p\_offset} - \texttt{ELF\_PAGEOFFSET}(\texttt{p\_vaddr})
\end{aligned}
$$

Trong đó `ELF_PAGESTART` làm tròn xuống bội của 4096, `ELF_PAGEOFFSET` là phần dư khi chia cho 4096, `ELF_PAGEALIGN` làm tròn lên. Load bias là độ dời giữa địa chỉ ELF ghi trong file và địa chỉ lúc chạy: địa chỉ lúc chạy bằng địa chỉ ELF cộng load bias. Với file PIE, kernel chọn load bias ở mỗi lần chạy (mục 4.1). File `ET_EXEC`, build bằng `-no-pie`, được map đúng ở `p_vaddr` của nó, nên load bias bằng 0 ([binfmt_elf.c dòng 1051-1057](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1051-L1057)). Với segment có `p_memsz` lớn hơn `p_filesz`, kernel còn xóa phần cuối page file và map thêm page anonymous cho phần dư (mục 3.2).

Hình dưới vẽ bốn `PT_LOAD` của chương trình ở lab dưới: bên trái là vị trí trong file, bên phải là các page trong bộ nhớ. Mũi tên nối mỗi page file với page bộ nhớ mà nó được map vào:

<p align="center">
  <img src="images/elf_mapping.svg" alt="Bốn segment PT_LOAD của file elf_map được map thành sáu dòng trong bộ nhớ: page file 0x2000 được map hai lần, page đầu của segment đọc ghi bị khóa thành RELRO, và phần BSS dư thành mapping anonymous 16 MiB">
</p>

Trong file, segment đọc ghi bắt đầu ở offset `0x2d50`, cùng page file `0x2000` với rodata (`0x2000-0x2364`). Trong bộ nhớ, nó bắt đầu ở `0x3d50`, page kế tiếp, nên rodata và dữ liệu đọc ghi không chung một page bộ nhớ. gABI cho phép hai vị trí lệch nhau như vậy, vì chỉ đòi `p_vaddr` và `p_offset` đồng dư theo modulo page size ([gABI, Program Header](https://www.sco.com/developers/gabi/latest/ch5.pheader.html)). Vì vậy page file `0x2000` được map hai lần: ở `0x2000` cho rodata, và ở `0x3000` cho đầu segment đọc ghi.

Chương trình dưới đây đọc program header của chính nó, tính mapping mà kernel phải tạo cho từng `PT_LOAD` theo các công thức trên, rồi so với `/proc/self/maps`:

<details>
<summary>Code</summary>

```cpp
// Predicts the mapping of each PT_LOAD with the arithmetic of the kernel's
// elf_map()/elf_load() and compares it with /proc/self/maps.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra elf_map.cpp -o /tmp/elf_map && /tmp/elf_map
#include <elf.h>
#include <sys/auxv.h>
#include <cstdio>
#include <cstring>

const char *const names[] = {"alpha", "beta", "gamma"};
int counter = 42;
static char big[16 << 20];

struct line {
    unsigned long lo, hi, off;
    char perm[5], path[256];
};

// Reads /proc/self/maps into m (at most max lines), returns the count.
static int read_maps(line *m, int max) {
    FILE *f = fopen("/proc/self/maps", "r");
    char buf[512];
    int nm = 0;
    while (nm < max && fgets(buf, sizeof buf, f)) {
        line &l = m[nm++];
        int n = 0;
        sscanf(buf, "%lx-%lx %4s %lx %*s %*s %n", &l.lo, &l.hi, l.perm, &l.off, &n);
        buf[strcspn(buf, "\n")] = 0;
        snprintf(l.path, sizeof l.path, "%s", buf[n] ? buf + n : "(anon)");
    }
    fclose(f);
    return nm;
}

const unsigned long pg = 4096;
static unsigned long pstart(unsigned long a) { return a & ~(pg - 1); }
static unsigned long palign(unsigned long a) { return (a + pg - 1) & ~(pg - 1); }
static unsigned long poff(unsigned long a) { return a & (pg - 1); }

// Prints the maps lines inside [lo, hi) and checks that they cover it
// without gaps, come from `path`, and have file offset off + (start - lo).
static int check(const line *m, int nm, unsigned long lo, unsigned long hi, unsigned long off,
                 const char *path) {
    printf("  predict %lx-%lx      0x%lx %s\n", lo, hi, off, path);
    unsigned long next = lo;
    bool ok = true;
    for (int i = 0; i < nm; i++) {
        const line &l = m[i];
        if (l.hi <= lo || l.lo >= hi) continue;
        printf("  maps    %lx-%lx %s 0x%lx %s\n", l.lo, l.hi, l.perm, l.off, l.path);
        if (l.lo != next || l.hi > hi || strcmp(l.path, path) != 0) ok = false;
        if (strcmp(path, "(anon)") != 0 && l.off != off + (l.lo - lo)) ok = false;
        next = l.hi;
    }
    if (next != hi) ok = false;
    printf("  -> %s\n", ok ? "match" : "MISMATCH");
    return ok ? 0 : 1;
}

int main() {
    big[counter] = 1;
    unsigned long at_phdr = getauxval(AT_PHDR), phnum = getauxval(AT_PHNUM);
    auto *ph = reinterpret_cast<const Elf64_Phdr *>(at_phdr);
    unsigned long bias = 0;
    for (unsigned long i = 0; i < phnum; i++)
        if (ph[i].p_type == PT_PHDR) bias = at_phdr - ph[i].p_vaddr;
    line m[128];
    int nm = read_maps(m, 128);
    const char *exe = "";
    for (int i = 0; i < nm; i++)
        if (m[i].lo <= at_phdr && at_phdr < m[i].hi) exe = m[i].path;
    printf("load bias 0x%lx  names %p  counter %p  big %p\n", bias,
           (const void *)names, (void *)&counter, (void *)big);
    int bad = 0;
    for (unsigned long i = 0; i < phnum; i++) {
        const Elf64_Phdr &p = ph[i];
        if (p.p_type == PT_LOAD) {
            printf("LOAD %c%c%c vaddr 0x%lx off 0x%lx filesz 0x%lx memsz 0x%lx\n",
                   p.p_flags & PF_R ? 'r' : '-', p.p_flags & PF_W ? 'w' : '-',
                   p.p_flags & PF_X ? 'x' : '-', p.p_vaddr, p.p_offset,
                   p.p_filesz, p.p_memsz);
            unsigned long lo = bias + pstart(p.p_vaddr);
            unsigned long len = palign(p.p_filesz + poff(p.p_vaddr));
            bad += check(m, nm, lo, lo + len, p.p_offset - poff(p.p_vaddr), exe);
            if (p.p_memsz > p.p_filesz) {
                unsigned long zlo = palign(bias + p.p_vaddr + p.p_filesz);
                unsigned long zhi = palign(bias + p.p_vaddr + p.p_memsz);
                printf(" bss tail by vm_brk_flags(): %lu bytes\n", zhi - zlo);
                if (zhi > zlo) bad += check(m, nm, zlo, zhi, 0, "(anon)");
            }
        } else if (p.p_type == PT_GNU_RELRO) {
            unsigned long lo = pstart(bias + p.p_vaddr);
            unsigned long hi = pstart(bias + p.p_vaddr + p.p_memsz);
            printf("GNU_RELRO vaddr 0x%lx memsz 0x%lx -> mprotect(%lx, 0x%lx, PROT_READ)\n",
                   p.p_vaddr, p.p_memsz, lo, hi - lo);
        }
    }
    printf("mismatches %d\n", bad);
    return bad;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra elf_map.cpp -o /tmp/elf_map && /tmp/elf_map
# -> load bias 0x593229a3c000  names 0x593229a3fd60  counter 0x593229a40010  big 0x593229a40040
# -> LOAD r-- vaddr 0x0 off 0x0 filesz 0x8f8 memsz 0x8f8
# ->   predict 593229a3c000-593229a3d000      0x0 /tmp/elf_map
# ->   maps    593229a3c000-593229a3d000 r--p 0x0 /tmp/elf_map
# ->   -> match
# -> LOAD r-x vaddr 0x1000 off 0x1000 filesz 0x859 memsz 0x859
# ->   predict 593229a3d000-593229a3e000      0x1000 /tmp/elf_map
# ->   maps    593229a3d000-593229a3e000 r-xp 0x1000 /tmp/elf_map
# ->   -> match
# -> LOAD r-- vaddr 0x2000 off 0x2000 filesz 0x364 memsz 0x364
# ->   predict 593229a3e000-593229a3f000      0x2000 /tmp/elf_map
# ->   maps    593229a3e000-593229a3f000 r--p 0x2000 /tmp/elf_map
# ->   -> match
# -> LOAD rw- vaddr 0x3d50 off 0x2d50 filesz 0x2c4 memsz 0x10002f0
# ->   predict 593229a3f000-593229a41000      0x2000 /tmp/elf_map
# ->   maps    593229a3f000-593229a40000 r--p 0x2000 /tmp/elf_map
# ->   maps    593229a40000-593229a41000 rw-p 0x3000 /tmp/elf_map
# ->   -> match
# ->  bss tail by vm_brk_flags(): 16777216 bytes
# ->   predict 593229a41000-59322aa41000      0x0 (anon)
# ->   maps    593229a41000-59322aa41000 rw-p 0x0 (anon)
# ->   -> match
# -> GNU_RELRO vaddr 0x3d50 memsz 0x2b0 -> mprotect(593229a3f000, 0x1000, PROT_READ)
# -> mismatches 0
for i in 1 2 3 4 5; do /tmp/elf_map | grep -E '^load bias|^mismatches' | paste -sd' '; done
# -> load bias 0x64a16cab3000  names 0x64a16cab6d60  counter 0x64a16cab7010  big 0x64a16cab7040 mismatches 0
# -> load bias 0x579ad44a3000  names 0x579ad44a6d60  counter 0x579ad44a7010  big 0x579ad44a7040 mismatches 0
# -> load bias 0x648430c55000  names 0x648430c58d60  counter 0x648430c59010  big 0x648430c59040 mismatches 0
# -> load bias 0x59962468f000  names 0x599624692d60  counter 0x599624693010  big 0x599624693040 mismatches 0
# -> load bias 0x64174cfa3000  names 0x64174cfa6d60  counter 0x64174cfa7010  big 0x64174cfa7040 mismatches 0
readelf -lW /tmp/elf_map
# -> 
# -> Elf file type is DYN (Position-Independent Executable file)
# -> Entry point 0x15c0
# -> There are 13 program headers, starting at offset 64
# -> 
# -> Program Headers:
# ->   Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align
# ->   PHDR           0x000040 0x0000000000000040 0x0000000000000040 0x0002d8 0x0002d8 R   0x8
# ->   INTERP         0x000318 0x0000000000000318 0x0000000000000318 0x00001c 0x00001c R   0x1
# ->       [Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x0008f8 0x0008f8 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x000859 0x000859 R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x000364 0x000364 R   0x1000
# ->   LOAD           0x002d50 0x0000000000003d50 0x0000000000003d50 0x0002c4 0x10002f0 RW  0x1000
# ->   DYNAMIC        0x002d78 0x0000000000003d78 0x0000000000003d78 0x0001f0 0x0001f0 RW  0x8
# ->   NOTE           0x000338 0x0000000000000338 0x0000000000000338 0x000030 0x000030 R   0x8
# ->   NOTE           0x000368 0x0000000000000368 0x0000000000000368 0x000044 0x000044 R   0x4
# ->   GNU_PROPERTY   0x000338 0x0000000000000338 0x0000000000000338 0x000030 0x000030 R   0x8
# ->   GNU_EH_FRAME   0x0021a0 0x00000000000021a0 0x00000000000021a0 0x00003c 0x00003c R   0x4
# ->   GNU_STACK      0x000000 0x0000000000000000 0x0000000000000000 0x000000 0x000000 RW  0x10
# ->   GNU_RELRO      0x002d50 0x0000000000003d50 0x0000000000003d50 0x0002b0 0x0002b0 R   0x1
# -> 
# ->  Section to Segment mapping:
# ->   Segment Sections...
# ->    00     
# ->    01     .interp 
# ->    02     .interp .note.gnu.property .note.gnu.build-id .note.ABI-tag .gnu.hash .dynsym .dynstr .gnu.version .gnu.version_r .rela.dyn .rela.plt 
# ->    03     .init .plt .plt.got .plt.sec .text .fini 
# ->    04     .rodata .eh_frame_hdr .eh_frame 
# ->    05     .init_array .fini_array .data.rel.ro .dynamic .got .data .bss 
# ->    06     .dynamic 
# ->    07     .note.gnu.property 
# ->    08     .note.gnu.build-id .note.ABI-tag 
# ->    09     .note.gnu.property 
# ->    10     .eh_frame_hdr 
# ->    11     
# ->    12     .init_array .fini_array .data.rel.ro .dynamic .got 
readelf -SW /tmp/elf_map | grep -E ' \.(init_array|fini_array|data\.rel\.ro|dynamic|got|data|bss|comment) '
# ->   [21] .init_array       INIT_ARRAY      0000000000003d50 002d50 000008 08  WA  0   0  8
# ->   [22] .fini_array       FINI_ARRAY      0000000000003d58 002d58 000008 08  WA  0   0  8
# ->   [23] .data.rel.ro      PROGBITS        0000000000003d60 002d60 000018 00  WA  0   0 16
# ->   [24] .dynamic          DYNAMIC         0000000000003d78 002d78 0001f0 10  WA  7   0  8
# ->   [25] .got              PROGBITS        0000000000003f68 002f68 000090 08  WA  0   0  8
# ->   [26] .data             PROGBITS        0000000000004000 003000 000014 00  WA  0   0  8
# ->   [27] .bss              NOBITS          0000000000004020 003014 1000020 00  WA  0   0 32
# ->   [28] .comment          PROGBITS        0000000000000000 003014 00002d 01  MS  0   0  1
```

</details>

Các dòng chính:

- **`load bias`** là `getauxval(AT_PHDR)` trừ `p_vaddr` của segment `PHDR` (`0x40`). Nó luôn chia hết cho 4096 và đổi ở mỗi lần chạy, như năm dòng chạy lại cho thấy.
- **Ba `LOAD` đầu** mỗi cái gọn trong một page, nên mỗi cái thành một dòng maps, đúng như dự đoán. Bảng section-to-segment của `readelf` đánh số theo thứ tự program header, nên ba `LOAD` đầu là segment 02, 03 và 04. Segment 02 chứa ELF header, `.interp`, các note, bảng symbol động và bảng relocation. Segment 03 là code. Segment 04 là rodata.
- **`LOAD` đọc ghi** có `p_vaddr` `0x3d50` và `p_offset` `0x2d50`. Phần lẻ là `0xd50`, nên mapping bắt đầu ở bias + `0x3000`, lấy từ offset `0x2000` của file, dài `ELF_PAGEALIGN(0x2c4 + 0xd50)` = `0x2000` byte. Kernel tạo một mapping `rw-p` hai page. Maps lại in hai dòng, vì `ld.so` đã khóa page đầu thành chỉ đọc (mục 3.1). Hai dòng `r--p` liền nhau không gộp được, vì offset của chúng không liên tiếp.
- **`bss tail`** là mapping anonymous 16777216 byte mà kernel tạo cho phần BSS dư (mục 3.2).
- **`GNU_RELRO`** dài `0x2b0` byte từ `0x3d50`, kết thúc đúng ở `0x4000`. `ld.so` sẽ gọi `mprotect()` cho page bias + `0x3000`.
- **`readelf -SW`** cho thấy `.data` bắt đầu ở `0x4000`, ngay sau RELRO, và `.bss` không có byte nào trong file (kiểu `NOBITS`).

Trace dưới đây ghi các system call của một lần chạy, rồi tính lại mọi kích thước và offset của libc từ `readelf -lW` của libc:

<details>
<summary>Output</summary>

```bash
env -i PATH=/usr/bin:/bin strace -o /tmp/elf_map.trace -E LD_SHOW_AUXV=1 -e trace=execve,openat,mmap,mprotect,munmap,brk /tmp/elf_map > /tmp/elf_map.out
grep -E '^AT_PHDR|^AT_BASE|^load bias|^GNU_RELRO' /tmp/elf_map.out
# -> AT_PHDR:              0x6390f1977040
# -> AT_BASE:              0x702dc056e000
# -> load bias 0x6390f1977000  names 0x6390f197ad60  counter 0x6390f197b010  big 0x6390f197b040
# -> GNU_RELRO vaddr 0x3d50 memsz 0x2b0 -> mprotect(6390f197a000, 0x1000, PROT_READ)
grep -E 'execve|openat|DENYWRITE|MAP_FIXED|mprotect' /tmp/elf_map.trace
# -> execve("/tmp/elf_map", ["/tmp/elf_map"], 0x63c8d71c55b0 /* 2 vars */) = 0
# -> openat(AT_FDCWD, "/etc/ld.so.cache", O_RDONLY|O_CLOEXEC) = 3
# -> openat(AT_FDCWD, "/lib/x86_64-linux-gnu/libc.so.6", O_RDONLY|O_CLOEXEC) = 3
# -> mmap(NULL, 2264656, PROT_READ, MAP_PRIVATE|MAP_DENYWRITE, 3, 0) = 0x702dc0330000
# -> mprotect(0x702dc0358000, 2023424, PROT_NONE) = 0
# -> mmap(0x702dc0358000, 1658880, PROT_READ|PROT_EXEC, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x28000) = 0x702dc0358000
# -> mmap(0x702dc04ed000, 360448, PROT_READ, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x1bd000) = 0x702dc04ed000
# -> mmap(0x702dc0546000, 24576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_FIXED|MAP_DENYWRITE, 3, 0x215000) = 0x702dc0546000
# -> mmap(0x702dc054c000, 52816, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS, -1, 0) = 0x702dc054c000
# -> mprotect(0x702dc0546000, 16384, PROT_READ) = 0
# -> mprotect(0x6390f197a000, 4096, PROT_READ) = 0
# -> mprotect(0x702dc05a6000, 8192, PROT_READ) = 0
# -> openat(AT_FDCWD, "/proc/self/maps", O_RDONLY) = 3
readelf -lW /lib/x86_64-linux-gnu/libc.so.6 | grep -E 'LOAD|RELRO'
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x027fe0 0x027fe0 R   0x1000
# ->   LOAD           0x028000 0x0000000000028000 0x0000000000028000 0x1943c1 0x1943c1 R E 0x1000
# ->   LOAD           0x1bd000 0x00000000001bd000 0x00000000001bd000 0x0579a4 0x0579a4 R   0x1000
# ->   LOAD           0x2158f0 0x00000000002168f0 0x00000000002168f0 0x004f98 0x012560 RW  0x1000
# ->   GNU_RELRO      0x2158f0 0x00000000002168f0 0x00000000002168f0 0x003710 0x003710 R   0x1
base=$(grep -A1 libc.so.6 /tmp/elf_map.trace | sed -n '2s/.*= //p')
readelf -lW /lib/x86_64-linux-gnu/libc.so.6 | awk '$1 == "LOAD" || $1 == "GNU_RELRO" {print $1, $2, $3, $5, $6}' | {
  while read t off va fs ms; do
    if [ $t = LOAD ]; then
      s=$((va & ~4095)); e=$(((va + fs + 4095) & ~4095)); a=$((va + ms))
      [ -z "$first" ] && first=$s && fend=$e
      printf 'LOAD  %x len %7d off 0x%x\n' $((base + s)) $((e - s)) $((off & ~4095))
      [ $a -gt $e ] && printf 'bss   %x len %7d anon\n' $((base + e)) $((a - e))
      last=$s; alloc=$a
    else
      rs=$((va & ~4095)); re=$(((va + ms) & ~4095))
      printf 'RELRO %x len %7d\n' $((base + rs)) $((re - rs))
    fi
  done
  printf 'span  %x len %7d\n' $((base + first)) $((alloc - first))
  printf 'hole  %x len %7d PROT_NONE\n' $((base + fend)) $((last - fend))
}
# -> LOAD  702dc0330000 len  163840 off 0x0
# -> LOAD  702dc0358000 len 1658880 off 0x28000
# -> LOAD  702dc04ed000 len  360448 off 0x1bd000
# -> LOAD  702dc0546000 len   24576 off 0x215000
# -> bss   702dc054c000 len   52816 anon
# -> RELRO 702dc0546000 len   16384
# -> span  702dc0330000 len 2264656
# -> hole  702dc0358000 len 2023424 PROT_NONE
b=$(sed -n 's/^AT_BASE: *//p' /tmp/elf_map.out)
readelf -lW /lib64/ld-linux-x86-64.so.2 | awk '$1 == "GNU_RELRO" {print $3, $6}' | {
  read va ms; lo=$(((b + va) & ~4095)); hi=$(((b + va + ms) & ~4095))
  printf 'ld.so GNU_RELRO vaddr 0x%x memsz 0x%x -> %x len %d\n' $va $ms $lo $((hi - lo))
}
# -> ld.so GNU_RELRO vaddr 0x38620 memsz 0x19e0 -> 702dc05a6000 len 8192
grep -A1 libc.so.6 /proc/self/maps | sed "s/ *$//"
# -> 719b7df31000-719b7df59000 r--p 00000000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7df59000-719b7e0ee000 r-xp 00028000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7e0ee000-719b7e146000 r--p 001bd000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7e146000-719b7e147000 ---p 00215000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7e147000-719b7e14b000 r--p 00215000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7e14b000-719b7e14d000 rw-p 00219000 00:1c 2985720                    /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 719b7e14d000-719b7e15a000 rw-p 00000000 00:00 0
```

</details>

Ba điều trace cho thấy:

- **Không có `openat()` nào cho `/tmp/elf_map` hay `ld.so`.** Kernel đã map cả hai trong `execve()`. `AT_BASE` là địa chỉ kernel chọn cho `ld.so` trong vùng mmap. Kernel báo nó qua auxv, mảng thông tin kernel đặt trên stack cho chương trình (mục 6.1).
- **`ld.so` map libc theo bốn bước** của `_dl_map_segments()` ([dl-map-segments.h dòng 83-125](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-map-segments.h#L83-L125), [dòng 133-189](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-map-segments.h#L133-L189)). Một `mmap()` 2264656 byte phủ cả libc, từ đầu segment đầu tới cuối `p_memsz` của segment cuối, với quyền của segment đầu. Một `mprotect(PROT_NONE)` 2023424 byte phủ từ cuối segment đầu tới đầu segment cuối. Ba `mmap(MAP_FIXED)` đặt ba segment sau đè lên vùng đó. Cuối cùng là một `mmap()` anonymous 52816 byte cho BSS của libc, kernel làm tròn lên 53248 byte.
- **Có ba lệnh `mprotect(PROT_READ)` cho RELRO**: 16384 byte của libc, 4096 byte của `/tmp/elf_map` đúng như chương trình dự đoán, và 8192 byte của chính `ld.so`.

Page `---p` của libc ở offset `0x215000` là phần của vùng `PROT_NONE` mà không segment nào phủ lại. Kernel làm khác khi map `ld.so`: nó gỡ hẳn phần thừa sau segment đầu, nên chỗ hở của `ld.so` không thành dòng nào (mục 2.3). Cờ `MAP_DENYWRITE` mà glibc truyền bị kernel 6.8 bỏ qua hoàn toàn ([mman.h dòng 34-45](https://github.com/torvalds/linux/blob/v6.8/include/linux/mman.h#L34-L45)).

### 3.1. RELRO

Segment đọc ghi chứa những con trỏ mà file không biết trước giá trị. Đó là bảng GOT (global offset table), nơi giữ địa chỉ của hàm và biến ở thư viện khác, và các mảng `const` chứa con trỏ như `names[]`. File PIE chỉ biết địa chỉ nạp lúc chạy, nên `ld.so` phải ghi các giá trị này khi nạp. Bước này gọi là relocation. Ghi xong, `ld.so` khóa vùng đó thành chỉ đọc bằng `mprotect()`. Kỹ thuật này gọi là RELRO (relocation read-only), và vùng được khóa là segment `PT_GNU_RELRO`.

`_dl_protect_relro()` làm tròn xuống cả hai đầu của vùng RELRO ([dl-reloc.c dòng 340-357](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-reloc.c#L340-L357)). Page chứa đầu vùng vì vậy được khóa, cả phần nằm trước vùng. Page chứa cuối vùng thì không được khóa, trừ khi cuối vùng nằm đúng ở biên page. Vì vậy linker đặt segment đọc ghi sao cho RELRO kết thúc đúng ở biên page: `0x3d50 + 0x2b0 = 0x4000`. Đây là lý do segment bắt đầu ở địa chỉ lẻ `0x3d50`.

GCC của Ubuntu link với `-z relro` và `-z now` theo mặc định ([Ubuntu ToolChain/CompilerFlags](https://github.com/ubuntu/wiki-archives/blob/cf4f80944139970d233c56418b4dda3c0ff4b2a3/UbuntuWiki/T/ToolChain-CompilerFlags.wiki#L125-L178)). `-z now` ghi cờ `BIND_NOW`, bảo `ld.so` nối mọi symbol ngay lúc nạp thay vì đợi tới lần gọi đầu ([ld 2.38, Options](https://sourceware.org/binutils/docs-2.38/ld/Options.html)). Nhờ vậy `ld.so` không còn ghi vào GOT sau khi chương trình chạy, và cả bảng GOT nằm trong vùng bị khóa. Kẻ tấn công không ghi đè được ô GOT để chuyển hướng lời gọi hàm.

Chương trình dưới đây ghi vào `names[0]` và vào ô GOT của `puts`, với một handler SIGSEGV in `si_code` và `si_addr`. Nó được build hai lần, đổi đúng một đầu vào: lần đầu với cờ mặc định, lần sau với `-Wl,-z,norelro`:

<details>
<summary>Code</summary>

```cpp
// Writes into a .data.rel.ro array and into the GOT slot of puts and
// reports whether the write faults, with the maps line of each target.
// Build and run (default flags, then without RELRO):
//   g++ -std=c++17 -O2 -Wall -Wextra relro.cpp -o /tmp/relro && /tmp/relro
//   g++ -std=c++17 -O2 -Wall -Wextra -Wl,-z,norelro relro.cpp -o /tmp/relro_norelro && /tmp/relro_norelro
#include <elf.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/auxv.h>
#include <cstdio>
#include <cstring>

const char *const names[] = {"alpha", "beta"};
static sigjmp_buf env;
static volatile int fault_code;
static void *volatile fault_addr;

static void on_segv(int, siginfo_t *si, void *) {
    fault_code = si->si_code;
    fault_addr = si->si_addr;
    siglongjmp(env, 1);
}

// Prints the maps line containing p, or all lines naming exe (counted).
static int maps_line(const void *p, const char *exe) {
    FILE *f = fopen("/proc/self/maps", "r");
    char buf[512], perm[5], path[256];
    unsigned long lo, hi, off;
    int count = 0;
    while (fgets(buf, sizeof buf, f)) {
        path[0] = 0;
        sscanf(buf, "%lx-%lx %4s %lx %*s %*s %255s", &lo, &hi, perm, &off, path);
        unsigned long a = (unsigned long)p;
        bool hit = exe ? strcmp(path, exe) == 0 : lo <= a && a < hi;
        count += hit;
        if (hit)
            printf("  maps   %lx-%lx %s 0x%lx %s\n", lo, hi, perm, off, path);
    }
    fclose(f);
    return count;
}

static void try_write(const char *what, void **target) {
    printf("%s at %p\n", what, (void *)target);
    maps_line(target, nullptr);
    void *volatile *slot = target;
    if (sigsetjmp(env, 1) == 0) {
        void *old = *slot;
        *slot = nullptr;
        *slot = old;
        printf("  write  ok, value restored\n");
    } else {
        const char *code = "other";
        if (fault_code == SEGV_ACCERR) code = "SEGV_ACCERR";
        if (fault_code == SEGV_MAPERR) code = "SEGV_MAPERR";
        printf("  write  SIGSEGV si_code %s si_addr %p\n", code, fault_addr);
    }
}

int main(int, char **argv) {
    struct sigaction sa {};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);

    auto *ph = reinterpret_cast<const Elf64_Phdr *>(getauxval(AT_PHDR));
    unsigned long bias = 0;
    for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++)
        if (ph[i].p_type == PT_PHDR) bias = getauxval(AT_PHDR) - ph[i].p_vaddr;
    printf("load bias 0x%lx\n", bias);

    void **got;
    asm("leaq puts@GOTPCREL(%%rip), %0" : "=r"(got));
    try_write("names[0] (.data.rel.ro)", (void **)&names[0]);
    try_write("GOT slot of puts", got);
    printf("  slot holds puts: %s\n", *got == (void *)&puts ? "yes" : "no");
    printf("maps lines of %s:\n", argv[0]);
    printf("  count  %d\n", maps_line(nullptr, argv[0]));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra relro.cpp -o /tmp/relro && /tmp/relro
# -> load bias 0x5f6079352000
# -> names[0] (.data.rel.ro) at 0x5f6079355d60
# ->   maps   5f6079355000-5f6079356000 r--p 0x2000 /tmp/relro
# ->   write  SIGSEGV si_code SEGV_ACCERR si_addr 0x5f6079355d60
# -> GOT slot of puts at 0x5f6079355fe0
# ->   maps   5f6079355000-5f6079356000 r--p 0x2000 /tmp/relro
# ->   write  SIGSEGV si_code SEGV_ACCERR si_addr 0x5f6079355fe0
# ->   slot holds puts: yes
# -> maps lines of /tmp/relro:
# ->   maps   5f6079352000-5f6079353000 r--p 0x0 /tmp/relro
# ->   maps   5f6079353000-5f6079354000 r-xp 0x1000 /tmp/relro
# ->   maps   5f6079354000-5f6079355000 r--p 0x2000 /tmp/relro
# ->   maps   5f6079355000-5f6079356000 r--p 0x2000 /tmp/relro
# ->   maps   5f6079356000-5f6079357000 rw-p 0x3000 /tmp/relro
# ->   count  5
readelf -d /tmp/relro | grep -E 'FLAGS|BIND_NOW'
readelf -lW /tmp/relro | grep -E 'LOAD|GNU_RELRO'
readelf -rW /tmp/relro | grep puts
# ->  0x000000000000001e (FLAGS)              BIND_NOW
# ->  0x000000006ffffffb (FLAGS_1)            Flags: NOW PIE
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x000978 0x000978 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x00065d 0x00065d R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x00030c 0x00030c R   0x1000
# ->   LOAD           0x002d50 0x0000000000003d50 0x0000000000003d50 0x0002c0 0x0003d8 RW  0x1000
# ->   GNU_RELRO      0x002d50 0x0000000000003d50 0x0000000000003d50 0x0002b0 0x0002b0 R   0x1
# -> 0000000000003fe0  0000000300000006 R_X86_64_GLOB_DAT      0000000000000000 puts@GLIBC_2.2.5 + 0
read rva rsz < <(readelf -lW /tmp/relro | awk '$1 == "GNU_RELRO" {print $3, $6}')
printf 'GNU_RELRO     0x%x-0x%x\n' $rva $((rva + rsz))
readelf -SW /tmp/relro | sed -n 's/^ *\[ *[0-9]*\] //p' | while read name type addr off size rest; do
  case $name in .init_array|.fini_array|.data.rel.ro|.dynamic|.got|.data)
    a=$((0x$addr)); e=$((a + 0x$size)); where=outside
    [ $a -ge $((rva)) ] && [ $e -le $((rva + rsz)) ] && where=inside
    printf '%-13s 0x%x-0x%x %s\n' $name $a $e $where ;;
  esac
done
# -> GNU_RELRO     0x3d50-0x4000
# -> .init_array   0x3d50-0x3d58 inside
# -> .fini_array   0x3d58-0x3d60 inside
# -> .data.rel.ro  0x3d60-0x3d70 inside
# -> .dynamic      0x3d70-0x3f60 inside
# -> .got          0x3f60-0x4000 inside
# -> .data         0x4000-0x4010 outside
g++ -std=c++17 -O2 -Wall -Wextra -Wl,-z,norelro relro.cpp -o /tmp/relro_norelro && /tmp/relro_norelro
# -> load bias 0x586887e1e000
# -> names[0] (.data.rel.ro) at 0x586887e21320
# ->   maps   586887e21000-586887e22000 rw-p 0x2000 /tmp/relro_norelro
# ->   write  ok, value restored
# -> GOT slot of puts at 0x586887e215a0
# ->   maps   586887e21000-586887e22000 rw-p 0x2000 /tmp/relro_norelro
# ->   write  ok, value restored
# ->   slot holds puts: yes
# -> maps lines of /tmp/relro_norelro:
# ->   maps   586887e1e000-586887e1f000 r--p 0x0 /tmp/relro_norelro
# ->   maps   586887e1f000-586887e20000 r-xp 0x1000 /tmp/relro_norelro
# ->   maps   586887e20000-586887e21000 r--p 0x2000 /tmp/relro_norelro
# ->   maps   586887e21000-586887e22000 rw-p 0x2000 /tmp/relro_norelro
# ->   count  4
readelf -d /tmp/relro_norelro | grep -E 'FLAGS|BIND_NOW'
readelf -lW /tmp/relro_norelro | grep -E 'LOAD|GNU_RELRO'
readelf -rW /tmp/relro_norelro | grep puts
# ->  0x000000000000001e (FLAGS)              BIND_NOW
# ->  0x000000006ffffffb (FLAGS_1)            Flags: NOW PIE
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x000940 0x000940 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x00065d 0x00065d R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x00030c 0x00030c R   0x1000
# ->   LOAD           0x002310 0x0000000000003310 0x0000000000003310 0x0002c0 0x0003d8 RW  0x1000
# -> 00000000000035a0  0000000300000006 R_X86_64_GLOB_DAT      0000000000000000 puts@GLIBC_2.2.5 + 0
for p in /tmp/relro /tmp/relro_norelro; do
  for i in 1 2 3 4 5; do $p | grep -E -o 'SEGV_ACCERR|write  ok'; done | sort | uniq -c | while read n w; do echo "$p: $n x $w"; done
done
# -> /tmp/relro: 10 x SEGV_ACCERR
# -> /tmp/relro_norelro: 10 x write  ok
```

</details>

Trace `mprotect()` của hai bản build, cùng địa chỉ RELRO tính từ load bias:

<details>
<summary>Output</summary>

```bash
strace -o /tmp/relro.trace -e trace=mprotect /tmp/relro > /tmp/relro.out
grep PROT_READ /tmp/relro.trace
b=$(sed -n 's/^load bias //p' /tmp/relro.out)
read rva rsz < <(readelf -lW /tmp/relro | awk '$1 == "GNU_RELRO" {print $3, $6}')
printf 'relro page: mprotect(0x%x, %d, PROT_READ)\n' $(((b + rva) & ~4095)) $((((b + rva + rsz) & ~4095) - ((b + rva) & ~4095)))
# -> mprotect(0x7bfffcd92000, 16384, PROT_READ) = 0
# -> mprotect(0x63704c641000, 4096, PROT_READ) = 0
# -> mprotect(0x7bfffcdf2000, 8192, PROT_READ) = 0
# -> relro page: mprotect(0x63704c641000, 4096, PROT_READ)
strace -o /tmp/relro_norelro.trace -e trace=mprotect /tmp/relro_norelro > /tmp/relro_norelro.out
grep PROT_READ /tmp/relro_norelro.trace; sed -n 's/^load bias //p' /tmp/relro_norelro.out
# -> mprotect(0x7acdfa2e7000, 16384, PROT_READ) = 0
# -> mprotect(0x7acdfa347000, 8192, PROT_READ) = 0
# -> 0x63254dffe000
```

</details>

Kết quả của hai bản build:

- **Bản mặc định**: cả hai lần ghi đều nhận SIGSEGV với `SEGV_ACCERR`, và `si_addr` đúng là địa chỉ bị ghi. Cả hai địa chỉ nằm trong page `r--p` bias + `0x3000`. `SEGV_ACCERR` khác `SEGV_MAPERR` ở chỗ địa chỉ có thuộc một mapping, nhưng mapping đó không cho ghi ([fault.c dòng 921-926](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L921-L926)). Đường đi đầy đủ của page fault nằm ở [mục 6 của vma.md](vma/vma.md#6-page-fault-và-vma).
- **Ô GOT của `puts`** ở `0x3fe0`, theo relocation `R_X86_64_GLOB_DAT` mà `readelf -rW` in ra. Dòng `slot holds puts: yes` cho thấy `ld.so` đã điền ô này trước `main()`.
- **Các section trong RELRO**: `.init_array`, `.fini_array`, `.data.rel.ro`, `.dynamic` và `.got` đều nằm trong `[0x3d50, 0x4000)`. `.data` bắt đầu đúng ở `0x4000`, ngoài vùng khóa.
- **Bản `-z norelro`**: không còn segment `GNU_RELRO`, cả hai lần ghi đều thành công, và file thực thi chỉ còn bốn dòng maps. Segment đọc ghi cũng dời về `0x3310`, vì linker không còn phải căn cuối RELRO theo page.
- **Năm lần chạy mỗi bản** cho 10 lần `SEGV_ACCERR` và 10 lần ghi thành công: kết quả tất định.
- **Trace `mprotect()`**: bản mặc định có ba lệnh, lệnh thứ hai trùng với địa chỉ tính từ load bias và `GNU_RELRO`. Bản `norelro` chỉ còn lệnh của libc và `ld.so`.

### 3.2. BSS

BSS không chiếm byte nào trong file. gABI quy định phần `p_memsz` vượt quá `p_filesz` mang giá trị 0 và nằm ngay sau phần lấy từ file ([gABI, Program Header](https://www.sco.com/developers/gabi/latest/ch5.pheader.html)). `elf_load()` thực hiện quy định này bằng hai bước ([binfmt_elf.c dòng 400-445](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L400-L445)):

1. **Xóa phần cuối của page file cuối cùng.** Page này được map từ file, nên ngoài `.data` nó còn chứa những byte đứng sau `.data` trong file. `padzero()` ghi 0 từ `p_vaddr + p_filesz` tới hết page ([binfmt_elf.c dòng 118-128](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L118-L128)).
2. **Map phần còn lại bằng page anonymous.** `vm_brk_flags()` tạo mapping anonymous từ `ELF_PAGEALIGN(p_vaddr + p_filesz)` tới `ELF_PAGEALIGN(p_vaddr + p_memsz)`.

Chương trình dưới đây có một mảng 16 MiB trong BSS. Nó đọc 16 byte của chính file thực thi ở offset `p_offset + p_filesz`, và 16 byte ở địa chỉ tương ứng trong bộ nhớ. Bản build với `-DSMALL` bỏ mảng 16 MiB:

<details>
<summary>Code</summary>

```cpp
// Shows where .data and .bss end up: the file bytes after p_filesz versus
// the same spot in memory, the anonymous bss mapping, and smaps of the
// rw-p file line. Build and run (with a 16 MiB array, then without it):
//   g++ -std=c++17 -O2 -Wall -Wextra bss.cpp -o /tmp/bss && /tmp/bss
//   g++ -std=c++17 -O2 -Wall -Wextra -DSMALL bss.cpp -o /tmp/bss_small && /tmp/bss_small
#include <elf.h>
#include <fcntl.h>
#include <sys/auxv.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

int data_var = 1;
int bss_var;
#ifndef SMALL
static char big[16 << 20];
#endif

const unsigned long pg = 4096;
static unsigned long palign(unsigned long a) { return (a + pg - 1) & ~(pg - 1); }

static void dump(const char *label, unsigned long where, const unsigned char *b) {
    char text[17] = {};
    printf("%s 0x%lx:", label, where);
    for (int i = 0; i < 16; i++) {
        printf(" %02x", b[i]);
        text[i] = b[i] >= 0x20 && b[i] < 0x7f ? b[i] : '.';
    }
    printf("  |%s|\n", text);
}

// Prints the maps lines naming exe and the anonymous line starting at anon;
// returns the size of that anonymous line (0 if none) and the start of the
// line containing p in *p_lo.
static unsigned long maps(const char *exe, unsigned long anon, const void *p,
                          unsigned long *p_lo) {
    FILE *f = fopen("/proc/self/maps", "r");
    char buf[512], perm[5], path[256];
    unsigned long lo, hi, off, size = 0;
    while (fgets(buf, sizeof buf, f)) {
        path[0] = 0;
        sscanf(buf, "%lx-%lx %4s %lx %*s %*s %255s", &lo, &hi, perm, &off, path);
        bool is_anon = lo == anon && path[0] == 0;
        if (strcmp(path, exe) == 0 || is_anon)
            printf("  %lx-%lx %s 0x%lx %s\n", lo, hi, perm, off, is_anon ? "(anon)" : path);
        if (is_anon) size = hi - lo;
        if (lo <= (unsigned long)p && (unsigned long)p < hi) *p_lo = lo;
    }
    fclose(f);
    return size;
}

// Prints a few smaps fields of the mapping that starts at lo.
static void smaps(unsigned long lo) {
    FILE *f = fopen("/proc/self/smaps", "r");
    char buf[512];
    bool in = false;
    while (fgets(buf, sizeof buf, f)) {
        unsigned long a, b;
        if (sscanf(buf, "%lx-%lx ", &a, &b) == 2 && strchr(buf, '-') < strchr(buf, ' '))
            in = a == lo;
        else if (in && (!strncmp(buf, "Rss:", 4) || !strncmp(buf, "Private_", 8) ||
                        !strncmp(buf, "Anonymous:", 10)))
            printf("  %s", buf);
    }
    fclose(f);
}

int main(int, char **argv) {
    auto *ph = reinterpret_cast<const Elf64_Phdr *>(getauxval(AT_PHDR));
    unsigned long bias = 0;
    const Elf64_Phdr *rw = nullptr;
    for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++) {
        if (ph[i].p_type == PT_PHDR) bias = getauxval(AT_PHDR) - ph[i].p_vaddr;
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_W)) rw = &ph[i];
    }
    printf("load bias 0x%lx\n", bias);
    printf("RW LOAD vaddr 0x%lx off 0x%lx filesz 0x%lx memsz 0x%lx\n",
           rw->p_vaddr, rw->p_offset, rw->p_filesz, rw->p_memsz);
    printf("data_var %p = %d  bss_var %p = %d\n", (void *)&data_var, data_var,
           (void *)&bss_var, bss_var);
#ifndef SMALL
    printf("big %p\n", (void *)big);
#endif

    unsigned char fbuf[16];
    int fd = open("/proc/self/exe", O_RDONLY);
    unsigned long foff = rw->p_offset + rw->p_filesz;
    if (pread(fd, fbuf, 16, foff) != 16) return 1;
    close(fd);
    unsigned long mem = bias + rw->p_vaddr + rw->p_filesz;
    dump("file offset", foff, fbuf);
    dump("memory     ", mem, reinterpret_cast<const unsigned char *>(mem));
    printf("page of memory 0x%lx, page of data_var 0x%lx\n", mem & ~(pg - 1),
           (unsigned long)&data_var & ~(pg - 1));

    unsigned long zlo = palign(bias + rw->p_vaddr + rw->p_filesz);
    unsigned long zhi = palign(bias + rw->p_vaddr + rw->p_memsz);
    printf("maps lines:\n");
    unsigned long data_lo = 0;
    unsigned long anon = maps(argv[0], zlo, &data_var, &data_lo);
    printf("anon bss: maps %lu bytes, formula %lu bytes\n", anon, zhi - zlo);
    printf("smaps of the line with data_var (%lx):\n", data_lo);
    smaps(data_lo);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra bss.cpp -o /tmp/bss && /tmp/bss
# -> load bias 0x5817d3607000
# -> RW LOAD vaddr 0x3d60 off 0x2d60 filesz 0x2b4 memsz 0x1000300
# -> data_var 0x5817d360b010 = 1  bss_var 0x5817d360b040 = 0
# -> big 0x5817d360b060
# -> file offset 0x3014: 47 43 43 3a 20 28 55 62 75 6e 74 75 20 31 31 2e  |GCC: (Ubuntu 11.|
# -> memory      0x5817d360b014: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
# -> page of memory 0x5817d360b000, page of data_var 0x5817d360b000
# -> maps lines:
# ->   5817d3607000-5817d3608000 r--p 0x0 /tmp/bss
# ->   5817d3608000-5817d3609000 r-xp 0x1000 /tmp/bss
# ->   5817d3609000-5817d360a000 r--p 0x2000 /tmp/bss
# ->   5817d360a000-5817d360b000 r--p 0x2000 /tmp/bss
# ->   5817d360b000-5817d360c000 rw-p 0x3000 /tmp/bss
# ->   5817d360c000-5817d460c000 rw-p 0x0 (anon)
# -> anon bss: maps 16777216 bytes, formula 16777216 bytes
# -> smaps of the line with data_var (5817d360b000):
# ->   Rss:                   4 kB
# ->   Private_Clean:         0 kB
# ->   Private_Dirty:         4 kB
# ->   Anonymous:             4 kB
# ->   Private_Hugetlb:       0 kB
size /tmp/bss | column -t; stat -c '%s bytes' /tmp/bss
readelf -lW /tmp/bss | grep -E 'LOAD.*RW'
readelf -SW /tmp/bss | grep -E ' \.(data|bss|comment) '
nm -n /tmp/bss | grep -E ' (data_var|completed.0|bss_var|_ZL3big|_end)$'
# -> text  data  bss       dec       hex      filename
# -> 4889  692   16777280  16782861  100160d  /tmp/bss
# -> 16648 bytes
# ->   LOAD           0x002d60 0x0000000000003d60 0x0000000000003d60 0x0002b4 0x1000300 RW  0x1000
# ->   [25] .data             PROGBITS        0000000000004000 003000 000014 00  WA  0   0  8
# ->   [26] .bss              NOBITS          0000000000004020 003014 1000040 00  WA  0   0 32
# ->   [27] .comment          PROGBITS        0000000000000000 003014 00002d 01  MS  0   0  1
# -> 0000000000004010 D data_var
# -> 0000000000004020 b completed.0
# -> 0000000000004040 B bss_var
# -> 0000000000004060 b _ZL3big
# -> 0000000001004060 B _end
for i in 1 2 3 4 5; do /tmp/bss | grep -E '^memory|^anon'; done | sed 's/0x[0-9a-f]*:/ADDR:/' | sort | uniq -c
# ->       5 anon bss: maps 16777216 bytes, formula 16777216 bytes
# ->       5 memory      ADDR: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
```

</details>

Bản build `-DSMALL`, không có mảng 16 MiB:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -DSMALL bss.cpp -o /tmp/bss_small && /tmp/bss_small
# -> load bias 0x56a739f6e000
# -> RW LOAD vaddr 0x3d60 off 0x2d60 filesz 0x2b4 memsz 0x2c0
# -> data_var 0x56a739f72010 = 1  bss_var 0x56a739f72018 = 0
# -> file offset 0x3014: 47 43 43 3a 20 28 55 62 75 6e 74 75 20 31 31 2e  |GCC: (Ubuntu 11.|
# -> memory      0x56a739f72014: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
# -> page of memory 0x56a739f72000, page of data_var 0x56a739f72000
# -> maps lines:
# ->   56a739f6e000-56a739f6f000 r--p 0x0 /tmp/bss_small
# ->   56a739f6f000-56a739f70000 r-xp 0x1000 /tmp/bss_small
# ->   56a739f70000-56a739f71000 r--p 0x2000 /tmp/bss_small
# ->   56a739f71000-56a739f72000 r--p 0x2000 /tmp/bss_small
# ->   56a739f72000-56a739f73000 rw-p 0x3000 /tmp/bss_small
# -> anon bss: maps 0 bytes, formula 0 bytes
# -> smaps of the line with data_var (56a739f72000):
# ->   Rss:                   4 kB
# ->   Private_Clean:         0 kB
# ->   Private_Dirty:         4 kB
# ->   Anonymous:             4 kB
# ->   Private_Hugetlb:       0 kB
readelf -lW /tmp/bss_small | grep -E 'LOAD.*RW'
readelf -SW /tmp/bss_small | grep -E ' \.(data|bss) '
# ->   LOAD           0x002d60 0x0000000000003d60 0x0000000000003d60 0x0002b4 0x0002c0 RW  0x1000
# ->   [25] .data             PROGBITS        0000000000004000 003000 000014 00  WA  0   0  8
# ->   [26] .bss              NOBITS          0000000000004014 003014 00000c 00  WA  0   0  4
```

</details>

Từng kết quả:

- **BSS không chiếm byte trong file.** File dài 16648 byte, trong khi `MemSiz` của segment đọc ghi là `0x1000300`, khoảng 16 MiB. `size` in phần data là 692 byte, bằng `FileSiz` `0x2b4`, và phần bss là 16777280 byte.
- **Byte trong file và byte trong bộ nhớ khác nhau.** Ở offset `0x3014` của file là chuỗi `GCC: (Ubuntu 11.`, phần đầu của section `.comment`. Ở địa chỉ tương ứng trong bộ nhớ là 16 byte 0, ở cả 5 lần chạy. Địa chỉ đó nằm cùng page với `data_var`, nên page này đã được map từ file rồi bị `padzero()` xóa 4076 byte cuối.
- **Mapping anonymous dài đúng như công thức.** `ELF_PAGEALIGN(0x3d60 + 0x1000300) - ELF_PAGEALIGN(0x3d60 + 0x2b4)` = 16777216 byte, bằng kích thước dòng anonymous trong maps.
- **Bản `-DSMALL`** có `MemSiz` `0x2c0`. Hai đầu của phần dư cùng làm tròn lên `0x5000`, nên `vm_brk_flags()` nhận độ dài 0 và không có dòng anonymous nào.
- **Page dữ liệu đã là bản sao riêng** khi `main()` chạy: `Private_Dirty` 4 kB và `Anonymous` 4 kB trong smaps của dòng `rw-p`.

Chương trình dưới đây tìm ra lệnh ghi nào đã biến page dữ liệu thành bản sao riêng. Nó chạy chương trình đích dưới `PTRACE_TRACEME`, nên process con dừng ngay sau `execve()`, trước khi `ld.so` chạy lệnh nào. Rồi nó đọc smaps và `/proc/<pid>/pagemap` của mapping `rw-p`:

<details>
<summary>Code</summary>

```cpp
// Stops a program right after execve(), before ld.so runs one instruction,
// and prints smaps fields and pagemap bits of its rw-p file mapping.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pre_main.cpp -o /tmp/pre_main && /tmp/pre_main /tmp/bss
#include <fcntl.h>
#include <signal.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

int main(int argc, char **argv) {
    if (argc < 2) return 1;
    pid_t pid = fork();
    if (pid == 0) {
        ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
        execv(argv[1], argv + 1);
        _exit(127);
    }
    int st;
    waitpid(pid, &st, 0);
    printf("child stopped by %s\n", WIFSTOPPED(st) ? strsignal(WSTOPSIG(st)) : "?");

    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/smaps", pid);
    FILE *f = fopen(path, "r");
    unsigned long lo = 0, hi = 0, foff = 0;
    bool in = false;
    while (fgets(buf, sizeof buf, f)) {
        unsigned long a, b, off;
        char perm[5], name[256] = "";
        if (sscanf(buf, "%lx-%lx %4s %lx %*s %*s %255s", &a, &b, perm, &off, name) >= 4) {
            in = strcmp(perm, "rw-p") == 0 && strcmp(name, argv[1]) == 0;
            if (in) {
                lo = a;
                hi = b;
                foff = off;
                printf("%lx-%lx %s 0x%lx %s\n", a, b, perm, off, name);
            }
        } else if (in && (!strncmp(buf, "Rss:", 4) || !strncmp(buf, "Private_", 8) ||
                          !strncmp(buf, "Anonymous:", 10))) {
            printf("  %s", buf);
        }
    }
    fclose(f);

    snprintf(path, sizeof path, "/proc/%d/pagemap", pid);
    int fd = open(path, O_RDONLY);
    for (unsigned long a = lo; a < hi; a += 4096) {
        uint64_t e = 0;
        if (pread(fd, &e, 8, a / 4096 * 8) != 8) return 1;
        printf("  page %lx (file off 0x%lx): pagemap 0x%016llx present %d file-page %d\n",
               a, foff + (a - lo), (unsigned long long)e, (int)(e >> 63 & 1),
               (int)(e >> 61 & 1));
    }
    close(fd);
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pre_main.cpp -o /tmp/pre_main && /tmp/pre_main /tmp/bss
# -> child stopped by Trace/breakpoint trap
# -> 5d5754f5d000-5d5754f5f000 rw-p 0x2000 /tmp/bss
# ->   Rss:                   4 kB
# ->   Private_Clean:         0 kB
# ->   Private_Dirty:         4 kB
# ->   Anonymous:             4 kB
# ->   Private_Hugetlb:       0 kB
# ->   page 5d5754f5d000 (file off 0x2000): pagemap 0x0080000000000000 present 0 file-page 0
# ->   page 5d5754f5e000 (file off 0x3000): pagemap 0x8180000000000000 present 1 file-page 0
/tmp/pre_main /tmp/bss_small
# -> child stopped by Trace/breakpoint trap
# -> 5c0228f74000-5c0228f76000 rw-p 0x2000 /tmp/bss_small
# ->   Rss:                   4 kB
# ->   Private_Clean:         0 kB
# ->   Private_Dirty:         4 kB
# ->   Anonymous:             4 kB
# ->   Private_Hugetlb:       0 kB
# ->   page 5c0228f74000 (file off 0x2000): pagemap 0x0080000000000000 present 0 file-page 0
# ->   page 5c0228f75000 (file off 0x3000): pagemap 0x8180000000000000 present 1 file-page 0
readelf -rW /tmp/bss | grep -E 'RELATIVE|COPY'
# -> 0000000000003d60  0000000000000008 R_X86_64_RELATIVE                         1530
# -> 0000000000003d68  0000000000000008 R_X86_64_RELATIVE                         14f0
# -> 0000000000004008  0000000000000008 R_X86_64_RELATIVE                         4008
for p in '/tmp/pre_main /tmp/bss' /tmp/bss; do
  for i in 1 2 3 4 5; do $p | grep Private_Dirty; done | sort | uniq -c | while read n rest; do echo "$p: $n x $rest"; done
done
# -> /tmp/pre_main /tmp/bss: 5 x Private_Dirty:         4 kB
# -> /tmp/bss: 5 x Private_Dirty:         4 kB
```

</details>

Bản sao riêng do chính bước xóa BSS (`padzero()`) tạo ra, trước khi `ld.so` chạy. Lúc dừng, segment đọc ghi vẫn là một dòng `rw-p` hai page, vì `ld.so` chưa chạy `mprotect()` cho RELRO. Đã có đúng một page `Private_Dirty`. Pagemap của page ở offset file `0x3000` có bit 63 (page có trong RAM) và không có bit 61 (page của file) ([pagemap.rst dòng 16-31](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/pagemap.rst?plain=1#L16-L31)), tức là một page anonymous. Lệnh ghi duy nhất của kernel vào mapping này trong `execve()` là `padzero()`. Ghi vào mapping private của file không sửa file: kernel chép page file ra một page anonymous mới rồi ghi vào bản chép (copy-on-write, mục 5 của [paging.md](../paging/paging.md#5-copy-on-write-khi-fork)). Relocation của `ld.so` ở `0x4008` sau đó ghi vào page đã được chép.

## 4. ASLR

Mỗi lần `execve()`, kernel chọn ngẫu nhiên điểm đặt của từng vùng. Kỹ thuật này gọi là ASLR (address space layout randomization). Mục đích là để kẻ tấn công không đoán trước được code và dữ liệu nằm ở đâu. `kernel.randomize_va_space` quyết định phạm vi: 0 tắt, 1 dời vùng mmap, stack, vDSO và file PIE, còn 2 dời thêm heap ([kernel.rst dòng 1126-1145](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst?plain=1#L1126-L1145)). Kernel chỉ dời khi process có cờ `PF_RANDOMIZE`. Cờ này được bật khi `randomize_va_space` khác 0 và personality của process không có `ADDR_NO_RANDOMIZE` ([binfmt_elf.c dòng 1006-1007](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1006-L1007)). `setarch -R` và gdb đặt personality đó để tắt ASLR cho một chương trình.

### 4.1. Phạm vi và entropy

Mỗi vùng có công thức riêng. Bảng dưới tóm tắt chúng theo kernel 6.8, kèm số bit thay đổi qua 1000 lần chạy trong lab ở cuối mục:

<div align="center">

| Vùng | Điểm đặt | Phần ngẫu nhiên | Bit đổi của phần ngẫu nhiên, 1000 lần chạy |
|:---|:---|:---|:---|
| File thực thi | `ELF_ET_DYN_BASE` cộng `arch_mmap_rnd()` | 2³² page, tới 16 TiB | 12-43 |
| Vùng mmap | `mmap_base`, ngay dưới stack và một khoảng trống | 2³² page, tới 16 TiB | 12-43 |
| `[stack]` | `STACK_TOP` trừ một số page | 2²² page, tới 16 GiB | 12-33 |
| Đỉnh stack lúc vào chương trình | Thêm 0 tới 8191 byte, căn 16 byte | Khoảng 512 vị trí | 4-33 |
| `[heap]` | Cuối BSS cộng một số page | 8192 page, tới 32 MiB | 12-24 |
| `[vvar]`, `[vdso]` | Trên `[stack]`, trước biên 2 MiB kế tiếp | Tới 512 page | 12-20, tính từ cuối `[stack]` |

</div>

Từng công thức, theo source:

- **File thực thi.** Với file PIE có interpreter, `load_elf_binary()` đặt load bias bằng `ELF_ET_DYN_BASE` cộng `arch_mmap_rnd()`, rồi làm tròn xuống page ([binfmt_elf.c dòng 1086-1104](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1086-L1104)). `ELF_ET_DYN_BASE` bằng hai phần ba của `DEFAULT_MAP_WINDOW` ([elf.h dòng 233-239](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/elf.h#L233-L239)). `arch_mmap_rnd()` lấy một số ngẫu nhiên `mmap_rnd_bits` bit rồi nhân 4096 ([mmap.c dòng 60-80](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c#L60-L80)). Ubuntu build với `mmap_rnd_bits` bằng 32. Trên x86-64, Kconfig cho `mmap_rnd_bits` từ 28 tới 32, và upstream mặc định 28, tức chỉ dời trong 1 TiB ([arch/x86/Kconfig dòng 330-336](https://github.com/torvalds/linux/blob/v6.8/arch/x86/Kconfig#L330-L336), [arch/Kconfig dòng 1024-1028](https://github.com/torvalds/linux/blob/v6.8/arch/Kconfig#L1024-L1028)).
- **Vùng mmap.** Mapping đầu tiên của vùng này là `ld.so`, kernel đặt nó ngay dưới `mmap_base = PAGE_ALIGN(TASK_SIZE - gap - rnd)` ([mmap.c dòng 82-106](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c#L82-L106)). Trong đó rnd là `arch_mmap_rnd()` như trên. Khoảng trống gap bằng `RLIMIT_STACK`, cộng độ dời tối đa của stack `0x3fffff000` ([mmap.c dòng 36-50](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c#L36-L50)), cộng stack guard gap 1 MiB, khoảng trống kernel luôn giữ giữa `[stack]` và mapping bên dưới (mục 6.1) ([mm/mmap.c dòng 2159-2173](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2159-L2173)). Kernel kẹp gap trong khoảng từ 128 MiB tới 5/6 của `TASK_SIZE`. Mục đích là chừa chỗ cho stack mọc mà không đụng vùng mmap.
- **Stack.** `randomize_stack_top()` trừ `(random & 0x3fffff) * 4096` khỏi `STACK_TOP` ([util.c dòng 322-336](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L322-L336), [elf.h dòng 329-339](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/elf.h#L329-L339)). Sau đó `arch_align_stack()` trừ thêm 0 tới 8191 byte và căn xuống bội 16 ([process.c dòng 1024-1034](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/process.c#L1024-L1034)). Bước này chạy hai lần: một lần trước khi chốt đầu trên của `[stack]`, rồi làm tròn lên page ([exec.c dòng 786-787](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L786-L787)), và một lần khi đặt các con trỏ của chương trình (mục 6.1).
- **Heap.** `start_brk` bắt đầu ở cuối BSS làm tròn lên page ([binfmt_elf.c dòng 1197](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1197)). Khi `randomize_va_space` lớn hơn 1, `arch_randomize_brk()` cộng một số page ngẫu nhiên trong 32 MiB ([binfmt_elf.c dòng 1254-1270](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1254-L1270), [process.c dòng 1031-1034](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/process.c#L1031-L1034), [util.c dòng 338-368](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L338-L368)). Heap vì vậy luôn nằm gần file thực thi.
- **vDSO.** `vdso_addr()` lấy đầu trên của stack làm gợi ý, rồi cộng một số page ngẫu nhiên, sao cho vùng vẫn nằm trước biên 2 MiB kế tiếp ([vma.c dòng 277-327](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c#L277-L327)).

Lệnh dưới đây tính các hằng số từ những công thức trên bằng số học của bash:

<details>
<summary>Output</summary>

```bash
t=$(( (1 << 47) - 4096 ))
align() { echo $(( ($1 + 4095) & ~4095 )); }
printf 'TASK_SIZE_MAX               %#x\n' $t
printf 'ELF_ET_DYN_BASE             %#x\n' $(( t / 3 * 2 ))
printf 'exe base, rnd 0             %#x\n' $(( t / 3 * 2 & ~4095 ))
printf 'exe base, rnd max           %#x\n' $(( (t / 3 * 2 & ~4095) + ((1 << 32) - 1) * 4096 ))
printf 'gap, ASLR on, 8 MiB stack   %#x\n' $(( (8 << 20) + 0x3fffff * 4096 + 256 * 4096 ))
printf 'mmap_base, ASLR on, rnd 0   %#x\n' $(align $(( t - (8 << 20) - 0x3fffff * 4096 - 256 * 4096 )))
printf 'mmap_base, ASLR off         %#x\n' $(align $(( t - (128 << 20) )))
printf 'mmap_base, unlimited, rnd 0 %#x\n' $(align $(( t - t / 6 * 5 )))
printf 'max stack shift             %#x\n' $(( 0x3fffff * 4096 ))
printf 'heap offsets                %d pages\n' $(( 0x02000000 / 4096 ))
# -> TASK_SIZE_MAX               0x7ffffffff000
# -> ELF_ET_DYN_BASE             0x555555554aaa
# -> exe base, rnd 0             0x555555554000
# -> exe base, rnd max           0x655555553000
# -> gap, ASLR on, 8 MiB stack   0x4008ff000
# -> mmap_base, ASLR on, rnd 0   0x7ffbff700000
# -> mmap_base, ASLR off         0x7ffff7fff000
# -> mmap_base, unlimited, rnd 0 0x155555556000
# -> max stack shift             0x3fffff000
# -> heap offsets                8192 pages
```

</details>

Chương trình dưới đây chạy lại chính nó 1000 lần với cấu hình mặc định, 20 lần với personality `ADDR_NO_RANDOMIZE`, và 200 lần với `RLIMIT_STACK` không giới hạn. Mỗi lần, process con báo địa chỉ của các vùng. Process cha đếm số giá trị khác nhau, tìm dải bit thay đổi, và kiểm từng công thức:

<details>
<summary>Code</summary>

```cpp
// Runs itself many times and checks where the kernel puts the executable,
// heap, ld.so, libc, stack and vDSO under three settings: default,
// ADDR_NO_RANDOMIZE, and RLIMIT_STACK unlimited. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra aslr.cpp -o /tmp/aslr
//   cd /tmp && env -i PATH=/usr/bin:/bin /tmp/aslr   (1000 + 20 + 200 runs)
//   /tmp/aslr child                                  (one record)
#include <sys/auxv.h>
#include <sys/personality.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

extern "C" char __executable_start[], _end[];
extern char** environ;

using u64 = unsigned long;
const u64 page = 4096;
const u64 dyn_base = 0x555555554000;  // ELF_ET_DYN_BASE, page aligned
const u64 stack_top = 0x7ffffffff000; // STACK_TOP
const u64 rnd_limit = 1UL << 44;      // 2^32 pages (mmap_rnd_bits = 32)

enum { exe, bss_end, start_brk, libc, ld_base, ld_end, stack_lo, stack_hi,
       start_stk, at_random, local, vvar, vdso, vdso_end, sysinfo, nfield };
const char* names[nfield] = {
    "exe", "bss_end", "start_brk", "libc", "ld_base", "ld_end", "stack_lo",
    "stack_hi", "start_stk", "at_random", "local", "vvar", "vdso", "vdso_end",
    "sysinfo"};

struct record {
  u64 v[nfield] = {};
  std::string above_ld;  // name of the mapping right above ld.so
};

struct mapping {
  u64 lo, hi;
  std::string name;
};

// /proc/self/stat field n (1-based); fields after the comm are space separated
u64 stat_field(int n) {
  char buf[1024] = {};
  FILE* f = fopen("/proc/self/stat", "r");
  size_t len = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[len] = 0;
  char* p = strrchr(buf, ')') + 2;  // field 3
  for (int i = 3; i < n; i++) p = strchr(p, ' ') + 1;
  return strtoul(p, nullptr, 10);
}

void child(const int* local_var) {
  std::vector<mapping> maps;
  FILE* f = fopen("/proc/self/maps", "r");
  char line[512];
  while (fgets(line, sizeof line, f)) {
    mapping m{};
    int n = 0;
    sscanf(line, "%lx-%lx %*s %*s %*s %*s %n", &m.lo, &m.hi, &n);
    m.name = line + n;
    if (!m.name.empty() && m.name.back() == '\n') m.name.pop_back();
    maps.push_back(m);
  }
  fclose(f);

  record r;
  r.v[exe] = (u64)__executable_start;
  r.v[bss_end] = (u64)_end;
  r.v[start_brk] = stat_field(47);
  r.v[start_stk] = stat_field(28);
  r.v[ld_base] = getauxval(AT_BASE);
  r.v[at_random] = getauxval(AT_RANDOM);
  r.v[sysinfo] = getauxval(AT_SYSINFO_EHDR);
  r.v[local] = (u64)local_var;
  std::string ld_path;
  for (size_t i = 0; i < maps.size(); i++) {
    const mapping& m = maps[i];
    if (m.lo == r.v[ld_base]) ld_path = m.name;
    if (!ld_path.empty() && m.name == ld_path) {
      r.v[ld_end] = m.hi;
      r.above_ld = i + 1 < maps.size() ? maps[i + 1].name : "none";
    }
    size_t n = m.name.size();
    if (!r.v[libc] && n > 10 && m.name.compare(n - 10, 10, "/libc.so.6") == 0)
      r.v[libc] = m.lo;
    if (m.name == "[stack]") r.v[stack_lo] = m.lo, r.v[stack_hi] = m.hi;
    if (m.name == "[vvar]") r.v[vvar] = m.lo;
    if (m.name == "[vdso]") r.v[vdso] = m.lo, r.v[vdso_end] = m.hi;
  }
  for (int i = 0; i < nfield; i++) printf("%-10s 0x%012lx\n", names[i], r.v[i]);
  const char* above = r.above_ld.empty() ? "-" : r.above_ld.c_str();
  printf("%-10s %s\n", "above_ld", above);
}

enum mode { def, norand, unlim };

record run_once(const char* self, mode md) {
  int fd[2];
  if (pipe(fd) != 0) exit(1);
  pid_t pid = fork();
  if (pid == 0) {
    dup2(fd[1], 1);
    close(fd[0]);
    close(fd[1]);
    if (md == norand) personality(personality(0xffffffff) | ADDR_NO_RANDOMIZE);
    if (md == unlim) {
      rlimit rl{RLIM_INFINITY, RLIM_INFINITY};
      setrlimit(RLIMIT_STACK, &rl);
    }
    char* argv[] = {(char*)self, (char*)"child", nullptr};
    execve(self, argv, environ);
    _exit(127);
  }
  close(fd[1]);
  std::string out;
  char buf[4096];
  ssize_t n;
  while ((n = read(fd[0], buf, sizeof buf)) > 0) out.append(buf, n);
  close(fd[0]);
  waitpid(pid, nullptr, 0);

  record r;
  size_t pos = 0;
  while (pos < out.size()) {
    size_t eol = out.find('\n', pos);
    std::string ln = out.substr(pos, eol - pos);
    pos = eol + 1;
    size_t sp = ln.find(' ');
    std::string key = ln.substr(0, sp);
    std::string val = ln.substr(ln.find_first_not_of(' ', sp));
    if (key == "above_ld") r.above_ld = val;
    for (int i = 0; i < nfield; i++)
      if (key == names[i]) r.v[i] = strtoul(val.c_str(), nullptr, 16);
  }
  return r;
}

u64 page_up(u64 x) { return (x + page - 1) & ~(page - 1); }

std::string bit_range(const std::vector<u64>& v) {
  u64 diff = 0;
  for (u64 x : v) diff |= x ^ v[0];
  if (!diff) return "-";
  return std::to_string(__builtin_ctzl(diff)) + ".." +
         std::to_string(63 - __builtin_clzl(diff));
}

size_t distinct(std::vector<u64> v) {
  std::sort(v.begin(), v.end());
  return std::unique(v.begin(), v.end()) - v.begin();
}

using rec = const record&;

struct column {
  const char* name;
  std::function<u64(rec)> get;
};

void stats(const std::vector<record>& rs, const std::vector<column>& cols) {
  printf("%-10s %5s %5s  %-14s  %-14s  %s\n", "field", "runs", "dist", "min",
         "max", "bits");
  std::vector<std::string> fixed;
  for (const column& c : cols) {
    std::vector<u64> v;
    for (rec r : rs) v.push_back(c.get(r));
    size_t d = distinct(v);
    u64 lo = *std::min_element(v.begin(), v.end());
    u64 hi = *std::max_element(v.begin(), v.end());
    char buf[96];
    if (d == 1) {
      snprintf(buf, sizeof buf, "%-9s 0x%lx", c.name, lo);
      fixed.push_back(buf);
      continue;
    }
    printf("%-10s %5zu %5zu  0x%012lx  0x%012lx  %s\n", c.name, v.size(), d,
           lo, hi, bit_range(v).c_str());
  }
  printf("same in all %zu runs:\n", rs.size());
  for (size_t i = 0; i < fixed.size(); i++)
    if (i % 3 == 2 || i + 1 == fixed.size())
      printf("  %s\n", fixed[i].c_str());
    else
      printf("  %-24s", fixed[i].c_str());
}

struct check {
  std::string text;
  std::function<bool(rec)> ok;
};

void checks(const std::vector<record>& rs, const std::vector<check>& cs) {
  for (const check& c : cs) {
    size_t k = std::count_if(rs.begin(), rs.end(), c.ok);
    printf("%4zu/%zu runs: %s\n", k, rs.size(), c.text.c_str());
  }
}

// number of distinct values in n draws from k equally likely values:
// mean and standard deviation, printed as "mean+-sd"
std::string expected_distinct(double n, double k) {
  double q1 = std::pow(1 - 1 / k, n), q2 = std::pow(1 - 2 / k, n);
  double var = k * (k - 1) * q2 + k * q1 - k * k * q1 * q1;
  char buf[64];
  snprintf(buf, sizeof buf, "%.1f+-%.1f", k * (1 - q1), std::sqrt(var));
  return buf;
}

int main(int argc, char** argv) {
  int local_var = 0;
  if (argc > 1 && strcmp(argv[1], "child") == 0) {
    child(&local_var);
    return 0;
  }
  char self[256] = {};
  if (readlink("/proc/self/exe", self, sizeof self - 1) <= 0) return 1;

  const mode modes[3] = {def, norand, unlim};
  const int runs[3] = {1000, 20, 200};
  // mmap_base with rnd = 0 for each mode (kernel v6.8 mmap_base())
  const u64 mmap_top[3] = {0x7ffbff700000, 0x7ffff7fff000, 0x155555556000};
  const char* titles[3] = {"default (RLIMIT_STACK 8 MiB)",
                           "ADDR_NO_RANDOMIZE", "RLIMIT_STACK unlimited"};
  std::vector<record> all[3];
  for (int m = 0; m < 3; m++)
    for (int i = 0; i < runs[m]; i++)
      all[m].push_back(run_once(self, modes[m]));

  printf("sample records (d = default, nr = ADDR_NO_RANDOMIZE, "
         "un = unlimited)\n");
  printf("%-10s %-14s %-14s %-14s %-14s %s\n", "field", "d1", "d2", "d3",
         "nr", "un");
  const record* sample[5] = {&all[0][0], &all[0][1], &all[0][2], &all[1][0],
                             &all[2][0]};
  for (int f = 0; f < nfield; f++) {
    printf("%-10s", names[f]);
    for (const record* r : sample) printf(" 0x%012lx", r->v[f]);
    printf("\n");
  }
  printf("%-10s", "above_ld");
  for (int i = 0; i < 5; i++) {
    const std::string& a = sample[i]->above_ld;
    printf(i < 4 ? " %-14s" : " %s", a.substr(a.rfind('/') + 1).c_str());
  }
  printf("\n");

  // stack_hi - start_stk without randomization: the fixed part of the frame
  const u64 frame = all[1][0].v[stack_hi] - all[1][0].v[start_stk];
  for (int m = 0; m < 3; m++) {
    const std::vector<record>& rs = all[m];
    const u64 top = mmap_top[m];
    printf("\n== %s, %d runs\n", titles[m], runs[m]);

    std::vector<column> cols;
    for (int f : {exe, start_brk, libc, ld_end, stack_hi, start_stk, vvar})
      cols.push_back({names[f], [f](rec r) { return r.v[f]; }});
    cols.push_back({"exe_rnd", [](rec r) { return r.v[exe] - dyn_base; }});
    cols.push_back({"mmap_rnd", [top](rec r) { return top - r.v[ld_end]; }});
    cols.push_back(
        {"stk_shift", [](rec r) { return stack_top - r.v[stack_hi]; }});
    cols.push_back({"brk_rnd", [](rec r) {
                      return r.v[start_brk] - page_up(r.v[bss_end]); }});
    if (m == norand)
      cols.push_back(
          {"ld-vdso", [](rec r) { return r.v[ld_base] - r.v[vdso_end]; }});
    else
      cols.push_back(
          {"vvar-stk", [](rec r) { return r.v[vvar] - r.v[stack_hi]; }});
    cols.push_back(
        {"hi-sstk", [](rec r) { return r.v[stack_hi] - r.v[start_stk]; }});
    cols.push_back({"sstk&fff", [](rec r) { return r.v[start_stk] & 0xfff; }});
    cols.push_back({"bss-exe", [](rec r) { return r.v[bss_end] - r.v[exe]; }});
    cols.push_back({"ld-libc", [](rec r) { return r.v[ld_base] - r.v[libc]; }});
    cols.push_back(
        {"ld_size", [](rec r) { return r.v[ld_end] - r.v[ld_base]; }});
    cols.push_back(
        {"stk_size", [](rec r) { return r.v[stack_hi] - r.v[stack_lo]; }});
    cols.push_back(
        {"sstk-loc", [](rec r) { return r.v[start_stk] - r.v[local]; }});
    cols.push_back(
        {"rand-sstk", [](rec r) { return r.v[at_random] - r.v[start_stk]; }});
    cols.push_back({"vdso-vvar", [](rec r) { return r.v[vdso] - r.v[vvar]; }});
    stats(rs, cols);

    std::vector<check> cs;
    cs.push_back({"vdso == AT_SYSINFO_EHDR",
                  [](rec r) { return r.v[vdso] == r.v[sysinfo]; }});
    cs.push_back({"start_stk % 16 == 0",
                  [](rec r) { return r.v[start_stk] % 16 == 0; }});
    if (m == norand) {
      cs.push_back({"exe == 0x555555554000",
                    [](rec r) { return r.v[exe] == dyn_base; }});
      cs.push_back({"ld_end == 0x7ffff7fff000",
                    [](rec r) { return r.v[ld_end] == 0x7ffff7fff000; }});
      cs.push_back({"stack_hi == 0x7ffffffff000",
                    [](rec r) { return r.v[stack_hi] == stack_top; }});
      cs.push_back({"start_brk == page_up(bss_end)", [](rec r) {
                      return r.v[start_brk] == page_up(r.v[bss_end]); }});
      cs.push_back({"vdso_end == ld_base",
                    [](rec r) { return r.v[vdso_end] == r.v[ld_base]; }});
      cs.push_back({"above ld.so is [stack]",
                    [](rec r) { return r.above_ld == "[stack]"; }});
      checks(rs, cs);
      continue;
    }
    cs.push_back({"exe_rnd % 4096 == 0, < 2^44", [](rec r) {
                    u64 d = r.v[exe] - dyn_base;
                    return r.v[exe] >= dyn_base && d % page == 0 &&
                           d < rnd_limit; }});
    cs.push_back({"mmap_rnd % 4096 == 0, < 2^44", [top](rec r) {
                    u64 d = top - r.v[ld_end];
                    return r.v[ld_end] <= top && d % page == 0 &&
                           d < rnd_limit; }});
    cs.push_back({"libc < ld_base",
                  [](rec r) { return r.v[libc] < r.v[ld_base]; }});
    if (m == def) {
      cs.push_back({"above ld.so is [stack]",
                    [](rec r) { return r.above_ld == "[stack]"; }});
    } else {
      cs.push_back({"ld_end <= exe",
                    [](rec r) { return r.v[ld_end] <= r.v[exe]; }});
      cs.push_back({"above ld.so is the executable",
                    [&self](rec r) { return r.above_ld == self; }});
    }
    cs.push_back({"stk_shift % 4096 == 0, <= 0x3fffff000 + 8 KiB", [](rec r) {
                    u64 d = stack_top - r.v[stack_hi];
                    return d % page == 0 && d <= 0x3fffff000 + 0x2000; }});
    cs.push_back({"stk_shift > 0x3fffff000", [](rec r) {
                    return stack_top - r.v[stack_hi] > 0x3fffff000; }});
    cs.push_back({"hi-sstk - " + std::to_string(frame) +
                      " in [0, 8192], % 16 == 0",
                  [frame](rec r) {
                    u64 d = r.v[stack_hi] - r.v[start_stk] - frame;
                    return d <= 8192 && d % 16 == 0; }});
    cs.push_back({"brk_rnd % 4096 == 0, < 32 MiB", [](rec r) {
                    u64 base = page_up(r.v[bss_end]);
                    u64 d = r.v[start_brk] - base;
                    return r.v[start_brk] >= base && d % page == 0 &&
                           d < 0x2000000; }});
    cs.push_back({"0 <= vvar - stack_hi < 2 MiB", [](rec r) {
                    return r.v[vvar] >= r.v[stack_hi] &&
                           r.v[vvar] - r.v[stack_hi] < 0x200000; }});
    cs.push_back({"vdso_end <= 2 MiB boundary above stack_hi + 24 KiB",
                  [](rec r) {
                    u64 pmd = 0x200000;
                    u64 lim = (r.v[stack_hi] + 0x6000 + pmd - 1) & ~(pmd - 1);
                    return r.v[vdso_end] <= lim; }});
    checks(rs, cs);
    double n = runs[m];
    printf("expected distinct of %d draws from k equally likely values:\n",
           runs[m]);
    printf("  brk_rnd k=8192: %s  hi-sstk k=512: %s  sstk&fff k=256: %s\n",
           expected_distinct(n, 8192).c_str(),
           expected_distinct(n, 512).c_str(),
           expected_distinct(n, 256).c_str());
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra aslr.cpp -o /tmp/aslr
cd /tmp && env -i PATH=/usr/bin:/bin /tmp/aslr
# -> sample records (d = default, nr = ADDR_NO_RANDOMIZE, un = unlimited)
# -> field      d1             d2             d3             nr             un
# -> exe        0x57b1c7ddc000 0x5f5db0cb8000 0x5a5bb6430000 0x555555554000 0x5dd3069ef000
# -> bss_end    0x57b1c7dea0b0 0x5f5db0cc60b0 0x5a5bb643e0b0 0x5555555620b0 0x5dd3069fd0b0
# -> start_brk  0x57b1c9b34000 0x5f5db19eb000 0x5a5bb7f6e000 0x555555563000 0x5dd306a2f000
# -> libc       0x78a7567d8000 0x7a48198e2000 0x7ad99654e000 0x7ffff7a4c000 0x08cda9575000
# -> ld_base    0x78a756d49000 0x7a4819e53000 0x7ad996abf000 0x7ffff7fc3000 0x08cda9ae6000
# -> ld_end     0x78a756d85000 0x7a4819e8f000 0x7ad996afb000 0x7ffff7fff000 0x08cda9b22000
# -> stack_lo   0x7ffc4ae66000 0x7fff05e45000 0x7ffd76cb2000 0x7ffffffde000 0x7fffaae0c000
# -> stack_hi   0x7ffc4ae87000 0x7fff05e66000 0x7ffd76cd3000 0x7ffffffff000 0x7fffaae2d000
# -> start_stk  0x7ffc4ae86da0 0x7fff05e64710 0x7ffd76cd2470 0x7fffffffee00 0x7fffaae2bff0
# -> at_random  0x7ffc4ae86f49 0x7fff05e648b9 0x7ffd76cd2619 0x7fffffffefa9 0x7fffaae2c199
# -> local      0x7ffc4ae86954 0x7fff05e642c4 0x7ffd76cd2024 0x7fffffffe9b4 0x7fffaae2bba4
# -> vvar       0x7ffc4af74000 0x7fff05fc8000 0x7ffd76da7000 0x7ffff7fbd000 0x7fffaae3d000
# -> vdso       0x7ffc4af78000 0x7fff05fcc000 0x7ffd76dab000 0x7ffff7fc1000 0x7fffaae41000
# -> vdso_end   0x7ffc4af7a000 0x7fff05fce000 0x7ffd76dad000 0x7ffff7fc3000 0x7fffaae43000
# -> sysinfo    0x7ffc4af78000 0x7fff05fcc000 0x7ffd76dab000 0x7ffff7fc1000 0x7fffaae41000
# -> above_ld   [stack]        [stack]        [stack]        [stack]        aslr
# ->
# -> == default (RLIMIT_STACK 8 MiB), 1000 runs
# -> field       runs  dist  min             max             bits
# -> exe         1000  1000  0x5555f2c1a000  0x654d5f999000  12..45
# -> start_brk   1000  1000  0x5555f432e000  0x654d60396000  12..45
# -> libc        1000  1000  0x7001e0f5f000  0x7ff8f1354000  12..43
# -> ld_end      1000  1000  0x7001e150c000  0x7ff8f1901000  12..43
# -> stack_hi    1000  1000  0x7ffc0209b000  0x7fffff6de000  12..33
# -> start_stk   1000  1000  0x7ffc02099a00  0x7fffff6dd0f0  4..33
# -> vvar        1000  1000  0x7ffc020dc000  0x7fffff7ef000  12..33
# -> exe_rnd     1000  1000  0x00009d6c6000  0x0ff80a445000  12..43
# -> mmap_rnd    1000  1000  0x00030ddff000  0x0ffa1e1f4000  12..43
# -> stk_shift   1000  1000  0x000000921000  0x0003fdf64000  12..33
# -> brk_rnd     1000   952  0x00000000b000  0x000001ffa000  12..24
# -> vvar-stk    1000   318  0x000000000000  0x0000001fc000  12..20
# -> hi-sstk     1000   435  0x000000000200  0x000000002200  4..13
# -> sstk&fff    1000   251  0x000000000000  0x000000000ff0  4..11
# -> same in all 1000 runs:
# ->   bss-exe   0xe0b0          ld-libc   0x571000        ld_size   0x3c000
# ->   stk_size  0x21000         sstk-loc  0x44c           rand-sstk 0x1a9
# ->   vdso-vvar 0x4000
# -> 1000/1000 runs: vdso == AT_SYSINFO_EHDR
# -> 1000/1000 runs: start_stk % 16 == 0
# -> 1000/1000 runs: exe_rnd % 4096 == 0, < 2^44
# -> 1000/1000 runs: mmap_rnd % 4096 == 0, < 2^44
# -> 1000/1000 runs: libc < ld_base
# -> 1000/1000 runs: above ld.so is [stack]
# -> 1000/1000 runs: stk_shift % 4096 == 0, <= 0x3fffff000 + 8 KiB
# ->    0/1000 runs: stk_shift > 0x3fffff000
# -> 1000/1000 runs: hi-sstk - 512 in [0, 8192], % 16 == 0
# -> 1000/1000 runs: brk_rnd % 4096 == 0, < 32 MiB
# -> 1000/1000 runs: 0 <= vvar - stack_hi < 2 MiB
# -> 1000/1000 runs: vdso_end <= 2 MiB boundary above stack_hi + 24 KiB
# -> expected distinct of 1000 draws from k equally likely values:
# ->   brk_rnd k=8192: 941.4+-7.1  hi-sstk k=512: 439.5+-6.5  sstk&fff k=256: 250.9+-2.1
# ->
# -> == ADDR_NO_RANDOMIZE, 20 runs
# -> field       runs  dist  min             max             bits
# -> same in all 20 runs:
# ->   exe       0x555555554000  start_brk 0x555555563000  libc      0x7ffff7a4c000
# ->   ld_end    0x7ffff7fff000  stack_hi  0x7ffffffff000  start_stk 0x7fffffffee00
# ->   vvar      0x7ffff7fbd000  exe_rnd   0x0             mmap_rnd  0x0
# ->   stk_shift 0x0             brk_rnd   0x0             ld-vdso   0x0
# ->   hi-sstk   0x200           sstk&fff  0xe00           bss-exe   0xe0b0
# ->   ld-libc   0x577000        ld_size   0x3c000         stk_size  0x21000
# ->   sstk-loc  0x44c           rand-sstk 0x1a9           vdso-vvar 0x4000
# ->   20/20 runs: vdso == AT_SYSINFO_EHDR
# ->   20/20 runs: start_stk % 16 == 0
# ->   20/20 runs: exe == 0x555555554000
# ->   20/20 runs: ld_end == 0x7ffff7fff000
# ->   20/20 runs: stack_hi == 0x7ffffffff000
# ->   20/20 runs: start_brk == page_up(bss_end)
# ->   20/20 runs: vdso_end == ld_base
# ->   20/20 runs: above ld.so is [stack]
# ->
# -> == RLIMIT_STACK unlimited, 200 runs
# -> field       runs  dist  min             max             bits
# -> exe          200   200  0x5563054ad000  0x653d23a51000  12..45
# -> start_brk    200   200  0x55630659a000  0x653d24394000  12..45
# -> libc         200   200  0x0555f6bbf000  0x154f65119000  12..44
# -> ld_end       200   200  0x0555f716c000  0x154f656c6000  12..44
# -> stack_hi     200   200  0x7ffc002fe000  0x7ffffd7d3000  12..33
# -> start_stk    200   200  0x7ffc002fbe30  0x7ffffd7d16e0  4..33
# -> vvar         200   200  0x7ffc00382000  0x7ffffd7da000  12..33
# -> exe_rnd      200   200  0x000daff59000  0x0fe7ce4fd000  12..43
# -> mmap_rnd     200   200  0x0005efe90000  0x0fff5e3ea000  12..43
# -> stk_shift    200   200  0x00000282c000  0x0003ffd01000  12..33
# -> brk_rnd      200   198  0x00000001a000  0x000001ff9000  12..24
# -> vvar-stk     200   138  0x000000000000  0x0000001ce000  12..20
# -> hi-sstk      200   173  0x000000000200  0x0000000021d0  4..13
# -> sstk&fff     200   145  0x000000000010  0x000000000ff0  4..11
# -> same in all 200 runs:
# ->   bss-exe   0xe0b0          ld-libc   0x571000        ld_size   0x3c000
# ->   stk_size  0x21000         sstk-loc  0x44c           rand-sstk 0x1a9
# ->   vdso-vvar 0x4000
# ->  200/200 runs: vdso == AT_SYSINFO_EHDR
# ->  200/200 runs: start_stk % 16 == 0
# ->  200/200 runs: exe_rnd % 4096 == 0, < 2^44
# ->  200/200 runs: mmap_rnd % 4096 == 0, < 2^44
# ->  200/200 runs: libc < ld_base
# ->  200/200 runs: ld_end <= exe
# ->  200/200 runs: above ld.so is the executable
# ->  200/200 runs: stk_shift % 4096 == 0, <= 0x3fffff000 + 8 KiB
# ->    0/200 runs: stk_shift > 0x3fffff000
# ->  200/200 runs: hi-sstk - 512 in [0, 8192], % 16 == 0
# ->  200/200 runs: brk_rnd % 4096 == 0, < 32 MiB
# ->  200/200 runs: 0 <= vvar - stack_hi < 2 MiB
# ->  200/200 runs: vdso_end <= 2 MiB boundary above stack_hi + 24 KiB
# -> expected distinct of 200 draws from k equally likely values:
# ->   brk_rnd k=8192: 197.6+-1.5  hi-sstk k=512: 165.7+-4.5  sstk&fff k=256: 139.0+-4.7
```

</details>

Trong output, `exe_rnd` là địa chỉ file thực thi trừ `0x555555554000`, `mmap_rnd` là `0x7ffbff700000` trừ cuối `ld.so`, `stk_shift` là `0x7ffffffff000` trừ cuối `[stack]`, và `brk_rnd` là `start_brk` trừ cuối BSS làm tròn lên. Cột `bits` là dải từ bit thấp nhất tới bit cao nhất từng khác nhau giữa các lần chạy. Kết quả với cấu hình mặc định:

- **File thực thi**: 1000 giá trị khác nhau, `exe_rnd` luôn chia hết cho 4096 và nhỏ hơn $2^{44}$, đổi ở bit 12-43. Địa chỉ thì đổi ở bit 12-45, vì cộng với `0x555555554000` có thể nhớ sang bit 44 và 45.
- **Vùng mmap**: cuối `ld.so` khớp công thức `mmap_base` ở cả 1000 lần, và ngay trên `ld.so` luôn là `[stack]`. Vậy `ld.so` đúng là mapping đầu tiên của vùng mmap. libc luôn nằm dưới `ld.so`: vùng mmap được lấp từ trên xuống.
- **Stack**: `stk_shift` đổi ở bit 12-33, tối đa `0x3fdf64000`, khoảng 16 GiB. Giới hạn trên là `0x3fffff000` cộng 8 KiB, vì bước căn 16 byte rồi làm tròn page hạ đầu trên thêm 0, 1 hoặc 2 page.
- **Đỉnh stack lúc vào chương trình** luôn chia hết cho 16. `hi-sstk` là khoảng từ cuối `[stack]` tới đỉnh stack đó: 512 byte cố định với môi trường của lab, cộng phần ngẫu nhiên 0 tới 8192 byte. 1000 lần chạy cho 435 giá trị khác nhau, trong khi 1000 lần rút ngẫu nhiên từ 512 giá trị cho trung bình 439.5. Chương trình tự tính con số kỳ vọng này.
- **Heap**: `brk_rnd` luôn nhỏ hơn 32 MiB và đổi ở bit 12-24. 952 giá trị khác nhau, gần với kỳ vọng 941.4 ± 7.1 của 1000 lần rút từ 8192 giá trị.
- **vDSO**: `[vvar]` cách cuối `[stack]` từ 0 tới `0x1fc000` byte, luôn dưới 2 MiB.
- **Những hiệu số không đổi**: `_end` của chương trình là `0xe0b0`, `ld.so` dài `0x3c000`, libc luôn cách `ld.so` `0x571000`, và `[stack]` lúc đầu dài `0x21000`. Thứ tự map trong vùng mmap giống nhau ở mọi lần chạy, chỉ điểm bắt đầu là ngẫu nhiên.

Với `ADDR_NO_RANDOMIZE`, mọi địa chỉ cố định ở cả 20 lần chạy. File thực thi ở `0x555555554000`. Cuối `ld.so` ở `0x7ffff7fff000`, vì khi tắt ASLR, gap chỉ còn 8 MiB `RLIMIT_STACK` cộng 1 MiB stack guard gap, tức 9 MiB, và bị nâng lên mức tối thiểu 128 MiB. `[stack]` kết thúc đúng ở `0x7ffffffff000`, và `start_brk` bằng cuối BSS làm tròn lên. Riêng vDSO chuyển xuống ngay dưới `ld.so`. Gợi ý của `vdso_addr()` lúc này là `0x7ffffffff000`, và vùng 24 KiB đặt ở đó sẽ vượt `TASK_SIZE`, nên kernel bỏ gợi ý và tìm chỗ từ trên xuống trong vùng mmap ([mmap.c dòng 209-215](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c#L209-L215)).

Với `RLIMIT_STACK` không giới hạn, gap lấy mức tối đa 5/6 `TASK_SIZE`, nên `mmap_base` hạ xuống `0x155555556000` trừ rnd. Cả 200 lần, toàn bộ vùng mmap nằm dưới file thực thi. Vùng mmap vẫn được lấp từ trên xuống, vì trên x86 kernel 6.8 chỉ chuyển sang kiểu cũ từ dưới lên khi có personality `ADDR_COMPAT_LAYOUT` hoặc sysctl `legacy_va_layout` ([mmap.c dòng 60-68](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c#L60-L68)).

gdb tắt ASLR theo mặc định (`set disable-randomization on`, [gdb.texinfo](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/doc/gdb.texinfo;hb=gdb-12.1-release#l2729)). Lệnh dưới đây so một bản ghi chạy dưới gdb với bản ghi của `setarch -R`:

<details>
<summary>Output</summary>

```bash
cd /tmp
e() { env -i PATH=/usr/bin:/bin "$@" 2>/dev/null | grep -v '^\[\|^Using'; }
e gdb -q -batch -ex run --args /usr/bin/env
printf '%s\n' 'set startup-with-shell off' 'unset environment LINES' \
  'unset environment COLUMNS' run > exact.gdb
{ echo field run1 run2 setarch-R gdb gdb-exact
  paste -d' ' <(e /tmp/aslr child) <(e /tmp/aslr child | cut -c12-) \
    <(e setarch -R /tmp/aslr child | cut -c12-) \
    <(e gdb -q -batch -ex run --args /tmp/aslr child | cut -c12-) \
    <(e gdb -q -batch -x exact.gdb --args /tmp/aslr child | cut -c12-)
} | column -t
cmp <(e setarch -R /tmp/aslr child) \
  <(e gdb -q -batch -x exact.gdb --args /tmp/aslr child) && echo identical
# -> COLUMNS=80
# -> PATH=/usr/bin:/bin
# -> PWD=/tmp
# -> LINES=24
# -> field      run1            run2            setarch-R       gdb             gdb-exact
# -> exe        0x562e9b0cc000  0x650e88a64000  0x555555554000  0x555555554000  0x555555554000
# -> bss_end    0x562e9b0da0b0  0x650e88a720b0  0x5555555620b0  0x5555555620b0  0x5555555620b0
# -> start_brk  0x562e9c93b000  0x650e895e4000  0x555555563000  0x555555563000  0x555555563000
# -> libc       0x7e5344356000  0x744e16ae0000  0x7ffff7a4c000  0x7ffff7a4c000  0x7ffff7a4c000
# -> ld_base    0x7e53448c7000  0x744e17051000  0x7ffff7fc3000  0x7ffff7fc3000  0x7ffff7fc3000
# -> ld_end     0x7e5344903000  0x744e1708d000  0x7ffff7fff000  0x7ffff7fff000  0x7ffff7fff000
# -> stack_lo   0x7ffed08f3000  0x7ffdac869000  0x7ffffffde000  0x7ffffffde000  0x7ffffffde000
# -> stack_hi   0x7ffed0914000  0x7ffdac88a000  0x7ffffffff000  0x7ffffffff000  0x7ffffffff000
# -> start_stk  0x7ffed0912c20  0x7ffdac888770  0x7fffffffee00  0x7fffffffedd0  0x7fffffffee00
# -> at_random  0x7ffed0912dc9  0x7ffdac888919  0x7fffffffefa9  0x7fffffffef89  0x7fffffffefa9
# -> local      0x7ffed09127d4  0x7ffdac888324  0x7fffffffe9b4  0x7fffffffe984  0x7fffffffe9b4
# -> vvar       0x7ffed09b4000  0x7ffdac9d9000  0x7ffff7fbd000  0x7ffff7fbd000  0x7ffff7fbd000
# -> vdso       0x7ffed09b8000  0x7ffdac9dd000  0x7ffff7fc1000  0x7ffff7fc1000  0x7ffff7fc1000
# -> vdso_end   0x7ffed09ba000  0x7ffdac9df000  0x7ffff7fc3000  0x7ffff7fc3000  0x7ffff7fc3000
# -> sysinfo    0x7ffed09b8000  0x7ffdac9dd000  0x7ffff7fc1000  0x7ffff7fc1000  0x7ffff7fc1000
# -> above_ld   [stack]         [stack]         [stack]         [stack]         [stack]
# -> identical
```

</details>

Mọi địa chỉ ở mức page dưới gdb trùng với `setarch -R`. Ba địa chỉ trên stack lệch 32 tới 48 byte, vì gdb thêm `LINES` và `COLUMNS` vào biến môi trường, còn shell mà gdb dùng để chạy chương trình thêm `PWD`. Chuỗi môi trường dài hơn thì đỉnh stack thấp hơn (mục 6.1). Tắt `startup-with-shell` và bỏ hai biến kia thì hai bản ghi giống hệt nhau. Vì vậy dưới gdb, với `ulimit -s` 8192, file thực thi PIE nằm ở `0x555555554000` và `ld.so` kết thúc ở `0x7ffff7fff000` ở mọi lần chạy, còn địa chỉ trong log của chương trình chạy thật đổi mỗi lần.

### 4.2. Đọc địa chỉ trong crash log

Địa chỉ tuyệt đối trong crash log chỉ có nghĩa với đúng lần chạy đó. Thứ không đổi giữa các lần chạy là địa chỉ ELF, địa chỉ mà `nm`, `addr2line` và gdb dùng. Địa chỉ ELF bằng địa chỉ lúc chạy trừ load bias của module chứa nó (mục 3). Load bias đọc được từ maps: điểm đầu của dòng có offset 0 của file, trừ `p_vaddr` của `PT_LOAD` đầu tiên ([binfmt_elf.c dòng 1095-1104](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1095-L1104)). Với file PIE và thư viện `.so`, `p_vaddr` này bằng 0, nên load bias chính là điểm đầu dòng offset 0. Với file `ET_EXEC`, load bias bằng 0.

Cách đổi một địa chỉ thành dòng code:

1. Tìm dòng maps chứa địa chỉ, ở maps của chính lần chạy đó, để biết địa chỉ thuộc file nào.
2. Tính load bias: điểm đầu của dòng có offset 0 của file đó, trừ `p_vaddr` của `PT_LOAD` đầu tiên (`readelf -lW`).
3. Tính địa chỉ ELF bằng địa chỉ trừ load bias.
4. Đưa địa chỉ ELF vào `addr2line` với đúng file đó, bản chưa strip hoặc file debug của cùng build.
5. Đối chiếu build-id của file với build-id ghi trong crash log.

Đừng tính bằng điểm đầu dòng chứa địa chỉ trừ cột offset của dòng đó. Phép tính này cho vị trí trong file, chỉ trùng địa chỉ ELF khi `p_vaddr` bằng `p_offset`. Với segment đọc ghi, hai giá trị lệch nhau `0x1000` (mục 3).

Chương trình dưới đây cố ý ghi qua một con trỏ null. Handler SIGSEGV của nó làm việc của một crash reporter tối thiểu: in `si_addr`, thanh ghi RIP, dòng maps chứa RIP, điểm đầu dòng offset 0 của file với nhãn `base`, RIP trừ giá trị đó, và build-id. Trước khi crash, nó tính thử cả hai cách cho địa chỉ của một biến trong `.data`. Phần cuối của Output build lại chương trình bằng `-no-pie`:

<details>
<summary>Code</summary>

```cpp
// A minimal crash reporter. parse_record writes through a null pointer;
// the SIGSEGV handler prints si_addr, RIP, the maps line holding RIP, the
// load base, RIP - base and the build-id. Before the crash it shows that a
// .data address gives its ELF address only as addr - base.
// Build and run:
//   g++ -std=c++17 -O0 -g -Wall -Wextra crash.cpp -o /tmp/crash && /tmp/crash | tee /tmp/crash.log
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct record { long id; long len; };
struct request { int id; record* rec; };

int counter = 42;

static char maps_buf[1 << 16];
static char build_id[41];

struct map_line { uintptr_t start, end, off; char perms[5]; const char* path; };

static void out(const char* s) { ssize_t r = write(1, s, strlen(s)); (void)r; }

static void parse_line(const char* p, map_line& m) {
    char* e;
    m.start = strtoul(p, &e, 16);
    m.end = strtoul(e + 1, &e, 16);
    memcpy(m.perms, e + 1, 4);
    m.perms[4] = 0;
    m.off = strtoul(e + 6, &e, 16);
    const char* q = strchr(e, '/');
    const char* nl = strchr(e, '\n');
    m.path = (q && q < nl) ? q : "";
}

// open/read only: no malloc or stdio locks inside the handler
static void load_maps() {
    int fd = open("/proc/self/maps", O_RDONLY);
    size_t n = 0;
    ssize_t r;
    while ((r = read(fd, maps_buf + n, sizeof(maps_buf) - 1 - n)) > 0) n += r;
    close(fd);
    maps_buf[n] = 0;
}

static bool same_path(const char* a, const char* b) {
    while (*a && *a != '\n' && *a == *b) { a++; b++; }
    return (*a == '\n' || *a == 0) && (*b == '\n' || *b == 0);
}

// find the line holding addr and the base of its file (line with offset 0)
static bool find(uintptr_t addr, map_line& hit, uintptr_t& base) {
    load_maps();
    bool found = false;
    for (const char* p = maps_buf; *p; p = strchr(p, '\n') + 1) {
        map_line m;
        parse_line(p, m);
        if (addr >= m.start && addr < m.end) { hit = m; found = true; }
    }
    if (!found) return false;
    for (const char* p = maps_buf; *p; p = strchr(p, '\n') + 1) {
        map_line m;
        parse_line(p, m);
        if (m.off == 0 && same_path(m.path, hit.path)) { base = m.start; break; }
    }
    return true;
}

static void say(const char* label, uintptr_t v) {
    char b[64];
    snprintf(b, sizeof b, "%-20s 0x%lx\n", label, v);
    out(b);
}

// print the maps line holding addr and the two candidate offsets
static void locate(uintptr_t addr) {
    map_line m;
    uintptr_t base = 0;
    if (!find(addr, m, base)) return;
    char b[256];
    int n = 0;
    while (m.path[n] && m.path[n] != '\n') n++;
    snprintf(b, sizeof b, "%-20s %lx-%lx %s %08lx %.*s\n", "maps line",
             m.start, m.end, m.perms, m.off, n, m.path);
    out(b);
    say("base", base);
    say("addr - (start - off)", addr - (m.start - m.off));
    say("addr - base", addr - base);
}

static void on_segv(int, siginfo_t* si, void* ctx) {
    auto* uc = static_cast<ucontext_t*>(ctx);
    uintptr_t rip = uc->uc_mcontext.gregs[REG_RIP];
    out("[SIGSEGV]\n");
    say("si_addr", reinterpret_cast<uintptr_t>(si->si_addr));
    say("rip", rip);
    locate(rip);
    char b[80];
    snprintf(b, sizeof b, "%-20s %s\n", "build-id", build_id);
    out(b);
    _exit(1);
}

// dl_iterate_phdr is not async-signal-safe: read the build-id at startup
static int read_build_id(dl_phdr_info* info, size_t, void*) {
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr)& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        auto* p = reinterpret_cast<const char*>(info->dlpi_addr + ph.p_vaddr);
        const char* end = p + ph.p_memsz;
        while (p < end) {
            auto* nh = reinterpret_cast<const ElfW(Nhdr)*>(p);
            const char* name = p + sizeof(*nh);
            auto* desc = reinterpret_cast<const unsigned char*>(
                name + ((nh->n_namesz + 3) & ~3u));
            if (nh->n_type == NT_GNU_BUILD_ID && strcmp(name, "GNU") == 0) {
                for (unsigned j = 0; j < nh->n_descsz && j < 20; j++)
                    snprintf(build_id + 2 * j, 3, "%02x", desc[j]);
                return 1;
            }
            p = reinterpret_cast<const char*>(desc) + ((nh->n_descsz + 3) & ~3u);
        }
    }
    return 1;  // the first object is the main program
}

static void show_data_address() {
    out("[counter in .data]\n");
    say("&counter", reinterpret_cast<uintptr_t>(&counter));
    locate(reinterpret_cast<uintptr_t>(&counter));
}

record* find_record(int id) {
    static record table[] = {{1, 10}, {2, 20}};
    for (auto& r : table)
        if (r.id == id) return &r;
    return nullptr;
}

void parse_record(request* req) {
    req->rec->len = 0;
}

void handle_request(int id) {
    request req{id, find_record(id)};
    parse_record(&req);
}

int main(int argc, char**) {
    dl_iterate_phdr(read_build_id, nullptr);
    struct sigaction sa {};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    show_data_address();
    handle_request(argc + 6);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O0 -g -Wall -Wextra crash.cpp -o /tmp/crash && /tmp/crash | tee /tmp/crash.log
# -> [counter in .data]
# -> &counter             0x6026b3a36020
# -> maps line            6026b3a36000-6026b3a37000 rw-p 00003000 /tmp/crash
# -> base                 0x6026b3a32000
# -> addr - (start - off) 0x3020
# -> addr - base          0x4020
# -> [SIGSEGV]
# -> si_addr              0x8
# -> rip                  0x6026b3a33bad
# -> maps line            6026b3a33000-6026b3a34000 r-xp 00001000 /tmp/crash
# -> base                 0x6026b3a32000
# -> addr - (start - off) 0x1bad
# -> addr - base          0x1bad
# -> build-id             357fd4b286a53f2796eb80d5faa2b747bf1e8a29
for i in 2 3; do /tmp/crash | sed -n '/^\[SIGSEGV\]/,$p' | grep -E '^(rip|base|addr - base|build-id)'; done
# -> rip                  0x5fe030707bad
# -> base                 0x5fe030706000
# -> addr - base          0x1bad
# -> build-id             357fd4b286a53f2796eb80d5faa2b747bf1e8a29
# -> rip                  0x5cd932eacbad
# -> base                 0x5cd932eab000
# -> addr - base          0x1bad
# -> build-id             357fd4b286a53f2796eb80d5faa2b747bf1e8a29
off=$(awk '/^addr - base/{v=$4} END{print v}' /tmp/crash.log); echo "offset $off"
# -> offset 0x1bad
addr2line -C -f -s -e /tmp/crash $off
# -> parse_record(request*)
# -> crash.cpp:146
addr2line -C -f -s -e /tmp/crash $(awk '/^rip/{print $2}' /tmp/crash.log)
# -> ??
# -> ??:0
nm -C /tmp/crash | grep -E ' (counter|parse_record|handle_request)'
# -> 0000000000001b99 T parse_record(request*)
# -> 0000000000001bb8 T handle_request(int)
# -> 0000000000004020 D counter
readelf -n /tmp/crash | grep 'Build ID'
# ->     Build ID: 357fd4b286a53f2796eb80d5faa2b747bf1e8a29
readelf -lW /tmp/crash | grep -E '^ +(Type|LOAD)'
# ->   Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x000900 0x000900 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x000cd1 0x000cd1 R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x0003ac 0x0003ac R   0x1000
# ->   LOAD           0x002d58 0x0000000000003d58 0x0000000000003d58 0x000308 0x010358 RW  0x1000
readelf -SW /tmp/crash | grep -E ' \.data '
# ->   [25] .data             PROGBITS        0000000000004000 003000 000060 00  WA  0   0 32
objcopy --only-keep-debug /tmp/crash /tmp/crash.debug
strip --strip-debug --strip-unneeded -o /tmp/crash_release /tmp/crash
stat -c '%s %n' /tmp/crash /tmp/crash_release /tmp/crash.debug
# -> 37688 /tmp/crash
# -> 14552 /tmp/crash_release
# -> 26240 /tmp/crash.debug
addr2line -C -f -s -e /tmp/crash_release $off
# -> ??
# -> ??:0
addr2line -C -f -s -e /tmp/crash.debug $off
# -> parse_record(request*)
# -> crash.cpp:146
readelf -SW /tmp/crash.debug 2>/dev/null | grep -E ' \.(text|data|debug_line) '
# ->   [16] .text             NOBITS          00000000000011e0 001000 000ae1 00  AX  0   0 16
# ->   [25] .data             NOBITS          0000000000004000 000d58 000060 00  WA  0   0 32
# ->   [31] .debug_line       PROGBITS        0000000000000000 002f7a 0004fb 00      0   0  1
readelf -n /tmp/crash_release | grep 'Build ID'
# ->     Build ID: 357fd4b286a53f2796eb80d5faa2b747bf1e8a29
readelf -n /tmp/crash.debug 2>&1 | grep -E "Error|Build ID"
# -> readelf: Error: Unable to find program interpreter name
# ->     Build ID: 357fd4b286a53f2796eb80d5faa2b747bf1e8a29
g++ -std=c++17 -O0 -g -Wall -Wextra -no-pie crash.cpp -o /tmp/crash_nopie; /tmp/crash_nopie > /tmp/crash_nopie.log; sed -n '/^\[SIGSEGV\]/,$p' /tmp/crash_nopie.log | grep -E '^(rip|maps line|base|addr - base)'
# -> rip                  0x401b9a
# -> maps line            401000-402000 r-xp 00001000 /tmp/crash_nopie
# -> base                 0x400000
# -> addr - base          0x1b9a
for i in 2 3; do /tmp/crash_nopie | grep '^rip'; done
# -> rip                  0x401b9a
# -> rip                  0x401b9a
readelf -hW /tmp/crash_nopie | grep 'Type:'; readelf -lW /tmp/crash_nopie | grep -m1 -E '^ +LOAD'
# ->   Type:                              EXEC (Executable file)
# ->   LOAD           0x000000 0x0000000000400000 0x0000000000400000 0x0007d8 0x0007d8 R   0x1000
base=$(awk '/^base/{v=$2} END{print v}' /tmp/crash_nopie.log); vaddr=$(readelf -lW /tmp/crash_nopie | awk '$1=="LOAD"{print $3; exit}'); printf 'load bias 0x%x\n' $(( base - vaddr ))
# -> load bias 0x0
nm -C /tmp/crash_nopie | grep ' T parse_record'
# -> 0000000000401b86 T parse_record(request*)
addr2line -C -f -s -e /tmp/crash_nopie $(awk '/^rip/{print $2}' /tmp/crash_nopie.log)
# -> parse_record(request*)
# -> crash.cpp:146
addr2line -C -f -s -e /tmp/crash_nopie $(awk '/^addr - base/{v=$4} END{print v}' /tmp/crash_nopie.log)
# -> ??
# -> ??:0
```

</details>

Các dòng chính:

- **`si_addr 0x8`** là địa chỉ dữ liệu bị ghi: trường `len` ở offset 8 của một struct có con trỏ null. RIP là địa chỉ của chính lệnh ghi. Page fault thuộc loại fault, và với fault, RIP được lưu trỏ vào lệnh gây lỗi ([AMD64 APM tập 2, mục 8.1.3](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2)).
- **Ba lần chạy cho ba RIP và ba load bias khác nhau, nhưng cùng địa chỉ ELF `0x1bad` và cùng build-id.** File là PIE, nên `base` chính là load bias. Ba chữ số hex cuối của RIP luôn là `bad`, vì load bias chia hết cho 4096.
- **`addr2line` với địa chỉ ELF** cho `parse_record(request*)` và `crash.cpp:146`. Với RIP tuyệt đối, nó in `??`, vì địa chỉ đó không thuộc dải địa chỉ ELF của file.
- **Biến `counter` trong `.data`**: điểm đầu dòng trừ cột offset cho `0x3020`, là vị trí trong file. Địa chỉ trừ load bias cho `0x4020`, đúng với `nm`. Với địa chỉ code, hai cách cho cùng `0x1bad`.
- **Bản release bị strip** không còn thông tin dòng, nên `addr2line` in `??`. File tạo bằng `objcopy --only-keep-debug` giữ thông tin dòng, và cho lại đúng `crash.cpp:146`. Cả ba file mang cùng build-id.
- **Bản `-no-pie`** là file `ET_EXEC`. `PT_LOAD` đầu tiên có `p_vaddr` `0x400000`, và dòng offset 0 cũng bắt đầu ở `0x400000`, nên load bias là 0. RIP `0x401b9a` giống nhau ở cả ba lần chạy, vì ASLR không dời file `ET_EXEC`. `addr2line` cho đúng `crash.cpp:146` với chính RIP. Lấy RIP trừ điểm đầu dòng offset 0 như với file PIE thì ra `0x1b9a`, và `addr2line` in `??`.

Vì vậy một crash log dùng được phải ghi, cho mỗi frame, tên module, địa chỉ ELF (địa chỉ trừ load bias của module), và build-id của module. Bản build release phải giữ lại file debug của đúng build đó.

## 5. Heap

`malloc()` của glibc chia bộ nhớ thành các chunk. Mỗi chunk gồm phần dữ liệu người dùng cộng 8 byte header, làm tròn lên bội của 16 byte, tối thiểu 32 byte ([malloc.c dòng 1329-1334](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L1329-L1334)). Ví dụ `malloc(256)` dùng chunk 272 byte, `malloc(64)` dùng chunk 80 byte. glibc lấy chunk từ ba nơi trong address space:

<div align="center">

| Cấp phát | Nằm ở | glibc xin kernel bằng |
|:---|:---|:---|
| Khối của main thread | `[heap]`, ngay sau BSS | `brk()` |
| Khối từ `mmap_threshold` trở lên, khi không có chunk free đủ lớn | Một anonymous mapping riêng | `mmap()` |
| Khối của thread khác | Arena riêng của thread, giữ chỗ 64 MiB | `mmap()` rồi `mprotect()` |

</div>

Chương trình dưới đây đi qua bốn bước: `malloc(64)` đầu tiên, `malloc(1 MiB)`, `free()` rồi `malloc(1 MiB)` lần nữa, và `malloc(64)` trong một thread mới. Trước mỗi bước, nó ghi một dòng đánh dấu ra stderr, nên trace in các system call xen giữa các dòng đánh dấu. Các mục con dưới đây giải thích từng bước:

<details>
<summary>Code</summary>

```cpp
// Shows where malloc's memory lives: [heap] via brk, a private mmap for a
// large block, the dynamic mmap threshold, and a thread arena. Build and run
// (stderr carries one marker line per step for strace):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread heap_where.cpp -o /tmp/heap_where
//   strace -f -s 64 -e trace=brk,mmap,munmap,mprotect,write
//          -o /tmp/heap_where.trace /tmp/heap_where 2>/dev/null   (one line)
// Plain C calls only: /proc is read with read(2) and the report is kept in a
// static buffer until the end, so only the steps themselves call malloc.
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const unsigned long page = 4096, top_pad = 131072, min_size = 32;
const unsigned long heap_max = 64UL << 20;

unsigned long align_up(unsigned long n, unsigned long a) { return (n + a - 1) & ~(a - 1); }
// request2size(): user bytes + 8-byte size field, rounded to 16, at least 32
unsigned long chunk_of(unsigned long n) {
    unsigned long c = (n + 8 + 15) & ~15UL;
    return c < min_size ? min_size : c;
}

struct vma { unsigned long lo, hi; char perms[5]; char name[48]; };

static char maps_buf[1 << 16];

// Read /proc/self/maps with read(2): fopen would call malloc.
void load_maps() {
    int fd = open("/proc/self/maps", O_RDONLY);
    long n = 0, r;
    while ((r = read(fd, maps_buf + n, sizeof(maps_buf) - 1 - n)) > 0) n += r;
    maps_buf[n] = 0;
    close(fd);
}

// Walk maps; return the VMA that contains addr (or is named name), and the next one.
bool find_vma(unsigned long addr, const char *name, vma *v, vma *next) {
    bool found = false;
    for (char *line = maps_buf; *line;) {
        char *end = strchr(line, '\n');
        vma cur{};
        char *p;
        cur.lo = strtoul(line, &p, 16);
        cur.hi = strtoul(p + 1, &p, 16);
        memcpy(cur.perms, p + 1, 4);
        p += 5;
        for (int field = 0; field < 3; field++) {  // offset, dev, inode
            while (*p == ' ') p++;
            while (*p != ' ' && p < end) p++;
        }
        while (*p == ' ') p++;
        int len = (int)(end - p);
        if (len == 0) strcpy(cur.name, "anon");
        else snprintf(cur.name, sizeof(cur.name), "%.*s", len, p);
        if (found) { *next = cur; return true; }
        if (name ? strcmp(cur.name, name) == 0 : (addr >= cur.lo && addr < cur.hi)) {
            *v = cur;
            found = true;
        }
        line = end + 1;
    }
    return found;
}

unsigned long start_brk() {
    char buf[1024];
    int fd = open("/proc/self/stat", O_RDONLY);
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n] = 0;
    char *p = strrchr(buf, ')') + 2;  // field 3 starts here
    for (int field = 3; field < 47; field++) p = strchr(p, ' ') + 1;
    return strtoul(p, nullptr, 10);
}

// Marker on stderr: a plain write(2) that shows up in the strace output.
void mark(const char *s) {
    if (write(2, s, strlen(s)) < 0) _exit(1);
}

static char out[8192];
static int out_len;
#define say(...) (out_len += snprintf(out + out_len, sizeof(out) - out_len, __VA_ARGS__))

void say_vma(const char *label, const vma &v) {
    say("  %-14s %lx-%lx %s %6lu KiB %s\n", label, v.lo, v.hi, v.perms,
        (v.hi - v.lo) / 1024, v.name);
}

static vma t_vma, t_next;
static char *t_ptr;

void *worker(void *) {
    mark("== step 4: thread malloc(64)\n");
    t_ptr = (char *)malloc(64);
    load_maps();
    find_vma((unsigned long)t_ptr, nullptr, &t_vma, &t_next);
    return nullptr;
}

int main() {
    vma v{}, nx{}, heap{};
    mark("== step 0: start\n");
    unsigned long sb = start_brk();
    char *brk0 = (char *)sbrk(0);
    load_maps();
    bool have_heap = find_vma(0, "[heap]", &heap, &nx);
    say("step 0: start\n  start_brk      %lx\n  sbrk(0)        %lx\n  [heap]         %s\n",
        sb, (unsigned long)brk0, have_heap ? "present" : "absent");

    mark("== step 1: p1 = malloc(64)\n");
    char *p1 = (char *)malloc(64);
    load_maps();
    find_vma(0, "[heap]", &heap, &nx);
    unsigned long tcache = chunk_of(64 * 2 + 64 * 8);  // tcache_perthread_struct
    say("step 1: p1 = malloc(64)\n  p1             %lx\n", (unsigned long)p1);
    say_vma("[heap]", heap);
    say("  p1 - heap      %lu B = tcache chunk %lu + header 16\n",
        (unsigned long)p1 - heap.lo, tcache);
    say("  expected       %lu KiB = align_up(%lu + %lu + %lu, %lu)\n",
        align_up(tcache + top_pad + min_size, page) / 1024, tcache, top_pad, min_size, page);

    mark("== step 2: p2 = malloc(1 MiB)\n");
    unsigned long big = 1UL << 20;
    char *p2 = (char *)malloc(big);
    load_maps();
    find_vma((unsigned long)p2, nullptr, &v, &nx);
    say("step 2: p2 = malloc(1 MiB)\n  p2             %lx\n", (unsigned long)p2);
    say_vma("contains p2", v);
    say("  p2 - start     %lu B\n", (unsigned long)p2 - v.lo);
    unsigned long map_size = align_up(chunk_of(big) + 8, page);
    say("  expected mmap  %lu KiB = align_up(%lu + 8, %lu)\n",
        map_size / 1024, chunk_of(big), page);
    say("  rest of VMA    %lu KiB, holds pthread_self() %lx\n",
        (v.hi - v.lo - map_size) / 1024, (unsigned long)pthread_self());

    mark("== step 3: free(p2); p3 = malloc(1 MiB)\n");
    free(p2);
    unsigned long old_top = heap.hi - ((unsigned long)p1 - 16 + chunk_of(64));
    unsigned long old_heap = heap.hi - heap.lo;
    char *p3 = (char *)malloc(big);
    load_maps();
    find_vma(0, "[heap]", &heap, &nx);
    say("step 3: free(p2); p3 = malloc(1 MiB)\n  p3             %lx\n", (unsigned long)p3);
    say_vma("[heap]", heap);
    say("  p3 - heap      %lu B\n", (unsigned long)p3 - heap.lo);
    say("  heap growth    %lu KiB measured\n", (heap.hi - heap.lo - old_heap) / 1024);
    say("  expected       %lu KiB = align_up(%lu + %lu + %lu - old top %lu, %lu)\n",
        align_up(chunk_of(big) + top_pad + min_size - old_top, page) / 1024,
        chunk_of(big), top_pad, min_size, old_top, page);

    pthread_t t;
    mark("== pthread_create\n");
    pthread_create(&t, nullptr, worker, nullptr);
    pthread_join(t, nullptr);
    mark("== end\n");
    say("step 4: thread malloc(64)\n  p4             %lx\n", (unsigned long)t_ptr);
    say_vma("contains p4", t_vma);
    say_vma("next", t_next);
    say("  start %% 64MiB  %lu\n", t_vma.lo % heap_max);
    say("  rw + none      %lu KiB\n", (t_next.hi - t_vma.lo) / 1024);
    say("  p4 - start     %lu B\n", (unsigned long)t_ptr - t_vma.lo);
    fputs(out, stdout);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread heap_where.cpp -o /tmp/heap_where
strace -f -s 64 -e trace=brk,mmap,munmap,mprotect,write -o /tmp/heap_where.trace /tmp/heap_where 2>/dev/null
# -> step 0: start
# ->   start_brk      562c2ffdb000
# ->   sbrk(0)        562c2ffdb000
# ->   [heap]         absent
# -> step 1: p1 = malloc(64)
# ->   p1             562c2ffdb2a0
# ->   [heap]         562c2ffdb000-562c2fffc000 rw-p    132 KiB [heap]
# ->   p1 - heap      672 B = tcache chunk 656 + header 16
# ->   expected       132 KiB = align_up(656 + 131072 + 32, 4096)
# -> step 2: p2 = malloc(1 MiB)
# ->   p2             7e3eaf045010
# ->   contains p2    7e3eaf045000-7e3eaf149000 rw-p   1040 KiB anon
# ->   p2 - start     16 B
# ->   expected mmap  1028 KiB = align_up(1048592 + 8, 4096)
# ->   rest of VMA    12 KiB, holds pthread_self() 7e3eaf146740
# -> step 3: free(p2); p3 = malloc(1 MiB)
# ->   p3             562c2ffdb2f0
# ->   [heap]         562c2ffdb000-562c300fc000 rw-p   1156 KiB [heap]
# ->   p3 - heap      752 B
# ->   heap growth    1024 KiB measured
# ->   expected       1024 KiB = align_up(1048592 + 131072 + 32 - old top 134432, 4096)
# -> step 4: thread malloc(64)
# ->   p4             7e3ea8000b70
# ->   contains p4    7e3ea8000000-7e3ea8021000 rw-p    132 KiB anon
# ->   next           7e3ea8021000-7e3eac000000 ---p  65404 KiB anon
# ->   start % 64MiB  0
# ->   rw + none      65536 KiB
# ->   p4 - start     2928 B
sed -n '/step 0/,$p' /tmp/heap_where.trace | grep -v 'write(1,'
# -> 404256 write(2, "== step 0: start\n", 17) = 17
# -> 404256 brk(NULL)                        = 0x562c2ffdb000
# -> 404256 write(2, "== step 1: p1 = malloc(64)\n", 27) = 27
# -> 404256 brk(0x562c2fffc000)              = 0x562c2fffc000
# -> 404256 write(2, "== step 2: p2 = malloc(1 MiB)\n", 30) = 30
# -> 404256 mmap(NULL, 1052672, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7e3eaf045000
# -> 404256 write(2, "== step 3: free(p2); p3 = malloc(1 MiB)\n", 40) = 40
# -> 404256 munmap(0x7e3eaf045000, 1052672)  = 0
# -> 404256 brk(0x562c300fc000)              = 0x562c300fc000
# -> 404256 write(2, "== pthread_create\n", 18) = 18
# -> 404256 mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x7e3eae800000
# -> 404256 mprotect(0x7e3eae801000, 8388608, PROT_READ|PROT_WRITE) = 0
# -> 404257 write(2, "== step 4: thread malloc(64)\n", 29) = 29
# -> 404257 mmap(NULL, 134217728, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0) = 0x7e3ea6800000
# -> 404257 munmap(0x7e3ea6800000, 25165824) = 0
# -> 404257 munmap(0x7e3eac000000, 41943040) = 0
# -> 404257 mprotect(0x7e3ea8000000, 135168, PROT_READ|PROT_WRITE) = 0
# -> 404257 +++ exited with 0 +++
# -> 404256 write(2, "== end\n", 7)          = 7
# -> 404256 +++ exited with 0 +++
```

</details>

Kích thước và offset trong output không phụ thuộc lần chạy. Địa chỉ, và cách chia phần đầu với phần đuôi của vùng arena, thì đổi theo ASLR.

### 5.1. Vùng `[heap]` và `brk()`

Kernel giữ hai mốc cho mỗi process: `start_brk` và `brk`. Lúc `execve()`, cả hai bằng cuối BSS làm tròn lên page, cộng độ dời ngẫu nhiên dưới 32 MiB (mục 4.1). Vùng `[heap]` là dải từ `start_brk` tới `brk`, nên lúc đầu nó rộng 0 byte và chưa có dòng nào trong maps.

System call `brk()` dời mốc `brk` ([mmap.c dòng 209-260](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L209-L260)). Nới lên thì kernel nới anonymous mapping của heap. Thu xuống thì kernel gỡ các page ở đỉnh, và RAM của chúng trả về hệ thống ngay. Kernel từ chối nới trong hai trường hợp, và khi đó `brk()` trả về mốc cũ:

- `VmData` cộng phần nới vượt `RLIMIT_DATA` ([mmap.c dòng 3460-3483](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L3460-L3483)). `VmData` trong `/proc/<pid>/status` là tổng các mapping riêng có quyền ghi, trừ stack của main thread ([internal.h dòng 579-584](https://github.com/torvalds/linux/blob/v6.8/mm/internal.h#L579-L584)). Nó gồm heap, segment dữ liệu và BSS của file thực thi và thư viện, và mọi anonymous mapping riêng có quyền ghi khác.
- Đỉnh mới cộng một page vượt qua điểm đầu của mapping kế trên ([mmap.c dòng 252-255](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L252-L255)).

Bước 0 cho thấy `start_brk` bằng `sbrk(0)` và chưa có `[heap]`. Bước 1 là `malloc()` đầu tiên của process. Nó tạo tcache trước: một bảng 640 byte của từng thread để giữ các chunk vừa free ([malloc.c dòng 3138-3142](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L3138-L3142)), nằm trong một chunk 656 byte. Top chunk, phần trống ở cuối heap, lúc này rỗng, nên glibc gọi `sysmalloc()`. Hàm này nới heap thêm kích thước chunk cần, cộng `top_pad` 131072 byte, cộng 32 byte, rồi làm tròn lên page ([malloc.c dòng 2687-2693](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L2687-L2693), [malloc-machine.h dòng 37-39](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/malloc-machine.h#L37-L39)):

$$
656 + 131072 + 32 = 131760 \rightarrow 135168\ \text{bytes} = 132\ \text{KiB}
$$

Trace có đúng một `brk()` nới `0x21000` byte. Sau `p1`, top chunk còn 134432 byte (bước 3 in số này), đủ cho 1680 lần `malloc(64)` nữa, mỗi lần một chunk 80 byte, mà không cần system call nào. `p1` nằm cách đầu heap 672 byte: 656 byte tcache, cộng 16 byte header của chính chunk đó.

Khi `brk()` trả về mốc cũ, `sysmalloc()` đi vào nhánh `MORECORE_FAILURE` ([malloc.c dòng 2733-2759](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L2733-L2759)). Nó xin một vùng `mmap()` riêng thay cho phần nới, dài ít nhất `MMAP_AS_MORECORE_SIZE` 1 MiB ([dòng 563-565](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L563-L565), [dòng 2508-2543](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L2508-L2543)). Từ đó glibc không coi main arena là một khối liền nữa.

Chương trình dưới đây chặn lần nới heap đầu tiên theo hai cách, rồi gọi `malloc(64)`. `blocked K` đặt một page tại điểm đầu heap cộng K KiB. `rlimit K` đặt `RLIMIT_DATA` bằng `VmData` cộng K KiB. Mỗi cách chạy hai lần, với K cách nhau đúng một page:

<details>
<summary>Code</summary>

```cpp
// What malloc() does when the kernel refuses to grow [heap] with brk().
//   blocked K: one page is mapped K KiB above the heap start first
//   rlimit K:  the RLIMIT_DATA soft limit is set to VmData + K KiB first
// Reports go to stderr with write(2), in order among the strace lines,
// and /proc is read with read(2), so only the one malloc() allocates.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra brk_refused.cpp -o /tmp/brk_refused
//   strace -e trace=brk,mmap,munmap,mprotect /tmp/brk_refused blocked|rlimit KIB
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

static char buf[1 << 16];
static char line[256];

#define say(...) \
    if (write(2, line, snprintf(line, sizeof(line), __VA_ARGS__)) < 0) _exit(1)

void load(const char *path) {
    int fd = open(path, O_RDONLY);
    long len = 0, r;
    while ((r = read(fd, buf + len, sizeof(buf) - 1 - len)) > 0) len += r;
    buf[len] = 0;
    close(fd);
}

unsigned long vm_data_kib() {
    load("/proc/self/status");
    return strtoul(strstr(buf, "\nVmData:") + 8, nullptr, 10);
}

// Print the maps line that contains addr, or the [heap] line if addr is 0.
void show_vma(const char *label, unsigned long addr) {
    load("/proc/self/maps");
    for (char *p = buf; *p;) {
        char *end = strchr(p, '\n'), *q;
        unsigned long lo = strtoul(p, &q, 16), hi = strtoul(q + 1, &q, 16);
        bool heap = memcmp(end - 6, "[heap]", 6) == 0;
        if (addr ? addr >= lo && addr < hi : heap) {
            say("  %-10s %lx-%lx %.4s %5lu KiB %s\n", label, lo, hi, q + 1,
                (hi - lo) / 1024, heap ? "[heap]" : "anon");
            return;
        }
        p = end + 1;
    }
    say("  %-10s absent\n", label);
}

int main(int argc, char **argv) {
    bool limit = argc == 3 && strcmp(argv[1], "rlimit") == 0;
    if (argc != 3 || (!limit && strcmp(argv[1], "blocked") != 0)) {
        say("usage: brk_refused blocked|rlimit KIB\n");
        return 2;
    }
    unsigned long kib = strtoul(argv[2], nullptr, 10);
    unsigned long start = (unsigned long)sbrk(0);
    say("== %s %lu: heap start %lx\n", argv[1], kib, start);
    if (limit) {
        rlimit r;
        getrlimit(RLIMIT_DATA, &r);
        r.rlim_cur = (vm_data_kib() + kib) * 1024;
        setrlimit(RLIMIT_DATA, &r);
        say("  VmData %lu KiB, RLIMIT_DATA soft %lu KiB\n", vm_data_kib(),
            (unsigned long)r.rlim_cur / 1024);
    } else {
        void *g = mmap((void *)(start + kib * 1024), 4096, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        say("  page at heap start + %lu KiB\n", ((unsigned long)g - start) / 1024);
    }
    say("== p = malloc(64)\n");
    errno = 0;
    char *p = (char *)malloc(64);
    int err = errno;
    say("== p %lx, errno %s, VmData %lu KiB\n", (unsigned long)p,
        err ? strerrorname_np(err) : "0", vm_data_kib());
    show_vma("[heap]", 0);
    if (p) show_vma("contains p", (unsigned long)p);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra brk_refused.cpp -o /tmp/brk_refused
for a in "blocked 132" "blocked 136" "rlimit 128" "rlimit 132"; do
  strace -e trace=brk,mmap,munmap,mprotect /tmp/brk_refused $a 2>&1 | sed -n '/^==/,$p'
done
# -> == blocked 132: heap start 646594c83000
# -> mmap(0x646594ca4000, 4096, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0) = 0x646594ca4000
# ->   page at heap start + 132 KiB
# -> == p = malloc(64)
# -> brk(0x646594ca4000)                     = 0x646594c83000
# -> mmap(NULL, 1048576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7f9e0605c000
# -> == p 7f9e0605c2a0, errno ENOMEM, VmData 1180 KiB
# ->   [heap]     absent
# ->   contains p 7f9e0605c000-7f9e0615f000 rw-p  1036 KiB anon
# -> +++ exited with 0 +++
# -> == blocked 136: heap start 6347c05f6000
# -> mmap(0x6347c0618000, 4096, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0) = 0x6347c0618000
# ->   page at heap start + 136 KiB
# -> == p = malloc(64)
# -> brk(0x6347c0617000)                     = 0x6347c0617000
# -> == p 6347c05f62a0, errno 0, VmData 288 KiB
# ->   [heap]     6347c05f6000-6347c0617000 rw-p   132 KiB [heap]
# ->   contains p 6347c05f6000-6347c0617000 rw-p   132 KiB [heap]
# -> +++ exited with 0 +++
# -> == rlimit 128: heap start 5e7bb1450000
# ->   VmData 156 KiB, RLIMIT_DATA soft 284 KiB
# -> == p = malloc(64)
# -> brk(0x5e7bb1471000)                     = 0x5e7bb1450000
# -> mmap(NULL, 1048576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = -1 ENOMEM (Cannot allocate memory)
# -> mmap(NULL, 134217728, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0) = 0x782c0a800000
# -> munmap(0x782c0a800000, 25165824)        = 0
# -> munmap(0x782c10000000, 41943040)        = 0
# -> mprotect(0x782c0c000000, 135168, PROT_READ|PROT_WRITE) = -1 ENOMEM (Cannot allocate memory)
# -> munmap(0x782c0c000000, 67108864)        = 0
# -> mmap(NULL, 134217728, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0) = 0x782c0a800000
# -> munmap(0x782c0a800000, 25165824)        = 0
# -> munmap(0x782c10000000, 41943040)        = 0
# -> mprotect(0x782c0c000000, 135168, PROT_READ|PROT_WRITE) = -1 ENOMEM (Cannot allocate memory)
# -> munmap(0x782c0c000000, 67108864)        = 0
# -> mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x782c12c54000
# -> brk(0x5e7bb1471000)                     = 0x5e7bb1450000
# -> mmap(NULL, 1048576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = -1 ENOMEM (Cannot allocate memory)
# -> == p 0, errno ENOMEM, VmData 160 KiB
# ->   [heap]     absent
# -> +++ exited with 0 +++
# -> == rlimit 132: heap start 611745161000
# ->   VmData 156 KiB, RLIMIT_DATA soft 288 KiB
# -> == p = malloc(64)
# -> brk(0x611745182000)                     = 0x611745182000
# -> == p 6117451612a0, errno 0, VmData 288 KiB
# ->   [heap]     611745161000-611745182000 rw-p   132 KiB [heap]
# ->   contains p 611745161000-611745182000 rw-p   132 KiB [heap]
# -> +++ exited with 0 +++
readelf -lW /tmp/brk_refused | grep -E 'Type|LOAD.*RW'
# ->   Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align
# ->   LOAD           0x002d30 0x0000000000003d30 0x0000000000003d30 0x0002e0 0x010410 RW  0x1000
```

</details>

Từng lần chạy:

- **`blocked 132`**: lần nới đầu tiên dài 135168 byte (656 + 131072 + 32, làm tròn page), nên đỉnh mới trùng điểm đầu của page chặn. Kernel trả về mốc cũ. glibc `mmap()` đúng 1 MiB, vì 135168 byte nhỏ hơn `MMAP_AS_MORECORE_SIZE`. Khối `p` nằm cách đầu vùng đó 672 byte, giống `p1` trong `[heap]`, và maps không có dòng `[heap]`. Dòng chứa `p` dài 1036 KiB, vì kernel gộp vùng 1 MiB với mapping TLS 12 KiB ngay trên nó (mục 5.2). `errno` là `ENOMEM` dù `malloc()` thành công: lần `brk()` thất bại đã đặt nó, và `errno` chỉ có nghĩa khi `malloc()` trả về NULL.
- **`blocked 136`**: page chặn cao hơn một page, nên `brk()` thành công. Kernel chỉ đòi một page trống giữa đỉnh mới và mapping kế trên.
- **`rlimit 128`**: `VmData` là 156 KiB, giới hạn là 284 KiB. Phần nới 132 KiB đẩy `VmData` lên 288 KiB, nên `brk()` bị từ chối. Vùng 1 MiB dự phòng cũng bị từ chối, vì cùng phép kiểm trên `VmData`. Mười dòng tiếp theo là `tcache_init()` thử lấy một arena mới ([malloc.c dòng 3235-3250](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L3235-L3250)), và `_int_new_arena()` thử hai lần ([arena.c dòng 744-754](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L744-L754)). Vùng 128 MiB `PROT_NONE` được cho phép vì không có quyền ghi, còn `mprotect()` mở quyền ghi thì bị từ chối. Cuối cùng tcache nằm trong một `mmap()` riêng 4 KiB, và `VmData` thành 160 KiB. `malloc(64)` thử lại `brk()` và vùng 1 MiB, cả hai bị từ chối, nên trả về NULL với `ENOMEM`. Giới hạn vẫn còn 124 KiB, nhưng với `top_pad` mặc định, `malloc()` nhỏ luôn xin ít nhất 132 KiB qua `brk()` hoặc 1 MiB qua `mmap()`.
- **`rlimit 132`**: giới hạn thêm một page thì `brk()` qua, và `VmData` thành 288 KiB.
- **Dòng `readelf` cuối**: segment đọc ghi có 0x2e0 = 736 byte nằm trong file. `brk()` còn một phép kiểm thứ hai, chỉ cộng phần heap với 736 byte này ([mmap.c dòng 215-217](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L215-L217), [mm.h dòng 3327-3339](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3327-L3339)). Phép kiểm đó cho qua, vì 135168 + 736 byte vẫn dưới 284 KiB. Phép kiểm trên `VmData` luôn chặt hơn, vì `VmData` đã gồm cả heap lẫn segment dữ liệu.

### 5.2. Khối lớn và ngưỡng mmap

`malloc()` tìm chunk trong các danh sách chunk free, rồi cắt từ top chunk. Chỉ khi cả hai không đủ, nó mới gọi `sysmalloc()` để xin kernel thêm ([malloc.c dòng 4375-4411](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L4375-L4411)). Tới đó, `sysmalloc()` chọn theo một quy tắc: chunk từ `mmap_threshold` trở lên thì nhận một `mmap()` riêng, còn lại thì nới heap ([malloc.c dòng 2579-2597](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L2579-L2597)). `mmap_threshold` bắt đầu ở 128 KiB ([malloc.c dòng 966](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L966)).

Bước 2 xin 1 MiB. Chunk cần 1048592 byte, top chunk chỉ còn 134432 byte, nên glibc gọi `sysmalloc()`. Chunk lớn hơn ngưỡng 128 KiB, nên `sysmalloc()` chọn `mmap()` với 1048592 + 8 byte làm tròn lên page, tức 1052672 byte. Maps in dòng 1040 KiB, vì kernel gộp mapping mới với mapping TLS 12 KiB nằm ngay trên nó thành một VMA (mục 2.3). Cách kernel chọn chỗ cho mapping mới nằm ở [mục 4.1 của vma.md](vma/vma.md#41-chọn-địa-chỉ).

Ngưỡng này tự nâng lên. Khi `free()` một chunk cấp bằng `mmap()` lớn hơn ngưỡng hiện tại và không quá 32 MiB, glibc đặt `mmap_threshold` bằng kích thước chunk đó, và `trim_threshold` bằng hai lần con số ấy ([malloc.c dòng 3368-3381](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L3368-L3381)). Bước 3 cho thấy hệ quả. `free(p2)` gọi `munmap()` ngay và nâng ngưỡng lên 1052672 byte. `malloc(1 MiB)` kế tiếp cần chunk 1048592 byte, nhỏ hơn ngưỡng mới, nên glibc nới heap thêm đúng 1 MiB bằng `brk()`, và `[heap]` thành 1156 KiB. Vì vậy "khối lớn luôn là `mmap()` riêng" chỉ đúng cho tới lần free đầu tiên. Sau đó khối cùng cỡ nằm trong heap, và RAM của nó không tự trả lại khi free (mục 5.4).

### 5.3. Arena của thread khác

Mỗi arena là một heap riêng với lock riêng. Main thread dùng main arena trên `[heap]`. Thread khác nhận arena riêng ngay lần `malloc()` đầu tiên, để các thread không tranh nhau một lock. glibc tạo tối đa 8 arena cho mỗi CPU, quá số đó thì các thread dùng chung arena ([malloc.c dòng 1941-1942](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L1941-L1942), [arena.c dòng 934-948](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L934-L948)). Code ở tag `glibc-2.35` đếm số CPU trong affinity mask của process ([arena.c dòng 938-940](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L938-L940)). Gói Ubuntu `2.35-0ubuntu3.18` của máy đo mang bản vá BZ 30945, đếm số CPU đang online trong `/sys/devices/system/cpu/online` ([bản vá của Ubuntu](https://git.launchpad.net/ubuntu/+source/glibc/tree/debian/patches/lp2089789-Use-__get_nprocs-on-arena_get2-BZ-30945.patch?h=import/2.35-0ubuntu3.18), [cùng thay đổi ở commit `d47c5e4d` của nhánh 2.35](https://github.com/bminor/glibc/blob/d47c5e4db7924bb10efe14b787c4bd868b604e48/malloc/arena.c#L934-L948)). Mục 8 đo đúng hành vi của gói này. Biến môi trường `MALLOC_ARENA_MAX` đặt giới hạn này ([mallopt(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/mallopt.3.html)).

Arena của thread không mọc bằng `brk()`. `alloc_new_heap()` tạo nó theo bốn bước ([arena.c dòng 516-549](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L516-L549)):

1. `mmap()` 128 MiB, gấp đôi `HEAP_MAX_SIZE` 64 MiB ([arena.c dòng 28-35](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L28-L35)), với `PROT_NONE` và `MAP_NORESERVE`. Vùng này chưa dùng RAM.
2. Chọn đoạn 64 MiB trong đó có địa chỉ đầu chia hết cho 64 MiB.
3. `munmap()` phần đầu và phần đuôi thừa.
4. `mprotect()` mở quyền đọc ghi cho phần đầu cần dùng ngay.

Bước 4 của lab là đúng bốn system call này. Phần đầu bị gỡ dài 25165824 byte, phần đuôi 41943040 byte, cộng lại 64 MiB. Cách chia đổi theo từng lần chạy, tổng thì không. `mprotect()` mở 135168 byte, tức 132 KiB, đủ cho header của arena, tcache, và `top_pad`. Arena cần địa chỉ đầu chia hết cho 64 MiB, vì `free()` tìm header của arena chứa một chunk bằng cách làm tròn xuống địa chỉ chunk theo 64 MiB ([arena.c dòng 148-156](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L148-L156)).

`p4` nằm cách đầu arena 2928 byte, tức `0xb70`, cũng là đuôi địa chỉ của `malloc(64)` trong worker ở mục 2.3. Lệnh gdb dưới đây in kích thước các phần đứng trước nó, từ debug info của libc:

<details>
<summary>Output</summary>

```bash
gdb -batch -nx -ex 'p sizeof(heap_info)' -ex 'p sizeof(struct malloc_state)' -ex 'p sizeof(tcache_perthread_struct)' /lib/x86_64-linux-gnu/libc.so.6
# -> $1 = 48
# -> $2 = 2200
# -> $3 = 640
```

</details>

Đầu arena là `heap_info` 48 byte, rồi `struct malloc_state` 2200 byte, tới offset 2248 ([arena.c dòng 75-87](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L75-L87), [dòng 755](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L755)). Phần dữ liệu của chunk phải căn 16 byte, nên glibc dời top chunk thêm 8 byte, tới 2256 ([arena.c dòng 761-766](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L761-L766)). Chunk tcache 656 byte (640 + 8, làm tròn lên bội 16) đưa tới 2912. Cộng 16 byte header của chunk `p4` là 2928.

Phần 65404 KiB `---p` của mỗi arena tính vào VSZ nhưng không tính vào RSS (mục 8). Khi arena cần thêm chỗ, `grow_heap()` chỉ `mprotect()` thêm một đoạn, không cần `mmap()` mới ([arena.c dòng 583-606](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c#L583-L606)).

### 5.4. RSS sau `free()` và `malloc_trim()`

`free()` chỉ trả RAM về kernel trong hai trường hợp. Chunk cấp bằng `mmap()` thì `free()` gọi `munmap()` ngay. Chunk trong heap thì chỉ phần đỉnh heap được trả, bằng cách thu nhỏ heap. Mọi chunk free nằm giữa heap vẫn giữ page trong RAM, chờ lần `malloc()` sau.

Khi `free()` một chunk heap, glibc thử lần lượt các chỗ sau và dừng ở chỗ đầu tiên nhận chunk:

1. **tcache**, nếu chunk từ 1040 byte trở xuống và tcache của cỡ đó còn dưới 7 chunk ([malloc.c dòng 312-333](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L312-L333)). Chunk trong tcache không gộp với chunk lân cận.
2. **fastbin**, nếu chunk từ 128 byte trở xuống ([malloc.c dòng 856-858](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L856-L858)). Chunk trong fastbin chưa gộp với chunk lân cận ([dòng 1737-1740](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L1737-L1740)).
3. **Gộp**: chunk còn lại gộp ngay với chunk free ngay trước và ngay sau nó. Chunk free sát top chunk thì nhập vào top chunk.
4. **Thu nhỏ**: nếu chunk vừa gộp dài từ 64 KiB trở lên, glibc gộp mọi chunk fastbin bằng `malloc_consolidate()`. Sau đó, nếu top chunk từ `trim_threshold` (128 KiB) trở lên, `systrim()` thu nhỏ heap bằng `brk()`. Với arena của thread khác, bước này là `heap_trim()` ([malloc.c dòng 4646-4689](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L4646-L4689)).

Chunk trong fastbin chỉ được gộp khi `malloc_consolidate()` chạy. Ngoài bước 4, hàm này còn chạy ở ba chỗ: `malloc()` một chunk từ 1024 byte, tức yêu cầu từ 1001 byte ([malloc.c dòng 3961-3966](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L3961-L3966)), `malloc()` khi top chunk không đủ chỗ ([dòng 4392-4394](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L4392-L4394)), và `malloc_trim()`. Quy tắc đầy đủ của từng bin sẽ viết ở `memory/allocator/`.

`malloc_trim(0)` làm những việc mà `free()` không làm ([malloc.c dòng 5038-5114](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L5038-L5114)). Với mỗi arena, nó gộp mọi chunk trong fastbin dù không có chunk lớn nào vừa được free, rồi gọi `madvise(MADV_DONTNEED)` cho mọi page nằm trọn trong một chunk free. Sau đó, riêng với main arena, nó thu nhỏ top chunk bằng `brk()`. `MADV_DONTNEED` bỏ page khỏi RAM nhưng giữ nguyên mapping: RSS giảm, VSZ không đổi, và với mapping anonymous private, lần chạm sau page đó đọc ra toàn số 0 ([madvise(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/madvise.2.html)). Top chunk của arena khác không được thu nhỏ trong `malloc_trim()`, vì mã chỉ gọi `systrim()` khi arena là main arena (mục 10.1 đo hệ quả).

Hình dưới vẽ `[heap]` trong lab dưới, ở hai cách free:

<p align="center">
  <img src="images/heap_trim.svg" alt="Heap 53196 KiB sau khi cấp 200000 khối: free hết thì gộp vào top chunk và brk thu heap còn 132 KiB; free trừ khối cuối thì một chunk free 51.9 MiB kẹt dưới khối cuối, chỉ malloc_trim dùng madvise bỏ được các page của nó">
</p>

Chương trình dưới đây cấp 200000 khối trong main thread, rồi free theo bốn chế độ. Ba chế độ đầu đổi đúng một đầu vào so với `free_all`: `keep_top` giữ lại khối cấp sau cùng, nằm sát top chunk, còn `small_all` dùng khối 64 byte thay cho 256 byte. `small_big` làm như `small_all`, rồi `malloc(70000)` và `free()` khối đó trước khi gọi `malloc_trim()`:

<details>
<summary>Code</summary>

```cpp
// Shows when free() gives heap memory back (brk shrink), what
// malloc_trim(0) adds (consolidation, madvise, brk shrink), and that a
// later malloc/free of a large block also consolidates. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra heap_trim.cpp -o /tmp/heap_trim
//   /tmp/heap_trim free_all | keep_top | small_all | small_big
// /proc files are read with open/read and stdout has a static buffer, so
// the probes never call malloc.
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const unsigned long page = 4096, top_pad = 131072, min_size = 32;
const int n = 200000, tcache_count = 7;

static char *blocks[n];           // pointer array in .bss, not in [heap]
static char buf[1 << 20];
static char out_buf[1 << 12];     // stdout buffer, so printf never calls malloc

unsigned long align_down(unsigned long v, unsigned long a) { return v & ~(a - 1); }
unsigned long align_up(unsigned long v, unsigned long a) { return (v + a - 1) & ~(a - 1); }
unsigned long chunk_of(unsigned long req) { return (req + 8 + 15) & ~15UL; }

void load(const char *path) {
    int fd = open(path, O_RDONLY);
    long len = 0, r;
    while ((r = read(fd, buf + len, sizeof(buf) - 1 - len)) > 0) len += r;
    buf[len] = 0;
    close(fd);
}

unsigned long field_kib(const char *from, const char *key) {
    const char *p = strstr(from, key);
    return p ? strtoul(p + strlen(key), nullptr, 10) : 0;
}

struct sample { unsigned long lo, hi, heap_rss, rss_anon, anon; };

sample probe() {
    sample s{};
    load("/proc/self/smaps");
    char *h = strstr(buf, " [heap]\n");
    if (h) {
        char *line = h;
        while (line > buf && line[-1] != '\n') line--;
        s.lo = strtoul(line, &line, 16);
        s.hi = strtoul(line + 1, nullptr, 16);
        s.heap_rss = field_kib(h, "\nRss:");
    }
    load("/proc/self/status");
    s.rss_anon = field_kib(buf, "\nRssAnon:");
    load("/proc/self/smaps_rollup");
    s.anon = field_kib(buf, "\nAnonymous:");
    return s;
}

void show(const char *step, const sample &s) {
    printf("%-14s %8lu %10lu %9lu %9lu\n", step, (s.hi - s.lo) / 1024, s.heap_rss,
           s.rss_anon, s.anon);
    fflush(stdout);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    bool keep_top = strcmp(mode, "keep_top") == 0;
    bool big = strcmp(mode, "small_big") == 0;
    bool small = big || strcmp(mode, "small_all") == 0;
    if (!keep_top && !small && strcmp(mode, "free_all") != 0) {
        fprintf(stderr, "usage: heap_trim free_all|keep_top|small_all|small_big\n");
        return 2;
    }
    setvbuf(stdout, out_buf, _IOFBF, sizeof(out_buf));
    unsigned long req = small ? 64 : 256, chunk = chunk_of(req);
    printf("mode %s: %d blocks of %lu B, chunk %lu B, %lu KiB of chunks\n",
           mode, n, req, chunk, n * chunk / 1024);
    printf("%-14s %8s %10s %9s %9s  (KiB)\n", "step", "[heap]", "heap Rss", "RssAnon",
           "Anonymous");
    show("start", probe());

    for (int i = 0; i < n; i++) {
        blocks[i] = (char *)malloc(req);
        memset(blocks[i], 1, req);
    }
    sample a = probe();
    show("alloc", a);

    unsigned long last_end = (unsigned long)blocks[n - 1] - 16 + chunk;
    unsigned long top = a.hi - last_end;
    unsigned long freed = (n - 1 - tcache_count) * chunk;  // one coalesced chunk
    int count = keep_top ? n - 1 : n;
    for (int i = 0; i < count; i++) free(blocks[i]);
    sample f = probe();
    show("free", f);

    // small_big: a large request (>= 1024 B) runs malloc_consolidate first
    const unsigned long big_req = 70000;
    unsigned long big_top = 0;
    sample g = f;
    if (big) {
        char *p = (char *)malloc(big_req);
        sample m = probe();
        show("malloc(70000)", m);
        big_top = m.hi - ((unsigned long)p - 16 + chunk_of(big_req));
        free(p);
        g = probe();
        show("free(70000)", g);
    }

    int ret = malloc_trim(0);
    char label[32];
    snprintf(label, sizeof(label), "trim (ret %d)", ret);
    sample t = probe();
    show(label, t);

    // systrim(): release whole pages of top beyond pad + MINSIZE (free: pad = top_pad)
    unsigned long at_free = 0, at_trim;
    printf("top chunk after alloc    %lu B\n", top);
    if (keep_top) {
        // mtrim: madvise the whole pages inside the free chunk, past its first 48 B
        unsigned long p = (unsigned long)blocks[tcache_count] - 16;
        unsigned long mem = align_up(p + 48, page);
        printf("free chunk               %lu B at heap + %lu\n", freed, p - a.lo);
        printf("expected madvise         heap + %lu, %lu B\n", mem - a.lo,
               (freed - (mem - p)) & ~(page - 1));
        at_trim = align_down(top - min_size - 1, page);
    } else {
        unsigned long whole = freed + chunk + top;  // the last block merges into top too
        printf("top chunk after merge    %lu B\n", whole);
        if (big) printf("top chunk after malloc   %lu B\n", big_top);
        if (!small || big) at_free = align_down(whole - min_size - 1 - top_pad, page);
        at_trim = align_down(whole - at_free - min_size - 1, page);
    }
    printf("[heap] shrink free/trim  expected %lu / %lu KiB, measured %lu / %lu KiB\n",
           at_free / 1024, at_trim / 1024, (a.hi - g.hi) / 1024, (g.hi - t.hi) / 1024);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra heap_trim.cpp -o /tmp/heap_trim
/tmp/heap_trim free_all
# -> mode free_all: 200000 blocks of 256 B, chunk 272 B, 53125 KiB of chunks
# -> step             [heap]   heap Rss   RssAnon Anonymous  (KiB)
# -> start                 0          0         0       116
# -> alloc             53196      53128     54384     54808
# -> free                132        132      1560      1812
# -> trim (ret 1)          4          4      1560      1684
# -> top chunk after alloc    72048 B
# -> top chunk after merge    54470144 B
# -> [heap] shrink free/trim  expected 53064 / 128 KiB, measured 53064 / 128 KiB
/tmp/heap_trim keep_top
# -> mode keep_top: 200000 blocks of 256 B, chunk 272 B, 53125 KiB of chunks
# -> step             [heap]   heap Rss   RssAnon Anonymous  (KiB)
# -> start                 0          0         0       116
# -> alloc             53196      53128     54560     54808
# -> free              53196      53128     54560     54808
# -> trim (ret 1)      53128          8      1460      1688
# -> top chunk after alloc    72048 B
# -> free chunk               54397824 B at heap + 2560
# -> expected madvise         heap + 4096, 54394880 B
# -> [heap] shrink free/trim  expected 0 / 68 KiB, measured 0 / 68 KiB
/tmp/heap_trim small_all
# -> mode small_all: 200000 blocks of 64 B, chunk 80 B, 15625 KiB of chunks
# -> step             [heap]   heap Rss   RssAnon Anonymous  (KiB)
# -> start                 0          0         0       112
# -> alloc             15708      15628     17072     17304
# -> free              15708      15628     17072     17304
# -> trim (ret 1)          4          4      1588      1680
# -> top chunk after alloc    84336 B
# -> top chunk after merge    16083776 B
# -> [heap] shrink free/trim  expected 0 / 15704 KiB, measured 0 / 15704 KiB
/tmp/heap_trim small_big
# -> mode small_big: 200000 blocks of 64 B, chunk 80 B, 15625 KiB of chunks
# -> step             [heap]   heap Rss   RssAnon Anonymous  (KiB)
# -> start                 0          0         0       112
# -> alloc             15708      15628     17248     17304
# -> free              15708      15628     17248     17304
# -> malloc(70000)     15708      15628     17248     17304
# -> free(70000)         132        132      1764      1808
# -> trim (ret 1)          4          4      1764      1680
# -> top chunk after alloc    84336 B
# -> top chunk after merge    16083776 B
# -> top chunk after malloc   16013760 B
# -> [heap] shrink free/trim  expected 15576 / 128 KiB, measured 15576 / 128 KiB
for m in free_all keep_top small_all small_big; do
  echo "== $m"
  strace -e trace=brk,madvise,write /tmp/heap_trim $m 2>&1 >/dev/null | sed -E '/^brk/s/0x[0-9a-f]+/ADDR/g' | uniq -c
done
# -> == free_all
# ->       1 brk(NULL)                               = ADDR
# ->       1 write(1, "mode free_all: 200000 blocks of "..., 189) = 189
# ->       1 brk(NULL)                               = ADDR
# ->     403 brk(ADDR)                     = ADDR
# ->       1 write(1, "alloc             53196      531"..., 55) = 55
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "free                132        1"..., 55) = 55
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "trim (ret 1)          4         "..., 55) = 55
# ->       1 write(1, "top chunk after alloc    72048 B"..., 145) = 145
# ->       1 +++ exited with 0 +++
# -> == keep_top
# ->       1 brk(NULL)                               = ADDR
# ->       1 write(1, "mode keep_top: 200000 blocks of "..., 189) = 189
# ->       1 brk(NULL)                               = ADDR
# ->     403 brk(ADDR)                     = ADDR
# ->       1 write(1, "alloc             53196      531"..., 55) = 55
# ->       1 write(1, "free              53196      531"..., 55) = 55
# ->       1 madvise(0x57fa73c15000, 54394880, MADV_DONTNEED) = 0
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "trim (ret 1)      53128         "..., 55) = 55
# ->       1 write(1, "top chunk after alloc    72048 B"..., 199) = 199
# ->       1 +++ exited with 0 +++
# -> == small_all
# ->       1 brk(NULL)                               = ADDR
# ->       1 write(1, "mode small_all: 200000 blocks of"..., 188) = 188
# ->       1 brk(NULL)                               = ADDR
# ->     119 brk(ADDR)                     = ADDR
# ->       1 write(1, "alloc             15708      156"..., 55) = 55
# ->       1 write(1, "free              15708      156"..., 55) = 55
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "trim (ret 1)          4         "..., 55) = 55
# ->       1 write(1, "top chunk after alloc    84336 B"..., 141) = 141
# ->       1 +++ exited with 0 +++
# -> == small_big
# ->       1 brk(NULL)                               = ADDR
# ->       1 write(1, "mode small_big: 200000 blocks of"..., 188) = 188
# ->       1 brk(NULL)                               = ADDR
# ->     119 brk(ADDR)                     = ADDR
# ->       1 write(1, "alloc             15708      156"..., 55) = 55
# ->       1 write(1, "free              15708      156"..., 55) = 55
# ->       1 write(1, "malloc(70000)     15708      156"..., 55) = 55
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "free(70000)         132        1"..., 55) = 55
# ->       1 brk(ADDR)                     = ADDR
# ->       1 write(1, "trim (ret 1)          4         "..., 55) = 55
# ->       1 write(1, "top chunk after alloc    84336 B"..., 181) = 181
# ->       1 +++ exited with 0 +++
for m in free_all keep_top small_all small_big; do
  for i in 1 2 3 4 5; do /tmp/heap_trim $m; done | awk -v m=$m '
    function med(x, k,   s, i, j, t) {
      for (i = 1; i <= 5; i++) s[i] = x[k, i] + 0
      for (i = 2; i <= 5; i++) { t = s[i]; for (j = i - 1; j > 0 && s[j] > t; j--) s[j + 1] = s[j]; s[j + 1] = t }
      return sprintf("%5d (%5d-%5d)", s[3], s[1], s[5]) }
    $1 ~ /^(start|alloc|free|malloc\(70000\)|free\(70000\)|trim)$/ && $(NF - 3) ~ /^[0-9]+$/ {
      k = $1; n[k]++; r[k, n[k]] = $(NF - 1); a[k, n[k]] = $NF; h = $(NF - 3) "/" $(NF - 2)
      if (n[k] == 1) heap[k] = h; else if (heap[k] != h) same[k] = "differs" }
    END {
      split("start alloc free malloc(70000) free(70000) trim", st, " ")
      for (i = 1; i <= 6; i++) { k = st[i]; if (!n[k]) continue
        printf "%-9s %-13s runs %d  [heap]/Rss %-11s %-7s  RssAnon %s  Anonymous %s\n", m, k, n[k],
               heap[k], same[k] ? same[k] : "same", med(r, k), med(a, k) } }'
done
# -> free_all  start         runs 5  [heap]/Rss 0/0         same     RssAnon     0 (    0-    0)  Anonymous   112 (  112-  116)
# -> free_all  alloc         runs 5  [heap]/Rss 53196/53128 same     RssAnon 54560 (54384-54736)  Anonymous 54804 (54804-54808)
# -> free_all  free          runs 5  [heap]/Rss 132/132     same     RssAnon  1700 ( 1528- 1776)  Anonymous  1808 ( 1808- 1812)
# -> free_all  trim          runs 5  [heap]/Rss 4/4         same     RssAnon  1700 ( 1528- 1776)  Anonymous  1680 ( 1680- 1684)
# -> keep_top  start         runs 5  [heap]/Rss 0/0         same     RssAnon     0 (    0-    0)  Anonymous   116 (  112-  116)
# -> keep_top  alloc         runs 5  [heap]/Rss 53196/53128 same     RssAnon 54560 (54384-54736)  Anonymous 54808 (54804-54808)
# -> keep_top  free          runs 5  [heap]/Rss 53196/53128 same     RssAnon 54560 (54384-54736)  Anonymous 54808 (54804-54808)
# -> keep_top  trim          runs 5  [heap]/Rss 53128/8     same     RssAnon  1592 ( 1420- 1764)  Anonymous  1688 ( 1684- 1688)
# -> small_all start         runs 5  [heap]/Rss 0/0         same     RssAnon     0 (    0-    0)  Anonymous   112 (  108-  112)
# -> small_all alloc         runs 5  [heap]/Rss 15708/15628 same     RssAnon 17072 (17072-17248)  Anonymous 17304 (17300-17304)
# -> small_all free          runs 5  [heap]/Rss 15708/15628 same     RssAnon 17072 (17072-17248)  Anonymous 17304 (17300-17304)
# -> small_all trim          runs 5  [heap]/Rss 4/4         same     RssAnon  1588 ( 1556- 1664)  Anonymous  1680 ( 1676- 1680)
# -> small_big start         runs 5  [heap]/Rss 0/0         same     RssAnon     0 (    0-    0)  Anonymous   108 (  108-  112)
# -> small_big alloc         runs 5  [heap]/Rss 15708/15628 same     RssAnon 17072 (16896-17248)  Anonymous 17300 (17300-17304)
# -> small_big free          runs 5  [heap]/Rss 15708/15628 same     RssAnon 17072 (16896-17248)  Anonymous 17300 (17300-17304)
# -> small_big malloc(70000) runs 5  [heap]/Rss 15708/15628 same     RssAnon 17072 (16896-17248)  Anonymous 17300 (17300-17304)
# -> small_big free(70000)   runs 5  [heap]/Rss 132/132     same     RssAnon  1684 ( 1584- 1780)  Anonymous  1804 ( 1804- 1808)
# -> small_big trim          runs 5  [heap]/Rss 4/4         same     RssAnon  1644 ( 1432- 1780)  Anonymous  1676 ( 1676- 1680)
```

</details>

Các cột là kích thước `[heap]`, RSS của `[heap]` trong smaps, `RssAnon` trong `/proc/self/status`, và `Anonymous` trong `/proc/self/smaps_rollup`, đều tính bằng KiB. `RssAnon` là tổng chung của các bộ đếm riêng từng CPU, nên lệch với số thật tới gần 176 KiB cho mỗi CPU mà process đã chạy (mục 8). `Anonymous` duyệt page table nên chính xác. Từng chế độ:

- **Cấp phát**: 200000 chunk 272 byte là 53125 KiB. `[heap]` thành 53196 KiB sau 403 lần `brk()`, mỗi lần 132 KiB. RSS của heap ít hơn kích thước 68 KiB, vì top chunk 72048 byte chưa được ghi quá page đầu.
- **`free_all`**: lần free cuối gộp toàn bộ heap vào top chunk, dài 54470144 byte. Tới đó cả hai điều kiện ở bước 4 đều đúng, nên một `brk()` thu heap đi 53064 KiB, còn 132 KiB. `malloc_trim(0)` cắt thêm 128 KiB, vì nó thu với `top_pad` bằng 0.
- **`keep_top`**: `free()` không gọi system call nào, và RSS giữ nguyên 53128 KiB. Khối cuối vẫn đang dùng, và 7 khối free đầu tiên nằm trong tcache. 199992 khối còn lại gộp thành một chunk free 54397824 byte, nhưng chunk này không chạm được top chunk, vì khối cuối nằm giữa. `malloc_trim(0)` gọi đúng một `madvise()` dài 54394880 byte, bỏ các page nằm trọn trong chunk free đó. RSS của heap còn 8 KiB, còn `[heap]` vẫn dài 53128 KiB sau khi `brk()` cắt 68 KiB của top chunk.
- **`small_all`**: chunk 80 byte là cỡ fastbin. `free()` không gộp gì, nên heap và RSS giữ nguyên dù đã free tất cả. `malloc_trim(0)` gộp chúng vào top chunk, rồi thu heap còn 4 KiB bằng `brk()`.
- **`small_big`**: `malloc(70000)` cần chunk 70016 byte, từ 1024 byte trở lên, nên `malloc()` gọi `malloc_consolidate()` trước. Mọi chunk fastbin nhập vào top chunk, dài 16083776 byte, rồi khối mới được cắt từ đầu top chunk đó, còn lại 16013760 byte. Nếu không gộp, top chunk chỉ còn 84336 - 70016 = 14320 byte. Bước này không có system call nào, và `[heap]` vẫn 15708 KiB. `free()` khối đó gộp nó lại vào top chunk, dài hơn 64 KiB, nên `systrim()` chạy ngay trong `free()`. Một `brk()` thu `[heap]` còn 132 KiB, không cần `malloc_trim()`.
- **Năm lần chạy mỗi chế độ** cho cùng kích thước và RSS của `[heap]`. `Anonymous` lệch nhau tối đa 4 KiB, còn `RssAnon` lệch nhau tới 352 KiB.

Hai hệ quả thực tế. Một khối nhỏ sống lâu, cấp sau cùng, giữ được cả heap bên dưới nó trong RAM. Và `free()` hết các khối nhỏ chưa đủ để RSS giảm, nếu sau đó không có lần `malloc()` hay `free()` nào gọi `malloc_consolidate()`. `malloc_trim(0)` không miễn phí: nó duyệt và gộp mọi chunk free, mất 75.0 tới 83.8 ms với một map 200000 entry, khoảng 160 MiB chunk (mục 10.1).

## 6. Stack của main thread và thread khác

Hai loại stack được tạo theo hai cách khác nhau:

- **Stack của main thread** (`[stack]`) do kernel dựng trong `execve()`. Nó nới dần theo page fault khi hàm gọi sâu hơn, tới giới hạn `RLIMIT_STACK` (`ulimit -s`).
- **Stack của thread khác** do glibc cấp bằng một lần `mmap()` lúc tạo thread. Kích thước cố định, và ngay dưới stack có một guard page.

### 6.1. Stack của main thread

Trước khi chương trình chạy lệnh đầu tiên, kernel đã đặt lên đỉnh stack mọi thứ chương trình cần biết về chính nó. Đó là tham số dòng lệnh (argv), biến môi trường (envp), và auxiliary vector (auxv). auxv là một mảng cặp kiểu và giá trị, qua đó kernel báo cho `ld.so` và glibc địa chỉ program header, page size, địa chỉ vDSO và vài thông tin khác. `execve()` dựng stack theo bốn bước:

1. **Tạo stack tạm.** `__bprm_mm_init()` tạo một VMA một page ở đỉnh address space. 8 byte trên cùng giữ giá trị 0 ([exec.c dòng 270-288](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L270-L288)).
2. **Chép chuỗi.** Kernel chép tên file trước, thành chuỗi mà `AT_EXECFN` trỏ tới, rồi tới các chuỗi envp, rồi các chuỗi argv ([exec.c dòng 1954-1969](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L1954-L1969)). Mỗi danh sách được chép từ chuỗi cuối lên chuỗi đầu, nên đọc từ dưới lên thì các chuỗi theo đúng thứ tự ([exec.c dòng 532-557](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L532-L557)).
3. **Dời và nới stack.** `setup_arg_pages()` dời stack tới đỉnh đã chọn ngẫu nhiên (mục 4.1), rồi nới thêm 128 KiB, không quá `RLIMIT_STACK` ([exec.c dòng 846-862](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L846-L862)).
4. **Đặt con trỏ.** `create_elf_tables()` lùi một khoảng ngẫu nhiên 0 tới 8191 byte, đặt chuỗi `x86_64` và 16 byte ngẫu nhiên, rồi đặt auxv, envp, argv và argc từ trên xuống ([binfmt_elf.c dòng 184](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L184), [dòng 192-221](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L192-L221), [dòng 226-277](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L226-L277), [dòng 311-348](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L311-L348)). Địa chỉ của argc được làm tròn xuống bội 16, vì psABI đòi `%rsp` chia hết cho 16 và trỏ vào argc khi process bắt đầu ([x86-64 psABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/e1ce098331da5dbd66e1ffc74162380bcc213236/x86-64-ABI/low-level-sys-info.tex#L1160-L1202)).

Hình dưới vẽ đỉnh stack mà lab dưới đo được, với offset tính từ cuối `[stack]`. Mũi tên cho biết con trỏ nào trỏ tới chuỗi nào:

<p align="center">
  <img src="images/initial_stack.svg" alt="Đỉnh stack của main thread lúc bắt đầu: từ trên xuống là chuỗi tên file, biến môi trường, tham số, một khoảng ngẫu nhiên, chuỗi x86_64, 16 byte ngẫu nhiên, auxv, envp, argv và argc">
</p>

Chương trình dưới đây chạy với môi trường chỉ gồm `A=1` và `B=hello`, tham số `x y`. Nó in mọi thứ trên đỉnh stack theo thứ tự địa chỉ, mỗi thứ kèm offset tính từ cuối `[stack]`. Lệnh `summary` ở cuối đổi đúng một đầu vào là kích thước môi trường, rồi so kích thước `[stack]` với dự đoán:

<details>
<summary>Code</summary>

```cpp
// Prints what execve put at the top of the main stack, from the highest
// address down, each address as an offset from the [stack] end in maps.
// With "summary" as the only argument it prints only the size check.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra initial_stack.cpp -o /tmp/initial_stack
//   cd /tmp && env -i A=1 B=hello /tmp/initial_stack x y
//   cd /tmp && env -i /tmp/initial_stack summary
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <elf.h>
#include <fstream>
#include <string>
#include <sys/auxv.h>
#include <sys/resource.h>
#include <vector>

struct region { unsigned long lo, hi; std::string name; };

static std::vector<region> read_maps() {
    std::vector<region> v;
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        region r;
        char path[512] = "";
        sscanf(line.c_str(), "%lx-%lx %*s %*s %*s %*s %511s", &r.lo, &r.hi, path);
        r.name = path;
        size_t slash = r.name.rfind('/');
        if (slash != std::string::npos) r.name = r.name.substr(slash + 1);
        v.push_back(r);
    }
    return v;
}

static const region *find_region(const std::vector<region> &m, unsigned long a) {
    for (const region &r : m)
        if (a >= r.lo && a < r.hi) return &r;
    return nullptr;
}

// Lowest address mapped from the same file: the load base of the object.
static unsigned long base_of(const std::vector<region> &m, const region *r) {
    for (const region &x : m)
        if (x.name == r->name) return x.lo;
    return r->lo;
}

static const char *at_name(unsigned long t) {
    switch (t) {
    case 0: return "AT_NULL";          case 3: return "AT_PHDR";
    case 4: return "AT_PHENT";         case 5: return "AT_PHNUM";
    case 6: return "AT_PAGESZ";        case 7: return "AT_BASE";
    case 8: return "AT_FLAGS";         case 9: return "AT_ENTRY";
    case 11: return "AT_UID";          case 12: return "AT_EUID";
    case 13: return "AT_GID";          case 14: return "AT_EGID";
    case 15: return "AT_PLATFORM";     case 16: return "AT_HWCAP";
    case 17: return "AT_CLKTCK";       case 23: return "AT_SECURE";
    case 25: return "AT_RANDOM";       case 26: return "AT_HWCAP2";
    case 27: return "AT_RSEQ_FEATURE_SIZE";
    case 28: return "AT_RSEQ_ALIGN";   case 31: return "AT_EXECFN";
    case 33: return "AT_SYSINFO_EHDR"; case 51: return "AT_MINSIGSTKSZ";
    default: return "?";
    }
}

struct item { unsigned long addr, len; std::string what, text; };

static std::string shown(const char *s) {
    size_t n = strlen(s);
    if (n <= 24) return "\"" + std::string(s) + "\"";
    return "\"" + std::string(s, 12) + "...\" (" + std::to_string(n) + " chars)";
}

int main(int argc, char **argv, char **envp) {
    volatile int local = 0;
    std::vector<region> maps = read_maps();
    const region *stk = nullptr, *vdso = nullptr;
    for (const region &r : maps) {
        if (r.name == "[stack]") stk = &r;
        if (r.name == "[vdso]") vdso = &r;
    }
    unsigned long end = stk->hi;
    auto off = [end](unsigned long a) { return std::to_string(long(a) - long(end)); };

    int envc = 0;
    while (envp[envc]) envc++;
    Elf64_auxv_t *auxv = reinterpret_cast<Elf64_auxv_t *>(envp + envc + 1);
    int auxc = 1;
    while (auxv[auxc - 1].a_type != AT_NULL) auxc++;

    unsigned long a_argc = reinterpret_cast<unsigned long>(argv) - 8;
    unsigned long lowest_string = reinterpret_cast<unsigned long>(argv[0]);
    bool summary = argc == 2 && strcmp(argv[1], "summary") == 0;

    if (!summary) {
        printf("[stack]  %lx-%lx  %lu KiB\n", stk->lo, stk->hi, (stk->hi - stk->lo) / 1024);
        std::vector<item> it;
        it.push_back({end - 8, 8, "end marker", "value " +
                      std::to_string(*reinterpret_cast<unsigned long *>(end - 8))});
        const char *fn = reinterpret_cast<const char *>(getauxval(AT_EXECFN));
        it.push_back({(unsigned long)fn, strlen(fn) + 1, "AT_EXECFN string", shown(fn)});
        for (int i = 0; i < envc; i++)
            it.push_back({(unsigned long)envp[i], strlen(envp[i]) + 1,
                          "env string " + std::to_string(i), shown(envp[i])});
        for (int i = 0; i < argc; i++)
            it.push_back({(unsigned long)argv[i], strlen(argv[i]) + 1,
                          "arg string " + std::to_string(i), shown(argv[i])});
        const char *pf = reinterpret_cast<const char *>(getauxval(AT_PLATFORM));
        it.push_back({(unsigned long)pf, strlen(pf) + 1, "AT_PLATFORM string", shown(pf)});
        it.push_back({getauxval(AT_RANDOM), 16, "AT_RANDOM bytes", "16 random bytes"});
        it.push_back({(unsigned long)auxv, auxc * 16UL, "auxv[]",
                      std::to_string(auxc) + " entries x 16 B"});
        it.push_back({(unsigned long)envp, (envc + 1) * 8UL, "envp[]",
                      std::to_string(envc) + " pointers + NULL"});
        it.push_back({(unsigned long)argv, (argc + 1) * 8UL, "argv[]",
                      std::to_string(argc) + " pointers + NULL"});
        it.push_back({a_argc, 8, "argc", "value " + std::to_string(*(long *)a_argc)});
        std::sort(it.begin(), it.end(),
                  [](const item &a, const item &b) { return a.addr > b.addr; });
        // gap = unused bytes between this item and the one above it
        printf("%-18s %7s %5s %5s  %s\n", "item", "offset", "size", "gap", "content");
        for (size_t i = 0; i < it.size(); i++) {
            unsigned long upper = i ? it[i - 1].addr : end;
            printf("%-18s %7s %5lu %5ld  %s\n", it[i].what.c_str(), off(it[i].addr).c_str(),
                   it[i].len, long(upper) - long(it[i].addr + it[i].len), it[i].text.c_str());
        }
        printf("argc address %% 16 = %lu\n", a_argc % 16);

        printf("auxv entries (offset of the entry, type, value):\n");
        for (int i = 0; i < auxc; i++) {
            unsigned long t = auxv[i].a_type, v = auxv[i].a_un.a_val;
            const region *r = find_region(maps, v);
            char note[64];
            if (t == AT_UID || t == AT_EUID || t == AT_GID || t == AT_EGID)
                snprintf(note, sizeof note, "(id of the caller, not shown)");
            else if (t == AT_SYSINFO_EHDR)
                snprintf(note, sizeof note, "[vdso] start: %s", v == vdso->lo ? "yes" : "no");
            else if (r == stk)
                snprintf(note, sizeof note, "-> [stack] end%s", off(v).c_str());
            else if (r)
                snprintf(note, sizeof note, "-> %s base + 0x%lx", r->name.c_str(), v - base_of(maps, r));
            else if (t == AT_HWCAP || t == AT_HWCAP2)
                snprintf(note, sizeof note, "0x%lx", v);
            else
                snprintf(note, sizeof note, "%lu", v);
            printf("  %7s  %-20s %s\n", off((unsigned long)&auxv[i]).c_str(), at_name(t), note);
        }
    }

    struct rlimit rl;
    getrlimit(RLIMIT_STACK, &rl);
    unsigned long str_bytes = end - lowest_string;
    unsigned long str_pages = (str_bytes + 4095) / 4096;
    unsigned long by_setup = std::min<unsigned long>(rl.rlim_cur & ~4095UL,
                                                     str_pages * 4096 + 131072);
    unsigned long by_tables = (end - a_argc + 4095) / 4096 * 4096;
    printf("env strings          %d\n", envc);
    printf("string area          %lu B = end - argv[0], %lu pages\n", str_bytes, str_pages);
    printf("setup_arg_pages      %lu KiB = %lu x 4 KiB + 128 KiB\n", by_setup / 1024, str_pages);
    printf("argc at              end%s, page-rounded %lu KiB\n",
           off(a_argc).c_str(), by_tables / 1024);
    printf("local in main at     end%s\n", off((unsigned long)&local).c_str());
    printf("predicted size       %lu KiB\n", std::max(by_setup, by_tables) / 1024);
    printf("measured size        %lu KiB\n", (stk->hi - stk->lo) / 1024);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra initial_stack.cpp -o /tmp/initial_stack
cd /tmp && env -i A=1 B=hello /tmp/initial_stack x y
# -> [stack]  7fff6eadd000-7fff6eafe000  132 KiB
# -> item                offset  size   gap  content
# -> end marker              -8     8     0  value 0
# -> AT_EXECFN string       -27    19     0  "/tmp/initial_stack"
# -> env string 1           -35     8     0  "B=hello"
# -> env string 0           -39     4     0  "A=1"
# -> arg string 2           -41     2     0  "y"
# -> arg string 1           -43     2     0  "x"
# -> arg string 0           -62    19     0  "/tmp/initial_stack"
# -> AT_PLATFORM string   -3175     7  3106  "x86_64"
# -> AT_RANDOM bytes      -3191    16     0  16 random bytes
# -> auxv[]               -3568   368     9  23 entries x 16 B
# -> envp[]               -3592    24     0  2 pointers + NULL
# -> argv[]               -3624    32     0  3 pointers + NULL
# -> argc                 -3632     8     0  value 3
# -> argc address % 16 = 0
# -> auxv entries (offset of the entry, type, value):
# ->     -3568  AT_SYSINFO_EHDR      [vdso] start: yes
# ->     -3552  AT_MINSIGSTKSZ       3632
# ->     -3536  AT_HWCAP             0xbfebfbff
# ->     -3520  AT_PAGESZ            4096
# ->     -3504  AT_CLKTCK            100
# ->     -3488  AT_PHDR              -> initial_stack base + 0x40
# ->     -3472  AT_PHENT             56
# ->     -3456  AT_PHNUM             13
# ->     -3440  AT_BASE              -> ld-linux-x86-64.so.2 base + 0x0
# ->     -3424  AT_FLAGS             0
# ->     -3408  AT_ENTRY             -> initial_stack base + 0x4430
# ->     -3392  AT_UID               (id of the caller, not shown)
# ->     -3376  AT_EUID              (id of the caller, not shown)
# ->     -3360  AT_GID               (id of the caller, not shown)
# ->     -3344  AT_EGID              (id of the caller, not shown)
# ->     -3328  AT_SECURE            0
# ->     -3312  AT_RANDOM            -> [stack] end-3191
# ->     -3296  AT_HWCAP2            0x2
# ->     -3280  AT_EXECFN            -> [stack] end-27
# ->     -3264  AT_PLATFORM          -> [stack] end-3175
# ->     -3248  AT_RSEQ_FEATURE_SIZE 28
# ->     -3232  AT_RSEQ_ALIGN        32
# ->     -3216  AT_NULL              0
# -> env strings          2
# -> string area          62 B = end - argv[0], 1 pages
# -> setup_arg_pages      132 KiB = 1 x 4 KiB + 128 KiB
# -> argc at              end-3632, page-rounded 4 KiB
# -> local in main at     end-5588
# -> predicted size       132 KiB
# -> measured size        132 KiB
readelf -h /tmp/initial_stack | grep -E 'Entry|Start of program|Size of program|Number of program'
# ->   Entry point address:               0x4430
# ->   Start of program headers:          64 (bytes into file)
# ->   Size of program headers:           56 (bytes)
# ->   Number of program headers:         13
r=$(for i in $(seq 10); do env -i A=1 B=hello /tmp/initial_stack x y | awk '$1=="AT_PLATFORM"{g=$5} $1=="auxv[]"{p=$4} $1=="argc"&&$2=="address"{a=$6} /^measured/{s=$3} END{print "gap", g, "gap%16", g%16, "pad", p, "argc%16", a, "size", s}'; done)
echo "$r"
# -> gap 6882 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 1778 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 6034 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 4290 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 6018 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 6034 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 1010 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 3634 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 2034 gap%16 2 pad 9 argc%16 0 size 132
# -> gap 5618 gap%16 2 pad 9 argc%16 0 size 132
echo "$r" | sort -k2,2n | awk '{v[NR]=$2} END{print "runs", NR, "gap min", v[1], "median", (v[5]+v[6])/2, "max", v[NR]}'
# -> runs 10 gap min 1010 median 4954 max 6882
env -i /tmp/initial_stack summary
# -> env strings          0
# -> string area          54 B = end - argv[0], 1 pages
# -> setup_arg_pages      132 KiB = 1 x 4 KiB + 128 KiB
# -> argc at              end-7440, page-rounded 8 KiB
# -> local in main at     end-9396
# -> predicted size       132 KiB
# -> measured size        132 KiB
X=$(head -c 65536 /dev/zero | tr '\0' x)
env -i "V=$X" /tmp/initial_stack summary
# -> env strings          1
# -> string area          65593 B = end - argv[0], 17 pages
# -> setup_arg_pages      196 KiB = 17 x 4 KiB + 128 KiB
# -> argc at              end-67888, page-rounded 68 KiB
# -> local in main at     end-69844
# -> predicted size       196 KiB
# -> measured size        196 KiB
Y=$(head -c 1048576 /dev/zero | tr '\0' x)
env -i "V=$Y" /tmp/initial_stack summary; echo exit=$?
# -> bash: line 11: /usr/bin/env: Argument list too long
# -> exit=126
a=(); for i in $(seq 16); do a+=("V$i=$X"); done
env -i "${a[@]}" /tmp/initial_stack summary
# -> env strings          16
# -> string area          1048701 B = end - argv[0], 257 pages
# -> setup_arg_pages      1156 KiB = 257 x 4 KiB + 128 KiB
# -> argc at              end-1049456, page-rounded 1028 KiB
# -> local in main at     end-1051412
# -> predicted size       1156 KiB
# -> measured size        1156 KiB
env -i $(seq -f v%g= 20000) /tmp/initial_stack summary
# -> env strings          20000
# -> string area          148948 B = end - argv[0], 37 pages
# -> setup_arg_pages      276 KiB = 37 x 4 KiB + 128 KiB
# -> argc at              end-313680, page-rounded 308 KiB
# -> local in main at     end-315636
# -> predicted size       308 KiB
# -> measured size        316 KiB
for i in $(seq 6); do env -i $(seq -f v%g= 20000) /tmp/initial_stack summary | awk '/^argc at/{a=$3} /^local/{l=substr($5,5)} /^predicted/{p=$3} /^measured/{m=$3} END{print "argc", a, "predicted", p, "measured", m, "KiB, [stack] start", m*1024-l, "B below main local"}'; done
# -> argc end-309632, predicted 304 measured 312 KiB, [stack] start 7900 B below main local
# -> argc end-316032, predicted 312 measured 316 KiB, [stack] start 5596 B below main local
# -> argc end-309856, predicted 304 measured 312 KiB, [stack] start 7676 B below main local
# -> argc end-311216, predicted 304 measured 312 KiB, [stack] start 6316 B below main local
# -> argc end-317168, predicted 312 measured 316 KiB, [stack] start 4460 B below main local
# -> argc end-313536, predicted 308 measured 312 KiB, [stack] start 3996 B below main local
```

</details>

Đọc bảng từ trên xuống:

- **Chuỗi nằm sát đỉnh và liền nhau.** 8 byte 0 ở trên cùng, rồi tên file `/tmp/initial_stack` mà `AT_EXECFN` trỏ tới, rồi `B=hello` và `A=1`, rồi `y`, `x` và `argv[0]`. Các chuỗi xếp sát nhau, không căn lề.
- **Khoảng trống ngẫu nhiên** dài 3106 byte ở lần chạy này, và từ 1010 tới 6882 byte qua 10 lần chạy. Đây là bước lùi 0 tới 8191 byte của `arch_align_stack()`. Phần dư khi chia khoảng này cho 16 luôn là 2, vì `argv[0]` bắt đầu ở offset -62 còn điểm sau khi căn chia hết cho 16.
- **`x86_64` và 16 byte ngẫu nhiên** nằm ngay dưới khoảng trống. `AT_PLATFORM` và `AT_RANDOM` trỏ tới hai thứ này.
- **auxv có 23 mục 16 byte**, mục cuối là `AT_NULL`. Thứ tự đúng bằng thứ tự kernel ghi. `AT_SYSINFO_EHDR` bằng điểm đầu `[vdso]`. `AT_PHDR` là load bias của file thực thi cộng `0x40` (dòng `base + 0x40`), và `AT_ENTRY` là load bias cộng `0x4430`, đúng với `readelf -h`. Ba mục `AT_RANDOM`, `AT_EXECFN` và `AT_PLATFORM` trỏ vào chính các dòng ở trên. Bốn mục user ID và group ID được chương trình cố ý không in.
- **envp, argv và argc** liền nhau, argc ở thấp nhất và chia hết cho 16. 9 byte đệm giữa auxv và 16 byte ngẫu nhiên đến từ bước làm tròn này.
- **Biến local của `main()`** nằm thấp hơn argc 1956 byte: đó là frame của mã khởi động glibc và của `main()`.

Kích thước `[stack]` lúc đầu bằng số page chuỗi cộng 128 KiB:

- **Không có biến môi trường**: chuỗi dài 54 byte trong một page, `[stack]` 132 KiB.
- **Một biến 64 KiB**: chuỗi dài 65593 byte, 17 page, nên `[stack]` là 17 × 4 + 128 = 196 KiB.
- **Một biến 1 MiB** không qua được `execve()`: bash nhận `E2BIG` và in `Argument list too long`. Mỗi chuỗi bị giới hạn 128 KiB kể cả byte NUL ([binfmts.h dòng 9-16](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/binfmts.h#L9-L16)).
- **16 biến 64 KiB**, cùng 1 MiB nhưng chia nhỏ, thì qua được: 257 page chuỗi, `[stack]` 1156 KiB.
- **20000 biến ngắn**: chuỗi chỉ cần 37 page, nhưng 20000 con trỏ envp chiếm 160000 byte, nhiều hơn phần 128 KiB nới sẵn. `create_elf_tables()` nới `[stack]` tới page chứa argc, và mã khởi động còn chạm thêm một hai page bên dưới. Đo được 312 tới 316 KiB.

Sau `execve()`, `[stack]` chỉ lớn lên bằng page fault. Khi chương trình chạm một địa chỉ ngay dưới `[stack]`, kernel hạ điểm đầu của VMA xuống chỗ đó. `acct_stack_growth()` từ chối khi kích thước mới vượt `RLIMIT_STACK` ([mm/mmap.c dòng 1931-1943](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1931-L1943)). Bị từ chối thì page fault không có mapping nào để dùng, và kernel gửi SIGSEGV với `SEGV_MAPERR`. Stack đã nới không co lại khi hàm return. Cờ `VM_GROWSDOWN` nằm ở [mục 5 của vma.md](vma/vma.md#5-cờ-của-vma), còn cách page fault nới stack nằm ở [mục 6.1](vma/vma.md#61-tìm-vma-chứa-địa-chỉ).

Kernel còn giữ một khoảng trống 256 page, tức 1 MiB, giữa `[stack]` và mapping ngay bên dưới. Stack không được nới vào khoảng này ([mm/mmap.c dòng 2081-2092](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2081-L2092), [dòng 2159-2173](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2159-L2173)). Khoảng trống này, gọi là stack guard gap, có từ năm 2017. Commit đưa nó vào giải thích rằng guard page 4 KiB trước đó quá mỏng: glibc dùng `alloca()` tới 64 KiB, và một lời gọi hàm có thể nhảy qua guard page sang mapping khác ([commit 1be7107fbe18](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=1be7107fbe18eed3e319a6c3e83c78254b693acb)). Phía compiler, cờ `-fstack-clash-protection` buộc hàm có frame lớn chạm từng page khi hạ `%rsp`. GCC của Ubuntu bật cờ này mặc định ([Ubuntu ToolChain/CompilerFlags](https://github.com/ubuntu/wiki-archives/blob/cf4f80944139970d233c56418b4dda3c0ff4b2a3/UbuntuWiki/T/ToolChain-CompilerFlags.wiki#L125-L178)).

Chương trình dưới đây gọi đệ quy một hàm có frame 16 KiB cho tới khi dùng N MiB stack, rồi đo `[stack]` sau khi return. Lần chạy tràn stack có hai biến thể: handler SIGSEGV chạy trên một stack phụ cấp bằng `sigaltstack()` (`alt`), hoặc trên stack thường (`noalt`):

<details>
<summary>Code</summary>

```cpp
// The main thread recurses with 16 KiB frames until it is N MiB below main,
// returns, and prints the [stack] size from maps. A SIGSEGV handler reports
// an overflow: "alt" runs it on a sigaltstack, "noalt" on the normal stack.
// Ubuntu GCC enables -fstack-clash-protection, so each frame is probed page
// by page from the top. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra stack_grow.cpp -o /tmp/stack_grow
//   cd /tmp && ( ulimit -s 8192; env -i /tmp/stack_grow 4 alt )
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/resource.h>
#include <ucontext.h>
#include <unistd.h>

static unsigned long top;      // address of a local in main
static unsigned long target;   // bytes to use below top
static unsigned long lowest;   // lowest frame byte touched so far
static unsigned long first;    // frame address at depth 1
static unsigned long boundary; // [stack] end - RLIMIT_STACK
static char out[256];

// Async-signal-safe: open/read/write only, hand-written hex parsing.
static void stack_range(unsigned long *lo, unsigned long *hi) {
    static char buf[65536];
    int fd = open("/proc/self/maps", O_RDONLY);
    long n = 0, r;
    while ((r = read(fd, buf + n, sizeof buf - 1 - n)) > 0) n += r;
    close(fd);
    buf[n] = 0;
    char *line = strstr(buf, "[stack]");
    while (line > buf && line[-1] != '\n') line--;
    unsigned long *dst = lo;
    *lo = *hi = 0;
    for (char *p = line; *p != ' '; p++) {
        if (*p == '-') { dst = hi; continue; }
        *dst = *dst * 16 + (*p <= '9' ? *p - '0' : *p - 'a' + 10);
    }
}

static unsigned long stack_kib() {
    unsigned long lo, hi;
    stack_range(&lo, &hi);
    return (hi - lo) / 1024;
}

static long dive(long depth);

static void on_segv(int, siginfo_t *si, void *ctx) {
    unsigned long addr = (unsigned long)si->si_addr;
    const greg_t *reg = static_cast<ucontext_t *>(ctx)->uc_mcontext.gregs;
    int n = snprintf(out, sizeof out,
                     "SIGSEGV si_code      %d (%s)\n"
                     "si_addr - boundary   %ld B\n"
                     "si_addr - rsp        %ld B\n"
                     "faulting rip         dive+0x%lx\n"
                     "[stack] at fault     %lu KiB\n",
                     si->si_code, si->si_code == SEGV_MAPERR ? "SEGV_MAPERR" : "other",
                     (long)(addr - boundary), (long)(addr - reg[REG_RSP]),
                     (unsigned long)(reg[REG_RIP] - (long)dive), stack_kib());
    _exit(write(1, out, n) == n ? 1 : 2);
}

__attribute__((noinline)) static long dive(long depth) {
    volatile char frame[16384];
    for (unsigned long i = 0; i < sizeof frame; i += 4096) frame[i] = 1;
    unsigned long here = (unsigned long)frame;
    if (here < lowest) lowest = here;
    if (depth == 1) first = here;
    if (top - here >= target) return depth;
    long d = dive(depth + 1);
    frame[1] = 0;
    return d;
}

int main(int argc, char **argv) {
    volatile int local = 0;
    top = (unsigned long)&local;
    lowest = top;
    target = strtoul(argv[1], nullptr, 10) << 20;
    bool alt = argc > 2 && strcmp(argv[2], "alt") == 0;

    struct rlimit rl;
    getrlimit(RLIMIT_STACK, &rl);
    unsigned long lo, hi;
    stack_range(&lo, &hi);
    if (rl.rlim_cur == RLIM_INFINITY) {
        printf("RLIMIT_STACK         unlimited\n");
    } else {
        printf("RLIMIT_STACK         %lu KiB\n", rl.rlim_cur / 1024);
        boundary = hi - rl.rlim_cur;
    }
    printf("[stack] at start     %lu KiB\n", (hi - lo) / 1024);
    printf("main local at        end-%lu\n", hi - top);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    if (alt) {
        static char alt_stack[65536];
        stack_t ss = {alt_stack, 0, sizeof alt_stack};
        sigaltstack(&ss, nullptr);
        sa.sa_flags |= SA_ONSTACK;
    }
    sigaction(SIGSEGV, &sa, nullptr);
    printf("handler stack        %s\n", alt ? "sigaltstack 64 KiB" : "normal stack");
    printf("target               %lu KiB below main\n", target / 1024);
    fflush(stdout);

    long depth = dive(1);
    unsigned long pages = (hi - lowest + 4095) / 4096;
    printf("frames               %ld, %lu B apart\n", depth, (first - lowest) / (depth - 1));
    printf("lowest touched       end-%lu\n", hi - lowest);
    printf("predicted [stack]    %lu KiB (lowest touched, page-rounded)\n", pages * 4);
    printf("[stack] after return %lu KiB\n", stack_kib());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra stack_grow.cpp -o /tmp/stack_grow
cd /tmp && ( ulimit -s 8192; env -i /tmp/stack_grow 4 alt )
# -> RLIMIT_STACK         8192 KiB
# -> [stack] at start     132 KiB
# -> main local at        end-1404
# -> handler stack        sigaltstack 64 KiB
# -> target               4096 KiB below main
# -> frames               256, 16416 B apart
# -> lowest touched       end-4203904
# -> predicted [stack]    4108 KiB (lowest touched, page-rounded)
# -> [stack] after return 4108 KiB
( ulimit -s 8192; env -i /tmp/stack_grow 16 alt ); echo exit=$?
# -> RLIMIT_STACK         8192 KiB
# -> [stack] at start     132 KiB
# -> main local at        end-2828
# -> handler stack        sigaltstack 64 KiB
# -> target               16384 KiB below main
# -> SIGSEGV si_code      1 (SEGV_MAPERR)
# -> si_addr - boundary   -2776 B
# -> si_addr - rsp        0 B
# -> faulting rip         dive+0x13
# -> [stack] at fault     8192 KiB
# -> exit=1
objdump -d --no-show-raw-insn /tmp/stack_grow | awk '/<_ZL4divel>:/{n=8} n&&n--{$1=$1; print}'
# -> 0000000000001600 <_ZL4divel>:
# -> 1600: endbr64
# -> 1604: lea -0x4000(%rsp),%r11
# -> 160c: sub $0x1000,%rsp
# -> 1613: orq $0x0,(%rsp)
# -> 1618: cmp %r11,%rsp
# -> 161b: jne 160c <_ZL4divel+0xc>
# -> 161d: sub $0x18,%rsp
r=$(for i in $(seq 10); do ( ulimit -s 8192; env -i /tmp/stack_grow 16 alt ) | awk '/si_code/{c=$4} /boundary/{b=$4} /- rsp/{s=$4} /rip/{p=$3} /at fault/{f=$4} END{print "off", b, "off%16", (b%16+16)%16, c, "rsp", s, p, "fault", f}'; done)
echo "$r"
# -> off -3128 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -2472 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -808 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -936 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -3592 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -3832 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -1352 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -3624 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -2088 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
# -> off -1480 off%16 8 (SEGV_MAPERR) rsp 0 dive+0x13 fault 8192
echo "$r" | sort -k2,2n | awk '{v[NR]=$2} END{print "runs", NR, "off min", v[1], "median", (v[5]+v[6])/2, "max", v[NR]}'
# -> runs 10 off min -3832 median -2280 max -808
( ulimit -s 8192; env -i /tmp/stack_grow 16 noalt ); echo exit=$?
# -> RLIMIT_STACK         8192 KiB
# -> [stack] at start     132 KiB
# -> main local at        end-1036
# -> handler stack        normal stack
# -> target               16384 KiB below main
# -> bash: line 8: 374698 Segmentation fault      (core dumped) env -i /tmp/stack_grow 16 noalt
# -> exit=139
( ulimit -s 2048; env -i /tmp/stack_grow 1 alt )
# -> RLIMIT_STACK         2048 KiB
# -> [stack] at start     132 KiB
# -> main local at        end-6156
# -> handler stack        sigaltstack 64 KiB
# -> target               1024 KiB below main
# -> frames               64, 16416 B apart
# -> lowest touched       end-1056784
# -> predicted [stack]    1036 KiB (lowest touched, page-rounded)
# -> [stack] after return 1036 KiB
( ulimit -s unlimited; env -i /tmp/stack_grow 16 alt )
# -> RLIMIT_STACK         unlimited
# -> [stack] at start     132 KiB
# -> main local at        end-3068
# -> handler stack        sigaltstack 64 KiB
# -> target               16384 KiB below main
# -> frames               1023, 16416 B apart
# -> lowest touched       end-16796640
# -> predicted [stack]    16404 KiB (lowest touched, page-rounded)
# -> [stack] after return 16404 KiB
```

</details>

Từng trường hợp:

- **4 MiB với `ulimit -s 8192`**: 256 frame, mỗi frame cách nhau 16416 byte. Con số này là 16384 byte mảng local (`lea -0x4000(%rsp)`), cộng 24 byte của `sub $0x18,%rsp`, cộng 8 byte địa chỉ trả về mà `call` đẩy. Địa chỉ thấp nhất được chạm cách cuối `[stack]` 4203904 byte, làm tròn page là 4108 KiB. Sau khi mọi hàm return, `[stack]` vẫn là 4108 KiB.
- **16 MiB với `alt`**: SIGSEGV với `SEGV_MAPERR`, lúc `[stack]` dài đúng 8192 KiB, bằng `RLIMIT_STACK`. Gọi mốc giới hạn là cuối `[stack]` trừ `RLIMIT_STACK`. Qua 10 lần chạy, `si_addr` thấp hơn mốc này từ 808 tới 3832 byte, trung vị 2280 byte. Lệnh gây lỗi là `orq $0x0,(%rsp)` ở `dive+0x13`: lệnh dò stack mà `-fstack-clash-protection` chèn vào, hạ `%rsp` mỗi lần một page rồi chạm page đó. Vì vậy `si_addr` luôn bằng `%rsp`. Mỗi lần dò hạ đúng 4096 byte, nên lần dò đầu tiên vượt mốc rơi vào page ngay dưới mốc, và `si_addr` luôn cách mốc dưới 4096 byte. Vị trí trong page đó đổi theo độ dời ngẫu nhiên của đỉnh stack (mục 4.1). Cột `off%16` luôn là 8: lúc vào hàm, `%rsp` đồng dư 8 theo modulo 16 vì `call` vừa đẩy 8 byte, mỗi lần dò trừ một bội của 16, còn mốc là bội của page.
- **16 MiB với `noalt`**: handler không chạy, và process chết bởi SIGSEGV với mã thoát 139. Kernel phải đặt frame của signal lên stack trước khi chạy handler. Stack đã đầy, nên kernel không đặt được và giết process ([sigaltstack(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/sigaltstack.2.html)). Muốn bắt tràn stack, handler phải chạy trên stack phụ.
- **`ulimit -s 2048`**: 1 MiB dùng được, `[stack]` thành 1036 KiB.
- **`ulimit -s unlimited`**: 16 MiB dùng được, `[stack]` thành 16404 KiB. Không giới hạn thì stack chỉ dừng khi chạm stack guard gap của mapping bên dưới.

Kích thước stack còn quyết định tổng dung lượng tham số và biến môi trường mà `execve()` nhận. `bprm_stack_limits()` tính giới hạn như sau, với argc và envc là số tham số và số biến môi trường ([exec.c dòng 478-516](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L478-L516)):

$$
\text{limit} = \max\left(\min\left(\tfrac{\texttt{RLIMIT\_STACK}}{4},\ 6\ \text{MiB}\right),\ 128\ \text{KiB}\right) - 8\,(\text{argc} + \text{envc})
$$

Tổng số byte của mọi chuỗi, kể cả byte NUL và tên file, không được vượt limit. 6 MiB là ba phần tư của `_STK_LIM`, mức stack mặc định 8 MiB của kernel ([resource.h dòng 66](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/resource.h#L66)). Chương trình dưới đây tìm tổng lớn nhất mà `execve("/bin/true")` còn nhận, bằng tìm kiếm nhị phân, ở năm mức `ulimit -s`:

<details>
<summary>Code</summary>

```cpp
// Finds the largest total size of argument strings that execve("/bin/true")
// accepts (empty environment), by binary search over fork + execve, and
// compares it with the kernel rule in bprm_stack_limits(). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra arg_max.cpp -o /tmp/arg_max
//   cd /tmp && ( ulimit -s 8192; env -i /tmp/arg_max )
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static const char *path = "/bin/true";
static const unsigned long max_strlen = 32 * 4096; // MAX_ARG_STRLEN
static const unsigned long chunk = max_strlen - 1;  // chars per argument

static unsigned long n_args(unsigned long t) { return (t + chunk - 1) / chunk; }

// Bytes the kernel counts: "/bin/true" + NUL (10), "true" + NUL (5), the t
// chars, one NUL per argument, one pointer per argv entry (argc = 1 + k).
static unsigned long counted(unsigned long t) {
    unsigned long k = n_args(t);
    return 10 + 5 + t + k + (1 + k) * 8;
}

// 0 = execve ran /bin/true, E2BIG or another errno from the child.
static int try_exec(const std::vector<unsigned long> &lens) {
    std::vector<std::string> args;
    for (unsigned long n : lens) args.push_back(std::string(n, 'x'));
    std::vector<char *> argv{const_cast<char *>("true")};
    for (std::string &a : args) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    char *envp[] = {nullptr};
    pid_t pid = fork();
    if (pid == 0) {
        execve(path, argv.data(), envp);
        _exit(errno);
    }
    int st;
    waitpid(pid, &st, 0);
    return WEXITSTATUS(st);
}

static int try_total(unsigned long t) {
    std::vector<unsigned long> lens;
    for (unsigned long left = t; left; left -= std::min(left, chunk))
        lens.push_back(std::min(left, chunk));
    return try_exec(lens);
}

static const char *result(int r) { return r == 0 ? "ok" : r == E2BIG ? "E2BIG" : "other"; }

int main() {
    struct rlimit rl;
    getrlimit(RLIMIT_STACK, &rl);
    // bprm_stack_limits(): max(min(_STK_LIM / 4 * 3, rlim / 4), ARG_MAX)
    unsigned long limit = std::min(6UL << 20, rl.rlim_cur / 4);
    limit = std::max(limit, 131072UL);

    // Largest t with counted(t) <= limit, then the same search with execve.
    unsigned long lo = 0, hi = 16UL << 20;
    while (hi - lo > 1) {
        unsigned long mid = (lo + hi) / 2;
        (counted(mid) <= limit ? lo : hi) = mid;
    }
    unsigned long predicted = lo;

    lo = 0, hi = 16UL << 20;
    while (hi - lo > 1) {
        unsigned long mid = (lo + hi) / 2;
        (try_total(mid) == 0 ? lo : hi) = mid;
    }
    unsigned long measured = lo;

    if (rl.rlim_cur == RLIM_INFINITY)
        printf("RLIMIT_STACK          unlimited\n");
    else
        printf("RLIMIT_STACK          %lu KiB\n", rl.rlim_cur / 1024);
    printf("sysconf(_SC_ARG_MAX)  %ld B\n", sysconf(_SC_ARG_MAX));
    printf("kernel limit          %lu B\n", limit);
    printf("predicted max chars   %lu B, argc %lu\n", predicted, 1 + n_args(predicted));
    printf("measured max chars    %lu B, +1 -> %s\n", measured, result(try_total(measured + 1)));
    printf("counted at max        %lu B = 15 + %lu + %lu NUL + %lu pointer B\n",
           counted(measured), measured, n_args(measured), (1 + n_args(measured)) * 8);
    printf("one arg %lu chars  %s\n", chunk, result(try_exec({chunk})));
    printf("one arg %lu chars  %s\n", max_strlen, result(try_exec({max_strlen})));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra arg_max.cpp -o /tmp/arg_max
cd /tmp && for s in 8192 16384 65536 unlimited 256; do ( ulimit -s $s; env -i /tmp/arg_max ); done
# -> RLIMIT_STACK          8192 KiB
# -> sysconf(_SC_ARG_MAX)  2097152 B
# -> kernel limit          2097152 B
# -> predicted max chars   2096985 B, argc 17
# -> measured max chars    2096985 B, +1 -> E2BIG
# -> counted at max        2097152 B = 15 + 2096985 + 16 NUL + 136 pointer B
# -> one arg 131071 chars  ok
# -> one arg 131072 chars  E2BIG
# -> RLIMIT_STACK          16384 KiB
# -> sysconf(_SC_ARG_MAX)  4194304 B
# -> kernel limit          4194304 B
# -> predicted max chars   4193993 B, argc 33
# -> measured max chars    4193993 B, +1 -> E2BIG
# -> counted at max        4194304 B = 15 + 4193993 + 32 NUL + 264 pointer B
# -> one arg 131071 chars  ok
# -> one arg 131072 chars  E2BIG
# -> RLIMIT_STACK          65536 KiB
# -> sysconf(_SC_ARG_MAX)  6291456 B
# -> kernel limit          6291456 B
# -> predicted max chars   6291001 B, argc 49
# -> measured max chars    6291001 B, +1 -> E2BIG
# -> counted at max        6291456 B = 15 + 6291001 + 48 NUL + 392 pointer B
# -> one arg 131071 chars  ok
# -> one arg 131072 chars  E2BIG
# -> RLIMIT_STACK          unlimited
# -> sysconf(_SC_ARG_MAX)  6291456 B
# -> kernel limit          6291456 B
# -> predicted max chars   6291001 B, argc 49
# -> measured max chars    6291001 B, +1 -> E2BIG
# -> counted at max        6291456 B = 15 + 6291001 + 48 NUL + 392 pointer B
# -> one arg 131071 chars  ok
# -> one arg 131072 chars  E2BIG
# -> RLIMIT_STACK          256 KiB
# -> sysconf(_SC_ARG_MAX)  131072 B
# -> kernel limit          131072 B
# -> predicted max chars   131040 B, argc 2
# -> measured max chars    131040 B, +1 -> E2BIG
# -> counted at max        131072 B = 15 + 131040 + 1 NUL + 16 pointer B
# -> one arg 131071 chars  E2BIG
# -> one arg 131072 chars  E2BIG
```

</details>

Số đo khớp tới từng byte với dự đoán ở cả năm mức. Với 8 MiB, giới hạn là 2 MiB. Với 16 MiB là 4 MiB. Với 64 MiB và không giới hạn đều là 6 MiB, do mức trần. Với 256 KiB là 128 KiB, do mức sàn. Dòng `counted at max` tách tổng ra: 15 byte cho `/bin/true` và `true`, các ký tự tham số, một byte NUL mỗi tham số, và 8 byte mỗi con trỏ. `sysconf(_SC_ARG_MAX)` của glibc cho đúng các giới hạn này, vì nó dùng cùng mức trần 6 MiB ([sysconf.c dòng 32-38](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/sysconf.c#L32-L38), [dòng 56-67](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/sysconf.c#L56-L67)). Một tham số 131071 ký tự qua được, 131072 ký tự thì `E2BIG`, vì giới hạn mỗi chuỗi tính cả byte NUL. Với `ulimit -s 256`, cả tham số 131071 ký tự cũng bị từ chối, vì tổng đã vượt 128 KiB.

### 6.2. Stack của thread khác

`pthread_create()` cấp stack bằng `allocate_stack()` của glibc, theo các bước sau:

1. **Kích thước.** Lấy `stacksize` trong attribute, hoặc mặc định của process. Mặc định được tính một lần lúc chương trình khởi động, bằng `RLIMIT_STACK` làm tròn lên page. `RLIMIT_STACK` không giới hạn thì mặc định là 2 MiB ([pthread_early_init.h dòng 27-54](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread_early_init.h#L27-L54), [pthreaddef.h dòng 18-22](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/pthreaddef.h#L18-L22)).
2. **Guard page.** Cộng thêm `guardsize`, mặc định một page, vào kích thước ([allocatestack.c dòng 347-354](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L347-L354)).
3. **Dùng lại.** Nếu cache có một stack cũ vừa cỡ thì lấy nó. Không thì `mmap()` cả khối với `PROT_NONE` và `MAP_STACK`, rồi `mprotect()` mở quyền đọc ghi cho mọi thứ trừ guard page ở đầu thấp ([allocatestack.c dòng 362-397](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L362-L397), [dòng 149-158](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L149-L158)).
4. **TCB và TLS.** Đặt `struct pthread` ở đỉnh khối, và vùng TLS tĩnh ngay dưới nó. Thread bắt đầu chạy với `%rsp` ở ngay dưới vùng TLS.
5. **Sau khi join.** Stack vào một cache tối đa 40 MiB thay vì bị `munmap()` ([nptl-stack.c dòng 23](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/nptl-stack.c#L23)).

Chương trình dưới đây có sáu chế độ, mỗi chế độ kiểm một bước trên:

<details>
<summary>Code</summary>

```cpp
// Where glibc puts a thread's stack: mapping, guard, struct pthread, size
// rules, overflow signal and the stack cache. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
//   /tmp/thread_stack layout|size|setrlimit|attr|overflow|cache
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct map_line {
    uintptr_t lo = 0, hi = 0;
    char perms[5] = "";
    char text[128] = "";
};

// Find the /proc/self/maps line that contains addr.
static bool find_map(uintptr_t addr, map_line* out) {
    FILE* f = fopen("/proc/self/maps", "r");
    char line[512];
    bool found = false;
    while (!found && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        char perms[5];
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, perms) != 3) continue;
        if (addr < lo || addr >= hi) continue;
        out->lo = lo;
        out->hi = hi;
        memcpy(out->perms, perms, 5);
        line[strcspn(line, "\n")] = 0;
        // anonymous lines end with "00:00 0" plus padding
        size_t n = strlen(line);
        while (n && line[n - 1] == ' ') line[--n] = 0;
        snprintf(out->text, sizeof out->text, "%s", line);
        found = true;
    }
    fclose(f);
    return found;
}

static unsigned long kib(uintptr_t n) { return n / 1024; }

// What a thread sees of itself. Main reads maps while the thread waits.
struct report {
    uintptr_t attr_lo, attr_size, attr_guard;
    uintptr_t local, self, tls;
};

static thread_local int tls_var;
static pthread_barrier_t bar;

static void* probe_fn(void* arg) {
    report* r = static_cast<report*>(arg);
    volatile int local = 0;
    pthread_attr_t a;
    pthread_getattr_np(pthread_self(), &a);
    void* lo;
    size_t size, guard;
    pthread_attr_getstack(&a, &lo, &size);
    pthread_attr_getguardsize(&a, &guard);
    pthread_attr_destroy(&a);
    tls_var = local;
    r->attr_lo = (uintptr_t)lo;
    r->attr_size = size;
    r->attr_guard = guard;
    r->local = (uintptr_t)&local;
    r->self = (uintptr_t)pthread_self();
    r->tls = (uintptr_t)&tls_var;
    pthread_barrier_wait(&bar);  // report ready
    pthread_barrier_wait(&bar);  // main is done looking
    return nullptr;
}

// Start a thread, let it fill r, call fn while it is alive, then join.
template <class F>
static void with_thread(pthread_attr_t* attr, report* r, F fn) {
    pthread_t t;
    pthread_barrier_init(&bar, nullptr, 2);
    pthread_create(&t, attr, probe_fn, r);
    pthread_barrier_wait(&bar);
    fn();
    pthread_barrier_wait(&bar);
    pthread_join(t, nullptr);
    pthread_barrier_destroy(&bar);
}

// One line: guard mapping and stack mapping of a thread, plus its attr.
static void print_sizes(const char* label, pthread_attr_t* attr) {
    report r{};
    with_thread(attr, &r, [&] {
        map_line s, g;
        find_map(r.local, &s);
        bool has_guard = find_map(s.lo - 1, &g) && strcmp(g.perms, "---p") == 0;
        printf("%-10s stack %s %6lu KiB  below %s %5lu KiB  attr size %6lu KiB guard %3lu KiB\n",
               label, s.perms, kib(s.hi - s.lo), has_guard ? g.perms : "none",
               has_guard ? kib(g.hi - g.lo) : 0UL, kib(r.attr_size), kib(r.attr_guard));
    });
}

static void mode_layout() {
    report r{};
    with_thread(nullptr, &r, [&] {
        map_line s, g;
        find_map(r.local, &s);
        find_map(s.lo - 1, &g);
        uintptr_t top = s.hi;
        printf("guard  %s  %5lu KiB\n", g.text, kib(g.hi - g.lo));
        printf("stack  %s  %5lu KiB\n", s.text, kib(s.hi - s.lo));
        printf("attr stackaddr - guard end   %ld\n", (long)(r.attr_lo - g.hi));
        printf("attr stacksize               %lu KiB\n", kib(r.attr_size));
        printf("attr guardsize               %lu KiB\n", kib(r.attr_guard));
        printf("top - pthread_self()         %lu bytes\n", (unsigned long)(top - r.self));
        printf("top - &tls_var               %lu bytes\n", (unsigned long)(top - r.tls));
        printf("top - &local                 %lu bytes\n", (unsigned long)(top - r.local));
        printf("&local - guard end           %lu bytes\n", (unsigned long)(r.local - g.hi));
    });
}

static void print_default(const char* label) {
    struct rlimit rl;
    getrlimit(RLIMIT_STACK, &rl);
    pthread_attr_t d;
    pthread_getattr_default_np(&d);
    size_t ds;
    pthread_attr_getstacksize(&d, &ds);
    pthread_attr_destroy(&d);
    if (rl.rlim_cur == RLIM_INFINITY)
        printf("%-10s rlimit soft unlimited  default attr %6lu KiB\n", label, kib(ds));
    else
        printf("%-10s rlimit soft %6lu KiB  default attr %6lu KiB\n", label,
               kib(rl.rlim_cur), kib(ds));
}

static void mode_size() {
    print_default("start");
    print_sizes("thread", nullptr);
}

static void mode_setrlimit() {
    print_default("start");
    struct rlimit rl;
    getrlimit(RLIMIT_STACK, &rl);
    rl.rlim_cur = 16 << 20;
    if (setrlimit(RLIMIT_STACK, &rl) != 0) perror("setrlimit");
    print_default("after set");
    print_sizes("thread", nullptr);
}

static void mode_attr() {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setguardsize(&a, 64 << 10);
    print_sizes("guard 64K", &a);
    pthread_attr_destroy(&a);

    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 32 << 20);
    print_sizes("32 MiB", &a);
    pthread_attr_destroy(&a);

    size_t len = 1 << 20;
    void* buf = mmap(nullptr, len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    pthread_attr_init(&a);
    pthread_attr_setstack(&a, buf, len);
    print_sizes("user 1 MiB", &a);
    pthread_attr_destroy(&a);
    munmap(buf, len);
}

// Overflow: recurse until the stack runs out; the handler runs on an
// alternate stack and jumps back.
static sigjmp_buf jump;
static volatile uintptr_t fault_addr;
static volatile int fault_code;
static volatile long depth;
static volatile uintptr_t first_frame, last_frame;

static void on_segv(int, siginfo_t* si, void*) {
    fault_addr = (uintptr_t)si->si_addr;
    fault_code = si->si_code;
    siglongjmp(jump, 1);
}

__attribute__((noinline)) static long recurse(long n) {
    volatile char frame[256];
    last_frame = (uintptr_t)frame;
    if (n == 0) first_frame = last_frame;
    depth = n;
    frame[0] = (char)n;
    return recurse(n + 1) + frame[0];
}

static char alt_thread[64 << 10], alt_main[64 << 10];

static void arm_altstack(char* alt, size_t len) {
    stack_t ss{};
    ss.ss_sp = alt;
    ss.ss_size = len;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr);
}

static const char* code_name(int c) {
    if (c == SEGV_MAPERR) return "SEGV_MAPERR";
    if (c == SEGV_ACCERR) return "SEGV_ACCERR";
    return "other";
}

static uintptr_t guard_lo, guard_hi;

static void* overflow_fn(void*) {
    pthread_attr_t a;
    pthread_getattr_np(pthread_self(), &a);
    void* lo;
    size_t size, guard;
    pthread_attr_getstack(&a, &lo, &size);
    pthread_attr_getguardsize(&a, &guard);
    pthread_attr_destroy(&a);
    guard_hi = (uintptr_t)lo;
    guard_lo = guard_hi - guard;
    arm_altstack(alt_thread, sizeof alt_thread);
    if (sigsetjmp(jump, 1) == 0) recurse(0);
    return nullptr;
}

static void mode_overflow() {
    pthread_t t;
    pthread_create(&t, nullptr, overflow_fn, nullptr);
    pthread_join(t, nullptr);
    map_line m;
    bool mapped = find_map(fault_addr, &m);
    printf("thread  si_code %d %s  in %s  si_addr - guard start %ld\n",
           fault_code, code_name(fault_code), mapped ? m.perms : "no mapping",
           (long)(fault_addr - guard_lo));
    printf("thread  frames %ld  stride %ld bytes  si_addr - deepest frame %ld\n",
           depth + 1, (long)(first_frame - last_frame) / depth,
           (long)(fault_addr - last_frame));

    arm_altstack(alt_main, sizeof alt_main);
    if (sigsetjmp(jump, 1) == 0) recurse(0);
    mapped = find_map(fault_addr, &m);
    printf("main    si_code %d %s  in %s\n", fault_code, code_name(fault_code),
           mapped ? m.perms : "no mapping");
}

// Stack cache: a joined thread's stack stays mapped and is reused.
static void* hold_fn(void* arg) {
    report* r = static_cast<report*>(arg);
    volatile int local = 0;
    r->local = (uintptr_t)&local;
    pthread_barrier_wait(&bar);  // all started
    pthread_barrier_wait(&bar);  // main is done looking
    return nullptr;
}

static void mode_cache() {
    report a{}, b{};
    map_line ma, mb;
    with_thread(nullptr, &a, [&] { find_map(a.local, &ma); });
    map_line after;
    bool still = find_map(ma.lo, &after) && after.lo == ma.lo && after.hi == ma.hi;
    with_thread(nullptr, &b, [&] { find_map(b.local, &mb); });
    printf("A stack     %lx-%lx\n", (unsigned long)ma.lo, (unsigned long)ma.hi);
    printf("A joined    %s\n", still ? "still mapped" : "unmapped");
    printf("B stack     %lx-%lx  %s\n", (unsigned long)mb.lo, (unsigned long)mb.hi,
           mb.lo == ma.lo ? "same as A" : "new");

    const int n = 6;
    pthread_t t[n];
    report r[n] = {};
    map_line m[n];
    pthread_barrier_init(&bar, nullptr, n + 1);
    for (int i = 0; i < n; i++) pthread_create(&t[i], nullptr, hold_fn, &r[i]);
    pthread_barrier_wait(&bar);
    for (int i = 0; i < n; i++) find_map(r[i].local, &m[i]);
    pthread_barrier_wait(&bar);
    map_line g;
    find_map(m[0].lo - 1, &g);
    uintptr_t block = m[0].hi - g.lo;
    printf("block       %lu KiB  cache max 40960 KiB  fits %lu\n", kib(block),
           (40UL << 20) / block);
    for (int i = 0; i < n; i++) pthread_join(t[i], nullptr);
    pthread_barrier_destroy(&bar);
    for (int i = 0; i < n; i++) {
        map_line x;
        bool kept = find_map(m[i].lo, &x) && x.lo == m[i].lo && x.hi == m[i].hi;
        printf("T%d          %s%s\n", i + 1, kept ? "still mapped" : "unmapped",
               m[i].lo == ma.lo ? "  (was A's)" : "");
    }
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const char* mode = argc > 1 ? argv[1] : "layout";
    if (!strcmp(mode, "layout")) mode_layout();
    else if (!strcmp(mode, "size")) mode_size();
    else if (!strcmp(mode, "setrlimit")) mode_setrlimit();
    else if (!strcmp(mode, "attr")) mode_attr();
    else if (!strcmp(mode, "overflow")) mode_overflow();
    else if (!strcmp(mode, "cache")) mode_cache();
    else return 1;
    return 0;
}
```

</details>

Chế độ `layout` in stack của một thread mặc định, cùng các system call tạo ra nó:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
strace -f -o /tmp/ts.strace -e trace=mmap,mprotect,munmap,clone3 /tmp/thread_stack layout
# -> guard  70a929200000-70a929201000 ---p 00000000 00:00 0      4 KiB
# -> stack  70a929201000-70a929a01000 rw-p 00000000 00:00 0   8192 KiB
# -> attr stackaddr - guard end   0
# -> attr stacksize               8192 KiB
# -> attr guardsize               4 KiB
# -> top - pthread_self()         2496 bytes
# -> top - &tls_var               2500 bytes
# -> top - &local                 4636 bytes
# -> &local - guard end           8383972 bytes
grep -A2 MAP_STACK /tmp/ts.strace | sed -E 's/^[0-9]+ +//; s/flags=[^,]*, //; s/child_tid=.*exit_signal=0, //'
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x70a929200000
# -> mprotect(0x70a929201000, 8388608, PROT_READ|PROT_WRITE) = 0
# -> clone3({stack=0x70a929200000, stack_size=0x7fff00, tls=0x70a929a00640} => {parent_tid=[355999]}, 88) = 355999
```

</details>

Chế độ `size` đổi `ulimit -s`, còn `setrlimit` đổi `RLIMIT_STACK` từ bên trong chương trình sau khi đã chạy:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
for s in 8192 2048 unlimited 1001; do echo "ulimit -s $s"; ( ulimit -s $s; /tmp/thread_stack size ); done
# -> ulimit -s 8192
# -> start      rlimit soft   8192 KiB  default attr   8192 KiB
# -> thread     stack rw-p   8192 KiB  below ---p     4 KiB  attr size   8192 KiB guard   4 KiB
# -> ulimit -s 2048
# -> start      rlimit soft   2048 KiB  default attr   2048 KiB
# -> thread     stack rw-p   2048 KiB  below ---p     4 KiB  attr size   2048 KiB guard   4 KiB
# -> ulimit -s unlimited
# -> start      rlimit soft unlimited  default attr   2048 KiB
# -> thread     stack rw-p   2048 KiB  below ---p     4 KiB  attr size   2048 KiB guard   4 KiB
# -> ulimit -s 1001
# -> start      rlimit soft   1001 KiB  default attr   1004 KiB
# -> thread     stack rw-p   1004 KiB  below ---p     4 KiB  attr size   1004 KiB guard   4 KiB
/tmp/thread_stack setrlimit
# -> start      rlimit soft   8192 KiB  default attr   8192 KiB
# -> after set  rlimit soft  16384 KiB  default attr   8192 KiB
# -> thread     stack rw-p   8192 KiB  below ---p     4 KiB  attr size   8192 KiB guard   4 KiB
```

</details>

Chế độ `attr` đặt guard page 64 KiB, stack 32 MiB, và một stack 1 MiB do chương trình tự cấp:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
strace -f -o /tmp/ts.strace -e trace=mmap,clone3 /tmp/thread_stack attr
# -> guard 64K  stack rw-p   8192 KiB  below ---p    64 KiB  attr size   8192 KiB guard  64 KiB
# -> 32 MiB     stack rw-p  32768 KiB  below ---p     4 KiB  attr size  32768 KiB guard   4 KiB
# -> user 1 MiB stack rw-p   1024 KiB  below none     0 KiB  attr size   1024 KiB guard   0 KiB
grep -E 'MAP_STACK|clone3' /tmp/ts.strace | sed -E 's/^[0-9]+ +//; s/flags=[^,]*, //; s/child_tid=.*exit_signal=0, //'
# -> mmap(NULL, 8454144, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x701cdb800000
# -> clone3({stack=0x701cdb800000, stack_size=0x80ef00, tls=0x701cdc00f640} => {parent_tid=[356021]}, 88) = 356021
# -> mmap(NULL, 33558528, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x701cd9600000
# -> clone3({stack=0x701cd9600000, stack_size=0x1ffff00, tls=0x701cdb600640} => {parent_tid=[356022]}, 88) = 356022
# -> mmap(NULL, 1048576, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x701cdbf6d000
# -> clone3({stack=0x701cdbf6d000, stack_size=0xfef00, tls=0x701cdc06c640} => {parent_tid=[356023]}, 88) = 356023
```

</details>

Chế độ `overflow` cho một thread và main thread cùng tràn stack, 5 lần chạy:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
for i in 1 2 3 4 5; do /tmp/thread_stack overflow; done | sort | uniq -c
# ->       5 main    si_code 1 SEGV_MAPERR  in no mapping
# ->       5 thread  frames 29111  stride 288 bytes  si_addr - deepest frame 0
# ->       5 thread  si_code 2 SEGV_ACCERR  in ---p  si_addr - guard start 3920
```

</details>

Chế độ `cache` join một thread rồi tạo thread mới, sau đó chạy 6 thread cùng lúc rồi join lần lượt:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread thread_stack.cpp -o /tmp/thread_stack
strace -f -o /tmp/ts.strace -e trace=mmap,munmap /tmp/thread_stack cache
# -> A stack     74c9fd001000-74c9fd801000
# -> A joined    still mapped
# -> B stack     74c9fd001000-74c9fd801000  same as A
# -> block       8196 KiB  cache max 40960 KiB  fits 4
# -> T1          unmapped  (was A's)
# -> T2          unmapped
# -> T3          still mapped
# -> T4          still mapped
# -> T5          still mapped
# -> T6          still mapped
grep ', 8392704' /tmp/ts.strace | sed -E 's/^[0-9]+ +//'
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9fd000000
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9fc600000
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9f7600000
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9f6c00000
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9f6200000
# -> mmap(NULL, 8392704, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_STACK, -1, 0) = 0x74c9f5800000
# -> munmap(0x74c9fd000000, 8392704)  = 0
# -> munmap(0x74c9fc600000, 8392704)  = 0
```

</details>

Hai lệnh cuối lấy kích thước `struct pthread` từ debug info của libc, và frame của hàm đệ quy trong chế độ `overflow`:

<details>
<summary>Output</summary>

```bash
gdb -batch -nx -ex 'p sizeof(struct pthread)' /lib/x86_64-linux-gnu/libc.so.6
# -> $1 = 2496
```

</details>

<details>
<summary>Output</summary>

```bash
objdump -d --no-show-raw-insn -C /tmp/thread_stack | grep -A13 '<recurse(long) \[clone .isra.0\]>:' | expand
# -> 00000000000026c0 <recurse(long) [clone .isra.0]>:
# ->     26c0:       sub    $0x118,%rsp
# ->     26c7:       mov    %fs:0x28,%rax
# ->     26d0:       mov    %rax,0x108(%rsp)
# ->     26d8:       mov    %rsp,%rax
# ->     26db:       mov    %rax,0x2297e(%rip)        # 25060 <last_frame>
# ->     26e2:       test   %rdi,%rdi
# ->     26e5:       jne    26f5 <recurse(long) [clone .isra.0]+0x35>
# ->     26e7:       mov    0x22972(%rip),%rax        # 25060 <last_frame>
# ->     26ee:       mov    %rax,0x22973(%rip)        # 25068 <first_frame>
# ->     26f5:       mov    %rdi,0x22974(%rip)        # 25070 <depth>
# ->     26fc:       mov    %dil,(%rsp)
# ->     2700:       add    $0x1,%rdi
# ->     2704:       call   26c0 <recurse(long) [clone .isra.0]>
```

</details>

Những gì các output trên cho thấy:

- **Một khối 8 MiB cộng 4 KiB.** `mmap()` 8392704 byte với `PROT_NONE`, rồi `mprotect()` 8388608 byte bắt đầu ở page thứ hai: guard page ở đầu thấp, đúng như maps in.
- **Stack dùng được ít hơn 8 MiB đúng 4352 byte.** `clone3()` nhận `stack_size` `0x7fff00`, tức khối dài 8392704 byte trừ 4352 byte ở đỉnh. Trong 4352 byte đó, 2496 byte là `struct pthread` (lệnh gdb in đúng `sizeof`). 1856 byte còn lại là vùng TLS tĩnh: TLS của chương trình và các thư viện, cộng một phần dự trữ cho thư viện nạp sau bằng `dlopen()` ([dl-tls.c dòng 305-308](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c#L305-L308)). Trừ thêm guard page, thread dùng được 8384256 byte. `pthread_getattr_np()` vẫn báo 8192 KiB, vì nó tính cả phần ở đỉnh.
- **Mặc định theo `ulimit -s` lúc khởi động.** 8192 cho 8 MiB, 2048 cho 2 MiB, `unlimited` cho 2 MiB, 1001 KiB làm tròn lên 1004 KiB. Đổi `RLIMIT_STACK` sau khi chương trình đã chạy không ảnh hưởng thread mới.
- **Guard page cộng thêm, không trừ vào kích thước.** Guard 64 KiB cho `mmap()` 8454144 byte, tức 8 MiB cộng 64 KiB, và stack vẫn là 8192 KiB. Phần BUGS của [pthread_attr_setguardsize(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_attr_setguardsize.3.html) nói guard nằm trong kích thước stack, không còn đúng với glibc 2.35. Stack 32 MiB cho `mmap()` 33558528 byte. Stack do chương trình tự cấp không có guard page, và glibc không gọi `mmap()` nào.
- **Tràn stack của thread là `SEGV_ACCERR`, của main thread là `SEGV_MAPERR`.** Guard page của thread là một mapping thật nhưng không có quyền, nên kernel báo lỗi quyền. Dưới `[stack]` của main thread thì không có mapping nào. `si_addr` nằm trong guard page, cách đầu guard page 3920 byte, giống nhau ở cả 5 lần chạy: thread chạy 29111 frame, mỗi frame 288 byte, rồi lệnh ghi vào frame cuối chạm guard page. 288 byte là 280 byte của `sub $0x118,%rsp` cộng 8 byte địa chỉ trả về. Khối `mmap()` của stack nằm ở địa chỉ ngẫu nhiên, nhưng bên trong khối không có phần ngẫu nhiên nào, nên khoảng cách từ đỉnh stack tới guard page lần nào cũng như nhau.
- **Stack được dùng lại.** Thread B nhận đúng địa chỉ stack của thread A đã join. Cache 40 MiB chứa được 4 khối mặc định 8196 KiB. Join tới thread thứ 5 và thứ 6 thì glibc `munmap()` hai khối cũ nhất.

Thread cần stack lớn, như hàm đệ quy sâu hay mảng local lớn, nên đặt kích thước tường minh thay vì dựa vào `ulimit -s`. `std::thread` không có tham số này, nên phải dùng pthread:

```cpp
pthread_attr_t attr;
pthread_attr_init(&attr);
pthread_attr_setstacksize(&attr, 32 << 20); // 32 MiB for this thread only
pthread_t tid;
pthread_create(&tid, &attr, worker, nullptr);
pthread_attr_destroy(&attr);
```

Một hệ quả của bước 1: `ulimit -s unlimited` làm stack của mọi thread nhỏ đi, từ 8 MiB còn 2 MiB, đồng thời đẩy cả vùng mmap xuống dưới file thực thi (mục 4.1).

## 7. `[vvar]`, `[vdso]` và `[vsyscall]`

Ba vùng này do kernel tự map vào mọi process. Chúng có chung một mục đích: cho vài system call rất hay được gọi, như đọc đồng hồ, chạy mà không phải vào kernel.

### 7.1. vDSO và `[vvar]`

vDSO (virtual dynamic shared object) là một thư viện ELF nhỏ mà kernel map vào mọi process trong `execve()` ([vma.c dòng 223-274](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c#L223-L274)). Kernel báo địa chỉ của nó cho chương trình qua mục `AT_SYSINFO_EHDR` của auxv ([elf.h dòng 329-339](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/elf.h#L329-L339)). glibc tìm trong vDSO hàm `__vdso_clock_gettime` với version `LINUX_2.6`, rồi gọi hàm đó thay cho system call ([sysdep.h dòng 370-374](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h#L370-L374), [clock_gettime.c dòng 37-47](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/clock_gettime.c#L37-L47)).

Ngay dưới `[vdso]` là `[vvar]`: 4 page chỉ đọc chứa dữ liệu mà code vDSO đọc. Đó là page vvar, page pvclock, page hvclock và page timens ([vdso-layout.lds.S dòng 18-29](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vdso-layout.lds.S#L18-L29)). Page vvar giữ `struct vdso_data` ở offset 128 ([vvar.h dòng 49-51](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/vvar.h#L49-L51)). Đây là bản chụp trạng thái đồng hồ do kernel ghi. Nó gồm số giây và nano giây của từng đồng hồ, giá trị TSC (bộ đếm chu kỳ của CPU) lúc chụp, và hệ số đổi số chu kỳ ra nano giây ([datapage.h dòng 90-110](https://github.com/torvalds/linux/blob/v6.8/include/vdso/datapage.h#L90-L110)). Code vDSO đọc bản chụp này cùng TSC, rồi tính ra thời gian hiện tại mà không vào kernel. Cách tính chi tiết sẽ viết ở `os/linux/vdso/`.

vDSO tự trả lời bảy đồng hồ: `REALTIME`, `MONOTONIC`, `BOOTTIME`, `TAI`, `MONOTONIC_RAW`, `REALTIME_COARSE` và `MONOTONIC_COARSE` ([datapage.h dòng 28-39](https://github.com/torvalds/linux/blob/v6.8/include/vdso/datapage.h#L28-L39)). Đồng hồ khác, như `CLOCK_PROCESS_CPUTIME_ID`, đi vào nhánh fallback: chính code vDSO gọi system call thật ([gettimeofday.c dòng 227-269](https://github.com/torvalds/linux/blob/v6.8/lib/vdso/gettimeofday.c#L227-L269)).

Chương trình dưới đây in `AT_SYSINFO_EHDR` cùng hai dòng maps, chép 8 KiB của `[vdso]` ra `/tmp/vdso.so` để `readelf` đọc, rồi gọi `clock_gettime()` với chín loại đồng hồ để `strace` đếm system call:

<details>
<summary>Code</summary>

```cpp
// Show that the vDSO is an ELF shared object the kernel maps into the
// process: AT_SYSINFO_EHDR, the [vvar] and [vdso] lines of /proc/self/maps,
// the ELF header at that address, and a copy of the [vdso] bytes in
// /tmp/vdso.so for readelf. With "libc N" it calls clock_gettime() N times
// for each of 9 clocks; with "sys N" it makes N raw clock_gettime system
// calls; strace then counts which calls reached the kernel.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra vdso_image.cpp -o /tmp/vdso_image && /tmp/vdso_image
//   strace -e trace=clock_gettime -o /tmp/st.txt /tmp/vdso_image libc 1000000

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <elf.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

struct range {
    unsigned long lo = 0, hi = 0;
    char perm[5] = "";
};

static range find_map(const char *name)
{
    range r;
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    while (fgets(line, sizeof line, f))
        if (strstr(line, name))
            sscanf(line, "%lx-%lx %4s", &r.lo, &r.hi, r.perm);
    fclose(f);
    return r;
}

static int count_calls(const char *mode, long n)
{
    static const clockid_t ids[] = {
        CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID,
        CLOCK_THREAD_CPUTIME_ID, CLOCK_MONOTONIC_RAW, CLOCK_REALTIME_COARSE,
        CLOCK_MONOTONIC_COARSE, CLOCK_BOOTTIME, CLOCK_TAI};
    timespec ts{};
    long sink = 0, calls = 0;
    if (!strcmp(mode, "sys")) {
        for (long i = 0; i < n; i++, calls++) {
            syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts);
            sink += ts.tv_nsec & 1;
        }
    } else {
        for (clockid_t id : ids)
            for (long i = 0; i < n; i++, calls++) {
                clock_gettime(id, &ts);
                sink += ts.tv_nsec & 1;
            }
    }
    printf("%s: %ld calls done (sink %ld)\n", mode, calls, sink);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3)
        return count_calls(argv[1], atol(argv[2]));

    unsigned long ehdr = getauxval(AT_SYSINFO_EHDR);
    range vvar = find_map("[vvar]");
    range vdso = find_map("[vdso]");
    printf("AT_SYSINFO_EHDR       %016lx\n", ehdr);
    printf("[vvar] %016lx-%016lx %s %3lu KiB = %lu pages\n", vvar.lo, vvar.hi,
           vvar.perm, (vvar.hi - vvar.lo) >> 10, (vvar.hi - vvar.lo) >> 12);
    printf("[vdso] %016lx-%016lx %s %3lu KiB = %lu pages\n", vdso.lo, vdso.hi,
           vdso.perm, (vdso.hi - vdso.lo) >> 10, (vdso.hi - vdso.lo) >> 12);
    printf("AT_SYSINFO_EHDR == [vdso] start: %s\n", ehdr == vdso.lo ? "yes" : "no");
    printf("[vvar] end == [vdso] start:      %s\n", vvar.hi == vdso.lo ? "yes" : "no");

    const auto *eh = reinterpret_cast<const Elf64_Ehdr *>(ehdr);
    unsigned long size = vdso.hi - vdso.lo;
    unsigned long sh_end = eh->e_shoff + (unsigned long)eh->e_shnum * eh->e_shentsize;
    printf("e_ident  %02x %c%c%c class %d, e_type %d (ET_DYN = %d), e_machine %d (EM_X86_64 = %d)\n",
           eh->e_ident[0], eh->e_ident[1], eh->e_ident[2], eh->e_ident[3],
           eh->e_ident[EI_CLASS], eh->e_type, ET_DYN, eh->e_machine, EM_X86_64);
    printf("e_phnum %d, e_shnum %d, section headers end at %lu of %lu bytes\n",
           eh->e_phnum, eh->e_shnum, sh_end, size);
    const auto *ph = reinterpret_cast<const Elf64_Phdr *>(ehdr + eh->e_phoff);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            printf("PT_LOAD  vaddr %#lx filesz %lu memsz %lu flags %c%c%c\n",
                   (unsigned long)ph[i].p_vaddr, (unsigned long)ph[i].p_filesz,
                   (unsigned long)ph[i].p_memsz, ph[i].p_flags & PF_R ? 'r' : '-',
                   ph[i].p_flags & PF_W ? 'w' : '-', ph[i].p_flags & PF_X ? 'x' : '-');

    FILE *out = fopen("/tmp/vdso.so", "wb");
    size_t wrote = fwrite(reinterpret_cast<const void *>(vdso.lo), 1, size, out);
    fclose(out);
    printf("wrote %zu bytes to /tmp/vdso.so\n", wrote);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra vdso_image.cpp -o /tmp/vdso_image
cd /tmp && env -i PATH=/usr/bin:/bin /tmp/vdso_image
# -> AT_SYSINFO_EHDR       00007ffec05f7000
# -> [vvar] 00007ffec05f3000-00007ffec05f7000 r--p  16 KiB = 4 pages
# -> [vdso] 00007ffec05f7000-00007ffec05f9000 r-xp   8 KiB = 2 pages
# -> AT_SYSINFO_EHDR == [vdso] start: yes
# -> [vvar] end == [vdso] start:      yes
# -> e_ident  7f ELF class 2, e_type 3 (ET_DYN = 3), e_machine 62 (EM_X86_64 = 62)
# -> e_phnum 4, e_shnum 16, section headers end at 5496 of 8192 bytes
# -> PT_LOAD  vaddr 0 filesz 4267 memsz 4267 flags r-x
# -> wrote 8192 bytes to /tmp/vdso.so
readelf -hW /tmp/vdso.so | grep -E 'Type|Machine'
# ->   Type:                              DYN (Shared object file)
# ->   Machine:                           Advanced Micro Devices X86-64
readelf --dyn-syms -W /tmp/vdso.so
# ->
# -> Symbol table '.dynsym' contains 13 entries:
# ->    Num:    Value          Size Type    Bind   Vis      Ndx Name
# ->      0: 0000000000000000     0 NOTYPE  LOCAL  DEFAULT  UND
# ->      1: 0000000000000e40     5 FUNC    WEAK   DEFAULT   11 clock_gettime@@LINUX_2.6
# ->      2: 0000000000000e00     5 FUNC    GLOBAL DEFAULT   11 __vdso_gettimeofday@@LINUX_2.6
# ->      3: 0000000000000e50   117 FUNC    WEAK   DEFAULT   11 clock_getres@@LINUX_2.6
# ->      4: 0000000000000e50   117 FUNC    GLOBAL DEFAULT   11 __vdso_clock_getres@@LINUX_2.6
# ->      5: 0000000000000e00     5 FUNC    WEAK   DEFAULT   11 gettimeofday@@LINUX_2.6
# ->      6: 0000000000000e10    46 FUNC    GLOBAL DEFAULT   11 __vdso_time@@LINUX_2.6
# ->      7: 0000000000000f00   157 FUNC    GLOBAL DEFAULT   11 __vdso_sgx_enter_enclave@@LINUX_2.6
# ->      8: 0000000000000e10    46 FUNC    WEAK   DEFAULT   11 time@@LINUX_2.6
# ->      9: 0000000000000e40     5 FUNC    GLOBAL DEFAULT   11 __vdso_clock_gettime@@LINUX_2.6
# ->     10: 0000000000000000     0 OBJECT  GLOBAL DEFAULT  ABS LINUX_2.6
# ->     11: 0000000000000ed0    44 FUNC    GLOBAL DEFAULT   11 __vdso_getcpu@@LINUX_2.6
# ->     12: 0000000000000ed0    44 FUNC    WEAK   DEFAULT   11 getcpu@@LINUX_2.6
readelf -n /tmp/vdso.so
# ->
# -> Displaying notes found in: .note
# ->   Owner                Data size 	Description
# ->   Linux                0x00000004	Unknown note type: (0x00000000)
# ->    description data: 0c 08 06 00
# ->   Linux                0x00000001	OPEN
# ->    description data: 00
# ->   GNU                  0x00000014	NT_GNU_BUILD_ID (unique build ID bitstring)
# ->     Build ID: 104789970bc380523362c588c13a113f5272af58
readelf -n /lib/modules/$(uname -r)/vdso/vdso64.so | grep 'Build ID'
# ->     Build ID: 104789970bc380523362c588c13a113f5272af58
objdump -d --start-address=0xe40 --stop-address=0xe45 /tmp/vdso.so | tail -n 1
# ->  e40:	e9 6b fc ff ff       	jmp    ab0 <LINUX_2.6@@LINUX_2.6+0xab0>
objdump -d --start-address=0xab0 --stop-address=0xc00 /tmp/vdso.so | grep -E 'rdtsc|syscall'
# ->  b00:	0f 01 f9             	rdtscp
# ->  bb0:	0f 05                	syscall
xxd -s 0xb00 -l 5 /tmp/vdso.so
# -> 00000b00: 0f01 f966 90                             ...f.
xxd -s 0xb00 -l 5 /lib/modules/$(uname -r)/vdso/vdso64.so
# -> 00000b00: 0f31 9090 90                             .1...
cd /tmp && env -i PATH=/usr/bin:/bin strace -e trace=clock_gettime -o /tmp/st_libc.txt /tmp/vdso_image libc 1000000
# -> libc: 9000000 calls done (sink 4636544)
grep -o '^clock_gettime(CLOCK_[A-Z_]*' /tmp/st_libc.txt | sort | uniq -c
# -> 1000000 clock_gettime(CLOCK_PROCESS_CPUTIME_ID
# -> 1000000 clock_gettime(CLOCK_THREAD_CPUTIME_ID
cd /tmp && env -i PATH=/usr/bin:/bin strace -e trace=clock_gettime -o /tmp/st_sys.txt /tmp/vdso_image sys 1000
# -> sys: 1000 calls done (sink 496)
grep -c '^clock_gettime(CLOCK_MONOTONIC,' /tmp/st_sys.txt
# -> 1000
cd /tmp && env -i PATH=/usr/bin:/bin strace -k -e trace=clock_gettime /tmp/vdso_image libc 1 2>&1 | head -n 4
# -> clock_gettime(CLOCK_PROCESS_CPUTIME_ID, {tv_sec=0, tv_nsec=860810}) = 0
# ->  > [vdso]() [0xbb2]
# ->  > /usr/lib/x86_64-linux-gnu/libc.so.6(__clock_gettime+0x1d) [0xe55ad]
# ->  > /tmp/vdso_image(main+0x31f) [0x14ff]
```

</details>

Những gì output cho thấy:

- **`AT_SYSINFO_EHDR` bằng điểm đầu `[vdso]`**, và `[vvar]` kết thúc đúng ở đó. `[vvar]` dài 16 KiB, tức 4 page. `[vdso]` dài 8 KiB: file vDSO đã strip dài 5496 byte, làm tròn lên 2 page.
- **vDSO là một file ELF kiểu `DYN`** với 6 hàm, cùng version `LINUX_2.6`. Năm hàm có hai tên ở cùng một địa chỉ, như `clock_gettime` và `__vdso_clock_gettime` ở `0xe40`. Riêng `__vdso_sgx_enter_enclave` chỉ có một tên. Build ID của nó trùng với file `vdso64.so` trong thư mục module của kernel: kernel map đúng file đó, đã strip.
- **Code trong bộ nhớ khác file trên đĩa.** Ở offset `0xb00`, bản trong bộ nhớ có `rdtscp`, file có `rdtsc` và ba lệnh `nop`. Kernel đã sửa code vDSO lúc boot, chọn lệnh đọc TSC hợp với CPU ([msr.h dòng 197-222](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/msr.h#L197-L222)).
- **Bảy đồng hồ không gây system call nào** trong 1000000 lần gọi mỗi loại. `PROCESS_CPUTIME_ID` và `THREAD_CPUTIME_ID` gây đúng 1000000 system call mỗi loại. 1000 lần `syscall(SYS_clock_gettime)` gây 1000 system call.
- **`strace -k` in nơi system call fallback trả về**: `[vdso]` offset `0xbb2`, ngay sau lệnh `syscall` ở `0xbb0`. Vậy fallback do code vDSO gọi, không phải glibc.

Lý do có vDSO là giá của mỗi lần vào kernel. Chương trình dưới đây đo giá mỗi lần đọc đồng hồ theo năm cách, mỗi cách 7 lần chạy, trên CPU 2 (một P-core):

<details>
<summary>Code</summary>

```cpp
// Measure the cost of one clock read by each path: the vDSO (through
// glibc), the clock_gettime system call, a CPU-time clock (vDSO -> fallback
// system call), and gettimeofday through the legacy vsyscall page (emulated
// by the kernel on an instruction-fetch page fault). 7 runs per method.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra clock_cost.cpp -o /tmp/clock_cost && taskset -c 2 /tmp/clock_cost

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <sched.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

using vgtod_fn = int (*)(timeval *, void *);
static const vgtod_fn vsyscall_gtod = reinterpret_cast<vgtod_fn>(0xffffffffff600000UL);

static long sink;

static void vdso_mono(long n)
{
    timespec ts;
    for (long i = 0; i < n; i++) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        sink += ts.tv_nsec;
    }
}

static void sys_mono(long n)
{
    timespec ts;
    for (long i = 0; i < n; i++) {
        syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts);
        sink += ts.tv_nsec;
    }
}

static void cputime(long n)
{
    timespec ts;
    for (long i = 0; i < n; i++) {
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
        sink += ts.tv_nsec;
    }
}

static void vsys_gtod(long n)
{
    timeval tv;
    for (long i = 0; i < n; i++) {
        vsyscall_gtod(&tv, nullptr);
        sink += tv.tv_usec;
    }
}

static void vdso_gtod(long n)
{
    timeval tv;
    for (long i = 0; i < n; i++) {
        gettimeofday(&tv, nullptr);
        sink += tv.tv_usec;
    }
}

static double now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

struct method {
    const char *name;
    void (*fn)(long);
    long n;
};

int main()
{
    const int runs = 7;
    const method methods[] = {
        {"clock_gettime MONOTONIC (vDSO)", vdso_mono, 10000000},
        {"syscall(SYS_clock_gettime)", sys_mono, 1000000},
        {"clock_gettime PROCESS_CPUTIME_ID", cputime, 1000000},
        {"gettimeofday via vsyscall page", vsys_gtod, 1000000},
        {"gettimeofday (vDSO)", vdso_gtod, 10000000},
    };
    double median[5];
    printf("CPU %d (taskset -c 2), %d runs per method, ns per call\n", sched_getcpu(), runs);
    printf("%-34s %9s %7s %7s %7s\n", "method", "calls/run", "median", "min", "max");
    for (int m = 0; m < 5; m++) {
        std::vector<double> ns;
        methods[m].fn(methods[m].n / 10); // warm-up, not timed
        for (int r = 0; r < runs; r++) {
            double t0 = now_ns();
            methods[m].fn(methods[m].n);
            ns.push_back((now_ns() - t0) / methods[m].n);
        }
        std::sort(ns.begin(), ns.end());
        median[m] = ns[runs / 2];
        printf("%-34s %9ld %7.1f %7.1f %7.1f\n", methods[m].name, methods[m].n, median[m],
               ns[0], ns[runs - 1]);
    }
    printf("syscall / vDSO clock_gettime          %5.1f x\n", median[1] / median[0]);
    printf("vsyscall / vDSO gettimeofday          %5.1f x\n", median[3] / median[4]);
    printf("vsyscall gettimeofday / syscall       %5.1f x\n", median[3] / median[1]);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra clock_cost.cpp -o /tmp/clock_cost
cd /tmp && env -i PATH=/usr/bin:/bin taskset -c 2 /tmp/clock_cost
# -> CPU 2 (taskset -c 2), 7 runs per method, ns per call
# -> method                             calls/run  median     min     max
# -> clock_gettime MONOTONIC (vDSO)      10000000    12.2    12.1    12.7
# -> syscall(SYS_clock_gettime)           1000000    87.6    87.0    88.2
# -> clock_gettime PROCESS_CPUTIME_ID     1000000   132.6   131.8   133.3
# -> gettimeofday via vsyscall page       1000000   372.5   370.6   374.4
# -> gettimeofday (vDSO)                 10000000    12.8    12.8    13.0
# -> syscall / vDSO clock_gettime            7.2 x
# -> vsyscall / vDSO gettimeofday           29.0 x
# -> vsyscall gettimeofday / syscall         4.3 x
```

</details>

`clock_gettime()` qua vDSO tốn 12.2 ns, trong khoảng 12.1 tới 12.7 ns, vì nó chỉ đọc `[vvar]` và TSC ([gettimeofday.c dòng 110-161](https://github.com/torvalds/linux/blob/v6.8/lib/vdso/gettimeofday.c#L110-L161)). System call thật cho cùng đồng hồ tốn 87.6 ns, gấp 7.2 lần, vì CPU phải vào kernel, chạy `clock_gettime()` của kernel rồi ra lại ([posix-timers.c dòng 1132-1148](https://github.com/torvalds/linux/blob/v6.8/kernel/time/posix-timers.c#L1132-L1148)). `CLOCK_PROCESS_CPUTIME_ID` tốn 132.6 ns: vDSO chuyển nó sang system call, rồi kernel cộng thời gian CPU của mọi thread trong process ([cputime.c dòng 308-352](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/cputime.c#L308-L352)). `gettimeofday()` qua vDSO tốn 12.8 ns, vì nó dùng lại cách tính của `CLOCK_REALTIME` ([gettimeofday.c dòng 298-329](https://github.com/torvalds/linux/blob/v6.8/lib/vdso/gettimeofday.c#L298-L329)). Cách qua page `[vsyscall]` tốn 372.5 ns, gấp 29 lần vDSO và 4.3 lần system call thật, vì mỗi lần gọi là một page fault cộng phần kernel giả lập (mục 7.2).

### 7.2. `[vsyscall]`

`[vsyscall]` là cơ chế có trước vDSO: một page ở địa chỉ cố định `0xffffffffff600000`, trong nửa kernel, giống nhau ở mọi process ([vsyscall.h dòng 5-11](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/uapi/asm/vsyscall.h#L5-L11)). Page có ba điểm vào, cách nhau 1024 byte: `gettimeofday` ở `+0x000`, `time` ở `+0x400`, `getcpu` ở `+0x800`. Địa chỉ cố định không đổi theo ASLR, nên có thể giúp khai thác lỗ hổng. Vì vậy kernel mặc định dùng chế độ xonly: chỉ cho gọi, không cho đọc ([arch/x86/Kconfig dòng 2318-2345](https://github.com/torvalds/linux/blob/v6.8/arch/x86/Kconfig#L2318-L2345)).

Ở chế độ xonly, page này không có gì trong page table. Gọi một điểm vào làm CPU báo page fault khi lấy lệnh. Handler page fault thấy địa chỉ thuộc page vsyscall, nên gọi `emulate_vsyscall()` trước cả khi tìm mapping ([fault.c dòng 1326-1341](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1326-L1341)). Hàm này chạy system call tương ứng, rồi giả lập lệnh `ret` để quay về chỗ gọi ([vsyscall_64.c dòng 120-157](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c#L120-L157)). Đọc page thì không phải lấy lệnh, nên `emulate_vsyscall()` từ chối, và kernel gửi SIGSEGV. Maps vẫn in một dòng `--xp` cho page này, ở cuối danh sách.

Chương trình dưới đây gọi ba điểm vào và so kết quả với hàm glibc tương ứng. Rồi nó đọc page, gọi hai địa chỉ không phải điểm vào, và gọi `gettimeofday` của vsyscall với một con trỏ hỏng. Lệnh thứ hai cho `strace` xem 1000 lần gọi:

<details>
<summary>Code</summary>

```cpp
// Show what the legacy [vsyscall] page allows in xonly mode: calling its
// three entry points works (the kernel emulates them); reading a byte of it,
// jumping to an address that is not an entry point, or passing a bad
// pointer to an entry point raises SIGSEGV.
// With "calls N" it only makes N gettimeofday calls through the page, for
// strace to show that they are not system calls it can see.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra vsyscall.cpp -o /tmp/vsyscall && /tmp/vsyscall

#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sched.h>
#include <sys/time.h>

using gtod_fn = int (*)(timeval *, void *);
using time_fn = time_t (*)(time_t *);
using getcpu_fn = long (*)(unsigned *, unsigned *, void *);

static const unsigned long base = 0xffffffffff600000UL;

static sigjmp_buf env;
static volatile int sig_no, sig_code;
static void *volatile sig_addr;

static void on_signal(int sig, siginfo_t *si, void *)
{
    sig_no = sig;
    sig_code = si->si_code;
    sig_addr = si->si_addr;
    siglongjmp(env, 1);
}

static const char *code_name(int sig, int code)
{
    if (code == SI_KERNEL)
        return "SI_KERNEL";
    if (sig == SIGSEGV && code == SEGV_MAPERR)
        return "SEGV_MAPERR";
    if (sig == SIGSEGV && code == SEGV_ACCERR)
        return "SEGV_ACCERR";
    return "other";
}

static void report(const char *what)
{
    printf("%-30s SIG%s %s si_addr %016lx\n", what, sigabbrev_np(sig_no),
           code_name(sig_no, sig_code), (unsigned long)sig_addr);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "calls")) {
        long n = atol(argv[2]);
        timeval tv;
        for (long i = 0; i < n; i++)
            reinterpret_cast<gtod_fn>(base)(&tv, nullptr);
        printf("%ld vsyscall gettimeofday calls done\n", n);
        return 0;
    }

    FILE *f = fopen("/proc/self/maps", "r");
    char line[512], last[512] = "";
    while (fgets(line, sizeof line, f))
        strcpy(last, line);
    fclose(f);
    printf("last maps line: %s", last);

    timeval v{}, g{};
    gettimeofday(&g, nullptr); // bind the PLT entries before the timed pairs
    time(nullptr);
    long r = reinterpret_cast<gtod_fn>(base + 0x000)(&v, nullptr);
    gettimeofday(&g, nullptr);
    printf("0x000 gettimeofday  ret %ld, glibc gettimeofday - it = %ld us\n", r,
           (g.tv_sec - v.tv_sec) * 1000000 + (g.tv_usec - v.tv_usec));

    time_t t_out = 0;
    time_t t = reinterpret_cast<time_fn>(base + 0x400)(&t_out);
    time_t t2 = time(nullptr);
    printf("0x400 time          ret == *arg: %s, time(nullptr) - it = %ld s\n",
           t == t_out ? "yes" : "no", (long)(t2 - t));

    unsigned cpu = 99, node = 99;
    r = reinterpret_cast<getcpu_fn>(base + 0x800)(&cpu, &node, nullptr);
    printf("0x800 getcpu        ret %ld, cpu %u node %u, sched_getcpu() %d\n", r, cpu, node,
           sched_getcpu());

    struct sigaction sa{};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, nullptr);

    if (sigsetjmp(env, 1) == 0) {
        unsigned char b = *reinterpret_cast<volatile unsigned char *>(base);
        printf("read byte 0x%02x\n", b);
    } else {
        report("read  0xffffffffff600000:");
    }

    if (sigsetjmp(env, 1) == 0) {
        reinterpret_cast<gtod_fn>(base + 0x100)(&v, nullptr);
        printf("call 0xffffffffff600100 returned\n");
    } else {
        report("call  0xffffffffff600100:");
    }

    if (sigsetjmp(env, 1) == 0) {
        reinterpret_cast<gtod_fn>(base + 0xc00)(&v, nullptr);
        printf("call 0xffffffffff600c00 returned\n");
    } else {
        report("call  0xffffffffff600c00:");
    }

    if (sigsetjmp(env, 1) == 0) {
        reinterpret_cast<gtod_fn>(base)(reinterpret_cast<timeval *>(0x8), nullptr);
        printf("call 0x000 with tv = 0x8 returned\n");
    } else {
        report("call  0x000, tv = 0x8:");
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra vsyscall.cpp -o /tmp/vsyscall
cd /tmp && env -i PATH=/usr/bin:/bin taskset -c 2 /tmp/vsyscall
# -> last maps line: ffffffffff600000-ffffffffff601000 --xp 00000000 00:00 0                  [vsyscall]
# -> 0x000 gettimeofday  ret 0, glibc gettimeofday - it = 0 us
# -> 0x400 time          ret == *arg: yes, time(nullptr) - it = 0 s
# -> 0x800 getcpu        ret 0, cpu 2 node 0, sched_getcpu() 2
# -> read  0xffffffffff600000:      SIGSEGV SEGV_MAPERR si_addr ffffffffff600000
# -> call  0xffffffffff600100:      SIGSEGV SI_KERNEL si_addr 0000000000000000
# -> call  0xffffffffff600c00:      SIGSEGV SI_KERNEL si_addr 0000000000000000
# -> call  0x000, tv = 0x8:         SIGSEGV SI_KERNEL si_addr 0000000000000000
cd /tmp && env -i PATH=/usr/bin:/bin strace -o /tmp/st_vsys.txt /tmp/vsyscall calls 1000
# -> 1000 vsyscall gettimeofday calls done
grep -c '^gettimeofday(' /tmp/st_vsys.txt
# -> 0
tail -n 3 /tmp/st_vsys.txt
# -> write(1, "1000 vsyscall gettimeofday calls"..., 38) = 38
# -> exit_group(0)                           = ?
# -> +++ exited with 0 +++
```

</details>

Từng dòng:

- **Ba điểm vào đều chạy đúng**: `gettimeofday` lệch glibc 0 µs, `time` khớp `time(nullptr)`, `getcpu` cho CPU 2 như `sched_getcpu()`.
- **Đọc page** nhận SIGSEGV `SEGV_MAPERR` kèm đúng địa chỉ: page này không thuộc danh sách mapping của process.
- **Gọi `+0x100` và `+0xc00`** nhận SIGSEGV với `SI_KERNEL` và `si_addr` 0. Đó không phải điểm vào ([vsyscall_64.c dòng 85-96](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c#L85-L96)), nên `emulate_vsyscall()` gửi SIGSEGV bằng `force_sig()`, và `force_sig()` không điền địa chỉ (mục 2).
- **Con trỏ hỏng `0x8`** cũng nhận `SI_KERNEL`. Kernel đo là bản Ubuntu dựa trên 6.8.12, và ở bản đó `emulate_vsyscall()` gọi `force_sig()` khi system call trả `EFAULT` ([vsyscall_64.c của 6.8.12, dòng 252-269](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/arch/x86/entry/vsyscall/vsyscall_64.c?h=v6.8.12#n252)). Ở tag v6.8, `emulate_vsyscall()` bật cờ `sig_on_uaccess_err`, nên lần truy cập hỏng vào `0x8` gửi ngay SIGSEGV `SEGV_MAPERR` kèm địa chỉ đó ([vsyscall_64.c dòng 236-282](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c#L236-L282), [fault.c dòng 712-752](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L712-L752)). Nhánh này không chạy được trên máy đo.
- **`strace` không thấy lần gọi nào** trong 1000 lần. Phần giả lập chạy trong handler page fault, không đi qua đường vào system call thường, nơi ptrace dừng process cho `strace`.

Giá 372.5 ns ở mục 7.1 là giá của một page fault cộng phần giả lập. Theo phần help của kernel, hệ thống có glibc từ 2.14 trở lên và không có binary static thì tắt hẳn `[vsyscall]` được mà không mất hiệu năng.

## 8. VSZ và RSS

`ps` và `top` hiển thị hai con số lấy từ `/proc/<pid>/status`: VSZ là `VmSize`, RSS là `VmRSS`. `task_mem()` tính chúng như sau ([task_mmu.c dòng 38-52](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L38-L52), [dòng 62-70](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L62-L70)):

- **`VmSize`** là tổng kích thước mọi VMA, kể cả vùng `---p` chỉ giữ chỗ. Nó không tính `[vsyscall]`, vì page đó không thuộc danh sách VMA của process ([mục 3.1 của vma.md](vma/vma.md#31-maple-tree)).
- **`VmRSS`** là tổng ba bộ đếm `RssAnon`, `RssFile` và `RssShmem`: số page anonymous, page của file và page shmem đang nằm trong RAM.

Ba bộ đếm RSS là bộ đếm per-CPU. Mỗi CPU cộng thay đổi vào phần riêng của nó, và chỉ chuyển phần đó vào tổng chung khi trị tuyệt đối đạt `percpu_counter_batch` ([percpu_counter.c dòng 87-103](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c#L87-L103)). Batch bằng `max(32, 2 × số CPU)`, tức 44 page hay 176 KiB với 22 CPU ([percpu_counter.c dòng 224-229](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c#L224-L229)). `/proc/<pid>/status` chỉ đọc tổng chung ([mm.h dòng 2570-2573](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L2570-L2573)), nên `VmRSS` lệch tối đa gần 176 KiB cho mỗi CPU mà process đã chạy trên đó. `/proc/<pid>/smaps_rollup` đếm bằng cách duyệt page table, nên chính xác.

Chương trình dưới đây tạo N thread rảnh, mỗi thread `malloc(64)` một lần rồi chờ. Nó chạy sáu cấu hình, mỗi cấu hình 5 lần trong process mới, và in trung vị cùng khoảng min-max. Cấu hình thứ năm đặt `MALLOC_ARENA_MAX=1`, cấu hình thứ sáu cho các thread không gọi `malloc()`:

<details>
<summary>Code</summary>

```cpp
// VSZ (VmSize) counts every mapping, RSS only the pages present in RAM.
// Each child process starts N idle threads; a thread's first malloc creates
// its glibc arena. The driver runs every configuration 5 times, each time in
// a fresh process, and prints medians and min-max.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread vsz_rss.cpp -o /tmp/vsz_rss
//   cd /tmp && env -i PATH=/usr/bin:/bin /tmp/vsz_rss

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

static char buf[256 << 10];

static const char *slurp(const char *path) {
    int fd = open(path, O_RDONLY);
    ssize_t len = 0, n;
    while ((n = read(fd, buf + len, sizeof buf - 1 - len)) > 0)
        len += n;
    close(fd);
    buf[len] = '\0';
    return buf;
}

static long field(const char *text, const char *key) {
    const char *p = std::strstr(text, key);
    return p ? std::strtol(p + std::strlen(key), nullptr, 10) : -1;
}

// ---- child: N threads, measure, print one line of numbers ----

static pthread_barrier_t ready, done;
static void *volatile slot[64];
static bool use_malloc;

static void *worker(void *arg) {
    if (use_malloc)
        slot[(long)arg] = std::malloc(64); // first malloc in this thread
    pthread_barrier_wait(&ready);
    pthread_barrier_wait(&done);
    return nullptr;
}

static void child(int n) {
    pthread_t t[64];
    pthread_barrier_init(&ready, nullptr, n + 1);
    pthread_barrier_init(&done, nullptr, n + 1);
    for (long i = 0; i < n; ++i)
        pthread_create(&t[i], nullptr, worker, (void *)i);
    pthread_barrier_wait(&ready);

    long v[10];
    const char *st = slurp("/proc/self/status");
    v[0] = field(st, "VmSize:");
    v[1] = field(st, "VmRSS:");
    v[2] = field(st, "RssAnon:");
    v[3] = field(st, "RssFile:");
    v[4] = field(st, "RssShmem:");
    const char *roll = slurp("/proc/self/smaps_rollup");
    v[5] = field(roll, "\nRss:");
    v[6] = field(roll, "\nAnonymous:");
    long lines = 0, sum = 0, arenas = 0;
    for (const char *p = slurp("/proc/self/maps"); *p;
         p = std::strchr(p, '\n') + 1) {
        unsigned long lo, hi, ino;
        char perms[5];
        int pos = 0;
        std::sscanf(p, "%lx-%lx %4s %*x %*x:%*x %lu%n", &lo, &hi, perms,
                    &ino, &pos);
        while (p[pos] == ' ')
            ++pos;
        ++lines;
        sum += (hi - lo) / 1024;
        // arena: anonymous rw-p block at a 64 MiB boundary, no name
        if (ino == 0 && p[pos] == '\n' && !std::strcmp(perms, "rw-p") &&
            lo % (64UL << 20) == 0)
            ++arenas;
    }
    v[7] = lines;
    v[8] = sum;
    v[9] = arenas;
    for (long x : v)
        std::printf("%ld ", x);
    std::printf("\n");
    std::fflush(stdout);

    pthread_barrier_wait(&done);
    for (int i = 0; i < n; ++i)
        pthread_join(t[i], nullptr);
}

// ---- driver: run each configuration 5 times, summarize ----

enum { size, rss, anon, file, shmem, rollup, anonymous, lines, sum, arenas,
       nv };
const int runs = 5;

struct config {
    const char *label;
    int n;
    const char *mode;  // "m": each thread mallocs, "-": no malloc
    const char *extra; // extra environment variable or nullptr
};

static void run(const config &c, long out[nv]) {
    int fd[2];
    if (pipe(fd) != 0)
        std::exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        char n[8];
        std::snprintf(n, sizeof n, "%d", c.n);
        char *argv[] = {(char *)"vsz_rss", n, (char *)c.mode, nullptr};
        char *envp[] = {(char *)"PATH=/usr/bin:/bin", (char *)c.extra,
                        nullptr};
        execve("/proc/self/exe", argv, envp);
        _exit(127);
    }
    close(fd[1]);
    char line[256] = "";
    ssize_t k = read(fd[0], line, sizeof line - 1);
    line[k > 0 ? k : 0] = '\0';
    close(fd[0]);
    waitpid(pid, nullptr, 0);
    char *p = line;
    for (int i = 0; i < nv; ++i)
        out[i] = std::strtol(p, &p, 10);
}

static long med(long *x) {
    long s[runs];
    std::copy(x, x + runs, s);
    std::sort(s, s + runs);
    return s[runs / 2];
}

static void stat3(char *dst, long *x) {
    long lo = *std::min_element(x, x + runs);
    long hi = *std::max_element(x, x + runs);
    std::sprintf(dst, "%ld [%ld..%ld]", med(x), lo, hi);
}

int main(int argc, char **argv) {
    if (argc == 3) {
        use_malloc = argv[2][0] == 'm';
        child(std::atoi(argv[1]));
        return 0;
    }
    const config cs[] = {
        {"0", 0, "m", nullptr},
        {"1", 1, "m", nullptr},
        {"4", 4, "m", nullptr},
        {"16", 16, "m", nullptr},
        {"16 ARENA_MAX=1", 16, "m", "MALLOC_ARENA_MAX=1"},
        {"16 no malloc", 16, "-", nullptr},
    };
    long r[6][nv][runs];
    for (int c = 0; c < 6; ++c)
        for (int i = 0; i < runs; ++i) {
            long out[nv];
            run(cs[c], out);
            for (int j = 0; j < nv; ++j)
                r[c][j][i] = out[j];
        }

    std::printf("%d runs per configuration, sizes in KiB\n", runs);
    std::printf("%-14s %7s %8s %8s %5s %6s %6s %4s\n", "threads", "VmSize",
                "delta", "/thread", "lines", "sum-Vm", "arenas", "same");
    for (int c = 0; c < 6; ++c) {
        long diff[runs];
        bool same = true;
        for (int i = 0; i < runs; ++i) {
            diff[i] = r[c][sum][i] - r[c][size][i];
            for (int j : {size, lines, arenas})
                same = same && r[c][j][i] == r[c][j][0];
            same = same && diff[i] == diff[0];
        }
        long delta = med(r[c][size]) - med(r[0][size]);
        char per[16] = "-";
        if (cs[c].n)
            std::sprintf(per, "%.1f", (double)delta / cs[c].n);
        std::printf("%-14s %7ld %8ld %8s %5ld %6ld %6ld %4s\n", cs[c].label,
                    med(r[c][size]), delta, per, med(r[c][lines]), med(diff),
                    med(r[c][arenas]), same ? "yes" : "no");
    }

    long batch = std::max(32L, 2 * sysconf(_SC_NPROCESSORS_ONLN));
    std::printf("percpu batch %ld pages = %ld KiB, mult: runs with VmRSS a "
                "multiple of it\n", batch, batch * 4);
    std::printf("%-14s %-17s %-8s %-17s %5s %5s %4s\n", "threads", "VmRSS",
                "RssAnon", "RssFile", "Shmem", "a+f+s", "mult");
    for (int c = 0; c < 6; ++c) {
        int ok = 0, mult = 0;
        for (int i = 0; i < runs; ++i) {
            ok += r[c][rss][i] ==
                  r[c][anon][i] + r[c][file][i] + r[c][shmem][i];
            mult += r[c][rss][i] % (batch * 4) == 0;
        }
        char a[40], b[40], f[40];
        stat3(a, r[c][rss]);
        stat3(b, r[c][anon]);
        stat3(f, r[c][file]);
        std::printf("%-14s %-17s %-8s %-17s %5ld %3d/%d %2d/%d\n",
                    cs[c].label, a, b, f, med(r[c][shmem]), ok, runs, mult,
                    runs);
    }

    std::printf("%-14s %-17s %-15s %7s %s\n", "threads", "smaps Rss",
                "Anonymous", "/thread", "VmRSS - smaps Rss");
    for (int c = 0; c < 6; ++c) {
        long diff[runs];
        for (int i = 0; i < runs; ++i)
            diff[i] = r[c][rss][i] - r[c][rollup][i];
        char a[40], b[40], d[40];
        stat3(a, r[c][rollup]);
        stat3(b, r[c][anonymous]);
        stat3(d, diff);
        char per[16] = "-";
        if (cs[c].n)
            std::sprintf(per, "%.1f",
                         double(med(r[c][anonymous]) - med(r[0][anonymous])) /
                             cs[c].n);
        std::printf("%-14s %-17s %-15s %7s %s\n", cs[c].label, a, b, per, d);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread vsz_rss.cpp -o /tmp/vsz_rss
cd /tmp && env -i PATH=/usr/bin:/bin /tmp/vsz_rss
# -> 5 runs per configuration, sizes in KiB
# -> threads         VmSize    delta  /thread lines sum-Vm arenas same
# -> 0                 2904        0        -    24      4      0  yes
# -> 1                76768    73864  73864.0    29      4      1  yes
# -> 4               297964   295060  73765.0    41      4      4  yes
# -> 16             1182748  1179844  73740.2    89      4     16  yes
# -> 16 ARENA_MAX=1  134172   131268   8204.2    57      4      0  yes
# -> 16 no malloc    134172   131268   8204.2    57      4      0  yes
# -> percpu batch 44 pages = 176 KiB, mult: runs with VmRSS a multiple of it
# -> threads        VmRSS             RssAnon  RssFile           Shmem a+f+s mult
# -> 0              1056 [1056..1056] 0 [0..0] 1056 [1056..1056]     0   5/5  5/5
# -> 1              1056 [1056..1232] 0 [0..0] 1056 [1056..1232]     0   5/5  5/5
# -> 4              1056 [1056..1232] 0 [0..0] 1056 [1056..1232]     0   5/5  5/5
# -> 16             1056 [1056..1232] 0 [0..0] 1056 [1056..1232]     0   5/5  5/5
# -> 16 ARENA_MAX=1 1056 [1056..1232] 0 [0..0] 1056 [1056..1232]     0   5/5  5/5
# -> 16 no malloc   1056 [880..1056]  0 [0..0] 1056 [880..1056]      0   5/5  5/5
# -> threads        smaps Rss         Anonymous       /thread VmRSS - smaps Rss
# -> 0              1224 [1196..1236] 88 [84..92]           - -168 [-180..-140]
# -> 1              1260 [1252..1440] 108 [104..108]     20.0 -204 [-220..-196]
# -> 4              1352 [1296..1480] 144 [144..148]     14.0 -248 [-296..-240]
# -> 16             1608 [1508..1684] 292 [288..296]     12.8 -532 [-628..-452]
# -> 16 ARENA_MAX=1 1424 [1392..1564] 240 [236..244]      9.5 -340 [-392..-332]
# -> 16 no malloc   1400 [1400..1484] 228 [228..228]      8.8 -360 [-520..-344]
```

</details>

Các phép cộng dùng để giải thích bảng:

<details>
<summary>Output</summary>

```bash
echo $(( 8192 + 4 + 65536 + 132 )) $(( 4 * (8192 + 4 + 65536) + 132 )) $(( 16 * (8192 + 4 + 65536) + 132 )) $(( 16 * (8192 + 4) + 132 )) $(( 292 / 4 )) $(( 1408 - 1232 )) $(( 880 / 176 )) $(( 1056 / 176 )) $(( 1232 / 176 ))
# -> 73864 295060 1179844 131268 73 176 5 6 7
```

</details>

Lần chạy thêm dưới đây ghim process vào CPU 2, và kiểm glibc đọc file nào để đặt giới hạn số arena:

<details>
<summary>Output</summary>

```bash
cd /tmp && for i in 1 2 3 4 5; do env -i PATH=/usr/bin:/bin taskset -c 2 /tmp/vsz_rss 16 m; done
cd /tmp && env -i PATH=/usr/bin:/bin strace -f -qq -e trace=sched_getaffinity,openat /tmp/vsz_rss 16 m 2>&1 >/dev/null | grep -v -e ld.so.cache -e libc.so -e /proc/self
# -> 1182748 1408 176 1232 0 1564 296 89 1182752 16 
# -> 1182748 1408 176 1232 0 1528 292 89 1182752 16 
# -> 1182748 1408 176 1232 0 1612 296 89 1182752 16 
# -> 1182748 1408 176 1232 0 1676 288 89 1182752 16 
# -> 1182748 1232 176 1056 0 1512 296 89 1182752 16 
# -> [pid 372178] openat(AT_FDCWD, "/sys/devices/system/cpu/online", O_RDONLY|O_CLOEXEC) = 3
```

</details>

Bảng đầu là phần address space, giống hệt nhau ở cả 5 lần chạy của mọi cấu hình:

- **Mỗi thread có `malloc()` thêm 73732 KiB VSZ**: 8196 KiB stack và guard page (mục 6.2), cộng 65536 KiB arena (mục 5.3). Lần đầu có thread còn thêm 132 KiB `[heap]` một lần, vì `pthread_create()` gọi `calloc()` trong main thread để cấp bảng TLS cho thread mới ([allocatestack.c dòng 428-430](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L428-L430), [dl-tls.c dòng 364-375](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c#L364-L375)). Phép cộng cho đúng 73864, 295060 và 1179844 KiB.
- **`MALLOC_ARENA_MAX=1` và thread không `malloc()`** cho cùng 131268 KiB với 16 thread, tức 8196 KiB mỗi thread. Arena chỉ được tạo ở lần `malloc()` đầu của thread, và với giới hạn 1 thì mọi thread dùng main arena. Đổi lại, các thread tranh nhau lock của một arena ([mallopt(3), M_ARENA_MAX](https://manpages.ubuntu.com/manpages/jammy/en/man3/mallopt.3.html)).
- **Tổng các dòng maps lớn hơn `VmSize` đúng 4 KiB** ở cả 30 lần chạy: đó là `[vsyscall]`.
- **16 thread có 16 arena**, vì giới hạn là 8 × 22 = 176. Lần chạy ghim CPU vẫn có 16 arena, và `strace` cho thấy glibc đọc `/sys/devices/system/cpu/online`, đúng như bản vá của Ubuntu ở mục 5.3 ([getsysstats.c dòng 138-191 ở commit `d47c5e4d`](https://github.com/bminor/glibc/blob/d47c5e4db7924bb10efe14b787c4bd868b604e48/sysdeps/unix/sysv/linux/getsysstats.c#L138-L191)). Giới hạn tính theo số CPU đang online, không theo số CPU process được phép dùng.

Bảng thứ hai và thứ ba là RSS:

- **`VmRSS` bằng tổng ba bộ đếm** ở cả 30 lần chạy, và luôn là bội của 176 KiB.
- **`RssAnon` bằng 0 ở mọi lần chạy không ghim CPU**, dù smaps_rollup đếm được 84 tới 296 KiB page anonymous. Page fault của process rải trên nhiều CPU, nên không CPU nào gom đủ 44 page để chuyển vào tổng chung. Khi ghim vào CPU 2, `RssAnon` là 176 KiB ở cả 5 lần: 73 page anonymous vượt batch đúng một lần.
- **`VmRSS` luôn thấp hơn Rss của smaps_rollup**, từ 140 tới 628 KiB. Phần chênh là các page còn nằm trong phần riêng của từng CPU, chưa chuyển vào tổng chung.
- **RSS gần như không đổi theo số thread.** Mỗi thread chỉ thêm khoảng 13 KiB page anonymous, so với 73732 KiB VSZ.

> VSZ đo phần address space đã chiếm, không đo RAM. 16 thread rảnh, mỗi thread `malloc()` một lần, đẩy VSZ lên 1182748 KiB, trong khi page anonymous chỉ khoảng 300 KiB. VSZ chỉ đáng lo khi chính address space bị giới hạn, như process 32-bit hay `ulimit -v`. Muốn biết RAM thì đọc Rss, Pss trong smaps_rollup (mục 6 của [paging.md](../paging/paging.md)), đừng đọc `VmRSS` như một số chính xác.

## 9. Layout trên Windows

Windows cũng cho mỗi process một address space riêng, và process khác không truy cập được trừ khi vùng đó được chia sẻ ([Virtual Address Space](https://learn.microsoft.com/en-us/windows/win32/memory/virtual-address-space)). Khái niệm giống Linux, nhưng cách giữ chỗ và cấp RAM được đặt tên rõ hơn:

<div align="center">

| Ý | Linux | Windows |
|:---|:---|:---|
| Phần user của process 64-bit | 128 TiB trừ một page (mục 2) | 128 TiB từ Windows 8.1, 8 TiB trước đó |
| Trạng thái một page | Thuộc một mapping hay không, và đã có trong RAM hay chưa | Free, reserved hay committed |
| Giữ chỗ chưa dùng | Mapping `PROT_NONE` (`---p`) | `VirtualAlloc()` với `MEM_RESERVE` |
| Điểm đầu của một vùng | Bội của page 4 KiB | Bội của allocation granularity, thường 64 KiB |
| Xem layout | `/proc/<pid>/maps` | `VirtualQuery()` hoặc VMMap |
| Loại vùng | File mapping, anonymous mapping | `MEM_IMAGE`, `MEM_MAPPED`, `MEM_PRIVATE` |
| Stack mặc định của thread | Theo `ulimit -s`, 8 MiB (mục 6.2) | 1 MiB reserve, ghi trong header của file EXE |
| ASLR | Ở mỗi `execve()` (mục 4) | Theo cờ `/DYNAMICBASE` và `/HIGHENTROPYVA` trong header |

</div>

Tài liệu của Microsoft ghi TB và MB theo nghĩa bội của 1024, ví dụ 128 TB là $2^{47}$ byte. Note ghi lại bằng TiB và MiB. Từng dòng, theo tài liệu của Microsoft:

- **Kích thước.** Process 64-bit có cờ `IMAGE_FILE_LARGE_ADDRESS_AWARE`, cờ mặc định, có 128 TiB phần user từ Windows 8.1 và Windows Server 2012 R2 ([Memory Limits for Windows Releases](https://learn.microsoft.com/en-us/windows/win32/memory/memory-limits-for-windows-releases)).
- **Ba trạng thái.** Page free không truy cập được. Page reserved đã được giữ chỗ, chưa truy cập được, và chưa có bộ nhớ vật lý nào. Page committed đã được trừ vào hạn mức chung của RAM và page file, nhưng chỉ được nạp vào RAM ở lần đọc ghi đầu ([Page State](https://learn.microsoft.com/en-us/windows/win32/memory/page-state)). Linux không có bước commit riêng: mapping đọc ghi được là dùng được ngay, và RAM cũng chỉ được cấp ở lần chạm đầu (mục 4 của [paging.md](../paging/paging.md)).
- **Giữ chỗ rồi commit dần.** `VirtualAlloc()` với `MEM_RESERVE` giữ một dải địa chỉ, rồi gọi lại với `MEM_COMMIT` cho phần cần dùng ([Reserving and Committing Memory](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory)). Đây là cách arena của glibc làm trên Linux bằng `mmap(PROT_NONE)` rồi `mprotect()` (mục 5.3).
- **Allocation granularity.** Khi reserve, địa chỉ được làm tròn xuống bội của allocation granularity. Khi commit trong vùng đã reserve, địa chỉ được làm tròn xuống biên page. Truyền `NULL` thì hệ thống tự chọn chỗ ([VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [SYSTEM_INFO](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-system_info)).
- **Xem layout.** `VirtualQuery()` trả về một dải page liên tiếp có cùng trạng thái và cùng loại, kèm `AllocationBase` là điểm đầu của lần cấp phát chứa nó ([VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information)). `MEM_IMAGE` là view của file EXE hay DLL, `MEM_MAPPED` là view của một section khác, `MEM_PRIVATE` là bộ nhớ riêng của process. Mỗi dải gần giống một dòng maps.
- **Stack.** Kích thước reserve và commit ban đầu ghi trong header của file thực thi, mặc định 1 MiB reserve. Hệ thống commit thêm page khi stack mọc, cho tới khi còn một page cuối làm guard page ([Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)). Khác với Linux, mọi thread trên Windows mọc stack theo cùng cách này, kể cả thread không phải thread chính.
- **ASLR.** `/DYNAMICBASE`, bật mặc định, cho phép nạp file ở địa chỉ ngẫu nhiên. `/HIGHENTROPYVA`, bật mặc định cho file 64-bit, cho phép dùng toàn bộ address space 64-bit khi chọn địa chỉ đó ([/DYNAMICBASE](https://learn.microsoft.com/en-us/cpp/build/reference/dynamicbase-use-address-space-layout-randomization), [/HIGHENTROPYVA](https://learn.microsoft.com/en-us/cpp/build/reference/highentropyva-support-64-bit-aslr)).

Kernel Windows mô tả các vùng của process bằng VAD (virtual address descriptor), giữ trong một cây cho mỗi process, xem được bằng lệnh `!vad` của debugger ([!vad](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-vad)). VAD đóng vai trò của VMA trên Linux, so sánh chi tiết nằm ở [mục 10 của vma.md](vma/vma.md#10-vma-trên-windows).

## 10. Ứng dụng trên Linux (MDD)

MDD là MetaDefender Drive. Code sản phẩm được chép nguyên file vào [`code/mdd/`](code/mdd/), nên link trỏ đúng số dòng.

### 10.1. RAM của cache kết quả

**Bài toán.** `mdproxy` quét từng file của một ổ đĩa, và một ổ Windows có nhiều file trùng nội dung. Để không gửi lại file đã quét trong cùng job, `InRunResultCache` giữ kết quả theo sha256. Mỗi entry là chuỗi JSON nén bằng zlib, dưới 1 KiB ([InRunResultCache.h dòng 12-29](code/mdd/InRunResultCache.h#L12-L29)). Tổng dung lượng các entry bị giới hạn bởi một ngân sách mà MDD tính theo RAM của máy. MDD làm tròn `MemTotal` lên bội 4 GiB. Dưới 24 GiB thì cache tắt, từ 24 GiB trở lên thì ngân sách là một phần tám con số đó ([InRunResultCacheBudget.h dòng 30-32](code/mdd/InRunResultCacheBudget.h#L30-L32), [InRunResultCacheBudget.cpp dòng 46-57](code/mdd/InRunResultCacheBudget.cpp#L46-L57)). `mdproxy` nhận ngân sách này trong task description của job ([InRunResultCache.cpp dòng 71-79](code/mdd/InRunResultCache.cpp#L71-L79)). Hết job, cache phải trả RAM về hệ thống, để `mdproxy` về lại kích thước lúc rảnh giữa hai lần quét ([dòng 46-49](code/mdd/InRunResultCache.h#L46-L49)). Nhưng `free()` hàng trăm nghìn khối nhỏ không làm RSS giảm (mục 5.4).

**Cách làm.** Destructor của job gọi `Release()` ([FileScanJob.h dòng 13-23](code/mdd/FileScanJob.h#L13-L23)). `Release()` làm hai việc ([InRunResultCache.cpp dòng 27-41](code/mdd/InRunResultCache.cpp#L27-L41)):

1. Swap map với một map rỗng tạm thời (`std::unordered_map<...>().swap(_results)`). Map tạm bị hủy ở cuối câu lệnh, kéo theo mọi entry và cả mảng bucket. `clear()` thì giữ lại mảng bucket.
2. Gọi `malloc_trim(0)` để trả lại các page nằm trọn trong chunk free (mục 5.4).

Chương trình dưới đây dựng lại cách làm này, không dùng code sản phẩm. Map có 200000 entry, key là chuỗi hex 64 ký tự, value là vector 300 tới 1000 byte. Biến thể `main` cho main thread thêm entry, biến thể `threads` cho 4 worker thread thêm entry. Sau mỗi bước, chương trình in `RssAnon`, `Anonymous`, số entry và số bucket, rồi in kích thước và RSS của từng heap:

<details>
<summary>Code</summary>

```cpp
// A per-job result cache (hex key -> small payload) released at job end:
// what clear(), swap with an empty map and malloc_trim(0) each give back,
// for entries made by the main thread or by 4 worker threads. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread result_cache.cpp -o /tmp/result_cache
//   taskset -c 2 /tmp/result_cache main | threads
// The probes use open/read and a static stdout buffer: they never call malloc.
#include <fcntl.h>
#include <malloc.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct packed {
    uint32_t raw_size;
    std::vector<uint8_t> bytes;
};
using cache = std::unordered_map<std::string, packed>;

const int n = 200000, workers = 4;
const unsigned long heap_max = 64UL << 20;

uint64_t mix(uint64_t x) {  // splitmix64: deterministic pseudo-random values
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

std::string key_of(int i) {  // 64 hex chars, like a sha256
    char hex[65];
    for (int w = 0; w < 4; w++)
        snprintf(hex + 16 * w, 17, "%016llx", (unsigned long long)mix(i * 4ULL + w));
    return std::string(hex, 64);
}

size_t payload_size(int i) { return 300 + mix(i + 1000000007ULL) % 701; }

packed payload_of(int i) {
    packed p{0, std::vector<uint8_t>(payload_size(i))};
    uint64_t r = mix(i);
    for (auto &b : p.bytes) b = (uint8_t)(r = mix(r));
    p.raw_size = (uint32_t)p.bytes.size() * 3;
    return p;
}

size_t chunk_of(size_t req) { return (req + 8 + 15) & ~size_t{15}; }

static char buf[1 << 20];
static char out_buf[1 << 12];

const char *load(const char *path) {
    int fd = open(path, O_RDONLY);
    long len = 0, r;
    while ((r = read(fd, buf + len, sizeof(buf) - 1 - len)) > 0) len += r;
    buf[len] = 0;
    close(fd);
    return buf;
}

unsigned long kib(const char *text, const char *key) {
    const char *p = strstr(text, key);
    return p ? strtoul(p + strlen(key), nullptr, 10) : 0;
}

void show(const char *step, const cache &c) {
    unsigned long rss_anon = kib(load("/proc/self/status"), "\nRssAnon:");
    unsigned long anon = kib(load("/proc/self/smaps_rollup"), "\nAnonymous:");
    printf("%-22s %9lu %9lu %7zu %7zu\n", step, rss_anon, anon, c.size(), c.bucket_count());
    fflush(stdout);
}

// size/Rss of [heap] and of each thread-arena heap (rw-p anon VMA on a 64 MiB boundary)
void heaps(const char *step) {
    printf("  heaps after %-5s (size/Rss KiB):", step);
    load("/proc/self/smaps");
    for (char *line = buf; *line; line = strchr(line, '\n') + 1) {
        unsigned long lo, hi;
        char perms[5];
        int at = 0;
        if (sscanf(line, "%lx-%lx %4s %*s %*s %*s%n", &lo, &hi, perms, &at) < 3 || !at)
            continue;
        const char *name = line + at + strspn(line + at, " ");
        bool arena = *name == '\n' && strcmp(perms, "rw-p") == 0 && lo % heap_max == 0;
        if (strncmp(name, "[heap]", 6) == 0 || arena)
            printf(" %s %lu/%lu", arena ? "arena" : "[heap]", (hi - lo) / 1024,
                   kib(line, "\nRss:"));
    }
    printf("\n");
    fflush(stdout);
}

int main(int argc, char **argv) {
    setvbuf(stdout, out_buf, _IOFBF, sizeof(out_buf));
    bool threads = argc > 1 && strcmp(argv[1], "threads") == 0;
    if (argc < 2 || (!threads && strcmp(argv[1], "main") != 0)) {
        fprintf(stderr, "usage: result_cache main|threads\n");
        return 2;
    }
    cache c;
    std::mutex m;
    printf("variant %s: %d entries\n", argv[1], n);
    printf("%-22s %9s %9s %7s %7s  (KiB)\n", "step", "RssAnon", "Anonymous", "size", "buckets");
    show("start", c);

    auto fill = [&](int from, int step) {
        for (int i = from; i < n; i += step) {
            std::string k = key_of(i);
            packed p = payload_of(i);
            std::lock_guard<std::mutex> lock(m);
            c.emplace(std::move(k), std::move(p));
        }
    };
    if (threads) {
        std::vector<std::thread> pool;
        for (int t = 0; t < workers; t++) pool.emplace_back(fill, t, workers);
        for (auto &t : pool) t.join();
    } else {
        fill(0, 1);
    }
    show("fill", c);
    heaps("fill");

    size_t chunks = 0;
    for (int i = 0; i < n; i++) chunks += chunk_of(65) + chunk_of(payload_size(i));
    // libstdc++ node: next pointer, the key/value pair, the cached hash
    size_t node = sizeof(void *) + sizeof(cache::value_type) + sizeof(size_t);
    chunks += n * chunk_of(node);
    size_t buckets = c.bucket_count() * sizeof(void *);

    c.clear();
    show("clear", c);
    cache().swap(c);
    show("swap", c);

    timespec t0, t1;
    rusage r0, r1;
    getrusage(RUSAGE_SELF, &r0);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int ret = malloc_trim(0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    getrusage(RUSAGE_SELF, &r1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    char label[48];
    snprintf(label, sizeof(label), "trim (ret %d, %.1f ms)", ret, ms);
    show(label, c);
    heaps("trim");
    auto cpu_ms = [](const timeval &a, const timeval &b) {
        return (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_usec - a.tv_usec) / 1e3;
    };
    printf("malloc_trim cpu: user %.1f ms, sys %.1f ms\n", cpu_ms(r0.ru_utime, r1.ru_utime),
           cpu_ms(r0.ru_stime, r1.ru_stime));

    printf("chunks: key %zu B, node %zu B, payload %zu-%zu B, total %zu KiB\n",
           chunk_of(65), chunk_of(node), chunk_of(300), chunk_of(1000), chunks / 1024);
    printf("bucket array %zu KiB, its mmap %zu KiB\n", buckets / 1024,
           ((chunk_of(buckets) + 8 + 4095) & ~size_t{4095}) / 1024);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread result_cache.cpp -o /tmp/result_cache
taskset -c 2 /tmp/result_cache main
# -> variant main: 200000 entries
# -> step                     RssAnon Anonymous    size buckets  (KiB)
# -> start                        176       200       0       1
# -> fill                      167072    167216  200000  351061
# ->   heaps after fill  (size/Rss KiB): [heap] 164356/164280
# -> clear                     167248    167248       0  351061
# -> swap                      164504    164504       0       1
# -> trim (ret 1, 72.6 ms)        932       824       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 164344/600
# -> malloc_trim cpu: user 63.6 ms, sys 9.0 ms
# -> chunks: key 80 B, node 96 B, payload 320-1008 B, total 164269 KiB
# -> bucket array 2742 KiB, its mmap 2744 KiB
taskset -c 2 /tmp/result_cache threads
# -> variant threads: 200000 entries
# -> step                     RssAnon Anonymous    size buckets  (KiB)
# -> start                        176       192       0       1
# -> fill                      167112    167264  200000  351061
# ->   heaps after fill  (size/Rss KiB): [heap] 132/12 arena 41032/41032 arena 41052/41052 arena 41080/41080 arena 41128/41128
# -> clear                     167288    167308       0  351061
# -> swap                      164564    164564       0       1
# -> trim (ret 1, 54.3 ms)      82952     82952       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 76/12 arena 41032/41032 arena 41052/132 arena 41080/41080 arena 41128/436
# -> malloc_trim cpu: user 49.2 ms, sys 5.0 ms
# -> chunks: key 80 B, node 96 B, payload 320-1008 B, total 164269 KiB
# -> bucket array 2742 KiB, its mmap 2744 KiB
for v in main threads; do
  taskset -c 2 strace -e trace=munmap,madvise,brk,write -o /tmp/result_cache.trace /tmp/result_cache $v >/dev/null
  awk -v v=$v '/write\(1, "  heaps after fill/ { ph = "clear+swap" } /write\(1, "swap/ { ph = "trim" }
    /write\(1, "trim/ { ph = "" }
    ph && /^(madvise|munmap|brk)\(/ { split($1, a, "("); k = v " " ph " " a[1]; n[k]++; len = $2 + 0
      s[k] += len; if (len > mx[k]) mx[k] = len }
    END { for (k in n) if (k ~ /brk$/) printf "%-26s %3d calls\n", k, n[k]
          else printf "%-26s %3d calls, %10d B in all, largest %10d B\n", k, n[k], s[k], mx[k] }' /tmp/result_cache.trace | sort
done
# -> main clear+swap munmap       1 calls,    2809856 B in all, largest    2809856 B
# -> main trim brk                1 calls
# -> main trim madvise           29 calls,  167608320 B in all, largest  166146048 B
# -> threads clear+swap munmap    1 calls,    2809856 B in all, largest    2809856 B
# -> threads trim brk             1 calls
# -> threads trim madvise        18 calls,   41418752 B in all, largest   41136128 B
for run in main threads "threads mxfast=0"; do
  set -- $run
  for i in 1 2 3 4 5; do env ${2:+GLIBC_TUNABLES=glibc.malloc.$2} taskset -c 2 /tmp/result_cache $1; done | awk -v v="$run" '
    function med(x, f,   s, i, j, t) {
      for (i = 1; i <= 5; i++) s[i] = x[i] + 0
      for (i = 2; i <= 5; i++) { t = s[i]; for (j = i - 1; j > 0 && s[j] > t; j--) s[j + 1] = s[j]; s[j + 1] = t }
      return sprintf(f " (" f "-" f ")", s[3], s[1], s[5]) }
    $1 == "trim" { n++; ms[n] = $4; anon[n] = $7 }
    $1 == "malloc_trim" { c++; user[c] = $4; sys[c] = $7 }
    /heaps after trim/ { k = 0; for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\/[0-9]+$/) { split($i, p, "/"); if (p[2] > 1024) k++ }
                         kept = kept " " k }
    END { printf "%-16s runs %d  trim ms %s  user ms %s  sys ms %s\n", v, n, med(ms, "%.1f"), med(user, "%.1f"), med(sys, "%.1f")
          printf "%-16s Anonymous after trim KiB %s  heaps still > 1 MiB Rss:%s\n", v, med(anon, "%d"), kept }'
done
# -> main             runs 5  trim ms 78.3 (75.0-83.8)  user ms 66.6 (65.0-67.9)  sys ms 11.1 (10.0-16.1)
# -> main             Anonymous after trim KiB 824 (820-824)  heaps still > 1 MiB Rss: 0 0 0 0 0
# -> threads          runs 5  trim ms 60.3 (53.9-66.2)  user ms 53.2 (50.9-58.4)  sys ms 7.0 (3.0-7.9)
# -> threads          Anonymous after trim KiB 82776 (41584-124184)  heaps still > 1 MiB Rss: 2 1 3 2 2
# -> threads mxfast=0 runs 5  trim ms 2.7 (1.8-3.7)  user ms 0.4 (0.0-0.6)  sys ms 2.1 (1.9-3.8)
# -> threads mxfast=0 Anonymous after trim KiB 1272 (1108-1320)  heaps still > 1 MiB Rss: 0 0 0 0 0
for run in "tcache_count=0 main" "tcache_count=0 threads" "arena_max=1 threads" "mxfast=0 threads"; do
  set -- $run
  echo "== glibc.malloc.$1 $2"
  GLIBC_TUNABLES=glibc.malloc.$1 taskset -c 2 /tmp/result_cache $2 | grep -E '^(clear|swap|trim)|heaps after trim'
done
# -> == glibc.malloc.tcache_count=0 main
# -> clear                     167244    167248       0  351061
# -> swap                      164504    164504       0       1
# -> trim (ret 1, 72.5 ms)        232       232       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 72/8
# -> == glibc.malloc.tcache_count=0 threads
# -> clear                     167304    167312       0  351061
# -> swap                      164568    164568       0       1
# -> trim (ret 1, 54.3 ms)     164568    164568       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 76/12 arena 41032/41032 arena 41052/41052 arena 41080/41080 arena 41124/41124
# -> == glibc.malloc.arena_max=1 threads
# -> clear                     167264    167276       0  351061
# -> swap                      164532    164532       0       1
# -> trim (ret 1, 75.2 ms)        916       904       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 164344/652
# -> == glibc.malloc.mxfast=0 threads
# -> clear                      86996     86900       0  351061
# -> swap                       84156     84156       0       1
# -> trim (ret 1, 2.6 ms)        2640      2560       0       1
# ->   heaps after trim  (size/Rss KiB): [heap] 76/12 arena 41032/1536 arena 41052/132 arena 41080/548 arena 41128/64
```

</details>

Từng bước:

- **Đầy**: 200000 entry dùng 164269 KiB chunk: key 80 byte, node của map 96 byte, value 320 tới 1008 byte. Mảng bucket có 351061 phần tử 8 byte, tức 2742 KiB, cấp bằng một `mmap()` 2744 KiB vì lớn hơn ngưỡng mmap.
- **`clear()`**: RSS không đổi, và số bucket vẫn là 351061.
- **Swap với map rỗng**: một `munmap()` 2809856 byte trả mảng bucket, `Anonymous` giảm đúng 2744 KiB. Các entry đã free nhưng vẫn nằm trong RSS.
- **`malloc_trim(0)` ở biến thể `main`**: `Anonymous` giảm từ 164504 xuống 824 KiB. glibc dùng 29 lệnh `madvise()`, lệnh lớn nhất dài 166146048 byte, nên `[heap]` vẫn dài 164344 KiB nhưng chỉ còn 600 KiB trong RAM. Không có lần thu `brk()` lớn nào, vì 7 entry mới nhất của mỗi cỡ nằm trong tcache, sát top chunk, chặn phần free nhập vào top chunk. Chạy lại với `glibc.malloc.tcache_count=0` thì `brk()` thu `[heap]` còn 72 KiB.
- **`malloc_trim(0)` ở biến thể `threads`**: còn 82952 KiB. Hai trong bốn arena giữ nguyên khoảng 41 MiB trong RAM. Ở các arena này, mọi chunk free đã gộp vào top chunk, và `malloc_trim()` không thu top chunk của arena khác main arena (mục 5.4). Qua 5 lần chạy, số arena còn giữ là 2, 1, 3, 2, 2, và `Anonymous` sau trim có trung vị 82776 KiB, trong khoảng 41584 tới 124184 KiB. Số arena còn giữ đổi theo lần chạy vì tcache. Main thread free mọi entry, và 7 chunk free đầu tiên của mỗi cỡ nằm lại trong tcache của main thread, vẫn tính là đang dùng. Arena nào có một chunk như vậy nằm sát top chunk thì phần free bên dưới không nhập được vào top chunk, và `malloc_trim()` bỏ page của nó bằng `madvise()`. Ở arena khác, mọi chunk free nhập vào top chunk và ở lại trong RAM.
- **`glibc.malloc.tcache_count=0`** (một lần chạy): không có chunk nào vào tcache. Ở biến thể `threads`, cả bốn arena giữ nguyên 41 MiB, vì ở cả bốn, mọi chunk free đều nhập vào top chunk.
- **`glibc.malloc.arena_max=1`** (một lần chạy): mọi entry nằm ở main arena và được trả hết.
- **`glibc.malloc.mxfast=0`**: không có fastbin, nên `free()` gộp chunk ngay. Chunk gộp sớm dài quá 64 KiB, và `heap_trim()` thu arena ngay trong `clear()`: lần chạy đơn cho thấy `Anonymous` đã còn 86900 KiB trước `malloc_trim()`. Qua 5 lần chạy, không arena nào còn giữ quá 1 MiB sau trim.
- **Thời gian**, 5 lần chạy trên CPU 2: `malloc_trim(0)` ở biến thể `main` mất trung vị 78.3 ms, trong khoảng 75.0 tới 83.8 ms, gồm 66.6 ms thời gian user và 11.1 ms thời gian kernel. Ở biến thể `threads`, nó mất 60.3 ms, trong đó 53.2 ms user. Cùng biến thể đó với `glibc.malloc.mxfast=0` chỉ còn 2.7 ms, 0.4 ms user. Vậy thời gian user là để gộp các chunk fastbin của key và node.

Entry trong `mdproxy` được cấp ở thread nào quyết định kết quả rơi vào biến thể nào. `Store()` được gọi ở cuối hàm quét một file, `FileScanWorker::Start()` ([FileScanWorker.cpp dòng 754](code/mdd/FileScanWorker.cpp#L754)). Hàm này chạy trong `FileScanTask::ProcessTask()` ([FileScanTask.cpp dòng 25-31](code/mdd/FileScanTask.cpp#L25-L31)), và `TaskProcessor` gọi `ProcessTask()` từ các thread trong pool của nó ([TaskProcessor.cpp dòng 91](code/mdd/TaskProcessor.cpp#L91), [dòng 153](code/mdd/TaskProcessor.cpp#L153)). Vậy entry được cấp trong arena của các thread quét, giống biến thể `threads`. Lab chỉ dựng lại cơ chế, RSS của `mdproxy` sau một job thật chưa được đo.

### 10.2. Thư mục cài đặt của mdd

**Bài toán.** Backend `mdd` khởi động `mdproxy`, một file thực thi nằm cùng thư mục cài đặt `/opt/ometadefender-drive`. `mdd` cần đường dẫn tới thư mục đó.

**Cách làm.** `mdd` lấy đường dẫn của `mdproxy` từ `dladdr()`. Vì `mdd` được chạy bằng `./mdd`, kết quả là `./mdproxy`, tính theo thư mục hiện tại của process. `GetModulePath()` gọi `dladdr()` với địa chỉ của chính nó, cắt `dli_fname` tới dấu `/` cuối cùng, và `GetMdProxyExePath()` nối thêm `/mdproxy` ([OsUtils_unix.cpp dòng 45-59](code/mdd/OsUtils_unix.cpp#L45-L59), [FilesystemUtils.h dòng 124-126](code/mdd/FilesystemUtils.h#L124-L126)). File này được build thẳng vào file thực thi `mdd` ([CMakeLists.txt dòng 249-252](code/mdd/CMakeLists.txt#L249-L252)). Với file thực thi chính, link map có tên rỗng, nên glibc trả `argv[0]` làm `dli_fname` ([dl-addr.c dòng 26-36](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c#L26-L36)). `mdd` được chạy bằng `cd /opt/ometadefender-drive` rồi `./mdd-run` hoặc `./mdd` ([lxde-startup dòng 11-18](code/mdd/lxde-startup#L11-L18)). `mdd-run.sh` cũng `cd` vào thư mục của chính nó rồi chạy `./mdd` ([mdd-run.sh dòng 18-21](code/mdd/mdd-run.sh#L18-L21), [dòng 61](code/mdd/mdd-run.sh#L61)). Vậy `argv[0]` là `./mdd`.

Chương trình dưới đây hỏi `dladdr()` về một hàm của chương trình chính, một hàm của thư viện `libdemo.so`, và `printf()`. Nó in thêm `argv[0]`, thư mục hiện tại, `/proc/self/exe`, và đường dẫn tới `mdproxy` theo đúng cách `GetModulePath()` tính. Năm lần chạy chỉ đổi cách gọi chương trình, và mỗi lần in nhãn của nó trước: (a) đường dẫn tuyệt đối, (b) `./dladdr_demo` trong `/tmp`, (c) tên trần tìm qua `PATH`, (d) qua symlink, (e) `exec -a fake_name`:

<details>
<summary>Code</summary>

```cpp
// Shared library for dladdr_demo.cpp. Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -shared -fPIC libdemo.cpp -o /tmp/libdemo.so
extern "C" int lib_fn() { return 42; }
```

```cpp
// Which file holds a function: dladdr() for a function of the main program,
// one of libdemo.so and printf, compared with argv[0], the cwd,
// /proc/self/exe and /proc/self/maps; then the install directory computed
// the way the product does it (dli_fname up to the last '/').
// Build (after libdemo.cpp) and run:
//   g++ -std=c++17 -O2 -Wall -Wextra dladdr_demo.cpp -o /tmp/dladdr_demo -L/tmp -ldemo -Wl,-rpath,/tmp
//   /tmp/dladdr_demo
#include <dlfcn.h>
#include <unistd.h>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

extern "C" int lib_fn();

// same rule as the product: keep everything before the last '/'
std::string dir_of(const std::string& s) {
    return s.substr(0, s.find_last_of("/\\"));
}

std::string module_dir() {
    Dl_info info;
    if (dladdr(reinterpret_cast<const void*>(module_dir), &info) == 0) return {};
    return dir_of(info.dli_fname);
}

// start of the first maps line of the file that holds addr
uintptr_t first_map_start(uintptr_t addr) {
    std::ifstream maps("/proc/self/maps");
    std::string line, path;
    uintptr_t first = 0;
    while (std::getline(maps, line)) {
        std::istringstream in(line);
        std::string range, perms, off, dev, inode, name;
        in >> range >> perms >> off >> dev >> inode >> name;
        uintptr_t lo = std::stoul(range, nullptr, 16);
        uintptr_t hi = std::stoul(range.substr(range.find('-') + 1), nullptr, 16);
        if (addr >= lo && addr < hi) path = name;
    }
    maps.clear();
    maps.seekg(0);
    while (std::getline(maps, line))
        if (line.size() > path.size() &&
            line.compare(line.size() - path.size(), path.size(), path) == 0) {
            first = std::stoul(line, nullptr, 16);
            break;
        }
    return first;
}

int main(int, char** argv) {
    char cwd[PATH_MAX], exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n < 0 ? 0 : n] = 0;
    printf("argv[0]         %s\n", argv[0]);
    printf("getcwd          %s\n", getcwd(cwd, sizeof cwd));
    printf("/proc/self/exe  %s\n", exe);

    struct { const char* who; const void* addr; } fns[] = {
        {"module_dir", reinterpret_cast<const void*>(module_dir)},
        {"lib_fn", reinterpret_cast<const void*>(lib_fn)},
        {"printf", reinterpret_cast<const void*>(printf)},
    };
    Dl_info info[3];
    printf("%-11s %-14s %-14s %s\n", "fn", "addr", "dli_saddr", "dli_sname");
    for (int i = 0; i < 3; i++) {
        dladdr(fns[i].addr, &info[i]);
        printf("%-11s %-14p %-14p %s\n", fns[i].who, fns[i].addr,
               info[i].dli_saddr, info[i].dli_sname ? info[i].dli_sname : "(null)");
    }
    printf("%-11s %-14s %-14s %s\n", "fn", "dli_fbase", "maps start", "dli_fname");
    for (int i = 0; i < 3; i++)
        printf("%-11s %-14p 0x%-12lx %s\n", fns[i].who, info[i].dli_fbase,
               first_map_start(reinterpret_cast<uintptr_t>(fns[i].addr)),
               info[i].dli_fname);
    printf("module_dir() + \"/mdproxy\"  %s\n", (module_dir() + "/mdproxy").c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -shared -fPIC libdemo.cpp -o /tmp/libdemo.so
g++ -std=c++17 -O2 -Wall -Wextra dladdr_demo.cpp -o /tmp/dladdr_demo -L/tmp -ldemo -Wl,-rpath,/tmp
echo '(a) absolute path'; (cd /tmp && /tmp/dladdr_demo)
# -> (a) absolute path
# -> argv[0]         /tmp/dladdr_demo
# -> getcwd          /tmp
# -> /proc/self/exe  /tmp/dladdr_demo
# -> fn          addr           dli_saddr      dli_sname
# -> module_dir  0x586cbf6fbc90 (nil)          (null)
# -> lib_fn      0x714f4b1d1100 0x714f4b1d1100 lib_fn
# -> printf      0x714f4ada8680 0x714f4ada8680 _IO_printf
# -> fn          dli_fbase      maps start     dli_fname
# -> module_dir  0x586cbf6f9000 0x586cbf6f9000 /tmp/dladdr_demo
# -> lib_fn      0x714f4b1d0000 0x714f4b1d0000 /tmp/libdemo.so
# -> printf      0x714f4ad48000 0x714f4ad48000 /lib/x86_64-linux-gnu/libc.so.6
# -> module_dir() + "/mdproxy"  /tmp/mdproxy
nm -C /tmp/dladdr_demo | grep ' T module_dir'; nm -D -C /tmp/dladdr_demo | grep -c module_dir
# -> 0000000000002c90 T module_dir[abi:cxx11]()
# -> 0
nm -D /lib/x86_64-linux-gnu/libc.so.6 | grep -E ' (_IO_printf|printf)@'
# -> 0000000000060680 T _IO_printf@@GLIBC_2.2.5
# -> 0000000000060680 T printf@@GLIBC_2.2.5
readlink /lib; /sbin/ldconfig -p | awk '/libc.so.6 \(libc6,x86-64/{print $1, $NF}'
# -> usr/lib
# -> libc.so.6 /lib/x86_64-linux-gnu/libc.so.6
echo '(b) ./dladdr_demo'; (cd /tmp && ./dladdr_demo) | grep -E '^(argv|getcwd|/proc|module_dir)'
# -> (b) ./dladdr_demo
# -> argv[0]         ./dladdr_demo
# -> getcwd          /tmp
# -> /proc/self/exe  /tmp/dladdr_demo
# -> module_dir  0x59efde6d6c90 (nil)          (null)
# -> module_dir  0x59efde6d4000 0x59efde6d4000 ./dladdr_demo
# -> module_dir() + "/mdproxy"  ./mdproxy
echo '(c) bare name via PATH'; (cd / && PATH=/tmp:/usr/bin:/bin dladdr_demo) | grep -E '^(argv|getcwd|/proc|module_dir)'
# -> (c) bare name via PATH
# -> argv[0]         dladdr_demo
# -> getcwd          /
# -> /proc/self/exe  /tmp/dladdr_demo
# -> module_dir  0x62245d8e8c90 (nil)          (null)
# -> module_dir  0x62245d8e6000 0x62245d8e6000 dladdr_demo
# -> module_dir() + "/mdproxy"  dladdr_demo/mdproxy
echo '(d) symlink'; mkdir -p /tmp/dl_bin && ln -sfn /tmp/dladdr_demo /tmp/dl_bin/dl_link; (cd / && /tmp/dl_bin/dl_link) | grep -E '^(argv|getcwd|/proc|module_dir)'
# -> (d) symlink
# -> argv[0]         /tmp/dl_bin/dl_link
# -> getcwd          /
# -> /proc/self/exe  /tmp/dladdr_demo
# -> module_dir  0x630e5276cc90 (nil)          (null)
# -> module_dir  0x630e5276a000 0x630e5276a000 /tmp/dl_bin/dl_link
# -> module_dir() + "/mdproxy"  /tmp/dl_bin/mdproxy
echo '(e) exec -a fake_name'; (cd / && bash -c 'exec -a fake_name /tmp/dladdr_demo') | grep -E '^(argv|getcwd|/proc|module_dir)'
# -> (e) exec -a fake_name
# -> argv[0]         fake_name
# -> getcwd          /
# -> /proc/self/exe  /tmp/dladdr_demo
# -> module_dir  0x578d7751fc90 (nil)          (null)
# -> module_dir  0x578d7751d000 0x578d7751d000 fake_name
# -> module_dir() + "/mdproxy"  fake_name/mdproxy
```

</details>

Những gì output cho thấy:

- **Với chương trình chính, `dli_fname` là `argv[0]` nguyên văn** ở cả năm cách gọi: đường dẫn tuyệt đối, `./dladdr_demo`, tên trần tìm qua `PATH`, đường dẫn của symlink, và `fake_name` do `exec -a` đặt.
- **Với thư viện, `dli_fname` là đường dẫn mà `ld.so` đã mở**: `/tmp/libdemo.so` theo rpath, và `/lib/x86_64-linux-gnu/libc.so.6` theo `ld.so.cache`. Maps in `/usr/lib/...` cho libc, vì `/lib` là symlink tới `usr/lib`, và kernel in đường dẫn đã giải symlink.
- **`dli_fbase` luôn bằng điểm đầu dòng maps đầu tiên của file**, kể cả khi tên sai.
- **Hàm `module_dir` của chương trình chính không có tên trong kết quả**, vì `dladdr()` chỉ tìm trong bảng symbol động ([dl-addr.c dòng 38-40](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c#L38-L40)), và hàm không được export. `printf` được báo bằng tên alias `_IO_printf`, cùng địa chỉ.
- **Đường dẫn tới `mdproxy`** đúng ở lần chạy (a). Ở (b), cách gọi của sản phẩm, nó là `./mdproxy`. Ở (c) nó thành `dladdr_demo/mdproxy`, vì `argv[0]` không có dấu `/`. Ở (d) nó trỏ vào thư mục của symlink. Ở (e) nó là `fake_name/mdproxy`.
- **`/proc/self/exe` luôn là `/tmp/dladdr_demo`**, đường dẫn thật mà kernel giữ cho file thực thi.

Cách làm của `mdd` đúng khi thư mục hiện tại của process là thư mục cài đặt, điều mà `lxde-startup` và `mdd-run.sh` đảm bảo lúc khởi động. Cần đường dẫn không phụ thuộc cách gọi thì đọc `readlink("/proc/self/exe")`.

### 10.3. Đọc core trong support package

**Bài toán.** Khi cần điều tra `mdd` trên một Drive, script tạo support package tìm process `mdd` và chụp nó bằng `gcore` ([gen-support-package.sh dòng 22-33](code/mdd/gen-support-package.sh#L22-L33)). Kỹ sư mở core trên một máy khác, sau đó nhiều ngày. Địa chỉ của mọi module trong core là địa chỉ ngẫu nhiên của lần chạy đó (mục 4), và code của các file thường không nằm trong core. gdb phải biết module nào nằm ở đâu, và lấy code từ đâu.

**Cách làm.** Core là một file ELF. Mỗi mapping được lưu thành một `PT_LOAD`, mang địa chỉ ảo của mapping đó. Phần note chứa thanh ghi (`NT_PRSTATUS`), auxv (`NT_AUXV`), và `NT_FILE`: bảng mọi file mapping, mỗi dòng gồm điểm đầu, điểm cuối, offset trong file, rồi đường dẫn ([binfmt_elf.c dòng 1567-1578](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1567-L1578)). Bảng này chính là các dòng file của maps.

Mapping nào được lưu do `/proc/<pid>/coredump_filter` quyết định. Mặc định là `0x33`: mapping anonymous private, anonymous shared, ELF header của file, và hugetlb private ([sched/coredump.h dòng 34-58](https://github.com/torvalds/linux/blob/v6.8/include/linux/sched/coredump.h#L34-L58)). Với file mapping bắt đầu bằng ELF header, kernel chỉ lưu page đầu ([coredump.c dòng 1069-1146](https://github.com/torvalds/linux/blob/v6.8/fs/coredump.c#L1069-L1146)). `gcore` của gdb đọc cùng bộ lọc, nhưng lưu cả mapping đó ([linux-tdep.c dòng 752-777](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release#l752)). Chương trình còn có thể loại một mapping khỏi core bằng `madvise(MADV_DONTDUMP)`, như `mdd` làm với mật khẩu ([mục 9.2 của vma.md](vma/vma.md#92-giữ-mật-khẩu-ngoài-core-dump)). Code của các file không nằm trong core, nên gdb đọc nó từ chính các file trên đĩa, nhờ bảng `NT_FILE` ([corelow.c dòng 804-855](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/corelow.c;hb=gdb-12.1-release#l804)).

Chương trình dưới đây đặt một chuỗi đánh dấu lên heap, gọi ba hàm lồng nhau rồi dừng. Nó gọi `prctl(PR_SET_PTRACER)`, vì máy đo chỉ cho gdb attach vào process con của nó. Trong support package, `gcore` chạy bằng root nên không cần bước này. Lệnh đi kèm chụp process bằng `gcore`, mổ core bằng `readelf`, `od` và `grep`, mở core bằng gdb, rồi mở lại cùng core với hai bản build lại của chương trình:

<details>
<summary>Code</summary>

```cpp
// What a core file written by gcore keeps of the address space. The program
// lets any process ptrace it (needed under yama ptrace_scope=1), puts a
// marker string on the heap, copies its maps to /tmp/core_demo.maps, prints
// "ready" and blocks in outer -> middle -> wait_here until it is killed.
// -DEXTRA_FN adds a function in front; -DSWAP defines outer before middle.
// Build and run:
//   g++ -std=c++17 -O0 -g -Wall -Wextra core_demo.cpp -o /tmp/core_demo
//   /tmp/core_demo > /tmp/core_demo.out &
#include <sys/prctl.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <fstream>

#ifdef EXTRA_FN
int extra(int x) { return x * 3 + 1; }
#endif

void wait_here(const char* marker) {
    printf("marker %p %s\nready\n", static_cast<const void*>(marker), marker);
    fflush(stdout);
    pause();
}

#ifdef SWAP
void middle(const char* marker);
void outer(const char* marker) { middle(marker); }
void middle(const char* marker) { wait_here(marker); }
#else
void middle(const char* marker) { wait_here(marker); }
void outer(const char* marker) { middle(marker); }
#endif

int main() {
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);
    char* marker = strdup("CORE-DEMO-MARKER");
    std::ifstream in("/proc/self/maps");
    std::ofstream("/tmp/core_demo.maps") << in.rdbuf();
    printf("pid %d\n", static_cast<int>(getpid()));
    outer(marker);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O0 -g -Wall -Wextra core_demo.cpp -o /tmp/core_demo
/tmp/core_demo > /tmp/core_demo.out & pid=$!
until grep -q ready /tmp/core_demo.out; do sleep 0.1; done; cat /tmp/core_demo.out
# -> pid 371523
# -> marker 0x62356a372eb0 CORE-DEMO-MARKER
# -> ready
cat /proc/$pid/coredump_filter; grep -E '^Vm(Size|RSS)' /proc/$pid/status
# -> 00000033
# -> VmSize:	    6056 kB
# -> VmRSS:	    3168 kB
cat /proc/$pid/smaps > /tmp/core_demo.smaps
gcore -o /tmp/core_demo.core $pid 2>&1 | grep -E '^(Saved|warning)'
# -> warning: Memory read failed for corefile section, 4096 bytes at 0xffffffffff600000.
# -> Saved corefile /tmp/core_demo.core.371523
kill $pid; core=/tmp/core_demo.core.$pid; stat -c '%s bytes' $core
# -> 1389992 bytes
readelf -n $core | grep -E '^ +(CORE|LINUX|GDB) '
# ->   CORE                 0x00000088	NT_PRPSINFO (prpsinfo structure)
# ->   CORE                 0x00000150	NT_PRSTATUS (prstatus structure)
# ->   CORE                 0x00000200	NT_FPREGSET (floating point registers)
# ->   LINUX                0x00000a88	NT_X86_XSTATE (x86 XSAVE extended state)
# ->   CORE                 0x00000080	NT_SIGINFO (siginfo_t data)
# ->   CORE                 0x00000170	NT_AUXV (auxiliary vector)
# ->   CORE                 0x000007ae	NT_FILE (mapped files)
# ->   GDB                  0x00001f85	NT_GDB_TDESC (GDB XML target description)
readelf -n $core | grep -A3 'NT_FILE'
# ->   CORE                 0x000007ae	NT_FILE (mapped files)
# ->     Page size: 1
# ->                  Start                 End         Page Offset
# ->     0x0000623569352000  0x0000623569353000  0x0000000000000000
readelf -n $core | awk '/^ +0x/{s=$1; e=$2; o=$3; getline; print s, e, o, $1}' | sed -E 's/0x0*([0-9a-f])/\1/g' > /tmp/core_demo.ntfile
awk '$5 != 0 {split($1, r, "-"); print r[1], r[2], $3, $6}' /tmp/core_demo.maps | sed -E 's/ 0+([0-9a-f])/ \1/' > /tmp/core_demo.mapsfile
diff /tmp/core_demo.ntfile /tmp/core_demo.mapsfile && wc -l < /tmp/core_demo.ntfile
# -> 32
grep -E 'core_demo|libc' /tmp/core_demo.ntfile
# -> 623569352000 623569353000 0 /tmp/core_demo
# -> 623569353000 623569354000 1000 /tmp/core_demo
# -> 623569354000 623569355000 2000 /tmp/core_demo
# -> 623569355000 623569356000 2000 /tmp/core_demo
# -> 623569356000 623569357000 3000 /tmp/core_demo
# -> 7a0089425000 7a008944d000 0 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008944d000 7a00895e2000 28000 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a00895e2000 7a008963a000 1bd000 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963a000 7a008963b000 215000 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963b000 7a008963f000 215000 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963f000 7a0089641000 219000 /usr/lib/x86_64-linux-gnu/libc.so.6
readelf -lW $core | grep -E '^ +(Type|NOTE|LOAD)'; wc -l < /tmp/core_demo.maps
# ->   Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align
# ->   NOTE           0x14f628 0x0000000000000000 0x0000000000000000 0x003824 0x000000 R   0x1
# ->   LOAD           0x000628 0x0000623569352000 0x0000000000000000 0x001000 0x001000 R   0x1
# ->   LOAD           0x001628 0x0000623569355000 0x0000000000000000 0x001000 0x001000 R   0x1
# ->   LOAD           0x002628 0x0000623569356000 0x0000000000000000 0x001000 0x001000 RW  0x1
# ->   LOAD           0x003628 0x000062356a361000 0x0000000000000000 0x021000 0x021000 RW  0x1
# ->   LOAD           0x024628 0x00007a008933a000 0x0000000000000000 0x004000 0x004000 RW  0x1
# ->   LOAD           0x028628 0x00007a008933e000 0x0000000000000000 0x00e000 0x00e000 R   0x1
# ->   LOAD           0x036628 0x00007a0089423000 0x0000000000000000 0x001000 0x001000 R   0x1
# ->   LOAD           0x037628 0x00007a0089424000 0x0000000000000000 0x001000 0x001000 RW  0x1
# ->   LOAD           0x038628 0x00007a0089425000 0x0000000000000000 0x028000 0x028000 R   0x1
# ->   LOAD           0x060628 0x00007a008963b000 0x0000000000000000 0x004000 0x004000 R   0x1
# ->   LOAD           0x064628 0x00007a008963f000 0x0000000000000000 0x002000 0x002000 RW  0x1
# ->   LOAD           0x066628 0x00007a0089641000 0x0000000000000000 0x00d000 0x00d000 RW  0x1
# ->   LOAD           0x073628 0x00007a008964e000 0x0000000000000000 0x003000 0x003000 R   0x1
# ->   LOAD           0x076628 0x00007a008966c000 0x0000000000000000 0x001000 0x001000 R   0x1
# ->   LOAD           0x077628 0x00007a008966d000 0x0000000000000000 0x001000 0x001000 RW  0x1
# ->   LOAD           0x078628 0x00007a008966e000 0x0000000000000000 0x09a000 0x09a000 R   0x1
# ->   LOAD           0x112628 0x00007a0089889000 0x0000000000000000 0x00b000 0x00b000 R   0x1
# ->   LOAD           0x11d628 0x00007a0089894000 0x0000000000000000 0x003000 0x003000 RW  0x1
# ->   LOAD           0x120628 0x00007a0089897000 0x0000000000000000 0x003000 0x003000 RW  0x1
# ->   LOAD           0x123628 0x00007a00898ad000 0x0000000000000000 0x002000 0x002000 RW  0x1
# ->   LOAD           0x125628 0x00007a00898af000 0x0000000000000000 0x002000 0x002000 R   0x1
# ->   LOAD           0x127628 0x00007a00898e7000 0x0000000000000000 0x002000 0x002000 R   0x1
# ->   LOAD           0x129628 0x00007a00898e9000 0x0000000000000000 0x002000 0x002000 RW  0x1
# ->   LOAD           0x12b628 0x00007fffc7508000 0x0000000000000000 0x021000 0x021000 RW  0x1
# ->   LOAD           0x14c628 0x00007fffc75bb000 0x0000000000000000 0x002000 0x002000 R E 0x1
# ->   LOAD           0x14e628 0xffffffffff600000 0x0000000000000000 0x001000 0x001000 R E 0x1
# -> 41
awk '/^[0-9a-f]+-/{r=$1; p=$2; n=$6} /^Anonymous:/{print r, p, $2, n}' /tmp/core_demo.smaps | grep -E 'core_demo|libc|heap|stack|vvar|vdso'
# -> 623569352000-623569353000 r--p 0 /tmp/core_demo
# -> 623569353000-623569354000 r-xp 0 /tmp/core_demo
# -> 623569354000-623569355000 r--p 0 /tmp/core_demo
# -> 623569355000-623569356000 r--p 4 /tmp/core_demo
# -> 623569356000-623569357000 rw-p 4 /tmp/core_demo
# -> 62356a361000-62356a382000 rw-p 24 [heap]
# -> 7a0089425000-7a008944d000 r--p 0 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008944d000-7a00895e2000 r-xp 0 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a00895e2000-7a008963a000 r--p 0 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963a000-7a008963b000 ---p 0 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963b000-7a008963f000 r--p 16 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7a008963f000-7a0089641000 rw-p 8 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 7fffc7508000-7fffc7529000 rw-p 12 [stack]
# -> 7fffc75b7000-7fffc75bb000 r--p 0 [vvar]
# -> 7fffc75bb000-7fffc75bd000 r-xp 0 [vdso]
awk '/\[vvar\]/{f=1} f && /^VmFlags/{print; exit}' /tmp/core_demo.smaps
# -> VmFlags: rd mr pf io de dd sd 
awk '$3=="0"{print $1, $4}' /tmp/core_demo.ntfile | { t=0; while read v p; do s=$(readelf -lW $core | awk -v v=$(printf '0x%016x' 0x$v) '$1=="LOAD" && $3==v {print $5}'); echo "$s $p"; t=$((t+s)); done; echo "sum $t"; }
# -> 0x001000 /tmp/core_demo
# -> 0x00e000 /usr/lib/x86_64-linux-gnu/libm.so.6
# -> 0x028000 /usr/lib/x86_64-linux-gnu/libc.so.6
# -> 0x003000 /usr/lib/x86_64-linux-gnu/libgcc_s.so.1
# -> 0x09a000 /usr/lib/x86_64-linux-gnu/libstdc++.so.6.0.30
# -> 0x002000 /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2
# -> sum 876544
od -A x -t x1 -j $(readelf -lW $core | awk '$1=="LOAD"{print $2; exit}') -N 16 $core | head -1
# -> 000628 7f 45 4c 46 02 01 01 00 00 00 00 00 00 00 00 00
od -A x -t x1 -j $(readelf -lW $core | awk '$3=="0xffffffffff600000"{print $2}') -N 4096 $core
# -> 14e628 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 14f628
echo "LOAD FileSiz sum $(( $(readelf -lW $core | awk '$1=="LOAD"{printf "+%s", $5}') ))"
# -> LOAD FileSiz sum 1372160
readelf -hW $core | grep -E 'program headers|section headers|Number of'
# ->   Start of program headers:          64 (bytes into file)
# ->   Start of section headers:          1388136 (bytes into file)
# ->   Size of program headers:           56 (bytes)
# ->   Number of program headers:         27
# ->   Size of section headers:           64 (bytes)
# ->   Number of section headers:         29
m=$(awk '/^marker/{print $2}' /tmp/core_demo.out); hs=0x$(awk '/\[heap\]/{split($1, r, "-"); print r[1]}' /tmp/core_demo.maps)
ho=$(readelf -lW $core | awk -v v=$(printf '0x%016x' $hs) '$1=="LOAD" && $3==v {print $2}'); echo "expected $(( ho + m - hs ))"
# -> expected 87256
grep -boa CORE-DEMO-MARKER $core; grep -boa CORE-DEMO-MARKER /tmp/core_demo
# -> 5696:CORE-DEMO-MARKER
# -> 87256:CORE-DEMO-MARKER
# -> 96489:CORE-DEMO-MARKER
# -> 8216:CORE-DEMO-MARKER
gdb -q -batch -ex bt -ex 'x/2i $pc' -ex 'info sharedlibrary' /tmp/core_demo $core 2>&1 | grep -vE '^\[|^Using host|No such file'
# -> Core was generated by `/tmp/core_demo'.
# -> #0  0x00007a008950f537 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> #0  0x00007a008950f537 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> #1  0x000062356935332c in wait_here (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:22
# -> #2  0x000062356935334b in middle (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:30
# -> #3  0x000062356935336a in outer (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:31
# -> #4  0x000062356935345c in main () at core_demo.cpp:40
# -> => 0x7a008950f537 <__libc_pause+23>:	cmp    $0xfffffffffffff000,%rax
# ->    0x7a008950f53d <__libc_pause+29>:	ja     0x7a008950f570 <__libc_pause+80>
# -> From                To                  Syms Read   Shared Object Library
# -> 0x00007a0089710420  0x00007a0089818fc2  Yes (*)     /lib/x86_64-linux-gnu/libstdc++.so.6
# -> 0x00007a0089651660  0x00007a0089667805  Yes (*)     /lib/x86_64-linux-gnu/libgcc_s.so.1
# -> 0x00007a008944d700  0x00007a00895df9bd  Yes         /lib/x86_64-linux-gnu/libc.so.6
# -> 0x00007a008934c3a0  0x00007a00893c78c8  Yes         /lib/x86_64-linux-gnu/libm.so.6
# -> 0x00007a00898b1090  0x00007a00898da335  Yes         /lib64/ld-linux-x86-64.so.2
# -> (*): Shared library is missing debugging information.
cp /tmp/core_demo /tmp/core_demo.orig
sleep 1; g++ -std=c++17 -O0 -g -Wall -Wextra -DEXTRA_FN core_demo.cpp -o /tmp/core_demo
gdb -q -batch -ex bt /tmp/core_demo $core 2>&1 | grep -vE '^\[|^Using host|No such file' | head -8
# -> 
# -> warning: exec file is newer than core file.
# -> Core was generated by `/tmp/core_demo'.
# -> #0  0x00007a008950f537 in ?? ()
# -> #0  0x00007a008950f537 in ?? ()
# -> #1  0x000062356935332c in ?? ()
# -> #2  0x00007fffc7527840 in ?? ()
# -> #3  0x000062356a372eb0 in ?? ()
diff <(readelf -lW /tmp/core_demo.orig | grep LOAD) <(readelf -lW /tmp/core_demo | grep LOAD)
# -> 2,3c2,3
# -> <   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x00051d 0x00051d R E 0x1000
# -> <   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x00024b 0x00024b R   0x1000
# -> ---
# -> >   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x000535 0x000535 R E 0x1000
# -> >   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x000273 0x000273 R   0x1000
g++ -std=c++17 -O0 -g -Wall -Wextra -DSWAP core_demo.cpp -o /tmp/core_demo
gdb -q -batch -ex bt /tmp/core_demo $core 2>&1 | grep -vE '^\[|^Using host|No such file'
# -> 
# -> warning: exec file is newer than core file.
# -> Core was generated by `/tmp/core_demo'.
# -> #0  0x00007a008950f537 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> #0  0x00007a008950f537 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> #1  0x000062356935332c in wait_here (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:22
# -> #2  0x000062356935334b in outer (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:27
# -> #3  0x000062356935336a in middle (marker=0x62356a372eb0 "CORE-DEMO-MARKER") at core_demo.cpp:28
# -> #4  0x000062356935345c in main () at core_demo.cpp:40
cmp <(readelf -lW /tmp/core_demo.orig) <(readelf -lW /tmp/core_demo) && echo "same program headers"
# -> same program headers
nm -C /tmp/core_demo.orig | grep -E ' T (middle|outer)'; nm -C /tmp/core_demo | grep -E ' T (middle|outer)'
# -> 000000000000134e T outer(char const*)
# -> 000000000000132f T middle(char const*)
# -> 000000000000132f T outer(char const*)
# -> 000000000000134e T middle(char const*)
readelf -n /tmp/core_demo.orig /tmp/core_demo | grep -E '^File|Build ID'
# -> File: /tmp/core_demo.orig
# ->     Build ID: 1cb16b302a05d48aadbbd2f23564ad6676627c69
# -> File: /tmp/core_demo
# ->     Build ID: 2e3e8d9d938a25d77a2603aa4a5b34113311073d
```

</details>

Những gì core chứa:

- **`coredump_filter` là `00000033`.** Core chỉ dài 1389992 byte, khoảng 1357 KiB, tức 22% của `VmSize` 6056 KiB, vì core không chứa code của các file (gạch đầu dòng thứ ba).
- **`NT_FILE` có 32 dòng, trùng hoàn toàn với các dòng file của maps**, kể cả page `---p` của libc. gcore ghi `Page size: 1`, nên cột readelf gọi là `Page Offset` thật ra tính bằng byte ([linux-tdep.c dòng 1702-1704](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release#l1702)). Core do kernel ghi dùng page size 4096, và cột đó tính bằng page ([binfmt_elf.c dòng 1634-1643](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1634-L1643)). Bộ parse phải nhân cột offset với trường page size (bố cục byte ở cuối mục).
- **26 `PT_LOAD` cho 41 dòng maps.** Mapping code của file không có `PT_LOAD` nào. Mapping bắt đầu bằng ELF header được lưu nguyên, ví dụ 0x28000 byte của libc: sáu mapping như vậy chiếm 876544 trên 1372160 byte dữ liệu. Heap và stack được lưu nguyên. `[vvar]` có cờ `VM_IO` nên không bao giờ được lưu. `[vsyscall]` không đọc được, nên gcore cảnh báo và ghi 4096 byte 0.
- **Chuỗi đánh dấu nằm đúng ở offset 87256 của core**, như phép tính từ `PT_LOAD` của heap: nội dung heap được lưu.
- **gdb in đúng backtrace** từ `__libc_pause` tới `main`, kèm đối số đọc từ heap trong core. `x/2i $pc` đọc code của libc, phần không có trong core, từ file libc trên đĩa. Danh sách thư viện lấy từ link map của `ld.so` trong bộ nhớ đã lưu, nên mang đường dẫn `/lib/...` thay cho `/usr/lib/...` của `NT_FILE`.

Khi binary không khớp:

- **Build lại với một hàm thêm vào**: program header đổi, gdb không đặt được file thực thi vào đúng địa chỉ, và mọi frame thành `??`. gdb so program header trong core với program header của file để tính địa chỉ nạp ([solib-svr4.c dòng 2466-2822](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/solib-svr4.c;hb=gdb-12.1-release#l2466)).
- **Build lại với hai hàm đổi chỗ**: program header giữ nguyên, nên gdb chấp nhận file và in một backtrace sạch nhưng sai, với `outer` và `middle` đổi chỗ. Cảnh báo duy nhất là `exec file is newer than core file`, so theo thời gian sửa file ([corefile.c dòng 131-144](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/corefile.c;hb=gdb-12.1-release#l131)). Hai bản build có build-id khác nhau, nhưng gdb 12.1 không so build-id khi file thực thi được chỉ trên dòng lệnh.

Vì vậy, để đọc core từ support package, kỹ sư cần đúng bản `mdd` và các thư viện của build đang chạy trên Drive, kèm file debug của build đó. gdb không tự phát hiện mọi trường hợp lệch build.

Bố cục byte của `NT_FILE` đủ đơn giản để tự viết bộ parse. Lệnh dưới đây chạy lại chương trình, chụp core mới bằng `gcore`, rồi in phần đầu của note này bằng `od`. Pid và địa chỉ vì vậy khác lần chạy ở trên. `grep -obUa ELIFCORE` tìm note: type `0x46494c45` nằm trong file theo thứ tự little-endian, tức bốn byte chữ `ELIF`, ngay trước tên `CORE`:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O0 -g -Wall -Wextra core_demo.cpp -o /tmp/core_demo
: > /tmp/core_demo.out; /tmp/core_demo > /tmp/core_demo.out & pid=$!
until grep -q ready /tmp/core_demo.out; do sleep 0.1; done; gcore -o /tmp/core_demo.core $pid 2>&1 | grep '^Saved'
# -> Saved corefile /tmp/core_demo.core.633968
kill $pid; core=/tmp/core_demo.core.$pid; readelf -n $core | grep NT_FILE; readelf -lW $core | awk '$1=="NOTE"{print "NOTE segment", $2, "size", $5}'
# ->   CORE                 0x000007ae	NT_FILE (mapped files)
# -> NOTE segment 0x150628 size 0x003824
h=$(( $(grep -obUa ELIFCORE $core | cut -d: -f1) - 8 )); printf 'NT_FILE header at %d = 0x%x\n' $h $h
# -> NT_FILE header at 1382128 = 0x1516f0
od -A d -t x4 -j $h -N 12 $core
# -> 1382128 00000005 000007ae 46494c45
# -> 1382140
od -A d -c -j $(( h + 12 )) -N 8 $core
# -> 1382140   C   O   R   E  \0  \0  \0  \0
# -> 1382148
d=$(( h + 20 )); od -A d -t x8 -j $d -N 64 $core
# -> 1382148 0000000000000020 0000000000000001
# -> 1382164 000057bc5c0e6000 000057bc5c0e7000
# -> 1382180 0000000000000000 000057bc5c0e7000
# -> 1382196 000057bc5c0e8000 0000000000001000
# -> 1382212
n=$(( $(od -A n -t u8 -j $d -N 8 $core) )); echo "count $n, names at desc+$(( 16 + 24 * n )) = $(( d + 16 + 24 * n ))"
# -> count 32, names at desc+784 = 1382932
od -A d -c -j $(( d + 16 + 24 * n )) -N 16 $core
# -> 1382932   /   t   m   p   /   c   o   r   e   _   d   e   m   o  \0   /
# -> 1382948
tail -c +$(( d + 16 + 24 * n + 1 )) $core | head -c $(( 0x7ae - 16 - 24 * n )) | tr -cd '\0' | wc -c
# -> 32
```

</details>

Note bắt đầu bằng header 12 byte: độ dài tên 5 (`CORE` cộng byte NUL), độ dài descriptor `0x7ae` = 1966 byte, và type `0x46494c45` (`NT_FILE`). Tên được đệm tới bội của 4 byte, nên descriptor bắt đầu ở header + 20 ([binfmt_elf.c dòng 1402-1423](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1402-L1423)). Các trường của descriptor, tính từ đầu descriptor ([binfmt_elf.c dòng 1568-1578](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1568-L1578), [dòng 1579-1659](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1579-L1659)):

<div align="center">

| Offset (byte) | Độ dài (byte) | Giá trị trong lab | Ý nghĩa |
|---:|---:|:---|:---|
| 0 | 8 | `0x20` | `count`: 32 file mapping |
| 8 | 8 | `1` | `page_size`: đơn vị của `file_ofs` |
| 16 | 8 | `0x57bc5c0e6000` | `start` của mapping 0 |
| 24 | 8 | `0x57bc5c0e7000` | `end` của mapping 0, byte đầu tiên sau mapping |
| 32 | 8 | `0` | `file_ofs` của mapping 0 |
| 40 | 24 | `0x57bc5c0e7000`, `0x57bc5c0e8000`, `0x1000` | mapping 1, dòng `r-xp` ở offset `0x1000` |
| 784 | 1182 | `/tmp/core_demo`, NUL, ... | 32 đường dẫn kết thúc bằng NUL, cùng thứ tự |

</div>

Bảng tên bắt đầu ở 16 + 24 × 32 = 784 byte, và dòng cuối của Output đếm đúng 32 byte NUL trong đó. Mapping thứ i lấy dữ liệu từ byte thứ `file_ofs` × `page_size` của file mà nó map. Kernel ghi `page_size` 4096 và `file_ofs` tính bằng page ([binfmt_elf.c dòng 1635-1643](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L1635-L1643)). gcore ghi `page_size` 1 và `file_ofs` tính bằng byte ([linux-tdep.c dòng 1700-1705](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release#l1700)). Descriptor bắt đầu ở offset 1382148 của file, chia 8 dư 4, nên bộ parse đọc các trường 8 byte bằng `memcpy()`, không ép kiểu con trỏ.

## 11. Ứng dụng trên Windows (DTK)

DTK là MetaDefender Drive Toolkit, chạy trên Windows. Code được chép nguyên file vào [`code/dtk/`](code/dtk/).

### 11.1. Module chứa một địa chỉ

**Bài toán.** Thư viện dùng chung của DTK là một DLL nằm trên Drive. DLL này được nạp vào các chương trình khác, chạy từ ổ C:. Nó cần thư mục gốc của chính Drive để đọc cấu hình và ghi log. `GetModuleFileNameW(nullptr)` trả đường dẫn của file EXE đang chạy, tức một file trên ổ C:, nên không dùng được ([cmsync.cpp dòng 45-50](code/dtk/cmsync.cpp#L45-L50)).

**Cách làm.** `GetModuleHandleExW()` với cờ `GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS` nhận một địa chỉ, và trả handle của module chứa địa chỉ đó ([GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw)). DTK truyền địa chỉ của chính hàm đang chạy, `ModuleRoot()` hay `DriveRoot()`, nên nhận handle của DLL. `GetModuleFileNameW()` với handle đó trả đường dẫn đầy đủ của file DLL ([GetModuleFileNameW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew)), và `root_path()` lấy gốc ổ đĩa ([sharedlog.h dòng 50-66](code/dtk/sharedlog.h#L50-L66), [cmsync.cpp dòng 51-63](code/dtk/cmsync.cpp#L51-L63)).

Cờ `GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT` bảo hàm không tăng reference count của module. Tài liệu cảnh báo handle khi đó có thể mất hiệu lực nếu thread khác gỡ module. Ở đây module là chính DLL đang chạy đoạn code này, nên nó không bị gỡ giữa chừng.

Đây là bản Windows của `dladdr()` ở mục 10.2, với một khác biệt quan trọng. `GetModuleFileNameW()` luôn trả đường dẫn đầy đủ của file chứa module, kể cả với file EXE. glibc thì trả `argv[0]` cho chương trình chính, và trả đường dẫn mà `ld.so` đã mở cho thư viện.

### 11.2. Buffer cho ghi không qua cache

**Bài toán.** DTK và LiveScan báo trạng thái cho SMC bằng một file 4096 byte. SMC đọc NTFS trực tiếp, nên Windows phải ghi file xuống đĩa ngay, không đợi cache của Windows ghi sau ([utils.cpp dòng 2061-2082](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2061-L2082)). DTK mở file với `FILE_FLAG_NO_BUFFERING` và `FILE_FLAG_WRITE_THROUGH`. Với `FILE_FLAG_NO_BUFFERING`, kích thước và offset của mỗi lần ghi phải là bội của sector size, và địa chỉ buffer nên căn theo sector vật lý ([File Buffering](https://learn.microsoft.com/en-us/windows/win32/fileio/file-buffering)). Buffer cấp bằng `new` hay `malloc()` không bảo đảm điều này.

**Cách làm.** DTK chép cluster vào một buffer cấp bằng `VirtualAlloc(MEM_COMMIT | MEM_RESERVE)`, ghi, flush, rồi `VirtualFree()` ([main.cpp dòng 104-159](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L104-L159), [utils.cpp dòng 2083-2114](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2083-L2114)). Trang File Buffering của Microsoft ghi rằng `VirtualAlloc()` cấp bộ nhớ ở địa chỉ là bội của page size, 4096 byte trên x64. Buffer vì vậy căn đúng cho mọi sector size tới 4096 byte. Trên Linux, bộ nhớ từ `mmap()` cũng luôn bắt đầu ở biên page, còn `malloc()` của glibc chỉ bảo đảm bội 16 byte (mục 5).

## 12. Sai lầm thường gặp

- **Nghĩ biến global không khởi tạo chứa giá trị rác.** Nó nằm ở BSS, và kernel bảo đảm BSS bắt đầu bằng 0 (mục 3.2).
- **Nghĩ heap chỉ là vùng `[heap]`.** Khối lớn và khối của thread khác nằm ở vùng mmap (mục 5).
- **Nghĩ `free()` trả RAM về hệ điều hành.** Chỉ phần đỉnh heap và các khối cấp bằng `mmap()` được trả. Chunk free giữa heap vẫn chiếm RAM (mục 5.4).
- **Nghĩ `malloc_trim(0)` thu được mọi arena.** Nó bỏ page của chunk free ở mọi arena, nhưng chỉ thu top chunk của main arena (mục 5.4, mục 10.1).
- **Nhìn VSZ để kết luận process tốn RAM.** VSZ tính cả vùng `---p` chỉ giữ chỗ: 16 thread rảnh, mỗi thread `malloc()` một lần, đã đẩy VSZ lên 1182748 KiB (mục 8).
- **Đọc `VmRSS` như một số chính xác.** Nó lệch với số thật tới gần 176 KiB cho mỗi CPU mà process đã chạy, trên máy đo 22 CPU. Dùng smaps_rollup (mục 8).
- **Nghĩ stack của thread tự nới như stack của main thread.** Nó là một mapping cố định, dùng quá là SIGSEGV `SEGV_ACCERR` (mục 6.2).
- **Đặt `ulimit -s unlimited` để chữa tràn stack.** Stack của thread lại giảm còn 2 MiB, và vùng mmap bị dời xuống dưới file thực thi (mục 6.2, mục 4.1).
- **Bắt SIGSEGV do tràn stack mà không có `sigaltstack()`.** Handler không bao giờ chạy (mục 6.1).
- **Đưa địa chỉ tuyệt đối của file PIE vào `addr2line`, hay trừ cột offset của dòng maps.** Phải trừ load bias của module: điểm đầu dòng có offset 0, trừ `p_vaddr` của `PT_LOAD` đầu tiên (mục 4.2).
- **Dùng `dli_fname` của `dladdr()` làm đường dẫn file thực thi.** Với chương trình chính, đó là `argv[0]` (mục 10.2).
- **Nghĩ mỗi dòng maps là một lần `mmap()`.** Kernel gộp mapping liền nhau cùng thuộc tính, và `mprotect()` tách một mapping thành nhiều dòng (mục 2.3).
- **Tách dòng maps theo khoảng trắng.** Tên file có thể chứa khoảng trắng và đuôi ` (deleted)` (mục 2.2).
- **Nghĩ mọi thứ khai báo `const` đều nằm ở rodata.** Dữ liệu `const` chứa con trỏ nằm ở vùng RELRO (mục 3.1).
- **Mở core bằng một bản build lại của chương trình.** gdb có thể in backtrace sai mà không báo lỗi (mục 10.3).

## 13. Tóm tắt nhanh (cheat sheet)

- **Address space là danh sách mapping**: xem bằng `cat /proc/<pid>/maps`. Cột: dải địa chỉ, quyền (`p` private, `s` shared), offset, thiết bị, inode, tên. Tên bắt đầu ở chỉ số 73 và có thể chứa khoảng trắng.
- **x86-64, page table 4 tầng**: nửa user từ `0x10000` (`vm.mmap_min_addr`) tới `0x7ffffffff000`. Địa chỉ không canonical cho SIGSEGV `SI_KERNEL`, không có địa chỉ.
- **Thứ tự từ thấp lên**: file thực thi (header, text, rodata, RELRO, data, BSS), `[heap]`, khoảng trống lớn, vùng mmap (thư viện, khối lớn, stack và arena của thread), `[stack]`, `[vvar]`, `[vdso]`. `[vsyscall]` ở nửa kernel.
- **Một `PT_LOAD` thành một mapping**: điểm đầu là load bias cộng `p_vaddr` làm tròn xuống page. BSS dư ra thành mapping anonymous. RELRO tách segment đọc ghi thành `r--p` và `rw-p`.
- **ASLR với 32 bit `mmap_rnd_bits`**: file thực thi từ `0x555555554000` cộng tới 16 TiB, vùng mmap ngay dưới stack trừ tới 16 TiB, stack trừ tới 16 GiB, heap sau BSS cộng tới 32 MiB. `setarch -R` và gdb tắt ASLR.
- **Crash log**: địa chỉ ELF bằng địa chỉ trừ load bias của module, tức điểm đầu dòng offset 0 trừ `p_vaddr` của `PT_LOAD` đầu tiên (bằng 0 với file `-no-pie`). Rồi chạy `addr2line -C -f -e <file> <elf_addr>` với file debug cùng build-id.
- **`malloc()`**: `[heap]` bằng `brk()` cho main thread, `mmap()` riêng khi chunk từ `mmap_threshold` (128 KiB, tự nâng) mà heap hết chỗ, arena 64 MiB cho thread khác.
- **RSS sau `free()`**: chỉ đỉnh heap được trả. `malloc_trim(0)` bỏ page của chunk free bằng `madvise(MADV_DONTNEED)` và thu top chunk của main arena.
- **Stack của main thread**: 128 KiB cộng page chuỗi lúc đầu, nới theo page fault tới `ulimit -s`, tràn là `SEGV_MAPERR`. Tổng tham số và biến môi trường tối đa là một phần tư `ulimit -s`, kẹp giữa 128 KiB và 6 MiB.
- **Stack của thread**: một `mmap()` bằng `ulimit -s` lúc khởi động (2 MiB nếu `unlimited`) cộng guard page 4 KiB, tràn là `SEGV_ACCERR`. Đặt kích thước bằng `pthread_attr_setstacksize()`.
- **vDSO**: `clock_gettime()` 12.2 ns không vào kernel, đọc `[vvar]` và TSC. System call thật 87.6 ns. `[vsyscall]` 372.5 ns.
- **VSZ** là tổng mapping kể cả vùng giữ chỗ. **RSS** trong `status` lệch tới gần 176 KiB cho mỗi CPU (máy đo 22 CPU), smaps_rollup thì chính xác. Mỗi thread có `malloc()` thêm 73732 KiB VSZ.

## 14. Nguồn tham khảo

- Linux kernel, *mã nguồn v6.8*, 2024: [`fs/binfmt_elf.c`](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c) (`load_elf_binary()`, `elf_map()`, `elf_load()`, `padzero()`, `create_elf_tables()`, `writenote()`, `fill_files_note()`), [`fs/exec.c`](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c) (`__bprm_mm_init()`, `bprm_stack_limits()`, `copy_strings()`, `setup_arg_pages()`), [`fs/proc/task_mmu.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c) (`show_map_vma()`, `task_mem()`), [`fs/seq_file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/seq_file.c), [`fs/d_path.c`](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c), [`fs/coredump.c`](https://github.com/torvalds/linux/blob/v6.8/fs/coredump.c), [`mm/mmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) (`brk()`, `may_expand_vm()`, `do_mmap()`, `get_unmapped_area()`, `acct_stack_growth()`, `stack_guard_gap`), [`mm/internal.h`](https://github.com/torvalds/linux/blob/v6.8/mm/internal.h) (`is_data_mapping()`), [`mm/huge_memory.c`](https://github.com/torvalds/linux/blob/v6.8/mm/huge_memory.c) (`__thp_get_unmapped_area()`), [`mm/mprotect.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c), [`mm/util.c`](https://github.com/torvalds/linux/blob/v6.8/mm/util.c) (`randomize_stack_top()`, `randomize_page()`), [`arch/x86/mm/mmap.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/mmap.c) (`arch_mmap_rnd()`, `mmap_base()`), [`arch/x86/mm/fault.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c), [`arch/x86/kernel/traps.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/traps.c), [`arch/x86/kernel/process.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/process.c) (`arch_align_stack()`, `arch_randomize_brk()`), [`arch/x86/include/asm/page_64.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/page_64.h), [`arch/x86/include/asm/elf.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/elf.h), [`arch/x86/include/asm/msr.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/msr.h) (đọc TSC), [`arch/x86/include/asm/vvar.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/vvar.h) (`DECLARE_VVAR`), [`arch/x86/entry/vdso/vma.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c), [`arch/x86/entry/vdso/vdso-layout.lds.S`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vdso-layout.lds.S), [`include/vdso/datapage.h`](https://github.com/torvalds/linux/blob/v6.8/include/vdso/datapage.h), [`lib/vdso/gettimeofday.c`](https://github.com/torvalds/linux/blob/v6.8/lib/vdso/gettimeofday.c), [`arch/x86/entry/vsyscall/vsyscall_64.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c), [`arch/x86/include/uapi/asm/vsyscall.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/uapi/asm/vsyscall.h) (`VSYSCALL_ADDR`), [`kernel/time/posix-timers.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/posix-timers.c) (system call `clock_gettime`), [`kernel/sched/cputime.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/cputime.c) (`thread_group_cputime()`), [`kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c), [`kernel/sys.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sys.c) (`PR_SET_VMA`), [`security/commoncap.c`](https://github.com/torvalds/linux/blob/v6.8/security/commoncap.c), [`lib/percpu_counter.c`](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c), [`include/linux/mm.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h) (`check_data_rlimit()`), [`include/linux/mman.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mman.h) (`MAP_DENYWRITE`), [`include/linux/sched/coredump.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/sched/coredump.h) (`coredump_filter`), [`include/uapi/linux/resource.h`](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/resource.h) (`_STK_LIM`), [`include/uapi/linux/binfmts.h`](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/binfmts.h).
- Linux kernel, *tài liệu v6.8*, 2024: [*Memory Management (x86_64)*](https://github.com/torvalds/linux/blob/v6.8/Documentation/arch/x86/x86_64/mm.rst) (bản đồ 4 tầng), [*5-level paging*](https://github.com/torvalds/linux/blob/v6.8/Documentation/arch/x86/x86_64/5level-paging.rst), [*Documentation for /proc/sys/kernel/*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst) (`randomize_va_space`), [*Examining Process Page Tables*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/pagemap.rst), phần help của [`mm/Kconfig`](https://github.com/torvalds/linux/blob/v6.8/mm/Kconfig) (`DEFAULT_MMAP_MIN_ADDR`) và [`arch/x86/Kconfig`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/Kconfig) (`ARCH_MMAP_RND_BITS`, vsyscall), [`arch/Kconfig`](https://github.com/torvalds/linux/blob/v6.8/arch/Kconfig) (khoảng giá trị của `ARCH_MMAP_RND_BITS`).
- Linux kernel, *mã nguồn stable v6.8.12*, 2024: [`arch/x86/entry/vsyscall/vsyscall_64.c`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/arch/x86/entry/vsyscall/vsyscall_64.c?h=v6.8.12), nhánh lỗi `EFAULT` của `emulate_vsyscall()`.
- Hugh Dickins, *mm: larger stack guard gap, between vmas*, commit `1be7107fbe18`, 2017: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=1be7107fbe18eed3e319a6c3e83c78254b693acb), lý do nâng guard gap lên 1 MiB.
- GNU C Library, *glibc 2.35*, 2022: [`malloc/malloc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c) (`sysmalloc()`, ngưỡng mmap động, `_int_free()`, `mtrim()`, `__malloc_trim()`), [`malloc/arena.c`](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/arena.c) (`alloc_new_heap()`, `grow_heap()`, `heap_for_ptr()`, giới hạn số arena), [`nptl/allocatestack.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c), [`nptl/nptl-stack.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/nptl-stack.c), [`sysdeps/nptl/pthread_early_init.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread_early_init.h), [`elf/dl-addr.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c) (`dladdr()`), [`elf/dl-reloc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-reloc.c) (`_dl_protect_relro()`), [`elf/dl-map-segments.h`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-map-segments.h), [`elf/dl-tls.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c) (`_dl_allocate_tls_storage()`), [`elf/rtld.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/rtld.c) (`init_tls()`), [`elf/dl-minimal-malloc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-minimal-malloc.c) (bộ cấp phát của `ld.so`), [`sysdeps/generic/malloc-machine.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/malloc-machine.h) (`DEFAULT_TOP_PAD`), [`sysdeps/x86/nptl/pthreaddef.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/pthreaddef.h) (`ARCH_STACK_DEFAULT_SIZE`), [`sysdeps/unix/sysv/linux/x86_64/sysdep.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h) (tên symbol vDSO), [`sysdeps/unix/sysv/linux/sysconf.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/sysconf.c) (`_SC_ARG_MAX`), [`sysdeps/unix/sysv/linux/clock_gettime.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/clock_gettime.c).
- GNU C Library, *nhánh release/2.35/master*, commit `d47c5e4d` "malloc: Use __get_nprocs on arena_get2 (BZ 30945)", 2024: [`malloc/arena.c`](https://github.com/bminor/glibc/blob/d47c5e4db7924bb10efe14b787c4bd868b604e48/malloc/arena.c#L934-L948) (`arena_get2()`), [`sysdeps/unix/sysv/linux/getsysstats.c`](https://github.com/bminor/glibc/blob/d47c5e4db7924bb10efe14b787c4bd868b604e48/sysdeps/unix/sysv/linux/getsysstats.c#L138-L191) (`__get_nprocs()`).
- Ubuntu, *gói nguồn glibc 2.35-0ubuntu3.18*, truy cập 2026: [`lp2089789-Use-__get_nprocs-on-arena_get2-BZ-30945.patch`](https://git.launchpad.net/ubuntu/+source/glibc/tree/debian/patches/lp2089789-Use-__get_nprocs-on-arena_get2-BZ-30945.patch?h=import/2.35-0ubuntu3.18), bản vá đổi giới hạn số arena sang số CPU đang online.
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [`mallopt(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/mallopt.3.html) (`M_ARENA_MAX`, `MALLOC_ARENA_MAX`), [`madvise(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/madvise.2.html) (`MADV_DONTNEED`), [`pthread_attr_setguardsize(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_attr_setguardsize.3.html), [`sigaltstack(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/sigaltstack.2.html), [`proc(5)`](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html) (`maps`, `stat`, `status`), [`core(5)`](https://manpages.ubuntu.com/manpages/jammy/en/man5/core.5.html) (`coredump_filter`), [`getauxval(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/getauxval.3.html), [`vdso(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/vdso.7.html), [`dladdr(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/dladdr.3.html), [`execve(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/execve.2.html) (giới hạn tham số).
- AMD, *AMD64 Architecture Programmer's Manual, Volume 2: System Programming*, 24593 Rev. 3.46, 2026: [docs.amd.com](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2), mục 1.1.3 về địa chỉ canonical và mục 8.1.3 về fault.
- The SCO Group, *System V Application Binary Interface*, bản nháp ngày 10/6/2013, chương 5: [*Program Header*](https://www.sco.com/developers/gabi/latest/ch5.pheader.html), `PT_LOAD`, `p_memsz` và phần dư bằng 0.
- x86-64 psABI, *System V Application Binary Interface, AMD64 Architecture Processor Supplement*, commit `e1ce0983`, 2025: [`low-level-sys-info.tex`](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/e1ce098331da5dbd66e1ffc74162380bcc213236/x86-64-ABI/low-level-sys-info.tex), truyền tham số và stack lúc process bắt đầu.
- GNU Binutils, *ld 2.38*, 2022: [*Command-line Options*](https://sourceware.org/binutils/docs-2.38/ld/Options.html), `-z relro`, `-z now`.
- Ubuntu, *ToolChain/CompilerFlags*, bản lưu trong wiki-archives, truy cập 2026: [`ToolChain-CompilerFlags.wiki`](https://github.com/ubuntu/wiki-archives/blob/cf4f80944139970d233c56418b4dda3c0ff4b2a3/UbuntuWiki/T/ToolChain-CompilerFlags.wiki#L125-L178), các cờ mặc định của GCC.
- GDB, *gdb 12.1*, 2022: [manual](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/doc/gdb.texinfo;hb=gdb-12.1-release#l2729) (`disable-randomization`), [`linux-tdep.c`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release) (gcore), [`corelow.c`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/corelow.c;hb=gdb-12.1-release), [`solib-svr4.c`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/solib-svr4.c;hb=gdb-12.1-release), [`corefile.c`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/corefile.c;hb=gdb-12.1-release).
- Microsoft, *Win32 và Visual C++ documentation*, truy cập 2026: [*Virtual Address Space*](https://learn.microsoft.com/en-us/windows/win32/memory/virtual-address-space), [*Page State*](https://learn.microsoft.com/en-us/windows/win32/memory/page-state), [*Reserving and Committing Memory*](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory), [*Memory Limits for Windows and Windows Server Releases*](https://learn.microsoft.com/en-us/windows/win32/memory/memory-limits-for-windows-releases), [*VirtualAlloc*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [*SYSTEM_INFO*](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-system_info), [*VirtualQuery*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [*MEMORY_BASIC_INFORMATION*](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information), [*Thread Stack Size*](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size), [*/DYNAMICBASE*](https://learn.microsoft.com/en-us/cpp/build/reference/dynamicbase-use-address-space-layout-randomization), [*/HIGHENTROPYVA*](https://learn.microsoft.com/en-us/cpp/build/reference/highentropyva-support-64-bit-aslr), [*GetModuleHandleExW*](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw), [*GetModuleFileNameW*](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew), [*File Buffering*](https://learn.microsoft.com/en-us/windows/win32/fileio/file-buffering), [*!vad*](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-vad).
- Code MetaDefender Drive, chép nguyên file vào [`code/mdd/`](code/mdd/): repo umbrella `mdd-drive-root` ở commit `8f665699` (`gen-support-package.sh`, `lxde-startup`, `CMakeLists.txt`), `mdd-drive-backend` ở `70edf9cc` (`mdd-run.sh`, `InRunResultCacheBudget.h`, `InRunResultCacheBudget.cpp`), `xplat` ở `187dd9bb` (`InRunResultCache`, `FileScanJob.h`, `FileScanWorker.cpp`, `FileScanTask.cpp`, `TaskProcessor.cpp`, `OsUtils_unix.cpp`, `FilesystemUtils.h`).
- Code MetaDefender Drive Toolkit, chép nguyên file vào [`code/dtk/`](code/dtk/), repo `mdd-drive-toolkit` ở commit `afca2653`: `sharedlog.h`, `cmsync.cpp`, `MetaDefenderDriveLiveScan/main.cpp`, `NewMetaDefender-Drive-Creator/utils.cpp`. Giá trị của hằng `OTP_SECRET_KEY` ở dòng 1728 của `utils.cpp` đã được thay bằng `"<redacted>"`.
