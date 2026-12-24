# WAL (write-ahead log)

> Note này đọc sau mục 1 và 2 của [recovery.md](../recovery.md), phần giới thiệu hai cơ chế, và sau [journal.md](../journal/journal.md), vì note so WAL với rollback journal ở mục 1, 2.2 và 6. Ở đây là WAL: định dạng file `-wal` và `-shm`, cách reader chọn snapshot, checkpoint, việc ghi lại log từ đầu (WAL reset), và khôi phục sau crash. Số sync và độ bền khi mất điện của WAL được so với rollback journal ở [recovery.md](../recovery.md) mục 3.
>
> Điều đáng ngạc nhiên nhất: `-wal` có header sai magic, sai page size hay sai checksum bị coi là log rỗng, và không có lỗi nào báo điều đó. Reader chỉ thấy những gì checkpoint đã chép về file database, và khi connection cuối đóng, `-wal` bị xoá cùng mọi commit chưa checkpoint (mục 6).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, gcc 11.4, Python 3.10 và strace 5.16. `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Lệnh trong note gọi CLI này theo tên, nên cần đặt nó vào PATH. Các chương trình C biên dịch thẳng amalgamation `sqlite3.c` của cùng phiên bản, với `HAVE_FDATASYNC=1` như bản CLI, nên mọi lần sync là `fdatasync()`. Nhiều chương trình `#include "sqlite3.c"` để đọc trực tiếp trạng thái bên trong của connection. Page dài 4096 byte nếu không ghi khác.

## 1. Ý chính cần nắm

> WAL là redo log. Commit không chép bản gốc vào journal mà ghi bản mới của mỗi page bị sửa vào cuối file `-wal`, mỗi bản là một frame. File database không bị ghi lúc commit. Reader tìm bản mới nhất của page trong phần `-wal` tới commit cuối lúc nó bắt đầu đọc, không thấy mới đọc file database. Về sau, một checkpoint chép bản mới nhất của mỗi page về file database. Sau crash, connection mở đầu tiên đọc lại `-wal` và chỉ giữ các frame tới commit hợp lệ cuối cùng.

