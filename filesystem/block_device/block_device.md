# Block device

> Note này đọc sau [filesystem.md](../filesystem.md), nhất là mục 3 về sector và block. Điều đáng ngạc nhiên nhất: cả cái ổ chỉ là một file. Mở file đó, nhảy tới byte `LBA × 512` rồi đọc ghi như file thường. MBR, partition hay filesystem chỉ là quy ước về nội dung của dãy byte ấy.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, util-linux 2.37.2, GCC 11.4. Lab nằm trong [`code/`](code/). Lab cần root chạy trong container Docker `ubuntu:22.04` với cờ `--privileged`, trên loop device gắn vào file ảnh, nên không đụng tới ổ thật. Code ghi đĩa của DTK và các script dựng image của MDD được chép nguyên văn, cả file, vào [`code/dtk/`](code/dtk/) và [`code/mdd/`](code/mdd/), giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**Block device** là file đặc biệt mà hệ điều hành đưa ra để đọc ghi một ổ đĩa theo vị trí. Byte thứ k của file là byte thứ k của ổ, hoặc của partition.

> Mọi công cụ làm việc bên dưới filesystem, từ `dd`, `parted`, `mkfs` tới DTK, chỉ làm một việc: mở block device, nhảy tới một offset, rồi đọc hay ghi. Ghi thô (raw write) bỏ qua filesystem, nhưng vẫn đi qua cache, driver và controller của ổ.

Ba điều quan trọng nhất:

- **Là gì**: `/dev/sdb` (cả ổ) và `/dev/sdb1` (một partition) trên Linux, `\\.\PhysicalDrive1` và `\\.\E:` trên Windows. Vị trí trên ổ tính bằng LBA. Mỗi LBA là một sector logic, thường 512 byte (mục 2).
- **Để làm gì**: làm những việc không có file nào để mở, như ghi image lên USB, tạo bảng partition, format hay cài bootloader. DTK dùng nó để ghi các chunk của image MDD lên USB (mục 11).
- **Vì sao phải hiểu kỹ**: ổ có luật mà file thường không có. Phải đọc ghi theo nguyên sector (mục 5), không ghi vào vùng đang mount (mục 6), và phải báo hệ điều hành đọc lại bảng partition (mục 7). Sai một luật thì nhẹ là lỗi `EINVAL`, nặng là hỏng dữ liệu.

## 2. Địa chỉ LBA

Ổ đĩa đưa cho hệ điều hành một dãy khối đánh số từ 0. Số thứ tự đó là địa chỉ khối logic (Logical Block Address, LBA), và mỗi khối là một sector logic. Từ LBA ra byte offset chỉ cần một phép nhân:

$$
\text{offset} = \text{LBA} \times \text{logical sector size}
$$

Với sector 512 byte, sector 24000512 bắt đầu ở byte 12288262144. Đó là đầu partition 2 của USB MDD.

### 2.1. Partition device

Hình dưới cho thấy partition device chỉ là một cửa sổ trên dãy sector của cả ổ. Byte 0 của `/dev/sdb2` là sector đầu tiên của p2, tức sector 24000512 của `/dev/sdb`.

<p align="center">
  <img src="images/lba_window.svg" alt="Dãy sector của USB MDD với MBR, p1 NTFS, p2 FAT32, p3 ext4; /dev/sdb phủ cả ổ, /dev/sdb2 chỉ phủ p2 và bắt đầu ở sector 24000512">
</p>

Kernel dựng cửa sổ này từ bảng partition. Lab [`code/disk/`](code/disk/) gắn một file 57 GiB mang bảng partition của USB MDD vào loop device, rồi đọc vị trí từng partition trong sysfs:

```bash
code/disk/run.sh
# -> == partitions, as the kernel sees them (sysfs, 512-byte units)
# ->   loop29p1   start=32768      size=23967744
# ->   loop29p2   start=24000512   size=1998848
# ->   loop29p3   start=25999360   size=93538304
# -> == write 512 bytes at offset 0 of loop29p2, then read sector 24000512 of loop29
# ->   written through loop29p2
```

Lab ghi 512 byte vào offset 0 của `loop29p2`, rồi đọc sector 24000512 của `loop29` và thấy đúng dữ liệu đó. Hai file thiết bị cùng trỏ vào một chỗ trên ổ. Vì vậy số sector tính trên cả ổ phải trừ đi `start` trước khi dùng với partition device.

### 2.2. Sector logic và sector vật lý

Ổ có hai cỡ sector. Sector logic (logical sector) là đơn vị đánh địa chỉ, LBA đếm theo nó. Sector vật lý (physical sector) là đơn vị mà ổ ghi trong một lần. Ổ 512e có sector logic 512 byte và sector vật lý 4096 byte. Ghi một sector logic lẻ trên ổ đó vẫn đúng, chỉ chậm hơn, vì ổ phải tự đọc, sửa rồi ghi lại cả sector vật lý. Ổ 4Kn có cả hai cỡ bằng 4096 byte.

