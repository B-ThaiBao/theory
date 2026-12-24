# Page cache (SQLite)

> Note này đọc sau [btree.md](../btree/btree.md), phần tìm kiếm và chèn. Ở đây là tầng nằm ngay dưới B-tree: page cache giữ page nào trong bộ nhớ, page bẩn được ghi xuống file lúc nào, và mỗi lần cache trượt tốn gì. Note cũng dùng vài ý về rollback journal, WAL và lock. Mục 2.2 tóm tắt đúng phần cần dùng của [journal.md](../recovery/journal/journal.md), [wal.md](../recovery/wal/wal.md) và [locking.md](../concurrency/locking/locking.md).
>
> Điều đáng ngạc nhiên nhất: khi chèn 1 triệu khoá ngẫu nhiên vào một index, B-tree hỏi đúng 4586796 lần page, dù cache lớn hay nhỏ. Cache chỉ quyết định bao nhiêu lần hỏi phải đụng tới file. Với cache mặc định khoảng 2 MiB, lệnh đó ghi 1043880 page, gấp 48.85 lần số page của file cuối cùng. Với cache chứa được cả file, nó ghi đúng 21370 page, mỗi page của file một lần (mục 6).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, Intel Core Ultra 7 165H, gcc 11.4, Python 3.10, strace 5.16 và gdb 12.1. Filesystem gốc của máy đo là ZFS (OpenZFS 2.2.2). Trên ZFS, `read()` và `write()` đi qua cache riêng của ZFS, gọi là ARC, và không thêm page vào page cache của Linux ([`zpl_file.c` dòng 589-593](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c#L589-L593)). `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Lệnh trong note gọi CLI này theo tên, nên cần đặt nó vào PATH. Các chương trình C biên dịch thẳng amalgamation `sqlite3.c` của cùng phiên bản. Nhiều chương trình `#include "sqlite3.c"` để đọc trực tiếp cấu trúc bên trong page cache. Lab ở mục 2.3 chạy trong một VM có filesystem ext4, cấu hình ghi ở mục đó. Page dài 4096 byte nếu không ghi khác. Mọi lab chạy với `synchronous=FULL`, giá trị mặc định của SQLite ([`sqliteInt.h` dòng 1467-1469](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h#L1467-L1469)). Lab ở mục 5.3 in `PRAGMA synchronous` ra 2, tức FULL. Code của MetaDefender Drive (MDD) ở mục 8 là bản chép nguyên văn trong [`code/mdd/`](code/mdd/) và [`../storage/code/mdd/`](../storage/code/mdd/).

## 1. Ý chính cần nắm

> Page cache là tập page mà mỗi connection SQLite giữ trong bộ nhớ. Sách về DBMS gọi nó là buffer pool. B-tree chỉ đọc và sửa page qua cache. Page có sẵn trong cache là hit. Page chưa có là miss, và mặc định SQLite đọc nó bằng một lời gọi `pread64()` 4096 byte. Cache có giới hạn số page, tính từ `PRAGMA cache_size`. Khi cache đầy, page sạch lâu nhất chưa dùng tới bị thay thế (LRU). Page bẩn không bị thay thế cho tới khi sạch lại, tức được ghi xuống file hay được trả nội dung cũ khi rollback. Khi page bị ghim, gồm page bẩn và page đang được B-tree hay cursor giữ, chiếm 90% giới hạn, SQLite ghi bớt page bẩn xuống file ngay giữa transaction. Việc ghi đó gọi là spill.

- **Là gì**: một bảng băm theo số page, một danh sách LRU cho page sạch và một danh sách page bẩn. Mỗi connection có một bộ như vậy cho mỗi database nó mở, nên N connection tới cùng một file giữ N cache riêng (mục 7). Mặc định `cache_size=-2000`, tức giới hạn 483 page ở page 4096 byte, khoảng 2 MiB (mục 3).
- **Để làm gì**: giữ page dùng lại nhiều, như page gốc và page nhánh, để B-tree khỏi đọc lại. Giữ thay đổi của transaction trong bộ nhớ cho tới lúc commit (mục 4 và mục 5).
- **Vì sao cần hiểu**: miss có giá rất khác nhau. Trong VM đo ở mục 2.3, một miss tốn khoảng 1.3 µs khi file nằm sẵn trong page cache của kernel, và khoảng 42 µs khi kernel phải đọc thiết bị. Mỗi commit của một connection làm mọi connection khác mất cả cache ở read transaction kế tiếp, ở rollback journal lẫn WAL (mục 2.2). Bật mmap thì page lấy từ vùng map không vào cache và không được đếm là hit hay miss (mục 2.4). Spill ở rollback journal khoá cả database tới khi commit (mục 5.3). Chèn ngẫu nhiên vào index lớn hơn cache ghi mỗi page lá của index trung bình 91.5 lần (mục 6).

## 2. Hai tầng cache

Page cache của SQLite nằm trong process và thuộc về một connection. Bên dưới nó là page cache của hệ điều hành, nằm trong kernel và dùng chung cho mọi process. Hình dưới cho thấy một lần đọc page đi qua hai tầng đó. Đường liền là đường mặc định. Đường nét đứt là đường đọc khi bật memory-mapped I/O (mục 2.4):

<p align="center">
  <img src="images/cache_layers.svg" alt="Một lần đọc page: B-tree gọi getAndInitPage, pager tìm page trong page cache của connection. Hit thì trả page ngay. Miss thì readDbPage, unixRead, pread64 đọc 4096 byte tại offset (P - 1) nhân 4096 từ page cache của hệ điều hành, chỉ khi kernel cũng chưa có page mới đọc đĩa. Khi mmap_size lớn hơn 0, page 2 trở đi lấy thẳng từ vùng map, tức page của kernel, không qua pread64">
</p>

> Miss của SQLite không có nghĩa là đọc đĩa. Nếu page của file còn trong page cache của kernel, miss chỉ tốn một lời gọi hệ thống và một lần chép 4096 byte.

### 2.1. Đường đọc một page

B-tree lấy page qua `getAndInitPage()`, hàm này gọi `sqlite3PagerGet()` ([`btree.c` dòng 2394](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2394)). Với `mmap_size=0`, việc lấy page do `getPageNormal()` của pager làm. Bảng dưới đi theo một lần lấy page số P:

<div align="center">

| Bước | Hàm | Việc làm | Nguồn |
|---:|:---|:---|:---|
| 1 | `getPageNormal()` | P bằng 0 thì trả `SQLITE_CORRUPT` | [`pager.c` dòng 5597](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5597) |
| 2 | `sqlite3PcacheFetch()` | Tìm P trong page cache (mục 4.2) | [`pager.c` dòng 5598-5607](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5598-L5607) |
| 3 | `getPageNormal()` | Page đã có nội dung: tăng bộ đếm HIT, trả về, không gọi hệ điều hành | [`pager.c` dòng 5613-5619](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5613-L5619) |
| 4 | `getPageNormal()` | P nằm sau cuối file: ghi 0 vào bộ đệm, không đọc, không tính MISS | [`pager.c` dòng 5635-5662](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5635-L5662) |
| 5 | `getPageNormal()` | Còn lại: tăng bộ đếm MISS, gọi `readDbPage()` | [`pager.c` dòng 5663-5666](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5663-L5666) |
| 6 | `readDbPage()` | WAL có frame của P thì đọc frame. Không thì đọc 4096 byte tại offset (P - 1) · 4096 | [`pager.c` dòng 3077-3091](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3077-L3091) |
| 7 | `unixRead()` | Có vùng map thì chép từ vùng map. Không thì gọi `seekAndRead()` | [`os_unix.c` dòng 3533-3550](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3533-L3550) |
| 8 | `seekAndRead()` | Gọi `pread64()` khi build có `HAVE_PREAD64` và `HAVE_PWRITE64` | [`os_unix.c` dòng 3472-3478](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3472-L3478), [dòng 74-85](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L74-L85) |

</div>

HIT và MISS là hai phần tử của mảng `aStat` trong pager. CLI in chúng khi bật `.stats on`, ở các dòng `Page cache hits` và `Page cache misses`. CLI đọc chúng kèm cờ reset sau mỗi lệnh ([`shell.c.in` dòng 2883-2887](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L2883-L2887)), và pager đưa hai bộ đếm về 0 khi được hỏi kèm cờ đó ([`pager.c` dòng 6917-6946](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6917-L6946)). Vì vậy số in ra là của riêng lệnh vừa chạy.

Chương trình dưới đây kiểm bảng trên bằng hai lượt chạy cùng một phiên CLI. Lượt 1 chạy dưới `strace` và in các lời gọi hệ thống tới file database và journal. Lượt 2 chạy trong gdb, với `dprintf` ở đầu `getPageNormal()` và `readDbPage()`. Mỗi lần pager được hỏi một page, gdb in số page, kèm `MISS` nếu sau đó có `readDbPage()`, hay `HIT` nếu không. Bảng `t` có 200000 row, sâu 3 tầng. Phiên tra rowid 100000 bốn lần: (a) lần đầu, (b) lặp lại ngay, (c) sau khi một process khác sửa rowid 1, (d) sau khi process đó chạy lại đúng lệnh sửa cũ. Lệnh `bash p1-read-path.sh wal` chạy lại lượt 1 trên database ở WAL mode, dùng ở mục 2.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Read path of one page in SQLite 3.53.4 (rollback journal, no mmap):
# every page-cache MISS is one pread64 of 4096 bytes, a HIT makes no system
# call, a change made by another process drops the cache, and a rewrite of
# the same bytes changes nothing. With the argument "wal" the same session
# runs on a database in WAL mode (strace and .stats only), in ./wal.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p1-read-path.sh
#   bash p1-read-path.sh wal
set -e
export LC_ALL=C
R=100000
MODE=${1:-rollback}
if [ "$MODE" = wal ]; then mkdir wal; cd wal; fi

sqlite3 t.db <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)
INSERT INTO t SELECT i, zeroblob(100) FROM c;
SQL
cp t.db t0.db
# page -> role, used to label the trace
sqlite3 t.db "SELECT pageno, CASE WHEN path='/' THEN 'root of t'
  WHEN pagetype='leaf' THEN 'leaf of t' ELSE 'interior of t' END
  FROM dbstat WHERE name='t'" | tr '|' ' ' > roles.txt
echo "1 sqlite_schema" >> roles.txt

if [ "$MODE" = wal ]; then
echo "## journal_mode: $(sqlite3 t.db 'PRAGMA journal_mode=WAL')"
# wal-index header (first copy, native u32) at the start of t.db-shm:
# iChange at byte 8, mxFrame at 16, nPage at 20; nBackfill at byte 96.
cat > shm.sh <<'SH'
set -- $(od -A n -t u4 -j 8 -N 92 t.db-shm)
printf 'wal-index: iChange %d mxFrame %d nPage %d nBackfill %d\n' $1 $3 $4 ${23}
SH
SHM=".shell sh shm.sh"
END=".print == (z) end of input, the CLI closes the database"
else
SHM=""
END=""
echo "## tree of t (dbstat)"
sqlite3 t.db <<SQL
SELECT 'level ' || ((length(path)-1)/4+1) || ': pages ' || count(*)
  FROM dbstat WHERE name='t' GROUP BY length(path) ORDER BY length(path);
SELECT 'pages of t: ' || count(*) FROM dbstat WHERE name='t';
SELECT 'pages in file: ' || page_count FROM pragma_page_count();
WITH leaf AS (
  SELECT pageno, path, ncell, sum(ncell) OVER (ORDER BY path) AS hi
    FROM dbstat WHERE name='t' AND pagetype='leaf')
SELECT 'rowid $R: root ' || (SELECT pageno FROM dbstat WHERE name='t' AND path='/')
    || ' -> interior ' || (SELECT pageno FROM dbstat
                            WHERE name='t' AND path=substr(leaf.path,1,5))
    || ' -> leaf ' || pageno || ' (rowids ' || (hi-ncell+1) || '..' || hi || ')'
  FROM leaf WHERE hi-ncell < $R AND $R <= hi;
SQL

echo "## compile options (PREAD, MMAP, CACHE) and build config"
sqlite3 t.db "PRAGMA compile_options" | grep -E 'PREAD|MMAP|CACHE' || true
grep -h -E 'define HAVE_P(READ|WRITE)64' "$(dirname "$(command -v sqlite3)")/sqlite_cfg.h"
fi

cat > in.sql <<SQL
.stats on
.print == (a) lookup rowid $R
SELECT length(v) FROM t WHERE id=$R;
.print == (b) same lookup again
SELECT length(v) FROM t WHERE id=$R;
.print == (c) child process updates rowid 1, then same lookup
$SHM
.shell sqlite3 t.db "UPDATE t SET v=zeroblob(99)||x'01' WHERE id=1"
$SHM
SELECT length(v) FROM t WHERE id=$R;
.print == (d) child repeats the same UPDATE, then same lookup
.shell sqlite3 t.db "UPDATE t SET v=zeroblob(99)||x'01' WHERE id=1"
$SHM
SELECT length(v) FROM t WHERE id=$R;
$END
SQL

# Print the traced calls on the database file (and its journal, WAL and
# shared-memory files) with base names only. -x prints binary buffers in
# hex, so the change counter (4 bytes, big-endian, file offset 24) and the
# page number in a WAL frame header (4 bytes, big-endian, frame offset 0)
# can be decoded from every read or write that covers them. A WAL frame is
# a 24-byte header and one 4096-byte page; frame k starts at byte
# 32 + (k-1)*4120 of t.db-wal.
cat > show.awk <<'AWK'
function byte(s, k) {                       # k-th byte of "\x53\x51..."
  return 16 * (index("0123456789abcdef", substr(s, 4 * k + 3, 1)) - 1) \
            + (index("0123456789abcdef", substr(s, 4 * k + 4, 1)) - 1)
}
function counter(s, skip,   k, v) {         # 4-byte big-endian at byte skip
  v = 0
  for (k = skip; k < skip + 4; k++) v = v * 256 + byte(s, k)
  return v
}
function flushj() {                # one line per run of journal or -shm calls
  if (jn) printf "%s t.db-journal: %s\n", jwho, jtxt
  if (sn) printf "%s pwrite64 t.db-shm     size    1 offset %8d .. %d, %d writes\n", swho, s0, s1, sn
  jn = 0; jtxt = ""; sn = 0
}
BEGIN { print "== startup (before the first statement)" }
NR == FNR { r = $1; $1 = ""; role[r] = substr($0, 2); next }
/^[0-9]+ / && main == "" { main = $1 }
$2 ~ /^execve\(/ { if ($0 ~ /\/od"/) tool[$1] = 1; next }   # shm.sh readers
$1 in tool { next }
{ who = ($1 == main) ? "main " : "child" }
$2 ~ /^write\(1</ {
  match($0, /"(== |wal-index)[^"]*\\n"/)
  if (RSTART) { flushj(); print substr($0, RSTART + 1, RLENGTH - 4) }
  next
}
$2 ~ /^pread64/ && $0 !~ /\/t\.db(-journal|-wal|-shm)?>/ {    # reads of other files
  o = $2; sub(/>.*/, "", o); sub(/.*\//, "", o); other[o]++; opid[$1] = 1
  next
}
$2 ~ /^munmap\(/ {                           # munmap of a mapping seen below
  a1 = $2; sub(/^munmap\(/, "", a1); sub(/,$/, "", a1)
  if (($1 " " a1) in maplen) {
    flushj(); printf "%s %-8s %-12s length %d\n", who, "munmap", mapf[$1 " " a1], maplen[$1 " " a1]
    delete maplen[$1 " " a1]
  }
  next
}
$0 !~ /\/t\.db(-journal|-wal|-shm)?>/ { next }
{
  f = "t.db"
  if (match($0, /\/t\.db-(journal|wal|shm)>/)) f = substr($0, RSTART + 1, RLENGTH - 2)
  call = $2; sub(/\(.*/, "", call)
}
call == "mmap" {
  flushj(); split($0, a, ", "); maplen[$1 " " $NF] = a[2]; mapf[$1 " " $NF] = f
  printf "%s %-8s %-12s length %d %s %s\n", who, call, f, a[2], a[3], a[4]
  next
}
call == "read" {                             # stdio read (fopen + fread)
  if (f == "t.db") {
    n = split($0, a, ", "); sz = a[n]; sub(/\).*/, "", sz)
    flushj(); printf "%s %-8s %-12s size %4d returned %d  stdio buffer of fread\n", who, call, f, sz, $NF
  }
  next
}
call == "openat" {
  flushj(); match($0, /O_[A-Z_|]+/)
  printf "%s %-8s %-12s %s\n", who, call, f, substr($0, RSTART, RLENGTH)
  next
}
call == "pread64" || call == "pwrite64" {
  match($0, /"[^"]*"/); buf = substr($0, RSTART + 1, RLENGTH - 2)
  n = split($0, a, ", "); off = a[n]; sub(/\).*/, "", off); sz = a[n - 1]
  what = ""
  if (f == "t.db") {
    flushj()
    if (sz == 100 && off == 0)      what = "database header, counter " counter(buf, 24)
    else if (sz == 16 && off == 24) what = "16 bytes at 24, counter " counter(buf, 0)
    else if (sz == 4096) {
      p = off / 4096 + 1; what = "page " p ": " role[p]
      if (p == 1) what = what ", counter " counter(buf, 24)
    }
    printf "%s %-8s %-12s size %4d offset %8d  %s\n", who, call, f, sz, off, what
  } else if (f == "t.db-wal") {
    flushj()
    if (sz == 32 && off == 0) what = "WAL header"
    else if (sz == 24 && (off - 32) % 4120 == 0) {
      k = (off - 32) / 4120 + 1; fpg[k] = counter(buf, 0)
      what = "frame " k " header: page " fpg[k] ", commit size " counter(buf, 4)
    } else if (sz == 4096 && (off - 56) % 4120 == 0) {
      k = (off - 56) / 4120 + 1; what = "frame " k " data: page " fpg[k] ": " role[fpg[k]]
    }
    printf "%s %-8s %-12s size %4d offset %8d  %s\n", who, call, f, sz, off, what
  } else if (f == "t.db-shm" && call == "pwrite64" && sz == 1) {
    if (sn == 0) { swho = who; s0 = off }
    s1 = off; sn++
  } else if (f == "t.db-shm") {
    flushj(); printf "%s %-8s %-12s size %4d offset %8d\n", who, call, f, sz, off
  } else {
    jwho = who; jn++
    jtxt = jtxt (jtxt == "" ? "" : ", ") call " " sz "@" off
  }
  next
}
END {
  flushj()
  for (p in opid) np++
  for (o in other) printf "pread64 on other files: %s %d calls in %d processes\n", o, other[o], np
}
AWK

echo "## pass 1: strace of one sqlite3 process (and the .shell child)"
strace -f -y -x -s 64 -o trace.txt \
  -e trace=execve,openat,read,pread64,pwrite64,mmap,munmap,write \
  sqlite3 t.db < in.sql > out.txt
awk -f show.awk roles.txt trace.txt
echo "mmap/munmap calls on t.db: $(grep -c -E '^[0-9]+ mmap\(.*/t\.db>' trace.txt || true)"

echo "## .stats per statement (main process)"
awk '/^== /{ s = $2; o[++n] = s } /Page cache (hits|misses)/{ v[s] = v[s] " " $3 " " $4 }
     END{ for (i = 1; i <= n; i++) if (o[i] in v) print o[i] v[o[i]] }' out.txt

if [ "$MODE" = wal ]; then exit 0; fi
echo "## pass 2: page requests (gdb, same session on a fresh copy of the database)"
cp t0.db t.db
gdb -q -batch -ex 'set pagination off' \
  -ex 'dprintf *getPageNormal,"GET %d\n",$rsi' \
  -ex 'dprintf *readDbPage,"READ\n"' \
  -ex 'dprintf *shell_exec,"SQL\n"' \
  -ex 'run t.db < in.sql > /dev/null' "$(command -v sqlite3)" 2>/dev/null |
awk 'function flush() { if (g != "") out = out " " g ":HIT"; g = "" }
     /^GET /  { flush(); g = $2 }
     /^READ/  { out = out " " g ":MISS"; g = "" }
     /^SQL/   { flush(); print lbl[n++] out; out = "" }
     BEGIN    { split("startup probe:|(a)|(b)|(c)|(d)", lbl, "|"); n = 1 }
     END      { flush(); print lbl[n] out }'
```

</details>

<details>
<summary>Output</summary>

```bash
bash p1-read-path.sh
# -> ## tree of t (dbstat)
# -> level 1: pages 1
# -> level 2: pages 14
# -> level 3: pages 5406
# -> pages of t: 5421
# -> pages in file: 5422
# -> rowid 100000: root 2 -> interior 2616 -> leaf 2712 (rowids 99975..100011)
# -> ## compile options (PREAD, MMAP, CACHE) and build config
# -> DEFAULT_CACHE_SIZE=-2000
# -> DEFAULT_MMAP_SIZE=0
# -> DEFAULT_PCACHE_INITSZ=20
# -> MAX_MMAP_SIZE=0x7fff0000
# -> #define HAVE_PREAD64 1
# -> #define HAVE_PWRITE64 1
# -> ## pass 1: strace of one sqlite3 process (and the .shell child)
# -> == startup (before the first statement)
# -> main  openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db         size  100 offset        0  database header, counter 2
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 2
# -> main  pread64  t.db         size   16 offset       24  16 bytes at 24, counter 2
# -> main  openat   t.db         O_RDONLY
# -> main  read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> main  openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db         size  100 offset        0  database header, counter 2
# -> == (a) lookup rowid 100000
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 2
# -> main  pread64  t.db         size   16 offset       24  16 bytes at 24, counter 2
# -> main  pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> main  pread64  t.db         size 4096 offset 10711040  page 2616: interior of t
# -> main  pread64  t.db         size 4096 offset 11104256  page 2712: leaf of t
# -> == (b) same lookup again
# -> main  pread64  t.db         size   16 offset       24  16 bytes at 24, counter 2
# -> == (c) child process updates rowid 1, then same lookup
# -> child openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 2
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 2
# -> child pread64  t.db         size   16 offset       24  16 bytes at 24, counter 2
# -> child openat   t.db         O_RDONLY
# -> child read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> child openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 2
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 2
# -> child pread64  t.db         size   16 offset       24  16 bytes at 24, counter 2
# -> child pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> child pread64  t.db         size 4096 offset  2076672  page 508: interior of t
# -> child pread64  t.db         size 4096 offset     8192  page 3: leaf of t
# -> child openat   t.db-journal O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child t.db-journal: pwrite64 512@0, pwrite64 4@512, pwrite64 4096@516, pwrite64 4@4612, pwrite64 4@4616, pwrite64 4096@4620, pwrite64 4@8716, pread64 8@9216, pwrite64 12@0
# -> child pwrite64 t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child pwrite64 t.db         size 4096 offset     8192  page 3: leaf of t
# -> main  pread64  t.db         size   16 offset       24  16 bytes at 24, counter 3
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> main  pread64  t.db         size 4096 offset 10711040  page 2616: interior of t
# -> main  pread64  t.db         size 4096 offset 11104256  page 2712: leaf of t
# -> == (d) child repeats the same UPDATE, then same lookup
# -> child openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child pread64  t.db         size   16 offset       24  16 bytes at 24, counter 3
# -> child openat   t.db         O_RDONLY
# -> child read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> child openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child pread64  t.db         size   16 offset       24  16 bytes at 24, counter 3
# -> child pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> child pread64  t.db         size 4096 offset  2076672  page 508: interior of t
# -> child pread64  t.db         size 4096 offset     8192  page 3: leaf of t
# -> main  pread64  t.db         size   16 offset       24  16 bytes at 24, counter 3
# -> pread64 on other files: libc.so.6 20 calls in 5 processes
# -> mmap/munmap calls on t.db: 0
# -> ## .stats per statement (main process)
# -> (a) hits: 2 misses: 4
# -> (b) hits: 4 misses: 0
# -> (c) hits: 0 misses: 4
# -> (d) hits: 4 misses: 0
# -> ## pass 2: page requests (gdb, same session on a fresh copy of the database)
# -> startup probe: 1:MISS 1:HIT 1:HIT 1:HIT
# -> (a) 1:MISS 1:HIT 1:HIT 2:MISS 2616:MISS 2712:MISS
# -> (b) 1:HIT 2:HIT 2616:HIT 2712:HIT
# -> (c) 1:MISS 2:MISS 2616:MISS 2712:MISS
# -> (d) 1:HIT 2:HIT 2616:HIT 2712:HIT
bash p1-read-path.sh wal
# -> ## journal_mode: wal
# -> ## pass 1: strace of one sqlite3 process (and the .shell child)
# -> == startup (before the first statement)
# -> main  openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db         size  100 offset        0  database header, counter 3
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  pwrite64 t.db-shm     size    1 offset     4095 .. 32767, 8 writes
# -> main  mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  munmap   t.db-shm     length 32768
# -> main  openat   t.db         O_RDONLY
# -> main  read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> main  openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db         size  100 offset        0  database header, counter 3
# -> == (a) lookup rowid 100000
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  pwrite64 t.db-shm     size    1 offset     4095 .. 32767, 8 writes
# -> main  mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> main  pread64  t.db         size 4096 offset 10711040  page 2616: interior of t
# -> main  pread64  t.db         size 4096 offset 11104256  page 2712: leaf of t
# -> == (b) same lookup again
# -> == (c) child process updates rowid 1, then same lookup
# -> wal-index: iChange 0 mxFrame 0 nPage 0 nBackfill 0
# -> child openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child munmap   t.db-shm     length 32768
# -> child openat   t.db         O_RDONLY
# -> child read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> child openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> child pread64  t.db         size 4096 offset  2076672  page 508: interior of t
# -> child pread64  t.db         size 4096 offset     8192  page 3: leaf of t
# -> child pwrite64 t.db-wal     size   32 offset        0  WAL header
# -> child pwrite64 t.db-wal     size   24 offset       32  frame 1 header: page 3, commit size 5422
# -> child pwrite64 t.db-wal     size 4096 offset       56  frame 1 data: page 3: leaf of t
# -> child munmap   t.db-shm     length 32768
# -> wal-index: iChange 1 mxFrame 1 nPage 5422 nBackfill 0
# -> main  pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> main  pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> main  pread64  t.db         size 4096 offset 10711040  page 2616: interior of t
# -> main  pread64  t.db         size 4096 offset 11104256  page 2712: leaf of t
# -> == (d) child repeats the same UPDATE, then same lookup
# -> child openat   t.db         O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child munmap   t.db-shm     length 32768
# -> child openat   t.db         O_RDONLY
# -> child read     t.db         size 8192 returned 8192  stdio buffer of fread
# -> child openat   t.db         O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child pread64  t.db         size  100 offset        0  database header, counter 3
# -> child openat   t.db-wal     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child openat   t.db-shm     O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> child mmap     t.db-shm     length 32768 PROT_READ|PROT_WRITE MAP_SHARED
# -> child pread64  t.db         size 4096 offset        0  page 1: sqlite_schema, counter 3
# -> child pread64  t.db         size 4096 offset     4096  page 2: root of t
# -> child pread64  t.db         size 4096 offset  2076672  page 508: interior of t
# -> child pread64  t.db-wal     size 4096 offset       56  frame 1 data: page 3: leaf of t
# -> child munmap   t.db-shm     length 32768
# -> wal-index: iChange 1 mxFrame 1 nPage 5422 nBackfill 0
# -> == (z) end of input, the CLI closes the database
# -> main  pread64  t.db-wal     size 4096 offset       56  frame 1 data: page 3: leaf of t
# -> main  pwrite64 t.db         size 4096 offset     8192  page 3: leaf of t
# -> main  munmap   t.db-shm     length 32768
# -> pread64 on other files: libc.so.6 44 calls in 11 processes
# -> mmap/munmap calls on t.db: 0
# -> ## .stats per statement (main process)
# -> (a) hits: 2 misses: 5
# -> (b) hits: 4 misses: 0
# -> (c) hits: 0 misses: 4
# -> (d) hits: 4 misses: 0
```

</details>

Mỗi dòng của lượt 1 gồm process (`main` là CLI, `child` là process con chạy qua `.shell`), lời gọi hệ thống, file, số byte, offset và nghĩa của lời gọi. Các lần `pread64()` tới `t.db` chia thành ba loại:

<div align="center">

| Số byte | Offset | Nghĩa | Ai đọc |
|---:|---:|:---|:---|
| 100 | 0 | Header của file, đọc khi mở database | `sqlite3PagerReadFileheader()`, gọi từ [`btree.c` dòng 2686](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2686) |
| 4096 | (P - 1) · 4096 | Một MISS của page P | `readDbPage()` |
| 16 | 24 | Kiểm file có đổi không, ở đầu mỗi read transaction (mục 2.2) | [`pager.c` dòng 5456](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5456) |

</div>

Output cho thấy ba điều:

- **Mỗi MISS là đúng một `pread64()` 4096 byte.** Lệnh (a) có 4 MISS và 4 lần đọc 4096 byte: page 1 rồi page gốc 2, page nhánh 2616 và page lá 2712. Offset 10711040 là $2615 \cdot 4096$, offset 11104256 là $2711 \cdot 4096$. Lượt 2 gắn từng lần đọc với đúng một MISS của cùng page.
- **HIT không gọi hệ điều hành.** Lệnh (b) có 4 HIT và chỉ một lời gọi: 16 byte ở offset 24. Lần đọc đó không phải lần hỏi page. Lệnh (d) cũng vậy (mục 2.2).
- **Page 1 được hỏi nhiều lần.** Hai HIT của lệnh (a) đều là page 1. Lần thứ nhất là lúc prepare quét `sqlite_schema`, có page gốc là page 1. Lần thứ hai là lúc lệnh bắt đầu read transaction. B-tree lấy page 1, lưu vào `pBt->pPage1` và giữ nó tới khi transaction kết thúc ([`btree.c` dòng 3290-3292](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3290-L3292), [dòng 3451](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3451), [dòng 3496-3502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3496-L3502)).

Phần khởi động có 8 dòng, từ ba lần CLI mở file:

- **Connection thử, 4 dòng.** Với file có kích thước là bội của 512, CLI mở nó read-only, chạy `SELECT count(*) FROM sqlite_schema` để xem đây là database hay script, rồi đóng lại ([`shell.c.in` dòng 4313-4319](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4313-L4319), [dòng 4229-4236](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4229-L4236)). Connection này không chạy lệnh nào của phiên, nên các lần hỏi page của nó không có trong `.stats`.
- **`deduceDatabaseType()`, 2 dòng.** Hàm này mở file bằng `fopen()` và đọc 16 byte đầu bằng `fread()`, để so với chuỗi `SQLite format 3` ([`shell.c.in` dòng 4268-4271](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4268-L4271)). Lần mở này không qua VFS của SQLite, nên `openat()` không có cờ `O_NOFOLLOW` và `O_CLOEXEC`. stdio đọc cả một bộ đệm bằng một `read()`: 8192 byte trên ZFS của máy đo, 4096 byte trên ext4 trong VM của mục 2.3.
- **Connection chính, 2 dòng.** CLI mở file để đọc và ghi, rồi pager đọc header 100 byte. Connection này chưa đọc page nào cho tới lệnh (a).

Dòng `#define HAVE_PREAD64 1` lấy từ `sqlite_cfg.h` của bản build. `PRAGMA compile_options` không liệt kê nó, vì đây là kết quả của `configure`, không phải tuỳ chọn `SQLITE_*`. Bảng system call của x86-64 chỉ có một mục đọc theo offset, `pread64` số 17 ([`syscall_64.tbl` dòng 28](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/syscalls/syscall_64.tbl#L28)). Vì vậy `strace` in tên `pread64` dù chương trình gọi `pread()` hay `pread64()`, và chỉ tên trong `strace` không đủ để biết build dùng nhánh nào.

### 2.2. Giữ cache giữa các transaction

Mục này và mục 5 dùng ba khái niệm của tầng ghi. Dưới đây chỉ là phần note cần. Cơ chế đầy đủ nằm ở [journal.md mục 2](../recovery/journal/journal.md#2-atomic-commit-với-rollback-journal), [wal.md](../recovery/wal/wal.md) và [locking.md](../concurrency/locking/locking.md).

- **Rollback journal.** Trước khi sửa một page, SQLite chép nội dung gốc của page đó vào file `-journal` ([atomic commit, mục 3.5](https://www.sqlite.org/atomiccommit.html#_creating_a_rollback_journal_file)). Journal được sync xuống thiết bị trước khi file database bị ghi ([mục 3.7](https://www.sqlite.org/atomiccommit.html#_flushing_the_rollback_journal_file_to_mass_storage)). Transaction commit ở thời điểm file journal bị xoá ([mục 3.11](https://www.sqlite.org/atomiccommit.html#deleting_the_rollback_journal)).
- **WAL.** Page đã sửa được ghi nối vào cuối file `-wal`, còn file database giữ nguyên. Commit là một frame có đánh dấu commit trong `-wal`. Việc chép page từ `-wal` về file database gọi là checkpoint ([tài liệu WAL, mục 2](https://www.sqlite.org/wal.html#how_wal_works), [mục 2.1](https://www.sqlite.org/wal.html#checkpointing)).
- **Lock.** Reader giữ SHARED lock trên file database. Writer lấy RESERVED khi bắt đầu ghi, và reader khác vẫn đọc được. Muốn ghi file database, writer phải lấy PENDING rồi EXCLUSIVE, tức phải chờ mọi reader bỏ SHARED lock ([locking, mục 5.0](https://www.sqlite.org/lockingv3.html#writing)). Ở WAL mode, reader và writer không chặn nhau ([tài liệu WAL, mục 1](https://www.sqlite.org/wal.html#overview)).

Page trong cache chỉ đúng khi file chưa bị connection khác sửa. Ở rollback journal mode, đầu mỗi read transaction, pager đọc lại 16 byte ở offset 24 của file và so với bản nó giữ trong `dbFileVers`. Khác nhau thì `pager_reset()` bỏ mọi page trong cache ([`pager.c` dòng 5436-5466](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5436-L5466), [dòng 1780-1787](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1780-L1787)). Comment trong source viết: *"The first 4 of these 16 bytes are a 32-bit counter that is incremented with each change"*. Đó là file change counter ở offset 24 của header ([đặc tả, mục 1.3.6](https://www.sqlite.org/fileformat2.html#file_change_counter)). Mỗi commit ở rollback journal mode tăng nó thêm 1.

Quy tắc có một ngoại lệ. Lần lấy shared lock đầu tiên của pager bỏ qua bước kiểm, vì cache còn rỗng. Vì vậy ở lệnh (a), page 1 được đọc trước lần đọc 16 byte.

Lệnh (c) ở mục 2.1 cho thấy nhánh còn lại. Process con sửa rowid 1 và commit. Nó ghi page 1 với counter 3 rồi ghi page lá 3. Giá trị mới `zeroblob(99) || x'01'` khác giá trị cũ ở hai byte của cell. Toán tử `||` luôn trả TEXT, nên serial type đổi từ 212 (BLOB 100 byte) thành 213 (TEXT 100 byte), và byte cuối đổi từ 0x00 thành 0x01 ([đặc tả, mục 2.1](https://www.sqlite.org/fileformat2.html#record_format)). Lần đọc 16 byte tiếp theo của process chính thấy counter 3, khác bản cũ 2. Cache bị bỏ, nên lệnh tra lại rowid 100000 có 0 HIT và 4 MISS, đọc lại page 1, 2, 2616 và 2712.

Ở WAL mode, pager không đọc offset 24. Đầu mỗi read transaction, nó chép header của wal-index từ file `-shm` đã map và so với bản nó giữ ([`wal.c` dòng 2614-2616](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2614-L2616), [dòng 2629-2631](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2629-L2631)). Mỗi commit đổi header đó. Header khác thì `pagerBeginReadTransaction()` gọi `pager_reset()` và bỏ cả cache ([`pager.c` dòng 3306-3309](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3306-L3309)). Các trường của header nằm ở [wal.md mục 2.3](../recovery/wal/wal.md#23-header-của-wal-index).

Lần chạy `wal` ở cuối output cho thấy quy tắc này:

- **Không có lần đọc 16 byte nào.** Lệnh (b) không có dòng nào trong output, và vẫn có 4 HIT.
- **Commit của process con chỉ ghi `-wal`.** Ở lệnh (c), process con ghi header 32 byte của file `-wal`, header 24 byte của frame 1 (page 3, kích thước database 5422 page), rồi 4096 byte nội dung page 3. Dòng `wal-index` đổi từ `iChange 0 mxFrame 0` thành `iChange 1 mxFrame 1`.
- **Cache vẫn bị bỏ cả.** Page 3 không nằm trong cache của process chính. Vậy mà lệnh tra có 0 HIT và 4 MISS, đọc lại page 1, 2, 2616 và 2712 từ `t.db`. Trước bốn lần đọc đó, output không có lời gọi nào của process chính tới `-shm` hay `-wal`, vì header mới được đọc qua vùng map.

Lệnh (a) của lần chạy `wal` có 5 MISS thay vì 4, vì page 1 được đọc hai lần. Lúc lệnh bắt đầu, file `-wal` dài 0 byte, và `unixAccess()` coi file rỗng như không có ([`os_unix.c` dòng 6896-6897](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6896-L6897)). Pager đọc page 1 như ở rollback journal mode. B-tree thấy byte 19 của header bằng 2, tức WAL mode, nên thả page 1, mở WAL rồi bắt đầu lại ([`btree.c` dòng 3341-3352](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3341-L3352)). Read transaction đầu tiên trên WAL thấy header của wal-index khác bản rỗng của nó, nên bỏ cả cache, và page 1 được đọc lại.

> Ở cả rollback journal lẫn WAL, mỗi commit của một connection khác làm mọi connection còn lại mất cả page cache, không chỉ các page bị sửa. Hai mode chỉ khác cách phát hiện: 16 byte ở offset 24, hay header của wal-index.

Lệnh (d) cho thấy khi nào cache được giữ. Process con chạy lại đúng lệnh `UPDATE` của (c), nên giá trị mới trùng giá trị đang có. Ghi lại đúng các byte đã có thì không làm page bẩn: `btreeOverwriteContent()` so nội dung cũ bằng `memcmp()` và chỉ gọi `sqlite3PagerWrite()` khi có byte khác ([`btree.c` dòng 9290-9292](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9290-L9292)). Không page nào bẩn thì commit dừng ngay, trước khi tăng counter hay ghi gì ([`pager.c` dòng 6534-6535](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6534-L6535)). Output của process con không có journal và không có `pwrite64()` nào. Counter vẫn là 3, và lệnh tra của process chính có 4 HIT, 0 MISS. Ở WAL mode cũng vậy: không có frame mới, và dòng `wal-index` giữ `iChange 1 mxFrame 1`.

### 2.3. Miss và page cache của hệ điều hành

Cùng một số MISS có thể tốn rất khác nhau, tuỳ page có sẵn trong page cache của kernel hay không. Để so hai trường hợp, lab cần bỏ được page của một file khỏi page cache của kernel mà không cần quyền root. Máy đo dùng ZFS, nơi dữ liệu file nằm trong ARC thay cho page cache của kernel. Vì vậy lab này chạy trong một VM QEMU/KVM: 2 vCPU, 2048 MiB RAM, Ubuntu 24.04.5, kernel 6.8.0-147, gcc 13.3, Python 3.12, file database trên ext4. Ổ đĩa của VM là một file qcow2 trên ZFS của máy đo.

Trong VM, `posix_fadvise(POSIX_FADV_DONTNEED)` bỏ các page sạch của file khỏi page cache của kernel mà không cần quyền root ([`mm/fadvise.c` dòng 158](https://github.com/torvalds/linux/blob/v6.8/mm/fadvise.c#L158)). Chương trình dưới đây dựng CLI 3.53.4 trong VM, tạo lại bảng 200000 row, rồi tra 2000 rowid nằm trên 2000 page lá khác nhau. Mỗi lần chạy là một process mới, nên page cache của SQLite luôn rỗng. Ca `cold` bỏ file khỏi page cache của kernel trước khi chạy. Ca `warm` đọc cả file bằng `cat` trước khi chạy. Hai ca chạy xen kẽ, mỗi ca 7 lần, cùng chạy cố định trên vCPU 1 bằng `taskset`. Phần cuối tắt readahead của ổ đĩa rồi chạy thêm 7 lần cold.

Ngoài thời gian, chương trình đọc hai bộ đếm trong `/proc/self/io` của process. `rchar` là tổng số byte các lời gọi `read()` và `pread()` trả về, dù kernel có phải đọc thiết bị hay không ([`proc.rst` dòng 1733-1741](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/proc.rst#L1733-L1741)). `read_bytes` là số byte process khiến kernel đọc từ thiết bị, đếm lúc kernel gửi yêu cầu đọc xuống tầng block ([dòng 1768-1774](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/proc.rst#L1768-L1774)). Chương trình cũng đếm số page của file đang nằm trong page cache của kernel, bằng `mincore()`, trước và sau mỗi lần chạy.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Same SQLite page-cache misses, two costs: every miss is one pread64 of a
# 4096-byte page, and whether that pread64 waits for the disk depends only on
# the operating system's page cache (cold: file dropped, warm: file cached).
# A last phase turns kernel readahead off for the database's disk and repeats
# the cold runs: the pages read beyond the misses must disappear.
# Runs inside the lab VM (Ubuntu 24.04.5 guest, ext4 root, 2 vCPUs, 2048 MiB),
# in an empty directory that holds the SQLite 3.53.4 amalgamation
# (sqlite3.c, sqlite3.h, shell.c):
# (the readahead phase uses the guest's passwordless sudo for blockdev):
#   bash p1b-cold-warm.sh
set -e
export LC_ALL=C
RUNS=7
DB=t.db

gcc -O2 -DSQLITE_ENABLE_DBSTAT_VTAB shell.c sqlite3.c -lm -o sqlite3
SQ=./sqlite3
echo "## build"
$SQ --version | cut -c1-30

echo "## lab VM"
echo "kernel $(uname -r), vCPUs $(nproc), MemTotal $(awk '/MemTotal/{print $2}' /proc/meminfo) kB"
gcc --version | head -1
python3 --version
DEV=$(findmnt -n -o SOURCE -T .)       # partition that holds the database
DISK=$(lsblk -n -o PKNAME "$DEV")       # its whole disk
echo "filesystem of the database: $(findmnt -n -o FSTYPE -T .) on $DEV, disk $DISK"
echo "$DISK read_ahead_kb $(cat /sys/block/$DISK/queue/read_ahead_kb)"
lscpu -e=CPU,CORE,MAXMHZ | sed -n '1p;3p'
lscpu | grep 'Model name' | tr -s ' '

# Page-cache residency of a file: mmap + mincore, no page is touched.
# Prints "cached/total".
cat > resident.py <<'PY'
import ctypes, os, sys
libc = ctypes.CDLL(None, use_errno=True)
libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int,
                      ctypes.c_int, ctypes.c_int, ctypes.c_long]
libc.mincore.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
fd = os.open(sys.argv[1], os.O_RDONLY)
size = os.fstat(fd).st_size
n = (size + 4095) // 4096
addr = libc.mmap(None, size, 1, 1, fd, 0)  # PROT_READ, MAP_SHARED
vec = (ctypes.c_ubyte * n)()
if libc.mincore(addr, size, vec) != 0:
    sys.exit("mincore failed")
cached = [i for i in range(n) if vec[i] & 1]
print("%d/%d" % (len(cached), n))
PY
drop() {   # drop the file's clean pages from the page cache, no root needed
  python3 -c 'import os,sys; fd=os.open(sys.argv[1], os.O_RDONLY); os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)' "$1"
}

$SQ $DB <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)
INSERT INTO t SELECT i, zeroblob(100) FROM c;
SQL
sync

# Workload: 2000 point lookups by rowid, keys 1 + 100*((i*1237) % 2000),
# a fixed permutation of 1, 101, ..., 199901 (1237 is coprime with 2000).
# Keys 100 rows apart never share a leaf, so each lookup reads its own leaf.
KEYS="WITH RECURSIVE k(i) AS (SELECT 0 UNION ALL SELECT i+1 FROM k WHERE i<1999)"
QUERY="$KEYS SELECT count(*), sum(length(v)) FROM k CROSS JOIN t ON t.id = 1 + 100*((k.i*1237) % 2000);"

echo "## database and workload"
$SQ $DB <<SQL
SELECT 'file pages ' || page_count || ', page_size ' || (SELECT page_size FROM pragma_page_size())
  FROM pragma_page_count();
SELECT 'cache_size ' || cache_size FROM pragma_cache_size();
SELECT 'pages of t by level: ' || group_concat(n, ' ') FROM (
  SELECT count(*) AS n FROM dbstat WHERE name='t' GROUP BY length(path) ORDER BY length(path));
CREATE TEMP TABLE leaf AS
  SELECT pageno, sum(ncell) OVER (ORDER BY path) AS hi FROM dbstat
   WHERE name='t' AND pagetype='leaf';
CREATE INDEX temp.leaf_hi ON leaf(hi);
$KEYS SELECT 'lookups ' || count(*) || ', distinct keys ' || count(DISTINCT key)
       || ', distinct leaves ' || count(DISTINCT (SELECT pageno FROM leaf WHERE hi >= key ORDER BY hi LIMIT 1))
  FROM (SELECT 1 + 100*((i*1237) % 2000) AS key FROM k);
SQL
$SQ $DB "PRAGMA mmap_size" | sed 's/^/mmap_size /'
echo "query plan:"
$SQ $DB "EXPLAIN QUERY PLAN $QUERY" | sed 1d

# One timed run: fresh sqlite3 process, default cache, one statement.
# .stats prints the pager counters (reset per statement) and this process's
# /proc/self/io right after the statement; .timer prints its wall time.
one_run() {   # case run
  local before after out
  before=$(python3 resident.py $DB)
  out=$(printf '.stats on\n.timer on\n%s\n' "$QUERY" | $SQ $DB)
  after=$(python3 resident.py $DB)
  echo "$out" | awk -v c="$1" -v r="$2" -v b="$before" -v a="$after" '
    /^Page cache misses:/       { m = $4 }
    /^Bytes received by read/   { rc = $5 }
    /^Bytes read from storage:/ { rb = $5 }
    /^Run Time:/                { t = $4 }
    /^[0-9]+\|/                 { res = $0 }
    END { printf "%-4s %d  result %s  misses %d  time_ms %.3f  rchar %d  read_bytes %d  cached_before %s  cached_after %s\n",
          c, r, res, m, t*1000, rc, rb, b, a }'
}

# Pin this shell to CPU 1; every process it starts inherits the mask. sqlite3
# is started directly (fork + exec), so its /proc io counters hold only its
# own reads (taskset -c 1 sqlite3 would add taskset's reads: one process).
taskset -cp 1 $$ > /dev/null
echo "## runs (interleaved; cold = posix_fadvise DONTNEED, warm = cat file first)"
: > runs.txt
for r in $(seq 1 $RUNS); do
  drop $DB
  one_run cold "$r" | tee -a runs.txt
  cat $DB > /dev/null
  one_run warm "$r" | tee -a runs.txt
done

echo "## per case"
for c in cold warm; do
  grep "^$c " runs.txt | awk -v c="$c" '
    { t[NR] = $8; rb[NR] = $12; m = $6; rc = $10 }
    END {
      n = NR
      for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) {
        if (t[j] < t[i]) { x = t[i]; t[i] = t[j]; t[j] = x }
        if (rb[j] < rb[i]) { x = rb[i]; rb[i] = rb[j]; rb[j] = x } }
      med = t[(n + 1) / 2]; mrb = rb[(n + 1) / 2]
      printf "%s: runs %d, misses %d, time_ms median %.3f min %.3f max %.3f, us per miss %.2f\n",
             c, n, m, med, t[1], t[n], med * 1000 / m
      printf "%s: read_bytes median %d = %d pages (misses %d), min %d max %d; rchar - misses*4096 = %d\n",
             c, mrb, mrb / 4096, m, rb[1], rb[n], rc - m * 4096 }'
done

echo "## one more cold run under strace: system calls vs misses"
drop $DB
python3 resident.py $DB
printf '.stats on\n%s\n' "$QUERY" | strace -o trace.txt -y -s 0 -e trace=read,pread64 $SQ $DB \
  | grep -E '^Page cache misses|^Bytes received|^Bytes read from storage'
python3 resident.py $DB
# bytes returned by read/pread64 per call and file (base name; stdin is a pipe),
# without the read of /proc/self/io done by .stats itself
awk -F', ' '/^(read|pread64)\(/ && / = [0-9]+$/ {
       f = $1; sub(/^[a-z0-9]+\([0-9]+</, "", f); sub(/>$/, "", f)
       n = split(f, a, "/"); f = a[n]; sub(/:\[[0-9]+\]/, "", f)
       if (f == "io") next
       call = substr($1, 1, index($1, "(") - 1)
       ret = $NF; sub(/.* = /, "", ret)
       k = sprintf("%-8s %-10s asks %4d", call, f, $3 + 0)
       c[k]++; b[k] += ret; tot += ret }
     END { for (k in c) printf "%s: calls %5d bytes %8d\n", k, c[k], b[k]
           printf "total bytes returned %d\n", tot }' trace.txt | sort | tee bytes.txt
# execve reads the ELF headers with kernel_read(), which also adds to rchar
LD=$(readelf -lW $SQ | sed -n 's/.*interpreter: \(.*\)]/\1/p')
phnum() { readelf -h "$1" | awk '/Number of program headers/ {print $5}'; }
INTERP=$(readelf -lW $SQ | awk '$1 == "INTERP" {print strtonum($5)}')
EX=$((256 + $(phnum $SQ)*56 + INTERP + 64 + $(phnum $LD)*56))
echo "execve kernel_read: 256 + $(phnum $SQ)*56 + $INTERP + 64 + $(phnum $LD)*56 = $EX"
TOT=$(awk '/^total/ {print $4}' bytes.txt)
echo "system calls $TOT + execve $EX = $((TOT + EX))"

# Readahead off: BLKRASET sets ra_pages of the disk's backing_dev_info, which
# ext4 uses for every file of the partition; each open file copies it at open
# time, so every sqlite3 process started below gets ra_pages 0.
echo "## readahead off for disk $DISK: 7 more cold runs"
RA=$(sudo blockdev --getra /dev/$DISK)   # in 512-byte sectors
echo "$DISK read_ahead_kb before $(cat /sys/block/$DISK/queue/read_ahead_kb)"
sudo blockdev --setra 0 /dev/$DISK
echo "$DISK read_ahead_kb now $(cat /sys/block/$DISK/queue/read_ahead_kb)"
: > ra0.txt
for r in $(seq 1 $RUNS); do
  drop $DB
  one_run ra0 "$r" | tee -a ra0.txt
done
awk '{ t[NR] = $8; rb[NR] = $12; m = $6; ca[$16]++ }
  END {
    n = NR
    for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) {
      if (t[j] < t[i]) { x = t[i]; t[i] = t[j]; t[j] = x }
      if (rb[j] < rb[i]) { x = rb[i]; rb[i] = rb[j]; rb[j] = x } }
    printf "ra0: runs %d, misses %d, time_ms median %.3f min %.3f max %.3f, us per miss %.2f\n",
           n, m, t[(n + 1) / 2], t[1], t[n], t[(n + 1) / 2] * 1000 / m
    printf "ra0: read_bytes median %d = %d pages (misses %d), min %d max %d; read pages - misses = %d\n",
           rb[(n + 1) / 2], rb[(n + 1) / 2] / 4096, m, rb[1], rb[n], rb[(n + 1) / 2] / 4096 - m
    for (k in ca) printf "ra0: cached_after %s in %d of %d runs\n", k, ca[k], n }' ra0.txt
sudo blockdev --setra "$RA" /dev/$DISK
echo "$DISK read_ahead_kb restored $(cat /sys/block/$DISK/queue/read_ahead_kb)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash p1b-cold-warm.sh
# -> ## build
# -> 3.53.4 2026-07-24 19:02:57 bf7
# -> ## lab VM
# -> kernel 6.8.0-147-generic, vCPUs 2, MemTotal 2014840 kB
# -> gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
# -> Python 3.12.3
# -> filesystem of the database: ext4 on /dev/vda1, disk vda
# -> vda read_ahead_kb 128
# -> CPU CORE MAXMHZ
# ->   1    1      -
# -> Model name: Intel(R) Core(TM) Ultra 7 165H
# -> ## database and workload
# -> file pages 5422, page_size 4096
# -> cache_size -2000
# -> pages of t by level: 1 14 5406
# -> lookups 2000, distinct keys 2000, distinct leaves 2000
# -> mmap_size 0
# -> query plan:
# -> |--CO-ROUTINE k
# -> |  |--SETUP
# -> |  |  `--SCAN CONSTANT ROW
# -> |  `--RECURSIVE STEP
# -> |     `--SCAN k
# -> |--SCAN k
# -> `--SEARCH t USING INTEGER PRIMARY KEY (rowid=?)
# -> ## runs (interleaved; cold = posix_fadvise DONTNEED, warm = cat file first)
# -> cold 1  result 2000|200000  misses 2016  time_ms 88.602  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 1  result 2000|200000  misses 2016  time_ms 2.481  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 2  result 2000|200000  misses 2016  time_ms 84.002  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 2  result 2000|200000  misses 2016  time_ms 2.507  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 3  result 2000|200000  misses 2016  time_ms 87.893  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 3  result 2000|200000  misses 2016  time_ms 2.681  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 4  result 2000|200000  misses 2016  time_ms 78.974  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 4  result 2000|200000  misses 2016  time_ms 2.657  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 5  result 2000|200000  misses 2016  time_ms 86.372  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 5  result 2000|200000  misses 2016  time_ms 3.008  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 6  result 2000|200000  misses 2016  time_ms 67.563  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 6  result 2000|200000  misses 2016  time_ms 2.711  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> cold 7  result 2000|200000  misses 2016  time_ms 69.390  rchar 8272468  read_bytes 8458240  cached_before 0/5422  cached_after 2065/5422
# -> warm 7  result 2000|200000  misses 2016  time_ms 2.748  rchar 8272468  read_bytes 0  cached_before 5422/5422  cached_after 5422/5422
# -> ## per case
# -> cold: runs 7, misses 2016, time_ms median 84.002 min 67.563 max 88.602, us per miss 41.67
# -> cold: read_bytes median 8458240 = 2065 pages (misses 2016), min 8458240 max 8458240; rchar - misses*4096 = 14932
# -> warm: runs 7, misses 2016, time_ms median 2.681 min 2.481 max 3.008, us per miss 1.33
# -> warm: read_bytes median 0 = 0 pages (misses 2016), min 0 max 0; rchar - misses*4096 = 14932
# -> ## one more cold run under strace: system calls vs misses
# -> 0/5422
# -> Page cache misses:                   2016
# -> Bytes received by read():            8272458
# -> Bytes read from storage:             8458240
# -> 2065/5422
# -> pread64  libc.so.6  asks  784: calls     2 bytes     1568
# -> pread64  t.db       asks   16: calls     2 bytes       32
# -> pread64  t.db       asks  100: calls     2 bytes      200
# -> pread64  t.db       asks 4096: calls  2017 bytes  8261632
# -> read     libc.so.6  asks  832: calls     1 bytes      832
# -> read     nsswitch.conf asks 4096: calls     2 bytes      526
# -> read     passwd     asks 4096: calls     1 bytes     1704
# -> read     pipe       asks 4096: calls     2 bytes      176
# -> read     t.db       asks 4096: calls     1 bytes     4096
# -> total bytes returned 8270766
# -> execve kernel_read: 256 + 13*56 + 28 + 64 + 11*56 = 1692
# -> system calls 8270766 + execve 1692 = 8272458
# -> ## readahead off for disk vda: 7 more cold runs
# -> vda read_ahead_kb before 128
# -> vda read_ahead_kb now 0
# -> ra0  1  result 2000|200000  misses 2016  time_ms 85.756  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  2  result 2000|200000  misses 2016  time_ms 77.719  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  3  result 2000|200000  misses 2016  time_ms 74.606  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  4  result 2000|200000  misses 2016  time_ms 84.719  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  5  result 2000|200000  misses 2016  time_ms 108.726  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  6  result 2000|200000  misses 2016  time_ms 86.234  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0  7  result 2000|200000  misses 2016  time_ms 89.024  rchar 8272468  read_bytes 8257536  cached_before 0/5422  cached_after 2016/5422
# -> ra0: runs 7, misses 2016, time_ms median 85.756 min 74.606 max 108.726, us per miss 42.54
# -> ra0: read_bytes median 8257536 = 2016 pages (misses 2016), min 8257536 max 8257536; read pages - misses = 0
# -> ra0: cached_after 2016/5422 in 7 of 7 runs
# -> vda read_ahead_kb restored 128
```

</details>

Hai ca có cùng 2016 MISS: 2000 page lá, 14 page nhánh, page gốc và page 1. Chỉ có tầng kernel khác nhau:

<div align="center">

| Ca | MISS | Thời gian, trung vị 7 lần (ms) | Min-max (ms) | µs mỗi MISS | Page đọc từ thiết bị |
|:---|---:|---:|---:|---:|---:|
| cold | 2016 | 84.0 | 67.6-88.6 | 42 | 2065 |
| warm | 2016 | 2.7 | 2.5-3.0 | 1.3 | 0 |

</div>

Thời gian mỗi MISS là trung vị chia cho 2016. Ở ca warm, mọi `pread64()` trả page từ page cache của kernel, và 1.3 µs là cả lần tra: tìm trong B-tree, một lời gọi hệ thống và một lần chép 4096 byte. Trong lần đo này, ca cold chậm hơn khoảng $84.0 / 2.7 \approx 31$ lần, vì gần như mỗi MISS phải chờ thiết bị.

`read_bytes` của ca cold là 2065 page, nhiều hơn 2016 MISS đúng 49 page. Đó là readahead của kernel. Khi một lần đọc không tìm thấy page trong cache, kernel gọi readahead, và readahead có thể đọc thêm các page kế tiếp ([`mm/filemap.c` dòng 2495-2499](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2495-L2499)). Phần cuối của output đổi đúng một đầu vào: `read_ahead_kb` của ổ `vda` từ 128 xuống 0. Khi đó kernel chỉ đọc đúng page được hỏi ([`mm/readahead.c` dòng 680-691](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c#L680-L691)). Cả 7 lần chạy `ra0` đều đọc 2016 page từ thiết bị và để lại 2016 page trong cache: 49 page thừa biến mất. Thời gian không đổi rõ: trung vị 85.8 ms, khoảng 74.6-108.7 ms, chồng lên khoảng của ca cold. Cách kernel chọn cửa sổ readahead thuộc về page cache của Linux, sẽ viết trong note ở `memory/page_cache/`.

Lần chạy dưới `strace` ở giữa output cho thấy từng byte của `rchar`. Process đọc `t.db` 2022 lần:

- 2017 lần 4096 byte: 2016 MISS và page 1 của connection thử.
- 2 lần header 100 byte và 2 lần 16 byte ở offset 24, mỗi connection một lần.
- 1 lần `read()` 4096 byte của `deduceDatabaseType()` (mục 2.1).

`rchar` của các lần chạy đo giờ hơn $2016 \cdot 4096$ đúng 14932 byte. Phần hơn gồm 4096 byte page 1 của connection thử, 232 byte header và counter, 4096 byte của `read()`, 2400 byte trình nạp (loader) đọc `libc.so.6`, 2230 byte đọc `nsswitch.conf` và `passwd`, 186 byte lệnh từ stdin, và 1692 byte kernel đọc trong `execve()` (dòng `execve kernel_read`). Lần chạy dưới `strace` có `rchar` ít hơn 10 byte, vì stdin của nó thiếu dòng `.timer on`.

Kết luận chỉ đúng cho cấu hình này. Ổ đĩa của VM là một file trên ZFS của máy đo, và file đó vừa được ghi khi tạo database. Vì vậy lần đọc thiết bị của VM có thể được ARC của máy đo trả từ RAM, không chạm SSD. Khi đó 42 µs gồm virtio, QEMU và một lần chép trong RAM. Một SSD hay ổ USB thật còn thêm thời gian truy cập của chính nó, nên con số này là cận dưới. Process chạy cố định trên vCPU 1, nhưng QEMU không cố định các vCPU trên CPU nào của máy đo, nên một vCPU có thể chạy trên P-core hay E-core của Core Ultra 7 165H. Vì vậy hai ca so được với nhau trong cùng một phiên VM, còn thời gian tuyệt đối có thể khác ở phiên VM khác.

Lab đo thời gian ở mục 4.5 chạy trên máy đo, ngoài VM, và đọc cả file một lần bằng `cat` trước khi đo, nên mọi MISS ở đó lấy dữ liệu từ ARC. Nó đo được khoảng 1.1 µs mỗi MISS, cùng bậc với ca warm.

### 2.4. Memory-mapped I/O

Đường đọc ở mục 2.1 luôn chép page từ kernel sang process. [Tài liệu về memory-mapped I/O](https://www.sqlite.org/mmap.html) mô tả nó: `xRead()` thường được cài bằng `read()`, *"which cause the operating system to copy disk content between the kernel buffer cache and user space"*. Với `PRAGMA mmap_size` lớn hơn 0, SQLite map file database vào bộ nhớ của process. Pager khi đó dùng `getPageMMap()` thay cho `getPageNormal()`. Page lấy từ vùng map không được chép, và không vào page cache của connection. Cơ chế của mmap, page fault và tác động lên RSS thuộc [mmap.md](../../../memory/mmap/mmap.md#112-skip-by-hash-và-mmap_size). Mục này chỉ nói những gì đổi trong đường đọc page. Ba quy tắc trong source quyết định đường map chạy thế nào:

- **Page 1 không bao giờ lấy từ vùng map.** `getPageMMap()` chỉ map khi đủ ba điều kiện: `pgno>1`; connection chưa có write transaction (`PAGER_READER`), hoặc lệnh chỉ xin page để đọc (`PAGER_GET_READONLY`); và WAL không có frame của page đó ([`pager.c` dòng 5697-5703](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5697-L5703)). Page không map được đi tiếp vào `getPageNormal()` ([dòng 5751](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5751)).
- **Page lấy từ vùng map không tính HIT hay MISS.** `getPageMMap()` và `pagerAcquireMapPage()` không động tới `aStat` ([`pager.c` dòng 5726-5751](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5726-L5751), [dòng 4138-4151](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4138-L4151)).
- **Vùng map phải còn ít nhất 256 byte sau page.** `unixFetch()` chỉ trả con trỏ vào vùng map khi vùng đó phủ hết page cộng thêm 256 byte ([`os_unix.c` dòng 5714-5738](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5714-L5738)). Khi vùng map phủ cả file, page cuối file không có 256 byte đó, nên luôn đi `getPageNormal()` và là một MISS bình thường. Lab ở mục 7.3 thấy đúng page đó.

Chương trình dưới đây chạy lại ba lệnh tra (a), (b), (c) của mục 2.1 trong một process mới, với `PRAGMA mmap_size=268435456` đặt trước. Sau đó nó chạy một write transaction (w): `BEGIN`, `UPDATE` rowid 100000, `SELECT` rowid 100000, `COMMIT`. Với các lần hỏi page trong (w), lượt 2 in thêm `ro` hay `rw` (lệnh có xin `PAGER_GET_READONLY` hay không) và trạng thái pager:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Same database and lookups as p1-read-path.sh, but with
# PRAGMA mmap_size=268435456: which pages still cost a pread64, which come
# from the mapping, and how .stats counts them; then (w), a write
# transaction in the same session, shows which requests may still use the
# mapping once the pager holds a write transaction.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p1-mmap.sh
set -e
export LC_ALL=C
R=100000

sqlite3 t.db <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)
INSERT INTO t SELECT i, zeroblob(100) FROM c;
SQL
cp t.db t0.db
sqlite3 t.db "SELECT pageno, CASE WHEN path='/' THEN 'root of t'
  WHEN pagetype='leaf' THEN 'leaf of t' ELSE 'interior of t' END
  FROM dbstat WHERE name='t'" | tr '|' ' ' > roles.txt
echo "1 sqlite_schema" >> roles.txt
echo "file size: $(stat -c %s t.db) bytes = $(( $(stat -c %s t.db) / 4096 )) pages"

cat > in.sql <<SQL
.stats on
.print == (m) PRAGMA mmap_size=268435456
PRAGMA mmap_size=268435456;
.print == (a) lookup rowid $R
SELECT length(v) FROM t WHERE id=$R;
.print == (b) same lookup again
SELECT length(v) FROM t WHERE id=$R;
.print == (c) child process updates rowid 1, then same lookup
.shell sqlite3 t.db "UPDATE t SET v=zeroblob(99)||x'01' WHERE id=1"
SELECT length(v) FROM t WHERE id=$R;
.print == (w) BEGIN
BEGIN;
.print == (w) UPDATE rowid $R
UPDATE t SET v=zeroblob(99)||x'02' WHERE id=$R;
.print == (w) SELECT rowid $R
SELECT length(v) FROM t WHERE id=$R;
.print == (w) COMMIT
COMMIT;
.print == (z) end of input, the CLI closes the database
SQL

# Main process only; the .shell child does the same calls as in
# p1-read-path.sh (it does not set mmap_size), so it is only counted.
# In (w) the calls of each statement are summed into one line.
cat > show.awk <<'AWK'
function list(c,   i, t) {
  t = ""
  for (i = 1; i <= 3; i++) if (c[nm[i]]) t = t (t == "" ? "" : ", ") nm[i] " " c[nm[i]]
  return (t == "") ? "none" : t
}
function summary() {
  if (w) printf "main  t.db: %s%s; t.db-journal: %s\n", list(dc), (pg == "" ? "" : " (pages" pg ")"), list(jc)
  split("", dc); split("", jc); pg = ""
}
BEGIN { split("openat pread64 pwrite64", nm, " ") }
NR == FNR { r = $1; $1 = ""; role[r] = substr($0, 2); next }
/^[0-9]+ / && main == "" { main = $1; print "== startup (before the first statement)" }
$1 != main { if ($0 ~ /\/t\.db(-journal)?>/) child++; next }
$2 ~ /^write\(1</ {
  match($0, /"== [^"]*\\n"/)
  if (RSTART) {
    summary(); w = (substr($0, RSTART + 1, 6) == "== (w)")
    print substr($0, RSTART + 1, RLENGTH - 4)
  }
  next
}
$2 ~ /^mmap\(/ && /\/t\.db>/ {
  split($0, a, ", "); len[a[2]] = 1
  printf "main  mmap     t.db  length %d offset %d %s %s\n", a[2], a[6] + 0, a[3], a[4]
  next
}
$2 ~ /^munmap\(/ {
  split($0, a, ", "); l = a[2]; sub(/\).*/, "", l)
  if (l in len) printf "main  munmap   t.db  length %d\n", l
  next
}
w && /\/t\.db(-journal)?>/ {
  c = $2; sub(/\(.*/, "", c)
  if ($0 ~ /\/t\.db-journal>/) jc[c]++
  else {
    dc[c]++
    if (c == "pwrite64") { n = split($0, a, ", "); o = a[n]; sub(/\).*/, "", o); pg = pg " " (o / 4096 + 1) }
  }
  next
}
$0 !~ /\/t\.db>/ { next }
$2 ~ /^openat/ { match($0, /O_[A-Z_|]+/); print "main  openat   t.db  " substr($0, RSTART, RLENGTH); next }
$2 ~ /^pread64/ {
  n = split($0, a, ", "); off = a[n]; sub(/\).*/, "", off); sz = a[n - 1]
  what = ""
  if (sz == 100 && off == 0)      what = "database header"
  else if (sz == 16 && off == 24) what = "16 bytes at 24"
  else if (sz == 4096)            { p = off / 4096 + 1; what = "page " p ": " role[p] }
  printf "main  pread64  t.db  size %4d offset %8d  %s\n", sz, off, what
}
END { summary(); print "child calls on t.db and t.db-journal (not shown): " child }
AWK

echo "## pass 1: strace of one sqlite3 process"
strace -f -y -x -s 64 -o trace.txt \
  -e trace=openat,pread64,pwrite64,mmap,munmap,write sqlite3 t.db < in.sql > out.txt
awk -f show.awk roles.txt trace.txt

echo "## .stats per statement"
awk '/^== /{ s = $2; if (s == "(w)") s = s " " $3; o[++n] = s } /Page cache (hits|misses)/{ v[s] = v[s] " " $3 " " $4 }
     END{ for (i = 1; i <= n; i++) if (o[i] in v) print o[i] v[o[i]] }' out.txt

echo "## pass 2: page requests (gdb, same session on a fresh copy of the database)"
echo "## MAP = served by getPageMMap() from the mapping, no getPageNormal()"
echo "## CACHE = getPageMMap() found the page with sqlite3PagerLookup() (write"
echo "##   transaction), no getPageNormal(); in (w) each request also shows"
echo "##   ro/rw (PAGER_GET_READONLY set or not) and the pager state eState"
cp t0.db t.db
# Offset of the instruction after getPageMMap's call to sqlite3PagerLookup():
# there $rax is the page found in the cache (0 = not cached).
B="$(command -v sqlite3)"
LK=$(gdb -q -batch -ex 'disassemble getPageMMap' "$B" |
     awk '/call.*<sqlite3PagerLookup>/ { getline; gsub(/[<+>:]/, "", $2); print $2 }')
gdb -q -batch -ex 'set pagination off' \
  -ex 'dprintf *getPageMMap,"MMAP %d %d %d\n",$rsi,$rcx,((Pager *)$rdi)->eState' \
  -ex "dprintf *getPageMMap+$LK,\"LOOKUP %d\\n\",\$rax != 0" \
  -ex 'dprintf *getPageNormal,"GET %d\n",$rsi' \
  -ex 'dprintf *readDbPage,"READ\n"' \
  -ex 'dprintf *shell_exec,"SQL\n"' \
  -ex 'run t.db < in.sql > /dev/null' "$B" 2>/dev/null |
awk 'function tag() {                 # flags and pager state, (w) only
       if (lbl[n] !~ /^\(w\)/) return ""
       return "/" ((fl % 4 >= 2) ? "ro" : "rw") "/" sn[st + 1]
     }
     function flush() {
       if (m != "") out = out " " m ":MAP" mt
       if (g != "") out = out " " g ":HIT" gt
       m = ""; g = ""
     }
     /^MMAP /    { flush(); m = $2; fl = $3; st = $4; mt = tag() }
     /^LOOKUP 1/ { out = out " " m ":CACHE" mt; m = "" }
     /^GET /     { if (m != $2) { flush(); gt = "" } else gt = mt; m = ""; g = $2 }
     /^READ/     { out = out " " g ":MISS" gt; g = "" }
     /^SQL/      { flush(); print lbl[n++] out; out = "" }
     BEGIN {
       split("startup probe:|(m)|(a)|(b)|(c)|(w) BEGIN|(w) UPDATE|(w) SELECT|(w) COMMIT", lbl, "|")
       split("OPEN READER WRITER_LOCKED WRITER_CACHEMOD WRITER_DBMOD", sn, " ")
       n = 1
     }
     END         { flush(); print lbl[n] out }'
```

</details>

<details>
<summary>Output</summary>

```bash
bash p1-mmap.sh
# -> file size: 22208512 bytes = 5422 pages
# -> ## pass 1: strace of one sqlite3 process
# -> == startup (before the first statement)
# -> main  openat   t.db  O_RDONLY|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db  size  100 offset        0  database header
# -> main  pread64  t.db  size 4096 offset        0  page 1: sqlite_schema
# -> main  pread64  t.db  size   16 offset       24  16 bytes at 24
# -> main  openat   t.db  O_RDONLY
# -> main  openat   t.db  O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# -> main  pread64  t.db  size  100 offset        0  database header
# -> == (m) PRAGMA mmap_size=268435456
# -> == (a) lookup rowid 100000
# -> main  pread64  t.db  size 4096 offset        0  page 1: sqlite_schema
# -> main  pread64  t.db  size   16 offset       24  16 bytes at 24
# -> main  mmap     t.db  length 22208512 offset 0 PROT_READ MAP_SHARED
# -> == (b) same lookup again
# -> == (c) child process updates rowid 1, then same lookup
# -> main  munmap   t.db  length 22208512
# -> main  pread64  t.db  size 4096 offset        0  page 1: sqlite_schema
# -> main  mmap     t.db  length 22208512 offset 0 PROT_READ MAP_SHARED
# -> == (w) BEGIN
# -> main  t.db: none; t.db-journal: none
# -> == (w) UPDATE rowid 100000
# -> main  t.db: none; t.db-journal: openat 1, pwrite64 4
# -> == (w) SELECT rowid 100000
# -> main  t.db: none; t.db-journal: none
# -> == (w) COMMIT
# -> main  t.db: pwrite64 2 (pages 1 2712); t.db-journal: pread64 1, pwrite64 4
# -> == (z) end of input, the CLI closes the database
# -> main  munmap   t.db  length 22208512
# -> child calls on t.db and t.db-journal (not shown): 24
# -> ## .stats per statement
# -> (m) hits: 0 misses: 0
# -> (a) hits: 2 misses: 1
# -> (b) hits: 1 misses: 0
# -> (c) hits: 0 misses: 1
# -> (w) BEGIN hits: 0 misses: 0
# -> (w) UPDATE hits: 1 misses: 3
# -> (w) SELECT hits: 0 misses: 0
# -> (w) COMMIT hits: 1 misses: 0
# -> ## pass 2: page requests (gdb, same session on a fresh copy of the database)
# -> ## MAP = served by getPageMMap() from the mapping, no getPageNormal()
# -> ## CACHE = getPageMMap() found the page with sqlite3PagerLookup() (write
# -> ##   transaction), no getPageNormal(); in (w) each request also shows
# -> ##   ro/rw (PAGER_GET_READONLY set or not) and the pager state eState
# -> startup probe: 1:MISS 1:HIT 1:HIT 1:HIT
# -> (m)
# -> (a) 1:MISS 1:HIT 1:HIT 2:MAP 2616:MAP 2712:MAP
# -> (b) 1:HIT 2:MAP 2616:MAP 2712:MAP
# -> (c) 1:MISS 2:MAP 2616:MAP 2712:MAP
# -> (w) BEGIN
# -> (w) UPDATE 1:HIT/rw/READER 2:MISS/rw/WRITER_LOCKED 2616:MISS/rw/WRITER_LOCKED 2712:MISS/rw/WRITER_LOCKED
# -> (w) SELECT 2:CACHE/ro/WRITER_CACHEMOD 2616:CACHE/ro/WRITER_CACHEMOD 2712:CACHE/ro/WRITER_CACHEMOD
# -> (w) COMMIT 1:HIT/rw/WRITER_CACHEMOD
```

</details>

Lệnh `PRAGMA mmap_size` không đọc gì: vùng map chỉ được tạo ở lần lấy page đầu tiên qua `unixFetch()`. Ở lệnh (a), page 1 là MISS và được đọc bằng `pread64()`, vì lúc đó chưa có vùng map. Lần hỏi page 2 tạo vùng map dài 22208512 byte, đúng bằng kích thước file. Page 2, 2616 và 2712 lấy thẳng từ vùng map, không có lời gọi hệ thống, và không vào `.stats`: lệnh (a) chỉ có 1 MISS và 2 HIT, đều là page 1.

Ở lệnh (b), không còn lời gọi hệ thống nào. Pager vẫn đọc 16 byte ở offset 24, nhưng `unixRead()` chép chúng từ vùng map ([`os_unix.c` dòng 3536-3538](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3536-L3538)). Ở lệnh (c), 16 byte đó cho thấy counter đã đổi. Pager bỏ cache rồi gỡ vùng map bằng `munmap()`, vì file có thể đã bị cắt ngắn ([`pager.c` dòng 5464-5474](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5464-L5474)). Lần hỏi page tiếp theo map lại cả file.

Write transaction (w) cho thấy hai nhánh còn lại của quy tắc đầu:

- **Cursor ghi không dùng vùng map.** `UPDATE` hỏi page qua cursor ghi, không có `PAGER_GET_READONLY`, và pager đã ở trạng thái `WRITER_LOCKED`. Page 2, 2616 và 2712 vì vậy đi vào `getPageNormal()` và là 3 MISS. Ba MISS đó không có `pread64()` nào: vùng map đã có, nên `unixRead()` chép page từ vùng map bằng `memcpy()`.
- **Cursor đọc lấy page từ cache.** `SELECT` hỏi cùng ba page qua cursor đọc, có `PAGER_GET_READONLY`, nên được phép map. Nhưng khi đang có write transaction, `getPageMMap()` tìm page trong cache trước ([`pager.c` dòng 5732-5733](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5732-L5733)). Ba page đã nằm trong cache từ lệnh `UPDATE`, nên lượt 2 in `CACHE` chứ không phải `MAP`, và `.stats` không đếm chúng. Lần tra này là bắt buộc: page 2712 đang bẩn, còn vùng map vẫn giữ bản cũ của nó.

`COMMIT` ghi page 1 và page 2712 bằng `pwrite64()`, như khi không bật mmap.

> Khi bật mmap, `Page cache hits` và `Page cache misses` không còn mô tả việc đọc. Ở lệnh (a), ba trong bốn page được hỏi không xuất hiện trong hai số đó. Ở lệnh `UPDATE` của (w), 3 MISS không có lời gọi hệ thống nào.
## 3. Kích thước cache

`PRAGMA cache_size=N` đặt giới hạn số page của page cache. Mục này đổi N ra số page theo đúng công thức trong source, rồi đo một page trong cache thật sự tốn bao nhiêu byte.

### 3.1. Từ cache_size ra số page

N dương là số page. N âm là một lượng bộ nhớ, khoảng $\lvert N \rvert$ KiB. Hàm `numberOfCachePages()` đổi N âm ra số page ([`pcache.c` dòng 277-292](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L277-L292)):

$$\texttt{nMax} = \left\lfloor \frac{1024 \cdot \lvert N \rvert}{\texttt{szPage} + \texttt{szExtra}} \right\rfloor$$

Ở đây $\texttt{szPage}$ là kích thước page. $\texttt{szExtra}$ là `ROUND8(sizeof(MemPage))`, phần B-tree gắn thêm vào mỗi page để giữ trạng thái đã giải mã của page đó. B-tree truyền `sizeof(MemPage)` cho `sqlite3PagerOpen()` ([`btree.c` dòng 2682-2683](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2682-L2683)), và pager làm tròn lên bội của 8 trước khi chuyển cho page cache ([`pager.c` dòng 5068-5073](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5068-L5073)).

Từ $\texttt{nMax}$, `pcache1Cachesize()` tính thêm hai ngưỡng ([`pcache1.c` dòng 814-832](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L814-L832)). $\texttt{n90pct} = \lfloor 9 \cdot \texttt{nMax} / 10 \rfloor$ là ngưỡng spill ở mục 5.2. Ngưỡng thứ hai tính trên nhóm cache (`PGroup`, mục 4.1). Nhóm cộng `nMax` của các cache trong nó thành `nMaxPage`, và cộng `nMin` của chúng thành `nMinPage` ([`pcache1.c` dòng 158-162](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L158-L162)). Mỗi cache purgeable (cuối mục này) có `nMin` bằng 10 ([dòng 792-795](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L792-L795)). $\texttt{mxPinned} = \texttt{nMaxPage} + 10 - \texttt{nMinPage}$ là giới hạn số page bị ghim của cả nhóm. Ở cấu hình mặc định, mỗi cache có nhóm riêng. Khi đó $\texttt{nMaxPage} = \texttt{nMax}$ và $\texttt{nMinPage} = 10$, nên $\texttt{mxPinned} = \texttt{nMax}$.

Chương trình dưới đây `#include "sqlite3.c"` để đọc thẳng `nMax`, `n90pct`, `mxPinned`, `szExtra` và `szAlloc` trong page cache. Nó so các giá trị đó với số page tự tính bằng công thức trên và với kết quả của `PRAGMA cache_spill`. Không có đối số, pragma này trả số lớn hơn giữa `nMax` và `szSpill`, ngưỡng mà `PRAGMA cache_spill=N` đặt (mục 5.2). `szSpill` mặc định là 1, nên pragma trả đúng `nMax` ([`pcache.c` dòng 350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L350), [dòng 884-886](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L884-L886)). Khi spill bị tắt, nó trả 0 ([`pragma.c` dòng 918-921](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L918-L921)). Cuối cùng, nó thử phạm vi của setting: hai connection, một database attach, đóng rồi mở lại, và đổi page size.

<details>
<summary>Code</summary>

```c
// How PRAGMA cache_size becomes a page limit inside PCache / PCache1.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p2_formula.c -lm -o p2_formula && ./p2_formula
// It creates p2_4096.db, p2_16384.db, p2_aux.db and p2_new.db in the current
// directory.
#include "sqlite3.c"
#include <unistd.h>

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int one_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static PCache1 *pcache1_of(sqlite3 *db, int iDb) {
  Pager *p = sqlite3BtreePager(db->aDb[iDb].pBt);
  return (PCache1 *)p->pPCache->pCache;
}

static void make_db(const char *name, int page_size) {
  sqlite3 *db;
  char sql[128];
  unlink(name);
  sqlite3_open(name, &db);
  snprintf(sql, sizeof sql, "PRAGMA page_size=%d; CREATE TABLE x(a);", page_size);
  run(db, sql);
  sqlite3_close(db);
}

static void row(const char *name, int page_size, int n) {
  sqlite3 *db;
  char sql[64];
  long predicted;
  int memsz = ROUND8(sizeof(MemPage));
  sqlite3_open(name, &db);
  int dflt = one_int(db, "PRAGMA cache_size");
  if (n != -2000) {
    snprintf(sql, sizeof sql, "PRAGMA cache_size=%d", n);
    run(db, sql);
  }
  if (n < 0) predicted = (1024L * -n) / (page_size + memsz);
  else predicted = n;
  int spill = one_int(db, "PRAGMA cache_spill");
  Pager *pg = sqlite3BtreePager(db->aDb[0].pBt);
  PCache *pc = pg->pPCache;
  PCache1 *c1 = (PCache1 *)pc->pCache;
  printf("%5d %7d %7d %9ld %5d %5u %6u %8u %4d/%d %7d\n", page_size, n, dflt,
         predicted, spill, c1->nMax, c1->n90pct, c1->pGroup->mxPinned,
         pc->szExtra, c1->szExtra, c1->szAlloc);
  sqlite3_close(db);
}

int main(void) {
  int hdrsz = 0;
  int sizes[] = {4096, 16384};
  int ns[] = {-500, -2000, -32000, 2000, 100};

  int m = ROUND8(sizeof(MemPage)), h = ROUND8(sizeof(PgHdr));
  int h1 = ROUND8(sizeof(PgHdr1));
  sqlite3_config(SQLITE_CONFIG_PCACHE_HDRSZ, &hdrsz);
  printf("sizeof MemPage %d ROUND8 %d\n", (int)sizeof(MemPage), m);
  printf("sizeof PgHdr   %d ROUND8 %d\n", (int)sizeof(PgHdr), h);
  printf("sizeof PgHdr1  %d ROUND8 %d\n", (int)sizeof(PgHdr1), h1);
  printf("SQLITE_CONFIG_PCACHE_HDRSZ = %d (%d + %d + %d)\n", hdrsz, m, h, h1);

  make_db("p2_4096.db", 4096);
  make_db("p2_16384.db", 16384);
  printf("\n(szExtra = PCache.szExtra / PCache1.szExtra)\n");
  printf(" page       N default predicted spill  nMax n90pct mxPinned  szExtra szAlloc\n");
  for (int i = 0; i < 2; i++)
    for (int j = 0; j < 5; j++)
      row(i == 0 ? "p2_4096.db" : "p2_16384.db", sizes[i], ns[j]);

  int memsz = ROUND8(sizeof(MemPage));
  printf("\nexample: 1024*2000 / (4096+%d) = %d / %d = %.1f -> %d\n", memsz,
         1024 * 2000, 4096 + memsz, 1024.0 * 2000 / (4096 + memsz),
         1024 * 2000 / (4096 + memsz));

  // The setting belongs to one connection and one schema.
  sqlite3 *a, *b;
  make_db("p2_aux.db", 4096);
  sqlite3_open("p2_4096.db", &a);
  sqlite3_open("p2_4096.db", &b);
  run(a, "PRAGMA cache_size=-500");
  printf("\nconn A after cache_size=-500: cache_size %d nMax %u\n",
         one_int(a, "PRAGMA cache_size"), pcache1_of(a, 0)->nMax);
  printf("conn B same file:             cache_size %d nMax %u\n",
         one_int(b, "PRAGMA cache_size"), pcache1_of(b, 0)->nMax);
  sqlite3_close(b);
  sqlite3_close(a);

  sqlite3_open("p2_4096.db", &a);
  run(a, "ATTACH 'p2_aux.db' AS aux; PRAGMA main.cache_size=-500");
  printf("main.cache_size %d nMax %u | aux.cache_size %d nMax %u\n",
         one_int(a, "PRAGMA main.cache_size"), pcache1_of(a, 0)->nMax,
         one_int(a, "PRAGMA aux.cache_size"), pcache1_of(a, 2)->nMax);
  sqlite3_close(a);
  sqlite3_open("p2_4096.db", &a);
  printf("after close and reopen: cache_size %d nMax %u\n",
         one_int(a, "PRAGMA cache_size"), pcache1_of(a, 0)->nMax);
  sqlite3_close(a);

  // A page size change keeps the page count computed for the old page size.
  unlink("p2_new.db");
  sqlite3_open("p2_new.db", &a);
  printf("\nnew empty file: cache_size %d nMax %u\n",
         one_int(a, "PRAGMA cache_size"), pcache1_of(a, 0)->nMax);
  run(a, "PRAGMA page_size=16384; CREATE TABLE x(a)");
  printf("after page_size=16384 and CREATE TABLE: page_size %d nMax %u\n",
         one_int(a, "PRAGMA page_size"), pcache1_of(a, 0)->nMax);
  run(a, "PRAGMA cache_size=-2000");
  printf("after cache_size=-2000 again: nMax %u\n", pcache1_of(a, 0)->nMax);
  sqlite3_close(a);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p2_formula.c -lm -o p2_formula && ./p2_formula
# -> sizeof MemPage 136 ROUND8 136
# -> sizeof PgHdr   80 ROUND8 80
# -> sizeof PgHdr1  56 ROUND8 56
# -> SQLITE_CONFIG_PCACHE_HDRSZ = 272 (136 + 80 + 56)
# ->
# -> (szExtra = PCache.szExtra / PCache1.szExtra)
# ->  page       N default predicted spill  nMax n90pct mxPinned  szExtra szAlloc
# ->  4096    -500   -2000       120   120   120    108      120  136/216    4368
# ->  4096   -2000   -2000       483   483   483    434      483  136/216    4368
# ->  4096  -32000   -2000      7742  7742  7742   6967     7742  136/216    4368
# ->  4096    2000   -2000      2000  2000  2000   1800     2000  136/216    4368
# ->  4096     100   -2000       100   100   100     90      100  136/216    4368
# -> 16384    -500   -2000        30    30    30     27       30  136/216   16656
# -> 16384   -2000   -2000       123   123   123    110      123  136/216   16656
# -> 16384  -32000   -2000      1983  1983  1983   1784     1983  136/216   16656
# -> 16384    2000   -2000      2000  2000  2000   1800     2000  136/216   16656
# -> 16384     100   -2000       100   100   100     90      100  136/216   16656
# ->
# -> example: 1024*2000 / (4096+136) = 2048000 / 4232 = 483.9 -> 483
# ->
# -> conn A after cache_size=-500: cache_size -500 nMax 120
# -> conn B same file:             cache_size -2000 nMax 483
# -> main.cache_size -500 nMax 120 | aux.cache_size -2000 nMax 483
# -> after close and reopen: cache_size -2000 nMax 483
# ->
# -> new empty file: cache_size -2000 nMax 483
# -> after page_size=16384 and CREATE TABLE: page_size 16384 nMax 483
# -> after cache_size=-2000 again: nMax 123
```

</details>

Ba cột `predicted`, `spill` và `nMax` khớp nhau ở mọi dòng. Với page 4096 byte, mẫu số là $4096 + 136 = 4232$, nên giá trị mặc định $-2000$ cho $\lfloor 2048000 / 4232 \rfloor = \lfloor 483.9 \rfloor = 483$ page. Với page 16384 byte, cùng $-2000$ chỉ cho 123 page. N dương thì không phụ thuộc page size: `cache_size=2000` là 2000 page, tức khoảng 31 MiB nếu page dài 16384 byte.

Bốn dòng cuối cho thấy phạm vi của setting:

- **Riêng cho một connection.** Connection B mở cùng file vẫn có $-2000$ sau khi connection A đặt $-500$. Mỗi connection có pager và page cache riêng (mục 7).
- **Riêng cho một database.** `PRAGMA main.cache_size=-500` không đổi cache của database attach `aux` ([`pragma.c` dòng 871-891](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L871-L891)).
- **Mất khi đóng connection.** Mở lại thì về $-2000$. Giá trị này không được ghi vào file. Tài liệu viết: *"The cache size reverts to the default value when the database is closed and reopened"* ([pragma.html](https://www.sqlite.org/pragma.html#pragma_cache_size)).
- **Không tự tính lại khi đổi page size.** File mới mở với page 4096 byte có 483 page. Sau `PRAGMA page_size=16384` và `CREATE TABLE`, giới hạn vẫn là 483 page, giờ mỗi page dài 16384 byte. `sqlite3PcacheSetPageSize()` tính số page trước khi ghi page size mới ([`pcache.c` dòng 359-368](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L359-L368)). Tài liệu nói đúng điều này: *"SQLite remembers the number of pages in the page cache, not the amount of memory used"*. Chạy lại `PRAGMA cache_size=-2000` mới ra 123.

Một file đã có sẵn page size 16384 thì không bị lệch như dòng cuối. Khi mở file, `sqlite3BtreeOpen()` đọc page size từ header và đặt nó cho pager ([`btree.c` dòng 2707](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2707), [dòng 2735](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2735)), rồi mới đặt cache mặc định ([dòng 2811](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2811)). Vì vậy 123 page có ngay từ đầu (mục 8).

`cache_size` chỉ giới hạn cache purgeable, tức cache mà pcache1 được phép bỏ page ra. Pager mở cache với `bPurgeable` bằng `!memDb` ([`pager.c` dòng 5072-5073](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5072-L5073)). `memDb` bật cho database `:memory:`, cho database tạm (temp) khi `temp_store=MEMORY`, và cho database mở với cờ `SQLITE_OPEN_MEMORY` ([`btree.c` dòng 2556-2558](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2556-L2558), [`pager.c` dòng 4815-4816](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4815-L4816)). Với cache non-purgeable, `pcache1Cachesize()` bỏ qua cả thân hàm, nên `nMax` và `n90pct` giữ 0 ([`pcache1.c` dòng 818](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L818)). Cache đó là nơi duy nhất chứa dữ liệu của database, nên không page nào được bỏ ra.

Chương trình dưới đây đặt `PRAGMA cache_size=10` trên database chứa bảng `t`, rồi chèn 1000 row 3000 byte trong một transaction, mỗi row một page lá. Chỉ database chứa `t` đổi giữa các dòng. Trước `COMMIT`, chương trình in `eCreate` và số page bẩn của cache. Sau `COMMIT`, nó in trạng thái của pcache1:

<details>
<summary>Code</summary>

```c
// PRAGMA cache_size limits only a purgeable page cache.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p2_purgeable.c -lm -o p2_purgeable && ./p2_purgeable
// Each case sets PRAGMA cache_size=10 on the database that holds table t, then
// inserts 1000 rows of 3000 bytes (one row per 4096-byte leaf page) in one
// transaction. It prints eCreate and the dirty page count of that database's
// PCache before COMMIT, and its PCache1 state after COMMIT. Only the database
// of t changes between cases. It creates p2_purge.db and p2_purge_main.db in
// the current directory; the temp database of the temp_store=0 case lives in
// an unnamed temporary file.
#include "sqlite3.c"
#include <unistd.h>

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int one_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static int dirty_pages(PCache *pc) {
  int n = 0;
  for (PgHdr *p = pc->pDirty; p; p = p->pDirtyNext) n++;
  return n;
}

// file: main database; temp_store: NULL or a value for PRAGMA temp_store;
// schema: "main" or "temp" (the database that gets the table).
static void one_case(const char *label, const char *file, const char *temp_store,
                     const char *schema) {
  sqlite3 *db;
  char sql[512];
  int iDb = strcmp(schema, "temp") == 0 ? 1 : 0;
  if (strcmp(file, ":memory:") != 0) unlink(file);
  sqlite3_open(file, &db);
  if (temp_store) {
    snprintf(sql, sizeof sql, "PRAGMA temp_store=%s", temp_store);
    run(db, sql);
  }
  snprintf(sql, sizeof sql,
           "CREATE %sTABLE %s.t(b BLOB); PRAGMA %s.cache_size=10; BEGIN;"
           "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)"
           " INSERT INTO %s.t SELECT zeroblob(3000) FROM c;",
           iDb ? "TEMP " : "", schema, schema, schema);
  run(db, sql);
  Pager *pg = sqlite3BtreePager(db->aDb[iDb].pBt);
  PCache *pc = pg->pPCache;
  PCache1 *c1 = (PCache1 *)pc->pCache;
  // Still inside the write transaction.
  int ecreate = pc->eCreate, dirty = dirty_pages(pc);
  run(db, "COMMIT");
  snprintf(sql, sizeof sql, "PRAGMA %s.cache_size", schema);
  int cache_size = one_int(db, sql);
  snprintf(sql, sizeof sql, "PRAGMA %s.page_count", schema);
  int page_count = one_int(db, sql);
  printf("%-23s %12d %5d %10d | %7d %5d | %10d %10d %4u %6u %5u %11u\n", label,
         sqlite3TempInMemory(db), pg->memDb, c1->bPurgeable, ecreate, dirty,
         cache_size, page_count, c1->nMax, c1->n90pct, c1->nPage,
         c1->nRecyclable);
  sqlite3_close(db);
}

int main(void) {
  printf("%-53s | %-13s | after COMMIT\n", "", "before COMMIT");
  printf("%-23s %12s %5s %10s | %7s %5s | %10s %10s %4s %6s %5s %11s\n",
         "database of t", "TempInMemory", "memDb", "bPurgeable", "eCreate",
         "dirty", "cache_size", "page_count", "nMax", "n90pct", "nPage",
         "nRecyclable");
  one_case(":memory:", ":memory:", 0, "main");
  one_case("file p2_purge.db", "p2_purge.db", 0, "main");
  one_case("temp, temp_store=0", "p2_purge_main.db", 0, "temp");
  one_case("temp, temp_store=MEMORY", "p2_purge_main.db", "MEMORY", "temp");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p2_purgeable.c -lm -o p2_purgeable && ./p2_purgeable
# ->                                                       | before COMMIT | after COMMIT
# -> database of t           TempInMemory memDb bPurgeable | eCreate dirty | cache_size page_count nMax n90pct nPage nRecyclable
# -> :memory:                           0     1          0 |       2  1004 |         10       1004    0      0  1004           0
# -> file p2_purge.db                   0     0          1 |       1     9 |         10       1004   10      9     9           9
# -> temp, temp_store=0                 0     0          1 |       1     9 |         10       1004   10      9     9           9
# -> temp, temp_store=MEMORY            1     1          0 |       2  1004 |         10       1004    0      0  1004           0
```

</details>

Hai database trong bộ nhớ giữ cả 1004 page, dù `PRAGMA cache_size` vẫn đọc ra 10. Bước 4 của thuật toán lấy page chỉ dùng lại page cũ khi cache purgeable (mục 4.2), nên mỗi page mới là một dòng cấp mới ([`pcache1.c` dòng 899-902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L899-L902)). `pcacheUnpin()` cũng chỉ đưa page vào LRU khi cache purgeable, nên `nRecyclable` giữ 0 cả sau `COMMIT` ([`pcache.c` dòng 265-271](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L265-L271)). `eCreate` là trường của cache mà mục 4.2 dùng để quyết định có được từ chối tạo page hay không. Nó chỉ thành 1 khi cache purgeable có page bẩn ([`pcache.c` dòng 240-243](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L240-L243)), nên ở hai database trong bộ nhớ nó luôn là 2.

File database và database tạm ở `temp_store` mặc định thì bị giới hạn như mọi file. Database tạm khi đó nằm trong một file tạm không tên. Cache đầy giữ 9 page, tức $\texttt{nMax} - 1$ (mục 3.2), và trước `COMMIT` cả 9 page đều bẩn.

### 3.2. Bộ nhớ của một page

`cache_size` chỉ là giới hạn. Page cache không cấp trước bộ nhớ cho cả giới hạn đó, mà cấp từng dòng cache khi có page mới. Một dòng cache gồm nội dung page và ba phần header, cấp trong một lần ([`pcache1.c` dòng 19-35](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L19-L35)):

<div align="center">

| Phần | Byte ở page 4096 | Thuộc về | Giữ gì |
|:---|---:|:---|:---|
| Nội dung page | 4096 | Page cache | Đúng các byte của page trong file |
| `PgHdr1` | 56 | `pcache1.c` | Số page, con trỏ chuỗi băm, con trỏ danh sách LRU |
| `MemPage` | 136 | `btree.c` | Trạng thái đã giải mã của page: loại page, số cell, vùng trống |
| `PgHdr` | 80 | `pcache.c` | Cờ của page, số lần đang được dùng, con trỏ danh sách page bẩn |
| Cả dòng (`szAlloc`) | 4368 | | $4096 + 136 + 80 + 56$ |

</div>

Công thức ở mục 3.1 chỉ trừ `MemPage` khỏi mỗi KiB. `PgHdr` và `PgHdr1` không nằm trong mẫu số, nên cache 2000 KiB dùng nhiều hơn 2048000 byte một chút.

Chương trình dưới đây đo bộ nhớ khi cache đầy dần. Page cache cấp 20 dòng cache đầu tiên trong một lần, thành một khối cấp sẵn (bulk). Phần 1 đặt `cache_size=-32000` rồi đọc từng page lá một, mỗi row nằm trọn một page lá. Nó in số page trong cache (`nPage`), số ô của bảng băm (`nHash`), số dòng chưa dùng của khối cấp sẵn (`free`), `SQLITE_DBSTATUS_CACHE_USED`, và `sqlite3_memory_used()`. Hai số sau được in theo hiệu với lúc vừa mở database, vì cả hai cộng cả struct `Pager`, mà struct này chứa đường dẫn file ([`pager.c` dòng 4916-4929](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4916-L4929)). Cột `d_mem` là phần `sqlite3_memory_used()` tăng so với dòng trước. Phần 2 đọc 3000 page với cache mặc định để làm đầy cache, rồi so phần tăng của `sqlite3_memory_used()` và của heap glibc (trường `uordblks` của `mallinfo2()`) với số page mới.

<details>
<summary>Code</summary>

```c
// What one cached page really costs, and that cache_size is not preallocated.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p2_memory.c -lm -o p2_memory && ./p2_memory
// It creates p2_mem.db (page_size 4096) in the current directory.
// CACHE_USED and sqlite3_memory_used() are printed relative to the value
// right after open: the Pager allocation holds the full path names of the
// database, journal and WAL files, so absolute values depend on the directory.
// For the same reason glibc's chunk reuse differs between directories, so the
// glibc heap is only compared over the filling of the cache in Part 2.
#include "sqlite3.c"
#include <malloc.h>
#include <unistd.h>

typedef struct Snap {
  int cache_used, npage, nhash, nfree;
  long mem_used, heap;
} Snap;

static Snap base;

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int schema_used(sqlite3 *db) {
  int cur, hi;
  sqlite3_db_status(db, SQLITE_DBSTATUS_SCHEMA_USED, &cur, &hi, 0);
  return cur;
}

static PCache1 *pcache1_of(sqlite3 *db) {
  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  return (PCache1 *)p->pPCache->pCache;
}

// Bytes in use as glibc sees them (chunk sizes, including malloc overhead).
static long heap_in_use(void) { return (long)mallinfo2().uordblks; }

// glibc x86-64 chunk size for a sqlite3Malloc(n): mem1.c asks malloc() for
// ROUND8(n)+8 (8-byte size prefix); glibc adds its 8-byte size field and
// rounds up to 16 (minimum chunk 32).
static long glibc_chunk(long n) {
  long r = ((n + 7) & ~7L) + 8;
  long c = (r + 8 + 15) & ~15L;
  return c < 32 ? 32 : c;
}

static Snap snap(sqlite3 *db) {
  Snap s;
  int hi;
  PCache1 *c1 = pcache1_of(db);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_USED, &s.cache_used, &hi, 0);
  s.mem_used = (long)sqlite3_memory_used();
  s.heap = heap_in_use();
  s.npage = c1->nPage;
  s.nhash = c1->nHash;
  s.nfree = 0;
  for (PgHdr1 *f = c1->pFree; f; f = f->pNext) s.nfree++;
  return s;
}

static void show(const char *label, Snap s, Snap prev) {
  printf("%-30s %5d %5d %4d %9d %9ld %+8ld\n", label, s.npage, s.nhash,
         s.nfree, s.cache_used - base.cache_used, s.mem_used - base.mem_used,
         s.mem_used - prev.mem_used);
}

// Read rowid lo..hi through st; each row is alone on its leaf page.
static void read_rows(sqlite3_stmt *st, int lo, int hi) {
  for (int i = lo; i <= hi; i++) {
    sqlite3_bind_int(st, 1, i);
    while (sqlite3_step(st) == SQLITE_ROW) {}
    sqlite3_reset(st);
  }
}

// A NULL rowid makes OP_SeekRowid jump away: the statement opens its cursor
// and the read transaction but fetches no page of the table.
static void dry_run(sqlite3_stmt *st) {
  sqlite3_bind_null(st, 1);
  while (sqlite3_step(st) == SQLITE_ROW) {}
  sqlite3_reset(st);
}

int main(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  Snap s0, s1, s2, s3, s4, s5, s6, s7;

  // 400 rows in t and 3000 rows in f; a 3000-byte row needs its own
  // 4096-byte leaf page.
  unlink("p2_mem.db");
  sqlite3_open("p2_mem.db", &db);
  run(db, "PRAGMA page_size=4096;"
          "CREATE TABLE t(b BLOB); CREATE TABLE f(b BLOB);"
          "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<400)"
          " INSERT INTO t SELECT zeroblob(3000) FROM c;"
          "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<3000)"
          " INSERT INTO f SELECT zeroblob(3000) FROM c;");
  sqlite3_close(db);

  printf("Part 1: cache_size=-32000, pages fetched one by one\n");
  printf("%-30s nPage nHash free CACHE_USED  mem_used    d_mem\n", "state");
  sqlite3_open("p2_mem.db", &db);
  base = s0 = snap(db);
  int schema0 = schema_used(db);
  show("open", s0, s0);
  printf("  nMax %u at open\n", pcache1_of(db)->nMax);
  run(db, "PRAGMA cache_size=-32000");
  s1 = snap(db);
  show("PRAGMA cache_size=-32000", s1, s0);
  PCache1 *c1 = pcache1_of(db);
  long other = s1.mem_used - s0.mem_used - sqlite3MallocSize(c1->pBulk);
  printf("  nMax %u szAlloc %d pBulk %d bytes = %d slots, other %ld bytes\n",
         c1->nMax, c1->szAlloc, sqlite3MallocSize(c1->pBulk),
         sqlite3MallocSize(c1->pBulk) / c1->szAlloc, other);
  // The pragma needs the schema, so it loads it first: measure what it holds.
  int schema1 = schema_used(db);
  printf("  SCHEMA_USED %d -> %d = +%d, other %ld: %s\n", schema0, schema1,
         schema1 - schema0, other, schema1 - schema0 == other ? "match" : "MISMATCH");
  sqlite3_prepare_v2(db, "SELECT length(b) FROM t WHERE rowid=?1", -1, &st, 0);
  dry_run(st);
  s2 = snap(db);
  show("statement ready", s2, s1);
  // Pages in cache: page 1 + root of t + one leaf per rowid read.
  read_rows(st, 1, 18);
  s3 = snap(db);
  show("rowid 1..18", s3, s2);
  read_rows(st, 19, 19);
  s4 = snap(db);
  show("rowid 19", s4, s3);
  read_rows(st, 20, 254);
  s5 = snap(db);
  show("rowid 20..254", s5, s4);
  read_rows(st, 255, 255);
  s6 = snap(db);
  show("rowid 255", s6, s5);
  read_rows(st, 256, 298);
  s7 = snap(db);
  show("rowid 256..298", s7, s6);
  sqlite3_finalize(st);
  sqlite3_close(db);

  printf("\nPart 2: default cache_size, cache filled to its limit\n");
  printf("%-30s nPage nHash free CACHE_USED  mem_used    d_mem\n", "state");
  sqlite3_open("p2_mem.db", &db);
  base = snap(db);
  Pager *pg = sqlite3BtreePager(db->aDb[0].pBt);
  sqlite3_prepare_v2(db, "SELECT length(b) FROM f WHERE rowid=?1", -1, &st, 0);
  dry_run(st);
  Snap a = snap(db);
  show("statement ready", a, base);
  read_rows(st, 1, 3000);
  Snap b = snap(db);
  show("rowid 1..3000 of f", b, a);
  c1 = pcache1_of(db);
  printf("  cache_size %d nMax %u nPage %u nRecyclable %u\n",
         db->aDb[0].pSchema->cache_size, c1->nMax, c1->nPage, c1->nRecyclable);

  int n = b.npage;
  int per_formula = (int)(pg->pageSize + pg->nExtra + sizeof(PgHdr) + 5 * sizeof(void *));
  long fixed = sqlite3MallocSize(pg) + (long)pg->pageSize;
  int sz8 = ROUND8(c1->szAlloc);
  int bulk = sqlite3MallocSize(c1->pBulk);
  int fresh = n - bulk / c1->szAlloc;
  long hash_mem = (c1->nHash - 256) * 8L;
  long grow_mem = b.mem_used - a.mem_used;
  long grow_heap = b.heap - a.heap;
  long hash_heap = glibc_chunk(c1->nHash * 8L) - glibc_chunk(256 * 8L);
  long chunk = glibc_chunk(c1->szAlloc);

  printf("\nPer-page cost of the %d cached pages:\n", n);
  printf("  CACHE_USED - (sqlite3MallocSize(pPager) + pageSize) = %ld = %d*%d: %s\n",
         b.cache_used - fixed, n, per_formula,
         b.cache_used - fixed == (long)n * per_formula ? "match" : "MISMATCH");
  printf("    %d = pageSize %d + nExtra %d + sizeof(PgHdr) %d + 5*sizeof(void*) %d\n",
         per_formula, (int)pg->pageSize, pg->nExtra, (int)sizeof(PgHdr),
         (int)(5 * sizeof(void *)));
  printf("  nPage*szAlloc = %d*%d = %d\n", n, c1->szAlloc, n * c1->szAlloc);
  printf("  sqlite3_memory_used: +%ld = %d new pages*%d + hash %d->%u slots %+ld: %s\n",
         grow_mem, fresh, sz8, 256, c1->nHash, hash_mem,
         grow_mem == (long)fresh * sz8 + hash_mem ? "match" : "MISMATCH");
  printf("    all pages: bulk %d + %d*%d = %ld = %.1f per page\n", bulk, fresh, sz8,
         bulk + (long)fresh * sz8, (bulk + (double)fresh * sz8) / n);
  printf("  glibc uordblks: +%ld = %d new pages*%ld + hash %+ld: %s\n", grow_heap,
         fresh, chunk, hash_heap,
         grow_heap == fresh * chunk + hash_heap ? "match" : "MISMATCH");
  printf("    all pages: chunk(%d) %ld + %d*%ld = %ld = %.1f per page\n", bulk,
         glibc_chunk(bulk), fresh, chunk, glibc_chunk(bulk) + fresh * chunk,
         (glibc_chunk(bulk) + (double)fresh * chunk) / n);
  sqlite3_finalize(st);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p2_memory.c -lm -o p2_memory && ./p2_memory
# -> Part 1: cache_size=-32000, pages fetched one by one
# -> state                          nPage nHash free CACHE_USED  mem_used    d_mem
# -> open                               0   256    0         0         0       +0
# ->   nMax 483 at open
# -> PRAGMA cache_size=-32000           1   256   19      4352     88376   +88376
# ->   nMax 7742 szAlloc 4368 pBulk 87360 bytes = 20 slots, other 1016 bytes
# ->   SCHEMA_USED 0 -> 1016 = +1016, other 1016: match
# -> statement ready                    1   256   19      4352     88376       +0
# -> rowid 1..18                       20   256    0     87040     88376       +0
# -> rowid 19                          21   256    0     91392     92744    +4368
# -> rowid 20..254                    256   256    0   1114112   1119224 +1026480
# -> rowid 255                        257   512    0   1118464   1125640    +6416
# -> rowid 256..298                   300   512    0   1305600   1313464  +187824
# ->
# -> Part 2: default cache_size, cache filled to its limit
# -> state                          nPage nHash free CACHE_USED  mem_used    d_mem
# -> statement ready                    1   256   19      4352     88376   +88376
# -> rowid 1..3000 of f               482   512    0   2097664   2108440 +2020064
# ->   cache_size -2000 nMax 483 nPage 482 nRecyclable 482
# ->
# -> Per-page cost of the 482 cached pages:
# ->   CACHE_USED - (sqlite3MallocSize(pPager) + pageSize) = 2097664 = 482*4352: match
# ->     4352 = pageSize 4096 + nExtra 136 + sizeof(PgHdr) 80 + 5*sizeof(void*) 40
# ->   nPage*szAlloc = 482*4368 = 2105376
# ->   sqlite3_memory_used: +2020064 = 462 new pages*4368 + hash 256->512 slots +2048: match
# ->     all pages: bulk 87360 + 462*4368 = 2105376 = 4368.0 per page
# ->   glibc uordblks: +2027456 = 462 new pages*4384 + hash +2048: match
# ->     all pages: chunk(87360) 87376 + 462*4384 = 2112784 = 4383.4 per page
```

</details>

Output cho thấy bốn điều:

- **Không có gì được cấp trước.** Ngay sau khi mở, `nPage` là 0. Giới hạn 7742 page không đổi lượng bộ nhớ dùng: bộ nhớ chỉ tăng theo số page thật sự được đọc.
- **20 dòng đầu cấp một lần.** Page đầu tiên vào cache khi `PRAGMA cache_size` chạy. Pragma này cần schema, nên SQLite tải schema trước, và việc đó đọc page 1 ([`mkpragmatab.tcl` dòng 194-195](https://github.com/sqlite/sqlite/blob/version-3.53.4/tool/mkpragmatab.tcl#L194-L195), [`pragma.c` dòng 521-524](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L521-L524)). Page đó làm `sqlite3_memory_used()` tăng 88376 byte. Trong đó 87360 byte là khối cấp sẵn cho 20 dòng cache, $20 \cdot 4368$ ([`pcache1.c` dòng 297-313](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L297-L313)). Số 20 là `SQLITE_DEFAULT_PCACHE_INITSZ` ([`sqliteInt.h` dòng 742-744](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h#L742-L744)). 1016 byte còn lại đúng bằng phần tăng của `SQLITE_DBSTATUS_SCHEMA_USED` ở dòng `SCHEMA_USED`, tức bộ nhớ của schema vừa tải. Vì vậy 19 page tiếp theo không cấp thêm gì, và page thứ 21 mới cấp riêng 4368 byte.
- **Bảng băm nhân đôi khi đầy.** Page thứ 257 làm `nHash` từ 256 thành 512 (mục 4.4). `sqlite3_memory_used()` tăng $4368 + 512 \cdot 8 - 256 \cdot 8 = 6416$ byte.
- **Cache đầy giữ `nMax - 1` page.** Với cache mặc định, cache dừng ở 482 page, không phải 483. Lý do là page cache bắt đầu dùng lại page cũ khi $\texttt{nPage} + 1 \ge \texttt{nMax}$ (mục 4.2).

`CACHE_USED` không đếm bộ nhớ thật. Nó là một công thức trên số page, $4352$ byte mỗi page cộng một phần cố định ([`pager.c` dòng 6877-6887](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6877-L6887)). 4352 là $4096 + 136 + 80 + 5 \cdot 8$: công thức tính `PgHdr1` là 40 byte thay vì 56, và bỏ qua bảng băm. Vì vậy ba cách đếm cho ba con số mỗi page:

<div align="center">

| Cách đếm | Byte mỗi page | 482 page (byte) |
|:---|---:|---:|
| `CACHE_USED`, công thức của pager | 4352 | 2097664 |
| `szAlloc`, `sqlite3_memory_used()` | 4368 | 2105376 |
| Chunk của glibc | 4384 | 2112784 |

</div>

Chunk của glibc lớn hơn `szAlloc` 16 byte: 8 byte SQLite ghi kích thước ở đầu mỗi khối, 8 byte header của chính glibc. 20 page đầu chung một chunk, nên trung bình là 4383.4 byte. Theo `szAlloc`, 482 page dùng 2105376 byte, tức $2105376 / 1048576 \approx 2.01$ MiB, nhiều hơn 2048000 byte mà `-2000` hứa.

## 4. Hit, miss và thay thế page

Page cache của SQLite có hai tầng code. `pcache.c` là phần pager dùng. Nó giữ cờ của từng page và danh sách page bẩn. `pcache1.c` là bản cài mặc định của giao diện `sqlite3_pcache_methods2`. Nó giữ bảng băm, danh sách LRU và bộ nhớ của page ([`pcache1.c` dòng 13-17](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L13-L17)). Ứng dụng có thể thay `pcache1.c` bằng bản cài khác qua `SQLITE_CONFIG_PCACHE2`. Note này chỉ nói về bản mặc định.

### 4.1. Cấu trúc dữ liệu

Hình dưới vẽ các cấu trúc đó ở một thời điểm. B-tree đang giữ page 1, cursor đang giữ page gốc 2 và page nhánh 531. Hai page bẩn 1044 và 812 chờ commit. Ba page sạch 556, 300 và 44 không ai giữ:

<p align="center">
  <img src="images/pcache_structures.svg" alt="Một dòng cache ở page 4096 byte gồm nội dung page 4096 byte, PgHdr1 56 byte, MemPage 136 byte và PgHdr 80 byte, tổng 4368 byte. Bảng băm apHash 256 ô: ô 1 chứa page 1, ô 2 chứa page 2, ô 19 chứa page 531, ô 20 chứa page 1044, ô 44 chứa chuỗi 812, 556, 300, 44. Danh sách LRU vòng từ anchor lru: 556 vừa thả, 300, 44 bị thay thế trước. Danh sách page bẩn từ pDirty: 1044 mới nhất tới 812 cũ nhất ở pDirtyTail. Page đang dùng 1, 2, 531 không nằm trong LRU: B-tree giữ page 1 suốt transaction, cursor giữ page gốc 2 và page nhánh 531. nPage bằng 8, nRecyclable bằng 3, nPinned bằng 5">
</p>

Mỗi page trong cache nằm trong bảng băm. Ngoài ra nó ở đúng một trong bốn trạng thái, xác định bởi hai trường:

<div align="center">

| Trạng thái | `PgHdr.nRef` | `PgHdr.flags` | Nằm ở đâu | Thay thế được không |
|:---|---:|:---|:---|:---|
| Đang dùng, sạch | > 0 | `CLEAN` | Không ở danh sách nào | Không |
| Đang dùng, bẩn | > 0 | `DIRTY` | Danh sách page bẩn | Không |
| Sạch, không ai dùng | 0 | `CLEAN` | Danh sách LRU | Có, từ cuối danh sách |
| Bẩn, không ai dùng | 0 | `DIRTY` | Danh sách page bẩn | Chỉ sau khi ghi xuống (mục 5) |

</div>

`nRef` đếm số lần page đang được dùng: mỗi lần lấy page tăng 1, mỗi lần thả giảm 1 ([`pcache.c` dòng 538-542](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L538-L542)). Khi `nRef` về 0, page sạch được đưa lên đầu danh sách LRU. Page bẩn thì được dời lên đầu danh sách page bẩn ([`pcache.c` dòng 547-562](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L547-L562)). pcache1 gọi một page là bị ghim khi nó không nằm trong danh sách LRU ([`pcache1.c` dòng 129-134](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L129-L134)). Vì vậy với pcache1, page bẩn cũng là page bị ghim, dù không ai đang dùng nó. Note dùng "bị ghim" theo đúng nghĩa đó, và gọi page có `nRef` lớn hơn 0 là page đang dùng.

Các trường quyết định thuật toán ở mục 4.2 nằm trong `struct PCache1` ([`pcache1.c` dòng 175-203](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L175-L203)) và `struct PGroup` ([dòng 158-165](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L158-L165)):

<div align="center">

| Trường | Nghĩa |
|:---|:---|
| `nPage` | Số page đang nằm trong bảng băm |
| `nRecyclable` | Số page trong danh sách LRU |
| `nMax`, `n90pct` | Giới hạn số page và 90% của nó (mục 3.1) |
| `nHash`, `apHash` | Số ô và mảng ô của bảng băm, mỗi ô là một chuỗi `PgHdr1` |
| `pFree`, `pBulk` | Các dòng còn trống trong khối cấp sẵn (mục 3.2) |
| `PGroup.lru` | Phần tử neo (anchor) của danh sách LRU vòng: `pLruNext` là page vừa thả, `pLruPrev` là page sẽ bị thay thế trước |
| `PGroup.mxPinned` | Giới hạn số page bị ghim của cả nhóm |

</div>

Số page bị ghim không lưu thành một trường. pcache1 tính nó mỗi lần cần: $\texttt{nPinned} = \texttt{nPage} - \texttt{nRecyclable}$ ([`pcache1.c` dòng 885](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L885)).

Mỗi page cache thuộc một nhóm `PGroup`, và các cache trong một nhóm dùng lại page của nhau. Ở build mặc định có thread-safe, mỗi cache có nhóm riêng, nên connection này không lấy page của connection khác ([`pcache1.c` dòng 703-724](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L703-L724)). Chỉ khi build với `SQLITE_ENABLE_MEMORY_MANAGEMENT`, hay build không thread-safe có cấp buffer qua `SQLITE_CONFIG_PAGECACHE`, mọi cache mới chung một nhóm toàn cục.

### 4.2. Thuật toán lấy page

Pager luôn gọi `sqlite3PcacheFetch()` với `createFlag` 3. `pcache.c` AND số đó với trường `eCreate` của cache, rồi chuyển kết quả cho `xFetch` của pcache1, cũng dưới tên `createFlag` ([`pcache.c` dòng 416-427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L416-L427)). Trường `eCreate` bằng 1 khi cache purgeable có page bẩn, và bằng 2 trong mọi trường hợp khác ([dòng 414](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L414)). Vì vậy pcache1 nhận một trong ba giá trị:

<div align="center">

| `createFlag` | Khi nào | Nghĩa |
|---:|:---|:---|
| 0 | Chỉ tra, không tạo | Không có thì trả NULL |
| 1 | Cache purgeable có page bẩn | Chỉ tạo page mới khi việc đó rẻ, tức không phải spill |
| 2 | Không có page bẩn, hay cache non-purgeable | Tạo page mới bằng mọi giá |

</div>

`pcache1Fetch()` làm theo năm bước, ghi trong comment ở [`pcache1.c` dòng 958-995](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L958-L995). Hình dưới vẽ năm bước đó cùng phần việc của pager trước và sau:

<p align="center">
  <img src="images/fetch_steps.svg" alt="Lưu đồ lấy page P: getPageNormal gọi sqlite3PcacheFetch. Bước 1 tra bảng băm, có thì bước 2 ghim page và trả về, là HIT. Không có thì bước 3, chỉ xét khi createFlag bằng 1, tức cache có page bẩn: nếu nPinned lớn hơn hoặc bằng n90pct thì từ chối, sqlite3PcacheFetchStress spill một page bẩn rồi hỏi lại với createFlag 2, bỏ qua bước 3. Bước 4: nếu cache purgeable, nPage cộng 1 lớn hơn hoặc bằng nMax và LRU không rỗng thì dùng lại page ở cuối LRU. Không thì bước 5 cấp dòng cache mới. Sau đó gắn P vào đầu chuỗi băm. Nếu P nằm trong file thì MISS, readDbPage đọc bằng pread64. Nếu P nằm sau cuối file thì ghi 0, không tính MISS">
</p>

Quy tắc của từng bước, theo source:

1. **Tra bảng băm.** Ô `apHash[P % nHash]`, đi theo chuỗi `pNext` tới page có `iKey` bằng P ([`pcache1.c` dòng 1010-1012](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L1010-L1012)).
2. **Có thì ghim và trả về.** Page đang nằm trong LRU được gỡ ra, `nRecyclable` giảm 1 ([dòng 1018-1023](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L1018-L1023), [dòng 578-593](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L578-L593)). Không có và `createFlag` bằng 0 thì trả NULL.
3. **Từ chối khi cache gần đầy page bị ghim.** Với `createFlag` 1, pcache1 trả NULL nếu $\texttt{nPinned} \ge \texttt{mxPinned}$, nếu $\texttt{nPinned} \ge \texttt{n90pct}$, hay nếu heap đang thiếu và số page trong LRU ít hơn số page bị ghim ([dòng 883-894](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L883-L894)). Ở cấu hình mặc định, $\texttt{mxPinned} = \texttt{nMax}$, nên điều kiện có tác dụng là `n90pct`. Heap đang thiếu là cờ `nearlyFull` của bộ cấp phát. Cờ bật khi một lần cấp phát đưa heap tới sát soft heap limit, cách giới hạn không quá kích thước của chính lần cấp phát đó, và tắt ở lần cấp phát sau còn dư ([`malloc.c` dòng 260-275](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L260-L275), [`pcache1.c` dòng 520-526](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L520-L526)). Không đặt soft heap limit thì cờ không bao giờ bật. Comment của bước 3 ở dòng 967-976 không nhắc tới `n90pct`, nên không khớp với code.
4. **Dùng lại page ở cuối LRU.** Nếu cache purgeable, LRU không rỗng, và $\texttt{nPage} + 1 \ge \texttt{nMax}$ hay heap đang thiếu, page ở `lru.pLruPrev` bị gỡ khỏi bảng băm và dùng lại cho P ([dòng 899-916](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L899-L916)).
5. **Cấp dòng mới.** Lấy một dòng trống của khối cấp sẵn, hết thì gọi `sqlite3Malloc()` ([dòng 918-923](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L918-L923), [dòng 431-467](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L431-L467)).

Sau bước 4 hay 5, page được gắn vào đầu chuỗi `apHash[P % nHash]` và `nPage` tăng 1 ([dòng 925-939](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L925-L939)). Trước đó, nếu $\texttt{nPage} \ge \texttt{nHash}$, bảng băm được nhân đôi ([dòng 896](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L896)).

Khi bước 3 từ chối, `getPageNormal()` gọi `sqlite3PcacheFetchStress()`. Hàm này spill một page bẩn rồi gọi lại `xFetch` với `createFlag` 2, nên lần thứ hai bỏ qua bước 3 ([`pcache.c` dòng 451-489](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L451-L489)). Sau một lần spill, page vừa ghi thành page sạch và vào đầu LRU. Vì vậy khi cache đã đầy, bước 4 của lần gọi thứ hai có page để dùng lại. Mục 5.2 nói cách chọn page để spill.

Khi cache không có page bẩn, `createFlag` là 2, nên bước 3 không từ chối lần nào và không có spill. Cache khi đó chỉ thay page sạch theo LRU, như ở mục 4.3.

### 4.3. LRU và page bị thay thế

Chương trình dưới đây cho thấy bước 1, 2, 4 và 5 bằng trạng thái thật của pcache1. Bảng `t` có 40 row, mỗi row chiếm trọn một page lá, nên row `id` nằm ở page `id + 2`. Cache đặt `cache_size=10`. Sau mỗi lệnh tra một row, chương trình in số HIT và MISS của lệnh, `nPage`, `nRecyclable`, danh sách LRU từ đầu tới cuối, và page vừa rời cache (`left`). Một hàm SQL `state()` gọi giữa lúc tra cho thấy page nào đang dùng.

<details>
<summary>Code</summary>

```c
// Shows pcache1 hit, miss and LRU replacement from its internal state:
// a read-only workload of single-row lookups with PRAGMA cache_size=10.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p3_lru.c -lm -o p3_lru && ./p3_lru
#include "sqlite3.c"
#include <stdio.h>

#define NROW 40

static int leaf_of[NROW + 1];
static int root_pgno;

static void lab_exec(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static PCache1 *lab_cache(sqlite3 *db) {
  Pager *pager = sqlite3BtreePager(db->aDb[0].pBt);
  return (PCache1 *)pager->pPCache->pCache;
}

// Every page in the hash table, sorted by page number.
static int lab_pages(PCache1 *c, unsigned *out) {
  int n = 0;
  for (unsigned i = 0; i < c->nHash; i++)
    for (PgHdr1 *p = c->apHash[i]; p; p = p->pNext) out[n++] = p->iKey;
  for (int i = 1; i < n; i++)
    for (int j = i; j > 0 && out[j - 1] > out[j]; j--) {
      unsigned t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
    }
  return n;
}

// LRU list from the most recently unpinned page to the recycle end.
static void lab_lru(PCache1 *c, char *buf) {
  buf[0] = 0;
  for (PgHdr1 *p = c->pGroup->lru.pLruNext; !p->isAnchor; p = p->pLruNext)
    sprintf(buf + strlen(buf), "%s%u", buf[0] ? " " : "", p->iKey);
}

// Pages with nRef > 0 (referenced by the pager user) and whether pcache1
// keeps them off the LRU list.
static void lab_pinned(PCache1 *c, char *buf) {
  buf[0] = 0;
  for (unsigned i = 0; i < c->nHash; i++)
    for (PgHdr1 *p = c->apHash[i]; p; p = p->pNext) {
      PgHdr *h = (PgHdr *)p->page.pExtra;
      if (h->nRef > 0)
        sprintf(buf + strlen(buf), "%s%u(nRef=%d,%s)", buf[0] ? " " : "",
                p->iKey, (int)h->nRef,
                PAGE_IS_PINNED(p) ? "off-LRU" : "on-LRU");
    }
}

static void state_func(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  sqlite3 *db = sqlite3_context_db_handle(ctx);
  PCache1 *c = lab_cache(db);
  char lru[512], pin[512];
  lab_lru(c, lru);
  lab_pinned(c, pin);
  printf("  inside state(): nPage=%u nRecyclable=%u\n", c->nPage, c->nRecyclable);
  printf("  inside state(): nRef>0: %s\n", pin);
  printf("  inside state(): LRU head..tail: %s\n", lru);
  sqlite3_result_int(ctx, 0);
}

static void lab_lookup(sqlite3 *db, int id, int with_state) {
  PCache1 *c = lab_cache(db);
  unsigned before[64], after[64];
  int nb = lab_pages(c, before);
  const char *sql = with_state ? "SELECT state() FROM t WHERE id=?"
                               : "SELECT length(b) FROM t WHERE id=?";
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  sqlite3_bind_int(st, 1, id);
  if (with_state) printf("SELECT state() FROM t WHERE id=%d\n", id);
  while (sqlite3_step(st) == SQLITE_ROW) {
  }
  sqlite3_finalize(st);
  int hit, miss, hw;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_HIT, &hit, &hw, 1);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_MISS, &miss, &hw, 1);
  int na = lab_pages(c, after);
  char left[64] = "-";
  for (int i = 0; i < nb; i++) {
    int found = 0;
    for (int j = 0; j < na; j++) found |= before[i] == after[j];
    if (!found) sprintf(left, "%u", before[i]);
  }
  char lru[512];
  lab_lru(c, lru);
  printf("id=%-2d leaf=%-2d hit=%d miss=%d", id, leaf_of[id], hit, miss);
  printf(" nPage=%u nRecyclable=%u left=%-2s LRU: %s\n", c->nPage,
         c->nRecyclable, left, lru);
}

int main(void) {
  sqlite3 *db;
  sqlite3_open("lru.db", &db);
  lab_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE t(id INTEGER PRIMARY KEY, b BLOB);"
               "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c"
               " WHERE i<40) INSERT INTO t SELECT i, zeroblob(3000) FROM c;");
  sqlite3_close(db);

  // Leaf page of each row: leaves in path order hold ids 1..NROW.
  sqlite3_open("lru.db", &db);
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db,
      "SELECT pageno, pagetype, ncell FROM dbstat WHERE name='t' ORDER BY path",
      -1, &st, 0);
  int id = 0, nleaf = 0, ninterior = 0;
  while (sqlite3_step(st) == SQLITE_ROW) {
    if (strcmp((const char *)sqlite3_column_text(st, 1), "leaf") == 0) {
      leaf_of[++id] = sqlite3_column_int(st, 0);
      nleaf += sqlite3_column_int(st, 2) == 1;
    } else {
      if (ninterior++ == 0) root_pgno = sqlite3_column_int(st, 0);
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  printf("table t: root page %d, %d interior page(s), %d leaves with 1 cell each\n",
         root_pgno, ninterior, nleaf);
  printf("leaf of id 1..40:");
  for (int i = 1; i <= NROW; i++) printf(" %d", leaf_of[i]);
  printf("\n");

  // Measured connection.
  sqlite3_open("lru.db", &db);
  sqlite3_create_function(db, "state", 0, SQLITE_UTF8, 0, state_func, 0, 0);
  lab_exec(db, "PRAGMA cache_size=10");
  PCache1 *c = lab_cache(db);
  int hit, miss, hw;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_HIT, &hit, &hw, 1);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_MISS, &miss, &hw, 1);
  char lru[512];
  lab_lru(c, lru);
  printf("after PRAGMA cache_size=10: nMax=%u n90pct=%u nHash=%u hit=%d"
         " miss=%d nPage=%u nRecyclable=%u LRU: %s\n", c->nMax, c->n90pct,
         c->nHash, hit, miss, c->nPage, c->nRecyclable, lru);
  int seq[] = {1, 2, 3, 4, 5, 6, 7, 2, 8, 9, 10, 2, 1};
  for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); i++)
    lab_lookup(db, seq[i], i == 7);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p3_lru.c -lm -o p3_lru && ./p3_lru
# -> table t: root page 2, 1 interior page(s), 40 leaves with 1 cell each
# -> leaf of id 1..40: 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42
# -> after PRAGMA cache_size=10: nMax=10 n90pct=9 nHash=256 hit=1 miss=1 nPage=1 nRecyclable=1 LRU: 1
# -> id=1  leaf=3  hit=1 miss=2 nPage=3 nRecyclable=3 left=-  LRU: 1 3 2
# -> id=2  leaf=4  hit=2 miss=1 nPage=4 nRecyclable=4 left=-  LRU: 1 4 2 3
# -> id=3  leaf=5  hit=2 miss=1 nPage=5 nRecyclable=5 left=-  LRU: 1 5 2 4 3
# -> id=4  leaf=6  hit=2 miss=1 nPage=6 nRecyclable=6 left=-  LRU: 1 6 2 5 4 3
# -> id=5  leaf=7  hit=2 miss=1 nPage=7 nRecyclable=7 left=-  LRU: 1 7 2 6 5 4 3
# -> id=6  leaf=8  hit=2 miss=1 nPage=8 nRecyclable=8 left=-  LRU: 1 8 2 7 6 5 4 3
# -> id=7  leaf=9  hit=2 miss=1 nPage=9 nRecyclable=9 left=-  LRU: 1 9 2 8 7 6 5 4 3
# -> SELECT state() FROM t WHERE id=2
# ->   inside state(): nPage=9 nRecyclable=6
# ->   inside state(): nRef>0: 1(nRef=1,off-LRU) 2(nRef=1,off-LRU) 4(nRef=1,off-LRU)
# ->   inside state(): LRU head..tail: 9 8 7 6 5 3
# -> id=2  leaf=4  hit=3 miss=0 nPage=9 nRecyclable=9 left=-  LRU: 1 4 2 9 8 7 6 5 3
# -> id=8  leaf=10 hit=2 miss=1 nPage=9 nRecyclable=9 left=3  LRU: 1 10 2 4 9 8 7 6 5
# -> id=9  leaf=11 hit=2 miss=1 nPage=9 nRecyclable=9 left=5  LRU: 1 11 2 10 4 9 8 7 6
# -> id=10 leaf=12 hit=2 miss=1 nPage=9 nRecyclable=9 left=6  LRU: 1 12 2 11 10 4 9 8 7
# -> id=2  leaf=4  hit=3 miss=0 nPage=9 nRecyclable=9 left=-  LRU: 1 4 2 12 11 10 9 8 7
# -> id=1  leaf=3  hit=2 miss=1 nPage=9 nRecyclable=9 left=7  LRU: 1 3 2 4 12 11 10 9 8
```

</details>

Mỗi lệnh tra hỏi ba page: page 1 lúc bắt đầu read transaction, page gốc 2, rồi page lá. Output đi qua đủ các bước:

- **Bước 5, cache còn chỗ.** Từ `id=1` tới `id=7`, mỗi page lá mới là một MISS và `nPage` tăng 1, từ 3 tới 9. Page 1 đã vào cache từ lúc `PRAGMA cache_size`, nên HIT ngay từ `id=1`. Page gốc HIT từ `id=2` trở đi.
- **Cache 10 page chỉ giữ 9 page.** Khi `nPage` là 9, $9 + 1 \ge 10$, nên mọi MISS sau đó dùng lại page cũ thay vì cấp thêm. `nPage` đứng ở 9.
- **Bước 2, HIT trên page trong LRU.** Lệnh `SELECT state() FROM t WHERE id=2` tìm thấy page 4 trong bảng băm. Giữa lúc tra, page 1, 2 và 4 có `nRef` bằng 1 và đều nằm ngoài LRU, nên `nRecyclable` là 6. Đó là page 1 mà B-tree giữ suốt read transaction ([`btree.c` dòng 3451](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3451)) và đường đi của cursor từ gốc tới lá. Sau lệnh, page 4 về đầu LRU: `1 4 2 9 8 7 6 5 3`.
- **Bước 4, dùng lại page ở cuối LRU.** `id=8` cần page 10 và lấy chỗ của page 3, page ở cuối danh sách. `id=9` lấy chỗ của page 5, không phải page 4, vì lần HIT trước đã đưa page 4 lên đầu. Đó là tính chất của LRU: page vừa dùng được giữ lâu hơn.
- **Page bị thay thế là MISS ở lần sau.** `id=1` cuối cùng cần lại page 3, đã rời cache ở `id=8`, nên là MISS và lấy chỗ của page 7.

Thứ tự đầu LRU sau mỗi lệnh luôn là `1 <lá> 2`. Khi đóng cursor, B-tree thả page gốc trước rồi tới page lá ([`btree.c` dòng 693-696](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L693-L696)). Page 1 được thả sau cùng, lúc read transaction kết thúc ([`btree.c` dòng 3485-3503](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3485-L3503)). Mỗi lần thả đưa page lên đầu LRU ([`pcache1.c` dòng 1096-1105](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L1096-L1105)). Page 1 và page gốc được dùng ở mọi lệnh, nên trong lab này chúng luôn nằm gần đầu và không bị thay thế lần nào.

> Page bị thay thế là page được thả lâu nhất, không phải page vào cache sớm nhất. Page được hỏi ở mọi lần tra, như page 1 và page gốc, vì vậy không bị thay thế lần nào trong lab này.

### 4.4. Bảng băm

Bảng băm của pcache1 dùng chuỗi (chaining). Ô của page P là `P % nHash`. Page mới được gắn vào đầu chuỗi. Bảng bắt đầu với 256 ô ngay khi tạo cache ([`pcache1.c` dòng 791](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L791)), và nhân đôi mỗi khi `nPage` chạm `nHash`. Khi nhân đôi, mọi page được băm lại theo `nHash` mới ([`pcache1.c` dòng 544-567](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L544-L567)). `pcache1ResizeHash()` chỉ có nhánh nhân đôi, nên bảng không thu nhỏ khi page rời cache.

Chương trình dưới đây đọc 4 row có page lá là 44, 300, 556 và 812, cùng dư 44 khi chia cho 256, rồi quét cả bảng `t` có 1100 page lá. Nó in các ô có page và lúc `nHash` đổi:

<details>
<summary>Code</summary>

```c
// Shows the pcache1 hash table: nHash right after open, the chain of one
// slot (slot = iKey % nHash), and nHash doubling when nPage reaches nHash.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p3_hash.c -lm -o p3_hash && ./p3_hash
#include "sqlite3.c"
#include <stdio.h>

#define NROW 1100

static int leaf_of[NROW + 1];
static unsigned demo[4];
static unsigned last_page, last_hash;

static void lab_exec(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static PCache1 *lab_cache(sqlite3 *db) {
  Pager *pager = sqlite3BtreePager(db->aDb[0].pBt);
  return (PCache1 *)pager->pPCache->pCache;
}

static int lab_chain_len(PCache1 *c, unsigned slot) {
  int n = 0;
  for (PgHdr1 *p = c->apHash[slot]; p; p = p->pNext) n++;
  return n;
}

static void lab_hash_line(PCache1 *c) {
  unsigned best = 0;
  for (unsigned i = 0; i < c->nHash; i++)
    if (lab_chain_len(c, i) > lab_chain_len(c, best)) best = i;
  printf("  slot = iKey %% %u for pages %u %u %u %u: %u %u %u %u;"
         " longest chain: slot %u, %d page(s)\n", c->nHash, demo[0], demo[1],
         demo[2], demo[3], demo[0] % c->nHash, demo[1] % c->nHash,
         demo[2] % c->nHash, demo[3] % c->nHash, best, lab_chain_len(c, best));
}

static void watch_func(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  PCache1 *c = lab_cache(sqlite3_context_db_handle(ctx));
  if (c->nHash != last_hash) {
    printf("nPage=%u nHash=%u -> nPage=%u nHash=%u\n", last_page, last_hash,
           c->nPage, c->nHash);
    lab_hash_line(c);
  }
  last_page = c->nPage;
  last_hash = c->nHash;
  sqlite3_result_int(ctx, 0);
}

int main(void) {
  sqlite3 *db;
  sqlite3_open("hash.db", &db);
  lab_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE t(id INTEGER PRIMARY KEY, b BLOB);"
               "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c"
               " WHERE i<1100) INSERT INTO t SELECT i, zeroblob(3000) FROM c;");
  sqlite3_close(db);

  sqlite3_open("hash.db", &db);
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db,
      "SELECT pageno, pagetype, path, ncell FROM dbstat WHERE name='t'"
      " ORDER BY path", -1, &st, 0);
  int id = 0;
  printf("interior pages of t (page path ncell):");
  while (sqlite3_step(st) == SQLITE_ROW) {
    if (strcmp((const char *)sqlite3_column_text(st, 1), "leaf") == 0)
      leaf_of[++id] = sqlite3_column_int(st, 0);
    else
      printf(" [%d %s %d]", sqlite3_column_int(st, 0),
             (const char *)sqlite3_column_text(st, 2), sqlite3_column_int(st, 3));
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  printf("\ntable t: %d leaves, pages %d..%d\n", id, leaf_of[1], leaf_of[NROW]);

  // Four rows whose leaf pages are congruent modulo 256.
  int demo_id[4], nd = 0;
  for (int i = 1; i <= NROW && nd < 4; i++)
    if (leaf_of[i] % 256 == 44) {
      demo_id[nd] = i;
      demo[nd++] = leaf_of[i];
    }

  sqlite3_open("hash.db", &db);
  sqlite3_create_function(db, "watch", 0, SQLITE_UTF8, 0, watch_func, 0, 0);
  PCache1 *c = lab_cache(db);
  printf("after sqlite3_open: nHash=%u nPage=%u\n", c->nHash, c->nPage);
  lab_exec(db, "PRAGMA cache_size=2000");
  printf("after PRAGMA cache_size=2000: nMax=%u nHash=%u nPage=%u\n", c->nMax,
         c->nHash, c->nPage);

  for (int i = 0; i < 4; i++) {
    char sql[64];
    sprintf(sql, "SELECT length(b) FROM t WHERE id=%d", demo_id[i]);
    lab_exec(db, sql);
  }
  printf("after reading ids %d %d %d %d: nPage=%u, cached pages by slot:\n",
         demo_id[0], demo_id[1], demo_id[2], demo_id[3], c->nPage);
  for (unsigned i = 0; i < c->nHash; i++) {
    if (!c->apHash[i]) continue;
    printf("  apHash[%u]:", i);
    for (PgHdr1 *p = c->apHash[i]; p; p = p->pNext) printf(" %u", p->iKey);
    printf("\n");
  }
  lab_hash_line(c);

  printf("full scan SELECT watch() FROM t:\n");
  last_page = c->nPage;
  last_hash = c->nHash;
  lab_exec(db, "SELECT watch() FROM t");
  printf("after the scan: nPage=%u nHash=%u\n", c->nPage, c->nHash);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p3_hash.c -lm -o p3_hash && ./p3_hash
# -> interior pages of t (page path ncell): [2 / 2] [531 /000/ 399] [532 /001/ 382] [1044 /002/ 316]
# -> table t: 1100 leaves, pages 3..1105
# -> after sqlite3_open: nHash=256 nPage=0
# -> after PRAGMA cache_size=2000: nMax=2000 nHash=256 nPage=1
# -> after reading ids 42 298 552 808: nPage=9, cached pages by slot:
# ->   apHash[1]: 1
# ->   apHash[2]: 2
# ->   apHash[19]: 531
# ->   apHash[20]: 1044 532
# ->   apHash[44]: 812 556 300 44
# ->   slot = iKey % 256 for pages 44 300 556 812: 44 44 44 44; longest chain: slot 44, 4 page(s)
# -> full scan SELECT watch() FROM t:
# -> nPage=256 nHash=256 -> nPage=257 nHash=512
# ->   slot = iKey % 512 for pages 44 300 556 812: 44 300 44 300; longest chain: slot 20, 3 page(s)
# -> nPage=512 nHash=512 -> nPage=513 nHash=1024
# ->   slot = iKey % 1024 for pages 44 300 556 812: 44 300 556 812; longest chain: slot 20, 2 page(s)
# -> nPage=1024 nHash=1024 -> nPage=1025 nHash=2048
# ->   slot = iKey % 2048 for pages 44 300 556 812: 44 300 556 812; longest chain: slot 1, 1 page(s)
# -> after the scan: nPage=1105 nHash=2048
```

</details>

Bốn page lá cùng nằm trong ô 44, và chuỗi xếp từ page mới nhất: `812 556 300 44`. Tra page 44 phải đi qua 4 phần tử. Page 1044 và 532 cùng dư 20 nên chung ô 20. Bảng nhân đôi ở page thứ 257, 513 và 1025. Mỗi lần như vậy, các page chung ô tách ra: với 512 ô, 44 và 556 còn chung ô 44. Với 1024 ô, cả bốn page đã ở bốn ô riêng.

Vì bảng nhân đôi ngay khi số page bằng số ô, độ dài trung bình của một chuỗi không vượt quá 1. Một lần HIT vì vậy chỉ tốn một phép chia lấy dư và vài lần so sánh, không phụ thuộc cache lớn hay nhỏ.

### 4.5. Tỉ lệ hit theo kích thước cache

Mục 4.3 cho thấy cơ chế trên 10 page. Mục này đo nó trên một bảng thật: bảng `t` có 200000 row, 3 tầng, gồm page gốc, 14 page nhánh và 5406 page lá. Một lệnh tra 100000 rowid. Mọi lần tra dùng cùng một cursor, và cursor giữ page gốc giữa các lần tra ([`btree.c` dòng 5565-5573](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5565-L5573)). Vì vậy mỗi lần tra chỉ hỏi hai page: một page nhánh và một page lá.

Chương trình chạy hai dãy khoá. Dãy `hash` lấy rowid từ một hàm băm, nên gần như ngẫu nhiên đều. Dãy `mul` lấy rowid $(2654435761 \cdot i \bmod 200000) + 1$, tức $(35761 \cdot i \bmod 200000) + 1$ vì $2654435761 = 13272 \cdot 200000 + 35761$. Đó là một bước nhảy cố định qua không gian khoá. Với mỗi `cache_size`, chương trình in `nMax`, HIT, MISS, và số HIT do ba mô hình dự đoán. Mô hình U giả sử khoá ngẫu nhiên đều. Mô hình R dùng khoảng cách dùng lại (reuse distance) $d$: số page lá khác nhau được hỏi giữa hai lần hỏi cùng một page lá. Với LRU, lần hỏi thứ hai là HIT khi $d$ đủ nhỏ so với cache. Mô hình S chạy lại đúng các quy tắc của pcache1 trên dãy page được hỏi.

<details>
<summary>Code</summary>

```bash
# Hit rate of 100000 random point lookups as a function of cache_size,
# measured with the CLI (.stats on) and predicted by three models, and the
# binomial spread of model U for the hash keys.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p4_curve.sh
set -e
export LC_ALL=C
N_LOOK=100000

# --- database: rowid table, 200000 rows of 100-byte deterministic values ---
sqlite3 p4.db <<'EOF'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)
INSERT INTO t SELECT i, CAST(printf('%0100d', i) AS BLOB) FROM c;
EOF

# --- tree shape from dbstat (level = number of '/xxx' parts in path) ---
echo "== tree shape"
sqlite3 p4.db <<'EOF'
SELECT 'level ' || lv || ': ' || count(*) || ' ' || pagetype || ' pages'
  FROM (SELECT (length(path)-1)/4 AS lv, pagetype FROM dbstat WHERE name='t')
  GROUP BY lv, pagetype ORDER BY lv;
SELECT 'L (leaves) = ' || sum(pagetype='leaf')
    || ', I (interior below root) = ' || (sum(pagetype='internal')-1)
    || ', table pages = ' || count(*)
    || ', page_count = ' || (SELECT page_count FROM pragma_page_count)
  FROM dbstat WHERE name='t';
SELECT 'leaves with ' || ncell || ' cells: ' || count(*)
  FROM dbstat WHERE name='t' AND pagetype='leaf' GROUP BY ncell ORDER BY ncell;
EOF
L=$(sqlite3 p4.db "SELECT count(*) FROM dbstat WHERE name='t' AND pagetype='leaf'")
I=$(sqlite3 p4.db "SELECT count(*)-1 FROM dbstat WHERE name='t' AND pagetype='internal'")

# --- the two key sequences (i = 1..100000) ---
K_MUL="(g.value*2654435761)%200000+1"
# 31-bit hash: a=i*2654435761 mod 2^31; b=a^(a>>15); c=b*1597334677 mod 2^31;
# d=c^(c>>13); key=d%200000+1.  x^y is written (x|y)-(x&y).
A="((g.value*2654435761)&2147483647)"
B="(($A|($A>>15))-($A&($A>>15)))"
C="(($B*1597334677)&2147483647)"
K_HASH="((($C|($C>>13))-($C&($C>>13)))%200000+1)"

query() {  # $1 = key expression
  echo "SELECT count(*), sum(length(t.v)) FROM generate_series(1,$N_LOOK) AS g JOIN t ON t.id = $1;"
}

echo "== plan of the workload (multiplicative keys)"
sqlite3 p4.db "EXPLAIN QUERY PLAN $(query "$K_MUL")" | sed 1d
sqlite3 p4.db "EXPLAIN $(query "$K_MUL")" \
  | awk '$2=="OpenRead" || $2=="SeekRowid" || $2=="VNext" {print $1, $2, "p1=" $3, "p2=" $4}'

# --- "interior leaf" page numbers of every lookup, in lookup order.
# Rowids are 1..200000 in path order, so the running sum of ncell over the
# leaves is the largest rowid of each leaf; the parent of leaf /xxx/yyy/ is /xxx/.
page_seq() {  # $1 = key expression, $2 = output file
  sqlite3 p4.db > "$2" <<EOF
CREATE TEMP TABLE r(hi INTEGER PRIMARY KEY, leaf INTEGER, parent INTEGER);
INSERT INTO r SELECT sum(l.ncell) OVER (ORDER BY l.path), l.pageno, p.pageno
  FROM dbstat AS l JOIN dbstat AS p
    ON p.name='t' AND p.path=substr(l.path,1,5)
 WHERE l.name='t' AND l.pagetype='leaf';
SELECT (SELECT parent || ' ' || leaf FROM r WHERE hi >= $1 ORDER BY hi LIMIT 1)
  FROM generate_series(1,$N_LOOK) AS g ORDER BY g.value;
EOF
}
page_seq "$K_MUL" seq_mul.txt
page_seq "$K_HASH" seq_hash.txt
for s in mul hash; do
  if [ $s = mul ]; then k="$K_MUL"; else k="$K_HASH"; fi
  sqlite3 p4.db "SELECT '$s keys: ' || count(DISTINCT $k) || ' distinct keys' FROM generate_series(1,$N_LOOK) AS g;" | tr -d '\n'
  echo ", $(cut -d' ' -f2 seq_$s.txt | sort -u | wc -l) distinct leaves," \
       "$(cut -d' ' -f1 seq_$s.txt | sort -u | wc -l) distinct interior pages"
done

# --- reuse distance: for a leaf seen before at lookup p and again at t,
# d = number of distinct leaves looked up in p+1..t-1 (Fenwick tree that
# marks the last occurrence of every leaf). Writes "d count" lines.
reuse_hist() {  # $1 = page sequence file
  awk -v n=$N_LOOK '
    function low(i,  b) { b = 1; while (int(i / b) % 2 == 0) b *= 2; return b }
    function add(i, v) { for (; i <= n; i += low(i)) bit[i] += v }
    function sum(i,  s) { s = 0; for (; i > 0; i -= low(i)) s += bit[i]; return s }
    { t = NR
      if ($2 in last) { p = last[$2]; d = sum(t-1) - sum(p); h[d]++; add(p, -1) }
      add(t, 1); last[$2] = t }
    END { for (d in h) print d, h[d] }' "$1" | sort -n
}
reuse_hist seq_mul.txt > hist_mul.txt
reuse_hist seq_hash.txt > hist_hash.txt
echo "== reuse distance d of multiplicative keys (d count)"
cat hist_mul.txt
echo "== gap g of multiplicative keys (lookups from one lookup of a leaf to the next;"
echo "   shift = key change after g lookups, (g*2654435761) mod 200000 as -100000..99999)"
awk '{ if ($2 in last) h[NR - last[$2]]++; last[$2] = NR } END { for (g in h) print g, h[g] }' \
  seq_mul.txt | sort -n | while read g c; do
  s=$(( (g * 2654435761) % 200000 ))
  if [ $s -ge 100000 ]; then s=$((s - 200000)); fi
  echo "gap $g: $c times, shift $s"
done
echo "== reuse distance d of hash keys: $(wc -l < hist_hash.txt) distinct values," \
     "min $(head -1 hist_hash.txt | cut -d' ' -f1), max $(tail -1 hist_hash.txt | cut -d' ' -f1)," \
     "$(awk '{s+=$2} END {print s}' hist_hash.txt) reuses"

# --- models. U and R count hits = 1 (page 1 at transaction start)
#     + (N_LOOK - I) interior hits (each interior page misses once)
#     + leaf hits.  C = leaves the full cache can hold = nMax - 1 - 2 - I
#     (nMax-1 slots, page 1 and the root pinned, I interior pages).
# U (uniform keys, LRU): before the cache is full, leaf misses = distinct
#   leaves seen; full after T = ln(1-C/L)/ln(1-1/L) lookups, then a leaf
#   hits with probability C/L.
#   leaf misses = C + (N_LOOK-T)*(1-C/L) if C < L, else L*(1-(1-1/L)^N_LOOK)
# R (reuse distance): a lookup hits its leaf iff the leaf was seen before
#   and d <= nMax - 18 (= C - 1); summed over the histogram.
# S (simulation of pcache1): pages 1 and root pinned; per lookup release
#   the previous leaf then the previous interior page to the LRU head, fetch
#   the interior page then the leaf; a fetch of an uncached page recycles
#   the LRU tail when nPage+1 >= nMax, else nPage++.  Prints hits and
#   interior misses.
model_u() {  # $1 = nMax
  awk -v m=$1 -v L=$L -v I=$I -v n=$N_LOOK 'BEGIN {
    C = m - 3 - I
    if (C < L) { T = log(1 - C/L) / log(1 - 1/L); miss = C + (n - T) * (1 - C/L) }
    else miss = L * (1 - exp(n * log(1 - 1/L)))
    printf "%d", 1 + (n - I) + (n - miss) + 0.5 }'
}
model_r() {  # $1 = nMax, $2 = histogram file
  awk -v m=$1 -v I=$I -v n=$N_LOOK '$1 <= m - 18 { lh += $2 }
    END { printf "%d", 1 + (n - I) + lh }' "$2"
}
model_s() {  # $1 = nMax, $2 = page sequence file
  awk -v m=$1 '
    function unlink(x) { nx[pv[x]] = nx[x]; pv[nx[x]] = pv[x]; inlru[x] = 0 }
    function release(x) { nx[x] = nx[0]; pv[x] = 0; pv[nx[0]] = x; nx[0] = x; inlru[x] = 1 }
    function fetch(x, isint,  y) {
      if (x in cached) { hit++; if (inlru[x]) unlink(x); return }
      if (isint) imiss++
      if (npage + 1 >= m && nx[0] != 0) { y = pv[0]; unlink(y); delete cached[y] }
      else npage++
      cached[x] = 1 }
    BEGIN { nx[0] = 0; pv[0] = 0; cached[1] = 1; npage = 1; release(1)
            fetch(1, 0); fetch(2, 0) }
    { if (NR > 1) { release(pl); release(pi) }
      fetch($1, 1); fetch($2, 0); pi = $1; pl = $2 }
    END { printf "%d %d", hit, imiss }' "$2"
}

run() {  # $1 = cache_size argument, $2 = key expression, $3 = histogram, $4 = sequence
  out=$(printf '.stats on\nPRAGMA cache_size=%s;\nPRAGMA cache_spill;\n%s\n' "$1" "$(query "$2")" \
        | sqlite3 p4.db)
  nmax=$(echo "$out" | grep -E '^[0-9]+$')
  hit=$(echo "$out" | grep 'Page cache hits' | tail -1 | awk '{print $4}')
  miss=$(echo "$out" | grep 'Page cache misses' | tail -1 | awk '{print $4}')
  s=$(model_s "$nmax" "$4")
  u=$(model_u "$nmax")
  printf "%6s %5d %7d %7d %7d %6.2f%% %7d %7d %7d %3d\n" "$1" "$nmax" "$hit" "$miss" \
    $((hit + miss)) "$(echo "$hit $miss" | awk '{print 100*$1/($1+$2)}')" \
    "$u" "$(model_r "$nmax" "$3")" ${s% *} ${s#* }
  echo "$1 $nmax $hit $u ${s#* }" >> rows.txt
}
HDR=" cache  nMax    hits  misses   total   rate  hits_U  hits_R  hits_S imS"
echo "== multiplicative keys, one fresh process per size"
echo "$HDR"
for c in -500 -1000 -2000 -4000 -8000 -16000 -24000 -32000 2309 2310 3871 3872 3877 5422 5423; do
  run "$c" "$K_MUL" hist_mul.txt seq_mul.txt
done
echo "== hash keys, one fresh process per size"
echo "$HDR"
: > rows.txt
for c in -500 -1000 -2000 -4000 -8000 -16000 -24000 -32000; do
  run "$c" "$K_HASH" hist_hash.txt seq_hash.txt
done

# --- binomial spread of model U for the hash rows. U treats the leaf
# lookups after the cache is full as independent draws that hit with
# probability p = C/L, so n = N_LOOK - T (the same T as in model_u, not
# rounded), sigma = sqrt(n p (1-p)), dev = hits - hits_U.  If C >= L the
# cache never evicts a leaf: U has no such draws (n "-"), p is 1, sigma is
# 0 and dev/sigma is not computed ("-").  A row where S counts more interior
# misses than I also gets U corrected by them: hits_U - (imS - I).
echo "== hash keys: model U as n binomial draws after the cache is full"
echo " cache  nMax     C        n       p  sigma    hits  hits_U   dev  dev/sigma"
awk -v L=$L -v I=$I -v N=$N_LOOK '{
    m = $2; C = m - 3 - I; dev = $3 - $4
    if (C < L) {
      T = log(1 - C/L) / log(1 - 1/L); n = N - T; p = C/L; sg = sqrt(n * p * (1 - p))
      printf "%6s %5d %5d %8.1f %7.4f %6.1f %7d %7d %5d %10.2f\n", $1, m, C, n, p, sg, $3, $4, dev, dev / sg
      if ($5 > I) {
        uc = $4 - ($5 - I)
        fix[++k] = sprintf("%s: hits_U - (imS - I) = %d - (%d - %d) = %d, hits - that = %d = %.2f sigma",
                           $1, $4, $5, I, uc, $3 - uc, ($3 - uc) / sg)
      }
    } else
      printf "%6s %5d %5d %8s %7.4f %6.1f %7d %7d %5d %10s\n", $1, m, C, "-", 1, 0, $3, $4, dev, "-"
  }
  END { for (j = 1; j <= k; j++) print fix[j] }' rows.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash p4_curve.sh
# -> == tree shape
# -> level 0: 1 internal pages
# -> level 1: 14 internal pages
# -> level 2: 5406 leaf pages
# -> L (leaves) = 5406, I (interior below root) = 14, table pages = 5421, page_count = 5422
# -> leaves with 15 cells: 1
# -> leaves with 37 cells: 5405
# -> == plan of the workload (multiplicative keys)
# -> |--SCAN g VIRTUAL TABLE INDEX 0x3:
# -> `--SEARCH t USING INTEGER PRIMARY KEY (rowid=?)
# -> 3 OpenRead p1=1 p2=2
# -> 13 SeekRowid p1=1 p2=18
# -> 18 VNext p1=0 p2=9
# -> mul keys: 100000 distinct keys, 5406 distinct leaves, 14 distinct interior pages
# -> hash keys: 78760 distinct keys, 5406 distinct leaves, 14 distinct interior pages
# -> == reuse distance d of multiplicative keys (d count)
# -> 2292 26406
# -> 3854 6
# -> 3855 187
# -> 3856 1093
# -> 3857 2218
# -> 3858 1453
# -> 3859 206
# -> 5404 28928
# -> 5405 34097
# -> == gap g of multiplicative keys (lookups from one lookup of a leaf to the next;
# ->    shift = key change after g lookups, (g*2654435761) mod 200000 as -100000..99999)
# -> gap 2293: 26406 times, shift -27
# -> gap 4435: 5163 times, shift 35
# -> gap 6728: 63022 times, shift 8
# -> gap 15749: 2 times, shift -11
# -> gap 22477: 1 times, shift -3
# -> == reuse distance d of hash keys: 5406 distinct values, min 0, max 5405, 94594 reuses
# -> == multiplicative keys, one fresh process per size
# ->  cache  nMax    hits  misses   total   rate  hits_U  hits_R  hits_S imS
# ->   -500   120   99987  100015  200002  49.99%  101891   99987   99987  14
# ->  -1000   241   99987  100015  200002  49.99%  104126   99987   99987  14
# ->  -2000   483   99987  100015  200002  49.99%  108586   99987   99987  14
# ->  -4000   967   99987  100015  200002  49.99%  117471   99987   99987  14
# ->  -8000  1935   99987  100015  200002  49.99%  135076   99987   99987  14
# -> -16000  3871  126393   73609  200002  63.20%  169361  126393  126393  14
# -> -24000  5807  194581    5421  200002  97.29%  194581  194581  194581  14
# -> -32000  7742  194581    5421  200002  97.29%  194581  194581  194581  14
# ->   2309  2309   99987  100015  200002  49.99%  141810   99987   99987  14
# ->   2310  2310  126393   73609  200002  63.20%  141828  126393  126393  14
# ->   3871  3871  126393   73609  200002  63.20%  169361  126393  126393  14
# ->   3872  3872  126399   73603  200002  63.20%  169378  126399  126399  14
# ->   3877  3877  131556   68446  200002  65.78%  169464  131556  131556  14
# ->   5422  5422  160484   39518  200002  80.24%  194572  160484  160484  14
# ->   5423  5423  194581    5421  200002  97.29%  194581  194581  194581  14
# -> == hash keys, one fresh process per size
# ->  cache  nMax    hits  misses   total   rate  hits_U  hits_R  hits_S imS
# ->   -500   120  101836   98166  200002  50.92%  101891  101905  101836  83
# ->  -1000   241  104138   95864  200002  52.07%  104126  104138  104138  14
# ->  -2000   483  108684   91318  200002  54.34%  108586  108684  108684  14
# ->  -4000   967  117769   82233  200002  58.88%  117471  117769  117769  14
# ->  -8000  1935  135262   64740  200002  67.63%  135076  135262  135262  14
# -> -16000  3871  169234   30768  200002  84.62%  169361  169234  169234  14
# -> -24000  5807  194581    5421  200002  97.29%  194581  194581  194581  14
# -> -32000  7742  194581    5421  200002  97.29%  194581  194581  194581  14
# -> == hash keys: model U as n binomial draws after the cache is full
# ->  cache  nMax     C        n       p  sigma    hits  hits_U   dev  dev/sigma
# ->   -500   120   103  99896.0  0.0191   43.2  101836  101891   -55      -1.27
# ->  -1000   241   224  99771.2  0.0414   63.0  104138  104126    12       0.19
# ->  -2000   483   466  99512.7  0.0862   88.5  108684  108586    98       1.11
# ->  -4000   967   950  98955.3  0.1757  119.7  117769  117471   298       2.49
# ->  -8000  1935  1918  97631.4  0.3548  149.5  135262  135076   186       1.24
# -> -16000  3871  3854  93254.1  0.7129  138.2  169234  169361  -127      -0.92
# -> -24000  5807  5790        -  1.0000    0.0  194581  194581     0          -
# -> -32000  7742  7725        -  1.0000    0.0  194581  194581     0          -
# -> -500: hits_U - (imS - I) = 101891 - (83 - 14) = 101822, hits - that = 14 = 0.32 sigma
```

</details>

Mọi dòng có $\texttt{hits} + \texttt{misses} = 200002$: 2 lần hỏi mỗi lần tra, cộng page 1 lúc bắt đầu lệnh và page gốc ở lần tra đầu tiên. Chương trình C dưới đây in đúng các page được hỏi trong 3 lần tra đầu, để thấy 2 lần hỏi mỗi lần tra và 2 lần hỏi thêm ở đầu lệnh:

<details>
<summary>Code</summary>

```c
// Page fetches of each lookup in the p4 workload (3 lookups, one statement,
// one cursor on t), with hit or miss for every fetch and the pager counters.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p4_trace.c -lm -o p4_trace && ./p4_trace
#include "sqlite3.c"
#include <stdio.h>

static sqlite3_pcache_methods2 orig;
static sqlite3_pcache *traced;      // pcache of the main database while tracing
static char buf[4096];              // fetches since the last label
static int seen[64], nseen;         // page numbers fetched, for the dbstat map
static Pager *pager;
static i64 last_hit, last_miss;

// Same result as one xFetch call: a page found in the cache is returned
// (and pinned) by the first call; otherwise the second call creates it.
static sqlite3_pcache_page *lab_fetch(sqlite3_pcache *p, unsigned key, int flag) {
  sqlite3_pcache_page *r = orig.xFetch(p, key, 0);
  int hit = r != 0;
  if (!hit) r = orig.xFetch(p, key, flag);
  if (p == traced) {
    int i;
    snprintf(buf + strlen(buf), sizeof buf - strlen(buf), " %u %s,", key, hit ? "hit" : "miss");
    for (i = 0; i < nseen && seen[i] != (int)key; i++) {}
    if (i == nseen && nseen < 64) seen[nseen++] = key;
  }
  return r;
}

// Print the fetches collected since the previous label, then start a new one.
static void flush(const char *what) {
  i64 h = pager->aStat[PAGER_STAT_HIT], m = pager->aStat[PAGER_STAT_MISS];
  size_t n = strlen(buf);
  if (n) buf[n - 1] = 0;
  printf("%-24s fetch:%s  (pager hits +%lld, misses +%lld)\n", what, n ? buf : " none",
         h - last_hit, m - last_miss);
  last_hit = h; last_miss = m; buf[0] = 0;
}

static char label[48] = "statement start";
// Key of lookup i, printed before SeekRowid uses it (not deterministic,
// so it is evaluated once per row, right before the seek).
static void lab_key(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  i64 i = sqlite3_value_int64(argv[0]), k = (i * 2654435761LL) % 200000 + 1;
  flush(label);
  snprintf(label, sizeof label, "lookup %lld key %lld", i, k);
  sqlite3_result_int64(ctx, k);
}

static void exec(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) { printf("error: %s\n", err); exit(1); }
}

int main(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  sqlite3_pcache_methods2 lab;
  const char *q = "SELECT count(*), sum(length(t.v)) FROM (VALUES(1),(2),(3)) AS g"
                  " JOIN t ON t.id = lab_key(g.column1)";
  char sql[1024], row[64] = "";
  int i;

  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &orig);
  lab = orig;
  lab.xFetch = lab_fetch;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &lab);

  remove("p4t.db");
  sqlite3_open("p4t.db", &db);
  exec(db, "PRAGMA page_size=4096;"
           "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
           "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)"
           " INSERT INTO t SELECT i, CAST(printf('%0100d', i) AS BLOB) FROM c;");
  sqlite3_close(db);

  // Fresh connection, as in one run of p4_curve.sh.
  sqlite3_open("p4t.db", &db);
  sqlite3_create_function(db, "lab_key", 1, SQLITE_UTF8, 0, lab_key, 0, 0);
  pager = sqlite3BtreePager(db->aDb[0].pBt);
  traced = pager->pPCache->pCache;

  exec(db, "PRAGMA cache_size=-2000;");
  flush("PRAGMA cache_size=-2000");
  sqlite3_prepare_v2(db, q, -1, &st, 0);
  flush("prepare");
  while (sqlite3_step(st) == SQLITE_ROW)
    snprintf(row, sizeof row, "%d|%d", sqlite3_column_int(st, 0), sqlite3_column_int(st, 1));
  flush(label);
  printf("%-24s %s\n", "result row", row);
  sqlite3_finalize(st);
  traced = 0;

  sqlite3_prepare_v2(db, "SELECT pageno, name, path, pagetype FROM dbstat"
                         " WHERE pageno=?1 AND name IN ('t','sqlite_schema')", -1, &st, 0);
  for (i = 0; i < nseen; i++) {
    sqlite3_bind_int(st, 1, seen[i]);
    if (sqlite3_step(st) == SQLITE_ROW)
      printf("page %4d: %-13s %-10s %s\n", sqlite3_column_int(st, 0),
             (const char *)sqlite3_column_text(st, 1), (const char *)sqlite3_column_text(st, 2),
             (const char *)sqlite3_column_text(st, 3));
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);

  snprintf(sql, sizeof sql, "EXPLAIN QUERY PLAN %s", q);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  while (sqlite3_step(st) == SQLITE_ROW)
    printf("plan: %s\n", (const char *)sqlite3_column_text(st, 3));
  sqlite3_finalize(st);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DSQLITE_ENABLE_DBSTAT_VTAB p4_trace.c -lm -o p4_trace && ./p4_trace
# -> PRAGMA cache_size=-2000  fetch: 1 miss, 1 hit  (pager hits +1, misses +1)
# -> prepare                  fetch: none  (pager hits +0, misses +0)
# -> statement start          fetch: 1 hit  (pager hits +1, misses +0)
# -> lookup 1 key 35762       fetch: 2 miss, 964 miss, 972 miss  (pager hits +0, misses +3)
# -> lookup 2 key 71523       fetch: 1818 miss, 1941 miss  (pager hits +0, misses +2)
# -> lookup 3 key 107284      fetch: 3015 miss, 2909 miss  (pager hits +0, misses +2)
# -> result row               3|300
# -> page    1: sqlite_schema /          leaf
# -> page    2: t             /          internal
# -> page  964: t             /002/      internal
# -> page  972: t             /002/078/  leaf
# -> page 1818: t             /004/      internal
# -> page 1941: t             /004/123/  leaf
# -> page 3015: t             /007/      internal
# -> page 2909: t             /007/03f/  leaf
# -> plan: SCAN 3-ROW VALUES CLAUSE
# -> plan: SEARCH t USING INTEGER PRIMARY KEY (rowid=?)
```

</details>

Page nhánh MISS ở lần đầu được hỏi, rồi gần như luôn HIT: mỗi page nhánh được hỏi khoảng một lần trên 14 lần tra, nên luôn ở gần đầu LRU. Mô hình S, vốn khớp số HIT đo được ở mọi dòng, đếm đúng 14 MISS trên page nhánh ở mọi dòng có `nMax` từ 241 trở lên. Dòng $-500$ của dãy `hash`, với `nMax` 120, là ngoại lệ duy nhất. Vì vậy tỉ lệ hit không xuống thấp hơn khoảng 50%: page nhánh đã góp gần 100000 lần HIT trên 200002 lần hỏi. Chỗ khác nhau giữa các cache là page lá.

Với khoá ngẫu nhiên đều, một page lá có trong cache với xác suất bằng phần page lá mà cache giữ được. Gọi $C = \texttt{nMax} - 17$ là số page lá trong một cache đầy: cache giữ $\texttt{nMax} - 1$ page, trừ page 1, page gốc và 14 page nhánh. Với $L = 5406$ page lá, xác suất HIT của page lá là $C / L$. Mô hình U chỉ thêm giai đoạn cache chưa đầy, khi mọi page lá mới là MISS:

<div align="center">

| `cache_size` | `nMax` | HIT đo | HIT theo U | Tỉ lệ hit |
|:---|---:|---:|---:|---:|
| -500 | 120 | 101836 | 101891 | 50.92% |
| -2000 | 483 | 108684 | 108586 | 54.34% |
| -8000 | 1935 | 135262 | 135076 | 67.63% |
| -16000 | 3871 | 169234 | 169361 | 84.62% |
| -24000 | 5807 | 194581 | 194581 | 97.29% |

</div>

> Với khoá ngẫu nhiên, tỉ lệ hit của page lá tăng tuyến tính theo kích thước cache, không nhảy vọt. Gấp đôi cache chỉ gấp đôi phần page lá nằm trong cache.

Phần ngẫu nhiên của U là một phân phối nhị thức. Sau khi cache đầy, mỗi lần hỏi page lá là một phép thử HIT với xác suất $p = C / L$. Với $n$ lần hỏi như vậy, độ lệch chuẩn là:

$$\sigma = \sqrt{n p (1 - p)}$$

Ở dòng $-2000$, $C = 466$ và $p = 466 / 5406 = 0.0862$. $n = 99512.7$ là 100000 trừ số lần tra trước khi cache đầy theo U. Vì vậy $\sigma = 88.5$ lần HIT. Bảng cuối của output tính như vậy cho từng dòng. Độ lệch tuyệt đối giữa số đo và U là 12 tới 298 lần HIT, tức 0.19 tới 2.49 lần $\sigma$. Dòng $-500$ lệch $-55$ lần HIT, tức $-1.27 \sigma$. Một phần độ lệch đó đến từ page nhánh: cache 120 page đôi khi đẩy cả page nhánh ra, và mô hình S đếm 83 MISS trên page nhánh thay vì 14. Trừ 69 MISS đó khỏi dự đoán của U thì dòng $-500$ chỉ còn lệch 14 lần HIT, tức $0.32 \sigma$. Khi cache chứa được cả bảng, MISS là 5421, đúng bằng số page khác nhau được hỏi trừ page 1.

Dãy `mul` cho thấy mặt ngược lại của LRU. Đây là truy cập lặp theo vòng: dãy quay lại một page lá sau 2293, 4435 hay 6728 lần tra. Từ $-500$ tới $-8000$, không có lần HIT nào trên page lá: HIT luôn là 99987. LRU giữ được page lá chỉ khi cache chứa mọi page lá được hỏi trong khoảng giữa hai lần hỏi nó. Mô hình R nói lần hỏi thứ hai là HIT khi và chỉ khi:

$$d \le \texttt{nMax} - 18$$

Hằng số 18 đến từ hai phần. Cache đầy giữ $\texttt{nMax} - 1$ page. Lúc hỏi page lá, 3 trong số đó đang dùng nên nằm ngoài LRU: page 1, page gốc và page nhánh của lần tra. LRU vì vậy dài $\texttt{nMax} - 4$. Page lá X được hỏi lại nằm ở vị trí $d + 14$ tính từ đầu LRU: trước nó là $d$ page lá khác và 13 page nhánh còn lại. X còn trong cache khi $d + 14 \le \texttt{nMax} - 4$. Các dòng thử ở biên xác nhận hằng số đó. Với `nMax` 2309, $d = 2292$ chưa thoả, HIT là 99987. Với 2310 thì thoả, HIT nhảy lên 126393. Dưới ngưỡng đó, tăng cache không thêm HIT nào: từ `nMax` 120 tới 2309, HIT trên page lá vẫn là 0. Cặp 5422 và 5423 cho thấy tỉ lệ hit của LRU tụt đột ngột (LRU cliff): thiếu đúng một page, 34097 lần tra mất HIT, tỉ lệ hit tụt từ 97.29% xuống 80.24%.

Thời gian của cùng lệnh tra cho biết một MISS tốn bao nhiêu khi file nằm trong ARC. Chương trình dưới đây chạy dãy `mul` 7 lần cho mỗi kích thước, xen kẽ nhau, mỗi lần một process mới chạy cố định trên CPU 2. CPU 2 là một luồng của P-core 1, MAXMHZ 5000. Thời gian là `.timer` của riêng lệnh tra.

<details>
<summary>Code</summary>

```bash
# Wall time of the p4 workload (100000 point lookups, multiplicative keys,
# one statement) for four cache sizes, 7 runs each, and the cost per miss.
# Run with PATH set to the SQLite build, in an empty directory, on a quiet machine:
#   bash p4_timing.sh
set -e
export LC_ALL=C
RUNS=7
SIZES="-500 -2000 -8000 -32000"
Q="SELECT count(*), sum(length(t.v)) FROM generate_series(1,100000) AS g
   JOIN t ON t.id = (g.value*2654435761)%200000+1;"

sqlite3 p4.db <<'EOF'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200000)
INSERT INTO t SELECT i, CAST(printf('%0100d', i) AS BLOB) FROM c;
EOF
cat p4.db > /dev/null   # file data now in the OS cache for every run

echo "== pinned CPU"
LC_ALL=C lscpu -e=CPU,CORE,MAXMHZ | awk 'NR == 1 || $1 == 2'

# Misses per size (deterministic, one untimed run each).
declare -A MISS
for c in $SIZES; do
  MISS[$c]=$(printf '.stats on\nPRAGMA cache_size=%s;\n%s\n' "$c" "$Q" | taskset -c 2 sqlite3 p4.db \
             | grep 'Page cache misses' | tail -1 | awk '{print $4}')
done

# Timed runs: one fresh pinned process per run, sizes interleaved.
# .timer prints "Run Time: real <s> ..." after each statement; the last one is the workload.
echo "== runs (ms, statement wall time from .timer)"
: > times.txt
for r in $(seq 1 $RUNS); do
  line="run $r:"
  for c in $SIZES; do
    t=$(printf '.timer on\nPRAGMA cache_size=%s;\n%s\n' "$c" "$Q" | taskset -c 2 sqlite3 p4.db \
        | grep '^Run Time' | tail -1 | awk '{printf "%.1f", $4 * 1000}')
    echo "$c $t" >> times.txt
    line="$line  $c=$t"
  done
  echo "$line"
done

echo "== per size: misses, median and min-max of $RUNS runs (ms)"
for c in $SIZES; do
  awk -v c=$c '$1 == c {print $2}' times.txt | sort -n | awk -v c=$c -v m=${MISS[$c]} '
    { v[NR] = $1 } END { printf "%6s misses %6d  median %7.1f  min %7.1f  max %7.1f\n", c, m, v[(NR+1)/2], v[1], v[NR] }'
done | tee med.txt

# cost per miss = (t(-500) - t(-32000)) / (misses(-500) - misses(-32000))
awk '$1 == "-500" {t1 = $5; m1 = $3} $1 == "-32000" {t2 = $5; m2 = $3}
     END { printf "cost per miss = (%.1f - %.1f) ms / (%d - %d) = %.2f us\n",
           t1, t2, m1, m2, (t1 - t2) * 1000 / (m1 - m2) }' med.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash p4_timing.sh
# -> == pinned CPU
# -> CPU CORE    MAXMHZ
# ->   2    1 5000.0000
# -> == runs (ms, statement wall time from .timer)
# -> run 1:  -500=157.6  -2000=159.2  -8000=169.4  -32000=52.7
# -> run 2:  -500=156.6  -2000=163.7  -8000=171.6  -32000=56.7
# -> run 3:  -500=156.7  -2000=161.6  -8000=167.9  -32000=48.4
# -> run 4:  -500=155.8  -2000=163.6  -8000=167.3  -32000=49.1
# -> run 5:  -500=158.9  -2000=162.7  -8000=169.9  -32000=49.7
# -> run 6:  -500=157.9  -2000=160.9  -8000=168.7  -32000=52.7
# -> run 7:  -500=159.0  -2000=184.8  -8000=188.8  -32000=49.2
# -> == per size: misses, median and min-max of 7 runs (ms)
# ->   -500 misses 100015  median   157.6  min   155.8  max   159.0
# ->  -2000 misses 100015  median   162.7  min   159.2  max   184.8
# ->  -8000 misses 100015  median   169.4  min   167.3  max   188.8
# -> -32000 misses   5421  median    49.7  min    48.4  max    56.7
# -> cost per miss = (157.6 - 49.7) ms / (100015 - 5421) = 1.14 us
```

</details>

<div align="center">

| `cache_size` | MISS | Trung vị 7 lần (ms) | Min-max (ms) |
|:---|---:|---:|---:|
| -500 | 100015 | 157.6 | 155.8-159.0 |
| -2000 | 100015 | 162.7 | 159.2-184.8 |
| -8000 | 100015 | 169.4 | 167.3-188.8 |
| -32000 | 5421 | 49.7 | 48.4-56.7 |

</div>

Từ $-500$ tới $-32000$, số MISS giảm 94594 và thời gian giảm 107.9 ms, nên một MISS tốn khoảng $107.9 / 94594 \approx 1.14$ µs. Ba kích thước đầu có cùng số MISS nhưng thời gian vẫn tăng theo cache: $-2000$ chậm hơn $-500$ 5.1 ms, $-8000$ chậm hơn 11.8 ms. Phần chênh đó không do MISS, và lab không đo nguyên nhân. Vì vậy con số 1.14 µs chỉ đúng cho cặp $-500$ và $-32000$ của lần đo này, khi file đã nằm trong ARC. Nó cùng bậc với 1.3 µs của ca warm ở mục 2.3. Lần chạy thứ 7 của $-2000$ và $-8000$ chậm hơn các lần khác khoảng 20 ms, có lẽ do tải nền, và không ảnh hưởng tới trung vị.

### 4.6. Lỗi khi lấy page

`getPageNormal()` có ba bước kiểm dẫn tới lỗi, và page cache có một đường dẫn tới thiếu bộ nhớ:

<div align="center">

| Điều kiện | Mã lỗi | Nguồn |
|:---|:---|:---|
| Số page bằng 0 | `SQLITE_CORRUPT` (11) | [`pager.c` dòng 5597](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5597) |
| Page chứa byte ở offset `0x40000000` (lock-byte page) | `SQLITE_CORRUPT` (11) | [`pager.c` dòng 5628-5631](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5628-L5631) |
| Page mới vượt `max_page_count` | `SQLITE_FULL` (13) | [`pager.c` dòng 5636-5644](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5636-L5644) |
| Không cấp được dòng cache dù đã thử spill | `SQLITE_NOMEM` (7) | [`pcache.c` dòng 488-489](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L488-L489) |

</div>

Chương trình dưới đây chạy mỗi dòng của bảng một ca. Nó dựng với `-DSQLITE_DEBUG`, và cài một callback `SQLITE_CONFIG_LOG`. Khi đó mỗi lỗi in ra dòng của `sqlite3.c` nơi lỗi được sinh ra, và chương trình in kèm tên hàm chứa dòng đó. Nó thay `xFetch` của pcache1 bằng một hàm bọc. Hàm bọc đếm số lần pcache1 trả NULL theo từng `createFlag`, kèm hai điều kiện của bước 3 lúc đó: $\texttt{nPinned} \ge \texttt{n90pct}$ và heap đang thiếu. Bản `sqlite3.c` dùng để dựng được sửa bằng `sed` ở bốn dòng, để ghi lại lần cấp phát bị từ chối. Mỗi chỗ sửa chỉ thêm lệnh vào cuối một dòng có sẵn, nên số dòng giữ nguyên như bản gốc.

<details>
<summary>Code</summary>

```bash
# Runs the error branches of the page fetch path (getPageNormal):
# SQLITE_FULL (pgno > mxPgno), SQLITE_CORRUPT (pgno == 0 and the lock-byte
# page) and SQLITE_NOMEM (the cache cannot get a page while spilling is off),
# with the size of the allocation that failed at the hard heap limit.
# SQLITE_DEBUG only makes SQLITE_NOMEM_BKPT log "OOM at line N" like
# SQLITE_CORRUPT_BKPT always does; the pcache and pager logic is unchanged.
# Run in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
#   bash p3_errors.sh
set -e
mkdir -p p3
# Record the failed request in globals. Each edit stays on its own line, so
# every line number of the copy equals the original amalgamation.
sed -e 's/^static void mallocWithAlarm(int n, void \*\*pp){$/int lab_mfail, lab_rfail, lab_fail_n, lab_fail_nfull, lab_bal_nmax, lab_bal_sz, lab_bal_psz; sqlite3_int64 lab_fail_used; &/' \
    -e 's/^          test_oom_breakpoint(1);$/& if( lab_mfail++==0 ){ lab_fail_n = n; lab_fail_nfull = nFull; lab_fail_used = nUsed; }/' \
    -e 's/^        test_oom_breakpoint(1);$/& lab_rfail++;/' \
    -e 's/^  if( b.apCell==0 ){$/& lab_bal_nmax = nMaxCells; lab_bal_sz = szScratch; lab_bal_psz = pBt->pageSize;/' \
    sqlite3.c > p3/sqlite3.c
test "$(wc -l < sqlite3.c)" = "$(wc -l < p3/sqlite3.c)"
test "$(diff sqlite3.c p3/sqlite3.c | grep -c '^>')" = 4
cp sqlite3.h p3/
cat > p3/p3_errors.c <<'EOF'
#include "sqlite3.c"
#include <stdio.h>

static sqlite3 *cur_db;
static sqlite3_pcache_methods2 orig;
static int fetch_null[3];
// createFlag=1 NULL results by [sqlite3HeapNearlyFull()][nPinned >= n90pct]
// at the moment of the call.
static int refused[2][2];
static unsigned null2_key;
static sqlite3_int64 null2_heap;
static unsigned null2_npage;
static int null2_full_before, null2_full_after;
static int show_pagecount;

static Pager *lab_pager(sqlite3 *db) { return sqlite3BtreePager(db->aDb[0].pBt); }

// Watches the default pcache1 xFetch: counts NULL results per createFlag.
// Step 1 (hash lookup) allocates nothing, so the state read before the call
// is the state that step 3 tests.
static sqlite3_pcache_page *lab_fetch(sqlite3_pcache *p, unsigned key, int flag) {
  PCache1 *c = (PCache1 *)p;
  int full = sqlite3HeapNearlyFull();
  int at90 = c->nPage - c->nRecyclable >= c->n90pct;
  sqlite3_pcache_page *r = orig.xFetch(p, key, flag);
  if (r == 0 && flag > 0) {
    fetch_null[flag]++;
    if (flag == 1) refused[full][at90]++;
    if (flag == 2) {
      null2_key = key;
      null2_heap = sqlite3_memory_used();
      null2_npage = c->nPage;
      null2_full_before = full;
      null2_full_after = sqlite3HeapNearlyFull();
    }
  }
  return r;
}

// Prints line n of sqlite3.c and the nearest function header above it.
static void lab_source_line(int n) {
  FILE *f = fopen("sqlite3.c", "r");
  char line[512], head[512] = "";
  int i = 0, head_no = 0;
  while (fgets(line, sizeof line, f) && ++i <= n) {
    size_t len = strlen(line);
    if (((line[0] >= 'a' && line[0] <= 'z') || (line[0] >= 'A' && line[0] <= 'Z'))
        && strchr(line, '(') && line[len - 2] != ';') {
      strcpy(head, line);
      head_no = i;
    }
    if (i == n) printf("  sqlite3.c:%d:%s", i, line);
  }
  fclose(f);
  printf("  enclosing function, sqlite3.c:%d: %s", head_no, head);
}

// SQLITE_CONFIG_LOG callback. A "... at line N" message names the line of
// sqlite3.c where the error code was first created (SQLITE_*_BKPT macros).
static void log_cb(void *arg, int code, const char *msg) {
  int line;
  printf("  log(%d): %s\n", code, msg);
  const char *at = strstr(msg, " at line ");
  if (at && sscanf(at, " at line %d", &line) == 1) lab_source_line(line);
  if (code == SQLITE_FULL && strncmp(msg, "statement aborts", 16) == 0) {
    Btree *bt = cur_db->aDb[0].pBt;
    Pager *pg = lab_pager(cur_db);
    printf("  at abort: btree nPage=%u (page being allocated)"
           " pager dbSize=%u mxPgno=%u\n", bt->pBt->nPage, pg->dbSize,
           pg->mxPgno);
  }
  if (code == SQLITE_CORRUPT && show_pagecount && at) {
    Pager *pg = lab_pager(cur_db);
    printf("  at the error: btreePagecount()=%u pager dbSize=%u"
           " PAGER_SJ_PGNO=%u\n", btreePagecount(cur_db->aDb[0].pBt->pBt),
           pg->dbSize, PAGER_SJ_PGNO(pg));
  }
}

static int lab_exec(sqlite3 *db, const char *sql) {
  int rc = sqlite3_exec(db, sql, 0, 0, 0);
  if (rc != SQLITE_OK)
    printf("  rc=%d (%s) errmsg=\"%s\"\n", rc, sqlite3_errstr(rc),
           sqlite3_errmsg(db));
  return rc;
}

static int lab_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static void part_full(void) {
  sqlite3 *db;
  printf("== SQLITE_FULL: pgno > mxPgno\n");
  sqlite3_open("full.db", &db);
  cur_db = db;
  lab_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE t(id INTEGER PRIMARY KEY, b BLOB)");
  printf("  page_count=%d max_page_count set to %d\n",
         lab_int(db, "PRAGMA page_count"),
         lab_int(db, "PRAGMA max_page_count=5"));
  for (int id = 1;; id++) {
    char sql[96];
    sprintf(sql, "INSERT INTO t VALUES(%d, zeroblob(3000))", id);
    printf("  INSERT id=%d\n", id);
    int rc = lab_exec(db, sql);
    printf("  page_count=%d\n", lab_int(db, "PRAGMA page_count"));
    if (rc != SQLITE_OK) break;
  }
  sqlite3_close(db);
}

// Table t with 40 rows of 3000 bytes: root page 2 is an interior page with
// 39 cells (ids 1..39) and the right child 42 (id 40).
static void make_table(const char *file) {
  sqlite3 *db;
  sqlite3_open(file, &db);
  lab_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE t(id INTEGER PRIMARY KEY, b BLOB);"
               "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c"
               " WHERE i<40) INSERT INTO t SELECT i, zeroblob(3000) FROM c;");
  printf("  root page of t=%d, page_count=%d\n",
         lab_int(db, "SELECT rootpage FROM sqlite_schema WHERE name='t'"),
         lab_int(db, "PRAGMA page_count"));
  sqlite3_close(db);
}

static unsigned get4(const unsigned char *b) {
  return ((unsigned)b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
}

static void put4(const char *file, long off, unsigned v) {
  unsigned char b[4] = {v >> 24, v >> 16, v >> 8, v};
  FILE *f = fopen(file, "r+b");
  fseek(f, off, SEEK_SET);
  fwrite(b, 1, 4, f);
  fclose(f);
}

static void lookup_40(const char *file) {
  sqlite3 *db;
  sqlite3_open(file, &db);
  cur_db = db;
  printf("  SELECT length(b) FROM t WHERE id=1 -> %d\n",
         lab_int(db, "SELECT length(b) FROM t WHERE id=1"));
  printf("  SELECT length(b) FROM t WHERE id=40\n");
  lab_exec(db, "SELECT length(b) FROM t WHERE id=40");
  sqlite3_close(db);
}

static void part_corrupt(void) {
  printf("== SQLITE_CORRUPT: pgno == 0\n");
  make_table("corrupt.db");

  // Right-most child pointer: bytes 8..11 of the interior page header of page 2.
  unsigned char b[12];
  FILE *f = fopen("corrupt.db", "rb");
  fseek(f, 4096, SEEK_SET);
  if (fread(b, 1, 12, f) != 12) exit(1);
  fclose(f);
  printf("  page 2 header: type=0x%02x ncell=%d right child (offset 8)=%u;"
         " overwrite it with 0\n", b[0], (b[3] << 8) | b[4], get4(b + 8));
  put4("corrupt.db", 4096 + 8, 0);
  lookup_40("corrupt.db");
}

static void part_lockbyte(void) {
  const unsigned npage = 262146, lockpage = PENDING_BYTE / 4096 + 1;
  printf("== SQLITE_CORRUPT: pgno == lock-byte page\n");
  printf("  PENDING_BYTE=0x%x, lock-byte page = 0x%x/4096 + 1 = %u\n",
         PENDING_BYTE, PENDING_BYTE, lockpage);
  make_table("lockbyte.db");
  unsigned char h[100];
  FILE *f = fopen("lockbyte.db", "rb");
  if (fread(h, 1, 100, f) != 100) exit(1);
  fclose(f);
  printf("  header: change counter (offset 24)=%u, size (offset 28)=%u,"
         " version-valid-for (offset 92)=%u\n", get4(h + 24), get4(h + 28),
         get4(h + 92));

  // Sparse extension: no data is written, the new pages read as zeros.
  if (truncate("lockbyte.db", (off_t)npage * 4096) != 0) exit(1);
  struct stat st;
  stat("lockbyte.db", &st);
  printf("  truncate() to %u pages: apparent size %lld bytes = %lld pages\n",
         npage, (long long)st.st_size, (long long)st.st_size / 4096);
  put4("lockbyte.db", 4096 + 8, lockpage);
  printf("  right child of page 2 (offset 8) -> %u; header size unchanged\n",
         lockpage);
  show_pagecount = 1;
  lookup_40("lockbyte.db");
  put4("lockbyte.db", 28, npage);
  printf("  header size (offset 28) -> %u\n", npage);
  lookup_40("lockbyte.db");
  show_pagecount = 0;
}

// Heap values are printed relative to base, the heap in use after the
// connection is set up: absolute values include the Pager allocation, which
// holds the file names and so depends on the directory path.
// soft > 0 lowers the soft heap limit to base + soft (heap pressure only).
static void nomem_run(const char *file, int spill, sqlite3_int64 room,
                      sqlite3_int64 soft) {
  sqlite3 *db;
  sqlite3_open(file, &db);
  lab_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE t(id INTEGER PRIMARY KEY, b BLOB)");
  lab_exec(db, spill ? "PRAGMA cache_spill=ON" : "PRAGMA cache_spill=OFF");
  sqlite3_int64 base = sqlite3_memory_used();
  char sql[64];
  sprintf(sql, "PRAGMA hard_heap_limit=%lld", base + room);
  lab_exec(db, sql);
  if (soft) sqlite3_soft_heap_limit64(base + soft);
  PCache1 *c = (PCache1 *)lab_pager(db)->pPCache->pCache;
  sqlite3_int64 hard = sqlite3_hard_heap_limit64(-1);
  printf("  cache_spill=%s nMax=%u n90pct=%u mxPinned=%u szAlloc=%u\n",
         spill ? "ON" : "OFF", c->nMax, c->n90pct, c->pGroup->mxPinned,
         c->szAlloc);
  printf("  soft_heap_limit=base+%lld hard_heap_limit=base+%lld"
         " (base = heap in use now)\n", sqlite3_soft_heap_limit64(-1) - base,
         hard - base);
  memset(fetch_null, 0, sizeof fetch_null);
  memset(refused, 0, sizeof refused);
  null2_key = 0;
  lab_mfail = lab_rfail = lab_bal_nmax = 0;
  sqlite3_memory_highwater(1);
  int hw, spills;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &spills, &hw, 1);
  int rc = lab_exec(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1"
                        " FROM c WHERE i<2000) INSERT INTO t"
                        " SELECT i, zeroblob(3000) FROM c");
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &spills, &hw, 1);
  sqlite3_int64 peak = sqlite3_memory_highwater(0);
  printf("  rc=%d xFetch NULL: createFlag=1 %d times, createFlag=2 %d times;"
         " spills=%d\n", rc, fetch_null[1], fetch_null[2], spills);
  printf("  createFlag=1 NULL by (nPinned>=n90pct, HeapNearlyFull):"
         " (yes,0)=%d (yes,1)=%d (no,0)=%d (no,1)=%d\n", refused[0][1],
         refused[1][1], refused[0][0], refused[1][0]);
  printf("  heap peak=base+%lld (%lld bytes under the limit)\n", peak - base,
         room - (peak - base));
  if (fetch_null[2])
    printf("  failed xFetch(pgno=%u, createFlag=2): nPage=%u heap=base+%lld"
           " (%lld bytes under the limit), HeapNearlyFull %d before, %d after\n",
           null2_key, null2_npage, null2_heap - base,
           room - (null2_heap - base), null2_full_before, null2_full_after);
  printf("  refused at the hard limit: %d malloc, %d realloc\n", lab_mfail,
         lab_rfail);
  if (lab_mfail) {
    sqlite3_int64 left = hard - lab_fail_used;
    unsigned slot = ROUND8(c->szAlloc);
    printf("  first refused malloc: n=%d nFull=%d heap=base+%lld,"
           " limit-heap=%lld <= nFull\n", lab_fail_n, lab_fail_nfull,
           lab_fail_used - base, left);
    printf("  a cache line (nFull=%u) %s: limit-heap=%lld %s %u\n", slot,
           left > slot ? "would fit" : "does not fit", left,
           left > slot ? ">" : "<=", slot);
  }
  if (lab_bal_nmax)
    printf("  balance_nonroot: nMaxCells=%d szScratch = %d*8 + %d*2 + %d = %d\n",
           lab_bal_nmax, lab_bal_nmax, lab_bal_nmax, lab_bal_psz, lab_bal_sz);
  if (rc == SQLITE_OK)
    printf("  rows=%d page_count=%d cache nPage=%u\n",
           lab_int(db, "SELECT count(*) FROM t"),
           lab_int(db, "PRAGMA page_count"), c->nPage);
  sqlite3_close(db);
}

int main(void) {
  sqlite3_config(SQLITE_CONFIG_LOG, log_cb, 0);
  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &orig);
  sqlite3_pcache_methods2 watched = orig;
  watched.xFetch = lab_fetch;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &watched);

  part_full();
  part_corrupt();
  part_lockbyte();
  printf("== SQLITE_NOMEM: cache cannot grow\n");
  nomem_run("nomem_off4.db", 0, 4040000, 0);
  nomem_run("nomem_off3.db", 0, 3000000, 0);
  nomem_run("nomem_on3.db", 1, 3000000, 0);
  nomem_run("nomem_pr3.db", 1, 3000000, 500000);
  return 0;
}
EOF
cd p3
gcc -O2 -Wall -DSQLITE_DEBUG p3_errors.c -lm -o p3_errors
./p3_errors
```

</details>

<details>
<summary>Output</summary>

```bash
bash p3_errors.sh
# -> == SQLITE_FULL: pgno > mxPgno
# ->   page_count=2 max_page_count set to 5
# ->   INSERT id=1
# ->   page_count=2
# ->   INSERT id=2
# ->   page_count=4
# ->   INSERT id=3
# ->   page_count=5
# ->   INSERT id=4
# ->   log(13): statement aborts at 16: database or disk is full; [INSERT INTO t VALUES(4, zeroblob(3000))]
# ->   at abort: btree nPage=6 (page being allocated) pager dbSize=5 mxPgno=5
# ->   rc=13 (database or disk is full) errmsg="database or disk is full"
# ->   page_count=5
# -> == SQLITE_CORRUPT: pgno == 0
# ->   root page of t=2, page_count=42
# ->   page 2 header: type=0x05 ncell=39 right child (offset 8)=42; overwrite it with 0
# ->   SELECT length(b) FROM t WHERE id=1 -> 3000
# ->   SELECT length(b) FROM t WHERE id=40
# ->   log(11): database corruption at line 65232 of [bf7c7f3003]
# ->   sqlite3.c:65232:  if( pgno==0 ) return SQLITE_CORRUPT_BKPT;
# ->   enclosing function, sqlite3.c:65216: static int getPageNormal(
# ->   log(11): statement aborts at 4: database disk image is malformed; [SELECT length(b) FROM t WHERE id=40]
# ->   rc=11 (database disk image is malformed) errmsg="database disk image is malformed"
# -> == SQLITE_CORRUPT: pgno == lock-byte page
# ->   PENDING_BYTE=0x40000000, lock-byte page = 0x40000000/4096 + 1 = 262145
# ->   root page of t=2, page_count=42
# ->   header: change counter (offset 24)=2, size (offset 28)=42, version-valid-for (offset 92)=2
# ->   truncate() to 262146 pages: apparent size 1073750016 bytes = 262146 pages
# ->   right child of page 2 (offset 8) -> 262145; header size unchanged
# ->   SELECT length(b) FROM t WHERE id=1 -> 3000
# ->   SELECT length(b) FROM t WHERE id=40
# ->   log(11): database corruption at line 75617 of [bf7c7f3003]
# ->   sqlite3.c:75617:    return SQLITE_CORRUPT_BKPT;
# ->   enclosing function, sqlite3.c:75604: static int getAndInitPage(
# ->   at the error: btreePagecount()=42 pager dbSize=262146 PAGER_SJ_PGNO=262145
# ->   log(11): statement aborts at 4: database disk image is malformed; [SELECT length(b) FROM t WHERE id=40]
# ->   rc=11 (database disk image is malformed) errmsg="database disk image is malformed"
# ->   header size (offset 28) -> 262146
# ->   SELECT length(b) FROM t WHERE id=1 -> 3000
# ->   SELECT length(b) FROM t WHERE id=40
# ->   log(11): database corruption at line 65264 of [bf7c7f3003]
# ->   sqlite3.c:65264:      rc = SQLITE_CORRUPT_BKPT;
# ->   enclosing function, sqlite3.c:65216: static int getPageNormal(
# ->   at the error: btreePagecount()=262146 pager dbSize=262146 PAGER_SJ_PGNO=262145
# ->   log(11): statement aborts at 4: database disk image is malformed; [SELECT length(b) FROM t WHERE id=40]
# ->   rc=11 (database disk image is malformed) errmsg="database disk image is malformed"
# -> == SQLITE_NOMEM: cache cannot grow
# ->   cache_spill=OFF nMax=483 n90pct=434 mxPinned=483 szAlloc=4368
# ->   soft_heap_limit=base+4040000 hard_heap_limit=base+4040000 (base = heap in use now)
# ->   log(7): OOM at line 81627 of [bf7c7f3003]
# ->   sqlite3.c:81627:    rc = SQLITE_NOMEM_BKPT;
# ->   enclosing function, sqlite3.c:81470: static int balance_nonroot(
# ->   log(7): statement aborts at 59: out of memory; [WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<2000) INSERT INTO t SELECT i, zeroblob(3000) FROM c]
# ->   log(7): OOM at line 94583 of [bf7c7f3003]
# ->   sqlite3.c:94583:    p->rc = SQLITE_NOMEM_BKPT;
# ->   enclosing function, sqlite3.c:94459: static int sqlite3Step(Vdbe *p){
# ->   rc=7 (out of memory) errmsg="out of memory"
# ->   rc=7 xFetch NULL: createFlag=1 482 times, createFlag=2 0 times; spills=0
# ->   createFlag=1 NULL by (nPinned>=n90pct, HeapNearlyFull): (yes,0)=482 (yes,1)=0 (no,0)=0 (no,1)=0
# ->   heap peak=base+4033072 (6928 bytes under the limit)
# ->   refused at the hard limit: 1 malloc, 0 realloc
# ->   first refused malloc: n=13296 nFull=13296 heap=base+4033072, limit-heap=6928 <= nFull
# ->   a cache line (nFull=4368) would fit: limit-heap=6928 > 4368
# ->   balance_nonroot: nMaxCells=920 szScratch = 920*8 + 920*2 + 4096 = 13296
# ->   cache_spill=OFF nMax=483 n90pct=434 mxPinned=483 szAlloc=4368
# ->   soft_heap_limit=base+3000000 hard_heap_limit=base+3000000 (base = heap in use now)
# ->   log(7): OOM at line 57233 of [bf7c7f3003]
# ->   sqlite3.c:57233:  return *ppPage==0 ? SQLITE_NOMEM_BKPT : SQLITE_OK;
# ->   enclosing function, sqlite3.c:57189: SQLITE_PRIVATE int sqlite3PcacheFetchStress(
# ->   log(7): statement aborts at 59: out of memory; [WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<2000) INSERT INTO t SELECT i, zeroblob(3000) FROM c]
# ->   log(7): OOM at line 94583 of [bf7c7f3003]
# ->   sqlite3.c:94583:    p->rc = SQLITE_NOMEM_BKPT;
# ->   enclosing function, sqlite3.c:94459: static int sqlite3Step(Vdbe *p){
# ->   rc=7 (out of memory) errmsg="out of memory"
# ->   rc=7 xFetch NULL: createFlag=1 247 times, createFlag=2 1 times; spills=0
# ->   createFlag=1 NULL by (nPinned>=n90pct, HeapNearlyFull): (yes,0)=247 (yes,1)=0 (no,0)=0 (no,1)=0
# ->   heap peak=base+2998128 (1872 bytes under the limit)
# ->   failed xFetch(pgno=681, createFlag=2): nPage=680 heap=base+2998128 (1872 bytes under the limit), HeapNearlyFull 0 before, 1 after
# ->   refused at the hard limit: 1 malloc, 0 realloc
# ->   first refused malloc: n=4368 nFull=4368 heap=base+2998128, limit-heap=1872 <= nFull
# ->   a cache line (nFull=4368) does not fit: limit-heap=1872 <= 4368
# ->   cache_spill=ON nMax=483 n90pct=434 mxPinned=483 szAlloc=4368
# ->   soft_heap_limit=base+3000000 hard_heap_limit=base+3000000 (base = heap in use now)
# ->   rc=0 xFetch NULL: createFlag=1 1573 times, createFlag=2 0 times; spills=1573
# ->   createFlag=1 NULL by (nPinned>=n90pct, HeapNearlyFull): (yes,0)=1573 (yes,1)=0 (no,0)=0 (no,1)=0
# ->   heap peak=base+2152960 (847040 bytes under the limit)
# ->   refused at the hard limit: 0 malloc, 0 realloc
# ->   rows=2000 page_count=2007 cache nPage=482
# ->   cache_spill=ON nMax=483 n90pct=434 mxPinned=483 szAlloc=4368
# ->   soft_heap_limit=base+500000 hard_heap_limit=base+3000000 (base = heap in use now)
# ->   rc=0 xFetch NULL: createFlag=1 1905 times, createFlag=2 0 times; spills=1905
# ->   createFlag=1 NULL by (nPinned>=n90pct, HeapNearlyFull): (yes,0)=0 (yes,1)=0 (no,0)=0 (no,1)=1905
# ->   heap peak=base+526016 (2473984 bytes under the limit)
# ->   refused at the hard limit: 0 malloc, 0 realloc
# ->   rows=2000 page_count=2007 cache nPage=110
```

</details>

- **`SQLITE_FULL`.** `max_page_count` đặt là 5. Row thứ tư cần page 6. Page 6 nằm sau cuối file, nên đi nhánh không đọc của `getPageNormal()`, và $6 > \texttt{mxPgno} = 5$. Lệnh bị huỷ, file giữ 5 page.
- **`SQLITE_CORRUPT`, page 0.** Chương trình ghi 0 vào con trỏ page con bên phải (right child pointer) của page gốc, ở offset 8 của page header. Tra `id=1` vẫn đúng vì không đi qua con trỏ đó. Tra `id=40` đi xuống page 0, và log chỉ đúng dòng `if( pgno==0 ) return SQLITE_CORRUPT_BKPT;` trong `getPageNormal()`. `getAndInitPage()` chỉ kiểm số page có lớn hơn số page của database không, nên 0 lọt qua tới pager ([`btree.c` dòng 2390](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2390)).
- **`SQLITE_CORRUPT`, lock-byte page.** `PENDING_BYTE` là `0x40000000` ([`global.c` dòng 350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L350)), nên ở page 4096 byte, lock-byte page là page $\texttt{0x40000000} / 4096 + 1 = 262145$ ([`pager.c` dòng 3858](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3858)). Chương trình dựng lại file 42 page, kéo dài nó lên 262146 page bằng `truncate()` mà không ghi dữ liệu, rồi trỏ con trỏ page con bên phải của page gốc tới page 262145. Lần tra `id=40` đầu tiên dừng ở B-tree, trước khi tới pager. B-tree lấy số page của database từ offset 28 của header khi offset 24 và 92 bằng nhau ([`btree.c` dòng 3298-3302](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3298-L3302)). Số đó vẫn là 42, nên `getAndInitPage()` từ chối page 262145 (dòng `btreePagecount()=42`). Chương trình ghi 262146 vào offset 28. Số này không được lớn hơn số page của file ([`btree.c` dòng 3405-3411](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3405-L3411)), nên file phải dài đủ 262146 page. Lần tra thứ hai qua được B-tree, và log chỉ dòng `rc = SQLITE_CORRUPT_BKPT;` trong `getPageNormal()`, ngay dưới phép so `pgno==PAGER_SJ_PGNO(pPager)` ([`pager.c` dòng 5628-5631](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5628-L5631)).
- **`SQLITE_NOMEM`.** Giới hạn heap đặt bằng `PRAGMA hard_heap_limit`, bằng lượng heap đang dùng sau khi mở database (`base`) cộng một phần dư cố định. `hard_heap_limit` cũng hạ soft heap limit xuống cùng giá trị, nếu soft limit chưa đặt hay đang cao hơn ([`malloc.c` dòng 147-149](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L147-L149)). Với `cache_spill=OFF`, mỗi lần bước 3 từ chối, `pagerStress()` không ghi gì (mục 5.2), nên cache cấp thêm dòng mới và lớn dần theo transaction.

Ca `SQLITE_NOMEM` cho thấy lỗi đến từ lần cấp phát nào vượt giới hạn trước. Một yêu cầu bị từ chối khi phần còn lại dưới giới hạn không lớn hơn kích thước của nó ([`malloc.c` dòng 265-270](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L265-L270)). Khi phần dư là 4040000 byte, yêu cầu bị từ chối là bộ đệm 13296 byte của `balance_nonroot()`, lúc chỉ còn 6928 byte dưới giới hạn. Một dòng cache 4368 byte lúc đó vẫn vừa. Lỗi vì vậy sinh ra trong B-tree. Bộ đệm đó giữ con trỏ 8 byte và kích thước 2 byte của mọi cell đang cân bằng, cộng một page: $920 \cdot 8 + 920 \cdot 2 + 4096 = 13296$ với 920 cell ([`btree.c` dòng 8394-8403](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8394-L8403)). Khi phần dư là 3000000 byte, lần cấp dòng cache cho page 681 thất bại trước, khi chỉ còn 1872 byte. Lỗi sinh ra ở `sqlite3PcacheFetchStress()`, sau 247 lần bước 3 từ chối. Cùng phần dư 3000000 byte nhưng bật spill thì transaction chạy xong: 1573 lần từ chối, mỗi lần spill một page, và heap chỉ lên tới 2152960 byte trên mức gốc.

Dòng `NULL by (nPinned>=n90pct, HeapNearlyFull)` tách các lần bước 3 từ chối theo hai điều kiện. Ở ba lần chạy đầu, mọi lần từ chối đều do quy tắc 90%, và không lần nào heap đang thiếu. Lý do là soft limit bằng hard limit: cờ chỉ bật ở đúng yêu cầu bị hard limit từ chối, như dòng `HeapNearlyFull 0 before, 1 after` của lần chạy thứ hai. Lần chạy thứ tư hạ riêng soft limit xuống `base` cộng 500000 byte và giữ hard limit. Cờ bật sớm, nên cả 1905 lần từ chối đều do heap đang thiếu, không lần nào do quy tắc 90%. Bước 4 cũng dùng lại page khi heap đang thiếu, nên cache dừng ở 110 page, xa dưới `nMax` 483.

> Tắt spill bỏ giới hạn bộ nhớ của page cache. Transaction lớn khi đó có thể thất bại với `SQLITE_NOMEM`, ở bất kỳ lần cấp phát nào vượt giới hạn heap trước.

## 5. Page bẩn và spill

Page bẩn (dirty page) là page đã bị sửa trong transaction đang mở. Thay đổi của nó chỉ nằm trong cache, chưa nằm trên file. Cache không được bỏ page bẩn để lấy chỗ như page sạch, vì bỏ đi là mất thay đổi. Khi cache cạn chỗ giữa transaction, SQLite phải ghi bớt page bẩn xuống file trước lúc commit. Việc ghi đó gọi là spill.

Hình dưới tóm tắt cả mục: các nhóm page trong cache, đường đi của một page, và page nào bị spill:

<p align="center">
  <img src="images/dirty_pages.svg" alt="Page cache của một connection có ba nhóm: danh sách LRU gồm page sạch không ai dùng, các page B-tree hay cursor đang giữ, và danh sách page bẩn xếp từ page vừa dùng tới page lâu nhất chưa dùng. Sửa page đưa nó vào danh sách page bẩn. Commit ghi mọi page bẩn xuống file, spill tìm page để ghi từ cuối danh sách page bẩn. Khi page bị ghim chạm 90% cache, lần cấp page mới tiếp theo phải spill">
</p>

### 5.1. Page bẩn trong cache

Trạng thái của một page nằm trong `PgHdr.flags`. Năm cờ dưới đây quyết định page đi đâu trong mục này ([`pcache.h` dòng 51-56](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.h#L51-L56)):

<div align="center">

| Cờ | Giá trị | Chữ trong output | Nghĩa |
|:---|---:|:---:|:---|
| `PGHDR_CLEAN` | `0x001` | C | Page không nằm trong danh sách page bẩn |
| `PGHDR_DIRTY` | `0x002` | D | Page nằm trong danh sách page bẩn |
| `PGHDR_WRITEABLE` | `0x004` | W | Bản gốc đã vào journal, page sửa được |
| `PGHDR_NEED_SYNC` | `0x008` | S | Phải sync journal trước khi ghi page này vào file database |
| `PGHDR_DONT_WRITE` | `0x010` | | Không cần ghi page xuống file |

</div>

Trong một write transaction, pager đi qua ba trạng thái ghi mà mục này dùng ([`pager.c` dòng 206-261](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L206-L261)):

- **`WRITER_LOCKED`.** Transaction đã có lock để ghi nhưng chưa sửa page nào.
- **`WRITER_CACHEMOD`.** Từ lần sửa page đầu. Page bẩn chỉ nằm trong cache, file database chưa đổi.
- **`WRITER_DBMOD`.** Từ lúc journal được sync để pager được ghi vào file database, ở lần spill đầu (mục 5.2) hay lúc commit. Ở WAL mode, pager không vào trạng thái này, vì nó không ghi vào file database.

Lần đầu một page bị sửa trong transaction, `pager_write()` làm năm việc theo thứ tự ([`pager.c` dòng 6120-6166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6120-L6166)):

1. Nếu pager còn ở `WRITER_LOCKED`, mở journal và chuyển sang `WRITER_CACHEMOD` ([`pager.c` dòng 5944-5945](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5944-L5945)).
2. Gọi `sqlite3PcacheMakeDirty()`. Cờ đổi từ `CLEAN` sang `DIRTY`, và page được gắn vào đầu danh sách page bẩn ([`pcache.c` dòng 596-602](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L596-L602), [dòng 232-245](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L232-L245)).
3. Ở rollback journal mode, page nằm trong kích thước file lúc transaction bắt đầu được chép bản gốc vào journal. `pagerAddPageToRollbackJournal()` ghi số page, bản gốc và checksum, rồi đặt cờ `NEED_SYNC` ([`pager.c` dòng 6060-6067](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6060-L6067)). Page nằm ngoài kích thước đó không có bản gốc để chép, và chỉ được đặt `NEED_SYNC` khi pager chưa ở `WRITER_DBMOD` ([`pager.c` dòng 6144-6147](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6144-L6147)).
4. Đặt cờ `WRITEABLE`.
5. Nếu có savepoint hay statement transaction đang mở, gọi `subjournalPageIfRequired()`. Hàm này chép page vào statement journal nếu page chưa được lưu lại từ lúc savepoint bắt đầu ([`pager.c` dòng 1057-1081](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1057-L1081)).

Statement journal là file tạm giữ bản gốc để huỷ riêng một lệnh hay quay về một savepoint mà không huỷ cả transaction ([journal.md mục 5.1](../recovery/journal/journal.md#51-rollback-và-rollback-to)). Lần sửa sau của cùng page trong cùng transaction đi đường tắt. Page đã có `WRITEABLE` thì `sqlite3PagerWrite()` không gọi `pager_write()`, nên không chép page vào journal lần nữa. Nó chỉ làm lại bước 5 nếu có savepoint đang mở ([`pager.c` dòng 6285-6287](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6285-L6287)).

Page bẩn không vào LRU. Khi cursor thả một page bẩn, `sqlite3PcacheRelease()` dời nó lên đầu danh sách page bẩn ([`pcache.c` dòng 547-562](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L547-L562)). Đầu danh sách (`pDirty`) vì vậy là page vừa dùng, cuối danh sách (`pDirtyTail`) là page lâu nhất chưa dùng tới. Page sạch lại ở ba lúc: khi được ghi xuống file lúc commit, khi được ghi xuống file lúc spill (mục 5.2), và khi `ROLLBACK` trả nội dung gốc cho nó. Cả ba đều đi qua `sqlite3PcacheMakeClean()`. Hàm này gỡ page khỏi danh sách page bẩn, xoá `DIRTY`, `NEED_SYNC` và `WRITEABLE`, đặt `CLEAN`, rồi đưa page vào LRU nếu không ai giữ ([`pcache.c` dòng 613-625](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L613-L625)).

Các bước này hiện ra trong hai trace có sẵn trong source nhưng bị tắt khi build: trace của pcache ([`pcache.c` dòng 57-66](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L57-L66)) và trace của pager ([`pager.c` dòng 112-121](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L112-L121)). Chương trình dưới đây bật cả hai trong một bản chép của `sqlite3.c`, dựng với `-DSQLITE_DEBUG`, rồi chạy hai transaction trên bảng mà mỗi row chiếm trọn một page lá. Transaction đầu kết thúc bằng `COMMIT`, transaction sau bằng `ROLLBACK`. Row `id` nằm ở page `id + 2`. Sau mỗi lệnh, chương trình in danh sách page bẩn từ đầu tới cuối và danh sách LRU. Mỗi page in dạng `số page:cờ:nRef`. Hàm SQL `probe()` in trạng thái giữa lúc lệnh đang sửa row. Chương trình còn in trạng thái pager trước `ROLLBACK`, và đếm số lần ghi vào file database lúc `COMMIT` và lúc `ROLLBACK`.

<details>
<summary>Code</summary>

```bash
# Shows how dirty pages move through the dirty list of one write transaction
# (rollback journal, DELETE mode, page_size 4096): ADD at the head on the first
# write, one JOURNAL line per page, FRONT when a statement releases the page,
# never on the LRU list, and STORE in page-number order at COMMIT. A second
# transaction in the same connection then dirties two pages and ends with
# ROLLBACK: PLAYBACK from the journal into the cached pages, CLEAN, no STORE.
# Run in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
#   bash p5a_dirty.sh
set -e
mkdir -p tr
# Turn on the pcache trace (needs SQLITE_DEBUG) and the pager trace in a copy.
sed -e 's/^#if defined(SQLITE_DEBUG) && 0$/#if defined(SQLITE_DEBUG) \&\& 1/' \
    -e 's/^  int sqlite3PcacheTrace = 2; /  int sqlite3PcacheTrace = 1; /' \
    -e '/^#if 0$/{N;s/^#if 0\nint sqlite3PagerTrace=1;/#if 1\nint sqlite3PagerTrace=1;/}' \
    sqlite3.c > tr/sqlite3.c
cp sqlite3.h tr/
cat > tr/dirty.c <<'EOF'
#include "sqlite3.c"

static sqlite3 *db;
static PCache *pc;
static Pager *pg;
static sqlite3_io_methods wio;
static const sqlite3_io_methods *bio;
static int dbwrites;

/* Wrapper around xWrite of the database file (not the journal): count writes. */
static int wWrite(sqlite3_file *f, const void *b, int n, sqlite3_int64 off) {
  dbwrites++;
  return bio->xWrite(f, b, n, off);
}

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static const char *fl(PgHdr *p) {
  static char b[8];
  int n = 0;
  if (p->flags & PGHDR_CLEAN) b[n++] = 'C';
  if (p->flags & PGHDR_DIRTY) b[n++] = 'D';
  if (p->flags & PGHDR_WRITEABLE) b[n++] = 'W';
  if (p->flags & PGHDR_NEED_SYNC) b[n++] = 'S';
  b[n] = 0;
  return b;
}

static int cmp(const void *a, const void *b) {
  return (int)(*(PgHdr *const *)a)->pgno - (int)(*(PgHdr *const *)b)->pgno;
}

/* One line: dirty list head->tail, LRU newest->oldest, pages with nRef>0,
   each page as pgno:flags:nRef (C clean, D dirty, W writeable, S need_sync). */
static void state(const char *label) {
  PCache1 *c1 = (PCache1 *)pc->pCache;
  PgHdr1 *anchor = &c1->pGroup->lru, *q;
  PgHdr *ref[64];
  int nref = 0;
  printf("  %-14s dirty:", label);
  for (PgHdr *p = pc->pDirty; p; p = p->pDirtyNext)
    printf(" %u:%s:%lld", p->pgno, fl(p), p->nRef);
  printf(" | lru:");
  for (q = anchor->pLruNext; !q->isAnchor; q = q->pLruNext) printf(" %u", q->iKey);
  for (unsigned i = 0; i < c1->nHash; i++)
    for (q = c1->apHash[i]; q; q = q->pNext) {
      PgHdr *h = (PgHdr *)q->page.pExtra;
      if (h->pPage && h->nRef > 0) ref[nref++] = h;
    }
  qsort(ref, nref, sizeof ref[0], cmp);
  printf(" | nRef>0:");
  for (int i = 0; i < nref; i++)
    printf(" %u:%s:%lld", ref[i]->pgno, fl(ref[i]), ref[i]->nRef);
  printf("\n");
}

/* probe(x) returns x and prints the state while the cursor is on the row. */
static void probe(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  state("  in statement");
  sqlite3_result_value(ctx, argv[0]);
}

static int row(void *arg, int n, char **v, char **name) {
  (void)arg;
  printf("  row:");
  for (int i = 0; i < n; i++) printf(" %s=%s", name[i], v[i]);
  printf("\n");
  return 0;
}

static const char *st(void) {
  static const char *name[] = {"OPEN", "READER", "WRITER_LOCKED", "WRITER_CACHEMOD",
                               "WRITER_DBMOD", "WRITER_FINISHED", "ERROR"};
  return name[pg->eState];
}

static void run(const char *sql, const char *label) {
  printf("%s\n", sql);
  fflush(stdout);
  ex(sql);
  state(label);
}

/* Same as run(), and prints the rows the statement returns. */
static void run2(const char *sql, const char *label) {
  printf("%s\n", sql);
  fflush(stdout);
  sqlite3_exec(db, sql, row, 0, 0);
  state(label);
}

int main(void) {
  sqlite3PagerTrace = 0;
  sqlite3PcacheTrace = 0;
  sqlite3_open("dirty.db", &db);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
     "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
     "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<10)"
     " INSERT INTO t SELECT i, CAST(printf('%.*c', 3000, 'a') AS BLOB) FROM c;");
  sqlite3_close(db);

  sqlite3_open("dirty.db", &db);
  sqlite3_create_function(db, "probe", 1, SQLITE_UTF8, 0, probe, 0, 0);
  pg = sqlite3BtreePager(db->aDb[0].pBt);
  pc = pg->pPCache;
  bio = pg->fd->pMethods;
  wio = *bio;
  wio.xWrite = wWrite;
  pg->fd->pMethods = &wio;
  ex("SELECT count(*) FROM sqlite_schema");
  sqlite3PagerTrace = 1;
  sqlite3PcacheTrace = 1;
  run("BEGIN", "after BEGIN");
  run("UPDATE t SET v=probe(CAST(printf('%.*c',3000,'b') AS BLOB)) WHERE id=3", "after stmt");
  run("UPDATE t SET v=CAST(printf('%.*c',3000,'c') AS BLOB) WHERE id=7", "after stmt");
  run("UPDATE t SET v=CAST(printf('%.*c',3000,'d') AS BLOB) WHERE id=5", "after stmt");
  run("UPDATE t SET v=probe(CAST(printf('%.*c',3000,'e') AS BLOB)) WHERE id=3", "after stmt");
  run("SELECT length(v) FROM t WHERE id=7", "after stmt");
  dbwrites = 0;
  run("COMMIT", "after COMMIT");
  printf("  database file writes during COMMIT: %d\n", dbwrites);
  run("BEGIN", "after BEGIN");
  run("UPDATE t SET v=CAST(printf('%.*c',3000,'f') AS BLOB) WHERE id=3", "after stmt");
  run("UPDATE t SET v=CAST(printf('%.*c',3000,'g') AS BLOB) WHERE id=7", "after stmt");
  printf("  pager state %s, spills %u\n", st(), pg->aStat[PAGER_STAT_SPILL]);
  dbwrites = 0;
  run("ROLLBACK", "after ROLLBACK");
  printf("  pager state %s, database file writes during ROLLBACK: %d\n", st(), dbwrites);
  run2("SELECT (SELECT substr(v,1,1) FROM t WHERE id=3) AS id3,"
       " (SELECT substr(v,1,1) FROM t WHERE id=7) AS id7", "after SELECT");
  sqlite3_close(db);
  return 0;
}
EOF
cd tr
gcc -O2 -Wall -DSQLITE_DEBUG dirty.c -lm -o dirty
# Keep the trace lines this lab explains; replace the pointer ids with labels.
./dirty | grep -v '\.FETCH \|\.UNPIN \|\.TRUNCATE \|\.CLOSE\|^TRANSACTION\|^CLOSE\|^DATABASE SYNC\|^ *[0-9]*: ' |
  sed -E -e 's/^[0-9A-Fa-fx]+\.(DIRTY|CLEAN|SPILL)/pcache \1/' \
         -e 's/^(FETCH|JOURNAL|STORE|COMMIT|SYNC journal of|STMT-JOURNAL|STRESS|APPEND|ROLLBACK|PLAYBACK|Truncate) -?[0-9]+/\1 db/' \
         -e 's/ hash\([0-9a-f]+\)//'
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5a_dirty.sh
# -> BEGIN
# ->   after BEGIN    dirty: | lru: 1 | nRef>0:
# -> UPDATE t SET v=probe(CAST(printf('%.*c',3000,'b') AS BLOB)) WHERE id=3
# -> FETCH db page 2
# -> FETCH db page 5
# ->     in statement dirty: | lru: | nRef>0: 1:C:1 2:C:1 5:C:1
# -> pcache DIRTY 5
# -> pcache DIRTYLIST.ADD 5
# -> JOURNAL db page 5 needSync=1
# -> pcache DIRTYLIST.FRONT 5
# ->   after stmt     dirty: 5:DWS:0 | lru: 2 | nRef>0: 1:C:1
# -> UPDATE t SET v=CAST(printf('%.*c',3000,'c') AS BLOB) WHERE id=7
# -> FETCH db page 9
# -> pcache DIRTY 9
# -> pcache DIRTYLIST.ADD 9
# -> JOURNAL db page 9 needSync=1
# -> pcache DIRTYLIST.FRONT 9
# ->   after stmt     dirty: 9:DWS:0 5:DWS:0 | lru: 2 | nRef>0: 1:C:1
# -> UPDATE t SET v=CAST(printf('%.*c',3000,'d') AS BLOB) WHERE id=5
# -> FETCH db page 7
# -> pcache DIRTY 7
# -> pcache DIRTYLIST.ADD 7
# -> JOURNAL db page 7 needSync=1
# -> pcache DIRTYLIST.FRONT 7
# ->   after stmt     dirty: 7:DWS:0 9:DWS:0 5:DWS:0 | lru: 2 | nRef>0: 1:C:1
# -> UPDATE t SET v=probe(CAST(printf('%.*c',3000,'e') AS BLOB)) WHERE id=3
# ->     in statement dirty: 7:DWS:0 9:DWS:0 5:DWS:1 | lru: | nRef>0: 1:C:1 2:C:1 5:DWS:1
# -> pcache DIRTYLIST.FRONT 5
# ->   after stmt     dirty: 5:DWS:0 7:DWS:0 9:DWS:0 | lru: 2 | nRef>0: 1:C:1
# -> SELECT length(v) FROM t WHERE id=7
# -> pcache DIRTYLIST.FRONT 9
# ->   after stmt     dirty: 9:DWS:0 5:DWS:0 7:DWS:0 | lru: 2 | nRef>0: 1:C:1
# -> COMMIT
# -> pcache DIRTY 1
# -> pcache DIRTYLIST.ADD 1
# -> JOURNAL db page 1 needSync=1
# -> SYNC journal of db
# -> SYNC journal of db
# -> STORE db page 1
# -> STORE db page 5
# -> STORE db page 7
# -> STORE db page 9
# -> pcache CLEAN-ALL
# -> pcache DIRTYLIST.REMOVE 1
# -> pcache CLEAN 1
# -> pcache DIRTYLIST.REMOVE 9
# -> pcache CLEAN 9
# -> pcache DIRTYLIST.REMOVE 5
# -> pcache CLEAN 5
# -> pcache DIRTYLIST.REMOVE 7
# -> pcache CLEAN 7
# -> COMMIT db
# -> pcache CLEAN-ALL
# ->   after COMMIT   dirty: | lru: 1 7 5 9 2 | nRef>0:
# ->   database file writes during COMMIT: 4
# -> BEGIN
# ->   after BEGIN    dirty: | lru: 1 7 5 9 2 | nRef>0:
# -> UPDATE t SET v=CAST(printf('%.*c',3000,'f') AS BLOB) WHERE id=3
# -> pcache DIRTY 5
# -> pcache DIRTYLIST.ADD 5
# -> JOURNAL db page 5 needSync=1
# -> pcache DIRTYLIST.FRONT 5
# ->   after stmt     dirty: 5:DWS:0 | lru: 2 7 9 | nRef>0: 1:C:1
# -> UPDATE t SET v=CAST(printf('%.*c',3000,'g') AS BLOB) WHERE id=7
# -> pcache DIRTY 9
# -> pcache DIRTYLIST.ADD 9
# -> JOURNAL db page 9 needSync=1
# -> pcache DIRTYLIST.FRONT 9
# ->   after stmt     dirty: 9:DWS:0 5:DWS:0 | lru: 2 7 | nRef>0: 1:C:1
# ->   pager state WRITER_CACHEMOD, spills 0
# -> ROLLBACK
# -> ROLLBACK db
# -> Truncate db npage 12
# -> PLAYBACK db page 5 main-journal
# -> pcache DIRTYLIST.FRONT 5
# -> PLAYBACK db page 9 main-journal
# -> pcache DIRTYLIST.FRONT 9
# -> pcache CLEAN-ALL
# -> pcache DIRTYLIST.REMOVE 9
# -> pcache CLEAN 9
# -> pcache DIRTYLIST.REMOVE 5
# -> pcache CLEAN 5
# ->   after ROLLBACK dirty: | lru: 1 5 9 2 7 | nRef>0:
# ->   pager state OPEN, database file writes during ROLLBACK: 0
# -> SELECT (SELECT substr(v,1,1) FROM t WHERE id=3) AS id3, (SELECT substr(v,1,1) FROM t WHERE id=7) AS id7
# ->   row: id3=e id7=c
# ->   after SELECT   dirty: | lru: 1 9 2 5 7 | nRef>0:
```

</details>

Các dòng trace của pcache và pager có nghĩa như sau:

<div align="center">

| Dòng | Nghĩa | Nguồn |
|:---|:---|:---|
| `pcache DIRTY P` | Page P đổi từ sạch sang bẩn | [`pcache.c` dòng 600](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L600) |
| `pcache DIRTYLIST.ADD P`, `.FRONT P`, `.REMOVE P` | Gắn P vào đầu, dời P lên đầu, gỡ P khỏi danh sách page bẩn | [`pcache.c` dòng 198-200](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L198-L200) |
| `pcache CLEAN P`, `CLEAN-ALL` | Page P sạch lại, hay làm sạch mọi page bẩn | [`pcache.c` dòng 620](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L620), [dòng 632](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L632) |
| `pcache SPILL P` | Chọn P để spill (mục 5.2) | [`pcache.c` dòng 480](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L480) |
| `FETCH db page P` | Pager đọc P từ file database | [`pager.c` dòng 3116](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3116) |
| `JOURNAL db page P needSync=1` | Chép bản gốc của P vào journal | [`pager.c` dòng 6072](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6072) |
| `SYNC journal of db` | Một lần sync file journal | [`pager.c` dòng 4402](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4402), [dòng 4414](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4414) |
| `STORE db page P` | Ghi P vào file database | [`pager.c` dòng 4544](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4544) |
| `STRESS db page P` | Spill P xong, trước khi làm sạch nó | [`pager.c` dòng 4722](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4722) |
| `ROLLBACK db` | Pager bắt đầu `ROLLBACK` | [`pager.c` dòng 6816](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6816) |
| `Truncate db npage N` | Cắt file database về N page nếu pager đã ghi vào file | [`pager.c` dòng 2722-2727](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2722-L2727) |
| `PLAYBACK db page P main-journal` | Chép bản gốc của P từ journal vào lại page | [`pager.c` dòng 2418-2421](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2418-L2421) |

</div>

Output không có dòng `STMT-JOURNAL` nào. Mỗi lệnh `UPDATE` sửa một row theo rowid, nên không mở statement transaction, và bước 5 không chạy ([`update.c` dòng 757-758](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/update.c#L757-L758), [`vdbeaux.c` dòng 2694](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2694)). Trace của transaction đầu cho thấy năm điều:

- **Page vào đầu danh sách khi bị sửa lần đầu.** Ba lệnh `UPDATE` đầu sửa page 5, 9 rồi 7. Mỗi page đi qua `DIRTY`, `DIRTYLIST.ADD` rồi `JOURNAL ... needSync=1`, và mang cờ `DWS`. Danh sách thành `7 9 5`: page sửa sau đứng trước.
- **Mỗi page vào journal một lần mỗi transaction.** Lệnh thứ tư sửa lại page 5. Không có `DIRTY`, `ADD` hay `JOURNAL` nào, vì page 5 đã có `WRITEABLE`.
- **Thứ tự là lần dùng cuối, không phải lần sửa cuối.** Page 5 lên đầu ở dòng `DIRTYLIST.FRONT 5`, lúc lệnh thả nó, chứ không phải lúc sửa. Lệnh `SELECT` chỉ đọc page 9 cũng dời page 9 lên đầu: `9 5 7`.
- **Page bẩn không vào LRU.** Trong suốt transaction, LRU chỉ có page gốc 2. Page 1 được B-tree giữ từ đầu tới cuối transaction, nên luôn có `nRef` bằng 1.
- **Commit ghi theo số page.** `COMMIT` sửa page 1 để tăng file change counter, nên page 1 cũng bẩn và vào journal. Sau hai lần sync journal, pager ghi `1 5 7 9`, xếp theo số page bởi `sqlite3PcacheDirtyList()` ([`pcache.c` dòng 815-824](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L815-L824), [`pager.c` dòng 6658-6661](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6658-L6661)). Rồi `CLEAN-ALL` làm sạch từng page theo thứ tự của danh sách page bẩn, `1 9 5 7`, và các page vào LRU. Bộ đếm ghi nhận đúng 4 lần ghi file database.

Transaction thứ hai sửa lại row 3 và 7, tức page 5 và 9, rồi kết thúc bằng `ROLLBACK`. Page 5 lại đi qua `DIRTY`, `ADD` và `JOURNAL`, vì `COMMIT` đã xoá cờ `WRITEABLE` của nó ([`pcache.c` dòng 618](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L618)) và xoá danh sách page đã vào journal ([`pager.c` dòng 2136](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2136)). Trước `ROLLBACK`, pager ở `WRITER_CACHEMOD` và chưa spill lần nào. Trace của `ROLLBACK` cho thấy ba điều:

- **Bản gốc được chép vào lại page trong cache.** Mỗi dòng `PLAYBACK` ứng với một bản ghi của journal. Playback chép bản gốc vào page bằng `memcpy()` ([`pager.c` dòng 2482-2485](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2482-L2485)). Page vẫn bẩn, nên khi playback thả nó, page được dời lên đầu danh sách page bẩn (`DIRTYLIST.FRONT`).
- **File database không bị ghi.** Playback chỉ ghi bản gốc xuống file khi pager đã ở `WRITER_DBMOD` ([`pager.c` dòng 2427-2430](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2427-L2430)). Ở `WRITER_CACHEMOD`, file chưa đổi nên không cần ghi. Dòng `Truncate db npage 12` cũng không cắt gì vì cùng lý do. Bộ đếm ghi nhận 0 lần ghi file database lúc `ROLLBACK`.
- **Cả cache được làm sạch.** Cuối playback, `pager_end_transaction()` gọi `sqlite3PcacheCleanAll()` ([`pager.c` dòng 2139-2141](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2139-L2141)). Page 9 rồi page 5 sạch lại theo thứ tự của danh sách page bẩn và vào LRU. Lệnh `SELECT` sau đó đọc ra `e` và `c`, giá trị của transaction đầu, mà không có dòng `FETCH` nào. Hai page lá đã có lại bản gốc ngay trong cache.

Nếu transaction đã spill, pager ở `WRITER_DBMOD`, và playback ghi bản gốc của các page đã spill xuống cả file database. Ca đó nằm ở [journal.md mục 5.1](../recovery/journal/journal.md#51-rollback-và-rollback-to). Ở WAL mode, `ROLLBACK` không chép gì. Page bẩn và page đã thành frame chưa commit bị bỏ khỏi cache nếu không ai giữ, hay được đọc lại nếu đang có người giữ ([`pager.c` dòng 3193-3214](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3193-L3214), [dòng 3158-3175](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3158-L3175)).

### 5.2. Ngưỡng spill

Spill không đợi cache đầy hẳn. Ở bước 3 của mục 4.2, pcache1 từ chối cấp chỗ cho page mới khi số page bị ghim chạm `n90pct`, tức 90% của `nMax`. Page bị ghim gồm page bẩn và page sạch đang dùng, tức page mà B-tree hay cursor đang giữ. Khi bị từ chối, `getPageNormal()` gọi `sqlite3PcacheFetchStress()`. Hàm này spill khi số page trong cache lớn hơn `szSpill`, mặc định là 1 ([`pcache.c` dòng 451-453](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L451-L453)). Vì vậy với setting mặc định, mỗi lần bị từ chối là một lần spill.

Chương trình dưới đây đo lúc spill bắt đầu. Bảng có mỗi row chiếm trọn một page lá, sâu 3 tầng với 1000 row hay sâu 2 tầng với 300 row. Một lệnh `UPDATE t SET v=... WHERE id<=k` sửa lần lượt các row, mỗi row một page lá mới. Chương trình bọc `xFetch` của pcache1 để biết lần từ chối đầu tiên, và đọc trạng thái pcache1 ngay lúc đó.

<details>
<summary>Code</summary>

```c
// Shows when the first spill happens: one UPDATE dirties one leaf per row
// (each row fills one page); at the first fetch that pcache1 refuses
// (pcache1FetchStage2 step 3) the program prints the cache counters, the
// number of dirty pages and the clean pages that are pinned at that moment.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p5a_onset.c -lm -o p5a_onset && ./p5a_onset
#include "sqlite3.c"

static sqlite3 *db;
static PCache *pc;
static sqlite3_pcache_methods2 base, wrap;
static int armed, refused, spills;

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static const char *kind(PgHdr *h) {
  unsigned char t = ((unsigned char *)h->pData)[h->pgno == 1 ? 100 : 0];
  if (t == 0x05) return "interior";
  if (t == 0x0d) return "leaf";
  return "other";
}

static int cmp(const void *a, const void *b) {
  return (int)(*(PgHdr *const *)a)->pgno - (int)(*(PgHdr *const *)b)->pgno;
}

static void report(PCache1 *c1, unsigned key) {
  PgHdr *cl[64];
  int ncl = 0, ndirty = 0;
  for (PgHdr *p = pc->pDirty; p; p = p->pDirtyNext) ndirty++;
  for (unsigned i = 0; i < c1->nHash; i++)
    for (PgHdr1 *q = c1->apHash[i]; q; q = q->pNext) {
      PgHdr *h = (PgHdr *)q->page.pExtra;
      if (q->pLruNext == 0 && h->pPage && (h->flags & PGHDR_CLEAN)) cl[ncl++] = h;
    }
  qsort(cl, ncl, sizeof cl[0], cmp);
  printf("  refused fetch of page %u: nPage=%u nRecyclable=%u nPinned=%u"
         " dirty=%d clean pinned=%d\n", key, c1->nPage, c1->nRecyclable,
         c1->nPage - c1->nRecyclable, ndirty, ncl);
  printf("  clean pinned pages:");
  for (int i = 0; i < ncl; i++)
    printf(" %u(%s,nRef=%lld)", cl[i]->pgno, kind(cl[i]), cl[i]->nRef);
  printf("\n");
}

/* Wrapper around pcache1's xFetch: report the first refusal of createFlag 1. */
static sqlite3_pcache_page *wFetch(sqlite3_pcache *p, unsigned key, int cf) {
  sqlite3_pcache_page *r = base.xFetch(p, key, cf);
  if (armed && cf == 1 && r == 0 && refused++ == 0) report((PCache1 *)p, key);
  return r;
}

/* Wrapper around pagerStress(): report the first spill. */
static int wStress(void *pArg, PgHdr *pPg) {
  if (spills++ == 0)
    printf("  first spill: page %u, PCache page count %d > szSpill %d\n",
           pPg->pgno, sqlite3PcachePagecount(pc), pc->szSpill);
  return pagerStress(pArg, pPg);
}

static void build(const char *file, int rows) {
  char sql[512];
  sqlite3_open(file, &db);
  snprintf(sql, sizeof sql,
           "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
           "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
           "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<%d)"
           " INSERT INTO t SELECT i, CAST(printf('%%.*c', 3000, 'a') AS BLOB) FROM c;",
           rows);
  ex(sql);
  sqlite3_close(db);
}

static void run(const char *file, int depth, int cache, int k, char c) {
  char sql[256];
  sqlite3_open(file, &db);
  pc = sqlite3BtreePager(db->aDb[0].pBt)->pPCache;
  pc->xStress = wStress;
  snprintf(sql, sizeof sql, "PRAGMA cache_size=%d", cache);
  ex(sql);
  PCache1 *c1 = (PCache1 *)pc->pCache;
  printf("depth %d, cache_size %d: nMax=%u n90pct=%u mxPinned=%u szSpill=%d\n",
         depth, cache, c1->nMax, c1->n90pct, c1->pGroup->mxPinned, pc->szSpill);
  armed = 1;
  refused = spills = 0;
  snprintf(sql, sizeof sql,
           "UPDATE t SET v=CAST(printf('%%.*c', 3000, '%c') AS BLOB) WHERE id<=%d", c, k);
  ex(sql);
  armed = 0;
  printf("  after UPDATE id<=%d: refusals=%d spills=%d PAGER_STAT_SPILL=%u\n", k,
         refused, spills, sqlite3BtreePager(db->aDb[0].pBt)->aStat[PAGER_STAT_SPILL]);
  sqlite3_close(db);
}

int main(void) {
  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &base);
  wrap = base;
  wrap.xFetch = wFetch;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &wrap);
  build("d3.db", 1000);
  build("d2.db", 300);
  run("d3.db", 3, 100, 150, 'b');
  run("d3.db", 3, 200, 250, 'c');
  run("d3.db", 3, 500, 550, 'd');
  run("d2.db", 2, 100, 150, 'b');
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p5a_onset.c -lm -o p5a_onset && ./p5a_onset
# -> depth 3, cache_size 100: nMax=100 n90pct=90 mxPinned=100 szSpill=1
# ->   refused fetch of page 90: nPage=90 nRecyclable=0 nPinned=90 dirty=87 clean pinned=3
# ->   clean pinned pages: 1(leaf,nRef=1) 2(interior,nRef=1) 531(interior,nRef=1)
# ->   first spill: page 3, PCache page count 90 > szSpill 1
# ->   after UPDATE id<=150: refusals=64 spills=64 PAGER_STAT_SPILL=64
# -> depth 3, cache_size 200: nMax=200 n90pct=180 mxPinned=200 szSpill=1
# ->   refused fetch of page 180: nPage=180 nRecyclable=0 nPinned=180 dirty=177 clean pinned=3
# ->   clean pinned pages: 1(leaf,nRef=1) 2(interior,nRef=1) 531(interior,nRef=1)
# ->   first spill: page 3, PCache page count 180 > szSpill 1
# ->   after UPDATE id<=250: refusals=74 spills=74 PAGER_STAT_SPILL=74
# -> depth 3, cache_size 500: nMax=500 n90pct=450 mxPinned=500 szSpill=1
# ->   refused fetch of page 450: nPage=450 nRecyclable=0 nPinned=450 dirty=447 clean pinned=3
# ->   clean pinned pages: 1(leaf,nRef=1) 2(interior,nRef=1) 531(interior,nRef=1)
# ->   first spill: page 3, PCache page count 450 > szSpill 1
# ->   after UPDATE id<=550: refusals=104 spills=104 PAGER_STAT_SPILL=104
# -> depth 2, cache_size 100: nMax=100 n90pct=90 mxPinned=100 szSpill=1
# ->   refused fetch of page 91: nPage=90 nRecyclable=0 nPinned=90 dirty=88 clean pinned=2
# ->   clean pinned pages: 1(leaf,nRef=1) 2(interior,nRef=1)
# ->   first spill: page 3, PCache page count 90 > szSpill 1
# ->   after UPDATE id<=150: refusals=63 spills=63 PAGER_STAT_SPILL=63
```

</details>

Lần từ chối đầu tiên xảy ra đúng khi $\texttt{nPinned} = \texttt{n90pct}$: 90, 180 và 450. Lúc đó `nRecyclable` là 0, vì mọi page trong cache hoặc bẩn, hoặc đang được giữ. Phần chênh giữa `n90pct` và số page bẩn là các page sạch đang dùng. Với cây 3 tầng, đó là page 1 mà B-tree giữ suốt transaction, cùng page gốc 2 và page nhánh 531 trên đường cursor đi xuống page lá. `moveToParent()` chỉ thả page con mà cursor rời đi, nên các page tổ tiên vẫn bị giữ ([`btree.c` dòng 5530](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5530)). Vì vậy spill bắt đầu ở 87, 177 và 447 page bẩn. Với cây 2 tầng, chỉ có page 1 và page gốc, nên spill bắt đầu ở $90 - 2 = 88$ page bẩn.

Từ lúc đó, mỗi page lá mới cần thêm một lần spill. Với cache 100 page và `k=150`, có 64 lần spill: 63 page lá của row 88 tới 150, cộng page lá của row 151. Lệnh quét đọc row 151 để biết đã hết khoảng `id<=150`, nên cũng phải lấy page lá chứa nó.

`sqlite3PcacheFetchStress()` chọn page để spill bằng hai vòng lặp ([`pcache.c` dòng 463-470](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L463-L470)). Vòng đầu bắt đầu từ `pSynced`, một con trỏ vào danh sách page bẩn. Theo comment của struct `PCache`, con trỏ này gần như luôn trỏ tới page cũ nhất không có `NEED_SYNC`, hay tới một page cũ hơn page đó ([`pcache.c` dòng 32-39](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L32-L39)). Nhờ vậy vòng đầu khỏi duyệt lại từ cuối danh sách mỗi lần. Hai vòng lặp là:

1. Đi từ `pSynced` về phía đầu danh sách page bẩn, lấy page đầu tiên có `nRef` bằng 0 và không có `NEED_SYNC`.
2. Không có page như vậy thì đi từ cuối danh sách về phía đầu, lấy page đầu tiên có `nRef` bằng 0.

`pSynced` đổi theo bốn quy tắc:

- Vòng 1 lưu lại page nó tìm được, hay NULL nếu không có ([`pcache.c` dòng 467](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L467)).
- Sau mỗi lần sync journal, `sqlite3PcacheClearSyncFlags()` xoá `NEED_SYNC` của mọi page bẩn và cho `pSynced` trỏ tới cuối danh sách ([`pcache.c` dòng 650-659](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L650-L659)).
- Khi page mà `pSynced` trỏ tới bị gỡ khỏi danh sách, `pSynced` dời sang page mới hơn kế bên, hay thành NULL nếu page đó ở đầu danh sách ([`pcache.c` dòng 206-208](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L206-L208)). Lần dời một page lên đầu (`FRONT`) cũng gỡ page ra trước rồi mới gắn lại ([`pcache.c` dòng 185-187](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L185-L187)).
- Khi `pSynced` là NULL và một page không có `NEED_SYNC` được gắn vào danh sách, `pSynced` trỏ tới page đó ([`pcache.c` dòng 252-256](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L252-L256)).

Comment của struct `PCache` cũng ghi lý do của thứ tự ưu tiên: *"It is better to eject a page that does not require a journal sync than one that does"*. Page có `NEED_SYNC` chỉ được ghi vào file database sau khi journal đã sync, vì nếu mất điện giữa chừng, bản gốc của nó phải có trên đĩa để rollback. Với `synchronous=FULL` của mọi lab trong note, sync journal tốn hai lời gọi sync (mục 5.3).

Chương trình dưới đây cho thấy cả hai vòng lặp. Cache đặt `cache_size=10`, nên `n90pct` là 9. Mỗi lệnh `UPDATE` sửa một row trên một page lá riêng. Bảy lệnh đầu làm bẩn page 3 tới 9 mà chưa spill: 7 page bẩn cộng page 1 và page gốc là 9 page bị ghim. Từ lệnh thứ tám, mỗi page mới cần một lần spill. Lần chạy thứ hai đổi đúng một đầu vào: lệnh thứ 14 sửa `id=20` thay vì `id=1`.

<details>
<summary>Code</summary>

```bash
# Shows which dirty page each spill writes (pcache cache_size 10, rollback
# journal): the search from pSynced for a page without NEED_SYNC, the fallback
# to the oldest unreferenced dirty page with a journal sync, and how re-dirtying
# an already journaled page (id=1) gives a newer page without NEED_SYNC.
# The two runs differ only in the 14th UPDATE: id=1 (re-dirty) or id=20 (new).
# Run in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
#   bash p5a_victim.sh
set -e
mkdir -p tr
# Turn on the pcache trace (needs SQLITE_DEBUG) and the pager trace in a copy.
sed -e 's/^#if defined(SQLITE_DEBUG) && 0$/#if defined(SQLITE_DEBUG) \&\& 1/' \
    -e 's/^  int sqlite3PcacheTrace = 2; /  int sqlite3PcacheTrace = 1; /' \
    -e '/^#if 0$/{N;s/^#if 0\nint sqlite3PagerTrace=1;/#if 1\nint sqlite3PagerTrace=1;/}' \
    sqlite3.c > tr/sqlite3.c
cp sqlite3.h tr/
cat > tr/victim.c <<'EOF'
#include "sqlite3.c"

static sqlite3 *db;
static Pager *pg;
static PCache *pc;
static sqlite3_pcache_methods2 base, wrap;
static unsigned synced_at_refusal;

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static const char *fl(PgHdr *p) {
  static char b[8];
  int n = 0;
  if (p->flags & PGHDR_CLEAN) b[n++] = 'C';
  if (p->flags & PGHDR_DIRTY) b[n++] = 'D';
  if (p->flags & PGHDR_WRITEABLE) b[n++] = 'W';
  if (p->flags & PGHDR_NEED_SYNC) b[n++] = 'S';
  b[n] = 0;
  return b;
}

static const char *st(void) {
  return pg->eState == PAGER_WRITER_CACHEMOD ? "CACHEMOD"
       : pg->eState == PAGER_WRITER_DBMOD ? "DBMOD" : "other";
}

/* Dirty list head (newest) -> tail (oldest), each page as pgno:flags:nRef. */
static void dirty(const char *label) {
  printf("  %-8s dirty:", label);
  for (PgHdr *p = pc->pDirty; p; p = p->pDirtyNext)
    printf(" %u:%s:%lld", p->pgno, fl(p), p->nRef);
  printf("\n");
}

/* Wrapper around pcache1's xFetch: remember pSynced when a fetch is refused,
   which is where sqlite3PcacheFetchStress() starts its first search. */
static sqlite3_pcache_page *wFetch(sqlite3_pcache *p, unsigned key, int cf) {
  sqlite3_pcache_page *r = base.xFetch(p, key, cf);
  if (cf == 1 && r == 0) synced_at_refusal = pc->pSynced ? pc->pSynced->pgno : 0;
  return r;
}

/* Wrapper around pagerStress(): print the state around each spill. */
static int verbose;
static char note[128];
static int wStress(void *pArg, PgHdr *pPg) {
  int rc;
  if (!verbose) {
    snprintf(note, sizeof note, "spill page %u, NEED_SYNC=%d, state %s", pPg->pgno,
             (pPg->flags & PGHDR_NEED_SYNC) != 0, st());
    return pagerStress(pArg, pPg);
  }
  dirty("before");
  printf("  search started at pSynced=%u, victim %u has NEED_SYNC=%d, state %s\n",
         synced_at_refusal, pPg->pgno, (pPg->flags & PGHDR_NEED_SYNC) != 0, st());
  fflush(stdout);
  rc = pagerStress(pArg, pPg);
  dirty("after");
  printf("  state %s, pSynced=%u\n", st(), pc->pSynced ? pc->pSynced->pgno : 0);
  return rc;
}

/* 16 single-row UPDATEs in one transaction. Statements 14-16 (and 8-9 when
   full is set) are traced and print the dirty list; the others print one line. */
static void run(const char *file, int id14, int full) {
  int ids[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 0, 14, 15};
  char sql[256];
  ids[13] = id14;
  sqlite3_open(file, &db);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
     "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
     "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<30)"
     " INSERT INTO t SELECT i, CAST(printf('%.*c', 3000, 'a') AS BLOB) FROM c;");
  sqlite3_close(db);
  sqlite3_open(file, &db);
  pg = sqlite3BtreePager(db->aDb[0].pBt);
  pc = pg->pPCache;
  pc->xStress = wStress;
  ex("PRAGMA cache_size=10; BEGIN");
  printf("== run: 14th UPDATE is id=%d; nMax=%u n90pct=%u mxPinned=%u\n", id14,
         ((PCache1 *)pc->pCache)->nMax, ((PCache1 *)pc->pCache)->n90pct,
         ((PCache1 *)pc->pCache)->pGroup->mxPinned);
  for (int i = 0; i < 16; i++) {
    /* A different value per statement, so every UPDATE really writes. */
    snprintf(sql, sizeof sql,
             "UPDATE t SET v=CAST(printf('%%.*c', 3000, '%c') AS BLOB) WHERE id=%d",
             'A' + i, ids[i]);
    verbose = i >= 13 || (full && (i == 7 || i == 8));
    note[0] = 0;
    if (verbose) printf("UPDATE id=%d\n", ids[i]);
    fflush(stdout);
    sqlite3PagerTrace = verbose;
    sqlite3PcacheTrace = verbose;
    ex(sql);
    sqlite3PagerTrace = 0;
    sqlite3PcacheTrace = 0;
    if (verbose)
      dirty("stmt end");
    else if (note[0])
      printf("UPDATE id=%d: %s\n", ids[i], note);
    else
      printf("UPDATE id=%d: no spill, dirty head is page %u\n", ids[i], pc->pDirty->pgno);
  }
  ex("COMMIT");
  sqlite3_close(db);
}

int main(void) {
  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &base);
  wrap = base;
  wrap.xFetch = wFetch;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &wrap);
  sqlite3PagerTrace = 0;
  sqlite3PcacheTrace = 0;
  run("redirty.db", 1, 1);
  run("fresh.db", 20, 0);
  return 0;
}
EOF
cd tr
gcc -O2 -Wall -DSQLITE_DEBUG victim.c -lm -o victim
# Keep the refused FETCH, SPILL, STRESS and SYNC lines; replace pointer ids.
./victim | grep -v '\.DIRTY\|\.CLEAN\|\.UNPIN \|\.TRUNCATE \|\.CLOSE\|^TRANSACTION\|^CLOSE\|^JOURNAL\|^FETCH\|^ *[0-9]*: ' |
  grep -v '\.FETCH .*result: [0-9A-Fa-fx]*[1-9A-Fa-f]' |
  sed -E -e 's/^[0-9A-Fa-fx]+\.(FETCH|SPILL)/pcache \1/' \
         -e 's/^(STORE|STRESS|SYNC journal of) -?[0-9]+/\1 db/' \
         -e 's/ hash\([0-9a-f]+\)//'
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5a_victim.sh
# -> == run: 14th UPDATE is id=1; nMax=10 n90pct=9 mxPinned=10
# -> UPDATE id=1: no spill, dirty head is page 3
# -> UPDATE id=2: no spill, dirty head is page 4
# -> UPDATE id=3: no spill, dirty head is page 5
# -> UPDATE id=4: no spill, dirty head is page 6
# -> UPDATE id=5: no spill, dirty head is page 7
# -> UPDATE id=6: no spill, dirty head is page 8
# -> UPDATE id=7: no spill, dirty head is page 9
# -> UPDATE id=8
# -> pcache FETCH 10 create (result: 0)  10: NULL
# -> pcache SPILL 3
# ->   before   dirty: 9:DWS:0 8:DWS:0 7:DWS:0 6:DWS:0 5:DWS:0 4:DWS:0 3:DWS:0
# ->   search started at pSynced=0, victim 3 has NEED_SYNC=1, state CACHEMOD
# -> SYNC journal of db
# -> SYNC journal of db
# -> STORE db page 3
# -> STRESS db page 3
# ->   after    dirty: 9:DW:0 8:DW:0 7:DW:0 6:DW:0 5:DW:0 4:DW:0
# ->   state DBMOD, pSynced=4
# ->   stmt end dirty: 10:DWS:0 9:DW:0 8:DW:0 7:DW:0 6:DW:0 5:DW:0 4:DW:0
# -> UPDATE id=9
# -> pcache FETCH 11 create (result: 0)  11: NULL
# -> pcache SPILL 4
# ->   before   dirty: 10:DWS:0 9:DW:0 8:DW:0 7:DW:0 6:DW:0 5:DW:0 4:DW:0
# ->   search started at pSynced=4, victim 4 has NEED_SYNC=0, state DBMOD
# -> STORE db page 4
# -> STRESS db page 4
# ->   after    dirty: 10:DWS:0 9:DW:0 8:DW:0 7:DW:0 6:DW:0 5:DW:0
# ->   state DBMOD, pSynced=5
# ->   stmt end dirty: 11:DWS:0 10:DWS:0 9:DW:0 8:DW:0 7:DW:0 6:DW:0 5:DW:0
# -> UPDATE id=10: spill page 5, NEED_SYNC=0, state DBMOD
# -> UPDATE id=11: spill page 6, NEED_SYNC=0, state DBMOD
# -> UPDATE id=12: spill page 7, NEED_SYNC=0, state DBMOD
# -> UPDATE id=13: spill page 8, NEED_SYNC=0, state DBMOD
# -> UPDATE id=1
# -> pcache FETCH 3 create (result: 0)   3: NULL
# -> pcache SPILL 9
# ->   before   dirty: 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0 9:DW:0
# ->   search started at pSynced=9, victim 9 has NEED_SYNC=0, state DBMOD
# -> STORE db page 9
# -> STRESS db page 9
# ->   after    dirty: 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   state DBMOD, pSynced=10
# ->   stmt end dirty: 3:DW:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# -> UPDATE id=14
# -> pcache FETCH 16 create (result: 0)  16: NULL
# -> pcache SPILL 3
# ->   before   dirty: 3:DW:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   search started at pSynced=10, victim 3 has NEED_SYNC=0, state DBMOD
# -> STORE db page 3
# -> STRESS db page 3
# ->   after    dirty: 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   state DBMOD, pSynced=0
# ->   stmt end dirty: 16:DWS:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# -> UPDATE id=15
# -> pcache FETCH 17 create (result: 0)  17: NULL
# -> pcache SPILL 10
# ->   before   dirty: 16:DWS:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   search started at pSynced=0, victim 10 has NEED_SYNC=1, state DBMOD
# -> SYNC journal of db
# -> SYNC journal of db
# -> STORE db page 10
# -> STRESS db page 10
# ->   after    dirty: 16:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0 11:DW:0
# ->   state DBMOD, pSynced=11
# ->   stmt end dirty: 17:DWS:0 16:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0 11:DW:0
# -> == run: 14th UPDATE is id=20; nMax=10 n90pct=9 mxPinned=10
# -> UPDATE id=1: no spill, dirty head is page 3
# -> UPDATE id=2: no spill, dirty head is page 4
# -> UPDATE id=3: no spill, dirty head is page 5
# -> UPDATE id=4: no spill, dirty head is page 6
# -> UPDATE id=5: no spill, dirty head is page 7
# -> UPDATE id=6: no spill, dirty head is page 8
# -> UPDATE id=7: no spill, dirty head is page 9
# -> UPDATE id=8: spill page 3, NEED_SYNC=1, state CACHEMOD
# -> UPDATE id=9: spill page 4, NEED_SYNC=0, state DBMOD
# -> UPDATE id=10: spill page 5, NEED_SYNC=0, state DBMOD
# -> UPDATE id=11: spill page 6, NEED_SYNC=0, state DBMOD
# -> UPDATE id=12: spill page 7, NEED_SYNC=0, state DBMOD
# -> UPDATE id=13: spill page 8, NEED_SYNC=0, state DBMOD
# -> UPDATE id=20
# -> pcache FETCH 22 create (result: 0)  22: NULL
# -> pcache SPILL 9
# ->   before   dirty: 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0 9:DW:0
# ->   search started at pSynced=9, victim 9 has NEED_SYNC=0, state DBMOD
# -> STORE db page 9
# -> STRESS db page 9
# ->   after    dirty: 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   state DBMOD, pSynced=10
# ->   stmt end dirty: 22:DWS:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# -> UPDATE id=14
# -> pcache FETCH 16 create (result: 0)  16: NULL
# -> pcache SPILL 10
# ->   before   dirty: 22:DWS:0 15:DWS:0 14:DWS:0 13:DWS:0 12:DWS:0 11:DWS:0 10:DWS:0
# ->   search started at pSynced=10, victim 10 has NEED_SYNC=1, state DBMOD
# -> SYNC journal of db
# -> SYNC journal of db
# -> STORE db page 10
# -> STRESS db page 10
# ->   after    dirty: 22:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0 11:DW:0
# ->   state DBMOD, pSynced=11
# ->   stmt end dirty: 16:DWS:0 22:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0 11:DW:0
# -> UPDATE id=15
# -> pcache FETCH 17 create (result: 0)  17: NULL
# -> pcache SPILL 11
# ->   before   dirty: 16:DWS:0 22:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0 11:DW:0
# ->   search started at pSynced=11, victim 11 has NEED_SYNC=0, state DBMOD
# -> STORE db page 11
# -> STRESS db page 11
# ->   after    dirty: 16:DWS:0 22:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0
# ->   state DBMOD, pSynced=12
# ->   stmt end dirty: 17:DWS:0 16:DWS:0 22:DW:0 15:DW:0 14:DW:0 13:DW:0 12:DW:0
```

</details>

Lần chạy đầu đi qua cả ba trường hợp:

- **Lần spill đầu sync journal.** Ở `UPDATE id=8`, page 3 tới 9 đều vừa vào journal nên đều có `NEED_SYNC`, và `pSynced` là NULL. Mỗi page vào danh sách khi chưa có `NEED_SYNC`, vì bước 2 ở mục 5.1 chạy trước bước 3, nên `pSynced` trỏ vào nó. Khi lệnh thả page, lần dời lên đầu gỡ page ra và `pSynced` thành NULL. Page được gắn lại khi đã có `NEED_SYNC`, nên `pSynced` vẫn là NULL. Vòng 1 vì vậy không có gì để duyệt, và vòng 2 lấy page cuối danh sách là page 3. `pagerStress()` sync journal trước khi ghi. Một trong hai điều kiện là đủ, và ở đây cả hai đều đúng: page có `NEED_SYNC`, và pager còn ở `WRITER_CACHEMOD` (mục 5.1). Ở `synchronous=FULL` đó là hai dòng `SYNC journal of db`. Với `NORMAL` chỉ còn một lần sync, với `OFF` không có lần nào (mục 5.3). Sau đó mọi page bẩn mất cờ `S`. `pSynced` trỏ tới page cuối là page 3, rồi dời sang page 4 khi page 3 rời danh sách.
- **Các lần sau lấy page cũ nhất không cần sync.** Từ `UPDATE id=9` tới `id=13`, vòng 1 lấy lần lượt page 4 tới 8, không có dòng `SYNC` nào. Page 10 tới 15 vừa vào journal sau lần sync nên mang `S` lại.
- **Page mới hơn được ưu tiên nếu không cần sync.** `UPDATE id=1` cần lại page 3, đã bị ghi xuống và rời cache. Page 3 đã nằm trong journal từ lần sửa đầu, nên lần sửa này không chép nó vào journal nữa và nó không có `S`. Ở `UPDATE id=14`, page cuối danh sách là page 10, có `S`. `pSynced` cũng là page 10, vì nó dời từ page 9 sang khi page 9 bị spill ở lệnh trước. Vòng 1 bỏ qua 10 tới 15 và lấy page 3, page mới nhất của danh sách, không cần sync.

Lần chạy thứ hai làm bẩn page 22 thay vì page 3. Page 22 chưa từng vào journal nên có `S`. Ở `UPDATE id=14`, mọi page bẩn đều có `S`, nên vòng 2 lấy page 10 và journal được sync lại. Đổi một row duy nhất đổi page bị spill và thêm hai lần sync.

> Danh sách page bẩn xếp theo lần dùng cuối, nhưng spill không lấy đúng page cũ nhất. Nó lấy page cũ nhất không cần sync journal, và chỉ sync khi không còn page nào như vậy.

Có thể chỉnh spill bằng `PRAGMA cache_spill`. Dạng boolean bật hay tắt spill cho mọi database của connection. Dạng `cache_spill=N` đặt `szSpill` cho một database ([`pragma.c` dòng 916-933](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L916-L933)). [Tài liệu](https://www.sqlite.org/pragma.html#pragma_cache_spill) viết: *"The number of pages in cache must exceed both the cache_spill threshold and the maximum cache size set by the PRAGMA cache_size statement in order for spilling to occur"*. Chương trình dưới đây chạy cùng một transaction 400 page lá với `cache_size=100` và bảy cách đặt `cache_spill`. Mỗi lần chạy in ba dòng. Dòng đầu là giá trị `PRAGMA cache_spill` đọc ra, `szSpill`, và cờ `doNotSpill` của pager. Dòng hai là số lần bị từ chối, số lần gọi `pagerStress()` và số lần spill thật. Dòng ba là số page lớn nhất trong cache, và số page ngay trước `COMMIT`:

<details>
<summary>Code</summary>

```c
// Shows what PRAGMA cache_spill changes: with cache_size 100, one UPDATE in an
// open transaction dirties 400 leaves (one row per page); the program counts
// refused fetches, calls of the stress callback, real spills, and the number of
// pages in the cache at the first spill and before COMMIT.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p5a_spillsize.c -lm -o p5a_spillsize && ./p5a_spillsize
#include "sqlite3.c"

static sqlite3 *db;
static PCache *pc;
static sqlite3_pcache_methods2 base, wrap;
static int armed, refusals, first_refusal, stress_calls, first_stress;
static unsigned max_page;

static void ex(const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int query_int(const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

/* Wrapper around pcache1's xFetch: count refusals of createFlag 1 and track
   the largest number of pages the cache held. */
static sqlite3_pcache_page *wFetch(sqlite3_pcache *p, unsigned key, int cf) {
  sqlite3_pcache_page *r = base.xFetch(p, key, cf);
  if (!armed) return r;
  if (cf == 1 && r == 0 && refusals++ == 0) first_refusal = ((PCache1 *)p)->nPage;
  if (((PCache1 *)p)->nPage > max_page) max_page = ((PCache1 *)p)->nPage;
  return r;
}

/* Wrapper around pagerStress(): count calls, note the page count at the first. */
static int wStress(void *pArg, PgHdr *pPg) {
  if (stress_calls++ == 0) first_stress = sqlite3PcachePagecount(pc);
  return pagerStress(pArg, pPg);
}

static void run(const char *pragma, char c) {
  char sql[256];
  Pager *pg;
  sqlite3_open("t.db", &db);
  pg = sqlite3BtreePager(db->aDb[0].pBt);
  pc = pg->pPCache;
  pc->xStress = wStress;
  ex("PRAGMA cache_size=100");
  if (pragma[0]) ex(pragma);
  printf("%-24s PRAGMA cache_spill -> %d, szSpill=%d, doNotSpill=%d\n",
         pragma[0] ? pragma : "(default)", query_int("PRAGMA cache_spill"),
         pc->szSpill, pg->doNotSpill);
  armed = 1;
  refusals = first_refusal = stress_calls = first_stress = 0;
  max_page = 0;
  ex("BEGIN");
  snprintf(sql, sizeof sql,
           "UPDATE t SET v=CAST(printf('%%.*c', 3000, '%c') AS BLOB) WHERE id<=400", c);
  ex(sql);
  printf("  refusals=%d (first at nPage=%d), xStress calls=%d (first at page count %d),"
         " PAGER_STAT_SPILL=%u\n", refusals, first_refusal, stress_calls, first_stress,
         pg->aStat[PAGER_STAT_SPILL]);
  printf("  max nPage=%u, nPage before COMMIT=%d\n", max_page,
         sqlite3PcachePagecount(pc));
  ex("COMMIT");
  armed = 0;
  sqlite3_close(db);
}

int main(void) {
  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &base);
  wrap = base;
  wrap.xFetch = wFetch;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &wrap);
  sqlite3_open("t.db", &db);
  ex("PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
     "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);"
     "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)"
     " INSERT INTO t SELECT i, CAST(printf('%.*c', 3000, 'a') AS BLOB) FROM c;");
  sqlite3_close(db);
  run("", 'b');
  run("PRAGMA cache_spill=50", 'c');
  run("PRAGMA cache_spill=300", 'd');
  run("PRAGMA cache_spill=OFF", 'e');
  run("PRAGMA cache_spill=256", 'f');
  run("PRAGMA cache_spill=512", 'g');
  run("PRAGMA cache_spill=257", 'h');
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p5a_spillsize.c -lm -o p5a_spillsize && ./p5a_spillsize
# -> (default)                PRAGMA cache_spill -> 100, szSpill=1, doNotSpill=0
# ->   refusals=314 (first at nPage=90), xStress calls=314 (first at page count 90), PAGER_STAT_SPILL=314
# ->   max nPage=99, nPage before COMMIT=99
# -> PRAGMA cache_spill=50    PRAGMA cache_spill -> 100, szSpill=50, doNotSpill=0
# ->   refusals=314 (first at nPage=90), xStress calls=314 (first at page count 90), PAGER_STAT_SPILL=314
# ->   max nPage=99, nPage before COMMIT=99
# -> PRAGMA cache_spill=300   PRAGMA cache_spill -> 300, szSpill=300, doNotSpill=0
# ->   refusals=314 (first at nPage=90), xStress calls=103 (first at page count 301), PAGER_STAT_SPILL=103
# ->   max nPage=301, nPage before COMMIT=298
# -> PRAGMA cache_spill=OFF   PRAGMA cache_spill -> 0, szSpill=1, doNotSpill=1
# ->   refusals=314 (first at nPage=90), xStress calls=314 (first at page count 90), PAGER_STAT_SPILL=0
# ->   max nPage=404, nPage before COMMIT=401
# -> PRAGMA cache_spill=256   PRAGMA cache_spill -> 0, szSpill=256, doNotSpill=1
# ->   refusals=314 (first at nPage=90), xStress calls=147 (first at page count 257), PAGER_STAT_SPILL=0
# ->   max nPage=404, nPage before COMMIT=401
# -> PRAGMA cache_spill=512   PRAGMA cache_spill -> 0, szSpill=512, doNotSpill=1
# ->   refusals=314 (first at nPage=90), xStress calls=0 (first at page count 0), PAGER_STAT_SPILL=0
# ->   max nPage=404, nPage before COMMIT=401
# -> PRAGMA cache_spill=257   PRAGMA cache_spill -> 257, szSpill=257, doNotSpill=0
# ->   refusals=314 (first at nPage=90), xStress calls=146 (first at page count 258), PAGER_STAT_SPILL=146
# ->   max nPage=258, nPage before COMMIT=255
```

</details>

Giá trị đọc ra là số lớn hơn giữa `nMax` và `szSpill` khi spill bật, và 0 khi spill tắt (mục 3.1). Output cho thấy pragma này làm gì thật:

- **Mặc định.** Pragma đọc ra 100, tức `nMax`, vì `szSpill` mặc định là 1. Có 314 lần từ chối, lần đầu ở 90 page, và 314 lần spill. Trong lần chạy này, cache không vượt 99 page. Câu *"must exceed ... the maximum cache size"* của tài liệu không đúng theo nghĩa đen: cache 100 page đã spill từ khi có 90 page, vì ngưỡng thật là 90% ở bước 3.
- **`cache_spill=50`.** Giống mặc định, vì 90 page đã lớn hơn 50. Pragma vẫn đọc ra 100, vì 100 lớn hơn 50.
- **`cache_spill=300`.** Pragma đọc ra 300. Lần từ chối vẫn bắt đầu ở 90 page. Nhưng `sqlite3PcacheFetchStress()` không spill khi cache chưa quá 300 page, mà cấp dòng mới bằng `xFetch(..., 2)`. Cache vì vậy lớn tới 301 page, gấp ba `cache_size`, rồi mới spill. Lần này đúng như tài liệu viết.
- **`cache_spill=OFF`.** `sqlite3PcacheFetchStress()` vẫn gọi `pagerStress()` 314 lần. Nhưng `pagerStress()` thấy cờ `SPILLFLAG_OFF` và trả về mà không ghi gì ([`pager.c` dòng 4682-4687](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4682-L4687)). Cache lớn theo transaction, tới 404 page.
- **`cache_spill=256`.** Spill bị tắt, không phải đặt ngưỡng 256. Cùng chuỗi `256` được đọc hai lần. Lần đầu nó thành `szSpill`. Lần sau `sqlite3GetBoolean()` đổi nó ra boolean bằng `(u8)sqlite3Atoi(z)`, và $256 \bmod 256 = 0$ ([`pragma.c` dòng 80-81](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L80-L81), [dòng 927-931](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L927-L931)). Pragma đọc ra 0 như `OFF`, và `pagerStress()` được gọi 147 lần mà không spill lần nào. Tài liệu không nhắc tới điều này.
- **`cache_spill=512`.** Cùng phép ép kiểu cho $512 \bmod 256 = 0$, nên pragma đọc ra 0 và `doNotSpill` là 1. Cache không vượt 404 page, chưa tới 512, nên `pagerStress()` không được gọi lần nào. Ở lần chạy này, chỉ giá trị đọc ra và cờ `doNotSpill` cho thấy spill bị tắt. Số lần spill bằng 0 không chứng minh gì, vì spill bật cũng chỉ bắt đầu khi cache vượt 512 page.
- **`cache_spill=257`.** $257 \bmod 256 = 1$, nên spill vẫn bật và `szSpill` là 257. Lần spill đầu ở 258 page, có 146 lần spill, và cache lớn nhất 258 page. Đây là ca `cache_spill=300` với ngưỡng dời xuống 257.

Phép ép kiểu `(u8)` cho 0 với mọi bội của 256. Vì vậy `cache_spill=N` với N là bội của 256 tắt spill, như hai lần chạy 256 và 512 cho thấy.

### 5.3. Spill ở rollback journal và WAL

`pagerStress()` ghi page được chọn theo journal mode ([`pager.c` dòng 4682-4724](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4682-L4724)):

- **Rollback journal.** Nếu page có `NEED_SYNC`, hay pager còn ở `WRITER_CACHEMOD`, `pagerStress()` gọi `syncJournal()`. Một trong hai điều kiện là đủ ([dòng 4707-4711](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4707-L4711)). `syncJournal()` lấy EXCLUSIVE lock trên file database ([dòng 4341-4342](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341-L4342)), sync journal, xoá `NEED_SYNC` của mọi page bẩn, rồi đưa pager sang `WRITER_DBMOD` ([dòng 4437-4438](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4437-L4438)). Sau đó page được ghi vào chính file database, ở offset $(P - 1) \cdot 4096$ ([dòng 4517-4527](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4517-L4527)).
- **WAL.** Page được ghi thành một frame ở cuối file `-wal`, qua `pagerWalFrames(pPager, pPg, 0, 0)`. Đối số thứ ba bằng 0 nghĩa là frame không phải frame commit ([dòng 4691-4696](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4691-L4696)). File database không đổi. `sqlite3PagerExclusiveLock()` không làm gì ở WAL mode ([`pager.c` dòng 6458-6483](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6458-L6483)).

Số lần sync trong `syncJournal()` tuỳ `PRAGMA synchronous`. Với `FULL`, giá trị mặc định mà mọi lab trong note dùng, hàm này sync journal, ghi số bản ghi (`nRec`) vào header journal, rồi sync lần nữa ([`pager.c` dòng 4401-4427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401-L4427)). Với `NORMAL`, lần sync đầu bị bỏ, vì nó chỉ chạy khi `fullSync` bật ([dòng 3669](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3669), [dòng 4401](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401)). Với `OFF`, pager bật `noSync` và bỏ cả khối sync ([dòng 3663-3666](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3663-L3666), [dòng 4344](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4344)).

Hình dưới so hai đường đó, cùng điều một connection khác thấy sau spill:

<p align="center">
  <img src="images/spill_modes.svg" alt="Rollback journal: writer lấy EXCLUSIVE lock, sync journal nếu cần, rồi ghi page bẩn vào file database, nên reader ở connection khác nhận database is locked. WAL: writer chỉ thêm một frame chưa commit vào file -wal, file database không đổi, writer không lấy thêm lock trên file database, reader vẫn đọc file database và các frame đã commit">
</p>

Chương trình dưới đây chạy một transaction chèn row 1 tới 1000, rồi row 1001 tới 6000, với `cache_size=-500` ở journal mode DELETE. Lệnh chèn đầu chưa spill. Lệnh thứ hai spill 57 lần. `strace` ghi lại mọi lần ghi, sync và lock từ lúc lấy RESERVED lock tới lần spill thứ hai, rồi các lời gọi của `COMMIT`. Dòng đầu của output in `PRAGMA synchronous` của connection, bằng 2, tức `FULL`. Dòng cuối in số page của file sau `COMMIT`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the first and a later cache spill of one rollback-journal (DELETE mode)
# transaction at the system-call level: the lock change to EXCLUSIVE, the
# journal syncs with the nRec header write between them, and the page write
# into the database file. Then shows what COMMIT does. Also prints the
# synchronous level of the connection and the page count after COMMIT.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p5c_rollback.sh
set -e
sqlite3 demo.db "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
  CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);" >/dev/null

# stdbuf -oL makes each .print line its own write(1, ...) call, so the
# MARK lines show up in the strace output at the right place.
strace -f -y -xx -e trace=write,pwrite64,fsync,fdatasync,fcntl,unlink -o trace.txt \
  stdbuf -oL sqlite3 demo.db > out.txt <<'EOF'
PRAGMA cache_size=-500;
SELECT 'PRAGMA synchronous: ' || (SELECT synchronous FROM pragma_synchronous) || ' ('
  || (SELECT compile_options FROM pragma_compile_options
      WHERE compile_options GLOB 'DEFAULT_SYNCHRONOUS=*') || ')';
BEGIN;
.stats on
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.print MARK-SPILL
WITH RECURSIVE n(i) AS (SELECT 1001 UNION ALL SELECT i+1 FROM n WHERE i<6000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.stats off
.print MARK-COMMIT
.stats on
COMMIT;
EOF

grep '^PRAGMA synchronous' out.txt
echo "== .stats: INSERT 1..1000, INSERT 1001..6000, COMMIT"
grep -E 'Page cache (writes|spills)' out.txt | paste -d ' ' - -

python3 - trace.txt "$PWD" <<'PY'
import re, sys
path, cwd = sys.argv[1], sys.argv[2]
PENDING = 0x40000000
LOCKS = {(PENDING, 1): "PENDING_BYTE", (PENDING + 1, 1): "RESERVED_BYTE",
         (PENDING + 2, 510): "SHARED_FIRST..+SHARED_SIZE",
         (PENDING, 2): "PENDING_BYTE+RESERVED_BYTE", (0, 0): "whole file"}

def hexbytes(s):
    return bytes(int(h, 16) for h in re.findall(r"\\x([0-9a-f]{2})", s))

def name(p):
    p = hexbytes(p).decode()
    return "<dir>" if p == cwd else p.rsplit("/", 1)[-1]

ev = []
for line in open(path):
    line = re.sub(r"^\d+ +", "", line.rstrip("\n"))
    m = re.match(r'write\(1<.*>, "(.*)", \d+\)', line)
    if m:
        t = hexbytes(m.group(1))
        if t.startswith(b"MARK"):
            ev.append(("MARK", t.decode().strip()))
        continue
    m = re.match(r'pwrite64\(\d+<(.*?)>, "(.*?)"(\.\.\.)?, (\d+), (\d+)\) = (\d+)', line)
    if m:
        ev.append(("pwrite64", name(m.group(1)), int(m.group(4)), int(m.group(5)),
                   hexbytes(m.group(2))))
        continue
    m = re.match(r'unlink\("(.*)"\) = 0', line)
    if m:
        ev.append(("unlink", name(m.group(1))))
        continue
    m = re.match(r'(fsync|fdatasync)\(\d+<(.*?)>\) = 0', line)
    if m:
        ev.append((m.group(1), name(m.group(2))))
        continue
    m = re.match(r'fcntl\(\d+<(.*?)>, F_SETLK, \{l_type=(\w+), l_whence=SEEK_SET, '
                 r'l_start=(\d+), l_len=(\d+)\}\) = (.*)', line)
    if m:
        ev.append(("fcntl", name(m.group(1)), m.group(2), int(m.group(3)),
                   int(m.group(4)), m.group(5)))

def show(e):
    if e[0] == "fcntl":
        _, f, t, start, ln, rc = e
        return "fcntl     %-12s F_SETLK %-7s start=0x%08x len=%-3d = %s  %s" % (
            f, t, start, ln, rc, LOCKS.get((start, ln), "?"))
    if e[0] == "pwrite64":
        _, f, ln, off, data = e
        s = "pwrite64  %-12s len=%-4d off=%d" % (f, ln, off)
        if f == "demo.db" and ln == 4096:
            s += "  pgno %d" % (off // 4096 + 1)
        if f == "demo.db-journal" and 512 <= off < 9216 and ln != 12:
            k = (off - 512) % 4104
            s += "  record %s" % {0: "pgno %d" % int.from_bytes(data, "big"),
                                  4: "page image", 4100: "checksum"}[k]
        if f == "demo.db-journal" and ln == 512:
            s += "  journal header"
        if f == "demo.db-journal" and ln == 12:
            s += "  magic %s nRec %d" % (data[:8].hex(), int.from_bytes(data[8:], "big"))
        return s
    if e[0] == "MARK":
        return "---- " + e[1]
    return "%-9s %s" % (e[0], e[1])

marks = {e[1]: i for i, e in enumerate(ev) if e[0] == "MARK"}
mark = marks["MARK-COMMIT"]
reserved = next(i for i, e in enumerate(ev) if e[0] == "fcntl" and e[2] == "F_WRLCK" and e[3] == PENDING + 1)
dbw = [i for i, e in enumerate(ev[:mark]) if e[0] == "pwrite64" and e[1] == "demo.db"]
print("== trace from the RESERVED lock to the second spill")
for i in range(reserved, dbw[1] + 1):
    print("%3d %s" % (i - reserved + 1, show(ev[i])))
mid = ev[dbw[0] + 1:mark]
print("== after the first spill, before COMMIT")
print("pwrite64 demo.db (spills): %d, pgno %d..%d" % (
    len(dbw), ev[dbw[0]][3] // 4096 + 1, ev[dbw[-1]][3] // 4096 + 1))
print("other calls:", len([e for e in mid if not (e[0] == "pwrite64" and e[1] == "demo.db")]))
print("== COMMIT")
run = []
def flush():
    if run:
        parts, a = [], 0
        for b in range(1, len(run) + 1):
            if b == len(run) or run[b] != run[b - 1] + 1:
                parts.append(str(run[a]) if a == b - 1 else "%d..%d" % (run[a], run[b - 1]))
                a = b
        print("    pwrite64  demo.db      len=4096 x %d  pgno %s" % (len(run), ", ".join(parts)))
        run.clear()
for e in ev[mark + 1:]:
    if e[0] == "pwrite64" and e[1] == "demo.db" and e[2] == 4096:
        run.append(e[3] // 4096 + 1)
        continue
    flush()
    print("    " + show(e))
flush()
PY
echo "== after COMMIT: PRAGMA page_count $(sqlite3 demo.db 'PRAGMA page_count')"
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5c_rollback.sh
# -> PRAGMA synchronous: 2 (DEFAULT_SYNCHRONOUS=2)
# -> == .stats: INSERT 1..1000, INSERT 1001..6000, COMMIT
# -> Page cache writes:                   0 Page cache spills:                   0
# -> Page cache writes:                   57 Page cache spills:                   57
# -> Page cache writes:                   108 Page cache spills:                   0
# -> == trace from the RESERVED lock to the second spill
# ->   1 fcntl     demo.db      F_SETLK F_WRLCK start=0x40000001 len=1   = 0  RESERVED_BYTE
# ->   2 pwrite64  demo.db-journal len=512  off=0  journal header
# ->   3 pwrite64  demo.db-journal len=4    off=512  record pgno 2
# ->   4 pwrite64  demo.db-journal len=4096 off=516  record page image
# ->   5 pwrite64  demo.db-journal len=4    off=4612  record checksum
# ->   6 pwrite64  demo.db-journal len=4    off=4616  record pgno 1
# ->   7 pwrite64  demo.db-journal len=4096 off=4620  record page image
# ->   8 pwrite64  demo.db-journal len=4    off=8716  record checksum
# ->   9 ---- MARK-SPILL
# ->  10 fcntl     demo.db      F_SETLK F_WRLCK start=0x40000000 len=1   = 0  PENDING_BYTE
# ->  11 fcntl     demo.db      F_SETLK F_WRLCK start=0x40000002 len=510 = 0  SHARED_FIRST..+SHARED_SIZE
# ->  12 fdatasync demo.db-journal
# ->  13 fdatasync <dir>
# ->  14 pwrite64  demo.db-journal len=12   off=0  magic d9d505f920a163d7 nRec 2
# ->  15 fdatasync demo.db-journal
# ->  16 pwrite64  demo.db-journal len=512  off=9216  journal header
# ->  17 pwrite64  demo.db      len=4096 off=8192  pgno 3
# ->  18 pwrite64  demo.db      len=4096 off=12288  pgno 4
# -> == after the first spill, before COMMIT
# -> pwrite64 demo.db (spills): 57, pgno 3..59
# -> other calls: 0
# -> == COMMIT
# ->     fdatasync demo.db-journal
# ->     pwrite64  demo.db-journal len=12   off=9216  magic d9d505f920a163d7 nRec 0
# ->     fdatasync demo.db-journal
# ->     pwrite64  demo.db      len=4096 x 108  pgno 1..2, 60..165
# ->     fdatasync demo.db
# ->     unlink    demo.db-journal
# ->     fcntl     demo.db      F_SETLK F_RDLCK start=0x40000002 len=510 = 0  SHARED_FIRST..+SHARED_SIZE
# ->     fcntl     demo.db      F_SETLK F_UNLCK start=0x40000000 len=2   = 0  PENDING_BYTE+RESERVED_BYTE
# ->     fcntl     demo.db      F_SETLK F_UNLCK start=0x00000000 len=0   = 0  whole file
# -> == after COMMIT: PRAGMA page_count 165
```

</details>

Các lock của unix VFS là lock `fcntl()` trên những byte ở offset 1 GiB của file database ([`os.h` dòng 160-166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h#L160-L166)):

<div align="center">

| Byte | Offset | Độ dài | Lock |
|:---|---:|---:|:---|
| `PENDING_BYTE` | `0x40000000` | 1 | Khoá ghi khi lên EXCLUSIVE. Reader mới khoá đọc byte này trước khi lấy SHARED |
| `RESERVED_BYTE` | `0x40000001` | 1 | Khoá ghi khi lấy RESERVED, tức khi transaction bắt đầu ghi |
| `SHARED_FIRST` | `0x40000002` | 510 | Mỗi reader khoá đọc một byte. EXCLUSIVE khoá ghi cả 510 byte |

</div>

Các lần ghi vào journal theo cấu trúc file journal. Bảng dưới chỉ gồm các trường mà trace in ra. Các trường còn lại của header và cách tính checksum nằm ở [journal.md mục 2.1](../recovery/journal/journal.md#21-cấu-trúc-file-journal).

<div align="center">

| Phần | Offset | Độ dài | Trường | Trong trace |
|:---|---:|---:|:---|:---|
| Header | 0 | 8 | Magic | `d9d505f920a163d7` ở dòng 14 |
| Header | 8 | 4 | `nRec`, số bản ghi sau header | 2 ở dòng 14 |
| Bản ghi | 0 | 4 | Số page | 2 ở dòng 3, 1 ở dòng 6 |
| Bản ghi | 4 | 4096 | Bản gốc của page | Dòng 4 và 7 |
| Bản ghi | 4100 | 4 | Checksum | Dòng 5 và 8 |

</div>

Dòng 2 ghi cả header 512 byte, nhưng lúc đó magic và `nRec` còn bằng 0 ([`pager.c` dòng 1495-1502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1502)). 12 byte ghi ở dòng 14 là offset 0 tới 11 của header: magic và `nRec`. Trace của lần spill đầu đi đúng thứ tự trong source:

1. **Lên EXCLUSIVE.** Dòng 10 và 11 khoá ghi `PENDING_BYTE` rồi cả vùng 510 byte ([`os_unix.c` dòng 1975-1979](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1979), [dòng 2055-2056](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2055-L2056)).
2. **Sync journal hai lần.** Dòng 12 sync journal. Dòng 13 sync thư mục chứa journal, một lần duy nhất vì journal vừa được tạo ([`os_unix.c` dòng 3937-3954](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3937-L3954)). Dòng 14 ghi 12 byte vào đầu journal: magic `d9d505f920a163d7` và `nRec` bằng 2, là hai bản ghi page 2 và page 1 ở dòng 3 tới 8. Dòng 15 sync journal lần nữa.
3. **Mở header journal mới.** Dòng 16 ghi một header 512 byte ở offset 9216. Đó là cuối journal, 8720, làm tròn lên bội của 512 ([`pager.c` dòng 4422-4426](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4422-L4426)). [Tài liệu atomic commit, mục 6.3](https://www.sqlite.org/atomiccommit.html#cachespill) gọi đây là *"A new journal header is appended to the end of the rollback journal (in its own sector)"*.
4. **Ghi page.** Dòng 17 ghi page 3 vào file database ở offset $2 \cdot 4096 = 8192$.

Mọi lần sync đều là `fdatasync()`, không phải `fsync()`. Bản build có `HAVE_FDATASYNC`, nên `fdatasync` không bị định nghĩa lại thành `fsync` ([`os_unix.c` dòng 3738-3740](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3738-L3740)), và nhánh Linux gọi `fdatasync()` ([dòng 3836-3837](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3836-L3837)). Từ lần spill thứ hai, mỗi spill chỉ là một `pwrite64()`: 57 lần spill là 57 lần ghi page 3 tới 59, không thêm sync hay lock nào. Lần sync đầu đã xoá `NEED_SYNC` và đưa pager sang `WRITER_DBMOD`. Ở trạng thái đó, page mới nằm ngoài file gốc không còn mang `NEED_SYNC` ([`pager.c` dòng 6145-6147](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6145-L6147)).

`COMMIT` sync journal hai lần, ghi 108 page còn bẩn theo thứ tự số page, sync file database, rồi xoá journal. Lần ghi 12 byte giữa hai lần sync vào header thứ hai, ở offset 9216, có `nRec` bằng 0. Sau lần spill đầu, transaction chỉ thêm page mới nằm ngoài file gốc, mà page như vậy không vào journal ([`pager.c` dòng 6139-6140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6139-L6140)). 57 page ghi lúc spill cộng 108 page ghi lúc commit là 165. Dòng cuối của output đọc `PRAGMA page_count` sau `COMMIT` và cũng được 165. Spill ghi page 3 tới 59, `COMMIT` ghi page 1, 2 và 60 tới 165, nên mỗi page của file được ghi đúng một lần.

Cùng transaction ở WAL mode ghi khác hẳn. Chương trình dưới đây đọc header của file `-wal` và header của từng frame, trước và sau `COMMIT`, khi connection còn mở. File `-wal` bắt đầu bằng header 32 byte, rồi tới các frame. Mỗi frame gồm 24 byte header và 4096 byte page. Bảng dưới chỉ gồm các trường mà chương trình in ra ([đặc tả, mục 4.1](https://www.sqlite.org/fileformat2.html#wal_file_format)). Các trường còn lại và cách tính checksum nằm ở [wal.md mục 2.1](../recovery/wal/wal.md#21-header-của-file-wal) và [mục 2.2](../recovery/wal/wal.md#22-frame-và-checksum).

<div align="center">

| Phần | Offset | Độ dài | Trường | Trong output |
|:---|---:|---:|:---|:---|
| Header của file | 0 | 4 | Magic | `0x377f0682` |
| Header của file | 8 | 4 | Page size | 4096 |
| Header của frame | 0 | 4 | Số page | `pgno` |
| Header của frame | 4 | 4 | Số page của database sau commit nếu là frame commit, 0 với mọi frame khác | `commit size` |
| Header của frame | 8 | 8 | Salt, phải bằng byte 16-23 của header file thì frame mới hợp lệ | `salt matches header` |

</div>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the same spilling transaction in WAL mode: each spill appends one frame
# (24-byte frame header + 4096-byte page) to demo.db-wal, writes nothing to
# demo.db, takes no lock and does no sync. Decodes the WAL frame headers before
# and after COMMIT.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p5c_wal.sh
set -e
sqlite3 demo.db "PRAGMA page_size=4096; PRAGMA journal_mode=WAL;
  CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);" >/dev/null

# Frame decoder: WAL header is 32 bytes, each frame is a 24-byte header
# (six big-endian u32: pgno, commit size, salt-1, salt-2, cksum-1, cksum-2)
# followed by the page.
cat > walframes.py <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
magic, ver, szpage = struct.unpack(">III", data[:12])
salt = data[16:24]
nframe = (len(data) - 32) // (24 + szpage)
print("  wal: %d bytes, magic 0x%08x, page size %d, %d frames" % (len(data), magic, szpage, nframe))
for i in [int(a) for a in sys.argv[2:]]:
    i = nframe if i == 0 else i
    off = 32 + (i - 1) * (24 + szpage)
    pgno, commit = struct.unpack(">II", data[off:off + 8])
    print("  frame %d at offset %d: pgno %d, commit size %d, salt matches header: %s"
          % (i, off, pgno, commit, data[off + 8:off + 16] == salt))
PY

strace -f -y -xx -e trace=write,pwrite64,fsync,fdatasync,fcntl -o trace.txt \
  stdbuf -oL sqlite3 demo.db > out.txt <<'EOF'
PRAGMA cache_size=-500;
BEGIN;
.stats on
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.print MARK-SPILL
WITH RECURSIVE n(i) AS (SELECT 1001 UNION ALL SELECT i+1 FROM n WHERE i<6000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.stats off
.print BEFORE-COMMIT
.shell python3 walframes.py demo.db-wal 1 2 0
.print MARK-COMMIT
COMMIT;
.print AFTER-COMMIT
.shell python3 walframes.py demo.db-wal 58 0
.print MARK-CLOSE
EOF

echo "== .stats: INSERT 1..1000, INSERT 1001..6000"
grep -E 'Page cache (writes|spills)' out.txt | paste -d ' ' - -
grep -v -E '^[A-Z].*: ' out.txt | grep -v MARK

python3 - trace.txt "$PWD" <<'PY'
import re, sys
path, cwd = sys.argv[1], sys.argv[2]

def hexbytes(s):
    return bytes(int(h, 16) for h in re.findall(r"\\x([0-9a-f]{2})", s))

def name(p):
    p = hexbytes(p).decode()
    return "<dir>" if p == cwd else p.rsplit("/", 1)[-1]

SHM = {120: "WAL_WRITE_LOCK", 121: "WAL_CKPT_LOCK", 122: "WAL_RECOVER_LOCK",
       123: "WAL_READ_LOCK(0)", 124: "WAL_READ_LOCK(1)", 128: "DMS"}
ev = []
for line in open(path):
    line = re.sub(r"^\d+ +", "", line.rstrip("\n"))
    m = re.match(r'write\(1<.*>, "(.*)", \d+\)', line)
    if m:
        t = hexbytes(m.group(1))
        if t.startswith(b"MARK"):
            ev.append(("MARK", t.decode().strip()))
        continue
    m = re.match(r'pwrite64\(\d+<(.*?)>, "(.*?)"(\.\.\.)?, (\d+), (\d+)\) = (\d+)', line)
    if m:
        ev.append(("pwrite64", name(m.group(1)), int(m.group(4)), int(m.group(5)),
                   hexbytes(m.group(2))))
        continue
    m = re.match(r'(fsync|fdatasync)\(\d+<(.*?)>\) = 0', line)
    if m:
        ev.append((m.group(1), name(m.group(2))))
        continue
    m = re.match(r'fcntl\(\d+<(.*?)>, F_SETLK, \{l_type=(\w+), l_whence=SEEK_SET, '
                 r'l_start=(\d+), l_len=(\d+)\}\) = (.*)', line)
    if m:
        ev.append(("fcntl", name(m.group(1)), m.group(2), int(m.group(3)),
                   int(m.group(4)), m.group(5)))

def show(e):
    if e[0] == "fcntl":
        _, f, t, start, ln, rc = e
        lab = SHM.get(start, "?") if f.endswith("-shm") else "0x%08x" % start
        return "fcntl     %-11s F_SETLK %-7s start=%-10d len=%-3d = %s  %s" % (
            f, t, start, ln, rc, lab)
    if e[0] == "pwrite64":
        _, f, ln, off, data = e
        s = "pwrite64  %-11s len=%-4d off=%d" % (f, ln, off)
        if f == "demo.db-wal" and ln == 24:
            s += "  frame %d header: pgno %d, commit size %d" % (
                (off - 32) // 4120 + 1, int.from_bytes(data[:4], "big"),
                int.from_bytes(data[4:8], "big"))
        if f == "demo.db-wal" and ln == 4096:
            s += "  frame %d page" % ((off - 32 - 24) // 4120 + 1)
        if f == "demo.db-wal" and ln == 32:
            s += "  WAL header"
        return s
    if e[0] == "MARK":
        return "---- " + e[1]
    return "%-9s %s" % (e[0], e[1])

marks = {e[1]: i for i, e in enumerate(ev) if e[0] == "MARK"}
mc, mx = marks["MARK-COMMIT"], marks["MARK-CLOSE"]
walw = [i for i, e in enumerate(ev[:mc]) if e[0] == "pwrite64" and e[1] == "demo.db-wal"]
fw = [i for i in walw if ev[i][2] in (24, 4096)]
wlock = max(i for i, e in enumerate(ev[:walw[0]]) if e[0] == "fcntl" and e[3] == 120 and e[2] == "F_WRLCK")
print("== trace from the WAL write lock to the second spill")
for i in range(wlock, fw[3] + 1):
    print("%3d %s" % (i - wlock + 1, show(ev[i])))
mid = ev[fw[0]:mc]
frames = [e for e in mid if e[0] == "pwrite64" and e[1] == "demo.db-wal"]
print("== from the first frame header to COMMIT")
print("pwrite64 demo.db-wal: %d (len 24: %d, len 4096: %d)" % (
    len(frames), sum(e[2] == 24 for e in frames), sum(e[2] == 4096 for e in frames)))
print("pwrite64 demo.db: %d, fcntl: %d, fsync/fdatasync: %d" % (
    sum(e[0] == "pwrite64" and e[1] == "demo.db" for e in mid),
    sum(e[0] == "fcntl" for e in mid), sum(e[0] in ("fsync", "fdatasync") for e in mid)))
print("== COMMIT")
com = ev[mc + 1:mx]
fr = [e for e in com if e[0] == "pwrite64" and e[1] == "demo.db-wal"]
print("    pwrite64  demo.db-wal frames %d..%d (%d calls, len 24/4096)" % (
    (fr[0][3] - 32) // 4120 + 1, (fr[-1][3] - 32) // 4120 + 1, len(fr)))
for e in com:
    if not (e[0] == "pwrite64" and e[1] == "demo.db-wal"):
        print("    " + show(e))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5c_wal.sh
# -> == .stats: INSERT 1..1000, INSERT 1001..6000
# -> Page cache writes:                   0 Page cache spills:                   0
# -> Page cache writes:                   57 Page cache spills:                   57
# -> BEFORE-COMMIT
# ->   wal: 234872 bytes, magic 0x377f0682, page size 4096, 57 frames
# ->   frame 1 at offset 32: pgno 3, commit size 0, salt matches header: True
# ->   frame 2 at offset 4152: pgno 4, commit size 0, salt matches header: True
# ->   frame 57 at offset 230752: pgno 59, commit size 0, salt matches header: True
# -> AFTER-COMMIT
# ->   wal: 679832 bytes, magic 0x377f0682, page size 4096, 165 frames
# ->   frame 58 at offset 234872: pgno 1, commit size 0, salt matches header: True
# ->   frame 165 at offset 675712: pgno 165, commit size 165, salt matches header: True
# -> == trace from the WAL write lock to the second spill
# ->   1 fcntl     demo.db-shm F_SETLK F_WRLCK start=120        len=1   = 0  WAL_WRITE_LOCK
# ->   2 ---- MARK-SPILL
# ->   3 fcntl     demo.db-shm F_SETLK F_UNLCK start=123        len=1   = 0  WAL_READ_LOCK(0)
# ->   4 fcntl     demo.db-shm F_SETLK F_WRLCK start=124        len=1   = 0  WAL_READ_LOCK(1)
# ->   5 fcntl     demo.db-shm F_SETLK F_UNLCK start=124        len=1   = 0  WAL_READ_LOCK(1)
# ->   6 fcntl     demo.db-shm F_SETLK F_RDLCK start=124        len=1   = 0  WAL_READ_LOCK(1)
# ->   7 pwrite64  demo.db-wal len=32   off=0  WAL header
# ->   8 fdatasync demo.db-wal
# ->   9 fdatasync <dir>
# ->  10 pwrite64  demo.db-wal len=24   off=32  frame 1 header: pgno 3, commit size 0
# ->  11 pwrite64  demo.db-wal len=4096 off=56  frame 1 page
# ->  12 pwrite64  demo.db-wal len=24   off=4152  frame 2 header: pgno 4, commit size 0
# ->  13 pwrite64  demo.db-wal len=4096 off=4176  frame 2 page
# -> == from the first frame header to COMMIT
# -> pwrite64 demo.db-wal: 114 (len 24: 57, len 4096: 57)
# -> pwrite64 demo.db: 0, fcntl: 0, fsync/fdatasync: 0
# -> == COMMIT
# ->     pwrite64  demo.db-wal frames 58..165 (216 calls, len 24/4096)
# ->     fdatasync demo.db-wal
# ->     fcntl     demo.db-shm F_SETLK F_UNLCK start=120        len=1   = 0  WAL_WRITE_LOCK
# ->     fcntl     demo.db-shm F_SETLK F_UNLCK start=124        len=1   = 0  WAL_READ_LOCK(1)
```

</details>

Trước `COMMIT`, file `-wal` dài $32 + 57 \cdot (24 + 4096) = 234872$ byte: header 32 byte và 57 frame. Đó là 57 page bị spill, page 3 tới 59, cùng các page mà rollback mode ghi vào file database. Mọi frame có commit size bằng 0. Từ frame đầu tới `COMMIT`, writer gọi 114 lần `pwrite64()` vào `-wal` và không gọi lần nào vào file database, không lock, không sync. Frame cuối sau `COMMIT` là page 165 với commit size 165.

Frame đầu tiên của một WAL rỗng có ba việc chỉ làm một lần. Writer dời read lock của nó từ slot 0 sang slot 1 trong file `-shm`, ghi header 32 byte của WAL, rồi sync file WAL và thư mục. Các việc này không chạm file database và không chặn reader.

Điều connection khác thấy khác nhau ở hai mode. Chương trình dưới đây chạy một reader ở process khác qua lệnh `.shell` của CLI, ở ba thời điểm: trước lần spill đầu, sau khi đã spill, và sau `COMMIT`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Runs a reader in another process at three moments of a spilling transaction
# (before the first spill, after spills started, after COMMIT), once in DELETE
# (rollback journal) mode and once in WAL mode. The reader's failed lock calls
# are captured with strace.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p5c_reader.sh
set -e
cat > reader.sh <<'EOF'
out=$(strace -o reader.trace -e trace=fcntl sqlite3 "$1" "SELECT count(*) FROM t" 2>&1)
rc=$?
echo "  reader: $out | exit status $rc"
grep -- '= -1' reader.trace | sed 's/^/  reader failed: /' || true
EOF

for mode in delete wal; do
  sqlite3 $mode.db "PRAGMA page_size=4096; PRAGMA journal_mode=$mode;
    CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);" >/dev/null
  echo "== journal_mode=$mode"
  # Keep the reader lines and the spill counter of .stats, drop other stats.
  stdbuf -oL sqlite3 $mode.db <<EOF | awk '!/^[A-Z][A-Za-z ()\/]+: / || /spills:/'
PRAGMA cache_size=-500;
BEGIN;
.print INSERT 1..1000
.stats on
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.stats off
.shell bash reader.sh $mode.db
.print INSERT 1001..6000
.stats on
WITH RECURSIVE n(i) AS (SELECT 1001 UNION ALL SELECT i+1 FROM n WHERE i<6000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;
.stats off
.shell bash reader.sh $mode.db
COMMIT;
.print COMMIT done
.shell bash reader.sh $mode.db
EOF
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5c_reader.sh
# -> == journal_mode=delete
# -> INSERT 1..1000
# -> Page cache spills:                   0
# ->   reader: 0 | exit status 0
# -> INSERT 1001..6000
# -> Page cache spills:                   57
# ->   reader: Parse error in 2nd command line argument: database is locked (5) | exit status 1
# ->   reader failed: fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable)
# ->   reader failed: fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable)
# -> COMMIT done
# ->   reader: 6000 | exit status 0
# -> == journal_mode=wal
# -> INSERT 1..1000
# -> Page cache spills:                   0
# ->   reader: 0 | exit status 0
# -> INSERT 1001..6000
# -> Page cache spills:                   57
# ->   reader: 0 | exit status 0
# -> COMMIT done
# ->   reader: 6000 | exit status 0
```

</details>

Ở journal mode DELETE, reader thứ hai thất bại với `database is locked (5)`, tức `SQLITE_BUSY`. Để lấy SHARED lock, reader khoá đọc `PENDING_BYTE` trước, ở offset 1073741824, tức `0x40000000`. Writer đang giữ khoá ghi trên byte đó từ lần spill đầu, nên `fcntl()` trả `EAGAIN` ([`os_unix.c` dòng 1975-1979](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1979)). Có hai dòng lỗi vì CLI 3.53.4 mở file hai lần (mục 2.1). Ở WAL mode, reader đọc được 0 row cả sau khi writer đã spill. Nó chỉ đọc các frame tới `mxFrame` của header wal-index, và writer chỉ ghi header đó lúc commit ([`wal.c` dòng 4252-4260](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4252-L4260)).

> Ở rollback journal mode, từ lần spill đầu tới khi transaction kết thúc, không connection nào khác đọc được database. [Tài liệu locking, mục 5.0](https://www.sqlite.org/lockingv3.html#writing) viết: *"no other processes are able to access the database from the time the memory cache first spills to disk until the transaction commits"*.

### 5.4. Cái giá của spill

Spill tốn ba thứ: số lần ghi page, số lần sync, và việc khoá database ở mục 5.3. Chương trình dưới đây đo hai thứ đầu cùng bộ nhớ của cache, trên năm transaction ở journal mode DELETE. Transaction tuần tự chèn 100000 row 100 byte vào bảng rỗng. Transaction ngẫu nhiên chèn 100000 khoá 32 byte vào một index đã có 100000 khoá. Mọi khoá lấy từ `sha3()`, nên mỗi lần chạy cho cùng số liệu. Số page trong cache trước `COMMIT` được tính từ phần tăng của `Pager Heap Usage` trong `.stats`, tức `CACHE_USED`, chia cho 4352 byte mỗi page theo công thức của pager (mục 3.2). Output gọi phần tăng đó là `heap growth`, và cộng thêm page 1 đã nằm trong cache từ trước.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Cost of cache spill in one rollback-journal (DELETE mode) transaction:
# spills, page writes, page cache memory before COMMIT and sync calls, for
# sequential rowid inserts and for random keys into an index.
# The cache size before COMMIT is printed in pages: the growth of Pager Heap
# Usage since PRAGMA cache_size (which loads the schema, 1 page in the cache)
# divided by 4352 bytes per page (perPageSize, see p5c_memused.c), plus 1.
# The heap bytes themselves depend on the length of the database path.
# Run with PATH set to the SQLite build, in an empty directory:
#   bash p5c_cost.sh
set -e
SEQ="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO t SELECT i, zeroblob(100) FROM n;"
PRE="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO k SELECT sha3(i,256) FROM n;"
RND="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO k SELECT sha3(i+100000,256) FROM n;"

# run_case <db> <kind seq|rnd> <cache_size> <extra pragma>
run_case() {
  local db=$1 kind=$2 cache=$3 extra=$4 sql
  if [ $kind = seq ]; then
    sqlite3 $db "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
      CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);" >/dev/null
    sql=$SEQ
  else
    sqlite3 $db "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
      CREATE TABLE k(x BLOB); CREATE INDEX kx ON k(x); $PRE" >/dev/null
    sql=$RND
  fi
  sqlite3 $db "SELECT 'before', page_count FROM pragma_page_count" > $db.out
  # stdbuf -oL makes each .print line its own write(1, ...) call, so the
  # MARK lines split the strace output into BEGIN..COMMIT and COMMIT..END.
  strace -f -y -xx -e trace=write,pwrite64,fsync,fdatasync -o $db.trace \
    stdbuf -oL sqlite3 $db >> $db.out <<EOF
.stats on
PRAGMA cache_size=$cache;
.stats off
$extra
.print MARK-BEGIN
BEGIN;
.stats on
$sql
.stats off
.print MARK-COMMIT
.stats on
COMMIT;
.stats off
.print MARK-END
SELECT 'pages', page_count FROM pragma_page_count;
EOF
  python3 - $db "$PWD" "$kind cache_size=$cache${extra:+ $extra}" <<'PY'
import collections, re, sys
db, cwd, label = sys.argv[1], sys.argv[2], sys.argv[3]

def hexbytes(s):
    return bytes(int(h, 16) for h in re.findall(r"\\x([0-9a-f]{2})", s))

def name(p):
    p = hexbytes(p).decode()
    return "<dir>" if p == cwd else p.rsplit("/", 1)[-1].replace(db, "db")

ev = []
for line in open(db + ".trace"):
    line = re.sub(r"^\d+ +", "", line)
    m = re.match(r'write\(1<.*>, "(.*)", \d+\)', line)
    if m:
        t = hexbytes(m.group(1))
        if t.startswith(b"MARK"):
            ev.append(("MARK", t.decode().strip()))
        continue
    m = re.match(r'pwrite64\(\d+<(.*?)>, ".*?"(\.\.\.)?, (\d+), (\d+)\)', line)
    if m:
        ev.append(("pwrite64", name(m.group(1)), int(m.group(3)), int(m.group(4))))
        continue
    m = re.match(r'(fsync|fdatasync)\(\d+<(.*?)>\) = 0', line)
    if m:
        ev.append((m.group(1), name(m.group(2))))

marks = {e[1]: i for i, e in enumerate(ev) if e[0] == "MARK"}
b, c, e = marks["MARK-BEGIN"], marks["MARK-COMMIT"], marks["MARK-END"]
pre, com = ev[b:c], ev[c:e]

def syncs(l):
    n = {}
    for x in l:
        if x[0] in ("fsync", "fdatasync"):
            k = "%s %s" % x
            n[k] = n.get(k, 0) + 1
    return sum(n.values()), ", ".join("%s x%d" % kv for kv in n.items())

dbw = lambda l: [x[3] // 4096 + 1 for x in l if x[0] == "pwrite64" and x[1] == "db"]
stats, pages = {}, {}
for line in open(db + ".out"):
    m = re.match(r"(Pager Heap Usage|Page cache writes|Page cache spills): +(\d+)", line)
    if m:
        stats.setdefault(m.group(1), []).append(int(m.group(2)))
    m = re.match(r"(before|pages)\|(\d+)", line)
    if m:
        pages[m.group(1)] = int(m.group(2))
# .stats blocks: [0] PRAGMA cache_size, [1] INSERT, [2] COMMIT
sp, wr, heap = stats["Page cache spills"], stats["Page cache writes"], stats["Pager Heap Usage"]
grow = heap[1] - heap[0]
print("== %s" % label)
print("  .stats: spills %d, writes %d + %d (COMMIT) = %d" % (
    sp[1], wr[1], wr[2], wr[1] + wr[2]))
print("  cache before COMMIT: heap growth %d = 4352*%d + %d -> %d pages" % (
    grow, grow // 4352, grow % 4352, grow // 4352 + 1))
w = collections.Counter(dbw(pre + com))
again = sorted(x for x in w if w[x] > 1)
print("  db file: %d -> %d pages; pwrite64 to db %d + %d (COMMIT), distinct pgno %d" % (
    pages["before"], pages["pages"], len(dbw(pre)), len(dbw(com)), len(w)))
print("  pages written more than once: %d, extra writes %d%s" % (
    len(again), sum(w.values()) - len(w),
    " (pgno %s)" % ", ".join("%d x%d" % (x, w[x]) for x in again) if 0 < len(again) <= 5 else ""))
open(db + ".again", "w").write(",".join(map(str, again)))
n_pre, s_pre = syncs(pre)
n_com, s_com = syncs(com)
print("  syncs %d: before COMMIT %d (%s), nRec writes %d" % (
    n_pre + n_com, n_pre, s_pre or "none",
    sum(x[0] == "pwrite64" and x[1] == "db-journal" and x[2] == 12 for x in pre)))
print("           at COMMIT %d (%s)" % (n_com, s_com))
PY
}

run_case c1.db seq -500 ""
# B-tree role of each c1.db page in the list run_case wrote to c1.db.again.
echo "  dbstat of c1.db, pages written more than once:"
sqlite3 -header c1.db "SELECT pageno, name, pagetype, path FROM dbstat
  WHERE pageno IN ($(cat c1.db.again)) ORDER BY pageno" | sed 's/^/    /'
run_case c2.db seq -500 "PRAGMA cache_spill=OFF;"
run_case c3.db seq -32000 ""
run_case c4.db rnd -500 ""
run_case c5.db rnd -32000 ""
```

</details>

<details>
<summary>Output</summary>

```bash
bash p5c_cost.sh
# -> == seq cache_size=-500
# ->   .stats: spills 2614, writes 2614 + 110 (COMMIT) = 2724
# ->   cache before COMMIT: heap growth 513536 = 4352*118 + 0 -> 119 pages
# ->   db file: 2 -> 2712 pages; pwrite64 to db 2614 + 110 (COMMIT), distinct pgno 2712
# ->   pages written more than once: 5, extra writes 12 (pgno 508 x5, 509 x4, 964 x3, 1419 x3, 1818 x2)
# ->   syncs 6: before COMMIT 3 (fdatasync db-journal x2, fdatasync <dir> x1), nRec writes 1
# ->            at COMMIT 3 (fdatasync db-journal x2, fdatasync db x1)
# ->   dbstat of c1.db, pages written more than once:
# ->     pageno|name|pagetype|path
# ->     508|t|internal|/000/
# ->     509|t|internal|/001/
# ->     964|t|internal|/002/
# ->     1419|t|internal|/003/
# ->     1818|t|internal|/004/
# -> == seq cache_size=-500 PRAGMA cache_spill=OFF;
# ->   .stats: spills 0, writes 0 + 2712 (COMMIT) = 2712
# ->   cache before COMMIT: heap growth 11798272 = 4352*2711 + 0 -> 2712 pages
# ->   db file: 2 -> 2712 pages; pwrite64 to db 0 + 2712 (COMMIT), distinct pgno 2712
# ->   pages written more than once: 0, extra writes 0
# ->   syncs 4: before COMMIT 0 (none), nRec writes 0
# ->            at COMMIT 4 (fdatasync db-journal x2, fdatasync <dir> x1, fdatasync db x1)
# -> == seq cache_size=-32000
# ->   .stats: spills 0, writes 0 + 2712 (COMMIT) = 2712
# ->   cache before COMMIT: heap growth 11798272 = 4352*2711 + 0 -> 2712 pages
# ->   db file: 2 -> 2712 pages; pwrite64 to db 0 + 2712 (COMMIT), distinct pgno 2712
# ->   pages written more than once: 0, extra writes 0
# ->   syncs 4: before COMMIT 0 (none), nRec writes 0
# ->            at COMMIT 4 (fdatasync db-journal x2, fdatasync <dir> x1, fdatasync db x1)
# -> == rnd cache_size=-500
# ->   .stats: spills 118670, writes 118670 + 108 (COMMIT) = 118778
# ->   cache before COMMIT: heap growth 513536 = 4352*118 + 0 -> 119 pages
# ->   db file: 2097 -> 4203 pages; pwrite64 to db 118670 + 108 (COMMIT), distinct pgno 3226
# ->   pages written more than once: 2210, extra writes 115552
# ->   syncs 26: before COMMIT 23 (fdatasync db-journal x22, fdatasync <dir> x1), nRec writes 11
# ->            at COMMIT 3 (fdatasync db-journal x2, fdatasync db x1)
# -> == rnd cache_size=-32000
# ->   .stats: spills 0, writes 0 + 3226 (COMMIT) = 3226
# ->   cache before COMMIT: heap growth 14035200 = 4352*3225 + 0 -> 3226 pages
# ->   db file: 2097 -> 4203 pages; pwrite64 to db 0 + 3226 (COMMIT), distinct pgno 3226
# ->   pages written more than once: 0, extra writes 0
# ->   syncs 4: before COMMIT 0 (none), nRec writes 0
# ->            at COMMIT 4 (fdatasync db-journal x2, fdatasync <dir> x1, fdatasync db x1)
```

</details>

Chương trình C dưới đây đọc thẳng số page và số page bẩn trong cache ngay trước `COMMIT` của cùng năm transaction, và kiểm công thức `CACHE_USED` (mục 3.2):

<details>
<summary>Code</summary>

```c
// Reads the page cache right before COMMIT for the five transactions of
// p5c_cost.sh (same SQL, same file names c1.db..c5.db) and checks Pager Heap
// Usage (SQLITE_DBSTATUS_CACHE_USED) against the formula of
// sqlite3PagerMemUsed(): perPageSize * pages + Pager allocation + one page.
// The Pager allocation holds the database path, so only CACHE_USED minus that
// fixed part is printed; it does not depend on the directory.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c,
// sqlite3.h, sqlite3ext.h) and ext/misc/shathree.c (for sha3()):
//   gcc -O2 -Wall p5c_memused.c -lm -o p5c_memused && ./p5c_memused
#include "sqlite3.c"
#include "shathree.c"

#define N100K "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000) "

static void exec(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static void run(const char *file, int rnd, const char *pragmas) {
  sqlite3 *db;
  sqlite3_open(file, &db);
  sqlite3_shathree_init(db, 0, 0);
  exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;");
  if (rnd)
    exec(db, "CREATE TABLE k(x BLOB); CREATE INDEX kx ON k(x);"
             N100K "INSERT INTO k SELECT sha3(i,256) FROM n;");
  else
    exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB);");
  sqlite3_close(db);

  // A new connection, as in p5c_cost.sh where the transaction runs in a new process.
  sqlite3_open(file, &db);
  sqlite3_shathree_init(db, 0, 0);
  exec(db, pragmas);
  int pages0 = sqlite3PcachePagecount(sqlite3BtreePager(db->aDb[0].pBt)->pPCache);
  exec(db, "BEGIN;");
  exec(db, rnd ? N100K "INSERT INTO k SELECT sha3(i+100000,256) FROM n;"
               : N100K "INSERT INTO t SELECT i, zeroblob(100) FROM n;");

  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  PCache1 *c1 = (PCache1 *)p->pPCache->pCache;
  if (p->nExtra != ROUND8(sizeof(MemPage))) printf("unexpected nExtra %d\n", p->nExtra);
  int per = p->pageSize + p->nExtra + (int)(sizeof(PgHdr) + 5 * sizeof(void *));
  int pages = sqlite3PcachePagecount(p->pPCache);
  int fixed = sqlite3MallocSize(p) + p->pageSize;
  int used, hi, dirty = 0;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_USED, &used, &hi, 0);
  for (PgHdr *pg = p->pPCache->pDirty; pg; pg = pg->pDirtyNext) dirty++;
  printf("%s: after PRAGMA %d page, nMax %4u, pages %4d, dirty %4d, "
         "CACHE_USED - fixed = %8d = %d*%d: %s\n", file, pages0, c1->nMax, pages, dirty,
         used - fixed, per, pages, used - fixed == per * pages ? "match" : "MISMATCH");
  exec(db, "COMMIT;");
  sqlite3_close(db);
}

int main(void) {
  printf("perPageSize = 4096 + nExtra %d (ROUND8(sizeof(MemPage))) + sizeof(PgHdr) %d"
         " + 5*sizeof(void*) %d\n", (int)ROUND8(sizeof(MemPage)), (int)sizeof(PgHdr),
         (int)(5 * sizeof(void *)));
  run("c1.db", 0, "PRAGMA cache_size=-500;");
  run("c2.db", 0, "PRAGMA cache_size=-500; PRAGMA cache_spill=OFF;");
  run("c3.db", 0, "PRAGMA cache_size=-32000;");
  run("c4.db", 1, "PRAGMA cache_size=-500;");
  run("c5.db", 1, "PRAGMA cache_size=-32000;");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p5c_memused.c -lm -o p5c_memused && ./p5c_memused
# -> perPageSize = 4096 + nExtra 136 (ROUND8(sizeof(MemPage))) + sizeof(PgHdr) 80 + 5*sizeof(void*) 40
# -> c1.db: after PRAGMA 1 page, nMax  120, pages  119, dirty  110, CACHE_USED - fixed =   517888 = 4352*119: match
# -> c2.db: after PRAGMA 1 page, nMax  120, pages 2712, dirty 2712, CACHE_USED - fixed = 11802624 = 4352*2712: match
# -> c3.db: after PRAGMA 1 page, nMax 7742, pages 2712, dirty 2712, CACHE_USED - fixed = 11802624 = 4352*2712: match
# -> c4.db: after PRAGMA 1 page, nMax  120, pages  119, dirty  108, CACHE_USED - fixed =   517888 = 4352*119: match
# -> c5.db: after PRAGMA 1 page, nMax 7742, pages 3226, dirty 3226, CACHE_USED - fixed = 14039552 = 4352*3226: match
```

</details>

Năm transaction xếp lại như sau:

<div align="center">

| Trường hợp | Spill | Page ghi | Page trong cache trước `COMMIT` | Lần sync |
|:---|---:|---:|---:|---:|
| Tuần tự, `cache_size=-500` | 2614 | 2724 | 119 | 6 |
| Tuần tự, `cache_size=-500`, `cache_spill=OFF` | 0 | 2712 | 2712 | 4 |
| Tuần tự, `cache_size=-32000` | 0 | 2712 | 2712 | 4 |
| Ngẫu nhiên, `cache_size=-500` | 118670 | 118778 | 119 | 26 |
| Ngẫu nhiên, `cache_size=-32000` | 0 | 3226 | 3226 | 4 |

</div>

Mỗi cột theo đúng một quy tắc. Số lần sync tính cho `synchronous=FULL` (mục 5.3):

- **Page ghi bằng số spill cộng số page bẩn lúc commit.** Mỗi spill ghi đúng một page ([`pager.c` dòng 4690](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4690), [dòng 4716](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4716)). `COMMIT` ghi mọi page còn bẩn: $2614 + 110 = 2724$ và $118670 + 108 = 118778$.
- **Bộ nhớ giữ ở giới hạn khi có spill.** Với `cache_size=-500`, `nMax` là 120, và cache giữ 119 page, tức $4352 \cdot 119 = 517888$ byte theo `CACHE_USED`. Không có spill, cache phình theo số page bẩn: 2712 page, $4352 \cdot 2712 = 11802624$ byte, khoảng 11.3 MiB, gấp 23 lần giới hạn 512000 byte.
- **Lần sync: 4 lúc commit nếu chưa spill.** `COMMIT` sync journal hai lần, sync thư mục một lần vì journal mới tạo, và sync file database một lần. Nếu đã spill, thư mục đã được sync ở lần spill đầu, nên `COMMIT` chỉ còn 3 lần.
- **Mỗi `syncJournal()` giữa transaction thêm 2 lần sync.** Trường `nRec writes` trong output đếm số lần như vậy. Transaction tuần tự có 1 lần, ở lần spill đầu: $3 + 3 = 6$. Transaction ngẫu nhiên có 11 lần: $1 + 2 \cdot 11 + 3 = 26$.

Hai trường hợp spill cho số lần ghi rất khác nhau. Với chèn tuần tự, page lá đầy không bao giờ bị sửa lại, nên ghi nó lúc spill hay lúc commit cũng chỉ một lần. 12 lần ghi thừa rơi vào 5 page: 508, 509, 964, 1419 và 1818. `dbstat` ở cuối ca đầu cho thấy cả năm là page nhánh (`internal`) của bảng `t`, ở path `/000/` tới `/004/`, tức năm page con đầu tiên của page gốc. Page nhánh bị spill, rồi lại bẩn khi có page lá mới bên dưới nó. Với khoá ngẫu nhiên, 2210 page bị ghi hơn một lần, trung bình $118778 / 3226 = 36.8$ lần mỗi page. Cache chỉ giữ 119 trong khoảng 3226 page bẩn, nên một page lá thường bị spill trước lần chèn kế tiếp vào nó (mục 6). Dù vậy chỉ 11 trong 118670 lần spill phải sync journal, nhờ vòng 1 ở mục 5.2.

Có ba cách tránh spill cho một transaction lớn:

- **Tăng `cache_size`** của connection đó cho đủ chứa page bẩn của transaction. Cache chỉ cấp bộ nhớ khi cần (mục 3.2), nên giới hạn lớn không tốn gì khi không dùng tới.
- **Đặt `PRAGMA cache_spill=OFF`.** Không còn EXCLUSIVE lock giữa transaction, nhưng cache mất giới hạn bộ nhớ, như dòng thứ hai của bảng. Heap có giới hạn thì transaction có thể thất bại với `SQLITE_NOMEM` (mục 4.6).
- **Dùng WAL.** Spill vẫn xảy ra và vẫn ghi page, nhưng vào file `-wal`, không lock database và không chặn reader (mục 5.3).

## 6. Chèn ngẫu nhiên với cache nhỏ

Spill chỉ đắt khi page bị ghi ra rồi lại bị sửa tiếp. Đó đúng là trường hợp chèn khoá ngẫu nhiên vào một index lớn hơn cache. Mục này dùng lại workload của [btree.md](../btree/btree.md) mục 7.5: bảng `k(id INTEGER PRIMARY KEY, h BLOB)` có index `k_h` trên `h`, và một lệnh chèn 1 triệu row `(i, sha3(i,256))` vào file mới, ở journal mode DELETE. Khoá `sha3()` rơi ngẫu nhiên trong index nhưng giống nhau ở mọi lần chạy, nên mọi bộ đếm lặp lại đúng từng số.

Chương trình dưới đây chạy lệnh đó với cache mặc định và với cache 256 MiB, mỗi cỡ hai lần. Nó in bộ đếm của `.stats`, số lời gọi `pread64()` và `pwrite64()` tới file database lấy từ `strace`, và hình dạng file cuối cùng lấy từ `dbstat`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Random inserts into an index larger than the page cache: page cache
# counters of one INSERT of 1000000 rows (i, sha3(i,256)) into
# k(id INTEGER PRIMARY KEY, h BLOB) with index k_h on h (the workload of
# btree.md 7.5), once with the default cache_size -2000 and once with a
# cache that holds the whole file (-262144). Each case runs twice in a new
# file to show that the counters repeat exactly.
# Run with PATH set to the SQLite build (CLI with dbstat):
#   bash p6_counters.sh
set -e
export LC_ALL=C
n=1000000
schema="PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB); CREATE INDEX k_h ON k(h);"
load="WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<$n)
INSERT INTO k SELECT i, sha3(i,256) FROM s;"

one_run() {
  local cache=$1 r=$2 db=c${1#-}_$2.db
  sqlite3 "$db" "$schema" > /dev/null
  local before_pages before_size spill_pages
  before_pages=$(sqlite3 "$db" "PRAGMA page_count")
  before_size=$(stat -c %s "$db")
  spill_pages=$(sqlite3 "$db" "PRAGMA cache_size=$cache;" "PRAGMA cache_spill")
  # The INSERT is the only statement of this process with .stats on; it runs
  # in autocommit mode, so its COMMIT happens inside the same statement.
  strace -f -y -s 0 -o trace.txt -e trace=openat,close,pwrite64,pread64,fsync,fdatasync \
    sqlite3 "$db" "PRAGMA cache_size=$cache;" ".stats on" "$load" > stats.txt
  awk -F: '/^Page cache (hits|misses|writes|spills)/ {
      sub(/^Page cache /, "", $1); gsub(/ /, "", $2); out = out sep $1 "=" $2; sep = " " }
    END { print out }' stats.txt > line_stats.txt
  # strace -y prints fds as 3</path/name>; keep the base name only. The CLI
  # first checks the file with a short read-only connection (isDatabaseFile);
  # its fd is tracked from openat(..., O_RDONLY...) to its close().
  awk -v db="$db" '
    /^[0-9]+ +openat\(/ && $0 ~ ("/" db "\", O_RDONLY") {
      probe = $NF; sub(/<.*/, "", probe); next }
    /^[0-9]+ +close\(/ { fd = $2; sub(/^close\(/, "", fd); sub(/<.*/, "", fd)
      if (fd == probe) probe = -1; next }
    /^[0-9]+ +(pwrite64|pread64|fsync|fdatasync)\(/ {
      call = $2; sub(/\(.*/, "", call)
      fd = $2; sub(/^[a-z0-9]+\(/, "", fd); sub(/<.*/, "", fd)
      f = $0; sub(/^[^<]*</, "", f); sub(/>.*/, "", f); sub(/.*\//, "", f)
      res = $NF
      if (f == db && fd == probe) { if (call == "pread64" && res == 4096) np++; next }
      if (f == db) {
        if (call == "pwrite64") { nw++; bw += res }
        else if (call == "pread64") { if (res == 4096) nr++; else nh++ }
        else dbsync++
      } else if (f == db "-journal") {
        if (call == "fsync" || call == "fdatasync") {
          js++; pos[js] = nw + 0
        }
      } else if (call == "fsync" || call == "fdatasync") other++
    }
    END {
      printf "db_pwrite=%d db_bytes_written=%.0f db_pread_4096=%d db_pread_other=%d db_syncs=%d dir_syncs=%d cli_probe_pread_4096=%d\n",
        nw, bw, nr, nh, dbsync, other, np
      s = ""
      for (i = 1; i <= js; i++) s = s (i > 1 ? "," : "") pos[i]
      printf "journal_syncs=%d at_db_pwrite_count=%s commit_writes_after_last_journal_sync=%d\n",
        js, s, nw - pos[js]
    }' trace.txt > line_io.txt
  local size
  size=$(stat -c %s "$db")
  sqlite3 "$db" "SELECT 'page_count=' || (SELECT page_count FROM pragma_page_count)
    || ' file_size=$size' || ' = ' || ($size / 4096) || ' pages' ||
    (SELECT group_concat(' ' || name || ':pages=' || n || ',leaf=' || nl, '') FROM
      (SELECT name, count(*) AS n, sum(pagetype = 'leaf') AS nl
       FROM dbstat GROUP BY name ORDER BY name));" > line_shape.txt
  echo "-- cache_size $cache run $r (cache_spill -> $spill_pages pages; before INSERT: $before_pages pages, $before_size bytes)"
  cat line_stats.txt line_io.txt line_shape.txt
  awk -v b="$(awk '{ split($2, a, "="); print a[2] }' line_io.txt)" -v s="$size" \
    'BEGIN { printf "bytes written / file size = %.0f / %.0f = %.2f\n", b, s, b / s }'
  cat line_stats.txt line_io.txt line_shape.txt > "fp_${cache#-}_$r.txt"
  rm -f "$db" trace.txt stats.txt line_stats.txt line_io.txt line_shape.txt
}

for cache in -2000 -262144; do
  one_run "$cache" 1
  one_run "$cache" 2
  if cmp -s "fp_${cache#-}_1.txt" "fp_${cache#-}_2.txt"; then same=yes; else same=no; fi
  echo "cache_size $cache: run 1 and run 2 identical: $same"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash p6_counters.sh
# -> -- cache_size -2000 run 1 (cache_spill -> 483 pages; before INSERT: 3 pages, 12288 bytes)
# -> hits=3460816 misses=1125980 writes=1043880 spills=1043447
# -> db_pwrite=1043880 db_bytes_written=4275732480 db_pread_4096=1125980 db_pread_other=2 db_syncs=1 dir_syncs=1 cli_probe_pread_4096=1
# -> journal_syncs=4 at_db_pwrite_count=0,0,1043447,1043447 commit_writes_after_last_journal_sync=433
# -> page_count=21370 file_size=87531520 = 21370 pages k:pages=10123,leaf=10097 k_h:pages=11246,leaf=11110 sqlite_schema:pages=1,leaf=1
# -> bytes written / file size = 4275732480 / 87531520 = 48.85
# -> -- cache_size -2000 run 2 (cache_spill -> 483 pages; before INSERT: 3 pages, 12288 bytes)
# -> hits=3460816 misses=1125980 writes=1043880 spills=1043447
# -> db_pwrite=1043880 db_bytes_written=4275732480 db_pread_4096=1125980 db_pread_other=2 db_syncs=1 dir_syncs=1 cli_probe_pread_4096=1
# -> journal_syncs=4 at_db_pwrite_count=0,0,1043447,1043447 commit_writes_after_last_journal_sync=433
# -> page_count=21370 file_size=87531520 = 21370 pages k:pages=10123,leaf=10097 k_h:pages=11246,leaf=11110 sqlite_schema:pages=1,leaf=1
# -> bytes written / file size = 4275732480 / 87531520 = 48.85
# -> cache_size -2000: run 1 and run 2 identical: yes
# -> -- cache_size -262144 run 1 (cache_spill -> 63429 pages; before INSERT: 3 pages, 12288 bytes)
# -> hits=4586793 misses=3 writes=21370 spills=0
# -> db_pwrite=21370 db_bytes_written=87531520 db_pread_4096=3 db_pread_other=2 db_syncs=1 dir_syncs=1 cli_probe_pread_4096=1
# -> journal_syncs=2 at_db_pwrite_count=0,0 commit_writes_after_last_journal_sync=21370
# -> page_count=21370 file_size=87531520 = 21370 pages k:pages=10123,leaf=10097 k_h:pages=11246,leaf=11110 sqlite_schema:pages=1,leaf=1
# -> bytes written / file size = 87531520 / 87531520 = 1.00
# -> -- cache_size -262144 run 2 (cache_spill -> 63429 pages; before INSERT: 3 pages, 12288 bytes)
# -> hits=4586793 misses=3 writes=21370 spills=0
# -> db_pwrite=21370 db_bytes_written=87531520 db_pread_4096=3 db_pread_other=2 db_syncs=1 dir_syncs=1 cli_probe_pread_4096=1
# -> journal_syncs=2 at_db_pwrite_count=0,0 commit_writes_after_last_journal_sync=21370
# -> page_count=21370 file_size=87531520 = 21370 pages k:pages=10123,leaf=10097 k_h:pages=11246,leaf=11110 sqlite_schema:pages=1,leaf=1
# -> bytes written / file size = 87531520 / 87531520 = 1.00
# -> cache_size -262144: run 1 and run 2 identical: yes
```

</details>

Hai cỡ cache cho cùng một file 21370 page, nhưng I/O rất khác nhau:

<div align="center">

| `cache_size` | HIT | MISS | Spill | Page ghi | Byte ghi / kích thước file |
|:---|---:|---:|---:|---:|---:|
| -2000 | 3460816 | 1125980 | 1043447 | 1043880 | 48.85 |
| -262144 | 4586793 | 3 | 0 | 21370 | 1.00 |

</div>

Các con số giải thích được bằng quy tắc ở các mục trước:

- **Số lần hỏi page không đổi.** $\texttt{hits} + \texttt{misses} = 4586796$ ở cả hai cỡ. Số lần hỏi do thuật toán B-tree quyết định. Cache chỉ quyết định lần hỏi nào phải đọc file.
- **Cache lớn: 3 MISS.** Đó là page 1, page gốc của `k` và page gốc của `k_h`, ba page đã có trong file trước lệnh chèn. 21367 page còn lại nằm sau cuối file lúc được tạo, nên được ghi 0 mà không đọc và không tính MISS (mục 2.1, bước 4). Mỗi page được ghi một lần lúc commit: 21370 lần ghi, đúng bằng kích thước file.
- **Cache nhỏ: ghi bằng spill cộng commit.** $1043447 + 433 = 1043880$. Số byte ghi là $1043880 \cdot 4096 = 4275732480$, gấp $1043880 / 21370 = 48.85$ lần file.
- **Chỉ một lần sync journal giữa transaction.** Lần spill đầu tìm thấy pager ở `WRITER_CACHEMOD` nên sync journal, ở `synchronous=FULL` là hai lần `fdatasync()`. Sau đó pager ở `WRITER_DBMOD`, và page mới thêm vào cuối file không còn mang `NEED_SYNC` (mục 5.3). Hai lần sync còn lại thuộc `COMMIT`.

Vì sao cache nhỏ phải ghi lại nhiều như vậy thì cần nhìn vào trạng thái bên trong. Chương trình C dưới đây chạy cùng lệnh chèn với cache mặc định và đọc thẳng pcache1 và pager. Nó chụp trạng thái mỗi 100000 row, ghi lại mỗi lần spill thì chỗ trống cho page mới đến từ đâu, và theo dõi số phận của từng page bị spill. Bảng cuối tách mọi lần hỏi, đọc và ghi theo loại page.

<details>
<summary>Code</summary>

```c
// Inside the page cache during one INSERT of 1000000 rows (i, sha3(i,256))
// into k(id INTEGER PRIMARY KEY, h BLOB) with index k_h on h, default
// cache_size -2000 (the workload of btree.md 7.5). The program reads the
// static pcache/pcache1/pager structures directly and wraps four internals:
//   - pcache1 xFetch and xUnpin (through SQLITE_CONFIG_PCACHE2): was the
//     page in the hash table before the call, which LRU slot a spill
//     recycles, and which clean pages are unpinned outside a spill; per
//     100000-row window and per phase of the pinned count, what each request
//     not in the hash got (refused, a new allocation, a recycled clean page),
//     which hits took a clean page off the LRU list, whether such a page was
//     dirtied before its next release, and pinned = nPage - nRecyclable;
//   - PCache.xStress (pagerStress): which page is spilled;
//   - the unix VFS (xRead, xWrite, xSync): the type byte of every page read
//     or written, and journal syncs inside and outside a spill;
//   - the sha3() SQL function: a row counter for snapshots every 100000 rows.
// Page types: 0x0a k_h leaf, 0x02 k_h interior, 0x0d k leaf, 0x05 k interior
// (k_h is the only index, k the only table); page 1 is counted apart.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c,
// sqlite3.h) and ext/misc/shathree.c with sqlite3ext.h:
//   gcc -O2 -Wall p6_state.c -lm -o p6_state && ./p6_state
#define SQLITE_ENABLE_DBSTAT_VTAB 1
#include "sqlite3.c"
#include "shathree.c"
#include <math.h>

#define NROWS 1000000
#define WIN 100000
#define NWIN (NROWS / WIN)
#define MAXPG 30000
enum { T_IDX_LEAF, T_IDX_INT, T_TBL_LEAF, T_TBL_INT, T_PAGE1, NT };
static const char *tname[NT] = {"k_h leaf", "k_h interior", "k leaf", "k interior", "page 1"};

static Pager *g_pager;
static PCache *g_pc;
static int counting = 1, in_stress;
static sqlite3_pcache_methods2 g_orig_pc;
static int (*g_orig_stress)(void *, PgHdr *);
static void (*g_orig_sha3)(sqlite3_context *, int, sqlite3_value **);
static int (*g_orig_open)(sqlite3_vfs *, sqlite3_filename, sqlite3_file *, int, int *);
// The unix VFS gives the database and the journal different io_methods
// (the journal is opened without locking), so keep one wrapped copy of each.
static const sqlite3_io_methods *g_orig_io[4];
static sqlite3_io_methods g_io[4];
static int g_nio;

static long rows;
static unsigned victim, pending;
static int pending_set;
static long spills, reuse_self, reuse_other, alloc_new, nrec_hist[12];
static long f_found, f_created, f_refused, fetches_of[MAXPG], unref_of[MAXPG];
static unsigned char spilled[MAXPG], spilled_type[MAXPG];
static long refetch_hit[NT], refetch_miss[NT];
static long reads[NT], writes_spill[NT], writes_commit[NT], unpin_clean[NT];
static long jsync_spill, jsync_other, dbsync;
static long w_leaf_miss[NWIN], w_int_miss[NWIN], w_spills[NWIN], w_cached_leaf[NWIN];

// Counters kept per window and per phase. Types g: 0 k_h leaf, 1 k_h interior,
// 2 other. ref_*: refused requests by the slot they got after the spill;
// slot_*: requests given a slot without a refusal; hit: hits on a page that
// was on the LRU list; out[kind][o][g]: next event of a page taken off the LRU
// list by a hit (kind 0) or placed in a slot without a refusal (kind 1),
// o = 0 dirtied (spilled, or dirty at the commit hook), o = 1 released clean;
// rel: clean pages put into the LRU list outside a spill and the COMMIT.
struct cnt {
  long ref_new, ref_self, ref_old, slot_new, slot_rec, hit[3], out[2][2][3], rel[3];
};
#define NPH 5
static struct cnt cw[NWIN], cp[NPH];
static int committing;
static unsigned char track_w[MAXPG], track_p[MAXPG], track_kind[MAXPG];
static unsigned w_pin_end[NWIN], w_nrec_end[NWIN], w_pin_min[NWIN], w_pin_max[NWIN];
static long row_spill1, row_npage, row_full, row_below, row_n90;

static int win(void) { return rows / WIN < NWIN ? (int)(rows / WIN) : NWIN - 1; }

static int group3(int t) {
  if (t == T_IDX_LEAF) return 0;
  if (t == T_IDX_INT) return 1;
  return 2;
}

// Phases of the pinned count: 0 before the first spill, 1 until pinned first
// reaches nMax - 1 = 482, 2 until it first falls below 482, 3 until it then
// first reaches n90pct = 434, 4 after that.
static int phase(void) {
  if (row_spill1 == 0) return 0;
  if (row_full == 0) return 1;
  if (row_below == 0) return 2;
  if (row_n90 == 0) return 3;
  return 4;
}

static int type_of(unsigned pgno, const unsigned char *data) {
  if (pgno == 1) return T_PAGE1;
  if (data[0] == 0x0a) return T_IDX_LEAF;
  if (data[0] == 0x02) return T_IDX_INT;
  if (data[0] == 0x0d) return T_TBL_LEAF;
  return T_TBL_INT;
}

static PCache1 *main_c1(void) { return g_pc ? (PCache1 *)g_pc->pCache : 0; }

static PgHdr1 *in_hash(PCache1 *c1, unsigned key) {
  PgHdr1 *p;
  if (c1->nHash == 0) return 0;
  for (p = c1->apHash[key % c1->nHash]; p; p = p->pNext)
    if (p->iKey == key) return p;
  return 0;
}

// One line of state: pinned = nPage - nRecyclable (pages not on the LRU
// list), dirty = length of the dirty list, clean_ref = clean pages with nRef>0.
static int snapshot(const char *label) {
  PCache1 *c1 = main_c1();
  int dirty = 0, dirty_ref = 0, clean_ref = 0, bytype[NT] = {0};
  unsigned h;
  PgHdr *d;
  for (d = g_pc->pDirty; d; d = d->pDirtyNext) {
    dirty++;
    if (d->nRef) dirty_ref++;
  }
  for (h = 0; h < c1->nHash; h++) {
    PgHdr1 *p;
    for (p = c1->apHash[h]; p; p = p->pNext) {
      PgHdr *pg = (PgHdr *)p->page.pExtra;
      bytype[type_of(p->iKey, p->page.pBuf)]++;
      if (pg->nRef > 0 && !(pg->flags & PGHDR_DIRTY)) clean_ref++;
    }
  }
  printf("%-11s rows=%7ld dbSize=%5u nPage=%u nRecyclable=%2u pinned=%u dirty=%d"
         " (ref %d) clean_ref=%d | cached k_h leaf %d, k_h int %d, k %d\n",
         label, rows, g_pager->dbSize, c1->nPage, c1->nRecyclable,
         c1->nPage - c1->nRecyclable, dirty, dirty_ref, clean_ref,
         bytype[T_IDX_LEAF], bytype[T_IDX_INT], bytype[T_TBL_LEAF] + bytype[T_TBL_INT]);
  return bytype[T_IDX_LEAF];
}

#define COUNT(field) (cw[win()].field++, cp[phase()].field++)

static void track(unsigned key, int kind) {
  if (key < MAXPG) {
    track_w[key] = (unsigned char)(win() + 1);
    track_p[key] = (unsigned char)phase();
    track_kind[key] = (unsigned char)kind;
  }
}

static void resolve(unsigned key, int o, int t) {
  if (key < MAXPG && track_w[key]) {
    cw[track_w[key] - 1].out[track_kind[key]][o][group3(t)]++;
    cp[track_p[key]].out[track_kind[key]][o][group3(t)]++;
    track_w[key] = 0;
  }
}

// pinned is read after every xFetch that returned a page and every xUnpin
// outside a spill, so the moment inside a spill (spilled page unpinned,
// requested page not yet placed) is never seen. Range tracked after the first
// spill.
static void observe_pinned(void) {
  PCache1 *c1 = main_c1();
  unsigned pin = c1->nPage - c1->nRecyclable;
  int w = win();
  if (row_spill1 == 0 || committing) return;
  if (pin < w_pin_min[w]) w_pin_min[w] = pin;
  if (pin > w_pin_max[w]) w_pin_max[w] = pin;
  if (row_npage == 0 && c1->nPage >= c1->nMax - 1) row_npage = rows;
  if (row_full == 0) {
    if (pin >= c1->nMax - 1) row_full = rows;
  } else if (row_below == 0) {
    if (pin < c1->nMax - 1) row_below = rows;
  } else if (row_n90 == 0 && pin <= c1->n90pct) {
    row_n90 = rows;
  }
}

static sqlite3_pcache_page *w_fetch(sqlite3_pcache *p, unsigned key, int createFlag) {
  PCache1 *c1 = main_c1();
  sqlite3_pcache_page *r;
  PgHdr1 *found;
  int followup;
  unsigned npage;
  if (!counting || (PCache1 *)p != c1)
    return g_orig_pc.xFetch(p, key, createFlag);
  found = in_hash(c1, key);
  // Steps 1-2 of pcache1FetchNoMutex(): a page found in the hash table is
  // taken off the LRU list if it is there (pcache1PinPage()), with no limit.
  if (found && PAGE_IS_UNPINNED(found) && !committing) {
    COUNT(hit[group3(type_of(key, found->page.pBuf))]);
    track(key, 0);
  }
  // createFlag 0 (sqlite3PagerLookup()) is not a page request.
  if (createFlag == 0) {
    r = g_orig_pc.xFetch(p, key, createFlag);
    if (r) observe_pinned();
    return r;
  }
  npage = c1->nPage;
  // createFlag 2 right after a refused call for the same key is the second
  // half of sqlite3PcacheFetchStress(): a spill has just happened.
  followup = createFlag == 2 && pending_set && key == pending;
  pending_set = 0;
  if (followup) {
    PgHdr1 *tail = c1->pGroup->lru.pLruPrev;
    unsigned n = c1->nRecyclable;
    nrec_hist[n < 11 ? n : 11]++;
    if (!tail->isAnchor && c1->nPage + 1 >= c1->nMax) {
      if (tail->iKey == victim) { reuse_self++; COUNT(ref_self); }
      else { reuse_other++; COUNT(ref_old); }
    } else {
      alloc_new++;
      COUNT(ref_new);
    }
  } else {
    // A page already referenced (nRef>0, held by a cursor or by the caller)
    // is a certain hit; requests for unreferenced pages are counted apart.
    if (key < MAXPG) {
      fetches_of[key]++;
      if (!found || ((PgHdr *)found->page.pExtra)->nRef == 0) unref_of[key]++;
    }
    if (key < MAXPG && spilled[key]) {
      if (found) refetch_hit[spilled_type[key]]++; else refetch_miss[spilled_type[key]]++;
      spilled[key] = 0;
    }
  }
  r = g_orig_pc.xFetch(p, key, createFlag);
  if (!followup) {
    if (found) f_found++;
    else if (r) {
      f_created++;
      // Step 4 recycled the LRU tail (nPage unchanged) or step 5 allocated.
      if (c1->nPage > npage) COUNT(slot_new); else COUNT(slot_rec);
      track(key, 1);
    }
    else { f_refused++; pending = key; pending_set = 1; }
  }
  if (r) observe_pinned();
  return r;
}

// Outside a spill, an unpinned page is a clean page released by its last
// user (dirty pages are never unpinned, pcache.c:554-558), or a page that
// the COMMIT has just written and cleaned.
static void w_unpin(sqlite3_pcache *p, sqlite3_pcache_page *pg, int discard) {
  PCache1 *c1 = main_c1();
  unsigned key = ((PgHdr1 *)pg)->iKey, nrec = 0;
  int t = 0, mine = counting && (PCache1 *)p == c1 && !in_stress;
  if (mine) {
    t = type_of(key, pg->pBuf);
    unpin_clean[t]++;
    nrec = c1->nRecyclable;
  }
  g_orig_pc.xUnpin(p, pg, discard);
  if (mine && !committing) {
    if (c1->nRecyclable > nrec) COUNT(rel[group3(t)]);
    resolve(key, 1, t);
    observe_pinned();
  }
}

static int w_stress(void *arg, PgHdr *pg) {
  int rc;
  unsigned before = g_pager->aStat[PAGER_STAT_SPILL];
  victim = pg->pgno;
  in_stress = 1;
  rc = g_orig_stress(arg, pg);
  in_stress = 0;
  if (counting && g_pager->aStat[PAGER_STAT_SPILL] != before) {
    spills++;
    w_spills[win()]++;
    spilled[pg->pgno] = 1;
    spilled_type[pg->pgno] = (unsigned char)type_of(pg->pgno, pg->pData);
    // Only dirty pages are spilled.
    resolve(pg->pgno, 0, spilled_type[pg->pgno]);
    if (spills == 1) row_spill1 = rows;
    if (spills == 1) snapshot("first spill");
  }
  return rc;
}

static const sqlite3_io_methods *orig_io(sqlite3_file *f) {
  int i;
  for (i = 0; i < g_nio; i++)
    if (f->pMethods == &g_io[i]) return g_orig_io[i];
  abort();
}

static int w_read(sqlite3_file *f, void *buf, int amt, sqlite3_int64 off) {
  int rc = orig_io(f)->xRead(f, buf, amt, off);
  if (counting && g_pager && f == g_pager->fd && amt == 4096 && rc == SQLITE_OK) {
    int t = type_of((unsigned)(off / 4096) + 1, buf);
    reads[t]++;
    if (t == T_IDX_LEAF) w_leaf_miss[win()]++;
    if (t == T_IDX_INT) w_int_miss[win()]++;
  }
  return rc;
}

static int w_write(sqlite3_file *f, const void *buf, int amt, sqlite3_int64 off) {
  if (counting && g_pager && f == g_pager->fd && amt == 4096) {
    int t = type_of((unsigned)(off / 4096) + 1, buf);
    if (in_stress) writes_spill[t]++; else writes_commit[t]++;
  }
  return orig_io(f)->xWrite(f, buf, amt, off);
}

static int w_sync(sqlite3_file *f, int flags) {
  if (counting && g_pager && f == g_pager->jfd) { if (in_stress) jsync_spill++; else jsync_other++; }
  if (counting && g_pager && f == g_pager->fd) dbsync++;
  return orig_io(f)->xSync(f, flags);
}

static int w_open(sqlite3_vfs *vfs, sqlite3_filename name, sqlite3_file *f, int flags, int *out) {
  int rc = g_orig_open(vfs, name, f, flags, out);
  if (rc == SQLITE_OK && f->pMethods) {
    int i;
    for (i = 0; i < g_nio && g_orig_io[i] != f->pMethods; i++);
    if (i == g_nio) {
      if (g_nio == 4) abort();
      g_orig_io[i] = f->pMethods;
      g_io[i] = *f->pMethods;
      g_io[i].xRead = w_read;
      g_io[i].xWrite = w_write;
      g_io[i].xSync = w_sync;
      g_nio++;
    }
    f->pMethods = &g_io[i];
  }
  return rc;
}

static void w_sha3(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  rows++;
  g_orig_sha3(ctx, argc, argv);
  if (rows % WIN == 0) {
    char label[32];
    snprintf(label, sizeof label, "rows %ldk", rows / 1000);
    w_cached_leaf[rows / WIN - 1] = snapshot(label);
    w_pin_end[rows / WIN - 1] = main_c1()->nPage - main_c1()->nRecyclable;
    w_nrec_end[rows / WIN - 1] = main_c1()->nRecyclable;
  }
}

static int commit_hook(void *arg) {
  unsigned pg;
  committing = 1;
  // Tracked pages not released since: dirtied if they are dirty now.
  for (pg = 0; pg < MAXPG; pg++) {
    PgHdr1 *p = track_w[pg] ? in_hash(main_c1(), pg) : 0;
    if (p && (((PgHdr *)p->page.pExtra)->flags & PGHDR_DIRTY))
      resolve(pg, 0, type_of(pg, p->page.pBuf));
  }
  snapshot("commit hook");
  printf("  pager aStat at the commit hook: hit=%u miss=%u write=%u spill=%u\n",
         g_pager->aStat[PAGER_STAT_HIT], g_pager->aStat[PAGER_STAT_MISS],
         g_pager->aStat[PAGER_STAT_WRITE], g_pager->aStat[PAGER_STAT_SPILL]);
  return 0;
}

static void check(int rc, sqlite3 *db, const char *what) {
  if (rc != SQLITE_OK) {
    fprintf(stderr, "%s: %s\n", what, db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
    exit(1);
  }
}

int main(void) {
  sqlite3 *db = 0;
  sqlite3_stmt *st;
  sqlite3_pcache_methods2 m;
  static sqlite3_vfs vfs;
  static int final_type[MAXPG];
  FuncDef *fd;
  char sql[512];
  long fetch_t[NT] = {0}, unref_t[NT] = {0}, tot[5] = {0}, nhit = 0, nmiss = 0, never = 0;
  long open_tracks = 0, ph_from[NPH], ph_to[NPH];
  double L = 0, f, sum_seek = 0, sum_all = 0;
  int t, w;
  unsigned pg;

  for (w = 0; w < NWIN; w++) w_pin_min[w] = ~0u;
  sqlite3_config(SQLITE_CONFIG_GETPCACHE2, &g_orig_pc);
  m = g_orig_pc;
  m.xFetch = w_fetch;
  m.xUnpin = w_unpin;
  sqlite3_config(SQLITE_CONFIG_PCACHE2, &m);
  sqlite3_initialize();
  vfs = *sqlite3_vfs_find(0);
  g_orig_open = vfs.xOpen;
  vfs.xOpen = w_open;
  vfs.zName = "p6";
  sqlite3_vfs_register(&vfs, 1);

  check(sqlite3_open("p6.db", &db), db, "open");
  check(sqlite3_shathree_init(db, 0, 0), db, "sha3");
  fd = sqlite3FindFunction(db, "sha3", 2, SQLITE_UTF8, 0);
  g_orig_sha3 = fd->xSFunc;
  fd->xSFunc = w_sha3;
  check(sqlite3_exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
        "CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB); CREATE INDEX k_h ON k(h);"
        "PRAGMA cache_size=-2000;", 0, 0, 0), db, "schema");
  g_pager = sqlite3BtreePager(db->aDb[0].pBt);
  g_pc = g_pager->pPCache;
  g_orig_stress = g_pc->xStress;
  g_pc->xStress = w_stress;
  sqlite3_commit_hook(db, commit_hook, 0);
  printf("cache_size -2000: nMax=%u n90pct=%u mxPinned=%u; pages 1-3 already cached\n",
         main_c1()->nMax, main_c1()->n90pct, main_c1()->pGroup->mxPinned);
  memset(g_pager->aStat, 0, sizeof g_pager->aStat);

  snprintf(sql, sizeof sql, "WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL "
           "SELECT i+1 FROM s WHERE i<%d) INSERT INTO k SELECT i, sha3(i,256) FROM s;", NROWS);
  check(sqlite3_exec(db, sql, 0, 0, 0), db, "insert");
  counting = 0;

  printf("after COMMIT: hit=%u miss=%u write=%u spill=%u dbSize=%u\n",
         g_pager->aStat[PAGER_STAT_HIT], g_pager->aStat[PAGER_STAT_MISS],
         g_pager->aStat[PAGER_STAT_WRITE], g_pager->aStat[PAGER_STAT_SPILL], g_pager->dbSize);
  printf("page requests reaching pcache1: in hash %ld, not in hash: given a slot %ld,"
         " refused %ld\n", f_found, f_created, f_refused);
  printf("  not in hash = misses + new pages = %u + (%u - 3) = %u\n",
         g_pager->aStat[PAGER_STAT_MISS], g_pager->dbSize,
         g_pager->aStat[PAGER_STAT_MISS] + g_pager->dbSize - 3);
  printf("spills=%ld; slot for the requested page: the spilled page itself %ld,"
         " an older clean page %ld, a new allocation %ld\n",
         spills, reuse_self, reuse_other, alloc_new);
  printf("  nRecyclable at that moment (spilled page included):");
  for (t = 0; t < 12; t++)
    if (nrec_hist[t]) printf(" %d%s:%ld", t, t == 11 ? "+" : "", nrec_hist[t]);
  printf("\n");
  for (pg = 0; pg < MAXPG; pg++) never += spilled[pg];
  for (t = 0; t < NT; t++) { nhit += refetch_hit[t]; nmiss += refetch_miss[t]; }
  printf("spilled pages requested again: still cached (hit) %ld, recycled (miss) %ld;"
         " not requested again %ld\n", nhit, nmiss, never);
  printf("journal syncs: inside a spill %ld, outside a spill (COMMIT) %ld; database syncs %ld\n",
         jsync_spill, jsync_other, dbsync);

  // Final type of every page from dbstat (page numbers do not move here).
  check(sqlite3_prepare_v2(db, "SELECT pageno, name, pagetype FROM dbstat", -1, &st, 0),
        db, "dbstat");
  while (sqlite3_step(st) == SQLITE_ROW) {
    int p = sqlite3_column_int(st, 0);
    const char *n = (const char *)sqlite3_column_text(st, 1);
    int leaf = strcmp((const char *)sqlite3_column_text(st, 2), "leaf") == 0;
    if (p == 1) t = T_PAGE1;
    else if (strcmp(n, "k_h") == 0) t = leaf ? T_IDX_LEAF : T_IDX_INT;
    else t = leaf ? T_TBL_LEAF : T_TBL_INT;
    final_type[p] = t;
    if (t == T_IDX_LEAF) L++;
  }
  sqlite3_finalize(st);
  for (pg = 1; pg < MAXPG; pg++) {
    fetch_t[final_type[pg]] += fetches_of[pg];
    unref_t[final_type[pg]] += unref_of[pg];
  }
  printf("%-12s %8s %8s %8s %8s %8s %9s %9s %9s\n", "page type", "requests", "unref",
         "reads", "w_spill", "w_commit", "refetch_h", "refetch_m", "rel_clean");
  for (t = 0; t < NT; t++) {
    printf("%-12s %8ld %8ld %8ld %8ld %8ld %9ld %9ld %9ld\n", tname[t], fetch_t[t], unref_t[t],
           reads[t], writes_spill[t], writes_commit[t], refetch_hit[t], refetch_miss[t],
           unpin_clean[t]);
    tot[0] += fetch_t[t]; tot[1] += unref_t[t]; tot[2] += reads[t];
    tot[3] += writes_spill[t]; tot[4] += writes_commit[t];
  }
  printf("%-12s %8ld %8ld %8ld %8ld %8ld\n", "total", tot[0], tot[1], tot[2], tot[3], tot[4]);
  printf("root pages: requests of page 2 (root of k) %ld, page 3 (root of k_h) %ld\n",
         fetches_of[2], fetches_of[3]);

  // Model: a k_h leaf request hits with probability C/L(t), C = k_h leaves in
  // the cache (snapshot at the end of the window), L(t) = L*t/N. Per window
  // [a,b] of u = t/N, the misses are N * integral of max(0, 1 - c/u), c = C/L.
  // "seek" counts one request per row; "all" uses the measured requests for
  // unreferenced k_h leaves per row, minus the L requests that created a leaf.
  f = (unref_t[T_IDX_LEAF] - L) / NROWS;
  printf("model: L=%.0f k_h leaves at the end; unreferenced k_h leaf requests per row"
         " without the %.0f new leaves: f=%.4f\n", L, L, f);
  printf("%-9s %7s %8s %8s %5s %8s %8s %6s\n", "rows", "spills", "leaf_rd", "int_rd",
         "C", "m_seek", "m_all", "rd/all");
  for (w = 0; w < NWIN; w++) {
    double a = (double)w / NWIN, b = (double)(w + 1) / NWIN;
    double c = w_cached_leaf[w] / L, lo = a > c ? a : c, seek = 0;
    if (b > lo) seek = NROWS * ((b - lo) - c * log(b / lo));
    sum_seek += seek;
    sum_all += f * seek;
    printf("%3d-%4dk %7ld %8ld %8ld %5ld %8.0f %8.0f %6.3f\n", w * 100, (w + 1) * 100,
           w_spills[w], w_leaf_miss[w], w_int_miss[w], w_cached_leaf[w], seek, f * seek,
           f * seek > 0 ? w_leaf_miss[w] / (f * seek) : 0.0);
  }
  printf("total k_h leaf reads %ld; model seek-only %.0f (%+.1f%%), model all %.0f (%+.1f%%)\n",
         reads[T_IDX_LEAF], sum_seek, 100.0 * (reads[T_IDX_LEAF] - sum_seek) / sum_seek,
         sum_all, 100.0 * (reads[T_IDX_LEAF] - sum_all) / sum_all);

  // Transitions of the pinned count, then the same counters per window and
  // per phase. A table row sums only the requests and releases of its rows.
  printf("first spill at row %ld; nPage reaches %u at row %ld; pinned reaches %u at row %ld,"
         " first falls below it at row %ld, then reaches n90pct %u at row %ld\n",
         row_spill1, main_c1()->nMax - 1, row_npage, main_c1()->nMax - 1, row_full,
         row_below, main_c1()->n90pct, row_n90);
  for (pg = 0; pg < MAXPG; pg++) open_tracks += track_w[pg] != 0;
  printf("pages taken off the LRU list or placed in a slot with neither event (dirtied,"
         " released clean) by the commit hook: %ld\n", open_tracks);
  printf("requests not in the hash: refused (one spill each) by the slot after the spill;"
         " given a slot without a refusal; that page dirtied (k_h leaf) or released clean\n");
  printf("%-9s %7s %5s %6s %7s %8s %8s %7s %7s %7s\n", "rows", "refused", "->new", "->self",
         "->older", "slot_new", "slot_rec", "s_dirty", "(leaf)", "s_clean");
  for (w = 0; w < NWIN; w++) {
    struct cnt *c = &cw[w];
    printf("%3d-%4dk %7ld %5ld %6ld %7ld %8ld %8ld %7ld %7ld %7ld\n", w * 100, (w + 1) * 100,
           c->ref_new + c->ref_self + c->ref_old, c->ref_new, c->ref_self, c->ref_old,
           c->slot_new, c->slot_rec, c->out[1][0][0] + c->out[1][0][1] + c->out[1][0][2],
           c->out[1][0][0], c->out[1][1][0] + c->out[1][1][1] + c->out[1][1][2]);
  }
  printf("hits on a clean page in the LRU list by type, that page dirtied (k_h leaf) or"
         " released clean; clean pages put into the LRU list by type; pinned\n");
  printf("%-9s %6s %5s %5s %3s %7s %6s %7s %8s %7s %3s %7s %4s %7s %7s\n", "rows", "lruhit",
         "leaf", "int", "oth", "h_dirty", "(leaf)", "h_clean", "rel_leaf", "rel_int", "oth",
         "pin_end", "nRec", "pin_min", "pin_max");
  for (w = 0; w < NWIN; w++) {
    struct cnt *c = &cw[w];
    printf("%3d-%4dk %6ld %5ld %5ld %3ld %7ld %6ld %7ld %8ld %7ld %3ld %7u %4u %7u %7u\n",
           w * 100, (w + 1) * 100, c->hit[0] + c->hit[1] + c->hit[2], c->hit[0], c->hit[1],
           c->hit[2], c->out[0][0][0] + c->out[0][0][1] + c->out[0][0][2], c->out[0][0][0],
           c->out[0][1][0] + c->out[0][1][1] + c->out[0][1][2], c->rel[0], c->rel[1], c->rel[2],
           w_pin_end[w], w_nrec_end[w], w_pin_min[w], w_pin_max[w]);
  }
  ph_from[0] = 0; ph_to[0] = row_spill1;
  ph_from[1] = row_spill1; ph_to[1] = row_full;
  ph_from[2] = row_full; ph_to[2] = row_below;
  ph_from[3] = row_below; ph_to[3] = row_n90;
  ph_from[4] = row_n90; ph_to[4] = NROWS;
  printf("per phase (rows from-to, the boundary row is split at the transition)\n");
  printf("%-15s %7s %5s %6s %7s %8s %8s %6s %7s %7s %9s\n", "rows", "refused", "->new",
         "->self", "->older", "slot_new", "slot_rec", "lruhit", "h_dirty", "h_clean", "rel_clean");
  for (w = 0; w < NPH; w++) {
    struct cnt *c = &cp[w];
    printf("%7ld-%7ld %7ld %5ld %6ld %7ld %8ld %8ld %6ld %7ld %7ld %9ld\n", ph_from[w], ph_to[w],
           c->ref_new + c->ref_self + c->ref_old, c->ref_new, c->ref_self, c->ref_old,
           c->slot_new, c->slot_rec, c->hit[0] + c->hit[1] + c->hit[2],
           c->out[0][0][0] + c->out[0][0][1] + c->out[0][0][2],
           c->out[0][1][0] + c->out[0][1][1] + c->out[0][1][2], c->rel[0] + c->rel[1] + c->rel[2]);
  }
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p6_state.c -lm -o p6_state && ./p6_state
# -> cache_size -2000: nMax=483 n90pct=434 mxPinned=483; pages 1-3 already cached
# -> first spill rows=  20619 dbSize=  434 nPage=434 nRecyclable= 1 pinned=433 dirty=433 (ref 8) clean_ref=0 | cached k_h leaf 224, k_h int 4, k 205
# -> rows 100k   rows= 100000 dbSize= 2125 nPage=482 nRecyclable= 0 pinned=482 dirty=482 (ref 6) clean_ref=0 | cached k_h leaf 458, k_h int 15, k 8
# -> rows 200k   rows= 200000 dbSize= 4261 nPage=482 nRecyclable= 0 pinned=482 dirty=482 (ref 7) clean_ref=0 | cached k_h leaf 448, k_h int 26, k 7
# -> rows 300k   rows= 300000 dbSize= 6398 nPage=482 nRecyclable= 0 pinned=482 dirty=482 (ref 6) clean_ref=0 | cached k_h leaf 433, k_h int 41, k 7
# -> rows 400k   rows= 400000 dbSize= 8517 nPage=482 nRecyclable=48 pinned=434 dirty=434 (ref 7) clean_ref=0 | cached k_h leaf 419, k_h int 55, k 7
# -> rows 500k   rows= 500000 dbSize=10661 nPage=482 nRecyclable=48 pinned=434 dirty=434 (ref 7) clean_ref=0 | cached k_h leaf 412, k_h int 63, k 6
# -> rows 600k   rows= 600000 dbSize=12814 nPage=482 nRecyclable=47 pinned=435 dirty=435 (ref 6) clean_ref=0 | cached k_h leaf 401, k_h int 74, k 6
# -> rows 700k   rows= 700000 dbSize=14977 nPage=482 nRecyclable=48 pinned=434 dirty=434 (ref 8) clean_ref=0 | cached k_h leaf 396, k_h int 79, k 6
# -> rows 800k   rows= 800000 dbSize=17089 nPage=482 nRecyclable=48 pinned=434 dirty=434 (ref 8) clean_ref=0 | cached k_h leaf 392, k_h int 83, k 6
# -> rows 900k   rows= 900000 dbSize=19204 nPage=482 nRecyclable=48 pinned=434 dirty=434 (ref 7) clean_ref=0 | cached k_h leaf 397, k_h int 77, k 7
# -> rows 1000k  rows=1000000 dbSize=21370 nPage=482 nRecyclable=48 pinned=434 dirty=433 (ref 7) clean_ref=1 | cached k_h leaf 391, k_h int 81, k 9
# -> commit hook rows=1000000 dbSize=21370 nPage=482 nRecyclable=49 pinned=433 dirty=433 (ref 1) clean_ref=0 | cached k_h leaf 391, k_h int 81, k 9
# ->   pager aStat at the commit hook: hit=3460816 miss=1125977 write=1043447 spill=1043447
# -> after COMMIT: hit=3460817 miss=1125977 write=1043880 spill=1043447 dbSize=21370
# -> page requests reaching pcache1: in hash 3460817, not in hash: given a slot 103897, refused 1043447
# ->   not in hash = misses + new pages = 1125977 + (21370 - 3) = 1147344
# -> spills=1043447; slot for the requested page: the spilled page itself 223723, an older clean page 819676, a new allocation 48
# ->   nRecyclable at that moment (spilled page included): 1:223724 2:4696 3:5611 4:5900 5:2549 6:2467 7:4386 8:6701 9:6076 10:5705 11+:775632
# -> spilled pages requested again: still cached (hit) 9343, recycled (miss) 1013229; not requested again 20875
# -> journal syncs: inside a spill 2, outside a spill (COMMIT) 2; database syncs 1
# -> page type    requests    unref    reads  w_spill w_commit refetch_h refetch_m rel_clean
# -> k_h leaf      1321294  1217843  1000326  1015774      359      4697   1000326       359
# -> k_h interior  1323506  1322267   125375    17272       65      4636     12627    155134
# -> k leaf        1009992  1009992        0    10093        4         0         0         4
# -> k interior     953367   953179      276      308        4        10       276         4
# -> page 1              2        1        0        0        1         0         0         1
# -> total         4608161  4503282  1125977  1043447      433
# -> root pages: requests of page 2 (root of k) 1, page 3 (root of k_h) 1
# -> model: L=11110 k_h leaves at the end; unreferenced k_h leaf requests per row without the 11110 new leaves: f=1.2067
# -> rows       spills  leaf_rd   int_rd     C   m_seek    m_all rd/all
# ->   0- 100k   26890    25193        0   458    22245    26844  0.938
# -> 100- 200k   87179    85017        0   448    72050    86945  0.978
# -> 200- 300k  102572   100363       38   433    84197   101604  0.988
# -> 300- 400k  109657   106881      657   419    89150   107581  0.993
# -> 400- 500k  114240   110424     3272   412    91725   110688  0.998
# -> 500- 600k  117097   112615     8771   401    93419   112732  0.999
# -> 600- 700k  119462   114137    15974   396    94506   114043  1.001
# -> 700- 800k  120604   114515    24928   392    95289   114988  0.996
# -> 800- 900k  122077   115239    31713   397    95791   115594  0.997
# -> 900-1000k  123669   115942    40022   391    96292   116199  0.998
# -> total k_h leaf reads 1000326; model seek-only 834664 (+19.8%), model all 1007217 (-0.7%)
# -> first spill at row 20619; nPage reaches 482 at row 23255; pinned reaches 482 at row 43865, first falls below it at row 265862, then reaches n90pct 434 at row 380210
# -> pages taken off the LRU list or placed in a slot with neither event (dirtied, released clean) by the commit hook: 0
# -> requests not in the hash: refused (one spill each) by the slot after the spill; given a slot without a refusal; that page dirtied (k_h leaf) or released clean
# -> rows      refused ->new ->self ->older slot_new slot_rec s_dirty  (leaf) s_clean
# ->   0- 100k   26890    48  26359     483      431        0     431     224       0
# -> 100- 200k   87179     0  87179       0        0        0       0       0       0
# -> 200- 300k  102572     0  88695   13877        0        0       0       0       0
# -> 300- 400k  109657     0  21490   88167        0       26      26      26       0
# -> 400- 500k  114240     0      0  114240        0     1634    1574    1568      60
# -> 500- 600k  117097     0      0  117097        0     6468    5850    5788     618
# -> 600- 700k  119462     0      0  119462        0    12846   10727   10494    2119
# -> 700- 800k  120604     0      0  120604        0    20979   15438   14841    5541
# -> 800- 900k  122077     0      0  122077        0    27022   18071   17099    8951
# -> 900-1000k  123669     0      0  123669        0    34491   20123   18570   14368
# -> hits on a clean page in the LRU list by type, that page dirtied (k_h leaf) or released clean; clean pages put into the LRU list by type; pinned
# -> rows      lruhit  leaf   int oth h_dirty (leaf) h_clean rel_leaf rel_int oth pin_end nRec pin_min pin_max
# ->   0- 100k     51    49     0   2      51     48       0        0       0   0     482    0     434     482
# -> 100- 200k      0     0     0   0       0      0       0        0       0   0     482    0     482     482
# -> 200- 300k     46    35    11   0      35     35      11        0      46   0     482    0     458     482
# -> 300- 400k    872   489   383   0     523    489     349        0     946   0     434   48     433     482
# -> 400- 500k   3805  1057  2748   0    1325   1057    2480        0    5439   0     434   48     433     456
# -> 500- 600k   6538   888  5650   0    1495    888    5043        0   13005   0     435   47     433     442
# -> 600- 700k   8159   666  7491   2    1480    666    6679        0   21006   0     434   48     433     439
# -> 700- 800k  10312   584  9726   2    1507    584    8805        0   31291   0     434   48     433     438
# -> 800- 900k  10724   473 10247   4    1552    473    9172        0   37746   0     434   48     433     438
# -> 900-1000k  11098   457 10639   2    1511    457    9587        0   45590   0     434   48     433     439
# -> per phase (rows from-to, the boundary row is split at the transition)
# -> rows            refused ->new ->self ->older slot_new slot_rec lruhit h_dirty h_clean rel_clean
# ->       0-  20619       0     0      0       0      431        0      3       3       0         0
# ->   20619-  43865     531    48      0     483        0        0     48      48       0         0
# ->   43865- 265862  179948     0 179948       0        0        0      0       0       0         1
# ->  265862- 380210  123671     0  43775   79896        0        0    420     301     119       467
# ->  380210-1000000  739297     0      0  739297        0   103466  51134    9127   42007    154601
```

</details>

Trạng thái bên trong cho thấy bốn điều.

**Một khoá ngẫu nhiên hiếm khi tìm thấy page lá của nó trong cache.** Ở cuối lệnh chèn, cache giữ 391 trong 11110 page lá của `k_h`, tức $391 / 11110 = 3.5\%$. Page lá đó phải đọc lại từ file, và để có chỗ cho nó, một page bẩn khác phải bị spill. Mỗi page lá của `k_h` bị ghi trung bình $(1015774 + 359) / 11110 = 91.5$ lần.

**Page vừa spill hiếm khi được dùng lại.** Trong 1043447 lần spill, page bị spill được hỏi lại 1022572 lần. Chỉ 9343 lần trong số đó, khoảng 0.9%, page vẫn còn trong cache.

**Số page bẩn vượt `n90pct` rồi quay về.** Mục 5.2 nói pcache1 từ chối page mới khi số page bị ghim chạm `n90pct`, ở đây là 434. Vậy mà các dòng `rows 100k` tới `rows 300k` có 482 page bẩn. Lý do là bước 3 chỉ xét page chưa có trong bảng băm. Page tìm thấy trong bảng băm được ghim lại ở bước 2 mà không qua phép thử nào ([`pcache1.c` dòng 1010-1022](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L1010-L1022)), và lệnh chèn sửa nó thì nó thành page bẩn. Phần `per phase` của output chia lệnh chèn thành năm pha theo số page bị ghim:

1. **Row 0 tới 20619.** 431 page mới được cấp chỗ (`slot_new`), và page 1, 2, 3 được lấy lại từ LRU (`lruhit`): $431 + 3 = 434$ page bị ghim. Lần hỏi kế tiếp bị từ chối, và lần spill đầu xảy ra ở row 20619.
2. **Row 20619 tới 43865.** Sau lần spill đầu, cache mới có 434 page, và $434 + 1 < 483$, nên bước 4 chưa dùng lại page trong LRU mà bước 5 cấp dòng mới ([`pcache1.c` dòng 899-923](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L899-L923)). 48 lần như vậy đưa `nPage` lên 482 ở row 23255 (`->new 48`). Mỗi lần spill để lại page vừa spill trong LRU như page sạch, và từ khi `nPage` là 482, chỗ cho page mới lấy từ page sạch cũ nhất trong LRU (`->older 483`). 48 lần, lệnh chèn hỏi lại một page sạch còn nằm trong LRU: bước 2 ghim lại nó, rồi lệnh chèn làm nó bẩn (`lruhit 48`, `h_dirty 48`). Số page bị ghim lên $434 + 48 = 482$ ở row 43865, và LRU rỗng.
3. **Row 43865 tới 265862.** Mọi chỗ trong cache là page bẩn. Page vừa spill là page sạch duy nhất trong LRU, nên bước 4 dùng lại chính chỗ của nó: cả 179948 lần từ chối đều là `->self`. Page vừa spill rời cache ngay. Pha này kết thúc khi một page nhánh sạch được thả vào LRU lần đầu (`rel_clean 1`), và số page bị ghim xuống 481.
4. **Row 265862 tới 380210.** Index `k_h` đã có vài chục page nhánh, và một page nhánh lâu không được hỏi bị spill như page lá. Lần sau nó chỉ được đọc, nên khi cursor rời nó, nó vào LRU như page sạch ([`pcache.c` dòng 554-556](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L554-L556)). Mỗi lần như vậy số page bị ghim giảm 1 (`rel_clean 467`, toàn page nhánh của `k_h`). Khi LRU có page sạch cũ hơn, lần spill lấy chỗ của page đó (`->older 79896`), còn page lá vừa spill ở lại như page sạch. Lệnh chèn hỏi lại page lá đó thì ghim nó và làm nó bẩn lại (`lruhit 420`). Số page bị ghim giảm không đều, tới $481 + 420 - 467 = 434$ ở row 380210.
5. **Từ row 380210.** Dưới 434, bước 3 không từ chối, và lần hỏi page mới lấy chỗ của page sạch ở cuối LRU mà không spill (`slot_rec 103466`). Ở 434, mọi lần hỏi page mới phải spill, và cả 739297 lần spill lấy chỗ của page sạch cũ hơn. Các dòng chụp cho thấy 434 page bị ghim (435 ở `rows 600k`) và 48 page sạch, tức $482 - 434$. Trong một khoảng 100000 row, số page bị ghim dao động từ 433 tới 456 (`pin_min`, `pin_max`). 434 là mức nó quay về, không phải giới hạn cứng.

Mỗi pha thoả một phép cộng. Lần cấp chỗ không qua từ chối và lần lấy page ra khỏi LRU làm tăng số page bị ghim. Lần thả page sạch vào LRU làm giảm. Lần bị từ chối không đổi gì, vì spill thả một page vào LRU, còn chỗ cấp sau spill ghim lại một page. Pha 5 cho $434 + 103466 + 51134 - 154601 = 433$, đúng số page bị ghim lúc commit, và 433 page bẩn đó được ghi lúc commit. Tổng lại, 223723 lần spill dùng lại chính chỗ của page vừa spill, 819676 lần dùng chỗ của page sạch cũ hơn, và 48 lần cấp dòng mới.

**Số MISS lớn hơn số spill.** MISS gồm cả 125375 lần đọc page nhánh của `k_h`. Ngoài ra, 103897 lần hỏi page chưa có trong cache được cấp chỗ mà không cần spill: 431 page ở pha 1 và 103466 lần hỏi ở pha 5, $431 + 103466 = 103897$. Output ghi đủ phép cộng: $1125977 + (21370 - 3) = 1147344 = 103897 + 1043447$, với 1125977 là số MISS của chương trình C, ít hơn CLI 3 MISS vì bảng được tạo trong cùng connection.

Bảng `k` gần như không tốn gì. Rowid tăng dần, nên mọi lần chèn rơi vào page lá phải nhất của `k`. Page đó bị sửa ở mọi row, nên luôn được dời lên gần đầu danh sách page bẩn và không bị spill khi còn đang nhận row. Khi đầy, `balance_quick()` mở page lá mới bên phải ([`btree.c` dòng 9185-9190](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9185-L9190)), và page lá cũ không bị đụng tới nữa. Page cũ trôi dần tới cuối danh sách page bẩn và bị spill đúng một lần. Output ghi $10093 + 4 = 10097$ lần ghi, lúc spill và lúc commit, cho 10097 page lá.

Số MISS trên page lá của `k_h` cũng tính được từ một mô hình. Gọi $L(t)$ là số page lá của index sau $t$ row, tăng gần tuyến tính tới $L = 11110$, và $C$ là số page lá nằm trong cache. Một khoá ngẫu nhiên MISS với xác suất $\max(0, 1 - C / L(t))$. Nếu mỗi row chỉ hỏi một page lá, mô hình dự đoán 834664 lần đọc, và số đo cao hơn 19.8%. Phần còn thiếu đến từ `balance_nonroot()`: mỗi lần chia page lá, nó nạp thêm hai page anh em (sibling) bên cạnh page bị chia. Chương trình dưới đây đếm các lần đó bằng CLI có bật TRACE của `btree.c` ([btree.md](../btree/btree.md) mục 6.2):

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# How many extra k_h leaves one random insert touches: count the
# balance_nonroot() calls of the same INSERT (1000000 rows (i, sha3(i,256))
# into k with index k_h) with the btree.c TRACE build sqlite3-trace
# (btree.md 6.2). Each call prints
#   BALANCE: old: P1(nc=..) P2(nc=..) P3(nc=..)
# with 0 for a missing sibling. The pages are mapped to their tree and level
# with dbstat on the final file; with inserts only no page is freed or moved.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash p6_balance.sh
set -e
export LC_ALL=C
n=1000000
sqlite3 b.db "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB); CREATE INDEX k_h ON k(h);" > /dev/null
sqlite3-trace b.db "WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<$n)
INSERT INTO k SELECT i, sha3(i,256) FROM s;" | grep '^BALANCE: old:' > balance.txt
sqlite3 -separator ' ' b.db "SELECT pageno, name, pagetype FROM dbstat" > map.txt
echo "final file: $(sqlite3 b.db "SELECT page_count FROM pragma_page_count") pages," \
  "free pages: $(sqlite3 b.db "PRAGMA freelist_count")"
awk -v rows="$n" 'NR == FNR { tree[$1] = $2 " " $3; next }
  {
    n = 0; first = ""
    for (i = 3; i <= NF; i++) {
      p = $i; sub(/\(.*/, "", p)
      if (p + 0 > 0) { n++; if (first == "") first = p }
    }
    calls[tree[first]]++; by[tree[first] " old=" n]++; sib[tree[first]] += n - 1
  }
  END {
    split("k_h leaf|k_h internal|k internal", t, "|")
    for (i = 1; i <= 3; i++) {
      k = t[i]
      printf "%-12s balance_nonroot calls=%6d (old=3: %6d, old=2: %d, old=1: %d) siblings loaded=%6d\n",
        k, calls[k], by[k " old=3"], by[k " old=2"], by[k " old=1"], sib[k]
    }
    printf "k_h leaf requests per row = 1 seek + %d siblings / %d rows = %.4f\n",
      sib["k_h leaf"], rows, 1 + sib["k_h leaf"] / rows
  }' map.txt balance.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash p6_balance.sh
# -> final file: 21370 pages, free pages: 0
# -> k_h leaf     balance_nonroot calls=103451 (old=3: 103447, old=2: 3, old=1: 1) siblings loaded=206897
# -> k_h internal balance_nonroot calls=  1239 (old=3:   1235, old=2: 2, old=1: 2) siblings loaded=  2472
# -> k internal   balance_nonroot calls=   188 (old=3:    179, old=2: 8, old=1: 1) siblings loaded=   366
# -> k_h leaf requests per row = 1 seek + 206897 siblings / 1000000 rows = 1.2069
```

</details>

Vậy mỗi row hỏi $1 + 206897 / 1000000 = 1.2069$ lần page lá. Chương trình C ở trên đo trực tiếp 1.2067 lần hỏi page lá chưa ai dùng (`nRef` bằng 0) mỗi row, khớp với con số đó. Nhân mô hình với 1.2067 cho 1007217 lần đọc page lá, lệch số đo 1000326 khoảng 0.7%.

Cuối cùng là thời gian. Chương trình dưới đây chạy mỗi cỡ cache 7 lần, xen kẽ nhau, mỗi lần một file mới và một process chạy cố định trên CPU 2. Nó tách thời gian thực (wall) thành thời gian CPU ở user mode (user), thời gian CPU trong kernel (system), và phần còn lại là thời gian chờ. Output còn in load average của máy lúc bắt đầu và lúc kết thúc.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Wall, user and system time of the same INSERT (1000000 rows (i, sha3(i,256))
# into k(id INTEGER PRIMARY KEY, h BLOB) with index k_h on h) with the default
# cache_size -2000 and with -262144 (a cache that holds the whole file).
# 7 runs per size, sizes interleaved; each run is a fresh sqlite3 process
# on a new file, pinned with taskset -c 2. Only the INSERT process is timed.
# wall = elapsed time, user and sys from bash time, wait = wall - user - sys.
# The load average (1, 5, 15 min) is printed before and after the runs.
# Run with PATH set to the SQLite build:
#   bash p6_timing.sh
set -e
export LC_ALL=C
n=1000000
runs=7
schema="PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB); CREATE INDEX k_h ON k(h);"
load="WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<$n)
INSERT INTO k SELECT i, sha3(i,256) FROM s;"

echo "== pinned CPU"
lscpu -e=CPU,CORE,MAXMHZ | awk 'NR == 1 || $1 == 2'
echo "== load average 1m 5m 15m at start"
awk '{ print $1, $2, $3 }' /proc/loadavg

one_run() {
  local cache=$1 r=$2 db=t${1#-}_$2.db wall usr sys pages
  sqlite3 "$db" "$schema" > /dev/null
  local TIMEFORMAT='%R %U %S'
  { time taskset -c 2 sqlite3 "$db" "PRAGMA cache_size=$cache;" "$load"; } 2> time_one.txt
  read -r wall usr sys < time_one.txt
  pages=$(sqlite3 "$db" "PRAGMA page_count")
  awk -v c="$cache" -v r="$r" -v w="$wall" -v u="$usr" -v s="$sys" -v p="$pages" \
    'BEGIN { printf "%s %d %.3f %.3f %.3f %.3f %d\n", c, r, w, u, s, w - u - s, p }' >> times.txt
  rm -f "$db" time_one.txt
}

for r in $(seq 1 $runs); do
  one_run -2000 "$r"
  one_run -262144 "$r"
done

echo "== load average 1m 5m 15m at end"
awk '{ print $1, $2, $3 }' /proc/loadavg

echo "== every run (s)"
printf '%-8s %3s %7s %7s %7s %7s %6s\n' cache run wall user sys wait pages
awk '{ printf "%-8s %3d %7.3f %7.3f %7.3f %7.3f %6d\n", $1, $2, $3, $4, $5, $6, $7 }' times.txt

echo "== median and min-max per cache size (s)"
for cache in -2000 -262144; do
  for col in 3:wall 4:user 5:sys 6:wait; do
    awk -v c="$cache" -v k="${col%%:*}" '$1 == c { print $k }' times.txt | sort -n |
      awk -v c="$cache" -v name="${col#*:}" '{ t[NR] = $1 } END {
        m = (NR % 2) ? t[(NR + 1) / 2] : (t[NR / 2] + t[NR / 2 + 1]) / 2
        printf "%-8s %-4s runs=%d median=%.3f min=%.3f max=%.3f\n", c, name, NR, m, t[1], t[NR] }'
  done
done | tee medians.txt
awk '{ split($4, a, "="); m[$1 " " $2] = a[2] } END {
  printf "ratio of medians -2000 / -262144: wall %.2f user %.2f sys %.2f\n",
    m["-2000 wall"] / m["-262144 wall"], m["-2000 user"] / m["-262144 user"],
    m["-2000 sys"] / m["-262144 sys"]
  printf "difference of medians -2000 - -262144 (s): wall %.3f user %.3f sys %.3f\n",
    m["-2000 wall"] - m["-262144 wall"], m["-2000 user"] - m["-262144 user"],
    m["-2000 sys"] - m["-262144 sys"] }' medians.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash p6_timing.sh
# -> == pinned CPU
# -> CPU CORE    MAXMHZ
# ->   2    1 5000.0000
# -> == load average 1m 5m 15m at start
# -> 2.34 2.67 3.29
# -> == load average 1m 5m 15m at end
# -> 2.92 2.78 3.28
# -> == every run (s)
# -> cache    run    wall    user     sys    wait  pages
# -> -2000      1   5.874   1.728   3.984   0.162  21370
# -> -262144    1   1.574   1.381   0.134   0.059  21370
# -> -2000      2   6.381   1.736   4.212   0.433  21370
# -> -262144    2   1.622   1.410   0.137   0.075  21370
# -> -2000      3   5.832   1.829   3.939   0.064  21370
# -> -262144    3   1.588   1.393   0.150   0.045  21370
# -> -2000      4   6.313   1.854   4.164   0.295  21370
# -> -262144    4   1.630   1.417   0.148   0.065  21370
# -> -2000      5   6.841   1.829   4.554   0.458  21370
# -> -262144    5   1.669   1.454   0.139   0.076  21370
# -> -2000      6   6.227   1.778   4.278   0.171  21370
# -> -262144    6   1.656   1.457   0.145   0.054  21370
# -> -2000      7   6.698   1.823   4.527   0.348  21370
# -> -262144    7   1.698   1.485   0.138   0.075  21370
# -> == median and min-max per cache size (s)
# -> -2000    wall runs=7 median=6.313 min=5.832 max=6.841
# -> -2000    user runs=7 median=1.823 min=1.728 max=1.854
# -> -2000    sys  runs=7 median=4.212 min=3.939 max=4.554
# -> -2000    wait runs=7 median=0.295 min=0.064 max=0.458
# -> -262144  wall runs=7 median=1.630 min=1.574 max=1.698
# -> -262144  user runs=7 median=1.417 min=1.381 max=1.485
# -> -262144  sys  runs=7 median=0.139 min=0.134 max=0.150
# -> -262144  wait runs=7 median=0.065 min=0.045 max=0.076
# -> ratio of medians -2000 / -262144: wall 3.87 user 1.29 sys 30.30
# -> difference of medians -2000 - -262144 (s): wall 4.683 user 0.406 sys 4.073
```

</details>

<div align="center">

| `cache_size` | Wall, trung vị 7 lần (s) | Min-max wall (s) | User, trung vị (s) | System, trung vị (s) | Chờ, trung vị (s) |
|:---|---:|---:|---:|---:|---:|
| -2000 | 6.313 | 5.832-6.841 | 1.823 | 4.212 | 0.295 |
| -262144 | 1.630 | 1.574-1.698 | 1.417 | 0.139 | 0.065 |

</div>

Theo trung vị, cache mặc định chậm hơn gần 4 lần. Từng lần chạy dao động khoảng 8% quanh trung vị, nên các số dưới đây chỉ là cỡ độ lớn. Hiệu các trung vị là khoảng 5 s cho wall, khoảng 4 s cho system và dưới 0.5 s cho user. Trung vị không cộng được với nhau, nhưng hơn 80% phần chênh là thời gian process chạy trong kernel. System tăng khoảng 30 lần, còn user tăng chưa tới 30%.

Phần system tăng thêm khớp với số lời gọi hệ thống tăng thêm. Cache nhỏ gọi $1125980 + 1043880 = 2169860$ lần `pread64()` và `pwrite64()` tới file database, cache lớn gọi $3 + 21370 = 21373$ lần. Chia 4.073 s cho $2169860 - 21373 = 2148487$ lời gọi được khoảng 2 µs mỗi lời gọi. Lab không đo từng lời gọi, nên phép chia chỉ cho thấy hai số đo khớp nhau. System còn gồm page fault, việc ghi journal và các lần sync, và lab không tách các phần đó.

Phần user tăng thêm, dưới 0.5 s, chưa giải thích được. Nó không đến từ việc B-tree hỏi thêm page, vì hai cỡ cache hỏi đúng cùng 4586796 lần. Lab không đo từng hàm, nên không biết phần đó nằm ở đâu.

Ở lần đo trong Output, thời gian chờ của cache nhỏ không quá 0.458 s ở cả 7 lần chạy. Vì vậy 1125980 lần đọc cộng lại không chặn process quá 0.46 s, tức trung bình dưới 0.5 µs mỗi lần đọc, và phần lớn lần đọc không phải chờ thiết bị. Cả transaction có 6 lần sync: 4 lần sync journal, 1 lần sync thư mục và 1 lần sync file database.

> Chèn khoá ngẫu nhiên vào index lớn hơn cache biến mỗi row thành khoảng một lần đọc và một lần ghi page. Tăng `cache_size` cho transaction đó, hay nạp dữ liệu trước rồi mới `CREATE INDEX` ([btree.md](../btree/btree.md) mục 7.5).

## 7. Cache riêng cho mỗi connection

Mỗi connection có page cache riêng, kể cả khi hai connection cùng mở một file trong cùng một process. `sqlite3BtreeOpen()` chỉ tìm cấu trúc `BtShared` đã có của file khi được mở với cờ `SQLITE_OPEN_SHAREDCACHE` ([`btree.c` dòng 2594-2595](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2594-L2595)). Mặc định, mỗi connection có `BtShared`, `Pager` và page cache của riêng nó. Hình dưới so ba cách hai connection cùng đọc một file:

<p align="center">
  <img src="images/sharing_modes.svg" alt="Ba cách hai connection đọc một file. Cache riêng: mỗi connection có page cache riêng, pread64 chép page vào từng cache, ghi ở connection khác làm cả cache bị bỏ. Shared-cache: hai connection dùng một page cache chung, một Pager, khoá theo từng bảng, tranh chấp một bảng trả SQLITE_LOCKED 262. mmap_size lớn hơn 0: page cache của mỗi connection chỉ giữ page 1 và page cuối file, page 2 trở đi đọc qua vùng map, không chép, không tính hit hay miss. Bên dưới cả ba là page cache của hệ điều hành, một bản của mỗi page cho mọi connection và mọi process">
</p>

### 7.1. Cache riêng

Chương trình dưới đây mở hai connection tới cùng một file trong một process. Bảng `t` có 100 row, mỗi row một page lá. Connection 0 đọc 100 row hai lần, rồi connection 1 đọc cùng 100 row. Sau đó connection 1 sửa một row, và connection 0 đọc lại. Phần 2 mở 10 connection, mỗi connection đọc 3000 page lá của bảng `f` để làm đầy cache mặc định.

<details>
<summary>Code</summary>

```c
// Two connections to the same file in one process: each has its own page
// cache, so the second connection misses again on pages the first one has.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p7_private.c -lm -o p7_private && ./p7_private
// It creates p7.db in the current directory: t has 100 rows, f has 3000 rows,
// each row is a 3000-byte blob, so each row sits alone on a 4096-byte leaf.
// CACHE_USED is printed as a delta: its absolute value contains the size of
// the Pager allocation, which holds the path names (pager.c:4916-4929).
#define SQLITE_ENABLE_DBSTAT_VTAB 1
#include "sqlite3.c"
#include <unistd.h>

#define NCONN 10

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int dbstat(sqlite3 *db, int op, int reset) {
  int cur = -1, hi = -1;
  sqlite3_db_status(db, op, &cur, &hi, reset);
  return cur;
}

static int npage(sqlite3 *db) {
  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  return ((PCache1 *)p->pPCache->pCache)->nPage;
}

// One lookup per rowid; every sqlite3_step() is its own read transaction.
static void lookups(sqlite3_stmt *st, int lo, int hi) {
  for (int i = lo; i <= hi; i++) {
    sqlite3_bind_int(st, 1, i);
    while (sqlite3_step(st) == SQLITE_ROW) {}
    sqlite3_reset(st);
  }
}

// File change counter: big-endian 4 bytes at offset 24 of the file.
static int counter(void) {
  unsigned char b[4];
  FILE *fp = fopen("p7.db", "rb");
  fseek(fp, 24, SEEK_SET);
  if (fread(b, 1, 4, fp) != 4) b[0] = b[1] = b[2] = b[3] = 0;
  fclose(fp);
  return (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
}

static void shape(sqlite3 *db, const char *name) {
  sqlite3_stmt *st;
  char sql[160];
  snprintf(sql, sizeof sql,
           "SELECT sum(pagetype='internal'), sum(pagetype='leaf') FROM dbstat"
           " WHERE name='%s'", name);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW)
    printf("%s: %d interior pages (root included), %d leaves\n", name,
           sqlite3_column_int(st, 0), sqlite3_column_int(st, 1));
  sqlite3_finalize(st);
}

typedef struct Conn {
  sqlite3 *db;
  sqlite3_stmt *st;
  int used0;
} Conn;

static void conn_open(Conn *c, const char *table) {
  char sql[64];
  sqlite3_open("p7.db", &c->db);
  snprintf(sql, sizeof sql, "SELECT length(b) FROM %s WHERE rowid=?1", table);
  // prepare reads the schema: page 1 enters this connection's cache.
  sqlite3_prepare_v2(c->db, sql, -1, &c->st, 0);
  dbstat(c->db, SQLITE_DBSTATUS_CACHE_HIT, 1);
  dbstat(c->db, SQLITE_DBSTATUS_CACHE_MISS, 1);
  c->used0 = dbstat(c->db, SQLITE_DBSTATUS_CACHE_USED, 0);
}

static void conn_close(Conn *c) {
  sqlite3_finalize(c->st);
  sqlite3_close(c->db);
}

static void show(const char *label, Conn *c) {
  int hit = dbstat(c->db, SQLITE_DBSTATUS_CACHE_HIT, 1);
  int miss = dbstat(c->db, SQLITE_DBSTATUS_CACHE_MISS, 1);
  int d = dbstat(c->db, SQLITE_DBSTATUS_CACHE_USED, 0) - c->used0;
  printf("%-26s %4d %5d %6d %10d %6.0f\n", label, hit, miss, npage(c->db), d,
         d / 4352.0);
}

int main(void) {
  sqlite3 *db;
  Conn c[NCONN];

  unlink("p7.db");
  sqlite3_open("p7.db", &db);
  run(db, "PRAGMA page_size=4096;"
          "CREATE TABLE t(b BLOB); CREATE TABLE f(b BLOB);"
          "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<100)"
          " INSERT INTO t SELECT zeroblob(3000) FROM c;"
          "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<3000)"
          " INSERT INTO f SELECT zeroblob(3000) FROM c;");
  shape(db, "t");
  shape(db, "f");
  sqlite3_close(db);

  printf("Part 1: rowid 1..100 of t, two connections in one process\n");
  printf("%-26s %4s %5s %6s %10s %6s\n", "run", "hit", "miss", "nPage",
         "d_USED", "/4352");
  conn_open(&c[0], "t");
  conn_open(&c[1], "t");
  lookups(c[0].st, 1, 100);
  show("conn 0, run 1", &c[0]);
  lookups(c[0].st, 1, 100);
  show("conn 0, run 2", &c[0]);
  lookups(c[1].st, 1, 100);
  show("conn 1, run 1", &c[1]);
  lookups(c[1].st, 1, 100);
  show("conn 1, run 2", &c[1]);
  printf("same Pager object: %s\n",
         sqlite3BtreePager(c[0].db->aDb[0].pBt) ==
                 sqlite3BtreePager(c[1].db->aDb[0].pBt)
             ? "yes"
             : "no");
  // A write by conn 1 changes the file change counter; conn 0 sees the new
  // counter at its next read transaction and drops its whole cache. The new
  // value has another length: an UPDATE that stores the same bytes leaves
  // the page clean, so nothing is written and the counter stays.
  printf("change counter before: %d\n", counter());
  run(c[1].db, "UPDATE t SET b=zeroblob(2999) WHERE rowid=1");
  printf("change counter after:  %d\n", counter());
  dbstat(c[1].db, SQLITE_DBSTATUS_CACHE_HIT, 1);
  dbstat(c[1].db, SQLITE_DBSTATUS_CACHE_MISS, 1);
  lookups(c[0].st, 1, 100);
  show("conn 0, after conn 1 write", &c[0]);
  conn_close(&c[0]);
  conn_close(&c[1]);

  printf("\nPart 2: %d connections, each reads rowid 1..3000 of f\n", NCONN);
  printf("%-26s %4s %5s %6s %10s %6s\n", "run", "hit", "miss", "nPage",
         "d_USED", "/4352");
  long mem_before = (long)sqlite3_memory_used();
  for (int i = 0; i < NCONN; i++) conn_open(&c[i], "f");
  long mem_open = (long)sqlite3_memory_used();
  for (int i = 0; i < NCONN; i++) {
    char label[32];
    lookups(c[i].st, 1, 3000);
    snprintf(label, sizeof label, "conn %d", i);
    if (i < 2 || i == NCONN - 1) show(label, &c[i]);
  }
  long mem_full = (long)sqlite3_memory_used();
  Pager *pg = sqlite3BtreePager(c[0].db->aDb[0].pBt);
  PCache1 *c1 = (PCache1 *)pg->pPCache->pCache;
  int n = c1->nPage;
  int per_used = (int)(pg->pageSize + pg->nExtra + sizeof(PgHdr) + 5 * sizeof(void *));
  int per_real = c1->szAlloc;
  long one_used = (long)n * per_used;
  long hash = c1->nHash * 8L;
  long one_real = (long)n * per_real + hash;
  printf("one full default cache: nMax %u nPage %d nHash %u\n", c1->nMax, n,
         c1->nHash);
  printf("  by CACHE_USED: %d*%d = %ld bytes = %.2f MiB\n", n, per_used,
         one_used, one_used / 1048576.0);
  printf("  by szAlloc:    %d*%d + hash %ld = %ld bytes = %.2f MiB\n", n,
         per_real, hash, one_real, one_real / 1048576.0);
  printf("%d connections:\n", NCONN);
  printf("  by CACHE_USED: %d*%ld = %ld bytes = %.2f MiB\n", NCONN, one_used,
         NCONN * one_used, NCONN * one_used / 1048576.0);
  printf("  by szAlloc:    %d*%ld = %ld bytes = %.2f MiB\n", NCONN, one_real,
         NCONN * one_real, NCONN * one_real / 1048576.0);
  long pagers = 0;
  for (int i = 0; i < NCONN; i++)
    pagers += sqlite3MallocSize(sqlite3BtreePager(c[i].db->aDb[0].pBt));
  long open_cost = mem_open - mem_before - pagers;
  int bulk = sqlite3MallocSize(c1->pBulk);
  int la = sqlite3MallocSize(c[0].db->lookaside.pStart);
  // The bulk of 20 pages and the first 256 hash slots already exist after
  // prepare (page 1 was fetched), so the workload adds the rest.
  long rest = one_real - bulk - 256 * 8L;
  printf("  sqlite3_memory_used, workload: +%ld bytes = %.2f MiB = %d*(%ld - bulk %d - hash 2048): %s\n",
         mem_full - mem_open, (mem_full - mem_open) / 1048576.0, NCONN,
         one_real, bulk, mem_full - mem_open == NCONN * rest ? "match" : "MISMATCH");
  printf("  sqlite3_memory_used, open+prepare without the Pager objects: +%ld bytes\n",
         open_cost);
  printf("    per connection %ld = pcache bulk %d + lookaside %d + hash 2048 + other %ld\n",
         open_cost / NCONN, bulk, la, open_cost / NCONN - bulk - la - 2048);
  printf("  sqlite3_memory_used, total without the Pager objects: +%ld bytes = %.2f MiB\n",
         mem_full - mem_before - pagers,
         (mem_full - mem_before - pagers) / 1048576.0);
  for (int i = 0; i < NCONN; i++) conn_close(&c[i]);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p7_private.c -lm -o p7_private && ./p7_private
# -> t: 1 interior pages (root included), 100 leaves
# -> f: 8 interior pages (root included), 3000 leaves
# -> Part 1: rowid 1..100 of t, two connections in one process
# -> run                         hit  miss  nPage     d_USED  /4352
# -> conn 0, run 1               199   101    102     439552    101
# -> conn 0, run 2               300     0    102     439552    101
# -> conn 1, run 1               199   101    102     439552    101
# -> conn 1, run 2               300     0    102     439552    101
# -> same Pager object: no
# -> change counter before: 4
# -> change counter after:  5
# -> conn 0, after conn 1 write  198   102    102     439552    101
# ->
# -> Part 2: 10 connections, each reads rowid 1..3000 of f
# -> run                         hit  miss  nPage     d_USED  /4352
# -> conn 0                     8992  3008    482    2093312    481
# -> conn 1                     8992  3008    482    2093312    481
# -> conn 9                     8992  3008    482    2093312    481
# -> one full default cache: nMax 483 nPage 482 nHash 512
# ->   by CACHE_USED: 482*4352 = 2097664 bytes = 2.00 MiB
# ->   by szAlloc:    482*4368 + hash 4096 = 2109472 bytes = 2.01 MiB
# -> 10 connections:
# ->   by CACHE_USED: 10*2097664 = 20976640 bytes = 20.00 MiB
# ->   by szAlloc:    10*2109472 = 21094720 bytes = 20.12 MiB
# ->   sqlite3_memory_used, workload: +20200640 bytes = 19.26 MiB = 10*(2109472 - bulk 87360 - hash 2048): match
# ->   sqlite3_memory_used, open+prepare without the Pager objects: +1447720 bytes
# ->     per connection 144772 = pcache bulk 87360 + lookaside 48000 + hash 2048 + other 7364
# ->   sqlite3_memory_used, total without the Pager objects: +21648360 bytes = 20.65 MiB
```

</details>

- **Cache không dùng chung.** Lần đọc đầu của connection 1 có đúng 101 MISS như connection 0: page gốc và 100 page lá. `same Pager object: no`.
- **Một lần ghi bỏ cả cache của connection khác.** Connection 1 sửa một row và commit, file change counter từ 4 lên 5. Lần đọc sau của connection 0 có 102 MISS, nhiều hơn lần đầu một page: cả page 1 cũng phải đọc lại (mục 2.2).
- **Bộ nhớ nhân theo số connection.** Một cache mặc định đầy giữ 482 page. Mười connection như vậy giữ 4820 page: 20.00 MiB theo `CACHE_USED`, 20.12 MiB theo `szAlloc` cộng bảng băm. Tính cả bộ nhớ khác của connection, trừ struct `Pager`, là 20.65 MiB.

Cái giá của cache riêng vì vậy có bốn phần. Bộ nhớ nhân theo số connection. Page nóng (hot page), tức page được hỏi ở hầu hết lần tra như page gốc và page nhánh, được lưu một bản ở mỗi connection. Mỗi connection tự đọc đầy cache của mình (warm-up). Và ở cả rollback journal lẫn WAL, mỗi commit của một connection làm mọi connection khác mất cả cache ở read transaction kế tiếp (mục 2.2).

### 7.2. Shared-cache mode

Shared-cache mode cho nhiều connection trong một process dùng chung một page cache. [Tài liệu](https://www.sqlite.org/sharedcache.html#sqlite_shared_cache_mode) viết: *"the connections share a single data and schema cache"*. Bật nó cho từng connection bằng URI `file:<tên file>?cache=shared` và cờ `SQLITE_OPEN_URI`, hay cờ `SQLITE_OPEN_SHAREDCACHE` ([`main.c` dòng 3255-3264](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L3255-L3264)). Để giữ cô lập giữa các connection dùng chung cache, SQLite thêm lock theo từng bảng. Tài liệu viết: *"If a required table lock cannot be obtained, the query fails and SQLITE_LOCKED is returned to the caller"* ([mục 2.2](https://www.sqlite.org/sharedcache.html#table_level_locking)).

Chương trình dưới đây mở hai connection A và B bằng `cache=shared`. A đọc 100 row, rồi B đọc cùng 100 row. Sau đó A bước một lần trong một lệnh `SELECT` trên bảng `t` mà không kết thúc lệnh, và B thử sửa `t`, sửa bảng `u`, rồi thử lại sau khi A kết thúc. C là một connection riêng, không dùng `cache=shared`.

<details>
<summary>Code</summary>

```c
// Shared-cache mode: two connections opened with the URI parameter
// cache=shared use one Pager and one page cache, and serialize access with
// table-level locks (SQLITE_LOCKED_SHAREDCACHE) instead of file locks.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall p7_shared.c -lm -o p7_shared && ./p7_shared
// It creates p7s.db in the current directory: t has 100 rows of 3000 bytes
// (one leaf page per row), u has one row.
// CACHE_USED is printed as a delta: its absolute value contains the size of
// the Pager allocation, which holds the path names (pager.c:4916-4929).
#include "sqlite3.c"
#include <unistd.h>

#define SHARED_URI "file:p7s.db?cache=shared"

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

static int dbstat(sqlite3 *db, int op, int reset) {
  int cur = -1, hi = -1;
  sqlite3_db_status(db, op, &cur, &hi, reset);
  return cur;
}

static Pager *pager_of(sqlite3 *db) {
  return sqlite3BtreePager(db->aDb[0].pBt);
}

static int npage(sqlite3 *db) {
  return ((PCache1 *)pager_of(db)->pPCache->pCache)->nPage;
}

static void lookups(sqlite3_stmt *st, int lo, int hi) {
  for (int i = lo; i <= hi; i++) {
    sqlite3_bind_int(st, 1, i);
    while (sqlite3_step(st) == SQLITE_ROW) {}
    sqlite3_reset(st);
  }
}

static int used_a0, used_b0, shared_a0, shared_b0;

static void show_cache(const char *label, sqlite3 *a, sqlite3 *b) {
  printf("%-22s A: d_USED %7d d_SHARED %7d | B: d_USED %7d d_SHARED %7d | nPage %d\n",
         label, dbstat(a, SQLITE_DBSTATUS_CACHE_USED, 0) - used_a0,
         dbstat(a, SQLITE_DBSTATUS_CACHE_USED_SHARED, 0) - shared_a0,
         dbstat(b, SQLITE_DBSTATUS_CACHE_USED, 0) - used_b0,
         dbstat(b, SQLITE_DBSTATUS_CACHE_USED_SHARED, 0) - shared_b0,
         npage(a));
}

// Step a write statement once and print what it returns.
static void try_write(const char *who, sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  int rc = sqlite3_step(st);
  if (rc == SQLITE_DONE)
    printf("  %s %-44s -> rc %d (SQLITE_DONE)\n", who, sql, rc);
  else
    printf("  %s %-44s -> rc %d, extended %d, \"%s\"\n", who, sql, rc,
           sqlite3_extended_errcode(db), sqlite3_errmsg(db));
  sqlite3_finalize(st);
}

int main(void) {
  sqlite3 *a, *b, *c;
  sqlite3_stmt *la, *lb, *scan;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_URI;

  unlink("p7s.db");
  sqlite3_open("p7s.db", &a);
  run(a, "PRAGMA page_size=4096;"
         "CREATE TABLE t(b BLOB); CREATE TABLE u(v INTEGER);"
         "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<100)"
         " INSERT INTO t SELECT zeroblob(3000) FROM c;"
         "INSERT INTO u VALUES(0);");
  sqlite3_close(a);

  sqlite3_open_v2(SHARED_URI, &a, flags, 0);
  sqlite3_open_v2(SHARED_URI, &b, flags, 0);
  printf("Part 1: A and B opened with %s\n", SHARED_URI);
  printf("same Pager object: %s, connections on the BtShared: %d\n",
         pager_of(a) == pager_of(b) ? "yes" : "no",
         sqlite3BtreeConnectionCount(a->aDb[0].pBt));
  sqlite3_prepare_v2(a, "SELECT length(b) FROM t WHERE rowid=?1", -1, &la, 0);
  sqlite3_prepare_v2(b, "SELECT length(b) FROM t WHERE rowid=?1", -1, &lb, 0);
  dbstat(a, SQLITE_DBSTATUS_CACHE_HIT, 1);
  dbstat(a, SQLITE_DBSTATUS_CACHE_MISS, 1);
  used_a0 = dbstat(a, SQLITE_DBSTATUS_CACHE_USED, 0);
  used_b0 = dbstat(b, SQLITE_DBSTATUS_CACHE_USED, 0);
  shared_a0 = dbstat(a, SQLITE_DBSTATUS_CACHE_USED_SHARED, 0);
  shared_b0 = dbstat(b, SQLITE_DBSTATUS_CACHE_USED_SHARED, 0);
  show_cache("after prepare", a, b);

  lookups(la, 1, 100);
  printf("A run 1 (rowid 1..100): read from A hit %d miss %d,",
         dbstat(a, SQLITE_DBSTATUS_CACHE_HIT, 0), dbstat(a, SQLITE_DBSTATUS_CACHE_MISS, 0));
  printf(" read from B hit %d miss %d\n", dbstat(b, SQLITE_DBSTATUS_CACHE_HIT, 1),
         dbstat(b, SQLITE_DBSTATUS_CACHE_MISS, 1));
  show_cache("after A run 1", a, b);
  lookups(lb, 1, 100);
  printf("B run 1 (rowid 1..100): hit %d miss %d\n", dbstat(b, SQLITE_DBSTATUS_CACHE_HIT, 1),
         dbstat(b, SQLITE_DBSTATUS_CACHE_MISS, 1));
  show_cache("after B run 1", a, b);
  sqlite3_finalize(la);
  sqlite3_finalize(lb);

  printf("\nPart 2: table locks\n");
  sqlite3_prepare_v2(a, "SELECT rowid FROM t", -1, &scan, 0);
  int rc = sqlite3_step(scan);
  printf("A steps SELECT rowid FROM t once: rc %d (rowid %d), statement not reset\n",
         rc, sqlite3_column_int(scan, 0));
  try_write("B", b, "UPDATE t SET b=zeroblob(2999) WHERE rowid=1");
  try_write("B", b, "UPDATE u SET v=v+1");
  sqlite3_open_v2("p7s.db", &c, SQLITE_OPEN_READWRITE, 0);
  try_write("C", c, "UPDATE u SET v=v+1");
  printf("  (C is a private connection to the same file)\n");
  sqlite3_close(c);
  sqlite3_reset(scan);
  printf("A resets the SELECT\n");
  try_write("B", b, "UPDATE t SET b=zeroblob(2999) WHERE rowid=1");

  run(a, "PRAGMA read_uncommitted=1");
  rc = sqlite3_step(scan);
  printf("A sets PRAGMA read_uncommitted=1 and steps the SELECT once: rc %d (rowid %d)\n",
         rc, sqlite3_column_int(scan, 0));
  try_write("B", b, "UPDATE t SET b=zeroblob(2998) WHERE rowid=1");
  sqlite3_finalize(scan);

  sqlite3_close(b);
  sqlite3_close(a);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall p7_shared.c -lm -o p7_shared && ./p7_shared
# -> Part 1: A and B opened with file:p7s.db?cache=shared
# -> same Pager object: yes, connections on the BtShared: 2
# -> after prepare          A: d_USED       0 d_SHARED       0 | B: d_USED       0 d_SHARED       0 | nPage 1
# -> A run 1 (rowid 1..100): read from A hit 199 miss 101, read from B hit 199 miss 101
# -> after A run 1          A: d_USED  439552 d_SHARED  219776 | B: d_USED  439552 d_SHARED  219776 | nPage 102
# -> B run 1 (rowid 1..100): hit 300 miss 0
# -> after B run 1          A: d_USED  439552 d_SHARED  219776 | B: d_USED  439552 d_SHARED  219776 | nPage 102
# ->
# -> Part 2: table locks
# -> A steps SELECT rowid FROM t once: rc 100 (rowid 1), statement not reset
# ->   B UPDATE t SET b=zeroblob(2999) WHERE rowid=1  -> rc 6, extended 262, "database table is locked: t"
# ->   B UPDATE u SET v=v+1                           -> rc 101 (SQLITE_DONE)
# ->   C UPDATE u SET v=v+1                           -> rc 5, extended 5, "database is locked"
# ->   (C is a private connection to the same file)
# -> A resets the SELECT
# ->   B UPDATE t SET b=zeroblob(2999) WHERE rowid=1  -> rc 101 (SQLITE_DONE)
# -> A sets PRAGMA read_uncommitted=1 and steps the SELECT once: rc 100 (rowid 1)
# ->   B UPDATE t SET b=zeroblob(2998) WHERE rowid=1  -> rc 101 (SQLITE_DONE)
```

</details>

- **Một cache cho cả hai.** A và B dùng cùng một `Pager`. Lần đọc đầu của B có 0 MISS. `CACHE_USED` của A và của B đều là cả cache 101 page. `SQLITE_DBSTATUS_CACHE_USED_SHARED` chia đều cho hai connection: $439552 / 2 = 219776$.
- **Bộ đếm cũng dùng chung.** HIT và MISS là trường của `Pager`, nên đọc từ A hay từ B đều ra cùng số, và B reset bộ đếm thì A cũng mất số.
- **Lock theo bảng.** Khi A còn lệnh `SELECT` dở trên `t`, B sửa `t` nhận `SQLITE_LOCKED` (6), mã mở rộng `SQLITE_LOCKED_SHAREDCACHE` (262), thông báo `database table is locked: t` ([`btree.c` dòng 370-377](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L370-L377)). Cùng lúc, B sửa bảng `u` thì được. A kết thúc lệnh thì B sửa `t` được.
- **Connection riêng vẫn bị lock file chặn.** C sửa `u` và nhận `SQLITE_BUSY` (5). Lệnh của C tự commit, và commit cần EXCLUSIVE lock trên file, mà read transaction của A vẫn đang giữ SHARED lock trên file đó.
- **`read_uncommitted` bỏ lock đọc.** Với `PRAGMA read_uncommitted=1` trên A, lệnh đọc không lấy lock đọc trên bảng ([`vdbe.c` dòng 8264-8271](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L8264-L8271)), nên B sửa `t` được giữa lúc A đang đọc.

SQLite không khuyến khích mode này. [Tài liệu](https://www.sqlite.org/sharedcache.html#dontuse) viết: *"Shared-cache mode is an obsolete feature. The use of shared-cache mode is discouraged. Most use cases for shared-cache are better served by WAL mode"*. Comment của `sqlite3_enable_shared_cache()` trong `sqlite.h.in` còn mạnh hơn: *"Any use of shared cache is discouraged"* ([`sqlite.h.in` dòng 7316-7322](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L7316-L7322)).

### 7.3. Memory-mapped I/O với nhiều connection

Với `mmap_size` lớn hơn 0, page lấy từ vùng map không vào page cache của connection (mục 2.4). Mọi connection map cùng một file, nên chúng đọc chung một bản page trong page cache của kernel. Chương trình dưới đây đọc 100 row với hai connection không bật mmap và ba connection có `mmap_size=268435456`, rồi in HIT, MISS và phần `CACHE_USED` tăng thêm:

<details>
<summary>Code</summary>

```bash
# Two connections in one CLI process scan the same pages of t, first
# without mmap, then with PRAGMA mmap_size=268435456: per statement, page cache
# hits, misses and the growth of CACHE_USED ("Pager Heap Usage").
# Run with PATH set to the SQLite build:
#   bash p7_mmap.sh
# It creates p7m.db in the current directory: t has 100 rows of 3000 bytes
# (one 4096-byte leaf per row). CACHE_USED is printed relative to its value
# after the schema load ("warm"), because the absolute value contains the
# Pager allocation, which holds the path names.
set -e
rm -f p7m.db
sqlite3 p7m.db <<'EOF'
PRAGMA page_size=4096;
CREATE TABLE t(b BLOB);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<100)
INSERT INTO t SELECT zeroblob(3000) FROM c;
EOF
sqlite3 p7m.db "SELECT 'page_count ' || (SELECT page_count FROM pragma_page_count)
  || ', root of t ' || (SELECT rootpage FROM sqlite_schema WHERE name='t')
  || ', leaves ' || min(pageno) || '..' || max(pageno) FROM dbstat
  WHERE name='t' AND pagetype='leaf';
SELECT 'rightmost leaf (rowid 100): page ' || pageno FROM dbstat
  WHERE name='t' AND pagetype='leaf' ORDER BY path DESC LIMIT 1;"

# conn K MMAP_SIZE LABEL STATEMENT...: open connection K, set mmap_size,
# load the schema ("warm"), then run the statements.
conn() {
  echo ".connection $1"
  echo ".open p7m.db"
  echo "PRAGMA mmap_size=$2;"
  echo "SELECT 'conn $1 mmap $3 warm', 0;"
  shift 3
  for q in "$@"; do echo "$q"; done
}

scan="sum(length(b)) FROM t"
# Point lookups of rowid 1..99: they never touch the leaf of rowid 100.
first99="WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<99)
  SELECT 'conn 4 mmap 256M rowid 1..99', sum(length(b)) FROM c, t WHERE t.rowid=c.i;"
{
  echo ".stats on"
  conn 0 0 0 "SELECT 'conn 0 mmap 0 run 1', $scan;" "SELECT 'conn 0 mmap 0 run 2', $scan;"
  conn 1 0 0 "SELECT 'conn 1 mmap 0 run 1', $scan;" "SELECT 'conn 1 mmap 0 run 2', $scan;"
  conn 2 268435456 256M "SELECT 'conn 2 mmap 256M run 1', $scan;" \
    "SELECT 'conn 2 mmap 256M run 2', $scan;"
  conn 3 268435456 256M "SELECT 'conn 3 mmap 256M run 1', $scan;" \
    "SELECT 'conn 3 mmap 256M run 2', $scan;"
  conn 4 268435456 256M "$first99" \
    "SELECT 'conn 4 mmap 256M rowid 100', $scan WHERE rowid=100;"
} | sqlite3 | awk -F'|' '
  /^conn / { label = $1; sum = $2; next }
  /^Pager Heap Usage:/ { n = split($0, w, " "); used = w[n - 1] + 0 }
  /^Page cache hits:/ { n = split($0, w, " "); hit = w[n] }
  /^Page cache misses:/ {
    n = split($0, w, " "); miss = w[n]
    if (label == "") next
    if (label ~ /warm$/) base = used
    printf "%-28s sum %6s hit %3d miss %3d d_USED %6d = %3d*4352\n",
           label, sum, hit, miss, used - base, (used - base) / 4352
    label = ""
  }'
```

</details>

<details>
<summary>Output</summary>

```bash
bash p7_mmap.sh
# -> page_count 102, root of t 2, leaves 3..102
# -> rightmost leaf (rowid 100): page 102
# -> conn 0 mmap 0 warm           sum      0 hit   1 miss   1 d_USED      0 =   0*4352
# -> conn 0 mmap 0 run 1          sum 300000 hit   1 miss 101 d_USED 439552 = 101*4352
# -> conn 0 mmap 0 run 2          sum 300000 hit 102 miss   0 d_USED 439552 = 101*4352
# -> conn 1 mmap 0 warm           sum      0 hit   1 miss   1 d_USED      0 =   0*4352
# -> conn 1 mmap 0 run 1          sum 300000 hit   1 miss 101 d_USED 439552 = 101*4352
# -> conn 1 mmap 0 run 2          sum 300000 hit 102 miss   0 d_USED 439552 = 101*4352
# -> conn 2 mmap 256M warm        sum      0 hit   1 miss   1 d_USED      0 =   0*4352
# -> conn 2 mmap 256M run 1       sum 300000 hit   1 miss   1 d_USED   4352 =   1*4352
# -> conn 2 mmap 256M run 2       sum 300000 hit   2 miss   0 d_USED   4352 =   1*4352
# -> conn 3 mmap 256M warm        sum      0 hit   1 miss   1 d_USED      0 =   0*4352
# -> conn 3 mmap 256M run 1       sum 300000 hit   1 miss   1 d_USED   4352 =   1*4352
# -> conn 3 mmap 256M run 2       sum 300000 hit   2 miss   0 d_USED   4352 =   1*4352
# -> conn 4 mmap 256M warm        sum      0 hit   1 miss   1 d_USED      0 =   0*4352
# -> conn 4 mmap 256M rowid 1..99 sum 297000 hit   1 miss   0 d_USED      0 =   0*4352
# -> conn 4 mmap 256M rowid 100   sum   3000 hit   1 miss   1 d_USED   4352 =   1*4352
```

</details>

Connection không bật mmap giữ 101 page, $101 \cdot 4352 = 439552$ byte. Connection bật mmap chỉ thêm 1 page vào cache: page 102, page cuối file, là MISS duy nhất. Page 1 có sẵn từ lúc tải schema và luôn đi đường thường. 100 page còn lại lấy từ vùng map và không xuất hiện trong HIT hay MISS. Connection 4 xác nhận điều đó: tra row 1 tới 99 không có MISS nào, tra row 100 có đúng 1 MISS. Ảnh hưởng của mmap lên RSS và lên page cache của kernel được đo ở [mmap.md mục 11.2](../../../memory/mmap/mmap.md#112-skip-by-hash-và-mmap_size).

## 8. Ứng dụng trong MDD

**Bài toán.** MDD quét file trên thiết bị. Ở chế độ diff scan, nó chỉ quét lại file đã đổi so với lần quét trước. Kết quả của lần quét trước nằm trong hash cache, một database SQLite do backend ghi. Bảng `hashes` của nó ánh xạ digest SHA-256 32 byte của file sang một row của bảng `hash_values`, và row đó giữ kết quả quét. mdproxy, process quét file mà backend khởi động, tra digest của từng file trong hash cache để biết có cần quét lại không. Nhiều thread quét tra cùng lúc, mỗi file một lần tra. Lần tra phải nhanh, và các thread không được chờ nhau.

**Cách làm.** Mỗi thread mở một connection read-only riêng và giữ nó trong biến `thread_local`, cùng với statement đã prepare ([`database.cpp` dòng 57-74](code/mdd/database.cpp#L57-L74)). Lần tra đi hai B-tree: `hashes` theo digest, rồi `hash_values` theo rowid ([`database.cpp` dòng 49-51](code/mdd/database.cpp#L49-L51)). Code không đặt `PRAGMA cache_size`, nên mỗi connection dùng cache mặc định. Hình dưới cho thấy cấu trúc đó:

<p align="center">
  <img src="images/per_thread.svg" alt="Bốn thread, mỗi thread một connection read-only và một page cache 2000 KiB riêng. Cả bốn cache cùng chứa page 1, page gốc và page nhánh, mỗi cache một bản. Miss của cả bốn đi xuống chung một page cache của hệ điều hành">
</p>

Vì page cache thuộc về connection, các thread không dùng chung cấu trúc nào trong SQLite. Mỗi `PCache1` còn có `PGroup` riêng (mục 4.1), và mutex của nhóm khi đó là NULL ([`pcache1.c` dòng 154-156](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L154-L156)), nên pcache1 không khoá gì khi tìm hay thay page.

Chương trình dưới đây dựng một mô hình của hash cache. Schema giống hai bảng `hash_values` và `hashes` mà `HashDatabase` của backend tạo ([`database.cpp` dòng 3763-3764](../storage/code/mdd/database.cpp#L3763-L3764)), và câu tra giống câu tra của mdproxy ở trên. Page size 16384 byte cũng lấy từ backend: hằng số `kPageSize` ([`database.h` dòng 513](../storage/code/mdd/database.h#L513)) được đặt bằng `PRAGMA page_size` trước khi tạo bảng ([`database.cpp` dòng 3822](../storage/code/mdd/database.cpp#L3822)). Mỗi kết quả 1600 byte, theo cỡ khoảng 1.6 KB mà comment ở [`database.h` dòng 501](../storage/code/mdd/database.h#L501) ghi cho một kết quả scan. Số digest, 100000, là giả định của mô hình, không lấy từ sản phẩm.

Chương trình chia page của database thành sáu loại page theo vị trí trong hai B-tree: page 1, page gốc và page lá của `hashes`, page gốc, page nhánh và page lá của `hash_values`. Dòng `classes` của output in số page của mỗi loại. Mỗi lần tra hỏi đúng một page của mỗi loại, ví dụ một trong 302 page lá của `hashes`. Chương trình chạy 40000 lần tra theo ba cấu hình, với digest lấy theo seed cố định cho mỗi thread. Mỗi thread in HIT, MISS, `nMax`, số page trong cache, và số page của mỗi loại đang nằm trong cache (dòng `cached:`). Mỗi cấu hình chạy hai lần, mỗi lần với connection và thread mới. Output in bộ đếm của lần đầu, và dòng `run 2 identical to run 1` cho biết lần hai có ra đúng mọi bộ đếm đó không.

Cuối mỗi cấu hình, chương trình so số MISS với xấp xỉ Che cho cache LRU (Che approximation). Xấp xỉ này coi LRU giữ một page nếu page đó được hỏi trong $T$ lần tra gần nhất. $T$ là thời gian đặc trưng (characteristic time) của cache, đo bằng số lần tra. Digest là ngẫu nhiên, và mô hình coi mỗi page của một loại có $n$ page được hỏi với cùng xác suất $1/n$ ở mỗi lần tra. Xác suất page đó được hỏi ít nhất một lần trong $T$ lần tra khi đó là:

$$1 - \left(1 - \frac{1}{n}\right)^{T} \approx 1 - e^{-T/n}$$

Phép xấp xỉ đúng khi $n$ lớn, vì khi đó $\ln(1 - 1/n) \approx -1/n$. Đó cũng là xác suất page nằm trong cache, tức xác suất HIT khi tra loại đó. Chương trình chọn $T$ sao cho tổng số page nằm trong cache, cộng trên mọi loại, bằng số chỗ của cache. Dòng `model` của output in $T$, rồi số page nằm trong cache và xác suất HIT của từng loại, và cuối cùng số MISS dự đoán cho mỗi lần tra.

<details>
<summary>Code</summary>

```c
// Model of a hash cache read through one read-only connection per thread.
// Each connection has a private page cache: 4 threads keep the hit rate of
// 1 thread, but each of them holds its own copy of the hot pages.
// Each configuration runs twice with new connections and new threads; the
// second run prints only whether its counter lines equal those of the first.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -pthread p8_model.c -lm -o p8_model && ./p8_model
// It creates p8.db (page_size 16384, about 161 MiB) in the current directory.
// The amalgamation is included so that dbstat is compiled in and the program
// can read nMax and the cached page numbers of each connection.
#define SQLITE_ENABLE_DBSTAT_VTAB 1
#include "sqlite3.c"
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROWS 100000
#define BLOB_SIZE 1600
#define WARM 5000

static const char *lookup_sql =
    "SELECT v.codec, v.json_blob FROM hashes h "
    "JOIN hash_values v ON v.id = h.value_id WHERE h.hash = ? LIMIT 1";

static uint64_t splitmix64(uint64_t *s) {
  uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

// The 32-byte key of row id: four splitmix64 outputs seeded with id.
static void key_of(int id, unsigned char k[32]) {
  uint64_t s = (uint64_t)id;
  for (int i = 0; i < 4; i++) {
    uint64_t v = splitmix64(&s);
    memcpy(k + 8 * i, &v, 8);
  }
}

// The 1600-byte value of row id; its first 8 bytes are the id itself.
static void blob_of(int id, unsigned char *b) {
  uint64_t s = ~(uint64_t)id;
  for (int i = 0; i < BLOB_SIZE; i += 8) {
    uint64_t v = i ? splitmix64(&s) : (uint64_t)id;
    memcpy(b + i, &v, 8);
  }
}

static void run(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    printf("error: %s\n", err);
    exit(1);
  }
}

// Page classes. Every page of p8.db gets one, from dbstat.
enum { C_PAGE1, C_H_ROOT, C_H_INT, C_H_LEAF, C_V_ROOT, C_V_INT, C_V_LEAF, C_N };
static const char *class_name[C_N] = {"page1", "h.root", "h.int", "h.leaf",
                                      "v.root", "v.int", "v.leaf"};
static unsigned char *page_class;
static int npages;
static int class_pages[C_N];

static void create_db(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  unsigned char k[32], b[BLOB_SIZE];
  unlink("p8.db");
  unlink("p8.db-journal");
  sqlite3_open("p8.db", &db);
  run(db, "PRAGMA page_size=16384;"
          "CREATE TABLE hash_values(id INTEGER PRIMARY KEY, codec INTEGER NOT NULL,"
          " original_size INTEGER NOT NULL, json_blob BLOB NOT NULL);"
          "CREATE TABLE hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32),"
          " value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID;"
          "BEGIN");
  sqlite3_prepare_v2(db, "INSERT INTO hash_values VALUES(?1, 0, 1600, ?2)", -1, &st, 0);
  for (int id = 1; id <= ROWS; id++) {
    blob_of(id, b);
    sqlite3_bind_int(st, 1, id);
    sqlite3_bind_blob(st, 2, b, BLOB_SIZE, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_DONE) { printf("insert v %d failed\n", id); exit(1); }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  // Keys are inserted in id order, so they arrive in random key order.
  sqlite3_prepare_v2(db, "INSERT INTO hashes VALUES(?1, ?2, 1760000000)", -1, &st, 0);
  for (int id = 1; id <= ROWS; id++) {
    key_of(id, k);
    sqlite3_bind_blob(st, 1, k, 32, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, id);
    if (sqlite3_step(st) != SQLITE_DONE) { printf("insert h %d failed\n", id); exit(1); }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  run(db, "COMMIT");

  struct stat sb;
  stat("p8.db", &sb);
  sqlite3_prepare_v2(db, "PRAGMA page_count", -1, &st, 0);
  sqlite3_step(st);
  npages = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  printf("p8.db: %lld bytes = page_count %d x 16384\n", (long long)sb.st_size, npages);

  // dbstat path: "/" is the root, "/000/" a child of the root, and so on;
  // the level of a page is the number of '/' minus 1.
  page_class = calloc(npages + 1, 1);
  sqlite3_prepare_v2(db,
      "SELECT name, pageno, pagetype, ncell, payload,"
      " length(path) - length(replace(path, '/', '')) - 1 FROM dbstat", -1, &st, 0);
  int lv_pages[2][8] = {{0}}, lv_cells[2][8] = {{0}}, lv_overflow = 0;
  int lv_min[2][8], lv_max[2][8] = {{0}};
  long lv_payload[2][8] = {{0}};
  for (int t = 0; t < 2; t++)
    for (int l = 0; l < 8; l++) lv_min[t][l] = 1 << 30;
  int leaf_level[2] = {0, 0};
  while (sqlite3_step(st) == SQLITE_ROW) {
    const char *name = (const char *)sqlite3_column_text(st, 0);
    int pgno = sqlite3_column_int(st, 1);
    const char *type = (const char *)sqlite3_column_text(st, 2);
    int level = sqlite3_column_int(st, 5);
    int t = strcmp(name, "hashes") == 0 ? 0 : strcmp(name, "hash_values") == 0 ? 1 : -1;
    if (strcmp(type, "overflow") == 0) lv_overflow++;
    if (t < 0) {
      if (pgno != 1) { printf("unexpected page %d of %s\n", pgno, name); exit(1); }
      page_class[pgno] = C_PAGE1;
      continue;
    }
    int ncell = sqlite3_column_int(st, 3);
    lv_pages[t][level]++;
    lv_cells[t][level] += ncell;
    lv_payload[t][level] += sqlite3_column_int(st, 4);
    if (ncell < lv_min[t][level]) lv_min[t][level] = ncell;
    if (ncell > lv_max[t][level]) lv_max[t][level] = ncell;
    int leaf = strcmp(type, "leaf") == 0;
    if (leaf) leaf_level[t] = level;
    page_class[pgno] = (t ? C_V_ROOT : C_H_ROOT) + (level == 0 ? 0 : leaf ? 2 : 1);
  }
  sqlite3_finalize(st);
  printf("overflow pages: %d\n", lv_overflow);
  printf("%-12s level %6s %8s %10s %5s %5s %13s\n", "tree", "pages", "cells", "cells/page",
         "min", "max", "payload/cell");
  for (int t = 0; t < 2; t++)
    for (int l = 0; l <= leaf_level[t]; l++)
      printf("%-12s %5d %6d %8d %10.1f %5d %5d %13.1f\n", t ? "hash_values" : "hashes", l,
             lv_pages[t][l], lv_cells[t][l], (double)lv_cells[t][l] / lv_pages[t][l],
             lv_min[t][l], lv_max[t][l], (double)lv_payload[t][l] / lv_cells[t][l]);
  for (int p = 1; p <= npages; p++) class_pages[page_class[p]]++;
  printf("classes:");
  for (int c = 0; c < C_N; c++) printf(" %s %d", class_name[c], class_pages[c]);
  printf("\n");
  sqlite3_close(db);
}

typedef struct Job {
  int lookups, cache_kib;
  uint64_t seed;
  unsigned nmax_open, nmax_prep, nmax_end, npage;
  int found, hits, misses, misses_warm;
  long page_bytes;
  int in_cache[C_N];
  unsigned char *cached;  // cached[pgno] = 1 if the page is in the cache at the end
} Job;

static PCache1 *pcache1_of(sqlite3 *db) {
  return (PCache1 *)sqlite3BtreePager(db->aDb[0].pBt)->pPCache->pCache;
}

static void counters(sqlite3 *db, int *hits, int *misses) {
  int hi;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_HIT, hits, &hi, 0);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_MISS, misses, &hi, 0);
}

static void *worker(void *arg) {
  Job *j = arg;
  sqlite3 *db;
  sqlite3_stmt *st;
  unsigned char k[32];
  int hi, used = 0, h0 = 0, m0 = 0, h_warm;
  if (sqlite3_open_v2("p8.db", &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) exit(1);
  j->nmax_open = pcache1_of(db)->nMax;
  if (j->cache_kib) {
    char pragma[64];
    snprintf(pragma, sizeof pragma, "PRAGMA cache_size=-%d", j->cache_kib);
    run(db, pragma);
  }
  if (sqlite3_prepare_v2(db, lookup_sql, -1, &st, 0) != SQLITE_OK) exit(1);
  j->nmax_prep = pcache1_of(db)->nMax;
  counters(db, &h0, &m0);
  uint64_t s = j->seed;
  for (int i = 0; i < j->lookups; i++) {
    if (i == WARM) counters(db, &h_warm, &j->misses_warm);
    int id = (int)(splitmix64(&s) % ROWS) + 1;
    key_of(id, k);
    sqlite3_bind_blob(st, 1, k, 32, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
      const unsigned char *b = sqlite3_column_blob(st, 1);
      uint64_t first;
      memcpy(&first, b, 8);
      if (sqlite3_column_int(st, 0) == 0 && sqlite3_column_bytes(st, 1) == BLOB_SIZE &&
          first == (uint64_t)id)
        j->found++;
    } else if (rc != SQLITE_DONE) {
      printf("step: %s\n", sqlite3_errmsg(db));
      exit(1);
    }
    sqlite3_reset(st);
  }
  counters(db, &j->hits, &j->misses);
  j->hits -= h0;
  j->misses -= m0;
  j->misses_warm -= m0;

  PCache1 *c1 = pcache1_of(db);
  Pager *pager = sqlite3BtreePager(db->aDb[0].pBt);
  j->nmax_end = c1->nMax;
  j->npage = c1->nPage;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_USED, &used, &hi, 0);
  // CACHE_USED = per-page size * pages + sizeof(Pager allocation) + pageSize
  // (pager.c sqlite3PagerMemUsed); the Pager allocation holds path names, so
  // only the per-page part is printed.
  j->page_bytes = used - sqlite3MallocSize(pager) - pager->pageSize;
  for (unsigned i = 0; i < c1->nHash; i++)
    for (PgHdr1 *p = c1->apHash[i]; p; p = p->pNext) {
      j->in_cache[page_class[p->iKey]]++;
      j->cached[p->iKey] = 1;
    }
  sqlite3_finalize(st);
  sqlite3_close(db);
  return 0;
}

// Che approximation of an LRU cache with C slots. Every lookup touches one
// page per class level, uniformly, so a page of a class with n pages is
// touched with probability 1/n per lookup. T solves
// sum n*(1 - exp(-T/n)) = C; a page of that class is a hit with probability
// 1 - exp(-T/n).
static void model(int slots) {
  int n[C_N];
  double lo = 0, hi = 1e9, miss = 0;
  int total = 0;
  memcpy(n, class_pages, sizeof n);
  for (int c = 0; c < C_N; c++) total += n[c];
  // Classes with no pages (a tree without a middle level) are skipped.
  printf("model (Che, LRU with %d slots)", slots);
  if (total <= slots) {
    printf(", all %d pages fit: 0 misses per lookup after warm-up\n", total);
    return;
  }
  for (int it = 0; it < 200; it++) {
    double t = (lo + hi) / 2, sum = 0;
    for (int c = 0; c < C_N; c++)
      if (n[c]) sum += n[c] * (1 - exp(-t / n[c]));
    if (sum < slots) lo = t; else hi = t;
  }
  printf(": T %.1f lookups; resident pages (hit probability)\n  ", lo);
  for (int c = 0; c < C_N; c++) {
    if (!n[c]) continue;
    double ph = 1 - exp(-lo / n[c]);
    miss += 1 - ph;
    printf(" %s %.1f (%.3f)", class_name[c], n[c] * ph, ph);
  }
  printf("\n   misses/lookup %.3f\n", miss);
}

// One run of a configuration with new connections and new threads. Returns
// its counter lines (per thread, totals, distinct pages) as one string and
// the final nMax of thread 0.
static char *run_once(int threads, int lookups, int cache_kib, unsigned *nmax_end) {
  pthread_t tid[8];
  Job jobs[8];
  char *text;
  size_t len;
  FILE *out = open_memstream(&text, &len);
  for (int t = 0; t < threads; t++) {
    memset(&jobs[t], 0, sizeof jobs[t]);
    jobs[t].lookups = lookups;
    jobs[t].cache_kib = cache_kib;
    jobs[t].seed = 1000 + t;
    jobs[t].cached = calloc(npages + 1, 1);
    pthread_create(&tid[t], 0, worker, &jobs[t]);
  }
  fprintf(out, "thr nMax(open,prep,end) found   hits misses  hit%% misses<=%d miss/lk>%d nPage page_bytes\n",
          WARM, WARM);
  long th = 0, tm = 0, tf = 0, tb = 0, tn = 0;
  for (int t = 0; t < threads; t++) {
    pthread_join(tid[t], 0);
    Job *j = &jobs[t];
    fprintf(out, "%3d %5u %5u %5u  %6d %6d %6d %5.1f %11d %11.3f %5u %10ld\n", t, j->nmax_open,
            j->nmax_prep, j->nmax_end, j->found, j->hits, j->misses,
            100.0 * j->hits / (j->hits + j->misses), j->misses_warm,
            (double)(j->misses - j->misses_warm) / (lookups - WARM), j->npage, j->page_bytes);
    fprintf(out, "    cached:");
    for (int c = 0; c < C_N; c++)
      if (class_pages[c]) fprintf(out, " %s %d", class_name[c], j->in_cache[c]);
    fprintf(out, "\n");
    th += j->hits; tm += j->misses; tf += j->found; tb += j->page_bytes; tn += j->npage;
  }
  fprintf(out, "total found %ld hits %ld misses %ld hit%% %.1f fetches/lookup %.3f"
          " pages %ld page_bytes %ld = %ld per page\n", tf, th, tm, 100.0 * th / (th + tm),
          (double)(th + tm) / tf, tn, tb, tb / tn);
  if (threads > 1) {
    int distinct = 0;
    for (int p = 1; p <= npages; p++) {
      int any = 0;
      for (int t = 0; t < threads; t++) any |= jobs[t].cached[p];
      distinct += any;
    }
    fprintf(out, "distinct pages over the %d caches: %d of %ld\n", threads, distinct, tn);
  }
  for (int t = 0; t < threads; t++) free(jobs[t].cached);
  *nmax_end = jobs[0].nmax_end;
  fclose(out);
  return text;
}

static void run_config(const char *title, int threads, int lookups, int cache_kib) {
  unsigned nmax_end;
  printf("\n== %s\n", title);
  char *first = run_once(threads, lookups, cache_kib, &nmax_end);
  fputs(first, stdout);
  model(nmax_end - 1);
  char *second = run_once(threads, lookups, cache_kib, &nmax_end);
  printf("run 2 identical to run 1: %s\n", strcmp(first, second) == 0 ? "yes" : "no");
  free(first);
  free(second);
}

int main(void) {
  create_db();
  run_config("1 thread x 40000 lookups, default cache_size", 1, 40000, 0);
  run_config("4 threads x 10000 lookups, default cache_size each", 4, 10000, 0);
  run_config("4 threads x 10000 lookups, cache_size=-16000 each", 4, 10000, 16000);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -pthread p8_model.c -lm -o p8_model && ./p8_model
# -> p8.db: 168935424 bytes = page_count 10311 x 16384
# -> overflow pages: 0
# -> tree         level  pages    cells cells/page   min   max  payload/cell
# -> hashes           0      1      301      301.0   301   301          42.7
# -> hashes           1    302    99699      330.1   178   358          42.7
# -> hash_values      0      1        5        5.0     5     5           0.0
# -> hash_values      1      6     9994     1665.7  1592  1776           0.0
# -> hash_values      2  10000   100000       10.0    10    10        1608.0
# -> classes: page1 1 h.root 1 h.int 0 h.leaf 302 v.root 1 v.int 6 v.leaf 10000
# ->
# -> == 1 thread x 40000 lookups, default cache_size
# -> thr nMax(open,prep,end) found   hits misses  hit% misses<=5000 miss/lk>5000 nPage page_bytes
# ->   0   123   123   123   40000 167482  72518  69.8        9092       1.812   122    2030080
# ->     cached: page1 1 h.root 1 h.leaf 54 v.root 1 v.int 6 v.leaf 59
# -> total found 40000 hits 167482 misses 72518 hit% 69.8 fetches/lookup 6.000 pages 122 page_bytes 2030080 = 16640 per page
# -> model (Che, LRU with 122 slots): T 59.3 lookups; resident pages (hit probability)
# ->    page1 1.0 (1.000) h.root 1.0 (1.000) h.leaf 53.9 (0.178) v.root 1.0 (1.000) v.int 6.0 (1.000) v.leaf 59.1 (0.006)
# ->    misses/lookup 1.816
# -> run 2 identical to run 1: yes
# ->
# -> == 4 threads x 10000 lookups, default cache_size each
# -> thr nMax(open,prep,end) found   hits misses  hit% misses<=5000 miss/lk>5000 nPage page_bytes
# ->   0   123   123   123   10000  41832  18168  69.7        9092       1.815   122    2030080
# ->     cached: page1 1 h.root 1 h.leaf 55 v.root 1 v.int 6 v.leaf 58
# ->   1   123   123   123   10000  41890  18110  69.8        9059       1.810   122    2030080
# ->     cached: page1 1 h.root 1 h.leaf 54 v.root 1 v.int 6 v.leaf 59
# ->   2   123   123   123   10000  41838  18162  69.7        9106       1.811   122    2030080
# ->     cached: page1 1 h.root 1 h.leaf 55 v.root 1 v.int 6 v.leaf 58
# ->   3   123   123   123   10000  41854  18146  69.8        9057       1.818   122    2030080
# ->     cached: page1 1 h.root 1 h.leaf 54 v.root 1 v.int 6 v.leaf 59
# -> total found 40000 hits 167414 misses 72586 hit% 69.8 fetches/lookup 6.000 pages 488 page_bytes 8120320 = 16640 per page
# -> distinct pages over the 4 caches: 413 of 488
# -> model (Che, LRU with 122 slots): T 59.3 lookups; resident pages (hit probability)
# ->    page1 1.0 (1.000) h.root 1.0 (1.000) h.leaf 53.9 (0.178) v.root 1.0 (1.000) v.int 6.0 (1.000) v.leaf 59.1 (0.006)
# ->    misses/lookup 1.816
# -> run 2 identical to run 1: yes
# ->
# -> == 4 threads x 10000 lookups, cache_size=-16000 each
# -> thr nMax(open,prep,end) found   hits misses  hit% misses<=5000 miss/lk>5000 nPage page_bytes
# ->   0   123   991   991   10000  49675  10325  82.8        5249       1.015   990   16473600
# ->     cached: page1 1 h.root 1 h.leaf 275 v.root 1 v.int 6 v.leaf 706
# ->   1   123   991   991   10000  49532  10468  82.6        5361       1.021   990   16473600
# ->     cached: page1 1 h.root 1 h.leaf 277 v.root 1 v.int 6 v.leaf 704
# ->   2   123   991   991   10000  49632  10368  82.7        5315       1.011   990   16473600
# ->     cached: page1 1 h.root 1 h.leaf 271 v.root 1 v.int 6 v.leaf 710
# ->   3   123   991   991   10000  49592  10408  82.7        5323       1.017   990   16473600
# ->     cached: page1 1 h.root 1 h.leaf 274 v.root 1 v.int 6 v.leaf 707
# -> total found 40000 hits 198431 misses 41569 hit% 82.7 fetches/lookup 6.000 pages 3960 page_bytes 65894400 = 16640 per page
# -> distinct pages over the 4 caches: 2847 of 3960
# -> model (Che, LRU with 990 slots): T 731.9 lookups; resident pages (hit probability)
# ->    page1 1.0 (1.000) h.root 1.0 (1.000) h.leaf 275.2 (0.911) v.root 1.0 (1.000) v.int 6.0 (1.000) v.leaf 705.8 (0.071)
# ->    misses/lookup 1.018
# -> run 2 identical to run 1: yes
```

</details>

Output xác nhận mỗi lần tra hỏi đúng 6 page, một page của mỗi loại (`fetches/lookup 6.000`). `hashes` chỉ sâu 2 tầng, vì page gốc 16384 byte giữ được 301 khoá, nên nó không có page nhánh (`h.int 0`). Với page 16384 byte, cache mặc định là $\lfloor 2048000 / 16520 \rfloor = 123$ page, giữ tối đa 122 page. File đã có sẵn page size 16384, nên `nMax` là 123 ngay sau khi mở (mục 3.1).

<div align="center">

| Cấu hình | HIT | MISS | Tỉ lệ hit | Page trong cache | `CACHE_USED` của page (byte) |
|:---|---:|---:|---:|---:|---:|
| 1 thread, cache mặc định | 167482 | 72518 | 69.8% | 122 | 2030080 |
| 4 thread, cache mặc định mỗi thread | 167414 | 72586 | 69.8% | 488 | 8120320 |
| 4 thread, `cache_size=-16000` mỗi thread | 198431 | 41569 | 82.7% | 3960 | 65894400 |

</div>

Ba điều đọc được từ bảng:

- **Chia việc ra 4 thread không làm tỉ lệ hit xấu đi.** Tỉ lệ hit của cache LRU chỉ phụ thuộc số chỗ trong cache và phân bố khoá mà nó thấy. Mỗi thread có 122 chỗ và cùng phân bố khoá, nên vẫn đạt 69.8%. Thread 0 dùng cùng seed với cấu hình 1 thread, và có đúng 9092 MISS trong 5000 lần tra đầu ở cả hai cấu hình.
- **Bộ nhớ nhân đúng theo số thread, và page nóng bị lưu nhiều lần.** Bốn thread giữ 488 page, nhưng chỉ 413 page khác nhau. Page 1, hai page gốc và 6 page nhánh của `hash_values` nằm trong cả bốn cache.
- **Cache 16000 KiB giữ được gần hết `hashes`, nhưng không giữ được `hash_values`.** Mỗi cache giữ 271 tới 277 trong 302 page lá của `hashes`, nên lần tra `hashes` gần như luôn HIT. MISS còn khoảng 1.02 mỗi lần tra. Theo dòng `model`, page lá của `hash_values` chỉ HIT với xác suất 0.071, nên khoảng $1 - 0.071 = 0.929$ MISS mỗi lần tra là page lá ngẫu nhiên trong 10000 page lá của bảng này. Đổi lại, tổng bộ nhớ lên tới 65894400 byte, khoảng 62.8 MiB.

Mô hình Che cho 1.816 MISS mỗi lần tra với cache mặc định và 1.018 với cache 16000 KiB. Số đo sau 5000 lần tra đầu là 1.810-1.818 và 1.011-1.021. Cả ba cấu hình in `run 2 identical to run 1: yes`: lần chạy thứ hai, với connection và thread mới, ra đúng mọi bộ đếm của lần đầu. Mỗi thread chỉ thấy cache của riêng nó, nên thứ tự chạy giữa các thread không đổi kết quả.

## 9. Sai lầm thường gặp

- **Quên rằng `cache_size` tính theo từng connection.** Mỗi connection, và mỗi database nó attach, có cache riêng. Đặt 64 MiB cho một pool 8 connection là tới 512 MiB, không phải 64 MiB (mục 3.1 và mục 7.1).
- **Nhầm dấu của `cache_size`.** Số dương là số page, số âm mới là KiB. `PRAGMA cache_size=2000` ở page 16384 byte là khoảng 31 MiB, không phải 2 MiB (mục 3.1).
- **Đổi `page_size` mà không đặt lại `cache_size`.** Cache giữ số page đã tính với page size cũ. Từ page 4096 lên 16384 byte, cache mặc định lớn gấp 4 lần, cho tới khi đặt lại `cache_size` hay mở lại connection (mục 3.1).
- **Tưởng miss là đọc đĩa.** Trong VM đo, một miss tốn khoảng 1.3 µs khi file đã nằm trong page cache của kernel, và khoảng 42 µs khi kernel phải đọc thiết bị. Đo cả hai tầng trước khi tăng `cache_size` (mục 2.3).
- **Chờ tỉ lệ hit nhảy vọt khi tăng cache.** Với khoá ngẫu nhiên, phần page lá nằm trong cache tăng tuyến tính theo kích thước cache. Với truy cập lặp theo vòng, LRU chỉ HIT một page lá khi cache chứa được mọi page lá khác được hỏi giữa hai lần hỏi nó, tức khi khoảng cách dùng lại $d \le \texttt{nMax} - 18$. Dưới ngưỡng đó, tăng cache không thêm HIT nào trên page lá (mục 4.5).
- **Đọc `Page cache hits` và `misses` khi bật mmap.** Page lấy từ vùng map không được đếm, nên hai số này không còn mô tả việc đọc (mục 2.4).
- **Chạy transaction lớn ở rollback journal mode trong khi có reader.** Từ lần spill đầu, writer giữ EXCLUSIVE lock tới khi transaction kết thúc, và mọi reader mới nhận `SQLITE_BUSY`. Dùng WAL, hoặc tăng `cache_size` cho transaction đó (mục 5.3).
- **Tắt `cache_spill` mà không tính bộ nhớ.** Cache khi đó giữ mọi page bẩn của transaction: 2712 page, khoảng 11.3 MiB, cho một cache đặt 500 KiB. Nếu heap có giới hạn, transaction có thể thất bại với `SQLITE_NOMEM` (mục 4.6 và mục 5.4).
- **Đặt `cache_spill=N` với N là bội của 256.** Số đó bị ép về `u8` khi đọc như boolean, nên spill bị tắt thay vì có ngưỡng N. Ở mục 5.2, cả 256 và 512 đều đọc ra 0 như `OFF`, còn 257 vẫn spill với ngưỡng 257.
- **Chèn ngẫu nhiên khối lớn vào index với cache mặc định.** Page lá bị spill rồi đọc lại liên tục. Với 1 triệu khoá, số byte ghi gấp 48.85 lần file, và theo trung vị, thời gian gấp gần 4 lần. Tăng `cache_size` cho transaction đó, hay nạp dữ liệu trước rồi mới `CREATE INDEX` (mục 6).
- **Bật shared-cache mode để tiết kiệm bộ nhớ.** SQLite không khuyến khích mode này, và nó thêm lỗi `SQLITE_LOCKED` khi hai connection tranh một bảng. Muốn nhiều connection dùng chung page thì xét WAL và `mmap_size` (mục 7.2 và mục 7.3).

## 10. Tóm tắt nhanh (cheat sheet)

- **Page cache** riêng cho mỗi connection và mỗi database. Mặc định `cache_size=-2000`: 483 page ở page 4096 byte, 123 page ở page 16384 byte.
- **Số page** $= \lfloor 1024 \cdot \lvert N \rvert / (\texttt{szPage} + 136) \rfloor$ với N âm, bằng N với N dương. Cache đầy giữ $\texttt{nMax} - 1$ page.
- **Một page** tốn 4368 byte ở page 4096 byte: nội dung page, `PgHdr1` 56 byte, `MemPage` 136 byte, `PgHdr` 80 byte. `CACHE_USED` tính 4352 byte. Bộ nhớ chỉ được cấp khi có page, 20 page đầu trong một khối.
- **Miss** là một `pread64()` 4096 byte tại offset $(P - 1) \cdot 4096$. HIT không gọi hệ điều hành.
- **Cache bị bỏ hết** ở đầu read transaction nếu có connection khác đã commit, ở cả rollback journal lẫn WAL. Rollback journal nhận ra điều đó qua 16 byte ở offset 24 của file, WAL qua header của wal-index.
- **Lấy page** theo năm bước của pcache1: tra bảng băm, ghim, từ chối khi page bị ghim chạm `n90pct` và có page bẩn, dùng lại page ở cuối LRU khi cache purgeable và $\texttt{nPage} + 1 \ge \texttt{nMax}$, cấp dòng mới.
- **Thay thế page** theo LRU, chỉ cho page sạch không ai dùng. Page nhánh và page gốc được dùng liên tục nên ở lại cache.
- **Tỉ lệ hit** với khoá ngẫu nhiên: page lá HIT với xác suất bằng phần page lá cache giữ được. Với truy cập lặp theo vòng, page lá chỉ HIT khi cache chứa mọi page lá khác được hỏi giữa hai lần hỏi nó: $d \le \texttt{nMax} - 18$.
- **Page bẩn** nằm trong danh sách page bẩn, xếp theo lần dùng cuối. Commit ghi chúng theo thứ tự số page.
- **Spill** khi page bị ghim chạm 90% `nMax`. Page bị spill là page bẩn cũ nhất không ai dùng và không cần sync journal. Không có page như vậy thì lấy page bẩn cũ nhất không ai dùng, và sync journal trước khi ghi nó.
- **Lần spill đầu ở rollback journal** lấy EXCLUSIVE lock, sync journal, rồi ghi page vào file database. Reader mới bị chặn tới khi commit. **Ở WAL**, spill chỉ thêm frame chưa commit vào `-wal`.
- **Tránh spill** bằng `cache_size` đủ lớn cho transaction, hay `cache_spill=OFF` nếu chấp nhận bộ nhớ không giới hạn. Ở WAL, spill vẫn xảy ra, nhưng không lock database và không chặn reader.
- **Nhiều connection** thì bộ nhớ nhân lên, page nóng bị lưu nhiều lần, và mỗi commit làm mọi connection khác mất cả cache, ở cả rollback journal lẫn WAL.
- **Không dùng shared-cache mode.** Muốn dùng chung page giữa connection thì xét `mmap_size`.

## 11. Nguồn tham khảo

- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, các mục `cache_size`, `cache_spill`, `mmap_size`, `max_page_count` và `hard_heap_limit`. [sqlite.org](https://www.sqlite.org/pragma.html)
- SQLite, *SQLite Shared-Cache Mode*, truy cập 2026-12-08, mục 1, 1.1, 2.2 và 2.2.1 về cache dùng chung, lý do không nên dùng, lock theo bảng và read-uncommitted. [sqlite.org](https://www.sqlite.org/sharedcache.html)
- SQLite, *Memory-Mapped I/O*, truy cập 2026-12-08, phần mở đầu về `read()` và `xFetch()`. [sqlite.org](https://www.sqlite.org/mmap.html)
- SQLite, *File Locking And Concurrency In SQLite Version 3*, truy cập 2026-12-08, mục 5.0 Writing to a database file. [sqlite.org](https://www.sqlite.org/lockingv3.html#writing)
- SQLite, *Atomic Commit In SQLite*, truy cập 2026-12-08, mục 3.5, 3.7 và 3.11 về tạo, sync và xoá rollback journal, mục 6.3 Cache Spill Prior To Commit. [sqlite.org](https://www.sqlite.org/atomiccommit.html)
- SQLite, *Write-Ahead Logging*, truy cập 2026-12-08, mục 1, 2 và 2.1 về reader, writer, frame commit và checkpoint. [sqlite.org](https://www.sqlite.org/wal.html)
- SQLite, *Database File Format*, truy cập 2026-12-08, mục 1.3.6 về file change counter, mục 2.1 về record format và mục 4.1 về header của file WAL và của frame. [sqlite.org](https://www.sqlite.org/fileformat2.html)
- SQLite, *mã nguồn 3.53.4*, 2026, tag `version-3.53.4`:
  - [`pcache.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c) và [`pcache.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.h): số page của cache, cờ của page, danh sách page bẩn, `pSynced`, chọn page để spill.
  - [`pcache1.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c): dòng cache, bảng băm, danh sách LRU, năm bước lấy page, `n90pct`.
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c): `getPageNormal()`, `getPageMMap()`, `readDbPage()`, kiểm file change counter, trạng thái của pager, `pager_write()`, `pagerStress()`, `syncJournal()`, playback khi `ROLLBACK`, bộ đếm HIT, MISS, WRITE và SPILL.
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c): `sizeof(MemPage)`, page 1 bị giữ suốt transaction, cursor giữ các page trên đường xuống, ghi lại đúng các byte cũ không làm page bẩn, `balance_quick()` mở page lá mới khi chèn ở cuối, lock theo bảng của shared-cache.
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c) và [`os.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h): `pread64()`, `unixFetch()`, `fdatasync()`, sync thư mục, byte lock.
  - [`pragma.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c): `cache_size`, `cache_spill` và cách đọc boolean.
  - [`main.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c), [`vdbe.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c) và [`sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in): URI `cache=shared`, lock bảng khi `read_uncommitted`, khuyến cáo về shared cache.
  - [`wal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c): header wal-index, cách reader nhận ra commit mới và chỉ đọc tới `mxFrame`.
  - [`sqliteInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h): `SQLITE_DEFAULT_PCACHE_INITSZ` và giá trị mặc định của `synchronous`.
  - [`malloc.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c) và [`global.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c): soft heap limit, `hard_heap_limit`, `PENDING_BYTE`.
  - [`update.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/update.c) và [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c): khi nào `UPDATE` mở statement journal.
  - [`shell.c.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in): connection thử của CLI lúc khởi động, `deduceDatabaseType()`, bộ đếm của `.stats`.
  - [`tool/mkpragmatab.tcl`](https://github.com/sqlite/sqlite/blob/version-3.53.4/tool/mkpragmatab.tcl): `PRAGMA cache_size` cần tải schema trước.
- Linux kernel, *mã nguồn v6.8*, 2024: [`mm/filemap.c`](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c) và [`mm/readahead.c`](https://github.com/torvalds/linux/blob/v6.8/mm/readahead.c) về readahead khi lần đọc không có page trong page cache, [`mm/fadvise.c`](https://github.com/torvalds/linux/blob/v6.8/mm/fadvise.c) về `POSIX_FADV_DONTNEED`, [`arch/x86/entry/syscalls/syscall_64.tbl`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/syscalls/syscall_64.tbl) về số hiệu của `pread64`.
- Linux kernel, *tài liệu v6.8*, 2024: [*The /proc Filesystem*](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/proc.rst), mục 3.3 về `/proc/<pid>/io`, gồm `rchar` và `read_bytes`.
- OpenZFS, *zfs 2.2.2*, 2023: [`module/os/linux/zfs/zpl_file.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c#L589-L593) dòng 589-593, `read()` và `write()` đi qua ARC và không thêm page vào page cache của Linux.
- W. Effelsberg, T. Härder, *Principles of database buffer management*, ACM Transactions on Database Systems 9(4), trang 560-595, 1984, bài kinh điển về buffer pool trong DBMS. [doi.org](https://doi.org/10.1145/1994.2022)
- H. Che, Y. Tung, Z. Wang, *Hierarchical Web caching systems: modeling, design and experimental results*, IEEE Journal on Selected Areas in Communications 20(7), trang 1305-1314, 2002, xấp xỉ Che cho cache LRU dùng ở mục 8. [doi.org](https://doi.org/10.1109/JSAC.2002.801752)
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026: submodule `xplat` commit `ef72e483`, `client/infection/database.h` và `client/infection/database.cpp` (chép nguyên file vào [`code/mdd/`](code/mdd/)); submodule `mdd-drive-backend` commit `870dd727`, `database/database.h` và `database/database.cpp` (chép nguyên file vào [`../storage/code/mdd/`](../storage/code/mdd/)).
