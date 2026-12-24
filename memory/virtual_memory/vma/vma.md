# VMA (Virtual Memory Area)

> Note này đọc sau [virtual_memory.md](../virtual_memory.md), nơi có các vùng của address space và cách đọc từng cột của `/proc/<pid>/maps`, và [paging.md](../../paging/paging.md), nơi có page table và page fault. Ở đây là đối tượng kernel đứng sau mỗi dòng của maps: VMA. Note nói VMA chứa gì, kernel tạo, gộp và tách VMA theo quy tắc nào, page fault dùng VMA ra sao, lock nào bảo vệ VMA, và VMA đi qua `fork()` thế nào. Điều đáng ngạc nhiên nhất: khi process đã có 65530 VMA, `munmap()` một page ở giữa một mapping cũng thất bại với `ENOMEM`. Bỏ page đó đi phải tách một VMA làm hai, tức cần thêm một VMA (mục 3.2).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic` (dựa trên bản stable 6.8.12), glibc 2.35, GCC 11.4, gdb 12.1, strace 5.16, procps-ng 3.3.17 và sysvinit-utils 3.01. Lab ở mục 9.1 chạy thêm trong container `ubuntu:24.04` với procps-ng 4.0.4 và sysvinit-utils 3.08. Máy đo là x86-64, CPU Intel Core Ultra 7 165H với 22 CPU logic, trong đó P-core là CPU 0-11. CPU có protection key (cờ `pku`) và không có cờ `la57`. Kernel build với `CONFIG_PER_VMA_LOCK=y`. `vm.max_map_count` là 65530, `ulimit -s` là 8192, transparent huge page ở chế độ `madvise`, và `/tmp` nằm trên ZFS (OpenZFS 2.2.2). Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Link tới source kernel trỏ tới tag v6.8, link tới glibc trỏ tới tag `glibc-2.35`. Ở các dòng note link tới, bản 6.8.12 khác tag v6.8 ở hai chỗ, đều không đổi hành vi mà lab đo. `madvise_populate()`, mà lab ở mục 7.3 dùng, gọi `faultin_page_range()` thay cho vòng lặp theo từng VMA, và vẫn chỉ giữ `mmap_lock` ở chế độ read. Vòng lặp của `dup_mmap()` (mục 8.1) làm cùng các bước theo thứ tự khác. Vài file khác chỉ lệch số dòng, như `arch/x86/mm/fault.c`: các dòng sau dòng 752 nằm sớm hơn 31 dòng ở bản 6.8.12.

## 1. Ý chính cần nắm

**VMA** (virtual memory area, `struct vm_area_struct`) là đối tượng kernel mô tả một dải địa chỉ ảo liền nhau của một process, có chung quyền truy cập và chung nguồn dữ liệu. Mỗi dòng của `/proc/<pid>/maps` là một VMA.

> VMA là bản mô tả, không phải bộ nhớ. Nó nói dải địa chỉ được đọc, ghi hay chạy, và page lấy từ file nào hay từ bộ nhớ anonymous. Page thật chỉ có sau page fault, và mỗi page fault bắt đầu bằng việc tìm VMA chứa địa chỉ.

Ba điều quan trọng nhất:

- **Là gì**: một struct gồm `vm_start`, `vm_end`, `vm_flags`, `vm_pgoff`, `vm_file`, `anon_vma` và vài trường khác, nằm trong maple tree của `mm_struct` (mục 2, 3). Kernel gộp các VMA kề nhau và tương thích, và tách VMA khi chỉ một phần của nó bị đổi. Vì vậy số dòng maps không bằng số lần gọi `mmap()` (mục 4).
- **Để làm gì**: page fault dùng VMA để quyết định map page hay gửi tín hiệu. Không có VMA là `SEGV_MAPERR`, VMA không cho kiểu truy cập đó là `SEGV_ACCERR` (mục 6). Cờ của VMA còn quyết định page có vào core dump không, có được chép khi `fork()` không, và có bị khóa trong RAM không (mục 5, 8, 9.2).
- **Vì sao phải hiểu kỹ**: nhiều lỗi khó hiểu đến từ VMA chứ không từ RAM. Process chạm `vm.max_map_count` nhận `ENOMEM` cả từ `munmap()`, dù RAM còn trống (mục 3.2). Một thread giữ `mmap_lock` lâu, cộng một `mmap()` đang chờ, làm `pidof` treo khi đọc `cmdline` của process đó (mục 7.3). `ps` cũng treo khi nó đọc `cmdline`: với procps-ng 3.3.17 là khi có cột `args`, với procps-ng 4.0.4 của Ubuntu 24.04 là ngay cả `ps -e` (mục 9.1). Trên máy đo, `fork()` tốn khoảng 220 ns cho mỗi VMA một page chưa chạm tới (mục 8.2).

## 2. Cấu trúc `vm_area_struct`

Mỗi dòng của `/proc/<pid>/maps` được in từ một `struct vm_area_struct`, gọi tắt là VMA (virtual memory area). Một VMA mô tả một dải địa chỉ ảo liền nhau, có chung quyền truy cập và chung nguồn dữ liệu. VMA không chứa page nào. Page nằm trong page table và page cache. VMA cho kernel biết dải địa chỉ đó được làm gì, và page lấy từ đâu khi page fault xảy ra ([paging.md mục 4](../../paging/paging.md#4-demand-paging)). Cách đọc từng cột của maps nằm ở [mục 2.2 của virtual_memory.md](../virtual_memory.md#22-một-dòng-của-procpidmaps). Mục này chỉ ra mỗi cột lấy từ trường nào của VMA.

Hình dưới cho thấy kernel đi từ `mm_struct` của process, qua maple tree `mm_mt` (mục 3.1), tới bốn VMA theo thứ tự địa chỉ. Từ `vm_file` và `anon_vma` của mỗi VMA, kernel tới page của file trong page cache, hay tới các page anonymous:

<p align="center">
  <img src="images/vma_structure.svg" alt="mm_struct trỏ tới maple tree, maple tree trỏ tới bốn VMA theo thứ tự địa chỉ, mỗi VMA trỏ tới file và page cache hay tới anon_vma">
</p>

Hình đặt địa chỉ thấp ở trên, theo thứ tự in của maps. Trong văn của note thì "trên" và "dưới" nói về địa chỉ: mapping nằm trên một mapping khác có địa chỉ cao hơn, tức dòng của nó in sau trong maps.

Các trường chính của VMA trong kernel 6.8 ([mm_types.h dòng 613-717](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L613-L717)):

<div align="center">

| Trường | Ý nghĩa | Thấy ở đâu |
|:---|:---|:---|
| `vm_start`, `vm_end` | Dải `[vm_start, vm_end)`, căn theo page | Cột địa chỉ của maps, dòng `Size` của smaps |
| `vm_mm` | `mm_struct` của process sở hữu VMA | Process nào, tức `<pid>` trong `/proc/<pid>/maps` |
| `vm_flags` | Quyền và thuộc tính (mục 5) | Cột quyền, dòng `VmFlags` của smaps |
| `vm_page_prot` | Bit quyền ghi vào PTE, suy ra từ `vm_flags` | Không in ra |
| `vm_pgoff` | Vị trí trong file, tính bằng page | Cột offset, bằng `vm_pgoff` nhân 4096 |
| `vm_file` | File được map, `NULL` với mapping anonymous | Thiết bị, inode, đường dẫn, `/proc/<pid>/map_files/` |
| `anon_vma` | Đầu mối để tìm ngược từ page anonymous về VMA | Dòng `Anonymous` của smaps lớn hơn 0 |
| `anon_vma_chain` | Danh sách các `anon_vma` mà page của VMA có thể thuộc về, mỗi mục một `anon_vma` | Không in ra |
| `vm_ops` | Các hàm xử lý fault của loại mapping này | Tên do kernel đặt như `[vdso]` |
| `anon_name` | Tên đặt bằng `prctl(PR_SET_VMA_ANON_NAME)` | `[anon:<tên>]` |
| `vm_lock_seq`, `vm_lock` | Per-VMA lock (mục 7.2) | Không in ra |

</div>

`vm_file` và `anon_vma` là hai nguồn page của một VMA. `vm_file` dẫn tới page cache của file. `anon_vma` phục vụ reverse mapping: khi kernel cần gỡ một page anonymous khỏi mọi chỗ đang map nó, như lúc swap, nó tìm các VMA đó qua `anon_vma`. Page anonymous không trỏ thẳng tới VMA, vì VMA bị tách và gộp liên tục (mục 4). Page trỏ tới `anon_vma`, và `anon_vma` giữ danh sách các VMA liên quan ([rmap.h dòng 17-31](https://github.com/torvalds/linux/blob/v6.8/include/linux/rmap.h#L17-L31)). Con trỏ đó nằm ở trường `mapping` của page, với bit thấp nhất `PAGE_MAPPING_ANON` bằng 1 để đánh dấu page anonymous ([page-flags.h dòng 606-609](https://github.com/torvalds/linux/blob/v6.8/include/linux/page-flags.h#L606-L609), [dòng 629](https://github.com/torvalds/linux/blob/v6.8/include/linux/page-flags.h#L629-L629)). Chiều ngược lại, từ VMA tới các `anon_vma` của nó, là danh sách `anon_vma_chain`. Mỗi mục của danh sách nối VMA với một `anon_vma` ([mm_types.h dòng 683](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L683-L683), [rmap.h dòng 69-91](https://github.com/torvalds/linux/blob/v6.8/include/linux/rmap.h#L69-L91)). VMA chưa có `anon_vma` có danh sách rỗng. VMA đã có `anon_vma` và chưa từng được chép qua `fork()` có đúng một mục. VMA chép qua `fork()` có thêm mục cho `anon_vma` của process cha, và số mục này quyết định VMA có gộp được không (mục 4.3). Phần còn lại của reverse mapping sẽ viết ở `memory/rmap/`.

Một VMA có thể dùng cả hai con trỏ. Mapping `MAP_PRIVATE` của một file bắt đầu với page của file. Lần ghi đầu vào một page tạo ra bản sao riêng của page đó, và bản sao là page anonymous. Từ lúc đó VMA có thêm `anon_vma`.

Chương trình dưới đây tạo file `/tmp/vma_fields.dat` dài 4 page, page thứ k chứa toàn byte `'A'+k`. Nó map 3 page của file từ offset 4096 với `MAP_PRIVATE` và `PROT_READ | PROT_WRITE`. Ở ba thời điểm, nó in dòng maps, các dòng smaps liên quan, và trạng thái từng page đọc từ `/proc/self/pagemap` và `mincore()`: (a) ngay sau `mmap()`, (b) sau khi đọc page 0, (c) sau khi ghi page 1. `pagemap` cho biết page đã có PTE chưa, và PTE trỏ tới page của file (`file`) hay page anonymous (`anon`). `mincore()` cho biết page của file đã nằm trong page cache chưa. Cuối cùng là một mapping anonymous 2 page tên `demo`, đã ghi page 0 (d). Lệnh `stat -f` in loại filesystem của `/tmp`, vì cách page cache nạp page phụ thuộc vào nó:

<details>
<summary>Code</summary>

```cpp
// Print maps line, smaps lines, pagemap and mincore of a private file VMA and a named anon VMA. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra vma_fields.cpp -o /tmp/vma_fields && /tmp/vma_fields
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define PR_SET_VMA 0x53564d41  // not in glibc 2.35 headers
#define PR_SET_VMA_ANON_NAME 0

static const char* keys[] = {"Size:", "Rss:", "Private_Clean:", "Private_Dirty:",
                             "Anonymous:", "KernelPageSize:", "VmFlags:"};

// Print the smaps header of the VMA that starts at p, the lines named in keys, then per-page state.
static void show(const char* label, char* p, int npages) {
  printf("%s\n", label);
  FILE* f = fopen("/proc/self/smaps", "r");
  char line[512];
  bool hit = false;
  while (fgets(line, sizeof line, f)) {
    unsigned long lo, hi;
    if (sscanf(line, "%lx-%lx ", &lo, &hi) == 2) {
      hit = lo == (unsigned long)p;
      if (hit) printf("%s", line);
      continue;
    }
    for (int i = 0; hit && i < 7; i++)
      if (strncmp(line, keys[i], strlen(keys[i])) == 0) printf("%s", line);
  }
  fclose(f);
  int pm = open("/proc/self/pagemap", O_RDONLY);
  printf("-- pagemap:");
  for (int i = 0; i < npages; i++) {
    uint64_t e = 0;
    if (pread(pm, &e, 8, (off_t)((uintptr_t)(p + i * 4096) / 4096 * 8)) != 8) e = 0;
    const char* s = "anon";
    if (!(e >> 63 & 1))
      s = "none";
    else if (e >> 61 & 1)
      s = "file";
    printf(" page%d=%s", i, s);
  }
  close(pm);
  unsigned char vec[4];
  mincore(p, npages * 4096, vec);
  printf("\n-- mincore:");
  for (int i = 0; i < npages; i++) printf(" page%d=%d", i, vec[i] & 1);
  printf("\n");
}

int main() {
  const char* path = "/tmp/vma_fields.dat";
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
  char buf[4096];
  for (int k = 0; k < 4; k++) {
    memset(buf, 'A' + k, sizeof buf);
    if (write(fd, buf, sizeof buf) != (ssize_t)sizeof buf) return 1;
  }
  char* p = (char*)mmap(nullptr, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 4096);

  char name[64], link[256];
  snprintf(name, sizeof name, "/proc/self/map_files/%lx-%lx", (unsigned long)p,
           (unsigned long)(p + 3 * 4096));
  ssize_t n = readlink(name, link, sizeof link - 1);
  link[n > 0 ? n : 0] = 0;
  printf("readlink map_files/<start>-<end>: %s\n", link);
  int o = open(name, O_RDONLY);
  printf("open map_files/<start>-<end>: %s\n", o < 0 ? strerrorname_np(errno) : "ok");

  show("(a) after mmap", p, 3);
  volatile char r = p[0];
  show("(b) after reading page 0", p, 3);
  p[4096] = 'z';
  show("(c) after writing page 1", p, 3);
  printf("page 0 byte '%c', page 1 byte '%c', page 2 byte '%c', file offset 8192 byte ", r,
         p[4096], p[8192]);
  printf("'%c'\n", pread(fd, buf, 1, 8192) == 1 ? buf[0] : '?');

  char* a = (char*)mmap(nullptr, 2 * 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long)a, 2 * 4096, "demo");
  a[0] = 1;
  show("(d) anonymous, named demo, page 0 written", a, 2);
  close(fd);
  unlink(path);
}
```

</details>

<details>
<summary>Output</summary>

```bash
stat -f -c %T /tmp
# -> zfs
g++ -std=c++17 -O2 -Wall -Wextra vma_fields.cpp -o /tmp/vma_fields && /tmp/vma_fields
# -> readlink map_files/<start>-<end>: /tmp/vma_fields.dat
# -> open map_files/<start>-<end>: EPERM
# -> (a) after mmap
# -> 705602d1d000-705602d20000 rw-p 00001000 00:1c 3466546                    /tmp/vma_fields.dat
# -> Size:                 12 kB
# -> KernelPageSize:        4 kB
# -> Rss:                   0 kB
# -> Private_Clean:         0 kB
# -> Private_Dirty:         0 kB
# -> Anonymous:             0 kB
# -> VmFlags: rd wr mr mw me ac sd 
# -> -- pagemap: page0=none page1=none page2=none
# -> -- mincore: page0=0 page1=0 page2=0
# -> (b) after reading page 0
# -> 705602d1d000-705602d20000 rw-p 00001000 00:1c 3466546                    /tmp/vma_fields.dat
# -> Size:                 12 kB
# -> KernelPageSize:        4 kB
# -> Rss:                   4 kB
# -> Private_Clean:         4 kB
# -> Private_Dirty:         0 kB
# -> Anonymous:             0 kB
# -> VmFlags: rd wr mr mw me ac sd 
# -> -- pagemap: page0=file page1=none page2=none
# -> -- mincore: page0=1 page1=0 page2=0
# -> (c) after writing page 1
# -> 705602d1d000-705602d20000 rw-p 00001000 00:1c 3466546                    /tmp/vma_fields.dat
# -> Size:                 12 kB
# -> KernelPageSize:        4 kB
# -> Rss:                   8 kB
# -> Private_Clean:         4 kB
# -> Private_Dirty:         4 kB
# -> Anonymous:             4 kB
# -> VmFlags: rd wr mr mw me ac sd 
# -> -- pagemap: page0=file page1=anon page2=none
# -> -- mincore: page0=1 page1=1 page2=0
# -> page 0 byte 'B', page 1 byte 'z', page 2 byte 'D', file offset 8192 byte 'C'
# -> (d) anonymous, named demo, page 0 written
# -> 705602d1b000-705602d1d000 rw-p 00000000 00:00 0                          [anon:demo]
# -> Size:                  8 kB
# -> KernelPageSize:        4 kB
# -> Rss:                   4 kB
# -> Private_Clean:         0 kB
# -> Private_Dirty:         4 kB
# -> Anonymous:             4 kB
# -> VmFlags: rd wr mr mw me ac sd 
# -> -- pagemap: page0=anon page1=none
# -> -- mincore: page0=1 page1=0
for i in 1 2 3 4 5; do /tmp/vma_fields | sed -E "s/^[0-9a-f]+-[0-9a-f]+ (\S+ \S+ \S+) [0-9]+ /ADDR \1 INO /" | md5sum; done | uniq -c
# ->       5 8491ee097296f71cc014cf6b8d2e4997  -
```

</details>

Từng dòng của output:

- **`zfs`**: `/tmp` trên máy đo nằm trên ZFS. Dữ liệu ghi bằng `write()` đi vào cache riêng của ZFS (ARC), không vào page cache ([zpl_file.c dòng 588-597](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c#L588-L597)). ZFS cũng đặt readahead bằng 0 ([zfs_vfsops.c dòng 1515-1519](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zfs_vfsops.c#L1515-L1519)).
- **`readlink` in `/tmp/vma_fields.dat`**: link trong `map_files/` dẫn tới `vm_file` của VMA ([base.c dòng 2213-2219](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L2213-L2219)). `open()` link đó nhận `EPERM`, vì mở qua link cần `CAP_SYS_ADMIN` hay `CAP_CHECKPOINT_RESTORE`, còn `readlink()` thì không ([base.c dòng 2234-2257](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L2234-L2257)).
- **Dải địa chỉ và `Size: 12 kB`**: `vm_start` và `vm_end`, cách nhau `0x3000` byte ([task_mmu.c dòng 852-866](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L852-L866)). Dải không đổi qua (a), (b), (c): page fault thêm PTE vào page table, không sửa VMA.
- **Offset `00001000`**: `vm_pgoff` bằng 1. `mmap()` đổi offset 4096 byte thành 1 page ([sys_x86_64.c dòng 93](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c#L93-L93)), và `show_map_vma()` nhân ngược lại để in ([task_mmu.c dòng 262-285](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L262-L285)). Dòng kiểm cuối in page 0 của mapping là `'B'`, tức page 1 của file.
- **`00:1c 3466546`**: số thiết bị và inode của file mà `vm_file` trỏ tới. Hai số này đổi theo máy và theo lần tạo file.
- **`rw-p` và `VmFlags: rd wr mr mw me ac sd`**: in từ `vm_flags`, giải mã ở mục 5. Hai dòng này không đổi qua bốn thời điểm, vì đọc hay ghi page không sửa cờ của VMA.
- **(a) mọi bộ đếm bằng 0, pagemap `none`, `mincore` 0**: `mmap()` chỉ tạo VMA, chưa có PTE nào. `mincore()` tra page cache qua `vm_file` và `vm_pgoff` khi PTE trống ([mincore.c dòng 72-89](https://github.com/torvalds/linux/blob/v6.8/mm/mincore.c#L72-L89)). Page cache chưa có page nào của file, vì dữ liệu vừa ghi còn nằm trong ARC.
- **(b) `Rss` 4 KiB, `Private_Clean` 4 KiB**: đọc page 0 là page fault không có cờ ghi, nên kernel map page của file ([memory.c dòng 4887-4891](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4887-L4891)). Chỉ một page được nạp, vì readahead bằng 0: `do_sync_mmap_readahead()` dừng ngay khi `ra_pages` bằng 0 ([filemap.c dòng 3124-3125](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3124-L3125)). Page chưa bị ghi nên là clean. Chỉ process này map nó nên là private ([task_mmu.c dòng 413-499](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L413-L499)). Pagemap ghi `file` cho page 0.
- **(c) `Rss` 8 KiB, `Private_Dirty` 4 KiB, `Anonymous` 4 KiB**: mapping là private, nên lần ghi không được sửa page của file, mà phải ghi vào một bản sao riêng (copy-on-write). Từ đây cùng một VMA map page 0 của file qua `vm_file` và page 1 anonymous qua `anon_vma`. Dòng kiểm cuối cho thấy file ở offset 8192 vẫn là `'C'`: lần ghi không tới file. Trong kernel, page 1 chưa có PTE, nên lần ghi đi vào `do_cow_fault()` ([memory.c dòng 4889-4890](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4889-L4890)). Lần thử đầu chạy dưới per-VMA lock (mục 6.1). Ở đó `vmf_anon_prepare()` thấy VMA chưa có `anon_vma` và trả `VM_FAULT_RETRY` ([memory.c dòng 3084-3097](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3084-L3097)). Page fault chạy lại dưới `mmap_lock`, và lần này `__anon_vma_prepare()` gán `anon_vma` cho VMA ([rmap.c dòng 188-218](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c#L188-L218)). Kernel chép page của file sang một page anonymous mới rồi map bản sao ([memory.c dòng 4585-4588](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4585-L4588)).
- **(d) `[anon:demo]`, offset `00000000`**: tên lấy từ `anon_name` ([task_mmu.c dòng 329-332](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L329-L332)). Với mapping anonymous private, `do_mmap()` đặt `vm_pgoff` bằng địa chỉ chia 4096 ([mmap.c dòng 1351-1367](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1351-L1367)), nhưng maps chỉ in offset khi có `vm_file`, nên in 0. Lần ghi page 0 đi qua `do_anonymous_page()`, hàm cũng gán `anon_vma` trước khi map page ([memory.c dòng 4289-4290](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4289-L4290)).
- **Dòng `5 8491ee...`**: năm lần chạy, sau khi che dải địa chỉ và inode, cho cùng một output.

`vm_page_prot` không xuất hiện ở dòng nào của maps hay smaps. Kernel tính nó từ `vm_flags` khi tạo VMA. Với mapping private có quyền ghi, giá trị là `PAGE_COPY` ([pgprot.c dòng 12](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/pgprot.c#L12-L12)), không có bit ghi ([pgtable_types.h dòng 206](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pgtable_types.h#L206-L206)). Vì vậy lần ghi đầu vào page của file luôn gây page fault, và kernel có dịp chép page ra trước khi cho ghi.

## 3. VMA trong `mm_struct`

Mọi VMA của một process thuộc về một `struct mm_struct`. Các thread của cùng process dùng chung `mm_struct` này, nên dùng chung danh sách VMA. Các trường liên quan tới VMA ([mm_types.h dòng 734-872](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L734-L872)):

<div align="center">

| Trường | Ý nghĩa | Mục |
|:---|:---|:---|
| `mm_mt` | Maple tree chứa mọi VMA, khóa là dải địa chỉ | 3.1 |
| `map_count` | Số VMA | 3.2 |
| `mmap_lock` | Read-write semaphore bảo vệ cây và các VMA | 7.1 |
| `mm_lock_seq` | Số thứ tự dùng cho per-VMA lock | 7.2 |
| `mmap_base` | Đỉnh vùng mmap, nơi kernel bắt đầu tìm chỗ trống | 4.1 |
| `total_vm` | Tổng số page của mọi VMA, in ra là `VmSize` | [virtual_memory.md mục 8](../virtual_memory.md#8-vsz-và-rss) |
| `locked_vm` | Số page bị `mlock()` khóa trong RAM | 9.2 |

</div>

### 3.1. Maple tree

Từ kernel 6.1, VMA nằm trong maple tree `mm->mm_mt`, thay cho cây red-black và danh sách liên kết trước đó ([commit d4af56c5c7c6](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=d4af56c5c7c6781ca6ca8075e2cf5bc119ed33d1)). Maple tree là một loại B-tree cho các dải không chồng lên nhau. Mỗi node dài 256 byte, node lá chứa 16 slot ([maple_tree.h dòng 27-31](https://github.com/torvalds/linux/blob/v6.8/include/linux/maple_tree.h#L27-L31)). Cây của `mm_struct` bật cờ `MT_FLAGS_ALLOC_RANGE` ([mm_types.h dòng 990-991](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L990-L991)), nên node trong là loại `maple_arange_64`: 10 slot, cộng một mảng `gap` ghi khoảng trống lớn nhất bên dưới mỗi slot ([maple_tree.h dòng 124-128](https://github.com/torvalds/linux/blob/v6.8/include/linux/maple_tree.h#L124-L128)). Khoảng trống giữa hai VMA cũng là một dải trong cây, mang giá trị `NULL` ([maple_tree.rst dòng 50-58](https://github.com/torvalds/linux/blob/v6.8/Documentation/core-api/maple_tree.rst#L50-L58)). Nhờ mảng `gap`, kernel tìm được chỗ trống đủ lớn cho `mmap()` mà không phải duyệt từng VMA. `unmapped_area_topdown()` gọi `mas_empty_area_rev()` ([mmap.c dòng 1628-1646](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1628-L1646)). Hàm này đi từ gốc xuống, xét các slot từ cao xuống thấp, và chỉ đi vào slot có `gap` đủ lớn ([maple_tree.c dòng 5053-5087](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c#L5053-L5087), [dòng 4714-4740](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c#L4714-L4740)). Mục 4.1 nói cách kernel dùng chỗ trống tìm được.

Cây đó cũng bật cờ `MT_FLAGS_USE_RCU`. Ở chế độ này, reader đọc cây dưới RCU mà không cần lock, còn writer vẫn phải giữ lock ([maple_tree.rst dòng 13-26](https://github.com/torvalds/linux/blob/v6.8/Documentation/core-api/maple_tree.rst#L13-L26)). RCU (read-copy-update) cho reader đọc mà không lock: writer không sửa node đang có người đọc, mà thay nó bằng node mới, và chỉ giải phóng node cũ khi mọi reader đang đọc đã xong ([whatisRCU.rst dòng 76-87](https://github.com/torvalds/linux/blob/v6.8/Documentation/RCU/whatisRCU.rst#L76-L87)). Page fault dùng đúng tính chất này để tìm VMA mà không lấy `mmap_lock` (mục 6).

Ba hàm tìm VMA hay gặp trong source có nghĩa khác nhau ([mm.h dòng 3436-3446](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3436-L3446), [dòng 3455-3459](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L3455-L3459)):

<div align="center">

| Hàm | Trả về | Dùng khi |
|:---|:---|:---|
| `find_vma(mm, addr)` | VMA đầu tiên có `addr < vm_end`, có thể bắt đầu sau `addr` | Cần biết VMA ngay phía trên một khoảng trống, như khi nới stack |
| `vma_lookup(mm, addr)` | VMA chứa `addr`, hoặc `NULL` | Cần đúng VMA chứa địa chỉ |
| `find_vma_intersection(mm, start, end)` | VMA đầu tiên giao với `[start, end)` | Kiểm một dải đã có mapping chưa |

</div>

`map_count` là số VMA trong cây ([mm_types.h dòng 807](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L807-L807)). Trên kernel đo, `/proc/<pid>/maps` in nhiều hơn `map_count` đúng một dòng. Khi duyệt hết cây, `proc_get_vma()` in thêm VMA mà `get_gate_vma()` trả về: VMA của `[vsyscall]`, dùng chung cho mọi process và nằm ngoài cây ([task_mmu.c dòng 129-142](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L129-L142), [mục 7.2 của virtual_memory.md](../virtual_memory.md#72-vsyscall)). Kernel boot với `vsyscall=none`, hay process 32 bit, thì `get_gate_vma()` trả `NULL` ([vsyscall_64.c dòng 317-326](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c#L317-L326)), và maps có đúng `map_count` dòng. Các lab trong note tính `map_count` bằng số dòng maps trừ 1, nên chỉ đúng khi có dòng `[vsyscall]`.

### 3.2. Giới hạn `vm.max_map_count`

Mục này dùng trước hai thao tác mà mục 4.3 nói kỹ. Thao tác chỉ đụng một phần của VMA, như `mprotect()` một page ở giữa, phải tách (split) VMA đó, và mỗi lần tách thêm một VMA. Ngược lại, hai VMA kề nhau và tương thích được gộp (merge) thành một, nên có thao tác làm giảm số VMA.

Một process không có quá `vm.max_map_count` VMA, mặc định 65530. Hằng số này bằng `USHRT_MAX` trừ 5. Lý do nằm ở core dump: core dump ELF tạo một header cho mỗi VMA, và số header là số 16 bit. Kernel thêm vài header riêng vào core, nên chừa 5 ([mm.h dòng 177-196](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L177-L196)). Comment cũng ghi rằng ELF đã có cách đánh số mở rộng, nên mốc 16 bit không còn là giới hạn cứng. Giá trị đổi được qua sysctl ([util.c dòng 817](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L817-L817)).

Giới hạn này đếm VMA, không đếm byte. 65530 mapping một page chiếm 65530 × 4 KiB, chưa tới 256 MiB địa chỉ, và không tốn RAM nếu chưa chạm vào. Kernel kiểm nó ở sáu chỗ, với bốn ngưỡng khác nhau:

<div align="center">

| Chỗ kiểm | Điều kiện từ chối | Thao tác bị ảnh hưởng |
|:---|:---|:---|
| `do_mmap()` ([mmap.c dòng 1256-1258](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1256-L1258)) | `map_count > max` | Mọi `mmap()` |
| `do_brk_flags()` ([mmap.c dòng 3145-3146](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L3145-L3146)) | `map_count > max` | `brk()`, kể cả khi chỉ nới `[heap]` |
| `split_vma()` ([mmap.c dòng 2405-2416](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2405-L2416)) | `map_count >= max` | `mprotect()`, `madvise()`, `mlock()` trên một phần VMA |
| `do_vmi_align_munmap()` ([mmap.c dòng 2533-2547](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2533-L2547)) | `map_count >= max` | `munmap()` một đoạn ở giữa một VMA |
| `move_vma()` ([mremap.c dòng 669-674](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c#L669-L674)) | `map_count >= max - 3` | `mremap()` phải dời mapping |
| `mremap_to()` ([mremap.c dòng 887-903](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c#L887-L903)) | `map_count + 2 >= max - 3` | `mremap()` tới địa chỉ cho trước |

</div>

`do_mmap()` dùng dấu `>`, nên `mmap()` thành công cuối cùng có thể đưa `map_count` lên 65531, cao hơn giới hạn một đơn vị. Các thao tác tách VMA dùng `>=`, nên chỉ được tách khi `map_count` còn dưới 65530. `move_vma()` dừng khi `map_count >= max - 3`. Comment của nó nói lý do: sau khi dời, `munmap()` vùng cũ có thể tách một VMA thành ba. `mremap_to()` còn gỡ mapping cũ ở địa chỉ đích, và có thể cắt bớt vùng cũ, trước khi gọi `move_vma()`. Comment của nó tính trường hợp xấu nhất: mỗi lần gỡ tách một VMA làm ba rồi bỏ phần giữa, tức thêm một VMA. Vì vậy nó cộng 2 vào `map_count` rồi so với cùng mốc `max - 3`, để từ chối ngay từ đầu thay vì gỡ mapping xong mới báo lỗi.

Chương trình dưới đây chuẩn bị một vùng 3 page `rw-p` (một VMA). Rồi nó tạo các mapping một page xen kẽ `PROT_READ` và `PROT_NONE`, nằm liền nhau nhưng không gộp được, cho tới khi `mmap()` lỗi. Các mapping này gọi là mapping lấp chỗ. Ở `map_count` bằng 65530, nó thử từng thao tác, mỗi lần bắt đầu lại từ cùng trạng thái. Các hàng a, b, e, f làm trên page giữa của vùng 3 page, a2 và c trên page cuối, a3 trên page đầu, d trên cả vùng. Hàng g nới một mapping lấp chỗ bằng `mremap()`, hàng h gọi `malloc()`. Hàng i chạy ở 65529, sau khi bỏ thêm một mapping lấp chỗ. Sau mỗi thao tác, nó in errno, `map_count` (số dòng maps trừ 1), và số VMA phủ vùng 3 page:

<details>
<summary>Code</summary>

```cpp
// Fill the VMA tree up to vm.max_map_count, then try calls that split a VMA. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra map_limit.cpp -o /tmp/map_limit && /tmp/map_limit
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static long pg;
static char *area;                  // 3-page rw mapping, one VMA
static std::vector<char *> fill;    // 1-page filler mappings
static char last[256];              // last line of /proc/self/maps
static int area_vmas, area_pages;   // VMAs overlapping area, their size

