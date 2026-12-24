# CAP_DAC_READ_SEARCH

> Note con của [capabilities.md](../../capabilities.md). Đọc note đó trước để nắm năm tập capability, con dấu file, chế độ an toàn (`AT_SECURE`) và ambient. Note này chỉ bàn riêng `CAP_DAC_READ_SEARCH`: nó cho phép chính xác gì, rủi ro thật của nó, và cách cấp nó cho một service non-root cần đọc mọi file. Điều đáng ngạc nhiên nhất: capability "chỉ đọc" này đủ để thoát khỏi container, vì nó mở cửa `open_by_handle_at(2)`.
>
> Đo trên Ubuntu 22.04, kernel `6.8.0-40-generic`, glibc 2.35. Lab nằm trong [capabilities.md](../../capabilities.md). Code MDD chép nguyên file nằm ở [`code/mdd/`](../../code/mdd/).

## 1. Ý chính cần nắm

**`CAP_DAC_READ_SEARCH`** là capability số 2, mask `0x4`. Nó bỏ qua kiểm tra quyền đọc file, và quyền đọc và đi vào thư mục.

> Quyền này đọc được mọi file trên máy nhưng không ghi được file nào. Ranh giới đó nằm ngay trong `generic_permission()`: chỉ một yêu cầu đọc thuần mới được bỏ qua kiểm tra.

- **Là gì**: một bit trong năm tập capability, cho đọc mọi file và đi vào mọi thư mục, bất kể owner hay mode.
- **Để làm gì**: cho một service non-root, ví dụ engine quét virus, đọc file của user khác và file chỉ root đọc được.
- **Vì sao phải cẩn thận**: "chỉ đọc" vẫn là đọc mọi bí mật trên máy, và quyền này mở `open_by_handle_at(2)`, đường thoát container "shocker" năm 2014 (mục 3).

## 2. Phạm vi quyền

`CAP_DAC_READ_SEARCH` giống một chìa khoá vạn năng chỉ dùng để đọc. Process giữ nó mở được mọi file để đọc, đi vào được mọi thư mục, bất kể owner hay mode. Nhưng nó không ghi và không chạy được thứ gì vốn không được phép.

Man page `capabilities(7)` định nghĩa:

> CAP_DAC_READ_SEARCH: Bypass file read permission checks and directory read and execute permission checks; invoke open_by_handle_at(2); use the linkat(2) AT_EMPTY_PATH flag...

