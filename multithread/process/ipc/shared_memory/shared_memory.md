# Shared memory

> Note này đọc sau [ipc.md](../ipc.md), bảng so sánh các kênh IPC, và [paging.md](../../../../memory/paging/paging.md): page table, demand paging, RSS và PSS. Điều đáng ngạc nhiên nhất: trên một `/dev/shm` chỉ rộng 1 MiB, `ftruncate()` một object 4 MiB vẫn thành công, vì chưa page nào được cấp. Lỗi chỉ tới khi chương trình ghi vào page thứ 257. Lệnh ghi bộ nhớ bình thường đó nhận `SIGBUS`, và không có mã lỗi nào để kiểm (mục 2.4).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H với 22 CPU. libatomic là bản của gói `libatomic1` 12.3 trong Ubuntu. Transparent huge page cho shmem đang tắt (`/sys/kernel/mm/transparent_hugepage/shmem_enabled` là `never`), nên mọi page đều 4 KiB. Các lab về memory cgroup cần cgroup v2, và memory controller được delegate cho `user@.service`, như trên máy đo với systemd 249. Khi đó `systemd-run --user --scope` tạo được cgroup riêng có giới hạn RAM. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output.

## 1. Ý chính cần nắm

**Shared memory** (bộ nhớ dùng chung) là cách cho hai process cùng map một vùng RAM vào address space của mình. Byte mà một process ghi vào, process kia đọc thấy ngay bằng lệnh đọc bình thường, không qua system call nào.

> Kernel chỉ làm hai việc: dựng vùng nhớ, và ghi page table khi process chạm vào một page. Từ đó, mọi lần đọc ghi đi thẳng vào RAM. Vì vậy kernel không chép dữ liệu, không bắt bên nào chờ, và không báo khi bên kia chết. Đồng bộ, định dạng dữ liệu và chuyện một bên chết là việc của chương trình.

Ba điều quan trọng nhất:

- **Là gì**: bốn API tạo shared memory của Linux là `mmap(MAP_SHARED | MAP_ANONYMOUS)`, `shm_open()`, `memfd_create()` và `shmget()`. Trừ khi dùng huge page (mục 2.2), cả bốn đều tạo một file trên shmem, phần code cài đặt tmpfs trong kernel (`mm/shmem.c`). Note gọi file đó là object shared memory, gọn là object. SysV gọi nó là segment. Page của object nằm trong page cache, nơi kernel giữ các page của một file trong RAM cho mọi process dùng file đó. Page table của mỗi process trỏ thẳng vào các page này (mục 2). Bốn API chỉ khác nhau ở chỗ object có tên ở đâu và sống tới khi nào (mục 3).
- **Để làm gì**: chuyển dữ liệu lớn giữa các process mà không cần system call cho mỗi lần đọc ghi. Bench ở mục 3 của [ipc.md](../ipc.md) chép dữ liệu vào rồi chép ra vùng nhớ chung, cũng hai lần chép như pipe (mục 2.2 của [pipe.md](../pipe/pipe.md)). Dù vậy shared memory đạt 14.46-14.71 GiB/s, còn pipe với bộ đệm mặc định 64 KiB chỉ 2.05-3.00 GiB/s (3 lần chạy). Pipe chậm vì mỗi khối 64 KiB làm đầy bộ đệm, và bên ghi phải ngủ chờ bên đọc. Bên ghi dựng dữ liệu ngay trong vùng nhớ chung thì bỏ được cả hai lần chép. Chromium dùng nó để browser gửi dữ liệu cho renderer, PostgreSQL để mọi backend dùng chung buffer, Wayland để client đưa ảnh cửa sổ cho compositor (mục 7).
- **Vì sao phải hiểu kỹ**: lỗi thường tới dưới dạng signal chứ không phải mã lỗi. Chạm quá kích thước object hay ghi khi tmpfs đầy đều nhận `SIGBUS` (mục 2.4). Object có tên sống lâu hơn process tạo ra nó, nên một lần crash để lại RAM bị chiếm (mục 5.1). Bên kia có thể thu nhỏ object hay sửa dữ liệu ngay lúc mình đang đọc (mục 6.2).

## 2. Cơ chế

### 2.1. Một page trong hai page table

Mỗi process có page table riêng, nên cùng một địa chỉ ảo ở hai process trỏ tới hai page RAM khác nhau (mục 2 của [paging.md](../../../../memory/paging/paging.md)). Shared memory làm điều ngược lại: hai địa chỉ ảo khác nhau, ở hai process, trỏ tới cùng một page RAM.

Cách tạo thường gặp nhất có ba bước. `shm_open()` tạo object có tên và trả fd. `ftruncate()` đặt kích thước cho object, vốn dài 0 byte lúc mới tạo. `mmap(MAP_SHARED)` map object vào address space. Mục 3 so các cách tạo khác.

`mmap(MAP_SHARED)` một object chỉ thêm một mapping vào address space. Page table của vùng đó vẫn trống. Lần đầu process chạm một page, CPU báo page fault. Kernel tìm page ứng với offset đó trong page cache của object, rồi ghi vào page table của process một dòng (PTE, page table entry) trỏ tới page đó. Process thứ hai chạm cùng offset thì nhận một PTE trỏ tới đúng page ấy. Page chưa có thì kernel cấp, như mục 2.3 mô tả.

Hình dưới vẽ lại lần chạy đo ở cuối mục này. A và B map cùng một object 1 MiB ở hai địa chỉ ảo khác nhau, và PTE của cả hai trỏ vào cùng page của object:

<p align="center">
  <img src="images/shared_pages.svg" alt="PTE của process A và process B trỏ vào cùng page trong page cache của object shared memory">
</p>

Vì vậy B đọc thấy dữ liệu của A mà không cần system call. Lệnh load của B đi qua PTE của B, tới đúng page RAM mà lệnh store của A vừa ghi. Phần cứng giữ cache của các core nhất quán (mục 2 của [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md)). Còn thứ tự giữa các lần ghi thì vẫn theo memory model như giữa hai thread, nên cờ báo "đã ghi xong" phải là atomic với release và acquire ([memory-order.md](../../../memory-order/memory-order.md)).

Chương trình dưới đây cho A tạo object `/mapping_demo` 1 MiB và ghi cả 256 page. A chạy B bằng `fork()` rồi `execve()`, để B có layout address space riêng. B tự `shm_open()` và `mmap()` object, đọc dữ liệu của A, rồi quay vòng đọc page 0 để chờ A ghi giá trị mới. A in các con số của mapping trong `/proc/<pid>/smaps` của cả hai process, ở ba thời điểm. B map object ở một địa chỉ chia hết cho 64 KiB, lý do ở mục 2.3.

<details>
<summary>Code</summary>

```cpp
// One shm object, two processes: different virtual addresses, the same pages.
// A creates /mapping_demo (1 MiB), writes every page, then starts B with
// fork + execve(/proc/self/exe) so B has its own address-space layout.
// B maps the object itself, reads A's data and spins until A stores a new
// value; A prints the smaps accounting of the mapping in A and B as B
// touches the pages. C++20 for std::atomic_ref.
// Build and run:
//   g++ -std=c++20 -O2 -Wall -Wextra same_page.cpp -o /tmp/same_page && /tmp/same_page
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

const char* name = "/mapping_demo";
const size_t page = 4096, pages = 256, size = page * pages;

uint64_t& slot(char* base, size_t i) { return *reinterpret_cast<uint64_t*>(base + i * page); }

// the /proc/<pid>/maps line whose range starts at addr, runs of spaces collapsed
std::string maps_line(pid_t pid, void* addr) {
    char path[64], line[512], start[32];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    snprintf(start, sizeof start, "%lx-", (unsigned long)addr);
    FILE* f = fopen(path, "r");
    std::string out;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, start, strlen(start)) == 0)
            for (char* c = line; *c != '\n'; c++)
                if (*c != ' ' || out.back() != ' ') out += *c;
    fclose(f);
    return out;
}

// Rss, Pss and Shared/Private Clean/Dirty (kB) of the smaps entry at addr
void print_smaps(const char* who, pid_t pid, void* addr) {
    const char* keys[] = {"Rss", "Pss", "Shared_Clean", "Shared_Dirty", "Private_Clean", "Private_Dirty"};
    char path[64], line[512], start[32], key[64];
    snprintf(path, sizeof path, "/proc/%d/smaps", pid);
    snprintf(start, sizeof start, "%lx-", (unsigned long)addr);
    long val[6] = {};
    FILE* f = fopen(path, "r");
    bool in = false;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, start, strlen(start)) == 0) { in = true; continue; }
        if (!in) continue;
        long kb;
        if (sscanf(line, "%63[^:]: %ld kB", key, &kb) != 2) break;  // next entry
        for (int i = 0; i < 6; i++)
            if (strcmp(key, keys[i]) == 0) val[i] = kb;
    }
    fclose(f);
    printf("  %s %5ld %5ld %12ld %12ld %13ld %13ld\n", who, val[0], val[1], val[2], val[3], val[4], val[5]);
}

void print_header(const char* stage) {
    printf("%s\n  kB   Rss   Pss Shared_Clean Shared_Dirty Private_Clean Private_Dirty\n", stage);
}

// one-word messages between A and B over two pipes
void put(int fd, uint64_t v = 0) { if (write(fd, &v, 8) != 8) exit(1); }
uint64_t get(int fd) { uint64_t v; if (read(fd, &v, 8) != 8) exit(1); return v; }

int run_b(int to_a, int from_a) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int fd = shm_open(name, O_RDWR, 0);
    // Place the mapping on a 64 KiB boundary: read fault-around maps the
    // 16-page block of the faulting virtual address, so blocks end at page 128.
    char* r = static_cast<char*>(mmap(nullptr, size + 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    char* at = reinterpret_cast<char*>(((uintptr_t)r + 65535) & ~(uintptr_t)65535);
    char* p = static_cast<char*>(mmap(at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0));
    close(fd);
    printf("B: mmap returned %p\n", (void*)p);
    printf("B: %s\n", maps_line(getpid(), p).c_str());
    printf("B: page 5 holds %lu (plain load)\n", (unsigned long)slot(p, 5));
    std::atomic_ref<uint64_t> first(slot(p, 0));
    put(to_a, (uintptr_t)p);                          // tell A: spinning now
    while (first.load(std::memory_order_acquire) != 4242) {}
    printf("B: spin on page 0 saw %lu\n", (unsigned long)first.load());
    volatile uint64_t sum = 0;
    for (size_t i = 0; i < pages / 2; i++) sum = sum + slot(p, i);
    put(to_a); get(from_a);                           // (b)
    for (size_t i = pages / 2; i < pages; i++) sum = sum + slot(p, i);
    put(to_a); get(from_a);                           // (c)
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4) return run_b(atoi(argv[2]), atoi(argv[3]));
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0 || ftruncate(fd, size) != 0) return 1;
    char* p = static_cast<char*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    close(fd);
    for (size_t i = 0; i < pages; i++) slot(p, i) = i;
    printf("A: mmap returned %p, wrote %zu pages\n", (void*)p, pages);
    printf("A: %s\n", maps_line(getpid(), p).c_str());
    print_header("(a) A wrote pages 0-255, B not started");
    print_smaps("A", getpid(), p);

    int b2a[2], a2b[2];
    if (pipe(b2a) != 0 || pipe(a2b) != 0) return 1;
    pid_t b = fork();
    if (b == 0) {
        std::string w = std::to_string(b2a[1]), r = std::to_string(a2b[0]);
        char* args[] = {argv[0], (char*)"b", w.data(), r.data(), nullptr};
        execve("/proc/self/exe", args, environ);
        _exit(127);
    }
    void* pb = (void*)get(b2a[0]);                    // B is spinning
    usleep(100 * 1000);
    printf("A: stores 4242 into page 0\n");
    std::atomic_ref<uint64_t>(slot(p, 0)).store(4242, std::memory_order_release);
    get(b2a[0]);
    print_header("(b) B read pages 0-127");
    print_smaps("A", getpid(), p);
    print_smaps("B", b, pb);
    put(a2b[1]);
    get(b2a[0]);
    print_header("(c) B read pages 0-255");
    print_smaps("A", getpid(), p);
    print_smaps("B", b, pb);
    put(a2b[1]);
    waitpid(b, nullptr, 0);
    munmap(p, size);
    printf("A: shm_unlink: %d\n", shm_unlink(name));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra same_page.cpp -o /tmp/same_page && /tmp/same_page
# -> A: mmap returned 0x78a3f27d0000, wrote 256 pages
# -> A: 78a3f27d0000-78a3f28d0000 rw-s 00000000 00:1d 4624 /dev/shm/mapping_demo
# -> (a) A wrote pages 0-255, B not started
# ->   kB   Rss   Pss Shared_Clean Shared_Dirty Private_Clean Private_Dirty
# ->   A  1024  1024            0            0             0          1024
# -> B: mmap returned 0x7123bea30000
# -> B: 7123bea30000-7123beb30000 rw-s 00000000 00:1d 4624 /dev/shm/mapping_demo
# -> B: page 5 holds 5 (plain load)
# -> A: stores 4242 into page 0
# -> B: spin on page 0 saw 4242
# -> (b) B read pages 0-127
# ->   kB   Rss   Pss Shared_Clean Shared_Dirty Private_Clean Private_Dirty
# ->   A  1024   768            0          512             0           512
# ->   B   512   256            0          512             0             0
# -> (c) B read pages 0-255
# ->   kB   Rss   Pss Shared_Clean Shared_Dirty Private_Clean Private_Dirty
# ->   A  1024   512            0         1024             0             0
# ->   B  1024   512            0         1024             0             0
# -> A: shm_unlink: 0
```

</details>

- **Hai dòng maps.** Hai dòng giống nhau ở mọi cột trừ dải địa chỉ: cùng thiết bị `00:1d`, cùng inode 4624, cùng offset 0, cùng tên. Vậy hai mapping trỏ vào cùng một file. Cột quyền `rw-s` có chữ `s` vì mapping là shared (mục 2.2 của [virtual_memory.md](../../../../memory/virtual_memory/virtual_memory.md)).
- **Đọc chéo.** B đọc page 5 ra 5, đúng số A đã ghi. B quay vòng đọc page 0 và thấy 4242 ngay sau khi A ghi. Vòng lặp của B chỉ có lệnh load, không có system call.

Ba bảng smaps cho thấy kernel đếm page dùng chung thế nào. smaps ghi đơn vị `kB`, nhưng con số là byte chia 1024, tức KiB ([`SEQ_PUT_DEC`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L808-L816)). [`smaps_account()`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L413-L494) dùng bốn quy tắc:

- Mỗi page có PTE cộng 4 KiB vào `Rss`.
- `Pss` chia mỗi page cho số process đang map nó, gọi là mapcount.
- Page có mapcount dưới 2 tính là private.
- Page tính là dirty khi bit Dirty trong PTE của process này bật, hoặc khi kernel đã đánh dấu chính page là dirty, một cờ trên page chung cho mọi process.

Áp vào ba thời điểm:

- **(a), chỉ có A.** 256 page × 4 KiB = 1024 KiB, mapcount 1, nên `Private_Dirty` là 1024 dù mapping là `MAP_SHARED`. Tài liệu kernel nói thẳng điều này: *"even a page which is part of a MAP_SHARED mapping, but has only a single pte mapped, i.e. is currently used by only one process, is accounted as private and not as shared"* ([proc.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/proc.rst#L483-L496)).
- **(b), B đọc 128 page đầu.** 128 page đó có mapcount 2. `Pss` của A là 128 × 4 / 2 + 128 × 4 = 768 KiB, chia thành `Shared_Dirty` 512 và `Private_Dirty` 512. B có `Rss` 512 và `Pss` 256. PTE của B sạch vì B chỉ đọc. Page vẫn tính vào `Shared_Dirty`, vì lần ghi của A đã đánh dấu page dirty: page fault do lệnh ghi của A đi qua [`do_shared_fault()`, rồi `fault_dirty_shared_page()` gọi `folio_mark_dirty()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L2988-L2996) (đường đi của page fault ở mục 2.3).
- **(c), B đọc hết.** Mọi page có mapcount 2, nên `Pss` của mỗi bên là 512 KiB. Cộng `Pss` của hai process ra đúng 1024 KiB RAM thật. Cộng `Rss` thì ra 2048 KiB, gấp đôi (mục 6 của [paging.md](../../../../memory/paging/paging.md)).

### 2.2. File shmem của bốn API

Bốn API ở mục 1 đều tạo một file của shmem. Chúng chỉ khác nhau ở mount chứa file và ở chỗ file có tên hay không:

<div align="center">

| API | Hàm tạo file trong kernel | Mount | Tên trong `/proc/<pid>/maps` |
|:---|:---|:---|:---|
| `mmap(MAP_SHARED \| MAP_ANONYMOUS)` | [`shmem_zero_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4867-L4885) | Mount nội bộ `shm_mnt` | `/dev/zero (deleted)` |
| `shm_open()` | `open()` một file thường | tmpfs ở `/dev/shm` | `/dev/shm/<tên>` |
| `memfd_create()` | [`shmem_file_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L357) | Mount nội bộ `shm_mnt` | `/memfd:<tên> (deleted)` |
| `shmget()` rồi `shmat()` | [`shmem_kernel_file_setup()` trong `newseg()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L763) | Mount nội bộ `shm_mnt` | `/SYSV<key 8 chữ số hex> (deleted)` |

</div>

Mount nội bộ `shm_mnt` là một instance của tmpfs mà kernel tự mount lúc khởi động, trong [`shmem_init()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4612-L4636). Nó không gắn vào cây thư mục nào, nên file trên đó không có đường dẫn. Tài liệu tmpfs viết: *"There is always a kernel internal mount which you will not see at all. This is used for shared anonymous mappings and SYSV shared memory."* ([tmpfs.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst#L45-L46)). memfd cũng nằm trên mount này, vì [`shmem_file_setup()` và `shmem_kernel_file_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4832-L4846) đều gọi `__shmem_file_setup(shm_mnt, ...)`.

Chương trình dưới đây tạo năm mapping 4096 byte trong cùng một process: bốn kiểu trong bảng, và một file thường trong `/tmp` để so sánh. Với mỗi mapping, nó in cột quyền, thiết bị, inode và tên trong `/proc/self/maps`:

<details>
<summary>Code</summary>

```cpp
// Five kinds of shared mapping and the file behind each, as /proc/self/maps
// shows it (perms, dev, inode, name), with fstat() of the fds for comparison.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra kinds.cpp -o /tmp/kinds && /tmp/kinds
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

const size_t size = 4096;

// print perms, dev, inode and name of the maps entry that starts at addr
void show(const char* kind, void* addr, const char* extra) {
    char line[512], start[32], perms[8], dev[16], name[256] = "";
    unsigned long ino;
    snprintf(start, sizeof start, "%lx-", (unsigned long)addr);
    FILE* f = fopen("/proc/self/maps", "r");
    while (fgets(line, sizeof line, f))
        if (strncmp(line, start, strlen(start)) == 0) {
            sscanf(line, "%*s %7s %*s %15s %lu %255[^\n]", perms, dev, &ino, name);
            printf("%-9s %s %s %-6lu %s%s\n", kind, perms, dev, ino, name, extra);
        }
    fclose(f);
}

// st_dev (in the maps format) and st_ino from fstat() of an fd or stat() of a path
void print_stat(const char* what, const struct stat& st) {
    printf("%-18s st_dev %02x:%02x st_ino %lu\n", what,
           major(st.st_dev), minor(st.st_dev), (unsigned long)st.st_ino);
}
void stat_fd(const char* what, int fd) { struct stat st; fstat(fd, &st); print_stat(what, st); }
void stat_path(const char* what, const char* path) { struct stat st; stat(path, &st); print_stat(what, st); }

void* map_fd(int fd) {
    if (ftruncate(fd, size) != 0) return nullptr;
    return mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
}

int main() {
    void* anon = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int shm_fd = shm_open("/mapping_kinds", O_CREAT | O_EXCL | O_RDWR, 0600);
    void* shm = map_fd(shm_fd);
    int mem_fd = memfd_create("mapping_kinds", MFD_CLOEXEC);
    void* mem = map_fd(mem_fd);
    int shmid = shmget(0x5f4d0101, size, IPC_CREAT | IPC_EXCL | 0600);
    void* sysv = shmat(shmid, nullptr, 0);
    int file_fd = open("/tmp/mapping_kinds_file", O_CREAT | O_EXCL | O_RDWR, 0600);
    void* file = map_fd(file_fd);

    char id[32];
    snprintf(id, sizeof id, "  shmid %d", shmid);
    printf("kind      perm dev   inode  name\n");
    show("anonymous", anon, "");
    show("shm_open", shm, "");
    show("memfd", mem, "");
    show("sysv", sysv, id);
    show("file", file, "");
    stat_fd("fstat shm_open fd", shm_fd);
    stat_fd("fstat memfd fd", mem_fd);
    stat_fd("fstat file fd", file_fd);
    stat_path("stat /dev/shm", "/dev/shm");
    stat_path("stat /tmp", "/tmp");

    munmap(anon, size);
    munmap(shm, size);
    munmap(mem, size);
    munmap(file, size);
    shmdt(sysv);
    close(shm_fd);
    close(mem_fd);
    close(file_fd);
    shm_unlink("/mapping_kinds");
    shmctl(shmid, IPC_RMID, nullptr);
    unlink("/tmp/mapping_kinds_file");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra kinds.cpp -o /tmp/kinds && /tmp/kinds
# -> kind      perm dev   inode  name
# -> anonymous rw-s 00:01 11372  /dev/zero (deleted)
# -> shm_open  rw-s 00:1d 4625   /dev/shm/mapping_kinds
# -> memfd     rw-s 00:01 11373  /memfd:mapping_kinds (deleted)
# -> sysv      rw-s 00:01 45     /SYSV5f4d0101 (deleted)  shmid 45
# -> file      rw-s 00:1c 490974 /tmp/mapping_kinds_file
# -> fstat shm_open fd  st_dev 00:1d st_ino 4625
# -> fstat memfd fd     st_dev 00:01 st_ino 11373
# -> fstat file fd      st_dev 00:1c st_ino 490974
# -> stat /dev/shm      st_dev 00:1d st_ino 1
# -> stat /tmp          st_dev 00:1c st_ino 928
findmnt -no MAJ:MIN,FSTYPE,TARGET -T /dev/shm
# ->   0:29  tmpfs  /dev/shm
```

</details>

- **Thiết bị.** Mapping ẩn danh, memfd và đoạn SysV cùng nằm trên thiết bị `00:01`, tức mount nội bộ. Object của `shm_open()` nằm trên `00:1d`, cùng thiết bị với chính thư mục `/dev/shm`. `findmnt` in số đó ở dạng thập phân là `0:29`, tức `0x1d`. File trong `/tmp` nằm trên filesystem gốc của máy đo (`00:1c`).
- **Tên.** File trên mount nội bộ được tạo mà không có tên trong thư mục nào: [`__shmem_file_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4786-L4824) gọi `clear_nlink()` với comment *"It is unlinked"*. Khi in đường dẫn của file loại này, kernel gọi `simple_dname()`, hàm luôn thêm `/` ở đầu và ` (deleted)` ở cuối ([`fs/d_path.c`](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c#L316-L324)). Vì vậy ` (deleted)` ở ba dòng này không có nghĩa là object đã bị xóa. Phần còn lại của tên do hàm tạo file đặt: `dev/zero` trong [`shmem_zero_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4867-L4885), tiền tố `memfd:` trong [`memfd_create()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L265-L267), và `SYSV` ghép với key 8 chữ số hex trong [`newseg()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L738).
- **Inode.** Inode của đoạn SysV đúng bằng shmid, 45. Kernel cố ý gán như vậy, comment trong [`newseg()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L789-L793) ghi: *"shmid gets reported as "inode#" in /proc/pid/maps. proc-ps tools use this."* Gặp dòng `/SYSV...` trong maps của một process, cột inode chính là shmid để tra bằng `ipcs -m`.
- **Quyền.** Cả năm dòng đều là `rw-s`. Chữ `s` đến từ cờ `VM_MAYSHARE` của mapping, tức có `MAP_SHARED` ([`show_vma_header_prefix()`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L254)), dù file nằm ở đâu.

File thường cũng map được với `MAP_SHARED`, và hai process cũng dùng chung page cache của file đó (mục 3.5). Khác biệt là page bị ghi sẽ được ghi xuống đĩa.

Với cờ `MAP_HUGETLB`, `SHM_HUGETLB` hay `MFD_HUGETLB`, ba API tương ứng gọi `hugetlb_file_setup()` thay cho hàm của shmem, nên file nằm trên hugetlbfs ([`mmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1413-L1430), [`shm.c`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L739-L754), [`memfd.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L351-L357)). Page của file đó là huge page lấy từ pool đặt trước qua `/proc/sys/vm/nr_hugepages` ([hugetlbpage.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/hugetlbpage.rst#L79-L83)), nên giới hạn của tmpfs và các con số ở mục 2.3, 2.4 không áp dụng cho nó (huge page ở mục 3.4 của [paging.md](../../../../memory/paging/paging.md)).

### 2.3. Thời điểm cấp page

`ftruncate()` chỉ đặt kích thước object, không cấp page nào. RAM được cấp ở page fault đầu tiên chạm vào từng page, như với `malloc` (mục 4 của [paging.md](../../../../memory/paging/paging.md)). Shared memory khác ở hai điểm. Đọc một page chưa có cũng làm kernel cấp RAM. Và một page fault do lệnh đọc có thể map tới 16 page cùng lúc. Từ đây, note gọi page fault do lệnh đọc là fault đọc, do lệnh ghi là fault ghi.

Hình dưới là đường đi trong kernel 6.8 khi process chạm một page chưa có PTE, trong vùng `MAP_SHARED` của shmem:

<p align="center">
  <img src="images/fault_paths.svg" alt="Các nhánh của page fault trên vùng shared memory: fault-around khi đọc, cấp page, SIGBUS khi quá kích thước hay tmpfs đầy">
</p>

Năm quy tắc trong hình, theo source:

1. **Đọc hay ghi.** [`do_fault()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4887-L4892) chia page fault làm ba nhánh. Fault đọc đi tới `do_read_fault()`. Fault ghi trên mapping private đi tới `do_cow_fault()`. Fault ghi trên mapping shared đi tới `do_shared_fault()`.
2. **Fault-around khi đọc.** [`do_read_fault()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4738-L4768) thử `->map_pages()` trước, comment ghi: *"Let's call ->map_pages() first and use ->fault() as fallback if page by the offset is not ready to be mapped"*. Với shmem, `map_pages` là `filemap_map_pages()` ([`shmem_vm_ops`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4566-L4582)). Hàm này map mọi page **đã có** trong page cache nằm trong một cửa sổ quanh địa chỉ gây fault. Cửa sổ rộng [`fault_around_pages`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4633-L4634) = 65536 >> `PAGE_SHIFT` page. Với page 4 KiB, `PAGE_SHIFT` là 12, nên cửa sổ là 16 page, tức 64 KiB. Nó bắt đầu ở địa chỉ ảo là bội của 64 KiB và không vượt ra ngoài mapping ([`do_fault_around()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4680-L4718)). Page ở chính địa chỉ gây fault đã được map thì fault xong ở đây.
3. **Ghi thì không có fault-around.** [`do_shared_fault()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4808-L4849) gọi thẳng `->fault()`, mỗi lần map đúng một page, rồi đánh dấu page đó dirty.
4. **Cấp page.** [`shmem_fault()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L2209-L2236) gọi `shmem_get_folio_gfp()` với chế độ `SGP_CACHE`, mà comment định nghĩa là *"don't exceed i_size, may allocate page"* ([`shmem_fs.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/shmem_fs.h#L131-L137)). Page chưa có trong page cache thì được cấp mới, tính vào memory cgroup của process gây page fault, rồi thêm vào page cache ([`shmem_alloc_and_add_folio()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1677)). Page mới được xóa về 0 trước khi map ([`clear_highpage()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L2098-L2105)). Fault đọc cũng đi đúng đường này. Vùng anonymous private thì khác: fault đọc chỉ map zero page, một page toàn số 0 dùng chung, nên không tốn RAM ([`do_anonymous_page()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4242-L4268)).
5. **Quyền của PTE.** Với shmem, PTE mà fault đọc dựng ra đã cho ghi, nên lần ghi sau vào page đó không gây page fault. [`set_pte_range()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4518-L4536) dựng PTE từ quyền của mapping, `vma->vm_page_prot`, và chỉ fault ghi mới làm PTE dirty. Với filesystem có ghi xuống đĩa, [`vma_set_page_prot()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L90-L102) bỏ quyền ghi khỏi `vm_page_prot`, để lần ghi đầu tiên vào mỗi page vẫn gây page fault và kernel biết page nào cần ghi ra đĩa. shmem không ghi xuống đĩa: [`vma_wants_writenotify()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1519-L1548) trả false, vì backing device của shmem, [`noop_backing_dev_info`](https://github.com/torvalds/linux/blob/v6.8/fs/super.c#L354), không có cờ [`BDI_CAP_WRITEBACK`](https://github.com/torvalds/linux/blob/v6.8/include/linux/backing-dev.h#L147-L150).

Chương trình dưới đây tạo object `/faults_demo` 64 MiB, tức 16384 page, bằng `ftruncate()`. Có năm bước, mỗi bước chạy trong một process con mới. Bốn bước đầu tự `mmap()` object. A đọc hết object vừa tạo. B đọc hết rồi ghi hết. C chỉ ghi hết. D đọc một page trong mỗi 16 page. E đọc rồi ghi một vùng anonymous private 64 MiB để so sánh. Mỗi bước đếm page fault bằng `ru_minflt` của `getrusage()` quanh đúng vòng lặp chạm page. Sau mỗi bước, chương trình in `st_blocks` của object, tức số khối 512 byte đã cấp, và `Rss` của mapping. Mọi mapping của object bắt đầu ở địa chỉ chia hết cho 64 KiB, để mỗi cửa sổ fault-around trùng với 16 page liền nhau của object. Bắt đầu ở địa chỉ khác thì cửa sổ đầu tiên bị đầu mapping cắt ngắn, nên số fault và `Rss` lệch khỏi các con số tròn dưới đây.

<details>
<summary>Code</summary>

```cpp
// Shows that shm pages get RAM at the first page fault, that a read fault on
// pages already in the page cache maps 16 pages (fault-around), and that a
// write fault maps one page. Each step is a fresh child with its own mmap.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fault_count.cpp -o /tmp/fault_count && /tmp/fault_count
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

const size_t page = 4096, pages = 16384, len = pages * page;  // 64 MiB
int fd;

long minflt() {
  rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_minflt;
}

// Rss of the mapping that starts at p, from /proc/self/smaps
long rss_kib(char* p) {
  char line[256], want[32];
  int n = snprintf(want, sizeof want, "%lx-", (unsigned long)p);
  long kib = -1;
  bool found = false;
  FILE* f = fopen("/proc/self/smaps", "r");
  while (fgets(line, sizeof line, f)) {
    if (!found) found = strncmp(line, want, n) == 0;
    else if (sscanf(line, "Rss: %ld kB", &kib) == 1) break;
  }
  fclose(f);
  return kib;
}

// Loads or stores one byte in every step-th page; returns the minor faults
long touch(char* p, size_t step, bool write) {
  long before = minflt();
  for (size_t i = 0; i < pages; i += step) {
    volatile char* b = p + i * page;
    if (write) *b = 1;
    else (void)*b;
  }
  return minflt() - before;
}

void report(const char* what, long faults, char* p) {
  struct stat st;
  fstat(fd, &st);
  printf("%-14s %5ld faults, st_blocks %6ld (%5ld KiB), Rss %5ld KiB\n", what,
         faults, (long)st.st_blocks, (long)st.st_blocks / 2, rss_kib(p));
}

// mmap the whole object at an address aligned to 64 KiB: reserve 64 KiB
// more than needed, then map the object over the aligned part
char* map_obj() {
  const size_t align = 65536;
  char* area = (char*)mmap(nullptr, len + align, PROT_NONE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  char* p = (char*)(((unsigned long)area + align - 1) & ~(align - 1));
  return (char*)mmap(p, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                     fd, 0);
}

template <class step_fn> void in_child(step_fn step) {
  if (fork() == 0) {
    step();
    _exit(0);
  }
  wait(nullptr);
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  fd = shm_open("/faults_demo", O_CREAT | O_EXCL | O_RDWR, 0600);
  int r = ftruncate(fd, len);
  struct stat st;
  fstat(fd, &st);
  printf("ftruncate 64 MiB = %d, st_blocks %ld (%ld KiB)\n", r,
         (long)st.st_blocks, (long)st.st_blocks / 2);

  in_child([] {
    char* p = map_obj();
    report("A read all:", touch(p, 1, false), p);
  });
  in_child([] {
    char* p = map_obj();
    printf("B start %% 64 KiB = %lu\n", (unsigned long)p % 65536);
    report("B read all:", touch(p, 1, false), p);
    report("B write all:", touch(p, 1, true), p);
  });
  in_child([] {
    char* p = map_obj();
    report("C write all:", touch(p, 1, true), p);
  });
  in_child([] {
    char* p = map_obj();
    printf("D start %% 64 KiB = %lu\n", (unsigned long)p % 65536);
    report("D read 1/16:", touch(p, 16, false), p);
  });
  in_child([] {
    char* p = (char*)mmap(nullptr, len, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    long r = touch(p, 1, false);
    printf("E anon read all:  %5ld faults, Rss %5ld KiB\n", r, rss_kib(p));
    long w = touch(p, 1, true);
    printf("E anon write all: %5ld faults, Rss %5ld KiB\n", w, rss_kib(p));
  });

  close(fd);
  shm_unlink("/faults_demo");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fault_count.cpp -o /tmp/fault_count && /tmp/fault_count
# -> ftruncate 64 MiB = 0, st_blocks 0 (0 KiB)
# -> A read all:    16384 faults, st_blocks 131072 (65536 KiB), Rss 65536 KiB
# -> B start % 64 KiB = 0
# -> B read all:     1024 faults, st_blocks 131072 (65536 KiB), Rss 65536 KiB
# -> B write all:       0 faults, st_blocks 131072 (65536 KiB), Rss 65536 KiB
# -> C write all:   16384 faults, st_blocks 131072 (65536 KiB), Rss 65536 KiB
# -> D start % 64 KiB = 0
# -> D read 1/16:    1024 faults, st_blocks 131072 (65536 KiB), Rss 65536 KiB
# -> E anon read all:  16384 faults, Rss     0 KiB
# -> E anon write all: 16384 faults, Rss 65536 KiB
```

</details>

- **`ftruncate`.** Object 64 MiB có `st_blocks` 0, tức chưa tốn byte RAM nào.
- **A đọc hết.** 16384 fault, mỗi page một fault. Fault-around không giúp được, vì page cache còn trống, mà `filemap_map_pages()` chỉ map page đã có. Mỗi fault rơi vào `shmem_fault()` và cấp một page. `st_blocks` lên 131072 khối 512 byte, tức 64 MiB. Mỗi page cộng 8 khối vào `i_blocks` ([`inode->i_blocks += bytes >> 9`](https://github.com/torvalds/linux/blob/v6.8/fs/stat.c#L802-L804)). A chỉ đọc mà object đã tốn đủ 64 MiB RAM.
- **B đọc hết.** 1024 fault, đúng 16384 / 16. Mỗi fault map cả cửa sổ 16 page đã có sẵn trong page cache. `st_blocks` không đổi vì không cấp page mới.
- **B ghi hết, sau khi đã đọc.** 0 fault. PTE mà fault-around dựng đã cho ghi (quy tắc 5). Khi B ghi, CPU tự bật bit Dirty của PTE (mục 3.3 của [paging.md](../../../../memory/paging/paging.md)) mà không cần kernel.
- **C ghi hết, không đọc trước.** 16384 fault. Fault ghi đi qua `do_shared_fault()`, không có fault-around.
- **D đọc một page trong mỗi 16 page.** 1024 lần đọc, 1024 fault, nhưng `Rss` vẫn là 65536 KiB. Fault-around đã map luôn 15 page mà D không hề chạm.
- **E, vùng anonymous private.** Đọc hết tốn 16384 fault mà `Rss` vẫn 0, vì mọi PTE trỏ vào zero page, và smaps không đếm zero page ([`vm_normal_page()`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L594-L595) trả `NULL` cho nó). Ghi hết thì mỗi page một fault và `Rss` lên 64 MiB.

Chạy cả chương trình năm lần đều ra đúng các con số trên, vì chúng chỉ phụ thuộc số page và cách căn địa chỉ. Các con số này tính với page 4 KiB. Mount tmpfs với `huge=always`, hay đặt `shmem_enabled` là `always` cho mount nội bộ, thì kernel thử cấp huge page mỗi khi cần page mới, và số fault không còn là một fault cho mỗi page 4 KiB ([transhuge.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/transhuge.rst#L297-L334)).

> Đọc một object shared memory vừa tạo cũng tốn RAM, khác với đọc vùng `malloc` chưa ghi. Một process chỉ quét qua object lớn mà bên kia chưa ghi gì vẫn làm object chiếm đủ RAM.

### 2.4. Kích thước object và SIGBUS

Lỗi trong vùng shared memory tới dưới dạng `SIGBUS`, không phải mã lỗi. Có hai nguồn: chạm một page nằm ngoài kích thước object, và tmpfs hết chỗ đúng lúc cần cấp page.

1. **Ngoài kích thước object.** [`shmem_get_folio_gfp()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1972-L1974) trả `-EINVAL` khi offset đầu page lớn hơn hay bằng kích thước object (`i_size`). [`vmf_error()`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3585-L3592) đổi mọi mã lỗi thành `VM_FAULT_SIGBUS`, trừ `ENOMEM` thành OOM và `EHWPOISON` thành lỗi phần cứng. Trên x86, kernel gửi `SIGBUS` với `si_code` là `BUS_ADRERR` và `si_addr` là địa chỉ gây fault ([`do_sigbus()`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L930-L967)). Phép kiểm tính theo page, nên page chứa byte cuối của object vẫn map được. Phần sau byte cuối trong page đó đọc ra 0, và không được tính là dữ liệu của file ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#notes)).
2. **tmpfs hết chỗ.** [`shmem_inode_acct_blocks()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L210-L240) trả `-ENOSPC` khi số page đã dùng sẽ vượt giới hạn `max_blocks` của mount. Lỗi này cũng qua `vmf_error()` và thành `SIGBUS`. `ftruncate()` không kiểm giới hạn này, vì nó chưa cấp page nào.

Chương trình dưới đây chạy trong một mount namespace riêng (`unshare -Urm`), với `/dev/shm` là một tmpfs mới chỉ rộng 1 MiB, tức 256 page. Handler của `SIGBUS` ghi lại `si_code` và `si_addr`, rồi nhảy về bằng `siglongjmp()` để chương trình chạy tiếp sau mỗi signal:

<details>
<summary>Code</summary>

```cpp
// Shows when an access to a shm mapping raises SIGBUS: in a page past the end
// of the object, and when the tmpfs has no free page left; then the same
// shortage seen through pwrite, posix_fallocate, and a memfd that has no limit.
// Run it on a private 1 MiB /dev/shm. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra sigbus.cpp -o /tmp/sigbus
//   unshare -Urm sh -c 'mount -t tmpfs -o size=1M tmpfs /dev/shm && /tmp/sigbus'
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

const size_t page = 4096;
sigjmp_buf env;
int bus_code;
char* bus_addr;

void on_bus(int, siginfo_t* si, void*) {
  bus_code = si->si_code;
  bus_addr = (char*)si->si_addr;
  siglongjmp(env, 1);
}

const char* code_name(int c) {
  switch (c) {
    case BUS_ADRALN: return "BUS_ADRALN";
    case BUS_ADRERR: return "BUS_ADRERR";
    case BUS_OBJERR: return "BUS_OBJERR";
  }
  return "?";
}

const char* err_name(int e) { return e ? strerrorname_np(e) : "0"; }

// Loads (value != nullptr) or stores one byte at p; true if SIGBUS came
bool bus(char* p, int* value) {
  if (sigsetjmp(env, 1)) return true;
  if (value) *value = *(volatile char*)p;
  else *(volatile char*)p = 'x';
  return false;
}

// Prints the outcome of one access, with addresses relative to base
void outcome(const char* what, bool sig, char* base) {
  if (sig)
    printf("  %s: SIGBUS %s, si_addr = start + %ld\n", what,
           code_name(bus_code), (long)(bus_addr - base));
  else
    printf("  %s: no signal\n", what);
}

// Stores one byte into each page in order; returns the pages stored
size_t store_pages(char* p, size_t pages) {
  size_t i = 0;
  while (i < pages && !bus(p + i * page, nullptr)) i++;
  return i;
}

long blocks(int fd) {
  struct stat st;
  fstat(fd, &st);
  return st.st_blocks;
}

long shm_free_kib() {
  struct statvfs sv;
  statvfs("/dev/shm", &sv);
  return sv.f_bfree * sv.f_frsize / 1024;
}

int main() {
  struct sigaction sa = {};
  sa.sa_sigaction = on_bus;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGBUS, &sa, nullptr);

  printf("1. object 4196 bytes, mapping 12288 bytes\n");
  int fd = shm_open("/faults_tail", O_CREAT | O_EXCL | O_RDWR, 0600);
  int r = ftruncate(fd, page + 100);
  char* p = (char*)mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE, MAP_SHARED,
                        fd, 0);
  int v = -1;
  bool sig = bus(p + 4196, &v);
  printf("  ftruncate = %d; load +4196: value %d, %s\n", r, v,
         sig ? "SIGBUS" : "no signal");
  outcome("store +4196", bus(p + 4196, nullptr), p);
  char c;
  printf("  pread 1 byte at 4196: %zd bytes read\n", pread(fd, &c, 1, 4196));
  outcome("load +8192", bus(p + 8192, &v), p);
  munmap(p, 3 * page);
  close(fd);
  shm_unlink("/faults_tail");

  printf("2. object 4 MiB on the 1 MiB tmpfs (free %ld KiB)\n", shm_free_kib());
  fd = shm_open("/faults_full", O_CREAT | O_EXCL | O_RDWR, 0600);
  r = ftruncate(fd, 4 << 20);
  printf("  ftruncate = %d, st_blocks %ld\n", r, blocks(fd));
  p = (char*)mmap(nullptr, 4 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  size_t n = store_pages(p, 1024);
  char what[32];
  snprintf(what, sizeof what, "%zu pages stored; page %zu", n, n);
  outcome(what, n < 1024, p);
  printf("  st_blocks %ld (%ld KiB), tmpfs free %ld KiB\n", blocks(fd),
         blocks(fd) / 2, shm_free_kib());

  printf("3. same full tmpfs, system call\n");
  char buf[page] = {};
  ssize_t w = pwrite(fd, buf, page, 2 << 20);
  printf("  pwrite 4096 bytes at 2 MiB = %zd %s\n", w, err_name(errno));
  munmap(p, 4 << 20);
  close(fd);
  shm_unlink("/faults_full");

  printf("4. empty tmpfs (free %ld KiB), posix_fallocate\n", shm_free_kib());
  fd = shm_open("/faults_alloc", O_CREAT | O_EXCL | O_RDWR, 0600);
  r = posix_fallocate(fd, 0, 4 << 20);
  printf("  4 MiB   = %s, st_blocks %ld\n", err_name(r), blocks(fd));
  r = posix_fallocate(fd, 0, 512 << 10);
  printf("  512 KiB = %s, st_blocks %ld (%ld KiB)\n", err_name(r), blocks(fd),
         blocks(fd) / 2);
  int fd2 = shm_open("/faults_alloc2", O_CREAT | O_EXCL | O_RDWR, 0600);
  r = posix_fallocate(fd2, 0, 1 << 20);
  printf("  1 MiB on a 2nd object = %s, st_blocks %ld, tmpfs free %ld KiB\n",
         err_name(r), blocks(fd2), shm_free_kib());
  shm_unlink("/faults_alloc");
  shm_unlink("/faults_alloc2");

  printf("5. memfd 4 MiB in the same namespace\n");
  int mfd = memfd_create("faults_big", 0);
  r = ftruncate(mfd, 4 << 20);
  p = (char*)mmap(nullptr, 4 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
  n = store_pages(p, 1024);
  printf("  ftruncate = %d, stores done: %zu pages, st_blocks %ld (%ld KiB)\n",
         r, n, blocks(mfd), blocks(mfd) / 2);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra sigbus.cpp -o /tmp/sigbus
unshare -Urm sh -c 'mount -t tmpfs -o size=1M tmpfs /dev/shm && /tmp/sigbus'
# -> 1. object 4196 bytes, mapping 12288 bytes
# ->   ftruncate = 0; load +4196: value 0, no signal
# ->   store +4196: no signal
# ->   pread 1 byte at 4196: 0 bytes read
# ->   load +8192: SIGBUS BUS_ADRERR, si_addr = start + 8192
# -> 2. object 4 MiB on the 1 MiB tmpfs (free 1024 KiB)
# ->   ftruncate = 0, st_blocks 0
# ->   256 pages stored; page 256: SIGBUS BUS_ADRERR, si_addr = start + 1048576
# ->   st_blocks 2048 (1024 KiB), tmpfs free 0 KiB
# -> 3. same full tmpfs, system call
# ->   pwrite 4096 bytes at 2 MiB = -1 ENOSPC
# -> 4. empty tmpfs (free 1024 KiB), posix_fallocate
# ->   4 MiB   = ENOSPC, st_blocks 0
# ->   512 KiB = 0, st_blocks 1024 (512 KiB)
# ->   1 MiB on a 2nd object = ENOSPC, st_blocks 0, tmpfs free 512 KiB
# -> 5. memfd 4 MiB in the same namespace
# ->   ftruncate = 0, stores done: 1024 pages, st_blocks 8192 (4096 KiB)
```

</details>

- **Phần 1, ngoài kích thước.** Object 4196 byte gồm page 0 và 100 byte đầu của page 1. Offset 4196 nằm trong page 1, và page 1 bắt đầu ở 4096, nhỏ hơn 4196, nên page được cấp. Đọc ra 0, ghi không lỗi. Nhưng byte đó không thuộc object: `pread()` ở offset 4196 trả 0 byte, vì đường đọc dừng ở kích thước file ([`shmem_file_read_iter()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L2777-L2786)). Offset 8192 thuộc page 2, bắt đầu từ 8192, không nhỏ hơn 4196, nên nhận `SIGBUS` với `BUS_ADRERR` và đúng địa chỉ gây fault.
- **Phần 2, tmpfs đầy.** `ftruncate()` 4 MiB trên tmpfs 1 MiB vẫn thành công, `st_blocks` là 0. 256 lần ghi đầu cấp hết 256 page của tmpfs. Lần ghi vào page 256, offset 1048576, nhận `SIGBUS`. Lúc đó `st_blocks` là 2048, tức đúng 1 MiB, và tmpfs còn 0 KiB.
- **Phần 3, cùng tình trạng qua system call.** `pwrite()` trả -1 với `ENOSPC`. Lệnh ghi bộ nhớ không có giá trị trả về để mang mã lỗi, nên ở phần 2 kernel chỉ còn cách gửi signal.
- **Phần 4, `posix_fallocate()`.** Hàm này cấp page ngay khi gọi, nên lỗi tới ngay lúc gọi, dưới dạng giá trị trả về. glibc gọi system call `fallocate` và trả thẳng mã lỗi, không đặt `errno` ([`posix_fallocate.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/posix_fallocate.c#L27-L35)). 4 MiB lớn hơn cả tmpfs, nên `shmem_fallocate()` từ chối trước khi cấp gì ([dòng 3115-3119](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L3115-L3119)). 512 KiB thì thành công, `st_blocks` 1024. Lúc đó tmpfs còn 1024 - 512 = 512 KiB, tức 512 / 4 = 128 page, nên 1 MiB trên object thứ hai không đủ chỗ. Vòng lặp của `shmem_fallocate()` cấp từng page một ([dòng 3139-3162](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L3139-L3162)), nên theo source nó cấp được 128 page rồi gặp `ENOSPC`. Khi lỗi, nó trả lại các page vừa cấp bằng `shmem_undo_range()`, nên `st_blocks` về 0 và tmpfs vẫn còn đúng 512 KiB.
- **Phần 5, memfd.** memfd 4 MiB trong cùng namespace ghi đủ 1024 page mà không có signal nào. memfd nằm trên mount nội bộ, và mount này không có giới hạn. [`shmem_fill_super()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4303-L4324) chỉ đặt giới hạn mặc định, một nửa RAM, cho mount không phải `SB_KERNMOUNT`. Comment ở đó ghi *"but the internal instance is left unlimited"*.

> Muốn biết trước là đủ chỗ thì gọi `posix_fallocate()` ngay sau `ftruncate()`. PostgreSQL làm đúng như vậy với các object nó tạo trong `/dev/shm` (mục 7.2). memfd không chịu giới hạn của tmpfs, nhưng vẫn chịu giới hạn RAM của memory cgroup (mục 5.3).

## 3. Các cách tạo

Bốn cách đầu dưới đây cho cùng một cơ chế ở mục 2. Dòng cuối, file thường với `MAP_SHARED`, để so sánh. Các cách khác nhau ở bốn điểm mà người dùng phải chọn: hai process tìm thấy vùng nhớ qua đâu, tên nằm ở đâu, vùng nhớ còn tới khi nào, và đổi kích thước được không:

<div align="center">

| Cách | Hai bên gặp nhau qua | Tên nằm ở | Vùng nhớ còn tới khi | Đổi kích thước |
|:---|:---|:---|:---|:---|
| `mmap(MAP_SHARED \| MAP_ANONYMOUS)` | Thừa hưởng qua `fork()` | Không có tên | Mapping cuối cùng bị gỡ | Không, cố định lúc `mmap()` |
| `shm_open()` | Tên dạng `/tên` | `/dev/shm` | Đã `shm_unlink()`, và fd, mapping cuối cùng đã đóng | `ftruncate()` |
| `memfd_create()` | fd thừa hưởng, hoặc gửi qua Unix socket | Không có tên | fd và mapping cuối cùng đã đóng | `ftruncate()`, trừ khi đã seal (mục 6.2) |
| `shmget()` | Key, một số nguyên | Bảng IPC của kernel | Đã `IPC_RMID`, và process cuối cùng đã `shmdt()` | Không |
| File thường với `MAP_SHARED` | Đường dẫn | Filesystem trên đĩa | Dữ liệu còn trên đĩa | `ftruncate()` |

</div>

Cột "Vùng nhớ còn tới khi" quyết định chuyện dọn dẹp sau crash (mục 5.1). Cột "Hai bên gặp nhau qua" quyết định ai khác mở được vùng nhớ (mục 6.1).

Chỗ hai bên gặp nhau còn phụ thuộc namespace (chưa có note riêng, sẽ viết ở `os/linux/namespace/`). Key của SysV chỉ có nghĩa trong một IPC namespace: *"Objects created in an IPC namespace are visible to all other processes that are members of that namespace, but are not visible to processes in other IPC namespaces"* ([ipc_namespaces(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/ipc_namespaces.7.html#description)). `/dev/shm` là một mount, nên process ở mount namespace khác có thể thấy một tmpfs khác ở cùng đường dẫn ([mount_namespaces(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/mount_namespaces.7.html#description)), như lab ở mục 2.4 tự mount `/dev/shm` của riêng nó. Vì vậy hai container có namespace riêng không gặp nhau qua key hay tên. Còn fd nhận qua `SCM_RIGHTS` thì trỏ thẳng tới object, không qua key hay tên nào (mục 3.4).

### 3.1. `MAP_SHARED | MAP_ANONYMOUS` trước `fork()`

Đây là cách gọn nhất khi các process là cha con. Cha `mmap()` trước rồi mới `fork()`. Con thừa hưởng mapping ở cùng địa chỉ ảo, trỏ tới cùng object (mục 3.3 của [process_shared_mutex.md](../../../mutex/types/process_shared_mutex/process_shared_mutex.md)). Không có tên nên không process lạ nào mở được. Đổi lại, `execve()` bỏ toàn bộ bộ nhớ cũ (mục 3.2 của [process.md](../../process.md)), nên chương trình mới mà con chạy không còn vùng nhớ này. Vùng nhớ chính của PostgreSQL là loại này (mục 7.2).

Đừng dùng `MAP_PRIVATE` ở đây. Sau `fork()`, mapping private là copy-on-write, nên lần ghi đầu tiên tách page ra hai bản và hai process ghi vào hai chỗ khác nhau (mục 3.1 của [process.md](../../process.md)).

### 3.2. POSIX `shm_open()`

`shm_open()` không phải system call. Trong glibc 2.35, nó ghép `/dev/shm/` với tên, thêm cờ `O_NOFOLLOW | O_CLOEXEC`, rồi gọi `open()` ([`rt/shm_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c#L28-L40)). `shm_unlink()` là `unlink()` của cùng đường dẫn ([`rt/shm_unlink.c`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_unlink.c#L27-L39)). Object là một file thường trên tmpfs ở `/dev/shm`, nên `ls`, `stat` và `rm` dùng được với nó. Từ glibc 2.34, hai hàm này nằm trong libc, không cần link `-lrt` ([`versioned_symbol (libc, __shm_open, shm_open, GLIBC_2_34)`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c#L49-L53)). Named semaphore của `sem_open()` cũng là file trong `/dev/shm`, với tiền tố `sem.` ([`sem_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L49-L54)).

Quy tắc đặt tên nằm trong [`__shm_get_name()`](https://github.com/bminor/glibc/blob/glibc-2.35/posix/shm-directory.c#L27-L44). Mọi dấu `/` ở đầu tên bị bỏ đi. Phần còn lại rỗng, chứa `/`, hay không vừa bộ đệm thì `shm_open()` trả `EINVAL`. Bộ đệm dài `sizeof("/dev/shm/") + 4 + NAME_MAX` = 10 + 4 + 255 = 269 byte, trong đó 4 byte dành cho tiền tố `sem.` ([`shm-directory.h`](https://github.com/bminor/glibc/blob/glibc-2.35/include/shm-directory.h#L26-L33)). POSIX chỉ hứa tên dạng `/tên`. Tên không có `/` ở đầu thì kết quả do implementation quyết định ([POSIX `shm_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_open.html#tag_16_533_03)).

Chương trình dưới đây thử từng quy tắc. Lần chạy đầu nằm dưới `strace`, chỉ tạo rồi xóa một object, để thấy system call thật. Lần chạy sau in kết quả của từng lời gọi:

<details>
<summary>Code</summary>

```cpp
// What shm_open() and shm_unlink() do: name rules, O_EXCL, permissions,
// unlink while mapped, and an object that outlives its killed creator.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra posix_shm.cpp -o /tmp/posix_shm && /tmp/posix_shm
// "/tmp/posix_shm trace" only creates and unlinks /create_demo (for strace).
#include <cstdio>
#include <cstring>
#include <string>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

static const char* err() { return strerrorname_np(errno); }

static std::string fd_path(int fd) {
    char link[64], buf[256];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, sizeof buf - 1);
    buf[n < 0 ? 0 : n] = 0;
    return buf;
}

static void try_name(const char* label, const char* name) {
    int fd = shm_open(name, O_RDWR | O_CREAT, 0600);
    if (fd < 0) { printf("  %-10s -> %s\n", label, err()); return; }
    printf("  %-10s -> ok, fd %d = %s\n", label, fd, fd_path(fd).c_str());
    close(fd);
}

static std::string maps_name(void* addr) {
    FILE* f = fopen("/proc/self/maps", "r");
    char line[512];
    std::string name;
    while (fgets(line, sizeof line, f)) {
        unsigned long start;
        int pos = 0;
        if (sscanf(line, "%lx-%*x %*s %*x %*x:%*x %*u %n", &start, &pos) >= 1 &&
            start == (unsigned long)addr) {
            line[strcspn(line, "\n")] = 0;
            name = line + pos;
        }
    }
    fclose(f);
    return name;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && strcmp(argv[1], "trace") == 0) {
        int fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0600);
        close(fd);
        return shm_unlink("/create_demo");
    }

    printf("1) name rules (O_RDWR|O_CREAT):\n");
    try_name("no slash", "create_demo");
    try_name("///", "///create_demo");
    shm_unlink("/create_demo");
    try_name("\"\"", "");
    try_name("\"/\"", "/");
    try_name("a/b", "a/b");
    std::string n256 = "/" + std::string(256, 'x');
    std::string n260 = "/" + std::string(260, 'x');
    try_name("256 chars", n256.c_str());
    try_name("260 chars", n260.c_str());

    printf("2) O_CREAT on an existing name:\n");
    pid_t pid = fork();
    if (pid == 0) {
        int fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0600);
        if (ftruncate(fd, 8192) < 0) _exit(1);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    int fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0600);
    printf("  O_CREAT|O_EXCL -> %s\n", fd < 0 ? err() : "ok");
    fd = shm_open("/create_demo", O_RDWR | O_CREAT, 0600);
    struct stat st;
    fstat(fd, &st);
    printf("  O_CREAT -> %s, size %ld bytes (child made it)\n",
           fd < 0 ? err() : "ok", (long)st.st_size);
    close(fd);
    shm_unlink("/create_demo");

    printf("3) permissions:\n");
    stat("/dev/shm", &st);
    printf("  /dev/shm mode %04o\n", st.st_mode & 07777);
    umask(022);
    fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0666);
    fstat(fd, &st);
    printf("  umask 022, mode 0666 -> %04o\n", st.st_mode & 07777);
    close(fd);
    shm_unlink("/create_demo");
    fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0400);
    printf("  create with 0400 -> %s\n", fd < 0 ? err() : "ok");
    close(fd);
    fd = shm_open("/create_demo", O_RDWR, 0);
    printf("  reopen O_RDWR -> %s\n", fd < 0 ? err() : "ok");
    shm_unlink("/create_demo");

    printf("4) shm_unlink while mapped:\n");
    fd = shm_open("/create_demo", O_RDWR | O_CREAT | O_EXCL, 0600);
    if (ftruncate(fd, 4096) < 0) return 1;
    char* p = (char*)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    strcpy(p, "before");
    int rc = shm_unlink("/create_demo");
    printf("  shm_unlink -> %s\n", rc < 0 ? err() : "ok");
    strcat(p, "+after");
    printf("  mapping still reads/writes: \"%s\"\n", p);
    fd = shm_open("/create_demo", O_RDWR, 0);
    printf("  shm_open without O_CREAT -> %s\n", fd < 0 ? err() : "ok");
    printf("  maps name: %s\n", maps_name(p).c_str());
    rc = shm_unlink("/create_demo");
    printf("  second shm_unlink -> %s\n", rc < 0 ? err() : "ok");
    munmap(p, 4096);

    printf("5) creator killed:\n");
    int ready[2];
    if (pipe(ready) < 0) return 1;
    pid = fork();
    if (pid == 0) {
        fd = shm_open("/create_demo_leak", O_RDWR | O_CREAT | O_EXCL, 0600);
        if (ftruncate(fd, 1 << 20) < 0) _exit(1);
        p = (char*)mmap(nullptr, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        for (int off = 0; off < (1 << 20); off += 4096) p[off] = 1;
        if (write(ready[1], "r", 1) != 1) _exit(1);
        pause();
    }
    char c;
    if (read(ready[0], &c, 1) != 1) return 1;
    kill(pid, SIGKILL);
    int status;
    waitpid(pid, &status, 0);
    printf("  child ended by SIG%s\n", sigabbrev_np(WTERMSIG(status)));
    rc = stat("/dev/shm/create_demo_leak", &st);
    printf("  stat -> %s, size %ld bytes, st_blocks %ld (512 B units)\n",
           rc < 0 ? err() : "ok", (long)st.st_size, (long)st.st_blocks);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra posix_shm.cpp -o /tmp/posix_shm
strace -e trace=openat,unlink -o trace.txt /tmp/posix_shm trace; grep /dev/shm trace.txt
# -> openat(AT_FDCWD, "/dev/shm/create_demo", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = 3
# -> unlink("/dev/shm/create_demo")          = 0
/tmp/posix_shm
# -> 1) name rules (O_RDWR|O_CREAT):
# ->   no slash   -> ok, fd 3 = /dev/shm/create_demo
# ->   ///        -> ok, fd 3 = /dev/shm/create_demo
# ->   ""         -> EINVAL
# ->   "/"        -> EINVAL
# ->   a/b        -> EINVAL
# ->   256 chars  -> ENAMETOOLONG
# ->   260 chars  -> EINVAL
# -> 2) O_CREAT on an existing name:
# ->   O_CREAT|O_EXCL -> EEXIST
# ->   O_CREAT -> ok, size 8192 bytes (child made it)
# -> 3) permissions:
# ->   /dev/shm mode 1777
# ->   umask 022, mode 0666 -> 0644
# ->   create with 0400 -> ok
# ->   reopen O_RDWR -> EACCES
# -> 4) shm_unlink while mapped:
# ->   shm_unlink -> ok
# ->   mapping still reads/writes: "before+after"
# ->   shm_open without O_CREAT -> ENOENT
# ->   maps name: /dev/shm/create_demo (deleted)
# ->   second shm_unlink -> ENOENT
# -> 5) creator killed:
# ->   child ended by SIGKILL
# ->   stat -> ok, size 1048576 bytes, st_blocks 2048 (512 B units)
LC_ALL=C ls -n /dev/shm/create_demo_leak
# -> -rw------- 1 1001 1001 1048576 Nov 23 22:06 /dev/shm/create_demo_leak
rm /dev/shm/create_demo_leak
sysctl fs.protected_regular
# -> fs.protected_regular = 2
```

</details>

- **System call.** `shm_open()` thành `openat()` trên `/dev/shm/create_demo`, có thêm `O_NOFOLLOW|O_CLOEXEC` mà chương trình không truyền. `shm_unlink()` thành `unlink()`.
- **Tên.** `create_demo` và `///create_demo` cùng mở `/dev/shm/create_demo`. Tên rỗng, `/` và `a/b` nhận `EINVAL`. Tên 256 ký tự vừa bộ đệm của glibc: 9 byte của `/dev/shm/`, 256 byte tên và 1 byte NUL cộng lại là 266 byte, nên glibc vẫn gọi `openat()`. Kernel trả `ENAMETOOLONG`, vì tmpfs không nhận tên file dài quá `NAME_MAX` = 255 byte ([`simple_lookup()`](https://github.com/torvalds/linux/blob/v6.8/fs/libfs.c#L73-L76)). Tên 260 ký tự cần 270 byte, không vừa bộ đệm, nên glibc trả `EINVAL` mà không gọi system call nào.
- **Tên đã có.** `O_CREAT | O_EXCL` nhận `EEXIST`. `O_CREAT` một mình thì mở object 8192 byte mà process con đã tạo, và người gọi không có cách nào biết mình không phải người tạo. Process con cùng user với cha, nên `fs.protected_regular` = 2 ở dòng cuối Output không chặn lời gọi này. Với hai user khác nhau thì khác (mục 6.1).
- **Quyền.** `/dev/shm` có mode 1777: mọi user tạo được file, cộng bit sticky 1000 (mục 6.1). Mode 0666 thành 0644, vì các bit có trong umask 022 bị xóa ([shm_open(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/shm_open.3.html#description)). Object tạo với mode 0400 vẫn mở được để ghi bởi chính lời gọi tạo ra nó, vì *"mode applies only to future accesses of the newly created file"* ([open(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html#O_CREAT)). Lần mở sau với `O_RDWR` thì nhận `EACCES`.
- **`shm_unlink()` lúc đang map.** Tên mất, nhưng vùng nhớ vẫn đọc ghi được qua mapping. `shm_open()` không `O_CREAT` nhận `ENOENT`. Tên trong maps có thêm đuôi ` (deleted)`, lần này là đuôi thật, vì file đã bị unlink ([`d_path()`](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c#L277-L292)). Gọi `shm_unlink()` lần nữa nhận `ENOENT`.
- **Người tạo bị kill.** Process con tạo `/create_demo_leak` 1 MiB, ghi mọi page, rồi bị `SIGKILL`. File vẫn còn trong `/dev/shm`, `st_blocks` 2048, tức 1 MiB RAM vẫn bị giữ. POSIX shared memory có *"kernel persistence"*: nó còn tới khi bị `shm_unlink()` hoặc máy tắt ([shm_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/shm_overview.7.html#Persistence)). `rm` là cách dọn.

### 3.3. System V `shmget()`

Đây là API cũ nhất, có từ System V. Hai bên gặp nhau qua key, một số nguyên 32 bit. Kernel giữ một bảng các segment trong RAM, đọc được ở `/proc/sysvipc/shm` hay bằng lệnh `ipcs -m`. Các bước:

1. `shmget(key, size, IPC_CREAT | 0600)` tìm hoặc tạo segment, trả về shmid.
2. `shmat(shmid, nullptr, 0)` map segment vào address space.
3. `shmdt(addr)` gỡ mapping.
4. `shmctl(shmid, IPC_RMID, nullptr)` xóa segment.

Kernel đếm số mapping đang có của mỗi segment trong `shm_nattch`. Hai cột `cpid` và `lpid` là PID của process tạo segment và PID của process gần nhất gọi `shmat()` hay `shmdt()` ([shmctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmctl.2.html#shm_lpid)). Chương trình dưới đây in dòng `/proc/sysvipc/shm` của segment sau từng bước, chỉ giữ bảy cột đầu ([`sysvipc_shm_proc_show()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L1839-L1872)):

<details>
<summary>Code</summary>

```cpp
// Life of a System V segment as /proc/sysvipc/shm shows it: shmget, shmat,
// fork, IPC_RMID while attached, shmdt, a segment left behind by its creator,
// and a size that is not a page multiple. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra sysv_shm.cpp -o /tmp/sysv_shm && /tmp/sysv_shm
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>

static const char* err() { return strerrorname_np(errno); }

static void show(const char* step, int id) {
    FILE* f = fopen("/proc/sysvipc/shm", "r");
    char line[512];
    bool found = false;
    while (fgets(line, sizeof line, f)) {
        int key, shmid, cpid, lpid;
        unsigned perms;
        unsigned long size, nattch;
        if (sscanf(line, "%d %d %o %lu %d %d %lu", &key, &shmid, &perms, &size,
                   &cpid, &lpid, &nattch) == 7 && shmid == id) {
            printf("%-14s 0x%08x %6d %5o %8lu %6d %6d %6lu\n", step, (unsigned)key,
                   shmid, perms, size, cpid, lpid, nattch);
            found = true;
        }
    }
    fclose(f);
    if (!found) printf("%-14s (no line for shmid %d)\n", step, id);
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const key_t key = 0x5f4d0301;
    printf("parent pid %d\n", getpid());
    printf("%-14s %10s %6s %5s %8s %6s %6s %6s\n", "step", "key", "shmid",
           "perms", "size", "cpid", "lpid", "nattch");

    int id = shmget(key, 1 << 20, IPC_CREAT | IPC_EXCL | 0600);
    show("shmget", id);
    char* p = (char*)shmat(id, nullptr, 0);
    show("shmat", id);

    pid_t pid = fork();
    if (pid == 0) {
        show("fork, child", id);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    show("child exited", id);
    printf("child pid %d\n", pid);

    int rc = shmget(key, 1 << 20, IPC_CREAT | IPC_EXCL | 0600);
    printf("shmget(IPC_CREAT|IPC_EXCL) -> %s\n", rc < 0 ? err() : "ok");
    rc = shmget(key, 0, 0);
    printf("shmget(key, 0, 0) -> shmid %d\n", rc);

    rc = shmctl(id, IPC_RMID, nullptr);
    printf("IPC_RMID while attached -> %s\n", rc < 0 ? err() : "ok");
    show("after RMID", id);
    strcpy(p, "still usable");
    printf("old attachment reads \"%s\"\n", p);
    rc = shmget(key, 0, 0);
    printf("shmget(key, 0, 0) -> %s\n", rc < 0 ? err() : "ok");
    char* q = (char*)shmat(id, nullptr, 0);
    printf("new shmat(shmid) -> %s\n", q == (char*)-1 ? err() : "ok");
    show("2nd shmat", id);
    if (q != (char*)-1) printf("new attachment reads \"%s\"\n", q);
    shmdt(q);
    rc = shmdt(p);
    printf("last shmdt -> %s\n", rc < 0 ? err() : "ok");
    show("after shmdt", id);

    pid = fork();
    if (pid == 0) {
        int cid = shmget(0x5f4d0302, 1 << 20, IPC_CREAT | IPC_EXCL | 0600);
        strcpy((char*)shmat(cid, nullptr, 0), "left behind");
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    int left = shmget(0x5f4d0302, 0, 0);
    show("creator gone", left);
    printf("left-over segment: key 0x5f4d0302, shmid %d\n", left);

    id = shmget(0x5f4d0303, 100, IPC_CREAT | IPC_EXCL | 0600);
    p = (char*)shmat(id, nullptr, 0);
    show("size 100", id);
    FILE* f = fopen("/proc/self/maps", "r");
    char line[512];
    while (fgets(line, sizeof line, f)) {
        unsigned long start, end;
        int pos = 0;
        if (sscanf(line, "%lx-%lx %*s %*x %*x:%*x %*u %n", &start, &end, &pos) >= 2 &&
            start == (unsigned long)p)
            printf("mapping %lu bytes, maps name %s", end - start, line + pos);
    }
    fclose(f);
    shmdt(p);
    shmctl(id, IPC_RMID, nullptr);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra sysv_shm.cpp -o /tmp/sysv_shm && /tmp/sysv_shm
# -> parent pid 146594
# -> step                  key  shmid perms     size   cpid   lpid nattch
# -> shmget         0x5f4d0301     27   600  1048576 146594      0      0
# -> shmat          0x5f4d0301     27   600  1048576 146594 146594      1
# -> fork, child    0x5f4d0301     27   600  1048576 146594 146594      2
# -> child exited   0x5f4d0301     27   600  1048576 146594 146595      1
# -> child pid 146595
# -> shmget(IPC_CREAT|IPC_EXCL) -> EEXIST
# -> shmget(key, 0, 0) -> shmid 27
# -> IPC_RMID while attached -> ok
# -> after RMID     0x00000000     27  1600  1048576 146594 146595      1
# -> old attachment reads "still usable"
# -> shmget(key, 0, 0) -> ENOENT
# -> new shmat(shmid) -> ok
# -> 2nd shmat      0x00000000     27  1600  1048576 146594 146594      2
# -> new attachment reads "still usable"
# -> last shmdt -> ok
# -> after shmdt    (no line for shmid 27)
# -> creator gone   0x5f4d0302     28   600  1048576 146596 146596      0
# -> left-over segment: key 0x5f4d0302, shmid 28
# -> size 100       0x5f4d0303     29   600      100 146594 146594      1
# -> mapping 4096 bytes, maps name /SYSV5f4d0303 (deleted)
LC_ALL=C ipcs -m -i 28 | grep -E 'shmid=|nattch=' | tr '\t' ' '
# -> Shared memory Segment shmid=28
# -> bytes=1048576 lpid=146596 cpid=146596 nattch=0
ipcrm -m 28
```

</details>

- **`shmget`.** Segment mới có `nattch` 0, và `lpid` 0 vì chưa process nào map nó.
- **`shmat`.** `nattch` lên 1, `lpid` là PID của cha.
- **`fork`.** `nattch` lên 2. Khi `fork()`, kernel chép mapping sang con và gọi callback `open` trong `vm_operations_struct` của mapping ([`dup_mmap()`](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L747-L748)). Với segment SysV, callback đó là [`shm_open()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L301-L312), có comment *"This is called by fork, once for every shm attach."* Hàm này trùng tên với `shm_open()` của POSIX, nhưng là hàm khác, trong kernel. Nó gọi [`__shm_open()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L279-L299) để tăng `nattch` và ghi `lpid`. `lpid` vẫn là PID của cha, vì lời gọi chạy trong ngữ cảnh của cha.
- **Con thoát.** `nattch` về 1, `lpid` thành PID của con. Lúc process thoát, [`__shm_close()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L385-L390) ghi PID của nó vào `lpid` rồi giảm `nattch`.
- **Key đã có.** `IPC_CREAT | IPC_EXCL` nhận `EEXIST`. Không có cờ thì `shmget()` trả lại shmid 27 của segment cũ.
- **`IPC_RMID` khi còn map.** Segment chưa bị xóa ngay. [`do_shm_rmid()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L123-L137) chỉ bật cờ `SHM_DEST`, giá trị 01000, nên perms thành 1600. Nó cũng đổi key về `IPC_PRIVATE`, tức 0, và gỡ key khỏi bảng tra ([`ipc_set_key_private()`](https://github.com/torvalds/linux/blob/v6.8/ipc/util.c#L522-L526)). Mapping cũ vẫn đọc ghi được. `shmget(key)` nhận `ENOENT`, vì key không còn trong bảng tra. Key đó giờ dùng được cho segment mới.
- **`shmat()` sau `IPC_RMID`.** Vẫn được, và `nattch` lên 2. [`do_shmat()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L1597-L1602) không kiểm `SHM_DEST`. Đây là hành vi riêng của Linux: *"Linux permits a process to attach (shmat(2)) a shared memory segment that has already been marked for deletion"* ([shmctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmctl.2.html#notes)).
- **`shmdt()` cuối cùng.** Dòng của segment biến mất. `nattch` về 0 khi đã có `SHM_DEST`, nên [`shm_may_destroy()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L356-L360) cho xóa thật.
- **Người tạo thoát mà không `IPC_RMID`.** Segment `0x5f4d0302` vẫn còn với `nattch` 0, và giữ nguyên RAM. Kernel chỉ tự xóa segment như vậy khi `kernel.shm_rmid_forced` là 1 ([sysctl/kernel.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst#L1303-L1322)). Mặc định là 0 ([`shm_init_ns()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L114)). `ipcrm -m <shmid>` là cách dọn.
- **Kích thước 100 byte.** Cột size ghi 100, nhưng mapping dài 4096 byte. [`newseg()`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L773) giữ đúng kích thước xin trong `shm_segsz`, còn RAM thì cấp theo page ([`numpages`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c#L708)).

Kernel giới hạn số segment của cả hệ thống bằng `kernel.shmmni`, mặc định 4096 ([shmget(2), mục SHMMNI](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmget.2.html#SHMMNI)). Vượt giới hạn thì `shmget()` trả `ENOSPC` ([mục ENOSPC](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmget.2.html#ENOSPC)). Hai giới hạn dung lượng là `shmmax`, tính bằng byte cho một segment, và `shmall`, tính bằng page cho cả hệ thống. Từ Linux 3.16, cả hai mặc định là `ULONG_MAX - 2^24`, và man page ghi rằng giá trị này không đặt ra giới hạn nào ([shmget(2), mục SHMMAX](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmget.2.html#SHMMAX), [mục SHMALL](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmget.2.html#SHMALL)).

### 3.4. `memfd_create()` và truyền fd

`memfd_create()` tạo một file shmem trên mount nội bộ và trả fd của nó. File không có tên trong thư mục nào. Chuỗi tên truyền vào chỉ để debug, và hiện trong `/proc/<pid>/fd` với tiền tố `memfd:` ([memfd_create(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/memfd_create.2.html#description)). Process khác chỉ dùng được object khi có fd tới nó. fd có được bằng hai cách: thừa hưởng qua `fork()`, hoặc nhận qua Unix domain socket với `SCM_RIGHTS`. `SCM_RIGHTS` chép tham chiếu tới cùng open file description sang bảng fd của bên nhận, giống `dup()` sang một process khác, và bên nhận thường nhận số fd khác ([unix(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/unix.7.html#SCM_RIGHTS)). Đường đi của fd trong kernel nằm ở mục 7 của [socket.md](../socket/socket.md#7-truyền-fd-bằng-scm_rights).

Chương trình dưới đây tạo một memfd 1 MiB với `MFD_CLOEXEC`, ghi một câu vào đó, gửi fd qua một `socketpair()` kiểu `SOCK_SEQPACKET`, rồi `fork()` và `execve()` chính nó thành bên nhận. `MFD_CLOEXEC` làm fd bị đóng lúc `execve()`, nên bên nhận chỉ có object qua `recvmsg()`:

<details>
<summary>Code</summary>

```cpp
// An anonymous memfd passed to another program over a UNIX socket with
// SCM_RIGHTS: same inode, different fd number, no name in /dev/shm.
// The fd is sent before fork(); it waits in the socket queue until received.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra memfd_pass.cpp -o /tmp/memfd_pass && /tmp/memfd_pass
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

static const size_t size = 1 << 20;

static const char* err() { return strerrorname_np(errno); }

static void describe(const char* who, int fd) {
    char link[64], buf[256];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, sizeof buf - 1);
    buf[n < 0 ? 0 : n] = 0;
    struct stat st;
    fstat(fd, &st);
    printf("%s: fd %d -> %s, st_ino %lu, size %ld bytes\n", who, fd, buf,
           (unsigned long)st.st_ino, (long)st.st_size);
}

static std::string maps_name(void* addr) {
    FILE* f = fopen("/proc/self/maps", "r");
    char line[512];
    std::string name;
    while (fgets(line, sizeof line, f)) {
        unsigned long start;
        int pos = 0;
        if (sscanf(line, "%lx-%*x %*s %*x %*x:%*x %*u %n", &start, &pos) >= 1 &&
            start == (unsigned long)addr) {
            line[strcspn(line, "\n")] = 0;
            name = line + pos;
        }
    }
    fclose(f);
    return name;
}

static int receiver(int sock, int parent_fd) {
    int rc = fcntl(parent_fd, F_GETFD);
    printf("recv: after execve, fd %d -> %s\n", parent_fd, rc < 0 ? err() : "open");

    char byte;
    char ctrl[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {&byte, 1};
    struct msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    ssize_t n = recvmsg(sock, &msg, 0);
    struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
    if (n != 1 || !cm || cm->cmsg_type != SCM_RIGHTS) {
        printf("recv: recvmsg -> %s\n", n < 0 ? err() : "no SCM_RIGHTS");
        return 1;
    }
    int fd;
    memcpy(&fd, CMSG_DATA(cm), sizeof fd);
    describe("recv", fd);

    char* p = (char*)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    printf("recv: message \"%s\"\n", p);
    printf("recv: maps name %s\n", maps_name(p).c_str());
    strcpy(p + 4096, "reply from receiver");
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 4 && strcmp(argv[1], "recv") == 0)
        return receiver(atoi(argv[2]), atoi(argv[3]));

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) < 0) return 1;
    int fd = memfd_create("create_pass", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, size) < 0) return 1;
    char* p = (char*)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    strcpy(p, "hello from sender");
    describe("send", fd);

    char byte = 'm';
    char ctrl[CMSG_SPACE(sizeof(int))] = {};
    struct iovec iov = {&byte, 1};
    struct msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd, sizeof fd);
    ssize_t n = sendmsg(sv[0], &msg, 0);
    printf("send: sendmsg SCM_RIGHTS fd %d -> %s\n", fd, n < 0 ? err() : "ok");

    pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        std::string sock = std::to_string(sv[1]), mine = std::to_string(fd);
        execl("/proc/self/exe", argv[0], "recv", sock.c_str(), mine.c_str(), nullptr);
        _exit(127);
    }
    close(sv[1]);
    close(fd);

    int status;
    waitpid(pid, &status, 0);
    printf("send: receiver exit status %d, reply \"%s\"\n", WEXITSTATUS(status),
           p + 4096);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra memfd_pass.cpp -o /tmp/memfd_pass && /tmp/memfd_pass
# -> send: fd 5 -> /memfd:create_pass (deleted), st_ino 8311, size 1048576 bytes
# -> send: sendmsg SCM_RIGHTS fd 5 -> ok
# -> recv: after execve, fd 5 -> EBADF
# -> recv: fd 3 -> /memfd:create_pass (deleted), st_ino 8311, size 1048576 bytes
# -> recv: message "hello from sender"
# -> recv: maps name /memfd:create_pass (deleted)
# -> send: receiver exit status 0, reply "reply from receiver"
ls /dev/shm | grep -c create_pass
# -> 0
```

</details>

- **fd của bên gửi.** fd 5 trỏ tới `/memfd:create_pass (deleted)`, inode 8311.
- **Sau `execve()`.** fd 5 không còn ở bên nhận (`EBADF`), vì cờ close-on-exec.
- **fd của bên nhận.** Bên nhận có fd 3, số khác với bên gửi, nhưng cùng inode 8311 và cùng kích thước. Đó là cùng một object. Bên nhận đọc được câu bên gửi đã ghi, rồi ghi câu trả lời vào vùng nhớ. Bên gửi đọc câu trả lời qua mapping của mình, dù đã đóng fd từ trước.
- **Không có gì để dọn.** `/dev/shm` không có tên nào chứa `create_pass`. Object bị hủy khi tham chiếu cuối cùng mất, gồm fd, mapping, và cả fd đang nằm trong hàng đợi của socket chưa ai nhận. Lúc gửi, [`unix_attach_fds()`](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c#L105-L124) gắn vào gói tin một bản sao danh sách file, và [`scm_fp_dup()`](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L361-L377) tăng bộ đếm tham chiếu của từng file. Gói tin giữ các tham chiếu đó tới khi bên nhận `recvmsg()` hay gói tin bị hủy ([`unix_destruct_scm()`](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c#L139-L151)).

Cờ `MFD_ALLOW_SEALING` cho phép khóa kích thước hay nội dung của memfd sau này (mục 6.2). Kernel 6.3 thêm `MFD_NOEXEC_SEAL` và `MFD_EXEC` để chọn file có được chạy như chương trình hay không ([`memfd.h`](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/memfd.h#L8-L14), [comment trong Chromium](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L88-L108)). Sysctl `vm.memfd_noexec` bắt đầu ở giá trị 0 ([`init_pid_ns`](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L87)), với nghĩa *"MFD_EXEC implied if unset"* ([`pid_namespace.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/pid_namespace.h#L21)). Khi đó, không chọn cờ nào thì kernel tự thêm `MFD_EXEC` ([`check_sysctl_memfd_noexec()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L277-L282)).

### 3.5. File thường với `MAP_SHARED`

Map một file trên đĩa với `MAP_SHARED` cũng cho hai process cùng page, ở đây là page cache của file đó. Khác biệt là page bị ghi sẽ được ghi xuống đĩa, nên dữ liệu còn sau khi mọi process thoát và cả sau khi tắt máy. LMDB đặt hai mutex dùng chung giữa các process trong một lock file như vậy (mục 9.1 của [robust.md](../../../mutex/types/robust/robust.md)). Chuyện ghi xuống đĩa, từ page dirty tới lỗi I/O, nằm ở [mmap.md mục 4](../../../../memory/mmap/mmap.md#4-map_shared-và-ghi-về-file).

### 3.6. File mapping trên Windows

Windows có một cơ chế duy nhất là file mapping object, còn gọi là section. Tạo bằng `CreateFileMapping()`, map bằng `MapViewOfFile()`. Bảng dưới đối chiếu với Linux:

<div align="center">

| Linux | Windows |
|:---|:---|
| `memfd_create()`, `MAP_SHARED \| MAP_ANONYMOUS` | `CreateFileMapping(INVALID_HANDLE_VALUE, ...)` không tên |
| `shm_open("/tên")` | Cùng hàm với tên `Local\tên` hay `Global\tên` ([namespaces](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces)) |
| Thừa hưởng qua `fork()`, gửi qua `SCM_RIGHTS` | Thừa hưởng handle khi tạo process, hoặc `DuplicateHandle()` sang process khác ([Remarks](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw#remarks)) |
| `mmap()` ở offset là bội của page size, 4 KiB ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#description)) | `MapViewOfFile()` ở offset là bội của allocation granularity ([MapViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile#parameters)) |
| Object có tên sống tới `shm_unlink()` | Object đóng khi mọi handle và mọi view đã đóng |

</div>

Với `INVALID_HANDLE_VALUE`, vùng nhớ dựa trên paging file, và kích thước phải truyền lúc tạo ([CreateFileMappingW](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw#parameters)). Section dựa trên file thường nằm ở [mmap.md mục 12](../../../../memory/mmap/mmap.md#12-file-mapping-trên-windows). Allocation granularity là giá trị `GetSystemInfo()` trả về ([MapViewOfFile](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile#parameters)). Comment trong Chromium ghi giá trị đó là 64K ([dòng 286-287](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L286-L287)), và Chromium làm tròn kích thước section theo đó (mục 8.1).

Khác biệt lớn nhất là vòng đời. Microsoft viết: *"a file mapping object does not close until all references to it are released"*, với tham chiếu là handle và view ([CreateFileMappingW, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw#remarks)). Tên không giữ object sống, nên khi mọi process dùng nó đã thoát thì không còn gì giữ RAM, khác với `/dev/shm` ở mục 5.1. Không gian tên và quyền của object có tên trên Windows nằm ở mục 3.4 của [named_mutex.md](../../../mutex/types/named_mutex/named_mutex.md).

## 4. Đồng bộ

### 4.1. Chờ và đánh thức

Kernel không thấy các lần đọc ghi trong shared memory, nên không có gì để bắt một bên chờ bên kia. Process muốn chờ bên kia ghi xong có ba cách:

- **Quay vòng đọc một cờ atomic**, như B ở mục 2.1. Cách này tốn trọn một core trong lúc chờ.
- **Dùng mutex, condition variable hay semaphore đặt ngay trong vùng nhớ đó**, khởi tạo với thuộc tính dùng chung giữa process: `pthread_mutexattr_setpshared(PTHREAD_PROCESS_SHARED)` hay `sem_init(sem, 1, 0)` ([sem_init(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/sem_init.3.html#description)). Bên dưới, các đối tượng này ngủ bằng futex với key tính từ inode và offset của page, nên hai process map ở hai địa chỉ khác nhau vẫn gặp nhau. Thiếu thuộc tính dùng chung thì key tính theo address space của từng process, và lời đánh thức không tới được process kia (mục 4.1 của [process_shared_mutex.md](../../../mutex/types/process_shared_mutex/process_shared_mutex.md)).
- **Báo qua một kênh khác**, như pipe hay Unix socket, và chỉ dùng shared memory để chở dữ liệu.

Kernel cũng không báo khi bên kia chết giữa lúc đang giữ khóa hay đang ghi dở. Mục 5.2 bàn chuyện này.

### 4.2. Atomic trong shared memory

Chỉ atomic lock-free mới dùng được giữa các process. Chuẩn C++ ghi điều này trong một note ở [[atomics.lockfree] đoạn 4](https://timsong-cpp.github.io/cppwp/n4659/atomics.lockfree#4) của N4659: *"Operations that are lock-free should also be address-free. ... The implementation should not depend on any per-process state. This restriction enables communication by memory that is mapped into a process more than once and by memory that is shared between two processes."* Atomic không lock-free thì chuẩn không hứa gì.

Với GCC trên x86-64, `std::atomic<T>` lớn hơn 8 byte không lock-free, và từ 24 byte trở lên libatomic bảo vệ mỗi thao tác bằng một pthread mutex (mục 3.4 của [atomic.md](../../../atomic/atomic.md)). Mutex đó lấy từ bảng `static struct lock locks[NLOCKS]`, chọn theo địa chỉ của biến ([`lock.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/posix/lock.c#L48-L97)). Compare-and-swap (CAS) chép và so sánh bằng `memcmp()` và `memcpy()` trong lúc giữ mutex đó ([`gcas.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/gcas.c#L78-L117)). Bảng mutex là biến `static`, nên mỗi process có một bảng riêng. Hai process khóa hai mutex khác nhau và không loại trừ nhau. Kiểu 16 byte nằm giữa hai trường hợp: không lock-free, nhưng libatomic dùng lệnh nguyên tử của CPU chứ không dùng mutex (mục 3.4 của [atomic.md](../../../atomic/atomic.md)). Chuẩn vẫn không hứa gì cho nó, nên quy tắc cho shared memory là `is_always_lock_free` phải đúng.

Chương trình dưới đây tăng một `std::atomic<triple>` 24 byte, với `struct triple { long a, b, c; }`, bằng vòng CAS. Mỗi bên tăng 1000000 lần. Trước mỗi lần thử CAS, nó kiểm `a`, `b`, `c` của giá trị cũ mà CAS sẽ đem so có bằng nhau không. Không bằng nhau nghĩa là giá trị bị xé (torn). Mỗi bên đếm số lần kiểm, số lần thấy giá trị xé, vị trí của lần xé đầu tiên, và số lần kiểm không xé sau lần đó. Có ba trường hợp, mỗi trường hợp 11 lần chạy: hai thread trong một process, hai process trên cùng một page `MAP_SHARED`, và hai process với `std::atomic<long>` 8 byte. Số lần chạy lẻ để median là giá trị đứng giữa:

<details>
<summary>Code</summary>

```cpp
// A 24-byte std::atomic is not lock-free: GCC calls libatomic, which guards it
// with a table of pthread mutexes that is a static array in each process.
// Two threads share that table; two processes each have their own copy, so
// their CAS loops on the same shared page do not exclude each other: updates
// are lost, and the stored triple itself tears when two memcpy calls overlap.
// An 8-byte std::atomic is lock-free (LOCK XADD) and works across processes.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra atomic_shared.cpp -o /tmp/atomic_shared -pthread -latomic && /tmp/atomic_shared
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <new>
#include <thread>
#include <vector>

struct triple { long a, b, c; };

// Per worker: checks (CAS attempts), torn checks, index of the first torn
// check (LONG_MAX if none), untorn checks after the first torn one.
struct counts { long checks, torn, first, untorn_after; };

struct shared {
    std::atomic<triple> t;
    std::atomic<long> n;
    counts c[2];
};

const int iters = 1000000;
const int runs = 11;
shared* s;

void triple_worker(int w) {
    counts k = {0, 0, LONG_MAX, 0};
    triple old = s->t.load();
    for (int i = 0; i < iters; i++) {
        triple nxt;
        do {
            if (old.a != old.b || old.b != old.c) {
                k.torn++;
                if (k.first == LONG_MAX) k.first = k.checks;
            } else if (k.first != LONG_MAX) {
                k.untorn_after++;
            }
            k.checks++;
            nxt = {old.a + 1, old.b + 1, old.c + 1};
        } while (!s->t.compare_exchange_weak(old, nxt));
        old = nxt;
    }
    s->c[w] = k;
}

void long_worker(int) {
    for (int i = 0; i < iters; i++) s->n.fetch_add(1);
}

void run_threads(void (*fn)(int)) {
    std::thread t0(fn, 0), t1(fn, 1);
    t0.join();
    t1.join();
}

void run_processes(void (*fn)(int)) {
    for (int w = 0; w < 2; w++)
        if (fork() == 0) {
            fn(w);
            _exit(0);
        }
    while (wait(nullptr) > 0) {}
}

void print_range(const char* label, std::vector<long> v) {
    std::sort(v.begin(), v.end());
    printf("  %-12s median %ld [%ld-%ld]\n", label, v[v.size() / 2], v[0], v.back());
}

void triple_case(const char* name, void (*run)(void (*)(int))) {
    std::vector<long> fin, checks, torn, first, after;
    int exact = 0, torn_end = 0;
    for (int r = 0; r < runs; r++) {
        s->t.store({0, 0, 0});
        run(triple_worker);
        triple f = s->t.load();
        exact += f.a == 2L * iters && f.b == f.a && f.c == f.a;
        torn_end += f.a != f.b || f.b != f.c;
        fin.push_back(f.a);
        const counts &x = s->c[0], &y = s->c[1];
        checks.push_back(x.checks + y.checks);
        torn.push_back(x.torn + y.torn);
        if (x.torn + y.torn == 0) continue;
        // first torn: the smaller index of the two workers; untorn after: summed
        first.push_back(std::min(x.first, y.first));
        after.push_back(x.untorn_after + y.untorn_after);
    }
    printf("%s: %d runs, %d exact\n", name, runs, exact);
    print_range("final a", fin);
    print_range("checks", checks);
    print_range("torn loads", torn);
    if (!first.empty()) {
        printf("  runs with a torn load: %zu\n", first.size());
        print_range("first torn", first);
        print_range("untorn after", after);
    }
    printf("  runs ending with a != b or b != c: %d\n", torn_end);
}

int main() {
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    s = new (p) shared;
    printf("atomic<triple> %zu bytes, lock-free %s\n", sizeof(s->t), s->t.is_lock_free() ? "yes" : "no");
    printf("atomic<long>    %zu bytes, lock-free %s\n", sizeof(s->n), s->n.is_lock_free() ? "yes" : "no");

    triple_case("case 1, 2 threads, 24-byte CAS", run_threads);
    triple_case("case 2, 2 processes, 24-byte CAS", run_processes);

    std::vector<long> fin;
    for (int r = 0; r < runs; r++) {
        s->n.store(0);
        run_processes(long_worker);
        fin.push_back(s->n.load());
    }
    printf("case 3, 2 processes, 8-byte fetch_add: %d runs, %ld exact\n", runs,
           std::count(fin.begin(), fin.end(), 2L * iters));
    print_range("final", fin);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra atomic_shared.cpp -o /tmp/atomic_shared -pthread -latomic && /tmp/atomic_shared
# -> atomic<triple> 24 bytes, lock-free no
# -> atomic<long>    8 bytes, lock-free yes
# -> case 1, 2 threads, 24-byte CAS: 11 runs, 11 exact
# ->   final a      median 2000000 [2000000-2000000]
# ->   checks       median 2552072 [2462228-2668131]
# ->   torn loads   median 0 [0-0]
# ->   runs ending with a != b or b != c: 0
# -> case 2, 2 processes, 24-byte CAS: 11 runs, 0 exact
# ->   final a      median 1552213 [1203092-1799178]
# ->   checks       median 2555522 [2255205-3014804]
# ->   torn loads   median 2529822 [2247922-3009987]
# ->   runs with a torn load: 11
# ->   first torn   median 326 [8-6090]
# ->   untorn after median 36 [0-99773]
# ->   runs ending with a != b or b != c: 11
# -> case 3, 2 processes, 8-byte fetch_add: 11 runs, 11 exact
# ->   final        median 2000000 [2000000-2000000]
```

</details>

- **Kích thước.** Atomic 24 byte không lock-free, atomic 8 byte thì có.
- **Trường hợp 1, hai thread.** Cả 11 lần đều ra đúng 2000000, không lần kiểm nào thấy giá trị xé. Median 2552072 lần kiểm cho 2000000 lần CAS thành công, tức 2552072 - 2000000 = 552072 lần CAS thất bại rồi thử lại. Hai thread dùng chung bảng mutex của libatomic.
- **Trường hợp 2, hai process, giá trị cuối.** Không lần chạy nào đúng. Giá trị cuối có median 1552213, tức mất 2000000 - 1552213 = 447787 lần tăng, khoảng 22%. Cả 11 lần chạy đều kết thúc với `a`, `b`, `c` lệch nhau.
- **Trường hợp 2, giá trị xé.** Lần kiểm xé đầu tiên đến rất sớm, sau median 326 lần kiểm (8-6090). Từ đó gần như lần kiểm nào cũng thấy giá trị xé: median 2529822 lần kiểm xé, trong khi số lần kiểm có median 2555522. Số lần xé vì vậy lớn hơn cả 2000000 lần CAS thành công, vì lần CAS thất bại cũng kiểm. Giá trị không xé mãi. Sau lần xé đầu, vẫn có lần kiểm thấy ba trường bằng nhau: median 36 lần, dao động từ 0 tới 99773 lần.
- **Trường hợp 3, atomic 8 byte.** Cả 11 lần đều ra đúng 2000000. `fetch_add()` là một lệnh có tiền tố `lock` trên cache line (mục 3.3 của [atomic.md](../../../atomic/atomic.md)), không phụ thuộc trạng thái nào của process.

Lab không thấy trực tiếp lúc hai `memcpy()` chạy chồng nhau, nên phần sau là cách giải thích hợp với số liệu. Khi hai lệnh `memcpy()` của hai process chồng nhau, chính giá trị lưu trong bộ nhớ bị xé. CAS sau đó so khớp đúng giá trị xé này rồi cộng 1 vào cả ba trường, nên độ lệch được giữ lại. Lần chồng sau đổi độ lệch, và hiếm khi làm ba trường bằng nhau trở lại.

> Đặt `std::atomic<T>` vào shared memory thì kiểm lúc biên dịch: `static_assert(std::atomic<T>::is_always_lock_free)`.

### 4.3. Con trỏ trong shared memory

Con trỏ lưu trong shared memory chỉ đúng ở process đã ghi nó. Mỗi process map object ở một địa chỉ riêng, như A và B ở mục 2.1. Con trỏ do A ghi là một địa chỉ trong address space của A. Ở B, địa chỉ đó có thể chưa map, hoặc trỏ vào một thứ khác hẳn của B.

Chương trình dưới đây cho A dựng trong object `/sync_list` hai danh sách liên kết 3 nút, giá trị 10, 20, 30. Một danh sách nối bằng con trỏ thường, danh sách kia nối bằng offset tính từ đầu object. B được tạo bằng `fork()` rồi `execve()`, nên có layout riêng. B đi hết hai danh sách, rồi thử map object lần nữa bằng `MAP_FIXED_NOREPLACE` và bằng `MAP_FIXED`:

<details>
<summary>Code</summary>

```cpp
// A raw pointer stored in shared memory is only valid at the address where
// the writer mapped the object; an offset from the object start is valid in
// every process. A (parent) builds both lists, B (fork + execve, its own
// layout) walks them, then tries MAP_FIXED_NOREPLACE and MAP_FIXED.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra offset_ptr.cpp -o /tmp/offset_ptr && /tmp/offset_ptr
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct raw_node { long value; raw_node* next; };
struct off_node { long value; size_t next; };  // offset from object start, 0 = end

struct object {
    char* base;  // where A mapped the object
    raw_node* raw_head;
    size_t off_head;
    raw_node raw[3];
    off_node off[3];
};

const char* name = "/sync_list";
const size_t size = 4096;

const char* errno_name(int e) {
    switch (e) {
    case EEXIST: return "EEXIST";
    case ENOMEM: return "ENOMEM";
    case EINVAL: return "EINVAL";
    default: return strerror(e);
    }
}

sigjmp_buf env;
siginfo_t fault;

void on_segv(int, siginfo_t* si, void*) {
    fault = *si;
    siglongjmp(env, 1);
}

void walk_offsets(char* base) {
    printf("B: offset list:");
    for (size_t o = ((object*)base)->off_head; o; o = ((off_node*)(base + o))->next)
        printf(" %ld", ((off_node*)(base + o))->value);
    printf("\n");
}

void walk_raw(const char* label, object* obj) {
    printf("B: raw list (%s):", label);
    fflush(stdout);
    if (sigsetjmp(env, 1)) {
        printf(" SIGSEGV %s\n", fault.si_code == SEGV_MAPERR ? "SEGV_MAPERR" : "other si_code");
        printf("B:   si_addr %p = A's base + 0x%lx (%s raw head)\n", fault.si_addr,
               (long)((char*)fault.si_addr - obj->base),
               fault.si_addr == obj->raw_head ? "equals" : "differs from");
        return;
    }
    for (raw_node* n = obj->raw_head; n; n = n->next) printf(" %ld", n->value);
    printf("\n");
}

int reader() {
    struct sigaction sa = {};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);

    int fd = shm_open(name, O_RDWR, 0);
    char* b1 = (char*)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    object* obj = (object*)b1;
    printf("B: A's base %p, own base %p\n", (void*)obj->base, (void*)b1);
    walk_offsets(b1);
    walk_raw("own base", obj);

    void* p = mmap(obj->base, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    if (p == MAP_FAILED)
        printf("B: MAP_FIXED_NOREPLACE at A's base: -1 %s\n", errno_name(errno));
    else
        printf("B: MAP_FIXED_NOREPLACE at A's base: %p (%s)\n", p, p == obj->base ? "same" : "differs");
    if (p == obj->base) walk_raw("second mapping at A's base", obj);

    p = mmap(b1, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    if (p == MAP_FAILED)
        printf("B: MAP_FIXED_NOREPLACE at own base: -1 %s\n", errno_name(errno));
    else
        printf("B: MAP_FIXED_NOREPLACE at own base: %p\n", p);

    long* anon = (long*)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    *anon = 12345;
    printf("B: private anonymous page at %p holds %ld\n", (void*)anon, *anon);
    p = mmap(anon, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    printf("B: MAP_FIXED over it: %p (%s), first word now 0x%lx (%s A's base)\n", p,
           p == anon ? "same" : "differs", *anon, *anon == (long)obj->base ? "equals" : "differs from");
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "reader") == 0) return reader();

    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) { printf("A: shm_open: -1 %s\n", errno_name(errno)); return 1; }
    if (ftruncate(fd, size) < 0) return 1;
    char* base = (char*)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    object* obj = (object*)base;
    obj->base = base;
    for (int i = 0; i < 3; i++) {
        obj->raw[i] = {10L * (i + 1), i < 2 ? &obj->raw[i + 1] : nullptr};
        obj->off[i] = {10L * (i + 1), i < 2 ? (size_t)((char*)&obj->off[i + 1] - base) : 0};
    }
    obj->raw_head = &obj->raw[0];
    obj->off_head = (char*)&obj->off[0] - base;
    printf("A: base %p, raw head %p, offset head 0x%zx\n", (void*)base, (void*)obj->raw_head, obj->off_head);
    fflush(stdout);

    if (fork() == 0) {
        char* args[] = {argv[0], (char*)"reader", nullptr};
        execve("/proc/self/exe", args, environ);
        _exit(127);
    }
    int status;
    wait(&status);
    printf("A: reader exit status %d, shm_unlink %d\n", WEXITSTATUS(status), shm_unlink(name));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra offset_ptr.cpp -o /tmp/offset_ptr && /tmp/offset_ptr
# -> A: base 0x74069b133000, raw head 0x74069b133018, offset head 0x48
# -> B: A's base 0x74069b133000, own base 0x7c97c7c97000
# -> B: offset list: 10 20 30
# -> B: raw list (own base): SIGSEGV SEGV_MAPERR
# -> B:   si_addr 0x74069b133018 = A's base + 0x18 (equals raw head)
# -> B: MAP_FIXED_NOREPLACE at A's base: 0x74069b133000 (same)
# -> B: raw list (second mapping at A's base): 10 20 30
# -> B: MAP_FIXED_NOREPLACE at own base: -1 EEXIST
# -> B: private anonymous page at 0x7c97c7c5d000 holds 12345
# -> B: MAP_FIXED over it: 0x7c97c7c5d000 (same), first word now 0x74069b133000 (equals A's base)
# -> A: reader exit status 0, shm_unlink 0
```

</details>

- **Hai địa chỉ.** A map object ở `0x74069b133000`, B ở `0x7c97c7c97000`.
- **Danh sách nối bằng offset.** B cộng offset vào địa chỉ của chính mình và đọc đúng 10 20 30.
- **Danh sách nối bằng con trỏ.** Con trỏ đầu tiên là `0x74069b133018`, địa chỉ của nút đầu trong address space của A. Ở B, địa chỉ đó không thuộc mapping nào, nên B nhận `SIGSEGV` với `SEGV_MAPERR` ([`bad_area_nosemaphore()`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1378-L1381)). Nếu địa chỉ đó tình cờ thuộc một mapping khác của B, B sẽ đọc rác mà không có lỗi nào.
- **`MAP_FIXED_NOREPLACE` ở địa chỉ của A.** Dải địa chỉ đó đang trống ở B, nên B map được object lần thứ hai đúng tại đó. Con trỏ của A giờ đúng ở B, và danh sách đọc ra 10 20 30.
- **`MAP_FIXED_NOREPLACE` ở chỗ đã có mapping.** Nhận `EEXIST` ([`do_mmap()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1267-L1269)).
- **`MAP_FIXED` ở chỗ đã có mapping.** Thành công mà không báo gì. Kernel gỡ mapping cũ trước ([`mmap_region()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2753-L2755)), nên số 12345 trong page cũ mất, thay bằng word đầu của object, tức địa chỉ của A. `MAP_FIXED_NOREPLACE` có từ Linux 4.17 để tránh đúng chuyện này ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#MAP_FIXED_NOREPLACE)).

Vậy có hai cách làm đúng. Cách thứ nhất là lưu offset thay cho con trỏ. Cách thứ hai là map ở cùng địa chỉ bằng `MAP_FIXED_NOREPLACE`, và xử lý `EEXIST` khi địa chỉ đã bị dùng. Kiểu có con trỏ bên trong cũng không đặt vào shared memory được: `std::string` và `std::vector` trỏ vào heap của process đã tạo chúng, còn object có hàm ảo giữ con trỏ tới vtable trong address space của process đó.

## 5. Vòng đời

### 5.1. Thời điểm trả RAM

RAM của shared memory được trả khi không còn gì tham chiếu tới object bên dưới. Có bốn loại tham chiếu: tên trong `/dev/shm`, id trong bảng SysV, fd đang mở, và mapping. Process chết thì kernel đóng fd và gỡ mapping của nó. Tên và id SysV không thuộc process nào, nên ở lại sau crash:

<div align="center">

| Cách | Cái giữ vùng nhớ sống | Sau khi process tạo bị kill | Cách dọn |
|:---|:---|:---|:---|
| `MAP_SHARED \| MAP_ANONYMOUS` | Mapping | Trả RAM khi mapping cuối cùng mất | Không cần |
| `memfd_create()` | fd, mapping | Trả RAM khi fd và mapping cuối cùng mất | Không cần |
| `shm_open()` | Tên trong `/dev/shm`, fd, mapping | Giữ RAM, file còn trong `/dev/shm` | `shm_unlink()` hay `rm /dev/shm/<tên>` |
| `shmget()` | id trong bảng SysV tới lúc `IPC_RMID`, mapping | Giữ RAM, segment còn với `nattch` 0 | `shmctl(IPC_RMID)` hay `ipcrm -m <shmid>` |

</div>

Chương trình dưới đây đo bộ đếm `shmem` trong `memory.stat` của cgroup chứa nó. Bộ đếm này chỉ gồm page shmem tính vào cgroup đó ([cgroup-v2.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1447-L1449)), nên phần mềm khác trên máy không làm sai số đo. Với mỗi loại, một process con tạo object 256 MiB, ghi mọi page, rồi bị `SIGKILL` như một lần crash. Phần cuối thử ba thứ tự giải phóng trong cùng một process. Thứ nhất là POSIX `munmap()`, `close()` rồi `shm_unlink()`. Thứ hai là POSIX `shm_unlink()` khi còn map. Thứ ba là SysV `IPC_RMID` khi còn map. Chương trình chạy với `/dev/shm` là một tmpfs riêng trong mount namespace mới, để không process nào khác trên máy mở được file của nó trong lúc đo:

<details>
<summary>Code</summary>

```cpp
// When is the RAM of each kind of shared memory returned?
// A child creates 256 MiB, writes every page and is killed with SIGKILL;
// the parent reads the shmem counter of its own cgroup after each step.
// It runs in its own cgroup (systemd-run) and with a private /dev/shm
// (unshare), so no other process on the machine can open the POSIX
// object while it is measured. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra lifetime.cpp -o /tmp/lifetime
//   systemd-run --user --scope -q unshare -Urm sh -c 'mount -t tmpfs tmpfs /dev/shm && /tmp/lifetime'
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <unistd.h>

const size_t size = 256u << 20;
const char *posix_name = "/lifetime_demo";
const key_t sysv_key = 0x5f4d0501;

const char *err_name(int e) {
    switch (e) {
    case ENOENT: return "ENOENT";
    case EEXIST: return "EEXIST";
    case EINVAL: return "EINVAL";
    case EACCES: return "EACCES";
    default: return strerror(e);
    }
}

std::string stat_path() {
    std::ifstream cg("/proc/self/cgroup");
    std::string line;
    std::getline(cg, line);  // "0::/path/of/the/scope"
    return "/sys/fs/cgroup" + line.substr(3) + "/memory.stat";
}

void show(const char *kind, const char *step) {
    std::ifstream st(stat_path());
    std::string key;
    long long bytes = 0;
    while (st >> key >> bytes)
        if (key == "shmem") break;
    printf("%-10s %-26s shmem charged: %lld MiB\n", kind, step, bytes >> 20);
}

void *map_fd(int fd) {
    if (ftruncate(fd, size) != 0) return MAP_FAILED;
    return mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
}

void *make_anon() {
    return mmap(nullptr, size, PROT_READ | PROT_WRITE,
                MAP_SHARED | MAP_ANONYMOUS, -1, 0);
}
void *make_memfd() { return map_fd(memfd_create("lifetime_memfd", 0)); }
void *make_posix() {
    return map_fd(shm_open(posix_name, O_CREAT | O_EXCL | O_RDWR, 0600));
}
void *make_sysv() {
    return shmat(shmget(sysv_key, size, IPC_CREAT | IPC_EXCL | 0600), nullptr, 0);
}

// The child creates, writes every page and stops itself; the parent
// sees it stopped, then kills it: no munmap, close or unlink runs.
void crash_child(const char *kind, void *(*make)()) {
    pid_t pid = fork();
    if (pid == 0) {
        char *p = static_cast<char *>(make());
        for (size_t off = 0; off < size; off += 4096) p[off] = 1;
        raise(SIGSTOP);
        _exit(0);
    }
    waitpid(pid, nullptr, WUNTRACED);
    show(kind, "child alive");
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    show(kind, "child killed");
}

int main() {
    crash_child("anon", make_anon);
    crash_child("memfd", make_memfd);

    crash_child("posix", make_posix);
    int rc = shm_unlink(posix_name);
    printf("posix      shm_unlink() = %d\n", rc);
    show("posix", "after shm_unlink");

    crash_child("sysv", make_sysv);
    int id = shmget(sysv_key, 0, 0);
    shmid_ds ds;
    shmctl(id, IPC_STAT, &ds);
    printf("sysv       nattch = %lu\n", (unsigned long)ds.shm_nattch);
    rc = shmctl(id, IPC_RMID, nullptr);
    printf("sysv       shmctl(IPC_RMID) = %d\n", rc);
    show("sysv", "after IPC_RMID");

    // One process, POSIX: munmap and close first, then shm_unlink.
    int fd = shm_open(posix_name, O_CREAT | O_EXCL | O_RDWR, 0600);
    char *p = static_cast<char *>(map_fd(fd));
    memset(p, 1, size);
    show("posix", "created and written");
    munmap(p, size);
    show("posix", "after munmap");
    close(fd);
    show("posix", "after close");
    shm_unlink(posix_name);
    show("posix", "after shm_unlink");

    // The other order: shm_unlink while mapped, then munmap.
    fd = shm_open(posix_name, O_CREAT | O_EXCL | O_RDWR, 0600);
    p = static_cast<char *>(map_fd(fd));
    close(fd);
    memset(p, 1, size);
    shm_unlink(posix_name);
    show("posix", "shm_unlink while mapped");
    fd = shm_open(posix_name, O_RDWR, 0);
    printf("posix      shm_open() again = %d %s\n", fd, err_name(errno));
    munmap(p, size);
    show("posix", "after munmap");

    // SysV: IPC_RMID while attached, then shmdt.
    id = shmget(sysv_key, size, IPC_CREAT | IPC_EXCL | 0600);
    p = static_cast<char *>(shmat(id, nullptr, 0));
    memset(p, 1, size);
    shmctl(id, IPC_RMID, nullptr);
    show("sysv", "IPC_RMID while attached");
    rc = shmget(sysv_key, 0, 0);
    printf("sysv       shmget(key) again = %d %s\n", rc, err_name(errno));
    shmdt(p);
    show("sysv", "after shmdt");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra lifetime.cpp -o /tmp/lifetime
systemd-run --user --scope -q unshare -Urm sh -c 'mount -t tmpfs tmpfs /dev/shm && /tmp/lifetime'
# -> anon       child alive                shmem charged: 256 MiB
# -> anon       child killed               shmem charged: 0 MiB
# -> memfd      child alive                shmem charged: 256 MiB
# -> memfd      child killed               shmem charged: 0 MiB
# -> posix      child alive                shmem charged: 256 MiB
# -> posix      child killed               shmem charged: 256 MiB
# -> posix      shm_unlink() = 0
# -> posix      after shm_unlink           shmem charged: 0 MiB
# -> sysv       child alive                shmem charged: 256 MiB
# -> sysv       child killed               shmem charged: 256 MiB
# -> sysv       nattch = 0
# -> sysv       shmctl(IPC_RMID) = 0
# -> sysv       after IPC_RMID             shmem charged: 0 MiB
# -> posix      created and written        shmem charged: 256 MiB
# -> posix      after munmap               shmem charged: 256 MiB
# -> posix      after close                shmem charged: 256 MiB
# -> posix      after shm_unlink           shmem charged: 0 MiB
# -> posix      shm_unlink while mapped    shmem charged: 256 MiB
# -> posix      shm_open() again = -1 ENOENT
# -> posix      after munmap               shmem charged: 0 MiB
# -> sysv       IPC_RMID while attached    shmem charged: 256 MiB
# -> sysv       shmget(key) again = -1 ENOENT
# -> sysv       after shmdt                shmem charged: 0 MiB
```

</details>

- **Ẩn danh và memfd.** 256 MiB về 0 ngay khi con bị kill. Mapping và fd của con là tham chiếu duy nhất. Process nào thoát, kể cả vì `SIGKILL`, cũng đi qua `do_exit()`, nơi kernel gỡ mọi mapping và đóng mọi fd của nó ([`exit_mm()`, `exit_files()`](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L858-L866)). Object mất tham chiếu cuối cùng và bị hủy cùng mọi page.
- **POSIX.** Vẫn 256 MiB sau khi con chết, vì file còn trong `/dev/shm`. `shm_unlink()` trong process cha mới trả RAM.
- **SysV.** Vẫn 256 MiB, `nattch` 0. `IPC_RMID` mới trả RAM.
- **Thứ tự munmap, close, unlink.** `munmap()` rồi `close()` vẫn giữ 256 MiB, vì tên còn. Chỉ `shm_unlink()` mới trả RAM.
- **Thứ tự unlink trước.** `shm_unlink()` lúc còn map xóa tên ngay, nên `shm_open()` lần nữa nhận `ENOENT`, nhưng RAM vẫn bị giữ bởi mapping. `munmap()` trả RAM. Một process khác còn mở file thì cũng giữ RAM như vậy, nên lab dùng tmpfs riêng.
- **SysV, `IPC_RMID` lúc còn map.** RAM còn tới khi `shmdt()`.

Ở các dòng POSIX và SysV ngay sau khi con chết, 256 MiB vẫn tính vào cgroup của chương trình, dù process con gây page fault đã chết. Page được tính vào memory cgroup của process gây page fault, và ở lại đó tới khi page được trả (mục 5.3).

> Crash để lại file trong `/dev/shm` và segment SysV, mỗi cái giữ nguyên RAM. Nếu tên cố định, lần chạy sau mở lại đúng object cũ, cùng dữ liệu cũ, và có thể cả một mutex đang bị khóa (mục 4.4 của [named_mutex.md](../../../mutex/types/named_mutex/named_mutex.md)).

Ba cách tránh rò:

- Dùng memfd hay `MAP_SHARED | MAP_ANONYMOUS` khi không cần tên.
- Gọi `shm_unlink()` ngay khi mọi bên đã mở xong, để object chỉ còn sống nhờ fd và mapping.
- Đặt tên có PID của process tạo, và lúc khởi động thì dọn các tên của PID đã chết.

Đừng `shm_unlink()` một tên mà process khác có thể vẫn đang tìm. Mục 4.3 của [named_mutex.md](../../../mutex/types/named_mutex/named_mutex.md) có ví dụ ba process dùng hai object khác nhau dưới cùng một tên vì lý do này.

### 5.2. Phát hiện process chết

Process chết giữa chừng thì bên kia không được báo gì qua shared memory. Không có EOF như pipe, không có `SIGPIPE`. Semaphore, hay mutex không phải robust mutex, đặt trong vùng nhớ đó sẽ chờ mãi.

Chương trình dưới đây so ba cách chờ một process con sắp bị `SIGKILL`. Phần đầu chờ một semaphore dùng chung mà con lẽ ra sẽ `sem_post()`. Phần sau giữ hai fd cho cùng một process con: pidfd của con, và một Unix socket mà con giữ đầu bên kia. Sau `kill()`, chương trình gọi `poll()` trên cả hai fd với timeout 0, quay vòng tới khi cả hai báo `POLLIN`, và ghi lại thời điểm mỗi fd báo. Vòng lặp không ngủ, nên thấy được fd nào báo trước. Phần này lặp 5 lần:

<details>
<summary>Code</summary>

```cpp
// One side dies, nobody is told: a semaphore in shared memory never learns
// that the process that should post it was killed, while a pidfd and a
// socket wake the parent as soon as the kernel has torn the child down; the
// socket first, since the child's fds are closed before its exit is notified.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra dead_peer.cpp -o /tmp/dead_peer -pthread && /tmp/dead_peer
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

const int runs = 5;

const char *err_name(int e) {
    switch (e) {
    case ETIMEDOUT: return "ETIMEDOUT";
    case EINTR: return "EINTR";
    default: return strerror(e);
    }
}

double now_ms(clockid_t clk = CLOCK_MONOTONIC) {
    timespec t;
    clock_gettime(clk, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

void print_runs(const char *what, double *ms) {
    std::sort(ms, ms + runs);
    printf("%s: %d runs, median %.2f ms [%.2f-%.2f]\n", what, runs,
           ms[runs / 2], ms[0], ms[runs - 1]);
}

int main() {
    // 1. A semaphore in a shared page; the child that should post it dies.
    sem_t *sem = static_cast<sem_t *>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                                           MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    sem_init(sem, 1, 0);
    pid_t pid = fork();
    if (pid == 0) {
        usleep(1000 * 1000);  // the work, which takes longer than 100 ms
        sem_post(sem);
        _exit(0);
    }
    usleep(100 * 1000);
    kill(pid, SIGKILL);
    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    double t0 = now_ms();
    int rc = sem_timedwait(sem, &deadline);
    int err = errno;
    printf("sem_timedwait: %d %s after %.0f ms\n", rc, err_name(err), now_ms() - t0);
    waitpid(pid, nullptr, 0);

    // 2. One child exit, two fds: a socket whose other end only the child
    // holds, and a pidfd. Record when each first reports POLLIN; poll() with
    // timeout 0 in a loop, so one wake-up does not report both at once.
    double ms[2][runs], gap_us[runs];
    int sock_first = 0, same_poll = 0;
    for (int i = 0; i < runs; ++i) {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        pid = fork();
        if (pid == 0) {
            close(sv[0]);
            raise(SIGSTOP);
            _exit(0);
        }
        close(sv[1]);
        waitpid(pid, nullptr, WUNTRACED);
        int fd[2] = {sv[0], (int)syscall(SYS_pidfd_open, pid, 0)};
        pollfd p[2] = {{fd[0], POLLIN, 0}, {fd[1], POLLIN, 0}};
        short rev[2] = {0, 0};
        t0 = now_ms();
        kill(pid, SIGKILL);
        for (int left = 2; left > 0;) {
            poll(p, 2, 0);
            double t = now_ms() - t0;
            for (int k = 0; k < 2; ++k)
                if (p[k].revents & POLLIN) {
                    ms[k][i] = t;
                    rev[k] = p[k].revents;
                    p[k].fd = -1;  // reported: poll() ignores it from now on
                    --left;
                }
        }
        sock_first += ms[0][i] < ms[1][i];
        same_poll += ms[0][i] == ms[1][i];
        gap_us[i] = (ms[1][i] - ms[0][i]) * 1e3;
        char c;
        ssize_t n = read(fd[0], &c, 1);
        if (i == 0) {
            printf("socket poll: revents %s%s, read() = %zd\n",
                   rev[0] & POLLIN ? "POLLIN" : "", rev[0] & POLLHUP ? "|POLLHUP" : "", n);
            printf("pidfd poll: revents %s\n", rev[1] == POLLIN ? "POLLIN" : "other");
        }
        close(fd[0]);
        close(fd[1]);
        waitpid(pid, nullptr, 0);
    }
    print_runs("socket: kill -> POLLIN", ms[0]);
    print_runs("pidfd:  kill -> POLLIN", ms[1]);
    printf("socket before pidfd in %d of %d runs, same poll() in %d\n", sock_first,
           runs, same_poll);
    std::sort(gap_us, gap_us + runs);
    printf("pidfd after socket: median %.1f us [%.1f-%.1f]\n", gap_us[runs / 2],
           gap_us[0], gap_us[runs - 1]);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra dead_peer.cpp -o /tmp/dead_peer -pthread && /tmp/dead_peer
# -> sem_timedwait: -1 ETIMEDOUT after 2000 ms
# -> socket poll: revents POLLIN|POLLHUP, read() = 0
# -> pidfd poll: revents POLLIN
# -> socket: kill -> POLLIN: 5 runs, median 0.12 ms [0.10-0.22]
# -> pidfd:  kill -> POLLIN: 5 runs, median 0.13 ms [0.11-0.23]
# -> socket before pidfd in 5 of 5 runs, same poll() in 0
# -> pidfd after socket: median 7.3 us [7.2-9.8]
```

</details>

- **Semaphore.** `sem_timedwait()` chờ đủ 2000 ms rồi trả `ETIMEDOUT`. Semaphore không có chủ, nên khi con chết, kernel không có gì để báo. Chỉ hạn chờ mới kết thúc lời chờ.
- **pidfd.** pidfd là fd trỏ tới một process. Nó đọc được (`POLLIN`) khi process kết thúc ([pidfd_open(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/pidfd_open.2.html#Use_cases_for_PID_file_descriptors)). `poll()` thấy `POLLIN` sau 0.13 ms (median của 5 lần, khoảng 0.11-0.23 ms). Thời gian này gồm cả đường thoát của process bị kill trong kernel. `pidfd_open()` có từ Linux 5.3 ([pidfd_open(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/pidfd_open.2.html#versions)). glibc 2.35 chưa có hàm bọc, phải gọi `syscall(SYS_pidfd_open, pid, 0)`. glibc 2.36 mới thêm ([NEWS](https://github.com/bminor/glibc/blob/glibc-2.36/NEWS#L19-L21)).
- **Socket.** `poll()` thấy `POLLIN|POLLHUP` sau 0.12 ms (median, khoảng 0.10-0.22 ms), và `read()` trả 0, tức EOF. Kernel đóng mọi fd của process chết, nên đầu socket còn lại nhận EOF.
- **Thứ tự.** Socket báo trước pidfd trong cả 5 lần, sớm hơn khoảng 7 µs (median 7.3 µs, từ 7.2 tới 9.8 µs). Thứ tự này đến từ [`do_exit()`](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L811). Hàm này đóng file của process ở `exit_files()` và `exit_task_work()` ([dòng 866-871](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L866-L871)), vì `fput()` hoãn việc đóng thật sang task work ([`fput()`](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L434-L437)). Chỉ sau đó [`exit_notify()`](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L891) mới đặt process thành zombie ([dòng 741](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L741)), rồi qua `do_notify_parent()` gọi [`do_notify_pidfd()`](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L2022-L2029) để đánh thức các pidfd ([dòng 2055](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L2055)).

Vậy có ba cách để biết bên kia chết:

- **Robust mutex**, khi điều cần biết là bên kia chết lúc đang giữ khóa. Lần lock sau nhận `EOWNERDEAD` ([robust.md](../../../mutex/types/robust/robust.md)).
- **pidfd**, khi đã có PID. pidfd tránh được chuyện PID bị dùng lại cho process khác (*"avoiding the issue of PID reuse"*, [NEWS của glibc 2.36](https://github.com/bminor/glibc/blob/glibc-2.36/NEWS#L19-L21)), nhưng PID phải lấy đúng lúc process còn sống.
- **Một Unix socket song song với shared memory.** Socket vừa báo bên kia chết, vừa dùng được để gửi fd và để đánh thức bên kia.

### 5.3. Memory cgroup

Page shared memory được tính vào memory cgroup của process gây page fault đầu tiên trên page đó. Không phải cgroup của process tạo object, và không chia cho các process khác đang map nó. [`shmem_alloc_and_add_folio()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1677) gọi `mem_cgroup_charge(folio, fault_mm, gfp)`, với `fault_mm` là address space của process gây page fault. Tài liệu cgroup v2 ghi: *"A memory area is charged to the cgroup which instantiated it and stays charged to the cgroup until the area is released."* ([cgroup-v2.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1743-L1744)).

Chương trình dưới đây đặt hai process ở hai cgroup khác nhau, mỗi cgroup là một scope của `systemd-run`. X tạo object `/memcg_owner` 64 MiB bằng `shm_open()` và `ftruncate()`, không chạm page nào. Y, ở scope thứ hai, map object rồi đọc một byte trong mỗi page. Sau đó X ghi một byte vào mỗi page. Sau mỗi bước, chương trình in bộ đếm `shmem` trong `memory.stat` của cả hai scope:

<details>
<summary>Code</summary>

```cpp
// A shmem page is charged to the memory cgroup of the process whose page
// fault allocates it, and the charge stays there. X creates a 64 MiB POSIX
// object without touching it; Y, started in another cgroup (a second
// systemd-run scope), reads one byte of every page; then X writes every page.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra memcg_owner.cpp -o /tmp/memcg_owner
//   systemd-run --user --scope -q /tmp/memcg_owner
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

const size_t size = 64u << 20;
const char *name = "/memcg_owner";

long long shmem_mib(pid_t pid) {
    std::ifstream cg("/proc/" + std::to_string(pid) + "/cgroup");
    std::string line;
    std::getline(cg, line);  // "0::/path/of/the/scope"
    std::ifstream st("/sys/fs/cgroup" + line.substr(3) + "/memory.stat");
    std::string key;
    long long bytes = 0;
    while (st >> key >> bytes)
        if (key == "shmem") break;
    return bytes >> 20;
}

void show(const char *step, pid_t y) {
    printf("%-16s X shmem %3lld MiB, Y shmem %3lld MiB\n", step,
           shmem_mib(getpid()), shmem_mib(y));
}

void send(int fd) { if (write(fd, "x", 1) != 1) exit(1); }
void wait_for(int fd) { char c; if (read(fd, &c, 1) != 1) exit(1); }

char *map_object() {
    int fd = shm_open(name, O_RDWR, 0);
    char *p = static_cast<char *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                       MAP_SHARED, fd, 0));
    close(fd);
    return p;
}

// Y: reads one byte of every page when X says go, then waits to be released.
int reader(int in, int out) {
    send(out);
    wait_for(in);
    volatile char *p = map_object();
    long sum = 0;
    for (size_t off = 0; off < size; off += 4096) sum += p[off];
    printf("Y: read one byte of %zu pages, sum = %ld\n", size / 4096, sum);
    send(out);
    wait_for(in);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 4) return reader(atoi(argv[2]), atoi(argv[3]));

    int to_y[2], from_y[2];
    char self[PATH_MAX] = {};
    if (pipe(to_y) != 0 || pipe(from_y) != 0 ||
        readlink("/proc/self/exe", self, sizeof self - 1) < 0)
        return 1;

    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    int rc = ftruncate(fd, size);
    printf("X: shm_open() = %d, ftruncate(64 MiB) = %d\n", fd, rc);

    pid_t y = fork();
    if (y == 0) {
        std::string in = std::to_string(to_y[0]), out = std::to_string(from_y[1]);
        execlp("systemd-run", "systemd-run", "--user", "--scope", "-q",
               self, "reader", in.c_str(), out.c_str(), nullptr);
        _exit(127);
    }
    wait_for(from_y[0]);  // Y now runs in its own scope
    show("after X create", y);

    send(to_y[1]);
    wait_for(from_y[0]);
    show("after Y read", y);

    char *p = map_object();
    for (size_t off = 0; off < size; off += 4096) p[off] = 1;
    show("after X write", y);

    rc = shm_unlink(name);
    printf("X: shm_unlink() = %d\n", rc);
    send(to_y[1]);
    waitpid(y, nullptr, 0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra memcg_owner.cpp -o /tmp/memcg_owner && systemd-run --user --scope -q /tmp/memcg_owner
# -> X: shm_open() = 7, ftruncate(64 MiB) = 0
# -> after X create   X shmem   0 MiB, Y shmem   0 MiB
# -> Y: read one byte of 16384 pages, sum = 0
# -> after Y read     X shmem   0 MiB, Y shmem  64 MiB
# -> after X write    X shmem   0 MiB, Y shmem  64 MiB
# -> X: shm_unlink() = 0
```

</details>

- **Sau khi X tạo.** Cả hai scope là 0 MiB, vì `ftruncate()` chưa cấp page nào (mục 2.3).
- **Sau khi Y đọc.** Y bị tính 64 MiB, còn X vẫn 0 MiB, dù X là bên tạo object. Mỗi lần đọc của Y là một fault đọc trên page chưa có, nên kernel cấp page và tính vào cgroup của Y (quy tắc 4 ở mục 2.3). Tổng Y đọc ra là 0, vì page mới toàn số 0.
- **Sau khi X ghi.** Không đổi. Page đã có trong page cache, nên fault ghi của X không cấp gì mới và không tính thêm vào đâu.

Hai hệ quả:

- memfd và các mapping trên mount nội bộ không chịu giới hạn của tmpfs (mục 2.4), nhưng vẫn chịu `memory.max` của cgroup (mục 6.2 của [cgroup.md](../../../../os/linux/cgroup/cgroup.md)).
- File còn trong `/dev/shm` sau khi process thoát vẫn tính vào cgroup cũ. Lab ở mục 5.1 cho thấy điều này: process con ghi page đã chết mà bộ đếm của cgroup vẫn là 256 MiB.

Chương trình dưới đây chạy trong một cgroup mới có `MemoryMax=64M` và `MemorySwapMax=0`. Một process con ghi dần một memfd 128 MiB. Sau mỗi 8 MiB, nó in `memory.current` và bốn dòng `shmem`, `anon`, `file`, `kernel` trong `memory.stat` của cgroup. Process cha ở cùng cgroup chờ con chết, rồi in cách con chết, `memory.events`, `memory.peak` và `memory.oom.group`:

<details>
<summary>Code</summary>

```cpp
// Shared memory pages count against the memory limit of the cgroup of the
// process that touches them: a 128 MiB memfd in a 64 MiB cgroup. A child
// writes the memfd and prints the cgroup's counters every 8 MiB; the parent,
// in the same cgroup, reports how the child died and memory.events.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra memcg_limit.cpp -o /tmp/memcg_limit
//   systemd-run --user --scope -q -p MemoryMax=64M -p MemorySwapMax=0 /tmp/memcg_limit
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

std::string cg_dir() {
    std::ifstream cg("/proc/self/cgroup");
    std::string line;
    std::getline(cg, line);  // "0::/path/of/the/scope"
    return "/sys/fs/cgroup" + line.substr(3) + "/";
}

std::map<std::string, long long> read_keys(const char *file) {
    std::ifstream in(cg_dir() + file);
    std::map<std::string, long long> m;
    std::string key;
    long long v;
    while (in >> key >> v) m[key] = v;
    return m;
}

long long read_one(const char *file) {
    std::ifstream in(cg_dir() + file);
    long long v = -1;
    in >> v;
    return v;
}

double mib(long long bytes) { return bytes / 1048576.0; }

void writer(volatile size_t *done) {
    const size_t size = 128u << 20;
    int fd = memfd_create("memcg_limit", 0);
    if (ftruncate(fd, size) != 0) _exit(1);
    char *p = static_cast<char *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                       MAP_SHARED, fd, 0));
    for (size_t off = 0; off < size; off += 4096) {
        p[off] = 1;
        *done = off + 4096;
        if ((off + 4096) % (8u << 20) == 0) {
            auto st = read_keys("memory.stat");
            printf("written %3zu MiB: current %4.1f, shmem %4.1f, anon %3.1f, "
                   "file %4.1f, kernel %3.1f (MiB)\n",
                   (off + 4096) >> 20, mib(read_one("memory.current")),
                   mib(st["shmem"]), mib(st["anon"]), mib(st["file"]),
                   mib(st["kernel"]));
            fflush(stdout);
        }
    }
    printf("all 128 MiB written\n");
    _exit(0);
}

int main() {
    // One shared page where the writer records its progress.
    auto done = static_cast<volatile size_t *>(mmap(
        nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    pid_t pid = fork();
    if (pid == 0) writer(done);
    int st;
    waitpid(pid, &st, 0);
    if (WIFSIGNALED(st))
        printf("writer killed by SIG%s after %.1f MiB\n",
               sigabbrev_np(WTERMSIG(st)), mib(*done));
    auto ev = read_keys("memory.events");
    printf("memory.events: max %lld, oom %lld, oom_kill %lld\n",
           ev["max"], ev["oom"], ev["oom_kill"]);
    printf("memory.peak %.1f MiB, memory.oom.group %lld\n",
           mib(read_one("memory.peak")), read_one("memory.oom.group"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra memcg_limit.cpp -o /tmp/memcg_limit && systemd-run --user --scope -q -p MemoryMax=64M -p MemorySwapMax=0 /tmp/memcg_limit
# -> written   8 MiB: current  8.9, shmem  8.0, anon 0.3, file  8.0, kernel 0.2 (MiB)
# -> written  16 MiB: current 16.9, shmem 16.0, anon 0.3, file 16.0, kernel 0.3 (MiB)
# -> written  24 MiB: current 24.9, shmem 24.0, anon 0.3, file 24.0, kernel 0.3 (MiB)
# -> written  32 MiB: current 32.9, shmem 32.0, anon 0.3, file 32.0, kernel 0.3 (MiB)
# -> written  40 MiB: current 41.2, shmem 40.0, anon 0.3, file 40.0, kernel 0.4 (MiB)
# -> written  48 MiB: current 49.2, shmem 48.0, anon 0.3, file 48.0, kernel 0.4 (MiB)
# -> written  56 MiB: current 57.2, shmem 56.0, anon 0.3, file 56.0, kernel 0.4 (MiB)
# -> writer killed by SIGKILL after 63.2 MiB
# -> memory.events: max 42, oom 1, oom_kill 1
# -> memory.peak 64.0 MiB, memory.oom.group 0
```

</details>

- **Các bộ đếm.** `shmem` bằng số MiB đã ghi. `file` cũng vậy, vì nó gồm cả page của tmpfs và shared memory: *"Amount of memory used to cache filesystem data, including tmpfs and shared memory"* ([cgroup-v2.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1417-L1419)). Vậy phép cộng đúng là `anon + file + kernel`, không cộng thêm `shmem`. `kernel` gồm page table, stack của kernel và slab ([dòng 1421-1423](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1421-L1423)).
- **Phần chênh với `memory.current`.** Ở mốc 56 MiB, `anon + file + kernel` = 0.3 + 56.0 + 0.4 = 56.7 MiB, còn `memory.current` là 57.2 MiB. Phần chênh 0.5 MiB hợp với cách kernel tính trước theo lô. Mỗi lần cộng vào bộ đếm của cgroup, `try_charge_memcg()` cộng cả `MEMCG_CHARGE_BATCH` = 64 page, rồi giữ phần chưa dùng trong một kho riêng của từng CPU cho các page fault sau ([dòng 2731](https://github.com/torvalds/linux/blob/v6.8/mm/memcontrol.c#L2731), [dòng 2864-2866](https://github.com/torvalds/linux/blob/v6.8/mm/memcontrol.c#L2864-L2866), [`__refill_stock()`](https://github.com/torvalds/linux/blob/v6.8/mm/memcontrol.c#L2379-L2392), [`MEMCG_CHARGE_BATCH`](https://github.com/torvalds/linux/blob/v6.8/include/linux/memcontrol.h#L346)).
- **Lúc bị kill.** Process con bị `SIGKILL` sau khi ghi 63.2 MiB, nên mốc 64 MiB không được in. `memory.peak`, mức cao nhất cgroup từng dùng, là đúng 64.0 MiB. Cộng 63.2 MiB đã ghi với anon 0.3 MiB và kernel 0.4 MiB của mốc 56 MiB ra 63.9 MiB, sát giới hạn. Trước khi vào OOM, kernel thu các kho tính trước về ([`drain_all_stock()`](https://github.com/torvalds/linux/blob/v6.8/mm/memcontrol.c#L2789-L2792)), nên cgroup dùng được gần trọn 64 MiB.
- **`memory.events`.** `max` 42 là số lần cgroup sắp vượt `memory.max`, và mỗi lần kernel thử reclaim ([cgroup-v2.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1371-L1374)). Cgroup không có swap, nên kernel không đẩy được page shmem ra ngoài, và reclaim gần như không giải phóng được gì. `oom` 1 và `oom_kill` 1 là một lần cgroup vào trạng thái OOM và một process của nó bị OOM killer kill ([dòng 1376-1386](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1376-L1386), mục 6.5 của [cgroup.md](../../../../os/linux/cgroup/cgroup.md)).
- **`memory.oom.group` 0.** Giá trị mặc định này cho OOM killer kill từng process, không kill cả cgroup ([dòng 1328-1337](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst#L1328-L1337)). OOM killer chọn process có điểm cao nhất, và điểm tính theo RSS, kể cả page shmem đang map ([`oom_badness()`](https://github.com/torvalds/linux/blob/v6.8/mm/oom_kill.c#L230-L231)). Vì vậy chỉ process con bị kill, còn process cha sống để in kết quả.

Khi có swap, page của tmpfs đẩy ra swap được ([tmpfs.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst#L103)). Lab đặt `MemorySwapMax=0` để cgroup không có swap, nên kết quả chỉ phụ thuộc `memory.max` (swap của cgroup v2 ở mục 6.4 của [cgroup.md](../../../../os/linux/cgroup/cgroup.md)).

## 6. Bảo mật

### 6.1. Tên và quyền

`/dev/shm` có mode 1777 (lab ở mục 3.2): mọi user tạo được file ở đó. Bit sticky 1000 chỉ cho chủ file, chủ thư mục và process có đặc quyền xóa hay đổi tên file ([inode(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html#The_file_type_and_mode)), nên user này không xóa được object của user khác. Ba hệ quả:

- **Tên đoán được thì người khác tạo trước được.** Cùng user, `shm_open(O_CREAT)` không có `O_EXCL` lặng lẽ mở object đã có, như lần mở object 8192 byte ở mục 3.2. Khác user thì tùy sysctl `fs.protected_regular`, trên máy đo là 2 (mục 3.2). Khi nó khác 0, `open(O_CREAT)` trên file đã có trong thư mục sticky ghi được cho mọi người sẽ nhận `EACCES`, nếu người gọi không sở hữu file và chủ thư mục cũng không ([`may_create_in_sticky()`](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1210-L1261), gọi từ [`do_open()`](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3618-L3627)). Kẻ tạo trước khi đó không lừa được bên kia dùng object của mình, nhưng chặn được bên kia khởi động. Với giá trị 0, giá trị ban đầu trong kernel ([dòng 1034](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1034)), lời gọi mở luôn object đã có nếu mode cho phép. Phần khác user này dựa vào source, không có lab. Cách tránh trong mọi trường hợp là `O_CREAT | O_EXCL` với tên ngẫu nhiên, và chỉ đưa tên cho bên cần biết.
- **Mode của object là mode truyền vào, bỏ các bit có trong umask.** 0666 với umask 022 thành 0644, tức mọi user đọc được. Muốn chỉ user hiện tại đọc ghi thì truyền 0600.
- **glibc mở với `O_NOFOLLOW`** ([`rt/shm_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c#L28-L40)). Một symlink đặt sẵn ở đúng tên làm `open()` lỗi `ELOOP` ([open(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html#O_NOFOLLOW)), chứ không đưa được `shm_open()` tới file khác.

SysV cũng có quyền riêng của từng segment, nhưng key là số nguyên, dễ đoán và dễ trùng. memfd không có tên, nên không có chuyện tạo trước tên hay đặt symlink. Quyền của memfd là chuyện khác, ở mục 6.2.

### 6.2. Process kém tin cậy

Khi bên kia có thể đã bị chiếm quyền, như renderer của trình duyệt hay client của Wayland, shared memory mở ra ba cách tấn công. Bên kia có thể ghi vào vùng mình chỉ cho đọc. Nó có thể thu nhỏ object để mình nhận `SIGBUS`. Và nó có thể đổi dữ liệu ngay giữa lúc mình đang kiểm.

**Fd chỉ đọc.** Cách giao một vùng chỉ đọc là gửi fd mở với `O_RDONLY`. Kernel từ chối map ghi với fd đó: `mmap(PROT_WRITE, MAP_SHARED)` trả `EACCES` ([`do_mmap()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1315-L1335)). Mapping chỉ đọc cũng không `mprotect()` lên ghi được, vì lúc map kernel đã xóa cờ `VM_MAYWRITE` ([`do_mprotect_pkey()`](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L778-L781)). Nhưng với memfd, fd `O_RDONLY` chưa đủ. Inode của memfd có mode 0777 ([`__shmem_file_setup()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L4786-L4824) tạo nó với `S_IRWXUGO`). Mở `/proc/self/fd/N` không xét quyền của fd cũ. [`proc_pid_get_link()`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L1738-L1759) nhảy thẳng tới file mà fd đó trỏ tới ([`proc_fd_link()`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/fd.c#L171-L190)), rồi [`may_open()`](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3236-L3272) kiểm quyền bằng `inode_permission()` trên mode của inode, như với mọi file. Vì vậy process nào mở được `/proc/self/fd/N` thì mở lại được object với `O_RDWR`. Chromium chặn đường này bằng sandbox (mục 7.1).

**Seal.** Seal là cờ đặt trên inode, chỉ thêm được, không gỡ được: *"Seals are a property of an inode. ... seals can never be removed, only added."* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html#File_Sealing)). Đặt bằng `fcntl(fd, F_ADD_SEALS, ...)`, đọc bằng `F_GET_SEALS`. Mỗi seal cấm một nhóm thao tác qua mọi fd tới inode đó ([giá trị](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/fcntl.h#L41-L46)):

<div align="center">

| Seal | Giá trị | Cấm | Lỗi |
|:---|---:|:---|:---|
| `F_SEAL_SEAL` | 0x01 | Thêm seal | `F_ADD_SEALS` nhận `EPERM` ([`memfd_add_seals()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L208-L222)) |
| `F_SEAL_SHRINK` | 0x02 | Thu nhỏ | `ftruncate()` nhỏ hơn nhận `EPERM` ([`shmem_setattr()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1177-L1202)) |
| `F_SEAL_GROW` | 0x04 | Nới rộng | `ftruncate()` lớn hơn và ghi quá cuối file nhận `EPERM` |
| `F_SEAL_WRITE` | 0x08 | Mọi lần ghi | `write()`, `mmap(PROT_WRITE, MAP_SHARED)`: `EPERM` |
| `F_SEAL_FUTURE_WRITE` | 0x10 | Ghi mới | Như `F_SEAL_WRITE`, nhưng mapping ghi được có từ trước vẫn ghi tiếp được |
| `F_SEAL_EXEC` | 0x20 | Đổi bit exec của mode | `chmod()` đổi bit exec nhận `EPERM` ([`shmem_setattr()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1166-L1170)) |

</div>

Đặt `F_SEAL_WRITE` khi còn mapping shared ghi được thì nhận `EBUSY` (phần C của lab dưới đây). `MFD_NOEXEC_SEAL` ở mục 3.4 tạo memfd đã bỏ ba bit exec và có sẵn `F_SEAL_EXEC`. Nó cũng bỏ `F_SEAL_SEAL`, nên memfd đó vẫn seal thêm được ([`memfd_create()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L365-L373)).

memfd tạo không có `MFD_ALLOW_SEALING` bắt đầu với sẵn `F_SEAL_SEAL`, nên không seal thêm được ([`memfd_create()`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c#L365-L379)). Mọi inode shmem khác, kể cả file trong `/dev/shm`, cũng bắt đầu như vậy ([`__shmem_get_inode()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L2492)).

Chương trình dưới đây thử từng thao tác với các memfd và fd của chúng. Mỗi dòng là một lời gọi và kết quả của nó. Các bước đánh số từ 1 tới 16, và phần sau gọi chúng là bước N của lab:

<details>
<summary>Code</summary>

```cpp
// Read-only memfd handles and seals: what a holder of each fd can still do.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra seals.cpp -o /tmp/seals && /tmp/seals
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MFD_NOEXEC_SEAL
#define MFD_NOEXEC_SEAL 0x0008U
#endif

static const size_t sz = 64 * 1024;

static void show(const char *what, long rc) {
    printf("%-44s -> %s\n", what, rc < 0 ? strerrorname_np(errno) : "ok");
}

static char *map(const char *what, int fd, int prot, int flags) {
    void *p = mmap(nullptr, sz, prot, flags, fd, 0);
    show(what, p == MAP_FAILED ? -1 : 0);
    return p == MAP_FAILED ? nullptr : static_cast<char *>(p);
}

static int reopen(const char *what, int fd, int flags) {
    char path[32];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    int r = open(path, flags);
    show(what, r);
    return r;
}

static void seals(int fd) {
    static const char *names[] = {"SEAL", "SHRINK", "GROW", "WRITE",
                                  "FUTURE_WRITE", "EXEC"};
    int s = fcntl(fd, F_GET_SEALS);
    printf("    F_GET_SEALS = 0x%02x", s);
    for (int i = 0; i < 6; ++i)
        if (s & (1 << i)) printf(" %s", names[i]);
    printf("\n");
}

static void add(const char *what, int fd, int seal) {
    show(what, fcntl(fd, F_ADD_SEALS, seal));
}

static int new_memfd(unsigned flags) {
    int fd = memfd_create("security_demo", flags);
    return ftruncate(fd, sz) == 0 ? fd : -1;
}

static sigjmp_buf env;
static volatile int bus_code;
static char *volatile bus_addr;

static void on_bus(int, siginfo_t *si, void *) {
    bus_code = si->si_code;
    bus_addr = static_cast<char *>(si->si_addr);
    siglongjmp(env, 1);
}

int main() {
    const int rw = PROT_READ | PROT_WRITE;

    printf("A. read-only fd\n");
    int fd = new_memfd(MFD_CLOEXEC | MFD_ALLOW_SEALING);
    char *w = map(" 1. writer: mmap RW SHARED", fd, rw, MAP_SHARED);
    w[0] = 'A';
    struct stat st;
    fstat(fd, &st);
    printf("    memfd inode mode = %03o\n", st.st_mode & 0777);
    int ro = reopen(" 2. open /proc/self/fd/N O_RDONLY", fd, O_RDONLY);
    map(" 3. ro: mmap RW SHARED", ro, rw, MAP_SHARED);
    char *r = map(" 4. ro: mmap R SHARED", ro, PROT_READ, MAP_SHARED);
    show("    ro: mprotect(RW) of that mapping", mprotect(r, sz, rw));
    char *p = map(" 5. ro: mmap RW PRIVATE", ro, rw, MAP_PRIVATE);
    p[0] = 'P';
    printf("    private copy wrote 'P', writer reads '%c'\n", w[0]);
    int up = reopen(" 6. ro: reopen /proc/self/fd/N O_RDWR", ro, O_RDWR);
    char *q = map("    new fd: mmap RW SHARED", up, rw, MAP_SHARED);
    q[0] = 'Q';
    printf("    new fd wrote 'Q', writer reads '%c'\n", w[0]);
    munmap(p, sz), munmap(q, sz), munmap(r, sz), close(up);

    printf("B. shrink\n");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction sa = {};
        sa.sa_sigaction = on_bus;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGBUS, &sa, nullptr);
        char *rd = static_cast<char *>(
            mmap(nullptr, sz, PROT_READ, MAP_SHARED, ro, 0));
        printf(" 7. reader: load offset 0 = '%c'\n", rd[0]);
        fflush(stdout);
        raise(SIGSTOP);
        if (sigsetjmp(env, 1) == 0)
            printf("    reader: load offset 0 = '%c'\n", rd[0]);
        else
            printf("    reader: load offset 0 -> SIGBUS %s, offset %td\n",
                   bus_code == BUS_ADRERR ? "BUS_ADRERR" : "other",
                   bus_addr - rd);
        fflush(stdout);
        _exit(0);
    }
    waitpid(pid, nullptr, WUNTRACED);
    show("    writer: ftruncate(fd, 0)", ftruncate(fd, 0));
    fflush(stdout);
    kill(pid, SIGCONT);
    waitpid(pid, nullptr, 0);
    show(" 8. ftruncate(fd, 64 KiB)", ftruncate(fd, sz));
    add("    F_ADD_SEALS F_SEAL_SHRINK", fd, F_SEAL_SHRINK);
    seals(fd);
    show("    ftruncate(fd, 0)", ftruncate(fd, 0));
    show("    ftruncate(fd, 128 KiB)", ftruncate(fd, 2 * sz));
    munmap(w, sz), close(ro), close(fd);

    printf("C. F_SEAL_WRITE\n");
    fd = new_memfd(MFD_CLOEXEC | MFD_ALLOW_SEALING);
    w = map(" 9. mmap RW SHARED", fd, rw, MAP_SHARED);
    add("    F_ADD_SEALS F_SEAL_WRITE", fd, F_SEAL_WRITE);
    munmap(w, sz);
    r = map("    munmap it, mmap R SHARED (rw fd)", fd, PROT_READ, MAP_SHARED);
    add("    F_ADD_SEALS F_SEAL_WRITE", fd, F_SEAL_WRITE);
    munmap(r, sz);
    add("10. munmap it, F_ADD_SEALS F_SEAL_WRITE", fd, F_SEAL_WRITE);
    seals(fd);
    show("    write(fd)", write(fd, "x", 1));
    map("    mmap RW SHARED", fd, rw, MAP_SHARED);
    r = map("    mmap R SHARED", fd, PROT_READ, MAP_SHARED);
    show("    mprotect(RW) of that mapping", mprotect(r, sz, rw));
    munmap(r, sz), close(fd);

    printf("D. F_SEAL_FUTURE_WRITE\n");
    fd = new_memfd(MFD_CLOEXEC | MFD_ALLOW_SEALING);
    w = map("11. mmap RW SHARED", fd, rw, MAP_SHARED);
    w[0] = 'A';
    add("    F_ADD_SEALS F_SEAL_FUTURE_WRITE", fd, F_SEAL_FUTURE_WRITE);
    seals(fd);
    w[0] = 'B';
    r = map("    mmap R SHARED", fd, PROT_READ, MAP_SHARED);
    printf("    old RW mapping wrote 'B', new reader reads '%c'\n", r[0]);
    map("    mmap RW SHARED", fd, rw, MAP_SHARED);
    show("    write(fd)", write(fd, "x", 1));
    up = reopen("    reopen /proc/self/fd/N O_RDWR", fd, O_RDWR);
    map("    new fd: mmap RW SHARED", up, rw, MAP_SHARED);
    show("    new fd: write()", write(up, "x", 1));
    munmap(w, sz), munmap(r, sz), close(up), close(fd);

    printf("E. other seals\n");
    fd = new_memfd(MFD_CLOEXEC | MFD_ALLOW_SEALING);
    add("12. F_ADD_SEALS F_SEAL_GROW", fd, F_SEAL_GROW);
    seals(fd);
    show("    ftruncate(fd, 128 KiB)", ftruncate(fd, 2 * sz));
    show("    pwrite 1 byte at offset 64 KiB", pwrite(fd, "x", 1, sz));
    add("13. F_ADD_SEALS F_SEAL_SEAL", fd, F_SEAL_SEAL);
    seals(fd);
    add("    F_ADD_SEALS F_SEAL_SHRINK", fd, F_SEAL_SHRINK);
    close(fd);
    fd = new_memfd(MFD_CLOEXEC);
    printf("14. memfd without MFD_ALLOW_SEALING\n");
    seals(fd);
    add("    F_ADD_SEALS F_SEAL_SHRINK", fd, F_SEAL_SHRINK);
    close(fd);
    fd = shm_open("/security_shm", O_CREAT | O_EXCL | O_RDWR, 0600);
    show("15. shm_open(\"/security_shm\")", fd);
    seals(fd);
    add("    F_ADD_SEALS F_SEAL_SHRINK", fd, F_SEAL_SHRINK);
    close(fd);
    show("    shm_unlink(\"/security_shm\")", shm_unlink("/security_shm"));
    fd = new_memfd(MFD_CLOEXEC | MFD_NOEXEC_SEAL);
    printf("16. memfd with MFD_NOEXEC_SEAL\n");
    fstat(fd, &st);
    printf("    memfd inode mode = %03o\n", st.st_mode & 0777);
    seals(fd);
    show("    fchmod(fd, 0766)", fchmod(fd, 0766));
    show("    fchmod(fd, 0600)", fchmod(fd, 0600));
    close(fd);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra seals.cpp -o /tmp/seals && /tmp/seals
# -> A. read-only fd
# ->  1. writer: mmap RW SHARED                   -> ok
# ->     memfd inode mode = 777
# ->  2. open /proc/self/fd/N O_RDONLY            -> ok
# ->  3. ro: mmap RW SHARED                       -> EACCES
# ->  4. ro: mmap R SHARED                        -> ok
# ->     ro: mprotect(RW) of that mapping         -> EACCES
# ->  5. ro: mmap RW PRIVATE                      -> ok
# ->     private copy wrote 'P', writer reads 'A'
# ->  6. ro: reopen /proc/self/fd/N O_RDWR        -> ok
# ->     new fd: mmap RW SHARED                   -> ok
# ->     new fd wrote 'Q', writer reads 'Q'
# -> B. shrink
# ->  7. reader: load offset 0 = 'Q'
# ->     writer: ftruncate(fd, 0)                 -> ok
# ->     reader: load offset 0 -> SIGBUS BUS_ADRERR, offset 0
# ->  8. ftruncate(fd, 64 KiB)                    -> ok
# ->     F_ADD_SEALS F_SEAL_SHRINK                -> ok
# ->     F_GET_SEALS = 0x02 SHRINK
# ->     ftruncate(fd, 0)                         -> EPERM
# ->     ftruncate(fd, 128 KiB)                   -> ok
# -> C. F_SEAL_WRITE
# ->  9. mmap RW SHARED                           -> ok
# ->     F_ADD_SEALS F_SEAL_WRITE                 -> EBUSY
# ->     munmap it, mmap R SHARED (rw fd)         -> ok
# ->     F_ADD_SEALS F_SEAL_WRITE                 -> EBUSY
# -> 10. munmap it, F_ADD_SEALS F_SEAL_WRITE      -> ok
# ->     F_GET_SEALS = 0x08 WRITE
# ->     write(fd)                                -> EPERM
# ->     mmap RW SHARED                           -> EPERM
# ->     mmap R SHARED                            -> ok
# ->     mprotect(RW) of that mapping             -> EACCES
# -> D. F_SEAL_FUTURE_WRITE
# -> 11. mmap RW SHARED                           -> ok
# ->     F_ADD_SEALS F_SEAL_FUTURE_WRITE          -> ok
# ->     F_GET_SEALS = 0x10 FUTURE_WRITE
# ->     mmap R SHARED                            -> ok
# ->     old RW mapping wrote 'B', new reader reads 'B'
# ->     mmap RW SHARED                           -> EPERM
# ->     write(fd)                                -> EPERM
# ->     reopen /proc/self/fd/N O_RDWR            -> ok
# ->     new fd: mmap RW SHARED                   -> EPERM
# ->     new fd: write()                          -> EPERM
# -> E. other seals
# -> 12. F_ADD_SEALS F_SEAL_GROW                  -> ok
# ->     F_GET_SEALS = 0x04 GROW
# ->     ftruncate(fd, 128 KiB)                   -> EPERM
# ->     pwrite 1 byte at offset 64 KiB           -> EPERM
# -> 13. F_ADD_SEALS F_SEAL_SEAL                  -> ok
# ->     F_GET_SEALS = 0x05 SEAL GROW
# ->     F_ADD_SEALS F_SEAL_SHRINK                -> EPERM
# -> 14. memfd without MFD_ALLOW_SEALING
# ->     F_GET_SEALS = 0x01 SEAL
# ->     F_ADD_SEALS F_SEAL_SHRINK                -> EPERM
# -> 15. shm_open("/security_shm")                -> ok
# ->     F_GET_SEALS = 0x01 SEAL
# ->     F_ADD_SEALS F_SEAL_SHRINK                -> EPERM
# ->     shm_unlink("/security_shm")              -> ok
# -> 16. memfd with MFD_NOEXEC_SEAL
# ->     memfd inode mode = 666
# ->     F_GET_SEALS = 0x20 EXEC
# ->     fchmod(fd, 0766)                         -> EPERM
# ->     fchmod(fd, 0600)                         -> ok
```

</details>

- **Phần A, fd chỉ đọc.** Fd mở lại qua `/proc/self/fd/N` với `O_RDONLY` không map ghi được (`EACCES`), và mapping chỉ đọc không `mprotect()` lên ghi được (`EACCES`). Mapping `MAP_PRIVATE` với quyền ghi thì được, nhưng đó là bản copy-on-write riêng: ghi `P` vào đó, bên ghi vẫn đọc `A`. Bước 6 của lab là lỗ hổng: mở lại `/proc/self/fd/N` với `O_RDWR` thành công, vì kernel chỉ kiểm mode 0777 của inode chứ không nhìn quyền của fd cũ (đoạn **Fd chỉ đọc** ở trên). Fd mới map ghi được, và bên ghi đọc thấy `Q`.
- **Phần B, thu nhỏ.** Bên đọc đọc được `Q`. Bên ghi `ftruncate(fd, 0)`, kernel gỡ page khỏi mọi mapping ([`shmem_setattr()`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L1177-L1202) gọi `unmap_mapping_range()`), và lần đọc tiếp theo của bên đọc nhận `SIGBUS`. Có `F_SEAL_SHRINK` rồi thì thu nhỏ nhận `EPERM`, còn nới rộng vẫn được.
- **Phần C, `F_SEAL_WRITE`.** Đặt seal khi còn mapping ghi được thì nhận `EBUSY`. Lần thử thứ hai ở bước 9 của lab cho thấy một mapping `PROT_READ` từ fd `O_RDWR` cũng chặn seal này. Mapping đó vẫn có cờ `VM_MAYWRITE`, tức có thể `mprotect()` lên ghi, nên kernel đếm nó là mapping ghi được ([`mmap_region()`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2826-L2838), [`mapping_deny_writable()`](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L585-L589)). Gỡ hết mapping thì seal được. Sau đó `write()` và map ghi nhận `EPERM`, map đọc thì được, nhưng không `mprotect()` lên ghi được ([`seal_check_write()`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L4123-L4145) xóa `VM_MAYWRITE`).
- **Phần D, `F_SEAL_FUTURE_WRITE`.** Seal được dù đang có mapping ghi được. Mapping cũ ghi `B` và một mapping đọc mới thấy `B`. Mọi đường ghi mới đều nhận `EPERM`, kể cả qua fd `O_RDWR` mở lại từ `/proc`, vì seal nằm trên inode chứ không trên fd. Đây là seal hợp với bên tạo dữ liệu: nó giữ mapping ghi của mình, còn mọi bên nhận chỉ đọc được.
- **Phần E, các seal khác.** Có `F_SEAL_GROW` thì nới rộng và ghi quá cuối file nhận `EPERM`. Có `F_SEAL_SEAL` thì không thêm seal nào được nữa. memfd không có `MFD_ALLOW_SEALING`, và object tạo bằng `shm_open()`, đều bắt đầu với `F_SEAL_SEAL`. Ở bước 16 của lab, memfd tạo với `MFD_NOEXEC_SEAL` có mode 666, tức 0777 bỏ ba bit exec, và chỉ có seal `EXEC`. `fchmod()` thêm bit exec nhận `EPERM`, còn `fchmod()` chỉ đổi bit đọc ghi thì được.

**Double fetch.** Seal không cấm bên kia ghi vào nội dung. Nếu bên nhận đọc một trường như độ dài từ shared memory, kiểm nó, rồi đọc lại để dùng, thì bên kia có thể đổi giá trị giữa hai lần đọc. Lỗi này gọi là double fetch, một dạng TOCTOU (time-of-check to time-of-use).

Chương trình dưới đây cho một process liên tục ghi độ dài 16 rồi 1048576 vào shared memory. Process kia làm đúng mẫu sai: đọc độ dài, kiểm nó không quá 64, rồi đọc lại. Hai process được ghim vào CPU 0 và CPU 2, thuộc hai P-core khác nhau. Chương trình đếm số lần mà lần đọc thứ hai khác lần đọc đã qua kiểm:

<details>
<summary>Code</summary>

```cpp
// Double fetch: a reader checks a length in shared memory, then loads it again.
// A writer on another core flips it between 16 and 1 MiB; count how often the
// second load is not the value that passed the check. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra double_fetch.cpp -o /tmp/double_fetch && /tmp/double_fetch
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof set, &set);
}

int main() {
    const int runs = 5, loads = 10000000;
    auto *page = static_cast<uint32_t *>(mmap(nullptr, 4096,
        PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    volatile uint32_t *len = page;
    long passed[runs], changed[runs];
    for (int run = 0; run < runs; ++run) {
        *len = 16;
        pid_t pid = fork();
        if (pid == 0) {
            pin(0);
            for (;;) *len = 1048576, *len = 16;
        }
        pin(2);
        while (*len != 1048576) {}
        passed[run] = changed[run] = 0;
        for (int i = 0; i < loads; ++i) {
            uint32_t a = *len;
            if (a <= 64) {
                ++passed[run];
                uint32_t b = *len;
                if (b != a) ++changed[run];
            }
        }
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
    }
    auto stat = [&](const char *what, long *v) {
        std::sort(v, v + runs);
        printf("%s: median %ld [%ld-%ld]\n", what, v[runs / 2], v[0], v[runs - 1]);
    };
    printf("runs: %d, checks per run: %d\n", runs, loads);
    stat("first load <= 64 (check passed)", passed);
    stat("second load != first (1 MiB copy)", changed);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra double_fetch.cpp -o /tmp/double_fetch && /tmp/double_fetch
# -> runs: 5, checks per run: 10000000
# -> first load <= 64 (check passed): median 320594 [97233-1659900]
# -> second load != first (1 MiB copy): median 499 [214-532]
LC_ALL=C lscpu -e=CPU,CORE | awk 'NR == 1 || $1 == 0 || $1 == 2'
# -> CPU CORE
# ->   0    0
# ->   2    1
cat /sys/devices/cpu_core/cpus
# -> 0-11
```

</details>

Mỗi lần chạy có 10 triệu lần kiểm. Số lần qua kiểm, tức lần đọc đầu thấy 16, có median khoảng 0.32 triệu, từ 0.10 tới 1.66 triệu. Trong số đó, lần đọc thứ hai thấy giá trị khác ở median 499 lần, từ 214 tới 532 lần. Hai con số phụ thuộc thời điểm hai core chuyển cache line chứa độ dài cho nhau (mục 2 của [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md)), nên đổi nhiều giữa các lần chạy. Điều cần đọc là lần đọc thứ hai khác lần đầu ở cả 5 lần chạy.

Hai lệnh cuối của Output cho thấy CPU 0 và CPU 2 thuộc hai core khác nhau, và cả hai nằm trong danh sách CPU của PMU `cpu_core`. Đó là tên kernel đặt cho loại core lớn (`hybrid_big`), tức P-core, trên CPU hybrid của Intel ([`intel_hybrid_pmu_type_map`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/events/intel/core.c#L6051-L6054)).

Lab chỉ đếm, không chép gì. Trong code thật dùng độ dài này cho `memcpy()` vào bộ đệm 64 byte, mỗi lần như vậy là một lần chép 1 MiB, tức tràn bộ đệm. Cách làm đúng là đọc trường đó đúng một lần vào biến local, kiểm biến local, rồi chỉ dùng biến local.

## 7. Ứng dụng trên Linux

### 7.1. Vùng nhớ chia sẻ của Chromium

**Bài toán.** Browser process của Chromium gửi cho các renderer process những khối dữ liệu lớn. Renderer chạy trong sandbox và phải được coi là có thể đã bị chiếm quyền. Browser cần ba điều. Renderer không được ghi vào vùng mà browser chỉ cho đọc. Renderer không được thu nhỏ object để browser nhận `SIGBUS`. Và việc tạo vùng nhớ không được hỏng trong container, nơi `/dev/shm` thường chỉ rộng 64 MiB.

**Cách làm.** Chromium 155 tạo vùng nhớ bằng memfd, khóa kích thước bằng seal, và chỉ gửi đi một fd chỉ đọc. Hình dưới là đường đi của một `ReadOnlySharedMemoryRegion`, loại vùng mà chỉ process tạo ra nó được ghi:

<p align="center">
  <img src="images/chromium_region.svg" alt="Browser tạo memfd, seal kích thước, mở thêm fd chỉ đọc qua /proc, giữ mapping ghi, rồi gửi fd chỉ đọc cho renderer">
</p>

1. **Tạo memfd.** `CreateAnonymousRegion()` gọi `memfd_create()` với `MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_NOEXEC_SEAL`. Kernel trước 6.3 trả `EINVAL` cho cờ cuối, nên Chromium nhớ điều đó và gọi lại không có nó ([dòng 88-108](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L88-L108)).
2. **Khóa kích thước.** Sau `ftruncate()`, Chromium đặt `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL` ([dòng 114-128](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L114-L128)). Comment ở đó nói lý do: *"no holder of a descriptor for this region - including less trusted processes it is later shared with - can shrink the file and make other processes fault on access, or grow it. F_SEAL_SEAL keeps anyone from adding write seals later, which would make future mappings fail."*
3. **Mở thêm fd chỉ đọc.** Với vùng ghi được, Chromium mở `/proc/self/fd/N` với `O_RDONLY | O_CLOEXEC`, được fd thứ hai trỏ tới cùng memfd ([dòng 130-147](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L130-L147)). Comment ghi: *"A memfd has no name, but procfs can reopen it. This is the only step that needs filesystem access; processes without it get their writable regions from a broker."*
4. **Map để ghi.** `ReadOnlySharedMemoryRegion::Create()` map vùng nhớ ([`read_only_shared_memory_region.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/read_only_shared_memory_region.cc#L24-L36)). Vùng lúc đó còn ở chế độ ghi được, nên `MapAt()` xin quyền ghi ([`platform_shared_memory_region.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region.cc#L86-L87)), và mapping có `PROT_READ | PROT_WRITE` và `MAP_SHARED` ([`platform_shared_memory_mapper_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_mapper_posix.cc#L15-L30)). Browser giữ mapping này.
5. **Bỏ fd ghi.** Sau đó `Create()` gọi `ConvertToReadOnly()` ([dòng 37-42](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/read_only_shared_memory_region.cc#L37-L42)). Hàm này đóng fd ghi và chỉ giữ fd chỉ đọc ([dòng 238-249](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L238-L249)). Từ đây, mapping ghi trong browser là đường ghi duy nhất vào vùng nhớ.
6. **Kiểm fd nhận được.** Renderer nhận fd chỉ đọc qua IPC, rồi kiểm `fcntl(F_GETFL) & O_ACCMODE` đúng là `O_RDONLY` ([dòng 51-64](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L51-L64)).
7. **Map chỉ đọc.** Renderer map với `PROT_READ` và `MAP_SHARED` ([`platform_shared_memory_mapper_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_mapper_posix.cc#L15-L30)).

Lab ở mục 6.2 chạy lại các bước này trên một memfd. Renderer cầm fd chỉ đọc thì map ghi nhận `EACCES` (bước 3 của lab ở mục 6.2). Nó không thu nhỏ được object vì `F_SEAL_SHRINK` (bước 8 của lab). Nó cũng không thêm được seal ghi để phá các mapping sau, vì `F_SEAL_SEAL` (bước 13 của lab). Bước 6 của lab cho thấy vì sao cần sandbox: không có sandbox, chính fd chỉ đọc mở lại được với `O_RDWR` qua `/proc`.

Chromium chọn memfd thay cho file trong `/dev/shm` vì đúng điều mục 2.4 đo được. Comment ở [dòng 74-87](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L74-L87) viết: *"memfd pages live on the kernel-internal shmem mount, which has no size limit that could turn a later page fault into SIGBUS the way a full /dev/shm does ... container runtimes commonly provide a 64 MiB /dev/shm, which is what --disable-dev-shm-usage exists to work around."* Khi không có memfd, vì kernel cũ hơn 3.17 hay seccomp chặn, Chromium tạo file bằng `mkstemp()` trong `/dev/shm`, xóa tên ngay, rồi gọi `fallocate()` để không hỏng về sau ([dòng 300-364](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc#L300-L364), [`mkstemp()`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/files/file_util_posix.cc#L690), [`AllocateFileRegion()`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/files/file_util_posix.cc#L1234-L1306)). Cờ `--disable-dev-shm-usage` đổi thư mục đó sang thư mục tạm thường ([`GetShmemTempDir()`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/files/file_util_posix.cc#L1438-L1457)).

### 7.2. Khóa data directory của PostgreSQL

**Bài toán.** Hai server PostgreSQL chạy trên cùng một data directory sẽ ghi đè dữ liệu của nhau. File `postmaster.pid` ghi PID của server, nhưng PID chưa đủ để chặn server thứ hai. Postmaster, process cha của mọi backend, có thể bị `kill -9` trong khi các backend con của nó vẫn chạy và vẫn ghi vào dữ liệu. Lúc đó PID trong file đã chết, và một phép kiểm chỉ dựa vào PID sẽ cho server mới chạy chồng lên các backend cũ. Comment trong [`miscinit.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/utils/init/miscinit.c#L1327-L1361) tả đúng tình huống này: *"it could be that the postmaster crashed (or more likely was kill -9'd by a clueless admin) but has left orphan backends behind."*

**Cách làm.** PostgreSQL 16.2 dùng bộ đếm `shm_nattch` của một segment SysV làm khóa. Hình dưới là bốn thời điểm: server đang chạy, postmaster bị `kill -9`, server mới khởi động khi backend cũ còn sống, và server mới khởi động khi backend cũ đã chết:

<p align="center">
  <img src="images/postgres_interlock.svg" alt="Postmaster và các backend cùng map segment SysV, nattch đếm số process; sau kill -9 postmaster, backend còn lại giữ nattch lớn hơn 0 nên server mới từ chối chạy; khi backend cũ đã chết, server mới xóa segment cũ và khởi động">
</p>

1. **Vùng nhớ chính** là `mmap(PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS)` ([`CreateAnonymousSegment()`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L597-L659), [`PG_MMAP_FLAGS`](https://github.com/postgres/postgres/blob/REL_16_2/src/include/portability/mem.h#L28-L41)). Backend thừa hưởng nó qua `fork()` (mục 3.1).
2. **Segment SysV chỉ để khóa.** Comment đầu [`sysv_shmem.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L41-L48) ghi: *"we normally allocate only a very small amount of System V shared memory, and only for the purposes of providing an interlock to protect the data directory."* Segment chỉ dài `sizeof(PGShmemHeader)` ([dòng 728-740](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L728-L740)). Key của segment bắt đầu từ inode của data directory ([dòng 748](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L748)), và bước 4 nói khi nào nó tăng. Segment tạo với `IPC_CREAT | IPC_EXCL | 0600` ([dòng 155](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L155)). Header trong segment ghi PID của server, một số magic, thiết bị và inode của data directory ([dòng 828-835](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L828-L835)). Key và shmid được ghi vào dòng 7 của `postmaster.pid` ([dòng 263-273](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L263-L273)). Backend thừa hưởng cả mapping của segment này qua `fork()` ([dòng 862-868](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L862-L868)), nên `nattch` bằng số process còn sống của server.
3. **Kiểm `postmaster.pid`.** Lúc khởi động, `CreateLockFile()` đọc `postmaster.pid`. PID còn sống thì server dừng ngay ([dòng 1302-1323](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/utils/init/miscinit.c#L1302-L1323)). PID đã chết thì nó xét segment ghi ở dòng 7 bằng [`PGSharedMemoryIsInUse()`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L316-L331). Hàm này gọi `PGSharedMemoryAttach()`. `PGSharedMemoryAttach()` gọi `shmctl(IPC_STAT)`, attach thử, kiểm magic, thiết bị và inode, rồi quyết định bằng một dòng ([dòng 447-452](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L447-L452)):

   ```c
   return shmStat.shm_nattch == 0 ? SHMSTATE_UNATTACHED : SHMSTATE_ATTACHED;
   ```

   `SHMSTATE_ATTACHED` nghĩa là còn backend cũ, và server dừng với lỗi *"pre-existing shared memory block (key %lu, ID %lu) is still in use"* ([miscinit.c dòng 1355-1361](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/utils/init/miscinit.c#L1355-L1361)). Trạng thái khác thì server xóa `postmaster.pid` cũ và đi tiếp ([dòng 1365-1370](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/utils/init/miscinit.c#L1365-L1370)).
4. **Tìm key cho segment mới.** [`PGSharedMemoryCreate()`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L743-L822) thử tạo segment với `IPC_CREAT | IPC_EXCL`, bắt đầu từ key bằng inode của data directory. Key đã có segment thì nó xét segment đó bằng `PGSharedMemoryAttach()`, rồi làm theo kết quả:
   - `SHMSTATE_ATTACHED`: còn process map segment, nên dừng với cùng thông điệp lỗi như bước 3 ([dòng 779-788](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L779-L788)).
   - `SHMSTATE_FOREIGN`, tức *"exists, but not pertinent to DataDir"* ([dòng 88](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L88)): thử key kế tiếp ([dòng 801-802](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L801-L802)).
   - `SHMSTATE_UNATTACHED`: segment cũ của chính data directory này mà không còn ai map, nên xóa nó bằng `IPC_RMID` rồi thử tạo lại cùng key ([dòng 803-820](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L803-L820)).
5. **Vùng nhớ động** cho truy vấn song song nằm trong `/dev/shm/PostgreSQL.<số>`, tạo bằng `shm_open()` với `O_CREAT | O_EXCL` ([`dsm_impl.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/ipc/dsm_impl.c#L221-L259)). Sau `shm_open()`, PostgreSQL gọi `posix_fallocate()` chứ không chỉ `ftruncate()`, vì đúng lý do ở mục 2.4: *"Accessing memory backed by a hole causes tmpfs to allocate pages, which fails with SIGBUS if there is no more tmpfs space available. So we ask tmpfs to allocate pages here, so we can fail gracefully with ENOSPC now rather than risking SIGBUS later."* ([dòng 367-384](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/ipc/dsm_impl.c#L367-L384)).

`shm_nattch` hợp làm khóa vì kernel giữ nó, nó đúng bằng số process còn map segment, và nó vẫn đúng sau khi postmaster chết. Comment đầu [`sysv_shmem.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c#L6-L10) nói đúng lý do giữ segment SysV: *"We still require a SysV shmem block to exist, though, because mmap'd shmem provides no way to find out how many processes are attached, which we need for interlocking purposes."*

Chương trình dưới đây làm lại quyết định này ở quy mô nhỏ, theo đúng các bước của PostgreSQL 16.2. Server S1 tạo segment và một backend B1. S1 bị `kill -9` trong khi B1 còn chạy, rồi S2 thử khởi động. Sau đó B1 bị kill, và S3 thử khởi động. Comment trong code ghi hàm nào ứng với bước 3 và bước 4:

<details>
<summary>Code</summary>

```cpp
// PostgreSQL 16.2 data-directory interlock in miniature: postmaster.pid keeps
// the SysV key and shmid; a new server refuses to start while shm_nattch of
// the old segment is above 0 (orphaned backends) and recycles it at 0.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pg_interlock.cpp -o /tmp/pg_interlock && /tmp/pg_interlock
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *data_dir = "pgdata";
static const char *lock_file = "pgdata/postmaster.pid";
static const int pg_magic = 679834894;

struct shmem_header {  // PGShmemHeader, 56 bytes on x86-64
    int magic;
    pid_t creator_pid;
    size_t total_size;
    size_t free_offset;
    unsigned dsm_control;
    void *index;
    dev_t device;
    ino_t inode;
};

enum shm_state { st_enoent, st_foreign, st_unattached, st_attached, st_failure };

struct report { pid_t backend; int shmid; };

// PGSharedMemoryAttach(), used by steps 3 and 4: IPC_STAT, attach, check
// magic and data directory
static shm_state shmem_attach(int shmid, shmid_ds &ds) {
    if (shmctl(shmid, IPC_STAT, &ds) < 0) {
        if (errno == EINVAL) return st_enoent;
        if (errno == EACCES) return st_foreign;
        return st_failure;
    }
    struct stat st;
    if (stat(data_dir, &st) < 0) return st_failure;
    auto *hdr = static_cast<shmem_header *>(shmat(shmid, nullptr, 0));
    if (hdr == reinterpret_cast<void *>(-1)) {
        if (errno == EINVAL) return st_enoent;
        if (errno == EACCES) return st_foreign;
        return st_failure;
    }
    shm_state s = st_attached;
    if (hdr->magic != pg_magic || hdr->device != st.st_dev || hdr->inode != st.st_ino)
        s = st_foreign;
    else if (ds.shm_nattch == 0)
        s = st_unattached;
    shmdt(hdr);
    return s;
}

static void server(const char *name, int report_fd) {
    sigset_t term;
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigprocmask(SIG_BLOCK, &term, nullptr);

    // Step 3, CreateLockFile(): old postmaster.pid, line 1 = PID, line 7 = key
    // and shmid
    char buf[256] = {};
    int fd = open(lock_file, O_RDONLY);
    if (fd >= 0) {
        if (read(fd, buf, sizeof buf - 1) < 0) _exit(2);
        close(fd);
        pid_t old_pid = atoi(buf);
        if (kill(old_pid, 0) == 0 || (errno != ESRCH && errno != EPERM)) {
            printf("%s: old PID alive: FATAL lock file exists\n", name);
            _exit(1);
        }
        printf("%s: old PID %s, ", name, strerrorname_np(errno));
        char *p = buf;
        for (int line = 1; line < 7 && p; ++line) {
            p = strchr(p, '\n');
            if (p) ++p;
        }
        unsigned long old_key, old_id;
        shmid_ds ds{};
        if (p && sscanf(p, "%lu %lu", &old_key, &old_id) == 2) {
            shm_state s = shmem_attach(old_id, ds);
            printf("old id %lu nattch %lu: ", old_id, ds.shm_nattch);
            if (s == st_attached || s == st_failure) {
                printf("FATAL in use\n");
                _exit(1);
            }
        }
        unlink(lock_file);
    } else {
        printf("%s: no postmaster.pid; ", name);
    }

    // Step 4, PGSharedMemoryCreate(): first key = inode of the data directory
    struct stat st;
    stat(data_dir, &st);
    key_t key = st.st_ino;
    int shmid;
    shmem_header *hdr;
    for (;;) {
        shmid = shmget(key, sizeof(shmem_header), IPC_CREAT | IPC_EXCL | 0600);
        if (shmid >= 0) {
            hdr = static_cast<shmem_header *>(shmat(shmid, nullptr, 0));
            break;
        }
        int old_id = shmget(key, sizeof(shmem_header), 0);
        shmid_ds ds{};
        shm_state s = st_foreign;
        if (old_id >= 0) s = shmem_attach(old_id, ds);
        if (s == st_attached || s == st_failure) {
            printf("FATAL key %#x still in use\n", (unsigned)key);
            _exit(1);
        }
        if (s == st_foreign) {
            ++key;
        } else if (s == st_unattached) {
            int rc = shmctl(old_id, IPC_RMID, nullptr);
            printf("IPC_RMID %s; ", rc == 0 ? "ok" : strerrorname_np(errno));
            if (rc < 0) ++key;
        }
    }
    *hdr = shmem_header{pg_magic, getpid(), sizeof(shmem_header),
                        sizeof(shmem_header), 0, nullptr, st.st_dev, st.st_ino};

    fd = open(lock_file, O_WRONLY | O_CREAT | O_EXCL, 0600);
    dprintf(fd, "%d\n\n\n\n\n\n%9lu %9lu\n", getpid(),
            (unsigned long)key, (unsigned long)shmid);  // lines 2-6 left empty
    close(fd);

    fflush(stdout);
    pid_t backend = fork();  // the backend inherits the attachment
    if (backend == 0) {
        sigprocmask(SIG_UNBLOCK, &term, nullptr);
        for (;;) pause();
    }
    shmid_ds ds{};
    shmctl(shmid, IPC_STAT, &ds);
    printf("key %#x -> id %d, %zu bytes, nattch %lu: started\n",
           (unsigned)key, shmid, ds.shm_segsz, ds.shm_nattch);
    report r{backend, shmid};
    if (write(report_fd, &r, sizeof r) != sizeof r) _exit(2);

    int sig;
    sigwait(&term, &sig);  // clean shutdown: backend first, then the segment
    kill(backend, SIGTERM);
    waitpid(backend, nullptr, 0);
    shmdt(hdr);
    shmctl(shmid, IPC_RMID, nullptr);
    unlink(lock_file);
    _exit(0);
}

static pid_t start(const char *name, report &r) {
    int p[2];
    if (pipe(p) < 0) exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        server(name, p[1]);
    }
    close(p[1]);
    if (read(p[0], &r, sizeof r) != sizeof r) {  // refused: pipe closed
        waitpid(pid, nullptr, 0);
        pid = 0;
    }
    close(p[0]);
    return pid;
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    prctl(PR_SET_CHILD_SUBREAPER, 1);  // orphaned backends come to us
    mkdir(data_dir, 0700);

    report r1{}, r2{}, r3{};
    pid_t s1 = start("S1", r1);
    kill(s1, SIGKILL);  // server crash; backend B1 keeps running
    waitpid(s1, nullptr, 0);
    start("S2", r2);
    kill(r1.backend, SIGKILL);
    waitpid(r1.backend, nullptr, 0);
    pid_t s3 = start("S3", r3);

    kill(s3, SIGTERM);
    waitpid(s3, nullptr, 0);
    shmid_ds ds;
    int stat_errno = shmctl(r3.shmid, IPC_STAT, &ds) == 0 ? 0 : errno;
    int file_errno = access(lock_file, F_OK) == 0 ? 0 : errno;
    printf("S3 stopped: IPC_STAT id %d: %s, postmaster.pid: %s\n", r3.shmid,
           stat_errno ? strerrorname_np(stat_errno) : "exists",
           file_errno ? strerrorname_np(file_errno) : "exists");
    rmdir(data_dir);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pg_interlock.cpp -o /tmp/pg_interlock && /tmp/pg_interlock
# -> S1: no postmaster.pid; key 0x78162 -> id 54, 56 bytes, nattch 2: started
# -> S2: old PID ESRCH, old id 54 nattch 1: FATAL in use
# -> S3: old PID ESRCH, old id 54 nattch 0: IPC_RMID ok; key 0x78162 -> id 55, 56 bytes, nattch 2: started
# -> S3 stopped: IPC_STAT id 55: EINVAL, postmaster.pid: ENOENT
```

</details>

- **S1.** Chưa có `postmaster.pid`. Key `0x78162` là inode của thư mục `pgdata`, ép kiểu về `key_t`. Segment dài 56 byte, đúng `sizeof(PGShmemHeader)` trên x86-64, và `nattch` là 2: S1 cộng B1.
- **S2.** PID của S1 đã chết (`ESRCH` từ `kill(pid, 0)`), nhưng segment cũ còn `nattch` 1 vì B1 vẫn map nó. S2 từ chối khởi động ngay ở bước 3, như PostgreSQL in lỗi *"still in use"*.
- **S3.** B1 đã chết, `nattch` về 0, nên bước 3 cho qua. Ở bước 4, key `0x78162` vẫn thuộc segment cũ, giờ không còn ai map. S3 xóa segment đó (`IPC_RMID`) rồi tạo segment mới cùng key, shmid mới 55. `nattch` 2 là S3 cộng backend mới của nó, như S1.
- **S3 dừng.** S3 `shmdt()` rồi `IPC_RMID`, nên segment 55 không còn (`EINVAL` từ `IPC_STAT`), và `postmaster.pid` đã bị xóa.

### 7.3. Buffer của client trong Wayland

**Bài toán.** Client Wayland vẽ cửa sổ của mình vào một vùng nhớ, thường là memfd, rồi gửi fd cho compositor bằng request `wl_shm.create_pool`. Compositor *"will mmap size bytes of the passed file descriptor"* ([`wayland.xml`](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/protocol/wayland.xml#L439-450)) và đọc pixel từ đó để ghép màn hình. Client vẫn giữ fd, nên có thể thu nhỏ file bất cứ lúc nào, do lỗi hay cố ý. Compositor đọc vào phần đã bị cắt thì nhận `SIGBUS`, và cả phiên đồ họa chết theo nó.

**Cách làm.** libwayland-server 1.23.0 có hai lớp bảo vệ. Hình dưới là đường đi của một lần đọc pixel:

<p align="center">
  <img src="images/wayland_sigbus.svg" alt="Compositor đọc pool của client: có F_SEAL_SHRINK thì đọc thẳng; không có thì handler SIGBUS map page 0 đè lên pool, lần đọc chạy lại ra 0, và client bị ngắt kết nối">
</p>

1. **Seal.** Khi tạo pool, compositor hỏi `F_GET_SEALS`. Có `F_SEAL_SHRINK` và file đủ dài thì `SIGBUS` không thể xảy ra, và cờ `sigbus_is_impossible` được bật ([dòng 328-339](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L328-339)). Pool được map với `PROT_READ | PROT_WRITE` và `MAP_SHARED` ([dòng 345-347](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L345-347)).
2. **Bọc mỗi lần đọc.** Compositor gọi `wl_shm_buffer_begin_access()` trước khi đọc pixel và `wl_shm_buffer_end_access()` sau khi đọc xong. Tài liệu của hàm ghi: *"In order to make the compositor robust against clients that change the size of the underlying file or lie about its size, you should protect access to the buffer by calling this function before reading from the memory"* ([dòng 605-630](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L605-630)). Pool có `sigbus_is_impossible` thì hàm trả về ngay. Nếu không, nó cài handler cho `SIGBUS` một lần cho cả process, với `SA_SIGINFO | SA_NODEFER`, và ghi lại pool đang được đọc ([dòng 590-603](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L590-603), [dòng 647-665](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L647-665)).
3. **Handler.** `sigbus_handler()` kiểm `si_addr`. Địa chỉ nằm ngoài pool đang đọc thì handler cũ được cài lại và signal được phát lại. Nằm trong pool thì handler bật cờ `fallback_mapping_used`, rồi map page anonymous đè lên toàn bộ pool bằng `MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS` ([dòng 548-580](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L548-580)). Handler trả về, CPU chạy lại lệnh đọc vừa lỗi, và lần này đọc ra 0 từ page mới.
4. **Báo lỗi cho client.** `wl_shm_buffer_end_access()` thấy cờ đã bật thì gửi cho client lỗi giao thức `WL_SHM_ERROR_INVALID_FD` với thông điệp *"error accessing SHM buffer"* ([dòng 680-701](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c#L680-701)). Compositor sống tiếp, client bị ngắt kết nối.

Compositor cũng không tự thu nhỏ pool: request `resize` chỉ được nới rộng, và *"It is the client's responsibility to ensure that the file is at least as big as the new pool size"* ([`wayland.xml`](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/protocol/wayland.xml#L258-272)).

Chương trình dưới đây làm lại ba trường hợp, theo đúng logic của `wayland-shm.c`: compositor không có handler, compositor có handler của libwayland, và client đã đặt `F_SEAL_SHRINK`. Ở cả ba, client tạo memfd 16 KiB, ghi mẫu `0x5a`, gửi fd cho compositor, rồi thu nhỏ file về 0:

<details>
<summary>Code</summary>

```cpp
// Wayland 1.23.0 wl_shm in miniature: a client shrinks the memfd behind a
// mapped 16 KiB pool. Case 1: the compositor dies with SIGBUS. Case 2: the
// wl_shm SIGBUS handler maps zero pages over the pool and the compositor
// disconnects the client. Case 3: F_SEAL_SHRINK makes SIGBUS impossible.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra compositor.cpp -o /tmp/compositor && /tmp/compositor
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const int pool_size = 16 * 1024;

struct shm_pool { char *data; ssize_t size; bool sigbus_is_impossible; };

struct sigbus_data {
    shm_pool *current_pool;
    int access_count;
    int fallback_mapping_used;
    int si_code;      // for printing only
    long si_offset;   // for printing only
};
static thread_local sigbus_data sigbus;  // pthread_getspecific() in wl_shm

static const char *bus_code_name(int code) {
    if (code == BUS_ADRERR) return "BUS_ADRERR";
    if (code == BUS_ADRALN) return "BUS_ADRALN";
    if (code == BUS_OBJERR) return "BUS_OBJERR";
    return "other";
}

static void reraise_sigbus() {
    signal(SIGBUS, SIG_DFL);
    raise(SIGBUS);
}

static void sigbus_handler(int, siginfo_t *info, void *) {
    shm_pool *pool = sigbus.current_pool;
    char *addr = static_cast<char *>(info->si_addr);
    if (pool == nullptr || addr < pool->data || addr >= pool->data + pool->size) {
        reraise_sigbus();
        return;
    }
    sigbus.si_code = info->si_code;
    sigbus.si_offset = addr - pool->data;
    sigbus.fallback_mapping_used = 1;
    if (mmap(pool->data, pool->size, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, 0, 0) == MAP_FAILED)
        reraise_sigbus();
}

static void begin_access(shm_pool &pool) {
    if (pool.sigbus_is_impossible) return;
    static bool installed = false;  // pthread_once() in wl_shm
    if (!installed) {
        struct sigaction sa {};
        sa.sa_sigaction = sigbus_handler;
        sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGBUS, &sa, nullptr);
        installed = true;
    }
    sigbus.current_pool = &pool;
    sigbus.access_count++;
}

static void end_access(shm_pool &pool) {
    if (pool.sigbus_is_impossible) return;
    if (--sigbus.access_count == 0) {
        if (sigbus.fallback_mapping_used) {
            printf("  compositor: post_error INVALID_FD \"error accessing SHM buffer\""
                   ", client disconnected\n");
            sigbus.fallback_mapping_used = 0;
        }
        sigbus.current_pool = nullptr;
    }
}

static shm_pool create_pool(int fd, int size) {  // shm_create_pool()
    shm_pool pool{};
    int seals = fcntl(fd, F_GET_SEALS);
    if (seals == -1) seals = 0;
    struct stat st;
    if ((seals & F_SEAL_SHRINK) && fstat(fd, &st) >= 0)
        pool.sigbus_is_impossible = st.st_size >= size;
    pool.size = size;
    pool.data = static_cast<char *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                         MAP_SHARED, fd, 0));
    close(fd);
    return pool;
}

static void send_fd(int sock, int fd) {  // wl_shm.create_pool carries the fd
    char byte = 0, ctl[CMSG_SPACE(sizeof(int))] = {};
    iovec iov{&byte, 1};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    sendmsg(sock, &msg, 0);
}

static int recv_fd(int sock) {
    char byte, ctl[CMSG_SPACE(sizeof(int))];
    iovec iov{&byte, 1};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    recvmsg(sock, &msg, 0);
    int fd;
    memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&msg)), sizeof fd);
    return fd;
}

static void sync_send(int sock) { char b = 0; if (write(sock, &b, 1) != 1) _exit(2); }
static void sync_wait(int sock) { char b; if (read(sock, &b, 1) != 1) _exit(2); }

static void client(int sock, bool seal) {
    int fd = memfd_create("apps_pool", MFD_CLOEXEC | (seal ? MFD_ALLOW_SEALING : 0));
    static char pattern[pool_size];
    memset(pattern, 0x5a, sizeof pattern);
    if (ftruncate(fd, pool_size) < 0 || pwrite(fd, pattern, pool_size, 0) != pool_size)
        _exit(2);
    if (seal) fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);
    send_fd(sock, fd);
    sync_wait(sock);  // the compositor has mapped the pool
    int rc = ftruncate(fd, 0);
    printf("  client: ftruncate(fd, 0): %s\n", rc == 0 ? "ok" : strerrorname_np(errno));
    sync_send(sock);
    _exit(0);
}

static void compositor(int sock, bool use_access) {
    shm_pool pool = create_pool(recv_fd(sock), pool_size);
    sync_send(sock);
    sync_wait(sock);  // the client has called ftruncate
    if (use_access) begin_access(pool);
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(pool.data);
    printf("  compositor: sigbus_is_impossible %d, read 0x%08x at offset 0\n",
           pool.sigbus_is_impossible, v);
    if (sigbus.fallback_mapping_used)
        printf("  compositor: handler saw SIGBUS %s at pool offset %ld,"
               " fallback_mapping_used 1\n",
               bus_code_name(sigbus.si_code), sigbus.si_offset);
    if (use_access) end_access(pool);
    munmap(pool.data, pool.size);
    printf("  compositor: still running\n");
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    for (int c = 1; c <= 3; ++c) {
        printf("case %d\n", c);
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        pid_t cl = fork();
        if (cl == 0) client(sv[1], c == 3);
        if (c == 1) {  // no handler: run the compositor in its own process
            pid_t co = fork();
            if (co == 0) {
                compositor(sv[0], false);
                _exit(0);
            }
            int status;
            waitpid(co, &status, 0);
            if (WIFSIGNALED(status))
                printf("  compositor: killed by signal %d (SIG%s)\n",
                       WTERMSIG(status), sigabbrev_np(WTERMSIG(status)));
        } else {
            compositor(sv[0], true);
        }
        waitpid(cl, nullptr, 0);
        close(sv[0]);
        close(sv[1]);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra compositor.cpp -o /tmp/compositor && /tmp/compositor
# -> case 1
# ->   client: ftruncate(fd, 0): ok
# ->   compositor: killed by signal 7 (SIGBUS)
# -> case 2
# ->   client: ftruncate(fd, 0): ok
# ->   compositor: sigbus_is_impossible 0, read 0x00000000 at offset 0
# ->   compositor: handler saw SIGBUS BUS_ADRERR at pool offset 0, fallback_mapping_used 1
# ->   compositor: post_error INVALID_FD "error accessing SHM buffer", client disconnected
# ->   compositor: still running
# -> case 3
# ->   client: ftruncate(fd, 0): EPERM
# ->   compositor: sigbus_is_impossible 1, read 0x5a5a5a5a at offset 0
# ->   compositor: still running
```

</details>

- **Trường hợp 1, không có handler.** Compositor chết vì `SIGBUS` (signal 7) ngay lần đọc đầu.
- **Trường hợp 2, có handler.** Lần đọc lỗi `BUS_ADRERR` ở offset 0 của pool. Handler map page anonymous đè lên, lần đọc chạy lại ra `0x00000000`, và cờ `fallback_mapping_used` là 1. `end_access` gửi lỗi `INVALID_FD` cho client, còn compositor chạy tiếp.
- **Trường hợp 3, có `F_SEAL_SHRINK`.** `ftruncate(fd, 0)` của client nhận `EPERM`. Compositor bật `sigbus_is_impossible`, không cài handler, và đọc thẳng ra mẫu `0x5a5a5a5a`.

> Handler `SIGBUS` là của cả process. Tài liệu của `wl_shm_buffer_begin_access()` cảnh báo: *"this function will not work properly if the compositor is also installing its own handler for SIGBUS."*

## 8. Ứng dụng trên Windows

### 8.1. Section chỉ đọc của Chromium

**Bài toán.** Giống mục 7.1: browser trên Windows gửi vùng nhớ cho renderer, và renderer chỉ được đọc. Trên Windows, quyền truy cập gắn với handle, như gắn với fd trên Linux. Handle được nhân bản (duplicate) sang process khác bằng `DuplicateHandle()`, và Microsoft viết: *"In some cases, the new handle can have more access rights than the original handle."* ([DuplicateHandle, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle#remarks)). Vậy handle chỉ đọc chưa chắc là chỉ đọc.

**Cách làm.** [`platform_shared_memory_region_win.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc) làm năm bước:

1. **Không tên.** `CreateFileMapping(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, size, nullptr)`: section dựa trên paging file và không có tên, nên không process nào mở được bằng tên ([dòng 112-113](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L112-L113), [dòng 321-326](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L321-L326)).
2. **Kích thước làm tròn lên 64 KiB.** Comment ở [dòng 282-298](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L282-L298) ghi rằng Windows không bắt kích thước phải tròn. Chromium vẫn làm tròn vì V8 có nhiều phép `CHECK()` giả định kích thước là bội của allocation granularity, mà comment này ghi là 64K.
3. **DACL rỗng.** Security descriptor của section có DACL không chứa quyền nào, *"to enforce anonymous read-only sections"* ([dòng 303-319](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L303-L319)). Handle mới tạo được nhân bản ngay thành handle không có `WRITE_DAC`, `WRITE_OWNER` và `DELETE`, vì sandbox không cho đưa handle có `WRITE_DAC` vào process không có đặc quyền ([dòng 91-102, 159-165](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L91-L165)).
4. **Handle chỉ đọc.** `ConvertToReadOnly()` nhân bản handle với đúng `FILE_MAP_READ | SECTION_QUERY`, rồi đóng handle ghi ([dòng 238-260](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L238-L260)).
5. **Bên nhận tự kiểm.** Với vùng được báo là chỉ đọc, bên nhận thử `DuplicateHandle()` với `FILE_MAP_WRITE`. Thành công nghĩa là handle không thật sự chỉ đọc, và vùng bị từ chối ([dòng 350-367](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc#L350-L367)).

Hai nền tảng chặn cùng một rủi ro ở hai chỗ khác nhau. Trên Linux, fd `O_RDONLY` mở lại được với quyền ghi qua `/proc`, nên Chromium dựa vào sandbox. Trên Windows, handle nhân bản có thể có nhiều quyền hơn handle gốc, nên Chromium dựa vào DACL rỗng và phép thử ở bước 5.

## 9. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Shared memory |
|:---|:---|
| Chuyển khối dữ liệu lớn giữa các process tin nhau | Hợp, nhanh nhất trong các kênh IPC (mục 3 của [ipc.md](../ipc.md)) |
| Nhiều process cùng đọc ghi một cấu trúc dữ liệu lớn, như buffer pool | Hợp, kèm mutex dùng chung giữa process và robust mutex (mục 4.1, mục 5.2) |
| Gửi ảnh hay buffer cho process kém tin cậy | Hợp, với memfd, seal và fd chỉ đọc (mục 6.2, mục 7.1) |
| Lệnh và phản hồi nhỏ, kiểu hỏi đáp | Không đáng: pipe hay Unix socket đơn giản hơn, và hỏi đáp 64 byte của cả ba kênh đều mất 4.2-6.0 µs (mục 3 của [ipc.md](../ipc.md)) |
| Cần biết ngay khi bên kia chết | Phải kèm pidfd hay một socket (mục 5.2) |
| Container có `/dev/shm` nhỏ | Dùng memfd thay `shm_open()` (mục 2.4, mục 7.1) |
| Hai process trên hai máy | Không được |

</div>

## 10. Sai lầm thường gặp

- **Coi `ftruncate()` thành công là đã có chỗ.** tmpfs đầy thì lệnh ghi vào page chưa cấp nhận `SIGBUS` (mục 2.4). Gọi `posix_fallocate()` nếu cần biết trước.
- **Đọc ghi không đồng bộ, hay dùng mutex thiếu `PTHREAD_PROCESS_SHARED`.** Kernel không lo phần chờ cho vùng nhớ dùng chung (mục 4.1).
- **Đặt `std::atomic` không lock-free vào shared memory.** Mất cập nhật và giá trị bị xé (mục 4.2).
- **Lưu con trỏ trong shared memory.** Process khác map object ở địa chỉ khác (mục 4.3).
- **Dùng `MAP_FIXED` để ép địa chỉ.** Nó lặng lẽ gỡ mapping đang có ở đó. Dùng `MAP_FIXED_NOREPLACE` (mục 4.3).
- **Không dọn `/dev/shm` và SysV sau crash.** RAM bị giữ, và lần chạy sau mở lại object cũ (mục 5.1).
- **Chờ bên kia mà không có cách biết nó đã chết.** Semaphore cứ chờ mãi (mục 5.2).
- **`shm_open(O_CREAT)` không có `O_EXCL` với tên đoán được.** Cùng user thì mở phải object người khác tạo sẵn. Khác user, với `fs.protected_regular` khác 0, lời gọi nhận `EACCES` và chương trình không khởi động được (mục 3.2, mục 6.1).
- **Coi fd `O_RDONLY` của memfd là đủ để chỉ cho đọc.** Không có sandbox thì fd đó mở lại được với quyền ghi qua `/proc/self/fd` (mục 6.2).
- **Kiểm dữ liệu trong shared memory rồi đọc lại để dùng.** Bên kia đổi được giá trị giữa hai lần đọc (mục 6.2).

## 11. Tóm tắt nhanh (cheat sheet)

- **Cơ chế**: một file shmem. PTE của mỗi process trỏ vào page trong page cache của file đó, ở địa chỉ ảo riêng của từng process.
- **Bốn API**: `MAP_SHARED | MAP_ANONYMOUS` (thừa hưởng qua `fork()`), `shm_open()` (tên trong `/dev/shm`), `memfd_create()` (fd, gửi qua `SCM_RIGHTS`), `shmget()` (key số nguyên). Tên trong maps lần lượt là `/dev/zero (deleted)`, `/dev/shm/<tên>`, `/memfd:<tên> (deleted)`, `/SYSV<key> (deleted)`.
- **Cấp page**: lúc page fault, kể cả fault đọc. Fault đọc map tới 16 page đã có trong page cache. Fault ghi map một page.
- **`SIGBUS`**: chạm page từ kích thước object trở đi (`BUS_ADRERR`), hay tmpfs hết chỗ lúc cấp page. `posix_fallocate()` đổi lỗi sau thành `ENOSPC` ngay lúc gọi.
- **Đồng bộ**: mutex, semaphore dùng chung giữa process, atomic lock-free, offset thay cho con trỏ.
- **Vòng đời**: file trong `/dev/shm` và segment SysV sống qua crash. memfd và `MAP_SHARED | MAP_ANONYMOUS` thì không. RAM tính vào cgroup của process gây page fault.
- **Bên kia chết**: không ai báo. Dùng robust mutex, pidfd hay một socket song song.
- **Bảo mật**: `O_EXCL`, mode 0600, memfd với seal, fd chỉ đọc kèm sandbox, đọc một lần rồi mới kiểm.
- **Windows**: `CreateFileMapping(INVALID_HANDLE_VALUE)`, view ở offset là bội của allocation granularity, object đóng khi hết handle và view.

## 12. Nguồn tham khảo

- Linux kernel, *mã nguồn v6.8*, 2024: [`mm/shmem.c`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c) (`shmem_fault()`, `shmem_get_folio_gfp()`, `shmem_inode_acct_blocks()`, `shmem_fill_super()`, `shmem_setattr()`), [`mm/memory.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c) (`do_fault()`, fault-around, `do_shared_fault()`), [`mm/mmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) (`do_mmap()`, `MAP_FIXED_NOREPLACE`, `vma_wants_writenotify()`), [`mm/memfd.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memfd.c) (`memfd_create()`, seal), [`ipc/shm.c`](https://github.com/torvalds/linux/blob/v6.8/ipc/shm.c) (`newseg()`, `do_shm_rmid()`, `shm_nattch`), [`fs/proc/task_mmu.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c) (`smaps_account()`), [`arch/x86/mm/fault.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c) (`BUS_ADRERR`, `SEGV_MAPERR`), [`fs/d_path.c`](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c) (đuôi ` (deleted)`), [`kernel/exit.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c) (`do_exit()`, `exit_notify()`), [`kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c) (`do_notify_pidfd()`), [`fs/file_table.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c) (`fput()`), [`fs/libfs.c`](https://github.com/torvalds/linux/blob/v6.8/fs/libfs.c) (`simple_lookup()`), [`fs/namei.c`](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c) (`may_create_in_sticky()`, `may_open()`), [`fs/proc/base.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c) và [`fs/proc/fd.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/fd.c) (mở lại `/proc/self/fd/N`), [`net/core/scm.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c) và [`net/unix/scm.c`](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c) (fd trong hàng đợi socket), [`mm/memcontrol.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memcontrol.c) và [`include/linux/memcontrol.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/memcontrol.h) (tính vào cgroup theo lô), [`mm/oom_kill.c`](https://github.com/torvalds/linux/blob/v6.8/mm/oom_kill.c) (`oom_badness()`), [`kernel/fork.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c) (`dup_mmap()`), [`kernel/pid.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c) và [`include/linux/pid_namespace.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/pid_namespace.h) (`vm.memfd_noexec`), [`arch/x86/events/intel/core.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/events/intel/core.c) (PMU `cpu_core`).
- Linux kernel, *tài liệu v6.8*, 2024: [*Tmpfs*](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst) (mount nội bộ, giới hạn mặc định), [*Control Group v2*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/cgroup-v2.rst) (`memory.stat`, Memory Ownership), [*The /proc Filesystem*](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/proc.rst) (smaps), [*Documentation for /proc/sys/kernel/*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst) (`shm_rmid_forced`), [*Transparent Hugepage Support*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/transhuge.rst) (huge page cho tmpfs và shmem), [*HugeTLB Pages*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/hugetlbpage.rst) (pool huge page).
- Linux man-pages project, [*Linux man-pages 5.10*](https://git.kernel.org/pub/scm/docs/man-pages/man-pages.git/tag/?h=man-pages-5.10), 2020, bản trong Ubuntu 22.04: [`shm_open(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/shm_open.3.html), [`shm_overview(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/shm_overview.7.html), [`memfd_create(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/memfd_create.2.html), [`fcntl(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html) (mục File Sealing), [`mmap(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html), [`shmget(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmget.2.html), [`shmctl(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/shmctl.2.html), [`unix(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/unix.7.html) (`SCM_RIGHTS`), [`sem_init(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/sem_init.3.html), [`open(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html) (`O_CREAT`, `O_NOFOLLOW`), [`inode(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html) (bit sticky), [`pidfd_open(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/pidfd_open.2.html), [`ipc_namespaces(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/ipc_namespaces.7.html), [`mount_namespaces(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/mount_namespaces.7.html).
- The Open Group, *POSIX.1-2017*, 2018: [`shm_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_open.html), mục DESCRIPTION về tên.
- ISO/IEC JTC1 SC22 WG21, *N4659, Working Draft, Standard for Programming Language C++*, 2017: [[atomics.lockfree] đoạn 4](https://timsong-cpp.github.io/cppwp/n4659/atomics.lockfree#4), atomic address-free.
- GNU C Library, *glibc 2.35*, 2022: [`rt/shm_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c), [`posix/shm-directory.c`](https://github.com/bminor/glibc/blob/glibc-2.35/posix/shm-directory.c), [`posix_fallocate.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/posix_fallocate.c). [*NEWS của glibc 2.36*](https://github.com/bminor/glibc/blob/glibc-2.36/NEWS#L19-L21), 2022, về `pidfd_open()`.
- GCC, *libatomic của GCC 12.3*, 2023: [`config/posix/lock.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/config/posix/lock.c), [`gcas.c`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libatomic/gcas.c), bảng mutex theo từng process.
- Chromium, *mã nguồn 155.0.8059.39*, 2026: [`platform_shared_memory_region.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region.cc), [`platform_shared_memory_mapper_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_mapper_posix.cc), [`platform_shared_memory_region_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_posix.cc), [`platform_shared_memory_region_win.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/platform_shared_memory_region_win.cc), [`read_only_shared_memory_region.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/memory/read_only_shared_memory_region.cc), [`file_util_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/files/file_util_posix.cc).
- PostgreSQL Global Development Group, *PostgreSQL 16.2*, 2024: [`sysv_shmem.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/port/sysv_shmem.c), [`miscinit.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/utils/init/miscinit.c), [`dsm_impl.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/ipc/dsm_impl.c).
- freedesktop.org, *Wayland 1.23.0*, 2024: [`src/wayland-shm.c`](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/src/wayland-shm.c), [`protocol/wayland.xml`](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.0/protocol/wayland.xml).
- Microsoft, *Win32 documentation*, truy cập 2026: [*CreateFileMappingW*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw), [*MapViewOfFile*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile), [*Kernel object namespaces*](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces), [*DuplicateHandle*](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle), [*Creating Named Shared Memory*](https://learn.microsoft.com/en-us/windows/win32/memory/creating-named-shared-memory).
