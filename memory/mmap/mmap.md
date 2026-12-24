# mmap (memory map)

> Note này đọc sau [virtual_memory.md](../virtual_memory/virtual_memory.md), nơi có các vùng của address space, [vma.md](../virtual_memory/vma/vma.md), nơi kernel tạo VMA và xử lý page fault, và [paging.md](../paging/paging.md), nơi có page table, demand paging và minor, major fault. Mapping anonymous dùng chung giữa các process nằm ở [shared_memory.md](../../multithread/process/ipc/shared_memory/shared_memory.md). Ở đây là mapping của file: `mmap()` kiểm gì, page của file vào mapping theo quy tắc nào, ghi qua mapping về tới đĩa ra sao, lúc nào nhận SIGBUS, `munmap()` tốn gì, và khi nào mmap nhanh hơn `read()`. Điều đáng ngạc nhiên nhất: đọc ngẫu nhiên qua mapping kéo về từ đĩa số byte gấp 13.1 lần `pread()`, vậy mà trên thiết bị có độ trễ 2 ms vẫn xong nhanh hơn 2.10 lần. Thời gian theo số lần chờ thiết bị, không theo số byte (mục 10.3).
>
> Mọi số đo trong note là output thật, từ hai môi trường. Phần lớn lab chạy trong một VM QEMU/KVM 2 vCPU, 2048 MiB RAM: Ubuntu 24.04.5, kernel `6.8.0-147-generic`, glibc 2.39, GCC 13.3, SQLite 3.45.1. File nằm trên ext4 của đĩa virtio `vda`, mount với `commit=30` (mục 4.4), với `read_ahead_kb` 128 và `max_sectors_kb` 1280. Đĩa của VM là một file trên máy chủ, nên thời gian đo trong VM chỉ dùng để so các hàng với nhau. Lab đo thời gian của mục 9.3 và 10.2 chạy trên máy đo, không qua VM: Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, GCC 11.4, file nằm trên tmpfs. CPU của máy đo là Intel Core Ultra 7 165H với 22 CPU logic, trong đó P-core là CPU 0-11. Máy đo có tải nền, loadavg 2.84 và 3.74 lúc hai lab bắt đầu. Chương trình được ghim CPU bằng `taskset`, và note chỉ kết luận ở chênh lệch lớn hơn khoảng min-max. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output.
>
> Link tới source kernel trỏ tới tag v6.8. Cả hai kernel đều dựa trên bản stable 6.8.12. `/proc/version_signature` của máy đo ghi `Ubuntu 6.8.0-40.40~22.04.3-generic 6.8.12`, và [changelog của gói 6.8.0-40.40](https://changelogs.ubuntu.com/changelogs/pool/main/l/linux/linux_6.8.0-40.40/changelog) có mục "v6.8.12 upstream stable release". Cây của kernel VM ghi `SUBLEVEL = 12` ([Makefile dòng 4](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/Makefile?h=Ubuntu-6.8.0-147.147#n4)). Ở các hàm note dùng tới, 6.8.12 khác v6.8 ở hai chỗ. `page_cache_ra_order()` thêm `memalloc_nofs_save()` mà không đổi cửa sổ readahead ([commit cf6a1d16c6df](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?h=v6.8.12&id=cf6a1d16c6df3c30b03f0c6a92a2ba7f86dffb45)). `madvise_populate()` được sửa cách thử lại ([commit e87678c88551](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?h=v6.8.12&id=e87678c885510334d4ce17a011b7d1d33464b4f5), mục 8.2). Mọi dải dòng note link tới đã được so với 6.8.12 và với tag `Ubuntu-6.8.0-147.147` của kernel VM. 6.8.12 không đổi dải nào. Bản vá Ubuntu đổi 22 trong 221 dải, phần lớn là sửa lỗi hay sắp lại code mà không chạm tới điều lab đo, như `mmap_region()` (mục 2.2). Chỗ nào bản vá Ubuntu đổi kết quả lab đo, note ghi ngay tại chỗ (mục 6.1, 8.2, 11.2). Bản vá Ubuntu của kernel máy đo không được so từng dòng.

## 1. Ý chính cần nắm

**mmap** (memory map) là lời gọi hệ thống gắn một dải địa chỉ ảo của process với một file hay với bộ nhớ anonymous. Với file, byte `offset + i` của file nằm ở địa chỉ `ret + i`, và process đọc ghi file bằng lệnh truy cập bộ nhớ bình thường.

> Mapping file là một cửa sổ nhìn thẳng vào page cache. Đọc qua mapping là dùng chính page của page cache, ghi là làm dirty chính page đó. Các đặc điểm của mmap đều đi ra từ đây: không có lần chép, nhiều process chia nhau một bản, và dữ liệu xuống đĩa khi writeback chạy. Lỗi I/O thành tín hiệu, vì lệnh truy cập bộ nhớ không có giá trị trả về nào để báo lỗi.

Ba điều quan trọng nhất:

- **Là gì**: `mmap()` tạo một VMA và chọn các hàm mà page fault sẽ gọi, không đọc byte nào (mục 2). Page chỉ được đọc khi bị fault. Fault phải đọc đĩa thì đọc luôn 128 KiB quanh page cần, với `read_ahead_kb` mặc định. Fault đọc còn map luôn tới 16 page kề bên đã có trong cache (mục 3). `MAP_SHARED` ghi về file qua page cache, còn `MAP_PRIVATE` chép page ở lần ghi đầu (mục 4, 5).
- **Để làm gì**: đọc file lớn nhiều lần mà không chép (mục 10), và chia một file chỉ đọc giữa nhiều process như `resources.pak` của Chromium (mục 11.4). Một file cũng có thể làm bộ nhớ chung giữa các process, như file `-shm` của SQLite (mục 11.1). Trình nạp ELF cũng map file thực thi và thư viện theo cách này ([virtual_memory.md mục 3](../virtual_memory/virtual_memory.md#3-mapping-của-file-thực-thi)).
- **Vì sao phải hiểu kỹ**: lỗi của mapping không đi qua giá trị trả về. File bị cắt, thiết bị lỗi hay đĩa đầy đều thành SIGBUS ở một lệnh đọc ghi bộ nhớ bình thường (mục 4.2, 6). Dữ liệu ghi qua mapping chỉ bền sau `msync(MS_SYNC)` (mục 4.3, 4.4), và lỗi ghi của writeback chỉ hiện ra một lần với mỗi file mở, ở lời gọi `msync()` hay `fsync()` đầu tiên (mục 4.6). mmap cũng không tự nhanh hơn `read()`: với file nhỏ đọc một lần, `read()` nhanh hơn, và `munmap()` trong process nhiều thread phải gửi IPI tới mọi CPU đang chạy process đó (mục 9, 10).

## 2. Lời gọi `mmap()`

`mmap()` tạo một VMA mới trong address space của process và gắn nó với một nguồn page: một file hay bộ nhớ anonymous. Lời gọi không đọc byte nào của file. Nó chỉ kiểm tham số, ghi lại quyết định vào `vm_flags`, và đặt các hàm mà page fault sẽ gọi sau này.

### 2.1. Tham số và cờ

Chữ ký của hàm:

```cpp
void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
```

Sau lời gọi thành công, byte `offset + i` của file nằm ở địa chỉ `ret + i`, với `i` từ 0 tới `length - 1`. Ba ràng buộc đi kèm:

- **`offset` là bội của kích thước page**, 4096 byte trên x86-64. Kernel làm việc với số page: syscall kiểm offset căn page rồi đổi nó thành số page `off >> PAGE_SHIFT` (mục 2.2). Offset lệch page vì vậy bị từ chối với `EINVAL`.
- **`length` được làm tròn lên thành số page nguyên.** `do_mmap()` gọi `PAGE_ALIGN(len)` ([mmap.c dòng 1247-1250](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1247-L1250)). Phần thêm vào sau cuối file có luật riêng (mục 6.1).
- **`addr` chỉ là gợi ý**, trừ khi có `MAP_FIXED`. Cách kernel chọn địa chỉ và cách `MAP_FIXED` đè lên mapping cũ nằm ở [vma.md mục 4.1](../virtual_memory/vma/vma.md#41-chọn-địa-chỉ) và [mục 4.4](../virtual_memory/vma/vma.md#44-map_fixed-và-mremap).

`prot` là quyền truy cập: `PROT_READ`, `PROT_WRITE`, `PROT_EXEC` hay `PROT_NONE`. Kernel đổi chúng thành cờ `VM_READ`, `VM_WRITE`, `VM_EXEC` của VMA ([vma.md mục 5](../virtual_memory/vma/vma.md#5-cờ-của-vma)).

`flags` phải có đúng một kiểu chia sẻ. Các cờ còn lại là tùy chọn. Bảng dưới liệt kê các cờ note dùng tới:

<div align="center">

| Cờ | Ý nghĩa | Mục |
|:---|:---|:---|
| `MAP_SHARED` | Ghi vào mapping là ghi vào page cache của file. Process khác và `read()` thấy ngay | 4 |
| `MAP_PRIVATE` | Lần ghi đầu vào một page tạo bản chép riêng (copy-on-write). File không đổi | 5 |
| `MAP_SHARED_VALIDATE` | Như `MAP_SHARED`, nhưng cờ mà filesystem không hỗ trợ bị từ chối | 2.3 |
| `MAP_ANONYMOUS` | Không có file. Page mới toàn số 0 | 7 |
| `MAP_POPULATE` | Nạp mọi page ngay trong `mmap()` | 8.1 |
| `MAP_NORESERVE` | Không tính vào commit bộ nhớ, không giữ trước huge page | 5.3, 7 |
| `MAP_LOCKED` | Khóa vùng trong RAM, như `mlock()` | 2.3 |
| `MAP_HUGETLB` | Dùng huge page từ pool hugetlb | 7 |
| `MAP_SYNC` | Chỉ cho file DAX (persistent memory), cần `MAP_SHARED_VALIDATE` | 2.3 |

</div>

### 2.2. Đường đi trong kernel

Mỗi tầng trên đường đi quyết định một nhóm lỗi. Bảng dưới đi từ glibc xuống tới filesystem, theo source v6.8 trên x86-64:

<div align="center">

| Bước | Hàm | Quyết định |
|---:|:---|:---|
| 1 | glibc `mmap()`, tức `__mmap64()` ([mmap64.c dòng 45-60](https://github.com/bminor/glibc/blob/glibc-2.39/sysdeps/unix/sysv/linux/mmap64.c#L45-L60)) | Offset lệch page thì trả `EINVAL`, không gọi syscall |
| 2 | `SYSCALL_DEFINE6(mmap)` ([sys_x86_64.c dòng 86-94](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c#L86-L94)) | Kiểm offset lần nữa, đổi thành số page `off >> PAGE_SHIFT` |
| 3 | `ksys_mmap_pgoff()` ([mmap.c dòng 1395-1438](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1395-L1438)) | Lấy `struct file` từ fd, xử lý `MAP_HUGETLB` |
| 4 | `vm_mmap_pgoff()` ([util.c dòng 543-564](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L543-L564)) | Hook LSM `security_mmap_file()`, lấy `mmap_lock` ở chế độ write, gọi `do_mmap()`, rồi nạp page khi cần |
| 5 | `do_mmap()` ([mmap.c dòng 1216-1393](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1216-L1393)) | Kiểm tham số, tính `vm_flags`, so `prot` với chế độ mở file |
| 6 | `mmap_region()` ([mmap.c dòng 2737-2766](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2737-L2766), [dòng 2820-2839](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2820-L2839)) | Kiểm `RLIMIT_AS` và commit bộ nhớ (mục 5.3), tạo VMA, giữ tham chiếu tới file, gọi `f_op->mmap` |
| 7 | `f_op->mmap` của filesystem | Từ chối cờ không hỗ trợ, đặt `vma->vm_ops` |

</div>

Bước 4 nạp page sau khi đã thả `mmap_lock`, và chỉ khi `do_mmap()` yêu cầu: có `MAP_POPULATE` hay `MAP_LOCKED`. `mm_populate()` bỏ qua lỗi ([mm.h dòng 3388-3392](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3388-L3392)), nên nạp thất bại không làm `mmap()` thất bại (mục 8.1). Bước 6 là nơi VMA được tạo và gộp, có trong [vma.md mục 4.2](../virtual_memory/vma/vma.md#42-tạo-vma-trong-mmap_region). Kernel Ubuntu của VM sắp lại bước này. Ở v6.8, ba phép kiểm MDWE, `arch_validate_flags()` và `mapping_map_writable()` chạy sau `f_op->mmap`. `mmap_region()` của Ubuntu làm ba phép kiểm đó trước, rồi mới gọi `__mmap_region()`, phần còn lại của bước 6 ([mmap.c dòng 2976-3007](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/mmap.c?h=Ubuntu-6.8.0-147.147#n2976)). Không hàng nào của lab ở mục 2.3 chạm tới ba phép kiểm này.

Bước 7 là chỗ filesystem quyết định hành vi của mapping. Hàm `mmap` của nó đặt `vma->vm_ops`, bộ hàm mà page fault gọi về sau. Ba bộ hàm note gặp:

<div align="center">

| Filesystem | `f_op->mmap` | `.fault` | `.map_pages` | `.page_mkwrite` |
|:---|:---|:---|:---|:---|
| ext4 | `ext4_file_mmap()` | `filemap_fault` | `filemap_map_pages` | `ext4_page_mkwrite` |
| Filesystem dùng hàm chung | `generic_file_mmap()` | `filemap_fault` | `filemap_map_pages` | `filemap_page_mkwrite` |
| tmpfs (shmem) | `shmem_mmap()` | `shmem_fault` | `filemap_map_pages` | không có |

</div>

Nguồn: [ext4 file.c dòng 776-805](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/file.c#L776-L805), [filemap.c dòng 3609-3626](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3609-L3626), [shmem.c dòng 2400-2420](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L2400-L2420) và [dòng 4566-4582](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4566-L4582). `.fault` đọc một page vào page cache rồi map nó (mục 3.2). `.map_pages` map thêm các page kề bên đã có sẵn trong cache (mục 3.3). `.page_mkwrite` được gọi trước lần ghi đầu vào một page sạch, để filesystem chuẩn bị chỗ trên đĩa (mục 4.1). tmpfs không có `.page_mkwrite`: writeback không ghi page của nó về đĩa, và page chỉ ra swap khi reclaim cần bộ nhớ (mục 4.1).

### 2.3. Mã lỗi

Mỗi mã lỗi của `mmap()` ứng với một phép kiểm ở một dòng source cụ thể. Chương trình dưới đây gọi `mmap()` theo từng hàng của một bảng quyết định. Hàng `B` là mapping chuẩn: `scan.log` 64 KiB trên ext4, mở `O_RDWR`, `PROT_READ|PROT_WRITE`, `MAP_SHARED`, 8192 byte từ offset 0. Mỗi hàng khác đổi đúng một đầu vào so với hàng tham chiếu ghi ở cột `ref`, và chương trình tự in đầu vào đã đổi. Hàng `A` là mapping anonymous 2 MiB làm chuẩn cho hàng 36. Các hàng `S` và `P` cần root: chúng map một swap file đang dùng và một file có cờ append-only (`chattr +a`).

<details>
<summary>Code</summary>

```cpp
// Decision table for mmap(): each row changes exactly one input of its reference row.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra mmap_errors.cpp -o mmap_errors && ./mmap_errors
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

enum class limit_kind { none, as_plus_8k, as_plus_4k, memlock_64k, memlock_0 };

struct inputs {
    std::string file;      // "scan.log", ".", "-1", "closed", "anon", ...
    int open_flags;        // O_RDONLY / O_WRONLY / O_RDWR (| O_APPEND)
    int prot;
    int flags;
    size_t len;
    off_t off;
    bool raw;              // true: syscall(SYS_mmap), false: glibc mmap()
    limit_kind limit;
    int mprotect_to;       // -1: no mprotect after a successful mmap
};

struct row {
    std::string id;
    std::string ref;
    inputs in;
};

static std::string prot_str(int p)
{
    if (p == -1) return "-";
    std::string s;
    if (p & PROT_READ) s += "R";
    if (p & PROT_WRITE) s += "W";
    if (p & PROT_EXEC) s += "X";
    return s.empty() ? "NONE" : s;
}

static std::string flags_str(int f)
{
    static const char *types[] = {"0", "SHARED", "PRIVATE", "SHARED_VALIDATE"};
    std::string s = types[f & 3];
    int rest = f & ~3;
    const struct { int bit; const char *name; } names[] = {
        {MAP_ANONYMOUS, "ANON"}, {MAP_GROWSDOWN, "GROWSDOWN"},
        {MAP_DENYWRITE, "DENYWRITE"}, {MAP_LOCKED, "LOCKED"},
        {MAP_HUGETLB, "HUGETLB"}, {MAP_SYNC, "SYNC"}};
    for (auto &n : names)
        if (rest & n.bit) { s += "|"; s += n.name; rest &= ~n.bit; }
    if (rest) { char b[32]; snprintf(b, sizeof b, "|0x%x", rest); s += b; }
    return s;
}

static std::string open_str(int o)
{
    std::string s = (o & O_ACCMODE) == O_RDONLY ? "RDONLY"
                  : (o & O_ACCMODE) == O_WRONLY ? "WRONLY" : "RDWR";
    if (o & O_APPEND) s += "|APPEND";
    return s;
}

static std::string limit_str(limit_kind l)
{
    switch (l) {
    case limit_kind::as_plus_8k: return "RLIMIT_AS=total_vm+8KiB";
    case limit_kind::as_plus_4k: return "RLIMIT_AS=total_vm+4KiB";
    case limit_kind::memlock_64k: return "RLIMIT_MEMLOCK=64KiB";
    case limit_kind::memlock_0: return "RLIMIT_MEMLOCK=0";
    default: return "none";
    }
}

static std::string num_str(unsigned long long v, bool hex)
{
    char b[32];
    snprintf(b, sizeof b, hex ? "0x%llx" : "%llu", v);
    return b;
}

static std::vector<std::string> fields(const inputs &in)
{
    return {"file=" + in.file, "open=" + open_str(in.open_flags),
            "prot=" + prot_str(in.prot), "flags=" + flags_str(in.flags),
            "len=" + num_str(in.len, false),
            "off=" + num_str((unsigned long long)in.off, in.off > 4096),
            std::string("call=") + (in.raw ? "syscall" : "glibc"),
            "limit=" + limit_str(in.limit),
            "then_mprotect=" + prot_str(in.mprotect_to)};
}

static std::string diff(const inputs &a, const inputs &b)
{
    auto fa = fields(a), fb = fields(b);
    std::string s;
    for (size_t i = 0; i < fa.size(); i++)
        if (fa[i] != fb[i]) s += (s.empty() ? "" : " ") + fb[i];
    return s;
}

static long total_vm_pages()
{
    char buf[128] = {};
    int fd = open("/proc/self/statm", O_RDONLY);
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    return n > 0 ? strtol(buf, nullptr, 10) : -1;
}

static int open_input(const inputs &in)
{
    if (in.file == "-1" || in.file == "anon") return -1;
    if (in.file == "closed") {
        int fd = open("scan.log", O_RDONLY);
        close(fd);
        return fd;
    }
    return open(in.file.c_str(), in.open_flags);
}

static std::string err_name(int e)
{
    const char *n = strerrorname_np(e);
    return n ? n : std::to_string(e);
}

static std::string run(const inputs &in)
{
    int fd = open_input(in);
    if (fd < 0 && in.file != "-1" && in.file != "anon")
        return "open: " + err_name(errno);
    struct rlimit saved_as, saved_ml;
    getrlimit(RLIMIT_AS, &saved_as);
    getrlimit(RLIMIT_MEMLOCK, &saved_ml);
    if (in.limit == limit_kind::as_plus_8k || in.limit == limit_kind::as_plus_4k) {
        rlim_t extra = in.limit == limit_kind::as_plus_8k ? 8192 : 4096;
        struct rlimit r = {(rlim_t)total_vm_pages() * 4096 + extra, saved_as.rlim_max};
        setrlimit(RLIMIT_AS, &r);
    } else if (in.limit == limit_kind::memlock_64k || in.limit == limit_kind::memlock_0) {
        struct rlimit r = {in.limit == limit_kind::memlock_64k ? 65536u : 0u, saved_ml.rlim_max};
        setrlimit(RLIMIT_MEMLOCK, &r);
    }
    void *p;
    if (in.raw)
        p = (void *)syscall(SYS_mmap, nullptr, in.len, in.prot, in.flags, fd, in.off);
    else
        p = mmap(nullptr, in.len, in.prot, in.flags, fd, in.off);
    int e = errno;
    setrlimit(RLIMIT_AS, &saved_as);
    setrlimit(RLIMIT_MEMLOCK, &saved_ml);
    std::string res = p == MAP_FAILED ? err_name(e) : "ok";
    if (p != MAP_FAILED) {
        if (in.mprotect_to != -1)
            res += mprotect(p, in.len, in.mprotect_to) == 0
                       ? ", mprotect ok" : ", mprotect " + err_name(errno);
        munmap(p, in.len);
    }
    if (fd >= 0 && in.file != "closed") close(fd);
    return res;
}

static void write_file(const char *path, size_t size)
{
    std::vector<char> data(size, 'x');
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, data.data(), size) != (ssize_t)size) {
        perror(path);
        exit(1);
    }
    close(fd);
}

static std::string fs_of(const char *path)
{
    struct statfs s;
    struct statvfs v;
    if (statfs(path, &s) != 0 || statvfs(path, &v) != 0) return "missing";
    std::string t = s.f_type == 0xEF53 ? "ext4" : s.f_type == 0x01021994 ? "tmpfs"
                                                                          : num_str(s.f_type, true);
    return t + ((v.f_flag & ST_NOEXEC) ? ",noexec" : "");
}

static std::string sysctl_value(const char *path)
{
    char buf[64] = {};
    FILE *f = fopen(path, "r");
    if (!f) return "?";
    if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return buf;
}

static bool in_proc_swaps(const char *name)
{
    char line[512];
    bool found = false;
    FILE *f = fopen("/proc/swaps", "r");
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, name)) found = true;
    if (f) fclose(f);
    return found;
}

static bool append_only(const char *path)
{
    int fd = open(path, O_RDONLY), attr = 0;
    bool ok = fd >= 0 && ioctl(fd, FS_IOC_GETFLAGS, &attr) == 0;
    if (fd >= 0) close(fd);
    return ok && (attr & FS_APPEND_FL);
}

int main(int argc, char **argv)
{
    bool root_rows = argc > 1 && strcmp(argv[1], "--root-rows") == 0;
    const size_t mib = 1 << 20;
    std::vector<row> rows;
    auto add = [&](const char *id, const char *ref, auto change) {
        inputs in = ref[0] ? [&] {
            for (auto &r : rows) if (r.id == ref) return r.in;
            exit(2);
        }() : inputs{};
        change(in);
        rows.push_back({id, ref, in});
    };
    if (!root_rows) {
        write_file("scan.log", 64 * 1024);
        write_file("noexec/libscan.so", 64 * 1024);
        printf("uid=%d  scan.log: %s, 64 KiB  noexec/: %s  vm.nr_hugepages=%s\n", (int)getuid(),
               fs_of("scan.log").c_str(), fs_of("noexec").c_str(),
               sysctl_value("/proc/sys/vm/nr_hugepages").c_str());
        add("B", "", [](inputs &i) { i = {"scan.log", O_RDWR, PROT_READ | PROT_WRITE, MAP_SHARED,
                                           8192, 0, false, limit_kind::none, -1}; });
        add("1", "B", [](inputs &i) { i.file = "-1"; });
        add("2", "B", [](inputs &i) { i.file = "closed"; });
        add("3", "B", [](inputs &i) { i.open_flags = O_RDONLY; });
        add("4", "3", [](inputs &i) { i.prot = PROT_READ; });
        add("5", "4", [](inputs &i) { i.mprotect_to = PROT_READ | PROT_WRITE; });
        add("6", "3", [](inputs &i) { i.flags = MAP_PRIVATE; });
        add("7", "B", [](inputs &i) { i.open_flags = O_WRONLY; });
        add("8", "B", [](inputs &i) { i.len = 0; });
        add("9", "B", [](inputs &i) { i.off = 100; });
        add("10", "9", [](inputs &i) { i.raw = true; });
        add("11", "B", [](inputs &i) { i.flags = 0; });
        add("12", "B", [](inputs &i) { i.flags = MAP_SHARED_VALIDATE; });
        add("13", "12", [](inputs &i) { i.flags = MAP_SHARED_VALIDATE | MAP_SYNC; });
        add("14", "B", [](inputs &i) { i.flags = MAP_SHARED | MAP_SYNC; });
        add("15", "12", [](inputs &i) { i.flags = MAP_SHARED_VALIDATE | 0x200000; });
        add("16", "B", [](inputs &i) { i.flags = MAP_SHARED | 0x200000; });
        add("17", "B", [](inputs &i) { i.flags = MAP_SHARED | MAP_DENYWRITE; });
        add("18", "4", [](inputs &i) { i.file = "."; });
        add("19", "4", [](inputs &i) { i.file = "/proc/self/status"; });
        add("20", "B", [](inputs &i) { i.off = 0x7ffffffffffff000; });
        add("21", "B", [](inputs &i) { i.limit = limit_kind::as_plus_8k; });
        add("22", "21", [](inputs &i) { i.limit = limit_kind::as_plus_4k; });
        add("23", "B", [](inputs &i) { i.limit = limit_kind::memlock_64k; });
        add("24", "23", [](inputs &i) { i.flags = MAP_SHARED | MAP_LOCKED; });
        add("25", "24", [](inputs &i) { i.limit = limit_kind::memlock_0; });
        add("26", "24", [&](inputs &i) { i.len = mib; });
        add("27", "B", [](inputs &i) { i.prot = PROT_READ | PROT_EXEC; });
        add("28", "27", [](inputs &i) { i.file = "noexec/libscan.so"; });
        add("29", "B", [](inputs &i) { i.file = "noexec/libscan.so"; });
        add("30", "29", [](inputs &i) { i.prot = PROT_READ; });
        add("31", "30", [](inputs &i) { i.mprotect_to = PROT_READ | PROT_EXEC; });
        add("32", "29", [](inputs &i) { i.flags = MAP_SHARED | MAP_SYNC; });
        add("33", "29", [](inputs &i) { i.flags = MAP_SHARED_VALIDATE | MAP_SYNC; });
        add("34", "B", [](inputs &i) { i.flags = MAP_SHARED | MAP_GROWSDOWN; });
        add("35", "B", [](inputs &i) { i.flags = MAP_SHARED | MAP_HUGETLB; });
        add("A", "", [&](inputs &i) { i = {"anon", O_RDWR, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, 2 * mib, 0, false,
                                            limit_kind::none, -1}; });
        add("36", "A", [](inputs &i) { i.flags |= MAP_HUGETLB; });
    } else {
        printf("uid=%d  swap.img: %s, active swap=%s  report.csv: %s, append-only=%s\n",
               (int)getuid(), fs_of("swap.img").c_str(), in_proc_swaps("/swap.img") ? "yes" : "no",
               fs_of("report.csv").c_str(), append_only("report.csv") ? "yes" : "no");
        add("S", "", [](inputs &i) { i = {"swap.img", O_RDWR, PROT_READ, MAP_SHARED, 8192, 0,
                                           false, limit_kind::none, -1}; });
        add("S1", "S", [](inputs &i) { i.prot = PROT_READ | PROT_WRITE; });
        add("S2", "S1", [](inputs &i) { i.flags = MAP_PRIVATE; });
        add("S3", "S", [](inputs &i) { i.mprotect_to = PROT_READ | PROT_WRITE; });
        add("P", "", [](inputs &i) { i = {"report.csv", O_RDONLY, PROT_READ, MAP_SHARED, 8192, 0,
                                           false, limit_kind::none, -1}; });
        add("P1", "P", [](inputs &i) { i.open_flags = O_RDWR | O_APPEND; });
        add("P2", "P1", [](inputs &i) { i.flags = MAP_PRIVATE; });
    }
    int writer = open(root_rows ? "report.csv" : "scan.log", O_WRONLY | O_APPEND);
    printf("second fd open for writing during all rows: %s\n", writer >= 0 ? "yes" : "no");
    printf("%-3s %-3s %-38s %s\n", "row", "ref", "inputs (row without ref) / change", "result");
    for (auto &r : rows) {
        std::string what;
        if (r.ref.empty()) {
            for (auto &f : fields(r.in))
                if (f.rfind("limit=", 0) && f.rfind("then_", 0) && f.rfind("call=", 0))
                    what += (what.empty() ? "" : " ") + f;
        } else {
            what = diff([&] { for (auto &x : rows) if (x.id == r.ref) return x.in; return r.in; }(),
                        r.in);
        }
        printf("%-3s %-3s %-38s %s\n", r.id.c_str(), r.ref.c_str(), what.c_str(), run(r.in).c_str());
    }
    if (!root_rows) {
        int fd = open("/proc/self/exe", O_RDWR);
        printf("open(\"/proc/self/exe\", O_RDWR) while it runs: %s\n",
               fd >= 0 ? "ok" : err_name(errno).c_str());
    }
    if (writer >= 0) close(writer);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo install -d noexec && sudo mount -t tmpfs -o noexec,size=8m tmpfs noexec
g++ -std=c++17 -O2 -Wall -Wextra mmap_errors.cpp -o mmap_errors && ./mmap_errors
# -> uid=1000  scan.log: ext4, 64 KiB  noexec/: tmpfs,noexec  vm.nr_hugepages=0
# -> second fd open for writing during all rows: yes
# -> row ref inputs (row without ref) / change      result
# -> B       file=scan.log open=RDWR prot=RW flags=SHARED len=8192 off=0 ok
# -> 1   B   file=-1                                EBADF
# -> 2   B   file=closed                            EBADF
# -> 3   B   open=RDONLY                            EACCES
# -> 4   3   prot=R                                 ok
# -> 5   4   then_mprotect=RW                       ok, mprotect EACCES
# -> 6   3   flags=PRIVATE                          ok
# -> 7   B   open=WRONLY                            EACCES
# -> 8   B   len=0                                  EINVAL
# -> 9   B   off=100                                EINVAL
# -> 10  9   call=syscall                           EINVAL
# -> 11  B   flags=0                                EINVAL
# -> 12  B   flags=SHARED_VALIDATE                  ok
# -> 13  12  flags=SHARED_VALIDATE|SYNC             EOPNOTSUPP
# -> 14  B   flags=SHARED|SYNC                      EOPNOTSUPP
# -> 15  12  flags=SHARED_VALIDATE|0x200000         EOPNOTSUPP
# -> 16  B   flags=SHARED|0x200000                  ok
# -> 17  B   flags=SHARED|DENYWRITE                 ok
# -> 18  4   file=.                                 ENODEV
# -> 19  4   file=/proc/self/status                 ENODEV
# -> 20  B   off=0x7ffffffffffff000                 EOVERFLOW
# -> 21  B   limit=RLIMIT_AS=total_vm+8KiB          ok
# -> 22  21  limit=RLIMIT_AS=total_vm+4KiB          ENOMEM
# -> 23  B   limit=RLIMIT_MEMLOCK=64KiB             ok
# -> 24  23  flags=SHARED|LOCKED                    ok
# -> 25  24  limit=RLIMIT_MEMLOCK=0                 EPERM
# -> 26  24  len=1048576                            EAGAIN
# -> 27  B   prot=RX                                ok
# -> 28  27  file=noexec/libscan.so                 EPERM
# -> 29  B   file=noexec/libscan.so                 ok
# -> 30  29  prot=R                                 ok
# -> 31  30  then_mprotect=RX                       ok, mprotect EACCES
# -> 32  29  flags=SHARED|SYNC                      ok
# -> 33  29  flags=SHARED_VALIDATE|SYNC             EOPNOTSUPP
# -> 34  B   flags=SHARED|GROWSDOWN                 EINVAL
# -> 35  B   flags=SHARED|HUGETLB                   EINVAL
# -> A       file=anon open=RDWR prot=RW flags=PRIVATE|ANON len=2097152 off=0 ok
# -> 36  A   flags=PRIVATE|ANON|HUGETLB             ENOMEM
# -> open("/proc/self/exe", O_RDWR) while it runs: ETXTBSY
strace -qq -e trace=mmap -o mmap_errors.strace ./mmap_errors > /dev/null && grep ', 0x64)' mmap_errors.strace
# -> mmap(NULL, 8192, PROT_READ|PROT_WRITE, MAP_SHARED, 4, 0x64) = -1 EINVAL (Invalid argument)
sudo dd if=/dev/zero of=swap.img bs=1M count=16 status=none && sudo chmod 600 swap.img
sudo mkswap swap.img > /dev/null && sudo swapon swap.img
dd if=/dev/zero of=report.csv bs=64k count=1 status=none && sudo chattr +a report.csv
sudo ./mmap_errors --root-rows
# -> uid=0  swap.img: ext4, active swap=yes  report.csv: ext4, append-only=yes
# -> second fd open for writing during all rows: yes
# -> row ref inputs (row without ref) / change      result
# -> S       file=swap.img open=RDWR prot=R flags=SHARED len=8192 off=0 ok
# -> S1  S   prot=RW                                ETXTBSY
# -> S2  S1  flags=PRIVATE                          ok
# -> S3  S   then_mprotect=RW                       ok, mprotect ok
# -> P       file=report.csv open=RDONLY prot=R flags=SHARED len=8192 off=0 ok
# -> P1  P   open=RDWR|APPEND                       EACCES
# -> P2  P1  flags=PRIVATE                          ok
sudo swapoff swap.img && sudo chattr -a report.csv && sudo umount noexec
```

</details>

Bảng dưới gom các hàng theo mã lỗi, kèm dòng source quyết định. Mọi số dòng là của `mm/mmap.c` v6.8, trừ khi ghi file khác.

<div align="center">

| Mã lỗi | Điều kiện | Dòng kiểm | Hàng |
|:---|:---|:---|:---|
| `EBADF` | fd là -1 hay đã đóng | [1404-1406](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1404-L1406) | 1, 2 |
| `EACCES` | `MAP_SHARED` và `PROT_WRITE` với fd không có quyền ghi | [1315-1317](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1315-L1317) | 3 |
| `EACCES` | fd không có quyền đọc, kể cả `O_WRONLY` | [1333-1335](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1333-L1335) | 7 |
| `EACCES` | `MAP_SHARED` với file append-only, fd có quyền ghi | [1326-1327](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1326-L1327) | P1 |
| `EINVAL` | `length` bằng 0 | [1227-1228](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1227-L1228) | 8 |
| `EINVAL` | Offset lệch page: glibc chặn trước, kernel chặn lời gọi syscall trực tiếp | [mmap64.c 50-51](https://github.com/bminor/glibc/blob/glibc-2.39/sysdeps/unix/sysv/linux/mmap64.c#L50-L51), [sys_x86_64.c 90-91](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c#L90-L91) | 9, 10 |
| `EINVAL` | Không có kiểu chia sẻ | [1348-1349](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1348-L1349) | 11 |
| `EINVAL` | `MAP_GROWSDOWN` với file | [1344-1345](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1344-L1345) | 34 |
| `EINVAL` | `MAP_HUGETLB` với file ngoài hugetlbfs | [1409-1411](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1409-L1411) | 35 |
| `EOPNOTSUPP` | `MAP_SHARED_VALIDATE` với cờ ngoài danh sách filesystem khai báo | [1313-1314](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1313-L1314) | 15, 33 |
| `EOPNOTSUPP` | `MAP_SYNC` trên file ext4 không phải DAX | [ext4 file.c 794-795](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/file.c#L794-L795) | 13, 14 |
| `ENODEV` | File không có `f_op->mmap`: thư mục, `/proc/self/status` | [1342-1343](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1342-L1343) | 18, 19 |
| `EOVERFLOW` | Offset cộng length vượt kích thước file tối đa | [1200-1209](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1200-L1209) | 20 |
| `ENOMEM` | Vượt `RLIMIT_AS`, tính chính xác tới từng page | [3460-3463](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L3460-L3463) | 22 |
| `ENOMEM` | `MAP_HUGETLB` khi pool không đủ huge page | mục 7 | 36 |
| `EPERM` | `MAP_LOCKED` khi `RLIMIT_MEMLOCK` bằng 0 và thiếu `CAP_IPC_LOCK` | [1285-1287](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1285-L1287) | 25 |
| `EPERM` | `PROT_EXEC` trên mount `noexec` | [1336-1338](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1336-L1338) | 28 |
| `EAGAIN` | `MAP_LOCKED` vượt `RLIMIT_MEMLOCK` | [1164-1179](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1164-L1179), [1289-1290](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1289-L1290) | 26 |
| `ETXTBSY` | `MAP_SHARED` và `PROT_WRITE` trên swap file đang dùng | [1318-1319](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1318-L1319) | S1 |

</div>

Năm điều trong bảng dễ đoán sai:

- **Offset bị kiểm hai lần.** glibc so `offset` với mặt nạ 4095 và trả `EINVAL` mà không gọi syscall (hàng 9). Dòng strace ở cuối Output cho thấy cả lần chạy chỉ có một lời gọi `mmap` với offset `0x64`: đó là hàng 10, gọi thẳng `syscall()`.
- **`MAP_SHARED` không bỏ qua `MAP_SYNC`.** man page mmap(2) viết rằng mapping kiểu `MAP_SHARED` "will silently ignore this flag" ([mmap(2)](https://manpages.ubuntu.com/manpages/noble/en/man2/mmap.2.html), mục `MAP_SYNC`). Hàng 14 lại nhận `EOPNOTSUPP` trên ext4. Lý do là thứ tự trong `do_mmap()`: `calc_vm_flag_bits()` đổi `MAP_SYNC` thành `VM_SYNC` ở [dòng 1282](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1282-L1283) ([mman.h dòng 154-161](https://github.com/torvalds/linux/blob/v6.8/include/linux/mman.h#L154-L161)). Với `MAP_SHARED`, `do_mmap()` xóa các cờ nằm ngoài `LEGACY_MAP_MASK` ở [dòng 1310](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1299-L1311). Lúc đó `MAP_SYNC` đã thành `VM_SYNC`, nên phép xóa không gỡ được nó, và `ext4_file_mmap()` từ chối `VM_SYNC` trên file không phải DAX. Cờ lạ không có `VM_` tương ứng, như bit `0x200000` ở hàng 16, thì đúng là bị bỏ qua.
- **`mprotect()` không mở rộng được quyền mà fd không có.** `do_mmap()` ghi quyền cao nhất mà mapping được phép có vào các cờ `VM_MAYWRITE`, `VM_MAYEXEC` (`mr mw me` trong smaps). Mapping chỉ đọc của fd `O_RDONLY` (hàng 4) không có `VM_MAYWRITE`, nên `mprotect(PROT_READ|PROT_WRITE)` sau đó nhận `EACCES` (hàng 5). Mount `noexec` xóa `VM_MAYEXEC` (hàng 31). Phép kiểm nằm ở [mprotect.c dòng 778-781](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L778-L781).
- **`MAP_DENYWRITE` không còn tác dụng.** Hàng 17 map với cờ này trong khi hai fd khác đang mở file để ghi, và vẫn thành công. Cờ nằm trong `LEGACY_MAP_MASK` nhưng không được đổi thành cờ `VM_` nào ([mman.h dòng 34-58](https://github.com/torvalds/linux/blob/v6.8/include/linux/mman.h#L34-L58)). `ETXTBSY` từ `mmap()` chỉ còn ở phép kiểm swap file (hàng S1). File thực thi đang chạy thì nhận `ETXTBSY` sớm hơn, ở `open(O_RDWR)` (dòng `open("/proc/self/exe", O_RDWR)` trong Output, xem mục 6.5).
- **Các phép kiểm của `MAP_SHARED` chỉ có trong `do_mmap()`.** `MAP_PRIVATE` trên swap file và trên file append-only đều thành công (hàng S2, P2), vì ghi vào mapping private không tới file. Hàng S3 còn cho thấy `mprotect()` thêm được `PROT_WRITE` cho mapping `MAP_SHARED` chỉ đọc của swap file: `mprotect()` không lặp lại phép kiểm swap file. Lab không ghi thử vào mapping đó.

Chương trình dưới đây kiểm điều thứ hai. Nó map cùng một file trên ext4 và trên tmpfs với ba bộ cờ, rồi in dòng `VmFlags` của VMA trong smaps. Trên tmpfs, `MAP_SHARED|MAP_SYNC` thành công và VMA có cờ `sf` (`VM_SYNC`), vì `shmem_mmap()` không xét `VM_SYNC`. `MAP_SHARED_VALIDATE|MAP_SYNC` thì bị từ chối ở cả hai filesystem.

<details>
<summary>Code</summary>

```cpp
// MAP_SHARED does not drop MAP_SYNC before vm_flags: ext4 rejects it, tmpfs maps it with VM_SYNC ("sf").
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra vm_sync_flag.cpp -o vm_sync_flag && ./vm_sync_flag scan.log /dev/shm/scan.log
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/statfs.h>
#include <unistd.h>

static void print_vmflags(void *addr)
{
    char line[512], want[32];
    snprintf(want, sizeof want, "%lx-", (unsigned long)addr);
    bool in_vma = false;
    FILE *f = fopen("/proc/self/smaps", "r");
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, want, strlen(want)) == 0) in_vma = true;
        else if (in_vma && strncmp(line, "VmFlags:", 8) == 0) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
            printf("    %s\n", line);
            break;
        }
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    const int variants[] = {MAP_SHARED, MAP_SHARED | MAP_SYNC, MAP_SHARED_VALIDATE | MAP_SYNC};
    const char *names[] = {"MAP_SHARED", "MAP_SHARED|MAP_SYNC", "MAP_SHARED_VALIDATE|MAP_SYNC"};
    for (int a = 1; a < argc; a++) {
        int fd = open(argv[a], O_RDWR | O_CREAT | O_TRUNC, 0644);
        struct statfs s;
        if (fd < 0 || ftruncate(fd, 65536) != 0 || fstatfs(fd, &s) != 0) return 1;
        printf("%s (%s, 64 KiB), PROT_READ|PROT_WRITE, 8192 bytes\n", argv[a],
               s.f_type == 0xEF53 ? "ext4" : s.f_type == 0x01021994 ? "tmpfs" : "other");
        for (int i = 0; i < 3; i++) {
            void *p = mmap(nullptr, 8192, PROT_READ | PROT_WRITE, variants[i], fd, 0);
            printf("  %-30s %s\n", names[i], p == MAP_FAILED ? strerrorname_np(errno) : "ok");
            if (p != MAP_FAILED) {
                print_vmflags(p);
                munmap(p, 8192);
            }
        }
        close(fd);
        unlink(argv[a]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra vm_sync_flag.cpp -o vm_sync_flag && ./vm_sync_flag scan.log /dev/shm/scan.log
# -> scan.log (ext4, 64 KiB), PROT_READ|PROT_WRITE, 8192 bytes
# ->   MAP_SHARED                     ok
# ->     VmFlags: rd wr sh mr mw me ms sd
# ->   MAP_SHARED|MAP_SYNC            EOPNOTSUPP
# ->   MAP_SHARED_VALIDATE|MAP_SYNC   EOPNOTSUPP
# -> /dev/shm/scan.log (tmpfs, 64 KiB), PROT_READ|PROT_WRITE, 8192 bytes
# ->   MAP_SHARED                     ok
# ->     VmFlags: rd wr sh mr mw me ms sd
# ->   MAP_SHARED|MAP_SYNC            ok
# ->     VmFlags: rd wr sh mr mw me ms sf sd
# ->   MAP_SHARED_VALIDATE|MAP_SYNC   EOPNOTSUPP
```

</details>

### 2.4. Vòng đời của mapping

VMA giữ tham chiếu riêng tới file, nên `close(fd)` ngay sau `mmap()` không ảnh hưởng tới mapping. `mmap_region()` gán `vma->vm_file = get_file(file)` ([mmap.c dòng 2820-2839](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2820-L2839)). Tham chiếu này chỉ được trả khi VMA bị gỡ, trong `remove_vma()` ([dòng 134-149](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L134-L149)).

Chương trình dưới đây map `scan.log` 16 MiB với `MAP_SHARED`, đóng fd ngay, rồi `unlink()` file trong khi vẫn map. Ở mỗi bước nó đọc và ghi qua mapping, in số fd đang mở, dòng maps, và số block trống của filesystem (`f_bfree` của `statfs()`).

<details>
<summary>Code</summary>

```cpp
// A mapping keeps its file alive after close() and unlink(); the blocks come back at munmap().
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra mmap_lifetime.cpp -o mmap_lifetime && ./mmap_lifetime
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>
#include <vector>

static int open_fds()
{
    int n = 0;
    DIR *d = opendir("/proc/self/fd");
    while (dirent *e = readdir(d))
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1;  // the DIR stream's own fd
}

static std::string maps_line(void *addr)
{
    char line[512], want[32];
    snprintf(want, sizeof want, "%lx-", (unsigned long)addr);
    std::string out = "(not found)";
    FILE *f = fopen("/proc/self/maps", "r");
    while (fgets(line, sizeof line, f))
        if (strncmp(line, want, strlen(want)) == 0) {
            line[strcspn(line, "\n")] = 0;
            out = strchr(line, ' ') + 1;  // drop the address range, it changes per run
            break;
        }
    fclose(f);
    return out;
}

static long long free_kib()
{
    struct statfs s;
    statfs(".", &s);
    return (long long)s.f_bfree * s.f_bsize / 1024;
}

int main()
{
    const size_t size = 16 << 20;
    struct statfs s;
    statfs(".", &s);
    printf("fs: %s, block %ld B, scan.log %zu MiB, MAP_SHARED, PROT_READ|PROT_WRITE\n",
           s.f_type == 0xEF53 ? "ext4" : "other", (long)s.f_bsize, size >> 20);

    std::vector<char> data(size, 'a');
    int fd = open("scan.log", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (write(fd, data.data(), size) != (ssize_t)size || fsync(fd) != 0) return 1;
    close(fd);
    sync();

    int fds_before = open_fds();
    fd = open("scan.log", O_RDWR);
    int fds_open = open_fds();
    char *p = (char *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return 1;
    close(fd);
    printf("open fds: before open %d, after open %d, after mmap+close %d\n", fds_before, fds_open,
           open_fds());
    printf("maps after close : %s\n", maps_line(p).c_str());
    p[1] = 'b';
    printf("after close : read p[0]='%c', wrote p[1]='b', read back '%c'\n", p[0], p[1]);

    long long before = free_kib();
    unlink("scan.log");
    long long after_unlink = free_kib();
    struct stat st;
    int st_rc = stat("scan.log", &st);
    printf("stat(\"scan.log\") after unlink: %s\n", st_rc == 0 ? "ok" : strerrorname_np(errno));
    printf("maps after unlink: %s\n", maps_line(p).c_str());
    p[size - 1] = 'z';
    int ms = msync(p, size, MS_SYNC);
    printf("after unlink: read p[1]='%c', wrote p[last]='z', read back '%c', msync %s\n", p[1],
           p[size - 1], ms == 0 ? "ok" : strerrorname_np(errno));

    munmap(p, size);
    long long after_munmap = free_kib();
    printf("f_bfree KiB: before unlink %lld, after unlink %lld (%+lld), after munmap %lld (%+lld)\n",
           before, after_unlink, after_unlink - before, after_munmap, after_munmap - after_unlink);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mmap_lifetime.cpp -o mmap_lifetime && ./mmap_lifetime
# -> fs: ext4, block 4096 B, scan.log 16 MiB, MAP_SHARED, PROT_READ|PROT_WRITE
# -> open fds: before open 3, after open 4, after mmap+close 3
# -> maps after close : rw-s 00000000 fd:01 262251                     /srv/mmap/scan.log
# -> after close : read p[0]='a', wrote p[1]='b', read back 'b'
# -> stat("scan.log") after unlink: ENOENT
# -> maps after unlink: rw-s 00000000 fd:01 262251                     /srv/mmap/scan.log (deleted)
# -> after unlink: read p[1]='b', wrote p[last]='z', read back 'z', msync ok
# -> f_bfree KiB: before unlink 17101784, after unlink 17101784 (+0), after munmap 17118168 (+16384)
```

</details>

Kết quả theo từng bước:

- Sau `close()`, process còn 3 fd như trước khi mở file, nhưng đọc và ghi qua mapping vẫn chạy.
- Sau `unlink()`, `stat()` báo `ENOENT`, dòng maps thêm chữ `(deleted)`, còn đọc, ghi và `msync()` vẫn thành công. Inode không còn tên nhưng còn được tham chiếu, như file đang mở bị xóa ([inode.md mục 10.2](../../filesystem/inode/inode.md#102-xoá-file-đang-mở)).
- Số block trống không đổi khi `unlink()` (+0 KiB) và tăng đúng 16384 KiB, bằng cỡ file, khi `munmap()`. `munmap()` gỡ VMA, `fput()` trả tham chiếu cuối, và ext4 giải phóng inode cùng các block của nó.

> Mapping giữ file sống. Một process map file rồi quên `munmap()` giữ chỗ trên đĩa của file đó cho tới khi process thoát, dù file đã bị xóa và fd đã đóng. Dấu vết duy nhất là dòng maps có chữ `(deleted)`, vì `/proc/<pid>/fd` không còn fd nào trỏ tới file.

## 3. Mapping file và page cache

Mapping file không có bộ nhớ riêng. PTE của nó trỏ thẳng vào page trong page cache của file, đúng page mà `read()` chép dữ liệu ra. Mọi hành vi của mapping file, từ page fault tới ghi về đĩa, đều đi qua page cache. Mục này chỉ nói phần page cache mà mmap cần. LRU, reclaim và thuật toán readahead đầy đủ thuộc note sẽ viết ở `memory/page_cache/`.

### 3.1. Một page cho nhiều process

Mỗi inode có một `struct address_space` (`inode->i_mapping`). Trường `i_pages` của nó là một xarray: khóa là chỉ số page trong file (offset chia 4096), giá trị là folio chứa page đó. Folio là một hay nhiều page liền nhau mà kernel quản lý như một khối. Page cache của một file chỉ có một bản, dù bao nhiêu process đọc hay map file đó.

Hình dưới cho thấy hai đường tới cùng một folio. Process A và process B map `resources.pak`, nên PTE của chúng trỏ vào cùng page vật lý. Process C gọi `read()`, và kernel chép byte từ cùng folio đó vào buffer của C.

<p align="center">
  <img src="images/page_cache_sharing.svg" alt="Process A và B map resources.pak nên PTE của chúng trỏ vào cùng một folio trong page cache của file, còn process C gọi read() và nhận bản chép của folio đó vào buffer riêng">
</p>

Từ hình suy ra ba điều. Thứ nhất, đọc qua mapping không chép dữ liệu: CPU đọc thẳng page của page cache. Thứ hai, process A ghi vào mapping `MAP_SHARED` thì process B thấy ngay, và `read()` của C cũng thấy ngay, vì cả ba nhìn vào cùng một page (mục 4.5). Thứ ba, `address_space` còn giữ cây `i_mmap` gồm mọi VMA đang map file ([mmap.c dòng 2900-2911](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2900-L2911)). Truncate và writeback dùng cây này để tìm mọi PTE trỏ vào một page (mục 4.1, 6.3). Page anonymous dùng chung giữa hai process đi theo cùng nguyên tắc, có ở [shared_memory.md mục 2.1](../../multithread/process/ipc/shared_memory/shared_memory.md#21-một-page-trong-hai-page-table).

### 3.2. Page fault đầu tiên

`mmap()` không tạo PTE nào. Lần đầu chạm một page, CPU gây page fault. Kernel tìm VMA chứa địa chỉ và kiểm quyền ([vma.md mục 6](../virtual_memory/vma/vma.md#6-page-fault-và-vma)). Với VMA của file, `do_fault()` chọn một trong ba hàm theo kiểu truy cập ([memory.c dòng 4887-4892](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4887-L4892)):

<div align="center">

| Truy cập | Hàm | Mục |
|:---|:---|:---|
| Đọc | `do_read_fault()` | 3.2, 3.3 |
| Ghi, VMA không có `VM_SHARED` | `do_cow_fault()` | 5.1 |
| Ghi, VMA có `VM_SHARED` | `do_shared_fault()` | 4.1 |

</div>

`do_read_fault()` thử fault-around trước (mục 3.3), rồi gọi `.fault` của `vm_ops`, với ext4 là `filemap_fault()` ([memory.c dòng 4738-4768](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4738-L4768)). `filemap_fault()` tìm folio trong `i_pages` ([filemap.c dòng 3225-3248](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3225-L3248)):

- **Có folio**: đây là minor fault. Nếu folio mang cờ `PG_readahead`, kernel bắt đầu readahead đợt tiếp theo trước khi map (mục 3.4).
- **Không có folio**: kernel tăng bộ đếm `PGMAJFAULT`, đánh dấu `VM_FAULT_MAJOR`, đọc trước một cửa sổ quanh page (mục 3.4), rồi chờ page cần dùng đọc xong.

Cuối cùng `finish_fault()` ghi PTE trỏ vào page. Khác biệt minor và major fault có trong [paging.md mục 4.3](../paging/paging.md#43-minor-fault-và-major-fault).

Chương trình dưới đây map `scan.log` 64 MiB trên ext4, đọc một byte ở mỗi page theo thứ tự, rồi in các bộ đếm của kernel. `minflt` và `majflt` lấy từ `getrusage()`. `pgmajflt` là bộ đếm `pgmajfault` của `/proc/vmstat`. `sleeps` là số lần process tự ngủ (`ru_nvcsw`): trong vòng lặp này chỉ page fault mới làm process ngủ. `rd_ios` và `rd_KiB` là số lần đọc và số KiB đọc của đĩa `vda` (`/sys/block/vda/stat`). Hai hàng `warm` đọc trước cả file bằng `pread()`. Hai hàng `cold` xóa page cache bằng `drop_caches` trước khi map. Cột `fab` là `fault_around_bytes`, tham số của mục 3.3.

<details>
<summary>Code</summary>

```cpp
// Faults, major faults and disk reads when a 64 MiB file mapping is read one byte per page.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra fault_cost.cpp -o fault_cost && sudo ./fault_cost
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const char *fab_path = "/sys/kernel/debug/fault_around_bytes";
static const long page = 4096;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void write_text(const char *path, const std::string &text) {
    std::ofstream out(path);
    out << text;
    out.close();
    if (!out) die(path);
}

static std::string read_word(const char *path) {
    std::ifstream in(path);
    std::string word;
    in >> word;
    return word;
}

struct disk_stat {
    unsigned long long read_ios = 0, read_sectors = 0;
};

static disk_stat read_disk() {
    std::ifstream in("/sys/block/vda/stat");
    unsigned long long merges = 0;
    disk_stat s;
    in >> s.read_ios >> merges >> s.read_sectors;
    return s;
}

static unsigned long long vmstat(const std::string &name) {
    std::ifstream in("/proc/vmstat");
    std::string key;
    unsigned long long value = 0;
    while (in >> key >> value)
        if (key == name) return value;
    return 0;
}

static void warm_cache(int fd, long size) {
    std::vector<char> buf(1 << 20);
    for (long off = 0; off < size; off += (long)buf.size())
        if (pread(fd, buf.data(), buf.size(), off) < 0) die("pread");
}

static long cached_pages(const char *addr, long size) {
    std::vector<unsigned char> vec(size / page);
    if (mincore((void *)addr, size, vec.data()) != 0) die("mincore");
    long n = 0;
    for (unsigned char v : vec) n += v & 1;
    return n;
}

static void run_row(int row, bool cold, long fab) {
    write_text(fab_path, std::to_string(fab));
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    struct stat st;
    fstat(fd, &st);
    long size = st.st_size;
    if (cold) {
        sync();
        write_text("/proc/sys/vm/drop_caches", "3");
    } else {
        warm_cache(fd, size);
    }
    char *map = (char *)mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    long cached_before = cached_pages(map, size);

    struct rusage r0, r1;
    disk_stat d0 = read_disk();
    unsigned long long pgmaj0 = vmstat("pgmajfault");
    getrusage(RUSAGE_SELF, &r0);
    volatile unsigned long sum = 0;
    long pages = size / page;
    for (long i = 0; i < pages; i++) sum += (unsigned char)map[i * page];
    getrusage(RUSAGE_SELF, &r1);
    unsigned long long pgmaj1 = vmstat("pgmajfault");
    disk_stat d1 = read_disk();

    long minflt = r1.ru_minflt - r0.ru_minflt;
    long majflt = r1.ru_majflt - r0.ru_majflt;
    long sleeps = r1.ru_nvcsw - r0.ru_nvcsw;
    unsigned long long ios = d1.read_ios - d0.read_ios;
    unsigned long long kib = (d1.read_sectors - d0.read_sectors) / 2;
    printf("%3d %-4s %6ld %4lu %6ld %6ld %6ld %8llu %7.2f %6ld %6llu %7llu %6.1f %6ld %6ld\n", row,
           cold ? "cold" : "warm", fab, ((unsigned long)map % 65536) / 1024, pages, minflt,
           majflt, pgmaj1 - pgmaj0,
           16.0 * (minflt + majflt) / pages, sleeps, ios, kib, ios ? (double)kib / ios : 0.0,
           cached_before, cached_pages(map, size));
    munmap(map, size);
    close(fd);
}

int main() {
    struct statfs fs;
    if (statfs(file_name, &fs) != 0) die("statfs");
    struct stat st;
    if (stat(file_name, &st) != 0) die("stat");
    printf("file %s, %ld MiB, fs magic 0x%lx (ext4 = 0xef53), MAP_SHARED|PROT_READ, one byte per page\n",
           file_name, (long)(st.st_size >> 20), (unsigned long)fs.f_type);
    printf("read_ahead_kb %s, max_sectors_kb %s\n",
           read_word("/sys/block/vda/queue/read_ahead_kb").c_str(),
           read_word("/sys/block/vda/queue/max_sectors_kb").c_str());
    printf("row cache    fab va%%64K pages minflt majflt pgmajflt flt/16pg sleeps rd_ios  rd_KiB KiB/io cached cached\n");
    printf("                  (KiB)                       (vmstat)                                     before  after\n");
    run_row(1, false, 65536);
    run_row(2, false, 4096);
    run_row(3, true, 65536);
    run_row(4, true, 4096);
    write_text(fab_path, "65536");
    printf("fault_around_bytes restored to %s\n", read_word(fab_path).c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=scan.log bs=1M count=64 status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra fault_cost.cpp -o fault_cost && sudo ./fault_cost
# -> file scan.log, 64 MiB, fs magic 0xef53 (ext4 = 0xef53), MAP_SHARED|PROT_READ, one byte per page
# -> read_ahead_kb 128, max_sectors_kb 1280
# -> row cache    fab va%64K pages minflt majflt pgmajflt flt/16pg sleeps rd_ios  rd_KiB KiB/io cached cached
# ->                   (KiB)                       (vmstat)                                     before  after
# ->   1 warm  65536    0  16384   1024      0        0    1.00      0      0       0    0.0  16384  16384
# ->   2 warm   4096    0  16384  16384      0        0   16.00      0      0       0    0.0  16384  16384
# ->   3 cold  65536    0  16384   1024      1        1    1.00    336    514   65544  127.5      0  16384
# ->   4 cold   4096    0  16384  16383      1        1   16.00    305    512   65536  128.0      0  16384
# -> fault_around_bytes restored to 65536
```

</details>

Hàng 3 là trường hợp cache lạnh với cấu hình mặc định:

- **Chỉ một major fault.** Fault đầu tiên, ở page 0, không thấy folio nào. Mọi fault sau đó đều thấy folio mà readahead đã chèn vào cache, nên đều là minor.
- **Đĩa đọc 512 lần, mỗi lần 128 KiB**, tức cả file 65536 KiB. Bộ đếm của đĩa tính cho cả máy, và hàng 3 có thêm 2 lần đọc nhỏ, ra 514 lần. Lab không cho biết hai lần đọc đó của ai, có lẽ của process khác.
- **Process ngủ 336 lần dù chỉ có một major fault.** Page có thể đã nằm trong cache nhưng còn khóa vì I/O chưa xong. Fault chạm page đó phải ngủ chờ, và kernel vẫn đếm nó là minor.

Điều thứ ba đến từ cách đếm: fault phải chờ page đang khóa được đếm là minor, vì lần thử lại không mang `FAULT_FLAG_TRIED`. `mm_account_fault()` coi fault là major khi kết quả cuối có `VM_FAULT_MAJOR`, hoặc khi fault đã phải thử lại (`FAULT_FLAG_TRIED`) ([memory.c dòng 5350-5355](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5350-L5355)). Fault chờ page đang khóa thì thả lock, ngủ, rồi trả `VM_FAULT_RETRY` không kèm `VM_FAULT_MAJOR` ([filemap.c dòng 3266](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3266-L3267), [dòng 3360](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3360)). Trên x86, lần thử đầu chạy dưới per-VMA lock. Khi lần đó trả `VM_FAULT_RETRY`, hàm xử lý fault của x86 chỉ thêm `FAULT_FLAG_TRIED` cho lần thử lại nếu kết quả có `VM_FAULT_MAJOR` ([fault.c dòng 1355-1365](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1355-L1365)). Lần thử lại vì thế được đếm như lần đầu, và là minor.

> `majflt` đếm số lần không thấy page trong page cache, không đếm số lần chờ đĩa. Muốn biết process chờ I/O bao nhiêu, đọc số lần đọc của đĩa và thời gian, đừng đọc `majflt`.

### 3.3. Fault-around

Fault đọc không chỉ map một page. `do_read_fault()` gọi `do_fault_around()` trước, và hàm này map một loạt page kề bên đã có sẵn trong page cache ([memory.c dòng 4692-4722](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4692-L4722)). Lợi ích là bớt fault: đọc tuần tự một file nằm sẵn trong cache chỉ tốn một fault cho 16 page. Hàng 1 của lab ở mục 3.2 đo đúng con số đó: 1024 fault cho 16384 page. Hàng 2 đặt `fault_around_bytes` 4096, tức một page, là giá trị tắt fault-around, và cần 16384 fault.

Cửa sổ fault-around được tính như sau:

```cpp
// mm/memory.c, do_fault_around(): PTE indexes inside one page table
from_pte = max(ALIGN_DOWN(pte_off, nr_pages),
               pte_off - min(pte_off, vma_off));
to_pte = min3(from_pte + nr_pages, (pgoff_t)PTRS_PER_PTE,
              pte_off + vma_pages(vmf->vma) - vma_off) - 1;
```

Trong đó `pte_off` là vị trí của địa chỉ bị fault trong page table (0 tới 511), `vma_off` là vị trí của page trong VMA, và `nr_pages` là `fault_around_pages`. Giá trị mặc định là 65536 byte, tức 16 page ([dòng 4633-4634](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4633-L4634)). Ba quy tắc đọc ra từ đoạn code:

- **Cửa sổ căn theo địa chỉ ảo**, không theo offset trong file: nó bắt đầu ở bội của 16 trong page table.
- **Cửa sổ bị kẹp trong VMA.** Nếu điểm đầu sau khi căn nằm trước VMA, điểm đầu dời tới đầu VMA và cửa sổ vẫn đủ 16 page. Điểm cuối không vượt cuối VMA, cũng không vượt cuối page table.
- **Chỉ page sẵn sàng mới được map.** `filemap_map_pages()` duyệt cache bằng `next_uptodate_folio()`, hàm bỏ qua page không có trong cache, page đang khóa, page chưa đọc xong, và page mang cờ `PG_readahead` ([filemap.c dòng 3392-3431](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3392-L3431)). Fault-around không bao giờ bắt đầu I/O.

Fault-around chỉ chạy cho fault đọc. Fault ghi đi tới `do_cow_fault()` hay `do_shared_fault()` và map đúng một page.

Chương trình dưới đây kiểm từng quy tắc. Nó giữ trước một vùng 2 MiB căn theo 2 MiB, để vùng bắt đầu ở PTE số 0 của một page table. Mỗi bước tạo mapping mới trong vùng đó, chạm một page, rồi in hai dòng. Dòng `cache` là page nào của file nằm trong page cache trước khi chạm, theo `mincore()`. Dòng `ptes` là page nào của vùng có PTE sau khi chạm, theo bit 63 của `/proc/self/pagemap`.

<details>
<summary>Code</summary>

```cpp
// Which PTEs one fault fills in a file mapping: fault-around window, holes, marker, writes.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra fault_around.cpp -o fault_around && sudo ./fault_around
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const long page = 4096;
static const long shown = 64;
static int pagemap_fd = -1;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void warm_cache(int fd, long size) {
    std::vector<char> buf(1 << 20);
    for (long off = 0; off < size; off += (long)buf.size())
        if (pread(fd, buf.data(), buf.size(), off) < 0) die("pread");
}

static void evict(int fd, long first, long count) {
    fdatasync(fd);
    if (posix_fadvise(fd, first * page, count * page, POSIX_FADV_DONTNEED) != 0) die("fadvise");
}

// One character per page of the reserved region: P = PTE present, . = no PTE, - = not mapped.
static std::string pte_line(char *region, char *map, long map_pages) {
    std::string line;
    for (long i = 0; i < shown; i++) {
        char *addr = region + i * page;
        if (addr < map || addr >= map + map_pages * page) {
            line += '-';
            continue;
        }
        uint64_t entry = 0;
        off_t off = (off_t)((uintptr_t)addr / page) * 8;
        if (pread(pagemap_fd, &entry, 8, off) != 8) die("pagemap");
        line += (entry >> 63) & 1 ? 'P' : '.';
    }
    return line;
}

static std::string cache_line(int fd) {
    void *probe = mmap(nullptr, shown * page, PROT_READ, MAP_SHARED, fd, 0);
    if (probe == MAP_FAILED) die("mmap probe");
    std::vector<unsigned char> vec(shown);
    if (mincore(probe, shown * page, vec.data()) != 0) die("mincore");
    munmap(probe, shown * page);
    std::string line;
    for (unsigned char v : vec) line += v & 1 ? 'C' : '.';
    return line;
}

struct step {
    const char *name;
    long skew;        // mapping start = region + skew pages
    long map_pages;   // length of the mapping in pages
    long touch;       // page of the mapping touched
    int map_flags;
    int prot;
    bool write;
    long evict_first, evict_count;  // pages of the file evicted before mapping
    bool marker;      // leave a PG_readahead marker: evict pages 0-63, then read(2) page 0
};

static void run_step(const step &s, char *region, long file_size) {
    int fd = open(file_name, s.write && (s.map_flags & MAP_SHARED) ? O_RDWR : O_RDONLY);
    if (fd < 0) die("open");
    warm_cache(fd, file_size);
    if (s.evict_count) evict(fd, s.evict_first, s.evict_count);
    if (s.marker) {
        evict(fd, 0, shown);
        char byte;
        if (pread(fd, &byte, 1, 0) != 1) die("pread page 0");
    }
    std::string cache = cache_line(fd);
    unsigned char old = 0;
    if (pread(fd, &old, 1, s.touch * page) != 1) die("pread old");

    char *map = (char *)mmap(region + s.skew * page, s.map_pages * page, s.prot,
                             s.map_flags | MAP_FIXED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    volatile char *target = map + s.touch * page;
    if (s.write)
        *target = (char)old;  // write the byte it already holds: file content unchanged
    else
        (void)*target;
    printf("%-34s cache %s\n", s.name, cache.c_str());
    printf("%-34s ptes  %s\n", "", pte_line(region, map, s.map_pages).c_str());
    if (s.marker) {
        (void)*(volatile char *)(map + 1 * page);
        usleep(100000);  // let the readahead I/O finish: mincore() counts only uptodate pages
        printf("%-34s cache %s\n", "  then read page 1", cache_line(fd).c_str());
        printf("%-34s ptes  %s\n", "", pte_line(region, map, s.map_pages).c_str());
    }
    // Put the PROT_NONE reservation back so the next step starts from an empty region.
    if (mmap(region, 2 * shown * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) ==
        MAP_FAILED)
        die("re-reserve");
    close(fd);
}

int main() {
    struct statfs fs;
    struct stat st;
    if (statfs(file_name, &fs) != 0 || stat(file_name, &st) != 0) die("stat");
    std::ifstream fab("/sys/kernel/debug/fault_around_bytes");
    std::string fab_value;
    fab >> fab_value;
    printf("file %s, %ld MiB, fs magic 0x%lx (ext4 = 0xef53), fault_around_bytes %s\n", file_name,
           (long)(st.st_size >> 20), (unsigned long)fs.f_type, fab_value.c_str());
    pagemap_fd = open("/proc/self/pagemap", O_RDONLY);
    if (pagemap_fd < 0) die("pagemap");

    // Reserve 4 MiB and keep a 2 MiB aligned region inside it: one page table, PTE index 0.
    long reserve = 4L << 20;
    char *raw = (char *)mmap(nullptr, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) die("reserve");
    char *region = (char *)(((uintptr_t)raw + (2L << 20) - 1) & ~((2UL << 20) - 1));
    printf("region start %% 2 MiB = %lu\n",
           (unsigned long)((uintptr_t)region % (2L << 20)));
    printf("cache: file pages 0-63, C = in page cache (mincore)\n");
    printf("ptes:  region pages 0-63, P = PTE present (pagemap bit 63), . = none, - = outside the mapping\n");

    const int rd = PROT_READ, rw = PROT_READ | PROT_WRITE;
    const step steps[] = {
        {"1 read page 5, aligned", 0, 64, 5, MAP_SHARED, rd, false, 0, 0, false},
        {"2 read page 5, file pages 8-11 out", 0, 64, 5, MAP_SHARED, rd, false, 8, 4, false},
        {"3 read page 3, PG_readahead marker", 0, 64, 3, MAP_SHARED, rd, false, 0, 0, true},
        {"4 start +4 pages, read map page 5", 4, 60, 5, MAP_SHARED, rd, false, 0, 0, false},
        {"5 start +4 pages, read map page 13", 4, 60, 13, MAP_SHARED, rd, false, 0, 0, false},
        {"6 3-page mapping, read page 1", 0, 3, 1, MAP_SHARED, rd, false, 0, 0, false},
        {"7 write page 5, MAP_SHARED", 0, 64, 5, MAP_SHARED, rw, true, 0, 0, false},
        {"8 write page 5, MAP_PRIVATE", 0, 64, 5, MAP_PRIVATE, rw, true, 0, 0, false},
    };
    for (const step &s : steps) run_step(s, region, st.st_size);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=scan.log bs=1M count=64 status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra fault_around.cpp -o fault_around && sudo ./fault_around
# -> file scan.log, 64 MiB, fs magic 0xef53 (ext4 = 0xef53), fault_around_bytes 65536
# -> region start % 2 MiB = 0
# -> cache: file pages 0-63, C = in page cache (mincore)
# -> ptes:  region pages 0-63, P = PTE present (pagemap bit 63), . = none, - = outside the mapping
# -> 1 read page 5, aligned             cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  PPPPPPPPPPPPPPPP................................................
# -> 2 read page 5, file pages 8-11 out cache CCCCCCCC....CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  PPPPPPPP....PPPP................................................
# -> 3 read page 3, PG_readahead marker cache CCCC............................................................
# ->                                    ptes  P.PP............................................................
# ->   then read page 1                 cache CCCCCCCCCCCC....................................................
# ->                                    ptes  PPPP............................................................
# -> 4 start +4 pages, read map page 5  cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  ----PPPPPPPPPPPPPPPP............................................
# -> 5 start +4 pages, read map page 13 cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  ----............PPPPPPPPPPPPPPPP................................
# -> 6 3-page mapping, read page 1      cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  PPP-------------------------------------------------------------
# -> 7 write page 5, MAP_SHARED         cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  .....P..........................................................
# -> 8 write page 5, MAP_PRIVATE        cache CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
# ->                                    ptes  .....P..........................................................
```

</details>

Từng bước:

- **Bước 1**: chạm page 5 thì PTE 0-15 có mặt. Cửa sổ là `ALIGN_DOWN(5, 16) = 0` tới 15.
- **Bước 2**: page 8-11 bị đẩy khỏi cache bằng `posix_fadvise(POSIX_FADV_DONTNEED)`. Fault-around map 0-7 và 12-15, bỏ trống 8-11, và không đọc chúng từ đĩa.
- **Bước 3**: cache chỉ có page 0-3, do một `pread()` 1 byte ở đầu file đọc trước. Lần `read()` đầu tiên của một file mở cửa sổ readahead 4 page và đặt cờ `PG_readahead` lên page 1 ([readahead.c dòng 642-645](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L642-L645), cơ chế ở mục 3.4). Chạm page 3 thì PTE 0, 2, 3 có mặt, page 1 bị bỏ qua. Chạm page 1 sau đó là một fault riêng. Fault này thấy cờ và đọc tiếp page 4-11.
- **Bước 4 và 5**: mapping bắt đầu ở page 4 của vùng. Chạm page 5 của mapping (page 9 của vùng) thì điểm đầu sau khi căn là page 0 của vùng, nằm trước VMA. Cửa sổ dời tới đầu VMA và vẫn đủ 16 page: page 4-19 của vùng. Chạm page 13 của mapping (page 17 của vùng) thì cửa sổ là page 16-31 của vùng, tức page 12-27 của file. Cửa sổ theo địa chỉ ảo, không theo offset trong file.
- **Bước 6**: mapping chỉ có 3 page, nên chỉ có 3 PTE, dù page 3-15 của file đều nằm trong cache.
- **Bước 7 và 8**: lần truy cập đầu là ghi, cả với `MAP_SHARED` lẫn `MAP_PRIVATE`. Chỉ page 5 có PTE.

`fault_around_bytes` nằm trong debugfs, ở `/sys/kernel/debug/fault_around_bytes`. Giá trị lớn hơn 512 page bị từ chối với `EINVAL`. Giá trị hợp lệ được làm tròn xuống lũy thừa của 2 và ít nhất là một page. Giá trị một page tắt fault-around ([memory.c dòng 4647-4659](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4647-L4659), [dòng 4724-4736](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4724-L4736)).

### 3.4. Readahead khi page fault

Khi page fault không thấy page trong cache, kernel không đọc riêng page đó mà đọc cả một cửa sổ quanh nó. Trạng thái của việc đọc trước nằm trong `struct file_ra_state`, trường `f_ra` của mỗi `struct file` ([fs.h dòng 956-977](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L956-L977)):

<div align="center">

| Trường | Ý nghĩa |
|:---|:---|
| `ra_pages` | Cỡ cửa sổ tối đa, chép từ `read_ahead_kb` của thiết bị khi mở file. 128 KiB là 32 page |
| `start`, `size` | Cửa sổ đọc trước gần nhất, tính bằng page |
| `async_size` | Số page cuối cửa sổ. Chạm page đầu tiên của nhóm này thì đọc cửa sổ kế tiếp |
| `mmap_miss` | Bộ đếm miss trừ hit của page fault, chặn ở 1000 |

</div>

`ra_pages` được chép lúc `open()` ([readahead.c dòng 134-144](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L134-L144)), nên đổi `read_ahead_kb` không ảnh hưởng tới file đã mở.

Khi fault không thấy page (miss), `do_sync_mmap_readahead()` quyết định theo thứ tự ([filemap.c dòng 3103-3155](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3103-L3155)):

1. VMA có `VM_HUGEPAGE` (từ `MADV_HUGEPAGE`): căn chỉ số page xuống bội của 512, tức một PMD 2 MiB, rồi đọc 1024 page. VMA có cả `VM_RAND_READ` thì đọc 512 page. `async_size` là 512. Nhánh này đứng trước quy tắc 2 và 3, nên `MADV_RANDOM` và `read_ahead_kb` 0 không tắt được việc đọc trước.
2. VMA có `VM_RAND_READ` (từ `MADV_RANDOM`): không đọc trước, chỉ đọc page cần dùng.
3. `ra_pages` bằng 0: cũng chỉ đọc page cần dùng.
4. VMA có `VM_SEQ_READ` (từ `MADV_SEQUENTIAL`): đọc trước như `read()` tuần tự, bằng `page_cache_sync_ra()`.
5. Còn lại: tăng `mmap_miss`. Nếu `mmap_miss` vượt `MMAP_LOTSAMISS` (100), chỉ đọc page cần dùng.
6. Nếu không, read-around (đọc vòng quanh): `start = pgoff - ra_pages/2` (không nhỏ hơn 0), `size = ra_pages`, `async_size = ra_pages/4`.

Khi fault thấy page (hit), `do_async_mmap_readahead()` giảm `mmap_miss` đi 1. Nếu page mang cờ `PG_readahead`, nó đọc cửa sổ kế tiếp mà không chờ ([dòng 3157-3184](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3157-L3184)). Cờ đó được đặt khi đọc trước, lên page ở vị trí `start + size - async_size` ([readahead.c dòng 258-259](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L258-L259)).

Hình dưới cho thấy mấy fault đầu của hàng 3 ở lab mục 3.2, với `read_ahead_kb` 128. Fault ở page 0 là miss: `start = max(0, 0 - 16) = 0`, `size = 32`, `async_size = 8`. Kernel đọc page 0-31 trong một I/O 128 KiB và đặt cờ lên page 32 - 8 = 24. Fault-around của các fault sau map page 0-15 và 16-31, nhưng bỏ qua page 24 vì nó mang cờ. Page 24 vì vậy cần fault riêng. Fault đó đọc trước page 32-63, và cờ của cửa sổ mới nằm ở page 32, trùng đầu một cửa sổ fault-around. Fault ở page 32 vì vậy làm cả hai việc: thấy cờ để đọc trước, và map các page còn lại của cửa sổ 32-47. Page mang cờ không cần fault riêng nữa, và từ đó mỗi cửa sổ 32 page tốn đúng hai fault. Tổng là 1024 fault cho 1024 cửa sổ fault-around, cộng một fault ở page 24, tức 1025, đúng bằng 1 major cộng 1024 minor của hàng 3.

<p align="center">
  <img src="images/readahead_window.svg" alt="Đọc tuần tự 64 page đầu của file chưa có trong cache: I/O 1 đọc page 0-31 và đặt cờ PG_readahead ở page 24, fault-around bỏ qua page 24 nên page này cần fault riêng, và fault đó bắt đầu I/O 2 đọc page 32-63 với cờ ở page 32">
</p>

Chương trình dưới đây xóa page cache trước mỗi hàng, rồi chạm `scan.log` theo một mẫu truy cập. Mỗi hàng đổi một đầu vào: thứ tự truy cập, gợi ý `madvise()` (mục 8.2), hay `read_ahead_kb` (ghi trước khi mở file). Mẫu ngẫu nhiên chạm 2048 page khác nhau của file 16384 page. Hai bảng cuối chia mẫu ngẫu nhiên thành từng nhóm 100 major fault, và in số KiB đĩa đọc cho mỗi major fault, với fault-around bật (65536) và tắt (4096).

<details>
<summary>Code</summary>

```cpp
// Disk reads behind page faults on a cold 64 MiB file mapping: madvise, access order, read_ahead_kb.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra readahead_fault.cpp -o readahead_fault && sudo ./readahead_fault
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <random>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const char *ra_path = "/sys/block/vda/queue/read_ahead_kb";
static const char *fab_path = "/sys/kernel/debug/fault_around_bytes";
static const long page = 4096;
static const long random_touches = 2048;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void write_text(const char *path, const std::string &text) {
    std::ofstream out(path);
    out << text;
    out.close();
    if (!out) die(path);
}

static std::string read_word(const char *path) {
    std::ifstream in(path);
    std::string word;
    in >> word;
    return word;
}

struct counters {
    long minflt = 0, majflt = 0, sleeps = 0;
    unsigned long long read_ios = 0, read_sectors = 0;
};

// No heap allocation here: a fresh heap page would add a minor fault to the window being measured.
static counters sample() {
    counters c;
    char text[256] = {0};
    int fd = open("/sys/block/vda/stat", O_RDONLY);
    if (fd < 0 || read(fd, text, sizeof text - 1) <= 0) die("vda stat");
    close(fd);
    unsigned long long merges = 0;
    sscanf(text, "%llu %llu %llu", &c.read_ios, &merges, &c.read_sectors);
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    c.minflt = ru.ru_minflt;
    c.majflt = ru.ru_majflt;
    c.sleeps = ru.ru_nvcsw;
    return c;
}

static long cached_pages(const char *addr, long size) {
    std::vector<unsigned char> vec(size / page);
    if (mincore((void *)addr, size, vec.data()) != 0) die("mincore");
    long n = 0;
    for (unsigned char v : vec) n += v & 1;
    return n;
}

struct mapped_file {
    int fd;
    char *map;
    long size;
};

// Cold cache, then open and map: read_ahead_kb is copied into the file's ra_pages at open().
static mapped_file open_cold(int ra_kb, int advice) {
    write_text(ra_path, std::to_string(ra_kb));
    sync();
    write_text("/proc/sys/vm/drop_caches", "3");
    mapped_file f;
    f.fd = open(file_name, O_RDONLY);
    if (f.fd < 0) die("open");
    struct stat st;
    fstat(f.fd, &st);
    f.size = st.st_size;
    f.map = (char *)mmap(nullptr, f.size, PROT_READ, MAP_SHARED, f.fd, 0);
    if (f.map == MAP_FAILED) die("mmap");
    if (advice != MADV_NORMAL && madvise(f.map, f.size, advice) != 0) die("madvise");
    return f;
}

static std::vector<long> page_order(long pages, bool random) {
    std::vector<long> order(pages);
    std::iota(order.begin(), order.end(), 0);
    if (!random) return order;
    std::mt19937 rng(20261202);
    std::shuffle(order.begin(), order.end(), rng);
    order.resize(random_touches);
    return order;
}

static void run_row(int row, bool random, int advice, const char *advice_name, int ra_kb) {
    mapped_file f = open_cold(ra_kb, advice);
    std::vector<long> order = page_order(f.size / page, random);
    volatile unsigned long sum = 0;
    counters c0 = sample();
    for (long p : order) sum += (unsigned char)f.map[p * page];
    counters c1 = sample();
    unsigned long long ios = c1.read_ios - c0.read_ios;
    unsigned long long kib = (c1.read_sectors - c0.read_sectors) / 2;
    printf("%3d %-10s %-10s %5d %6zu %6ld %6ld %6ld %6llu %7llu %6.1f %6ld\n", row,
           random ? "random" : "sequential", advice_name, ra_kb, order.size(),
           c1.majflt - c0.majflt, c1.minflt - c0.minflt, c1.sleeps - c0.sleeps, ios, kib,
           ios ? (double)kib / ios : 0.0, cached_pages(f.map, f.size));
    munmap(f.map, f.size);
    close(f.fd);
}

// Random touches, no madvise, read_ahead_kb 128: device KiB per major fault, per 100 major faults.
static void miss_table(long fab) {
    write_text(fab_path, std::to_string(fab));
    mapped_file f = open_cold(128, MADV_NORMAL);
    std::vector<long> order = page_order(f.size / page, true);
    printf("fault_around_bytes %ld, random, no madvise, read_ahead_kb 128\n", fab);
    printf("  majors     touches   KiB_read KiB/major\n");
    long majors = 0, first_touch = 1, bucket_kib = 0;
    volatile unsigned long sum = 0;
    for (long i = 0; i < (long)order.size(); i++) {
        counters c0 = sample();
        sum += (unsigned char)f.map[order[i] * page];
        counters c1 = sample();
        long major = c1.majflt - c0.majflt;
        majors += major;
        bucket_kib += (long)(c1.read_sectors - c0.read_sectors) / 2;
        bool last = i + 1 == (long)order.size();
        if ((major && majors % 100 == 0) || last) {
            long in_bucket = majors % 100 ? majors % 100 : 100;
            printf("  %4ld-%-4ld %4ld-%-4ld %8ld %9.1f\n", majors - in_bucket + 1, majors,
                   first_touch, i + 1, bucket_kib, (double)bucket_kib / in_bucket);
            first_touch = i + 2;
            bucket_kib = 0;
        }
    }
    printf("  cached pages after: %ld\n", cached_pages(f.map, f.size));
    munmap(f.map, f.size);
    close(f.fd);
}

int main() {
    struct statfs fs;
    struct stat st;
    if (statfs(file_name, &fs) != 0 || stat(file_name, &st) != 0) die("stat");
    std::string ra_saved = read_word(ra_path);
    printf("file %s, %ld MiB, fs magic 0x%lx (ext4 = 0xef53), MAP_SHARED|PROT_READ, cold cache per row\n",
           file_name, (long)(st.st_size >> 20), (unsigned long)fs.f_type);
    printf("fault_around_bytes %s, max_sectors_kb %s, random = %ld distinct pages, seed 20261202\n",
           read_word(fab_path).c_str(), read_word("/sys/block/vda/queue/max_sectors_kb").c_str(),
           random_touches);
    printf("row pattern    madvise    ra_kb touches majflt minflt sleeps rd_ios  rd_KiB KiB/io cached\n");
    run_row(1, false, MADV_NORMAL, "none", 128);
    run_row(2, false, MADV_SEQUENTIAL, "SEQUENTIAL", 128);
    run_row(3, false, MADV_RANDOM, "RANDOM", 128);
    run_row(4, true, MADV_NORMAL, "none", 128);
    run_row(5, true, MADV_RANDOM, "RANDOM", 128);
    run_row(6, false, MADV_NORMAL, "none", 512);
    run_row(7, false, MADV_NORMAL, "none", 0);
    miss_table(65536);
    miss_table(4096);
    write_text(fab_path, "65536");
    write_text(ra_path, ra_saved);
    printf("restored: fault_around_bytes %s, read_ahead_kb %s\n", read_word(fab_path).c_str(),
           read_word(ra_path).c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=scan.log bs=1M count=64 status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra readahead_fault.cpp -o readahead_fault && sudo ./readahead_fault
# -> file scan.log, 64 MiB, fs magic 0xef53 (ext4 = 0xef53), MAP_SHARED|PROT_READ, cold cache per row
# -> fault_around_bytes 65536, max_sectors_kb 1280, random = 2048 distinct pages, seed 20261202
# -> row pattern    madvise    ra_kb touches majflt minflt sleeps rd_ios  rd_KiB KiB/io cached
# ->   1 sequential none         128  16384      1   1024    332    514   65544  127.5  16384
# ->   2 sequential SEQUENTIAL   128  16384      1   1023    364    512   65536  128.0  16384
# ->   3 sequential RANDOM       128  16384  16384      0  16384  16386   65544    4.0  16384
# ->   4 random     none         128   2048    614    381    615    653   62448   95.6  15612
# ->   5 random     RANDOM       128   2048   2048      0   2048   2048    8192    4.0   2048
# ->   6 sequential none         512  16384      1   1023     80    128   65536  512.0  16384
# ->   7 sequential none           0  16384  16384      0  16384  16385   65540    4.0  16384
# -> fault_around_bytes 65536, random, no madvise, read_ahead_kb 128
# ->   majors     touches   KiB_read KiB/major
# ->      1-100     1-111     12468     124.7
# ->    101-200   112-256     11824     118.2
# ->    201-300   257-433     11244     112.4
# ->    301-400   434-690      9832      98.3
# ->    401-500   691-1063     8404      84.0
# ->    501-600  1064-1864     7568      75.7
# ->    601-614  1865-2048      740      52.9
# ->   cached pages after: 15612
# -> fault_around_bytes 4096, random, no madvise, read_ahead_kb 128
# ->   majors     touches   KiB_read KiB/major
# ->      1-100     1-111     12468     124.7
# ->    101-200   112-242      2404      24.0
# ->    201-300   243-368       528       5.3
# ->    301-400   369-490       528       5.3
# ->    401-500   491-626       484       4.8
# ->    501-600   627-754       400       4.0
# ->    601-700   755-890       448       4.5
# ->    701-800   891-1020      512       5.1
# ->    801-900  1021-1137      432       4.3
# ->    901-1000 1138-1279      644       6.4
# ->   1001-1100 1280-1405      420       4.2
# ->   1101-1200 1406-1526      400       4.0
# ->   1201-1300 1527-1649      528       5.3
# ->   1301-1400 1650-1766      400       4.0
# ->   1401-1500 1767-1898      620       6.2
# ->   1501-1600 1899-2035      452       4.5
# ->   1601-1609 2036-2048       36       4.0
# ->   cached pages after: 5443
# -> restored: fault_around_bytes 65536, read_ahead_kb 128
```

</details>

Đọc bảng đầu theo từng hàng:

- **Hàng 1 và 2**: đọc tuần tự tốn 512 lần đọc 128 KiB, có hay không có `MADV_SEQUENTIAL`. Với file này, gợi ý không đổi cỡ I/O.
- **Hàng 3**: `MADV_RANDOM` tắt đọc trước. Mỗi page là một major fault và một lần đọc 4 KiB: 16384 lần thay vì 512.
- **Hàng 4**: 2048 page ngẫu nhiên, không gợi ý. Đĩa đọc 62448 KiB, tức 15612 page, gần cả file 65536 KiB, để dùng 2048 page. Mỗi miss vẫn read-around 32 page. Chỉ 995 trong 2048 lần chạm gây fault (614 major, 381 minor): các lần chạm còn lại rơi vào page đã có PTE nhờ fault-around của fault trước. 653 lần đọc cho 614 major fault: phần dư có lẽ là đọc trước khi chạm page mang cờ, mà lab `mmap_miss` dưới đây đếm được 47 lần ở cùng mẫu truy cập. Lab không tách các lần đọc theo nguyên nhân.
- **Hàng 5**: cùng mẫu ngẫu nhiên với `MADV_RANDOM`. Đĩa đọc đúng 8192 KiB, tức 2048 page.
- **Hàng 6 và 7**: `read_ahead_kb` 512 cho 128 lần đọc 512 KiB. `read_ahead_kb` 0 cho một lần đọc 4 KiB mỗi page.

Người ta thường nghĩ `MMAP_LOTSAMISS` làm kernel thôi read-around sau nhiều miss liên tiếp. Hàng 4 cho thấy không phải vậy. Trong bảng với `fault_around_bytes` 65536, KiB mỗi major fault giảm từ 124.7 xuống 52.9, nhưng không bao giờ về 4. Nó giảm chỉ vì càng về sau, cửa sổ 32 page càng có nhiều page đã nằm trong cache. Trong bảng với `fault_around_bytes` 4096, nhóm major fault 101-200 còn đọc 24.0 KiB mỗi lần, và từ nhóm 201-300 trở đi mỗi major fault chỉ đọc 4.0 tới 6.4 KiB.

Chương trình dưới đây đọc thẳng `mmap_miss` để giải thích hai bảng đó. Nó gắn ba fprobe vào kernel. fprobe là một event của tracefs, ghi lại đối số mỗi khi kernel vào một hàm đã chọn, và được tạo bằng cách ghi một dòng vào `dynamic_events`. Ba fprobe bắt các lần vào `filemap_fault()`, vào `do_sync_mmap_readahead()` (in `mmap_miss` trước khi miss cộng 1), và vào `page_cache_ra_unbounded()` (một đợt đọc trước). Rồi nó đếm mỗi nhóm 100 miss có bao nhiêu lần read-around, bao nhiêu lần chỉ đọc một page, và bao nhiêu lần đọc trước do chạm page mang cờ.

<details>
<summary>Code</summary>

```cpp
// Reads file->f_ra.mmap_miss with fprobes while 2048 random pages of a cold mapping are touched.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra mmap_miss.cpp -o mmap_miss && sudo ./mmap_miss
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <random>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const std::string tracing = "/sys/kernel/tracing/";
static const long page = 4096;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static bool try_write(const std::string &path, const std::string &text, bool append = false) {
    int fd = open(path.c_str(), O_WRONLY | (append ? O_APPEND : O_TRUNC));
    if (fd < 0) return false;
    std::string line = text + "\n";
    bool ok = write(fd, line.data(), line.size()) == (ssize_t)line.size();
    close(fd);
    return ok;
}

static void write_text(const std::string &path, const std::string &text, bool append = false) {
    if (!try_write(path, text, append)) die(path.c_str());
}

static std::string read_word(const std::string &path) {
    std::ifstream in(path);
    std::string word;
    in >> word;
    return word;
}

// Three probes, all limited to this file's inode:
//   mm_fault: entry of filemap_fault(), mm_sync: entry of do_sync_mmap_readahead() (a page cache
//   miss), mm_ra: entry of page_cache_ra_unbounded() (a readahead I/O being built).
static void setup_probes(unsigned long ino) {
    const std::string miss = " miss=vmf->vma->vm_file->f_ra.mmap_miss";
    const std::string vma_ino = " ino=vmf->vma->vm_file->f_inode->i_ino";
    write_text(tracing + "dynamic_events",
               "f:mmap_lab/mm_fault filemap_fault pgoff=vmf->pgoff" + miss + vma_ino, true);
    write_text(tracing + "dynamic_events",
               "f:mmap_lab/mm_sync do_sync_mmap_readahead pgoff=vmf->pgoff" + miss + vma_ino, true);
    write_text(tracing + "dynamic_events",
               "f:mmap_lab/mm_ra page_cache_ra_unbounded index=ractl->_index nr=nr_to_read"
               " ino=ractl->mapping->host->i_ino",
               true);
    for (const char *ev : {"mm_fault", "mm_sync", "mm_ra"})
        write_text(tracing + "events/mmap_lab/" + ev + "/filter", "ino == " + std::to_string(ino));
    write_text(tracing + "tracing_on", "1");
}

static void remove_probes() {
    for (const char *ev : {"mm_fault", "mm_sync", "mm_ra"})
        try_write(tracing + "dynamic_events", std::string("-:mmap_lab/") + ev, true);
}

struct event {
    std::string name;
    long miss = -1;
};

static std::vector<event> read_trace() {
    std::ifstream in(tracing + "trace");
    std::vector<event> events;
    std::string line;
    while (std::getline(in, line)) {
        size_t at = line.find(" mm_");
        if (line.empty() || line[0] == '#' || at == std::string::npos) continue;
        event e;
        e.name = line.substr(at + 1, line.find(':', at) - at - 1);
        size_t m = line.find(" miss=");
        if (m != std::string::npos) e.miss = std::stol(line.substr(m + 6));
        events.push_back(e);
    }
    return events;
}

static void run(long fab) {
    write_text("/sys/kernel/debug/fault_around_bytes", std::to_string(fab));
    sync();
    write_text("/proc/sys/vm/drop_caches", "3");
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    struct stat st;
    fstat(fd, &st);
    char *map = (char *)mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    std::vector<long> order(st.st_size / page);
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 rng(20261202);
    std::shuffle(order.begin(), order.end(), rng);
    order.resize(2048);

    write_text(tracing + "trace", "");
    write_text(tracing + "events/mmap_lab/enable", "1");
    volatile unsigned long sum = 0;
    for (long p : order) sum += (unsigned char)map[p * page];
    write_text(tracing + "events/mmap_lab/enable", "0");
    munmap(map, st.st_size);
    close(fd);

    std::vector<event> events = read_trace();
    printf("fault_around_bytes %ld, read_ahead_kb %s, 2048 random pages\n", fab,
           read_word("/sys/block/vda/queue/read_ahead_kb").c_str());
    printf("  misses     mmap_miss at miss  read-around  one page  async ra (marker hit)\n");
    long total = std::count_if(events.begin(), events.end(),
                               [](const event &e) { return e.name == "mm_sync"; });
    long misses = 0, lo = 0, hi = 0, around = 0, single = 0, async = 0;
    for (size_t i = 0; i < events.size(); i++) {
        const event &e = events[i];
        bool next_ra = i + 1 < events.size() && events[i + 1].name == "mm_ra";
        if (e.name == "mm_fault" && next_ra) async++;
        if (e.name != "mm_sync") continue;
        if (misses % 100 == 0) lo = hi = e.miss;
        lo = std::min(lo, e.miss);
        hi = std::max(hi, e.miss);
        misses++;
        (next_ra ? around : single)++;
        if (misses % 100 == 0 || misses == total) {
            long first = (misses - 1) / 100 * 100 + 1;
            printf("  %4ld-%-4ld  %6ld-%-6ld   %11ld %9ld %22ld\n", first, misses, lo, hi, around,
                   single, async);
            around = single = async = 0;
        }
    }
}

int main() {
    struct stat st;
    if (stat(file_name, &st) != 0) die("stat");
    printf("file %s, %ld MiB, MAP_SHARED|PROT_READ, cold cache, no madvise\n", file_name,
           (long)(st.st_size >> 20));
    printf("mmap_miss is read at the entry of do_sync_mmap_readahead(), before the miss adds 1\n");
    remove_probes();
    setup_probes(st.st_ino);
    run(65536);
    run(4096);
    remove_probes();
    write_text("/sys/kernel/debug/fault_around_bytes", "65536");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=scan.log bs=1M count=64 status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra mmap_miss.cpp -o mmap_miss && sudo ./mmap_miss
# -> file scan.log, 64 MiB, MAP_SHARED|PROT_READ, cold cache, no madvise
# -> mmap_miss is read at the entry of do_sync_mmap_readahead(), before the miss adds 1
# -> fault_around_bytes 65536, read_ahead_kb 128, 2048 random pages
# ->   misses     mmap_miss at miss  read-around  one page  async ra (marker hit)
# ->      1-100        0-0                100         0                      0
# ->    101-200        0-0                100         0                      2
# ->    201-300        0-0                100         0                      5
# ->    301-400        0-0                100         0                      4
# ->    401-500        0-0                100         0                      8
# ->    501-600        0-0                100         0                     24
# ->    601-614        0-0                 14         0                      4
# -> fault_around_bytes 4096, read_ahead_kb 128, 2048 random pages
# ->   misses     mmap_miss at miss  read-around  one page  async ra (marker hit)
# ->      1-100        0-88               100         0                      0
# ->    101-200       88-155               16        84                      2
# ->    201-300      156-228                0       100                      1
# ->    301-400      229-305                0       100                      1
# ->    401-500      305-368                0       100                      1
# ->    501-600      369-440                0       100                      0
# ->    601-700      440-505                0       100                      1
# ->    701-800      504-572                0       100                      1
# ->    801-900      573-654                0       100                      1
# ->    901-1000     655-710                0       100                      2
# ->   1001-1100     709-783                0       100                      1
# ->   1101-1200     784-864                0       100                      0
# ->   1201-1300     863-938                0       100                      1
# ->   1301-1400     938-1000               0       100                      0
# ->   1401-1500     995-1000               0       100                      3
# ->   1501-1600     996-1000               0       100                      1
# ->   1601-1609     999-1000               0         9                      0
```

</details>

Với fault-around, `mmap_miss` bằng 0 ở cả 614 lần miss, và cả 614 lần đều read-around. Lý do nằm ở `filemap_map_pages()`: nó đếm số page vừa map và trừ số đó khỏi `mmap_miss` ([filemap.c dòng 3573-3577](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3573-L3577)). Sau một miss, lần thử lại của fault chạy fault-around, map ít nhất page vừa đọc xong, và đưa bộ đếm về 0. Trong lab, ngưỡng 100 không lần nào bị chạm tới. Khi tắt fault-around, `mmap_miss` tăng 1 mỗi miss và giảm 1 mỗi hit. Trong nhóm miss 101-200, 16 lần đầu còn read-around. Lần miss kế tiếp đẩy bộ đếm lên 101, và từ đó mỗi miss chỉ đọc một page. Bộ đếm dừng ở 1000. Đọc trước do chạm page mang cờ không xét `mmap_miss`, nên vẫn xảy ra sau ngưỡng.

Quy tắc 1 kiểm được bằng một lần đọc. Chương trình dưới đây map `scan.log` 64 MiB với `MAP_SHARED | PROT_READ`, xóa page cache trước mỗi hàng, rồi đọc một byte của page 1000. Mỗi hàng đổi một đầu vào: `madvise()` hay `read_ahead_kb`. Nó in số fault, số lần đọc của `vda`, số page của file trong cache, các PTE có mặt, và `FilePmdMapped` của smaps. Nó cũng đọc tracefs để in các folio được thêm vào cache cùng order của chúng, page mang cờ `PG_readahead`, và cỡ từng request gửi xuống `vda`.

<details>
<summary>Code</summary>

```cpp
// Readahead behind one page-cache miss in a file mapping: MADV_HUGEPAGE, MADV_RANDOM, read_ahead_kb.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra hugepage_readahead.cpp -o hugepage_readahead && sudo ./hugepage_readahead
#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/mman.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const char *ra_path = "/sys/block/vda/queue/read_ahead_kb";
static const char *tracing = "/sys/kernel/tracing";
static const long page = 4096;
static const long touch_page = 1000;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void write_text(const std::string &path, const std::string &text) {
    std::ofstream out(path);
    out << text;
    out.close();
    if (!out) die(path.c_str());
}

static std::string read_line(const std::string &path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

static std::string read_all(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct counters {
    long minflt = 0, majflt = 0;
    unsigned long long read_ios = 0, read_sectors = 0;
};

// No heap allocation here: a fresh heap page would add a minor fault to the window being measured.
static counters sample() {
    counters c;
    char text[256] = {0};
    int fd = open("/sys/block/vda/stat", O_RDONLY);
    if (fd < 0 || read(fd, text, sizeof text - 1) <= 0) die("vda stat");
    close(fd);
    unsigned long long merges = 0;
    sscanf(text, "%llu %llu %llu", &c.read_ios, &merges, &c.read_sectors);
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    c.minflt = ru.ru_minflt;
    c.majflt = ru.ru_majflt;
    return c;
}

// The fault returns once page 1000 is read; the rest of the window may still be in flight.
static void wait_disk_idle() {
    for (;;) {
        char text[64] = {0};
        int fd = open("/sys/block/vda/inflight", O_RDONLY);
        if (fd < 0 || read(fd, text, sizeof text - 1) <= 0) die("vda inflight");
        close(fd);
        unsigned long reads = 1, writes = 1;
        sscanf(text, "%lu %lu", &reads, &writes);
        if (reads == 0) return;
        usleep(1000);
    }
}

struct extent {
    unsigned long long first_sector, sectors, first_page;
};

// File extents as disk sectors of vda (partition start added), from FS_IOC_FIEMAP.
static std::vector<extent> file_extents(int fd, dev_t dev) {
    std::string start = read_line("/sys/dev/block/" + std::to_string(major(dev)) + ":" +
                                  std::to_string(minor(dev)) + "/start");
    unsigned long long part_start = std::stoull(start);
    const int max_extents = 256;
    std::vector<char> buf(sizeof(fiemap) + max_extents * sizeof(fiemap_extent));
    fiemap *fm = (fiemap *)buf.data();
    fm->fm_start = 0;
    fm->fm_length = ~0ULL;
    fm->fm_flags = FIEMAP_FLAG_SYNC;
    fm->fm_extent_count = max_extents;
    if (ioctl(fd, FS_IOC_FIEMAP, fm) != 0) die("fiemap");
    std::vector<extent> out;
    for (unsigned i = 0; i < fm->fm_mapped_extents; i++) {
        const fiemap_extent &e = fm->fm_extents[i];
        out.push_back({part_start + e.fe_physical / 512, e.fe_length / 512, e.fe_logical / page});
    }
    return out;
}

static long sector_to_page(const std::vector<extent> &ext, unsigned long long sector,
                           unsigned long long count) {
    for (const extent &e : ext)
        if (e.first_sector <= sector && sector + count <= e.first_sector + e.sectors)
            return (long)(e.first_page + (sector - e.first_sector) / 8);
    return -1;
}

static void trace_start(unsigned long ino) {
    std::string t = tracing;
    write_text(t + "/tracing_on", "0");
    write_text(t + "/trace", "");
    write_text(t + "/events/filemap/mm_filemap_add_to_page_cache/filter",
               "i_ino == " + std::to_string(ino));
    write_text(t + "/events/filemap/mm_filemap_add_to_page_cache/enable", "1");
    write_text(t + "/events/block/block_bio_queue/enable", "1");
    write_text(t + "/events/block/block_rq_issue/enable", "1");
    write_text(t + "/events/block/block_split/enable", "1");
    write_text(t + "/tracing_on", "1");
}

static std::string trace_stop() {
    std::string t = tracing;
    write_text(t + "/tracing_on", "0");
    write_text(t + "/events/filemap/mm_filemap_add_to_page_cache/enable", "0");
    write_text(t + "/events/block/block_bio_queue/enable", "0");
    write_text(t + "/events/block/block_rq_issue/enable", "0");
    write_text(t + "/events/block/block_split/enable", "0");
    return read_all(t + "/trace");
}

struct trace_view {
    std::map<unsigned, long> folios_by_order;
    long first_index = -1, last_index = -1;
    std::vector<unsigned long> pfns;
    std::vector<long> pfn_index;
    std::string bios, splits, requests;
    long lost = 0;
};

// Folios added to scan.log's page cache, and read bios/requests that fall inside scan.log.
static trace_view parse_trace(const std::string &text, const std::vector<extent> &ext) {
    trace_view v;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("LOST") != std::string::npos) v.lost++;
        size_t p;
        if ((p = line.find("mm_filemap_add_to_page_cache:")) != std::string::npos) {
            unsigned long pfn = 0, ofs = 0;
            unsigned order = 0;
            const char *s = strstr(line.c_str() + p, "pfn=");
            if (!s || sscanf(s, "pfn=0x%lx ofs=%lu order=%u", &pfn, &ofs, &order) != 3) continue;
            long index = (long)(ofs / page);
            v.folios_by_order[order]++;
            if (v.first_index < 0 || index < v.first_index) v.first_index = index;
            long last = index + (1L << order) - 1;
            if (last > v.last_index) v.last_index = last;
            v.pfns.push_back(pfn);
            v.pfn_index.push_back(index);
            continue;
        }
        unsigned maj = 0, mnr = 0, bytes = 0, count = 0;
        unsigned long long sector = 0, rest = 0;
        char rwbs[16] = {0};
        if ((p = line.find("block_split:")) != std::string::npos) {
            if (sscanf(line.c_str() + p + 12, " %u,%u %15s %llu / %llu", &maj, &mnr, rwbs, &sector, &rest) != 5 ||
                !strchr(rwbs, 'R'))
                continue;
            long at = sector_to_page(ext, rest, 8);
            if (at >= 0) v.splits += (v.splits.empty() ? "" : " ") + std::to_string(at);
            continue;
        }
        bool bio = (p = line.find("block_bio_queue:")) != std::string::npos;
        bool rq = !bio && (p = line.find("block_rq_issue:")) != std::string::npos;
        if (!bio && !rq) continue;
        const char *s = strchr(line.c_str() + p, ':') + 1;
        if (bio) {
            if (sscanf(s, " %u,%u %15s %llu + %u", &maj, &mnr, rwbs, &sector, &count) != 5) continue;
        } else {
            char cmd[64] = {0};
            if (sscanf(s, " %u,%u %15s %u (%63[^)]) %llu + %u", &maj, &mnr, rwbs, &bytes, cmd, &sector,
                       &count) != 7 &&
                sscanf(s, " %u,%u %15s %u () %llu + %u", &maj, &mnr, rwbs, &bytes, &sector, &count) != 6)
                continue;
        }
        if (!strchr(rwbs, 'R')) continue;
        long first = sector_to_page(ext, sector, count);
        if (first < 0) continue;
        std::string &list = bio ? v.bios : v.requests;
        list += (list.empty() ? "" : " ") + std::to_string(first) + "+" + std::to_string(count / 8);
    }
    return v;
}

// PG_readahead shares its bit with PG_reclaim; /proc/kpageflags reports it as KPF_RECLAIM (bit 9).
static std::string readahead_marks(const trace_view &v) {
    int fd = open("/proc/kpageflags", O_RDONLY);
    if (fd < 0) die("kpageflags");
    std::string out;
    for (size_t i = 0; i < v.pfns.size(); i++) {
        uint64_t flags = 0;
        if (pread(fd, &flags, sizeof flags, (off_t)(v.pfns[i] * sizeof flags)) != sizeof flags)
            die("kpageflags read");
        if (flags & (1ULL << 9)) out += (out.empty() ? "" : ",") + std::to_string(v.pfn_index[i]);
    }
    close(fd);
    return out.empty() ? "none" : out;
}

static long cachestat_pages(int fd) {
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return (long)cs.nr_cache;
}

struct page_span {
    long count = 0, first = -1, last = -1;
};

static page_span resident_span(const char *map, long pages) {
    std::vector<unsigned char> vec(pages);
    if (mincore((void *)map, pages * page, vec.data()) != 0) die("mincore");
    page_span s;
    for (long i = 0; i < pages; i++)
        if (vec[i] & 1) {
            if (s.first < 0) s.first = i;
            s.last = i;
            s.count++;
        }
    return s;
}

// PTEs present in the mapping: bit 63 of each /proc/self/pagemap entry.
static page_span pte_span(const char *map, long pages) {
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0) die("pagemap");
    std::vector<uint64_t> entries(pages);
    off_t off = (off_t)((uintptr_t)map / page * sizeof(uint64_t));
    if (pread(fd, entries.data(), pages * sizeof(uint64_t), off) != (ssize_t)(pages * sizeof(uint64_t)))
        die("pagemap read");
    close(fd);
    page_span s;
    for (long i = 0; i < pages; i++)
        if (entries[i] >> 63) {
            if (s.first < 0) s.first = i;
            s.last = i;
            s.count++;
        }
    return s;
}

// VmFlags of the mapping (hg = VM_HUGEPAGE, rr = VM_RAND_READ) and its FilePmdMapped.
static void smaps_entry(const char *map, std::string &flags, long &pmd_kb) {
    std::ifstream in("/proc/self/smaps");
    std::string line;
    char head[32];
    snprintf(head, sizeof head, "%lx-", (unsigned long)map);
    bool inside = false;
    flags = "-";
    pmd_kb = -1;
    while (std::getline(in, line)) {
        if (line.find('-') != std::string::npos && line.find(' ') > line.find('-') &&
            isxdigit((unsigned char)line[0]) && line.find("kB") == std::string::npos)
            inside = line.rfind(head, 0) == 0;
        if (!inside) continue;
        if (line.rfind("FilePmdMapped:", 0) == 0) pmd_kb = atol(line.c_str() + 14);
        if (line.rfind("VmFlags:", 0) == 0) {
            std::string f;
            if (line.find(" hg") != std::string::npos) f += "hg";
            if (line.find(" rr") != std::string::npos) f += f.empty() ? "rr" : ",rr";
            flags = f.empty() ? "-" : f;
        }
    }
}

struct row_spec {
    const char *name;
    bool hugepage, random;
    int ra_kb;
};

static void run_row(int row, const row_spec &r, std::vector<std::string> &details) {
    write_text(ra_path, std::to_string(r.ra_kb));
    sync();
    write_text("/proc/sys/vm/drop_caches", "3");
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    struct stat st;
    fstat(fd, &st);
    long pages = st.st_size / page;
    std::vector<extent> ext = file_extents(fd, st.st_dev);
    char *map = (char *)mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    if (r.hugepage && madvise(map, st.st_size, MADV_HUGEPAGE) != 0) die("madvise hugepage");
    if (r.random && madvise(map, st.st_size, MADV_RANDOM) != 0) die("madvise random");
    std::string vmflags;
    long pmd_kb;
    smaps_entry(map, vmflags, pmd_kb);

    trace_start(st.st_ino);
    volatile unsigned char sink = 0;
    counters c0 = sample();
    sink = sink + (unsigned char)map[touch_page * page];
    wait_disk_idle();
    counters c1 = sample();
    trace_view tv = parse_trace(trace_stop(), ext);

    long cached = cachestat_pages(fd);
    page_span res = resident_span(map, pages);
    page_span pte = pte_span(map, pages);
    smaps_entry(map, vmflags, pmd_kb);
    printf("%3d %-17s %5d %-5s %3ld %3ld %4llu %6llu %6ld %5ld %5ld %6ld %5ld %5ld %4ld %4ld\n", row, r.name,
           r.ra_kb, vmflags.c_str(), c1.majflt - c0.majflt, c1.minflt - c0.minflt,
           c1.read_ios - c0.read_ios, (c1.read_sectors - c0.read_sectors) / 2, cached, res.first,
           res.last, res.count, pte.first, pte.last, pte.count, pmd_kb);

    std::string orders;
    for (auto &o : tv.folios_by_order)
        orders += (orders.empty() ? "" : ",") + std::to_string(o.first) + ":" + std::to_string(o.second);
    char line[1024];
    snprintf(line, sizeof line, "%3d folios %s at %ld-%ld, PG_readahead at %s%s\n      bios %s; split at %s; requests %s",
             row, orders.empty() ? "-" : orders.c_str(), tv.first_index, tv.last_index, readahead_marks(tv).c_str(),
             tv.lost ? " (trace events lost)" : "", tv.bios.empty() ? "-" : tv.bios.c_str(),
             tv.splits.empty() ? "-" : tv.splits.c_str(), tv.requests.empty() ? "-" : tv.requests.c_str());
    details.push_back(line);
    munmap(map, st.st_size);
    close(fd);
}

int main() {
    struct statfs fs;
    struct stat st;
    if (statfs(file_name, &fs) != 0 || stat(file_name, &st) != 0) die("stat");
    struct utsname u;
    uname(&u);
    std::string ra_saved = read_line(ra_path);
    write_text(std::string(tracing) + "/buffer_size_kb", "8192");
    printf("kernel %s, file %s %ld MiB (%ld pages), fs magic 0x%lx (ext4 = 0xef53)\n", u.release, file_name,
           (long)(st.st_size >> 20), (long)(st.st_size / page), (unsigned long)fs.f_type);
    printf("MAP_SHARED|PROT_READ, cold cache per row, 1 byte read from page %ld (%ld & ~511 = %ld)\n", touch_page,
           touch_page, touch_page & ~511L);
    printf("THP enabled: %s\n", read_line("/sys/kernel/mm/transparent_hugepage/enabled").c_str());
    printf("fault_around_bytes %s, vda max_sectors_kb %s, max_segments %s, max_segment_size %s\n",
           read_line("/sys/kernel/debug/fault_around_bytes").c_str(),
           read_line("/sys/block/vda/queue/max_sectors_kb").c_str(),
           read_line("/sys/block/vda/queue/max_segments").c_str(),
           read_line("/sys/block/vda/queue/max_segment_size").c_str());
    printf("flags = VmFlags hg (VM_HUGEPAGE), rr (VM_RAND_READ); maj/min = faults of the read; ios/KiB = vda\n");
    printf("reads; cached = cachestat() pages; res = mincore() first/last/count; pte = pagemap present\n");
    printf("first/last/count; pmdK = FilePmdMapped kB\n");
    const row_spec rows[] = {
        {"none", false, false, 128},
        {"HUGEPAGE", true, false, 128},
        {"HUGEPAGE+RANDOM", true, true, 128},
        {"RANDOM", false, true, 128},
        {"HUGEPAGE", true, false, 0},
    };
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    std::string extents;
    for (const extent &e : file_extents(fd, st.st_dev))
        extents += " " + std::to_string(e.first_page) + "-" + std::to_string(e.first_page + e.sectors / 8 - 1);
    close(fd);
    printf("scan.log extents (file pages):%s\n", extents.c_str());
    printf("row madvise           ra_kb flags maj min ios    KiB cached res_1 res_n  res_c pte_1 pte_n pte_c pmdK\n");
    std::vector<std::string> details;
    for (int i = 0; i < 5; i++) run_row(i + 1, rows[i], details);
    printf("trace per row (scan.log sectors only, as first file page+pages, in trace order): folios added\n");
    printf("(mm_filemap_add_to_page_cache, order:count), pages with PG_readahead after the fault (kpageflags\n");
    printf("bit 9), bios (block_bio_queue), splits (block_split, first page of the rest), requests (block_rq_issue)\n");
    for (const std::string &d : details) printf("%s\n", d.c_str());
    write_text(ra_path, ra_saved);
    printf("restored: read_ahead_kb %s\n", read_line(ra_path).c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=scan.log bs=1M count=64 status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra hugepage_readahead.cpp -o hugepage_readahead && sudo ./hugepage_readahead
# -> kernel 6.8.0-147-generic, file scan.log 64 MiB (16384 pages), fs magic 0xef53 (ext4 = 0xef53)
# -> MAP_SHARED|PROT_READ, cold cache per row, 1 byte read from page 1000 (1000 & ~511 = 512)
# -> THP enabled: always [madvise] never
# -> fault_around_bytes 65536, vda max_sectors_kb 1280, max_segments 254, max_segment_size 4294967295
# -> flags = VmFlags hg (VM_HUGEPAGE), rr (VM_RAND_READ); maj/min = faults of the read; ios/KiB = vda
# -> reads; cached = cachestat() pages; res = mincore() first/last/count; pte = pagemap present
# -> first/last/count; pmdK = FilePmdMapped kB
# -> scan.log extents (file pages): 0-4095 4096-6143 6144-8191 8192-16383
# -> row madvise           ra_kb flags maj min ios    KiB cached res_1 res_n  res_c pte_1 pte_n pte_c pmdK
# ->   1 none                128 -       1   0    1    128     32   984  1015     32   992  1007   16    0
# ->   2 HUGEPAGE            128 hg      1   0    6   4096   1024   512  1535   1024   992  1007   16    0
# ->   3 HUGEPAGE+RANDOM     128 hg,rr   1   0    2   2048    512   512  1023    512   992  1007   16    0
# ->   4 RANDOM              128 rr      1   0    1      4      1  1000  1000      1  1000  1000    1    0
# ->   5 HUGEPAGE              0 hg      1   0    4   4096   1024   512  1535   1024   992  1007   16    0
# -> trace per row (scan.log sectors only, as first file page+pages, in trace order): folios added
# -> (mm_filemap_add_to_page_cache, order:count), pages with PG_readahead after the fault (kpageflags
# -> bit 9), bios (block_bio_queue), splits (block_split, first page of the rest), requests (block_rq_issue)
# ->   1 folios 0:32 at 984-1015, PG_readahead at 1008
# ->       bios 984+32; split at -; requests 984+32
# ->   2 folios 0:1024 at 512-1535, PG_readahead at 1024
# ->       bios 512+257 769+257 1026+289 1315+221; split at 767 1024 1313; requests 512+255 769+255 767+2 1026+287 1024+2 1313+223
# ->   3 folios 0:512 at 512-1023, PG_readahead at 512
# ->       bios 512+512; split at 832; requests 512+320 832+192
# ->   4 folios 0:1 at 1000-1000, PG_readahead at none
# ->       bios 1000+1; split at -; requests 1000+1
# ->   5 folios 0:1024 at 512-1535, PG_readahead at 1024
# ->       bios 512+1024; split at 832 1152 1472; requests 512+320 832+320 1152+320 1472+64
# -> restored: read_ahead_kb 128
```

</details>

Đọc bảng theo từng hàng:

- **Hàng 1, không gợi ý**: read-around 32 page quanh page 1000, tức page 984-1015, cờ ở page 1008, một request 128 KiB.
- **Hàng 2, `MADV_HUGEPAGE`**: `VmFlags` có `hg`. Cửa sổ bắt đầu ở page 1000 căn xuống bội của 512, tức page 512, và dài 1024 page: đọc 4096 KiB cho một byte. Cờ nằm ở page 512 + 1024 - 512 = 1024.
- **Hàng 3, thêm `MADV_RANDOM`**: vẫn đọc trước 512 page, page 512-1023, vì nhánh `VM_HUGEPAGE` đứng trước phép kiểm `VM_RAND_READ`. Cờ nằm ở page đầu cửa sổ.
- **Hàng 4, chỉ `MADV_RANDOM`**: chỉ page 1000, một request 4 KiB.
- **Hàng 5, `MADV_HUGEPAGE` với `read_ahead_kb` 0**: giống hàng 2. Nhánh `VM_HUGEPAGE` không đọc `ra_pages`.

Cửa sổ lớn nhưng folio vẫn nhỏ. Cả 1024 folio của hàng 2 đều có order 0, và `FilePmdMapped` là 0 ở mọi hàng, tức không page nào được map bằng PMD. `page_cache_ra_order()` chỉ cấp folio lớn khi filesystem đã bật folio lớn cho file. ext4 của 6.8 chưa bật, nên hàm nhảy tới nhãn `fallback` ([readahead.c dòng 496-497](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L496-L497)) và gọi `do_page_cache_ra()` với cùng cửa sổ ([dòng 543-544](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L543-L544)). Kernel Ubuntu của VM thêm điều kiện `HPAGE_PMD_ORDER <= MAX_PAGECACHE_ORDER` vào nhánh `VM_HUGEPAGE` ([filemap.c dòng 3145](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/filemap.c?h=Ubuntu-6.8.0-147.147#n3145)). Trên x86-64 điều kiện đó đúng, như hàng 2, 3 và 5 cho thấy. Chỉ có 16 PTE, ở page 992-1007, dù cache có tới 1024 page: fault-around chỉ map cửa sổ 16 page quanh page bị fault.

Cỡ request gửi xuống `vda` đổi giữa ba lần chạy, còn tổng số KiB đọc thì không. Bio là một yêu cầu I/O mà filesystem gửi xuống block layer. Mỗi bio của ext4 chứa tối đa 256 vùng nhớ liên tục. Block layer cắt bio ở 254 segment hay ở 1280 KiB (`max_sectors_kb`), tùy giới hạn nào tới trước. Một segment là một vùng nhớ liên tục, và page cache lấy page ở chỗ trống bất kỳ trong RAM, nên số page vừa trong 254 segment đổi theo từng lần chạy.

> Với cấu hình mặc định, truy cập ngẫu nhiên qua mmap vào file chưa có trong cache đọc tới 128 KiB cho mỗi miss. `madvise(MADV_RANDOM)` đưa con số đó về 4 KiB như hàng 5 của bảng đầu mục này, tiết kiệm I/O và page cache. Nó không chắc tiết kiệm thời gian: trên thiết bị có độ trễ lớn, read-around lại nhanh hơn (mục 10.3). Ngược lại, `MADV_HUGEPAGE` trên mapping file làm một miss đọc tới 4 MiB, kể cả khi có `MADV_RANDOM` hay `read_ahead_kb` 0.

### 3.5. Nhiều process cùng map một file

Nhiều process map cùng một file thì page cache chỉ có một bản, và mỗi process chỉ thêm PTE của mình. `mapcount` của một page là số PTE đang trỏ vào nó. smaps chia mỗi page cho `mapcount` để ra `Pss` của từng process ([paging.md mục 6](../paging/paging.md#6-rss-pss-và-uss) giải thích `Rss`, `Pss` và USS). Chương trình dưới đây tạo `resources.pak` 16 MiB, đọc nó vào cache, rồi cho bốn process con map `MAP_SHARED | PROT_READ` và đọc mọi page. Process con thứ năm map mà không chạm page nào. Process cha in các trường smaps của mapping ở mỗi process con, số page `mincore()` báo có trong RAM, và dòng `Cached` của `/proc/meminfo` trước, trong và sau khi các process con chạy.

<details>
<summary>Code</summary>

```cpp
// Five processes map one file: one copy in the page cache, Rss/Pss/Shared_Clean per mapper.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra shared_file.cpp -o shared_file && ./shared_file
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

static const char *file_name = "resources.pak";
static const long page = 4096;

static void die(const char *what) {
    perror(what);
    exit(1);
}

struct ready_msg {
    pid_t pid;
    bool touched;
    unsigned long addr;
    long resident;
};

static long resident_pages(const char *addr, long size) {
    std::vector<unsigned char> vec(size / page);
    if (mincore((void *)addr, size, vec.data()) != 0) die("mincore");
    long n = 0;
    for (unsigned char v : vec) n += v & 1;
    return n;
}

static long file_cached_pages() {
    int fd = open(file_name, O_RDONLY);
    struct stat st;
    fstat(fd, &st);
    char *map = (char *)mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap probe");
    long n = resident_pages(map, st.st_size);
    munmap(map, st.st_size);
    close(fd);
    return n;
}

static long meminfo_cached_kb() {
    std::ifstream in("/proc/meminfo");
    std::string key;
    long value;
    std::string unit;
    while (in >> key >> value >> unit)
        if (key == "Cached:") return value;
    return -1;
}

// The smaps fields of the mapping that starts at addr in process pid.
static std::map<std::string, long> smaps_of(pid_t pid, unsigned long addr) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/smaps");
    std::map<std::string, long> fields;
    std::string line;
    char start[32];
    snprintf(start, sizeof start, "%lx-", addr);
    bool inside = false;
    while (std::getline(in, line)) {
        bool header = isxdigit((unsigned char)line[0]) && line.find('-') < line.find(' ');
        if (header) {
            if (inside) break;
            inside = line.rfind(start, 0) == 0;
            continue;
        }
        if (!inside) continue;
        std::istringstream fs(line);
        std::string key;
        long value = 0;
        fs >> key >> value;
        fields[key.substr(0, key.size() - 1)] = value;
    }
    return fields;
}

static void print_smaps(const char *who, const ready_msg &m) {
    std::map<std::string, long> f = smaps_of(m.pid, m.addr);
    printf("  %-12s %7ld %7ld %13ld %14ld %9ld\n", who, f["Rss"], f["Pss"], f["Shared_Clean"],
           f["Private_Clean"], m.resident);
}

// Child: map the file, read every page (or none), report, then wait until go_fd closes.
static void mapper(bool touch, int ready_fd, int go_fd) {
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    struct stat st;
    fstat(fd, &st);
    char *map = (char *)mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    volatile unsigned long sum = 0;
    if (touch)
        for (long off = 0; off < st.st_size; off += page) sum += (unsigned char)map[off];
    ready_msg m{getpid(), touch, (unsigned long)map, resident_pages(map, st.st_size)};
    if (write(ready_fd, &m, sizeof m) != sizeof m) die("write");
    char byte;
    while (read(go_fd, &byte, 1) > 0) {
    }
    _exit(0);
}

int main() {
    struct statfs fs;
    struct stat st;
    if (statfs(file_name, &fs) != 0 || stat(file_name, &st) != 0) die("stat");
    printf("file %s, %ld MiB = %ld pages, fs magic 0x%lx (ext4 = 0xef53), MAP_SHARED|PROT_READ\n",
           file_name, (long)(st.st_size >> 20), (long)(st.st_size / page), (unsigned long)fs.f_type);
    std::vector<char> buf(1 << 20);
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    while (read(fd, buf.data(), buf.size()) > 0) {
    }
    if (fsync(fd) != 0) die("fsync");  // write back pages left dirty by dd: smaps counts them as Dirty
    close(fd);
    long cached_before = meminfo_cached_kb();
    printf("before: file pages cached %ld, meminfo Cached %ld kB\n", file_cached_pages(),
           cached_before);

    int ready[2], go[2];
    if (pipe(ready) != 0 || pipe(go) != 0) die("pipe");
    auto spawn = [&](bool touch) {
        if (fork() == 0) {
            close(ready[0]);
            close(go[1]);
            mapper(touch, ready[1], go[0]);
        }
    };
    auto wait_ready = [&]() {
        ready_msg m;
        if (read(ready[0], &m, sizeof m) != sizeof m) die("read");
        return m;
    };

    const char *head = "  process         Rss kB  Pss kB  Shared_Clean  Private_Clean  mincore\n";
    spawn(true);
    ready_msg first = wait_ready();
    printf("reader 1 alone (smaps kB, mincore pages):\n%s", head);
    print_smaps("reader 1", first);

    std::vector<ready_msg> others;
    for (int i = 0; i < 3; i++) spawn(true);
    spawn(false);
    for (int i = 0; i < 4; i++) others.push_back(wait_ready());
    printf("4 readers + 1 idle mapper:\n%s", head);
    print_smaps("reader 1", first);
    int n = 2;
    for (const ready_msg &m : others)
        if (m.touched) print_smaps(("reader " + std::to_string(n++)).c_str(), m);
    for (const ready_msg &m : others)
        if (!m.touched) print_smaps("idle mapper", m);
    long cached_during = meminfo_cached_kb();
    printf("during: file pages cached %ld, meminfo Cached %ld kB (%+ld kB vs before)\n",
           file_cached_pages(), cached_during, cached_during - cached_before);

    close(go[1]);
    while (wait(nullptr) > 0) {
    }
    long cached_after = meminfo_cached_kb();
    printf("after all exit: file pages cached %ld, meminfo Cached %ld kB (%+ld kB vs before)\n",
           file_cached_pages(), cached_after, cached_after - cached_before);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/urandom of=resources.pak bs=1M count=16 status=none
g++ -std=c++17 -O2 -Wall -Wextra shared_file.cpp -o shared_file && ./shared_file
# -> file resources.pak, 16 MiB = 4096 pages, fs magic 0xef53 (ext4 = 0xef53), MAP_SHARED|PROT_READ
# -> before: file pages cached 4096, meminfo Cached 127956 kB
# -> reader 1 alone (smaps kB, mincore pages):
# ->   process         Rss kB  Pss kB  Shared_Clean  Private_Clean  mincore
# ->   reader 1       16384   16384             0          16384      4096
# -> 4 readers + 1 idle mapper:
# ->   process         Rss kB  Pss kB  Shared_Clean  Private_Clean  mincore
# ->   reader 1       16384    4096         16384              0      4096
# ->   reader 2       16384    4096         16384              0      4096
# ->   reader 3       16384    4096         16384              0      4096
# ->   reader 4       16384    4096         16384              0      4096
# ->   idle mapper        0       0             0              0      4096
# -> during: file pages cached 4096, meminfo Cached 127956 kB (+0 kB vs before)
# -> after all exit: file pages cached 4096, meminfo Cached 127956 kB (+0 kB vs before)
```

</details>

Các con số ứng với quy tắc của `smaps_account()` ([task_mmu.c dòng 443-496](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L443-L496)):

- **Một bản trong cache**: bốn process đọc đủ 16384 kB mà `Cached` không tăng (+0 kB).
- **Một process map**: page có `mapcount` 1, nên được tính là private. `Pss` bằng `Rss`, và page nằm ở `Private_Clean`.
- **Bốn process map**: `mapcount` là 4, mỗi process nhận 4096 / 4 byte của mỗi page vào `Pss`. `Pss` của mỗi process là 16384 / 4 = 4096 kB, và page nằm ở `Shared_Clean`.
- **Process không chạm page**: không có PTE, nên `Rss` 0 và không làm giảm `Pss` của bốn process kia. `mincore()` của nó vẫn báo đủ 4096 page, vì với mapping file, `mincore()` tra page cache ở chỗ không có PTE ([mincore.c dòng 48-89](https://github.com/torvalds/linux/blob/v6.8/mm/mincore.c#L48-L89)).
- **Sau khi mọi process thoát**: 4096 page vẫn nằm trong cache. `munmap()` và exit chỉ gỡ PTE, không bỏ page khỏi page cache.

`mincore()` có một giới hạn quyền: với mapping file, nó chỉ báo đúng khi process sở hữu file hay có quyền ghi file. Nếu không, nó báo mọi page đều có trong RAM ([mincore.c dòng 158-201](https://github.com/torvalds/linux/blob/v6.8/mm/mincore.c#L158-L201)).

## 4. `MAP_SHARED` và ghi về file

Ghi vào mapping `MAP_SHARED` là ghi vào page cache, không phải ghi vào đĩa. Dữ liệu tới đĩa sau, khi writeback ghi các page dirty của file. Để làm được việc đó, kernel phải biết page nào đã bị ghi, trong khi CPU ghi thẳng vào page mà không gọi kernel. Mục này nói kernel theo dõi việc ghi bằng cách nào, khi nào dữ liệu thật sự xuống đĩa, và điều gì xảy ra khi việc ghi không thể hoàn tất.

### 4.1. Theo dõi page dirty

Kernel bắt lần ghi đầu tiên vào mỗi page sạch bằng một page fault. Cách làm này gọi là writenotify. PTE của mapping file trên ext4 được tạo ở trạng thái chỉ đọc, kể cả khi VMA có `PROT_WRITE`. Lần ghi đầu vào page gây fault bảo vệ ghi (write-protect fault). Kernel xử lý fault này: báo filesystem, đánh dấu folio dirty, rồi mới cho PTE quyền ghi. Từ đó CPU ghi tiếp không qua kernel, cho tới khi writeback làm sạch page và tước quyền ghi lần nữa.

Quyết định nằm ở `vma_set_page_prot()`. Nó hỏi `vma_wants_writenotify()`. Nếu câu trả lời là có, nó tính `vm_page_prot` như thể VMA không có `VM_SHARED`, tức không có bit ghi ([mmap.c dòng 89-102](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L89-L102)). `vma_wants_writenotify()` trả có khi `vm_ops` có `.page_mkwrite`, như ext4, hoặc khi cần soft-dirty hay userfaultfd, hoặc khi page của file được ghi về một thiết bị ([dòng 1519-1548](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1519-L1548)). Điều kiện cuối là `mapping_can_writeback()`: backing device của file có cờ `BDI_CAP_WRITEBACK` ([backing-dev.h dòng 147-150](https://github.com/torvalds/linux/blob/v6.8/include/linux/backing-dev.h#L147-L150)). tmpfs không có `.page_mkwrite`, và backing device của nó không có cờ đó, nên PTE của nó có quyền ghi ngay từ đầu.

Một page đi qua các trạng thái dưới đây. Mỗi mũi tên ghi sự kiện và hàm kernel xử lý nó.

<p align="center">
  <img src="images/dirty_tracking.svg" alt="Vòng đời của một page trong mapping MAP_SHARED trên ext4: chưa có PTE, PTE chỉ đọc và page sạch, PTE ghi được và page dirty, rồi writeback làm sạch page và tước quyền ghi">
</p>

Từng bước của vòng đời, theo source v6.8:

1. **Ghi vào page chưa có PTE.** `do_fault()` gửi fault ghi của VMA shared tới `do_shared_fault()`. Hàm này đọc page vào cache nếu cần, gọi `.page_mkwrite` ([memory.c dòng 4828-4834](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4828-L4834)), rồi ghi PTE có quyền ghi và bit dirty.
2. **Ghi vào page có PTE chỉ đọc.** Đây là page đã được đọc trước đó, hay vừa được writeback làm sạch. `do_wp_page()` đi qua `wp_page_shared()` và `do_page_mkwrite()` ([dòng 3343-3369](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3343-L3369)), rồi bật quyền ghi trên PTE hiện có.
3. **Đánh dấu dirty.** Cả hai đường kết thúc ở `fault_dirty_shared_page()`. Hàm này gọi `folio_mark_dirty()`, rồi `balance_dirty_pages_ratelimited()` ([dòng 2983-3031](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L2983-L3031)). Process bị bắt ngủ ở đó khi số page dirty vượt trung bình cộng của hai ngưỡng `vm.dirty_background_ratio` và `vm.dirty_ratio` ([page-writeback.c dòng 1768-1774](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c#L1768-L1774)).
4. **Writeback làm sạch page.** Trước khi ghi một folio xuống đĩa, `folio_clear_dirty_for_io()` gọi `folio_mkclean()` ([page-writeback.c dòng 2859-2896](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c#L2859-L2896)). Hàm này duyệt cây `i_mmap` để tìm mọi PTE trỏ vào folio, rồi xóa bit ghi và bit dirty của từng PTE ([rmap.c dòng 1027-1028](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c#L1027-L1028)). Phép duyệt ngược từ page về PTE này gọi là reverse mapping, thuộc note sẽ viết ở `memory/rmap/`.

`ext4_page_mkwrite()` làm ba việc trước khi cho ghi ([inode.c dòng 6041-6163](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L6041-L6163)). Nó cập nhật mtime bằng `file_update_time()`. Nó giữ chỗ block trên đĩa cho page chưa có block, theo cơ chế cấp phát trễ (delayed allocation) của ext4 ([filesystem.md mục 6.2](../../filesystem/filesystem.md#62-cấp-phát-trễ)). Và nó chờ nếu page đang được ghi xuống đĩa. Bước giữ chỗ là nơi đĩa đầy biến thành SIGBUS (mục 4.2).

Chương trình dưới đây ghi một byte vào mỗi page của `report.csv` 16 MiB qua mapping `MAP_SHARED`, theo năm lượt, trên ext4 rồi trên tmpfs. File được ghi bằng `write()` và `fsync()` trước, nên mọi page đã có trong cache và đã có block. Sau mỗi lượt, chương trình in số page fault, các trường dirty của smaps, và ba số đếm page dirty. `nr_dirty+` là độ tăng của `nr_dirty` trong `/proc/vmstat`, bộ đếm chung của cả máy. `refreshed+` là cùng độ tăng đó, đọc sau khi ghi `1` vào `/proc/sys/vm/stat_refresh`. `cs_dirty` là số page dirty của riêng file, theo `cachestat()`. Chương trình chạy với root để ghi `stat_refresh` và để đếm số lần gọi từng hàm kernel trong mỗi lượt bằng function profiler của ftrace.

<details>
<summary>Code</summary>

```cpp
// Counts page faults and dirty pages for a MAP_SHARED file mapping, ext4 vs tmpfs. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra dirty_tracking.cpp -o dirty_tracking && sudo ./dirty_tracking
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

constexpr size_t page_size = 4096;
constexpr size_t file_pages = 4096;
constexpr size_t file_size = page_size * file_pages;

static char text[1 << 20];

static size_t read_file(const char* path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror(path); exit(1); }
    size_t used = 0;
    ssize_t got;
    while ((got = read(fd, text + used, sizeof(text) - 1 - used)) > 0)
        used += got;
    close(fd);
    text[used] = '\0';
    return used;
}

static long vmstat(const char* key)
{
    read_file("/proc/vmstat");
    size_t key_len = strlen(key);
    for (char* line = text; *line;) {
        if (strncmp(line, key, key_len) == 0 && line[key_len] == ' ')
            return atol(line + key_len + 1);
        char* end = strchr(line, '\n');
        if (!end) break;
        line = end + 1;
    }
    return -1;
}

struct smaps_numbers { long rss, shared_dirty, private_dirty; };

static smaps_numbers smaps_of(const void* base)
{
    read_file("/proc/self/smaps");
    char head[32];
    snprintf(head, sizeof(head), "%lx-", (unsigned long)base);
    smaps_numbers out{-1, -1, -1};
    char* at = strstr(text, head);
    if (!at) return out;
    char* next_vma = strstr(at, "VmFlags:");
    auto field = [&](const char* name) {
        char* p = strstr(at, name);
        return (p && p < next_vma) ? atol(p + strlen(name)) : -1L;
    };
    out.rss = field("\nRss:");
    out.shared_dirty = field("\nShared_Dirty:");
    out.private_dirty = field("\nPrivate_Dirty:");
    return out;
}

static bool stat_refresh()
{
    int fd = open("/proc/sys/vm/stat_refresh", O_WRONLY);
    if (fd < 0) return false;
    bool done = write(fd, "1", 1) == 1;
    close(fd);
    return done;
}

static long refreshed_vmstat(const char* key)
{
    return stat_refresh() ? vmstat(key) : -1;
}

static long file_dirty(int fd)
{
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) return -1;
    return (long)cs.nr_dirty;
}

static int fls(unsigned long x)
{
    int bits = 0;
    while (x) { ++bits; x >>= 1; }
    return bits;
}

// Per-CPU threshold of node counters such as nr_dirty: the largest
// "vm stats threshold" of the node's populated zones (/proc/zoneinfo).
static void print_threshold()
{
    read_file("/proc/zoneinfo");
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    int node_threshold = 0;
    char zone[16] = "";
    long managed = -1;
    for (char* line = text; *line;) {
        char word[16];
        int value;
        if (sscanf(line, "Node %*d, zone %15s", word) == 1) {
            snprintf(zone, sizeof(zone), "%s", word);
            managed = -1;
        } else if (sscanf(line, " managed %ld", &managed) == 1) {
        } else if (managed > 0 && sscanf(line, " vm stats threshold: %d", &value) == 1) {
            int formula = 2 * fls(online) * (1 + fls(managed >> (27 - 12)));
            if (formula > 125) formula = 125;
            printf("zone %-7s managed %7ld pages, vm stats threshold %d (2*fls(%ld)*(1+fls(%ld)) = %d)\n",
                   zone, managed, value, online, managed >> (27 - 12), formula);
            if (value > node_threshold) node_threshold = value;
            managed = -1;
        }
        char* end = strchr(line, '\n');
        if (!end) break;
        line = end + 1;
    }
    printf("CPUs online %ld, nr_dirty per-CPU threshold t = %d, pending per CPU within [-%d, %d], all CPUs within +-%ld pages\n",
           online, node_threshold, node_threshold, node_threshold, online * node_threshold);
}

static void faults(long& minflt, long& majflt)
{
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    minflt = usage.ru_minflt;
    majflt = usage.ru_majflt;
}

static const char* traced[] = {"do_read_fault", "filemap_map_pages", "do_shared_fault",
                               "do_wp_page", "ext4_page_mkwrite", "folio_mkclean"};
constexpr int traced_count = sizeof(traced) / sizeof(traced[0]);
static bool profiling = false;

static bool write_text(const char* path, const char* value)
{
    int fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) return false;
    size_t done = 0, size = strlen(value);
    while (done < size) {
        ssize_t n = write(fd, value + done, size - done);
        if (n <= 0) break;
        done += n;
    }
    close(fd);
    return done == size;
}

static void profiler_setup()
{
    char filter[512] = "";
    for (int i = 0; i < traced_count; ++i) {
        strcat(filter, traced[i]);
        strcat(filter, " ");
    }
    profiling = write_text("/sys/kernel/tracing/set_ftrace_filter", filter) &&
                write_text("/sys/kernel/tracing/function_profile_enabled", "0");
}

static void profiler_restart()
{
    if (!profiling) return;
    write_text("/sys/kernel/tracing/function_profile_enabled", "0");
    write_text("/sys/kernel/tracing/function_profile_enabled", "1");
}

static void profiler_read(long* hits)
{
    for (int i = 0; i < traced_count; ++i) hits[i] = 0;
    if (!profiling) return;
    write_text("/sys/kernel/tracing/function_profile_enabled", "0");
    for (long cpu = 0; cpu < sysconf(_SC_NPROCESSORS_CONF); ++cpu) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/kernel/tracing/trace_stat/function%ld", cpu);
        if (access(path, R_OK) != 0) continue;
        read_file(path);
        for (char* line = text; *line;) {
            char name[64];
            long count;
            if (sscanf(line, " %63s %ld", name, &count) == 2)
                for (int i = 0; i < traced_count; ++i)
                    if (strcmp(name, traced[i]) == 0) hits[i] += count;
            char* end = strchr(line, '\n');
            if (!end) break;
            line = end + 1;
        }
    }
}

static void profiler_teardown()
{
    if (!profiling) return;
    write_text("/sys/kernel/tracing/function_profile_enabled", "0");
    write_text("/sys/kernel/tracing/set_ftrace_filter", "");
}

static char* map_file(int fd)
{
    void* p = mmap(nullptr, file_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    return static_cast<char*>(p);
}

static const char* labels[7];
static long calls[7][traced_count];
static int rows_done = 0;

static void row(const char* label, char*& map, int fd, int action)
{
    long min0, maj0, min1, maj1;
    long dirty0 = refreshed_vmstat("nr_dirty");
    profiler_restart();
    faults(min0, maj0);
    if (action == 0)
        for (size_t i = 0; i < file_pages; ++i) map[i * page_size] = 'w';
    else if (action == 1) {
        volatile char sum = 0;
        for (size_t i = 0; i < file_pages; ++i) sum += map[i * page_size];
    } else if (action == 2)
        fsync(fd);
    else {
        fsync(fd);
        munmap(map, file_size);
        map = map_file(fd);
    }
    faults(min1, maj1);
    profiler_read(calls[rows_done]);
    labels[rows_done++] = label;
    long dirty1 = vmstat("nr_dirty");
    long dirty1_refreshed = refreshed_vmstat("nr_dirty");
    long cs_dirty = file_dirty(fd);
    smaps_numbers s = smaps_of(map);
    long minflt = min1 - min0;
    char per_fault[16] = "-";
    if (minflt > 0) snprintf(per_fault, sizeof(per_fault), "%.1f", (double)file_pages / minflt);
    printf("%-22s %7ld %6ld %10s %8ld %10ld %10ld %9ld %10ld %8ld\n", label, minflt, maj1 - maj0, per_fault,
           s.rss, s.shared_dirty, s.private_dirty, dirty1 - dirty0, dirty1_refreshed - dirty0, cs_dirty);
}

static void run(const char* dir)
{
    rows_done = 0;
    char path[256];
    snprintf(path, sizeof(path), "%s/report.csv", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror(path); exit(1); }
    static char chunk[1 << 20];
    memset(chunk, 'r', sizeof(chunk));
    for (size_t done = 0; done < file_size; done += sizeof(chunk))
        if (write(fd, chunk, sizeof(chunk)) != (ssize_t)sizeof(chunk)) { perror("write"); exit(1); }
    fsync(fd);

    struct statfs fs{};
    fstatfs(fd, &fs);
    const char* type = fs.f_type == 0xEF53 ? "ext4" : fs.f_type == 0x01021994 ? "tmpfs" : "other";
    printf("\n%s/report.csv: %s (f_type 0x%lx), %zu KiB, %zu pages, MAP_SHARED, PROT_READ|PROT_WRITE\n",
           dir, type, (unsigned long)fs.f_type, file_size / 1024, file_pages);
    printf("%-22s %7s %6s %10s %8s %10s %10s %9s %10s %8s\n", "pass", "minflt", "majflt", "pages/flt",
           "Rss_KiB", "ShDirty", "PrDirty", "nr_dirty+", "refreshed+", "cs_dirty");

    char* map = map_file(fd);
    row("P1 write (unmapped)", map, fd, 0);
    row("P2 write again", map, fd, 0);
    row("fsync", map, fd, 2);
    row("P3 write after fsync", map, fd, 0);
    row("fsync, new mapping", map, fd, 3);
    row("P4 read", map, fd, 1);
    row("P5 write after read", map, fd, 0);
    munmap(map, file_size);
    fsync(fd);
    close(fd);
    unlink(path);

    if (!profiling) return;
    printf("%-22s", "kernel calls per pass");
    for (int i = 0; i < traced_count; ++i) printf(" %s", traced[i]);
    printf("\n");
    for (int r = 0; r < rows_done; ++r) {
        printf("%-22s", labels[r]);
        for (int i = 0; i < traced_count; ++i) printf(" %*ld", (int)strlen(traced[i]), calls[r][i]);
        printf("\n");
    }
}

int main()
{
    printf("page size %ld, ShDirty/PrDirty = smaps Shared_Dirty/Private_Dirty KiB, nr_dirty+ = /proc/vmstat delta in pages\n",
           sysconf(_SC_PAGESIZE));
    printf("both deltas start from one read made right after a write to /proc/sys/vm/stat_refresh; refreshed+ ends with one too;\n"
           "cs_dirty = dirty pages of report.csv after the pass, from cachestat()\n");
    print_threshold();
    profiler_setup();
    printf("ftrace function profiler: %s\n", profiling ? "on (root)" : "off (run with sudo to count kernel calls)");
    run("/srv/mmap");
    run("/dev/shm");
    profiler_teardown();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo cat /sys/kernel/debug/fault_around_bytes
# -> 65536
g++ -std=c++17 -O2 -Wall -Wextra dirty_tracking.cpp -o dirty_tracking && sudo ./dirty_tracking
# -> page size 4096, ShDirty/PrDirty = smaps Shared_Dirty/Private_Dirty KiB, nr_dirty+ = /proc/vmstat delta in pages
# -> both deltas start from one read made right after a write to /proc/sys/vm/stat_refresh; refreshed+ ends with one too;
# -> cs_dirty = dirty pages of report.csv after the pass, from cachestat()
# -> zone DMA     managed    3840 pages, vm stats threshold 4 (2*fls(2)*(1+fls(0)) = 4)
# -> zone DMA32   managed  499868 pages, vm stats threshold 20 (2*fls(2)*(1+fls(15)) = 20)
# -> CPUs online 2, nr_dirty per-CPU threshold t = 20, pending per CPU within [-20, 20], all CPUs within +-40 pages
# -> ftrace function profiler: on (root)
# ->
# -> /srv/mmap/report.csv: ext4 (f_type 0xef53), 16384 KiB, 4096 pages, MAP_SHARED, PROT_READ|PROT_WRITE
# -> pass                    minflt majflt  pages/flt  Rss_KiB    ShDirty    PrDirty nr_dirty+ refreshed+ cs_dirty
# -> P1 write (unmapped)       4096      0        1.0    16384          0      16384      4095       4096     4096
# -> P2 write again               0      0          -    16384          0      16384         0          0     4096
# -> fsync                        0      0          -    16384          0          0     -4095      -4096        0
# -> P3 write after fsync      4096      0        1.0    16384          0      16384      4095       4096     4096
# -> fsync, new mapping           0      0          -        0          0          0     -4095      -4096        0
# -> P4 read                    256      0       16.0    16384          0          0         0          0        0
# -> P5 write after read       4096      0        1.0    16384          0      16384      4095       4096     4096
# -> kernel calls per pass  do_read_fault filemap_map_pages do_shared_fault do_wp_page ext4_page_mkwrite folio_mkclean
# -> P1 write (unmapped)                0                 0            4096          0              4096             0
# -> P2 write again                     0                 0               0          0                 0             0
# -> fsync                              0                 0               0          0                 0          4096
# -> P3 write after fsync               0                 0               0       4096              4096             0
# -> fsync, new mapping                 0                 0               0          0                 0          4096
# -> P4 read                          256               256               0          0                 0             0
# -> P5 write after read                0                 0               0       4096              4096             0
# ->
# -> /dev/shm/report.csv: tmpfs (f_type 0x1021994), 16384 KiB, 4096 pages, MAP_SHARED, PROT_READ|PROT_WRITE
# -> pass                    minflt majflt  pages/flt  Rss_KiB    ShDirty    PrDirty nr_dirty+ refreshed+ cs_dirty
# -> P1 write (unmapped)       4096      0        1.0    16384          0      16384         0          0        0
# -> P2 write again               0      0          -    16384          0      16384         0          0        0
# -> fsync                        0      0          -    16384          0      16384         0          0        0
# -> P3 write after fsync         0      0          -    16384          0      16384         0          0        0
# -> fsync, new mapping           0      0          -        0          0          0         0          0        0
# -> P4 read                    256      0       16.0    16384          0      16384         0          0        0
# -> P5 write after read          0      0          -    16384          0      16384         0          0        0
# -> kernel calls per pass  do_read_fault filemap_map_pages do_shared_fault do_wp_page ext4_page_mkwrite folio_mkclean
# -> P1 write (unmapped)                0                 0            4096          0                 0             0
# -> P2 write again                     0                 0               0          0                 0             0
# -> fsync                              0                 0               0          0                 0             0
# -> P3 write after fsync               0                 0               0          0                 0             0
# -> fsync, new mapping                 0                 0               0          0                 0             0
# -> P4 read                          256               256               0          0                 0             0
# -> P5 write after read                0                 0               0          0                 0             0
```

</details>

Đọc bảng của ext4 theo từng lượt:

- **P1**: 4096 fault ghi cho 4096 page, đều qua `do_shared_fault()` và `ext4_page_mkwrite()`. `refreshed+` và `cs_dirty` đều là 4096: mỗi page được tính dirty đúng một lần. `nr_dirty+` thiếu 1 page, vì cách bộ đếm chung được cộng (đoạn dưới danh sách này).
- **P2**: ghi lại cùng các page không gây fault nào. PTE đã có quyền ghi. Page vẫn dirty (`cs_dirty` 4096), nên không được tính thêm.
- **`fsync()`**: 4096 lần `folio_mkclean()`. Dirty trong smaps và `cs_dirty` về 0, `refreshed+` là -4096.
- **P3**: lại 4096 fault, lần này qua `do_wp_page()`, vì PTE còn đó nhưng đã mất quyền ghi.
- **P4**: map lại file và chỉ đọc mỗi page, 256 fault cho 4096 page nhờ fault-around (mục 3.3). PTE được tạo chỉ đọc.
- **P5**: ghi sau khi đọc, 4096 fault qua `do_wp_page()`.

`nr_dirty+` lệch vì kernel không cộng thẳng vào bộ đếm chung. `__mod_node_page_state()` cộng vào một số đếm riêng của CPU đang chạy. Chỉ khi trị tuyệt đối của số đó vượt ngưỡng `t`, cả số mới được chuyển vào bộ đếm chung ([vmstat.c dòng 373-404](https://github.com/torvalds/linux/blob/v6.8/mm/vmstat.c#L373-L404)). Các dòng `threshold` của Output tính lại `t` theo công thức của `calculate_normal_threshold()` ([dòng 257-264](https://github.com/torvalds/linux/blob/v6.8/mm/vmstat.c#L257-L264)): với 2 CPU, `t` là 20. Bộ đếm chung vì vậy tăng từng bước 21 page. 4096 lần tăng trên một CPU cho 195 bước, tức 4095 page, và page cuối còn nằm ở số đếm riêng. Ghi `stat_refresh` bắt mọi CPU chuyển phần còn lại vào bộ đếm chung rồi mới trả về ([dòng 1894-1908](https://github.com/torvalds/linux/blob/v6.8/mm/vmstat.c#L1894-L1908)), nên `refreshed+` đúng 4096. Hàng `fsync()` ra -4095 ở lần chạy này và -4096 ở hai lần chạy lại. Trong lúc `fsync()` chờ I/O, CPU rảnh có thể gọi `quiet_vmstat()` và chuyển nốt page còn lại ([dòng 1994-2012](https://github.com/torvalds/linux/blob/v6.8/mm/vmstat.c#L1994-L2012)). `refreshed+` vẫn tính mọi file của máy, nên process khác làm dirty hay làm sạch page trong lúc đo cũng làm nó lệch. `cs_dirty` chỉ đếm file của lab.

Trên tmpfs chỉ P1 và P4 gây fault. PTE của tmpfs có quyền ghi ngay khi được tạo, và `fsync()` của tmpfs không làm gì, nên không có lần ghi nào bị bắt lại.

Hai chi tiết của smaps dễ đọc nhầm. Mapping `MAP_SHARED` mà chỉ một process map thì page dirty nằm ở `Private_Dirty`, không ở `Shared_Dirty`, vì smaps phân loại theo `mapcount` của page chứ không theo cờ của VMA ([task_mmu.c dòng 483-494](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L483-L494)). Page của tmpfs vẫn được báo là dirty sau lượt P4 chỉ đọc. Page đó mang cờ dirty từ lúc file được ghi bằng `write()`. Hàm đánh dấu dirty của tmpfs là `noop_dirty_folio()`: nó chỉ đặt cờ của page, không tính vào `nr_dirty` và không gắn nhãn dirty mà `cachestat()` đếm ([shmem.c dòng 4469-4471](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4469-L4471)). Vì vậy ba cột đếm dirty của tmpfs đều là 0. Writeback không ghi page của tmpfs. Page đó chỉ rời RAM khi reclaim cần bộ nhớ và ghi nó ra swap qua `shmem_writepage()` ([dòng 1419-1436](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1419-L1436)).

> Mỗi chu kỳ writeback làm mỗi page đang bị ghi tốn thêm một page fault. Process ghi liên tục vào một mapping lớn trên ext4 trả một fault cho mỗi page, sau mỗi lần writeback làm sạch page đó.

### 4.2. Ghi khi đĩa đầy

Khi đĩa đầy, `write()` trả lỗi `ENOSPC`, còn ghi qua mapping thì process nhận SIGBUS. Lệnh ghi qua mapping là một lệnh `mov` của CPU, không có giá trị trả về để báo lỗi. Nếu `.page_mkwrite` không giữ được block, kernel chỉ còn cách gửi tín hiệu.

Chương trình dưới đây tạo một ext4 64 MiB trên loop device, giống một USB nhỏ. `scan.log` có 1 MiB đầu đã ghi, phần còn lại tới 16 MiB là lỗ (hole, phần chưa có block). Một đoạn 1 MiB ở offset 14 MiB được cấp block trước bằng `posix_fallocate()`. Sau đó `filler.bin` lấp đầy filesystem. Chương trình thử từng thao tác lên `scan.log` và in kết quả, cùng số block trống và số block dự trữ của ext4.

<details>
<summary>Code</summary>

```cpp
// Shows how a full ext4 reports ENOSPC: write() and fallocate() return an error, a store through MAP_SHARED gets SIGBUS. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra disk_full.cpp -o disk_full
//   then as in the Output block: a 64 MiB usb.img on a loop device, mkfs.ext4 -m 0, mounted on full/, ./disk_full full
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

constexpr off_t mib = 1 << 20;
constexpr off_t log_size = 16 * mib;

static sigjmp_buf jump_back;
static volatile sig_atomic_t got_signal, got_code;
static void* volatile got_addr;

static void on_sigbus(int sig, siginfo_t* info, void*)
{
    got_signal = sig;
    got_code = info->si_code;
    got_addr = info->si_addr;
    siglongjmp(jump_back, 1);
}

static char ext4_dir[96];

static long ext4_stat(const char* name)
{
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", ext4_dir, name);
    FILE* f = fopen(path, "r");
    long value = -1;
    if (f) { if (fscanf(f, "%ld", &value) != 1) value = -1; fclose(f); }
    return value;
}

static void print_space(const char* when, const char* dir)
{
    struct statfs fs{};
    statfs(dir, &fs);
    printf("%-28s f_bfree %5lu  f_bavail %5lu  delalloc_blocks %ld  reserved_clusters %ld\n", when,
           (unsigned long)fs.f_bfree, (unsigned long)fs.f_bavail,
           ext4_stat("delayed_allocation_blocks"), ext4_stat("reserved_clusters"));
}

static const char* errno_name(int e)
{
    return e == 0 ? "0 (ok)" : e == ENOSPC ? "ENOSPC" : strerror(e);
}

// Store one byte through the mapping, report the signal if one arrives.
static void store(const char* label, char* map, off_t offset)
{
    got_signal = 0;
    if (sigsetjmp(jump_back, 1) == 0) {
        map[offset] = 'M';
        printf("%-47s -> ok, byte reads back '%c'\n", label, map[offset]);
    } else {
        printf("%-47s -> signal %s, si_code %d (%s), si_addr - base = %ld\n", label,
               got_signal == SIGBUS ? "SIGBUS" : "other", (int)got_code,
               got_code == BUS_ADRERR ? "BUS_ADRERR" : "other", (long)((char*)got_addr - map));
    }
}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "full";
    struct statfs fs{};
    if (statfs(dir, &fs) != 0) { perror(dir); return 1; }
    struct stat dir_st{};
    stat(dir, &dir_st);
    char sys_link[64], dev_path[256];
    snprintf(sys_link, sizeof(sys_link), "/sys/dev/block/%u:%u", major(dir_st.st_dev), minor(dir_st.st_dev));
    ssize_t n = readlink(sys_link, dev_path, sizeof(dev_path) - 1);
    dev_path[n > 0 ? n : 0] = '\0';
    snprintf(ext4_dir, sizeof(ext4_dir), "/sys/fs/ext4/%s", strrchr(dev_path, '/') ? strrchr(dev_path, '/') + 1 : "?");
    printf("%s: %s, block size %ld, %lu blocks (%lu KiB)\n", dir, fs.f_type == 0xEF53 ? "ext4" : "other",
           (long)fs.f_bsize, (unsigned long)fs.f_blocks, (unsigned long)(fs.f_blocks * fs.f_bsize / 1024));

    char log_path[256], fill_path[256];
    snprintf(log_path, sizeof(log_path), "%s/scan.log", dir);
    snprintf(fill_path, sizeof(fill_path), "%s/filler.bin", dir);
    int fd = open(log_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    static char chunk[1 << 20];
    memset(chunk, 'L', sizeof(chunk));
    if (write(fd, chunk, mib) != mib) { perror("write scan.log"); return 1; }
    fsync(fd);
    if (ftruncate(fd, log_size) != 0) { perror("ftruncate"); return 1; }
    struct stat st{};
    fstat(fd, &st);
    printf("scan.log: size %ld KiB, allocated %ld KiB (first 1 MiB written, rest is a hole)\n",
           (long)(st.st_size / 1024), (long)(st.st_blocks * 512 / 1024));
    int pre = posix_fallocate(fd, 14 * mib, mib);
    fstat(fd, &st);
    printf("posix_fallocate 1 MiB at 14 MiB before filling: %s, allocated now %ld KiB\n",
           errno_name(pre), (long)(st.st_blocks * 512 / 1024));
    print_space("before filling:", dir);

    int fill = open(fill_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    long long filled = 0;
    int last_errno = 0;
    for (size_t piece = mib; piece >= 4096; piece /= 2) {
        for (;;) {
            ssize_t w = write(fill, chunk, piece);
            if (w == (ssize_t)piece) { filled += w; continue; }
            if (w > 0) filled += w;
            last_errno = errno;
            fsync(fill);
            break;
        }
    }
    fsync(fill);
    printf("filler.bin: %lld KiB written, last write() errno %s\n", filled / 1024, errno_name(last_errno));
    print_space("after filling + fsync:", dir);

    printf("\n%-47s    result\n", "operation on scan.log");
    errno = 0;
    ssize_t w = pwrite(fd, chunk, 4096, 8 * mib);
    printf("%-47s -> returns %zd, errno %s\n", "pwrite 4 KiB at 8 MiB (hole)", w, errno_name(w < 0 ? errno : 0));

    struct sigaction sa{};
    sa.sa_sigaction = on_sigbus;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    char* map = static_cast<char*>(mmap(nullptr, log_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    if (map == MAP_FAILED) { perror("mmap"); return 1; }
    volatile char hole_byte = map[6 * mib + 100];
    printf("%-47s -> ok, byte value %d\n", "load from 6 MiB + 100 (hole) via mapping", (int)hole_byte);
    store("store to 4 MiB + 100 (hole) via mapping", map, 4 * mib + 100);
    store("store to 4 KiB + 100 (has blocks) via mapping", map, 4096 + 100);
    store("store to 14 MiB + 100 (fallocated) via mapping", map, 14 * mib + 100);
    errno = 0;
    int synced = fsync(fd);
    printf("%-47s -> returns %d, errno %s\n", "fsync scan.log after the stores", synced, errno_name(synced ? errno : 0));
    int rc = posix_fallocate(fd, 12 * mib, 4096);
    printf("%-47s -> returns %s\n", "posix_fallocate 4 KiB at 12 MiB (hole)", errno_name(rc));
    print_space("after the operations:", dir);
    printf("sra_exceeded_retry_limit %ld\n", ext4_stat("sra_exceeded_retry_limit"));

    munmap(map, log_size);
    close(fd);
    close(fill);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra disk_full.cpp -o disk_full
dd if=/dev/zero of=usb.img bs=1M count=64 status=none
LOOP=$(sudo losetup -f --show usb.img)
sudo mkfs.ext4 -q -m 0 $LOOP
mkdir -p full && sudo mount $LOOP full && sudo chown lab:lab full
./disk_full full
# -> full: ext4, block size 4096, 14325 blocks (57300 KiB)
# -> scan.log: size 16384 KiB, allocated 1024 KiB (first 1 MiB written, rest is a hole)
# -> posix_fallocate 1 MiB at 14 MiB before filling: 0 (ok), allocated now 2048 KiB
# -> before filling:              f_bfree 13807  f_bavail 13480  delalloc_blocks 0  reserved_clusters 327
# -> filler.bin: 53920 KiB written, last write() errno ENOSPC
# -> after filling + fsync:       f_bfree   327  f_bavail     0  delalloc_blocks 0  reserved_clusters 327
# ->
# -> operation on scan.log                              result
# -> pwrite 4 KiB at 8 MiB (hole)                    -> returns -1, errno ENOSPC
# -> load from 6 MiB + 100 (hole) via mapping        -> ok, byte value 0
# -> store to 4 MiB + 100 (hole) via mapping         -> signal SIGBUS, si_code 2 (BUS_ADRERR), si_addr - base = 4194404
# -> store to 4 KiB + 100 (has blocks) via mapping   -> ok, byte reads back 'M'
# -> store to 14 MiB + 100 (fallocated) via mapping  -> ok, byte reads back 'M'
# -> fsync scan.log after the stores                 -> returns 0, errno 0 (ok)
# -> posix_fallocate 4 KiB at 12 MiB (hole)          -> returns ENOSPC
# -> after the operations:        f_bfree   327  f_bavail     0  delalloc_blocks 0  reserved_clusters 327
# -> sra_exceeded_retry_limit 0
sudo umount full && sudo losetup -d $LOOP && rm usb.img
```

</details>

Kết quả theo từng thao tác:

- **`pwrite()` vào lỗ**: trả `ENOSPC`. ext4 cần giữ một block nhưng không còn block dùng được.
- **Đọc qua mapping từ lỗ**: thành công, byte bằng 0. Fault đọc chỉ map một page toàn 0 trong page cache, không cần block.
- **Ghi qua mapping vào lỗ**: SIGBUS với `si_code` 2 (`BUS_ADRERR`). `si_addr` trừ địa chỉ đầu mapping là 4194404, tức 4 MiB + 100, đúng byte bị ghi.
- **Ghi vào page đã có block**: thành công, cả ở 1 MiB đầu lẫn ở đoạn đã `posix_fallocate()`. `fsync()` sau đó trả 0.
- **`posix_fallocate()` sau khi đầy**: trả `ENOSPC`, ngay lúc gọi.

Đường đi của SIGBUS: `do_shared_fault()` gọi `ext4_page_mkwrite()`. Nhánh cấp phát trễ gọi `block_page_mkwrite()` với `ext4_da_get_block_prep()` để giữ chỗ block ([inode.c dòng 6078-6085](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L6078-L6085)). Giữ chỗ thất bại với `-ENOSPC`. Vòng lặp chỉ thử lại khi `ext4_should_retry_alloc()` trả có. Hàm này trả không khi đã thử quá 3 lần, và lúc đó tăng bộ đếm `sra_exceeded_retry_limit`. Khi không có block nào đang chờ được giải phóng, nó chỉ trả có nếu còn cluster trống ([balloc.c dòng 689-722](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c#L689-L722)). Bộ đếm in ra là 0: fault ghi vào lỗ không thử lại quá 3 lần trước khi trả `-ENOSPC`. `vmf_fs_error()` đổi mọi lỗi thành `VM_FAULT_SIGBUS`, trừ `-EFAULT`, `-EAGAIN` và `-ENOMEM` ([mm.h dòng 3600-3610](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3600-L3610)). Trên x86, `VM_FAULT_SIGBUS` thành SIGBUS với mã `BUS_ADRERR` và địa chỉ bị fault ([fault.c dòng 930-968](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L930-L968)).

Hai con số của ext4 giải thích vì sao "đầy" xảy ra khi vẫn còn block trống. `f_bfree` còn 327 block sau khi lấp đầy, nhưng `f_bavail` bằng 0. ext4 giữ riêng 327 block, bằng 1/50 của 16384 block 4 KiB trong 64 MiB, tối đa 4096 ([super.c dòng 4276-4282](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4276-L4282)). Source tính phần này theo cluster, và trên filesystem không bật `bigalloc` một cluster là một block. `f_bavail` là `f_bfree` trừ phần giữ riêng đó ([dòng 6826-6829](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6826-L6829)). `filler.bin` nhận đúng 53920 KiB, tức 13480 block 4 KiB, bằng `f_bavail` trước khi lấp đầy.

> Ghi qua mapping vào file thưa (sparse) có thể làm process chết vì SIGBUS khi đĩa đầy. Cấp block trước bằng `posix_fallocate()` hay `fallocate()` để lỗi `ENOSPC` hiện ra ở lời gọi đó, trước khi ghi.

### 4.3. Writeback và `msync()`

Page dirty của mapping được ghi xuống đĩa bởi flusher, thread writeback của thiết bị, giống page dirty do `write()` tạo ra. Hai sysctl quyết định thời điểm ([vm.rst dòng 186-192 và 217-224](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/vm.rst#L186-L224)):

- `dirty_writeback_centisecs`, mặc định 500: flusher thức dậy mỗi 5 giây ([page-writeback.c dòng 102](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c#L102), [fs-writeback.c dòng 2178-2185](https://github.com/torvalds/linux/blob/v6.8/fs/fs-writeback.c#L2178-L2185)).
- `dirty_expire_centisecs`, mặc định 3000: mỗi lần thức, flusher ghi các inode đã dirty quá 30 giây ([page-writeback.c dòng 109](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c#L109), [fs-writeback.c dòng 2082-2084](https://github.com/torvalds/linux/blob/v6.8/fs/fs-writeback.c#L2082-L2084)).

Vậy với sysctl mặc định, page dirty của mapping xuống đĩa sau 30 tới 35 giây. Writeback nền có thể ghi sớm hơn khi lượng dirty vượt ngưỡng, kể cả khi một cgroup vượt ngưỡng dirty riêng của nó ([page-writeback.c dòng 2095-2105](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c#L2095-L2105)). Phía `write()` của cùng cơ chế có ở [filesystem.md mục 6.2](../../filesystem/filesystem.md#62-cấp-phát-trễ).

`msync()` trên kernel 6.8 làm ít hơn tên của nó gợi ý. Comment đầu file `mm/msync.c` nói `MS_ASYNC` "doesn't do anything, since dirty pages are properly tracked" ([msync.c dòng 18-30](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L18-L30)). Code xác nhận:

<div align="center">

| Cờ | Việc làm trong 6.8 | Dòng |
|:---|:---|:---|
| `MS_ASYNC` | Không gì cả, chỉ duyệt các VMA của dải | [102-108](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L102-L108) |
| `MS_INVALIDATE` | Không gì cả, trừ trả `EBUSY` khi dải có page bị `mlock()` | [82-86](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L82-L86) |
| `MS_SYNC` | Với mỗi VMA shared của file trong dải: `vfs_fsync_range(file, fstart, fend, 1)` | [92-96](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L92-L96) |

</div>

Tham số cuối bằng 1 nghĩa là datasync: `msync(MS_SYNC)` ghi và chờ dữ liệu của dải như `fdatasync()`, không như `fsync()`. Khác biệt này quyết định mtime có sống sót sau sự cố không (mục 4.4).

`munmap()` và việc process thoát cũng không ghi gì xuống đĩa. Khi gỡ PTE, `zap_pte_range()` chỉ chuyển bit dirty của PTE sang folio bằng `folio_mark_dirty()` ([memory.c dòng 1463-1467](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L1463-L1467)). Folio dirty ở lại page cache, thuộc inode, và chờ flusher như mọi page dirty khác.

Chương trình dưới đây kiểm các khẳng định đó trên `report.csv` 64 MiB. Mỗi hàng chạy `sync`, map file, ghi một byte vào mỗi page, rồi làm một việc: không gì cả, `msync()` với từng cờ, hay `munmap()`. Sau đó nó lấy mẫu `nr_dirty`, `nr_writeback` và số KiB ghi xuống `vda` mỗi 100 ms trong 40 giây, và in thời điểm cả 65536 KiB đã xuống đĩa. Cuối cùng nó đo `msync(MS_SYNC)` năm lần và chạy các ca lỗi của `msync()`.

<details>
<summary>Code</summary>

```cpp
// Shows when dirty MAP_SHARED pages reach the disk: flusher timer, msync() flags, munmap(), and msync() errors. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra writeback_msync.cpp -o writeback_msync && ./writeback_msync
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <unistd.h>
#include <vector>

constexpr size_t page_size = 4096;
constexpr size_t file_size = 64 << 20;
constexpr size_t file_pages = file_size / page_size;
constexpr int sample_ms = 100;
constexpr int duration_s = 40;

static long read_number(const char* path)
{
    FILE* f = fopen(path, "r");
    long value = -1;
    if (f) { if (fscanf(f, "%ld", &value) != 1) value = -1; fclose(f); }
    return value;
}

static long vmstat(const char* key)
{
    FILE* f = fopen("/proc/vmstat", "r");
    char name[64];
    long value, found = -1;
    while (f && fscanf(f, "%63s %ld", name, &value) == 2)
        if (strcmp(name, key) == 0) { found = value; break; }
    if (f) fclose(f);
    return found;
}

static long vda_write_kib()
{
    FILE* f = fopen("/sys/block/vda/stat", "r");
    long field[11] = {};
    for (int i = 0; f && i < 11; ++i)
        if (fscanf(f, "%ld", &field[i]) != 1) break;
    if (f) fclose(f);
    return field[6] * 512 / 1024;
}

static double now_s()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void settle()
{
    sync();
    for (int i = 0; i < 600 && vmstat("nr_dirty") > 256; ++i) usleep(100000);
}

static char* map_and_dirty(int fd, char value)
{
    char* map = static_cast<char*>(mmap(nullptr, file_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    if (map == MAP_FAILED) { perror("mmap"); exit(1); }
    for (size_t i = 0; i < file_pages; ++i) map[i * page_size] = value;
    return map;
}

static void row(int fd, int index, int number, const char* label)
{
    settle();
    long kib0 = vda_write_kib();
    long dirty_before = vmstat("nr_dirty");
    char* map = map_and_dirty(fd, 'a' + number);
    double start = now_s();
    int rc = 0;
    if (number == 2) rc = msync(map, file_size, MS_ASYNC);
    if (number == 3) rc = msync(map, file_size, MS_SYNC);
    if (number == 4) rc = munmap(map, file_size);
    if (number == 5) rc = msync(map, file_size, MS_INVALIDATE);
    double call_ms = (now_s() - start) * 1000;

    std::vector<long> dirty, writeback, kib;
    for (int i = 0; i <= duration_s * 1000 / sample_ms; ++i) {
        double due = start + i * sample_ms / 1000.0;
        while (now_s() < due) usleep(1000);
        dirty.push_back(vmstat("nr_dirty"));
        writeback.push_back(vmstat("nr_writeback"));
        kib.push_back(vda_write_kib() - kib0);
    }
    if (number != 4) munmap(map, file_size);

    double flushed_at = -1;
    for (size_t i = 0; i < kib.size(); ++i)
        if (kib[i] >= (long)(file_size / 1024)) { flushed_at = i * sample_ms / 1000.0; break; }
    printf("\nrow %d: %s -> returns %d, call %.1f ms; nr_dirty before writes %ld; all %zu KiB on vda at ",
           index, label, rc, call_ms, dirty_before, file_size / 1024);
    if (flushed_at < 0) printf("> %d s\n", duration_s);
    else printf("t = %.1f s\n", flushed_at);
    static const int shown[] = {0, 1, 2, 5, 10, 15, 20, 25, 30, 35, 40};
    printf("  %-14s", "t (s)");
    for (int t : shown) printf(" %6d", t);
    printf("\n  %-14s", "nr_dirty");
    for (int t : shown) printf(" %6ld", dirty[t * 1000 / sample_ms]);
    printf("\n  %-14s", "nr_writeback");
    for (int t : shown) printf(" %6ld", writeback[t * 1000 / sample_ms]);
    printf("\n  %-14s", "vda KiB written");
    for (int t : shown) printf(" %6ld", kib[t * 1000 / sample_ms]);
    printf("\n");
}

static void msync_sync_timing(int fd)
{
    std::vector<double> ms;
    for (int run = 0; run < 5; ++run) {
        settle();
        char* map = map_and_dirty(fd, 'k' + run);
        double start = now_s();
        msync(map, file_size, MS_SYNC);
        ms.push_back((now_s() - start) * 1000);
        munmap(map, file_size);
    }
    printf("\nmsync(MS_SYNC) of %zu dirty pages, 5 runs (ms):", file_pages);
    for (double v : ms) printf(" %.0f", v);
    std::sort(ms.begin(), ms.end());
    printf("; median %.0f, min %.0f, max %.0f\n", ms[2], ms[0], ms[4]);
}

static void error_row(const char* label, int rc)
{
    printf("  %-44s -> %d, errno %s\n", label, rc, rc == 0 ? "-" : strerrorname_np(errno));
}

static void msync_errors(int fd)
{
    printf("\nmsync() error cases\n");
    char* map = static_cast<char*>(mmap(nullptr, 3 * page_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    map[0] = map[page_size] = map[2 * page_size] = 'e';
    error_row("aligned 3 pages, MS_SYNC", msync(map, 3 * page_size, MS_SYNC));
    error_row("address base + 100, MS_SYNC", msync(map + 100, page_size, MS_SYNC));
    error_row("MS_ASYNC | MS_SYNC", msync(map, page_size, MS_ASYNC | MS_SYNC));
    error_row("flags 0x10 (unknown bit)", msync(map, page_size, 0x10));
    munmap(map + page_size, page_size);
    error_row("3 pages, middle page unmapped, MS_SYNC", msync(map, 3 * page_size, MS_SYNC));
    error_row("3 pages, middle page unmapped, MS_ASYNC", msync(map, 3 * page_size, MS_ASYNC));
    munmap(map, 3 * page_size);

    rlimit lock_limit{64 * 1024, 64 * 1024};
    setrlimit(RLIMIT_MEMLOCK, &lock_limit);
    map = static_cast<char*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    printf("  RLIMIT_MEMLOCK set to %ld KiB, mlock 1 page -> %d\n", (long)lock_limit.rlim_cur / 1024, mlock(map, page_size));
    error_row("mlocked page, MS_INVALIDATE", msync(map, page_size, MS_INVALIDATE));
    error_row("mlocked page, MS_SYNC", msync(map, page_size, MS_SYNC));
    munlock(map, page_size);
    error_row("after munlock, MS_INVALIDATE", msync(map, page_size, MS_INVALIDATE));
    munmap(map, page_size);
}

int main(int argc, char** argv)
{
    const char* path = "/srv/mmap/report.csv";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror(path); return 1; }
    static char chunk[1 << 20];
    memset(chunk, 'r', sizeof(chunk));
    for (size_t done = 0; done < file_size; done += sizeof(chunk))
        if (write(fd, chunk, sizeof(chunk)) != (ssize_t)sizeof(chunk)) { perror("write"); return 1; }
    fsync(fd);
    struct statfs fs{};
    fstatfs(fd, &fs);
    printf("%s: %s, %zu KiB (%zu pages), blocks allocated and cached, MAP_SHARED\n", path,
           fs.f_type == 0xEF53 ? "ext4" : "other", file_size / 1024, file_pages);
    printf("vm.dirty_expire_centisecs %ld, vm.dirty_writeback_centisecs %ld, vm.dirty_background_ratio %ld, vm.dirty_ratio %ld\n",
           read_number("/proc/sys/vm/dirty_expire_centisecs"), read_number("/proc/sys/vm/dirty_writeback_centisecs"),
           read_number("/proc/sys/vm/dirty_background_ratio"), read_number("/proc/sys/vm/dirty_ratio"));
    printf("nr_dirty_background_threshold %ld pages, nr_dirty_threshold %ld pages (file needs %zu)\n",
           vmstat("nr_dirty_background_threshold"), vmstat("nr_dirty_threshold"), file_pages);
    printf("each row: sync, wait for nr_dirty <= 256, write 1 byte per page, then the action; t = 0 after the action\n");

    static const char* labels[] = {"", "nothing", "msync(MS_ASYNC)", "msync(MS_SYNC)", "munmap(), no msync",
                                   "msync(MS_INVALIDATE)"};
    // Default order: each of the first four rows follows a row whose data the flusher wrote at about 30 s.
    std::vector<int> order = {1, 2, 5, 4, 3, 1};
    if (argc > 1) {
        order.clear();
        for (int i = 1; i < argc; ++i) order.push_back(atoi(argv[i]));
    }
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] < 1 || order[i] > 5) continue;
        char label[96];
        snprintf(label, sizeof(label), "%s%s", labels[order[i]],
                 i > 0 && order[i - 1] == 3 ? " (previous row: msync(MS_SYNC))" : "");
        row(fd, (int)i + 1, order[i], label);
    }
    if (argc == 1) {
        msync_sync_timing(fd);
        msync_errors(fd);
    }
    close(fd);
    unlink(path);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra writeback_msync.cpp -o writeback_msync && ./writeback_msync
# -> /srv/mmap/report.csv: ext4, 65536 KiB (16384 pages), blocks allocated and cached, MAP_SHARED
# -> vm.dirty_expire_centisecs 3000, vm.dirty_writeback_centisecs 500, vm.dirty_background_ratio 10, vm.dirty_ratio 20
# -> nr_dirty_background_threshold 43187 pages, nr_dirty_threshold 86481 pages (file needs 16384)
# -> each row: sync, wait for nr_dirty <= 256, write 1 byte per page, then the action; t = 0 after the action
# ->
# -> row 1: nothing -> returns 0, call 0.0 ms; nr_dirty before writes 0; all 65536 KiB on vda at t = 30.7 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty        16367  16384  16384  16384  16386  16386  16418  16418  16418      5      2
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written      0      0      0      0     24     24     60     60     60  65712  65716
# ->
# -> row 2: msync(MS_ASYNC) -> returns 0, call 0.0 ms; nr_dirty before writes 2; all 65536 KiB on vda at t = 31.1 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty        16361  16384  16384  16384  16384  16384  16384  16384  16384      1      1
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written      0      0      0      0      0      0      0      0      0  65548  65548
# ->
# -> row 3: msync(MS_INVALIDATE) -> returns 0, call 0.0 ms; nr_dirty before writes 1; all 65536 KiB on vda at t = 31.0 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty        16381  16384  16384  16384  16384  16384  16384  16384  16384      2      2
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written      0      0      0      0      0      0      0      0      0  65552  65552
# ->
# -> row 4: munmap(), no msync -> returns 0, call 1.0 ms; nr_dirty before writes 2; all 65536 KiB on vda at t = 30.9 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty        16382  16384  16384  16384  16384  16384  16384  16384  16384      1      0
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written      0      0      0      0      0      0      0      0      0  65548  65552
# ->
# -> row 5: msync(MS_SYNC) -> returns 0, call 31.3 ms; nr_dirty before writes 0; all 65536 KiB on vda at t = 0.0 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty            0      0      0      0      0      0      0      0      0      2      0
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written  65536  65536  65536  65536  65536  65536  65536  65536  65536  65552  65560
# ->
# -> row 6: nothing (previous row: msync(MS_SYNC)) -> returns 0, call 0.0 ms; nr_dirty before writes 0; all 65536 KiB on vda at t = 31.2 s
# ->   t (s)               0      1      2      5     10     15     20     25     30     35     40
# ->   nr_dirty        16380  16384  16384  16384  16384  16384  16384  16384  16384      1      0
# ->   nr_writeback        0      0      0      0      0      0      0      0      0      0      0
# ->   vda KiB written      0      0      0      0      0      0      0      0      0  65548  65552
# ->
# -> msync(MS_SYNC) of 16384 dirty pages, 5 runs (ms): 27 26 28 28 26; median 27, min 26, max 28
# ->
# -> msync() error cases
# ->   aligned 3 pages, MS_SYNC                     -> 0, errno -
# ->   address base + 100, MS_SYNC                  -> -1, errno EINVAL
# ->   MS_ASYNC | MS_SYNC                           -> -1, errno EINVAL
# ->   flags 0x10 (unknown bit)                     -> -1, errno EINVAL
# ->   3 pages, middle page unmapped, MS_SYNC       -> -1, errno ENOMEM
# ->   3 pages, middle page unmapped, MS_ASYNC      -> -1, errno ENOMEM
# ->   RLIMIT_MEMLOCK set to 64 KiB, mlock 1 page -> 0
# ->   mlocked page, MS_INVALIDATE                  -> -1, errno EBUSY
# ->   mlocked page, MS_SYNC                        -> 0, errno -
# ->   after munlock, MS_INVALIDATE                 -> 0, errno -
```

</details>

Kết quả:

- **Không làm gì, `MS_ASYNC`, `MS_INVALIDATE`, `munmap()`**: bốn hàng giống nhau. `nr_dirty` giữ 16384 page trong 30 giây, đĩa không nhận byte nào của file, rồi cả file xuống đĩa ở giây 30.7 tới 31.2. Đó là lần thức đầu tiên của flusher sau khi inode dirty quá 30 giây.
- **`MS_SYNC`**: cả 65536 KiB đã nằm trên đĩa ở mẫu t = 0, và `nr_dirty` về 0. Lời gọi mất 31.3 ms. Đo riêng năm lần được trung vị 27 ms, từ 26 tới 28 ms. Đĩa của VM là một file trên máy chủ, nên thời gian này chỉ để so sánh tương đối.
- **Ca lỗi**: địa chỉ lệch page, `MS_ASYNC | MS_SYNC` cùng lúc, hay bit lạ `0x10` đều trả `EINVAL` ([dòng 42-47](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L42-L47)). Dải có page giữa không được map trả `ENOMEM`. `MS_SYNC` vẫn ghi các phần còn lại rồi mới báo lỗi, còn `MS_ASYNC` dừng ở chỗ trống ([dòng 73-80](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L73-L80)). `MS_INVALIDATE` trên page bị `mlock()` trả `EBUSY`.

Hàng 1 có 24 rồi 60 KiB ghi xuống `vda` ở giây 10 tới 30. Lab chỉ đếm byte ghi của cả đĩa, nên không biết đó là gì. Có lẽ đó là journal và file khác của hệ thống, không phải dữ liệu của `report.csv`.

### 4.4. Dữ liệu còn lại sau sự cố

Dữ liệu ghi qua mapping sống sót khi process chết, nhưng mất khi máy chết trước writeback. Page dirty thuộc page cache của file, không thuộc process. Process chết thì page vẫn còn đó và vẫn được ghi xuống đĩa sau. Máy mất điện thì page cache mất theo.

Chương trình dưới đây ghi chuỗi `BATCH-0042` vào hai page của `report.csv` 1 MiB, qua mapping `MAP_SHARED`, rồi nằm chờ với mapping còn mở. Lệnh `check` chạy từ process khác: nó in số page dirty của file (`cachestat()`), đọc chuỗi ở hai offset, và in mtime của file. Sự cố process là `kill -9` process ghi. Sự cố máy là `kill -9` process QEMU của VM, rồi boot lại từ cùng đĩa ảo. Mỗi kịch bản đổi một đầu vào so với kịch bản "ghi qua mapping, máy chết sau 2 giây".

<details>
<summary>Code</summary>

```cpp
// Writes a marker into report.csv through MAP_SHARED (or pwrite), then sleeps; "check" shows what a reader sees and what is still dirty. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra batch_writer.cpp -o batch_writer && ./batch_writer prepare
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/mman.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

constexpr const char* file_name = "report.csv";
constexpr size_t file_size = 1 << 20;
constexpr off_t second_offset = 512 << 10;
constexpr const char marker[] = "BATCH-0042";
constexpr size_t marker_len = sizeof(marker) - 1;
constexpr time_t prepared_mtime = 1767225600;  // 2026-01-01 00:00:00 UTC, set by "prepare"

static void die(const char* what)
{
    perror(what);
    exit(1);
}

static std::string first_line(const char* path)
{
    char buf[128] = {};
    FILE* f = fopen(path, "r");
    if (f && fgets(buf, sizeof buf, f)) buf[strcspn(buf, "\n")] = 0;
    if (f) fclose(f);
    return buf;
}

static void print_conditions(int fd, const char* mode)
{
    struct statfs fs;
    if (fstatfs(fd, &fs) != 0) die("fstatfs");
    struct stat st;
    if (fstat(fd, &st) != 0) die("fstat");
    printf("fs %s, %s %lld bytes, mode %s, dirty_expire_centisecs %s, dirty_writeback_centisecs %s\n",
           fs.f_type == 0xEF53 ? "ext4" : "other", file_name, (long long)st.st_size, mode,
           first_line("/proc/sys/vm/dirty_expire_centisecs").c_str(),
           first_line("/proc/sys/vm/dirty_writeback_centisecs").c_str());
}

static void check()
{
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) die("open");
    cachestat_range range{0, 0};
    struct cachestat cs{};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    char head[marker_len + 1] = {}, tail[marker_len + 1] = {};
    if (pread(fd, head, marker_len, 0) != (ssize_t)marker_len) die("pread");
    if (pread(fd, tail, marker_len, second_offset) != (ssize_t)marker_len) die("pread");
    struct stat st;
    if (fstat(fd, &st) != 0) die("fstat");
    timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    char mtime[48];
    if (st.st_mtim.tv_sec == prepared_mtime && st.st_mtim.tv_nsec == 0)
        snprintf(mtime, sizeof mtime, "as prepared");
    else
        snprintf(mtime, sizeof mtime, "updated %.2f s ago",
                 (now.tv_sec - st.st_mtim.tv_sec) + (now.tv_nsec - st.st_mtim.tv_nsec) / 1e9);
    printf("check: boot %.8s | off 0 \"%s\" | off %lld \"%s\" | pages cached %llu dirty %llu writeback %llu | mtime %s\n",
           first_line("/proc/sys/kernel/random/boot_id").c_str(), head, (long long)second_offset, tail,
           (unsigned long long)cs.nr_cache, (unsigned long long)cs.nr_dirty,
           (unsigned long long)cs.nr_writeback, mtime);
    close(fd);
}

static void prepare()
{
    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    std::string dots(file_size, '.');
    if (pwrite(fd, dots.data(), dots.size(), 0) != (ssize_t)dots.size()) die("pwrite");
    timespec times[2] = {{prepared_mtime, 0}, {prepared_mtime, 0}};
    if (futimens(fd, times) != 0) die("futimens");
    if (fsync(fd) != 0) die("fsync file");
    int dir = open(".", O_RDONLY | O_DIRECTORY);
    if (dir < 0 || fsync(dir) != 0) die("fsync dir");
    print_conditions(fd, "prepare");
    printf("prepared: filled with '.', mtime set to %lld, fsync(file) and fsync(dir) returned 0\n",
           (long long)prepared_mtime);
    close(dir);
    close(fd);
}

static void write_marker(const std::string& mode)
{
    if (mode != "mmap" && mode != "mmap+msync" && mode != "mmap+fsync" && mode != "pwrite") {
        fprintf(stderr, "mode must be mmap, mmap+msync, mmap+fsync or pwrite\n");
        exit(2);
    }
    int fd = open(file_name, O_RDWR);
    if (fd < 0) die("open");
    print_conditions(fd, mode.c_str());
    if (mode == "pwrite") {
        if (pwrite(fd, marker, marker_len, 0) != (ssize_t)marker_len) die("pwrite");
        if (pwrite(fd, marker, marker_len, second_offset) != (ssize_t)marker_len) die("pwrite");
        printf("written \"%s\" at 0 and %lld with pwrite(), no fsync()\n", marker, (long long)second_offset);
    } else {
        char* map = static_cast<char*>(mmap(nullptr, file_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        if (map == MAP_FAILED) die("mmap");
        memcpy(map, marker, marker_len);
        memcpy(map + second_offset, marker, marker_len);
        printf("written \"%s\" at 0 and %lld through MAP_SHARED\n", marker, (long long)second_offset);
        if (mode != "mmap") {
            bool use_msync = mode == "mmap+msync";
            auto start = std::chrono::steady_clock::now();
            int rc = use_msync ? msync(map, file_size, MS_SYNC) : fsync(fd);
            std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
            if (rc != 0) die(use_msync ? "msync" : "fsync");
            printf("synced: %s returned 0 after %.2f ms\n", use_msync ? "msync(MS_SYNC)" : "fsync()", took.count());
        }
    }
    fflush(stdout);
    for (;;) pause();
}

int main(int argc, char** argv)
{
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "prepare") prepare();
    else if (cmd == "check") check();
    else if (cmd == "write" && argc > 2) write_marker(argv[2]);
    else {
        fprintf(stderr, "usage: batch_writer prepare | write mmap|mmap+msync|mmap+fsync|pwrite | check\n");
        return 2;
    }
}
```

</details>

Script `crash_lab.sh` dưới đây chạy trên máy chủ và gây sự cố cho sáu kịch bản, lần lượt trong cùng một VM. Comment đầu script ghi dòng lệnh QEMU của VM và việc mỗi lệnh `vm.sh` làm, nên lab chạy lại được bằng công cụ VM khác.

Dòng lệnh đó quyết định phạm vi của lab. Đĩa ảo không có tùy chọn `cache=`, tức QEMU dùng cache writeback mặc định. Những gì guest đã gửi xuống đĩa ảo nằm trong page cache của máy chủ, và vẫn còn sau khi QEMU bị kill. "Máy chết" ở đây vì vậy là mất bộ nhớ của guest: page cache của nó và giao dịch journal đang mở. Lab không kiểm việc mất cache ghi của một ổ đĩa thật khi mất điện. Mọi kịch bản chỉ ghi đè block đã có. Ghi vào lỗ cần thêm metadata về extent, và trường hợp đó không được đo.

<details>
<summary>Code</summary>

```bash
#!/usr/bin/env bash
# Host side of the crash lab: runs the batch_writer scenarios in one VM, one after the other.
#   usage: crash_lab.sh [proc mmap msync fsync wait40 pwrite]   (default: all six, in this order)
# The VM is running and /srv/mmap in the guest holds batch_writer.cpp.
#
# The VM comes from vm.sh (a small qemu wrapper). "vm.sh start <vm> 2 2048" runs
#   qemu-system-x86_64 -name theory-<vm> -machine q35 -enable-kvm -cpu host -smp 2 -m 2048 \
#     -drive file=<vm>.qcow2,if=virtio,format=qcow2 \
#     -drive file=<cloud-init seed image>,if=virtio,format=raw,readonly=on \
#     -netdev user,id=n0,hostfwd=tcp:127.0.0.1:<ssh port>-:22 -device virtio-net-pci,netdev=n0 \
#     -display none -serial file:<vm>.serial.log -monitor unix:<vm>.mon,server=on,wait=off \
#     -pidfile <vm>.pid -daemonize
# <vm>.qcow2 is an overlay of an Ubuntu 24.04 cloud image. The disk has no cache= option, so QEMU
# uses its default writeback cache: what the guest wrote to its disk sits in the host page cache.
#   vm.sh ssh <vm> CMD        runs CMD as user lab in the guest over ssh, exit code passed through
#   vm.sh stop <vm> --keep    runs "sudo poweroff" in the guest, waits for qemu to exit, keeps <vm>.qcow2
#   vm.sh start, kept disk    runs the same qemu command on the kept <vm>.qcow2, waits for ssh and
#                             "systemctl is-system-running --wait"
# A machine crash is kill -9 of the qemu process: the guest loses its memory (page cache, running
# journal transaction) at once, then the kept disk boots again.
set -euo pipefail
export LC_ALL=C
vm=${VM:-mmap-fix-durable}
vm_sh="$HOME/.cache/theory-vm/vm.sh"
runs="$HOME/.cache/theory-vm/runs"

now() { date +%s.%N; }
since() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.2f", b - a }'; }

# Prints each line of a guest command with "$ ", then runs it in /srv/mmap; output follows.
guest() {
    sed 's/^/$ /' <<< "$1"
    "$vm_sh" ssh "$vm" "cd /srv/mmap || exit 1
$1"
}

boot_kept_disk() {
    local avail out
    avail=$(free -m | awk '/^Mem:/ { print $7 }')
    ((avail > 3072)) || { echo "host memory too low to boot" >&2; exit 1; }
    out=$("$vm_sh" start "$vm" 2 2048 2>&1) || { echo "$out" >&2; exit 1; }
    grep -o 'ready after.*' <<< "$out" | sed 's/^/host: VM /'
}

# kill -9 of this VM's qemu only: the pid comes from its pidfile and its cmdline must name its overlay.
crash_machine() {
    local pid
    pid=$(cat "$runs/$vm.pid")
    tr '\0' '\n' < "/proc/$pid/cmdline" | grep -qxF "file=$runs/$vm.qcow2,if=virtio,format=qcow2" \
        || { echo "pid $pid is not the qemu of $vm" >&2; exit 1; }
    kill -9 "$pid"
    t_kill=$(now)
    echo "host: kill -9 qemu $(since "$t_seen" "$t_kill") s after the writer's last line was seen on the host, $(since "$t_check" "$t_kill") s after the check started"
    while [[ -e /proc/$pid ]]; do sleep 0.1; done
    echo "host: qemu gone; booting the kept disk"
    boot_kept_disk
}

run_scenario() {
    local mode last delay title
    case "$1" in
        proc)   mode=mmap;       last=written; delay=0;  title="process crash: kill -9 the writer, read, sync, normal reboot, read" ;;
        mmap)   mode=mmap;       last=written; delay=2;  title="machine crash about 2 s after writing through the mapping, no msync()" ;;
        msync)  mode=mmap+msync; last=synced;  delay=2;  title="machine crash about 2 s after msync(MS_SYNC) returned" ;;
        fsync)  mode=mmap+fsync; last=synced;  delay=2;  title="machine crash about 2 s after fsync() returned" ;;
        wait40) mode=mmap;       last=written; delay=40; title="machine crash about 40 s after writing through the mapping, no msync()" ;;
        pwrite) mode=pwrite;     last=written; delay=2;  title="machine crash about 2 s after pwrite(), no fsync()" ;;
        *) echo "unknown scenario $1" >&2; exit 2 ;;
    esac
    echo "== $title"
    guest "./batch_writer prepare"
    guest "./batch_writer check"
    guest ": > writer.out; setsid ./batch_writer write $mode > writer.out 2>&1 < /dev/null &
until grep -q '^$last' writer.out; do sleep 0.01; done; cat writer.out"
    t_seen=$(now)

    if [[ $1 == proc ]]; then
        guest "kill -9 \$(pidof batch_writer) && sleep 0.2 && (pidof batch_writer || echo 'writer gone')"
        guest "./batch_writer check"
        guest "sync"
        guest "./batch_writer check"
        echo "host: normal reboot: vm.sh stop --keep (guest poweroff), then vm.sh start"
        "$vm_sh" stop "$vm" --keep 2>&1 | grep -E 'LAST RESORT|stopped' | sed 's/^vm.sh: /host: /'
        boot_kept_disk
    else
        echo "host: wait $delay s, then this check, then kill -9 of the qemu pid"
        sleep "$delay"
        t_check=$(now)
        guest "./batch_writer check"
        crash_machine
    fi
    guest "./batch_writer check"
    guest "sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'"
}

guest "g++ -std=c++17 -O2 -Wall -Wextra batch_writer.cpp -o batch_writer"
guest "sha256sum batch_writer.cpp batch_writer"
guest "findmnt -n -o SOURCE,FSTYPE,OPTIONS /"
guest "awk '\$2 == \"/\"' /etc/fstab"
guest "cat /sys/block/vda/queue/write_cache"
guest "sysctl vm.dirty_expire_centisecs vm.dirty_writeback_centisecs vm.dirty_background_ratio vm.dirty_ratio"
scenarios=("$@")
((${#scenarios[@]})) || scenarios=(proc mmap msync fsync wait40 pwrite)
for s in "${scenarios[@]}"; do run_scenario "$s"; done
```

</details>

Khối Output là một lần chạy `bash crash_lab.sh` trên máy chủ, không tham số, không cắt ghép. Lệnh chạy trong guest được in nguyên dòng, dòng do script in ở máy chủ mở bằng `# host:`, và đầu mỗi kịch bản mở bằng `# ---`. Boot id trong các dòng `check` nối thành một chuỗi: kịch bản sau bắt đầu ở lần boot mà kịch bản trước kết thúc.

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra batch_writer.cpp -o batch_writer
sha256sum batch_writer.cpp batch_writer
# -> 04c003cf7fa465ac041a3aabb652ec38c89c91ba770738f8402dd1222521e221  batch_writer.cpp
# -> fd0463528fb3a8ed6f2aeb1c3ec2cb9e333f65393c181a0bf7dce9f481fb5daf  batch_writer
findmnt -n -o SOURCE,FSTYPE,OPTIONS /
# -> /dev/vda1 ext4   rw,relatime,discard,errors=remount-ro,commit=30
awk '$2 == "/"' /etc/fstab
# -> LABEL=cloudimg-rootfs	/	 ext4	discard,commit=30,errors=remount-ro	0 1
cat /sys/block/vda/queue/write_cache
# -> write back
sysctl vm.dirty_expire_centisecs vm.dirty_writeback_centisecs vm.dirty_background_ratio vm.dirty_ratio
# -> vm.dirty_expire_centisecs = 3000
# -> vm.dirty_writeback_centisecs = 500
# -> vm.dirty_background_ratio = 10
# -> vm.dirty_ratio = 20
# --- process crash: kill -9 the writer, read, sync, normal reboot, read
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot eb72a15b | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write mmap > writer.out 2>&1 < /dev/null &
until grep -q '^written' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode mmap, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 through MAP_SHARED
kill -9 $(pidof batch_writer) && sleep 0.2 && (pidof batch_writer || echo 'writer gone')
# -> writer gone
./batch_writer check
# -> check: boot eb72a15b | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 2 writeback 0 | mtime updated 0.52 s ago
sync
./batch_writer check
# -> check: boot eb72a15b | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 0 writeback 0 | mtime updated 0.86 s ago
# host: normal reboot: vm.sh stop --keep (guest poweroff), then vm.sh start
# host: VM 'mmap-fix-durable' stopped
# host: VM ready after 8s
./batch_writer check
# -> check: boot 45a7b686 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 0 dirty 0 writeback 0 | mtime updated 9.85 s ago
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.219146] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.568904] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
# --- machine crash about 2 s after writing through the mapping, no msync()
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot 45a7b686 | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write mmap > writer.out 2>&1 < /dev/null &
until grep -q '^written' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode mmap, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 through MAP_SHARED
# host: wait 2 s, then this check, then kill -9 of the qemu pid
./batch_writer check
# -> check: boot 45a7b686 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 2 writeback 0 | mtime updated 2.18 s ago
# host: kill -9 qemu 2.17 s after the writer's last line was seen on the host, 0.17 s after the check started
# host: qemu gone; booting the kept disk
# host: VM ready after 8s
./batch_writer check
# -> check: boot 206097f2 | off 0 ".........." | off 524288 ".........." | pages cached 0 dirty 0 writeback 0 | mtime as prepared
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.282053] EXT4-fs (vda1): INFO: recovery required on readonly filesystem
# -> [    2.283414] EXT4-fs (vda1): write access will be enabled during recovery
# -> [    2.351659] EXT4-fs (vda1): recovery complete
# -> [    2.361237] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.780760] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
# --- machine crash about 2 s after msync(MS_SYNC) returned
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot 206097f2 | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write mmap+msync > writer.out 2>&1 < /dev/null &
until grep -q '^synced' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode mmap+msync, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 through MAP_SHARED
# -> synced: msync(MS_SYNC) returned 0 after 3.37 ms
# host: wait 2 s, then this check, then kill -9 of the qemu pid
./batch_writer check
# -> check: boot 206097f2 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 0 writeback 0 | mtime updated 2.18 s ago
# host: kill -9 qemu 2.17 s after the writer's last line was seen on the host, 0.16 s after the check started
# host: qemu gone; booting the kept disk
# host: VM ready after 7s
./batch_writer check
# -> check: boot bf7ab985 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 0 dirty 0 writeback 0 | mtime as prepared
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.278205] EXT4-fs (vda1): INFO: recovery required on readonly filesystem
# -> [    2.278788] EXT4-fs (vda1): write access will be enabled during recovery
# -> [    2.351330] EXT4-fs (vda1): recovery complete
# -> [    2.358106] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.762403] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
# --- machine crash about 2 s after fsync() returned
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot bf7ab985 | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write mmap+fsync > writer.out 2>&1 < /dev/null &
until grep -q '^synced' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode mmap+fsync, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 through MAP_SHARED
# -> synced: fsync() returned 0 after 10.21 ms
# host: wait 2 s, then this check, then kill -9 of the qemu pid
./batch_writer check
# -> check: boot bf7ab985 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 0 writeback 0 | mtime updated 2.18 s ago
# host: kill -9 qemu 2.17 s after the writer's last line was seen on the host, 0.16 s after the check started
# host: qemu gone; booting the kept disk
# host: VM ready after 7s
./batch_writer check
# -> check: boot 622b11b6 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 0 dirty 0 writeback 0 | mtime updated 10.46 s ago
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.249154] EXT4-fs (vda1): INFO: recovery required on readonly filesystem
# -> [    2.249826] EXT4-fs (vda1): write access will be enabled during recovery
# -> [    2.322601] EXT4-fs (vda1): recovery complete
# -> [    2.329548] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.715754] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
# --- machine crash about 40 s after writing through the mapping, no msync()
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot 622b11b6 | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write mmap > writer.out 2>&1 < /dev/null &
until grep -q '^written' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode mmap, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 through MAP_SHARED
# host: wait 40 s, then this check, then kill -9 of the qemu pid
./batch_writer check
# -> check: boot 622b11b6 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 0 writeback 0 | mtime updated 40.20 s ago
# host: kill -9 qemu 40.44 s after the writer's last line was seen on the host, 0.43 s after the check started
# host: qemu gone; booting the kept disk
# host: VM ready after 7s
./batch_writer check
# -> check: boot ac76fea3 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 0 dirty 0 writeback 0 | mtime updated 48.28 s ago
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.340336] EXT4-fs (vda1): INFO: recovery required on readonly filesystem
# -> [    2.341345] EXT4-fs (vda1): write access will be enabled during recovery
# -> [    2.351651] EXT4-fs (vda1): recovery complete
# -> [    2.356511] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.819099] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
# --- machine crash about 2 s after pwrite(), no fsync()
./batch_writer prepare
# -> fs ext4, report.csv 1048576 bytes, mode prepare, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> prepared: filled with '.', mtime set to 1767225600, fsync(file) and fsync(dir) returned 0
./batch_writer check
# -> check: boot ac76fea3 | off 0 ".........." | off 524288 ".........." | pages cached 256 dirty 0 writeback 0 | mtime as prepared
: > writer.out; setsid ./batch_writer write pwrite > writer.out 2>&1 < /dev/null &
until grep -q '^written' writer.out; do sleep 0.01; done; cat writer.out
# -> fs ext4, report.csv 1048576 bytes, mode pwrite, dirty_expire_centisecs 3000, dirty_writeback_centisecs 500
# -> written "BATCH-0042" at 0 and 524288 with pwrite(), no fsync()
# host: wait 2 s, then this check, then kill -9 of the qemu pid
./batch_writer check
# -> check: boot ac76fea3 | off 0 "BATCH-0042" | off 524288 "BATCH-0042" | pages cached 256 dirty 2 writeback 0 | mtime updated 2.19 s ago
# host: kill -9 qemu 2.17 s after the writer's last line was seen on the host, 0.17 s after the check started
# host: qemu gone; booting the kept disk
# host: VM ready after 7s
./batch_writer check
# -> check: boot c6d61a15 | off 0 ".........." | off 524288 ".........." | pages cached 0 dirty 0 writeback 0 | mtime as prepared
sudo dmesg | grep -E 'EXT4-fs \(vda1\)' || echo 'no EXT4-fs lines'
# -> [    2.264936] EXT4-fs (vda1): INFO: recovery required on readonly filesystem
# -> [    2.265520] EXT4-fs (vda1): write access will be enabled during recovery
# -> [    2.275375] EXT4-fs (vda1): recovery complete
# -> [    2.279805] EXT4-fs (vda1): mounted filesystem 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 ro with ordered data mode. Quota mode: none.
# -> [    2.713845] EXT4-fs (vda1): re-mounted 59134bd0-a76f-4ea0-8e4a-770b2e1eafc2 r/w.
```

</details>

Kết quả của sáu kịch bản:

<div align="center">

| Kịch bản | Page dirty lúc sự cố | Chuỗi sau khi boot lại | mtime sau khi boot lại |
|:---|---:|:---|:---|
| Process bị `kill -9`, rồi `sync` và reboot bình thường | 2 | Còn | Mới |
| Máy chết 2 giây sau khi ghi qua mapping | 2 | Mất | Cũ |
| Máy chết 2 giây sau khi `msync(MS_SYNC)` trả về | 0 | Còn | Cũ |
| Máy chết 2 giây sau khi `fsync()` trả về | 0 | Còn | Mới |
| Máy chết 40 giây sau khi ghi qua mapping | 0 | Còn | Mới |
| Máy chết 2 giây sau `pwrite()` không có `fsync()` | 2 | Mất | Cũ |

</div>

Hàng `msync(MS_SYNC)` là hàng bất ngờ: dữ liệu còn nhưng mtime mất. Lời giải nằm ở journal của ext4. ext4 gom thay đổi metadata, như mtime của inode, vào giao dịch journal đang mở. Giao dịch được commit, tức ghi trọn vào journal trên đĩa, khi có lời gọi chờ nó hay khi đồng hồ của nó hết hạn ([filesystem.md mục 8.1](../../filesystem/filesystem.md#81-transaction-trên-đĩa)). Sau sự cố, lần mount sau chỉ phát lại (replay) các giao dịch đã commit ([mục 8.2](../../filesystem/filesystem.md#82-replay-sau-sự-cố)).

`msync()` gọi `vfs_fsync_range()` với datasync bằng 1 (mục 4.3). Với datasync, `ext4_sync_file()` chỉ chờ giao dịch ghi trong `i_datasync_tid`, còn `fsync()` chờ giao dịch ghi trong `i_sync_tid` ([fsync.c dòng 95-115](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L95-L115)). Khi thay đổi của inode chỉ là mtime, ext4 cập nhật `i_sync_tid` mà không cập nhật `i_datasync_tid`. Lúc ghi inode vào giao dịch, `ext4_do_update_inode()` chỉ cập nhật `i_datasync_tid` khi kích thước trên đĩa `i_disksize` đổi ([inode.c dòng 5071-5072](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5071-L5072) và [dòng 5110](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5110), [ext4_jbd2.h dòng 438-449](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4_jbd2.h#L438-L449)). Các đường cấp block mới cũng cập nhật nó, nhưng lab chỉ ghi đè block đã có. mtime mới vì vậy nằm trong giao dịch journal chưa commit.

Đồng hồ của giao dịch hết hạn sau `j_commit_interval` kể từ lúc giao dịch bắt đầu ([transaction.c dòng 109](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c#L109)). Đầu Output cho thấy `/` của VM mount với `commit=30`, do `/etc/fstab` của cloud image đặt, nên khoảng đó là 30 giây ([super.c dòng 2231-2241](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L2231-L2241)). Không có tùy chọn này, ext4 dùng 5 giây, giá trị `JBD2_DEFAULT_MAX_COMMIT_AGE` ([jbd2.h dòng 48](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L48), [super.c dòng 5242](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5242)). Máy chết 2 giây sau `msync()`, trước khi giao dịch commit, nên lần boot sau thấy mtime cũ. Ở kịch bản 40 giây, giao dịch đã commit trước sự cố, nên mtime mới còn.

Cả sáu kịch bản được chạy liền ba lượt, mỗi lượt là một lần gọi `crash_lab.sh`, và Output ở trên là lượt đầu. Mọi cột của bảng giống nhau ở cả ba lượt. Chúng cũng giống các lần chạy riêng từng kịch bản trước đó, nên tổng cộng `msync(MS_SYNC)` chạy 13 lần, `fsync()` 6 lần, mỗi kịch bản còn lại 9 lần. Cột page dirty chỉ khác ở một lần chạy riêng của kịch bản đầu: writeback nền đã ghi hai page xuống đĩa trước khi process bị kill. Sau mỗi lần kill QEMU, dmesg của lần boot sau có dòng `recovery complete`, còn sau reboot bình thường thì không.

> Dữ liệu ghi qua mapping chỉ an toàn trước sự cố máy sau khi `msync(MS_SYNC)` trả 0. Cần cả mtime hay metadata khác thì gọi `fsync()`.

### 4.5. Nhất quán với `read()` và `write()`

`read()`, `write()` và mapping `MAP_SHARED` của cùng một file nhìn vào cùng page cache, nên luôn thấy dữ liệu của nhau mà không cần `msync()`. `O_DIRECT` đi vòng qua page cache, và kernel giữ nhất quán bằng cách ghi hay bỏ page cache trước mỗi lần I/O trực tiếp.

Chương trình dưới đây có hai process. Process A map `scan.log` 4096 byte. Process B tự mở file, làm đúng một `pread()` hay `pwrite()`, thường hoặc với `O_DIRECT`, rồi thoát. Mỗi hàng in byte bên đọc thấy, trạng thái page trong cache trước và sau B, số KiB ghi xuống đĩa trong lúc B chạy, và PTE của A có mặt hay không (`pte`). Ở cột `cache`, chữ số đầu là có trong cache, chữ số sau là dirty. Với các hàng A đọc sau B, cột cuối là số minor fault, số major fault và PTE sau lần đọc.

<details>
<summary>Code</summary>

```cpp
// Shows what two processes see when one uses a mapping and the other read()/write(), buffered or O_DIRECT. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra coherence.cpp -o coherence && ./coherence
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

constexpr size_t page_size = 4096;
static const char* path = "/srv/mmap/scan.log";

enum class b_op { pread, pwrite, direct_read, direct_write };

// Process B: a separate process that opens the file itself and returns the first 2 bytes it read.
static void run_b(b_op op, const char* text, char* seen)
{
    int link[2];
    if (pipe(link) != 0) { perror("pipe"); exit(1); }
    pid_t pid = fork();
    if (pid == 0) {
        int flags = (op == b_op::pread || op == b_op::direct_read) ? O_RDONLY : O_WRONLY;
        if (op == b_op::direct_read || op == b_op::direct_write) flags |= O_DIRECT;
        int fd = open(path, flags);
        char* buf = static_cast<char*>(aligned_alloc(page_size, page_size));
        memset(buf, '.', page_size);
        ssize_t n = -1;
        if (op == b_op::pread) n = pread(fd, buf, 2, 0);
        if (op == b_op::direct_read) n = pread(fd, buf, page_size, 0);
        if (op == b_op::pwrite) n = pwrite(fd, text, 2, 0);
        if (op == b_op::direct_write) { memcpy(buf, text, 2); n = pwrite(fd, buf, page_size, 0); }
        char reply[3] = "--";
        if (n < 0) memcpy(reply, "er", 2);
        else if (op == b_op::pread || op == b_op::direct_read) memcpy(reply, buf, 2);
        if (write(link[1], reply, 2) != 2) _exit(1);
        _exit(0);
    }
    close(link[1]);
    if (read(link[0], seen, 2) != 2) memcpy(seen, "??", 2);
    seen[2] = '\0';
    close(link[0]);
    waitpid(pid, nullptr, 0);
}

// Page-cache state of the file's only page: 10 * cached + dirty, so 11 = cached and dirty.
static long cached_dirty(int fd)
{
    cachestat_range range{0, page_size};
    cachestat cs{};
    if (syscall(451, fd, &range, &cs, 0) != 0) return -1;
    return (long)(10 * cs.nr_cache + cs.nr_dirty);
}

static long vda_write_kib()
{
    FILE* f = fopen("/sys/block/vda/stat", "r");
    long field[7] = {};
    for (int i = 0; f && i < 7; ++i)
        if (fscanf(f, "%ld", &field[i]) != 1) break;
    if (f) fclose(f);
    return field[6] * 512 / 1024;
}

static int present(const void* addr)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    uint64_t entry = 0;
    if (pread(fd, &entry, sizeof(entry), (off_t)((uintptr_t)addr / page_size * sizeof(entry))) != sizeof(entry))
        entry = 0;
    close(fd);
    return (int)(entry >> 63);
}

static rusage usage_now()
{
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage;
}

struct a_read { char seen[3]; long minor, major; int present_after; };

static a_read read_a(const char* map)
{
    a_read r{};
    rusage before = usage_now();
    memcpy(r.seen, map, 2);
    rusage after = usage_now();
    r.minor = after.ru_minflt - before.ru_minflt;
    r.major = after.ru_majflt - before.ru_majflt;
    r.present_after = present(map);
    return r;
}

static void print_row(const char* label, const char* reader, const char* seen, long dirty0, long dirty1,
                      long kib, int pte0, int pte1, const a_read* ar)
{
    printf("%-46s %-2s sees %-3s %02ld/%02ld  %5ld  %d/%d", label, reader, seen, dirty0, dirty1, kib, pte0, pte1);
    if (ar) printf("  %ld/%ld/%d", ar->minor, ar->major, ar->present_after);
    printf("\n");
}

int main()
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    char page[page_size];
    memset(page, '.', sizeof(page));
    memcpy(page, "v1", 2);
    if (pwrite(fd, page, sizeof(page), 0) != (ssize_t)sizeof(page)) { perror("pwrite"); return 1; }
    fsync(fd);
    struct statfs fs{};
    fstatfs(fd, &fs);
    printf("%s: %s, %zu bytes, starts with \"v1\"; A = this process, B = a forked child with its own fd\n",
           path, fs.f_type == 0xEF53 ? "ext4" : "other", page_size);
    printf("columns: cache = cachestat of the page before/after B (first digit nr_cache, second nr_dirty),\n"
           "         KiB = vda writes during B, pte = A's pagemap present bit before/after B,\n"
           "         A read = minflt/majflt/present bit for A's load after B\n");
    printf("%-46s %-12s %-5s %5s  %-5s %s\n", "row", "reader", "cache", "KiB", "pte", "A read");

    char* shared = static_cast<char*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    char seen[3];

    memcpy(shared, "v2", 2);
    long d0 = cached_dirty(fd), k0 = vda_write_kib(); int p0 = present(shared);
    run_b(b_op::pread, nullptr, seen);
    print_row("1 A stores v2 in MAP_SHARED; B pread()", "B", seen, d0, cached_dirty(fd), vda_write_kib() - k0, p0, present(shared), nullptr);

    fsync(fd);
    d0 = cached_dirty(fd); k0 = vda_write_kib(); p0 = present(shared);
    run_b(b_op::pwrite, "v3", seen);
    long d1 = cached_dirty(fd), k1 = vda_write_kib() - k0; int p1 = present(shared);
    a_read ar = read_a(shared);
    print_row("2 B pwrite() v3; A loads from MAP_SHARED", "A", ar.seen, d0, d1, k1, p0, p1, &ar);

    fsync(fd);
    memcpy(shared, "v4", 2);
    d0 = cached_dirty(fd); k0 = vda_write_kib(); p0 = present(shared);
    run_b(b_op::direct_read, nullptr, seen);
    print_row("3 A stores v4 in MAP_SHARED; B O_DIRECT read", "B", seen, d0, cached_dirty(fd), vda_write_kib() - k0, p0, present(shared), nullptr);

    fsync(fd);
    d0 = cached_dirty(fd); k0 = vda_write_kib(); p0 = present(shared);
    run_b(b_op::direct_write, "v5", seen);
    d1 = cached_dirty(fd); k1 = vda_write_kib() - k0; p1 = present(shared);
    ar = read_a(shared);
    print_row("4 B O_DIRECT write v5; A loads from MAP_SHARED", "A", ar.seen, d0, d1, k1, p0, p1, &ar);

    char* priv = static_cast<char*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0));
    volatile char touch = priv[0];
    (void)touch;
    fsync(fd);
    d0 = cached_dirty(fd); k0 = vda_write_kib(); p0 = present(priv);
    run_b(b_op::pwrite, "v6", seen);
    d1 = cached_dirty(fd); k1 = vda_write_kib() - k0; p1 = present(priv);
    ar = read_a(priv);
    print_row("5 A MAP_PRIVATE only read; B pwrite() v6", "A", ar.seen, d0, d1, k1, p0, p1, &ar);

    memcpy(priv, "p7", 2);
    fsync(fd);
    d0 = cached_dirty(fd); k0 = vda_write_kib(); p0 = present(priv);
    run_b(b_op::pwrite, "v7", seen);
    d1 = cached_dirty(fd); k1 = vda_write_kib() - k0; p1 = present(priv);
    ar = read_a(priv);
    print_row("6 A MAP_PRIVATE stored p7; B pwrite() v7", "A", ar.seen, d0, d1, k1, p0, p1, &ar);
    a_read other = read_a(shared);
    printf("  same moment, A's MAP_SHARED mapping of the page sees %s\n", other.seen);

    munmap(priv, page_size);
    munmap(shared, page_size);
    close(fd);
    unlink(path);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra coherence.cpp -o coherence && ./coherence
# -> /srv/mmap/scan.log: ext4, 4096 bytes, starts with "v1"; A = this process, B = a forked child with its own fd
# -> columns: cache = cachestat of the page before/after B (first digit nr_cache, second nr_dirty),
# ->          KiB = vda writes during B, pte = A's pagemap present bit before/after B,
# ->          A read = minflt/majflt/present bit for A's load after B
# -> row                                            reader       cache   KiB  pte   A read
# -> 1 A stores v2 in MAP_SHARED; B pread()         B  sees v2  11/11      0  1/1
# -> 2 B pwrite() v3; A loads from MAP_SHARED       A  sees v3  10/11      0  1/1  0/0/1
# -> 3 A stores v4 in MAP_SHARED; B O_DIRECT read   B  sees v4  11/10      4  1/1
# -> 4 B O_DIRECT write v5; A loads from MAP_SHARED A  sees v5  10/00      4  1/0  0/1/1
# -> 5 A MAP_PRIVATE only read; B pwrite() v6       A  sees v6  10/11      0  1/1  0/0/1
# -> 6 A MAP_PRIVATE stored p7; B pwrite() v7       A  sees p7  10/11      0  1/1  0/0/1
# ->   same moment, A's MAP_SHARED mapping of the page sees v7
```

</details>

Từng hàng:

1. **A ghi `v2` qua mapping, B `pread()`**: B thấy `v2`. `read()` chép từ chính folio mà PTE của A trỏ vào. Không có I/O, page vẫn dirty.
2. **B `pwrite()` `v3`, A đọc qua mapping**: A thấy `v3` mà không có fault nào.
3. **A ghi `v4`, B đọc `O_DIRECT`**: B thấy `v4`, và đĩa nhận 4 KiB trong lúc B chạy. Trước khi đọc trực tiếp, `iomap_dio_rw()` gọi `kiocb_write_and_wait()` để ghi page dirty của dải xuống đĩa ([direct-io.c dòng 592](https://github.com/torvalds/linux/blob/v6.8/fs/iomap/direct-io.c#L592), [filemap.c dòng 2677-2690](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2677-L2690)). PTE của A vẫn còn.
4. **B ghi `v5` bằng `O_DIRECT`, A đọc qua mapping**: A thấy `v5`. Page bị bỏ khỏi cache và PTE của A bị gỡ. Lần đọc sau của A là một major fault, đọc page mới từ đĩa. Trước khi ghi trực tiếp, `kiocb_invalidate_pages()` ghi page dirty rồi gọi `invalidate_inode_pages2_range()`, hàm gỡ mapping của page và bỏ page khỏi cache ([direct-io.c dòng 638](https://github.com/torvalds/linux/blob/v6.8/fs/iomap/direct-io.c#L638), [filemap.c dòng 2693-2717](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2693-L2717)).
5. **A có mapping `MAP_PRIVATE` chỉ đọc, B `pwrite()` `v6`**: A thấy `v6`. Mapping private chưa bị ghi vẫn trỏ vào page cache (mục 5.2).
6. **A đã ghi `p7` vào mapping `MAP_PRIVATE`, B `pwrite()` `v7`**: mapping private của A vẫn thấy `p7`, còn mapping `MAP_SHARED` của A thấy `v7`. Page private đã là bản chép riêng.

Yêu cầu căn chỉnh của `O_DIRECT` có ở [block_device.md mục 5](../../filesystem/block_device/block_device.md#5-căn-chỉnh-theo-sector).

### 4.6. Lỗi I/O khi writeback

Writeback có thể gặp lỗi I/O, ví dụ khi USB bị rút lúc kernel đang ghi page dirty xuống. Lúc đó process không ở trong lời gọi hệ thống nào để nhận lỗi. Kernel ghi lỗi vào `address_space` của file, rồi trả nó cho lời gọi đồng bộ đến sau. Mỗi file mở nhận lỗi đó nhiều nhất một lần.

Chương trình dưới đây dựng lỗi bằng device-mapper, tầng của kernel ghép thiết bị khối ảo theo một bảng. `usb/report.csv` 1 MiB nằm trên ext4, ext4 nằm trên thiết bị `usbdisk` kiểu `linear` trỏ tới một loop device. Chương trình tìm vùng block của file bằng `FS_IOC_FIEMAP`, rồi nạp bảng mới: vùng đó thành target `error`, phần còn lại vẫn `linear`. Mọi lần ghi dữ liệu của file vì vậy lỗi, còn metadata và journal vẫn ghi được. Chương trình map file `MAP_SHARED` qua một lần `open()` riêng, ghi `BATCH-0042` vào page 0 và 128, rồi gọi `sync_file_range()` để writeback chạy. Sau đó nó gọi `fsync()` và `msync(MS_SYNC)` trên ba file mở khác nhau. `fd_before` mở trước khi ghi. `fd_unseen` mở sau khi writeback lỗi, trước lời gọi đồng bộ đầu tiên. `fd_seen` mở sau lời gọi đó.

<details>
<summary>Code</summary>

```cpp
// Writeback of two pages dirtied through MAP_SHARED fails (dm "error" over the file's blocks): who gets EIO, and what is left of the data. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra writeback_error.cpp -o writeback_error, then the device setup and the run of the Output block
#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/mman.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static const size_t page = 4096;
static const size_t file_size = 1 << 20;
static const size_t pages_written[] = {0, 128};
static const char batch[] = "BATCH-0042";

static void die(const char *what)
{
    perror(what);
    exit(1);
}

static struct cachestat file_cache(int fd)
{
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return cs;
}

static void print_cache(const char *when, int fd)
{
    struct cachestat cs = file_cache(fd);
    printf("cachestat %-28s cached %3llu dirty %llu writeback %llu\n", when,
           (unsigned long long)cs.nr_cache, (unsigned long long)cs.nr_dirty,
           (unsigned long long)cs.nr_writeback);
}

static std::string result(long rc, int err)
{
    if (rc >= 0) return "returns " + std::to_string(rc);
    return std::string("returns -1, errno ") + (err == EIO ? "EIO" : strerror(err));
}

static void row(const char *action, long rc, int err)
{
    printf("%-34s %s\n", action, result(rc, err).c_str());
}

static void shell(const char *command)
{
    fflush(stdout);
    if (system(command) != 0) {
        fprintf(stderr, "failed: %s\n", command);
        exit(1);
    }
}

static void load_table(const char *device, const std::string &table)
{
    std::string reload = std::string("dmsetup reload ") + device;
    fflush(stdout);
    FILE *pipe = popen(reload.c_str(), "w");
    if (!pipe) die("popen");
    fputs(table.c_str(), pipe);
    if (pclose(pipe) != 0) die("dmsetup reload");
    shell((std::string("dmsetup resume ") + device + " && udevadm settle").c_str());
}

static std::string read_text(int fd, size_t index)
{
    char text[sizeof batch] = {};
    ssize_t got = pread(fd, text, sizeof batch - 1, (off_t)(index * page));
    if (got < 0) return result(-1, errno);
    return std::string("\"") + text + "\"";
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: writeback_error DM_NAME FILE (as root)\n");
        return 2;
    }
    const char *device = argv[1];
    const char *path = argv[2];

    // 1. report.csv: 1 MiB of '.', fsync()ed, so its blocks are allocated and its pages clean.
    int fd_before = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd_before < 0) die("open");
    static char dots[file_size];
    memset(dots, '.', sizeof dots);
    if (write(fd_before, dots, sizeof dots) != (ssize_t)sizeof dots) die("write");
    if (fsync(fd_before) != 0) die("fsync");
    struct statfs fs;
    fstatfs(fd_before, &fs);
    printf("%s: %zu bytes of '.', fsync()ed; fs type 0x%lx (%s), block size %ld\n", path, file_size,
           (long)fs.f_type, fs.f_type == 0xEF53 ? "ext4" : "other", (long)fs.f_bsize);

    // The file's extents, in bytes of the dm device.
    alignas(struct fiemap) static char space[sizeof(struct fiemap) + 8 * sizeof(struct fiemap_extent)];
    struct fiemap *extents = (struct fiemap *)space;
    extents->fm_length = FIEMAP_MAX_OFFSET;
    extents->fm_flags = FIEMAP_FLAG_SYNC;
    extents->fm_extent_count = 8;
    if (ioctl(fd_before, FS_IOC_FIEMAP, extents) != 0) die("FIEMAP");

    // 2. New table: the current linear mapping, with "error" over the file's extents only.
    std::string current;
    {
        std::string command = std::string("dmsetup table ") + device;
        FILE *pipe = popen(command.c_str(), "r");
        char line[256];
        while (pipe && fgets(line, sizeof line, pipe)) current += line;
        if (!pipe || pclose(pipe) != 0) die("dmsetup table");
    }
    unsigned long long start, length, offset;
    char target[16], backing[64];
    if (sscanf(current.c_str(), "%llu %llu %15s %63s %llu", &start, &length, target, backing, &offset) != 5 ||
        strcmp(target, "linear") != 0 || start != 0 || offset != 0) {
        fprintf(stderr, "expected one linear segment, got: %s", current.c_str());
        return 1;
    }
    std::string table;
    unsigned long long at = 0;
    for (unsigned i = 0; i < extents->fm_mapped_extents; i++) {
        const struct fiemap_extent &e = extents->fm_extents[i];
        unsigned long long first = e.fe_physical / 512, count = e.fe_length / 512;
        printf("extent %u: file offset %llu, device byte %llu (block %llu, sector %llu), %llu bytes\n", i,
               (unsigned long long)e.fe_logical, (unsigned long long)e.fe_physical,
               (unsigned long long)(e.fe_physical / fs.f_bsize), first, (unsigned long long)e.fe_length);
        if (first > at) table += std::to_string(at) + " " + std::to_string(first - at) + " linear " + backing + " " + std::to_string(at) + "\n";
        table += std::to_string(first) + " " + std::to_string(count) + " error\n";
        at = first + count;
    }
    if (at < length) table += std::to_string(at) + " " + std::to_string(length - at) + " linear " + backing + " " + std::to_string(at) + "\n";

    printf("table now:\n  %s", current.c_str());
    load_table(device, table);
    printf("table loaded (only the file's data blocks fail):\n");
    for (size_t pos = 0; pos < table.size();) {
        size_t end = table.find('\n', pos);
        printf("  %s\n", table.substr(pos, end - pos).c_str());
        pos = end + 1;
    }

    // 3. The mapping, from its own open(); the vma keeps that struct file after close().
    int fd_map = open(path, O_RDWR);
    if (fd_map < 0) die("open");
    char *map = (char *)mmap(nullptr, file_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_map, 0);
    if (map == MAP_FAILED) die("mmap");
    close(fd_map);
    for (size_t index : pages_written) memcpy(map + index * page, batch, sizeof batch - 1);
    printf("wrote \"%s\" through the mapping into pages %zu and %zu\n", batch, pages_written[0], pages_written[1]);
    print_cache("after the stores", fd_before);

    // 4. Start writeback without reporting errors, then wait until no page is under writeback.
    shell("dmesg -C");
    errno = 0;
    long rc = sync_file_range(fd_before, 0, 0, SYNC_FILE_RANGE_WRITE);
    row("sync_file_range(WRITE)", rc, errno);
    for (int i = 0; i < 5000; i++) {
        struct cachestat cs = file_cache(fd_before);
        if (cs.nr_writeback == 0 && cs.nr_dirty == 0) break;
        usleep(1000);
    }
    print_cache("after writeback ended", fd_before);

    // 5. Who reports the error.
    int fd_unseen = open(path, O_RDONLY);
    if (fd_unseen < 0) die("open");
    printf("fd_before: opened before the stores; fd_unseen: opened now, error not yet reported\n\n");
    printf("%-34s %s\n", "call", "result");
    errno = 0;
    rc = fsync(fd_unseen);
    row("fsync(fd_unseen)", rc, errno);
    int fd_seen = open(path, O_RDONLY);
    if (fd_seen < 0) die("open");
    errno = 0;
    rc = msync(map, file_size, MS_SYNC);
    row("msync(MS_SYNC)", rc, errno);
    errno = 0;
    rc = msync(map, file_size, MS_SYNC);
    row("msync(MS_SYNC) again", rc, errno);
    errno = 0;
    rc = fsync(fd_before);
    row("fsync(fd_before)", rc, errno);
    errno = 0;
    rc = fsync(fd_before);
    row("fsync(fd_before) again", rc, errno);
    errno = 0;
    rc = fsync(fd_seen);
    row("fsync(fd_seen), opened after 1st", rc, errno);
    print_cache("after the calls", fd_before);
    for (size_t index : pages_written) {
        printf("page %3zu: mapping \"%.*s\", pread %s\n", index, (int)sizeof batch - 1, map + index * page,
               read_text(fd_before, index).c_str());
    }

    // 6. What the data is worth once the cached copy is gone.
    munmap(map, file_size);
    printf("\nmunmap() done\n");
    rc = posix_fadvise(fd_before, 0, 0, POSIX_FADV_DONTNEED);
    printf("posix_fadvise(DONTNEED) returns %ld\n", rc);
    print_cache("after DONTNEED", fd_before);
    for (size_t index : pages_written) printf("page %3zu: pread %s\n", index, read_text(fd_before, index).c_str());
    load_table(device, current);
    printf("table restored: %s", current.c_str());
    rc = posix_fadvise(fd_before, 0, 0, POSIX_FADV_DONTNEED);
    printf("posix_fadvise(DONTNEED) returns %ld\n", rc);
    print_cache("after DONTNEED", fd_before);
    for (size_t index : pages_written) printf("page %3zu: pread %s\n", index, read_text(fd_before, index).c_str());

    // 7. Kernel log since writeback started, and the mount afterwards.
    printf("\nkernel log since sync_file_range():\n");
    shell("dmesg --notime | sed 's/^/  /'");
    std::string mount = std::string("findmnt -no FSTYPE,OPTIONS -S /dev/mapper/") + device + " | sed 's/^/mount now: /'";
    shell(mount.c_str());
    close(fd_unseen);
    close(fd_seen);
    close(fd_before);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra writeback_error.cpp -o writeback_error
truncate -s 64M usb.img
LOOP=$(sudo losetup --find --show usb.img)
sudo dmsetup create usbdisk --table "0 131072 linear $LOOP 0"
sudo mkfs.ext4 -q -b 4096 /dev/mapper/usbdisk
sudo mkdir -p usb && sudo mount /dev/mapper/usbdisk usb
findmnt -no FSTYPE,OPTIONS usb
# -> ext4   rw,relatime
sudo ./writeback_error usbdisk usb/report.csv
# -> usb/report.csv: 1048576 bytes of '.', fsync()ed; fs type 0xef53 (ext4), block size 4096
# -> extent 0: file offset 0, device byte 8458240 (block 2065, sector 16520), 1048576 bytes
# -> table now:
# ->   0 131072 linear 7:0 0
# -> table loaded (only the file's data blocks fail):
# ->   0 16520 linear 7:0 0
# ->   16520 2048 error
# ->   18568 112504 linear 7:0 18568
# -> wrote "BATCH-0042" through the mapping into pages 0 and 128
# -> cachestat after the stores             cached 256 dirty 2 writeback 0
# -> sync_file_range(WRITE)             returns 0
# -> cachestat after writeback ended        cached 256 dirty 0 writeback 0
# -> fd_before: opened before the stores; fd_unseen: opened now, error not yet reported
# ->
# -> call                               result
# -> fsync(fd_unseen)                   returns -1, errno EIO
# -> msync(MS_SYNC)                     returns -1, errno EIO
# -> msync(MS_SYNC) again               returns 0
# -> fsync(fd_before)                   returns -1, errno EIO
# -> fsync(fd_before) again             returns 0
# -> fsync(fd_seen), opened after 1st   returns 0
# -> cachestat after the calls              cached 256 dirty 0 writeback 0
# -> page   0: mapping "BATCH-0042", pread "BATCH-0042"
# -> page 128: mapping "BATCH-0042", pread "BATCH-0042"
# ->
# -> munmap() done
# -> posix_fadvise(DONTNEED) returns 0
# -> cachestat after DONTNEED               cached   0 dirty 0 writeback 0
# -> page   0: pread returns -1, errno EIO
# -> page 128: pread returns -1, errno EIO
# -> table restored: 0 131072 linear 7:0 0
# -> posix_fadvise(DONTNEED) returns 0
# -> cachestat after DONTNEED               cached   0 dirty 0 writeback 0
# -> page   0: pread ".........."
# -> page 128: pread ".........."
# ->
# -> kernel log since sync_file_range():
# ->   EXT4-fs warning (device dm-0): ext4_end_bio:353: I/O error 10 writing to inode 12 starting block 2065)
# ->   Buffer I/O error on device dm-0, logical block 2065
# ->   EXT4-fs warning (device dm-0): ext4_end_bio:353: I/O error 10 writing to inode 12 starting block 2193)
# ->   Buffer I/O error on device dm-0, logical block 2193
# -> mount now: ext4   rw,relatime
sudo umount usb; sudo dmsetup remove usbdisk; sudo losetup -d $LOOP; rm usb.img
```

</details>

Kết quả theo từng bước:

- **Page sạch sau lần ghi lỗi.** Trước khi gửi page xuống, ext4 gọi `folio_clear_dirty_for_io()` (mục 4.1). Bio tới vùng `error` kết thúc với lỗi 10, tức `BLK_STS_IOERR` ([blk_types.h dòng 109](https://github.com/torvalds/linux/blob/v6.8/include/linux/blk_types.h#L109)). `ext4_end_bio()` in dòng cảnh báo và gọi `mapping_set_error()` ([page-io.c dòng 340-349](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/page-io.c#L340-L349)). Không bước nào đánh dấu dirty lại page, nên `cachestat()` báo `dirty 0`: byte mới chỉ còn trong RAM. Số 353 trong dòng log là số dòng của lời gọi `ext4_warning()` trong kernel Ubuntu của VM ([page-io.c dòng 353](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/ext4/page-io.c?h=Ubuntu-6.8.0-147.147#n353)). Ở v6.8 lời gọi đó nằm ở dòng 343.
- **Lỗi được ghi vào errseq.** `mapping_set_error()` ghi lỗi vào `mapping->wb_err` ([pagemap.h dòng 226-243](https://github.com/torvalds/linux/blob/v6.8/include/linux/pagemap.h#L226-L243)). Đó là một giá trị errseq: mã lỗi, một bộ đếm, và cờ `SEEN` báo đã có ai đọc lỗi ([errseq.c dòng 8-43](https://github.com/torvalds/linux/blob/v6.8/lib/errseq.c#L8-L43)). Mỗi file mở giữ một bản chụp `f_wb_err`, lấy lúc `open()` ([open.c dòng 912](https://github.com/torvalds/linux/blob/v6.8/fs/open.c#L912)). Khi lỗi hiện tại chưa ai đọc, bản chụp là 0 ([errseq.c dòng 123-131](https://github.com/torvalds/linux/blob/v6.8/lib/errseq.c#L123-L131)).
- **Lời gọi đầu tiên trên mỗi file mở trả `EIO`.** Cuối `ext4_sync_file()`, `file_check_and_advance_wb_err()` so bản chụp của file với giá trị hiện tại ([filemap.c dòng 726-751](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L726-L751)). Khác nhau thì nó trả lỗi, bật `SEEN`, và dời bản chụp tới giá trị hiện tại ([errseq.c dòng 175-206](https://github.com/torvalds/linux/blob/v6.8/lib/errseq.c#L175-L206)). `fsync(fd_unseen)` vì vậy trả `EIO`, dù file được mở sau khi writeback lỗi. `msync(MS_SYNC)` gọi `vfs_fsync_range()` trên file của VMA ([msync.c dòng 87-97](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c#L87-L97)), tức file mở riêng của mapping, nên cũng trả `EIO` một lần. `fd_before` cũng vậy.
- **Lời gọi sau đó trả 0.** Lần gọi thứ hai trên cùng file mở thấy bản chụp đã bằng giá trị hiện tại. `fd_seen` mở khi cờ `SEEN` đã bật, nên bản chụp của nó bằng giá trị hiện tại ngay từ đầu. Lệnh flush mà `ext4_sync_file()` gửi xuống chỉ tới hai đoạn `linear`, vì device-mapper bỏ qua target không nhận flush như `error` ([dm.c dòng 1564-1565](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c#L1564-L1565)). `EIO` trong bảng vì vậy chỉ đến từ errseq.
- **Dữ liệu mất hẳn.** Khi page còn trong cache, mapping và `pread()` đều đọc ra `BATCH-0042`. Sau `munmap()` và `POSIX_FADV_DONTNEED`, page sạch bị bỏ khỏi cache (mục 8.3), nên `pread()` phải đọc block từ thiết bị và nhận `EIO`. Khi bảng trở lại `linear`, file đọc ra `..........`, nội dung trước khi ghi. Ba trong sáu lời gọi đồng bộ trả 0, mà lần ghi vẫn mất.
- **Filesystem không đổi.** Lỗi ghi block dữ liệu chỉ là một cảnh báo của ext4. Filesystem vẫn mount `rw`.

> Sau khi writeback lỗi, page trở lại sạch và dữ liệu mới chỉ còn trong RAM, tới khi page bị bỏ khỏi cache. Mỗi file mở chỉ nhận `EIO` ở lời gọi `msync()` hay `fsync()` đầu tiên. Chương trình phải kiểm giá trị trả về của mọi lời gọi đồng bộ, và coi `EIO` là lần ghi đã mất: gọi lại lần nữa trả 0 mà không ghi gì.

## 5. `MAP_PRIVATE` và copy-on-write

Mapping `MAP_PRIVATE` của file cho đọc thẳng từ page cache, và chép page thành bản riêng ở lần ghi đầu tiên vào page đó. Bản chép là page anonymous của process. File không bao giờ nhận các lần ghi này. Loader của Linux map phần `.data` của file thực thi theo cách này ([virtual_memory.md mục 3](../virtual_memory/virtual_memory.md#3-mapping-của-file-thực-thi)). Copy-on-write khi `fork()` là cùng cơ chế áp lên page anonymous ([paging.md mục 5](../paging/paging.md#5-copy-on-write-khi-fork)).

### 5.1. Fault đọc và fault ghi

PTE của mapping private không bao giờ có quyền ghi khi trỏ vào page của page cache. Quyền ghi chỉ có sau khi page đã được chép. Có hai đường chép, tùy page đã có PTE hay chưa:

<div align="center">

| Trạng thái trước lần ghi | Hàm | Việc làm |
|:---|:---|:---|
| Chưa có PTE | `do_cow_fault()` | Cấp folio mới, đọc page của file qua `.fault`, chép sang, map bản chép |
| PTE chỉ đọc trỏ vào page cache | `do_wp_page()` rồi `wp_page_copy()` | Chép page, đổi PTE sang bản chép có quyền ghi và bit dirty |

</div>

Nguồn: [memory.c dòng 4770-4806](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4770-L4806) cho `do_cow_fault()`, [dòng 3496-3526](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3496-L3526) cho nhánh private của `do_wp_page()`. Page của page cache không thuộc riêng process nào, nên `do_wp_page()` không bao giờ dùng lại nó mà luôn chép. `wp_page_copy()` chuyển một page từ bộ đếm page file sang bộ đếm page anonymous của process ([dòng 3178-3179](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3178-L3179)), và map bản chép như page anonymous ([dòng 3194-3205](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3194-L3205)).

Chương trình dưới đây map `scan.log` 4 page, nội dung `ABCD` (mỗi page một chữ), với `MAP_PRIVATE | PROT_READ | PROT_WRITE`. Mỗi bước đọc hay ghi một page rồi in một hàng. Cột `PTE` lấy từ `/proc/self/pagemap` cho mỗi page: `-` là chưa có PTE, `F` là PTE trỏ vào page của page cache (bit 61), `A` là PTE trỏ vào page anonymous. Cột `seen` là byte đầu mỗi page đọc được qua mapping ở bước đó, cột `file` là nội dung file đọc bằng `pread()`. Cột `Anon` và `PvDirty` là `Anonymous` và `Private_Dirty` của VMA trong smaps. Các bước ghi đặt chữ `w` vào đầu page. Bước 5 cho một process khác ghi `X` vào cả file. Chương trình chạy hai lần: với fault-around mặc định, rồi với fault-around tắt (`fault_around_bytes` 4096).

<details>
<summary>Code</summary>

```cpp
// MAP_PRIVATE file mapping: which access copies a page, what the PTE maps, what other writers see.
// Build and run (as in the Output block; sudo only to read /sys/kernel/debug/fault_around_bytes):
//   g++ -std=c++17 -O2 -Wall -Wextra private_cow.cpp -o private_cow && sudo ./private_cow
#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

static const char *file_name = "scan.log";
static const long page = 4096;
static const int pages = 4;
static char *map;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static long minflt() {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_minflt;
}

// Rss, Private_Dirty and Anonymous (KiB) of the VMA that starts at map.
static void smaps_of(long &rss, long &dirty, long &anon) {
    char start[32];
    snprintf(start, sizeof start, "%lx-", (unsigned long)map);
    std::ifstream in("/proc/self/smaps");
    std::string line;
    bool inside = false;
    rss = dirty = anon = -1;
    while (std::getline(in, line)) {
        if (line.find('-') < 16 && line.find(' ') > line.find('-'))
            inside = line.compare(0, strlen(start), start) == 0;
        if (!inside) continue;
        std::istringstream f(line);
        std::string key;
        long kb;
        f >> key >> kb;
        if (key == "Rss:") rss = kb;
        if (key == "Private_Dirty:") dirty = kb;
        if (key == "Anonymous:") anon = kb;
    }
}

// Per page: '-' no PTE, 'F' PTE maps a page cache page (bit 61), 'A' PTE maps an anonymous page.
static std::string pte_kinds() {
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0) die("pagemap");
    uint64_t e[pages];
    if (pread(fd, e, sizeof e, (unsigned long)map / page * 8) != sizeof e) die("pread pagemap");
    close(fd);
    std::string s;
    for (int i = 0; i < pages; i++) {
        if (!(e[i] >> 63 & 1)) s += '-';
        else s += (e[i] >> 61 & 1) ? 'F' : 'A';
    }
    return s;
}

// First byte of each page of the file, read with pread() (never through the mapping).
static std::string file_bytes() {
    int fd = open(file_name, O_RDONLY);
    std::string s;
    for (int i = 0; i < pages; i++) {
        char c;
        if (pread(fd, &c, 1, i * page) != 1) die("pread file");
        s += c;
    }
    close(fd);
    return s;
}

static void row(const char *step, long faults, const std::string &seen) {
    long rss, dirty, anon;
    smaps_of(rss, dirty, anon);
    printf("%-30s %6ld %5ld %7ld %5ld   %s   %-5s %s\n", step, faults, rss, dirty, anon,
           pte_kinds().c_str(), seen.c_str(), file_bytes().c_str());
}

static std::string read_pages(int from, int to) {
    std::string s;
    for (int i = from; i <= to; i++) s += *(volatile char *)(map + i * page);
    return s;
}

// Writer process: pwrite() 'X' over the whole file, then fsync().
static int writer() {
    int fd = open(file_name, O_WRONLY);
    char buf[pages * page];
    memset(buf, 'X', sizeof buf);
    if (pwrite(fd, buf, sizeof buf, 0) != (ssize_t)sizeof buf) die("pwrite");
    fsync(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "writer") == 0) return writer();
    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    for (int i = 0; i < pages; i++) {
        char buf[page];
        memset(buf, 'A' + i, page);
        if (write(fd, buf, page) != page) die("write");
    }
    fsync(fd);  // clean page cache pages, so Private_Dirty counts only the private copies
    struct statfs sf;
    fstatfs(fd, &sf);
    std::ifstream fab("/sys/kernel/debug/fault_around_bytes");
    std::string around = "unreadable";
    fab >> around;
    printf("%s: %d pages, warm cache (written, fsync), fs magic 0x%lx, fault_around_bytes %s\n", file_name, pages,
           (unsigned long)sf.f_type, around.c_str());

    map = (char *)mmap(nullptr, pages * page, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    printf("mmap(MAP_PRIVATE, PROT_READ|PROT_WRITE) of an O_RDWR fd\n");
    printf("%-30s %6s %5s %7s %5s   %s  %-5s %s\n", "step", "faults", "Rss", "PvDirty", "Anon",
           "PTE", "seen", "file");
    row("0 after mmap", 0, "");

    long f0 = minflt();
    std::string seen = read_pages(0, 0);
    row("1 read page 0", minflt() - f0, seen);

    f0 = minflt();
    map[1 * page] = 'w';
    row("2 write page 1 (no read)", minflt() - f0, "");

    f0 = minflt();
    seen = read_pages(2, 2);
    row("3 read page 2", minflt() - f0, seen);

    f0 = minflt();
    map[2 * page] = 'w';
    row("4 write page 2", minflt() - f0, "");

    // Another process (this program, re-executed) overwrites the file. posix_spawn() does not
    // copy this process's memory, so no copy-on-write fault of our own stack is counted below.
    char self[] = "/proc/self/exe", mode[] = "writer";
    char *args[] = {self, mode, nullptr};
    pid_t pid;
    if (posix_spawn(&pid, self, nullptr, nullptr, args, environ) != 0) die("posix_spawn");
    int status;
    waitpid(pid, &status, 0);
    f0 = minflt();
    seen = read_pages(0, 3);
    row("5 other pid pwrite X; read 0-3", minflt() - f0, seen);

    if (madvise(map + 1 * page, 2 * page, MADV_DONTNEED) != 0) die("madvise");
    row("6 MADV_DONTNEED pages 1-2", 0, "");
    f0 = minflt();
    seen = read_pages(0, 3);
    row("6b read pages 0-3", minflt() - f0, seen);

    munmap(map, pages * page);
    printf("7 after munmap, file (pread): %s\n", file_bytes().c_str());
    close(fd);

    int rfd = open(file_name, O_RDONLY);
    void *shared = mmap(nullptr, pages * page, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
    printf("8 O_RDONLY fd, MAP_SHARED  PROT_WRITE: %s\n",
           shared == MAP_FAILED ? strerror(errno) : "ok");
    map = (char *)mmap(nullptr, pages * page, PROT_READ | PROT_WRITE, MAP_PRIVATE, rfd, 0);
    if (map == MAP_FAILED) die("mmap private ro fd");
    memset(map, 'w', pages * page);
    printf("8 O_RDONLY fd, MAP_PRIVATE PROT_WRITE: ok, wrote w to 4 pages, map %s, file %s\n",
           read_pages(0, 3).c_str(), file_bytes().c_str());
    unlink(file_name);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra private_cow.cpp -o private_cow && sudo ./private_cow
# -> scan.log: 4 pages, warm cache (written, fsync), fs magic 0xef53, fault_around_bytes 65536
# -> mmap(MAP_PRIVATE, PROT_READ|PROT_WRITE) of an O_RDWR fd
# -> step                           faults   Rss PvDirty  Anon   PTE  seen  file
# -> 0 after mmap                        0     0       0     0   ----         ABCD
# -> 1 read page 0                       1    16       0     0   FFFF   A     ABCD
# -> 2 write page 1 (no read)            1    16       4     4   FAFF         ABCD
# -> 3 read page 2                       0    16       4     4   FAFF   C     ABCD
# -> 4 write page 2                      1    16       8     8   FAAF         ABCD
# -> 5 other pid pwrite X; read 0-3      0    16       8     8   FAAF   XwwX  XXXX
# -> 6 MADV_DONTNEED pages 1-2           0     8       0     0   F--F         XXXX
# -> 6b read pages 0-3                   1    16       0     0   FFFF   XXXX  XXXX
# -> 7 after munmap, file (pread): XXXX
# -> 8 O_RDONLY fd, MAP_SHARED  PROT_WRITE: Permission denied
# -> 8 O_RDONLY fd, MAP_PRIVATE PROT_WRITE: ok, wrote w to 4 pages, map wwww, file XXXX
echo 4096 | sudo tee /sys/kernel/debug/fault_around_bytes && sudo ./private_cow
# -> 4096
# -> scan.log: 4 pages, warm cache (written, fsync), fs magic 0xef53, fault_around_bytes 4096
# -> mmap(MAP_PRIVATE, PROT_READ|PROT_WRITE) of an O_RDWR fd
# -> step                           faults   Rss PvDirty  Anon   PTE  seen  file
# -> 0 after mmap                        0     0       0     0   ----         ABCD
# -> 1 read page 0                       1     4       0     0   F---   A     ABCD
# -> 2 write page 1 (no read)            1     8       4     4   FA--         ABCD
# -> 3 read page 2                       1    12       4     4   FAF-   C     ABCD
# -> 4 write page 2                      1    12       8     8   FAA-         ABCD
# -> 5 other pid pwrite X; read 0-3      1    16       8     8   FAAF   XwwX  XXXX
# -> 6 MADV_DONTNEED pages 1-2           0     8       0     0   F--F         XXXX
# -> 6b read pages 0-3                   2    16       0     0   FFFF   XXXX  XXXX
# -> 7 after munmap, file (pread): XXXX
# -> 8 O_RDONLY fd, MAP_SHARED  PROT_WRITE: Permission denied
# -> 8 O_RDONLY fd, MAP_PRIVATE PROT_WRITE: ok, wrote w to 4 pages, map wwww, file XXXX
echo 65536 | sudo tee /sys/kernel/debug/fault_around_bytes
# -> 65536
```

</details>

Với fault-around tắt, mỗi bước khớp với bảng hai đường chép ở đầu mục:

- **Bước 2**: ghi page 1 chưa có PTE là một fault qua `do_cow_fault()`. PTE thành `A`, `Anon` và `PvDirty` tăng 4 KiB, file vẫn `ABCD`.
- **Bước 3 và 4**: đọc page 2 là một fault, PTE `F`. Ghi page 2 sau đó là thêm một fault qua `wp_page_copy()`, PTE `F` thành `A`, `Rss` không đổi.

Với fault-around mặc định, bước 1 đọc page 0 đã map luôn page 0-3 chỉ đọc (PTE `FFFF`). Vì vậy bước 2 không còn là ghi vào page chưa có PTE: nó đi đường `do_wp_page()`. Bước 3 không tốn fault nào. Trong mapping private của file, ghi vào một page cùng cửa sổ fault-around 16 page với page đã đọc thì đi đường `do_wp_page()`.

Ba kết quả nữa từ bảng:

- **Bước 5**: sau khi process khác ghi `X`, mapping đọc ra `XwwX`. Page 0 và 3 chưa bị chép nên thấy dữ liệu mới của file. Page 1 và 2 là bản chép riêng nên giữ `w` (mục 5.2).
- **Bước 6**: `MADV_DONTNEED` trên page 1-2 bỏ hai bản chép: PTE về `-`, `Anon` về 0. Lần đọc sau map lại page của file và thấy `X`. Các lần ghi riêng đã mất ([madvise.c dòng 813-818](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L813-L818)).
- **Bước 8**: fd mở `O_RDONLY` không cho `MAP_SHARED` với `PROT_WRITE` (`Permission denied`), nhưng cho `MAP_PRIVATE` với `PROT_WRITE`. Ghi vào cả bốn page thành công và file vẫn là `XXXX`. `do_mmap()` chỉ đòi quyền ghi của fd với `MAP_SHARED` (mục 2.3, hàng 3 và 6).

Lần copy-on-write đầu tiên trong một VMA cần `mmap_lock`, vì VMA chưa có `anon_vma` để gắn page anonymous. Fault chạy dưới per-VMA lock trả `VM_FAULT_RETRY` và chạy lại dưới `mmap_lock` ([memory.c dòng 3084-3097](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3084-L3097)). Lần thử đầu không được đếm, nên `getrusage()` vẫn thấy một fault. Phần lock này có ở [vma.md mục 7.2](../virtual_memory/vma/vma.md#72-per-vma-lock).

### 5.2. Thay đổi của file sau khi map

POSIX không quy định mapping `MAP_PRIVATE` có thấy thay đổi của file sau `mmap()` hay không. man page mmap(2) viết: "It is unspecified whether changes made to the file after the mmap() call are visible in the mapped region" ([mmap(2)](https://manpages.ubuntu.com/manpages/noble/en/man2/mmap.2.html), mục `MAP_PRIVATE`). Linux trả lời theo từng page:

- **Page chưa bị chép thấy thay đổi.** PTE của nó trỏ vào chính folio mà `write()` của process khác vừa sửa. Bước 5 ở mục 5.1 và hàng 5 ở mục 4.5 đều đo điều này.
- **Page đã bị chép không thấy thay đổi.** PTE trỏ vào bản chép anonymous. Hàng 6 ở mục 4.5 cho thấy mapping private của process A giữ `p7`, trong khi mapping `MAP_SHARED` của cùng process thấy `v7`.
- **Page chưa có PTE nhận nội dung của file ở lúc nó bị fault.** Fault đọc map page của page cache ở thời điểm đó, kể cả khi file đã đổi sau `mmap()`.

> `MAP_PRIVATE` không phải bản chụp (snapshot) của file. Muốn giữ nội dung file tại một thời điểm, hãy chép dữ liệu ra, hoặc bảo đảm không ai ghi vào file trong lúc map. Cách thay file an toàn ở mục 6.5.

### 5.3. Commit bộ nhớ

Commit bộ nhớ là lượng bộ nhớ kernel đã hứa sẽ cấp được nếu process chạm tới. Tổng lời hứa của cả máy là `Committed_AS` trong `/proc/meminfo`. Mỗi lời hứa mới đi qua `__vm_enough_memory()`. Ở `vm.overcommit_memory` 0, mặc định, hàm này chỉ từ chối khi một lần xin vượt tổng RAM và swap. Ở chế độ 2, nó từ chối khi `Committed_AS` vượt `CommitLimit`, trừ một phần nhỏ giữ riêng cho root ([util.c dòng 954-977](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L954-L977)).

Mapping private có quyền ghi bị tính vào commit bộ nhớ theo cả độ dài ngay lúc `mmap()`, dù chưa page nào được chép. Kernel phải bảo đảm mỗi page có thể có bản chép riêng. Quy tắc nằm trong `accountable_mapping()`: tính vào commit bộ nhớ khi VMA có `VM_WRITE` mà không có `VM_SHARED` hay `VM_NORESERVE` ([mmap.c dòng 1554-1564](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1554-L1564)). `mmap_region()` khi đó gọi `security_vm_enough_memory_mm()` và đặt cờ `VM_ACCOUNT` ([dòng 2760-2765](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2760-L2765)). Chính sách overcommit và cách tính `CommitLimit` thuộc note sẽ viết ở `memory/overcommit/`.

Chương trình dưới đây map `scan.log` 256 MiB (file thưa) theo từng cách, và in độ tăng của `Committed_AS` trong `/proc/meminfo`. Phần sau nới file lên 1239 MiB, lớn hơn `CommitLimit` đúng 256 MiB, rồi thử map lại. Chương trình chạy với `vm.overcommit_memory` 0 (mặc định) rồi 2.

<details>
<summary>Code</summary>

```cpp
// Which mappings are charged to Committed_AS, and which ones vm.overcommit_memory=2 refuses.
// Build and run (as in the Output block), then again with vm.overcommit_memory=2:
//   g++ -std=c++17 -O2 -Wall -Wextra commit_charge.cpp -o commit_charge && ./commit_charge
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

static const char *file_name = "scan.log";
static const long mib = 1024 * 1024;
static const long size = 256 * mib;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static long meminfo_kb(const char *key) {
    std::ifstream in("/proc/meminfo");
    std::string k;
    long v;
    while (in >> k >> v) {
        if (k == key) return v;
        in.ignore(64, '\n');
    }
    return -1;
}

static long committed() { return meminfo_kb("Committed_AS:"); }

static void row(const char *what, long delta_kb) {
    printf("%-48s %+10ld KiB\n", what, delta_kb);
}

static void map_row(const char *what, int fd, int prot, int flags, long len) {
    long before = committed();
    void *p = mmap(nullptr, len, prot, flags, fd, 0);
    if (p == MAP_FAILED) die(what);
    row(what, committed() - before);
    munmap(p, len);
}

static void limit_row(const char *what, int fd, int prot, int flags, long len) {
    void *p = mmap(nullptr, len, prot, flags, fd, 0);
    printf("%-48s %s\n", what, p == MAP_FAILED ? strerror(errno) : "ok");
    if (p != MAP_FAILED) munmap(p, len);
}

int main() {
    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    if (ftruncate(fd, size) != 0) die("ftruncate");
    struct statfs sf;
    fstatfs(fd, &sf);
    std::ifstream oc("/proc/sys/vm/overcommit_memory");
    int mode;
    oc >> mode;
    printf("vm.overcommit_memory %d, CommitLimit %ld KiB, Committed_AS %ld KiB\n", mode,
           meminfo_kb("CommitLimit:"), committed());
    printf("%s: %ld MiB (sparse), fs magic 0x%lx; Committed_AS delta per mapping:\n", file_name,
           size / mib, (unsigned long)sf.f_type);

    map_row("file MAP_SHARED  PROT_READ|PROT_WRITE", fd, PROT_READ | PROT_WRITE, MAP_SHARED, size);
    map_row("file MAP_PRIVATE PROT_READ", fd, PROT_READ, MAP_PRIVATE, size);
    map_row("file MAP_PRIVATE PROT_READ|PROT_WRITE", fd, PROT_READ | PROT_WRITE, MAP_PRIVATE, size);
    map_row("file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE", fd, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_NORESERVE, size);
    map_row("anon MAP_PRIVATE PROT_READ|PROT_WRITE", -1, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, size);

    long before = committed();
    char *p = (char *)mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) die("mmap");
    row("file MAP_PRIVATE PROT_READ: mmap", committed() - before);
    before = committed();
    if (mprotect(p, size, PROT_READ | PROT_WRITE) != 0) die("mprotect rw");
    row("  then mprotect(PROT_READ|PROT_WRITE)", committed() - before);
    before = committed();
    if (mprotect(p, size, PROT_READ) != 0) die("mprotect r");
    row("  then mprotect(PROT_READ)", committed() - before);
    before = committed();
    munmap(p, size);
    row("  then munmap", committed() - before);

    // A sparse file 256 MiB larger than CommitLimit.
    long big = (meminfo_kb("CommitLimit:") * 1024 / mib + 256) * mib;
    if (ftruncate(fd, big) != 0) die("ftruncate big");
    printf("%s grown to %ld MiB (sparse) = CommitLimit + 256 MiB:\n", file_name, big / mib);
    limit_row("file MAP_PRIVATE PROT_READ|PROT_WRITE", fd, PROT_READ | PROT_WRITE, MAP_PRIVATE, big);
    limit_row("file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE", fd, PROT_READ | PROT_WRITE,
              MAP_PRIVATE | MAP_NORESERVE, big);
    limit_row("file MAP_PRIVATE PROT_READ", fd, PROT_READ, MAP_PRIVATE, big);
    limit_row("file MAP_SHARED  PROT_READ|PROT_WRITE", fd, PROT_READ | PROT_WRITE, MAP_SHARED, big);
    close(fd);
    unlink(file_name);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra commit_charge.cpp -o commit_charge && ./commit_charge
# -> vm.overcommit_memory 0, CommitLimit 1007416 KiB, Committed_AS 231516 KiB
# -> scan.log: 256 MiB (sparse), fs magic 0xef53; Committed_AS delta per mapping:
# -> file MAP_SHARED  PROT_READ|PROT_WRITE                    +0 KiB
# -> file MAP_PRIVATE PROT_READ                               +0 KiB
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE               +262144 KiB
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE          +0 KiB
# -> anon MAP_PRIVATE PROT_READ|PROT_WRITE               +262144 KiB
# -> file MAP_PRIVATE PROT_READ: mmap                         +0 KiB
# ->   then mprotect(PROT_READ|PROT_WRITE)               +262144 KiB
# ->   then mprotect(PROT_READ)                               +0 KiB
# ->   then munmap                                       -262144 KiB
# -> scan.log grown to 1239 MiB (sparse) = CommitLimit + 256 MiB:
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE            ok
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE  ok
# -> file MAP_PRIVATE PROT_READ                       ok
# -> file MAP_SHARED  PROT_READ|PROT_WRITE            ok
sudo sysctl -w vm.overcommit_memory=2 && ./commit_charge
# -> vm.overcommit_memory = 2
# -> vm.overcommit_memory 2, CommitLimit 1007416 KiB, Committed_AS 231516 KiB
# -> scan.log: 256 MiB (sparse), fs magic 0xef53; Committed_AS delta per mapping:
# -> file MAP_SHARED  PROT_READ|PROT_WRITE                    +0 KiB
# -> file MAP_PRIVATE PROT_READ                               +0 KiB
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE               +262144 KiB
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE     +262144 KiB
# -> anon MAP_PRIVATE PROT_READ|PROT_WRITE               +262144 KiB
# -> file MAP_PRIVATE PROT_READ: mmap                         +0 KiB
# ->   then mprotect(PROT_READ|PROT_WRITE)               +262144 KiB
# ->   then mprotect(PROT_READ)                               +0 KiB
# ->   then munmap                                       -262144 KiB
# -> scan.log grown to 1239 MiB (sparse) = CommitLimit + 256 MiB:
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE            Cannot allocate memory
# -> file MAP_PRIVATE PROT_READ|PROT_WRITE NORESERVE  Cannot allocate memory
# -> file MAP_PRIVATE PROT_READ                       ok
# -> file MAP_SHARED  PROT_READ|PROT_WRITE            ok
sudo sysctl -w vm.overcommit_memory=0
# -> vm.overcommit_memory = 0
```

</details>

Kết quả khớp với quy tắc:

- **`MAP_PRIVATE` có quyền ghi**: +262144 KiB, tức cả 256 MiB, bằng mapping anonymous cùng cỡ.
- **`MAP_SHARED` có quyền ghi** và **`MAP_PRIVATE` chỉ đọc**: +0 KiB. Mapping shared dùng chính file làm nơi chứa page. Mapping chỉ đọc không thể tạo bản chép.
- **`MAP_NORESERVE`**: +0 KiB ở chế độ 0, nhưng +262144 KiB ở chế độ 2. `do_mmap()` chỉ đặt `VM_NORESERVE` khi chế độ overcommit khác 2 ([mmap.c dòng 1373-1384](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1373-L1384)).
- **`mprotect()`**: thêm `PROT_WRITE` cho mapping private tính vào commit bộ nhớ lúc đó (+262144 KiB). Bỏ `PROT_WRITE` không trả lại (+0 KiB) ([mprotect.c dòng 609-632](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L609-L632)). `munmap()` trả lại cả phần đã tính (-262144 KiB).
- **Chế độ 2 với file 1239 MiB**: `MAP_PRIVATE` có quyền ghi trả `ENOMEM` ("Cannot allocate memory"), kể cả với `MAP_NORESERVE`. Mapping chỉ đọc và mapping `MAP_SHARED` vẫn thành công.

> Trên máy chạy `vm.overcommit_memory` 2, map một file lớn với `MAP_PRIVATE | PROT_WRITE` "cho tiện" có thể thất bại với `ENOMEM`, dù không page nào được chép. Chỉ xin `PROT_WRITE` khi thật sự ghi.

## 6. Kích thước file và SIGBUS

Độ dài của mapping cố định từ lúc `mmap()`, còn kích thước file có thể đổi bất cứ lúc nào. Hai thứ này không cần khớp nhau. Quy tắc của Linux tính theo page: page nào bắt đầu trước cuối file (EOF) thì đọc được, phần sau EOF trong page đó đọc ra 0. Page nào bắt đầu từ EOF trở đi thì truy cập gây SIGBUS. Mã của tín hiệu và cách phân biệt nó với SIGSEGV có ở [vma.md mục 6.3](../virtual_memory/vma/vma.md#63-mã-lỗi-của-tín-hiệu). Object của shared memory theo cùng quy tắc, có ở [shared_memory.md mục 2.4](../../multithread/process/ipc/shared_memory/shared_memory.md#24-kích-thước-object-và-sigbus).

Hình dưới là trường hợp của lab mục 6.1: file 6000 byte, mapping 3 page.

<p align="center">
  <img src="images/sigbus_eof.svg" alt="File 6000 byte map thành 3 page: page 0 đủ dữ liệu, page 1 có 1904 byte dữ liệu rồi tới phần đuôi đọc ra 0, page 2 nằm sau cuối file nên truy cập gây SIGBUS">
</p>

### 6.1. Phần sau cuối file trong page cuối

Phần sau EOF của page cuối đọc ra 0, và ghi vào đó không được tới file. POSIX quy định cả hai: "The system shall always zero-fill any partial page at the end of an object. Further, the system shall never write out any modified portions of the last page of an object which are beyond its end." ([POSIX mmap](https://pubs.opengroup.org/onlinepubs/9799919799/functions/mmap.html), mục DESCRIPTION). Nhưng trước khi writeback chạy, byte ghi vào phần đuôi vẫn nằm trong page cache, và mọi process map file đều thấy nó. Nếu file được nới ra lúc đó, byte này có thể thành dữ liệu của file, tùy bản kernel, như phần cuối mục này cho thấy.

Chương trình dưới đây tạo `scan.log` 6000 byte, map 3 page với `MAP_SHARED | PROT_READ | PROT_WRITE`, rồi thử từng thao tác ở phần đuôi của page 1 và ở page 2. Cột phải là kết quả. `cached` và `dirty` lấy từ `cachestat()` cho page 1.

<details>
<summary>Code</summary>

```cpp
// Maps 3 pages of a 6000-byte file: zeros past EOF, a write there that never reaches the file, SIGBUS on the next page, and ftruncate() growing the file. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra file_tail.cpp -o file_tail && ./file_tail
#include <fcntl.h>
#include <linux/mman.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

static const char *file_name = "scan.log";
static const size_t page = 4096;
static const size_t map_len = 3 * page;

static sigjmp_buf jump_env;
static volatile sig_atomic_t fault_sig;
static volatile int fault_code;
static void *volatile fault_addr;

static void on_fault(int sig, siginfo_t *info, void *)
{
    fault_sig = sig;
    fault_code = info->si_code;
    fault_addr = info->si_addr;
    siglongjmp(jump_env, 1);
}

static std::string signal_text(char *base)
{
    const char *sig = fault_sig == SIGBUS ? "SIGBUS" : "SIGSEGV";
    const char *code = "other";
    if (fault_sig == SIGBUS && fault_code == BUS_ADRERR) code = "BUS_ADRERR";
    if (fault_sig == SIGSEGV && fault_code == SEGV_MAPERR) code = "SEGV_MAPERR";
    if (fault_sig == SIGSEGV && fault_code == SEGV_ACCERR) code = "SEGV_ACCERR";
    char text[96];
    snprintf(text, sizeof text, "%s %s si_addr-base=%ld", sig, code,
             (long)((char *)fault_addr - base));
    return text;
}

static std::string byte_text(unsigned char value)
{
    char text[32];
    if (value >= 0x20 && value < 0x7f)
        snprintf(text, sizeof text, "0x%02x '%c'", value, value);
    else
        snprintf(text, sizeof text, "0x%02x", value);
    return text;
}

// Reads one byte through the mapping; a fault is caught and described.
static std::string read_at(char *base, size_t off)
{
    if (sigsetjmp(jump_env, 1) != 0) return signal_text(base);
    unsigned char value = *(volatile unsigned char *)(base + off);
    return byte_text(value);
}

static std::string write_at(char *base, size_t off, char value)
{
    if (sigsetjmp(jump_env, 1) != 0) return signal_text(base);
    *(volatile char *)(base + off) = value;
    return "ok";
}

static void row(const char *action, const std::string &result)
{
    printf("%-46s %s\n", action, result.c_str());
}

static long file_size(int fd)
{
    struct stat st;
    fstat(fd, &st);
    return (long)st.st_size;
}

// Page-cache state of one page of the file (cachestat, Linux 6.5+).
static std::string cache_state(int fd, size_t index)
{
    struct cachestat_range range = {index * page, page};
    struct cachestat cs;
    memset(&cs, 0, sizeof cs);
    if (syscall(451, fd, &range, &cs, 0) != 0) return strerror(errno);
    char text[64];
    snprintf(text, sizeof text, "cached=%llu dirty=%llu",
             (unsigned long long)cs.nr_cache, (unsigned long long)cs.nr_dirty);
    return text;
}

static char *map_file(int fd, int prot)
{
    void *p = mmap(nullptr, map_len, prot, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { perror("mmap"); _exit(1); }
    return (char *)p;
}

int main()
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);

    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    std::string content(6000, 's');
    if (write(fd, content.data(), content.size()) != (ssize_t)content.size()) return 1;
    fsync(fd);

    struct statfs fs;
    fstatfs(fd, &fs);
    printf("fs type 0x%lx (%s), block size %ld, page size %ld\n", (long)fs.f_type,
           fs.f_type == 0xEF53 ? "ext4" : "other", (long)fs.f_bsize, sysconf(_SC_PAGESIZE));
    printf("%s: %ld bytes; mapping %zu bytes MAP_SHARED PROT_READ|PROT_WRITE\n\n",
           file_name, file_size(fd), map_len);

    char *base = map_file(fd, PROT_READ | PROT_WRITE);
    row("read  off 5999 (last byte of the file)", read_at(base, 5999));
    row("read  off 6000 (first byte past EOF, page 1)", read_at(base, 6000));
    row("read  off 8191 (last byte of page 1)", read_at(base, 8191));
    row("write 'Z' at off 7000", write_at(base, 7000, 'Z'));

    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        int cfd = open(file_name, O_RDONLY);
        char *cbase = map_file(cfd, PROT_READ);
        row("  second process: new mapping, read off 7000", read_at(cbase, 7000));
        munmap(cbase, map_len);
        fflush(stdout);
        _exit(0);
    }
    waitpid(child, nullptr, 0);

    unsigned char one = 0;
    char text[64];
    snprintf(text, sizeof text, "returns %zd", pread(fd, &one, 1, 7000));
    row("pread(fd, 1 byte, off 7000)", text);
    snprintf(text, sizeof text, "%ld", file_size(fd));
    row("fstat st_size", text);
    row("page 1 in the page cache", cache_state(fd, 1));

    msync(base, map_len, MS_SYNC);
    row("msync(MS_SYNC), same mapping: read off 7000", read_at(base, 7000));
    munmap(base, map_len);
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    row("munmap + POSIX_FADV_DONTNEED: page 1", cache_state(fd, 1));
    base = map_file(fd, PROT_READ | PROT_WRITE);
    row("new mapping: read off 7000 (from disk)", read_at(base, 7000));
    row("read  off 8192 (page 2, wholly past EOF)", read_at(base, 8192));

    row("write 'Z' at off 7000 again, no msync", write_at(base, 7000, 'Z'));
    row("page 1 in the page cache", cache_state(fd, 1));
    snprintf(text, sizeof text, "returns %d", ftruncate(fd, (off_t)map_len));
    row("ftruncate(fd, 12288)", text);
    snprintf(text, sizeof text, "%ld", file_size(fd));
    row("fstat st_size", text);
    row("same mapping: read off 8192", read_at(base, 8192));
    row("same mapping: read off 7000", read_at(base, 7000));
    one = 0xff;
    ssize_t got = pread(fd, &one, 1, 7000);
    snprintf(text, sizeof text, "returns %zd, byte %s", got, byte_text(one).c_str());
    row("pread(fd, 1 byte, off 7000)", text);

    munmap(base, map_len);
    close(fd);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra file_tail.cpp -o file_tail && ./file_tail
# -> fs type 0xef53 (ext4), block size 4096, page size 4096
# -> scan.log: 6000 bytes; mapping 12288 bytes MAP_SHARED PROT_READ|PROT_WRITE
# ->
# -> read  off 5999 (last byte of the file)         0x73 's'
# -> read  off 6000 (first byte past EOF, page 1)   0x00
# -> read  off 8191 (last byte of page 1)           0x00
# -> write 'Z' at off 7000                          ok
# ->   second process: new mapping, read off 7000   0x5a 'Z'
# -> pread(fd, 1 byte, off 7000)                    returns 0
# -> fstat st_size                                  6000
# -> page 1 in the page cache                       cached=1 dirty=1
# -> msync(MS_SYNC), same mapping: read off 7000    0x00
# -> munmap + POSIX_FADV_DONTNEED: page 1           cached=0 dirty=0
# -> new mapping: read off 7000 (from disk)         0x00
# -> read  off 8192 (page 2, wholly past EOF)       SIGBUS BUS_ADRERR si_addr-base=8192
# -> write 'Z' at off 7000 again, no msync          ok
# -> page 1 in the page cache                       cached=1 dirty=1
# -> ftruncate(fd, 12288)                           returns 0
# -> fstat st_size                                  12288
# -> same mapping: read off 8192                    0x00
# -> same mapping: read off 7000                    0x00
# -> pread(fd, 1 byte, off 7000)                    returns 1, byte 0x00
```

</details>

Kết quả theo từng nhóm dòng:

- **Đọc phần đuôi**: byte 6000 và 8191 đều là `0x00`. Page 1 là page cache bình thường, phần sau byte 5999 chứa số 0.
- **Ghi vào phần đuôi**: ghi `Z` ở byte 7000 thành công. Process thứ hai map file và đọc ra `Z`. `pread()` ở byte 7000 trả 0 (EOF) và `st_size` vẫn 6000: ghi qua mapping không bao giờ đổi kích thước file.
- **Writeback xóa phần đuôi**: sau `msync(MS_SYNC)`, chính mapping đó đọc lại `0x00` ở byte 7000. Khi ghi page chứa EOF, ext4 điền 0 vào phần sau EOF ngay trong page cache. Comment ở [page-io.c dòng 449-456](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/page-io.c#L449-L456) nói rõ lý do: "It must be zeroed out on each and every writepage invocation because it may be mmapped".
- **Ghi lại rồi nới file**: lab ghi `Z` lần nữa ở byte 7000 mà không gọi `msync()`, nên page 1 còn dirty. Rồi `ftruncate()` nới file lên 12288 byte. Page 2 đọc được qua cùng mapping, ra `0x00`. Không cần map lại, vì `filemap_fault()` đọc lại kích thước file ở mỗi fault (mục 6.2).

Hai dòng cuối của Output phụ thuộc vào bản kernel. Trên kernel của VM, byte `Z` thứ hai đọc ra `0x00`, cả qua mapping lẫn qua `pread()`. Kernel Ubuntu 6.8.0-147 có bản vá c7fc0366c656 "ext4: partial zero eof block on unaligned inode size extension", vào mainline ở 6.13 ([commit c7fc0366c656](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=c7fc0366c65628fd69bfc310affec4918199aae2)). Bản vá điền 0 phần đuôi cũ khi nới file: trong kernel Ubuntu của VM, `ext4_setattr()` gọi `ext4_block_truncate_page()` từ kích thước cũ ([inode.c dòng 5555-5566](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/ext4/inode.c?h=Ubuntu-6.8.0-147.147#n5555)). v6.8 gốc không có nó. Ở v6.8, `ext4_setattr()` chỉ gọi `pagecache_isize_extended()` ([inode.c dòng 5436-5438](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5436-L5438)), và hàm này thoát ngay khi block size bằng page size ([truncate.c dòng 789-790](https://github.com/torvalds/linux/blob/v6.8/mm/truncate.c#L789-L790)). Theo mô tả của commit, byte `Z` khi đó có thể thành dữ liệu của file. Lab không chạy v6.8 gốc nên không đo trường hợp này.

> Không ghi gì qua mapping ở sau EOF. Muốn file dài thêm, nới file trước bằng `ftruncate()` hay `fallocate()`, rồi mới ghi vào phần mới.

### 6.2. Page nằm sau cuối file

Page bắt đầu từ EOF trở đi không có trong file, nên fault vào nó trả `VM_FAULT_SIGBUS`. Phép kiểm là dòng đầu tiên của `filemap_fault()` ([filemap.c dòng 3221-3223](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3221-L3223)):

```cpp
// mm/filemap.c, filemap_fault()
max_idx = DIV_ROUND_UP(i_size_read(inode), PAGE_SIZE);
if (unlikely(index >= max_idx))
        return VM_FAULT_SIGBUS;
```

Với file 6000 byte, `max_idx = DIV_ROUND_UP(6000, 4096) = 2`. Page 0 và 1 qua được, page 2 thì không. `filemap_fault()` kiểm lại lần nữa sau khi khóa folio, phòng khi file bị cắt trong lúc chờ ([dòng 3315-3323](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3315-L3323)). Trên x86, `do_sigbus()` gửi SIGBUS với mã `BUS_ADRERR` và `si_addr` là địa chỉ bị fault ([fault.c dòng 930-968](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L930-L968)). Lab mục 6.1 đọc byte 8192 và nhận đúng như vậy: `si_addr-base=8192`.

`mmap()` cho phép map dài hơn file. Độ dài chỉ được so với kích thước file tối đa (mục 2.3, `EOVERFLOW`), không với kích thước hiện tại. Phép kiểm chạy ở mỗi fault, nên page sau EOF đọc được ngay khi file dài ra, như dòng `ftruncate(fd, 12288)` của lab mục 6.1.

### 6.3. Truncate khi đang map

Cắt ngắn file thì kernel gỡ PTE trỏ vào phần bị cắt ở mọi process đang map file, ngay lúc cắt. Lần truy cập sau vào phần đó là một fault mới, và fault đó gặp phép kiểm `max_idx` ở mục 6.2.

Chương trình dưới đây có hai process. Process R map `scan.log` 16 page, page thứ i chứa chữ `'A' + i`, và đọc hết 16 page. Process T tự mở file và cắt nó. R in PTE của mình (bit 63 của pagemap, `P` là có PTE) và `Rss` trước và sau, không chạm vào mapping ở giữa.

<details>
<summary>Code</summary>

```cpp
// Another process truncates a file this process has mapped: the PTEs past the new size vanish and the next access there is SIGBUS. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra truncate_mapped.cpp -o truncate_mapped && ./truncate_mapped
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

static const char *file_name = "scan.log";
static const size_t page = 4096;
static const size_t pages = 16;

static sigjmp_buf jump_env;
static volatile sig_atomic_t fault_sig;
static volatile int fault_code;
static void *volatile fault_addr;

static void on_fault(int sig, siginfo_t *info, void *)
{
    fault_sig = sig;
    fault_code = info->si_code;
    fault_addr = info->si_addr;
    siglongjmp(jump_env, 1);
}

static std::string read_page(const char *base, size_t index)
{
    char text[96];
    if (sigsetjmp(jump_env, 1) != 0) {
        snprintf(text, sizeof text, "%s %s si_addr-base=%ld",
                 fault_sig == SIGBUS ? "SIGBUS" : "SIGSEGV",
                 fault_code == BUS_ADRERR ? "BUS_ADRERR" : "other",
                 (long)((const char *)fault_addr - base));
        return text;
    }
    unsigned char value = *(const volatile unsigned char *)(base + index * page);
    if (value >= 0x20 && value < 0x7f)
        snprintf(text, sizeof text, "0x%02x '%c'", value, value);
    else
        snprintf(text, sizeof text, "0x%02x", value);
    return text;
}

// Rss of the mapping, from /proc/self/smaps.
static std::string rss_of(const char *base)
{
    char start[32];
    snprintf(start, sizeof start, "%lx-", (unsigned long)base);
    FILE *f = fopen("/proc/self/smaps", "r");
    char line[256];
    bool inside = false;
    std::string result = "?";
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, start, strlen(start)) == 0) inside = true;
        else if (inside && strncmp(line, "Rss:", 4) == 0) {
            line[strcspn(line, "\n")] = 0;
            result = line + 4;
            result.erase(0, result.find_first_not_of(' '));
            break;
        }
    }
    fclose(f);
    return result;
}

// One character per page: P = PTE present (pagemap bit 63), . = not present.
static std::string pte_map(const char *base)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    std::string map;
    for (size_t i = 0; i < pages; i++) {
        uint64_t entry = 0;
        off_t off = (off_t)(((uintptr_t)base / page + i) * sizeof entry);
        if (pread(fd, &entry, sizeof entry, off) != sizeof entry) entry = 0;
        map += (entry >> 63) & 1 ? 'P' : '.';
    }
    close(fd);
    return map;
}

static void state(const char *when, const char *base)
{
    printf("%-44s PTEs %s  Rss %s\n", when, pte_map(base).c_str(), rss_of(base).c_str());
}

// Process T: opens the file itself and changes its size.
static void truncate_in_other_process(off_t size)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(file_name, O_RDWR);
        int r = ftruncate(fd, size);
        printf("T: ftruncate(fd, %ld) returns %d\n", (long)size, r);
        fflush(stdout);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
}

static void row(const char *action, const std::string &result)
{
    printf("%-44s %s\n", action, result.c_str());
}

int main()
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);

    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    for (size_t i = 0; i < pages; i++) {
        std::string block(page, (char)('A' + i));
        if (write(fd, block.data(), page) != (ssize_t)page) return 1;
    }
    fsync(fd);
    struct statfs fs;
    fstatfs(fd, &fs);
    printf("fs type 0x%lx (%s); %s: %zu pages, page i filled with 'A'+i\n",
           (long)fs.f_type, fs.f_type == 0xEF53 ? "ext4" : "other", file_name, pages);
    printf("R (this process) maps %zu bytes MAP_SHARED PROT_READ; T is a child that opens the file itself\n\n", pages * page);

    const char *base = (const char *)mmap(nullptr, pages * page, PROT_READ, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) { perror("mmap"); return 1; }
    state("R before any access", base);
    for (size_t i = 0; i < pages; i++) read_page(base, i);
    state("R after reading all 16 pages", base);

    truncate_in_other_process(4 * page);
    state("R, right after T's ftruncate (no access)", base);
    row("R reads page 2", read_page(base, 2));
    row("R reads page 8", read_page(base, 8));
    state("R after the two reads", base);

    truncate_in_other_process(0);
    truncate_in_other_process(pages * page);
    row("R reads page 8", read_page(base, 8));
    row("R reads page 2", read_page(base, 2));

    munmap((void *)base, pages * page);
    close(fd);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra truncate_mapped.cpp -o truncate_mapped && ./truncate_mapped
# -> fs type 0xef53 (ext4); scan.log: 16 pages, page i filled with 'A'+i
# -> R (this process) maps 65536 bytes MAP_SHARED PROT_READ; T is a child that opens the file itself
# ->
# -> R before any access                          PTEs ................  Rss 0 kB
# -> R after reading all 16 pages                 PTEs PPPPPPPPPPPPPPPP  Rss 64 kB
# -> T: ftruncate(fd, 16384) returns 0
# -> R, right after T's ftruncate (no access)     PTEs PPPP............  Rss 16 kB
# -> R reads page 2                               0x43 'C'
# -> R reads page 8                               SIGBUS BUS_ADRERR si_addr-base=32768
# -> R after the two reads                        PTEs PPPP............  Rss 16 kB
# -> T: ftruncate(fd, 0) returns 0
# -> T: ftruncate(fd, 65536) returns 0
# -> R reads page 8                               0x00
# -> R reads page 2                               0x00
```

</details>

Sau khi T cắt file còn 16384 byte, PTE của page 4-15 trong R biến mất và `Rss` từ 64 kB còn 16 kB, dù R chưa làm gì. Đọc page 2 vẫn ra `C`, đọc page 8 gây SIGBUS ở `si_addr-base=32768`. Sau khi T cắt về 0 rồi nới lại 16 page, R đọc page 2 và page 8 đều ra `0x00`: dữ liệu cũ đã mất, phần nới thêm là lỗ.

Đường đi trong kernel: ext4 gọi `truncate_pagecache()`. Hàm này gọi `unmap_mapping_range(mapping, holebegin, 0, 1)` trước và sau khi bỏ page khỏi cache ([truncate.c dòng 702-735](https://github.com/torvalds/linux/blob/v6.8/mm/truncate.c#L702-L735)). `unmap_mapping_range()` duyệt cây `i_mmap`, tức mọi VMA của mọi process đang map file, và gỡ PTE trong dải bị cắt ([memory.c dòng 3621-3654](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3621-L3654)). Tham số cuối bằng 1 (`even_cows`) nghĩa là gỡ cả bản chép riêng của mapping `MAP_PRIVATE`. Comment ở đó viết: "when truncating a file, unmap even private COWed pages".

### 6.4. Lỗi I/O

Khi đĩa lỗi, `read()` trả `EIO`, còn truy cập qua mapping vào page chưa có trong cache gây SIGBUS. Page đã có trong page cache vẫn đọc được, vì không cần tới đĩa. Đây là tình huống của một chương trình quét file trên USB khi USB bị rút giữa chừng.

Chương trình dưới đây dựng tình huống đó bằng device-mapper. `scan.log` 16 MiB nằm trên ext4, ext4 nằm trên thiết bị `usbdisk` kiểu `linear` trỏ tới một loop device. Mỗi word 8 byte của file chứa chính offset của nó. Chương trình map cả file với `MAP_SHARED | PROT_READ`, đọc page 0-31, rồi tự chạy lệnh đổi bảng của `usbdisk` thành `error`: từ đó mọi I/O tới thiết bị đều lỗi, như khi USB bị rút. Sau đó nó thử từng cách đọc. Cột `min` và `maj` là số minor và major fault theo `getrusage()`, cột `pgmajfault` là độ tăng của bộ đếm cùng tên trong `/proc/vmstat`.

<details>
<summary>Code</summary>

```cpp
// A mapped file on a device that starts failing every I/O: cached pages still read, a fault that needs the disk is SIGBUS, and read() returns EIO. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra io_error.cpp -o io_error, then the device setup and the runs of the Output block
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const size_t page = 4096;
static const size_t file_size = 16 << 20;
static const size_t far_page = 2048;  // 8 MiB into the file

static sigjmp_buf jump_env;
static volatile sig_atomic_t fault_sig;
static volatile int fault_code;
static void *volatile fault_addr;

static void on_fault(int sig, siginfo_t *info, void *)
{
    fault_sig = sig;
    fault_code = info->si_code;
    fault_addr = info->si_addr;
    siglongjmp(jump_env, 1);
}

// Counters read before and after each row, without allocating memory.
struct counters {
    long minflt, majflt, pgmajfault;
};

static int vmstat_fd = -1;
static char vmstat_text[16384];

static counters sample()
{
    counters c{};
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    c.minflt = ru.ru_minflt;
    c.majflt = ru.ru_majflt;
    ssize_t n = pread(vmstat_fd, vmstat_text, sizeof vmstat_text - 1, 0);
    vmstat_text[n > 0 ? n : 0] = 0;
    const char *at = strstr(vmstat_text, "\npgmajfault ");
    c.pgmajfault = at ? atol(at + 12) : -1;
    return c;
}

static void row(const char *action, const std::string &result, const counters &a, const counters &b)
{
    printf("%-34s %-38s %3ld %3ld %4ld\n", action, result.c_str(), b.minflt - a.minflt,
           b.majflt - a.majflt, b.pgmajfault - a.pgmajfault);
}

// Reads the 8-byte word at the start of a page through the mapping;
// the counters are sampled right before and right after the load.
static std::string read_word(const char *base, size_t index, counters &a, counters &b)
{
    char text[96];
    if (sigsetjmp(jump_env, 1) != 0) {
        b = sample();
        snprintf(text, sizeof text, "%s %s si_addr-base=%ld",
                 fault_sig == SIGBUS ? "SIGBUS" : "SIGSEGV",
                 fault_code == BUS_ADRERR ? "BUS_ADRERR" : "other",
                 (long)((const char *)fault_addr - base));
        return text;
    }
    a = sample();
    uint64_t word = *(const volatile uint64_t *)(base + index * page);
    b = sample();
    snprintf(text, sizeof text, "word 0x%lx", (unsigned long)word);
    return text;
}

static std::vector<unsigned char> residency(const char *base)
{
    std::vector<unsigned char> vec(file_size / page);
    mincore((void *)base, file_size, vec.data());
    return vec;
}

static bool pte_present(const char *base, size_t index)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    uint64_t entry = 0;
    off_t off = (off_t)(((uintptr_t)base / page + index) * sizeof entry);
    if (pread(fd, &entry, sizeof entry, off) != sizeof entry) entry = 0;
    close(fd);
    return (entry >> 63) & 1;
}

static std::string ranges(const std::vector<unsigned char> &vec)
{
    std::string text;
    for (size_t i = 0; i < vec.size();) {
        if (!(vec[i] & 1)) { i++; continue; }
        size_t j = i;
        while (j + 1 < vec.size() && (vec[j + 1] & 1)) j++;
        text += (text.empty() ? "" : ",") + std::to_string(i) + "-" + std::to_string(j);
        i = j + 1;
    }
    return text.empty() ? "none" : text;
}

static int write_pattern(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    std::vector<uint64_t> chunk(page / 8);
    for (size_t off = 0; off < file_size; off += page) {
        for (size_t i = 0; i < chunk.size(); i++) chunk[i] = off + i * 8;
        if (write(fd, chunk.data(), page) != (ssize_t)page) { perror("write"); return 1; }
    }
    fsync(fd);
    close(fd);
    printf("%s: %zu bytes written, each 8-byte word holds its own offset\n", path, file_size);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--write") == 0) return write_pattern(argv[2]);
    if (argc != 3) {
        fprintf(stderr, "usage: io_error --write FILE | FILE SWITCH_COMMAND\n");
        return 2;
    }
    const char *path = argv[1];

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);

    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    struct stat st;
    fstat(fd, &st);
    struct statfs fs;
    fstatfs(fd, &fs);
    char sys[96];
    snprintf(sys, sizeof sys, "/sys/class/bdi/%u:%u/read_ahead_kb", major(st.st_dev), minor(st.st_dev));
    long ra_kb = -1;
    if (FILE *f = fopen(sys, "r")) { if (fscanf(f, "%ld", &ra_kb) != 1) ra_kb = -1; fclose(f); }
    printf("fs type 0x%lx (%s), block size %ld, device %u:%u read_ahead_kb %ld\n",
           (long)fs.f_type, fs.f_type == 0xEF53 ? "ext4" : "other", (long)fs.f_bsize,
           major(st.st_dev), minor(st.st_dev), ra_kb);
    printf("%s: %ld bytes, mapped MAP_SHARED PROT_READ\n", path, (long)st.st_size);
    vmstat_fd = open("/proc/vmstat", O_RDONLY);


    const char *base = (const char *)mmap(nullptr, file_size, PROT_READ, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) { perror("mmap"); return 1; }
    counters a, b;
    for (size_t i = 0; i < 32; i++) read_word(base, i, a, b);
    printf("read pages 0-31 through the mapping; switch: %s\n", argv[2]);
    fflush(stdout);
    int rc = system(argv[2]);
    std::vector<unsigned char> before = residency(base);
    printf("switch exit status %d; resident pages now (mincore): %s\n\n", WEXITSTATUS(rc),
           ranges(before).c_str());

    size_t cached = 0;
    for (size_t i = 32; i < before.size(); i++)
        if ((before[i] & 1) && !pte_present(base, i)) { cached = i; break; }
    bool far_clear = true;
    for (size_t i = far_page - 64; i < far_page + 64; i++)
        if (before[i] & 1) far_clear = false;

    printf("%-34s %-38s %3s %3s %4s\n", "row", "result", "min", "maj", "pgmajfault");
    char action[64];
    std::string result = read_word(base, cached, a, b);
    snprintf(action, sizeof action, "map: page %zu (cached, no PTE)", cached);
    row(action, result, a, b);

    result = read_word(base, far_page, a, b);
    snprintf(action, sizeof action, "map: page %zu (not cached%s)", far_page, far_clear ? ", +-64 too" : "");
    row(action, result, a, b);

    static char buffer[page];
    memset(buffer, 0, sizeof buffer);
    a = sample();
    errno = 0;
    ssize_t got = pread(fd, buffer, page, 12 << 20);
    int saved = errno;
    b = sample();
    char text[64];
    snprintf(text, sizeof text, "returns %zd, errno %s", got, saved == EIO ? "EIO" : strerror(saved));
    row("pread 4096 at 12 MiB", text, a, b);

    munmap((void *)base, file_size);
    close(fd);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra io_error.cpp -o io_error
truncate -s 64M usb.img
LOOP=$(sudo losetup --find --show usb.img)
sudo dmsetup create usbdisk --table "0 131072 linear $LOOP 0"
sudo mkfs.ext4 -q -b 4096 /dev/mapper/usbdisk
sudo mkdir -p usb && sudo mount /dev/mapper/usbdisk usb
sudo ./io_error --write usb/scan.log
# -> usb/scan.log: 16777216 bytes written, each 8-byte word holds its own offset
sudo umount usb && sudo mount /dev/mapper/usbdisk usb
sudo ./io_error usb/scan.log "dmsetup reload usbdisk --table '0 131072 error' && dmsetup resume usbdisk && udevadm settle && dmesg -C"; echo "exit status $?"
# -> fs type 0xef53 (ext4), block size 4096, device 252:0 read_ahead_kb 128
# -> usb/scan.log: 16777216 bytes, mapped MAP_SHARED PROT_READ
# -> read pages 0-31 through the mapping; switch: dmsetup reload usbdisk --table '0 131072 error' && dmsetup resume usbdisk && udevadm settle && dmesg -C
# -> switch exit status 0; resident pages now (mincore): 0-63
# ->
# -> row                                result                                 min maj pgmajfault
# -> map: page 32 (cached, no PTE)      word 0x20000                             1   0    0
# -> map: page 2048 (not cached, +-64 too) SIGBUS BUS_ADRERR si_addr-base=8388608   0   0    1
# -> pread 4096 at 12 MiB               returns -1, errno EIO                    0   0    0
# -> exit status 0
echo "kernel log lines since the switch: $(sudo dmesg | wc -l)"
# -> kernel log lines since the switch: 0
sudo umount usb; sudo dmsetup remove usbdisk; sudo losetup -d $LOOP; rm usb.img
```

</details>

Kết quả theo từng hàng:

- **Page có trong RAM**: đọc page 0-31 làm cache có page 0-63, do readahead như mục 3.4 (page 24 mang cờ `PG_readahead`). Page 32 có trong cache nhưng chưa có PTE. Đọc nó là một minor fault và ra đúng dữ liệu `0x20000`, dù thiết bị đã hỏng.
- **Page không có trong RAM**: đọc page 2048 gây SIGBUS `BUS_ADRERR`. `pgmajfault` tăng 1, nhưng `getrusage()` không đếm fault nào.
- **`pread()`**: trả -1 với `errno` `EIO`. Process sống tiếp và tự quyết định làm gì.
- **Log của kernel**: không có dòng nào sau khi đổi bảng. Đó là đặc điểm của target `error`: `io_err_map()` chỉ trả `DM_MAPIO_KILL` ([dm-target.c dòng 194-197](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-target.c#L194-L197)), và device-mapper kết thúc bio với lỗi mà không in gì. Dòng "I/O error, dev ..." của tầng block chỉ được in khi một request của blk-mq kết thúc với lỗi ([blk-mq.c dòng 918-921](https://github.com/torvalds/linux/blob/v6.8/block/blk-mq.c#L918-L921)). Lab không thử thiết bị thật, nên không biết USB thật in gì.

Đường đi của SIGBUS trong `filemap_fault()`: không thấy folio, kernel đếm `PGMAJFAULT`, read-around (thất bại), rồi tới nhãn `page_not_uptodate` và gọi `filemap_read_folio()` cho riêng page đó ([filemap.c dòng 3329-3346](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3329-L3346)). Lần đầu, fault thả lock (per-VMA lock trên x86) để chờ I/O và trả `VM_FAULT_RETRY` kèm `VM_FAULT_MAJOR`, nên lần chạy lại mang `FAULT_FLAG_TRIED` (mục 3.2). Lần thứ hai đọc lại thất bại và trả `VM_FAULT_SIGBUS`. `mm_account_fault()` không đếm fault trả `VM_FAULT_RETRY` hay lỗi ([memory.c dòng 5330-5331](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5330-L5331), [dòng 5347-5348](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5347-L5348)), nên `getrusage()` không thấy fault này. Đường `read()` thì trả số byte đã đọc được, hoặc lỗi nếu chưa đọc được byte nào ([filemap.c dòng 2673](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2673)).

> Chương trình đọc file trên thiết bị có thể bị rút (USB, ổ mạng) qua mmap phải xử lý SIGBUS, nếu không sẽ chết khi thiết bị biến mất. Với `read()`, lỗi là một giá trị trả về.

### 6.5. Thay file đang được map

Thay file bằng `rename()` an toàn với process đang map file cũ. Ghi đè tại chỗ thì không: process đang map đọc ra nội dung mới, hay nhận SIGBUS nếu file ngắn đi. Lý do là mapping gắn với inode, không gắn với tên file. `rename()` cho tên file trỏ tới inode mới, còn inode cũ sống tiếp vì VMA còn tham chiếu (mục 2.4). Ghi đè tại chỗ bằng `open(O_TRUNC)` thì cắt chính inode đang được map, nên kernel gỡ PTE như mục 6.3.

Chương trình dưới đây chạy bốn tình huống. Process R map `resources.pak` 64 KiB, mỗi word 4 byte là `VER1`, với `MAP_PRIVATE | PROT_READ`, và đọc mọi page. Một process con thay file bằng `rename()` (hàng 1) hay ghi đè tại chỗ (hàng 2a, 2b). Hàng 3a và 3b thay thư viện `libscan.so` trong lúc `scanner`, chương trình dùng thư viện đó, đang chạy. `scanner` gọi `scan_buffer()` của thư viện mỗi 20 ms và in một dòng heartbeat. Chương trình chính đọc 3 heartbeat trước khi thay thư viện, rồi đọc tiếp tối đa 10 heartbeat, tức khoảng 200 ms. Hàng 3a còn in các dòng maps của `libscan.so` trong `scanner`. Hàng 4 thử ghi vào chính file thực thi `scanner` đang chạy. Khối Code chứa ba file: thư viện, `scanner` và chương trình chính.

<details>
<summary>Code</summary>

```c
// libscan.so: scan_buffer() returns a checksum; SCAN_VERSION=2 adds an exported scan_header() in front of it, so scan_buffer() moves in the file. Build (as in the Output block):
//   gcc -O2 -Wall -Wextra -shared -fPIC -DSCAN_VERSION=1 libscan.c -o libscan_v1.so (and -DSCAN_VERSION=2 ... -o libscan_v2.so)
#include <stddef.h>
#include <stdint.h>

#if SCAN_VERSION == 2
uint32_t scan_header(const unsigned char *data, size_t size)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size && i < 64; i++) h = (h ^ data[i]) * 16777619u;
    return h;
}
#endif

uint32_t scan_buffer(const unsigned char *data, size_t size)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < size; i++) sum = sum * 31 + data[i];
#if SCAN_VERSION == 2
    sum ^= scan_header(data, size);
#endif
    return sum;
}
```

```c
// scanner: calls scan_buffer() from libscan.so in a loop and prints a heartbeat line every 20 ms. Build (as in the Output block):
//   gcc -O2 -Wall -Wextra scanner.c -o scanner -L. -lscan -Wl,-rpath,'$ORIGIN'
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

uint32_t scan_buffer(const unsigned char *data, size_t size);

int main(void)
{
    unsigned char data[4096];
    memset(data, 'x', sizeof data);
    for (unsigned beat = 1;; beat++) {
        printf("beat %u sum %08x\n", beat, (unsigned)scan_buffer(data, sizeof data));
        fflush(stdout);
        usleep(20000);
    }
}
```

```cpp
// Replacing a file another process has mapped: rename() keeps the old inode, rewriting in place changes or removes the mapper's pages, and only a running executable refuses writes. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra replace_mapped.cpp -o replace_mapped && ./replace_mapped (after building libscan_v1.so, libscan_v2.so and scanner)
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static const size_t page = 4096;

static sigjmp_buf jump_env;
static volatile sig_atomic_t fault_sig;
static volatile int fault_code;
static void *volatile fault_addr;

static void on_fault(int sig, siginfo_t *info, void *)
{
    fault_sig = sig;
    fault_code = info->si_code;
    fault_addr = info->si_addr;
    siglongjmp(jump_env, 1);
}

// 'size' bytes of "VER<n>" repeated, so every 4-byte aligned word reads "VER<n>".
static void write_version(const char *path, int flags, int version, size_t size)
{
    int fd = open(path, flags, 0644);
    std::string data;
    while (data.size() < size) data += "VER" + std::to_string(version);
    data.resize(size);
    if (write(fd, data.data(), size) != (ssize_t)size) perror("write");
    fsync(fd);
    close(fd);
}

// Reads 4 bytes at base+off through the mapping; a fault is caught and described.
static std::string read_at(const char *base, size_t off)
{
    char text[96];
    if (sigsetjmp(jump_env, 1) != 0) {
        snprintf(text, sizeof text, "%s %s si_addr-base=%ld",
                 fault_sig == SIGBUS ? "SIGBUS" : "SIGSEGV",
                 fault_code == BUS_ADRERR ? "BUS_ADRERR" : "other",
                 (long)((const char *)fault_addr - base));
        return text;
    }
    char copy[5];
    for (int i = 0; i < 4; i++) copy[i] = ((const volatile char *)base)[off + i];
    copy[4] = 0;
    return std::string("\"") + copy + "\"";
}

static std::string fresh_open(const char *path)
{
    char buf[5] = {0};
    int fd = open(path, O_RDONLY);
    if (pread(fd, buf, 4, 0) != 4) buf[0] = 0;
    close(fd);
    return std::string("\"") + buf + "\"";
}

// Permissions, path and inode of this process's mapping of a file, from /proc/self/maps.
static std::string maps_line(const char *name, unsigned long old_inode)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    std::string result = "not found";
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, name)) continue;
        line[strcspn(line, "\n")] = 0;
        char perms[8], offset[32], dev[16];
        unsigned long inode;
        int path_at = 0;
        sscanf(line, "%*s %7s %31s %15s %lu %n", perms, offset, dev, &inode, &path_at);
        result = std::string(perms) + " " + (line + path_at) + ", inode " +
                 (inode == old_inode ? "= v1 inode" : "!= v1 inode");
        break;
    }
    fclose(f);
    return result;
}

static unsigned long inode_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (unsigned long)st.st_ino : 0;
}

static void in_child(void (*action)())
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { action(); fflush(stdout); _exit(0); }
    waitpid(pid, nullptr, 0);
}

static void row(const char *action, const std::string &result)
{
    printf("  %-44s %s\n", action, result.c_str());
}

static const char *pak = "resources.pak";

static void rename_update()
{
    write_version("resources.pak.new", O_WRONLY | O_CREAT | O_TRUNC, 2, 16 * page);
    rename("resources.pak.new", pak);
}
static void copy_update_same_size() { write_version(pak, O_WRONLY | O_TRUNC, 2, 16 * page); }
static void copy_update_shorter() { write_version(pak, O_WRONLY | O_TRUNC, 2, 4 * page); }

// R maps resources.pak (v1, 64 KiB) MAP_PRIVATE and reads every page; an updater
// process replaces the file; R then reads through the same mapping.
static void pak_case(const char *title, void (*update)())
{
    printf("%s\n", title);
    write_version(pak, O_WRONLY | O_CREAT | O_TRUNC, 1, 16 * page);
    int fd = open(pak, O_RDONLY);
    const char *base = (const char *)mmap(nullptr, 16 * page, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    for (size_t i = 0; i < 16; i++) (void)*(const volatile char *)(base + i * page);
    unsigned long before = inode_of(pak);
    in_child(update);
    row("R maps line", maps_line(pak, before));
    row("the path now names", inode_of(pak) == before ? "the v1 inode" : "a new inode");
    row("R reads off 0", read_at(base, 0));
    row("R reads off 32768", read_at(base, 8 * page));
    row("fresh open() + pread off 0", fresh_open(pak));
    munmap((void *)base, 16 * page);
}

static const char *signal_name(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGTERM: return "SIGTERM";
    default: return "other";
    }
}

// Starts ./scanner with its stdout on a pipe; returns its pid.
static pid_t start_scanner(FILE **out)
{
    int fds[2];
    if (pipe(fds) != 0) return -1;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], 1);
        close(fds[0]);
        close(fds[1]);
        execl("./scanner", "scanner", (char *)nullptr);
        _exit(127);
    }
    close(fds[1]);
    *out = fdopen(fds[0], "r");
    return pid;
}

// The libscan.so lines of the scanner's /proc/<pid>/maps: address range, permissions, file offset.
static void scanner_maps(pid_t pid)
{
    char path[64], line[512];
    snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, "/libscan.so")) continue;
        char range[64], perms[8], offset[32];
        if (sscanf(line, "%63s %7s %31s", range, perms, offset) != 3) continue;
        row("scanner maps libscan.so", std::string(range) + " " + perms + " " + offset);
    }
    fclose(f);
}

// Runs the scanner, replaces the library with 'command' after 3 heartbeats
// (printing the scanner's libscan.so mappings first if show_maps is set),
// then reads up to 10 more heartbeats and reports how the scanner ended.
static void library_case(const char *title, const char *command, bool show_maps)
{
    printf("%s\n", title);
    if (system("rm -f libscan.so && cp libscan_v1.so libscan.so") != 0) return;
    FILE *out = nullptr;
    pid_t pid = start_scanner(&out);
    char line[128], before[128] = "", after[128] = "none";
    for (int i = 0; i < 3 && fgets(line, sizeof line, out); i++) snprintf(before, sizeof before, "%s", line);
    before[strcspn(before, "\n")] = 0;
    row("heartbeat before", before);
    if (show_maps) scanner_maps(pid);
    row("replace with", command);
    if (system(command) != 0) row("command", "failed");
    int beats = 0;
    while (beats < 10 && fgets(line, sizeof line, out)) {
        beats++;
        snprintf(after, sizeof after, "%s", line);
    }
    after[strcspn(after, "\n")] = 0;
    char text[96];
    snprintf(text, sizeof text, "%d (last: %s)", beats, after);
    row("heartbeats after the replacement", text);
    int status = 0;
    if (beats == 10) kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status))
        snprintf(text, sizeof text, "killed by %s%s", signal_name(WTERMSIG(status)),
                 beats == 10 ? " (sent by this program: it was still running)" : "");
    else
        snprintf(text, sizeof text, "exit status %d", WEXITSTATUS(status));
    row("scanner ended", text);
    fclose(out);
}

static void executable_case()
{
    printf("4. Write to the running ./scanner executable\n");
    if (system("rm -f libscan.so && cp libscan_v1.so libscan.so && cp scanner scanner.new") != 0) return;
    FILE *out = nullptr;
    pid_t pid = start_scanner(&out);
    char line[128];
    if (!fgets(line, sizeof line, out)) return;
    fflush(stdout);
    int rc = system("cp scanner.new scanner 2>&1");
    char text[96];
    snprintf(text, sizeof text, "exit status %d", WEXITSTATUS(rc));
    row("cp scanner.new scanner", text);
    errno = 0;
    int fd = open("scanner", O_WRONLY);
    snprintf(text, sizeof text, "returns %d, errno %s", fd, errno == ETXTBSY ? "ETXTBSY" : strerror(errno));
    row("open(\"scanner\", O_WRONLY)", text);
    snprintf(text, sizeof text, "returns %d", rename("scanner.new", "scanner"));
    row("rename(\"scanner.new\", \"scanner\")", text);
    int beats = 0;
    while (beats < 3 && fgets(line, sizeof line, out)) beats++;
    snprintf(text, sizeof text, "%d more heartbeats", beats);
    row("scanner after the rename", text);
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
    fclose(out);
}

int main()
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGSEGV, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);
    struct statfs fs;
    statfs(".", &fs);
    printf("fs type 0x%lx (%s); R = this process, the updater is a child process\n\n",
           (long)fs.f_type, fs.f_type == 0xEF53 ? "ext4" : "other");

    pak_case("1. rename(): updater writes resources.pak.new (v2), fsync, rename over", rename_update);
    pak_case("2a. in place: open(O_WRONLY|O_TRUNC) + write v2, same size 64 KiB", copy_update_same_size);
    pak_case("2b. in place: open(O_WRONLY|O_TRUNC) + write v2, 16 KiB", copy_update_shorter);
    library_case("3a. cp libscan_v2.so over libscan.so while ./scanner runs",
                 "cp libscan_v2.so libscan.so", true);
    library_case("3b. write libscan.so.dpkg-new, rename over libscan.so",
                 "cp libscan_v2.so libscan.so.dpkg-new && mv libscan.so.dpkg-new libscan.so", false);
    executable_case();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -Wextra -shared -fPIC -DSCAN_VERSION=1 libscan.c -o libscan_v1.so
gcc -O2 -Wall -Wextra -shared -fPIC -DSCAN_VERSION=2 libscan.c -o libscan_v2.so
nm -A libscan_v1.so libscan_v2.so | grep ' T '
# -> libscan_v1.so:0000000000001100 T scan_buffer
# -> libscan_v2.so:0000000000001160 T scan_buffer
# -> libscan_v2.so:0000000000001120 T scan_header
objdump -d -z --start-address=0x1100 --stop-address=0x1102 libscan_v2.so | tail -n 1 | expand
# ->     1100:       00 00                   add    %al,(%rax)
readelf -lW libscan_v1.so | grep -E '^ +(Type|LOAD)'
# ->   Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align
# ->   LOAD           0x000000 0x0000000000000000 0x0000000000000000 0x0004b8 0x0004b8 R   0x1000
# ->   LOAD           0x001000 0x0000000000001000 0x0000000000001000 0x000141 0x000141 R E 0x1000
# ->   LOAD           0x002000 0x0000000000002000 0x0000000000002000 0x000098 0x000098 R   0x1000
# ->   LOAD           0x002e68 0x0000000000003e68 0x0000000000003e68 0x0001a0 0x0001a8 RW  0x1000
cp libscan_v1.so libscan.so && gcc -O2 -Wall -Wextra scanner.c -o scanner -L. -lscan -Wl,-rpath,'$ORIGIN'
g++ -std=c++17 -O2 -Wall -Wextra replace_mapped.cpp -o replace_mapped && ./replace_mapped
# -> fs type 0xef53 (ext4); R = this process, the updater is a child process
# ->
# -> 1. rename(): updater writes resources.pak.new (v2), fsync, rename over
# ->   R maps line                                  r--p /srv/mmap/resources.pak (deleted), inode = v1 inode
# ->   the path now names                           a new inode
# ->   R reads off 0                                "VER1"
# ->   R reads off 32768                            "VER1"
# ->   fresh open() + pread off 0                   "VER2"
# -> 2a. in place: open(O_WRONLY|O_TRUNC) + write v2, same size 64 KiB
# ->   R maps line                                  r--p /srv/mmap/resources.pak, inode = v1 inode
# ->   the path now names                           the v1 inode
# ->   R reads off 0                                "VER2"
# ->   R reads off 32768                            "VER2"
# ->   fresh open() + pread off 0                   "VER2"
# -> 2b. in place: open(O_WRONLY|O_TRUNC) + write v2, 16 KiB
# ->   R maps line                                  r--p /srv/mmap/resources.pak, inode = v1 inode
# ->   the path now names                           the v1 inode
# ->   R reads off 0                                "VER2"
# ->   R reads off 32768                            SIGBUS BUS_ADRERR si_addr-base=32768
# ->   fresh open() + pread off 0                   "VER2"
# -> 3a. cp libscan_v2.so over libscan.so while ./scanner runs
# ->   heartbeat before                             beat 3 sum 9f780000
# ->   scanner maps libscan.so                      79ff79657000-79ff79658000 r--p 00000000
# ->   scanner maps libscan.so                      79ff79658000-79ff79659000 r-xp 00001000
# ->   scanner maps libscan.so                      79ff79659000-79ff7965a000 r--p 00002000
# ->   scanner maps libscan.so                      79ff7965a000-79ff7965b000 r--p 00002000
# ->   scanner maps libscan.so                      79ff7965b000-79ff7965c000 rw-p 00003000
# ->   replace with                                 cp libscan_v2.so libscan.so
# ->   heartbeats after the replacement             0 (last: none)
# ->   scanner ended                                killed by SIGSEGV
# -> 3b. write libscan.so.dpkg-new, rename over libscan.so
# ->   heartbeat before                             beat 3 sum 9f780000
# ->   replace with                                 cp libscan_v2.so libscan.so.dpkg-new && mv libscan.so.dpkg-new libscan.so
# ->   heartbeats after the replacement             10 (last: beat 13 sum 9f780000)
# ->   scanner ended                                killed by SIGTERM (sent by this program: it was still running)
# -> 4. Write to the running ./scanner executable
# -> cp: cannot create regular file 'scanner': Text file busy
# ->   cp scanner.new scanner                       exit status 1
# ->   open("scanner", O_WRONLY)                    returns -1, errno ETXTBSY
# ->   rename("scanner.new", "scanner")             returns 0
# ->   scanner after the rename                     3 more heartbeats
sudo dmesg | grep -o 'segfault at .* in libscan.so\[[0-9a-f]*+[0-9a-f]*\]' | tail -n 1
# -> segfault at 0 ip 000079ff79658100 sp 00007ffcdf126ed8 error 6 in libscan.so[79ff79658000+1000]
printf '%#x\n' $((0x79ff79658100 - 0x79ff79658000 + 0x1000))
# -> 0x1100
```

</details>

Từng hàng:

- **1, `rename()`**: dòng maps của R ghi `(deleted)` và trỏ tới inode cũ. R vẫn đọc `VER1`, còn `open()` mới đọc `VER2`.
- **2a, ghi đè tại chỗ, cùng cỡ**: R đọc `VER2`, dù mapping là `MAP_PRIVATE` và vẫn trỏ tới inode cũ. `O_TRUNC` cắt file về 0, kernel gỡ PTE của R, và lần đọc sau nạp nội dung mới. `MAP_PRIVATE` không bảo vệ page mà R chưa ghi (mục 5.2).
- **2b, ghi đè tại chỗ, file ngắn hơn**: R đọc `VER2` ở offset 0 và nhận SIGBUS ở offset 32768.
- **3a, `cp` đè lên `libscan.so` đang dùng**: `cp` mở file đích với `O_TRUNC` như hàng 2a, nên kernel gỡ PTE của page code trong `scanner`, và lần chạy sau nạp page từ nội dung mới. `scanner` không in thêm heartbeat nào và chết vì SIGSEGV. Lời gọi vẫn nhảy tới địa chỉ cũ của `scan_buffer`, chạy byte của bản mới, ghi vào địa chỉ 0, và nhận SIGSEGV.
- **3b, ghi `libscan.so.dpkg-new` rồi `mv` đè lên**: `scanner` chạy tiếp với thư viện cũ (thêm 10 heartbeat, checksum không đổi), cho tới khi chương trình dừng nó bằng SIGTERM.
- **4, file thực thi đang chạy**: `cp` thất bại với "Text file busy", `open(O_WRONLY)` trả `ETXTBSY`, còn `rename()` thành công và `scanner` chạy tiếp.

Dòng `segfault` của kernel cho biết lệnh lỗi nằm ở đâu trong file. `ip` là địa chỉ của lệnh. Phần `libscan.so[79ff79658000+1000]` do `print_vma_addr()` in ra: địa chỉ đầu của VMA chứa `ip`, rồi cỡ của VMA, ở đây 0x1000 byte ([memory.c dòng 6063-6065](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L6063-L6065)). Số sau dấu `+` không phải offset trong file. Offset của VMA trong file là cột thứ ba của dòng maps có cùng địa chỉ đầu, `r-xp 00001000` ([task_mmu.c dòng 280](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L280)). Nó khớp `LOAD` thứ hai của `readelf`, đoạn code có offset 0x1000 và cờ `R E`. Offset của lệnh trong file là `ip` trừ đầu VMA cộng offset của VMA, tức 0x1100 (dòng `printf`). Đó là chỗ `scan_buffer` nằm trong bản v1 (`nm`). Trong bản v2, offset 0x1100 chứa `00 00`, tức lệnh `add %al,(%rax)` (`objdump`).

Kernel chỉ chặn ghi vào file thực thi đang chạy. Khi `execve()` mở file, `do_open_execat()` gọi `deny_write_access()` ([exec.c dòng 943](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L943-L945)). Hàm này làm `i_writecount` của inode âm, và mọi lần mở để ghi sau đó nhận `ETXTBSY` từ `get_write_access()` ([fs.h dòng 2874-2883](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L2874-L2883)). Thư viện thì không có cơ chế này. Kernel bỏ qua `MAP_DENYWRITE` đến từ user space từ sau Linux 2.0 ([mmap(2)](https://manpages.ubuntu.com/manpages/noble/en/man2/mmap.2.html), mục `MAP_DENYWRITE`), nên thư viện mà ld.so hay `dlopen()` map chưa bao giờ được chặn ghi. Trước 5.15, chỉ thư viện nạp qua lời gọi cũ `uselib()` và trình thông dịch ELF mà kernel map lúc `execve()` có cờ này. Linux 5.15 bỏ nốt hai chỗ đó ([merge denywrite-for-5.15](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=49624efa65ac9889f4e7c7b2452b2e6ce42ba37d)), và từ đó cờ không còn tác dụng ở đâu, như hàng 17 của mục 2.3. Ở Linux 6.11, chính quy tắc `ETXTBSY` cho file thực thi cũng bị bỏ ([commit 2a010c412853](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=2a010c41285345da60cece35575b4e0af7e7bf44)), rồi được khôi phục ở 6.13 ([commit 3b832035387f](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=3b832035387ff508fdcf0fba66701afc78f79e3d)).

> Thay file mà process khác có thể đang map, kể cả thư viện và file dữ liệu, thì ghi file mới bên cạnh, `fsync()`, rồi `rename()` đè lên. dpkg cài mọi file theo cách này (mục 11.3). Cách di chuyển file mà không ghi đè có ở [inode.md mục 13.3](../../filesystem/inode/inode.md#133-di-chuyển-không-ghi-đè).

## 7. Mapping anonymous

Mapping anonymous không có file. Page của nó mới tạo ra toàn số 0, và chỉ được cấp ở lần chạm đầu. Phần lớn cơ chế của nó đã có ở các note khác:

<div align="center">

| Kiểu | Cơ chế | Ở đâu |
|:---|:---|:---|
| `MAP_PRIVATE \| MAP_ANONYMOUS` | Page cấp khi fault, như heap và stack | [paging.md mục 4](../paging/paging.md#4-demand-paging) |
| `MAP_SHARED \| MAP_ANONYMOUS` | Một file shmem không tên (`/dev/zero (deleted)` trong maps), chia sẻ qua `fork()` | [shared_memory.md mục 2.2](../../multithread/process/ipc/shared_memory/shared_memory.md#22-file-shmem-của-bốn-api), [mục 3.1](../../multithread/process/ipc/shared_memory/shared_memory.md#31-map_shared--map_anonymous-trước-fork) |
| Khối lớn của `malloc()` | Khối từ `mmap_threshold` trở lên (lúc đầu 128 KiB) là một mapping anonymous riêng | [virtual_memory.md mục 5.2](../virtual_memory/virtual_memory.md#52-khối-lớn-và-ngưỡng-mmap) |

</div>

Với `MAP_ANONYMOUS`, kernel không đọc `fd` ([mmap.c dòng 1402-1412](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1402-L1412)), và `do_mmap()` bỏ qua `offset` người gọi truyền vào: mapping shared nhận `pgoff` 0, mapping private nhận `pgoff` bằng số page của địa chỉ bắt đầu, `addr >> PAGE_SHIFT` ([dòng 1351-1371](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1351-L1371)). `mmap_region()` gọi `shmem_zero_setup()` cho mapping shared, và `vma_set_anonymous()` cho mapping private ([mmap.c dòng 2876-2882](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2876-L2882)). Mapping anonymous private có quyền ghi bị tính vào commit bộ nhớ như mapping private của file: hàng `anon` của lab mục 5.3 tăng `Committed_AS` 262144 KiB cho 256 MiB.

`MAP_HUGETLB` lấy page 2 MiB từ một pool dựng sẵn, `vm.nr_hugepages`. Khác với page thường, huge page được giữ trước (reserve) ngay lúc `mmap()`: nếu pool không đủ cho cả mapping, `mmap()` thất bại với `ENOMEM`. Với `MAP_ANONYMOUS | MAP_HUGETLB`, `ksys_mmap_pgoff()` tạo một file không tên trên hugetlbfs ([mmap.c dòng 1413-1431](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1413-L1431)), nên mapping đi đường của file, và `hugetlbfs_file_mmap()` giữ trước page. Chương trình dưới đây map 4 MiB, tức hai huge page, với các cỡ pool khác nhau, chạm từng page, và in các dòng `HugePages_*` của `/proc/meminfo` cùng các trường smaps của VMA sau mỗi bước.

<details>
<summary>Code</summary>

```cpp
// MAP_HUGETLB reserves huge pages at mmap() time; MAP_NORESERVE moves the failure to the fault (SIGBUS).
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra hugetlb_anon.cpp -o hugetlb_anon && ./hugetlb_anon [noreserve]
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

static sigjmp_buf jump_back;
static volatile sig_atomic_t bus_code;
static void *volatile bus_addr;

static void on_sigbus(int, siginfo_t *si, void *)
{
    bus_code = si->si_code;
    bus_addr = si->si_addr;
    siglongjmp(jump_back, 1);
}

static long read_kib_field(const char *path, const char *name, unsigned long vma_start)
{
    char line[256], want[32];
    snprintf(want, sizeof want, "%lx-", vma_start);
    bool in_vma = vma_start == 0;
    long value = -1;
    FILE *f = fopen(path, "r");
    while (fgets(line, sizeof line, f)) {
        if (vma_start && strncmp(line, want, strlen(want)) == 0) { in_vma = true; continue; }
        if (vma_start && in_vma && strchr("0123456789abcdef", line[0])) break;  // next VMA
        if (in_vma && strncmp(line, name, strlen(name)) == 0 && line[strlen(name)] == ':') {
            sscanf(line + strlen(name) + 1, "%ld", &value);
            break;
        }
    }
    fclose(f);
    return value;
}

static std::string sysctl_value(const char *name)
{
    char path[128], buf[64] = {};
    snprintf(path, sizeof path, "/proc/sys/vm/%s", name);
    FILE *f = fopen(path, "r");
    if (f && fgets(buf, sizeof buf, f)) buf[strcspn(buf, "\n")] = 0;
    if (f) fclose(f);
    return buf;
}

static void row(const char *step, const char *result, void *vma)
{
    printf("%-16s %-24s %5ld %4ld %4ld %4ld", step, result,
           read_kib_field("/proc/meminfo", "HugePages_Total", 0),
           read_kib_field("/proc/meminfo", "HugePages_Free", 0),
           read_kib_field("/proc/meminfo", "HugePages_Rsvd", 0),
           read_kib_field("/proc/meminfo", "HugePages_Surp", 0));
    if (vma) {
        unsigned long a = (unsigned long)vma;
        printf("  %6ld %5ld %8ld\n", read_kib_field("/proc/self/smaps", "KernelPageSize", a),
               read_kib_field("/proc/self/smaps", "Rss", a),
               read_kib_field("/proc/self/smaps", "Private_Hugetlb", a));
    } else {
        printf("  %6s %5s %8s\n", "-", "-", "-");
    }
}

int main(int argc, char **argv)
{
    bool noreserve = argc > 1 && strcmp(argv[1], "noreserve") == 0;
    const size_t huge = 2 << 20, len = 2 * huge;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | (noreserve ? MAP_NORESERVE : 0);
    printf("vm.nr_hugepages=%s vm.nr_overcommit_hugepages=%s vm.overcommit_memory=%s "
           "Hugepagesize=%ld kB\n",
           sysctl_value("nr_hugepages").c_str(), sysctl_value("nr_overcommit_hugepages").c_str(),
           sysctl_value("overcommit_memory").c_str(),
           read_kib_field("/proc/meminfo", "Hugepagesize", 0));
    printf("mmap(NULL, 4 MiB, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB%s)\n",
           noreserve ? "|MAP_NORESERVE" : "");
    printf("HugePages_* from /proc/meminfo; KPS, Rss, Hugetlb = smaps KernelPageSize, Rss, "
           "Private_Hugetlb (kB)\n");
    printf("%-16s %-24s %5s %4s %4s %4s  %6s %5s %8s\n", "step", "result", "Total", "Free",
           "Rsvd", "Surp", "KPS", "Rss", "Hugetlb");
    row("before mmap", "-", nullptr);
    char *p = (char *)mmap(nullptr, len, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) {
        row("mmap", strerrorname_np(errno), nullptr);
        return 0;
    }
    row("mmap", "ok", p);

    struct sigaction sa = {};
    sa.sa_sigaction = on_sigbus;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, nullptr);
    for (size_t i = 0; i < len / huge; i++) {
        char step[32], result[48];
        snprintf(step, sizeof step, "touch page %zu", i);
        if (sigsetjmp(jump_back, 1) == 0) {
            p[i * huge] = 1;
            snprintf(result, sizeof result, "ok");
        } else {
            snprintf(result, sizeof result, "SIGBUS %s +%ld MiB",
                     bus_code == BUS_ADRERR ? "BUS_ADRERR" : "other",
                     (long)(((char *)bus_addr - p) >> 20));
        }
        row(step, result, p);
    }
    munmap(p, len);
    row("munmap", "ok", nullptr);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra hugetlb_anon.cpp -o hugetlb_anon
sudo sysctl -w vm.nr_hugepages=0 && ./hugetlb_anon
# -> vm.nr_hugepages = 0
# -> vm.nr_hugepages=0 vm.nr_overcommit_hugepages=0 vm.overcommit_memory=0 Hugepagesize=2048 kB
# -> mmap(NULL, 4 MiB, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB)
# -> HugePages_* from /proc/meminfo; KPS, Rss, Hugetlb = smaps KernelPageSize, Rss, Private_Hugetlb (kB)
# -> step             result                   Total Free Rsvd Surp     KPS   Rss  Hugetlb
# -> before mmap      -                            0    0    0    0       -     -        -
# -> mmap             ENOMEM                       0    0    0    0       -     -        -
sudo sysctl -w vm.nr_hugepages=4 && ./hugetlb_anon
# -> vm.nr_hugepages = 4
# -> vm.nr_hugepages=4 vm.nr_overcommit_hugepages=0 vm.overcommit_memory=0 Hugepagesize=2048 kB
# -> mmap(NULL, 4 MiB, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB)
# -> HugePages_* from /proc/meminfo; KPS, Rss, Hugetlb = smaps KernelPageSize, Rss, Private_Hugetlb (kB)
# -> step             result                   Total Free Rsvd Surp     KPS   Rss  Hugetlb
# -> before mmap      -                            4    4    0    0       -     -        -
# -> mmap             ok                           4    4    2    0    2048     0        0
# -> touch page 0     ok                           4    3    1    0    2048     0     2048
# -> touch page 1     ok                           4    2    0    0    2048     0     4096
# -> munmap           ok                           4    4    0    0       -     -        -
sudo sysctl -w vm.nr_hugepages=1 && ./hugetlb_anon && ./hugetlb_anon noreserve
# -> vm.nr_hugepages = 1
# -> vm.nr_hugepages=1 vm.nr_overcommit_hugepages=0 vm.overcommit_memory=0 Hugepagesize=2048 kB
# -> mmap(NULL, 4 MiB, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB)
# -> HugePages_* from /proc/meminfo; KPS, Rss, Hugetlb = smaps KernelPageSize, Rss, Private_Hugetlb (kB)
# -> step             result                   Total Free Rsvd Surp     KPS   Rss  Hugetlb
# -> before mmap      -                            1    1    0    0       -     -        -
# -> mmap             ENOMEM                       1    1    0    0       -     -        -
# -> vm.nr_hugepages=1 vm.nr_overcommit_hugepages=0 vm.overcommit_memory=0 Hugepagesize=2048 kB
# -> mmap(NULL, 4 MiB, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB|MAP_NORESERVE)
# -> HugePages_* from /proc/meminfo; KPS, Rss, Hugetlb = smaps KernelPageSize, Rss, Private_Hugetlb (kB)
# -> step             result                   Total Free Rsvd Surp     KPS   Rss  Hugetlb
# -> before mmap      -                            1    1    0    0       -     -        -
# -> mmap             ok                           1    1    0    0    2048     0        0
# -> touch page 0     ok                           1    0    0    0    2048     0     2048
# -> touch page 1     SIGBUS BUS_ADRERR +2 MiB     1    0    0    0    2048     0     2048
# -> munmap           ok                           1    1    0    0       -     -        -
sudo sysctl -w vm.nr_hugepages=0
# -> vm.nr_hugepages = 0
```

</details>

Đọc theo cỡ pool:

- **Pool 0**: `mmap()` trả `ENOMEM`, cũng là hàng 36 ở mục 2.3. Pool mặc định là 0, nên `MAP_HUGETLB` thất bại trên máy chưa cấu hình pool.
- **Pool 4**: `mmap()` tăng `Rsvd` từ 0 lên 2 mà `Free` vẫn 4. Mỗi lần chạm chuyển một page từ trạng thái giữ trước sang đang dùng. Việc giữ trước nằm ở lời gọi `hugetlb_reserve_pages()` trong `hugetlbfs_file_mmap()` ([inode.c dòng 144-159](https://github.com/torvalds/linux/blob/v6.8/fs/hugetlbfs/inode.c#L144-L159)).
- **Pool 1**: mapping 2 page không giữ trước được, `mmap()` trả `ENOMEM` và không giữ phần nào.
- **Pool 1 với `MAP_NORESERVE`**: `mmap()` thành công mà không giữ trước ([mmap.c dòng 1382-1384](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1382-L1384)). Page đầu lấy page duy nhất của pool. Lần chạm page thứ hai không có page nào, và process nhận SIGBUS `BUS_ADRERR` ở offset 2 MiB.

Một chi tiết của smaps: `Rss` của VMA hugetlb là 0 ở mọi bước, vì smaps không cộng huge page của hugetlb vào `Rss`. Bộ nhớ của nó nằm ở `Private_Hugetlb`, tăng 2048 kB mỗi lần chạm ([task_mmu.c dòng 741-744](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L741-L744)). Huge page và TLB có ở [paging.md mục 3.4](../paging/paging.md#34-tlb-và-huge-page).

## 8. Nạp trước và gợi ý cho kernel

Mặc định, mapping chỉ nạp page khi bị chạm. Mục này nói các cách nạp page sẵn, và các gợi ý để kernel đọc trước hay bỏ page cho đúng với cách ứng dụng truy cập.

### 8.1. `MAP_POPULATE`

`MAP_POPULATE` chạm mọi page của mapping ngay trong `mmap()`. Sau khi `do_mmap()` xong và `mmap_lock` đã được thả, `vm_mmap_pgoff()` gọi `mm_populate()` (mục 2.2). Hàm này đi qua `__mm_populate()` tới `populate_vma_page_range()`, và gây fault cho từng page bằng cơ chế get_user_pages ([gup.c dòng 1614-1683](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1614-L1683)). Có một quy tắc dễ bỏ sót ở đó:

```cpp
// mm/gup.c, populate_vma_page_range()
/*
 * We want to touch writable mappings with a write fault in order
 * to break COW, except for shared mappings because these don't COW
 * and we would not want to dirty them for nothing.
 */
if ((vma->vm_flags & (VM_WRITE | VM_SHARED)) == VM_WRITE)
        gup_flags |= FOLL_WRITE;
```

Với mapping `MAP_PRIVATE | PROT_WRITE`, `MAP_POPULATE` gây fault ghi ở mọi page, tức chép cả file vào bộ nhớ anonymous.

`madvise(MADV_POPULATE_READ)` và `madvise(MADV_POPULATE_WRITE)` làm việc tương tự trên một dải có sẵn, với kiểu fault chọn rõ ràng. Chúng trả lỗi thay vì bỏ qua. Chương trình dưới đây so các cách nạp trên `scan.log` 64 MiB đã nằm trong cache. Mỗi hàng in thời gian của lời gọi (trung vị và min-max của 5 lần), số fault trong lời gọi, trạng thái page cache của file và các trường smaps. Hàng còn in số fault của một lượt đọc sau đó, và số KiB `fdatasync()` ghi xuống đĩa. Hàng 8 thuộc mục 8.2.

<details>
<summary>Code</summary>

```cpp
// MAP_POPULATE, MADV_POPULATE_READ/WRITE and MADV_WILLNEED: faults, Rss, copies and dirty pages.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra populate.cpp -o populate && ./populate
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static const char *file_name = "scan.log";
static const long page = 4096;
static const long mib = 1024 * 1024;
static const long file_size = 64 * mib;
static const int reps = 5;

static void die(const char *what) {
    perror(what);
    exit(1);
}

struct counters {
    long call_min, call_maj, cached, file_dirty, rss, dirty, anon, read_min, read_maj, sync_kib;
    bool operator==(const counters &o) const {
        return memcmp(this, &o, sizeof o) == 0;
    }
};

static void faults(long &mn, long &mj) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    mn = ru.ru_minflt;
    mj = ru.ru_majflt;
}

// Pages of the whole file in the page cache, and how many of them are dirty (cachestat, Linux 6.5+).
static struct cachestat file_cache(int fd) {
    struct cachestat_range range = {0, 0};  // len 0: up to the end of the file
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return cs;
}

static long vda_write_sectors() {
    std::ifstream in("/sys/block/vda/stat");
    long f[7];
    for (long &x : f) in >> x;
    return f[6];
}

static void smaps_of(const char *map, long &rss, long &dirty, long &anon) {
    char start[32];
    snprintf(start, sizeof start, "%lx-", (unsigned long)map);
    std::ifstream in("/proc/self/smaps");
    std::string line;
    bool inside = false;
    while (std::getline(in, line)) {
        if (line.find('-') < 16 && line.find(' ') > line.find('-'))
            inside = line.compare(0, strlen(start), start) == 0;
        if (!inside) continue;
        std::istringstream f(line);
        std::string key;
        long kb;
        f >> key >> kb;
        if (key == "Rss:") rss = kb;
        if (key == "Private_Dirty:") dirty = kb;
        if (key == "Anonymous:") anon = kb;
    }
}

static double now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

struct config {
    const char *label;
    int prot, flags, advice;
    bool cold;
    long map_len;
};

// One run of one row (counters in r); returns the time of the mmap() or madvise() call in ms.
static double run(int fd, const config &c, counters &r) {
    r = counters{};
    if (c.cold && posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) != 0) die("fadvise");
    long m0, j0, m1, j1;
    faults(m0, j0);
    double t0 = now_ms();
    char *map = (char *)mmap(nullptr, c.map_len, c.prot, c.flags, fd, 0);
    if (map == MAP_FAILED) die(c.label);
    if (c.advice >= 0) {
        faults(m0, j0);
        t0 = now_ms();
        if (madvise(map, c.map_len, c.advice) != 0) die("madvise");
    }
    double ms = now_ms() - t0;
    faults(m1, j1);
    r.call_min = m1 - m0;
    r.call_maj = j1 - j0;
    if (c.advice == MADV_WILLNEED) sleep(1);
    struct cachestat cs = file_cache(fd);
    r.cached = cs.nr_cache;
    r.file_dirty = cs.nr_dirty;
    smaps_of(map, r.rss, r.dirty, r.anon);
    faults(m0, j0);
    for (long off = 0; off < file_size; off += page) (void)*(volatile char *)(map + off);
    faults(m1, j1);
    r.read_min = m1 - m0;
    r.read_maj = j1 - j0;
    long s0 = vda_write_sectors();
    fdatasync(fd);
    r.sync_kib = (vda_write_sectors() - s0) * 512 / 1024;
    munmap(map, c.map_len);
    return ms;
}

int main() {
    int fd = open(file_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    std::vector<char> buf(mib, 's');
    for (long off = 0; off < file_size; off += mib)
        if (write(fd, buf.data(), mib) != mib) die("write");
    fsync(fd);
    struct statfs sf;
    fstatfs(fd, &sf);
    std::ifstream ra("/sys/block/vda/queue/read_ahead_kb"), ms("/sys/block/vda/queue/max_sectors_kb");
    long ra_kb, max_kb;
    ra >> ra_kb;
    ms >> max_kb;
    printf("%s %ld MiB (%ld pages), fs magic 0x%lx, vda read_ahead_kb %ld, max_sectors_kb %ld\n",
           file_name, file_size / mib, file_size / page, (unsigned long)sf.f_type, ra_kb, max_kb);
    printf("warm = cached and clean before the call; cold = POSIX_FADV_DONTNEED first; %d runs per row\n",
           reps);

    long m, j;
    faults(m, j);  // first calls fault in the vDSO data and stack pages; keep them out of row 1
    now_ms();
    const int R = PROT_READ, RW = PROT_READ | PROT_WRITE;
    const config rows[] = {
        {"1 SHARED  r", R, MAP_SHARED, -1, false, file_size},
        {"2 SHARED  r  POPULATE", R, MAP_SHARED | MAP_POPULATE, -1, false, file_size},
        {"3 PRIVATE r  POPULATE", R, MAP_PRIVATE | MAP_POPULATE, -1, false, file_size},
        {"4 PRIVATE rw POPULATE", RW, MAP_PRIVATE | MAP_POPULATE, -1, false, file_size},
        {"5 PRIVATE rw POPULATE_READ", RW, MAP_PRIVATE, MADV_POPULATE_READ, false, file_size},
        {"6 PRIVATE rw POPULATE_WRITE", RW, MAP_PRIVATE, MADV_POPULATE_WRITE, false, file_size},
        {"7 SHARED  rw POPULATE_WRITE", RW, MAP_SHARED, MADV_POPULATE_WRITE, false, file_size},
        {"8a cold SHARED r", R, MAP_SHARED, -1, true, file_size},
        {"8 cold SHARED r WILLNEED+1s", R, MAP_SHARED, MADV_WILLNEED, true, file_size},
        {"9 SHARED r POPULATE 80 MiB", R, MAP_SHARED | MAP_POPULATE, -1, false, 80 * mib},
    };
    printf("%-28s %-20s %-9s %6s %6s %6s %6s %6s %-10s %6s\n", "row", "call ms med[min-max]",
           "call flt", "cached", "dirty", "Rss", "PvDirty", "Anon", "read flt", "fdsync");
    printf("%-28s %-20s %-9s %6s %6s %6s %6s %6s %-10s %6s\n", "", "", "min/maj", "pages", "pages",
           "KiB", "KiB", "KiB", "min/maj", "KiB");
    for (const config &c : rows) {
        std::vector<double> t;
        counters first{}, r{};
        bool same = true;
        for (int i = 0; i < reps; i++) {
            t.push_back(run(fd, c, r));
            if (i == 0) first = r;
            else same = same && r == first;
        }
        std::sort(t.begin(), t.end());
        char tm[32], cf[16], rf[16];
        snprintf(tm, sizeof tm, "%.2f[%.2f-%.2f]", t[reps / 2], t[0], t[reps - 1]);
        snprintf(cf, sizeof cf, "%ld/%ld", r.call_min, r.call_maj);
        snprintf(rf, sizeof rf, "%ld/%ld", r.read_min, r.read_maj);
        printf("%-28s %-20s %-9s %6ld %6ld %6ld %6ld %6ld %-10s %6ld%s\n", c.label, tm, cf, r.cached,
               r.file_dirty, r.rss, r.dirty, r.anon, rf, r.sync_kib, same ? "" : " (varied)");
    }
    // Same 80 MiB mapping, populated with madvise() instead of MAP_POPULATE.
    long len = 80 * mib, rss = 0, dirty = 0, anon = 0;
    char *map = (char *)mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap 80 MiB");
    int rc = madvise(map, len, MADV_POPULATE_READ);
    int err = errno;
    smaps_of(map, rss, dirty, anon);
    printf("9b SHARED r 80 MiB, MADV_POPULATE_READ: %s, Rss %ld KiB\n", rc ? strerror(err) : "ok", rss);
    munmap(map, len);
    close(fd);
    unlink(file_name);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra populate.cpp -o populate && ./populate
# -> scan.log 64 MiB (16384 pages), fs magic 0xef53, vda read_ahead_kb 128, max_sectors_kb 1280
# -> warm = cached and clean before the call; cold = POSIX_FADV_DONTNEED first; 5 runs per row
# -> row                          call ms med[min-max] call flt  cached  dirty    Rss PvDirty   Anon read flt   fdsync
# ->                                                   min/maj    pages  pages    KiB    KiB    KiB min/maj       KiB
# -> 1 SHARED  r                  0.00[0.00-0.02]      0/0        16384      0      0      0      0 1024/0          0
# -> 2 SHARED  r  POPULATE        1.52[1.49-1.57]      1024/0     16384      0  65536      0      0 0/0             0
# -> 3 PRIVATE r  POPULATE        1.53[1.51-1.56]      1024/0     16384      0  65536      0      0 0/0             0
# -> 4 PRIVATE rw POPULATE        15.67[15.45-24.86]   16384/0    16384      0  65536  65536  65536 0/0             0
# -> 5 PRIVATE rw POPULATE_READ   1.55[1.52-1.72]      1024/0     16384      0  65536      0      0 0/0             0
# -> 6 PRIVATE rw POPULATE_WRITE  15.51[15.42-15.53]   16384/0    16384      0  65536  65536  65536 0/0             0
# -> 7 SHARED  rw POPULATE_WRITE  8.69[8.65-8.88]      16384/0    16384  16384  65536  65536      0 0/0         65536
# -> 8a cold SHARED r             0.01[0.01-0.02]      0/0            0      0      0      0      0 1024/1          0
# -> 8 cold SHARED r WILLNEED+1s  0.19[0.18-0.20]      0/0          320      0      0      0      0 1024/1          0
# -> 9 SHARED r POPULATE 80 MiB   1.50[1.45-2.10]      1024/0     16384      0  65536      0      0 0/0             0
# -> 9b SHARED r 80 MiB, MADV_POPULATE_READ: Bad address, Rss 65536 KiB
```

</details>

Kết quả:

- **Nạp để đọc** (hàng 2, 3, 5): 1024 fault cho 16384 page, vì mỗi fault đọc còn map thêm 15 page bằng fault-around. Trung vị thời gian của lời gọi là 1.52 tới 1.55 ms, và lượt đọc sau không còn fault nào.
- **`MAP_PRIVATE` có quyền ghi với `MAP_POPULATE`** (hàng 4): 16384 fault ghi, `Anon` và `PvDirty` bằng 65536 KiB. Cả file đã được chép sang bộ nhớ anonymous, và lời gọi mất 15.67 ms so với 1.53 ms của hàng 3. `MADV_POPULATE_WRITE` cho cùng kết quả (hàng 6), còn `MADV_POPULATE_READ` trên cùng mapping chỉ map page cache (hàng 5).
- **`MAP_SHARED` với `MADV_POPULATE_WRITE`** (hàng 7): mọi page qua `.page_mkwrite` và thành dirty dù không byte nào đổi. `fdatasync()` sau đó ghi 65536 KiB xuống đĩa.
- **Nạp quá cuối file** (hàng 9 và 9b): map 80 MiB của file 64 MiB với `MAP_POPULATE` vẫn thành công, và `Rss` là 65536 KiB. Fault đầu tiên sau EOF trả `VM_FAULT_SIGBUS`, và `__mm_populate()` bỏ qua lỗi đó ([gup.c dòng 1787-1794](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1787-L1794)). `MADV_POPULATE_READ` trên cùng dải trả `EFAULT` ("Bad address") sau khi đã nạp 64 MiB trước EOF ([madvise.c dòng 946](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L946)).

> `MAP_POPULATE` không báo lỗi. Cần biết việc nạp có thành công không, ví dụ khi file có thể ngắn hơn mapping hay thiết bị có thể lỗi, thì dùng `MADV_POPULATE_READ` và kiểm giá trị trả về.

### 8.2. `madvise()`

`madvise()` gửi gợi ý về một dải địa chỉ. Với mapping file, các gợi ý hay dùng là:

<div align="center">

| Gợi ý | Việc kernel làm | Mục |
|:---|:---|:---|
| `MADV_SEQUENTIAL` | Đặt `VM_SEQ_READ`. Miss đọc trước như `read()` tuần tự | 3.4 |
| `MADV_RANDOM` | Đặt `VM_RAND_READ`. Miss chỉ đọc page cần dùng | 3.4 |
| `MADV_WILLNEED` | Đọc trước dải vào page cache, không map | 8.2 |
| `MADV_DONTNEED` | Gỡ PTE của dải. Mapping private mất bản chép riêng | 5.1, 8.2 |
| `MADV_PAGEOUT` | Đẩy page của dải ra khỏi RAM ngay | 8.2 |
| `MADV_POPULATE_READ`, `MADV_POPULATE_WRITE` | Gây fault đọc hay ghi cho cả dải, trả lỗi nếu thất bại | 8.1 |

</div>

Hai cờ đầu chỉ đổi cờ của VMA ([madvise.c dòng 1043-1048](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1043-L1048)). Tác dụng của chúng lên I/O đã đo ở mục 3.4: `MADV_RANDOM` đưa truy cập ngẫu nhiên 2048 page từ 62448 KiB xuống 8192 KiB đọc từ đĩa.

**`MADV_WILLNEED` chỉ đọc phần đầu của dải.** Với mapping file, nó gọi `vfs_fadvise(POSIX_FADV_WILLNEED)` ([madvise.c dòng 261-307](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L261-L307)), và đường đó tới `force_page_cache_ra()`. Hàm này cắt yêu cầu còn `max(bdi->io_pages, ra->ra_pages)` page tính từ đầu dải ([readahead.c dòng 317-323](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L317-L323)). `io_pages` lấy từ `max_sectors_kb` của thiết bị. Hàng 8 của lab mục 8.1 gọi `MADV_WILLNEED` cho cả file 64 MiB, và sau 1 giây chỉ 320 page có trong cache. Chương trình dưới đây đổi từng thông số của thiết bị để kiểm quy tắc đó:

<details>
<summary>Code</summary>

```cpp
// How many pages MADV_WILLNEED reads into the page cache for a cold 64 MiB mapping.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra willneed_count.cpp -o willneed_count && ./willneed_count
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <vector>

int main() {
    const long size = 64L << 20;
    int fd = open("scan.log", O_RDWR | O_CREAT | O_TRUNC, 0644);
    std::vector<char> buf(1 << 20, 's');
    for (long o = 0; o < size; o += 1 << 20)
        if (write(fd, buf.data(), buf.size()) < 0) return 1;
    fsync(fd);
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);  // cold: clean, unmapped pages leave the cache
    char *m = (char *)mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    madvise(m, size, MADV_WILLNEED);
    sleep(1);
    struct cachestat_range r = {0, 0};  // whole file
    struct cachestat cs = {};
    syscall(__NR_cachestat, fd, &r, &cs, 0);
    long ra, ms;
    std::ifstream("/sys/block/vda/queue/read_ahead_kb") >> ra;
    std::ifstream("/sys/block/vda/queue/max_sectors_kb") >> ms;
    printf("read_ahead_kb %4ld max_sectors_kb %4ld -> cached after WILLNEED: %llu pages\n", ra, ms,
           (unsigned long long)cs.nr_cache);
    unlink("scan.log");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra willneed_count.cpp -o willneed_count && ./willneed_count
# -> read_ahead_kb  128 max_sectors_kb 1280 -> cached after WILLNEED: 320 pages
echo 512 | sudo tee /sys/block/vda/queue/max_sectors_kb > /dev/null && ./willneed_count
# -> read_ahead_kb  128 max_sectors_kb  512 -> cached after WILLNEED: 128 pages
echo 1280 | sudo tee /sys/block/vda/queue/max_sectors_kb > /dev/null && echo 2048 | sudo tee /sys/block/vda/queue/read_ahead_kb > /dev/null && ./willneed_count
# -> read_ahead_kb 2048 max_sectors_kb 1280 -> cached after WILLNEED: 512 pages
echo 128 | sudo tee /sys/block/vda/queue/read_ahead_kb > /dev/null && ./willneed_count
# -> read_ahead_kb  128 max_sectors_kb 1280 -> cached after WILLNEED: 320 pages
```

</details>

320 page là 1280 KiB, đúng `max_sectors_kb`. Hạ `max_sectors_kb` xuống 512 thì còn 128 page. Nâng `read_ahead_kb` lên 2048 thì `ra_pages` 512 lớn hơn `io_pages` 320, và kết quả là 512 page. `POSIX_FADV_WILLNEED` đi qua cùng hàm, nên có cùng giới hạn.

**`MADV_DONTNEED` và `MADV_PAGEOUT`.** Chương trình dưới đây ghi `report.csv` 16 MiB qua mapping `MAP_SHARED` rồi gọi `MADV_DONTNEED`, sau đó làm lại với `MAP_PRIVATE`. Phần cuối gọi `MADV_PAGEOUT` trên hai file chỉ đọc: một file process sở hữu, một file của root. Cột `cached` và `dirty` lấy từ `cachestat()`, cột cuối là byte đầu của mỗi page đọc qua mapping.

<details>
<summary>Code</summary>

```cpp
// MADV_DONTNEED on shared and private file mappings, and MADV_PAGEOUT on a file you own or not.
// Setup (as in the Output block): resources.pak is a 16 MiB file owned by root, mode 0644.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra madvise_file.cpp -o madvise_file && ./madvise_file
#include <fcntl.h>
#include <linux/mman.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static const long page = 4096;
static const long mib = 1024 * 1024;
static const long size = 16 * mib;
static const long pages = size / page;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void smaps_of(const char *map, long &rss, long &dirty, long &anon) {
    char start[32];
    snprintf(start, sizeof start, "%lx-", (unsigned long)map);
    std::ifstream in("/proc/self/smaps");
    std::string line;
    bool inside = false;
    rss = dirty = anon = 0;
    while (std::getline(in, line)) {
        if (line.find('-') < 16 && line.find(' ') > line.find('-'))
            inside = line.compare(0, strlen(start), start) == 0;
        if (!inside) continue;
        std::istringstream f(line);
        std::string key;
        long kb;
        f >> key >> kb;
        if (key == "Rss:") rss = kb;
        if (key == "Private_Dirty:") dirty = kb;
        if (key == "Anonymous:") anon = kb;
    }
}

static struct cachestat file_cache(int fd) {
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return cs;
}

// Which bytes the first byte of each page holds, e.g. "4096 x W".
static std::string first_bytes(const char *map) {
    std::string out;
    char cur = 0;
    long run = 0;
    for (long i = 0; i <= pages; i++) {
        char c = i < pages ? map[i * page] : 0;
        if (i > 0 && (c != cur || i == pages)) {
            out += (out.empty() ? "" : " + ") + std::to_string(run) + " x " + cur;
            run = 0;
        }
        cur = c;
        run++;
    }
    return out;
}

static void row(const char *step, const char *map, int fd, const std::string &seen) {
    long rss, dirty, anon;
    smaps_of(map, rss, dirty, anon);
    struct cachestat cs = file_cache(fd);
    printf("%-34s %6ld %7ld %6ld %7llu %6llu%s%s\n", step, rss, dirty, anon,
           (unsigned long long)cs.nr_cache, (unsigned long long)cs.nr_dirty, seen.empty() ? "" : "  ",
           seen.c_str());
}

static void header(const char *title) {
    printf("%s\n%-34s %6s %7s %6s %7s %6s  %s\n", title, "step", "Rss", "PvDirty", "Anon", "cached",
           "dirty", "first byte of each page");
}

static std::string file_bytes(int fd) {
    std::vector<char> data(size);
    if (pread(fd, data.data(), size, 0) != size) die("pread");
    return first_bytes(data.data());
}

// Cached pages of the file, or -errno: cachestat() needs a file the caller owns or may write.
static long cached_pages(int fd) {
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) return -errno;
    return cs.nr_cache;
}

static std::string cached_text(long n) {
    if (n >= 0) return std::to_string(n);
    return n == -EPERM ? "EPERM" : strerror(-n);
}

static void pageout(const char *name) {
    int fd = open(name, O_RDONLY);
    if (fd < 0) die(name);
    fsync(fd);  // clean pages only: MADV_PAGEOUT does not write back dirty file pages
    struct stat st;
    fstat(fd, &st);
    struct passwd *pw = getpwuid(st.st_uid);
    char *map = (char *)mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    for (long i = 0; i < pages; i++) (void)*(volatile char *)(map + i * page);
    long rss, rss_after, dirty, anon;
    smaps_of(map, rss, dirty, anon);
    long before = cached_pages(fd);
    int rc = madvise(map, size, MADV_PAGEOUT);
    int err = errno;
    long after = cached_pages(fd);
    smaps_of(map, rss_after, dirty, anon);
    struct rusage r0, r1;
    getrusage(RUSAGE_SELF, &r0);
    for (long i = 0; i < pages; i++) (void)*(volatile char *)(map + i * page);
    getrusage(RUSAGE_SELF, &r1);
    printf("%-13s %-4s %04o  %-8s %5ld -> %-5ld  %ld/%-5ld  %s -> %s\n", name,
           pw ? pw->pw_name : "?", st.st_mode & 07777, rc ? strerror(err) : "0", rss, rss_after,
           r1.ru_minflt - r0.ru_minflt, r1.ru_majflt - r0.ru_majflt, cached_text(before).c_str(),
           cached_text(after).c_str());
    munmap(map, size);
    close(fd);
}

int main() {
    const char *name = "report.csv";
    int fd = open(name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    std::vector<char> buf(size, 'r');
    if (write(fd, buf.data(), size) != size) die("write");
    fsync(fd);
    struct statfs sf;
    fstatfs(fd, &sf);
    printf("%s %ld MiB (%ld pages) filled with r, fsync, fs magic 0x%lx; KiB from smaps, pages from cachestat\n",
           name, size / mib, pages, (unsigned long)sf.f_type);

    header("MAP_SHARED PROT_READ|PROT_WRITE:");
    char *map = (char *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap shared");
    for (long i = 0; i < pages; i++) map[i * page] = 'W';
    row("write W to every page", map, fd, "");
    if (madvise(map, size, MADV_DONTNEED) != 0) die("madvise");
    row("MADV_DONTNEED", map, fd, "");
    row("read back", map, fd, first_bytes(map));
    fsync(fd);
    row("fsync; file via pread", map, fd, file_bytes(fd));
    munmap(map, size);

    header("MAP_PRIVATE PROT_READ|PROT_WRITE:");
    map = (char *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) die("mmap private");
    for (long i = 0; i < pages; i++) map[i * page] = 'p';
    row("write p to every page", map, fd, "");
    if (madvise(map, size, MADV_DONTNEED) != 0) die("madvise");
    row("MADV_DONTNEED", map, fd, "");
    row("read back", map, fd, first_bytes(map));
    munmap(map, size);
    close(fd);

    printf("MAP_SHARED PROT_READ of an O_RDONLY fd, every page read, MADV_PAGEOUT, read again (caller %s):\n",
           getpwuid(getuid())->pw_name);
    printf("%-13s %-4s %-4s  %-8s %-14s %-10s %s\n", "file", "own", "mode", "madvise", "Rss KiB",
           "reread flt", "cachestat cached pages");
    pageout(name);
    pageout("resources.pak");
    unlink(name);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo dd if=/dev/urandom of=resources.pak bs=1M count=16 status=none
g++ -std=c++17 -O2 -Wall -Wextra madvise_file.cpp -o madvise_file && ./madvise_file
# -> report.csv 16 MiB (4096 pages) filled with r, fsync, fs magic 0xef53; KiB from smaps, pages from cachestat
# -> MAP_SHARED PROT_READ|PROT_WRITE:
# -> step                                  Rss PvDirty   Anon  cached  dirty  first byte of each page
# -> write W to every page               16384   16384      0    4096   4096
# -> MADV_DONTNEED                           0       0      0    4096   4096
# -> read back                           16384   16384      0    4096   4096  4096 x W
# -> fsync; file via pread               16384       0      0    4096      0  4096 x W
# -> MAP_PRIVATE PROT_READ|PROT_WRITE:
# -> step                                  Rss PvDirty   Anon  cached  dirty  first byte of each page
# -> write p to every page               16384   16384  16384    4096      0
# -> MADV_DONTNEED                           0       0      0    4096      0
# -> read back                           16384       0      0    4096      0  4096 x W
# -> MAP_SHARED PROT_READ of an O_RDONLY fd, every page read, MADV_PAGEOUT, read again (caller lab):
# -> file          own  mode  madvise  Rss KiB        reread flt cachestat cached pages
# -> report.csv    lab  0644  0        16384 -> 0      256/1      4096 -> 0
# -> resources.pak root 0644  0        16384 -> 16384  0/0      EPERM -> EPERM
```

</details>

Kết quả:

- **`MADV_DONTNEED` trên mapping shared không mất dữ liệu.** `Rss` về 0, nhưng 4096 page vẫn dirty trong cache. Folio đã được đánh dấu dirty từ fault ghi đầu tiên (mục 4.1), nên gỡ PTE không bỏ thay đổi nào. Đọc lại thấy `W`, và `fsync()` ghi `W` xuống file.
- **`MADV_DONTNEED` trên mapping private bỏ bản chép.** `Anon` về 0, đọc lại thấy nội dung file `W` thay cho `p`.
- **`MADV_PAGEOUT` chỉ có tác dụng với file mà process sở hữu hoặc có quyền ghi.** Với `report.csv` của chính process, `Rss` về 0, page cache về 0, và lượt đọc sau cần 256 minor fault và 1 major fault. Với `resources.pak` của root, lời gọi cũng trả 0 nhưng không làm gì: `Rss` giữ 16384 KiB và lượt đọc sau không có fault nào. Với mapping shared của file mà process không sở hữu và không có quyền ghi, `madvise_pageout()` trả 0 mà không làm gì ([madvise.c dòng 309-321](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L309-L321), [dòng 607-609](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L607-L609)). Trên kernel của VM, `cachestat()` cũng trả `EPERM` cho file của root, nên cột cache của hàng này in `EPERM`. Phép kiểm này đến từ bản vá "cachestat: fix page cache statistics permission checking" mà Ubuntu đưa vào kernel: `cachestat()` chỉ trả số liệu cho file mà process đã mở để ghi, sở hữu, hay có quyền ghi ([filemap.c dòng 4321-4329](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/filemap.c?h=Ubuntu-6.8.0-147.147#n4321), [dòng 4389-4392](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/filemap.c?h=Ubuntu-6.8.0-147.147#n4389)). `cachestat()` của v6.8 chỉ kiểm file hugetlbfs và `flags`, không kiểm quyền ([filemap.c dòng 4236-4245](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L4236-L4245)).

Kernel v6.8 có một lỗi ở `MADV_POPULATE_READ` và `MADV_POPULATE_WRITE`. Khi đọc page lỗi, chỗ mà `pread()` trả `EIO` và truy cập qua mapping nhận SIGBUS, fault trả `VM_FAULT_RETRY`, và hai lời gọi này thử lại mãi thay vì trả `EFAULT`. Bản 6.8.12 sửa lỗi này bằng cách cho `faultin_page_range()` đi qua `__get_user_pages_locked()` ([commit e87678c88551](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?h=v6.8.12&id=e87678c885510334d4ce17a011b7d1d33464b4f5)). Kernel của VM có bản sửa đó: `madvise_populate()` gọi `faultin_page_range()` ([madvise.c dòng 928](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/madvise.c?h=Ubuntu-6.8.0-147.147#n928)), và hàm này gọi `__get_user_pages_locked()` ([gup.c dòng 1633-1661](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/gup.c?h=Ubuntu-6.8.0-147.147#n1633)). Lab không gây lỗi đọc trong lúc nạp trước, nên không đo trường hợp này.

### 8.3. `posix_fadvise()`

`posix_fadvise(POSIX_FADV_DONTNEED)` không bỏ được page đang được map hay page dirty. Hàm gọi `mapping_try_invalidate()` ([fadvise.c dòng 113-172](https://github.com/torvalds/linux/blob/v6.8/mm/fadvise.c#L113-L172)), và với từng folio, `mapping_evict_folio()` chỉ bỏ folio sạch mà không ai map ([truncate.c dòng 279-294](https://github.com/torvalds/linux/blob/v6.8/mm/truncate.c#L279-L294)):

```cpp
// mm/truncate.c, mapping_evict_folio()
if (folio_test_dirty(folio) || folio_test_writeback(folio))
        return 0;
/* The refcount will be elevated if any page in the folio is mapped */
if (folio_ref_count(folio) >
                folio_nr_pages(folio) + folio_has_private(folio) + 1)
        return 0;
```

Với page dirty, `POSIX_FADV_DONTNEED` bắt đầu writeback mà không chờ, rồi mới thử bỏ page ([fadvise.c dòng 114-115](https://github.com/torvalds/linux/blob/v6.8/mm/fadvise.c#L114-L115)). Page nào ghi xong trước khi bị xét thì bị bỏ, page còn đang ghi thì ở lại. Chương trình dưới đây map nửa đầu của `scan.log` 64 MiB và gọi `POSIX_FADV_DONTNEED`. Sau đó nó ghi cả file qua mapping, `munmap()`, và gọi `POSIX_FADV_DONTNEED` không có `fsync()` trước. Cột `cache1`, `cache2` là số page của mỗi nửa có trong cache, `map1`, `map2` là số page có PTE. Phần cuối chạy lại trên thiết bị `dm-delay` làm mỗi lần ghi chậm 500 ms.

<details>
<summary>Code</summary>

```cpp
// POSIX_FADV_DONTNEED skips page cache pages that are mapped, dirty or under writeback.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra fadvise_mapped.cpp -o fadvise_mapped && ./fadvise_mapped
// An optional argument is the directory for scan.log (the Output block also uses a dm-delay disk).
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static const long page = 4096;
static const long mib = 1024 * 1024;
static const long size = 64 * mib;
static const long half = size / 2;

static void die(const char *what) {
    perror(what);
    exit(1);
}

static struct cachestat cache_range(int fd, long off, long len) {
    struct cachestat_range range = {(uint64_t)off, (uint64_t)len};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return cs;
}

// Pages of [map + off, map + off + len) whose PTE is present (/proc/self/pagemap bit 63).
static long mapped_pages(const char *map, long off, long len) {
    if (!map) return 0;
    int fd = open("/proc/self/pagemap", O_RDONLY);
    std::vector<uint64_t> e(len / page);
    if (pread(fd, e.data(), e.size() * 8, ((unsigned long)map + off) / page * 8) < 0) die("pagemap");
    close(fd);
    long n = 0;
    for (uint64_t v : e) n += v >> 63;
    return n;
}

static void row(const char *step, int fd, const char *map) {
    struct cachestat lo = cache_range(fd, 0, half), hi = cache_range(fd, half, half);
    printf("%-40s %6llu %6llu %6ld %6ld %6llu %6llu\n", step, (unsigned long long)lo.nr_cache,
           (unsigned long long)hi.nr_cache, mapped_pages(map, 0, half), mapped_pages(map, half, half),
           (unsigned long long)(lo.nr_dirty + hi.nr_dirty),
           (unsigned long long)(lo.nr_writeback + hi.nr_writeback));
}

static void dontneed(int fd) {
    if (posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) != 0) die("posix_fadvise");
}

static void warm(int fd) {
    std::vector<char> buf(mib);
    for (long off = 0; off < size; off += mib)
        if (pread(fd, buf.data(), mib, off) != mib) die("pread");
}

int main(int argc, char **argv) {
    std::string file_name = argc > 1 ? std::string(argv[1]) + "/scan.log" : "scan.log";
    int fd = open(file_name.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die("open");
    std::vector<char> buf(mib, 's');
    for (long off = 0; off < size; off += mib)
        if (write(fd, buf.data(), mib) != mib) die("write");
    fsync(fd);
    struct statfs sf;
    fstatfs(fd, &sf);
    printf("%s %ld MiB = 2 halves of %ld pages, fs magic 0x%lx, written + fsync (warm, clean)\n",
           file_name.c_str(), size / mib, half / page, (unsigned long)sf.f_type);
    printf("%-40s %6s %6s %6s %6s %6s %6s\n", "step", "cache1", "cache2", "map1", "map2", "dirty",
           "wback");

    char *map = (char *)mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap");
    for (long off = 0; off < half; off += page) (void)*(volatile char *)(map + off);
    row("MAP_SHARED r, read first half", fd, map);
    dontneed(fd);
    row("POSIX_FADV_DONTNEED, still mapped", fd, map);
    munmap(map, size);
    row("munmap", fd, nullptr);
    dontneed(fd);
    row("POSIX_FADV_DONTNEED again", fd, nullptr);

    warm(fd);
    map = (char *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) die("mmap rw");
    for (long off = 0; off < size; off += page) map[off] = 'W';
    munmap(map, size);
    row("pread all; MAP_SHARED rw write all; munmap", fd, nullptr);
    dontneed(fd);
    row("POSIX_FADV_DONTNEED, no fsync", fd, nullptr);
    fdatasync(fd);
    row("fdatasync", fd, nullptr);
    dontneed(fd);
    row("POSIX_FADV_DONTNEED again", fd, nullptr);
    close(fd);
    unlink(file_name.c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fadvise_mapped.cpp -o fadvise_mapped && ./fadvise_mapped
# -> scan.log 64 MiB = 2 halves of 8192 pages, fs magic 0xef53, written + fsync (warm, clean)
# -> step                                     cache1 cache2   map1   map2  dirty  wback
# -> MAP_SHARED r, read first half              8192   8192   8192      0      0      0
# -> POSIX_FADV_DONTNEED, still mapped          8192      0   8192      0      0      0
# -> munmap                                     8192      0      0      0      0      0
# -> POSIX_FADV_DONTNEED again                     0      0      0      0      0      0
# -> pread all; MAP_SHARED rw write all; munmap   8192   8192      0      0  16384      0
# -> POSIX_FADV_DONTNEED, no fsync                 0      0      0      0      0      0
# -> fdatasync                                     0      0      0      0      0      0
# -> POSIX_FADV_DONTNEED again                     0      0      0      0      0      0
for i in $(seq 20); do ./fadvise_mapped | grep 'no fsync'; done | awk '{n++; c=$4+$5; v[n]=c; z+=(c==0)} END {asort(v); s=""; for (i=1; i<=n; i++) s=s" "v[i]; printf "runs %d, runs with 0 pages left %d, pages left (sorted):%s\n", n, z, s}'
# -> runs 20, runs with 0 pages left 19, pages left (sorted): 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 2866
truncate -s 256M usb.img && LOOP=$(sudo losetup -f --show usb.img) && sudo modprobe dm-delay && sudo dmsetup create slow --table "0 $(sudo blockdev --getsz $LOOP) delay $LOOP 0 0 $LOOP 0 500" && sudo mkfs.ext4 -q /dev/mapper/slow && sudo mkdir -p /mnt/slow && sudo mount /dev/mapper/slow /mnt/slow && sudo chown $USER /mnt/slow
sudo dmsetup table slow | awk '{print "dm-delay: read delay", $6, "ms, write delay", $9, "ms"}'
# -> dm-delay: read delay 0 ms, write delay 500 ms
./fadvise_mapped /mnt/slow
# -> /mnt/slow/scan.log 64 MiB = 2 halves of 8192 pages, fs magic 0xef53, written + fsync (warm, clean)
# -> step                                     cache1 cache2   map1   map2  dirty  wback
# -> MAP_SHARED r, read first half              8192   8192   8192      0      0      0
# -> POSIX_FADV_DONTNEED, still mapped          8192      0   8192      0      0      0
# -> munmap                                     8192      0      0      0      0      0
# -> POSIX_FADV_DONTNEED again                     0      0      0      0      0      0
# -> pread all; MAP_SHARED rw write all; munmap   8192   8192      0      0  16384      0
# -> POSIX_FADV_DONTNEED, no fsync              8192   8192      0      0      0  16384
# -> fdatasync                                  8192   8192      0      0      0      0
# -> POSIX_FADV_DONTNEED again                     0      0      0      0      0      0
sudo umount /mnt/slow && sudo dmsetup remove slow && sudo losetup -d $(losetup -j usb.img | cut -d: -f1) && rm usb.img
```

</details>

Kết quả:

- **Page đang được map ở lại**: nửa đầu giữ 8192 page, nửa sau bị bỏ hết. Sau `munmap()`, cùng lời gọi bỏ được nửa đầu.
- **Page dirty phụ thuộc vào tốc độ đĩa**: trên đĩa của VM, 19 trong 20 lần chạy không còn page nào, một lần còn 2866 page. Trên `dm-delay`, cả 16384 page ở lại, đang được ghi (`wback` 16384).
- **`fdatasync()` rồi `POSIX_FADV_DONTNEED`**: bỏ hết page trên cả hai thiết bị.

`echo 1 > /proc/sys/vm/drop_caches` gọi `invalidate_mapping_pages()` cho từng inode ([drop_caches.c dòng 19-40](https://github.com/torvalds/linux/blob/v6.8/fs/drop_caches.c#L19-L40)). Hàm này chỉ bọc quanh chính `mapping_try_invalidate()` ([truncate.c dòng 546-550](https://github.com/torvalds/linux/blob/v6.8/mm/truncate.c#L546-L550)), nên `drop_caches` cũng để lại page đang được map và page dirty.

> Muốn bỏ một file khỏi page cache, ví dụ để đo với cache lạnh, hãy `munmap()` mọi mapping của nó, `fdatasync()`, rồi mới gọi `POSIX_FADV_DONTNEED`.

## 9. `munmap()` và TLB shootdown

`munmap()` không chỉ gỡ VMA. Nó xóa PTE, rồi phải chắc không CPU nào còn giữ bản dịch cũ trong TLB trước khi trả page cho kernel. CPU khác đang chạy thread của cùng process có thể còn giữ bản dịch đó. Kernel gửi interrupt giữa các CPU (inter-processor interrupt, IPI) để các CPU đó xóa TLB của mình. Việc này gọi là TLB shootdown. TLB có ở [paging.md mục 3.4](../paging/paging.md#34-tlb-và-huge-page).

### 9.1. Các bước của `munmap()`

<div align="center">

| Bước | Hàm | Việc làm |
|:---|:---|:---|
| 1 | `__vm_munmap()` ([mmap.c dòng 2980-3008](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2980-L3008)) | Lấy `mmap_lock` ở chế độ write |
| 2 | `do_vmi_munmap()` ([mmap.c dòng 2662-2704](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2662-L2704)) | `addr` phải căn page, `len` được làm tròn lên page. Dải không chứa VMA nào thì trả 0 |
| 3 | `do_vmi_align_munmap()` ([mmap.c dòng 2525-2545](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2525-L2545), [dòng 2619-2645](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2619-L2645)) | Tách VMA chỉ bị gỡ một phần, gỡ VMA khỏi cây, hạ `mmap_lock` xuống chế độ read |
| 4 | `unmap_region()` ([mmap.c dòng 2298-2320](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2298-L2320)) | `unmap_vmas()` xóa PTE và gom page cần trả. `free_pgtables()` gom page table không còn dùng |
| 5 | `tlb_finish_mmu()` ([mmu_gather.c dòng 360-398](https://github.com/torvalds/linux/blob/v6.8/mm/mmu_gather.c#L360-L398)) | Flush TLB, rồi mới trả page và page table đã gom |
| 6 | `remove_vma()` ([mmap.c dòng 137-149](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L137-L149)) | `fput()` bỏ tham chiếu tới file (mục 2.4) |

</div>

Thứ tự ở bước 5 là điểm mấu chốt. Nếu kernel trả page trước khi flush, một CPU còn bản dịch cũ có thể đọc hay ghi page đã được cấp cho việc khác. Vì vậy `tlb_flush_mmu()` gọi `tlb_flush_mmu_tlbonly()` trước `tlb_flush_mmu_free()` ([mmu_gather.c dòng 297-301](https://github.com/torvalds/linux/blob/v6.8/mm/mmu_gather.c#L297-L301)).

Bước 3 có một ca lỗi ít ai ngờ. Gỡ một khúc ở giữa VMA tách nó thành hai, tức thêm một VMA. Nếu process đã có `vm.max_map_count` VMA, `munmap()` thất bại với `ENOMEM`. Cách tách và gộp VMA có ở [vma.md mục 4.3](../virtual_memory/vma/vma.md#43-gộp-và-tách).

`munmap()` cũng không ghi page dirty của mapping shared xuống file. `zap_pte_range()` chỉ chuyển bit dirty của PTE sang folio, và folio chờ writeback như mục 4.3.

### 9.2. CPU nhận IPI

Bước 5 đi qua `tlb_flush()` của x86 tới `flush_tlb_mm_range()` ([tlb.h dòng 10-21](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/tlb.h#L10-L21), [tlb.c dòng 1001-1041](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L1001-L1041)). Hàm này quyết định flush kiểu gì và gửi IPI cho ai. Bảng dưới dùng hai khái niệm. `mm_cpumask(mm)` là tập CPU có thể còn bản dịch của process. CPU ở lazy TLB là CPU vẫn nằm trong tập đó nhưng tạm thời không chạy code user của process. Cả hai được giải thích kỹ ngay sau bảng.

<div align="center">

| Điều kiện | Kết quả | Source |
|:---|:---|:---|
| Không PTE nào bị xóa, không page table nào được trả | Không flush gì | [asm-generic/tlb.h dòng 454-456](https://github.com/torvalds/linux/blob/v6.8/include/asm-generic/tlb.h#L454-L456) |
| Dải dài hơn 33 page (`tlb_single_page_flush_ceiling`) | Flush cả TLB | [tlb.c dòng 947-957](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L947-L957), [dòng 1012-1015](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L1012-L1015) |
| Dải từ 33 page trở xuống | Lệnh `invlpg` cho từng page | [tlb.c dòng 861-891](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L861-L891) |
| Không CPU nào khác trong `mm_cpumask(mm)` | Chỉ flush CPU đang chạy | [tlb.c dòng 1029-1036](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L1029-L1036) |
| Có trả page table | IPI tới mọi CPU khác trong mask | [tlb.c dòng 934-935](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L934-L935) |
| Không trả page table | IPI tới CPU trong mask, trừ CPU ở lazy TLB | [tlb.c dòng 936-938](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L936-L938) |

</div>

Một CPU vào `mm_cpumask(mm)` khi chạy thread của process, và ra khỏi mask theo hai đường:

- **Chuyển sang process khác.** `switch_mm_irqs_off()` xóa CPU khỏi mask của process cũ ([tlb.c dòng 614-623](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L614-L623)).
- **Vào trạng thái idle sâu.** Trạng thái idle có cờ `CPUIDLE_FLAG_TLB_FLUSHED` làm mất nội dung TLB. Trên CPU của máy đo, đó là C6 và C10 ([intel_idle.c dòng 921-947](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c#L921-L947)). Trước khi vào, `cpuidle_enter_state()` gọi `leave_mm()` ([cpuidle.c dòng 239-240](https://github.com/torvalds/linux/blob/v6.8/drivers/cpuidle/cpuidle.c#L239-L240)), và CPU chuyển sang `init_mm` ([tlb.c dòng 302-321](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L302-L321)).

Khi CPU chuyển sang kernel thread hay idle nông, nó vẫn giữ page table của process và vẫn ở trong mask. Kernel chỉ đánh dấu CPU đó là lazy ([tlb.c dòng 678-684](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L678-L684)). CPU lazy không chạy code user, nên không cần IPI cho PTE vừa xóa: nó tự flush ở lần chuyển process sau. Page table bị trả thì khác. CPU lazy vẫn có thể đi qua page table đó khi truy cập bộ nhớ trước (speculative), nên kernel gửi IPI cho cả nó ([tlb.c dòng 924-938](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L924-L938)).

CPU gửi IPI cho mọi CPU đích một lượt, flush TLB của chính nó, rồi mới chờ các CPU đích xong ([smp.c dòng 836-839](https://github.com/torvalds/linux/blob/v6.8/kernel/smp.c#L836-L839), [dòng 842-848](https://github.com/torvalds/linux/blob/v6.8/kernel/smp.c#L842-L848), [dòng 850-857](https://github.com/torvalds/linux/blob/v6.8/kernel/smp.c#L850-L857)). Mỗi CPU nhận tăng bộ đếm `irq_tlb_count` ([tlb.c dòng 765-766](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L765-L766)), in ra ở hàng `TLB` của `/proc/interrupts` ([irq.c dòng 105-108](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/irq.c#L105-L108)).

Hình dưới gom các quy tắc trên vào một lần `munmap()` của thread chạy trên CPU 1, khi bốn CPU khác ở bốn trạng thái khác nhau.

<p align="center">
  <img src="images/tlb_shootdown.svg" alt="CPU 1 gọi munmap(): xóa PTE, gửi IPI một lượt, flush TLB của mình, chờ rồi trả page. CPU 3 chạy thread của process nên nhận IPI, CPU 6 ở lazy TLB chỉ nhận IPI khi có page table bị trả, còn CPU 8 ở idle sâu và CPU 10 chạy process khác đã ra khỏi mm_cpumask nên không nhận IPI">
</p>

### 9.3. Chi phí đo được

Lab này chạy trên máy host, không chạy trong VM, vì cần nhiều core vật lý và bộ đếm IPI thật. Thread chính chạy trên CPU 1. k thread phụ (helper) chạy trên CPU 3, 6, 8, 10, 0, mỗi CPU thuộc một P-core khác. Mỗi helper ở một trong ba chế độ:

- `spin`: chạy vòng lặp ở user space.
- `block`: ngủ trên condition variable suốt hàng đo.
- `nap`: ngủ 20 µs rồi thức dậy, lặp lại.

Mỗi lần lặp, thread chính map n page anonymous, ghi 1 byte vào mỗi page, rồi đo riêng `munmap()`. Cột `IPI` là số IPI TLB mà các CPU helper nhận cho mỗi `munmap()`, đếm từ hàng `TLB` của `/proc/interrupts`. Cột `other` là số đó ở các CPU còn lại. Cột `pt` là số lần `munmap()` trả page table trong 64 lần thử. Cột `C1E` và `C6+` là số lần CPU helper vào idle nông và idle sâu. Cột `rx` liệt kê mọi CPU nhận ít nhất 0.25 IPI TLB cho mỗi `munmap()` ở lượt chạy đầu. Mỗi hàng chạy trong một process mới. Mapping nằm trong một vùng `PROT_NONE` giữ sẵn, để nó không gộp với VMA bên cạnh: khi gộp, `munmap()` phải tách VMA, và thời gian phụ thuộc vào chỗ ASLR đặt mapping.

<details>
<summary>Code</summary>

```cpp
// Times munmap() and counts TLB shootdown IPIs while k sibling threads spin, nap or block.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread munmap_shootdown.cpp -o munmap_shootdown
//   taskset -c 0,1,3,6,8,10 ./munmap_shootdown
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum class helper_mode { none, spin, nap, block };

struct row_spec {
    int pages;
    int helpers;
    helper_mode mode;
    bool touch;
    int iters;
};

// Rows are compared in pairs that differ in exactly one input.
static const std::vector<row_spec> rows = {
    {1, 0, helper_mode::none, true, 20000},
    {1, 1, helper_mode::spin, true, 20000},
    {1, 3, helper_mode::spin, true, 20000},
    {1, 5, helper_mode::spin, true, 20000},
    {1, 3, helper_mode::block, true, 20000},
    {1, 3, helper_mode::nap, true, 20000},
    {1024, 3, helper_mode::nap, true, 1000},
    {1024, 3, helper_mode::block, true, 1000},
    {32, 1, helper_mode::spin, true, 20000},
    {33, 1, helper_mode::spin, true, 20000},
    {34, 1, helper_mode::spin, true, 20000},
    {33, 0, helper_mode::none, true, 20000},
    {34, 0, helper_mode::none, true, 20000},
    {1024, 1, helper_mode::spin, true, 1000},
    {1, 1, helper_mode::spin, false, 20000},
};

static const int main_cpu = 1;
static const int helper_cpus[] = {3, 6, 8, 10, 0};
static const int runs = 5;
static const long page = 4096;

static std::atomic<bool> stop_flag{false};
static std::atomic<int> ready_count{0};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

static std::string read_line(const std::string& path)
{
    std::ifstream in(path);
    std::string s;
    std::getline(in, s);
    return s;
}

static std::string load_average()
{
    std::string s = read_line("/proc/loadavg");
    return s.substr(0, s.find(' ', s.find(' ', s.find(' ') + 1) + 1));
}

static std::vector<long> read_tlb_row()
{
    std::ifstream in("/proc/interrupts");
    std::string line;
    std::vector<long> counts;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string tag;
        ss >> tag;
        if (tag != "TLB:")
            continue;
        long v;
        while (ss >> v)
            counts.push_back(v);
    }
    return counts;
}

// Entries into idle states summed over the given CPUs: [0] POLL and C1E, [1] C6 and deeper.
static std::vector<long> idle_entries(const std::vector<int>& cpus)
{
    std::vector<long> sum(2, 0);
    for (int c : cpus)
        for (int s = 0;; s++) {
            std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(c) +
                              "/cpuidle/state" + std::to_string(s);
            std::string name = read_line(dir + "/name");
            if (name.empty())
                break;
            bool deep = name != "POLL" && name != "C1E" && name != "C1";
            sum[deep] += std::atol(read_line(dir + "/usage").c_str());
        }
    return sum;
}

static bool own_vma(char* p, long len)
{
    std::ifstream in("/proc/self/maps");
    std::string line;
    unsigned long a = (unsigned long)p;
    while (std::getline(in, line)) {
        unsigned long s = std::stoul(line.substr(0, line.find('-')), nullptr, 16);
        unsigned long e = std::stoul(line.substr(line.find('-') + 1), nullptr, 16);
        if (s <= a && a < e)
            return s == a && e == a + len;
    }
    return false;
}

static long vm_pte_kb()
{
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line))
        if (line.rfind("VmPTE:", 0) == 0)
            return std::atol(line.c_str() + 6);
    return -1;
}

static void pin_self(int cpu)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
        std::perror("pthread_setaffinity_np");
        std::exit(1);
    }
}

static void* spin_helper(void* arg)
{
    pin_self(*static_cast<int*>(arg));
    ready_count.fetch_add(1);
    while (!stop_flag.load(std::memory_order_relaxed)) {
    }
    return nullptr;
}

// Sleeps 20 us at a time: idle periods too short for C6 (target residency 420 us).
static void* nap_helper(void* arg)
{
    pin_self(*static_cast<int*>(arg));
    prctl(PR_SET_TIMERSLACK, 1UL);
    ready_count.fetch_add(1);
    const timespec nap = {0, 20000};
    while (!stop_flag.load(std::memory_order_relaxed))
        nanosleep(&nap, nullptr);
    return nullptr;
}

static void* block_helper(void* arg)
{
    pin_self(*static_cast<int*>(arg));
    pthread_mutex_lock(&lock);
    ready_count.fetch_add(1);
    while (!stop_flag.load())
        pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
    return nullptr;
}

static long now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

// Every mapping goes to the same address inside a PROT_NONE window: its neighbours are
// PROT_NONE, so it never merges with another VMA and munmap() never has to split one.
static char* slot = nullptr;

static void reserve_window()
{
    const long window = 16L << 20, pmd = 2L << 20;
    void* w = mmap(nullptr, window, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (w == MAP_FAILED) {
        std::perror("mmap window");
        std::exit(1);
    }
    unsigned long aligned = ((unsigned long)w + pmd - 1) & ~(pmd - 1);
    slot = (char*)(aligned + pmd + 16 * page);
}

static char* map_pages(int pages, bool touch)
{
    void* p = mmap(slot, pages * page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) {
        std::perror("mmap");
        std::exit(1);
    }
    char* c = static_cast<char*>(p);
    if (touch)
        for (int i = 0; i < pages; i++)
            c[i * page] = 1;
    return c;
}

template <typename T>
static T median_of(std::vector<T> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

static const char* mode_name(helper_mode m)
{
    switch (m) {
    case helper_mode::spin:
        return "spin";
    case helper_mode::nap:
        return "nap";
    case helper_mode::block:
        return "block";
    default:
        return "-";
    }
}

static void* (*helper_fn(helper_mode m))(void*)
{
    if (m == helper_mode::spin)
        return spin_helper;
    if (m == helper_mode::nap)
        return nap_helper;
    return block_helper;
}

static void run_row(const row_spec& r)
{
    pin_self(main_cpu);
    reserve_window();
    std::vector<pthread_t> threads(r.helpers);
    std::vector<int> cpus(helper_cpus, helper_cpus + r.helpers);
    for (int i = 0; i < r.helpers; i++)
        pthread_create(&threads[i], nullptr, helper_fn(r.mode), &cpus[i]);
    while (ready_count.load() < r.helpers) {
    }
    if (r.mode == helper_mode::block)
        usleep(100000);

    // Probe: is the mapping its own VMA, does munmap() free page tables (VmPTE drops), and
    // which IPIs do the probes cost?
    int pt_freed = 0, own = 0;
    const int pt_probes = 64;
    std::vector<long> p0 = read_tlb_row();
    for (int i = 0; i < pt_probes; i++) {
        char* p = map_pages(r.pages, r.touch);
        if (own_vma(p, r.pages * page))
            own++;
        long before = vm_pte_kb();
        munmap(p, r.pages * page);
        if (vm_pte_kb() < before)
            pt_freed++;
    }
    std::vector<long> p1 = read_tlb_row();
    long probe_ipis = 0;
    for (int c : cpus)
        probe_ipis += p1[c] - p0[c];

    std::vector<double> run_ns, run_on_helpers, run_on_others;
    std::vector<int> receivers;
    std::vector<long> idle_delta(2, 0);
    for (int run = 0; run < runs; run++) {
        std::vector<long> ns(r.iters);
        std::vector<long> i0 = idle_entries(cpus);
        std::vector<long> t0 = read_tlb_row();
        for (int i = 0; i < r.iters; i++) {
            char* p = map_pages(r.pages, r.touch);
            long a = now_ns();
            munmap(p, r.pages * page);
            ns[i] = now_ns() - a;
        }
        std::vector<long> t1 = read_tlb_row();
        std::vector<long> i1 = idle_entries(cpus);
        long on_helpers = 0, on_others = 0;
        for (size_t c = 0; c < t1.size(); c++) {
            long d = t1[c] - t0[c];
            bool is_helper = std::find(cpus.begin(), cpus.end(), (int)c) != cpus.end();
            (is_helper ? on_helpers : on_others) += d;
            if (run == 0 && d * 4 >= r.iters)
                receivers.push_back((int)c);
        }
        if (run == 0)
            for (int s = 0; s < 2; s++)
                idle_delta[s] = i1[s] - i0[s];
        run_ns.push_back(median_of(ns));
        run_on_helpers.push_back((double)on_helpers / r.iters);
        run_on_others.push_back((double)on_others / r.iters);
    }

    stop_flag.store(true);
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    for (auto& t : threads)
        pthread_join(t, nullptr);

    std::string rx;
    for (int c : receivers)
        rx += (rx.empty() ? "" : ",") + std::to_string(c);
    if (rx.empty())
        rx = "none";
    auto mm = std::minmax_element(run_ns.begin(), run_ns.end());
    auto hm = std::minmax_element(run_on_helpers.begin(), run_on_helpers.end());
    std::printf("%4d %d %-5s %-3s %5d %5.0f %5.0f-%-5.0f %4.2f %4.2f-%-4.2f %5.3f %2d %2d %3ld %6ld %4ld %s\n",
                r.pages, r.helpers, mode_name(r.mode), r.touch ? "yes" : "no", r.iters,
                median_of(run_ns), *mm.first, *mm.second,
                median_of(run_on_helpers), *hm.first, *hm.second,
                median_of(run_on_others), own, pt_freed, probe_ipis,
                idle_delta[0], idle_delta[1], rx.c_str());
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "row") == 0) {
        run_row(rows.at(std::atoi(argv[2])));
        return 0;
    }
    utsname u;
    uname(&u);
    std::printf("kernel %s, THP enabled: %s, cpuidle: %s/%s\n", u.release,
                read_line("/sys/kernel/mm/transparent_hugepage/enabled").c_str(),
                read_line("/sys/devices/system/cpu/cpuidle/current_driver").c_str(),
                read_line("/sys/devices/system/cpu/cpuidle/current_governor_ro").c_str());
    std::printf("mapping: anonymous private, 1 byte written per 4 KiB page; %d runs per row\n", runs);
    std::printf("main on CPU %d (siblings %s); helpers on CPUs", main_cpu,
                read_line("/sys/devices/system/cpu/cpu" + std::to_string(main_cpu) +
                          "/topology/thread_siblings_list").c_str());
    for (int c : helper_cpus)
        std::printf(" %d(%s)", c,
                    read_line("/sys/devices/system/cpu/cpu" + std::to_string(c) +
                              "/topology/thread_siblings_list").c_str());
    std::printf(", taken in this order\n");
    std::printf("loadavg before: %s\n", load_average().c_str());
    std::printf("ns = munmap() time, median over iters, then median (min-max) over runs\n");
    std::printf("IPI = TLB: row delta on helper CPUs per munmap, median (min-max) over runs;\n");
    std::printf("  other = same on all other CPUs; rx = CPUs with >= 0.25 per munmap in run 1\n");
    std::printf("64 probe mmap/munmap pairs before run 1: vma = mapping was its own VMA, pt = munmap\n");
    std::printf("  lowered VmPTE, prb = TLB IPIs on helper CPUs during the probes\n");
    std::printf("C1E = POLL+C1E, C6+ = C6+C10 entries of helper CPUs during run 1\n");
    std::printf("   n k mode  tch iters    ns (min-max)    IPI (min-max)   other vma pt prb"
                "    C1E  C6+ rx\n");
    for (size_t i = 0; i < rows.size(); i++) {
        std::fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            std::string idx = std::to_string(i);
            execl("/proc/self/exe", argv[0], "row", idx.c_str(), (char*)nullptr);
            _exit(127);
        }
        int status;
        waitpid(pid, &status, 0);
    }
    std::printf("loadavg after: %s\n", load_average().c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread munmap_shootdown.cpp -o munmap_shootdown
taskset -c 0,1,3,6,8,10 ./munmap_shootdown
# -> kernel 6.8.0-40-generic, THP enabled: always [madvise] never, cpuidle: intel_idle/menu
# -> mapping: anonymous private, 1 byte written per 4 KiB page; 5 runs per row
# -> main on CPU 1 (siblings 1-2); helpers on CPUs 3(3-4) 6(6-7) 8(8-9) 10(10-11) 0(0,5), taken in this order
# -> loadavg before: 2.84 3.09 2.96
# -> ns = munmap() time, median over iters, then median (min-max) over runs
# -> IPI = TLB: row delta on helper CPUs per munmap, median (min-max) over runs;
# ->   other = same on all other CPUs; rx = CPUs with >= 0.25 per munmap in run 1
# -> 64 probe mmap/munmap pairs before run 1: vma = mapping was its own VMA, pt = munmap
# ->   lowered VmPTE, prb = TLB IPIs on helper CPUs during the probes
# -> C1E = POLL+C1E, C6+ = C6+C10 entries of helper CPUs during run 1
# ->    n k mode  tch iters    ns (min-max)    IPI (min-max)   other vma pt prb    C1E  C6+ rx
# ->    1 0 -     yes 20000   720   708-723   0.00 0.00-0.00 0.000 64  0   0      0    0 none
# ->    1 1 spin  yes 20000  1364  1357-1370  1.00 1.00-1.00 0.000 64  0  64      0    0 3
# ->    1 3 spin  yes 20000  1987  1982-2048  3.00 3.00-3.00 0.000 64  0 192      0    0 3,6,8
# ->    1 5 spin  yes 20000  2021  2017-2044  5.00 5.00-5.00 0.000 64  0 320      0    0 0,3,6,8,10
# ->    1 3 block yes 20000   725   716-731   0.00 0.00-0.00 0.000 64  0   0      7   47 none
# ->    1 3 nap   yes 20000   755   754-767   0.23 0.22-0.24 0.000 64  0  38   5581    0 none
# -> 1024 3 nap   yes  1000 86419 85985-88095 3.04 2.95-3.12 0.123 64 64 191  99710    0 3,6,8
# -> 1024 3 block yes  1000 80357 80021-82303 0.02 0.00-0.12 0.169 64 64   0    101  507 none
# ->   32 1 spin  yes 20000  5508  5485-5513  1.00 1.00-1.00 0.009 64  0  64      0    0 3
# ->   33 1 spin  yes 20000  6087  5849-6140  1.00 1.00-1.00 0.000 64  0  64      0    0 3
# ->   34 1 spin  yes 20000  4590  4495-4808  1.00 1.00-1.00 0.007 64  0  64      0    0 3
# ->   33 0 -     yes 20000  5207  5198-5362  0.00 0.00-0.00 0.009 64  0   0      0    0 none
# ->   34 0 -     yes 20000  3807  3739-3854  0.00 0.00-0.00 0.000 64  0   0      0    0 none
# -> 1024 1 spin  yes  1000 89007 87479-90739 1.00 1.00-1.00 0.182 64 64  64      0    0 3
# ->    1 1 spin  no  20000   340   338-344   0.00 0.00-0.00 0.000 64  0   0      0    0 none
# -> loadavg after: 3.27 3.18 3.00
```

</details>

Kết quả:

- **Mỗi CPU đang chạy process nhận đúng một IPI.** k helper `spin` nhận đúng k IPI cho mỗi `munmap()` (cột `IPI` 1.00, 3.00, 5.00), chỉ trên các CPU helper (cột `rx`). Các CPU khác không nhận gì (cột `other` 0.000).
- **IPI làm `munmap()` một page chậm hẳn.** `munmap()` mất 720 ns khi không có helper, 1364 ns với một helper `spin`, 1987 ns với ba, và 2021 ns với năm. Từ một lên ba helper thêm 623 ns, nhưng từ ba lên năm chỉ thêm 34 ns. CPU gửi IPI cho mọi CPU đích một lượt rồi mới chờ (mục 9.2), nên các lần chờ có thể chồng lên nhau. Giả thuyết đó chưa được kiểm, và nó cũng không giải thích bước tăng 623 ns. Lab không tách thời gian gửi IPI với thời gian chờ CPU đích, nên chưa rõ vì sao năm helper gần như không đắt hơn ba.
- **Helper `block` không nhận IPI.** `munmap()` mất 725 ns, như khi không có helper. CPU của helper không ở lazy TLB mà đã ra khỏi mask: nó vào C6/C10 (cột `C6+`), và `leave_mm()` chạy. Bằng chứng: hàng 1024 page `block` trả page table ở mọi lần (`pt` 64) mà gần như không có IPI (0.02). CPU lazy còn trong mask thì đã nhận IPI đó.
- **Helper `nap` cho thấy quy tắc lazy TLB.** `nap` giữ CPU ở idle nông (cột `C1E` 5581, `C6+` 0), nên CPU ở lazy TLB và vẫn trong mask. Với 1 page, không trả page table, chỉ có 0.23 IPI mỗi `munmap()`: chỉ helper đang thức ở user space lúc đó nhận IPI. Với 1024 page, có trả page table, con số là 3.04: cả ba CPU đều nhận. Hàng đó mất 86419 ns, so với 80357 ns của hàng `block` cùng n và k.
- **Ngưỡng 33 page.** Với một helper `spin`: 32 page mất 5508 ns, 33 page 6087 ns, 34 page chỉ 4590 ns. Không helper: 33 page 5207 ns, 34 page 3807 ns. Qua ngưỡng, kernel thay 33 lệnh `invlpg` bằng một lần flush cả TLB. Thời gian giảm cả khi không có helper, nên phần giảm chủ yếu nằm ở CPU gọi `munmap()`. Số IPI vẫn là 1.00 cho mọi n: mỗi `munmap()` một lần flush.
- **Mapping chưa chạm không cần flush.** Hàng cuối không ghi page nào: 0 IPI, 340 ns, dù có một helper `spin`.
- **1024 page tốn 80-89 µs** (80357, 86419, 89007 ns). Hàng `block` gần như không có IPI mà vẫn mất 80357 ns, nên phần lớn thời gian là xóa PTE và trả 1024 page, không phải TLB.
- **Cột `other` lớn nhất ở ba hàng 1024 page**: 0.123-0.182 IPI mỗi `munmap()`, so với dưới 0.01 ở các hàng còn lại. Hàng `TLB` của `/proc/interrupts` đếm IPI từ mọi process trên máy, và máy đo đang có tải nền. Mỗi lần lặp của hàng 1024 page cũng dài nhất, nên IPI của process khác có thể rơi vào đó nhiều nhất. Lab không ghi nguồn của từng IPI, nên giả thuyết này chưa được kiểm.

Kernel của máy đo không có bộ đếm loại flush (`nr_tlb_local_flush_one` cần `CONFIG_DEBUG_TLBFLUSH`), nên lab trên chỉ suy ra ngưỡng 33 page từ thời gian. Tracepoint `tlb:tlb_flush` cho thấy loại flush trực tiếp: mỗi lần flush, nó in lý do và số page, với -1 là `TLB_FLUSH_ALL` ([tlb.c dòng 895-898](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L895-L898), [dòng 918-922](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L918-L922)). Bật tracepoint cần root, nên chương trình dưới đây chạy trong VM, không chạy trên máy đo. Mỗi hàng là một process mới: thread chính chạy trên CPU 0, helper `spin` (nếu có) chạy trên CPU 1. Thread chính gọi `munmap()` 100 lần cho n page, với mapping nằm trong vùng `PROT_NONE` như lab trên. Nó ghi một dòng vào `trace_marker` trước và sau mỗi `munmap()`, và chương trình đếm event `tlb_flush` nằm giữa hai dòng đó theo CPU, lý do và số page. Dòng `in munmap` là các event đó, dòng `elsewhere` là event trong hàng nhưng ngoài `munmap()`.

<details>
<summary>Code</summary>

```cpp
// TLB flush type chosen for munmap() of 32, 33 and 34 pages, read from the tlb:tlb_flush tracepoint.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tlb_flush_trace.cpp -o tlb_flush_trace && sudo ./tlb_flush_trace
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

static const char *tracing = "/sys/kernel/tracing";
static const long page = 4096;
static const int iterations = 100;
static const int main_cpu = 0, helper_cpu = 1;

struct row_spec {
    int pages;
    bool helper;
};

static const row_spec rows[] = {{32, false}, {32, true}, {33, false}, {33, true}, {34, false}, {34, true}};

static void die(const char *what) {
    perror(what);
    exit(1);
}

static void write_text(const std::string &path, const std::string &text) {
    std::ofstream out(path);
    out << text;
    out.close();
    if (!out) die(path.c_str());
}

static std::string read_line(const std::string &path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

static void pin_self(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) die("pthread_setaffinity_np");
}

static std::atomic<bool> stop_flag{false};
static std::atomic<bool> helper_ready{false};

static void *spin_helper(void *) {
    pin_self(helper_cpu);
    helper_ready.store(true);
    while (!stop_flag.load(std::memory_order_relaxed)) {
    }
    return nullptr;
}

// Same placement as munmap_shootdown.cpp: the mapping sits inside a PROT_NONE window, so it never
// merges with a neighbour and munmap() neither splits a VMA nor frees the PTE table.
static char *reserve_slot() {
    const long window = 16L << 20, pmd = 2L << 20;
    void *w = mmap(nullptr, window, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (w == MAP_FAILED) die("mmap window");
    unsigned long aligned = ((unsigned long)w + pmd - 1) & ~(pmd - 1);
    return (char *)(aligned + pmd + 16 * page);
}

static char *map_pages(char *slot, int pages) {
    void *p = mmap(slot, pages * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) die("mmap");
    char *c = (char *)p;
    for (int i = 0; i < pages; i++) c[i * page] = 1;
    return c;
}

static bool own_vma(char *p, long len) {
    std::ifstream in("/proc/self/maps");
    std::string line;
    unsigned long a = (unsigned long)p;
    while (std::getline(in, line)) {
        unsigned long s = std::stoul(line.substr(0, line.find('-')), nullptr, 16);
        unsigned long e = std::stoul(line.substr(line.find('-') + 1), nullptr, 16);
        if (s <= a && a < e) return s == a && e == a + len;
    }
    return false;
}

static long vm_pte_kb() {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line))
        if (line.rfind("VmPTE:", 0) == 0) return atol(line.c_str() + 6);
    return -1;
}

// TLB shootdown IPIs received per CPU: the "TLB:" row of /proc/interrupts (irq_tlb_count).
static std::vector<long> tlb_ipis() {
    std::ifstream in("/proc/interrupts");
    std::string line, tag;
    std::vector<long> counts;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        ss >> tag;
        if (tag != "TLB:") continue;
        long v;
        while (ss >> v) counts.push_back(v);
    }
    return counts;
}

static void marker(int fd, const char *text) {
    if (write(fd, text, strlen(text)) < 0) die("trace_marker");
}

// One row in a fresh process (fresh mm, so mm_cpumask holds only the CPUs this row ran on).
static void run_row(const row_spec &r) {
    prctl(PR_SET_NAME, "tlb_flush_trace");
    pin_self(main_cpu);
    pthread_t helper;
    if (r.helper) {
        pthread_create(&helper, nullptr, spin_helper, nullptr);
        while (!helper_ready.load()) {
        }
    }
    char *slot = reserve_slot();
    int fd = open((std::string(tracing) + "/trace_marker").c_str(), O_WRONLY);
    if (fd < 0) die("trace_marker");
    char *p = map_pages(slot, r.pages);
    bool own = own_vma(p, r.pages * page);
    long pte_before = vm_pte_kb();
    std::vector<long> ipi0 = tlb_ipis();
    marker(fd, "row_begin");
    for (int i = 0; i < iterations; i++) {
        if (i) p = map_pages(slot, r.pages);
        marker(fd, "unmap_begin");
        munmap(p, r.pages * page);
        marker(fd, "unmap_end");
    }
    marker(fd, "row_end");
    std::vector<long> ipi1 = tlb_ipis();
    long pte_after = vm_pte_kb();
    if (r.helper) {
        stop_flag.store(true);
        pthread_join(helper, nullptr);
    }
    printf("%3d %-6s own VMA %s, VmPTE %ld kB before the first munmap, %ld kB after the last,\n", r.pages,
           r.helper ? "yes" : "no", own ? "yes" : "no", pte_before, pte_after);
    printf("           TLB IPIs received in the row (/proc/interrupts): cpu 0 %ld, cpu 1 %ld\n",
           ipi1[main_cpu] - ipi0[main_cpu], ipi1[helper_cpu] - ipi0[helper_cpu]);
    close(fd);
}

struct event {
    int cpu;
    std::string task, text;
};

// Lines of the trace buffer: "<task>-<pid> [cpu] <flags> <timestamp>: <event>: <text>", merged in time order.
static std::vector<event> read_trace() {
    std::ifstream in(std::string(tracing) + "/trace");
    std::string line;
    std::vector<event> out;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        size_t lb = line.find('['), rb = line.find(']');
        if (lb == std::string::npos || rb == std::string::npos) continue;
        std::string task = line.substr(0, lb);
        task = task.substr(task.find_first_not_of(' '));
        task = task.substr(0, task.find_last_not_of(' ') + 1);
        task = task.substr(0, task.rfind('-'));
        size_t ev = line.find(": ", rb);
        if (ev == std::string::npos) continue;
        out.push_back({atoi(line.c_str() + lb + 1), task, line.substr(ev + 2)});
    }
    return out;
}

static std::string reason_of(const std::string &text, long &pages) {
    pages = 0;
    sscanf(text.c_str(), "tlb_flush: pages:%ld", &pages);
    size_t a = text.find("reason:"), b = text.rfind(" (");
    return text.substr(a + 7, b - a - 7);
}

static void print_row(const row_spec &r) {
    std::vector<event> events = read_trace();
    std::map<std::tuple<int, std::string, std::string, long>, int> in_unmap, other;
    std::map<std::string, int> outside;
    bool in_row = false, unmapping = false;
    int unmaps = 0;
    std::vector<bool> remote_seen(iterations + 1, false);
    std::string full, switches;
    for (const event &e : events) {
        if (e.text.rfind("tracing_mark_write: ", 0) == 0) {
            std::string m = e.text.substr(20);
            in_row = m == "row_begin" ? true : m == "row_end" ? false : in_row;
            if (m == "unmap_begin") {
                unmapping = true;
                unmaps++;
            }
            if (m == "unmap_end") unmapping = false;
            continue;
        }
        if (e.text.rfind("tlb_flush: ", 0) != 0) continue;
        long pages;
        std::string reason = reason_of(e.text, pages);
        if (in_row && e.cpu == helper_cpu) {
            std::string at = (unmapping ? "#" : "after #") + std::to_string(unmaps);
            if (reason == "remote shootdown" && unmapping) remote_seen[unmaps] = true;
            if (reason == "remote shootdown" && pages == -1 && r.pages <= 33) full += (full.empty() ? "" : " ") + at;
            if (reason == "flush on task switch") switches += (switches.empty() ? "" : " ") + at;
        }
        if (!in_row)
            outside[reason]++;
        else if (unmapping)
            in_unmap[{e.cpu, e.task, reason, pages}]++;
        else
            other[{e.cpu, e.task, reason, pages}]++;
    }
    for (auto *group : {&in_unmap, &other})
        for (auto &k : *group)
            printf("      %-10s cpu %d %-21s pages %3ld events %4d task %s\n", group == &in_unmap ? "in munmap" : "elsewhere",
                   std::get<0>(k.first), std::get<2>(k.first).c_str(), std::get<3>(k.first), k.second,
                   std::get<1>(k.first).c_str());
    if (other.empty()) printf("      elsewhere  none\n");
    if (r.helper) {
        std::string missing;
        for (int i = 1; i <= iterations; i++)
            if (!remote_seen[i]) missing += (missing.empty() ? "" : " ") + ("#" + std::to_string(i));
        printf("      cpu %d by munmap call: no remote shootdown at %s; full remote flush at %s; task switch at %s\n",
               helper_cpu, missing.empty() ? "-" : missing.c_str(), full.empty() ? "-" : full.c_str(),
               switches.empty() ? "-" : switches.c_str());
    }
    std::string out;
    for (auto &k : outside)
        out += (out.empty() ? "" : ", ") + k.first + " x" + std::to_string(k.second);
    printf("      outside the row (process start and exit): %s\n", out.empty() ? "none" : out.c_str());
    if (unmaps != iterations) printf("      munmap brackets seen: %d of %d\n", unmaps, iterations);
}

// The KVM guest prints this line when it installs kvm_flush_tlb_multi() as pv_ops.mmu.flush_tlb_multi.
static bool pv_tlb_flush() {
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
    if (fd < 0) die("kmsg");
    char buf[8192];
    bool found = false;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n < 0 && errno == EPIPE) continue;
        if (n <= 0) break;
        buf[n] = 0;
        if (strstr(buf, "KVM setup pv remote TLB flush")) found = true;
    }
    close(fd);
    return found;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "row") == 0) {
        run_row(rows[atoi(argv[2])]);
        return 0;
    }
    struct utsname u;
    uname(&u);
    std::string t = tracing;
    pin_self(main_cpu);
    printf("kernel %s, %ld vCPUs, tlb_single_page_flush_ceiling %s\n", u.release, sysconf(_SC_NPROCESSORS_ONLN),
           read_line("/sys/kernel/debug/x86/tlb_single_page_flush_ceiling").c_str());
    printf("KVM paravirt TLB flush (\"KVM setup pv remote TLB flush\" in the kernel log): %s\n",
           pv_tlb_flush() ? "yes" : "no");
    printf("anonymous private mapping, 1 byte written per page, %d munmap() per row; main thread on CPU %d,\n",
           iterations, main_cpu);
    printf("helper thread spinning in user space on CPU %d; trace_clock global; events grouped by\n", helper_cpu);
    printf("(cpu, reason, pages, task), pages -1 = TLB_FLUSH_ALL; \"in munmap\" = between the trace_marker\n");
    printf("writes around each munmap() call (any task on any CPU); \"elsewhere\" = inside the row, outside munmap()\n");
    write_text(t + "/tracing_on", "0");
    write_text(t + "/trace_clock", "global");
    write_text(t + "/buffer_size_kb", "4096");
    write_text(t + "/events/tlb/tlb_flush/enable", "1");
    printf("  n helper\n");
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        write_text(t + "/trace", "");
        write_text(t + "/tracing_on", "1");
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            std::string idx = std::to_string(i);
            execl("/proc/self/exe", argv[0], "row", idx.c_str(), (char *)nullptr);
            _exit(127);
        }
        int status;
        waitpid(pid, &status, 0);
        write_text(t + "/tracing_on", "0");
        print_row(rows[i]);
    }
    write_text(t + "/events/tlb/tlb_flush/enable", "0");
    write_text(t + "/trace_clock", "local");
    write_text(t + "/trace", "");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread tlb_flush_trace.cpp -o tlb_flush_trace && sudo ./tlb_flush_trace
# -> kernel 6.8.0-147-generic, 2 vCPUs, tlb_single_page_flush_ceiling 33
# -> KVM paravirt TLB flush ("KVM setup pv remote TLB flush" in the kernel log): yes
# -> anonymous private mapping, 1 byte written per page, 100 munmap() per row; main thread on CPU 0,
# -> helper thread spinning in user space on CPU 1; trace_clock global; events grouped by
# -> (cpu, reason, pages, task), pages -1 = TLB_FLUSH_ALL; "in munmap" = between the trace_marker
# -> writes around each munmap() call (any task on any CPU); "elsewhere" = inside the row, outside munmap()
# ->   n helper
# ->  32 no     own VMA yes, VmPTE 56 kB before the first munmap, 56 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 0
# ->       in munmap  cpu 0 local mm shootdown    pages  32 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       outside the row (process start and exit): flush on task switch x4, local mm shootdown x36
# ->  32 yes    own VMA yes, VmPTE 64 kB before the first munmap, 64 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 100
# ->       in munmap  cpu 0 local mm shootdown    pages  32 events  100 task tlb_flush_trace
# ->       in munmap  cpu 0 remote ipi send       pages  32 events  100 task tlb_flush_trace
# ->       in munmap  cpu 1 remote shootdown      pages  32 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       cpu 1 by munmap call: no remote shootdown at -; full remote flush at -; task switch at -
# ->       outside the row (process start and exit): flush on task switch x6, local mm shootdown x36, remote ipi send x1
# ->  33 no     own VMA yes, VmPTE 64 kB before the first munmap, 64 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 0
# ->       in munmap  cpu 0 local mm shootdown    pages  33 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       outside the row (process start and exit): flush on task switch x4, local mm shootdown x36
# ->  33 yes    own VMA yes, VmPTE 72 kB before the first munmap, 72 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 100
# ->       in munmap  cpu 0 local mm shootdown    pages  33 events  100 task tlb_flush_trace
# ->       in munmap  cpu 0 remote ipi send       pages  33 events  100 task tlb_flush_trace
# ->       in munmap  cpu 1 remote shootdown      pages  33 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       cpu 1 by munmap call: no remote shootdown at -; full remote flush at -; task switch at -
# ->       outside the row (process start and exit): flush on task switch x6, local mm shootdown x36, remote ipi send x1
# ->  34 no     own VMA yes, VmPTE 56 kB before the first munmap, 56 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 0
# ->       in munmap  cpu 0 local mm shootdown    pages  -1 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       outside the row (process start and exit): flush on task switch x4, local mm shootdown x36
# ->  34 yes    own VMA yes, VmPTE 64 kB before the first munmap, 64 kB after the last,
# ->            TLB IPIs received in the row (/proc/interrupts): cpu 0 0, cpu 1 100
# ->       in munmap  cpu 0 local mm shootdown    pages  -1 events  100 task tlb_flush_trace
# ->       in munmap  cpu 0 remote ipi send       pages  -1 events  100 task tlb_flush_trace
# ->       in munmap  cpu 1 remote shootdown      pages  -1 events  100 task tlb_flush_trace
# ->       elsewhere  none
# ->       cpu 1 by munmap call: no remote shootdown at -; full remote flush at -; task switch at -
# ->       outside the row (process start and exit): flush on task switch x6, local mm shootdown x36, remote ipi send x1
```

</details>

Kết quả:

- **Ngưỡng nằm giữa 33 và 34 page.** Hàng 32 và 33 page có event với số page 32 và 33, tức flush từng page. Hàng 34 page có -1, tức flush cả TLB. `flush_tlb_mm_range()` chỉ đổi dải thành `TLB_FLUSH_ALL` khi số page lớn hơn `tlb_single_page_flush_ceiling`, là 33 ([tlb.c dòng 1012-1016](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c#L1012-L1016)), nên 33 page vẫn flush từng page.
- **Không helper thì không có IPI.** Chỉ CPU 0 có trong `mm_cpumask`, nên mỗi `munmap()` có đúng một event `local mm shootdown` trên CPU 0, và CPU 1 nhận 0 IPI TLB.
- **Có helper thì CPU 1 flush cùng kiểu với CPU 0.** Mỗi `munmap()` có một event `remote ipi send` và một `local mm shootdown` trên CPU 0, và một `remote shootdown` trên CPU 1, cả ba cùng số page. CPU 1 nhận 100 IPI TLB cho 100 `munmap()`. `VmPTE` không đổi, tức không page table nào bị trả.
- **Không có flush nào khác trong hàng.** Dòng `elsewhere` là `none`: `mmap(MAP_FIXED)` và các lần ghi đầu không gây flush. Event ngoài hàng thuộc lúc process khởi động và thoát.

Kernel của VM dùng flush TLB paravirt của KVM. `kvm_flush_tlb_multi()` bỏ vCPU đang bị host tạm dừng khỏi tập nhận IPI, và đánh dấu để KVM flush vCPU đó khi nó chạy lại ([kvm.c dòng 661-676](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/kvm.c#L661-L676)). Lượt chạy trên không gặp trường hợp đó. Chạy thêm 22 lượt, 15 trong 6900 lần `munmap()` có helper không có event `remote shootdown` trên CPU 1. 9 lần trong số đó, IPI không được gửi dù helper vẫn ở CPU 1, khớp với trường hợp vCPU 1 bị host tạm dừng. 6 lần còn lại, helper vừa nhường CPU cho một kernel thread, và CPU 1 ở lazy TLB. Bản vá Ubuntu thay `tlb_is_not_lazy()` bằng `should_flush_tlb()`, hàm còn bỏ qua CPU đang chạy process khác, nhưng không đổi phép kiểm ngưỡng ([tlb.c dòng 1059-1063](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/arch/x86/mm/tlb.c?h=Ubuntu-6.8.0-147.147#n1059)).

> Process nhiều thread mà map rồi gỡ liên tục thì mỗi `munmap()` trả thêm IPI cho mọi CPU đang chạy thread của nó. Giữ mapping lâu và dùng lại, thay vì tạo mới cho mỗi việc nhỏ.

## 10. mmap so với `read()`

Đọc file qua mapping không phải chép dữ liệu, nhưng trả giá ở chỗ khác: page fault, PTE phải dựng rồi gỡ, TLB phải flush. Mục này đo hai đường trên cùng một việc, trong hai điều kiện: file đã nằm trong page cache, và file chưa có trong cache.

### 10.1. Mô hình chi phí

<div align="center">

| Thành phần | `read()` | Mapping |
|:---|:---|:---|
| Lời gọi hệ thống | Một lần cho mỗi buffer | `mmap()` và `munmap()`, mỗi thứ một lần |
| Chép dữ liệu | Từ page cache sang buffer, chạy trong kernel | Không chép, đọc thẳng page của page cache |
| Page fault | Không có | Một minor fault cho mỗi cửa sổ fault-around 16 page (mục 3.3) |
| Gỡ | Không có | `munmap()` xóa PTE và flush TLB (mục 9) |
| Đọc trước khi file chưa có trong cache | Readahead theo các lần `read()` | Read-around khi fault (mục 3.4) |

</div>

Dòng lời gọi hệ thống và dòng chép dữ liệu là phần mapping tiết kiệm. Dòng page fault và dòng gỡ là phần mapping trả thêm. Dòng đọc trước chỉ có khi file chưa có trong cache, và hai bên đọc trước theo quy tắc khác nhau (mục 10.3). Bên nào thắng tùy vào cỡ file và cách đọc.

### 10.2. File đã có trong page cache

Chương trình dưới đây làm cùng một việc theo nhiều cách: cộng mọi word 8 byte của dữ liệu. File nằm trên tmpfs của host, nên luôn ở trong page cache. Process được ghim vào CPU 3, một P-core. Mỗi cách chạy 5 lần, xen kẽ với các cách khác. Có ba bảng:

- Đọc tuần tự `scan.log` 512 MiB, tính thời gian từ `open()` tới `close()`.
- Đọc 100000 page 4 KiB chọn ngẫu nhiên trong file đó.
- Đọc 4096 file 16 KiB, mỗi file một lần.

Cột `minflt` là số minor fault mỗi lần chạy, `pg/flt` là số page cho mỗi fault, `munmap` là thời gian của `munmap()`. Cột `user` và `sys` là thời gian CPU cộng qua 5 lần chạy, tính bằng ms (chữ `m` trong Output), `ratio` so với hàng đầu của bảng. Hàng `mmap` của bảng đầu là mapping mặc định: không nạp trước và không `madvise()`.

<details>
<summary>Code</summary>

```cpp
// Compares read()/pread() with mmap() on a tmpfs file in the page cache: same sum, timed.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra read_vs_mmap.cpp -o read_vs_mmap
//   taskset -c 3 ./read_vs_mmap && rm -r scan.log small
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#endif

static const char* big_name = "scan.log";
static const size_t big_size = 512UL << 20;
static const size_t page = 4096;
static const size_t big_pages = big_size / page;
static const int random_pages = 100000;
static const char* small_dir = "small";
static const int small_files = 4096;
static const size_t small_size = 16384;
static const int runs = 5;

__attribute__((noinline)) static uint64_t sum_words(const void* data, size_t bytes)
{
    const uint64_t* p = static_cast<const uint64_t*>(data);
    uint64_t s = 0;
    for (size_t i = 0; i < bytes / 8; i++)
        s += p[i];
    return s;
}

static long now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

static long tv_us(const timeval& t)
{
    return t.tv_sec * 1000000L + t.tv_usec;
}

static std::string load_average()
{
    std::ifstream in("/proc/loadavg");
    std::string s;
    std::getline(in, s);
    return s.substr(0, s.find(' ', s.find(' ', s.find(' ') + 1) + 1));
}

static void die(const char* what)
{
    std::perror(what);
    std::exit(1);
}

static void write_file(const std::string& name, size_t size, uint64_t seed)
{
    int fd = open(name.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        die("open for write");
    std::vector<uint64_t> chunk(1 << 17);
    for (size_t off = 0; off < size; off += chunk.size() * 8) {
        for (size_t i = 0; i < chunk.size(); i++)
            chunk[i] = (seed + off / 8 + i) * 0x9E3779B97F4A7C15ULL;
        size_t n = std::min(size - off, chunk.size() * 8);
        if (write(fd, chunk.data(), n) != (ssize_t)n)
            die("write");
    }
    close(fd);
}

struct sample {
    double ns;
    long minflt;
    long user_us;
    long sys_us;
    long munmap_ns;
    uint64_t sum;
};

struct variant {
    std::string name;
    std::function<uint64_t(long&)> body;  // returns the sum, sets munmap time (0 if none)
    std::vector<sample> samples;
};

static sample measure(variant& v)
{
    rusage r0, r1;
    getrusage(RUSAGE_SELF, &r0);
    long munmap_ns = 0;
    long t0 = now_ns();
    uint64_t s = v.body(munmap_ns);
    long t1 = now_ns();
    getrusage(RUSAGE_SELF, &r1);
    return {double(t1 - t0), r1.ru_minflt - r0.ru_minflt, tv_us(r1.ru_utime) - tv_us(r0.ru_utime),
            tv_us(r1.ru_stime) - tv_us(r0.ru_stime), munmap_ns, s};
}

static void* map_file(int fd, size_t size, int flags)
{
    void* p = mmap(nullptr, size, PROT_READ, MAP_SHARED | flags, fd, 0);
    if (p == MAP_FAILED)
        die("mmap");
    return p;
}

static long timed_munmap(void* p, size_t size)
{
    long a = now_ns();
    munmap(p, size);
    return now_ns() - a;
}

static double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// Prints one table; unit = per page or per file; pg/flt = pages covered / minflt; ratio is
// against the first variant.
static void report(std::vector<variant>& vs, double units, const char* unit, size_t bytes,
                   size_t covered_pages)
{
    std::printf("%-22s %8s %15s %6s %7s %6s %8s %6s %6s %5s\n", "variant", unit, "(min-max)",
                "GiB/s", "minflt", "pg/flt", "munmap", "user", "sys", "ratio");
    double base = 0;
    for (variant& v : vs) {
        std::vector<double> t, f, m;
        long user = 0, sys = 0;
        for (const sample& s : v.samples) {
            t.push_back(s.ns / units);
            f.push_back(double(s.minflt));
            m.push_back(double(s.munmap_ns));
            user += s.user_us;
            sys += s.sys_us;
        }
        double med = median(t);
        if (base == 0)
            base = med;
        double flt = median(f);
        char pf[16] = "-";
        if (flt >= 1)
            std::snprintf(pf, sizeof(pf), "%.1f", double(covered_pages) / flt);
        char mu[16] = "-";
        if (median(m) > 0)
            std::snprintf(mu, sizeof(mu), "%.2fms", median(m) / 1e6);
        double gib = double(bytes) / (med * units) / 1.073741824;
        std::printf("%-22s %8.1f %7.1f-%-7.1f %6.2f %7.0f %6s %8s %5.0fm %5.0fm %5.2f\n",
                    v.name.c_str(), med, *std::min_element(t.begin(), t.end()),
                    *std::max_element(t.begin(), t.end()), gib, flt, pf, mu, user / 1000.0,
                    sys / 1000.0, med / base);
    }
}

static void run_all(std::vector<variant>& vs, uint64_t expect)
{
    for (int r = 0; r < runs; r++)
        for (variant& v : vs) {
            sample s = measure(v);
            if (s.sum != expect) {
                std::fprintf(stderr, "%s: wrong sum\n", v.name.c_str());
                std::exit(1);
            }
            v.samples.push_back(s);
        }
}

int main()
{
    struct statfs sf;
    if (statfs(".", &sf) != 0)
        die("statfs");
    std::printf("cwd fs: %s (f_type 0x%lx); %d runs per variant, interleaved\n",
                sf.f_type == 0x01021994 ? "tmpfs" : "other", (unsigned long)sf.f_type, runs);
    std::printf("loadavg before: %s\n", load_average().c_str());

    write_file(big_name, big_size, 1);
    mkdir(small_dir, 0755);
    for (int i = 0; i < small_files; i++)
        write_file(std::string(small_dir) + "/report" + std::to_string(i) + ".csv", small_size, i);

    int fd = open(big_name, O_RDONLY);
    if (fd < 0)
        die("open");
    struct stat st;
    fstat(fd, &st);
    std::printf("%s: %ld MiB, %zu pages of 4 KiB\n", big_name, (long)(st.st_size >> 20), big_pages);

    char* buf = static_cast<char*>(aligned_alloc(page, 1 << 20));
    std::memset(buf, 0, 1 << 20);
    void* whole = map_file(fd, big_size, MAP_POPULATE);
    const uint64_t big_sum = sum_words(whole, big_size);
    munmap(whole, big_size);

    // Sequential: every word of scan.log, open() to close() inside the timer.
    std::vector<variant> seq;
    for (size_t b : {4096UL, 16384UL, 65536UL, 131072UL, 1048576UL})
        seq.push_back({"read " + std::to_string(b / 1024) + " KiB", [b, buf](long&) {
                           int f = open(big_name, O_RDONLY);
                           uint64_t s = 0;
                           ssize_t n;
                           while ((n = read(f, buf, b)) > 0)
                               s += sum_words(buf, n);
                           close(f);
                           return s;
                       }, {}});
    struct map_kind {
        const char* name;
        int flags;
        int advice;
    };
    for (map_kind k : {map_kind{"mmap", 0, -1}, map_kind{"mmap MAP_POPULATE", MAP_POPULATE, -1},
                       map_kind{"mmap MADV_SEQUENTIAL", 0, MADV_SEQUENTIAL},
                       map_kind{"mmap MADV_POPULATE_READ", 0, MADV_POPULATE_READ}})
        seq.push_back({k.name, [k](long& mu) {
                           int f = open(big_name, O_RDONLY);
                           void* p = map_file(f, big_size, k.flags);
                           if (k.advice >= 0 && madvise(p, big_size, k.advice) != 0)
                               die("madvise");
                           uint64_t s = sum_words(p, big_size);
                           mu = timed_munmap(p, big_size);
                           close(f);
                           return s;
                       }, {}});
    run_all(seq, big_sum);
    std::printf("\nsequential, whole file, open() to close() timed; ns per 4 KiB page;\n");
    std::printf("minflt and munmap = median per run; user/sys = summed over %d runs\n", runs);
    report(seq, double(big_pages), "ns/page", big_size, big_pages);

    // Random: the same 100000 random pages for every variant.
    std::mt19937_64 rng(42);
    std::vector<uint32_t> idx(random_pages);
    for (uint32_t& i : idx)
        i = rng() % big_pages;
    uint64_t rand_sum = 0;
    {
        void* p = map_file(fd, big_size, MAP_POPULATE);
        for (uint32_t i : idx)
            rand_sum += sum_words(static_cast<char*>(p) + i * page, page);
        munmap(p, big_size);
    }
    void* premapped = nullptr;
    void* populated = nullptr;
    std::vector<variant> rnd;
    rnd.push_back({"pread 4 KiB", [&idx, buf, fd](long&) {
                       uint64_t s = 0;
                       for (uint32_t i : idx) {
                           if (pread(fd, buf, page, off_t(i) * page) != (ssize_t)page)
                               die("pread");
                           s += sum_words(buf, page);
                       }
                       return s;
                   }, {}});
    rnd.push_back({"mmap, faults timed", [&idx, &premapped](long&) {
                       uint64_t s = 0;
                       for (uint32_t i : idx)
                           s += sum_words(static_cast<char*>(premapped) + i * page, page);
                       return s;
                   }, {}});
    rnd.push_back({"mmap+munmap timed", [&idx, fd](long& mu) {
                       void* p = map_file(fd, big_size, 0);
                       uint64_t s = 0;
                       for (uint32_t i : idx)
                           s += sum_words(static_cast<char*>(p) + i * page, page);
                       mu = timed_munmap(p, big_size);
                       return s;
                   }, {}});
    rnd.push_back({"mmap, populated", [&idx, &populated](long&) {
                       uint64_t s = 0;
                       for (uint32_t i : idx)
                           s += sum_words(static_cast<char*>(populated) + i * page, page);
                       return s;
                   }, {}});
    for (int r = 0; r < runs; r++) {
        premapped = map_file(fd, big_size, 0);
        populated = map_file(fd, big_size, MAP_POPULATE);
        for (variant& v : rnd) {
            sample s = measure(v);
            if (s.sum != rand_sum) {
                std::fprintf(stderr, "%s: wrong sum\n", v.name.c_str());
                return 1;
            }
            v.samples.push_back(s);
        }
        munmap(premapped, big_size);
        munmap(populated, big_size);
    }
    std::vector<uint32_t> distinct(idx);
    std::sort(distinct.begin(), distinct.end());
    size_t n_distinct = std::unique(distinct.begin(), distinct.end()) - distinct.begin();
    std::vector<uint32_t> blocks;
    for (uint32_t i : idx)
        blocks.push_back(i / 16);
    std::sort(blocks.begin(), blocks.end());
    size_t n_blocks = std::unique(blocks.begin(), blocks.end()) - blocks.begin();
    std::printf("\nrandom, %d pages of 4 KiB: %zu distinct pages in %zu distinct 16-page blocks;\n",
                random_pages, n_distinct, n_blocks);
    std::printf("ns per page; pg/flt = distinct pages / minflt\n");
    report(rnd, double(random_pages), "ns/page", size_t(random_pages) * page, n_distinct);

    // Many small files: report<i>.csv, 16 KiB each.
    uint64_t small_sum = 0;
    for (int i = 0; i < small_files; i++) {
        std::string name = std::string(small_dir) + "/report" + std::to_string(i) + ".csv";
        int f = open(name.c_str(), O_RDONLY);
        if (read(f, buf, small_size) != (ssize_t)small_size)
            die("read");
        small_sum += sum_words(buf, small_size);
        close(f);
    }
    std::vector<std::string> names;
    for (int i = 0; i < small_files; i++)
        names.push_back(std::string(small_dir) + "/report" + std::to_string(i) + ".csv");
    std::vector<variant> sm;
    sm.push_back({"open+read+close", [&names, buf](long&) {
                      uint64_t s = 0;
                      for (const std::string& n : names) {
                          int f = open(n.c_str(), O_RDONLY);
                          if (read(f, buf, small_size) != (ssize_t)small_size)
                              die("read");
                          s += sum_words(buf, small_size);
                          close(f);
                      }
                      return s;
                  }, {}});
    sm.push_back({"open+mmap+munmap+close", [&names](long& mu) {
                      uint64_t s = 0;
                      for (const std::string& n : names) {
                          int f = open(n.c_str(), O_RDONLY);
                          void* p = map_file(f, small_size, 0);
                          s += sum_words(p, small_size);
                          mu += timed_munmap(p, small_size);
                          close(f);
                      }
                      return s;
                  }, {}});
    run_all(sm, small_sum);
    std::printf("\n%d files of 16 KiB; ns per file; minflt per run (all files); munmap summed\n",
                small_files);
    report(sm, double(small_files), "ns/file", size_t(small_files) * small_size,
           small_files * (small_size / page));

    close(fd);
    std::printf("loadavg after: %s\n", load_average().c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra read_vs_mmap.cpp -o read_vs_mmap
taskset -c 3 ./read_vs_mmap && rm -r scan.log small
# -> cwd fs: tmpfs (f_type 0x1021994); 5 runs per variant, interleaved
# -> loadavg before: 3.74 3.33 3.06
# -> scan.log: 512 MiB, 131072 pages of 4 KiB
# ->
# -> sequential, whole file, open() to close() timed; ns per 4 KiB page;
# -> minflt and munmap = median per run; user/sys = summed over 5 runs
# -> variant                 ns/page       (min-max)  GiB/s  minflt pg/flt   munmap   user    sys ratio
# -> read 4 KiB                631.8   629.2-702.6     6.04       0      -        -   114m   310m  1.00
# -> read 16 KiB               527.1   513.2-569.0     7.24       0      -        -    81m   267m  0.83
# -> read 64 KiB               497.9   491.0-543.5     7.66       0      -        -    83m   248m  0.79
# -> read 128 KiB              490.8   483.8-499.9     7.77       0      -        -    80m   242m  0.78
# -> read 1024 KiB             502.0   491.8-528.2     7.60       0      -        -    83m   248m  0.79
# -> mmap                      454.7   446.2-473.7     8.39    8193   16.0   8.92ms   178m   121m  0.72
# -> mmap MAP_POPULATE         331.2   327.9-334.0    11.52    8193   16.0   8.66ms   103m   114m  0.52
# -> mmap MADV_SEQUENTIAL      442.6   440.0-448.0     8.62    8193   16.0   8.47ms   180m   111m  0.70
# -> mmap MADV_POPULATE_READ    337.0   330.2-366.1    11.32    8193   16.0   8.70ms   103m   122m  0.53
# ->
# -> random, 100000 pages of 4 KiB: 69976 distinct pages in 8192 distinct 16-page blocks;
# -> ns per page; pg/flt = distinct pages / minflt
# -> variant                 ns/page       (min-max)  GiB/s  minflt pg/flt   munmap   user    sys ratio
# -> pread 4 KiB               724.3   718.8-733.1     5.27       0      -        -    64m   299m  1.00
# -> mmap, faults timed        525.8   524.0-553.7     7.26    8193    8.5        -   195m    71m  0.73
# -> mmap+munmap timed         600.1   594.8-670.8     6.36    8193    8.5   6.67ms   203m   105m  0.83
# -> mmap, populated           384.8   384.2-389.4     9.91       0      -        -   192m     1m  0.53
# ->
# -> 4096 files of 16 KiB; ns per file; minflt per run (all files); munmap summed
# -> variant                 ns/file       (min-max)  GiB/s  minflt pg/flt   munmap   user    sys ratio
# -> open+read+close          3123.4  2935.9-3169.3    4.89       0      -        -    11m    49m  1.00
# -> open+mmap+munmap+close   5004.9  4862.6-5060.1    3.05    4096    4.0   3.94ms    39m    60m  1.60
# -> loadavg after: 3.84 3.36 3.07
```

</details>

Các con số suy ra trong mục này tính từ output ở trên:

```bash
LC_ALL=C awk 'BEGIN {
  printf "fault-around fault: %.0f ns\n", (525.8 - 384.8) * 100000 / 8193
  printf "pread overhead per page: %.1f ns\n", 724.3 - 384.8
  printf "read 128 KiB / MAP_POPULATE: %.2f\n", 490.8 / 331.2
  printf "mmap time saved vs read 128 KiB: %.1f%%\n", (1 - 454.7 / 490.8) * 100
  printf "mmap - MAP_POPULATE per page: %.1f ns\n", 454.7 - 331.2
  printf "8193 faults of 1721 ns per page: %.1f ns\n", 1721 * 8193 / 131072
  printf "user, mmap - MAP_POPULATE, per page: %.1f ns\n", (178 - 103) * 1e6 / (5 * 131072)
  printf "sys, mmap - MAP_POPULATE, per page: %.1f ns\n", (121 - 114) * 1e6 / (5 * 131072)
  printf "munmap per page of 512 MiB: %.0f ns\n", 8.92e6 / 131072
  printf "munmap per 16 KiB file: %.0f ns\n", 3.94e6 / 4096
}'
# -> fault-around fault: 1721 ns
# -> pread overhead per page: 339.5 ns
# -> read 128 KiB / MAP_POPULATE: 1.48
# -> mmap time saved vs read 128 KiB: 7.4%
# -> mmap - MAP_POPULATE per page: 123.5 ns
# -> 8193 faults of 1721 ns per page: 107.6 ns
# -> user, mmap - MAP_POPULATE, per page: 114.4 ns
# -> sys, mmap - MAP_POPULATE, per page: 10.7 ns
# -> munmap per page of 512 MiB: 68 ns
# -> munmap per 16 KiB file: 962 ns
```

Đọc tuần tự:

- **`read()` tốn thời gian trong kernel.** Với buffer 4 KiB, `sys` là 310 ms và `user` chỉ 114 ms: phần lớn thời gian nằm trong kernel, gồm lời gọi hệ thống, tra page cache và chép sang buffer. Lab không tách riêng phần chép. Buffer lớn hơn bớt số lần gọi: 631.8 ns mỗi page với 4 KiB, 490.8 ns với 128 KiB. Lớn hơn nữa không nhanh hơn (502.0 ns với 1024 KiB).
- **Mapping mặc định nhanh hơn `read()` 128 KiB 7.4%.** 454.7 so với 490.8 ns mỗi page, và hai khoảng min-max không chồng nhau. Mapping có 8193 fault cho 131072 page, tức 16 page mỗi fault.
- **Nạp trước cả file là nhanh nhất.** `MAP_POPULATE` mất 331.2 ns mỗi page, `MADV_POPULATE_READ` 337.0 ns. `read()` 128 KiB chậm hơn 1.48 lần. Hai hàng này vẫn có 8193 fault trong thời gian đo, vì fault chạy trong `mmap()` hay `madvise()` và vẫn được đếm cho process (mục 8.1). Khác biệt là fault của chúng chạy liền nhau trong một lời gọi hệ thống, còn fault của mapping mặc định ngắt vòng lặp cộng mỗi 16 page.
- **Khoản chênh 123.5 ns mỗi page nằm ở thời gian user.** Nếu mỗi fault tốn 1721 ns như ở bảng đọc ngẫu nhiên, 8193 fault chia cho 131072 page là 107.6 ns mỗi page, gần bằng khoản chênh. Nhưng hàng `MAP_POPULATE` cũng trả cho 8193 fault đó. `sys` của hai hàng gần bằng nhau, 121 ms so với 114 ms, tức 10.7 ns mỗi page. Phần chênh nằm ở `user`: 178 ms so với 103 ms, tức 114.4 ns mỗi page. Hai hàng `MADV_SEQUENTIAL` và `MADV_POPULATE_READ` cho cùng kiểu chênh. Vòng lặp cộng chạy chậm hơn trong user space khi fault ngắt nó, và lab không đo vì sao.
- **`munmap()` mapping 512 MiB mất 8.92 ms**, khoảng 68 ns mỗi page, dù không có IPI nào. Ba hàng mapping còn lại mất 8.47-8.70 ms. Cột `munmap` chỉ in median, không in min-max, nên lab không cho biết các chênh lệch này có lớn hơn nhiễu hay không. Về phía source, khi xóa PTE của page đã được truy cập, `zap_pte_range()` gọi `folio_mark_accessed()`, trừ khi VMA có `VM_SEQ_READ` hay `VM_RAND_READ` ([memory.c dòng 1473-1474](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L1473-L1474), [mm_inline.h dòng 582-591](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_inline.h#L582-L591)). `MADV_SEQUENTIAL` bỏ được việc đó, nhưng lab không đo riêng phần này.

Số fault là 8193 chứ không phải 8192, vì mapping không bắt đầu ở biên 64 KiB. Cửa sổ fault-around căn theo địa chỉ ảo (mục 3.3). Khi mapping bắt đầu lệch biên đó, các cửa sổ không trùng với các khối 16 page của file, và 131072 page cần 8193 cửa sổ. Chương trình dưới đây map cùng file ở ba vị trí và đếm fault:

<details>
<summary>Code</summary>

```cpp
// Counts read faults for touching every page of scan.log when the mapping starts on a 64 KiB
// boundary and when it starts one page past it (fault-around windows are aligned in virtual
// address). Build and run (as in the Output block):
//   dd if=/dev/zero of=scan.log bs=1M count=512 status=none
//   g++ -std=c++17 -O2 -Wall -Wextra fault_align.cpp -o fault_align && taskset -c 3 ./fault_align && rm scan.log
#include <cstdio>
#include <initializer_list>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

int main()
{
    const size_t size = 512UL << 20, page = 4096;
    int fd = open("scan.log", O_RDONLY);
    struct statfs sf;
    struct stat st;
    fstatfs(fd, &sf);
    fstat(fd, &st);
    std::printf("scan.log: %ld MiB on %s\n", (long)(st.st_size >> 20),
                sf.f_type == 0x01021994 ? "tmpfs" : "another fs");
    for (size_t shift : {0UL, 1UL, 15UL}) {
        char* area = (char*)mmap(nullptr, size + (1 << 20), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        char* start = (char*)(((unsigned long)area + 65535) & ~65535UL) + shift * page;
        char* p = (char*)mmap(start, size, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
        rusage r0, r1;
        getrusage(RUSAGE_SELF, &r0);
        volatile char sink = 0;
        for (size_t off = 0; off < size; off += page)
            sink = sink + p[off];
        getrusage(RUSAGE_SELF, &r1);
        std::printf("start = 64 KiB boundary + %2zu pages: minflt %ld\n", shift, r1.ru_minflt - r0.ru_minflt);
        munmap(area, size + (1 << 20));
    }
    close(fd);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
dd if=/dev/zero of=scan.log bs=1M count=512 status=none
g++ -std=c++17 -O2 -Wall -Wextra fault_align.cpp -o fault_align && taskset -c 3 ./fault_align && rm scan.log
# -> scan.log: 512 MiB on tmpfs
# -> start = 64 KiB boundary +  0 pages: minflt 8192
# -> start = 64 KiB boundary +  1 pages: minflt 8193
# -> start = 64 KiB boundary + 15 pages: minflt 8193
```

</details>

Đọc ngẫu nhiên:

- **Mapping thắng cả khi tính fault.** `pread()` 4 KiB mất 724.3 ns mỗi page. Mapping mới, có fault trong thời gian đo, mất 525.8 ns. Tính cả `mmap()` và `munmap()` thì 600.1 ns. Mapping đã nạp sẵn mất 384.8 ns, đó là chi phí của chính phép cộng.
- **Một fault tốn khoảng 1721 ns, nhưng phục vụ cả khối 16 page.** 100000 lần chọn rơi vào đủ 8192 khối 16 page của file, nên chỉ có 8193 fault.
- **`pread()` tốn thêm 339.5 ns mỗi page** so với đọc mapping đã nạp sẵn: lời gọi hệ thống và lần chép.

Nhiều file nhỏ:

- **`read()` thắng.** `open+read+close` mất 3123.4 ns mỗi file, đường mapping mất 5004.9 ns (ratio 1.60). Mỗi file 16 KiB cần đúng một fault: cửa sổ fault-around bị kẹp trong VMA 4 page (`pg/flt` 4.0). `munmap()` tốn thêm 962 ns mỗi file. Phần mapping phải trả thêm lớn hơn phần chép 16 KiB mà nó tiết kiệm.

### 10.3. File chưa có trong page cache

Chương trình dưới đây đọc `scan.log` 256 MiB trên ext4 trong VM, với page cache lạnh trước mỗi lần đo (`sync` rồi `drop_caches`). Có năm cách đọc tuần tự, và ba cách đọc ngẫu nhiên 4096 page chọn trong 65536 page. Cột `sleeps` là số lần process ngủ chờ (`ru_nvcsw`), `ms/sleep` là thời gian trung bình mỗi lần ngủ. Cột `rd_ios` và `rd_MiB` là số lần đọc và số MiB đọc từ thiết bị, `KiB/io` là cỡ trung bình mỗi lần đọc. Cột `cached after` là số page của file nằm trong cache sau lần đo. Hàng `mmap plain` và `mmap touch random` là mapping mặc định: không nạp trước và không `madvise()`. Phần sau chạy lại trên thiết bị `dm-delay` giữ mỗi bio 2 ms, giống một thiết bị chậm như USB. Bio là yêu cầu I/O mà filesystem gửi xuống block layer (mục 3.4). Trong lab này, mỗi request đọc là đúng một bio.

Thời gian trên `vda` chỉ dùng để so các cách với nhau trong VM. Đĩa ảo là một file trên host, nên lần đọc trượt cache của VM có thể được phục vụ từ RAM của host. Trên `dm-delay`, thời gian do độ trễ 2 ms quyết định.

<details>
<summary>Code</summary>

```cpp
// Cold-cache cost of read(), pread() and mmap() on one file: time, faults and block I/Os per variant.
// Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra cold_read.cpp -o cold_read && sudo ./cold_read
//   sudo ./cold_read usb/scan.log 13678   (file, variants, rounds: defaults scan.log, 12345678, 5)
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/mman.h>
#include <numeric>
#include <random>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

static const long page = 4096;
static int rounds = 5;
static const long random_pages = 4096;

static void die(const char *what) { perror(what); exit(1); }

// Variants 1-5 read the whole file in order, 6-8 read the same random pages.
static const char *names[] = {"",
    "read() 128 KiB buffer", "read() 4 KiB buffer", "mmap plain", "mmap MADV_SEQUENTIAL", "mmap MAP_POPULATE",
    "pread() 4 KiB random", "mmap touch random", "mmap MADV_RANDOM random"};

struct sample { double ms; long majflt, minflt, sleeps, rd_ios, rd_kib, cached_before, cached_after; uint64_t sum; };

static std::string sys_dir;  // /sys/dev/block/<major>:<minor> of the file system's device
static long file_size;
static std::vector<long> picks;  // random page indexes, distinct
static std::vector<char> buf(128 * 1024);

static std::string read_line(const std::string &path) {
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return "?";
    char line[256] = "";
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    line[strcspn(line, "\n")] = 0;
    return line;
}

static void disk_reads(long &ios, long &sectors) {
    long f[3] = {};
    FILE *s = fopen((sys_dir + "/stat").c_str(), "r");
    if (!s || fscanf(s, "%ld %ld %ld", &f[0], &f[1], &f[2]) != 3) die("stat");
    fclose(s);
    ios = f[0];      // field 1: read I/Os completed
    sectors = f[2];  // field 3: 512-byte sectors read
}

static long cached_pages(int fd) {
    struct cachestat_range range = {0, 0};
    struct cachestat cs = {};
    if (syscall(__NR_cachestat, fd, &range, &cs, 0) != 0) die("cachestat");
    return (long)cs.nr_cache;
}

static void drop_caches() {
    sync();
    int fd = open("/proc/sys/vm/drop_caches", O_WRONLY);
    if (fd < 0 || write(fd, "3", 1) != 1) die("drop_caches");
    close(fd);
}

static double now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static uint64_t sum_words(const char *p, long len) {
    uint64_t s = 0;
    for (long i = 0; i < len; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        s += w;
    }
    return s;
}

static uint64_t read_all(int fd, long chunk) {
    uint64_t s = 0;
    for (ssize_t n; (n = read(fd, buf.data(), chunk)) > 0;) s += sum_words(buf.data(), n);
    return s;
}

static const char *map_file(int fd, int flags, int advice) {
    void *m = mmap(nullptr, file_size, PROT_READ, MAP_SHARED | flags, fd, 0);
    if (m == MAP_FAILED) die("mmap");
    if (advice >= 0 && madvise(m, file_size, advice) != 0) die("madvise");
    return (const char *)m;
}

// The timed work of one variant; every variant sums every byte it covers.
static uint64_t work(int id, int fd) {
    uint64_t s = 0;
    const char *m = nullptr;
    switch (id) {
    case 1: return read_all(fd, 128 * 1024);
    case 2: return read_all(fd, 4096);
    case 3: m = map_file(fd, 0, -1); break;
    case 4: m = map_file(fd, 0, MADV_SEQUENTIAL); break;
    case 5: m = map_file(fd, MAP_POPULATE, -1); break;
    case 6:
        for (long p : picks) {
            if (pread(fd, buf.data(), page, p * page) != page) die("pread");
            s += sum_words(buf.data(), page);
        }
        return s;
    case 7: m = map_file(fd, 0, -1); break;
    case 8: m = map_file(fd, 0, MADV_RANDOM); break;
    }
    if (id <= 5) s = sum_words(m, file_size);
    else
        for (long p : picks) s += sum_words(m + p * page, page);
    munmap((void *)m, file_size);
    return s;
}

// One cold run: fresh open (fresh readahead state), drop the page cache, then count around work() only.
static sample run(const char *path, int id) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("open");
    drop_caches();
    sample r = {};
    r.cached_before = cached_pages(fd);
    struct rusage u0, u1;
    long ios0, sec0, ios1, sec1;
    getrusage(RUSAGE_SELF, &u0);
    disk_reads(ios0, sec0);
    double t0 = now_ms();
    r.sum = work(id, fd);
    double t1 = now_ms();
    disk_reads(ios1, sec1);
    getrusage(RUSAGE_SELF, &u1);
    r.cached_after = cached_pages(fd);
    close(fd);
    r.ms = t1 - t0;
    r.majflt = u1.ru_majflt - u0.ru_majflt;
    r.minflt = u1.ru_minflt - u0.ru_minflt;
    r.sleeps = u1.ru_nvcsw - u0.ru_nvcsw;  // voluntary context switches: times the task blocked
    r.rd_ios = ios1 - ios0;
    r.rd_kib = (sec1 - sec0) / 2;
    return r;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "scan.log";
    std::string list = argc > 2 ? argv[2] : "12345678";
    if (argc > 3) rounds = atoi(argv[3]);
    struct stat st;
    struct statfs sf;
    if (stat(path, &st) != 0 || statfs(path, &sf) != 0) die(path);
    file_size = st.st_size;
    sys_dir = "/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev));
    std::string queue = access((sys_dir + "/queue").c_str(), F_OK) == 0 ? sys_dir + "/queue" : sys_dir + "/../queue";
    std::string dev = "?";
    FILE *ue = fopen((sys_dir + "/uevent").c_str(), "r");
    char l[128];
    while (ue && fgets(l, sizeof l, ue))
        if (!strncmp(l, "DEVNAME=", 8)) dev = std::string(l + 8, strcspn(l + 8, "\n"));
    if (ue) fclose(ue);

    std::vector<long> all(file_size / page);
    std::iota(all.begin(), all.end(), 0L);
    std::shuffle(all.begin(), all.end(), std::mt19937_64(2026));
    picks.assign(all.begin(), all.begin() + random_pages);

    printf("file %s, %ld MiB, fs magic 0x%lx (ext4 = 0xef53), device %s\n", path, file_size >> 20,
           (unsigned long)sf.f_type, dev.c_str());
    printf("read_ahead_kb %s, max_sectors_kb %s, cold cache before every run: sync + drop_caches=3\n",
           read_line(queue + "/read_ahead_kb").c_str(), read_line(queue + "/max_sectors_kb").c_str());
    printf("random variants: %ld distinct 4 KiB pages out of %ld (mt19937_64 seed 2026)\n", random_pages,
           file_size / page);
    printf("round 0 discarded (maps the program's code), then %d rounds; time = median [min-max] ms\n", rounds);

    std::vector<int> ids;
    for (char c : list) ids.push_back(c - '0');
    // Round 0 maps the program's own code and libraries, so drop_caches cannot evict them later
    // (mapped folios are not evicted) and they add no faults to the measured rounds.
    std::vector<std::vector<sample>> res(9);
    for (int r = 0; r <= rounds; r++)
        for (int id : ids) {
            sample s = run(path, id);
            if (r > 0) res[id].push_back(s);
        }

    printf("var %-24s %6s %13s %6s %6s %6s %8s %6s %6s %6s %9s %6s\n", "", "time", "", "majflt", "minflt", "sleeps",
           "ms/sleep", "rd_ios", "rd_MiB", "KiB/io", "ios", "cached");
    printf("    %-24s %6s %13s %6s %6s %6s %8s %6s %6s %6s %9s %6s\n", "", "median", "[min-max] ms", "", "", "",
           "median", "", "", "", "range", "after");
    uint64_t sums[2] = {};
    bool have[2] = {}, same = true;
    for (int id : ids) {
        std::vector<sample> &v = res[id];
        std::vector<double> t, per_sleep;
        long lo = v[0].rd_ios, hi = lo, before = 0;
        int kind = id <= 5 ? 0 : 1;
        if (!have[kind]) sums[kind] = v[0].sum, have[kind] = true;
        for (sample &s : v) {
            t.push_back(s.ms);
            per_sleep.push_back(s.sleeps ? s.ms / s.sleeps : 0.0);
            lo = std::min(lo, s.rd_ios);
            hi = std::max(hi, s.rd_ios);
            before = std::max(before, s.cached_before);
            same = same && s.sum == sums[kind];
        }
        std::sort(t.begin(), t.end());
        std::sort(per_sleep.begin(), per_sleep.end());
        const sample &s = v[0];
        char range[40], ios_range[24];
        snprintf(range, sizeof range, "[%.1f-%.1f]", t.front(), t.back());
        snprintf(ios_range, sizeof ios_range, "%ld-%ld", lo, hi);
        printf("%3d %-24s %6.1f %13s %6ld %6ld %6ld %8.3f %6ld %6.1f %6.1f %9s %6ld\n", id, names[id],
               t[rounds / 2], range, s.majflt, s.minflt, s.sleeps, per_sleep[rounds / 2], s.rd_ios, s.rd_kib / 1024.0,
               s.rd_ios ? (double)s.rd_kib / s.rd_ios : 0.0, ios_range, s.cached_after);
        if (before) printf("    cached pages before a run: %ld (expected 0)\n", before);
    }
    printf("counters and cached pages after: round 1; ios range: rounds 1-%d; sleeps = voluntary context switches\n",
           rounds);
    printf("checksums equal within the sequential and within the random variants, all rounds: %s\n", same ? "yes" : "NO");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
fallocate -l 256M scan.log && dd if=/dev/urandom of=scan.log bs=1M count=256 conv=notrunc status=none && sync
g++ -std=c++17 -O2 -Wall -Wextra cold_read.cpp -o cold_read && sudo ./cold_read
# -> file scan.log, 256 MiB, fs magic 0xef53 (ext4 = 0xef53), device vda1
# -> read_ahead_kb 128, max_sectors_kb 1280, cold cache before every run: sync + drop_caches=3
# -> random variants: 4096 distinct 4 KiB pages out of 65536 (mt19937_64 seed 2026)
# -> round 0 discarded (maps the program's code), then 5 rounds; time = median [min-max] ms
# -> var                            time               majflt minflt sleeps ms/sleep rd_ios rd_MiB KiB/io       ios cached
# ->                              median  [min-max] ms                        median                          range  after
# ->   1 read() 128 KiB buffer      93.2  [87.4-113.6]      0      0   1016    0.092   2048  256.0  128.0 2048-2048  65536
# ->   2 read() 4 KiB buffer       100.4  [99.2-135.9]      0      0    943    0.106   2052  256.0  127.8 2052-2052  65536
# ->   3 mmap plain                 98.8  [92.6-109.9]      1   4096   1423    0.074   2048  256.0  128.0 2048-2048  65536
# ->   4 mmap MADV_SEQUENTIAL       92.8  [87.5-105.5]      1   4095   1070    0.070   2048  256.0  128.0 2048-2048  65536
# ->   5 mmap MAP_POPULATE          97.9  [91.6-106.0]      0   4097   1400    0.073   2048  256.0  128.0 2048-2059  65536
# ->   6 pread() 4 KiB random      126.1 [117.3-138.7]      0      0   4096    0.031   4096   16.0    4.0 4096-4096   4108
# ->   7 mmap touch random         143.8 [133.0-157.6]   1944    828   1944    0.074   2019  209.8  106.4 2019-2019  53705
# ->   8 mmap MADV_RANDOM random   123.2 [115.5-147.6]   4096      0   4094    0.030   4096   16.0    4.0 4096-4096   4096
# -> counters and cached pages after: round 1; ios range: rounds 1-5; sleeps = voluntary context switches
# -> checksums equal within the sequential and within the random variants, all rounds: yes
truncate -s 320M usb.img && LOOP=$(sudo losetup --direct-io=on -f --show usb.img)
sudo dmsetup create slow --table "0 $(sudo blockdev --getsz $LOOP) delay $LOOP 0 2"
sudo mkfs.ext4 -q -E lazy_itable_init=0,lazy_journal_init=0 /dev/mapper/slow
sudo mkdir -p usb && sudo mount /dev/mapper/slow usb && sudo chown lab:lab usb
fallocate -l 256M usb/scan.log && dd if=scan.log of=usb/scan.log bs=1M conv=notrunc status=none && sync
sudo ./cold_read usb/scan.log 13678
# -> file usb/scan.log, 256 MiB, fs magic 0xef53 (ext4 = 0xef53), device dm-0
# -> read_ahead_kb 128, max_sectors_kb 1280, cold cache before every run: sync + drop_caches=3
# -> random variants: 4096 distinct 4 KiB pages out of 65536 (mt19937_64 seed 2026)
# -> round 0 discarded (maps the program's code), then 5 rounds; time = median [min-max] ms
# -> var                            time               majflt minflt sleeps ms/sleep rd_ios rd_MiB KiB/io       ios cached
# ->                              median  [min-max] ms                        median                          range  after
# ->   1 read() 128 KiB buffer    2049.7 [2049.4-2049.9]      0      0   1025    1.998   2048  256.0  128.0 2048-2048  65536
# ->   3 mmap plain               2057.9 [2054.6-2058.9]      1   4096   1025    2.007   2048  256.0  128.0 2048-2048  65536
# ->   6 pread() 4 KiB random     8191.7 [8191.5-8191.9]      0      0   4096    2.000   4096   16.0    4.0 4096-4096   4108
# ->   7 mmap touch random        3893.0 [3892.4-3894.0]   1944    828   1944    2.003   2019  209.8  106.4 2019-2019  53705
# ->   8 mmap MADV_RANDOM random  8192.5 [8192.1-8193.1]   4096      0   4096    2.000   4096   16.0    4.0 4096-4096   4096
# -> counters and cached pages after: round 1; ios range: rounds 1-5; sleeps = voluntary context switches
# -> checksums equal within the sequential and within the random variants, all rounds: yes
sudo umount usb && sudo dmsetup remove slow && sudo losetup -d $LOOP && rm usb.img && rmdir usb
```

</details>

```bash
LC_ALL=C awk 'BEGIN {
  printf "random touches without a fault: %d\n", 4096 - 1944 - 828
  printf "MiB read, mmap random / pread: %.1f\n", 209.8 / 16.0
  printf "slow device, pread / mmap random: %.2f\n", 8191.7 / 3893.0
}'
# -> random touches without a fault: 1324
# -> MiB read, mmap random / pread: 13.1
# -> slow device, pread / mmap random: 2.10
```

Đọc tuần tự trên `vda`:

- **Cách đọc không quan trọng, số request mới quan trọng.** Cả năm cách đọc đúng 256 MiB, và bốn cách gửi đúng 2048 request 128 KiB. Thời gian chỉ từ 92.8 tới 100.4 ms. Readahead của `read()` và read-around của fault cho cùng một kiểu I/O với `read_ahead_kb` 128.
- **Mapping mặc định có 1 major fault và 4096 minor fault**, như ví dụ 1025 fault ở mục 3.4 nhưng cho file 256 MiB. `MADV_SEQUENTIAL` bỏ được một fault. Nó đọc cửa sổ đầu như `read()` tuần tự: ở page 0, cửa sổ có 32 page với `async_size` 16, nên cờ `PG_readahead` nằm ở page 16 ([readahead.c dòng 642-663](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L642-L663)). Page 16 là đầu một cửa sổ fault-around. Không còn page mang cờ nằm giữa cửa sổ như page 24 ở mục 3.4.
- **`MAP_POPULATE` đọc 256 MiB mà `majflt` là 0.** Fault đầu tiên trong `__mm_populate()` thả lock để chờ I/O và trả `VM_FAULT_RETRY`. `faultin_page()` trả `-EBUSY` ([gup.c dòng 986-989](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L986-L989)), và `__mm_populate()` gọi lại mà không kèm `FOLL_TRIED`, cờ chỉ `__get_user_pages_locked()` thêm ([dòng 1572-1574](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1572-L1574)). Lần gọi lại thấy page trong cache và được đếm minor (mục 3.2).

`read()` với buffer 4 KiB gửi 2052 request thay vì 2048. Chương trình dưới đây bật tracepoint `block:block_rq_issue` và in cỡ của từng request đọc vào `scan.log`, gộp hai lần đo lạnh:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Size histogram of the read requests issued to the disk while one command runs (tracepoint block_rq_issue),
# split into requests inside scan.log's extents and requests elsewhere. Run as root from /srv/mmap:
#   sudo ./io_sizes.sh ./cold_read scan.log 2 1
set -e
T=/sys/kernel/tracing
part=$(findmnt -n -o SOURCE -T scan.log)
disk=/sys/class/block/$(basename "$part")
start=$(cat "$disk/start")
extents=$(filefrag -v scan.log | awk -v s="$start" '$1 ~ /^[0-9]+:$/ {
    printf "%d-%d-%d ", s + ($4 + 0) * 8, s + ($5 + 1) * 8, $2 + 0 }')
echo "scan.log extents (first sector-end sector-first file page): $extents"
echo 0 > $T/tracing_on
echo 65536 > $T/buffer_size_kb
echo > $T/trace
echo 1 > $T/events/block/block_rq_issue/enable
echo 1 > $T/tracing_on
"$@" > /dev/null
echo 0 > $T/tracing_on
echo 0 > $T/events/block/block_rq_issue/enable
python3 -I - "$extents" $T/trace <<'EOF'
import collections, re, sys
ext = [tuple(map(int, r.split('-'))) for r in sys.argv[1].split()]  # (first sector, end sector, first file page)
inside, other = collections.Counter(), collections.Counter()
pages = []
lost = 0
for line in open(sys.argv[2]):
    if 'LOST' in line:
        lost += 1
    m = re.search(r'block_rq_issue: \d+,\d+ (\S+) \d+ \(\S*\) (\d+) \+ (\d+)', line)
    if not m or 'R' not in m.group(1):
        continue
    sector, count = int(m.group(2)), int(m.group(3))
    hit = [(lo, first) for lo, hi, first in ext if lo <= sector and sector + count <= hi]
    (inside if hit else other)[count // 2] += 1
    if hit:
        pages.append(((sector - hit[0][0]) // 8 + hit[0][1], count // 2))
for name, c in (('scan.log', inside), ('other', other)):
    sizes = ' '.join(f'{k}K:{c[k]}' for k in sorted(c))
    print(f'{name} reads: {sum(c.values())} requests, {sum(k * n for k, n in c.items())} KiB; size:count {sizes}')
common = inside.most_common(1)[0][0] if inside else 0
odd = [f'{p}:{k}K' for p, k in pages if k != common]
print(f'scan.log requests not of the common size {common}K (file page:size), first 16 of {len(odd)}: ' + ' '.join(odd[:16]))
print(f'lost events: {lost}')
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
chmod +x io_sizes.sh
sudo ./io_sizes.sh ./cold_read scan.log 2 1
# -> scan.log extents (first sector-end sector-first file page): 8914944-9177088-0 9193472-9455616-32768 
# -> scan.log reads: 4104 requests, 524288 KiB; size:count 16K:6 32K:2 64K:2 112K:2 128K:4092
# -> other reads: 10 requests, 420 KiB; size:count 4K:4 12K:1 20K:1 64K:1 68K:1 112K:1 128K:1
# -> scan.log requests not of the common size 128K (file page:size), first 16 of 12: 0:16K 4:32K 12:64K 32768:112K 32764:16K 65532:16K 0:16K 4:32K 12:64K 32768:112K 32764:16K 65532:16K
# -> lost events: 0
sudo ./io_sizes.sh ./cold_read scan.log 6 1
# -> scan.log extents (first sector-end sector-first file page): 8914944-9177088-0 9193472-9455616-32768 
# -> scan.log reads: 8192 requests, 32864 KiB; size:count 4K:8180 8K:2 12K:8 16K:2
# -> other reads: 11 requests, 424 KiB; size:count 4K:5 12K:1 20K:1 64K:1 68K:1 112K:1 128K:1
# -> scan.log requests not of the common size 4K (file page:size), first 16 of 12: 0:16K 17649:12K 43185:12K 14045:12K 39359:8K 3225:12K 0:16K 17649:12K 43185:12K 14045:12K 39359:8K 3225:12K
# -> lost events: 0
sudo ./io_sizes.sh ./cold_read scan.log 7 1
# -> scan.log extents (first sector-end sector-first file page): 8914944-9177088-0 9193472-9455616-32768 
# -> scan.log reads: 4038 requests, 429640 KiB; size:count 4K:14 8K:14 12K:20 16K:12 20K:22 24K:18 28K:20 32K:18 36K:34 40K:10 44K:20 48K:32 52K:32 56K:20 60K:26 64K:126 68K:136 72K:106 76K:116 80K:112 84K:94 88K:112 92K:84 96K:114 100K:88 104K:112 108K:66 112K:78 116K:86 120K:54 124K:60 128K:2182
# -> other reads: 11 requests, 424 KiB; size:count 4K:5 12K:1 20K:1 64K:1 68K:1 112K:1 128K:1
# -> scan.log requests not of the common size 128K (file page:size), first 16 of 1856: 26573:104K 11935:68K 10373:84K 6736:88K 45077:100K 29401:80K 8226:108K 49099:84K 16920:92K 8780:124K 39135:80K 36587:104K 5320:96K 56085:96K 28885:64K 33849:88K
# -> lost events: 0
```

</details>

Với `read()` 4 KiB (lệnh đầu), lần gọi đầu chỉ xin 1 page. Readahead bắt đầu với cửa sổ 4 page rồi gấp đôi: 16K ở page 0, 32K ở page 4, 64K ở page 12, rồi 128K từ page 28. Từ đó các cửa sổ lệch 4 page so với biên 32 page. Một cửa sổ đi qua chỗ nối hai extent không liền nhau của file nên bị cắt làm hai (16K ở page 32764, 112K ở page 32768). Cửa sổ cuối bị cắt ở EOF (16K ở page 65532).

Đọc ngẫu nhiên trên `vda`:

- **`pread()` 4 KiB đọc gần đúng phần cần.** 4096 request, 16.0 MiB. Cache có 4108 page sau lần đo, không phải 4096. Lần đọc page 0 mở cửa sổ đầu 16K. Năm lần đọc rơi ngay sau hai page đã đọc trước, nên readahead theo ngữ cảnh (context readahead) đọc 12K hay 8K (lệnh thứ hai ở trên). Kernel đếm page liền nhau có sẵn trong cache ngay trước page cần, và nếu số đó lớn hơn cỡ yêu cầu, nó đọc cửa sổ bằng số đó cộng cỡ yêu cầu ([readahead.c dòng 433-460](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L433-L460), [dòng 631-633](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L631-L633)).
- **Mapping mặc định đọc nhiều hơn 13.1 lần.** 1944 major fault, 2019 request, 209.8 MiB, và 53705 trong 65536 page của file nằm trong cache sau đó. Mỗi major fault đọc cửa sổ 32 page quanh page cần (mục 3.4). Cửa sổ bị cắt thành nhiều request ở chỗ page đã có trong cache, nên request có đủ cỡ từ 4K tới 128K (lệnh thứ ba ở trên). 828 lần chạm là minor fault vào page mà read-around trước đã đọc. 1324 lần chạm còn lại không fault, vì PTE đã có từ fault-around.
- **`MADV_RANDOM` giống `pread()`.** 4096 major fault, 4096 request 4 KiB, 4096 page trong cache.
- **Trên `vda`, byte đọc thêm gần như không tốn thời gian.** Ba cách đọc ngẫu nhiên mất 123.2 tới 143.8 ms dù số byte chênh 13.1 lần: `pread()` 126.1 ms cho 16.0 MiB, mapping mặc định 143.8 ms cho 209.8 MiB, `MADV_RANDOM` 123.2 ms cho 16.0 MiB. Mỗi lần ngủ chờ chỉ 0.030 tới 0.074 ms, vì đĩa ảo có thể trả dữ liệu từ RAM của host. Đọc tuần tự 256 MiB còn nhanh hơn cả ba.

Trên thiết bị 2 ms, cột `ms/sleep` là 2 ms ở mọi hàng. Thời gian bằng số lần chờ nhân 2 ms:

- **Read-around thắng.** `pread()` và `MADV_RANDOM` chờ 4096 lần: 8191.7 ms và 8192.5 ms. Mapping mặc định chỉ chờ 1944 lần, một lần cho mỗi major fault: 3893.0 ms, nhanh hơn 2.10 lần dù đọc nhiều byte hơn 13.1 lần. Một lần chờ 2 ms mang về tới 32 page, và nhiều lần chạm sau thấy page trong cache.
- **Đọc tuần tự gửi 2048 request mà chỉ chờ 1025 lần.** `read()` mất 2049.7 ms, mapping 2057.9 ms. Khi chạm page mang cờ `PG_readahead` ở đầu cửa sổ k, lúc cửa sổ đó còn đang đọc, kernel bắt đầu cửa sổ k+1 trước khi chờ ([filemap.c dòng 2512-2516](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2512-L2516) cho `read()`, [dòng 3234-3235](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3234-L3235) cho fault). Vì vậy luôn có hai cửa sổ cùng chờ.

Chương trình dưới đây ghi lại thời điểm từng bio tới `dm-0` và đếm khoảng cách giữa hai bio liên tiếp:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Times between successive read bios queued to one device (tracepoint block_bio_queue) while one command runs.
# Run as root from /srv/mmap:  sudo ./bio_gaps.sh 253,0 ./cold_read usb/scan.log 1 1
set -e
T=/sys/kernel/tracing
dev=$1
shift
echo 0 > $T/tracing_on
echo 65536 > $T/buffer_size_kb
echo > $T/trace
echo "dev == $(( (${dev%,*} << 20) | ${dev#*,} ))" > $T/events/block/block_bio_queue/filter
echo 1 > $T/events/block/block_bio_queue/enable
echo 1 > $T/tracing_on
"$@" > /dev/null
echo 0 > $T/tracing_on
echo 0 > $T/events/block/block_bio_queue/enable
echo 0 > $T/events/block/block_bio_queue/filter
python3 -I - $T/trace <<'EOF'
import collections, re, sys
times = []
for line in open(sys.argv[1]):
    m = re.search(r' (\d+\.\d+): block_bio_queue: \d+,\d+ (\S+) (\d+) \+ (\d+)', line)
    if m and 'R' in m.group(2):
        times.append(float(m.group(1)))
def bucket(ms):
    for limit, name in ((0.1, '<0.1'), (0.9, '0.1-0.9'), (1.9, '0.9-1.9'), (2.1, '1.9-2.1')):
        if ms < limit:
            return name
    return '>=2.1'
gaps = collections.Counter(bucket((b - a) * 1e3) for a, b in zip(times, times[1:]))
print(f'read bios: {len(times)}; gaps between successive bios (ms): ' +
      ' '.join(f'{k}:{gaps[k]}' for k in ('<0.1', '0.1-0.9', '0.9-1.9', '1.9-2.1', '>=2.1')))
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
chmod +x bio_gaps.sh
sudo ./bio_gaps.sh 253,0 ./cold_read usb/scan.log 1 1
# -> read bios: 4180; gaps between successive bios (ms): <0.1:2115 0.1-0.9:12 0.9-1.9:9 1.9-2.1:2033 >=2.1:10
sudo ./bio_gaps.sh 253,0 ./cold_read usb/scan.log 3 1
# -> read bios: 4180; gaps between successive bios (ms): <0.1:2118 0.1-0.9:10 0.9-1.9:5 1.9-2.1:2039 >=2.1:7
sudo ./bio_gaps.sh 253,0 ./cold_read usb/scan.log 6 1
# -> read bios: 8545; gaps between successive bios (ms): <0.1:332 0.1-0.9:19 0.9-1.9:17 1.9-2.1:8155 >=2.1:21
sudo ./bio_gaps.sh 253,0 ./cold_read usb/scan.log 7 1
# -> read bios: 4194; gaps between successive bios (ms): <0.1:285 0.1-0.9:17 0.9-1.9:16 1.9-2.1:3858 >=2.1:17
```

</details>

Với đọc tuần tự (hai lệnh đầu), khoảng một nửa khoảng cách dưới 0.1 ms và nửa còn lại khoảng 2 ms: bio đi theo cặp, mỗi cặp một lần chờ. Với `pread()` (lệnh thứ ba), gần như mọi khoảng cách đều khoảng 2 ms.

> `MADV_RANDOM` luôn tiết kiệm byte đọc và page cache (16.0 MiB so với 209.8 MiB). Về thời gian, nó nhanh hơn một chút trên `vda` nhưng chậm hơn 2.10 lần trên thiết bị 2 ms. Trên thiết bị mà độ trễ mỗi lần đọc lớn, như USB, đừng tắt read-around chỉ vì truy cập là ngẫu nhiên.

### 10.4. Chọn `read()` hay mmap

<div align="center">

| Việc | Nên dùng | Số đo |
|:---|:---|:---|
| Quét một lần file lớn đã có trong cache | Mapping với `MAP_POPULATE` hay `MADV_POPULATE_READ`, hoặc `read()` buffer 128 KiB | 331.2 so với 490.8 ns mỗi page |
| Đọc ngẫu nhiên nhiều lần một file lớn trong cache | Mapping | 525.8 so với 724.3 ns mỗi page |
| Nhiều file nhỏ, mỗi file đọc một lần | `read()` | 3123.4 so với 5004.9 ns mỗi file |
| File chưa có trong cache, đọc tuần tự | Cách nào cũng được | Cùng 2048 request 128 KiB |
| File chưa có trong cache, đọc ngẫu nhiên trên thiết bị chậm | Mapping, không `MADV_RANDOM` | 3893.0 so với 8191.7 ms |
| File trên thiết bị có thể lỗi hay bị rút | `read()` | Lỗi I/O là `EIO`, không phải SIGBUS (mục 6.4) |

</div>

> mmap không tự nhanh hơn `read()`. Nó bỏ được lần chép, nhưng mỗi fault tốn khoảng 1721 ns và `munmap()` phải xóa PTE và flush TLB. Mapping thắng khi file lớn và được đọc nhiều lần. `read()` thắng khi file nhỏ, và khi chương trình phải sống sót qua lỗi của thiết bị.

## 11. Ứng dụng trên Linux

Hai ca đầu là code của MetaDefender Drive (MDD). Ca thứ nhất là database SQLite mà process đọc không có quyền ghi. Ca thứ hai là cách tra danh sách hash cho từng file quét. Hai ca sau là open source, cho hai việc sản phẩm không làm: thay file mà process khác đang map, và chia sẻ một file chỉ đọc giữa nhiều process. Code sản phẩm được chép nguyên file vào `code/mdd/` và `code/dtk/`.

### 11.1. Journal mode của hash list

**Bài toán.** MDD giữ danh sách Skip by Hash trong database SQLite `hashes.db3` trên Drive. Backend mở file này để ghi ([HashListDatabase.cpp dòng 189](code/mdd/mdd-drive-backend/HashList/HashListDatabase.cpp#L189)). Toolkit trên Windows cũng tạo được nó ([DriveHashList.cpp dòng 184-213](code/dtk/NewMetaDefender-Drive-Creator/DriveHashList.cpp#L184-L213)). Process quét `mdproxy` chạy không có quyền root, và mở file với `SQLite::OPEN_READONLY` mỗi lần bắt đầu một job quét ([SkipByHashLookup.cpp dòng 83-96](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L83-L96)). Ở WAL mode ([wal.md](../../database/sqlite/recovery/wal/wal.md)), database có thêm hai file. File `-wal` chứa các page mà transaction SQLite mới commit. File `-shm` chứa wal-index, bảng cho biết page nào nằm ở frame nào của `-wal`. Mọi connection map `-shm` với `MAP_SHARED` để dùng chung một wal-index, như hai process dùng chung một file ở [shared_memory.md mục 3.5](../../multithread/process/ipc/shared_memory/shared_memory.md#35-file-thường-với-map_shared). Câu hỏi là reader chỉ có quyền đọc thì dùng được database WAL tới đâu.

Drive chạy SQLite 3.45.1 của Ubuntu 24.04 ([os-packages.txt dòng 692](code/mdd/mdd-drive-root/scripts/blackduck-scan/os-packages.txt#L692)), và `MDProxy` link thư viện `sqlite3` của hệ thống ([CMakeLists.txt dòng 218](code/mdd/mdd-drive-root/CMakeLists.txt#L218)). Bản này xử lý `-wal` và `-shm` theo bốn quy tắc:

- **`-wal` và `-shm` được mở để ghi trước.** Dù database được mở chỉ đọc, SQLite mở `-wal` với `SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE` ([wal.c dòng 1711-1714](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/wal.c#L1711-L1714)) và `-shm` với `O_RDWR|O_CREAT` ([os_unix.c dòng 4752-4775](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L4752-L4775)). Bị từ chối thì nó mở lại chỉ đọc nếu file đã có, và đánh dấu `-shm` là `isReadonly`. Nếu `-wal` chưa có, `unixOpen()` trả `SQLITE_READONLY_DIRECTORY` ([os_unix.c dòng 6389-6402](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L6389-L6402)).
- **`-shm` được map từng vùng 32 KiB.** `unixShmMap()` gọi `mmap(MAP_SHARED)` với `PROT_READ` nếu `isReadonly`, còn lại `PROT_READ|PROT_WRITE` ([dòng 4922-4957](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L4922-L4957)). 32 KiB là `WALINDEX_PGSZ` ([wal.c dòng 616-620](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/wal.c#L616-L620)). Với page 4 KiB, mỗi lời gọi `mmap()` map đúng một vùng ([os_unix.c dòng 4510-4524](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L4510-L4524)).
- **`-shm` dài ra bằng `write()`, không bằng `ftruncate()`.** SQLite ghi một byte vào cuối mỗi page 4 KiB mới. Comment giải thích: *"writing to all new pages forces the OS to allocate them immediately, which reduces the chances of SIGBUS while accessing the mapped region later on"* ([dòng 4880-4909](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L4880-L4909)). Đó là tình huống ở mục 4.2: khi đĩa đầy, ghi qua mapping vào lỗ (hole) của file là SIGBUS, còn `write()` chỉ trả `ENOSPC`.
- **Khi không có writer, reader read-only không dùng `-shm`.** Mỗi connection đang dùng `-shm` giữ một read lock trên file đó, gọi là deadman switch (DMS). Không ai giữ lock thì `-shm` phải được khởi tạo lại, việc mà reader chỉ đọc không làm được. Khi đó `unixLockSharedMemory()` trả `SQLITE_READONLY_CANTINIT` ([dòng 4562-4602](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L4562-L4602)), và SQLite dựng wal-index trong heap từ nội dung `-wal` ([wal.c dòng 2643-2655](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/wal.c#L2643-L2655)).

Lab dưới đây kiểm các quy tắc đó trong VM. Thư mục `settings` thuộc root, mode 0755, nên user `lab` không ghi được. Chương trình đầu tiên tạo database theo đúng schema của backend ([HashListDatabase.cpp dòng 27-44](code/mdd/mdd-drive-backend/HashList/HashListDatabase.cpp#L27-L44)), với số dòng cho trước:

<details>
<summary>Code</summary>

```c
// Builds a Skip by Hash list hashes.db3 (journal_mode=DELETE) with the product schema and N rows. Build and run (as in the Output block):
//   gcc -O2 -Wall -Wextra make_hashes.c -o make_hashes -lsqlite3 && sudo ./make_hashes settings/hashes.db3 100000
#include <inttypes.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

static const char *schema =
    "PRAGMA journal_mode=DELETE;"
    "CREATE TABLE hash_list("
    " hash_type TEXT NOT NULL COLLATE NOCASE CHECK(hash_type IN ('md5', 'sha1', 'sha256')),"
    " hash TEXT NOT NULL COLLATE NOCASE CHECK(hash NOT GLOB '*[^0-9a-f]*' AND ("
    "  (hash_type = 'md5' AND length(hash) = 32) OR"
    "  (hash_type = 'sha1' AND length(hash) = 40) OR"
    "  (hash_type = 'sha256' AND length(hash) = 64))),"
    " file_name TEXT NOT NULL DEFAULT '' COLLATE NOCASE,"
    " reason TEXT NOT NULL DEFAULT '' CHECK(length(reason) <= 255),"
    " source TEXT NOT NULL CHECK(source IN ('ui', 'auto')),"
    " action TEXT NOT NULL DEFAULT 'safe' CHECK(action IN ('safe', 'unsafe')),"
    " updated_at INTEGER NOT NULL,"
    " PRIMARY KEY(hash_type, hash)"
    ") WITHOUT ROWID;"
    "CREATE INDEX idx_hash_list_updated_at ON hash_list(updated_at DESC, hash);";

// Row i gets the same hash in make_hashes.c and mmap_size_rss.c.
static uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static void make_hash(uint64_t row, int hex_len, char *out)
{
    for (int j = 0; j < hex_len; j += 16)
        snprintf(out + j, 17, "%016" PRIx64, mix(row * 4 + j / 16));
    out[hex_len] = 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <database> <rows>\n", argv[0]);
        return 2;
    }
    long rows = atol(argv[2]);
    sqlite3 *db = NULL;
    sqlite3_stmt *insert = NULL;
    if (sqlite3_open(argv[1], &db) != SQLITE_OK ||
        sqlite3_exec(db, schema, NULL, NULL, NULL) != SQLITE_OK ||
        sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db,
                           "INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action,"
                           " updated_at) VALUES(?, ?, ?, ?, 'auto', ?, ?)",
                           -1, &insert, NULL) != SQLITE_OK) {
        fprintf(stderr, "setup: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    for (long i = 0; i < rows; i++) {
        char hash[80], file_name[64], reason[128];
        int is_sha1 = i % 10 == 9;
        int is_unsafe = i % 7 == 0;
        make_hash(i, is_sha1 ? 40 : 64, hash);
        snprintf(file_name, sizeof file_name, "setup_%ld.exe", i);
        if (is_unsafe)
            snprintf(reason, sizeof reason, "Matched threat feed entry %06ld, quarantine on sight", i);
        else
            snprintf(reason, sizeof reason, "Known clean vendor installer, approved by ticket SEC-%06ld", i);
        sqlite3_bind_text(insert, 1, is_sha1 ? "sha1" : "sha256", -1, SQLITE_STATIC);
        sqlite3_bind_text(insert, 2, hash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert, 3, file_name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert, 4, reason, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert, 5, is_unsafe ? "unsafe" : "safe", -1, SQLITE_STATIC);
        sqlite3_bind_int64(insert, 6, 1764720000 + i);
        if (sqlite3_step(insert) != SQLITE_DONE) {
            fprintf(stderr, "insert: %s\n", sqlite3_errmsg(db));
            return 1;
        }
        sqlite3_reset(insert);
    }
    sqlite3_finalize(insert);
    sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);

    sqlite3_stmt *dbstat = NULL;
    sqlite3_prepare_v2(db,
                       "SELECT name, count(*), sum(pgsize), min(pageno), max(pageno) FROM dbstat GROUP BY name ORDER BY 3 DESC",
                       -1, &dbstat, NULL);
    while (sqlite3_step(dbstat) == SQLITE_ROW)
        printf("btree %-24s %7lld pages %11lld bytes, page numbers %lld-%lld\n", sqlite3_column_text(dbstat, 0),
               (long long)sqlite3_column_int64(dbstat, 1), (long long)sqlite3_column_int64(dbstat, 2),
               (long long)sqlite3_column_int64(dbstat, 3), (long long)sqlite3_column_int64(dbstat, 4));
    sqlite3_finalize(dbstat);
    sqlite3_close(db);
    struct stat st;
    stat(argv[1], &st);
    printf("file  %s rows %ld size %lld bytes\n", argv[1], rows, (long long)st.st_size);
    return 0;
}
```

</details>

Root tạo hai database 1000 dòng: `hashes.db3` ở DELETE mode và `hashes_wal.db3` ở WAL mode. Chương trình `wal_reader` chạy dưới user `lab`. Nó mở database với `SQLITE_OPEN_READONLY`, đếm số dòng, rồi in mã lỗi, cờ mở của từng file và dòng maps của `-shm`. Chương trình `hash_writer` chạy dưới root, thêm 50 dòng rồi giữ connection mở. Mỗi lần chạy đổi một điều kiện so với lần trước:

<details>
<summary>Code</summary>

```c
// Opens hashes*.db3 with SQLITE_OPEN_READONLY, counts rows and shows how the -shm file is opened and mapped. Build and run (as in the Output block):
//   gcc -O2 -Wall -Wextra wal_reader.c -o wal_reader -lsqlite3 && ./wal_reader settings/hashes.db3
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <libgen.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void on_log(void *arg, int code, const char *msg)
{
    (void)arg;
    printf("log      code %d: \"%s\"\n", code, msg);
}

static void describe_file(const char *path, char *out, size_t size)
{
    struct stat st;
    if (stat(path, &st) != 0)
        snprintf(out, size, "%s absent", basename((char *)path));
    else
        snprintf(out, size, "%s uid %u %04o %lld", basename((char *)path), st.st_uid, st.st_mode & 07777,
                 (long long)st.st_size);
}

static void show_files(const char *db, const char *label)
{
    char path[512], dir[600], main_db[600], wal[600], shm[600];
    snprintf(path, sizeof path, "%s", db);
    describe_file(dirname(path), dir, sizeof dir);
    describe_file(db, main_db, sizeof main_db);
    snprintf(path, sizeof path, "%s-wal", db);
    describe_file(path, wal, sizeof wal);
    snprintf(path, sizeof path, "%s-shm", db);
    describe_file(path, shm, sizeof shm);
    printf("%-8s %s | %s | %s | %s\n", label, dir, main_db, wal, shm);
}

static void show_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        char link_path[300], target[512], info_path[300], line[128];
        snprintf(link_path, sizeof link_path, "/proc/self/fd/%s", entry->d_name);
        ssize_t n = readlink(link_path, target, sizeof target - 1);
        if (n <= 0)
            continue;
        target[n] = 0;
        if (strstr(target, "hashes") == NULL)
            continue;
        snprintf(info_path, sizeof info_path, "/proc/self/fdinfo/%s", entry->d_name);
        FILE *info = fopen(info_path, "r");
        unsigned flags = 0;
        while (fgets(line, sizeof line, info))
            sscanf(line, "flags: %o", &flags);
        fclose(info);
        printf("fd       %-18s 0%o %s%s%s%s\n", basename(target), flags,
               (flags & O_ACCMODE) == O_RDWR ? "O_RDWR" : "O_RDONLY",
               flags & O_NOFOLLOW ? "|O_NOFOLLOW" : "", flags & O_CLOEXEC ? "|O_CLOEXEC" : "",
               flags & 0100000 ? "|O_LARGEFILE" : "");
    }
    closedir(dir);
}

static void show_shm_maps(void)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, maps)) {
        if (strstr(line, "-shm") == NULL)
            continue;
        unsigned long start, end;
        char perms[8];
        sscanf(line, "%lx-%lx %7s", &start, &end, perms);
        printf("maps     %s %lu KiB  %s", perms, (end - start) / 1024, strrchr(line, '/') + 1);
        found = 1;
    }
    if (!found)
        printf("maps     no -shm mapping\n");
    fclose(maps);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <database>\n", argv[0]);
        return 2;
    }
    const char *db_path = argv[1];
    sqlite3_config(SQLITE_CONFIG_LOG, on_log, NULL);
    printf("reader   sqlite %s %.19s, euid %u, SQLITE_OPEN_READONLY\n", sqlite3_libversion(), sqlite3_sourceid(),
           geteuid());
    show_files(db_path, "before");

    sqlite3 *db = NULL;
    int open_rc = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL);
    sqlite3_stmt *stmt = NULL;
    long long count = -1;
    int rc = sqlite3_prepare_v2(db, "SELECT count(*) FROM hash_list", -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW)
            count = sqlite3_column_int64(stmt, 0);
    }
    printf("result   open rc %d, count %lld, last rc %d (extended %d): \"%s\"\n", open_rc, count, rc,
           sqlite3_extended_errcode(db), sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    show_fds();
    show_shm_maps();
    sqlite3_close(db);
    show_files(db_path, "after");
    return 0;
}
```

```c
// Root writer for the wal_reader rows: inserts rows and, with "hold", keeps its connection open. Build and run (as in the Output block):
//   gcc -O2 -Wall -Wextra hash_writer.c -o hash_writer -lsqlite3 && sudo ./hash_writer settings/hashes_wal.db3 50 hold
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <database> <rows> hold|close\n", argv[0]);
        return 2;
    }
    int rows = atoi(argv[2]);
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(argv[1], &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        fprintf(stderr, "open: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    char sql[512];
    snprintf(sql, sizeof sql,
             "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < %d) "
             "INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action, updated_at) "
             "SELECT 'sha256', printf('%%016x%%016x%%016x%%016x', random(), random(), random(), random()), "
             "'update_' || i || '.msi', 'added by writer', 'auto', 'safe', unixepoch() FROM n",
             rows);
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "insert: %s\n", err);
        return 1;
    }
    printf("writer   committed %d rows, pid %d, %s\n", sqlite3_changes(db), getpid(), argv[3]);
    fflush(stdout);
    if (strcmp(argv[3], "hold") == 0)
        pause();
    sqlite3_close(db);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -Wextra make_hashes.c -o make_hashes -lsqlite3
gcc -O2 -Wall -Wextra hash_writer.c -o hash_writer -lsqlite3
gcc -O2 -Wall -Wextra wal_reader.c -o wal_reader -lsqlite3
sudo install -d -o root -g root -m 0755 settings
sudo ./make_hashes settings/hashes.db3 1000 | tail -1
# -> file  settings/hashes.db3 rows 1000 size 356352 bytes
sudo ./make_hashes settings/hashes_wal.db3 1000 | tail -1
# -> file  settings/hashes_wal.db3 rows 1000 size 356352 bytes
sudo sqlite3 settings/hashes_wal.db3 'PRAGMA journal_mode=WAL'
# -> wal
./wal_reader settings/hashes.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 0 0755 4096 | hashes.db3 uid 0 0644 356352 | hashes.db3-wal absent | hashes.db3-shm absent
# -> result   open rc 0, count 1000, last rc 100 (extended 100): "another row available"
# -> fd       hashes.db3         02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     no -shm mapping
# -> after    settings uid 0 0755 4096 | hashes.db3 uid 0 0644 356352 | hashes.db3-wal absent | hashes.db3-shm absent
./wal_reader settings/hashes_wal.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal absent | hashes_wal.db3-shm absent
# -> log      code 14: "cannot open file at line 6406 of [e876e51a0e]"
# -> log      code 14: "os_unix.c:6406: (2) open(/srv/mmap/settings/hashes_wal.db3-wal) - "
# -> log      code 1544: "attempt to write a readonly database in "SELECT count(*) FROM hash_list""
# -> result   open rc 0, count -1, last rc 8 (extended 1544): "attempt to write a readonly database"
# -> fd       hashes_wal.db3     02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     no -shm mapping
# -> after    settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal absent | hashes_wal.db3-shm absent
(sudo ./hash_writer settings/hashes_wal.db3 50 hold &); sleep 1
# -> writer   committed 50 rows, pid 7708, hold
./wal_reader settings/hashes_wal.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal uid 0 0644 185432 | hashes_wal.db3-shm uid 0 0644 32768
# -> result   open rc 0, count 1050, last rc 100 (extended 100): "another row available"
# -> fd       hashes_wal.db3     02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-wal 02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-shm 02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     r--s 32 KiB  hashes_wal.db3-shm
# -> after    settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal uid 0 0644 185432 | hashes_wal.db3-shm uid 0 0644 32768
sudo pkill -KILL -x hash_writer; sleep 1
./wal_reader settings/hashes_wal.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal uid 0 0644 185432 | hashes_wal.db3-shm uid 0 0644 32768
# -> log      code 283: "recovered 45 frames from WAL file /srv/mmap/settings/hashes_wal.db3-wal"
# -> result   open rc 0, count 1050, last rc 100 (extended 100): "another row available"
# -> fd       hashes_wal.db3     02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-wal 02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-shm 02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     no -shm mapping
# -> after    settings uid 0 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal uid 0 0644 185432 | hashes_wal.db3-shm uid 0 0644 32768
sudo chown -R lab:lab settings
./wal_reader settings/hashes_wal.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 1000 0755 4096 | hashes_wal.db3 uid 1000 0644 356352 | hashes_wal.db3-wal uid 1000 0644 185432 | hashes_wal.db3-shm uid 1000 0644 32768
# -> log      code 283: "recovered 45 frames from WAL file /srv/mmap/settings/hashes_wal.db3-wal"
# -> result   open rc 0, count 1050, last rc 100 (extended 100): "another row available"
# -> fd       hashes_wal.db3     02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-wal 02500002 O_RDWR|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-shm 02500002 O_RDWR|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     rw-s 32 KiB  hashes_wal.db3-shm
# -> after    settings uid 1000 0755 4096 | hashes_wal.db3 uid 1000 0644 356352 | hashes_wal.db3-wal uid 1000 0644 185432 | hashes_wal.db3-shm uid 1000 0644 32768
sudo rm -f settings/hashes_wal.db3 settings/hashes_wal.db3-wal settings/hashes_wal.db3-shm
sudo chown root:root settings
sudo ./make_hashes settings/hashes_wal.db3 1000 | tail -1
# -> file  settings/hashes_wal.db3 rows 1000 size 356352 bytes
sudo sqlite3 settings/hashes_wal.db3 'PRAGMA journal_mode=WAL'
# -> wal
sudo chown lab:lab settings
./wal_reader settings/hashes_wal.db3
# -> reader   sqlite 3.45.1 2024-01-30 16:01:20, euid 1000, SQLITE_OPEN_READONLY
# -> before   settings uid 1000 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal absent | hashes_wal.db3-shm absent
# -> result   open rc 0, count 1000, last rc 100 (extended 100): "another row available"
# -> fd       hashes_wal.db3     02500000 O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-wal 02500002 O_RDWR|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> fd       hashes_wal.db3-shm 02500002 O_RDWR|O_NOFOLLOW|O_CLOEXEC|O_LARGEFILE
# -> maps     rw-s 32 KiB  hashes_wal.db3-shm
# -> after    settings uid 1000 0755 4096 | hashes_wal.db3 uid 0 0644 356352 | hashes_wal.db3-wal uid 1000 0644 0 | hashes_wal.db3-shm uid 1000 0644 32768
```

</details>

<div align="center">

| Lần chạy | Điều kiện | Kết quả | `-shm` trong maps của reader |
|:---|:---|:---|:---|
| 1 | `hashes.db3`, DELETE mode | 1000 dòng | Không có |
| 2 | WAL, writer đã đóng, không có `-wal` và `-shm` | Lỗi 1544 ở câu lệnh đầu | Không có |
| 3 | WAL, writer root đang mở database | 1050 dòng | `r--s` 32 KiB |
| 4 | Như 3, writer bị `kill -9` | 1050 dòng, log 283 | Không có |
| 5 | Như 4, mọi file thuộc `lab` | 1050 dòng, log 283 | `rw-s` 32 KiB |
| 6 | Như 2, thư mục thuộc `lab` | 1000 dòng | `rw-s` 32 KiB |

</div>

Từng lần chạy:

- **1, DELETE mode**: reader chỉ mở một file, `O_RDONLY`, và không map gì.
- **2, WAL không có `-wal`**: `sqlite3_open_v2()` vẫn trả 0, vì lúc mở SQLite chưa đọc file. Lỗi hiện ra ở câu lệnh đầu tiên: tạo `-wal` thất bại vì thư mục thuộc root. 1544 là `SQLITE_READONLY_DIRECTORY`, bằng `8 | (6 << 8)`, tức `SQLITE_READONLY` với mã mở rộng 6 ([sqlite.h.in dòng 546-551](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/sqlite.h.in#L546-L551)). Hai dòng log mã 14 do `unixLogError()` ghi ([os_unix.c dòng 6405-6407](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L6405-L6407)). Dòng thứ hai in errno 2 chứ không phải `EACCES`, vì `access()`, hàm kiểm `-wal` có tồn tại không, chạy sau `open()` và ghi đè errno.
- **3, writer đang sống**: `-wal` và `-shm` đã có, nên reader mở lại cả hai `O_RDONLY`. Writer giữ lock DMS, nên reader dùng `-shm` của writer, map nó chỉ đọc (`r--s`). Số dòng 1050 gồm 50 dòng chỉ nằm trong `-wal`.
- **4, writer bị kill**: không ai giữ lock DMS. Reader nhận `SQLITE_READONLY_CANTINIT`, dựng wal-index trong heap, và log mã 283 "recovered 45 frames". Fd của `-shm` vẫn mở nhưng không có mapping nào.
- **5, reader ghi được**: `SQLITE_OPEN_READONLY` chỉ áp cho file database. Reader mở `-wal` và `-shm` với `O_RDWR`, khởi tạo lại `-shm` và map nó `rw-s`.
- **6, thư mục thuộc reader**: reader tự tạo `-wal` và `-shm`. Hai file còn lại sau khi reader thoát, thuộc uid 1000: `-wal` 0 byte, `-shm` 32768 byte (dòng `after`).

**Cách làm.** Backend chuyển database về `journal_mode=DELETE` mỗi lần mở ([HashListDatabase.cpp dòng 246-280](code/mdd/mdd-drive-backend/HashList/HashListDatabase.cpp#L246-L280)). Nó chạy checkpoint `TRUNCATE` để gộp nội dung `-wal` vào file chính, đổi journal mode và đọc lại mode đang dùng, đặt `synchronous=FULL`, rồi xóa `-wal` và `-shm` còn sót. Toolkit tạo database thẳng ở DELETE mode trong một file `.part`, rồi mới chuyển nó vào chỗ ([DriveHashList.cpp dòng 184-213](code/dtk/NewMetaDefender-Drive-Creator/DriveHashList.cpp#L184-L213), [ignition_slots.cpp dòng 815-837](code/dtk/MetadefenderDriveShared/ignition_slots.cpp#L815-L837)). Test của Toolkit kiểm journal mode là `delete` ([CmHashListTest.cpp dòng 208](code/dtk/CreatorTest/CmHashListTest.cpp#L208)). Ở DELETE mode, journal chỉ có trong lúc transaction SQLite commit, nên reader chỉ cần quyền đọc một file, như lần chạy 1. Database hash cache của mỗi lần quét dùng cùng cách: backend dựng bản mới ở DELETE mode rồi `rename()` đè lên bản cũ ([database.h dòng 566-582](code/mdd/mdd-drive-backend/database/database.h#L566-L582), [recovery.md mục 5.2](../../database/sqlite/recovery/recovery.md#52-journal-mode-cho-hash-cache-theo-từng-scan)), và `mdproxy` mở nó với `OPEN_READONLY` ([database.cpp dòng 22](code/mdd/xplat/client/infection/database.cpp#L22)).

> Ở WAL mode, connection chỉ đọc vẫn mở `-wal`, mở và map `-shm`, và phải tạo `-wal` nếu file chưa có. Reader không ghi được thư mục chỉ chạy khi hai file đó đã có sẵn. Database cho process khác đọc với quyền tối thiểu thì để ở DELETE mode.

### 11.2. Skip by Hash và `mmap_size`

**Bài toán.** Với mỗi file quét, `mdproxy` phải biết hash của file có trong danh sách Skip by Hash không. Danh sách có tối đa 100000 dòng ([SkipByHashLookup.cpp dòng 33](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L33)). Có hai cách tra. Cách thứ nhất hỏi SQLite cho từng file, có thể kèm `PRAGMA mmap_size` để SQLite đọc page thẳng từ một mapping của database. Cách thứ hai đọc cả bảng một lần vào một hash map trong RAM. Câu hỏi của mục này là mapping của `mmap_size` được tính vào RSS, cgroup và `oom_score` như thế nào.

SQLite mặc định không map database. `SQLITE_DEFAULT_MMAP_SIZE` là 0, và trần `SQLITE_MAX_MMAP_SIZE` trên Linux là `0x7fff0000` byte ([sqliteInt.h dòng 1059-1083](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/sqliteInt.h#L1059-L1083)). Với `mmap_size=0`, mỗi page đi qua `pread()` vào page cache riêng của SQLite ([page_cache.md mục 2](../../database/sqlite/page_cache/page_cache.md#2-hai-tầng-cache)). Với `mmap_size` lớn hơn 0, `unixMapfile()` map `min(kích thước file, mmap_size)` byte đầu của database ([os_unix.c dòng 5399-5421](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L5399-L5421)). `unixRemapfile()` map với `PROT_READ` và `MAP_SHARED` ([dòng 5307-5381](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L5307-L5381)). `unixFetch()` trả con trỏ vào mapping thay vì chép page ([dòng 5436-5460](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c#L5436-L5460)). Nhờ vậy các connection dùng chung page trong page cache của kernel, thay vì mỗi connection giữ một bản ([page_cache.md mục 7](../../database/sqlite/page_cache/page_cache.md#7-cache-riêng-cho-mỗi-connection)).

Chương trình dưới đây dựng bảng 100000 dòng, đúng trần của sản phẩm, rồi chạy hai workload dưới user `lab`. Mỗi lần chạy nằm trong một cgroup riêng (`systemd-run --scope`). W1 là một câu `SELECT hash, action, reason` đọc mọi dòng sha256 và sha1. W2 là 100000 lần tra `SELECT action, reason ... WHERE hash=?`, 10% trúng. Mỗi workload chạy với `mmap_size` 0 và 268435456 (256 MiB), sau `drop_caches` (cache trống) hay sau khi `cat` đã đọc cả file (cache đủ). Chương trình in RSS từ `/proc/self/status`, `Rss` và `Pss` của mapping database từ smaps, `memory.current` và `memory.stat` của cgroup, rồi `oom_score`. `cache_pages` đếm page của file trong page cache bằng `cachestat()`.

<details>
<summary>Code</summary>

```c
// Loads a Skip by Hash list with PRAGMA mmap_size=0 or >0 and prints RSS, smaps, oom_score and cgroup charge. Build and run (as in the Output block):
//   gcc -O2 -Wall -Wextra mmap_size_rss.c -o mmap_size_rss -lsqlite3 && sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-cold-0 ./mmap_size_rss settings/hashes.db3 100000 w1 0
#define _GNU_SOURCE
#include <ctype.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

static uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static void make_hash(uint64_t row, int hex_len, char *out)
{
    for (int j = 0; j < hex_len; j += 16)
        snprintf(out + j, 17, "%016" PRIx64, mix(row * 4 + j / 16));
    out[hex_len] = 0;
}

static long read_field(const char *path, const char *key)
{
    FILE *f = fopen(path, "r");
    char line[256];
    long value = -1;
    size_t len = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, len) == 0 && (line[len] == ':' || line[len] == ' ')) {
            value = atol(line + len + 1);
            break;
        }
    if (f)
        fclose(f);
    return value;
}

static long read_number(const char *path)
{
    FILE *f = fopen(path, "r");
    long value = -1;
    if (f) {
        if (fscanf(f, "%ld", &value) != 1)
            value = -1;
        fclose(f);
    }
    return value;
}

struct snapshot {
    long vm_rss, rss_anon, rss_file, rss_shmem, map_rss, map_pss;
    long cg_current, cg_anon, cg_file, cg_file_mapped;
};

static char cgroup_dir[512];

// Fields 1 and 3 of /sys/block/vda/stat: completed read I/Os and 512-byte sectors read.
static void read_disk(long *ios, long *sectors)
{
    FILE *f = fopen("/sys/block/vda/stat", "r");
    long merges;
    if (!f || fscanf(f, "%ld %ld %ld", ios, &merges, sectors) != 3)
        *ios = *sectors = -1;
    if (f)
        fclose(f);
}

static void find_cgroup(void)
{
    FILE *f = fopen("/proc/self/cgroup", "r");
    char line[400];
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        snprintf(cgroup_dir, sizeof cgroup_dir, "/sys/fs/cgroup%s", strstr(line, "::") + 2);
    }
    fclose(f);
}

static void take_snapshot(struct snapshot *s)
{
    s->vm_rss = read_field("/proc/self/status", "VmRSS");
    s->rss_anon = read_field("/proc/self/status", "RssAnon");
    s->rss_file = read_field("/proc/self/status", "RssFile");
    s->rss_shmem = read_field("/proc/self/status", "RssShmem");
    s->map_rss = s->map_pss = 0;
    FILE *f = fopen("/proc/self/smaps", "r");
    char line[512];
    int in_db = 0;
    while (fgets(line, sizeof line, f)) {
        if (isxdigit((unsigned char)line[0]) && !isupper((unsigned char)line[0])) {
            in_db = strstr(line, "hashes.db3") != NULL;
            continue;
        }
        if (in_db && strncmp(line, "Rss:", 4) == 0)
            s->map_rss += atol(line + 4);
        if (in_db && strncmp(line, "Pss:", 4) == 0)
            s->map_pss += atol(line + 4);
    }
    fclose(f);
    char path[600];
    snprintf(path, sizeof path, "%s/memory.current", cgroup_dir);
    s->cg_current = read_number(path) / 1024;
    snprintf(path, sizeof path, "%s/memory.stat", cgroup_dir);
    s->cg_anon = read_field(path, "anon") / 1024;
    s->cg_file = read_field(path, "file") / 1024;
    s->cg_file_mapped = read_field(path, "file_mapped") / 1024;
}

static long run_w1(sqlite3 *db)
{
    sqlite3_stmt *stmt = NULL;
    long rows = 0, bytes = 0;
    sqlite3_prepare_v2(db, "SELECT hash, action, reason FROM hash_list WHERE hash_type IN ('sha256','sha1')",
                       -1, &stmt, NULL);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        for (int c = 0; c < 3; c++) {
            sqlite3_column_text(stmt, c);
            bytes += sqlite3_column_bytes(stmt, c);
        }
        rows++;
    }
    sqlite3_finalize(stmt);
    (void)bytes;
    return rows;
}

static long run_w2(sqlite3 *db, long table_rows)
{
    sqlite3_stmt *stmt = NULL;
    long hits = 0;
    char hash[80];
    sqlite3_prepare_v2(db, "SELECT action, reason FROM hash_list WHERE hash_type='sha256' AND hash=?", -1,
                       &stmt, NULL);
    for (long k = 0; k < 100000; k++) {
        if (k % 10 == 0) {
            long row = (k / 10 * 7) % table_rows;
            if (row % 10 == 9)
                row -= 1;
            make_hash(row, 64, hash);
        } else {
            make_hash(1000000000 + k, 64, hash);
        }
        sqlite3_bind_text(stmt, 1, hash, 64, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            sqlite3_column_text(stmt, 1);
            hits++;
        }
        sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    return hits;
}

static long pragma_value(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = NULL;
    long value = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW)
        value = (long)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}


int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s <database> <table rows> w1|w2 <mmap_size>\n", argv[0]);
        return 2;
    }
    const char *db_path = argv[1];
    long table_rows = atol(argv[2]);
    int workload = strcmp(argv[3], "w2") == 0 ? 2 : 1;
    find_cgroup();

    struct statfs fs;
    struct stat st;
    statfs(db_path, &fs);
    stat(db_path, &st);
    long page_kib = sysconf(_SC_PAGESIZE) / 1024;
    long total_pages = (read_field("/proc/meminfo", "MemTotal") + read_field("/proc/meminfo", "SwapTotal")) / page_kib;

    struct snapshot before, after;
    take_snapshot(&before);

    sqlite3 *db = NULL;
    char sql[96];
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        fprintf(stderr, "open: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    snprintf(sql, sizeof sql, "PRAGMA mmap_size=%s", argv[4]);
    printf("sqlite   %s, ext4 %s, file size %lld, page_size %ld, cache_size %ld, euid %u, oom_score_adj %ld\n",
           sqlite3_libversion(), fs.f_type == 0xEF53 ? "yes" : "no", (long long)st.st_size,
           pragma_value(db, "PRAGMA page_size"), pragma_value(db, "PRAGMA cache_size"), geteuid(),
           read_number("/proc/self/oom_score_adj"));

    struct rusage ru0, ru1;
    struct timespec t0, t1;
    long mmap_size = pragma_value(db, sql);
    long ios0, sectors0, ios1, sectors1;
    read_disk(&ios0, &sectors0);
    getrusage(RUSAGE_SELF, &ru0);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long result = workload == 1 ? run_w1(db) : run_w2(db, table_rows);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    getrusage(RUSAGE_SELF, &ru1);
    read_disk(&ios1, &sectors1);
    take_snapshot(&after);
    long ios = ios1 - ios0, read_kib = (sectors1 - sectors0) / 2;
    printf("run      W%d mmap_size %ld: %s %ld, minflt %ld majflt %ld, vda reads %ld (%ld KiB, %ld KiB each), %.3f s\n",
           workload, mmap_size, workload == 1 ? "rows" : "hits", result, ru1.ru_minflt - ru0.ru_minflt,
           ru1.ru_majflt - ru0.ru_majflt, ios, read_kib, ios > 0 ? read_kib / ios : 0,
           (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
    printf("rss      VmRSS %ld RssAnon %ld RssFile %ld RssShmem %ld (start %ld/%ld/%ld), db map Rss %ld Pss %ld KiB\n",
           after.vm_rss, after.rss_anon, after.rss_file, after.rss_shmem, before.vm_rss, before.rss_anon,
           before.rss_file, after.map_rss, after.map_pss);
    printf("cgroup   memory.current %ld anon %ld file %ld file_mapped %ld (start %ld/%ld/%ld/%ld) KiB\n",
           after.cg_current, after.cg_anon, after.cg_file, after.cg_file_mapped, before.cg_current, before.cg_anon,
           before.cg_file, before.cg_file_mapped);

    // Read statm, status and oom_score back to back from files opened beforehand, so that
    // little can change the RSS counters between the inputs and the kernel's own score.
    long adj = read_number("/proc/self/oom_score_adj");
    int statm_fd = open("/proc/self/statm", O_RDONLY);
    int status_fd = open("/proc/self/status", O_RDONLY);
    int score_fd = open("/proc/self/oom_score", O_RDONLY);
    char statm_buf[128] = {0}, status_buf[4096] = {0}, score_buf[32] = {0};
    if (pread(statm_fd, statm_buf, sizeof statm_buf - 1, 0) < 0 ||
        pread(status_fd, status_buf, sizeof status_buf - 1, 0) < 0 ||
        pread(score_fd, score_buf, sizeof score_buf - 1, 0) < 0) {
        perror("pread");
        return 1;
    }
    long size = 0, resident = 0;
    sscanf(statm_buf, "%ld %ld", &size, &resident);
    long swap_pages = atol(strstr(status_buf, "VmSwap:") + 7) / page_kib;
    long pte_pages = atol(strstr(status_buf, "VmPTE:") + 6) / page_kib;
    long actual = atol(score_buf);
    long badness = resident + swap_pages + pte_pages + adj * (total_pages / 1000);
    long predicted = (1000 + badness * 1000 / total_pages) * 2 / 3;
    // oom_badness() reads the per-CPU RSS counters without summing them: each of the three
    // counters may lag by up to (batch - 1) pages per CPU, batch = max(32, 2 * CPUs).
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    long lag = 3 * cpus * ((2 * cpus > 32 ? 2 * cpus : 32) - 1);
    long predicted_low = (1000 + (badness - lag) * 1000 / total_pages) * 2 / 3;
    printf("oom      rss %ld + swap %ld + pgtables %ld = %ld of %ld pages: predicted %ld-%ld (lag %ld), oom_score %ld\n",
           resident, swap_pages, pte_pages, badness, total_pages, predicted_low, predicted, lag, actual);
    sqlite3_close(db);
    return 0;
}
```

```c
// Prints the page-cache state of a file with cachestat() (Linux 6.5+); run as root for a root-owned file. Build and run (as in the Output block):
//   gcc -O2 -Wall -Wextra cache_pages.c -o cache_pages && sudo ./cache_pages settings/hashes.db3
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/mman.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <file>\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        perror("open");
        return 1;
    }
    struct cachestat_range range = {0, 0};
    struct cachestat cs;
    if (syscall(451, fd, &range, &cs, 0) != 0) {
        perror("cachestat");
        return 1;
    }
    printf("cache %s: %lld pages in file, cached %llu, dirty %llu, evicted %llu\n", argv[1],
           (long long)(st.st_size + 4095) / 4096, (unsigned long long)cs.nr_cache,
           (unsigned long long)cs.nr_dirty, (unsigned long long)cs.nr_evicted);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -Wextra make_hashes.c -o make_hashes -lsqlite3
gcc -O2 -Wall -Wextra cache_pages.c -o cache_pages
gcc -O2 -Wall -Wextra mmap_size_rss.c -o mmap_size_rss -lsqlite3
sudo rm -rf settings; sudo install -d -o root -g root -m 0755 settings
sudo ./make_hashes settings/hashes.db3 100000
# -> btree hash_list                   4660 pages    19087360 bytes, page numbers 2-8652
# -> btree idx_hash_list_updated_at    3993 pages    16355328 bytes, page numbers 3-8654
# -> btree sqlite_schema                  1 pages        4096 bytes, page numbers 1-1
# -> file  settings/hashes.db3 rows 100000 size 35446784 bytes
sync; echo 3 | sudo tee /proc/sys/vm/drop_caches > /dev/null
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-cold-0 ./mmap_size_rss settings/hashes.db3 100000 w1 0
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W1 mmap_size 0: rows 100000, minflt 522 majflt 0, vda reads 4709 (21032 KiB, 4 KiB each), 0.168 s
# -> rss      VmRSS 5720 RssAnon 2384 RssFile 3336 RssShmem 0 (start 2148/144/2004), db map Rss 0 Pss 0 KiB
# -> cgroup   memory.current 25176 anon 2384 file 22448 file_mapped 1232 (start 864/148/460/156) KiB
# -> oom      rss 1430 + swap 0 + pgtables 14 = 1444 of 503709 pages: predicted 668-668 (lag 186), oom_score 668
sudo ./cache_pages settings/hashes.db3
# -> cache settings/hashes.db3: 8654 pages in file, cached 5250, dirty 0, evicted 0
sync; echo 3 | sudo tee /proc/sys/vm/drop_caches > /dev/null
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-cold-256m ./mmap_size_rss settings/hashes.db3 100000 w1 268435456
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W1 mmap_size 268435456: rows 100000, minflt 441 majflt 353, vda reads 394 (34620 KiB, 87 KiB each), 0.049 s
# -> rss      VmRSS 37632 RssAnon 404 RssFile 37228 RssShmem 0 (start 2152/144/2008), db map Rss 34008 Pss 34008 KiB
# -> cgroup   memory.current 36948 anon 404 file 36044 file_mapped 35172 (start 864/152/468/208) KiB
# -> oom      rss 9408 + swap 0 + pgtables 30 = 9438 of 503709 pages: predicted 678-678 (lag 186), oom_score 678
sudo ./cache_pages settings/hashes.db3
# -> cache settings/hashes.db3: 8654 pages in file, cached 8647, dirty 0, evicted 0
cat settings/hashes.db3 > /dev/null; sudo ./cache_pages settings/hashes.db3
# -> cache settings/hashes.db3: 8654 pages in file, cached 8654, dirty 0, evicted 0
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-warm-0 ./mmap_size_rss settings/hashes.db3 100000 w1 0
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W1 mmap_size 0: rows 100000, minflt 521 majflt 0, vda reads 0 (0 KiB, 0 KiB each), 0.024 s
# -> rss      VmRSS 5652 RssAnon 2384 RssFile 3268 RssShmem 0 (start 2200/140/2060), db map Rss 0 Pss 0 KiB
# -> cgroup   memory.current 2508 anon 2384 file 0 file_mapped 0 (start 332/148/0/0) KiB
# -> oom      rss 1413 + swap 0 + pgtables 15 = 1428 of 503709 pages: predicted 668-668 (lag 186), oom_score 668
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-warm-256m ./mmap_size_rss settings/hashes.db3 100000 w1 268435456
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W1 mmap_size 268435456: rows 100000, minflt 566 majflt 0, vda reads 0 (0 KiB, 0 KiB each), 0.022 s
# -> rss      VmRSS 38328 RssAnon 404 RssFile 37924 RssShmem 0 (start 2164/144/2020), db map Rss 34616 Pss 34616 KiB
# -> cgroup   memory.current 808 anon 404 file 0 file_mapped 0 (start 336/152/0/0) KiB
# -> oom      rss 9582 + swap 0 + pgtables 30 = 9612 of 503709 pages: predicted 678-679 (lag 186), oom_score 679
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w2-warm-0 ./mmap_size_rss settings/hashes.db3 100000 w2 0
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W2 mmap_size 0: hits 10000, minflt 498 majflt 0, vda reads 14 (192 KiB, 13 KiB each), 0.458 s
# -> rss      VmRSS 5608 RssAnon 2300 RssFile 3308 RssShmem 0 (start 2164/144/2020), db map Rss 0 Pss 0 KiB
# -> cgroup   memory.current 2632 anon 2300 file 0 file_mapped 0 (start 336/152/0/0) KiB
# -> oom      rss 1402 + swap 0 + pgtables 13 = 1415 of 503709 pages: predicted 668-668 (lag 186), oom_score 668
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w2-warm-256m ./mmap_size_rss settings/hashes.db3 100000 w2 268435456
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W2 mmap_size 268435456: hits 10000, minflt 544 majflt 0, vda reads 2 (8 KiB, 4 KiB each), 0.348 s
# -> rss      VmRSS 38304 RssAnon 312 RssFile 37992 RssShmem 0 (start 2200/144/2056), db map Rss 34616 Pss 34616 KiB
# -> cgroup   memory.current 712 anon 312 file 0 file_mapped 0 (start 336/148/0/0) KiB
# -> oom      rss 9576 + swap 0 + pgtables 29 = 9605 of 503709 pages: predicted 678-679 (lag 186), oom_score 678
```

</details>

Bảng dưới gom các cột chính. Kích thước file là 35446784 byte:

```bash
echo "$((35446784 / 1024)) KiB"
# -> 34616 KiB
```

<div align="center">

| Workload | `mmap_size` | Cache lúc đầu | Đọc từ `vda` | `Rss` mapping database (KiB) | cgroup `file` (KiB) | `oom_score` |
|:---|---:|:---|:---|---:|---:|---:|
| W1 | 0 | Trống | 4709 lần, 21032 KiB | 0 | 22448 | 668 |
| W1 | 268435456 | Trống | 394 lần, 34620 KiB | 34008 | 36044 | 678 |
| W1 | 0 | Đủ | 0 | 0 | 0 | 668 |
| W1 | 268435456 | Đủ | 0 | 34616 | 0 | 679 |
| W2 | 0 | Đủ | 14 lần, 192 KiB | 0 | 0 | 668 |
| W2 | 268435456 | Đủ | 2 lần, 8 KiB | 34616 | 0 | 678 |

</div>

Các con số theo từng cơ chế:

- **`mmap_size=0` giữ page của database ngoài RSS.** SQLite chép page vào cache riêng, giới hạn 2000 KiB bởi `cache_size -2000` ([page_cache.md mục 3](../../database/sqlite/page_cache/page_cache.md#3-kích-thước-cache)), nên `RssAnon` chỉ 2384 KiB và không có mapping database. Page của file vẫn vào page cache của kernel: sau W1 với cache trống, `cachestat()` đếm 5250 trong 8654 page. Chúng được tính vào cgroup của reader dưới dạng `file` (22448 KiB), nhưng không vào RSS.
- **`mmap_size` lớn đưa cả file vào RSS.** Với cache đủ, `Rss` của mapping là 34616 KiB, bằng cả file. W1 chỉ đọc bảng `hash_list`, 4660 page, nhưng fault-around (mục 3.3) map luôn các page đã có trong cache quanh page bị fault, kể cả page của index. Với cache trống, 353 major fault read-around (mục 3.4) tổng 34620 KiB. Page của bảng (page 2-8652) và của index `idx_hash_list_updated_at` (page 3-8654) nằm xen nhau trong file, nên read-around kéo theo page của index dù W1 chỉ fault vào page của bảng. Chương trình ở sau phần `oom_score` đo điều này.
- **cgroup tính page cho process đọc nó vào cache.** Hàng W1 với cache đủ có `RssFile` 37924 KiB, nhưng cgroup `file` là 0. Page đã được tính cho cgroup của lệnh `cat` chạy trước đó. Khi page vào page cache, `__filemap_add_folio()` gọi `mem_cgroup_charge()` cho cgroup của task hiện tại ([filemap.c dòng 854-858](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L854-L858)). Map page về sau không chuyển phần tính đó sang cgroup khác. Giới hạn `memory.max` tính cả page cache ([cgroup.md mục 6.2](../../os/linux/cgroup/cgroup.md#62-giới-hạn-memorymax)).
- **`oom_score` tính page file đã map.** Khi hết RAM, OOM killer dừng process có điểm cao nhất ([paging.md mục 7](../paging/paging.md#7-reclaim-và-oom-killer)). `oom_badness()` lấy `get_mm_rss()`, tức số page anonymous, file và shmem đang có PTE, cộng số swap entry và số page của page table ([oom_kill.c dòng 201-239](https://github.com/torvalds/linux/blob/v6.8/mm/oom_kill.c#L201-L239)). Giá trị đó gọi là badness. `/proc/<pid>/oom_score` quy đổi badness theo công thức dưới, với $T$ là số page RAM cộng số page swap, mỗi phép chia làm tròn xuống ([base.c dòng 551-570](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L551-L570)).

$$\text{oom\_score} = \left\lfloor \frac{2 \left(1000 + \left\lfloor 1000 \cdot \text{badness} / T \right\rfloor\right)}{3} \right\rfloor$$

Mapping đưa điểm từ 668 lên 678 hay 679 trên VM 2048 MiB. Đọc vào page cache thì không đổi điểm, dù 22448 KiB đã được tính cho cgroup ở hàng đầu. Trên Drive, `oom_score_adj` của từng service còn được cộng vào điểm này để xếp thứ tự bị dừng ([cgroup.md mục 14.2](../../os/linux/cgroup/cgroup.md#142-thứ-tự-chết-khi-oom)).

Dòng `oom` của chương trình tính lại điểm theo công thức đó, từ `/proc/self/statm`, `VmSwap` và `VmPTE`. Chương trình in một khoảng thay vì một số, vì bộ đếm RSS mà `oom_badness()` đọc bỏ qua phần còn nằm ở từng CPU, mỗi phần nhỏ hơn `percpu_counter_batch`, là 32 trên VM 2 CPU ([mm.h dòng 2570-2573](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L2570-L2573), [percpu_counter.c dòng 221-228](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c#L221-L228)). Kernel Ubuntu 6.8.0-147 lại cộng đủ các phần đó khi in `statm` ([task_mmu.c dòng 94-99](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/proc/task_mmu.c?h=Ubuntu-6.8.0-147.147#n94)). Khoảng đó rộng 186 page (3 bộ đếm × 2 CPU × 31 page), và điểm của kernel nằm trong khoảng ở cả sáu hàng.

Chương trình dưới đây kiểm chỗ xen nhau của bảng và index. `ra_trace.sh` chạy lại hàng W1 với cache trống và `mmap_size` 268435456, và ghi bằng tracepoint mọi page fault của process, mọi lời gọi `pread64` và mọi page của database được thêm vào page cache. `btree_pages.sh` chạy một đoạn Python lấy b-tree của từng page từ bảng ảo `dbstat`, rồi đếm. File page i chứa page SQLite i+1, và trong dòng `pages`, `T` là page của bảng, `I` là page của index.

<details>
<summary>Code</summary>

```bash
# Traces W1 cold with mmap_size=268435456: the mmap() of the database, user page faults, pread64 calls and every
# page of hashes.db3 added to the page cache. Run as root from /srv/mmap: sudo bash ra_trace.sh > ra_trace.txt
set -e
t=/sys/kernel/tracing
events="exceptions/page_fault_user syscalls/sys_enter_mmap syscalls/sys_exit_mmap syscalls/sys_enter_pread64
  syscalls/sys_exit_pread64 filemap/mm_filemap_add_to_page_cache"
echo 0 > $t/tracing_on
echo > $t/trace
echo 4096 > $t/buffer_size_kb
for e in $events; do echo 'comm == "mmap_size_rss"' > $t/events/$e/filter; echo 1 > $t/events/$e/enable; done
sync; echo 3 > /proc/sys/vm/drop_caches
echo 1 > $t/tracing_on
systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w1-cold-256m-trace \
  ./mmap_size_rss settings/hashes.db3 100000 w1 268435456 >&2
echo 0 > $t/tracing_on
for e in $events; do echo 0 > $t/events/$e/enable; echo 0 > $t/events/$e/filter; done
cat $t/trace
echo > $t/trace

```

```bash
# Shows which b-tree owns each page of a SQLite file (dbstat) and how table and index pages mix in 32-page windows;
# with a trace from ra_trace.sh, also in the windows that the faults of W1 actually read. Run (as in the Output block):
#   bash btree_pages.sh settings/hashes.db3 ra_trace.txt
python3 - "$@" <<'EOF'
import os
import re
import sqlite3
import statistics
import sys

db = sqlite3.connect(f"file:{sys.argv[1]}?mode=ro", uri=True)
options = [row[0] for row in db.execute("PRAGMA compile_options")]
page_size = db.execute("PRAGMA page_size").fetchone()[0]
page_count = db.execute("PRAGMA page_count").fetchone()[0]
print(f"sqlite {sqlite3.sqlite_version}, ENABLE_DBSTAT_VTAB {'yes' if 'ENABLE_DBSTAT_VTAB' in options else 'no'}, "
      f"page_size {page_size}, page_count {page_count}")

# owner[n] is the b-tree of SQLite page n (1-based); file page i (offset i * page_size) holds SQLite page i + 1.
short = {"hash_list": "T", "idx_hash_list_updated_at": "I", "sqlite_schema": "S"}
owner = ["-"] * (page_count + 1)
kinds = {}
for name, pageno, pagetype in db.execute("SELECT name, pageno, pagetype FROM dbstat"):
    owner[pageno] = short.get(name, "?")
    kinds.setdefault(name, {}).setdefault(pagetype, 0)
    kinds[name][pagetype] += 1
for name, count in sorted(kinds.items()):
    pages = [n for n in range(1, page_count + 1) if owner[n] == short[name]]
    types = ", ".join(f"{t} {c}" for t, c in sorted(count.items()))
    print(f"btree  {short[name]} {name:<25} {len(pages):5} pages ({types}), page numbers {pages[0]}-{pages[-1]}")
print(f"pages  not in any b-tree: {owner[1:].count('-')}")
print(f"pages  1-64:   {''.join(owner[1:65])}")
print(f"pages  65-128: {''.join(owner[65:129])}")


def mix_of(file_pages):
    """'both', 'table only', 'index only' or 'neither' for a set of file page indexes."""
    found = {owner[i + 1] for i in file_pages if 0 <= i < page_count}
    if "T" in found and "I" in found:
        return "both"
    return "table only" if "T" in found else "index only" if "I" in found else "neither"


def count_mix(windows):
    counts = {"both": 0, "table only": 0, "index only": 0, "neither": 0}
    for window in windows:
        counts[mix_of(window)] += 1
    return ", ".join(f"{k} {v}" for k, v in counts.items())


aligned = [range(w * 32, min(w * 32 + 32, page_count)) for w in range((page_count + 31) // 32)]
print(f"(a)    aligned 32-page windows {len(aligned)}: {count_mix(aligned)}")

runs = {"T": [], "I": []}
start = 1
for n in range(2, page_count + 2):
    if n == page_count + 1 or owner[n] != owner[start]:
        if owner[start] in runs:
            runs[owner[start]].append(n - start)
        start = n
for key, lengths in runs.items():
    histogram = ", ".join(f"{k} pages x{lengths.count(k)}" for k in sorted(set(lengths))[:8])
    print(f"(c)    runs of {key}: {len(lengths)}, length median {statistics.median(lengths)}, max {max(lengths)}; "
          f"{histogram}")

if len(sys.argv) < 3:
    sys.exit(0)

# Trace lines: "<comm>-<pid> [cpu] flags <time>: <event>: <fields>", syscalls "<name>(<args>)" and "<name> -> <ret>".
line_re = re.compile(r"^\s*\S+-\d+\s+\[\d+\]\s+\S+\s+[\d.]+:\s+(\w+):?\s*(.*)$")
inode = os.stat(sys.argv[1]).st_ino
base = None
want_base = False
map_len = page_count * page_size
in_pread = False
faults = []    # [file page of the fault, pages added while handling it]
added = {"pread": [], "fault": []}
for line in open(sys.argv[2]):
    match = line_re.match(line)
    if not match:
        continue
    event, fields = match.groups()
    if event == "sys_mmap" and fields.startswith("(") and f"len: {map_len:x}," in fields:
        want_base = True
    elif event == "sys_mmap" and fields.startswith("->") and want_base:
        base = int(fields.split()[1], 16)
        want_base = False
    elif event == "sys_pread64":
        in_pread = fields.startswith("(")
    elif event == "page_fault_user" and base is not None:
        address = int(re.search(r"address=(0x[0-9a-f]+)", fields).group(1), 16)
        if base <= address < base + map_len:
            faults.append([(address - base) // page_size, []])
    elif event == "mm_filemap_add_to_page_cache" and f" ino {inode:x} " in fields:
        index = int(re.search(r"ofs=(\d+)", fields).group(1)) // page_size
        order = int(re.search(r"order=(\d+)", fields).group(1))
        pages = range(index, index + (1 << order))
        if in_pread or not faults:
            added["pread"].extend(pages)
        else:
            faults[-1][1].extend(pages)
            added["fault"].extend(pages)

major = [(pgoff, pages) for pgoff, pages in faults if pgoff in pages]
async_ra = [(pgoff, pages) for pgoff, pages in faults if pages and pgoff not in pages]
print(f"trace  mapping {map_len} bytes; faults in it {len(faults)}: page not cached (major) {len(major)}, "
      f"cached with readahead {len(async_ra)}, no read {len(faults) - len(major) - len(async_ra)}")
print(f"trace  pages added {len(added['pread']) + len(added['fault'])}: by pread {len(added['pread'])}, "
      f"by major faults {sum(len(p) for _, p in major)}, by async readahead {sum(len(p) for _, p in async_ra)}")
around = [range(max(0, pgoff - 16), max(0, pgoff - 16) + 32) for pgoff, _ in major]
print(f"(b)    read-around window [pgoff-16, pgoff+16) of the {len(major)} major faults: {count_mix(around)}")
outside = sum(1 for (pgoff, pages), window in zip(major, around) for i in pages if i not in window)
print(f"(b)    pages added by the major faults outside their window: {outside}")
print(f"(b)    pages added by each major fault: {count_mix(p for _, p in major)}; "
      f"pages per fault median {statistics.median(len(p) for _, p in major)}, "
      f"min {min(len(p) for _, p in major)}, max {max(len(p) for _, p in major)}")
if async_ra:
    print(f"(b)    pages added by each async readahead: {count_mix(p for _, p in async_ra)}; "
          f"pages per readahead median {statistics.median(len(p) for _, p in async_ra)}")
faulted = [pgoff for pgoff, _ in faults]
print(f"(b)    faulting pages by owner: table {sum(owner[i + 1] == 'T' for i in faulted)}, "
      f"index {sum(owner[i + 1] == 'I' for i in faulted)}, schema {sum(owner[i + 1] == 'S' for i in faulted)}")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
sudo bash ra_trace.sh > ra_trace.txt
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W1 mmap_size 268435456: rows 100000, minflt 441 majflt 353, vda reads 394 (34620 KiB, 87 KiB each), 0.062 s
# -> rss      VmRSS 37732 RssAnon 404 RssFile 37328 RssShmem 0 (start 2168/144/2024), db map Rss 34008 Pss 34008 KiB
# -> cgroup   memory.current 36860 anon 404 file 36156 file_mapped 35256 (start 992/152/580/208) KiB
# -> oom      rss 9433 + swap 0 + pgtables 30 = 9463 of 503710 pages: predicted 678-678 (lag 186), oom_score 678
bash btree_pages.sh settings/hashes.db3 ra_trace.txt
# -> sqlite 3.45.1, ENABLE_DBSTAT_VTAB yes, page_size 4096, page_count 8654
# -> btree  T hash_list                  4660 pages (internal 219, leaf 4441), page numbers 2-8652
# -> btree  I idx_hash_list_updated_at   3993 pages (internal 149, leaf 3844), page numbers 3-8654
# -> btree  S sqlite_schema                 1 pages (leaf 1), page numbers 1-1
# -> pages  not in any b-tree: 0
# -> pages  1-64:   STITTTIITTITTITTIITTITTIIITTTITITIITITITITTIITTTTTTIITIITITTITTI
# -> pages  65-128: ITITITITTTIIITTIITTTTITIITITIITTTITTITTITITIIITTITTITTIIIITTIITT
# -> (a)    aligned 32-page windows 271: both 271, table only 0, index only 0, neither 0
# -> (c)    runs of T: 2681, length median 1, max 6; 1 pages x1371, 2 pages x831, 3 pages x329, 4 pages x115, 5 pages x30, 6 pages x5
# -> (c)    runs of I: 2681, length median 1, max 7; 1 pages x1792, 2 pages x601, 3 pages x188, 4 pages x72, 5 pages x22, 6 pages x5, 7 pages x1
# -> trace  mapping 35446784 bytes; faults in it 768: page not cached (major) 353, cached with readahead 40, no read 375
# -> trace  pages added 8647: by pread 4, by major faults 8266, by async readahead 377
# -> (b)    read-around window [pgoff-16, pgoff+16) of the 353 major faults: both 353, table only 0, index only 0, neither 0
# -> (b)    pages added by the major faults outside their window: 0
# -> (b)    pages added by each major fault: both 349, table only 4, index only 0, neither 0; pages per fault median 26, min 1, max 32
# -> (b)    pages added by each async readahead: both 29, table only 4, index only 7, neither 0; pages per readahead median 6.0
# -> (b)    faulting pages by owner: table 768, index 0, schema 0
```

</details>

- **Hai b-tree xen nhau từng page.** Một dải page liền nhau của cùng b-tree dài 1 page ở trung vị, dài nhất 6 page với bảng và 7 page với index. Cả 271 cửa sổ 32 page căn biên của file đều có page của cả hai.
- **Read-around kéo theo page của index.** 768 fault của W1 đều rơi vào page của bảng. Cửa sổ read-around 32 page quanh cả 353 major fault đều chứa page của cả hai b-tree. Mỗi major fault thêm trung vị 26 page vào cache, vì read-around bỏ qua page đã có. 349 trong 353 lần, phần thêm vào có page của index.

**Cách làm.** Sản phẩm dùng cách thứ hai. `Load()` mở database với `mmap_size` mặc định là 0, đọc mọi dòng sha256 và sha1 bằng một câu `SELECT`, dựng snapshot trong một `std::unordered_map` ([SkipByHashLookup.h dòng 124](code/mdd/xplat/client/infection/SkipByHashLookup.h#L124)), rồi đóng database khi ra khỏi khối `try` ([SkipByHashLookup.cpp dòng 95-143](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L95-L143)). Snapshot được công bố cho các thread quét qua một con trỏ atomic ([dòng 43-71](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L43-L71)). Mỗi lần tra chỉ đọc snapshot, không chạm SQLite ([dòng 193-208](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L193-L208)). Comment ở đầu file ước lượng snapshot đầy 100000 dòng tốn vài chục MB ([dòng 18-23](code/mdd/xplat/client/infection/SkipByHashLookup.cpp#L18-L23)).

Chương trình dưới đây đo snapshot đó. Nó mở cùng database 100000 dòng, chạy cùng câu `SELECT` với cùng các phép lọc, và dựng `std::unordered_map<std::string, match>` với `struct match { std::string action; std::string reason; }`, cùng kiểu với sản phẩm ([SkipByHashLookup.h dòng 69-72](code/mdd/xplat/client/infection/SkipByHashLookup.h#L69-L72), [dòng 124](code/mdd/xplat/client/infection/SkipByHashLookup.h#L124)). Sau khi đóng database, nó tra 100000 hash của W2 theo cùng thứ tự. Output chạy lại hai hàng W2 với cache đủ ngay trước đó, để ba hàng so được với nhau. Dòng `heap` là số byte malloc đang dùng (`mallinfo2()`), dòng `memory` in RAM và swap của VM.

<details>
<summary>Code</summary>

```cpp
// Loads the Skip by Hash list into an in-RAM std::unordered_map as the product does, closes the database, runs W2's lookups on the map and prints RSS, heap, cgroup and oom_score. Build and run (as in the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra snapshot_rss.cpp -o snapshot_rss -lsqlite3 && sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-snapshot-warm ./snapshot_rss settings/hashes.db3 100000
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <malloc.h>
#include <sqlite3.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>

// Same key and value types as the product's snapshot: hex digest -> {action, reason}.
struct match {
    std::string action;
    std::string reason;
};
using hash_map = std::unordered_map<std::string, match>;
static const size_t max_entries = 100000;

static uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static void make_hash(uint64_t row, int hex_len, char *out)
{
    for (int j = 0; j < hex_len; j += 16)
        snprintf(out + j, 17, "%016" PRIx64, mix(row * 4 + j / 16));
    out[hex_len] = 0;
}

static long read_field(const char *path, const char *key)
{
    FILE *f = fopen(path, "r");
    char line[256];
    long value = -1;
    size_t len = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, len) == 0 && (line[len] == ':' || line[len] == ' ')) {
            value = atol(line + len + 1);
            break;
        }
    if (f)
        fclose(f);
    return value;
}

static long read_number(const char *path)
{
    FILE *f = fopen(path, "r");
    long value = -1;
    if (f) {
        if (fscanf(f, "%ld", &value) != 1)
            value = -1;
        fclose(f);
    }
    return value;
}

struct snapshot {
    long vm_rss, rss_anon, rss_file, rss_shmem, map_rss, map_pss;
    long cg_current, cg_anon, cg_file, cg_file_mapped;
};

static char cgroup_dir[512];

// Fields 1 and 3 of /sys/block/vda/stat: completed read I/Os and 512-byte sectors read.
static void read_disk(long *ios, long *sectors)
{
    FILE *f = fopen("/sys/block/vda/stat", "r");
    long merges;
    if (!f || fscanf(f, "%ld %ld %ld", ios, &merges, sectors) != 3)
        *ios = *sectors = -1;
    if (f)
        fclose(f);
}

static void find_cgroup(void)
{
    FILE *f = fopen("/proc/self/cgroup", "r");
    char line[400];
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        snprintf(cgroup_dir, sizeof cgroup_dir, "/sys/fs/cgroup%s", strstr(line, "::") + 2);
    }
    fclose(f);
}

static void take_snapshot(struct snapshot *s)
{
    s->vm_rss = read_field("/proc/self/status", "VmRSS");
    s->rss_anon = read_field("/proc/self/status", "RssAnon");
    s->rss_file = read_field("/proc/self/status", "RssFile");
    s->rss_shmem = read_field("/proc/self/status", "RssShmem");
    s->map_rss = s->map_pss = 0;
    FILE *f = fopen("/proc/self/smaps", "r");
    char line[512];
    int in_db = 0;
    while (fgets(line, sizeof line, f)) {
        if (isxdigit((unsigned char)line[0]) && !isupper((unsigned char)line[0])) {
            in_db = strstr(line, "hashes.db3") != NULL;
            continue;
        }
        if (in_db && strncmp(line, "Rss:", 4) == 0)
            s->map_rss += atol(line + 4);
        if (in_db && strncmp(line, "Pss:", 4) == 0)
            s->map_pss += atol(line + 4);
    }
    fclose(f);
    char path[600];
    snprintf(path, sizeof path, "%s/memory.current", cgroup_dir);
    s->cg_current = read_number(path) / 1024;
    snprintf(path, sizeof path, "%s/memory.stat", cgroup_dir);
    s->cg_anon = read_field(path, "anon") / 1024;
    s->cg_file = read_field(path, "file") / 1024;
    s->cg_file_mapped = read_field(path, "file_mapped") / 1024;
}

static long pragma_value(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = NULL;
    long value = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW)
        value = (long)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

static double seconds_since(const struct timespec &t0)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
}

// Bytes handed out by malloc: small chunks from the heap plus large chunks served by mmap().
static size_t heap_in_use(void)
{
    struct mallinfo2 info = mallinfo2();
    return info.uordblks + info.hblkhd;
}

static std::string column_string(sqlite3_stmt *stmt, int column)
{
    const char *text = (const char *)sqlite3_column_text(stmt, column);
    return std::string(text ? text : "", sqlite3_column_bytes(stmt, column));
}

// The product's load loop: same SQL, same length and action filters, same cap, emplace with moves.
static long load_rows(sqlite3 *db, hash_map &snapshot, long *skipped, int *truncated)
{
    sqlite3_stmt *stmt = NULL;
    long rows = 0;
    sqlite3_prepare_v2(db, "SELECT hash, action, reason FROM hash_list WHERE hash_type IN ('sha256', 'sha1')", -1,
                       &stmt, NULL);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        rows++;
        if (snapshot.size() >= max_entries) {
            *truncated = 1;
            break;
        }
        std::string hash = column_string(stmt, 0);
        if (hash.size() != 64 && hash.size() != 40) {
            ++*skipped;
            continue;
        }
        match entry;
        entry.action = column_string(stmt, 1);
        entry.reason = column_string(stmt, 2);
        if (entry.action != "safe" && entry.action != "unsafe") {
            ++*skipped;
            continue;
        }
        snapshot.emplace(std::move(hash), std::move(entry));
    }
    sqlite3_finalize(stmt);
    return rows;
}

// The product's lookup: length check, then one find() in the map.
static const match *find_match(const hash_map &snapshot, const std::string &hex)
{
    if (hex.size() != 64 && hex.size() != 40)
        return nullptr;
    auto found = snapshot.find(hex);
    return found == snapshot.end() ? nullptr : &found->second;
}

// W2's key sequence from mmap_size_rss.c: 100000 sha256 keys, every 10th one a row of the table.
static void w2_key(long k, long table_rows, char *hash)
{
    if (k % 10 == 0) {
        long row = (k / 10 * 7) % table_rows;
        if (row % 10 == 9)
            row -= 1;
        make_hash(row, 64, hash);
    } else {
        make_hash(1000000000 + k, 64, hash);
    }
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <database> <table rows>\n", argv[0]);
        return 2;
    }
    const char *db_path = argv[1];
    long table_rows = atol(argv[2]);
    find_cgroup();

    struct statfs fs;
    struct stat st;
    statfs(db_path, &fs);
    stat(db_path, &st);
    long page_kib = sysconf(_SC_PAGESIZE) / 1024;
    long total_pages = (read_field("/proc/meminfo", "MemTotal") + read_field("/proc/meminfo", "SwapTotal")) / page_kib;

    struct snapshot before, after;
    take_snapshot(&before);
    size_t heap_start = heap_in_use();

    // Load: open read-only with the default mmap_size and build the map (timed), then close the database.
    struct rusage ru0, ru1, ru2;
    struct timespec t0;
    long ios0, sectors0, ios1, sectors1, ios2, sectors2;
    read_disk(&ios0, &sectors0);
    getrusage(RUSAGE_SELF, &ru0);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        fprintf(stderr, "open: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    sqlite3_busy_timeout(db, 5000);
    if (pragma_value(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='hash_list'") != 1) {
        fprintf(stderr, "no hash_list table\n");
        return 1;
    }
    hash_map snapshot;
    long skipped = 0;
    int truncated = 0;
    long rows = load_rows(db, snapshot, &skipped, &truncated);
    double load_time = seconds_since(t0);
    getrusage(RUSAGE_SELF, &ru1);
    read_disk(&ios1, &sectors1);
    printf("sqlite   %s, ext4 %s, file size %lld, page_size %ld, cache_size %ld, euid %u, oom_score_adj %ld\n",
           sqlite3_libversion(), fs.f_type == 0xEF53 ? "yes" : "no", (long long)st.st_size,
           pragma_value(db, "PRAGMA page_size"), pragma_value(db, "PRAGMA cache_size"), geteuid(),
           read_number("/proc/self/oom_score_adj"));
    long mmap_size = pragma_value(db, "PRAGMA mmap_size");
    size_t heap_open = heap_in_use();
    sqlite3_close(db);
    size_t heap_loaded = heap_in_use();
    long ios = ios1 - ios0, read_kib = (sectors1 - sectors0) / 2;
    printf("load     snapshot mmap_size %ld: rows %ld, entries %zu, skipped %ld, truncated %s, minflt %ld majflt %ld, "
           "vda reads %ld (%ld KiB), %.3f s\n",
           mmap_size, rows, snapshot.size(), skipped, truncated ? "yes" : "no", ru1.ru_minflt - ru0.ru_minflt,
           ru1.ru_majflt - ru0.ru_majflt, ios, read_kib, load_time);

    // Lookups: W2's 100000 keys in W2's order, against the map only.
    char hash[80];
    long hits = 0, reason_bytes = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (long k = 0; k < 100000; k++) {
        w2_key(k, table_rows, hash);
        const match *found = find_match(snapshot, std::string(hash, 64));
        if (found) {
            reason_bytes += found->reason.size();
            hits++;
        }
    }
    double lookup_time = seconds_since(t0);
    getrusage(RUSAGE_SELF, &ru2);
    read_disk(&ios2, &sectors2);
    ios = ios2 - ios1;
    read_kib = (sectors2 - sectors1) / 2;
    printf("run      snapshot lookups: hits %ld, minflt %ld majflt %ld, vda reads %ld (%ld KiB), %.3f s\n", hits,
           ru2.ru_minflt - ru1.ru_minflt, ru2.ru_majflt - ru1.ru_majflt, ios, read_kib, lookup_time);

    // The key generation alone, to separate it from find(): both programs pay it in their W2 loop.
    long sink = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (long k = 0; k < 100000; k++) {
        w2_key(k, table_rows, hash);
        sink += hash[k % 64];
    }
    double key_time = seconds_since(t0);
    printf("keys     make_hash alone for the same 100000 keys (sink %ld): %.3f s\n", sink % 10, key_time);

    take_snapshot(&after);
    size_t payload = 0;
    for (const auto &entry : snapshot)
        payload += entry.first.size() + entry.second.action.size() + entry.second.reason.size();
    printf("heap     malloc in use %zu KiB (start %zu, db open %zu), snapshot %zu KiB = %zu bytes per entry; "
           "string bytes %zu KiB, buckets %zu (load factor %.2f, reason bytes hit %ld)\n",
           heap_loaded / 1024, heap_start / 1024, heap_open / 1024, (heap_loaded - heap_start) / 1024,
           (heap_loaded - heap_start) / snapshot.size(), payload / 1024, snapshot.bucket_count(),
           snapshot.load_factor(), reason_bytes);
    printf("rss      VmRSS %ld RssAnon %ld RssFile %ld RssShmem %ld (start %ld/%ld/%ld), db map Rss %ld Pss %ld KiB\n",
           after.vm_rss, after.rss_anon, after.rss_file, after.rss_shmem, before.vm_rss, before.rss_anon,
           before.rss_file, after.map_rss, after.map_pss);
    printf("cgroup   memory.current %ld anon %ld file %ld file_mapped %ld (start %ld/%ld/%ld/%ld) KiB\n",
           after.cg_current, after.cg_anon, after.cg_file, after.cg_file_mapped, before.cg_current, before.cg_anon,
           before.cg_file, before.cg_file_mapped);
    printf("memory   MemTotal %ld kB, SwapTotal %ld kB, SwapFree %ld kB, vm.swappiness %ld\n",
           read_field("/proc/meminfo", "MemTotal"), read_field("/proc/meminfo", "SwapTotal"),
           read_field("/proc/meminfo", "SwapFree"), read_number("/proc/sys/vm/swappiness"));

    // Read statm, status and oom_score back to back from files opened beforehand, so that
    // little can change the RSS counters between the inputs and the kernel's own score.
    long adj = read_number("/proc/self/oom_score_adj");
    int statm_fd = open("/proc/self/statm", O_RDONLY);
    int status_fd = open("/proc/self/status", O_RDONLY);
    int score_fd = open("/proc/self/oom_score", O_RDONLY);
    char statm_buf[128] = {0}, status_buf[4096] = {0}, score_buf[32] = {0};
    if (pread(statm_fd, statm_buf, sizeof statm_buf - 1, 0) < 0 ||
        pread(status_fd, status_buf, sizeof status_buf - 1, 0) < 0 ||
        pread(score_fd, score_buf, sizeof score_buf - 1, 0) < 0) {
        perror("pread");
        return 1;
    }
    long size = 0, resident = 0;
    sscanf(statm_buf, "%ld %ld", &size, &resident);
    long swap_pages = atol(strstr(status_buf, "VmSwap:") + 7) / page_kib;
    long pte_pages = atol(strstr(status_buf, "VmPTE:") + 6) / page_kib;
    long actual = atol(score_buf);
    long badness = resident + swap_pages + pte_pages + adj * (total_pages / 1000);
    long predicted = (1000 + badness * 1000 / total_pages) * 2 / 3;
    // oom_badness() reads the per-CPU RSS counters without summing them: each of the three
    // counters may lag by up to (batch - 1) pages per CPU, batch = max(32, 2 * CPUs).
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    long lag = 3 * cpus * ((2 * cpus > 32 ? 2 * cpus : 32) - 1);
    long predicted_low = (1000 + (badness - lag) * 1000 / total_pages) * 2 / 3;
    printf("oom      rss %ld + swap %ld + pgtables %ld = %ld of %ld pages: predicted %ld-%ld (lag %ld), oom_score %ld\n",
           resident, swap_pages, pte_pages, badness, total_pages, predicted_low, predicted, lag, actual);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra snapshot_rss.cpp -o snapshot_rss -lsqlite3
gcc -O2 -Wall -Wextra make_hashes.c -o make_hashes -lsqlite3
gcc -O2 -Wall -Wextra cache_pages.c -o cache_pages
gcc -O2 -Wall -Wextra mmap_size_rss.c -o mmap_size_rss -lsqlite3
sudo rm -rf settings; sudo install -d -o root -g root -m 0755 settings
sudo ./make_hashes settings/hashes.db3 100000
# -> btree hash_list                   4660 pages    19087360 bytes, page numbers 2-8652
# -> btree idx_hash_list_updated_at    3993 pages    16355328 bytes, page numbers 3-8654
# -> btree sqlite_schema                  1 pages        4096 bytes, page numbers 1-1
# -> file  settings/hashes.db3 rows 100000 size 35446784 bytes
cat settings/hashes.db3 > /dev/null; sudo ./cache_pages settings/hashes.db3
# -> cache settings/hashes.db3: 8654 pages in file, cached 8654, dirty 0, evicted 0
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w2-warm-0 ./mmap_size_rss settings/hashes.db3 100000 w2 0
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W2 mmap_size 0: hits 10000, minflt 498 majflt 0, vda reads 0 (0 KiB, 0 KiB each), 0.413 s
# -> rss      VmRSS 5636 RssAnon 2296 RssFile 3340 RssShmem 0 (start 2164/140/2024), db map Rss 0 Pss 0 KiB
# -> cgroup   memory.current 2444 anon 2296 file 0 file_mapped 0 (start 336/148/0/0) KiB
# -> oom      rss 1409 + swap 0 + pgtables 13 = 1422 of 503710 pages: predicted 668-668 (lag 186), oom_score 668
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-w2-warm-256m ./mmap_size_rss settings/hashes.db3 100000 w2 268435456
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> run      W2 mmap_size 268435456: hits 10000, minflt 544 majflt 0, vda reads 0 (0 KiB, 0 KiB each), 0.330 s
# -> rss      VmRSS 38200 RssAnon 312 RssFile 37888 RssShmem 0 (start 2200/140/2060), db map Rss 34616 Pss 34616 KiB
# -> cgroup   memory.current 716 anon 312 file 0 file_mapped 0 (start 332/144/0/0) KiB
# -> oom      rss 9550 + swap 0 + pgtables 30 = 9580 of 503710 pages: predicted 678-679 (lag 186), oom_score 678
sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-snapshot-warm ./snapshot_rss settings/hashes.db3 100000
# -> sqlite   3.45.1, ext4 yes, file size 35446784, page_size 4096, cache_size -2000, euid 1000, oom_score_adj 0
# -> load     snapshot mmap_size 0: rows 100000, entries 100000, skipped 0, truncated no, minflt 8147 majflt 0, vda reads 0 (0 KiB), 0.048 s
# -> run      snapshot lookups: hits 10000, minflt 1 majflt 0, vda reads 0 (0 KiB), 0.029 s
# -> keys     make_hash alone for the same 100000 keys (sink 3): 0.014 s
# -> heap     malloc in use 29185 KiB (start 74, db open 31309), snapshot 29111 KiB = 298 bytes per entry; string bytes 12112 KiB, buckets 172933 (load factor 0.58, reason bytes hit 536000)
# -> rss      VmRSS 36424 RssAnon 31568 RssFile 4856 RssShmem 0 (start 3756/232/3524), db map Rss 0 Pss 0 KiB
# -> cgroup   memory.current 31936 anon 31568 file 0 file_mapped 0 (start 588/236/0/0) KiB
# -> memory   MemTotal 2014840 kB, SwapTotal 0 kB, SwapFree 0 kB, vm.swappiness 60
# -> oom      rss 9106 + swap 0 + pgtables 30 = 9136 of 503710 pages: predicted 678-678 (lag 186), oom_score 678
sudo ./cache_pages settings/hashes.db3
# -> cache settings/hashes.db3: 8654 pages in file, cached 8654, dirty 0, evicted 0
```

</details>

Ba hàng đặt cạnh nhau:

<div align="center">

| Hàng | `RssAnon` (KiB) | `RssFile` (KiB) | `Rss` mapping database (KiB) | cgroup `anon` / `file` (KiB) | Badness (page) | `oom_score` |
|:---|---:|---:|---:|---:|---:|---:|
| W2, `mmap_size` 0 | 2296 | 3340 | 0 | 2296 / 0 | 1422 | 668 |
| W2, `mmap_size` 268435456 | 312 | 37888 | 34616 | 312 / 0 | 9580 | 678 |
| Snapshot, database đã đóng | 31568 | 4856 | 0 | 31568 / 0 | 9136 | 678 |

</div>

- **Snapshot là page anonymous của process.** malloc giữ thêm 29111 KiB cho snapshot, 298 byte mỗi entry, trong đó chuỗi chiếm 12112 KiB (dòng `heap`). `RssAnon` là 31568 KiB, và cgroup của process tính cả phần đó vào `anon`: page anonymous được tính cho cgroup của task chạm nó lần đầu ([memory.c dòng 4301](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4301)). `RssAnon` lớn hơn phần heap đang dùng khoảng 2 MiB. Lúc database còn mở, malloc dùng 31309 KiB, nên phần chênh có lẽ là page mà SQLite đã free nhưng malloc chưa trả cho kernel. Lab không kiểm điều này.
- **Mapping là page file.** 34616 KiB của nó nằm trong `RssFile`, và cgroup của reader có `file` 0, vì page đã được tính cho cgroup của lệnh `cat` đọc chúng trước.
- **`oom_score` của hai cách bằng nhau trên VM này.** Snapshot và mapping cùng cho 678, so với 668 khi dùng SQLite với `mmap_size` 0. Badness của snapshot là 9136 page, của mapping 9580 page.
- **Kernel lấy lại được page của mapping, còn page của snapshot thì cần swap.** VM không có swap (dòng `memory`). Không có swap, reclaim chỉ quét page file, ở cả LRU cổ điển ([vmscan.c dòng 311-330](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c#L311-L330), [dòng 2338-2341](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c#L2338-L2341)) lẫn MGLRU ([dòng 2600-2613](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c#L2600-L2613)). 31568 KiB của snapshot vì vậy ở lại RAM chừng nào process còn giữ snapshot. Page của mapping là page file sạch: reclaim gỡ PTE của nó ([dòng 1246-1260](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c#L1246-L1260)), bỏ nó khỏi page cache ([dòng 1403](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c#L1403)), và lần đọc sau là một major fault. Lab không gây áp lực bộ nhớ, nên các quy tắc này lấy từ source, chưa đo.

Thời gian của các hàng, mỗi hàng chạy 5 lần, in median và min-max. Đĩa của VM là một file trên host, nên chỉ so được các hàng với nhau:

<details>
<summary>Code</summary>

```bash
# Runs every mmap_size_rss configuration and the snapshot 5 times and prints median and min-max of each timed phase.
# Run (as in the Output block): bash timing.sh
cd /srv/mmap
for workload in w1 w2; do
  for cache in cold warm; do
    for mmap_size in 0 268435456; do
      for i in 1 2 3 4 5; do
        if [ $cache = cold ]; then sync; echo 3 | sudo tee /proc/sys/vm/drop_caches > /dev/null
        else cat settings/hashes.db3 > /dev/null; fi
        sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-t-$workload-$cache-$mmap_size-$i \
          ./mmap_size_rss settings/hashes.db3 100000 $workload $mmap_size | awk '/^run/ {print $(NF-1)}'
      done | sort -n | awk -v label="$workload $cache mmap_size $mmap_size" \
        '{t[NR] = $1} END {printf "%-30s runs %d  median %.3f s  min %.3f  max %.3f\n", label, NR, t[3], t[1], t[5]}'
    done
  done
done
for i in 1 2 3 4 5; do
  cat settings/hashes.db3 > /dev/null
  sudo systemd-run --scope -p MemoryAccounting=yes --uid=lab --quiet --unit=hashes-t-snapshot-warm-$i \
    ./snapshot_rss settings/hashes.db3 100000 | awk '/^(load|run|keys)/ {print $1, $(NF-1)}'
done | sort -k1,1 -k2,2n | awk '{n[$1]++; t[$1, n[$1]] = $2} END {
  split("load run keys", phase, " "); split("load,lookups,make_hash alone", label, ",")
  for (p = 1; p <= 3; p++)
    printf "%-30s runs %d  median %.3f s  min %.3f  max %.3f\n", "snapshot warm " label[p], n[phase[p]],
      t[phase[p], 3], t[phase[p], 1], t[phase[p], 5]
}'
```

</details>

<details>
<summary>Output</summary>

```bash
bash timing.sh
# -> w1 cold mmap_size 0            runs 5  median 0.171 s  min 0.163  max 0.172
# -> w1 cold mmap_size 268435456    runs 5  median 0.077 s  min 0.044  max 0.083
# -> w1 warm mmap_size 0            runs 5  median 0.024 s  min 0.019  max 0.035
# -> w1 warm mmap_size 268435456    runs 5  median 0.020 s  min 0.019  max 0.025
# -> w2 cold mmap_size 0            runs 5  median 0.600 s  min 0.571  max 0.625
# -> w2 cold mmap_size 268435456    runs 5  median 0.395 s  min 0.370  max 0.420
# -> w2 warm mmap_size 0            runs 5  median 0.436 s  min 0.433  max 0.444
# -> w2 warm mmap_size 268435456    runs 5  median 0.354 s  min 0.354  max 0.368
# -> snapshot warm load             runs 5  median 0.069 s  min 0.054  max 0.072
# -> snapshot warm lookups          runs 5  median 0.033 s  min 0.029  max 0.040
# -> snapshot warm make_hash alone  runs 5  median 0.016 s  min 0.015  max 0.017
```

</details>

Với cache đủ, W1 mất 0.024 s khi chép và 0.020 s khi map: đọc một lần thì chép thêm không đáng kể. W2 mất 0.436 s khi chép và 0.354 s khi map. Với cache trống, W1 mất 0.171 s khi SQLite đọc từng page 4 KiB, và 0.077 s khi mapping read-around 128 KiB. Snapshot dựng trong 0.069 s, và 100000 lần tra trên nó mất 0.033 s. Trong 0.033 s đó, 0.016 s là tạo các hash cần tra (dòng `make_hash alone`), việc mà W2 cũng làm trong vòng lặp của nó.

> Mapping file làm page cache hiện ra trong RSS của process. Với `mmap_size`, cả database 34616 KiB nằm trong RSS và đẩy `oom_score` lên. Page mà `pread()` đọc vào thì chỉ nằm trong page cache, ngoài RSS. Ở hệ thống chọn process cần dừng theo RSS hay `oom_score`, hai cách đọc này khác nhau.

### 11.3. Thay file khi dpkg cài gói

**Bài toán.** Khi cài hay nâng cấp gói, dpkg phải thay thư viện và file thực thi mà các process đang chạy có thể đang map. Mục 6.5 cho thấy ghi đè tại chỗ làm process đang dùng thư viện chết (hàng 3a). Ghi file mới rồi `rename()` thì không (hàng 3b). Ghi đè file thực thi đang chạy còn bị chặn bằng `ETXTBSY` (hàng 4).

**Cách làm.** dpkg 1.22.6, bản của Ubuntu 24.04, không mở file đích để ghi. Hai pha của nó, giải nén rồi cấu hình, nằm ở [dpkg.md mục 2](../../os/linux/dpkg/dpkg.md#2-hai-pha-cài-đặt). Ở pha giải nén, với mỗi file thường của gói:

1. Xóa `<tên>.dpkg-new` và `<tên>.dpkg-tmp` còn sót, rồi giải nén vào `<tên>.dpkg-new` ([archives.c dòng 981-998](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n981)).
2. Tạo file đó bằng `open(O_CREAT | O_EXCL | O_WRONLY)` với mode 0, để không ai dùng được file trước khi dpkg đặt quyền đúng. Sau khi ghi, đánh dấu file cần `fsync()` sau ([dòng 351-411](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n351)). `sync_file_range(SYNC_FILE_RANGE_WRITE)` cho kernel bắt đầu ghi xuống đĩa ngay mà không chờ ([dòng 65-76](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n65)).
3. Nếu file cũ có, tạo hard link `<tên>.dpkg-tmp` tới inode cũ, để quay lại được khi lỗi ([dòng 1030-1067](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n1030)). Việc `rename()` được hoãn tới cuối ([dòng 1073-1098](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n1073)).
4. Giải nén xong cả gói, dpkg chờ mọi lần ghi xong bằng `sync_file_range(SYNC_FILE_RANGE_WAIT_BEFORE)` ([dòng 1103-1136](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n1103)). Rồi với từng file, nó gọi `fsync()` và `rename()` `.dpkg-new` đè lên tên thật ([dòng 1138-1192](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6#n1138)).

`rename()` chỉ đổi entry trong thư mục. Inode cũ còn sống chừng nào còn VMA tham chiếu tới nó, và dòng maps của process đang chạy ghi `(deleted)` ([inode.md mục 10.2](../../filesystem/inode/inode.md#102-xoá-file-đang-mở)). Process chạy tiếp với bản cũ cho tới khi được khởi động lại, như hàng 3b của mục 6.5. dpkg gọi `fsync()` trước `rename()` để tên thật không trỏ tới một file mà dữ liệu chưa nằm trên đĩa. Với cấp phát trễ của ext4, dữ liệu vừa `write()` có thể chưa có block nào trên đĩa khi `rename()` đã xong ([filesystem.md mục 6.2](../../filesystem/filesystem.md#62-cấp-phát-trễ)).

### 11.4. `resources.pak` của Chromium

**Bài toán.** Chrome chạy nhiều process: browser, renderer, GPU, utility. Process nào cũng cần ảnh, chuỗi và trang nội bộ trong `resources.pak`. Đọc file vào heap thì mỗi process giữ một bản riêng.

**Cách làm.** Chromium 155.0.8059.39 map file thay vì đọc nó:

- Browser process nạp `resources.pak` khi khởi động ([chrome_resource_bundle_helper.cc dòng 93-109](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/chrome_resource_bundle_helper.cc#93)). Process con nạp chính file đó trước khi vào sandbox ([chrome_main_delegate.cc dòng 1517-1600](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/app/chrome_main_delegate.cc#1517)). Trên Linux và Windows, file nằm ở `DIR_ASSETS/resources.pak` ([chrome_paths.cc dòng 334-358](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/common/chrome_paths.cc#334)).
- `DataPack::LoadFromPathInternal()` map cả file bằng `base::MemoryMappedFile` ([data_pack.cc dòng 243-269](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/ui/base/resource/data_pack.cc#243)). Trên POSIX, lớp này gọi `mmap()` với `PROT_READ` và `MAP_SHARED` ([memory_mapped_file_posix.cc dòng 74-105](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_posix.cc#74)).
- Mỗi tài nguyên được trả về dưới dạng `string_view` trỏ thẳng vào mapping, sau khi kiểm offset của nó nằm trong file ([data_pack.cc dòng 443-484](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/ui/base/resource/data_pack.cc#443)). Không có lần chép nào.

Vì mapping trỏ vào page cache, mọi process chia nhau một bản trong RAM, và `Pss` của mỗi process chỉ là phần chia như ở mục 3.5. Phần file chưa process nào chạm tới thì không được đọc vào RAM, trừ phần readahead kéo theo (mục 3.4). Hai chi tiết khác của code ứng với các mục trước. File rỗng bị từ chối trước khi map, với comment *"A zero-length file cannot be mapped as read-only"* ([data_pack.cc dòng 248](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/ui/base/resource/data_pack.cc#248)): `mmap()` với `length` 0 trả `EINVAL` (mục 2.3). Comment của `MemoryMappedFile::READ_ONLY` nêu đúng rủi ro ở mục 6.4: *"a corrupted filesystem could cause a SEGV within the program instead of just an I/O error"* ([memory_mapped_file.h dòng 30-34](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file.h#30)). Trên Linux, lỗi I/O khi đọc page của mapping là SIGBUS.

> File chỉ đọc mà nhiều process cùng cần thì map nó. RAM chỉ giữ một bản, page chưa ai đọc thì không chiếm RAM, và không process nào phải chép. Đổi lại, lỗi I/O khi đọc thành tín hiệu thay vì mã lỗi.

## 12. File mapping trên Windows

Windows map file qua hai bước: tạo một file mapping object, còn gọi là section, từ handle của file, rồi map một view của section vào address space. Mục này dựa trên tài liệu Microsoft Learn và code Chromium, không có lab trên Windows. Section dựa trên paging file, dùng làm bộ nhớ chung không gắn với file nào, nằm ở [shared_memory.md mục 3.6](../../multithread/process/ipc/shared_memory/shared_memory.md#36-file-mapping-trên-windows). Layout của address space trên Windows nằm ở [virtual_memory.md mục 9](../virtual_memory/virtual_memory.md#9-layout-trên-windows).

### 12.1. Section và view

`CreateFileMapping()` nhận handle của file, quyền trang (`PAGE_READONLY`, `PAGE_READWRITE`, `PAGE_WRITECOPY`, ...) và kích thước tối đa của section ([CreateFileMappingW](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw#parameters)). Bốn quy tắc của hàm này ứng với các mục trước của note:

- **Quyền của handle phải đủ cho quyền trang.** *"The file must be opened with access rights that are compatible with the protection flags that the flProtect parameter specifies"*. Trên Linux, đó là phép kiểm trả `EACCES` (mục 2.3).
- **Kích thước 0 là kích thước hiện tại của file.** File rỗng thì không map được: *"An attempt to map a file with a length of 0 (zero) fails with an error code of ERROR_FILE_INVALID"*. Trên Linux, `length` 0 trả `EINVAL`.
- **Section có quyền ghi làm file dài ra.** Nếu kích thước lớn hơn file và quyền trang cho phép ghi, *"the file on disk is increased to match the specified size"*. Phần mới *"not guaranteed to be zero"*, và nếu đĩa không đủ chỗ, hàm trả `ERROR_DISK_FULL`. `mmap()` thì không bao giờ đổi kích thước file, và page sau cuối file gây SIGBUS (mục 6.2).
- **`SEC_IMAGE` map file như một file thực thi.** *"Page protection for views of an executable image file is determined by the executable file itself"*. Vùng nhớ của view loại này có `Type` là `MEM_IMAGE`, còn view của file dữ liệu có `Type` là `MEM_MAPPED` ([vma.md mục 10](../virtual_memory/vma/vma.md#10-vma-trên-windows)).

`MapViewOfFile()` map một phần của section ([MapViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile#parameters)). Offset phải là bội của allocation granularity: *"the offset must be a multiple of the VirtualAlloc allocation granularity"*. Giá trị đó là trường `dwAllocationGranularity` mà `GetSystemInfo()` trả về ([SYSTEM_INFO](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-system_info#members)), *"typically 64 KB"* ([Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)). Số byte 0 nghĩa là map tới cuối section ([MapViewOfFileEx](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffileex#parameters)). Quyền `FILE_MAP_COPY` cho view copy-on-write, giống `MAP_PRIVATE` (mục 5). Page bị ghi được chép sang page riêng dựa trên paging file, và *"the system and process commit charge taken is for the entire view"*. Thay đổi *"are never written back to the original file"*.

Đóng handle của file hay của section ngay sau khi map vẫn được, như `close(fd)` sau `mmap()` (mục 2.4). View giữ tham chiếu tới section ([CreateFileMappingW, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw#remarks)), và *"the system holds the corresponding file open until the last view of the file is unmapped"* ([UnmapViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-unmapviewoffile#remarks)).

### 12.2. Ghi về file và lỗi I/O

Bốn điểm Windows khác Linux nhiều nhất nằm ở đây:

- **View không bảo đảm nhất quán với `ReadFile()` và `WriteFile()`.** Các view của cùng một file thì nhất quán, trong một process và giữa các process, trừ file trên máy khác. Nhưng *"A mapped view of a file is not guaranteed to be coherent with a file that is being accessed by the ReadFile or WriteFile function"* ([MapViewOfFile, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile#remarks)). Trên Linux, mapping và `read()`/`write()` dùng chung page cache nên thấy cùng dữ liệu, trừ đường `O_DIRECT` (mục 4.5).
- **Ghi bền cần hai lời gọi.** `FlushViewOfFile()` bắt đầu ghi page dirty, nhưng *"does not flush the file metadata, and it does not wait to return until the changes are flushed from the underlying hardware disk cache"*. Muốn dữ liệu và metadata nằm trên đĩa thì gọi `FlushViewOfFile()` rồi `FlushFileBuffers()` ([FlushViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-flushviewoffile#remarks)). Trên Linux, `msync(MS_SYNC)` ghi và chờ dữ liệu của dải (mục 4.3).
- **`UnmapViewOfFile()` không ghi page dirty.** Page đã sửa chưa được ghi cho tới khi mọi process dùng chung page đã gỡ view hay bỏ page khỏi working set, và *"Even then, the modified pages are written \"lazily\" to disk"* ([UnmapViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-unmapviewoffile#remarks)). `munmap()` cũng không ghi (mục 9.1).
- **Không đổi kích thước file đang được map.** *"UnmapViewOfFile must be called first to unmap all views and call CloseHandle to close the file mapping object before you can call SetEndOfFile"* ([SetEndOfFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setendoffile#remarks)). Windows có mã lỗi riêng cho thao tác bị chặn kiểu này, `ERROR_USER_MAPPED_FILE` (1224): *"The requested operation cannot be performed on a file with a user-mapped section open"* ([System Error Codes](https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--1000-1299-#ERROR_USER_MAPPED_FILE)). Trên Linux, `ftruncate()` vẫn chạy, và process đang map nhận SIGBUS ở page đã bị cắt (mục 6.3).

Lỗi I/O khi truy cập view là exception `EXCEPTION_IN_PAGE_ERROR`, tương ứng SIGBUS trên Linux (mục 6.4). Microsoft nêu các nguyên nhân: mất kết nối tới máy chủ chứa file, *"a full disk, an underlying device failure, or a memory allocation failure"* ([Reading and Writing From a File View](https://learn.microsoft.com/en-us/windows/win32/memory/reading-and-writing-from-a-file-view)). Mọi truy cập view nên nằm trong khối `__try`/`__except` của structured exception handling. Bộ lọc `__except` phải kiểm địa chỉ lỗi nằm trong view đang truy cập, rồi mới xử lý.

### 12.3. Đối chiếu với Linux

<div align="center">

| Việc | Linux | Windows |
|:---|:---|:---|
| Map một file | `mmap()` với fd, một bước | `CreateFileMapping()` rồi `MapViewOfFile()` |
| Offset | Bội của page, 4 KiB (mục 2.1) | Bội của allocation granularity, thường 64 KiB |
| File rỗng | `EINVAL` | `ERROR_FILE_INVALID` |
| Map dài hơn file | Được, page sau cuối file gây SIGBUS (mục 6.2) | Section có quyền ghi làm file dài ra |
| Copy-on-write | `MAP_PRIVATE` (mục 5) | `FILE_MAP_COPY`, commit bộ nhớ tính cho cả view |
| Đọc ghi thường cùng lúc | Nhất quán, chung page cache (mục 4.5) | Không bảo đảm nhất quán |
| Ghi bền xuống đĩa | `msync(MS_SYNC)` (mục 4.3) | `FlushViewOfFile()` rồi `FlushFileBuffers()` |
| Gỡ mapping | `munmap()`, không ghi page dirty | `UnmapViewOfFile()`, không ghi page dirty |
| Cắt file đang map | Được, process đang map nhận SIGBUS (mục 6.3) | Phải gỡ mọi view và đóng section trước |
| Lỗi I/O khi truy cập | SIGBUS (mục 6.4) | `EXCEPTION_IN_PAGE_ERROR` |

</div>

### 12.4. `resources.pak` trên Windows

**Bài toán.** Như mục 11.4: các process của Chrome trên Windows cùng cần `resources.pak`, và muốn chia nhau một bản trong RAM.

**Cách làm.** `MemoryMappedFile` của Chromium đổi `READ_ONLY` thành quyền trang `PAGE_READONLY` cho `CreateFileMapping()` và quyền view `FILE_MAP_READ` cho `MapViewOfFile()` ([memory_mapped_file_win.cc dòng 77-103](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_win.cc#77)). Map cả file thì kích thước section là 0 và kích thước view là 0, tức cả file. Map một vùng của file thì điểm đầu được lùi về bội của allocation granularity, và con trỏ trả cho caller được cộng thêm độ lệch ([dòng 113-153](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_win.cc#113)). Khác với bản POSIX, kích thước view không cần làm tròn. Khi đóng, `UnmapViewOfFile()` gỡ view, rồi handle của section và của file được đóng ([dòng 186-198](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_win.cc#186)). Code dùng tài nguyên, `DataPack`, giống hệt trên hai hệ điều hành, vì nó chỉ thấy một dãy byte chỉ đọc.

> Trên Windows, view không bảo đảm nhất quán với `ReadFile()` và `WriteFile()`, cắt file đang map bị từ chối, và lỗi I/O của view là `EXCEPTION_IN_PAGE_ERROR`. Page dùng chung giữa các view và ghi xuống đĩa trễ thì giống Linux.

## 13. Sai lầm thường gặp

- **Nghĩ `mmap()` đọc file.** Lời gọi chỉ tạo VMA. Page được đọc khi bị fault, theo cửa sổ read-around 128 KiB, và được map theo khối fault-around 16 page (mục 3.2-3.4). Thời gian của `mmap()` không cho biết gì về chi phí đọc.
- **Đọc `majflt` như số lần chờ đĩa.** Fault chạm page đang được đọc phải ngủ chờ, nhưng vẫn được đếm là minor: lab ở mục 3.2 có một major fault và 336 lần ngủ. Fault trong `MAP_POPULATE` cũng không được đếm là major (mục 10.3).
- **Tắt read-around bằng `MADV_RANDOM` vì truy cập ngẫu nhiên.** Nó bớt byte đọc và page cache, nhưng trên thiết bị có độ trễ 2 ms thì chậm hơn 2.10 lần (mục 10.3).
- **Nghĩ ghi qua mapping không thể lỗi.** Ghi vào lỗ của file thưa khi đĩa đầy là SIGBUS, trong khi `write()` chỉ trả `ENOSPC` (mục 4.2). Cấp block trước bằng `fallocate()`.
- **Nghĩ `munmap()` hay `msync(MS_ASYNC)` ghi dữ liệu xuống đĩa.** Cả hai không ghi gì. Page dirty chờ flusher, 30 tới 35 giây với sysctl mặc định (mục 4.3, 9.1). Chỉ `msync(MS_SYNC)` hay `fsync()` ghi và chờ.
- **Nghĩ `MAP_PRIVATE` là bản chụp của file.** Page chưa bị chép vẫn thấy thay đổi của file. Ghi đè file tại chỗ đổi luôn nội dung mà mapping đọc ra (mục 5.2, 6.5).
- **Xin `PROT_WRITE` cho mapping private "cho tiện".** Cả mapping bị tính vào commit bộ nhớ, và ở `vm.overcommit_memory` 2 lời gọi có thể nhận `ENOMEM` (mục 5.3). Thêm `MAP_POPULATE` thì cả file bị chép sang bộ nhớ anonymous (mục 8.1).
- **Ghi vào phần sau cuối file để nới file.** Kích thước file không đổi, và writeback xóa phần đó. Page nằm hẳn sau cuối file thì gây SIGBUS (mục 6.1, 6.2). Nới file bằng `ftruncate()` hay `fallocate()` trước.
- **Ghi đè tại chỗ file mà process khác đang map.** `cp` đè lên thư viện đang dùng làm process chết vì SIGSEGV, và file ngắn đi thì process đang map nhận SIGBUS (mục 6.5). Ghi file mới, `fsync()`, rồi `rename()` (mục 11.3).
- **Đọc file trên USB hay ổ mạng qua mapping mà không xử lý SIGBUS.** Thiết bị biến mất thì process chết ở lần chạm page chưa có trong cache (mục 6.4). Trên Windows, lỗi đó là `EXCEPTION_IN_PAGE_ERROR` (mục 12.2).
- **Tin `MAP_POPULATE` báo lỗi.** Nó bỏ qua lỗi khi nạp (mục 8.1). Dùng `MADV_POPULATE_READ` và kiểm giá trị trả về.
- **Gọi `POSIX_FADV_DONTNEED` khi file còn được map hay còn dirty.** Page đang được map hay đang dirty ở lại cache (mục 8.3). Gọi `munmap()` và `fdatasync()` trước.
- **Tin `mincore()` với file của người khác.** Với file mà process không sở hữu và không có quyền ghi, `mincore()` báo mọi page đều có trong RAM (mục 3.5).
- **Map rồi gỡ liên tục trong process nhiều thread.** Mỗi `munmap()` gửi IPI tới mọi CPU đang chạy thread của process. `munmap()` một page mất 720 ns khi không có thread nào khác chạy, và 1364 ns khi có một (mục 9.3).
- **Nghĩ mmap luôn nhanh hơn `read()`.** Với file nhỏ đọc một lần, `read()` nhanh hơn: 3123.4 so với 5004.9 ns mỗi file 16 KiB (mục 10.2).
- **Mở database SQLite ở WAL mode bằng reader chỉ đọc.** Trong thư mục mà reader không ghi được, khi chưa có `-wal`, câu lệnh đầu tiên lỗi `SQLITE_READONLY_DIRECTORY` (mục 11.1).

## 14. Tóm tắt nhanh (cheat sheet)

- **Lời gọi**: `mmap(addr, length, prot, flags, fd, offset)`. `offset` là bội của 4096, `length` được làm tròn lên page, `flags` có đúng một kiểu chia sẻ. Lời gọi không đọc byte nào của file. VMA giữ tham chiếu tới file, nên đóng fd ngay sau đó được, và file đã xóa vẫn chiếm đĩa tới khi `munmap()`.
- **Mã lỗi**: `EACCES` khi quyền của fd không đủ (`MAP_SHARED` với `PROT_WRITE` trên fd chỉ đọc, fd `O_WRONLY`, file append-only). `EINVAL` khi `length` bằng 0, offset lệch page, hay thiếu kiểu chia sẻ. `ENODEV` khi file không có `mmap`. `EOPNOTSUPP` với `MAP_SHARED_VALIDATE` và cờ lạ, hay `MAP_SYNC` trên file không phải DAX. `ENOMEM` khi vượt `RLIMIT_AS` hay hugetlb pool thiếu. `EPERM` với `PROT_EXEC` trên mount `noexec`. `EAGAIN` khi `MAP_LOCKED` vượt `RLIMIT_MEMLOCK`.
- **Fault đọc**: page có trong cache là minor fault. Không có là major fault, kéo theo read-around 32 page (128 KiB, theo `read_ahead_kb`) quanh page cần. Fault-around map thêm tới 16 page (64 KiB) đã sẵn sàng trong cache, căn theo địa chỉ ảo và kẹp trong VMA. Lần truy cập đầu là ghi thì không có fault-around.
- **Gợi ý**: `MADV_RANDOM` tắt read-around. `MADV_SEQUENTIAL` đọc trước như `read()` tuần tự. `MADV_WILLNEED` chỉ đọc trước `max(io_pages, ra_pages)` page đầu của dải. `MADV_POPULATE_READ` nạp page và báo lỗi, `MAP_POPULATE` nạp mà bỏ qua lỗi. `MADV_DONTNEED` gỡ PTE: mapping shared không mất gì, mapping private mất bản chép.
- **Nhiều process**: page cache giữ một bản, mỗi process có PTE riêng. `Pss` chia mỗi page cho số process đang map nó. Page ở lại cache sau khi mọi process thoát.
- **`MAP_SHARED`**: PTE chỉ có quyền ghi sau `page_mkwrite`, lúc ext4 giữ block. Writeback làm sạch page và gỡ quyền ghi của mọi PTE, nên lần ghi sau lại fault. Page dirty xuống đĩa sau 30 tới 35 giây với sysctl mặc định (`dirty_expire_centisecs` 3000 cộng chu kỳ 5 giây của flusher), hoặc khi `msync(MS_SYNC)` hay `fsync()`. `MS_ASYNC` và `munmap()` không ghi gì.
- **`MAP_PRIVATE`**: page chưa ghi dùng chung page cache và thấy thay đổi của file. Lần ghi đầu chép page sang bộ nhớ anonymous. Có `PROT_WRITE` thì cả mapping bị tính vào commit bộ nhớ.
- **SIGBUS `BUS_ADRERR`**: page nằm hẳn sau cuối file, file bị cắt khi đang map, lỗi I/O khi đọc page chưa có trong cache, ghi vào lỗ khi đĩa đầy, hugetlb pool hết với `MAP_NORESERVE`. Phần sau cuối file trong page cuối đọc ra 0, và writeback không ghi nó vào file.
- **Thay file đang map**: ghi file mới, `fsync()`, rồi `rename()`. Ghi đè tại chỗ thì process đang map đọc ra nội dung mới, hay nhận SIGBUS nếu file ngắn đi. Chỉ file thực thi đang chạy được chặn bằng `ETXTBSY`.
- **`munmap()`**: tách VMA nếu cần, xóa PTE, flush TLB, rồi mới trả page. IPI tới mọi CPU trong `mm_cpumask` của process, trừ CPU ở lazy TLB khi không trả page table. Quá 33 page thì flush cả TLB thay vì từng lệnh `invlpg`.
- **So với `read()`** trên máy đo: một fault tốn khoảng 1721 ns cho 16 page, `pread()` tốn thêm 339.5 ns mỗi page, `munmap()` tốn khoảng 68 ns mỗi page. File nhỏ đọc một lần thì dùng `read()`. File lớn đọc nhiều lần thì dùng mapping. Thiết bị có thể lỗi hay bị rút thì dùng `read()`.
- **SQLite**: `mmap_size` mặc định 0. Đặt lớn hơn thì database được map `PROT_READ`, `MAP_SHARED`, và page đã map nằm trong RSS và `oom_score`. WAL mode map `-shm` theo vùng 32 KiB, kể cả với connection chỉ đọc khi writer đang mở database.
- **Windows**: `CreateFileMapping()` rồi `MapViewOfFile()`, offset là bội của allocation granularity, thường 64 KiB. View không bảo đảm nhất quán với `ReadFile()` và `WriteFile()`. Ghi bền bằng `FlushViewOfFile()` rồi `FlushFileBuffers()`. Lỗi I/O là `EXCEPTION_IN_PAGE_ERROR`. `SetEndOfFile()` cần gỡ mọi view trước.

## 15. Nguồn tham khảo

- Linux kernel, *mã nguồn v6.8*, 2024, phần quản lý bộ nhớ. Lời gọi và VMA: [`mm/mmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c), [`mm/util.c`](https://github.com/torvalds/linux/blob/v6.8/mm/util.c), [`mm/mprotect.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c). Page fault, page cache và readahead: [`mm/memory.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c), [`mm/filemap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c), [`mm/readahead.c`](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c), [`mm/gup.c`](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c), [`mm/shmem.c`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c). Ghi và gợi ý: [`mm/page-writeback.c`](https://github.com/torvalds/linux/blob/v6.8/mm/page-writeback.c), [`mm/rmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c), [`mm/msync.c`](https://github.com/torvalds/linux/blob/v6.8/mm/msync.c), [`mm/madvise.c`](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c), [`mm/fadvise.c`](https://github.com/torvalds/linux/blob/v6.8/mm/fadvise.c), [`mm/mincore.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mincore.c), [`mm/truncate.c`](https://github.com/torvalds/linux/blob/v6.8/mm/truncate.c). Bộ đếm và thu hồi page: [`mm/vmstat.c`](https://github.com/torvalds/linux/blob/v6.8/mm/vmstat.c), [`mm/vmscan.c`](https://github.com/torvalds/linux/blob/v6.8/mm/vmscan.c). Gỡ mapping và OOM: [`mm/mmu_gather.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmu_gather.c), [`mm/oom_kill.c`](https://github.com/torvalds/linux/blob/v6.8/mm/oom_kill.c).
- Linux kernel, *mã nguồn v6.8*, 2024, filesystem, x86 và phần khác. ext4 và jbd2: [`fs/ext4/file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/file.c), [`fs/ext4/inode.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c), [`fs/ext4/page-io.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/page-io.c), [`fs/ext4/fsync.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c), [`fs/ext4/super.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c), [`fs/ext4/balloc.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c), [`fs/ext4/ext4_jbd2.h`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4_jbd2.h), [`fs/jbd2/transaction.c`](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c), [`include/linux/jbd2.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h). VFS và `/proc`: [`fs/exec.c`](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c), [`fs/open.c`](https://github.com/torvalds/linux/blob/v6.8/fs/open.c), [`fs/fs-writeback.c`](https://github.com/torvalds/linux/blob/v6.8/fs/fs-writeback.c), [`fs/drop_caches.c`](https://github.com/torvalds/linux/blob/v6.8/fs/drop_caches.c), [`fs/hugetlbfs/inode.c`](https://github.com/torvalds/linux/blob/v6.8/fs/hugetlbfs/inode.c), [`fs/iomap/direct-io.c`](https://github.com/torvalds/linux/blob/v6.8/fs/iomap/direct-io.c), [`fs/proc/task_mmu.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c), [`fs/proc/base.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c). Block và device-mapper: [`block/blk-mq.c`](https://github.com/torvalds/linux/blob/v6.8/block/blk-mq.c), [`include/linux/blk_types.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/blk_types.h), [`drivers/md/dm.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c), [`drivers/md/dm-target.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-target.c). Header: [`include/linux/mm.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h), [`include/linux/mman.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mman.h), [`include/linux/fs.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h), [`include/linux/mm_inline.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_inline.h), [`include/linux/pagemap.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/pagemap.h), [`include/linux/backing-dev.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/backing-dev.h), [`include/asm-generic/tlb.h`](https://github.com/torvalds/linux/blob/v6.8/include/asm-generic/tlb.h). x86 và TLB: [`arch/x86/mm/tlb.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/tlb.c), [`arch/x86/mm/fault.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c), [`arch/x86/include/asm/tlb.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/tlb.h), [`arch/x86/kernel/sys_x86_64.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c), [`arch/x86/kernel/irq.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/irq.c), [`arch/x86/kernel/kvm.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/kvm.c), [`kernel/smp.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/smp.c), [`drivers/idle/intel_idle.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c), [`drivers/cpuidle/cpuidle.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/cpuidle/cpuidle.c). Thư viện: [`lib/percpu_counter.c`](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c), [`lib/errseq.c`](https://github.com/torvalds/linux/blob/v6.8/lib/errseq.c).
- Linux kernel, *tài liệu v6.8*, 2024: [*Documentation for /proc/sys/vm/*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/vm.rst), mục `dirty_expire_centisecs` và `dirty_writeback_centisecs`.
- Ubuntu, *kernel Ubuntu-6.8.0-147.147*, truy cập 2026, các chỗ khác v6.8 mà note dùng: [`Makefile`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/Makefile?h=Ubuntu-6.8.0-147.147) (`SUBLEVEL`), [`mm/mmap.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/mmap.c?h=Ubuntu-6.8.0-147.147) (`mmap_region()`), [`mm/filemap.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/filemap.c?h=Ubuntu-6.8.0-147.147) (nhánh `VM_HUGEPAGE`, quyền của `cachestat()`), [`mm/madvise.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/madvise.c?h=Ubuntu-6.8.0-147.147) và [`mm/gup.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/mm/gup.c?h=Ubuntu-6.8.0-147.147) (`madvise_populate()`), [`fs/ext4/inode.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/ext4/inode.c?h=Ubuntu-6.8.0-147.147) (điền 0 phần đuôi page cuối khi nới file), [`fs/ext4/page-io.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/ext4/page-io.c?h=Ubuntu-6.8.0-147.147) (dòng log khi writeback lỗi), [`arch/x86/mm/tlb.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/arch/x86/mm/tlb.c?h=Ubuntu-6.8.0-147.147) (`should_flush_tlb()`), [`fs/proc/task_mmu.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/fs/proc/task_mmu.c?h=Ubuntu-6.8.0-147.147) (bộ đếm RSS mà `statm` và `status` in ra).
- Ubuntu, *linux (6.8.0-40.40) noble changelog*, 2024: [changelogs.ubuntu.com](https://changelogs.ubuntu.com/changelogs/pool/main/l/linux/linux_6.8.0-40.40/changelog), mục "Noble update: v6.8.12 upstream stable release".
- Linus Torvalds, *Merge tag 'denywrite-for-5.15'*, commit `49624efa65ac`, 2021: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=49624efa65ac9889f4e7c7b2452b2e6ce42ba37d), bỏ `MAP_DENYWRITE` khỏi kernel.
- Christian Brauner, *fs: don't block i_writecount during exec*, commit `2a010c412853`, 2024, và *Revert "fs: don't block i_writecount during exec"*, commit `3b832035387f`, 2024: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=2a010c41285345da60cece35575b4e0af7e7bf44), [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=3b832035387ff508fdcf0fba66701afc78f79e3d), `ETXTBSY` cho file thực thi bị bỏ ở 6.11 rồi khôi phục ở 6.13.
- Brian Foster, *ext4: partial zero eof block on unaligned inode size extension*, commit `c7fc0366c656`, 2024: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=c7fc0366c65628fd69bfc310affec4918199aae2), điền 0 phần đuôi page cuối khi nới file.
- Kefeng Wang, *mm: use memalloc_nofs_save() in page_cache_ra_order()*, commit `cf6a1d16c6df` trong Linux 6.8.12, 2024: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?h=v6.8.12&id=cf6a1d16c6df3c30b03f0c6a92a2ba7f86dffb45).
- David Hildenbrand, *mm/madvise: make MADV_POPULATE_(READ|WRITE) handle VM_FAULT_RETRY properly*, commit `e87678c88551` trong Linux 6.8.12, 2024: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?h=v6.8.12&id=e87678c885510334d4ce17a011b7d1d33464b4f5).
- The Open Group, *POSIX.1-2024, mmap*, 2024: [pubs.opengroup.org](https://pubs.opengroup.org/onlinepubs/9799919799/functions/mmap.html), phần mapping private và phần sau cuối file.
- Ubuntu manpages, *mmap(2)*, Ubuntu 24.04 (noble), truy cập 2026: [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/noble/en/man2/mmap.2.html), các cờ và mục NOTES.
- GNU C Library, *glibc 2.39*, 2024: [`sysdeps/unix/sysv/linux/mmap64.c`](https://github.com/bminor/glibc/blob/glibc-2.39/sysdeps/unix/sysv/linux/mmap64.c), kiểm offset trước khi gọi syscall.
- SQLite, *mã nguồn 3.45.1*, 2024: [`src/os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/os_unix.c) (`unixOpen()`, `unixOpenSharedMemory()`, `unixLockSharedMemory()`, `unixShmMap()`, `unixMapfile()`, `unixRemapfile()`, `unixFetch()`), [`src/wal.c`](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/wal.c), [`src/sqliteInt.h`](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/sqliteInt.h), [`src/sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.45.1/src/sqlite.h.in).
- dpkg, *mã nguồn 1.22.6*, 2024: [`src/main/archives.c`](https://git.dpkg.org/cgit/dpkg/dpkg.git/tree/src/main/archives.c?h=1.22.6), giải nén vào `.dpkg-new`, `fsync()` và `rename()`.
- Chromium, *mã nguồn 155.0.8059.39*, 2026: [`base/files/memory_mapped_file.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file.h), [`memory_mapped_file_posix.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_posix.cc), [`memory_mapped_file_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/files/memory_mapped_file_win.cc), [`ui/base/resource/data_pack.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/ui/base/resource/data_pack.cc), [`chrome/browser/chrome_resource_bundle_helper.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/chrome_resource_bundle_helper.cc), [`chrome/app/chrome_main_delegate.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/app/chrome_main_delegate.cc), [`chrome/common/chrome_paths.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/common/chrome_paths.cc).
- Microsoft, *Win32 documentation*, truy cập 2026: [*CreateFileMappingW*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw), [*MapViewOfFile*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile), [*MapViewOfFileEx*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffileex), [*FlushViewOfFile*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-flushviewoffile), [*UnmapViewOfFile*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-unmapviewoffile), [*SetEndOfFile*](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setendoffile), [*SYSTEM_INFO*](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-system_info), [*Thread Stack Size*](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size), [*Reading and Writing From a File View*](https://learn.microsoft.com/en-us/windows/win32/memory/reading-and-writing-from-a-file-view), [*System Error Codes (1000-1299)*](https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--1000-1299-).
- OPSWAT, *MetaDefender Drive*, mã nguồn umbrella `mdd-drive-root` commit `9de1f07c`, 2026: `CMakeLists.txt` và danh sách gói OS của image `scripts/blackduck-scan/os-packages.txt`; submodule `mdd-drive-backend` (`70edf9cc`): `HashList/HashListDatabase.cpp`, `database/database.h`; submodule `xplat` (`187dd9bb`): `client/infection/SkipByHashLookup.cpp`, `client/infection/SkipByHashLookup.h`, `client/infection/database.cpp` (chép nguyên file vào [`code/mdd/`](code/mdd/)).
- OPSWAT, *MetaDefender Drive Toolkit*, mã nguồn repo `mdd-drive-toolkit` commit `da4957ef`, 2026: `NewMetaDefender-Drive-Creator/DriveHashList.cpp`, `MetadefenderDriveShared/ignition_slots.cpp`, `CreatorTest/CmHashListTest.cpp` (chép nguyên file vào [`code/dtk/`](code/dtk/)).
