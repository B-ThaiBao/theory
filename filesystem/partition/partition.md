# Bảng partition (partition table)

> Note này đọc sau [block_device.md](../block_device/block_device.md), nhất là mục 2 về LBA và mục 7 về bảng partition mà kernel giữ trong bộ nhớ. Điều đáng ngạc nhiên nhất: cả bảng MBR chỉ là 64 byte ở offset 446 của sector 0. Bước `fdisk` trong script dựng image của MDD chỉ đổi đúng 3 byte trong đó.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, parted 3.4, util-linux 2.37.2, GCC 11.4. Lab nằm trong [`code/`](code/). Phần lớn chạy trên file ảnh, không cần root. Riêng [`code/loop/`](code/loop/) cần loop device nên chạy trong container Docker `--privileged`. Script MDD và code DTK được link tới bản chép trong [`../block_device/code/`](../block_device/code/). Script nạp U-Boot của hai board ARM, lấy từ repo OPD, được chép nguyên văn vào [`code/opd/`](code/opd/).

## 1. Ý chính cần nắm

**Bảng partition** là vài chục byte ở đầu ổ, ghi mỗi partition bắt đầu ở sector nào và dài bao nhiêu sector. Kernel, firmware và Windows đọc nó để biết ổ chia thành những vùng nào.

> Bảng MBR chỉ có 4 entry, mỗi entry 16 byte. Một entry có byte cờ boot, byte type và hai số 32 bit: LBA đầu và số sector. Tên filesystem, nhãn ổ hay dữ liệu đều nằm bên trong partition, không nằm trong bảng.

Ba điều quan trọng nhất:

- **Là gì**: MBR (Master Boot Record) là sector 0 của ổ, gồm 440 byte boot code, 4 byte disk signature, 64 byte bảng partition và 2 byte `55 AA`. GPT (GUID Partition Table) là định dạng mới hơn, có header ở LBA 1 và một bản dự phòng ở cuối ổ (mục 7).
- **Để làm gì**: chia một ổ thành nhiều vùng độc lập, mỗi vùng mang một filesystem. USB MDD có ba partition: NTFS cho dữ liệu, FAT32 cho EFI, ext4 cho hệ điều hành (mục 8.1).
- **Vì sao phải hiểu kỹ**: nhiều quyết định của MDD nằm ngay trong 64 byte này: type `ef` cho UEFI, cờ boot, khoảng trống 16 MiB cho U-Boot của board ARM. Disk signature trùng thì Windows để ổ offline (mục 9.1).

## 2. Cấu trúc MBR

Sector 0 có bố cục cố định. Hình dưới là sector 0 của USB MDD, với entry 2 (p2) tách ra từng byte.

<p align="center">
  <img src="images/mbr_layout.svg" alt="512 byte của sector 0: 440 byte boot code, 4 byte disk signature, 2 byte, bốn entry 16 byte và 55 AA; entry 2 gồm cờ boot 0x80, CHS, type 0xEF, LBA đầu 24000512 và số sector 1998848 ghi theo little-endian">
</p>

Lab [`code/mbr/`](code/mbr/) dựng bảng partition của USB MDD trên một file 57 GiB bằng đúng các lệnh `parted` và `fdisk` của `make_disk.sh`. Sau đó [`mbr.cpp`](code/mbr/mbr.cpp) giải mã sector 0:

```bash
code/mbr/run.sh
# -> == sector 0 after fdisk
# -> signature 0xe09d770c (bytes 440-443), magic 55 aa (bytes 510-511)
# -> entry offset boot type chs_start   chs_end     lba_start  sectors
# -> 1     446    00   07   256/0/1     1023/3/32   32768      23967744
# -> 2     462    80   ef   1023/3/32   1023/3/32   24000512   1998848
# -> 3     478    00   83   1023/3/32   1023/3/32   25999360   93538304
# -> 4     494    00   00   0/0/0       0/0/0       0          0
```

Ba entry đầu khớp với `sfdisk.json` của bản build: p1 NTFS 11.4 GiB từ sector 32768, p2 FAT32 976 MiB từ sector 24000512, p3 ext4 44.6 GiB tới cuối ổ. Entry 4 toàn số 0 nên không được dùng. Thiếu `55 AA` ở byte 510 thì kernel coi như ổ không có bảng MBR.

### 2.1. Entry 16 byte

<div align="center">

| Byte | Trường | Ý nghĩa |
|---:|:---|:---|
| 0 | Cờ boot | `80` là partition boot được, `00` là không |
| 1-3 | CHS đầu | Địa chỉ cylinder, head, sector của sector đầu |
| 4 | Type | Một byte cho biết partition chứa gì |
| 5-7 | CHS cuối | Địa chỉ CHS của sector cuối |
| 8-11 | LBA đầu | Sector bắt đầu, số 32 bit little-endian |
| 12-15 | Số sector | Độ dài partition, số 32 bit little-endian |

