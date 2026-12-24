# Build pipeline của MetaDefender Drive

> Note này là bản đồ của cả loạt note về build MDD. Đọc sau [cmake.md](../../languages/cpp/cmake/cmake.md), mục 8.4 về gói `.deb`. Mỗi bước ở đây chỉ nói nhận gì, làm gì, ra gì và chạy ở đâu, rồi link sang note giải thích cơ chế. Điều đáng ngạc nhiên nhất: hệ điều hành trên USB không chứa MDD. Squashfs Ubuntu 24.04.5 của USB không có gói `ometadefender` nào trong cơ sở dữ liệu dpkg. MDD đi riêng thành một gói `.deb` và được cài lúc boot, nên hệ điều hành và sản phẩm chỉ gặp nhau trên USB.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, Docker 29.9.1, parted 3.4, jq 1.6, dpkg 1.21.1, OpenSSL 3.0.2, squashfs-tools 4.5. Bản phát hành đọc từ CDN ngày 2026-10-20 là 4.4.10.14460. Lab không chạy bản build MDD nào, chỉ đọc artifact có sẵn. Lab nằm trong [`code/`](code/). Script MDD và code DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/). Riêng dòng 28 của `make_zip.sh` được thay bằng `"<redacted>"`.

## 1. Ý chính cần nắm

**Build pipeline của MDD** là chuỗi bước biến mã nguồn C++ và UI thành một USB boot được. Nó build gói `.deb`, dựng ảnh USB 57 GiB, đóng gói và ký, rồi để DTK ghi ảnh lên USB.

> Pipeline có hai nguyên liệu gặp nhau lúc boot: gói `.deb` của MDD, build từ mã nguồn, và hệ điều hành dựng sẵn dạng squashfs. Ảnh USB chỉ là cách chở cả hai tới ổ đĩa. Mọi bước sau khi build đều là chuyên chở, kiểm tra và đặt byte lên USB.

Ba điều quan trọng nhất:

- **Là gì**: sáu bước, mỗi bước nhận file do bước trước tạo ra (mục 2, mục 3).
- **Để làm gì**: một lần build ra mọi thứ mà USB mới và USB đang dùng cần. DTK nhận ảnh đĩa để ghi USB mới, còn USB đang dùng nhận gói cập nhật để tự nâng cấp (mục 5).
- **Vì sao phải hiểu kỹ**: lỗi ở một bước thường lộ ra ở bước khác. Build trên máy sai thì gói không chạy trên USB. Quên tăng version thì USB bỏ qua gói. Container thiếu quyền thì không có loop device để dựng ảnh.

## 2. Bản đồ pipeline

Hình dưới là toàn bộ pipeline. Màu khối cho biết bước đó chạy ở đâu, chữ trên mũi tên là file mà bước sau nhận.

<p align="center">
  <img src="images/build_pipeline.svg" alt="Sáu bước từ mã nguồn tới USB: TeamCity đóng dấu version, container build gói .deb, container privileged dựng ảnh USB và cắt chunk, TeamCity đóng gói và ký mdd-dd.tgz, DTK trên Windows kiểm và ghi USB, USB boot và cài gói; thêm đường QA bằng make_disk.sh và đường tự cập nhật bằng mdd-pkg.tgz">
</p>

Đường chính đi từ bước 1 tới bước 6. TeamCity đóng dấu version, container build gói `.deb`, container có quyền root dựng ảnh USB, TeamCity đóng gói và ký, DTK trên Windows tải ảnh rồi ghi USB, và USB boot rồi cài gói. Có thêm hai đường nét đứt. Đường QA dùng `make_zip.sh` trên máy lập trình viên và ghi thẳng USB bằng `make_disk.sh`, bỏ qua bước 3 tới 5. Đường tự cập nhật đưa `mdd-pkg.tgz` tới USB đang dùng mà không cần ghi lại USB.

## 3. Các bước và artifact

<div align="center">

