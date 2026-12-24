# Paging

> Note này đọc sau [virtual_memory.md](../virtual_memory/virtual_memory.md). Ở đó là address space và layout mà chương trình nhìn thấy. Ở đây là cách CPU và kernel nối từng page của layout đó tới RAM thật. Điều đáng ngạc nhiên nhất: `mmap` 256 MiB rồi đọc hết từng page vẫn không tốn thêm RAM nào, vì mọi page chưa ghi đều trỏ tới cùng một page toàn số 0 (mục 4.1).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H (22 CPU), transparent huge page ở chế độ `madvise`. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Paging** (phân trang) chia bộ nhớ thành các page 4 KiB, rồi dùng một bảng tra gọi là page table để nối từng page ảo của process tới một page trong RAM thật.

> Layout là lời hứa, page table là việc đã làm. Kernel chỉ điền page table khi chương trình chạm tới một page lần đầu. Vì vậy process được hứa 128 TiB nhưng chỉ dùng RAM cho những page đã chạm.

Ba điều quan trọng nhất:

- **Là gì**: mỗi process có một page table riêng. Mỗi lần đọc hay ghi bộ nhớ, phần cứng MMU (memory management unit) tra bảng này để đổi địa chỉ ảo ra địa chỉ vật lý (physical address).
- **Để làm gì**: cô lập các process, chỉ cấp RAM khi cần (demand paging), cho nhiều process dùng chung một page RAM, và đẩy page ít dùng ra swap.
- **Vì sao phải biết**: nó giải thích vì sao `malloc` lớn chưa tốn RAM và vì sao `fork` không nhân đôi RAM. Nó cũng giải thích vì sao cộng RSS của mọi process ra số lớn hơn RAM, và vì sao huge page làm code nhanh hơn.

## 2. Page table

RAM được chia thành các khung (frame) 4 KiB. Address space ảo cũng chia thành các page 4 KiB. Một địa chỉ ảo gồm hai phần:

- 12 bit thấp là vị trí của byte trong page. Phần này giữ nguyên khi dịch.
- Phần còn lại là số page ảo. Page table đổi nó thành số frame.

$$
\text{phys} = \text{frame}(\text{vpage}) \times 4096 + (\text{virt} \bmod 4096)
$$

Ví dụ với số thập phân: $8212 = 2 \times 4096 + 20$, tức page ảo số 2, byte thứ 20. Giả sử page table ghi page 2 nằm ở frame 7. Khi đó địa chỉ vật lý là $7 \times 4096 + 20 = 28692$. Byte thứ 20 giữ nguyên, vì kernel luôn chuyển cả page.

Với địa chỉ hex thì không cần chia. 4096 là `0x1000`, tức 12 bit, đúng 3 chữ số hex cuối:

<div align="center">

| Bước | Số page | Vị trí trong page |
|:---|:---|:---|
| Địa chỉ ảo `0x555555558014` | `0x555555558` | `0x014` |
| Giả sử page table cho frame `0x12345` | `0x12345` | `0x014`, giữ nguyên |
| Địa chỉ vật lý | | `0x12345014` |

</div>

Mỗi process có page table riêng, nên cùng một địa chỉ ảo ở hai process trỏ tới hai frame khác nhau. [`code/same.cpp`](code/same.cpp) chạy hai process cùng lúc và tắt ASLR để biến global `value` có cùng địa chỉ. Mỗi process ghi một số khác:

```bash
g++ -std=c++17 -O0 code/same.cpp -o /tmp/same
setarch -R /tmp/same 111 & setarch -R /tmp/same 222 & wait
# -> &value = 0x555555558014, value = 222
# -> &value = 0x555555558014, value = 111
```

Hình dưới cho thấy hai page table nối cùng địa chỉ đó tới hai page RAM khác nhau, còn page code của libc thì cả hai dùng chung:

<p align="center">
  <img src="images/two_processes.svg" alt="Hai process cùng địa chỉ ảo nhưng khác page RAM, và cùng dùng chung page code của libc">
</p>

Chương trình không bao giờ thấy địa chỉ vật lý. `/proc/<PID>/pagemap` cho biết page nào đang ở RAM, nhưng chỉ user có `CAP_SYS_ADMIN` mới đọc được số frame. Với user thường, số frame luôn là 0 (ca Rowhammer ở mục 9).

## 3. Dịch địa chỉ trên x86-64