// Count /proc/self/maps lines; also look at the VMAs overlapping area.
static int maps_lines() {
  static char buf[1 << 16], cur[256];
  int fd = open("/proc/self/maps", O_RDONLY), n = 0, len = 0;
  area_vmas = area_pages = 0;
  for (ssize_t r; (r = read(fd, buf, sizeof buf)) > 0;)
    for (ssize_t i = 0; i < r; i++) {
      if (buf[i] != '\n') {
        if (len < 255) cur[len++] = buf[i];
        continue;
      }
      cur[len] = 0;
      len = 0;
      n++;
      memcpy(last, cur, sizeof cur);
      char *e;
      unsigned long lo = strtoul(cur, &e, 16), hi = strtoul(e + 1, nullptr, 16);
      unsigned long a = (unsigned long)area;
      if (area && lo < a + 3 * pg && hi > a) {
        area_vmas++;
        area_pages += (hi - lo) / pg;
      }
    }
  close(fd);
  return n;
}

static int map_count() { return maps_lines() - 1; }  // minus [vsyscall]

static const char *res(int r, int e) { return r == 0 ? "ok" : strerrorname_np(e); }

// Run one call, print map_count before and after and the VMAs over area.
template <class F> static void run(const char *name, F op) {
  int before = map_count();
  errno = 0;
  int r = op(), e = errno;
  int after = map_count();
  printf("%-34s map_count %d -> %-7s map_count %d, area %d vma %d pages\n",
         name, before, res(r, e), after, area_vmas, area_pages);
}

static int unmap_fill(int k) {
  for (int i = 0; i < k; i++) {
    munmap(fill.back(), pg);
    fill.pop_back();
  }
  return map_count();
}

