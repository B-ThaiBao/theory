# dpkg (Debian package manager)

> Note này đọc sau [cmake.md](../../../languages/cpp/cmake/cmake.md), mục 7.2 về cấu trúc gói `.deb` và mục 8.4 về gói của MDD. Điều đáng ngạc nhiên nhất: với dpkg, "đã cài" chỉ là một đoạn `Status:` trong file `/var/lib/dpkg/status`. Trên USB MDD, file đó nằm trong lớp ghi `/os/rw`. Data reset, nâng cấp hệ điều hành hay factory reset xoá lớp này, và dpkg quên MDD dù file `.deb` vẫn còn trên ổ. Vì vậy MDD chạy `dpkg -i` ở mọi lần boot.
>
> Số đo là output thật. Phía USB chạy trong container `ubuntu:24.04` với dpkg 1.22.6, đúng bản trên hệ điều hành của USB. Phía build chạy trong image `opswat-ubuntu:22.04` với dpkg 1.21.1, chỉ cho lệnh `dpkg-deb -R`. Máy đo là Ubuntu 22.04.5, kernel 6.8, Docker 29.9. Các lab về hành vi cũng chạy trên `ubuntu:22.04` và cho cùng kết quả. Lab nằm trong [`code/`](code/), gói đồ chơi dựng bằng [`mkdeb.sh`](code/mkdeb.sh). Script MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

**dpkg** là công cụ cài, nâng cấp và gỡ gói `.deb` trên Debian và Ubuntu. Nó giữ một cơ sở dữ liệu ghi gói nào đang cài, version nào, gồm những file nào.

> `dpkg -i` gồm hai pha: giải nén file rồi cấu hình gói. Quanh hai pha đó, dpkg gọi script của gói cũ và gói mới xen kẽ nhau, và ghi trạng thái của từng bước vào cơ sở dữ liệu. Cài, bỏ qua hay từ chối đều dựa trên version trong file control so với version đã ghi.

Ba điều quan trọng nhất:

- **Là gì**: chương trình mức thấp bên dưới `apt`. `apt` lo tải gói và giải quyết phụ thuộc, còn dpkg chỉ làm việc với file `.deb` có sẵn trên máy.
- **Để làm gì**: USB MDD cài chính MDD, MetaDefender Core và một số gói Ubuntu bằng `dpkg -i` lúc boot (mục 9).
- **Vì sao phải hiểu kỹ**: thứ tự script, cách giữ file cấu hình, thứ tự version và hai cờ `--refuse-downgrade`, `--skip-same-version` quyết định USB chạy bản MDD nào sau mỗi lần boot.

## 2. Hai pha cài đặt

`dpkg -i x.deb` bằng `dpkg --unpack x.deb` cộng `dpkg --configure`. Pha unpack chạy các script quanh việc giải nén, và chép file của gói vào filesystem. Pha configure xử lý file cấu hình rồi chạy script sau khi cài. Giữa hai pha, gói ở trạng thái `unpacked`: file đã nằm trên đĩa nhưng gói chưa sẵn sàng.

Trạng thái của gói nằm ở dòng `Status:` trong `/var/lib/dpkg/status`. Một gói đi qua các trạng thái sau:

<div align="center">

| Trạng thái | Nghĩa |
|:---|:---|
| `not-installed` | Chưa có gì của gói trên máy |
| `half-installed` | Đang giải nén, hay giải nén bị dở |
| `unpacked` | File đã giải nén, chưa cấu hình |
| `half-configured` | Đang cấu hình, hay script cấu hình bị lỗi |
| `installed` | Đã cài xong |
| `config-files` | Đã gỡ, chỉ còn file cấu hình |

</div>

Nhờ trạng thái này, dpkg biết phải làm tiếp gì sau một lần cài dở, như khi script lỗi hay máy mất điện (mục 3.2).

## 3. Maintainer script