</div>

Little-endian nghĩa là byte thấp đứng trước. Entry 2 có `00 38 6e 01` ở byte 8-11, tức 0x016E3800, bằng 24000512.

Chỉ byte 8-15 định vị partition. CHS (cylinder, head, sector) là cách đánh địa chỉ từ thời ổ cứng còn hình học thật, và chỉ đủ cho khoảng 8 GiB đầu ổ. Các công cụ ghi CHS theo hình học giả của riêng chúng. Cùng sector 32768, `parted` ghi `256/0/1` trên file, `64/64/1` trên loop device, còn `sfdisk` ghi `2/10/9`. UEFI và kernel Linux không đọc CHS, nên chênh lệch này vô hại.

### 2.2. Disk signature

Byte 440-443 là disk signature, một số 32 bit sinh ngẫu nhiên khi tạo bảng mới (`parted mklabel msdos`, `fdisk`, `sfdisk`). Hệ điều hành dùng nó để nhận ra ổ:

- **Linux** in nó ra thành `PTUUID` và ghép với số thứ tự partition thành `PARTUUID`, ví dụ `7ab65a55-01`. Kernel hiểu `root=PARTUUID=...` dựa trên số này.
- **Windows** coi nó là danh tính của ổ. Hai ổ MBR trùng signature thì Windows để ổ sau offline và không mount volume nào trên đó.

Lab [`code/sfdisk/`](code/sfdisk/) đọc số này ở offset 0x1b8 (440) và đổi nó bằng `sfdisk --disk-id`. Chỉ đúng 4 byte đó thay đổi:

```bash
code/sfdisk/run.sh
# -> == bytes 440-443, and the same number in blkid
# -> 000001b8: ef8a 7428                                ..t(
# -> PTUUID=28748aef
# -> == a new random disk signature, like DTK SetDiskSignature
# -> Disk identifier changed from 0x28748aef to 0x099ad1a3.
# ->   byte 440: ef -> a3
# ->   byte 441: 8a -> d1
# ->   byte 442: 74 -> 9a
# ->   byte 443: 28 -> 09
```

Signature nằm trong image. Vì vậy mọi USB ghi từ cùng một image mang chung 4 byte này, và DTK phải đổi nó sau khi ghi (mục 9.1).

## 3. Type và cờ boot

Byte type chỉ là một nhãn. Công cụ chia partition không nhìn vào bên trong partition, còn kernel Linux mount theo nội dung chứ không theo type. Lab [`code/loop/`](code/loop/) format ext4 vào p2, nơi type là `ef`, và vẫn mount được:

```bash
code/loop/run.sh
# -> == the type byte is a label: ext4 inside p2, whose type is ef
# ->   TYPE=ext4
# ->   PART_ENTRY_TYPE=0xef
# ->   mounted: /dev/loop29p2 ext4
```

Kernel chỉ đọc type trong vài trường hợp đặc biệt, như partition mở rộng (extended partition) hay type `ee` của GPT. Người cần type là firmware UEFI, vốn tìm phân vùng EFI (EFI System Partition, ESP) theo type `ef`, và Windows, vốn dựa vào type để biết partition có thuộc loại nó nhận ra không. Các type gặp trong note này:

<div align="center">

| Type | Tên trong fdisk | Dùng cho |
|:---|:---|:---|
| `07` | HPFS/NTFS/exFAT | Volume NTFS hay exFAT |
| `0b`, `0c` | W95 FAT32, W95 FAT32 (LBA) | Volume FAT32 |
| `83` | Linux | Filesystem Linux |
| `ef` | EFI (FAT-12/16/32) | Phân vùng EFI |
| `ee` | GPT | MBR bảo vệ của ổ GPT (mục 7) |

</div>

Cờ boot (byte 0 bằng `80`) cũng chỉ có nghĩa với code nào đọc nó. Boot code cổ điển trong MBR tìm entry có cờ boot rồi nạp sector đầu của partition đó. Đoạn boot code 75 byte mà `parted` ghi vào byte 0-439 làm đúng việc này:

```bash
code/mbr/run.sh
# -> == bytes 0-439: the boot code parted wrote, 62 non-zero bytes
# ->   621:  be be 07               mov    $0x7be,%si
# ->   624:  38 04                  cmp    %al,(%si)
# ->   626:  75 0b                  jne    0x633
# ->   628:  83 c6 10               add    $0x10,%si
# ->   62b:  81 fe fe 07            cmp    $0x7fe,%si
# ->   62f:  75 f3                  jne    0x624
# ->   63c:  8a 74 01               mov    0x1(%si),%dh
# ->   63f:  8b 4c 02               mov    0x2(%si),%cx
# ->   642:  cd 13                  int    $0x13
```

