# Recovery (SQLite)

> Note này đọc sau [page_cache.md](../page_cache/page_cache.md), nhất là [phần page bẩn và spill ở mục 5](../page_cache/page_cache.md#5-page-bẩn-và-spill). Ở đây là bài toán giữ cho transaction trọn vẹn khi process chết hay mất điện, và cái giá của nó. Note đặt hai cơ chế của SQLite cạnh nhau, đo mỗi mức `PRAGMA synchronous` sync mấy lần và tốn bao nhiêu, thử cấu hình nào giữ được commit khi mất điện, rồi chỉ cách chọn cấu hình (mục 3.5) và cách MDD dùng chúng (mục 5). Mỗi cơ chế có một note con: [journal.md](journal/journal.md) cho rollback journal và [wal.md](wal/wal.md) cho WAL. Thứ tự đọc là mục 1 và 2 của note này, rồi journal.md, rồi wal.md, vì wal.md so WAL với rollback journal. Mục 3 trở đi so chi phí sync và độ bền của hai cơ chế, nên đọc sau hai note con.
>
> Điều đáng ngạc nhiên nhất: thời gian một commit gần như chỉ là số lần sync có thay đổi nhân với khoảng 1.1 ms trên máy đo. Với cấu hình mặc định, commit một row gọi sync 4 lần, 3 lần trong đó có thay đổi, và tốn khoảng 3.7 ms, gần hết là thời gian sync (mục 3.2). Bỏ sync lúc commit, như `WAL` + `synchronous=NORMAL`, thì commit chỉ còn 18 µs, nhưng một lần OS crash ngay sau đó làm mất cả 200 commit vừa xong (mục 3.4).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, Intel Core Ultra 7 165H, gcc 11.4, Python 3.10, strace 5.16 và gdb 12.1. Filesystem gốc của máy đo là ZFS (OpenZFS 2.2.2) trên NVMe. Chi phí sync tùy filesystem và thiết bị, nên mọi số thời gian chỉ đúng cho cấu hình này. `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Lệnh trong note gọi CLI này theo tên, nên cần đặt nó vào PATH. Các chương trình C biên dịch thẳng amalgamation `sqlite3.c` của cùng phiên bản, với `HAVE_FDATASYNC=1` như bản CLI, nên mọi lần sync là `fdatasync()`. Nhiều chương trình `#include "sqlite3.c"` để đọc trực tiếp trạng thái bên trong pager. Hai lab ở mục 3.4 chạy trong một VM, cấu hình ghi ở mục đó. Page dài 4096 byte nếu không ghi khác. Code MDD là bản chép nguyên văn trong [`../storage/code/mdd/`](../storage/code/mdd/).

## 1. Ý chính cần nắm

> Một transaction phải vào database trọn vẹn, hoặc không để lại dấu vết gì, kể cả khi process chết hay mất điện giữa chừng. SQLite có hai cách làm việc này. Rollback journal chép bản gốc của page ra file `-journal` và sync nó trước khi ghi đè file database. Crash thì lần mở sau chép bản gốc trở lại, nên journal này là undo log. WAL ghi bản mới của page vào cuối file `-wal`, mỗi bản là một frame, và để nguyên file database tới lúc checkpoint. Checkpoint chép bản mới nhất của mỗi page từ `-wal` về file database, mặc định khi log đạt 1000 frame ([`wal_autocheckpoint`](https://www.sqlite.org/pragma.html#pragma_wal_autocheckpoint), [wal.md mục 4](wal/wal.md#4-checkpoint)). Crash thì lần mở sau giữ các frame tới commit hợp lệ cuối cùng và bỏ phần sau đó. Reader và checkpoint dùng lại các bản mới đó, nên WAL là redo log. Cả hai dựa vào thứ tự ghi và sync, và sync là phần đắt nhất của commit.

- **Là gì**: các file đi kèm file database, `-journal` ở rollback journal, `-wal` cùng `-shm` ở WAL, với định dạng có checksum và một giao thức ghi theo thứ tự cố định. Lần mở sau crash đọc các file đó để quyết định chép lại gì hay bỏ gì ([journal.md](journal/journal.md) và [wal.md](wal/wal.md)).
- **Để làm gì**: cho tính nguyên tử (atomicity) và tính bền vững (durability) của transaction, chữ A và chữ D trong ACID. Mỗi database dùng một trong hai cơ chế, tuỳ journal mode (mục 2).
- **Vì sao đắt**: mỗi điểm mà dữ liệu phải nằm trên thiết bị trước khi đi tiếp là một lần sync. Sync có thay đổi tốn khoảng 1.1 ms trên máy đo, sync không có gì để ghi chỉ vài µs (mục 3.2). Gom nhiều row vào một transaction chia chi phí đó cho mọi row (mục 4). Hạ `synchronous` thì bớt sync, nhưng có thể mất commit khi OS crash hay mất điện (mục 3.4). Ngay cả cấu hình mặc định `DELETE` + `FULL` mất commit cuối khi OS crash trong lab trên ext4, vì lệnh `unlink()` xoá journal chưa được sync. Journal mode `MEMORY` và `OFF` không có journal trên đĩa, nên chỉ cần process chết giữa transaction là database có thể hỏng ([journal.md mục 5.3](journal/journal.md#53-crash-giữa-transaction)).

## 2. Rollback journal và WAL

Một commit có thể sửa nhiều page. Crash giữa lúc ghi đè chúng có thể để lại file database có page mới lẫn page cũ. Cả hai cơ chế của SQLite tránh điều đó bằng một file log và một thứ tự ghi cố định. Ở rollback journal, bản gốc phải nằm trên đĩa trước khi file database bị ghi đè. Ở WAL, frame phải nằm trên đĩa trước khi checkpoint chép nó về file database.

Hai lời gọi hệ thống làm nên thứ tự đó. `pwrite64()` chép dữ liệu vào page cache của kernel rồi trả về ngay. `fdatasync()` chỉ trả về khi dữ liệu của file đã nằm trên thiết bị lưu trữ, và note gọi tắt nó là sync. Sync một file không bảo đảm mục nhập (directory entry) của file đó trong thư mục cũng đã nằm trên đĩa. Vì vậy SQLite sync thư mục sau khi tạo journal ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)), và lệnh xoá journal chỉ bền khi thư mục được sync thêm lần nữa (mục 3.4). `synchronous=OFF`, cùng journal mode `MEMORY` và `OFF`, bỏ một phần hay toàn bộ thứ tự này (mục 3.1, [journal.md mục 5](journal/journal.md#5-journal-mode-memory-và-off)).

<div align="center">

| Đặc điểm | Rollback journal | WAL |
|:---|:---|:---|
| File đi kèm | `-journal` | `-wal` và `-shm` |
| Log giữ | Bản gốc của page sắp bị ghi đè | Bản mới của page đã sửa, mỗi bản một frame |
| Loại log | Undo log | Redo log |
| File database bị ghi | Trong commit, hay sớm hơn khi spill | Chỉ khi checkpoint |
| Điểm commit | Journal hết hiệu lực, ở `DELETE` là lệnh `unlink()` | Commit frame, frame có commit size khác 0, được ghi vào `-wal` |
| Sync mỗi commit ở `FULL` | 4 ở `DELETE` | 1 |
| Khôi phục sau crash | Chép bản gốc từ hot journal về file database | Dựng lại wal-index từ `-wal`, bỏ các frame sau commit frame hợp lệ cuối |
| Reader lúc writer ghi | Reader đã bắt đầu thì đọc tiếp, writer chờ họ xong mới ghi được file database | Đọc snapshot lúc nó bắt đầu, trong khi writer vẫn ghi frame mới |

</div>

Bảng dùng bốn thuật ngữ của hai note con. Hot journal là journal mà một writer bỏ lại khi chết giữa transaction, và lần đọc sau dùng nó để rollback ([journal.md mục 4.1](journal/journal.md#41-điều-kiện-của-hot-journal)). Wal-index là chỉ mục trong `-shm` cho biết page nào nằm ở frame nào của `-wal` ([wal.md mục 2](wal/wal.md#2-hai-file-của-wal)). Commit frame là frame cuối của một transaction: trường commit size của nó, số page của database sau commit, khác 0 ([wal.md mục 2.2](wal/wal.md#22-frame-và-checksum)). Snapshot là trạng thái database tại commit cuối cùng lúc reader bắt đầu đọc ([wal.md mục 3](wal/wal.md#3-reader-và-read-mark)).

Điểm commit là lúc transaction được coi là xong, chưa phải lúc nó bền. Ở `DELETE`, `unlink()` chỉ bền khi thư mục được sync sau đó, và chỉ `EXTRA` làm việc này. Ở `WAL`, commit frame chỉ bền khi `-wal` được sync, và chỉ `FULL` với `EXTRA` sync lúc commit. Lab ở mục 3.4 cho thấy cả hai: OS crash ngay sau commit làm `DELETE` + `FULL` mất commit cuối, và `WAL` + `NORMAL` mất mọi commit chưa sync.

Ở rollback journal, writer giữ RESERVED lock trong lúc sửa page trong cache, và reader vẫn đọc file database. Khi cần ghi file database, writer lấy PENDING rồi EXCLUSIVE ([locking.md mục 2](../concurrency/locking/locking.md#2-năm-mức-lock)). Từ lúc có PENDING, connection mới không lấy được SHARED, nên nhận `SQLITE_BUSY` hay chờ nếu có busy timeout ([tài liệu locking, mục 3.0](https://www.sqlite.org/lockingv3.html#locking), [locking.md mục 6](../concurrency/locking/locking.md#6-sqlite_busy-và-busy-handler)).

Định dạng, các bước commit và khôi phục của rollback journal nằm ở [journal.md](journal/journal.md) mục 2 và 4. Frame, snapshot và khôi phục của WAL nằm ở [wal.md](wal/wal.md) mục 2, 3 và 6. Số sync mỗi commit đo ở mục 3.1 của note này. Cách các connection chờ nhau ở hai cơ chế nằm ở [concurrency.md mục 3](../concurrency/concurrency.md#3-reader-và-writer-ở-rollback-journal-mode) và [mục 4](../concurrency/concurrency.md#4-reader-và-writer-ở-wal-mode).

[`PRAGMA journal_mode`](https://www.sqlite.org/pragma.html#pragma_journal_mode) chọn cơ chế cho một database. Ba mode `DELETE` (mặc định), `TRUNCATE` và `PERSIST` dùng rollback journal trên đĩa, và chỉ khác ở cách làm journal hết hiệu lực ([journal.md mục 3](journal/journal.md#3-các-journal-mode)). `MEMORY` giữ journal trong RAM của process, còn `OFF` không có journal ([journal.md mục 5](journal/journal.md#5-journal-mode-memory-và-off)). `WAL` là cơ chế thứ hai.

## 3. synchronous và chi phí sync

`PRAGMA synchronous` chọn những bước nào của commit phải chờ sync. Mức càng cao thì càng nhiều sync, commit càng chậm, và càng ít dữ liệu mất khi mất điện. Process chết thì mức nào cũng không mất transaction đã commit (mục 3.4).

### 3.1. Điểm sync theo mức synchronous

Pragma nhận bốn mức: `OFF` (0), `NORMAL` (1), `FULL` (2) và `EXTRA` (3). Mặc định là `FULL` ở mọi journal mode ([`sqliteInt.h` dòng 1467-1472](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h#L1467-L1472)). `sqlite3PagerSetFlags()` đổi mức thành ba cờ của pager, và mọi quyết định sync sau đó chỉ đọc ba cờ này ([`pager.c` dòng 3662-3698](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3662-L3698)):

<div align="center">

| Mức | `noSync` | `fullSync` | `extraSync` | `walSyncFlags` |
|:---|:---:|:---:|:---:|:---|
| `OFF` (0) | 1 | 0 | 0 | `0x00` |
| `NORMAL` (1) | 0 | 0 | 0 | `0x08`: chỉ sync khi checkpoint |
| `FULL` (2) | 0 | 1 | 0 | `0x0a`: sync cả khi commit |
| `EXTRA` (3) | 0 | 1 | 1 | `0x0a` |

</div>

`walSyncFlags` gói hai giá trị. Hai bit thấp là cờ sync lúc commit, hai bit kế là cờ sync lúc checkpoint và lúc ghi header WAL ([`wal.h` dòng 25-26](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.h#L25-L26)). Hai bit thấp chỉ khác 0 khi `fullSync` bằng 1.

Chương trình dưới đây đếm lời gọi hệ thống của một lệnh `INSERT` tự commit, cho cả 6 journal mode và 4 mức. Với mỗi cặp, nó tạo database mới, đặt mode và mức, rồi chạy 101 lệnh `INSERT`. Lệnh đầu tiên, commit 0, được so riêng. Commit 1 tới 100 là trạng thái ổn định. Chương trình in một dòng đánh dấu trước mỗi lệnh, nên trace của `strace` được cắt đúng theo từng commit. Ba dòng cuối của bảng lặp lại `DELETE`, `TRUNCATE` và `PERSIST` với `locking_mode=EXCLUSIVE`.

<details>
<summary>Code</summary>

```bash
# Counts the file syscalls of one autocommit single-row INSERT for every
# journal_mode x synchronous pair (SQLite 3.53.4, unix VFS, 4096-byte pages).
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash jseq-modes.sh
#
# For each of the 24 pairs, on a fresh database: CREATE TABLE and one INSERT in
# the default DELETE mode (setup), then PRAGMA journal_mode / synchronous, then
# 101 autocommit INSERTs. The program writes a marker line to stdout before each
# INSERT, so strace output is cut per commit: commit 0 is the first commit in the
# new mode, commits 1..100 are the steady state. Built with HAVE_FDATASYNC=1 as
# the configure build of the CLI.
set -e
cat > modes.c <<'EOF'
#include "sqlite3.h"
#include <stdio.h>
#include <stdlib.h>

static void ex(sqlite3 *db, const char *sql){
  char *err = 0;
  if( sqlite3_exec(db, sql, 0, 0, &err)!=SQLITE_OK ){ printf("error: %s\n", err); exit(1); }
}
static const char *one(sqlite3 *db, const char *sql, char *buf){
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  buf[0] = 0;
  if( sqlite3_step(st)==SQLITE_ROW ) snprintf(buf, 32, "%s", sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  return buf;
}

int main(int argc, char **argv){
  sqlite3 *db; char sql[100], a[32], b[32], c[32]; int i;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  sqlite3_open("t.db", &db);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int*)0);
  ex(db, "CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT); INSERT INTO t VALUES(0, 'setup');");
  snprintf(sql, sizeof(sql), "PRAGMA journal_mode=%s", argv[1]);
  one(db, sql, a);
  snprintf(sql, sizeof(sql), "PRAGMA synchronous=%s", argv[2]);
  ex(db, sql);
  if( argc>3 ) ex(db, "PRAGMA locking_mode=EXCLUSIVE");
  printf("mode %s/%s/%s\n", a, one(db, "PRAGMA synchronous", b), one(db, "PRAGMA locking_mode", c));
  for(i=0; i<=100; i++){
    printf("@C %d\n", i);
    snprintf(sql, sizeof(sql), "INSERT INTO t VALUES(%d, printf('%%08d', %d))", i+1, i+1);
    ex(db, sql);
  }
  printf("@E\n");
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 modes.c sqlite3.c -lm -o modes
TRACE=openat,close,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,write
for m in DELETE TRUNCATE PERSIST MEMORY WAL OFF; do
  for s in OFF NORMAL FULL EXTRA; do
    mkdir run-$m-$s
    (cd run-$m-$s && strace -y -s 200 -o trace.txt -e trace=$TRACE ../modes $m $s > stdout.txt)
  done
done
for m in DELETE TRUNCATE PERSIST; do
  mkdir run-$m-FULL-x
  (cd run-$m-FULL-x && strace -y -s 200 -o trace.txt -e trace=$TRACE ../modes $m FULL x > stdout.txt)
done

python3 - <<'PY'
import os, re
from collections import Counter

KIND = {'t.db': 'db', 't.db-journal': 'jrnl', 't.db-wal': 'wal', 't.db-shm': 'shm', '.': 'dir'}

def commits(d):
    """Return the readback line and a list of per-commit syscall lists."""
    cwd = os.path.abspath(d)
    def kind(p):
        p = os.path.normpath(p)
        return 'dir' if p == cwd else KIND[os.path.basename(p)]
    out, cur, head, text = [], None, None, ''
    for line in open(os.path.join(d, 'trace.txt')):
        if line.startswith('write(1<'):
            text += re.match(r'write\(1<[^>]*>, "(.*)", \d+\)', line).group(1)
            while '\\n' in text:
                s, text = text.split('\\n', 1)
                if s.startswith('mode '): head = s
                if s.startswith('@'):
                    if cur is not None: out.append(cur)
                    cur = [] if s.startswith('@C') else None
            continue
        if cur is None or line.startswith('+++'):
            continue
        name = line.split('(', 1)[0]
        if name in ('openat', 'unlink'):
            f = kind(re.search(r'"([^"]*)"', line).group(1))
        else:
            f = kind(re.match(r'\w+\(\d+<([^>]*)>', line).group(1))
        if name in ('pread64', 'pwrite64'):
            n, off = re.search(r', (\d+), (\d+)\) += ', line).groups()
            cur.append((name, f, int(off), int(n)))
        elif name == 'ftruncate':
            cur.append((name, f, int(re.search(r', (\d+)\) += ', line).group(1))))
        else:
            cur.append((name, f))
    return head, out

def count(c):
    k = Counter()
    for e in c:
        k[e[0], e[1]] += 1
        if e[0] == 'pwrite64': k['bytes', e[1]] += e[3]
    return k

def shape(c):
    # a commit's sequence without file offsets, to compare commits with each other
    return [e[:2] + (e[3],) if e[0] in ('pread64', 'pwrite64') else e for e in c]

print('per-commit counts, steady state = commits 1..100 (all 100 compared)')
print('%-10s %-6s %-20s|%-23s|%-26s|%-16s|%-20s|%s' % ('mode', 'sync', 'readback',
      ' fdatasync jrnl dir db wal', ' jrnl open pread unlink trunc', ' pwrite jrnl db wal',
      ' bytes jrnl   db  wal', ' 100 equal | 1st=steady'))
allfsync, steady1 = 0, {}
def row(m, s, d):
    global allfsync
    head, cs = commits(d)
    assert len(cs) == 101
    steady = cs[1:]
    k = count(steady[0])
    same = all(shape(c) == shape(steady[0]) for c in steady)
    allfsync += sum(v for (n, f), v in count(sum(cs, [])).items() if n == 'fsync')
    steady1[m, s] = cs
    print('%-10s %-6s %-20s|%15d %3d %2d %3d|%10d %5d %6d %5d|%12d %2d %3d|%11d %4d %4d| %-9s | %s' % (
        m, s, head.replace('mode ', '').replace('/normal', ''),
        k['fdatasync', 'jrnl'], k['fdatasync', 'dir'], k['fdatasync', 'db'], k['fdatasync', 'wal'],
        k['openat', 'jrnl'], k['pread64', 'jrnl'], k['unlink', 'jrnl'], k['ftruncate', 'jrnl'],
        k['pwrite64', 'jrnl'], k['pwrite64', 'db'], k['pwrite64', 'wal'],
        k['bytes', 'jrnl'], k['bytes', 'db'], k['bytes', 'wal'],
        'yes' if same else 'NO', 'yes' if shape(cs[0]) == shape(steady[0]) else 'no'))
for m in ['DELETE', 'TRUNCATE', 'PERSIST', 'MEMORY', 'WAL', 'OFF']:
    for s in ['OFF', 'NORMAL', 'FULL', 'EXTRA']:
        row(m, s, 'run-%s-%s' % (m, s))
print('same with PRAGMA locking_mode=EXCLUSIVE (the journal file stays open between commits):')
for m in ['DELETE', 'TRUNCATE', 'PERSIST']:
    row(m + '-X', 'FULL', 'run-%s-FULL-x' % m)
print('fsync() calls in all 27 x 101 commits: %d' % allfsync)

def show(c):
    t = []
    for e in c:
        if e[0] in ('pread64', 'pwrite64'): t.append('%s %s %d+%d' % e)
        elif e[0] == 'ftruncate': t.append('ftruncate %s %d' % e[1:])
        else: t.append('%s %s' % e)
    return ', '.join(t)

print()
print('WAL: first commit after PRAGMA journal_mode=WAL (it creates -wal and -shm) vs commit 1')
for s in ['OFF', 'NORMAL', 'FULL', 'EXTRA']:
    cs = steady1['WAL', s]
    shm = Counter(e[0] if e[0] != 'pwrite64' else 'pwrite64 %d byte' % e[3]
                  for e in cs[0] if e[1] == 'shm')
    print('%-6s first : %s' % (s, show([e for e in cs[0] if e[1] != 'shm'])))
    print('%-6s   -shm: %s' % ('', ', '.join('%s x%d' % kv for kv in sorted(shm.items()))))
    print('%-6s steady: %s' % (s, show(cs[1])))
print()
print('Other modes: syscalls in commit 1 but not in commit 0 (multiset difference)')
for (m, s), cs in steady1.items():
    if m in ('DELETE', 'TRUNCATE', 'PERSIST', 'MEMORY', 'OFF') and shape(cs[0]) != shape(cs[1]):
        extra = Counter(shape(cs[1])) - Counter(shape(cs[0]))
        less = Counter(shape(cs[0])) - Counter(shape(cs[1]))
        print('%-10s %-6s steady has extra: %s; first has extra: %s' % (m, s,
              ', '.join('%s x%d' % (' '.join(map(str, e)), n) for e, n in sorted(extra.items())),
              ', '.join('%s x%d' % (' '.join(map(str, e)), n) for e, n in sorted(less.items())) or 'none'))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash jseq-modes.sh
# -> per-commit counts, steady state = commits 1..100 (all 100 compared)
# -> mode       sync   readback            | fdatasync jrnl dir db wal| jrnl open pread unlink trunc| pwrite jrnl db wal| bytes jrnl   db  wal| 100 equal | 1st=steady
# -> DELETE     OFF    delete/0            |              0   0  0   0|         1     0      1     0|           7  2   0|       8720 8192    0| yes       | yes
# -> DELETE     NORMAL delete/1            |              1   1  1   0|         1     1      1     0|           8  2   0|       8732 8192    0| yes       | yes
# -> DELETE     FULL   delete/2            |              2   1  1   0|         1     1      1     0|           8  2   0|       8732 8192    0| yes       | yes
# -> DELETE     EXTRA  delete/3            |              2   2  1   0|         1     1      1     0|           8  2   0|       8732 8192    0| yes       | yes
# -> TRUNCATE   OFF    truncate/0          |              0   0  0   0|         1     0      0     1|           7  2   0|       8720 8192    0| yes       | yes
# -> TRUNCATE   NORMAL truncate/1          |              1   1  1   0|         1     1      0     1|           8  2   0|       8732 8192    0| yes       | yes
# -> TRUNCATE   FULL   truncate/2          |              3   1  1   0|         1     1      0     1|           8  2   0|       8732 8192    0| yes       | yes
# -> TRUNCATE   EXTRA  truncate/3          |              3   1  1   0|         1     1      0     1|           8  2   0|       8732 8192    0| yes       | yes
# -> PERSIST    OFF    persist/0           |              0   0  0   0|         2     1      0     0|           8  2   0|       8748 8192    0| yes       | no
# -> PERSIST    NORMAL persist/1           |              2   1  1   0|         2     2      0     0|           9  2   0|       8760 8192    0| yes       | no
# -> PERSIST    FULL   persist/2           |              3   1  1   0|         2     2      0     0|           9  2   0|       8760 8192    0| yes       | no
# -> PERSIST    EXTRA  persist/3           |              3   1  1   0|         2     2      0     0|           9  2   0|       8760 8192    0| yes       | no
# -> MEMORY     OFF    memory/0            |              0   0  0   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> MEMORY     NORMAL memory/1            |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> MEMORY     FULL   memory/2            |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> MEMORY     EXTRA  memory/3            |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> WAL        OFF    wal/0               |              0   0  0   0|         0     0      0     0|           0  0   2|          0    0 4120| yes       | no
# -> WAL        NORMAL wal/1               |              0   0  0   0|         0     0      0     0|           0  0   2|          0    0 4120| yes       | no
# -> WAL        FULL   wal/2               |              0   0  0   1|         0     0      0     0|           0  0   2|          0    0 4120| yes       | no
# -> WAL        EXTRA  wal/3               |              0   0  0   1|         0     0      0     0|           0  0   2|          0    0 4120| yes       | no
# -> OFF        OFF    off/0               |              0   0  0   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> OFF        NORMAL off/1               |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> OFF        FULL   off/2               |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> OFF        EXTRA  off/3               |              0   0  1   0|         0     0      0     0|           0  2   0|          0 8192    0| yes       | yes
# -> same with PRAGMA locking_mode=EXCLUSIVE (the journal file stays open between commits):
# -> DELETE-X   FULL   delete/2/exclusive  |              3   0  1   0|         0     1      0     0|           6  1   0|       4656 4096    0| yes       | no
# -> TRUNCATE-X FULL   truncate/2/exclusive|              3   0  1   0|         0     1      0     1|           5  1   0|       4628 4096    0| yes       | no
# -> PERSIST-X  FULL   persist/2/exclusive |              3   0  1   0|         0     1      0     0|           6  1   0|       4656 4096    0| yes       | no
# -> fsync() calls in all 27 x 101 commits: 0
# ->
# -> WAL: first commit after PRAGMA journal_mode=WAL (it creates -wal and -shm) vs commit 1
# -> OFF    first : pread64 db 24+16, openat wal, pread64 db 0+4096, pread64 db 4096+4096, pwrite64 wal 0+32, pwrite64 wal 32+24, pwrite64 wal 56+4096
# ->          -shm: ftruncate x1, openat x1, pwrite64 1 byte x8
# -> OFF    steady: pwrite64 wal 4152+24, pwrite64 wal 4176+4096
# -> NORMAL first : pread64 db 24+16, openat wal, pread64 db 0+4096, pread64 db 4096+4096, pwrite64 wal 0+32, fdatasync wal, openat dir, fdatasync dir, close dir, pwrite64 wal 32+24, pwrite64 wal 56+4096
# ->          -shm: ftruncate x1, openat x1, pwrite64 1 byte x8
# -> NORMAL steady: pwrite64 wal 4152+24, pwrite64 wal 4176+4096
# -> FULL   first : pread64 db 24+16, openat wal, pread64 db 0+4096, pread64 db 4096+4096, pwrite64 wal 0+32, fdatasync wal, openat dir, fdatasync dir, close dir, pwrite64 wal 32+24, pwrite64 wal 56+4096, fdatasync wal
# ->          -shm: ftruncate x1, openat x1, pwrite64 1 byte x8
# -> FULL   steady: pwrite64 wal 4152+24, pwrite64 wal 4176+4096, fdatasync wal
# -> EXTRA  first : pread64 db 24+16, openat wal, pread64 db 0+4096, pread64 db 4096+4096, pwrite64 wal 0+32, fdatasync wal, openat dir, fdatasync dir, close dir, pwrite64 wal 32+24, pwrite64 wal 56+4096, fdatasync wal
# ->          -shm: ftruncate x1, openat x1, pwrite64 1 byte x8
# -> EXTRA  steady: pwrite64 wal 4152+24, pwrite64 wal 4176+4096, fdatasync wal
# ->
# -> Other modes: syscalls in commit 1 but not in commit 0 (multiset difference)
# -> PERSIST    OFF    steady has extra: close jrnl x1, openat jrnl x1, pread64 jrnl 1 x1; first has extra: none
# -> PERSIST    NORMAL steady has extra: close jrnl x1, openat jrnl x1, pread64 jrnl 1 x1; first has extra: none
# -> PERSIST    FULL   steady has extra: close jrnl x1, openat jrnl x1, pread64 jrnl 1 x1; first has extra: none
# -> PERSIST    EXTRA  steady has extra: close jrnl x1, openat jrnl x1, pread64 jrnl 1 x1; first has extra: none
```

</details>

Cột `100 equal: yes` nghĩa là 100 commit ổn định có cùng chuỗi lời gọi, nên mỗi số trong bảng là số của từng commit, không phải trung bình. Cột `readback` là mode và mức đọc lại sau khi đặt. Bảng dưới là tổng số sync mỗi commit, cộng từ bốn cột `fdatasync`. Mỗi dòng là một journal mode, mỗi cột là một mức `synchronous`:

<div align="center">

| `journal_mode` \ `synchronous` | `OFF` | `NORMAL` | `FULL` | `EXTRA` |
|:---|---:|---:|---:|---:|
| `DELETE` | 0 | 3 | 4 | 5 |
| `TRUNCATE` | 0 | 3 | 5 | 5 |
| `PERSIST` | 0 | 4 | 5 | 5 |
| `MEMORY` | 0 | 1 | 1 | 1 |
| `WAL` | 0 | 0 | 1 | 1 |
| `OFF` | 0 | 1 | 1 | 1 |

</div>

Mỗi cột của Output đến từ một quy tắc trong source:

- **Sync journal.** `syncJournal()` không làm gì khi `noSync` bằng 1 hay journal nằm trong RAM ([`pager.c` dòng 4344-4346](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4344-L4346)). Ngoài hai trường hợp đó, nó sync một lần trước khi ghi `nRec` nếu `fullSync` bằng 1, và một lần sau đó ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)). Vì vậy `NORMAL` sync journal 1 lần, `FULL` và `EXTRA` 2 lần. Bước kết thúc journal thêm một lần: `TRUNCATE` khi `fullSync` bằng 1 ([`pager.c` dòng 2091-2097](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2091-L2097)), `PERSIST` khi `noSync` bằng 0 ([dòng 1413-1415](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1413-L1415)).
- **Sync thư mục.** Mọi commit ở `DELETE`, `TRUNCATE` và `PERSIST` mở lại journal với `O_CREAT`. Lý do: cuối mỗi transaction, `pager_unlock()` đóng journal, trừ khi VFS báo cờ `UNDELETABLE_WHEN_OPEN` ([`pager.c` dòng 1890-1895](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1890-L1895)). Unix VFS không báo cờ này (mục 3.3). Mỗi lần mở như vậy đặt lại cờ sync thư mục ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)), nên cả `TRUNCATE` và `PERSIST`, dù giữ file journal, vẫn sync thư mục mỗi commit. Ba dòng `-X` kiểm lời giải thích này. Ở `locking_mode=EXCLUSIVE`, journal mở suốt, và cột `dir` về 0. `EXTRA` thêm một lần sync thư mục sau `unlink()`, chỉ ở `DELETE`: `pager_end_transaction()` truyền `extraSync` cho `xDelete()` ([`pager.c` dòng 2120](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2120)), và `unixDelete()` sync thư mục khi cờ này bật ([`os_unix.c` dòng 6853-6866](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6853-L6866)).
- **Sync file database.** `sqlite3PagerSync()` sync file database khi `noSync` bằng 0, ở mọi mode không phải WAL, kể cả `MEMORY` và `OFF` ([`pager.c` dòng 6451-6453](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6451-L6453)). Vì vậy `MEMORY` và `OFF` vẫn tốn 1 sync mỗi commit ở `NORMAL` trở lên.
- **Sync WAL.** `sqlite3WalFrames()` chỉ sync lúc commit khi hai bit thấp của `walSyncFlags` khác 0 ([`wal.c` dòng 4195](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4195)), tức ở `FULL` và `EXTRA`. Commit ở WAL không bao giờ sync file database. Chỉ checkpoint làm việc đó ([wal.md mục 4](wal/wal.md#4-checkpoint)).

Commit 0 khác các commit sau ở ba chỗ, đúng như cột `1st=steady`:

- **WAL.** Commit đầu tiên sau `PRAGMA journal_mode=WAL` tạo file `-wal` và `-shm`, ghi header 32 byte của WAL, rồi sync header đó cùng thư mục. Lần sync này dùng cờ checkpoint ([`wal.c` dòng 4121-4123](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4121-L4123)), nên xảy ra cả ở `NORMAL`. Ở `OFF` không có sync nào, kể cả cho mục nhập thư mục của `-wal`.
- **PERSIST.** Từ commit 1, journal cũ đã tồn tại và không rỗng. Ở đầu mỗi transaction, ngay sau khi lấy SHARED lock, SQLite mở nó chỉ đọc, đọc byte 0, rồi đóng ([journal.md mục 4.1](journal/journal.md#41-điều-kiện-của-hot-journal)). Đó là `openat`, `pread64` 1 byte và `close` thêm vào. Byte 0 bằng 0 nên journal không hot.
- **`locking_mode=EXCLUSIVE`.** Bộ đếm thay đổi ở page 1 chỉ được tăng ở commit đầu. Cờ `changeCountDone` chỉ được xoá khi bỏ lock ([`pager.c` dòng 1147](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1147)), mà connection ở chế độ này không bỏ lock. Từ commit 1, mỗi commit chỉ journal và ghi 1 page. Đó là vì sao `bytes jrnl` bằng $512 + 4104 + 12 + 28 = 4656$: header 512 byte, một record 4104 byte, 12 byte magic cùng `nRec` lúc commit ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)), và 28 byte 0 ghi lên header lúc kết thúc journal ([journal.md mục 3.1](journal/journal.md#31-cách-kết-thúc-journal)).

Dòng `fsync() calls in all 27 x 101 commits: 0` xác nhận mọi sync đều là `fdatasync()` trong bản build có `HAVE_FDATASYNC`.

### 3.2. Thời gian một commit

Trên máy đo, thời gian một commit gần bằng số lần sync có thay đổi, tức sync lúc file còn phần chưa ghi xuống thiết bị, nhân với khoảng 1.1 ms. Commit không sync lần nào, như `MEMORY` + `OFF`, chỉ tốn khoảng 20 µs. Mọi số trong mục này đo trên ZFS (OpenZFS 2.2.2) trên NVMe, chỉ đúng cho cấu hình đó.

Chương trình dưới đây đo thời gian một lệnh `INSERT` tự commit, row 100 byte, cho 10 cấu hình. Mỗi lần đo là 200 commit trên một database mới, lấy tổng thời gian chia 200. Mỗi cấu hình đo 7 lần, xen kẽ: lần 1 của mọi cấu hình, rồi lần 2, và cứ thế. Process được ghim vào CPU 2 bằng `taskset`, và Output in dòng `lscpu` của CPU đó. Máy đo không rảnh: Output in tải trung bình lúc đầu và lúc cuối, và tải 1 phút đi từ 3.26 lên 3.82. Để đếm sync mà không cần `strace`, chương trình định nghĩa lại `fdatasync` thành một hàm bọc trước khi `#include "sqlite3.c"`. Hàm bọc gọi `fstat()` để biết fd là thư mục, file database, file `-wal` hay journal, rồi đếm.

<details>
<summary>Code</summary>

```c
// Time per autocommit INSERT for ten journal_mode/synchronous configurations,
// and the fdatasync() calls each commit makes, counted by file kind.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-commit.c -lm -o timing-commit && taskset -c 2 ./timing-commit
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>

// Every fdatasync() in sqlite3.c goes through this wrapper (macro below), which
// classifies the fd with fstat(): directory, the database file, the -wal file,
// or anything else (the rollback journal). With HAVE_FDATASYNC=1 on Linux the
// unix VFS compiles no fsync() call, so fdatasync() is every sync it makes.
enum { K_JRNL, K_DIR, K_DB, K_WAL, NKIND };
static ino_t db_ino, wal_ino;
static long n_sync[NKIND];

static int counted_fdatasync(int fd) {
  struct stat st;
  int k = K_JRNL;
  if (fstat(fd, &st) == 0) {
    if (S_ISDIR(st.st_mode)) k = K_DIR;
    else if (st.st_ino == db_ino) k = K_DB;
    else if (wal_ino && st.st_ino == wal_ino) k = K_WAL;
  }
  n_sync[k]++;
  return fdatasync(fd);
}
#define fdatasync counted_fdatasync
#include "sqlite3.c"

#define NRUN 7
#define NCOMMIT 200

typedef struct { const char *name, *jmode, *sync; } Cfg;
static const Cfg cfgs[] = {
  {"DELETE+FULL", "DELETE", "FULL"},     {"DELETE+NORMAL", "DELETE", "NORMAL"},
  {"DELETE+EXTRA", "DELETE", "EXTRA"},   {"TRUNCATE+FULL", "TRUNCATE", "FULL"},
  {"PERSIST+FULL", "PERSIST", "FULL"},   {"MEMORY+FULL", "MEMORY", "FULL"},
  {"WAL+FULL", "WAL", "FULL"},           {"WAL+NORMAL", "WAL", "NORMAL"},
  {"MEMORY+OFF", "MEMORY", "OFF"},       {"OFF+OFF", "OFF", "OFF"},
};
#define NCFG ((int)(sizeof cfgs / sizeof cfgs[0]))

static double now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

// Run one SQL statement, copy the first column of the first row (if any).
static void exec1(sqlite3 *db, const char *sql, char *out, int outlen) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  int rc = sqlite3_step(st);
  if (out) {
    out[0] = 0;
    if (rc == SQLITE_ROW) snprintf(out, outlen, "%s", (const char *)sqlite3_column_text(st, 0));
  }
  while (rc == SQLITE_ROW) rc = sqlite3_step(st);
  if (rc != SQLITE_DONE) die(db, sql);
  sqlite3_finalize(st);
}

static void print_env(const char *when) {
  char buf[256];
  FILE *f = fopen("/proc/loadavg", "r");
  double l1, l5, l15;
  if (f && fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) == 3)
    printf("loadavg at %s: %.2f %.2f %.2f\n", when, l1, l5, l15);
  if (f) fclose(f);
  if (strcmp(when, "start") != 0) return;
  cpu_set_t set;
  sched_getaffinity(0, sizeof set, &set);
  int cpu = sched_getcpu();
  printf("pinned: %d CPU in affinity mask, running on CPU %d\n", CPU_COUNT(&set), cpu);
  FILE *p = popen("LC_ALL=C lscpu -e=CPU,CORE,MAXMHZ", "r");
  int line = 0;
  while (p && fgets(buf, sizeof buf, p)) {
    int c;
    if (line++ == 0 || (sscanf(buf, "%d", &c) == 1 && c == cpu)) printf("lscpu: %s", buf);
  }
  if (p) pclose(p);
  struct statfs sf;
  statfs(".", &sf);
  if (sf.f_type == 0x2fc12fc1) printf("filesystem of run directory: zfs\n");
  else printf("filesystem of run directory: f_type 0x%lx\n", (unsigned long)sf.f_type);
  printf("SQLite %s, page size 4096, unix VFS\n", sqlite3_libversion());
}

static int cmp_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Median of n values: middle element of the sorted copy (n odd here).
static double median(const double *v, int n, double *lo, double *hi) {
  double s[NRUN];
  memcpy(s, v, n * sizeof *v);
  qsort(s, n, sizeof *s, cmp_double);
  *lo = s[0];
  *hi = s[n - 1];
  return n % 2 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
}

static void unlink_db(const char *path) {
  static const char *suffix[] = {"", "-journal", "-wal", "-shm"};
  char p[96];
  for (int i = 0; i < 4; i++) {
    snprintf(p, sizeof p, "%s%s", path, suffix[i]);
    unlink(p);
  }
}

// One measurement: fresh database, table created and one warm-up row inserted
// in the target configuration, then NCOMMIT autocommit INSERTs timed together.
static double run_config(int ci, int run, long cnt[NKIND], char *readback) {
  const Cfg *c = &cfgs[ci];
  char path[64], sql[128], mode[24], sync[24];
  sqlite3 *db;
  struct stat st;
  snprintf(path, sizeof path, "a%d-%d.db", ci, run);
  unlink_db(path);
  if (sqlite3_open(path, &db) != SQLITE_OK) die(db, "open");
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int *)0);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", c->jmode);
  exec1(db, sql, mode, sizeof mode);
  snprintf(sql, sizeof sql, "PRAGMA synchronous=%s", c->sync);
  exec1(db, sql, 0, 0);
  exec1(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)", 0, 0);
  exec1(db, "INSERT INTO t(v) VALUES('warm-up')", 0, 0);
  stat(path, &st);
  db_ino = st.st_ino;
  snprintf(sql, sizeof sql, "%s-wal", path);
  wal_ino = stat(sql, &st) == 0 ? st.st_ino : 0;

  sqlite3_stmt *ins;
  char val[101];
  if (sqlite3_prepare_v2(db, "INSERT INTO t(v) VALUES(?1)", -1, &ins, 0) != SQLITE_OK) die(db, "prepare");
  memset(n_sync, 0, sizeof n_sync);
  double t0 = now_us();
  for (int i = 0; i < NCOMMIT; i++) {
    snprintf(val, sizeof val, "%08d-%091d", i, i);
    sqlite3_bind_text(ins, 1, val, 100, SQLITE_STATIC);
    if (sqlite3_step(ins) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(ins);
  }
  double t1 = now_us();
  memcpy(cnt, n_sync, sizeof n_sync);
  sqlite3_finalize(ins);
  exec1(db, "PRAGMA journal_mode", mode, sizeof mode);
  exec1(db, "PRAGMA synchronous", sync, sizeof sync);
  snprintf(readback, 64, "%s/%s", mode, sync);
  sqlite3_close(db);
  unlink_db(path);
  db_ino = wal_ino = 0;
  return (t1 - t0) / NCOMMIT;
}

int main(void) {
  static double us[NCFG][NRUN];
  static long cnt[NCFG][NRUN][NKIND];
  static char readback[NCFG][64];
  print_env("start");
  printf("%d autocommit INSERTs of a 100-byte row per measurement, %d runs, "
         "configurations interleaved (run 1 of all, then run 2, ...)\n", NCOMMIT, NRUN);
  for (int r = 0; r < NRUN; r++)
    for (int ci = 0; ci < NCFG; ci++)
      us[ci][r] = run_config(ci, r, cnt[ci][r], readback[ci]);

  printf("%-14s %-11s %-25s %s\n", "config", "readback", "fdatasync/commit", "us/commit: runs 1-7 | median [min-max]");
  int same_all = 1;
  for (int ci = 0; ci < NCFG; ci++) {
    long *k = cnt[ci][0];
    for (int r = 1; r < NRUN; r++)
      if (memcmp(cnt[ci][r], k, sizeof cnt[ci][r]) != 0) same_all = 0;
    char syncs[64];
    long tot = k[K_JRNL] + k[K_DIR] + k[K_DB] + k[K_WAL];
    snprintf(syncs, sizeof syncs, "%.2f (j %.0f d %.0f db %.0f w %.0f)", (double)tot / NCOMMIT,
             (double)k[K_JRNL] / NCOMMIT, (double)k[K_DIR] / NCOMMIT,
             (double)k[K_DB] / NCOMMIT, (double)k[K_WAL] / NCOMMIT);
    printf("%-14s %-11s %-25s", cfgs[ci].name, readback[ci], syncs);
    for (int r = 0; r < NRUN; r++) printf(" %.0f", us[ci][r]);
    double lo, hi, med = median(us[ci], NRUN, &lo, &hi);
    printf(" | %.0f [%.0f-%.0f]\n", med, lo, hi);
  }
  printf("sync counts identical in all %d runs of every configuration: %s\n", NRUN, same_all ? "yes" : "no");
  printf("sync counts are exact multiples of %d commits: ", NCOMMIT);
  int exact = 1;
  for (int ci = 0; ci < NCFG; ci++)
    for (int k = 0; k < NKIND; k++)
      if (cnt[ci][0][k] % NCOMMIT) exact = 0;
  printf("%s\n", exact ? "yes" : "no");
  print_env("end");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-commit.c -lm -o timing-commit && taskset -c 2 ./timing-commit
# -> loadavg at start: 3.26 3.27 3.13
# -> pinned: 1 CPU in affinity mask, running on CPU 2
# -> lscpu: CPU CORE    MAXMHZ
# -> lscpu:   2    1 5000.0000
# -> filesystem of run directory: zfs
# -> SQLite 3.53.4, page size 4096, unix VFS
# -> 200 autocommit INSERTs of a 100-byte row per measurement, 7 runs, configurations interleaved (run 1 of all, then run 2, ...)
# -> config         readback    fdatasync/commit          us/commit: runs 1-7 | median [min-max]
# -> DELETE+FULL    delete/2    4.00 (j 2 d 1 db 1 w 0)   3668 3767 3747 3797 3540 3548 3651 | 3668 [3540-3797]
# -> DELETE+NORMAL  delete/1    3.00 (j 1 d 1 db 1 w 0)   2454 2468 2523 2623 2435 2492 2465 | 2468 [2435-2623]
# -> DELETE+EXTRA   delete/3    5.00 (j 2 d 2 db 1 w 0)   4808 4851 4754 4943 4634 4664 4720 | 4754 [4634-4943]
# -> TRUNCATE+FULL  truncate/2  5.00 (j 3 d 1 db 1 w 0)   4658 4680 4595 4592 4542 4580 4700 | 4595 [4542-4700]
# -> PERSIST+FULL   persist/2   5.00 (j 3 d 1 db 1 w 0)   4842 4710 4731 4634 4564 4699 4619 | 4699 [4564-4842]
# -> MEMORY+FULL    memory/2    1.00 (j 0 d 0 db 1 w 0)   1202 1165 1166 1133 1125 1174 1150 | 1165 [1125-1202]
# -> WAL+FULL       wal/2       1.00 (j 0 d 0 db 0 w 1)   1150 1138 1175 1123 1126 1146 1137 | 1138 [1123-1175]
# -> WAL+NORMAL     wal/1       0.00 (j 0 d 0 db 0 w 0)   18 23 18 17 18 18 17 | 18 [17-23]
# -> MEMORY+OFF     memory/0    0.00 (j 0 d 0 db 0 w 0)   22 23 21 21 20 22 21 | 21 [20-23]
# -> OFF+OFF        off/0       0.00 (j 0 d 0 db 0 w 0)   19 19 19 19 19 19 19 | 19 [19-19]
# -> sync counts identical in all 7 runs of every configuration: yes
# -> sync counts are exact multiples of 200 commits: yes
# -> loadavg at end: 3.82 3.40 3.18
```

</details>

<div align="center">

| `journal_mode` + `synchronous` | Sync mỗi commit | µs mỗi commit, trung vị | Min-max (µs) |
|:---|---:|---:|---:|
| `DELETE` + `FULL` | 4 | 3668 | 3540-3797 |
| `DELETE` + `NORMAL` | 3 | 2468 | 2435-2623 |
| `DELETE` + `EXTRA` | 5 | 4754 | 4634-4943 |
| `TRUNCATE` + `FULL` | 5 | 4595 | 4542-4700 |
| `PERSIST` + `FULL` | 5 | 4699 | 4564-4842 |
| `MEMORY` + `FULL` | 1 | 1165 | 1125-1202 |
| `WAL` + `FULL` | 1 | 1138 | 1123-1175 |
| `WAL` + `NORMAL` | 0 | 18 | 17-23 |
| `MEMORY` + `OFF` | 0 | 21 | 20-23 |
| `OFF` + `OFF` | 0 | 19 | 19-19 |

</div>

Số sync khớp với mục 3.1 ở mọi cấu hình, và giống hệt nhau ở cả 7 lần đo. Hai cấu hình chỉ khác nhau một sync thì chênh nhau gần 1.1 ms. `DELETE` + `FULL` trừ `DELETE` + `NORMAL` là $3668 - 2468 = 1200$ µs. `WAL` + `FULL` trừ `WAL` + `NORMAL` là $1138 - 18 = 1120$ µs. Cấu hình không sync tốn 18 tới 21 µs. Một sync, 1120 tới 1200 µs theo hai hiệu trên, vì vậy đắt hơn cả phần còn lại của lệnh `INSERT` từ $1120 / 21 = 53$ tới $1200 / 18 = 67$ lần.

Có một chỗ không khớp: `DELETE` + `FULL` có 4 sync nhưng chỉ tốn gấp $3668 / 1138 = 3.22$ lần một cấu hình 1 sync. Chương trình dưới đây tìm nguyên nhân. Nó đo riêng một lần `fdatasync()` trong năm tình huống, mỗi tình huống 200 lần cho mỗi lần đo. Nó cũng đo từng lần sync bên trong commit theo vị trí, rồi so tổng với thời gian commit.

<details>
<summary>Code</summary>

```c
// Cost of one fdatasync() on the run directory's filesystem for five kinds of
// pending change, the time of each fdatasync() inside SQLite commits, and a
// model: time per commit = sum of the isolated cost of each sync + no-sync time.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-sync.c -lm -o timing-sync && taskset -c 2 ./timing-sync
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>

static double now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

// Every fdatasync() in sqlite3.c goes through this wrapper (macro below). It
// classifies the fd with fstat() (directory, database, -wal, else journal) and
// times the call. While recording is set (the timed INSERT loop only), pos is
// the index of the call within the current commit; the first commit of a
// measurement records the kind at each position and later commits must repeat it.
enum { K_JRNL, K_DIR, K_DB, K_WAL, NKIND };
static const char *kname[NKIND] = {"j", "d", "db", "w"};
#define MAXPOS 8
static ino_t db_ino, wal_ino;
static int recording, pos, npos, pos_kind[MAXPOS], seq_mismatch;
static double pos_us[MAXPOS];

static int counted_fdatasync(int fd) {
  struct stat st;
  int k = K_JRNL;
  if (fstat(fd, &st) == 0) {
    if (S_ISDIR(st.st_mode)) k = K_DIR;
    else if (st.st_ino == db_ino) k = K_DB;
    else if (wal_ino && st.st_ino == wal_ino) k = K_WAL;
  }
  double t0 = now_us();
  int rc = fdatasync(fd);
  double dt = now_us() - t0;
  if (!recording) return rc;
  if (pos < MAXPOS) {
    if (npos < 0) pos_kind[pos] = k;
    else if (pos >= npos || pos_kind[pos] != k) seq_mismatch = 1;
    pos_us[pos] += dt;
  }
  pos++;
  return rc;
}
#define fdatasync counted_fdatasync
#include "sqlite3.c"
#undef fdatasync

#define NRUN 7
#define NCALL 200
#define NCOMMIT 200

typedef struct { const char *name, *jmode, *sync; } Cfg;
static const Cfg cfgs[] = {
  {"DELETE+FULL", "DELETE", "FULL"},     {"DELETE+NORMAL", "DELETE", "NORMAL"},
  {"DELETE+EXTRA", "DELETE", "EXTRA"},   {"TRUNCATE+FULL", "TRUNCATE", "FULL"},
  {"PERSIST+FULL", "PERSIST", "FULL"},   {"MEMORY+FULL", "MEMORY", "FULL"},
  {"WAL+FULL", "WAL", "FULL"},           {"WAL+NORMAL", "WAL", "NORMAL"},
  {"MEMORY+OFF", "MEMORY", "OFF"},       {"OFF+OFF", "OFF", "OFF"},
};
#define NCFG ((int)(sizeof cfgs / sizeof cfgs[0]))
#define BASE_CFG 8 /* MEMORY+OFF: no sync, no journal file */

// Isolated sync kinds. Only the fdatasync() call is timed.
enum { S_PAGE, S_SMALL, S_DIR, S_EMPTY, S_DIRAFTER, NSKIND };
static const char *sname[NSKIND] = {
  "K1 pwrite 4096 B at offset 0 of an existing file, then fdatasync(file)",
  "K2 pwrite 12 B at offset 0 of an existing file, then fdatasync(file)",
  "K3 create a new file, then fdatasync(directory)",
  "K4 fdatasync(file) with nothing written since the last sync",
  "K5 create a new file, pwrite 4096 B, fdatasync(new file) untimed, then fdatasync(directory)",
};

static void die(const char *what) { perror(what); exit(1); }
static void die_db(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

// Mean time of one fdatasync() over NCALL calls of one kind, in microseconds.
static double sync_kind(int kind) {
  static char page[4096];
  double sum = 0;
  int dirfd = open(".", O_RDONLY | O_DIRECTORY);
  int fd = open("k.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (dirfd < 0 || fd < 0) die("open");
  memset(page, 0x5a, sizeof page);
  for (int i = 0; i < 16; i++)
    if (pwrite(fd, page, sizeof page, i * 4096) != sizeof page) die("pwrite");
  fdatasync(fd);
  fdatasync(dirfd);
  for (int i = 0; i < NCALL; i++) {
    int f = fd, target = fd;
    page[0] = (char)i;
    if (kind == S_PAGE && pwrite(fd, page, 4096, 0) != 4096) die("pwrite");
    if (kind == S_SMALL && pwrite(fd, page, 12, 0) != 12) die("pwrite");
    if (kind == S_DIR || kind == S_DIRAFTER) {
      f = open("k.new", O_RDWR | O_CREAT | O_EXCL, 0644);
      if (f < 0) die("open k.new");
      target = dirfd;
    }
    if (kind == S_DIRAFTER) {
      if (pwrite(f, page, 4096, 0) != 4096) die("pwrite");
      if (fdatasync(f) != 0) die("fdatasync");
    }
    double t0 = now_us();
    if (fdatasync(target) != 0) die("fdatasync");
    sum += now_us() - t0;
    if (kind == S_DIR || kind == S_DIRAFTER) {
      close(f);
      unlink("k.new");
    }
  }
  close(fd);
  close(dirfd);
  unlink("k.dat");
  return sum / NCALL;
}

static void exec1(sqlite3 *db, const char *sql, char *out, int outlen) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die_db(db, sql);
  int rc = sqlite3_step(st);
  if (out) {
    out[0] = 0;
    if (rc == SQLITE_ROW) snprintf(out, outlen, "%s", (const char *)sqlite3_column_text(st, 0));
  }
  while (rc == SQLITE_ROW) rc = sqlite3_step(st);
  if (rc != SQLITE_DONE) die_db(db, sql);
  sqlite3_finalize(st);
}

static void unlink_db(const char *path) {
  static const char *suffix[] = {"", "-journal", "-wal", "-shm"};
  char p[96];
  for (int i = 0; i < 4; i++) {
    snprintf(p, sizeof p, "%s%s", path, suffix[i]);
    unlink(p);
  }
}

// Same workload as timing-commit.c: fresh database, table and one warm-up row
// in the target configuration, then NCOMMIT autocommit INSERTs timed together.
// Also returns the mean time of the fdatasync() at each position of a commit.
static double run_config(int ci, int run, int *nsync, int kinds[MAXPOS], double in_us[MAXPOS], char *readback) {
  const Cfg *c = &cfgs[ci];
  char path[64], sql[128], mode[24], sync[24], val[101];
  sqlite3 *db;
  sqlite3_stmt *ins;
  struct stat st;
  snprintf(path, sizeof path, "b%d-%d.db", ci, run);
  unlink_db(path);
  if (sqlite3_open(path, &db) != SQLITE_OK) die_db(db, "open");
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int *)0);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", c->jmode);
  exec1(db, sql, 0, 0);
  snprintf(sql, sizeof sql, "PRAGMA synchronous=%s", c->sync);
  exec1(db, sql, 0, 0);
  exec1(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)", 0, 0);
  exec1(db, "INSERT INTO t(v) VALUES('warm-up')", 0, 0);
  stat(path, &st);
  db_ino = st.st_ino;
  snprintf(sql, sizeof sql, "%s-wal", path);
  wal_ino = stat(sql, &st) == 0 ? st.st_ino : 0;
  if (sqlite3_prepare_v2(db, "INSERT INTO t(v) VALUES(?1)", -1, &ins, 0) != SQLITE_OK) die_db(db, "prepare");
  memset(pos_us, 0, sizeof pos_us);
  npos = -1;
  recording = 1;
  double t0 = now_us();
  for (int i = 0; i < NCOMMIT; i++) {
    snprintf(val, sizeof val, "%08d-%091d", i, i);
    sqlite3_bind_text(ins, 1, val, 100, SQLITE_STATIC);
    pos = 0;
    if (sqlite3_step(ins) != SQLITE_DONE) die_db(db, "insert");
    sqlite3_reset(ins);
    if (npos < 0) npos = pos;
    else if (pos != npos) seq_mismatch = 1;
  }
  double t1 = now_us();
  recording = 0;
  *nsync = npos;
  for (int p = 0; p < npos && p < MAXPOS; p++) {
    kinds[p] = pos_kind[p];
    in_us[p] = pos_us[p] / NCOMMIT;
  }
  sqlite3_finalize(ins);
  exec1(db, "PRAGMA journal_mode", mode, sizeof mode);
  exec1(db, "PRAGMA synchronous", sync, sizeof sync);
  snprintf(readback, 64, "%s/%s", mode, sync);
  sqlite3_close(db);
  unlink_db(path);
  db_ino = wal_ino = 0;
  return (t1 - t0) / NCOMMIT;
}

static int cmp_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Median of n values: middle element of the sorted copy (n odd here).
static double median(const double *v, int n, double *lo, double *hi) {
  double s[NRUN];
  memcpy(s, v, n * sizeof *v);
  qsort(s, n, sizeof *s, cmp_double);
  *lo = s[0];
  *hi = s[n - 1];
  return n % 2 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
}

// Isolated kind assumed for the sync at each position. Model 1: the first
// journal sync follows appended data (K1), later journal syncs follow a small
// write or a truncate (K2), a directory sync follows a create or unlink (K3),
// database and WAL syncs follow 4 KiB page or frame writes (K1). Model 2 is
// model 1 except that a directory sync coming right after the sync of the
// journal just created in it is K5.
static int model_kind(const int *kinds, int p, int model) {
  if (kinds[p] == K_DIR)
    return model == 2 && p > 0 && kinds[p - 1] == K_JRNL ? S_DIRAFTER : S_DIR;
  if (kinds[p] == K_JRNL) {
    for (int q = 0; q < p; q++)
      if (kinds[q] == K_JRNL) return S_SMALL;
  }
  return S_PAGE;
}

static void print_env(const char *when) {
  char buf[256];
  FILE *f = fopen("/proc/loadavg", "r");
  double l1, l5, l15;
  if (f && fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) == 3)
    printf("loadavg at %s: %.2f %.2f %.2f\n", when, l1, l5, l15);
  if (f) fclose(f);
  if (strcmp(when, "start") != 0) return;
  cpu_set_t set;
  sched_getaffinity(0, sizeof set, &set);
  int cpu = sched_getcpu();
  printf("pinned: %d CPU in affinity mask, running on CPU %d\n", CPU_COUNT(&set), cpu);
  FILE *p = popen("LC_ALL=C lscpu -e=CPU,CORE,MAXMHZ", "r");
  int line = 0;
  while (p && fgets(buf, sizeof buf, p)) {
    int c;
    if (line++ == 0 || (sscanf(buf, "%d", &c) == 1 && c == cpu)) printf("lscpu: %s", buf);
  }
  if (p) pclose(p);
  struct statfs sf;
  statfs(".", &sf);
  if (sf.f_type == 0x2fc12fc1) printf("filesystem of run directory: zfs\n");
  else printf("filesystem of run directory: f_type 0x%lx\n", (unsigned long)sf.f_type);
  printf("SQLite %s, page size 4096, unix VFS\n", sqlite3_libversion());
}

int main(void) {
  static double kus[NSKIND][NRUN], us[NCFG][NRUN], in_us[NCFG][NRUN][MAXPOS];
  static int nsync[NCFG][NRUN], kinds[NCFG][NRUN][MAXPOS];
  static char readback[NCFG][64];
  double lo, hi;
  print_env("start");
  printf("each run: %d calls of each sync kind, then %d autocommit INSERTs per configuration; %d runs\n",
         NCALL, NCOMMIT, NRUN);
  for (int r = 0; r < NRUN; r++) {
    for (int k = 0; k < NSKIND; k++) kus[k][r] = sync_kind(k);
    for (int ci = 0; ci < NCFG; ci++)
      us[ci][r] = run_config(ci, r, &nsync[ci][r], kinds[ci][r], in_us[ci][r], readback[ci]);
  }

  double kmed[NSKIND];
  printf("isolated fdatasync, mean us per call in each run | median [min-max]\n");
  for (int k = 0; k < NSKIND; k++) {
    printf("%s\n   ", sname[k]);
    for (int r = 0; r < NRUN; r++) printf(" %.0f", kus[k][r]);
    kmed[k] = median(kus[k], NRUN, &lo, &hi);
    printf(" | %.0f [%.0f-%.0f]\n", kmed[k], lo, hi);
  }

  int same = !seq_mismatch;
  for (int ci = 0; ci < NCFG; ci++)
    for (int r = 1; r < NRUN; r++)
      if (nsync[ci][r] != nsync[ci][0] || memcmp(kinds[ci][r], kinds[ci][0], nsync[ci][0] * sizeof(int)) != 0)
        same = 0;
  printf("sync sequence (file kind at each position) identical in every commit of every run: %s\n",
         same ? "yes" : "no");

  double base = median(us[BASE_CFG], NRUN, &lo, &hi);
  printf("model N: predicted = sum over the commit's syncs of the median isolated cost of the\n"
         "         kind model N assigns + median us/commit of %s (%.0f us); ratio = measured/predicted\n",
         cfgs[BASE_CFG].name, base);
  printf("%-14s %-11s %-30s %6s %6s %8s %6s %6s\n", "config", "readback", "syncs file:model1[/model2]",
         "pred1", "pred2", "measured", "ratio1", "ratio2");
  for (int ci = 0; ci < NCFG; ci++) {
    int n = nsync[ci][0], *kd = kinds[ci][0];
    char seq[64] = "-";
    int off = 0;
    double pred1 = base, pred2 = base;
    for (int p = 0; p < n; p++) {
      int m1 = model_kind(kd, p, 1), m2 = model_kind(kd, p, 2);
      pred1 += kmed[m1];
      pred2 += kmed[m2];
      off += snprintf(seq + off, sizeof seq - off, "%s%s:K%d", p ? " " : "", kname[kd[p]], m1 + 1);
      if (m2 != m1) off += snprintf(seq + off, sizeof seq - off, "/K%d", m2 + 1);
    }
    double meas = median(us[ci], NRUN, &lo, &hi);
    printf("%-14s %-11s %-30s %6.0f %6.0f %8.0f %6.2f %6.2f\n", cfgs[ci].name, readback[ci], seq, pred1, pred2,
           meas, meas / pred1, meas / pred2);
  }
  printf("in-commit fdatasync: median over runs of the mean us of the call at each position;\n"
         "sum, rest: medians over runs of the sum of those means and of (us/commit - that sum)\n");
  for (int ci = 0; ci < NCFG; ci++) {
    int n = nsync[ci][0], *kd = kinds[ci][0];
    double sum_r[NRUN], rest_r[NRUN];
    for (int r = 0; r < NRUN; r++) {
      sum_r[r] = 0;
      for (int p = 0; p < n; p++) sum_r[r] += in_us[ci][r][p];
      rest_r[r] = us[ci][r] - sum_r[r];
    }
    printf("%-14s", cfgs[ci].name);
    for (int p = 0; p < n; p++) {
      double v[NRUN];
      for (int r = 0; r < NRUN; r++) v[r] = in_us[ci][r][p];
      printf(" %s %.0f", kname[kd[p]], median(v, NRUN, &lo, &hi));
    }
    printf(" | sum %.0f rest %.0f\n", median(sum_r, NRUN, &lo, &hi), median(rest_r, NRUN, &lo, &hi));
  }
  printf("measured us/commit in each run (for the medians above):\n");
  for (int ci = 0; ci < NCFG; ci++) {
    printf("%-14s", cfgs[ci].name);
    for (int r = 0; r < NRUN; r++) printf(" %.0f", us[ci][r]);
    double m = median(us[ci], NRUN, &lo, &hi);
    printf(" | %.0f [%.0f-%.0f]\n", m, lo, hi);
  }
  print_env("end");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-sync.c -lm -o timing-sync && taskset -c 2 ./timing-sync
# -> loadavg at start: 3.98 3.47 3.20
# -> pinned: 1 CPU in affinity mask, running on CPU 2
# -> lscpu: CPU CORE    MAXMHZ
# -> lscpu:   2    1 5000.0000
# -> filesystem of run directory: zfs
# -> SQLite 3.53.4, page size 4096, unix VFS
# -> each run: 200 calls of each sync kind, then 200 autocommit INSERTs per configuration; 7 runs
# -> isolated fdatasync, mean us per call in each run | median [min-max]
# -> K1 pwrite 4096 B at offset 0 of an existing file, then fdatasync(file)
# ->     1160 1069 1082 1087 1129 1085 1100 | 1087 [1069-1160]
# -> K2 pwrite 12 B at offset 0 of an existing file, then fdatasync(file)
# ->     1072 1057 1064 1100 1091 1122 1078 | 1078 [1057-1122]
# -> K3 create a new file, then fdatasync(directory)
# ->     1130 1106 1153 1096 1143 1115 1095 | 1115 [1095-1153]
# -> K4 fdatasync(file) with nothing written since the last sync
# ->     1 3 2 2 3 2 2 | 2 [1-3]
# -> K5 create a new file, pwrite 4096 B, fdatasync(new file) untimed, then fdatasync(directory)
# ->     5 5 4 10 4 4 19 | 5 [4-19]
# -> sync sequence (file kind at each position) identical in every commit of every run: yes
# -> model N: predicted = sum over the commit's syncs of the median isolated cost of the
# ->          kind model N assigns + median us/commit of MEMORY+OFF (21 us); ratio = measured/predicted
# -> config         readback    syncs file:model1[/model2]      pred1  pred2 measured ratio1 ratio2
# -> DELETE+FULL    delete/2    j:K1 d:K3/K5 j:K2 db:K1          4388   3278     3583   0.82   1.09
# -> DELETE+NORMAL  delete/1    j:K1 d:K3/K5 db:K1               3310   2199     2497   0.75   1.14
# -> DELETE+EXTRA   delete/3    j:K1 d:K3/K5 j:K2 db:K1 d:K3     5503   4392     4700   0.85   1.07
# -> TRUNCATE+FULL  truncate/2  j:K1 d:K3/K5 j:K2 db:K1 j:K2     5466   4356     4703   0.86   1.08
# -> PERSIST+FULL   persist/2   j:K1 d:K3/K5 j:K2 db:K1 j:K2     5466   4356     4677   0.86   1.07
# -> MEMORY+FULL    memory/2    db:K1                            1108   1108     1163   1.05   1.05
# -> WAL+FULL       wal/2       w:K1                             1108   1108     1142   1.03   1.03
# -> WAL+NORMAL     wal/1       -                                  21     21       18   0.86   0.86
# -> MEMORY+OFF     memory/0    -                                  21     21       21   1.00   1.00
# -> OFF+OFF        off/0       -                                  21     21       19   0.91   0.91
# -> in-commit fdatasync: median over runs of the mean us of the call at each position;
# -> sum, rest: medians over runs of the sum of those means and of (us/commit - that sum)
# -> DELETE+FULL    j 1149 d 5 j 1097 db 1119 | sum 3369 rest 197
# -> DELETE+NORMAL  j 1160 d 4 db 1122 | sum 2299 rest 197
# -> DELETE+EXTRA   j 1151 d 5 j 1092 db 1114 d 1110 | sum 4485 rest 216
# -> TRUNCATE+FULL  j 1182 d 10 j 1111 db 1126 j 1085 | sum 4554 rest 154
# -> PERSIST+FULL   j 1170 d 10 j 1108 db 1129 j 1096 | sum 4527 rest 141
# -> MEMORY+FULL    db 1126 | sum 1126 rest 34
# -> WAL+FULL       w 1113 | sum 1113 rest 26
# -> WAL+NORMAL     | sum 0 rest 18
# -> MEMORY+OFF     | sum 0 rest 21
# -> OFF+OFF        | sum 0 rest 19
# -> measured us/commit in each run (for the medians above):
# -> DELETE+FULL    3559 3611 3522 3583 3630 3773 3508 | 3583 [3508-3773]
# -> DELETE+NORMAL  2497 2553 2441 2447 2477 2590 2502 | 2497 [2441-2590]
# -> DELETE+EXTRA   4943 4652 4830 4700 4825 4676 4653 | 4700 [4652-4943]
# -> TRUNCATE+FULL  4847 4968 4647 4645 4703 4789 4541 | 4703 [4541-4968]
# -> PERSIST+FULL   4677 4641 4733 4679 4734 4604 4601 | 4677 [4601-4734]
# -> MEMORY+FULL    1180 1149 1163 1174 1200 1142 1135 | 1163 [1135-1200]
# -> WAL+FULL       1131 1150 1142 1190 1172 1115 1136 | 1142 [1115-1190]
# -> WAL+NORMAL     13 18 18 18 17 18 18 | 18 [13-18]
# -> MEMORY+OFF     13 23 21 21 21 21 20 | 21 [13-23]
# -> OFF+OFF        11 16 19 18 19 19 19 | 19 [11-19]
# -> loadavg at end: 4.00 3.54 3.24
```

</details>

Năm tình huống đo riêng cho câu trả lời:

<div align="center">

| Tình huống | Thay đổi chờ sync | µs, trung vị | Min-max (µs) |
|:---|:---|---:|---:|
| K1 | Ghi đè 4096 byte của file cũ | 1087 | 1069-1160 |
| K2 | Ghi đè 12 byte của file cũ | 1078 | 1057-1122 |
| K3 | Tạo file mới, sync thư mục | 1115 | 1095-1153 |
| K4 | Không có gì từ lần sync trước | 2 | 1-3 |
| K5 | Tạo file mới, ghi, sync file mới, rồi sync thư mục | 5 | 4-19 |

</div>

- **Sync có thay đổi tốn khoảng 1.1 ms, bất kể kích thước.** 12 byte hay 4096 byte, file hay thư mục, đều 1078 tới 1115 µs.
- **Sync không có thay đổi chỉ tốn một lời gọi hệ thống.** K4 tốn 2 µs.
- **Sync thư mục ngay sau sync của file vừa tạo gần như miễn phí.** K5 tốn 5 µs, như K4, không như K3.

Output kiểm điều này trên commit thật bằng hai mô hình. Mỗi mô hình đoán thời gian một commit bằng tổng chi phí đo riêng của từng lần sync trong commit, cộng 21 µs, thời gian một commit `MEMORY` + `OFF`. Mô hình 1 tính lần sync thư mục như K3, mô hình 2 tính như K5. Cột `ratio` là thời gian đo chia thời gian đoán. Ở năm cấu hình rollback journal, `ratio1` từ 0.75 tới 0.86, nên mô hình 1 đoán dư. `ratio2` từ 1.07 tới 1.14, nên mô hình 2 đoán thiếu, nhưng gần hơn. Phần mô hình 2 còn thiếu là thời gian ngoài sync, cột `rest` ở cuối mục.

Lý do nằm ở ZFS. `fdatasync()` trên ZFS đi vào `zfs_fsync()` ([`zpl_file.c` dòng 224](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c#L224)), và hàm này gọi `zil_commit()` ([`zfs_vnops.c` dòng 64-82](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zfs_vnops.c#L64-L82)). Tham số `syncflag` không được dùng, nên `fdatasync()` tốn như `fsync()`. Mỗi thay đổi trên filesystem được ghi thành một bản ghi log (itx). Bản ghi của thao tác tạo và xoá file mặc định là đồng bộ ([`zil.c` dòng 2247](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zil.c#L2247)), và nằm trong một danh sách chung của cả dataset ([dòng 2433-2434](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zil.c#L2433-L2434)). Mỗi lần `zil_commit()` chuyển cả danh sách đó vào lần ghi log ([dòng 2561](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zil.c#L2561)). Vì vậy lần sync đầu của journal đã ghi luôn việc tạo journal, và lần sync thư mục ngay sau đó không còn gì để ghi.

Đo theo vị trí trong commit `DELETE` + `FULL` khớp với cách giải thích này: `j 1149 d 5 j 1097 db 1119`. Ba sync có thay đổi tốn 1.1 ms mỗi lần, sync thư mục tốn 5 µs. Trong chương trình này, commit `DELETE` + `FULL` tốn 3583 µs, trong đó 3369 µs là sync, tức 94%. Sync thư mục thứ hai của `EXTRA`, sau `unlink()`, tốn 1110 µs vì việc xoá file đang chờ ghi.

`TRUNCATE` và `PERSIST` không nhanh hơn `DELETE` trên máy đo. Chúng tránh được `unlink()`, nhưng ở `FULL` lại sync journal thêm một lần (mục 3.1), và lần đó có thay đổi để ghi.

Cách tính "số sync nhân 1.1 ms" vẫn thiếu một phần. Thời gian ngoài sync, cột `rest`, là 197 µs ở `DELETE` + `FULL` nhưng chỉ 26 µs ở `WAL` + `FULL`. Phần chênh $197 - 26 = 171$ µs có thể là việc mở, ghi, đóng và xoá file journal ở mỗi commit trên ZFS, những việc `WAL` không làm. Lab không tách riêng phần này, nên đây là suy luận, không phải số đo.

### 3.3. Đặc tính thiết bị (IOCAP)

Ngoài `synchronous`, pager còn hỏi VFS file database có những đặc tính gì, qua `xDeviceCharacteristics()`. Kết quả là một tập cờ `SQLITE_IOCAP_*` ([`sqlite.h.in` dòng 640-657](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L640-L657)). Ba cờ đổi cách commit:

- **`SAFE_APPEND`** (`0x200`): khi ghi nối vào cuối file, dữ liệu được ghi trước, kích thước file tăng sau. Sau mất điện, phần nối thêm không thể là rác.
- **`SEQUENTIAL`** (`0x400`): dữ liệu lên đĩa đúng thứ tự các lần ghi.
- **`POWERSAFE_OVERWRITE`** (`0x1000`): ghi một vùng byte không làm đổi byte nào ngoài vùng đó ([journal.md mục 2.1](journal/journal.md#21-cấu-trúc-file-journal)).

Chương trình dưới đây in cờ và sector size mà unix VFS báo cho một file database. Rồi nó chạy một lệnh `INSERT` ở `DELETE` + `FULL` qua một VFS shim cộng thêm `SAFE_APPEND` hay `SEQUENTIAL` vào cờ thật, và so trace với bản mặc định. Phần `psow0` mở file bằng `file:t.db?psow=0`.

<details>
<summary>Code</summary>

```bash
# Shows the device characteristics (IOCAP flags) and sector sizes the unix VFS
# reports for a database file, and how the commit of one autocommit INSERT
# (journal_mode=DELETE, synchronous=FULL) changes when a VFS shim adds
# SQLITE_IOCAP_SAFE_APPEND or SQLITE_IOCAP_SEQUENTIAL, or when psow=0.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash jseq-iocap.sh
#
# The shim wraps the default unix VFS, forwards every call, ORs the flags given
# on the command line into xDeviceCharacteristics, and prints a decode of each
# journal header write. strace records the syscalls of the measured INSERT.
set -e
cat > iocap.c <<'EOF'
#include "sqlite3.c"

static Pager *gp;
static int on;
static unsigned extra;
static sqlite3_vfs *real;
static sqlite3_vfs shim_vfs;

static u32 get4(const u8 *p){ return ((u32)p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3]; }

typedef struct ShimFile { sqlite3_file base; int isJ; sqlite3_file *r; } ShimFile;
#define R(f) (((ShimFile*)(f))->r)

static int xClose(sqlite3_file *f){ return R(f)->pMethods->xClose(R(f)); }
static int xRead(sqlite3_file *f, void *p, int n, sqlite3_int64 o){ return R(f)->pMethods->xRead(R(f), p, n, o); }
static int xWrite(sqlite3_file *f, const void *p, int n, sqlite3_int64 o){
  const u8 *a = p;
  if( on && ((ShimFile*)f)->isJ && o==gp->journalHdr && (n==12 || n>=28) ){
    printf("@H magic %08x.., nRec %08x%s\n", get4(a), get4(a+8),
           n>=28 ? " (first write)" : " (rewrite)");
  }
  return R(f)->pMethods->xWrite(R(f), p, n, o);
}
static int xTruncate(sqlite3_file *f, sqlite3_int64 s){ return R(f)->pMethods->xTruncate(R(f), s); }
static int xSync(sqlite3_file *f, int fl){ return R(f)->pMethods->xSync(R(f), fl); }
static int xFileSize(sqlite3_file *f, sqlite3_int64 *p){ return R(f)->pMethods->xFileSize(R(f), p); }
static int xLock(sqlite3_file *f, int l){ return R(f)->pMethods->xLock(R(f), l); }
static int xUnlock(sqlite3_file *f, int l){ return R(f)->pMethods->xUnlock(R(f), l); }
static int xCheckReservedLock(sqlite3_file *f, int *p){ return R(f)->pMethods->xCheckReservedLock(R(f), p); }
static int xFileControl(sqlite3_file *f, int op, void *p){ return R(f)->pMethods->xFileControl(R(f), op, p); }
static int xSectorSize(sqlite3_file *f){ return R(f)->pMethods->xSectorSize(R(f)); }
static int xDeviceCharacteristics(sqlite3_file *f){
  return R(f)->pMethods->xDeviceCharacteristics(R(f)) | (int)extra;
}
static int xShmMap(sqlite3_file *f, int i, int s, int e, void volatile **pp){ return R(f)->pMethods->xShmMap(R(f), i, s, e, pp); }
static int xShmLock(sqlite3_file *f, int o, int n, int fl){ return R(f)->pMethods->xShmLock(R(f), o, n, fl); }
static void xShmBarrier(sqlite3_file *f){ R(f)->pMethods->xShmBarrier(R(f)); }
static int xShmUnmap(sqlite3_file *f, int d){ return R(f)->pMethods->xShmUnmap(R(f), d); }
static int xFetch(sqlite3_file *f, sqlite3_int64 o, int n, void **pp){ return R(f)->pMethods->xFetch(R(f), o, n, pp); }
static int xUnfetch(sqlite3_file *f, sqlite3_int64 o, void *p){ return R(f)->pMethods->xUnfetch(R(f), o, p); }
static const sqlite3_io_methods shim_io = { 3, xClose, xRead, xWrite, xTruncate,
  xSync, xFileSize, xLock, xUnlock, xCheckReservedLock, xFileControl, xSectorSize,
  xDeviceCharacteristics, xShmMap, xShmLock, xShmBarrier, xShmUnmap, xFetch, xUnfetch };

static int vOpen(sqlite3_vfs *v, sqlite3_filename z, sqlite3_file *f, int fl, int *o){
  ShimFile *s = (ShimFile*)f; int rc; (void)v;
  s->r = (sqlite3_file*)&s[1];
  s->isJ = (fl & SQLITE_OPEN_MAIN_JOURNAL)!=0;
  rc = real->xOpen(real, z, s->r, fl, o);
  s->base.pMethods = s->r->pMethods ? &shim_io : 0;
  return rc;
}

static void flags(const char *label, int dc){
  static const struct { int bit; const char *name; } a[] = {
    {SQLITE_IOCAP_ATOMIC, "ATOMIC"}, {SQLITE_IOCAP_SAFE_APPEND, "SAFE_APPEND"},
    {SQLITE_IOCAP_SEQUENTIAL, "SEQUENTIAL"},
    {SQLITE_IOCAP_UNDELETABLE_WHEN_OPEN, "UNDELETABLE_WHEN_OPEN"},
    {SQLITE_IOCAP_POWERSAFE_OVERWRITE, "POWERSAFE_OVERWRITE"},
    {SQLITE_IOCAP_IMMUTABLE, "IMMUTABLE"}, {SQLITE_IOCAP_BATCH_ATOMIC, "BATCH_ATOMIC"},
    {SQLITE_IOCAP_SUBPAGE_READ, "SUBPAGE_READ"} };
  unsigned i;
  printf("%s 0x%04x =", label, dc);
  for(i=0; i<sizeof(a)/sizeof(a[0]); i++) if( dc & a[i].bit ) printf(" %s", a[i].name);
  printf("\n");
}

static void ex(sqlite3 *db, const char *sql){
  char *err = 0;
  if( sqlite3_exec(db, sql, 0, 0, &err)!=SQLITE_OK ){ printf("error: %s\n", err); exit(1); }
}

int main(int argc, char **argv){
  sqlite3 *db; sqlite3_stmt *st;
  const char *variant = argv[1];
  const char *name = strcmp(variant, "psow0")==0 ? "file:t.db?psow=0" : "file:t.db";
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  if( strcmp(variant, "safe_append")==0 ) extra = SQLITE_IOCAP_SAFE_APPEND;
  if( strcmp(variant, "sequential")==0 ) extra = SQLITE_IOCAP_SEQUENTIAL;
  if( strcmp(variant, "noshim")!=0 ){
    real = sqlite3_vfs_find(0);
    shim_vfs = *real;
    shim_vfs.szOsFile = (int)sizeof(ShimFile) + real->szOsFile;
    shim_vfs.zName = "shim";
    shim_vfs.pNext = 0;
    shim_vfs.xOpen = vOpen;
    sqlite3_vfs_register(&shim_vfs, 1);
  }
  sqlite3_open_v2(name, &db, SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_URI, 0);
  gp = sqlite3BtreePager(db->aDb[0].pBt);
  ex(db, "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL;"
         "CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT); INSERT INTO t VALUES(1, 'one');");
  sqlite3_prepare_v2(db, "SELECT journal_mode, synchronous FROM pragma_journal_mode, pragma_synchronous",
                     -1, &st, 0);
  sqlite3_step(st);
  printf("%s: journal_mode %s, synchronous %s\n", variant, sqlite3_column_text(st, 0),
         sqlite3_column_text(st, 1));
  sqlite3_finalize(st);
  flags("  db xDeviceCharacteristics", sqlite3OsDeviceCharacteristics(gp->fd));
  printf("  db xSectorSize %d, Pager.sectorSize (journal header size) %d\n",
         sqlite3OsSectorSize(gp->fd), gp->sectorSize);
  printf("@BEGIN\n");
  on = 1;
  ex(db, "INSERT INTO t VALUES(2, 'two')");
  on = 0;
  printf("@END\n");
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 iocap.c -lm -o iocap
TRACE=openat,close,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl,newfstatat,write
for v in noshim default psow0 safe_append sequential; do
  mkdir run-$v
  (cd run-$v && strace -y -s 200 -o trace.txt -e trace=$TRACE ../iocap $v > stdout.txt)
  grep -v '^@' run-$v/stdout.txt
done

python3 - <<'PY'
import os, re, difflib

def parse(d):
    cwd = os.path.abspath(d)
    def base(p):
        p = os.path.normpath(p)
        return '.' if p == cwd else os.path.basename(p)
    io, other, on, text, hdr = [], [], False, '', None
    for line in open(os.path.join(d, 'trace.txt')):
        if line.startswith('write(1<'):
            text += re.match(r'write\(1<[^>]*>, "(.*)", \d+\)', line).group(1)
            while '\\n' in text:
                s, text = text.split('\\n', 1)
                if s == '@BEGIN': on = True
                elif s == '@END': on = False
                elif s.startswith('@H '): hdr = s[3:]
            continue
        if not on or line.startswith('+++'):
            continue
        name = line.split('(', 1)[0]
        strs = re.findall(r'"([^"]*)"', line)
        if name in ('fcntl', 'newfstatat'):
            other.append(re.sub(r'<[^>]*>|"[^"]*"|0x[0-9a-f]+', '', line).strip())
            continue
        if name in ('openat', 'unlink'):
            f = base(strs[0])
        else:
            f = base(re.match(r'\w+\(\d+<([^>]*)>', line).group(1))
        arg = ''
        if name in ('pread64', 'pwrite64'):
            n, off = re.search(r', (\d+), (\d+)\) += ', line).groups()
            arg = '%s+%s' % (off, n)
            if name == 'pwrite64' and hdr:
                arg += '  header: ' + hdr
                hdr = None
        io.append(('%-9s %-12s %s' % (name, f, arg)).rstrip())
    return io, other

base_io, base_other = parse('run-default')
ns_io, ns_other = parse('run-noshim')
strip = lambda io: [l.split('  header:')[0] for l in io]
print('shim with no extra flag gives the same syscalls as no shim: %s'
      % ('yes' if (strip(base_io), base_other) == (strip(ns_io), ns_other) else 'NO'))
print('default: %d file I/O syscalls in the INSERT (locks and stats not listed):' % len(base_io))
for i, l in enumerate(base_io, 1):
    print('  %2d %s' % (i, l))
for v in ['psow0', 'safe_append', 'sequential']:
    io, other = parse('run-' + v)
    print('%s vs default (- only in default, + only in %s); lock/stat syscalls identical: %s'
          % (v, v, 'yes' if other == base_other else 'no'))
    for l in difflib.unified_diff(base_io, io, n=0, lineterm=''):
        if l.startswith(('---', '+++', '@@')):
            continue
        print('  ' + l)
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash jseq-iocap.sh
# -> noshim: journal_mode delete, synchronous 2
# ->   db xDeviceCharacteristics 0x9000 = POWERSAFE_OVERWRITE SUBPAGE_READ
# ->   db xSectorSize 4096, Pager.sectorSize (journal header size) 512
# -> default: journal_mode delete, synchronous 2
# ->   db xDeviceCharacteristics 0x9000 = POWERSAFE_OVERWRITE SUBPAGE_READ
# ->   db xSectorSize 4096, Pager.sectorSize (journal header size) 512
# -> psow0: journal_mode delete, synchronous 2
# ->   db xDeviceCharacteristics 0x8000 = SUBPAGE_READ
# ->   db xSectorSize 4096, Pager.sectorSize (journal header size) 4096
# -> safe_append: journal_mode delete, synchronous 2
# ->   db xDeviceCharacteristics 0x9200 = SAFE_APPEND POWERSAFE_OVERWRITE SUBPAGE_READ
# ->   db xSectorSize 4096, Pager.sectorSize (journal header size) 512
# -> sequential: journal_mode delete, synchronous 2
# ->   db xDeviceCharacteristics 0x9400 = SEQUENTIAL POWERSAFE_OVERWRITE SUBPAGE_READ
# ->   db xSectorSize 4096, Pager.sectorSize (journal header size) 512
# -> shim with no extra flag gives the same syscalls as no shim: yes
# -> default: 21 file I/O syscalls in the INSERT (locks and stats not listed):
# ->    1 pread64   t.db         24+16
# ->    2 openat    t.db-journal
# ->    3 pwrite64  t.db-journal 0+512  header: magic 00000000.., nRec 00000000 (first write)
# ->    4 pwrite64  t.db-journal 512+4
# ->    5 pwrite64  t.db-journal 516+4096
# ->    6 pwrite64  t.db-journal 4612+4
# ->    7 pwrite64  t.db-journal 4616+4
# ->    8 pwrite64  t.db-journal 4620+4096
# ->    9 pwrite64  t.db-journal 8716+4
# ->   10 pread64   t.db-journal 9216+8
# ->   11 fdatasync t.db-journal
# ->   12 openat    .
# ->   13 fdatasync .
# ->   14 close     .
# ->   15 pwrite64  t.db-journal 0+12  header: magic d9d505f9.., nRec 00000002 (rewrite)
# ->   16 fdatasync t.db-journal
# ->   17 pwrite64  t.db         0+4096
# ->   18 pwrite64  t.db         4096+4096
# ->   19 fdatasync t.db
# ->   20 close     t.db-journal
# ->   21 unlink    t.db-journal
# -> psow0 vs default (- only in default, + only in psow0); lock/stat syscalls identical: yes
# ->   -pwrite64  t.db-journal 0+512  header: magic 00000000.., nRec 00000000 (first write)
# ->   -pwrite64  t.db-journal 512+4
# ->   -pwrite64  t.db-journal 516+4096
# ->   -pwrite64  t.db-journal 4612+4
# ->   -pwrite64  t.db-journal 4616+4
# ->   -pwrite64  t.db-journal 4620+4096
# ->   -pwrite64  t.db-journal 8716+4
# ->   -pread64   t.db-journal 9216+8
# ->   +pwrite64  t.db-journal 0+4096  header: magic 00000000.., nRec 00000000 (first write)
# ->   +pwrite64  t.db-journal 4096+4
# ->   +pwrite64  t.db-journal 4100+4096
# ->   +pwrite64  t.db-journal 8196+4
# ->   +pwrite64  t.db-journal 8200+4
# ->   +pwrite64  t.db-journal 8204+4096
# ->   +pwrite64  t.db-journal 12300+4
# ->   +pread64   t.db-journal 16384+8
# -> safe_append vs default (- only in default, + only in safe_append); lock/stat syscalls identical: yes
# ->   -pwrite64  t.db-journal 0+512  header: magic 00000000.., nRec 00000000 (first write)
# ->   +pwrite64  t.db-journal 0+512  header: magic d9d505f9.., nRec ffffffff (first write)
# ->   -pread64   t.db-journal 9216+8
# ->   -pwrite64  t.db-journal 0+12  header: magic d9d505f9.., nRec 00000002 (rewrite)
# ->   -fdatasync t.db-journal
# -> sequential vs default (- only in default, + only in sequential); lock/stat syscalls identical: yes
# ->   -fdatasync t.db-journal
# ->   -openat    .
# ->   -fdatasync .
# ->   -close     .
# ->   -fdatasync t.db-journal
```

</details>

Unix VFS báo `0x9000`, tức `POWERSAFE_OVERWRITE` và `SUBPAGE_READ`, không có `SAFE_APPEND`, `SEQUENTIAL` hay `UNDELETABLE_WHEN_OPEN`. Sector size của VFS là 4096. Pager vẫn dùng 512 làm độ dài header journal, vì có `POWERSAFE_OVERWRITE` ([`pager.c` dòng 2794-2801](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2794-L2801)).

Ba biến thể đổi trace theo đúng các nhánh của `syncJournal()`:

- **`psow0`.** Chỉ offset trong journal đổi: header 4096 byte, record dời theo. Số sync không đổi.
- **`safe_append`.** Header được ghi ngay lần đầu với magic thật và `nRec` bằng `0xffffffff` ([`pager.c` dòng 1495-1499](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1499)). Giá trị này nghĩa là record kéo tới cuối file. Cả khối xử lý `nRec` trong `syncJournal()` bị bỏ qua ([`pager.c` dòng 4350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4350)): không đọc tìm header cũ, không sync trước, không ghi lại 12 byte. Còn đúng một lần sync journal, và lần sync thư mục nằm trong lần đó. Trace không cho biết đó là lần sync thứ nhất hay thứ hai của `FULL`. Theo source, lần bị bỏ là lần thứ nhất, vì nó nằm trong khối bị bỏ qua đó ([`pager.c` dòng 4401-4405](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401-L4405)).
- **`sequential`.** Cả hai lần sync journal biến mất, vì cả hai điều kiện đều kiểm `SEQUENTIAL` ([`pager.c` dòng 4401](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401), [dòng 4413](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4413)). Không có lần sync journal nào, nên sync thư mục đang chờ cũng không chạy. Sync file database vẫn còn, vì `sqlite3PagerSync()` không kiểm cờ IOCAP.

> Cờ IOCAP là lời hứa của VFS về thiết bị. VFS báo `SAFE_APPEND` hay `SEQUENTIAL` cho một thiết bị không thật sự có đặc tính đó thì commit bỏ sync mà không còn an toàn.

### 3.4. Crash ứng dụng và mất điện

Theo [tài liệu `synchronous`](https://www.sqlite.org/pragma.html#pragma_synchronous), *"Transactions are durable across application crashes regardless of the synchronous setting or journal mode"*. Mất điện hay OS crash thì khác: dữ liệu chưa sync có thể chưa tới đĩa. Lab dưới đây kiểm cả hai trường hợp.

Lab chạy trong một VM QEMU/KVM, vì phải làm sập cả kernel: Ubuntu 24.04.5, kernel 6.8.0-147, 2 vCPU, 2048 MiB, gcc 13.3. Root filesystem của guest là ext4 với `data=ordered`, `delalloc`, và `commit=30` lấy từ fstab của cloud image. ext4 ghi journal của nó (jbd2) chậm nhất 30 s một lần, trừ khi một lời gọi sync buộc ghi sớm hơn. Đĩa ảo là virtio-blk trên file qcow2, cache mặc định writeback của QEMU. Một chương trình C ghi 200 commit, mỗi commit một row, rồi làm một trong hai việc:

- **Crash ứng dụng (`app`).** Process tự gửi SIGKILL cho mình ngay sau commit thứ 200.
- **OS crash (`os1`, `os2`, `os3`).** Process ghi `b` vào `/proc/sysrq-trigger`. Kernel khởi động lại ngay, không sync, không unmount. Hai biến thể `os+15s` và `os+40s` chờ 15 s hay 40 s rồi mới làm vậy.

Sau khi guest khởi động lại, chương trình kiểm tra in kích thước các file tìm thấy, rồi mở database, đếm row và chạy `integrity_check`. Trước khi mở, nó in vài trường header: `jhdr` là magic, `nRec` và số page ban đầu của `-journal` ([journal.md mục 2.1](journal/journal.md#21-cấu-trúc-file-journal)), `whdr` là magic của `-wal` và số frame suy từ kích thước file ([wal.md mục 2.1](wal/wal.md#21-header-của-file-wal)). Sau khi đọc, `wal.mxFrame` là frame cuối mà khôi phục giữ lại. `log` là thông báo SQLite ghi lúc khôi phục: mã 283 là `SQLITE_NOTICE_RECOVER_WAL` ([wal.md mục 6](wal/wal.md#6-khôi-phục-sau-crash)), mã 539 là `SQLITE_NOTICE_RECOVER_ROLLBACK` ([journal.md mục 2.3](journal/journal.md#23-điểm-commit)). Cột `app_last` là id cuối cùng mà ứng dụng thấy đã commit. Trước khi crash, chương trình in trạng thái của từng file trong page cache của kernel bằng `cachestat()`, dạng page bẩn/page đang ghi/page trong cache, cùng hai bộ đếm transaction của jbd2 (giải thích ở cuối mục).

<details>
<summary>Code</summary>

```bash
#!/usr/bin/env bash
# What PRAGMA synchronous protects: commit K one-row transactions, then either
# SIGKILL the writer (application crash) or reboot the guest kernel without
# syncing (sysrq b, OS crash / power cut), and look at what survived.
# Needs a disposable Linux VM with an ext4 root, gcc, strace and sudo (or root).
# The guest reboots during the lab, so this script runs on the host side.
# Run in a directory that holds the SQLite 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
#   SSH='ssh -p <port> <user>@<vm>' bash power-crash.sh
# SSH is a command prefix that runs one shell command in the guest.
# Set SUDO= (empty) when SSH logs in as root without sudo.
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
SUDO=${SUDO-sudo}
K=200       # one-row commits per run, far below the 1000-frame auto-checkpoint
NOS=3       # OS-crash runs per configuration
CONFIGS="WAL:FULL WAL:NORMAL DELETE:EXTRA DELETE:FULL DELETE:NORMAL DELETE:OFF"
DELAYED="WAL:NORMAL:15 DELETE:FULL:15 DELETE:OFF:15 WAL:NORMAL:40 DELETE:FULL:40 DELETE:OFF:40"  # mode:sync:wait_s

g() { $SSH "$@"; }

cat > power-crash.c <<'EOF'
// Writer and checker for power-crash.sh (whole-program build to read Pager state).
//   power-crash init  <db> <journal_mode>
//   power-crash write <db> <synchronous> <K> kill|sysrq|exit [wait_s]
//   power-crash check <db>
#include "sqlite3.c"
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>

static double lab_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void lab_die(sqlite3 *db, const char *what) {
  printf("error %s: %s\n", what, db ? sqlite3_errmsg(db) : "-");
  exit(1);
}

static void lab_exec(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) lab_die(db, sql);
}

// First column of the first row as text, "-" for NULL or no row.
static const char *lab_text(sqlite3 *db, const char *sql, int col, char *buf, size_t n) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) lab_die(db, sql);
  snprintf(buf, n, "-");
  if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, col))
    snprintf(buf, n, "%s", (const char *)sqlite3_column_text(st, col));
  sqlite3_finalize(st);
  return buf;
}

// cachestat(2), Linux 6.5+: page-cache pages of a whole file.
struct lab_cs_range { unsigned long long off, len; };
struct lab_cs { unsigned long long cache, dirty, writeback, evicted, recently_evicted; };

static void lab_cachestat(const char *name) {
  struct lab_cs_range r = {0, 0};
  struct lab_cs c;
  int fd = open(name, O_RDONLY);
  if (fd < 0) { printf(" %s=absent", name); return; }
  if (syscall(451, fd, &r, &c, 0) != 0) printf(" %s=n/a", name);
  else printf(" %s=%llu/%llu/%llu", name, c.dirty, c.writeback, c.cache);
  close(fd);  // drops this process's POSIX locks; the process ends right after
}

// Dirty and writeback pages of an open file, or -1 when it cannot be read.
static long long lab_dirty(int fd, long long *writeback) {
  struct lab_cs_range r = {0, 0};
  struct lab_cs c;
  if (fd < 0 || syscall(451, fd, &r, &c, 0) != 0) return -1;
  *writeback = (long long)c.writeback;
  return (long long)c.dirty;
}

static void lab_meminfo(void) {
  char line[128];
  FILE *f = fopen("/proc/meminfo", "r");
  printf(" meminfo");
  while (f && fgets(line, sizeof line, f)) {
    unsigned long kb;
    if (sscanf(line, "Dirty: %lu", &kb) == 1) printf(" Dirty=%lukB", kb);
    if (sscanf(line, "Writeback: %lu", &kb) == 1) printf(" Writeback=%lukB", kb);
  }
  if (f) fclose(f);
  printf("\n");
}

// jbd2 (ext4 journal) commit counters of the file system holding ".":
// first line of /proc/fs/jbd2/<dev>-8/info, "N transactions (M requested), ...".
static int lab_jbd2(unsigned long *tx, unsigned long *req) {
  struct stat st;
  char path[128], line[128], dev[64] = "";
  if (stat(".", &st) != 0) return -1;
  snprintf(path, sizeof path, "/sys/dev/block/%u:%u/uevent", major(st.st_dev), minor(st.st_dev));
  FILE *f = fopen(path, "r");
  while (f && fgets(line, sizeof line, f))
    if (sscanf(line, "DEVNAME=%63s", dev) == 1) break;
  if (f) fclose(f);
  snprintf(path, sizeof path, "/proc/fs/jbd2/%s-8/info", dev);
  f = fopen(path, "r");
  if (!f) return -1;
  int n = fscanf(f, "%lu transactions (%lu requested)", tx, req);
  fclose(f);
  return n == 2 ? 0 : -1;
}

static int cmd_init(const char *name, const char *mode) {
  sqlite3 *db;
  char sql[64], buf[32];
  if (sqlite3_open(name, &db) != SQLITE_OK) lab_die(db, "open");
  lab_exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)");
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  printf("init journal_mode=%s\n", lab_text(db, sql, 0, buf, sizeof buf));
  sqlite3_close(db);
  return 0;
}

static int cmd_write(const char *name, const char *level, int k, const char *how, double wait_s) {
  sqlite3 *db;
  sqlite3_stmt *ins;
  char sql[64], jm[32], sy[32];
  if (sqlite3_open(name, &db) != SQLITE_OK) lab_die(db, "open");
  snprintf(sql, sizeof sql, "PRAGMA synchronous=%s", level);
  lab_exec(db, sql);
  lab_text(db, "PRAGMA journal_mode", 0, jm, sizeof jm);
  lab_text(db, "PRAGMA synchronous", 0, sy, sizeof sy);
  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  printf("settings journal_mode=%s synchronous=%s noSync=%d fullSync=%d syncFlags=%d walSyncFlags=0x%02x\n",
         jm, sy, p->noSync, p->fullSync, p->syncFlags, p->walSyncFlags);
  if (sqlite3_prepare_v2(db, "INSERT INTO t(id, v) VALUES(?1, printf('%08d', ?1))", -1, &ins, 0))
    lab_die(db, "prepare");
  unsigned long tx0 = 0, rq0 = 0, tx1 = 0, rq1 = 0, tx2 = 0, rq2 = 0;
  int jbd2_ok = lab_jbd2(&tx0, &rq0) == 0;
  for (int i = 1; i <= k; i++) {
    sqlite3_bind_int(ins, 1, i);
    if (sqlite3_step(ins) != SQLITE_DONE) lab_die(db, "insert");
    sqlite3_reset(ins);
    printf("c %d\n", i);  // autocommit: sqlite3_step returned after COMMIT
  }
  double t_last = lab_ms();
  if (jbd2_ok) jbd2_ok = lab_jbd2(&tx1, &rq1) == 0;
  if (strcmp(how, "exit") == 0) _exit(0);  // no sqlite3_close: no checkpoint
  if (strcmp(how, "sysrq") == 0) {
    char line[16];
    printf("ready\n");
    if (!fgets(line, sizeof line, stdin)) return 1;
    // Optional wait before the crash: sample every 100 ms and print a line
    // whenever the jbd2 commit count or the dirty/writeback pages change.
    int fdb = open("t.db", O_RDONLY), fwal = open("t.db-wal", O_RDONLY);
    long long pd = -2, pw = -2, pdb = -2, pwb = -2;
    unsigned long ptx = tx1, prq = rq1, tx, rq;
    while (lab_ms() - t_last < wait_s * 1e3) {
      long long d, w = 0, db, wb = 0;
      d = lab_dirty(fwal, &w);
      db = lab_dirty(fdb, &wb);
      if (!jbd2_ok || lab_jbd2(&tx, &rq) != 0) tx = ptx, rq = prq;
      if (d != pd || w != pw || db != pdb || wb != pwb || tx != ptx || rq != prq)
        printf("t+%.1fs jbd2 +%lu/+%lu since the last commit | dirty/writeback t.db=%lld/%lld t.db-wal=%lld/%lld\n",
               (lab_ms() - t_last) / 1e3, tx - tx1, rq - rq1, db, wb, d, w);
      pd = d; pw = w; pdb = db; pwb = wb; ptx = tx; prq = rq;
      usleep(100000);
    }
  }
  // State right before the crash: jbd2 commits (transactions/requested by
  // fsync) during the K commits and after the last one, page-cache pages.
  if (jbd2_ok) jbd2_ok = lab_jbd2(&tx2, &rq2) == 0;
  if (jbd2_ok)
    printf("jbd2 +%lu/+%lu during, +%lu/+%lu after |", tx1 - tx0, rq1 - rq0, tx2 - tx1, rq2 - rq1);
  else printf("jbd2 n/a |");
  printf(" pages dirty/writeback/cached:");
  lab_cachestat("t.db");
  lab_cachestat("t.db-wal");
  lab_cachestat("t.db-journal");
  printf(" |");
  lab_meminfo();
  if (strcmp(how, "kill") == 0) {
    printf("crash +%.1f ms\n", lab_ms() - t_last);
    kill(getpid(), SIGKILL);
  }
  int fd = open("/proc/sysrq-trigger", O_WRONLY);
  printf("crash +%.1f ms\n", lab_ms() - t_last);
  if (fd < 0 || write(fd, "b", 1) != 1) printf("error: sysrq-trigger\n");
  return 1;
}

static char lab_log_buf[256] = "-";

static void lab_log(void *arg, int code, const char *msg) {
  (void)arg;
  char m[200];
  snprintf(m, sizeof m, "%s", msg);
  char *from = strstr(m, " from ");  // drop the file path
  if (from) *from = 0;
  snprintf(lab_log_buf, sizeof lab_log_buf, "code %d \"%s\"", code, m);
}

static long long lab_size(const char *name) {
  struct stat st;
  return stat(name, &st) == 0 ? (long long)st.st_size : -1;
}

static void lab_sizes(const char *when) {
  const char *n[] = {"t.db", "t.db-wal", "t.db-journal", "t.db-shm"};
  const char *l[] = {"db", "wal", "journal", "shm"};
  printf("%s", when);
  for (int i = 0; i < 4; i++) {
    long long s = lab_size(n[i]);
    if (s < 0) printf(" %s=-", l[i]);
    else printf(" %s=%lld", l[i], s);
  }
}

static unsigned lab_be32(const unsigned char *b) {
  return (unsigned)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

static void lab_headers(void) {
  unsigned char h[32];
  FILE *f = fopen("t.db-journal", "rb");
  if (f) {
    static const unsigned char magic[8] = {0xd9, 0xd5, 0x05, 0xf9, 0x20, 0xa1, 0x63, 0xd7};
    size_t n = fread(h, 1, 28, f);
    fclose(f);
    if (n == 28)
      printf(" jhdr(magic=%s nRec=%u origPages=%u)", memcmp(h, magic, 8) ? "bad" : "ok",
             lab_be32(h + 8), lab_be32(h + 16));
    else printf(" jhdr(short %zu)", n);
  }
  f = fopen("t.db-wal", "rb");
  if (f) {
    size_t n = fread(h, 1, 32, f);
    fclose(f);
    if (n == 32) {
      unsigned m = lab_be32(h), pg = lab_be32(h + 8);
      printf(" whdr(magic=%s frames_in_file=%lld)", (m & ~1u) == 0x377f0682 ? "ok" : "bad",
             (lab_size("t.db-wal") - 32) / (24 + pg));
    } else printf(" whdr(short %zu)", n);
  }
}

static int cmd_check(const char *name) {
  sqlite3 *db;
  char rows[32], mx[32], ic[128];
  sqlite3_config(SQLITE_CONFIG_LOG, lab_log, 0);
  lab_sizes("files");  // as found, before SQLite opens anything
  lab_headers();
  if (sqlite3_open(name, &db) != SQLITE_OK) lab_die(db, "open");
  lab_text(db, "SELECT count(*) FROM t", 0, rows, sizeof rows);  // first read: recovery
  lab_text(db, "SELECT max(id) FROM t", 0, mx, sizeof mx);
  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  printf(" -> rows=%s max=%s integrity=%s", rows, mx,
         lab_text(db, "PRAGMA integrity_check", 0, ic, sizeof ic));
  if (p->pWal) printf(" wal.mxFrame=%u", p->pWal->hdr.mxFrame);
  printf(" log=%s\n", lab_log_buf);
  sqlite3_close(db);
  return 0;
}

int main(int argc, char **argv) {
  setvbuf(stdout, 0, _IONBF, 0);
  if (argc == 4 && strcmp(argv[1], "init") == 0) return cmd_init(argv[2], argv[3]);
  if ((argc == 6 || argc == 7) && strcmp(argv[1], "write") == 0)
    return cmd_write(argv[2], argv[3], atoi(argv[4]), argv[5], argc == 7 ? atof(argv[6]) : 0);
  if (argc == 3 && strcmp(argv[1], "check") == 0) return cmd_check(argv[2]);
  fprintf(stderr, "usage: see the comment at the top\n");
  return 2;
}
EOF

# Guest work directory on the root file system (never tmpfs).
D=$(g "$SUDO mktemp -d /var/tmp/power.XXXXXX") && g "$SUDO chmod 755 $D" || exit 1
for f in sqlite3.c sqlite3.h power-crash.c; do
  g "$SUDO tee $D/$f >/dev/null" < "$f" || exit 1
done
g "cd $D && $SUDO sh -c 'gcc -O2 -Wall -DHAVE_FDATASYNC=1 power-crash.c -lm -o power-crash 2>build.err; echo build exit=\$? warnings=\$(grep -c warning: build.err)'"

echo "== guest settings"
g "uname -r"
g "findmnt -n -o SOURCE,FSTYPE,OPTIONS -T $D"
dev=$(g "findmnt -n -o SOURCE -T $D" | sed 's|.*/||')
g "grep -E '^(data|commit|journal_checksum|barrier|delalloc|nodelalloc|auto_da_alloc)' /proc/fs/ext4/$dev/options 2>/dev/null | tr '\n' ' '; echo"
g "sysctl vm.dirty_expire_centisecs vm.dirty_writeback_centisecs"
disk=$(g "lsblk -n -o PKNAME /dev/$dev" 2>/dev/null)
g "echo $disk write_cache: \$(cat /sys/block/$disk/queue/write_cache)"

# init <rundir> <journal_mode>: fresh database with an empty table, then sync(1).
init() { g "$SUDO mkdir $D/$1 && cd $D/$1 && $SUDO ../power-crash init t.db $2 && $SUDO sync"; }
lc() { echo "$1" | tr 'A-Z' 'a-z'; }

echo "== sync calls for $K commits (strace, no crash; dir = the database directory)"
for c in $CONFIGS; do
  m=${c%:*}; s=${c#*:}; r=sync-$(lc $m)-$(lc $s)
  init $r $(lc $m) >/dev/null
  g "cd $D/$r && $SUDO strace -f -qq -y -o tr -e trace=fdatasync,fsync,unlink,openat ../power-crash write t.db $s $K exit >/dev/null"
  counts=$(g "$SUDO cat $D/$r/tr" | awk -v dir="$D/$r" '
    /^[0-9]+ +(fdatasync|fsync)\(/ || /^(fdatasync|fsync)\(/ {
      sub(/^[0-9]+ +/, ""); call = $0; sub(/\(.*/, "", call)
      p = $0; sub(/^[^<]*</, "", p); sub(/>.*/, "", p)
      if (p == dir) f = "dir"; else { f = p; sub(/.*\//, "", f) }
      n[call "(" f ")"]++ }
    /unlink\(".*t\.db-journal"/ { u++ }
    /openat\(.*t\.db-journal".*O_CREAT/ { o++ }
    END { for (x in n) printf "%s=%d\n", x, n[x]
          printf "|journal-created=%d journal-unlinked=%d\n", o, u }' | LC_ALL=C sort | paste -sd' ')
  printf '%-13s %s\n' "$m+$s" "$counts"
done

boot_id() { timeout 10 $SSH "cat /proc/sys/kernel/random/boot_id" 2>/dev/null; }

# Wait until the guest answers with a boot_id different from $1.
wait_reboot() {
  local t0=$SECONDS id
  while ((SECONDS - t0 < 300)); do
    id=$(boot_id) && [[ -n $id && $id != "$1" ]] && {
      timeout 90 $SSH "systemctl is-system-running --wait >/dev/null 2>&1"; return 0; }
    sleep 2
  done
  return 1
}

declare -A ROWS
# run_case <journal_mode> <synchronous> <label> <wait_s>
#   label app: the writer SIGKILLs itself right after its last commit (OS keeps running).
#   label os*: <wait_s> seconds after the last commit (sampling jbd2 commits and
#   dirty pages meanwhile), the writer writes 'b' to /proc/sysrq-trigger as root:
#   immediate reboot without sync or unmount.
# Prints the writer side (last id it saw committed, state at the crash) and the
# checker side (files as found after the crash, rows, integrity, recovery).
run_case() {
  local m=$1 s=$2 label=$3 wait=$4 r out line old pid tmo rb last st t res rows
  r=$label-$(lc $m)-$(lc $s)
  init $r $(lc $m) >/dev/null
  if [[ $label == app ]]; then
    out=$(g "cd $D/$r && $SUDO ../power-crash write t.db $s $K kill" 2>&1); rb=no
  else
    old=$(boot_id)
    coproc W { exec $SSH "cd $D/$r && $SUDO ../power-crash write t.db $s $K sysrq $wait" 2>&1; }
    pid=$W_PID
    exec {rfd}<&"${W[0]}" {wfd}>&"${W[1]}"
    out=""; tmo=60
    while IFS= read -r -t $tmo line <&$rfd; do
      out+="$line"$'\n'
      if [[ $line == ready ]]; then echo go >&$wfd; tmo=$((wait + 5)); fi
      [[ $line == crash* ]] && break
    done
    kill $pid 2>/dev/null; wait $pid 2>/dev/null
    exec {rfd}<&- {wfd}>&-
    if wait_reboot "$old"; then rb=yes; else rb=no; fi
  fi
  last=$(echo "$out" | awk '/^c [0-9]+$/ {n = $2} END {print (n == "" ? "none" : n)}')
  st=$(echo "$out" | grep '^jbd2')
  t=$(echo "$out" | sed -n 's/^crash +//p')
  printf '%-13s %-6s app_last=%s crash+%s rebooted=%s | %s\n' "$m+$s" "$label" "$last" "${t:-lost}" "$rb" "${st:-state lost}"
  echo "$out" | sed -n 's/^t+/  t+/p'
  res=$(g "cd $D/$r && $SUDO ../power-crash check t.db")
  echo "  $res"
  rows=$(echo "$res" | sed -n 's/.* -> rows=\([0-9]*\) .*/\1/p')
  ROWS[$m+$s:$label]="$rows/$last"
}

echo "== runs (K=$K; pages = dirty/writeback/cached; jbd2 = transactions/requested)"
for c in $CONFIGS; do
  m=${c%:*}; s=${c#*:}; r=set-$(lc $m)-$(lc $s)
  init $r $(lc $m) | sed "s/^/$m+$s /"
  g "cd $D/$r && $SUDO ../power-crash write t.db $s 0 kill" 2>/dev/null | sed -n "s/^settings /$m+$s /p"
  run_case $m $s app 0
  for i in $(seq 1 $NOS); do run_case $m $s os$i 0; done
done
for x in $DELAYED; do
  m=${x%%:*}; s=${x#*:}; w=${s#*:}; s=${s%:*}
  run_case $m $s os+${w}s $w
done

echo "== rows found / last id the application saw committed"
cols="app $(seq -f 'os%g' -s ' ' 1 $NOS)"
for x in $DELAYED; do cols+=" os+${x##*:}s"; done
cols=$(echo $cols | tr ' ' '\n' | awk '!seen[$0]++' | paste -sd' ')
{
  printf '%-13s' config; for l in $cols; do printf ' %-8s' $l; done; echo
  for c in $CONFIGS; do
    m=${c%:*}; s=${c#*:}
    printf '%-13s' "$m+$s"
    for l in $cols; do printf ' %-8s' "${ROWS[$m+$s:$l]:--}"; done; echo
  done
} | sed 's/ *$//'
```

</details>

<details>
<summary>Output</summary>

```bash
SSH='ssh -p <port> <user>@<vm>' bash power-crash.sh
# -> build exit=0 warnings=0
# -> == guest settings
# -> 6.8.0-147-generic
# -> /dev/vda1 ext4   rw,relatime,discard,errors=remount-ro,commit=30
# -> delalloc journal_checksum barrier auto_da_alloc commit=30 data=ordered
# -> vm.dirty_expire_centisecs = 3000
# -> vm.dirty_writeback_centisecs = 500
# -> vda write_cache: write back
# -> == sync calls for 200 commits (strace, no crash; dir = the database directory)
# -> WAL+FULL      fdatasync(dir)=1 fdatasync(t.db-wal)=201 |journal-created=0 journal-unlinked=0
# -> WAL+NORMAL    fdatasync(dir)=1 fdatasync(t.db-wal)=1 |journal-created=0 journal-unlinked=0
# -> DELETE+EXTRA  fdatasync(dir)=400 fdatasync(t.db)=200 fdatasync(t.db-journal)=400 |journal-created=200 journal-unlinked=200
# -> DELETE+FULL   fdatasync(dir)=200 fdatasync(t.db)=200 fdatasync(t.db-journal)=400 |journal-created=200 journal-unlinked=200
# -> DELETE+NORMAL fdatasync(dir)=200 fdatasync(t.db)=200 fdatasync(t.db-journal)=200 |journal-created=200 journal-unlinked=200
# -> DELETE+OFF    |journal-created=200 journal-unlinked=200
# -> == runs (K=200; pages = dirty/writeback/cached; jbd2 = transactions/requested)
# -> WAL+FULL init journal_mode=wal
# -> WAL+FULL journal_mode=wal synchronous=2 noSync=0 fullSync=1 syncFlags=2 walSyncFlags=0x0a
# -> WAL+FULL      app    app_last=200 crash+0.2 ms rebooted=no | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=428kB Writeback=0kB
# ->   files db=8192 wal=824032 journal=- shm=32768 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> WAL+FULL      os1    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=584kB Writeback=0kB
# ->   files db=8192 wal=824032 journal=- shm=3 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> WAL+FULL      os2    app_last=200 crash+0.6 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=596kB Writeback=0kB
# ->   files db=8192 wal=824032 journal=- shm=3 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> WAL+FULL      os3    app_last=200 crash+0.6 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=600kB Writeback=0kB
# ->   files db=8192 wal=824032 journal=- shm=3 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> WAL+NORMAL init journal_mode=wal
# -> WAL+NORMAL journal_mode=wal synchronous=1 noSync=0 fullSync=0 syncFlags=2 walSyncFlags=0x08
# -> WAL+NORMAL    app    app_last=200 crash+0.1 ms rebooted=no | jbd2 +1/+1 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=202/0/202 t.db-journal=absent | meminfo Dirty=1168kB Writeback=0kB
# ->   files db=8192 wal=824032 journal=- shm=32768 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> WAL+NORMAL    os1    app_last=200 crash+1.5 ms rebooted=yes | jbd2 +1/+1 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=202/0/202 t.db-journal=absent | meminfo Dirty=1412kB Writeback=0kB
# ->   files db=8192 wal=32 journal=- shm=3 whdr(magic=ok frames_in_file=0) -> rows=0 max=- integrity=ok wal.mxFrame=0 log=-
# -> WAL+NORMAL    os2    app_last=200 crash+0.8 ms rebooted=yes | jbd2 +1/+1 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=202/0/202 t.db-journal=absent | meminfo Dirty=1324kB Writeback=0kB
# ->   files db=8192 wal=32 journal=- shm=3 whdr(magic=ok frames_in_file=0) -> rows=0 max=- integrity=ok wal.mxFrame=0 log=-
# -> WAL+NORMAL    os3    app_last=200 crash+2.3 ms rebooted=yes | jbd2 +1/+1 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=202/0/202 t.db-journal=absent | meminfo Dirty=1388kB Writeback=0kB
# ->   files db=8192 wal=32 journal=- shm=3 whdr(magic=ok frames_in_file=0) -> rows=0 max=- integrity=ok wal.mxFrame=0 log=-
# -> DELETE+EXTRA init journal_mode=delete
# -> DELETE+EXTRA journal_mode=delete synchronous=3 noSync=0 fullSync=1 syncFlags=2 walSyncFlags=0x0a
# -> DELETE+EXTRA  app    app_last=200 crash+0.2 ms rebooted=no | jbd2 +401/+401 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=412kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+EXTRA  os1    app_last=200 crash+0.6 ms rebooted=yes | jbd2 +401/+401 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=592kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+EXTRA  os2    app_last=200 crash+0.4 ms rebooted=yes | jbd2 +401/+401 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=544kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+EXTRA  os3    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +401/+401 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=560kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+FULL init journal_mode=delete
# -> DELETE+FULL journal_mode=delete synchronous=2 noSync=0 fullSync=1 syncFlags=2 walSyncFlags=0x0a
# -> DELETE+FULL   app    app_last=200 crash+0.1 ms rebooted=no | jbd2 +200/+200 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=412kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+FULL   os1    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=600kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+FULL   os2    app_last=200 crash+0.6 ms rebooted=yes | jbd2 +200/+200 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=576kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+FULL   os3    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=564kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+NORMAL init journal_mode=delete
# -> DELETE+NORMAL journal_mode=delete synchronous=1 noSync=0 fullSync=0 syncFlags=2 walSyncFlags=0x08
# -> DELETE+NORMAL app    app_last=200 crash+0.1 ms rebooted=no | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=408kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+NORMAL os1    app_last=200 crash+0.4 ms rebooted=yes | jbd2 +200/+200 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=588kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+NORMAL os2    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +201/+201 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=552kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+NORMAL os3    app_last=200 crash+0.5 ms rebooted=yes | jbd2 +200/+200 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=548kB Writeback=0kB
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+OFF init journal_mode=delete
# -> DELETE+OFF journal_mode=delete synchronous=0 noSync=1 fullSync=0 syncFlags=0 walSyncFlags=0x00
# -> DELETE+OFF    app    app_last=200 crash+0.0 ms rebooted=no | jbd2 +0/+0 during, +0/+0 after | pages dirty/writeback/cached: t.db=2/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=356kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+OFF    os1    app_last=200 crash+0.2 ms rebooted=yes | jbd2 +0/+0 during, +0/+0 after | pages dirty/writeback/cached: t.db=2/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=484kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=0 max=- integrity=ok log=-
# -> DELETE+OFF    os2    app_last=200 crash+0.2 ms rebooted=yes | jbd2 +0/+0 during, +0/+0 after | pages dirty/writeback/cached: t.db=2/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=516kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=0 max=- integrity=ok log=-
# -> DELETE+OFF    os3    app_last=200 crash+0.3 ms rebooted=yes | jbd2 +0/+0 during, +0/+0 after | pages dirty/writeback/cached: t.db=2/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=500kB Writeback=0kB
# ->   files db=8192 wal=- journal=- shm=- -> rows=0 max=- integrity=ok log=-
# -> WAL+NORMAL    os+15s app_last=200 crash+15064.3 ms rebooted=yes | jbd2 +1/+1 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=656kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=202/0
# ->   t+5.3s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=0/0
# ->   files db=8192 wal=32 journal=- shm=3 whdr(magic=ok frames_in_file=0) -> rows=0 max=- integrity=ok wal.mxFrame=0 log=-
# -> DELETE+FULL   os+15s app_last=200 crash+15045.6 ms rebooted=yes | jbd2 +202/+202 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=584kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   files db=8192 wal=- journal=8720 shm=- jhdr(magic=ok nRec=2 origPages=2) -> rows=199 max=199 integrity=ok log=code 539 "recovered 2 pages"
# -> DELETE+OFF    os+15s app_last=200 crash+15063.0 ms rebooted=yes | jbd2 +0/+0 during, +0/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=544kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=2/0 t.db-wal=-1/0
# ->   t+5.3s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> WAL+NORMAL    os+40s app_last=200 crash+40073.2 ms rebooted=yes | jbd2 +1/+1 during, +1/+1 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=0/0/202 t.db-journal=absent | meminfo Dirty=0kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=202/0
# ->   t+5.4s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=0/0
# ->   t+30.6s jbd2 +1/+1 since the last commit | dirty/writeback t.db=0/0 t.db-wal=0/0
# ->   files db=8192 wal=824032 journal=- shm=32768 whdr(magic=ok frames_in_file=200) -> rows=200 max=200 integrity=ok wal.mxFrame=200 log=code 283 "recovered 200 frames"
# -> DELETE+FULL   os+40s app_last=200 crash+40007.1 ms rebooted=yes | jbd2 +200/+200 during, +1/+0 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=0kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   t+31.2s jbd2 +1/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> DELETE+OFF    os+40s app_last=200 crash+40058.7 ms rebooted=yes | jbd2 +0/+0 during, +1/+1 after | pages dirty/writeback/cached: t.db=0/0/2 t.db-wal=absent t.db-journal=absent | meminfo Dirty=32kB Writeback=0kB
# ->   t+0.0s jbd2 +0/+0 since the last commit | dirty/writeback t.db=2/0 t.db-wal=-1/0
# ->   t+5.2s jbd2 +0/+0 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   t+30.4s jbd2 +1/+1 since the last commit | dirty/writeback t.db=0/0 t.db-wal=-1/0
# ->   files db=8192 wal=- journal=- shm=- -> rows=200 max=200 integrity=ok log=-
# -> == rows found / last id the application saw committed
# -> config        app      os1      os2      os3      os+15s   os+40s
# -> WAL+FULL      200/200  200/200  200/200  200/200  -        -
# -> WAL+NORMAL    200/200  0/200    0/200    0/200    0/200    200/200
# -> DELETE+EXTRA  200/200  200/200  200/200  200/200  -        -
# -> DELETE+FULL   200/200  199/200  199/200  199/200  199/200  200/200
# -> DELETE+NORMAL 200/200  199/200  199/200  199/200  -        -
# -> DELETE+OFF    200/200  0/200    0/200    0/200    200/200  200/200
```

</details>

Bảng cuối của Output là kết quả chính:

<div align="center">

| Cấu hình | Crash ứng dụng | OS crash ngay | OS crash sau 15 s | OS crash sau 40 s |
|:---|---:|---:|---:|---:|
| `WAL` + `FULL` | 200 | 200 | không chạy | không chạy |
| `WAL` + `NORMAL` | 200 | 0 | 0 | 200 |
| `DELETE` + `EXTRA` | 200 | 200 | không chạy | không chạy |
| `DELETE` + `FULL` | 200 | 199 | 199 | 200 |
| `DELETE` + `NORMAL` | 200 | 199 | không chạy | không chạy |
| `DELETE` + `OFF` | 200 | 0 | 200 | 200 |

</div>

Mỗi ô là số row còn lại trên 200 row đã commit. Ô "OS crash ngay" giống nhau ở cả ba lần `os1`, `os2`, `os3`. Hai biến thể chờ 15 s và 40 s chỉ chạy cho `WAL` + `NORMAL`, `DELETE` + `FULL` và `DELETE` + `OFF`, ba trong bốn cấu hình mất dữ liệu khi OS crash ngay. `integrity_check` trả `ok` ở mọi lần. Sáu điều đọc được:

- **Crash ứng dụng không mất gì, ở mọi cấu hình.** Lúc process chết, dữ liệu chưa sync vẫn nằm trong page cache của kernel: `t.db-wal=202/0/202` ở `WAL` + `NORMAL` nghĩa là cả 202 page của file `-wal` đều bẩn. Process khác đọc được dữ liệu đó.
- **`WAL` + `FULL` và `DELETE` + `EXTRA` không mất gì.** Mọi commit đã sync trước khi lệnh `INSERT` trả về.
- **`WAL` + `NORMAL` mất cả 200 commit, không chỉ commit cuối.** Commit ở mức này không sync (dòng `fdatasync(t.db-wal)=1` là lần sync header). Sau khi khởi động lại, `-wal` chỉ còn 32 byte header, và database vẫn đúng như trước khi ghi. Database không hỏng vì file database chưa từng bị ghi: chưa có checkpoint nào, 200 frame còn dưới ngưỡng 1000 ([wal.md mục 4](wal/wal.md#4-checkpoint)).
- **`DELETE` + `FULL` và `DELETE` + `NORMAL` mất đúng commit cuối.** Sau khi khởi động lại, journal 8720 byte của commit 200 xuất hiện lại với header hợp lệ, và lần mở rollback nó (`recovered 2 pages`). Commit đã sync file database, nhưng `unlink()` của journal không được sync. Lab trace ở cuối mục cho thấy phía ext4: lệnh xoá journal nằm trong transaction jbd2 đang mở, và không lời gọi nào của commit đó yêu cầu commit transaction này. Không điều kiện nào của hot journal so journal với nội dung file database ([journal.md mục 4.1](journal/journal.md#41-điều-kiện-của-hot-journal)), nên journal của một commit đã xong trông như journal của commit bị ngắt.
- **`EXTRA` sửa đúng chỗ đó.** Nó sync thư mục sau `unlink()`, nên số sync thư mục tăng từ 200 lên 400. [Tài liệu `PRAGMA synchronous`](https://www.sqlite.org/pragma.html#pragma_synchronous), ở đoạn về `EXTRA`, viết đúng hiện tượng này: *"it is possible that a single transaction that commits right before a power loss might get rolled back upon reboot"*.
- **`OFF` mất hết khi crash ngay, nhưng còn đủ sau 15 s.** Không có sync nào, nên lúc crash, cả 2 page của file database đều bẩn. Timeline cho thấy kernel ghi chúng xuống khoảng 5 s sau. Ghi đè lên block đã có không cần metadata mới, nên sau đó dữ liệu đã bền. `WAL` + `NORMAL` sau 15 s vẫn mất hết, dù page đã được ghi xuống: kích thước mới của file `-wal` là metadata. Lab trace ở cuối mục cho thấy kích thước đó chỉ bền khi jbd2 commit transaction chứa nó, khoảng 30 s sau khi transaction đó mở.

> Phạm vi của lab: một VM, một kernel, ext4 với `commit=30`, và crash ngay sau commit cuối hoặc sau 15 s, 40 s. QEMU ghi đĩa ảo qua page cache của kernel trên host, nên lab mô phỏng OS crash, hay mất điện trên một đĩa tôn trọng lệnh flush. Lab không mô phỏng đĩa mất cache ghi của chính nó, không có sector bị ghi dở, và không crash giữa một commit. `DELETE` + `OFF` không hỏng ở đây chỉ là may: bảng ma trận trong [tài liệu `PRAGMA synchronous`](https://www.sqlite.org/pragma.html#pragma_synchronous) xếp `OFF` ở rollback mode là *"Not consistent"*, vì database có thể hỏng khi OS crash hay mất điện.

Hai kết luận phía ext4 ở trên, về lệnh xoá journal và kích thước của `-wal`, được kiểm bằng lab thứ hai dưới đây. ext4 ghi metadata qua journal của nó, do jbd2 quản lý ([filesystem.md mục 8](../../../filesystem/filesystem.md#8-journaling)). Mỗi thay đổi metadata, như tạo hay xoá file, cấp block, đổi kích thước hay mtime, chạy trong một handle. Handle gắn vào transaction jbd2 đang mở, hoặc mở transaction mới nếu chưa có. jbd2 commit một transaction, tức ghi nó vào journal trên đĩa, khi có lời gọi yêu cầu, hoặc khi timer báo transaction đã quá hạn. Hạn đó, `t_expires`, là lúc transaction mở cộng `commit=30`, tức 30 s ([`transaction.c` dòng 109](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c#L109)). Với `delalloc`, lệnh `write()` chỉ làm bẩn page, và block được cấp khi page được ghi xuống ([filesystem.md mục 6.2](../../../filesystem/filesystem.md#62-cấp-phát-trễ)).

Sync của SQLite đi vào jbd2 theo hai đường:

- **Sync file thường.** `fdatasync()` chờ transaction ghi trong `i_datasync_tid` của inode ([`fsync.c` dòng 102](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L102)). Giá trị này đổi khi một handle cấp block cho file hay đổi kích thước trên đĩa của nó, không đổi khi chỉ mtime đổi ([`extents.c` dòng 4399-4400](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L4399-L4400), [`inode.c` dòng 5071-5072](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5071-L5072) và [dòng 5110](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5110)). Không bật fast commit thì ext4 gọi `jbd2_complete_transaction()` ([`fast_commit.c` dòng 1198-1199](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fast_commit.c#L1198-L1199)). Transaction đó còn mở thì hàm yêu cầu commit nó và chờ. Nó đã commit thì hàm trả về ngay ([`journal.c` dòng 813-834](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L813-L834)), và ext4 chỉ gửi lệnh flush cache của đĩa ([`fsync.c` dòng 111-113](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L111-L113)).
- **Sync thư mục.** Với file không phải file thường, ext4 gọi `ext4_force_commit()` ([`fsync.c` dòng 108-109](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L108-L109)). Hàm này commit transaction đang mở, bất kể process nào mở nó, và không làm gì khi không có transaction nào mở ([`journal.c` dòng 523-551](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L523-L551)).

Lab chạy trong một VM mới, cùng cấu hình với lab trên. Writer làm 3 commit một row ở mỗi cấu hình, rồi chờ 40 s. Nó mở database qua một VFS shim. Trước và sau mỗi lần SQLite đọc, ghi, sync hay xoá file, và quanh lần sync thư mục, shim ghi một dòng vào `trace_marker` của tracefs. Cùng lúc, tracefs ghi event của jbd2 và ext4, lý do của mỗi lượt writeback, và ba kprobe trên đường yêu cầu commit của jbd2. Một script Python ghép marker với event thành một dòng cho mỗi commit. Lần chạy thứ năm lặp lại `DELETE` + `FULL`, kèm một process khác ghi vào một file khác ở hai lúc: trong lần sync thư mục của commit 2, và mỗi 5 ms từ giây 29.9 sau commit cuối. Lần chạy nào có process hệ thống chen vào, như journald, thì được chạy lại. Mỗi writer chạy trong một cgroup mới, như mỗi lần chạy của lab trên bắt đầu trong một phiên ssh mới.

Hai bộ đếm jbd2 của cả hai lab là hai số trên dòng đầu của `/proc/fs/jbd2/vda1-8/info` trong VM: số transaction đã commit, và trong đó số transaction được yêu cầu ([`journal.c` dòng 1164-1167](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L1164-L1167)). Một transaction được đếm là được yêu cầu khi `t_requested` của nó khác 0 lúc commit ([`commit.c` dòng 1107](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c#L1107)). Lời gọi yêu cầu commit đặt `t_requested` ([`journal.c` dòng 491](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L491)). Timer thì chỉ đặt `j_commit_request`, không đặt `t_requested` ([dòng 248-252](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L248-L252)). Cách đọc Output:

<div align="center">

| Ký hiệu | Nghĩa |
|:---|:---|
| `pre`, `c1` tới `c3` | Mở database và chạy các `PRAGMA`, rồi ba commit. Các bước của SQLite theo đúng thứ tự |
| `x7` | 7 bước giống nhau liền nhau |
| `change shm` | `-shm` đổi qua mmap, không đi qua shim |
| `T` | Transaction mà handle đầu tiên của writer gắn vào, ở lần đọc đầu |
| `{+X}` | Bước có handle gắn vào transaction X, hay mở X. Bước đọc, ghi không in lại X khi file đó đã gắn vào X |
| `complete(X)` | Bước yêu cầu commit X qua `jbd2_complete_transaction()` |
| `force(X)` | Bước yêu cầu commit X qua `__jbd2_journal_force_commit()` |
| `stop(X)` | Handle dừng khi X đã quá hạn, và yêu cầu commit X |
| `=X` | Commit của X xong trong lúc bước đó chờ |
| `other` | Như trên, nhưng do process khác |
| `commit X: opened by` | Ai mở X, commit có bắt đầu sau `t_expires` không, và `t_requested` lúc commit |
| `jbd2 counters` | Hai bộ đếm, đọc trước `c1`, sau `c3` và cuối lúc chờ |
| `synced/unlinked inode = marked file` | Mỗi lần sync, xoá mà ext4 thấy đều nằm trong một bước của shim trên đúng file đó |
| `commits of transactions opened by system processes` | Số transaction do process hệ thống mở mà được commit trong lần chạy |

</div>

<details>
<summary>Code</summary>

```bash
#!/usr/bin/env bash
# Which jbd2 (ext4 journal) transaction each SQLite commit step lands in, which
# call makes jbd2 commit it, and what is still uncommitted when a commit
# returns. A whole-program C writer makes 3 one-row commits through a thin VFS
# shim that writes a trace_marker line around each xOpen/xRead/xWrite/
# xTruncate/xSync/xDelete and around the directory fsync; tracefs records jbd2,
# ext4 and writeback events and three kprobe events; then the writer waits
# 40 s with tracing on. Five runs: four journal_mode/synchronous pairs, and
# DELETE+FULL again with a second process that changes another file at two
# chosen moments.
# Needs a disposable Linux VM with an ext4 root, gcc, tracefs, kprobe events
# with BTF arguments (Linux 6.6+) and sudo (or root); runs on the host side.
# Run in a directory that holds the SQLite 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
#   SSH='ssh -p <port> <user>@<vm>' bash jbd2-trace.sh
# SSH is a command prefix that runs one shell command in the guest.
# Set SUDO= (empty) when SSH logs in as root without sudo.
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
SUDO=${SUDO-sudo}
K=3         # one-row commits per run
WAIT=40     # seconds traced after the last commit (ext4 commit=30 in the guest)
CONFIGS="DELETE:FULL DELETE:EXTRA WAL:FULL WAL:NORMAL DELETE:FULL:other"

g() { $SSH "$@"; }

cat > jbd2-trace.c <<'EOF'
// Writer for jbd2-trace.sh (whole-program build; runs as root in the guest).
//   jbd2-trace init  <db> <journal_mode>
//   jbd2-trace write <db> <synchronous> <K> <wait_s> [other]
// write: K one-row commits, then wait_s seconds, then _exit(0) (no close, so
// no checkpoint). Every file step is bracketed by trace_marker lines. With "other",
// a child process (comm "other") appends a line to other.log when asked:
// once during the directory fsync of commit 2, and every 5 ms from 29.9 s
// after the last commit until the jbd2 commit count changes.
#include "sqlite3.c"
#include <stdarg.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>

static int lab_mfd = -1, lab_commit = 0, lab_poke_commit = 0;
static int lab_to_other = -1, lab_from_other = -1;

static void lab_mark(const char *fmt, ...) {
  char b[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (lab_mfd >= 0 && write(lab_mfd, b, n) != n) exit(3);
}

static double lab_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void lab_die(sqlite3 *db, const char *what) {
  printf("error %s: %s\n", what, db ? sqlite3_errmsg(db) : "-");
  exit(1);
}

static void lab_exec(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) lab_die(db, sql);
}

static const char *lab_text(sqlite3 *db, const char *sql, char *buf, size_t n) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) lab_die(db, sql);
  snprintf(buf, n, "-");
  if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
    snprintf(buf, n, "%s", (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  return buf;
}

// The other process appends one line to other.log per byte received.
static void lab_other_loop(int in, int out) {
  char c;
  prctl(PR_SET_NAME, "other");
  dup2(open("/dev/null", O_WRONLY), 1);
  int fd = open("other.log", O_WRONLY | O_APPEND);
  while (fd >= 0 && read(in, &c, 1) == 1) {
    if (write(fd, "line\n", 5) != 5 || write(out, &c, 1) != 1) break;
  }
  _exit(0);
}

static void lab_poke(void) {
  char c = 'x';
  if (write(lab_to_other, &c, 1) != 1 || read(lab_from_other, &c, 1) != 1) exit(4);
}

// Label of a file from its path: journal, wal or db.
static const char *lab_label(const char *path) {
  size_t n = path ? strlen(path) : 0;
  if (n > 8 && strcmp(path + n - 8, "-journal") == 0) return "journal";
  if (n > 4 && strcmp(path + n - 4, "-wal") == 0) return "wal";
  return "db";
}

static void lab_ino(const char *label, const char *path) {
  struct stat st;
  if (stat(path, &st) == 0) lab_mark("lab ino %s %lu", label, (unsigned long)st.st_ino);
}

// The shim. The "unix" VFS gives the database posixIoMethods and journals
// nolockIoMethods; a copy of each gets marker wrappers around xRead, xWrite,
// xTruncate and xSync. The directory fsync inside unixSync()/unixDelete()
// is marked through the overridable system call "openDirectory".
static sqlite3_vfs lab_vfs, *lab_base;
static const sqlite3_io_methods *lab_orig[2];
static sqlite3_io_methods lab_io[2];
static int (*lab_open_dir)(const char *, int *);

#define LAB_NAME(f) lab_label(((unixFile *)(f))->zPath)
#define LAB_ORIG(f) lab_orig[(f)->pMethods == &lab_io[1]]

static int lab_read(sqlite3_file *f, void *b, int n, sqlite3_int64 off) {
  lab_mark("lab step read %s", LAB_NAME(f));
  int rc = LAB_ORIG(f)->xRead(f, b, n, off);
  lab_mark("lab done");
  return rc;
}

static int lab_write(sqlite3_file *f, const void *b, int n, sqlite3_int64 off) {
  lab_mark("lab step write %s", LAB_NAME(f));
  int rc = LAB_ORIG(f)->xWrite(f, b, n, off);
  lab_mark("lab done");
  return rc;
}

static int lab_truncate(sqlite3_file *f, sqlite3_int64 size) {
  lab_mark("lab step truncate %s", LAB_NAME(f));
  int rc = LAB_ORIG(f)->xTruncate(f, size);
  lab_mark("lab done");
  return rc;
}

static int lab_sync(sqlite3_file *f, int flags) {
  lab_mark("lab step sync %s", LAB_NAME(f));
  int rc = LAB_ORIG(f)->xSync(f, flags);
  lab_mark("lab done");
  return rc;
}

// Runs right before SQLite fsyncs the directory; the marker opens the step.
static int lab_opendir(const char *path, int *fd) {
  lab_mark("lab step sync dir");
  if (lab_to_other >= 0 && lab_commit == lab_poke_commit) {
    lab_poke();
    lab_poke_commit = 0;
  }
  return lab_open_dir(path, fd);
}

static int lab_open(sqlite3_vfs *v, sqlite3_filename name, sqlite3_file *f, int flags, int *out) {
  (void)v;
  lab_mark("lab step open %s", lab_label(name));
  int rc = lab_base->xOpen(lab_base, name, f, flags, out);
  if (rc == SQLITE_OK && f->pMethods) {
    int i = 0;
    while (i < 2 && lab_orig[i] && lab_orig[i] != f->pMethods) i++;
    if (i == 2) { printf("error: a third io_methods\n"); exit(1); }
    if (!lab_orig[i]) {
      lab_orig[i] = f->pMethods;
      lab_io[i] = *f->pMethods;
      lab_io[i].xRead = lab_read;
      lab_io[i].xWrite = lab_write;
      lab_io[i].xTruncate = lab_truncate;
      lab_io[i].xSync = lab_sync;
    }
    f->pMethods = &lab_io[i];
    lab_ino(lab_label(name), name);
  }
  lab_mark("lab done");
  return rc;
}

static int lab_delete(sqlite3_vfs *v, const char *name, int dirSync) {
  (void)v;
  lab_mark("lab step delete %s", lab_label(name));
  int rc = lab_base->xDelete(lab_base, name, dirSync);
  lab_mark("lab done");
  return rc;
}

// "N transactions (M requested)" of the jbd2 journal of the file system of ".".
static int lab_jbd2(unsigned long *tx, unsigned long *req) {
  struct stat st;
  char path[128], line[128], dev[64] = "";
  if (stat(".", &st) != 0) return -1;
  snprintf(path, sizeof path, "/sys/dev/block/%u:%u/uevent", major(st.st_dev), minor(st.st_dev));
  FILE *f = fopen(path, "r");
  while (f && fgets(line, sizeof line, f))
    if (sscanf(line, "DEVNAME=%63s", dev) == 1) break;
  if (f) fclose(f);
  snprintf(path, sizeof path, "/proc/fs/jbd2/%s-8/info", dev);
  f = fopen(path, "r");
  if (!f) return -1;
  int n = fscanf(f, "%lu transactions (%lu requested)", tx, req);
  fclose(f);
  return n == 2 ? 0 : -1;
}

static unsigned long lab_counters(const char *when) {
  unsigned long tx = 0, rq = 0;
  if (lab_jbd2(&tx, &rq) == 0) lab_mark("lab jbd2 %s %lu %lu", when, tx, rq);
  return tx;
}

static int cmd_init(const char *name, const char *mode) {
  sqlite3 *db;
  char sql[64], buf[32];
  if (sqlite3_open(name, &db) != SQLITE_OK) lab_die(db, "open");
  lab_exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)");
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  lab_text(db, sql, buf, sizeof buf);
  sqlite3_close(db);
  return 0;
}

static int cmd_write(const char *name, const char *level, int k, int wait_s, int other) {
  sqlite3 *db;
  sqlite3_stmt *ins;
  char sql[64], jm[32], sy[32];
  lab_mfd = open("/sys/kernel/tracing/trace_marker", O_WRONLY);
  if (lab_mfd < 0) { printf("error: trace_marker\n"); return 1; }
  lab_mark("lab pid %d", (int)getpid());
  if (other) {
    int a[2], b[2];
    if (pipe(a) || pipe(b)) return 1;
    pid_t pid = fork();
    if (pid == 0) {
      close(a[1]);
      close(b[0]);
      lab_other_loop(a[0], b[1]);
    }
    close(a[0]);
    close(b[1]);
    lab_to_other = a[1];
    lab_from_other = b[0];
    lab_poke_commit = 2;
    lab_mark("lab other %d", (int)pid);
  }
  lab_base = sqlite3_vfs_find(0);
  lab_vfs = *lab_base;
  lab_vfs.zName = "lab";
  lab_vfs.xOpen = lab_open;
  lab_vfs.xDelete = lab_delete;
  sqlite3_vfs_register(&lab_vfs, 1);
  lab_open_dir = (int (*)(const char *, int *))lab_base->xGetSystemCall(lab_base, "openDirectory");
  lab_base->xSetSystemCall(lab_base, "openDirectory", (sqlite3_syscall_ptr)lab_opendir);
  lab_ino("dir", ".");
  if (sqlite3_open(name, &db) != SQLITE_OK) lab_die(db, "open");
  snprintf(sql, sizeof sql, "PRAGMA synchronous=%s", level);
  lab_exec(db, sql);
  printf("journal_mode=%s synchronous=%s\n", lab_text(db, "PRAGMA journal_mode", jm, sizeof jm),
         lab_text(db, "PRAGMA synchronous", sy, sizeof sy));
  if (sqlite3_prepare_v2(db, "INSERT INTO t(id, v) VALUES(?1, printf('%08d', ?1))", -1, &ins, 0))
    lab_die(db, "prepare");
  lab_counters("start");
  for (int i = 1; i <= k; i++) {
    lab_commit = i;
    lab_mark("lab commit %d", i);
    sqlite3_bind_int(ins, 1, i);
    if (sqlite3_step(ins) != SQLITE_DONE) lab_die(db, "insert");
    sqlite3_reset(ins);
    lab_mark("lab committed %d", i);
    lab_ino("shm", "t.db-shm");
  }
  double t_last = lab_s();
  unsigned long tx = lab_counters("last");
  lab_mark("lab wait %d", wait_s);
  if (other) {
    // The open transaction expires 30 s after it opened (just before the
    // last commit returned); append every 5 ms around that moment.
    while (lab_s() - t_last < 29.9) usleep(10000);
    while (lab_s() - t_last < 32.0 && lab_counters("poll") == tx) {
      lab_poke();
      usleep(5000);
    }
  }
  while (lab_s() - t_last < wait_s) usleep(100000);
  lab_counters("end");
  lab_mark("lab end");
  if (other) {
    close(lab_to_other);  // the other process reads EOF and exits
    wait(0);
  }
  _exit(0);
}

int main(int argc, char **argv) {
  setvbuf(stdout, 0, _IONBF, 0);
  if (argc == 4 && strcmp(argv[1], "init") == 0) return cmd_init(argv[2], argv[3]);
  if ((argc == 6 || argc == 7) && strcmp(argv[1], "write") == 0)
    return cmd_write(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]), argc == 7);
  fprintf(stderr, "usage: see the comment at the top\n");
  return 2;
}
EOF

# Guest-side check of one traced run: "noisy" when a process other than the
# writer, the other process and the flusher (kworker) asked for a jbd2 commit,
# or opened a transaction that was committed (journald, cron, ...).
cat > jbd2-noise.py <<'EOF'
import re, sys
line = re.compile(r'^\s*(.+?)-(\d+)\s+\[\d+\]\s+\S+\s+[\d.]+: (\w+): (.*)$')
mine, opener, noisy = set(), {}, False
for ln in open(sys.argv[1]):
    m = line.match(ln)
    if not m:
        continue
    comm, pid, name, rest = m.groups()
    a = rest.split()
    if name == 'tracing_mark_write' and a[1] in ('pid', 'other'):
        mine.add(a[2])
    ok = pid in mine or comm.startswith('kworker')
    if name == 'jbd2_handle_start':
        opener.setdefault(re.search(r'tid (\d+)', rest).group(1), ok)
    if name == 'lsc' and not ok:
        noisy = True
    if name == 'jbd2_start_commit' and not opener.get(re.search(r'transaction (\d+)', rest).group(1), True):
        noisy = True
print('noisy' if noisy else 'quiet')
EOF

# Guest work directory on the root file system (never tmpfs).
D=$(g "$SUDO mktemp -d /var/tmp/jbd2.XXXXXX") && g "$SUDO chmod 755 $D" || exit 1
for f in sqlite3.c sqlite3.h jbd2-trace.c jbd2-noise.py; do
  g "$SUDO tee $D/$f >/dev/null" < "$f" || exit 1
done

# Everything else runs in one root shell in the guest, so that no new login
# (sshd, sudo and journald writes) happens while a run is traced. Each writer
# runs in a new, empty cgroup (as each power-crash run did in its new ssh
# session): there the flusher wrote dirty pages back about 5 s after a write,
# in a cgroup that had already written a lot only after about 30 s.
g "$SUDO bash -s" > jbd2-trace.raw <<GUEST
cd $D || exit 1
gcc -O2 -Wall -DHAVE_FDATASYNC=1 jbd2-trace.c -lm -o jbd2-trace 2>build.err
echo "@build exit=\$? warnings=\$(grep -c warning: build.err)"
echo "@kernel \$(uname -r)"
dev=\$(findmnt -n -o SOURCE -T . | sed 's|.*/||')
echo "@mount \$(findmnt -n -o FSTYPE -T .) \$(grep -E '^(data|commit|delalloc)' /proc/fs/ext4/\$dev/options | tr '\n' ' ')"
T=/sys/kernel/tracing
ev="jbd2/jbd2_start_commit jbd2/jbd2_end_commit jbd2/jbd2_handle_start ext4/ext4_sync_file_enter ext4/ext4_unlink_enter ext4/ext4_mark_inode_dirty writeback/writeback_start"
for e in \$ev; do [ -d \$T/events/\$e ] || echo "@missing event \$e"; done
echo 0 > \$T/tracing_on
[ -d \$T/events/lab/lsc ] && echo '!stacktrace' > \$T/events/lab/lsc/trigger
echo 0 > \$T/events/enable
echo > \$T/kprobe_events
# lsc: entry of __jbd2_log_start_commit (the only place that sets t_requested),
# lscr: its return value (1 = this call requested the commit) and its caller,
# jct: entry of the commit of the running transaction: tid, t_requested,
# t_start, t_expires (jiffies) and jiffies now.
echo 'p:lab/lsc __jbd2_log_start_commit target' >> \$T/kprobe_events
echo 'r:lab/lscr __jbd2_log_start_commit ret=\$retval' >> \$T/kprobe_events
echo 'p:lab/jct jbd2_journal_commit_transaction tid=journal->j_running_transaction->t_tid rq=journal->j_running_transaction->t_requested:u64 start=journal->j_running_transaction->t_start:u64 exp=journal->j_running_transaction->t_expires:u64 now=@jiffies_64:u64' >> \$T/kprobe_events
echo 8192 > \$T/buffer_size_kb
for e in \$ev lab; do echo 1 > \$T/events/\$e/enable; done
echo stacktrace > \$T/events/lab/lsc/trigger
command -v journalctl >/dev/null && journalctl --sync
sleep 3
# A run that system processes disturbed (see jbd2-noise.py) is repeated, up to
# 4 attempts; jbd2-trace.raw records each attempt (@attempt lines).
for c in $CONFIGS; do
  m=\${c%%:*}; s=\$(echo \$c | cut -d: -f2); o=\$(echo \$c | cut -d: -f3)
  for a in 1 2 3 4; do
    r=run-\$(echo \$c | tr 'A-Z:' 'a-z-')-\$a
    mkdir \$r && cd \$r && ../jbd2-trace init t.db \$m && : > other.log && sync
    echo > \$T/trace
    echo 1 > \$T/tracing_on
    cg=/sys/fs/cgroup/jbd2-lab-\$r
    mkdir \$cg
    set=\$(bash -c 'echo \$\$ > "\$0/cgroup.procs" && exec "\$@"' \$cg ../jbd2-trace write t.db \$s $K $WAIT \$o)
    echo 0 > \$T/tracing_on
    rmdir \$cg
    grep -v '^#' \$T/trace > trace.txt
    cd ..
    q=\$(python3 jbd2-noise.py \$r/trace.txt)
    echo "@attempt \$c \$a \$q"
    [ \$q = quiet ] && break
  done
  echo "@config \$c \$set"
  cat \$r/trace.txt
done
echo 0 > \$T/events/enable
echo '!stacktrace' > \$T/events/lab/lsc/trigger
echo > \$T/kprobe_events
GUEST

python3 - jbd2-trace.raw <<'PY'
# Turns the raw trace into one line per commit: the SQLite steps in order (from
# the markers) and, in braces, what the kernel did inside each step.
# Transactions are named relative to T, the transaction that holds the writer's
# first file-system change. "+T+1": a handle of this step joined T+1;
# "complete(X)", "force(X)", "stop(X)": this step requested the commit of X
# through jbd2_complete_transaction (fsync of a regular file),
# jbd2_journal_force_commit (fsync of a directory) or jbd2_journal_stop
# (a handle stopped after its transaction expired); "=X": the commit of X
# ended inside this step; "other...": the same for the other process.
import re, sys, math
LINE = re.compile(r'^\s*(.+?)-(\d+)\s+\[\d+\]\s+\S+\s+([\d.]+): (\w+): (.*)$')
WHO = {'W': 'writer', 'O': 'other process', 'K': 'writeback', 'J': 'jbd2', 'B': 'system process', '?': '?'}
raw = open(sys.argv[1]).read().split('\n')
sections, cur = [], None
for ln in raw:
    if ln.startswith('@config'):
        cur = {'head': ln.split()[1], 'set': ' '.join(ln.split()[2:]), 'lines': []}
        sections.append(cur)
    elif ln.startswith('@attempt'):
        continue
    elif ln.startswith('@'):
        print(ln[1:].strip())
    elif cur is not None:
        cur['lines'].append(ln)

def num(rest, key):
    return int(re.search(key + r'[= ](\d+)', rest).group(1))

def parse(lines):
    ev = []
    for i, ln in enumerate(lines):
        m = LINE.match(ln)
        if not m:
            continue
        comm, pid, ts, name, rest = m.groups()
        stack = []
        if name == 'lsc':
            k = i + 2
            while i + 1 < len(lines) and '<stack trace>' in lines[i + 1] and k < len(lines) and lines[k].startswith(' =>'):
                stack.append(lines[k][4:].strip())
                k += 1
        ev.append((comm, pid, float(ts), name, rest, stack))
    return ev

for sec in sections:
    mode, sync = sec['head'].split(':')[:2]
    other = sec['head'].endswith(':other')
    print('== %s+%s%s: %s' % (mode, sync, ' with other process' if other else '', sec['set']))
    ev = parse(sec['lines'])
    wpid = hpid = None
    ino = {}
    for comm, pid, ts, name, rest, _ in ev:
        a = rest.split()
        if name == 'tracing_mark_write' and a[1] in ('pid', 'other', 'ino'):
            if a[1] == 'pid': wpid = a[2]
            if a[1] == 'other': hpid = a[2]
            if a[1] == 'ino': ino[a[3]] = a[2]
    base, opened, last_tid, pend, reason = None, {}, {}, {}, {}
    steps, step, phase, cnt = [], None, 'pre', {}
    commits, t_last, late, wb, other_done = {}, None, [], {}, False
    nsync = nunlink = bad = 0
    def rel(t):
        return 'T' if t == base else 'T%+d' % (t - base)
    seen_ft = set()
    def add(tok):
        # A read/write/change handle that joins a transaction this file already
        # joined earlier is not shown (whether an atime or mtime update happens
        # depends on whether a 1 ms jiffy boundary fell in between).
        if step is None or tok in step['eff']:
            return
        if tok.startswith('+'):
            key = (step['op'].split()[-1], tok)
            if key in seen_ft and step['op'].split()[0] in ('read', 'write', 'change'):
                return
            seen_ft.add(key)
        step['eff'].append(tok)
    def note(ts, txt, timed=False):
        if phase == 'after':
            late.append((math.floor(ts - t_last) if timed else None, txt))
        else:
            late.append((phase, txt))
    for comm, pid, ts, name, rest, stack in ev:
        who = 'W' if pid == wpid else 'O' if pid == hpid else 'K' if comm.startswith('kworker') else 'J' if comm.startswith('jbd2/') else 'B'
        if name == 'tracing_mark_write':
            a = rest.split()
            if who != 'W':
                continue
            if a[1] == 'step':
                step = {'op': a[2] + ' ' + a[3], 'n': 1, 'eff': [], 'c': phase, 'file': a[3]}
                steps.append(step)
            elif a[1] == 'done':
                step = None
            elif a[1] == 'commit':
                phase = 'c' + a[2]
            elif a[1] == 'committed':
                phase, t_last = 'after', ts
            elif a[1] == 'jbd2':
                cnt[a[2]] = (int(a[3]), int(a[4]))
            elif a[1] == 'end':
                break
            continue
        if name == 'writeback_start':
            reason[pid] = re.search(r'reason=(\w+)', rest).group(1)
            continue
        if name == 'jbd2_handle_start':
            tid = num(rest, 'tid')
            last_tid[pid] = tid
            if who == 'W' and base is None:
                base = tid
            opened.setdefault(tid, (who, ts))
            if base is None:
                continue
            if who == 'W':
                if step is None or step.get('free'):
                    step = {'op': 'change', 'n': 1, 'eff': ['+' + rel(tid)], 'c': phase, 'free': True}
                    steps.append(step)
                else:
                    add('+' + rel(tid))
            elif who == 'O':
                if phase == 'after':
                    if not other_done:
                        note(ts, 'other process appends, joined ' + rel(tid))
                else:
                    add('other+' + rel(tid))
        elif name == 'ext4_mark_inode_dirty' and base is not None:
            n = re.search(r'ino (\d+)', rest).group(1)
            if who == 'W' and step is not None and step.get('free') and step['op'] == 'change' and n in ino:
                step['op'] = 'change ' + ino[n]
                add(step['eff'].pop())
            if who != 'K' or n not in ino:
                continue
            tid = last_tid.get(pid)
            if phase == 'after':
                if 'mpage_map_and_submit_extent' not in rest:
                    continue
                key = (math.floor(ts - t_last), rel(tid), reason.get(pid, '?'))
                if key not in wb:
                    wb[key] = []
                    late.append((key[0], wb[key]))
                if ino[n] not in wb[key]:
                    wb[key].append(ino[n])
            else:
                add('+' + rel(tid))
        elif name in ('ext4_sync_file_enter', 'ext4_unlink_enter') and who == 'W':
            n = re.search(r'ino (\d+)', rest).group(1)
            if name == 'ext4_sync_file_enter':
                nsync += 1
            else:
                nunlink += 1
            if step is None or ino.get(n) != step.get('file'):
                bad += 1
        elif name == 'lsc':
            how = 'stop' if 'jbd2_journal_stop' in stack else 'force' if 'jbd2_journal_force_commit' in stack else 'complete' if 'ext4_fc_commit' in stack else '?'
            pend[pid] = (num(rest, 'target'), how)
        elif name == 'lscr' and pid in pend:
            tgt, how = pend.pop(pid)
            if rest.strip().endswith('ret=1') and base is not None:
                tok = '%s(%s)' % (how, rel(tgt))
                if who == 'W' and step is not None:
                    add(tok)
                elif who == 'O' and phase != 'after':
                    add('other:' + tok)
                else:
                    note(ts, WHO[who] + ' ' + tok)
                    other_done = other_done or who == 'O'
        elif name == 'jct' and base is not None:
            tid = num(rest, 'tid')
            commits[tid] = {'rq': num(rest, 'rq'), 'exp': num(rest, 'exp'), 'now': num(rest, 'now'), 'ts': ts}
        elif name == 'jbd2_end_commit' and base is not None:
            tid = num(rest, 'transaction')
            if step is not None and phase != 'after':
                add('=' + rel(tid))
            else:
                c, o = commits[tid], opened.get(tid, ('?', None))
                note(ts, 'commit %s: opened by %s, started at jiffies >= t_expires: %s, t_requested: %s' % (
                    rel(tid), WHO[o[0]], 'yes' if c['now'] >= c['exp'] else 'no', 'yes' if c['rq'] else 'no'))
    merged = []
    for s in steps:
        if s['op'].startswith('change') and merged and merged[-1]['op'] == s['op'] and merged[-1]['c'] == s['c']:
            merged[-1]['eff'] += [t for t in s['eff'] if t not in merged[-1]['eff']]
        elif merged and merged[-1]['op'] == s['op'] and merged[-1]['c'] == s['c'] and merged[-1]['eff'] == s['eff']:
            merged[-1]['n'] += 1
        else:
            merged.append(s)
    for ph in ['pre'] + ['c%d' % i for i in range(1, 10)]:
        toks = []
        for s in merged:
            if s['c'] == ph:
                t = s['op'] + (' x%d' % s['n'] if s['n'] > 1 else '')
                toks.append(t + ('{' + ' '.join(s['eff']) + '}' if s['eff'] else ''))
        if toks:
            print('%-4s %s' % (ph, ' | '.join(toks)))
        for p, txt in late:
            if p == ph:
                print('  in %s outside a step: %s' % (ph, txt))
    seen = set()
    for p, txt in late:
        if isinstance(txt, list):
            key = [k for k, v in wb.items() if v is txt][0]
            txt = 'flusher writeback (reason %s): i_disksize of %s -> %s' % (key[2], ', '.join(sorted(txt)), key[1])
        if isinstance(p, str) or txt in seen:
            continue
        seen.add(txt)
        print('  %s%s' % ('' if p is None else '+%d s ' % p, txt))
    bgc = sum(1 for t in commits if opened.get(t, ('?',))[0] == 'B')
    s0, s1, s2 = cnt['start'], cnt['last'], cnt['end']
    print('  jbd2 counters: +%d/+%d during c1-c3, +%d/+%d during the wait | synced/unlinked inode = marked file: %s (%d/%d) | commits of transactions opened by system processes: %d' % (
        s1[0] - s0[0], s1[1] - s0[1], s2[0] - s1[0], s2[1] - s1[1], 'yes' if bad == 0 else 'no', nsync, nunlink, bgc))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
SSH='ssh -p <port> <user>@<vm>' bash jbd2-trace.sh
# -> build exit=0 warnings=0
# -> kernel 6.8.0-147-generic
# -> mount ext4 delalloc commit=30 data=ordered
# -> == DELETE+FULL: journal_mode=delete synchronous=2
# -> pre  open db | read db{+T} | read db
# -> c1   read db x2 | open journal{+T} | write journal x7 | read journal | sync journal{+T complete(T) =T} | sync dir | write journal{+T+1} | sync journal | write db{+T+1} | write db | sync db | delete journal{+T+1}
# -> c2   read db | open journal{+T+1} | write journal x7 | read journal | sync journal{+T+1 complete(T+1) =T+1} | sync dir | write journal{+T+2} | sync journal | write db{+T+2} | write db | sync db | delete journal{+T+2}
# -> c3   read db | open journal{+T+2} | write journal x7 | read journal | sync journal{+T+2 complete(T+2) =T+2} | sync dir | write journal{+T+3} | sync journal | write db{+T+3} | write db | sync db | delete journal{+T+3}
# ->   commit T+3: opened by writer, started at jiffies >= t_expires: yes, t_requested: no
# ->   jbd2 counters: +3/+3 during c1-c3, +1/+0 during the wait | synced/unlinked inode = marked file: yes (12/3) | commits of transactions opened by system processes: 0
# -> == DELETE+EXTRA: journal_mode=delete synchronous=3
# -> pre  open db | read db{+T} | read db
# -> c1   read db x2 | open journal{+T} | write journal x7 | read journal | sync journal{+T complete(T) =T} | sync dir | write journal{+T+1} | sync journal | write db{+T+1} | write db | sync db | delete journal{+T+1} | sync dir{force(T+1) =T+1}
# -> c2   read db{+T+2} | open journal{+T+2} | write journal x7 | read journal | sync journal{+T+2 complete(T+2) =T+2} | sync dir | write journal{+T+3} | sync journal | write db{+T+3} | write db | sync db | delete journal{+T+3} | sync dir{force(T+3) =T+3}
# -> c3   read db{+T+4} | open journal{+T+4} | write journal x7 | read journal | sync journal{+T+4 complete(T+4) =T+4} | sync dir | write journal{+T+5} | sync journal | write db{+T+5} | write db | sync db | delete journal{+T+5} | sync dir{force(T+5) =T+5}
# ->   jbd2 counters: +6/+6 during c1-c3, +0/+0 during the wait | synced/unlinked inode = marked file: yes (15/3) | commits of transactions opened by system processes: 0
# -> == WAL+FULL: journal_mode=wal synchronous=2
# -> pre  open db | read db{+T} | read db | open wal{+T} | change shm{+T} | read db
# -> c1   read db | write wal | sync wal{+T complete(T) =T} | sync dir | write wal{+T+1} | write wal | sync wal{+T+1 complete(T+1) =T+1} | change shm{+T+2}
# -> c2   write wal{+T+2} | write wal | sync wal{+T+2 complete(T+2) =T+2}
# -> c3   write wal{+T+3} | write wal | sync wal{+T+3 complete(T+3) =T+3}
# ->   +5 s flusher writeback (reason background): i_disksize of shm -> T+4
# ->   commit T+4: opened by writeback, started at jiffies >= t_expires: yes, t_requested: no
# ->   jbd2 counters: +4/+4 during c1-c3, +1/+0 during the wait | synced/unlinked inode = marked file: yes (5/0) | commits of transactions opened by system processes: 0
# -> == WAL+NORMAL: journal_mode=wal synchronous=1
# -> pre  open db | read db{+T} | read db | open wal{+T} | change shm{+T} | read db
# -> c1   read db | write wal | sync wal{+T complete(T) =T} | sync dir | write wal{+T+1} | write wal | change shm{+T+1}
# -> c2   write wal x2
# -> c3   write wal x2
# ->   +5 s flusher writeback (reason background): i_disksize of shm, wal -> T+1
# ->   commit T+1: opened by writer, started at jiffies >= t_expires: yes, t_requested: no
# ->   jbd2 counters: +1/+1 during c1-c3, +1/+0 during the wait | synced/unlinked inode = marked file: yes (2/0) | commits of transactions opened by system processes: 0
# -> == DELETE+FULL with other process: journal_mode=delete synchronous=2
# -> pre  open db | read db{+T} | read db
# -> c1   read db x2 | open journal{+T} | write journal x7 | read journal | sync journal{+T complete(T) =T} | sync dir | write journal{+T+1} | sync journal | write db{+T+1} | write db | sync db | delete journal{+T+1}
# -> c2   read db | open journal{+T+1} | write journal x7 | read journal | sync journal{+T+1 complete(T+1) =T+1} | sync dir{other+T+2 force(T+2) =T+2} | write journal{+T+3} | sync journal | write db{+T+3} | write db | sync db | delete journal{+T+3}
# -> c3   read db | open journal{+T+3} | write journal x7 | read journal | sync journal{+T+3 complete(T+3) =T+3} | sync dir | write journal{+T+4} | sync journal | write db{+T+4} | write db | sync db | delete journal{+T+4}
# ->   other process appends, joined T+4
# ->   other process stop(T+4)
# ->   commit T+4: opened by writer, started at jiffies >= t_expires: yes, t_requested: yes
# ->   jbd2 counters: +4/+4 during c1-c3, +1/+1 during the wait | synced/unlinked inode = marked file: yes (12/3) | commits of transactions opened by system processes: 0
```

</details>

**`DELETE` + `FULL`.** Commit 1 đi qua sáu bước:

1. Tạo journal gắn vào T.
2. Lần sync journal đầu ghi page của journal xuống. ext4 cấp block cho journal trong T, nên `i_datasync_tid` của journal là T, và `complete(T)` commit T.
3. Lần sync thư mục ngay sau đó không thấy transaction nào mở, nên không commit gì.
4. Lần ghi `nRec` đổi mtime của journal và mở T+1.
5. Lần sync journal thứ hai và lần sync file database không commit gì. Sau lần cấp block, hai file chỉ có ghi đè trong block đã cấp và đổi mtime, nên `i_datasync_tid` của chúng vẫn là transaction đã commit.
6. Lệnh xoá journal gắn vào T+1. Không bước nào sau đó yêu cầu commit T+1.

T+1 chỉ được commit ở lần sync journal đầu của commit 2, `sync journal{+T+1 complete(T+1) =T+1}`. Riêng commit cuối không có lần sync nào sau nó. Dòng `commit T+3` cho thấy timer commit transaction chứa lệnh xoá journal sau `t_expires`, tức hơn 30 s sau khi transaction đó mở, và không có yêu cầu nào. OS crash trong khoảng đó thì journal xuất hiện lại sau khi khởi động, đúng như lab power-crash.

Vì vậy mỗi commit `DELETE` + `FULL` có đúng một transaction được yêu cầu: `+3/+3` ở đây, `+200/+200` ở lab power-crash. `DELETE` + `NORMAL` chỉ bỏ lần sync journal đầu ([journal.md mục 2.3](journal/journal.md#23-điểm-commit)), nên lần sync journal duy nhất làm việc của bước 2, và cũng có một transaction mỗi commit. Điều này suy từ source và trace của `FULL`, vì lab trace không chạy `NORMAL`.

Vài lần chạy `DELETE` + `FULL` và `DELETE` + `NORMAL` ở lab power-crash đếm `+201`, tức có một transaction thừa. Lần chạy thứ năm cho thấy một cách transaction thừa xuất hiện. Process khác ghi vào `other.log` ngay trước lần sync thư mục của commit 2, nên mở T+2. Lần sync thư mục commit T+2, dù T+2 không chứa thay đổi nào của writer: `sync dir{other+T+2 force(T+2) =T+2}`. Bộ đếm thành `+4/+4` thay vì `+3/+3`. Lab power-crash không bật trace, nên không biết transaction thừa ở đó có đến từ cơ chế này không, và process nào mở nó. Lần chờ 15 s đếm `+202`, tức hai transaction thừa, và cũng không được trace.

**`DELETE` + `EXTRA`.** Giống `FULL` tới lệnh xoá journal. Sau đó `EXTRA` sync thư mục lúc T+1 đang mở với lệnh xoá trong đó, nên `force(T+1)` commit T+1 trước khi lệnh `INSERT` trả về. Mỗi commit có hai transaction được yêu cầu: `+6/+6` ở đây, 400 cho 200 commit. Sau commit cuối không còn gì mở, nên lúc chờ không có commit nào. Lab power-crash đếm `+401` ở cả bốn lần chạy `EXTRA`. Transaction thứ 401 không được giải thích, vì các lần chạy đó không được trace.

**`WAL` + `FULL`.** Lần sync header của `-wal` cấp block đầu của file và commit T. Mỗi frame dài $24 + 4096 = 4120$ byte, hơn một block, nên frame của mỗi commit đi vào ít nhất một block mới. Lần sync ở cuối commit cấp block đó và commit transaction đang mở. Bộ đếm là $1 + 3 = 4$ ở đây, và $1 + 200 = 201$ ở lab power-crash. Lần ghi đầu qua mmap vào `-shm` sau commit 1 đổi mtime và mở T+2. Khoảng 5 s sau commit cuối, một lượt writeback ghi `-shm` xuống và nâng kích thước trên đĩa của nó trong T+4, transaction mà lượt writeback mở. Timer commit T+4 khoảng 30 s sau đó.

**`WAL` + `NORMAL`.** Chỉ lần sync header commit, nên bộ đếm là `+1/+1`, như ở lab power-crash. Frame đầu của commit 1 đổi mtime của `-wal` và mở T+1. Commit 2 và 3 chỉ ghi, không sync. Frame mới nằm trong block chưa cấp, nên lệnh ghi không đổi kích thước trên đĩa ([`inode.c` dòng 2974-2983](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L2974-L2983)). Khoảng 5 s sau commit cuối, một lượt writeback cấp block cho `-wal` và `-shm`, rồi nâng kích thước trên đĩa của chúng trong T+1 ([`inode.c` dòng 2259-2276](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L2259-L2276)). Không lời gọi nào yêu cầu commit T+1, nên timer commit nó khoảng 30 s sau khi nó mở (dòng `commit T+1`). Trước lúc đó, inode trên đĩa vẫn ghi `-wal` dài 32 byte, kích thước đã commit trong T. Đó là `wal=32` của lần OS crash sau 15 s ở lab power-crash, dù page của `-wal` đã được ghi xuống từ giây thứ 5.

Lượt writeback ở hai cấu hình `WAL` có lý do `background`. Đó không phải lượt ghi page đã bẩn quá 30 s (`dirty_expire_centisecs` = 3000 ở Output của lab trên). Lab không kiểm điều gì làm kernel chạy lượt đó sau 5 s, nên con số 5 s chỉ đúng cho điều kiện của lab, nơi mỗi writer chạy trong một cgroup mới.

**Sau commit cuối.** Ở lab power-crash, `DELETE` + `FULL` chờ 40 s đếm `+1/+0 after`: một transaction được commit mà không có yêu cầu. Đó là transaction chứa lệnh xoá journal của commit 200, do timer commit, như dòng `commit T+3` ở trên. `WAL` + `NORMAL` và `DELETE` + `OFF` chờ 40 s thì đếm `+1/+1 after`, tức transaction có yêu cầu. Một handle dừng khi transaction của nó đã quá hạn thì yêu cầu commit transaction đó ([`transaction.c` dòng 1940-1949](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c#L1940-L1949)). Lần chạy thứ năm cho thấy nhánh này: process khác ghi sau `t_expires`, handle của nó yêu cầu commit (`stop(T+4)`), và commit có `t_requested: yes`, bộ đếm `+1/+1`. Lab power-crash không bật trace, nên không biết handle nào đã yêu cầu commit ở hai lần chạy đó.

`DELETE` + `OFF` đếm `+0/+0` trong lúc chạy. Cấu hình này không gọi sync nào (dòng strace của lab power-crash), nên không có yêu cầu commit nào, và bộ đếm cho thấy timer cũng chưa commit gì trước khi crash. Lab trace không chạy cấu hình này.

Lab trace chỉ chạy 3 commit mỗi cấu hình. Số của 200 commit ở trên suy từ mẫu lặp lại ở mỗi commit, trừ các số đã ghi là không giải thích được. Với `commit=5`, giá trị mặc định của ext4 ([`super.c` dòng 5242](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5242)), timer commit sau khoảng 5 s thay vì 30 s.

### 3.5. Chọn journal mode và synchronous

Mục 3.2 và 3.4 đo hai thứ mà mỗi cấu hình đánh đổi: thời gian một commit và số commit còn lại sau OS crash. Bảng dưới gom chúng theo yêu cầu của ứng dụng:

<div align="center">

| Yêu cầu | Cấu hình | Căn cứ |
|:---|:---|:---|
| Commit đã trả về thì còn sau OS crash hay mất điện | `WAL` + `FULL`, hay `DELETE` + `EXTRA` khi không dùng được WAL | Không mất commit nào trong lab (mục 3.4) |
| Mất các commit gần nhất cũng được, miễn không hỏng | `WAL` + `NORMAL` | Có thể mất mọi commit từ lần sync `-wal` cuối, nhưng không hỏng (mục 3.4) |
| Reader đọc trong lúc writer ghi | `WAL` | Reader đọc snapshot, không chờ writer ([concurrency.md mục 4](../concurrency/concurrency.md#4-reader-và-writer-ở-wal-mode)) |
| Dữ liệu dựng lại được, bỏ file sau crash | `MEMORY` hay `OFF`, cùng `synchronous=OFF` | Crash giữa transaction có thể làm hỏng database ([journal.md mục 5.3](journal/journal.md#53-crash-giữa-transaction)) |

</div>

Thời gian một commit một row của các cấu hình đó, trung vị trên ZFS ở máy đo (mục 3.2): `WAL` + `FULL` 1.1 ms, `DELETE` + `EXTRA` 4.8 ms, `WAL` + `NORMAL` 18 µs, `MEMORY` + `OFF` khoảng 20 µs. [Tài liệu `PRAGMA synchronous`](https://www.sqlite.org/pragma.html#pragma_synchronous) cũng xếp `WAL` + `NORMAL` như dòng thứ hai: *"WAL mode is safe from corruption with synchronous=NORMAL"*, nhưng commit ở mức đó *"might roll back following a power loss or system crash"*. MDD chọn dòng cuối cho hash cache của mỗi scan (mục 5.2).

Cấu hình mặc định `DELETE` + `FULL` không có trong bảng. Mỗi commit tốn khoảng 3.7 ms, hơn ba lần `WAL` + `FULL`, mà vẫn mất commit cuối trong lab. Theo [tài liệu `PRAGMA journal_mode`](https://www.sqlite.org/pragma.html#pragma_journal_mode), `WAL` là mode bền vững: đặt một lần thì còn hiệu lực cho mọi connection, kể cả sau khi đóng và mở lại database. Chọn cấu hình nào thì gom nhiều row vào một transaction vẫn chia chi phí sync cho các row (mục 4).

## 4. Gom nhiều row vào một transaction

Khi mọi page bẩn của transaction còn vừa page cache, số sync không phụ thuộc vào số row. Ở `DELETE` + `FULL`, transaction đó sync 4 lần, dù có một row hay 256 row (mục 3.1). Transaction lớn hơn cache thì thêm một lần `syncJournal()` ở lần spill đầu, tức 2 sync nữa ở `FULL` (cuối mục này). Gom $k$ row vào một transaction chia các lần sync đó cho $k$ row.

Chương trình dưới đây ghi 4096 row, mỗi row 2000 byte, vào database `DELETE` + `FULL`, với $k$ row mỗi transaction, $k$ từ 1 tới 4096. Mỗi transaction là `BEGIN`, $k$ lệnh `INSERT`, rồi `COMMIT`. Cache giữ mặc định `cache_size=-2000`. Mỗi giá trị $k$ đo 7 lần, xen kẽ như mục 3.2, trên CPU 2. Chương trình đếm sync bằng hàm bọc như mục 3.2, và đọc số page bị spill qua `SQLITE_DBSTATUS_CACHE_SPILL`.

<details>
<summary>Code</summary>

```c
// Batching: time per row and fdatasync() calls per row when 4096 rows of
// 2000 bytes go into a DELETE+FULL database with 1, 4, ..., 4096 rows per
// transaction.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-batch.c -lm -o timing-batch && taskset -c 2 ./timing-batch
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>

// Every fdatasync() in sqlite3.c goes through this wrapper (macro below), which
// classifies the fd with fstat(): directory, the database file, or anything
// else (the rollback journal).
enum { K_JRNL, K_DIR, K_DB, NKIND };
static ino_t db_ino;
static long n_sync[NKIND];

static int counted_fdatasync(int fd) {
  struct stat st;
  int k = K_JRNL;
  if (fstat(fd, &st) == 0) {
    if (S_ISDIR(st.st_mode)) k = K_DIR;
    else if (st.st_ino == db_ino) k = K_DB;
  }
  n_sync[k]++;
  return fdatasync(fd);
}
#define fdatasync counted_fdatasync
#include "sqlite3.c"

#define NRUN 7
#define NROW 4096
#define ROWSZ 2000
static const int batch[] = {1, 4, 16, 64, 256, 1024, 4096};
#define NCASE ((int)(sizeof batch / sizeof batch[0]))

static double now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

// Run one SQL statement, copy the first column of the first row (if any).
static void exec1(sqlite3 *db, const char *sql, char *out, int outlen) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  int rc = sqlite3_step(st);
  if (out) {
    out[0] = 0;
    if (rc == SQLITE_ROW) snprintf(out, outlen, "%s", (const char *)sqlite3_column_text(st, 0));
  }
  while (rc == SQLITE_ROW) rc = sqlite3_step(st);
  if (rc != SQLITE_DONE) die(db, sql);
  sqlite3_finalize(st);
}

static void print_env(const char *when) {
  char buf[256];
  FILE *f = fopen("/proc/loadavg", "r");
  double l1, l5, l15;
  if (f && fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) == 3)
    printf("loadavg at %s: %.2f %.2f %.2f\n", when, l1, l5, l15);
  if (f) fclose(f);
  if (strcmp(when, "start") != 0) return;
  cpu_set_t set;
  sched_getaffinity(0, sizeof set, &set);
  int cpu = sched_getcpu();
  printf("pinned: %d CPU in affinity mask, running on CPU %d\n", CPU_COUNT(&set), cpu);
  FILE *p = popen("LC_ALL=C lscpu -e=CPU,CORE,MAXMHZ", "r");
  int line = 0;
  while (p && fgets(buf, sizeof buf, p)) {
    int c;
    if (line++ == 0 || (sscanf(buf, "%d", &c) == 1 && c == cpu)) printf("lscpu: %s", buf);
  }
  if (p) pclose(p);
  struct statfs sf;
  statfs(".", &sf);
  if (sf.f_type == 0x2fc12fc1) printf("filesystem of run directory: zfs\n");
  else printf("filesystem of run directory: f_type 0x%lx\n", (unsigned long)sf.f_type);
  printf("SQLite %s, page size 4096, unix VFS\n", sqlite3_libversion());
}

static int cmp_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Median of n values: middle element of the sorted copy (n odd here).
static double median(const double *v, int n, double *lo, double *hi) {
  double s[NRUN];
  memcpy(s, v, n * sizeof *v);
  qsort(s, n, sizeof *s, cmp_double);
  *lo = s[0];
  *hi = s[n - 1];
  return n % 2 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
}

static void unlink_db(const char *path) {
  static const char *suffix[] = {"", "-journal", "-wal", "-shm"};
  char p[96];
  for (int i = 0; i < 4; i++) {
    snprintf(p, sizeof p, "%s%s", path, suffix[i]);
    unlink(p);
  }
}

// One measurement: fresh DELETE+FULL database with an empty table, then NROW
// rows inserted in transactions of k rows (BEGIN; k INSERTs; COMMIT), timed
// together. Row i is ROWSZ bytes, byte j = (i*131 + j*7) & 0xff.
static double run_case(int ci, int run, long cnt[NKIND], int *spill, char *readback) {
  int k = batch[ci];
  char path[64], mode[24], sync[24];
  static unsigned char row[ROWSZ];
  sqlite3 *db;
  sqlite3_stmt *ins, *begin, *commit;
  struct stat st;
  snprintf(path, sizeof path, "c%d-%d.db", ci, run);
  unlink_db(path);
  if (sqlite3_open(path, &db) != SQLITE_OK) die(db, "open");
  exec1(db, "PRAGMA journal_mode=DELETE", 0, 0);
  exec1(db, "PRAGMA synchronous=FULL", 0, 0);
  exec1(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB)", 0, 0);
  stat(path, &st);
  db_ino = st.st_ino;
  if (sqlite3_prepare_v2(db, "INSERT INTO t(v) VALUES(?1)", -1, &ins, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "BEGIN", -1, &begin, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "COMMIT", -1, &commit, 0) != SQLITE_OK) die(db, "prepare");
  int cur = 0, hw = 0;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &hw, 1);
  memset(n_sync, 0, sizeof n_sync);
  double t0 = now_us();
  for (int i = 0; i < NROW; i++) {
    if (i % k == 0 && (sqlite3_step(begin) != SQLITE_DONE || sqlite3_reset(begin))) die(db, "begin");
    for (int j = 0; j < ROWSZ; j++) row[j] = (unsigned char)(i * 131 + j * 7);
    sqlite3_bind_blob(ins, 1, row, ROWSZ, SQLITE_STATIC);
    if (sqlite3_step(ins) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(ins);
    if (i % k == k - 1 && (sqlite3_step(commit) != SQLITE_DONE || sqlite3_reset(commit))) die(db, "commit");
  }
  double t1 = now_us();
  memcpy(cnt, n_sync, sizeof n_sync);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &hw, 0);
  *spill = cur;
  sqlite3_finalize(ins);
  sqlite3_finalize(begin);
  sqlite3_finalize(commit);
  exec1(db, "PRAGMA journal_mode", mode, sizeof mode);
  exec1(db, "PRAGMA synchronous", sync, sizeof sync);
  snprintf(readback, 64, "%s/%s", mode, sync);
  sqlite3_close(db);
  unlink_db(path);
  db_ino = 0;
  return (t1 - t0) / NROW;
}

int main(void) {
  static double us[NCASE][NRUN];
  static long cnt[NCASE][NRUN][NKIND];
  static int spill[NCASE][NRUN];
  static char readback[NCASE][64];
  double lo, hi, med[NCASE];
  print_env("start");
  printf("%d rows of %d bytes per measurement, DELETE+FULL, default cache_size -2000; %d runs,\n"
         "cases interleaved (run 1 of all, then run 2, ...)\n", NROW, ROWSZ, NRUN);
  for (int r = 0; r < NRUN; r++)
    for (int ci = 0; ci < NCASE; ci++)
      us[ci][r] = run_case(ci, r, cnt[ci][r], &spill[ci][r], readback[ci]);

  printf("%-5s %-9s %-36s %-7s %s\n", "rows", "readback", "fdatasync per row (jrnl dir db)",
         "spilled", "us/row: runs 1-7 | median [min-max]");
  printf("/txn  %-9s %-36s %-7s\n", "", "", "pages");
  int same = 1;
  for (int ci = 0; ci < NCASE; ci++) {
    long *c = cnt[ci][0];
    for (int r = 1; r < NRUN; r++)
      if (memcmp(cnt[ci][r], c, sizeof cnt[ci][r]) != 0 || spill[ci][r] != spill[ci][0]) same = 0;
    char syncs[64];
    snprintf(syncs, sizeof syncs, "%.5f (%ld %ld %ld in %d txn)", (double)(c[0] + c[1] + c[2]) / NROW,
             c[K_JRNL], c[K_DIR], c[K_DB], NROW / batch[ci]);
    printf("%-5d %-9s %-36s %-7d", batch[ci], readback[ci], syncs, spill[ci][0]);
    for (int r = 0; r < NRUN; r++) printf(" %.1f", us[ci][r]);
    med[ci] = median(us[ci], NRUN, &lo, &hi);
    printf(" | %.1f [%.1f-%.1f]\n", med[ci], lo, hi);
  }
  printf("sync counts and spilled pages identical in all %d runs: %s\n", NRUN, same ? "yes" : "no");
  printf("median speedup = median us/row at 1 row/txn / median us/row at k rows/txn:\n");
  for (int ci = 0; ci < NCASE; ci++) printf("  k=%-4d %.1fx\n", batch[ci], med[0] / med[ci]);
  print_env("end");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-batch.c -lm -o timing-batch && taskset -c 2 ./timing-batch
# -> loadavg at start: 3.66 3.50 3.23
# -> pinned: 1 CPU in affinity mask, running on CPU 2
# -> lscpu: CPU CORE    MAXMHZ
# -> lscpu:   2    1 5000.0000
# -> filesystem of run directory: zfs
# -> SQLite 3.53.4, page size 4096, unix VFS
# -> 4096 rows of 2000 bytes per measurement, DELETE+FULL, default cache_size -2000; 7 runs,
# -> cases interleaved (run 1 of all, then run 2, ...)
# -> rows  readback  fdatasync per row (jrnl dir db)      spilled us/row: runs 1-7 | median [min-max]
# -> /txn                                                 pages  
# -> 1     delete/2  4.00000 (8192 4096 4096 in 4096 txn) 0       3626.4 3693.9 3603.7 3618.8 3669.4 4088.6 3607.8 | 3626.4 [3603.7-4088.6]
# -> 4     delete/2  1.00000 (2048 1024 1024 in 1024 txn) 0       913.5 910.6 918.8 919.1 917.3 906.0 1139.7 | 917.3 [906.0-1139.7]
# -> 16    delete/2  0.25000 (512 256 256 in 256 txn)     0       236.1 243.2 239.7 251.9 236.6 235.4 233.0 | 236.6 [233.0-251.9]
# -> 64    delete/2  0.06250 (128 64 64 in 64 txn)        0       64.5 66.9 66.3 65.9 65.0 64.9 64.3 | 65.0 [64.3-66.9]
# -> 256   delete/2  0.01562 (32 16 16 in 16 txn)         0       22.0 20.9 21.5 20.7 20.5 21.5 21.2 | 21.2 [20.5-22.0]
# -> 1024  delete/2  0.00586 (16 4 4 in 4 txn)            330     12.3 12.3 13.2 12.4 12.8 13.4 12.7 | 12.7 [12.3-13.4]
# -> 4096  delete/2  0.00146 (4 1 1 in 1 txn)             1621    6.3 6.7 6.7 6.8 7.0 7.4 6.8 | 6.8 [6.3-7.4]
# -> sync counts and spilled pages identical in all 7 runs: yes
# -> median speedup = median us/row at 1 row/txn / median us/row at k rows/txn:
# ->   k=1    1.0x
# ->   k=4    4.0x
# ->   k=16   15.3x
# ->   k=64   55.8x
# ->   k=256  171.4x
# ->   k=1024 286.0x
# ->   k=4096 536.0x
# -> loadavg at end: 3.88 3.67 3.34
```

</details>

<div align="center">

| Row mỗi transaction | Sync mỗi transaction | Page bị spill | µs mỗi row, trung vị | Min-max (µs) | Nhanh hơn $k=1$ |
|---:|---:|---:|---:|---:|---:|
| 1 | 4 | 0 | 3626.4 | 3603.7-4088.6 | 1.0 lần |
| 4 | 4 | 0 | 917.3 | 906.0-1139.7 | 4.0 lần |
| 16 | 4 | 0 | 236.6 | 233.0-251.9 | 15.3 lần |
| 64 | 4 | 0 | 65.0 | 64.3-66.9 | 55.8 lần |
| 256 | 4 | 0 | 21.2 | 20.5-22.0 | 171.4 lần |
| 1024 | 6 | 330 | 12.7 | 12.3-13.4 | 286.0 lần |
| 4096 | 6 | 1621 | 6.8 | 6.3-7.4 | 536.0 lần |

</div>

Cột "Sync mỗi transaction" là tổng số sync chia số transaction, cả hai lấy từ cột `fdatasync per row` của Output. Ví dụ ở $k = 1024$: 16 sync journal, 4 sync thư mục, 4 sync database trong 4 transaction, tức 6 sync mỗi transaction. Cột cuối là trung vị ở $k = 1$ chia trung vị ở $k$, chương trình tự tính.

- **Tới $k = 16$, tốc độ tăng đúng $k$ lần, sai lệch dưới 5%.** Thời gian vẫn do sync quyết định, và số sync mỗi row giảm theo $1/k$.
- **Từ $k = 64$, tốc độ tăng chậm hơn $k$.** Phần việc của từng row không giảm theo $k$. Ở $k = 4096$, 5 sync có dữ liệu chia cho 4096 row chỉ còn $5 \cdot 1087 / 4096 = 1.3$ µs mỗi row. Phần còn lại của 6.8 µs là việc ghi row.
- **Từ $k = 1024$, mỗi transaction sync 6 lần thay vì 4.** Một page 4096 byte chứa được 2 row 2000 byte. Vì vậy 1024 row cần khoảng 512 page lá, nhiều hơn giới hạn 483 page của cache mặc định ([page_cache.md mục 3.1](../page_cache/page_cache.md#31-từ-cache_size-ra-số-page)). Pager phải spill giữa transaction. Cột "Page bị spill" đếm số lần pager ghi một page ra file trước commit, cộng cho cả 4096 row. Lần spill đầu gọi `syncJournal()`, tốn thêm 2 lần sync journal ở `FULL` ([`pager.c` dòng 4706-4711](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4706-L4711)). Lúc commit, `syncJournal()` lại sync journal 2 lần nữa. Thư mục chỉ được sync một lần cho mỗi journal ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)).

Con số 1087 µs ở trên là chi phí một sync có dữ liệu, tình huống K1 ở mục 3.2. Lab này không tự đo nó.

Ở $k = 4096$, 1621 lần spill mà chỉ lần đầu tốn sync. Bốn quy tắc sau giải thích điều đó:

- Mỗi page được ghi vào journal mang cờ `NEED_SYNC` ([`pager.c` dòng 6060](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6060)).
- Page có số lớn hơn `dbOrigSize`, số page lúc transaction bắt đầu, không vào journal. Nó chỉ mang `NEED_SYNC` khi pager chưa ở `WRITER_DBMOD` ([dòng 6139-6151](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6139-L6151)).
- Spill gọi `syncJournal()` khi page được chọn mang `NEED_SYNC`, hoặc khi pager còn ở `WRITER_CACHEMOD` ([dòng 4707-4710](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4707-L4710)). `syncJournal()` xoá cờ `NEED_SYNC` của mọi page trong cache và chuyển pager sang `WRITER_DBMOD` ([dòng 4437-4438](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4437-L4438)).
- Cache chọn trước page bẩn không ai dùng và không mang `NEED_SYNC`. Chỉ khi không còn page như vậy, nó mới lấy page mang cờ ([`pcache.c` dòng 463-470](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L463-L470)).

Mỗi lần đo bắt đầu từ database rỗng, và mỗi `INSERT` thêm row có rowid lớn hơn mọi row cũ. Vì vậy gần như mọi page bẩn là page mới, có số lớn hơn `dbOrigSize`. Sau lần spill đầu, pager ở `WRITER_DBMOD`, nên page mới không còn mang `NEED_SYNC`, và các lần spill sau luôn tìm được page không cần sync. `UPDATE` ở [journal.md mục 2.4](journal/journal.md#24-journal-nhiều-segment-sau-spill) thì khác: mọi page nó sửa đều có từ trước transaction, nên đều vào journal và mang cờ. Khi các page đã sync bị spill hết, lần spill kế tiếp phải sync lại và mở segment mới, cứ 7 page một lần với `cache_size=10`.

> Trên máy đo, gom 256 row vào một transaction làm mỗi row nhanh hơn 171 lần so với commit từng row. Cái giá là tính bền vững: crash giữa transaction thì mất cả 256 row, không chỉ row cuối.

## 5. Ứng dụng trong MDD

MDD ghi hai database SQLite trong lúc scan, mỗi file quét xong một row. Hai database cần độ bền khác nhau, nên dùng hai cấu hình journal khác nhau.

### 5.1. Gom commit cho kết quả scan

**Bài toán.** `database.db3` giữ kết quả scan. Mỗi file quét xong, `InsertFiles()` ghi một row vào bảng `files` ([`database.cpp` dòng 597-654](../storage/code/mdd/database.cpp#L597-L654)). Database này được mở mà không kèm pragma nào ([dòng 2515](../storage/code/mdd/database.cpp#L2515)), nên chạy với mặc định `DELETE` + `FULL`. Nếu mỗi row là một commit thì mỗi row tốn 4 lần sync (mục 3.1), khoảng 3.7 ms trên máy đo (mục 3.2).

**Cách làm.** Hai lớp trong `database.h` gom các row lại:

- `InsertBatch` giữ một transaction mở qua nhiều lời gọi ([`database.h` dòng 37-97](../storage/code/mdd/database.h#L37-L97)). Nó commit khi đã đủ 256 row ([`database.cpp` dòng 2529](../storage/code/mdd/database.cpp#L2529), [`database.h` dòng 71](../storage/code/mdd/database.h#L71)).
- `SavePoint` bọc mỗi lời gọi trong `SAVEPOINT mdd_insert`. Lời gọi xong thì `RELEASE`. Lời gọi ném exception thì destructor chạy `ROLLBACK TO` rồi `RELEASE` ([`database.h` dòng 107-140](../storage/code/mdd/database.h#L107-L140)).

`InsertFiles()` mở batch, tạo savepoint, chèn các row của lời gọi, release, rồi commit nếu batch đã đầy ([`database.cpp` dòng 612-613](../storage/code/mdd/database.cpp#L612-L613), [dòng 647-651](../storage/code/mdd/database.cpp#L647-L651)).

Chương trình dưới đây mô phỏng cách ghi này. Bảng `files`, index `UNIQUE` `files_index` và lệnh `INSERT` lấy đúng từ code của MDD ([`database.cpp` dòng 2470](../storage/code/mdd/database.cpp#L2470), [dòng 2481](../storage/code/mdd/database.cpp#L2481), [`database.h` dòng 246](../storage/code/mdd/database.h#L246)). Mỗi row có một tên file và một chuỗi JSON trung bình 1622 byte, sinh tất định. Chương trình ghi 1024 row theo ba cách: mỗi row một commit, batch 256 row có savepoint quanh mỗi lời gọi như MDD, và batch 256 row không savepoint. `strace` đếm lời gọi hệ thống trên từng file. Trước mỗi `RELEASE`, chương trình đọc trạng thái sub-journal ([journal.md mục 5.1](journal/journal.md#51-rollback-và-rollback-to)) từ pager. Phần cuối chạy một batch có hai lời gọi vi phạm `UNIQUE`.

<details>
<summary>Code</summary>

```bash
# Models the deferred commit of MetaDefender Drive's result database
# (database.db3: no pragmas, so journal_mode=DELETE + synchronous=FULL) with
# SQLite 3.53.4. 1024 rows of the `files` table go in three ways: one
# autocommit transaction per row, batches of 256 rows with SAVEPOINT/RELEASE
# around each insert (the current code), and batches of 256 without
# savepoints. strace counts the syscalls on each file; the program reads the
# sub-journal state from the pager. Then a UNIQUE violation inside a batch.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash mdd-results.sh
set -eu
export LC_ALL=C

cat > ra.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"

static sqlite3 *db;
static sqlite3_stmt *ins;

static void ex(const char *sql){
  char *e = 0;
  if( sqlite3_exec(db, sql, 0, 0, &e)!=SQLITE_OK ){
    printf("error in %s: %s\n", sql, e); exit(1);
  }
}
static i64 q1(const char *sql){
  sqlite3_stmt *s; i64 v = -1;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  if( sqlite3_step(s)==SQLITE_ROW ) v = sqlite3_column_int64(s, 0);
  sqlite3_finalize(s);
  return v;
}
static void qs(const char *sql, char *out, int n){
  sqlite3_stmt *s;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  out[0] = 0;
  if( sqlite3_step(s)==SQLITE_ROW ){
    snprintf(out, n, "%s", (const char*)sqlite3_column_text(s, 0));
  }
  sqlite3_finalize(s);
}

/* Deterministic synthetic data: splitmix64 */
static u64 mix(u64 x){
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}
static void hexs(char *o, u64 seed, int n){
  u64 s = seed; int k;
  for(k=0; k<n; k++){
    if( k%16==0 ) s = mix(s);
    o[k] = "0123456789abcdef"[(s >> (4*(k%16))) & 15];
  }
  o[n] = 0;
}
/* A scan_info object shaped like the one InsertFiles stores: file info with
** three digests, process info, per-engine scan details, vulnerability and
** DLP verdicts. */
static const char *engines[] = { "Avira", "ClamAV", "Bitdefender", "ESET",
  "K7", "Ikarus", "AhnLab", "Emsisoft", "Vir.IT eXplorer", "Quick Heal" };
static int scan_json(char *b, int cap, int i){
  char md5[33], sha1[41], sha256[65]; int k, n = 0, e;
  hexs(md5, 3*(u64)i+1, 32); hexs(sha1, 3*(u64)i+2, 40); hexs(sha256, 3*(u64)i+3, 64);
  n += snprintf(b+n, cap-n, "{\"file_info\":{\"display_name\":\"report-%05d.docx\","
    "\"file_size\":%d,\"file_type_category\":\"D\",\"file_type_description\":"
    "\"Microsoft Word document\",\"md5\":\"%s\",\"sha1\":\"%s\",\"sha256\":\"%s\"},"
    "\"process_info\":{\"profile\":\"File process\",\"result\":\"Allowed\","
    "\"verdicts\":[\"No Threat Detected\"]},\"scan_results\":{"
    "\"scan_all_result_a\":\"No Threat Detected\",\"scan_all_result_i\":0,"
    "\"total_avs\":10,\"total_detected_avs\":0,\"scan_details\":{",
    i, 20000 + (int)(mix(i) % 900000), md5, sha1, sha256);
  for(k=0; k<10; k++){
    e = (int)(mix((u64)i*16+k) % 900);
    n += snprintf(b+n, cap-n, "%s\"%s\":{\"scan_result_i\":0,\"threat_found\":\"\","
      "\"def_time\":\"2026-12-0%dT0%d:00:00.000Z\",\"scan_time\":%d}",
      k ? "," : "", engines[k], 1 + k%7, k%10, 5 + e);
  }
  n += snprintf(b+n, cap-n, "}},\"vulnerability_info\":{\"verdict\":0},"
    "\"dlp_info\":{\"verdict\":0}}");
  return n;
}
static void file_name(char *b, int i){
  snprintf(b, 128, "/media/usb0/Scan/Documents/folder%03d/report-%05d.docx", i/32, i);
}
static const char *scan_uuid = "6f1c2e8a-3b7d-4c9e-9a51-2d4b8e7f0c13";

/* One row as InsertFiles binds it: filename, json, uuid, result, infected,
** vulnerable, dlp, coo. Returns the extended result code of the step. */
static long nJsonBytes;
static int insert_file(const char *name, int i){
  char json[4096]; int n = scan_json(json, sizeof json, i), rc;
  nJsonBytes += n;
  sqlite3_bind_text(ins, 1, name, -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(ins, 2, json, n, SQLITE_TRANSIENT);
  sqlite3_bind_text(ins, 3, scan_uuid, -1, SQLITE_STATIC);
  sqlite3_bind_text(ins, 4, "Allowed", -1, SQLITE_STATIC);
  sqlite3_bind_int(ins, 5, 0);
  sqlite3_bind_int(ins, 6, 0);
  sqlite3_bind_int(ins, 7, 0);
  sqlite3_bind_int(ins, 8, 0);
  rc = sqlite3_step(ins);
  sqlite3_reset(ins);
  return rc==SQLITE_DONE ? 0 : sqlite3_extended_errcode(db);
}

static void open_db(const char *path){
  if( sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0) ){
    printf("open failed\n"); exit(1);
  }
}
static void create_schema(void){
  /* The two statements of Database's schema script that build `files`. */
  ex("CREATE TABLE IF NOT EXISTS files(filename TEXT, json TEXT, uuid TEXT, "
     "result TEXT, infected BOOL, vulnerable BOOL, dlp BOOL, coo BOOL)");
  ex("CREATE UNIQUE INDEX files_index ON files(filename)");
}
static void prepare_insert(void){
  sqlite3_prepare_v2(db, "INSERT INTO files(filename, json, uuid, result, "
    "infected, vulnerable, dlp, coo) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)",
    -1, &ins, 0);
}

/* Sub-journal state read just before each RELEASE. */
static long nSp, nSubRecSum, nSubRecMax, nSjInMem, nSjOnDisk, nSjClosed;
static void note_subjournal(void){
  Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
  nSp++;
  nSubRecSum += p->nSubRec;
  if( p->nSubRec > nSubRecMax ) nSubRecMax = p->nSubRec;
  if( isOpen(p->sjfd) ){
    if( sqlite3JournalIsInMemory(p->sjfd) ) nSjInMem++; else nSjOnDisk++;
  }else{
    nSjClosed++;
  }
}

/* Insert 1024 rows. how: 0 = autocommit per row, 1 = batch of 256 with a
** SAVEPOINT per insert, 2 = batch of 256 without savepoints. */
static void run(int how){
  char name[128], jm[32]; int i, rows = 0, open = 0, tx = 0;
  Pager *p;
  qs("PRAGMA journal_mode", jm, sizeof jm);
  printf("journal_mode %s, synchronous %lld\n", jm, q1("PRAGMA synchronous"));
  prepare_insert();
  for(i=0; i<1024; i++){
    file_name(name, i);
    if( how==0 ){
      if( insert_file(name, i) ){ printf("insert failed\n"); exit(1); }
      tx++;
      continue;
    }
    if( !open ){ ex("BEGIN"); open = 1; rows = 0; }
    if( how==1 ) ex("SAVEPOINT mdd_insert");
    if( insert_file(name, i) ){ printf("insert failed\n"); exit(1); }
    if( how==1 ){ note_subjournal(); ex("RELEASE mdd_insert"); }
    rows++;
    if( rows>=256 ){ ex("COMMIT"); open = 0; tx++; }
  }
  printf("rows %lld, transactions %d, mean json bytes %ld\n",
         q1("SELECT count(*) FROM files"), tx, nJsonBytes/1024);
  {
    int cur = 0, hi = 0;
    sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &hi, 0);
    printf("cache_size %lld, cache spills %d\n", q1("PRAGMA cache_size"), cur);
  }
  printf("INSERT uses a statement journal: %d\n", ((Vdbe*)ins)->usesStmtJournal);
  if( how==1 ){
    p = sqlite3BtreePager(db->aDb[0].pBt);
    printf("savepoints %ld; sub-journal records %ld, max %ld per savepoint "
           "(%ld bytes)\n", nSp, nSubRecSum, nSubRecMax,
           nSubRecMax*(4+(long)p->pageSize));
    printf("sub-journal at RELEASE: not open %ld, in memory %ld, on disk %ld; "
           "spill threshold %d bytes, temp_store %d, subjInMemory %d\n",
           nSjClosed, nSjInMem, nSjOnDisk, sqlite3Config.nStmtSpill,
           db->temp_store, p->subjInMemory);
  }
  sqlite3_finalize(ins);
}

/* One insert call of InsertFiles: n items; with sp, the SavePoint class
** (SAVEPOINT, then RELEASE or ROLLBACK TO + RELEASE). Returns rows kept. */
static i64 atError;
static int call(int sp, const int *items, int n, int *err){
  char name[128]; int k, rc = 0;
  if( sp ) ex("SAVEPOINT mdd_insert");
  for(k=0; k<n && rc==0; k++){
    file_name(name, items[k]);
    rc = insert_file(name, items[k]);
  }
  *err = rc;
  if( rc ) atError = q1("SELECT count(*) FROM files");
  if( sp ){
    if( rc ){ ex("ROLLBACK TO mdd_insert"); }
    ex("RELEASE mdd_insert");
  }
  return rc ? 0 : n;
}

/* 256 insert calls in one batch. Call 100 repeats the name of call 10.
** Call 200 has two items: a new name, then the name of call 20. */
static void unique_case(int sp){
  int c, err, it[2]; i64 before;
  ex("BEGIN");
  for(c=0; c<256; c++){
    if( c==100 ){ it[0] = 10; }
    else if( c==200 ){ it[0] = 1000; it[1] = 20; }
    else { it[0] = c; }
    before = q1("SELECT count(*) FROM files");
    call(sp, it, c==200 ? 2 : 1, &err);
    if( err ){
      printf("  call %d (%d item%s): error %d; rows before the call %lld, "
             "at the error %lld, after the call %lld; transaction open: %s\n",
             c, c==200 ? 2 : 1, c==200 ? "s" : "", err, before, atError,
             q1("SELECT count(*) FROM files"),
             sqlite3_get_autocommit(db) ? "no" : "yes");
    }
  }
  ex("COMMIT");
  printf("  rows after COMMIT: %lld of 257 items in 256 calls\n",
         q1("SELECT count(*) FROM files"));
}

int main(int argc, char **argv){
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  open_db(argv[2]);
  if( strcmp(argv[1], "init")==0 ){
    create_schema();
  }else if( strcmp(argv[1], "unique")==0 ){
    create_schema(); prepare_insert();
    printf("%s (journal_mode delete, synchronous %lld):\n",
           atoi(argv[3]) ? "with SAVEPOINT per call" : "without savepoints",
           q1("PRAGMA synchronous"));
    unique_case(atoi(argv[3]));
    sqlite3_finalize(ins);
  }else{
    run(atoi(argv[1]));
  }
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall ra.c -lm -o ra

# Sum the traced syscalls per file. Paths become base names; the directory
# (opened for the directory sync) becomes ".".
cat > sum.py <<'PY'
import os, re, sys
cwd = os.path.realpath(sys.argv[2])
def name(p):
    p = os.path.realpath(p) if p.startswith('/') else p
    return '.' if p == cwd else os.path.basename(p)
st = {}
def add(f, k, v=1):
    st.setdefault(f, {}).setdefault(k, 0)
    st[f][k] += v
other = 0
seq = []
pages = set()
for line in open(sys.argv[1]):
    m = re.match(r'(\w+)\((\w+)?(?:<([^>]*)>)?(.*)= (-?\d+)', line)
    if not m:
        continue
    call, fdpath, rest, ret = m.group(1), m.group(3), m.group(4), int(m.group(5))
    if call == 'openat':
        p = re.search(r'"([^"]*)"', rest).group(1)
        full = p if p.startswith('/') else os.path.join(fdpath or cwd, p)
        if os.path.dirname(os.path.realpath(full)) == cwd or 'etilqs' in p \
           or os.path.realpath(full) == cwd:
            f = name(full)
            add(f, 'open')
            if f not in ('t.db', 't.db-journal', '.'):
                other += 1
            seq.append('openat %s' % f)
    elif call == 'unlink':
        f = name(re.search(r'"([^"]*)"', line).group(1))
        add(f, 'unlink')
        seq.append('unlink %s' % f)
    elif fdpath is not None:
        f = name(fdpath)
        seq.append('%s %s %s' % (call, f, rest.split(',', 1)[-1].strip()))
        if call == 'pwrite64' and ret > 0:
            add(f, 'wbytes', ret)
            add(f, 'w%d' % ret)
            if f == 't.db':
                pages.add(int(re.search(r'(\d+)\)\s*$', rest).group(1)) // 4096 + 1)
        elif call in ('fdatasync', 'fsync'):
            add(f, call)
def g(f, k):
    return st.get(f, {}).get(k, 0)
syncs = sum(g(f, k) for f in st for k in ('fdatasync', 'fsync'))
print('fdatasync: journal %d, directory %d, database %d, total %d; fsync %d' % (
    g('t.db-journal', 'fdatasync'), g('.', 'fdatasync'), g('t.db', 'fdatasync'),
    sum(g(f, 'fdatasync') for f in st), sum(g(f, 'fsync') for f in st)))
print('bytes written: journal %d, database %d; journal opens %d, unlinks %d; '
      'other files opened %d' % (g('t.db-journal', 'wbytes'), g('t.db', 'wbytes'),
      g('t.db-journal', 'open'), g('t.db-journal', 'unlink'), other))
print('journal: %d headers (512 B), %d page records (4+4096+4 B), %d nRec '
      'updates (12 B); database: %d page writes to %d distinct pages' % (
      g('t.db-journal', 'w512'), g('t.db-journal', 'w4096'),
      g('t.db-journal', 'w12'), g('t.db', 'w4096'), len(pages)))
n = int(sys.argv[3])
print('per inserted row: fdatasync %.4f, bytes written %.1f' % (
    sum(g(f, 'fdatasync') for f in st) / n,
    (g('t.db-journal', 'wbytes') + g('t.db', 'wbytes')) / n))
open(sys.argv[1] + '.seq', 'w').write('\n'.join(seq) + '\n')
open('totals.txt', 'a').write('%d %d\n' % (sum(g(f, 'fdatasync') for f in st),
    g('t.db-journal', 'wbytes') + g('t.db', 'wbytes')))
PY

for how in 0 1 2; do
  case $how in
    0) label="autocommit per row" ;;
    1) label="batch 256, SAVEPOINT per insert" ;;
    2) label="batch 256, no savepoints" ;;
  esac
  mkdir run$how
  (cd run$how && ../ra init t.db &&
   strace -y -qq -s 0 -o trace.txt \
     -e trace=openat,pwrite64,fdatasync,fsync,ftruncate,unlink \
     ../ra $how t.db > out.txt)
  echo "== $label"
  cat run$how/out.txt
  python3 sum.py run$how/trace.txt run$how 1024
done
if cmp -s run1/trace.txt.seq run2/trace.txt.seq; then same=yes; else same=no; fi
echo "syscall sequence (call, file, offset/length) with savepoints == without: $same"
python3 - totals.txt <<'PY'
import sys
(s0, b0), (s1, b1) = [map(int, l.split()) for l in open(sys.argv[1])][:2]
print('autocommit / batch with savepoints: fdatasync %d / %d = %.0f, '
      'bytes %d / %d = %.2f' % (s0, s1, s0 / s1, b0, b1, b0 / b1))
PY

echo "== UNIQUE violation inside a batch of 256 calls"
mkdir u0 u1
(cd u1 && ../ra unique t.db 1)
(cd u0 && ../ra unique t.db 0)
```

</details>

<details>
<summary>Output</summary>

```bash
bash mdd-results.sh
# -> == autocommit per row
# -> journal_mode delete, synchronous 2
# -> rows 1024, transactions 1024, mean json bytes 1622
# -> cache_size -2000, cache spills 0
# -> INSERT uses a statement journal: 0
# -> fdatasync: journal 2048, directory 1024, database 1024, total 4096; fsync 0
# -> bytes written: journal 14108504, database 15716352; journal opens 1024, unlinks 1024; other files opened 0
# -> journal: 1024 headers (512 B), 3307 page records (4+4096+4 B), 1024 nRec updates (12 B); database: 3837 page writes to 533 distinct pages
# -> per inserted row: fdatasync 4.0000, bytes written 29125.8
# -> == batch 256, SAVEPOINT per insert
# -> journal_mode delete, synchronous 2
# -> rows 1024, transactions 4, mean json bytes 1622
# -> cache_size -2000, cache spills 0
# -> INSERT uses a statement journal: 0
# -> savepoints 1024; sub-journal records 2775, max 6 per savepoint (24600 bytes)
# -> sub-journal at RELEASE: not open 4, in memory 1020, on disk 0; spill threshold 65536 bytes, temp_store 0, subjInMemory 0
# -> fdatasync: journal 8, directory 4, database 4, total 16; fsync 0
# -> bytes written: journal 88280, database 2256896; journal opens 4, unlinks 4; other files opened 0
# -> journal: 4 headers (512 B), 21 page records (4+4096+4 B), 4 nRec updates (12 B); database: 551 page writes to 533 distinct pages
# -> per inserted row: fdatasync 0.0156, bytes written 2290.2
# -> == batch 256, no savepoints
# -> journal_mode delete, synchronous 2
# -> rows 1024, transactions 4, mean json bytes 1622
# -> cache_size -2000, cache spills 0
# -> INSERT uses a statement journal: 0
# -> fdatasync: journal 8, directory 4, database 4, total 16; fsync 0
# -> bytes written: journal 88280, database 2256896; journal opens 4, unlinks 4; other files opened 0
# -> journal: 4 headers (512 B), 21 page records (4+4096+4 B), 4 nRec updates (12 B); database: 551 page writes to 533 distinct pages
# -> per inserted row: fdatasync 0.0156, bytes written 2290.2
# -> syscall sequence (call, file, offset/length) with savepoints == without: yes
# -> autocommit / batch with savepoints: fdatasync 4096 / 16 = 256, bytes 29824856 / 2345176 = 12.72
# -> == UNIQUE violation inside a batch of 256 calls
# -> with SAVEPOINT per call (journal_mode delete, synchronous 2):
# ->   call 100 (1 item): error 2067; rows before the call 100, at the error 100, after the call 100; transaction open: yes
# ->   call 200 (2 items): error 2067; rows before the call 199, at the error 200, after the call 199; transaction open: yes
# ->   rows after COMMIT: 254 of 257 items in 256 calls
# -> without savepoints (journal_mode delete, synchronous 2):
# ->   call 100 (1 item): error 2067; rows before the call 100, at the error 100, after the call 100; transaction open: yes
# ->   call 200 (2 items): error 2067; rows before the call 199, at the error 200, after the call 200; transaction open: yes
# ->   rows after COMMIT: 255 of 257 items in 256 calls
```

</details>

Bảng dưới gom ba dòng `fdatasync` và `bytes written` của Output:

<div align="center">

| Cách ghi | Transaction | `fdatasync` | Byte vào journal | Byte vào database | Byte mỗi row |
|:---|---:|---:|---:|---:|---:|
| Mỗi row một commit | 1024 | 4096 | 14108504 | 15716352 | 29125.8 |
| Batch 256 row, có savepoint | 4 | 16 | 88280 | 2256896 | 2290.2 |
| Batch 256 row, không savepoint | 4 | 16 | 88280 | 2256896 | 2290.2 |

</div>

- **Số sync giảm đúng 256 lần.** Commit nào cũng sync 4 lần: 2 lần journal, 1 lần thư mục, 1 lần database (mục 3.1). 1024 commit cho 4096 lần sync, 4 commit cho 16 lần.
- **Số byte chỉ giảm 12.72 lần.** Mỗi commit ghi một header journal 512 byte, các record 4104 byte, và 12 byte magic cùng `nRec` ([journal.md mục 2.2](journal/journal.md#22-các-bước-của-một-commit)). Commit từng row ghi $1024 \cdot 512 + 3307 \cdot 4104 + 1024 \cdot 12 = 14108504$ byte journal, trung bình 3.23 record một commit. Các page có record là page 1, page lá của `files` và page lá của `files_index` nhận row mới, cùng page nhánh khi có tách. Mỗi commit ghi lại page 1 và các page lá vừa nhận row, nên cùng một page bị ghi nhiều lần qua các commit. Vì vậy file database nhận 3837 lần ghi page, nhưng chỉ vào 533 page khác nhau. Batch ghi 551 lần vào cùng 533 page đó. Batch chỉ có 21 record cho 4 transaction, vì phần lớn page mà một batch ghi là page mới thêm trong chính transaction đó. Page mới không có record ([`pager.c` dòng 6139-6151](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6139-L6151)). Batch vẫn phải ghi mỗi page mới một lần, nên tỉ lệ byte nhỏ hơn tỉ lệ sync.
- **Savepoint không thêm I/O nào.** Dòng `syscall sequence ... with savepoints == without: yes` so dãy lời gọi hệ thống của hai cách batch, từng lời gọi, file, offset và độ dài. Sub-journal nằm trong RAM: pager mở nó với ngưỡng spill 64 KiB ([`pager.c` dòng 4566-4579](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4566-L4579), [`global.c` dòng 201-202](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L201-L202)), và chỉ tạo file khi dữ liệu vượt ngưỡng đó ([`memjournal.c` dòng 199-200](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c#L199-L200)). Mỗi record là số page 4 byte cộng page, nên savepoint lớn nhất, 6 record, chỉ cần $6 \cdot 4100 = 24600$ byte. `RELEASE` cắt sub-journal trong RAM về chỗ savepoint bắt đầu ([`pager.c` dòng 7079-7089](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7079-L7089)), nên nó không giữ quá một lời gọi.
- **Sub-journal chỉ có record từ lời gọi thứ hai.** Một page cần record trong sub-journal khi page đã có lúc savepoint mở, và chưa được đánh dấu trong bitvec của savepoint ([`pager.c` dòng 1066-1081](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1066-L1081)). Lời gọi đầu của mỗi transaction sửa page lần đầu, nên page vào main journal và được đánh dấu luôn ([dòng 6082](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6082)), hoặc page là page mới. 4 savepoint vì vậy không mở sub-journal (`not open 4`). Từ lời gọi thứ hai, phần lớn page bị sửa đã được sửa trước đó trong transaction, và mỗi page như vậy cần một record: $2775 / 1020 = 2.7$ record một lời gọi.

Savepoint chỉ tốn CPU. Chương trình dưới đây đo phần đó. Nó ghi 1024 row 200 byte vào database `DELETE` + `FULL`, 256 row mỗi transaction, có và không có `SAVEPOINT` và `RELEASE` quanh mỗi `INSERT`. Mỗi trường hợp đo 7 lần, hai trường hợp xen kẽ, trên CPU 2 như mục 3.2. Hàm bọc `fdatasync` của mục 3.2 còn đo thời gian của từng lần sync, nên chương trình tính được thời gian nằm ngoài `fdatasync`. Trước 7 lần đo, mỗi trường hợp chạy một lần không tính giờ.

<details>
<summary>Code</summary>

```c
// SAVEPOINT overhead: 1024 rows of 200 bytes into a DELETE+FULL database in
// transactions of 256 rows, with "SAVEPOINT s" / "RELEASE s" around every
// INSERT and without; time per row, fdatasync() calls per row, and the time
// per row spent outside fdatasync().
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-savepoint.c -lm -o timing-savepoint && taskset -c 2 ./timing-savepoint
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>

static double now_us(void);

// Every fdatasync() in sqlite3.c goes through this wrapper (macro below): it
// counts the call by file kind (fstat: directory, database, else journal) and
// adds its duration to sync_us.
enum { K_JRNL, K_DIR, K_DB, NKIND };
static ino_t db_ino;
static long n_sync[NKIND];
static double sync_us;

static int counted_fdatasync(int fd) {
  struct stat st;
  int k = K_JRNL;
  if (fstat(fd, &st) == 0) {
    if (S_ISDIR(st.st_mode)) k = K_DIR;
    else if (st.st_ino == db_ino) k = K_DB;
  }
  n_sync[k]++;
  double t0 = now_us();
  int rc = fdatasync(fd);
  sync_us += now_us() - t0;
  return rc;
}
#define fdatasync counted_fdatasync
#include "sqlite3.c"

#define NRUN 7
#define NROW 1024
#define BATCH 256
#define ROWSZ 200

static double now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

// Run one SQL statement, copy the first column of the first row (if any).
static void exec1(sqlite3 *db, const char *sql, char *out, int outlen) {
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  int rc = sqlite3_step(st);
  if (out) {
    out[0] = 0;
    if (rc == SQLITE_ROW) snprintf(out, outlen, "%s", (const char *)sqlite3_column_text(st, 0));
  }
  while (rc == SQLITE_ROW) rc = sqlite3_step(st);
  if (rc != SQLITE_DONE) die(db, sql);
  sqlite3_finalize(st);
}

static void print_env(const char *when) {
  char buf[256];
  FILE *f = fopen("/proc/loadavg", "r");
  double l1, l5, l15;
  if (f && fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) == 3)
    printf("loadavg at %s: %.2f %.2f %.2f\n", when, l1, l5, l15);
  if (f) fclose(f);
  if (strcmp(when, "start") != 0) return;
  cpu_set_t set;
  sched_getaffinity(0, sizeof set, &set);
  int cpu = sched_getcpu();
  printf("pinned: %d CPU in affinity mask, running on CPU %d\n", CPU_COUNT(&set), cpu);
  FILE *p = popen("LC_ALL=C lscpu -e=CPU,CORE,MAXMHZ", "r");
  int line = 0;
  while (p && fgets(buf, sizeof buf, p)) {
    int c;
    if (line++ == 0 || (sscanf(buf, "%d", &c) == 1 && c == cpu)) printf("lscpu: %s", buf);
  }
  if (p) pclose(p);
  struct statfs sf;
  statfs(".", &sf);
  if (sf.f_type == 0x2fc12fc1) printf("filesystem of run directory: zfs\n");
  else printf("filesystem of run directory: f_type 0x%lx\n", (unsigned long)sf.f_type);
  printf("SQLite %s, page size 4096, unix VFS\n", sqlite3_libversion());
}

static int cmp_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Median of n values: middle element of the sorted copy (n odd here).
static double median(const double *v, int n, double *lo, double *hi) {
  double s[NRUN];
  memcpy(s, v, n * sizeof *v);
  qsort(s, n, sizeof *s, cmp_double);
  *lo = s[0];
  *hi = s[n - 1];
  return n % 2 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
}

static void unlink_db(const char *path) {
  static const char *suffix[] = {"", "-journal", "-wal", "-shm"};
  char p[96];
  for (int i = 0; i < 4; i++) {
    snprintf(p, sizeof p, "%s%s", path, suffix[i]);
    unlink(p);
  }
}

// One measurement: fresh DELETE+FULL database with an empty table, NROW rows
// in transactions of BATCH rows. Row i is a 200-character text: "%08d" then
// 192 characters 'a' + (i+j) % 26. With sp=1 every INSERT is wrapped in
// SAVEPOINT s / RELEASE s. If probe is set, the sub-journal record count
// (Pager.nSubRec, a histogram over the savepoints) and whether the sub-journal
// is in memory are read just before each RELEASE (only in the untimed probe run).
static double run_case(int sp, int run, long cnt[NKIND], double *out_sync, int probe, int subrec_hist[4],
                       int *sj_file, char *readback) {
  char path[64], mode[24], sync[24], row[ROWSZ + 1];
  sqlite3 *db;
  sqlite3_stmt *ins, *begin, *commit, *save, *release;
  struct stat st;
  snprintf(path, sizeof path, "d%d-%d.db", sp, run);
  unlink_db(path);
  if (sqlite3_open(path, &db) != SQLITE_OK) die(db, "open");
  exec1(db, "PRAGMA journal_mode=DELETE", 0, 0);
  exec1(db, "PRAGMA synchronous=FULL", 0, 0);
  exec1(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)", 0, 0);
  stat(path, &st);
  db_ino = st.st_ino;
  if (sqlite3_prepare_v2(db, "INSERT INTO t(v) VALUES(?1)", -1, &ins, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "BEGIN", -1, &begin, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "COMMIT", -1, &commit, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "SAVEPOINT s", -1, &save, 0) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "RELEASE s", -1, &release, 0) != SQLITE_OK) die(db, "prepare");
  Pager *pager = sqlite3BtreePager(db->aDb[0].pBt);
  *sj_file = 0;
  memset(n_sync, 0, sizeof n_sync);
  sync_us = 0;
  double t0 = now_us();
  for (int i = 0; i < NROW; i++) {
    if (i % BATCH == 0 && (sqlite3_step(begin) != SQLITE_DONE || sqlite3_reset(begin))) die(db, "begin");
    snprintf(row, 9, "%08d", i);
    for (int j = 8; j < ROWSZ; j++) row[j] = (char)('a' + (i + j) % 26);
    if (sp && (sqlite3_step(save) != SQLITE_DONE || sqlite3_reset(save))) die(db, "savepoint");
    sqlite3_bind_text(ins, 1, row, ROWSZ, SQLITE_STATIC);
    if (sqlite3_step(ins) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(ins);
    if (sp && probe) {
      subrec_hist[pager->nSubRec < 3 ? pager->nSubRec : 3]++;
      if (isOpen(pager->sjfd) && !sqlite3JournalIsInMemory(pager->sjfd)) *sj_file = 1;
    }
    if (sp && (sqlite3_step(release) != SQLITE_DONE || sqlite3_reset(release))) die(db, "release");
    if (i % BATCH == BATCH - 1 && (sqlite3_step(commit) != SQLITE_DONE || sqlite3_reset(commit))) die(db, "commit");
  }
  double t1 = now_us();
  memcpy(cnt, n_sync, sizeof n_sync);
  *out_sync = sync_us / NROW;
  sqlite3_finalize(ins);
  sqlite3_finalize(begin);
  sqlite3_finalize(commit);
  sqlite3_finalize(save);
  sqlite3_finalize(release);
  exec1(db, "PRAGMA journal_mode", mode, sizeof mode);
  exec1(db, "PRAGMA synchronous", sync, sizeof sync);
  snprintf(readback, 64, "%s/%s", mode, sync);
  sqlite3_close(db);
  unlink_db(path);
  db_ino = 0;
  return (t1 - t0) / NROW;
}

int main(void) {
  static double us[2][NRUN], in_sync[2][NRUN], outside[2][NRUN];
  static long cnt[2][NRUN][NKIND];
  static char readback[2][64];
  static const char *name[2] = {"plain INSERT", "SAVEPOINT+INSERT+RELEASE"};
  double lo[2], hi[2], olo[2], ohi[2], med[2], omed[2];
  int hist[4] = {0, 0, 0, 0}, sjf;
  print_env("start");
  printf("%d rows of %d bytes per measurement, %d rows per transaction, DELETE+FULL; %d runs,\n"
         "the two cases alternate (odd runs plain first, even runs savepoint first);\n"
         "one untimed warm-up measurement of each case runs before run 1\n", NROW, ROWSZ, BATCH, NRUN);
  for (int sp = 0; sp < 2; sp++) run_case(sp, NRUN + 1, cnt[sp][0], &in_sync[sp][0], 0, hist, &sjf, readback[sp]);
  for (int r = 0; r < NRUN; r++)
    for (int n = 0; n < 2; n++) {
      int sp = r % 2 == 0 ? n : 1 - n;
      us[sp][r] = run_case(sp, r, cnt[sp][r], &in_sync[sp][r], 0, hist, &sjf, readback[sp]);
      outside[sp][r] = us[sp][r] - in_sync[sp][r];
    }
  int same = 1;
  for (int sp = 0; sp < 2; sp++) {
    long *c = cnt[sp][0];
    for (int r = 1; r < NRUN; r++)
      if (memcmp(cnt[sp][r], c, sizeof cnt[sp][r]) != 0) same = 0;
    printf("%s: readback %s, fdatasync per row %.6f (jrnl %ld dir %ld db %ld in %d txn)\n", name[sp],
           readback[sp], (double)(c[0] + c[1] + c[2]) / NROW, c[K_JRNL], c[K_DIR], c[K_DB], NROW / BATCH);
    printf("  us/row:                 ");
    for (int r = 0; r < NRUN; r++) printf(" %.2f", us[sp][r]);
    med[sp] = median(us[sp], NRUN, &lo[sp], &hi[sp]);
    printf(" | %.2f [%.2f-%.2f]\n", med[sp], lo[sp], hi[sp]);
    printf("  us/row outside fdatasync:");
    for (int r = 0; r < NRUN; r++) printf(" %.2f", outside[sp][r]);
    omed[sp] = median(outside[sp], NRUN, &olo[sp], &ohi[sp]);
    printf(" | %.2f [%.2f-%.2f]\n", omed[sp], olo[sp], ohi[sp]);
  }
  printf("sync counts identical in all %d runs: %s\n", NRUN, same ? "yes" : "no");
  printf("median difference savepoint - plain: %.2f us/row total, %.2f us/row outside fdatasync\n",
         med[1] - med[0], omed[1] - omed[0]);
  double ps;
  long pc[NKIND];
  run_case(1, NRUN, pc, &ps, 1, hist, &sjf, readback[1]);
  printf("probe (untimed savepoint run): sub-journal records before RELEASE: 0 in %d, 1 in %d, 2 in %d,\n"
         "  3+ in %d of %d savepoints; sub-journal spilled to a file: %s\n", hist[0], hist[1], hist[2], hist[3],
         NROW, sjf ? "yes" : "no");
  print_env("end");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 timing-savepoint.c -lm -o timing-savepoint && taskset -c 2 ./timing-savepoint
# -> loadavg at start: 3.06 3.63 3.18
# -> pinned: 1 CPU in affinity mask, running on CPU 2
# -> lscpu: CPU CORE    MAXMHZ
# -> lscpu:   2    1 5000.0000
# -> filesystem of run directory: zfs
# -> SQLite 3.53.4, page size 4096, unix VFS
# -> 1024 rows of 200 bytes per measurement, 256 rows per transaction, DELETE+FULL; 7 runs,
# -> the two cases alternate (odd runs plain first, even runs savepoint first);
# -> one untimed warm-up measurement of each case runs before run 1
# -> plain INSERT: readback delete/2, fdatasync per row 0.015625 (jrnl 8 dir 4 db 4 in 4 txn)
# ->   us/row:                  16.21 16.32 16.30 16.15 15.90 15.82 16.77 | 16.21 [15.82-16.77]
# ->   us/row outside fdatasync: 2.26 2.35 2.06 2.20 2.11 2.02 2.25 | 2.20 [2.02-2.35]
# -> SAVEPOINT+INSERT+RELEASE: readback delete/2, fdatasync per row 0.015625 (jrnl 8 dir 4 db 4 in 4 txn)
# ->   us/row:                  16.57 16.44 16.43 16.54 16.45 16.54 16.92 | 16.54 [16.43-16.92]
# ->   us/row outside fdatasync: 2.62 2.63 2.58 2.62 2.62 2.59 2.87 | 2.62 [2.58-2.87]
# -> sync counts identical in all 7 runs: yes
# -> median difference savepoint - plain: 0.33 us/row total, 0.42 us/row outside fdatasync
# -> probe (untimed savepoint run): sub-journal records before RELEASE: 0 in 7, 1 in 968, 2 in 49,
# ->   3+ in 0 of 1024 savepoints; sub-journal spilled to a file: no
# -> loadavg at end: 3.06 3.63 3.18
```

</details>

Hai trường hợp có cùng số sync, 16 lần cho 1024 row. Trung vị là 16.21 µs một row khi không có savepoint, 16.54 µs khi có. Chênh lệch 0.33 µs là $0.33 / 16.21 = 2.0\%$ tổng thời gian ở 256 row mỗi transaction. Khoảng min-max của tổng thời gian chồng lên nhau, nên chênh lệch này còn nằm trong độ dao động giữa các lần chạy. Tính riêng phần ngoài `fdatasync` thì trung vị là 2.20 và 2.62 µs, và hai khoảng min-max tách hẳn nhau. Savepoint không thêm lời gọi hệ thống nào (mục trên), nên 0.42 µs chênh lệch này là việc CPU, nhỏ so với khoảng 14 µs sync mỗi row. Dòng `probe` cho thấy sub-journal không bao giờ ra file. Theo quy tắc ở trên, một savepoint có $n$ record khi lời gọi của nó sửa $n$ page đã bị sửa trước đó trong transaction. Lời gọi thường chỉ sửa page lá cuối, nên 968 savepoint có 1 record. 7 savepoint không có record: 4 là lời gọi đầu của mỗi transaction, 3 là lời gọi mà mọi page nó sửa đều là page mới hoặc vào main journal lần đầu. 49 savepoint có 2 record.

Phần cuối của Output cho thấy savepoint thay đổi kết quả khi một lời gọi lỗi:

- **Lỗi `UNIQUE` chỉ huỷ lệnh lỗi.** Lời gọi 100 chèn một row trùng tên với lời gọi 10, và nhận lỗi 2067, `SQLITE_CONSTRAINT_UNIQUE`. Ở cả hai cách, số row trước, lúc lỗi và sau lời gọi đều là 100, và transaction vẫn mở. Trong transaction, lỗi ràng buộc với cách xử lý mặc định `ABORT` chỉ rollback lệnh lỗi ([`vdbeaux.c` dòng 3444-3448](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3444-L3448)). SQLite làm việc này bằng một savepoint ẩn quanh lệnh, gọi là statement journal ([`btree.c` dòng 4575-4580](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L4575-L4580)). Lệnh `INSERT ... VALUES` một row không cần cả savepoint ẩn đó, vì nó kiểm mọi ràng buộc trước khi ghi ([`build.c` dòng 5398-5407](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L5398-L5407)). Output in `INSERT uses a statement journal: 0`.
- **Savepoint làm mỗi lời gọi thành tất cả hoặc không gì cả.** Lời gọi 200 có hai row: một tên mới, rồi tên của lời gọi 20. Có savepoint thì `ROLLBACK TO` huỷ luôn row đầu, và số row về 199. Không có savepoint thì row đầu ở lại, số row là 200. Sau `COMMIT`, hai cách giữ 254 và 255 row trong 257 row của 256 lời gọi. Đây đúng là điều comment của `SavePoint` mô tả: một lời gọi lỗi chỉ huỷ các row của chính nó ([`database.h` dòng 99-101](../storage/code/mdd/database.h#L99-L101)).

Hai quy tắc nữa trong `database.h` đi từ cơ chế journal:

- **Commit trước khi file rời connection.** Batch phải commit trước khi một connection khác đọc file, hay trước khi `mksquashfs` chép `database.db3` vào report ([`database.h` dòng 28-36](../storage/code/mdd/database.h#L28-L36)). Row của batch đang mở chưa nằm trong file. Nếu cache đã spill, file còn chứa page chưa commit, còn bản gốc nằm trong journal ([journal.md mục 2.4](journal/journal.md#24-journal-nhiều-segment-sau-spill)). [Tài liệu howtocorrupt, mục 1.2](https://www.sqlite.org/howtocorrupt.html#_backup_or_restore_while_a_transaction_is_active) viết về bản chép lúc đó: *"The backup copy then might contain some old and some new content, and thus be corrupt."*
- **Batch không có giới hạn thời gian.** Crash giữa scan làm mất các row của batch đang mở. Comment trong code giải thích vì sao chấp nhận được: các bảng của `database.db3` bị xoá ở mỗi lần kích hoạt, và scan chết trước khi xong không tạo report ([`database.h` dòng 66-68](../storage/code/mdd/database.h#L66-L68)).

### 5.2. Journal mode cho hash cache theo từng scan

**Bài toán.** Mỗi scan ghi một hash cache riêng. Mỗi file quét xong, `InsertHash()` thêm kết quả vào bảng `hash_values` và digest SHA-256 vào bảng `hashes` ([`database.cpp` dòng 3923-3972](../storage/code/mdd/database.cpp#L3923-L3972)). Việc ghi dùng batch 512 row, và savepoint quanh mỗi lời gọi như mục 5.1 ([dòng 3788](../storage/code/mdd/database.cpp#L3788), [dòng 3939-3940](../storage/code/mdd/database.cpp#L3939-L3940)). Không connection nào khác đọc file này trong lúc scan chạy ([dòng 3934-3938](../storage/code/mdd/database.cpp#L3934-L3938)). Cache chỉ là phần tối ưu cho lần scan sau, nên file của một scan bị ngắt có thể bỏ đi ([dòng 3785-3787](../storage/code/mdd/database.cpp#L3785-L3787), [dòng 3796-3797](../storage/code/mdd/database.cpp#L3796-L3797)). Database này cần ghi ít byte và không cần sống sót qua crash, nhưng `ROLLBACK TO` vẫn phải đúng.

**Cách làm.** Page 16384 byte, `journal_mode=MEMORY`, `synchronous=OFF`, `locking_mode=EXCLUSIVE` và `temp_store=MEMORY` ([`database.cpp` dòng 3822](../storage/code/mdd/database.cpp#L3822), [dòng 3843-3848](../storage/code/mdd/database.cpp#L3843-L3848)). Comment ngay trên các pragma ghi lý do chọn `MEMORY` thay vì `WAL` hay `OFF` ([dòng 3823-3842](../storage/code/mdd/database.cpp#L3823-L3842)).

Chương trình dưới đây mô phỏng một scan 5120 file với schema và các lệnh `INSERT` của MDD ([`database.cpp` dòng 3762-3771](../storage/code/mdd/database.cpp#L3762-L3771), [`database.h` dòng 486-487](../storage/code/mdd/database.h#L486-L487)). Mỗi kết quả là một chuỗi JSON trung bình 1622 byte, mỗi digest là 32 byte giả ngẫu nhiên, không trùng nhau. Nó chạy bốn cấu hình: của MDD, của MDD nhưng `journal_mode=OFF`, `WAL` + `NORMAL`, và mặc định `DELETE` + `FULL`. `strace` cộng số byte ghi vào từng file và đếm `fdatasync`. Số byte mỗi row tính trên phần chèn và lúc đóng connection, không tính bước tạo schema.

<details>
<summary>Code</summary>

```bash
# Models MetaDefender Drive's per-scan hash cache (HashDatabase) with SQLite
# 3.53.4: page_size 16384, the split schema (hash_values + hashes WITHOUT
# ROWID), 5120 InsertHash calls, 512 rows per transaction, a SAVEPOINT around
# each call. Four configurations: the MDD one (journal_mode=MEMORY,
# synchronous=OFF, locking_mode=EXCLUSIVE, temp_store=MEMORY), the same with
# journal_mode=OFF, WAL + synchronous=NORMAL, DELETE + synchronous=FULL.
# strace sums the bytes written to each file and counts the syncs.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash mdd-hashcache.sh
set -eu
export LC_ALL=C

cat > rb.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"

static sqlite3 *db;

static void ex(const char *sql){
  char *e = 0;
  if( sqlite3_exec(db, sql, 0, 0, &e)!=SQLITE_OK ){
    printf("error in %s: %s\n", sql, e); exit(1);
  }
}
static i64 q1(const char *sql){
  sqlite3_stmt *s; i64 v = -1;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  if( sqlite3_step(s)==SQLITE_ROW ) v = sqlite3_column_int64(s, 0);
  sqlite3_finalize(s);
  return v;
}
static void qs(const char *sql, char *out, int n){
  sqlite3_stmt *s;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  out[0] = 0;
  if( sqlite3_step(s)==SQLITE_ROW ){
    snprintf(out, n, "%s", (const char*)sqlite3_column_text(s, 0));
  }
  sqlite3_finalize(s);
}

/* Deterministic synthetic data: splitmix64 */
static u64 mix(u64 x){
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}
static void hexs(char *o, u64 seed, int n){
  u64 s = seed; int k;
  for(k=0; k<n; k++){
    if( k%16==0 ) s = mix(s);
    o[k] = "0123456789abcdef"[(s >> (4*(k%16))) & 15];
  }
  o[n] = 0;
}
/* A scan result shaped like the JSON InsertHash stores (about 1.6 KB). */
static const char *engines[] = { "Avira", "ClamAV", "Bitdefender", "ESET",
  "K7", "Ikarus", "AhnLab", "Emsisoft", "Vir.IT eXplorer", "Quick Heal" };
static int scan_json(char *b, int cap, int i){
  char md5[33], sha1[41], sha256[65]; int k, n = 0, e;
  hexs(md5, 3*(u64)i+1, 32); hexs(sha1, 3*(u64)i+2, 40); hexs(sha256, 3*(u64)i+3, 64);
  n += snprintf(b+n, cap-n, "{\"file_info\":{\"display_name\":\"report-%05d.docx\","
    "\"file_size\":%d,\"file_type_category\":\"D\",\"file_type_description\":"
    "\"Microsoft Word document\",\"md5\":\"%s\",\"sha1\":\"%s\",\"sha256\":\"%s\"},"
    "\"process_info\":{\"profile\":\"File process\",\"result\":\"Allowed\","
    "\"verdicts\":[\"No Threat Detected\"]},\"scan_results\":{"
    "\"scan_all_result_a\":\"No Threat Detected\",\"scan_all_result_i\":0,"
    "\"total_avs\":10,\"total_detected_avs\":0,\"scan_details\":{",
    i, 20000 + (int)(mix(i) % 900000), md5, sha1, sha256);
  for(k=0; k<10; k++){
    e = (int)(mix((u64)i*16+k) % 900);
    n += snprintf(b+n, cap-n, "%s\"%s\":{\"scan_result_i\":0,\"threat_found\":\"\","
      "\"def_time\":\"2026-12-0%dT0%d:00:00.000Z\",\"scan_time\":%d}",
      k ? "," : "", engines[k], 1 + k%7, k%10, 5 + e);
  }
  n += snprintf(b+n, cap-n, "}},\"vulnerability_info\":{\"verdict\":0},"
    "\"dlp_info\":{\"verdict\":0}}");
  return n;
}

static const i64 scan_ts = 1796688000;   /* one timestamp per scan */

int main(int argc, char **argv){
  const char *cfg = argv[1];
  sqlite3_stmt *val, *hash; char jm[32], lm[32], json[4096];
  unsigned char key[32]; u64 h = 0; int i, k, n, rows = 0, open = 0, tx = 0;
  long nJson = 0;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  if( sqlite3_open_v2("t.db", &db, SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0) ){
    printf("open failed\n"); return 1;
  }
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int*)0);
  ex("PRAGMA page_size=16384");
  if( strcmp(cfg, "mdd")==0 || strcmp(cfg, "off")==0 ){
    /* HashDatabase::OpenAndInitialize; "off" swaps only the journal mode */
    qs(strcmp(cfg, "mdd")==0 ? "PRAGMA journal_mode=MEMORY"
                             : "PRAGMA journal_mode=OFF", jm, sizeof jm);
    ex("PRAGMA synchronous=OFF");
    ex("PRAGMA locking_mode=EXCLUSIVE");
    ex("PRAGMA temp_store=MEMORY");
  }else if( strcmp(cfg, "wal")==0 ){
    qs("PRAGMA journal_mode=WAL", jm, sizeof jm);
    ex("PRAGMA synchronous=NORMAL");
  }else{
    qs("PRAGMA journal_mode=DELETE", jm, sizeof jm);
    ex("PRAGMA synchronous=FULL");
  }
  sqlite3_busy_timeout(db, 5000);
  /* HashDatabase's schema script, then the two scans inserts */
  ex("CREATE TABLE IF NOT EXISTS hash_values(id INTEGER PRIMARY KEY, codec INTEGER NOT NULL, original_size INTEGER NOT NULL, json_blob BLOB NOT NULL)");
  ex("CREATE TABLE IF NOT EXISTS hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID");
  ex("CREATE TABLE IF NOT EXISTS scans(timestamp INTEGER PRIMARY KEY)");
  ex("CREATE TABLE IF NOT EXISTS compression_dictionary(id INTEGER PRIMARY KEY CHECK (id = 1), zstd_dictionary_id INTEGER NOT NULL, compression_level INTEGER NOT NULL, dictionary_blob BLOB NOT NULL)");
  ex("CREATE TABLE IF NOT EXISTS archive_findings(id INTEGER PRIMARY KEY, hash BLOB NOT NULL, json_blob BLOB NOT NULL, timestamp INTEGER NOT NULL)");
  ex("CREATE UNIQUE INDEX IF NOT EXISTS archive_findings_hash_idx ON archive_findings(hash)");
  ex("DROP INDEX IF EXISTS hashes_index");
  ex("CREATE INDEX IF NOT EXISTS hashes_timestamp_idx ON hashes(timestamp)");
  ex("INSERT OR IGNORE INTO scans(timestamp) SELECT DISTINCT timestamp FROM hashes");
  ex("INSERT OR IGNORE INTO scans(timestamp) VALUES (1796688000)");
  qs("PRAGMA locking_mode", lm, sizeof lm);
  {
    char sy[8], ts[8], ps[16];
    qs("PRAGMA synchronous", sy, sizeof sy);
    qs("PRAGMA temp_store", ts, sizeof ts);
    qs("PRAGMA page_size", ps, sizeof ps);
    char ac[16];
    qs("PRAGMA wal_autocheckpoint", ac, sizeof ac);
    printf("%s: journal_mode %s, synchronous %s, locking_mode %s, "
           "temp_store %s, page_size %s, wal_autocheckpoint %s\n",
           cfg, jm, sy, lm, ts, ps, ac);
  }
  sqlite3_prepare_v2(db, "INSERT INTO hash_values (codec, original_size, "
                     "json_blob) VALUES (?, ?, ?)", -1, &val, 0);
  sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO hashes (hash, value_id, "
                     "timestamp) VALUES (?, ?, ?)", -1, &hash, 0);
  printf("@@MEASURE\n");
  for(i=0; i<5120; i++){
    for(k=0; k<32; k++){
      if( k%8==0 ) h = mix(0x5eedULL*1000003 + (u64)i*4 + k/8);
      key[k] = (unsigned char)(h >> (8*(k%8)));
    }
    n = scan_json(json, sizeof json, i);
    nJson += n;
    /* InsertHash: join the batch, SAVEPOINT, value row, hash row, RELEASE */
    if( !open ){ ex("BEGIN"); open = 1; rows = 0; }
    ex("SAVEPOINT mdd_insert");
    sqlite3_bind_int(val, 1, 0);
    sqlite3_bind_int64(val, 2, n);
    sqlite3_bind_blob(val, 3, json, n, SQLITE_STATIC);
    if( sqlite3_step(val)!=SQLITE_DONE ){ printf("value insert failed\n"); return 1; }
    sqlite3_reset(val);
    sqlite3_bind_blob(hash, 1, key, 32, SQLITE_STATIC);
    sqlite3_bind_int64(hash, 2, sqlite3_last_insert_rowid(db));
    sqlite3_bind_int64(hash, 3, scan_ts);
    if( sqlite3_step(hash)!=SQLITE_DONE ){ printf("hash insert failed\n"); return 1; }
    sqlite3_reset(hash);
    ex("RELEASE mdd_insert");
    rows++;
    if( rows>=512 ){ ex("COMMIT"); open = 0; tx++; }
  }
  {
    char c1[16], c2[16], pc[16];
    qs("SELECT count(*) FROM hashes", c1, sizeof c1);
    qs("SELECT count(*) FROM hash_values", c2, sizeof c2);
    int cur = 0, hi = 0;
    qs("PRAGMA page_count", pc, sizeof pc);
    sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &hi, 0);
    printf("rows: hashes %s, hash_values %s, transactions %d, "
           "mean json bytes %ld, page_count %s\n", c1, c2, tx, nJson/5120, pc);
    printf("cache_size %d, cache spills %d\n", (int)q1("PRAGMA cache_size"), cur);
  }
  sqlite3_finalize(val);
  sqlite3_finalize(hash);
  printf("@@CLOSE\n");
  sqlite3_close(db);
  printf("@@END\n");
  return 0;
}
EOF
gcc -O2 -Wall rb.c -lm -o rb

# Sum the traced syscalls per file and phase. Phases are cut at the
# @@ markers the program writes to stdout: setup, measure (the inserts),
# close. strace -xx prints buffers and paths in hex: a WAL frame header (24 bytes)
# starts with the page number (big-endian u32); a database page write's
# page number is offset / 16384 + 1.
cat > sumb.py <<'PY'
import os, re, sys
cwd = os.path.realpath(sys.argv[2])
phase = 'setup'
st = {}
frames = {}       # phase -> list of page numbers written as WAL frames
dbpages = {}      # phase -> list of page numbers written to the database
def add(ph, f, k, v=1):
    d = st.setdefault(ph, {}).setdefault(f, {})
    d[k] = d.get(k, 0) + v
def buf(rest):
    m = re.search(r'"((?:\\x[0-9a-f]{2})*)"', rest)
    return bytes.fromhex(m.group(1).replace('\\x', '')) if m else b''
for line in open(sys.argv[1]):
    m = re.match(r'(\w+)\((\w+)?(?:<([^>]*)>)?(.*)= (-?\d+)', line)
    if not m:
        continue
    call, fdpath, rest, ret = m.group(1), m.group(3), m.group(4), int(m.group(5))
    if call == 'write' and buf(rest).startswith(b'@@'):
        phase = buf(rest)[2:].strip().decode().lower()
        continue
    if fdpath is None or call == 'write':
        continue
    p = os.path.realpath(bytes.fromhex(fdpath.replace('\\x', '')).decode())
    if p != cwd and os.path.dirname(p) != cwd:
        continue
    f = '.' if p == cwd else os.path.basename(p)
    if call == 'pwrite64' and ret > 0:
        add(phase, f, 'bytes', ret)
        add(phase, f, 'w%d' % ret)
        off = int(re.search(r'(\d+)\)\s*$', rest).group(1))
        if f == 't.db-wal' and ret == 24:
            frames.setdefault(phase, []).append(int.from_bytes(buf(rest)[:4], 'big'))
        if f == 't.db' and ret == 16384:
            dbpages.setdefault(phase, []).append(off // 16384 + 1)
    elif call in ('fdatasync', 'fsync', 'ftruncate'):
        add(phase, f, call)
def g(phs, f, k):
    return sum(st.get(ph, {}).get(f, {}).get(k, 0) for ph in phs)
meas = ('measure', 'close')
cfg = sys.argv[3]
res = {}
for f in ('t.db', 't.db-journal', 't.db-wal', 't.db-shm'):
    res[f] = g(meas, f, 'bytes')
res['sync'] = sum(g(meas, f, 'fdatasync') + g(meas, f, 'fsync') for f in
                  ('t.db', 't.db-journal', 't.db-wal', '.'))
print('  setup (open, pragmas, schema): db %d, journal %d, wal %d bytes' % (
    g(['setup'], 't.db', 'bytes'), g(['setup'], 't.db-journal', 'bytes'),
    g(['setup'], 't.db-wal', 'bytes')))
print('  inserts + close: db %d, journal %d, wal %d, shm %d bytes; '
      'fdatasync db %d, journal %d, wal %d, dir %d; db truncates %d' % (
    res['t.db'], res['t.db-journal'], res['t.db-wal'], res['t.db-shm'],
    g(meas, 't.db', 'fdatasync'), g(meas, 't.db-journal', 'fdatasync'),
    g(meas, 't.db-wal', 'fdatasync'), g(meas, '.', 'fdatasync'),
    g(meas, 't.db', 'ftruncate')))
dbw = dbpages.get('measure', []) + dbpages.get('close', [])
print('  db page writes %d (%d at close), distinct pages %d; journal: %d '
      'headers (512 B), %d page records (4+16384+4 B), %d nRec updates (12 B)' % (
    len(dbw), len(dbpages.get('close', [])), len(set(dbw)),
    g(meas, 't.db-journal', 'w512'), g(meas, 't.db-journal', 'w16384'),
    g(meas, 't.db-journal', 'w12')))
if cfg == 'wal':
    fm = frames.get('measure', [])
    ck = set(dbpages.get('close', []))
    print('  wal frames: setup %d, inserts %d (distinct pages %d, so %d frames '
          'hold a page that a later frame replaces); wal header writes %d' % (
        len(frames.get('setup', [])), len(fm), len(set(fm)), len(fm) - len(set(fm)),
        g(meas, 't.db-wal', 'w32')))
    print('  checkpoint at close copied %d pages: %d written by the inserts, '
          '%d only by the setup' % (len(ck), len(ck & set(fm)), len(ck - set(fm))))
open(sys.argv[4], 'a').write('%s %d %d %d %d %d\n' % (cfg, res['t.db'],
    res['t.db-journal'], res['t.db-wal'], res['t.db-shm'], res['sync']))
PY

for cfg in mdd off wal delete; do
  mkdir run-$cfg
  (cd run-$cfg &&
   strace -y -qq -xx -s 32 -o trace.txt \
     -e trace=pwrite64,write,fdatasync,fsync,ftruncate ../rb $cfg > out.txt)
  grep -v '^@@' run-$cfg/out.txt
  python3 sumb.py run-$cfg/trace.txt run-$cfg $cfg totals.txt
done

# Per row: bytes written per file during the inserts and the close, divided
# by the 5120 rows. total = db + journal + wal (the -shm column is shown
# separately: the wal-index is updated through mmap, not pwrite).
python3 - totals.txt <<'PY'
import sys
rows = 5120
t = {}
print('%-7s %10s %10s %10s %10s %10s %9s' % ('config', 'db B/row',
      'jrnl B/row', 'wal B/row', 'total B/row', 'total KiB', 'fdatasync'))
for line in open(sys.argv[1]):
    cfg, db, jr, wal, shm, sync = line.split()
    db, jr, wal, sync = int(db), int(jr), int(wal), int(sync)
    total = db + jr + wal
    t[cfg] = (db, jr, wal, total)
    print('%-7s %10.1f %10.1f %10.1f %11.1f %10.2f %9d' % (cfg, db / rows,
          jr / rows, wal / rows, total / rows, total / rows / 1024, sync))
print('db bytes off == db bytes mdd: %s' % ('yes' if t['off'][0] == t['mdd'][0] else 'no'))
print('ratio wal total / mdd total = %d / %d = %.3f' % (t['wal'][3], t['mdd'][3],
      t['wal'][3] / t['mdd'][3]))
# WAL writes each committed page once as a frame (24-byte header + page) and
# the checkpoint writes the newest copy of each distinct page once more.
frames = t['wal'][2] // (24 + 16384)
ckpt = t['wal'][0] // 16384
print('wal file bytes = %d frames x (24 + 16384): %s' % (frames,
      'yes' if t['wal'][2] == frames * (24 + 16384) else 'no'))
print('%d frames x 16384 == mdd db bytes: %s' % (frames,
      'yes' if frames * 16384 == t['mdd'][0] else 'no'))
print('ratio = 1 + 24/16384 + %d/%d = %.3f' % (ckpt, frames,
      1 + 24 / 16384 + ckpt / frames))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash mdd-hashcache.sh
# -> mdd: journal_mode memory, synchronous 0, locking_mode exclusive, temp_store 2, page_size 16384, wal_autocheckpoint 1000
# -> rows: hashes 5120, hash_values 5120, transactions 10, mean json bytes 1622, page_count 549
# -> cache_size -2000, cache spills 0
# ->   setup (open, pragmas, schema): db 245760, journal 0, wal 0 bytes
# ->   inserts + close: db 11976704, journal 0, wal 0, shm 0 bytes; fdatasync db 0, journal 0, wal 0, dir 0; db truncates 0
# ->   db page writes 731 (0 at close), distinct pages 545; journal: 0 headers (512 B), 0 page records (4+16384+4 B), 0 nRec updates (12 B)
# -> off: journal_mode off, synchronous 0, locking_mode exclusive, temp_store 2, page_size 16384, wal_autocheckpoint 1000
# -> rows: hashes 5120, hash_values 5120, transactions 10, mean json bytes 1622, page_count 549
# -> cache_size -2000, cache spills 0
# ->   setup (open, pragmas, schema): db 245760, journal 0, wal 0 bytes
# ->   inserts + close: db 11976704, journal 0, wal 0, shm 0 bytes; fdatasync db 0, journal 0, wal 0, dir 0; db truncates 0
# ->   db page writes 731 (0 at close), distinct pages 545; journal: 0 headers (512 B), 0 page records (4+16384+4 B), 0 nRec updates (12 B)
# -> wal: journal_mode wal, synchronous 1, locking_mode normal, temp_store 0, page_size 16384, wal_autocheckpoint 1000
# -> rows: hashes 5120, hash_values 5120, transactions 10, mean json bytes 1622, page_count 549
# -> cache_size -2000, cache spills 0
# ->   setup (open, pragmas, schema): db 16384, journal 524, wal 246152 bytes
# ->   inserts + close: db 8994816, journal 0, wal 11994248, shm 0 bytes; fdatasync db 1, journal 0, wal 1, dir 0; db truncates 1
# ->   db page writes 549 (549 at close), distinct pages 549; journal: 0 headers (512 B), 0 page records (4+16384+4 B), 0 nRec updates (12 B)
# ->   wal frames: setup 15, inserts 731 (distinct pages 545, so 186 frames hold a page that a later frame replaces); wal header writes 0
# ->   checkpoint at close copied 549 pages: 545 written by the inserts, 4 only by the setup
# -> delete: journal_mode delete, synchronous 2, locking_mode normal, temp_store 0, page_size 16384, wal_autocheckpoint 1000
# -> rows: hashes 5120, hash_values 5120, transactions 10, mean json bytes 1622, page_count 549
# -> cache_size -2000, cache spills 0
# ->   setup (open, pragmas, schema): db 262144, journal 135328, wal 0 bytes
# ->   inserts + close: db 11976704, journal 3119720, wal 0, shm 0 bytes; fdatasync db 10, journal 20, wal 0, dir 10; db truncates 0
# ->   db page writes 731 (0 at close), distinct pages 545; journal: 10 headers (512 B), 190 page records (4+16384+4 B), 10 nRec updates (12 B)
# -> config    db B/row jrnl B/row  wal B/row total B/row  total KiB fdatasync
# -> mdd         2339.2        0.0        0.0      2339.2       2.28         0
# -> off         2339.2        0.0        0.0      2339.2       2.28         0
# -> wal         1756.8        0.0     2342.6      4099.4       4.00         2
# -> delete      2339.2      609.3        0.0      2948.5       2.88        40
# -> db bytes off == db bytes mdd: yes
# -> ratio wal total / mdd total = 20989064 / 11976704 = 1.752
# -> wal file bytes = 731 frames x (24 + 16384): yes
# -> 731 frames x 16384 == mdd db bytes: yes
# -> ratio = 1 + 24/16384 + 549/731 = 1.752
```

</details>

<div align="center">

| `journal_mode` + `synchronous` | Byte vào database mỗi row | Byte vào journal mỗi row | Byte vào `-wal` mỗi row | Tổng (KiB mỗi row) | `fdatasync` |
|:---|---:|---:|---:|---:|---:|
| `MEMORY` + `OFF` (MDD) | 2339.2 | 0 | 0 | 2.28 | 0 |
| `OFF` + `OFF` | 2339.2 | 0 | 0 | 2.28 | 0 |
| `WAL` + `NORMAL` | 1756.8 | 0 | 2342.6 | 4.00 | 2 |
| `DELETE` + `FULL` | 2339.2 | 609.3 | 0 | 2.88 | 40 |

</div>

- **`MEMORY` và `OFF` ghi bằng nhau và không sync lần nào.** Mỗi commit ghi mọi page bẩn vào file database: 731 lần ghi page 16384 byte vào 545 page khác nhau, tức $731 \cdot 16384 = 11976704$ byte. Không có byte journal nào, vì `MEMORY` giữ journal trong RAM và `OFF` không có journal ([journal.md mục 5](journal/journal.md#5-journal-mode-memory-và-off)). Không có sync, vì `synchronous=OFF` bỏ cả sync journal lẫn sync database (mục 3.1).
- **`DELETE` + `FULL` ghi thêm journal và sync 40 lần.** 10 commit, mỗi commit 4 lần sync (mục 3.1). Journal gồm 10 header, 190 record 16392 byte và 10 lần ghi magic cùng `nRec`: $10 \cdot 512 + 190 \cdot 16392 + 10 \cdot 12 = 3119720$ byte.
- **`WAL` ghi mỗi page vào `-wal`, rồi ghi bản mới nhất một lần nữa lúc checkpoint.** 731 frame, mỗi frame là 24 byte header cộng page: $731 \cdot (24 + 16384) = 11994248$ byte. Page trong các frame đúng là các page mà `MEMORY` ghi vào file database. Trong lúc chèn không có checkpoint nào: `-wal` chỉ có $15 + 731 = 746$ frame, dưới ngưỡng 1000 frame của auto-checkpoint ([wal.md mục 4](wal/wal.md#4-checkpoint)). Checkpoint duy nhất chạy lúc đóng connection. Nó chép bản mới nhất của 549 page về file database: 545 page do phần chèn ghi, 4 page chỉ bước tạo schema ghi. 186 frame chứa page mà một frame sau ghi đè, nên checkpoint không chép chúng. 2 lần sync là sync `-wal` trước khi chép và sync file database sau khi chép ([wal.md mục 4](wal/wal.md#4-checkpoint)).

Tỉ lệ byte giữa `WAL` và `MEMORY` tách được thành ba phần:

$$\frac{731 \cdot (16384 + 24) + 549 \cdot 16384}{731 \cdot 16384} = 1 + \frac{24}{16384} + \frac{549}{731} = 1.752$$

Số 1 là page trong frame, đúng bằng phần `MEMORY` ghi. Phần thứ hai là header frame. Phần thứ ba là checkpoint, chép mỗi page khác nhau một lần. Tỉ lệ vì vậy tùy workload. Nó gần 2 khi mỗi frame là một page khác nhau, và nhỏ hơn khi nhiều frame ghi lại cùng page trước checkpoint. Con số 1.752 chỉ đúng cho mô hình 5120 row này.

`OFF` ghi đúng bằng `MEMORY`, nhưng `ROLLBACK TO` của nó không làm gì ([journal.md mục 5.1](journal/journal.md#51-rollback-và-rollback-to)). Chương trình dưới đây chạy một batch 512 lời gọi như `InsertHash()`, mỗi lời gọi bọc trong savepoint, ở `MEMORY` và ở `OFF`. Lời gọi 200 lỗi sau khi đã chèn row vào `hash_values`: digest của nó dài 31 byte, nên lệnh chèn vào `hashes` vi phạm `CHECK (length(hash) = 32)` của schema. Chương trình làm như destructor của `SavePoint`: `ROLLBACK TO` rồi `RELEASE` ([`database.h` dòng 114-126](../storage/code/mdd/database.h#L114-L126)). MDD kiểm digest trước khi ghi ([`database.cpp` dòng 3927-3930](../storage/code/mdd/database.cpp#L3927-L3930)), nên lỗi `CHECK` ở đây chỉ đóng vai một lệnh thứ hai ném exception.

<details>
<summary>Code</summary>

```bash
# Shows what ROLLBACK TO does inside a 512-row batch of MetaDefender Drive's
# per-scan hash cache with SQLite 3.53.4: journal_mode=MEMORY (the MDD
# configuration) against journal_mode=OFF, everything else equal
# (synchronous=OFF, locking_mode=EXCLUSIVE, temp_store=MEMORY, page_size
# 16384). Call 200 of the batch fails like an InsertHash whose second
# statement throws: its hash_values row is in, the hashes row fails a CHECK,
# and the SavePoint destructor runs ROLLBACK TO + RELEASE.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash mdd-rollbackto.sh
set -eu
export LC_ALL=C

cat > rc.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"
#include <unistd.h>

static sqlite3 *db;
static sqlite3_stmt *val, *hash;

static int ex(const char *sql){
  int rc = sqlite3_exec(db, sql, 0, 0, 0);
  if( rc!=SQLITE_OK && rc!=SQLITE_CONSTRAINT ){
    printf("error %d in %s\n", rc, sql); exit(1);
  }
  return rc;
}
static i64 q1(const char *sql){
  sqlite3_stmt *s; i64 v = -1;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  if( sqlite3_step(s)==SQLITE_ROW ) v = sqlite3_column_int64(s, 0);
  sqlite3_finalize(s);
  return v;
}
static void qs(const char *sql, char *out, int n){
  sqlite3_stmt *s;
  sqlite3_prepare_v2(db, sql, -1, &s, 0);
  out[0] = 0;
  if( sqlite3_step(s)==SQLITE_ROW ){
    snprintf(out, n, "%s", (const char*)sqlite3_column_text(s, 0));
  }
  sqlite3_finalize(s);
}
static u64 mix(u64 x){
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

/* The two statements of InsertHash. keylen 32 is a valid digest; 31 makes
** the hashes row fail CHECK (length(hash) = 32). Returns the extended
** result code of the failing step, 0 on success. */
static int insert_hash(int i, int keylen){
  unsigned char key[32], json[1600]; u64 h = 0; int k;
  for(k=0; k<32; k++){
    if( k%8==0 ) h = mix((u64)i*4 + k/8);
    key[k] = (unsigned char)(h >> (8*(k%8)));
  }
  for(k=0; k<(int)sizeof json; k++) json[k] = "{}\":,abcdef0123456789"[mix((u64)i*2048+k) % 21];
  sqlite3_bind_int(val, 1, 0);
  sqlite3_bind_int64(val, 2, sizeof json);
  sqlite3_bind_blob(val, 3, json, sizeof json, SQLITE_STATIC);
  if( sqlite3_step(val)!=SQLITE_DONE ){ sqlite3_reset(val); return sqlite3_extended_errcode(db); }
  sqlite3_reset(val);
  sqlite3_bind_blob(hash, 1, key, keylen, SQLITE_TRANSIENT);
  sqlite3_bind_int64(hash, 2, sqlite3_last_insert_rowid(db));
  sqlite3_bind_int64(hash, 3, 1796688000);
  if( sqlite3_step(hash)!=SQLITE_DONE ){ sqlite3_reset(hash); return sqlite3_extended_errcode(db); }
  sqlite3_reset(hash);
  return 0;
}

int main(int argc, char **argv){
  const char *cfg = argv[1];
  char jm[16], ic[64]; int i, err; i64 before = 0, atErr = 0, after = 0;
  int jOpen = 0, jMem = 0, sjOpen = 0, rcTo = 0; i64 jOff = 0, nSub = 0;
  Pager *p;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  sqlite3_open_v2("t.db", &db, SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int*)0);
  ex("PRAGMA page_size=16384");
  qs(strcmp(cfg, "memory")==0 ? "PRAGMA journal_mode=MEMORY"
                              : "PRAGMA journal_mode=OFF", jm, sizeof jm);
  ex("PRAGMA synchronous=OFF");
  ex("PRAGMA locking_mode=EXCLUSIVE");
  ex("PRAGMA temp_store=MEMORY");
  ex("CREATE TABLE hash_values(id INTEGER PRIMARY KEY, codec INTEGER NOT NULL, original_size INTEGER NOT NULL, json_blob BLOB NOT NULL)");
  ex("CREATE TABLE hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID");
  ex("CREATE INDEX hashes_timestamp_idx ON hashes(timestamp)");
  sqlite3_prepare_v2(db, "INSERT INTO hash_values (codec, original_size, json_blob) VALUES (?, ?, ?)", -1, &val, 0);
  sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO hashes (hash, value_id, timestamp) VALUES (?, ?, ?)", -1, &hash, 0);
  p = sqlite3BtreePager(db->aDb[0].pBt);
  {
    char lm[16];
    qs("PRAGMA locking_mode", lm, sizeof lm);
    printf("%s: journal_mode %s, synchronous %lld, locking_mode %s, "
           "temp_store %lld, page_size %lld\n", jm, jm, q1("PRAGMA synchronous"),
           lm, q1("PRAGMA temp_store"), q1("PRAGMA page_size"));
  }

  ex("BEGIN");
  for(i=0; i<512; i++){
    if( i==200 ) before = q1("SELECT count(*) FROM hash_values");
    ex("SAVEPOINT mdd_insert");
    err = insert_hash(i, i==200 ? 31 : 32);
    if( err ){
      atErr = q1("SELECT count(*) FROM hash_values");
      jOpen = isOpen(p->jfd);
      jMem = jOpen && sqlite3JournalIsInMemory(p->jfd);
      jOff = p->journalOff;
      sjOpen = isOpen(p->sjfd);
      nSub = p->nSubRec;
      rcTo = ex("ROLLBACK TO mdd_insert");
      after = q1("SELECT count(*) FROM hash_values");
      printf("%s: call %d failed with %d (SQLITE_CONSTRAINT_CHECK)\n", jm, i, err);
    }
    ex("RELEASE mdd_insert");
  }
  ex("COMMIT");
  qs("PRAGMA integrity_check", ic, sizeof ic);
  printf("%s: main journal open %d, in memory %d, %lld bytes; sub-journal "
         "open %d, nSubRec %lld; ROLLBACK TO returned %d\n",
         jm, jOpen, jMem, jOff, sjOpen, nSub, rcTo);
  printf("%s: hash_values rows before call 200 %lld, at the error %lld, "
         "after ROLLBACK TO %lld\n", jm, before, atErr, after);
  printf("%s: after COMMIT hashes %lld, hash_values %lld, values no hash "
         "points to %lld, integrity_check %s, %s exists: %s\n", jm,
         q1("SELECT count(*) FROM hashes"), q1("SELECT count(*) FROM hash_values"),
         q1("SELECT count(*) FROM hash_values WHERE id NOT IN (SELECT value_id FROM hashes)"),
         ic, "t.db-journal", access("t.db-journal", F_OK)==0 ? "yes" : "no");
  sqlite3_finalize(val);
  sqlite3_finalize(hash);
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall rc.c -lm -o rc

for cfg in memory off; do
  mkdir run-$cfg
  (cd run-$cfg && ../rc $cfg)
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mdd-rollbackto.sh
# -> memory: journal_mode memory, synchronous 0, locking_mode exclusive, temp_store 2, page_size 16384
# -> memory: call 200 failed with 275 (SQLITE_CONSTRAINT_CHECK)
# -> memory: main journal open 1, in memory 1, 66080 bytes; sub-journal open 1, nSubRec 2; ROLLBACK TO returned 0
# -> memory: hash_values rows before call 200 200, at the error 201, after ROLLBACK TO 200
# -> memory: after COMMIT hashes 511, hash_values 511, values no hash points to 0, integrity_check ok, t.db-journal exists: no
# -> off: journal_mode off, synchronous 0, locking_mode exclusive, temp_store 2, page_size 16384
# -> off: call 200 failed with 275 (SQLITE_CONSTRAINT_CHECK)
# -> off: main journal open 0, in memory 0, 0 bytes; sub-journal open 0, nSubRec 621; ROLLBACK TO returned 0
# -> off: hash_values rows before call 200 200, at the error 201, after ROLLBACK TO 201
# -> off: after COMMIT hashes 511, hash_values 512, values no hash points to 1, integrity_check ok, t.db-journal exists: no
```

</details>

- **`MEMORY` huỷ đúng lời gọi lỗi.** Main journal nằm trong RAM, dài $512 + 4 \cdot 16392 = 66080$ byte: header cùng 4 record của các page đã có lúc `BEGIN`. Mọi page khác được thêm trong transaction. Sub-journal có 2 record, của hai page đã có lúc savepoint mở mà lời gọi 200 sửa. Ở `MEMORY`, sub-journal cũng luôn nằm trong RAM ([`pager.c` dòng 4573-4574](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4573-L4574)). `ROLLBACK TO` đưa `hash_values` về 200 row. Sau `COMMIT`, hai bảng có 511 row, và không row `hash_values` nào thừa.
- **`OFF` giữ lại row của lời gọi lỗi.** `ROLLBACK TO` trả 0 nhưng `hash_values` vẫn 201 row. Sau `COMMIT`, `hash_values` có 512 row, `hashes` có 511, và một row `hash_values` không digest nào trỏ tới. `integrity_check` vẫn báo `ok`: file nhất quán về cấu trúc, chỉ có row của lời gọi lỗi không bị huỷ. `nSubRec 621` là bộ đếm record mà `OFF` không ghi. `subjournalPage()` vẫn tăng nó ([`pager.c` dòng 4621-4625](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4621-L4625)), còn `RELEASE` chỉ đặt lại nó khi sub-journal đang mở ([dòng 7081](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7081)), nên nó cộng dồn qua cả transaction.

Cái giá của `MEMORY` là journal mất cùng process. Scan bị ngắt giữa transaction có thể để lại file hỏng ([journal.md mục 5.3](journal/journal.md#53-crash-giữa-transaction)). MDD xử lý ở hai chỗ. Khi scan mới bắt đầu, hash cache mà scan trước để lại bị xoá ([`database.cpp` dòng 3839-3842](../storage/code/mdd/database.cpp#L3839-L3842)). Khi mở file thất bại, file bị bỏ và tạo lại từ đầu ([dòng 3790-3808](../storage/code/mdd/database.cpp#L3790-L3808)). `synchronous=OFF` bỏ lần sync database duy nhất mà `MEMORY` còn lại ở mỗi commit (mục 3.1). Lần sync đó chỉ có ích khi mất điện, mà sau crash file này bị bỏ. `locking_mode=EXCLUSIVE` giữ lock suốt đời connection, vì chỉ một connection dùng file ([dòng 3845-3847](../storage/code/mdd/database.cpp#L3845-L3847)).

File của scan không phải file mà reader tra cứu. Khi scan xong, `AtomicMergeFromFile()` chép database tra cứu hiện có ra một file `.tmp`, rồi mở file đó với `journal_mode=DELETE` và `synchronous=NORMAL`. Nó gộp các row của scan vào file `.tmp` trong một transaction, rồi `rename()` file đó đè lên database tra cứu ([`database.cpp` dòng 4327-4507](../storage/code/mdd/database.cpp#L4327-L4507)). Comment ở [`database.h` dòng 560-564](../storage/code/mdd/database.h#L560-L564) nêu lý do chọn `DELETE`. Đóng xong, file ở mode này không có `-wal` hay `-shm` đi kèm. Reader tra cứu là hàm `HashDbLookup` trong process `mdproxy` của MDD ([`database.h` dòng 563](../storage/code/mdd/database.h#L563), [dòng 571](../storage/code/mdd/database.h#L571)). Nhờ vậy `mdproxy` mở file với `OPEN_READONLY` mà không phải tạo `-shm`. [mmap.md mục 11.1](../../../memory/mmap/mmap.md#111-journal-mode-của-hash-list) chạy các ca reader chỉ đọc gặp database ở WAL mode. Trên POSIX, `rename()` trong cùng filesystem là atomic. Reader đang mở file giữ inode cũ và thấy bản cũ, reader mở sau thấy bản mới ([dòng 566-569](../storage/code/mdd/database.h#L566-L569)).

## 6. Sai lầm thường gặp

- **Commit từng row với cấu hình mặc định.** `DELETE` + `FULL` sync 4 lần mỗi commit, khoảng 3.7 ms trên máy đo, dù transaction chỉ có một row (mục 3.2). Gom row vào transaction chia số sync đó cho mọi row trong nó (mục 4).
- **Coi `WAL` + `NORMAL` là bền khi mất điện.** Crash ứng dụng không làm mất transaction đã commit ở mức `synchronous` nào (mục 3.4). OS crash thì khác: ở `WAL` + `NORMAL`, commit không sync, và lab ở mục 3.4 mất cả 200 commit khi OS crash ngay sau commit cuối.
- **Coi `DELETE` + `FULL` là bền cho commit cuối.** Commit đã sync file database, nhưng lệnh `unlink()` xoá journal chưa được sync. Trong lab trên ext4, OS crash ngay sau commit làm journal xuất hiện lại, và lần mở sau rollback commit cuối (mục 3.4). Cần `DELETE` + `EXTRA` hay `WAL` + `FULL` (mục 3.5).
- **Báo cờ IOCAP mà thiết bị không có.** Với `SAFE_APPEND`, commit bỏ lần sync journal đầu. Với `SEQUENTIAL`, nó bỏ cả hai (mục 3.3). Hai cờ là lời hứa của VFS về thiết bị. Thiết bị không giữ được lời hứa đó thì commit bỏ sync mà không còn an toàn khi mất điện.

## 7. Tóm tắt nhanh (cheat sheet)

- **Rollback journal** là undo log: giữ bản gốc của page. **WAL** là redo log: giữ bản mới của page. Ở `synchronous` từ `NORMAL` trở lên, file database chỉ bị ghi sau khi bản cần cho khôi phục đã sync. `synchronous=OFF`, journal mode `MEMORY` và `OFF`, và VFS báo `SEQUENTIAL` bỏ điều kiện này.
- **`synchronous`** chỉ quan trọng khi OS crash hay mất điện. Crash ứng dụng không làm mất transaction đã commit ở mức nào.
- **Sync mỗi commit** một row ở `FULL`: 4 ở `DELETE`, 5 ở `TRUNCATE` và `PERSIST`, 1 ở `WAL`. `WAL` + `NORMAL` không sync lúc commit. Sync có thay đổi tốn khoảng 1.1 ms trên ZFS ở máy đo (mục 3.1, 3.2).
- **OS crash ngay sau commit** (lab ext4, mục 3.4): `WAL` + `FULL` và `DELETE` + `EXTRA` còn đủ, `DELETE` + `FULL` và `DELETE` + `NORMAL` mất commit cuối, `WAL` + `NORMAL` và `DELETE` + `OFF` mất cả 200 commit.
- **Gom row**: 256 row mỗi transaction làm mỗi row nhanh hơn khoảng 171 lần so với commit từng row trên máy đo.

## 8. Nguồn tham khảo

- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, các mục `synchronous`, `journal_mode` và `wal_autocheckpoint`. [sqlite.org](https://www.sqlite.org/pragma.html)
- SQLite, *How To Corrupt An SQLite Database File*, truy cập 2026-12-08, mục 1.2 về sao lưu khi có transaction đang chạy. [sqlite.org](https://www.sqlite.org/howtocorrupt.html)
- SQLite, *File Locking And Concurrency In SQLite Version 3*, truy cập 2026-12-08, mục 3.0 về các mức lock và PENDING. [sqlite.org](https://www.sqlite.org/lockingv3.html)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c): mức `synchronous` thành cờ của pager, các điểm sync lúc commit và lúc kết thúc journal, ảnh hưởng của đặc tính thiết bị, spill, savepoint và sub-journal.
  - [`wal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c) và [`wal.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.h): cờ sync của WAL lúc commit, lúc checkpoint và lúc ghi header WAL.
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c): sync thư mục khi xoá journal.
  - [`pcache.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c): chọn page để spill.
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c), [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c) và [`build.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c): statement journal, rollback theo lệnh khi có lỗi ràng buộc.
  - [`memjournal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c) và [`global.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c): ngưỡng spill của sub-journal.
  - [`sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in) và [`sqliteInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h): cờ `SQLITE_IOCAP_*`, mức `synchronous` mặc định.
- Linux kernel, *mã nguồn v6.8*, 2024: [`fs/ext4/fsync.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c), [`fs/ext4/fast_commit.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fast_commit.c), [`fs/ext4/inode.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c), [`fs/ext4/extents.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c) và [`fs/ext4/super.c`](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c) về đường đi của `fdatasync()` vào jbd2, `i_datasync_tid`, cấp phát trễ và chu kỳ commit mặc định; [`fs/jbd2/journal.c`](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c), [`fs/jbd2/transaction.c`](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c) và [`fs/jbd2/commit.c`](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c) về handle, transaction, yêu cầu commit, timer commit và bộ đếm trong `/proc/fs/jbd2`. Link trỏ tới bản v6.8 gốc, còn VM ở mục 3.4 chạy kernel 6.8.0-147 của Ubuntu.
- OpenZFS, *zfs 2.2.2*, 2023, mã nguồn tại tag `zfs-2.2.2`: [`zpl_file.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/os/linux/zfs/zpl_file.c), [`zfs_vnops.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zfs_vnops.c) và [`zil.c`](https://github.com/openzfs/zfs/blob/zfs-2.2.2/module/zfs/zil.c), đường đi của `fdatasync()` tới `zil_commit()`.
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026: submodule `mdd-drive-backend` commit `870dd727` (2026-10-19), `database/database.cpp` và `database/database.h`, phần batch, savepoint và hash cache. Bản chép nguyên văn nằm trong [`../storage/code/mdd/`](../storage/code/mdd/).