Gói có thể mang bốn script, gọi chung là maintainer script: `preinst`, `postinst`, `prerm`, `postrm`. dpkg gọi chúng với đối số cho biết đang làm gì. Hình dưới là thứ tự dpkg chạy script khi nâng cấp một gói, cùng trạng thái dpkg ghi lại ở mỗi bước.

<p align="center">
  <img src="images/upgrade_sequence.svg" alt="Sáu bước của dpkg -i khi nâng cấp từ 1.0 lên 1.1: prerm cũ, preinst mới, giải nén, postrm cũ, cài conffile, postinst mới; cột phải là trạng thái half-configured, half-installed, unpacked, rồi installed">
</p>

Lab [`code/scripts/`](code/scripts/) dựng gói `demo` có bốn script, mỗi script in tên và đối số của nó, rồi nâng cấp từ 1.0 lên 1.1:

```bash
code/scripts/run.sh
# -> Preparing to unpack demo_1.1.deb ...
# ->   >> [1.0] /var/lib/dpkg/info/demo.prerm 'upgrade' '1.1'
# ->   >> [1.1] /var/lib/dpkg/tmp.ci/preinst 'upgrade' '1.0' '1.1'
# -> Unpacking demo (1.1) over (1.0) ...
# ->   >> [1.0] /var/lib/dpkg/info/demo.postrm 'upgrade' '1.1'
# -> Setting up demo (1.1) ...
# ->   >> [1.1] /var/lib/dpkg/info/demo.postinst 'configure' '1.0'
```

Script của bản cũ và bản mới chạy xen kẽ. `preinst` mới chạy từ `tmp.ci`, tức từ gói chưa giải nén. Sau `postrm` của bản cũ thì không quay lại 1.0 được nữa. Các trường hợp khác cũng đo trong cùng lab:

### 3.1. Thứ tự gọi script

<div align="center">

| Lệnh | Script được gọi, theo thứ tự |
|:---|:---|
| `dpkg -i` lần đầu | `preinst install`, giải nén, `postinst configure` với đối số thứ hai rỗng |
| `dpkg -i` từ 1.0 lên 1.1 | `prerm upgrade 1.1` cũ, `preinst upgrade 1.0 1.1` mới, giải nén, `postrm upgrade 1.1` cũ, `postinst configure 1.0` mới |
| `dpkg -i` lại bản 1.0 | Như nâng cấp, với hai version bằng nhau |
| `dpkg -i` từ 1.1 về 1.0 | Cảnh báo `downgrading`, rồi như nâng cấp |
| `dpkg -r` | `prerm remove`, `postrm remove`, còn lại `config-files` |
| `dpkg -P` | `postrm purge`, gói biến mất |

</div>

`postinst` nhận version đã cấu hình trước đó làm đối số thứ hai. Lần cài đầu đối số đó rỗng, và script dùng điều này để biết đây là lần cài đầu (mục 9.3).

### 3.2. Khi script lỗi

Script trả mã khác 0 thì dpkg dừng gói đó. `postinst` lỗi để lại gói ở `half-configured`, và `dpkg -i` thoát với mã 1. `dpkg --configure -a` chạy lại `postinst` cho mọi gói còn dở. Lab còn giết dpkg giữa lúc cài lần đầu để giả mất điện. Gói bị đánh dấu `reinstreq half-installed`, và lần `dpkg -i` sau buộc phải cài lại nó.

## 4. Cơ sở dữ liệu dpkg

Mọi thứ dpkg biết nằm trong `/var/lib/dpkg/`. File `status` có một đoạn cho mỗi gói. Thư mục `info/` giữ danh sách file (`.list`), md5 của từng file (`.md5sums`), danh sách conffile và các maintainer script của gói. Lab [`code/database/`](code/database/) in đoạn của gói `demo`, rồi sửa hai file của gói:

```bash
code/database/run.sh
# -> == stanza of demo in /var/lib/dpkg/status
# ->   Package: demo
# ->   Status: install ok installed
# ->   Version: 1.0
# ->   Conffiles:
# ->    /etc/demo.conf 91d2ca84c525838951f8c9a7620aad47
# -> == dpkg --verify after editing a plain file and the conffile
# ->   ??5?????? c /etc/demo.conf
# ->   ??5??????   /usr/share/demo/data
# -> == dpkg -r demo
# ->   status: deinstall ok config-files
```

