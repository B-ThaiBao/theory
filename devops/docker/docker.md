# Docker

> Note này đọc sau [cmake.md](../../languages/cpp/cmake/cmake.md), vì MDD build bằng CMake bên trong image Docker `opswat-ubuntu:22.04`, và mục 8 về loop device của [block_device.md](../../filesystem/block_device/block_device.md). Namespace, cgroup và capability nằm ở [cgroup.md](../../os/linux/cgroup/cgroup.md) và [capabilities.md](../../os/linux/capabilities/capabilities.md). Điều đáng ngạc nhiên nhất: image không có kernel. `uname -r` trong `ubuntu:22.04`, `ubuntu:24.04` hay `alpine:3.24` đều in kernel của máy host. Chữ "Ubuntu 22.04" của image build chỉ nói về userland, trước hết là glibc 2.35, và chính glibc quyết định binary chạy được ở đâu.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, Docker Engine 29.9.1 với containerd 2.4.2, runc 1.5.2 và cgroup v2. Image dùng trong lab: `ubuntu:22.04` (glibc 2.35), `ubuntu:24.04` (glibc 2.39), `alpine:3.24` (musl 1.2.6), và image build của MDD `opswat-ubuntu:22.04`. Lab nằm trong [`code/`](code/). Các file Docker của MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/). Riêng dòng 28 của `make_zip.sh` được thay bằng `"<redacted>"`.

## 1. Ý chính cần nắm

**Docker** chạy chương trình trong container: một process bình thường của host, được cách ly bằng namespace và cgroup, và thấy một filesystem lấy từ image.

> Image chỉ mang userland: thư viện, compiler, công cụ. Kernel luôn là kernel của host. Vì vậy chọn image build là chọn glibc, và glibc quyết định binary chạy được trên hệ điều hành nào.

Ba điều quan trọng nhất:

- **Là gì**: image là chồng layer chỉ đọc cộng một file cấu hình. Container là process trên host, với một layer ghi được đặt trên image (mục 2, mục 3).
- **Để làm gì**: ghim cả môi trường build: compiler, glibc, CMake, thư viện. MDD build gói `.deb` và dựng image đĩa bên trong `opswat-ubuntu:22.04` (mục 8).
- **Vì sao phải hiểu kỹ**: binary build trên glibc mới không chạy trên glibc cũ (mục 4). File container tạo trong thư mục gắn từ host thuộc về root (mục 5). Container `--privileged` có quyền như root của host (mục 6). Lấy sai mã thoát thì CI báo xanh cho một bản build hỏng (mục 7).

## 2. Image và layer

Image là một chồng layer. Mỗi layer là phần thay đổi của filesystem so với layer bên dưới. Chỉ lệnh nào đổi filesystem trong Dockerfile, như `RUN`, `COPY` hay `ADD`, mới thêm layer. `ENV`, `LABEL` hay `CMD` chỉ sửa file cấu hình. Lab [`code/layers/`](code/layers/) build một image từ `ubuntu:22.04` với một `COPY`, một `RUN` và một `ENV`:

```bash
code/layers/run.sh
# -> == docker_lab_layers:1, built from Dockerfile
# ->   layers (RootFS.Layers):
# ->     sha256:129f77d88403
# ->     sha256:320676cd13c2
# ->     sha256:3ac534effce8
# ->   config, Env besides PATH: LAB=1
# -> == a container changes files; docker diff lists its writable layer
# ->   C /root
# ->   A /root/note
# ->   C /opt
# ->   D /opt/stamp
# ->   a new container from the same image still reads /opt/stamp: built
```

Layer đầu là của `ubuntu:22.04`, hai layer sau là của `COPY` và `RUN`. `ENV LAB=1` chỉ nằm trong cấu hình. Container ghi vào một layer riêng, ở đây là thêm `/root/note` và xoá `/opt/stamp`. Layer đó mất theo container, nên container mới từ cùng image vẫn thấy file cũ.