Lab gắn cùng một file 57 GiB vào hai loop device, một cái sector logic 512 byte, một cái 4096 byte:

<div align="center">

| Thuộc tính | Sector 512 | Sector 4096 |
|:---|---:|---:|
| `queue/logical_block_size` | 512 | 4096 |
| `queue/physical_block_size` | 512 | 4096 |
| `size` trong sysfs | 119537664 | 119537664 |
| `blockdev --getsz` | 119537664 | 119537664 |
| `blockdev --getsize64` | 61203283968 | 61203283968 |

</div>

`size` trong sysfs và `blockdev --getsz` luôn đếm theo đơn vị 512 byte, kể cả khi sector logic là 4096. Cỡ sector thật nằm ở `queue/logical_block_size`, hay `blockdev --getss`.

Cỡ sector logic quyết định nghĩa của mọi LBA trên ổ, kể cả LBA ghi trong bảng partition. Lab đọc lại bảng partition của image MDD trên loop device sector 4096:

```bash
code/disk/run.sh
# -> partitions after blockdev --rereadpt:
# ->   loop30p1   start=262144     size=119275520
# -> kernel log:
# ->   loop30: p1 size 191741952 extends beyond EOD, truncated
# ->   loop30: p2 start 192004096 is beyond EOD, truncated
# ->   loop30: p3 start 207994880 is beyond EOD, truncated
```