`dpkg --verify` so md5 hiện tại với md5 lúc cài, và đánh dấu `c` cho conffile. Sau `dpkg -r`, conffile và `postrm` vẫn ở lại, gói ở trạng thái `config-files` cho tới khi `dpkg -P`. Các lệnh đọc cơ sở dữ liệu hay dùng là `dpkg -s` (trạng thái và version), `dpkg -L` (file của gói) và `dpkg -S` (gói nào sở hữu một file).

## 5. Conffile

Conffile là file cấu hình mà gói khai báo trong danh sách `conffiles`, thường nằm dưới `/etc`. dpkg bảo vệ chỉnh sửa của người dùng trên các file này. File thường của gói thì không được bảo vệ: nâng cấp luôn ghi đè chúng, kể cả khi người dùng đã sửa. Với conffile, quy tắc là:

<div align="center">

| File trên máy | Bản trong gói mới | dpkg làm gì |
|:---|:---|:---|
| Chưa sửa | Đổi | Thay bằng bản mới |
| Đã sửa | Không đổi | Giữ bản đã sửa |
| Đã sửa | Đổi | Hỏi người dùng |

</div>

Câu hỏi đó cần một terminal. Script chạy lúc boot không có terminal, nên dpkg gặp hết input và báo lỗi. Lab [`code/conffile/`](code/conffile/) cài với stdin là `/dev/null`:

```bash
code/conffile/run.sh
# -> == dpkg -i demo_1.2.deb < /dev/null
# -> *** demo.conf (Y/I/N/O/D/Z) [default=N] ? dpkg: error processing package demo (--install):
# ->  end of file on stdin at conffile prompt
# ->    exit 1, status: install ok unpacked 1.2
# ->    left next to it: /etc/demo.conf.dpkg-new
```

Gói kẹt ở `unpacked`, bản mới nằm cạnh file cũ với đuôi `.dpkg-new`. `--force-confold` luôn giữ bản trên máy, `--force-confnew` luôn lấy bản mới, và cả hai không hỏi gì.

## 6. So sánh version

Version của gói Debian có dạng `[epoch:]upstream[-revision]`. dpkg so epoch trước, rồi phần upstream, rồi revision. Trong mỗi phần, nó so lần lượt từng đoạn chữ và từng đoạn số, và đoạn số được so như số chứ không như chuỗi. Dấu `~` đứng trước mọi thứ, kể cả chuỗi rỗng, nên `1.0~rc1` nhỏ hơn `1.0`. Lab [`code/versions/`](code/versions/) so từng cặp bằng `dpkg --compare-versions`, `sort -V` và `sort` thường:

<div align="center">

| Version a | Version b | dpkg | `sort -V` | `sort` |
|:---|:---|:---:|:---:|:---:|
| `4.4.9` | `4.4.11` | < | < | > |
| `4.4.11.999` | `4.4.11.1002` | < | < | > |
| `1.0~rc1` | `1.0` | < | < | > |
| `1:0.9` | `1.0` | > | > | > |
| `2:1.0` | `10.0` | > | < | > |
| `1.0` | `1.0-0` | = | < | < |
| `1.0+b1` | `1.0-1` | > | < | < |
| `2.1.5-1ubuntu6~22.04.4` | `2.1.5-1ubuntu6` | < | < | > |

</div>

Với version kiểu MDD như `4.4.11.1002`, `sort -V` và dpkg cho cùng thứ tự, còn `sort` thường so theo từng ký tự nên sai. `sort -V` khác dpkg ở epoch và ở dấu `-`, mà dpkg hiểu là ranh giới revision. Trong script, cách chắc chắn là `dpkg --compare-versions a lt b`, trả mã 0 khi đúng.

## 7. Cài lại và hạ cấp

