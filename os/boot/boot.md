# Quá trình boot (boot process)

> Note này đọc sau [block_device.md](../../filesystem/block_device/block_device.md) và [partition.md](../../filesystem/partition/partition.md), nhất là phần về MBR, type `ef`, cờ boot và khoảng trống 16 MiB trước p1. Điều đáng ngạc nhiên nhất: cờ boot mà MDD đặt trên p2 không được ai trong chuỗi boot của MDD đọc. BIOS chỉ kiểm hai byte `55 AA`, boot code của GRUB nhảy thẳng tới sector ghi ở byte `0x5C`, còn đặc tả UEFI cấm firmware dùng cờ này. Lab xoá cờ boot, và USB vẫn boot được cả hai đường.
>
> Số đo là output thật. Máy đo là Ubuntu 22.04.5, kernel 6.8, Docker 29.9, QEMU 6.2 với KVM, SeaBIOS 1.15.0, OVMF 2022.02, parted 3.4. Lab cần root chạy trong container `ubuntu:24.04` với GRUB 2.12, đúng bản GRUB của hệ điều hành trên USB. Lab [`code/mdd_boot/`](code/mdd_boot/) dùng kernel 6.17 và initrd thật lấy từ squashfs của MDD (OPD 3.4.0.2051). `make_boot.sh` và các file lấy từ squashfs được chép nguyên văn vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

**Quá trình boot** là một chuỗi chương trình nhỏ, chương trình trước nạp chương trình sau, từ firmware trên bo mạch tới kernel Linux.

> Firmware chạy một chương trình đặt ở chỗ cố định trên ổ: sector 0 với BIOS, một file trên phân vùng EFI với UEFI. Chương trình đó tìm GRUB, rồi GRUB đọc `grub.cfg` để tìm kernel và initrd. USB MDD đặt sẵn cả hai đường, nên boot được trên máy lạ mà không phải cài gì lên máy đó.

Ba điều quan trọng nhất:

- **Là gì**: hai đường khởi động. Đường BIOS (legacy) đi qua MBR và khoảng trống ngay sau nó. Đường UEFI đi qua một file `.efi` trên phân vùng EFI (EFI System Partition, ESP). Hai đường gặp nhau ở `grub.cfg` (mục 2).
- **Để làm gì**: USB MDD phải boot trên máy cũ chỉ có BIOS, máy mới chỉ có UEFI, và máy bật Secure Boot (mục 8.1).
- **Vì sao phải hiểu kỹ**: mỗi mắt xích có điều kiện riêng. Thiếu khoảng trống sau MBR thì GRUB không cài được cho BIOS. Sai tên file EFI thì UEFI không thấy USB. Thiếu chữ ký thì Secure Boot chặn. Ghi tên ổ cố định thì máy khác boot sai ổ.

## 2. Hai đường boot

Hình dưới đặt hai chuỗi boot lên bố cục của USB MDD. Mỗi khối mang màu của vùng trên ổ chứa nó.

<p align="center">
  <img src="images/boot_paths.svg" alt="Hai chuỗi boot của USB MDD: BIOS đi từ firmware qua boot.img ở LBA 0 và core.img ở LBA 1-114 tới grub.cfg trên p2; UEFI đi từ firmware qua BOOTX64.EFI (shim) và grubx64.efi trong EFI/BOOT trên p2 tới cùng grub.cfg; grub.cfg tìm p3 bằng file MetaDefender_Live rồi nạp vmlinuz và initrd trong /current">
</p>

<div align="center">

| Bước | Nằm ở đâu trên USB | Ai nạp nó |
|:---|:---|:---|
| `boot.img` | Sector 0 (MBR) | BIOS |
| `core.img` | Sector 1 tới 114, trong khoảng trống trước p1 | `boot.img` |
| `BOOTX64.EFI` (shim), `grubx64.efi` | `EFI/BOOT/` trên p2 | Firmware UEFI |
| Module GRUB, `grub.cfg` | `/boot/grub/` trên p2 | GRUB của cả hai đường |
| `vmlinuz`, `initrd` | `/current/` trên p3 | Lệnh `linux` và `initrd` trong `grub.cfg` |