Code này duyệt bốn entry, mỗi bước 16 byte (`add $0x10`), tìm byte cờ boot. Thấy rồi thì nó lấy CHS đầu của entry đó và gọi BIOS (`int 0x13`) để nạp sector. U-Boot trên board ARM cũng ưu tiên partition có cờ boot. Firmware UEFI thì bỏ qua cờ này, theo đúng đặc tả. Trên USB MDD x86, `grub-install` ghi đè đoạn boot code này bằng boot code của GRUB (note [`os/boot/`](../../os/boot/boot.md)).

Ba công cụ xử lý cờ boot khác nhau. `parted set N boot on` và `sfdisk --activate` chỉ để cờ trên một partition. Lệnh `a` của `fdisk` thì bật tắt (toggle), nên chạy hai lần trên hai partition sẽ ra hai partition cùng có cờ boot.

## 4. Công cụ parted, fdisk, sfdisk

Ba công cụ cùng ghi 64 byte đó, nhưng mỗi công cụ hợp với một việc:

<div align="center">

| Việc | `parted` | `fdisk` | `sfdisk` |
|:---|:---|:---|:---|
| Cách dùng | Lệnh, có `--script` | Menu, nạp lệnh qua here-doc | Đọc ghi file script |
| Kích thước | Theo đơn vị `MB`, `MiB`, `%` | Theo sector hay `+size` | Theo sector, hay số kèm đơn vị |
| Đặt type | Qua từ gợi ý ở `mkpart`, cờ `esp` | `t`, ghi thẳng một byte | `type=`, `--part-type` |
| Cờ boot | `set N boot on` | `a`, bật tắt | `bootable`, `--activate` |
| Báo kernel | `BLKPG` từng partition | `BLKRRPART` sau khi ghi | `BLKRRPART` sau khi ghi |

</div>

Từ `fat32` hay `ext3` ở `mkpart` không tạo filesystem nào. Nó chỉ chọn một type: `fat32` thành `0c`, `ntfs` thành `07`, từ lạ như `ext3` thành `83`. `make_disk.sh` gọi `parted` với `fat32` cho cả p1 lẫn p2, rồi dùng `fdisk` sửa lại. Lab đo đúng các byte bị sửa:

```bash
code/mbr/run.sh
# -> == bytes fdisk changed
# ->   byte 450: 0c -> 07
# ->   byte 462: 00 -> 80
# ->   byte 466: 0c -> ef
# -> == the same table from parted alone
# ->   bytes that differ from the parted + fdisk table:
# ->   byte 440: 0c -> 1f
# ->   byte 441: 77 -> b5
# ->   byte 442: 9d -> f2
# ->   byte 443: e0 -> 00
```

Byte 450 là type của p1, byte 462 là cờ boot của p2, byte 466 là type của p2. Bước `fdisk` chỉ làm ba việc đó. Phần sau của lab dựng cùng bảng chỉ bằng `parted` (`mkpart primary ntfs`, `set 2 esp on`, `set 2 boot on`). 64 byte ra giống hệt, chỉ có disk signature khác vì sinh ngẫu nhiên. Vậy với parted 3.4, bước `fdisk` là không bắt buộc. Muốn ghi một type bất kỳ thì vẫn cần `fdisk` hay `sfdisk`, vì lệnh `type` chỉ có từ parted 3.6.

`sfdisk` hợp với script. `sfdisk -d` in bảng ra dạng văn bản, đưa lại văn bản đó vào `sfdisk` là dựng lại đúng bảng. `sfdisk -J` in cùng nội dung dưới dạng JSON, và `gen_dd.sh` dùng nó để xuất layout cho DTK (mục 8.3).

## 5. Căn chỉnh và khoảng trống

`parted` và `fdisk` mặc định đặt đầu partition ở bội số của 1 MiB, tức 2048 sector, giống Windows từ Vista. Mốc này chia hết cho sector vật lý 4096 byte, nên không partition nào bắt đầu ở giữa một sector vật lý. `parted align-check optimal` kiểm tra điều đó, còn `mkpart` từ sector 63 sẽ in cảnh báo.

Đơn vị trong `parted` là chỗ dễ nhầm. `MB` là $10^6$ byte, và `parted` được xê dịch trong khoảng nửa đơn vị để khớp mốc căn. `MiB` là $2^{20}$ byte và được giữ chính xác. Lab [`code/align/`](code/align/) đo sector bắt đầu với từng cách ghi:

<div align="center">

| Điểm bắt đầu | Sector | Byte | MiB |
|:---|---:|---:|---:|
| `1MB` | 2048 | 1048576 | 1.00 |
| `8MB` | 16384 | 8388608 | 8.00 |
| `16MB` | 30720 | 15728640 | 15.00 |
| `16MiB` | 32768 | 16777216 | 16.00 |
| `12288MB` | 24000512 | 12288262144 | 11719.00 |
| `12GiB` | 25165824 | 12884901888 | 12288.00 |

</div>

`16MB` rơi về 15 MiB, còn `12288MB` không phải 12 GiB. Đó là lý do p2 của USB MDD bắt đầu ở sector 24000512, và phân vùng EFI xin 1024 MB chỉ được 976 MiB.

Vùng trước partition đầu tiên không thuộc partition nào. Bảng partition không bảo vệ nó, nhưng nhiều thứ sống ở đó: boot code giai đoạn hai của GRUB trên PC (note [`os/boot/`](../../os/boot/boot.md)), và U-Boot trên các board ARM (mục 8.2).

## 6. Giới hạn 2 TiB

LBA đầu và số sector đều là số 32 bit. Với sector 512 byte, một partition dài tối đa $(2^{32} - 1) \times 512 = 2199023255040$ byte, ít hơn 2 TiB đúng 512 byte. Lab [`code/limit/`](code/limit/) thử trên một file 3 TiB:

```bash
code/limit/run.sh
# -> == 3 TiB = 6442450944 sectors; 2^32 - 1 = 4294967295
# ->   Error: partition length of 6442448896 sectors exceeds the msdos-partition-table-imposed maximum of 4294967295
# ->   Error: starting sector number, 4294967296 exceeds the msdos-partition-table-imposed maximum of 4294967295
# -> == parted msdos: p1 from 1MiB to 1TiB, p2 from 1TiB to 3TiB minus 1MiB
# ->   big.img2 : start=  2147483648, size=  4294965248, type=83
# ->   p2 ends at sector 6442448895, past 2^32 - 1
```

`parted` từ chối partition dài quá $2^{32} - 1$ sector hay bắt đầu sau mốc đó. Nhưng một partition bắt đầu ở 1 TiB thì vẫn kéo dài tới gần 3 TiB, vì giới hạn áp cho từng trường chứ không cho sector cuối. `fdisk` và `sfdisk` chỉ cảnh báo, rồi cắt kích thước mặc định cho vừa 32 bit. Với sector logic 4096 byte, cùng hai trường đó với tới 16 TiB. Ổ lớn hơn thì dùng GPT.

## 7. GPT

GPT dùng LBA 64 bit, mặc định có 128 entry, và mỗi partition có type cùng định danh là GUID. Hình dưới đặt cùng bố cục partition của USB MDD lên một ổ MBR và một ổ GPT.

<p align="center">
  <img src="images/mbr_vs_gpt.svg" alt="Hai thanh cùng một ổ 57 GiB: MBR chỉ có bảng ở sector 0; GPT có MBR bảo vệ, header ở LBA 1, mảng entry ở LBA 2-33 và bản dự phòng ở cuối ổ">
</p>

Lab [`code/gpt/`](code/gpt/) tạo bảng GPT trên file 57 GiB rồi giải mã bằng [`gpt.cpp`](code/gpt/gpt.cpp), kể cả kiểm CRC32:

```bash
code/gpt/run.sh
# -> == LBA 0, the protective MBR
# -> signature 0x00000000 (bytes 440-443), magic 55 aa (bytes 510-511)
# -> 1     446    00   ee   0/0/2       1023/255/63 1          119537663
# -> == LBA 1 and the last LBA
# -> lba 1: "EFI PART" revision 0x00010000 header_size 92 header_crc32 0x40f33ab6 (ok)
# ->   my_lba 1 alternate_lba 119537663 first_usable_lba 34 last_usable_lba 119537630
# ->   entries at lba 2: 128 x 128 bytes, array_crc32 0x266655db (ok)
# ->   entry 1: type EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 first_lba 32768 last_lba 24000511 name "primary"
# -> lba 119537663: "EFI PART" revision 0x00010000 header_size 92 header_crc32 0x87bab82d (ok)
# ->   entries at lba 119537631: 128 x 128 bytes, array_crc32 0x266655db (ok)
```