Ranh giới "chỉ đọc" nằm trong code. Trong `generic_permission()` ([`fs/namei.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/fs/namei.c) dòng 400-443), sau khi kiểm mode và ACL thường đã thất bại:

```c
/* non-directory */
mask &= MAY_READ | MAY_WRITE | MAY_EXEC;
if (mask == MAY_READ)
    if (capable_wrt_inode_uidgid(idmap, inode, CAP_DAC_READ_SEARCH))
        return 0;
/* Read/write DACs are always overridable.
 * Executable DACs are overridable when there is at least one exec bit set. */
if (!(mask & MAY_EXEC) || (inode->i_mode & S_IXUGO))
    if (capable_wrt_inode_uidgid(idmap, inode, CAP_DAC_OVERRIDE))
        return 0;
```

Điều kiện `mask == MAY_READ` là mấu chốt. Chỉ một yêu cầu đọc thuần mới được `CAP_DAC_READ_SEARCH` bỏ qua kiểm tra. Mở file bằng `O_RDWR` là `MAY_READ | MAY_WRITE`, không khớp điều kiện. Vì vậy capability này không bao giờ cho ghi file thường.

`CAP_DAC_OVERRIDE` là mức mạnh hơn. Nó cho cả đọc và ghi. Riêng quyền chạy, nó chỉ cho khi file có ít nhất một bit `x`. File không có bit `x` nào thì cả `CAP_DAC_OVERRIDE` lẫn root đều nhận `EACCES`.

Bảng dưới suy từ `generic_permission()` ở trên. Riêng ô đọc file `0600` có số đo ở lab của [capabilities.md](../../capabilities.md), mục 5:

<div align="center">

| Thao tác | `CAP_DAC_READ_SEARCH` | `CAP_DAC_OVERRIDE` | root |
|:---|:---:|:---:|:---:|
| Đọc file `0600` của root | Có | Có | Có |
| Ghi file `0600` của root | Không | Có | Có |
| Chạy file có ít nhất một bit `x` nhưng không cho mình | Không | Có | Có |
| Chạy file không có bit `x` nào | Không | Không | Không |
| Đi vào thư mục `0700` của root | Có | Có | Có |

</div>

## 3. Rủi ro an ninh

"Chỉ đọc" không có nghĩa là vô hại. `CAP_DAC_READ_SEARCH` còn cho gọi `open_by_handle_at(2)`. Hàm này mở file bằng một "handle" dựa trên số inode, bỏ qua kiểm tra theo đường dẫn.

Lỗ hổng "shocker" năm 2014 dùng đúng đường này để thoát container Docker. Ứng dụng trong container giữ cap này và đi lần cây inode của host, bắt đầu từ inode 2 là thư mục gốc, mà không cần đường dẫn nào. Trên `v6.8`, `open_by_handle_at` đòi cap trong user namespace gốc, nên giữ cap trong một user namespace lồng bên trong là không đủ. Từ năm 2014, Docker bỏ `CAP_DAC_READ_SEARCH` khỏi bộ cap mặc định. 14 cap mặc định hiện nay không có nó.

Hai hệ quả thực tế:

- **Đọc mọi bí mật trên máy.** Process giữ cap này đọc được `/etc/shadow`, private key TLS và SSH, token, database của ứng dụng khác. Không chỉ dữ liệu cần quét.
- **Người chạy được launcher cũng có quyền này.** Nếu cấp qua launcher, ai chạy được launcher là có cap ([capabilities.md](../../capabilities.md), mục 11). Coi cả group được phép chạy launcher là group nắm `CAP_DAC_READ_SEARCH`.

> Với một service quét file độc hại, code giữ quyền này chính là các parser dễ bị khai thác nhất. Cấp nó là một quyết định an ninh cần cân nhắc, không phải tuỳ chọn bật cho tiện.

## 4. Bài toán đọc mọi file

Một service quét virus chạy bằng user thường, ví dụ `metascan`, cần đọc mọi file trên đĩa khách: file của user khác, file `0600` của root, cả file `0000`. Mô hình DAC chỉ có hai lựa chọn ([capabilities.md](../../capabilities.md), mục 2). Root thì được tất, kể cả ghi, xoá và chạy. Non-root thì nhận `EACCES`.

Các cách cấp quyền đọc:

<div align="center">

| Cách | Phạm vi quyền | Chạm vào dữ liệu | Ở đâu |
|:---|:---|:---:|:---|
| Chạy service bằng root | Toàn bộ root | Không | capabilities.md, mục 12 |
| setuid-root hoặc `sudo` | Toàn bộ root, kèm chế độ an toàn | Không | capabilities.md, mục 12 |
| Con dấu `cap_dac_read_search` trên binary | Chỉ quyền đọc, một binary | Không | capabilities.md, mục 5 và 6 |
| Launcher và ambient | Chỉ quyền đọc, cả cây process | Không | capabilities.md, mục 11 |
| ACL, `chown` hay `chmod` | Mở quyền trên từng file | Có, sửa ctime và mode | Mục 5 |
| bindfs, idmapped mount, copy tạm | Một view hoặc một bản sao | Không, bản gốc giữ nguyên | Mục 5 |
| Truyền fd qua `SCM_RIGHTS` | Process root mở file rồi trao fd | Không | Mục 5 |

</div>

> MDD chọn launcher và ambient (mục 6): cấp đúng một quyền đọc cho cả cây process, không đụng vào dữ liệu khách.

## 5. Các cách không dùng capability

Các cách dưới đây không cấp quyền cho process. Chúng đổi dữ liệu, hoặc đổi cách nhìn dữ liệu. "Tới con" là quyền có đi xuống process con không. "Secure" là có bật `AT_SECURE` không.

<div align="center">

| Cách | Tới con | Secure | Rủi ro | Giá và giới hạn |
|:---|:---:|:---:|:---|:---|
| ACL (`setfacl u:svc:r`) | Không áp dụng | Không | Thấp | Sửa ctime và mode của file, filesystem phải hỗ trợ ACL |
| idmapped mount | Không áp dụng | Không | Thấp | Không giúp file `0000`, cần `CAP_SYS_ADMIN` và filesystem hỗ trợ |
| bindfs (FUSE) | Không áp dụng | Không | Daemon root chạy trên cây không tin cậy | Chậm vì FUSE, đo được tới -83%, thêm một gói |
| Copy ra chỗ tạm | Không áp dụng | Không | Thêm một bản sao của dữ liệu nhạy cảm | Tốn dung lượng bằng kích thước file |
| Truyền fd qua `SCM_RIGHTS` ([socket.md mục 7](../../../../../multithread/process/ipc/socket/socket.md#7-truyền-fd-bằng-scm_rights)) | Có, theo fd | Không | Thấp nhất, worker không giữ cap | Worker phải nhận fd thay vì đường dẫn |

</div>

Chi phí và phạm vi của từng cách:

- **Dung lượng.** Chỉ cách copy ra chỗ tạm là tốn: nó ghi lại cả file, ví dụ 8 GB mỗi lần với một file swap. bindfs và idmapped mount chỉ là một view, không copy gì và không tạo gì trên đĩa khách. Launcher không copy, không mount, chỉ thêm một binary khoảng 900 KB.
- **Phạm vi.** bindfs thường mount cả volume nhưng chỉ được dùng khi file bị từ chối. Thiết kế ambient thì ngược lại: quyền là vĩnh viễn và toàn cục. Mọi engine đọc được cả filesystem của máy lẫn mọi đĩa đang mount, không chỉ đĩa khách lúc quét. Đó là đánh đổi lớn nhất của nó: đơn giản, không chạm dữ liệu, nhưng phạm vi rộng.

ACL, `chown` hay `chmod` bị loại vì chúng sửa ctime và mode của chính file cần quét. Một công cụ forensic phải quét file nguyên trạng. `chown` còn xoá luôn con dấu capability và bit setuid của file đó.

## 6. Ứng dụng trong MDD

### 6.1. Engine không đọc được file của root

**Bài toán.** Khi quét một ổ Linux, MD Core không đọc được các file như `/swap.img` (8 GB, `-rw------- root root`), vì Core chạy bằng user `metascan`. MDD khi đó phải upload cả file cho Core qua HTTP. Với file vài GB, mỗi lần upload chờ tới timeout khoảng 10 phút rồi thử lại, và quá trình quét đứng ở 98% hàng giờ. Core cần đọc file ngay tại chỗ.

**Cách làm.** Core (`ometascan`) không tự quét file. Mỗi engine (AhnLab, Bitdefender, ESET...) chạy trong một process `engineprocess` riêng, do Core sinh ra bằng Qt `QProcess`. Core chèn `LD_LIBRARY_PATH=<engine_dir>:/usr/lib/ometascan` để engine tìm thư viện của vendor. 13 engine ship `oms_engine.so` không có RPATH, nên chỉ nạp được nhờ biến này. Core luôn chạy đúng đường dẫn cố định `/usr/lib/ometascan/engineprocess` mà không kiểm đó là file gì. Đó là chỗ MDD chen vào chuỗi.

MDD thay file đó bằng một wrapper. Binary ELF gốc được đổi tên thành `engineprocess.original`, và `engineprocess` trở thành wrapper `/bin/sh` trỏ sang launcher. Core không bị sửa gì, nó vẫn chạy đúng đường dẫn cũ. Hình dưới là chuỗi process sau khi đổi:

<p align="center">
  <img src="images/mdd_engine_chain.svg" alt="Chuỗi ometascan, wrapper engineprocess, mdd-engine-launch, nice, engineprocess.original và helper, kèm việc mỗi chặng làm">
</p>

Script boot [`mdd-init.sh`](../../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L120-L153) làm ba việc theo đúng thứ tự:

1. Nếu `engineprocess` vẫn là ELF thật (vừa cài lại gói Core) thì đổi tên nó thành `.original`, rồi ghi wrapper ([dòng 120-140](../../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L120-L140)).
2. `chown` launcher trước, rồi `chmod 0750`, rồi mới `setcap`, vì `chown` xoá con dấu ([dòng 142-147](../../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L142-L147)).
3. Nối thêm cap vào con dấu sẵn có của `ometascan`, không thay bốn cap cũ ([dòng 148-153](../../code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L148-L153)).

Bước 2 và 3 trong code:

```bash
if [ -f "$LAUNCHER" ]; then
    chown root:metascan "$LAUNCHER"
    chmod 0750 "$LAUNCHER"
    setcap cap_dac_read_search=p "$LAUNCHER"
fi
ometascan_caps=$(getcap /usr/sbin/ometascan | awk '{print $2}')
case "$ometascan_caps" in
    *cap_dac_read_search*) ;;
    *=ep) setcap "${ometascan_caps%=ep},cap_dac_read_search=ep" /usr/sbin/ometascan ;;
    *) echo "unexpected file capabilities on /usr/sbin/ometascan: $ometascan_caps, not granting cap_dac_read_search" ;;