</div>

## 3. Đường BIOS

### 3.1. MBR và boot.img

BIOS đọc sector 0 của ổ vào địa chỉ `0x7c00`, kiểm hai byte cuối có phải `55 AA` không, rồi chạy nó. Lab [`code/boot_flag/`](code/boot_flag/) xoá hai byte đó, và SeaBIOS báo `Boot failed: not a bootable disk` rồi chuyển sang thiết bị khác.

`grub-install --target=i386-pc` ghi `boot.img` của GRUB vào sector 0 nhưng giữ nguyên bảng partition và disk signature. Lab [`code/grub_disk/`](code/grub_disk/) chạy đúng lệnh `grub-install` của `make_boot.sh` trên một ổ nhỏ có bố cục giống USB MDD, rồi so sector 0 trước và sau:

```bash
code/grub_disk/run.sh
# -> == sector 0 (MBR) after grub-install
# ->   0x000-0x002: eb 63 90 (jmp short to 0x065)
# ->   0x003-0x059 kept from the old sector 0: yes
# ->   0x05c-0x063 (kernel_sector): 01 00 00 00 00 00 00 00
# ->   0x1b8-0x1fd kept from the old sector 0 (disk signature, partition table): yes
# ->   0x1fe-0x1ff: 55 aa
```

Lệnh nhảy ở đầu sector bỏ qua phần giữa. 8 byte ở `0x5C`, gọi là `kernel_sector`, là số sector mà `boot.img` sẽ đọc tiếp, ở đây là sector 1. `boot.img` chỉ đọc đúng một sector đó rồi nhảy vào. Nó không đọc bảng partition, và không nhìn cờ boot.

### 3.2. core.img trong khoảng trống

Phần còn lại của GRUB cho BIOS là `core.img`, chứa đủ code để đọc filesystem FAT và bảng MBR. `grub-install` nhúng nó vào khoảng trống giữa MBR và partition đầu tiên:

```bash
code/grub_disk/run.sh
# -> == sectors after the MBR, up to p1 at sector 32768
# ->   non-zero sectors: 1-114
# ->   sectors 2048-32767: all zero
# ->   blocklist in sector 1: start 2 count 113 segment 0x0820
```

`core.img` dài 57 sector. GRUB ghi thêm 57 sector mã sửa lỗi Reed-Solomon ngay sau, để vẫn boot được khi vài sector bị ghi đè. Sector 1 chứa danh sách các sector cần đọc tiếp (blocklist): bắt đầu từ sector 2, đọc 113 sector. USB MDD chỉ dùng 114 sector đầu của khoảng trống 16 MiB. Phần còn lại dành cho U-Boot của board ARM (mục 8.2 của [partition.md](../../filesystem/partition/partition.md)).

Khoảng trống quá nhỏ thì `grub-install` từ chối. Lab cho p1 bắt đầu ở sector 34:

```bash
code/grub_disk/run.sh
# -> == p1 starts at sector 34: grub-install --target=i386-pc
# ->   grub-install: warning: your embedding area is unusually small.  core.img won't fit in it..
# ->   grub-install: error: will not proceed with blocklists.
```

Với p1 ở sector 63, như các công cụ chia partition đời cũ, `grub-install` vẫn chạy được nhưng phải bớt phần mã sửa lỗi. Từ sector 2048 trở đi thì luôn đủ chỗ.

### 3.3. Từ core.img tới grub.cfg

`core.img` mang sẵn đường dẫn tới thư mục GRUB, gọi là prefix. `grub-install` ghi prefix là `(,msdos2)/boot/grub`: partition thứ hai trên chính ổ vừa boot, không ghi tên ổ. Lab boot cùng ổ bằng SeaBIOS và in giá trị GRUB thấy lúc chạy:

```bash
code/grub_disk/run.sh
# -> == BIOS boot (SeaBIOS)
# ->   Booting from Hard Disk...
# ->   grub: platform=pc
# ->   grub: prefix=(hd0,msdos2)/boot/grub root=hd0,msdos2
# ->   grub: /MetaDefender_Live is on hd0,msdos3
```

Tên ổ `hd0` do GRUB điền lúc chạy, từ số ổ mà BIOS truyền vào. Từ prefix, GRUB nạp thêm module rồi đọc `grub.cfg` trong cùng thư mục (mục 6).

## 4. Đường UEFI

### 4.1. Phân vùng EFI

Firmware UEFI không chạy code trong MBR. Nó đọc bảng partition, tìm phân vùng EFI, và đọc filesystem FAT trên đó. Trên ổ MBR, phân vùng EFI là partition có type `ef`. Trên ổ GPT, đó là partition có GUID `C12A7328-F81F-11D2-BA4B-00A0C93EC93B`. Firmware phải đọc được FAT12, FAT16 và FAT32. p2 của USB MDD là FAT32 type `ef`.

Đặc tả cho phép firmware dùng cả partition FAT không mang type của ESP. Lab đổi type của p2 sang `0c`, và OVMF vẫn boot. Đây là hành vi của OVMF, không phải luật chung, nên type `ef` vẫn là cách chắc chắn.

### 4.2. File mặc định cho ổ rời

Máy UEFI giữ danh sách cách boot trong NVRAM, mỗi cách là một biến `Boot####` trỏ tới một file `.efi`, theo thứ tự trong `BootOrder`. Cài hệ điều hành lên ổ cứng thường thêm một biến như vậy. USB cắm vào máy lạ thì không có biến nào trỏ tới nó. Đặc tả UEFI giải chuyện này bằng một đường dẫn mặc định: với ổ không kèm tên file, firmware tìm `\EFI\BOOT\BOOTX64.EFI` trên máy x86 64 bit.

`grub-install --removable` ghi GRUB vào đúng đường dẫn đó và không đụng tới NVRAM. Lab boot bằng OVMF với NVRAM trống, rồi đổi tên `BOOTX64.EFI` để thấy điều ngược lại:

```bash
code/grub_disk/run.sh
# -> == UEFI boot (OVMF, empty NVRAM)
# ->   BdsDxe: starting Boot0002 "UEFI QEMU HARDDISK QM00001 " from PciRoot(0x0)/Pci(0x1,0x1)/Ata(Primary,Master,0x0)
# ->   grub: platform=efi
# ->   grub: /MetaDefender_Live is on hd0,msdos3
# -> == UEFI boot, EFI/BOOT/BOOTX64.EFI renamed
# ->   BdsDxe: failed to load Boot0002 "UEFI QEMU HARDDISK QM00001 " from PciRoot(0x0)/Pci(0x1,0x1)/Ata(Primary,Master,0x0): Not Found
# ->   Start PXE over IPv4.
```

OVMF tự tạo một mục boot cho mỗi ổ, không kèm tên file, rồi tìm file mặc định trên ổ đó. Thiếu file thì nó báo `Not Found` và chuyển sang boot qua mạng.

### 4.3. Secure Boot và shim

Khi bật Secure Boot, firmware chỉ chạy file `.efi` có chữ ký hợp lệ với khoá trong NVRAM. Máy bán ra thường chỉ mang khoá của Microsoft. Lab boot thử GRUB tự build, không ký, và firmware chặn nó:

```bash
code/grub_disk/run.sh
# -> == UEFI boot, Secure Boot on (OVMF secboot, Microsoft keys)
# ->   BdsDxe: failed to load Boot0001 "UEFI QEMU HARDDISK QM00001 " from PciRoot(0x0)/Pci(0x1F,0x2)/Sata(0x0,0xFFFF,0x0): Access Denied
```