Sector 0 vẫn là một MBR, gọi là MBR bảo vệ (protective MBR). Nó chỉ có một entry type `ee` phủ cả ổ, để công cụ cũ chỉ hiểu MBR thấy ổ đã có chủ. Kernel Linux thử GPT trước, rồi mới tới MBR. Header ở LBA 1 có chữ ký `EFI PART` và CRC32 của chính nó cùng của mảng entry. Bản sao của header và mảng entry nằm ở cuối ổ, để hỏng đầu ổ vẫn khôi phục được.

Bản dự phòng đó dễ thành rác khi đổi ổ GPT về MBR. Lab thử ba cách. Xoá số 0 phần đầu ổ thì header cuối ổ vẫn còn. `sfdisk` với `label: dos` ghi MBR mới nhưng để nguyên cả hai header. Chỉ `parted mklabel msdos` xoá cả hai.

## 8. Ứng dụng trên Linux (make_disk.sh, gen_dd.sh)

### 8.1. Dựng bảng partition USB MDD

**Bài toán.** `gen_dd.sh` phải tạo trong một file 57 GiB đúng bảng partition của USB thật. p1 là NTFS cho dữ liệu, type `07` để Windows nhận ra. p2 là phân vùng EFI FAT32, type `ef`, có cờ boot. p3 là ext4 chứa hệ điều hành. Kích thước đến từ tham số, và script chạy với `set -eE`.

**Cách làm.**

