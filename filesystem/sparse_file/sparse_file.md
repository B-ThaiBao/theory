# Sparse file

> Note này đọc sau [block_device.md](../block_device/block_device.md), nhất là mục 8 về loop device và mục 10.1 về USB ảo 57 GiB. Điều đáng ngạc nhiên nhất: hole không nằm trong byte của file mà nằm trong bảng cấp phát của filesystem. Cùng một image MDD, cắt bằng cùng một lệnh `mdd`, ra chunk `24000504` trên ext4 nhưng `24000256` trên ZFS. Đọc qua `/dev/loopN` thì cùng các byte đó không có bản đồ hole nào cả.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, GCC 11.4, coreutils 8.32, util-linux 2.37.2, e2fsprogs 1.46.5, GNU tar 1.34, rsync 3.2.7, pigz 2.6, OpenZFS 2.2.2 với `compression=lz4` và `recordsize=128K`. Lab nằm trong [`code/`](code/) và dùng chung chương trình [`holes.cpp`](code/holes.cpp) để in bản đồ data và hole. Lab cần root chạy trong container Docker `ubuntu:22.04`. Lab gọi `mdd` dùng binary đã build sẵn, truyền qua biến `MDD`. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

**Sparse file** (file thưa) là file có những khoảng chưa từng được ghi. Các khoảng đó gọi là hole: chúng không chiếm block nào trên đĩa, nhưng đọc ra toàn số 0.

> Kích thước của file và chỗ nó chiếm trên đĩa là hai con số khác nhau. Hole nằm trong bảng cấp phát của filesystem chứ không nằm trong dữ liệu. Vì vậy cùng một file có bản đồ data và hole khác nhau trên ext4, tmpfs hay ZFS.

Ba điều quan trọng nhất:

- **Là gì**: một file mà một phần nội dung chỉ là lời hứa "chỗ này toàn số 0". Filesystem không cấp block cho phần đó cho tới khi có ai ghi vào (mục 2).
- **Để làm gì**: tạo file rất lớn mà gần như không tốn chỗ, như image ổ đĩa hay đĩa của máy ảo. USB ảo 57 GiB của MDD chỉ chiếm vài trăm MiB trên máy build (mục 8.1).
- **Vì sao phải hiểu kỹ**: `du`, công cụ copy, công cụ nén và `SEEK_DATA` đều cho kết quả khác nhau tuỳ filesystem. MDD cắt image thành chunk theo đúng bản đồ hole, nên filesystem của máy build quyết định tên chunk (mục 8.3).

## 2. Hole và kích thước file

`stat` trả về hai con số. `st_size` là kích thước logic, là vị trí cuối file. `st_blocks` là số block đã cấp phát, đếm theo đơn vị 512 byte. File thường có `st_blocks` xấp xỉ `st_size` chia 512. File có hole thì `st_blocks` nhỏ hơn nhiều. Lab [`code/hole/`](code/hole/) tạo một file 57 GiB trên tmpfs:

```bash
MDD=<path to mdd> code/hole/run.sh
# -> == truncate -s 57G disk.img
# ->   ls -lsh (allocated, size): 0 57G
# ->   du -h: 0   du -h --apparent-size: 57G
# ->   stat: size=61203283968 blocks=0 block_unit=512
# -> == read the first GiB (all of it is a hole)
# ->   0000000 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   *
# ->   1073741824
# -> == write one byte at offset 1 GiB
# ->   ls -lsh (allocated, size): 4.0K 57G
# ->   stat: size=61203283968 blocks=8 block_unit=512
```

`truncate` chỉ đổi `st_size`, nên file 57 GiB không chiếm block nào. Đọc 1 GiB đầu ra toàn số 0 mà không cần đĩa. Ghi một byte thì filesystem cấp một block 4 KiB, tức 8 đơn vị 512 byte. `ls -l` và `du --apparent-size` cho kích thước logic, còn `du` và `ls -s` cho chỗ chiếm thật.

## 3. SEEK_DATA và SEEK_HOLE