esac
```

`ometascan` cần dấu `=ep`, còn launcher chỉ cần `=p`. Trước khi nhận một yêu cầu quét theo đường dẫn, chính `ometascan` mở file để kiểm tra, nên nó cần cap trong effective. Thiếu cap trên `ometascan` thì bước kiểm tra này trả lỗi 500, và MDD vẫn upload dù engine đọc được file. Launcher không mở file nào, chỉ cần cap trong permitted để nâng ambient.

### 6.2. Kết quả trên engine thật

Bốn cách được thử với `oms_engine.so` thật của ClamAV và McAfee. uid `metascan` được giả lập bằng `setpriv --reuid=metascan --regid=metascan --init-groups --inh-caps=-all --ambient-caps=-all`.

<div align="center">

| Cách cấp | `CapAmb` của engine | `AT_SECURE` | `LD_LIBRARY_PATH` | `dlopen` của engine | Đọc file root | Helper đọc |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|
| Không cấp gì | `0x0` | 0 | set | OK | `EACCES` | - |
| Wrapper và launcher | `0x4` | 0 | set | OK | OK | OK |
| Launcher không có wrapper | `0x4` | 0 | unset | FAIL | OK | - |
| Dấu `=ep` trên engine | `0x0` | 1 | unset | FAIL | OK | - |

</div>

Dòng thứ ba cho thấy bước cất biến môi trường là bắt buộc: engine có cap nhưng mất `LD_LIBRARY_PATH`. Dòng cuối cho thấy đóng dấu thẳng lên engine không dùng được: chế độ an toàn xoá biến, và `dlopen` báo `libQt6NetworkMSE.so.6: cannot open shared object file`.

### 6.3. Kiểm chứng trên thiết bị

Sau khi boot, kiểm tra tĩnh:

<div align="center">

| Lệnh | Kết quả đúng |
|:---|:---|
| `getcap /opt/ometadefender-drive/mdd-engine-launch` | `cap_dac_read_search=p` |
| `ls -l /opt/ometadefender-drive/mdd-engine-launch` | `-rwxr-x--- root metascan` |
| `getcap /usr/sbin/ometascan` | `cap_chown,cap_dac_read_search,cap_fowner,cap_setgid,cap_setuid=ep` |
| `head -1 /usr/lib/ometascan/engineprocess` | `#!/bin/sh` |