- **Kích thước.** `gen_dd.sh` truyền `--data_size_mb=12288 --efi_size_mb=1024` ([dòng 34](../block_device/code/mdd/scripts/gen_dd.sh#L34)). `make_disk.sh` đổi chúng thành điểm kết thúc `12288MB`, `13312MB` và `100%` cho `parted` ([dòng 122-143](../block_device/code/mdd/scripts/make_disk.sh#L122-L143)). Vì `MB` là $10^6$ byte, p2 chỉ dài 976 MiB (mục 5).
- **Hình dạng bảng.** `parted` tạo nhãn `msdos` và ba partition, căn theo 1 MiB, với type `0c`, `0c`, `83` lấy từ từ gợi ý ([dòng 147-151](../block_device/code/mdd/scripts/make_disk.sh#L147-L151)).
- **Byte cuối cùng.** `fdisk` sửa type p1 thành `07`, type p2 thành `ef` và bật cờ boot cho p2 ([dòng 155-169](../block_device/code/mdd/scripts/make_disk.sh#L155-L169)), tức ba byte ở mục 4. Nhánh arm64 dùng type `0c` cho p1 và đặt cờ boot lên p1 ([dòng 170-184](../block_device/code/mdd/scripts/make_disk.sh#L170-L184)).
- **Mã thoát của fdisk.** Trên `/dev/loop240`, `fdisk` thoát với mã 1 dù bảng đã ghi xong, vì `BLKRRPART` trả `EINVAL` trên loop device gắn không có `--partscan`. Lab [`code/loop/`](code/loop/) đo đúng điều này. Vì vậy script tắt `set -e` quanh `fdisk` ([dòng 153](../block_device/code/mdd/scripts/make_disk.sh#L153), [dòng 186](../block_device/code/mdd/scripts/make_disk.sh#L186)) rồi gọi `partprobe`, như mục 10.2 của [block_device.md](../block_device/block_device.md).

```bash
code/loop/run.sh
# -> == fdisk on /dev/loop29: exit status 1, last lines of its output
# ->   The partition table has been altered.
# ->   Calling ioctl() to re-read partition table.
# ->   Re-reading the partition table failed.: Invalid argument
# ->   The kernel still uses the old table. The new table will be used at the next reboot or after you run partprobe(8) or partx(8).
```

### 8.2. Chừa chỗ cho U-Boot

**Bài toán.** Trên board ARM của SMC, như rock-5b-plus và a80r, bootloader nằm chung ổ với bảng partition. Bootloader giai đoạn đầu nằm ở sector 64. U-Boot nằm ở sector 16384, tức 8 MiB, là vị trí mặc định của U-Boot cho chip Rockchip. Bảng MBR không bảo vệ vùng này, nên partition nào bắt đầu ở đó sẽ bị U-Boot ghi đè.

**Cách làm.**

- **Khoảng trống 16 MiB.** p1 bắt đầu ở `16MiB`, tức sector 32768 ([dòng 145](../block_device/code/mdd/scripts/make_disk.sh#L145)). Trước khi chạy `parted`, script ghi số 0 lên 16 MiB đầu ổ để không còn bootloader cũ nào sót lại ([dòng 146](../block_device/code/mdd/scripts/make_disk.sh#L146)). Bản trước dùng `8MB`, và lab [`code/align/`](code/align/) cho thấy khi đó p1 bắt đầu đúng ở sector 16384, chỗ U-Boot được ghi vào.
- **Board nạp bootloader vào khoảng trống.** Script của rock-5b-plus ghi `u-boot.itb`, dài 2814 sector, ở sector 16384 ([dòng 80-81](code/opd/fs/firmware/rock-5b-plus/make_boot.sh#L80-L81)). Nó kết thúc ở khoảng 9.4 MiB. Script của a80r ghi một `uboot.img` 4 MiB, kết thúc ở 12 MiB. Trước khi ghi, script đọc điểm bắt đầu của p1 bằng `sfdisk -d`, từ chối nếu bootloader chạm tới p1, rồi đọc lại để so ([dòng 111-137](code/opd/fs/firmware/a80r/make_boot.sh#L111-L137)).
- **Vì sao vẫn là MBR.** Script của a80r từ chối ổ GPT, vì bootloader của board sẽ tìm một partition GPT tên `uboot` ([dòng 48-52](code/opd/fs/firmware/a80r/make_boot.sh#L48-L52)).

### 8.3. Xuất layout cho DTK

**Bài toán.** DTK chạy trên Windows cần biết điểm bắt đầu của các partition trong image mà không phải tự đọc MBR. Nó không cần những gì chỉ đúng trên máy build, như tên loop device hay disk signature.

**Cách làm.** `gen_dd.sh` chạy `sfdisk -J /dev/loop240`, rồi dùng `jq` xoá `id`, `device`, `node` và thêm `ntfs_extend_to_size` ([dòng 50-55](../block_device/code/mdd/scripts/gen_dd.sh#L50-L55)). Lab [`code/loop/`](code/loop/) in ra phần bị xoá:

```bash
code/loop/run.sh
# -> == gen_dd.sh lines 50-55
# ->   removed by the filter: {"id":"0x7ab65a55","device":"/dev/loop29","node":["/dev/loop29p1","/dev/loop29p2","/dev/loop29p3"]}
```

`id` là disk signature, `device` và `node` là tên thiết bị trên máy build. Phần còn lại là `label`, `unit`, `sectorsize` và `start`, `size`, `type`, `bootable` của từng partition. DTK đọc `start` của p2 và p3 từ file này ([`DDFlash.cpp`, dòng 824-833](../block_device/code/dtk/DDFlash.cpp#L824-L833)). Cách DTK dùng nó để nới NTFS nằm ở note [`filesystem/disk_image/`](../disk_image/disk_image.md).

## 9. Ứng dụng trên Windows (DTK)

### 9.1. Đổi disk signature

**Bài toán.** Chunk 0 của image mang disk signature mà `parted` sinh ra lúc build, nên mọi USB ghi từ cùng một image có chung 4 byte này. Windows để ổ MBR có signature trùng với một ổ đang online ở trạng thái offline, và không mount volume nào trên đó. DTK lại thường ghi nhiều USB cùng lúc.

**Cách làm.** Sau khi ghi xong, `SetDiskSignature` đọc layout bằng `IOCTL_DISK_GET_DRIVE_LAYOUT_EX`, thay signature bằng một số ngẫu nhiên, rồi ghi cả layout lại ([`DDFlash.cpp`, dòng 559-598](../block_device/code/dtk/DDFlash.cpp#L559-L598)):

```cpp
DriveLayout->Mbr.Signature = static_cast<DWORD>(std::random_device{}());
result = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_SET_DRIVE_LAYOUT_EX, (BYTE*)DriveLayout, bytesReturn, nullptr, 0, &bytesReturn, nullptr);
```

`IOCTL_DISK_SET_DRIVE_LAYOUT_EX` nhận cả layout, không nhận riêng signature, nên DTK phải đọc rồi ghi lại cả layout. Vì vậy bản layout Windows giữ trong bộ nhớ phải mới, như mục 11.2 của [block_device.md](../block_device/block_device.md). Trên Linux, việc tương đương là `sfdisk --disk-id`, chỉ đổi byte 440-443 (mục 2.2). Đổi signature cũng đổi `PARTUUID` của mọi partition, nhưng boot của MDD không phụ thuộc vào nó. GRUB tìm partition hệ điều hành theo một file đánh dấu và UUID của filesystem (note [`os/boot/`](../../os/boot/boot.md)).

### 9.2. Đọc layout qua Windows

**Bài toán.** Sau khi ghi, DTK phải xác nhận từ phía Windows rằng USB đã có bảng partition thật, không phải bốn ô trống.

**Cách làm.** `IsWrittingSuccessful` đọc `DRIVE_LAYOUT_INFORMATION_EX` và đòi ít nhất một entry có `PartitionType` khác 0 ([`DDFlash.cpp`, dòng 428-448](../block_device/code/dtk/DDFlash.cpp#L428-L448)). Với ổ MBR, `PartitionCount` là số ô, luôn là bội số của 4, nên phải đếm các ô có type khác 0. Windows đưa các byte của entry ra thành các trường sau, ở đây là giá trị của p2:

<div align="center">

| Trường Windows | Byte trong MBR | Giá trị của p2 |
|:---|:---|---:|
| `Mbr.BootIndicator` | Byte 0 của entry | TRUE |
| `Mbr.PartitionType` | Byte 4 của entry | 0xEF |
| `StartingOffset` | LBA đầu nhân 512 | 12288262144 |
| `PartitionLength` | Số sector nhân 512 | 1023410176 |
| `Mbr.Signature` của ổ | Byte 440-443 của sector 0 | ngẫu nhiên |

</div>

`StartingOffset` và `PartitionLength` tính bằng byte, không phải sector. `AdjustPartitionLayout` của DTK sửa đúng `StartingOffset` của p2 và p3 khi nới NTFS trên USB lớn, phần này nằm ở note [`filesystem/disk_image/`](../disk_image/disk_image.md).

## 10. Sai lầm thường gặp

- **Đọc `MB` của parted thành MiB.** `12288MB` kết thúc ở byte 12288262144, và 1024 MB cho phân vùng EFI chỉ là 976 MiB (mục 5).
- **Tưởng `mkpart ... fat32` tạo filesystem.** Nó chỉ chọn một byte type, ở đây là `0c` (mục 4).
- **Chạy `fdisk a` trên bảng đã có cờ boot.** Lệnh này bật tắt, nên có thể ra hai partition cùng cờ boot (mục 3).
- **Coi mã thoát 1 của fdisk là ghi hỏng.** Trên loop device không có `--partscan`, bảng đã ghi xong, chỉ có bước báo kernel thất bại (mục 8.1).
- **Đọc CHS để tìm partition.** Ba công cụ ghi ba giá trị CHS cho cùng một sector. Chỉ LBA đầu và số sector là đúng (mục 2.1).
- **Nhân bản image rồi mong các ổ khác nhau.** Disk signature nằm trong image, và Windows để ổ trùng signature offline (mục 9.1).
- **Dùng MBR cho ổ lớn hơn 2 TiB.** Mỗi trường chỉ có 32 bit. Dùng GPT (mục 6).
- **Đổi ổ GPT về MBR bằng cách xoá phần đầu.** Header GPT dự phòng ở cuối ổ vẫn còn (mục 7).
- **Coi `PartitionCount` của Windows là số partition.** Với MBR đó là 4 ô, phải đếm ô có type khác 0 (mục 9.2).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Linux | Windows |
|:---|:---|:---|
| Xem bảng | `sfdisk -d /dev/sdb`, `parted /dev/sdb unit s print` | `IOCTL_DISK_GET_DRIVE_LAYOUT_EX` |
| Lưu và khôi phục bảng | `sfdisk -d /dev/sdb > t.sfdisk`, `sfdisk /dev/sdb < t.sfdisk` | `IOCTL_DISK_SET_DRIVE_LAYOUT_EX` |
| Đổi type | `fdisk` lệnh `t`, `sfdisk --part-type /dev/sdb 1 7` | diskpart `set id=07` |
| Đặt cờ boot | `sfdisk --activate /dev/sdb 2`, `parted ... set 2 boot on` | diskpart `active` |
| Disk signature | `sfdisk --disk-id /dev/sdb`, `blkid -p` (PTUUID) | diskpart `uniqueid disk`, `Mbr.Signature` |
| Kiểm tra căn chỉnh | `parted /dev/sdb align-check optimal 1` | |
| Bảng dạng JSON | `sfdisk -J /dev/sdb` | |

</div>

- **MBR**: sector 0, boot code 0-439, signature 440-443, bốn entry 16 byte từ byte 446, `55 AA` ở byte 510.
- **Entry**: cờ boot ở byte 0, type ở byte 4, LBA đầu ở byte 8-11, số sector ở byte 12-15, little-endian. Bỏ qua CHS.
- **USB MDD**: p1 `07` từ sector 32768, p2 `ef` có cờ boot từ sector 24000512, p3 `83` từ sector 25999360. Trước p1 là 16 MiB trống cho U-Boot.
- **GPT**: MBR bảo vệ type `ee`, header ở LBA 1, mảng entry ở LBA 2-33, bản dự phòng ở cuối ổ, LBA 64 bit.

## 12. Nguồn tham khảo

- UEFI 2.10: [Legacy MBR và partition record](https://uefi.org/specs/UEFI/2.10/05_GUID_Partition_Table_Format.html#legacy-master-boot-record-mbr) (bố cục sector 0, UEFI bỏ qua cờ boot và CHS), [Protective MBR](https://uefi.org/specs/UEFI/2.10/05_GUID_Partition_Table_Format.html#protective-mbr), [GPT header](https://uefi.org/specs/UEFI/2.10/05_GUID_Partition_Table_Format.html#gpt-header), [mảng entry GPT](https://uefi.org/specs/UEFI/2.10/05_GUID_Partition_Table_Format.html#gpt-partition-entry-array).
- Linux kernel v6.8: [`msdos_partition.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/msdos_partition.h#L5-L18) (entry 16 byte), [`msdos.c`](https://github.com/torvalds/linux/blob/v6.8/block/partitions/msdos.c#L610-L654) (kiểm `55 AA`, cờ boot, chuyển sang GPT khi gặp `ee`, đọc signature), [`early-lookup.c`](https://github.com/torvalds/linux/blob/v6.8/block/early-lookup.c#L226-L231) (`root=PARTUUID=`).
- parted 3.4: [`dos.c`](https://sources.debian.org/src/parted/3.4-1/libparted/labels/dos.c/#L1504-L1524) (từ gợi ý ở `mkpart` thành type), [`dos.c`](https://sources.debian.org/src/parted/3.4-1/libparted/labels/dos.c/#L1294-L1301) (signature ngẫu nhiên), [`unit.c`](https://sources.debian.org/src/parted/3.4-1/libparted/unit.c/#L544-L551) (làm tròn với `MB`), [`device.c`](https://sources.debian.org/src/parted/3.4-1/libparted/device.c/#L552-L556) (căn 1 MiB), [`pt-limit.gperf`](https://sources.debian.org/src/parted/3.4-1/libparted/labels/pt-limit.gperf/#L12) (giới hạn 32 bit), [NEWS của parted 3.6](https://sources.debian.org/src/parted/3.6-5/NEWS/#L7-L13) (lệnh `type`).
- util-linux 2.37.2: [`pt-mbr.h`](https://github.com/util-linux/util-linux/blob/v2.37.2/include/pt-mbr.h#L6-L13) (entry), [`fdisk-menu.c`](https://github.com/util-linux/util-linux/blob/v2.37.2/disk-utils/fdisk-menu.c#L590-L613) (mã thoát sau khi ghi), [`context.c`](https://github.com/util-linux/util-linux/blob/v2.37.2/libfdisk/src/context.c#L841-L871) (đọc lại bảng), [`pt-mbr-partnames.h`](https://github.com/util-linux/util-linux/blob/v2.37.2/include/pt-mbr-partnames.h) (tên type).
- U-Boot v2024.10: [`common/spl/Kconfig`](https://github.com/u-boot/u-boot/blob/v2024.10/common/spl/Kconfig#L511-L526) (U-Boot ở sector 0x4000 trên Rockchip), [`config_distro_bootcmd.h`](https://github.com/u-boot/u-boot/blob/v2024.10/include/config_distro_bootcmd.h#L541-L543) (ưu tiên partition có cờ boot).
- Microsoft Learn: [`DRIVE_LAYOUT_INFORMATION_EX`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ns-winioctl-drive_layout_information_ex) (`PartitionCount` là bội số của 4), [`PARTITION_INFORMATION_EX`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdddisk/ns-ntdddisk-_partition_information_ex), [`PARTITION_INFORMATION_MBR`](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ns-winioctl-partition_information_mbr), [`VDS_DISK_OFFLINE_REASON`](https://learn.microsoft.com/en-us/windows/win32/api/vds/ne-vds-vds_disk_offline_reason) (ổ offline vì trùng signature), [Fixing disk signature collisions](https://learn.microsoft.com/en-us/archive/blogs/markrussinovich/fixing-disk-signature-collisions), [Disk partition types](https://learn.microsoft.com/en-us/windows/win32/fileio/disk-partition-types), diskpart [`uniqueid`](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/uniqueid), [`active`](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/active), [`set id`](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/set-id).
- MDD, umbrella repo commit `676c9979`: `scripts/make_disk.sh`, `scripts/gen_dd.sh`; khoảng trống 16 MiB thay cho `8MB` từ commit `466a9c63`. DTK commit `4dbac5b3`: `DDFlash.cpp`. Bản chép nằm trong [`../block_device/code/`](../block_device/code/). Repo OPD commit `8b74f7fe`: `fs/firmware/rock-5b-plus/make_boot.sh`, `fs/firmware/a80r/make_boot.sh`, chép nguyên văn vào [`code/opd/`](code/opd/).