| Bước | Lệnh chính | Kết quả | Note giải thích |
|:---|:---|:---|:---|
| 1. Version | `tc_export_build_number_format.sh` | `CMakeLists.txt` mang version mới | [cmake.md](../../languages/cpp/cmake/cmake.md) |
| 2. Gói `.deb` | `build_linux.sh`: `cmake`, `make`, `cpack` | `ometadefender-drive-<ver>-Linux.deb` | [make.md](../../languages/cpp/make/make.md), [cmake.md](../../languages/cpp/cmake/cmake.md), [docker.md](../docker/docker.md) |
| 3. Ảnh USB | `build-creators.sh`: `make_dist.sh`, `gen_dd.sh` | `mdd-pkg.tgz`, `mdd-pkg.dd/`, `sfdisk.json` | [block_device.md](../../filesystem/block_device/block_device.md), [partition.md](../../filesystem/partition/partition.md), [sparse_file.md](../../filesystem/sparse_file/sparse_file.md), [boot.md](../../os/boot/boot.md) |
| 4. Đóng gói, ký | `tar`, `gen-manifest-mdd-pkg.dd.sh`, `sign-aws-mdd-pkg.dd.sh` | `mdd-dd.tgz`, `mdd-dd.yml`, `mdd-pkg.yml` | [disk_image.md](../../filesystem/disk_image/disk_image.md) |
| 5. Ghi USB | DTK: tải, kiểm, ghi | USB đã ghi | [block_device.md](../../filesystem/block_device/block_device.md), [disk_image.md](../../filesystem/disk_image/disk_image.md) |
| 6. Boot | GRUB, live-boot, `mdd-startup` | MDD đã cài trên USB | [boot.md](../../os/boot/boot.md), [dpkg.md](../../os/linux/dpkg/dpkg.md) |

</div>

### 3.1. Version