</div>

Trong lúc quét, engine phải có quyền trong ambient:

```bash
grep CapAmb /proc/$(pgrep -f engineprocess.original | head -1)/status
# -> CapAmb:	0000000000000004
```

Log Core `/var/log/ometascan/ometascan.log` cho biết file được quét tại chỗ hay qua upload. Có dòng `request accepted` với `filepath='/media/DiskN/...'` và không có `Could not open file for reading` nghĩa là Core đã đọc file trực tiếp.

> File dùng để test phải nhỏ hơn `scan.max_file_size` trong settings của MDD. Core kiểm kích thước trước quyền đọc. File quá cỡ bị từ chối vì kích thước, và không bao giờ đi tới bước kiểm quyền.

## 7. Sai lầm thường gặp

- **"Chỉ đọc thì cấp thoải mái."** Quyền này đọc được mọi bí mật trên máy và mở `open_by_handle_at(2)`. Docker bỏ nó khỏi bộ cap mặc định sau vụ "shocker" (mục 3).
- **"Mở `O_RDWR` thì cap này cũng cho qua."** Không. Chỉ yêu cầu đọc thuần (`mask == MAY_READ`) mới được bỏ qua kiểm tra (mục 2).
- **"Cấp cho binary chính `ometascan` là đủ."** Việc đọc file nằm ở engine và helper, tức process con, mà con dấu file không tới được process con ([capabilities.md](../../capabilities.md), mục 6).
- **"`setcap cap_dac_read_search=ep` lên `ometascan` là xong."** `setcap` với `=` thay cả bộ dấu và xoá bốn cap sẵn có của Core. Phải đọc `getcap` rồi nối thêm (mục 6.1).
- **"Test bằng một file thật to như `swap.img` 8 GB."** Core kiểm kích thước trước quyền đọc. File vượt `scan.max_file_size` bị từ chối vì kích thước, và không chạm tới đường kiểm quyền (mục 6.3).
- **"Log mdproxy không có `[CurlRetry]` nghĩa là Core đã quét tại chỗ."** Upload thành công ngay lần đầu cũng không ghi dòng đó. Phải xem log Core: có `request accepted` với `filepath='/media/...'` và không có `Could not open file for reading` (mục 6.3).