### 3.1. Page table 4 tầng

Trên x86-64, page table là một cây 4 tầng. Mỗi bảng dài đúng một page 4 KiB và có 512 dòng 8 byte. Chọn một dòng trong 512 dòng cần 9 bit, nên số page ảo 36 bit được chia thành 4 nhóm 9 bit, mỗi nhóm là số dòng ở một tầng. Với `0x555555558014`, số page `0x555555558` chia ra như sau:

<div align="center">

| Tầng | 9 bit | Số dòng |
|---:|:---|---:|
| 4 | `010101010` | 170 |
| 3 | `101010101` | 341 |
| 2 | `010101010` | 170 |
| 1 | `101011000` | 344 |

</div>

Có thể hình dung địa chỉ này như đường dẫn `/170/341/170/344`, rồi lấy byte `0x014` trong page cuối cùng. Hình dưới vẽ đúng đường đi đó:

<p align="center">
  <img src="images/page_walk.svg" alt="Tra địa chỉ 0x555555558014 qua page table 4 tầng">
</p>

Tầng được đánh số từ dưới lên: tầng 4 là gốc, tầng 1 sát dữ liệu. Intel gọi bốn tầng là PML4, PDPT, PD và PT. Mỗi dòng đang dùng trỏ xuống đúng một thứ:

<div align="center">

| Tầng | Mỗi dòng trỏ tới | Một dòng phủ |
|---:|:---|---:|
| 4 | Một bảng tầng 3 | 512 GiB |
| 3 | Một bảng tầng 2 | 1 GiB |
| 2 | Một bảng tầng 1 | 2 MiB |
| 1 | Một page dữ liệu | 4 KiB |

</div>

Mọi con số bên trong page table đều là địa chỉ vật lý. MMU đọc thẳng các bảng trong RAM mà không phải dịch, nên chuỗi tra không lồng vô hạn. Gốc của chuỗi là thanh ghi CR3.

**CR3** là một thanh ghi điều khiển (control register) trong CPU, giữ địa chỉ vật lý của bảng tầng 4. Khi chuyển sang chạy process khác, kernel nạp CR3 của process đó. Đây chính là chỗ làm cho cùng một địa chỉ ảo ra hai page RAM khác nhau. Các thread trong cùng process dùng chung một CR3, nên chuyển giữa chúng không phải đổi cây.

Chỉ kernel được đọc và ghi CR3. [`code/cr3.cpp`](code/cr3.cpp) thử đọc nó từ user space:

```bash
g++ -std=c++17 -O0 code/cr3.cpp -o /tmp/cr3 && /tmp/cr3; echo "exit code: $?"
# -> reading CR3 from user space...
# -> exit code: 139
```

CPU từ chối lệnh đó, và process bị kill bằng SIGSEGV. Nếu process tự đổi được CR3, nó có thể trỏ sang cây page table của process khác.

### 3.2. Cây so với bảng phẳng

Nếu dùng một bảng phẳng thì mỗi process cần sẵn một dòng cho mọi page có thể có trong 128 TiB:

$$
\frac{2^{47}}{2^{12}} \times 8\ \text{bytes} = 2^{38}\ \text{bytes} = 256\ \text{GiB}
$$

Tức khoảng 34 tỉ dòng, kể cả với chương trình chỉ in "hello world". Cây thì chỉ có bảng cho vùng đang dùng. Một dòng trống ở tầng 4 bỏ qua nguyên 512 GiB, nên các khoảng trống hàng TiB trong layout gần như không tốn gì.

Kernel dựng bảng khi một page được chạm lần đầu, mỗi lần nguyên một bảng 4 KiB. Một bảng tầng 1 phủ 2 MiB, nên chi phí phụ thuộc vào số vùng 2 MiB bị chạm, không phụ thuộc vào số page. [`code/sparse.cpp`](code/sparse.cpp) so sánh hai cách dùng 256 MiB:

```bash
g++ -std=c++17 -O0 code/sparse.cpp -o /tmp/sparse && /tmp/sparse
# -> start                         page table   48 KiB
# -> mmap 256 MiB                  page table   48 KiB
# -> sparse: 1 byte every 2 MiB    page table  560 KiB
# -> dense: every page of 256 MiB  page table 1076 KiB
```