Vẫn là các byte đó, nhưng LBA 32768 giờ nằm ở byte 128 MiB thay vì 16 MiB. p1 bị cắt ở cuối ổ, còn p2 và p3 nằm ngoài ổ nên biến mất. Image MDD ghi LBA theo sector 512 byte (`sfdisk.json` có `"sectorsize": 512`), và DTK cũng tính offset bằng phép nhân với 512 ([`DDFlash.cpp`, dòng 514](code/dtk/DDFlash.cpp#L514)). Cả hai chỉ đúng trên ổ có sector logic 512 byte.

## 3. File thiết bị

Trên Linux, block device là file loại `b` trong `/dev`. Mỗi file mang một cặp số major và minor, kernel dùng cặp số này để tìm driver:

```bash
code/disk/run.sh
# -> == device file
# ->   brw-rw---- root disk 7, 29 /dev/loop29
```

Chữ `b` ở đầu là block device. Major 7 là driver loop, minor 29 là loop thứ 29. Chủ file là `root`, nhóm `disk`, quyền `rw-rw----`. Vậy chỉ root và thành viên nhóm `disk` mở được ổ, vì ổ chứa dữ liệu của mọi user.

Tên partition nối số thứ tự vào tên ổ: `sdb1`, `sdb2`. Nếu tên ổ đã tận cùng bằng chữ số, như `loop29` hay `nvme0n1`, thì chèn thêm chữ `p`: `loop29p1`, `nvme0n1p1`. `make_disk.sh` của MDD tính chữ `p` này trước khi format từng partition ([dòng 191-195](code/mdd/scripts/make_disk.sh#L191-L195)).

Trên Windows, cả ổ là `\\.\PhysicalDriveN`, với N là số thứ tự ổ trong Disk Management. Một volume là `\\.\E:`. DTK mở ổ với tiền tố `\\?\`, như `\\?\PhysicalDrive1`.

<div align="center">

| Việc | Linux | Windows |
|:---|:---|:---|
| Cả ổ | `/dev/sdb` | `\\.\PhysicalDrive1` |
| Một partition hay volume | `/dev/sdb1` | `\\.\E:` |
| Quyền cần có | root hoặc nhóm `disk` | Administrator |
| Liệt kê ổ | `lsblk` | `Get-Disk`, `diskpart` |

</div>

## 4. Đọc ghi thô

Đọc ghi thô (raw I/O) dùng đúng các lời gọi của file thường. Chỉ khác ở chỗ file ở đây là cả cái ổ:

<div align="center">

| Bước | Linux | Windows |
|:---|:---|:---|
| Mở ổ | `open` | `CreateFile` |
| Nhảy tới sector N | `lseek` tới byte `N * 512` | `SetFilePointerEx` |
| Đọc, ghi | `read`, `write` | `ReadFile`, `WriteFile` |
| Đẩy dữ liệu xuống ổ | `fsync` | `FlushFileBuffers` |

</div>

`pread` và `pwrite` gộp bước nhảy với bước đọc ghi vào một lời gọi. `dd` chỉ bọc các lời gọi này. Lab [`code/dd_trace/`](code/dd_trace/) chạy `strace` khi `dd` ghi một chunk 512 byte vào sector 24000512 của file ảnh:

```bash
code/dd_trace/run.sh
# -> openat(AT_FDCWD, "disk.img", O_RDWR|O_CREAT, 0666) = 3
# -> dup2(3, 1)                              = 1
# -> lseek(1, 12288262144, SEEK_CUR)         = 12288262144
# -> read(0, "chunk 24000512\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"..., 512) = 512
# -> write(1, "chunk 24000512\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"..., 512) = 512
```

`seek=24000512` thành `lseek` tới byte 12288262144, đúng bằng 24000512 nhân 512. Thay `disk.img` bằng `/dev/sdb` thì các lời gọi y hệt, chỉ cần thêm quyền root.

DTK làm đúng các bước đó trên Windows ([`USBUtils.cpp`, dòng 431-432](code/dtk/USBUtils.cpp#L431-L432), [`DDFlash.cpp`, dòng 504-541](code/dtk/DDFlash.cpp#L504-L541)):

```cpp
auto h = CreateFile(string_cast<wstring>(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL | (buffered ? 0 : FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH), NULL);

seek *= 512; //blocks to bytes
SetFilePointer(_physical_drive_handle, seek, FILE_BEGIN);
if (!WriteFile(_physical_drive_handle, writeBuffer, static_cast<DWORD>(count), &written, nullptr) || written != count)
```

Tên mỗi chunk là số sector bắt đầu của nó, nên `seek *= 512` đổi thẳng tên file thành byte offset. `SetFilePointer` ở đây là hàm riêng của DTK, bên trong gọi `SetFilePointerEx` ([dòng 605-613](code/dtk/DDFlash.cpp#L605-L613)).

Trên Linux, ghi qua block device mặc định đi qua page cache. `write` trả về khi dữ liệu mới nằm trong RAM, chưa chắc đã xuống ổ. Rút USB lúc đó là mất dữ liệu. Vì vậy lệnh ghi image thường kèm `conv=fsync` hay `oflag=direct`, hoặc chạy `sync` sau cùng. DTK gọi `FlushFileBuffers` trước và sau khi ghi chunk 0 ([dòng 472-482](code/dtk/DDFlash.cpp#L472-L482)).

## 5. Căn chỉnh theo sector

Ổ chỉ đọc ghi được nguyên sector. Hệ điều hành xử lý chuyện này theo hai cách:

- **Linux qua page cache**: offset và độ dài nào cũng được. Kernel đọc khối chứa vùng cần ghi vào RAM, sửa ở đó, rồi ghi lại cả khối.
- **Linux với `O_DIRECT`, và Windows trên handle của cả ổ**: offset và độ dài phải là bội số của sector logic. Sai thì `read` và `write` của Linux trả `EINVAL`. Trên Windows, driver ổ đĩa kiểm tra điều này cho mọi lệnh đọc ghi ([code mẫu `disk.c` của Microsoft](https://github.com/microsoft/Windows-driver-samples/blob/2dc3fd3a0cc84a2933f2194e7ec0871584979071/storage/class/disk/src/disk.c#L568-L584)), kể cả khi handle không mở với `FILE_FLAG_NO_BUFFERING`. `ReadFile` và `WriteFile` khi đó trả lỗi 87 (`ERROR_INVALID_PARAMETER`).

Lab [`code/align/`](code/align/) đọc cùng một file ảnh qua hai loop device, sector logic 512 và 4096 byte:

<div align="center">

| Offset | Độ dài | Địa chỉ buffer | `O_DIRECT`, sector 512 | `O_DIRECT`, sector 4096 | Qua page cache |
|---:|---:|:---|:---:|:---:|:---:|
| 0 | 512 | căn 4096 | ok | `EINVAL` | ok |
| 512 | 512 | căn 4096 | ok | `EINVAL` | ok |
| 4096 | 4096 | căn 4096 | ok | ok | ok |
| 100 | 512 | căn 4096 | `EINVAL` | `EINVAL` | ok |
| 0 | 100 | căn 4096 | `EINVAL` | `EINVAL` | ok |
| 0 | 512 | lệch 1 byte | `EINVAL` | `EINVAL` | ok |
| 0 | 4096 | lệch 512 byte | ok | ok | ok |

</div>

Có hai điều rút ra. Thứ nhất, bội số của 512 chưa đủ trên ổ sector 4096. Thứ hai, địa chỉ buffer chỉ cần căn theo yêu cầu DMA của thiết bị, không phải theo cỡ sector. Cả hai loop device đều báo `queue/dma_alignment` là 511, tức địa chỉ buffer phải là bội số của 512. Từ Linux 6.1, `statx` với cờ `STATX_DIOALIGN` báo cả hai yêu cầu cho từng block device. Cấp phát buffer bằng `aligned_alloc(4096, ...)` thì đúng cho mọi dòng trong bảng.

Muốn sửa vài byte trên ổ, như một entry 16 byte trong bảng partition, thì đọc cả sector, sửa trong bộ nhớ, rồi ghi lại cả sector. Image MDD tránh được chuyện này từ đầu. Mỗi chunk dài một số nguyên sector, vì `mdd WriteImageWithHoles` cắt image theo sector (mục 8.2 của [sparse_file.md](../sparse_file/sparse_file.md)). DTK ghi mỗi lần tối đa 10 MiB ([`DDFlash.h`, dòng 83](code/dtk/DDFlash.h#L83)), nên lần ghi nào cũng là bội số của 512.

## 6. Ổ đang được mount

Filesystem đang mount giữ cache riêng của nó: dữ liệu file, inode, bitmap. Ghi thô vào ổ thì cache đó không biết. Filesystem vẫn đọc bản cũ trong RAM, và có thể ghi metadata cũ đè lên thay đổi vừa ghi. Lab [`code/mounted/`](code/mounted/) mount một ext4 qua loop device, ghi chữ `A` vào một file, rồi ghi chữ `B` đè lên đúng block đó qua `/dev/loop29`:

```bash
code/mounted/run.sh
# -> == /mnt/demo/file holds 4096 x 'A', in filesystem block 2065 (byte 8458240 of /dev/loop29)
# -> == open /dev/loop29 while it is mounted
# ->   open(O_RDWR) -> ok
# ->   open(O_RDWR | O_EXCL) -> Device or resource busy
# -> == overwrite that block with 'B' through /dev/loop29 (O_DIRECT, bypasses the page cache)
# ->   read through the mounted filesystem: AAAAAAAA
# ->   after umount and mount again:        BBBBBBBB
```

Sau khi ghi thô, filesystem vẫn đọc ra `A`. Chỉ khi mount lại nó mới thấy `B`. Nếu vùng bị ghi là metadata thay vì dữ liệu, độ lệch này làm hỏng filesystem.

Hai hệ điều hành xử lý chuyện này khác nhau:

- **Linux không chặn.** Kernel 6.8 mặc định bật `CONFIG_BLK_DEV_WRITE_MOUNTED`, nên root vẫn mở được ổ đang mount để ghi. Muốn chặn thì boot với tham số `bdev_allow_write_mounted=0`. Cờ `O_EXCL` là cách hỏi có ai đang giữ ổ hay không. Filesystem đang mount giữ ổ độc quyền, nên `open` với `O_EXCL` trả `EBUSY`.
- **Windows chặn.** Từ Windows Vista, ghi qua handle của cả ổ vào vùng thuộc một volume đang mount sẽ thất bại ([`WriteFile`](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)). Chỉ ghi được trong ba trường hợp: vùng đó không thuộc volume nào, volume đã bị khoá (`FSCTL_LOCK_VOLUME`) hay đã dismount (`FSCTL_DISMOUNT_VOLUME`), hoặc volume không mang filesystem nào ngoài RAW.

Script dựng image của MDD umount mọi partition của ổ trước khi làm gì khác ([`make_disk.sh`, dòng 113-114](code/mdd/scripts/make_disk.sh#L113-L114)). DTK đi xa hơn: xoá hết partition để ổ không còn volume nào (mục 11.1).

## 7. Bảng partition trong bộ nhớ

Kernel đọc bảng partition khi ổ xuất hiện, rồi giữ một bản trong bộ nhớ. Partition device được dựng từ bản đó, không phải từ sector 0 trên ổ. Vì vậy ghi thô vào sector 0 không làm bản này đổi theo:

```bash
code/disk/run.sh
# -> == zero sector 0 (the MBR) with a raw write
# ->   sysfs right after the write:
# ->   loop29p1   start=32768      size=23967744
# ->   loop29p2   start=24000512   size=1998848
# ->   loop29p3   start=25999360   size=93538304
# ->   after blockdev --rereadpt:
# ->   (no partitions)
# -> == blockdev --rereadpt while loop29p2 is open
# ->   blockdev: ioctl error on BLKRRPART: Device or resource busy
# ->   loop29p2 closed: blockdev --rereadpt succeeds
```

Sector 0 đã toàn số 0, nhưng kernel vẫn thấy ba partition. Phải gọi `blockdev --rereadpt`, tức ioctl `BLKRRPART`, kernel mới đọc lại và xoá chúng. Lệnh này dựng lại cả bảng, nên trả `EBUSY` khi còn partition nào đang mở hay đang mount. Ngay sau khi partition xuất hiện, udev trên máy cũng mở chúng ra để dò, nên lab phải thử lại vài lần.

`partx` và `partprobe` đi đường khác. Chúng báo cho kernel từng partition một qua ioctl `BLKPG`: thêm, xoá hay đổi kích thước. Cách này chạy được cả khi `BLKRRPART` không dùng được, như trên loop device gắn không có `--partscan`:

```bash
code/disk/run.sh
# -> == a loop device attached without --partscan, like /dev/loop240 in gen_dd.sh
# ->   (no partitions)
# ->   blockdev: ioctl error on BLKRRPART: Invalid argument
# ->   after partx --add (ioctl BLKPG, one partition at a time):
# ->   loop31p1   start=32768      size=23967744
# ->   loop31p2   start=24000512   size=1998848
# ->   loop31p3   start=25999360   size=93538304
```

Windows cũng giữ bảng partition trong bộ nhớ, ở partition manager. Sau khi ghi thô sector 0, phải gửi `IOCTL_DISK_UPDATE_PROPERTIES` để Windows đọc lại (mục 11.2). Cách còn lại là dùng công cụ biết cả hai bản: `IOCTL_DISK_SET_DRIVE_LAYOUT_EX` trên Windows, `parted` hay `sfdisk` trên Linux. Chúng ghi bảng xuống ổ rồi tự cập nhật bản trong bộ nhớ. Cấu trúc của chính bảng partition nằm ở [partition.md](../partition/partition.md).

## 8. Loop device

Loop device biến một file thường thành block device. Nhờ đó các công cụ dành cho ổ thật, như `parted`, `mkfs` hay `grub-install`, chạy được trên một file:

```bash
losetup --find --show --partscan disk.img          # prints /dev/loopN, creates loopNp1, loopNp2...
losetup --find --show --sector-size 4096 disk.img  # fake a disk with 4096-byte logical sectors
losetup --detach /dev/loopN
```

- **`--partscan`** bật cờ quét partition cho loop device đó. Không có cờ này thì `BLKRRPART` trả `EINVAL`, nhưng `partx` và `partprobe` vẫn thêm được partition qua `BLKPG` (mục 7).
- **`--sector-size`** đặt cỡ sector logic. Lab ở mục 2.2 dùng nó để giả một ổ 4Kn. Với util-linux 2.37, bảng partition quét lúc gắn vẫn đọc LBA theo 512 byte, dù `losetup(8)` nói chỉ cần dùng `--sector-size` cùng `--partscan`. Vì vậy lab phải gọi `blockdev --rereadpt` thêm một lần.
- **Loop device là tài nguyên chung của kernel.** Gắn trong container `--privileged` thì máy host cũng thấy nó. Phải tháo bằng `losetup --detach` khi xong, kể cả khi script lỗi giữa chừng. Các lab của note này tháo trong `trap ... EXIT`.

## 9. Tầng dưới block device

Block device chưa phải tầng cuối. Hình dưới là đường đi của một lệnh ghi, từ ứng dụng tới chip nhớ trong USB.

<p align="center">
  <img src="images/storage_stack.svg" alt="Hai đường ghi: ghi file đi qua filesystem, ghi thô đi thẳng vào block device; cả hai cùng đi qua kernel, driver, lệnh SCSI qua cáp USB, controller với FTL và chip NAND">
</p>

Driver đổi mỗi request thành lệnh của thiết bị. Với USB, đó là lệnh SCSI như `WRITE(10)`, mang LBA và số block, gói trong giao thức USB Mass Storage (Bulk-Only Transport hoặc UAS). `WRITE(10)` chỉ có 32 bit cho LBA, nên ổ lớn hơn 2 TiB với sector 512 byte phải dùng `WRITE(16)`, có 64 bit cho LBA. Controller trong USB nhận LBA rồi tự chọn trang NAND để ghi, qua lớp dịch địa chỉ FTL (Flash Translation Layer). Lớp này rải đều số lần ghi lên các ô nhớ. Vì vậy sector 24000512 là một địa chỉ, không phải một chỗ cố định trên chip. Ghi thô chỉ bỏ qua tầng filesystem, mọi tầng bên dưới vẫn chạy.

## 10. Ứng dụng trên Linux (gen_dd.sh)

### 10.1. Dựng USB ảo trên máy build

**Bài toán.** Image MDD là ảnh của cả một USB: bảng partition, NTFS, FAT32, ext4 và GRUB. Máy build trên TeamCity không có USB. Script phải tạo ra đúng các byte đó trong một file.

**Cách làm.**

- **Ổ ảo.** `gen_dd.sh` tạo một file 57 GiB rồi gắn vào `/dev/loop240` ([dòng 24-29](code/mdd/scripts/gen_dd.sh#L24-L29)). File này là sparse file, gần như không tốn chỗ trên đĩa (mục 8.1 của [sparse_file.md](../sparse_file/sparse_file.md)). Từ đây `make_disk.sh` coi `/dev/loop240` như một USB thật ([dòng 34](code/mdd/scripts/gen_dd.sh#L34)).
- **Làm việc như trên ổ thật.** `make_disk.sh` umount mọi thứ trên ổ, lấy kích thước bằng `blockdev --getsize64`, rồi ghi số 0 lên 16 MiB đầu ổ bằng `dd` ([dòng 113-120](code/mdd/scripts/make_disk.sh#L113-L120), [dòng 146](code/mdd/scripts/make_disk.sh#L146)). Sau đó `parted` và `fdisk` ghi bảng partition, `mkfs` format từng partition. Cuối cùng script `sync` và umount ([dòng 333-339](code/mdd/scripts/make_disk.sh#L333-L339)).
- **Container có quyền root.** `losetup` cần root, còn node `loop240p1`, `loop240p2`, `loop240p3` do kernel tạo ra sau khi container đã chạy. Vì vậy CI chạy container với `--privileged -v /dev:/dev` ([`docker_make_creator.sh`, dòng 34](code/mdd/scripts/Helper/docker_make_creator.sh#L34)). Các lab của note này dùng đúng hai cờ đó.
- **Hai đường vào cùng dãy byte.** Dựng xong, `gen_dd.sh` cắt chunk từ chính file ảnh ([dòng 47](code/mdd/scripts/gen_dd.sh#L47)), vì loop device không có bản đồ hole (mục 3.1 của [sparse_file.md](../sparse_file/sparse_file.md)). Còn bảng partition thì nó đọc qua `/dev/loop240` bằng `sfdisk -J` ([dòng 50](code/mdd/scripts/gen_dd.sh#L50)). Đọc file là đúng vì `make_disk.sh` đã `sync` và umount, nên mọi thứ ghi qua loop device đã xuống file.

### 10.2. Chờ partition xuất hiện

**Bài toán.** Ngay sau khi ghi bảng partition, `make_disk.sh` phải format `loop240p1`, `loop240p2` và `loop240p3`. Nhưng kernel vẫn giữ bảng cũ trong bộ nhớ (mục 7), nên các node đó chưa có.

**Cách làm.** Script gọi `partprobe` để báo bảng mới cho kernel ([dòng 188-189](code/mdd/scripts/make_disk.sh#L188-L189)). `/dev/loop240` được gắn không có `--partscan`, nên ở đây chỉ `BLKPG` dùng được, còn `blockdev --rereadpt` sẽ trả `EINVAL` như lab ở mục 7. Sau đó script chờ từng node xuất hiện, tối đa 60 giây mỗi node, bằng hàm `wait_block_dev` ([dòng 66-75](code/mdd/scripts/make_disk.sh#L66-L75), [dòng 197-216](code/mdd/scripts/make_disk.sh#L197-L216)). Comment ở đó ghi rõ lý do: `partprobe` không chờ node được tạo xong, và node có lúc biến mất rồi hiện lại.

## 11. Ứng dụng trên Windows (DTK)

### 11.1. Ghi image lên USB

**Bài toán.** USB vừa cắm vào là Windows mount ngay các volume trên đó. DTK cần ghi các chunk của image vào đúng sector, trong khi Windows chặn ghi vào vùng của volume đang mount (mục 6).

**Cách làm.** `WriteImageToPhysical` làm cho USB không còn volume nào trước khi ghi ([`DDFlash.cpp`, dòng 287-426](code/dtk/DDFlash.cpp#L287-L426)):

<div align="center">

| Bước | Việc | Code |
|---:|:---|:---|
| 1 | Gỡ mọi ký tự ổ của USB | [`RemoveDriveLetters`](code/dtk/USBUtils.cpp#L516-L555) |
| 2 | Xoá mọi partition qua VDS (Virtual Disk Service) | [`ProcessPartitions`](code/dtk/USBUtils.cpp#L88-L212) |
| 3 | Mở `\\?\PhysicalDriveN`, đọc thử sector 0 | [dòng 380-391](code/dtk/DDFlash.cpp#L380-L391) |
| 4 | Ghi 512 KiB số 0 lên đầu ổ | [dòng 393-394](code/dtk/DDFlash.cpp#L393-L394) |
| 5 | Ghi mọi chunk trừ chunk 0, mỗi chunk ở byte `tên × 512` | [`RunWriter`](code/dtk/DDFlash.cpp#L463-L472) |
| 6 | Ghi chunk 0, chứa MBR, sau cùng | [dòng 474-482](code/dtk/DDFlash.cpp#L474-L482) |
| 7 | Báo Windows đọc lại bảng partition, đổi disk signature | [dòng 484-501](code/dtk/DDFlash.cpp#L484-L501) |
| 8 | Đọc lại layout, kiểm tra đã có partition | [`IsWrittingSuccessful`](code/dtk/DDFlash.cpp#L428-L448) |

</div>

Với USB lớn hơn 110 GiB, giữa bước 7 và bước 8 DTK còn dời p2 và p3 để nới NTFS ([dòng 396](code/dtk/DDFlash.cpp#L396)). Phần này nằm ở mục 8.2 của [disk_image.md](../disk_image/disk_image.md).

Thứ tự của bước 5 và 6 là chỗ then chốt. Khi chưa có MBR, ổ không có partition nào, nên cũng không có volume nào để Windows mount hay chặn. Ghi MBR trước thì Windows có thể nhận ra partition, mount volume, rồi chặn các chunk ghi sau. Comment ở [dòng 474](code/dtk/DDFlash.cpp#L474) nói đúng điều đó. Bước 4 xoá MBR cũ cùng vùng đầu ổ, nên trong lúc ghi ổ không còn bảng partition nào.

Nếu lần ghi đầu thất bại, DTK thử lại một lần, và lần này xoá partition bằng `diskpart clean` ([`USBUtils.cpp`, dòng 227-238](code/dtk/USBUtils.cpp#L227-L238)). Script `clean-usb.ps1` từ chối disk 0, thường là ổ hệ thống ([dòng 5](code/dtk/scripts/clean-usb.ps1#L5)). Bước 7 đổi disk signature thành một số ngẫu nhiên. Nếu không, mọi USB ghi từ cùng một image có chung signature, và Windows chỉ để một ổ online ([dòng 498-501](code/dtk/DDFlash.cpp#L498-L501)).

### 11.2. Đồng bộ bảng partition

**Bài toán.** Chunk 0 đi qua handle thô, nên partition manager của Windows vẫn giữ bảng cũ trong bộ nhớ. Bảng đó rỗng, vì DTK vừa xoá hết partition. Bước kế tiếp, `SetDiskSignature`, đọc cả layout, đổi signature rồi ghi lại cả layout. Nếu nó đọc phải bảng rỗng trong bộ nhớ, nó sẽ ghi bảng rỗng đè lên MBR vừa ghi.

**Cách làm.** DTK gửi `IOCTL_DISK_UPDATE_PROPERTIES` ngay sau chunk 0, để Windows đọc lại sector 0 ([dòng 484-496](code/dtk/DDFlash.cpp#L484-L496)). `SetDiskSignature` còn tự kiểm thêm: thấy layout không có partition nào thì bỏ qua, không ghi gì ([dòng 588-591](code/dtk/DDFlash.cpp#L588-L591)). Đây là bài học của mục 7, ở phía Windows: sau khi ghi thô bảng partition, bản trong bộ nhớ phải được đọc lại trước khi có ai dùng tới nó.

## 12. Sai lầm thường gặp

- **Ghi nhầm ổ.** `dd of=/dev/sda` thay vì `/dev/sdb` không có đường lui. Xem `lsblk -o NAME,SIZE,MODEL,SERIAL,TRAN` ngay trước khi ghi. DTK tìm USB theo serial và dò lại số `PhysicalDriveN` trước mỗi lần mở, vì số này đổi khi Windows enumerate lại USB ([`DDFlash.cpp`, dòng 303-325](code/dtk/DDFlash.cpp#L303-L325)).
- **Dùng số sector của cả ổ cho partition device.** Byte 0 của `/dev/sdb2` là sector `start` của `/dev/sdb` (mục 2.1).
- **Coi `size` trong sysfs là số sector logic.** Nó luôn đếm theo đơn vị 512 byte (mục 2.2).
- **Giả định sector luôn là 512 byte.** Trên ổ sector 4096, cùng một bảng partition trỏ tới chỗ khác (mục 2.2).
- **Đọc ghi lẻ sector với `O_DIRECT` hay trên Windows.** Linux trả `EINVAL`, Windows trả lỗi 87 (mục 5).
- **Rút USB khi chưa flush.** `dd` hay `write` có thể trả về khi dữ liệu còn trong page cache (mục 4).
- **Ghi thô vào ổ đang mount.** Filesystem không thấy thay đổi và có thể ghi đè lên nó (mục 6).
- **Sửa sector 0 rồi dùng ngay partition device.** Kernel còn giữ bảng cũ cho tới khi `BLKRRPART` hay `BLKPG` chạy (mục 7).

## 13. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Linux | Windows |
|:---|:---|:---|
| Xem ổ và cỡ sector | `lsblk -o NAME,SIZE,LOG-SEC,PHY-SEC` | `Get-Disk`, `fsutil fsinfo sectorinfo E:` |
| Đọc sector N | `dd if=/dev/sdb bs=512 skip=N count=1` | `SetFilePointerEx`, `ReadFile` |
| Ghi sector N | `dd of=/dev/sdb bs=512 seek=N conv=fsync` | `SetFilePointerEx`, `WriteFile`, `FlushFileBuffers` |
| Đọc lại bảng partition | `blockdev --rereadpt`, `partprobe`, `partx` | `IOCTL_DISK_UPDATE_PROPERTIES` |
| Gắn file làm ổ | `losetup --find --show --partscan` | `Mount-DiskImage` (VHD, ISO) |
| Ổ đang mount | ghi được, `O_EXCL` trả `EBUSY` | bị chặn, trừ khi khoá hay dismount volume |

</div>

- **Địa chỉ**: byte offset bằng LBA nhân cỡ sector logic. Partition device bắt đầu ở sector `start` của cả ổ.
- **Căn chỉnh**: với `O_DIRECT` và trên Windows, offset và độ dài là bội số của sector logic, buffer căn 4096.
- **Bảng partition**: kernel và Windows giữ bản trong bộ nhớ. Ghi thô sector 0 xong thì phải báo đọc lại.
- **DTK**: xoá partition, ghi 512 KiB số 0, ghi chunk theo `tên × 512`, chunk 0 sau cùng, rồi `IOCTL_DISK_UPDATE_PROPERTIES`.

## 14. Nguồn tham khảo

- Linux man-pages: [`open(2)`](https://man7.org/linux/man-pages/man2/open.2.html) (`O_DIRECT`, `O_EXCL` trên block device), [`read(2)`](https://man7.org/linux/man-pages/man2/read.2.html) (`EINVAL` khi không căn), [`statx(2)`](https://man7.org/linux/man-pages/man2/statx.2.html) (`STATX_DIOALIGN`), [`losetup(8)`](https://man7.org/linux/man-pages/man8/losetup.8.html), [`loop(4)`](https://man7.org/linux/man-pages/man4/loop.4.html), [`blockdev(8)`](https://man7.org/linux/man-pages/man8/blockdev.8.html), [`partx(8)`](https://man7.org/linux/man-pages/man8/partx.8.html).
- parted 3.4: [`partprobe(8)`](https://manpages.ubuntu.com/manpages/jammy/man8/partprobe.8.html), và [`_disk_sync_part_table`](https://sources.debian.org/src/parted/3.4-1/libparted/arch/linux.c/#L3072) trong `libparted/arch/linux.c`, nơi `partprobe` báo từng partition qua `BLKPG`.
- Linux kernel v6.8: [`sysfs-block`](https://github.com/torvalds/linux/blob/v6.8/Documentation/ABI/stable/sysfs-block#L365-L370) (`logical_block_size`, `physical_block_size`, `dma_alignment`), [`blk_types.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/blk_types.h#L23-L28) (`size` và `start` đếm theo sector 512 byte), [`fops.c`](https://github.com/torvalds/linux/blob/v6.8/block/fops.c#L37-L57) (`O_DIRECT` không căn trả `EINVAL`), [`genhd.c`](https://github.com/torvalds/linux/blob/v6.8/block/genhd.c#L343-L366) (`BLKRRPART` trả `EBUSY` khi có partition đang mở), [`Kconfig`](https://github.com/torvalds/linux/blob/v6.8/block/Kconfig#L81-L99) (`BLK_DEV_WRITE_MOUNTED`), [`bdev.c`](https://github.com/torvalds/linux/blob/v6.8/block/bdev.c#L1141-L1148) (tham số boot `bdev_allow_write_mounted`).
- Microsoft Learn: [`CreateFileW`, mục Physical Disks and Volumes](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew#physical-disks-and-volumes) (đường dẫn, quyền Administrator), [`WriteFile`](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile) (luật ghi vào volume đang mount, từ Vista), [`IOCTL_DISK_UPDATE_PROPERTIES`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-ioctl_disk_update_properties), [`IOCTL_DISK_SET_DRIVE_LAYOUT_EX`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-ioctl_disk_set_drive_layout_ex), [`FSCTL_LOCK_VOLUME`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_lock_volume), [`FSCTL_DISMOUNT_VOLUME`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_dismount_volume), [Advanced format (4K) disk compatibility](https://learn.microsoft.com/en-us/windows/win32/w8cookbook/advanced-format--4k--disk-compatibility-update) (512e, 4Kn).
- Windows-driver-samples, disk class driver: [`DiskReadWriteVerification`](https://github.com/microsoft/Windows-driver-samples/blob/2dc3fd3a0cc84a2933f2194e7ec0871584979071/storage/class/disk/src/disk.c#L568-L584), nơi offset và độ dài không là bội số sector bị trả `STATUS_INVALID_PARAMETER`. Đây là mã nguồn mẫu, có thể khác `disk.sys` đi kèm Windows.
- USB-IF: [Mass Storage Class Bulk-Only Transport 1.0](https://www.usb.org/sites/default/files/usbmassbulk_10.pdf), [Mass Storage Specification Overview 1.4](https://www.usb.org/sites/default/files/Mass_Storage_Specification_Overview_v1.4_2-19-2010.pdf) (SCSI transparent command set, UAS). Seagate: [SCSI Commands Reference Manual, Rev. L](https://www.seagate.com/files/staticfiles/support/docs/manual/Interface%20manuals/100293068L.pdf) (`READ(10)`, `WRITE(10)`, `WRITE(16)`).
- MDD, umbrella repo commit `676c9979`: `scripts/gen_dd.sh`, `scripts/make_disk.sh`, `scripts/Helper/docker_make_creator.sh`. DTK commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/DDFlash.cpp`, `DDFlash.h`, `USBUtils.cpp`, `USBUtils.h`, `scripts/clean-usb.ps1`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/).