## 8. Tóm tắt nhanh (cheat sheet)

- **`CAP_DAC_READ_SEARCH`**: bit 2, mask `0x4`. Bỏ qua kiểm tra đọc file, đọc và đi vào thư mục. Không ghi, không chạy.
- **Ranh giới nằm trong code**: `generic_permission()` chỉ bỏ qua kiểm tra khi `mask == MAY_READ`.
- **Rủi ro**: đọc mọi bí mật trên máy, và `open_by_handle_at(2)` (shocker 2014, trên `v6.8` cần cap ở user namespace gốc). Docker không cấp nó mặc định.
- **Cấp cho cả cây process**: launcher binary tĩnh mang dấu `=p`, gọi `capset` rồi `prctl(PR_CAP_AMBIENT_RAISE)`, kèm wrapper cất biến môi trường ([capabilities.md](../../capabilities.md), mục 11).
- **Trên MDD**: wrapper `engineprocess`, rồi `mdd-engine-launch` (`=p`, `0750 root:metascan`), rồi `nice`, rồi `engineprocess.original`. `ometascan` được nối thêm `cap_dac_read_search=ep`.
- **Kiểm chứng**: `grep CapAmb /proc/<pid>/status` ra `0000000000000004`, và log Core có `filepath='/media/...'`, không có `Could not open file for reading`.

## 9. Nguồn tham khảo

- Linux man-pages - [`capabilities(7)`](https://man7.org/linux/man-pages/man7/capabilities.7.html) - mục `CAP_DAC_READ_SEARCH`: định nghĩa chính thức.
- Linux man-pages - [`open_by_handle_at(2)`](https://man7.org/linux/man-pages/man2/open_by_handle_at.2.html) - API mở file bằng handle, lý do cap này nguy hiểm hơn vẻ ngoài.
- Linux kernel `v6.8` - [`fs/namei.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/fs/namei.c) - `generic_permission()`: ranh giới chỉ đọc của `CAP_DAC_READ_SEARCH`.
- Sebastian Krahmer - [oss-security, "shocker" Docker breakout](https://www.openwall.com/lists/oss-security/2014/06/18/4) (2014) - `CAP_DAC_READ_SEARCH` cùng `open_by_handle_at`. CVE-2014-3519 là bản OpenVZ của cùng lỗi.