- **Là gì**: file `-wal` gồm header 32 byte rồi các frame, mỗi frame là header 24 byte cộng một page. File `-shm` chứa wal-index: page nào nằm ở frame nào, cùng trạng thái dùng chung của các connection (mục 2).
- **Để làm gì**: commit chỉ ghi nối vào cuối một file, và ở `FULL` chỉ sync file đó một lần. Commit đầu của một log mới sync thêm một lần cho header 32 byte (mục 4, [recovery.md mục 3.1](../recovery.md#31-điểm-sync-theo-mức-synchronous)). Reader đọc snapshot của mình trong lúc writer ghi frame mới (mục 3). Cách reader và writer chạy song song nằm ở [concurrency.md mục 4](../../concurrency/concurrency.md#4-reader-và-writer-ở-wal-mode).
- **Vì sao cần checkpoint**: `-wal` dài thêm sau mỗi commit. Checkpoint chép page về file database, nhưng không chép qua frame mà một reader còn cần. Log chỉ được ghi lại từ đầu sau khi một checkpoint đã chép mọi frame, tức `nBackfill` bằng `mxFrame` (mục 4, 5).

## 2. Hai file của WAL

WAL dùng hai file đi kèm file database. File `-wal` là log, và là nguồn dữ liệu duy nhất khi khôi phục: header 32 byte, rồi các frame. File `-shm` được mọi connection map vào bộ nhớ. Nó chứa wal-index, chỉ mục cho biết page nào nằm ở frame nào, cùng trạng thái dùng chung của các connection, và luôn dựng lại được từ `-wal`. Mục 2.1 và 2.2 đọc header và từng frame header của `-wal`, mục 2.3 đọc header của `-shm`. Mục 3 tới 6 là các quy tắc dùng chúng: reader chọn snapshot, checkpoint, ghi lại log từ đầu, và khôi phục.

### 2.1. Header của file WAL

File `-wal` bắt đầu bằng một header 32 byte, gồm tám số nguyên 32 bit big-endian ([`wal.c` dòng 34-44](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L34-L44)). Writer ghi header khi nó ghi frame đầu tiên của một log mới, tức khi `mxFrame` bằng 0 ([`wal.c` dòng 4087-4100](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4087-L4100)). `mxFrame` là số frame của log tính tới commit cuối, mục 2.3 đọc nó trong `-shm`.

Chương trình dưới đây chạy bốn transaction ở WAL mode. T1 tạo bảng 20 row trên 5 page. T2, T3, T4 mỗi transaction sửa một row. Sau mỗi `COMMIT`, nó chép `-wal` ra trong lúc connection còn mở, vì connection cuối cùng đóng sẽ checkpoint rồi xoá `-wal` (mục 4). Một bộ decode viết bằng Python đọc header và từng frame header. Salt lấy từ PRNG của SQLite, nên `.testctrl prng_seed 7` cố định chúng như ở [journal.md mục 2.1](../journal/journal.md#21-cấu-trúc-file-journal).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the WAL header and the frame headers of a WAL database from real bytes:
# four transactions (T1 creates a table on 5 pages, T2-T4 change one row each),
# a copy of the -wal taken after each COMMIT while the connection is open,
# then every header field and every frame header decoded by Python.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash walfmt-layout.sh
set -e

sqlite3 t.db <<'EOF'
.testctrl prng_seed 7
PRAGMA page_size=4096;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
SELECT 'page_size = ' || page_size FROM pragma_page_size;
BEGIN;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('%0500d', i) FROM s;
COMMIT;
.shell cp t.db-wal T1.wal
UPDATE t SET v = printf('%0500d', 1001) WHERE id = 1;
.shell cp t.db-wal T2.wal
UPDATE t SET v = printf('%0500d', 1020) WHERE id = 20;
.shell cp t.db-wal T3.wal
UPDATE t SET v = printf('%0500d', 2001) WHERE id = 1;
.shell cp t.db-wal T4.wal
.print table t b-tree pages (pageno | path | cells):
SELECT pageno, path, ncell FROM dbstat WHERE name = 't' ORDER BY pageno;
.print leaves in key order hold ids 1-8 (/000/), 9-16 (/001/), 17-20 (/002/)
EOF

python3 -I - <<'PY'
import hashlib, os, struct

HDR, FHDR, PAGE = 32, 24, 4096
data = open("T4.wal", "rb").read()
print("sha256(-wal after T4) =", hashlib.sha256(data).hexdigest()[:16])

h = data[:HDR]
names = ["magic", "format version", "page size", "checkpoint seq",
         "salt-1", "salt-2", "checksum-1", "checksum-2"]
vals = struct.unpack(">8I", h)
print("WAL header (32 bytes, eight big-endian u32):")
for i, (n, v) in enumerate(zip(names, vals)):
    raw = " ".join("%02x" % b for b in h[4 * i:4 * i + 4])
    note = ""
    if n == "magic":
        if v & 1:
            note = "low bit 1: checksum words big-endian"
        else:
            note = "low bit 0: checksum words little-endian"
    elif n in ("format version", "page size", "checkpoint seq"):
        note = "= %d" % v
    elif n in ("salt-1", "salt-2"):
        note = "random (SQLite PRNG, seed 7)"
    else:
        note = "checksum of header bytes 0-23"
    print("  off %2d  %s  %-14s 0x%08x %s" % (4 * i, raw, n, v, note))

# Which transaction wrote which frame: frame count of each copy.
nframes = []
for k in range(1, 5):
    size = os.path.getsize("T%d.wal" % k)
    n, rem = divmod(size - HDR, FHDR + PAGE)
    nframes.append(n)
    print("after T%d: -wal size %d = 32 + %d * (24 + 4096) + %d" % (k, size, n, rem))
txn = {}
prev = 0
for k, n in enumerate(nframes, 1):
    for f in range(prev + 1, n + 1):
        txn[f] = "T%d" % k
    prev = n

print("frame offset page commit salt-1     salt-2     checksum-1 checksum-2 txn")
n = (len(data) - HDR) // (FHDR + PAGE)
for f in range(1, n + 1):
    off = HDR + (f - 1) * (FHDR + PAGE)
    pg, commit, s1, s2, c1, c2 = struct.unpack(">6I", data[off:off + FHDR])
    print("%5d %6d %4d %6d %08x   %08x   %08x   %08x   %s"
          % (f, off, pg, commit, s1, s2, c1, c2, txn[f]))
print("file size %d == 32 + %d * (24 + 4096) = %d: %s"
      % (len(data), n, HDR + n * (FHDR + PAGE),
         "yes" if len(data) == HDR + n * (FHDR + PAGE) else "no"))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash walfmt-layout.sh
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> page_size = 4096
# -> table t b-tree pages (pageno | path | cells):
# -> 2|/|2
# -> 3|/000/|8
# -> 4|/001/|8
# -> 5|/002/|4
# -> leaves in key order hold ids 1-8 (/000/), 9-16 (/001/), 17-20 (/002/)
# -> sha256(-wal after T4) = 41e417c123d64383
# -> WAL header (32 bytes, eight big-endian u32):
# ->   off  0  37 7f 06 82  magic          0x377f0682 low bit 0: checksum words little-endian
# ->   off  4  00 2d e2 18  format version 0x002de218 = 3007000
# ->   off  8  00 00 10 00  page size      0x00001000 = 4096
# ->   off 12  00 00 00 00  checkpoint seq 0x00000000 = 0
# ->   off 16  55 41 53 56  salt-1         0x55415356 random (SQLite PRNG, seed 7)
# ->   off 20  a6 03 69 f1  salt-2         0xa60369f1 random (SQLite PRNG, seed 7)
# ->   off 24  2b 3a 44 68  checksum-1     0x2b3a4468 checksum of header bytes 0-23
# ->   off 28  d4 8b 1f b3  checksum-2     0xd48b1fb3 checksum of header bytes 0-23
# -> after T1: -wal size 20632 = 32 + 5 * (24 + 4096) + 0
# -> after T2: -wal size 24752 = 32 + 6 * (24 + 4096) + 0
# -> after T3: -wal size 28872 = 32 + 7 * (24 + 4096) + 0
# -> after T4: -wal size 32992 = 32 + 8 * (24 + 4096) + 0
# -> frame offset page commit salt-1     salt-2     checksum-1 checksum-2 txn
# ->     1     32    1      0 55415356   a60369f1   1a1e1011   eca473ec   T1
# ->     2   4152    2      0 55415356   a60369f1   f929815f   5ec00bec   T1
# ->     3   8272    3      0 55415356   a60369f1   da9284f9   04700871   T1
# ->     4  12392    4      0 55415356   a60369f1   586eb493   92592ac8   T1
# ->     5  16512    5      5 55415356   a60369f1   09fa9210   58cdd6e3   T1
# ->     6  20632    3      5 55415356   a60369f1   cca92bee   845b772d   T2
# ->     7  24752    5      5 55415356   a60369f1   7dcc1c17   50982d54   T3
# ->     8  28872    3      5 55415356   a60369f1   dda03791   686b443b   T4
# -> file size 32992 == 32 + 8 * (24 + 4096) = 32992: yes
```

</details>

Hình dưới là file `-wal` sau T4, vẽ theo Output:

<p align="center">
  <img src="images/wal_layout.svg" alt="File WAL 32992 byte: header 32 byte gồm magic, version, page size, checkpoint sequence, hai salt và hai checksum, rồi tám frame 4120 byte bắt đầu ở offset 32, 4152 và cứ thế. Mỗi frame gồm frame header 24 byte (số page, commit size, salt-1, salt-2, checksum-1, checksum-2) và 4096 byte page. Frame 1 tới 5 là T1, chỉ frame 5 có commit size 5. Frame 6, 7, 8 là T2, T3, T4, mỗi frame là một commit frame. Checksum nối thành chuỗi từ header qua từng frame">
</p>

Các trường của header, đọc từ Output. Cột cuối là điều bước khôi phục kiểm (`walIndexRecover()`), và mục 6 chạy từng ca lỗi:

<div align="center">

| Offset | Độ dài | Byte | Giá trị | Ý nghĩa | Bên đọc kiểm |
|---:|---:|:---|:---|:---|:---|
| 0 | 4 | `37 7f 06 82` | magic | Bit thấp bằng 0: checksum tính trên word little-endian | Sai magic thì coi log là rỗng |
| 4 | 4 | `00 2d e2 18` | 3007000 | Phiên bản định dạng | Khác 3007000 thì `SQLITE_CANTOPEN` |
| 8 | 4 | `00 00 10 00` | 4096 | Page size | Không phải lũy thừa của 2 từ 512 tới 65536 thì coi log là rỗng |
| 12 | 4 | `00 00 00 00` | 0 | Checkpoint sequence: số lần log được ghi lại từ đầu | Không kiểm |
| 16 | 4 | `55 41 53 56` | salt-1 | Số ngẫu nhiên, tăng 1 mỗi lần log ghi lại từ đầu | Mọi frame phải mang đúng salt này |
| 20 | 4 | `a6 03 69 f1` | salt-2 | Số ngẫu nhiên mới mỗi lần log ghi lại từ đầu | Như salt-1 |
| 24 | 4 | `2b 3a 44 68` | checksum-1 | Checksum của byte 0-23 | Sai thì coi log là rỗng |
| 28 | 4 | `d4 8b 1f b3` | checksum-2 | Phần thứ hai của checksum đó | Như checksum-1 |

</div>

Bước khôi phục kiểm magic và page size trước ([`wal.c` dòng 1446-1452](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1446-L1452)), rồi checksum header ([dòng 1460-1467](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1460-L1467)), rồi version ([dòng 1471-1475](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1471-L1475)). Thứ tự này quyết định mã lỗi. Đổi version mà để nguyên checksum header thì checksum sai trước, nên log bị coi là rỗng và không có lỗi nào. Chỉ khi checksum header được tính lại cho khớp, version sai mới cho `SQLITE_CANTOPEN` (mục 6).

Magic có hai giá trị, `0x377f0682` và `0x377f0683`. Writer đặt bit thấp theo thứ tự byte của máy ghi ([`wal.c` dòng 4092](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4092)), và x86-64 là little-endian nên bit đó bằng 0. Bit này chỉ quyết định cách tính checksum (mục 2.2). Mọi trường của header vẫn lưu big-endian, kể cả hai checksum.

Hai salt được rút từ PRNG khi writer ghi header của một log mới mà checkpoint sequence bằng 0, như khi file `-wal` vừa được tạo ([`wal.c` dòng 4096](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4096)). Mỗi lần log ghi lại từ đầu, `walRestartLog()` rút một số ngẫu nhiên mới ([dòng 3883-3884](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3883-L3884)), và `walRestartHdr()` tăng checkpoint sequence, tăng salt-1 thêm 1, đặt salt-2 bằng số mới đó ([dòng 2156-2159](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2156-L2159), mục 5). Frame của lần ghi trước còn nằm trong file nhưng mang salt cũ, nên không bị coi là hợp lệ.

### 2.2. Frame và checksum

Mỗi frame gồm frame header 24 byte và nội dung page. Frame thứ $k$ bắt đầu ở offset $32 + (k - 1) \cdot 4120$ ([`wal.c` dòng 498-500](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L498-L500)), đúng cột `offset` của Output. Frame header gồm sáu số 32 bit big-endian ([`wal.c` dòng 46-57](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L46-L57)):

<div align="center">

| Offset | Độ dài | Ví dụ ở frame 5 | Ý nghĩa | Bên đọc kiểm |
|---:|---:|:---|:---|:---|
| 0 | 4 | 5 | Số page | Bằng 0 thì frame không hợp lệ |
| 4 | 4 | 5 | Commit size: số page của database sau commit, 0 nếu không phải frame cuối của transaction | Khác 0 là commit frame |
| 8 | 4 | `55415356` | salt-1, chép từ header | Phải bằng salt-1 của header |
| 12 | 4 | `a60369f1` | salt-2, chép từ header | Phải bằng salt-2 của header |
| 16 | 4 | `09fa9210` | checksum-1 | Phải bằng checksum tính nối tiếp |
| 20 | 4 | `58cdd6e3` | checksum-2 | Như checksum-1 |

</div>

Bảng frame của Output cho thấy writer ghi gì ở mỗi commit:

- **T1 ghi frame 1 tới 5, là page 1 tới 5 theo thứ tự.** Pager đưa danh sách page bẩn đã sắp theo số page ([`pcache.c` dòng 783-823](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L783-L823)). Chỉ frame cuối, frame 5, có commit size khác 0 ([`wal.c` dòng 4167](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4167)).
- **T2, T3, T4 mỗi transaction ghi đúng một frame.** Frame đó là page lá chứa row bị sửa. Không có frame nào cho page 1: ở WAL mode, commit không tăng bộ đếm thay đổi trong header database. Nhánh WAL của commit chỉ đưa danh sách page bẩn xuống WAL ([`pager.c` dòng 6546-6558](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6546-L6558)), còn nhánh rollback mới gọi `pager_incr_changecounter()` ([dòng 6636](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6636)).
- **Frame 8 là page 3 lần nữa, ghi nối vào cuối.** Writer chỉ ghi đè một frame cũ khi frame đó do chính transaction đang chạy ghi ([`wal.c` dòng 4147-4151](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4147-L4151)). T4 là transaction mới, nên page 3 có ba frame: 3, 6 và 8.

Commit frame là nơi transaction thật sự tồn tại trong log. Frame không phải commit frame chỉ được dùng khi có một commit frame hợp lệ đứng sau nó. Vì vậy điểm commit ở WAL mode là lúc commit frame được ghi xong. Ở `synchronous=FULL`, writer sync `-wal` ngay sau đó, trước khi commit trả về ([`wal.c` dòng 4195-4213](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4195-L4213)). Một transaction chết trước khi ghi commit frame để lại các frame không ai dùng (mục 6).

Theo comment ở [`wal.c` dòng 59-68](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L59-L68), một frame hợp lệ khi và chỉ khi hai salt của nó bằng salt của header, và checksum của nó bằng checksum tính nối tiếp từ header qua mọi frame tới frame đó. `walDecodeFrame()` thêm hai điều kiện: số page khác 0 và page size đã biết ([`wal.c` dòng 1019-1030](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1019-L1030)).

Checksum đọc dữ liệu thành các word 32 bit $x_0, x_1, \ldots$ và giữ hai tổng $s_1, s_2$ ([`wal.c` dòng 856-912](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L856-L912)). Với từng cặp word, theo thứ tự $i = 0, 2, 4, \ldots$:

$$s_1 \leftarrow (s_1 + x_i + s_2) \bmod 2^{32}, \qquad s_2 \leftarrow (s_2 + x_{i+1} + s_1) \bmod 2^{32}$$

Ba quy tắc nối các lần tính thành một chuỗi:

- **Header.** Checksum header tính trên byte 0-23, bắt đầu từ $s_1 = s_2 = 0$ ([`wal.c` dòng 4098](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4098)).
- **Frame.** Checksum frame tính trên 8 byte đầu của frame header, tức số page và commit size, rồi tới 4096 byte page. Hai salt không nằm trong phép tính, chúng được so riêng. Frame 1 bắt đầu từ checksum header, frame $k$ bắt đầu từ checksum của frame $k - 1$ ([`wal.c` dòng 977-989](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L977-L989)).
- **Thứ tự byte.** Word được đọc little-endian khi magic là `0x377f0682`, big-endian khi magic là `0x377f0683`. Giá trị checksum luôn lưu big-endian ([`wal.c` dòng 70-75](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L70-L75)).

Chương trình dưới đây tạo lại đúng bốn transaction trên, nên ra cùng byte (cùng SHA-256 của `-wal`). Một bộ decode viết bằng Python tự tính mọi checksum từ byte của `-wal`, không dùng code SQLite. Rồi nó tính lại với một đầu vào bị đổi: thứ tự byte, giá trị khởi đầu, hay số byte của frame header được tính.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Recomputes every WAL checksum from the -wal bytes alone, without SQLite code:
# the same four transactions as walfmt-layout.sh (same PRNG seed, so the same
# bytes), then a Python decoder checks the header checksum, the chained frame
# checksums and the frame salts, and repeats the computation with one input
# changed (byte order, seed, bytes covered) to show each mismatch.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash walfmt-cksum.sh
set -e

sqlite3 t.db <<'EOF'
.testctrl prng_seed 7
PRAGMA page_size=4096;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
BEGIN;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('%0500d', i) FROM s;
COMMIT;
UPDATE t SET v = printf('%0500d', 1001) WHERE id = 1;
UPDATE t SET v = printf('%0500d', 1020) WHERE id = 20;
UPDATE t SET v = printf('%0500d', 2001) WHERE id = 1;
.shell cp t.db-wal T4.wal
EOF

python3 -I - <<'PY'
import hashlib, struct

HDR, FHDR, PAGE = 32, 24, 4096
M = 0xffffffff
data = open("T4.wal", "rb").read()
print("sha256(-wal after T4) =", hashlib.sha256(data).hexdigest()[:16])

def cksum(buf, seed, order):
    # order "<": little-endian 32-bit words, ">": big-endian words
    s0, s1 = seed
    x = struct.unpack(order + "%dI" % (len(buf) // 4), buf)
    for i in range(0, len(x), 2):
        s0 = (s0 + x[i] + s1) & M
        s1 = (s1 + x[i + 1] + s0) & M
    return s0, s1

magic = struct.unpack(">I", data[0:4])[0]
if magic & 1:
    order = ">"
else:
    order = "<"
print("magic 0x%08x -> checksum words %s" % (
    magic, "big-endian" if order == ">" else "little-endian"))
salts = data[16:24]
nframes = (len(data) - HDR) // (FHDR + PAGE)

def verify(order, seed0, nhdr, show):
    stored = struct.unpack(">2I", data[24:32])
    calc = cksum(data[0:24], seed0, order)
    if show:
        print("header   stored %08x %08x  computed %08x %08x  match %s"
              % (stored + calc + ("yes" if calc == stored else "no",)))
    hdr_ok = calc == stored
    run = calc
    ok = 0
    for f in range(1, nframes + 1):
        off = HDR + (f - 1) * (FHDR + PAGE)
        fh = data[off:off + FHDR]
        page = data[off + FHDR:off + FHDR + PAGE]
        run = cksum(fh[0:nhdr], run, order)
        run = cksum(page, run, order)
        st = struct.unpack(">2I", fh[16:24])
        pg = struct.unpack(">I", fh[0:4])[0]
        if run == st:
            ok += 1
        if show:
            print("frame %d  page %d  stored %08x %08x  computed %08x %08x"
                  "  match %s  salts == header %s"
                  % ((f, pg) + st + run
                     + ("yes" if run == st else "no",
                        "yes" if fh[8:16] == salts else "no")))
    return hdr_ok, ok

print("checksum input: header bytes 0-23 from seed 0,0; then per frame"
      " frame-header bytes 0-7 + 4096 page bytes, seeded by the previous result")
verify(order, (0, 0), 8, True)

other = ">" if order == "<" else "<"
h, ok = verify(other, (0, 0), 8, False)
print("other byte order (%s): header match %s, frames matching %d/%d"
      % ("big-endian" if other == ">" else "little-endian",
         "yes" if h else "no", ok, nframes))

# Frame 1 seeded with 0,0 instead of the header checksum (no chaining).
off = HDR
run = cksum(data[off:off + 8], (0, 0), order)
run = cksum(data[off + FHDR:off + FHDR + PAGE], run, order)
st = struct.unpack(">2I", data[off + 16:off + 24])
print("frame 1 seeded with 0,0 instead of the header checksum: match %s"
      % ("yes" if run == st else "no"))

h, ok = verify(order, (0, 0), 16, False)
print("frame-header bytes 0-15 (salts included) instead of 0-7:"
      " frames matching %d/%d" % (ok, nframes))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash walfmt-cksum.sh
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> sha256(-wal after T4) = 41e417c123d64383
# -> magic 0x377f0682 -> checksum words little-endian
# -> checksum input: header bytes 0-23 from seed 0,0; then per frame frame-header bytes 0-7 + 4096 page bytes, seeded by the previous result
# -> header   stored 2b3a4468 d48b1fb3  computed 2b3a4468 d48b1fb3  match yes
# -> frame 1  page 1  stored 1a1e1011 eca473ec  computed 1a1e1011 eca473ec  match yes  salts == header yes
# -> frame 2  page 2  stored f929815f 5ec00bec  computed f929815f 5ec00bec  match yes  salts == header yes
# -> frame 3  page 3  stored da9284f9 04700871  computed da9284f9 04700871  match yes  salts == header yes
# -> frame 4  page 4  stored 586eb493 92592ac8  computed 586eb493 92592ac8  match yes  salts == header yes
# -> frame 5  page 5  stored 09fa9210 58cdd6e3  computed 09fa9210 58cdd6e3  match yes  salts == header yes
# -> frame 6  page 3  stored cca92bee 845b772d  computed cca92bee 845b772d  match yes  salts == header yes
# -> frame 7  page 5  stored 7dcc1c17 50982d54  computed 7dcc1c17 50982d54  match yes  salts == header yes
# -> frame 8  page 3  stored dda03791 686b443b  computed dda03791 686b443b  match yes  salts == header yes
# -> other byte order (big-endian): header match no, frames matching 0/8
# -> frame 1 seeded with 0,0 instead of the header checksum: match no
# -> frame-header bytes 0-15 (salts included) instead of 0-7: frames matching 0/8
```

</details>

Header và cả 8 frame đều khớp, và cả 8 frame mang đúng salt của header. Ba dòng cuối cho thấy mỗi quy tắc đều cần:

- Đọc word big-endian thì không khớp gì cả.
- Frame 1 bắt đầu từ 0 thay vì từ checksum header thì sai. Chuỗi checksum vì vậy nối frame đầu với header.
- Tính 16 byte frame header, tức thêm hai salt, thì không frame nào khớp. Frame 1 là ca quyết định, vì các frame sau sai theo nó. Comment trong `walDecodeFrame()` ghi *"the first 16 bytes of this frame-header"* ([`wal.c` dòng 1033](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1033)), nhưng code chỉ tính 8 byte ([dòng 1038](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1038)), đúng như lab.

> Checksum nối tiếp làm một frame hỏng kéo theo mọi frame sau nó. Không có cách kiểm riêng frame 7 khi frame 6 sai: giá trị khởi đầu của frame 7 chính là checksum của frame 6. Mục 6 cho thấy hậu quả: một byte sai ở frame 2 làm mất mọi transaction sau đó.

### 2.3. Header của wal-index

File `-shm` chứa wal-index. Mọi connection tới cùng database map file này với `MAP_SHARED` và đọc ghi nó như bộ nhớ chung ([mmap.md mục 11.1](../../../../memory/mmap/mmap.md#111-journal-mode-của-hash-list)). Phần lớn file là bảng băm tra từ số page ra số frame. Mỗi vùng 32768 byte có chỗ cho 4096 số page và 8192 slot băm. Vùng đầu tiên nhường 136 byte cho header, nên chỉ chứa 4062 số page ([`wal.c` dòng 615-629](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L615-L629)). 136 byte đầu là header, gồm hai bản sao của `WalIndexHdr` rồi tới `WalCkptInfo`.

`-shm` không bao giờ là nguồn dữ liệu duy nhất. Connection mở đầu tiên luôn dựng lại nó từ `-wal` (mục 6), nên nội dung `-shm` do một máy ghi không bao giờ được máy khác đọc. Vì vậy wal-index dùng thứ tự byte của máy, không dùng big-endian như `-wal`. Comment ở [`wal.c` dòng 139-146](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L139-L146) nêu đúng lý do này: wal-index chỉ là dữ liệu tạm, được dựng lại sau crash, nên không cần định dạng chung cho mọi kiến trúc.

Chương trình dưới đây chạy ba commit ở WAL mode, chép `-shm` và `-wal` sau mỗi commit trong lúc connection còn mở, rồi decode 136 byte đầu của `-shm`. Nó tự tính lại checksum của header, và so các trường với `-wal`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the first 136 bytes of the -shm file (wal-index header) from real bytes:
# three WAL commits, a copy of -shm and -wal after each COMMIT while the
# connection is open, then Python decodes both WalIndexHdr copies and the
# WalCkptInfo, recomputes the header checksum aCksum independently and
# cross-checks mxFrame, nPage, aFrameCksum and aSalt against the -wal file.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash ckpt-shm.sh
set -e

sqlite3 t.db <<'EOF'
.testctrl prng_seed 7
PRAGMA page_size=4096;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
SELECT 'page_size = ' || page_size FROM pragma_page_size;
BEGIN;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('%0500d', i) FROM s;
COMMIT;
.shell cp t.db-shm C1.shm; cp t.db-wal C1.wal
UPDATE t SET v = printf('%0500d', 1001) WHERE id = 1;
.shell cp t.db-shm C2.shm; cp t.db-wal C2.wal
INSERT INTO t VALUES (21, printf('%0500d', 21));
.shell cp t.db-shm C3.shm; cp t.db-wal C3.wal
EOF

python3 -I - <<'PY'
import os, struct

HDR, FHDR, PAGE = 32, 24, 4096

def cksum(data, s1, s2, fmt):
    # walChecksumBytes(): pairs of 32-bit words, s1 += x[i] + s2; s2 += x[i+1] + s1
    x = struct.unpack(fmt % (len(data) // 4), data)
    for i in range(0, len(x), 2):
        s1 = (s1 + x[i] + s2) & 0xffffffff
        s2 = (s2 + x[i + 1] + s1) & 0xffffffff
    return s1, s2

def walindexhdr(b):
    # struct WalIndexHdr, native byte order (little-endian on x86-64)
    f = struct.unpack("<IIIBBHII2I", b[:32])
    return {"iVersion": f[0], "unused": f[1], "iChange": f[2], "isInit": f[3],
            "bigEndCksum": f[4], "szPage": f[5], "mxFrame": f[6],
            "nPage": f[7], "aFrameCksum": (f[8], f[9]),
            "aSalt_bytes": b[32:40],
            "aCksum": struct.unpack("<2I", b[40:48])}

def last_commit(wal):
    # Walk the -wal like walIndexRecover(): salts must match the header and
    # the chained checksum must match; remember the last valid commit frame.
    magic, ver, psz, seq, salt1, salt2, c1, c2 = struct.unpack(">8I", wal[:32])
    fmt = "<%dI" if (magic & 1) == 0 else ">%dI"
    s = cksum(wal[:24], 0, 0, fmt)
    assert s == (c1, c2)
    last = None
    n = (len(wal) - HDR) // (FHDR + PAGE)
    for f in range(1, n + 1):
        off = HDR + (f - 1) * (FHDR + PAGE)
        pg, commit, fs1, fs2, fc1, fc2 = struct.unpack(">6I", wal[off:off + FHDR])
        if (fs1, fs2) != (salt1, salt2):
            break
        s = cksum(wal[off:off + 8] + wal[off + FHDR:off + FHDR + PAGE], s[0], s[1], fmt)
        if s != (fc1, fc2):
            break
        if commit:
            last = (f, commit, fc1, fc2)
    return wal[16:24], n, last

print("after each commit (first WalIndexHdr copy):")
for k in (1, 2, 3):
    b = open("C%d.shm" % k, "rb").read(136)
    h = walindexhdr(b)
    nb, rm0, rm1 = struct.unpack("<3I", b[96:108])
    print("  commit %d: iChange %d mxFrame %d nPage %d nBackfill %d"
          " aReadMark[0] %d aReadMark[1] %d -wal size %d"
          % (k, h["iChange"], h["mxFrame"], h["nPage"], nb, rm0, rm1,
             os.path.getsize("C%d.wal" % k)))

shm = open("C3.shm", "rb").read(136)
print("-shm size %d bytes; first 136 bytes after commit 3:" % os.path.getsize("C3.shm"))
for off in range(0, 136, 16):
    print("  %3d: %s" % (off, " ".join("%02x" % c for c in shm[off:off + 16])))

h0, h1 = walindexhdr(shm[0:48]), walindexhdr(shm[48:96])
print("copy 0 (bytes 0-47) == copy 1 (bytes 48-95): %s"
      % ("yes" if shm[0:48] == shm[48:96] else "no"))
rows = [
    (0, 4, "iVersion", "%d" % h0["iVersion"]),
    (4, 4, "unused", "%d" % h0["unused"]),
    (8, 4, "iChange", "%d" % h0["iChange"]),
    (12, 1, "isInit", "%d" % h0["isInit"]),
    (13, 1, "bigEndCksum", "%d" % h0["bigEndCksum"]),
    (14, 2, "szPage", "%d" % h0["szPage"]),
    (16, 4, "mxFrame", "%d" % h0["mxFrame"]),
    (20, 4, "nPage", "%d" % h0["nPage"]),
    (24, 8, "aFrameCksum", "%08x %08x" % h0["aFrameCksum"]),
    (32, 8, "aSalt", "bytes " + h0["aSalt_bytes"].hex()),
    (40, 8, "aCksum", "%08x %08x" % h0["aCksum"]),
]
print("WalIndexHdr fields (offset, size, name, value):")
for off, size, name, val in rows:
    print("  %3d %d %-12s %s" % (off, size, name, val))

ck = struct.unpack("<I5I", shm[96:120])
print("WalCkptInfo fields:")
print("   96 4 nBackfill          %d" % ck[0])
for i in range(5):
    v = ck[1 + i]
    print("  %3d 4 aReadMark[%d]       %s" % (100 + 4 * i, i,
          "0xffffffff (READMARK_NOT_USED)" if v == 0xffffffff else "%d" % v))
print("  120 8 aLock              bytes " + shm[120:128].hex())
na, nu = struct.unpack("<2I", shm[128:136])
print("  128 4 nBackfillAttempted %d" % na)
print("  132 4 notUsed0           %d" % nu)

# aCksum = walChecksumBytes(1, hdr, offsetof(WalIndexHdr, aCksum) = 40, 0, ...)
for name, h, base in (("copy 0", h0, 0), ("copy 1", h1, 48)):
    c = cksum(shm[base:base + 40], 0, 0, "<%dI")
    print("%s aCksum stored %08x %08x computed over bytes %d-%d %08x %08x match %s"
          % (name, h["aCksum"][0], h["aCksum"][1], base, base + 39, c[0], c[1],
             "yes" if c == h["aCksum"] else "no"))
c = cksum(shm[0:40], 0, 0, ">%dI")
print("same 40 bytes read as big-endian words: %08x %08x match %s"
      % (c[0], c[1], "yes" if c == h0["aCksum"] else "no"))

wal = open("C3.wal", "rb").read()
salts, n, last = last_commit(wal)
f, commit, fc1, fc2 = last
print("-wal: %d frames, last valid commit frame %d, its commit size %d,"
      " its checksum %08x %08x" % (n, f, commit, fc1, fc2))
print("mxFrame %d == last commit frame %d: %s"
      % (h0["mxFrame"], f, "yes" if h0["mxFrame"] == f else "no"))
print("nPage %d == commit size of that frame %d: %s"
      % (h0["nPage"], commit, "yes" if h0["nPage"] == commit else "no"))
print("aFrameCksum == checksum in that frame header: %s"
      % ("yes" if h0["aFrameCksum"] == (fc1, fc2) else "no"))
print("aSalt bytes == -wal header bytes 16-23 (%s): %s"
      % (salts.hex(), "yes" if h0["aSalt_bytes"] == salts else "no"))
print("szPage %d == -wal header page size %d: %s"
      % (h0["szPage"], struct.unpack(">I", wal[8:12])[0],
         "yes" if h0["szPage"] == struct.unpack(">I", wal[8:12])[0] else "no"))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash ckpt-shm.sh
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> page_size = 4096
# -> after each commit (first WalIndexHdr copy):
# ->   commit 1: iChange 1 mxFrame 5 nPage 5 nBackfill 0 aReadMark[0] 0 aReadMark[1] 0 -wal size 20632
# ->   commit 2: iChange 2 mxFrame 6 nPage 5 nBackfill 0 aReadMark[0] 0 aReadMark[1] 5 -wal size 24752
# ->   commit 3: iChange 3 mxFrame 7 nPage 5 nBackfill 0 aReadMark[0] 0 aReadMark[1] 6 -wal size 28872
# -> -shm size 32768 bytes; first 136 bytes after commit 3:
# ->     0: 18 e2 2d 00 00 00 00 00 03 00 00 00 01 00 00 10
# ->    16: 07 00 00 00 05 00 00 00 6a 35 69 0d fe d0 04 48
# ->    32: 55 41 53 56 a6 03 69 f1 b8 84 42 3f fa 1a dd d9
# ->    48: 18 e2 2d 00 00 00 00 00 03 00 00 00 01 00 00 10
# ->    64: 07 00 00 00 05 00 00 00 6a 35 69 0d fe d0 04 48
# ->    80: 55 41 53 56 a6 03 69 f1 b8 84 42 3f fa 1a dd d9
# ->    96: 00 00 00 00 00 00 00 00 06 00 00 00 ff ff ff ff
# ->   112: ff ff ff ff ff ff ff ff 00 00 00 00 00 00 00 00
# ->   128: 00 00 00 00 00 00 00 00
# -> copy 0 (bytes 0-47) == copy 1 (bytes 48-95): yes
# -> WalIndexHdr fields (offset, size, name, value):
# ->     0 4 iVersion     3007000
# ->     4 4 unused       0
# ->     8 4 iChange      3
# ->    12 1 isInit       1
# ->    13 1 bigEndCksum  0
# ->    14 2 szPage       4096
# ->    16 4 mxFrame      7
# ->    20 4 nPage        5
# ->    24 8 aFrameCksum  0d69356a 4804d0fe
# ->    32 8 aSalt        bytes 55415356a60369f1
# ->    40 8 aCksum       3f4284b8 d9dd1afa
# -> WalCkptInfo fields:
# ->    96 4 nBackfill          0
# ->   100 4 aReadMark[0]       0
# ->   104 4 aReadMark[1]       6
# ->   108 4 aReadMark[2]       0xffffffff (READMARK_NOT_USED)
# ->   112 4 aReadMark[3]       0xffffffff (READMARK_NOT_USED)
# ->   116 4 aReadMark[4]       0xffffffff (READMARK_NOT_USED)
# ->   120 8 aLock              bytes 0000000000000000
# ->   128 4 nBackfillAttempted 0
# ->   132 4 notUsed0           0
# -> copy 0 aCksum stored 3f4284b8 d9dd1afa computed over bytes 0-39 3f4284b8 d9dd1afa match yes
# -> copy 1 aCksum stored 3f4284b8 d9dd1afa computed over bytes 48-87 3f4284b8 d9dd1afa match yes
# -> same 40 bytes read as big-endian words: d7862438 2d1cacce match no
# -> -wal: 7 frames, last valid commit frame 7, its commit size 5, its checksum 0d69356a 4804d0fe
# -> mxFrame 7 == last commit frame 7: yes
# -> nPage 5 == commit size of that frame 5: yes
# -> aFrameCksum == checksum in that frame header: yes
# -> aSalt bytes == -wal header bytes 16-23 (55415356a60369f1): yes
# -> szPage 4096 == -wal header page size 4096: yes
```

</details>

`WalIndexHdr` nằm ở offset 0 và lặp lại ở offset 48 ([`wal.c` dòng 321-333](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L321-L333)). Các trường của bản sao đầu, sau commit 3:

<div align="center">

| Offset | Độ dài | Trường | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|:---|
| 0 | 4 | `iVersion` | 3007000 | Phiên bản định dạng wal-index |
| 4 | 4 | | 0 | Không dùng |
| 8 | 4 | `iChange` | 3 | Tăng 1 mỗi commit |
| 12 | 1 | `isInit` | 1 | Header đã được dựng |
| 13 | 1 | `bigEndCksum` | 0 | Thứ tự word của checksum frame, lấy từ magic |
| 14 | 2 | `szPage` | 4096 | Page size |
| 16 | 4 | `mxFrame` | 7 | Số frame tính tới commit frame cuối |
| 20 | 4 | `nPage` | 5 | Số page của database sau commit cuối |
| 24 | 8 | `aFrameCksum` | `0d69356a 4804d0fe` | Checksum của frame `mxFrame`, giá trị khởi đầu cho frame kế tiếp |
| 32 | 8 | `aSalt` | `55415356 a60369f1` | Hai salt của header `-wal`, chép nguyên byte |
| 40 | 8 | `aCksum` | `3f4284b8 d9dd1afa` | Checksum của byte 0-39 |

</div>

Năm dòng cuối của Output kiểm chéo các trường với `-wal`. Bộ đọc `-wal` thấy 7 frame hợp lệ, commit frame cuối là frame 7 với commit size 5. `mxFrame`, `nPage`, `aFrameCksum`, `aSalt` và `szPage` khớp với frame đó và với header `-wal`. `aFrameCksum` là cùng hai số với checksum trong frame header, chỉ khác thứ tự byte trong file.

Hai bản sao chống đọc dở. Writer ghi bản sao thứ hai trước, rồi bản đầu, với một memory barrier ở giữa ([`wal.c` dòng 950-953](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L950-L953)). Reader đọc bản đầu rồi bản thứ hai. Hai bản khác nhau, hay `isInit` bằng 0, thì reader coi là đọc dở và thử lại ([`wal.c` dòng 2615-2624](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2615-L2624)). `aCksum` dùng cùng thuật toán với `-wal`, trên 40 byte đầu, với word theo thứ tự của máy ([`wal.c` dòng 944-949](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L944-L949)). Đọc cùng 40 byte đó theo big-endian thì không khớp, dòng `match no`.

`WalCkptInfo` bắt đầu ở offset 96 ([`wal.c` dòng 394-400](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L394-L400)):

<div align="center">

| Offset | Độ dài | Trường | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|:---|
| 96 | 4 | `nBackfill` | 0 | Số frame đầu log đã được checkpoint chép về file database |
| 100 | 20 | `aReadMark[0..4]` | 0, 6, unused, unused, unused | Năm read mark của reader (mục 3). `0xffffffff` là slot chưa dùng |
| 120 | 8 | `aLock` | toàn 0 | Vùng byte dành cho lock, không chứa dữ liệu |
| 128 | 4 | `nBackfillAttempted` | 0 | Số frame mà checkpoint gần nhất định chép |
| 132 | 4 | | 0 | Không dùng |

</div>

[Tài liệu walformat, mục 2.1](https://www.sqlite.org/walformat.html#the_wal_index_header) có bảng ghi `nBackfill` ở byte 96-99, khớp với lab. Câu đầu của mục 2.1.2 trong cùng tài liệu ghi offset 128, và câu đó sai.

Tám byte `aLock` không bao giờ được đọc hay ghi như dữ liệu. Unix VFS đặt POSIX lock lên các byte bắt đầu từ offset 120: `WRITE` ở 120, `CKPT` ở 121, `RECOVER` ở 122, `READ_LOCK(0)` tới `READ_LOCK(4)` ở 123 tới 127 ([`wal.c` dòng 294-299](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L294-L299), [`os_unix.c` dòng 4602-4603](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4602-L4603)). Byte 128 là DMS (dead man switch), nằm ngoài `aLock` và trùng byte đầu của `nBackfillAttempted` ([`os_unix.c` dòng 4602-4603](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4602-L4603)). Mỗi connection đang dùng `-shm` giữ một read lock trên byte này. Lock `fcntl` là advisory: nó không đổi byte nào của file, và chỉ có nghĩa với các lời gọi `fcntl` khác. Vì vậy lock trên byte 128 không đụng tới giá trị của `nBackfillAttempted`. Các lab sau in lock dưới dạng `READ byte 124 READ_LOCK(1)`: read lock trên byte 124, tức `READ_LOCK(1)`.

## 3. Reader và read mark

Reader ở WAL mode đọc một snapshot cố định: trạng thái database tại commit cuối cùng lúc nó bắt đầu transaction đọc. Snapshot đó là giá trị `mxFrame` mà reader chép từ wal-index header. Với mỗi page, reader lấy frame mới nhất của page đó trong khoảng frame của mình, không có thì đọc file database.

Read mark là cách reader báo cho checkpoint biết snapshot nào còn đang được đọc. Wal-index có năm slot read mark, `aReadMark[0]` tới `aReadMark[4]`, và reader giữ read lock trên slot của mình suốt transaction đọc.

`walTryBeginRead()` chọn snapshot theo năm bước ([`wal.c` dòng 3020-3271](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3020-L3271)):

1. Chép wal-index header. `mxFrame` của bản chép là snapshot ([dòng 3079-3083](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3079-L3083)).
2. Nếu `nBackfill` bằng `mxFrame`, mọi frame đã nằm trong file database. Reader lấy `READ_LOCK(0)` và chỉ đọc file database ([dòng 3134-3163](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3134-L3163)).
3. Nếu không, tìm slot $i$ từ 1 tới 4 có `aReadMark[i]` lớn nhất mà không vượt `mxFrame` ([dòng 3182-3189](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3182-L3189)).
4. Nếu mark đó nhỏ hơn `mxFrame`, hay không có slot nào, nâng slot đầu tiên lock được độc quyền lên `mxFrame` ([dòng 3190-3205](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3190-L3205)).
5. Lấy read lock trên slot đó, đặt `minFrame` bằng `nBackfill + 1`, rồi kiểm lại mark và header không đổi, đổi thì làm lại ([dòng 3212-3268](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3212-L3268)).

Khi đọc page $p$, `walFindFrame()` lấy frame lớn nhất của $p$ nằm trong khoảng từ `minFrame` tới `mxFrame` của reader ([`wal.c` dòng 3590-3596](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3590-L3596)). Không có frame nào thì pager đọc page từ file database.

Mark trong slot không lớn hơn `mxFrame` của reader. Nó nhỏ hơn khi bước 4 không nâng được slot nào và reader dùng slot tìm được ở bước 3. Bước 4 không nâng được khi mọi slot 1 tới 4 đều bị reader khác giữ, vì nâng cần lock độc quyền trên slot, hay khi connection chỉ được đọc `-shm` ([`wal.c` dòng 3190-3205](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3190-L3205)). Checkpoint không được chép frame nằm sau mark của một reader còn sống về file database (mục 4). Nếu chép, reader đó sẽ đọc từ file database một page mới hơn snapshot của nó.

Chương trình dưới đây chạy một writer W và hai reader R1, R2, mỗi bên một process. Mỗi reader mở một transaction đọc (`BEGIN` và một `SELECT`) rồi giữ nó trong lúc W commit. Sau mỗi bước, chương trình in `WalCkptInfo` từ `-shm` và POSIX lock của từng process trên `-shm`, đọc từ `/proc/locks`. Bên trong mỗi reader, nó in trạng thái của struct `Wal`: slot đang giữ, `mxFrame`, `minFrame`, frame mà mỗi page được đọc từ đó, và số row thấy được.

<details>
<summary>Code</summary>

```c
// Shows WAL readers, read marks and snapshots with one writer process (W)
// and two reader processes (R1, R2). Each reader holds a read transaction
// open (BEGIN + SELECT) while the writer commits. Printed per step: the
// -shm WalCkptInfo (nBackfill, aReadMark[]), the -shm fcntl locks per
// process (/proc/locks), and inside each reader the Wal state: readLock
// slot, mxFrame (snapshot), minFrame, the frame each page is read from
// (sqlite3WalFindFrame, 0 = database file) and the row counts it sees.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-readers.c -lm -o ckpt-readers && ./ckpt-readers
#include "sqlite3.c"
#include <sys/stat.h>
#include <sys/wait.h>

static sqlite3 *db;
static const char *role = "W";
static int cmd_fd[3], ack_fd[3];
static pid_t pids[3];
static const char *names[3] = {"W", "R1", "R2"};

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("%s: error in [%s]: %s\n", role, sql, err);
    exit(1);
  }
}

static int q1(const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) {
    printf("%s: prepare [%s]: %s\n", role, sql, sqlite3_errmsg(db));
    exit(1);
  }
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static Wal *wal(void) { return sqlite3BtreePager(db->aDb[0].pBt)->pWal; }

static void open_db(void) {
  if (sqlite3_open("t.db", &db) != SQLITE_OK) exit(1);
}

// Inside a read transaction: the reader's private Wal state.
static void reader_state(void) {
  Wal *w = wal();
  char src[2][24];
  for (int i = 0; i < 2; i++) {
    u32 f = 0;
    sqlite3WalFindFrame(w, (Pgno)(2 + i), &f);
    if (f) snprintf(src[i], sizeof src[i], "frame %u", f);
    else snprintf(src[i], sizeof src[i], "db file");
  }
  printf("  %s: readLock %d mxFrame %u minFrame %u | rows t %d u %d"
         " | page 2 from %s, page 3 from %s\n",
         role, w->readLock, w->hdr.mxFrame, w->minFrame,
         q1("SELECT count(*) FROM t"), q1("SELECT count(*) FROM u"),
         src[0], src[1]);
}

// Child loop: one command byte per step, one ack byte back.
static void child(int i) {
  char c;
  role = names[i];
  setvbuf(stdout, 0, _IONBF, 0);
  while (read(cmd_fd[i], &c, 1) == 1) {
    if (c == 'o') {
      open_db();
    } else if (c == 'b') {
      ex("BEGIN");
      q1("SELECT count(*) FROM t");
      printf("  %s: BEGIN; SELECT -> read transaction open\n", role);
      reader_state();
    } else if (c == 's') {
      reader_state();
    } else if (c == 'e') {
      ex("COMMIT");
      printf("  %s: COMMIT -> read transaction ended\n", role);
    } else if (c == 'q') {
      sqlite3_close(db);
      if (write(ack_fd[i], &c, 1) != 1) _exit(1);
      _exit(0);
    }
    if (write(ack_fd[i], &c, 1) != 1) _exit(1);
  }
  _exit(1);
}

static void tell(int i, char c) {
  if (write(cmd_fd[i], &c, 1) != 1 || read(ack_fd[i], &c, 1) != 1) exit(1);
}

static const char *lockname(long b) {
  static const char *n[] = {"WRITE", "CKPT", "RECOVER", "READ_LOCK(0)",
                            "READ_LOCK(1)", "READ_LOCK(2)", "READ_LOCK(3)",
                            "READ_LOCK(4)", "DMS"};
  return (b >= 120 && b <= 128) ? n[b - 120] : "?";
}

// fcntl locks on t.db-shm, from /proc/locks, with pids replaced by roles.
static void shm_locks(void) {
  struct stat sb;
  char line[256];
  FILE *f = fopen("/proc/locks", "r");
  stat("t.db-shm", &sb);
  printf("  -shm locks:");
  int any = 0;
  for (int r = 0; r < 3; r++) {
    rewind(f);
    while (fgets(line, sizeof line, f)) {
      char kind[16], rw[16], adv[16];
      int pid;
      unsigned maj, min;
      unsigned long ino;
      char s1[24], s2[24];
      if (strstr(line, "->")) continue;
      if (sscanf(line, "%*d: %15s %15s %15s %d %x:%x:%lu %23s %23s", kind, adv,
                 rw, &pid, &maj, &min, &ino, s1, s2) != 9) continue;
      if (ino != sb.st_ino || pid != pids[r]) continue;
      long a = atol(s1), b = atol(s2);
      if (a == b) printf(" %s %s %ld %s;", names[r], rw, a, lockname(a));
      else printf(" %s %s %ld-%ld;", names[r], rw, a, b);
      any = 1;
    }
  }
  fclose(f);
  printf("%s\n", any ? "" : " none");
}

// WalCkptInfo and header mxFrame, read from the -shm file itself. The fd
// stays open until the end: closing any fd of a file drops all POSIX locks
// this process holds on it, including the writer connection's -shm locks.
static int shm_fd = -1;
static void shm_info(const char *when) {
  unsigned char b[136];
  u32 v[6], mx, nb;
  if (shm_fd < 0) shm_fd = open("t.db-shm", O_RDONLY);
  if (pread(shm_fd, b, 136, 0) != 136) exit(1);
  memcpy(&mx, b + 16, 4);
  memcpy(&nb, b + 96, 4);
  memcpy(v, b + 100, 20);
  printf("[%s] -shm: mxFrame %u nBackfill %u aReadMark[0..4]", when, mx, nb);
  for (int i = 0; i < 5; i++) {
    if (v[i] == 0xffffffff) printf(" -");
    else printf(" %u", v[i]);
  }
  printf("\n");
  shm_locks();
}

static void ckpt(const char *mode) {
  char sql[64];
  sqlite3_stmt *st;
  snprintf(sql, sizeof sql, "PRAGMA wal_checkpoint(%s)", mode);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  sqlite3_step(st);
  printf("W: %s -> busy %d log %d checkpointed %d\n", sql,
         sqlite3_column_int(st, 0), sqlite3_column_int(st, 1),
         sqlite3_column_int(st, 2));
  sqlite3_finalize(st);
}

static int ncommit = 0;
static void commit(const char *sql) {
  ex(sql);
  ncommit++;
  printf("W: commit c%d: %s\n", ncommit, sql);
}

int main(void) {
  setvbuf(stdout, 0, _IONBF, 0);
  pids[0] = getpid();
  for (int i = 1; i < 3; i++) {
    int c[2], a[2];
    if (pipe(c) || pipe(a)) exit(1);
    pids[i] = fork();
    if (pids[i] == 0) {
      cmd_fd[i] = c[0];
      ack_fd[i] = a[1];
      child(i);
    }
    cmd_fd[i] = c[1];
    ack_fd[i] = a[0];
  }

  open_db();
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3 *)0);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL");
  printf("journal_mode = %s, synchronous = %d (2 = FULL), page_size = %d\n",
         q1("SELECT journal_mode = 'wal' FROM pragma_journal_mode") ? "wal" : "?",
         q1("PRAGMA synchronous"), q1("PRAGMA page_size"));
  ex("CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
     "CREATE TABLE u(id INTEGER PRIMARY KEY, v TEXT)");
  printf("W: created t (root page %d) and u (root page %d)\n",
         q1("SELECT rootpage FROM sqlite_schema WHERE name='t'"),
         q1("SELECT rootpage FROM sqlite_schema WHERE name='u'"));
  ckpt("TRUNCATE");
  for (int i = 1; i < 3; i++) tell(i, 'o');

  commit("INSERT INTO t VALUES (1, printf('%0100d', 1))");
  commit("INSERT INTO t VALUES (2, printf('%0100d', 2))");
  commit("INSERT INTO t VALUES (3, printf('%0100d', 3))");
  shm_info("after c3");
  tell(1, 'b');
  shm_info("R1 began");

  commit("INSERT INTO u VALUES (1, printf('%0100d', 1))");
  commit("INSERT INTO t VALUES (4, printf('%0100d', 4))");
  shm_info("after c5");
  tell(2, 'b');
  shm_info("R2 began");
  printf("both readers again, after c5 (same snapshots):\n");
  tell(1, 's');
  tell(2, 's');

  tell(1, 'e');
  ckpt("PASSIVE");
  shm_info("after checkpoint");
  commit("INSERT INTO t VALUES (5, printf('%0100d', 5))");
  shm_info("after c6");
  tell(1, 'b');
  shm_info("R1 began again");
  tell(2, 's');

  tell(1, 'e');
  tell(2, 'e');
  shm_info("both ended");
  for (int i = 1; i < 3; i++) {
    tell(i, 'q');
    waitpid(pids[i], 0, 0);
  }
  sqlite3_close(db);
  close(shm_fd);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-readers.c -lm -o ckpt-readers && ./ckpt-readers
# -> journal_mode = wal, synchronous = 2 (2 = FULL), page_size = 4096
# -> W: created t (root page 2) and u (root page 3)
# -> W: PRAGMA wal_checkpoint(TRUNCATE) -> busy 0 log 0 checkpointed 0
# -> W: commit c1: INSERT INTO t VALUES (1, printf('%0100d', 1))
# -> W: commit c2: INSERT INTO t VALUES (2, printf('%0100d', 2))
# -> W: commit c3: INSERT INTO t VALUES (3, printf('%0100d', 3))
# -> [after c3] -shm: mxFrame 3 nBackfill 0 aReadMark[0..4] 0 2 - - -
# ->   -shm locks: W READ 128 DMS;
# ->   R1: BEGIN; SELECT -> read transaction open
# ->   R1: readLock 1 mxFrame 3 minFrame 1 | rows t 3 u 0 | page 2 from frame 3, page 3 from db file
# -> [R1 began] -shm: mxFrame 3 nBackfill 0 aReadMark[0..4] 0 3 - - -
# ->   -shm locks: W READ 128 DMS; R1 READ 124 READ_LOCK(1); R1 READ 128 DMS;
# -> W: commit c4: INSERT INTO u VALUES (1, printf('%0100d', 1))
# -> W: commit c5: INSERT INTO t VALUES (4, printf('%0100d', 4))
# -> [after c5] -shm: mxFrame 5 nBackfill 0 aReadMark[0..4] 0 3 4 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 124 READ_LOCK(1); R1 READ 128 DMS;
# ->   R2: BEGIN; SELECT -> read transaction open
# ->   R2: readLock 2 mxFrame 5 minFrame 1 | rows t 4 u 1 | page 2 from frame 5, page 3 from frame 4
# -> [R2 began] -shm: mxFrame 5 nBackfill 0 aReadMark[0..4] 0 3 5 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 124 READ_LOCK(1); R1 READ 128 DMS; R2 READ 125 READ_LOCK(2); R2 READ 128 DMS;
# -> both readers again, after c5 (same snapshots):
# ->   R1: readLock 1 mxFrame 3 minFrame 1 | rows t 3 u 0 | page 2 from frame 3, page 3 from db file
# ->   R2: readLock 2 mxFrame 5 minFrame 1 | rows t 4 u 1 | page 2 from frame 5, page 3 from frame 4
# ->   R1: COMMIT -> read transaction ended
# -> W: PRAGMA wal_checkpoint(PASSIVE) -> busy 0 log 5 checkpointed 5
# -> [after checkpoint] -shm: mxFrame 5 nBackfill 5 aReadMark[0..4] 0 5 5 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 128 DMS; R2 READ 125 READ_LOCK(2); R2 READ 128 DMS;
# -> W: commit c6: INSERT INTO t VALUES (5, printf('%0100d', 5))
# -> [after c6] -shm: mxFrame 6 nBackfill 5 aReadMark[0..4] 0 5 5 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 128 DMS; R2 READ 125 READ_LOCK(2); R2 READ 128 DMS;
# ->   R1: BEGIN; SELECT -> read transaction open
# ->   R1: readLock 1 mxFrame 6 minFrame 6 | rows t 5 u 1 | page 2 from frame 6, page 3 from db file
# -> [R1 began again] -shm: mxFrame 6 nBackfill 5 aReadMark[0..4] 0 6 5 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 124 READ_LOCK(1); R1 READ 128 DMS; R2 READ 125 READ_LOCK(2); R2 READ 128 DMS;
# ->   R2: readLock 2 mxFrame 5 minFrame 1 | rows t 4 u 1 | page 2 from frame 5, page 3 from frame 4
# ->   R1: COMMIT -> read transaction ended
# ->   R2: COMMIT -> read transaction ended
# -> [both ended] -shm: mxFrame 6 nBackfill 5 aReadMark[0..4] 0 6 5 - -
# ->   -shm locks: W READ 128 DMS; R1 READ 128 DMS; R2 READ 128 DMS;
```

</details>

Mỗi commit ghi một frame: c1-c3, c5, c6 vào page 2 (bảng `t`), c4 vào page 3 (bảng `u`). Các dòng Output đi theo năm bước trên:

- **R1 bắt đầu sau c3.** Slot 1 đang là 2, nhỏ hơn `mxFrame` 3, nên R1 nâng slot 1 lên 3 và giữ `READ_LOCK(1)` (byte 124). `minFrame` bằng `nBackfill` 0 cộng 1. R1 đọc page 2 từ frame 3 và page 3 từ file database, vì page 3 chưa có frame nào.
- **c4 dùng chung slot 1.** Transaction ghi cũng bắt đầu bằng một transaction đọc. Lúc c4 bắt đầu, `mxFrame` là 3, bằng mark của slot 1, nên không cần nâng slot nào.
- **c5 nâng slot 2.** c5 bắt đầu ở `mxFrame` 4. Slot 1 nhỏ hơn 4 nhưng R1 đang giữ nó, nên slot 2 được nâng lên 4. Đó là vì sao slot 2 là 4 ở dòng `[after c5]`.
- **R2 bắt đầu sau c5** và nâng slot 2 lên 5. R1 vẫn thấy 3 row trong `t`, R2 thấy 4 row trong `t` và 1 row trong `u`. Hỏi lại sau c5, cả hai giữ nguyên snapshot.
- **Checkpoint sau khi R1 xong** chép cả 5 frame (`checkpointed 5`). Mark 5 của R2 không nhỏ hơn `mxFrame`, nên không chặn gì. Slot 1 không còn ai giữ, nên checkpoint đặt nó lại bằng 5.
- **c6 ghi nối thành frame 6.** R2 còn giữ slot 2, nên log không được ghi lại từ đầu (mục 5).
- **R1 bắt đầu lại sau c6.** `minFrame` của nó là `nBackfill` 5 cộng 1, bằng 6. Frame 4 của page 3 nằm dưới `minFrame`, nên R1 đọc page 3 từ file database, nơi checkpoint đã chép bản đó về. R2 bắt đầu trước checkpoint, `minFrame` của nó vẫn là 1, và nó vẫn đọc page 3 từ frame 4.

> Read mark ghi lúc reader bắt đầu, không phải cuối log hiện tại. Một reader giữ transaction đọc lâu giữ mark của nó lâu, và checkpoint không chép được gì sau mark đó. Đó là lý do một transaction đọc bị bỏ quên làm file `-wal` lớn mãi (mục 4).

## 4. Checkpoint

Checkpoint chép bản mới nhất của mỗi page từ `-wal` về file database, nhưng chỉ tới frame an toàn lớn nhất, `mxSafeFrame`. Thuật toán nằm trong `walCheckpoint()` ([`wal.c` dòng 2199-2395](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2199-L2395)):

1. **Tính `mxSafeFrame`.** Bắt đầu bằng `mxFrame`. Với mỗi slot 1 tới 4 có mark nhỏ hơn `mxSafeFrame`, thử lock độc quyền slot đó. Lock được thì không ai dùng mark đó, và checkpoint đặt lại slot: slot 1 bằng `mxSafeFrame`, các slot khác về unused. Không lock được thì có reader đang đọc snapshot đó, và `mxSafeFrame` hạ xuống bằng mark ([dòng 2233-2246](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2233-L2246)).
2. **Sync `-wal`** trước khi ghi file database ([dòng 2277](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2277)).
3. **Chép page.** Mỗi page được lấy một lần, từ frame mới nhất của nó ([dòng 576-581](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L576-L581)). Frame không lớn hơn `nBackfill` thì đã được chép, frame lớn hơn `mxSafeFrame` thì chưa được phép chép. Cả hai đều bị bỏ qua ([dòng 2312-2314](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2312-L2314)).
4. **Cắt và sync file database**, chỉ khi đã chép tới `mxFrame` ([dòng 2328-2333](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2328-L2333)).
5. **Ghi `nBackfill` bằng `mxSafeFrame`** ([dòng 2337](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2337)).

Thứ tự sync có lý do. Comment ở [`wal.c` dòng 89-93](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L89-L93) gọi hai lần sync là write barrier, và [dòng 2181-2188](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2181-L2188) nói mỗi lần sync bảo vệ điều gì. Sync `-wal` trước bảo đảm mọi frame sắp được chép đã bền trên đĩa trước khi file database bị ghi đè. Không có lần sync này, ở `synchronous=NORMAL`, mất điện có thể để lại file database chứa page của một commit mà `-wal` đã mất. `nBackfill` chỉ tăng sau lần sync file database, và log chỉ được ghi lại từ đầu khi `nBackfill` bằng `mxFrame` (mục 5). Vì vậy frame không bị ghi đè trước khi bản chép của nó trên file database đã bền.

`PRAGMA wal_checkpoint(MODE)` có bốn mode. Chúng khác nhau ở việc chờ ai và đòi điều kiện gì mới báo thành công ([`sqlite.h.in` dòng 10074-10104](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L10074-L10104)):

<div align="center">

| Mode | Lấy lock `WRITE` | Chờ reader | Thành công khi | Thêm |
|:---|:---:|:---:|:---|:---|
| `PASSIVE` | Không | Không | Luôn thành công, chép được tới đâu hay tới đó | Mode mặc định |
| `FULL` | Có | Có, qua busy handler ([locking.md mục 6](../../concurrency/locking/locking.md#6-sqlite_busy-và-busy-handler)) | `nBackfill` bằng `mxFrame` | |
| `RESTART` | Có | Có | Như `FULL`, và không reader nào giữ slot 1-4 | Writer kế tiếp ghi lại log từ đầu |
| `TRUNCATE` | Có | Có | Như `RESTART` | Cắt `-wal` về 0 byte |

</div>

Điều kiện thành công nằm ở [`wal.c` dòng 2357-2387](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2357-L2387). Kết quả của pragma là ba số: `busy` bằng 1 khi mode không đạt điều kiện, `log` là `mxFrame`, `checkpointed` là `nBackfill` ([`wal.c` dòng 4400-4402](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4400-L4402)).

Chương trình dưới đây chạy bốn mode với `busy_timeout=0`, tức không chờ. Bảng `t` nằm ở page 2, bảng `u` ở page 3. W chạy U1 sửa `t` (frame 1), U2 sửa `u` (frame 2), rồi R1 bắt đầu đọc với mark 2. W chạy U3 sửa `t` lần nữa (frame 3), rồi R2 bắt đầu đọc với mark 3. Mỗi bản của page mang một chuỗi riêng như `t-v1`, và chương trình nhận ra bản nào đang nằm trong file database bằng chuỗi đó cùng một hash FNV-1a 32 bit của page. Bốn mode chạy khi cả hai reader còn đọc, rồi chạy lại sau khi R1 kết thúc. Tiếp theo U4 sửa `t` khi R2 còn đọc. Sau khi R2 kết thúc, `RESTART` chạy, U5 sửa `t`, `TRUNCATE` chạy, và U6 sửa `u`.

<details>
<summary>Code</summary>

```c
// Shows the four checkpoint modes (PRAGMA wal_checkpoint PASSIVE, FULL,
// RESTART, TRUNCATE, busy_timeout 0) with one writer process (W) and two
// reader processes: R1 holds an old snapshot (read mark 2), R2 a newer one
// (read mark 3). Page 2 (table t) is changed in frame 1, before R1's mark,
// and again in frame 3, after it. Printed per step: the result row, the
// -shm WalCkptInfo, the -wal header and size, which version of each page
// the database file holds, and what R1 sees. Then R1 ends, then R2 ends,
// and the modes run again; each later write shows whether the log restarts.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-modes.c -lm -o ckpt-modes && ./ckpt-modes
#include "sqlite3.c"
#include <sys/stat.h>
#include <sys/wait.h>

static sqlite3 *db;
static const char *role = "W";
static int cmd_fd[3], ack_fd[3];
static pid_t pids[3];
static const char *names[3] = {"W", "R1", "R2"};
// Files are opened once and closed at the end: closing any fd of a file
// drops every POSIX lock this process holds on it (the connection's locks).
static int db_fd = -1, wal_fd = -1, shm_fd = -1;

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("%s: error in [%s]: %s\n", role, sql, err);
    exit(1);
  }
}

static int q1(const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) exit(1);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static void qs(const char *sql, char *out, int n) {
  sqlite3_stmt *st;
  out[0] = 0;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) exit(1);
  if (sqlite3_step(st) == SQLITE_ROW)
    snprintf(out, n, "%s", (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
}

static Wal *wal(void) { return sqlite3BtreePager(db->aDb[0].pBt)->pWal; }

static void reader_state(void) {
  Wal *w = wal();
  char t[16], u[16], src[2][24];
  for (int i = 0; i < 2; i++) {
    u32 f = 0;
    sqlite3WalFindFrame(w, (Pgno)(2 + i), &f);
    if (f) snprintf(src[i], sizeof src[i], "frame %u", f);
    else snprintf(src[i], sizeof src[i], "db file");
  }
  qs("SELECT v FROM t", t, sizeof t);
  qs("SELECT v FROM u", u, sizeof u);
  printf("  %s sees t=%s u=%s (readLock %d mxFrame %u minFrame %u;"
         " page 2 from %s, page 3 from %s)\n",
         role, t, u, w->readLock, w->hdr.mxFrame, w->minFrame, src[0], src[1]);
}

static void child(int i) {
  char c;
  role = names[i];
  setvbuf(stdout, 0, _IONBF, 0);
  while (read(cmd_fd[i], &c, 1) == 1) {
    if (c == 'o') {
      if (sqlite3_open("t.db", &db) != SQLITE_OK) _exit(1);
    } else if (c == 'b') {
      ex("BEGIN");
      q1("SELECT count(*) FROM t");
      printf("%s: BEGIN; SELECT (read transaction stays open)\n", role);
      reader_state();
    } else if (c == 's') {
      reader_state();
    } else if (c == 'e') {
      ex("COMMIT");
      printf("%s: COMMIT (read transaction ended)\n", role);
    } else if (c == 'q') {
      sqlite3_close(db);
      if (write(ack_fd[i], &c, 1) != 1) _exit(1);
      _exit(0);
    }
    if (write(ack_fd[i], &c, 1) != 1) _exit(1);
  }
  _exit(1);
}

static void tell(int i, char c) {
  if (write(cmd_fd[i], &c, 1) != 1 || read(ack_fd[i], &c, 1) != 1) exit(1);
}

static long fsize(const char *name) {
  struct stat sb;
  if (stat(name, &sb) != 0) return -1;
  return (long)sb.st_size;
}

// 32-bit FNV-1a of a page, to compare page bytes before and after.
static u32 fnv(const unsigned char *p, int n) {
  u32 h = 2166136261u;
  for (int i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

static u32 page_hash[4];
static void db_pages(void) {
  unsigned char b[4096];
  printf("  t.db:");
  for (int pg = 2; pg <= 3; pg++) {
    const char *ver = "?";
    static const char *vs[] = {"t-v0", "t-v1", "t-v2", "t-v3", "t-v4",
                               "u-v0", "u-v1", "u-v2"};
    if (pread(db_fd, b, 4096, (off_t)(pg - 1) * 4096) != 4096) exit(1);
    for (int k = 0; k < 8; k++)
      if (memmem(b, 4096, vs[k], 4)) ver = vs[k];
    u32 h = fnv(b, 4096);
    printf(" page %d holds %s (fnv %08x%s)%s", pg, ver, h,
           page_hash[pg] == 0 ? "" : (page_hash[pg] == h ? ", unchanged" : ", changed"),
           pg == 2 ? ";" : "\n");
    page_hash[pg] = h;
  }
}

static void wal_hdr(void) {
  unsigned char b[32];
  long n = fsize("t.db-wal");
  if (n < 32) {
    printf("  -wal size %ld (no header)\n", n);
    return;
  }
  if (pread(wal_fd, b, 32, 0) != 32) exit(1);
  printf("  -wal size %ld = 32 + %ld * 4120; header ckpt seq %u salt-1 %02x%02x%02x%02x"
         " salt-2 %02x%02x%02x%02x\n", n, (n - 32) / 4120,
         (b[12] << 24) | (b[13] << 16) | (b[14] << 8) | b[15],
         b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23]);
}

static void shm_info(void) {
  unsigned char b[136];
  u32 v[5], mx, nb, na;
  if (pread(shm_fd, b, 136, 0) != 136) exit(1);
  memcpy(&mx, b + 16, 4);
  memcpy(&nb, b + 96, 4);
  memcpy(v, b + 100, 20);
  memcpy(&na, b + 128, 4);
  printf("  -shm: mxFrame %u nBackfill %u nBackfillAttempted %u aReadMark[0..4]",
         mx, nb, na);
  for (int i = 0; i < 5; i++) {
    if (v[i] == 0xffffffff) printf(" -");
    else printf(" %u", v[i]);
  }
  printf("\n");
}

static void ckpt(const char *mode) {
  char sql[64];
  sqlite3_stmt *st;
  snprintf(sql, sizeof sql, "PRAGMA wal_checkpoint(%s)", mode);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  sqlite3_step(st);
  printf("W: %-8s -> busy %d log %d checkpointed %d\n", mode,
         sqlite3_column_int(st, 0), sqlite3_column_int(st, 1),
         sqlite3_column_int(st, 2));
  sqlite3_finalize(st);
}

static int nw = 0;
static void write_txn(const char *sql) {
  ex(sql);
  nw++;
  printf("W: U%d %s (frame %u)\n", nw, sql, wal()->hdr.mxFrame);
}

int main(void) {
  setvbuf(stdout, 0, _IONBF, 0);
  pids[0] = getpid();
  for (int i = 1; i < 3; i++) {
    int c[2], a[2];
    if (pipe(c) || pipe(a)) exit(1);
    pids[i] = fork();
    if (pids[i] == 0) {
      cmd_fd[i] = c[0];
      ack_fd[i] = a[1];
      child(i);
    }
    cmd_fd[i] = c[1];
    ack_fd[i] = a[0];
  }

  if (sqlite3_open("t.db", &db) != SQLITE_OK) exit(1);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3 *)0);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
     "PRAGMA busy_timeout=0");
  printf("journal_mode = %s, synchronous = %d (2 = FULL), busy_timeout = %d\n",
         q1("SELECT journal_mode = 'wal' FROM pragma_journal_mode") ? "wal" : "?",
         q1("PRAGMA synchronous"), q1("PRAGMA busy_timeout"));
  ex("CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
     "CREATE TABLE u(id INTEGER PRIMARY KEY, v TEXT);"
     "INSERT INTO t VALUES (1, 't-v0'); INSERT INTO u VALUES (1, 'u-v0')");
  printf("W: t on page %d, u on page %d\n",
         q1("SELECT rootpage FROM sqlite_schema WHERE name='t'"),
         q1("SELECT rootpage FROM sqlite_schema WHERE name='u'"));
  ckpt("TRUNCATE");
  db_fd = open("t.db", O_RDONLY);
  wal_fd = open("t.db-wal", O_RDONLY);
  shm_fd = open("t.db-shm", O_RDONLY);
  db_pages();
  for (int i = 1; i < 3; i++) tell(i, 'o');

  write_txn("UPDATE t SET v = 't-v1'");
  write_txn("UPDATE u SET v = 'u-v1'");
  tell(1, 'b');
  write_txn("UPDATE t SET v = 't-v2'");
  tell(2, 'b');
  shm_info();
  wal_hdr();

  printf("--- R1 (mark 2) and R2 (mark 3) hold their snapshots\n");
  ckpt("PASSIVE");
  shm_info();
  db_pages();
  tell(1, 's');
  const char *modes[] = {"FULL", "RESTART", "TRUNCATE"};
  for (int i = 0; i < 3; i++) {
    ckpt(modes[i]);
    shm_info();
  }
  wal_hdr();
  db_pages();
  tell(1, 's');

  printf("--- R1 ends; R2 (mark 3) still holds its snapshot\n");
  tell(1, 'e');
  ckpt("PASSIVE");
  shm_info();
  db_pages();
  ckpt("FULL");
  ckpt("RESTART");
  ckpt("TRUNCATE");
  shm_info();
  wal_hdr();
  write_txn("UPDATE t SET v = 't-v3'");
  wal_hdr();

  printf("--- R2 ends; no reader\n");
  tell(2, 'e');
  ckpt("RESTART");
  shm_info();
  wal_hdr();
  write_txn("UPDATE t SET v = 't-v4'");
  wal_hdr();
  ckpt("TRUNCATE");
  shm_info();
  wal_hdr();
  db_pages();
  write_txn("UPDATE u SET v = 'u-v2'");
  wal_hdr();

  for (int i = 1; i < 3; i++) {
    tell(i, 'q');
    waitpid(pids[i], 0, 0);
  }
  sqlite3_close(db);
  close(db_fd);
  close(wal_fd);
  close(shm_fd);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-modes.c -lm -o ckpt-modes && ./ckpt-modes
# -> journal_mode = wal, synchronous = 2 (2 = FULL), busy_timeout = 0
# -> W: t on page 2, u on page 3
# -> W: TRUNCATE -> busy 0 log 0 checkpointed 0
# ->   t.db: page 2 holds t-v0 (fnv 93c3abf6); page 3 holds u-v0 (fnv 61e3edcb)
# -> W: U1 UPDATE t SET v = 't-v1' (frame 1)
# -> W: U2 UPDATE u SET v = 'u-v1' (frame 2)
# -> R1: BEGIN; SELECT (read transaction stays open)
# ->   R1 sees t=t-v1 u=u-v1 (readLock 1 mxFrame 2 minFrame 1; page 2 from frame 1, page 3 from frame 2)
# -> W: U3 UPDATE t SET v = 't-v2' (frame 3)
# -> R2: BEGIN; SELECT (read transaction stays open)
# ->   R2 sees t=t-v2 u=u-v1 (readLock 2 mxFrame 3 minFrame 1; page 2 from frame 3, page 3 from frame 2)
# ->   -shm: mxFrame 3 nBackfill 0 nBackfillAttempted 0 aReadMark[0..4] 0 2 3 - -
# ->   -wal size 12392 = 32 + 3 * 4120; header ckpt seq 1 salt-1 55415357 salt-2 840fb483
# -> --- R1 (mark 2) and R2 (mark 3) hold their snapshots
# -> W: PASSIVE  -> busy 0 log 3 checkpointed 2
# ->   -shm: mxFrame 3 nBackfill 2 nBackfillAttempted 2 aReadMark[0..4] 0 2 3 - -
# ->   t.db: page 2 holds t-v0 (fnv 93c3abf6, unchanged); page 3 holds u-v1 (fnv 60e3ec38, changed)
# ->   R1 sees t=t-v1 u=u-v1 (readLock 1 mxFrame 2 minFrame 1; page 2 from frame 1, page 3 from frame 2)
# -> W: FULL     -> busy 1 log 3 checkpointed 2
# ->   -shm: mxFrame 3 nBackfill 2 nBackfillAttempted 2 aReadMark[0..4] 0 2 3 - -
# -> W: RESTART  -> busy 1 log 3 checkpointed 2
# ->   -shm: mxFrame 3 nBackfill 2 nBackfillAttempted 2 aReadMark[0..4] 0 2 3 - -
# -> W: TRUNCATE -> busy 1 log 3 checkpointed 2
# ->   -shm: mxFrame 3 nBackfill 2 nBackfillAttempted 2 aReadMark[0..4] 0 2 3 - -
# ->   -wal size 12392 = 32 + 3 * 4120; header ckpt seq 1 salt-1 55415357 salt-2 840fb483
# ->   t.db: page 2 holds t-v0 (fnv 93c3abf6, unchanged); page 3 holds u-v1 (fnv 60e3ec38, unchanged)
# ->   R1 sees t=t-v1 u=u-v1 (readLock 1 mxFrame 2 minFrame 1; page 2 from frame 1, page 3 from frame 2)
# -> --- R1 ends; R2 (mark 3) still holds its snapshot
# -> R1: COMMIT (read transaction ended)
# -> W: PASSIVE  -> busy 0 log 3 checkpointed 3
# ->   -shm: mxFrame 3 nBackfill 3 nBackfillAttempted 3 aReadMark[0..4] 0 3 3 - -
# ->   t.db: page 2 holds t-v2 (fnv 91c3a8d0, changed); page 3 holds u-v1 (fnv 60e3ec38, unchanged)
# -> W: FULL     -> busy 0 log 3 checkpointed 3
# -> W: RESTART  -> busy 1 log 3 checkpointed 3
# -> W: TRUNCATE -> busy 1 log 3 checkpointed 3
# ->   -shm: mxFrame 3 nBackfill 3 nBackfillAttempted 3 aReadMark[0..4] 0 3 3 - -
# ->   -wal size 12392 = 32 + 3 * 4120; header ckpt seq 1 salt-1 55415357 salt-2 840fb483
# -> W: U4 UPDATE t SET v = 't-v3' (frame 4)
# ->   -wal size 16512 = 32 + 4 * 4120; header ckpt seq 1 salt-1 55415357 salt-2 840fb483
# -> --- R2 ends; no reader
# -> R2: COMMIT (read transaction ended)
# -> W: RESTART  -> busy 0 log 4 checkpointed 4
# ->   -shm: mxFrame 4 nBackfill 4 nBackfillAttempted 4 aReadMark[0..4] 0 4 - - -
# ->   -wal size 16512 = 32 + 4 * 4120; header ckpt seq 1 salt-1 55415357 salt-2 840fb483
# -> W: U5 UPDATE t SET v = 't-v4' (frame 1)
# ->   -wal size 16512 = 32 + 4 * 4120; header ckpt seq 2 salt-1 55415358 salt-2 b5911110
# -> W: TRUNCATE -> busy 0 log 0 checkpointed 0
# ->   -shm: mxFrame 0 nBackfill 0 nBackfillAttempted 0 aReadMark[0..4] 0 0 - - -
# ->   -wal size 0 (no header)
# ->   t.db: page 2 holds t-v4 (fnv 97c3b242, changed); page 3 holds u-v1 (fnv 60e3ec38, unchanged)
# -> W: U6 UPDATE u SET v = 'u-v2' (frame 1)
# ->   -wal size 4152 = 32 + 1 * 4120; header ckpt seq 3 salt-1 55415359 salt-2 f1fcb92a
```

</details>

Hình dưới là lần `PASSIVE` đầu tiên, khi cả hai reader còn giữ snapshot:

<p align="center">
  <img src="images/checkpoint.svg" alt="Checkpoint PASSIVE với hai reader: log có ba frame, frame 1 là page 2 bản t-v1, frame 2 là page 3 bản u-v1, frame 3 là page 2 bản t-v2. R1 giữ mark 2, R2 giữ mark 3. mxSafeFrame hạ xuống 2 vì R1. Page 3 được chép từ frame 2. Page 2 không được chép: bản mới nhất của nó ở frame 3, sau mxSafeFrame, và checkpoint không lùi về frame 1. Sau checkpoint nBackfill bằng 2">
</p>

Các dòng Output theo thứ tự:

- **`PASSIVE` khi R1 còn đọc: `0|3|2`.** Slot 1 có mark 2 nhỏ hơn 3, R1 giữ nó, nên `mxSafeFrame` bằng 2. Page 3 được chép từ frame 2 (`u-v1, changed`). Page 2 có bản mới nhất ở frame 3, sau `mxSafeFrame`, nên bị bỏ qua. Checkpoint không lùi về frame 1 để chép `t-v1`, nên page 2 giữ `t-v0`. Bỏ qua như vậy là an toàn: từ giờ mọi reader mới có `minFrame` bằng 3 và tìm page 2 ở frame 3, còn R1 vẫn đọc page 2 từ frame 1. `nBackfill` vẫn lên 2.
- **`FULL`, `RESTART`, `TRUNCATE` khi R1 còn đọc: `1|3|2`.** Ba mode này cần chép tới `mxFrame`. R1 chặn điều đó, và busy handler không chờ, nên chúng trả `busy` ngay mà không ghi gì. `TRUNCATE` không cắt `-wal`: kích thước vẫn 12392 byte.
- **Sau khi R1 xong, chỉ còn R2 với mark 3.** `PASSIVE` chép page 2 từ frame 3 (`t-v2`), nên `0|3|3`. `FULL` thành công vì không còn gì để chép. `RESTART` và `TRUNCATE` vẫn `busy`, vì R2 giữ slot 2. Khác biệt giữa `FULL` và `RESTART` chính là reader đang đứng ở cuối log.
- **U4 ghi nối thành frame 4.** R2 còn giữ slot 2, nên log không được ghi lại từ đầu: header giữ checkpoint sequence 1.
- **Sau khi R2 xong.** `RESTART` thành công nhưng không đổi file hay header. U5 kế tiếp ghi lại log từ đầu: frame 1, checkpoint sequence 2, salt-1 tăng 1. File vẫn 16512 byte, vì ghi lại từ đầu không cắt file.
- **`TRUNCATE` khi không còn reader: `0|0|0`.** Nó chép frame 1 (`t-v4`), đặt lại header như `RESTART`, rồi cắt `-wal` về 0 byte. Kết quả in `log 0` vì `mxFrame` được đọc sau khi đặt lại. U6 ghi header mới với checkpoint sequence 3.

Chương trình dưới đây in lời gọi hệ thống của writer cho một commit, một `PASSIVE` bị reader chặn một phần, một `PASSIVE` đủ, một `TRUNCATE`, và commit đầu tiên sau `TRUNCATE`. Workload giống lab trên tới U3, với một reader R giữ mark 2. Nó chạy ở `synchronous=FULL`, rồi ở `NORMAL`, và chỉ in phần khác nhau. Lock trên `-shm` được đổi từ offset sang tên lock như mục 2.3. `busy` là `fcntl()` trả `EAGAIN`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the system calls of checkpoints, at synchronous=FULL and NORMAL.
# A C program (writer W plus a forked reader process R) runs: a commit,
# a PASSIVE checkpoint stopped by R's read mark, a complete PASSIVE
# checkpoint after R ends, a TRUNCATE checkpoint, and the first commit
# after it. strace records the file syscalls; Python prints W's calls
# between markers, with file names, pages, frames and -shm lock bytes
# decoded. The NORMAL run is printed only where it differs from FULL.
# The C program is written and compiled by this script from the
# 3.53.4 amalgamation (sqlite3.c, sqlite3.h) in the current directory.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash ckpt-trace.sh
set -e

cat > ckpt-trace-prog.c <<'EOF'
#include "sqlite3.c"
#include <sys/wait.h>

static sqlite3 *db;
static int cmd[2], ack[2];

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error in [%s]: %s\n", sql, err);
    exit(1);
  }
}

static void mark(const char *s) { printf("MARK %s\n", s); }

static int q1(const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) exit(1);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static void ckpt(const char *mode) {
  char sql[64];
  sqlite3_stmt *st;
  snprintf(sql, sizeof sql, "PRAGMA wal_checkpoint(%s)", mode);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  sqlite3_step(st);
  printf("RESULT %s busy %d log %d checkpointed %d\n", mode,
         sqlite3_column_int(st, 0), sqlite3_column_int(st, 1),
         sqlite3_column_int(st, 2));
  sqlite3_finalize(st);
}

static void tell(char c) {
  if (write(cmd[1], &c, 1) != 1 || read(ack[0], &c, 1) != 1) exit(1);
}

int main(int argc, char **argv) {
  char sql[128], c;
  setvbuf(stdout, 0, _IONBF, 0);
  if (pipe(cmd) || pipe(ack)) exit(1);
  if (fork() == 0) {
    /* Reader R: 'b' opens a read transaction, 'e' ends it. */
    while (read(cmd[0], &c, 1) == 1) {
      if (c == 'o') sqlite3_open("t.db", &db);
      if (c == 'b') ex("BEGIN; SELECT count(*) FROM t");
      if (c == 'e') ex("COMMIT");
      if (c == 'q') sqlite3_close(db);
      if (write(ack[1], &c, 1) != 1 || c == 'q') _exit(0);
    }
    _exit(1);
  }
  sqlite3_open("t.db", &db);
  snprintf(sql, sizeof sql, "PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
           "PRAGMA synchronous=%s", argv[1]);
  ex(sql);
  printf("MODE journal_mode = %s, synchronous = %d (2 = FULL, 1 = NORMAL)\n",
         q1("SELECT journal_mode = 'wal' FROM pragma_journal_mode") ? "wal" : "?",
         q1("PRAGMA synchronous"));
  ex("CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
     "CREATE TABLE u(id INTEGER PRIMARY KEY, v TEXT);"
     "INSERT INTO t VALUES (1, 't-v0'); INSERT INTO u VALUES (1, 'u-v0')");
  ckpt("TRUNCATE");
  tell('o');
  ex("UPDATE t SET v = 't-v1'");
  ex("UPDATE u SET v = 'u-v1'");
  tell('b');
  mark("commit: UPDATE t (one frame)");
  ex("UPDATE t SET v = 't-v2'");
  mark("end");
  mark("PASSIVE checkpoint, reader R on read mark 2, mxFrame 3");
  ckpt("PASSIVE");
  mark("end");
  tell('e');
  mark("PASSIVE checkpoint, no reader");
  ckpt("PASSIVE");
  mark("end");
  ex("UPDATE t SET v = 't-v3'");
  mark("TRUNCATE checkpoint, no reader");
  ckpt("TRUNCATE");
  mark("end");
  mark("first commit after TRUNCATE");
  ex("UPDATE t SET v = 't-v4'");
  mark("end");
  tell('q');
  wait(0);
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-trace-prog.c -lm -o ckpt-trace-prog

for level in FULL NORMAL; do
  mkdir "$level"
  (cd "$level" && strace -f -y -s 100 -o trace.txt \
     -e trace=openat,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl,write \
     ../ckpt-trace-prog "$level" > prog.out)
done

python3 -I - <<'PY'
import difflib, re

LOCKS = {120: "WRITE", 121: "CKPT", 122: "RECOVER", 123: "READ_LOCK(0)",
         124: "READ_LOCK(1)", 125: "READ_LOCK(2)", 126: "READ_LOCK(3)",
         127: "READ_LOCK(4)", 128: "DMS"}

def base(path):
    return path.rsplit("/", 1)[-1]

def decode(call, args, ret):
    fd = re.match(r"\d+<([^>]*)>", args)
    name = base(fd.group(1)) if fd else "?"
    nums = [int(x) for x in re.findall(r", (\d+)", args)]
    if call in ("pread64", "pwrite64"):
        n, off = nums[-2], nums[-1]
        if name == "t.db":
            return "%s %s page %d" % (call, name, off // 4096 + 1)
        if name == "t.db-wal":
            if off == 0:
                return "%s %s header (%d bytes)" % (call, name, n)
            f, r = divmod(off - 32, 4120)
            part = "frame header" if r == 0 else "page data"
            return "%s %s frame %d %s (%d bytes)" % (call, name, f + 1, part, n)
        return "%s %s %d bytes at %d" % (call, name, n, off)
    if call == "fcntl":
        m = re.search(r"(F_SETLKW?|F_GETLK|F_OFD_\w+), \{l_type=(F_\w+), "
                      r"l_whence=SEEK_SET, l_start=(\d+), l_len=(\d+)", args)
        if not m:
            return None
        op, typ, start, ln = m.group(1), m.group(2), int(m.group(3)), int(m.group(4))
        what = {"F_RDLCK": "shared", "F_WRLCK": "exclusive", "F_UNLCK": "unlock"}[typ]
        if name == "t.db-shm":
            names = "+".join(LOCKS.get(b, str(b)) for b in range(start, start + ln))
            res = "ok" if ret.startswith("0") else "busy"
            return "fcntl %s %s %s %s" % (name, what, names, res)
        return "fcntl %s %s bytes %d+%d" % (name, what, start, ln)
    if call == "ftruncate":
        return "ftruncate %s to %d bytes" % (name, nums[-1])
    if call in ("fdatasync", "fsync"):
        return "%s %s" % (call, name)
    if call == "openat":
        return "openat %s" % base(re.search(r'"([^"]*)"', args).group(1))
    if call == "unlink":
        return "unlink %s" % base(re.search(r'"([^"]*)"', args).group(1))
    return None

def segments(level):
    lines = open(level + "/trace.txt").read().splitlines()
    wpid = None
    for l in lines:
        if "MARK " in l:
            wpid = l.split()[0]
            break
    segs, cur, title = [], None, None
    for l in lines:
        pid, rest = l.split(" ", 1)
        if pid != wpid:
            continue
        m = re.match(r"(\w+)\((.*)\)\s+= (.*)$", rest)
        if not m:
            continue
        call, args, ret = m.groups()
        if call == "write":
            mk = re.search(r'"MARK (.*)\\n"', args)
            if mk:
                if mk.group(1) == "end":
                    segs.append((title, cur))
                    cur = None
                else:
                    title, cur = mk.group(1), []
            continue
        if cur is not None:
            d = decode(call, args, ret)
            if d:
                cur.append(d)
    return segs

full, normal = segments("FULL"), segments("NORMAL")
for level in ("FULL", "NORMAL"):
    res = []
    for l in open(level + "/prog.out").read().splitlines():
        if l.startswith("MODE"):
            print("run %s: %s" % (level, l[5:]))
        if l.startswith("RESULT"):
            w = l.split()
            res.append("%s %s|%s|%s" % (w[1], w[3], w[5], w[7]))
    print("synchronous=%s results (busy|log|checkpointed): %s"
          % (level, ", ".join(res)))

def nsync(calls):
    return sum(c.startswith("fdatasync") for c in calls)

print("=== synchronous=FULL, writer's calls per step")
for title, calls in full:
    print("[%s]" % title)
    for c in calls:
        print("  " + c)
    print("  (%d fdatasync)" % nsync(calls))

print("=== synchronous=NORMAL, compared with FULL (- only in FULL, + only in NORMAL)")
for (title, cf), (_, cn) in zip(full, normal):
    if cf == cn:
        print("[%s] identical (%d fdatasync)" % (title, nsync(cn)))
    else:
        diff = [d for d in difflib.ndiff(cf, cn) if d[0] in "+-"]
        print("[%s] %s (%d fdatasync)" % (title, "; ".join(diff), nsync(cn)))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash ckpt-trace.sh
# -> run FULL: journal_mode = wal, synchronous = 2 (2 = FULL, 1 = NORMAL)
# -> synchronous=FULL results (busy|log|checkpointed): TRUNCATE 0|0|0, PASSIVE 0|3|2, PASSIVE 0|3|3, TRUNCATE 0|0|0
# -> run NORMAL: journal_mode = wal, synchronous = 1 (2 = FULL, 1 = NORMAL)
# -> synchronous=NORMAL results (busy|log|checkpointed): TRUNCATE 0|0|0, PASSIVE 0|3|2, PASSIVE 0|3|3, TRUNCATE 0|0|0
# -> === synchronous=FULL, writer's calls per step
# -> [commit: UPDATE t (one frame)]
# ->   fcntl t.db-shm shared READ_LOCK(1) ok
# ->   fcntl t.db-shm exclusive WRITE ok
# ->   pwrite64 t.db-wal frame 3 frame header (24 bytes)
# ->   pwrite64 t.db-wal frame 3 page data (4096 bytes)
# ->   fdatasync t.db-wal
# ->   fcntl t.db-shm unlock WRITE ok
# ->   fcntl t.db-shm unlock READ_LOCK(1) ok
# ->   (1 fdatasync)
# -> [PASSIVE checkpoint, reader R on read mark 2, mxFrame 3]
# ->   fcntl t.db-shm exclusive CKPT ok
# ->   fcntl t.db-shm exclusive READ_LOCK(1) busy
# ->   fcntl t.db-shm exclusive READ_LOCK(0) ok
# ->   fdatasync t.db-wal
# ->   pread64 t.db-wal frame 2 page data (4096 bytes)
# ->   pwrite64 t.db page 3
# ->   fcntl t.db-shm unlock READ_LOCK(0) ok
# ->   fcntl t.db-shm unlock CKPT ok
# ->   (1 fdatasync)
# -> [PASSIVE checkpoint, no reader]
# ->   fcntl t.db-shm exclusive CKPT ok
# ->   fcntl t.db-shm exclusive READ_LOCK(1) ok
# ->   fcntl t.db-shm unlock READ_LOCK(1) ok
# ->   fcntl t.db-shm exclusive READ_LOCK(0) ok
# ->   fdatasync t.db-wal
# ->   pread64 t.db-wal frame 3 page data (4096 bytes)
# ->   pwrite64 t.db page 2
# ->   ftruncate t.db to 12288 bytes
# ->   fdatasync t.db
# ->   fcntl t.db-shm unlock READ_LOCK(0) ok
# ->   fcntl t.db-shm unlock CKPT ok
# ->   (2 fdatasync)
# -> [TRUNCATE checkpoint, no reader]
# ->   fcntl t.db-shm exclusive CKPT ok
# ->   fcntl t.db-shm exclusive WRITE ok
# ->   fcntl t.db-shm exclusive READ_LOCK(1) ok
# ->   fcntl t.db-shm unlock READ_LOCK(1) ok
# ->   fcntl t.db-shm exclusive READ_LOCK(0) ok
# ->   fdatasync t.db-wal
# ->   pread64 t.db-wal frame 1 page data (4096 bytes)
# ->   pwrite64 t.db page 2
# ->   ftruncate t.db to 12288 bytes
# ->   fdatasync t.db
# ->   fcntl t.db-shm unlock READ_LOCK(0) ok
# ->   fcntl t.db-shm exclusive READ_LOCK(1)+READ_LOCK(2)+READ_LOCK(3)+READ_LOCK(4) ok
# ->   ftruncate t.db-wal to 0 bytes
# ->   fcntl t.db-shm unlock READ_LOCK(1)+READ_LOCK(2)+READ_LOCK(3)+READ_LOCK(4) ok
# ->   fcntl t.db-shm unlock WRITE ok
# ->   fcntl t.db-shm unlock CKPT ok
# ->   (2 fdatasync)
# -> [first commit after TRUNCATE]
# ->   fcntl t.db-shm shared READ_LOCK(0) ok
# ->   fcntl t.db-shm exclusive WRITE ok
# ->   fcntl t.db-shm unlock READ_LOCK(0) ok
# ->   fcntl t.db-shm shared READ_LOCK(1) ok
# ->   pwrite64 t.db-wal header (32 bytes)
# ->   fdatasync t.db-wal
# ->   pwrite64 t.db-wal frame 1 frame header (24 bytes)
# ->   pwrite64 t.db-wal frame 1 page data (4096 bytes)
# ->   fdatasync t.db-wal
# ->   fcntl t.db-shm unlock WRITE ok
# ->   fcntl t.db-shm unlock READ_LOCK(1) ok
# ->   (2 fdatasync)
# -> === synchronous=NORMAL, compared with FULL (- only in FULL, + only in NORMAL)
# -> [commit: UPDATE t (one frame)] - fdatasync t.db-wal (0 fdatasync)
# -> [PASSIVE checkpoint, reader R on read mark 2, mxFrame 3] identical (1 fdatasync)
# -> [PASSIVE checkpoint, no reader] identical (2 fdatasync)
# -> [TRUNCATE checkpoint, no reader] identical (2 fdatasync)
# -> [first commit after TRUNCATE] - fdatasync t.db-wal (1 fdatasync)
```

</details>

Bốn điều đọc được từ trace:

- **Commit ở WAL mode.** Writer lấy read lock trên slot của snapshot, lấy `WRITE` độc quyền, ghi frame header 24 byte rồi page 4096 byte bằng hai `pwrite64()`, sync `-wal`, rồi bỏ lock. File database không bị đụng tới. Lock `WRITE` là lý do chỉ một writer chạy tại một thời điểm.
- **Checkpoint bị chặn một phần không sync file database.** `READ_LOCK(1)` trả `busy`, nên `mxSafeFrame` bằng 2. Checkpoint sync `-wal`, chép page 3 từ frame 2, rồi dừng: không cắt, không sync file database, vì chưa chép tới `mxFrame`. Checkpoint chép tới `mxFrame` thì có thêm `ftruncate` về `nPage` page và sync file database. 12288 byte là 3 page, bằng kích thước hiện có, nên lệnh cắt không đổi gì.
- **`TRUNCATE` lấy độc quyền `READ_LOCK(1)` tới `READ_LOCK(4)` trong một lời gọi**, rồi cắt `-wal` về 0 byte. Commit đầu tiên sau đó ghi header 32 byte và sync nó, rồi mới ghi frame.
- **`NORMAL` chỉ bỏ sync lúc commit.** Ba checkpoint giống hệt ở hai mức. Commit đầu sau `TRUNCATE` vẫn sync header ở `NORMAL`, vì header dùng cờ sync của checkpoint ([recovery.md mục 3.1](../recovery.md#31-điểm-sync-theo-mức-synchronous)).

Ở chế độ mặc định, SQLite tự checkpoint khi log đạt 1000 frame. Giá trị mặc định của `wal_autocheckpoint` là 1000 ([`sqliteLimit.h` dòng 168-170](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteLimit.h#L168-L170)). Sau mỗi commit, `sqlite3WalDefaultHook()` nhận `mxFrame` của commit đó và chạy một checkpoint `PASSIVE` khi giá trị này từ 1000 trở lên ([`main.c` dòng 2484-2496](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L2484-L2496)). Checkpoint chạy ngay trong lời gọi `sqlite3_step()` của commit đó.

Chương trình dưới đây chạy 1001 commit, mỗi commit sửa cùng một row nên ghi một frame của page 2. Sau mỗi commit nó đọc `mxFrame` và `nBackfill` từ `-shm`, hash file database, và đếm byte process đã ghi qua trường `wchar` của `/proc/self/io`. Rồi một process thứ hai O mở database, W đóng trước, O đóng sau cùng.

<details>
<summary>Code</summary>

```c
// Shows the automatic checkpoint and the checkpoint at close. The writer W
// commits one-page transactions (one WAL frame each) with the default
// wal_autocheckpoint; after every commit it reads mxFrame and nBackfill
// from the -shm file and hashes the database file, and prints the commits
// around the first change of the database file. Bytes written per commit
// come from wchar in /proc/self/io (bytes passed to write/pwrite calls).
// Then a second process O opens the database: W closes (the -wal stays),
// then O closes as the last connection (checkpoint, -wal and -shm deleted).
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-auto.c -lm -o ckpt-auto && ./ckpt-auto
#include "sqlite3.c"
#include <sys/stat.h>
#include <sys/wait.h>

static sqlite3 *db;
static int cmd[2], ack[2];
// Opened once, closed at the end: closing any fd of a file drops every
// POSIX lock this process holds on it (the connection's locks).
static int db_fd = -1, wal_fd = -1, shm_fd = -1;

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error in [%s]: %s\n", sql, err);
    exit(1);
  }
}

static int q1(const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) exit(1);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static long fsize(const char *name) {
  struct stat sb;
  if (stat(name, &sb) != 0) return -1;
  return (long)sb.st_size;
}

static void shm(u32 *mx, u32 *nb) {
  unsigned char b[100];
  if (pread(shm_fd, b, 100, 0) != 100) exit(1);
  memcpy(mx, b + 16, 4);
  memcpy(nb, b + 96, 4);
}

// 32-bit FNV-1a of the whole database file.
static u32 db_hash(void) {
  unsigned char b[4096];
  u32 h = 2166136261u;
  ssize_t n;
  off_t off = 0;
  while ((n = pread(db_fd, b, sizeof b, off)) > 0) {
    for (ssize_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    off += n;
  }
  return h;
}

static long wchar(void) {
  char line[128];
  long v = -1;
  FILE *f = fopen("/proc/self/io", "r");
  while (fgets(line, sizeof line, f))
    if (sscanf(line, "wchar: %ld", &v) == 1) break;
  fclose(f);
  return v;
}

static u32 wal_seq(void) {
  unsigned char b[16];
  if (pread(wal_fd, b, 16, 0) != 16) return 0;
  return (b[12] << 24) | (b[13] << 16) | (b[14] << 8) | b[15];
}

static void db_value(void) {
  unsigned char b[4096];
  char v[16] = "?";
  if (pread(db_fd, b, 4096, 4096) != 4096) exit(1);
  for (int i = 999; i <= 1001; i++) {
    char s[16];
    snprintf(s, sizeof s, "%08d", i);
    if (memmem(b, 4096, s, 8)) snprintf(v, sizeof v, "%s", s);
  }
  printf("  t.db page 2 holds v = %s\n", v);
}

// The -shm is read through shm_fd, opened earlier, so its last contents
// stay readable after the file name is deleted.
static void files(const char *who) {
  u32 mx, nb;
  char w[32];
  shm(&mx, &nb);
  if (fsize("t.db-wal") >= 0) snprintf(w, sizeof w, "%ld bytes", fsize("t.db-wal"));
  else snprintf(w, sizeof w, "deleted");
  printf("%s: -wal %s, -shm %s; -shm mxFrame %u nBackfill %u\n", who, w,
         fsize("t.db-shm") >= 0 ? "exists" : "deleted", mx, nb);
}

static void tell(char c) {
  if (write(cmd[1], &c, 1) != 1 || read(ack[0], &c, 1) != 1) exit(1);
}

int main(void) {
  char c;
  setvbuf(stdout, 0, _IONBF, 0);
  if (pipe(cmd) || pipe(ack)) exit(1);
  if (fork() == 0) {
    /* Process O: 'o' opens and reads once, 'q' closes the connection. */
    while (read(cmd[0], &c, 1) == 1) {
      if (c == 'o') {
        sqlite3_open("t.db", &db);
        printf("O: opened, sees %d row(s), max v %d\n",
               q1("SELECT count(*) FROM t"), q1("SELECT max(v) FROM t"));
      }
      if (c == 'q') sqlite3_close(db);
      if (write(ack[1], &c, 1) != 1 || c == 'q') _exit(0);
    }
    _exit(1);
  }

  if (sqlite3_open("t.db", &db) != SQLITE_OK) exit(1);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3 *)0);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL");
  printf("journal_mode = %s, synchronous = %d (2 = FULL), wal_autocheckpoint = %d\n",
         q1("SELECT journal_mode = 'wal' FROM pragma_journal_mode") ? "wal" : "?",
         q1("PRAGMA synchronous"), q1("PRAGMA wal_autocheckpoint"));
  ex("CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
     "INSERT INTO t VALUES (1, printf('%08d', 0));"
     "PRAGMA wal_checkpoint(TRUNCATE)");
  db_fd = open("t.db", O_RDONLY);
  wal_fd = open("t.db-wal", O_RDONLY);
  shm_fd = open("t.db-shm", O_RDONLY);
  printf("start: t.db %ld bytes, -wal %ld bytes\n", fsize("t.db"),
         fsize("t.db-wal"));

  u32 h0 = db_hash(), mx, nb;
  int first = 0;
  for (int i = 1; i <= 1001; i++) {
    char sql[80];
    long w0 = wchar(), w1;
    snprintf(sql, sizeof sql, "UPDATE t SET v = printf('%%08d', %d)", i);
    ex(sql);
    w1 = wchar();
    shm(&mx, &nb);
    u32 h = db_hash();
    if (h != h0 && first == 0) first = i;
    if (i <= 2 || (i >= 998 && i <= 1001)) {
      printf("commit %4d: mxFrame %4u nBackfill %4u -wal %7ld bytes (ckpt seq %u)"
             " t.db %s, bytes written %ld\n",
             i, mx, nb, fsize("t.db-wal"), wal_seq(),
             h == h0 ? "unchanged" : "changed", w1 - w0);
    }
    h0 = h;
  }
  printf("first commit that changed t.db: %d\n", first);
  printf("-wal size after commit 1000 = 32 + 1000 * (24 + 4096) = %d\n",
         32 + 1000 * (24 + 4096));
  db_value();

  tell('o');
  files("O open, before W closes");
  sqlite3_close(db);
  files("W closed (O still open)");
  db_value();
  tell('q');
  wait(0);
  files("O closed (last connection)");
  db_value();
  close(db_fd);
  close(wal_fd);
  close(shm_fd);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 ckpt-auto.c -lm -o ckpt-auto && ./ckpt-auto
# -> journal_mode = wal, synchronous = 2 (2 = FULL), wal_autocheckpoint = 1000
# -> start: t.db 8192 bytes, -wal 0 bytes
# -> commit    1: mxFrame    1 nBackfill    0 -wal    4152 bytes (ckpt seq 1) t.db unchanged, bytes written 4152
# -> commit    2: mxFrame    2 nBackfill    0 -wal    8272 bytes (ckpt seq 1) t.db unchanged, bytes written 4120
# -> commit  998: mxFrame  998 nBackfill    0 -wal 4111792 bytes (ckpt seq 1) t.db unchanged, bytes written 4120
# -> commit  999: mxFrame  999 nBackfill    0 -wal 4115912 bytes (ckpt seq 1) t.db unchanged, bytes written 4120
# -> commit 1000: mxFrame 1000 nBackfill 1000 -wal 4120032 bytes (ckpt seq 1) t.db changed, bytes written 8216
# -> commit 1001: mxFrame    1 nBackfill    0 -wal 4120032 bytes (ckpt seq 2) t.db unchanged, bytes written 4152
# -> first commit that changed t.db: 1000
# -> -wal size after commit 1000 = 32 + 1000 * (24 + 4096) = 4120032
# ->   t.db page 2 holds v = 00001000
# -> O: opened, sees 1 row(s), max v 1001
# -> O open, before W closes: -wal 4120032 bytes, -shm exists; -shm mxFrame 1 nBackfill 0
# -> W closed (O still open): -wal 4120032 bytes, -shm exists; -shm mxFrame 1 nBackfill 0
# ->   t.db page 2 holds v = 00001000
# -> O closed (last connection): -wal deleted, -shm deleted; -shm mxFrame 1 nBackfill 1
# ->   t.db page 2 holds v = 00001001
```

</details>

Commit 1000 là commit đầu tiên đổi file database. `nBackfill` lên 1000, và commit đó ghi $8216 = 4120 + 4096$ byte: một frame và đúng một page database. 1000 frame đều là page 2, nên checkpoint chỉ chép bản cuối của page 2. Checkpoint `PASSIVE` này không làm `-wal` nhỏ lại: file giữ $32 + 1000 \cdot 4120 = 4120032$ byte. Commit 1001 ghi lại log từ đầu: `mxFrame` về 1, checkpoint sequence lên 2, và chỉ 4152 byte được ghi, gồm header 32 byte và một frame.

Phần cuối Output là checkpoint lúc đóng. Connection đóng cuối cùng chạy một checkpoint rồi xoá `-wal` và `-shm`. Nó biết mình là connection cuối khi lấy được EXCLUSIVE lock trên file database ([`wal.c` dòng 2528-2546](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2528-L2546)). Từ 3.51.0, `unixLock()` còn hỏi kernel bằng `F_GETLK` trên byte DMS của `-shm`, và trả `SQLITE_BUSY` nếu process khác đang giữ lock trên đó ([`os_unix.c` dòng 2034-2041](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2034-L2041), [locking.md mục 8.2](../../concurrency/locking/locking.md#82-lock-trên-file-database)). W đóng khi O còn mở. O giữ SHARED lock giữa các transaction, vì ở WAL mode connection không bỏ SHARED sau mỗi transaction ([`pager.c` dòng 1862-1875](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1862-L1875)). W không lấy được EXCLUSIVE, nên không checkpoint, và `-wal` cùng `-shm` ở lại. Khi O đóng, nó chép bản cuối của page 2 về file database rồi xoá cả hai file.

Checkpoint `PASSIVE`, `FULL` và `RESTART` không cắt `-wal`. File nhỏ lại trong bốn ca:

- **Checkpoint `TRUNCATE`.** Sau khi đặt lại header như `RESTART`, nó cắt `-wal` về 0 byte ([`wal.c` dòng 2383-2384](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2383-L2384)), như ở lab các mode.
- **Connection cuối đóng.** Nó lấy được EXCLUSIVE lock trên file database, nên checkpoint rồi xoá `-wal` và `-shm` ([`wal.c` dòng 2528-2546](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2528-L2546), [dòng 2559-2565](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2559-L2565)), như ở lab trên.
- **`journal_size_limit`.** Khi pragma này được đặt, commit đầu tiên của một log mới, kể cả log ghi lại từ đầu, cắt `-wal` về giới hạn đó, hay về cuối frame vừa ghi nếu dài hơn ([`wal.c` dòng 4106](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4106), [dòng 4216-4226](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4216-L4226)). Lab không chạy ca này.
- **Rời WAL mode.** Đổi `journal_mode` sang mode khác thì `pagerCloseWal()` lấy EXCLUSIVE lock, rồi `sqlite3WalClose()` checkpoint và xoá `-wal` ([`pager.c` dòng 7738-7745](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7738-L7745)). Lab không chạy ca này.

> Một reader giữ transaction đọc lâu thì chặn checkpoint chép qua mark của nó, log không được ghi lại từ đầu, và file `-wal` cứ dài thêm. Checkpoint `PASSIVE`, `FULL` hay `RESTART` không cắt file đó.

## 5. Ghi lại log từ đầu

Sau khi một checkpoint đã chép mọi frame, tức `nBackfill` bằng `mxFrame`, writer kế tiếp ghi frame mới từ offset 32 thay vì nối vào cuối file. [Tài liệu walformat, mục 2.3.2](https://www.sqlite.org/walformat.html#operations_that_require_locks_and_which_locks_those_operations_use) gọi việc này là WAL reset. `walRestartLog()` quyết định việc này trước khi writer ghi frame đầu tiên của transaction ([`wal.c` dòng 3875-3915](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3875-L3915)):

1. Transaction đọc của chính writer phải nằm trên `READ_LOCK(0)` ([dòng 3879](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3879)). Theo bước 2 ở mục 3, điều này chỉ xảy ra khi `nBackfill` bằng `mxFrame` lúc transaction bắt đầu.
2. `nBackfill` lớn hơn 0 ([dòng 3882](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3882)).
3. Rút một salt mới, rồi lock độc quyền `READ_LOCK(1)` tới `READ_LOCK(4)` ([dòng 3884-3885](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3884-L3885)). Lock được thì gọi `walRestartHdr()`. Bị `busy` thì không đổi gì, và frame được nối vào cuối.

`walRestartHdr()` chỉ đổi wal-index: checkpoint sequence tăng 1, `mxFrame` về 0, salt-1 tăng 1, salt-2 nhận salt mới, `nBackfill` về 0, slot 1 về 0, slot 2-4 về unused ([`wal.c` dòng 2152-2166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2152-L2166)). Header của `-wal` được ghi lại ngay sau đó, vì `mxFrame` bằng 0 (mục 2.1).

Chương trình dưới đây kiểm quy tắc này ở ba ca. Ca 1 chỉ có một connection: checkpoint rồi ghi. Ca 2 có connection thứ hai giữ một transaction đọc bắt đầu trước checkpoint. Ca 3 có connection thứ hai bắt đầu đọc sau checkpoint. Chương trình chép `-wal` và `-shm` ở từng bước, rồi decode header, từng frame và các trường của wal-index.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows when the next writer after a checkpoint restarts the WAL from frame 1
# and when it appends instead. Case 1: one connection, checkpoint, write.
# Case 2: a second connection holds a read transaction started before the
# checkpoint; the write appends; the reader ends, a new checkpoint, the next
# write restarts. Case 3: the second connection starts its read transaction
# after the checkpoint; the write still restarts. Copies of -wal and -shm are taken while the connections are
# open; a Python decoder prints the WAL header, every frame (salts and chained
# checksum recomputed) and the wal-index fields that the restart rule reads.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash walfmt-restart.sh
set -e

cat > setup.sql <<'EOF'
.testctrl prng_seed 7
PRAGMA page_size=4096;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
BEGIN;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('%0500d', i) FROM s;
COMMIT;
UPDATE t SET v = printf('%0500d', 1001) WHERE id = 1;
UPDATE t SET v = printf('%0500d', 1020) WHERE id = 20;
UPDATE t SET v = printf('%0500d', 2001) WHERE id = 1;
EOF

# POSIX locks on the -shm file (all processes, from /proc/locks), named by
# byte: 120 + lock index (os_unix.c UNIX_SHM_BASE, wal.c WAL_*_LOCK).
cat > locks.sh <<'EOF'
ino=$(stat -c %i "$1")
awk -v ino="$ino" 'BEGIN { n[120] = "WRITE"; n[121] = "CKPT"; n[122] = "RECOVER";
  for (i = 0; i < 5; i++) n[123 + i] = "READ_LOCK(" i ")"; n[128] = "DMS" }
  { split($6, a, ":"); if (a[3] == ino) for (b = $7; b <= $8; b++)
      print "  -shm lock: " $4 " byte " b " " n[b] }' /proc/locks | LC_ALL=C sort
EOF

echo "case 1: no other connection"
sqlite3 a.db <<'EOF'
.read setup.sql
.shell cp a.db-wal a0.wal; cp a.db-shm a0.shm
.print PRAGMA wal_checkpoint (busy|log|checkpointed):
PRAGMA wal_checkpoint;
.shell cp a.db-shm a1.shm
.shell bash locks.sh a.db-shm
UPDATE t SET v = printf('%0500d', 1009) WHERE id = 9;
.shell cp a.db-wal a2.wal; cp a.db-shm a2.shm
EOF

echo "case 2: connection 1 holds a read transaction"
sqlite3 b.db <<'EOF'
.read setup.sql
.connection 1
.open b.db
BEGIN;
SELECT 'reader: count(*) = ' || count(*) FROM t;
.connection 0
.shell cp b.db-wal b0.wal; cp b.db-shm b0.shm
.print PRAGMA wal_checkpoint (busy|log|checkpointed):
PRAGMA wal_checkpoint;
.shell cp b.db-shm b1.shm
.shell bash locks.sh b.db-shm
UPDATE t SET v = printf('%0500d', 1009) WHERE id = 9;
.shell cp b.db-wal b2.wal; cp b.db-shm b2.shm
.connection 1
COMMIT;
.connection 0
.print reader ended; PRAGMA wal_checkpoint:
PRAGMA wal_checkpoint;
.shell cp b.db-shm b3.shm
.shell bash locks.sh b.db-shm
UPDATE t SET v = printf('%0500d', 1010) WHERE id = 10;
.shell cp b.db-wal b4.wal; cp b.db-shm b4.shm
EOF

echo "case 3: connection 1 starts its read transaction after the checkpoint"
sqlite3 c.db <<'EOF'
.read setup.sql
.shell cp c.db-wal c0.wal
.print PRAGMA wal_checkpoint (busy|log|checkpointed):
PRAGMA wal_checkpoint;
.connection 1
.open c.db
BEGIN;
SELECT 'reader: count(*) = ' || count(*) FROM t;
.connection 0
.shell cp c.db-shm c1.shm
.shell bash locks.sh c.db-shm
UPDATE t SET v = printf('%0500d', 1009) WHERE id = 9;
.shell cp c.db-wal c2.wal; cp c.db-shm c2.shm
.connection 1
COMMIT;
EOF

python3 -I - <<'PY'
import os, struct

HDR, FHDR, PAGE = 32, 24, 4096
FSZ = FHDR + PAGE
M = 0xffffffff

def cksum(buf, seed, order):
    s0, s1 = seed
    x = struct.unpack(order + "%dI" % (len(buf) // 4), buf)
    for i in range(0, len(x), 2):
        s0 = (s0 + x[i] + s1) & M
        s1 = (s1 + x[i + 1] + s0) & M
    return s0, s1

def header(name):
    d = open(name, "rb").read()
    v = struct.unpack(">8I", d[:HDR])
    print("  %s header: ckpt seq %d  salt-1 %08x  salt-2 %08x"
          "  cksum %08x %08x  file size %d = 32 + %d * 4120"
          % (name, v[3], v[4], v[5], v[6], v[7], len(d), (len(d) - HDR) // FSZ))
    return d

def frames(name, old_salts):
    d = open(name, "rb").read()
    order = ">" if struct.unpack(">I", d[:4])[0] & 1 else "<"
    salts = d[16:24]
    run = cksum(d[:24], (0, 0), order)
    hdr_ok = run == struct.unpack(">2I", d[24:32])
    print("  %s header checksum ok: %s" % (name, "yes" if hdr_ok else "no"))
    first_bad = 0
    for f in range(1, (len(d) - HDR) // FSZ + 1):
        off = HDR + (f - 1) * FSZ
        fh = d[off:off + FHDR]
        pg, commit = struct.unpack(">2I", fh[:8])
        run = cksum(fh[:8], run, order)
        run = cksum(d[off + FHDR:off + FSZ], run, order)
        ck_ok = run == struct.unpack(">2I", fh[16:24])
        salt_ok = fh[8:16] == salts
        if salt_ok:
            gen = "== header"
        elif fh[8:16] == old_salts:
            gen = "== previous header"
        else:
            gen = "other"
        if not (salt_ok and ck_ok) and first_bad == 0:
            first_bad = f
        print("    frame %d off %5d page %d commit %d salts %08x %08x %s,"
              " cksum %s"
              % (f, off, pg, commit, struct.unpack(">I", fh[8:12])[0],
                 struct.unpack(">I", fh[12:16])[0], gen,
                 "ok" if ck_ok else "bad"))
    print("  first frame failing the salt or checksum test: %d" % first_bad)

def shm(name):
    d = open(name, "rb").read()
    ichange, = struct.unpack("<I", d[8:12])
    mxframe, npage = struct.unpack("<2I", d[16:24])
    nbackfill, = struct.unpack("<I", d[96:100])
    marks = struct.unpack("<5I", d[100:120])
    ms = " ".join("unused" if m == M else str(m) for m in marks)
    print("  %s wal-index: mxFrame %d nPage %d iChange %d nBackfill %d"
          " aReadMark[0..4] %s" % (name, mxframe, npage, ichange, nbackfill, ms))

print("== case 1: restart ==")
a0 = header("a0.wal")
shm("a0.shm")
shm("a1.shm")
a2 = header("a2.wal")
shm("a2.shm")
frames("a2.wal", a0[16:24])
s0, s1 = struct.unpack(">2I", a0[16:24])
t0, t1 = struct.unpack(">2I", a2[16:24])
print("  salt-1 after == salt-1 before + 1: %s; salt-2 changed: %s"
      % ("yes" if t0 == (s0 + 1) & M else "no", "yes" if t1 != s1 else "no"))
print("  bytes 0-31 rewritten, bytes 32..4151 = new frame 1;"
      " bytes 4152..end unchanged: %s"
      % ("yes" if a2[4152:] == a0[4152:] else "no"))

print("== case 2: reader blocks the restart ==")
b0 = header("b0.wal")
shm("b0.shm")
shm("b1.shm")
b2 = header("b2.wal")
shm("b2.shm")
print("  first %d bytes of b2.wal == b0.wal (header and frames 1-8): %s"
      % (len(b0), "yes" if b2[:len(b0)] == b0 else "no"))
pg, commit = struct.unpack(">2I", b2[len(b0):len(b0) + 8])
print("  appended frame 9 at offset %d: page %d commit %d salts == header %s"
      % (len(b0), pg, commit,
         "yes" if b2[len(b0) + 8:len(b0) + 16] == b2[16:24] else "no"))
shm("b3.shm")
b4 = header("b4.wal")
shm("b4.shm")
frames("b4.wal", b2[16:24])

print("== case 3: reader on READ_LOCK(0) does not block the restart ==")
c0 = header("c0.wal")
shm("c1.shm")
c2 = header("c2.wal")
shm("c2.shm")
print("  c2.wal frame 1 salts == header: %s; frame 2 salts == c0 header: %s"
      % ("yes" if c2[40:48] == c2[16:24] else "no",
         "yes" if c2[4160:4168] == c0[16:24] else "no"))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash walfmt-restart.sh
# -> case 1: no other connection
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> PRAGMA wal_checkpoint (busy|log|checkpointed):
# -> 0|8|8
# ->   -shm lock: READ byte 128 DMS
# -> case 2: connection 1 holds a read transaction
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> reader: count(*) = 20
# -> PRAGMA wal_checkpoint (busy|log|checkpointed):
# -> 0|8|8
# ->   -shm lock: READ byte 124 READ_LOCK(1)
# ->   -shm lock: READ byte 128 DMS
# -> reader ended; PRAGMA wal_checkpoint:
# -> 0|9|9
# ->   -shm lock: READ byte 128 DMS
# -> case 3: connection 1 starts its read transaction after the checkpoint
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> PRAGMA wal_checkpoint (busy|log|checkpointed):
# -> 0|8|8
# -> reader: count(*) = 20
# ->   -shm lock: READ byte 123 READ_LOCK(0)
# ->   -shm lock: READ byte 128 DMS
# -> == case 1: restart ==
# ->   a0.wal header: ckpt seq 0  salt-1 55415356  salt-2 a60369f1  cksum 2b3a4468 d48b1fb3  file size 32992 = 32 + 8 * 4120
# ->   a0.shm wal-index: mxFrame 8 nPage 5 iChange 4 nBackfill 0 aReadMark[0..4] 0 7 unused unused unused
# ->   a1.shm wal-index: mxFrame 8 nPage 5 iChange 4 nBackfill 8 aReadMark[0..4] 0 8 unused unused unused
# ->   a2.wal header: ckpt seq 1  salt-1 55415357  salt-2 840fb483  cksum 2d3a4468 69d62b91  file size 32992 = 32 + 8 * 4120
# ->   a2.shm wal-index: mxFrame 1 nPage 5 iChange 5 nBackfill 0 aReadMark[0..4] 0 0 unused unused unused
# ->   a2.wal header checksum ok: yes
# ->     frame 1 off    32 page 4 commit 5 salts 55415357 840fb483 == header, cksum ok
# ->     frame 2 off  4152 page 2 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 3 off  8272 page 3 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 4 off 12392 page 4 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 5 off 16512 page 5 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 6 off 20632 page 3 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 7 off 24752 page 5 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 8 off 28872 page 3 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->   first frame failing the salt or checksum test: 2
# ->   salt-1 after == salt-1 before + 1: yes; salt-2 changed: yes
# ->   bytes 0-31 rewritten, bytes 32..4151 = new frame 1; bytes 4152..end unchanged: yes
# -> == case 2: reader blocks the restart ==
# ->   b0.wal header: ckpt seq 0  salt-1 55415356  salt-2 a60369f1  cksum 2b3a4468 d48b1fb3  file size 32992 = 32 + 8 * 4120
# ->   b0.shm wal-index: mxFrame 8 nPage 5 iChange 4 nBackfill 0 aReadMark[0..4] 0 8 unused unused unused
# ->   b1.shm wal-index: mxFrame 8 nPage 5 iChange 4 nBackfill 8 aReadMark[0..4] 0 8 unused unused unused
# ->   b2.wal header: ckpt seq 0  salt-1 55415356  salt-2 a60369f1  cksum 2b3a4468 d48b1fb3  file size 37112 = 32 + 9 * 4120
# ->   b2.shm wal-index: mxFrame 9 nPage 5 iChange 5 nBackfill 8 aReadMark[0..4] 0 8 unused unused unused
# ->   first 32992 bytes of b2.wal == b0.wal (header and frames 1-8): yes
# ->   appended frame 9 at offset 32992: page 4 commit 5 salts == header yes
# ->   b3.shm wal-index: mxFrame 9 nPage 5 iChange 5 nBackfill 9 aReadMark[0..4] 0 9 unused unused unused
# ->   b4.wal header: ckpt seq 1  salt-1 55415357  salt-2 6b11923f  cksum 2d3a4468 25b42d78  file size 37112 = 32 + 9 * 4120
# ->   b4.shm wal-index: mxFrame 1 nPage 5 iChange 6 nBackfill 0 aReadMark[0..4] 0 0 unused unused unused
# ->   b4.wal header checksum ok: yes
# ->     frame 1 off    32 page 4 commit 5 salts 55415357 6b11923f == header, cksum ok
# ->     frame 2 off  4152 page 2 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 3 off  8272 page 3 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 4 off 12392 page 4 commit 0 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 5 off 16512 page 5 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 6 off 20632 page 3 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 7 off 24752 page 5 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 8 off 28872 page 3 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->     frame 9 off 32992 page 4 commit 5 salts 55415356 a60369f1 == previous header, cksum bad
# ->   first frame failing the salt or checksum test: 2
# -> == case 3: reader on READ_LOCK(0) does not block the restart ==
# ->   c0.wal header: ckpt seq 0  salt-1 55415356  salt-2 a60369f1  cksum 2b3a4468 d48b1fb3  file size 32992 = 32 + 8 * 4120
# ->   c1.shm wal-index: mxFrame 8 nPage 5 iChange 4 nBackfill 8 aReadMark[0..4] 0 8 unused unused unused
# ->   c2.wal header: ckpt seq 1  salt-1 55415357  salt-2 840fb483  cksum 2d3a4468 69d62b91  file size 32992 = 32 + 8 * 4120
# ->   c2.shm wal-index: mxFrame 1 nPage 5 iChange 5 nBackfill 0 aReadMark[0..4] 0 0 unused unused unused
# ->   c2.wal frame 1 salts == header: yes; frame 2 salts == c0 header: yes
```

</details>

Ba ca cho ba kết quả:

- **Ca 1: ghi lại từ đầu.** Sau checkpoint `0|8|8`, `nBackfill` bằng `mxFrame` bằng 8. Header mới có checkpoint sequence 1, salt-1 `55415357` bằng salt cũ cộng 1, và salt-2 mới. Checksum header được tính lại và khớp. Frame 1 mới nằm ở offset 32. Frame 2 tới 8 vẫn nằm nguyên trong file, nhưng mang salt cũ, nên frame đầu tiên không hợp lệ là frame 2. File vẫn 32992 byte, không bị cắt.
- **Ca 2: reader chặn.** Reader giữ `READ_LOCK(1)`. Bước 3 không lock được slot 1, nên frame 9 được nối vào offset 32992, header giữ nguyên. Khi reader xong và checkpoint chạy lại (`0|9|9`), lần ghi kế tiếp mới ghi lại từ đầu.
- **Ca 3: reader trên `READ_LOCK(0)` không chặn.** Reader bắt đầu sau checkpoint, lúc `nBackfill` bằng `mxFrame`, nên nó lấy `READ_LOCK(0)` (byte 123) và chỉ đọc file database. Bước 3 chỉ lock slot 1 tới 4, nên log vẫn được ghi lại từ đầu.

> Salt là thứ phân biệt hai lần ghi của cùng một file `-wal`. Theo [`wal.c` dòng 95-98](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L95-L98), salt đổi sau mỗi checkpoint để frame cũ và frame mới không cùng được coi là hợp lệ sau crash. Ở ca 1, frame 2 tới 8 vẫn khớp checksum trong chuỗi cũ (mục 2.2), nhưng salt cũ làm chúng không hợp lệ trong log mới.

## 6. Khôi phục sau crash

Ở WAL mode, khôi phục là dựng lại wal-index từ `-wal`. Không có page nào phải chép ngược: file database chỉ bị ghi bởi checkpoint, và checkpoint chỉ chép frame đã commit. Việc dựng lại chạy khi wal-index header không dùng được. Connection mở đầu tiên luôn gặp tình huống đó, vì unix VFS cắt `-shm` khi không process nào khác giữ DMS lock ([`os_unix.c` dòng 4872-4913](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4872-L4913)).

`walIndexRecover()` đọc header của `-wal` và kiểm nó như mục 2.1. Rồi nó đọc từng frame theo thứ tự, dừng ở frame không hợp lệ đầu tiên ([`wal.c` dòng 1489-1523](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1489-L1523)). Mỗi frame hợp lệ được thêm vào bảng băm. Mỗi commit frame hợp lệ đặt `mxFrame` bằng số frame của nó và `nPage` bằng commit size. Cuối cùng `nBackfill` về 0, vì không biết checkpoint trước đã chép tới đâu ([`wal.c` dòng 1579-1590](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1579-L1590)). Checkpoint kế tiếp chép lại mọi frame, cùng nội dung page, nên vô hại.

Chương trình dưới đây chạy ba transaction T1, T2, T3 ở WAL mode, `synchronous=FULL`, trên database 20 row. T4 sửa một row và thêm 100 row với `cache_size=10`, nên pager spill ([page_cache.md mục 5](../../page_cache/page_cache.md#5-page-bẩn-và-spill)) page của T4 vào `-wal` thành frame không có commit size. Writer bị `kill -9` trước khi T4 commit. Một chương trình C mở bản sao của ba file dưới `strace`, đọc vài row, rồi đóng. Mỗi giá trị mới bắt đầu bằng tên transaction (`T1--`, ...), nên hai ký tự đầu của row cho biết reader thấy transaction nào.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Crash of a WAL writer and recovery by the next process.
# T1, T2, T3 commit (synchronous=FULL), T4 is in progress with pages already
# spilled into the -wal as non-commit frames, then the writer is killed with
# kill -9 (no checkpoint at close). The frame list is decoded from the -wal
# bytes. A fresh process then opens the copies under strace: it truncates
# -shm to 3 bytes, reads the WAL, rebuilds the wal-index, and sees T1-T3.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash walrec-crash.sh
set -e

# Reader: opens t.db in the current directory, reads known rows, prints the
# rebuilt wal-index header from the -shm file, runs integrity_check.
cat > rd.c <<'EOF'
#include "sqlite3.c"
#include <fcntl.h>
#include <unistd.h>

/* sqlite3_log() callback; absolute paths are cut to their last component */
static void log_cb(void *arg, int code, const char *msg){
  char out[600];
  int j = 0;
  const char *p = msg;
  (void)arg;
  while( *p && j<500 ){
    if( *p=='/' && (p==msg || p[-1]==' ') ){
      const char *e = p, *b;
      while( *e && *e!=' ' ) e++;
      b = e;
      while( b>p && b[-1]!='/' ) b--;
      while( b<e ) out[j++] = *b++;
      p = e;
    }else{
      out[j++] = *p++;
    }
  }
  out[j] = 0;
  printf("sqlite3_log code %d: %s\n", code, out);
}

/* -shm fields are in native byte order (little-endian here) */
static u32 le32(const unsigned char *a){
  return a[0] | (a[1]<<8) | (a[2]<<16) | ((u32)a[3]<<24);
}

int main(void){
  sqlite3 *db;
  sqlite3_stmt *st;
  int rc;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_config(SQLITE_CONFIG_LOG, log_cb, 0);
  rc = sqlite3_open_v2("t.db", &db, SQLITE_OPEN_READWRITE, 0);
  printf("open: rc %d\n", rc);
  /* first statement: reads the schema, so it starts the first read
  ** transaction, which runs WAL recovery */
  rc = sqlite3_prepare_v2(db,
    "SELECT (SELECT group_concat(id || ':' || substr(v, 1, 2), ' ') FROM t"
    " WHERE id IN (1, 2, 3, 9, 17)), (SELECT count(*) FROM t)", -1, &st, 0);
  if( rc==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW ){
    const char *r = (const char *)sqlite3_column_text(st, 0);
    int n = sqlite3_column_int(st, 1);
    char vis[32] = "";
    printf("query: rc 0\n");
    printf("rows: %s, count(*) %d\n", r, n);
    if( strstr(r, "1:T1") ) strcat(vis, " T1");
    if( strstr(r, "9:T2") && strstr(r, "17:T2") ) strcat(vis, " T2");
    if( strstr(r, "2:T3") ) strcat(vis, " T3");
    if( strstr(r, "3:T4") || n>20 ) strcat(vis, " T4");
    printf("visible:%s\n", vis[0] ? vis : " none");
  }else{
    rc = sqlite3_extended_errcode(db);
    printf("query: rc %d (%s): %s\n", rc, sqlite3_errstr(rc), sqlite3_errmsg(db));
  }
  sqlite3_finalize(st);
  printf("-- first query done\n");
  {
    /* WalIndexHdr copy 1 at 0, copy 2 at 48, WalCkptInfo at 96 */
    unsigned char a[136];
    int fd = open("t.db-shm", O_RDONLY);
    off_t sz = lseek(fd, 0, SEEK_END);
    int i;
    if( fd<0 || pread(fd, a, sizeof(a), 0)!=(ssize_t)sizeof(a) ){
      printf("-shm: cannot read 136 bytes (size %lld)\n", (long long)sz);
    }else{
      printf("-shm: size %lld, iVersion %u, iChange %u, isInit %u, bigEndCksum %u,"
             " szPage %u\n", (long long)sz, le32(a), le32(a+8), a[12], a[13],
             a[14] | (a[15]<<8));
      printf("-shm: mxFrame %u, nPage %u, salts %02x%02x%02x%02x %02x%02x%02x%02x,"
             " copy 2 == copy 1: %s\n", le32(a+16), le32(a+20),
             a[32], a[33], a[34], a[35], a[36], a[37], a[38], a[39],
             memcmp(a, a+48, 48)==0 ? "yes" : "no");
      printf("-shm: nBackfill %u, aReadMark[0..4]", le32(a+96));
      for(i=0; i<5; i++){
        u32 m = le32(a+100+4*i);
        if( m==0xffffffff ) printf(" unused"); else printf(" %u", m);
      }
      printf(", nBackfillAttempted %u\n", le32(a+128));
    }
    if( fd>=0 ) close(fd);
  }
  rc = sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &st, 0);
  if( rc==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW ){
    printf("integrity_check: %s\n", sqlite3_column_text(st, 0));
  }else{
    rc = sqlite3_extended_errcode(db);
    printf("integrity_check: rc %d (%s)\n", rc, sqlite3_errstr(rc));
  }
  sqlite3_finalize(st);
  printf("-- close\n");
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 rd.c -lm -o rd

# Writer. Base table (20 rows of 500 bytes, pages 2-5) in rollback mode, then
# WAL. T1 changes id 1 (page 3), T2 ids 9 and 17 (pages 4 and 5), T3 id 2
# (page 3 again). T4 changes id 3 and inserts 100 rows; cache_size=10 makes
# the pager spill dirty pages into the WAL before any commit. The writer then
# kills itself: .shell runs "sh -c", whose parent ($PPID) is sqlite3.
mkdir w && cd w
sqlite3 t.db > ../writer.out <<'SQL' &
.testctrl prng_seed 7
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('base%0496d', i) FROM s;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
PRAGMA cache_size=10;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
SELECT 'page_size = ' || page_size FROM pragma_page_size;
SELECT 'cache_size = ' || cache_size FROM pragma_cache_size;
.shell cp t.db base.db
UPDATE t SET v = printf('T1--%0496d', 1) WHERE id = 1;
.shell cp t.db-wal T1.wal
BEGIN;
UPDATE t SET v = printf('T2--%0496d', 9) WHERE id = 9;
UPDATE t SET v = printf('T2--%0496d', 17) WHERE id = 17;
COMMIT;
.shell cp t.db-wal T2.wal
UPDATE t SET v = printf('T3--%0496d', 2) WHERE id = 2;
.shell cp t.db-wal T3.wal
BEGIN;
UPDATE t SET v = printf('T4--%0496d', 3) WHERE id = 3;
WITH RECURSIVE s(i) AS (SELECT 21 UNION ALL SELECT i+1 FROM s WHERE i<120)
INSERT INTO t SELECT i, printf('T4--%0496d', i) FROM s;
.shell kill -9 $PPID
SELECT 'not reached';
SQL
pid=$!
{ wait $pid; st=$?; } 2>/dev/null || true
cd ..
cat writer.out
echo "writer exit status $st (128 + 9 = SIGKILL)"
mkdir crash
cp w/t.db w/t.db-wal w/t.db-shm crash/

python3 -I - <<'PY'
import hashlib, os, struct

HDR, FHDR, PAGE = 32, 24, 4096
FRAME = FHDR + PAGE
M = 0xffffffff

def cksum(buf, seed):
    # wal.c walChecksumBytes(), magic 0x377f0682: little-endian words
    s0, s1 = seed
    x = struct.unpack("<%dI" % (len(buf) // 4), buf)
    for i in range(0, len(x), 2):
        s0 = (s0 + x[i] + s1) & M
        s1 = (s1 + x[i + 1] + s0) & M
    return s0, s1

def sha(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()[:16]

for f in ("t.db", "t.db-wal", "t.db-shm"):
    print("crash/%-8s size %6d sha256 %s" % (f, os.path.getsize("crash/" + f), sha("crash/" + f)))
print("t.db == t.db before T1 (no checkpoint wrote it): %s"
      % ("yes" if sha("crash/t.db") == sha("w/base.db") else "no"))

d = open("crash/t.db-wal", "rb").read()
h = struct.unpack(">8I", d[:HDR])
c = cksum(d[:24], (0, 0))
print("WAL header: magic %08x version %d page size %d ckpt seq %d salts %08x %08x"
      " cksum %08x %08x (recomputed: %s)"
      % (h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7],
         "match" if c == h[6:8] else "mismatch"))

# Transaction of each frame: frame count in the copy taken after each commit.
txn, prev = {}, 0
for k in (1, 2, 3):
    n = (os.path.getsize("w/T%d.wal" % k) - HDR) // FRAME
    for f in range(prev + 1, n + 1):
        txn[f] = "T%d" % k
    prev = n
n = (len(d) - HDR) // FRAME
print("-wal size %d = 32 + %d * 4120 + %d" % (len(d), n, len(d) - HDR - n * FRAME))
print("frame offset page commit salts-ok cksum-ok txn")
for f in range(1, n + 1):
    o = HDR + (f - 1) * FRAME
    pg, cs, s1, s2, c1, c2 = struct.unpack(">6I", d[o:o + FHDR])
    c = cksum(d[o:o + 8] + d[o + FHDR:o + FRAME], c)
    print("%5d %6d %4d %6d %-8s %-8s %s"
          % (f, o, pg, cs, "yes" if (s1, s2) == h[4:6] else "no",
             "yes" if c == (c1, c2) else "no", txn.get(f, "T4 (no commit)")))

s = open("crash/t.db-shm", "rb").read(136)
u = lambda off: struct.unpack("<I", s[off:off + 4])[0]
print("-shm left by the writer: mxFrame %d nPage %d iChange %d nBackfill %d"
      % (u(16), u(20), u(8), u(96)))
PY

# Block A: a fresh process opens copies of the three files.
mkdir a && cp crash/t.db crash/t.db-wal crash/t.db-shm a/ && cd a
strace -f -y -o ../trace.txt \
  -e trace=openat,pread64,pwrite64,ftruncate,fcntl,fdatasync,unlink,write \
  ../rd > ../rd.out
cd ..
echo "== strace of the reader (file syscalls of t.db*, decoded)"
python3 -I - <<'PY'
import re

LOCKS = {120: "WRITE", 121: "CKPT", 122: "RECOVER", 128: "DMS"}
for i in range(5):
    LOCKS[123 + i] = "READ_LOCK(%d)" % i
DBLOCKS = {1073741824: "PENDING", 1073741825: "RESERVED", 1073741826: "SHARED range"}

def frame_of(off):
    return (off - 32) // 4120 + 1

out = []
phase = "open"
for line in open("trace.txt"):
    m = re.match(r"\d+ (\w+)\((.*)\) += (.*)$", line.strip())
    if not m:
        continue
    call, args, ret = m.groups()
    fm = re.match(r"(?:AT_FDCWD<[^>]*>|(\d+)<([^>]*)>)", args)
    path = fm.group(2) if fm and fm.group(2) else ""
    base = path.rsplit("/", 1)[-1]
    if call == "write":
        if not base.startswith("t.db"):
            if "-- first query done" in args:
                phase = "close"
                out.append("   (reader prints its rows; then sqlite3_close)")
            elif "recovered" in args:
                out.append("   sqlite3_log: recovered ... frames")
            continue
    if call == "openat":
        name = re.search(r'"([^"]*)"', args).group(1).rsplit("/", 1)[-1]
        if not name.startswith("t.db") and name != ".":
            continue
        if phase == "close" and name == "t.db-shm" and "O_RDONLY" in args and "O_CREAT" not in args:
            continue  # the reader's own pread of -shm
        flags = args.split(", ")[2]
        out.append("openat   %-9s %s" % (name, flags))
        continue
    if call == "unlink":
        out.append("unlink   %s" % re.search(r'"([^"]*)"', args).group(1).rsplit("/", 1)[-1])
        continue
    if not base.startswith("t.db") and base != "":
        if call == "fdatasync" and phase == "close":
            out.append("fdatasync (directory)")
        continue
    if call == "fcntl":
        lt = re.search(r"l_type=(\w+)", args).group(1)
        st = int(re.search(r"l_start=(\d+)", args).group(1))
        ln = int(re.search(r"l_len=(\d+)", args).group(1))
        cmd = args.split(", ")[1]
        if base == "t.db-shm":
            names = "+".join(LOCKS.get(b, str(b)) for b in range(st, st + ln))
        else:
            names = DBLOCKS.get(st, "all") if ln != 2 else "PENDING+RESERVED"
        out.append("fcntl    %-9s %-8s %-7s byte %d len %d %s" % (base, cmd, lt, st, ln, names))
    elif call == "ftruncate":
        out.append("ftruncate %-8s to %s bytes" % (base, args.split(", ")[1]))
    elif call in ("pread64", "pwrite64"):
        ln, off = [int(x) for x in args.rsplit(", ", 2)[1:]]
        if base == "t.db-shm" and call == "pread64":
            continue  # the reader's own pread of -shm
        if base == "t.db-wal" and ln == 32:
            what = "WAL header"
        elif base == "t.db-wal" and ln == 4120:
            what = "frame %d (header + page)" % frame_of(off)
        elif base == "t.db-wal" and ln == 4096:
            what = "page image of frame %d" % frame_of(off - 24)
        elif base == "t.db" and ln == 4096:
            what = "page %d" % (off // 4096 + 1)
        elif base == "t.db" and ln == 100:
            what = "database header"
        elif base == "t.db-shm":
            what = "1 byte at the end of -shm page %d" % (off // 4096 + 1)
        else:
            what = ""
        out.append("%-8s %-9s %4d at %5d  %s" % (call, base, ln, off, what))
    elif call == "fdatasync":
        out.append("fdatasync %s" % base)

# Join each F_WRLCK + F_UNLCK pair on one read-mark byte into one line.
pairs = []
i = 0
while i < len(out):
    a = out[i]
    if (i + 1 < len(out) and "F_WRLCK" in a and "READ_LOCK" in a
            and out[i + 1] == a.replace("F_WRLCK", "F_UNLCK")):
        pairs.append(a.replace("F_WRLCK", "WR+UNLK"))
        i += 2
    else:
        pairs.append(a)
        i += 1
out = pairs

# Collapse runs of the same kind of line (frame reads, -shm page writes,
# lock pairs).
i = 0
while i < len(out):
    j = i
    key = re.sub(r"\d+", "N", out[i])
    while j + 1 < len(out) and re.sub(r"\d+", "N", out[j + 1]) == key and (
            "frame" in key or "-shm page" in key or "WR+UNLK" in key):
        j += 1
    if j - i >= 2:
        print(out[i])
        print("   ... %d more like this ..." % (j - i - 1))
        print(out[j])
    else:
        for k in range(i, j + 1):
            print(out[k])
    i = j + 1
PY
echo "== reader output"
cat rd.out
echo "== after close: $(ls a | LC_ALL=C sort | xargs)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash walrec-crash.sh
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> page_size = 4096
# -> cache_size = 10
# -> writer exit status 137 (128 + 9 = SIGKILL)
# -> crash/t.db     size  20480 sha256 ea80344fc35e61ab
# -> crash/t.db-wal size  45352 sha256 8297bf1d447e5d15
# -> crash/t.db-shm size  32768 sha256 e746b7cfa16388df
# -> t.db == t.db before T1 (no checkpoint wrote it): yes
# -> WAL header: magic 377f0682 version 3007000 page size 4096 ckpt seq 0 salts 6b11923f 840fb483 cksum 1479147e 5014fba7 (recomputed: match)
# -> -wal size 45352 = 32 + 11 * 4120 + 0
# -> frame offset page commit salts-ok cksum-ok txn
# ->     1     32    3      5 yes      yes      T1
# ->     2   4152    4      0 yes      yes      T2
# ->     3   8272    5      5 yes      yes      T2
# ->     4  12392    3      5 yes      yes      T3
# ->     5  16512    3      0 yes      yes      T4 (no commit)
# ->     6  20632    5      0 yes      yes      T4 (no commit)
# ->     7  24752    6      0 yes      yes      T4 (no commit)
# ->     8  28872    7      0 yes      yes      T4 (no commit)
# ->     9  32992    8      0 yes      yes      T4 (no commit)
# ->    10  37112    9      0 yes      yes      T4 (no commit)
# ->    11  41232   10      0 yes      yes      T4 (no commit)
# -> -shm left by the writer: mxFrame 4 nPage 5 iChange 3 nBackfill 0
# -> == strace of the reader (file syscalls of t.db*, decoded)
# -> openat   t.db      O_RDWR|O_NOFOLLOW|O_CLOEXEC
# -> pread64  t.db       100 at     0  database header
# -> fcntl    t.db      F_SETLK  F_RDLCK byte 1073741824 len 1 PENDING
# -> fcntl    t.db      F_SETLK  F_RDLCK byte 1073741826 len 510 SHARED range
# -> fcntl    t.db      F_SETLK  F_UNLCK byte 1073741824 len 1 PENDING
# -> openat   t.db-wal  O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> openat   t.db-shm  O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> fcntl    t.db-shm  F_GETLK  F_UNLCK byte 128 len 1 DMS
# -> fcntl    t.db-shm  F_SETLK  F_WRLCK byte 128 len 1 DMS
# -> ftruncate t.db-shm to 3 bytes
# -> fcntl    t.db-shm  F_SETLK  F_RDLCK byte 128 len 1 DMS
# -> fcntl    t.db-shm  F_SETLK  F_WRLCK byte 120 len 1 WRITE
# -> pwrite64 t.db-shm     1 at  4095  1 byte at the end of -shm page 1
# -> pwrite64 t.db-shm     1 at  8191  1 byte at the end of -shm page 2
# -> pwrite64 t.db-shm     1 at 12287  1 byte at the end of -shm page 3
# ->    ... 4 more like this ...
# -> pwrite64 t.db-shm     1 at 32767  1 byte at the end of -shm page 8
# -> fcntl    t.db-shm  F_SETLK  F_WRLCK byte 121 len 2 CKPT+RECOVER
# -> pread64  t.db-wal    32 at     0  WAL header
# -> pread64  t.db-wal  4120 at    32  frame 1 (header + page)
# -> pread64  t.db-wal  4120 at  4152  frame 2 (header + page)
# -> pread64  t.db-wal  4120 at  8272  frame 3 (header + page)
# -> pread64  t.db-wal  4120 at 12392  frame 4 (header + page)
# ->    ... 6 more like this ...
# -> pread64  t.db-wal  4120 at 41232  frame 11 (header + page)
# -> fcntl    t.db-shm  F_SETLK  WR+UNLK byte 124 len 1 READ_LOCK(1)
# ->    ... 2 more like this ...
# -> fcntl    t.db-shm  F_SETLK  WR+UNLK byte 127 len 1 READ_LOCK(4)
# ->    sqlite3_log: recovered ... frames
# -> fcntl    t.db-shm  F_SETLK  F_UNLCK byte 121 len 2 CKPT+RECOVER
# -> fcntl    t.db-shm  F_SETLK  F_UNLCK byte 120 len 1 WRITE
# -> fcntl    t.db-shm  F_SETLK  F_RDLCK byte 124 len 1 READ_LOCK(1)
# -> pread64  t.db      4096 at     0  page 1
# -> fcntl    t.db-shm  F_SETLK  F_UNLCK byte 124 len 1 READ_LOCK(1)
# -> fcntl    t.db-shm  F_SETLK  F_RDLCK byte 124 len 1 READ_LOCK(1)
# -> pread64  t.db      4096 at  4096  page 2
# -> pread64  t.db-wal  4096 at 12416  page image of frame 4
# -> pread64  t.db-wal  4096 at  4176  page image of frame 2
# -> pread64  t.db-wal  4096 at  8296  page image of frame 3
# -> fcntl    t.db-shm  F_SETLK  F_UNLCK byte 124 len 1 READ_LOCK(1)
# ->    (reader prints its rows; then sqlite3_close)
# -> fcntl    t.db-shm  F_SETLK  F_RDLCK byte 124 len 1 READ_LOCK(1)
# -> fcntl    t.db-shm  F_SETLK  F_UNLCK byte 124 len 1 READ_LOCK(1)
# -> fcntl    t.db-shm  F_GETLK  F_UNLCK byte 128 len 1 DMS
# -> fcntl    t.db      F_SETLK  F_WRLCK byte 1073741826 len 510 SHARED range
# -> fdatasync t.db-wal
# -> fdatasync (directory)
# -> pread64  t.db-wal  4096 at 12416  page image of frame 4
# -> pwrite64 t.db      4096 at  8192  page 3
# -> pread64  t.db-wal  4096 at  4176  page image of frame 2
# -> pwrite64 t.db      4096 at 12288  page 4
# -> pread64  t.db-wal  4096 at  8296  page image of frame 3
# -> pwrite64 t.db      4096 at 16384  page 5
# -> ftruncate t.db     to 20480 bytes
# -> fdatasync t.db
# -> unlink   t.db-shm
# -> unlink   t.db-wal
# -> fcntl    t.db      F_SETLK  F_UNLCK byte 1073741824 len 2 PENDING+RESERVED
# -> fcntl    t.db      F_SETLK  F_UNLCK byte 0 len 0 all
# -> == reader output
# -> open: rc 0
# -> sqlite3_log code 283: recovered 4 frames from WAL file t.db-wal
# -> query: rc 0
# -> rows: 1:T1 2:T3 3:ba 9:T2 17:T2, count(*) 20
# -> visible: T1 T2 T3
# -> -- first query done
# -> -shm: size 32768, iVersion 3007000, iChange 0, isInit 1, bigEndCksum 0, szPage 4096
# -> -shm: mxFrame 4, nPage 5, salts 6b11923f 840fb483, copy 2 == copy 1: yes
# -> -shm: nBackfill 0, aReadMark[0..4] 0 4 unused unused unused, nBackfillAttempted 4
# -> integrity_check: ok
# -> -- close
# -> == after close: t.db
```

</details>

Hình dưới xếp các frame của `-wal` sau crash, và cho thấy frame nào được dùng:

<p align="center">
  <img src="images/wal_recovery.svg" alt="File WAL sau crash có 11 frame. Frame 1 là commit frame của T1, frame 2 và 3 là T2 với commit frame 3, frame 4 là commit frame của T3. Frame 5 tới 11 là các page T4 spill ra, không có commit frame. Khôi phục đọc cả 11 frame, mọi frame đều hợp lệ, và đặt mxFrame bằng 4, commit frame hợp lệ cuối cùng. Dòng dưới là biến thể có một byte sai ở frame 2: khôi phục dừng ở frame 2, mxFrame bằng 1, chỉ T1 còn thấy được">
</p>

Trace của reader đi theo các bước sau:

- **Dựng lại `-shm`.** Sau SHARED lock trên file database, reader mở `-wal` và `-shm`. `F_GETLK` trên byte 128 trả `F_UNLCK`: không process nào khác dùng `-shm`. Reader lấy write lock trên DMS, cắt `-shm` về 3 byte, rồi hạ DMS về read lock. Số 3 được chọn tuỳ ý, chỉ cần nhỏ hơn header của `-shm`. Theo comment trong source, cắt về 3 thay vì 0 là để khi debug, người ta phân biệt được lần cắt hợp lệ của SQLite với lần cắt do một process lạ gây ra ([`os_unix.c` dòng 4897-4902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4897-L4902)). `-shm` mà writer để lại có `mxFrame` 4 và hoàn toàn đúng, nhưng vẫn bị bỏ. Quyết định chỉ dựa vào DMS lock, không dựa vào nội dung.
- **Nới `-shm`.** Reader lấy `WRITE`, rồi nới `-shm` từ 3 byte lên 32768 byte, đúng một vùng wal-index (mục 2.3). `unixShmMap()` nới file bằng cách ghi 1 byte vào cuối mỗi page 4096 byte mới, nên trace có $32768 / 4096 = 8$ lệnh `pwrite64` 1 byte. Theo comment trong source, chỉ ghi page cuối là đủ để nới file. Ghi mọi page mới buộc OS cấp chúng ngay, nên về sau truy cập qua mapping ít có khả năng bị SIGBUS hơn ([`os_unix.c` dòng 5167-5182](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5167-L5182)).
- **Đọc lại `-wal`.** Reader lấy `CKPT` và `RECOVER`, đọc header 32 byte và cả 11 frame. Số frame được đọc tính từ kích thước file: $(45352 - 32) / 4120 = 11$. Cả 11 frame đều hợp lệ, kể cả 7 frame của T4. Commit frame hợp lệ cuối cùng là frame 4, nên `mxFrame` bằng 4.
- **Đặt lại checkpoint và read mark.** `walIndexRecover()` đặt `nBackfill` về 0 và `nBackfillAttempted` bằng `mxFrame`. Rồi nó lần lượt lấy exclusive lock trên `READ_LOCK(1)` tới `READ_LOCK(4)`, ghi read mark của slot đó, rồi bỏ lock ([`wal.c` dòng 1578-1591](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1578-L1591)). Slot 1 nhận `mxFrame`, ba slot còn lại nhận giá trị unused. Đó là bốn dòng `WR+UNLK` trên byte 124 tới 127 của trace, mỗi dòng là một `F_WRLCK` rồi một `F_UNLCK` trên cùng byte.
- **Đọc theo snapshot mới.** Log ghi `recovered 4 frames`. Con số đó là `mxFrame`, không phải 11 frame đã đọc. Mã 283 là `SQLITE_NOTICE_RECOVER_WAL`, tức 27 cộng `1 << 8` ([`sqlite.h.in` dòng 575](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L575)). Page 3 được đọc từ frame 4, dù frame 5 cũng là page 3, vì frame 5 nằm sau `mxFrame`. Reader thấy T1, T2, T3, không thấy T4.
- **Checkpoint lúc đóng.** Reader là connection cuối, nên nó checkpoint trước khi đóng. Checkpoint sync `-wal` trước ([`wal.c` dòng 2276-2277](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2276-L2277)), rồi chép frame 4, 2, 3 về page 3, 4, 5.
- **Sync thư mục.** Lần sync `-wal` đó kéo theo `fdatasync (directory)`. Reader đã mở `-wal` với `O_CREAT`, và unix VFS gắn cờ `UNIXFILE_DIRSYNC` cho file journal hay WAL nào mở với cờ create ([`os_unix.c` dòng 6569-6573](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6569-L6573), [dòng 6777](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6777)). Lần sync đầu tiên của file đó sync luôn thư mục chứa nó, rồi xoá cờ ([`os_unix.c` dòng 3937-3953](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3937-L3953)). Trong trace, `fdatasync t.db-wal` ngay trước đó là lần sync `-wal` đầu tiên của reader.
- **Cắt file database và xoá file phụ.** Khi đã chép mọi frame tới `mxFrame`, checkpoint cắt file database về `nPage` page, tức $5 \cdot 4096 = 20480$ byte, rồi sync file đó ([`wal.c` dòng 2328-2333](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2328-L2333)). File vốn đã dài 20480 byte, nên lệnh cắt không đổi kích thước. Cuối cùng reader xoá `-shm` và `-wal`, và frame của T4 biến mất cùng `-wal`.

`-shm` được dựng lại có `iChange` 0, `nBackfill` 0 và `nBackfillAttempted` 4, slot 1 bằng `mxFrame` 4, slot 2-4 unused. `iChange` bằng 0 vì bước khôi phục bắt đầu từ một header toàn 0 và không đếm transaction. `nBackfillAttempted` là mức `nBackfill` cao nhất mà một checkpoint đã thử đạt tới ([`wal.c` dòng 348-353](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L348-L353)). Cặp 0 và 4 nói rằng không frame nào chắc chắn đã được chép về file database, nhưng mọi frame tới `mxFrame` đều có thể đã được chép.

Chương trình dưới đây dùng lại đúng trạng thái crash đó. Mỗi biến thể bắt đầu từ bản sao mới của ba file và đổi đúng một thứ. Reader mở database dưới `strace` để biết bước khôi phục đọc những byte nào của `-wal`, rồi in transaction nào còn thấy được, `mxFrame` và `nPage` được dựng lại, và kết quả `integrity_check`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# One bad frame ends the WAL. Same crash as walrec-crash.sh (T1-T3 committed,
# T4 spilled into the -wal but not committed, writer killed with kill -9).
# Each variant starts from fresh copies of t.db, -wal and -shm and changes
# exactly one thing; a fresh process then opens it (under strace, to see which
# WAL bytes recovery reads) and prints the visible transactions, the rebuilt
# mxFrame and nPage from -shm, and integrity_check.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash walrec-badframe.sh
set -e

# Reader: opens t.db in the current directory, reads known rows, prints the
# rebuilt wal-index header from the -shm file, runs integrity_check.
cat > rd.c <<'EOF'
#include "sqlite3.c"
#include <fcntl.h>
#include <unistd.h>

/* sqlite3_log() callback; absolute paths are cut to their last component */
static void log_cb(void *arg, int code, const char *msg){
  char out[600];
  int j = 0;
  const char *p = msg;
  (void)arg;
  while( *p && j<500 ){
    if( *p=='/' && (p==msg || p[-1]==' ') ){
      const char *e = p, *b;
      while( *e && *e!=' ' ) e++;
      b = e;
      while( b>p && b[-1]!='/' ) b--;
      while( b<e ) out[j++] = *b++;
      p = e;
    }else{
      out[j++] = *p++;
    }
  }
  out[j] = 0;
  printf("sqlite3_log code %d: %s\n", code, out);
}

/* -shm fields are in native byte order (little-endian here) */
static u32 le32(const unsigned char *a){
  return a[0] | (a[1]<<8) | (a[2]<<16) | ((u32)a[3]<<24);
}

int main(void){
  sqlite3 *db;
  sqlite3_stmt *st;
  int rc;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_config(SQLITE_CONFIG_LOG, log_cb, 0);
  rc = sqlite3_open_v2("t.db", &db, SQLITE_OPEN_READWRITE, 0);
  printf("open: rc %d\n", rc);
  /* first statement: reads the schema, so it starts the first read
  ** transaction, which runs WAL recovery */
  rc = sqlite3_prepare_v2(db,
    "SELECT (SELECT group_concat(id || ':' || substr(v, 1, 2), ' ') FROM t"
    " WHERE id IN (1, 2, 3, 9, 17)), (SELECT count(*) FROM t)", -1, &st, 0);
  if( rc==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW ){
    const char *r = (const char *)sqlite3_column_text(st, 0);
    int n = sqlite3_column_int(st, 1);
    char vis[32] = "";
    printf("query: rc 0\n");
    printf("rows: %s, count(*) %d\n", r, n);
    if( strstr(r, "1:T1") ) strcat(vis, " T1");
    if( strstr(r, "9:T2") && strstr(r, "17:T2") ) strcat(vis, " T2");
    if( strstr(r, "2:T3") ) strcat(vis, " T3");
    if( strstr(r, "3:T4") || n>20 ) strcat(vis, " T4");
    printf("visible:%s\n", vis[0] ? vis : " none");
  }else{
    rc = sqlite3_extended_errcode(db);
    printf("query: rc %d (%s): %s\n", rc, sqlite3_errstr(rc), sqlite3_errmsg(db));
  }
  sqlite3_finalize(st);
  printf("-- first query done\n");
  {
    /* WalIndexHdr copy 1 at 0, copy 2 at 48, WalCkptInfo at 96 */
    unsigned char a[136];
    int fd = open("t.db-shm", O_RDONLY);
    off_t sz = lseek(fd, 0, SEEK_END);
    int i;
    if( fd<0 || pread(fd, a, sizeof(a), 0)!=(ssize_t)sizeof(a) ){
      printf("-shm: cannot read 136 bytes (size %lld)\n", (long long)sz);
    }else{
      printf("-shm: size %lld, iVersion %u, iChange %u, isInit %u, bigEndCksum %u,"
             " szPage %u\n", (long long)sz, le32(a), le32(a+8), a[12], a[13],
             a[14] | (a[15]<<8));
      printf("-shm: mxFrame %u, nPage %u, salts %02x%02x%02x%02x %02x%02x%02x%02x,"
             " copy 2 == copy 1: %s\n", le32(a+16), le32(a+20),
             a[32], a[33], a[34], a[35], a[36], a[37], a[38], a[39],
             memcmp(a, a+48, 48)==0 ? "yes" : "no");
      printf("-shm: nBackfill %u, aReadMark[0..4]", le32(a+96));
      for(i=0; i<5; i++){
        u32 m = le32(a+100+4*i);
        if( m==0xffffffff ) printf(" unused"); else printf(" %u", m);
      }
      printf(", nBackfillAttempted %u\n", le32(a+128));
    }
    if( fd>=0 ) close(fd);
  }
  rc = sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &st, 0);
  if( rc==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW ){
    printf("integrity_check: %s\n", sqlite3_column_text(st, 0));
  }else{
    rc = sqlite3_extended_errcode(db);
    printf("integrity_check: rc %d (%s)\n", rc, sqlite3_errstr(rc));
  }
  sqlite3_finalize(st);
  printf("-- close\n");
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 rd.c -lm -o rd

# Writer. Base table (20 rows of 500 bytes, pages 2-5) in rollback mode, then
# WAL. T1 changes id 1 (page 3), T2 ids 9 and 17 (pages 4 and 5), T3 id 2
# (page 3 again). T4 changes id 3 and inserts 100 rows; cache_size=10 makes
# the pager spill dirty pages into the WAL before any commit. The writer then
# kills itself: .shell runs "sh -c", whose parent ($PPID) is sqlite3.
mkdir w && cd w
sqlite3 t.db > ../writer.out <<'SQL' &
.testctrl prng_seed 7
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<20)
INSERT INTO t SELECT i, printf('base%0496d', i) FROM s;
PRAGMA journal_mode=WAL;
PRAGMA synchronous=FULL;
PRAGMA cache_size=10;
SELECT 'journal_mode = ' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous = ' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
SELECT 'page_size = ' || page_size FROM pragma_page_size;
SELECT 'cache_size = ' || cache_size FROM pragma_cache_size;
.shell cp t.db base.db
UPDATE t SET v = printf('T1--%0496d', 1) WHERE id = 1;
.shell cp t.db-wal T1.wal
BEGIN;
UPDATE t SET v = printf('T2--%0496d', 9) WHERE id = 9;
UPDATE t SET v = printf('T2--%0496d', 17) WHERE id = 17;
COMMIT;
.shell cp t.db-wal T2.wal
UPDATE t SET v = printf('T3--%0496d', 2) WHERE id = 2;
.shell cp t.db-wal T3.wal
BEGIN;
UPDATE t SET v = printf('T4--%0496d', 3) WHERE id = 3;
WITH RECURSIVE s(i) AS (SELECT 21 UNION ALL SELECT i+1 FROM s WHERE i<120)
INSERT INTO t SELECT i, printf('T4--%0496d', i) FROM s;
.shell kill -9 $PPID
SELECT 'not reached';
SQL
pid=$!
{ wait $pid; st=$?; } 2>/dev/null || true
cd ..
cat writer.out
echo "writer exit status $st (128 + 9 = SIGKILL)"
mkdir crash
cp w/t.db w/t.db-wal w/t.db-shm crash/

sha() { sha256sum "$1" | cut -c1-16; }
echo "crash/t.db-wal sha256 $(sha crash/t.db-wal), crash/t.db sha256 $(sha crash/t.db)"
if cmp -s crash/t.db w/base.db; then same=yes; else same=no; fi
echo "t.db == t.db before T1 (no checkpoint wrote it): $same"

# Each variant gets its own directory with fresh copies and one change.
# Offsets: frame f starts at 32 + (f-1)*4120; 24-byte frame header, then
# the 4096-byte page image. WAL header fields are big-endian u32.
python3 -I - <<'PY'
import os, shutil, struct

HDR, FRAME = 32, 4120
M = 0xffffffff

def cksum(buf, seed):
    # wal.c walChecksumBytes(), magic 0x377f0682: little-endian words
    s0, s1 = seed
    x = struct.unpack("<%dI" % (len(buf) // 4), buf)
    for i in range(0, len(x), 2):
        s0 = (s0 + x[i] + s1) & M
        s1 = (s1 + x[i + 1] + s0) & M
    return s0, s1

def frame_off(f):
    return HDR + (f - 1) * FRAME

def variant(name, files, change=None, note=None):
    os.mkdir(name)
    for f in files:
        shutil.copy("crash/" + f, name + "/" + f)
    if change:
        p = name + "/t.db-wal"
        b = bytearray(open(p, "rb").read())
        note = change(b)
        open(p, "wb").write(b)
    print("%-3s %s" % (name, note))

ALL = ("t.db", "t.db-wal", "t.db-shm")

def flip_t2_page(b):
    off = frame_off(2) + 24 + 100
    old = b[off]
    b[off] ^= 0x01
    return ("frame 2 (T2, page 4), page byte 100 at file offset %d: %02x -> %02x"
            % (off, old, b[off]))

def t3_salt(b):
    off = frame_off(4) + 8
    old = struct.unpack(">I", b[off:off + 4])[0]
    b[off:off + 4] = struct.pack(">I", (old + 1) & M)
    return ("frame 4 (T3, page 3), salt-1 at file offset %d: %08x -> %08x"
            % (off, old, (old + 1) & M))

def hdr_cksum(b):
    old = struct.unpack(">I", b[24:28])[0]
    b[24:28] = struct.pack(">I", old ^ 1)
    return "WAL header checksum-1 at offset 24: %08x -> %08x" % (old, old ^ 1)

def hdr_pagesize(b):
    old = struct.unpack(">I", b[8:12])[0]
    b[8:12] = struct.pack(">I", 4097)
    return "WAL header page size at offset 8: %d -> 4097 (not a power of two)" % old

def hdr_pagesize_cksum(b):
    old = struct.unpack(">I", b[8:12])[0]
    b[8:12] = struct.pack(">I", 4097)
    c = cksum(bytes(b[:24]), (0, 0))
    b[24:32] = struct.pack(">2I", *c)
    return ("WAL header page size %d -> 4097, header checksum recomputed: %08x %08x"
            % ((old,) + c))

def hdr_version(b):
    old = struct.unpack(">I", b[4:8])[0]
    b[4:8] = struct.pack(">I", 3007001)
    return "WAL header version at offset 4: %d -> 3007001" % old

def hdr_version_cksum(b):
    old = struct.unpack(">I", b[4:8])[0]
    b[4:8] = struct.pack(">I", 3007001)
    c = cksum(bytes(b[:24]), (0, 0))
    b[24:32] = struct.pack(">2I", *c)
    return ("WAL header version %d -> 3007001, header checksum recomputed: %08x %08x"
            % ((old,) + c))

def flip_t4_page(b):
    off = frame_off(5) + 24 + 100
    old = b[off]
    b[off] ^= 0x01
    return ("frame 5 (T4, page 3), page byte 100 at file offset %d: %02x -> %02x"
            % (off, old, b[off]))

variant("v0", ALL, note="no change (same state as walrec-crash)")
variant("v1", ALL, flip_t2_page)
variant("v2", ALL, t3_salt)
variant("v3", ALL, hdr_cksum)
variant("v4", ALL, hdr_pagesize)
variant("v4b", ALL, hdr_pagesize_cksum)
variant("v5a", ALL, hdr_version)
variant("v5b", ALL, hdr_version_cksum)
variant("v6", ("t.db", "t.db-wal"), note="-shm deleted (not copied)")
variant("v7", ("t.db", "t.db-shm"), note="-wal deleted (not copied)")
variant("v8", ALL, flip_t4_page)
PY

for v in v0 v1 v2 v3 v4 v4b v5a v5b v6 v7 v8; do
  (cd $v && strace -f -y -o ../$v.trace -e trace=pread64 ../rd > ../$v.out)
  echo "$v: $(ls $v | LC_ALL=C sort | xargs)" >> after-close.txt
done

python3 -I - <<'PY'
import re

VARIANTS = ("v0", "v1", "v2", "v3", "v4", "v4b", "v5a", "v5b", "v6", "v7", "v8")

def field(text, pat):
    m = re.search(pat, text)
    if m:
        return m.group(1)
    return "-"

print("var | WAL bytes read by recovery | isInit | mxFrame | nPage | nBackfill | visible  | integrity_check")
outs = {}
for v in VARIANTS:
    out = open(v + ".out").read()
    outs[v] = out
    frames, hdr = [], False
    for line in open(v + ".trace"):
        m = re.search(r"pread64\(\d+<[^>]*t\.db-wal>, .*, (\d+), (\d+)\) = ", line)
        if not m:
            continue
        ln, off = int(m.group(1)), int(m.group(2))
        if ln == 32 and off == 0:
            hdr = True
        elif ln == 4120:
            frames.append((off - 32) // 4120 + 1)
    if frames:
        rd = "header + frames %d-%d" % (frames[0], frames[-1])
    elif hdr:
        rd = "header only"
    else:
        rd = "nothing"
    vis = field(out, r"visible: ([^\n]*)")
    if vis == "-":
        vis = "error"
    print("%-3s | %-26s | %6s | %7s | %5s | %9s | %-8s | %s" % (
        v, rd, field(out, r"isInit (\d+)"), field(out, r"mxFrame (\d+)"), field(out, r"nPage (\d+)"),
        field(out, r"nBackfill (\d+)"), vis,
        field(out, r"integrity_check: ([^\n]*)")))
print("details (reader output):")
for v in VARIANTS:
    for line in outs[v].splitlines():
        if line.startswith(("rows:", "sqlite3_log", "query: rc 1")):
            print("  %-3s %s" % (v, line))
        if v == "v5b" and line.startswith("-shm: mxFrame"):
            print("  %-3s %s" % (v, line))
# The CANTOPEN log names a line of the amalgamation; print that line.
m = re.search(r"cannot open file at line (\d+)", outs["v5b"])
if m:
    src = open("sqlite3.c").read().split("\n")
    n = int(m.group(1))
    print("sqlite3.c line %d: %s" % (n - 1, src[n - 2].strip()))
    print("sqlite3.c line %d: %s" % (n, src[n - 1].strip()))
print("files left after the reader closed:")
for line in open("after-close.txt"):
    print("  " + line.rstrip())
if outs["v6"] == outs["v0"]:
    same = "yes"
else:
    same = "no"
print("v6 reader output == v0 reader output: %s" % same)
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash walrec-badframe.sh
# -> wal
# -> journal_mode = wal
# -> synchronous = 2 (2 = FULL)
# -> page_size = 4096
# -> cache_size = 10
# -> writer exit status 137 (128 + 9 = SIGKILL)
# -> crash/t.db-wal sha256 8297bf1d447e5d15, crash/t.db sha256 ea80344fc35e61ab
# -> t.db == t.db before T1 (no checkpoint wrote it): yes
# -> v0  no change (same state as walrec-crash)
# -> v1  frame 2 (T2, page 4), page byte 100 at file offset 4276: 30 -> 31
# -> v2  frame 4 (T3, page 3), salt-1 at file offset 12400: 6b11923f -> 6b119240
# -> v3  WAL header checksum-1 at offset 24: 1479147e -> 1479147f
# -> v4  WAL header page size at offset 8: 4096 -> 4097 (not a power of two)
# -> v4b WAL header page size 4096 -> 4097, header checksum recomputed: 1679147e 5314fba7
# -> v5a WAL header version at offset 4: 3007000 -> 3007001
# -> v5b WAL header version 3007000 -> 3007001, header checksum recomputed: 1779147e 5514fba7
# -> v6  -shm deleted (not copied)
# -> v7  -wal deleted (not copied)
# -> v8  frame 5 (T4, page 3), page byte 100 at file offset 16636: 30 -> 31
# -> var | WAL bytes read by recovery | isInit | mxFrame | nPage | nBackfill | visible  | integrity_check
# -> v0  | header + frames 1-11       |      1 |       4 |     5 |         0 | T1 T2 T3 | ok
# -> v1  | header + frames 1-2        |      1 |       1 |     5 |         0 | T1       | ok
# -> v2  | header + frames 1-4        |      1 |       3 |     5 |         0 | T1 T2    | ok
# -> v3  | header only                |      1 |       0 |     0 |         0 | none     | ok
# -> v4  | header only                |      1 |       0 |     0 |         0 | none     | ok
# -> v4b | header only                |      1 |       0 |     0 |         0 | none     | ok
# -> v5a | header only                |      1 |       0 |     0 |         0 | none     | ok
# -> v5b | header only                |      0 |       0 |     0 |         0 | error    | rc 14 (unable to open database file)
# -> v6  | header + frames 1-11       |      1 |       4 |     5 |         0 | T1 T2 T3 | ok
# -> v7  | nothing                    |      1 |       0 |     0 |         0 | none     | ok
# -> v8  | header + frames 1-5        |      1 |       4 |     5 |         0 | T1 T2 T3 | ok
# -> details (reader output):
# ->   v0  sqlite3_log code 283: recovered 4 frames from WAL file t.db-wal
# ->   v0  rows: 1:T1 2:T3 3:ba 9:T2 17:T2, count(*) 20
# ->   v1  sqlite3_log code 283: recovered 1 frames from WAL file t.db-wal
# ->   v1  rows: 1:T1 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v2  sqlite3_log code 283: recovered 3 frames from WAL file t.db-wal
# ->   v2  rows: 1:T1 2:ba 3:ba 9:T2 17:T2, count(*) 20
# ->   v3  rows: 1:ba 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v4  rows: 1:ba 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v4b rows: 1:ba 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v5a rows: 1:ba 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v5b sqlite3_log code 14: cannot open file at line 68991 of [bf7c7f3003]
# ->   v5b sqlite3_log code 14: unable to open database file in "SELECT (SELECT group_concat(id || ':' || substr(v, 1, 2), ' ') FROM t WHERE id IN (1, 2, 3, 9, 17)), (SELECT count(*) FROM t)"
# ->   v5b query: rc 14 (unable to open database file): unable to open database file
# ->   v5b -shm: mxFrame 0, nPage 0, salts 00000000 00000000, copy 2 == copy 1: no
# ->   v5b sqlite3_log code 14: cannot open file at line 68991 of [bf7c7f3003]
# ->   v5b sqlite3_log code 14: unable to open database file in "PRAGMA integrity_check"
# ->   v5b sqlite3_log code 14: cannot open file at line 68991 of [bf7c7f3003]
# ->   v6  sqlite3_log code 283: recovered 4 frames from WAL file t.db-wal
# ->   v6  rows: 1:T1 2:T3 3:ba 9:T2 17:T2, count(*) 20
# ->   v7  rows: 1:ba 2:ba 3:ba 9:ba 17:ba, count(*) 20
# ->   v8  sqlite3_log code 283: recovered 4 frames from WAL file t.db-wal
# ->   v8  rows: 1:T1 2:T3 3:ba 9:T2 17:T2, count(*) 20
# -> sqlite3.c line 68990: if( version!=WAL_MAX_VERSION ){
# -> sqlite3.c line 68991: rc = SQLITE_CANTOPEN_BKPT;
# -> files left after the reader closed:
# ->   v0: t.db
# ->   v1: t.db
# ->   v2: t.db
# ->   v3: t.db
# ->   v4: t.db
# ->   v4b: t.db
# ->   v5a: t.db
# ->   v5b: t.db t.db-shm t.db-wal
# ->   v6: t.db
# ->   v7: t.db
# ->   v8: t.db
# -> v6 reader output == v0 reader output: yes
```

</details>

Mỗi biến thể cho thấy một bước kiểm:

- **Một frame hỏng kết thúc log** (v1, v2). v1 đổi một byte trong page của frame 2. Checksum của frame 2 sai, khôi phục dừng ở đó, và `mxFrame` bằng 1. Chỉ T1 còn thấy được. Commit frame 3 của T2 và frame 4 của T3 còn nguyên nhưng không bao giờ được đọc. v2 đổi salt-1 của frame 4, frame bị loại ở bước so salt, và T3 mất.
- **Frame hỏng sau commit cuối không làm mất gì** (v8). Frame 5 của T4 sai checksum, nhưng `mxFrame` đã bằng 4 trước đó.
- **Header hỏng: log bị coi là rỗng, không báo lỗi** (v3, v4, v4b, v5a). Checksum header sai, hay page size 4097, làm khôi phục dừng ngay sau header với `mxFrame` 0. v4b tính lại checksum header mà vẫn vậy, nên riêng page size đã đủ quyết định. v5a chỉ đổi version, nhưng checksum header phủ cả byte 4-7 và được kiểm trước version, nên kết quả giống v3.
- **Version khác với checksum đúng: `SQLITE_CANTOPEN`** (v5b). Đây là log do một bản SQLite khác định dạng ghi. Mọi truy vấn trả lỗi 14, `-shm` không được dựng (`isInit` 0), và cả ba file ở lại. Số dòng 68991 trong log là dòng của amalgamation, tương ứng [`wal.c` dòng 1472-1473](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1472-L1473).
- **Mất `-shm` không mất gì** (v6). Output của reader giống hệt v0. `-shm` không chứa dữ liệu nào mà khôi phục cần.
- **Mất `-wal` là mất mọi commit chưa checkpoint** (v7). Database vẫn nhất quán và bằng bản trước T1, vì file database chỉ bị ghi bởi checkpoint, mà chưa có checkpoint nào chạy.

Khôi phục dừng ở frame hỏng đầu tiên vì cùng lý do như playback ở [journal.md mục 4.3](../journal/journal.md#43-kiểm-tra-khi-playback). Frame được ghi tuần tự, nên khi crash, frame ghi dở chỉ có thể là đuôi log. Checksum nối tiếp cũng làm mọi frame sau một frame hỏng không kiểm được nữa (mục 2.2).

> Ở v3, v4, v4b, v5a và v7, reader thấy database như chưa từng có T1, T2, T3, và không có mã lỗi nào. Khi nó đóng, checkpoint không chép gì và `-wal` bị xoá, nên các transaction đó mất hẳn. Gặp database WAL bị nghi hỏng thì chép cả ba file ra trước khi mở bằng một connection thường.

## 7. Sai lầm thường gặp

- **Xoá file `-wal` cho gọn sau crash.** Xoá `-wal` thì mất mọi commit chưa checkpoint, và không có lỗi nào báo điều đó (mục 6).
- **Chép file database mà bỏ `-wal`.** Commit chưa checkpoint chỉ nằm trong `-wal`, vì commit không ghi file database (mục 2.2, 4 và 6). Bản chép thiếu `-wal` mất các commit đó.
- **Dùng `integrity_check` để kết luận database không mất gì.** `integrity_check` chỉ kiểm database mà reader đang thấy có nhất quán không. Khi `-wal` mất hay có header sai checksum, reader chỉ thấy những gì checkpoint đã chép về file database. Phần đó vẫn nhất quán, nên `integrity_check` báo `ok` dù mọi commit chưa checkpoint đã mất (mục 6).
- **Để một transaction đọc mở lâu ở WAL mode.** Reader giữ mark của nó, checkpoint không chép qua mark đó, log không được ghi lại từ đầu, và `-wal` cứ dài thêm (mục 4, 5).
- **Mở database WAL nghi hỏng bằng một connection thường.** Header hỏng làm log bị coi là rỗng. Khi connection đó đóng, checkpoint không chép gì rồi xoá `-wal`, nên các commit trong đó mất hẳn. Chép cả ba file ra trước khi mở (mục 6).
- **Chạy checkpoint để `-wal` nhỏ lại.** `PASSIVE`, `FULL` và `RESTART` không cắt file. File chỉ nhỏ lại khi checkpoint `TRUNCATE`, khi connection cuối đóng, khi có `journal_size_limit`, hay khi rời WAL mode (mục 4).

## 8. Tóm tắt nhanh (cheat sheet)

- **Frame WAL** gồm header 24 byte và page. Frame $k$ bắt đầu ở $32 + (k - 1)(24 + P)$, với $P$ là page size. Commit frame có commit size khác 0. Checksum nối tiếp từ header tới frame cuối, và salt phải khớp header.
- **Wal-index** trong `-shm`: hai bản `WalIndexHdr` 48 byte, rồi `WalCkptInfo` với `nBackfill` và 5 read mark. Snapshot của reader là `mxFrame` lúc nó bắt đầu đọc.
- **Checkpoint** chép bản mới nhất của mỗi page, tới frame an toàn lớn nhất mà reader cho phép. Auto-checkpoint chạy `PASSIVE` khi log đạt 1000 frame. `PASSIVE`, `FULL` và `RESTART` không cắt `-wal`. File nhỏ lại khi checkpoint `TRUNCATE` ([`wal.c` dòng 2383-2384](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2383-L2384)), khi connection cuối đóng ([dòng 2528-2546](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2528-L2546)), ở commit đầu của một log mới nếu có `journal_size_limit` ([dòng 4216-4226](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4216-L4226)), và khi rời WAL mode ([`pager.c` dòng 7738-7745](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7738-L7745)).
- **Mode checkpoint**: `PASSIVE` không lấy lock `WRITE` và không chờ reader. `FULL` chờ tới khi `nBackfill` bằng `mxFrame`. `RESTART` đòi thêm không reader nào giữ slot 1-4. `TRUNCATE` như `RESTART`, rồi cắt `-wal` về 0 byte.
- **Ghi lại log từ đầu** (WAL reset): writer kế tiếp ghi lại từ frame 1 khi transaction đọc của nó nằm trên `READ_LOCK(0)`, `nBackfill` lớn hơn 0, và nó lock độc quyền được `READ_LOCK(1)` tới `READ_LOCK(4)`. Checkpoint sequence tăng 1, salt-1 tăng 1, salt-2 là số ngẫu nhiên mới. File `-wal` không bị cắt.
- **Khôi phục WAL** dựng lại `-shm` từ `-wal`, dừng ở frame hỏng đầu tiên, và giữ các frame tới commit frame hợp lệ cuối. Header `-wal` sai magic, sai page size hay sai checksum làm log bị coi là rỗng, không có lỗi. Version khác 3007000 mà checksum đúng thì trả `SQLITE_CANTOPEN`.

## 9. Nguồn tham khảo

- SQLite, *WAL-mode File Format*, truy cập 2026-12-08, mục 2.1 về wal-index header, mục 2.1.2 về `nBackfill`, mục 2.3.2 về WAL reset. [sqlite.org](https://www.sqlite.org/walformat.html)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`wal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c): định dạng `-wal` và `-shm`, checksum, reader và read mark, checkpoint, ghi lại log từ đầu, khôi phục.
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c) và [`pcache.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c): nhánh WAL của commit, danh sách page bẩn theo thứ tự số page, lock SHARED giữ qua transaction, checkpoint khi rời WAL mode.
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c): lock trên `-shm`, cắt và nới `-shm`, sync thư mục.
  - [`main.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c) và [`sqliteLimit.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteLimit.h): auto-checkpoint và ngưỡng mặc định của nó.
  - [`sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in): mode checkpoint, mã kết quả.
