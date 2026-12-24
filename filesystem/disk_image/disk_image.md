# Disk image

> Note này đọc sau [block_device.md](../block_device/block_device.md) và [partition.md](../partition/partition.md). Cách tìm vùng có dữ liệu để cắt chunk nằm ở [sparse_file.md](../sparse_file/sparse_file.md). Điều đáng ngạc nhiên nhất: trên ổ lớn, DTK nới NTFS của USB MDD từ 11.4 GiB lên 64 GiB mà không đổi một byte nào của image. Nó chỉ cộng 110249984 vào địa chỉ ghi của các chunk từ p2 trở đi, sửa hai entry trong bảng partition, rồi để Windows nới p1. FAT32 và ext4 bị dời đi 52.6 GiB mà vẫn kiểm tra sạch.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, util-linux 2.37.2, parted 3.4, qemu-img 6.2, pigz 2.6, OpenSSL 3.0.2. Lab cần root chạy trong container Docker `ubuntu:22.04` với ntfs-3g 2021.8.22, dosfstools 4.2, e2fsprogs 1.46.5. Lab nằm trong [`code/`](code/) và dùng binary `mdd` đã build sẵn. Script MDD và code DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/). Số liệu của bản phát hành trên CDN lấy từ lab [`devops/build/code/cdn/`](../../devops/build/code/cdn/).

## 1. Ý chính cần nắm

**Disk image** là dãy byte của cả một ổ, ghi ra file để chép sang ổ khác. Image MDD là ảnh của cả USB 57 GiB: MBR, ba partition và mọi filesystem bên trong.

> Ghi image lên ổ thì dễ: mỗi byte về đúng offset của nó. Cái khó nằm ở ba chỗ: chở 57 GiB mà phần lớn trống, chứng minh image còn nguyên, và đặt nó lên ổ có kích thước khác. MDD giải ba chỗ đó bằng chunk theo vùng dữ liệu, manifest có chữ ký, và file `sfdisk.json`.

Ba điều quan trọng nhất:

- **Là gì**: một file, hay một bộ file, chứa nội dung của cả ổ kèm vị trí của từng phần. Image MDD là thư mục `mdd-pkg.dd/` gồm các chunk, mỗi chunk đặt tên theo sector bắt đầu, cùng `partition-layout-info/sfdisk.json` (mục 2, mục 4).
- **Để làm gì**: dựng ổ một lần trên máy build, rồi nhân bản lên nhiều USB. DTK tải image từ CDN, kiểm tra rồi ghi nó lên USB của khách hàng (mục 8).
- **Vì sao phải hiểu kỹ**: chunk nằm sai sector thì filesystem hỏng mà không báo lỗi lúc ghi. Image không kiểm tra thì một byte hỏng đi thẳng xuống USB. Thiếu thông tin bố cục thì không đặt được image lên ổ lớn hơn (mục 6).

## 2. Image thô và vùng trống

Image thô (raw image) là bản chép từng byte của ổ, byte thứ k của file là byte thứ k của ổ. `dd if=/dev/sdb of=disk.img` cho ra đúng loại này. Ghi ngược lại cũng chỉ là chép mỗi byte về offset cũ, như mục 4 của [block_device.md](../block_device/block_device.md).

Image MDD dựng trên một file sparse 57 GiB, nên phần chưa ghi là các lỗ (hole), không chiếm chỗ trên đĩa. Bản 4.4.10 trên CDN chỉ có 4174483456 byte dữ liệu, tức 6.8% của 57 GiB. Chở cả 57 GiB là lãng phí. MDD chỉ chở các vùng có dữ liệu: `mdd WriteImageWithHoles` ghi mỗi vùng thành một file, đặt tên theo sector đầu tiên của vùng. Bản 4.4.10 có 649 chunk như vậy.

Tên chunk vì vậy chính là địa chỉ. Không cần file chỉ mục nào, DTK ghi chunk `N` vào byte `N × 512` của ổ. Vùng nào không có chunk thì DTK không ghi gì.