Muốn biết chỗ nào là hole thì hỏi filesystem bằng `lseek`. `lseek(fd, off, SEEK_DATA)` nhảy tới offset gần nhất từ `off` trở đi có dữ liệu. `lseek(fd, off, SEEK_HOLE)` nhảy tới hole gần nhất. Mọi file đều có một hole ngầm ở cuối. Hỏi `SEEK_DATA` khi phía sau chỉ còn hole thì `lseek` trả lỗi `ENXIO`.

Đi xen kẽ hai lời gọi này là duyệt được mọi vùng dữ liệu (island) của file. Hình dưới là đường đi của `FindDataWithHoles` trong `mdd` trên mẫu ghi của lab: mỗi lần `SEEK_HOLE` đi hết một island, mỗi lần `SEEK_DATA` nhảy qua một hole.

<p align="center">
  <img src="images/data_islands.svg" alt="File với các block data và hole 4 KiB; chuỗi SEEK_HOLE và SEEK_DATA đi qua từng island tới ENXIO; mỗi island thành một chunk tên là sector đầu: 0, 16, 40, 80">
</p>

Vòng lặp trong [`CmdLineTools.cpp`](code/mdd/mdd-drive-backend/CmdLineTools.cpp#L36-L76) làm đúng như vậy: `SEEK_DATA` tìm đầu island, `SEEK_HOLE` từ ngay sau đó tìm cuối island, `ENXIO` nghĩa là hết dữ liệu. Lab chạy `mdd` thật dưới `strace` trên file 57 GiB có một byte:

```bash
MDD=<path to mdd> code/hole/run.sh
# -> == mdd FindDataWithHoles disk.img
# ->   [[2097152, 2097159]]
# ->   lseek(3, 0, SEEK_END)                   = 61203283968
# ->   lseek(3, 0, SEEK_DATA)                  = 1073741824
# ->   lseek(3, 1073741825, SEEK_HOLE)         = 1073745920
# ->   lseek(3, 1073745920, SEEK_DATA)         = -1 ENXIO (No such device or address)
```

Bốn lời gọi là đủ cho cả file 57 GiB. `mdd` in island theo sector 512 byte, cả hai đầu đều tính: block 4 KiB ở 1 GiB là sector 2097152 tới 2097159.

Filesystem không bắt buộc phải báo hole. Filesystem nào không hỗ trợ thì kernel coi cả file là dữ liệu, và `SEEK_HOLE` trả về cuối file. ext4, XFS, Btrfs, tmpfs và ZFS đều có hỗ trợ.

### 3.1. Hole trên block device

Bản đồ hole là của filesystem, nên block device không có bản đồ này. Lab [`code/loop/`](code/loop/) ghi 8 MiB qua một loop device, rồi hỏi cả file nền lẫn loop device:

```bash
code/loop/run.sh
# -> == write 8 MiB of random data at 16 MiB through the loop device
# ->   disk.img:  size=67108864 st_blocks=16384 data=[[32768,49151]]
# ->   loop29:    size=67108864 st_blocks=0 lseek(SEEK_DATA): Invalid argument
```

File nền cho đúng một island. Loop device trả `EINVAL`, vì `lseek` trên block device chỉ nhận `SEEK_SET`, `SEEK_CUR` và `SEEK_END`. Đó là lý do `gen_dd.sh` cắt chunk từ file ảnh, không từ `/dev/loop240` (mục 8.2).

## 4. Độ mịn theo filesystem

Filesystem cấp phát theo đơn vị của nó, nên bản đồ hole cũng chỉ mịn tới đơn vị đó. Lab [`code/granularity/`](code/granularity/) ghi 1 byte ở các sector 0, 16, 40, 48 và 80 của một file 4 MiB, trên từng filesystem:

<div align="center">

| Filesystem | Đơn vị cấp phát (byte) | Island (sector) | `st_blocks` |
|:---|---:|:---|---:|
| ext4 | 4096 | `[0,7] [16,23] [40,55] [80,87]` | 40 |
| tmpfs | 4096 | `[0,7] [16,23] [40,55] [80,87]` | 40 |
| ZFS, record 128 KiB | 131072 | `[0,255]` | 10 |
| overlayfs trên ZFS | 131072 | `[0,255]` | 10 |

</div>

Trên ext4 và tmpfs, mỗi byte làm sống dậy đúng một block 4 KiB. Sector 40 và 48 nằm ở hai block liền nhau nên gộp thành một island. Trên ZFS cả năm lần ghi rơi vào cùng một record 128 KiB, nên ra một island duy nhất. Overlayfs, thứ Docker dùng cho container, chuyển `lseek` xuống filesystem bên dưới. Vì vậy container trên ZFS cũng thấy record 128 KiB.

## 5. Số 0, hole và cấp phát trước

Số 0 đã ghi ra không tự thành hole. Lab ghi 64 KiB số 0 vào file. Trên ext4 và tmpfs, vùng đó là dữ liệu và chiếm 128 đơn vị 512 byte. Trên ZFS thì vùng đó là hole, vì khi bật nén, ZFS lưu block toàn số 0 thành hole.

`fallocate` làm điều ngược lại: cấp block mà không ghi gì. Trên ext4, block đó mang cờ chưa ghi (unwritten), và đọc ra vẫn là số 0. `st_blocks` đếm nó, nhưng `SEEK_DATA` coi nó là hole:

```bash
code/granularity/run.sh
# -> == ext2/ext3, fundamental block size 4096
# ->   zeros     st_blocks right after writing=128     size=4194304 st_blocks=128 data=[[2048,2175]]
# ->   prealloc  st_blocks right after writing=128     size=4194304 st_blocks=128 data=[]
# -> == filefrag -v on ext4 (FIEMAP): logical blocks of 4 KiB, length, flags
# ->   zeros     blocks 256..271 length 16 flags last
# ->   prealloc  blocks 512..527 length 16 flags last,unwritten
```

Vậy bản đồ `SEEK_DATA` không phải bản đồ cấp phát. Muốn biết block nào đã cấp thì xem `st_blocks` hay `filefrag -v`, nơi cờ `unwritten` hiện rõ.

`du` trên ZFS còn khó tin hơn. Ngay sau khi ghi 64 MiB dữ liệu ngẫu nhiên, `st_blocks` mới là 2, và chỉ đúng sau vài giây, khi ZFS ghi xong đợt giao dịch (transaction group). 64 MiB văn bản thì nén còn khoảng 2 MiB, dù cả file đều là dữ liệu. Muốn biết vùng nào có dữ liệu thì hỏi `SEEK_DATA`, đừng hỏi `du`.

## 6. Tạo và đục hole

Có bốn cách để file có hole:

- **Kéo dài file**: `truncate -s`, hay `lseek` qua cuối file rồi mới ghi. Phần nhảy qua là hole.
- **Đục một khoảng**: `fallocate --punch-hole --offset X --length Y` trả block của khoảng đó về filesystem, kích thước file giữ nguyên.
- **Đục mọi block toàn số 0**: `fallocate --dig-holes` dò cả file và biến block toàn số 0 thành hole.
- **Discard qua loop device**: lệnh discard gửi tới loop device được kernel đổi thành punch hole trên file nền.

Lab [`code/loop/`](code/loop/) chạy `blkdiscard` trên chính 8 MiB vừa ghi ở mục 3.1:

```bash
code/loop/run.sh
# -> == blkdiscard the same 8 MiB on the loop device
# ->   queue/discard_max_bytes = 4294966784
# ->   disk.img:  size=67108864 st_blocks=0 data=[]
# ->   read back: 0 non-zero bytes
```

File nền trở lại 0 block. `mkfs.ext4` mặc định discard các block lúc format, và man page của nó nói rõ việc này có ích cho storage thưa. Trên loop device, đó là lý do image vừa format vẫn thưa.

## 7. Sao chép và nén

Hole chỉ sống sót nếu công cụ copy biết giữ nó. Lab [`code/copy/`](code/copy/) chép một file 64 MiB trên ext4. File gồm 1 MiB ngẫu nhiên ở đầu, 1 MiB số 0 đã ghi ở 16 MiB, 1 MiB ngẫu nhiên ở 32 MiB, còn lại là hole:

<div align="center">

| Cách chép | Block 512 byte | Số 0 đã ghi |
|:---|---:|:---|
| File gốc | 6144 | Là dữ liệu |
| `cp` | 6144 | Giữ là dữ liệu |
| `cp --sparse=always` | 4096 | Thành hole |
| `cp --sparse=never`, `cat` | 131072 | Mọi thứ thành dữ liệu |
| `tar -c` rồi giải nén | 131072 | Mọi thứ thành dữ liệu |
| `tar -cS` rồi giải nén | 6144 | Giữ là dữ liệu |
| `rsync` | 131072 | Mọi thứ thành dữ liệu |
| `rsync --sparse` | 4096 | Thành hole |
| `pigz -dc > file` | 131072 | Mọi thứ thành dữ liệu |
| `pigz -dc` qua `dd conv=sparse` | 4096 | Thành hole |

</div>

`cp` mặc định giữ hole. Thiếu `-S` thì `tar` biến mọi hole thành dữ liệu, `rsync` thiếu `--sparse` cũng vậy. Giải nén ra file thường luôn mất hole, vì định dạng gzip không biết hole là gì. `dd conv=sparse` khôi phục lại bằng cách không ghi block toàn số 0.

Công cụ nén đọc hole như số 0 bình thường. 1 GiB số 0 qua `pigz -1` còn 4841489 byte, tỉ lệ khoảng 222 lần. Nén nhanh, nhưng vẫn phải đọc đủ từng byte của phần hole.

## 8. Ứng dụng trên Linux (MDD)

### 8.1. Image 57 GiB trên máy build

**Bài toán.** `gen_dd.sh` cần một file đúng bằng kích thước USB đích, 57 GiB, để `parted ... 100%` kết thúc p3 ở sector cuối. Ghi thật 57 GiB thì tốn vài phút và 57 GiB đĩa của máy build, cho một image chỉ chứa vài trăm MiB.

**Cách làm.**

- **Tạo bằng hole.** `gen_dd.sh` gọi `truncate --size=1` rồi `truncate --size=57G` ([dòng 26-27](code/mdd/scripts/gen_dd.sh#L26-L27)). Chỉ những gì `make_disk.sh` ghi qua `/dev/loop240` mới được cấp block.
- **Vì sao cắt về 1 byte trước.** Lab [`code/truncate/`](code/truncate/) dùng một image cũ có bốn island 1 MiB. Chỉ `truncate --size=57G` thì cả bốn island còn nguyên, và `mdd` cắt chúng thành bốn chunk rác. Cắt về 1 byte trước thì mọi block sau block đầu bị trả lại.

```bash
MDD=<path to mdd> code/truncate/run.sh
# -> == truncate --size=57G
# ->   mdd WriteImageWithHoles: 0(1048576) 2097152(1048576) 62914560(1048576) 104857600(1048576)
# -> == truncate --size=1, then truncate --size=57G
# ->   after --size=1:   size=1 st_blocks=8 data=[[0,0]]
# ->   mdd WriteImageWithHoles: 0(4096)
```

- **Kích thước thật.** Lab [`code/mdd_image/`](code/mdd_image/) dựng lại các bước chia partition và format của `make_disk.sh` trên ba filesystem. Image 57 GiB chỉ chiếm 338 MiB trên ext4 và tmpfs, và 2.8 MiB trên ZFS. Image thật lớn hơn, vì còn chép hệ điều hành và dữ liệu vào.

Số 0 đã ghi vẫn là dữ liệu trên ext4. 16 MiB số 0 mà `make_disk.sh` ghi đầu ổ ([dòng 146](../block_device/code/mdd/scripts/make_disk.sh#L146)) thành chunk `0` dài 16789504 byte, trong đó chỉ khoảng 270 byte khác 0.

### 8.2. Cắt image thành chunk

**Bài toán.** Gói image chỉ nên chở phần có dữ liệu, kèm địa chỉ của từng phần. DTK ghi mỗi chunk vào byte tên nhân 512 (mục 4 của [block_device.md](../block_device/block_device.md)).

**Cách làm.** `gen_dd.sh` chạy `mdd WriteImageWithHoles` trên file ảnh ([dòng 47](code/mdd/scripts/gen_dd.sh#L47)), vì loop device không có bản đồ hole (mục 3.1). `WriteImageWithHoles` duyệt island bằng vòng `SEEK_DATA` và `SEEK_HOLE` ở mục 3. Với mỗi island, nó mở một file đặt tên theo sector đầu, nhảy tới byte tên nhân 512 trong image, rồi chép từng 512 byte ([dòng 102-145](code/mdd/mdd-drive-backend/CmdLineTools.cpp#L102-L145)). Mẫu ghi ở mục 4 cho bốn chunk:

```bash
MDD=<path to mdd> code/hole/run.sh
# -> == the pattern of ../granularity/ (writes at sectors 0, 16, 40, 48, 80), cut into chunks
# ->   mdd FindDataWithHoles: [[0, 7], [16, 23], [40, 55], [80, 87]]
# ->   mdd WriteImageWithHoles: 0(4096) 16(4096) 40(8192) 80(4096)
```

Ranh giới chunk đến từ filesystem nơi image nằm, không đến từ bố cục partition. Bản dựng lại của lab cho 46 chunk trên tmpfs nhưng 45 chunk trên ZFS. Gói image và cách DTK dùng các chunk nằm ở [disk_image.md](../disk_image/disk_image.md).

### 8.3. Ranh giới p1 và p2

**Bài toán.** Sector 24000511, sector cuối của p1, chứa boot sector dự phòng của NTFS. Sector 24000512, sector đầu của p2, chứa boot sector của FAT32. Hai sector liền nhau đều là dữ liệu, nên chúng nằm chung một island và một chunk bắt đầu trong p1. Trên ổ lớn, DTK dời mọi chunk có tên từ 24000512 trở lên ([`DDFlash.cpp`, dòng 971-973](../block_device/code/dtk/DDFlash.cpp#L971-L973)). Vậy dữ liệu của p2 phải nằm trong các chunk có tên từ 24000512 trở lên.

**Cách làm.** `gen_dd.sh` tách chunk `24000504` sau 8 sector ([dòng 56-58](code/mdd/scripts/gen_dd.sh#L56-L58)). Hình dưới so sánh island chứa ranh giới p1 và p2 trên filesystem block 4 KiB và trên ZFS record 128 KiB.

<p align="center">
  <img src="images/p1_p2_boundary.svg" alt="Ranh giới p1/p2 của image MDD; trên ext4 island bắt đầu ở 24000504 và gen_dd.sh tách thành chunk 24000504 và 24000512; trên ZFS island bắt đầu ở 24000256 nên dd if=24000504 không tìm thấy file">
</p>

Cái tên `24000504` chỉ đúng khi hole được theo dõi theo block 4 KiB và block 4 KiB ngay trước đó là hole. Lab [`code/mdd_image/`](code/mdd_image/) chạy đúng ba dòng đó của `gen_dd.sh` trên image dựng lại:

```bash
MDD=<path to mdd> code/mdd_image/run.sh
# -> == tmpfs, fundamental block size 4096
# ->   island with sector 24000511: [24000504, 24004455]
# ->   gen_dd.sh lines 56-58:
# ->     exit status 0
# ->   chunks near the p1/p2 boundary:
# ->     24000504: 4096 bytes, sectors 24000504-24000511
# ->     24000512: 2019328 bytes, sectors 24000512-24004455
# -> == zfs, fundamental block size 131072
# ->   island with sector 24000511: [24000256, 24000767]
# ->   gen_dd.sh lines 56-58:
# ->     dd: failed to open '24000504': No such file or directory
# ->     ERR: in ../gen_dd.sh on line 56
# ->     exit status 1
```

Trên ext4 và tmpfs, island bắt đầu đúng ở 24000504 và ba dòng tách đúng. Trên ZFS, island bắt đầu ở đầu record 128 KiB, sector 24000256. Không có file `24000504`, nên `dd` lỗi và `set -eE` dừng script. Vậy `gen_dd.sh` dựa vào một điều kiện: image phải nằm trên filesystem có đơn vị cấp phát 4 KiB.

### 8.4. Swap file trên USB

**Bài toán.** Khi khởi động, MDD tạo 12 GiB swap file trong `/os/rw` ([`mdd.cpp`, dòng 2342-2352](code/mdd/mdd-drive-backend/MddCoreApi/mdd.cpp#L2342-L2352)). `/os/rw` là lớp ghi của persistence, nằm trên p3 ext4. Swap file không được có hole, vì kernel từ chối file có hole lúc `swapon`. Ghi thật 12 GiB số 0 lên USB thì lâu và tốn số lần ghi của flash.

**Cách làm.** `create_swap.sh` thử `swapon` trước. Thất bại thì nó tạo file bằng `fallocate -l`, rồi `mkswap` và `swapon` ([dòng 13-18](code/mdd/scripts/prod-scripts/create_swap.sh#L13-L18)). `fallocate` cấp block chưa ghi (mục 5): file không có hole, mà gần như không phải ghi gì. Lab [`code/swap/`](code/swap/) so ba cách tạo một swap file 2 GiB trên ext4:

```bash
code/swap/run.sh
# -> == swap_sparse: truncate -s 2G swap_sparse
# ->   sectors written to loop29: 104
# ->   size=2147483648 st_blocks=0 data=[]
# ->   mkswap:  mkswap: swap_sparse contains holes or other unsupported extents. This swap file can be rejected by kernel on swap activation!
# -> == swap_fallocate: fallocate -l 2G swap_fallocate
# ->   sectors written to loop29: 368
# ->   size=2147483648 st_blocks=4194312 data=[]
# -> == swap_dd: dd if=/dev/zero of=swap_dd bs=1M count=2048 status=none
# ->   sectors written to loop29: 4194712
# ->   size=2147483648 st_blocks=4194312 data=[[0,4194303]]
```

`fallocate` chỉ ghi 368 sector, so với hơn 4 triệu sector của `dd`, mà vẫn cấp đủ block. `truncate` thì tạo file toàn hole, và `mkswap` cảnh báo ngay. Lab không chạy `swapon`, vì swap là tài nguyên chung của cả máy.

## 9. Sai lầm thường gặp

- **Đo chỗ chiếm bằng `ls -l`.** Đó là kích thước logic. Dùng `du`, `ls -s` hay `stat -c %b` (mục 2).
- **Tin `du` trên ZFS.** Con số đến trễ và đã nén. Hỏi `SEEK_DATA` để biết vùng nào có dữ liệu (mục 5).
- **Tưởng số 0 đã ghi là hole.** Trên ext4 và tmpfs đó là dữ liệu. Dùng `fallocate --dig-holes` hay `cp --sparse=always` (mục 5, mục 7).
- **Coi bản đồ `SEEK_DATA` là bản đồ cấp phát.** Block cấp bằng `fallocate` vẫn bị báo là hole (mục 5).
- **Hỏi `SEEK_DATA` trên block device.** Kết quả là `EINVAL`. Hỏi trên file nền (mục 3.1).
- **Mất hole khi chép.** `cat`, `tar` không có `-S`, `rsync` không có `--sparse` hay giải nén ra file đều biến hole thành dữ liệu (mục 7).
- **Tưởng ranh giới island giống nhau ở mọi nơi.** ext4 theo 4 KiB, ZFS theo 128 KiB. Tên chunk đổi theo (mục 8.3).
- **Dùng lại image cũ với `truncate` cùng kích thước.** Island cũ còn nguyên và thành chunk (mục 8.1).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Tạo file 57 GiB rỗng | `truncate -s 57G disk.img` |
| Kích thước và chỗ chiếm | `stat -c '%s %b %B'`, `du -h` so với `du -h --apparent-size` |
| Liệt kê vùng dữ liệu | `lseek` với `SEEK_DATA`, `SEEK_HOLE`; `mdd FindDataWithHoles disk.img`; `filefrag -v` |
| Đục hole | `fallocate --punch-hole -o X -l Y`, `fallocate --dig-holes`, `blkdiscard` trên loop device |
| Cấp block mà không ghi | `fallocate -l 2G file` |
| Chép giữ hole | `cp`, `cp --sparse=always`, `tar -S`, `rsync --sparse` |
| Giải nén giữ hole | `pigz -dc x.gz` qua `dd of=x bs=4K iflag=fullblock conv=sparse` |

</div>

- **Hai con số**: `st_size` là kích thước logic, `st_blocks` là số đơn vị 512 byte đã cấp.
- **Bản đồ hole**: của filesystem, mịn theo đơn vị cấp phát. ext4 và tmpfs 4 KiB, ZFS 128 KiB, block device không có.
- **Image MDD**: `truncate --size=1` rồi `--size=57G`, cắt chunk bằng `mdd WriteImageWithHoles` trên file, máy build cần filesystem 4 KiB.

## 11. Nguồn tham khảo

- Linux man-pages: [`lseek(2)`](https://man7.org/linux/man-pages/man2/lseek.2.html) (`SEEK_DATA`, `SEEK_HOLE`, hole ngầm ở cuối file), [`fallocate(2)`](https://man7.org/linux/man-pages/man2/fallocate.2.html) (punch hole), [`truncate(2)`](https://man7.org/linux/man-pages/man2/truncate.2.html), [`inode(7)`](https://man7.org/linux/man-pages/man7/inode.7.html) (`st_blocks`), [`dd(1)`](https://man7.org/linux/man-pages/man1/dd.1.html) (`conv=sparse`), [`mke2fs(8)`](https://man7.org/linux/man-pages/man8/mke2fs.8.html) (discard mặc định lúc format).
- Linux kernel v6.8: [`read_write.c`](https://github.com/torvalds/linux/blob/v6.8/fs/read_write.c#L86-L131) (filesystem không báo hole thì cả file là dữ liệu), [`block/fops.c`](https://github.com/torvalds/linux/blob/v6.8/block/fops.c#L527-L536) (`lseek` trên block device), [`iomap/seek.c`](https://github.com/torvalds/linux/blob/v6.8/fs/iomap/seek.c#L59-L77) (block chưa ghi là hole), [`overlayfs/file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/overlayfs/file.c#L184-L227), [`loop.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/block/loop.c#L476-L486) (discard thành punch hole), [`iomap/swapfile.c`](https://github.com/torvalds/linux/blob/v6.8/fs/iomap/swapfile.c#L97-L110) (từ chối swap file có hole).
- OpenZFS 2.2.2: [`zfsprops(7)`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/man/man7/zfsprops.7#L913-L918) (block toàn số 0 thành hole khi bật nén), [`zfs(4)`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/man/man4/zfs.4#L1663-L1668).
- Công cụ: coreutils 8.32 [`copy.c`](https://sources.debian.org/src/coreutils/8.32-4/src/copy.c/#L1029-L1034), GNU tar 1.34 [`sparse.c`](https://sources.debian.org/src/tar/1.34+dfsg-1+deb11u1/src/sparse.c/#L287-L340), util-linux 2.37.2 [`swapon.c`](https://github.com/util-linux/util-linux/blob/v2.37.2/sys-utils/swapon.c#L544-L551) và [`mkswap.c`](https://github.com/util-linux/util-linux/blob/v2.37.2/disk-utils/mkswap.c#L222-L307).
- MDD, umbrella repo commit `676c9979`: `scripts/gen_dd.sh`, `scripts/prod-scripts/create_swap.sh`, `assemble/docker_images/make-creators/build-creators.sh`. Submodule `mdd-drive-backend` commit `870dd727`: `CmdLineTools.cpp`, `MddCoreApi/mdd.cpp`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/).