`tc_export_build_number_format.sh` nhận bốn số và dùng `sed` ghi chúng vào ba biến `CPACK_PACKAGE_VERSION_*` của `CMakeLists.txt` ([dòng 29-31](../../languages/cpp/cmake/code/mdd/scripts/Helper/tc_export_build_number_format.sh#L29-L31)). Bản 4.4.10.14460 đến từ bốn số 4, 4, 10, 14460. Version phải luôn tăng, vì USB chỉ cài gói mới hơn gói đang có (mục 9.1 của [dpkg.md](../../os/linux/dpkg/dpkg.md)).

### 3.2. Gói .deb

TeamCity chạy `docker_build_linux.sh`, script này mở container `opswat-ubuntu:22.04` không có `--privileged` ([dòng 39](code/mdd/scripts/Helper/docker_build_linux.sh#L39)). Trong container, `run_in_docker.sh` gọi `build_linux.sh` ([dòng 44](code/mdd/assemble/docker_images/x64/run_in_docker.sh#L44)). Script đó chạy `cmake`, `make -j 8`, các target `localization`, `npm`, `vpack`, rồi `cpack -G DEB` trong `Release/` ([dòng 205-336](../../languages/cpp/cmake/code/mdd/scripts/Helper/build_linux.sh#L205-L336)). Kết quả là một gói khoảng 717 MB. Cơ chế của từng lệnh nằm ở mục 8 của [cmake.md](../../languages/cpp/cmake/cmake.md), còn lý do build trong container nằm ở mục 8.2 của [docker.md](../docker/docker.md).

### 3.3. Ảnh USB

`docker_make_creator.sh` mở container `--privileged -v /dev:/dev` ([dòng 34](../../filesystem/block_device/code/mdd/scripts/Helper/docker_make_creator.sh#L34)), và chạy `build-creators.sh` bên trong. Script này cài `parted`, `ntfs-3g`, GRUB, `pigz` ngay lúc chạy ([dòng 14-17](code/mdd/assemble/docker_images/make-creators/build-creators.sh#L14-L17)), rồi gọi hai script:

- **`make_dist.sh`** đóng gói cập nhật `mdd-pkg.tgz`. Gói gồm `fs/data` (có gói `.deb` mới), squashfs, các script chạy trên USB, `make_disk.sh` và `make_boot.sh` ([dòng 70-72](code/mdd/scripts/make_dist.sh#L70-L72)).
- **`gen_dd.sh`** dựng ảnh USB 57 GiB trên loop device (mục 10.1 của [block_device.md](../../filesystem/block_device/block_device.md)). `make_disk.sh` chia partition và format (mục 8.1 của [partition.md](../../filesystem/partition/partition.md)), chép dữ liệu và squashfs vào. `make_boot.sh` cài GRUB bằng chính `grub-install` trong squashfs ([dòng 30-33](code/mdd/scripts/make_boot.sh#L30-L33)), nên USB có GRUB 2.12 của hệ điều hành chứ không phải 2.06 của container. Cuối cùng `mdd WriteImageWithHoles` cắt ảnh thành chunk và `sfdisk -J` ghi lại bố cục (mục 8.2 của [sparse_file.md](../../filesystem/sparse_file/sparse_file.md)).

### 3.4. Đóng gói và ký

CI đóng `partition-layout-info/` và `mdd-pkg.dd/` vào `mdd-dd.tgz`. `gen-manifest-mdd-pkg.dd.sh` ghi sha1 của từng chunk cùng sha256 và kích thước của tgz vào `mdd-dd.yml` ([dòng 27-83](code/mdd/scripts/prod-scripts/gen-manifest-mdd-pkg.dd.sh#L27-L83)). `sign-aws-mdd-pkg.dd.sh` lấy khoá riêng từ AWS Secrets Manager, ký cả file bằng `openssl dgst -sha256 -sign`, rồi nối chữ ký vào cuối ([dòng 31-41](code/mdd/scripts/Helper/sign-aws-mdd-pkg.dd.sh#L31-L41)). Gói cập nhật được ký tương tự bằng `sign_aws.sh`, nhưng chỉ trên 7 dòng đầu của `mdd-pkg.yml` ([dòng 19-20](code/mdd/scripts/Helper/sign_aws.sh#L19-L20)). Lệnh `tar` tạo `mdd-dd.tgz` và bước đưa file lên CDN không nằm trong repo. Lab [`code/cdn/`](code/cdn/) đọc thư mục phát hành trên CDN:

```bash
code/cdn/run.sh
# -> == https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/main (fetched 2026-10-20)
# ->   mdd-dd.yml          60900 bytes
# ->   mdd-pkg.yml          1249 bytes
# ->   mdd-dd.tgz     3728336981 bytes
# ->   mdd-pkg.tgz    3099255206 bytes
# -> == signatures, checked with DTK's DrivePublicKey (Public-Key: (4096 bit))
# ->   mdd-dd.yml  (all 1956 lines before the signature): Verified OK
# ->   mdd-pkg.yml (first    7 lines):                  Verified OK
```

Cả hai manifest đều kiểm đúng với khoá công khai RSA 4096 bit mà DTK mang sẵn ([`PublicKey.h`, dòng 96-113](code/dtk/PublicKey.h#L96-L113)). Ảnh cho DTK và gói cập nhật cho USB dùng chung một cặp khoá.

### 3.5. Ghi USB

DTK tải `mdd-dd.yml` và `mdd-dd.tgz` từ CDN, kiểm chữ ký, sha256, rồi sha1 của từng chunk sau khi giải nén (mục 8.1 của [disk_image.md](../../filesystem/disk_image/disk_image.md)). Khi ghi, DTK chọn cách ghi theo dung lượng USB ([`FlashManager.cpp`, dòng 1399-1414](code/dtk/FlashManager.cpp#L1399-L1414)). USB không quá 110 GiB thì mỗi chunk về đúng sector của nó. USB lớn hơn thì p2, p3 được dời ra sau và NTFS nới lên 64 GiB (mục 8.2 của [disk_image.md](../../filesystem/disk_image/disk_image.md)). Thứ tự ghi và các luật của Windows nằm ở mục 11.1 của [block_device.md](../../filesystem/block_device/block_device.md).

### 3.6. Boot lần đầu

GRUB tìm partition hệ điều hành theo file đánh dấu `MetaDefender_Live`, rồi nạp kernel và initrd trong `/current` với `boot=live` và `persistence` ([boot.md](../../os/boot/boot.md)). Hệ điều hành dựng sẵn khởi động từ squashfs, rồi chạy `mdd-startup`. Script này cài gói `.deb` mới nhất bằng `dpkg -i --refuse-downgrade --skip-same-version` ([dòng 70-72](../../languages/cpp/cmake/code/mdd/scripts/drive-scripts/mdd-startup#L70-L72)), như mục 9.1 của [dpkg.md](../../os/linux/dpkg/dpkg.md). Lab [`code/inputs/`](code/inputs/) đọc hai nguyên liệu đầu vào của pipeline:

```bash
code/inputs/run.sh <mdd-drive-root>
# -> == build container opswat-ubuntu:22.04
# ->   os       Ubuntu 22.04.5 LTS
# ->   glibc    2.35
# ->   cmake    3.22.1
# ->   parted   not installed
# -> == drive root filesystem fs/os/live/filesystem-x86_64.squashfs
# ->   os       Ubuntu 24.04.5 LTS
# ->   kernel   6.17.0-42-generic
# ->   deb      dpkg 1.22.6ubuntu6.6
# ->   deb      grub-pc-bin 2.12-1ubuntu7.3
# ->   mdd      0 ometadefender packages in var/lib/dpkg/status
```

Image build là Ubuntu 22.04, còn USB chạy Ubuntu 24.04 với kernel riêng. Squashfs không chứa MDD. Image build không có `parted`, vì công cụ dựng ảnh được cài lúc chạy ở bước 3.

## 4. Nơi chạy từng bước

<div align="center">

| Nơi chạy | Bước | Ghi chú |
|:---|:---|:---|
| Máy lập trình viên | Dựng sẵn image build | `docker save` thành `x64-opswat-ubuntu.tar.gz`, cất bằng Git LFS |
| TeamCity agent | 1, 4 | Đóng dấu version, đóng gói, ký |
| Container `opswat-ubuntu:22.04` | 2 | Không cần quyền đặc biệt |
| Container `--privileged -v /dev:/dev` | 3 | Cần loop device và quyền root |
| DTK trên Windows | 5 | Tải từ CDN, kiểm, ghi USB |
| USB lúc boot | 6 | GRUB, live-boot, `dpkg -i` |

</div>

Squashfs của USB không do repo này dựng. Công thức squashfs trong repo dựa trên Ubuntu 20.04, còn file đang dùng là Ubuntu 24.04.5, nên nó đến từ dự án hệ điều hành riêng và được cất sẵn bằng Git LFS trong repo `fs`.

Đường QA trên máy lập trình viên dùng `make_zip.sh`. Script này build gói trong cùng container, xếp mọi thứ cần cho USB vào `build-dist/mdd-drive/`, rồi ghi thẳng USB bằng `sudo ./make_disk.sh /dev/sdX` ([dòng 13-14](code/mdd/local-build/make_zip.sh#L13-L14)). Nó bỏ qua bước 3 tới 5. SMC cũng dùng lại pipeline này: `docker_make_smc2.sh` chạy `build-smc2.sh` trong cùng image có quyền root, với cùng `make_disk.sh`, để dựng ảnh 6 GiB cho SMC ([dòng 40](code/mdd/scripts/Helper/docker_make_smc2.sh#L40)).

## 5. Ứng dụng trong MDD

### 5.1. Một image cho mọi cỡ USB

**Bài toán.** DTK ghi cùng một ảnh lên USB 64 GB lẫn ổ lớn hơn 110 GiB. Một bố cục cố định thì hoặc không vừa USB nhỏ, hoặc để ổ lớn chỉ có 11.4 GiB cho dữ liệu. Mỗi cỡ một ảnh thì nhân số gói, manifest và chữ ký lên.

**Cách làm.**

- **Dựng một bố cục nhỏ.** `gen_dd.sh` dựng ổ ảo 57 GiB và chỉ chở phần có dữ liệu: 649 chunk, 3.89 GiB, 6.8% của ổ (mục 8.1 của [sparse_file.md](../../filesystem/sparse_file/sparse_file.md)).
- **Chở bố cục như dữ liệu.** `sfdisk.json` mang điểm bắt đầu của các partition và `ntfs_extend_to_size`, là file đầu tiên trong `mdd-dd.tgz` (mục 4 của [disk_image.md](../../filesystem/disk_image/disk_image.md)).
- **Giữ chunk trong partition.** Chunk vắt qua ranh giới p1 và p2 được tách đôi, để chunk `24000512` bắt đầu đúng ở p2 (mục 8.3 của [sparse_file.md](../../filesystem/sparse_file/sparse_file.md)).
- **Quyết định lúc ghi.** DTK chọn `DDFlash` hay `DDFlashLCD` theo dung lượng. `DDFlashLCD` dời các chunk từ p2 trở đi, sửa bảng partition và nới NTFS (mục 8.2 của [disk_image.md](../../filesystem/disk_image/disk_image.md)).

### 5.2. Build giống nhau trên mọi máy

**Bài toán.** Gói `.deb` liên kết với glibc và libstdc++ của máy build. Máy lập trình viên và máy TeamCity chạy các bản Linux khác nhau. Bước dựng ảnh còn cần quyền root, loop device và công cụ chia partition.

**Cách làm.**

- **Môi trường build là một file.** Image `opswat-ubuntu:22.04` được build một lần, lưu bằng `docker save`, cất bằng Git LFS, rồi nạp bằng `docker load` ở mọi máy (mục 8.1 của [docker.md](../docker/docker.md)).
- **Build trên glibc cũ hơn đích.** Image build có glibc 2.35, USB có glibc 2.39, và đó là chiều chạy được (mục 8.2 của [docker.md](../docker/docker.md)).
- **Quyền root chỉ ở chỗ cần.** Bước 2 không cần quyền gì. Chỉ bước 3 chạy `--privileged -v /dev:/dev` (mục 8.3 của [docker.md](../docker/docker.md)).
- **Lấy GRUB từ sản phẩm.** `make_boot.sh` chạy `grub-install` bên trong squashfs, nên GRUB trên USB khớp với hệ điều hành trên USB, không phụ thuộc container.

### 5.3. Cập nhật USB không cần ghi lại

**Bài toán.** USB đang dùng cần bản MDD mới mà không cần máy Windows, DTK và một lần ghi lại toàn bộ. Ghi lại thì mất dữ liệu trên NTFS và các thiết lập trên USB.

**Cách làm.**

- **Tách hệ điều hành khỏi sản phẩm.** Squashfs không chứa MDD. `mdd-startup` cài gói `.deb` mới nhất ở mọi lần boot (mục 9.1 của [dpkg.md](../../os/linux/dpkg/dpkg.md)).
- **Phát hành gói cập nhật cạnh ảnh đĩa.** `mdd-pkg.tgz` mang gói `.deb`, squashfs và các script, được ký bằng cùng khoá mà DTK tin (mục 3.4).
- **Áp dụng trên USB.** Backend tải gói về `/data/updates/upgrades/` ([`Upgrade.h`, dòng 31](code/mdd/mdd-drive-backend/Upgrade.h#L31)). Lần boot sau, script của hệ điều hành chuyển bản mới thành `/os/current`, bản cũ thành `/os/previous`, cài lại GRUB và dọn lớp ghi. Rồi `mdd-startup` cài gói `.deb` trong `/os/current`.
- **Version phải tăng.** dpkg chỉ cài gói mới hơn gói đang có, nên bước 1 phải đóng dấu version mới cho mỗi bản build (mục 3.1).

## 6. Sai lầm thường gặp

- **Build mà không tăng version.** USB bỏ qua hay từ chối gói đó (mục 3.1, mục 5.3).
- **Build thẳng trên máy không phải Ubuntu 22.04.** Gói liên kết với glibc và libstdc++ sai bản ([`make_zip.sh`, dòng 450-455](code/mdd/local-build/make_zip.sh#L450-L455)).
- **Dựng ảnh trong container thiếu `--privileged -v /dev:/dev`.** Không có loop device, không có node partition (mục 3.3).
- **Checkout thiếu nội dung Git LFS.** Squashfs, tarball của image build và các gói `.deb` chỉ còn là file con trỏ vài trăm byte. `make_dist.sh` từ chối đóng gói con trỏ.
- **Đổi kích thước p1 chỉ trong `make_disk.sh`.** DTK ghi cứng sector 24000512 và `gen_dd.sh` ghi cứng tên chunk `24000504` (mục 8.3 của [sparse_file.md](../../filesystem/sparse_file/sparse_file.md)).
- **Đặt gói `.deb` khác cạnh gói MDD trong `updates/`.** `ls -v | tail -n 1` có thể chọn gói đó thay vì MDD (mục 9.2 của [dpkg.md](../../os/linux/dpkg/dpkg.md)).

## 7. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Bước | Lệnh | Kết quả |
|:---|:---|:---|
| Version | `tc_export_build_number_format.sh 4 4 10 14460` | `CMakeLists.txt` mang version 4.4.10.14460 |
| Gói `.deb` | `scripts/Helper/docker_build_linux.sh` | `build-x64/Release/ometadefender-drive-<ver>-Linux.deb` |
| Ảnh USB | `scripts/Helper/docker_make_creator.sh` | `fs/dist/mdd-pkg.tgz`, `mdd-pkg.dd/`, `partition-layout-info/sfdisk.json` |
| Manifest | `gen-manifest-mdd-pkg.dd.sh`, `sign-aws-mdd-pkg.dd.sh` | `mdd-dd.yml` có sha1 từng chunk, sha256 của tgz, chữ ký |
| Phát hành | CDN `MD_Drive/3.0/update_infra/main/` | `mdd-dd.yml`, `mdd-dd.tgz`, `mdd-pkg.yml`, `mdd-pkg.tgz` |
| DTK | Tải, kiểm, đổi `upgrade` thành `current` | `current\mdd-pkg.dd\`, `current\partition-layout-info\sfdisk.json` |
| QA trên Linux | `local-build/make_zip.sh`, `sudo ./make_disk.sh /dev/sdX` | `build-dist/mdd-drive/` |
| Boot | GRUB, live-boot, `mdd-startup` | `dpkg -i` gói `.deb` mới nhất |

</div>

- **Hai nguyên liệu**: gói `.deb` build từ mã nguồn, và squashfs Ubuntu 24.04 dựng sẵn. Chúng gặp nhau trên USB lúc boot.
- **Hai đầu ra**: ảnh đĩa cho DTK (`mdd-dd.*`) và gói cập nhật cho USB (`mdd-pkg.*`), ký bằng cùng một khoá.

## 8. Nguồn tham khảo

- Docker: [`docker image save`](https://docs.docker.com/reference/cli/docker/image/save/), [`docker image load`](https://docs.docker.com/reference/cli/docker/image/load/), [`docker container run`](https://docs.docker.com/reference/cli/docker/container/run/).
- CMake 3.22: [CPack DEB generator](https://cmake.org/cmake/help/v3.22/cpack_gen/deb.html).
- Ubuntu noble, bản trên USB: [`dpkg(1)`](https://manpages.ubuntu.com/manpages/noble/man1/dpkg.1.html), [`grub-install(8)`](https://manpages.ubuntu.com/manpages/noble/man8/grub-install.8.html).
- live-boot: [`live-boot(7)`](https://manpages.debian.org/bookworm/live-boot-doc/live-boot.7.en.html), [`persistence.conf(5)`](https://manpages.debian.org/bookworm/live-boot-doc/persistence.conf.5.en.html).
- OpenSSL 3.0: [`openssl-dgst(1)`](https://docs.openssl.org/3.0/man1/openssl-dgst/). [RFC 8017](https://www.rfc-editor.org/rfc/rfc8017) (chữ ký RSA). [Git LFS](https://github.com/git-lfs/git-lfs/blob/main/docs/spec.md) (file con trỏ).
- MDD, umbrella repo commit `676c9979`: `scripts/make_dist.sh`, `scripts/make_boot.sh`, `scripts/prod-scripts/gen-manifest-mdd-pkg.dd.sh`, `scripts/Helper/docker_build_linux.sh`, `sign-aws-mdd-pkg.dd.sh`, `sign_aws.sh`, `docker_make_smc2.sh`, `assemble/docker_images/x64/run_in_docker.sh`, `assemble/docker_images/make-creators/build-creators.sh`, `local-build/make_zip.sh` và các file khác trong [`code/mdd/`](code/mdd/). Submodule `mdd-drive-backend` commit `870dd727`: `Upgrade.h`. DTK commit `4dbac5b3`: `Upgrade.cpp`, `FlashManager.cpp`, `PublicKey.h`, chỉ chứa khoá công khai. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/).