Ranh giới chunk theo vùng đã cấp phát (allocated) trên filesystem của máy build, không theo nội dung. Số 0 đã ghi ra vẫn là dữ liệu và vẫn được chở. Cách tìm các vùng này, và vì sao độ mịn của filesystem quan trọng, nằm ở [sparse_file.md](../sparse_file/sparse_file.md).

## 3. Các định dạng image

Bài toán chở image thưa không riêng gì MDD. Lab [`code/formats/`](code/formats/) đóng một image ext4 2 GiB, gồm 16 MiB dữ liệu ngẫu nhiên và 8 MiB số 0, theo nhiều cách:

<div align="center">

| Định dạng | Lưu gì | Kích thước file (byte) |
|:---|:---|---:|
| Image thô | Mọi byte, kể cả lỗ | 2147483648 |
| Image thô nén `pigz -1` | Mọi byte, nén | 26398053 |
| Chunk MDD | Mỗi vùng dữ liệu một file, tên là sector đầu | 26308608 |
| Chunk MDD nén `tar -czf` | Như trên, nén | 16796724 |
| bmap | File XML liệt kê vùng dữ liệu kèm sha256, đi cùng image thô | 3481 |
| Android sparse | Chunk Raw, Fill (mẫu 4 byte) và Don't care | 17916240 |
| qcow2 | Cluster, ánh xạ qua bảng L1 và L2 | 18939904 |
| VHD động | Block cấp phát dần | 33568768 |

</div>

Chunk MDD giống bmap, chỉ khác ở chỗ mỗi vùng là một file riêng thay vì một khoảng trong file lớn. Cả hai chở cả 8 MiB số 0, vì chúng đi theo vùng đã cấp phát. Android sparse và qcow2 nhận ra khối toàn số 0 nên bỏ đi. Lab chuyển bmap, Android sparse, qcow2 và VHD ngược về image thô, và cả bốn ra file giống từng byte với bản gốc.

Nén image thô bằng `pigz` vẫn phải đọc hết 2 GiB, cả phần lỗ, vì công cụ chỉ thấy một dòng byte. Riêng 2 GiB số 0 nén `pigz -1` đã ra 9682961 byte. Đó là lý do bản nén chunk nhỏ hơn bản nén image thô.

## 4. Bố cục partition đi kèm

Chunk chỉ nói byte nằm ở đâu, không nói ổ chia thế nào. `gen_dd.sh` xuất thêm bảng partition ra `partition-layout-info/sfdisk.json` bằng `sfdisk -J`, như mục 8.3 của [partition.md](../partition/partition.md). Lab [`code/sfdisk_json/`](code/sfdisk_json/) dựng lại file này từ đúng tham số của `make_disk.sh`. Bản 4.4.10 dựng theo cách đó giống từng byte với file trên CDN.

DTK chỉ đọc bốn giá trị trong file:

<div align="center">

| Trường | Giá trị bản 4.4.11 | DTK dùng để |
|:---|---:|:---|
| `partitions[0].size` | 23967744 | Biết kích thước p1 trong image |
| `partitions[1].start` | 24000512 | Tính điểm bắt đầu mới của p2 |
| `partitions[2].start` | 25999360 | Tính điểm bắt đầu mới của p3 |
| `ntfs_extend_to_size` | `"134217728"` | Kích thước p1 sau khi nới, 64 GiB |

</div>