- `mmap` chưa dựng bảng nào.
- Chạm 1 byte ở mỗi 2 MiB, tức 128 page dữ liệu (512 KiB), dựng 128 bảng tầng 1. Page table tăng 512 KiB, ngang bằng chính dữ liệu.
- Chạm mọi page của 256 MiB khác cũng chỉ làm page table tăng 516 KiB, khoảng 0.2% so với 256 MiB dữ liệu.

> Dùng dày thì page table gần như không tốn gì. Dữ liệu rải lác đác trên một vùng địa chỉ rộng thì page table có thể tốn ngang dữ liệu.

### 3.3. Bit quyền trong page table

Mỗi dòng ở tầng 1 dài 64 bit. Ngoài số frame, nó mang các bit mà MMU kiểm tra ở mọi lần truy cập:

<div align="center">

| Bit | Ý nghĩa |
|---:|:---|
| 0 | Present: page đang ở RAM |
| 1 | Ghi được |
| 2 | Code user được truy cập. Không có bit này thì chỉ kernel dùng được |
| 5, 6 | Accessed, Dirty: page đã được đọc, đã bị ghi. Kernel dùng chúng khi chọn page để lấy lại (mục 7) |
| 12-51 | Số frame |
| 63 | NX: cấm chạy code trong page |

</div>

Quyền trong `/proc/<PID>/maps` được thực thi bằng chính các bit này:

<div align="center">

| Quyền trong maps | Bit trong dòng page table |
|:---|:---|
| `r-xp`, vùng text | Present, không ghi được, cho chạy code |
| `r--p`, vùng rodata | Present, không ghi được, NX |
| `rw-p`, data, heap, stack | Present, ghi được, NX |
| `---p`, vùng giữ chỗ | Không có dòng nào, chạm vào là fault |

</div>

x86 không có bit "đọc được" riêng: page đã present là đọc được. [`code/literal.cpp`](code/literal.cpp) ghi vào một string literal, vốn nằm trong vùng `r--p`:

```bash
g++ -std=c++17 -O0 code/literal.cpp -o /tmp/literal && /tmp/literal; echo "exit code: $?"
# -> before write: hello
# -> exit code: 139
```

MMU chặn lệnh ghi và báo page fault. Kernel thấy đây là ghi vào vùng chỉ đọc nên gửi SIGSEGV. Copy-on-write ở mục 5 cũng dựa vào bit "ghi được" này, nhưng lần đó kernel copy page thay vì gửi SIGSEGV.

### 3.4. TLB và huge page

Tra 4 tầng nghĩa là thêm tới 4 lần đọc bộ nhớ cho mỗi lần truy cập. CPU tránh việc đó bằng TLB (translation lookaside buffer), một bộ nhớ đệm nhỏ trong CPU chứa các bản dịch gần đây. Trúng TLB thì việc dịch gần như miễn phí. Trượt TLB thì MMU phải đi lại cả cây (page walk).

TLB nhỏ hơn page table rất nhiều. [`code/tlb_info.cpp`](code/tlb_info.cpp) hỏi CPU qua lệnh `cpuid` (leaf `0x18`), chạy riêng trên một P-core và một E-core bằng `taskset`:

<div align="center">

| TLB | P-core (số bản dịch) | E-core (số bản dịch) |
|:---|---:|---:|
| L1 dữ liệu, page 4 KiB | 96 khi đọc, 16 khi ghi | 48 |
| L1 dữ liệu, page 2 MiB | 32 | không có |
| L2 dùng chung, page 4 KiB | 2048 | 3072 |
| L2 dùng chung, page 2 MiB | 1024 | 3072 |

</div>

Lượng bộ nhớ TLB phủ được (TLB reach) bằng số bản dịch nhân với kích thước page. Trên P-core, L2 TLB phủ $2048 \times 4\ \text{KiB} = 8\ \text{MiB}$ với page thường, và $1024 \times 2\ \text{MiB} = 2\ \text{GiB}$ với huge page.

Vì vậy một mảng 1 GiB dùng page 4 KiB cần 262144 bản dịch, vượt xa sức chứa của TLB, và đọc ngẫu nhiên trên nó gần như lần nào cũng trượt TLB. Huge page 2 MiB dừng ở tầng 2, nên cùng 1 GiB chỉ cần 512 bản dịch, nằm gọn trong TLB.

[`code/tlb.cpp`](code/tlb.cpp) đọc ngẫu nhiên 50 triệu lần trên 1 GiB, một lần với page 4 KiB, một lần sau `madvise(MADV_HUGEPAGE)`:

```bash
g++ -std=c++17 -O2 code/tlb.cpp -o /tmp/tlb && /tmp/tlb
```

<div align="center">

| Lần chạy | Page 4 KiB (ns mỗi lần đọc) | Huge page 2 MiB (ns mỗi lần đọc) |
|---:|---:|---:|
| 1 | 23.1 | 8.5 |
| 2 | 23.9 | 8.5 |
| 3 | 19.9 | 8.7 |

</div>

Huge page nhanh hơn khoảng 2.5 lần. Dòng `AnonHugePages` trong `/proc/self/smaps_rollup` xác nhận đủ 1048576 KiB nằm trên huge page.

Linux gọi cơ chế tự cấp huge page là THP (transparent huge page). Ở chế độ `madvise` của môi trường đo, chỉ vùng nào gọi `madvise(MADV_HUGEPAGE)` mới được dùng huge page. Huge page cũng có giá. Copy-on-write phải copy trọn 2 MiB thay vì 4 KiB, và vùng chỉ dùng vài byte vẫn chiếm cả 2 MiB RAM (ca Redis ở mục 9).

## 4. Demand paging

Kernel chỉ cấp RAM khi cần (demand paging). `mmap` hay `malloc` chỉ thêm một mapping vào layout, còn page table của vùng đó vẫn trống. Lần đầu chương trình chạm vào một page, chuyện sau xảy ra:

1. MMU tra TLB rồi page table, không thấy page này, và báo page fault cho kernel.
2. Kernel tìm mapping chứa địa chỉ trong layout. Không có mapping, hoặc sai quyền, thì kernel gửi SIGSEGV.
3. Có mapping thì kernel chuẩn bị page. Vùng anonymous được đọc lần đầu thì trỏ tới zero page. Được ghi lần đầu thì nhận một frame mới điền số 0. Vùng của file thì lấy page từ page cache, chưa có thì đọc từ đĩa ([mmap.md mục 3](../mmap/mmap.md#3-mapping-file-và-page-cache)).
4. Kernel ghi dòng mới vào page table, rồi cho CPU chạy lại đúng lệnh vừa dừng.

> Page fault không phải lỗi. Chỉ để khởi động, chương trình ở mục 4.1 đã gặp 160 page fault mà không hề biết. Chỉ fault rơi ra ngoài mọi mapping mới thành segfault.

### 4.1. Đọc và ghi vùng `mmap` 256 MiB

[`code/fault.cpp`](code/fault.cpp) in RSS, kích thước page table (`VmPTE`) và số page fault sau từng bước:

```bash
g++ -std=c++17 -O0 code/fault.cpp -o /tmp/fault && /tmp/fault
```

<div align="center">

| Thời điểm | RSS (KiB) | Page table (KiB) | Minor fault |
|:---|---:|---:|---:|
| Lúc đầu | 2816 | 52 | 160 |
| Sau `mmap` 256 MiB | 2816 | 52 | 178 |
| Sau khi đọc từng page | 2816 | 564 | 65715 |
| Sau khi ghi từng page | 264880 | 564 | 131251 |

</div>

- `mmap` không tốn RAM, cũng không tốn page table.
- Đọc 65536 page sinh đúng chừng ấy page fault, nhưng RSS không tăng. Mọi page đều trỏ tới zero page, một page toàn số 0 duy nhất của kernel, chỉ đọc. Page table thì tăng 512 KiB, vì có 65536 dòng mới, mỗi dòng 8 byte.
- Ghi vào từng page sinh thêm 65536 page fault. Lần này kernel cấp frame thật, nên RSS tăng 256 MiB.

### 4.2. Kiểm tra page trong RAM

[`code/pagemap.cpp`](code/pagemap.cpp) map 3 page, chỉ ghi page 0 và page 2, rồi hỏi `/proc/self/pagemap`:

```bash
g++ -std=c++17 -O0 code/pagemap.cpp -o /tmp/pagemap && /tmp/pagemap
# -> page 0: virtual 0x767e40b08000  in RAM: yes  physical 0
# -> page 1: virtual 0x767e40b09000  in RAM: no   physical 0
# -> page 2: virtual 0x767e40b0a000  in RAM: yes  physical 0
```

Page 1 chưa được chạm nên chưa có frame. Ba page liền nhau trong địa chỉ ảo, nhưng frame của page 0 và page 2 có thể nằm ở hai chỗ bất kỳ trong RAM. Cột `physical` bằng 0 vì kernel giấu số frame với user thường. Chạy bằng `sudo` thì thấy địa chỉ thật.

### 4.3. Minor fault và major fault

<div align="center">

| Loại | Kernel phải làm gì | Có chờ đĩa không |
|:---|:---|:---|
| Minor fault | Nối tới page đã có trong RAM: zero page, page cache, hay copy một page | Không |
| Major fault | Đọc page từ đĩa: file chưa có trong page cache, hay page đã bị đẩy ra swap | Có |

</div>

Minor fault là chi phí bình thường của mọi chương trình. Major fault thì phải chờ I/O, nên chậm hơn nhiều bậc. Lệnh `ps -o min_flt,maj_flt -p <PID>` in hai bộ đếm này của một process. Major fault tăng đều là dấu hiệu RAM đang thiếu (mục 7).

## 5. Copy-on-write khi `fork`

`fork` không nhân đôi RAM của process. Sau `fork`, kernel copy page table của cha cho con, không copy page. Mọi page ghi được của cả hai bên bị đánh dấu chỉ đọc. Bên nào ghi trước thì gặp page fault, và kernel copy riêng page đó cho bên ghi. Đây là copy-on-write, đã nói ở mục 3.1 của [process.md](../../multithread/process/process.md).

[`code/cow.cpp`](code/cow.cpp) cho cha ghi đầy 64 MiB rồi `fork`. Process con đọc hết 64 MiB, rồi ghi hết:

```bash
g++ -std=c++17 -O0 code/cow.cpp -o /tmp/cow && /tmp/cow
# -> child reads 64 MiB : 0 faults
# -> child writes 64 MiB: 16384 faults
# -> parent still reads : 1
```

Đọc không tốn page fault nào, vì page table đã được copy sẵn. Ghi tốn đúng 16384 fault, mỗi page 4 KiB một lần copy, và cha vẫn đọc giá trị cũ. Vậy chi phí của `fork` nằm ở lượng ghi sau đó, cộng với việc copy page table, chứ không nằm ở lượng RAM process đang dùng.

## 6. RSS, PSS và USS

Vì page dùng chung được, câu hỏi "process này dùng bao nhiêu RAM" có nhiều câu trả lời:

<div align="center">

| Con số | Tính gì | Đọc ở đâu |
|:---|:---|:---|
| RSS | Mọi page đang ở RAM, page dùng chung tính đủ | `VmRSS` trong `/proc/<PID>/status`, cột `RSS` của `ps` |
| PSS | Page dùng chung chia đều cho các process cùng map nó | `Pss` trong `/proc/<PID>/smaps_rollup` |
| USS | Chỉ page riêng của process | `Private_Clean` cộng `Private_Dirty` trong `smaps_rollup` |

</div>

[`code/share.cpp`](code/share.cpp) đọc các con số của mapping chứa code libc trong chính nó:

```bash
g++ -std=c++17 -O0 code/share.cpp -o /tmp/share && /tmp/share
# -> libc code Size:           1620 KiB
# -> libc code Rss:             820 KiB
# -> libc code Pss:               7 KiB
# -> libc code Shared_Clean:    820 KiB
```

820 KiB code libc nằm trong RSS của process. Nhưng gần như mọi process khác cũng map đúng những page đó, nên PSS chỉ tính cho process này 7 KiB. Hai con số này đổi theo số process đang chạy. `Size` 1620 KiB mà `Rss` chỉ 820 KiB cũng là demand paging: phần code libc mà process này chưa chạy tới thì chưa được nối vào page table của nó.

> Cộng RSS của mọi process sẽ ra số lớn hơn RAM đang dùng, vì page dùng chung bị đếm nhiều lần. Muốn cộng thì cộng PSS.

## 7. Reclaim và OOM killer

Kernel lấy lại RAM (reclaim) theo từng loại page:

<div align="center">

| Loại page | Kernel làm gì để lấy lại |
|:---|:---|
| Page cache sạch, tức nội dung file chưa sửa | Bỏ luôn, cần lại thì đọc lại từ file |
| Page cache bẩn, tức file đã sửa | Ghi về file rồi bỏ |
| Anonymous: heap, stack | Chỉ đẩy được ra swap |
| tmpfs và shared memory | Như anonymous, chỉ đẩy được ra swap |

</div>

Không có swap, hoặc swap đã đầy, thì page anonymous và tmpfs không có chỗ để đi. Khi đó kernel gọi OOM killer để kill một process. Trước lúc đó máy thường đã chậm hẳn: kernel liên tục bỏ page cache rồi lại đọc lên, nên major fault tăng vọt. Giới hạn RAM cho cả một nhóm process thì xem [cgroup.md](../../os/linux/cgroup/cgroup.md).

## 8. Paging trên Windows

Phần cứng giống hệt: Windows trên x86-64 dùng cùng định dạng page table và cùng TLB. Khác ở cách kernel quản lý và cách gọi tên:

<div align="center">

| Ý | Linux | Windows |
|:---|:---|:---|
| Page của process đang ở RAM | RSS | Working set |
| Fault không cần đọc đĩa | Minor fault | Soft fault, kể cả lần chạm đầu (demand-zero) |
| Fault phải đọc đĩa | Major fault | Hard fault |
| Nơi đẩy page ra | Swap | Page file |
| Cấp RAM | Lười, cho phép overcommit | Lười, nhưng page đã commit phải có chỗ trong RAM hoặc page file |
| Huge page | THP, hoặc hugetlbfs | Large page qua `MEM_LARGE_PAGES`, cần `SeLockMemoryPrivilege`, luôn nằm trong RAM |

</div>

## 9. Ca thực tế

MDD là MetaDefender Drive. Đường dẫn tính từ gốc repo.

- **MDD, `scripts/drive-scripts/mdd-startup-mount`**: engine của MD Core nằm trong một tmpfs `size=16G`. File trong tmpfs là page RAM mà kernel không bỏ được như page cache, chỉ đẩy ra swap được. Vì vậy engine chiếm bao nhiêu thì RAM bị giữ bấy nhiêu, còn `size=16G` chỉ là trần chứ không phải phần đặt trước.
- **Rowhammer, 2015**: Project Zero lật một bit trong một dòng page table bằng lỗi Rowhammer của DRAM. Process thường vì thế ghi được vào page table của chính nó, rồi đọc ghi được toàn bộ RAM ([Project Zero](https://projectzero.google/2015/03/exploiting-dram-rowhammer-bug-to-gain.html)). Từ Linux 4.0, `pagemap` giấu số frame với user không có `CAP_SYS_ADMIN`, vì biết số frame giúp tấn công dễ hơn ([kernel docs](https://docs.kernel.org/admin-guide/mm/pagemap.html)).
- **Meltdown, 2018**: CPU để code user đọc lén vùng kernel, vốn vẫn được map sẵn trong page table của mọi process. Bản vá PTI (page table isolation) cho mỗi process thêm một bộ page table riêng lúc chạy code user, chỉ map phần kernel tối thiểu ([kernel docs](https://docs.kernel.org/arch/x86/pti.html)).
- **Redis**: Redis lưu dữ liệu xuống đĩa bằng `fork`. Khi THP bật, mỗi lần ghi trong lúc đó copy trọn một huge page, nên gần như toàn bộ bộ nhớ bị copy, gây trễ lớn và tốn RAM. Redis khuyên tắt THP bằng `echo never > /sys/kernel/mm/transparent_hugepage/enabled` ([Redis docs](https://redis.io/docs/latest/operate/oss_and_stack/management/optimization/latency/)).

## 10. Sai lầm thường gặp

- **Nghĩ `malloc` thành công là đã có RAM.** RAM chỉ được cấp khi ghi vào từng page (mục 4.1).
- **Nghĩ đọc vùng nhớ mới cấp sẽ tốn RAM.** Đọc chỉ nối tới zero page (mục 4.1).
- **Coi page fault là lỗi.** Minor fault là chuyện bình thường của mọi chương trình. Chỉ fault ngoài mọi mapping mới thành segfault (mục 4).
- **Cộng RSS của các process để tính RAM đang dùng.** Page dùng chung bị đếm nhiều lần, phải cộng PSS (mục 6).
- **Nghĩ `fork` một process 10 GB tốn thêm 10 GB ngay.** Chỉ page bị ghi sau `fork` mới bị copy (mục 5).
- **Nghĩ huge page lúc nào cũng tốt.** Nó giảm trượt TLB, nhưng copy-on-write và RAM bỏ phí đều tính theo 2 MiB (mục 3.4, ca Redis ở mục 9).
- **Nghĩ file trong tmpfs được đối xử như page cache.** Page cache sạch bỏ được ngay, còn tmpfs chỉ đẩy ra swap được (mục 7).
- **Nghĩ chương trình đọc được địa chỉ vật lý.** `pagemap` trả số frame bằng 0 nếu không có `CAP_SYS_ADMIN` (mục 4.2).

## 11. Tóm tắt nhanh (cheat sheet)

- **Page 4 KiB**: địa chỉ ảo là số page cộng 12 bit offset. Page table đổi số page ảo ra số frame.
- **Mỗi process một page table**: CR3 trỏ tới bảng tầng 4, đổi process là đổi CR3. Chỉ kernel đọc ghi được CR3.
- **x86-64 dùng 4 tầng**, chia địa chỉ 9 + 9 + 9 + 9 + 12 bit. Dòng trống ở tầng trên bỏ qua cả một dải lớn.
- **Bảng được dựng khi chạm tới**, mỗi lần nguyên một bảng 4 KiB. Một bảng tầng 1 phủ 2 MiB, nên dữ liệu rải thưa tốn page table ngang dữ liệu.
- **Bit quyền** trong từng dòng thực thi `r`, `w`, `x` của `/proc/<PID>/maps`. Ghi vào vùng chỉ đọc là SIGSEGV.
- **TLB** đệm các bản dịch: khoảng 2048 bản dịch, phủ 8 MiB với page 4 KiB trên P-core. Huge page 2 MiB giảm trượt TLB: 8.5 ns so với 20-24 ns mỗi lần đọc ngẫu nhiên trên 1 GiB.
- **Demand paging**: `mmap` không tốn RAM. Đọc lần đầu nối tới zero page, ghi lần đầu mới cấp frame.
- **Minor fault** không chờ đĩa, **major fault** phải chờ đĩa. Xem bằng `ps -o min_flt,maj_flt -p <PID>`.
- **`fork`** copy page table, page chỉ bị copy khi có bên ghi.
- **RSS** đếm đủ page dùng chung, **PSS** chia đều, **USS** chỉ đếm page riêng.
- **Hết RAM**: page cache sạch bỏ được, anonymous và tmpfs chỉ ra swap, hết đường thì OOM killer.

## 12. Nguồn tham khảo

- Gustavo Duarte: [How The Kernel Manages Your Memory](https://manybutfinite.com/post/how-the-kernel-manages-your-memory/): mapping trong layout, page table và page RAM liên quan thế nào.
- Kernel docs: [Concepts overview](https://docs.kernel.org/admin-guide/mm/concepts.html) (virtual memory, huge page, page cache, reclaim, OOM killer), [Page Tables](https://docs.kernel.org/mm/page_tables.html) (các tầng page table, page fault).
- Kernel docs: [Examining Process Page Tables](https://docs.kernel.org/admin-guide/mm/pagemap.html) (`pagemap`, vì sao số frame bị giấu), [Transparent Hugepage Support](https://docs.kernel.org/admin-guide/mm/transhuge.html) (các chế độ THP), [Page Table Isolation](https://docs.kernel.org/arch/x86/pti.html).
- Kernel docs: [The /proc Filesystem](https://docs.kernel.org/filesystems/proc.html): các trường `Rss`, `Pss`, `Shared_Clean` của `smaps`.
- OSTEP: [Operating Systems: Three Easy Pieces](https://pages.cs.wisc.edu/~remzi/OSTEP/), chương 18-22 (paging, TLB, page table nhiều tầng, swapping).
- Ulrich Drepper: [Memory part 3: Virtual Memory](https://lwn.net/Articles/253361/): MMU, TLB và chi phí của page walk.
- Project Zero: [Exploiting the DRAM rowhammer bug to gain kernel privileges](https://projectzero.google/2015/03/exploiting-dram-rowhammer-bug-to-gain.html).
- Redis: [Diagnosing latency issues](https://redis.io/docs/latest/operate/oss_and_stack/management/optimization/latency/): `fork`, copy-on-write và THP.
- Microsoft: [Working Set](https://learn.microsoft.com/en-us/windows/win32/memory/working-set) (soft fault, hard fault), [Large-Page Support](https://learn.microsoft.com/en-us/windows/win32/memory/large-page-support), [Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size) (commit limit bằng RAM cộng page file).