Mặc định dpkg không từ chối gì. `dpkg -i` một gói cùng version thì cài lại từ đầu với đủ script. Một gói cũ hơn thì vẫn hạ cấp, chỉ in cảnh báo, và thoát với mã 0. Hai cờ đổi hành vi đó:

- **`--skip-same-version`**: bỏ qua gói có cùng version và cùng kiến trúc với gói đã cài.
- **`--refuse-downgrade`**: bỏ qua gói cũ hơn gói đã cài.

```bash
code/scripts/run.sh
# -> == dpkg -i --skip-same-version demo_1.0.deb
# -> dpkg: version 1.0 of demo already installed, skipping
# ->    exit 0
# -> == dpkg -i --refuse-downgrade demo_1.0.deb
# -> dpkg: will not downgrade demo from 1.1 to 1.0, skipping
# ->    exit 0
```

Cả hai trường hợp bỏ qua đều thoát với mã 0. dpkg chỉ kiểm hai cờ này với gói đã ít nhất ở trạng thái `unpacked`. Gói `reinstreq` từ một lần cài dở vẫn được cài lại. Còn gói `half-configured` cùng version thì bị bỏ qua, nên phải chạy `dpkg --configure -a` để cấu hình lại.

## 8. dpkg-deb

`dpkg-deb` làm việc với file `.deb` mà không đụng tới cơ sở dữ liệu và không chạy script nào. `-I` in thông tin của gói, `-f x.deb Version` in một trường của file control, `-c` liệt kê file. `-x` giải nén cây file vào một thư mục, `-R` giải nén thêm cả file control vào thư mục con `DEBIAN/`. `--build` làm điều ngược lại, đóng một thư mục thành gói.

## 9. Ứng dụng trên Linux (MDD)

### 9.1. Cài MDD mỗi lần boot