Tag như `ubuntu:22.04` là một cái tên có thể trỏ sang image khác. Docker Hub build lại tag đó định kỳ. Layer gốc của image build MDD là `8bba68e7`, còn `ubuntu:22.04` kéo về hôm nay là `129f77d8`, với bản vá glibc khác. Thứ ghim được môi trường là ID của image (digest), không phải tag.

## 3. Container là process của host

Container không boot hệ điều hành nào. Nó là một process trên host, được đặt trong namespace riêng: mount, PID, mạng, hostname, IPC, cgroup. Hình dưới so sánh máy ảo với container. Máy ảo boot kernel riêng của nó, còn container gọi thẳng kernel của host.

<p align="center">
  <img src="images/shared_kernel.svg" alt="Máy ảo có userland, kernel riêng, hypervisor rồi mới tới kernel host; ba container ubuntu:22.04, ubuntu:24.04, alpine:3.24 chỉ mang userland và cùng gọi kernel 6.8.0-40-generic của host">
</p>

Lab [`code/kernel/`](code/kernel/) chạy cùng các lệnh trong ba image:

```bash
code/kernel/run.sh
# -> == ubuntu:22.04
# ->   uname -r : 6.8.0-40-generic
# ->   libc     : ldd (Ubuntu GLIBC 2.35-0ubuntu3.15) 2.35
# ->   kernel files in the image: /boot 0, /lib/modules 0
# -> == ubuntu:24.04
# ->   uname -r : 6.8.0-40-generic
# ->   libc     : ldd (Ubuntu GLIBC 2.39-0ubuntu8.9) 2.39
# -> == alpine:3.24
# ->   uname -r : 6.8.0-40-generic
# ->   libc     : musl libc (x86_64) Version 1.2.6
# -> == namespaces of a container process compared with the host (/proc/self/ns)
# ->   pid     its own
# ->   user    same as the host
```

Ba image có ba thư viện C khác nhau nhưng cùng một kernel, và không image nào chứa file kernel. Mọi namespace đều riêng, trừ user namespace. Vì vậy uid 0 trong container chính là uid 0 trên host. Process `sleep` là PID 1 trong container, nhưng nhìn từ host nó chỉ là một process có PID khác.

Kernel của USB MDD lại là một kernel thứ ba, nằm trong squashfs của hệ điều hành trên USB. Image build không quyết định kernel nào chạy MDD, nó chỉ quyết định userland lúc build.

## 4. Glibc và tương thích nhị phân

Binary liên kết động gọi hàm của glibc theo phiên bản ký hiệu (symbol version), như `strtol@GLIBC_2.2.5`. Glibc mới giữ mọi phiên bản cũ, nên binary build trên glibc cũ chạy được trên glibc mới. Chiều ngược lại thì không. Lab [`code/glibc/`](code/glibc/) build cùng một chương trình gọi `strtol` trên 22.04 và trên 24.04, bằng C thường, C với `_GNU_SOURCE`, và C++ liên kết `-static-libstdc++` như `mdd`:

```bash
code/glibc/run.sh
# -> == symbols newer than GLIBC_2.35, the glibc of ubuntu:22.04
# ->   b22_plain  (none)
# ->   b24_plain  (none)
# ->   b24_gnu    __isoc23_strtol@GLIBC_2.38
# ->   b24_cpp    arc4random@GLIBC_2.36 __isoc23_strtol@GLIBC_2.38 __isoc23_strtoul@GLIBC_2.38
# -> == run in ubuntu:22.04
# ->   b22_plain  exit 0   n = 7
# ->   b24_plain  exit 0   n = 7
# ->   b24_gnu    exit 1   /work/b24_gnu: /lib/x86_64-linux-gnu/libc.so.6: version `GLIBC_2.38' not found (required by /work/b24_gnu)
# -> == run in ubuntu:24.04
# ->   b22_plain  exit 0   n = 7
```

Mọi binary build trên 22.04 chạy được trên 24.04. Binary build trên 24.04 thì tuỳ: C thường vẫn chạy trên 22.04, nhưng chỉ cần `_GNU_SOURCE`, thứ g++ bật sẵn, là `strtol` bị chuyển sang `__isoc23_strtol` của glibc 2.38. Bản C++ còn kéo `arc4random` từ `libstdc++.a` tĩnh của GCC 13. Vậy `-static-libstdc++` không gỡ được ràng buộc với glibc.

Luật rút ra: build trên hệ điều hành cũ nhất mà binary phải chạy. Riêng Alpine thì binary glibc nào cũng hỏng, kể cả bản build trên 22.04. Lỗi là `no such file or directory`, vì Alpine không có trình nạp ELF `/lib64/ld-linux-x86-64.so.2` mà binary đòi.

## 5. Bind mount

`-v /đường/dẫn/host:/đường/dẫn/trong` gắn một thư mục của host vào container. Hai đường dẫn trỏ tới cùng một inode, nên container ghi gì thì host thấy ngay. Thứ đi qua ranh giới là số uid, không phải tên user. Lab [`code/bind/`](code/bind/) cho container mặc định, chạy bằng root, tạo file trong thư mục gắn vào:

```bash
code/bind/run.sh
# -> == files the container creates, seen from the host (numeric owner)
# ->   0:0 drwxr-xr-x <work>/out
# ->   0:0 -rw-r--r-- <work>/out/a.txt
# -> == what the host user can do with them
# ->   read      : ok
# ->   append    : sh: 1: cannot create <work>/out/a.txt: Permission denied
# ->   delete    : rm: cannot remove '<work>/out/a.txt': Permission denied
# -> == chown back to ${SUDO_USER}:${SUDO_GID}, as gen_dd.sh does
# ->   in the container, SUDO_USER unset : chown exit 0, owner 0:0
```

File thuộc root nên user trên host đọc được nhưng không sửa, không xoá được. Có hai cách tránh. Một là chạy container với `--user "$(id -u):$(id -g)"` để file mang uid của host. Hai là `chown` bằng số ở cuối. `gen_dd.sh` trả file về cho user ghi trong biến `SUDO_USER` ([dòng 30-31](../../filesystem/block_device/code/mdd/scripts/gen_dd.sh#L30-L31)). Cách này chỉ đúng khi chạy bằng `sudo` trên host. Trong container không có `SUDO_USER`, nên `chown` không đổi gì mà vẫn trả mã 0.

## 6. Cờ privileged và /dev

Container mặc định bị giới hạn ba lớp: chỉ 14 capability, bộ lọc syscall seccomp, và profile AppArmor. `--privileged` bỏ cả ba. Lab [`code/caps/`](code/caps/) đọc `/proc/self/status` trong hai container:

<div align="center">

| Thuộc tính | Mặc định | `--privileged` |
|:---|:---|:---|
| `CapEff` | `00000000a80425fb`, 14 capability | `000001ffffffffff`, đủ 41 capability |
| Seccomp | 2, có lọc | 0, không lọc |
| AppArmor | `docker-default (enforce)` | `unconfined` |
| `mount -t tmpfs` | `Permission denied` | ok |

</div>

`--privileged` còn cho container mở mọi thiết bị của host. Nhưng `/dev` của nó là một bản chụp các node có lúc container khởi động. Lab [`code/dev/`](code/dev/) tạo loop device sau khi container đã chạy, và thử `losetup` lên một số chưa có node:

```bash
code/dev/run.sh
# -> == a fourth container attached /dev/loop29 (partition loop29p1, 259:5) after the three started
# ->   default         loop29: no, loop29p1: no
# ->   privileged      loop29: yes, loop29p1: no
# ->   privileged_dev  loop29: yes, loop29p1: yes
# -> == losetup /dev/loop200, a number with no node yet (gen_dd.sh uses /dev/loop240)
# ->   privileged      losetup: /dev/loop200: failed to set up loop device: No such file or directory
# ->   privileged_dev  ok: /dev/loop200 /work/dev_lab.img
```

Chỉ container có thêm `-v /dev:/dev` mới thấy node partition vừa sinh ra. Với `-v /dev:/dev`, container dùng chính devtmpfs của host, nơi kernel tự tạo node mà không cần udev. Thiếu bind mount đó thì `losetup` lên một số chưa có node sẽ thất bại, dù kernel vẫn đã tạo `loop200` trên host.

Cái giá của hai cờ này là container có toàn quyền như root trên host. Nó cùng user namespace với host, đủ capability, mở được mọi ổ đĩa. Vì vậy, ở trong nhóm `docker` cũng tương đương với có quyền root.

## 7. Mã thoát

`docker run` trả về mã thoát của process chính trong container. Riêng 125, 126 và 127 là lỗi của chính Docker: sai cờ, lệnh không chạy được, hay không tìm thấy lệnh. Lab [`code/exit/`](code/exit/) đo cả cái bẫy thường gặp khi đọc mã thoát:

```bash
code/exit/run.sh
# -> == status of the main process
# ->   sh -c 'exit 3'      -> 3
# -> == errors before the main process runs
# ->   unknown flag        -> 125
# -> == keeping the status
# ->   if ! docker run ...; then rc=$?   -> rc=0
# ->   docker run ...; rc=$?             -> rc=3
```

Trong câu `if ! docker run ...; then rc=$?`, mã đọc được là của cả biểu thức đã đảo, và nó bằng 0 đúng lúc nhánh đó chạy. Muốn giữ mã thoát thì đọc nó ngay trên dòng sau `docker run`.

## 8. Ứng dụng trên Linux (MDD)

### 8.1. Môi trường build cố định

**Bài toán.** Mọi máy build trên TeamCity và mọi lập trình viên phải compile với cùng compiler, glibc, CMake và thư viện, kể cả cách nhau nhiều tháng. Dockerfile một mình không bảo đảm được điều này. Nó bắt đầu từ tag `ubuntu:22.04` vốn có thể đổi, chạy `apt-get upgrade`, rồi clone nhánh mới nhất của vcpkg ([`setup_build_env.sh`, dòng 64](code/mdd/assemble/docker_images/x64/setup_build_env.sh#L64), [dòng 104-107](code/mdd/assemble/docker_images/x64/setup_build_env.sh#L104-L107)).

**Cách làm.** MDD build image một lần rồi lưu chính image, không chỉ lưu Dockerfile. `docker_create_images.sh` chạy `docker build -t opswat-ubuntu:22.04`, rồi `docker save` nén thành `fs/docker/x64-opswat-ubuntu.tar.gz` và cất vào Git LFS ([dòng 20-27](code/mdd/scripts/Helper/docker_create_images.sh#L20-L27)). Máy khác dùng `docker load` để nạp lại ([`docker_import_images.sh`, dòng 20](code/mdd/scripts/Helper/docker_import_images.sh#L20)), và `make_zip.sh` tự nạp khi chưa có image ([dòng 235-241](code/mdd/local-build/make_zip.sh#L235-L241)).

Lab [`code/layers/`](code/layers/) cho thấy vì sao phải lưu image. Image đang dùng có `VCPKG_MAX_CONCURRENCY=4`, trong khi Dockerfile ở cùng commit ghi 8 ([dòng 21](code/mdd/assemble/docker_images/x64/Dockerfile#L21)). Layer gốc và bản vá glibc của nó cũng khác `ubuntu:22.04` hôm nay (mục 2). Build lại từ Dockerfile sẽ ra một môi trường khác.

### 8.2. Một gói .deb cho hai đời OPD

**Bài toán.** Gói `.deb` chạy trên hệ điều hành của USB, không chạy trên máy CI. Ở commit đang xét, USB chạy OPD 3.4, tức Ubuntu 24.04.5 với glibc 2.39. Bản OPD 3.3 trước đó là Ubuntu 22.04.5 với glibc 2.35. Glibc chỉ chạy được binary build trên glibc cũ hơn hay bằng nó (mục 4).

**Cách làm.** MDD compile trong image 22.04 với GCC 11.4 và glibc 2.35 ([`docker_build_linux.sh`, dòng 39](code/mdd/scripts/Helper/docker_build_linux.sh#L39)). Bước này không cần `--privileged`, vì compile không đụng tới thiết bị. Lab [`code/mdd_abi/`](code/mdd_abi/) đọc các binary trong gói `ometadefender-drive-4.4.11.1002-Linux.deb`:

```bash
code/mdd_abi/run.sh <mdd-drive-root checkout>
# -> == ometadefender-drive-4.4.11.1002-Linux.deb
# ->   mdd                needs up to GLIBC_2.34
# ->   mdproxy            needs up to GLIBC_2.34
# ->   mdd-engine-launch  needs up to nothing, linked statically
# -> == drive OS in fs 9c714a68 (os/live/filesystem.squashfs)
# ->   Ubuntu 22.04.5 LTS, OPD 3.3.0.2001
# ->   libraries mdd needs that this OS lacks: none
# -> == drive OS in fs 1fb07156 (os/live/filesystem-x86_64.squashfs)
# ->   Ubuntu 24.04.5 LTS, OPD 3.4.0.2051
# ->   libraries mdd needs that this OS lacks: none
```

Không binary nào cần quá `GLIBC_2.34`, và mọi thư viện `mdd` cần đều có trên cả hai đời OPD. Cùng một image build đã phục vụ OPD 3.3 và đang phục vụ OPD 3.4. Công cụ build trên máy cá nhân cũng nói rõ luật này: `--native` chỉ đúng trên Ubuntu 22.04, máy khác sẽ bị cảnh báo liên kết sai glibc ([`make_zip.sh`, dòng 87](code/mdd/local-build/make_zip.sh#L87), [dòng 451-452](code/mdd/local-build/make_zip.sh#L451-L452)).

### 8.3. Dựng image đĩa trong container

**Bài toán.** `gen_dd.sh` biến một file 57 GiB thành USB: gắn loop device, chia partition, format (mục 10.1 của [block_device.md](../../filesystem/block_device/block_device.md)). Việc này cần quyền root trên thiết bị, và các node partition chỉ xuất hiện sau khi container đã chạy.

**Cách làm.** Hình dưới là bước dựng image đĩa trên máy CI. Container thấy repo và `/dev` của host qua hai bind mount, còn mọi việc với loop device do kernel của host làm.

<p align="center">
  <img src="images/mdd_build_container.svg" alt="Bước TeamCity chạy docker run; container opswat-ubuntu:22.04 với --privileged gắn repo vào /opt/Metadefender và /dev của host vào /dev; script trong container gọi kernel host để gắn loop240 và tạo partition; node mới hiện qua devtmpfs; file kết quả trong repo do root sở hữu; mã thoát trả về TeamCity">
</p>

`docker_make_creator.sh` chạy container với ba thứ ([dòng 34](code/mdd/scripts/Helper/docker_make_creator.sh#L34)):

- **`--privileged`**: đủ 41 capability để `losetup`, `mkfs` và `mount` chạy được, và quyền mở mọi block device (mục 6).
- **`-v /dev:/dev`**: để thấy `/dev/loop240` do `losetup` tạo và `loop240p1` tới `loop240p3` do kernel quét partition tạo ra. Thiếu cờ này, `losetup` thất bại như lab ở mục 6.
- **`-v ${path}:/opt/Metadefender`**: repo. Chunk và `sfdisk.json` được ghi vào `fs/dist` của repo nên còn lại sau khi container mất. Còn image 57 GiB thì nằm trong `~/mdd-vusb`, tức `/root` trong layer ghi được của container ([`gen_dd.sh`, dòng 19-21](../../filesystem/block_device/code/mdd/scripts/gen_dd.sh#L19-L21)).

`build-creators.sh` cài `parted`, `ntfs-3g`, GRUB và các công cụ khác ngay mỗi lần chạy ([dòng 14-17](code/mdd/assemble/docker_images/make-creators/build-creators.sh#L14-L17)). Vì vậy chúng nằm trong layer ghi được, không nằm trong image. Cái giá của container này là toàn quyền root trên host. Đó cũng là lý do lab của các note này chỉ ghi vào loop device do chính lab tạo.

### 8.4. Mã thoát cho TeamCity

**Bài toán.** TeamCity chỉ thấy mã thoát và output của script trên host. Một bước hỏng bên trong container, như `make_dist.sh` từ chối đóng gói con trỏ Git LFS, phải làm bước TeamCity đỏ.

**Cách làm.**

- **Trong container.** `build-creators.sh` không dùng `set -e`, nên nó tự kiểm từng lệnh và `exit 1` khi hỏng ([dòng 22-28](code/mdd/assemble/docker_images/make-creators/build-creators.sh#L22-L28), [dòng 41-44](code/mdd/assemble/docker_images/make-creators/build-creators.sh#L41-L44)). Script này là process chính của container, nên mã của nó thành mã của container.
- **Qua ranh giới.** `docker run` trả lại đúng mã đó (mục 7).
- **Trên host.** `docker_make_creator.sh` đọc mã thoát trên dòng riêng ngay sau `docker run`, rồi thoát với mã đó ([dòng 35-39](code/mdd/scripts/Helper/docker_make_creator.sh#L35-L39)). `docker_make_smc2.sh` giải thích trong comment vì sao không dùng `if ! docker run ...; then rc=$?`: khi đó mã đọc được bằng 0 và TeamCity vẫn xanh ([dòng 32-39](code/mdd/scripts/Helper/docker_make_smc2.sh#L32-L39)).

Output cũng đi cùng đường. `docker run` chạy ở chế độ foreground chuyển stdout và stderr của container về script gọi nó, nên log của TeamCity chính là log của container.

## 9. Sai lầm thường gặp

- **Tưởng image mang kernel riêng.** `FROM ubuntu:22.04` chỉ cho userland 22.04, chạy trên kernel của host (mục 3).
- **Build trên hệ điều hành mới hơn đích.** Binary build trên 24.04 có thể cần `GLIBC_2.38` và hỏng trên 22.04, kể cả khi liên kết `-static-libstdc++` (mục 4).
- **Coi tag là thứ ghim môi trường.** Tag `ubuntu:22.04` đã đổi layer gốc. Thứ ghim được là ID của image (mục 2, mục 8.1).
- **Chờ thiết bị mới hiện trong container `--privileged`.** `/dev` của nó là bản chụp lúc khởi động. Node mới cần `-v /dev:/dev` (mục 6).
- **Để file của root trong thư mục gắn từ host.** Dùng `--user` hay `chown` bằng số. `chown` theo biến `SUDO_USER` không làm gì trong container (mục 5).
- **Mất mã thoát.** `if ! docker run ...; then rc=$?` cho 0. Đọc mã ngay sau `docker run` (mục 7).
- **Coi `--privileged` là sandbox.** Container đó là root của host (mục 6).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Kernel container đang dùng | `docker run --rm IMG uname -r` |
| Layer và lệnh tạo image | `docker image inspect -f '{{.RootFS.Layers}}' IMG`, `docker history --no-trunc IMG` |
| Thay đổi trong layer ghi được | `docker diff CONTAINER` |
| Lưu và nạp image | `docker save IMG` qua `gzip`, `docker load` |
| Phiên bản glibc binary cần | `objdump -T bin` rồi lọc `GLIBC_` |
| File mang uid của host | `docker run --user UID:GID -v DIR:/w ...` |
| Giữ mã thoát | `docker run ...` rồi `rc=$?` ngay dòng sau |
| Loop device, mkfs, mount | `--privileged -v /dev:/dev` |
| Xem capability, seccomp | `grep -E 'CapEff' /proc/self/status`, `capsh --decode=MASK` |

</div>

- **Image**: layer chỉ đọc cộng cấu hình. Chỉ `RUN`, `COPY`, `ADD` thêm layer. ID của image mới là thứ ghim.
- **Container**: process của host trong namespace riêng, cùng kernel và cùng user namespace với host.
- **Glibc**: build trên cũ, chạy trên mới. MDD build trên 22.04 để chạy được trên cả OPD 22.04 lẫn 24.04.
- **Dựng image đĩa**: `--privileged` cho quyền, `-v /dev:/dev` cho node mới, bind mount repo cho kết quả.

## 11. Nguồn tham khảo

- Docker: [`docker container run`](https://docs.docker.com/reference/cli/docker/container/run/) (`--privileged`, `--rm`, `-v`), [Running containers](https://docs.docker.com/engine/containers/run/) (mã thoát 125, 126, 127; capability mặc định), [Storage drivers](https://docs.docker.com/engine/storage/drivers/) (image, layer, layer của container), [Bind mounts](https://docs.docker.com/engine/storage/bind-mounts/).
- moby `docker-v29.9.1`: [`oci_linux.go`](https://github.com/moby/moby/blob/docker-v29.9.1/daemon/oci_linux.go#L859-L864) (container privileged nhận bản chụp thiết bị của host), [`caps/defaults.go`](https://github.com/moby/moby/blob/docker-v29.9.1/daemon/pkg/oci/caps/defaults.go#L4-L20) (14 capability mặc định), [`defaults.go`](https://github.com/moby/moby/blob/docker-v29.9.1/daemon/pkg/oci/defaults.go#L117-L124) (namespace của container).
- glibc: [`stdlib.h` của 2.38](https://github.com/bminor/glibc/blob/glibc-2.38/stdlib/stdlib.h#L213-L217) (`strtol` thành `__isoc23_strtol`), [NEWS của 2.38](https://github.com/bminor/glibc/blob/glibc-2.38/NEWS#L12-L22), [`dl-version.c` của 2.35](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-version.c#L144) (thông báo `version ... not found`).
- Linux v6.8: [`devtmpfs.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/base/devtmpfs.c#L3-L10) (kernel tự tạo node thiết bị). util-linux 2.37.2: [`losetup.c`](https://github.com/util-linux/util-linux/blob/v2.37.2/sys-utils/losetup.c#L525-L526) (tạo loop device còn thiếu).
- Linux man-pages: [`ld.so(8)`](https://man7.org/linux/man-pages/man8/ld.so.8.html), [`namespaces(7)`](https://man7.org/linux/man-pages/man7/namespaces.7.html), [`capabilities(7)`](https://man7.org/linux/man-pages/man7/capabilities.7.html), [`user_namespaces(7)`](https://man7.org/linux/man-pages/man7/user_namespaces.7.html).
- MDD, umbrella repo commit `676c9979`: `scripts/Helper/docker_make_creator.sh`, `docker_build_linux.sh`, `docker_make_smc2.sh`, `docker_create_images.sh`, `docker_import_images.sh`, `assemble/docker_images/x64/Dockerfile`, `setup_build_env.sh`, `run_in_docker.sh`, `assemble/docker_images/make-creators/build-creators.sh`, `build-smc2.sh`, `local-build/make_zip.sh`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/). Dòng 28 của `make_zip.sh`, tên một secret dùng để ký manifest, được thay bằng `"<redacted>"`.