Ubuntu giải bằng shim, một bootloader nhỏ do Microsoft ký. Shim mang khoá của Canonical và chỉ chạy GRUB do Canonical ký. GRUB đó lại chỉ nạp kernel do Canonical ký. Trên USB MDD, `BOOTX64.EFI` chính là shim, và `grubx64.efi` nằm ngay cạnh nó:

```bash
code/mdd_boot/run.sh <mdd-drive-root>
# -> == who signed each stage (sbverify --list)
# ->   efi/EFI/BOOT/BOOTX64.EFI: Microsoft Windows UEFI Driver Publisher
# ->   efi/EFI/BOOT/grubx64.efi: Canonical Ltd. Secure Boot Signing (2022 v1)
# ->   os/current/vmlinuz: Canonical Ltd. Secure Boot Signing (2022 v1)
```

Với chuỗi này, lab boot được USB MDD trên OVMF bật Secure Boot, và kernel ghi `secureboot: Secure boot enabled`. Initrd thì không được kiểm chữ ký.

## 5. Cờ boot

Cờ boot (byte `80` ở đầu entry, xem mục 3 của [partition.md](../../filesystem/partition/partition.md)) chỉ có tác dụng với boot code kiểu cũ: code duyệt bảng partition, tìm partition có cờ, rồi nạp sector đầu của partition đó. Lab [`code/boot_flag/`](code/boot_flag/) boot đoạn code 75 byte mà `parted` ghi vào MBR, trên một ổ có hai partition:

```bash
code/boot_flag/run.sh
# -> == boot flag on p2
# ->   VBR of partition 2
# -> == boot flag on p1
# ->   VBR of partition 1
# -> == no boot flag
# ->   Booting from Hard Disk...
# ->   (still running after 10 s, killed)
```