int main() {
  pg = sysconf(_SC_PAGESIZE);
  fill.reserve(70000);
  int lines = maps_lines();
  printf("start: maps lines %d, last line ends with %s\n", lines, strrchr(last, ' ') + 1);

  // A PROT_NONE page above area keeps it from merging with the mapping above.
  char *g = (char *)mmap(nullptr, 4 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  area = (char *)mmap(g, 3 * pg, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  int before = map_count();
  printf("area mapped: map_count %d, area %d vma %d pages\n", before, area_vmas, area_pages);

  // Neighbors alternate PROT_READ / PROT_NONE, so no two fillers merge.
  for (int i = 0;; i++) {
    void *p = mmap(nullptr, pg, i % 2 ? PROT_NONE : PROT_READ,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) break;
    fill.push_back((char *)p);
  }
  int e = errno;
  lines = maps_lines();
  printf("fill: %zu mmap ok, next mmap %s; maps lines %d -> map_count %d\n",
         fill.size(), strerrorname_np(e), lines, lines - 1);

  printf("unmap 1 filler: map_count %d\n", unmap_fill(1));
  char *mid = area + pg;
  run("a mprotect middle page", [&] { return mprotect(mid, pg, PROT_READ); });
  run("a2 mprotect last page", [&] { return mprotect(area + 2 * pg, pg, PROT_READ); });
  run("a3 mprotect first page", [&] { return mprotect(area, pg, PROT_READ); });
  run("b munmap middle page", [&] { return munmap(mid, pg); });
  run("c munmap last page", [&] { return munmap(area + 2 * pg, pg); });
  run("  map last page again", [&] {
    void *p = mmap(area + 2 * pg, pg, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return p == MAP_FAILED ? -1 : 0;
  });
  run("d mprotect whole area PROT_READ", [&] { return mprotect(area, 3 * pg, PROT_READ); });
  run("  mprotect whole area rw", [&] { return mprotect(area, 3 * pg, PROT_READ | PROT_WRITE); });
  run("e madvise DONTDUMP middle page", [&] { return madvise(mid, pg, MADV_DONTDUMP); });
  run("f mlock middle page", [&] { return mlock(mid, pg); });

  size_t k = fill.size() / 2;
  char *f = fill[k];
  printf("g filler %zu: next page is filler %zu: %s\n", k, k - 1,
         f + pg == fill[k - 1] ? "yes" : "no");
  auto grow = [&] {
    void *p = mremap(f, pg, 2 * pg, MREMAP_MAYMOVE);
    return p == MAP_FAILED ? -1 : 0;
  };
  run("g mremap grow filler, MAYMOVE", grow);

  void *big = nullptr, *p;
  run("h malloc(1 MiB)", [&] { big = malloc(1 << 20); return big ? 0 : -1; });
  run("h malloc(1 MiB) again", [&] { p = malloc(1 << 20); return p ? 0 : -1; });
  run("h malloc(64)", [&] { p = malloc(64); return p ? 0 : -1; });
  run("  free first 1 MiB", [&] { free(big); return 0; });

  // At limit - 1 the first split of a middle-page mprotect passes.
  printf("unmap 1 filler: map_count %d\n", unmap_fill(1));
  run("i mprotect middle page", [&] { return mprotect(mid, pg, PROT_READ); });
  run("  munmap middle page", [&] { return munmap(mid, pg); });
  run("  map middle page again", [&] {
    void *q = mmap(mid, pg, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return q == MAP_FAILED ? -1 : 0;
  });
  printf("unmap 2 fillers: map_count %d\n", unmap_fill(2));
  run("g mremap grow filler, MAYMOVE", grow);
  printf("unmap 1 filler: map_count %d\n", unmap_fill(1));
  run("g mremap grow filler, MAYMOVE", grow);

  printf("unmap 300 fillers: map_count %d\n", unmap_fill(300));
  int ra = mprotect(mid, pg, PROT_READ), ea = errno;
  mprotect(mid, pg, PROT_READ | PROT_WRITE);
  int re = madvise(mid, pg, MADV_DONTDUMP), ee = errno;
  madvise(mid, pg, MADV_DODUMP);
  int rf = mlock(mid, pg), ef = errno;
  munlock(mid, pg);
  int rb = munmap(mid, pg), eb = errno;
  printf("mprotect %s, madvise %s, mlock %s, munmap %s; map_count %d\n",
         res(ra, ea), res(re, ee), res(rf, ef), res(rb, eb), map_count());
}
```

</details>

<details>
<summary>Output</summary>

```bash
cat /proc/sys/vm/max_map_count
# -> 65530
g++ -std=c++17 -O2 -Wall -Wextra map_limit.cpp -o /tmp/map_limit && /tmp/map_limit
# -> start: maps lines 42, last line ends with [vsyscall]
# -> area mapped: map_count 43, area 1 vma 3 pages
# -> fill: 65488 mmap ok, next mmap ENOMEM; maps lines 65532 -> map_count 65531
# -> unmap 1 filler: map_count 65530
# -> a mprotect middle page             map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> a2 mprotect last page              map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> a3 mprotect first page             map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> b munmap middle page               map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> c munmap last page                 map_count 65530 -> ok      map_count 65530, area 1 vma 2 pages
# ->   map last page again              map_count 65530 -> ok      map_count 65530, area 1 vma 3 pages
# -> d mprotect whole area PROT_READ    map_count 65530 -> ok      map_count 65530, area 1 vma 3 pages
# ->   mprotect whole area rw           map_count 65530 -> ok      map_count 65530, area 1 vma 3 pages
# -> e madvise DONTDUMP middle page     map_count 65530 -> EAGAIN  map_count 65530, area 1 vma 3 pages
# -> f mlock middle page                map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> g filler 32743: next page is filler 32742: yes
# -> g mremap grow filler, MAYMOVE      map_count 65530 -> ENOMEM  map_count 65530, area 1 vma 3 pages
# -> h malloc(1 MiB)                    map_count 65530 -> ok      map_count 65531, area 1 vma 3 pages
# -> h malloc(1 MiB) again              map_count 65531 -> ENOMEM  map_count 65531, area 1 vma 3 pages
# -> h malloc(64)                       map_count 65531 -> ok      map_count 65531, area 1 vma 3 pages
# ->   free first 1 MiB                 map_count 65531 -> ok      map_count 65530, area 1 vma 3 pages
# -> unmap 1 filler: map_count 65529
# -> i mprotect middle page             map_count 65529 -> ENOMEM  map_count 65530, area 2 vma 3 pages
# ->   munmap middle page               map_count 65530 -> ok      map_count 65530, area 2 vma 2 pages
# ->   map middle page again            map_count 65530 -> ok      map_count 65529, area 1 vma 3 pages
# -> unmap 2 fillers: map_count 65527
# -> g mremap grow filler, MAYMOVE      map_count 65527 -> ENOMEM  map_count 65527, area 1 vma 3 pages
# -> unmap 1 filler: map_count 65526
# -> g mremap grow filler, MAYMOVE      map_count 65526 -> ok      map_count 65526, area 1 vma 3 pages
# -> unmap 300 fillers: map_count 65226
# -> mprotect ok, madvise ok, mlock ok, munmap ok; map_count 65227
```

</details>

Từng dòng của output:

- **`65530`**: giá trị mặc định của `vm.max_map_count`.
- **`maps lines 42`, dòng cuối là `[vsyscall]`**: `map_count` lúc đầu là 41. Vùng 3 page và một page `PROT_NONE` canh phía trên nó thêm 2 VMA, thành 43. Page canh ngăn vùng gộp với mapping `rw-p` ngay trên.
- **`65488 mmap ok` rồi `ENOMEM`, `map_count 65531`**: 43 cộng 65488 là 65531. `mmap()` thứ 65488 chạy khi `map_count` là 65530, chưa lớn hơn giới hạn, nên được tạo. `mmap()` kế tiếp gặp 65531 lớn hơn 65530 và nhận `ENOMEM`.
- **a, b, f: `ENOMEM`**: `mprotect()`, `munmap()` và `mlock()` trên page giữa đều phải tách VMA, và kernel từ chối tách khi `map_count` đã bằng giới hạn: `split_vma()` với `mprotect()` và `mlock()`, `do_vmi_align_munmap()` với `munmap()`. Đáng chú ý nhất là b: giải phóng bộ nhớ cũng lỗi, vì lỗ ở giữa làm tăng một VMA.
- **a2, a3: `mprotect()` page cuối hay page đầu cũng nhận `ENOMEM`**: đổi cờ ở rìa vẫn phải tách một lần, và `split_vma()` từ chối ở giới hạn ([mmap.c dòng 2412-2413](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2412-L2413)). `vma_modify()` có thử gộp trước khi tách ([mmap.c dòng 2443-2447](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2443-L2447)): nếu cờ mới khớp với VMA kề bên, phần được đổi gộp vào VMA đó mà không cần tách. Ở đây cả hai VMA kề vùng 3 page đều là `---p`, nên không gộp được.
- **c: `munmap()` page cuối thành công, `map_count` giữ nguyên**: `do_vmi_align_munmap()` vẫn tách VMA tại điểm đầu của page, nhưng bằng `__split_vma()`, không kiểm giới hạn. Nó chỉ kiểm khi đoạn bị gỡ nằm hẳn bên trong VMA (`end < vma->vm_end`), vì chỉ khi đó số VMA tăng sau `munmap()`. Comment ở đó cho `map_count` vượt giới hạn tạm thời, để việc giải phóng bộ nhớ không bị chặn ([mmap.c dòng 2533-2547](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2533-L2547)). Page vừa tách ra bị gỡ ngay, nên `map_count` không đổi. Map lại page đó thì nó gộp vào VMA cũ, vùng lại thành 1 VMA 3 page. Ở giới hạn, chỉ `munmap()` ở rìa thoát được phép kiểm. Đổi cờ ở rìa thì vẫn phải tách, trừ khi gộp được với VMA kề bên (hàng a2, a3).
- **d: `mprotect()` cả vùng thành công**: đổi quyền cả một VMA thì không tách.
- **e: `madvise()` nhận `EAGAIN`, không phải `ENOMEM`**: `madvise()` đổi `-ENOMEM` của lần tách thành `-EAGAIN`, với lý do ghi trong comment là tài nguyên kernel tạm thời thiếu ([madvise.c dòng 1097-1102](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1097-L1102)). Chương trình nào coi `EAGAIN` là lỗi tạm thời và gọi lại sẽ nhận `EAGAIN` mãi, chừng nào `map_count` chưa giảm.
- **g: `mremap()` phải dời mapping**: lỗi ở 65530 và 65527, thành công ở 65526. 65527 bằng giới hạn trừ 3, đúng mốc `>= max - 3` của `move_vma()`.
- **h: `malloc(1 MiB)`**: glibc cấp khối này bằng một `mmap()` riêng ([mục 5.2 của virtual_memory.md](../virtual_memory.md#52-khối-lớn-và-ngưỡng-mmap)). Ở 65530 nó thành công và đưa `map_count` lên 65531. Ở 65531 nó trả `NULL` với `ENOMEM`. `malloc(64)` vẫn thành công, vì khối nhỏ lấy từ heap đã có, không cần VMA mới.
- **i: `mprotect()` page giữa ở 65529 nhận `ENOMEM`, nhưng `map_count` lên 65530 và vùng thành 2 VMA**: đổi cờ page giữa cần tách hai lần. `vma_modify()` tách ở điểm đầu của page trước, khi `map_count` còn 65529, nên lần này thành công. Lần tách ở điểm cuối gặp 65530 và bị từ chối. Không bước nào hoàn tác lần tách đầu ([mmap.c dòng 2449-2461](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2449-L2461)). Quyền của page không đổi, nhưng cây VMA đã đổi: lời gọi lỗi vẫn để lại một VMA thừa.
- **Hai hàng thụt lề sau i**: đưa vùng về 1 VMA. Page giữa giờ là page đầu của VMA thứ hai, nên `munmap()` nó không vướng phép kiểm ở dòng 2541 của `mmap.c`. Lần tách ở điểm cuối của page đi qua `__split_vma()`, không kiểm giới hạn ([mmap.c dòng 2556-2560](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2556-L2560)). Map lại page đó bằng `MAP_FIXED_NOREPLACE` qua được phép kiểm `>` của `do_mmap()` ở 65530, rồi gộp với cả hai VMA kề bên, nên `map_count` giảm còn 65529.
- **Dòng cuối**: sau khi bỏ 300 mapping, mọi thao tác thành công. `map_count` tăng 1 so với dòng trên, vì `munmap()` page giữa để lại hai VMA.

> **Chạm giới hạn `vm.max_map_count` không báo "hết VMA".** Process nhận `ENOMEM` từ `mmap()`, `mprotect()`, `munmap()` hay `mlock()`, nhận `EAGAIN` từ `madvise()`, và `malloc()` trả `NULL`, trong khi RAM còn trống. Đếm số dòng của `/proc/<pid>/maps` là cách kiểm nhanh nhất.

## 4. Tạo, gộp và tách VMA

Kernel giữ số VMA ít nhất có thể. Mapping mới nằm sát một VMA tương thích thì được gộp vào VMA đó, không tạo VMA mới. Thao tác chỉ trên một phần VMA thì tách VMA ra. Vì vậy số dòng của maps không bằng số lần gọi `mmap()`. [Mục 2.3 của virtual_memory.md](../virtual_memory.md#23-bản-đồ-đầy-đủ-của-một-process) và [mục 5.2](../virtual_memory.md#52-khối-lớn-và-ngưỡng-mmap) đã gặp một dòng 1040 KiB, là khối `malloc(1 << 20)` gộp với mapping TLS 12 KiB ngay trên nó. Mục này nói kernel chọn chỗ cho mapping, gộp và tách VMA theo quy tắc nào.

### 4.1. Chọn địa chỉ

`mmap()` không có `MAP_FIXED` thì kernel tự chọn địa chỉ bằng `get_unmapped_area()` ([mmap.c dòng 1813-1858](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1813-L1858)). Với mapping anonymous private, hàm này gọi `thp_get_unmapped_area()` ([mmap.c dòng 1838-1847](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1838-L1847)). Hàm đó lại gọi `arch_get_unmapped_area_topdown()`, hàm chọn địa chỉ của x86-64 với layout mặc định ([huge_memory.c dòng 852-864](https://github.com/torvalds/linux/blob/v6.8/mm/huge_memory.c#L852-L864), [sys_x86_64.c dòng 160-232](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c#L160-L232)). Hàm cuối quyết định theo thứ tự sau:

1. **`MAP_FIXED`**: dùng đúng địa chỉ được truyền, không kiểm gì (dòng 175 của `sys_x86_64.c`).
2. **Có gợi ý**: dùng địa chỉ gợi ý nếu dải `[addr, addr + len)` còn trống, kể cả khoảng guard gap trước một stack (dòng 182-190). Gợi ý trùng một mapping đã có thì bị bỏ qua, và kernel chuyển sang bước 3.
3. **Còn lại**: tìm khoảng trống cao nhất dưới `mmap_base` đủ chứa mapping, rồi đặt mapping ở đỉnh khoảng trống đó, sát mapping phía trên (dòng 194-219, [mmap.c dòng 1645-1648](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1645-L1648)). Phép tìm dùng mảng `gap` của maple tree (mục 3.1).

`MAP_FIXED_NOREPLACE` cũng dùng đúng địa chỉ được truyền, nhưng `do_mmap()` trả `EEXIST` nếu dải đó đã giao với một VMA ([mmap.c dòng 1240-1245](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1240-L1245), [dòng 1260-1291](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1260-L1291)). `MAP_FIXED` thì gỡ mọi mapping cũ trong dải mà không báo gì (mục 4.4).

`thp_get_unmapped_area()` thêm một bước cho mapping dài từ 2 MiB trở lên, để mapping có thể dùng transparent huge page. Nó xin chỗ cho `len + 2 MiB`, rồi chọn trong chỗ đó một điểm đầu chia hết cho 2 MiB ([huge_memory.c dòng 818-849](https://github.com/torvalds/linux/blob/v6.8/mm/huge_memory.c#L818-L849)). Điểm thấp nhất của chỗ tìm được đã chia hết cho 2 MiB thì nó lấy điểm cao hơn 2 MiB, để mapping kết thúc sát mapping phía trên (dòng 844-846). Nếu không, nó làm tròn điểm thấp nhất lên tới biên 2 MiB kế tiếp (dòng 848). Gợi ý còn trống thì được dùng nguyên, không căn (dòng 839-840). Bước này có từ kernel 6.7 ([commit efa7df3e3bb5](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=efa7df3e3bb5da8e6abbe37727417f32a37fba47)).

Chương trình dưới đây kiểm các quy tắc trên. Với mỗi độ dài, một process con mới gọi hai `mmap()` anonymous private liên tiếp, không gợi ý. Nó in điểm đầu của mỗi mapping chia lấy dư cho 2 MiB (`%2M`), khoảng cách từ cuối mapping thứ hai tới đầu mapping thứ nhất, và số VMA phủ cả hai. Mapping nào rơi vào một lỗ giữa hai mapping có sẵn thì nó in thêm kích thước lỗ, hai mapping kề, và số lỗ cao hơn cũng đủ chỗ. Process con cuối thử ba gợi ý:

<details>
<summary>Code</summary>

```cpp
// Where get_unmapped_area() puts two anonymous mmap()s in a row. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra placement.cpp -o /tmp/placement && /tmp/placement
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef unsigned long ulong;
const ulong kib = 1024, mib = 1024 * kib, huge = 2 * mib;

struct area { ulong lo, hi; char perm[5]; char name[40]; };
area maps[256];
int n_maps;

// Snapshot /proc/self/maps without malloc (no new mapping).
void read_maps() {
  static char buf[1 << 16];
  int fd = open("/proc/self/maps", O_RDONLY);
  long len = 0, r;
  while ((r = read(fd, buf + len, sizeof buf - 1 - len)) > 0) len += r;
  close(fd);
  buf[len] = 0;
  n_maps = 0;
  for (char *line = buf, *eol; (eol = strchr(line, '\n')); line = eol + 1) {
    *eol = 0;
    area &a = maps[n_maps++];
    char path[256] = "anon";
    sscanf(line, "%lx-%lx %4s %*s %*s %*s %255s", &a.lo, &a.hi, a.perm, path);
    const char *base = strrchr(path, '/');
    snprintf(a.name, sizeof a.name, "%s", base ? base + 1 : path);
  }
}

// Describe the free gap of the last snapshot that [p, p+len) fell into,
// if it is a hole between mappings (not the big free area).
void note_gap(char *out, const char *who, ulong p, ulong len) {
  int i = 0, top = 0;
  while (maps[i + 1].hi <= p) i++;
  ulong size = maps[i + 1].lo - maps[i].hi;
  if (size >= 64 * mib) return;
  while (strcmp(maps[top + 1].name, "[stack]")) top++;
  int higher = 0;  // free gaps above this one, below the top mapping
  for (int j = i + 1; j < top; j++) higher += maps[j + 1].lo - maps[j].hi >= len;
  out += strlen(out);
  sprintf(out, "  %s fell into a %lu KiB hole between %s %s and %s %s; "
          "higher holes that fit: %d\n", who, size / kib, maps[i].perm,
          maps[i].name, maps[i + 1].perm, maps[i + 1].name, higher);
}

int count_vmas(ulong lo, ulong hi) {
  read_maps();
  int n = 0;
  for (int i = 0; i < n_maps; i++) n += maps[i].lo < hi && maps[i].hi > lo;
  return n;
}

ulong map_at(ulong hint, ulong len) {
  return (ulong)mmap((void *)hint, len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

void pair_case(ulong len) {
  char holes[512] = "";
  read_maps();
  ulong a = map_at(0, len);
  note_gap(holes, "first ", a, len);
  read_maps();
  ulong b = map_at(0, len);
  note_gap(holes, "second", b, len);
  ulong lo = a < b ? a : b, hi = (a > b ? a : b) + len;
  printf("len %4lu KiB  first%%2M %4lu KiB  second%%2M %4lu KiB  "
         "first-(second+len) %4ld KiB  vmas %d\n%s",
         len / kib, a % huge / kib, b % huge / kib, (long)(a - (b + len)) / 1024,
         count_vmas(lo, hi), holes);
}

void hint_case() {
  ulong ref = map_at(0, 4 * kib);
  ulong base = (ref - 64 * mib) & ~(huge - 1);
  ulong got = map_at(base, 4 * kib);
  printf("hint free, 4 KiB: got-hint %ld KiB\n", (long)(got - base) / 1024);
  ulong hint = base + 8 * mib + 4 * kib;
  got = map_at(hint, huge);
  printf("hint free, 2 MiB at hint%%2M %lu KiB: got-hint %ld KiB  got%%2M %lu KiB\n",
         hint % huge / kib, (long)(got - hint) / 1024, got % huge / kib);
  got = map_at(ref, 4 * kib);
  munmap((void *)got, 4 * kib);
  ulong plain = map_at(0, 4 * kib);
  printf("hint mapped, 4 KiB: got-hint %ld KiB  same as no-hint: %s\n",
         (long)(got - ref) / 1024, got == plain ? "yes" : "no");
}

int main() {
  const ulong lens[] = {4 * kib, mib, 2 * mib, 3 * mib, 2 * mib + 4 * kib, 4 * mib};
  for (ulong len : lens) {
    fflush(stdout);
    if (fork() == 0) { pair_case(len); fflush(stdout); _exit(0); }
    wait(nullptr);
  }
  fflush(stdout);
  if (fork() == 0) { hint_case(); fflush(stdout); _exit(0); }
  wait(nullptr);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra placement.cpp -o /tmp/placement && /tmp/placement
# -> len    4 KiB  first%2M 1196 KiB  second%2M  964 KiB  first-(second+len)  228 KiB  vmas 6
# ->   first  fell into a 4 KiB hole between r--p ld-linux-x86-64.so.2 and r--p ld-linux-x86-64.so.2; higher holes that fit: 0
# ->   second fell into a 76 KiB hole between rw-p anon and rw-p anon; higher holes that fit: 0
# -> len 1024 KiB  first%2M 1740 KiB  second%2M  716 KiB  first-(second+len)    0 KiB  vmas 1
# -> len 2048 KiB  first%2M    0 KiB  second%2M    0 KiB  first-(second+len)    0 KiB  vmas 1
# -> len 3072 KiB  first%2M    0 KiB  second%2M    0 KiB  first-(second+len) 1024 KiB  vmas 2
# -> len 2052 KiB  first%2M    0 KiB  second%2M    0 KiB  first-(second+len) 2044 KiB  vmas 2
# -> len 4096 KiB  first%2M    0 KiB  second%2M    0 KiB  first-(second+len)    0 KiB  vmas 1
# -> hint free, 4 KiB: got-hint 0 KiB
# -> hint free, 2 MiB at hint%2M 4 KiB: got-hint 0 KiB  got%2M 4 KiB
# -> hint mapped, 4 KiB: got-hint -232 KiB  same as no-hint: yes
for i in 1 2 3 4 5; do /tmp/placement | md5sum; done | uniq -c
# ->       1 e231b6c68ea5edd80de97eccc899e08e  -
# ->       1 cc5422f0834ebf79900121c0667e215f  -
# ->       1 1002b84d7e2347513602efd0899206c2  -
# ->       1 e92f0a1486058a91f715f63c49bc2b4a  -
# ->       1 cee1e8554265ca9221aaa3fd93b59fbf  -
for i in 1 2 3 4 5; do /tmp/placement | sed -E '/^len +(4|1024) KiB/s/%2M +[0-9]+/%2M -/g' | md5sum; done | uniq -c
# ->       5 2d80e93cf50809d6db2f85609dcac354  -
```

</details>

Từng dòng:

- **4 KiB, `first` rơi vào lỗ 4 KiB giữa hai mapping `r--p` của `ld.so`**: lỗ này là khoảng trống cao nhất đủ chứa 4 KiB (`higher holes that fit: 0`), nên bước 3 chọn nó. Lỗ nằm trong ảnh của `ld.so`: kernel map cả dải của trình nạp, rồi gỡ phần sau segment đầu và map từng segment ở chỗ của nó, nên page giữa hai segment để trống ([binfmt_elf.c dòng 379-383](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L379-L383)). `first%2M` đổi theo lần chạy, vì ASLR dời `mmap_base` theo từng page.
- **4 KiB, `second` rơi vào lỗ 76 KiB giữa hai mapping anonymous `rw-p`**: lỗ của `ld.so` đã đầy, nên mapping thứ hai lấy đỉnh của khoảng trống cao nhất kế tiếp. Nằm giữa hai mapping là một VMA anonymous 8 KiB và ba segment đầu của `ld.so`, nên khoảng cách là 228 KiB và có 6 VMA. Mapping thứ hai nằm sát VMA 8 KiB nhưng không gộp với nó. Process con nhận VMA đó qua `fork()`, nên danh sách `anon_vma_chain` của nó có hai mục (mục 4.3, hàng 9f).
- **1 MiB: khoảng cách 0, `vmas 1`**: dưới 2 MiB thì không căn. Không lỗ nào đủ 1 MiB, nên mapping thứ nhất lấy đỉnh khoảng trống lớn dưới các thư viện. Mapping thứ hai nằm ngay dưới nó, và `mmap_region()` nới VMA thứ nhất xuống thay vì tạo VMA mới (mục 4.2).
- **2 MiB và 4 MiB: `%2M` bằng 0, khoảng cách 0, `vmas 1`**: gọi F là điểm đầu của mapping thứ nhất. Chỗ tìm được cho mapping thứ hai là `[F - len - 2 MiB, F)`. Độ dài là bội của 2 MiB nên điểm thấp nhất đã căn, và dòng 844-846 chọn `F - len`: mapping thứ hai kết thúc đúng ở F và gộp với mapping thứ nhất.
- **3 MiB và 2 MiB + 4 KiB: `%2M` bằng 0, nhưng cách nhau 1024 KiB và 2044 KiB, `vmas 2`**: điểm thấp nhất không căn, nên dòng 848 làm tròn nó lên. Mapping thứ hai bắt đầu ở `F - round_up(len, 2 MiB)`, nên khoảng trống còn lại là `round_up(len, 2 MiB) - len`: 4096 - 3072 = 1024 KiB, và 4096 - 2052 = 2044 KiB.
- **Ba dòng `hint`**: gợi ý 4 KiB còn trống được dùng đúng (`got-hint 0`). Gợi ý 2 MiB còn trống, lệch biên 2 MiB 4 KiB, cũng được dùng đúng và không căn. Gợi ý trùng một mapping đã có thì bị bỏ qua: địa chỉ nhận được bằng địa chỉ của một `mmap()` không gợi ý (`same as no-hint: yes`).
- **Năm dòng md5 khác nhau, rồi dòng `5 2d80e9...`**: chỉ cột `%2M` của hai dòng 4 KiB và 1 MiB đổi theo lần chạy. Thay các cột đó bằng `-` thì năm lần chạy cho cùng output.

> **Hai `mmap()` liên tiếp chỉ gộp khi mapping sau kết thúc đúng ở điểm đầu của mapping trước.** Dưới 2 MiB, mapping sau nằm ngay dưới mapping trước, trừ khi phía trên còn một lỗ đủ chứa nó. Từ 2 MiB trở lên, điểm đầu luôn chia hết cho 2 MiB. Độ dài là bội của 2 MiB thì hai mapping sát nhau và gộp. Độ dài khác để lại khoảng trống `round_up(len, 2 MiB) - len`, nên không gộp.

### 4.2. Tạo VMA trong `mmap_region()`

Có địa chỉ rồi, `do_mmap()` tính `vm_flags` (mục 5) và gọi `mmap_region()`. Hàm này chạy dưới `mmap_lock` ở chế độ write, theo các bước sau ([mmap.c dòng 2722-2953](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2722-L2953)):

<div align="center">

| Bước | Dòng | Việc |
|---:|:---|:---|
| 1 | 2739-2751 | `may_expand_vm()`: kiểm `RLIMIT_AS` |
| 2 | 2754 | `do_vmi_munmap()`: gỡ mọi mapping cũ trong dải, trường hợp `MAP_FIXED` |
| 3 | 2760-2765 | Mapping private có quyền ghi, không có `MAP_NORESERVE`, được tính vào bộ nhớ đã commit và nhận cờ `VM_ACCOUNT` |
| 4 | 2775-2803 | Thử nới VMA ngay trước hay ngay sau thay vì tạo VMA mới |
| 5 | 2814-2825 | `vm_area_alloc()`, gán `vm_start`, `vm_end`, `vm_flags`, `vm_page_prot`, `vm_pgoff` |
| 6 | 2829 | Mapping file: gọi hàm `mmap` của filesystem hay driver |
| 7 | 2900-2901 | Thêm VMA vào maple tree, tăng `map_count` |
| 8 | 2928-2950 | Cập nhật `total_vm`, `locked_vm`, đặt `VM_SOFTDIRTY`, tính lại `vm_page_prot` |

</div>

Bước 4 là chỗ gộp lúc tạo: mapping mới khớp với VMA kề bên theo quy tắc ở mục 4.3 thì kernel chỉ nới VMA đó bằng `vma_expand()`, và `map_count` không tăng. `mmap_region()` không nạp page nào. Với `MAP_POPULATE` hay `MAP_LOCKED`, page được nạp sau khi `mmap()` đã unlock `mmap_lock` ([util.c dòng 543-563](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L543-L563)).

### 4.3. Gộp và tách

Hai VMA kề nhau chỉ gộp được khi mọi điều kiện dưới đây đều đúng ([mmap.c dòng 715-809](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L715-L809), [dòng 863-927](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L863-L927)). Cột cuối là hàng của lab bên dưới kiểm điều kiện đó:

<div align="center">

| Điều kiện | Dòng trong `mmap.c` | Hàng lab |
|:---|:---|:---|
| Hai dải sát nhau | 863-927 | 1 |
| `vm_flags` giống nhau, không tính `VM_SOFTDIRTY` | 733 | 2, 3, 6, 7, 13 |
| Cùng một `struct file`, không chỉ cùng inode | 735 | 8c |
| `vm_pgoff` nối tiếp: `vm_pgoff` của VMA trước cộng số page của nó bằng `vm_pgoff` của VMA sau | 805 | 8b, 12c, 12d |
| Cùng tên đặt bằng `PR_SET_VMA_ANON_NAME` | 741 | 5 |
| Cùng `anon_vma`, kể cả cùng chưa có | 746-757 | 9a, 9b, 9e |
| Hoặc một bên chưa có `anon_vma`, và VMA đích có đúng một mục trong `anon_vma_chain` | 746-757 | 7b, 9c, 9d, 9f, 9g, 12a |
| Không có cờ `VM_SPECIAL` (`VM_IO`, `VM_PFNMAP`, `VM_MIXEDMAP`, `VM_DONTEXPAND`), cùng NUMA policy | 889, 906, 915 | không có |

</div>

`is_mergeable_vma()` còn hai điều kiện ít gặp với mapping thường (dòng 737-740). Hai VMA phải cùng ngữ cảnh userfaultfd. Khi phép gộp phải xóa một VMA, VMA đó không được có hàm `vm_ops->close`. Mapping anonymous không có `vm_ops`, và `vm_ops` của mapping file thường không có hàm `close` ([filemap.c dòng 3609-3613](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3609-L3613)). Mapping tạo bằng `mmap()` thường cũng không mang cờ nào của `VM_SPECIAL`, nên lab không có hàng cho điều kiện đó.

Điều kiện về `anon_vma` không đối xứng. Gọi dải đang được tạo hay đổi cờ là dải mới, và VMA kề bên sẽ được nới ra để chứa nó là VMA đích. `is_mergeable_anon_vma()` nhận một bên chưa có `anon_vma` chỉ khi danh sách `anon_vma_chain` của VMA đích có đúng một mục (dòng 746-757). Vì vậy VMA đích đã có `anon_vma` gộp được dải mới chưa có. VMA đích chưa có `anon_vma` có danh sách rỗng, nên không gộp được dải mới đã có.

Comment của hàm nói phép thử một mục này để tránh gộp các VMA chép từ process cha. VMA của process con có hai mục: `anon_vma_fork()` nối nó vào `anon_vma` của cha, rồi tạo một `anon_vma` riêng cho con và nối thêm ([rmap.c dòng 335-395](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c#L335-L395)). `anon_vma_clone()` có nhánh dùng lại một `anon_vma` cũ thay vì tạo mới, nhưng chỉ khi không còn VMA nào trỏ tới `anon_vma` đó ([rmap.c dòng 301-311](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c#L301-L311)). VMA của cha vẫn trỏ tới, nên con nhận `anon_vma` mới. `fork()` không thêm mục nào vào VMA của cha. Kết quả: cùng một lệnh gộp được ở process cha mà không gộp được ở process con.

Tách VMA do `__split_vma()` làm ([mmap.c dòng 2322-2416](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2322-L2416)). Nó chép VMA cũ thành VMA mới bằng `vm_area_dup()`, rồi chia dải tại địa chỉ tách. Nửa trên có `vm_pgoff` tăng thêm số page của nửa dưới, nên mapping file vẫn trỏ đúng chỗ trong file. `anon_vma_clone()` cho VMA mới cùng `anon_vma` với VMA cũ. `mprotect()`, `madvise()` và `mlock()` đi qua `vma_modify()`: hàm này thử gộp dải được sửa với VMA kề bên trước, không gộp được thì tách tại điểm đầu và điểm cuối của dải ([mmap.c dòng 2418-2464](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2418-L2464)).

Hình dưới cho thấy `mprotect(PROT_READ)` trên page giữa của ba page `rw-p` tách một VMA thành ba (`__split_vma()` hai lần, `map_count` tăng 2). Rồi `mprotect(PROT_READ | PROT_WRITE)` trả lại quyền cũ, và `vma_merge()` gộp ba VMA lại thành một:

<p align="center">
  <img src="images/split_merge.svg" alt="Một VMA ba page bị mprotect tách thành ba VMA, rồi gộp lại thành một khi quyền trở về như cũ">
</p>

Chương trình dưới đây kiểm từng quy tắc trên. Nó giữ một vùng 256 page `PROT_NONE` làm hàng xóm cố định, rồi dựng mỗi hàng trong một lát riêng của vùng bằng `MAP_FIXED`, các lát cách nhau ít nhất một page `PROT_NONE`. Page `PROT_NONE` không bao giờ gộp với page thử, vì thiếu `VM_READ`, `VM_WRITE` và `VM_ACCOUNT`. Mỗi hàng đổi đúng một đầu vào so với hàng cơ sở, rồi in số VMA phủ lát đó và từng VMA dưới dạng offset tính từ đầu lát. Hàng 9f chạy trong process con sau `fork()`. Hàng 13 in thêm dòng `VmFlags` của từng VMA, và chạy cuối vì nó xóa cờ soft-dirty của mọi VMA trong process:

<details>
<summary>Code</summary>

```cpp
// Which mmap/mprotect/munmap/madvise/mlock/mremap calls merge or split VMAs. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra vma_merge.cpp -o /tmp/vma_merge && /tmp/vma_merge
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0
#endif

const int rw = PROT_READ | PROT_WRITE, rwx = rw | PROT_EXEC, ro = PROT_READ;
const long pg = 4096;

struct vma { long lo, hi; char perm[5], name[24]; };
struct row { const char *what; int n; vma v[4]; const char *note; int err, byte; char fl[128]; };

static row rows[40];
static int nrows;
static char buf[1 << 20];
static char *base;
static int nslice;

static void die(const char *what) { perror(what); exit(1); }

// Each slice starts one page after an 8-page boundary; the rest stays PROT_NONE.
static char *slice() { return base + (8 * nslice++ + 1) * pg; }

static char *map(char *at, int pages, int prot) {
  if (mmap(at, pages * pg, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != at) die("mmap");
  return at;
}

static void ck(int ret, const char *what) { if (ret != 0) die(what); }

static void name(char *at, const char *s) {
  ck(prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long)at, pg, (unsigned long)s), "prctl");
}

static char *field(char *f) {
  f = strchr(f, ' ');
  while (f && *f == ' ') f++;
  return f;
}

static void slurp(const char *path) {
  int fd = open(path, O_RDONLY);
  long len = 0, k;
  while ((k = read(fd, buf + len, sizeof buf - 1 - len)) > 0) len += k;
  close(fd);
  buf[len] = 0;
}

// Record the VMAs that intersect [lo, lo + pages) from /proc/self/maps.
static row &snap(const char *what, char *lo, int pages) {
  row &r = rows[nrows++];
  r = row{what, 0, {}, nullptr, -1, -1, ""};
  slurp("/proc/self/maps");
  unsigned long a = (unsigned long)lo, b = a + pages * pg;
  for (char *p = buf; *p;) {
    char *eol = strchr(p, '\n'), *q;
    *eol = 0;
    unsigned long s = strtoul(p, &q, 16), e = strtoul(q + 1, &q, 16);
    if (s < b && e > a && r.n < 4) {
      vma &v = r.v[r.n++];
      v.lo = s - a;
      v.hi = e - a;
      memcpy(v.perm, q + 1, 4);
      char *f = q + 1;
      for (int i = 0; i < 4 && f; i++) f = field(f);
      strncpy(v.name, f ? f : "", sizeof v.name - 1);
    }
    p = eol + 1;
  }
  return r;
}

// Append the smaps VmFlags of the VMA that starts at base + page to the row.
static void vmflags(row &r, char *base, int page) {
  slurp("/proc/self/smaps");
  char key[32];
  snprintf(key, sizeof key, "\n%lx-", (unsigned long)(base + page * pg));
  char *f = strstr(strstr(buf, key), "VmFlags: ") + 9;
  int n = strlen(r.fl);
  // The kernel ends the VmFlags line with "flag \n": drop the last space.
  snprintf(r.fl + n, sizeof r.fl - n, "    +%d VmFlags: %.*s\n", page, (int)strcspn(f, "\n") - 1, f);
}

static void nine(const char *what, bool w0, bool w1) {
  volatile char *s = slice();
  map((char *)s, 1, rw);
  map((char *)s + pg, 1, rwx);
  if (w0) s[0] = 1;
  if (w1) s[pg] = 1;
  ck(mprotect((char *)s + pg, pg, rw), "mprotect");
  snap(what, (char *)s, 2);
}

// As 9c, but fork() after the write; the child, then the parent, mprotect +1.
static void nine_fork() {
  volatile char *s = slice();
  map((char *)s, 1, rw);
  map((char *)s + pg, 1, rwx);
  s[0] = 1;
  int fds[2], st;
  ck(pipe(fds), "pipe");
  pid_t pid = fork();
  if (pid < 0) die("fork");
  if (pid == 0) {
    ck(mprotect((char *)s + pg, pg, rw), "mprotect");
    row &r = snap("9f  as 9c, fork, mprotect(+1, rw) in child", (char *)s, 2);
    _exit(write(fds[1], &r, sizeof r) == sizeof r ? 0 : 1);
  }
  // The child's row comes back through the pipe; the parent prints all rows at the end.
  if (waitpid(pid, &st, 0) != pid || st != 0 || read(fds[0], &rows[nrows++], sizeof(row)) != sizeof(row)) die("child");
  ck(mprotect((char *)s + pg, pg, rw), "mprotect");
  snap("9g  as 9f, then mprotect(+1, rw) in parent", (char *)s, 2);
}

static void move(char *from, char *to) {
  if (mremap(from, pg, pg, MREMAP_MAYMOVE | MREMAP_FIXED, to) != to) die("mremap");
}

static void twelve(const char *what, bool write) {
  char *a = map(slice(), 1, rw);
  volatile char *b = map(slice(), 1, rw);
  if (write) b[0] = 1;
  move((char *)b, a + pg);
  snap(what, a, 2);
}

int main() {
  base = (char *)mmap(nullptr, 256 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) die("mmap");
  char *s;

  s = map(slice(), 1, rw);
  map(s + pg, 1, rw);
  snap("1   mmap rw +0, mmap rw +1", s, 2);

  s = map(slice(), 1, rw);
  map(s + pg, 1, ro);
  snap("2   mmap rw +0, mmap r +1", s, 2);

  s = map(slice(), 3, rw);
  ck(mprotect(s + pg, pg, ro), "mprotect");
  snap("3a  rw x3, mprotect(+1, r)", s, 3);
  ck(mprotect(s + pg, pg, rw), "mprotect");
  snap("3b  then mprotect(+1, rw)", s, 3);

  s = map(slice(), 3, rw);
  ck(munmap(s + pg, pg), "munmap");
  snap("4   rw x3, munmap(+1)", s, 3);

  s = map(slice(), 2, rw);
  name(s, "a");
  snap("5a  rw x2, name(+0, a)", s, 2);
  name(s + pg, "a");
  snap("5b  then name(+1, a)", s, 2);
  s = map(slice(), 2, rw);
  name(s, "a");
  name(s + pg, "b");
  snap("5c  rw x2, name(+0, a), name(+1, b)", s, 2);

  s = map(slice(), 3, rw);
  ck(madvise(s + pg, pg, MADV_DONTDUMP), "madvise");
  snap("6a  rw x3, MADV_DONTDUMP(+1)", s, 3);
  ck(madvise(s + pg, pg, MADV_DODUMP), "madvise");
  snap("6b  then MADV_DODUMP(+1)", s, 3);

  s = map(slice(), 3, rw);
  ck(mlock(s + pg, pg), "mlock");
  snap("7a  rw x3, mlock(+1)", s, 3);
  ck(munlock(s + pg, pg), "munlock");
  snap("7b  then munlock(+1)", s, 3);
  s = map(slice(), 3, rw);
  ck(mlock2(s + pg, pg, MLOCK_ONFAULT), "mlock2");
  snap("7c  rw x3, mlock2(+1, MLOCK_ONFAULT)", s, 3);
  ck(munlock(s + pg, pg), "munlock");
  snap("7d  then munlock(+1)", s, 3);

  const char *path = "/tmp/vma_merge.dat";
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, 4 * pg) != 0) die("file");
  int fd2 = open(path, O_RDONLY);
  if (fd2 < 0) die("open");
  const int fl = MAP_PRIVATE | MAP_FIXED;
  long offs[3][2] = {{0, pg}, {0, 2 * pg}, {0, pg}};
  const char *what8[3] = {"8a  file off 0 at +0, off 4096 at +1",
                          "8b  file off 0 at +0, off 8192 at +1",
                          "8c  as 8a, +1 from a second open()"};
  for (int i = 0; i < 3; i++) {
    s = slice();
    if (mmap(s, pg, ro, fl, fd, offs[i][0]) != s) die("mmap");
    if (mmap(s + pg, pg, ro, fl, i == 2 ? fd2 : fd, offs[i][1]) != s + pg) die("mmap");
    snap(what8[i], s, 2);
  }

  nine("9a  rw +0, rwx +1, write both, mprotect(+1, rw)", true, true);
  nine("9b  as 9a, write none", false, false);
  nine("9c  as 9a, write +0 only", true, false);
  nine("9d  as 9a, write +1 only", false, true);
  volatile char *v = map(slice(), 2, rw);
  ck(madvise((char *)v + pg, pg, MADV_DONTDUMP), "madvise");
  v[0] = 1;
  v[pg] = 1;
  ck(madvise((char *)v + pg, pg, MADV_DODUMP), "madvise");
  snap("9e  rw x2, DONTDUMP(+1), write both, DODUMP(+1)", (char *)v, 2);
  nine_fork();

  v = map(slice(), 3, rw);
  for (int i = 0; i < 3; i++) v[i * pg] = 0x11;
  map((char *)v + pg, 1, rw);
  int byte = v[pg];
  snap("10a rw x3 written, MAP_FIXED rw over +1", (char *)v, 3).byte = byte;
  void *p = mmap((char *)v + pg, pg, rw, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  snap("10b then MAP_FIXED_NOREPLACE over +1", (char *)v, 3).err = p == MAP_FAILED ? errno : 0;

  s = map(slice(), 1, rw);
  ck(munmap(s + pg, pg), "munmap");
  p = mremap(s, pg, 2 * pg, 0);
  snap("11a rw +0, +1 free, mremap(1 -> 2 pages)", s, 2).note = p == s ? "same address: yes" : "same address: no";
  s = map(slice(), 1, rw);
  map(s + pg, 1, ro);
  p = mremap(s, pg, 2 * pg, 0);
  snap("11b rw +0, r +1, mremap(1 -> 2 pages)", s, 2).err = p == MAP_FAILED ? errno : 0;
  p = mremap(s, pg, 2 * pg, MREMAP_MAYMOVE);
  if (p == MAP_FAILED) die("mremap");
  snap("11c then with MREMAP_MAYMOVE", s, 2).note = p != s ? "moved: yes" : "moved: no";

  twelve("12a rw +0; written page moved to +1", true);
  twelve("12b rw +0; unwritten page moved to +1", false);
  v = map(slice(), 3, rw);
  for (int i = 0; i < 3; i++) v[i * pg] = 1;
  ck(munmap((char *)v + pg, pg), "munmap");
  move((char *)v + 2 * pg, (char *)v + pg);
  snap("12c rw x3 written, munmap(+1), move +2 to +1", (char *)v, 3);
  v = map(slice(), 3, rw);
  for (int i = 0; i < 3; i++) v[i * pg] = 1;
  s = slice();
  move((char *)v + pg, s);
  move(s, (char *)v + pg);
  snap("12d rw x3 written, move +1 away and back", (char *)v, 3);

  // Last: clear_refs 4 clears VM_SOFTDIRTY on every VMA of the process.
  s = map(slice(), 1, rw);
  int cr = open("/proc/self/clear_refs", O_WRONLY);
  if (cr < 0 || write(cr, "4", 1) != 1) die("clear_refs");
  map(s + pg, 1, ro);
  row &r13 = snap("13a rw +0, clear_refs 4, mmap r +1", s, 2);
  vmflags(r13, s, 0);
  vmflags(r13, s, 1);
  ck(mprotect(s + pg, pg, rw), "mprotect");
  vmflags(snap("13b then mprotect(+1, rw)", s, 2), s, 0);

  unlink(path);
  for (int i = 0; i < nrows; i++) {
    row &r = rows[i];
    printf("%-48s %d:", r.what, r.n);
    for (int j = 0; j < r.n; j++)
      printf(" +0x%04lx-0x%04lx %s%s%s", r.v[j].lo, r.v[j].hi, r.v[j].perm, r.v[j].name[0] ? " " : "", r.v[j].name);
    if (r.note) printf("  %s", r.note);
    if (r.err >= 0) printf("  errno %s", r.err ? strerrorname_np(r.err) : "0");
    if (r.byte >= 0) printf("  byte0 of +1 = %d", r.byte);
    printf("\n%s", r.fl);
  }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra vma_merge.cpp -o /tmp/vma_merge && /tmp/vma_merge
# -> 1   mmap rw +0, mmap rw +1                       1: +0x0000-0x2000 rw-p
# -> 2   mmap rw +0, mmap r +1                        2: +0x0000-0x1000 rw-p +0x1000-0x2000 r--p
# -> 3a  rw x3, mprotect(+1, r)                       3: +0x0000-0x1000 rw-p +0x1000-0x2000 r--p +0x2000-0x3000 rw-p
# -> 3b  then mprotect(+1, rw)                        1: +0x0000-0x3000 rw-p
# -> 4   rw x3, munmap(+1)                            2: +0x0000-0x1000 rw-p +0x2000-0x3000 rw-p
# -> 5a  rw x2, name(+0, a)                           2: +0x0000-0x1000 rw-p [anon:a] +0x1000-0x2000 rw-p
# -> 5b  then name(+1, a)                             1: +0x0000-0x2000 rw-p [anon:a]
# -> 5c  rw x2, name(+0, a), name(+1, b)              2: +0x0000-0x1000 rw-p [anon:a] +0x1000-0x2000 rw-p [anon:b]
# -> 6a  rw x3, MADV_DONTDUMP(+1)                     3: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p +0x2000-0x3000 rw-p
# -> 6b  then MADV_DODUMP(+1)                         1: +0x0000-0x3000 rw-p
# -> 7a  rw x3, mlock(+1)                             3: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p +0x2000-0x3000 rw-p
# -> 7b  then munlock(+1)                             3: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p +0x2000-0x3000 rw-p
# -> 7c  rw x3, mlock2(+1, MLOCK_ONFAULT)             3: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p +0x2000-0x3000 rw-p
# -> 7d  then munlock(+1)                             1: +0x0000-0x3000 rw-p
# -> 8a  file off 0 at +0, off 4096 at +1             1: +0x0000-0x2000 r--p /tmp/vma_merge.dat
# -> 8b  file off 0 at +0, off 8192 at +1             2: +0x0000-0x1000 r--p /tmp/vma_merge.dat +0x1000-0x2000 r--p /tmp/vma_merge.dat
# -> 8c  as 8a, +1 from a second open()               2: +0x0000-0x1000 r--p /tmp/vma_merge.dat +0x1000-0x2000 r--p /tmp/vma_merge.dat
# -> 9a  rw +0, rwx +1, write both, mprotect(+1, rw)  1: +0x0000-0x2000 rw-p
# -> 9b  as 9a, write none                            1: +0x0000-0x2000 rw-p
# -> 9c  as 9a, write +0 only                         1: +0x0000-0x2000 rw-p
# -> 9d  as 9a, write +1 only                         2: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p
# -> 9e  rw x2, DONTDUMP(+1), write both, DODUMP(+1)  2: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p
# -> 9f  as 9c, fork, mprotect(+1, rw) in child       2: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p
# -> 9g  as 9f, then mprotect(+1, rw) in parent       1: +0x0000-0x2000 rw-p
# -> 10a rw x3 written, MAP_FIXED rw over +1          1: +0x0000-0x3000 rw-p  byte0 of +1 = 0
# -> 10b then MAP_FIXED_NOREPLACE over +1             1: +0x0000-0x3000 rw-p  errno EEXIST
# -> 11a rw +0, +1 free, mremap(1 -> 2 pages)         1: +0x0000-0x2000 rw-p  same address: yes
# -> 11b rw +0, r +1, mremap(1 -> 2 pages)            2: +0x0000-0x1000 rw-p +0x1000-0x2000 r--p  errno ENOMEM
# -> 11c then with MREMAP_MAYMOVE                     1: +0x1000-0x2000 r--p  moved: yes
# -> 12a rw +0; written page moved to +1              2: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p
# -> 12b rw +0; unwritten page moved to +1            1: +0x0000-0x2000 rw-p
# -> 12c rw x3 written, munmap(+1), move +2 to +1     2: +0x0000-0x1000 rw-p +0x1000-0x2000 rw-p
# -> 12d rw x3 written, move +1 away and back         1: +0x0000-0x3000 rw-p
# -> 13a rw +0, clear_refs 4, mmap r +1               2: +0x0000-0x1000 rw-p +0x1000-0x2000 r--p
# ->     +0 VmFlags: rd wr mr mw me ac
# ->     +1 VmFlags: rd mr mw me sd
# -> 13b then mprotect(+1, rw)                        1: +0x0000-0x2000 rw-p
# ->     +0 VmFlags: rd wr mr mw me ac sd
for i in 1 2 3 4 5; do /tmp/vma_merge | md5sum; done | uniq -c
# ->       5 b749554a1eeb7a54494fc6b25a5a2841  -
```

</details>

Dòng cuối là `md5sum` của năm lần chạy: cả năm cho cùng output. Từng nhóm hàng:

- **Hàng 1-4, quyền**: hai page `rw-p` tạo liên tiếp thành một VMA ngay lúc `mmap()`, ở bước 4 của mục 4.2. Khác quyền thì `vm_flags` khác nhau (dòng 733), nên thành hai VMA. `mprotect()` page giữa tách một VMA thành ba. Trả quyền cũ thì ba VMA gộp lại. `munmap()` page giữa để lại hai VMA và một lỗ.
- **Hàng 5, tên**: đặt tên cho một page tách nó khỏi page kề bên (dòng 741). Đặt cùng tên cho page còn lại thì hai page gộp thành một `[anon:a]`. Tên khác nhau thì không gộp.
- **Hàng 6, `MADV_DONTDUMP`**: lệnh này thêm cờ `VM_DONTDUMP`, nên page giữa tách ra. `MADV_DODUMP` bỏ cờ, và ba VMA gộp lại.
- **Hàng 7, `mlock()`**: `mlock()` tách page giữa ra, như mọi thay đổi cờ. Nhưng `munlock()` không gộp lại (hàng 7b). `mlock()` nạp page bằng một lần ghi, vì VMA private có quyền ghi ([gup.c dòng 1662-1663](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1662-L1663)). Lần ghi đó tạo `anon_vma` cho VMA giữa, trong khi hai VMA kề bên chưa có. Khi `munlock()`, VMA giữa là dải mới, và VMA đích nào cũng chưa có `anon_vma`, nên theo luật không đối xứng ở trên không gộp được. `mlock2(MLOCK_ONFAULT)` không nạp page, nên `munlock()` gộp được (hàng 7c, 7d).
- **Hàng 8, file**: hai page của cùng một file, map ở offset 0 và 4096, gộp thành một VMA, vì `vm_pgoff` 0 và 1 nối tiếp nhau. Offset 0 và 8192 thì không gộp. Hàng 8c dùng offset nối tiếp nhưng mở file lần thứ hai bằng `open()`: hai `struct file` khác nhau, nên không gộp, dù cùng inode.
- **Hàng 9a, ghi khi quyền còn khác**: page +0 là `rw-`, page +1 là `rwx`, cả hai đều được ghi. Lần ghi page +1 dùng lại `anon_vma` của page +0 qua `find_mergeable_anon_vma()`, vì phép so khớp bỏ qua các bit `rwx` ([mmap.c dòng 1067-1074](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1067-L1074)). Comment của hàm nói rõ mục đích: tránh để một chuỗi `mprotect()` và page fault tạo ra các `anon_vma` khác nhau, làm VMA không gộp lại được ([mmap.c dòng 1110-1115](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1110-L1115)). Sau `mprotect(+1, rw)` hai page cùng `anon_vma`, nên gộp.
- **Hàng 9b-9d, chỉ một page được ghi**: `mprotect(+1, rw)` làm page +1 thành dải mới, và VMA +0 là VMA đích. Không ghi page nào thì gộp, vì hai bên cùng chưa có `anon_vma`. Chỉ ghi page +0 thì gộp: VMA đích có `anon_vma` với một mục, còn dải mới chưa có. Chỉ ghi page +1 thì không gộp: VMA đích chưa có `anon_vma`, nên danh sách của nó rỗng.
- **Hàng 9e, hai `anon_vma` khác nhau**: page +1 mang cờ `VM_DONTDUMP` lúc cả hai page được ghi. Cờ này nằm ngoài các bit `rwx`, nên page +1 không dùng lại được `anon_vma` của page +0 và nhận `anon_vma` riêng. Sau `MADV_DODUMP` cờ đã giống nhau, nhưng hai `anon_vma` khác nhau, nên hai VMA vẫn tách riêng trong maps, dù cùng quyền `rw-p`.
- **Hàng 9f, 9g, sau `fork()`**: như 9c, nhưng process `fork()` sau khi ghi page +0. Trong process con, VMA đích +0 có hai mục trong `anon_vma_chain`, nên `mprotect(+1, rw)` không gộp, dù hai VMA cùng cờ (9f). Process cha chạy đúng lệnh đó trên bản của nó sau khi con thoát, và gộp được, vì VMA +0 của cha vẫn có một mục (9g).
- **Hàng 13, `VM_SOFTDIRTY`**: ghi `4` vào `/proc/self/clear_refs` xóa cờ soft-dirty của mọi VMA trong process ([task_mmu.c dòng 1291-1297](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L1291-L1297)), nên VMA +0 không còn `sd`. VMA +1 tạo sau đó có `sd`, vì `mmap_region()` đặt cờ này cho mọi VMA mới (mục 4.2, bước 8). `mprotect(+1, rw)` giữ `sd` của +1 trong cờ mới ([mprotect.c dòng 767-776](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L767-L776)), nên cờ mới chỉ khác cờ của +0 ở `sd`. Dòng 733 bỏ qua bit này, nên hai VMA gộp, và VMA gộp nhận `sd`. Phép gộp lúc `mmap()` ở hàng 1 cũng nhờ ngoại lệ này: cờ của mapping đang tạo chưa có `sd`, còn VMA cũ đã có.

> **Hai dòng maps kề nhau, cùng quyền, cùng anonymous, vẫn có thể là hai VMA.** Chúng khác nhau ở chỗ maps không in: `anon_vma`, số mục của `anon_vma_chain`, `vm_pgoff`, hay `struct file`. Mỗi VMA như vậy vẫn tính vào `map_count`.

### 4.4. `MAP_FIXED` và `mremap()`

Ba nhóm hàng cuối của lab trên đổi vị trí của mapping đã có:

- **Hàng 10a, `MAP_FIXED`**: ghi đè page giữa của một VMA ba page đã có dữ liệu. `mmap_region()` gỡ page cũ ở bước 2 ([mmap.c dòng 2753-2755](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2753-L2755)), nên byte đầu của page giữa thành 0: dữ liệu cũ mất mà không có lỗi nào. Mapping mới cùng cờ, nên ba phần gộp lại thành một VMA.
- **Hàng 10b, `MAP_FIXED_NOREPLACE`**: cùng lệnh nhưng nhận `EEXIST`, và không có gì bị gỡ.
- **Hàng 11, `mremap()` nới mapping**: page ngay sau còn trống thì VMA được nới tại chỗ, địa chỉ không đổi ([mremap.c dòng 954-966](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c#L954-L966)). Page ngay sau đã có mapping thì `mremap()` nhận `ENOMEM`. Thêm `MREMAP_MAYMOVE` thì kernel tìm chỗ mới đủ hai page và dời VMA sang đó ([mremap.c dòng 1087-1175](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c#L1087-L1175)).
- **Hàng 12, `vm_pgoff` của mapping anonymous**: VMA anonymous dời bằng `mremap()` giữ `vm_pgoff` cũ, tức địa chỉ cũ chia 4096. Riêng VMA chưa có `anon_vma` thì `copy_vma()` đặt lại `vm_pgoff` theo địa chỉ mới, "để tăng khả năng gộp" như comment ghi ([mmap.c dòng 3383-3390](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L3383-L3390)). Vì vậy page chưa ghi dời tới sát một VMA thì gộp (12b). Page đã ghi thì không gộp (12a), vì hai lý do cùng lúc. `vm_pgoff` của nó không nối tiếp VMA ở +0. VMA ở +0 chưa từng được ghi, nên không có `anon_vma` để nhận một dải mới đã có (mục 4.3). Hàng 12c và 12d tách riêng điều kiện `vm_pgoff`, vì mọi page đều thuộc cùng một `anon_vma`. Ở 12c, page +2 được dời về +1. Page mang `vm_pgoff` của địa chỉ +2, không nối tiếp `vm_pgoff` của page +0, nên không gộp. Ở 12d, page +1 được dời đi rồi về đúng +1. `vm_pgoff` lại nối tiếp, nên ba page gộp thành một VMA.

## 5. Cờ của VMA

`vm_flags` là một tập bit 64 bit. Nó nói VMA được phép làm gì bây giờ và được phép đổi thành gì sau này. Nó cũng quyết định kernel đối xử với VMA thế nào khi có page fault (mục 6), khi `fork()` (mục 8) hay khi tạo core dump (mục 9.2). Cột quyền của maps chỉ in 4 bit. Dòng `VmFlags` của `/proc/<pid>/smaps` in mọi bit có tên, mỗi bit một mã hai chữ, theo thứ tự bit từ thấp lên ([task_mmu.c dòng 644-718](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L644-L718)). Các nhóm cờ chính, với giá trị định nghĩa ở [mm.h dòng 264-336](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L264-L336):

<div align="center">

| Nhóm | Cờ | Giá trị | Mã | Ý nghĩa |
|:---|:---|:---|:---|:---|
| Quyền hiện tại | `VM_READ`, `VM_WRITE`, `VM_EXEC` | `0x1`, `0x2`, `0x4` | `rd` `wr` `ex` | Ba chữ `rwx` của maps |
| Quyền được phép thêm | `VM_MAYREAD`, `VM_MAYWRITE`, `VM_MAYEXEC` | `0x10`, `0x20`, `0x40` | `mr` `mw` `me` | Trần của `mprotect()` |
| Chia sẻ | `VM_SHARED`, `VM_MAYSHARE` | `0x8`, `0x80` | `sh` `ms` | Ghi tới đối tượng chung, chữ `s` của maps |
| Stack | `VM_GROWSDOWN` | `0x100` | `gd` | Tự nới xuống khi có page fault ngay dưới (mục 6) |
| Khóa trong RAM | `VM_LOCKED`, `VM_LOCKONFAULT` | `0x2000`, `0x80000` | `lo` `lf` | Page không bị đẩy ra swap |
| Khi `fork()` | `VM_DONTCOPY`, `VM_WIPEONFORK` | `0x20000`, `0x2000000` | `dc` `wf` | Process con không nhận VMA, hay nhận page toàn 0 (mục 8) |
| Core dump | `VM_DONTDUMP` | `0x4000000` | `dd` | Không ghi vào core (mục 9.2) |
| Đọc trước | `VM_SEQ_READ`, `VM_RAND_READ` | `0x8000`, `0x10000` | `sr` `rr` | Gợi ý cho readahead của file |
| Huge page | `VM_HUGEPAGE`, `VM_NOHUGEPAGE` | `0x20000000`, `0x40000000` | `hg` `nh` | Bật hay tắt transparent huge page cho VMA |
| Hạn mức commit | `VM_ACCOUNT`, `VM_NORESERVE` | `0x100000`, `0x200000` | `ac` `nr` | VMA có bị tính vào bộ nhớ đã commit không |
| Mapping đặc biệt | `VM_IO`, `VM_PFNMAP`, `VM_DONTEXPAND` | `0x4000`, `0x400`, `0x40000` | `io` `pf` `de` | Map thẳng page vật lý hay vùng I/O, không được nới bằng `mremap()` |
| Soft-dirty | `VM_SOFTDIRTY` | `0x8000000` | `sd` | Mọi page của VMA được báo là đã ghi |
| Protection key | `VM_PKEY_BIT0` tới `VM_PKEY_BIT3` | bit 32-35 | không có | Số hiệu protection key của VMA |

</div>

Bảng chỉ có các cờ note dùng tới. Mã nào không có trong bảng, như `mg`, `um`, `uw` hay `ss`, thì tra mảng `mnemonics` của `show_smap_vma_flags()`, nơi mỗi mã đứng cạnh tên cờ của nó ([task_mmu.c dòng 644-706](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L644-L706)).

Soft-dirty là bit của PTE, dùng để biết process ghi vào page nào sau một mốc. Công cụ theo dõi ghi `4` vào `/proc/<pid>/clear_refs` để xóa bit này, chờ một lúc, rồi đọc bit 55 của từng mục trong `/proc/<pid>/pagemap` ([soft-dirty.rst dòng 5-19](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/soft-dirty.rst#L5-L19)). Một vùng bị `munmap()` rồi map lại đúng chỗ cũ thì mất bit đó cùng PTE. Vì vậy kernel đặt `VM_SOFTDIRTY` cho mọi VMA mới hay vừa được nới ([soft-dirty.rst dòng 33-39](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/soft-dirty.rst#L33-L39)), và `pagemap` báo mọi page của VMA mang cờ này là đã ghi ([task_mmu.c dòng 1452-1453](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L1452-L1453)). Cờ này không ảnh hưởng tới cách page được map, nên phép gộp VMA bỏ qua nó (mục 4.3, hàng 13).

Protection key là một số 4 bit gắn cho từng VMA, nằm ở bit 32-35 của `vm_flags` ([mm.h dòng 316-336](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L316-L336)). Kernel chép số đó vào bit 59-62 của mỗi PTE trong VMA ([pgtable_types.h dòng 26-29](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pgtable_types.h#L26-L29)). Mỗi thread có một thanh ghi PKRU, giữ hai bit cho mỗi key: bit cấm mọi truy cập (access disable) và bit cấm ghi (write disable) ([pkru.h dòng 7-9](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pkru.h#L7-L9)). Khi truy cập một page, CPU so key trong PTE với PKRU của thread đang chạy. Thread đổi PKRU bằng lệnh `WRPKRU`, một lệnh user mode, không cần syscall, nên đổi quyền nhanh hơn `mprotect()` và chỉ đổi cho thread đó ([pkeys(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/pkeys.7.html), mục DESCRIPTION). Key 0 là key mặc định của mọi vùng nhớ. `pkey_alloc()` cấp key khác, và `pkey_mprotect()` gắn key cho một dải (mục 6.3).

Ba bit `VM_MAY*` là trần cho `mprotect()`. Mỗi bit `VM_MAY*` nằm cao hơn bit quyền tương ứng đúng 4 bit, và `mprotect()` dịch phải 4 bit để so: quyền mới nào không có bit `VM_MAY*` thì nhận `EACCES` ([mprotect.c dòng 777-779](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L777-L779)). [Mục 2.2 của virtual_memory.md](../virtual_memory.md#22-một-dòng-của-procpidmaps) đo đúng trường hợp này: mapping `MAP_SHARED` của file mở chỉ đọc không có `VM_MAYWRITE`, nên không thêm được quyền ghi.

Chương trình dưới đây tạo mỗi loại mapping một lần, rồi in dòng `VmFlags` của nó cùng `Rss`, dòng `ProtectionKey` và cột quyền (`perm`) của smaps. Cột quyền này giống hệt cột quyền của maps, vì cả hai file in dòng đầu của VMA bằng cùng hàm `show_map_vma()` ([task_mmu.c dòng 343-345](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L343-L345), [dòng 852-859](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L852-L859)). Các page thử nằm trong một vùng dự trữ `PROT_NONE | MAP_NORESERVE` (hàng `reserve gap`), cách nhau một page, nên không page nào gộp với page khác. Mỗi lệnh `madvise()` hay `mlock()` dùng một mapping mới, để cờ không cộng dồn. Cột `rc` là kết quả của lệnh đó:

<details>
<summary>Code</summary>

```cpp
// Print Rss, ProtectionKey, maps permissions and VmFlags of many kinds of mappings from /proc/self/smaps. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra vm_flags.cpp -o /tmp/vm_flags && /tmp/vm_flags
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static long pg;
static char* base;
static int next_slot = 1;

// Print the smaps entry that contains addr, or whose name is name.
// Its first line is the same line /proc/self/maps prints.
static void show(const char* label, const char* rc, const void* addr, const char* name = nullptr) {
  FILE* f = fopen("/proc/self/smaps", "r");
  char line[512], path[256];
  std::string rss = "-", pkey = "-", perm = "-", flags;
  bool in_reserve = addr >= base && addr < base + 64 * pg;
  bool hit = false;
  while (fgets(line, sizeof line, f)) {
    unsigned long lo, hi;
    char p[8];
    path[0] = 0;
    if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %255s", &lo, &hi, p, path) >= 3) {
      unsigned long a = (unsigned long)addr;
      hit = name ? strcmp(path, name) == 0 : (a >= lo && a < hi);
      if (hit) perm = p;
    } else if (hit && in_reserve && strncmp(line, "Rss:", 4) == 0) {
      rss = std::to_string(atoi(line + 4));
    } else if (hit && strncmp(line, "ProtectionKey:", 14) == 0) {
      pkey = std::to_string(atoi(line + 14));
    } else if (hit && strncmp(line, "VmFlags:", 8) == 0) {
      flags = line + 9;
      flags.erase(flags.find_last_not_of(" \n") + 1);
      break;
    }
  }
  fclose(f);
  printf("%-18s %-7s %-4s %-5s %-5s %s\n", label, rc, rss.c_str(), pkey.c_str(), perm.c_str(), flags.c_str());
}

static const char* rc_name(int rc) { return rc == 0 ? "0" : strerrorname_np(errno); }

// One page of the reserve, with an unused page before it so neighbors never merge.
static char* slot(int prot, int flags, int fd = -1) {
  char* p = base + next_slot * pg;
  next_slot += 2;
  return (char*)mmap(p, pg, prot, flags | MAP_FIXED, fd, 0);
}

static char* anon_rw() { return slot(PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS); }

int main() {
  pg = sysconf(_SC_PAGESIZE);
  base = (char*)mmap(nullptr, 64 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  const int anon = MAP_PRIVATE | MAP_ANONYMOUS;
  printf("%-18s %-7s %-4s %-5s %-5s %s\n", "case", "rc", "rss", "pkey", "perm", "VmFlags");

  show("anon rw", "-", anon_rw());
  show("anon r", "-", slot(PROT_READ, anon));
  show("anon none", "-", slot(PROT_NONE, anon));
  show("anon rw noreserve", "-", slot(PROT_READ | PROT_WRITE, anon | MAP_NORESERVE));
  show("shared anon rw", "-", slot(PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS));
  show("reserve gap", "-", base);

  const char* file = "/tmp/vm_flags.dat";
  int fd_rw = open(file, O_RDWR | O_CREAT | O_TRUNC, 0600);
  int fd_ro = open(file, O_RDONLY);
  unlink(file);
  if (ftruncate(fd_rw, pg) != 0) return 1;
  show("file ro private r", "-", slot(PROT_READ, MAP_PRIVATE, fd_ro));
  show("file ro shared r", "-", slot(PROT_READ, MAP_SHARED, fd_ro));
  show("file rw shared rw", "-", slot(PROT_READ | PROT_WRITE, MAP_SHARED, fd_rw));

  static void* volatile keep = malloc(64);
  (void)keep;
  show("code", "-", (const void*)&show);
  show("[heap]", "-", nullptr, "[heap]");
  show("[stack]", "-", nullptr, "[stack]");
  show("[vdso]", "-", nullptr, "[vdso]");
  show("[vvar]", "-", nullptr, "[vvar]");

  const struct { const char* label; int advice; } adv[] = {
      {"MADV_DONTDUMP", MADV_DONTDUMP},   {"MADV_DONTFORK", MADV_DONTFORK},
      {"MADV_WIPEONFORK", MADV_WIPEONFORK}, {"MADV_HUGEPAGE", MADV_HUGEPAGE},
      {"MADV_NOHUGEPAGE", MADV_NOHUGEPAGE}, {"MADV_RANDOM", MADV_RANDOM},
      {"MADV_SEQUENTIAL", MADV_SEQUENTIAL},
  };
  for (const auto& a : adv) {
    char* p = anon_rw();
    show(a.label, rc_name(madvise(p, pg, a.advice)), p);
  }
  char* p = anon_rw();
  show("mlock", rc_name(mlock(p, pg)), p);
  p = anon_rw();
  show("mlock2 ONFAULT", rc_name(mlock2(p, pg, MLOCK_ONFAULT)), p);
  p = slot(PROT_READ | PROT_WRITE, anon | MAP_LOCKED);
  show("MAP_LOCKED", p == MAP_FAILED ? strerrorname_np(errno) : "0", p);

  int key = pkey_alloc(0, 0);
  p = anon_rw();
  show("pkey_mprotect", rc_name(pkey_mprotect(p, pg, PROT_READ | PROT_WRITE, key)), p);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra vm_flags.cpp -o /tmp/vm_flags && /tmp/vm_flags
# -> case               rc      rss  pkey  perm  VmFlags
# -> anon rw            -       0    0     rw-p  rd wr mr mw me ac sd
# -> anon r             -       0    0     r--p  rd mr mw me sd
# -> anon none          -       0    0     ---p  mr mw me sd
# -> anon rw noreserve  -       0    0     rw-p  rd wr mr mw me nr sd
# -> shared anon rw     -       0    0     rw-s  rd wr sh mr mw me ms sd
# -> reserve gap        -       0    0     ---p  mr mw me nr sd
# -> file ro private r  -       0    0     r--p  rd mr mw me sd
# -> file ro shared r   -       0    0     r--s  rd mr me ms sd
# -> file rw shared rw  -       0    0     rw-s  rd wr sh mr mw me ms sd
# -> code               -       -    0     r-xp  rd ex mr mw me sd
# -> [heap]             -       -    0     rw-p  rd wr mr mw me ac sd
# -> [stack]            -       -    0     rw-p  rd wr mr mw me gd ac
# -> [vdso]             -       -    0     r-xp  rd ex mr mw me de sd
# -> [vvar]             -       -    0     r--p  rd mr pf io de dd sd
# -> MADV_DONTDUMP      0       0    0     rw-p  rd wr mr mw me ac dd sd
# -> MADV_DONTFORK      0       0    0     rw-p  rd wr mr mw me dc ac sd
# -> MADV_WIPEONFORK    0       0    0     rw-p  rd wr mr mw me ac wf sd
# -> MADV_HUGEPAGE      0       0    0     rw-p  rd wr mr mw me ac sd hg
# -> MADV_NOHUGEPAGE    0       0    0     rw-p  rd wr mr mw me ac sd nh
# -> MADV_RANDOM        0       0    0     rw-p  rd wr mr mw me rr ac sd
# -> MADV_SEQUENTIAL    0       0    0     rw-p  rd wr mr mw me sr ac sd
# -> mlock              0       4    0     rw-p  rd wr mr mw me lo ac sd
# -> mlock2 ONFAULT     0       0    0     rw-p  rd wr mr mw me lo lf ac sd
# -> MAP_LOCKED         0       4    0     rw-p  rd wr mr mw me lo ac sd
# -> pkey_mprotect      0       0    1     rw-p  rd wr mr mw me ac sd
for i in 1 2 3 4 5; do /tmp/vm_flags | md5sum; done | uniq -c
# ->       5 10f7dace3de244595ea25ab20e16ffeb  -
```

</details>

Từng nhóm hàng:

- **`mr mw me` ở mọi mapping thường**: `do_mmap()` bắt đầu mọi mapping với cả ba bit `VM_MAY*` cộng các bit của `prot` ([mmap.c dòng 1282-1283](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1282-L1283)). Vì vậy `anon none`, mapping `PROT_NONE`, vẫn có `mr mw me`: sau này `mprotect()` được phép mở lại mọi quyền.
- **`ac` chỉ ở mapping private có quyền ghi**: `accountable_mapping()` chỉ đúng khi có `VM_WRITE` mà không có `VM_SHARED` hay `VM_NORESERVE` ([mmap.c dòng 1554-1564](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1554-L1564)). `anon r` và `anon none` không ghi được nên không tính. `MAP_NORESERVE` thay `ac` bằng `nr`. Mapping shared anonymous để shmem tự tính ([shmem.c dòng 164-168](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L164-L168)).
- **`file ro private r` có `mw`, `file ro shared r` thì không**: mapping private không bao giờ ghi tới file, nên được giữ quyền thêm `PROT_WRITE` sau này. Mapping shared của file mở chỉ đọc bị xóa cả `VM_MAYWRITE` lẫn `VM_SHARED`, chỉ còn `ms` ([mmap.c dòng 1329-1331](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1329-L1331)). Cột quyền vẫn là `r--s`, vì ba chữ đầu lấy từ `VM_READ`, `VM_WRITE`, `VM_EXEC`, còn chữ `s` lấy từ `VM_MAYSHARE` ([task_mmu.c dòng 251-254](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L251-L254)).
- **`sd` ở mọi VMA trừ `[stack]`**: `mmap_region()` luôn đặt `VM_SOFTDIRTY` cho VMA mới ([mmap.c dòng 2941-2948](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2941-L2948)). Stack được tạo trong `execve()` với cờ này ([exec.c dòng 279](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L279)), nhưng `setup_arg_pages()` tính lại cờ không kèm nó ([exec.c dòng 806-824](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L806-L824)), và `mprotect_fixup()` lưu đúng cờ được đưa vào ([mprotect.c dòng 648](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L648-L648)).
- **`[stack]` có `gd ac`**: cờ của stack là `VM_STACK_FLAGS`, gồm `VM_GROWSDOWN` và `VM_ACCOUNT` ([mm.h dòng 411-425](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L411-L425)).
- **`[vdso]` có `mw`**: kernel tạo nó với `VM_MAYWRITE`, để gdb chép page ra mà đặt breakpoint ([vdso/vma.c dòng 242-250](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c#L242-L250)).
- **`[vvar]` là `rd mr pf io de dd sd`**: page của nó được map thẳng bằng số page vật lý, không qua `struct page` ([vdso/vma.c dòng 154](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c#L154)). Vì vậy kernel tạo VMA với `VM_PFNMAP` và `VM_IO`, cùng `VM_DONTDUMP` để giữ nó ngoài core dump ([vdso/vma.c dòng 257-262](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c#L257-L262)). Không có `mw` hay `me`, nên không `mprotect()` thêm quyền được.
- **`de sd` ở cả `[vdso]` và `[vvar]`**: hai cờ này không nằm trong lời gọi của `vdso/vma.c`. `_install_special_mapping()` luôn thêm `VM_DONTEXPAND` và `VM_SOFTDIRTY` cho mọi mapping đặc biệt ([mmap.c dòng 3596-3597](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L3596-L3597)), nên `mremap()` không nới được chúng.
- **Các hàng `madvise()`**: mỗi lệnh bật đúng một cờ: `dd`, `dc`, `wf`, `hg`, `nh`, `rr`, `sr` ([madvise.c dòng 1043-1068](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1043-L1068)). `MADV_HUGEPAGE` bật `hg` cả trên VMA 4 KiB, quá nhỏ để chứa một huge page ([khugepaged.c dòng 362-364](https://github.com/torvalds/linux/blob/v6.8/mm/khugepaged.c#L362-L364)). Cờ chỉ ghi lại ý muốn.
- **`mlock` có `lo` và `Rss` 4 KiB, `mlock2 ONFAULT` có `lo lf` và `Rss` 0**: `mlock2(MLOCK_ONFAULT)` bật cả `VM_LOCKED` lẫn `VM_LOCKONFAULT`, nên `lf` không bao giờ đứng một mình ([mlock.c dòng 676-686](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L676-L686)). `mlock()` nạp page ngay ([mlock.c dòng 665](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L665)). Với `VM_LOCKONFAULT`, page chỉ bị khóa khi được chạm tới ([gup.c dòng 1653-1654](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1653-L1654)). `MAP_LOCKED` nạp page sau khi `mmap()` unlock ([mmap.c dòng 1387-1391](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1387-L1391)).
- **`pkey` 0 ở mọi hàng, 1 ở `pkey_mprotect`**: key 0 là key mặc định, còn `pkey_mprotect()` gắn key 1 cho VMA. `vma_pkey()` đọc lại key từ bit 32-35 của `vm_flags` ([pkeys.h dòng 118-124](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pkeys.h#L118-L124)). Các bit này không có mã hai chữ, nên dòng `VmFlags` không đổi. smaps in dòng `ProtectionKey` khi CPU và kernel bật tính năng này ([task_mmu.c dòng 872-873](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L872-L873)). Mục 6.3 đo lỗi do key gây ra.
- **Cột `perm`**: chữ `s` có ở ba mapping shared, kể cả `file ro shared r` không có `sh` (xem trên). `[vdso]` và `code` là `r-xp`, `[vvar]` là `r--p`.
- **`reserve gap`**: vùng dự trữ `PROT_NONE | MAP_NORESERVE` giữa các page thử. Nó có `nr` mà không có `rd`.
- **Dòng `5 10f7da...`**: năm lần chạy cho cùng output, từng byte.

## 6. Page fault và VMA

Khi CPU báo page fault cho một địa chỉ user, kernel làm ba việc theo thứ tự: tìm VMA chứa địa chỉ, so kiểu truy cập với `vm_flags` của VMA, rồi mới xử lý page ([paging.md mục 4](../../paging/paging.md#4-demand-paging)). Tín hiệu process nhận cho biết bước nào thất bại. Không có VMA là `SEGV_MAPERR`. Có VMA nhưng VMA không cho kiểu truy cập đó là `SEGV_ACCERR`, hay `SEGV_PKUERR` khi protection key chặn. VMA cho phép nhưng không lấy được page là `SIGBUS`. Toàn bộ đường đi nằm trong `do_user_addr_fault()` ([fault.c dòng 1230-1468](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1230-L1468)).

Page fault có hai đường. Đường nhanh chỉ khóa riêng VMA chứa địa chỉ, bằng per-VMA lock: mỗi VMA có một lock của nó, nên page fault không phải chờ thao tác đang sửa VMA khác (mục 7.2). Đường chậm lấy `mmap_lock`, lock chung cho cả cây VMA của process (mục 7.1).

Hình dưới vẽ đường đi đó. Kernel thử đường nhanh trước bằng `lock_vma_under_rcu()`. Không được, hoặc `handle_mm_fault()` dưới per-VMA lock trả `VM_FAULT_RETRY`, thì kernel lấy `mmap_lock` qua `lock_mm_and_find_vma()`, có thể nới một VMA `VM_GROWSDOWN` bằng `expand_stack`. Cuối cùng hoặc `handle_mm_fault()` map page để CPU chạy lại lệnh, hoặc process nhận tín hiệu:

<p align="center">
  <img src="images/fault_path.svg" alt="Lưu đồ page fault: per-VMA lock, VM_FAULT_RETRY về mmap_lock, tìm VMA, nới stack, access_error, handle_mm_fault, và các tín hiệu SEGV_MAPERR, SEGV_ACCERR, SEGV_PKUERR, BUS_ADRERR">
</p>

### 6.1. Tìm VMA chứa địa chỉ

Page fault từ user space đi đường nhanh trước ([fault.c dòng 1344-1373](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1344-L1373)). `lock_vma_under_rcu()` tìm VMA trong maple tree dưới RCU, rồi khóa riêng VMA đó ở chế độ read (mục 7.2). Nó bỏ cuộc và trả `NULL` trong ba trường hợp: không có VMA chứa địa chỉ, VMA đang bị một writer sửa, hoặc VMA anonymous chưa có `anon_vma` ([memory.c dòng 5614-5659](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5614-L5659)). Đường nhanh gặp lỗi quyền cũng không gửi tín hiệu: nó unlock VMA và chuyển sang đường chậm, nơi phép kiểm chạy lại.

Ngoài lỗi quyền, page fault rời đường nhanh theo hai cách:

- **VMA anonymous chưa có `anon_vma`.** Phép thử ở [memory.c dòng 5635-5636](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5635-L5636) không xét kiểu truy cập, nên mọi page fault vào VMA đó đi đường chậm, cả đọc lẫn ghi. Lần đọc chỉ map zero page, page toàn 0 dùng chung, và không tạo `anon_vma` ([memory.c dòng 4264-4286](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4264-L4286)). Vì vậy VMA chỉ từng được đọc thì page fault nào của nó cũng đi đường chậm. Lần ghi đầu tiên tạo `anon_vma` dưới `mmap_lock` ([memory.c dòng 4288-4290](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4288-L4290)), và từ đó page fault vào VMA đi đường nhanh. Mapping mới gộp vào một VMA đã có `anon_vma` thì đi đường nhanh ngay, vì sau khi gộp nó là một phần của VMA đó.
- **`handle_mm_fault()` trả `VM_FAULT_RETRY`.** VMA qua được `lock_vma_under_rcu()`, nhưng bước xử lý page cần `mmap_lock`. Ví dụ là lần ghi copy-on-write đầu tiên vào mapping `MAP_PRIVATE` của file. VMA của file không phải anonymous nên qua được phép thử trên. Nhưng `do_cow_fault()` cần `anon_vma` cho bản sao, và `vmf_anon_prepare()` trả `VM_FAULT_RETRY` khi đang giữ per-VMA lock ([memory.c dòng 3084-3097](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L3084-L3097)). Kernel bỏ per-VMA lock và chạy lại page fault từ nhãn `lock_mmap:` ([fault.c dòng 1355-1375](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1355-L1375)).

Lab ở mục 7.3 đo cả hai cách.

Đường chậm bắt đầu ở nhãn `lock_mmap:` với `lock_mm_and_find_vma()` ([memory.c dòng 5552-5605](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5552-L5605)). Hàm này lấy `mmap_lock` ở chế độ read và tìm VMA bằng `find_vma()`. Có VMA chứa địa chỉ thì trả về nó. Địa chỉ nằm ngay dưới một VMA có `VM_GROWSDOWN` thì đó là stack cần nới. Kernel unlock read lock, lấy write lock, rồi gọi `expand_downwards()` để hạ `vm_start` xuống ([mmap.c dòng 2070-2157](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2070-L2157)). Nới stack cần write lock từ kernel 6.5 ([commit 8d7071af8907](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=8d7071af890768438c14db6172cc8f9f4d04e184)). `expand_downwards()` từ chối khi:

- địa chỉ dưới `vm.mmap_min_addr`;
- VMA ngay dưới không phải stack, **có quyền truy cập**, và cách địa chỉ mới chưa tới `stack_guard_gap` (256 page, tức 1 MiB) ([mmap.c dòng 2084-2092](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2084-L2092));
- kích thước mới vượt `RLIMIT_STACK`, hay các giới hạn khác trong `acct_stack_growth()` ([mmap.c dòng 1931-1963](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L1931-L1963)).

Không tìm được VMA và không nới được stack thì `bad_area_nosemaphore()` gửi SIGSEGV với `SEGV_MAPERR` ([fault.c dòng 1378-1382](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1378-L1382)). [Mục 6.1 của virtual_memory.md](../virtual_memory.md#61-stack-của-main-thread) đo trường hợp stack chạm `RLIMIT_STACK`.

### 6.2. Kiểm quyền với `access_error()`

CPU báo kèm page fault một error code. Các bit được dùng ở đây ([trap_pf.h dòng 5-23](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/trap_pf.h#L5-L23)):

<div align="center">

| Bit | Tên | Bằng 1 khi |
|---:|:---|:---|
| 0 | `X86_PF_PROT` | Page có mặt, lỗi do quyền. Bằng 0 là page chưa có |
| 1 | `X86_PF_WRITE` | Truy cập ghi |
| 2 | `X86_PF_USER` | Truy cập từ user mode |
| 4 | `X86_PF_INSTR` | Lấy lệnh để chạy |
| 5 | `X86_PF_PK` | Protection key chặn truy cập |

</div>

`access_error()` so error code với `vm_flags` theo đúng thứ tự sau, gặp điều kiện nào đúng trước thì trả 1 ([fault.c dòng 1071-1136](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1071-L1136)):

1. Có bit `X86_PF_PK`: protection key đã chặn.
2. Protection key của VMA không cho đọc hay ghi theo thanh ghi PKRU của thread. Lấy lệnh thì không bị key chặn ([mmu_context.h dòng 252-254](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/mmu_context.h#L252-L254)).
3. Truy cập ghi vào VMA không có `VM_WRITE`.
4. Đọc một page có mặt: page có mặt mà vẫn lỗi thì chỉ có thể do quyền.
5. Đọc một page chưa có, trong VMA không có quyền nào trong ba quyền `rwx`.

Không nhánh nào xét `X86_PF_INSTR`: lấy lệnh được kiểm như đọc. Hai nhánh của SGX và shadow stack nằm xen giữa nhưng không áp dụng cho mapping thường. Trả 1 thì `bad_area_access_error()` chọn mã: `SEGV_PKUERR` khi key là nguyên nhân, còn lại `SEGV_ACCERR` ([fault.c dòng 892-927](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L892-L927)). Trả 0 thì `handle_mm_fault()` xử lý page. Kết quả `VM_FAULT_SIGBUS` của nó thành SIGBUS với `BUS_ADRERR` ([fault.c dòng 1435-1468](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L1435-L1468), [dòng 929-968](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c#L929-L968)).

### 6.3. Mã lỗi của tín hiệu

[Mục 2 của virtual_memory.md](../virtual_memory.md#2-các-vùng-trong-address-space) đã đo `SEGV_MAPERR` ở các địa chỉ không có VMA. [Mục 3.1](../virtual_memory.md#31-relro) đo `SEGV_ACCERR` khi ghi vào page RELRO, và [mục 6.2](../virtual_memory.md#62-stack-của-thread-khác) đo `SEGV_ACCERR` khi tràn vào guard page của thread. Chương trình dưới đây đo sáu trường hợp mà virtual_memory.md chưa đo, mỗi trường hợp trong một process con riêng. Handler của tín hiệu chạy trên stack phụ cấp bằng `sigaltstack()`. Mỗi dòng lỗi in tên tín hiệu, mã lỗi, và các số sau:

- `addr`: `si_addr` trừ một mốc `base`, nêu theo từng trường hợp.
- `err`: error code của CPU, đọc từ `uc_mcontext`.
- `minflt`: số minor fault tăng thêm từ ngay trước lệnh gây lỗi, đọc bằng `getrusage()`.

Sáu trường hợp:

1. Gọi hàm tại một page anonymous `rw-` chưa chạm tới.
2. Như 1, nhưng page đã được ghi.
3. Đọc một page gắn protection key bị cấm truy cập (`pkey_mprotect()`).
4. Đọc page thứ hai của một mapping 2 page, trong khi file chỉ dài 100 byte.
5. Đặt một page `rw-` sao cho điểm cuối của nó cách điểm đầu của `[stack]` đúng 4 MiB, rồi gọi đệ quy một hàm có frame 16 KiB cho tới khi lỗi. `base` là điểm cuối của page.
6. Như 5, nhưng page là `PROT_NONE`. `base` là điểm đầu của page.

<details>
<summary>Code</summary>

```cpp
// Which page-fault check gives which signal and si_code. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fault_codes.cpp -o /tmp/fault_codes && /tmp/fault_codes
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static const long pg = 4096;
static char* base;        // si_addr is printed relative to base
static char* below_end;   // end of the page placed below [stack]
static long flt0 = -1;    // ru_minflt right before the access
static char alt[64 * 1024];
static char buf[64 * 1024];

static long minflt() {
  rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_minflt;
}

static const char* read_file(const char* path) {
  int fd = open(path, O_RDONLY);
  long n = 0, r;
  while ((r = read(fd, buf + n, sizeof(buf) - 1 - n)) > 0) n += r;
  close(fd);
  buf[n] = 0;
  return buf;
}

static void stack_range(unsigned long* lo, unsigned long* hi) {
  const char* line = strstr(read_file("/proc/self/maps"), "[stack]");
  while (line > buf && line[-1] != '\n') line--;
  sscanf(line, "%lx-%lx", lo, hi);
}

static const char* code_name(int sig, int code) {
  if (sig == SIGBUS) return code == BUS_ADRERR ? "BUS_ADRERR" : "BUS_?";
  switch (code) {
    case SEGV_MAPERR: return "SEGV_MAPERR";
    case SEGV_ACCERR: return "SEGV_ACCERR";
    case SEGV_PKUERR: return "SEGV_PKUERR";
  }
  return "SEGV_?";
}

static void on_fault(int sig, siginfo_t* si, void* ctx) {
  long flt = minflt();
  auto uc = (ucontext_t*)ctx;
  printf("  %s %s addr=base%+ld err=0x%llx", sig == SIGSEGV ? "SIGSEGV" : "SIGBUS",
         code_name(sig, si->si_code), (long)((char*)si->si_addr - base),
         uc->uc_mcontext.gregs[REG_ERR]);
  if (flt0 >= 0) printf(" minflt=+%ld", flt - flt0);
  if (sig == SIGSEGV && si->si_code == SEGV_PKUERR) printf(" si_pkey=%u", si->si_pkey);
  if (below_end) {
    unsigned long lo, hi;
    stack_range(&lo, &hi);
    printf(" stack_start-page_end=%ld stack=%lu KiB", (long)((char*)lo - below_end),
           (hi - lo) / 1024);
  }
  printf("\n");
  fflush(stdout);
  _exit(0);
}

static char* anon(int prot) {
  return (char*)mmap(nullptr, pg, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

static void exec_page(bool written) {
  base = anon(PROT_READ | PROT_WRITE);
  if (written) base[0] = 1;
  auto fn = (void (*)())base;
  flt0 = minflt();
  fn();
}

static void pkey_page() {
  base = anon(PROT_READ | PROT_WRITE);
  int key = pkey_alloc(0, PKEY_DISABLE_ACCESS);
  pkey_mprotect(base, pg, PROT_READ | PROT_WRITE, key);
  char head[32];
  snprintf(head, sizeof head, "\n%lx-", (unsigned long)base);
  const char* line = strstr(strstr(read_file("/proc/self/smaps"), head), "ProtectionKey:");
  printf("  key=%d smaps: %.*s\n", key, (int)strcspn(line, "\n"), line);
  flt0 = minflt();
  (void)*(volatile char*)base;
}

static void file_tail() {
  const char* path = "/tmp/fault_codes.dat";
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  char data[100];
  memset(data, 'x', sizeof data);
  if (write(fd, data, sizeof data) != (long)sizeof data) return;
  base = (char*)mmap(nullptr, 2 * pg, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  unlink(path);
  printf("  size=100 byte[99]=%c byte[200]=%d\n", base[99], base[200]);
  flt0 = minflt();
  (void)*(volatile char*)(base + pg);
}

static int grow(int n) {
  volatile char frame[16384];
  frame[0] = (char)n;
  return grow(n + 1) + frame[0];
}

static void stack_below(int prot) {
  unsigned long lo, hi;
  stack_range(&lo, &hi);
  char* end = (char*)lo - 4 * 1024 * 1024;
  char* p = (char*)mmap(end - pg, pg, prot,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  printf("  stack=%lu KiB, page at stack_start-%ld\n", (hi - lo) / 1024, (long)((char*)lo - p));
  base = prot == PROT_NONE ? p : end;
  below_end = end;
  grow(0);
}

int main() {
  const char* names[] = {"exec, untouched rw- page", "exec, written rw- page",
                         "read, pkey with access disabled", "read, file page past EOF",
                         "stack grows toward rw- page", "stack grows toward --- page"};
  void (*cases[])() = {
      [] { exec_page(false); },
      [] { exec_page(true); },
      pkey_page,
      file_tail,
      [] { stack_below(PROT_READ | PROT_WRITE); },
      [] { stack_below(PROT_NONE); },
  };
  for (int i = 0; i < 6; i++) {
    printf("%d %s\n", i + 1, names[i]);
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
      flt0 = -1;  // take the copy-on-write fault of this page now
      memset(alt, 0, sizeof alt);
      stack_t ss = {};
      ss.ss_sp = alt;
      ss.ss_size = sizeof alt;
      sigaltstack(&ss, nullptr);
      struct sigaction sa = {};
      sa.sa_sigaction = on_fault;
      sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
      sigaction(SIGSEGV, &sa, nullptr);
      sigaction(SIGBUS, &sa, nullptr);
      cases[i]();
      printf("  no fault\n");
      _exit(1);
    }
    int st;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st)) printf("  killed by signal %d\n", WTERMSIG(st));
  }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fault_codes.cpp -o /tmp/fault_codes && /tmp/fault_codes
# -> 1 exec, untouched rw- page
# ->   SIGSEGV SEGV_ACCERR addr=base+0 err=0x15 minflt=+1
# -> 2 exec, written rw- page
# ->   SIGSEGV SEGV_ACCERR addr=base+0 err=0x15 minflt=+0
# -> 3 read, pkey with access disabled
# ->   key=1 smaps: ProtectionKey:         1
# ->   SIGSEGV SEGV_PKUERR addr=base+0 err=0x4 minflt=+0 si_pkey=1
# -> 4 read, file page past EOF
# ->   size=100 byte[99]=x byte[200]=0
# ->   SIGBUS BUS_ADRERR addr=base+4096 err=0x4 minflt=+0
# -> 5 stack grows toward rw- page
# ->   stack=136 KiB, page at stack_start-4198400
# ->   SIGSEGV SEGV_MAPERR addr=base+1046664 err=0x6 stack_start-page_end=1048576 stack=3208 KiB
# -> 6 stack grows toward --- page
# ->   stack=136 KiB, page at stack_start-4198400
# ->   SIGSEGV SEGV_ACCERR addr=base+1960 err=0x6 stack_start-page_end=0 stack=4232 KiB
out=$(for i in 1 2 3 4 5; do /tmp/fault_codes; done)
echo "$out" | sed -E 's/addr=base\+[0-9]+ (err=0x6)/addr=base+N \1/' | awk '/^[0-9]/ { c = $1 } { k = c "|" $0; if (!n[k]++) o[++m] = k } END { for (i = 1; i <= m; i++) { split(o[i], p, "|"); print n[o[i]] "/5 " p[2] } }'
# -> 5/5 1 exec, untouched rw- page
# -> 5/5   SIGSEGV SEGV_ACCERR addr=base+0 err=0x15 minflt=+1
# -> 5/5 2 exec, written rw- page
# -> 5/5   SIGSEGV SEGV_ACCERR addr=base+0 err=0x15 minflt=+0
# -> 5/5 3 read, pkey with access disabled
# -> 5/5   key=1 smaps: ProtectionKey:         1
# -> 5/5   SIGSEGV SEGV_PKUERR addr=base+0 err=0x4 minflt=+0 si_pkey=1
# -> 5/5 4 read, file page past EOF
# -> 5/5   size=100 byte[99]=x byte[200]=0
# -> 5/5   SIGBUS BUS_ADRERR addr=base+4096 err=0x4 minflt=+0
# -> 5/5 5 stack grows toward rw- page
# -> 5/5   stack=136 KiB, page at stack_start-4198400
# -> 5/5   SIGSEGV SEGV_MAPERR addr=base+N err=0x6 stack_start-page_end=1048576 stack=3208 KiB
# -> 5/5 6 stack grows toward --- page
# -> 5/5   stack=136 KiB, page at stack_start-4198400
# -> 5/5   SIGSEGV SEGV_ACCERR addr=base+N err=0x6 stack_start-page_end=0 stack=4232 KiB
echo "$out" | grep page_end= | awk '{ split($3, a, "+"); v = a[2] + 0; if (!($2 in lo) || v < lo[$2]) lo[$2] = v; if (v > hi[$2]) hi[$2] = v } END { for (c in lo) print c, "addr-base min", lo[c], "max", hi[c] }' | sort
# -> SEGV_ACCERR addr-base min 536 max 3880
# -> SEGV_MAPERR addr-base min 1044488 max 1047080
g++ -Q --help=common | grep stack-clash | tr -s ' \t' ' '
# ->  -fstack-clash-protection [enabled]
objdump -d --no-show-raw-insn -C /tmp/fault_codes | grep -A5 '^[0-9a-f]* <grow' | tr -s '\t' ' '
# -> 0000000000001c00 <grow(int) [clone .isra.0]>:
# ->  1c00: lea -0x24000(%rsp),%r11
# ->  1c08: sub $0x1000,%rsp
# ->  1c0f: orq $0x0,(%rsp)
# ->  1c14: cmp %r11,%rsp
# ->  1c17: jne 1c08 <grow(int) [clone .isra.0]+0x8>
```

</details>

Từng trường hợp:

- **1, `SEGV_ACCERR`, `err=0x15`, `minflt=+1`**: hai page fault liên tiếp trên cùng một lệnh. Lần đầu page chưa có, error code là `USER | INSTR`, không in ra vì lần fault này thành công. Nhánh 5 chỉ hỏi VMA có quyền nào không, mà VMA có `rw`, nên `handle_mm_fault()` map page, không có quyền chạy (`minflt` tăng 1). CPU lấy lệnh lại và gặp page có mặt nhưng cấm chạy: error code `0x15` là `PROT | USER | INSTR`. Nhánh 4 trả 1, nên `SEGV_ACCERR`. Lần lỗi này không tính vào `minflt`, vì kernel chỉ đếm page fault không có lỗi ([memory.c dòng 5323-5374](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5323-L5374)).
- **2, `minflt=+0`**: page đã có từ lần ghi, nên chỉ còn lần fault thứ hai.
- **3, `SEGV_PKUERR`, `si_pkey=1`**: key 0 dành sẵn cho mọi process ([mmu_context.h dòng 150-151](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/mmu_context.h#L150-L151)), nên `pkey_alloc()` trả key 1, và smaps in `ProtectionKey: 1` (mục 5). Page chưa có, nên CPU không bật `X86_PF_PK`: `err` là `0x4`, chỉ có `USER`. Chính kernel chặn ở nhánh 2, vì PKRU cấm đọc key 1. `bad_area_access_error()` thấy key là nguyên nhân và chọn `SEGV_PKUERR`.
- **4, đọc `byte[200]` ra 0, rồi `SIGBUS` tại `base+4096`**: byte 99 là byte cuối của file. Phần còn lại của page cuối được điền 0 khi map ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html), mục NOTES, đoạn "A file is mapped in multiples of the page size"). Page thứ hai nằm hẳn sau cuối file. VMA dài 2 page cho phép đọc, nên `access_error()` trả 0. Hàm fault của file từ chối page nằm sau cuối file ([filemap.c dòng 3221-3223](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L3221-L3223)), và `handle_mm_fault()` trả `VM_FAULT_SIGBUS`. Đây là trường hợp duy nhất trong lab mà tín hiệu sinh ra trên đường nhanh. Trường hợp 1-3 và 6 là lỗi quyền, mà lỗi quyền trên đường nhanh luôn chuyển sang đường chậm (mục 6.1). Trường hợp 5 không có VMA. Ở đây VMA cho đọc, và VMA của file không cần `anon_vma`, nên `handle_mm_fault()` chạy ngay dưới per-VMA lock. Các trường hợp SIGBUS khác của mapping file, như file bị cắt hay lỗi I/O, nằm ở [mmap.md mục 6](../../mmap/mmap.md#6-kích-thước-file-và-sigbus).
- **5, `SEGV_MAPERR`, `stack_start-page_end=1048576`**: `stack=136 KiB` lúc đầu là 128 KiB stack ban đầu cộng hai page chứa tham số và biến môi trường ([mục 6.1 của virtual_memory.md](../virtual_memory.md#61-stack-của-main-thread)). `4198400` là 4 MiB cộng 4096, nên page kết thúc đúng 4 MiB dưới stack. Stack nới xuống từng page cho tới khi điểm đầu của nó cách page `rw-` đúng 1 MiB. Page kế tiếp làm khoảng cách còn dưới 1 MiB, `expand_downwards()` từ chối, và kernel gửi `SEGV_MAPERR`. Stack khi đó dài 136 + 3072 = 3208 KiB, chưa tới `RLIMIT_STACK` 8 MiB.
- **`addr` của trường hợp 5**: qua 5 lần chạy, `addr` từ 1044488 tới 1047080, luôn nằm trong page ngay dưới điểm đầu của stack, tức `[1048576 - 4096, 1048576)` = `[1044480, 1048576)`. Lệnh lỗi là lệnh dò stack `orq $0x0,(%rsp)`. Dòng `g++ -Q` cho thấy GCC của Ubuntu bật `-fstack-clash-protection` mặc định, và dòng `objdump` cho thấy vòng dò ở đầu `grow()`. Một lần gọi `grow()` chiếm 0x24000 byte, tức 9 mảng 16 KiB, vì với `-O2` GCC gộp nhiều tầng đệ quy vào một lần gọi. Vòng lặp hạ `%rsp` 0x1000 byte mỗi bước rồi `orq` vào page mới, nên `si_addr` bằng `%rsp`. Offset của `%rsp` trong page đổi theo lần chạy ([mục 4.1 của virtual_memory.md](../virtual_memory.md#41-phạm-vi-và-entropy)), nên `addr` đổi theo. `orq` vừa đọc vừa ghi ô nhớ, nên `err` là `0x6`, `USER | WRITE`.
- **6, `SEGV_ACCERR`, `stack_start-page_end=0`**: page `PROT_NONE` không có quyền nào, nên không tính guard gap. Stack nới tới sát page đó, dài 136 + 4096 = 4232 KiB. Lần dò kế tiếp rơi vào chính page `PROT_NONE`: có VMA nhưng cấm ghi, nên nhánh 3 trả 1 và process nhận `SEGV_ACCERR`. `addr` nằm trong page, từ 536 tới 3880 byte tính từ đầu page.
- **Các dòng `5/5`**: năm lần chạy cho cùng `si_code`, `err`, `minflt`, `si_pkey`, khoảng cách và kích thước stack. Chỉ `si_addr` của trường hợp 5 và 6 đổi, và hai dòng `addr-base` in khoảng min-max của nó.

> **Guard gap của stack chỉ tính với mapping có quyền truy cập.** Một mapping `PROT_NONE` ngay dưới stack tự đóng vai guard: stack nới sát tới nó, và tràn stack thành `SEGV_ACCERR` thay vì `SEGV_MAPERR`.

## 7. `mmap_lock` và per-VMA lock

Mọi thao tác đọc hay sửa cây VMA của một process đều đi qua `mm->mmap_lock`, một read-write semaphore ([mm_types.h dòng 824](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L824-L824)). Thao tác sửa VMA giữ nó ở chế độ write, một mình. Thao tác chỉ đọc giữ nó ở chế độ read, nhiều thread cùng lúc. Từ kernel 6.4, page fault có thêm một lock riêng cho từng VMA, để không phải chờ `mmap_lock` (mục 7.2).

### 7.1. `mmap_lock`

Ai lấy `mmap_lock`, và ở chế độ nào:

<div align="center">

| Thao tác | Chế độ | Chỗ lấy lock |
|:---|:---|:---|
| `mmap()` | write | [util.c dòng 554](https://github.com/torvalds/linux/blob/v6.8/mm/util.c#L554-L554) |
| `munmap()` | write | [mmap.c dòng 2987](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2987-L2987) |
| `mprotect()` | write | [mprotect.c dòng 711](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L711-L711) |
| `mremap()` | write | [mremap.c dòng 1029](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c#L1029-L1029) |
| `brk()` | write | [mmap.c dòng 188](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L188-L188) |
| `mlock()`, `munlock()` | write khi đổi cờ, rồi read khi nạp page | [mlock.c dòng 642](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L642-L642) |
| `madvise()` đổi cờ VMA, như `MADV_DONTDUMP` | write | [madvise.c dòng 50-68](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L50-L68), [dòng 1429-1435](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1429-L1435) |
| `madvise()` chỉ đụng page: `MADV_DONTNEED`, `MADV_FREE`, `MADV_POPULATE_READ`, `MADV_POPULATE_WRITE` | read | như trên |
| `fork()`, trên `mm_struct` của process cha | write | [fork.c dòng 636](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L636-L636) |
| Page fault, đường chậm | read, write khi nới stack | [memory.c dòng 5552-5605](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5552-L5605) |
| Nạp page sau `MAP_POPULATE`, `MAP_LOCKED` | read | [gup.c dòng 1750-1767](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c#L1750-L1767) |
| Đọc `/proc/<pid>/maps`, `smaps` | read | [task_mmu.c dòng 165](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L165-L165) |
| Đọc `/proc/<pid>/cmdline`, `environ` | read, qua `access_remote_vm()` | [memory.c dòng 5928](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5928-L5928) |
| Đọc `/proc/<pid>/comm`, `stat`, `status` | không lấy | [base.c dòng 1689-1702](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L1689-L1702), [array.c dòng 99-118](https://github.com/torvalds/linux/blob/v6.8/fs/proc/array.c#L99-L118), [task_mmu.c dòng 33-82](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L33-L82) |

</div>

Hai dòng cuối khác nhau vì nguồn dữ liệu. Tham số dòng lệnh và biến môi trường nằm trong bộ nhớ của chính process, trên stack của nó. Đọc `cmdline` là đọc bộ nhớ của process khác, nên kernel phải giữ cây VMA của process đó ổn định trong lúc chép ([base.c dòng 257-342](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c#L257-L342)). Tên lệnh trong `comm` là một trường của `task_struct`, chỉ cần `task_lock()` ([exec.c dòng 1230-1237](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L1230-L1237)). `stat` và `status` đọc thẳng các bộ đếm của `mm_struct` mà không lấy `mmap_lock`.

`mmap_lock` là một `rw_semaphore`, và quy tắc của nó nằm trong `kernel/locking/rwsem.c`. Với VMA, ba quy tắc sau quyết định ai phải chờ:

1. **Writer chờ mọi reader đang giữ lock.** Writer đến khi lock đang có reader thì vào hàng đợi, và bật cờ `RWSEM_FLAG_WAITERS` trong biến đếm của lock ([rwsem.c dòng 1107-1144](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L1107-L1144), ý nghĩa các bit ở [dòng 81-128](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L81-L128)).
2. **Reader mới không vượt writer đang chờ.** Đường nhanh của reader thất bại khi cờ `RWSEM_FLAG_WAITERS` bật ([rwsem.c dòng 241-254](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L241-L254)). Ở đường chậm, khi lock đang do reader giữ, reader mới không "cướp" lock mà vào hàng đợi ([rwsem.c dòng 1003-1010](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L1003-L1010)). Comment trong hàm đánh thức nói đúng điều này: reader sẽ bị chặn khi thấy có writer trong hàng ([rwsem.c dòng 429-435](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L429-L435)).
3. **Hàng đợi phục vụ theo thứ tự, trừ reader được gom lại.** Khi lock trống, kernel xét người đứng đầu hàng. Đầu hàng là writer thì chỉ writer đó được đánh thức để lấy lock ([rwsem.c dòng 425-440](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L425-L440)). Trước khi writer đó chạy, writer khác vẫn có thể cướp lock, còn reader thì không. Đầu hàng là reader thì mọi reader trong hàng cùng nhận lock, kể cả reader đứng sau một writer. Writer thì luôn nhận lock theo thứ tự trong hàng ([rwsem.c dòng 490-496](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L490-L496)).

Hệ quả: một thread giữ read lock lâu, cộng một thread khác đang chờ write lock, đủ làm mọi reader đến sau phải chờ cả hai. Reader đến sau có thể là page fault đường chậm của thread khác trong process (mục 6.1), hay một tool như `ps` đọc `cmdline` từ process khác. `malloc()` khối lớn và `pthread_create()` cũng gọi `mmap()` ([mục 5.2](../virtual_memory.md#52-khối-lớn-và-ngưỡng-mmap) và [mục 6.2 của virtual_memory.md](../virtual_memory.md#62-stack-của-thread-khác)), nên writer có thể xuất hiện mà code không gọi `mmap()` trực tiếp.

### 7.2. Per-VMA lock

Từ kernel 6.4, page fault từ user space khóa riêng VMA chứa địa chỉ, thay vì lấy `mmap_lock` ([commit 5e31275cc997](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=5e31275cc997f8ec5d9e8d65fe9840ebed89db19), [commit 0bff0aaea03e](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=0bff0aaea03e2a3ed6bfa302155cca8a432a1829)). Mỗi VMA có một `rw_semaphore` riêng là `vm_lock` và một số thứ tự `vm_lock_seq`. `mm_struct` có số thứ tự `mm_lock_seq` ([mm_types.h dòng 645-661](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L645-L661), [dòng 831-846](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h#L831-L846)). Hai số này mã hóa trạng thái khóa:

- **Writer khóa VMA.** Code đang giữ `mmap_lock` ở chế độ write gọi `vma_start_write()` trước khi sửa một VMA. Hàm này chờ các reader của VMA đó ra hết, rồi gán `vm_lock_seq` bằng `mm_lock_seq` ([mm.h dòng 709-725](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L709-L725)). VMA có hai số bằng nhau là VMA đang bị khóa write.
- **Writer mở mọi VMA cùng lúc.** Không có hàm mở khóa riêng cho từng VMA. `mmap_write_unlock()` gọi `vma_end_write_all()`, hàm này tăng `mm_lock_seq` lên 1, nên mọi VMA đã khóa trong lần giữ lock đó cùng được mở ([mmap_lock.h dòng 76-95](https://github.com/torvalds/linux/blob/v6.8/include/linux/mmap_lock.h#L76-L95)).
- **Page fault khóa VMA để đọc.** `vma_start_read()` thất bại nếu hai số bằng nhau, hay nếu `down_read_trylock()` không lấy được `vm_lock`. Nó không bao giờ ngủ ([mm.h dòng 651-682](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L651-L682)). Thất bại thì page fault đi đường chậm với `mmap_lock` (mục 6.1).

Nhờ vậy, page fault trên một VMA mà writer không đụng tới không phải chờ `mmap_lock`, kể cả khi đang có writer giữ hay chờ `mmap_lock`. Điều kiện là page fault không rời đường nhanh theo một trong hai cách ở mục 6.1: VMA anonymous chưa có `anon_vma`, hay `handle_mm_fault()` trả `VM_FAULT_RETRY`. Trong kernel 6.8, `lock_vma_under_rcu()` được gọi từ các hàm xử lý page fault của từng kiến trúc, và từ TCP zerocopy receive, khi `find_tcp_vma()` tìm VMA để map page nhận được ([tcp.c dòng 2051-2064](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c#L2051-L2064)). Đọc `/proc`, `mmap()` hay `madvise()` vẫn dùng `mmap_lock`.

### 7.3. Đo thời gian chờ `mmap_lock`

Chương trình dưới đây kiểm các quy tắc trên. Process P tạo vùng R 1 GiB anonymous, chưa chạm tới. Nó cũng tạo bốn VMA nhỏ, mỗi VMA cách VMA khác một page `PROT_NONE` để không gộp nhau:

- V1: 16 page anonymous, đã ghi một page, nên đã có `anon_vma`.
- V2: 16 page anonymous, chưa chạm bao giờ.
- V3: 16 page anonymous, page 0 đã được đọc. VMA đã map zero page nhưng vẫn chưa có `anon_vma`.
- V4: mapping `MAP_PRIVATE`, đọc và ghi, của một file 1 page tạo bằng `memfd_create()`, chưa ghi bao giờ.

Lúc khởi động, trước khi có vùng lớn nào, P `fork()` một process con làm reader. Thời gian đo bằng `CLOCK_MONOTONIC`, tính bằng ms từ lúc bắt đầu nạp R:

- Thread T1 gọi `madvise(R, MADV_POPULATE_WRITE)`: nạp đủ 262144 page của R (1 GiB chia 4 KiB), toàn bộ dưới read lock.
- Biến thể N không có writer. Ở biến thể W, thread T2 gọi `mmap()` một page lúc 50 ms.
- Lúc 100 ms, bốn thread của P chạm bốn VMA: ghi một page mới của V1, ghi page đầu của V2, đọc page 1 của V3, ghi page đầu của V4.
- Cũng lúc 100 ms, process con dùng sáu thread đọc cùng lúc `/proc/<P>/comm`, `stat`, `status`, `cmdline`, `environ` và `maps`, và một thread thứ bảy chạy `pidof lock_wait`.

Chương trình chạy với `taskset -c 0-11`, nên mọi thread nằm trên P-core. Nó không bị ghim vào một CPU, vì các thread phải chạy song song. Output in `/proc/loadavg` trước và sau lần chạy, chỉ ba số tải trung bình. Mỗi biến thể chạy 5 lần, mỗi lần với một vùng R mới. Bảng in trung vị và khoảng min-max:

<details>
<summary>Code</summary>

```cpp
// Who waits on mmap_lock: MADV_POPULATE_WRITE holds it for read, an mmap() may queue for
// write, then four page faults, six /proc reads and pidof start at 100 ms. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_wait.cpp -o /tmp/lock_wait &&
//   taskset -c 0-11 /tmp/lock_wait
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

const size_t pg = 4096, r_size = 1UL << 30;
const int runs = 5, n_ev = 14;
const char *names[n_ev] = {"populate start", "populate end", "T2 mmap end", "V1 write",
                           "V2 write", "V3 read", "V4 write", "comm", "stat", "status",
                           "cmdline", "environ", "maps", "pidof"};
const char *files[6] = {"comm", "stat", "status", "cmdline", "environ", "maps"};
const int rw = PROT_READ | PROT_WRITE, fl = MAP_PRIVATE | MAP_ANONYMOUS;
double *ev;  // shared with the reader child: rows 0-2 are "at" times, the rest durations
char *r;
void *p2;
double t0;

struct probe {
  int e;
  char *a;
  bool w;
};

double now_ms() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

void sleep_until(double ms) {
  timespec ts;
  ts.tv_sec = (time_t)(ms / 1e3);
  ts.tv_nsec = (long)((ms - ts.tv_sec * 1e3) * 1e6);
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
}

void reader(int go[2], int done[2], pid_t p) {
  close(go[1]);
  close(done[0]);
  while (read(go[0], &t0, sizeof t0) == sizeof t0) {
    std::vector<std::thread> th;
    for (int i = 0; i < 6; i++)
      th.emplace_back([=] {
        char path[64], buf[4096];
        snprintf(path, sizeof path, "/proc/%d/%s", p, files[i]);
        sleep_until(t0 + 100);
        double s = now_ms();
        int fd = open(path, O_RDONLY);
        while (read(fd, buf, sizeof buf) > 0) {}
        close(fd);
        ev[7 + i] = now_ms() - s;
      });
    th.emplace_back([=] {
      sleep_until(t0 + 100);
      double s = now_ms();
      pid_t c = fork();
      if (c == 0) {
        dup2(open("/dev/null", O_WRONLY), 1);
        execlp("pidof", "pidof", "lock_wait", (char *)nullptr);
        _exit(127);
      }
      waitpid(c, nullptr, 0);
      ev[13] = now_ms() - s;
    });
    for (auto &t : th) t.join();
    if (write(done[1], "d", 1) != 1) break;
  }
  _exit(0);
}

// P's threads are raw pthreads: no malloc in them, so glibc maps no new arena there
void *populate(void *) {
  sleep_until(t0);
  ev[0] = now_ms() - t0;
  madvise(r, r_size, MADV_POPULATE_WRITE);
  ev[1] = now_ms() - t0;
  return nullptr;
}

void *map_page(void *) {
  sleep_until(t0 + 50);
  p2 = mmap(nullptr, pg, rw, fl, -1, 0);
  ev[2] = now_ms() - t0;
  return nullptr;
}

void *touch(void *arg) {
  probe *p = (probe *)arg;
  sleep_until(t0 + 100);
  double s = now_ms();
  if (p->w)
    *(volatile char *)p->a = 1;
  else
    (void)*(volatile char *)p->a;
  ev[p->e] = now_ms() - s;
  return nullptr;
}

std::string num(double x) {
  char b[16];
  snprintf(b, sizeof b, x < 1 ? "%.2f" : x < 10 ? "%.1f" : "%.0f", x);
  return b;
}

std::string cell(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return num(v[2]) + " [" + num(v[0]) + "-" + num(v[4]) + "]";
}

int main() {
  int go[2], done[2];
  if (pipe(go) || pipe(done)) return 1;
  ev = (double *)mmap(nullptr, pg, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  pid_t p = getpid(), kid = fork();
  if (kid == 0) reader(go, done, p);
  printf("R = %zu MiB, %d runs per variant\n", r_size >> 20, runs);
  // a one-page shmem file with data in it, mapped MAP_PRIVATE as V4
  int fd = memfd_create("v4", 0);
  char data[pg] = {1};
  if (write(fd, data, pg) != (ssize_t)pg) return 1;
  // [none][V1: 16][none][V2: 16][none][V3: 16][none][V4: 1][none], so no two of them merge
  char *slot = (char *)mmap(nullptr, 54 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  std::vector<double> res[2][n_ev];
  for (int run = 0; run < 2 * runs; run++) {
    bool w = run % 2;
    r = (char *)mmap(nullptr, r_size, rw, fl, -1, 0);
    char *v1 = (char *)mmap(slot + pg, 16 * pg, rw, fl | MAP_FIXED, -1, 0);
    char *v2 = (char *)mmap(slot + 18 * pg, 16 * pg, rw, fl | MAP_FIXED, -1, 0);
    char *v3 = (char *)mmap(slot + 35 * pg, 16 * pg, rw, fl | MAP_FIXED, -1, 0);
    char *v4 = (char *)mmap(slot + 52 * pg, pg, rw, MAP_PRIVATE | MAP_FIXED, fd, 0);
    v1[0] = 1;                   // V1 gets its anon_vma now; V2 stays without one
    (void)*(volatile char *)v3;  // V3 maps the zero page and still has no anon_vma
    probe pr[4] = {{3, v1 + pg, true}, {4, v2, true}, {5, v3 + pg, false}, {6, v4, true}};
    p2 = MAP_FAILED;
    std::fill(ev, ev + n_ev, -1.0);
    t0 = now_ms() + 20;
    if (write(go[1], &t0, sizeof t0) != sizeof t0) return 1;
    pthread_t th[6];
    int n = 0;
    pthread_create(&th[n++], nullptr, populate, nullptr);
    if (w) pthread_create(&th[n++], nullptr, map_page, nullptr);
    for (auto &q : pr) pthread_create(&th[n++], nullptr, touch, &q);
    for (int i = 0; i < n; i++) pthread_join(th[i], nullptr);
    char c;
    if (read(done[0], &c, 1) != 1) return 1;
    for (int e = 0; e < n_ev; e++) res[w][e].push_back(ev[e]);
    munmap(r, r_size);
    if (p2 != MAP_FAILED) munmap(p2, pg);
  }
  printf("%-14s | %-4s | %-22s | %s\n", "event", "kind", "N median [min-max] ms",
         "W median [min-max] ms");
  for (int e = 0; e < n_ev; e++)
    printf("%-14s | %-4s | %-22s | %s\n", names[e], e < 3 ? "at" : "took",
           e == 2 ? "-" : cell(res[0][e]).c_str(), cell(res[1][e]).c_str());
  close(go[1]);
  waitpid(kid, nullptr, 0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.38 2.66 3.32
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_wait.cpp -o /tmp/lock_wait && taskset -c 0-11 /tmp/lock_wait
# -> R = 1024 MiB, 5 runs per variant
# -> event          | kind | N median [min-max] ms  | W median [min-max] ms
# -> populate start | at   | 0.06 [0.06-0.07]       | 0.06 [0.06-0.09]
# -> populate end   | at   | 176 [170-189]          | 181 [166-192]
# -> T2 mmap end    | at   | -                      | 181 [166-192]
# -> V1 write       | took | 0.01 [0.01-0.02]       | 0.01 [0.01-0.02]
# -> V2 write       | took | 0.01 [0.01-0.01]       | 81 [66-92]
# -> V3 read        | took | 0.01 [0.00-0.01]       | 81 [66-92]
# -> V4 write       | took | 0.01 [0.01-0.02]       | 81 [66-92]
# -> comm           | took | 0.03 [0.03-0.04]       | 0.02 [0.01-0.03]
# -> stat           | took | 0.03 [0.03-0.05]       | 0.04 [0.03-0.04]
# -> status         | took | 0.05 [0.04-0.06]       | 0.05 [0.04-0.05]
# -> cmdline        | took | 0.02 [0.01-0.03]       | 81 [66-92]
# -> environ        | took | 0.03 [0.02-0.03]       | 81 [66-92]
# -> maps           | took | 0.08 [0.07-0.09]       | 81 [66-92]
# -> pidof          | took | 20 [19-20]             | 81 [66-93]
cut -d' ' -f1-3 /proc/loadavg
# -> 2.38 2.66 3.32
```

</details>

Hình dưới vẽ dòng thời gian của biến thể W từ các trung vị đo được. T1 giữ `mmap_lock` ở chế độ read 181 ms để nạp 1 GiB. T2 gọi `mmap()` lúc 50 ms nên phải chờ write lock. Các reader đến lúc 100 ms, như lệnh đọc `cmdline` hay page fault vào V2, V3, V4, xếp hàng sau T2 khoảng 81 ms. Lệnh đọc `comm` và lần ghi vào V1 xong ngay, vì không cần `mmap_lock`:

<p align="center">
  <img src="images/lock_queue.svg" alt="Dòng thời gian: T1 giữ mmap_lock read 181 ms, T2 chờ write lock từ 50 ms, các reader đến lúc 100 ms chờ khoảng 81 ms, đọc comm và ghi vào V1 xong ngay">
</p>

Từng dòng của bảng:

- **Hai dòng loadavg**: tải trung bình một phút của máy là 2.38 trên 22 CPU, trước và sau lần chạy.
- **`populate end` 176 và 181 ms**: nạp 1 GiB là 262144 page fault, mỗi lần cấp và xóa một page, hết khoảng 170-190 ms trên P-core của máy đo. Con số này đổi theo lần chạy và theo trạng thái máy, nên chỉ nên dùng như bậc độ lớn. `MADV_POPULATE_WRITE` chỉ cần read lock ([madvise.c dòng 50-68](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L50-L68)) và giữ nó suốt quá trình nạp, vì page fault của page anonymous mới không unlock giữa chừng.
- **`T2 mmap end` 181 ms**: `mmap()` bắt đầu lúc 50 ms nhưng chỉ xong sau khi T1 nạp xong. Writer chờ reader đang giữ lock (quy tắc 1).
- **Biến thể N, mọi dòng khác dưới 1 ms, trừ `pidof`**: không có ai chờ, nên reader mới đi đường nhanh và giữ lock chung với T1. Page fault vào V2, V3, V4 cũng cần `mmap_lock`, nhưng ở chế độ read, nên không phải chờ. `pidof` mất 20 ms vì nó tự đọc thông tin của mọi process trên máy, không phải vì chờ lock.
- **Biến thể W, `cmdline`, `environ`, `maps`, `pidof` 81 ms**: bốn thao tác này cần read lock của P. Có T2 đang chờ, nên chúng xếp hàng sau T2 (quy tắc 2) và chỉ xong khi T1 xong và T2 unlock. 100 ms cộng 81 ms khớp với mốc 181 ms của `populate end`. Khoảng min-max 66-92 ms cũng bằng `populate end` trừ 100 ms của từng lần chạy.
- **Biến thể W, `comm`, `stat`, `status` 0.02-0.05 ms**: ba file này không lấy `mmap_lock`.
- **Biến thể W, `V1 write` 0.01 ms**: V1 đã có `anon_vma`, và T2 không sửa V1, nên page fault đi đường nhanh với per-VMA lock.
- **Biến thể W, `V2 write` 81 ms**: V2 là VMA anonymous chưa có `anon_vma`, nên `lock_vma_under_rcu()` bỏ cuộc ([memory.c dòng 5635-5636](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5635-L5636)). Page fault đi đường chậm và xếp hàng sau T2 như mọi reader khác. Hai page fault vào hai VMA cùng loại, chỉ khác nhau ở `anon_vma`, mà thời gian chờ chênh nhau hơn ba bậc độ lớn: 81 ms so với 0.01 ms.
- **Biến thể W, `V3 read` 81 ms**: lần đọc page 0 trước đó chỉ map zero page, nên V3 vẫn là VMA anonymous chưa có `anon_vma`. Lần đọc page 1 bị `lock_vma_under_rcu()` từ chối như lần ghi vào V2, dù chỉ là đọc (mục 6.1).
- **Biến thể W, `V4 write` 81 ms**: V4 là mapping của file, nên qua được `lock_vma_under_rcu()`. Lần ghi đầu là copy-on-write. `do_cow_fault()` cần `anon_vma`, nên `vmf_anon_prepare()` trả `VM_FAULT_RETRY`, và page fault chạy lại dưới `mmap_lock`, sau T2 (mục 6.1).

> **Một thread giữ `mmap_lock` lâu, cộng một writer đang chờ, chặn mọi thao tác cần `mmap_lock` của process.** Writer đó có thể là bất kỳ `mmap()`, `munmap()` hay `mprotect()` nào. Page fault vào VMA đã có `anon_vma` vẫn chạy, nhờ per-VMA lock. Page fault vào VMA anonymous chưa có `anon_vma`, lần ghi copy-on-write đầu tiên vào mapping private của file, và mọi tool đọc `cmdline` hay `maps` của process, đều phải chờ.

## 8. VMA khi `fork()` và `execve()`

`fork()` chép từng VMA của process cha sang process con. `execve()` thì bỏ hết VMA cũ và dựng một `mm_struct` mới từ đầu. Cách hai process chia nhau page sau `fork()` bằng copy-on-write nằm ở [process.md mục 3.1](../../../multithread/process/process.md#31-copy-on-write-khi-fork) và [paging.md mục 5](../../paging/paging.md#5-copy-on-write-khi-fork). Mục này nói phần của VMA.

### 8.1. `fork()`

`dup_mmap()` dựng danh sách VMA của process con theo các bước sau ([fork.c dòng 626-789](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L626-L789)):

1. Lấy `mmap_lock` của cha ở chế độ write (dòng 636), rồi `mmap_lock` của con.
2. Chép nguyên maple tree của cha sang con bằng `__mt_dup()` (dòng 660-663).
3. Với từng VMA của cha: khóa write VMA đó (dòng 669). VMA có `VM_DONTCOPY` thì xóa khỏi cây của con và bỏ qua (dòng 670-678).
4. Chép VMA bằng `vm_area_dup()`: chép nguyên struct, cấp per-VMA lock mới, danh sách `anon_vma_chain` rỗng ([fork.c dòng 478-501](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L478-L501)).
5. VMA có `VM_WIPEONFORK` thì bản chép không có `anon_vma`. Còn lại, `anon_vma_fork()` nối VMA của con vào `anon_vma` của cha (dòng 705-713).
6. Bỏ cờ `VM_LOCKED` của bản chép: process con không thừa hưởng `mlock()` (dòng 714).
7. Tăng `map_count`, rồi gọi `copy_page_range()`, trừ VMA có `VM_WIPEONFORK` (dòng 741-745).

`copy_page_range()` chỉ chép page table khi cần ([memory.c dòng 1261-1301](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L1261-L1301)). VMA anonymous chưa có `anon_vma` thì không có page nào để chép. Với page anonymous private, kernel chép PTE và bỏ quyền ghi ở cả hai bên, để lần ghi sau tạo bản sao riêng ([memory.c dòng 972-979](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L972-L979)).

Bước 1 và bước 3 có hệ quả cho các thread khác của process cha. Suốt thời gian `fork()`, cha giữ `mmap_lock` ở chế độ write, và các VMA đã chép giữ khóa write tới khi `fork()` unlock `mmap_lock`. VMA đang khóa write làm `vma_start_read()` thất bại (mục 7.2), nên page fault của thread khác vào các VMA đó chuyển sang đường chậm. Đường chậm cần `mmap_lock` ở chế độ read, mà `fork()` đang giữ nó ở chế độ write, một mình (mục 7), nên page fault phải chờ `fork()` xong.

Chương trình dưới đây tạo bốn page, mỗi page một kiểu: private anonymous ghi `'P'`, shared anonymous ghi `'S'`, private anonymous có `MADV_DONTFORK` ghi `'D'`, private anonymous có `MADV_WIPEONFORK` ghi `'W'`. Sau `fork()`, process con in dòng maps của từng page và byte đầu của nó, ghi `'p'` vào page private và `'s'` vào page shared, rồi thoát. Process cha đọc lại các page của mình:

<details>
<summary>Code</summary>

```cpp
// What the child of fork() sees in four kinds of anonymous page. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fork_flags.cpp -o /tmp/fork_flags && /tmp/fork_flags
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static char buf[1 << 16];
static char perms[8];
static sigjmp_buf env;
static volatile int seg_code;

static void read_maps() {
  int fd = open("/proc/self/maps", O_RDONLY);
  int n = 0, r;
  while ((r = read(fd, buf + n, sizeof(buf) - 1 - n)) > 0) n += r;
  close(fd);
  buf[n] = 0;
}

static int maps_lines() {
  read_maps();
  int lines = 0;
  for (char* p = buf; *p; p++) lines += *p == '\n';
  return lines;
}

// Permissions of the maps line covering addr, or "none".
static const char* maps_perms(void* addr) {
  read_maps();
  unsigned long a = (unsigned long)addr, lo, hi;
  int used;
  for (char* p = buf; sscanf(p, "%lx-%lx %7s%n", &lo, &hi, perms, &used) == 3;) {
    if (lo <= a && a < hi) return perms;
    while (*p && *p != '\n') p++;
    if (*p) p++;
  }
  return "none";
}

static void on_segv(int, siginfo_t* si, void*) {
  seg_code = si->si_code;
  siglongjmp(env, 1);
}

int main() {
  long ps = sysconf(_SC_PAGESIZE);
  const char* name[4] = {"private", "shared", "dontfork", "wipeonfork"};
  int flags[4] = {MAP_PRIVATE, MAP_SHARED, MAP_PRIVATE, MAP_PRIVATE};
  int advice[4] = {-1, -1, MADV_DONTFORK, MADV_WIPEONFORK};
  char val[4] = {'P', 'S', 'D', 'W'};
  char* pg[4];

  // Reserve 8 pages, free them, then place one page every other page.
  char* base = (char*)mmap(nullptr, 8 * ps, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  munmap(base, 8 * ps);
  for (int i = 0; i < 4; i++) {
    pg[i] = (char*)mmap(base + 2 * i * ps, ps, PROT_READ | PROT_WRITE,
                        flags[i] | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (pg[i] == MAP_FAILED || (advice[i] >= 0 && madvise(pg[i], ps, advice[i]) != 0)) {
      perror(name[i]);
      return 1;
    }
    pg[i][0] = val[i];
  }
  printf("pages at page offsets 0, 2, 4, 6 of the reserved range\n");
  printf("parent maps lines before fork: %d\n", maps_lines());
  fflush(stdout);

  pid_t pid = fork();
  if (pid == 0) {
    struct sigaction sa = {};
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    for (int i = 0; i < 4; i++) {
      printf("child  %-10s maps line: %-4s  first byte: ", name[i], maps_perms(pg[i]));
      if (sigsetjmp(env, 1) == 0) {
        char c = *(volatile char*)pg[i];
        if (c) printf("'%c'\n", c);
        else printf("0x00\n");
      } else {
        printf("SIGSEGV %s\n", seg_code == SEGV_MAPERR ? "SEGV_MAPERR" : "other");
      }
    }
    pg[0][0] = 'p';
    pg[1][0] = 's';
    printf("child  wrote 'p' to private, 's' to shared\n");
    printf("child  maps lines: %d\n", maps_lines());
    fflush(stdout);
    _exit(0);
  }
  waitpid(pid, nullptr, 0);
  for (int i = 0; i < 4; i++)
    printf("parent %-10s first byte: '%c'\n", name[i], pg[i][0]);
  printf("parent maps lines: %d\n", maps_lines());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fork_flags.cpp -o /tmp/fork_flags && /tmp/fork_flags
# -> pages at page offsets 0, 2, 4, 6 of the reserved range
# -> parent maps lines before fork: 29
# -> child  private    maps line: rw-p  first byte: 'P'
# -> child  shared     maps line: rw-s  first byte: 'S'
# -> child  dontfork   maps line: none  first byte: SIGSEGV SEGV_MAPERR
# -> child  wipeonfork maps line: rw-p  first byte: 0x00
# -> child  wrote 'p' to private, 's' to shared
# -> child  maps lines: 28
# -> parent private    first byte: 'P'
# -> parent shared     first byte: 's'
# -> parent dontfork   first byte: 'D'
# -> parent wipeonfork first byte: 'W'
# -> parent maps lines: 29
```

</details>

Từng dòng:

- **`private`: con đọc `'P'`, ghi `'p'`, cha vẫn đọc `'P'`**: copy-on-write. Lần ghi của con tạo page riêng cho con.
- **`shared`: dòng maps `rw-s`, con ghi `'s'` và cha đọc thấy `'s'`**: mapping shared anonymous là một file shmem ([mmap.c dòng 2876-2879](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2876-L2879)). Hai process map cùng các page của file đó.
- **`dontfork`: con không có dòng maps, đọc thì nhận `SEGV_MAPERR`**: VMA có `VM_DONTCOPY` bị xóa khỏi cây của con ở bước 3. Địa chỉ đó không thuộc VMA nào của con (mục 6.1).
- **`wipeonfork`: con vẫn có dòng `rw-p` nhưng đọc ra `0x00`**: VMA được chép nhưng không có `anon_vma` và không có page table. Lần đọc đầu là page fault mới, và kernel map page toàn số 0 ([memory.c dòng 4264-4268](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L4264-L4268)). Cha vẫn đọc `'W'`.
- **Maps của con có 28 dòng, của cha 29 dòng**: con thiếu đúng VMA `dontfork`.

`MADV_WIPEONFORK` chỉ nhận mapping private anonymous ([madvise.c dòng 1049-1062](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1049-L1062)). Nó hợp cho dữ liệu không được phép có hai bản sau `fork()`, như trạng thái của một bộ sinh số ngẫu nhiên: process con nhận vùng trống và phải tự khởi tạo lại.

### 8.2. Chi phí theo số VMA

`dup_mmap()` làm việc với từng VMA, nên thời gian `fork()` tăng theo `map_count`. Chương trình dưới đây tạo thêm 0 tới 60000 VMA một page, chưa chạm tới, xen kẽ `PROT_READ` và `PROT_NONE` để không gộp được. Với mỗi cấu hình, nó gọi `fork()` 11 lần và đo thời gian từ lúc gọi tới lúc `fork()` trả về trong process cha, làm tròn tới µs. Process con gọi `_exit(0)` ngay.

Các hàng sau hàng 60025 VMA đều có 60000 VMA thêm vào, và đánh dấu `MADV_DONTFORK` cho một phần số đó. `all` đánh dấu mọi VMA, còn `block` đánh dấu 30000 VMA liền nhau ở đầu vùng. `1inK+j` đánh dấu một VMA trong mỗi K VMA, bắt đầu từ VMA thứ j của vùng (đếm từ 0), nên không có hai VMA bị bỏ nào nằm cạnh nhau. Cột `ns_per_skip` là trung vị của hàng trừ trung vị của hàng 60025 VMA không bỏ VMA nào, chia cho số VMA bị bỏ. Số dương nghĩa là bỏ một VMA đắt hơn chép nó.

Chương trình được ghim vào CPU 2, một P-core, bằng `taskset`. Output in tải trung bình trước và sau lần chạy. Cột `vmas` là `map_count`, cột `child_first` đếm số lần process con bắt đầu chạy trước khi `fork()` trả về ở cha:

<details>
<summary>Code</summary>

```cpp
// fork() latency in the parent versus the number of VMAs and which are MADV_DONTFORK. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fork_cost.cpp -o /tmp/fork_cost && taskset -c 2 /tmp/fork_cost
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static long* child_t;  // shared page: when the child started running
static long copy_us;   // median with 60000 extra VMAs, none skipped

static long now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

// map_count = maps lines minus the [vsyscall] line.
static int map_count() {
  static char buf[1 << 16];
  int fd = open("/proc/self/maps", O_RDONLY), lines = 0, r;
  while ((r = read(fd, buf, sizeof(buf))) > 0)
    for (int i = 0; i < r; i++) lines += buf[i] == '\n';
  close(fd);
  return lines - 1;
}

// n one-page VMAs: one PROT_NONE mapping, every other page made PROT_READ.
// MADV_DONTFORK on pages first, first + step, ... below end (step 0: none).
static long measure(const char* label, int n, int first, int step, int end) {
  long ps = sysconf(_SC_PAGESIZE);
  char* p = nullptr;
  int skipped = 0;
  if (n > 0) {
    p = (char*)mmap(nullptr, n * ps, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < n; i += 2) mprotect(p + i * ps, ps, PROT_READ);
    for (int i = first; step > 0 && i < end; i += step, skipped++)
      madvise(p + i * ps, ps, MADV_DONTFORK);
  }
  int vmas = map_count();
  const int runs = 11;
  long t[runs];
  int child_first = 0;
  for (int k = 0; k < runs; k++) {
    long t0 = now_ns();
    pid_t pid = fork();
    if (pid == 0) {
      *child_t = now_ns();
      _exit(0);
    }
    long t1 = now_ns();
    waitpid(pid, nullptr, 0);
    t[k] = (t1 - t0 + 500) / 1000;
    child_first += *child_t < t1;
  }
  if (n > 0) munmap(p, n * ps);
  std::sort(t, t + runs);
  long med = t[runs / 2];
  printf("%6d %-7s %7d %9ld %6ld %6ld %8d/%d", vmas, label, skipped, med, t[0],
         t[runs - 1], child_first, runs);
  if (skipped) printf(" %+11ld", (med - copy_us) * 1000 / skipped);
  printf("\n");
  return med;
}

int main() {
  child_t = (long*)mmap(nullptr, sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  printf("%6s %-7s %7s %9s %6s %6s %s %s\n", "vmas", "skip", "skipped", "median_us",
         "min_us", "max_us", "child_first", "ns_per_skip");
  long base_us = measure("-", 0, 0, 0, 0);
  for (int n : {1000, 10000, 30000}) measure("-", n, 0, 0, 0);
  copy_us = measure("-", 60000, 0, 0, 0);
  measure("all", 60000, 0, 1, 60000);
  measure("block", 60000, 0, 1, 30000);
  measure("1in2+0", 60000, 0, 2, 60000);
  measure("1in3+0", 60000, 0, 3, 60000);
  measure("1in3+1", 60000, 1, 3, 60000);
  measure("1in3+2", 60000, 2, 3, 60000);
  measure("1in15+1", 60000, 1, 15, 60000);
  measure("1in15+4", 60000, 4, 15, 60000);
  printf("slope copied: %ld ns per VMA\n", (copy_us - base_us) * 1000 / 60000);
}
```

</details>

<details>
<summary>Output</summary>

```bash
cat /proc/loadavg | cut -d' ' -f1-3
# -> 2.66 3.10 3.16
g++ -std=c++17 -O2 -Wall -Wextra fork_cost.cpp -o /tmp/fork_cost && taskset -c 2 /tmp/fork_cost
# ->   vmas skip    skipped median_us min_us max_us child_first ns_per_skip
# ->     25 -             0        51     39     73        0/11
# ->   1025 -             0       405    347    439        0/11
# ->  10025 -             0      1719   1596   2137        0/11
# ->  30025 -             0      6510   5879  10900        1/11
# ->  60025 -             0     13309  13005  13892        0/11
# ->  60025 all       60000     15171  14425  15902        0/11         +31
# ->  60025 block     30000     15345  13552  15846        0/11         +67
# ->  60025 1in2+0    30000     13573  13417  13986        0/11          +8
# ->  60025 1in3+0    20000     11097  10834  11327        0/11        -110
# ->  60025 1in3+1    20000     18307  17855  18877        0/11        +249
# ->  60025 1in3+2    20000     11312  10977  15652        1/11         -99
# ->  60025 1in15+1    4000     12908  12713  13258        0/11        -100
# ->  60025 1in15+4    4000     19640  19291  20140        0/11       +1582
# -> slope copied: 220 ns per VMA
cat /proc/loadavg | cut -d' ' -f1-3
# -> 2.69 3.10 3.16
```

</details>

Từng dòng:

- **Hai dòng loadavg**: tải trung bình một phút là 2.66 trước và 2.69 sau lần chạy, trên 22 CPU. CPU 2 không được dành riêng, nên process khác vẫn có thể chạy trên nó.
- **`slope copied: 220 ns per VMA`**: từ 25 lên 60025 VMA, trung vị tăng từ 51 µs lên 13309 µs. (13309 - 51) µs chia 60000 VMA là 220.97 ns, và chương trình in phần nguyên. Trên CPU đo, mỗi VMA một page chưa chạm tới tốn khoảng 220 ns: khóa write VMA của cha, cấp và điền VMA của con bằng `vm_area_dup()`, rồi ghi nó vào cây của con. VMA chưa có `anon_vma` nên `copy_page_range()` trả về ngay. Vì vậy 220 ns này không gồm việc chép page table, và VMA đã có page sẽ đắt hơn.
- **Bỏ một VMA không có giá cố định**: kernel 6.8 chép nguyên cây của cha bằng `__mt_dup()` trước ([fork.c dòng 660-663](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L660-L663)). VMA có `VM_DONTCOPY` vì vậy phải bị xóa khỏi cây của con bằng một lần ghi `NULL` vào dải của nó ([fork.c dòng 669-678](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L669-L678), [mm.h dòng 997-1006](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h#L997-L1006)). Giá của lần ghi đó tùy vị trí của VMA trong cây, như các hàng dưới đây cho thấy.
- **`1in3+0`, `1in3+2`, `1in15+1`, `ns_per_skip` từ -110 tới -99**: mỗi VMA bị bỏ nằm riêng lẻ, giữa hai VMA được chép. Bỏ một VMA như vậy rẻ hơn chép nó khoảng 100 ns: lần ghi `NULL` chỉ thay một slot, và vòng lặp bỏ qua `vm_area_dup()`.
- **`1in3+1` và `1in15+4`, chậm hơn khoảng 7 ms**: hai hàng này bỏ cùng số VMA với `1in3+0` và `1in15+1`, nhưng chậm hơn 18307 - 11097 = 7210 µs và 19640 - 12908 = 6732 µs. Cả hai cùng bỏ mọi VMA có số thứ tự chia 15 dư 4, tức 60000 / 15 = 4000 VMA. Chia ra, mỗi VMA như vậy tốn thêm khoảng 6732 / 4000 ≈ 1.7 µs. Source cho một lời giải thích. Ghi `NULL` vào slot cuối của một node lá không làm tại chỗ được, mà thành một spanning store: kernel gộp node đó với node kế tiếp rồi cân bằng lại ([maple_tree.c dòng 3558-3565](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c#L3558-L3565), [dòng 3798-3820](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c#L3798-L3820)). Nếu mỗi node lá của cây chứa 15 VMA và kết thúc ở VMA có số thứ tự chia 15 dư 4, mọi số đo ở đây đều khớp. Đây là suy luận từ số đo và source, không phải quan sát: lab không đọc được cây, vì máy đo không cho dùng perf hay tracepoint của maple tree.
- **`1in2+0` 13573 µs, `ns_per_skip` +8**: đây là cấu hình bỏ một nửa số VMA, xen kẽ. 30000 VMA bị bỏ đều nằm riêng lẻ, nên rẻ hơn chép khoảng 30000 × 100 ns = 3 ms. 2000 trong số đó có số thứ tự chia 15 dư 4, nên đắt thêm khoảng 2000 × 1.7 µs = 3.4 ms. Hai phần gần như triệt tiêu nhau, nên trung vị gần bằng hàng chép tất cả, 13309 µs.
- **`all` 15171 µs và `block` 15345 µs, `ns_per_skip` +31 và +67**: các VMA bị bỏ nằm liền nhau. Khi ghi `NULL` cạnh một khoảng `NULL` có sẵn, kernel nới lần ghi để nối hai khoảng ([maple_tree.c dòng 4044-4053](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c#L4044-L4053)), nên node lá mất một mục và phải viết lại. Cả hai hàng đều đắt hơn chép, nhưng lab không giải thích được con số cụ thể: `block` bỏ một nửa số VMA của `all` mà tốn ngang `all`.
- **`max` của hàng 30025 VMA và hàng `1in3+2`, cùng `child_first` 1/11**: lần chậm nhất của hai hàng này, 10900 và 15652 µs, là lần process con được chạy trước khi `fork()` trả về ở cha. Thời gian chạy của con, trên cùng CPU 2, bị tính vào lần đo đó. Trung vị không bị ảnh hưởng. Ở các hàng từ 10025 VMA trở xuống, max cao hơn trung vị tới 43% (73 so với 51 µs) mà không có lần `child_first` nào. Lab không tìm ra nguyên nhân, nên chỉ dùng trung vị.

> **`MADV_DONTFORK` không có giá cố định trên kernel 6.8.** Bỏ một VMA nằm riêng lẻ rẻ hơn chép nó khoảng 100 ns. Bỏ cả một dải VMA liền nhau thì đắt hơn chép, và vị trí của VMA trong maple tree có thể làm giá tăng nhiều lần. Muốn tạo process con rẻ thì giảm số VMA, hay dùng `posix_spawn()`, cách mục 9.3 đo.

### 8.3. `execve()`

`execve()` không sửa VMA cũ nào. `bprm_mm_init()` tạo một `mm_struct` mới, rỗng, bằng `mm_alloc()` ([exec.c dòng 369-377](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L369-L377)). Khi chương trình mới đã sẵn sàng, `exec_mmap()` gắn mm mới cho task và trả mm cũ bằng `mmput()` ([exec.c dòng 995-1056](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L995-L1056)). Khi không còn ai dùng mm cũ, `mmput()` gọi `exit_mmap()`, hàm gỡ mọi VMA cũ. VMA của chương trình mới do trình nạp ELF dựng: stack, các segment của file, `[vdso]`, rồi heap ([mục 3 của virtual_memory.md](../virtual_memory.md#3-mapping-của-file-thực-thi) và [mục 6.1](../virtual_memory.md#61-stack-của-main-thread)). Vì vậy `VM_DONTCOPY`, `VM_WIPEONFORK`, `mlock()` hay tên `[anon:]` của chương trình cũ không đi qua `execve()`.

## 9. Ứng dụng trên Linux (MDD)

### 9.1. Tìm pid của `mdd`

**Bài toán.** Script tạo support package của MetaDefender Drive chụp process `mdd` bằng `gcore`, nên trước hết phải biết pid của `mdd` ([gen-support-package.sh dòng 22-33](code/mdd/gen-support-package.sh#L22-L33)). Support package thường được tạo đúng lúc máy có vấn đề. Nếu một process bất kỳ trên Drive có thread kẹt khi đang giữ `mmap_lock` của nó, ví dụ kẹt bên trong `mmap()`, thì mọi reader của `mmap_lock` đó phải chờ (mục 7.1). Lệnh tìm pid quen thuộc lại đọc `/proc/<pid>/cmdline` của mọi process, kể cả process đang kẹt.

Chương trình đo ở mục 7.3 đã cho thấy điều này: khi `mmap_lock` của P có writer chờ, `pidof lock_wait` mất 81 ms, kết thúc cùng lúc với lệnh đọc `cmdline` của P. Lệnh đọc `comm` vẫn xong trong 0.02 ms.

Output chạy script hai lần. Lần đầu trên máy đo, Ubuntu 22.04 với procps-ng 3.3.17 và sysvinit-utils 3.01. Lần sau trong một container `ubuntu:24.04` bỏ đi sau khi chạy, cài thêm `strace`. Container này có procps 2:4.0.4-4ubuntu3.3 và sysvinit-utils 3.08-6ubuntu3, đúng hai bản mà image Ubuntu 24.04 của MDD 4.4.12 cài ([os-packages.txt dòng 982](code/mdd/os-packages.txt#L982), [dòng 1075](code/mdd/os-packages.txt#L1075)). Mỗi môi trường có sẵn một process zombie, tạo bằng `(sleep 0 & exec sleep 60) &`: `sleep 0` thoát ngay, còn process cha của nó đã thành `sleep 60` và không bao giờ gọi `wait()`.

Script dưới đây dùng `strace` để xem mỗi lệnh mở những file nào trong `/proc`. Với mỗi loại file, `awk` in `all` khi lệnh mở file đó của mọi process nó liệt kê, `none` khi không mở file nào, hay `all but state X` khi chỉ bỏ qua các process ở trạng thái X:

<details>
<summary>Code</summary>

```bash
# Which /proc/<pid>/<file> kinds each command opens, for which processes.
# Usage: bash proc_open.sh "ps -e" "pidof bash" ...
for cmd in "$@"; do
  strace -f -e trace=openat -o /dev/fd/3 $cmd 3>&1 >/dev/null |
  awk -v cmd="$cmd" '
    match($0, /"(\/proc\/)?[0-9]+\/[a-z]+"/) {
      split(substr($0, RSTART + 1, RLENGTH - 2), a, "/")
      p = a[length(a) - 1]; pids[p] = 1; got[a[length(a)], p] = 1 }
    END { printf "%-17s:", cmd
      n = split("cmdline environ comm stat status", fs, " ")
      for (i = 1; i <= n; i++) { all = 1; none = 1; split("", miss)
        for (p in pids) if ((fs[i], p) in got) none = 0; else {
          all = 0; f = "/proc/" p "/stat"; s = "gone"
          if ((getline l < f) > 0) { sub(/.*\) /, "", l); s = substr(l, 1, 1) }
          close(f); miss[s] = 1 }
        r = all ? "all" : none ? "none" : "all but state"
        if (!all && !none) for (s in miss) r = r " " s
        printf " %s=%s", fs[i], r }
      print "" }'
done
```

</details>

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
(sleep 0 & exec sleep 60) &
ps --version; dpkg-query -W procps sysvinit-utils strace
bash proc_open.sh "ps -e" "ps -e -o pid,comm" "ps -e -o pid,args" "pidof bash"
# -> ps from procps-ng 3.3.17
# -> procps	2:3.3.17-6ubuntu2.1
# -> strace	5.16-0ubuntu3
# -> sysvinit-utils	3.01-1ubuntu1
# -> ps -e            : cmdline=none environ=none comm=none stat=all status=all
# -> ps -e -o pid,comm: cmdline=none environ=none comm=none stat=all status=all
# -> ps -e -o pid,args: cmdline=all environ=none comm=none stat=all status=all
# -> pidof bash       : cmdline=all but state Z environ=none comm=none stat=all status=none
docker run --rm --cap-add=SYS_PTRACE -v "$PWD":/lab:ro -w /lab ubuntu:24.04 bash -c '
  apt-get update -qq >/dev/null
  apt-get install -y -qq --no-install-recommends strace >/dev/null 2>&1
  sleep 60 & (sleep 0 & exec sleep 60) &
  ps --version; dpkg-query -W procps sysvinit-utils strace
  LC_ALL=C bash proc_open.sh "ps -e" "ps -e -o pid,comm" "ps -e -o pid,args" "pidof bash"'
# -> ps from procps-ng 4.0.4
# -> procps	2:4.0.4-4ubuntu3.3
# -> strace	6.8-0ubuntu2
# -> sysvinit-utils	3.08-6ubuntu3
# -> ps -e            : cmdline=all environ=all comm=none stat=all status=all
# -> ps -e -o pid,comm: cmdline=all environ=all comm=none stat=all status=all
# -> ps -e -o pid,args: cmdline=all environ=all comm=none stat=all status=all
# -> pidof bash       : cmdline=all but state Z environ=none comm=none stat=all status=none
```

</details>

- **Máy đo, `ps -e` và `ps -e -o pid,comm`: `cmdline=none environ=none`**: procps-ng 3.3.17 lấy tên lệnh từ `stat`, và chỉ đọc `cmdline` khi có `-f` hay một cột cần dòng lệnh đầy đủ ([display.c 3.3.17 dòng 309-320](https://gitlab.com/procps-ng/procps/-/blob/v3.3.17/ps/display.c#L309-L320)). Hai lệnh này không đụng tới `mmap_lock` của process nào.
- **Máy đo, `ps -e -o pid,args`: `cmdline=all`**: cột `args` là dòng lệnh đầy đủ ([output.c 3.3.17 dòng 1477-1479](https://gitlab.com/procps-ng/procps/-/blob/v3.3.17/ps/output.c#L1477-L1479), [dòng 1515](https://gitlab.com/procps-ng/procps/-/blob/v3.3.17/ps/output.c#L1515-L1515)). `environ` thì không, vì chỉ tùy chọn `e` kiểu BSD mới cần nó.
- **Container, cả ba lệnh `ps`: `cmdline=all environ=all`**: procps-ng 4.0.4 đọc `cmdline` và `environ` của mọi process, bất kể cột nào được chọn. Hàm in cột tên lệnh `pr_comm()` và hàm in cột `args` `pr_args()` đều đăng ký hai mục `CMDLINE` và `ENVIRON` ([output.c 4.0.4 dòng 408-411](https://gitlab.com/procps-ng/procps/-/blob/v4.0.4/src/ps/output.c#L408-L411), [dòng 436-439](https://gitlab.com/procps-ng/procps/-/blob/v4.0.4/src/ps/output.c#L436-L439)). `ps` gọi mọi hàm in cột một lần trước khi đọc process nào, để gom các mục cần đọc ([display.c 4.0.4 dòng 604-616](https://gitlab.com/procps-ng/procps/-/blob/v4.0.4/src/ps/display.c#L604-L616)). Vì vậy trên image của MDD, ngay cả `ps -e` không tham số cũng đọc `cmdline` của mọi process.
- **`pidof bash`, cả hai môi trường: `cmdline=all but state Z`**: trên Ubuntu, `pidof` là `killall5` của gói `sysvinit-utils`. `readproc()` của nó đọc `stat` rồi `cmdline` của từng process, và chỉ bỏ qua process có trạng thái `Z` ([killall5.c 3.08 dòng 592-603](https://github.com/slicer69/sysvinit/blob/3.08/src/killall5.c#L592-L603), [dòng 614-667](https://github.com/slicer69/sysvinit/blob/3.08/src/killall5.c#L614-L667)). Bản 3.01 có cùng đoạn code ở cùng số dòng. Process đang chờ trong trạng thái `D` vẫn bị đọc. Tùy chọn `-z` chỉ thêm process zombie vào danh sách, không có tùy chọn nào bỏ bước đọc `cmdline`.
- **Không lệnh nào mở `comm`**: tên ngắn của process đọc từ `stat` cũng không cần `mmap_lock`.

Một `ps` hay `pidof` đọc `cmdline` khi có process kẹt sẽ ngủ trong `mmap_read_lock_killable()` ([memory.c dòng 5922-5929](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c#L5922-L5929)), ở trạng thái `TASK_KILLABLE` ([rwsem.c dòng 1271-1273](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L1271-L1273)). Chỉ tín hiệu giết process, như `SIGKILL`, mới cắt ngang được giấc ngủ đó.

**Cách làm.** Script không dùng `pidof`. Hàm `mdd_pids` duyệt `/proc/[0-9]*` và đọc file `comm` của từng process, rồi so với chuỗi `mdd` ([gen-support-package.sh dòng 22-30](code/mdd/gen-support-package.sh#L22-L30)). `comm` lấy từ `task_struct`, không lấy `mmap_lock` (mục 7.1), nên vòng lặp không bị chặn bởi process kẹt nào. Process đã thoát giữa chừng làm `read` lỗi, và `|| continue` bỏ qua nó. Kết quả truyền thẳng cho `gcore` ở dòng 33.

Cách này có hai giới hạn. `comm` chứa tối đa 15 ký tự cộng byte 0 ([sched.h dòng 301](https://github.com/torvalds/linux/blob/v6.8/include/linux/sched.h#L301-L301)), và mỗi thread tự đổi được tên của nó bằng `prctl(PR_SET_NAME)` ([prctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/prctl.2.html)). Vì vậy cách này chỉ hợp với tên ngắn và cố định như `mdd`. Ngoài ra `gcore` đọc smaps của `mdd`, mà đọc smaps cần `mmap_lock` của `mdd` ([task_mmu.c dòng 165](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c#L165-L165)). Nếu chính `mdd` là process kẹt thì `gcore` vẫn chờ.

### 9.2. Giữ mật khẩu ngoài core dump

**Bài toán.** Support package chứa core của `mdd` do `gcore` tạo (mục 9.1). Mọi thứ `mdd` từng giữ trong bộ nhớ đều có thể nằm trong core, vì `free()` không xóa dữ liệu. Khi người vận hành gõ mật khẩu của khóa ký, mật khẩu đó không được có mặt trong core, cũng không được ghi ra swap.

**Cách làm.** Lớp `SecretText` của backend giữ mật khẩu trong page riêng ([SecretText.h dòng 29-41](code/mdd/SecretText.h#L29-L41)). Nó gọi `mmap()` lấy đủ số page, `madvise(MADV_DONTDUMP)` để bật `VM_DONTDUMP`, và `mlock()` để bật `VM_LOCKED`. Kết quả của hai lệnh được ghi lại, không làm hỏng việc cấp phát. Khi bị hủy, nó xóa page bằng `OPENSSL_cleanse()` rồi mới `munlock()` và `munmap()` ([dòng 85-95](code/mdd/SecretText.h#L85-L95)). Hàm `TakePayloadSecret()` lấy mật khẩu ra khỏi chuỗi request trước khi parse, để bản parse không bao giờ chứa nó ([dòng 305-339](code/mdd/SecretText.h#L305-L339)). Unit test đọc dòng `VmFlags` của mapping trong smaps và kiểm có `dd`, và có `lo` khi `mlock()` thành công ([test_SecretText.cpp dòng 28-47](code/mdd/test_SecretText.cpp#L28-L47), [dòng 64-73](code/mdd/test_SecretText.cpp#L64-L73)).

Với VMA, `SecretText` có ba hệ quả. Thứ nhất, cờ `dd` và `lo` ngăn VMA của nó gộp với mapping thường kề bên, nên mỗi vùng `SecretText` thêm tối đa một VMA. Hai đối tượng tạo liên tiếp thì có thể gộp với nhau. Đối tượng sau nằm ngay dưới đối tượng trước khi không có lỗ nào cao hơn đủ chứa nó (mục 4.1). `mlock()` của nó thử gộp trước khi nạp page, và lúc đó hai VMA cùng cờ `dd lo`, còn VMA mới chưa có `anon_vma`, nên chúng gộp (mục 4.3). Thứ hai, page bị khóa nằm trong RAM ngay từ `mlock()` (mục 5). Thứ ba, `MADV_DONTDUMP` có tác dụng cả khi `mlock()` thất bại.

Chương trình dưới đây làm như `SecretText` với một page chứa chuỗi `DONTDUMP-SECRET-7f3a91`. Nó còn đặt ba chuỗi khác: một bản chép trên heap (`HEAP-COPY`), một bản chép trên heap đã `free()` (`FREED-COPY`), và một page anonymous thường (`PLAIN-PAGE`) làm đối chứng. Phần chung `7f3a91` của các chuỗi được ghép lúc chạy, nên không nằm sẵn trong file thực thi. Lệnh đi kèm chụp process bằng `gcore`, đếm từng chuỗi trong core, rồi xem bảng `PT_LOAD` của core quanh page bí mật. Hai lần chạy sau đó đặt `ulimit -l` thấp để `mlock()` thất bại. Chế độ `objects N [K]` tạo N đối tượng một page liên tiếp, mỗi đối tượng theo đúng thứ tự gọi của constructor, in các VMA quanh chúng, rồi hủy đối tượng K theo thứ tự của destructor. Lần chạy `objects 3` đi qua `strace -k`, để in stack của lời gọi `mmap()` đầu tiên của process. Build với `-O0` để GCC không bỏ các `malloc()` chỉ được ghi mà không được đọc:

<details>
<summary>Code</summary>

```cpp
// Which copies of a secret reach a gcore core file, and which VMAs secret
// pages share. A secret is made like SecretText: mmap, then MADV_DONTDUMP,
// then mlock. "dontdump N" makes one N-page secret, reports and exits.
// "dontdump objects N [K]" makes N one-page secrets one after another,
// prints the VMAs around them, then releases secret K like the destructor
// and prints them again. "dontdump" makes one secret, also keeps a heap copy,
// frees a second heap copy, fills a plain page, lets any process ptrace it,
// prints "ready" and blocks until it is killed. Markers are built at run
// time, so the binary never holds a whole marker. Build and run:
//   g++ -std=c++17 -O0 -Wall -Wextra dontdump.cpp -o /tmp/dontdump
//   /tmp/dontdump [pages | objects N [K]]
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

const char* result(int rc) { return rc == 0 ? "0" : strerrorname_np(errno); }

struct vma {
    unsigned long start, end;
    std::string text, flags;
};

// Range, perms, offset and file basename of every VMA, with its VmFlags.
std::vector<vma> read_smaps() {
    std::ifstream in("/proc/self/smaps");
    std::vector<vma> v;
    for (std::string line; std::getline(in, line);) {
        unsigned long s, e;
        char perms[8], off[16];
        int n = 0;
        if (sscanf(line.c_str(), "%lx-%lx %7s %15s %*s %*s %n", &s, &e, perms,
                   off, &n) == 4) {
            std::string name = line.substr(n);
            name = name.substr(name.rfind('/') + 1);
            std::string text = line.substr(0, line.find(' ')) + " " + perms +
                               " " + off + (name.empty() ? "" : " " + name);
            v.push_back({s, e, text, ""});
        } else if (line.rfind("VmFlags:", 0) == 0 && !v.empty()) {
            v.back().flags = line.substr(0, line.find_last_not_of(' ') + 1);
        }
    }
    return v;
}

void print_vmflags(const char* name, void* p) {
    auto a = reinterpret_cast<unsigned long>(p);
    for (auto& m : read_smaps())
        if (m.start <= a && a < m.end) printf("%s %s\n", name, m.flags.c_str());
}

char* map_pages(size_t len) {
    return static_cast<char*>(mmap(nullptr, len, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
}

struct secret {
    char* p;
    size_t len;
    const char* dontdump;
    const char* lock;
};

// Same call order as the SecretText constructor.
secret make_secret(size_t len) {
    secret s{map_pages(len), len, nullptr, nullptr};
    s.dontdump = result(madvise(s.p, len, MADV_DONTDUMP));
    s.lock = result(mlock(s.p, len));
    return s;
}

// Same call order as SecretText::Release().
void release(secret& s) {
    explicit_bzero(s.p, s.len);
    if (strcmp(s.lock, "0") == 0) munlock(s.p, s.len);
    munmap(s.p, s.len);
    s.p = nullptr;
}

// Prints the VMAs overlapping [lo, hi) plus one neighbour on each side,
// with the objects each one holds.
void print_vmas(unsigned long lo, unsigned long hi,
                const std::vector<secret>& objs) {
    auto v = read_smaps();
    int holding = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        bool near = false;
        for (size_t j = (i > 0 ? i - 1 : 0); j <= i + 1 && j < v.size(); ++j)
            near |= v[j].start < hi && v[j].end > lo;
        if (!near) continue;
        std::string held;
        for (size_t k = 0; k < objs.size(); ++k) {
            auto a = reinterpret_cast<unsigned long>(objs[k].p);
            if (objs[k].p && v[i].start <= a && a < v[i].end)
                held += " " + std::to_string(k);
        }
        if (!held.empty()) ++holding;
        printf("%s | %s%s%s\n", v[i].text.c_str(), v[i].flags.c_str() + 9,
               held.empty() ? "" : " | objects", held.c_str());
    }
    if (!objs.empty()) printf("vmas holding objects: %d\n", holding);
}

void print_objects(const std::vector<secret>& objs) {
    unsigned long lo = -1UL, hi = 0;
    for (auto& s : objs) {
        if (!s.p) continue;
        auto a = reinterpret_cast<unsigned long>(s.p);
        lo = std::min(lo, a);
        hi = std::max(hi, a + s.len);
    }
    print_vmas(lo, hi, objs);
}

int objects(size_t page, int n, int k) {
    size_t before = read_smaps().size();
    std::vector<secret> objs;
    for (int i = 0; i < n; ++i) objs.push_back(make_secret(page));
    size_t after = read_smaps().size();
    for (int i = 0; i < n; ++i)
        printf("object %d %lx-%lx madvise %s mlock %s\n", i,
               reinterpret_cast<unsigned long>(objs[i].p),
               reinterpret_cast<unsigned long>(objs[i].p + page),
               objs[i].dontdump, objs[i].lock);
    printf("vma count %zu -> %zu\n", before, after);
    print_objects(objs);
    if (k < 0 || k >= n) return 0;
    release(objs[k]);
    printf("released object %d, vma count %zu\n", k, read_smaps().size());
    print_objects(objs);
    return 0;
}

int main(int argc, char** argv) {
    size_t page = sysconf(_SC_PAGESIZE);
    if (argc > 2 && strcmp(argv[1], "objects") == 0)
        return objects(page, atoi(argv[2]), argc > 3 ? atoi(argv[3]) : -1);
    size_t len = (argc > 1 ? strtoul(argv[1], nullptr, 10) : 1) * page;
    secret s = make_secret(len);
    printf("madvise %s\nmlock %s\n", s.dontdump, s.lock);
    snprintf(s.p, len, "%s-%x", "DONTDUMP-SECRET", 0x7f3a91);
    print_vmflags("secret", s.p);
    if (argc > 1) return 0;

    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);
    char* heap = static_cast<char*>(malloc(100));
    snprintf(heap, 100, "%s-%x", "HEAP-COPY", 0x7f3a91);
    char* freed = static_cast<char*>(malloc(1000));
    // tcache_put() overwrites the first 16 bytes of a freed chunk.
    snprintf(freed + 16, 1000 - 16, "%s-%x", "FREED-COPY", 0x7f3a91);
    free(freed);
    char* plain = map_pages(page);
    snprintf(plain, page, "%s-%x", "PLAIN-PAGE", 0x7f3a91);
    print_vmflags("plain", plain);
    auto p = reinterpret_cast<unsigned long>(plain);
    print_vmas(p, p + page, {});
    printf("secret %lx-%lx plain %lx\nready\n",
           reinterpret_cast<unsigned long>(s.p),
           reinterpret_cast<unsigned long>(s.p + len), p);
    fflush(stdout);
    pause();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O0 -Wall -Wextra dontdump.cpp -o /tmp/dontdump
/tmp/dontdump > /tmp/dontdump.out & pid=$!
until grep -q ready /tmp/dontdump.out; do sleep 0.1; done; cat /tmp/dontdump.out
# -> madvise 0
# -> mlock 0
# -> secret VmFlags: rd wr mr mw me lo ac dd sd
# -> plain VmFlags: rd wr mr mw me ac sd
# -> 731323eab000-731323eae000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 731323ec0000-731323ec3000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 731323ec3000-731323ec5000 r--p 00000000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> secret 731323efa000-731323efb000 plain 731323ec0000
# -> ready
set -- $(sed -n 's/^secret \(.*\)-\(.*\) plain \(.*\)$/\1 \2 \3/p' /tmp/dontdump.out); s=$1 e=$2 p=$3
grep -B1 -A1 "^$s-" /proc/$pid/maps | awk '{print $1, $2, $3, $6}'
# -> 731323eef000-731323efa000 r--p 0002c000 /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2
# -> 731323efa000-731323efb000 rw-p 00000000 
# -> 731323efb000-731323efd000 r--p 00037000 /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2
gcore -o /tmp/dontdump.core $pid 2>&1 | grep -E '^(Saved|warning)'
# -> warning: Memory read failed for corefile section, 4096 bytes at 0xffffffffff600000.
# -> Saved corefile /tmp/dontdump.core.826970
kill $pid; core=/tmp/dontdump.core.$pid
for m in DONTDUMP-SECRET HEAP-COPY FREED-COPY PLAIN-PAGE; do echo "$m-7f3a91 $(LC_ALL=C grep -a -o $m-7f3a91 $core | wc -l)"; done
# -> DONTDUMP-SECRET-7f3a91 0
# -> HEAP-COPY-7f3a91 1
# -> FREED-COPY-7f3a91 1
# -> PLAIN-PAGE-7f3a91 1
readelf -lW $core | while read -r line; do set -- $line; [ "$1" = LOAD ] && (( $3 <= 0x$e && $3 + $6 >= 0x$s )) && echo "$line"; done
# -> LOAD           0x12a628 0x0000731323efb000 0x0000000000000000 0x002000 0x002000 R   0x1
off=$(LC_ALL=C grep -a -b -o FREED-COPY-7f3a91 $core | cut -d: -f1); od -A n -t x8 -j $((off - 16)) -N 16 $core
# ->  00000005e6d43e0e c6bf17613dadc0ac
readelf -lW $core | while read -r line; do set -- $line; [ "$1" = LOAD ] && (( $3 <= 0x$p && $3 + $6 > 0x$p )) && echo "$line"; done
# -> LOAD           0x125628 0x0000731323ec0000 0x0000000000000000 0x003000 0x003000 RW  0x1
(ulimit -l 0; /tmp/dontdump 1)
# -> madvise 0
# -> mlock EPERM
# -> secret VmFlags: rd wr mr mw me ac dd sd
(ulimit -l 4; /tmp/dontdump 1; /tmp/dontdump 2)
# -> madvise 0
# -> mlock 0
# -> secret VmFlags: rd wr mr mw me lo ac dd sd
# -> madvise 0
# -> mlock ENOMEM
# -> secret VmFlags: rd wr mr mw me ac dd sd
strace -k -o /tmp/dontdump.strace -e trace=mmap /tmp/dontdump objects 3
# -> object 0 7348b1153000-7348b1154000 madvise 0 mlock 0
# -> object 1 7348b1119000-7348b111a000 madvise 0 mlock 0
# -> object 2 7348b1118000-7348b1119000 madvise 0 mlock 0
# -> vma count 41 -> 43
# -> 7348b1104000-7348b1107000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7348b1118000-7348b111a000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 1 2
# -> 7348b111a000-7348b111c000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7348b111c000-7348b111e000 r--p 00000000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7348b111e000-7348b1148000 r-xp 00002000 ld-linux-x86-64.so.2 | rd ex mr mw me sd
# -> 7348b1148000-7348b1153000 r--p 0002c000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7348b1153000-7348b1154000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 0
# -> 7348b1154000-7348b1156000 r--p 00037000 ld-linux-x86-64.so.2 | rd mr mw me ac sd
# -> vmas holding objects: 2
sed -n '1,8{s/^\( > [^(]*\)([^)]*)/\1/;p}' /tmp/dontdump.strace
# -> mmap(NULL, 8192, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7348b111a000
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x26cd7]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0xd491]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x87bf]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x2312f]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x1f85c]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x215b8]
# ->  > /usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 [0x202b8]
/tmp/dontdump objects 4 2
# -> object 0 7a34d816f000-7a34d8170000 madvise 0 mlock 0
# -> object 1 7a34d8135000-7a34d8136000 madvise 0 mlock 0
# -> object 2 7a34d8134000-7a34d8135000 madvise 0 mlock 0
# -> object 3 7a34d8133000-7a34d8134000 madvise 0 mlock 0
# -> vma count 41 -> 43
# -> 7a34d8120000-7a34d8123000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7a34d8133000-7a34d8136000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 1 2 3
# -> 7a34d8136000-7a34d8138000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7a34d8138000-7a34d813a000 r--p 00000000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7a34d813a000-7a34d8164000 r-xp 00002000 ld-linux-x86-64.so.2 | rd ex mr mw me sd
# -> 7a34d8164000-7a34d816f000 r--p 0002c000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7a34d816f000-7a34d8170000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 0
# -> 7a34d8170000-7a34d8172000 r--p 00037000 ld-linux-x86-64.so.2 | rd mr mw me ac sd
# -> vmas holding objects: 2
# -> released object 2, vma count 44
# -> 7a34d8120000-7a34d8123000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7a34d8133000-7a34d8134000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 3
# -> 7a34d8135000-7a34d8136000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 1
# -> 7a34d8136000-7a34d8138000 rw-p 00000000 | rd wr mr mw me ac sd
# -> 7a34d8138000-7a34d813a000 r--p 00000000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7a34d813a000-7a34d8164000 r-xp 00002000 ld-linux-x86-64.so.2 | rd ex mr mw me sd
# -> 7a34d8164000-7a34d816f000 r--p 0002c000 ld-linux-x86-64.so.2 | rd mr mw me sd
# -> 7a34d816f000-7a34d8170000 rw-p 00000000 | rd wr mr mw me lo ac dd sd | objects 0
# -> 7a34d8170000-7a34d8172000 r--p 00037000 ld-linux-x86-64.so.2 | rd mr mw me ac sd
# -> vmas holding objects: 3
```

</details>

Từng dòng:

- **`madvise 0`, `mlock 0`, `secret VmFlags` có `lo` và `dd`**: hai cờ được bật ([madvise.c dòng 1066-1068](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c#L1066-L1068)). Page đối chứng không có cờ nào trong hai cờ đó.
- **Ba dòng có dấu `|` sau `plain VmFlags`**: các VMA quanh page đối chứng, với dòng `VmFlags` của từng VMA. Page đối chứng ở `731323ec0000` là page đầu của một VMA 3 page, kết thúc đúng ở page đầu của `ld.so`. Hai page trên nó là một mapping anonymous 8 KiB có sẵn, và page đối chứng gộp với mapping đó ngay trong `mmap()`, vì cùng cờ (mục 4.3). Dòng đầu chỉ là VMA đứng trước trong danh sách, cách page đối chứng 0x12000 byte.
- **Ba dòng maps quanh page bí mật**: page bí mật là một VMA `rw-p` anonymous riêng, nằm trong lỗ một page giữa hai mapping của `ld.so` (mục 4.1).
- **`warning: Memory read failed ... 0xffffffffff600000`**: `gcore` thử chép page `[vsyscall]`. Page này có trong maps của mọi process (mục 3.1), nhưng không đọc được ([mục 7.2 của virtual_memory.md](../virtual_memory.md#72-vsyscall)).
- **`DONTDUMP-SECRET` 0 lần**: gdb đọc `VmFlags` của từng mapping trong smaps, đánh dấu mapping có `dd` ([linux-tdep.c dòng 522-523](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release#l522)), và không ghi mapping đó vào core ([dòng 696-698](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release#l696)).
- **`HEAP-COPY` 1 lần, `FREED-COPY` 1 lần**: bản chép trên heap nằm trong core, kể cả khi đã `free()`.
- **`PLAIN-PAGE` 1 lần**: page thường được ghi vào core. Vậy số 0 ở dòng đầu là do cờ `dd`, không do cách đếm.
- **`LOAD ... 0x0000731323efb000`**: `PT_LOAD` duy nhất chạm vùng page bí mật bắt đầu đúng ở điểm cuối của page đó, tức mapping `ld.so` phía trên. Không có `PT_LOAD` nào phủ page bí mật: `gcore` bỏ hẳn mapping. Core do kernel ghi thì khác: kernel vẫn ghi một `PT_LOAD` cho VMA có `VM_DONTDUMP`, với kích thước dữ liệu trong file bằng 0 ([coredump.c dòng 1078-1079](https://github.com/torvalds/linux/blob/v6.8/fs/coredump.c#L1078-L1079), [binfmt_elf.c dòng 2040-2046](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c#L2040-L2046)).
- **`00000005e6d43e0e c6bf17613dadc0ac`**: 16 byte ngay trước `FREED-COPY`. Khi `free()` đưa khối vào tcache, glibc ghi đè 16 byte đầu của khối bằng con trỏ danh sách và một khóa kiểm tra ([malloc.c dòng 3175-3186](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L3175-L3186)). Phần còn lại của khối giữ nguyên dữ liệu cũ. Cách glibc quản lý khối đã `free()` sẽ viết ở `memory/allocator/`.
- **`LOAD ... 0x003000 0x003000 RW`**: page đối chứng nằm trong một `PT_LOAD` 3 page, có đủ dữ liệu, đúng VMA 3 page ở trên.
- **`ulimit -l 0`: `mlock EPERM`, `VmFlags` có `dd` nhưng không có `lo`**: không có `CAP_IPC_LOCK` và `RLIMIT_MEMLOCK` bằng 0 thì `mlock()` bị từ chối ([mlock.c dòng 40-47](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L40-L47), [dòng 632-633](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L632-L633)). `madvise()` vẫn trả 0, nên mật khẩu vẫn ngoài core, chỉ có thể bị ghi ra swap.
- **`ulimit -l 4`: 1 page khóa được, 2 page nhận `ENOMEM`**: `do_mlock()` so tổng số page bị khóa với `RLIMIT_MEMLOCK`, ở đây 4 KiB tức 1 page ([mlock.c dòng 638-646](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L638-L646)).
- **`objects 3`, ba dòng `object`**: đối tượng 0 rơi vào lỗ một page của `ld.so`, như page bí mật ở trên. Đối tượng 1 nằm ngay dưới mapping 8 KiB có sẵn, nhưng không gộp với nó vì khác cờ `dd lo`. Đối tượng 2 nằm ngay dưới đối tượng 1.
- **`vma count 41 -> 43` và dòng `objects 1 2`**: ba đối tượng chỉ thêm 2 VMA, vì đối tượng 1 và 2 chung một VMA 2 page. Khi đối tượng 2 gọi `mlock()`, `mlock_fixup()` đổi cờ qua `vma_modify_flags()` ([mlock.c dòng 493](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L493-L493)). `vma_modify()` thử gộp trước ([mmap.c dòng 2443-2447](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c#L2443-L2447)), và page chỉ được nạp sau đó, bằng `__mm_populate()` ([mlock.c dòng 657-665](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c#L657-L665)). Lúc thử gộp, VMA của đối tượng 2 đã cùng cờ `dd lo` với VMA của đối tượng 1, và chưa có `anon_vma`. VMA của đối tượng 1 có `anon_vma` với một mục, nên `is_mergeable_anon_vma()` chấp nhận (mục 4.3).
- **Dòng `mmap(NULL, 8192, ...)` và bảy dòng `>`**: lời gọi `mmap()` đầu tiên của process xin đúng 8 KiB anonymous, và cả bảy frame của stack đều nằm trong `ld-linux-x86-64.so.2`. Đây là mapping 8 KiB kề trên đối tượng 1, và cũng là mapping mà page đối chứng của lần chạy `gcore` gộp vào. Lần chạy `gcore` không chạy được dưới `strace` cùng lúc, vì một process chỉ có một tracer, nên quan hệ này dựa trên layout giống hệt nhau: mapping 8 KiB luôn kết thúc ở page đầu của `ld.so`.
- **`objects 4 2`**: bốn đối tượng, ba đối tượng sau chung một VMA. Hủy đối tượng 2, nằm giữa VMA đó, tách VMA làm hai, nên `vma count` tăng lên 44 và `vmas holding objects` tăng lên 3. Bỏ một page ở giữa VMA cần thêm một VMA, như hàng b ở mục 3.2. Hủy đối tượng ở rìa VMA thì chỉ làm ngắn VMA, như hàng c.

Mặc định gdb tôn trọng cờ `dd`, và có thể tắt bằng `set dump-excluded-mappings on` ([gdb.texinfo dòng 13365-13372](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/doc/gdb.texinfo;hb=gdb-12.1-release#l13365)). `gcore -a` bật đúng tùy chọn đó ([gcore.in dòng 32-36](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/gcore.in;hb=gdb-12.1-release#l32)). Script của MDD gọi `gcore -o` không có `-a`. Các mapping khác vào core theo `coredump_filter`, đã nói ở [mục 10.3 của virtual_memory.md](../virtual_memory.md#103-đọc-core-trong-support-package).

### 9.3. Chạy lệnh ngoài từ `mdd`

**Bài toán.** Backend của MetaDefender Drive chạy một số lệnh ngoài. Ví dụ, nó gọi `zip` để thêm từng file CSV vào file nén của report ([csv_scan_rpt.cpp dòng 198](code/mdd/csv_scan_rpt.cpp#L198)), và gọi `mount` để gắn database dạng squashfs của report được chọn ([ReportInstance.cpp dòng 147](code/mdd/ReportInstance.cpp#L147)). Mỗi lệnh cần một process con. Tạo process con bằng `fork()` thì kernel chép mọi VMA của `mdd` (mục 8.2), rồi `execve()` của process con lại bỏ hết các bản chép đó (mục 8.3). Trong lúc chép, page fault của các thread khác vào VMA đang bị chép phải chờ (mục 8.1).

**Cách làm.** Hàm `RunCommand()` chạy lệnh bằng `posix_spawnp()`, nối stdout của process con vào một pipe để đọc output, rồi chờ con kết thúc bằng `waitpid()` ([ReportFiles.cpp dòng 331-377](code/mdd/ReportFiles.cpp#L331-L377)). glibc 2.35 cài `posix_spawn()` và `posix_spawnp()` bằng `clone()` với hai cờ `CLONE_VM | CLONE_VFORK` ([spawni.c dòng 373-388](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/spawni.c#L373-L388)). Hai cờ này quyết định số phận của các VMA:

- **`CLONE_VM`**: `copy_mm()` chỉ tăng số người dùng của `mm_struct` của cha, không gọi `dup_mm()`, nên không VMA nào được chép ([fork.c dòng 1730-1737](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L1730-L1737)).
- **`CLONE_VFORK`**: process cha chờ trong `wait_for_vfork_done()` cho tới khi con gọi `execve()` hay thoát ([fork.c dòng 2939-2942](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L2939-L2942)). Comment của glibc nói lý do: hai process dùng chung bộ nhớ, kể cả biến thread-local như `errno`, nên cha không được chạy song song với con. Khi con gọi `execve()`, `exec_mmap()` đánh thức cha qua `exec_mm_release()`, rồi trả `mm_struct` cũ bằng `mmput()` ([exec.c dòng 995-1004](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L995-L1004), [dòng 1046-1053](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c#L1046-L1053), [fork.c dòng 1640-1658](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L1640-L1658)).
- **`mmput()` chỉ gỡ VMA khi nó là người dùng cuối cùng** ([fork.c dòng 1357-1366](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L1357-L1366), [dòng 1335-1343](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L1335-L1343)). Với `posix_spawn()`, cha vẫn dùng `mm_struct` đó, nên không VMA nào bị gỡ. Với `fork()`, process con có `mm_struct` riêng, và `execve()` của nó phải gỡ hết các VMA đã chép.

Chương trình dưới đây chạy `/bin/true` theo hai cách, ở 25 VMA và ở 60025 VMA dựng như mục 8.2: `posix_spawn()` rồi `waitpid()`, và `fork()` rồi `execve()` trong process con và `waitpid()` ở cha. Mỗi cách đo 11 lần, sau 22 lần chạy không ghi lại để làm nóng process. Cột `call_us` là thời gian tới lúc `posix_spawn()` hay `fork()` trả về ở cha, `total_us` là thời gian tới lúc `waitpid()` trả về, và `rest_us` là hiệu của hai số đó trong từng lần đo. Mỗi cột có trung vị và min-max của riêng nó, nên trung vị của `rest_us` không đúng bằng hiệu của hai trung vị kia. Chương trình được ghim vào CPU 2 bằng `taskset`. Lệnh `strace` ở cuối chạy chương trình với một tham số, để nó gọi `posix_spawn()` và `fork()` mỗi thứ một lần, rồi in cờ của hai lời gọi `clone`:

<details>
<summary>Code</summary>

```cpp
// posix_spawn() versus fork() + execve() of /bin/true, by number of VMAs. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra spawn_cost.cpp -o /tmp/spawn_cost && taskset -c 2 /tmp/spawn_cost
// With any argument: one posix_spawn() and one fork(), no extra VMAs (for strace).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static char* args[] = {(char*)"/bin/true", nullptr};
static char* env[] = {nullptr};  // empty environment
static long* child_t;            // shared page: when the fork child started

static long now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

// map_count = maps lines minus the [vsyscall] line.
static int map_count() {
  static char buf[1 << 16];
  int fd = open("/proc/self/maps", O_RDONLY), lines = 0, r;
  while ((r = read(fd, buf, sizeof(buf))) > 0)
    for (int i = 0; i < r; i++) lines += buf[i] == '\n';
  close(fd);
  return lines - 1;
}

// One run of /bin/true; call = until the call returns, total = until waitpid() returns (us).
// Returns 1 when the fork child started before fork() returned in the parent.
static int run(bool use_fork, long& call, long& total) {
  pid_t pid;
  *child_t = 0;
  long t0 = now_ns();
  if (use_fork) {
    pid = fork();
    if (pid == 0) {
      *child_t = now_ns();
      execve(args[0], args, env);
      _exit(127);
    }
  } else if (posix_spawn(&pid, args[0], nullptr, nullptr, args, env) != 0) {
    exit(1);
  }
  long t1 = now_ns();
  int st;
  waitpid(pid, &st, 0);
  long t2 = now_ns();
  if (st != 0) exit(1);  // /bin/true did not run
  call = (t1 - t0 + 500) / 1000;
  total = (t2 - t0 + 500) / 1000;
  return use_fork && *child_t < t1;
}

static void cell(long* t, int runs) {
  std::sort(t, t + runs);
  char s[40];
  snprintf(s, sizeof(s), "%ld [%ld-%ld]", t[runs / 2], t[0], t[runs - 1]);
  printf(" %-21s", s);
}

// n extra one-page VMAs: one PROT_NONE mapping, every other page made PROT_READ.
static void measure(int n) {
  long ps = sysconf(_SC_PAGESIZE);
  char* p = nullptr;
  if (n > 0) {
    p = (char*)mmap(nullptr, n * ps, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < n; i += 2) mprotect(p + i * ps, ps, PROT_READ);
  }
  int vmas = map_count();
  const int runs = 11;
  for (int f = 0; f < 2; f++) {  // 11 posix_spawn, then 11 fork
    long call[runs], rest[runs], total[runs];
    int first = 0;
    for (int k = 0; k < runs; k++) {
      first += run(f, call[k], total[k]);
      rest[k] = total[k] - call[k];
    }
    printf("%6d %-12s", vmas, f ? "fork+execve" : "posix_spawn");
    cell(call, runs);
    cell(rest, runs);
    cell(total, runs);
    if (f)
      printf(" %d/%d\n", first, runs);
    else
      printf(" -\n");
  }
  if (n > 0) munmap(p, n * ps);
}

int main(int argc, char**) {
  child_t = (long*)mmap(nullptr, sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  long call, total;
  if (argc > 1) {
    run(false, call, total);
    run(true, call, total);
    return 0;
  }
  for (int k = 0; k < 22; k++) run(k % 2, call, total);  // warm-up, not recorded
  printf("%6s %-12s %-21s %-21s %-21s %s\n", "vmas", "how", "call_us", "rest_us",
         "total_us", "child_first");
  measure(0);
  measure(60000);
}
```

</details>

<details>
<summary>Output</summary>

```bash
cat /proc/loadavg | cut -d' ' -f1-3
# -> 3.15 3.02 3.03
g++ -std=c++17 -O2 -Wall -Wextra spawn_cost.cpp -o /tmp/spawn_cost && taskset -c 2 /tmp/spawn_cost
# ->   vmas how          call_us               rest_us               total_us              child_first
# ->     25 posix_spawn  232 [200-252]         2 [1-2]               233 [202-253]         -
# ->     25 fork+execve  25 [22-31]            214 [197-277]         238 [220-299]         0/11
# ->  60025 posix_spawn  268 [245-609]         2 [2-4]               270 [247-612]         -
# ->  60025 fork+execve  13354 [13130-13973]   12086 [11637-13522]   25518 [24767-27495]   0/11
strace -f -qq -e trace=clone,clone3,execve /tmp/spawn_cost once 2>&1 | grep -e clone -e /bin/true
# -> clone3({flags=CLONE_VM|CLONE_VFORK, exit_signal=SIGCHLD, stack=0x73731d200000, stack_size=0x9000}, 88 <unfinished ...>
# -> [pid 923135] execve("/bin/true", ["/bin/true"], 0x62dfebd7e048 /* 0 vars */ <unfinished ...>
# -> [pid 923134] <... clone3 resumed>)      = 923135
# -> clone(child_stack=NULL, flags=CLONE_CHILD_CLEARTID|CLONE_CHILD_SETTID|SIGCHLD, child_tidptr=0x73731cfcaa10) = 923136
# -> [pid 923136] execve("/bin/true", ["/bin/true"], 0x62dfebd7e048 /* 0 vars */) = 0
cat /proc/loadavg | cut -d' ' -f1-3
# -> 3.15 3.02 3.03
```

</details>

Từng dòng:

- **Hai dòng loadavg**: tải trung bình một phút là 3.15 trước và sau lần chạy, trên 22 CPU.
- **`posix_spawn`, `total_us` 233 µs ở 25 VMA và 270 µs ở 60025 VMA**: thêm 60000 VMA chỉ làm trung vị đổi 37 µs, trong khi `fork()` tốn 13 ms cho cùng số VMA. `posix_spawn()` không làm việc gì theo từng VMA.
- **`fork+execve`, `total_us` 238 µs ở 25 VMA và 25518 µs ở 60025 VMA**: (25518 - 238) µs chia 60000 VMA là khoảng 421 ns mỗi VMA, gần gấp đôi 220 ns ở mục 8.2. Ở 60025 VMA, cách này chậm hơn `posix_spawn()` khoảng 25518 / 270 ≈ 95 lần.
- **`call_us` 13354 µs và `rest_us` 12086 µs của `fork+execve` ở 60025 VMA**: chi phí chia làm hai nửa gần bằng nhau. `call_us` là `fork()` trong process cha: (13354 - 25) / 60000 ≈ 222 ns mỗi VMA cho `dup_mmap()`, khớp mục 8.2. `rest_us` là phần sau khi `fork()` trả về: (12086 - 214) / 60000 ≈ 198 ns mỗi VMA. Theo source ở trên, phần tăng thêm này nằm trong `execve()` của process con, khi `mmput()` trả `mm_struct` đã chép và `exit_mmap()` gỡ từng VMA.
- **`child_first` 0/11**: không lần nào process con chạy trước khi `fork()` trả về ở cha, nên `call_us` không chứa việc của con.
- **`rest_us` của `posix_spawn` chỉ 2 µs**: trên một CPU, `posix_spawn()` chỉ trả về ở cha khi `/bin/true` đã chạy xong. Kernel đánh thức cha ngay lúc con gọi `execve()`, nhưng con vẫn giữ CPU 2 tới khi chạy xong. Lab không truy được vì sao scheduler chọn như vậy.
- **Dòng `clone3({flags=CLONE_VM|CLONE_VFORK, ...` và `<unfinished ...>`**: `posix_spawn()` gọi `clone3` với đúng hai cờ đó. Lời gọi chỉ xong (`<... clone3 resumed>`) sau khi process con đã vào `execve("/bin/true", ...)`, đúng như `CLONE_VFORK`. `/* 0 vars */` là môi trường rỗng mà chương trình truyền vào.
- **Dòng `clone(... flags=CLONE_CHILD_CLEARTID|CLONE_CHILD_SETTID|SIGCHLD ...)`**: `fork()` của glibc gọi `clone` không có `CLONE_VM`, nên kernel chép `mm_struct` bằng `dup_mm()`. Lời gọi trả pid ngay, không chờ `execve()` của process con.

> **`fork()` rồi `execve()` trả giá theo số VMA hai lần, một lần trong process cha và một lần trong process con.** `posix_spawn()` của glibc dùng `CLONE_VM | CLONE_VFORK`, nên không chép và không gỡ VMA nào. Thời gian của nó không đổi theo số VMA.

## 10. VMA trên Windows

Kernel Windows mô tả address space của process bằng các VAD (virtual address descriptor), giữ trong một cây cho mỗi process. Lệnh `!vad` của debugger in một VAD hay cả cây, với gốc cây lấy từ lệnh `!process` ([!vad](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-vad)). Chương trình user không đọc được VAD. Nó hỏi từng vùng bằng `VirtualQuery()` và nhận một `MEMORY_BASIC_INFORMATION` ([VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information)). Layout tổng thể trên Windows nằm ở [mục 9 của virtual_memory.md](../virtual_memory.md#9-layout-trên-windows).

Một vùng (region) của `VirtualQuery()` là dãy page liền nhau bắt đầu từ địa chỉ được hỏi, có cùng trạng thái, cùng kiểu và cùng quyền. Nếu page đầu không trống, mọi page của vùng còn phải thuộc cùng một lần cấp phát, do một lần gọi `VirtualAlloc()` hay `MapViewOfFile()` tạo ra. Hàm đọc thuộc tính của page đầu, rồi quét tiếp cho tới page đầu tiên có thuộc tính khác. Vùng đó gần với một VMA nhất. Bảng đối chiếu:

<div align="center">

| Linux | Windows |
|:---|:---|
| VMA trong maple tree của `mm_struct` | VAD trong cây VAD của process |
| Một dòng của `/proc/<pid>/maps` | Một vùng trả về từ `VirtualQuery()` |
| `vm_start`, `vm_end` | `BaseAddress`, `RegionSize` |
| Không có trường tương ứng | `AllocationBase`, `AllocationProtect`: điểm đầu và quyền của lần cấp phát chứa vùng |
| Mapping file thực thi hay thư viện | `Type` là `MEM_IMAGE` |
| Mapping file khác, mapping shared | `Type` là `MEM_MAPPED` |
| Mapping anonymous private | `Type` là `MEM_PRIVATE` |
| Khoảng trống giữa hai VMA | `State` là `MEM_FREE` |
| Mapping `PROT_NONE` không bị tính commit, dùng để giữ chỗ | `State` là `MEM_RESERVE` |
| Mapping đã được tính commit | `State` là `MEM_COMMIT` |
| `mprotect()` một phần VMA tách VMA | `VirtualProtect()` một phần lần cấp phát tách vùng |

</div>

Ba điểm khác nhau đáng nhớ:

- **Windows không gộp hai lần cấp phát.** Vùng của `VirtualQuery()` không bao giờ vượt qua ranh giới giữa hai lần cấp phát. Hai `VirtualAlloc()` kề nhau luôn cho hai vùng, còn hai mapping kề nhau và tương thích trên Linux gộp thành một VMA (mục 4.3).
- **`VirtualProtect()` không vượt ranh giới lần cấp phát.** Mọi page được đổi quyền phải nằm trong cùng một vùng đã giữ chỗ bằng một lần `VirtualAlloc()` với `MEM_RESERVE` ([VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect)). `mprotect()` trên Linux nhận một dải trải qua nhiều VMA, miễn dải không có lỗ ([mprotect.c dòng 753-760](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L753-L760)).
- **Trạng thái reserve và commit là hai bước tường minh.** Windows tách việc giữ chỗ địa chỉ khỏi việc tính bộ nhớ commit ([Page State](https://learn.microsoft.com/en-us/windows/win32/memory/page-state), [Reserving and Committing Memory](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory)). Linux không có trạng thái reserve riêng: mapping `PROT_NONE` không có cờ `VM_ACCOUNT` giữ chỗ, và `mprotect()` thêm quyền ghi cho mapping private mới tính commit ([mprotect.c dòng 618-630](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c#L618-L630)).

Một view là vùng địa chỉ do `MapViewOfFile()` tạo. Page copy-on-write của một view đã bị ghi vẫn được báo là `MEM_MAPPED` hay `MEM_IMAGE`, không thành `MEM_PRIVATE` ([VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)). Linux cũng vậy: VMA của lab ở mục 2 vẫn in tên file sau khi page 1 thành page anonymous. Công cụ xem các vùng của một process là Sysinternals VMMap ([VMMap](https://learn.microsoft.com/en-us/sysinternals/downloads/vmmap)).

## 11. Sai lầm thường gặp

- **Nghĩ mỗi lần `mmap()` là một dòng maps.** Mapping kề nhau và tương thích được gộp, còn `mprotect()`, `madvise()`, `mlock()` trên một phần mapping thì tách nó (mục 4).
- **Nghĩ hai dòng maps kề nhau, cùng quyền, là cùng một VMA.** Chúng có thể khác nhau ở `anon_vma`, `vm_pgoff` hay `struct file`, những thứ maps không in (mục 4.3).
- **Nghĩ `munlock()` trả VMA về như trước `mlock()`.** `mlock()` đã nạp page và tạo `anon_vma`, nên VMA đã tách ra không gộp lại (mục 4.3).
- **Dùng `MAP_FIXED` để đặt mapping vào một địa chỉ "chắc là trống".** Nó gỡ mapping cũ ở đó mà không báo lỗi. Dùng `MAP_FIXED_NOREPLACE` để nhận `EEXIST` (mục 4.4).
- **Nghĩ `vm.max_map_count` giới hạn bộ nhớ.** Nó đếm VMA. Ở giới hạn, `munmap()` một page giữa mapping cũng nhận `ENOMEM`, và `malloc()` trả `NULL` dù RAM còn trống (mục 3.2).
- **Gọi lại `madvise()` khi nhận `EAGAIN`.** Ở giới hạn số VMA, `EAGAIN` không tự hết. Phải giảm số VMA trước (mục 3.2).
- **Nghĩ `mprotect()` lỗi thì không có gì thay đổi.** Sát giới hạn số VMA, `mprotect()` một page giữa có thể tách xong một lần rồi mới nhận `ENOMEM`. Quyền không đổi, nhưng VMA đã bị tách làm hai (mục 3.2, hàng i).
- **Đọc `SEGV_ACCERR` là "địa chỉ rác".** Địa chỉ thuộc một VMA hợp lệ, chỉ là VMA không cho kiểu truy cập đó: ghi vào page chỉ đọc, chạy code trong page dữ liệu, chạm page `PROT_NONE` (mục 6).
- **Nghĩ một mapping `PROT_NONE` ngay dưới stack giữ khoảng cách như stack guard gap.** Guard gap chỉ tính với mapping có quyền truy cập. Stack nới sát tới mapping `PROT_NONE` (mục 6.3).
- **Giữ `mmap_lock` lâu trong một thread trong khi thread khác cấp phát.** Ví dụ là `MADV_POPULATE_WRITE` hay `mlock()` trên vùng lớn. Một `mmap()` đang chờ làm mọi page fault đường chậm và mọi tool đọc `cmdline` của process phải chờ theo (mục 7.3).
- **Nghĩ per-VMA lock giúp mọi page fault khỏi chờ `mmap_lock`.** Page fault vào VMA anonymous chưa có `anon_vma`, kể cả lần đọc, và lần ghi copy-on-write đầu tiên vào mapping private của file vẫn cần `mmap_lock` (mục 6.1, 7.3).
- **Dùng `pidof`, hay `ps` có đọc `cmdline`, trong script chẩn đoán.** `pidof` đọc `cmdline` của mọi process trừ zombie. `ps` của procps-ng 3.3.17 đọc khi có cột `args`, còn `ps` của procps-ng 4.0.4 trên Ubuntu 24.04 đọc cả với `ps -e`. Lệnh đọc `cmdline` treo theo process đang kẹt với `mmap_lock`. Đọc `/proc/<pid>/comm` thay thế (mục 9.1).
- **Đánh dấu `MADV_DONTFORK` cho thật nhiều VMA để `fork()` nhanh hơn.** Trên kernel 6.8, bỏ cả một dải VMA liền nhau đắt hơn chép chúng. Giá của mỗi VMA bị bỏ còn tùy vị trí của nó trong maple tree (mục 8.2). Muốn tạo process con rẻ thì giảm số VMA, hay dùng `posix_spawn()` (mục 9.3).
- **Nghĩ `mlock()` thất bại thì `MADV_DONTDUMP` cũng vô ích.** Hai cờ độc lập. `dd` vẫn giữ page ngoài core, chỉ còn nguy cơ page bị ghi ra swap (mục 9.2).
- **Nghĩ `free()` xóa dữ liệu.** Dữ liệu cũ còn nguyên trong heap, trừ 16 byte đầu của khối, và nằm trong core dump (mục 9.2).

## 12. Tóm tắt nhanh (cheat sheet)

- **VMA**: `struct vm_area_struct`, một dải `[vm_start, vm_end)` cùng quyền và cùng nguồn. Một dòng maps là một VMA. Nguồn page là `vm_file` (page cache), `anon_vma` (page anonymous), hay cả hai với mapping private của file.
- **Lưu trữ**: maple tree `mm->mm_mt`, reader đọc dưới RCU. `find_vma()` trả VMA đầu tiên có `addr < vm_end`, `vma_lookup()` trả VMA chứa `addr`. Maps có `map_count + 1` dòng khi có `[vsyscall]`, như trên kernel đo, và `map_count` dòng khi boot với `vsyscall=none`.
- **Giới hạn**: `vm.max_map_count` 65530 = 65535 - 5. `mmap()` từ chối khi `map_count > max`, thao tác tách VMA khi `map_count >= max`, `mremap()` phải dời khi `map_count >= max - 3`. `madvise()` báo `EAGAIN` thay `ENOMEM`. Lời gọi lỗi vẫn có thể đã tách VMA một lần. Chỉ `munmap()` ở rìa VMA thoát được phép kiểm.
- **Gộp**: kề nhau, cùng `vm_flags` (trừ `VM_SOFTDIRTY`), cùng `struct file`, `vm_pgoff` nối tiếp, cùng tên `[anon:]`, không có `VM_SPECIAL`. Hai bên cùng `anon_vma`, hoặc một bên chưa có trong khi VMA đích có đúng một mục trong `anon_vma_chain`. VMA chép qua `fork()` có hai mục.
- **Tách**: `__split_vma()` khi `mprotect()`, `madvise()`, `mlock()`, `munmap()` chỉ trên một phần VMA. Mỗi lần tách tăng `map_count` 1.
- **`VmFlags` trong smaps**: `rd wr ex sh`, trần `mr mw me ms`, `gd` stack, `lo lf` mlock, `dc wf` fork, `dd` core dump, `ac nr` commit, `hg nh` huge page, `io pf de` mapping đặc biệt, `sd` soft-dirty. Protection key nằm ở dòng `ProtectionKey`.
- **Page fault**: per-VMA lock trước, `mmap_lock` sau, hay khi `handle_mm_fault()` trả `VM_FAULT_RETRY`. Không có VMA là `SEGV_MAPERR`. VMA cấm là `SEGV_ACCERR`, key cấm là `SEGV_PKUERR`. VMA cho nhưng không có page, như đọc quá cuối file, là `SIGBUS` `BUS_ADRERR`. Stack nới khi địa chỉ ngay dưới VMA `VM_GROWSDOWN`, cách mapping có quyền bên dưới ít nhất 1 MiB.
- **`mmap_lock`**: write cho `mmap()`, `munmap()`, `mprotect()`, `mremap()`, `brk()`, `fork()`. Read cho page fault đường chậm, populate, `/proc/<pid>/maps`, `smaps`, `cmdline`, `environ`. Một writer đang chờ chặn mọi reader đến sau. `comm`, `stat`, `status` không cần lock.
- **Per-VMA lock**: VMA khóa write khi `vm_lock_seq == mm_lock_seq`. Mọi VMA mở cùng lúc khi `mmap_write_unlock()`. Page fault vào VMA anonymous chưa có `anon_vma`, cả đọc lẫn ghi, và lần ghi copy-on-write đầu tiên vào mapping private của file vẫn cần `mmap_lock`.
- **`fork()`**: chép từng VMA, khoảng 220 ns mỗi VMA một page chưa chạm tới trên máy đo. `MADV_DONTFORK` không có giá cố định. `fork()` rồi `execve()` còn trả thêm phần gỡ các VMA đã chép trong process con, còn `posix_spawn()` không chép VMA nào. `VM_DONTCOPY` không có ở con, `VM_WIPEONFORK` cho con page toàn 0, `VM_LOCKED` không được thừa hưởng. `execve()` bỏ hết VMA cũ.
- **Windows**: VAD trong cây VAD của process. `VirtualQuery()` trả vùng cùng trạng thái, kiểu, quyền, trong một lần cấp phát. Hai lần cấp phát không bao giờ gộp.

## 13. Nguồn tham khảo

- Linux kernel, *mã nguồn v6.8*, 2024, phần quản lý bộ nhớ. Tạo, gộp, tách VMA và page fault: [`mm/mmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) (`do_mmap()`, `mmap_region()`, `get_unmapped_area()`, `unmapped_area_topdown()`, `vma_merge()`, `vma_modify()`, `__split_vma()`, `do_vmi_align_munmap()`, `expand_downwards()`, `copy_vma()`), [`mm/memory.c`](https://github.com/torvalds/linux/blob/v6.8/mm/memory.c) (`lock_vma_under_rcu()`, `lock_mm_and_find_vma()`, `do_anonymous_page()`, `do_cow_fault()`, `vmf_anon_prepare()`, `__access_remote_vm()`, `copy_page_range()`). Các syscall và phần còn lại: [`mm/mprotect.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c), [`mm/madvise.c`](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c), [`mm/mlock.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mlock.c), [`mm/mremap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mremap.c), [`mm/gup.c`](https://github.com/torvalds/linux/blob/v6.8/mm/gup.c) (nạp page khi `mlock()` và populate), [`mm/rmap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/rmap.c) (`__anon_vma_prepare()`, `anon_vma_clone()`, `anon_vma_fork()`), [`mm/huge_memory.c`](https://github.com/torvalds/linux/blob/v6.8/mm/huge_memory.c) (`thp_get_unmapped_area()`), [`mm/filemap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c) (readahead, page sau cuối file), [`mm/mincore.c`](https://github.com/torvalds/linux/blob/v6.8/mm/mincore.c), [`mm/shmem.c`](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c) (commit của shmem), [`mm/khugepaged.c`](https://github.com/torvalds/linux/blob/v6.8/mm/khugepaged.c) (`MADV_HUGEPAGE`), [`mm/util.c`](https://github.com/torvalds/linux/blob/v6.8/mm/util.c) (`vm_mmap_pgoff()`, sysctl `max_map_count`).
- Linux kernel, *mã nguồn v6.8*, 2024, header và phần x86. Header chung: [`include/linux/mm_types.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm_types.h) (`struct vm_area_struct`, `struct mm_struct`), [`include/linux/mm.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mm.h) (các cờ `VM_*` và giá trị, `DEFAULT_MAX_MAP_COUNT`, `find_vma()`, `vma_start_read()`, `vma_start_write()`, `vma_iter_clear_gfp()`), [`include/linux/mmap_lock.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/mmap_lock.h), [`include/linux/maple_tree.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/maple_tree.h), [`include/linux/rmap.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/rmap.h) (`struct anon_vma`, `struct anon_vma_chain`), [`include/linux/page-flags.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/page-flags.h) (`PAGE_MAPPING_ANON`), [`include/linux/sched.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/sched.h) (độ dài `comm`). Phần x86: [`arch/x86/mm/fault.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/fault.c) (`do_user_addr_fault()`, `access_error()`), [`arch/x86/mm/pgprot.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/mm/pgprot.c) (`protection_map`), [`arch/x86/include/asm/pgtable_types.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pgtable_types.h) (`PAGE_COPY`, bit protection key của PTE), [`arch/x86/include/asm/pkeys.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pkeys.h), [`arch/x86/include/asm/pkru.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/pkru.h) (bit của PKRU), [`arch/x86/include/asm/mmu_context.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/mmu_context.h) (key 0, kiểm PKRU), [`arch/x86/include/asm/trap_pf.h`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/include/asm/trap_pf.h) (error code của page fault), [`arch/x86/kernel/sys_x86_64.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/sys_x86_64.c) (`arch_get_unmapped_area_topdown()`), [`arch/x86/entry/vdso/vma.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vdso/vma.c) (`[vdso]`, `[vvar]`), [`arch/x86/entry/vsyscall/vsyscall_64.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/vsyscall/vsyscall_64.c) (`get_gate_vma()`).
- Linux kernel, *mã nguồn v6.8*, 2024, các phần khác. Process và lock: [`kernel/fork.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c) (`dup_mmap()`, `vm_area_dup()`, `copy_mm()`, `mmput()`, vfork), [`kernel/locking/rwsem.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c), [`lib/maple_tree.c`](https://github.com/torvalds/linux/blob/v6.8/lib/maple_tree.c) (tìm khoảng trống, spanning store). `/proc`, exec và mạng: [`fs/proc/task_mmu.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/task_mmu.c) (`show_map_vma()`, `show_smap_vma_flags()`, `clear_refs`), [`fs/proc/base.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/base.c) (`cmdline`, `environ`, `map_files`), [`fs/proc/array.c`](https://github.com/torvalds/linux/blob/v6.8/fs/proc/array.c) (`stat`, `status`), [`fs/exec.c`](https://github.com/torvalds/linux/blob/v6.8/fs/exec.c) (`bprm_mm_init()`, `exec_mmap()`, stack ban đầu), [`fs/coredump.c`](https://github.com/torvalds/linux/blob/v6.8/fs/coredump.c), [`fs/binfmt_elf.c`](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c) (trình nạp ELF, core dump), [`net/ipv4/tcp.c`](https://github.com/torvalds/linux/blob/v6.8/net/ipv4/tcp.c) (`find_tcp_vma()`).
- Linux kernel, *tài liệu v6.8*, 2024: [*Maple Tree*](https://github.com/torvalds/linux/blob/v6.8/Documentation/core-api/maple_tree.rst), phần tổng quan và allocation tree; [*What is RCU?*](https://github.com/torvalds/linux/blob/v6.8/Documentation/RCU/whatisRCU.rst), mục RCU OVERVIEW; [*Soft-Dirty PTEs*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/mm/soft-dirty.rst), cách dùng `clear_refs` và `pagemap`.
- Liam R. Howlett, *mm: start tracking VMAs with maple tree*, commit `d4af56c5c7c6`, 2022: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=d4af56c5c7c6781ca6ca8075e2cf5bc119ed33d1), maple tree thay cây red-black từ kernel 6.1.
- Suren Baghdasaryan, *mm: add per-VMA lock and helper functions to control it*, commit `5e31275cc997`, và *x86/mm: try VMA lock-based page fault handling first*, commit `0bff0aaea03e`, 2023: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=5e31275cc997f8ec5d9e8d65fe9840ebed89db19), [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=0bff0aaea03e2a3ed6bfa302155cca8a432a1829), per-VMA lock từ kernel 6.4.
- Linus Torvalds, *mm: always expand the stack with the mmap write lock held*, commit `8d7071af8907`, 2023: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=8d7071af890768438c14db6172cc8f9f4d04e184), nới stack dưới write lock từ kernel 6.5.
- Rik van Riel, *mm: align larger anonymous mappings on THP boundaries*, commit `efa7df3e3bb5`, 2023: [git.kernel.org](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=efa7df3e3bb5da8e6abbe37727417f32a37fba47), căn mapping anonymous lớn theo 2 MiB từ kernel 6.7.
- GNU C Library, *glibc 2.35*, 2022: [`malloc/malloc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c) (`tcache_put()`), [`sysdeps/unix/sysv/linux/spawni.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/spawni.c) (`posix_spawn()` với `CLONE_VM | CLONE_VFORK`).
- GDB, *gdb 12.1*, 2022: [`linux-tdep.c`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/linux-tdep.c;hb=gdb-12.1-release) (gcore đọc `VmFlags`), [`gcore.in`](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/gcore.in;hb=gdb-12.1-release), [manual](https://sourceware.org/git/?p=binutils-gdb.git;a=blob;f=gdb/doc/gdb.texinfo;hb=gdb-12.1-release#l13365) (`set dump-excluded-mappings`).
- sysvinit, *killall5.c* bản 3.08, 2023: [GitHub](https://github.com/slicer69/sysvinit/blob/3.08/src/killall5.c), `pidof` đọc `cmdline` của mọi process. Bản 3.01 của Ubuntu 22.04 có cùng phần này ([GitHub](https://github.com/slicer69/sysvinit/blob/3.01/src/killall5.c#L479-L683)).
- procps-ng, *ps* bản 3.3.17 (2021) và 4.0.4 (2023): [`ps/output.c` 3.3.17](https://gitlab.com/procps-ng/procps/-/blob/v3.3.17/ps/output.c), [`ps/display.c` 3.3.17](https://gitlab.com/procps-ng/procps/-/blob/v3.3.17/ps/display.c), [`src/ps/output.c` 4.0.4](https://gitlab.com/procps-ng/procps/-/blob/v4.0.4/src/ps/output.c), [`src/ps/display.c` 4.0.4](https://gitlab.com/procps-ng/procps/-/blob/v4.0.4/src/ps/display.c), cột và tùy chọn nào khiến `ps` đọc `cmdline` và `environ`.
- OpenZFS, *zfs 2.2.2*, 2023: [`zpl_file.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c), [`zfs_vfsops.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zfs_vfsops.c), cách ZFS nạp page cho mapping file.
- Ubuntu manpages, *Ubuntu 22.04*, truy cập 2026: [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/prctl.2.html), `PR_SET_NAME`; [mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html), mục NOTES, phần còn lại của page cuối được điền 0; [pkeys(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/pkeys.7.html), mục DESCRIPTION.
- Microsoft, *Win32 và Windows debugger documentation*, truy cập 2026: [*VirtualQuery*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [*MEMORY_BASIC_INFORMATION*](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information), [*VirtualProtect*](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [*Page State*](https://learn.microsoft.com/en-us/windows/win32/memory/page-state), [*Reserving and Committing Memory*](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory), [*!vad*](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-vad), [*VMMap*](https://learn.microsoft.com/en-us/sysinternals/downloads/vmmap).
- Code MetaDefender Drive, chép nguyên file vào [`code/mdd/`](code/mdd/): repo umbrella `mdd-drive-root` ở commit `8f665699` (`gen-support-package.sh`, danh sách gói OS của image `os-packages.txt`), `mdd-drive-backend` ở `70edf9cc` (`SecretText.h`, `test/test_SecretText.cpp`, `ReportFiles.cpp`, `csv_scan_rpt.cpp`, `database/ReportInstance.cpp`). Mật khẩu mẫu dùng trong test được thay bằng `<redacted>` ở các dòng 103, 106, 108, 182, 187, 189, 256, 263 và 266 của `test_SecretText.cpp`.