**Bài toán.** USB MDD boot một squashfs Ubuntu 24.04 chỉ đọc, và squashfs đó không chứa MDD. MDD được cài bằng dpkg lúc boot. Cả file của MDD lẫn bản ghi của dpkg đều nằm trong lớp ghi `/os/rw` của overlay. Data reset, nâng cấp hệ điều hành và factory reset đều xoá lớp đó ([`mdd-env`, dòng 19-29](code/mdd/scripts/drive-scripts/mdd-env#L19-L29) liệt kê thứ được giữ lại, và `var/lib/dpkg` không có trong đó). File `.deb` mới nhất lại có thể nằm ở nhiều nơi, tuỳ USB đã trải qua những gì. Mỗi lần boot phải kết thúc với bản MDD mới nhất, không được lùi về bản cũ, và không được tốn vài giây cài lại khi không có gì đổi.

**Cách làm.** Hình dưới tóm tắt ba lệnh dpkg của `mdd-startup` và chỗ dpkg ghi kết quả trên USB.

<p align="center">
  <img src="images/mdd_boot_install.svg" alt="Ba thư mục chứa deb được đưa lần lượt cho dpkg -i với --refuse-downgrade và --skip-same-version; dpkg ghi vào lớp /os/rw của overlay; data reset, áp bản nâng cấp OS và factory reset xoá lớp đó nên lần boot sau MDD được cài lại">
</p>

`mdd-startup` gọi `dpkg -i --refuse-downgrade --skip-same-version` cho file `.deb` cuối cùng theo `ls -v` của mỗi thư mục ([dòng 54-72](../../../languages/cpp/cmake/code/mdd/scripts/drive-scripts/mdd-startup#L54-L72)):

- **Mỗi lệnh chỉ có thể nâng version.** Gói mới hơn thì cài. Cùng version thì bỏ qua trong chưa tới 0.2 giây, so với 5 tới 9 giây cho một lần cài lại. Cũ hơn thì từ chối. Vì vậy sau ba lệnh, bản đã cài là bản cao nhất trong mọi nguồn, bất kể thứ tự.
- **dpkg tin version trong file control, không tin tên file.** `ls -v` chỉ chọn một file trong mỗi thư mục. Lab đặt một gói tên `4.4.11.9999` nhưng mang version `4.4.11.1001`, và dpkg từ chối hạ cấp nó.
- **Sau khi lớp ghi bị xoá**, `dpkg -s ometadefender-drive` thất bại, và lệnh kế tiếp cài lại MDD từ đầu.

Lab [`code/mdd_startup/`](code/mdd_startup/) chạy nguyên văn các dòng này trên một overlay, qua nhiều lần boot giả lập. Lần thứ hai bỏ `--refuse-downgrade` đi để thấy vai trò của nó:

```bash
code/mdd_startup/run.sh
# -> == an OS upgrade is applied: its deb is now under /os/current/pkg, /os/rw is wiped
# ->    dpkg-query: no packages found matching ometadefender-drive
# -> == boot 3: first boot after the upgrade
# -> Unpacking ometadefender-drive (4.4.11.1002) ...
# -> dpkg: will not downgrade ometadefender-drive from 4.4.11.1002 to 4.4.11.1001, skipping
# ->    now: 4.4.11.1002, mdd 4.4.11.1002
# -> == boot 7: the same lines without --refuse-downgrade
# -> dpkg: warning: downgrading ometadefender-drive from 4.4.11.1003 to 4.4.11.1002
# -> Unpacking ometadefender-drive (4.4.11.1002) over (4.4.11.1003) ...
# -> dpkg: warning: downgrading ometadefender-drive from 4.4.11.1002 to 4.4.11.1001
# -> Unpacking ometadefender-drive (4.4.11.1001) over (4.4.11.1002) ...
# ->    now: 4.4.11.1001
```

Thiếu `--refuse-downgrade`, gói gốc trong `/data/updates/` kéo một USB đã nâng cấp về bản cũ ở mọi lần boot, với hai lần giải nén mỗi lần. Thư mục không tồn tại làm `dpkg -i` nhận đường dẫn rỗng và thoát với mã 2. Script không dùng `set -e`, nên vẫn chạy tiếp lệnh sau.

### 9.2. Gói Ubuntu đi kèm MDD

**Bài toán.** USB cần một số gói Ubuntu mà squashfs dùng chung không có, như `zfsutils-linux` để có `zpool`. Chúng cũng mất theo lớp ghi, và chúng phụ thuộc lẫn nhau. Chúng không thể nằm cạnh gói MDD trong `/data/updates/`, vì khi đó `ls -v | tail -n 1` sẽ chọn `zfs-zed_...` thay vì MDD.

**Cách làm.** CMake đóng các gói này vào trong gói MDD, dưới `/opt/ometadefender-drive/dependencies/` ([`CMakeLists.txt`, dòng 536-550](../../../languages/cpp/cmake/code/mdd/CMakeLists.txt#L536-L550)). Sau khi cài MDD, `mdd-startup` chạy [`install_driver.sh`](code/mdd/scripts/drive-scripts/install_driver.sh#L5-L12), và script này gọi một lệnh `dpkg -i` duy nhất cho mọi gói trong đó, với cùng hai cờ. Một lệnh cho phép dpkg giải nén hết rồi mới cấu hình theo thứ tự phụ thuộc. Lab [`code/multi/`](code/multi/) cho thấy cài từng gói riêng lẻ thì gói phụ thuộc bị kẹt ở `unpacked` và `dpkg` thoát với mã 1, còn một lệnh chung thì cài xong cả hai.

### 9.3. MetaDefender Core

**Bài toán.** Gói của MDD không có maintainer script và không có conffile, vì CMake không khai báo `CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA` ([`CMakeLists.txt`, dòng 578-604](../../../languages/cpp/cmake/code/mdd/CMakeLists.txt#L578-L604)). Gói của MetaDefender Core thì có đủ bốn script và 7 conffile. `postinst` của nó bật và khởi động service `ometascan`, trong khi MDD muốn tự khởi động Core sau. Nó chỉ đọc file ignition ở lần cài đầu, khi đối số thứ hai rỗng. Conffile của nó có thể đã bị sửa trên USB, mà script lúc boot không trả lời được câu hỏi về conffile (mục 5).

**Cách làm.** `mdd-init.sh` xử lý từng điểm ([dòng 29-56](code/mdd/scripts/drive-scripts/mdd-init.sh#L29-L56)):

- **Chặn service.** Trước khi cài, script `mask` hai service của Core, để lệnh khởi động trong `postinst` không chạy được. Cài xong thì `unmask` và `disable` chúng.
- **Đặt file ignition trước.** Script chép file ignition vào `/etc/opswat/ometascan.conf` trước `dpkg -i`, đúng chỗ `postinst` đọc ở lần cài đầu.
- **Không hỏi về conffile.** Lệnh cài dùng cùng hai cờ như MDD, thêm `--force-confold`, nên conffile đã sửa trên USB được giữ và boot không bị chặn.

### 9.4. Lấy binary khỏi gói khi build

**Bài toán.** Trên máy build, `gen_dd.sh` cần binary `mdd` trong gói vừa build để cắt image thành chunk. Cài gói vào container build chỉ để dùng một công cụ một lần thì thừa, và làm bẩn cơ sở dữ liệu dpkg của container.

**Cách làm.** `gen_dd.sh` dùng `dpkg-deb -R` giải nén gói vào một thư mục tạm, rồi chạy `mdd` ngay từ đó ([dòng 36-47](../../../filesystem/block_device/code/mdd/scripts/gen_dd.sh#L36-L47)). Lab [`code/real_deb/`](code/real_deb/) đo bước này trong image build: khoảng 5 giây, và cơ sở dữ liệu dpkg không đổi. Binary chạy được ở chỗ lạ nhờ RUNPATH `$ORIGIN`, như mục 8.1 của [cmake.md](../../../languages/cpp/cmake/cmake.md).

## 10. Sai lầm thường gặp

- **So version bằng `sort` hay `ls`.** `4.4.9` đứng sau `4.4.11`. Dùng `dpkg --compare-versions` (mục 6).
- **Coi `sort -V` là thứ tự của dpkg.** Hai bên khác nhau ở epoch và dấu `-` (mục 6).
- **Tin tên file.** dpkg quyết định theo trường `Version` trong file control (mục 9.1).
- **Chờ `--skip-same-version` cấu hình lại gói lỗi.** Gói `half-configured` cùng version bị bỏ qua với mã 0. Chạy `dpkg --configure -a` (mục 7).
- **Cài gói có conffile đã sửa mà không có terminal.** dpkg thoát với mã 1 và gói kẹt ở `unpacked`. Thêm `--force-confold` hay `--force-confnew` (mục 5).
- **Sửa file thường của gói.** Lần nâng cấp sau ghi đè mà không báo (mục 5).
- **Tưởng `dpkg -r` gỡ sạch.** Conffile còn lại cho tới `dpkg -P` (mục 4).
- **Cài các gói phụ thuộc nhau bằng nhiều lệnh riêng.** Gói đến trước kẹt ở `unpacked` (mục 9.2).
- **Thiếu `--refuse-downgrade` khi cài từ nhiều nguồn.** Bản cũ hạ cấp bản mới mà chỉ in cảnh báo (mục 9.1).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Cài hoặc nâng cấp | `dpkg -i x.deb` |
| Chỉ cài khi mới hơn | `dpkg -i --refuse-downgrade --skip-same-version x.deb` |
| Hai pha riêng | `dpkg --unpack x.deb`, `dpkg --configure pkg` |
| Cấu hình lại gói dở | `dpkg --configure -a` |
| Gỡ, giữ conffile | `dpkg -r pkg` |
| Gỡ sạch | `dpkg -P pkg` |
| Version đã cài | `dpkg-query -W -f='${Version}' pkg` |
| So version | `dpkg --compare-versions a lt b` |
| File của gói, gói của file | `dpkg -L pkg`, `dpkg -S /path` |
| File bị sửa | `dpkg --verify pkg` |
| Xem gói chưa cài | `dpkg-deb -I x.deb`, `dpkg-deb -c x.deb` |
| Giải nén mà không cài | `dpkg-deb -x x.deb dir`, `dpkg-deb -R x.deb dir` |
| Không hỏi về conffile | `--force-confold`, `--force-confnew` |

</div>

- **Hai pha**: unpack chạy `preinst` và chép file. Configure xử lý conffile rồi chạy `postinst`.
- **Nâng cấp**: `prerm` cũ, `preinst` mới, giải nén, `postrm` cũ, `postinst` mới.
- **MDD**: cài lại ở mọi lần boot, vì cơ sở dữ liệu dpkg nằm trong lớp ghi có thể bị xoá. Hai cờ giữ cho mỗi lệnh chỉ có thể nâng version.

## 12. Nguồn tham khảo

- dpkg 1.22.6, man page Ubuntu noble: [`dpkg(1)`](https://manpages.ubuntu.com/manpages/noble/en/man1/dpkg.1.html) (`--skip-same-version`, `--refuse-downgrade`, `--force-confold`), [`dpkg-deb(1)`](https://manpages.ubuntu.com/manpages/noble/en/man1/dpkg-deb.1.html), [`dpkg-query(1)`](https://manpages.ubuntu.com/manpages/noble/en/man1/dpkg-query.1.html), [`deb-version(7)`](https://manpages.ubuntu.com/manpages/noble/en/man7/deb-version.7.html), [`deb-postinst(5)`](https://manpages.ubuntu.com/manpages/noble/en/man5/deb-postinst.5.html), [`deb-conffiles(5)`](https://manpages.ubuntu.com/manpages/noble/en/man5/deb-conffiles.5.html).
- Mã nguồn dpkg 1.22.6: [`archives.c`](https://salsa.debian.org/dpkg-team/dpkg/-/blob/1.22.6/src/main/archives.c#L1654-1702) (quyết định cài, bỏ qua hay từ chối), [`unpack.c`](https://salsa.debian.org/dpkg-team/dpkg/-/blob/1.22.6/src/main/unpack.c#L1385-1398) (thứ tự script khi nâng cấp), [`configure.c`](https://salsa.debian.org/dpkg-team/dpkg/-/blob/1.22.6/src/main/configure.c#L642-667) (conffile), [`version.c`](https://salsa.debian.org/dpkg-team/dpkg/-/blob/1.22.6/lib/dpkg/version.c#L66-122) (so sánh version).
- Debian Policy: [chương 6, maintainer script](https://www.debian.org/doc/debian-policy/ch-maintainerscripts.html), [5.6.12, version](https://www.debian.org/doc/debian-policy/ch-controlfields.html#version), [10.7.3, conffile](https://www.debian.org/doc/debian-policy/ch-files.html#behavior).
- coreutils 9.4: [`sort-version.texi`](https://github.com/coreutils/coreutils/blob/v9.4/doc/sort-version.texi#L469-L531) (chỗ `sort -V` khác thứ tự của Debian).
- live-boot 1:20210208: [`9990-misc-helpers.sh`](https://sources.debian.org/src/live-boot/1:20210208/components/9990-misc-helpers.sh/#L1386-L1388) (lớp ghi `rw` của overlay persistence). [`systemctl(1)`](https://man7.org/linux/man-pages/man1/systemctl.1.html) (`mask`).
- MDD, umbrella repo commit `676c9979`: `scripts/drive-scripts/install_driver.sh`, `mdd-init.sh`, `mdd-env`, `mdd-reset-data.sh`, `scripts/make_dist.sh`, `scripts/prod-scripts/checkMddVersion.sh`, `scripts/Helper/setup-build-env.sh`, `assemble/docker_images/make-creators/build-creators.sh`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/). `mdd-startup` và `CMakeLists.txt` dùng bản chép trong [cmake.md](../../../languages/cpp/cmake/cmake.md), giống hệt ở commit `676c9979` với các dòng được dẫn.