Type và cờ boot không cần đọc từ đây, vì chúng nằm trong MBR của chunk 0. `ntfs_extend_to_size` là chuỗi chứ không phải số, vì `jq --arg` luôn tạo chuỗi, và DTK chấp nhận cả hai dạng ([`DDFlash.cpp`, dòng 914-920](code/dtk/DDFlash.cpp#L914-L920)). Thiếu file này cạnh thư mục chunk thì DTK từ chối ghi ([dòng 289-297](code/dtk/DDFlash.cpp#L289-L297)).

Bố cục đổi giữa các bản. Bản 4.4.10 đặt p1 ở sector 16384 với 23984128 sector. Bản 4.4.11 dời p1 ra 32768 vì khoảng trống 16 MiB cho U-Boot, nên p1 còn 23967744 sector. p2 bắt đầu ở 24000512 trong cả hai bản. Nhờ đọc kích thước p1 từ file, DTK tính đúng cho cả hai.

## 5. Manifest và chữ ký

Chunk đúng chỗ chưa đủ, chunk còn phải đúng nội dung. CDN phát hành hai file: `mdd-dd.tgz` chứa `partition-layout-info/` và `mdd-pkg.dd/`, và `mdd-dd.yml` là manifest mô tả nó. Hình dưới cho thấy mỗi lớp của gói được kiểm bằng gì: chữ ký giữ manifest, manifest giữ tgz và từng chunk.

<p align="center">
  <img src="images/package_checks.svg" alt="mdd-dd.yml gồm dd_file, files và signature; sha256 trong dd_file kiểm mdd-dd.tgz, sha1 trong files kiểm từng chunk, khóa công khai trong DTK kiểm chữ ký; DTK làm 5 bước từ kiểm chữ ký tới đổi upgrade thành current">
</p>

`gen-manifest-mdd-pkg.dd.sh` ghi cho mỗi chunk tên, kích thước và sha1, rồi ghi tên, version, sha256 và kích thước của `mdd-dd.tgz` ([dòng 31-83](code/mdd/scripts/prod-scripts/gen-manifest-mdd-pkg.dd.sh#L31-L83)). Sau đó CI ký manifest bằng RSA với SHA-256, dùng khoá riêng lấy từ AWS Secrets Manager. Chữ ký được nối vào cuối file thành một tài liệu YAML thứ hai. DTK mang sẵn khoá công khai RSA 4096 bit và kiểm chữ ký trên mọi byte đứng trước tài liệu đó ([`SignYaml.h`, dòng 93-129](code/dtk/SignYaml.h#L93-L129)).

Lab [`code/manifest/`](code/manifest/) chạy đúng script tạo manifest, ký bằng một khoá thử, rồi làm hỏng gói theo ba cách:

```bash
code/manifest/run.sh
# -> == one byte changed in chunk 296 after extraction
# ->   signature over the first 637 bytes: Verified OK
# ->   mdd-dd.tgz size and sha256: match
# ->   sha1 of extracted files: mismatch: 296
# -> == one extra file in mdd-pkg.dd
# ->   signature over the first 637 bytes: Verified OK
# ->   mdd-dd.tgz size and sha256: match
# ->   sha1 of extracted files: mismatch: 99999
# -> == the sha1 of chunk 296 in mdd-dd.yml edited by hand
# ->   signature over the first 637 bytes: Verification failure
# ->   mdd-dd.tgz size and sha256: match
# ->   sha1 of extracted files: mismatch: 296
```

Mỗi kiểu hỏng bị một lớp bắt. Một byte hỏng trong chunk làm sai sha1. Một file thừa cũng bị bắt, vì DTK đòi tập file trên đĩa phải trùng đúng tập file trong manifest. Ai sửa cả chunk lẫn sha1 của nó thì chữ ký hỏng. Chỉ có hash mà không có chữ ký thì lớp cuối này không tồn tại.

## 6. Dời filesystem

Filesystem ghi vị trí của mọi cấu trúc tương đối so với đầu partition của chính nó, không theo sector tuyệt đối trên ổ. Tài liệu ext4 nói thẳng: vị trí lưu bằng số block, không phải offset tuyệt đối trên đĩa. Vì vậy chép nguyên khối một partition sang chỗ khác rồi sửa entry trong bảng partition là đủ để filesystem dùng tiếp.

Lab [`code/flash_lcd/`](code/flash_lcd/) kiểm chứng điều này ở tỉ lệ 1/32. Nó dựng image 2 GiB theo bố cục MDD, cắt chunk bằng `mdd`, rồi ghi lên ổ 4 GiB theo đúng cách của DTK cho ổ lớn (mục 8.2). Sau khi dời p2 và p3, nới p1, cả ba filesystem đều kiểm tra sạch:

```bash
code/flash_lcd/run.sh
# ->   table after the move and the resize:
# ->   /dev/loop29p1 : start=       32768, size=     4194304, type=7
# ->   /dev/loop29p2 : start=     4227072, size=      131072, type=ef, bootable
# ->   /dev/loop29p3 : start=     4358144, size=     3276800, type=83
# ->   p2 FAT32: hidden sectors = 786432, p2 starts at 4227072
# -> == checks
# ->   ntfsfix -n p1:
# ->     Checking the alternate boot sector... OK
# ->     NTFS partition /dev/loop29p1 was processed successfully.
# ->   fsck.vfat -n p2:
# ->     /dev/loop29p2: 1 files, 2/128992 clusters
# ->   e2fsck -fn p3:
# ->     persistence: 12/102544 files (0.0% non-contiguous), 15840/409600 blocks
# ->   markers: p1 ntfs | p2 fat32 | p3 ext4
```

Một ngoại lệ nhỏ: boot sector của FAT32 có trường hidden sectors ở byte 28, ghi vị trí partition lúc format. Sau khi dời, trường này vẫn là 786432 dù p2 đã ở 4227072. Linux và firmware UEFI dựa trên EDK2 bỏ qua trường này, nên p2 vẫn mount và kiểm tra bình thường.

Điều kiện để dời được là không chunk nào vắt qua ranh giới giữa phần đứng yên và phần bị dời. Sector cuối của p1 là boot sector dự phòng của NTFS, còn sector đầu của p2 là boot sector của FAT32. Hai sector này nằm chung một trang 4 KiB, nên `mdd` gộp chúng vào cùng một chunk. Trong lab, chunk đó là 786424, bắt đầu 8 sector trước p2. Lab chạy thêm một lần đối chứng, không cắt chunk này:

```bash
code/flash_lcd/run.sh
# -> == control: the same flash without the split
# ->   fsck.vfat -n p2:
# ->     Logical sector size is zero.
# ->     fsck.fat 4.2 (2021-01-31)
# ->     exit 1
# ->   filesystem found at sector 786432 (old p2, now inside p1): vfat
```

Chunk vắt qua ranh giới được ghi theo tên của nó, tức theo phần đứng yên. Đầu của p2 vì thế nằm lại trong p1, còn p2 mới không có boot sector. Ranh giới p2 và p3 không cần cắt, vì cả hai partition dời cùng một khoảng.

## 7. Ứng dụng trên Linux (gen_dd.sh)

### 7.1. Đóng gói USB 57 GiB

**Bài toán.** Image là cả một USB 57 GiB, nhưng chỉ khoảng 4 GB trong đó là dữ liệu. DTK phải đưa từng byte dữ liệu về đúng sector, trên một máy Windows, sau một lần tải có thể bị đứt. Nén nguyên image thô thì vẫn phải đọc đủ 57 GiB và không kiểm được từng phần.

**Cách làm.**

- **Cắt theo vùng dữ liệu.** `gen_dd.sh` lấy binary `mdd` từ gói `.deb` vừa build bằng `dpkg-deb -R`, rồi chạy `mdd WriteImageWithHoles` trong `fs/dist/mdd-pkg.dd/` ([dòng 37-47](code/mdd/scripts/gen_dd.sh#L37-L47)). Image 2 GiB của lab ra 18 chunk, image thật ra 649 chunk.
- **Ghi bố cục.** `sfdisk -J` cộng bộ lọc `jq` tạo `sfdisk.json` ([dòng 49-55](code/mdd/scripts/gen_dd.sh#L49-L55)), như mục 4.
- **Mô tả và ký.** CI đóng `partition-layout-info/` và `mdd-pkg.dd/` vào `mdd-dd.tgz`. `gen-manifest-mdd-pkg.dd.sh` ghi sha1 của từng chunk cùng sha256 và kích thước của tgz, rồi CI ký manifest (mục 5).

`gen_dd.sh` còn nén cả image thô bằng `pigz` ([dòng 61](code/mdd/scripts/gen_dd.sh#L61)). CDN không cho tải file này (HTTP 403), và DTK chỉ dùng `mdd-dd.tgz`.

### 7.2. Cắt chunk tại ranh giới p2

**Bài toán.** Trên ổ lớn, DTK dời p2 và p3 nhưng giữ nguyên p1, và nó quyết định cho từng chunk chỉ dựa vào tên. Chunk vắt qua sector 24000512 sẽ kéo đầu p2 ở lại chỗ cũ (mục 6).

**Cách làm.** `gen_dd.sh` tách chunk `24000504` bằng hai lệnh `dd` ([dòng 56-58](code/mdd/scripts/gen_dd.sh#L56-L58)). Từ sector thứ 8 trở đi thành chunk `24000512`, 8 sector đầu ở lại `24000504`. Bản 4.4.10 trên CDN có đúng hai chunk `24000504` dài 4096 byte và `24000512` dài 17317888 byte, và không chunk nào vắt qua điểm bắt đầu của partition nào. Cái tên `24000504` đúng khi vùng dữ liệu bắt đầu ở mốc 4 KiB. Điều kiện đó phụ thuộc vào filesystem của máy build, nằm ở [sparse_file.md](../sparse_file/sparse_file.md).

## 8. Ứng dụng trên Windows (DTK)

### 8.1. Tải và kiểm image

**Bài toán.** DTK tải image từ CDN, cất trên máy, rồi về sau ghi nó lên USB của khách hàng. File tải dở, file hỏng hay manifest không do OPSWAT ký đều phải bị chặn trước khi ghi bất cứ thứ gì.

**Cách làm.** Địa chỉ tải lấy từ file `upgrade_url`, rồi tới biến môi trường `OPSWAT_UPGRADE_URL`, cuối cùng là CDN mặc định ([`Upgrade.cpp`, dòng 125-137](code/dtk/Upgrade.cpp#L125-L137)). DTK tải `mdd-dd.yml` rồi `mdd-dd.tgz`, và cần 8 GB trống ([`FlashManager.cpp`, dòng 2633-2688](code/dtk/FlashManager.cpp#L2633-L2688)). Sau đó DTK làm năm bước:

1. Kiểm chữ ký của `mdd-dd.yml`.
2. Kiểm kích thước rồi sha256 của `mdd-dd.tgz` ([`Upgrade.cpp`, dòng 668-731](code/dtk/Upgrade.cpp#L668-L731)).
3. Giải nén tgz bằng `tar -xzvf` ([`FlashManager.cpp`, dòng 2751](code/dtk/FlashManager.cpp#L2751)).
4. Kiểm lại chữ ký, rồi sha1 của mọi chunk. Tập file trên đĩa phải trùng đúng tập file trong manifest ([`Upgrade.cpp`, dòng 733-774](code/dtk/Upgrade.cpp#L733-L774)).
5. Đổi thư mục `upgrade` thành `current`, bản cũ thành `previous` ([`FlashManager.cpp`, dòng 2569-2581](code/dtk/FlashManager.cpp#L2569-L2581)).

Một chữ ký phủ cả chuỗi: manifest ghim tgz bằng sha256 và từng chunk bằng sha1. Manifest thật của bản 4.4.10 kiểm tra đúng với khoá công khai của DTK.

### 8.2. Một image cho USB và ổ lớn

**Bài toán.** Cùng một image phải dùng cho USB 64 GB lẫn ổ lớn hơn 110 GiB. Trên ổ lớn, NTFS dữ liệu nên là 64 GiB thay vì 11.4 GiB. Build hai image thì gấp đôi pipeline. Còn để DTK tự sửa bên trong filesystem thì nó phải hiểu cấu trúc của từng filesystem.

**Cách làm.** Hình dưới so bố cục trong image với bố cục DTK tạo trên ổ lớn hơn 110 GiB: p1 giữ điểm bắt đầu và nới ra, p2 và p3 dời nguyên khối.

<p align="center">
  <img src="images/layout_shift.svg" alt="Hai thanh bố cục: image 57 GiB với p1 NTFS 11.4 GiB, p2 FAT32, p3 ext4; trên ổ lớn, p1 nới tới 64 GiB, p2 và p3 dời 110249984 sector, chunk từ 24000512 trở đi ghi ở (tên + 110249984) × 512">
</p>

1. **Chọn cách ghi theo dung lượng.** Ổ không quá 118111600640 byte (110 GiB) dùng `DDFlash`, ổ lớn hơn dùng `DDFlashLCD` ([`FlashManager.cpp`, dòng 1399-1414](code/dtk/FlashManager.cpp#L1399-L1414)).
2. **Dời chunk.** Khoảng dời bằng `ntfs_extend_to_size` trừ kích thước p1, tức 134217728 - 23967744 = 110249984 sector, khoảng 52.6 GiB. Chunk từ 24000512 trở đi được ghi lùi ra sau đúng khoảng đó, tên file không đổi ([`DDFlash.cpp`, dòng 961-977](code/dtk/DDFlash.cpp#L961-L977)).

```cpp
_extend_size = static_cast<int64_t>(_ntfs_extend_to_size - _ntfs_size);

if (seek >= 24000512) {
    seek = seek + _extend_size;
}
seek *= 512; //blocks to bytes
```

3. **Sửa bảng partition.** MBR trong chunk 0 vẫn trỏ p2 và p3 về chỗ cũ, nơi giờ không còn filesystem nào. `AdjustPartitionLayout` ghi điểm bắt đầu mới cho entry 2 và 3 qua `IOCTL_DISK_SET_DRIVE_LAYOUT_EX`, giữ nguyên entry 1 ([dòng 769-863](code/dtk/DDFlash.cpp#L769-L863)).
4. **Nới p1.** DTK chạy `Resize-Partition -PartitionNumber 1` của PowerShell với kích thước 64 GiB. Lệnh này nới cả partition lẫn NTFS bên trong ra khoảng trống 52.6 GiB ([dòng 1064-1230](code/dtk/DDFlash.cpp#L1064-L1230)).

Bố cục mới dùng tới sector 229787647, tức khoảng 109.6 GiB. Ngưỡng 110 GiB vừa đủ chỗ cho nó. Hai khoảng dời của bản 4.4.10 và 4.4.11 đều là bội số của 2048, nên p2 và p3 vẫn căn theo 1 MiB sau khi dời. Lab ở mục 6 làm đúng bốn bước này trên Linux: `sfdisk -N` thay cho IOCTL, `ntfsresize` thay cho `Resize-Partition`.

## 9. Sai lầm thường gặp

- **Cắt chunk chỉ theo vùng dữ liệu.** Chunk vắt qua điểm bắt đầu của p2 bị ghi theo tên của nó, và đầu p2 nằm lại chỗ cũ (mục 6).
- **Đọc tên chunk thành số thứ tự hay byte offset.** Tên là sector đầu, byte offset là tên nhân 512 với sector 512 byte (mục 2).
- **Dời byte mà quên sửa entry, hoặc ngược lại.** Sau chunk 0, bảng partition trỏ vào vùng trống, cho tới khi DTK sửa entry (mục 8.2).
- **Nới entry mà không nới filesystem.** `Resize-Partition` làm cả hai. Trên Linux phải nới entry rồi chạy `ntfsresize` (mục 6).
- **Đọc `ntfs_extend_to_size` như một số.** `jq --arg` ghi nó thành chuỗi (mục 4).
- **Có hash mà không có chữ ký.** Ai sửa được chunk thì cũng sửa được sha1 của nó (mục 5).
- **Tưởng định dạng thưa nào cũng bỏ số 0.** Chunk MDD và bmap vẫn chở số 0 đã ghi, Android sparse và qcow2 thì bỏ (mục 3).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Linux | Windows (DTK) |
|:---|:---|:---|
| Cắt image thành chunk | `mdd WriteImageWithHoles disk.img` | |
| Lưu bố cục | `sfdisk -J` rồi lọc bằng `jq` | Đọc `partition-layout-info/sfdisk.json` |
| Ghi một chunk | `dd if=N of=/dev/sdb bs=512 seek=N conv=notrunc` | `SetFilePointerEx(N * 512)`, `WriteFile` |
| Dời p2, p3 | `sfdisk -N 2 /dev/sdb` với `start=` mới | `IOCTL_DISK_SET_DRIVE_LAYOUT_EX` |
| Nới NTFS p1 | Nới entry rồi `ntfsresize` | `Resize-Partition -PartitionNumber 1 -Size` |
| Kiểm filesystem | `ntfsfix -n`, `fsck.vfat -n`, `e2fsck -fn` | `chkdsk` |
| Kiểm chữ ký manifest | `openssl dgst -sha256 -verify` | `VerifyGenericYamlFile` |
| Định dạng khác | `bmaptool`, `img2simg`, `qemu-img convert` | `Mount-DiskImage` (VHD) |

</div>

- **Gói MDD**: `mdd-dd.yml` (manifest có chữ ký) và `mdd-dd.tgz` (`partition-layout-info/sfdisk.json` và `mdd-pkg.dd/`).
- **Chunk**: tên là sector đầu, ghi ở byte tên nhân 512, chunk 0 ghi sau cùng.
- **Ổ lớn hơn 110 GiB**: chunk từ 24000512 ghi ở tên cộng 110249984, sửa entry 2 và 3, rồi nới p1 lên 64 GiB.

## 11. Nguồn tham khảo

- Microsoft Learn: [`Resize-Partition`](https://learn.microsoft.com/en-us/powershell/module/storage/resize-partition?view=windowsserver2022-ps) (nới partition cùng filesystem bên dưới), [`IOCTL_DISK_SET_DRIVE_LAYOUT_EX`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-ioctl_disk_set_drive_layout_ex), [`PARTITION_INFORMATION_EX`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ns-winioctl-partition_information_ex), [About VHD](https://learn.microsoft.com/en-us/windows/win32/vstor/about-vhd).
- Linux v6.8: tài liệu ext4 [`blocks.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blocks.rst#L13-L15) (vị trí lưu bằng số block, không phải offset tuyệt đối).
- EDK2 edk2-stable202311: [`FatFileSystem.h`](https://github.com/tianocore/edk2/blob/edk2-stable202311/FatPkg/EnhancedFatDxe/FatFileSystem.h#L104) (bỏ qua hidden sectors), [`Init.c`](https://github.com/tianocore/edk2/blob/edk2-stable202311/FatPkg/EnhancedFatDxe/Init.c#L221) (đọc boot sector ở đầu partition).
- Công cụ: [jq 1.6](https://jqlang.org/manual/v1.6/) (`--arg`, `--argjson`), [`ntfsresize(8)`](https://manpages.ubuntu.com/manpages/jammy/man8/ntfsresize.8.html), [`sfdisk(8)`](https://man7.org/linux/man-pages/man8/sfdisk.8.html).
- Định dạng image: [bmaptool v3.9.0](https://github.com/yoctoproject/bmaptool/blob/v3.9.0/README.md), [Android `sparse_format.h`](https://android.googlesource.com/platform/system/core/+/refs/tags/android-14.0.0_r1/libsparse/sparse_format.h), [QEMU qcow2](https://github.com/qemu/qemu/blob/v8.2.0/docs/interop/qcow2.txt).
- MDD, umbrella repo commit `676c9979`: `scripts/gen_dd.sh`, `scripts/prod-scripts/gen-manifest-mdd-pkg.dd.sh`. DTK commit `4dbac5b3`: `DDFlash.cpp`, `DDFlash.h`, `FlashManager.cpp`, `Upgrade.cpp`, `Upgrade.h`, `SignYaml.h`, `MDDrivePhysicalDisk.h`, `upgrade/mdd-dd.yml`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/).