Cờ đặt ở đâu thì code nạp partition đó. Không có cờ thì code đứng yên mãi. Chuỗi boot của MDD thì không cần cờ: lab xoá cờ trên mọi partition, và cả đường BIOS lẫn UEFI in ra đúng những dòng như trước. MDD vẫn đặt cờ trên p2 ([`make_disk.sh`, dòng 166-167](../../filesystem/block_device/code/mdd/scripts/make_disk.sh#L166-L167)). Tài liệu của một số hãng, như [Oracle Solaris](https://docs.oracle.com/en/operating-systems/solaris/oracle-solaris/11.4/auto-install/x86-system-will-not-boot-install.html), ghi rằng có BIOS không boot ổ nào thiếu partition có cờ, nên đặt cờ là cách an toàn.

## 6. GRUB và grub.cfg

`grub.cfg` là script của GRUB. Các lệnh mà cấu hình của MDD dùng:

<div align="center">

| Lệnh | Tác dụng |
|:---|:---|
| `search --file /X --set=root` | Tìm partition chứa file `/X`, ghi tên nó vào biến `root` |
| `search --fs-uuid U` | Tìm partition có filesystem mang UUID `U` |
| `source /file` | Chạy file như thể nó nằm trong script, biến tạo ra được giữ lại |
| `configfile /file` | Chạy file như một cấu hình mới, biến tạo ra mất khi xong |
| `linux /vmlinuz args` | Nạp kernel, phần còn lại của dòng thành cmdline |
| `initrd /initrd` | Nạp initrd vào bộ nhớ cho kernel |

</div>

Đường dẫn không ghi tên ổ thì tính theo biến `root`. Vì vậy `grub.cfg` chỉ cần tìm đúng partition một lần, rồi mọi đường dẫn sau đều tương đối. Lab dùng đúng mấy dòng đầu trong cấu hình của MDD, và GRUB tìm ra p3 qua file đánh dấu trên cả hai đường (mục 3.3).

## 7. Kernel và initrd

Lệnh `linux` của GRUB nạp kernel vào bộ nhớ và ghi vị trí của cmdline vào header của kernel. Lệnh `initrd` nạp initrd rồi ghi vị trí và kích thước của nó vào cùng header. Kernel không cần đọc ổ để lấy hai thứ này. Kernel giải nén initrd thành filesystem đầu tiên trong RAM, rồi chạy `/init` trong đó.

Tham số nào trên cmdline mà kernel không hiểu thì được chuyển cho init. Tham số có dấu `=` thành biến môi trường của init. Với initrd của Ubuntu, `boot=live` làm `/init` chạy live-boot. Live-boot gắn squashfs làm lớp chỉ đọc, và nếu có `persistence` thì tìm partition mang nhãn `persistence` để làm lớp ghi. Lab [`code/mdd_boot/`](code/mdd_boot/) boot kernel và initrd thật của MDD, và thay squashfs 2 GB bằng một hệ thống tí hon in ra những gì nó thấy:

```bash
code/mdd_boot/run.sh <mdd-drive-root>
# -> == BIOS boot (SeaBIOS)
# ->   init: booted through BIOS, kernel 6.17.0-42-generic
# ->   init: fs_uuid from the environment = 06fd1aef-8452-4fde-8186-57a15ed514d4
# ->   init: /run/live/persistence/sda3  ext4  /dev/sda3
# ->   init: /  overlay  overlay
# ->   init:     lowerdir=/run/live/rootfs/filesystem.squashfs/
# ->   init:     upperdir=/run/live/persistence/sda3/rw
# ->   init:     workdir=/run/live/persistence/sda3/work
# ->   init: loop0 backing file = /run/live/persistence/sda3/current/filesystem.squashfs
```

Thư mục gốc `/` là một overlay. Lớp dưới là squashfs trong `/current` của p3, lớp trên là thư mục `rw` cũng trên p3. Mọi thay đổi lúc chạy rơi vào lớp trên, còn squashfs không bao giờ bị sửa.

## 8. Ứng dụng trên Linux (MDD)

### 8.1. Một USB boot được trên BIOS lẫn UEFI

**Bài toán.** USB MDD được cắm vào máy lạ: máy cũ chỉ có BIOS, máy mới chỉ có UEFI, có máy bật Secure Boot. Không có bước cài đặt nào chạy trên máy đó, và NVRAM của máy không có mục nào trỏ tới USB.

**Cách làm.**

- **Chừa chỗ cho cả hai đường.** `make_disk.sh` chừa 16 MiB trước p1 và đặt p2 là FAT32 type `ef` ([dòng 145-169](../../filesystem/block_device/code/mdd/scripts/make_disk.sh#L145-L169)). Đường BIOS chỉ dùng 114 sector của khoảng trống đó.
- **Cài GRUB từ chính hệ điều hành của USB.** `make_boot.sh` chroot vào squashfs, rồi chạy `grub-install` hai lần ([dòng 23-33](code/mdd/scripts/make_boot.sh#L23-L33)). Lần đầu `--target=i386-pc` cho BIOS. Lần sau `--target=x86_64-efi --removable` cho UEFI, ghi shim và GRUB đã ký vào `EFI/BOOT/` mà không đụng NVRAM. Vì chạy trong squashfs, GRUB, shim và kernel cùng là bản của Ubuntu 24.04.
- **Một cấu hình chung.** Hai GRUB đọc cùng `/boot/grub/grub.cfg` trên p2, chép từ `grub-default.cfg` ([dòng 44-46](code/mdd/scripts/make_boot.sh#L44-L46)).

Lab [`code/mdd_boot/`](code/mdd_boot/) chạy chính `make_boot.sh` của MDD, rồi boot cùng một ổ qua SeaBIOS, OVMF, và OVMF bật Secure Boot. Cả ba lần đều tới được init.

### 8.2. Tìm partition không theo tên ổ

**Bài toán.** Cùng một USB, GRUB có thể thấy là `hd0` hay `hd1`, Linux thấy là `sda` hay `sdb`, tuỳ máy và tuỳ cổng cắm. `grub.cfg` và cmdline không thể ghi tên ổ cố định.

**Cách làm.**

- **GRUB tìm p3 bằng file đánh dấu.** `make_boot.sh` tạo file `MetaDefender_Live` trên p3 ([dòng 41-42](code/mdd/scripts/make_boot.sh#L41-L42)). `grub-default.cfg` tìm partition chứa file đó ([dòng 15-17](code/mdd/squashfs/boot/grub/grub-default.cfg#L15-L17)).
- **Đọc thông tin từ chính p3.** Cấu hình `source` hai file `/fs_uuid` và `/fs_label` mà `make_disk.sh` ghi lúc build, rồi kiểm UUID ([dòng 35-41](code/mdd/squashfs/boot/grub/grub-default.cfg#L35-L41)). Phải dùng `source` chứ không dùng `configfile`, để biến còn lại sau khi đọc (mục 6).
- **Kernel tìm p3 theo nhãn.** Cmdline mang `persistence-label=persistence`, nên live-boot tìm lớp ghi theo nhãn filesystem chứ không theo tên thiết bị ([dòng 167-174](code/mdd/squashfs/boot/grub/grub-default.cfg#L167-L174)).

Cấu hình còn chọn initrd theo dung lượng RAM ([dòng 152-165](code/mdd/squashfs/boot/grub/grub-default.cfg#L152-L165)). Với 2 GiB RAM trong lab, kernel báo `Freeing initrd memory: 66972K`, đúng kích thước của `initrd-small`.

### 8.3. Giữ thay đổi trên hệ điều hành chỉ đọc

**Bài toán.** Hệ điều hành của MDD là một file squashfs chỉ đọc, nên kiểm tra được và thay được nguyên khối. Nhưng cấu hình, log và gói MDD cài lúc boot phải còn sau khi tắt máy.

**Cách làm.** p3 mang nhãn `persistence` và có file `persistence.conf` chỉ một dòng `/ union` ([`make_disk.sh`, dòng 226-251](../../filesystem/block_device/code/mdd/scripts/make_disk.sh#L226-L251)). Cmdline có `persistence persistence-label=persistence`. Live-boot vì vậy dựng `/` thành overlay với lớp ghi là `rw` trên p3 (mục 7). Lab ghi một file lúc boot qua BIOS, rồi đọc lại được file đó ở lần boot qua UEFI. Lớp ghi này chính là `/os/rw` mà dpkg dùng để ghi gói MDD (mục 9.1 của [dpkg.md](../linux/dpkg/dpkg.md)).

### 8.4. Nâng cấp và giữ bản cũ

**Bài toán.** Phải thay kernel, initrd và squashfs trên USB mà không ghi lại cả USB, đồng thời giữ bản đang chạy để quay lại, và giữ bản xuất xưởng để khôi phục.

**Cách làm.**

- **Mỗi bản hệ điều hành là một thư mục trên p3.** Thư mục chứa `vmlinuz`, `initrd` và `filesystem.squashfs`. `grub.cfg` luôn boot `/current`. Lúc build, `factory/`, `current/` và `previous/` là hard link tới cùng các file ([`make_disk.sh`, dòng 297-329](../../filesystem/block_device/code/mdd/scripts/make_disk.sh#L297-L329)), nên ba thư mục chỉ tốn chỗ một lần. Lab đo được mỗi file có 3 link và cùng một inode.
- **Đổi tên thư mục để nâng cấp.** Bản mới được giải nén vào `/os/stage` ([`stage-upgrade-next.sh`, dòng 49-60](code/mdd/squashfs/scripts/opd-scripts/stage-upgrade-next.sh#L49-L60)). Máy dùng `kexec` để nạp thẳng kernel của bản mới từ Linux, bỏ qua firmware và GRUB ([`kload.sh`, dòng 62-64](code/mdd/squashfs/scripts/opd-scripts/kload.sh#L62-L64)). Trong lần boot đó, `init-apply-pkg.sh` đổi `current` thành `previous` và `stage` thành `current` ([dòng 20-23](code/mdd/squashfs/scripts/opd-scripts/init-apply-pkg.sh#L20-L23)). Sau đó nó chạy lại `make_boot.sh` của bản mới để cài lại GRUB ([dòng 41-50](code/mdd/squashfs/scripts/opd-scripts/init-apply-pkg.sh#L41-L50)).
- **Khôi phục.** `grub-recovery.cfg` boot thẳng `/factory` ([dòng 7-14](code/mdd/squashfs/boot/grub/grub-recovery.cfg#L7-L14)).

Phần nâng cấp được đọc từ code, lab không chạy luồng này.

## 9. Sai lầm thường gặp

- **Tin rằng cờ boot quyết định USB có boot được không.** GRUB trên BIOS và firmware UEFI đều bỏ qua nó (mục 5).
- **Để p1 bắt đầu quá sớm.** `core.img` cần chỗ ngay sau MBR. p1 ở sector 34 thì `grub-install` từ chối (mục 3.2).
- **Cài GRUB cho UEFI mà không có `--removable`.** Lệnh ghi mục boot vào NVRAM của máy đang chạy lệnh. Máy khác không có mục đó và chỉ tìm file mặc định (mục 4.2).
- **Đặt file EFI sai tên hay sai thư mục.** Firmware báo `Not Found` rồi chuyển sang boot mạng (mục 4.2).
- **Dùng GRUB tự build trên máy bật Secure Boot.** Firmware từ chối với `Access Denied`. Dùng shim và GRUB đã ký (mục 4.3).
- **Ghi tên ổ cố định vào `grub.cfg` hay cmdline.** Tên đổi theo máy. Tìm theo file đánh dấu, UUID hay nhãn (mục 8.2).
- **Dùng `configfile` để đọc file biến.** Biến mất khi file chạy xong. Dùng `source` (mục 6).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Cài GRUB cho BIOS lên USB | `grub-install --target=i386-pc --boot-directory=/mnt/esp/boot /dev/sdb` |
| Cài GRUB cho UEFI lên USB | `grub-install --target=x86_64-efi --efi-directory=/mnt/esp --boot-directory=/mnt/esp/boot --removable` |
| Xem sector mà `boot.img` sẽ đọc | 8 byte ở offset 92 của sector 0: `od -An -tx1 -j 92 -N 8` |
| Đặt, bỏ cờ boot | `sfdisk --activate disk.img 2`, `sfdisk --activate disk.img -` |
| Xem ai ký file EFI | `sbverify --list EFI/BOOT/BOOTX64.EFI` |
| Boot thử ổ ảo qua BIOS | `qemu-system-x86_64 -nographic -drive file=disk.img,format=raw` |
| Boot thử qua UEFI | Thêm `OVMF_CODE_4M.fd` làm pflash và một bản sao `OVMF_VARS_4M.fd` |
| Xem cmdline và initrd đã nạp | `cat /proc/cmdline`, `dmesg` lọc `Freeing initrd` |

</div>

- **BIOS**: sector 0 có `55 AA`, `boot.img` đọc sector ghi ở `0x5C`, `core.img` trong khoảng trống, rồi `/boot/grub` trên p2.
- **UEFI**: phân vùng FAT type `ef`, file `\EFI\BOOT\BOOTX64.EFI`, với Secure Boot là shim rồi GRUB đã ký.
- **MDD**: hai đường gặp nhau ở `grub.cfg` trên p2, tìm p3 bằng `MetaDefender_Live`, boot `/current` với `boot=live` và `persistence`.

## 11. Nguồn tham khảo

- UEFI 2.10: [Removable Media Boot Behavior](https://uefi.org/specs/UEFI/2.10/03_Boot_Manager.html#removable-media-boot-behavior) (`\EFI\BOOT\BOOTX64.EFI`), [Boot Manager](https://uefi.org/specs/UEFI/2.10/03_Boot_Manager.html#boot-manager-programming) (biến `Boot####`), [Legacy MBR](https://uefi.org/specs/UEFI/2.10/05_GUID_Partition_Table_Format.html#legacy-master-boot-record-mbr) (firmware không chạy code MBR, không dùng cờ boot), [System partition](https://uefi.org/specs/UEFI/2.10/13_Protocols_Media_Access.html#number-and-location-of-system-partitions).
- GRUB 2.12: [`boot.S`](https://sources.debian.org/src/grub2/2.12-1~bpo12+1/grub-core/boot/i386/pc/boot.S/#L185-L194) (`kernel_sector`), [`setup.c`](https://sources.debian.org/src/grub2/2.12-1~bpo12+1/util/setup.c/#L507-L519) (nhúng `core.img`, Reed-Solomon), [`msdos.c`](https://sources.debian.org/src/grub2/2.12-1~bpo12+1/grub-core/partmap/msdos.c/#L292-L345) (vùng nhúng sau MBR), [`grub-install.c`](https://sources.debian.org/src/grub2/2.12-1~bpo12+1/util/grub-install.c/#L1300-L1322) (`--removable`), [manual](https://sources.debian.org/src/grub2/2.12-1~bpo12+1/docs/grub.texi/) (`search`, `source`, `configfile`, `linux`).
- SeaBIOS 1.15.0: [`boot.c`](https://github.com/coreboot/seabios/blob/rel-1.15.0/src/boot.c#L877-L914) (đọc sector 0, kiểm `55 AA`). EDK2 edk2-stable202202: [`BmBoot.c`](https://github.com/tianocore/edk2/blob/edk2-stable202202/MdeModulePkg/Library/UefiBootManagerLib/BmBoot.c#L1043-L1156) (tìm file mặc định trên ổ).
- shim 15.8: [`shim.h`](https://github.com/rhboot/shim/blob/15.8/shim.h#L71-L74) (nạp `grubx64.efi` cạnh shim). [Ubuntu Secure Boot](https://documentation.ubuntu.com/security/security-features/platform-protections/secure-boot/).
- Linux v6.8: [`boot.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/arch/x86/boot.rst?plain=1#L544-L562) (bootloader ghi initrd và cmdline vào header), [`kernel-parameters.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/kernel-parameters.rst?plain=1#L12-L16) (tham số lạ chuyển cho init), [`ramfs-rootfs-initramfs.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ramfs-rootfs-initramfs.rst?plain=1#L94-L102) (`/init` của initramfs).
- live-boot 1:20210208: [`live-boot(7)`](https://manpages.debian.org/bullseye/live-boot-doc/live-boot.7.en.html), [`persistence.conf(5)`](https://manpages.debian.org/bullseye/live-boot-doc/persistence.conf.5.en.html), [`9990-misc-helpers.sh`](https://sources.debian.org/src/live-boot/1:20210208/components/9990-misc-helpers.sh/#L1386-L1388) (lớp `rw` và `work`). parted 3.4: [`dos.c`](https://sources.debian.org/src/parted/3.4-1/libparted/labels/dos.c/#L38-L53) (boot code 75 byte).
- MDD, umbrella repo commit `676c9979`: `scripts/make_boot.sh`. Từ squashfs `os/live/filesystem-x86_64.squashfs` của repo `fs` commit `1fb07156`: `boot/grub/grub-default.cfg`, `boot/grub/grub-recovery.cfg`, `scripts/opd-scripts/init-apply-pkg.sh`, `kload.sh`, `stage-upgrade-next.sh`, `trigger-upgrade.sh`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/). `make_disk.sh` dùng bản chép trong [block_device](../../filesystem/block_device/code/mdd/scripts/make_disk.sh).
