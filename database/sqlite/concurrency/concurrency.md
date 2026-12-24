# Concurrency control (SQLite)

> Note này đọc sau [locking.md](locking/locking.md), note về năm mức lock, busy handler và lock ở WAL mode. Mục 3 dùng thêm [journal.md](../recovery/journal/journal.md) mục 2, các bước của một commit ở rollback journal. Mục 4 dùng [wal.md](../recovery/wal/wal.md) mục 2 tới 5: wal-index, read mark, checkpoint và việc ghi lại log từ đầu. Ở đây là chuyện xảy ra khi nhiều connection chạy cùng lúc: việc gì chạy song song được, reader và writer chờ nhau bao lâu ở từng journal mode, nhiều thread trong một process và mức cô lập. Mục 7 là cách MetaDefender Drive dùng SQLite cho hash cache của mỗi lần scan.
>
> Điều đáng ngạc nhiên nhất: ở `journal_mode=DELETE`, một writer commit liên tục bỏ đói reader. Ở mục 3.3, ba reader chỉ đọc được trung vị 4 câu mỗi giây, so với 189606 câu ở WAL mode với cùng writer. Một câu đọc chờ 1.43 s, qua 341 commit, và chỉ xong khi writer dừng. Busy handler không xếp hàng reader: reader chỉ thức dậy theo một lịch ngủ cố định, và gần như lần nào cũng gặp writer đang giữ PENDING hay EXCLUSIVE. Thêm nữa, 8 thread dùng chung một connection tra khoá chậm hơn 1 thread: 262 so với 329 nghìn lần tra mỗi giây (mục 5.3).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, gcc 11.4, glibc 2.35, strace 5.16 và gdb 12.1. CPU là Intel Core Ultra 7 165H với 22 CPU logic. CPU 0 tới 11 thuộc 6 P-core, mỗi core hai luồng, và CPU 0, 1, 3, 6, 8, 10 nằm trên sáu core khác nhau. CPU 12 tới 19 là E-core 3.8 GHz. Lab đo thời gian ghim mỗi process hay thread lên một core riêng bằng `taskset` hoặc `sched_setaffinity()`. Thư mục lab nằm trên ZFS (OpenZFS 2.2.2) trên NVMe. Máy dùng chung với việc khác nên không rảnh lúc đo: lab đo thời gian in tải trung bình lúc đầu và lúc cuối, và ghi trung vị, min-max của ít nhất 5 lần chạy. SQLite là 3.53.4: chương trình C biên dịch thẳng amalgamation `sqlite3.c` với `-O2 -DHAVE_FDATASYNC=1`, và nhiều chương trình `#include "sqlite3.c"` để đọc trạng thái bên trong. `sqlite3` là CLI dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Mỗi lab chạy trong một thư mục mới có sẵn `sqlite3.c`, `sqlite3.h` và `sqlite3`. Các chương trình của cùng một lab dùng chung thư mục, nên chương trình sau dùng lại `sqlite3.o` của chương trình trước. Bản build không bật `SQLITE_ENABLE_SETLK_TIMEOUT`, nên mọi lần chờ lock đều đi qua busy handler. Page dài 4096 byte.

## 1. Ý chính cần nắm

> Mỗi file database có tối đa một writer tại một thời điểm, ở cả rollback journal lẫn WAL mode. Hai mode khác nhau ở reader. Ở rollback journal, reader chặn commit, và commit chặn reader. Ở WAL mode, reader đọc snapshot của mình và không chờ writer. Giữa các connection, mọi transaction là SERIALIZABLE. Trong cùng một connection, các câu lệnh chạy chồng nhau không được cô lập với nhau.

- **Là gì**: các luật cho nhiều connection, nhiều process và nhiều thread dùng chung một file database. Mỗi file có một writer và nhiều reader (mục 2). Writer và reader chờ nhau theo luật của journal mode (mục 3, 4). Các thread dùng chung một connection chạy lần lượt qua mutex của connection (mục 5).
- **Để làm gì**: kết quả đọc giống như khi các transaction chạy lần lượt, dù chúng chạy chồng nhau (mục 6). Ứng dụng dựa vào các luật đó để chọn journal mode, cách mở connection và cách chia connection cho thread (mục 7).
- **Vì sao dễ dùng sai**: với cùng một tải, journal mode quyết định reader có đọc được hay không. Ở `DELETE`, writer ghi liên tục làm reader gần như không đọc được (mục 3.3). Ở WAL mode, một transaction đọc bị quên làm `-wal` lớn mãi (mục 4.3). Transaction thuộc về connection chứ không thuộc về thread. Vì vậy một thread có thể ghi vào transaction mà thread khác sắp `ROLLBACK` (mục 5.2).

## 2. Một writer, nhiều reader

Ở cả hai journal mode, mỗi file database chỉ có một writer. Reader thì nhiều, nhưng ở rollback journal reader và writer chặn nhau lúc commit. Bảng dưới đây tóm tắt việc gì chạy song song được. Mỗi ô có số đo ở mục ghi bên phải.

<div align="center">

| Hai việc cùng lúc | Rollback journal | WAL mode | Số đo |
|:---|:---|:---|:---|
| Hai reader | Được, mỗi bên một SHARED | Được, read lock chung trên byte `READ` của `-shm` | [locking.md mục 2.1](locking/locking.md#21-bảng-tương-thích), [8.1](locking/locking.md#81-các-byte-lock-trong--shm) |
| Reader đọc, writer sửa page trong cache | Được, RESERVED đi cùng SHARED | Được | Mục 2, 3.1, 4.1 |
| Reader đọc, writer commit | Không: commit chờ reader cũ bỏ SHARED, reader mới chờ commit xong | Được | Mục 3.1, 4.1 |
| Reader đọc, writer spill page cache giữa transaction | Không: spill cần EXCLUSIVE | Được: frame chưa commit không hiện ra với reader | [locking.md mục 5.3](locking/locking.md#53-spill-giữa-transaction), mục 6.1 |
| Hai writer | Không: một RESERVED cho cả file | Không: một lock `WRITE` cho cả database | Mục 2 |
| Checkpoint và reader | Không có checkpoint | `PASSIVE` chép tới read mark của reader. `FULL`, `RESTART`, `TRUNCATE` chờ reader | Mục 4.3, 4.4 |
| Checkpoint và writer | Không có checkpoint | `PASSIVE` được. `FULL`, `RESTART`, `TRUNCATE` giữ `WRITE` nên chặn writer | Mục 4.4 |

</div>

Chỉ có một writer vì hai lẽ. Thứ nhất, lock ghi nằm ở mức file. Rollback journal có một byte RESERVED cho cả file database ([locking.md mục 3](locking/locking.md#3-byte-lock-trên-file-database)). WAL mode có một lock `WRITE`, byte 120 của `-shm`, cho cả database ([locking.md mục 8.1](locking/locking.md#81-các-byte-lock-trong--shm)). Thứ hai, log ghi theo page. Journal giữ bản cũ của page, `-wal` giữ bản mới của page, và row không có chỗ chứa nhiều phiên bản ([storage.md mục 11](../storage/storage.md#11-so-sánh-với-dbms-khác)). Mỗi connection sửa page trong page cache của nó rồi ghi cả page. Nếu hai transaction sửa hai row trên cùng một page, bản page của bên ghi sau không có thay đổi của bên ghi trước, và ghi đè lên nó. SQLite không tìm xem hai transaction có đụng cùng page không. Nó chỉ cho một transaction ghi.

Chương trình dưới đây kiểm điều đó với hai writer sửa hai bảng khác nhau của `shop.db`. `orders` có 3000 dòng, `customers` có 300 dòng. Ba process A, B, C chạy theo thứ tự do pipe quyết định. A chạy `BEGIN IMMEDIATE; UPDATE orders ... WHERE id <= 50` rồi giữ transaction. B chạy `UPDATE customers SET tier = 'gold' WHERE id = 7` ở autocommit. C chạy `SELECT count(*) FROM customers`. Ở mỗi mode, `DELETE` rồi WAL, chương trình in tập page của từng bảng qua virtual table `dbstat`, rồi chạy ba thí nghiệm. Output gọi chúng là `step 2+4`, `step 3` và `step 5`. Ở `step 2+4`, trong lúc A giữ transaction, B với busy timeout 0 và C mỗi bên thử đúng một lần. Chương trình in mã trả về, mức lock, `/proc/locks` và mọi lời gọi lock của A, B, C ở tầng VFS kèm lời gọi `fcntl()` bên trong. Ở `step 3`, A giữ transaction 200 ms rồi `COMMIT`, B có busy timeout 2000 ms. `step 5` cho A rồi B chạy riêng, và in các page mỗi transaction ghi vào journal hay `-wal`. Mỗi thí nghiệm chạy 5 lần cho mỗi mode.

<details>
<summary>Code</summary>

```c
/* writers.c: two writers that change different tables of one SQLite file
 * still run one after the other, in journal_mode=DELETE and in WAL, while a
 * reader is not blocked (SQLite 3.53.4).
 *
 * shop.db (page size 4096) holds orders (3000 rows) and customers (300
 * rows); dbstat shows that the two tables live on disjoint pages. Three
 * processes, ordered by pipes:
 *   A: BEGIN IMMEDIATE; UPDATE orders ... WHERE id <= 50; ... COMMIT
 *   B: UPDATE customers SET tier = 'gold' WHERE id = 7   (autocommit)
 *   C: SELECT count(*) FROM customers                    (busy timeout 0)
 * step 2+4: while A holds its transaction, B (busy timeout 0) and C try
 *   once. Prints result codes, SQLITE_FCNTL_LOCKSTATE, /proc/locks, and
 *   every VFS lock call of A, B, C with the fcntl() calls made inside it.
 * step 3: A holds HOLD_MS after BEGIN IMMEDIATE (CLOCK_MONOTONIC), then
 *   COMMITs; B has busy timeout 2000 ms. Prints when B asked for the write
 *   lock, the sleeps of the busy handler (counted by wrapping xSleep) and
 *   how long B waited.
 * step 5: A's and B's transactions run alone, one after the other. Prints
 *   the pages each one logged: rollback journal records and database file
 *   writes (DELETE), WAL frame headers (WAL).
 * Recording: a VFS shim wraps xLock, xUnlock, xCheckReservedLock, xShmLock,
 * xShmMap, xWrite, xDelete and xSleep; the "fcntl" system call of the unix
 * VFS is replaced through xSetSystemCall to record byte-range locks.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_ENABLE_DBSTAT_VTAB -c sqlite3.c
 *   gcc -O2 -Wall writers.c sqlite3.o -lpthread -lm -o writers
 *   taskset -c 0,1,3,6 ./writers
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sqlite3.h"

#define RUNS 5
#define DB "shop.db"
#define PAGE 4096
#define HOLD_MS 200
#define WAIT_MS 2000
#define P_BYTE 0x40000000L  /* PENDING_BYTE */
#define R_BYTE (P_BYTE + 1) /* RESERVED_BYTE */
#define S_FIRST (P_BYTE + 2) /* SHARED_FIRST */
#define S_SIZE 510L         /* SHARED_SIZE */
#define SHM_BASE 120        /* first lock byte of -shm (UNIX_SHM_BASE) */

static const char *sql_a =
    "UPDATE orders SET status = 'shipped' WHERE id <= 50";
static const char *sql_b = "UPDATE customers SET tier = 'gold' WHERE id = 7";
static const char *sql_c = "SELECT count(*) FROM customers";

/* busy handler schedule copied from sqliteDefaultBusyCallback() (main.c) */
static const int totals[] = {0, 1, 3, 8, 18, 33, 53, 78, 103, 128, 178, 228};

static int wal_mode;
static pid_t pid_a, pid_b, pid_c;
static char page_name[1024][16]; /* pgno -> table, from dbstat */

static long long now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void cat(char *buf, size_t sz, const char *fmt, ...) {
  size_t n = strlen(buf);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf + n, sz - n, fmt, ap);
  va_end(ap);
}

static unsigned be32(const unsigned char *p) {
  return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static const char *pg(unsigned pgno) {
  static char buf[8][32];
  static int k;
  k = (k + 1) % 8;
  const char *name = "?";
  if (pgno < 1024 && page_name[pgno][0]) name = page_name[pgno];
  snprintf(buf[k], sizeof buf[k], "%u (%s)", pgno, name);
  return buf[k];
}

static const char *role_of(pid_t pid) {
  if (pid == pid_a) return "A";
  if (pid == pid_b) return "B";
  if (pid == pid_c) return "C";
  return "?";
}

/* ---------- what one process records ---------- */

static int rec_on;           /* record lock calls into rec_buf */
static char rec_buf[2048];
static int in_call;          /* inside a wrapped VFS call */
static char sub_buf[256];    /* fcntl() calls made inside that VFS call */
static int log_on;           /* record logged pages */
static char log_jrnl[256], log_db[256], log_wal[256];
static unsigned counter_new;
static int n_att;            /* write-lock attempts and their times */
static long long att_ns[32], grant_ns;
static int n_sleep, sleep_us[32];

/* ---------- fcntl() recorder ---------- */

static sqlite3_syscall_ptr real_fcntl;

static char file_kind(int fd) {
  char link[64], path[512];
  snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, path, sizeof path - 1);
  if (n < 0) return 'o';
  path[n] = 0;
  if (n > 4 && strcmp(path + n - 4, "-shm") == 0) return 's';
  if (n > 8 && strcmp(path + n - 8, "/" DB) == 0) return 'd';
  return 'o';
}

static const char *range_name(char kind, long start, long len) {
  static char buf[48];
  if (kind == 's' && len == 1) {
    snprintf(buf, sizeof buf, "shm %ld", start);
    return buf;
  }
  if (kind == 's') {
    snprintf(buf, sizeof buf, "shm %ld-%ld", start, start + len - 1);
    return buf;
  }
  if (start == P_BYTE && len == 1) return "P";
  if (start == R_BYTE && len == 1) return "R";
  if (start == S_FIRST && len == S_SIZE) return "S";
  if (start == 0 && len == 0) return "whole file";
  snprintf(buf, sizeof buf, "%ld+%ld", start, len);
  return buf;
}

static const char *type_name(int type) {
  if (type == F_RDLCK) return "RD";
  if (type == F_WRLCK) return "WR";
  return "UN";
}

/* Every osFcntl() call in os_unix.c passes one extra argument (a struct
 * flock pointer, or an int for F_GETFD/F_SETFD); on x86-64 both travel in
 * one register, so reading it as a pointer passes it on unchanged. */
static int rec_fcntl(int fd, int cmd, ...) {
  va_list ap;
  va_start(ap, cmd);
  void *arg = va_arg(ap, void *);
  va_end(ap);
  int (*f)(int, int, ...) = (int (*)(int, int, ...))real_fcntl;
  struct flock want;
  if (cmd == F_SETLK || cmd == F_GETLK) want = *(struct flock *)arg;
  int rc = f(fd, cmd, arg);
  int err = errno;
  if (!rec_on || (cmd != F_SETLK && cmd != F_GETLK)) return rc;
  char kind = file_kind(fd), tok[96];
  struct flock *got = arg;
  const char *rn = range_name(kind, want.l_start, want.l_len);
  if (cmd == F_GETLK && got->l_type == F_UNLCK) {
    snprintf(tok, sizeof tok, "GETLK %s %s: free", type_name(want.l_type), rn);
  } else if (cmd == F_GETLK) {
    snprintf(tok, sizeof tok, "GETLK %s %s: %s %s", type_name(want.l_type), rn,
             role_of(got->l_pid), type_name(got->l_type));
  } else if (rc == 0) {
    snprintf(tok, sizeof tok, "%s %s", type_name(want.l_type), rn);
  } else {
    struct flock q = want;
    f(fd, F_GETLK, &q);
    snprintf(tok, sizeof tok, "%s %s=%s (held by %s %s)",
             type_name(want.l_type), rn,
             err == EAGAIN ? "EAGAIN" : strerror(err), role_of(q.l_pid),
             type_name(q.l_type));
  }
  if (in_call) {
    cat(sub_buf, sizeof sub_buf, "%s%s", sub_buf[0] ? ", " : "", tok);
  } else {
    cat(rec_buf, sizeof rec_buf, "\n      %s", tok);
  }
  errno = err;
  return rc;
}

/* ---------- VFS shim ---------- */

struct spy_file {
  sqlite3_file base;
  char kind; /* d: main db, j: rollback journal, w: WAL, o: other */
  sqlite3_file *real;
};

static sqlite3_vfs *real_vfs;
static sqlite3_vfs spy_vfs;
static sqlite3_io_methods spy_io;

#define REAL(f) (((struct spy_file *)(f))->real)

static void call_begin(void) {
  in_call = 1;
  sub_buf[0] = 0;
}

static void call_end(const char *what, const char *result) {
  in_call = 0;
  if (!rec_on) return;
  cat(rec_buf, sizeof rec_buf, "\n      %s: %s", what, result);
  if (sub_buf[0]) cat(rec_buf, sizeof rec_buf, " [%s]", sub_buf);
}

static const char *rc_text(int rc) {
  static char buf[16];
  if (rc == SQLITE_OK) return "ok";
  if (rc == SQLITE_BUSY) return "SQLITE_BUSY";
  snprintf(buf, sizeof buf, "rc %d", rc);
  return buf;
}

static const char *lvl_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                 "EXCLUSIVE"};

static int spy_lock(sqlite3_file *f, int lvl) {
  int att = !wal_mode && lvl == SQLITE_LOCK_RESERVED;
  if (att && n_att < 32) att_ns[n_att++] = now_ns();
  call_begin();
  int rc = REAL(f)->pMethods->xLock(REAL(f), lvl);
  if (att && rc == SQLITE_OK) grant_ns = now_ns();
  char what[32];
  snprintf(what, sizeof what, "xLock %s", lvl_name[lvl]);
  call_end(what, rc_text(rc));
  return rc;
}

static int spy_unlock(sqlite3_file *f, int lvl) {
  call_begin();
  int rc = REAL(f)->pMethods->xUnlock(REAL(f), lvl);
  char what[32];
  snprintf(what, sizeof what, "xUnlock %s", lvl_name[lvl]);
  call_end(what, rc_text(rc));
  return rc;
}

static int spy_check_reserved(sqlite3_file *f, int *out) {
  call_begin();
  int rc = REAL(f)->pMethods->xCheckReservedLock(REAL(f), out);
  char res[32];
  snprintf(res, sizeof res, "reserved=%d", *out);
  call_end("xCheckReservedLock", res);
  return rc;
}

static int spy_shm_lock(sqlite3_file *f, int ofst, int n, int flags) {
  int att = wal_mode && ofst == 0 &&
            flags == (SQLITE_SHM_LOCK | SQLITE_SHM_EXCLUSIVE);
  if (att && n_att < 32) att_ns[n_att++] = now_ns();
  call_begin();
  int rc = REAL(f)->pMethods->xShmLock(REAL(f), ofst, n, flags);
  if (att && rc == SQLITE_OK) grant_ns = now_ns();
  static const char *slot[] = {"WRITE", "CKPT", "RECOVER", "READ0",
                               "READ1", "READ2", "READ3", "READ4"};
  char what[64];
  snprintf(what, sizeof what, "xShmLock %s%s%s %s %s", slot[ofst],
           n > 1 ? ".." : "", n > 1 ? slot[ofst + n - 1] : "",
           flags & SQLITE_SHM_UNLOCK ? "unlock" : "lock",
           flags & SQLITE_SHM_EXCLUSIVE ? "EXCL" : "SHARED");
  call_end(what, rc_text(rc));
  return rc;
}

static int spy_shm_map(sqlite3_file *f, int pg_no, int sz, int extend,
                       void volatile **pp) {
  call_begin();
  int rc = REAL(f)->pMethods->xShmMap(REAL(f), pg_no, sz, extend, pp);
  call_end("xShmMap", rc_text(rc));
  return rc;
}

static int spy_write(sqlite3_file *f, const void *buf, int amt,
                     sqlite3_int64 off) {
  struct spy_file *p = (struct spy_file *)f;
  const unsigned char *u = buf;
  if (log_on && p->kind == 'd') {
    cat(log_db, sizeof log_db, "%s%s", log_db[0] ? ", " : "",
        pg((unsigned)(off / PAGE) + 1));
    if (off == 0) counter_new = be32(u + 24);
  }
  if (log_on && p->kind == 'w' && amt == 24) {
    cat(log_wal, sizeof log_wal, "%sframe %lld: pgno %s%s",
        log_wal[0] ? ", " : "", (off - 32) / (24 + PAGE) + 1, pg(be32(u)),
        be32(u + 4) ? " commit" : "");
  }
  return REAL(f)->pMethods->xWrite(REAL(f), buf, amt, off);
}

static int spy_close(sqlite3_file *f) {
  return REAL(f)->pMethods->xClose(REAL(f));
}
static int spy_read(sqlite3_file *f, void *buf, int amt, sqlite3_int64 off) {
  return REAL(f)->pMethods->xRead(REAL(f), buf, amt, off);
}
static int spy_truncate(sqlite3_file *f, sqlite3_int64 size) {
  return REAL(f)->pMethods->xTruncate(REAL(f), size);
}
static int spy_sync(sqlite3_file *f, int flags) {
  return REAL(f)->pMethods->xSync(REAL(f), flags);
}
static int spy_file_size(sqlite3_file *f, sqlite3_int64 *size) {
  return REAL(f)->pMethods->xFileSize(REAL(f), size);
}
static int spy_file_control(sqlite3_file *f, int op, void *arg) {
  return REAL(f)->pMethods->xFileControl(REAL(f), op, arg);
}
static int spy_sector_size(sqlite3_file *f) {
  return REAL(f)->pMethods->xSectorSize(REAL(f));
}
static int spy_dev_chars(sqlite3_file *f) {
  return REAL(f)->pMethods->xDeviceCharacteristics(REAL(f));
}
static void spy_shm_barrier(sqlite3_file *f) {
  REAL(f)->pMethods->xShmBarrier(REAL(f));
}
static int spy_shm_unmap(sqlite3_file *f, int del) {
  return REAL(f)->pMethods->xShmUnmap(REAL(f), del);
}
static int spy_fetch(sqlite3_file *f, sqlite3_int64 off, int amt, void **pp) {
  return REAL(f)->pMethods->xFetch(REAL(f), off, amt, pp);
}
static int spy_unfetch(sqlite3_file *f, sqlite3_int64 off, void *p) {
  return REAL(f)->pMethods->xUnfetch(REAL(f), off, p);
}

static int spy_open(sqlite3_vfs *vfs, sqlite3_filename name, sqlite3_file *f,
                    int flags, int *out) {
  struct spy_file *p = (struct spy_file *)f;
  p->real = (sqlite3_file *)&p[1];
  p->kind = 'o';
  if (flags & SQLITE_OPEN_MAIN_DB) p->kind = 'd';
  if (flags & SQLITE_OPEN_MAIN_JOURNAL) p->kind = 'j';
  if (flags & SQLITE_OPEN_WAL) p->kind = 'w';
  int rc = real_vfs->xOpen(real_vfs, name, p->real, flags, out);
  f->pMethods = p->real->pMethods ? &spy_io : NULL;
  return rc;
}

/* Reads the journal file just before SQLite deletes it at COMMIT. */
static void read_journal(const char *path) {
  int fd = open(path, O_RDONLY);
  unsigned char hdr[28], rec[4];
  struct stat sb;
  if (fd < 0 || pread(fd, hdr, 28, 0) != 28 || fstat(fd, &sb)) return;
  unsigned nrec = be32(hdr + 8), sector = be32(hdr + 20);
  unsigned psize = be32(hdr + 24);
  long n = (sb.st_size - sector) / (psize + 8);
  cat(log_jrnl, sizeof log_jrnl,
      "%ld bytes, header nRec %u, sector %u, page %u; records:",
      (long)sb.st_size, nrec, sector, psize);
  for (long i = 0; i < n; i++)
    if (pread(fd, rec, 4, sector + i * (psize + 8)) == 4)
      cat(log_jrnl, sizeof log_jrnl, "%s pgno %s", i ? "," : "",
          pg(be32(rec)));
  close(fd);
}

static int spy_delete(sqlite3_vfs *vfs, const char *path, int sync_dir) {
  size_t n = strlen(path);
  if (log_on && n > 8 && strcmp(path + n - 8, "-journal") == 0)
    read_journal(path);
  return real_vfs->xDelete(real_vfs, path, sync_dir);
}

static int spy_sleep(sqlite3_vfs *vfs, int us) {
  if (n_sleep < 32) sleep_us[n_sleep++] = us;
  return real_vfs->xSleep(real_vfs, us);
}

static void install_spy(void) {
  real_vfs = sqlite3_vfs_find(0);
  spy_io = (sqlite3_io_methods){3, spy_close, spy_read, spy_write,
                                spy_truncate, spy_sync, spy_file_size,
                                spy_lock, spy_unlock, spy_check_reserved,
                                spy_file_control, spy_sector_size,
                                spy_dev_chars, spy_shm_map, spy_shm_lock,
                                spy_shm_barrier, spy_shm_unmap, spy_fetch,
                                spy_unfetch};
  spy_vfs = *real_vfs;
  spy_vfs.zName = "spy";
  spy_vfs.pNext = NULL;
  spy_vfs.szOsFile = sizeof(struct spy_file) + real_vfs->szOsFile;
  spy_vfs.xOpen = spy_open;
  spy_vfs.xDelete = spy_delete;
  spy_vfs.xSleep = spy_sleep;
  sqlite3_vfs_register(&spy_vfs, 1);
  real_fcntl = real_vfs->xGetSystemCall(real_vfs, "fcntl");
  real_vfs->xSetSystemCall(real_vfs, "fcntl", (sqlite3_syscall_ptr)rec_fcntl);
}

/* ---------- processes and pipes ---------- */

struct reply {
  int rc, ext, lvl, ac, count, n_att, n_sleep;
  long long t0, t1, t2, grant;
  long long att[32];
  int sleep_us[32];
  char msg[48];
  char text[2048];
};

struct chan {
  pid_t pid;
  int cmd_w, ack_r;
};

static void full_io(int fd, void *buf, size_t n, int wr) {
  char *p = buf;
  while (n > 0) {
    ssize_t k = wr ? write(fd, p, n) : read(fd, p, n);
    if (k <= 0) _exit(2);
    p += k;
    n -= k;
  }
}

static void send_cmd(struct chan *ch, char cmd) {
  full_io(ch->cmd_w, &cmd, 1, 1);
}

static struct reply get_reply(struct chan *ch) {
  struct reply r;
  full_io(ch->ack_r, &r, sizeof r, 0);
  return r;
}

static struct reply ask(struct chan *ch, char cmd) {
  send_cmd(ch, cmd);
  return get_reply(ch);
}

static int lock_state(sqlite3 *db) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  return lvl;
}

static void fill(struct reply *r, sqlite3 *db, int rc) {
  r->rc = rc;
  r->ext = sqlite3_extended_errcode(db);
  snprintf(r->msg, sizeof r->msg, "%s", sqlite3_errmsg(db));
  r->lvl = lock_state(db);
  r->ac = sqlite3_get_autocommit(db);
  snprintf(r->text, sizeof r->text, "%s", rec_buf);
  r->n_att = n_att;
  memcpy(r->att, att_ns, sizeof att_ns);
  r->grant = grant_ns;
  r->n_sleep = n_sleep;
  memcpy(r->sleep_us, sleep_us, sizeof sleep_us);
}

static void reset_rec(int on) {
  rec_buf[0] = log_jrnl[0] = log_db[0] = log_wal[0] = 0;
  n_att = n_sleep = 0;
  grant_ns = 0;
  rec_on = on;
}

static unsigned read_counter(void) {
  unsigned char b[4] = {0};
  int fd = open(DB, O_RDONLY);
  if (fd >= 0 && pread(fd, b, 4, 24) != 4) b[0] = b[1] = b[2] = b[3] = 0;
  if (fd >= 0) close(fd);
  return be32(b);
}

/* step 5 text: pages one transaction logged */
static void log_text(struct reply *r, unsigned before) {
  if (wal_mode) {
    snprintf(r->text, sizeof r->text, "-wal: %s; shop.db writes: %s",
             log_wal[0] ? log_wal : "none", log_db[0] ? log_db : "none");
    return;
  }
  snprintf(r->text, sizeof r->text,
           "-journal %s\n      shop.db writes: pgno %s; change counter "
           "(offset 24) %u -> %u",
           log_jrnl, log_db, before, counter_new);
}

static sqlite3 *open_db(int timeout_ms) {
  sqlite3 *db;
  if (sqlite3_open(DB, &db) != SQLITE_OK) _exit(3);
  sqlite3_busy_timeout(db, timeout_ms);
  return db;
}

static void role_a(int in, int out) {
  sqlite3 *db = open_db(0);
  long long t_lock = 0;
  for (;;) {
    char c = 'x';
    full_io(in, &c, 1, 0);
    struct reply r = {0};
    int rc = SQLITE_OK;
    reset_rec(c == 'g');
    if (c == 'g') {
      r.t0 = now_ns();
      rc = sqlite3_exec(db, "BEGIN IMMEDIATE", 0, 0, 0);
      t_lock = r.t1 = now_ns();
      if (rc == SQLITE_OK) rc = sqlite3_exec(db, sql_a, 0, 0, 0);
    }
    if (c == 'h') {
      long long due = t_lock + HOLD_MS * 1000000LL;
      struct timespec ts = {due / 1000000000LL, due % 1000000000LL};
      while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, 0) == EINTR)
        ;
      r.t1 = now_ns();
      rc = sqlite3_exec(db, "COMMIT", 0, 0, 0);
      r.t2 = now_ns();
    }
    if (c == 'p')
      rc = sqlite3_exec(db, "SELECT count(*) FROM orders", 0, 0, 0);
    if (c == 'c') rc = sqlite3_exec(db, "COMMIT", 0, 0, 0);
    unsigned before = 0;
    if (c == 'L') {
      before = read_counter();
      log_on = 1;
      rc = sqlite3_exec(db, "BEGIN IMMEDIATE", 0, 0, 0);
      if (rc == SQLITE_OK) rc = sqlite3_exec(db, sql_a, 0, 0, 0);
      if (rc == SQLITE_OK) rc = sqlite3_exec(db, "COMMIT", 0, 0, 0);
      log_on = 0;
    }
    fill(&r, db, rc);
    if (c == 'L') log_text(&r, before);
    full_io(out, &r, sizeof r, 1);
    if (c == 'x') break;
  }
  sqlite3_close(db);
  _exit(0);
}

/* B (writer of customers) and C (reader) run one prepared statement. */
static void role_stmt(const char *sql, int timeout_ms, int in, int out) {
  sqlite3 *db = open_db(timeout_ms);
  sqlite3_stmt *st = NULL;
  for (;;) {
    char c = 'x';
    full_io(in, &c, 1, 0);
    struct reply r = {0};
    int rc = SQLITE_OK;
    reset_rec(c == 't' && timeout_ms == 0);
    if (c == 'p') rc = sqlite3_prepare_v2(db, sql, -1, &st, 0);
    unsigned before = 0;
    if (c == 'L') {
      before = read_counter();
      log_on = 1;
    }
    if (c == 't' || c == 'L') {
      r.t0 = now_ns();
      rc = sqlite3_step(st);
      r.t1 = now_ns();
      if (rc == SQLITE_ROW) r.count = sqlite3_column_int(st, 0);
      rec_on = log_on = 0;
      fill(&r, db, rc);
      sqlite3_reset(st);
    } else {
      fill(&r, db, rc);
    }
    if (c == 'L') log_text(&r, before);
    full_io(out, &r, sizeof r, 1);
    if (c == 'x') break;
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  _exit(0);
}

static struct chan spawn(char role, int timeout_ms) {
  int cmd[2], ack[2];
  if (pipe(cmd) || pipe(ack)) exit(2);
  struct chan ch;
  ch.pid = fork();
  if (ch.pid == 0) {
    close(cmd[1]);
    close(ack[0]);
    if (role == 'A') role_a(cmd[0], ack[1]);
    if (role == 'B') role_stmt(sql_b, timeout_ms, cmd[0], ack[1]);
    role_stmt(sql_c, timeout_ms, cmd[0], ack[1]);
  }
  close(cmd[0]);
  close(ack[1]);
  ch.cmd_w = cmd[1];
  ch.ack_r = ack[0];
  return ch;
}

static void finish(struct chan *ch) {
  ask(ch, 'x');
  close(ch->cmd_w);
  close(ch->ack_r);
  waitpid(ch->pid, NULL, 0);
}

/* ---------- fresh database ---------- */

static void make_db(void) {
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  sqlite3 *db;
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               "PRAGMA page_size=4096;"
               "CREATE TABLE orders(id INTEGER PRIMARY KEY,"
               " customer_id INTEGER, status TEXT, amount INTEGER);"
               "CREATE TABLE customers(id INTEGER PRIMARY KEY, name TEXT,"
               " tier TEXT);"
               "BEGIN;"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
               " WHERE i<3000)"
               " INSERT INTO orders(customer_id, status, amount)"
               " SELECT 1 + i % 300, 'pending', 10 + (i * 37) % 490 FROM n;"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
               " WHERE i<300)"
               " INSERT INTO customers(name, tier)"
               " SELECT printf('customer-%03d', i), 'basic' FROM n;"
               "COMMIT;",
               0, 0, 0);
  if (wal_mode) sqlite3_exec(db, "PRAGMA journal_mode=WAL", 0, 0, 0);
  sqlite3_close(db);
}

/* page -> table map from dbstat, and the page sets of both tables */
static void map_pages(int print) {
  sqlite3 *db;
  sqlite3_stmt *st;
  memset(page_name, 0, sizeof page_name);
  sqlite3_open(DB, &db);
  sqlite3_prepare_v2(db, "SELECT name, pageno FROM dbstat ORDER BY pageno", -1,
                     &st, 0);
  while (sqlite3_step(st) == SQLITE_ROW) {
    int p = sqlite3_column_int(st, 1);
    if (p > 0 && p < 1024)
      snprintf(page_name[p], sizeof page_name[p], "%s",
               (const char *)sqlite3_column_text(st, 0));
  }
  sqlite3_finalize(st);
  if (print) {
    static const char *names[] = {"sqlite_schema", "orders", "customers"};
    for (int k = 0; k < 3; k++) {
      char line[512] = "";
      int cnt = 0;
      for (int p = 1; p < 1024; p++) {
        if (strcmp(page_name[p], names[k])) continue;
        cnt++;
        int q = p;
        while (q + 1 < 1024 && strcmp(page_name[q + 1], names[k]) == 0) q++;
        if (q > p) {
          cat(line, sizeof line, "%s%d-%d", line[0] ? ", " : "", p, q);
        } else {
          cat(line, sizeof line, "%s%d", line[0] ? ", " : "", p);
        }
        cnt += q - p;
        p = q;
      }
      printf("  %-13s %2d pages: %s\n", names[k], cnt, line);
    }
    sqlite3_prepare_v2(db,
                       "SELECT count(*) FROM dbstat o JOIN dbstat c"
                       " ON o.pageno = c.pageno"
                       " WHERE o.name = 'orders' AND c.name = 'customers'",
                       -1, &st, 0);
    sqlite3_step(st);
    printf("  pages in both orders and customers: %d\n",
           sqlite3_column_int(st, 0));
    sqlite3_finalize(st);
    sqlite3_prepare_v2(db, "PRAGMA page_count", -1, &st, 0);
    sqlite3_step(st);
    printf("  page_count %d, page size %d bytes\n", sqlite3_column_int(st, 0),
           PAGE);
    sqlite3_finalize(st);
  }
  sqlite3_close(db);
}

/* ---------- /proc/locks of shop.db and shop.db-shm ---------- */

struct plock {
  const char *role;
  char type[16];
  long start;
  char end[24];
};

static int cmp_plock(const void *x, const void *y) {
  const struct plock *a = x, *b = y;
  int c = strcmp(a->role, b->role);
  if (c) return c;
  return a->start < b->start ? -1 : a->start > b->start;
}

static void proc_locks(const char *file, char *out, size_t sz) {
  struct stat sb;
  if (stat(file, &sb)) return;
  FILE *f = fopen("/proc/locks", "r");
  char line[256];
  struct plock pl[32];
  int n = 0;
  while (f && fgets(line, sizeof line, f) && n < 32) {
    char cls[16], mode[16], type[16], end[24];
    int pid;
    unsigned maj, min;
    unsigned long ino;
    long start;
    if (strstr(line, "->")) continue;
    if (sscanf(line, "%*d: %15s %15s %15s %d %x:%x:%lu %ld %23s", cls, mode,
               type, &pid, &maj, &min, &ino, &start, end) != 9)
      continue;
    if (ino != sb.st_ino || maj != major(sb.st_dev) || min != minor(sb.st_dev))
      continue;
    pl[n].role = role_of(pid);
    snprintf(pl[n].type, sizeof pl[n].type, "%s", type);
    pl[n].start = start;
    snprintf(pl[n].end, sizeof pl[n].end, "%s", end);
    n++;
  }
  if (f) fclose(f);
  qsort(pl, n, sizeof pl[0], cmp_plock);
  cat(out, sz, "\n    /proc/locks %s:", file);
  if (n == 0) cat(out, sz, " none");
  for (int i = 0; i < n; i++)
    cat(out, sz, "%s %s %s %ld-%s", i ? ";" : "", pl[i].role, pl[i].type,
        pl[i].start, pl[i].end);
}

/* ---------- counting identical outcomes, statistics ---------- */

struct tally {
  int n;
  char key[RUNS][2400];
  int cnt[RUNS];
};

static void count(struct tally *t, const char *key) {
  for (int i = 0; i < t->n; i++)
    if (strcmp(t->key[i], key) == 0) {
      t->cnt[i]++;
      return;
    }
  snprintf(t->key[t->n], sizeof t->key[0], "%s", key);
  t->cnt[t->n++] = 1;
}

static void show(struct tally *t, const char *label) {
  for (int i = 0; i < t->n; i++)
    printf("  %s [%d/%d]: %s\n", label, t->cnt[i], RUNS, t->key[i]);
}

static int cmp_dbl(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return a < b ? -1 : a > b;
}

static void stat_line(const char *label, double *v, const char *fmt,
                      const char *unit) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp_dbl);
  char f[96];
  snprintf(f, sizeof f, "  %%s: median %s %s (min-max %s-%s %s, %d runs)\n",
           fmt, unit, fmt, fmt, unit, RUNS);
  printf(f, label, s[RUNS / 2], s[0], s[RUNS - 1]);
}

static double ms(long long ns) { return ns / 1e6; }

/* ---------- the three experiments ---------- */

static void step_busy0(void) {
  struct tally ta = {0}, tb = {0}, tc = {0}, tl = {0};
  double b_ms[RUNS], c_ms[RUNS];
  char key[2400];
  printf("step 2+4: A holds BEGIN IMMEDIATE + UPDATE orders; B (busy timeout"
         " 0) and C try once\n");
  for (int run = 0; run < RUNS; run++) {
    make_db();
    struct chan a = spawn('A', 0);
    pid_a = a.pid;
    struct chan b = spawn('B', 0);
    pid_b = b.pid;
    struct chan c = spawn('C', 0);
    pid_c = c.pid;
    ask(&a, 'p');
    ask(&b, 'p');
    ask(&c, 'p');
    struct reply ra = ask(&a, 'g');
    snprintf(key, sizeof key, "rc %d, A LOCKSTATE %d %s\n    A calls:%s",
             ra.rc, ra.lvl, lvl_name[ra.lvl], ra.text);
    count(&ta, key);
    struct reply rb = ask(&b, 't');
    snprintf(key, sizeof key,
             "rc %d, ext %d \"%s\", B LOCKSTATE %d %s\n    B calls:%s", rb.rc,
             rb.ext, rb.msg, rb.lvl, lvl_name[rb.lvl], rb.text);
    count(&tb, key);
    b_ms[run] = ms(rb.t1 - rb.t0);
    struct reply rc = ask(&c, 't');
    snprintf(key, sizeof key,
             "rc %d, count(*) %d, C LOCKSTATE %d %s\n    C calls:%s", rc.rc,
             rc.count, rc.lvl, lvl_name[rc.lvl], rc.text);
    count(&tc, key);
    c_ms[run] = ms(rc.t1 - rc.t0);
    struct reply ra2 = ask(&a, 'q');
    snprintf(key, sizeof key, "A LOCKSTATE %d %s, A autocommit %d",
             ra2.lvl, lvl_name[ra2.lvl], ra2.ac);
    proc_locks(DB, key, sizeof key);
    if (wal_mode) proc_locks(DB "-shm", key, sizeof key);
    count(&tl, key);
    ask(&a, 'c');
    finish(&c);
    finish(&b);
    finish(&a);
  }
  show(&ta, "A BEGIN IMMEDIATE + UPDATE orders");
  show(&tb, "B UPDATE customers");
  show(&tc, "C SELECT count(*) FROM customers");
  show(&tl, "after B and C, A still open");
  stat_line("B step until SQLITE_BUSY", b_ms, "%.3f", "ms");
  stat_line("C step until first row", c_ms, "%.3f", "ms");
}

static void step_wait(void) {
  double hold[RUNS], off[RUNS], wait[RUNS], grant[RUNS], nsl[RUNS], req[RUNS];
  double late[RUNS], own[RUNS];
  printf("step 3: A holds %d ms then COMMITs; B busy timeout %d ms\n", HOLD_MS,
         WAIT_MS);
  for (int run = 0; run < RUNS; run++) {
    make_db();
    struct chan a = spawn('A', 0);
    pid_a = a.pid;
    struct chan b = spawn('B', WAIT_MS);
    pid_b = b.pid;
    pid_c = -1;
    ask(&a, 'p');
    ask(&b, 'p');
    struct reply ra = ask(&a, 'g');
    send_cmd(&b, 't');
    send_cmd(&a, 'h');
    struct reply ra2 = get_reply(&a);
    struct reply rb = get_reply(&b);
    hold[run] = ms(ra2.t2 - ra.t1);
    off[run] = ms(rb.t0 - ra.t1);
    wait[run] = ms(rb.t1 - rb.t0);
    if (rb.n_att < 2 || rb.n_att > 12) {
      printf("B tried the write lock %d times, expected 2-12\n", rb.n_att);
      exit(1);
    }
    grant[run] = ms(rb.grant - rb.t0);
    late[run] = grant[run] - totals[rb.n_att - 1];
    own[run] = wait[run] - grant[run];
    nsl[run] = rb.n_sleep;
    int sum = 0;
    char sl[256] = "", at[512] = "";
    for (int i = 0; i < rb.n_sleep; i++) {
      sum += rb.sleep_us[i];
      cat(sl, sizeof sl, " %d", rb.sleep_us[i] / 1000);
    }
    req[run] = sum / 1000.0;
    for (int i = 0; i < rb.n_att; i++)
      cat(at, sizeof at, " %.1f", ms(rb.att[i] - rb.t0));
    int last = rb.n_att - 1;
    printf("  run %d: rc %d; B started %.2f ms after A's BEGIN IMMEDIATE;"
           " A's COMMIT ran %.1f-%.1f ms on B's clock\n",
           run + 1, rb.rc, off[run], ms(ra2.t1 - rb.t0), ms(ra2.t2 - rb.t0));
    printf("    B write-lock attempts at (ms):%s\n", at);
    printf("    granted at attempt %d, %.1f ms (schedule mark %d ms, %.1f ms"
           " late); previous attempt %.1f ms; B UPDATE returned at %.1f ms\n",
           rb.n_att, grant[run], totals[last], late[run],
           ms(rb.att[last - 1] - rb.t0), wait[run]);
    printf("    xSleep calls %d, requested (ms):%s, sum %d ms\n", rb.n_sleep,
           sl, sum / 1000);
    finish(&b);
    finish(&a);
  }
  stat_line("A hold (BEGIN IMMEDIATE returned -> COMMIT returned)", hold,
            "%.1f", "ms");
  stat_line("B lock granted (from B's step start)", grant, "%.1f", "ms");
  stat_line("B lock granted minus schedule mark", late, "%.1f", "ms");
  stat_line("B UPDATE returned (B's wait)", wait, "%.1f", "ms");
  stat_line("B UPDATE returned minus lock granted", own, "%.1f", "ms");
  stat_line("xSleep calls (busy handler sleeps)", nsl, "%.0f", "calls");
  stat_line("requested sleep sum", req, "%.0f", "ms");
}

static void step_log(void) {
  struct tally ta = {0}, tb = {0};
  char key[2400];
  printf("step 5: A's and B's transactions alone, pages each one logged\n");
  for (int run = 0; run < RUNS; run++) {
    make_db();
    struct chan a = spawn('A', 0);
    pid_a = a.pid;
    struct chan b = spawn('B', 0);
    pid_b = b.pid;
    pid_c = -1;
    ask(&a, 'p');
    ask(&b, 'p');
    struct reply ra = ask(&a, 'L');
    snprintf(key, sizeof key, "rc %d\n      %s", ra.rc, ra.text);
    count(&ta, key);
    struct reply rb = ask(&b, 'L');
    snprintf(key, sizeof key, "rc %d\n      %s", rb.rc, rb.text);
    count(&tb, key);
    finish(&b);
    finish(&a);
  }
  show(&ta, "A (UPDATE orders id <= 50, COMMIT)");
  show(&tb, "B (UPDATE customers id = 7, autocommit)");
}

int main(void) {
  install_spy();
  printf("SQLite %s, %d runs per step\n", sqlite3_libversion(), RUNS);
  printf("A: BEGIN IMMEDIATE; %s; ... COMMIT\nB: %s\nC: %s\n", sql_a, sql_b,
         sql_c);
  printf("shop.db lock bytes: P=%ld (PENDING), R=%ld (RESERVED),"
         " S=%ld-%ld (SHARED)\n",
         P_BYTE, R_BYTE, S_FIRST, S_FIRST + S_SIZE - 1);
  printf("shop.db-shm lock bytes: 120 WRITE, 121 CKPT, 122 RECOVER,"
         " 123-127 READ0-READ4, 128 DMS\n");
  for (wal_mode = 0; wal_mode < 2; wal_mode++) {
    printf("== journal_mode=%s ==\n", wal_mode ? "WAL" : "DELETE");
    make_db();
    map_pages(1);
    step_busy0();
    step_wait();
    step_log();
  }
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_ENABLE_DBSTAT_VTAB -c sqlite3.c
gcc -O2 -Wall writers.c sqlite3.o -lpthread -lm -o writers
cut -d" " -f1-3 /proc/loadavg
# -> 6.35 5.38 4.04
taskset -c 0,1,3,6 ./writers
# -> SQLite 3.53.4, 5 runs per step
# -> A: BEGIN IMMEDIATE; UPDATE orders SET status = 'shipped' WHERE id <= 50; ... COMMIT
# -> B: UPDATE customers SET tier = 'gold' WHERE id = 7
# -> C: SELECT count(*) FROM customers
# -> shop.db lock bytes: P=1073741824 (PENDING), R=1073741825 (RESERVED), S=1073741826-1073742335 (SHARED)
# -> shop.db-shm lock bytes: 120 WRITE, 121 CKPT, 122 RECOVER, 123-127 READ0-READ4, 128 DMS
# -> == journal_mode=DELETE ==
# ->   sqlite_schema  1 pages: 1
# ->   orders        16 pages: 2, 4-18
# ->   customers      3 pages: 3, 19-20
# ->   pages in both orders and customers: 0
# ->   page_count 20, page size 4096 bytes
# -> step 2+4: A holds BEGIN IMMEDIATE + UPDATE orders; B (busy timeout 0) and C try once
# ->   A BEGIN IMMEDIATE + UPDATE orders [5/5]: rc 0, A LOCKSTATE 2 RESERVED
# ->     A calls:
# ->       xLock SHARED: ok [RD P, RD S, UN P]
# ->       xLock RESERVED: ok [WR R]
# ->   B UPDATE customers [5/5]: rc 5, ext 5 "database is locked", B LOCKSTATE 0 NONE
# ->     B calls:
# ->       xLock SHARED: ok [RD P, RD S, UN P]
# ->       xCheckReservedLock: reserved=1 [GETLK WR R: A WR]
# ->       xLock RESERVED: SQLITE_BUSY [WR R=EAGAIN (held by A WR)]
# ->       xUnlock NONE: ok [UN whole file]
# ->   C SELECT count(*) FROM customers [5/5]: rc 100, count(*) 300, C LOCKSTATE 1 SHARED
# ->     C calls:
# ->       xLock SHARED: ok [RD P, RD S, UN P]
# ->       xCheckReservedLock: reserved=1 [GETLK WR R: A WR]
# ->   after B and C, A still open [5/5]: A LOCKSTATE 2 RESERVED, A autocommit 0
# ->     /proc/locks shop.db: A WRITE 1073741825-1073741825; A READ 1073741826-1073742335
# ->   B step until SQLITE_BUSY: median 0.054 ms (min-max 0.051-0.070 ms, 5 runs)
# ->   C step until first row: median 0.039 ms (min-max 0.025-0.059 ms, 5 runs)
# -> step 3: A holds 200 ms then COMMITs; B busy timeout 2000 ms
# ->   run 1: rc 101; B started 0.16 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 199.9-205.7 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.2 8.3 18.3 33.4 53.5 78.6 103.7 128.8 178.9 229.0
# ->     granted at attempt 12, 229.0 ms (schedule mark 228 ms, 1.0 ms late); previous attempt 178.9 ms; B UPDATE returned at 234.6 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 2: rc 101; B started 0.16 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 199.9-207.2 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.2 8.3 18.3 33.6 53.7 78.8 103.9 129.0 179.2 229.3
# ->     granted at attempt 12, 229.3 ms (schedule mark 228 ms, 1.3 ms late); previous attempt 179.2 ms; B UPDATE returned at 235.4 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 3: rc 101; B started 0.20 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 199.9-206.5 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.2 8.3 18.4 33.5 53.6 78.8 103.9 129.0 179.1 229.3
# ->     granted at attempt 12, 229.3 ms (schedule mark 228 ms, 1.3 ms late); previous attempt 179.1 ms; B UPDATE returned at 235.2 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 4: rc 101; B started 0.18 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 199.9-206.8 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.2 8.2 18.3 33.5 53.6 78.7 103.9 129.0 179.2 229.3
# ->     granted at attempt 12, 229.3 ms (schedule mark 228 ms, 1.3 ms late); previous attempt 179.2 ms; B UPDATE returned at 234.7 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 5: rc 101; B started 0.20 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 199.9-205.9 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.2 8.2 18.3 33.5 53.6 78.7 103.9 129.0 179.1 229.2
# ->     granted at attempt 12, 229.2 ms (schedule mark 228 ms, 1.2 ms late); previous attempt 179.1 ms; B UPDATE returned at 234.0 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   A hold (BEGIN IMMEDIATE returned -> COMMIT returned): median 206.7 ms (min-max 205.8-207.3 ms, 5 runs)
# ->   B lock granted (from B's step start): median 229.3 ms (min-max 229.0-229.3 ms, 5 runs)
# ->   B lock granted minus schedule mark: median 1.3 ms (min-max 1.0-1.3 ms, 5 runs)
# ->   B UPDATE returned (B's wait): median 234.7 ms (min-max 234.0-235.4 ms, 5 runs)
# ->   B UPDATE returned minus lock granted: median 5.6 ms (min-max 4.8-6.0 ms, 5 runs)
# ->   xSleep calls (busy handler sleeps): median 11 calls (min-max 11-11 calls, 5 runs)
# ->   requested sleep sum: median 228 ms (min-max 228-228 ms, 5 runs)
# -> step 5: A's and B's transactions alone, pages each one logged
# ->   A (UPDATE orders id <= 50, COMMIT) [5/5]: rc 0
# ->       -journal 8720 bytes, header nRec 2, sector 512, page 4096; records: pgno 4 (orders), pgno 1 (sqlite_schema)
# ->       shop.db writes: pgno 1 (sqlite_schema), 4 (orders); change counter (offset 24) 3 -> 4
# ->   B (UPDATE customers id = 7, autocommit) [5/5]: rc 101
# ->       -journal 8720 bytes, header nRec 2, sector 512, page 4096; records: pgno 19 (customers), pgno 1 (sqlite_schema)
# ->       shop.db writes: pgno 1 (sqlite_schema), 19 (customers); change counter (offset 24) 4 -> 5
# -> == journal_mode=WAL ==
# ->   sqlite_schema  1 pages: 1
# ->   orders        16 pages: 2, 4-18
# ->   customers      3 pages: 3, 19-20
# ->   pages in both orders and customers: 0
# ->   page_count 20, page size 4096 bytes
# -> step 2+4: A holds BEGIN IMMEDIATE + UPDATE orders; B (busy timeout 0) and C try once
# ->   A BEGIN IMMEDIATE + UPDATE orders [5/5]: rc 0, A LOCKSTATE 1 SHARED
# ->     A calls:
# ->       xShmLock READ0 lock SHARED: ok [RD shm 123]
# ->       xShmLock WRITE lock EXCL: ok [WR shm 120]
# ->   B UPDATE customers [5/5]: rc 5, ext 5 "database is locked", B LOCKSTATE 1 SHARED
# ->     B calls:
# ->       xShmLock READ0 lock SHARED: ok [RD shm 123]
# ->       xShmLock WRITE lock EXCL: SQLITE_BUSY [WR shm 120=EAGAIN (held by A WR)]
# ->       xShmLock READ0 unlock SHARED: ok [UN shm 123]
# ->   C SELECT count(*) FROM customers [5/5]: rc 100, count(*) 300, C LOCKSTATE 1 SHARED
# ->     C calls:
# ->       xShmLock READ0 lock SHARED: ok [RD shm 123]
# ->   after B and C, A still open [5/5]: A LOCKSTATE 1 SHARED, A autocommit 0
# ->     /proc/locks shop.db: A READ 1073741826-1073742335; B READ 1073741826-1073742335; C READ 1073741826-1073742335
# ->     /proc/locks shop.db-shm: A WRITE 120-120; A READ 123-123; A READ 128-128; B READ 128-128; C READ 128-128
# ->   B step until SQLITE_BUSY: median 0.044 ms (min-max 0.026-0.052 ms, 5 runs)
# ->   C step until first row: median 0.028 ms (min-max 0.023-0.049 ms, 5 runs)
# -> step 3: A holds 200 ms then COMMITs; B busy timeout 2000 ms
# ->   run 1: rc 101; B started 0.04 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 200.1-205.5 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.1 8.2 18.3 33.3 53.4 78.5 103.5 128.6 178.6 228.8
# ->     granted at attempt 12, 228.8 ms (schedule mark 228 ms, 0.8 ms late); previous attempt 178.6 ms; B UPDATE returned at 231.0 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 2: rc 101; B started 0.05 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 200.0-203.2 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.1 8.2 18.3 33.3 53.4 78.5 103.6 128.7 178.8 229.0
# ->     granted at attempt 12, 229.0 ms (schedule mark 228 ms, 1.0 ms late); previous attempt 178.8 ms; B UPDATE returned at 231.2 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 3: rc 101; B started 0.04 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 200.0-205.0 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.1 8.2 18.2 33.3 53.3 78.4 103.5 128.5 178.6 228.7
# ->     granted at attempt 12, 228.7 ms (schedule mark 228 ms, 0.7 ms late); previous attempt 178.6 ms; B UPDATE returned at 230.6 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 4: rc 101; B started 0.04 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 200.0-205.0 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.1 8.2 18.2 33.3 53.4 78.4 103.5 128.6 178.6 228.7
# ->     granted at attempt 12, 228.7 ms (schedule mark 228 ms, 0.7 ms late); previous attempt 178.6 ms; B UPDATE returned at 231.0 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   run 5: rc 101; B started 0.05 ms after A's BEGIN IMMEDIATE; A's COMMIT ran 200.0-204.6 ms on B's clock
# ->     B write-lock attempts at (ms): 0.0 1.1 3.1 8.2 18.2 33.3 53.4 78.5 103.6 128.6 178.7 228.8
# ->     granted at attempt 12, 228.8 ms (schedule mark 228 ms, 0.8 ms late); previous attempt 178.7 ms; B UPDATE returned at 231.0 ms
# ->     xSleep calls 11, requested (ms): 1 2 5 10 15 20 25 25 25 50 50, sum 228 ms
# ->   A hold (BEGIN IMMEDIATE returned -> COMMIT returned): median 205.0 ms (min-max 203.3-205.5 ms, 5 runs)
# ->   B lock granted (from B's step start): median 228.8 ms (min-max 228.7-229.0 ms, 5 runs)
# ->   B lock granted minus schedule mark: median 0.8 ms (min-max 0.7-1.0 ms, 5 runs)
# ->   B UPDATE returned (B's wait): median 231.0 ms (min-max 230.6-231.2 ms, 5 runs)
# ->   B UPDATE returned minus lock granted: median 2.2 ms (min-max 1.8-2.3 ms, 5 runs)
# ->   xSleep calls (busy handler sleeps): median 11 calls (min-max 11-11 calls, 5 runs)
# ->   requested sleep sum: median 228 ms (min-max 228-228 ms, 5 runs)
# -> step 5: A's and B's transactions alone, pages each one logged
# ->   A (UPDATE orders id <= 50, COMMIT) [5/5]: rc 0
# ->       -wal: frame 1: pgno 4 (orders) commit; shop.db writes: none
# ->   B (UPDATE customers id = 7, autocommit) [5/5]: rc 101
# ->       -wal: frame 2: pgno 19 (customers) commit; shop.db writes: none
cut -d" " -f1-3 /proc/loadavg
# -> 6.35 5.38 4.04
echo $((512 + 2 * (4 + 4096 + 4)))
# -> 8720
echo $(( (22 + 8) * 4 )) $(( (22 + 8) * 4 + 8 ))
# -> 120 128
```

</details>

Trong Output, `RD`, `WR`, `UN` là read lock, write lock và unlock của `fcntl(F_SETLK)`. `P`, `R`, `S` là byte PENDING, byte RESERVED và dải SHARED của `shop.db`, còn `shm N` là byte N của `shop.db-shm`.

- **Không page chung.** `dbstat` xếp `orders` vào page 2 và 4 tới 18, `customers` vào page 3, 19 và 20. Câu `JOIN` trên `dbstat` đếm 0 page chung, nên A và B không đụng nhau ở page dữ liệu nào.
- **`DELETE`: B bị từ chối ở byte RESERVED.** A giữ RESERVED bằng `WR R`. B lấy được SHARED, vì read lock của B trên dải S không xung đột với read lock của A. Dòng `xCheckReservedLock` là bước kiểm hot journal: B thấy `shop.db-journal` của A, hỏi kernel có ai giữ RESERVED không, và thấy A đang giữ ([locking.md mục 5.2](locking/locking.md#52-kiểm-hot-journal-sau-mỗi-lần-lấy-shared)). Sau đó `WR R` của B nhận `EAGAIN`, và SQLite đổi nó thành `SQLITE_BUSY` ([`os_unix.c` dòng 1024-1038](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1024-L1038)). B có busy timeout 0 nên không thử lại, bỏ mọi lock và về `LOCKSTATE 0` ([`pager.c` dòng 1876-1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1876-L1902)). B nhận `SQLITE_BUSY` sau trung vị 0.054 ms (min-max 0.051-0.070 ms).
- **WAL: B bị từ chối ở byte 120 của `-shm`.** A ở `LOCKSTATE 1 SHARED`, không phải RESERVED, và giữ `WR shm 120`. Ở WAL mode, writer không xin RESERVED trên file database mà xin lock `WRITE`. Comment trong `sqlite3WalBeginWriteTransaction()` ghi *"Only one writer allowed at a time. Get the write lock. Return SQLITE_BUSY if unable."* ([`wal.c` dòng 3721-3728](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3721-L3728)). B nhận `SQLITE_BUSY` sau trung vị 0.044 ms (min-max 0.026-0.052 ms). B vẫn ở `LOCKSTATE 1 SHARED`, vì ở WAL mode connection giữ SHARED trên file database tới khi đóng ([locking.md mục 8.2](locking/locking.md#82-lock-trên-file-database)).
- **C đọc được ở cả hai mode.** C nhận `SQLITE_ROW` và `count(*) 300` ngay lần đầu, dù busy timeout là 0. Ở `DELETE`, C cần `RD P` và `RD S`, còn A giữ `WR R`: các vùng byte khác nhau. Ở WAL mode, C chỉ cần read lock trên `READ0`, và A cũng chỉ giữ read lock trên byte đó.
- **B chờ theo lịch của busy handler.** Ở `step 3`, B xin write lock ở 0.0, 1.1, 3.2, 8.3, ..., 178.9 và 229.0 ms. Đó là các mốc 0, 1, 3, 8, ..., 178, 228 ms của busy handler của `sqlite3_busy_timeout()` ([`main.c` dòng 1737-1759](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1737-L1759), [locking.md mục 6.3](locking/locking.md#63-busy-handler-của-sqlite3_busy_timeout)). A giữ lock trung vị 206.7 ms ở `DELETE` (min-max 205.8-207.3 ms) và 205.0 ms ở WAL (203.3-205.5 ms). Lần thử thứ 11 ở mốc 178 ms còn trước `COMMIT` của A, nên B chỉ lấy được lock ở lần thứ 12. Đó là trung vị 229.3 ms ở `DELETE` (229.0-229.3 ms) và 228.8 ms ở WAL (228.7-229.0 ms). Hiệu hai trung vị cho thấy B chờ lâu hơn thời gian A giữ lock 22.6 ms ở `DELETE` (229.3 trừ 206.7) và 23.8 ms ở WAL (228.8 trừ 205.0), vì B chỉ thức dậy ở các mốc đó. Lock tới trễ hơn mốc 228 ms một khoảng trung vị 1.3 ms ở `DELETE` và 0.8 ms ở WAL. Suy luận, lab này không tách: đó là phần ngủ dư của 11 lần ngủ cộng thời gian mỗi lần thử, và mục 3.1 đo riêng phần ngủ dư.
- **Commit của B.** `UPDATE` của B trả về sau trung vị 234.7 ms ở `DELETE` (234.0-235.4 ms) và 231.0 ms ở WAL (230.6-231.2 ms). Trừ lúc lấy lock, phần còn lại là commit của chính B: 5.6 ms (4.8-6.0 ms) và 2.2 ms (1.8-2.3 ms). Commit ở `DELETE` sync journal, file database và thư mục, còn ở WAL chỉ sync `-wal` (mục 3.1, 4.2).
- **Page ghi vào log.** Ở `DELETE`, journal của A dài 8720 byte: header một sector 512 byte và hai bản ghi 4 + 4096 + 4 byte ([journal.md mục 2.1](../recovery/journal/journal.md#21-cấu-trúc-file-journal)). Hai bản ghi là page 4 của `orders` rồi page 1. Transaction của B ghi page 19 của `customers` rồi cũng page 1. Page 1 có mặt vì mỗi commit ở rollback journal tăng file change counter, bộ đếm số lần file đổi, ở offset 24 của page 1 ([`pager.c` dòng 6389-6409](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6389-L6409)): giá trị đi từ 3 lên 4 rồi lên 5. Vậy ở `DELETE`, hai transaction "sửa hai bảng khác nhau" vẫn cùng ghi page 1.
- **Ở WAL, page rời nhau mà vẫn chờ.** A ghi đúng một frame (page 4), B ghi đúng một frame (page 19), và không frame nào là page 1. Nhánh WAL của commit không tăng file change counter ([`pager.c` dòng 6546-6563](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6546-L6563)). Hai tập page rời nhau, vậy mà B vẫn chờ tới 228.8 ms để lấy lock `WRITE`.
- **Hai lệnh `echo` cuối Output** tính lại 8720 byte của journal, và byte 120, 128 của lock `WRITE` và DMS trong `-shm` ([locking.md mục 8.1](locking/locking.md#81-các-byte-lock-trong--shm)).

> Hai writer sửa hai bảng khác nhau vẫn chạy lần lượt, ở cả hai mode. Muốn ghi song song thì chia dữ liệu ra nhiều file database, mỗi file một writer.

Nhánh thử nghiệm `begin-concurrent` của SQLite cho nhiều transaction ghi chạy cùng lúc ở WAL mode. Lock được hoãn tới `COMMIT`, và `COMMIT` kiểm xem các page transaction đã đọc có bị transaction khác sửa không. Nếu có, nó trả `SQLITE_BUSY_SNAPSHOT`. Các `COMMIT` vẫn chạy lần lượt ([begin_concurrent.md](https://sqlite.org/src/doc/4d70c58142d87645/doc/begin_concurrent.md)). Bản phát hành 3.53.4 không có cú pháp này: `BEGIN` chỉ nhận `DEFERRED`, `IMMEDIATE` và `EXCLUSIVE` ([`parse.y` dòng 185-189](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/parse.y#L185-L189)).

## 3. Reader và writer ở rollback journal mode

Ở rollback journal, writer chặn reader mới từ lúc lên PENDING ở đầu commit tới lúc commit xong và bỏ EXCLUSIVE. Trước đó, khi writer giữ RESERVED và sửa page trong page cache của nó, reader vẫn đọc bản đã commit trong file. Lúc commit, writer phải lên EXCLUSIVE, và EXCLUSIVE chỉ có khi không còn reader nào giữ SHARED. Các mức lock và bước chuyển giữa chúng nằm ở [locking.md mục 2](locking/locking.md#2-năm-mức-lock). Mục này đo chúng theo thời gian, khi có nhiều bên chạy cùng lúc.

### 3.1. Dòng thời gian của một commit

Chương trình dưới đây dựng ba process trên `shop.db` có 2000 dòng `orders`. Reader R đang ở trong một transaction đọc. Writer W sửa 100 dòng rồi `COMMIT`, với busy timeout 2000 ms. Reader N bắt đầu `SELECT` ngay khi W đã lên PENDING. R giữ transaction tới 300 ms sau lúc W lên PENDING, rồi mới `COMMIT`. Thứ tự giữa ba process do pipe quyết định, `sleep` chỉ dùng cho khoảng 300 ms là đầu vào. Một VFS shim bọc `xLock`, `xUnlock`, `xSync`, `xSleep` và đọc mức lock sau mỗi lời gọi lock. Hàm `fdatasync()` cũng được thay để ghi lại từng lần sync. Chương trình in dòng thời gian của lần chạy đầu, giá trị mỗi bên đọc được ở cả 5 lần, và trung vị, min-max của các khoảng thời gian.

<details>
<summary>Code</summary>

```c
/* timeline.c: the timeline of one rollback-journal COMMIT while readers are
 * around (SQLite 3.53.4, journal_mode=DELETE, synchronous=FULL, 4096-byte
 * pages).
 *
 * Three processes share shop.db; the parent drives them through pipes:
 *   R  BEGIN; SELECT sum(amount): an open read transaction (SHARED).
 *   W  BEGIN; UPDATE ... WHERE id <= 100 (RESERVED). R reads again.
 *   W  COMMIT, busy timeout 2000 ms: gets PENDING, is refused EXCLUSIVE and
 *      sleeps. W's first sleep is the signal for the parent to start
 *   N  SELECT count(*), sum(amount), busy timeout 2000 ms: refused SHARED.
 *      N's first sleep is the signal for R to run one more SELECT in its old
 *      transaction, hold it until HOLD_MS after W got PENDING, then COMMIT.
 * A VFS shim over the unix VFS records every xLock/xUnlock on shop.db (with
 * SQLITE_FCNTL_LOCKSTATE read right after), xSync, xSleep, xOpen and xDelete
 * of the journal; fdatasync() is replaced to record every sync system call,
 * including the one on the directory. Times are CLOCK_MONOTONIC ms since the
 * run's t0. The program prints run 1's merged timeline and statistics of
 * RUNS runs, each on a fresh shop.db with fresh processes.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall timeline.c sqlite3.o -lpthread -lm -o timeline
 *   taskset -c 0,1,3,6 ./timeline
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sqlite3.h"

#define RUNS 5
#define DB "shop.db"
#define ROWS 2000
#define HOLD_MS 300.0
#define MAX_EV 256

enum { W, R, N, ROLES };
static const char *role_name[] = {"W", "R", "N"};
static const char *lvl_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                 "EXCLUSIVE"};
enum { EV_SQL, EV_DONE, EV_LOCK, EV_UNLOCK, EV_SLEEP, EV_XSYNC, EV_FSYNC,
       EV_FILE };
enum { Q_BEGIN, Q_SUM, Q_UPDATE, Q_COMMIT, Q_COUNT };
static const char *q_sql[] = {
    "BEGIN", "SELECT sum(amount) FROM orders",
    "UPDATE orders SET amount = amount + 1 WHERE id <= 100", "COMMIT",
    "SELECT count(*), sum(amount) FROM orders"};

struct ev {
  double t, t2; /* ms since t0: start and end */
  int role, type, arg, rc, state;
  char text[72];
};
struct ev_log {
  int n;
  struct ev ev[MAX_EV];
};

static struct ev_log *logs; /* shared mapping, one log per role */
static int my_role = -1;
static struct timespec t0;
static int sig_fd = -1, sig_sent;
static double t_first_busy = -1;

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (ts.tv_sec - t0.tv_sec) * 1e3 + (ts.tv_nsec - t0.tv_nsec) / 1e6;
}

static void add_ev(int type, double t, double t2, int arg, int rc, int state,
                   const char *fmt, ...) {
  if (my_role < 0) return;
  struct ev_log *lg = &logs[my_role];
  if (lg->n >= MAX_EV) return;
  struct ev *e = &lg->ev[lg->n++];
  e->role = my_role;
  e->t = t, e->t2 = t2, e->type = type, e->arg = arg, e->rc = rc;
  e->state = state;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(e->text, sizeof e->text, fmt, ap);
  va_end(ap);
}

/* ---- message on the pipes between parent and children ---- */
enum { M_SIG = 1, M_ACK };
struct msg {
  int kind, rc, state;
  double t;
  long long v1, v2;
};
struct cmd {
  int op;
  double until; /* ms since t0 */
};

static void put(int fd, const void *p, size_t n) {
  if (write(fd, p, n) != (ssize_t)n) _exit(2);
}
static void get(int fd, void *p, size_t n) {
  if (read(fd, p, n) != (ssize_t)n) _exit(3);
}

/* ---- VFS shim over the unix VFS ---- */
static sqlite3_vfs *unix_vfs;
static sqlite3_vfs shim_vfs;
static const sqlite3_io_methods *db_io, *jr_io; /* unix methods */
static sqlite3_io_methods db_shim, jr_shim;
static sqlite3_file *db_file;

static const char *base_name(const char *p) {
  const char *s = strrchr(p, '/');
  return s ? s + 1 : p;
}

static int lock_state(sqlite3_file *f) {
  int st = -1;
  db_io->xFileControl(f, SQLITE_FCNTL_LOCKSTATE, &st);
  return st;
}

static int shim_lock(sqlite3_file *f, int lvl) {
  double t = now_ms();
  int rc = db_io->xLock(f, lvl);
  double t2 = now_ms();
  int st = lock_state(f);
  add_ev(EV_LOCK, t2, t, lvl, rc, st, "xLock(%s) %s, LOCKSTATE %d %s",
         lvl_name[lvl], rc ? "BUSY" : "ok", st, lvl_name[st]);
  if (rc && t_first_busy < 0) t_first_busy = t2;
  return rc;
}

static int shim_unlock(sqlite3_file *f, int lvl) {
  int rc = db_io->xUnlock(f, lvl);
  double t2 = now_ms();
  int st = lock_state(f);
  add_ev(EV_UNLOCK, t2, t2, lvl, rc, st, "xUnlock(%s), LOCKSTATE %d %s",
         lvl_name[lvl], st, lvl_name[st]);
  return rc;
}

static int shim_sync(sqlite3_file *f, int flags) {
  double t = now_ms();
  int rc = (f == db_file ? db_io : jr_io)->xSync(f, flags);
  double t2 = now_ms();
  add_ev(EV_XSYNC, t, t2, 0, rc, 0, "xSync(%s) %.2f ms",
         f == db_file ? DB : DB "-journal", t2 - t);
  return rc;
}

/* sqlite3.o calls fdatasync() directly; this definition takes its place */
int fdatasync(int fd) {
  struct stat sb;
  char path[256] = "?", link[64];
  double t = now_ms();
  int rc = syscall(SYS_fdatasync, fd);
  double t2 = now_ms();
  snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, path, sizeof path - 1);
  path[n > 0 ? n : 1] = 0;
  fstat(fd, &sb);
  add_ev(EV_FSYNC, t, t2, 0, rc, 0, "  fdatasync(%s) %.2f ms",
         S_ISDIR(sb.st_mode) ? "directory" : base_name(path), t2 - t);
  return rc;
}

static int shim_open(sqlite3_vfs *vfs, sqlite3_filename name, sqlite3_file *f,
                     int flags, int *out) {
  int rc = unix_vfs->xOpen(unix_vfs, name, f, flags, out);
  if (rc != SQLITE_OK || f->pMethods == 0) return rc;
  if (flags & SQLITE_OPEN_MAIN_DB) {
    db_io = f->pMethods, db_shim = *db_io, db_file = f;
    db_shim.xLock = shim_lock;
    db_shim.xUnlock = shim_unlock;
    db_shim.xSync = shim_sync;
    f->pMethods = &db_shim;
  }
  if (flags & SQLITE_OPEN_MAIN_JOURNAL) {
    jr_io = f->pMethods, jr_shim = *jr_io;
    jr_shim.xSync = shim_sync;
    f->pMethods = &jr_shim;
  }
  if (flags & SQLITE_OPEN_MAIN_JOURNAL) {
    double t = now_ms();
    add_ev(EV_FILE, t, t, 0, 0, 0, "xOpen(%s)", base_name(name));
  }
  return rc;
}

static int shim_delete(sqlite3_vfs *vfs, const char *name, int dir_sync) {
  double t = now_ms();
  int rc = unix_vfs->xDelete(unix_vfs, name, dir_sync);
  add_ev(EV_FILE, t, now_ms(), 0, rc, 0, "xDelete(%s)", base_name(name));
  return rc;
}

static int shim_sleep(sqlite3_vfs *vfs, int us) {
  double t = now_ms();
  if (sig_fd >= 0 && !sig_sent) {
    struct msg m = {M_SIG, 0, 0, t_first_busy, 0, 0};
    put(sig_fd, &m, sizeof m);
    sig_sent = 1;
  }
  int rc = unix_vfs->xSleep(unix_vfs, us);
  double t2 = now_ms();
  add_ev(EV_SLEEP, t, t2, us, 0, 0, "xSleep(%d ms) woke after %.2f ms",
         us / 1000, t2 - t);
  return rc;
}

static void shim_register(void) {
  unix_vfs = sqlite3_vfs_find("unix");
  shim_vfs = *unix_vfs;
  shim_vfs.zName = "shim";
  shim_vfs.pNext = 0;
  shim_vfs.xOpen = shim_open;
  shim_vfs.xDelete = shim_delete;
  shim_vfs.xSleep = shim_sleep;
  sqlite3_vfs_register(&shim_vfs, 1);
}

/* ---- SQL in the children ---- */
static int db_lock_state(sqlite3 *db) {
  int st = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &st);
  return st;
}

/* run one statement, log start and end, return rc and the first row */
static int run_sql(sqlite3 *db, int q, long long *v1, long long *v2) {
  sqlite3_stmt *st;
  double t = now_ms();
  add_ev(EV_SQL, t, t, q, 0, 0, "%s", q_sql[q]);
  int rc = sqlite3_prepare_v2(db, q_sql[q], -1, &st, 0);
  if (rc == SQLITE_OK) {
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
      if (v1) *v1 = sqlite3_column_int64(st, 0);
      if (v2) *v2 = sqlite3_column_int64(st, 1);
    }
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    sqlite3_finalize(st);
  }
  if (q == Q_UPDATE && v1) *v1 = sqlite3_changes(db);
  double t2 = now_ms();
  int ls = db_lock_state(db);
  char val[48] = "";
  if (q == Q_SUM) snprintf(val, sizeof val, ", sum %lld", *v1);
  if (q == Q_COUNT) snprintf(val, sizeof val, ", count %lld sum %lld", *v1, *v2);
  if (q == Q_UPDATE) snprintf(val, sizeof val, ", %lld rows", *v1);
  add_ev(EV_DONE, t2, t, q, rc, ls, "done %s (%.2f ms)%s, LOCKSTATE %d %s",
         rc ? "BUSY" : "ok", t2 - t, val, ls, lvl_name[ls]);
  return rc;
}

static void child(int role, int cmd_r, int ack_w) {
  sqlite3 *db;
  struct cmd c;
  sqlite3_open_v2(DB, &db, SQLITE_OPEN_READWRITE, 0);
  sqlite3_busy_timeout(db, 2000);
  /* load the schema now, so later statements take only their own locks */
  sqlite3_exec(db, "SELECT count(*) FROM sqlite_schema", 0, 0, 0);
  my_role = role;
  sig_fd = (role == W || role == N) ? ack_w : -1;
  for (;;) {
    get(cmd_r, &c, sizeof c);
    if (c.op == 0) {
      my_role = -1;
      break;
    }
    struct msg m = {M_ACK, 0, 0, 0, 0, 0};
    if (role == R && c.op == 1) {
      run_sql(db, Q_BEGIN, 0, 0);
      m.rc = run_sql(db, Q_SUM, &m.v1, 0);
    } else if (role == R && c.op == 2) {
      m.rc = run_sql(db, Q_SUM, &m.v1, 0);
    } else if (role == R && c.op == 3) {
      m.rc = run_sql(db, Q_SUM, &m.v1, 0);
      struct timespec until = t0;
      long long ns = (long long)(c.until * 1e6) + until.tv_nsec;
      until.tv_sec += ns / 1000000000LL;
      until.tv_nsec = ns % 1000000000LL;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, 0);
      run_sql(db, Q_COMMIT, 0, 0);
    } else if (role == W && c.op == 1) {
      run_sql(db, Q_BEGIN, 0, 0);
      m.rc = run_sql(db, Q_UPDATE, &m.v1, 0);
    } else if (role == W && c.op == 2) {
      m.rc = run_sql(db, Q_COMMIT, 0, 0);
    } else if (role == N && c.op == 1) {
      m.rc = run_sql(db, Q_COUNT, &m.v1, &m.v2);
    }
    m.state = db_lock_state(db);
    put(ack_w, &m, sizeof m);
  }
  sqlite3_close(db);
  _exit(0);
}

/* ---- parent ---- */
struct chan {
  pid_t pid;
  int cmd_w, ack_r;
};
static struct chan ch[ROLES];

static void send_cmd(int role, int op, double until) {
  struct cmd c = {op, until};
  put(ch[role].cmd_w, &c, sizeof c);
}
static struct msg wait_msg(int role) {
  struct msg m;
  get(ch[role].ack_r, &m, sizeof m);
  return m;
}

static void make_db(void) {
  sqlite3 *db;
  unlink(DB);
  unlink(DB "-journal");
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
               " amount INTEGER);"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
               " WHERE i<2000) INSERT INTO orders SELECT i,"
               " 'customer-'||(i%97), 10+i%50 FROM n;",
               0, 0, 0);
  sqlite3_close(db);
}

struct result {
  double commit, pending, exclusive, n_wait, r_to_x, r_done, oversleep;
  double sync_ms, idle;
  int syncs, xsyncs, w_sleeps, n_sleeps;
  long long r_sum[3], n_count, n_sum, w_rows;
  int ok;
};

static int by_time(const void *a, const void *b) {
  const struct ev *x = *(struct ev *const *)a, *y = *(struct ev *const *)b;
  return x->t < y->t ? -1 : x->t > y->t;
}

static int cmp_dbl(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

static void stat_line(const char *name, double *v, const char *unit,
                      int prec) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp_dbl);
  printf("%-34s median %.*f%s, min-max %.*f-%.*f%s\n", name, prec,
         s[RUNS / 2], unit, prec, s[0], prec, s[RUNS - 1], unit);
}

static void print_timeline(void) {
  struct ev *all[ROLES * MAX_EV];
  int n = 0;
  for (int r = 0; r < ROLES; r++)
    for (int i = 0; i < logs[r].n; i++) all[n++] = &logs[r].ev[i];
  qsort(all, n, sizeof all[0], by_time);
  for (int i = 0; i < n; i++)
    printf("%8.2f ms  %s  %s\n", all[i]->t, role_name[all[i]->role],
           all[i]->text);
}

static void analyze(struct result *res) {
  double t_pend = -1, t_excl = -1, t_down = -1, c_start = -1, c_end = -1;
  double n_start = -1, n_shared = -1, r_done = -1;
  struct ev_log *w = &logs[W], *n = &logs[N], *r = &logs[R];
  for (int i = 0; i < w->n; i++) {
    struct ev *e = &w->ev[i];
    if (e->type == EV_SQL && e->arg == Q_COMMIT) c_start = e->t;
    if (e->type == EV_DONE && e->arg == Q_COMMIT) c_end = e->t;
    if (e->type == EV_LOCK && e->arg == 4 && e->state >= 3 && t_pend < 0)
      t_pend = e->t;
    if (e->type == EV_LOCK && e->arg == 4 && e->rc == 0) t_excl = e->t;
    if (e->type == EV_UNLOCK && t_excl >= 0 && t_down < 0) t_down = e->t;
    if (e->type == EV_SLEEP) {
      res->w_sleeps++;
      res->oversleep += (e->t2 - e->t) - e->arg / 1000.0;
    }
  }
  for (int i = 0; i < w->n; i++) {
    struct ev *e = &w->ev[i];
    if (e->t >= t_excl && e->t <= t_down) {
      res->syncs += e->type == EV_FSYNC;
      if (e->type == EV_FSYNC) res->sync_ms += e->t2 - e->t;
      res->xsyncs += e->type == EV_XSYNC;
    }
  }
  for (int i = 0; i < n->n; i++) {
    struct ev *e = &n->ev[i];
    if (e->type == EV_SQL) n_start = e->t;
    if (e->type == EV_LOCK && e->arg == 1 && e->rc == 0) n_shared = e->t;
    if (e->type == EV_SLEEP) res->n_sleeps++;
  }
  for (int i = 0; i < r->n; i++)
    if (r->ev[i].type == EV_UNLOCK && r->ev[i].arg == 0) r_done = r->ev[i].t;
  res->r_done = r_done - t_pend;
  res->commit = c_end - c_start;
  res->pending = t_excl - t_pend;
  res->exclusive = t_down - t_excl;
  res->n_wait = n_shared - n_start;
  res->r_to_x = t_excl - r_done;
  res->idle = n_shared - t_down;
}

static void print_retries(int role, double from, const char *what) {
  printf("%s", what);
  struct ev_log *lg = &logs[role];
  int first = 1;
  for (int i = 0; i < lg->n; i++) {
    struct ev *e = &lg->ev[i];
    if (e->type != EV_LOCK || e->t < from) continue;
    if (first) {
      first = 0;
      continue;
    }
    printf(" %.1f%s", e->t - from, e->rc ? "" : "(ok)");
  }
  printf("\n");
}

static void run_once(int run, struct result *res) {
  make_db();
  memset(logs, 0, sizeof(struct ev_log) * ROLES);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int r = 0; r < ROLES; r++) {
    int c[2], a[2];
    if (pipe(c) || pipe(a)) exit(1);
    pid_t pid = fork();
    if (pid == 0) {
      close(c[1]), close(a[0]);
      child(r, c[0], a[1]);
    }
    close(c[0]), close(a[1]);
    ch[r] = (struct chan){pid, c[1], a[0]};
  }
  struct msg m;
  send_cmd(R, 1, 0);
  m = wait_msg(R);
  res->r_sum[0] = m.v1;
  send_cmd(W, 1, 0);
  m = wait_msg(W);
  res->w_rows = m.v1;
  send_cmd(R, 2, 0);
  m = wait_msg(R);
  res->r_sum[1] = m.v1;
  send_cmd(W, 2, 0);
  struct msg w_sig = wait_msg(W); /* W's first busy-handler sleep */
  send_cmd(N, 1, 0);
  wait_msg(N); /* N's first busy-handler sleep */
  send_cmd(R, 3, w_sig.t + HOLD_MS);
  m = wait_msg(R);
  res->r_sum[2] = m.v1;
  int r_state = m.state;
  struct msg w_ack = wait_msg(W), n_ack = wait_msg(N);
  res->n_count = n_ack.v1, res->n_sum = n_ack.v2;
  for (int r = 0; r < ROLES; r++) {
    send_cmd(r, 0, 0);
    waitpid(ch[r].pid, 0, 0);
    close(ch[r].cmd_w), close(ch[r].ack_r);
  }
  analyze(res);
  res->ok = w_sig.kind == M_SIG && w_ack.rc == 0 && n_ack.rc == 0 &&
            w_ack.state == 0 && n_ack.state == 0 && r_state == 0;
  if (run == 0) {
    printf("run 1 timeline (W writer, R old reader, N new reader):\n");
    print_timeline();
    double t_pend = w_sig.t;
    print_retries(W, t_pend,
                  "W xLock(EXCLUSIVE) retries, ms after PENDING:");
    double n_busy = 0;
    for (int i = logs[N].n - 1; i >= 0; i--)
      if (logs[N].ev[i].type == EV_LOCK) n_busy = logs[N].ev[i].t;
    print_retries(N, n_busy,
                  "N xLock(SHARED) retries, ms after N's first refusal:");
    printf("after the last command: LOCKSTATE W %s, R %s, N %s\n",
           lvl_name[w_ack.state], lvl_name[r_state], lvl_name[n_ack.state]);
    printf("\n");
  }
}

int main(void) {
  logs = mmap(0, sizeof(struct ev_log) * ROLES, PROT_READ | PROT_WRITE,
              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  shim_register();
  struct result res[RUNS];
  memset(res, 0, sizeof res);
  {
    sqlite3 *db;
    make_db();
    sqlite3_open(DB, &db);
    sqlite3_stmt *st;
    sqlite3_prepare_v2(db,
                       "SELECT (SELECT page_size FROM pragma_page_size),"
                       " (SELECT journal_mode FROM pragma_journal_mode),"
                       " (SELECT synchronous FROM pragma_synchronous),"
                       " (SELECT page_count FROM pragma_page_count)",
                       -1, &st, 0);
    sqlite3_step(st);
    printf("SQLite %s, %s: %d orders, page_size %d B, journal_mode %s,"
           " synchronous %d (FULL), %d pages\n",
           sqlite3_libversion(), DB, ROWS, sqlite3_column_int(st, 0),
           sqlite3_column_text(st, 1), sqlite3_column_int(st, 2),
           sqlite3_column_int(st, 3));
    sqlite3_finalize(st);
    sqlite3_close(db);
  }
  printf("busy timeout 2000 ms for W, R, N; R holds %.0f ms after W's PENDING;"
         " %d runs\n\n", HOLD_MS, RUNS);
  for (int i = 0; i < RUNS; i++) run_once(i, &res[i]);
  printf("run  ok  R sums (before, after UPDATE, during PENDING)  W rows"
         "  N count, sum\n");
  for (int i = 0; i < RUNS; i++)
    printf("%3d  %2s  %lld %lld %lld  %lld  %lld %lld\n", i + 1,
           res[i].ok ? "ok" : "NO", res[i].r_sum[0], res[i].r_sum[1],
           res[i].r_sum[2], res[i].w_rows, res[i].n_count, res[i].n_sum);
  printf("\ntimes in ms; R_done = R releases SHARED, after W's PENDING;"
         " xSync and fdatasync counted while W holds EXCLUSIVE;\n"
         "rest = EXCLUSIVE minus sync_ms\n");
  printf("run  COMMIT  PENDING  EXCLUSIVE  N_wait  R_done  R->EXCL"
         "  oversleep  W_sleeps  N_sleeps  xSync  fdatasync  sync_ms  rest\n");
  for (int i = 0; i < RUNS; i++)
    printf("%3d  %6.1f  %7.1f  %9.2f  %6.1f  %6.1f  %7.1f  %9.2f  %8d"
           "  %8d  %5d  %9d  %7.2f  %4.2f\n",
           i + 1, res[i].commit, res[i].pending, res[i].exclusive,
           res[i].n_wait, res[i].r_done, res[i].r_to_x, res[i].oversleep,
           res[i].w_sleeps, res[i].n_sleeps, res[i].xsyncs, res[i].syncs,
           res[i].sync_ms, res[i].exclusive - res[i].sync_ms);
  double v[RUNS];
#define STAT(field, name, unit, prec)                  \
  for (int i = 0; i < RUNS; i++) v[i] = res[i].field;  \
  stat_line(name, v, unit, prec);
  printf("\n%d runs:\n", RUNS);
  STAT(commit, "W COMMIT", " ms", 1);
  STAT(pending, "W holds PENDING", " ms", 1);
  STAT(exclusive, "W holds EXCLUSIVE", " ms", 2);
  STAT(n_wait, "N waits for SHARED", " ms", 1);
  STAT(r_done, "R releases SHARED, after PENDING", " ms", 1);
  STAT(r_to_x, "R releases SHARED -> W EXCLUSIVE", " ms", 1);
  STAT(idle, "W releases -> N gets SHARED", " ms", 1);
  STAT(oversleep, "W sleeps beyond the request", " ms", 2);
  STAT(w_sleeps, "W busy-handler sleeps", "", 0);
  STAT(n_sleeps, "N busy-handler sleeps", "", 0);
  STAT(xsyncs, "xSync calls in EXCLUSIVE", "", 0);
  STAT(syncs, "fdatasync calls in EXCLUSIVE", "", 0);
  STAT(sync_ms, "fdatasync time in EXCLUSIVE", " ms", 2);
  STAT(exclusive - res[i].sync_ms, "EXCLUSIVE minus fdatasync time", " ms", 2);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d" " -f1-3 /proc/loadavg
# -> 3.87 3.26 3.28
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall timeline.c sqlite3.o -lpthread -lm -o timeline
taskset -c 0,1,3,6 ./timeline
# -> SQLite 3.53.4, shop.db: 2000 orders, page_size 4096 B, journal_mode delete, synchronous 2 (FULL), 13 pages
# -> busy timeout 2000 ms for W, R, N; R holds 300 ms after W's PENDING; 5 runs
# ->
# -> run 1 timeline (W writer, R old reader, N new reader):
# ->     0.52 ms  R  BEGIN
# ->     0.54 ms  R  done ok (0.01 ms), LOCKSTATE 0 NONE
# ->     0.55 ms  R  SELECT sum(amount) FROM orders
# ->     0.56 ms  R  xLock(SHARED) ok, LOCKSTATE 1 SHARED
# ->     0.68 ms  R  done ok (0.13 ms), sum 69000, LOCKSTATE 1 SHARED
# ->     0.70 ms  W  BEGIN
# ->     0.71 ms  W  done ok (0.01 ms), LOCKSTATE 0 NONE
# ->     0.72 ms  W  UPDATE orders SET amount = amount + 1 WHERE id <= 100
# ->     0.73 ms  W  xLock(SHARED) ok, LOCKSTATE 1 SHARED
# ->     0.75 ms  W  xLock(RESERVED) ok, LOCKSTATE 2 RESERVED
# ->     0.81 ms  W  xOpen(shop.db-journal)
# ->     0.86 ms  W  done ok (0.14 ms), 100 rows, LOCKSTATE 2 RESERVED
# ->     0.88 ms  R  SELECT sum(amount) FROM orders
# ->     0.96 ms  R  done ok (0.08 ms), sum 69000, LOCKSTATE 1 SHARED
# ->     0.97 ms  W  COMMIT
# ->     0.97 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->     0.97 ms  W  xSleep(1 ms) woke after 1.06 ms
# ->     0.98 ms  N  SELECT count(*), sum(amount) FROM orders
# ->     1.01 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->     1.01 ms  N  xSleep(1 ms) woke after 1.02 ms
# ->     1.02 ms  R  SELECT sum(amount) FROM orders
# ->     1.10 ms  R  done ok (0.08 ms), sum 69000, LOCKSTATE 1 SHARED
# ->     2.03 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->     2.03 ms  W  xSleep(2 ms) woke after 2.06 ms
# ->     2.05 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->     2.05 ms  N  xSleep(2 ms) woke after 2.06 ms
# ->     4.09 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->     4.09 ms  W  xSleep(5 ms) woke after 5.06 ms
# ->     4.11 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->     4.11 ms  N  xSleep(5 ms) woke after 5.06 ms
# ->     9.16 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->     9.16 ms  W  xSleep(10 ms) woke after 10.06 ms
# ->     9.17 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->     9.17 ms  N  xSleep(10 ms) woke after 10.06 ms
# ->    19.22 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->    19.22 ms  W  xSleep(15 ms) woke after 15.06 ms
# ->    19.23 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->    19.24 ms  N  xSleep(15 ms) woke after 15.06 ms
# ->    34.28 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->    34.28 ms  W  xSleep(20 ms) woke after 20.07 ms
# ->    34.30 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->    34.30 ms  N  xSleep(20 ms) woke after 20.06 ms
# ->    54.36 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->    54.36 ms  W  xSleep(25 ms) woke after 25.07 ms
# ->    54.37 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->    54.37 ms  N  xSleep(25 ms) woke after 25.06 ms
# ->    79.44 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->    79.44 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->    79.44 ms  W  xSleep(25 ms) woke after 25.07 ms
# ->    79.44 ms  N  xSleep(25 ms) woke after 25.06 ms
# ->   104.51 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->   104.51 ms  N  xSleep(25 ms) woke after 25.07 ms
# ->   104.52 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->   104.52 ms  W  xSleep(25 ms) woke after 25.07 ms
# ->   129.60 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->   129.60 ms  N  xSleep(50 ms) woke after 50.07 ms
# ->   129.61 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->   129.61 ms  W  xSleep(50 ms) woke after 50.07 ms
# ->   179.69 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->   179.69 ms  N  xSleep(50 ms) woke after 50.06 ms
# ->   179.70 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->   179.70 ms  W  xSleep(50 ms) woke after 50.07 ms
# ->   229.77 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->   229.77 ms  N  xSleep(100 ms) woke after 100.06 ms
# ->   229.78 ms  W  xLock(EXCLUSIVE) BUSY, LOCKSTATE 3 PENDING
# ->   229.78 ms  W  xSleep(100 ms) woke after 100.07 ms
# ->   301.05 ms  R  COMMIT
# ->   301.07 ms  R  xUnlock(NONE), LOCKSTATE 0 NONE
# ->   301.07 ms  R  done ok (0.02 ms), LOCKSTATE 0 NONE
# ->   329.84 ms  N  xLock(SHARED) BUSY, LOCKSTATE 0 NONE
# ->   329.84 ms  N  xSleep(100 ms) woke after 100.06 ms
# ->   329.86 ms  W  xLock(EXCLUSIVE) ok, LOCKSTATE 4 EXCLUSIVE
# ->   329.95 ms  W  xSync(shop.db-journal) 3.09 ms
# ->   329.95 ms  W    fdatasync(shop.db-journal) 3.02 ms
# ->   333.02 ms  W    fdatasync(directory) 0.01 ms
# ->   333.05 ms  W  xSync(shop.db-journal) 2.02 ms
# ->   333.05 ms  W    fdatasync(shop.db-journal) 2.01 ms
# ->   335.11 ms  W  xSync(shop.db) 2.06 ms
# ->   335.11 ms  W    fdatasync(shop.db) 2.04 ms
# ->   337.18 ms  W  xDelete(shop.db-journal)
# ->   337.25 ms  W  xUnlock(SHARED), LOCKSTATE 1 SHARED
# ->   337.26 ms  W  xUnlock(NONE), LOCKSTATE 0 NONE
# ->   337.26 ms  W  done ok (336.29 ms), LOCKSTATE 0 NONE
# ->   429.93 ms  N  xLock(SHARED) ok, LOCKSTATE 1 SHARED
# ->   430.13 ms  N  xUnlock(NONE), LOCKSTATE 0 NONE
# ->   430.14 ms  N  done ok (429.15 ms), count 2000 sum 69100, LOCKSTATE 0 NONE
# -> W xLock(EXCLUSIVE) retries, ms after PENDING: 1.1 3.1 8.2 18.2 33.3 53.4 78.5 103.5 128.6 178.7 228.8 328.9(ok)
# -> N xLock(SHARED) retries, ms after N's first refusal: 1.0 3.1 8.2 18.2 33.3 53.4 78.4 103.5 128.6 178.7 228.8 328.8 428.9(ok)
# -> after the last command: LOCKSTATE W NONE, R NONE, N NONE
# ->
# -> run  ok  R sums (before, after UPDATE, during PENDING)  W rows  N count, sum
# ->   1  ok  69000 69000 69000  100  2000 69100
# ->   2  ok  69000 69000 69000  100  2000 69100
# ->   3  ok  69000 69000 69000  100  2000 69100
# ->   4  ok  69000 69000 69000  100  2000 69100
# ->   5  ok  69000 69000 69000  100  2000 69100
# ->
# -> times in ms; R_done = R releases SHARED, after W's PENDING; xSync and fdatasync counted while W holds EXCLUSIVE;
# -> rest = EXCLUSIVE minus sync_ms
# -> run  COMMIT  PENDING  EXCLUSIVE  N_wait  R_done  R->EXCL  oversleep  W_sleeps  N_sleeps  xSync  fdatasync  sync_ms  rest
# ->   1   336.3    328.9       7.39   428.9   300.1     28.8       0.78        12        13      3          4     7.07  0.32
# ->   2   335.5    329.0       6.50   428.9   300.1     28.9       0.85        12        13      3          4     6.24  0.26
# ->   3   336.2    329.2       6.98   429.0   300.1     29.1       1.10        12        13      3          4     6.63  0.34
# ->   4   335.2    329.0       6.16   429.0   300.1     28.9       0.86        12        13      3          4     5.91  0.25
# ->   5   335.4    328.8       6.54   429.0   300.1     28.7       0.69        12        13      3          4     6.25  0.29
# ->
# -> 5 runs:
# -> W COMMIT                           median 335.5 ms, min-max 335.2-336.3 ms
# -> W holds PENDING                    median 329.0 ms, min-max 328.8-329.2 ms
# -> W holds EXCLUSIVE                  median 6.54 ms, min-max 6.16-7.39 ms
# -> N waits for SHARED                 median 429.0 ms, min-max 428.9-429.0 ms
# -> R releases SHARED, after PENDING   median 300.1 ms, min-max 300.1-300.1 ms
# -> R releases SHARED -> W EXCLUSIVE   median 28.9 ms, min-max 28.7-29.1 ms
# -> W releases -> N gets SHARED        median 93.5 ms, min-max 92.7-93.8 ms
# -> W sleeps beyond the request        median 0.85 ms, min-max 0.69-1.10 ms
# -> W busy-handler sleeps              median 12, min-max 12-12
# -> N busy-handler sleeps              median 13, min-max 13-13
# -> xSync calls in EXCLUSIVE           median 3, min-max 3-3
# -> fdatasync calls in EXCLUSIVE       median 4, min-max 4-4
# -> fdatasync time in EXCLUSIVE        median 6.25 ms, min-max 5.91-7.07 ms
# -> EXCLUSIVE minus fdatasync time     median 0.29 ms, min-max 0.25-0.34 ms
cut -d" " -f1-3 /proc/loadavg
# -> 3.74 3.26 3.28
```

</details>

Hình dưới vẽ lại lần chạy 1 từ dòng thời gian trong Output: R giữ SHARED, W giữ PENDING gần trọn 329 ms rồi EXCLUSIVE 7.4 ms, còn N chỉ có SHARED ở 429.9 ms.

<p align="center">
  <img src="images/rollback_timeline.svg" alt="Dòng thời gian một COMMIT ở rollback journal: R giữ SHARED tới 301.1 ms, W giữ PENDING từ 1.0 ms và có EXCLUSIVE ở 329.9 ms, N bị từ chối 13 lần và có SHARED ở 429.9 ms">
</p>

- **Thứ tự lock.** R lấy SHARED ở `SELECT` đầu tiên (0.56 ms) và giữ nó suốt transaction: hai `SELECT` sau không gọi `xLock` lần nào. W lấy SHARED rồi RESERVED ở `UPDATE` (0.73 và 0.75 ms) và mở `shop.db-journal` (0.81 ms). Ở `COMMIT`, lời gọi `xLock(EXCLUSIVE)` đầu tiên trả `BUSY`, nhưng mức lock đã là `3 PENDING`. `unixLock()` lấy write lock trên byte PENDING trước và ghi nhận mức PENDING ([`os_unix.c` dòng 1975-1990](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1990)). Sau đó nó xin write lock trên cả dải SHARED ([dòng 2054-2059](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2054-L2059)), bị read lock của R chặn, và W ở lại PENDING ([locking.md mục 3.2](locking/locking.md#32-lời-gọi-fcntl-cho-từng-bước-chuyển)). EXCLUSIVE được xin trước khi commit ghi gì ([`vdbeaux.c` dòng 2973](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2973)), nên mọi lần sync nằm sau mốc EXCLUSIVE.
- **Giá trị đọc được, giống nhau ở 5/5 lần.** R đọc `sum 69000` cả ba lần: trước `UPDATE`, khi W giữ RESERVED, và khi W giữ PENDING. Page đã sửa của W chỉ nằm trong page cache của W cho tới khi W có EXCLUSIVE, vì hàm ghi page xuống file đòi EXCLUSIVE ([`pager.c` dòng 4481](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4481)). N đọc `count 2000 sum 69100`: 100 dòng, mỗi dòng cộng 1, sau commit.
- **N bị chặn ngay.** `xLock(SHARED)` của N trả `BUSY` lúc 1.01 ms. Muốn lên SHARED, `unixLock()` phải lấy read lock trên byte PENDING trước ([`os_unix.c` dòng 1975-1983](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1983)). W giữ write lock trên byte đó từ lúc lên PENDING tới lúc hạ về SHARED ([`posixUnlock()`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2228-L2233)). [lockingv3 mục 5.1](https://www.sqlite.org/lockingv3.html#writer_starvation) viết: *"The PENDING lock allows existing readers to continue but prevents new readers from connecting to the database."*
- **Lịch thử lại.** W chờ EXCLUSIVE và N chờ SHARED trong cùng một vòng lặp của `pager_wait_on_lock()`, với busy handler của `sqlite3_busy_timeout()` ([locking.md mục 6.3](locking/locking.md#63-busy-handler-của-sqlite3_busy_timeout)). Handler ngủ lần lượt 1, 2, 5, 10, 15, 20, 25, 25, 25, 50, 50, 100 ms, rồi 100 ms mỗi lần ([`main.c` dòng 1737-1759](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1737-L1759)), nên tổng đã ngủ trước mỗi lần thử là 0, 1, 3, 8, 18, 33, 53, 78, 103, 128, 178, 228, 328 ms. Dòng `W xLock(EXCLUSIVE) retries` cho đúng các mốc đó cộng phần ngủ dư: 1.1, 3.1, 8.2, ..., 228.8, 328.9 ms.
- **Phần ngủ dư.** Ở lần chạy 1, mỗi giấc ngủ dài hơn yêu cầu 0.06-0.07 ms, và 12 giấc của W dư tổng cộng 0.78 ms. Qua 5 lần, tổng đó có trung vị 0.85 ms (min-max 0.69-1.10 ms, dòng `W sleeps beyond the request`), tức 0.06-0.09 ms mỗi giấc, cùng cỡ với phần ngủ dư mà [locking.md mục 6.3](locking/locking.md#63-busy-handler-của-sqlite3_busy_timeout) đo và giải thích.
- **W giữ PENDING 329.0 ms (min-max 328.8-329.2 ms).** R bỏ SHARED ở 300.1 ms sau PENDING: 300 ms là đầu vào, phần lẻ là lúc R thức dậy và `COMMIT`. Lúc đó W đang ở giấc ngủ 100 ms bắt đầu ở mốc 228 ms. Lần thử kế tiếp của W rơi vào mốc 328 ms, nên W có EXCLUSIVE 28.9 ms sau khi R xong (min-max 28.7-29.1 ms). Trong 28.9 ms đó không còn gì chặn W, nhưng W vẫn ngủ. Khoảng này chỉ phụ thuộc chỗ mốc 300 ms rơi vào lịch ngủ, nên gần như không đổi giữa các lần chạy.
- **W giữ EXCLUSIVE trung vị 6.54 ms (min-max 6.16-7.39 ms), gần hết là 4 lần `fdatasync`.** Mọi lần chạy có 3 lời gọi `xSync` và 4 lời gọi `fdatasync`. Ở lần chạy 1, thứ tự là journal 3.02 ms, thư mục 0.01 ms, journal 2.01 ms, `shop.db` 2.04 ms. Hai lần sync journal là của `syncJournal()`. Với `synchronous=FULL`, hàm này sync journal ([`pager.c` dòng 4404](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4404)), ghi số bản ghi `nRec` vào header ([dòng 4408](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4408)), rồi sync lần nữa ([dòng 4416](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4416)). Lần sync thư mục nằm bên trong lời gọi `xSync` đầu tiên. Journal mới tạo mang cờ `UNIXFILE_DIRSYNC` ([`os_unix.c` dòng 6777](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6777)), và `unixSync()` sync thư mục một lần rồi xoá cờ ([dòng 3941-3953](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3941-L3953)). Vì vậy có 3 `xSync` mà 4 `fdatasync`. Lần sync `shop.db` là của `sqlite3PagerSync()` sau khi ghi page ([`pager.c` dòng 6719](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6719)). Sau đó W xoá journal ([dòng 2120](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2120)) rồi hạ về SHARED ([dòng 2174](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2174)) và NONE.
- **Cột `rest`**, EXCLUSIVE trừ thời gian `fdatasync`, là 0.29 ms (min-max 0.25-0.34 ms), còn tổng thời gian `fdatasync` là 5.91-7.07 ms.
- **`COMMIT` của W 335.5 ms (min-max 335.2-336.3 ms)** là PENDING cộng EXCLUSIVE cộng vài chục µs gọi hàm. Phần lớn là PENDING 329 ms, nên `COMMIT` gần như không đổi giữa các lần chạy.
- **N chờ 429.0 ms (min-max 428.9-429.0 ms) và ngủ 13 lần.** N bắt đầu chỉ vài chục µs sau W, nên lịch ngủ của N gần trùng lịch của W. Lần thử thứ 12 của N, ở mốc 328 ms, rơi vào đúng lúc W lên EXCLUSIVE (329.84 ms so với 329.86 ms trên dòng thời gian). W giữ byte PENDING cả trước lẫn sau mốc đó, nên N vẫn bị từ chối. Từ lần ngủ thứ 13, handler ngủ 100 ms và tính tổng đã ngủ bằng 228 ms cộng 100 ms cho mỗi lần sau lần thứ 12 ([`main.c` dòng 1750-1752](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1750-L1752)). Vậy lần thử thành công ở mốc 428 ms.
- **`W releases -> N gets SHARED` 93.5 ms (min-max 92.7-93.8 ms)** là khoảng không ai giữ lock ghi mà N vẫn ngủ. Ở cả 5 lần, W bỏ lock ở khoảng 337 ms, còn N thức ở mốc 428 ms sau lần bị từ chối đầu. Thời gian `fdatasync` của W chỉ đổi độ dài khoảng này, không đổi thời gian chờ của N, vì N chỉ thức ở các mốc cố định. Suy luận, lab không đo: nếu EXCLUSIVE của W kéo dài quá mốc 428 ms của N, N chờ thêm 100 ms nữa.
- **`13 pages`** là kích thước `shop.db` sau khi nạp 2000 dòng. `synchronous 2 (FULL)` là giá trị mặc định ở rollback journal ([pragma.html](https://www.sqlite.org/pragma.html#pragma_synchronous)).

> Ở rollback journal, độ dài một commit có reader gồm hai phần. Phần chờ reader cũ bỏ SHARED làm tròn lên mốc kế tiếp của lịch ngủ. Phần EXCLUSIVE gần như chỉ là thời gian sync. Reader tới sau PENDING chờ cả hai phần, cũng làm tròn theo lịch ngủ của chính nó.

### 3.2. PENDING và writer starvation

Writer chỉ lên EXCLUSIVE được khi không còn reader nào giữ SHARED. Nếu reader nối tiếp nhau liên tục, writer không tìm được lúc vắng reader. [lockingv3 mục 5.1](https://www.sqlite.org/lockingv3.html#writer_starvation) gọi đó là writer starvation, và tả SQLite 2 như sau: *"there is never a time when there are no active readers"*. SQLite 3 tránh nó bằng PENDING: writer giữ PENDING thì reader mới không vào được, và reader cũ xong dần.

Chương trình dưới đây cho 4 reader lặp `BEGIN; SELECT sum(amount) FROM orders; COMMIT`, mỗi transaction giữ 40 ms, và bắt đầu transaction kế ngay sau đó. Reader thứ i bắt đầu ở i × 10 ms, nên lúc nào cũng có reader giữ SHARED. Ở t = 200 ms, W chạy `BEGIN IMMEDIATE; UPDATE ...; COMMIT`. Mọi process có busy timeout 5000 ms, và reader dừng 100 ms sau khi `COMMIT` của W trả về. Chương trình tính các khoảng SHARED của reader từ log của VFS shim, rồi tính khoảng hở lớn nhất và các số đo khác.

Chạy với đối số `busy`, chương trình dựng ca lỗi: reader R giữ SHARED, W có busy timeout 30 ms rồi `COMMIT`, reader mới N có busy timeout 0. Process cha cho từng process chạy từng câu SQL qua pipe. Sau mỗi câu, nó in rc, extended rc, các lời gọi `xLock` và `xUnlock` cùng các giấc ngủ của busy handler mà câu đó gây ra, mức lock, `sqlite3_get_autocommit()` và `sqlite3_txn_state()`. Ca này có hai biến thể: W `COMMIT` lại sau khi R xong, hay W `ROLLBACK` ngay. Mỗi biến thể chạy 5 lần.

<details>
<summary>Code</summary>

```c
/* starve.c: a writer among overlapping readers (SQLite 3.53.4,
 * journal_mode=DELETE, synchronous=FULL, 4096-byte pages).
 *
 * READERS reader processes each loop "BEGIN; SELECT sum(amount) FROM orders;
 * hold HOLD_MS; COMMIT" and start the next transaction at once, until
 * TAIL_MS after W's COMMIT returned (at most until CAP_MS). Their first
 * transactions start 0, 10, 20, 30 ms after t0, so some reader holds SHARED
 * at every moment. At W_START_MS the writer W runs
 * "BEGIN IMMEDIATE; UPDATE ...; COMMIT". Everyone has busy timeout 5000 ms.
 * A VFS shim over the unix VFS records every xLock/xUnlock on shop.db (with
 * SQLITE_FCNTL_LOCKSTATE read right after) and every xSleep of the busy
 * handler. From those records the program computes the readers' SHARED
 * intervals, the largest gap in their union before W gets PENDING, which
 * readers held SHARED when W got PENDING and when they released it, and the
 * read transactions refused SHARED while W held PENDING or EXCLUSIVE.
 * Times are CLOCK_MONOTONIC ms; the parent fixes t0 after every process has
 * opened shop.db. RUNS runs, each on a fresh shop.db with fresh processes.
 *
 * "./starve busy" runs the failure case instead: an old reader R holds
 * SHARED while W, with busy timeout BUSY_W_MS, runs COMMIT; a new reader N
 * with busy timeout 0 tries a SELECT. The parent drives the three processes
 * one SQL statement at a time through pipes and prints, after each
 * statement, its rc and extended rc, the xLock/xUnlock calls and busy-handler
 * sleeps it caused, the connection's lock level, sqlite3_get_autocommit()
 * and sqlite3_txn_state(). Variant "commit" lets R finish and runs COMMIT
 * again; variant "rollback" runs ROLLBACK while R still holds SHARED. Each
 * variant runs RUNS times, and the program counts the runs whose trace
 * equals run 1's.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall starve.c sqlite3.o -lpthread -lm -o starve
 *   taskset -c 0,1,3,6,8,10 ./starve
 *   taskset -c 0,1,3,6,8,10 ./starve busy
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sqlite3.h"

#define RUNS 5
#define DB "shop.db"
#define READERS 4
#define HOLD_MS 40
#define STAGGER_MS 10
#define W_START_MS 200
#define TAIL_MS 100
#define CAP_MS 3000
#define MAX_EV 1024
#define BUSY_W_MS 30

enum { W = READERS, ROLES };
enum { EV_TXN, EV_LOCK, EV_UNLOCK, EV_SLEEP, EV_COMMIT, EV_DONE, EV_FSYNC };

struct ev {
  double t, t2; /* ms since t0 */
  int type, arg, rc, state;
};
struct ev_log {
  int n;
  struct ev ev[MAX_EV];
};

static struct ev_log *logs; /* shared mapping, one log per role */
static volatile double *w_done_at; /* shared: W's COMMIT returned, ms */
static int my_role = -1;
static struct timespec t0;

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (ts.tv_sec - t0.tv_sec) * 1e3 + (ts.tv_nsec - t0.tv_nsec) / 1e6;
}

static void add_ev(int type, double t, double t2, int arg, int rc, int st) {
  if (my_role < 0 || logs[my_role].n >= MAX_EV) return;
  logs[my_role].ev[logs[my_role].n++] = (struct ev){t, t2, type, arg, rc, st};
}

static void sleep_until(double ms) {
  long long ns = (long long)(ms * 1e6) + t0.tv_nsec;
  struct timespec ts = {t0.tv_sec + ns / 1000000000LL, ns % 1000000000LL};
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, 0);
}

/* ---- VFS shim over the unix VFS ---- */
static sqlite3_vfs *unix_vfs;
static sqlite3_vfs shim_vfs;
static const sqlite3_io_methods *db_io;
static sqlite3_io_methods db_shim;

static int lock_state(sqlite3_file *f) {
  int st = -1;
  db_io->xFileControl(f, SQLITE_FCNTL_LOCKSTATE, &st);
  return st;
}

static int shim_lock(sqlite3_file *f, int lvl) {
  double t = now_ms();
  int rc = db_io->xLock(f, lvl);
  add_ev(EV_LOCK, now_ms(), t, lvl, rc, lock_state(f));
  return rc;
}

static int shim_unlock(sqlite3_file *f, int lvl) {
  int rc = db_io->xUnlock(f, lvl);
  double t = now_ms();
  add_ev(EV_UNLOCK, t, t, lvl, rc, lock_state(f));
  return rc;
}

/* sqlite3.o calls fdatasync() directly; this definition takes its place */
int fdatasync(int fd) {
  double t = now_ms();
  int rc = syscall(SYS_fdatasync, fd);
  add_ev(EV_FSYNC, t, now_ms(), fd, rc, 0);
  return rc;
}

static int shim_open(sqlite3_vfs *vfs, sqlite3_filename name, sqlite3_file *f,
                     int flags, int *out) {
  int rc = unix_vfs->xOpen(unix_vfs, name, f, flags, out);
  if (rc == SQLITE_OK && (flags & SQLITE_OPEN_MAIN_DB)) {
    db_io = f->pMethods, db_shim = *db_io;
    db_shim.xLock = shim_lock;
    db_shim.xUnlock = shim_unlock;
    f->pMethods = &db_shim;
  }
  return rc;
}

static int shim_sleep(sqlite3_vfs *vfs, int us) {
  double t = now_ms();
  int rc = unix_vfs->xSleep(unix_vfs, us);
  add_ev(EV_SLEEP, t, now_ms(), us, 0, 0);
  return rc;
}

static void shim_register(void) {
  unix_vfs = sqlite3_vfs_find("unix");
  shim_vfs = *unix_vfs;
  shim_vfs.zName = "shim";
  shim_vfs.pNext = 0;
  shim_vfs.xOpen = shim_open;
  shim_vfs.xSleep = shim_sleep;
  sqlite3_vfs_register(&shim_vfs, 1);
}

/* ---- children ---- */
static int query(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (rc) return rc;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
  }
  sqlite3_finalize(st);
  return rc == SQLITE_DONE ? SQLITE_OK : rc;
}

static void child(int role, int cmd_r, int ack_w) {
  sqlite3 *db;
  int rc = 0;
  sqlite3_open_v2(DB, &db, SQLITE_OPEN_READWRITE, 0);
  sqlite3_busy_timeout(db, 5000);
  sqlite3_exec(db, "SELECT count(*) FROM sqlite_schema", 0, 0, 0);
  if (write(ack_w, &rc, sizeof rc) != sizeof rc) _exit(2);
  if (read(cmd_r, &t0, sizeof t0) != sizeof t0) _exit(3);
  my_role = role;
  if (role == W) {
    sleep_until(W_START_MS);
    double t = now_ms();
    rc |= query(db, "BEGIN IMMEDIATE");
    rc |= query(db, "UPDATE orders SET amount = amount + 1 WHERE id <= 100");
    double t2 = now_ms();
    add_ev(EV_COMMIT, t2, t, 0, rc, 0);
    rc |= query(db, "COMMIT");
    add_ev(EV_DONE, now_ms(), t2, 0, rc, 0);
    *w_done_at = now_ms();
  } else {
    sleep_until(role * STAGGER_MS);
    struct timespec hold = {0, HOLD_MS * 1000000L};
    while (now_ms() < CAP_MS &&
           !(*w_done_at > 0 && now_ms() > *w_done_at + TAIL_MS)) {
      add_ev(EV_TXN, now_ms(), 0, 0, 0, 0);
      rc |= query(db, "BEGIN");
      rc |= query(db, "SELECT sum(amount) FROM orders");
      nanosleep(&hold, 0);
      rc |= query(db, "COMMIT");
    }
  }
  my_role = -1;
  sqlite3_close(db);
  if (write(ack_w, &rc, sizeof rc) != sizeof rc) _exit(2);
  _exit(0);
}

/* ---- analysis ---- */
struct span {
  double a, b; /* SHARED acquired, released */
  int role;
};
struct txn {
  double start, shared;
  int busy, role;
};

struct result {
  double commit, pending, exclusive, max_gap, last_release, excl_at;
  double wait_med, wait_max, t_pend, sync_ms;
  int spans_before, held_at_pend, busy_total, busy_in, busy_out;
  int refused_txn, w_sleeps, txns, rc, w_done_in_time, syncs;
};

static int cmp_dbl(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return a < b ? -1 : a > b;
}
static int cmp_span(const void *x, const void *y) {
  return cmp_dbl(&((const struct span *)x)->a, &((const struct span *)y)->a);
}

static struct span spans[READERS * MAX_EV];
static struct txn txns[READERS * MAX_EV];
static int n_spans, n_txns;

static void analyze(struct result *res, int verbose) {
  double c_start = 0, c_end = 0, t_pend = -1, t_excl = -1, t_down = -1;
  struct ev_log *w = &logs[W];
  for (int i = 0; i < w->n; i++) {
    struct ev *e = &w->ev[i];
    if (e->type == EV_COMMIT) c_start = e->t;
    if (e->type == EV_DONE) c_end = e->t;
    if (e->type == EV_LOCK && e->arg == 4 && e->state >= 3 && t_pend < 0)
      t_pend = e->t;
    if (e->type == EV_LOCK && e->arg == 4 && e->rc == 0) t_excl = e->t;
    if (e->type == EV_UNLOCK && t_excl >= 0 && t_down < 0) t_down = e->t;
    if (e->type == EV_SLEEP) res->w_sleeps++;
  }
  for (int i = 0; i < w->n; i++)
    if (w->ev[i].type == EV_FSYNC && w->ev[i].t >= t_excl &&
        w->ev[i].t <= t_down) {
      res->syncs++;
      res->sync_ms += w->ev[i].t2 - w->ev[i].t;
    }
  res->commit = c_end - c_start;
  res->pending = t_excl - t_pend;
  res->exclusive = t_down - t_excl;
  res->t_pend = t_pend;
  res->w_done_in_time = c_end > 0 && c_end + TAIL_MS < CAP_MS;

  /* readers: SHARED spans, refused attempts, refused transactions */
  n_spans = n_txns = 0;
  for (int r = 0; r < READERS; r++) {
    struct ev_log *lg = &logs[r];
    double a = -1;
    for (int i = 0; i < lg->n; i++) {
      struct ev *e = &lg->ev[i];
      if (e->type == EV_TXN)
        txns[n_txns++] = (struct txn){e->t, -1, 0, r};
      if (e->type == EV_LOCK && e->arg == 1 && e->rc) {
        res->busy_total++;
        if (e->t >= t_pend && e->t <= t_down)
          res->busy_in++;
        else
          res->busy_out++;
        txns[n_txns - 1].busy++;
      }
      if (e->type == EV_LOCK && e->arg == 1 && e->rc == 0) {
        a = e->t;
        txns[n_txns - 1].shared = e->t;
      }
      if (e->type == EV_UNLOCK && e->arg == 0 && a >= 0) {
        spans[n_spans++] = (struct span){a, e->t, r};
        a = -1;
      }
    }
  }
  res->txns = n_txns;

  /* largest hole in the union of SHARED spans, from the first span to PENDING */
  qsort(spans, n_spans, sizeof spans[0], cmp_span);
  double covered = spans[0].a, gap = 0;
  res->spans_before = 0;
  for (int i = 0; i < n_spans && spans[i].a < t_pend; i++) {
    res->spans_before++;
    if (spans[i].a - covered > gap) gap = spans[i].a - covered;
    if (spans[i].b > covered) covered = spans[i].b;
  }
  if (t_pend - covered > gap) gap = t_pend - covered;
  res->max_gap = gap;

  /* readers inside a transaction at the moment W got PENDING */
  res->held_at_pend = 0;
  res->last_release = 0;
  for (int i = 0; i < n_spans; i++)
    if (spans[i].a <= t_pend && spans[i].b > t_pend) {
      res->held_at_pend++;
      if (spans[i].b - t_pend > res->last_release)
        res->last_release = spans[i].b - t_pend;
    }
  res->excl_at = t_excl - t_pend;

  /* read transactions that were refused SHARED, and how long they waited */
  static double waits[READERS * MAX_EV];
  int nw = 0;
  for (int i = 0; i < n_txns; i++)
    if (txns[i].busy) waits[nw++] = txns[i].shared - txns[i].start;
  res->refused_txn = nw;
  qsort(waits, nw, sizeof waits[0], cmp_dbl);
  res->wait_med = nw ? waits[nw / 2] : 0;
  res->wait_max = nw ? waits[nw - 1] : 0;

  if (!verbose) return;
  printf("run 1, times in ms after W's PENDING (W got PENDING at t0 + %.1f"
         " ms):\n", t_pend);
  printf("W  COMMIT starts at t0 + %.2f, PENDING 0.00, EXCLUSIVE %.2f,"
         " releases %.2f, COMMIT returns %.2f\n",
         c_start, t_excl - t_pend, t_down - t_pend, c_end - t_pend);
  printf("W  fdatasync in EXCLUSIVE:");
  for (int i = 0; i < w->n; i++)
    if (w->ev[i].type == EV_FSYNC && w->ev[i].t >= t_excl &&
        w->ev[i].t <= t_down)
      printf(" %.2f", w->ev[i].t2 - w->ev[i].t);
  printf(" ms\n");
  printf("W  xLock(EXCLUSIVE) attempts:");
  for (int i = 0; i < w->n; i++)
    if (w->ev[i].type == EV_LOCK && w->ev[i].arg == 4)
      printf(" %.1f%s", w->ev[i].t - t_pend, w->ev[i].rc ? "" : "(ok)");
  printf("\n");
  for (int r = 0; r < READERS; r++) {
    printf("R%d SHARED spans near PENDING:", r + 1);
    for (int i = 0; i < n_spans; i++)
      if (spans[i].role == r && spans[i].b > t_pend - 2 * HOLD_MS &&
          spans[i].a < t_down + 2 * HOLD_MS)
        printf(" [%.1f, %.1f]", spans[i].a - t_pend, spans[i].b - t_pend);
    printf("\n");
  }
  for (int i = 0; i < n_txns; i++) {
    if (!txns[i].busy) continue;
    printf("R%d txn refused: starts %.2f, %d refusals, sleeps", txns[i].role + 1,
           txns[i].start - t_pend, txns[i].busy);
    struct ev_log *lg = &logs[txns[i].role];
    for (int k = 0; k < lg->n; k++)
      if (lg->ev[k].type == EV_SLEEP && lg->ev[k].t >= txns[i].start &&
          lg->ev[k].t < txns[i].shared)
        printf(" %d", lg->ev[k].arg / 1000);
    printf(" ms, SHARED at %.2f, waited %.1f\n", txns[i].shared - t_pend,
           txns[i].shared - txns[i].start);
  }
  printf("\n");
}

/* ---- parent ---- */
static void make_db(void) {
  sqlite3 *db;
  unlink(DB);
  unlink(DB "-journal");
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;"
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
               " amount INTEGER);"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
               " WHERE i<2000) INSERT INTO orders SELECT i,"
               " 'customer-'||(i%97), 10+i%50 FROM n;",
               0, 0, 0);
  sqlite3_close(db);
}

static void run_once(int run, struct result *res) {
  pid_t pid[ROLES];
  int cmd_w[ROLES], ack_r[ROLES], rc;
  make_db();
  memset(logs, 0, sizeof(struct ev_log) * ROLES);
  *w_done_at = 0;
  for (int r = 0; r < ROLES; r++) {
    int c[2], a[2];
    if (pipe(c) || pipe(a)) exit(1);
    pid[r] = fork();
    if (pid[r] == 0) {
      close(c[1]), close(a[0]);
      child(r, c[0], a[1]);
    }
    close(c[0]), close(a[1]);
    cmd_w[r] = c[1], ack_r[r] = a[0];
  }
  for (int r = 0; r < ROLES; r++) /* every process has opened shop.db */
    if (read(ack_r[r], &rc, sizeof rc) != sizeof rc) exit(1);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  t0.tv_nsec += 5000000; /* start 5 ms from now */
  if (t0.tv_nsec >= 1000000000L) t0.tv_sec++, t0.tv_nsec -= 1000000000L;
  for (int r = 0; r < ROLES; r++)
    if (write(cmd_w[r], &t0, sizeof t0) != sizeof t0) exit(1);
  for (int r = 0; r < ROLES; r++) {
    if (read(ack_r[r], &rc, sizeof rc) != sizeof rc) exit(1);
    res->rc |= rc;
    waitpid(pid[r], 0, 0);
    close(cmd_w[r]), close(ack_r[r]);
  }
  analyze(res, run == 0);
}

static void stat_line(const char *name, double *v, const char *unit,
                      int prec) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp_dbl);
  printf("%-40s median %.*f%s, min-max %.*f-%.*f%s\n", name, prec,
         s[RUNS / 2], unit, prec, s[0], prec, s[RUNS - 1], unit);
}

/* ---- busy mode: W's COMMIT runs out of busy timeout ---- */
enum { B_R = 0, B_N = 1 };
static const char *lvl_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                 "EXCLUSIVE"};
static const char *txn_name[] = {"NONE", "READ", "WRITE"};

struct reply {
  int rc, xrc, lock, autocommit, txn, ev_from, ev_to;
  double ms;
  char row[32], err[32];
};

static void busy_child(int role, int timeout_ms, int cmd_r, int ack_w) {
  sqlite3 *db;
  char sql[64];
  sqlite3_open_v2(DB, &db, SQLITE_OPEN_READWRITE, 0);
  sqlite3_busy_timeout(db, timeout_ms);
  sqlite3_exec(db, "SELECT count(*) FROM sqlite_schema", 0, 0, 0);
  if (write(ack_w, &role, sizeof role) != sizeof role) _exit(2);
  my_role = role;
  while (read(cmd_r, sql, sizeof sql) == sizeof sql && sql[0]) {
    struct reply rp = {.ev_from = logs[role].n};
    sqlite3_stmt *st;
    double t = now_ms();
    sqlite3_prepare_v2(db, sql, -1, &st, 0);
    while ((rp.rc = sqlite3_step(st)) == SQLITE_ROW)
      for (int c = 0, k = 0; c < sqlite3_column_count(st); c++)
        k += snprintf(rp.row + k, sizeof rp.row - k, "%s%s", c ? " " : "",
                      (const char *)sqlite3_column_text(st, c));
    if (rp.rc == SQLITE_DONE) rp.rc = SQLITE_OK;
    rp.xrc = sqlite3_extended_errcode(db);
    if (rp.rc) snprintf(rp.err, sizeof rp.err, "%s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    rp.ms = now_ms() - t;
    rp.ev_to = logs[role].n;
    sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &rp.lock);
    rp.autocommit = sqlite3_get_autocommit(db);
    rp.txn = sqlite3_txn_state(db, "main");
    if (write(ack_w, &rp, sizeof rp) != sizeof rp) _exit(2);
  }
  my_role = -1;
  sqlite3_close(db);
  _exit(0);
}

static int b_cmd[ROLES], b_ack[ROLES];
static char trace[4096];
static int trace_n;

static struct reply step(int role, const char *sql) {
  char buf[64] = {0};
  struct reply rp;
  snprintf(buf, sizeof buf, "%s", sql);
  if (write(b_cmd[role], buf, sizeof buf) != sizeof buf) exit(1);
  if (read(b_ack[role], &rp, sizeof rp) != sizeof rp) exit(1);
  int n = trace_n, k = 0;
  char *p = trace + n;
  size_t left = sizeof trace - n;
#define OUT(...) (k += snprintf(p + k, left - k, __VA_ARGS__))
  OUT("%-2s %-53s rc %d", role == W ? "W" : role == B_R ? "R" : "N", sql,
      rp.rc);
  if (rp.rc) OUT(" (extended %d, \"%s\")", rp.xrc, rp.err);
  if (rp.row[0]) OUT(", row %s", rp.row);
  struct ev_log *lg = &logs[role];
  int last = -1, cnt = 0; /* the current run of equal xLock results */
  for (int i = rp.ev_from; i < rp.ev_to; i++) {
    struct ev *e = &lg->ev[i];
    int key = e->arg * 2 + (e->rc != 0);
    if (e->type == EV_LOCK && key == last) {
      cnt++;
      continue;
    }
    if ((e->type == EV_LOCK || e->type == EV_UNLOCK) && cnt > 1)
      OUT(" x%d", cnt);
    if (e->type == EV_LOCK) {
      OUT(", xLock(%s) %s", lvl_name[e->arg], e->rc ? "BUSY" : "ok");
      last = key, cnt = 1;
    } else if (e->type == EV_UNLOCK) {
      OUT(", xUnlock(%s)", lvl_name[e->arg]);
      last = -1, cnt = 0;
    }
  }
  if (cnt > 1) OUT(" x%d", cnt);
  int sleeps = 0;
  for (int i = rp.ev_from; i < rp.ev_to; i++)
    if (lg->ev[i].type == EV_SLEEP)
      OUT("%s %d", sleeps++ ? "" : ", sleeps", lg->ev[i].arg / 1000);
  if (sleeps) OUT(" ms");
  OUT("\n%-56s LOCKSTATE %d %s, autocommit %d, txn_state %d %s\n", "",
      rp.lock, lvl_name[rp.lock], rp.autocommit, rp.txn, txn_name[rp.txn]);
#undef OUT
  trace_n += k;
  return rp;
}

static double busy_once(int rollback) {
  const int roles[] = {B_R, W, B_N}, timeout[] = {5000, BUSY_W_MS, 0};
  pid_t pid[3];
  make_db();
  memset(logs, 0, sizeof(struct ev_log) * ROLES);
  trace_n = 0;
  for (int i = 0; i < 3; i++) {
    int c[2], a[2], r = roles[i];
    if (pipe(c) || pipe(a)) exit(1);
    pid[i] = fork();
    if (pid[i] == 0) {
      close(c[1]), close(a[0]);
      busy_child(r, timeout[i], c[0], a[1]);
    }
    close(c[0]), close(a[1]);
    b_cmd[r] = c[1], b_ack[r] = a[0];
  }
  for (int i = 0, r; i < 3; i++) /* every process has loaded the schema */
    if (read(b_ack[roles[i]], &r, sizeof r) != sizeof r) exit(1);
  step(B_R, "BEGIN");
  step(B_R, "SELECT sum(amount) FROM orders");
  step(W, "BEGIN IMMEDIATE");
  step(W, "UPDATE orders SET amount = amount + 1 WHERE id <= 100");
  double commit_ms = step(W, "COMMIT").ms;
  step(B_N, "SELECT count(*), sum(amount) FROM orders");
  if (rollback) {
    step(W, "ROLLBACK");
    step(B_N, "SELECT count(*), sum(amount) FROM orders");
    step(B_R, "COMMIT");
  } else {
    step(B_R, "COMMIT");
    step(B_N, "SELECT count(*), sum(amount) FROM orders");
    step(W, "COMMIT");
    step(B_N, "SELECT count(*), sum(amount) FROM orders");
  }
  for (int i = 0; i < 3; i++) close(b_cmd[roles[i]]), close(b_ack[roles[i]]);
  for (int i = 0; i < 3; i++) waitpid(pid[i], 0, 0);
  return commit_ms;
}

static int busy_case(void) {
  printf("SQLite %s, %s: 2000 orders, journal_mode DELETE; busy timeout:"
         " R 5000 ms, W %d ms, N 0 ms; %d runs per variant\n",
         sqlite3_libversion(), DB, BUSY_W_MS, RUNS);
  for (int rollback = 0; rollback < 2; rollback++) {
    static char first[sizeof trace];
    double ms[RUNS];
    int same = 0;
    for (int i = 0; i < RUNS; i++) {
      ms[i] = busy_once(rollback);
      if (i == 0) memcpy(first, trace, sizeof trace);
      same += strcmp(first, trace) == 0;
    }
    printf("\nvariant %s, run 1 (R old reader, W writer, N new reader):\n%s",
           rollback ? "rollback" : "commit", first);
    printf("runs with the same trace as run 1: %d/%d\n", same, RUNS);
    stat_line("W's failed COMMIT", ms, " ms", 1);
  }
  return 0;
}

int main(int argc, char **argv) {
  logs = mmap(0, sizeof(struct ev_log) * ROLES + sizeof(double),
              PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  w_done_at = (volatile double *)(logs + ROLES);
  shim_register();
  if (argc > 1 && strcmp(argv[1], "busy") == 0) return busy_case();
  printf("SQLite %s, %s: 2000 orders, journal_mode DELETE, %d readers"
         " (hold %d ms, start every %d ms, stop %d ms after W), W at %d ms,"
         " busy timeout 5000 ms, %d runs\n\n",
         sqlite3_libversion(), DB, READERS, HOLD_MS, STAGGER_MS, TAIL_MS,
         W_START_MS, RUNS);
  struct result res[RUNS];
  memset(res, 0, sizeof res);
  for (int i = 0; i < RUNS; i++) run_once(i, &res[i]);
  printf("times in ms; gap = largest hole in reader SHARED coverage before"
         " PENDING; held = readers holding SHARED at PENDING;\nlast = their"
         " last release after PENDING; EXCL = W's EXCLUSIVE after PENDING;"
         " refused = SHARED refusals in/outside W's PENDING+EXCLUSIVE\n");
  printf("run  rc  txns  spans    gap  held  last  EXCL  PENDING  EXCLUSIVE"
         "  syncs  sync_ms  COMMIT  W_sleeps  refused in/out  txns_refused"
         "  wait_med  wait_max\n");
  for (int i = 0; i < RUNS; i++) {
    struct result *r = &res[i];
    printf("%3d  %2d  %4d  %5d  %.3f  %4d  %4.1f  %4.1f  %7.1f  %9.1f  %5d"
           "  %7.1f  %6.1f  %8d  %8d/%-5d  %12d  %8.1f  %8.1f%s\n",
           i + 1, r->rc, r->txns, r->spans_before, r->max_gap, r->held_at_pend,
           r->last_release, r->excl_at, r->pending, r->exclusive, r->syncs,
           r->sync_ms, r->commit,
           r->w_sleeps, r->busy_in, r->busy_out, r->refused_txn, r->wait_med,
           r->wait_max, r->w_done_in_time ? "" : "  W did not finish");
  }
  double v[RUNS];
#define STAT(expr, name, unit, prec)                    \
  for (int i = 0; i < RUNS; i++) v[i] = res[i].expr;    \
  stat_line(name, v, unit, prec);
  printf("\n%d runs:\n", RUNS);
  STAT(commit, "W COMMIT", " ms", 1);
  STAT(pending, "W holds PENDING", " ms", 1);
  STAT(exclusive, "W holds EXCLUSIVE", " ms", 1);
  STAT(sync_ms, "fdatasync time in EXCLUSIVE", " ms", 1);
  STAT(exclusive - res[i].sync_ms, "EXCLUSIVE minus fdatasync time", " ms", 1);
  STAT(max_gap, "largest gap in reader coverage", " ms", 3);
  STAT(held_at_pend, "readers holding SHARED at PENDING", "", 0);
  STAT(last_release, "their last release, after PENDING", " ms", 1);
  STAT(excl_at - res[i].last_release, "last release -> W EXCLUSIVE", " ms", 1);
  STAT(busy_in, "SHARED refusals during PENDING+EXCLUSIVE", "", 0);
  STAT(busy_out, "SHARED refusals at other times", "", 0);
  STAT(refused_txn, "read transactions refused SHARED", "", 0);
  STAT(wait_med, "their wait, median of the run", " ms", 1);
  STAT(wait_max, "their wait, max of the run", " ms", 1);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d" " -f1-3 /proc/loadavg
# -> 2.91 3.45 3.39
gcc -O2 -Wall starve.c sqlite3.o -lpthread -lm -o starve
taskset -c 0,1,3,6,8,10 ./starve
# -> SQLite 3.53.4, shop.db: 2000 orders, journal_mode DELETE, 4 readers (hold 40 ms, start every 10 ms, stop 100 ms after W), W at 200 ms, busy timeout 5000 ms, 5 runs
# ->
# -> run 1, times in ms after W's PENDING (W got PENDING at t0 + 200.4 ms):
# -> W  COMMIT starts at t0 + 200.36, PENDING 0.00, EXCLUSIVE 33.33, releases 38.81, COMMIT returns 38.82
# -> W  fdatasync in EXCLUSIVE: 1.37 1.34 1.29 1.29 ms
# -> W  xLock(EXCLUSIVE) attempts: 0.0 1.1 3.1 8.2 18.3 33.3(ok)
# -> R1 SHARED spans near PENDING: [-119.8, -79.6] [-79.5, -39.3] [-39.3, 1.0] [54.4, 94.7] [94.7, 134.8]
# -> R2 SHARED spans near PENDING: [-109.7, -69.4] [-69.4, -29.2] [-29.2, 11.0] [44.4, 84.6] [84.7, 124.8]
# -> R3 SHARED spans near PENDING: [-99.8, -59.6] [-59.6, -19.4] [-19.3, 20.8] [39.1, 79.3] [79.4, 119.5]
# -> R4 SHARED spans near PENDING: [-89.8, -49.6] [-49.5, -9.2] [-9.2, 30.9] [39.2, 79.4] [79.4, 119.6]
# -> R1 txn refused: starts 1.00, 6 refusals, sleeps 1 2 5 10 15 20 ms, SHARED at 54.45, waited 53.4
# -> R2 txn refused: starts 11.02, 5 refusals, sleeps 1 2 5 10 15 ms, SHARED at 44.40, waited 33.4
# -> R3 txn refused: starts 20.83, 4 refusals, sleeps 1 2 5 10 ms, SHARED at 39.12, waited 18.3
# -> R4 txn refused: starts 30.94, 3 refusals, sleeps 1 2 5 ms, SHARED at 39.17, waited 8.2
# ->
# -> times in ms; gap = largest hole in reader SHARED coverage before PENDING; held = readers holding SHARED at PENDING;
# -> last = their last release after PENDING; EXCL = W's EXCLUSIVE after PENDING; refused = SHARED refusals in/outside W's PENDING+EXCLUSIVE
# -> run  rc  txns  spans    gap  held  last  EXCL  PENDING  EXCLUSIVE  syncs  sync_ms  COMMIT  W_sleeps  refused in/out  txns_refused  wait_med  wait_max
# ->   1   0    32     20  0.000     4  30.9  33.3     33.3        5.5      4      5.3    38.8         5        18/0                 4      33.4      53.4
# ->   2   0    32     20  0.000     4  30.8  33.4     33.4        7.1      4      6.9    40.5         5        20/0                 4      33.4      53.4
# ->   3   0    32     20  0.000     4  30.8  33.4     33.4        5.4      4      5.2    38.8         5        18/0                 4      33.5      53.4
# ->   4   0    32     20  0.000     4  30.7  33.3     33.3        6.4      4      6.2    39.7         5        20/0                 4      33.4      53.5
# ->   5   0    32     20  0.000     4  30.9  33.3     33.3        6.3      4      6.1    39.6         5        20/0                 4      33.3      53.4
# ->
# -> 5 runs:
# -> W COMMIT                                 median 39.6 ms, min-max 38.8-40.5 ms
# -> W holds PENDING                          median 33.3 ms, min-max 33.3-33.4 ms
# -> W holds EXCLUSIVE                        median 6.3 ms, min-max 5.4-7.1 ms
# -> fdatasync time in EXCLUSIVE              median 6.1 ms, min-max 5.2-6.9 ms
# -> EXCLUSIVE minus fdatasync time           median 0.2 ms, min-max 0.2-0.2 ms
# -> largest gap in reader coverage           median 0.000 ms, min-max 0.000-0.000 ms
# -> readers holding SHARED at PENDING        median 4, min-max 4-4
# -> their last release, after PENDING        median 30.8 ms, min-max 30.7-30.9 ms
# -> last release -> W EXCLUSIVE              median 2.5 ms, min-max 2.4-2.6 ms
# -> SHARED refusals during PENDING+EXCLUSIVE median 20, min-max 18-20
# -> SHARED refusals at other times           median 0, min-max 0-0
# -> read transactions refused SHARED         median 4, min-max 4-4
# -> their wait, median of the run            median 33.4 ms, min-max 33.3-33.5 ms
# -> their wait, max of the run               median 53.4 ms, min-max 53.4-53.5 ms
taskset -c 0,1,3,6,8,10 ./starve busy
# -> SQLite 3.53.4, shop.db: 2000 orders, journal_mode DELETE; busy timeout: R 5000 ms, W 30 ms, N 0 ms; 5 runs per variant
# ->
# -> variant commit, run 1 (R old reader, W writer, N new reader):
# -> R  BEGIN                                                 rc 0
# ->                                                          LOCKSTATE 0 NONE, autocommit 0, txn_state 0 NONE
# -> R  SELECT sum(amount) FROM orders                        rc 0, row 69000, xLock(SHARED) ok
# ->                                                          LOCKSTATE 1 SHARED, autocommit 0, txn_state 1 READ
# -> W  BEGIN IMMEDIATE                                       rc 0, xLock(SHARED) ok, xLock(RESERVED) ok
# ->                                                          LOCKSTATE 2 RESERVED, autocommit 0, txn_state 2 WRITE
# -> W  UPDATE orders SET amount = amount + 1 WHERE id <= 100 rc 0
# ->                                                          LOCKSTATE 2 RESERVED, autocommit 0, txn_state 2 WRITE
# -> W  COMMIT                                                rc 5 (extended 5, "database is locked"), xLock(EXCLUSIVE) BUSY x6, sleeps 1 2 5 10 12 ms
# ->                                                          LOCKSTATE 3 PENDING, autocommit 0, txn_state 2 WRITE
# -> N  SELECT count(*), sum(amount) FROM orders              rc 5 (extended 5, "database is locked"), xLock(SHARED) BUSY, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> R  COMMIT                                                rc 0, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> N  SELECT count(*), sum(amount) FROM orders              rc 5 (extended 5, "database is locked"), xLock(SHARED) BUSY, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> W  COMMIT                                                rc 0, xLock(EXCLUSIVE) ok, xUnlock(SHARED), xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> N  SELECT count(*), sum(amount) FROM orders              rc 0, row 2000 69100, xLock(SHARED) ok, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> runs with the same trace as run 1: 5/5
# -> W's failed COMMIT                        median 30.3 ms, min-max 30.3-30.3 ms
# ->
# -> variant rollback, run 1 (R old reader, W writer, N new reader):
# -> R  BEGIN                                                 rc 0
# ->                                                          LOCKSTATE 0 NONE, autocommit 0, txn_state 0 NONE
# -> R  SELECT sum(amount) FROM orders                        rc 0, row 69000, xLock(SHARED) ok
# ->                                                          LOCKSTATE 1 SHARED, autocommit 0, txn_state 1 READ
# -> W  BEGIN IMMEDIATE                                       rc 0, xLock(SHARED) ok, xLock(RESERVED) ok
# ->                                                          LOCKSTATE 2 RESERVED, autocommit 0, txn_state 2 WRITE
# -> W  UPDATE orders SET amount = amount + 1 WHERE id <= 100 rc 0
# ->                                                          LOCKSTATE 2 RESERVED, autocommit 0, txn_state 2 WRITE
# -> W  COMMIT                                                rc 5 (extended 5, "database is locked"), xLock(EXCLUSIVE) BUSY x6, sleeps 1 2 5 10 12 ms
# ->                                                          LOCKSTATE 3 PENDING, autocommit 0, txn_state 2 WRITE
# -> N  SELECT count(*), sum(amount) FROM orders              rc 5 (extended 5, "database is locked"), xLock(SHARED) BUSY, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> W  ROLLBACK                                              rc 0, xUnlock(SHARED), xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> N  SELECT count(*), sum(amount) FROM orders              rc 0, row 2000 69000, xLock(SHARED) ok, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> R  COMMIT                                                rc 0, xUnlock(NONE)
# ->                                                          LOCKSTATE 0 NONE, autocommit 1, txn_state 0 NONE
# -> runs with the same trace as run 1: 5/5
# -> W's failed COMMIT                        median 30.3 ms, min-max 30.3-30.3 ms
cut -d" " -f1-3 /proc/loadavg
# -> 2.91 3.45 3.39
```

</details>

- **Không lúc nào vắng reader.** Có 20 khoảng SHARED bắt đầu trước PENDING, mỗi reader 5 khoảng. Khoảng hở lớn nhất trong hợp của chúng, từ lúc reader đầu tiên lấy SHARED tới lúc W lên PENDING, là 0.000 ms ở cả 5 lần chạy. Mỗi transaction đọc dài khoảng 40.2 ms, và 4 reader lệch pha 10 ms. Một writer phải chờ lúc vắng reader, như ở SQLite 2, sẽ không ghi được trong 200 ms đo. Suy luận, lab không đo: lịch này lặp lại chừng nào reader còn chạy, nên writer kiểu đó chờ mãi.
- **Reader đang chạy xong dần, rồi W lên EXCLUSIVE.** Lúc W lên PENDING, cả 4 reader đang giữ SHARED (`held` = 4 ở 5/5 lần). Ở lần chạy 1, chúng bỏ SHARED ở 1.0, 11.0, 20.8 và 30.9 ms sau PENDING. Reader cuối bỏ SHARED ở trung vị 30.8 ms (min-max 30.7-30.9 ms). W thử lại ở các mốc 1, 3, 8, 18, 33 ms của busy handler, nên lần thử đầu tiên sau đó là mốc 33. W giữ PENDING 33.3 ms (min-max 33.3-33.4 ms) và lên EXCLUSIVE 2.5 ms sau reader cuối (min-max 2.4-2.6 ms). Con số 33 ms phụ thuộc pha của reader so với t = 200 ms, và pha này cố định nên 5 lần chạy giống nhau. Suy luận: với pha khác, reader cuối bỏ SHARED ở đâu đó trong 0-40.2 ms, và W lên EXCLUSIVE ở mốc kế tiếp trong 1, 3, 8, 18, 33, 53 ms.
- **Reader mới bị từ chối.** Mỗi reader, ngay khi xong transaction đang chạy, mở transaction mới và bị từ chối. Có đúng 4 transaction đọc bị từ chối ở 5/5 lần, mỗi reader một. Có 20 lần `xLock(SHARED)` bị từ chối (min-max 18-20), và 0 lần bị từ chối ngoài lúc W giữ PENDING hay EXCLUSIVE: RESERVED của `BEGIN IMMEDIATE` không chặn reader.
- **Reader chờ theo lịch ngủ của chính nó.** Reader được SHARED ở mốc đầu tiên của lịch của chính nó sau khi W bỏ lock. Ở lần chạy 1, W bỏ lock ở 38.81 ms sau PENDING. R4 mở transaction mới ở 30.94 ms và được SHARED ở mốc 8 của nó, lúc 39.17 ms. R3 mở ở 20.83 ms và được ở mốc 18, lúc 39.12 ms. R2 mở ở 11.02 ms và được ở mốc 33, lúc 44.40 ms. R1 mở ở 1.00 ms và bị từ chối 6 lần, lần cuối ở mốc 33 khi W còn giữ lock, nên chờ tới mốc 53: SHARED ở 54.45 ms. Trung vị thời gian chờ của mỗi lần chạy là 33.3-33.5 ms và lớn nhất 53.4-53.5 ms: mốc 33 và 53.
- **W giữ EXCLUSIVE 6.3 ms (min-max 5.4-7.1 ms), `COMMIT` 39.6 ms (min-max 38.8-40.5 ms).** EXCLUSIVE gồm 4 lần `fdatasync` như ở mục 3.1, và EXCLUSIVE trừ thời gian `fdatasync` là 0.2 ms (min-max 0.2-0.2 ms). `COMMIT` bằng PENDING 33.3 ms cộng EXCLUSIVE cộng vài chục µs.
- **`txns` 32** là số transaction đọc trong cả lần chạy, ở cả 5 lần. Số này phụ thuộc lúc W xong. **`rc` 0** nghĩa là mọi lời gọi SQL của mọi process trả `SQLITE_OK`: không reader nào hết busy timeout.
- **Ca lỗi: `COMMIT` hết busy timeout, W vẫn giữ PENDING.** Ở `./starve busy`, W gọi `xLock(EXCLUSIVE)` 6 lần, lần nào cũng `BUSY`, và ngủ 1, 2, 5, 10, 12 ms. Giấc thứ năm bị cắt từ 15 xuống 12 ms để tổng không vượt 30 ms ([`main.c` dòng 1754-1756](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1754-L1756)). `COMMIT` trả rc 5 sau 30.3 ms, nhưng W vẫn ở `3 PENDING`, `autocommit 0`, `txn_state 2 WRITE`. `unixLock()` chỉ nâng mức lock khi lấy được dải SHARED ([`os_unix.c` dòng 2085-2088](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2085-L2088)), và không thả byte PENDING đã lấy ở bước trước. Chương trình của `COMMIT` chỉ có opcode `OP_AutoCommit` ([`build.c` dòng 5293-5296](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L5293-L5296)), nên được đánh dấu `readOnly` ([`vdbeaux.c` dòng 878](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L878)). Với chương trình như vậy, `sqlite3VdbeHalt()` trả `SQLITE_BUSY` mà không rollback ([dòng 3423-3425](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3423-L3425)), và `OP_AutoCommit` đặt lại cờ autocommit để transaction còn mở ([`vdbe.c` dòng 4042-4046](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4042-L4046)). [lang_transaction.html mục 2.3](https://www.sqlite.org/lang_transaction.html#implicit_versus_explicit_transactions) viết: *"When COMMIT fails in this way, the transaction remains active and the COMMIT can be retried later after the reader has had a chance to clear."*
- **Reader mới vẫn bị chặn, kể cả khi reader cũ đã xong.** N với busy timeout 0 nhận rc 5 cả trước lẫn sau khi R `COMMIT`, vì W còn giữ write lock trên byte PENDING. Ở biến thể `commit`, `COMMIT` lần hai của W lấy được EXCLUSIVE ngay ở lần `xLock` đầu, rồi N đọc `2000 69100`. Ở biến thể `rollback`, W `ROLLBACK` ngay trong lúc R còn giữ SHARED. `xUnlock(SHARED)` thả byte PENDING và RESERVED ([`os_unix.c` dòng 2228-2233](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2228-L2233)), và N đọc được ngay `2000 69000`: `UPDATE` bị huỷ. Mỗi biến thể cho cùng một trace ở 5/5 lần.

> PENDING giới hạn thời gian writer chờ reader: không quá transaction đọc dài nhất đang chạy, làm tròn lên mốc kế tiếp của lịch ngủ. Nó không giới hạn thời gian reader chờ writer. `COMMIT` lỗi `SQLITE_BUSY` cũng không thả PENDING: reader mới bị chặn cho tới khi ứng dụng `COMMIT` lại thành công hay `ROLLBACK`.

### 3.3. Thông lượng khi writer ghi liên tục

PENDING bảo vệ writer, nhưng không bảo vệ reader. Khi writer commit liên tục, mỗi commit giữ PENDING rồi EXCLUSIVE suốt thời gian sync. Reader chỉ lấy được SHARED trong khe giữa hai commit.

Chương trình dưới đây chạy một writer và ba reader trên `shop.db`, mỗi bên một process ghim trên một P-core riêng. `orders` ban đầu có 30000 dòng của 1000 khách hàng, với index trên `customer_id`. Writer lặp `INSERT` một dòng mỗi transaction, ở autocommit. Reader lặp `SELECT count(*), sum(amount) FROM orders WHERE customer_id = ?` với khách hàng ngẫu nhiên. Mọi connection có busy timeout 5000 ms. Mỗi lần chạy có 500 ms làm nóng rồi cửa sổ đo 2000 ms, và chỉ tính thao tác bắt đầu trong cửa sổ. Ba cấu hình là `DELETE` + `FULL`, WAL + `FULL` và WAL + `NORMAL`, mỗi cấu hình 5 lần chạy. Một VFS shim bọc `xLock`, `xUnlock`, `xSync`, `xShmLock`, `xSleep`, `xRead`, và `strace` đếm `fdatasync` thật trong 300 commit của writer chạy một mình. Chương trình cũng ghi dòng thời gian của hai câu đọc ở `DELETE`: câu chậm nhất, và câu nhanh nhất trong những câu phải gọi busy handler. Mục này đọc phần `DELETE` của Output, mục 4.2 đọc phần WAL.

<details>
<summary>Code</summary>

```c
/* rwmix.c: throughput and latency of one writer and three readers on one
 * shop.db (SQLite 3.53.4), in three configurations:
 *   journal_mode=DELETE + synchronous=FULL
 *   journal_mode=WAL    + synchronous=FULL
 *   journal_mode=WAL    + synchronous=NORMAL
 *
 * One writer process loops "INSERT INTO orders ..." in autocommit (one row
 * per transaction). Three reader processes loop "SELECT count(*),
 * sum(amount) FROM orders WHERE customer_id = ?" in autocommit, customer_id
 * random in 1..1000. All four start on one write to a pipe, run a 500 ms
 * warm-up and then a 2000 ms measured window; only operations that start
 * inside the window count. Each process pins itself to one CPU of the set
 * given by taskset (writer first). Each configuration runs RUNS times,
 * every run on a fresh copy of the same seed database. Every connection
 * calls sqlite3_busy_timeout(db, 5000).
 *
 * Instruments (timestamps from CLOCK_MONOTONIC, one clock for all processes):
 *   - a VFS shim over the unix VFS records, on the database file, the first
 *     xLock(EXCLUSIVE) of a commit (the unix VFS takes PENDING there), its
 *     success (EXCLUSIVE) and xUnlock(SHARED); every xSync (file, start,
 *     end); xShmLock on the WAL WRITE lock (slot 0); every xSleep and, for a
 *     reader, the xLock(SHARED) retry after it; and the time a reader
 *     spends in xRead;
 *   - each read also records its thread CPU time (CLOCK_THREAD_CPUTIME_ID);
 *   - the unix "openDirectory" system call is replaced by a counter: each
 *     call is one directory fsync inside unixSync();
 *   - the busy handler that sqlite3_busy_timeout() installs
 *     (sqliteDefaultBusyCallback) is wrapped by a counter that calls it;
 *   - the wal hook that wal_autocheckpoint installs (sqlite3WalDefaultHook)
 *     is wrapped by a recorder that calls it with the same threshold and
 *     then reads mxFrame and nBackfill from the wal-index.
 * The report goes to stdout. slowest.txt gets two timelines for DELETE: the
 * slowest read, and the fastest read that called the busy handler and got
 * SHARED while the writer still ran. "./rwmix sync <mode> <sync> <n>" runs
 * only the writer for n commits, between two getppid() calls that mark the
 * range for strace.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall rwmix.c -lpthread -lm -o rwmix
 *   taskset -c 1,3,6,8 ./rwmix
 */
#define _GNU_SOURCE
#include <sched.h>
#include "sqlite3.c"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RUNS 5
#define READERS 3
#define WARM_NS 500000000LL
#define WIN_NS 2000000000LL
#define SEED_ROWS 30000
#define CUSTOMERS 1000
#define BUSY_MS 5000
#define MAX_COMMITS 600000
#define MAX_READS 300000
#define MAX_SLEEPS 200000
#define MAX_SYNC 6
#define DB "shop.db"
#define SEED "seed.db"

enum { K_DB, K_JRNL, K_WAL, K_OTHER };
static const char *kind_name[] = {"db", "journal", "wal", "other"};

struct commit_rec {
  int64_t t0, t1;          /* sqlite3_step() of the INSERT */
  int64_t t_pend, t_excl;  /* first xLock(EXCLUSIVE), its success */
  int64_t t_shared;        /* xUnlock(SHARED) after the commit */
  int64_t t_wlock, t_wfree;/* WAL WRITE lock taken, released */
  int64_t t_ck0, t_ck1;    /* checkpoint run by the wal hook */
  int nsync, ndir, nbusy, nframe, ck_backfill, ck_mx;
  int64_t sync_t0[MAX_SYNC], sync_t1[MAX_SYNC];
  char sync_kind[MAX_SYNC];
};

struct read_rec {
  int64_t t0, t1, cpu_ns, xread_ns;
  int nbusy, nsleep, nwal_sleep, nxread, err;
};

struct sleep_rec {
  int64_t t0, t1, t_try; /* sleep, next xLock(SHARED) attempt of the read */
  int req_us, busy_count, op, try_rc;
};

struct proc_area { /* one per process, in shared memory */
  int nops, nsleeps, cpu, errs;
  int64_t xsync_total, dir_total;
  struct sleep_rec sleeps[MAX_SLEEPS];
};

static struct commit_rec *commits;           /* shared, writer */
static struct read_rec *reads[READERS];      /* shared, one per reader */
static struct proc_area *areas[READERS + 1]; /* 0 = writer */

/* per-process state used by the shim */
static struct proc_area *me;
static struct commit_rec *cur_c;
static struct read_rec *cur_r;
static int cur_op, in_busy;

static int64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
static int64_t cpu_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* ---------------- VFS shim over the unix VFS ---------------- */
static sqlite3_vfs *unix_vfs;
static sqlite3_vfs shim_vfs;
static sqlite3_io_methods shim_io;
static int (*real_open_dir)(const char *, int *);

struct shim_file {
  sqlite3_file base;
  sqlite3_file *real;
  int kind;
};
#define REAL(f) (((struct shim_file *)(f))->real)
#define KIND(f) (((struct shim_file *)(f))->kind)

static int sh_close(sqlite3_file *f) { return REAL(f)->pMethods->xClose(REAL(f)); }
static int sh_read(sqlite3_file *f, void *b, int n, sqlite3_int64 o) {
  int64_t t0;
  int rc;
  if (!cur_r) return REAL(f)->pMethods->xRead(REAL(f), b, n, o);
  t0 = now_ns();
  rc = REAL(f)->pMethods->xRead(REAL(f), b, n, o);
  cur_r->xread_ns += now_ns() - t0;
  cur_r->nxread++;
  return rc;
}
static int sh_write(sqlite3_file *f, const void *b, int n, sqlite3_int64 o) {
  return REAL(f)->pMethods->xWrite(REAL(f), b, n, o);
}
static int sh_truncate(sqlite3_file *f, sqlite3_int64 n) {
  return REAL(f)->pMethods->xTruncate(REAL(f), n);
}
static int sh_sync(sqlite3_file *f, int flags) {
  int64_t t0 = now_ns();
  int rc = REAL(f)->pMethods->xSync(REAL(f), flags);
  int64_t t1 = now_ns();
  if (me) me->xsync_total++;
  if (cur_c) {
    if (cur_c->nsync < MAX_SYNC) {
      cur_c->sync_t0[cur_c->nsync] = t0;
      cur_c->sync_t1[cur_c->nsync] = t1;
      cur_c->sync_kind[cur_c->nsync] = (char)KIND(f);
    }
    cur_c->nsync++;
  }
  return rc;
}
static int sh_size(sqlite3_file *f, sqlite3_int64 *p) {
  return REAL(f)->pMethods->xFileSize(REAL(f), p);
}
static int sh_lock(sqlite3_file *f, int lvl) {
  int64_t t = now_ns();
  int rc = REAL(f)->pMethods->xLock(REAL(f), lvl);
  if (cur_r && KIND(f) == K_DB && lvl == SQLITE_LOCK_SHARED && me->nsleeps &&
      me->sleeps[me->nsleeps - 1].op == cur_op && !me->sleeps[me->nsleeps - 1].t_try) {
    me->sleeps[me->nsleeps - 1].t_try = t;
    me->sleeps[me->nsleeps - 1].try_rc = rc;
  }
  if (cur_c && KIND(f) == K_DB && lvl == SQLITE_LOCK_EXCLUSIVE) {
    if (!cur_c->t_pend) cur_c->t_pend = t;
    if (rc == SQLITE_OK) cur_c->t_excl = now_ns();
  }
  return rc;
}
static int sh_unlock(sqlite3_file *f, int lvl) {
  int rc = REAL(f)->pMethods->xUnlock(REAL(f), lvl);
  if (cur_c && KIND(f) == K_DB && lvl == SQLITE_LOCK_SHARED && cur_c->t_excl &&
      !cur_c->t_shared)
    cur_c->t_shared = now_ns();
  return rc;
}
static int sh_check(sqlite3_file *f, int *p) {
  return REAL(f)->pMethods->xCheckReservedLock(REAL(f), p);
}
static int sh_fcntl(sqlite3_file *f, int op, void *a) {
  return REAL(f)->pMethods->xFileControl(REAL(f), op, a);
}
static int sh_sector(sqlite3_file *f) { return REAL(f)->pMethods->xSectorSize(REAL(f)); }
static int sh_devchar(sqlite3_file *f) {
  return REAL(f)->pMethods->xDeviceCharacteristics(REAL(f));
}
static int sh_shm_map(sqlite3_file *f, int i, int sz, int ext, void volatile **pp) {
  return REAL(f)->pMethods->xShmMap(REAL(f), i, sz, ext, pp);
}
static int sh_shm_lock(sqlite3_file *f, int ofst, int n, int flags) {
  int rc = REAL(f)->pMethods->xShmLock(REAL(f), ofst, n, flags);
  if (cur_c && ofst == 0 && n == 1 && (flags & SQLITE_SHM_EXCLUSIVE)) {
    if ((flags & SQLITE_SHM_LOCK) && rc == SQLITE_OK && !cur_c->t_wlock)
      cur_c->t_wlock = now_ns();
    if (flags & SQLITE_SHM_UNLOCK) cur_c->t_wfree = now_ns();
  }
  return rc;
}
static void sh_shm_barrier(sqlite3_file *f) { REAL(f)->pMethods->xShmBarrier(REAL(f)); }
static int sh_shm_unmap(sqlite3_file *f, int del) {
  return REAL(f)->pMethods->xShmUnmap(REAL(f), del);
}
static int sh_fetch(sqlite3_file *f, sqlite3_int64 o, int n, void **pp) {
  return REAL(f)->pMethods->xFetch(REAL(f), o, n, pp);
}
static int sh_unfetch(sqlite3_file *f, sqlite3_int64 o, void *p) {
  return REAL(f)->pMethods->xUnfetch(REAL(f), o, p);
}

static int sh_open(sqlite3_vfs *v, const char *name, sqlite3_file *f, int flags,
                   int *out) {
  struct shim_file *p = (struct shim_file *)f;
  int rc;
  p->real = (sqlite3_file *)&p[1];
  if (flags & SQLITE_OPEN_MAIN_DB) p->kind = K_DB;
  else if (flags & SQLITE_OPEN_MAIN_JOURNAL) p->kind = K_JRNL;
  else if (flags & SQLITE_OPEN_WAL) p->kind = K_WAL;
  else p->kind = K_OTHER;
  rc = unix_vfs->xOpen(unix_vfs, name, p->real, flags, out);
  p->base.pMethods = p->real->pMethods ? &shim_io : 0;
  return rc;
}
static int sh_delete(sqlite3_vfs *v, const char *n, int d) {
  return unix_vfs->xDelete(unix_vfs, n, d);
}
static int sh_access(sqlite3_vfs *v, const char *n, int fl, int *o) {
  return unix_vfs->xAccess(unix_vfs, n, fl, o);
}
static int sh_full(sqlite3_vfs *v, const char *n, int sz, char *o) {
  return unix_vfs->xFullPathname(unix_vfs, n, sz, o);
}
static int sh_rand(sqlite3_vfs *v, int n, char *o) {
  return unix_vfs->xRandomness(unix_vfs, n, o);
}
static int sh_sleep(sqlite3_vfs *v, int us) {
  int64_t t0 = now_ns();
  int rc = unix_vfs->xSleep(unix_vfs, us);
  int64_t t1 = now_ns();
  if (me && me->nsleeps < MAX_SLEEPS) {
    struct sleep_rec *s = &me->sleeps[me->nsleeps++];
    s->t0 = t0;
    s->t1 = t1;
    s->req_us = us;
    s->busy_count = in_busy ? in_busy - 1 : -1;
    s->op = cur_op;
    s->t_try = 0;
  }
  if (cur_r) {
    cur_r->nsleep++;
    if (!in_busy) cur_r->nwal_sleep++;
  }
  return rc;
}
static int sh_time(sqlite3_vfs *v, double *o) {
  return unix_vfs->xCurrentTime(unix_vfs, o);
}
static int sh_lasterr(sqlite3_vfs *v, int n, char *o) {
  return unix_vfs->xGetLastError(unix_vfs, n, o);
}
static int sh_time64(sqlite3_vfs *v, sqlite3_int64 *o) {
  return unix_vfs->xCurrentTimeInt64(unix_vfs, o);
}
static int count_open_dir(const char *name, int *fd) {
  if (me) me->dir_total++;
  if (cur_c) cur_c->ndir++;
  return real_open_dir(name, fd);
}

static void shim_install(void) {
  unix_vfs = sqlite3_vfs_find("unix");
  real_open_dir = (int (*)(const char *, int *))unix_vfs->xGetSystemCall(
      unix_vfs, "openDirectory");
  unix_vfs->xSetSystemCall(unix_vfs, "openDirectory",
                           (sqlite3_syscall_ptr)count_open_dir);
  shim_io = (sqlite3_io_methods){3, sh_close, sh_read, sh_write, sh_truncate,
                                 sh_sync, sh_size, sh_lock, sh_unlock, sh_check,
                                 sh_fcntl, sh_sector, sh_devchar, sh_shm_map,
                                 sh_shm_lock, sh_shm_barrier, sh_shm_unmap,
                                 sh_fetch, sh_unfetch};
  shim_vfs = *unix_vfs;
  shim_vfs.iVersion = 2;
  shim_vfs.szOsFile = (int)sizeof(struct shim_file) + unix_vfs->szOsFile;
  shim_vfs.zName = "shim";
  shim_vfs.pNext = 0;
  shim_vfs.xOpen = sh_open;
  shim_vfs.xDelete = sh_delete;
  shim_vfs.xAccess = sh_access;
  shim_vfs.xFullPathname = sh_full;
  shim_vfs.xDlOpen = 0;
  shim_vfs.xDlError = 0;
  shim_vfs.xDlSym = 0;
  shim_vfs.xDlClose = 0;
  shim_vfs.xRandomness = sh_rand;
  shim_vfs.xSleep = sh_sleep;
  shim_vfs.xCurrentTime = sh_time;
  shim_vfs.xGetLastError = sh_lasterr;
  shim_vfs.xCurrentTimeInt64 = sh_time64;
  sqlite3_vfs_register(&shim_vfs, 1);
}

/* ---------------- wrappers around the installed callbacks ---------------- */
static int count_busy(void *arg, int count) {
  int rc;
  if (cur_c) cur_c->nbusy++;
  if (cur_r) cur_r->nbusy++;
  in_busy = count + 1;
  rc = sqliteDefaultBusyCallback(arg, count);
  in_busy = 0;
  return rc;
}

static int count_wal_hook(void *arg, sqlite3 *db, const char *zdb, int nframe) {
  int rc;
  if (cur_c) {
    cur_c->nframe = nframe;
    if (nframe >= SQLITE_PTR_TO_INT(arg)) cur_c->t_ck0 = now_ns();
  }
  rc = sqlite3WalDefaultHook(arg, db, zdb, nframe);
  if (cur_c && cur_c->t_ck0) {
    Wal *wal = sqlite3BtreePager(db->aDb[0].pBt)->pWal;
    cur_c->t_ck1 = now_ns();
    cur_c->ck_backfill = (int)walCkptInfo(wal)->nBackfill;
    cur_c->ck_mx = (int)walIndexHdr(wal)->mxFrame;
  }
  return rc;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, db ? sqlite3_errmsg(db) : "?");
  exit(1);
}

static sqlite3 *open_db(const char *sync) {
  sqlite3 *db;
  char sql[64];
  if (sqlite3_open(DB, &db) != SQLITE_OK) die(db, "open");
  sqlite3_busy_timeout(db, BUSY_MS);
  db->busyHandler.xBusyHandler = count_busy; /* same handler, counted */
  sqlite3_wal_hook(db, count_wal_hook, db->pWalArg);
  snprintf(sql, sizeof sql, "PRAGMA synchronous=%s", sync);
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(db, sql);
  return db;
}

/* ---------------- seed and per-run copy ---------------- */
static void make_seed(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  unsigned seed = 42;
  unlink(SEED);
  if (sqlite3_open(SEED, &db) != SQLITE_OK) die(db, "seed");
  sqlite3_exec(db,
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer_id INTEGER "
               "NOT NULL, amount INTEGER NOT NULL, created_at INTEGER NOT NULL);"
               "CREATE INDEX orders_customer ON orders(customer_id);BEGIN",
               0, 0, 0);
  sqlite3_prepare_v2(db,
                     "INSERT INTO orders(customer_id, amount, created_at) "
                     "VALUES (?, ?, ?)",
                     -1, &st, 0);
  for (int i = 0; i < SEED_ROWS; i++) {
    sqlite3_bind_int(st, 1, 1 + rand_r(&seed) % CUSTOMERS);
    sqlite3_bind_int(st, 2, 100 + rand_r(&seed) % 100000);
    sqlite3_bind_int64(st, 3, 1765000000LL + i);
    if (sqlite3_step(st) != SQLITE_DONE) die(db, "seed insert");
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  sqlite3_exec(db, "COMMIT", 0, 0, 0);
  sqlite3_close(db);
}

static void copy_file(const char *from, const char *to) {
  char buf[65536];
  ssize_t n;
  int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (in < 0 || out < 0) exit(1);
  while ((n = read(in, buf, sizeof buf)) > 0)
    if (write(out, buf, n) != n) exit(1);
  close(in);
  close(out);
}

static void fresh_db(const char *mode) {
  sqlite3 *db;
  char sql[64];
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  copy_file(SEED, DB);
  if (sqlite3_open(DB, &db) != SQLITE_OK) die(db, "fresh");
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(db, sql);
  sqlite3_close(db);
}

/* ---------------- worker processes ---------------- */
static void pin_to(int idx) {
  cpu_set_t all, one;
  int n = 0;
  sched_getaffinity(0, sizeof all, &all);
  CPU_ZERO(&one);
  for (int c = 0; c < CPU_SETSIZE; c++)
    if (CPU_ISSET(c, &all) && n++ == idx) {
      CPU_SET(c, &one);
      break;
    }
  if (CPU_COUNT(&one)) sched_setaffinity(0, sizeof one, &one);
}

static void worker(int r, const char *sync, int ready_w, int go_r, unsigned seed) {
  sqlite3 *db;
  sqlite3_stmt *st;
  int64_t t_start, w1;
  int n = 0;
  me = areas[r];
  me->nops = me->nsleeps = me->errs = 0;
  me->xsync_total = me->dir_total = 0;
  pin_to(r);
  db = open_db(sync);
  if (sqlite3_prepare_v2(db,
                         r == 0 ? "INSERT INTO orders(customer_id, amount, "
                                  "created_at) VALUES (?, ?, ?)"
                                : "SELECT count(*), sum(amount) FROM orders "
                                  "WHERE customer_id = ?",
                         -1, &st, 0) != SQLITE_OK)
    die(db, "prepare");
  if (write(ready_w, "r", 1) != 1 ||
      read(go_r, &t_start, sizeof t_start) != sizeof t_start)
    exit(1);
  w1 = t_start + WARM_NS + WIN_NS;
  while (now_ns() < w1) {
    int rc;
    cur_op = n;
    if (r == 0) {
      if (n >= MAX_COMMITS) break;
      cur_c = &commits[n];
      memset(cur_c, 0, sizeof *cur_c);
      sqlite3_bind_int(st, 1, 1 + rand_r(&seed) % CUSTOMERS);
      sqlite3_bind_int(st, 2, 100 + rand_r(&seed) % 100000);
      sqlite3_bind_int64(st, 3, 1766000000LL + n);
      cur_c->t0 = now_ns();
      rc = sqlite3_step(st);
      cur_c->t1 = now_ns();
      if (rc != SQLITE_DONE) me->errs++;
      sqlite3_reset(st);
      cur_c = 0;
    } else {
      int64_t c0;
      if (n >= MAX_READS) break;
      cur_r = &reads[r - 1][n];
      memset(cur_r, 0, sizeof *cur_r);
      sqlite3_bind_int(st, 1, 1 + rand_r(&seed) % CUSTOMERS);
      c0 = cpu_ns();
      cur_r->t0 = now_ns();
      while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
      }
      sqlite3_reset(st);
      cur_r->t1 = now_ns();
      cur_r->cpu_ns = cpu_ns() - c0;
      if (rc != SQLITE_DONE) {
        cur_r->err = 1;
        me->errs++;
      }
      cur_r = 0;
    }
    n++;
  }
  me->nops = n;
  me->cpu = sched_getcpu();
  sqlite3_finalize(st);
  sqlite3_close(db);
  exit(0);
}

/* ---------------- statistics ---------------- */
static int cmp_i64(const void *a, const void *b) {
  int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
  return (x > y) - (x < y);
}
static int cmp_dbl(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}
/* on sorted v[0..n-1]: median and p99 (nearest rank) */
static double q_med(int64_t *v, int n) {
  return n ? (n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0) : 0;
}
static double q_p99(int64_t *v, int n) {
  int k = (int)ceil(0.99 * n) - 1;
  return n ? v[k < 0 ? 0 : k] : 0;
}

enum {
  M_COMMITS, M_CP50, M_CP99, M_CMAX, M_ROWS,
  M_READS, M_RP50, M_RP99, M_RMAX, M_BLOCKED, M_BUSYREADS, M_SLEEPS,
  M_WALSLEEPS, M_XREAD,
  M_PEND50, M_PENDMAX, M_EXCL50, M_EXCLMAX, M_PEBUSY, M_GAP50, M_GAPMAX, M_DUTY,
  M_S0, M_S1, M_S2,
  M_WR50, M_WRMAX, M_WSHARE, M_CKPT, M_CKFULL, M_CKMAX, M_RESTART, M_CYCLE, M_MAXFRAME,
  NM
};
static const char *m_name[NM] = {
  "commits/s", "commit p50 us", "commit p99 us", "commit max us", "orders at end",
  "reads/s", "read p50 us", "read p99 us", "read max us",
  "readers blocked all window", "reads that called busy", "reader sleeps",
  "reader WAL-retry sleeps", "xRead calls per read",
  "PENDING wait p50 us", "PENDING wait max us", "EXCLUSIVE hold p50 us",
  "EXCLUSIVE hold max us", "commits that called busy", "gap to next PENDING p50 us",
  "gap to next PENDING max us",
  "PENDING+EXCL share %",
  "xSync 1 p50 us", "xSync 2 p50 us", "xSync 3 p50 us",
  "WRITE hold p50 us", "WRITE hold max us", "WRITE lock share %", "checkpoints",
  "ckpt all backfilled",
  "checkpoint max us", "WAL restarts", "commits per restart", "max frames in WAL"};

struct cfg {
  const char *label, *mode, *sync;
  double m[RUNS][NM];
  long hist[3][8];          /* [plain, checkpoint, restart][xSync count] */
  long dir_hist[4];         /* directory fsyncs per commit */
  long wake[3], wake_ok[3]; /* reader retries: in PENDING+EXCL, gap, writer done */
  long late_reads, win_reads;
  long fhist[10];           /* WAL frames added per commit */
  long ws[4];               /* reader WAL-retry sleeps: all, in checkpoint,
                               in WRITE lock, in restart commit */
  int64_t ws_max, ws_req_min, ws_req_max;
  double slow_us, gap_us;
  char slow[65536]; /* timeline of the slowest read */
  char gap[65536];  /* timeline of the fastest read that called busy */
  char gap_list[4096], odd[256];
  int gap_len, odd_len;
  char line[RUNS][256];
};

static int64_t *tmp;

struct ev {
  int64_t t;
  char text[160];
};
static int cmp_ev(const void *a, const void *b) {
  return cmp_i64(&((const struct ev *)a)->t, &((const struct ev *)b)->t);
}

/* index of the commit whose [t_pend, t_shared] holds t, -1 if none */
static int commit_at(int nc, int64_t t) {
  int lo = 0, hi = nc - 1, k = -1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (commits[mid].t_pend && commits[mid].t_pend <= t) {
      k = mid;
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  return k >= 0 && commits[k].t_shared >= t ? k : -1;
}

/* index of the commit whose sqlite3_step() [t0, t1] holds t, -1 if none */
static int commit_by_time(int nc, int64_t t) {
  int lo = 0, hi = nc - 1, k = -1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (commits[mid].t0 <= t) {
      k = mid;
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  return k >= 0 && commits[k].t1 >= t ? k : -1;
}

/* timeline of one read against the writer's commits, t relative to read start */
static void timeline(char *buf, int cap, int rdr, int op, int run, int nc) {
  static struct ev ev[2000];
  struct read_rec *rr = &reads[rdr][op];
  struct proc_area *ra = areas[rdr + 1], *wa = areas[0];
  int ne = 0, len = 0, nov = 0;
  int64_t t0 = rr->t0, pe_sum = 0, w_last = commits[nc - 1].t1, req = 0, slept = 0;
  for (int i = 0; i < ra->nsleeps && ne < 1990; i++) {
    struct sleep_rec *s = &ra->sleeps[i];
    if (s->op != op) continue;
    req += s->req_us;
    slept += s->t1 - s->t0;
    ev[ne].t = s->t0;
    snprintf(ev[ne++].text, 160, "R busy call %d: sleep %d us, xLock(SHARED) at %.0f %s",
             s->busy_count, s->req_us, (s->t_try - t0) / 1000.0,
             s->try_rc == SQLITE_OK ? "OK" : "BUSY");
  }
  for (int i = 0; i < nc && ne < 1990; i++) {
    struct commit_rec *k = &commits[i];
    int l = 0;
    if (!k->t_pend || k->t_shared < t0 || k->t_pend > rr->t1) continue;
    nov++;
    pe_sum += k->t_shared - k->t_pend;
    ev[ne].t = k->t_pend;
    l = snprintf(ev[ne].text, 160, "W commit %d: PENDING, EXCLUSIVE at %.0f, xSync", i,
                 (k->t_excl - t0) / 1000.0);
    for (int j = 0; j < k->nsync && j < MAX_SYNC; j++)
      l += snprintf(ev[ne].text + l, 160 - l, " %s %ld", kind_name[(int)k->sync_kind[j]],
                    (long)((k->sync_t1[j] - k->sync_t0[j]) / 1000));
    snprintf(ev[ne].text + l, 160 - l, " us, SHARED at %.0f (P+E %ld us)",
             (k->t_shared - t0) / 1000.0, (long)((k->t_shared - k->t_pend) / 1000));
    ne++;
  }
  for (int i = 0; i < wa->nsleeps && ne < 1990; i++) {
    struct sleep_rec *s = &wa->sleeps[i];
    if (s->t1 < t0 || s->t0 > rr->t1) continue;
    ev[ne].t = s->t0;
    snprintf(ev[ne++].text, 160, "W commit %d busy call %d: sleep %d us", s->op,
             s->busy_count, s->req_us);
  }
  if (w_last <= rr->t1) {
    ev[ne].t = w_last;
    snprintf(ev[ne++].text, 160, "W last commit returns, writer stops");
  }
  ev[ne].t = rr->t1;
  snprintf(ev[ne++].text, 160, "R read returns");
  qsort(ev, ne, sizeof ev[0], cmp_ev);
  len += snprintf(buf + len, cap - len,
                  "read: run %d, reader %d, %ld us, busy calls %d, "
                  "sleeps %d (asked %ld us, slept %ld us), overlapping commits %d, "
                  "their PENDING+EXCLUSIVE sum %ld us\n",
                  run + 1, rdr + 1, (long)((rr->t1 - rr->t0) / 1000), rr->nbusy,
                  rr->nsleep, (long)req, (long)(slept / 1000), nov, (long)(pe_sum / 1000));
  for (int i = 0; i < ne && len < cap - 200; i++)
    len += snprintf(buf + len, cap - len, "%9.0f  %s\n", (ev[i].t - t0) / 1000.0,
                    ev[i].text);
}

static void analyse(struct cfg *c, int run, int64_t t_start) {
  int64_t w0 = t_start + WARM_NS, w1 = w0 + WIN_NS;
  double *m = c->m[run];
  int n = 0, nc = areas[0]->nops, last_restart = -1, ncyc = 0, slow_op = -1;
  int slow_rdr = 0, wal = !strcmp(c->mode, "WAL");
  int64_t cyc[256], pe = 0, w_last = nc ? commits[nc - 1].t1 : 0;
  struct commit_rec *mx = 0;
  memset(m, 0, sizeof c->m[run]);
  /* writer */
  for (int i = 0; i < nc; i++) {
    struct commit_rec *r = &commits[i];
    int restart = wal && i > 0 && r->nframe < commits[i - 1].nframe;
    int kind = r->t_ck0 ? 1 : restart ? 2 : 0;
    if (restart) {
      if (last_restart >= 0 && r->t0 >= w0 && r->t0 < w1 && ncyc < 256)
        cyc[ncyc++] = i - last_restart;
      last_restart = i;
      if (r->t0 >= w0 && r->t0 < w1) m[M_RESTART]++;
    }
    if (r->t0 < w0 || r->t0 >= w1) continue;
    tmp[n++] = r->t1 - r->t0;
    if (!mx || r->t1 - r->t0 > mx->t1 - mx->t0) mx = r;
    c->hist[kind][r->nsync < 7 ? r->nsync : 7]++;
    c->dir_hist[r->ndir < 3 ? r->ndir : 3]++;
    if (r->nbusy) m[M_PEBUSY]++;
    if (r->nframe > m[M_MAXFRAME]) m[M_MAXFRAME] = r->nframe;
    if (wal && i > 0 && !restart) {
      int d = r->nframe - commits[i - 1].nframe;
      c->fhist[d < 0 ? 0 : d > 9 ? 9 : d]++;
    }
    if (r->t_shared) pe += MIN(r->t_shared, w1) - r->t_pend;
    if (r->t_wfree)
      m[M_WSHARE] += 100.0 * (MIN(r->t_wfree, w1) - MAX(r->t_wlock, w0)) / WIN_NS;
    if (r->t_ck0) {
      m[M_CKPT]++;
      if (r->ck_backfill == r->ck_mx) m[M_CKFULL]++;
      if ((r->t_ck1 - r->t_ck0) / 1000.0 > m[M_CKMAX])
        m[M_CKMAX] = (r->t_ck1 - r->t_ck0) / 1000.0;
    }
  }
  qsort(tmp, n, sizeof *tmp, cmp_i64);
  m[M_COMMITS] = n / (WIN_NS / 1e9);
  m[M_CP50] = q_med(tmp, n) / 1000;
  m[M_CP99] = q_p99(tmp, n) / 1000;
  m[M_CMAX] = n ? tmp[n - 1] / 1000.0 : 0;
  m[M_ROWS] = SEED_ROWS + nc;
  m[M_DUTY] = 100.0 * pe / WIN_NS;
  if (ncyc) {
    qsort(cyc, ncyc, sizeof *cyc, cmp_i64);
    m[M_CYCLE] = q_med(cyc, ncyc);
  }
  /* lock windows and sync durations, commits in the window */
  for (int pass = 0; pass < 7; pass++) {
    static const int lo[7] = {M_PEND50, M_EXCL50, M_WR50, M_GAP50, M_S0, M_S1, M_S2};
    static const int hi[7] = {M_PENDMAX, M_EXCLMAX, M_WRMAX, M_GAPMAX, -1, -1, -1};
    int k = 0;
    for (int i = 0; i < nc; i++) {
      struct commit_rec *r = &commits[i];
      if (r->t0 < w0 || r->t0 >= w1) continue;
      if (pass == 0 && r->t_pend && r->t_excl) tmp[k++] = r->t_excl - r->t_pend;
      if (pass == 1 && r->t_excl && r->t_shared) tmp[k++] = r->t_shared - r->t_excl;
      if (pass == 2 && r->t_wlock && r->t_wfree) tmp[k++] = r->t_wfree - r->t_wlock;
      if (pass == 3 && r->t_shared && i + 1 < nc && commits[i + 1].t_pend)
        tmp[k++] = commits[i + 1].t_pend - r->t_shared;
      if (pass >= 4 && !r->t_ck0 && r->nsync > pass - 4 && r->nsync <= MAX_SYNC &&
          !(wal && i > 0 && r->nframe < commits[i - 1].nframe))
        tmp[k++] = r->sync_t1[pass - 4] - r->sync_t0[pass - 4];
    }
    qsort(tmp, k, sizeof *tmp, cmp_i64);
    m[lo[pass]] = q_med(tmp, k) / 1000;
    if (hi[pass] >= 0) m[hi[pass]] = k ? tmp[k - 1] / 1000.0 : 0;
  }
  /* readers */
  n = 0;
  for (int q = 0; q < READERS; q++)
    for (int i = 0; i < areas[q + 1]->nops; i++) {
      struct read_rec *r = &reads[q][i];
      if (r->t0 < w0 && r->t1 >= w1) m[M_BLOCKED]++;
      if (r->t0 < w0 || r->t0 >= w1) continue;
      m[M_XREAD] += r->nxread;
      tmp[n++] = r->t1 - r->t0;
      if (r->nbusy) m[M_BUSYREADS]++;
      m[M_SLEEPS] += r->nsleep;
      m[M_WALSLEEPS] += r->nwal_sleep;
      if (r->t1 > w_last) c->late_reads++;
      if (slow_op < 0 || r->t1 - r->t0 > reads[slow_rdr][slow_op].t1 -
                                             reads[slow_rdr][slow_op].t0) {
        slow_op = i;
        slow_rdr = q;
      }
    }
  c->win_reads += n;
  qsort(tmp, n, sizeof *tmp, cmp_i64);
  m[M_READS] = n / (WIN_NS / 1e9);
  m[M_RP50] = n ? q_med(tmp, n) / 1000 : NAN;
  m[M_RP99] = n ? q_p99(tmp, n) / 1000 : NAN;
  m[M_RMAX] = n ? tmp[n - 1] / 1000.0 : NAN;
  m[M_XREAD] = n ? m[M_XREAD] / n : NAN;
  /* where the xLock(SHARED) attempt after each busy-handler sleep landed */
  for (int q = 0; q < READERS; q++) {
    struct proc_area *a = areas[q + 1];
    for (int i = 0; i < a->nsleeps; i++) {
      struct sleep_rec *s = &a->sleeps[i];
      int k = commit_at(nc, s->t_try);
      int ok = s->try_rc == SQLITE_OK;
      int where = s->t_try > w_last ? 2 : k >= 0 ? 0 : 1;
      if (s->busy_count < 0 || !s->t_try || reads[q][s->op].t0 < w0 ||
          reads[q][s->op].t0 >= w1)
        continue;
      c->wake[where]++;
      c->wake_ok[where] += ok;
      if (ok && where == 0 && c->odd_len < (int)sizeof c->odd - 32)
        c->odd_len += snprintf(c->odd + c->odd_len, sizeof c->odd - c->odd_len,
                               " ok %.1f us before SHARED",
                               (commits[k].t_shared - s->t_try) / 1000.0);
      if (!ok && where == 1 && c->odd_len < (int)sizeof c->odd - 32) {
        int n2 = commit_by_time(nc, s->t_try);
        n2 = n2 >= 0 ? n2 : 0;
        while (n2 < nc && commits[n2].t_pend <= s->t_try) n2++;
        c->odd_len += snprintf(c->odd + c->odd_len, sizeof c->odd - c->odd_len,
                               " busy %.1f us before PENDING",
                               n2 < nc ? (commits[n2].t_pend - s->t_try) / 1000.0 : -1.0);
      }
    }
  }
  /* reader sleeps that did not come from the busy handler (WAL retries) */
  for (int q = 0; q < READERS; q++) {
    struct proc_area *a = areas[q + 1];
    for (int i = 0; i < a->nsleeps; i++) {
      struct sleep_rec *s = &a->sleeps[i];
      int k = commit_by_time(nc, s->t0);
      if (s->busy_count >= 0 || reads[q][s->op].t0 < w0 || reads[q][s->op].t0 >= w1)
        continue;
      if (!c->ws[0]++ || s->req_us < c->ws_req_min) c->ws_req_min = s->req_us;
      if (s->req_us > c->ws_req_max) c->ws_req_max = s->req_us;
      if (s->t1 - s->t0 > c->ws_max) c->ws_max = s->t1 - s->t0;
      if (k < 0) continue;
      if (commits[k].t_ck0 && s->t1 >= commits[k].t_ck0 && s->t0 <= commits[k].t_ck1)
        c->ws[1]++;
      else if (commits[k].t_wlock && s->t1 >= commits[k].t_wlock &&
               s->t0 <= commits[k].t_wfree)
        c->ws[2]++;
      if (k > 0 && commits[k].nframe < commits[k - 1].nframe) c->ws[3]++;
    }
  }
  if (!wal && slow_op >= 0 && m[M_RMAX] > c->slow_us) {
    c->slow_us = m[M_RMAX];
    timeline(c->slow, sizeof c->slow, slow_rdr, slow_op, run, nc);
  }
  for (int q = 0; !wal && q < READERS; q++)
    for (int i = 0; i < areas[q + 1]->nops; i++) {
      struct read_rec *r = &reads[q][i];
      if (r->t0 < w0 || r->t0 >= w1 || !r->nbusy || r->t1 > w_last) continue;
      if (c->gap_len < (int)sizeof c->gap_list - 64)
        c->gap_len += snprintf(c->gap_list + c->gap_len, sizeof c->gap_list - c->gap_len,
                               " %d/%ld", r->nbusy, (long)((r->t1 - r->t0) / 1000));
      if (c->gap_us > 0 && (r->t1 - r->t0) / 1000.0 >= c->gap_us) continue;
      c->gap_us = (r->t1 - r->t0) / 1000.0;
      timeline(c->gap, sizeof c->gap, q, i, run, nc);
    }
  if (mx) {
    int l = snprintf(c->line[run], sizeof c->line[run], "  slowest commit #%ld: %ld us, ",
                     (long)(mx - commits), (long)((mx->t1 - mx->t0) / 1000));
    if (wal)
      l += snprintf(c->line[run] + l, sizeof c->line[run] - l,
                    "nFrame %d, checkpoint %ld us, ", mx->nframe,
                    (long)(mx->t_ck0 ? (mx->t_ck1 - mx->t_ck0) / 1000 : 0));
    l += snprintf(c->line[run] + l, sizeof c->line[run] - l, "xSync");
    for (int j = 0; j < mx->nsync && j < MAX_SYNC; j++)
      l += snprintf(c->line[run] + l, sizeof c->line[run] - l, " %s %ld",
                    kind_name[(int)mx->sync_kind[j]],
                    (long)((mx->sync_t1[j] - mx->sync_t0[j]) / 1000));
    l += snprintf(c->line[run] + l, sizeof c->line[run] - l, " us");
    if (!wal)
      snprintf(c->line[run] + l, sizeof c->line[run] - l,
               "\n  readers blocked all window %.0f, longest gap to next PENDING %.0f us",
               m[M_BLOCKED], m[M_GAPMAX]);
  }
  if (wal && mx && slow_op >= 0) {
    struct read_rec *sr = &reads[slow_rdr][slow_op];
    int l = strlen(c->line[run]);
    snprintf(c->line[run] + l, sizeof c->line[run] - l,
             "\n  slowest read: %ld us, on CPU %ld us, in xRead %ld us (%d calls)",
             (long)((sr->t1 - sr->t0) / 1000), (long)(sr->cpu_ns / 1000),
             (long)(sr->xread_ns / 1000), sr->nxread);
  }
}

static void run_once(struct cfg *c, int run) {
  int ready[2], go[READERS + 1][2];
  pid_t pid[READERS + 1];
  int64_t t_start;
  char b;
  fresh_db(c->mode);
  fflush(stdout);
  if (pipe(ready)) exit(1);
  for (int r = 0; r <= READERS; r++) {
    if (pipe(go[r])) exit(1);
    pid[r] = fork();
    if (pid[r] == 0) {
      close(ready[0]);
      worker(r, c->sync, ready[1], go[r][0], 1000u * (run + 1) + r);
    }
    close(go[r][0]);
  }
  close(ready[1]);
  for (int r = 0; r <= READERS; r++)
    if (read(ready[0], &b, 1) != 1) exit(1);
  t_start = now_ns();
  for (int r = 0; r <= READERS; r++)
    if (write(go[r][1], &t_start, sizeof t_start) != sizeof t_start) exit(1);
  for (int r = 0; r <= READERS; r++) {
    int st;
    waitpid(pid[r], &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st)) printf("process %d failed\n", r);
    close(go[r][1]);
  }
  close(ready[0]);
  analyse(c, run, t_start);
}

static void loadavg(const char *when) {
  char buf[128] = "";
  FILE *f = fopen("/proc/loadavg", "r");
  if (f) {
    if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
    fclose(f);
  }
  printf("loadavg %s: %s", when, buf);
}

static void sync_check(const char *mode, const char *sync, int n) {
  sqlite3 *db;
  sqlite3_stmt *st;
  struct commit_rec scratch;
  me = areas[0];
  make_seed();
  fresh_db(mode);
  db = open_db(sync);
  sqlite3_prepare_v2(db,
                     "INSERT INTO orders(customer_id, amount, created_at) "
                     "VALUES (?, ?, ?)",
                     -1, &st, 0);
  me->xsync_total = me->dir_total = 0;
  getppid();
  for (int i = 0; i < n; i++) {
    cur_c = &scratch;
    memset(cur_c, 0, sizeof scratch);
    sqlite3_bind_int(st, 1, 1 + i % CUSTOMERS);
    sqlite3_bind_int(st, 2, 100 + i);
    sqlite3_bind_int64(st, 3, 1767000000LL + i);
    if (sqlite3_step(st) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(st);
    cur_c = 0;
  }
  getppid();
  printf("%s + %s, %d commits: xSync %ld, directory fsync %ld\n", mode, sync, n,
         (long)me->xsync_total, (long)me->dir_total);
  sqlite3_finalize(st);
  sqlite3_close(db);
}

static void *shared(size_t sz) {
  void *p = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) exit(1);
  return p;
}

/* median, min and max over the runs that have a value (no read: NAN) */
static double med_of(struct cfg *c, int i, double *lo, double *hi, int *nv) {
  double v[RUNS];
  int n = 0;
  for (int r = 0; r < RUNS; r++)
    if (!isnan(c->m[r][i])) v[n++] = c->m[r][i];
  qsort(v, n, sizeof v[0], cmp_dbl);
  if (lo) *lo = n ? v[0] : NAN;
  if (hi) *hi = n ? v[n - 1] : NAN;
  if (nv) *nv = n;
  return n ? (n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2) : NAN;
}

static void table(struct cfg *cfg, int ncfg, const int *ids, int nid) {
  printf("%-27s", "median [min-max] of 5 runs");
  for (int k = 0; k < ncfg; k++) printf(" | %-23s", cfg[k].label);
  printf("\n");
  for (int i = 0; i < nid; i++) {
    printf("%-27s", m_name[ids[i]]);
    for (int k = 0; k < ncfg; k++) {
      int nv, dec = ids[i] == M_XREAD;
      double lo, hi, md = med_of(&cfg[k], ids[i], &lo, &hi, &nv);
      char cell[64];
      int l = snprintf(cell, sizeof cell, "%.*f [%.*f-%.*f]", dec, md, dec, lo, dec, hi);
      if (nv < RUNS) snprintf(cell + l, sizeof cell - l, " (%d runs)", nv);
      printf(" | %-23s", cell);
    }
    printf("\n");
  }
}

/* x rounded to 2 significant digits, without exponent */
static const char *sig2(double x, char *buf) {
  int d = x > 0 ? (int)floor(log10(x)) : 0;
  double p = pow(10, d - 1), r = round(x / p) * p;
  snprintf(buf, 32, "%.*f", d >= 1 ? 0 : 1 - d, r);
  return buf;
}

int main(int argc, char **argv) {
  static struct cfg cfg[3] = {{"DELETE+FULL", "DELETE", "FULL"},
                              {"WAL+FULL", "WAL", "FULL"},
                              {"WAL+NORMAL", "WAL", "NORMAL"}};
  static const char *kname[3] = {"plain", "checkpoint", "restart"};
  static const char *wname[3] = {"inside PENDING+EXCLUSIVE", "in a gap",
                                 "after the writer stopped"};
  static const int t_all[] = {M_COMMITS, M_CP50, M_CP99, M_CMAX, M_ROWS,
                              M_READS, M_RP50, M_RP99, M_RMAX, M_BLOCKED,
                              M_BUSYREADS, M_SLEEPS, M_WALSLEEPS, M_XREAD};
  static const int t_del[] = {M_PEND50, M_PENDMAX, M_EXCL50, M_EXCLMAX, M_PEBUSY,
                              M_GAP50, M_GAPMAX, M_DUTY, M_S0, M_S1, M_S2};
  static const int t_wal[] = {M_S0, M_WR50, M_WRMAX, M_WSHARE, M_CKPT, M_CKFULL, M_CKMAX,
                              M_RESTART, M_CYCLE, M_MAXFRAME};
  char b1[32], b2[32];
  FILE *f;
  shim_install();
  for (int r = 0; r <= READERS; r++) areas[r] = shared(sizeof(struct proc_area));
  commits = shared(sizeof(struct commit_rec) * MAX_COMMITS);
  if (argc == 5 && !strcmp(argv[1], "sync")) {
    sync_check(argv[2], argv[3], atoi(argv[4]));
    return 0;
  }
  for (int q = 0; q < READERS; q++)
    reads[q] = shared(sizeof(struct read_rec) * MAX_READS);
  tmp = malloc(sizeof *tmp * (MAX_COMMITS + READERS * MAX_READS));
  make_seed();
  printf("seed: %d orders, %d customers, index orders(customer_id)\n", SEED_ROWS,
         CUSTOMERS);
  printf("busy timeout %d ms; warm-up %lld ms, window %lld ms, %d runs\n", BUSY_MS,
         WARM_NS / 1000000, WIN_NS / 1000000, RUNS);
  for (int k = 0; k < 3; k++) {
    struct cfg *c = &cfg[k];
    sqlite3 *db;
    sqlite3_stmt *st;
    printf("== %s\n", c->label);
    loadavg("begin");
    fresh_db(c->mode);
    db = open_db(c->sync);
    sqlite3_prepare_v2(db, "SELECT * FROM pragma_journal_mode, pragma_synchronous",
                       -1, &st, 0);
    if (sqlite3_step(st) == SQLITE_ROW)
      printf("journal_mode=%s synchronous=%d\n", sqlite3_column_text(st, 0),
             sqlite3_column_int(st, 1));
    sqlite3_finalize(st);
    sqlite3_close(db);
    for (int run = 0; run < RUNS; run++) {
      double *m = c->m[run];
      run_once(c, run);
      printf("run %d: CPU W=%d R=%d,%d,%d; errors %d; commits %.0f, max %.0f us; "
             "reads %.0f",
             run + 1, areas[0]->cpu, areas[1]->cpu, areas[2]->cpu, areas[3]->cpu,
             areas[0]->errs + areas[1]->errs + areas[2]->errs + areas[3]->errs,
             m[M_COMMITS] * WIN_NS / 1e9, m[M_CMAX], m[M_READS] * WIN_NS / 1e9);
      if (!isnan(m[M_RMAX])) printf(", max %.0f us", m[M_RMAX]);
      printf("\n");
      if (c->line[run][0]) printf("%s\n", c->line[run]);
    }
    printf("xSync per commit, commits of the 5 windows:\n");
    for (int t = 0; t < 3; t++)
      for (int s = 0; s < 8; s++)
        if (c->hist[t][s]) printf("  %-10s %d xSync: %ld\n", kname[t], s, c->hist[t][s]);
    printf("directory fsync per commit:");
    for (int s = 0; s < 4; s++)
      if (c->dir_hist[s]) printf(" %d -> %ld commits", s, c->dir_hist[s]);
    printf("\n");
    if (!strcmp(c->mode, "WAL")) {
      printf("WAL frames added per commit (no restart):");
      for (int d = 0; d < 10; d++)
        if (c->fhist[d]) printf(" %d%s -> %ld", d, d == 9 ? "+" : "", c->fhist[d]);
      printf("\nreader WAL-retry sleeps: %ld, asked %ld-%ld us, longest slept %ld us; "
             "during a checkpoint %ld, during WRITE lock %ld, in a restart commit %ld\n",
             c->ws[0], (long)c->ws_req_min, (long)c->ws_req_max,
             (long)(c->ws_max / 1000), c->ws[1], c->ws[2], c->ws[3]);
    }
    if (!strcmp(c->mode, "DELETE")) {
      printf("reads in the 5 windows: %ld, returned after the writer stopped: %ld\n",
             c->win_reads, c->late_reads);
      for (int w = 0; w < 3; w++)
        printf("reader xLock(SHARED) after a sleep %s: %ld, got SHARED: %ld\n",
               wname[w], c->wake[w], c->wake_ok[w]);
      if (c->odd_len) printf("attempts at a boundary:%s\n", c->odd);
      printf("reads that got SHARED while the writer ran, busy calls/latency us:%s\n",
             c->gap_list);
      printf("attempts while the writer ran that got SHARED: %ld of %ld = %.3f\n",
             c->wake_ok[0] + c->wake_ok[1], c->wake[0] + c->wake[1],
             (double)(c->wake_ok[0] + c->wake_ok[1]) / (c->wake[0] + c->wake[1]));
    }
    loadavg("end");
  }
  printf("== summary\n");
  table(cfg, 3, t_all, sizeof t_all / sizeof t_all[0]);
  table(cfg, 1, t_del, sizeof t_del / sizeof t_del[0]);
  table(cfg + 1, 2, t_wal, sizeof t_wal / sizeof t_wal[0]);
  printf("== ratios of medians, 2 significant digits\n");
  for (int k = 1; k < 3; k++)
    printf("%s / DELETE+FULL: commits/s %s, reads/s %s\n", cfg[k].label,
           sig2(med_of(&cfg[k], M_COMMITS, 0, 0, 0) / med_of(&cfg[0], M_COMMITS, 0, 0, 0), b1),
           sig2(med_of(&cfg[k], M_READS, 0, 0, 0) / med_of(&cfg[0], M_READS, 0, 0, 0), b2));
  printf("WAL+NORMAL / WAL+FULL: commits/s %s, reads/s %s\n",
         sig2(med_of(&cfg[2], M_COMMITS, 0, 0, 0) / med_of(&cfg[1], M_COMMITS, 0, 0, 0), b1),
         sig2(med_of(&cfg[2], M_READS, 0, 0, 0) / med_of(&cfg[1], M_READS, 0, 0, 0), b2));
  printf("DELETE+FULL / WAL+FULL: commit p50 %s\n",
         sig2(med_of(&cfg[0], M_CP50, 0, 0, 0) / med_of(&cfg[1], M_CP50, 0, 0, 0), b1));
  printf("DELETE+FULL: xSync 1+2+3 p50 = %.0f us, EXCLUSIVE hold p50 = %.0f us\n",
         med_of(&cfg[0], M_S0, 0, 0, 0) + med_of(&cfg[0], M_S1, 0, 0, 0) +
             med_of(&cfg[0], M_S2, 0, 0, 0),
         med_of(&cfg[0], M_EXCL50, 0, 0, 0));
  printf("DELETE+FULL gap / (gap + PENDING+EXCLUSIVE), medians: %s\n",
         sig2(med_of(&cfg[0], M_GAP50, 0, 0, 0) /
                  (med_of(&cfg[0], M_GAP50, 0, 0, 0) + med_of(&cfg[0], M_PEND50, 0, 0, 0) +
                   med_of(&cfg[0], M_EXCL50, 0, 0, 0)),
              b1));
  f = fopen("slowest.txt", "w");
  if (f) {
    fprintf(f, "== slowest DELETE+FULL read\n%s", cfg[0].slow);
    fprintf(f, "== fastest DELETE+FULL read that called the busy handler\n%s",
            cfg[0].gap);
    fclose(f);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall rwmix.c -lpthread -lm -o rwmix
taskset -c 1,3,6,8 ./rwmix > rwmix.out
sed -E 's/^(loadavg [a-z]+: [0-9.]+ [0-9.]+ [0-9.]+) .*/\1/' rwmix.out
# -> seed: 30000 orders, 1000 customers, index orders(customer_id)
# -> busy timeout 5000 ms; warm-up 500 ms, window 2000 ms, 5 runs
# -> == DELETE+FULL
# -> loadavg begin: 4.65 6.20 6.02
# -> journal_mode=delete synchronous=2
# -> run 1: CPU W=1 R=3,6,8; errors 0; commits 30, max 102127 us; reads 715, max 1032952 us
# ->   slowest commit #23: 102126 us, xSync journal 51244 journal 25119 db 25404 us
# ->   readers blocked all window 0, longest gap to next PENDING 12283 us
# -> run 2: CPU W=1 R=3,6,8; errors 0; commits 386, max 94837 us; reads 8, max 1231182 us
# ->   slowest commit #7: 94836 us, xSync journal 56925 journal 28566 db 8981 us
# ->   readers blocked all window 0, longest gap to next PENDING 605 us
# -> run 3: CPU W=1 R=3,6,8; errors 0; commits 493, max 11309 us; reads 6, max 1431825 us
# ->   slowest commit #531: 11309 us, xSync journal 1250 journal 4835 db 4883 us
# ->   readers blocked all window 0, longest gap to next PENDING 474 us
# -> run 4: CPU W=1 R=3,6,8; errors 0; commits 510, max 8058 us; reads 4, max 1234684 us
# ->   slowest commit #326: 8058 us, xSync journal 1196 journal 1089 db 1115 us
# ->   readers blocked all window 2, longest gap to next PENDING 476 us
# -> run 5: CPU W=1 R=3,6,8; errors 0; commits 503, max 9205 us; reads 17, max 530067 us
# ->   slowest commit #401: 9205 us, xSync journal 1165 journal 3097 db 4657 us
# ->   readers blocked all window 2, longest gap to next PENDING 3718 us
# -> xSync per commit, commits of the 5 windows:
# ->   plain      3 xSync: 1922
# -> directory fsync per commit: 1 -> 1922 commits
# -> reads in the 5 windows: 750, returned after the writer stopped: 11
# -> reader xLock(SHARED) after a sleep inside PENDING+EXCLUSIVE: 272, got SHARED: 0
# -> reader xLock(SHARED) after a sleep in a gap: 14, got SHARED: 13
# -> reader xLock(SHARED) after a sleep after the writer stopped: 11, got SHARED: 11
# -> attempts at a boundary: busy 1.9 us before PENDING
# -> reads that got SHARED while the writer ran, busy calls/latency us: 12/330369 5/34290 12/329093 12/329043 6/54079 4/23972 20/1129883 3/8316 3/8615 7/78614 10/179446 14/530067 3/8394
# -> attempts while the writer ran that got SHARED: 13 of 286 = 0.045
# -> loadavg end: 4.57 6.10 6.00
# -> == WAL+FULL
# -> loadavg begin: 4.57 6.10 6.00
# -> journal_mode=wal synchronous=2
# -> run 1: CPU W=1 R=3,6,8; errors 0; commits 1668, max 4560 us; reads 336975, max 225 us
# ->   slowest commit #963: 4559 us, nFrame 1004, checkpoint 2501 us, xSync wal 1984 wal 3 db 1583 us
# ->   slowest read: 224 us, on CPU 225 us, in xRead 124 us (36 calls)
# -> run 2: CPU W=1 R=3,6,8; errors 0; commits 1627, max 6251 us; reads 404496, max 646 us
# ->   slowest commit #475: 6251 us, nFrame 989, checkpoint 0 us, xSync wal 6196 us
# ->   slowest read: 645 us, on CPU 646 us, in xRead 628 us (4 calls)
# -> run 3: CPU W=1 R=3,6,8; errors 0; commits 1637, max 4713 us; reads 379211, max 483 us
# ->   slowest commit #553: 4712 us, nFrame 146, checkpoint 0 us, xSync wal 4672 us
# ->   slowest read: 482 us, on CPU 483 us, in xRead 2 us (1 calls)
# -> run 4: CPU W=1 R=3,6,8; errors 0; commits 1588, max 5642 us; reads 379147, max 1145 us
# ->   slowest commit #1430: 5641 us, nFrame 1001, checkpoint 3672 us, xSync wal 1893 wal 8 db 2414 us
# ->   slowest read: 1145 us, on CPU 628 us, in xRead 1076 us (29 calls)
# -> run 5: CPU W=1 R=3,6,8; errors 0; commits 1648, max 5780 us; reads 381388, max 244 us
# ->   slowest commit #1674: 5779 us, nFrame 503, checkpoint 0 us, xSync wal 5729 us
# ->   slowest read: 244 us, on CPU 244 us, in xRead 179 us (43 calls)
# -> xSync per commit, commits of the 5 windows:
# ->   plain      1 xSync: 8121
# ->   checkpoint 2 xSync: 7
# ->   checkpoint 3 xSync: 20
# ->   restart    2 xSync: 20
# -> directory fsync per commit: 0 -> 8168 commits
# -> WAL frames added per commit (no restart): 2 -> 7848 4 -> 35 5 -> 248 7 -> 17
# -> reader WAL-retry sleeps: 0, asked 0-0 us, longest slept 0 us; during a checkpoint 0, during WRITE lock 0, in a restart commit 0
# -> loadavg end: 4.95 6.13 6.01
# -> == WAL+NORMAL
# -> loadavg begin: 4.95 6.13 6.01
# -> journal_mode=wal synchronous=1
# -> run 1: CPU W=1 R=3,6,8; errors 0; commits 16560, max 12408 us; reads 205066, max 2023 us
# ->   slowest commit #13395: 12408 us, nFrame 1000, checkpoint 12394 us, xSync wal 11798 us
# ->   slowest read: 2022 us, on CPU 70 us, in xRead 1982 us (1 calls)
# -> run 2: CPU W=1 R=3,6,8; errors 0; commits 17688, max 10680 us; reads 207694, max 552 us
# ->   slowest commit #17391: 10679 us, nFrame 1001, checkpoint 10653 us, xSync wal 10050 us
# ->   slowest read: 552 us, on CPU 553 us, in xRead 529 us (31 calls)
# -> run 3: CPU W=1 R=3,6,8; errors 0; commits 16615, max 13160 us; reads 204832, max 399 us
# ->   slowest commit #18141: 13160 us, nFrame 1004, checkpoint 13114 us, xSync wal 12633 us
# ->   slowest read: 398 us, on CPU 60 us, in xRead 358 us (1 calls)
# -> run 4: CPU W=1 R=3,6,8; errors 0; commits 17832, max 10852 us; reads 192312, max 555 us
# ->   slowest commit #24980: 10851 us, nFrame 1000, checkpoint 10800 us, xSync wal 9672 us
# ->   slowest read: 554 us, on CPU 555 us, in xRead 419 us (56 calls)
# -> run 5: CPU W=1 R=3,6,8; errors 0; commits 15607, max 10695 us; reads 187301, max 2015 us
# ->   slowest commit #11594: 10695 us, nFrame 1000, checkpoint 10676 us, xSync wal 10027 us
# ->   slowest read: 2014 us, on CPU 109 us, in xRead 1943 us (12 calls)
# -> xSync per commit, commits of the 5 windows:
# ->   plain      0 xSync: 79208
# ->   checkpoint 0 xSync: 312
# ->   checkpoint 1 xSync: 4354
# ->   checkpoint 2 xSync: 258
# ->   restart    1 xSync: 170
# -> directory fsync per commit: 0 -> 84302 commits
# -> WAL frames added per commit (no restart): 2 -> 80344 4 -> 384 5 -> 3154 7 -> 248 8 -> 2
# -> reader WAL-retry sleeps: 0, asked 0-0 us, longest slept 0 us; during a checkpoint 0, during WRITE lock 0, in a restart commit 0
# -> loadavg end: 5.34 6.16 6.02
# -> == summary
# -> median [min-max] of 5 runs  | DELETE+FULL             | WAL+FULL                | WAL+NORMAL             
# -> commits/s                   | 246 [15-255]            | 818 [794-834]           | 8308 [7804-8916]       
# -> commit p50 us               | 3666 [3642-68085]       | 1155 [1140-1200]        | 25 [22-27]             
# -> commit p99 us               | 7612 [7174-102127]      | 2428 [2191-2562]        | 1373 [1336-1425]       
# -> commit max us               | 11309 [8058-102127]     | 5642 [4560-6251]        | 10852 [10680-13160]    
# -> orders at end               | 30617 [30038-30639]     | 32045 [31995-32091]     | 54388 [52333-55000]    
# -> reads/s                     | 4 [2-358]               | 189606 [168488-202248]  | 102416 [93650-103847]  
# -> read p50 us                 | 43615 [23-779696]       | 11 [10-11]              | 16 [16-17]             
# -> read p99 us                 | 1231182 [123-1431825]   | 89 [84-110]             | 162 [152-174]          
# -> read max us                 | 1231182 [530067-1431825] | 483 [225-1145]          | 555 [399-2023]         
# -> readers blocked all window  | 0 [0-2]                 | 0 [0-0]                 | 0 [0-0]                
# -> reads that called busy      | 4 [3-8]                 | 0 [0-0]                 | 0 [0-0]                
# -> reader sleeps               | 57 [33-93]              | 0 [0-0]                 | 0 [0-0]                
# -> reader WAL-retry sleeps     | 0 [0-0]                 | 0 [0-0]                 | 0 [0-0]                
# -> xRead calls per read        | 30.6 [1.9-32.2]         | 2.6 [2.4-2.9]           | 6.1 [5.9-6.2]          
# -> median [min-max] of 5 runs  | DELETE+FULL            
# -> PENDING wait p50 us         | 2 [2-2]                
# -> PENDING wait max us         | 1119 [1064-4401]       
# -> EXCLUSIVE hold p50 us       | 3529 [3497-67915]      
# -> EXCLUSIVE hold max us       | 11134 [7640-101946]    
# -> commits that called busy    | 4 [1-6]                
# -> gap to next PENDING p50 us  | 131 [130-182]          
# -> gap to next PENDING max us  | 605 [474-12283]        
# -> PENDING+EXCL share %        | 96 [92-97]             
# -> xSync 1 p50 us              | 1192 [1183-24797]      
# -> xSync 2 p50 us              | 1097 [1087-22038]      
# -> xSync 3 p50 us              | 1131 [1122-23383]      
# -> median [min-max] of 5 runs  | WAL+FULL                | WAL+NORMAL             
# -> xSync 1 p50 us              | 1113 [1101-1160]        | 0 [0-0]                
# -> WRITE hold p50 us           | 1149 [1136-1195]        | 22 [19-23]             
# -> WRITE hold max us           | 5128 [4427-6245]        | 1583 [1329-1957]       
# -> WRITE lock share %          | 99 [99-99]              | 21 [19-22]             
# -> checkpoints                 | 5 [4-7]                 | 971 [927-1042]         
# -> ckpt all backfilled         | 4 [4-4]                 | 51 [44-60]             
# -> checkpoint max us           | 3130 [2547-3673]        | 10800 [10653-13115]    
# -> WAL restarts                | 4 [4-4]                 | 33 [32-36]             
# -> commits per restart         | 477 [471-480]           | 490 [487-495]          
# -> max frames in WAL           | 1004 [1001-1005]        | 1244 [1208-1335]       
# -> == ratios of medians, 2 significant digits
# -> WAL+FULL / DELETE+FULL: commits/s 3.3, reads/s 47000
# -> WAL+NORMAL / DELETE+FULL: commits/s 34, reads/s 26000
# -> WAL+NORMAL / WAL+FULL: commits/s 10, reads/s 0.54
# -> DELETE+FULL / WAL+FULL: commit p50 3.2
# -> DELETE+FULL: xSync 1+2+3 p50 = 3420 us, EXCLUSIVE hold p50 = 3529 us
# -> DELETE+FULL gap / (gap + PENDING+EXCLUSIVE), medians: 0.036
grep -n "^==\|^read:" slowest.txt
# -> 1:== slowest DELETE+FULL read
# -> 2:read: run 3, reader 2, 1431824 us, busy calls 23, sleeps 23 (asked 1428000 us, slept 1431519 us), overlapping commits 341, their PENDING+EXCLUSIVE sum 1350211 us
# -> 373:== fastest DELETE+FULL read that called the busy handler
# -> 374:read: run 4, reader 1, 8316 us, busy calls 3, sleeps 3 (asked 8000 us, slept 8168 us), overlapping commits 3, their PENDING+EXCLUSIVE sum 12674 us
sed -n '3,8p' slowest.txt
# ->      -154  W commit 276: PENDING, EXCLUSIVE at 906, xSync journal 1137 journal 1071 db 1105 us, SHARED at 4296 (P+E 4450 us)
# ->      -152  W commit 276 busy call 0: sleep 1000 us
# ->         2  R busy call 0: sleep 1000 us, xLock(SHARED) at 1058 BUSY
# ->      1059  R busy call 1: sleep 2000 us, xLock(SHARED) at 3114 BUSY
# ->      3115  R busy call 2: sleep 5000 us, xLock(SHARED) at 8173 BUSY
# ->      4412  W commit 277: PENDING, EXCLUSIVE at 4414, xSync journal 1196 journal 1114 db 1117 us, SHARED at 7966 (P+E 3553 us)
sed -n '3,372p' slowest.txt | grep 'R busy call'
# ->         2  R busy call 0: sleep 1000 us, xLock(SHARED) at 1058 BUSY
# ->      1059  R busy call 1: sleep 2000 us, xLock(SHARED) at 3114 BUSY
# ->      3115  R busy call 2: sleep 5000 us, xLock(SHARED) at 8173 BUSY
# ->      8177  R busy call 3: sleep 10000 us, xLock(SHARED) at 18233 BUSY
# ->     18235  R busy call 4: sleep 15000 us, xLock(SHARED) at 33295 BUSY
# ->     33298  R busy call 5: sleep 20000 us, xLock(SHARED) at 53358 BUSY
# ->     53362  R busy call 6: sleep 25000 us, xLock(SHARED) at 78609 BUSY
# ->     78613  R busy call 7: sleep 25000 us, xLock(SHARED) at 103676 BUSY
# ->    103681  R busy call 8: sleep 25000 us, xLock(SHARED) at 128737 BUSY
# ->    128743  R busy call 9: sleep 50000 us, xLock(SHARED) at 178809 BUSY
# ->    178814  R busy call 10: sleep 50000 us, xLock(SHARED) at 228876 BUSY
# ->    228881  R busy call 11: sleep 100000 us, xLock(SHARED) at 328943 BUSY
# ->    328948  R busy call 12: sleep 100000 us, xLock(SHARED) at 429012 BUSY
# ->    429018  R busy call 13: sleep 100000 us, xLock(SHARED) at 529925 BUSY
# ->    529931  R busy call 14: sleep 100000 us, xLock(SHARED) at 630816 BUSY
# ->    630821  R busy call 15: sleep 100000 us, xLock(SHARED) at 730883 BUSY
# ->    730888  R busy call 16: sleep 100000 us, xLock(SHARED) at 830950 BUSY
# ->    830955  R busy call 17: sleep 100000 us, xLock(SHARED) at 931313 BUSY
# ->    931319  R busy call 18: sleep 100000 us, xLock(SHARED) at 1031384 BUSY
# ->   1031390  R busy call 19: sleep 100000 us, xLock(SHARED) at 1131455 BUSY
# ->   1131462  R busy call 20: sleep 100000 us, xLock(SHARED) at 1231528 BUSY
# ->   1231534  R busy call 21: sleep 100000 us, xLock(SHARED) at 1331599 BUSY
# ->   1331604  R busy call 22: sleep 100000 us, xLock(SHARED) at 1431668 OK
sed -n '369,372p' slowest.txt
# ->   1388609  W commit 615: PENDING, EXCLUSIVE at 1388611, xSync journal 1172 journal 1091 db 1745 us, SHARED at 1392728 (P+E 4119 us)
# ->   1392856  W commit 616: PENDING, EXCLUSIVE at 1392858, xSync journal 1155 journal 1076 db 1142 us, SHARED at 1396316 (P+E 3460 us)
# ->   1396318  W last commit returns, writer stops
# ->   1431825  R read returns
sed -n '373,383p' slowest.txt
# -> == fastest DELETE+FULL read that called the busy handler
# -> read: run 4, reader 1, 8316 us, busy calls 3, sleeps 3 (asked 8000 us, slept 8168 us), overlapping commits 3, their PENDING+EXCLUSIVE sum 12674 us
# ->      -154  W commit 322: PENDING, EXCLUSIVE at 906, xSync journal 1178 journal 1075 db 1114 us, SHARED at 4354 (P+E 4508 us)
# ->      -151  W commit 322 busy call 0: sleep 1000 us
# ->         2  R busy call 0: sleep 1000 us, xLock(SHARED) at 1061 BUSY
# ->      1062  R busy call 1: sleep 2000 us, xLock(SHARED) at 3118 BUSY
# ->      3119  R busy call 2: sleep 5000 us, xLock(SHARED) at 8174 OK
# ->      4458  W commit 323: PENDING, EXCLUSIVE at 4460, xSync journal 1116 journal 1072 db 1108 us, SHARED at 7829 (P+E 3370 us)
# ->      8292  W commit 324: PENDING, EXCLUSIVE at 9358, xSync journal 1280 journal 1136 db 1149 us, SHARED at 13087 (P+E 4795 us)
# ->      8295  W commit 324 busy call 0: sleep 1000 us
# ->      8317  R read returns
strace -y -e trace=fdatasync,fsync,getppid -o sync.trace ./rwmix sync DELETE FULL 300
# -> DELETE + FULL, 300 commits: xSync 900, directory fsync 300
sed -n '/getppid/,/getppid/p' sync.trace | grep -o 'f[a-z]*sync([0-9]*<[^>]*>' | sed "s|$PWD|.|; s/([0-9]*</(</" | sort | uniq -c | LC_ALL=C awk '{n += $1; print} END {printf "%d fdatasync, %.2f per commit\n", n, n / 300}'
# ->     300 fdatasync(<.>
# ->     300 fdatasync(<./shop.db>
# ->     600 fdatasync(<./shop.db-journal>
# -> 1200 fdatasync, 4.00 per commit
strace -y -e trace=fdatasync,fsync,getppid -o sync.trace ./rwmix sync WAL FULL 300
# -> WAL + FULL, 300 commits: xSync 301, directory fsync 1
sed -n '/getppid/,/getppid/p' sync.trace | grep -o 'f[a-z]*sync([0-9]*<[^>]*>' | sed "s|$PWD|.|; s/([0-9]*</(</" | sort | uniq -c | LC_ALL=C awk '{n += $1; print} END {printf "%d fdatasync, %.2f per commit\n", n, n / 300}'
# ->       1 fdatasync(<.>
# ->     301 fdatasync(<./shop.db-wal>
# -> 302 fdatasync, 1.01 per commit
strace -y -e trace=fdatasync,fsync,getppid -o sync.trace ./rwmix sync WAL NORMAL 300
# -> WAL + NORMAL, 300 commits: xSync 1, directory fsync 1
sed -n '/getppid/,/getppid/p' sync.trace | grep -o 'f[a-z]*sync([0-9]*<[^>]*>' | sed "s|$PWD|.|; s/([0-9]*</(</" | sort | uniq -c | LC_ALL=C awk '{n += $1; print} END {printf "%d fdatasync, %.2f per commit\n", n, n / 300}'
# ->       1 fdatasync(<.>
# ->       1 fdatasync(<./shop.db-wal>
# -> 2 fdatasync, 0.01 per commit
```

</details>

Các tên trong Output:

<div align="center">

| Tên | Nghĩa |
|:---|:---|
| `PENDING wait` | Từ lời gọi `xLock(EXCLUSIVE)` đầu tiên của commit, lúc writer lấy PENDING, tới lúc có EXCLUSIVE |
| `EXCLUSIVE hold` | Từ lúc có EXCLUSIVE tới lúc hạ về SHARED |
| `PENDING+EXCL share %` | Phần trăm cửa sổ đo mà writer giữ PENDING hay EXCLUSIVE |
| `gap to next PENDING` | Từ lúc writer hạ về SHARED tới `xLock(EXCLUSIVE)` của commit sau: khe duy nhất reader lấy được SHARED |
| `xSync 1`, `2`, `3` | Lời gọi `xSync` thứ 1, 2, 3 trong một commit |
| `readers blocked all window` | Số reader có một câu đọc bắt đầu trước cửa sổ và trả về sau cửa sổ |
| `R busy call k` | Lần gọi busy handler thứ k của câu đọc, giấc ngủ nó xin, và lần thử SHARED ngay sau giấc ngủ |

</div>

**Writer.**

- Writer commit 246 lần mỗi giây (min-max 15-255). Commit trung vị 3666 µs (min-max 3642-68085 µs), gần bằng `EXCLUSIVE hold` 3529 µs (3497-67915 µs). Khoảng này lại gần bằng tổng ba `xSync`: chương trình in `xSync 1+2+3 p50 = 3420 us`. Giá trị lớn của các khoảng min-max là của lần chạy 1, lúc ZFS sync chậm (xem dưới).
- `strace` thấy 4 `fdatasync` mỗi commit: trong 300 commit có 600 lần trên journal, 300 lần trên thư mục và 300 lần trên `shop.db`. Đó là 3 `xSync` cộng một lần sync thư mục bên trong `xSync 1`, như ở mục 3.1. `xSync 1` (trung vị 1192 µs) dài hơn `xSync 2` (1097 µs) khoảng 95 µs. Lần sync thư mục chỉ mất 0.01 ms ở mục 3.1, nên không giải thích được phần chênh, và lab không đo nguyên nhân.
- `PENDING wait` trung vị 2 µs ở cả 5 lần chạy: lúc writer xin EXCLUSIVE, hầu như không reader nào đang giữ SHARED. Giá trị lớn nhất mỗi lần chạy có trung vị 1119 µs (min-max 1064-4401 µs), ở các commit phải gọi busy handler (`commits that called busy 4 [1-6]`). Ở các commit đó, một reader vừa lọt vào khe và đang giữ SHARED, nên writer giữ PENDING và ngủ 1 ms, giấc đầu tiên của lịch.
- Writer giữ PENDING hay EXCLUSIVE 96% thời gian (min-max 92-97%). Khe giữa hai commit có trung vị 131 µs (min-max 130-182 µs). Theo source, lab không đo từng bước: trong khe, writer hạ lock về NONE khi câu lệnh xong ([`pager.c` dòng 5517-5522](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5517-L5522), [dòng 1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1902)), lấy lại SHARED ([dòng 5318](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5318)) và RESERVED ([dòng 6002](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002)), tạo journal mới ([dòng 6120-6123](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6120-L6123)) và ghi bản gốc của page vào đó ([dòng 6140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6140)). RESERVED không chặn reader.

**Reader bị bỏ đói.** Đây là kết quả chính của cấu hình `DELETE`: ba reader đọc được trung vị 4 câu mỗi giây (min-max 2-358).

- Reader xin SHARED phải lấy read lock trên byte PENDING trước, nên bị chặn suốt lúc writer giữ PENDING hay EXCLUSIVE, tức 96% thời gian. Câu đọc bị chặn gọi busy handler của `sqlite3_busy_timeout()` và ngủ theo lịch 1, 2, 5, ... ms. Lúc reader thử lại do lịch ngủ quyết định, không do writer.
- Suy luận: mỗi lần thử rơi vào khe với xác suất xấp xỉ phần thời gian của khe. Chương trình tính `gap / (gap + PENDING+EXCLUSIVE)` từ các trung vị: 0.036. Trong lúc writer chạy, reader thử lại 286 lần sau một giấc ngủ. 272 lần rơi vào khoảng PENDING+EXCLUSIVE, và cả 272 bị từ chối. 14 lần rơi vào khe, và 13 lần lấy được SHARED. Tỉ lệ đo được là 13/286 = 0.045, cùng bậc với dự đoán 0.036.
- Lần duy nhất rơi vào khe mà vẫn bị từ chối có mốc 1.9 µs trước `xLock(EXCLUSIVE)` của writer. Suy luận: mốc của reader ghi trước lời gọi `fcntl()`, và trong 1.9 µs đó writer đã lấy PENDING trước.

Hình dưới là câu đọc nhanh nhất trong số phải chờ: 8316 µs, 3 lần gọi busy handler, xin ngủ 1 + 2 + 5 ms. Ba lần thử đầu bị commit 322 từ chối. Lần thử thứ tư rơi vào khe trước commit 324 nên lấy được SHARED.

<p align="center">
  <img src="images/reader_starvation.svg" alt="Câu đọc nhanh nhất trong số phải chờ: reader thử SHARED ở 0, 1.06 và 3.12 ms trong lúc commit 322 giữ PENDING hay EXCLUSIVE nên bị từ chối, ngủ qua commit 323, lần thử ở 8.17 ms rơi vào khe 0.46 ms trước commit 324 nên được">
</p>

Khoảng PENDING+EXCLUSIVE của commit 322 là 4508 µs, trong đó có 1 ms writer ngủ ở PENDING để chờ một reader khác. Khe sau commit 322 chỉ dài 0.10 ms, và reader đang ngủ 5 ms nên lỡ nó. Lần thử ở 8174 µs rơi vào khe 0.46 ms giữa lúc commit 323 xong (7829 µs) và lúc commit 324 lên PENDING (8292 µs). Đến lượt commit 324 phải chờ reader này: writer ngủ 1 ms và có EXCLUSIVE ở 9358 µs. Độ trễ của câu đọc là tổng các giấc ngủ tới lần thử đầu tiên rơi vào khe.

- **Câu đọc chậm nhất** của 5 lần chạy mất 1431824 µs. Nó gọi busy handler 23 lần và xin ngủ tổng 1428000 µs, đúng tổng 23 giấc đầu của lịch. Trong lúc đó có 341 commit, tổng PENDING+EXCLUSIVE 1350211 µs. Lần thử đầu và 22 lần thử sau giấc ngủ trong lúc writer chạy đều bị từ chối. Lần thử sau giấc ngủ thứ 23, ở 1431668 µs, thành công vì writer đã dừng ở 1396318 µs (dòng `W last commit returns, writer stops`). Vậy độ trễ đọc lớn nhất ở `DELETE` do cửa sổ đo quyết định: câu đọc chỉ xong khi writer ngừng. Suy luận, lab không đo: nếu writer chạy tiếp, câu đọc ngủ tới khi tổng thời gian ngủ vượt 5000 ms rồi trả `SQLITE_BUSY` ([`main.c` dòng 1754-1757](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1754-L1757)).
- **Dòng `reads that got SHARED while the writer ran`** liệt kê từng câu đọc chờ rồi lọt vào khe, dạng `số lần gọi busy handler/độ trễ µs`. Độ trễ xấp xỉ tổng đã ngủ sau k lần gọi: `3/8316` ứng với 8 ms, `5/34290` với 33 ms, `6/54079` với 53 ms, `7/78614` với 78 ms, `10/179446` với 178 ms. Riêng `4/23972` dài hơn 18 ms của 4 giấc ngủ, và lab không tách phần dư.
- **Lần chạy 1 chỉ có 30 commit.** Commit chậm nhất của nó có ba `xSync` 51244, 25119, 25404 µs. Lab không đo nguyên nhân bên dưới ZFS. Khe dài nhất của lần chạy này lên 12283 µs. Suy luận, lab không ghi câu đọc nào rơi vào khe nào: trong các khe dài đó, ba reader đọc liên tục mà không gặp PENDING, nên lần chạy 1 có 715 câu đọc, và reads/s có giá trị lớn nhất 358. Trung vị của 5 lần chạy gần như không đổi nhờ 4 lần còn lại.
- **Ít câu đọc nên `read p99` bằng `read max`** ở 4 lần chạy, và `read p50` dao động 23-779696 µs.
- **`xRead calls per read` 30.6.** Câu đọc sau một commit thấy file change counter ở header khác với bản nó đã lưu, nên bỏ cả page cache ([`pager.c` dòng 5464-5465](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5464-L5465)). Bảng và index đều là B-tree: dòng nằm ở page lá, các page phía trên chỉ giữ khoá chia và con trỏ xuống ([btree.md](../btree/btree.md)). Suy luận, lab không ghi số page: câu đọc nạp lại page của index và khoảng 30 page lá của bảng, vì mỗi khách hàng có khoảng 30 đơn hàng.

> Ở rollback journal, độ trễ đọc không do độ dài một commit quyết định mà do phần thời gian writer giữ PENDING hay EXCLUSIVE. Ở lab, mỗi commit giữ hai mức đó khoảng 3.5 ms, còn khe giữa hai commit chỉ 0.13 ms, nên writer giữ chúng 96% thời gian và reader chỉ đọc được trung vị 4 câu mỗi giây. Busy timeout dài hơn cho reader thêm lần thử, nhưng mỗi lần chỉ có khoảng 4.5% khả năng rơi vào khe. Câu đọc vì vậy chờ từ vài ms tới hơn một giây, và câu chậm nhất chỉ xong khi writer ngừng. Lab không đo ca hết busy timeout.

## 4. Reader và writer ở WAL mode

Ở WAL mode, writer nối frame vào cuối `-wal`, còn reader đọc snapshot của nó: các frame tới `mxFrame` lúc transaction đọc bắt đầu. Hai bên không cần lock chung nào, nên không chờ nhau. Cái giá nằm ở checkpoint: frame chỉ được chép vào file database tới read mark nhỏ nhất của reader đang đọc. Cấu trúc wal-index, read mark và checkpoint nằm ở [wal.md mục 3](../recovery/wal/wal.md#3-reader-và-read-mark) và [mục 4](../recovery/wal/wal.md#4-checkpoint). Mục này đo chúng khi reader và writer chạy cùng lúc.

### 4.1. Snapshot của reader

Chương trình đầu tiên dưới đây cho reader R mở transaction đọc trên bảng `orders` 1000 dòng, rồi writer W commit 10 transaction, mỗi transaction 100 dòng. Sau mỗi commit, R đếm lại trong transaction cũ. R in snapshot của nó, đọc thẳng từ struct `Wal` của connection: slot read mark, `mxFrame` của snapshot và `minFrame`. Cạnh đó là header chung trong `-shm`: `mxFrame`, `nBackfill` và năm read mark. Cuối cùng R commit và đếm trong một transaction đọc mới. Kịch bản chạy 5 lần. Bản ghi của mỗi lần không chứa thời gian, và năm bản được so bằng md5.

<details>
<summary>Code</summary>

```c
/* snap.c: a WAL reader keeps its snapshot while a writer commits
 * (SQLite 3.53.4, journal_mode=WAL, synchronous=FULL, page_size 4096).
 *
 * shop.db starts with 1000 rows in orders. Reader R (one process) runs
 * BEGIN and SELECT count(*) and keeps that read transaction open. Writer W
 * (another process) commits 10 transactions of 100 rows each. After each
 * commit R runs SELECT count(*) again inside its old transaction. Then R
 * commits and counts in a new read transaction. The parent orders every
 * step through pipes. The program includes sqlite3.c so that R can print
 * its own Wal object (readLock slot, snapshot hdr.mxFrame, minFrame) and
 * the shared wal-index header in -shm (mxFrame, nBackfill, aReadMark[]).
 * W times each COMMIT statement. R runs on CPU 8, W on CPU 6, the parent
 * on CPU 10.
 * The scenario runs RUNS times, each on a fresh shop.db. Run k writes its
 * transcript (no times) to snap-run<k>.txt; run 1 is also printed.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall snap.c -lpthread -lm -o snap && ./snap
 */
#include "sqlite3.c"
#include <sched.h>
#include <sys/wait.h>
#include <time.h>

#define RUNS 5
#define COMMITS 10
#define DB "shop.db"
#define CPU_R 8
#define CPU_W 6

struct reply {
  char text[400];
  double ms;
};

struct child {
  pid_t pid;
  int cmd_w, rep_r;
};

static sqlite3 *db;

static void die(const char *what) {
  fprintf(stderr, "%s: %s\n", what, db ? sqlite3_errmsg(db) : "?");
  exit(1);
}

static void exec_sql(const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(sql);
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof set, &set)) perror("sched_setaffinity");
}

static long count_orders(void) {
  sqlite3_stmt *st;
  long n;
  if (sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &st, 0))
    die("prepare");
  if (sqlite3_step(st) != SQLITE_ROW) die("step");
  n = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return n;
}

static Wal *wal(void) { return sqlite3BtreePager(db->aDb[0].pBt)->pWal; }

static void mark(char *out, u32 m) {
  if (m == READMARK_NOT_USED) strcpy(out, "-");
  else sprintf(out, "%u", m);
}

/* Own snapshot (Wal) and the shared wal-index header in -shm. */
static void state(char *out, size_t n) {
  Wal *w = wal();
  volatile WalCkptInfo *ci = walCkptInfo(w);
  char m[5][16];
  for (int i = 0; i < 5; i++) mark(m[i], ci->aReadMark[i]);
  snprintf(out, n,
           "slot=%d snap.mxFrame=%u minFrame=%u | shm: mxFrame=%u "
           "nBackfill=%u aReadMark=[%s,%s,%s,%s,%s]",
           w->readLock, w->hdr.mxFrame, w->minFrame, walIndexHdr(w)->mxFrame,
           ci->nBackfill, m[0], m[1], m[2], m[3], m[4]);
}

static void reader(char cmd, struct reply *r) {
  char st[300];
  sqlite3_stmt *sel;
  long n;
  switch (cmd) {
  case 'b':
    exec_sql("BEGIN");
    n = count_orders();
    state(st, sizeof st);
    snprintf(r->text, sizeof r->text, "R BEGIN; count=%ld  %s", n, st);
    break;
  case 'r':
    n = count_orders();
    state(st, sizeof st);
    snprintf(r->text, sizeof r->text, "R count=%ld  %s", n, st);
    break;
  case 'e':
    exec_sql("COMMIT");
    snprintf(r->text, sizeof r->text, "R COMMIT; slot=%d\n", wal()->readLock);
    /* autocommit SELECT: read the state while its row is pending,
       i.e. while its read transaction is still open */
    sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &sel, 0);
    if (sqlite3_step(sel) != SQLITE_ROW) die("step");
    n = sqlite3_column_int64(sel, 0);
    state(st, sizeof st);
    sqlite3_finalize(sel);
    snprintf(r->text + strlen(r->text), sizeof r->text - strlen(r->text),
             "R SELECT count=%ld  %s", n, st);
    break;
  }
}

static void writer(char cmd, struct reply *r) {
  static int k;
  u32 before = walIndexHdr(wal())->mxFrame, after;
  char pages[64] = "";
  double t;
  (void)cmd;
  k++;
  exec_sql("BEGIN");
  exec_sql("WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq"
           " WHERE n<100) INSERT INTO orders(customer, amount, status)"
           " SELECT printf('cust-%03d', n%250), n*7%1000, 'new' FROM seq");
  t = now_ms();
  exec_sql("COMMIT");
  r->ms = now_ms() - t;
  after = walIndexHdr(wal())->mxFrame;
  for (u32 i = before + 1; i <= after; i++)
    sprintf(pages + strlen(pages), "%s%u", i > before + 1 ? "," : "",
            walFramePgno(wal(), i));
  snprintf(r->text, sizeof r->text,
           "W commit %2d: +100 rows, frames %u-%u (pages %s), shm mxFrame=%u",
           k, before + 1, after, pages, after);
}

static struct child spawn(int cpu, void (*serve)(char, struct reply *)) {
  int cmd[2], rep[2];
  struct child c;
  if (pipe(cmd) || pipe(rep)) exit(1);
  fflush(stdout);
  c.pid = fork();
  if (c.pid == 0) {
    char ch = 0;
    for (int fd = 3; fd < 64; fd++) /* drop pipe ends of other children */
      if (fd != cmd[0] && fd != rep[1]) close(fd);
    pin(cpu);
    if (sqlite3_open(DB, &db)) die("open");
    exec_sql("PRAGMA synchronous=FULL");
    if (serve == writer) count_orders(); /* map -shm before the first commit */
    if (write(rep[1], &ch, 1) != 1) exit(1); /* ready */
    while (read(cmd[0], &ch, 1) == 1) {
      struct reply r = {"", 0};
      serve(ch, &r);
      if (write(rep[1], &r, sizeof r) != sizeof r) exit(1);
    }
    sqlite3_close(db);
    exit(0);
  }
  close(cmd[0]);
  close(rep[1]);
  c.cmd_w = cmd[1];
  c.rep_r = rep[0];
  if (read(c.rep_r, &cmd[0], 1) != 1) exit(1);
  return c;
}

static struct reply ask(struct child *c, char cmd) {
  struct reply r;
  if (write(c->cmd_w, &cmd, 1) != 1) exit(1);
  if (read(c->rep_r, &r, sizeof r) != sizeof r) exit(1);
  return r;
}

static void setup(void) {
  unlink(DB);
  unlink(DB "-wal");
  unlink(DB "-shm");
  if (sqlite3_open(DB, &db)) die("open");
  exec_sql("PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
           "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, status TEXT);"
           "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq"
           " WHERE n<1000) INSERT INTO orders(customer, amount, status)"
           " SELECT printf('cust-%03d', n%250), n*7%1000, 'paid' FROM seq");
  sqlite3_close(db); /* last connection: checkpoint, delete shop.db-wal */
  db = 0;
}

static int cmp(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}

int main(void) {
  double ms[RUNS * COMMITS];
  int nms = 0;
  pin(10);
  printf("shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; "
         "R on CPU %d, W on CPU %d; %d runs\n", CPU_R, CPU_W, RUNS);
  for (int run = 1; run <= RUNS; run++) {
    char name[32];
    FILE *f;
    struct child r, w;
    struct reply x;
    setup();
    sprintf(name, "snap-run%d.txt", run);
    f = fopen(name, "w");
    r = spawn(CPU_R, reader);
    w = spawn(CPU_W, writer);
    x = ask(&r, 'b');
    fprintf(f, "%s\n", x.text);
    for (int k = 0; k < COMMITS; k++) {
      x = ask(&w, 'c');
      ms[nms++] = x.ms;
      fprintf(f, "%s\n", x.text);
      x = ask(&r, 'r');
      fprintf(f, "%s\n", x.text);
    }
    x = ask(&r, 'e');
    fprintf(f, "%s\n", x.text);
    close(r.cmd_w); /* EOF ends the child loop */
    close(w.cmd_w);
    close(r.rep_r);
    close(w.rep_r);
    waitpid(r.pid, 0, 0);
    waitpid(w.pid, 0, 0);
    fclose(f);
    if (run == 1) {
      char line[512];
      f = fopen(name, "r");
      printf("run 1 transcript (%s):\n", name);
      while (fgets(line, sizeof line, f)) printf("  %s", line);
      fclose(f);
    }
  }
  qsort(ms, nms, sizeof ms[0], cmp);
  printf("W COMMIT time, %d commits (%d per run x %d runs): median %.1f ms, "
         "min %.1f ms, max %.1f ms\n", nms, COMMITS, RUNS,
         (ms[nms / 2 - 1] + ms[nms / 2]) / 2, ms[0], ms[nms - 1]);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall snap.c -lpthread -lm -o snap && cut -d" " -f1-3 /proc/loadavg && ./snap && cut -d" " -f1-3 /proc/loadavg
# -> 7.72 6.73 5.09
# -> shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; R on CPU 8, W on CPU 6; 5 runs
# -> run 1 transcript (snap-run1.txt):
# ->   R BEGIN; count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=0 nBackfill=0 aReadMark=[0,-,-,-,-]
# ->   W commit  1: +100 rows, frames 1-4 (pages 1,2,8,9), shm mxFrame=4
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=4 nBackfill=0 aReadMark=[0,0,-,-,-]
# ->   W commit  2: +100 rows, frames 5-5 (pages 9), shm mxFrame=5
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=5 nBackfill=0 aReadMark=[0,4,-,-,-]
# ->   W commit  3: +100 rows, frames 6-9 (pages 1,2,9,10), shm mxFrame=9
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=9 nBackfill=0 aReadMark=[0,5,-,-,-]
# ->   W commit  4: +100 rows, frames 10-13 (pages 1,2,10,11), shm mxFrame=13
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=13 nBackfill=0 aReadMark=[0,9,-,-,-]
# ->   W commit  5: +100 rows, frames 14-14 (pages 11), shm mxFrame=14
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=14 nBackfill=0 aReadMark=[0,13,-,-,-]
# ->   W commit  6: +100 rows, frames 15-18 (pages 1,2,11,12), shm mxFrame=18
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=18 nBackfill=0 aReadMark=[0,14,-,-,-]
# ->   W commit  7: +100 rows, frames 19-19 (pages 12), shm mxFrame=19
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=19 nBackfill=0 aReadMark=[0,18,-,-,-]
# ->   W commit  8: +100 rows, frames 20-23 (pages 1,2,12,13), shm mxFrame=23
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=23 nBackfill=0 aReadMark=[0,19,-,-,-]
# ->   W commit  9: +100 rows, frames 24-24 (pages 13), shm mxFrame=24
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=24 nBackfill=0 aReadMark=[0,23,-,-,-]
# ->   W commit 10: +100 rows, frames 25-28 (pages 1,2,13,14), shm mxFrame=28
# ->   R count=1000  slot=0 snap.mxFrame=0 minFrame=0 | shm: mxFrame=28 nBackfill=0 aReadMark=[0,24,-,-,-]
# ->   R COMMIT; slot=-1
# ->   R SELECT count=2000  slot=1 snap.mxFrame=28 minFrame=1 | shm: mxFrame=28 nBackfill=0 aReadMark=[0,28,-,-,-]
# -> W COMMIT time, 50 commits (10 per run x 5 runs): median 1.3 ms, min 1.1 ms, max 2.9 ms
# -> 7.72 6.73 5.09
md5sum snap-run*.txt
# -> 201a3b919802513b53045b0bca0dd856  snap-run1.txt
# -> 201a3b919802513b53045b0bca0dd856  snap-run2.txt
# -> 201a3b919802513b53045b0bca0dd856  snap-run3.txt
# -> 201a3b919802513b53045b0bca0dd856  snap-run4.txt
# -> 201a3b919802513b53045b0bca0dd856  snap-run5.txt
./sqlite3 shop.db "SELECT pagetype, group_concat(pageno||':'||ncell, ' ') FROM dbstat WHERE name='orders' GROUP BY pagetype"
# -> internal|2:11
# -> leaf|3:177 4:171 5:171 6:171 7:171 8:173 9:179 10:178 11:179 12:179 13:179 14:72
```

</details>

- **Trạng thái đầu.** `aReadMark=[0,-,-,-,-]`: khi dựng lại wal-index, slot 0 nhận 0 và slot 1 tới 4 nhận giá trị "chưa dùng" ([`wal.c` dòng 1581-1588](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1581-L1588)). Chương trình in `-` cho giá trị đó, tức `0xffffffff` ([`wal.c` dòng 401](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L401)).
- **R ở slot 0 và chỉ đọc file database.** Lúc R bắt đầu, `nBackfill` bằng `mxFrame` (đều 0). Khi đó reader lấy read lock của slot 0 và bỏ qua WAL ([`wal.c` dòng 3134-3163](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3134-L3163)). Với slot 0, tìm page trong WAL luôn trả frame 0, tức page đọc từ file database ([dòng 3544-3546](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3544-L3546)).
- **R vẫn đếm 1000.** `snap.mxFrame` của R đứng ở 0, trong khi `mxFrame` chung tăng 4, 5, 9, ..., 28. Câu `SELECT` thứ hai trở đi trong cùng transaction không mở transaction đọc mới ([`btree.c` dòng 3614-3615](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3614-L3615)), nên snapshot không đổi. File database cũng chưa có dòng nào của W: `nBackfill` đứng ở 0, vì 28 frame còn dưới ngưỡng autocheckpoint 1000 frame ([`sqliteLimit.h` dòng 168-169](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteLimit.h#L168-L169)). [wal.html mục 2.2](https://www.sqlite.org/wal.html#concurrency) gọi điểm này là *"end mark"*, và viết rằng nó *"is unchanged for the duration of the transaction"*.
- **Mỗi commit ghi 4 hay 1 frame.** Commit làm tràn page lá cuối thì `balance_quick()` thêm một page lá mới và chèn một cell vào page cha ([`btree.c` dòng 7990-7992](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L7990-L7992), [btree.md mục 6.3](../btree/btree.md#63-balance_quick)). Page mới nằm ở cuối file, nên kích thước database ở page 1 cũng đổi ([`btree.c` dòng 6776-6800](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6776-L6800)). Commit 1 vì vậy ghi page 1, page gốc 2, page lá cũ 8 và page lá mới 9: 4 frame. Commit vừa đủ chỗ trong page lá hiện tại chỉ ghi page đó: 1 frame. Lệnh `dbstat` cuối Output cho thấy mỗi page lá đầy chứa 171 tới 179 dòng, nên 100 dòng lúc vừa, lúc tràn.
- **`aReadMark[1]` sau commit k bằng `mxFrame` sau commit k-1.** Đó là mark của W, vì mỗi transaction ghi bắt đầu bằng một transaction đọc. Khi chưa slot nào trong 1 tới 4 có mark bằng `mxFrame`, W lấy lock độc quyền trên slot đầu tiên lấy được và ghi `mxFrame` vào đó ([`wal.c` dòng 3182-3205](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3182-L3205)). Slot 1 rảnh vì R giữ slot 0.
- **Transaction đọc mới thấy 2000 dòng.** Sau `COMMIT`, R không còn slot (`slot=-1`, [`wal.c` dòng 3506-3515](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3506-L3515)). Câu `SELECT` mới chép header mới, lấy slot 1 với mark 28, và đặt `minFrame = nBackfill + 1 = 1` ([dòng 3259](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3259)).
- **5 bản transcript cùng md5**: output tất định, vì thứ tự do pipe quyết định.
- **`W COMMIT time` trung vị 1.3 ms (min 1.1, max 2.9 ms, 50 commit).** Với `synchronous=FULL`, mỗi commit sync `-wal` một lần ([`wal.c` dòng 4195-4213](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4195-L4213)).

Chương trình thứ hai đo hai chiều. W commit 200 transaction một dòng, một lần không có reader, một lần trong lúc R giữ một transaction đọc. R chạy 51 câu `SELECT count(*)` autocommit, một lần không có writer, một lần trong lúc W giữ lock `WRITE` bằng `BEGIN IMMEDIATE` và một `INSERT` chưa commit. Cả hai có busy timeout 5000 ms, nên nếu phải chờ thì busy handler sẽ ngủ và bị đếm. Mỗi trường hợp chạy 5 lần.

<details>
<summary>Code</summary>

```c
/* rwtime.c: in WAL mode a reader does not delay a writer and a writer
 * does not delay a reader (SQLite 3.53.4, synchronous=FULL, page 4096).
 *
 * (a) Writer W commits 200 one-row transactions (autocommit INSERT into
 *     orders), once with no reader and once while reader R holds a read
 *     transaction (BEGIN + SELECT count(*)) for the whole time.
 * (b) R runs one autocommit SELECT count(*), once with no writer and once
 *     while W holds the WAL write lock (BEGIN IMMEDIATE + INSERT, not yet
 *     committed). The order of the two cases alternates between runs.
 * Both processes set sqlite3_busy_timeout(5000). The program replaces the
 * xSleep method of the unix VFS to count every sleep of the busy handler,
 * the xShmLock method of the database file to record the -shm locks R
 * takes during the first timed SELECT, and the xSync method of the
 * database and WAL files to add up the time W spends in fdatasync(). Each case runs RUNS times on a fresh
 * shop.db (1000 orders). W runs on CPU 6, R on CPU 8, the parent on CPU 10.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall rwtime.c -lpthread -lm -o rwtime && ./rwtime
 */
#include "sqlite3.c"
#include <sched.h>
#include <sys/wait.h>
#include <time.h>

#define RUNS 5
#define COMMITS 200
#define SELECTS 51
#define DB "shop.db"

struct reply {
  double ms, max, sync_ms, slowest;
  int syncs;
  long count;
  int sleeps;
  unsigned mx_frame;
  char trace[200];
};

struct child {
  pid_t pid;
  int cmd_w, rep_r;
};

static sqlite3 *db;
static int sleeps;
static int (*real_sleep)(sqlite3_vfs *, int);
static sqlite3_io_methods traced;
static int (*real_shm_lock)(sqlite3_file *, int, int, int);
static int tracing;
static int (*real_sync)(sqlite3_file *, int);
static double sync_ms;
static int syncs;
static char trace[200];

static void die(const char *what) {
  fprintf(stderr, "%s: %s (%d) pid %d\n", what, db ? sqlite3_errmsg(db) : "?", db ? sqlite3_extended_errcode(db) : 0, getpid());
  exit(1);
}

static void exec_sql(const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(sql);
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof set, &set)) perror("sched_setaffinity");
}

static long count_orders(void) {
  sqlite3_stmt *st;
  long n;
  if (sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &st, 0))
    die("prepare");
  if (sqlite3_step(st) != SQLITE_ROW) die("step");
  n = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return n;
}

static Wal *wal(void) { return sqlite3BtreePager(db->aDb[0].pBt)->pWal; }

static int count_sleep(sqlite3_vfs *vfs, int us) {
  sleeps++;
  return real_sleep(vfs, us);
}

static const char *lock_name(int ofst) {
  static const char *names[] = {"WRITE", "CKPT", "RECOVER", "READ0",
                                "READ1", "READ2", "READ3", "READ4"};
  return names[ofst];
}

static int trace_shm_lock(sqlite3_file *f, int ofst, int n, int flags) {
  int rc = real_shm_lock(f, ofst, n, flags);
  if (tracing)
    sprintf(trace + strlen(trace), "%s%s %s %s(byte %d)%s",
            trace[0] ? "; " : "",
            flags & SQLITE_SHM_LOCK ? "lock" : "unlock",
            flags & SQLITE_SHM_SHARED ? "SHARED" : "EXCL", lock_name(ofst),
            120 + ofst, rc == SQLITE_OK ? "" : " BUSY");
  return rc;
}

static int time_sync(sqlite3_file *f, int flags) {
  double t = now_ms();
  int rc = real_sync(f, flags);
  sync_ms += now_ms() - t;
  syncs++;
  return rc;
}

static void open_db(int cpu) {
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  sqlite3_file *f;
  pin(cpu);
  real_sleep = vfs->xSleep;
  vfs->xSleep = count_sleep;
  if (sqlite3_open(DB, &db)) die("open");
  sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &f);
  traced = *f->pMethods;
  real_shm_lock = traced.xShmLock;
  traced.xShmLock = trace_shm_lock;
  real_sync = traced.xSync;
  traced.xSync = time_sync;
  f->pMethods = &traced;
  sqlite3_busy_timeout(db, 5000);
  exec_sql("PRAGMA synchronous=FULL");
  count_orders(); /* opens shop.db-wal */
  if (wal()->pWalFd->pMethods != f->pMethods) wal()->pWalFd->pMethods = &traced;
}

static int cmp(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}

static void serve(char cmd, struct reply *r) {
  double t, v[SELECTS];
  sleeps = 0;
  switch (cmd) {
  case 'i': { /* W: 200 one-row commits */
    unsigned last = 0, hist[8] = {0};
    sync_ms = 0;
    syncs = 0;
    t = now_ms();
    for (int k = 0; k < COMMITS; k++) {
      double t1 = now_ms();
      exec_sql("INSERT INTO orders(customer, amount, status)"
               " VALUES('cust-007', 70, 'new')");
      if (now_ms() - t1 > r->slowest) r->slowest = now_ms() - t1;
      hist[walIndexHdr(wal())->mxFrame - last]++; /* frames per commit */
      last = walIndexHdr(wal())->mxFrame;
    }
    r->ms = now_ms() - t;
    r->mx_frame = last;
    r->sync_ms = sync_ms;
    r->syncs = syncs;
    for (int n = 1; n < 8; n++)
      if (hist[n])
        sprintf(r->trace + strlen(r->trace), "%s%u x %d", r->trace[0] ? ", " : "",
                hist[n], n);
    break;
  }
  case 'h': /* W: take the write lock and keep it */
    exec_sql("BEGIN IMMEDIATE");
    exec_sql("INSERT INTO orders(customer, amount, status)"
             " VALUES('cust-007', 70, 'new')");
    r->mx_frame = wal()->writeLock;
    break;
  case 'u': /* W: give it back */
    exec_sql("ROLLBACK");
    break;
  case 'b': /* R: open a read transaction and keep it */
    exec_sql("BEGIN");
    r->count = count_orders();
    break;
  case 'e': /* R: count inside the old transaction, then end it */
    r->count = count_orders();
    exec_sql("COMMIT");
    break;
  case 'w': /* R: warm-up */
    r->count = count_orders();
    break;
  case 's': /* R: SELECTS timed autocommit SELECTs, median and max */
    for (int k = 0; k < SELECTS; k++) {
      trace[0] = 0;
      tracing = k == 0;
      t = now_ms();
      r->count = count_orders();
      v[k] = now_ms() - t;
      tracing = 0;
      if (k == 0) strcpy(r->trace, trace);
    }
    qsort(v, SELECTS, sizeof v[0], cmp);
    r->ms = v[SELECTS / 2];
    r->max = v[SELECTS - 1];
    break;
  }
  r->sleeps = sleeps;
}

static struct child spawn(int cpu) {
  int cmd[2], rep[2];
  struct child c;
  if (pipe(cmd) || pipe(rep)) exit(1);
  fflush(stdout);
  c.pid = fork();
  if (c.pid == 0) {
    char ch;
    for (int fd = 3; fd < 64; fd++) /* drop pipe ends of other children */
      if (fd != cmd[0] && fd != rep[1]) close(fd);
    open_db(cpu);
    if (write(rep[1], &ch, 1) != 1) exit(1); /* ready */
    while (read(cmd[0], &ch, 1) == 1) {
      struct reply r;
      memset(&r, 0, sizeof r);
      serve(ch, &r);
      if (write(rep[1], &r, sizeof r) != sizeof r) exit(1);
    }
    sqlite3_close(db);
    exit(0);
  }
  close(cmd[0]);
  close(rep[1]);
  c.cmd_w = cmd[1];
  c.rep_r = rep[0];
  if (read(c.rep_r, &cmd[0], 1) != 1) exit(1);
  return c;
}

static struct reply ask(struct child *c, char cmd) {
  struct reply r;
  if (write(c->cmd_w, &cmd, 1) != 1) exit(1);
  if (read(c->rep_r, &r, sizeof r) != sizeof r) exit(1);
  return r;
}

static void finish(struct child *c) {
  close(c->cmd_w);
  close(c->rep_r);
  waitpid(c->pid, 0, 0);
}

static void setup(void) {
  unlink(DB);
  unlink(DB "-wal");
  unlink(DB "-shm");
  if (sqlite3_open(DB, &db)) die("open");
  exec_sql("PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
           "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, status TEXT);"
           "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq"
           " WHERE n<1000) INSERT INTO orders(customer, amount, status)"
           " SELECT printf('cust-%03d', n%250), n*7%1000, 'paid' FROM seq");
  sqlite3_close(db);
  db = 0;
}

static void stats(const char *what, double *v, double scale, const char *unit,
                  int digits) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp);
  printf("  %-26s median %.*f %s, min %.*f, max %.*f\n", what, digits,
         s[RUNS / 2] * scale, unit, digits, s[0] * scale, digits,
         s[RUNS - 1] * scale);
}

int main(void) {
  double a0[RUNS], a1[RUNS], b0[RUNS], b1[RUNS], top = 0;
  char line[RUNS][200];
  struct reply x, first[6];
  int same[6] = {0};
  pin(10);
  printf("shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; W on CPU 6, "
         "R on CPU 8; busy timeout 5000 ms; %d runs per case\n", RUNS);
  for (int run = 0; run < RUNS; run++) {
    struct child r, w;
    struct reply got[6];
    /* (a) without a reader */
    setup();
    w = spawn(6);
    got[0] = ask(&w, 'i');
    a0[run] = got[0].ms;
    sprintf(line[run], "  run %d: no reader %4.0f ms (xSync %4.0f ms, slowest "
            "commit %4.1f ms)", run + 1, got[0].ms, got[0].sync_ms,
            got[0].slowest);
    finish(&w);
    /* (a) with R holding a read transaction */
    setup();
    r = spawn(8);
    w = spawn(6);
    got[1] = ask(&r, 'b');
    got[2] = ask(&w, 'i');
    a1[run] = got[2].ms;
    sprintf(line[run] + strlen(line[run]), "; R holds %4.0f ms (xSync %4.0f "
            "ms, slowest commit %4.1f ms)", got[2].ms, got[2].sync_ms,
            got[2].slowest);
    got[3] = ask(&r, 'e');
    finish(&r);
    finish(&w);
    /* (b) one SELECT, without and with W holding the write lock */
    setup();
    r = spawn(8);
    w = spawn(6);
    ask(&r, 'w');
    for (int k = 0; k < 2; k++) {
      int held = (k + run) % 2;
      if (held) x = ask(&w, 'h');
      got[4 + held] = ask(&r, 's');
      (held ? b1 : b0)[run] = got[4 + held].ms;
      if (held) {
        got[4 + held].mx_frame = x.mx_frame;
        ask(&w, 'u');
      }
    }
    finish(&r);
    finish(&w);
    for (int i = 0; i < 6; i++) {
      if (i >= 4 && got[i].max > top) top = got[i].max;
      got[i].ms = got[i].max = got[i].sync_ms = got[i].slowest = 0;
      if (run == 0) first[i] = got[i];
      same[i] += memcmp(&got[i], &first[i], sizeof got[i]) == 0;
    }
  }
  printf("(a) W: %d one-row commits, total time\n", COMMITS);
  for (int run = 0; run < RUNS; run++) printf("%s\n", line[run]);
  stats("no reader:", a0, 1, "ms", 0);
  stats("R holds a read txn:", a1, 1, "ms", 0);
  stats("no reader, per commit:", a0, 1000.0 / COMMITS, "us", 0);
  stats("R holds, per commit:", a1, 1000.0 / COMMITS, "us", 0);
  printf("  no reader: W busy-handler sleeps %d, xSync calls %d, shm mxFrame "
         "after %u, commits x frames: %s  [%d/%d runs same]\n", first[0].sleeps,
         first[0].syncs, first[0].mx_frame, first[0].trace, same[0], RUNS);
  printf("  R holds:   R count at BEGIN %ld, W busy-handler sleeps %d, xSync "
         "calls %d, shm mxFrame after %u, commits x frames: %s, R count in old "
         "txn %ld  [%d/%d runs same]\n", first[1].count, first[2].sleeps,
         first[2].syncs, first[2].mx_frame, first[2].trace, first[3].count,
         same[1] + same[2] + same[3] == 3 * RUNS ? RUNS : -1, RUNS);
  printf("(b) R: autocommit SELECT count(*), median of %d per run\n",
         SELECTS);
  stats("no writer:", b0, 1000, "us", 0);
  stats("W holds WRITE:", b1, 1000, "us", 0);
  printf("  slowest single SELECT of all %d: %.0f us\n", 2 * RUNS * SELECTS,
         top * 1000);
  printf("  no writer:     count %ld, busy-handler sleeps %d, -shm locks: %s"
         "  [%d/%d runs same]\n", first[4].count, first[4].sleeps,
         first[4].trace, same[4], RUNS);
  printf("  W holds WRITE: W writeLock=%u, count %ld, busy-handler sleeps %d, "
         "-shm locks: %s  [%d/%d runs same]\n", first[5].mx_frame,
         first[5].count, first[5].sleeps, first[5].trace, same[5], RUNS);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall rwtime.c -lpthread -lm -o rwtime && cut -d" " -f1-3 /proc/loadavg && ./rwtime && cut -d" " -f1-3 /proc/loadavg
# -> 7.58 6.92 5.43
# -> shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; W on CPU 6, R on CPU 8; busy timeout 5000 ms; 5 runs per case
# -> (a) W: 200 one-row commits, total time
# ->   run 1: no reader  258 ms (xSync  252 ms, slowest commit  5.3 ms); R holds  248 ms (xSync  240 ms, slowest commit  5.0 ms)
# ->   run 2: no reader  244 ms (xSync  237 ms, slowest commit  4.8 ms); R holds  237 ms (xSync  230 ms, slowest commit  4.9 ms)
# ->   run 3: no reader  244 ms (xSync  236 ms, slowest commit  5.0 ms); R holds  240 ms (xSync  232 ms, slowest commit  3.2 ms)
# ->   run 4: no reader  230 ms (xSync  221 ms, slowest commit  2.6 ms); R holds  233 ms (xSync  225 ms, slowest commit  2.6 ms)
# ->   run 5: no reader  259 ms (xSync  252 ms, slowest commit  5.0 ms); R holds  237 ms (xSync  231 ms, slowest commit  3.9 ms)
# ->   no reader:                 median 244 ms, min 230, max 259
# ->   R holds a read txn:        median 237 ms, min 233, max 248
# ->   no reader, per commit:     median 1219 us, min 1152, max 1295
# ->   R holds, per commit:       median 1187 us, min 1165, max 1241
# ->   no reader: W busy-handler sleeps 0, xSync calls 201, shm mxFrame after 202, commits x frames: 199 x 1, 1 x 3  [5/5 runs same]
# ->   R holds:   R count at BEGIN 1000, W busy-handler sleeps 0, xSync calls 201, shm mxFrame after 202, commits x frames: 199 x 1, 1 x 3, R count in old txn 1000  [5/5 runs same]
# -> (b) R: autocommit SELECT count(*), median of 51 per run
# ->   no writer:                 median 3 us, min 2, max 6
# ->   W holds WRITE:             median 3 us, min 2, max 6
# ->   slowest single SELECT of all 510: 49 us
# ->   no writer:     count 1000, busy-handler sleeps 0, -shm locks: lock SHARED READ0(byte 123); unlock SHARED READ0(byte 123)  [5/5 runs same]
# ->   W holds WRITE: W writeLock=1, count 1000, busy-handler sleeps 0, -shm locks: lock SHARED READ0(byte 123); unlock SHARED READ0(byte 123)  [5/5 runs same]
# -> 7.77 6.97 5.45
```

</details>

- **Reader không làm chậm writer.** 200 commit mất trung vị 244 ms khi không có reader (min-max 230-259 ms) và 237 ms khi R giữ transaction đọc (233-248 ms). Hai khoảng chồng lên nhau. Phần lớn thời gian là `fdatasync()` của `-wal` (221-252 ms trong 230-259 ms). W ngủ 0 lần trong busy handler ở cả hai trường hợp: W cần lock `WRITE` và một slot read mark, không lock nào xung đột với read lock của R.
- **`xSync calls 201`** là 200 lần sync lúc commit cộng một lần sync header của `-wal` mới ([`wal.c` dòng 4121-4124](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4121-L4124)). **`mxFrame after 202`**: 199 commit ghi 1 frame, một commit làm tràn page lá và ghi 3 frame (page 1, page gốc, page lá mới).
- **Writer không làm chậm reader.** `SELECT count(*)` mất trung vị 3 µs ở cả hai trường hợp (min-max 2-6 µs). Câu chậm nhất trong 510 câu mất 49 µs. Busy handler ngủ ít nhất 1 ms ở lần gọi đầu, nên câu 49 µs không thể đã chờ lock, và `busy-handler sleeps 0` xác nhận điều đó. R chỉ lấy rồi bỏ read lock trên `READ0` (byte 123), không đụng byte 120 mà W đang giữ (`W writeLock=1`). R vẫn đếm 1000: `INSERT` chưa commit của W chỉ nằm trong page cache của W.

Snapshot cũng là lý do một transaction đọc rồi ghi có thể nhận `SQLITE_BUSY_SNAPSHOT` (517). Lock `WRITE` chỉ cho connection có snapshot là bản mới nhất lên ghi. Ba ca của lỗi này được đo ở [locking.md mục 8.3](locking/locking.md#83-writer-và-sqlite_busy_snapshot), và mục 6.1 cho thấy nó chặn lost update.

### 4.2. Thông lượng so với DELETE

Phần WAL của Output ở mục 3.3 đo cùng writer và ba reader ở WAL + `FULL` và WAL + `NORMAL`. Bảng dưới gom các trung vị chính của ba cấu hình. Số trong ngoặc là min-max của trung vị từng lần chạy.

<div align="center">

| Cấu hình | Commit/s | Commit p50 (µs) | Câu đọc/s | Đọc p50 (µs) | `fdatasync` mỗi commit |
|:---|---:|---:|---:|---:|---:|
| `DELETE` + `FULL` | 246 (15-255) | 3666 (3642-68085) | 4 (2-358) | 43615 (23-779696) | 4.00 |
| WAL + `FULL` | 818 (794-834) | 1155 (1140-1200) | 189606 (168488-202248) | 11 (10-11) | 1.01 |
| WAL + `NORMAL` | 8308 (7804-8916) | 25 (22-27) | 102416 (93650-103847) | 16 (16-17) | 2 lần trong 300 commit |

</div>

- **Commit.** Ở WAL + `FULL`, commit trung vị 1155 µs, sát `xSync 1 p50` 1113 µs: một `fdatasync` trên `-wal`. `strace` đếm 301 lần sync `-wal` trong 300 commit, cộng một lần sync thư mục khi `-wal` mới được tạo. Ở WAL + `NORMAL`, commit không sync ([`pager.c` dòng 3692-3695](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3692-L3695)), nên trung vị chỉ 25 µs. Hai lần `fdatasync` trong 300 commit là sync header và sync thư mục của `-wal` mới. Tỉ số commit trung vị `DELETE` / WAL + `FULL` là 3.2, cùng bậc với tỉ số 4 / 1 lần `fdatasync`. Suy luận: thời gian commit chủ yếu là thời gian sync.
- **Số lần sync của từng loại commit.** Ở WAL + `FULL`, 8121 commit thường có 1 `xSync`. Commit ghi lại log từ frame 1 có 2, thêm lần sync header của `-wal` ([`wal.c` dòng 4121-4124](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4121-L4124)). Commit chạy checkpoint có 3 khi chép hết: thêm sync `-wal` trước khi chép ([dòng 2277](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2277)) và sync file database sau khi chép ([dòng 2328-2335](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2328-L2335)). Chỉ chép được một phần thì có 2, vì sync file database chỉ chạy khi chép tới frame cuối. 20 commit 3 `xSync` khớp 4 lần chép hết mỗi lần chạy nhân 5 lần chạy. Ở WAL + `NORMAL`, commit thường không sync, commit ghi lại log sync header một lần, commit chạy checkpoint sync 0, 1 hay 2 lần. Lần fsync thư mục chỉ có ở lần sync đầu tiên của `-wal` vừa tạo ([`os_unix.c` dòng 3941-3954](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3941-L3954)), trước cửa sổ đo, nên mọi commit WAL trong cửa sổ có 0 lần.
- **Số frame mỗi commit.** Đa số commit thêm 2 frame (7848 commit ở `FULL`, 80344 ở `NORMAL`). Suy luận, lab không ghi số page của từng frame: 2 frame là page lá của `orders` và page lá của index. Commit 4, 5, 7, 8 frame là commit tách page của bảng hay index, thêm page mới, page cha và page 1.
- **Lock `WRITE`.** Writer giữ lock `WRITE` trung vị 1149 µs mỗi commit ở `FULL` (min-max 1136-1195 µs) và 22 µs ở `NORMAL` (19-23 µs), tức 99% và 21% thời gian. Reader không cần lock này ([locking.md mục 8.1](locking/locking.md#81-các-byte-lock-trong--shm)). Vì vậy 99% thời gian giữ `WRITE` không chặn ai đọc, khác với 96% thời gian giữ PENDING hay EXCLUSIVE ở `DELETE`.
- **Đọc.** Reader ở WAL không gọi busy handler lần nào trong 10 lần chạy. Nó cũng không ngủ lần nào trong vòng thử lại của `walTryBeginRead()` ([`wal.c` dòng 3042-3076](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3042-L3076)), vòng dành cho lúc wal-index đang đổi. Câu đọc p99 là 89 µs ở `FULL` (min-max 84-110 µs) và 162 µs ở `NORMAL` (152-174 µs). Tỉ số câu đọc mỗi giây WAL + `FULL` / `DELETE` là 47000. Con số này chỉ cho bậc độ lớn, vì câu đọc mỗi giây của `DELETE` dao động 2-358.
- **Câu đọc chậm nhất** mỗi lần chạy mất 224-2022 µs. Lab tách thời gian trên CPU và thời gian trong `xRead`, và thấy hai dạng. Ở dạng đầu, thời gian trên CPU gần bằng thời gian thật, và câu đọc gọi `xRead` nhiều lần để nạp lại page (`554 us, on CPU 555 us, in xRead 419 us (56 calls)`). Ở dạng sau, gần hết thời gian nằm trong một lời gọi `xRead` bị chặn (`2022 us, on CPU 70 us, in xRead 1982 us (1 calls)`). Lab không đo phần bên dưới `xRead`, tức trong ZFS, và không đo phần trên CPU ngoài `xRead` của câu `482 us, on CPU 483 us, in xRead 2 us`. Thời gian CPU lớn hơn thời gian thật 1 µs ở vài dòng vì chương trình đọc đồng hồ CPU trước mốc bắt đầu và sau mốc kết thúc.
- **WAL + `NORMAL` đọc chậm hơn WAL + `FULL`** (tỉ số 0.54). Reader ở `NORMAL` gọi `xRead` 6.1 lần mỗi câu, so với 2.6 ở `FULL`. Khi `-wal` đổi từ lần đọc trước, pager bỏ cả page cache ([`pager.c` dòng 3306-3308](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3306-L3308)), và `-wal` đổi sau mỗi commit: 8308 commit mỗi giây ở `NORMAL`, so với 818 ở `FULL`. Bảng cũng lớn hơn: 54388 so với 32045 đơn hàng lúc kết thúc. Hai lý do này là suy luận, lab không tách phần của từng lý do.
- **Checkpoint tự động.** Khi một câu lệnh xong mà connection ở autocommit, kể cả câu `COMMIT`, `sqlite3_step()` gọi wal hook với số frame hiện có trong `-wal` ([`vdbeapi.c` dòng 884-886](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L884-L886)). Hook mặc định checkpoint khi số đó từ 1000 trở lên ([`main.c` dòng 2484-2496](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L2484-L2496), [`sqliteLimit.h` dòng 168-169](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteLimit.h#L168-L169)). Đa số commit thêm 2 frame, nên ở `FULL` `-wal` chạm 1000 frame sau khoảng 480 commit, không phải sau 1000 commit: `commits per restart`, số commit giữa hai lần ghi lại log từ đầu, là 477. Ở `FULL`, checkpoint đầu tiên của mỗi vòng thường chép hết, nên vòng kết thúc ngay sau đó. Ở `NORMAL` con số là 490, vì checkpoint chép dở thì các commit sau chạy lại checkpoint cho tới khi chép hết (bullet cuối mục).
- **Commit chậm nhất ở WAL + `NORMAL`** mất 10852 µs (min-max 10680-13160 µs). Ở cả 5 lần chạy, đó là commit chạy checkpoint đầu tiên của một vòng `-wal`, với `nFrame` 1000-1004. Checkpoint sync `-wal` trước khi chép ([`wal.c` dòng 2277](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2277)). Ở `NORMAL`, khoảng 1000 frame từ lần ghi lại trước chưa từng được sync, nên lần sync này mất 9672-12633 µs. 4354 commit chạy checkpoint có 1 `xSync` và 258 commit có 2, tức 4612 trong 84302 commit (5.5%), có ít nhất một lần sync của checkpoint. Suy luận từ hai con số đó: `commit p99` 1373 µs của `NORMAL` rơi vào nhóm commit này.
- **Commit chậm nhất ở WAL + `FULL`** mất 5642 µs (min-max 4560-6251 µs). Ở lần chạy 2, 3, 5, đó là một `fdatasync` chậm của commit thường. Ở lần chạy 1 và 4, đó là commit chạy checkpoint. Lần sync `-wal` của checkpoint gần như không còn gì để ghi (`wal 3` và `wal 8` µs), vì mỗi commit đã tự sync. Phần lớn thời gian là sync file database (`db 1583` và `db 2414` µs).
- **Checkpoint dở dang ở `NORMAL`.** Trung vị mỗi lần chạy là 971 checkpoint (min-max 927-1042), chỉ 51 lần chép hết (44-60) và 33 lần ghi lại log từ đầu (32-36). `-wal` dài tới 1244 frame (1208-1335). Ở `FULL` là 5 checkpoint (4-7), 4 lần chép hết, 4 lần ghi lại, tối đa 1004 frame (1001-1005). Checkpoint chỉ chép tới read mark nhỏ nhất của reader đang đọc ([`wal.c` dòng 2228-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2228-L2250)). Writer chỉ ghi lại log từ đầu khi mọi frame đã được chép và không reader nào dùng slot 1 tới 4 ([wal.md mục 5](../recovery/wal/wal.md#5-ghi-lại-log-từ-đầu)). Checkpoint chép dở thì `-wal` vẫn từ 1000 frame trở lên, nên commit sau lại chạy checkpoint. Suy luận, lab không đọc read mark: ở `NORMAL` hai commit cách nhau khoảng 0.1 ms, nên lúc checkpoint chạy thường có một reader giữ snapshot cũ hơn commit mới nhất.

> WAL + `FULL` vẫn sync mỗi commit, nhưng chỉ một lần thay vì bốn, và reader không cần lock nào mà writer giữ. Với một writer ghi liên tục, đó là khác biệt giữa 4 và 189606 câu đọc mỗi giây ở lab này.

### 4.3. Checkpoint starvation

Checkpoint không chép được frame nằm sau read mark của reader đang đọc, vì chép chúng sẽ ghi đè page mà reader đó còn đọc từ file database. [wal.html mục 6](https://www.sqlite.org/wal.html#avoiding_excessively_large_wal_files) gọi đây là checkpoint starvation. Tài liệu viết: *"The checkpoint will do as much work as it can without upsetting the reader, but it cannot run to completion"*. Nó viết tiếp rằng nếu *"there is always at least one active reader"* thì `-wal` *"will grow without bound"*. Lab dưới đây dựng ca đơn giản nhất: một reader giữ một transaction đọc suốt 20000 commit.

Chương trình đầu tiên dưới đây cho W commit 20000 transaction, mỗi transaction chèn một dòng khoảng 100 byte vào `orders`. Reader R, ở process khác, giữ một transaction đọc mở từ sau commit thứ ba. Cứ 2000 commit, W in kích thước `-wal`, header wal-index đọc thẳng từ `-shm`, và kết quả một checkpoint `PASSIVE`. Sau đó R commit, W checkpoint, commit thêm một dòng, rồi chạy `wal_checkpoint(TRUNCATE)`. Lần đối chứng chạy đúng workload đó mà không có R. Database ở `synchronous=NORMAL` và autocheckpoint mặc định. Mỗi chế độ chạy 5 lần, và output được so bằng md5.

<details>
<summary>Code</summary>

```c
/* walgrow.c: a reader that holds one snapshot keeps the -wal file growing
 * (checkpoint starvation), SQLite 3.53.4, journal_mode=WAL.
 *
 * Mode "hold": reader R (a child process) opens a read transaction after
 * three commits of writer W and keeps it. W then commits 20000 single-row
 * transactions on orders (default wal_autocheckpoint, synchronous=NORMAL).
 * Every 2000 commits W prints the -wal size next to 32 + mxFrame * 4120
 * (WAL header + frames of 24 + 4096 bytes), mxFrame, nBackfill and
 * aReadMark[0..4] read straight from the -shm file, and the result of
 * PRAGMA wal_checkpoint(PASSIVE) run right then. Once R holds its snapshot,
 * W prints the -shm locks of both processes from /proc/locks; after the
 * loop, the loop's commits grouped by (frames written, pages added), read
 * from the frame headers in the -wal.
 * Then R commits, W checkpoints again (PASSIVE), commits one more row
 * (the log restarts from frame 1) and runs wal_checkpoint(TRUNCATE).
 * Mode "none": the same writer workload without R (control run).
 * Order between W and R is fixed by two pipes, not by sleeping.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall walgrow.c sqlite3.o -lpthread -lm -o walgrow
 *   ./walgrow hold && ./walgrow none
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

#define DB "shop.db"
#define WAL DB "-wal"
#define SHM DB "-shm"
#define SEED_ROWS 5000
#define COMMITS 20000
#define REPORT_EVERY 2000
#define PAGE 4096
#define WAL_HDR 32
#define FRAME_HDR 24
#define NOT_USED 0xffffffffu /* READMARK_NOT_USED */

static sqlite3 *w_db;
static sqlite3_stmt *w_ins;
static int next_id = 1;

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, db ? sqlite3_errmsg(db) : "error");
  exit(1);
}

static void exec(sqlite3 *db, const char *sql) {
  char *err = 0;
  if (sqlite3_exec(db, sql, 0, 0, &err) != SQLITE_OK) {
    fprintf(stderr, "%s: %s\n", sql, err);
    exit(1);
  }
}

static long long query_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  long long v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return v;
}

static long long file_size(const char *path) {
  struct stat sb;
  return stat(path, &sb) == 0 ? (long long)sb.st_size : -1;
}

static long long wal_bytes(long long frames) {
  return WAL_HDR + frames * (FRAME_HDR + PAGE);
}

/* Read the wal-index header straight from the -shm file: mxFrame at byte
 * 16, nBackfill at 96, aReadMark[0..4] at 100..119 (native byte order).
 * The descriptor stays open until W closes: a close() on any descriptor of
 * the -shm would drop every POSIX lock this process holds on it. */
struct shm_state {
  uint32_t mx_frame, n_backfill, read_mark[5];
};
static int shm_fd = -1;

static struct shm_state read_shm(void) {
  struct shm_state s;
  if (shm_fd < 0) shm_fd = open(SHM, O_RDONLY);
  if (shm_fd < 0 || pread(shm_fd, &s.mx_frame, 4, 16) != 4 ||
      pread(shm_fd, &s.n_backfill, 4, 96) != 4 ||
      pread(shm_fd, s.read_mark, 20, 100) != 20) {
    perror(SHM);
    exit(1);
  }
  return s;
}

static void print_marks(const uint32_t *m) {
  printf("marks");
  for (int i = 0; i < 5; i++) {
    if (m[i] == NOT_USED) printf(" NU");
    else printf(" %u", m[i]);
  }
}

static void print_state(const char *label) {
  struct shm_state s = read_shm();
  long long sz = file_size(WAL);
  printf("%-14s wal %8lld B %4.1f MiB, 32+mxFrame*4120 %8lld | mxFrame %5u "
         "nBackfill %5u | ",
         label, sz, sz / 1048576.0, wal_bytes(s.mx_frame), s.mx_frame,
         s.n_backfill);
  print_marks(s.read_mark);
  printf("\n");
}

static void checkpoint(const char *mode) {
  char sql[64];
  sqlite3_stmt *st;
  snprintf(sql, sizeof sql, "PRAGMA wal_checkpoint(%s)", mode);
  if (sqlite3_prepare_v2(w_db, sql, -1, &st, 0) != SQLITE_OK) die(w_db, sql);
  if (sqlite3_step(st) != SQLITE_ROW) die(w_db, sql);
  printf("%-14s busy|log|checkpointed %d|%d|%d\n", mode,
         sqlite3_column_int(st, 0), sqlite3_column_int(st, 1),
         sqlite3_column_int(st, 2));
  sqlite3_finalize(st);
}

/* One autocommit transaction: one order with a 100-byte note. */
static void insert_order(void) {
  char note[101];
  int id = next_id++;
  int n = snprintf(note, sizeof note, "order %d, standard delivery", id);
  memset(note + n, '.', 100 - n);
  sqlite3_bind_int(w_ins, 1, id);
  sqlite3_bind_text(w_ins, 2, "customer", -1, SQLITE_STATIC);
  sqlite3_bind_int(w_ins, 3, 100 + id % 900);
  sqlite3_bind_text(w_ins, 4, note, 100, SQLITE_TRANSIENT);
  if (sqlite3_step(w_ins) != SQLITE_DONE) die(w_db, "insert");
  sqlite3_reset(w_ins);
}

/* Frames per commit in frames [first, last] of the -wal, from the frame
 * headers: big-endian page number at byte 0, and at byte 4 the database
 * size in pages, nonzero only on the last frame of a commit. Each commit is
 * counted by (frames, pages added since the previous commit). */
static void frames_per_commit(uint32_t first, uint32_t last, long long pages) {
  int fd = open(WAL, O_RDONLY);
  long hist[8][4] = {{0}};
  long with_page1 = 0, multi = 0;
  int n = 0, has_page1 = 0;
  for (uint32_t f = first; f <= last; f++) {
    unsigned char h[8];
    if (pread(fd, h, 8, wal_bytes(f - 1)) != 8) break;
    uint32_t pgno = (uint32_t)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3];
    uint32_t size = (uint32_t)h[4] << 24 | h[5] << 16 | h[6] << 8 | h[7];
    n++;
    if (pgno == 1) has_page1 = 1;
    if (size) {
      long long added = size - pages;
      if (n < 8 && added >= 0 && added < 4) hist[n][added]++;
      if (n > 1) {
        multi++;
        with_page1 += has_page1;
      }
      pages = size;
      n = 0;
      has_page1 = 0;
    }
  }
  close(fd);
  printf("commits in the loop by (frames, new pages):");
  for (int i = 1; i < 8; i++)
    for (int k = 0; k < 4; k++)
      if (hist[i][k]) printf(" (%d,+%d) x%ld", i, k, hist[i][k]);
  printf("; multi-frame commits with page 1: %ld of %ld\n", with_page1, multi);
}

/* Print the -shm locks held by each role, from /proc/locks, sorted. */
static int cmp_line(const void *x, const void *y) {
  return strcmp((const char *)x, (const char *)y);
}

static void print_shm_locks(pid_t r_pid) {
  struct stat sb;
  char line[256], out[16][80];
  int n_out = 0;
  FILE *f = fopen("/proc/locks", "r");
  if (!f || stat(SHM, &sb) != 0) return;
  while (fgets(line, sizeof line, f) && n_out < 16) {
    char kind[16], mode[16], dev_ino[64], end[32];
    int pid;
    long start;
    unsigned long ino;
    if (sscanf(line, "%*s %15s %*s %15s %d %63s %ld %31s", kind, mode, &pid,
               dev_ino, &start, end) != 6)
      continue;
    char *p = strrchr(dev_ino, ':');
    if (!p || sscanf(p + 1, "%lu", &ino) != 1 || ino != sb.st_ino) continue;
    const char *who = pid == getpid() ? "W" : pid == r_pid ? "R" : "?";
    char what[16];
    if (start == 128) snprintf(what, sizeof what, "DMS");
    else if (start >= 123 && start <= 127)
      snprintf(what, sizeof what, "READ%ld", start - 123);
    else snprintf(what, sizeof what, "other");
    snprintf(out[n_out++], sizeof out[0], "%s %s %s byte %ld (%s)", who, kind,
             mode, start, what);
  }
  fclose(f);
  qsort(out, n_out, sizeof out[0], cmp_line);
  for (int i = 0; i < n_out; i++) printf("  /proc/locks -shm: %s\n", out[i]);
}

/* Reader R: commands over a pipe. 'b' = BEGIN + count, 'c' = count + COMMIT,
 * 'q' = quit. Each reply is the row count R sees. */
static void reader(int cmd_r, int ack_w) {
  sqlite3 *db = 0;
  char cmd;
  while (read(cmd_r, &cmd, 1) == 1) {
    long long n = -1;
    if (cmd == 'b') {
      if (sqlite3_open(DB, &db) != SQLITE_OK) die(db, "R open");
      exec(db, "BEGIN");
      n = query_int(db, "SELECT count(*) FROM orders");
    } else if (cmd == 'c') {
      n = query_int(db, "SELECT count(*) FROM orders");
      exec(db, "COMMIT");
    } else {
      break;
    }
    if (write(ack_w, &n, sizeof n) != sizeof n) exit(1);
  }
  sqlite3_close(db);
  exit(0);
}

static long long ask(int cmd_w, int ack_r, char cmd) {
  long long n;
  if (write(cmd_w, &cmd, 1) != 1 || read(ack_r, &n, sizeof n) != sizeof n) {
    perror("pipe");
    exit(1);
  }
  return n;
}

int main(int argc, char **argv) {
  int hold = argc > 1 && strcmp(argv[1], "hold") == 0;
  int cmd[2], ack[2];
  pid_t r_pid = 0;

  unlink(DB);
  unlink(WAL);
  unlink(SHM);
  if (hold) {
    if (pipe(cmd) || pipe(ack)) return 1;
    r_pid = fork();
    if (r_pid == 0) {
      close(cmd[1]);
      close(ack[0]);
      reader(cmd[0], ack[1]);
    }
    close(cmd[0]);
    close(ack[1]);
  }

  if (sqlite3_open(DB, &w_db) != SQLITE_OK) die(w_db, "W open");
  exec(w_db, "PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
             "PRAGMA synchronous=NORMAL;"
             "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
             " amount INTEGER, note TEXT)");
  if (sqlite3_prepare_v2(w_db, "INSERT INTO orders VALUES(?,?,?,?)", -1,
                         &w_ins, 0) != SQLITE_OK)
    die(w_db, "prepare");
  exec(w_db, "BEGIN");
  for (int i = 0; i < SEED_ROWS; i++) insert_order();
  exec(w_db, "COMMIT");
  printf("mode %s: orders %lld rows, page_size %lld, synchronous %lld, "
         "wal_autocheckpoint %lld\n",
         hold ? "hold (reader R keeps a snapshot)" : "none (no reader)",
         query_int(w_db, "SELECT count(*) FROM orders"),
         query_int(w_db, "PRAGMA page_size"),
         query_int(w_db, "PRAGMA synchronous"),
         query_int(w_db, "PRAGMA wal_autocheckpoint"));
  checkpoint("TRUNCATE");
  print_state("seeded");

  for (int i = 0; i < 3; i++) insert_order();
  print_state("3 commits");
  if (hold) {
    printf("R BEGIN; SELECT count(*) -> %lld\n", ask(cmd[1], ack[0], 'b'));
    print_state("R holds");
    print_shm_locks(r_pid);
  }

  long long pages0 = query_int(w_db, "PRAGMA page_count");
  uint32_t frames0 = read_shm().mx_frame;
  long long max_wal = 0;
  for (int c = 1; c <= COMMITS; c++) {
    insert_order();
    long long sz = file_size(WAL);
    if (sz > max_wal) max_wal = sz;
    if (c % REPORT_EVERY == 0) {
      char label[32];
      snprintf(label, sizeof label, "commits %5d", c);
      print_state(label);
      checkpoint("PASSIVE");
    }
  }
  long long new_pages = query_int(w_db, "PRAGMA page_count") - pages0;
  long long frames = read_shm().mx_frame - frames0;
  printf("loop: %d commits, page_count +%lld", COMMITS, new_pages);
  if (hold) {
    printf(", mxFrame +%lld\n", frames);
    frames_per_commit(frames0 + 1, frames0 + frames, pages0);
  } else {
    printf("\n");
  }
  printf("largest -wal during the loop: %lld B = 32 + %lld frames * 4120 "
         "(%.1f MiB)\n",
         max_wal, (max_wal - WAL_HDR) / (FRAME_HDR + PAGE),
         max_wal / 1048576.0);

  if (hold) {
    printf("R SELECT count(*); COMMIT -> %lld\n", ask(cmd[1], ack[0], 'c'));
    print_state("R committed");
    checkpoint("PASSIVE");
    print_state("after PASSIVE");
  }
  insert_order();
  print_state("1 more commit");
  checkpoint("TRUNCATE");
  print_state("after TRUNCATE");

  if (hold) {
    if (write(cmd[1], "q", 1) != 1) return 1;
    waitpid(r_pid, 0, 0);
  }
  sqlite3_finalize(w_ins);
  sqlite3_close(w_db);
  close(shm_fd);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall walgrow.c sqlite3.o -lpthread -lm -o walgrow
./walgrow hold | tee hold.txt
# -> mode hold (reader R keeps a snapshot): orders 5000 rows, page_size 4096, synchronous 1, wal_autocheckpoint 1000
# -> TRUNCATE       busy|log|checkpointed 0|0|0
# -> seeded         wal        0 B  0.0 MiB, 32+mxFrame*4120       32 | mxFrame     0 nBackfill     0 | marks 0 0 NU NU NU
# -> 3 commits      wal    12392 B  0.0 MiB, 32+mxFrame*4120    12392 | mxFrame     3 nBackfill     0 | marks 0 2 NU NU NU
# -> R BEGIN; SELECT count(*) -> 5003
# -> R holds        wal    12392 B  0.0 MiB, 32+mxFrame*4120    12392 | mxFrame     3 nBackfill     0 | marks 0 3 NU NU NU
# ->   /proc/locks -shm: R POSIX READ byte 124 (READ1)
# ->   /proc/locks -shm: R POSIX READ byte 128 (DMS)
# ->   /proc/locks -shm: W POSIX READ byte 128 (DMS)
# -> commits  2000  wal  8755032 B  8.3 MiB, 32+mxFrame*4120  8755032 | mxFrame  2125 nBackfill     3 | marks 0 3 2122 NU NU
# -> PASSIVE        busy|log|checkpointed 0|2125|3
# -> commits  4000  wal 17489432 B 16.7 MiB, 32+mxFrame*4120 17489432 | mxFrame  4245 nBackfill     3 | marks 0 3 4244 NU NU
# -> PASSIVE        busy|log|checkpointed 0|4245|3
# -> commits  6000  wal 26232072 B 25.0 MiB, 32+mxFrame*4120 26232072 | mxFrame  6367 nBackfill     3 | marks 0 3 6366 NU NU
# -> PASSIVE        busy|log|checkpointed 0|6367|3
# -> commits  8000  wal 34966472 B 33.3 MiB, 32+mxFrame*4120 34966472 | mxFrame  8487 nBackfill     3 | marks 0 3 8486 NU NU
# -> PASSIVE        busy|log|checkpointed 0|8487|3
# -> commits 10000  wal 43709112 B 41.7 MiB, 32+mxFrame*4120 43709112 | mxFrame 10609 nBackfill     3 | marks 0 3 10608 NU NU
# -> PASSIVE        busy|log|checkpointed 0|10609|3
# -> commits 12000  wal 52451752 B 50.0 MiB, 32+mxFrame*4120 52451752 | mxFrame 12731 nBackfill     3 | marks 0 3 12730 NU NU
# -> PASSIVE        busy|log|checkpointed 0|12731|3
# -> commits 14000  wal 61194392 B 58.4 MiB, 32+mxFrame*4120 61194392 | mxFrame 14853 nBackfill     3 | marks 0 3 14852 NU NU
# -> PASSIVE        busy|log|checkpointed 0|14853|3
# -> commits 16000  wal 69937032 B 66.7 MiB, 32+mxFrame*4120 69937032 | mxFrame 16975 nBackfill     3 | marks 0 3 16974 NU NU
# -> PASSIVE        busy|log|checkpointed 0|16975|3
# -> commits 18000  wal 78671432 B 75.0 MiB, 32+mxFrame*4120 78671432 | mxFrame 19095 nBackfill     3 | marks 0 3 19094 NU NU
# -> PASSIVE        busy|log|checkpointed 0|19095|3
# -> commits 20000  wal 87422312 B 83.4 MiB, 32+mxFrame*4120 87422312 | mxFrame 21219 nBackfill     3 | marks 0 3 21218 NU NU
# -> PASSIVE        busy|log|checkpointed 0|21219|3
# -> loop: 20000 commits, page_count +608, mxFrame +21216
# -> commits in the loop by (frames, new pages): (1,+0) x19394 (3,+1) x604 (5,+1) x1 (5,+3) x1; multi-frame commits with page 1: 606 of 606
# -> largest -wal during the loop: 87422312 B = 32 + 21219 frames * 4120 (83.4 MiB)
# -> R SELECT count(*); COMMIT -> 5003
# -> R committed    wal 87422312 B 83.4 MiB, 32+mxFrame*4120 87422312 | mxFrame 21219 nBackfill     3 | marks 0 3 21219 NU NU
# -> PASSIVE        busy|log|checkpointed 0|21219|21219
# -> after PASSIVE  wal 87422312 B 83.4 MiB, 32+mxFrame*4120 87422312 | mxFrame 21219 nBackfill 21219 | marks 0 21219 21219 NU NU
# -> 1 more commit  wal 87422312 B 83.4 MiB, 32+mxFrame*4120     4152 | mxFrame     1 nBackfill     0 | marks 0 0 NU NU NU
# -> TRUNCATE       busy|log|checkpointed 0|0|0
# -> after TRUNCATE wal        0 B  0.0 MiB, 32+mxFrame*4120       32 | mxFrame     0 nBackfill     0 | marks 0 0 NU NU NU
./walgrow none | tee none.txt
# -> mode none (no reader): orders 5000 rows, page_size 4096, synchronous 1, wal_autocheckpoint 1000
# -> TRUNCATE       busy|log|checkpointed 0|0|0
# -> seeded         wal        0 B  0.0 MiB, 32+mxFrame*4120       32 | mxFrame     0 nBackfill     0 | marks 0 0 NU NU NU
# -> 3 commits      wal    12392 B  0.0 MiB, 32+mxFrame*4120    12392 | mxFrame     3 nBackfill     0 | marks 0 2 NU NU NU
# -> commits  2000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   515032 | mxFrame   125 nBackfill     0 | marks 0 122 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|125|125
# -> commits  4000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   494432 | mxFrame   120 nBackfill     0 | marks 0 119 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|120|120
# -> commits  6000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   502672 | mxFrame   122 nBackfill     0 | marks 0 121 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|122|122
# -> commits  8000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   494432 | mxFrame   120 nBackfill     0 | marks 0 119 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|120|120
# -> commits 10000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   502672 | mxFrame   122 nBackfill     0 | marks 0 121 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|122|122
# -> commits 12000  wal  4120032 B  3.9 MiB, 32+mxFrame*4120   502672 | mxFrame   122 nBackfill     0 | marks 0 121 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|122|122
# -> commits 14000  wal  4124152 B  3.9 MiB, 32+mxFrame*4120   498552 | mxFrame   121 nBackfill     0 | marks 0 120 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|121|121
# -> commits 16000  wal  4124152 B  3.9 MiB, 32+mxFrame*4120   502672 | mxFrame   122 nBackfill     0 | marks 0 121 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|122|122
# -> commits 18000  wal  4124152 B  3.9 MiB, 32+mxFrame*4120   494432 | mxFrame   120 nBackfill     0 | marks 0 119 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|120|120
# -> commits 20000  wal  4124152 B  3.9 MiB, 32+mxFrame*4120   510912 | mxFrame   124 nBackfill     0 | marks 0 123 NU NU NU
# -> PASSIVE        busy|log|checkpointed 0|124|124
# -> loop: 20000 commits, page_count +608
# -> largest -wal during the loop: 4124152 B = 32 + 1001 frames * 4120 (3.9 MiB)
# -> 1 more commit  wal  4124152 B  3.9 MiB, 32+mxFrame*4120     4152 | mxFrame     1 nBackfill     0 | marks 0 0 NU NU NU
# -> TRUNCATE       busy|log|checkpointed 0|0|0
# -> after TRUNCATE wal        0 B  0.0 MiB, 32+mxFrame*4120       32 | mxFrame     0 nBackfill     0 | marks 0 0 NU NU NU
md5sum hold.txt none.txt
# -> 929a22a6c0a3d780fc0408399172bb6c  hold.txt
# -> 7d08f82b7d11b027d3e8cf40888bc5c5  none.txt
for mode in hold none; do for i in 1 2 3 4 5; do ./walgrow $mode | md5sum; done; done | sort | uniq -c
# ->       5 7d08f82b7d11b027d3e8cf40888bc5c5  -
# ->       5 929a22a6c0a3d780fc0408399172bb6c  -
```

</details>

Hình dưới vẽ file `-wal` ở các bước của chương trình đầu tiên. Chiều dài thanh theo cỡ file.

<p align="center">
  <img src="images/checkpoint_starvation.svg" alt="File -wal ở năm bước: không có reader thì tối đa 1001 frame, 3.9 MiB; R giữ snapshot thì 21219 frame, 83.4 MiB, chỉ 3 frame đầu được chép; R commit xong thì PASSIVE chép hết; thêm một commit thì log ghi lại từ frame 1 mà file vẫn 83.4 MiB; TRUNCATE đưa file về 0 byte">
</p>

Trong Output của chương trình đầu tiên, `marks` là năm read mark, `NU` là giá trị "chưa dùng". Cột `32+mxFrame*4120` là kích thước file nếu file chỉ gồm header 32 byte và `mxFrame` frame, mỗi frame 24 + 4096 byte ([wal.md mục 2](../recovery/wal/wal.md#2-hai-file-của-wal)). Khi có R, hai cột bằng nhau ở mọi mốc: file chỉ lớn lên. Khi không có R, file lớn hơn công thức, vì log ghi lại từ frame 1 mà file không nhỏ lại.

- **R giữ slot 1 với mark 3.** R bắt đầu lúc `mxFrame` là 3, nên mark của nó là 3 (`marks 0 3`). `/proc/locks` cho thấy R giữ read lock trên byte 124, tức `READ1`, và cả W lẫn R giữ read lock trên byte 128, DMS ([locking.md mục 8.1](locking/locking.md#81-các-byte-lock-trong--shm)). R đếm 5003 dòng cả trước lẫn sau 20000 commit: 5000 dòng ban đầu cộng 3 commit.
- **`nBackfill` đứng ở 3 suốt 20000 commit.** Sau mỗi commit có từ 1000 frame trở lên, hook mặc định chạy checkpoint. Read mark 3 của R nhỏ hơn `mxFrame`, và checkpoint không lock độc quyền được slot 1 vì R giữ nó. Vì vậy giới hạn chép hạ xuống 3 ([`wal.c` dòng 2233-2248](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2233-L2248)). Từ lần thứ hai, `nBackfill` đã bằng giới hạn đó, nên không page nào được chép nữa ([dòng 2253-2256](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2253-L2256)).
- **`PASSIVE 0|2125|3`.** Cột `busy` là 0 dù checkpoint bị chặn, vì checkpoint đổi `SQLITE_BUSY` do reader thành `SQLITE_OK` ([`wal.c` dòng 2346-2350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2346-L2350)). Cột thứ hai là `mxFrame`, cột thứ ba là `nBackfill`. Muốn biết checkpoint chép hết chưa thì so hai cột này.
- **Mark của slot 2 bằng `mxFrame` trừ số frame của commit cuối**, ví dụ 2122 khi `mxFrame` là 2125. Đó là mark của W: R giữ slot 1, nên W ghi `mxFrame` lúc transaction của nó bắt đầu vào slot 2 ([`wal.c` dòng 3190-3201](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3190-L3201)).
- **20000 commit thêm 21216 frame.** 19394 commit ghi 1 frame: dòng mới vừa page lá cuối. 604 commit ghi 3 frame: page lá đầy, `balance_quick()` cấp page mới, sửa page cha và page 1. Hai commit 5 frame là suy luận: lúc cây `orders` cân bằng lại ở page trong và lúc page gốc tách ([btree.md mục 6.5](../btree/btree.md#65-balance_deeper)). Lab không ghi page của từng frame trong hai commit đó.
- **`-wal` dài 87422312 byte, 83.4 MiB**, so với tối đa 4124152 byte, 3.9 MiB, khi không có reader. Không có reader, autocheckpoint chép hết ở commit đầu tiên làm `mxFrame` chạm 1000, và commit sau ghi lại từ frame 1. 1001 thay vì 1000 là suy luận: một commit 3 frame bắt đầu ở frame 999. [wal.html mục 6](https://www.sqlite.org/wal.html#avoiding_excessively_large_wal_files) viết `-wal` thường dừng ở *"about 1000 pages (and is thus about 4MB in size)"*.
- **R commit, rồi `PASSIVE 0|21219|21219`.** Không còn ai giữ slot 1, nên checkpoint lock được nó và chép hết ([`wal.c` dòng 2237-2243](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2237-L2243), [dòng 2337](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2337)).
- **Thêm một commit: `mxFrame 1`, file vẫn 87422312 byte.** Mọi frame đã được chép, nên commit này ghi lại log từ frame 1 ([wal.md mục 5](../recovery/wal/wal.md#5-ghi-lại-log-từ-đầu)). File không nhỏ lại: WAL chỉ bị cắt lúc commit khi đặt `journal_size_limit` ([`wal.c` dòng 4220-4227](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4220-L4227)), và mặc định là -1 ([`pager.h` dòng 25-27](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.h#L25-L27)). Các frame cũ phía sau vẫn nằm trong file nhưng không còn hợp lệ, vì salt trong header đã đổi.
- **`TRUNCATE 0|0|0`, `-wal` 0 byte.** Checkpoint `TRUNCATE` chép hết, đặt lại header, rồi cắt `-wal` về 0 byte ([`wal.c` dòng 2353-2385](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2353-L2385)).
- **md5 giống nhau** ở 5 lần chạy của mỗi chế độ: mọi số trong Output của chương trình này là tất định.

Chương trình thứ hai cho thấy reader trả giá thế nào khi `-wal` dài. [wal.html mục 2.3](https://www.sqlite.org/wal.html#performance_considerations) viết rằng thời gian reader kiểm WAL *"is proportional to the size of the WAL file"*. Mỗi lần đọc page, pager hỏi WAL xem page có trong đó không. Hàm tìm duyệt các bảng băm của wal-index, từ bảng chứa `mxFrame` về bảng chứa `minFrame`, và chỉ dừng sớm khi thấy page ([`wal.c` dòng 3574-3605](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3574-L3605)). Bảng đầu phủ 4062 frame, mỗi bảng sau phủ 4096 frame ([wal.md mục 2.3](../recovery/wal/wal.md#23-header-của-wal-index)).

Nó dựng bảy database giống nhau, mỗi cái có `orders` 40000 dòng đã chép vào file database. Database thứ bảy, `stock-0.db`, giữ `-wal` rỗng, làm mức đối chứng 0. Ở sáu database còn lại, một reader giữ snapshot ngay sau commit đầu, trong khi writer đổ dòng 3900 byte vào bảng khác tới khi `mxFrame` đạt mức cần đo. Một connection mới Q, với page cache 10 page, quét `orders`. Mọi page của `orders` đều không có trong WAL, nên mỗi lần Q đọc page là một lần tìm trong WAL không thấy. Chương trình đo thời gian mỗi lần đọc page, thời gian riêng của hàm tìm frame, và đếm số bảng băm mỗi lần tìm phải duyệt bằng breakpoint gdb. Mỗi lần chạy ở mức L được đo ngay sau một lần chạy ở mức 0, và hiệu của cặp đó, cột `minus the L 0 run before`, loại phần tải máy trôi chậm.

<details>
<summary>Code</summary>

```c
/* walread.c: how the cost of fetching a database page that is NOT in the
 * WAL grows with the WAL length (mxFrame), SQLite 3.53.4, journal_mode=WAL.
 *
 * One database per level: stock-0.db keeps an empty WAL; in stock-L.db a
 * writer W fills table events (one 3900-byte row per page) while a reader R
 * holds a read transaction opened after W's first commit, so no checkpoint
 * can backfill past R's read mark and mxFrame grows to about L frames
 * (L = 1000, 4096, 8192, 16384, 32768, 65536). Table orders (40000 rows)
 * was checkpointed into the database file before R started, so none of its
 * pages is in the WAL: every cache miss on orders makes walFindFrame() walk
 * every wal-index hash table from mxFrame down to minFrame.
 * A run opens a new connection Q (cache_size 10 pages, cold page cache) and
 * scans orders SCANS times inside one read transaction. Each round visits
 * every level L > 0 once, starting one level later than the previous round,
 * and times a level-0 run right before each level-L run, so the paired
 * difference (L minus the level-0 run just before it) cancels slow load
 * drift on the shared machine. Per level the program prints Q's snapshot as SQLite holds
 * it (Wal.hdr.mxFrame, Wal.minFrame, Wal.readLock, via #include
 * "sqlite3.c"), nBackfill, the number of hash tables walFindFrame() walks
 * per miss (walFramePage()), the cache misses per run
 * (SQLITE_DBSTATUS_CACHE_MISS), and the time per miss over all its runs
 * (median, min-max) with the paired difference (median, min-max). In the same snapshot each run also times LOOKUPS
 * direct calls of sqlite3WalFindFrame() on orders pages, the lookup alone.
 * A sync() after building keeps the flush of W's writes out of the timing.
 * Mode "probe" times each level once with one scan, calling q_probe_begin() and
 * q_probe_end() around each scan, so a debugger can count the
 * walFindFrame() and walHashGet() calls made by Q alone.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall walread.c -lpthread -lm -o walread
 *   taskset -c 6 ./walread time
 * Probe (no inlining, so gdb can break on the static functions):
 *   gcc -O0 -g -DHAVE_FDATASYNC=1 -Wall walread.c -lpthread -lm \
 *     -o walread_probe
 *   gdb -q -batch -x probe.gdb --args ./walread_probe probe
 */
#include "sqlite3.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ORDER_ROWS 40000
#define EVENT_BYTES 3900
#define TXN_ROWS 100
#define RUNS 51
#define SCANS 3
#define LOOKUPS 50000
#define N_LEVELS 7

static const unsigned levels[N_LEVELS] = {0,     1000,  4096, 8192,
                                          16384, 32768, 65536};
static sqlite3 *w_db[N_LEVELS], *r_db[N_LEVELS];
static int probe, runs, scans;
static u32 orders_last; /* orders owns pages 2 and 4..orders_last */

__attribute__((noinline)) void q_probe_begin(void) { __asm__ volatile(""); }
__attribute__((noinline)) void q_probe_end(void) { __asm__ volatile(""); }

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

static void exec(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(db, sql);
}

static Wal *wal_of(sqlite3 *db) {
  return sqlite3BtreePager(db->aDb[0].pBt)->pWal;
}

static void db_name(char *buf, size_t n, int lv) {
  snprintf(buf, n, "stock-%u.db", levels[lv]);
}

static void add_events(sqlite3 *db, int rows) {
  static int next_id = 1;
  static char body[EVENT_BYTES];
  sqlite3_stmt *st;
  if (sqlite3_prepare_v2(db, "INSERT INTO events VALUES(?,?)", -1, &st, 0) !=
      SQLITE_OK)
    die(db, "prepare");
  exec(db, "BEGIN");
  for (int i = 0; i < rows; i++) {
    memset(body, 'a' + next_id % 26, sizeof body);
    sqlite3_bind_int(st, 1, next_id++);
    sqlite3_bind_blob(st, 2, body, sizeof body, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(st);
  }
  exec(db, "COMMIT");
  sqlite3_finalize(st);
}

/* Create stock-L.db, then grow its WAL to about L frames behind reader R. */
static void build(int lv) {
  char name[32];
  sqlite3_stmt *st;
  db_name(name, sizeof name, lv);
  unlink(name);
  if (sqlite3_open(name, &w_db[lv]) != SQLITE_OK) die(w_db[lv], "W open");
  sqlite3 *db = w_db[lv];
  exec(db, "PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
           "PRAGMA synchronous=NORMAL;"
           "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, note TEXT);"
           "CREATE TABLE events(id INTEGER PRIMARY KEY, body BLOB);"
           "BEGIN");
  if (sqlite3_prepare_v2(db, "INSERT INTO orders VALUES(?,'customer',?,?)",
                         -1, &st, 0) != SQLITE_OK)
    die(db, "prepare");
  for (int id = 1; id <= ORDER_ROWS; id++) {
    char note[101];
    int n = snprintf(note, sizeof note, "order %d, standard delivery", id);
    memset(note + n, '.', 100 - n);
    sqlite3_bind_int(st, 1, id);
    sqlite3_bind_int(st, 2, 100 + id % 900);
    sqlite3_bind_text(st, 3, note, 100, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  exec(db, "COMMIT; PRAGMA wal_checkpoint(TRUNCATE)");
  orders_last = walIndexHdr(wal_of(db))->nPage;
  if (levels[lv] == 0) return;
  add_events(db, 1);
  if (sqlite3_open(name, &r_db[lv]) != SQLITE_OK) die(r_db[lv], "R open");
  exec(r_db[lv], "BEGIN; SELECT count(*) FROM events");
  u32 mx;
  while ((mx = walIndexHdr(wal_of(db))->mxFrame) < levels[lv]) {
    int rows = (int)(levels[lv] - mx);
    add_events(db, rows < TXN_ROWS ? rows : TXN_ROWS);
  }
  printf("%s: R holds mxFrame %u in read mark slot %d; W stops at mxFrame "
         "%u\n",
         name, wal_of(r_db[lv])->hdr.mxFrame, wal_of(r_db[lv])->readLock, mx);
}

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static int cmp_double(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}

struct level_stat {
  u32 mx, min_frame;
  int slot, tables, misses, found, n;
  double ns[RUNS * (N_LEVELS - 1)], lk_ns[RUNS * (N_LEVELS - 1)], diff[RUNS];
};
static struct level_stat level_stats[N_LEVELS];

/* One Q run: new connection, open the snapshot, then time SCANS scans. */
static double q_run(int lv) {
  char name[32];
  sqlite3 *q;
  sqlite3_stmt *st;
  int cur, hi;
  struct level_stat *ls = &level_stats[lv];
  db_name(name, sizeof name, lv);
  if (sqlite3_open(name, &q) != SQLITE_OK) die(q, "Q open");
  exec(q, "PRAGMA cache_size=10; BEGIN; SELECT count(*) FROM sqlite_schema");
  Wal *wal = wal_of(q);
  ls->mx = wal->hdr.mxFrame;
  ls->min_frame = wal->minFrame;
  ls->slot = wal->readLock;
  if (ls->mx == 0 || ls->slot == 0) ls->tables = 0;
  else ls->tables = walFramePage(ls->mx) - walFramePage(ls->min_frame) + 1;
  if (sqlite3_prepare_v2(q, "SELECT sum(amount) FROM orders", -1, &st, 0) !=
      SQLITE_OK)
    die(q, "prepare");
  sqlite3_db_status(q, SQLITE_DBSTATUS_CACHE_MISS, &cur, &hi, 1);
  if (probe) q_probe_begin();
  double t0 = now_ns();
  for (int i = 0; i < scans; i++) {
    if (sqlite3_step(st) != SQLITE_ROW) die(q, "scan");
    sqlite3_reset(st);
  }
  double t1 = now_ns();
  if (probe) q_probe_end();
  sqlite3_db_status(q, SQLITE_DBSTATUS_CACHE_MISS, &ls->misses, &hi, 0);
  double ns = (t1 - t0) / ls->misses;
  ls->ns[ls->n] = ns;
  if (!probe) {
    /* walFindFrame() alone, on orders pages, inside the same snapshot. */
    ls->found = 0;
    t0 = now_ns();
    for (int i = 0; i < LOOKUPS; i++) {
      u32 frame;
      if (sqlite3WalFindFrame(wal, 4 + i % (orders_last - 3), &frame))
        die(q, "find");
      ls->found += frame != 0;
    }
    ls->lk_ns[ls->n] = (now_ns() - t0) / LOOKUPS;
  }
  sqlite3_finalize(st);
  exec(q, "COMMIT");
  sqlite3_close(q);
  if (probe) {
    printf("level %5u: Q misses %d, tables per miss %d, expected walHashGet "
           "calls %d\n",
           levels[lv], ls->misses, ls->tables, ls->misses * ls->tables);
    fflush(stdout);
  }
  ls->n++;
  return ns;
}

int main(int argc, char **argv) {
  probe = argc > 1 && strcmp(argv[1], "probe") == 0;
  runs = probe ? 1 : RUNS;
  scans = probe ? 1 : SCANS;
  for (int lv = 0; lv < N_LEVELS; lv++) build(lv);
  sync();
  printf("orders: %d rows; %d round(s), %d scan(s) of orders per run, "
         "cache_size 10\n",
         ORDER_ROWS, runs, scans);
  fflush(stdout);
  if (probe) {
    for (int lv = 0; lv < N_LEVELS; lv++) q_run(lv);
  } else {
    for (int r = 0; r < runs; r++)
      for (int k = 0; k < N_LEVELS - 1; k++) {
        int lv = 1 + (r + k) % (N_LEVELS - 1);
        double before = q_run(0);
        level_stats[lv].diff[r] = q_run(lv) - before;
      }
  }

  if (!probe) {
    printf("orders pages: 2 and 4..%u; %d walFindFrame() calls per run\n",
           orders_last, LOOKUPS);
    double lk_base = 0;
    for (int lv = 0; lv < N_LEVELS; lv++) {
      struct level_stat *ls = &level_stats[lv];
      int n = ls->n;
      qsort(ls->ns, n, sizeof ls->ns[0], cmp_double);
      qsort(ls->lk_ns, n, sizeof ls->lk_ns[0], cmp_double);
      qsort(ls->diff, runs, sizeof ls->diff[0], cmp_double);
      double med = ls->ns[n / 2], lk_med = ls->lk_ns[n / 2];
      if (lv == 0) lk_base = lk_med;
      printf("L %5u: mxFrame %5u nBackfill %u minFrame %u slot %d | tables "
             "%2d, ceil(mxFrame/4096) %2u\n",
             levels[lv], ls->mx, walCkptInfo(wal_of(w_db[lv]))->nBackfill,
             ls->min_frame, ls->slot, ls->tables, (ls->mx + 4095) / 4096);
      printf("  %d runs, scan: misses/run %d, ns/miss median %4.0f "
             "[%4.0f-%4.0f]",
             n, ls->misses, med, ls->ns[0], ls->ns[n - 1]);
      if (lv > 0)
        printf(", minus the L 0 run before: median %+.0f [%+.0f .. %+.0f]",
               ls->diff[runs / 2], ls->diff[0], ls->diff[runs - 1]);
      printf("\n");
      printf("  walFindFrame: found %d, ns/call median %5.1f [%5.1f-%5.1f]",
             ls->found, lk_med, ls->lk_ns[0], ls->lk_ns[n - 1]);
      if (ls->tables > 0)
        printf(", (median - L 0) / tables = %3.1f ns, %3.1f%% of ns/miss",
               (lk_med - lk_base) / ls->tables, 100 * lk_med / med);
      printf("\n");
    }
  }
  for (int lv = 0; lv < N_LEVELS; lv++) {
    char name[32];
    if (r_db[lv]) {
      exec(r_db[lv], "COMMIT");
      sqlite3_close(r_db[lv]);
    }
    sqlite3_close(w_db[lv]);
    db_name(name, sizeof name, lv);
    unlink(name);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall walread.c -lpthread -lm -o walread
cut -d" " -f1-3 /proc/loadavg
# -> 3.07 2.94 3.12
taskset -c 6 ./walread time
# -> stock-1000.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 1004
# -> stock-4096.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 4098
# -> stock-8192.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 8198
# -> stock-16384.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 16386
# -> stock-32768.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 32770
# -> stock-65536.db: R holds mxFrame 1 in read mark slot 1; W stops at mxFrame 65538
# -> orders: 40000 rows; 51 round(s), 3 scan(s) of orders per run, cache_size 10
# -> orders pages: 2 and 4..1218; 50000 walFindFrame() calls per run
# -> L     0: mxFrame     0 nBackfill 0 minFrame 0 slot 0 | tables  0, ceil(mxFrame/4096)  0
# ->   306 runs, scan: misses/run 3646, ns/miss median 1996 [1777-5990]
# ->   walFindFrame: found 0, ns/call median   2.2 [  2.0-  6.0]
# -> L  1000: mxFrame  1004 nBackfill 1 minFrame 2 slot 2 | tables  1, ceil(mxFrame/4096)  1
# ->   51 runs, scan: misses/run 3646, ns/miss median 2001 [1815-4013], minus the L 0 run before: median -19 [-1490 .. +481]
# ->   walFindFrame: found 0, ns/call median   4.4 [  4.3- 11.4], (median - L 0) / tables = 2.1 ns, 0.2% of ns/miss
# -> L  4096: mxFrame  4098 nBackfill 1 minFrame 2 slot 2 | tables  2, ceil(mxFrame/4096)  2
# ->   51 runs, scan: misses/run 3646, ns/miss median 1983 [1821-4000], minus the L 0 run before: median +20 [-241 .. +410]
# ->   walFindFrame: found 0, ns/call median   7.4 [  7.0- 16.4], (median - L 0) / tables = 2.6 ns, 0.4% of ns/miss
# -> L  8192: mxFrame  8198 nBackfill 1 minFrame 2 slot 2 | tables  3, ceil(mxFrame/4096)  3
# ->   51 runs, scan: misses/run 3646, ns/miss median 2008 [1835-4726], minus the L 0 run before: median +36 [-287 .. +1253]
# ->   walFindFrame: found 0, ns/call median  16.5 [ 15.8- 44.0], (median - L 0) / tables = 4.7 ns, 0.8% of ns/miss
# -> L 16384: mxFrame 16386 nBackfill 1 minFrame 2 slot 2 | tables  5, ceil(mxFrame/4096)  5
# ->   51 runs, scan: misses/run 3646, ns/miss median 2052 [1887-4630], minus the L 0 run before: median +61 [-904 .. +482]
# ->   walFindFrame: found 0, ns/call median  27.4 [ 26.0- 58.0], (median - L 0) / tables = 5.0 ns, 1.3% of ns/miss
# -> L 32768: mxFrame 32770 nBackfill 1 minFrame 2 slot 2 | tables  9, ceil(mxFrame/4096)  9
# ->   51 runs, scan: misses/run 3646, ns/miss median 2078 [1858-7438], minus the L 0 run before: median +63 [-348 .. +2284]
# ->   walFindFrame: found 0, ns/call median  44.1 [ 42.1-100.9], (median - L 0) / tables = 4.7 ns, 2.1% of ns/miss
# -> L 65536: mxFrame 65538 nBackfill 1 minFrame 2 slot 2 | tables 17, ceil(mxFrame/4096) 17
# ->   51 runs, scan: misses/run 3646, ns/miss median 2137 [1953-4440], minus the L 0 run before: median +128 [-1939 .. +1569]
# ->   walFindFrame: found 0, ns/call median  92.0 [ 88.9-224.2], (median - L 0) / tables = 5.3 ns, 4.3% of ns/miss
cut -d" " -f1-3 /proc/loadavg
# -> 3.30 2.99 3.14
gcc -O0 -g -DHAVE_FDATASYNC=1 -Wall walread.c -lpthread -lm -o walread_probe
cat > probe.gdb <<'EOF'
set pagination off
set $finds = 0
set $hashes = 0
break walFindFrame
commands
silent
set $finds = $finds + 1
continue
end
break walHashGet
commands
silent
set $hashes = $hashes + 1
continue
end
disable 1 2
break q_probe_begin
commands
silent
set $finds = 0
set $hashes = 0
enable 1 2
continue
end
break q_probe_end
commands
silent
disable 1 2
printf "gdb: walFindFrame calls %d, walHashGet calls %d\n", $finds, $hashes
continue
end
run
EOF
gdb -q -batch -x probe.gdb --args ./walread_probe probe 2>&1 | grep -E '^(gdb|level|orders)'
# -> orders: 40000 rows; 1 round(s), 1 scan(s) of orders per run, cache_size 10
# -> gdb: walFindFrame calls 1216, walHashGet calls 0
# -> level     0: Q misses 1216, tables per miss 0, expected walHashGet calls 0
# -> gdb: walFindFrame calls 1216, walHashGet calls 1216
# -> level  1000: Q misses 1216, tables per miss 1, expected walHashGet calls 1216
# -> gdb: walFindFrame calls 1216, walHashGet calls 2432
# -> level  4096: Q misses 1216, tables per miss 2, expected walHashGet calls 2432
# -> gdb: walFindFrame calls 1216, walHashGet calls 3648
# -> level  8192: Q misses 1216, tables per miss 3, expected walHashGet calls 3648
# -> gdb: walFindFrame calls 1216, walHashGet calls 6080
# -> level 16384: Q misses 1216, tables per miss 5, expected walHashGet calls 6080
# -> gdb: walFindFrame calls 1216, walHashGet calls 10944
# -> level 32768: Q misses 1216, tables per miss 9, expected walHashGet calls 10944
# -> gdb: walFindFrame calls 1216, walHashGet calls 20672
# -> level 65536: Q misses 1216, tables per miss 17, expected walHashGet calls 20672
echo $(( 1216 + 2 * 1215 ))
# -> 3646
for f in 4062 4063 4090 4096 4098 65538; do echo "mxFrame $f: tables $(( (f + 4096 - 4062 - 1) / 4096 + 1 )), ceil(mxFrame/4096) $(( (f + 4095) / 4096 ))"; done
# -> mxFrame 4062: tables 1, ceil(mxFrame/4096) 1
# -> mxFrame 4063: tables 2, ceil(mxFrame/4096) 1
# -> mxFrame 4090: tables 2, ceil(mxFrame/4096) 1
# -> mxFrame 4096: tables 2, ceil(mxFrame/4096) 1
# -> mxFrame 4098: tables 2, ceil(mxFrame/4096) 2
# -> mxFrame 65538: tables 17, ceil(mxFrame/4096) 17
```

</details>

- **Số bảng: 1, 2, 3, 5, 9, 17** ở các mức `mxFrame` 1004 tới 65538. Breakpoint gdb đếm đúng 1216 lần tìm cho một lần quét, và số lần tra bảng băm đúng bằng 1216 × số bảng ở mọi mức. Vậy mỗi lần tìm không thấy duyệt hết mọi bảng. Vòng `for` cuối Output cho thấy số bảng không phải $\lceil \text{mxFrame}/4096 \rceil$: với `mxFrame` từ 4063 tới 4096 đã cần bảng thứ hai, vì bảng đầu chỉ có 4062 frame.
- **`misses/run 3646`.** `orders` có 1216 page. Lần quét đầu đọc cả 1216 page, hai lần sau mỗi lần 1215: 1216 + 2 × 1215 = 3646. Suy luận: page không phải đọc lại là page gốc, được cursor mở lại ngay nên còn trong page cache 10 page.
- **Giá của hàm tìm tăng theo số bảng.** Trung vị 2.2 ns mỗi lần tìm ở mức 0, khi reader dùng slot 0 và hàm trả về ngay. Ở 1, 2, 3, 5, 9, 17 bảng là 4.4, 7.4, 16.5, 27.4, 44.1, 92.0 ns. Cột `(median - L 0) / tables` cho thấy mỗi bảng tốn 2.1-2.6 ns khi có 1-2 bảng và 4.7-5.3 ns khi có 3-17 bảng. Lab không đo cache miss của CPU, nên chưa giải thích được bước nhảy giữa 2 và 3 bảng.
- **Phần đó nhỏ so với thời gian quét trên mỗi page phải đọc.** Cột `ns/miss` là thời gian quét chia cho số page phải đọc từ file, nên gồm cả `pread()` lẫn việc duyệt các dòng của page. Trung vị của nó là 1983-2137 ns ở các mức. Ở 17 bảng, hàm tìm chiếm 4.3% thời gian đó, ở 1-9 bảng là 0.2-2.1%. Hiệu từng cặp lần chạy (mức L trừ lần chạy mức 0 ngay trước) có trung vị -19 tới +128 ns, và mọi khoảng min-max của hiệu đều chứa 0. Phần hàm tìm thêm vào ở mức L là `ns/call` của mức đó trừ 2.2 ns của mức 0, ví dụ 92.0 trừ 2.2, khoảng 90 ns, ở 17 bảng. Từ 2 bảng trở lên, trung vị của hiệu đều dương và lớn hơn phần đó, như +36 so với 14 ns ở 3 bảng và +128 so với 90 ns ở 17 bảng. Lab không đo nguyên nhân của phần chênh, và phần chênh nhỏ hơn nhiều so với độ rộng các khoảng min-max của hiệu. Kết luận chỉ đúng cho điều kiện đo: đọc qua `pread()` trên ZFS, page cache của OS đã ấm, P-core, máy có tải.

> Một transaction đọc bị quên làm `-wal` lớn không giới hạn, và file không tự nhỏ lại khi reader xong. Trong lúc reader còn giữ snapshot, không thiết lập nào chặn được `-wal` lớn lên. Sau khi reader xong, `journal_size_limit` cắt file ở commit đầu tiên sau lần ghi lại log từ đầu ([`wal.c` dòng 4216-4227](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4216-L4227)), còn `wal_checkpoint(TRUNCATE)` cắt về 0 byte. Ở lab này, cái giá của reader khi `-wal` dài 65538 frame vẫn dưới 5% thời gian quét trên mỗi page phải đọc.

### 4.4. Các ca chặn nhau ở WAL mode

Reader và writer không chặn nhau, nhưng vài thao tác khác vẫn chặn. [wal.html mục 9](https://www.sqlite.org/wal.html#sometimes_queries_return_sqlite_busy_in_wal_mode) liệt kê các ca `SQLITE_BUSY` ở WAL mode. Bảng dưới gom các ca đó cùng các ca note này và locking.md đo được.

<div align="center">

| Ca | Ai bị chặn | Số đo hay nguồn |
|:---|:---|:---|
| Hai writer | Writer sau chờ lock `WRITE` | Mục 2 |
| Checkpoint `FULL`, `RESTART`, `TRUNCATE` khi có reader giữ snapshot cũ | Checkpoint chờ reader, và writer chờ checkpoint | Lab dưới đây |
| Checkpoint `PASSIVE` khi có reader giữ snapshot cũ | Không ai: checkpoint chép tới read mark rồi trả về | Lab dưới đây |
| Transaction đọc có snapshot cũ xin ghi | Nhận `SQLITE_BUSY_SNAPSHOT`, chờ không giúp | [locking.md mục 8.3](locking/locking.md#83-writer-và-sqlite_busy_snapshot) |
| Connection khác giữ `locking_mode=EXCLUSIVE` | Mọi connection khác, kể cả reader | [locking.md mục 8.2](locking/locking.md#82-lock-trên-file-database), wal.html mục 9 |
| Connection cuối đang đóng và dọn `-wal`, `-shm` | Connection mới mở | wal.html mục 9 |
| Recovery sau crash | Connection khác trong lúc recovery | wal.html mục 9 |
| Rời WAL mode khi process khác còn connection | Bên rời WAL nhận `SQLITE_BUSY` ngay | Mục 7.3 |

</div>

Chương trình dưới đây đo ca checkpoint. W commit 5 transaction, R mở transaction đọc, rồi W commit thêm 50. Sau đó checkpointer C chạy `PRAGMA wal_checkpoint(FULL)` với busy timeout 3000 ms. Khi busy handler của C ngủ lần đầu, tức C đang chờ R, W chạy một `INSERT` với busy timeout 0, rồi một `INSERT` với busy timeout 5000 ms. R `COMMIT` đúng 500 ms sau lúc C bắt đầu. Mode `PASSIVE` chạy cùng các bước, nhưng W chèn sau khi C trả về. Chương trình ghi mọi lời gọi lock trên `-shm` kèm thời điểm, và mỗi mode chạy 5 lần.

<details>
<summary>Code</summary>

```c
/* ckpt.c: what still blocks in WAL mode. A FULL checkpoint waits for an
 * old reader and, while it waits, holds the WAL write lock, so a writer
 * gets SQLITE_BUSY or waits. A PASSIVE checkpoint does neither.
 * (SQLite 3.53.4, journal_mode=WAL, synchronous=FULL, page_size 4096)
 *
 * shop.db starts with 1000 rows in orders. Writer W commits 5 one-row
 * transactions, reader R opens a read transaction (BEGIN + SELECT), W
 * commits 50 more. Checkpointer C (busy timeout 3000 ms) then runs
 * PRAGMA wal_checkpoint(FULL). When C's busy handler first sleeps, W runs
 * one INSERT with busy timeout 0, then one with busy timeout 5000 ms. The
 * parent lets R COMMIT 500 ms after C started. The PASSIVE case runs the
 * same steps with PRAGMA wal_checkpoint(PASSIVE); there W inserts after C
 * returns. Each role is a process; the parent orders them through pipes.
 * The program includes sqlite3.c to read db->busyHandler.nBusy, replaces
 * the xShmLock method of the database file to log every -shm lock call
 * (time from C's start, lock, result), and replaces the unix VFS xSleep to
 * add up the sleeps of the busy handler. The parent reads /proc/locks for
 * the -shm file while C and W wait. All times use CLOCK_MONOTONIC, which
 * the processes share. W runs on CPU 6, R on CPU 8, C on CPU 10, the
 * parent on CPU 3. Each mode runs RUNS times on a fresh shop.db.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall ckpt.c -lpthread -lm -o ckpt && ./ckpt
 */
#include "sqlite3.c"
#include <sched.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#define RUNS 5
#define DB "shop.db"
#define R_COMMIT_MS 500.0

struct cmd {
  char op;
  int arg;
  double base; /* time 0 of the lock log: C's start */
};

struct reply {
  int rc, busy, log, ckpt, nbusy, sleeps, slot;
  double t_start, t_end, slept_ms, backfill_ms, t_write;
  long count;
  char text[3000];
};

struct child {
  pid_t pid;
  int cmd_w, rep_r, note_r;
};

static sqlite3 *db;
static const char *role;
static int note_fd = -1;
static int sleeps;
static double slept_ms;
static int (*real_sleep)(sqlite3_vfs *, int);
static sqlite3_io_methods traced;
static int (*real_shm_lock)(sqlite3_file *, int, int, int);

/* -shm lock log, consecutive equal calls folded into one entry */
static struct ev {
  double t0, t1;
  int ofst, n, flags, rc, times;
} evs[64];
static int nev, logging; /* 1: log all calls, 2: only the WRITE byte */
static double read0_ms;  /* how long C held READ0 exclusive (backfill) */
static double got_write; /* when the WRITE lock was granted */

static void die(const char *what) {
  fprintf(stderr, "%s %s: %s\n", role, what, db ? sqlite3_errmsg(db) : "?");
  exit(1);
}

static void exec_sql(const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(sql);
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof set, &set)) perror("sched_setaffinity");
}

static long count_orders(void) {
  sqlite3_stmt *st;
  long n;
  if (sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &st, 0))
    die("prepare");
  if (sqlite3_step(st) != SQLITE_ROW) die("step");
  n = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return n;
}

static Wal *wal(void) { return sqlite3BtreePager(db->aDb[0].pBt)->pWal; }

static int hook_sleep(sqlite3_vfs *vfs, int us) {
  char ch = 's';
  if (sleeps++ == 0 && note_fd >= 0 && write(note_fd, &ch, 1) != 1) exit(1);
  slept_ms += us / 1000.0;
  return real_sleep(vfs, us);
}

static int hook_shm_lock(sqlite3_file *f, int ofst, int n, int flags) {
  int rc = real_shm_lock(f, ofst, n, flags);
  double t = now_ms();
  struct ev *e = nev ? &evs[nev - 1] : 0;
  if (!logging || (logging == 2 && ofst != WAL_WRITE_LOCK)) return rc;
  if (ofst == WAL_WRITE_LOCK && (flags & SQLITE_SHM_LOCK) && rc == SQLITE_OK)
    got_write = t;
  if (ofst == WAL_READ_LOCK(0) && rc == SQLITE_OK)
    read0_ms = (flags & SQLITE_SHM_LOCK) ? t : t - read0_ms;
  if (e && e->ofst == ofst && e->n == n && e->flags == flags && e->rc == rc) {
    e->times++;
    e->t1 = t;
  } else if (nev < 64) {
    evs[nev++] = (struct ev){t, t, ofst, n, flags, rc, 1};
  }
  return rc;
}

static void print_log(char *out, size_t size, double base) {
  static const char *names[] = {"WRITE", "CKPT", "RECOVER", "READ0",
                                "READ1", "READ2", "READ3", "READ4"};
  size_t len = strlen(out);
  for (int i = 0; i < nev; i++) {
    struct ev *e = &evs[i];
    char what[48], when[48];
    if (e->n == 1)
      sprintf(what, "%s (byte %d)", names[e->ofst], 120 + e->ofst);
    else
      sprintf(what, "%s-%s (bytes %d-%d)", names[e->ofst],
              names[e->ofst + e->n - 1], 120 + e->ofst, 120 + e->ofst + e->n - 1);
    if (e->times == 1)
      sprintf(when, "%8.1f ms", e->t0 - base);
    else
      sprintf(when, "%8.1f ms to %.1f ms, %d calls", e->t0 - base,
              e->t1 - base, e->times);
    len += snprintf(out + len, size - len, "%s   %-6s %-6s %-30s %s  at %s\n",
                    role, e->flags & SQLITE_SHM_LOCK ? "lock" : "unlock",
                    e->flags & SQLITE_SHM_SHARED ? "SHARED" : "EXCL", what,
                    e->rc == SQLITE_OK ? "ok  " : "BUSY", when);
  }
}

static void open_db(int cpu) {
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  sqlite3_file *f;
  pin(cpu);
  real_sleep = vfs->xSleep;
  vfs->xSleep = hook_sleep;
  if (sqlite3_open(DB, &db)) die("open");
  sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &f);
  traced = *f->pMethods;
  real_shm_lock = traced.xShmLock;
  traced.xShmLock = hook_shm_lock;
  f->pMethods = &traced;
  exec_sql("PRAGMA synchronous=FULL");
  count_orders(); /* load the schema, map -shm */
}

static void send(int fd, struct reply *r) {
  if (write(fd, r, sizeof *r) != sizeof *r) exit(1);
}

static void serve(struct cmd *c, int rep_fd) {
  struct reply r;
  memset(&r, 0, sizeof r);
  sleeps = 0;
  slept_ms = 0;
  nev = 0;
  switch (c->op) {
  case 'n': { /* W: arg one-row commits */
    unsigned last = walIndexHdr(wal())->mxFrame, hist[8] = {0};
    for (int k = 0; k < c->arg; k++) {
      exec_sql("INSERT INTO orders(customer, amount, status)"
               " VALUES('cust-042', 420, 'new')");
      hist[walIndexHdr(wal())->mxFrame - last]++; /* frames per commit */
      last = walIndexHdr(wal())->mxFrame;
    }
    r.log = last;
    for (int n = 1; n < 8; n++)
      if (hist[n])
        sprintf(r.text + strlen(r.text), "%s%u x %d", r.text[0] ? ", " : "",
                hist[n], n);
    break;
  }
  case 'i': /* W: one INSERT with busy timeout arg */
    sqlite3_busy_timeout(db, c->arg);
    logging = c->arg ? 2 : 1;
    r.t_start = now_ms();
    r.rc = sqlite3_exec(db, "INSERT INTO orders(customer, amount, status)"
                        " VALUES('cust-042', 420, 'new')", 0, 0, 0);
    r.t_end = now_ms();
    logging = 0;
    r.nbusy = db->busyHandler.nBusy;
    r.t_write = got_write;
    print_log(r.text, sizeof r.text, c->base);
    break;
  case 'b': /* R: open a read transaction and keep it */
    exec_sql("BEGIN");
    r.count = count_orders();
    r.slot = wal()->readLock;
    r.log = wal()->hdr.mxFrame;
    break;
  case 'e': /* R: end it */
    exec_sql("COMMIT");
    r.t_end = now_ms();
    break;
  case 'f':
  case 'p': { /* C: the checkpoint */
    sqlite3_stmt *st;
    const char *sql = c->op == 'f' ? "PRAGMA wal_checkpoint(FULL)"
                                   : "PRAGMA wal_checkpoint(PASSIVE)";
    if (sqlite3_prepare_v2(db, sql, -1, &st, 0)) die("prepare");
    logging = 1;
    r.t_start = now_ms();
    send(rep_fd, &r); /* tell the parent time 0 */
    r.rc = sqlite3_step(st);
    r.t_end = now_ms();
    logging = 0;
    r.nbusy = db->busyHandler.nBusy;
    r.busy = sqlite3_column_int(st, 0);
    r.log = sqlite3_column_int(st, 1);
    r.ckpt = sqlite3_column_int(st, 2);
    r.backfill_ms = read0_ms;
    sqlite3_finalize(st);
    print_log(r.text, sizeof r.text, r.t_start);
    break;
  }
  }
  r.sleeps = sleeps;
  r.slept_ms = slept_ms;
  send(rep_fd, &r);
}

static struct child spawn(const char *name, int cpu, int busy_ms) {
  int cmd[2], rep[2], note[2];
  struct child c;
  if (pipe(cmd) || pipe(rep) || pipe(note)) exit(1);
  fflush(stdout);
  c.pid = fork();
  if (c.pid == 0) {
    struct cmd x;
    char ch = 0;
    for (int fd = 3; fd < 64; fd++) /* drop pipe ends of other children */
      if (fd != cmd[0] && fd != rep[1] && fd != note[1]) close(fd);
    role = name;
    note_fd = note[1];
    open_db(cpu);
    sqlite3_busy_timeout(db, busy_ms);
    if (write(rep[1], &ch, 1) != 1) exit(1); /* ready */
    while (read(cmd[0], &x, sizeof x) == sizeof x) serve(&x, rep[1]);
    sqlite3_close(db);
    exit(0);
  }
  close(cmd[0]);
  close(rep[1]);
  close(note[1]);
  c.cmd_w = cmd[1];
  c.rep_r = rep[0];
  c.note_r = note[0];
  if (read(c.rep_r, &cmd[0], 1) != 1) exit(1);
  return c;
}

static void post(struct child *c, char op, int arg, double base) {
  struct cmd x = {op, arg, base};
  if (write(c->cmd_w, &x, sizeof x) != sizeof x) exit(1);
}

static struct reply wait_reply(struct child *c) {
  struct reply r;
  size_t got = 0;
  while (got < sizeof r) {
    ssize_t n = read(c->rep_r, (char *)&r + got, sizeof r - got);
    if (n <= 0) exit(1);
    got += n;
  }
  return r;
}

static struct reply ask(struct child *c, char op, int arg, double base) {
  post(c, op, arg, base);
  return wait_reply(c);
}

static void finish(struct child *c) {
  close(c->cmd_w);
  close(c->rep_r);
  close(c->note_r);
  waitpid(c->pid, 0, 0);
}

static void setup(void) {
  unlink(DB);
  unlink(DB "-wal");
  unlink(DB "-shm");
  if (sqlite3_open(DB, &db)) die("open");
  exec_sql("PRAGMA page_size=4096; PRAGMA journal_mode=WAL;"
           "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, status TEXT);"
           "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq"
           " WHERE n<1000) INSERT INTO orders(customer, amount, status)"
           " SELECT printf('cust-%03d', n%250), n*7%1000, 'paid' FROM seq");
  sqlite3_close(db);
  db = 0;
}

/* /proc/locks entries on shop.db-shm, pid replaced by role */
static void show_shm_locks(struct child *w, struct child *r, struct child *c) {
  struct stat st;
  char line[256], id[64];
  FILE *f = fopen("/proc/locks", "r");
  stat(DB "-shm", &st);
  sprintf(id, ":%lu ", (unsigned long)st.st_ino);
  printf("  /proc/locks on shop.db-shm while C and W wait (run 1):\n");
  while (fgets(line, sizeof line, f)) {
    char type[16], mode[16];
    int pid;
    long start;
    char end[32];
    const char *who = "?";
    if (!strstr(line, id)) continue;
    if (sscanf(line, "%*d: %15s %*s %15s %d %*s %ld %31s", type, mode, &pid,
               &start, end) != 5)
      continue;
    if (pid == w->pid) who = "W";
    if (pid == r->pid) who = "R";
    if (pid == c->pid) who = "C";
    printf("    %s %s %-5s byte %ld-%s\n", who, type, mode, start, end);
  }
  fclose(f);
}

static int cmp(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}

static void stats(const char *what, double *v, double scale, const char *unit) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp);
  printf("  %-36s median %5.1f %s, min %5.1f, max %5.1f\n", what,
         s[RUNS / 2] * scale, unit, s[0] * scale, s[RUNS - 1] * scale);
}

static const char *rc_name(int rc) {
  return rc == SQLITE_OK ? "SQLITE_OK" : rc == SQLITE_ROW ? "SQLITE_ROW"
         : rc == SQLITE_BUSY ? "SQLITE_BUSY" : "other";
}

int main(void) {
  double c_ms[RUNS], w0_ms[RUNS], w5_ms[RUNS], r_at[RUNS];
  double p_ms[RUNS], fill_ms[RUNS], w5_at[RUNS], w5_lock[RUNS], w5_gap[RUNS];
  int calls[32] = {0};
  pin(3);
  printf("shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; W CPU 6, "
         "R CPU 8, C CPU 10; C busy timeout 3000 ms; %d runs per mode\n", RUNS);
  for (int mode = 0; mode < 2; mode++) {
    int full = mode == 0;
    printf("== %s ==\n", full ? "FULL" : "PASSIVE");
    for (int run = 0; run < RUNS; run++) {
      struct child w, r, c;
      struct reply x, rb, cs, cf, w0, w5, re;
      char ch;
      setup();
      w = spawn("W", 6, 0);
      r = spawn("R", 8, 0);
      c = spawn("C", 10, 3000);
      x = ask(&w, 'n', 5, 0);
      if (run == 0)
        printf("  W 5 commits (commits x frames: %s), shm mxFrame=%d\n", x.text,
               x.log);
      rb = ask(&r, 'b', 0, 0);
      x = ask(&w, 'n', 50, 0);
      if (run == 0)
        printf("  R BEGIN: count=%ld slot=%d snap.mxFrame=%d\n"
               "  W 50 commits (commits x frames: %s), shm mxFrame=%d\n",
               rb.count, rb.slot, rb.log, x.text, x.log);
      cs = ask(&c, full ? 'f' : 'p', 0, 0); /* returns at C's start */
      if (full) {
        struct timespec at;
        double t_r;
        if (read(c.note_r, &ch, 1) != 1) exit(1); /* C's first sleep */
        w0 = ask(&w, 'i', 0, cs.t_start);
        post(&w, 'i', 5000, cs.t_start);
        if (run == 0) show_shm_locks(&w, &r, &c);
        t_r = cs.t_start + R_COMMIT_MS;
        at.tv_sec = (time_t)(t_r / 1e3);
        at.tv_nsec = (long)((t_r - at.tv_sec * 1e3) * 1e6);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, 0);
        re = ask(&r, 'e', 0, 0);
        cf = wait_reply(&c);
        w5 = wait_reply(&w);
        c_ms[run] = cf.t_end - cf.t_start;
        w0_ms[run] = w0.t_end - w0.t_start;
        w5_ms[run] = w5.t_end - w5.t_start;
        w5_lock[run] = w5.t_write - cs.t_start;
        w5_gap[run] = w5.t_write - cf.t_end;
        calls[w5.nbusy & 31]++;
        w5_at[run] = w5.t_start - cs.t_start;
        r_at[run] = re.t_end - cs.t_start;
        fill_ms[run] = cf.backfill_ms;
        printf("  run %d: C busy=%d log=%d checkpointed=%d after %.1f ms, busy "
               "handler %d calls (slept %.0f ms), READ0 held %.1f ms\n"
               "         R COMMIT done at %.1f ms; W timeout 0: %s in %.0f us; "
               "W timeout 5000: from %.1f ms, WRITE at %.1f ms, %s after %.1f "
               "ms, busy handler %d calls (slept %.0f ms)\n",
               run + 1, cf.busy, cf.log, cf.ckpt, c_ms[run], cf.nbusy,
               cf.slept_ms, cf.backfill_ms, r_at[run], rc_name(w0.rc),
               w0_ms[run] * 1000, w5_at[run], w5_lock[run], rc_name(w5.rc),
               w5_ms[run],
               w5.nbusy, w5.slept_ms);
        if (run == 0)
          printf("  -shm lock calls, time from C's start (run 1):\n%s%s%s",
                 cf.text, w0.text, w5.text);
      } else {
        cf = wait_reply(&c);
        w0 = ask(&w, 'i', 0, cs.t_start);
        re = ask(&r, 'e', 0, 0);
        p_ms[run] = cf.t_end - cf.t_start;
        printf("  run %d: C busy=%d log=%d checkpointed=%d after %.2f ms, busy "
               "handler %d calls; then W timeout 0: %s\n", run + 1, cf.busy,
               cf.log, cf.ckpt, p_ms[run], cf.nbusy, rc_name(w0.rc));
        if (run == 0)
          printf("  -shm lock calls, time from C's start (run 1):\n%s%s",
                 cf.text, w0.text);
      }
      finish(&w);
      finish(&r);
      finish(&c);
    }
    if (full) {
      stats("C checkpoint time:", c_ms, 1, "ms");
      stats("C READ0 held (backfill + syncs):", fill_ms, 1, "ms");
      stats("R COMMIT done, from C's start:", r_at, 1, "ms");
      stats("W timeout 0, time to SQLITE_BUSY:", w0_ms, 1000, "us");
      stats("W timeout 5000, start from C's start:", w5_at, 1, "ms");
      stats("W timeout 5000, WRITE after C's end:", w5_gap, 1, "ms");
      stats("W timeout 5000, INSERT time:", w5_ms, 1, "ms");
      printf("  W timeout 5000, busy handler calls:");
      for (int k = 0; k < 32; k++)
        if (calls[k]) printf(" %d calls in %d runs;", k, calls[k]);
      printf("\n");
    } else {
      stats("C checkpoint time:", p_ms, 1000, "us");
    }
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall ckpt.c -lpthread -lm -o ckpt && cut -d" " -f1-3 /proc/loadavg && ./ckpt && cut -d" " -f1-3 /proc/loadavg
# -> 9.44 8.05 6.07
# -> shop.db: 1000 orders, WAL, synchronous=FULL, page 4096; W CPU 6, R CPU 8, C CPU 10; C busy timeout 3000 ms; 5 runs per mode
# -> == FULL ==
# ->   W 5 commits (commits x frames: 5 x 1), shm mxFrame=5
# ->   R BEGIN: count=1005 slot=1 snap.mxFrame=5
# ->   W 50 commits (commits x frames: 49 x 1, 1 x 3), shm mxFrame=57
# ->   /proc/locks on shop.db-shm while C and W wait (run 1):
# ->     W POSIX READ  byte 128-128
# ->     R POSIX READ  byte 124-124
# ->     R POSIX READ  byte 128-128
# ->     C POSIX WRITE byte 120-121
# ->     C POSIX READ  byte 128-128
# ->   run 1: C busy=0 log=57 checkpointed=57 after 534.2 ms, busy handler 14 calls (slept 528 ms), READ0 held 2.9 ms
# ->          R COMMIT done at 502.3 ms; W timeout 0: SQLITE_BUSY in 29 us; W timeout 5000: from 0.3 ms, WRITE at 629.5 ms, SQLITE_OK after 633.4 ms, busy handler 15 calls (slept 628 ms)
# ->   -shm lock calls, time from C's start (run 1):
# -> C   lock   EXCL   CKPT (byte 121)                ok    at      0.0 ms
# -> C   lock   EXCL   WRITE (byte 120)               ok    at      0.0 ms
# -> C   lock   EXCL   READ1 (byte 124)               BUSY  at      0.0 ms to 431.2 ms, 14 calls
# -> C   lock   EXCL   READ1 (byte 124)               ok    at    531.3 ms
# -> C   unlock EXCL   READ1 (byte 124)               ok    at    531.3 ms
# -> C   lock   EXCL   READ0 (byte 123)               ok    at    531.3 ms
# -> C   unlock EXCL   READ0 (byte 123)               ok    at    534.2 ms
# -> C   unlock EXCL   WRITE (byte 120)               ok    at    534.2 ms
# -> C   unlock EXCL   CKPT (byte 121)                ok    at    534.2 ms
# -> W   lock   EXCL   READ1 (byte 124)               BUSY  at      0.1 ms
# -> W   lock   EXCL   READ2 (byte 125)               ok    at      0.1 ms
# -> W   unlock EXCL   READ2 (byte 125)               ok    at      0.1 ms
# -> W   lock   SHARED READ2 (byte 125)               ok    at      0.1 ms
# -> W   lock   EXCL   WRITE (byte 120)               BUSY  at      0.1 ms
# -> W   unlock SHARED READ2 (byte 125)               ok    at      0.1 ms
# -> W   lock   EXCL   WRITE (byte 120)               BUSY  at      0.3 ms to 529.4 ms, 15 calls
# -> W   lock   EXCL   WRITE (byte 120)               ok    at    629.5 ms
# -> W   unlock EXCL   WRITE (byte 120)               ok    at    633.7 ms
# ->   run 2: C busy=0 log=57 checkpointed=57 after 533.2 ms, busy handler 14 calls (slept 528 ms), READ0 held 4.2 ms
# ->          R COMMIT done at 500.4 ms; W timeout 0: SQLITE_BUSY in 13 us; W timeout 5000: from 0.1 ms, WRITE at 630.2 ms, SQLITE_OK after 634.6 ms, busy handler 15 calls (slept 628 ms)
# ->   run 3: C busy=0 log=57 checkpointed=57 after 532.8 ms, busy handler 14 calls (slept 528 ms), READ0 held 3.8 ms
# ->          R COMMIT done at 501.9 ms; W timeout 0: SQLITE_BUSY in 17 us; W timeout 5000: from 0.4 ms, WRITE at 631.1 ms, SQLITE_OK after 635.4 ms, busy handler 15 calls (slept 628 ms)
# ->   run 4: C busy=0 log=57 checkpointed=57 after 532.4 ms, busy handler 14 calls (slept 528 ms), READ0 held 3.3 ms
# ->          R COMMIT done at 501.1 ms; W timeout 0: SQLITE_BUSY in 13 us; W timeout 5000: from 0.1 ms, WRITE at 629.8 ms, SQLITE_OK after 637.2 ms, busy handler 15 calls (slept 628 ms)
# ->   run 5: C busy=0 log=57 checkpointed=57 after 532.4 ms, busy handler 14 calls (slept 528 ms), READ0 held 3.2 ms
# ->          R COMMIT done at 500.1 ms; W timeout 0: SQLITE_BUSY in 18 us; W timeout 5000: from 0.1 ms, WRITE at 630.2 ms, SQLITE_OK after 634.5 ms, busy handler 15 calls (slept 628 ms)
# ->   C checkpoint time:                   median 532.8 ms, min 532.4, max 534.2
# ->   C READ0 held (backfill + syncs):     median   3.3 ms, min   2.9, max   4.2
# ->   R COMMIT done, from C's start:       median 501.1 ms, min 500.1, max 502.3
# ->   W timeout 0, time to SQLITE_BUSY:    median  16.8 us, min  12.6, max  29.3
# ->   W timeout 5000, start from C's start: median   0.1 ms, min   0.1, max   0.4
# ->   W timeout 5000, WRITE after C's end: median  97.3 ms, min  95.3, max  98.2
# ->   W timeout 5000, INSERT time:         median 634.6 ms, min 633.4, max 637.2
# ->   W timeout 5000, busy handler calls: 15 calls in 5 runs;
# -> == PASSIVE ==
# ->   W 5 commits (commits x frames: 5 x 1), shm mxFrame=5
# ->   R BEGIN: count=1005 slot=1 snap.mxFrame=5
# ->   W 50 commits (commits x frames: 49 x 1, 1 x 3), shm mxFrame=57
# ->   run 1: C busy=0 log=57 checkpointed=5 after 0.08 ms, busy handler 0 calls; then W timeout 0: SQLITE_OK
# ->   -shm lock calls, time from C's start (run 1):
# -> C   lock   EXCL   CKPT (byte 121)                ok    at      0.0 ms
# -> C   lock   EXCL   READ1 (byte 124)               BUSY  at      0.0 ms
# -> C   lock   EXCL   READ0 (byte 123)               ok    at      0.0 ms
# -> C   unlock EXCL   READ0 (byte 123)               ok    at      0.1 ms
# -> C   unlock EXCL   CKPT (byte 121)                ok    at      0.1 ms
# -> W   lock   EXCL   READ1 (byte 124)               BUSY  at      0.1 ms
# -> W   lock   EXCL   READ2 (byte 125)               ok    at      0.1 ms
# -> W   unlock EXCL   READ2 (byte 125)               ok    at      0.1 ms
# -> W   lock   SHARED READ2 (byte 125)               ok    at      0.1 ms
# -> W   lock   EXCL   WRITE (byte 120)               ok    at      0.1 ms
# -> W   unlock EXCL   WRITE (byte 120)               ok    at      1.3 ms
# -> W   unlock SHARED READ2 (byte 125)               ok    at      1.3 ms
# ->   run 2: C busy=0 log=57 checkpointed=5 after 0.07 ms, busy handler 0 calls; then W timeout 0: SQLITE_OK
# ->   run 3: C busy=0 log=57 checkpointed=5 after 0.08 ms, busy handler 0 calls; then W timeout 0: SQLITE_OK
# ->   run 4: C busy=0 log=57 checkpointed=5 after 0.08 ms, busy handler 0 calls; then W timeout 0: SQLITE_OK
# ->   run 5: C busy=0 log=57 checkpointed=5 after 0.09 ms, busy handler 0 calls; then W timeout 0: SQLITE_OK
# ->   C checkpoint time:                   median  78.3 us, min  71.1, max  90.8
# -> 9.16 8.02 6.07
```

</details>

- **Chuẩn bị.** R bắt đầu khi WAL có 5 frame, nên giữ slot 1 với mark 5 (`snap.mxFrame=5`). 50 commit sau thêm 52 frame: 49 commit một frame, một commit tràn page lá ghi 3 frame. `mxFrame` là 57.
- **C lấy `CKPT` rồi `WRITE` ngay ở 0.0 ms.** Mọi mode trừ `PASSIVE` lấy thêm lock `WRITE` ([`wal.c` dòng 4357-4360](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4357-L4360)). Comment ngay trên đó ghi: *"The SQLITE_CHECKPOINT_FULL, RESTART and TRUNCATE modes also obtain the exclusive "writer" lock"* ([dòng 4348-4350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4348-L4350)). Danh sách ở wal.html mục 9 không có ca writer bị checkpoint chặn này.
- **C chờ R.** Slot 1 có mark 5, nhỏ hơn 57, nên C phải lock độc quyền slot đó trước khi chép quá frame 5 ([`wal.c` dòng 2233-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2233-L2250)). R giữ read lock trên nó, nên lần nào cũng `BUSY`. Với mode `FULL`, mỗi lần `BUSY` gọi busy handler rồi thử lại ([`wal.c` dòng 2107-2124](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2107-L2124)). Lần thử thứ 14 ở 431.2 ms còn trước lúc R commit (trung vị 501.1 ms, min-max 500.1-502.3 ms). Lần thứ 15 sau giấc ngủ 100 ms, ở 531.3 ms, thì được.
- **C chép và giữ `READ0` 3.3 ms (min-max 2.9-4.2 ms).** Trong lúc đó C sync `-wal`, ghi page, rồi sync file database. Kết quả `busy=0 log=57 checkpointed=57`: đã chép hết 57 frame. Checkpoint phải lock độc quyền `READ0` trước khi chép ([`wal.c` dòng 2259-2261](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2259-L2261)), vì reader giữ `READ0` bỏ qua WAL và đọc thẳng file database ([dòng 364-365](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L364-L365)). Chép frame lúc đó sẽ đổi page dưới tay reader. Nếu không lấy được lock này, checkpoint bỏ qua cả phần chép ([dòng 2259-2344](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2259-L2344)).
- **C giữ byte 120 gần trọn checkpoint.** Checkpoint mất trung vị 532.8 ms (min-max 532.4-534.2 ms). Ở lần chạy 1, lần duy nhất in log lock, C lấy byte 120 ở 0.0 ms và bỏ ở 534.2 ms. Trong đó 528 ms là ngủ chờ R. `/proc/locks` in lock của C là `WRITE byte 120-121`: hai lock `WRITE` và `CKPT` kề nhau, cùng loại, của cùng một process được kernel gộp thành một ([`fs/locks.c` dòng 1190-1222](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L1190-L1222)). W chỉ còn read lock trên byte 128, vì sau mỗi lần thử bị từ chối, W kết thúc transaction đọc của nó ([`btree.c` dòng 3729-3732](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3729-L3732)).
- **W với busy timeout 0 nhận `SQLITE_BUSY` sau trung vị 16.8 µs (min-max 12.6-29.3 µs).** Trước đó W lấy được slot 2 làm read mark: thử slot 1 bị `BUSY` vì R giữ, nên dùng slot 2. Sau đó W bị từ chối ở byte 120 mà C đang giữ.
- **W với busy timeout 5000 ms lấy được `WRITE` trung vị 97.3 ms sau khi C xong (min-max 95.3-98.2 ms).** W thử lại 15 lần. Nó bắt đầu sau C 0.1-0.4 ms, nên lần thử thứ 15 rơi vào khoảng 529 ms, trước lúc C bỏ lock. Lần sau đó phải chờ thêm 100 ms. Cả `INSERT` mất trung vị 634.6 ms (min-max 633.4-637.2 ms), dù checkpoint chỉ giữ byte 120 khoảng 533 ms. Suy luận từ lịch ngủ: phần trễ sau khi C xong không vượt quá 100 ms, giấc ngủ dài nhất của lịch.
- **`PASSIVE`: `busy=0 log=57 checkpointed=5` sau trung vị 78.3 µs (min-max 71.1-90.8 µs), 0 lần gọi busy handler.** Pager không truyền busy handler cho `PASSIVE` ([`pager.c` dòng 7576-7582](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7576-L7582)), và log của C không có byte 120. Slot 1 bị `BUSY` một lần, giới hạn chép hạ xuống mark 5 của R, và C chép frame 1 tới 5 rồi trả về ([`wal.c` dòng 2244-2246](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2244-L2246)). Ngay sau đó W với busy timeout 0 lấy được byte 120 và trả `SQLITE_OK`. Kết quả khớp [wal.html mục 3.2](https://www.sqlite.org/wal.html#application_initiated_checkpoints): `PASSIVE` *"does as much work as it can without interfering with other database connections"*.

> Checkpoint `FULL`, `RESTART` và `TRUNCATE` chờ reader, và trong lúc chờ chúng giữ lock `WRITE`. Một reader giữ snapshot cũ vì vậy chặn được cả writer, qua checkpoint. Checkpoint chạy định kỳ bên cạnh writer thì nên dùng `PASSIVE`, và so cột `checkpointed` với `log` để biết đã chép hết chưa.

## 5. Nhiều thread trong một process

Lock của mục 2 tới 4 là lock giữa các connection. Trong một process còn một tầng nữa: mutex. Mỗi connection có thể có một mutex riêng, `db->mutex`, bao từng lời gọi API trên connection đó. Các connection tới cùng file trong một process còn dùng chung vài cấu trúc của cả process, mỗi cấu trúc có mutex riêng. Lock POSIX giữa các connection trong một process nằm ở [locking.md mục 4](locking/locking.md#4-nhiều-connection-trong-một-process). Mục này đo ba điều: connection nhận mutex nào, connection dùng chung nghĩa là gì với transaction, và thông lượng của hai cách chia connection cho thread.

### 5.1. Ba threading mode

[threadsafe.html mục 1](https://www.sqlite.org/threadsafe.html#overview) định nghĩa ba threading mode. Ở single-thread, *"all mutexes are disabled"*. Ở multi-thread, nhiều thread dùng được SQLite *"provided that no single database connection nor any object derived from database connection, such as a prepared statement, is used in two or more threads at the same time"*. Ở serialized, SQLite *"uses mutexes to serialize access to each object"*. Mode chọn được ở ba lúc: khi build, khi khởi động thư viện, và khi mở từng connection.

Chương trình dưới đây được link với ba bản build, `SQLITE_THREADSAFE` bằng 0, 1 và 2. Với mỗi mode khởi động, một process con gọi `sqlite3_config(mode)` trước `sqlite3_initialize()`. Nó mở ba connection với cờ 0, `SQLITE_OPEN_NOMUTEX` và `SQLITE_OPEN_FULLMUTEX`, rồi gọi lại `sqlite3_config(mode)` sau `sqlite3_initialize()` và sau `sqlite3_shutdown()`. Chương trình in mã trả về của ba lần gọi, và `sqlite3_db_mutex()` của từng connection có NULL hay không.

<details>
<summary>Code</summary>

```c
/* modes.c: the three threading modes of SQLite 3.53.4 and how a connection
 * picks its mode.
 *
 * The same program is linked with three builds of sqlite3.c
 * (SQLITE_THREADSAFE=0, 1, 2). For each build it prints sqlite3_threadsafe().
 * Then, for each start-time mode (none, SINGLETHREAD, MULTITHREAD,
 * SERIALIZED), a fresh child process:
 *   1. calls sqlite3_config(mode) before sqlite3_initialize(),
 *   2. opens three connections to an in-memory orders database with the
 *      open flag 0, SQLITE_OPEN_NOMUTEX and SQLITE_OPEN_FULLMUTEX, and
 *      prints whether sqlite3_db_mutex(db) is NULL,
 *   3. calls sqlite3_config(mode) again after sqlite3_initialize(),
 *   4. calls sqlite3_shutdown() and sqlite3_config(mode) a third time.
 * "set" means a real mutex object; build 0 has no mutex code, so a non-NULL
 * pointer there is printed as its raw value.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=0 -c sqlite3.c -o sqlite3_ts0.o
 *   gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=1 -c sqlite3.c -o sqlite3_ts1.o
 *   gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=2 -c sqlite3.c -o sqlite3_ts2.o
 *   for m in 0 1 2; do
 *     gcc -O2 -Wall modes.c sqlite3_ts$m.o -lpthread -lm -o modes$m && ./modes$m
 *   done
 */
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

static const int mode_op[] = {0, SQLITE_CONFIG_SINGLETHREAD,
                              SQLITE_CONFIG_MULTITHREAD,
                              SQLITE_CONFIG_SERIALIZED};
static const char *mode_name[] = {"(none)", "SINGLETHREAD", "MULTITHREAD",
                                  "SERIALIZED"};
static const int open_flag[] = {0, SQLITE_OPEN_NOMUTEX, SQLITE_OPEN_FULLMUTEX};

static const char *mutex_text(sqlite3_mutex *m, char *buf) {
  if (m == NULL) return "NULL";
  if ((uintptr_t)m < 4096) {
    snprintf(buf, 16, "%p", (void *)m);
    return buf;
  }
  return "set";
}

static void run_mode(int k) {
  int op = mode_op[k];
  char before[8] = "-", after[8] = "-", again[8] = "-";
  char cell[3][16];
  const char *shown[3];

  if (op) snprintf(before, sizeof before, "%d", sqlite3_config(op));
  sqlite3_initialize();
  for (int f = 0; f < 3; f++) {
    sqlite3 *db = NULL;
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | open_flag[f];
    if (sqlite3_open_v2(":memory:", &db, flags, NULL) != SQLITE_OK) {
      printf("open failed: %s\n", sqlite3_errmsg(db));
      return;
    }
    sqlite3_exec(db, "CREATE TABLE orders(id INTEGER PRIMARY KEY, total)",
                 NULL, NULL, NULL);
    shown[f] = mutex_text(sqlite3_db_mutex(db), cell[f]);
    sqlite3_close(db);
  }
  if (op) {
    snprintf(after, sizeof after, "%d", sqlite3_config(op));
    sqlite3_shutdown();
    snprintf(again, sizeof again, "%d", sqlite3_config(op));
  }
  printf("  %-13s %-7s %-6s %-9s %-5s %-8s %s\n", mode_name[k], before, after,
         again, shown[0], shown[1], shown[2]);
}

int main(void) {
  printf("sqlite3_threadsafe() = %d\n", sqlite3_threadsafe());
  printf("  %-13s %-24s %s\n", "", "sqlite3_config(mode) rc",
         "sqlite3_db_mutex(), open flag");
  printf("  %-13s %-7s %-6s %-9s %-5s %-8s %s\n", "start mode", "before",
         "after", "shutdown", "0", "NOMUTEX", "FULLMUTEX");
  fflush(stdout);
  for (int k = 0; k < 4; k++) {
    pid_t pid = fork();
    if (pid == 0) {
      run_mode(k);
      fflush(stdout);
      _exit(0);
    }
    waitpid(pid, NULL, 0);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=0 -c sqlite3.c -o sqlite3_ts0.o
gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=1 -c sqlite3.c -o sqlite3_ts1.o
gcc -O2 -DHAVE_FDATASYNC=1 -DSQLITE_THREADSAFE=2 -c sqlite3.c -o sqlite3_ts2.o
for m in 0 1 2; do gcc -O2 -Wall modes.c sqlite3_ts$m.o -lpthread -lm -o modes$m && ./modes$m; done
# -> sqlite3_threadsafe() = 0
# ->                 sqlite3_config(mode) rc  sqlite3_db_mutex(), open flag
# ->   start mode    before  after  shutdown  0     NOMUTEX  FULLMUTEX
# ->   (none)        -       -      -         NULL  NULL     0x8
# ->   SINGLETHREAD  1       21     1         NULL  NULL     0x8
# ->   MULTITHREAD   1       21     1         NULL  NULL     0x8
# ->   SERIALIZED    1       21     1         NULL  NULL     0x8
# -> sqlite3_threadsafe() = 1
# ->                 sqlite3_config(mode) rc  sqlite3_db_mutex(), open flag
# ->   start mode    before  after  shutdown  0     NOMUTEX  FULLMUTEX
# ->   (none)        -       -      -         set   NULL     set
# ->   SINGLETHREAD  0       21     0         NULL  NULL     NULL
# ->   MULTITHREAD   0       21     0         NULL  NULL     set
# ->   SERIALIZED    0       21     0         set   NULL     set
# -> sqlite3_threadsafe() = 2
# ->                 sqlite3_config(mode) rc  sqlite3_db_mutex(), open flag
# ->   start mode    before  after  shutdown  0     NOMUTEX  FULLMUTEX
# ->   (none)        -       -      -         NULL  NULL     set
# ->   SINGLETHREAD  0       21     0         NULL  NULL     NULL
# ->   MULTITHREAD   0       21     0         NULL  NULL     set
# ->   SERIALIZED    0       21     0         set   NULL     set
for i in 1 2 3 4 5; do (./modes0; ./modes1; ./modes2) | md5sum; done | sort | uniq -c
# ->       5 34ed04d16a9f005251133640f2f94e25  -
```

</details>

- **`sqlite3_threadsafe()` in đúng giá trị lúc build** ([`main.c` dòng 112-116](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L112-L116)), không theo mode chọn lúc chạy. Ở bản 1, dòng `SINGLETHREAD` vẫn in 1 dù không connection nào có mutex.
- **Cột `before`: 0 ở bản 1 và 2, 1 ở bản 0.** Ba option chọn mode chỉ ghi hai cờ toàn cục `bCoreMutex` và `bFullMutex` ([`main.c` dòng 452-478](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L452-L478)). Ở bản 0, ba nhánh đó bị bỏ khi build, nên option rơi vào nhánh mặc định và nhận `SQLITE_ERROR` ([dòng 752-755](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L752-L755)).
- **Cột `after` là 21, `SQLITE_MISUSE`, ở mọi hàng.** Sau `sqlite3_initialize()`, `sqlite3_config()` từ chối mọi option trừ hai option dùng được bất cứ lúc nào ([`main.c` dòng 434-444](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L434-L444)). Kiểm này đứng trước khi xét option, nên bản 0 cũng trả 21. Cột `shutdown` trở lại như cột `before`, vì `sqlite3_shutdown()` đặt lại cờ đã khởi động ([dòng 387](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L387)).
- **Ba cột cuối theo một quy tắc** ([`main.c` dòng 3382-3390](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L3382-L3390)). `bCoreMutex` bằng 0 thì connection không có mutex. Nếu `bCoreMutex` bằng 1, cờ `NOMUTEX` cho connection không có mutex, cờ `FULLMUTEX` cho connection có mutex, còn cờ 0 thì làm theo `bFullMutex`. Mặc định `bCoreMutex` là 1 và `bFullMutex` bằng `SQLITE_THREADSAFE==1` ([`global.c` dòng 240-241](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L240-L241)). Vì vậy cờ 0 cho `set` ở bản 1 và `NULL` ở bản 2: mặc định của bản 1 là serialized, của bản 2 là multi-thread.
- **`SINGLETHREAD` cho `NULL` ở cả ba cột**, kể cả `FULLMUTEX`, vì nó đặt `bCoreMutex` về 0. Hàng `MULTITHREAD` giống hàng `(none)` của bản 2, hàng `SERIALIZED` giống hàng `(none)` của bản 1. Cờ mở thắng mode khởi động, mode khởi động thắng giá trị lúc build. Ngoại lệ là single-thread lúc khởi động: nó thắng cả cờ `FULLMUTEX`.
- **Bản 0 in `0x8` ở cột `FULLMUTEX`.** Build không có mutex nào: cấp mutex là macro trả hằng `(sqlite3_mutex*)8`, còn lấy mutex là macro rỗng ([`mutex.h` dòng 53-64](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex.h#L53-L64)). `bCoreMutex` vẫn là 1 ở bản 0, nên cờ `FULLMUTEX` đi vào nhánh cấp mutex và nhận con trỏ giả đó.
- **Một md5 cho 5 lần chạy**: output tất định.

<div align="center">

| Mode | `db->mutex` | Mutex của cả process | Ứng dụng phải bảo đảm |
|:---|:---|:---|:---|
| Single-thread | Không | Không | Chỉ một thread dùng SQLite |
| Multi-thread | Không | Có | Mỗi connection và statement của nó chỉ một thread dùng tại một lúc |
| Serialized | Có, recursive | Có | Không cần gì cho cấu trúc dữ liệu; transaction vẫn là của connection (mục 5.2) |

</div>

> Chọn mode bằng cờ mở của từng connection: `SQLITE_OPEN_NOMUTEX` khi mỗi thread có connection riêng, `SQLITE_OPEN_FULLMUTEX` khi nhiều thread dùng chung. `sqlite3_config()` chỉ có tác dụng trước `sqlite3_initialize()`, gọi sau đó nhận `SQLITE_MISUSE`.

### 5.2. Một connection cho nhiều thread

Ở serialized mode, mutex của connection bảo vệ cấu trúc dữ liệu của connection. Chương trình dưới đây kiểm nó có bảo vệ transaction không. Hai thread T1 và T2 dùng chung một connection mở với `SQLITE_OPEN_FULLMUTEX` tới `orders.db`, journal mode mặc định. Hai semaphore ép thứ tự: T1 `BEGIN` và chèn order A, T2 chèn order B bằng một câu autocommit, rồi T1 `ROLLBACK`. Ở lượt thứ hai, T1 giữ một mutex của ứng dụng từ `BEGIN` tới `ROLLBACK`, và T2 lấy mutex đó trước khi chèn. Chương trình đọc thẳng hai trường bên trong: cờ autocommit của connection, và trạng thái transaction của B-tree chứa các bảng của file.

<details>
<summary>Code</summary>

```c
/* owner.c: a transaction belongs to the database connection, not to the
 * thread that ran BEGIN (SQLite 3.53.4, serialized connection).
 *
 * Two threads share one connection to orders.db (SQLITE_OPEN_FULLMUTEX).
 * Semaphores fix the order of their steps; nothing depends on sleep().
 *   shared:   T1 runs BEGIN and inserts order A. T2 inserts order B as a
 *             single autocommit statement. T1 runs ROLLBACK.
 *   app lock: same steps, but T1 holds an application mutex (like a
 *             std::mutex around the whole operation) from BEGIN to ROLLBACK,
 *             and T2 takes the same mutex before its INSERT.
 * After each step the thread prints the rc, sqlite3_get_autocommit(),
 * db->autoCommit and Btree.inTrans of "main" (0 NONE, 1 READ, 2 WRITE),
 * read through #include "sqlite3.c". While T1's transaction is open, T2 also
 * tries the connection mutex itself with sqlite3_mutex_try().
 * At the end the main thread counts the rows of orders A and B.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall owner.c -lpthread -lm -o owner && ./owner
 */
#include "sqlite3.c" /* first: it defines _GNU_SOURCE for mremap() */
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <unistd.h>

#define DB "orders.db"

static sqlite3 *db;
static sem_t go_t1, go_t2;
static pthread_mutex_t app_lock = PTHREAD_MUTEX_INITIALIZER;
static int use_app_lock;

static void show(const char *who, const char *what, int rc) {
  printf("  %s %-32s rc=%d get_autocommit=%d autoCommit=%d inTrans=%d\n", who,
         what, rc, sqlite3_get_autocommit(db), db->autoCommit,
         db->aDb[0].pBt->inTrans);
}

static void *run_t1(void *arg) {
  int rc;
  if (use_app_lock) pthread_mutex_lock(&app_lock);
  rc = sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
  show("T1", "BEGIN", rc);
  rc = sqlite3_exec(db, "INSERT INTO orders(item) VALUES('A')", NULL, NULL,
                    NULL);
  show("T1", "INSERT order A", rc);
  sem_post(&go_t2);
  sem_wait(&go_t1);
  rc = sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
  show("T1", "ROLLBACK", rc);
  if (use_app_lock) pthread_mutex_unlock(&app_lock);
  return NULL;
}

static void *run_t2(void *arg) {
  int rc;
  sem_wait(&go_t2);
  if (use_app_lock) {
    rc = pthread_mutex_trylock(&app_lock);
    printf("  T2 app mutex trylock: %s\n", rc == EBUSY ? "EBUSY" : "acquired");
    sem_post(&go_t1);
    pthread_mutex_lock(&app_lock);
  } else {
    rc = sqlite3_mutex_try(sqlite3_db_mutex(db));
    printf("  T2 sqlite3_mutex_try(db->mutex): %s\n",
           rc == SQLITE_OK ? "SQLITE_OK" : "SQLITE_BUSY");
    if (rc == SQLITE_OK) sqlite3_mutex_leave(sqlite3_db_mutex(db));
  }
  rc = sqlite3_exec(db, "INSERT INTO orders(item) VALUES('B')", NULL, NULL,
                    NULL);
  show("T2", "INSERT order B (autocommit)", rc);
  if (use_app_lock)
    pthread_mutex_unlock(&app_lock);
  else
    sem_post(&go_t1);
  return NULL;
}

static int count_item(const char *item) {
  sqlite3_stmt *st;
  int n = -1;
  sqlite3_prepare_v2(db, "SELECT count(*) FROM orders WHERE item=?", -1, &st,
                     NULL);
  sqlite3_bind_text(st, 1, item, -1, SQLITE_STATIC);
  if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return n;
}

int main(void) {
  static const char *name[] = {"shared connection, no app lock",
                               "app lock held from BEGIN to ROLLBACK"};
  for (use_app_lock = 0; use_app_lock < 2; use_app_lock++) {
    pthread_t th1, th2;
    unlink(DB);
    unlink(DB "-journal");
    sqlite3_open_v2(DB, &db,
                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                        SQLITE_OPEN_FULLMUTEX,
                    NULL);
    sqlite3_exec(db,
                 "CREATE TABLE orders(id INTEGER PRIMARY KEY, item TEXT)",
                 NULL, NULL, NULL);
    sem_init(&go_t1, 0, 0);
    sem_init(&go_t2, 0, 0);
    printf("%s:\n", name[use_app_lock]);
    pthread_create(&th1, NULL, run_t1, NULL);
    pthread_create(&th2, NULL, run_t2, NULL);
    pthread_join(th1, NULL);
    pthread_join(th2, NULL);
    printf("  rows after both threads: A=%d B=%d\n", count_item("A"),
           count_item("B"));
    sqlite3_close(db);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall owner.c -lpthread -lm -o owner && ./owner
# -> shared connection, no app lock:
# ->   T1 BEGIN                            rc=0 get_autocommit=0 autoCommit=0 inTrans=0
# ->   T1 INSERT order A                   rc=0 get_autocommit=0 autoCommit=0 inTrans=2
# ->   T2 sqlite3_mutex_try(db->mutex): SQLITE_OK
# ->   T2 INSERT order B (autocommit)      rc=0 get_autocommit=0 autoCommit=0 inTrans=2
# ->   T1 ROLLBACK                         rc=0 get_autocommit=1 autoCommit=1 inTrans=0
# ->   rows after both threads: A=0 B=0
# -> app lock held from BEGIN to ROLLBACK:
# ->   T1 BEGIN                            rc=0 get_autocommit=0 autoCommit=0 inTrans=0
# ->   T1 INSERT order A                   rc=0 get_autocommit=0 autoCommit=0 inTrans=2
# ->   T2 app mutex trylock: EBUSY
# ->   T1 ROLLBACK                         rc=0 get_autocommit=1 autoCommit=1 inTrans=0
# ->   T2 INSERT order B (autocommit)      rc=0 get_autocommit=1 autoCommit=1 inTrans=0
# ->   rows after both threads: A=0 B=1
for i in 1 2 3 4 5; do ./owner | md5sum; done | sort | uniq -c
# ->       5 ccdb8092075ef7227042b68d4bd51803  -
```

</details>

Mỗi câu SQL được biên dịch thành một chương trình bytecode, chạy trên máy ảo VDBE của SQLite. Mỗi lệnh của chương trình là một opcode, như `OP_Transaction` mở transaction trên B-tree ([vdbe.md mục 2](../vdbe/vdbe.md#2-từ-sql-tới-bytecode)). Trong Output, `inTrans` là trạng thái transaction của B-tree: 0 là không có, 1 là đọc, 2 là ghi ([`btreeInt.h` dòng 375-377](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L375-L377)).

- **`T1 BEGIN`: `autoCommit=0` mà `inTrans=0`.** `BEGIN` ở đây là DEFERRED, nên chỉ sinh opcode `OP_AutoCommit`, còn `BEGIN IMMEDIATE` và `BEGIN EXCLUSIVE` sinh thêm `OP_Transaction` ([`build.c` dòng 5258-5273](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L5258-L5273)). `OP_AutoCommit` chỉ ghi cờ autocommit ([`vdbe.c` dòng 4037-4041](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4037-L4041)). Câu ghi đầu tiên mới mở transaction ghi trên B-tree: `inTrans=2` sau `INSERT order A` ([`btree.c` dòng 3759](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3759)).
- **`T2 sqlite3_mutex_try(db->mutex): SQLITE_OK`.** Lúc transaction của T1 đang mở, mutex của connection rảnh. `sqlite3_exec()` chỉ giữ mutex từ đầu tới cuối lời gọi ([`legacy.c` dòng 46](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/legacy.c#L46), [dòng 139](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/legacy.c#L139)), `sqlite3_step()` cũng vậy ([`vdbeapi.c` dòng 929](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L929), [dòng 964](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L964)). Mutex bao từng lời gọi API, không bao transaction.
- **`T2 INSERT order B (autocommit)`: `rc=0`, nhưng sau đó `get_autocommit=0`, `inTrans=2`.** Khi câu lệnh xong, SQLite chỉ commit nếu cờ autocommit đang bật ([`vdbeaux.c` dòng 3401-3403](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3401-L3403)). Cờ đó là của connection và đang là 0 do `BEGIN` của T1. Row B vì vậy nằm trong transaction của T1.
- **`T1 ROLLBACK`, rồi `A=0 B=0`.** Rollback huỷ cả transaction của connection ([`vdbe.c` dòng 4024-4028](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4024-L4028)), không phân biệt row do thread nào chèn. T2 đã nhận `SQLITE_OK` mà row B vẫn mất.
- **Lượt có mutex của ứng dụng: `EBUSY`, rồi `A=0 B=1`.** T2 tới lúc T1 còn giữ mutex, nên chỉ chèn sau `ROLLBACK`, lúc cờ autocommit đã về 1. Câu của T2 tự commit.
- **Một md5 cho 5 lần chạy**: thứ tự do semaphore và mutex ép, không do thời gian.

> Serialized mode chỉ làm từng lời gọi API an toàn. Transaction, statement đang chạy và lỗi gần nhất là của connection, nên mọi thread dùng chung connection dùng chung chúng. Thread nào mở transaction trên connection dùng chung thì phải giữ một mutex của ứng dụng từ `BEGIN` tới `COMMIT` hay `ROLLBACK`.

[c3ref/errcode](https://www.sqlite.org/c3ref/errcode.html) nói thêm một hệ quả: ở serialized mode, lỗi của thread khác có thể ghi đè lỗi gần nhất trước khi thread này đọc nó. Tài liệu khuyên lấy `sqlite3_db_mutex()` quanh cả chuỗi lời gọi. Lab không đo ca này.

### 5.3. Thông lượng tra khoá theo số thread

Chương trình dưới đây tạo hai file, một ở WAL mode, một ở `DELETE`. Mỗi file có bảng `hashes` 100000 khoá 32 byte ngẫu nhiên. N thread, N bằng 1, 2, 4, 8, tra các khoá có thật chọn ngẫu nhiên trong cửa sổ 1 s. Thread thứ i ghim lên CPU 12+i, một E-core. Bảy cấu hình được so:

<div align="center">

| Cấu hình | Mô tả |
|:---|:---|
| a | Một connection `FULLMUTEX` chung cho mọi thread, WAL |
| b | Mỗi thread một connection `NOMUTEX` và một statement đã prepare, WAL |
| c | Như b, cộng `SQLITE_CONFIG_MEMSTATUS=0` |
| d | Như b, ở `journal_mode=DELETE` |
| e | Như b, nhưng prepare lại statement ở mỗi lần tra |
| f | Như e, tắt lookaside |
| g | Như f, cộng `SQLITE_CONFIG_MEMSTATUS=0` |

</div>

Lookaside là bộ cấp phát riêng của mỗi connection: một vùng nhớ chia sẵn thành slot, dùng cho các lần cấp phát nhỏ của connection đó ([`SQLITE_DBCONFIG_LOOKASIDE`](https://www.sqlite.org/c3ref/c_dbconfig_defensive.html#sqlitedbconfiglookaside)). Lấy và trả slot không vào mutex chung nào ([`malloc.c` dòng 643-690](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L643-L690)). `MEMSTATUS` bật thống kê cấp phát bộ nhớ ([`SQLITE_CONFIG_MEMSTATUS`](https://www.sqlite.org/c3ref/c_config_covering_index_scan.html#sqliteconfigmemstatus)), và SQLite giữ thống kê đó bằng mutex `mem0.mutex` quanh mỗi lần cấp phát trên heap ([`malloc.c` dòng 296-309](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L296-L309)). Cả hai đều bật mặc định ([`global.c` dòng 239](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L239), [dòng 251](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L251)).

Mỗi ô (cấu hình, N) chạy 5 lần, mỗi lần trong một process mới. Một lượt riêng với N = 1 và N = 8 bọc bộ mutex của SQLite bằng một bộ đếm. Bộ đếm thử `xMutexTry` trước, thất bại thì đếm một lần tranh chấp rồi mới chờ. Lượt đó cũng đếm lời gọi `fcntl`, `stat`, `fstat`, `pread` của unix VFS. Mutex được gọi tên theo trường giữ nó, như `db->mutex` của connection, `unixInodeInfo.pLockMutex` của lock POSIX, `unixShmNode.pShmMutex` của wal-index.

<details>
<summary>Code</summary>

```c
/* lookup.c: key lookups per second with N threads (SQLite 3.53.4).
 *
 * hashes(hash BLOB PRIMARY KEY, value_id INTEGER) WITHOUT ROWID holds
 * 100000 random 32-byte keys, like a file-hash cache. A thread looks up
 * randomly chosen existing keys with "SELECT value_id FROM hashes WHERE
 * hash=?" for a 1 s window. Thread i is pinned to CPU 12+i (one E-core
 * each). Configurations:
 *   a  one connection shared by all threads (SQLITE_OPEN_FULLMUTEX), WAL;
 *      each thread prepares its statement once
 *   b  one connection per thread (SQLITE_OPEN_NOMUTEX), WAL; prepared once
 *   c  as b, plus sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0)
 *   d  as b, but the database is in journal_mode=DELETE
 *   e  as b, but each lookup prepares and finalizes its own statement
 *   f  as e, with the lookaside allocator of each connection turned off
 *      (SQLITE_DBCONFIG_LOOKASIDE, 0, 0), so allocations go to sqlite3Malloc
 *   g  as f, plus sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0)
 * Every connection uses cache_size=-16384 (16 MiB, larger than the file) and
 * reads the whole table once before the window, so lookups hit its cache.
 * Each (configuration, N) cell runs RUNS times; every run is a fresh child
 * process, because MEMSTATUS and the mutex methods must be set before
 * sqlite3_initialize(). Runs are interleaved: run 1 of every cell, then run 2.
 *
 * Contention pass (N=1 and N=8): the child fetches the built-in mutex
 * methods with SQLITE_CONFIG_GETMUTEX and installs a wrapper with
 * SQLITE_CONFIG_MUTEX. The wrapper's xMutexEnter calls the original
 * xMutexTry first; if that fails it counts one contended entry, then calls
 * the original xMutexEnter. Mutexes are named by their xMutexAlloc id, or by
 * the field that holds them, found through #include "sqlite3.c". The same
 * pass counts the fcntl, stat, fstat and pread calls of the unix VFS,
 * replaced with xSetSystemCall. All counts are kept per thread and only
 * inside the 1 s window.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall lookup.c -lpthread -lm -o lookup
 *   ./lookup
 */
#include "sqlite3.c" /* first: it defines _GNU_SOURCE for mremap() */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NKEYS 100000
#define RUNS 5
#define FIRST_CPU 12
#define MAXW 256
#define MAXLAB 24
#define LOOKUP_SQL "SELECT value_id FROM hashes WHERE hash=?"

#define NCFG 7
static const char *cfg_name[] = {
    "a shared conn, WAL",   "b conn/thread, WAL",   "c b + MEMSTATUS=0",
    "d conn/thread, DELETE", "e b + prepare/lookup", "f e + no lookaside",
    "g f + MEMSTATUS=0"};
static const int n_list[] = {1, 2, 4, 8};

static unsigned char keys[NKEYS][32];

static void make_keys(void) {
  uint64_t s = 42;
  for (int i = 0; i < NKEYS; i++)
    for (int j = 0; j < 4; j++) {
      uint64_t z = (s += 0x9e3779b97f4a7c15ULL);
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
      z ^= z >> 31;
      memcpy(keys[i] + 8 * j, &z, 8);
    }
}

/* ---- counting mutex wrapper ---- */

typedef struct wrap {
  sqlite3_mutex *real;
  int id, idx;
  const char *label;
} wrap;

static sqlite3_mutex_methods orig;
static wrap statics[SQLITE_MUTEX_STATIC_VFS3 + 1];
static wrap *all_wraps[MAXW];
static atomic_int n_wraps;
static __thread long *t_enter, *t_wait, *t_sys;

static void add_wrap(wrap *w) {
  w->idx = atomic_fetch_add(&n_wraps, 1);
  all_wraps[w->idx] = w;
}

static int w_init(void) {
  int rc = orig.xMutexInit();
  for (int id = SQLITE_MUTEX_STATIC_MAIN; id <= SQLITE_MUTEX_STATIC_VFS3;
       id++) {
    statics[id].real = orig.xMutexAlloc(id);
    statics[id].id = id;
    add_wrap(&statics[id]);
  }
  return rc;
}
static int w_end(void) { return orig.xMutexEnd(); }
static sqlite3_mutex *w_alloc(int id) {
  if (id > SQLITE_MUTEX_RECURSIVE) return (sqlite3_mutex *)&statics[id];
  wrap *w = calloc(1, sizeof *w);
  w->real = orig.xMutexAlloc(id);
  if (w->real == NULL) {
    free(w);
    return NULL;
  }
  w->id = id;
  add_wrap(w);
  return (sqlite3_mutex *)w;
}
/* the wrap stays allocated so that its index is never reused */
static void w_free(sqlite3_mutex *m) { orig.xMutexFree(((wrap *)m)->real); }
static void w_enter(sqlite3_mutex *m) {
  wrap *w = (wrap *)m;
  if (orig.xMutexTry(w->real) == SQLITE_OK) {
    if (t_enter) t_enter[w->idx]++;
    return;
  }
  if (t_enter) {
    t_enter[w->idx]++;
    t_wait[w->idx]++;
  }
  orig.xMutexEnter(w->real);
}
static int w_try(sqlite3_mutex *m) { return orig.xMutexTry(((wrap *)m)->real); }
static void w_leave(sqlite3_mutex *m) { orig.xMutexLeave(((wrap *)m)->real); }

static void install_wrapper(int verbose) {
  static sqlite3_mutex_methods w = {w_init, w_end,   w_alloc, w_free,
                                    w_enter, w_try, w_leave, 0, 0};
  sqlite3_config(SQLITE_CONFIG_GETMUTEX, &orig);
  if (verbose)
    printf("GETMUTEX before the first sqlite3_initialize(): xMutexAlloc %s\n",
           orig.xMutexAlloc ? "set" : "NULL");
  sqlite3_initialize();
  sqlite3_shutdown();
  sqlite3_config(SQLITE_CONFIG_GETMUTEX, &orig);
  if (verbose)
    printf("GETMUTEX after sqlite3_initialize() + sqlite3_shutdown(): "
           "xMutexAlloc %s\n", orig.xMutexAlloc ? "set" : "NULL");
  sqlite3_config(SQLITE_CONFIG_MUTEX, &w);
}

static const char *static_label(int id) {
  switch (id) {
  case SQLITE_MUTEX_STATIC_MAIN: return "STATIC_MAIN";
  case SQLITE_MUTEX_STATIC_MEM: return "STATIC_MEM (mem0.mutex)";
  case SQLITE_MUTEX_STATIC_OPEN: return "STATIC_OPEN";
  case SQLITE_MUTEX_STATIC_PRNG: return "STATIC_PRNG";
  case SQLITE_MUTEX_STATIC_LRU: return "STATIC_LRU (pcache1 group)";
  case SQLITE_MUTEX_STATIC_PMEM: return "STATIC_PMEM";
  case SQLITE_MUTEX_STATIC_VFS1: return "STATIC_VFS1 (unixBigLock)";
  default: return "STATIC other";
  }
}

static void label_conn(sqlite3 *db) {
  if (db->mutex) ((wrap *)db->mutex)->label = "db->mutex (RECURSIVE)";
  Pager *pager = sqlite3BtreePager(db->aDb[0].pBt);
  unixInodeInfo *inode = ((unixFile *)pager->fd)->pInode;
  ((wrap *)inode->pLockMutex)->label = "unixInodeInfo.pLockMutex (FAST)";
  if (inode->pShmNode)
    ((wrap *)inode->pShmNode->pShmMutex)->label = "unixShmNode.pShmMutex (FAST)";
}

/* ---- syscall counters, installed with xSetSystemCall ---- */

enum { SYS_FCNTL, SYS_STAT, SYS_FSTAT, SYS_PREAD, NSYS };
static const char *sys_name[] = {"fcntl", "stat", "fstat", "pread"};
static sqlite3_syscall_ptr o_sys[NSYS];

static int c_fcntl(int fd, int cmd, ...) {
  va_list ap;
  va_start(ap, cmd);
  void *arg = va_arg(ap, void *);
  va_end(ap);
  if (t_sys) t_sys[SYS_FCNTL]++;
  return ((int (*)(int, int, ...))o_sys[SYS_FCNTL])(fd, cmd, arg);
}
static int c_stat(const char *path, struct stat *buf) {
  if (t_sys) t_sys[SYS_STAT]++;
  return ((int (*)(const char *, struct stat *))o_sys[SYS_STAT])(path, buf);
}
static int c_fstat(int fd, struct stat *buf) {
  if (t_sys) t_sys[SYS_FSTAT]++;
  return ((int (*)(int, struct stat *))o_sys[SYS_FSTAT])(fd, buf);
}
static ssize_t c_pread(int fd, void *buf, size_t n, off_t off) {
  if (t_sys) t_sys[SYS_PREAD]++;
  return ((ssize_t(*)(int, void *, size_t, off_t))o_sys[SYS_PREAD])(
      fd, buf, n, off);
}

static void install_syscalls(void) {
  sqlite3_vfs *vfs = sqlite3_vfs_find(NULL);
  sqlite3_syscall_ptr fn[NSYS] = {
      (sqlite3_syscall_ptr)c_fcntl, (sqlite3_syscall_ptr)c_stat,
      (sqlite3_syscall_ptr)c_fstat, (sqlite3_syscall_ptr)c_pread};
  for (int i = 0; i < NSYS; i++) {
    o_sys[i] = vfs->xGetSystemCall(vfs, sys_name[i]);
    vfs->xSetSystemCall(vfs, sys_name[i], fn[i]);
  }
}

/* ---- one measured run ---- */

struct lab {
  char label[40];
  long enter, wait;
};
struct result {
  double rate;
  long lookups, misses, min_thread, max_thread;
  long sys[NSYS];
  int nlab;
  struct lab lab[MAXLAB];
};

struct worker {
  int idx;
  sqlite3 *db;
  long lookups, misses;
  long enter[MAXW], wait[MAXW], sys[NSYS];
} __attribute__((aligned(64)));

static pthread_barrier_t start_line;
static atomic_int stop;
static int counting, prep_each;

static void *run_worker(void *arg) {
  struct worker *wk = arg;
  cpu_set_t set;
  sqlite3_stmt *st;
  uint64_t rng = 0x2545f4914f6cdd1dULL * (wk->idx + 1);
  long n = 0, miss = 0;

  CPU_ZERO(&set);
  CPU_SET(FIRST_CPU + wk->idx, &set);
  pthread_setaffinity_np(pthread_self(), sizeof set, &set);
  if (!prep_each) sqlite3_prepare_v2(wk->db, LOOKUP_SQL, -1, &st, NULL);
  pthread_barrier_wait(&start_line);
  if (counting) {
    t_enter = wk->enter;
    t_wait = wk->wait;
    t_sys = wk->sys;
  }
  while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    int k = (int)((rng * 0x2545f4914f6cdd1dULL) >> 33) % NKEYS;
    if (prep_each) sqlite3_prepare_v2(wk->db, LOOKUP_SQL, -1, &st, NULL);
    sqlite3_bind_blob(st, 1, keys[k], 32, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW)
      (void)sqlite3_column_int64(st, 0);
    else
      miss++;
    if (prep_each)
      sqlite3_finalize(st);
    else
      sqlite3_reset(st);
    n++;
  }
  t_enter = t_wait = t_sys = NULL;
  wk->lookups = n;
  wk->misses = miss;
  if (!prep_each) sqlite3_finalize(st);
  return NULL;
}

static int no_lookaside;

static sqlite3 *open_conn(const char *path, int flags) {
  sqlite3 *db;
  sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | flags, NULL);
  if (no_lookaside) sqlite3_db_config(db, SQLITE_DBCONFIG_LOOKASIDE, NULL, 0, 0);
  sqlite3_exec(db, "PRAGMA cache_size=-16384; SELECT count(*) FROM hashes",
               NULL, NULL, NULL);
  return db;
}

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void run_cell(int cfg, int n, int out_fd) {
  static struct worker wk[8];
  pthread_t th[8];
  sqlite3 *shared = NULL;
  struct result res = {0};
  const char *path = cfg == 3 ? "hashes_del.db" : "hashes_wal.db";
  struct timespec window = {1, 0};

  if (cfg == 2 || cfg == 6) sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0);
  prep_each = cfg >= 4;
  no_lookaside = cfg >= 5;
  sqlite3_initialize();
  if (counting) install_syscalls();
  if (cfg == 0) {
    shared = open_conn(path, SQLITE_OPEN_FULLMUTEX);
    if (counting) label_conn(shared);
  }
  for (int i = 0; i < n; i++) {
    wk[i].idx = i;
    wk[i].db = shared ? shared : open_conn(path, SQLITE_OPEN_NOMUTEX);
    if (counting) label_conn(wk[i].db);
  }
  pthread_barrier_init(&start_line, NULL, n + 1);
  for (int i = 0; i < n; i++) pthread_create(&th[i], NULL, run_worker, &wk[i]);
  pthread_barrier_wait(&start_line);
  double t0 = now_s();
  nanosleep(&window, NULL);
  atomic_store(&stop, 1);
  double t1 = now_s();
  for (int i = 0; i < n; i++) pthread_join(th[i], NULL);

  res.min_thread = res.max_thread = wk[0].lookups;
  for (int i = 0; i < n; i++) {
    res.lookups += wk[i].lookups;
    res.misses += wk[i].misses;
    for (int k = 0; k < NSYS; k++) res.sys[k] += wk[i].sys[k];
    if (wk[i].lookups < res.min_thread) res.min_thread = wk[i].lookups;
    if (wk[i].lookups > res.max_thread) res.max_thread = wk[i].lookups;
  }
  res.rate = res.lookups / (t1 - t0);
  for (int x = 0; counting && x < n_wraps; x++) {
    wrap *w = all_wraps[x];
    long e = 0, c = 0;
    for (int i = 0; i < n; i++) {
      e += wk[i].enter[x];
      c += wk[i].wait[x];
    }
    if (e == 0) continue;
    const char *name = w->label;
    if (!name) name = w->id > SQLITE_MUTEX_RECURSIVE ? static_label(w->id)
                      : w->id == SQLITE_MUTEX_FAST   ? "other FAST"
                                                     : "other RECURSIVE";
    int j = 0;
    while (j < res.nlab && strcmp(res.lab[j].label, name)) j++;
    if (j == res.nlab) snprintf(res.lab[res.nlab++].label, 40, "%s", name);
    res.lab[j].enter += e;
    res.lab[j].wait += c;
  }
  if (write(out_fd, &res, sizeof res) != sizeof res) _exit(1);
}

static struct result fork_cell(int cfg, int n) {
  int fd[2];
  struct result res = {0};
  if (pipe(fd)) exit(1);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    close(fd[0]);
    if (counting) install_wrapper(counting == 1);
    run_cell(cfg, n, fd[1]);
    fflush(stdout);
    _exit(0);
  }
  close(fd[1]);
  if (read(fd[0], &res, sizeof res) != sizeof res) {
    printf("run failed: cfg %d n %d\n", cfg, n);
    exit(1);
  }
  close(fd[0]);
  waitpid(pid, NULL, 0);
  return res;
}

/* ---- setup and statistics ---- */

static void create_db(const char *path, const char *mode) {
  pid_t pid = fork();
  if (pid == 0) {
    sqlite3 *db;
    sqlite3_stmt *st;
    char sql[64];
    unlink(path);
    sqlite3_open(path, &db);
    snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_exec(db,
                 "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER)"
                 " WITHOUT ROWID; BEGIN",
                 NULL, NULL, NULL);
    sqlite3_prepare_v2(db, "INSERT INTO hashes VALUES(?, ?)", -1, &st, NULL);
    for (int i = 0; i < NKEYS; i++) {
      sqlite3_bind_blob(st, 1, keys[i], 32, SQLITE_STATIC);
      sqlite3_bind_int(st, 2, i + 1);
      sqlite3_step(st);
      sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    sqlite3_exec(db, "COMMIT; VACUUM", NULL, NULL, NULL);
    sqlite3_close(db);
    _exit(0);
  }
  waitpid(pid, NULL, 0);
  struct stat sb;
  stat(path, &sb);
  printf("%s: %d keys, journal_mode=%s, %lld KiB\n", path, NKEYS, mode,
         (long long)sb.st_size / 1024);
}

static int cmp_d(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}
static void stats(double *v, double *med, double *lo, double *hi) {
  double s[RUNS];
  memcpy(s, v, sizeof s);
  qsort(s, RUNS, sizeof s[0], cmp_d);
  *med = s[RUNS / 2];
  *lo = s[0];
  *hi = s[RUNS - 1];
}

int main(void) {
  static struct result tp[NCFG][4][RUNS], ct[NCFG][2][RUNS];
  static const int ct_n[] = {1, 8};
  long misses = 0, total = 0;
  double v[RUNS], med, lo, hi;

  setvbuf(stdout, NULL, _IOLBF, 0);
  make_keys();
  create_db("hashes_wal.db", "WAL");
  create_db("hashes_del.db", "DELETE");

  printf("throughput: %d runs per cell, 1 s window, thread i on CPU %d+i\n",
         RUNS, FIRST_CPU);
  for (int r = 0; r < RUNS; r++)
    for (int c = 0; c < NCFG; c++)
      for (int k = 0; k < 4; k++) tp[c][k][r] = fork_cell(c, n_list[k]);
  for (int c = 0; c < NCFG; c++)
    for (int k = 0; k < 4; k++) {
      for (int r = 0; r < RUNS; r++) {
        v[r] = tp[c][k][r].rate / 1000;
        misses += tp[c][k][r].misses;
        total += tp[c][k][r].lookups;
      }
      stats(v, &med, &lo, &hi);
      printf("  %-22s N=%d  median %5.0f k lookups/s  (min-max %4.0f-%4.0f)"
             "  per thread %4.0f k/s\n",
             cfg_name[c], n_list[k], med, lo, hi, med / n_list[k]);
    }

  counting = 1;
  printf("contention: N=1 and N=8, %d runs per cell, counting wrapper on\n",
         RUNS);
  for (int r = 0; r < RUNS; r++)
    for (int c = 0; c < NCFG; c++)
      for (int k = 0; k < 2; k++) {
        ct[c][k][r] = fork_cell(c, ct_n[k]);
        counting = 2; /* print the GETMUTEX lines only in the first run */
      }
  for (int c = 0; c < NCFG; c++)
    for (int k = 0; k < 2; k++) {
      struct result *cr = ct[c][k];
      for (int r = 0; r < RUNS; r++) {
        v[r] = cr[r].rate / 1000;
        misses += cr[r].misses;
        total += cr[r].lookups;
      }
      stats(v, &med, &lo, &hi);
      printf("  %s, N=%d: median %.0f k lookups/s (min-max %.0f-%.0f)\n",
             cfg_name[c], ct_n[k], med, lo, hi);
      if (ct_n[k] > 1) {
        double mn[RUNS], mx[RUNS], mnm, mxm, x0, x1;
        for (int r = 0; r < RUNS; r++) {
          mn[r] = 100.0 * cr[r].min_thread / cr[r].lookups;
          mx[r] = 100.0 * cr[r].max_thread / cr[r].lookups;
        }
        stats(mn, &mnm, &x0, &x1);
        stats(mx, &mxm, &x0, &x1);
        printf("    share of lookups per thread: min %.1f%%, max %.1f%% "
               "(medians)\n", mnm, mxm);
      }
      printf("    syscalls/lookup (median):");
      for (int q = 0; q < NSYS; q++) {
        for (int r = 0; r < RUNS; r++)
          v[r] = (double)cr[r].sys[q] / cr[r].lookups;
        stats(v, &med, &lo, &hi);
        printf(" %s %.3f", sys_name[q], med);
      }
      printf("\n");
      /* labels seen in run 0; a label missing in another run counts as 0 */
      for (int j = 0; j < cr[0].nlab; j++) {
        const char *name = cr[0].lab[j].label;
        double e[RUNS], t[RUNS], p[RUNS], em, tm, pm, pl, ph, x0, x1;
        for (int r = 0; r < RUNS; r++) {
          e[r] = t[r] = p[r] = 0;
          for (int q = 0; q < cr[r].nlab; q++)
            if (!strcmp(cr[r].lab[q].label, name)) {
              e[r] = (double)cr[r].lab[q].enter / cr[r].lookups;
              t[r] = cr[r].lab[q].enter;
              p[r] = 100.0 * cr[r].lab[q].wait / cr[r].lab[q].enter;
            }
        }
        stats(e, &em, &x0, &x1);
        stats(t, &tm, &x0, &x1);
        stats(p, &pm, &pl, &ph);
        printf("    %-32s enters/lookup %6.3f (%8.0f/run)  contended %4.1f%% "
               "(min-max %.1f-%.1f%%)\n",
               name, em, tm, pm, pl, ph);
      }
    }
  printf("lookups without a row: %ld of %ld\n", misses, total);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall lookup.c -lpthread -lm -o lookup
(cat /proc/loadavg; ./lookup; cat /proc/loadavg) > lookup.out
sed -E 's#^([0-9.]+ [0-9.]+ [0-9.]+) [0-9]+/[0-9]+ [0-9]+$#\1#' lookup.out
# -> 6.89 6.61 5.17
# -> hashes_wal.db: 100000 keys, journal_mode=WAL, 4016 KiB
# -> hashes_del.db: 100000 keys, journal_mode=DELETE, 4016 KiB
# -> throughput: 5 runs per cell, 1 s window, thread i on CPU 12+i
# ->   a shared conn, WAL     N=1  median   329 k lookups/s  (min-max  319- 410)  per thread  329 k/s
# ->   a shared conn, WAL     N=2  median   263 k lookups/s  (min-max  244- 381)  per thread  131 k/s
# ->   a shared conn, WAL     N=4  median   270 k lookups/s  (min-max  252- 291)  per thread   67 k/s
# ->   a shared conn, WAL     N=8  median   262 k lookups/s  (min-max  241- 284)  per thread   33 k/s
# ->   b conn/thread, WAL     N=1  median   360 k lookups/s  (min-max  330- 410)  per thread  360 k/s
# ->   b conn/thread, WAL     N=2  median   808 k lookups/s  (min-max  750- 911)  per thread  404 k/s
# ->   b conn/thread, WAL     N=4  median  1640 k lookups/s  (min-max 1601-1858)  per thread  410 k/s
# ->   b conn/thread, WAL     N=8  median  1945 k lookups/s  (min-max 1847-1973)  per thread  243 k/s
# ->   c b + MEMSTATUS=0      N=1  median   373 k lookups/s  (min-max  339- 457)  per thread  373 k/s
# ->   c b + MEMSTATUS=0      N=2  median   770 k lookups/s  (min-max  722- 991)  per thread  385 k/s
# ->   c b + MEMSTATUS=0      N=4  median  1590 k lookups/s  (min-max 1512-1808)  per thread  397 k/s
# ->   c b + MEMSTATUS=0      N=8  median  1889 k lookups/s  (min-max 1876-1983)  per thread  236 k/s
# ->   d conn/thread, DELETE  N=1  median   124 k lookups/s  (min-max  115- 136)  per thread  124 k/s
# ->   d conn/thread, DELETE  N=2  median   282 k lookups/s  (min-max  243- 314)  per thread  141 k/s
# ->   d conn/thread, DELETE  N=4  median   471 k lookups/s  (min-max  443- 511)  per thread  118 k/s
# ->   d conn/thread, DELETE  N=8  median   684 k lookups/s  (min-max  647- 689)  per thread   86 k/s
# ->   e b + prepare/lookup   N=1  median   194 k lookups/s  (min-max  161- 205)  per thread  194 k/s
# ->   e b + prepare/lookup   N=2  median   333 k lookups/s  (min-max  299- 357)  per thread  167 k/s
# ->   e b + prepare/lookup   N=4  median   696 k lookups/s  (min-max  620- 707)  per thread  174 k/s
# ->   e b + prepare/lookup   N=8  median  1227 k lookups/s  (min-max 1218-1252)  per thread  153 k/s
# ->   f e + no lookaside     N=1  median   164 k lookups/s  (min-max  155- 169)  per thread  164 k/s
# ->   f e + no lookaside     N=2  median   211 k lookups/s  (min-max  209- 228)  per thread  105 k/s
# ->   f e + no lookaside     N=4  median   168 k lookups/s  (min-max  150- 177)  per thread   42 k/s
# ->   f e + no lookaside     N=8  median   100 k lookups/s  (min-max   98- 102)  per thread   13 k/s
# ->   g f + MEMSTATUS=0      N=1  median   188 k lookups/s  (min-max  156- 194)  per thread  188 k/s
# ->   g f + MEMSTATUS=0      N=2  median   313 k lookups/s  (min-max  288- 372)  per thread  157 k/s
# ->   g f + MEMSTATUS=0      N=4  median   574 k lookups/s  (min-max  548- 638)  per thread  144 k/s
# ->   g f + MEMSTATUS=0      N=8  median  1156 k lookups/s  (min-max 1131-1171)  per thread  145 k/s
# -> contention: N=1 and N=8, 5 runs per cell, counting wrapper on
# -> GETMUTEX before the first sqlite3_initialize(): xMutexAlloc NULL
# -> GETMUTEX after sqlite3_initialize() + sqlite3_shutdown(): xMutexAlloc set
# ->   a shared conn, WAL, N=1: median 383 k lookups/s (min-max 344-439)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  765280/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     db->mutex (RECURSIVE)            enters/lookup  4.000 ( 1530560/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  765280/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   a shared conn, WAL, N=8: median 255 k lookups/s (min-max 240-260)
# ->     share of lookups per thread: min 6.9%, max 22.1% (medians)
# ->     syscalls/lookup (median): fcntl 1.430 stat 0.000 fstat 0.715 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  1.430 (  361100/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     db->mutex (RECURSIVE)            enters/lookup  4.000 ( 1019496/run)  contended  8.2% (min-max 7.3-9.4%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  1.430 (  361100/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   b conn/thread, WAL, N=1: median 367 k lookups/s (min-max 334-399)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  733322/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  733322/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   b conn/thread, WAL, N=8: median 1761 k lookups/s (min-max 1642-1864)
# ->     share of lookups per thread: min 12.3%, max 12.6% (medians)
# ->     syscalls/lookup (median): fcntl 0.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 ( 3521786/run)  contended 17.2% (min-max 12.3-18.2%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 ( 3521786/run)  contended 32.0% (min-max 30.0-36.9%)
# ->   c b + MEMSTATUS=0, N=1: median 435 k lookups/s (min-max 367-451)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  869084/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  869084/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   c b + MEMSTATUS=0, N=8: median 1796 k lookups/s (min-max 1669-1893)
# ->     share of lookups per thread: min 12.3%, max 12.7% (medians)
# ->     syscalls/lookup (median): fcntl 0.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 ( 3592040/run)  contended 12.8% (min-max 11.8-16.2%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 ( 3592040/run)  contended 34.3% (min-max 29.6-35.7%)
# ->   d conn/thread, DELETE, N=1: median 128 k lookups/s (min-max 109-135)
# ->     syscalls/lookup (median): fcntl 4.000 stat 2.000 fstat 1.000 pread 1.000
# ->     unixInodeInfo.pLockMutex (FAST)  enters/lookup  2.000 (  255836/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   d conn/thread, DELETE, N=8: median 662 k lookups/s (min-max 649-701)
# ->     share of lookups per thread: min 12.4%, max 12.6% (medians)
# ->     syscalls/lookup (median): fcntl 0.000 stat 2.000 fstat 1.000 pread 1.000
# ->     unixInodeInfo.pLockMutex (FAST)  enters/lookup  2.000 ( 1323410/run)  contended  8.2% (min-max 8.1-8.2%)
# ->   e b + prepare/lookup, N=1: median 183 k lookups/s (min-max 159-210)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_MEM (mem0.mutex)          enters/lookup  0.000 (       1/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  366746/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  366746/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   e b + prepare/lookup, N=8: median 1235 k lookups/s (min-max 1211-1272)
# ->     share of lookups per thread: min 12.2%, max 12.7% (medians)
# ->     syscalls/lookup (median): fcntl 0.010 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_MEM (mem0.mutex)          enters/lookup  0.000 (       8/run)  contended 75.0% (min-max 75.0-87.5%)
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 ( 2470212/run)  contended  8.4% (min-max 7.3-11.2%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 ( 2470212/run)  contended 17.0% (min-max 14.5-17.5%)
# ->   f e + no lookaside, N=1: median 165 k lookups/s (min-max 132-175)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_MEM (mem0.mutex)          enters/lookup 40.000 ( 6611081/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  330554/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  330554/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   f e + no lookaside, N=8: median 98 k lookups/s (min-max 93-103)
# ->     share of lookups per thread: min 12.2%, max 12.7% (medians)
# ->     syscalls/lookup (median): fcntl 0.859 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_MEM (mem0.mutex)          enters/lookup 40.000 ( 3916728/run)  contended 41.7% (min-max 39.5-44.8%)
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  195836/run)  contended  0.6% (min-max 0.4-0.7%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  195836/run)  contended  4.9% (min-max 4.6-5.1%)
# ->   g f + MEMSTATUS=0, N=1: median 175 k lookups/s (min-max 165-183)
# ->     syscalls/lookup (median): fcntl 2.000 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 (  350536/run)  contended  0.0% (min-max 0.0-0.0%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 (  350536/run)  contended  0.0% (min-max 0.0-0.0%)
# ->   g f + MEMSTATUS=0, N=8: median 1175 k lookups/s (min-max 1127-1194)
# ->     share of lookups per thread: min 12.2%, max 12.7% (medians)
# ->     syscalls/lookup (median): fcntl 0.016 stat 0.000 fstat 1.000 pread 0.000
# ->     STATIC_VFS1 (unixBigLock)        enters/lookup  2.000 ( 2349796/run)  contended  7.9% (min-max 7.1-8.7%)
# ->     unixShmNode.pShmMutex (FAST)     enters/lookup  2.000 ( 2349796/run)  contended 15.0% (min-max 14.1-16.6%)
# -> lookups without a row: 0 of 131994089
# -> 10.90 8.63 6.41
cat > ratio.awk <<'EOF'
# median k lookups/s of each (configuration, N) from the throughput table
/ N=[1248]  median / {
  n = $0; sub(/.*N=/, "", n); n = substr(n, 1, 1)
  m = $0; sub(/.*median +/, "", m); sub(/ .*/, "", m)
  med[$1 n] = m
}
function r(x, y, what) { printf "%-34s %.2g\n", what, med[x] / med[y] }
END {
  r("b8", "a8", "b/a at N=8")
  r("a8", "a1", "a N=8 / a N=1")
  r("b8", "b1", "b N=8 / b N=1")
  r("c8", "b8", "c/b at N=8")
  r("d1", "b1", "d/b at N=1")
  r("d8", "b8", "d/b at N=8")
  r("e8", "b8", "e/b at N=8")
  r("f8", "f1", "f N=8 / f N=1")
  r("g8", "f8", "g/f at N=8")
}
EOF
LC_ALL=C awk -f ratio.awk lookup.out
# -> b/a at N=8                         7.4
# -> a N=8 / a N=1                      0.8
# -> b N=8 / b N=1                      5.4
# -> c/b at N=8                         0.97
# -> d/b at N=1                         0.34
# -> d/b at N=8                         0.35
# -> e/b at N=8                         0.63
# -> f N=8 / f N=1                      0.61
# -> g/f at N=8                         12
```

</details>

Tỉ số cuối Output tính từ trung vị, giữ 2 chữ số có nghĩa, vì min-max rộng tới khoảng một nửa trung vị ở vài ô, như 244-381 quanh 263 ở (a) N = 2. Mọi lần tra trúng page cache của connection: file 4016 KiB nhỏ hơn cache 16 MiB, và mỗi connection đọc cả bảng trước cửa sổ đo. Dòng `lookups without a row: 0 of 131994089` xác nhận mọi lần tra tìm thấy row. Tải trung bình tăng từ 6.89 lên 10.90 trong lúc đo, và lab không tách được phần dao động do tải.

- **Hai dòng `GETMUTEX`.** Trước `sqlite3_initialize()` đầu tiên, bộ mutex trong cấu hình còn rỗng ([`global.c` dòng 254](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L254)). Bộ mặc định chỉ được chép vào lúc khởi động ([`mutex.c` dòng 228-260](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex.c#L228-L260)). Vì vậy chương trình khởi động rồi tắt thư viện một lần trước khi lấy bộ gốc để bọc.
- **(a) không tăng theo N**: 329, 263, 270, 262 nghìn lần tra mỗi giây với N = 1, 2, 4, 8. Min-max ở N = 1 là 319-410, ở N = 8 là 241-284. Mỗi lần tra vào `db->mutex` đúng 4 lần, ở bind, step, đọc cột và reset ([`vdbeapi.c` dòng 1665](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L1665), [929](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L929), [1339](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L1339), [141](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L141)). Mọi lời gọi của 8 thread đi qua một mutex, nên tổng không tăng.
- **(a) ở N = 8 chia việc lệch.** Chỉ 8.2% số lần vào `db->mutex` là tranh chấp (min-max 7.3-9.4%), nhưng thread làm ít nhất chỉ được 6.9% số lần tra, thread nhiều nhất 22.1%. Suy luận, lab không đo thứ tự lấy mutex: mutex của glibc mà SQLite dùng ([`mutex_unix.c` dòng 279](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex_unix.c#L279)) không xếp hàng theo thứ tự đến. Thread vừa trả mutex gọi API kế tiếp ngay và thường lấy lại được trước khi thread đang chờ kịp chạy.
- **(a) ở N = 8 có 1.430 `fcntl` và 0.715 `fstat` mỗi lần tra**, ít hơn 2 và 1 ở N = 1. Khi một statement xong mà connection còn statement khác đang đọc, B-tree giữ transaction đọc thay vì kết thúc nó ([`btree.c` dòng 4348-4353](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L4348-L4353)). Tám statement trên một connection gối nhau, nên một transaction đọc phục vụ nhiều lần tra.
- **(b) tăng theo N**: 360, 808, 1640, 1945 nghìn lần tra mỗi giây, min-max ở N = 8 là 1847-1973. Tỉ số b/a ở N = 8 là 7.4. Connection `NOMUTEX` không có `db->mutex`, nên Output không có dòng đó. Mỗi lần tra vào hai mutex của cả process, mỗi mutex 2 lần. `pShmMutex` thuộc wal-index chung của mọi connection tới file trong process ([`os_unix.c` dòng 5011-5012](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5011-L5012)), và được lấy khi transaction đọc lấy rồi bỏ read lock slot 0 ([`wal.c` dòng 3142](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3142), [dòng 3512](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3512), [`os_unix.c` dòng 5382](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5382)). `unixBigLock` được lấy trong memory barrier của wal-index ([`os_unix.c` dòng 5484-5494](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5484-L5494)), hai lần mỗi transaction đọc ([`wal.c` dòng 2616](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2616), [dòng 3143](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3143)).
- **(b) chậm lại ở mỗi thread khi N = 8.** Mỗi thread giữ khoảng 400 nghìn lần tra mỗi giây tới N = 4 (404, 410), rồi còn 243 ở N = 8. Ở N = 8, 32.0% số lần vào `pShmMutex` (min-max 30.0-36.9%) và 17.2% số lần vào `unixBigLock` (12.3-18.2%) là tranh chấp, ở N = 1 là 0.0%. Tranh chấp trên hai mutex chung là một nguyên nhân đo được. Lab không tách phần do tải nền và do hai cụm E-core.
- **(b) có 2 `fcntl` mỗi lần tra ở N = 1 và 0 ở N = 8.** Unix VFS đếm trong process số connection giữ mỗi lock shared của wal-index. Nó chỉ gọi `fcntl` khi đếm đi từ 0 lên ([`os_unix.c` dòng 5421-5422](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5421-L5422)) và khi connection cuối bỏ lock ([dòng 5397-5408](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5397-L5408)). Ở N = 8, số đó làm tròn còn 0.000, tức bộ đếm hầu như không về 0: tám connection gối nhau nên gần như lúc nào cũng có connection khác đang giữ read lock slot 0. Ở (e) và (g), N = 8 có 0.010 và 0.016 `fcntl` mỗi lần tra. Suy luận, lab không đếm số lần bộ đếm về 0: ở hai cấu hình này, prepare chạy ngoài transaction đọc và chiếm gần nửa thời gian mỗi lần tra. Ở N = 1, (e) đạt 194 nghìn lần tra mỗi giây, so với 360 nghìn của (b). Vì vậy thỉnh thoảng cả tám connection cùng ở ngoài transaction đọc.
- **1 `fstat` mỗi lần tra ở mọi cấu hình WAL.** Pager hỏi kích thước file khi wal-index trả số page 0 ([`pager.c` dòng 3338-3347](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3338-L3347), [`wal.c` dòng 3678-3682](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3678-L3682)). Suy luận, lab không in trường đó: số page trong wal-index bằng 0 vì WAL chưa có frame nào.
- **(c) như (b)**: 1889 so với 1945 ở N = 8, tỉ số 0.97, hai khoảng min-max chồng nhau. Lượt đếm của (b) không có dòng `mem0.mutex`: không lần nào vào mutex của bộ cấp phát. `MEMSTATUS` chỉ thêm mutex đó quanh cấp phát và giải phóng trên heap ([`malloc.c` dòng 296-309](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L296-L309), [dòng 391-405](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L391-L405)). Tra bằng statement đã prepare không cấp phát gì: cursor dùng lại vùng nhớ của lần chạy trước ([`vdbe.c` dòng 298-310](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L298-L310)).
- **(e) prepare lại mỗi lần tra**: 1227 nghìn ở N = 8, bằng 0.63 lần (b). `mem0.mutex` vẫn chỉ được vào 1 lần mỗi lần chạy ở N = 1 và 8 lần ở N = 8: cấp phát của prepare, step và finalize đi vào lookaside của connection ([`malloc.c` dòng 643-690](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L643-L690)). Chương trình ở cuối mục cho thấy lần vào còn lại là cấp phát chuỗi affinity của index khoá chính, mỗi connection một lần. 75.0% của 8 lần đó tranh chấp (min-max 75.0-87.5%). Suy luận: 8 thread prepare lần đầu cùng lúc.
- **(f) tắt lookaside: 40 lần vào `mem0.mutex` mỗi lần tra.** Ở N = 8, 41.7% số lần vào là tranh chấp (min-max 39.5-44.8%), và thông lượng còn 100 nghìn (98-102), thấp hơn 164 nghìn (155-169) của N = 1. Tỉ số là 0.61. Mọi cấp phát của mọi connection đi qua một mutex tĩnh. `fcntl` lên 0.859 mỗi lần tra và tranh chấp ở `pShmMutex` giảm còn 4.9% (4.6-5.1%): suy luận, các thread chờ `mem0.mutex` nên transaction đọc ít gối nhau hơn.
- **(g) = (f) cộng `MEMSTATUS=0`**: không còn dòng `mem0.mutex`, vì cấp phát gọi thẳng hàm của hệ thống ([`malloc.c` dòng 300-306](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L300-L306)). N = 8 đạt 1156 nghìn, gấp 12 lần (f). `MEMSTATUS=0` chỉ có tác dụng khi đường chạy cấp phát trên heap. [compile.html mục 2](https://www.sqlite.org/compile.html#recommended_compile_time_options) khuyến nghị `SQLITE_DEFAULT_MEMSTATUS=0` vì nó *"helps the sqlite3_malloc() routines run much faster"*, và không nhắc tới mutex.
- **(d) `DELETE`: 0.34 lần (b) ở N = 1 và 0.35 lần ở N = 8.** Mỗi lần tra là một transaction đọc. Ở rollback journal, mỗi transaction đọc lấy SHARED, kiểm hot journal, rồi bỏ SHARED ([locking.md mục 5.2](locking/locking.md#52-kiểm-hot-journal-sau-mỗi-lần-lấy-shared)). Ở N = 1 đó là 4 `fcntl`, 2 `stat`, 1 `fstat`, 1 `pread`, so với 2 `fcntl` và 1 `fstat` ở WAL:
  - 4 `fcntl`: ba lời gọi lấy SHARED, qua byte PENDING ([`os_unix.c` dòng 1973-1980](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1973-L1980), [dòng 2002-2014](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2002-L2014)), và một lời gọi bỏ lock ([dòng 2240-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2240-L2250)).
  - 2 `stat`: kiểm có `-journal` không ([`pager.c` dòng 5196](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5196)) và có `-wal` không ([dòng 3392-3394](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3392-L3394)), bằng `stat()` ([`os_unix.c` dòng 6895-6898](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6895-L6898)).
  - 1 `pread`: đọc file change counter ở offset 24 để biết cache còn dùng được không ([`pager.c` dòng 5456](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5456)).
  - 1 `fstat`: kích thước file, như ở WAL ([`pager.c` dòng 3345-3347](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3345-L3347)).
- **(d) ở N = 8: `fcntl` về 0, `stat`, `fstat`, `pread` vẫn 2, 1, 1.** Connection xin SHARED khi inode đã ở SHARED chỉ tăng bộ đếm trong process ([`os_unix.c` dòng 1957-1965](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1957-L1965), [locking.md mục 4.2](locking/locking.md#42-trạng-thái-lock-dùng-chung-trong-process)). Kiểm hot journal, kiểm WAL và đọc change counter thì chạy ở mọi transaction đọc, nên tỉ số với (b) gần như không đổi theo N. `pLockMutex` được vào 2 lần mỗi lần tra, ở lấy và bỏ lock ([`os_unix.c` dòng 1941](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1941), [dòng 2140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2140)), với 8.2% tranh chấp ở N = 8 (min-max 8.1-8.2%).
- **Lượt đếm chậm hơn lượt không đếm** ở vài ô, như 1761 so với 1945 nghìn ở (b) N = 8, vì bộ bọc thêm một lời gọi qua con trỏ hàm ở mỗi lần vào mutex. Bảng thông lượng lấy từ lượt không bọc.
- **Ở N = 1, (a), (b), (c) không phân biệt được**: 329, 360, 373 nghìn với min-max chồng nhau (319-410, 330-410, 339-457). Bốn lần vào `db->mutex` không tranh chấp của (a) nhỏ hơn dao động của phép đo. Mỗi thread của (b) ở N = 2 (404 nghìn) nhanh hơn N = 1 (360 nghìn) cũng nằm trong dao động đó.

Chương trình dưới đây tìm lần vào `mem0.mutex` còn lại của (e). Nó mở lần lượt hai connection như (e), mỗi connection tra 1000 lần bằng prepare, bind, step, finalize. Chỉ trong cửa sổ tra, gdb in backtrace ở mỗi lần vào `mem0.mutex`, đếm số lần giải phóng trên heap và realloc, và đọc bộ đếm lookaside của connection. Chương trình build `-O0 -g` để gdb dừng được ở các hàm static, và chạy 3 lần trên E-core 16-19.

<details>
<summary>Code</summary>

```c
/* affinity.c: what enters mem0.mutex while configuration (e) of lookup.c
 * looks up keys (SQLite 3.53.4).
 *
 * Builds hashes(hash BLOB PRIMARY KEY, value_id INTEGER) WITHOUT ROWID with
 * 4096 32-byte keys in WAL. Then two connections, one after the other, are
 * opened and warmed like open_conn() of lookup.c (SQLITE_OPEN_NOMUTEX,
 * MEMSTATUS and lookaside left at their defaults). Each runs 1000 lookups
 * that prepare, bind, step and finalize their own statement between
 * window_begin() and window_end(), then closes. Only inside that window,
 * affinity.gdb prints a backtrace at every sqlite3_mutex_enter(mem0.mutex)
 * and counts heap frees, reallocs and lookaside hits and misses.
 *
 * Build and run (the grep drops gdb's thread and exit notices):
 *   gcc -O0 -g -Wall affinity.c sqlite3.c -lpthread -lm -o affinity
 *   taskset -c 16-19 gdb -q -batch -x affinity.gdb ./affinity 2>&1 |
 *     grep -v -e '^\[Thread debugging' -e '^Using host' -e '^\[Inferior'
 */
#include "sqlite3.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NKEYS 4096
#define LOOKUPS 1000
#define DB "affinity.db"

static unsigned char keys[NKEYS][32];

__attribute__((noinline)) void window_begin(sqlite3 *db, int conn) {}
__attribute__((noinline)) void window_end(sqlite3 *db, int conn) {}

static void make_db(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  uint64_t s = 42;
  unlink(DB);
  sqlite3_open(DB, &db);
  sqlite3_exec(db, "PRAGMA journal_mode=WAL; CREATE TABLE hashes(hash BLOB "
               "PRIMARY KEY, value_id INTEGER) WITHOUT ROWID; BEGIN",
               NULL, NULL, NULL);
  sqlite3_prepare_v2(db, "INSERT INTO hashes VALUES(?,?)", -1, &st, NULL);
  for (int i = 0; i < NKEYS; i++) {
    for (int j = 0; j < 32; j++)
      keys[i][j] = (unsigned char)((s = s * 6364136223846793005ULL + 1) >> 56);
    sqlite3_bind_blob(st, 1, keys[i], 32, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, i);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
  sqlite3_close(db);
}

int main(void) {
  make_db();
  for (int conn = 1; conn <= 2; conn++) {
    sqlite3 *db;
    sqlite3_stmt *st;
    long found = 0;
    sqlite3_open_v2(DB, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, NULL);
    sqlite3_exec(db, "PRAGMA cache_size=-16384; SELECT count(*) FROM hashes",
                 NULL, NULL, NULL);
    window_begin(db, conn);
    for (int i = 0; i < LOOKUPS; i++) {
      sqlite3_prepare_v2(db, "SELECT value_id FROM hashes WHERE hash=?", -1,
                         &st, NULL);
      sqlite3_bind_blob(st, 1, keys[i * 7 % NKEYS], 32, SQLITE_STATIC);
      found += sqlite3_step(st) == SQLITE_ROW;
      sqlite3_finalize(st);
    }
    window_end(db, conn);
    sqlite3_close(db);
    printf("conn %d: %ld of %d keys found\n", conn, found, LOOKUPS);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O0 -g -Wall affinity.c sqlite3.c -lpthread -lm -o affinity
cat > affinity.gdb <<'EOF'
set pagination off
set confirm off
set print thread-events off
set print inferior-events off
set print frame-arguments presence
set print address off
set filename-display basename
break sqlite3_mutex_enter if p == mem0.mutex
commands
  silent
  set $mem0 = $mem0 + 1
  bt
  continue
end
break computeIndexAffStr
commands
  silent
  printf "computeIndexAffStr: index %s, nColumn %d\n", pIdx->zName, pIdx->nColumn
  continue
end
break sqlite3_free if p != 0
commands
  silent
  set $frees = $frees + 1
  continue
end
break sqlite3Realloc
commands
  silent
  set $reallocs = $reallocs + 1
  continue
end
disable 1 2 3 4
break window_begin
commands
  silent
  set $mem0 = 0
  set $frees = 0
  set $reallocs = 0
  set $hit = db->lookaside.anStat[0]
  set $miss = db->lookaside.anStat[1] + db->lookaside.anStat[2]
  printf "window %d begin\n", conn
  enable 1 2 3 4
  continue
end
break window_end
commands
  silent
  disable 1 2 3 4
  printf "window %d end: mem0.mutex %d, sqlite3_free(heap) %d, sqlite3Realloc %d\n", conn, $mem0, $frees, $reallocs
  printf "  lookaside: %u hits, %u misses\n", db->lookaside.anStat[0] - $hit, db->lookaside.anStat[1] + db->lookaside.anStat[2] - $miss
  continue
end
run
EOF
for i in 1 2 3; do
  taskset -c 16-19 gdb -q -batch -x affinity.gdb ./affinity 2>&1 |
    grep -v -e '^\[Thread debugging' -e '^Using host' -e '^\[Inferior' > run$i.txt
done
cat run1.txt
# -> Breakpoint 1: file sqlite3.c, line 30319.
# -> Breakpoint 2: file sqlite3.c, line 138988.
# -> Breakpoint 3: file sqlite3.c, line 31869.
# -> Breakpoint 4: file sqlite3.c, line 31985.
# -> Breakpoint 5: file affinity.c, line 30.
# -> Breakpoint 6: file affinity.c, line 31.
# -> window 1 begin
# -> computeIndexAffStr: index sqlite_autoindex_hashes_1, nColumn 2
# -> #0  sqlite3_mutex_enter (...) at sqlite3.c:30319
# -> #1  sqlite3Malloc (...) at sqlite3.c:31778
# -> #2  sqlite3DbMallocRaw (...) at sqlite3.c:32116
# -> #3  computeIndexAffStr (...) at sqlite3.c:138989
# -> #4  sqlite3IndexAffinityStr (...) at sqlite3.c:139015
# -> #5  codeAllEqualityTerms (...) at sqlite3.c:164871
# -> #6  sqlite3WhereCodeOneLoopStart (...) at sqlite3.c:165923
# -> #7  sqlite3WhereBegin (...) at sqlite3.c:176322
# -> #8  sqlite3Select (...) at sqlite3.c:157294
# -> #9  yy_reduce (...) at sqlite3.c:183959
# -> #10 sqlite3Parser (...) at sqlite3.c:185453
# -> #11 sqlite3RunParser (...) at sqlite3.c:186795
# -> #12 sqlite3Prepare (...) at sqlite3.c:148692
# -> #13 sqlite3LockAndPrepare (...) at sqlite3.c:148767
# -> #14 sqlite3_prepare_v2 (...) at sqlite3.c:148856
# -> #15 main () at affinity.c:67
# -> window 1 end: mem0.mutex 1, sqlite3_free(heap) 0, sqlite3Realloc 0
# ->   lookaside: 20000 hits, 0 misses
# -> window 2 begin
# -> computeIndexAffStr: index sqlite_autoindex_hashes_1, nColumn 2
# -> #0  sqlite3_mutex_enter (...) at sqlite3.c:30319
# -> #1  sqlite3Malloc (...) at sqlite3.c:31778
# -> #2  sqlite3DbMallocRaw (...) at sqlite3.c:32116
# -> #3  computeIndexAffStr (...) at sqlite3.c:138989
# -> #4  sqlite3IndexAffinityStr (...) at sqlite3.c:139015
# -> #5  codeAllEqualityTerms (...) at sqlite3.c:164871
# -> #6  sqlite3WhereCodeOneLoopStart (...) at sqlite3.c:165923
# -> #7  sqlite3WhereBegin (...) at sqlite3.c:176322
# -> #8  sqlite3Select (...) at sqlite3.c:157294
# -> #9  yy_reduce (...) at sqlite3.c:183959
# -> #10 sqlite3Parser (...) at sqlite3.c:185453
# -> #11 sqlite3RunParser (...) at sqlite3.c:186795
# -> #12 sqlite3Prepare (...) at sqlite3.c:148692
# -> #13 sqlite3LockAndPrepare (...) at sqlite3.c:148767
# -> #14 sqlite3_prepare_v2 (...) at sqlite3.c:148856
# -> #15 main () at affinity.c:67
# -> window 2 end: mem0.mutex 1, sqlite3_free(heap) 0, sqlite3Realloc 0
# ->   lookaside: 20000 hits, 0 misses
# -> conn 1: 1000 of 1000 keys found
# -> conn 2: 1000 of 1000 keys found
md5sum run1.txt run2.txt run3.txt
# -> e304f4ed9c1dffd2235734001da60d17  run1.txt
# -> e304f4ed9c1dffd2235734001da60d17  run2.txt
# -> e304f4ed9c1dffd2235734001da60d17  run3.txt
```

</details>

- **Một lần vào mỗi cửa sổ, ở lần prepare đầu tiên.** `computeIndexAffStr()` cấp chuỗi affinity cho `sqlite_autoindex_hashes_1`, index khoá chính của bảng `WITHOUT ROWID`. Index này có `nColumn` 2, vì ở bảng `WITHOUT ROWID` index khoá chính được thêm mọi cột của bảng ([`build.c` dòng 2345-2348](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L2345-L2348)). Lời gọi đến từ phần sinh code: `codeAllEqualityTerms()` lấy chuỗi affinity của index để áp lên giá trị so với `hash` ([`wherecode.c` dòng 924](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wherecode.c#L924)).
- **Chuỗi đi thẳng heap.** `computeIndexAffStr()` cấp bằng `sqlite3DbMallocRaw(0, ...)` ([`insert.c` dòng 86](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c#L86)). Với `db` bằng 0, hàm bỏ qua lookaside và gọi `sqlite3Malloc()` ([`malloc.c` dòng 636-642](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L636-L642)), và `sqlite3Malloc()` vào `mem0.mutex` khi `MEMSTATUS` bật ([dòng 296-309](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L296-L309)). Chuỗi được giữ trong `Index`, nên các lần prepare sau dùng lại nó ([`insert.c` dòng 111-114](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c#L111-L114)).
- **Mỗi connection một lần.** Cửa sổ của connection 2 cũng có đúng 1 lần, cùng backtrace. Không có shared cache thì mỗi connection có schema riêng, nên có `Index` riêng ([`btree.c` dòng 11386-11396](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11386-L11396)). Điều này khớp với 1 lần ở N = 1 và 8 lần ở N = 8 của `lookup.c`.
- **Mọi cấp phát khác đi lookaside.** Mỗi cửa sổ có 20000 lần lấy được slot lookaside và 0 lần trượt, tức 20 cấp phát mỗi lần tra, cùng 0 lần `sqlite3_free()` trên heap và 0 lần realloc. Lấy và trả slot chỉ đổi danh sách slot rảnh của connection, không vào mutex nào ([`malloc.c` dòng 643-690](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L643-L690), [dòng 419-457](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L419-L457)). Suy luận: khi tắt lookaside như (f), 20 cấp phát và 20 lần giải phóng mỗi lần tra đều qua `mem0.mutex`, khớp với 40 lần vào mỗi lần tra trong Output của `lookup.c`.
- **md5 giống nhau ở 3 lần chạy.** Chương trình này build `-O0`, còn `lookup.c` build `-O2`. Bộ đếm của `lookup.c` đếm ở lớp mutex nên không phụ thuộc việc inline, và hai bên cho cùng 1 lần mỗi connection.

> Muốn tra song song thì mỗi thread một connection: ở lab này, 8 thread với connection riêng tra được 7.4 lần số lần tra của 8 thread dùng chung một connection. File ở `DELETE` tốn thêm lock, hai `stat` và một `pread` cho mỗi transaction đọc, nên chỉ đạt khoảng một phần ba WAL. Shared cache ([page_cache.md mục 7.2](../page_cache/page_cache.md#72-shared-cache-mode)) cho các connection chung một page cache, và mục 6.3 đo một hệ quả của nó.

## 6. Mức cô lập

[isolation.html](https://www.sqlite.org/isolation.html) viết: *"Transactions in SQLite are SERIALIZABLE."* Ngoại lệ duy nhất là hai connection chung shared cache khi bật `read_uncommitted`. SQLite đạt điều đó bằng cách cho các writer ghi lần lượt: *"SQLite implements serializable transactions by actually serializing the writes."* Hai journal mode cô lập reader theo hai cách. Ở rollback journal, *"before any changes are made to the database file on disk, all readers must be (temporarily) expelled"*. Ở WAL mode, *"Any write transactions that commit while the read transaction is active are still invisible to the read transaction"*. Cùng trang đó cũng viết rằng các thao tác trên cùng một connection không được cô lập với nhau. Mục này kiểm từng khẳng định trên của isolation.html bằng các anomaly của Berenson và cộng sự (1995).

### 6.1. Các anomaly kinh điển

Berenson và cộng sự định nghĩa mỗi anomaly bằng một lịch sử thao tác, và đặt tên ngắn cho nó: P1 dirty read, P2 non-repeatable read, P3 phantom, P4 lost update, A5B write skew. Ví dụ lost update, P4, là `r1[x]...w2[x]...w1[x]...c1`: T1 đọc x, T2 ghi x, rồi T1 ghi x theo giá trị đã đọc và commit. Chương trình dưới đây dựng các lịch sử đó giữa hai process A và B, mỗi process một connection tới `shop.db`. Process cha gửi từng câu SQL qua pipe và chờ trả lời rồi mới gửi câu sau, nên thứ tự cố định. Busy handler của mỗi connection chỉ đếm số lần được gọi và mức lock đang giữ, rồi trả 0. Mỗi bước thất bại vì vậy như với busy timeout 0, và `bh=1` nghĩa là nếu có busy timeout thì SQLite sẽ chờ ở bước đó. Mỗi kịch bản chạy ở `DELETE` rồi WAL, với file và process mới.

<details>
<summary>Code</summary>

```c
/* anomaly.c: the isolation anomalies of Berenson et al. (1995) between two
 * processes A and B on one SQLite 3.53.4 database, in journal_mode=DELETE
 * and journal_mode=WAL.
 *
 * Each process owns one connection and runs SQL sent by the parent over a
 * pipe; the parent waits for each reply, so the pipes fix the order of every
 * step. No busy timeout: each connection has a busy handler that counts its
 * calls, notes the lock level held at the call and returns 0 (give up), so a
 * step fails exactly as it would with busy timeout 0.
 * Per step the program prints the value read, the return code of
 * sqlite3_step(), sqlite3_extended_errcode(), sqlite3_txn_state() and, in
 * DELETE mode, the lock level of the database file (SQLITE_FCNTL_LOCKSTATE).
 * Every scenario starts from a fresh shop.db in fresh processes.
 *
 * Build, run 5 times and compare the outputs:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall anomaly.c sqlite3.o -lpthread -lm -o anomaly
 *   for i in 1 2 3 4 5; do ./anomaly > anomaly-$i.txt; done; md5sum anomaly-*.txt
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

#define DB "shop.db"

enum { OP_SQL, OP_SPILL, OP_QUIT };

struct cmd {
  int op, has_arg;
  long long arg;
  char sql[256];
};

struct reply {
  int rc, ext, txn, lock, bh, bh_lock, has_val;
  char val[64];
};

struct peer {
  const char *name;
  pid_t pid;
  int cmd_w, rep_r;
};

static int wal_mode;
static int bh_calls, bh_lock;

/* Busy handler that never waits: it records the call and the lock level the
 * connection held at that moment, then returns 0 so the statement fails. */
static int count_busy(void *db, int n) {
  bh_calls++;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &bh_lock);
  return 0;
}

static void xwrite(int fd, const void *buf, size_t n) {
  if (write(fd, buf, n) != (ssize_t)n) _exit(2);
}

static void xread(int fd, void *buf, size_t n) {
  if (read(fd, buf, n) != (ssize_t)n) _exit(2);
}

static void serve(int cmd_r, int rep_w) {
  sqlite3 *db;
  struct cmd c;
  sqlite3_open_v2(DB, &db, SQLITE_OPEN_READWRITE, 0);
  sqlite3_busy_handler(db, count_busy, db);
  sqlite3_exec(db, "SELECT count(*) FROM sqlite_schema", 0, 0, 0);
  while (read(cmd_r, &c, sizeof c) == sizeof c) {
    struct reply r;
    memset(&r, 0, sizeof r);
    bh_calls = 0;
    if (c.op == OP_QUIT) {
      xwrite(rep_w, &r, sizeof r);
      break;
    }
    if (c.op == OP_SPILL) {
      int cur, high;
      sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &high, 0);
      r.has_val = 1;
      snprintf(r.val, sizeof r.val, "%d", cur);
    } else {
      sqlite3_stmt *st;
      r.rc = sqlite3_prepare_v2(db, c.sql, -1, &st, 0);
      if (r.rc == SQLITE_OK) {
        if (c.has_arg) sqlite3_bind_int64(st, 1, c.arg);
        while ((r.rc = sqlite3_step(st)) == SQLITE_ROW) {
          if (!r.has_val) {
            r.has_val = 1;
            snprintf(r.val, sizeof r.val, "%s",
                     (const char *)sqlite3_column_text(st, 0));
          }
        }
        r.ext = sqlite3_extended_errcode(db);
        sqlite3_finalize(st);
      } else {
        r.ext = sqlite3_extended_errcode(db);
      }
    }
    r.txn = sqlite3_txn_state(db, "main");
    sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &r.lock);
    r.bh = bh_calls;
    r.bh_lock = bh_lock;
    xwrite(rep_w, &r, sizeof r);
  }
  sqlite3_close(db);
  _exit(0);
}

static void start(struct peer *p, const char *name) {
  int c[2], r[2];
  if (pipe(c) || pipe(r)) exit(1);
  p->name = name;
  p->pid = fork();
  if (p->pid == 0) {
    close(c[1]);
    close(r[0]);
    serve(c[0], r[1]);
  }
  close(c[0]);
  close(r[1]);
  p->cmd_w = c[1];
  p->rep_r = r[0];
}

static struct reply ask(struct peer *p, int op, const char *sql, int has_arg,
                        long long arg) {
  struct cmd c;
  struct reply r;
  memset(&c, 0, sizeof c);
  c.op = op;
  c.has_arg = has_arg;
  c.arg = arg;
  if (sql) snprintf(c.sql, sizeof c.sql, "%s", sql);
  xwrite(p->cmd_w, &c, sizeof c);
  xread(p->rep_r, &r, sizeof r);
  return r;
}

static void stop(struct peer *p) {
  ask(p, OP_QUIT, 0, 0, 0);
  waitpid(p->pid, 0, 0);
  close(p->cmd_w);
  close(p->rep_r);
}

static const char *txn_name[] = {"NONE", "READ", "WRITE"};
static const char *lock_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                  "EXCLUSIVE"};

static void show(struct peer *p, const char *what, struct reply r) {
  printf("  %s %-53s -> %-4s rc=%-3d ext=%-3d txn=%-5s", p->name, what,
         r.has_val ? r.val : "-", r.rc, r.ext, txn_name[r.txn]);
  if (!wal_mode) printf(" lock=%-9s", lock_name[r.lock]);
  printf(" bh=%d", r.bh);
  if (r.bh && !wal_mode) printf(" (holding %s)", lock_name[r.bh_lock]);
  printf("\n");
}

static struct reply run_as(struct peer *p, const char *sql, const char *what) {
  struct reply r = ask(p, OP_SQL, sql, 0, 0);
  show(p, what, r);
  return r;
}

static struct reply run(struct peer *p, const char *sql) {
  return run_as(p, sql, sql);
}

static struct reply run_arg(struct peer *p, const char *sql, long long arg) {
  char what[128];
  struct reply r = ask(p, OP_SQL, sql, 1, arg);
  snprintf(what, sizeof what, "%s [?=%lld]", sql, arg);
  show(p, what, r);
  return r;
}

static long file_size(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static void show_files(void) {
  if (!wal_mode) {
    long db = file_size(DB);
    printf("  files: shop.db %ld bytes = %ld pages of 4096 bytes, "
           "shop.db-journal %s\n", db, db / 4096,
           file_size(DB "-journal") >= 0 ? "present" : "absent");
    return;
  }
  long wal = file_size(DB "-wal");
  unsigned int mx = 0;
  int fd = open(DB "-shm", O_RDONLY);
  if (pread(fd, &mx, sizeof mx, 16) != sizeof mx) /* WalIndexHdr.mxFrame */
    exit(1);
  close(fd);
  printf("  files: shop.db-wal %ld bytes = %ld frames of 24+4096 bytes, "
         "-shm header mxFrame=%u\n",
         wal, wal >= 32 ? (wal - 32) / (24 + 4096) : 0, mx);
}

static void setup(void) {
  sqlite3 *db;
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               wal_mode ? "PRAGMA journal_mode=WAL" : "PRAGMA journal_mode=DELETE",
               0, 0, 0);
  sqlite3_exec(db,
               "CREATE TABLE products(id INTEGER PRIMARY KEY, name TEXT,"
               " price INTEGER, stock INTEGER);"
               "INSERT INTO products(name, price, stock) VALUES"
               " ('espresso beans', 100, 10), ('milk frother', 250, 4),"
               " ('paper filters', 30, 50);"
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, status TEXT,"
               " amount INTEGER);"
               "INSERT INTO orders(status, amount) VALUES ('new', 120),"
               " ('paid', 250), ('new', 75), ('shipped', 300), ('new', 40);"
               "CREATE TABLE doctors(name TEXT PRIMARY KEY, on_call INTEGER);"
               "INSERT INTO doctors VALUES ('alice', 1), ('bob', 1);",
               0, 0, 0);
  sqlite3_close(db);
}

static void final_state(const char *label, const char *sql) {
  sqlite3 *db;
  sqlite3_stmt *st;
  sqlite3_open(DB, &db);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  sqlite3_step(st);
  printf("  final: %s = %s\n", label, (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  sqlite3_close(db);
}

static void dirty_read_by_spill(struct peer *a, struct peer *b) {
  printf("[1] dirty read through a page cache spill\n");
  run(b, "PRAGMA cache_size = 10");
  run(b, "BEGIN");
  run_as(b, "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
            " WHERE i < 2000) INSERT INTO products(name, price, stock)"
            " SELECT printf('catalog item %04d, imported from the spring"
            " list', i), 50, 5 FROM n",
         "INSERT 2000 products (WITH RECURSIVE ...)");
  printf("  B sqlite3_db_status(SQLITE_DBSTATUS_CACHE_SPILL) -> %s\n",
         ask(b, OP_SPILL, 0, 0, 0).val);
  run(b, "PRAGMA page_count");
  show_files();
  run(a, "SELECT count(*) FROM products");
  run(b, "ROLLBACK");
  show_files();
  run(a, "SELECT count(*) FROM products");
  final_state("count(*) FROM products", "SELECT count(*) FROM products");
}

static void non_repeatable_read(struct peer *a, struct peer *b) {
  const char *upd = "UPDATE products SET price = 120 WHERE id = 1";
  const char *sel = "SELECT price FROM products WHERE id = 1";
  printf("[2] non-repeatable read\n");
  run(a, "BEGIN");
  run(a, sel);
  struct reply r = run(b, upd);
  run(a, sel);
  run(a, "COMMIT");
  run(a, sel);
  if (r.rc != SQLITE_DONE) {
    run(b, upd);
    run(a, sel);
  }
  final_state("price of product 1", sel);
}

static void phantom(struct peer *a, struct peer *b) {
  const char *ins = "INSERT INTO orders(status, amount) VALUES ('new', 60)";
  const char *sel = "SELECT count(*) FROM orders WHERE status = 'new'";
  printf("[3] phantom\n");
  run(a, "BEGIN");
  run(a, sel);
  struct reply r = run(b, ins);
  run(a, sel);
  run(a, "COMMIT");
  run(a, sel);
  if (r.rc != SQLITE_DONE) {
    run(b, ins);
    run(a, sel);
  }
  final_state("new orders", sel);
}

static const char *sel_stock = "SELECT stock FROM products WHERE id = 1";
static const char *set_stock = "UPDATE products SET stock = ? WHERE id = 1";
static const char *dec_stock =
    "UPDATE products SET stock = stock - 1 WHERE id = 1";

static void sell_one(struct peer *p) {
  run(p, "BEGIN");
  struct reply r = run(p, sel_stock);
  run_arg(p, set_stock, atoll(r.val) - 1);
  run(p, "COMMIT");
}

static void lost_update(struct peer *a, struct peer *b) {
  printf("[4a] lost update: read and write as two autocommit statements\n");
  struct reply ra = run(a, sel_stock);
  struct reply rb = run(b, sel_stock);
  run_arg(a, set_stock, atoll(ra.val) - 1);
  run_arg(b, set_stock, atoll(rb.val) - 1);
  final_state("stock of product 1", sel_stock);
}

static void lost_update_txn(struct peer *a, struct peer *b) {
  printf("[4b] lost update: BEGIN (DEFERRED), read, write\n");
  run(a, "BEGIN");
  struct reply ra = run(a, sel_stock);
  run(b, "BEGIN");
  struct reply rb = run(b, sel_stock);
  run_arg(a, set_stock, atoll(ra.val) - 1);
  run_arg(b, set_stock, atoll(rb.val) - 1);
  run(a, "COMMIT");
  run_arg(b, set_stock, atoll(rb.val) - 1);
  run(b, "ROLLBACK");
  if (ask(a, OP_SQL, "SELECT 1", 0, 0).txn != SQLITE_TXN_NONE)
    run(a, "COMMIT");
  sell_one(b);
  final_state("stock of product 1", sel_stock);
}

static void lost_update_one_stmt(struct peer *a, struct peer *b) {
  printf("[4c] lost update: one UPDATE ... SET stock = stock - 1\n");
  run(a, "BEGIN");
  run(a, dec_stock);
  struct reply r = run(b, dec_stock);
  run(a, "COMMIT");
  if (r.rc != SQLITE_DONE) run(b, dec_stock);
  final_state("stock of product 1", sel_stock);
}

static const char *on_call = "SELECT count(*) FROM doctors WHERE on_call = 1";
static const char *doctors =
    "SELECT group_concat(name || '=' || on_call, ' ') FROM"
    " (SELECT * FROM doctors ORDER BY name)";

static void retry_bob(struct peer *b) {
  run(b, "BEGIN");
  struct reply r = run(b, on_call);
  if (atoi(r.val) >= 2)
    run(b, "UPDATE doctors SET on_call = 0 WHERE name = 'bob'");
  else
    printf("  B (only %s doctor on call: bob stays on call)\n", r.val);
  run(b, "COMMIT");
}

static void write_skew(struct peer *a, struct peer *b, int a_commits_first) {
  printf("[5%c] write skew: %s\n", a_commits_first ? 'b' : 'a',
         a_commits_first ? "A commits before B writes"
                         : "B writes before A commits");
  run(a, "BEGIN");
  run(a, on_call);
  run(b, "BEGIN");
  run(b, on_call);
  run(a, "UPDATE doctors SET on_call = 0 WHERE name = 'alice'");
  if (a_commits_first) run(a, "COMMIT");
  struct reply r = run(b, "UPDATE doctors SET on_call = 0 WHERE name = 'bob'");
  if (r.rc != SQLITE_DONE) run(b, "ROLLBACK");
  if (ask(a, OP_SQL, "SELECT 1", 0, 0).txn != SQLITE_TXN_NONE)
    run(a, "COMMIT");
  if (r.rc != SQLITE_DONE)
    retry_bob(b);
  else
    run(b, "COMMIT");
  final_state("doctors", doctors);
}

typedef void (*scenario)(struct peer *, struct peer *);

static void play(scenario fn, int arg) {
  struct peer a, b;
  setup();
  start(&a, "A");
  start(&b, "B");
  if (fn)
    fn(&a, &b);
  else
    write_skew(&a, &b, arg);
  stop(&a);
  stop(&b);
}

int main(void) {
  setvbuf(stdout, 0, _IOLBF, 0);
  printf("rc = sqlite3_step(), ext = sqlite3_extended_errcode(): 5 SQLITE_BUSY,"
         " 101 SQLITE_DONE, 517 SQLITE_BUSY_SNAPSHOT\n");
  printf("txn = sqlite3_txn_state(), lock = SQLITE_FCNTL_LOCKSTATE after the"
         " step, bh = busy handler calls\n");
  for (wal_mode = 0; wal_mode <= 1; wal_mode++) {
    printf("=== journal_mode=%s ===\n", wal_mode ? "WAL" : "DELETE");
    play(dirty_read_by_spill, 0);
    play(non_repeatable_read, 0);
    play(phantom, 0);
    play(lost_update, 0);
    play(lost_update_txn, 0);
    play(lost_update_one_stmt, 0);
    play(0, 0);
    play(0, 1);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall anomaly.c sqlite3.o -lpthread -lm -o anomaly
for i in 1 2 3 4 5; do ./anomaly > anomaly-$i.txt; done; md5sum anomaly-*.txt
# -> 36a9317db8fc64b8cd3568d90f5020a0  anomaly-1.txt
# -> 36a9317db8fc64b8cd3568d90f5020a0  anomaly-2.txt
# -> 36a9317db8fc64b8cd3568d90f5020a0  anomaly-3.txt
# -> 36a9317db8fc64b8cd3568d90f5020a0  anomaly-4.txt
# -> 36a9317db8fc64b8cd3568d90f5020a0  anomaly-5.txt
cat anomaly-1.txt
# -> rc = sqlite3_step(), ext = sqlite3_extended_errcode(): 5 SQLITE_BUSY, 101 SQLITE_DONE, 517 SQLITE_BUSY_SNAPSHOT
# -> txn = sqlite3_txn_state(), lock = SQLITE_FCNTL_LOCKSTATE after the step, bh = busy handler calls
# -> === journal_mode=DELETE ===
# -> [1] dirty read through a page cache spill
# ->   B PRAGMA cache_size = 10                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B INSERT 2000 products (WITH RECURSIVE ...)             -> -    rc=101 ext=101 txn=WRITE lock=EXCLUSIVE bh=0
# ->   B sqlite3_db_status(SQLITE_DBSTATUS_CACHE_SPILL) -> 23
# ->   B PRAGMA page_count                                     -> 35   rc=101 ext=101 txn=WRITE lock=EXCLUSIVE bh=0
# ->   files: shop.db 114688 bytes = 28 pages of 4096 bytes, shop.db-journal present
# ->   A SELECT count(*) FROM products                         -> -    rc=5   ext=5   txn=NONE  lock=NONE      bh=1 (holding NONE)
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   files: shop.db 20480 bytes = 5 pages of 4096 bytes, shop.db-journal absent
# ->   A SELECT count(*) FROM products                         -> 3    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: count(*) FROM products = 3
# -> [2] non-repeatable read
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 100  rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B UPDATE products SET price = 120 WHERE id = 1          -> -    rc=5   ext=5   txn=NONE  lock=NONE      bh=1 (holding PENDING)
# ->   A SELECT price FROM products WHERE id = 1               -> 100  rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 100  rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B UPDATE products SET price = 120 WHERE id = 1          -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 120  rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: price of product 1 = 120
# -> [3] phantom
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 3    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B INSERT INTO orders(status, amount) VALUES ('new', 60) -> -    rc=5   ext=5   txn=NONE  lock=NONE      bh=1 (holding PENDING)
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 3    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 3    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B INSERT INTO orders(status, amount) VALUES ('new', 60) -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 4    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: new orders = 4
# -> [4a] lost update: read and write as two autocommit statements
# ->   A SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: stock of product 1 = 9
# -> [4b] lost update: BEGIN (DEFERRED), read, write
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   A UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=WRITE lock=RESERVED  bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=5   ext=5   txn=READ  lock=SHARED    bh=0
# ->   A COMMIT                                                -> -    rc=5   ext=5   txn=WRITE lock=PENDING   bh=1 (holding PENDING)
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=5   ext=5   txn=READ  lock=SHARED    bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 9    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=8]      -> -    rc=101 ext=101 txn=WRITE lock=RESERVED  bh=0
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: stock of product 1 = 8
# -> [4c] lost update: one UPDATE ... SET stock = stock - 1
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=101 ext=101 txn=WRITE lock=RESERVED  bh=0
# ->   B UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=5   ext=5   txn=NONE  lock=NONE      bh=1 (holding NONE)
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: stock of product 1 = 8
# -> [5a] write skew: B writes before A commits
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   A UPDATE doctors SET on_call = 0 WHERE name = 'alice'   -> -    rc=101 ext=101 txn=WRITE lock=RESERVED  bh=0
# ->   B UPDATE doctors SET on_call = 0 WHERE name = 'bob'     -> -    rc=5   ext=5   txn=READ  lock=SHARED    bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 1    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B (only 1 doctor on call: bob stays on call)
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: doctors = alice=0 bob=1
# -> [5b] write skew: A commits before B writes
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   A UPDATE doctors SET on_call = 0 WHERE name = 'alice'   -> -    rc=101 ext=101 txn=WRITE lock=RESERVED  bh=0
# ->   A COMMIT                                                -> -    rc=5   ext=5   txn=WRITE lock=PENDING   bh=1 (holding PENDING)
# ->   B UPDATE doctors SET on_call = 0 WHERE name = 'bob'     -> -    rc=5   ext=5   txn=READ  lock=SHARED    bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 1    rc=101 ext=101 txn=READ  lock=SHARED    bh=0
# ->   B (only 1 doctor on call: bob stays on call)
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  lock=NONE      bh=0
# ->   final: doctors = alice=0 bob=1
# -> === journal_mode=WAL ===
# -> [1] dirty read through a page cache spill
# ->   B PRAGMA cache_size = 10                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B INSERT 2000 products (WITH RECURSIVE ...)             -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   B sqlite3_db_status(SQLITE_DBSTATUS_CACHE_SPILL) -> 23
# ->   B PRAGMA page_count                                     -> 35   rc=101 ext=101 txn=WRITE bh=0
# ->   files: shop.db-wal 94792 bytes = 23 frames of 24+4096 bytes, -shm header mxFrame=0
# ->   A SELECT count(*) FROM products                         -> 3    rc=101 ext=101 txn=NONE  bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   files: shop.db-wal 94792 bytes = 23 frames of 24+4096 bytes, -shm header mxFrame=0
# ->   A SELECT count(*) FROM products                         -> 3    rc=101 ext=101 txn=NONE  bh=0
# ->   final: count(*) FROM products = 3
# -> [2] non-repeatable read
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 100  rc=101 ext=101 txn=READ  bh=0
# ->   B UPDATE products SET price = 120 WHERE id = 1          -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 100  rc=101 ext=101 txn=READ  bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT price FROM products WHERE id = 1               -> 120  rc=101 ext=101 txn=NONE  bh=0
# ->   final: price of product 1 = 120
# -> [3] phantom
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 3    rc=101 ext=101 txn=READ  bh=0
# ->   B INSERT INTO orders(status, amount) VALUES ('new', 60) -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 3    rc=101 ext=101 txn=READ  bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT count(*) FROM orders WHERE status = 'new'      -> 4    rc=101 ext=101 txn=NONE  bh=0
# ->   final: new orders = 4
# -> [4a] lost update: read and write as two autocommit statements
# ->   A SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=NONE  bh=0
# ->   A UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   final: stock of product 1 = 9
# -> [4b] lost update: BEGIN (DEFERRED), read, write
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=READ  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 10   rc=101 ext=101 txn=READ  bh=0
# ->   A UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=5   ext=5   txn=READ  bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=9]      -> -    rc=5   ext=517 txn=READ  bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT stock FROM products WHERE id = 1               -> 9    rc=101 ext=101 txn=READ  bh=0
# ->   B UPDATE products SET stock = ? WHERE id = 1 [?=8]      -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   final: stock of product 1 = 8
# -> [4c] lost update: one UPDATE ... SET stock = stock - 1
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   B UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=5   ext=5   txn=NONE  bh=1
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B UPDATE products SET stock = stock - 1 WHERE id = 1    -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   final: stock of product 1 = 8
# -> [5a] write skew: B writes before A commits
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  bh=0
# ->   A UPDATE doctors SET on_call = 0 WHERE name = 'alice'   -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   B UPDATE doctors SET on_call = 0 WHERE name = 'bob'     -> -    rc=5   ext=5   txn=READ  bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 1    rc=101 ext=101 txn=READ  bh=0
# ->   B (only 1 doctor on call: bob stays on call)
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   final: doctors = alice=0 bob=1
# -> [5b] write skew: A commits before B writes
# ->   A BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   A SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 2    rc=101 ext=101 txn=READ  bh=0
# ->   A UPDATE doctors SET on_call = 0 WHERE name = 'alice'   -> -    rc=101 ext=101 txn=WRITE bh=0
# ->   A COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B UPDATE doctors SET on_call = 0 WHERE name = 'bob'     -> -    rc=5   ext=517 txn=READ  bh=0
# ->   B ROLLBACK                                              -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B BEGIN                                                 -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   B SELECT count(*) FROM doctors WHERE on_call = 1        -> 1    rc=101 ext=101 txn=READ  bh=0
# ->   B (only 1 doctor on call: bob stays on call)
# ->   B COMMIT                                                -> -    rc=101 ext=101 txn=NONE  bh=0
# ->   final: doctors = alice=0 bob=1
```

</details>

- **`bh` chỉ là 0 hay 1.** Handler trả 0 thì SQLite không gọi lại trong câu đó ([`main.c` dòng 1782-1791](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1782-L1791)). `bh=0` cùng `rc=5` nghĩa là SQLite trả `SQLITE_BUSY` ngay, có busy timeout cũng vậy.
- **[1] Dirty read qua spill, `DELETE`.** B chèn 2000 dòng với cache 10 page, nên page bẩn bị đẩy ra file 23 lần trước commit ([page_cache.md mục 5.3](../page_cache/page_cache.md#53-spill-ở-rollback-journal-và-wal)). Ở rollback journal, spill lấy EXCLUSIVE trước khi ghi ([`pager.c` dòng 4341](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341)): lock của B là `EXCLUSIVE` khi B chưa commit. `shop.db` lớn từ 5 lên 28 page, tức dữ liệu chưa commit đã nằm trong file. A không đọc được nó: `rc=5`, `bh=1 (holding NONE)`, vì A không lấy được SHARED. Sau `ROLLBACK`, file về 20480 byte ([`pager.c` dòng 2948-2955](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2948-L2955)) và A đếm 3. Suy luận: 23 page mới đúng bằng 23 lần spill, nên mỗi lần spill ghi một page mới; lab không in số page.
- **[1] Dirty read qua spill, WAL.** 23 lần spill thành 23 frame, `-wal` 94792 byte, nhưng `mxFrame` chung vẫn 0. Header chung trong `-shm` chỉ được ghi khi commit ([`wal.c` dòng 4247-4262](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4247-L4262)), và reader bỏ qua frame sau `mxFrame` của snapshot ([dòng 3570-3593](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3570-L3593)). A đếm 3 ngay, không chờ.
- **[2] non-repeatable read và [3] phantom, `DELETE`.** B lấy được RESERVED trong lúc A giữ SHARED, nhưng lúc commit B giữ PENDING và không lấy được EXCLUSIVE: `rc=5`, `bh=1 (holding PENDING)`. Câu của B chạy ở autocommit, nên commit lỗi thì cả transaction của nó bị rollback ([`vdbeaux.c` dòng 3421-3430](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3421-L3430)). A đọc 100 rồi 100, đếm 3 rồi 3. B chạy lại sau khi A commit thì được.
- **[2] và [3], WAL.** B commit ngay. A đọc lại trong transaction cũ vẫn thấy 100 và 3, vì snapshot không đổi. Câu đọc sau `COMMIT` mở snapshot mới và thấy 120 và 4.
- **[4a] đọc và ghi ở hai câu autocommit: còn 9 ở cả hai mode, mất một lần trừ.** Không câu nào lỗi. Đọc và ghi nằm ở hai transaction khác nhau, nên lịch sử không phải P4, và mức cô lập không áp dụng.
- **[4b] `BEGIN`, đọc, rồi `UPDATE ... SET stock = ?`, `DELETE`.** A ghi trước và giữ RESERVED. B ghi nhận `rc=5`, `bh=0`: B đang có transaction đọc, và SQLite chỉ gọi busy handler khi connection chưa có transaction nào ([`btree.c` dòng 3740-3741](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3740-L3741)). A commit nhận `rc=5`, `bh=1 (holding PENDING)`, và transaction của A vẫn mở ([`vdbe.c` dòng 4042-4047](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4042-L4047)). A chờ B bỏ SHARED, còn B chờ A bỏ RESERVED: đây là deadlock của [locking.md mục 7](locking/locking.md#7-deadlock). Chỉ khi B `ROLLBACK` thì A mới commit được. B chạy lại cả transaction, đọc 9, ghi 8.
- **[4b], WAL.** Lần ghi đầu của B nhận `rc=5 ext=5`, vì A giữ lock `WRITE` ([`wal.c` dòng 3721-3727](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3721-L3727)). A commit ngay. Lần ghi thứ hai của B lấy được lock nhưng nhận `ext=517`, `SQLITE_BUSY_SNAPSHOT`, vì snapshot của B không còn là bản mới nhất ([dòng 3730-3745](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3730-L3745)). B có transaction đọc nên giữ nguyên mã 517 ([`btree.c` dòng 3720-3725](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3720-L3725)).
- **[4c] một câu `UPDATE ... SET stock = stock - 1`: còn 8 ở cả hai mode.** B chưa có transaction, nên lần này busy handler được gọi (`bh=1`). Ở `DELETE`, B đã bỏ SHARED trước khi gọi handler ([`btree.c` dòng 3729-3732](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3729-L3732)), nên Output in `holding NONE`. B chạy lại sau khi A commit thì trừ được. Suy luận, lab không đo thời gian: với busy timeout khác 0, B sẽ tự chờ tới khi A commit.
- **[5] write skew: A cho alice nghỉ trực, B cho bob nghỉ trực.** Hai transaction ghi hai dòng khác nhau, sau khi cùng đếm được 2 người trực. Snapshot isolation của Berenson cho phép lịch sử này (Table 4, cột A5B). Ở SQLite, B bị từ chối ở cả bốn tổ hợp. Ở [5a], B ghi khi A chưa commit và nhận `rc=5`. Ở [5b], A commit trước: ở `DELETE`, A commit nhận `rc=5` vì B còn SHARED; ở WAL, B ghi nhận 517. B chạy lại, đếm được 1 người trực, và giữ bob. Trạng thái cuối là `alice=0 bob=1` ở cả bốn tổ hợp.
- **Một md5 cho 5 lần chạy**: mọi giá trị trong Output là tất định.

Bảng dưới gom kết quả.

<div align="center">

| Anomaly | `DELETE` | Cơ chế chặn | WAL | Cơ chế chặn |
|:---|:---|:---|:---|:---|
| P1 dirty read | A nhận `SQLITE_BUSY` | Spill lấy EXCLUSIVE, reader không lấy được SHARED | A đếm 3 | Header chung chỉ ghi khi commit |
| P2 non-repeatable read | Commit của B nhận `SQLITE_BUSY` | SHARED của reader chặn EXCLUSIVE | B commit, A vẫn đọc 100 | Snapshot |
| P3 phantom | Như P2 | Như P2 | B commit, A vẫn đếm 3 | Snapshot |
| P4, hai câu autocommit | Mất một lần trừ | Không chặn | Mất một lần trừ | Không chặn |
| P4, `BEGIN` rồi đọc, ghi | B nhận `SQLITE_BUSY`, phải chạy lại | Một RESERVED | B nhận 5 rồi 517, phải chạy lại | Một lock `WRITE`, snapshot phải mới nhất |
| P4, một câu `UPDATE` | B nhận `SQLITE_BUSY` với `bh=1`, có busy timeout thì chờ được (suy luận) | Đọc và ghi trong một câu | Như `DELETE` | Như `DELETE` |
| A5B write skew | B nhận `SQLITE_BUSY` | Như P4 | B nhận 5 hay 517 | Như P4 |

</div>

Phần sau là suy luận từ hai quy tắc của source mà các bullet trên đã link, lab không chứng minh cho mọi lịch sử. Mỗi lúc chỉ có một transaction ghi. Ở `DELETE`, commit cần EXCLUSIVE, nên mọi transaction đọc khác phải xong trước. Ở WAL, transaction chỉ lên ghi được khi snapshot của nó là bản mới nhất. Vì vậy SQLite kiểm xung đột trên cả database, không theo từng dòng: hai transaction cùng đọc rồi cùng ghi không thể cùng commit, dù chúng ghi hai dòng khác nhau.

> Lost update chỉ bị chặn khi đọc và ghi nằm trong cùng một transaction. Transaction đọc rồi ghi sẽ có lúc nhận `SQLITE_BUSY` hay `SQLITE_BUSY_SNAPSHOT` mà busy handler không giúp được. Khi đó phải `ROLLBACK` và chạy lại cả transaction. `BEGIN IMMEDIATE` lấy quyền ghi ngay từ đầu nên tránh được ca này ([locking.md mục 5.1](locking/locking.md#51-autocommit-và-ba-kiểu-begin)).

### 6.2. Câu lệnh chồng nhau trong một connection

Trong một connection, câu `SELECT` đang chạy dở có thấy dòng mà câu khác của cùng connection vừa chèn không? [isolation.html](https://www.sqlite.org/isolation.html) trả lời *"this behavior is undefined"*. Câu trả lời phụ thuộc phiên bản, schema, `ANALYZE` và query plan. Chương trình dưới đây dùng một connection. Nó bước qua kết quả của `SELECT id, amount FROM orders ORDER BY id`, bảng 5 dòng. Với mỗi dòng có `id` từ 1 tới 3, nó chèn một order mới bằng một câu `INSERT` khác trên cùng connection, trong lúc `SELECT` chưa xong. Sau đó làm lại với `ORDER BY amount`, cột không có index. Chương trình in query plan và bytecode của câu `SELECT`, và chạy ở cả hai journal mode.

<details>
<summary>Code</summary>

```c
/* cursor.c: no isolation inside one SQLite connection. While a SELECT on
 * orders is still being stepped, the same connection inserts a follow-up
 * order for every row with id <= 3. A rowid-order scan walks the live b-tree
 * and returns the new rows; ORDER BY amount (no index) fills a sorter before
 * the first row and does not. The program prints EXPLAIN QUERY PLAN and the
 * bytecode (address:opcode) of each SELECT. Runs in journal_mode=DELETE and
 * WAL.
 *
 * Build, run 5 times and compare the outputs:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall cursor.c sqlite3.o -lpthread -lm -o cursor
 *   for i in 1 2 3 4 5; do ./cursor > cursor-$i.txt; done; md5sum cursor-*.txt
 */
#include <stdio.h>
#include <unistd.h>
#include "sqlite3.h"

#define DB "shop.db"
#define MAX_ROWS 50

static sqlite3 *open_fresh(const char *mode) {
  sqlite3 *db;
  char sql[64];
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  sqlite3_open(DB, &db);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  sqlite3_exec(db, sql, 0, 0, 0);
  sqlite3_exec(db,
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, status TEXT,"
               " amount INTEGER);"
               "INSERT INTO orders(status, amount) VALUES ('new', 120),"
               " ('paid', 250), ('new', 75), ('shipped', 300), ('new', 40);",
               0, 0, 0);
  return db;
}

static void plan(sqlite3 *db, const char *query) {
  sqlite3_stmt *st;
  char sql[160];
  snprintf(sql, sizeof sql, "EXPLAIN QUERY PLAN %s", query);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  while (sqlite3_step(st) == SQLITE_ROW)
    printf("  plan: %s\n", (const char *)sqlite3_column_text(st, 3));
  sqlite3_finalize(st);
  snprintf(sql, sizeof sql, "EXPLAIN %s", query);
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  printf("  bytecode:");
  while (sqlite3_step(st) == SQLITE_ROW)
    printf(" %d:%s", sqlite3_column_int(st, 0),
           (const char *)sqlite3_column_text(st, 1));
  printf("\n");
  sqlite3_finalize(st);
}

static void walk(sqlite3 *db, const char *query) {
  sqlite3_stmt *sel, *ins;
  int rows = 0, added = 0, rc;
  printf("[%s]\n", query);
  plan(db, query);
  sqlite3_prepare_v2(db, query, -1, &sel, 0);
  sqlite3_prepare_v2(db,
                     "INSERT INTO orders(status, amount)"
                     " VALUES ('follow-up', ?)",
                     -1, &ins, 0);
  printf("  ids returned:");
  while (rows < MAX_ROWS && (rc = sqlite3_step(sel)) == SQLITE_ROW) {
    int id = sqlite3_column_int(sel, 0);
    rows++;
    printf(" %d", id);
    if (id <= 3) {
      sqlite3_bind_int(ins, 1, sqlite3_column_int(sel, 1));
      rc = sqlite3_step(ins);
      sqlite3_reset(ins);
      if (rc != SQLITE_DONE) printf(" (insert rc=%d)", rc);
      added++;
    }
  }
  printf("\n  rows returned=%d, orders inserted meanwhile=%d,"
         " sort operations=%d\n",
         rows, added, sqlite3_stmt_status(sel, SQLITE_STMTSTATUS_SORT, 0));
  sqlite3_finalize(sel);
  sqlite3_finalize(ins);
}

static void show_count(sqlite3 *db) {
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, "SELECT count(*), max(id) FROM orders", -1, &st, 0);
  sqlite3_step(st);
  printf("  after: count(*)=%d, max(id)=%d\n", sqlite3_column_int(st, 0),
         sqlite3_column_int(st, 1));
  sqlite3_finalize(st);
}

int main(void) {
  const char *modes[] = {"DELETE", "WAL"};
  const char *queries[] = {"SELECT id, amount FROM orders ORDER BY id",
                           "SELECT id, amount FROM orders ORDER BY amount"};
  for (int m = 0; m < 2; m++) {
    printf("=== journal_mode=%s ===\n", modes[m]);
    for (int q = 0; q < 2; q++) {
      sqlite3 *db = open_fresh(modes[m]);
      walk(db, queries[q]);
      show_count(db);
      sqlite3_close(db);
    }
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall cursor.c sqlite3.o -lpthread -lm -o cursor
for i in 1 2 3 4 5; do ./cursor > cursor-$i.txt; done; md5sum cursor-*.txt
# -> 90bb3274e6e144839173b87a586a911d  cursor-1.txt
# -> 90bb3274e6e144839173b87a586a911d  cursor-2.txt
# -> 90bb3274e6e144839173b87a586a911d  cursor-3.txt
# -> 90bb3274e6e144839173b87a586a911d  cursor-4.txt
# -> 90bb3274e6e144839173b87a586a911d  cursor-5.txt
cat cursor-1.txt
# -> === journal_mode=DELETE ===
# -> [SELECT id, amount FROM orders ORDER BY id]
# ->   plan: SCAN orders
# ->   bytecode: 0:Init 1:Noop 2:OpenRead 3:Rewind 4:Rowid 5:Column 6:ResultRow 7:Next 8:Halt 9:Transaction 10:Goto
# ->   ids returned: 1 2 3 4 5 6 7 8
# ->   rows returned=8, orders inserted meanwhile=3, sort operations=0
# ->   after: count(*)=8, max(id)=8
# -> [SELECT id, amount FROM orders ORDER BY amount]
# ->   plan: SCAN orders
# ->   plan: USE TEMP B-TREE FOR ORDER BY
# ->   bytecode: 0:Init 1:SorterOpen 2:OpenRead 3:Rewind 4:Rowid 5:Column 6:MakeRecord 7:SorterInsert 8:Next 9:OpenPseudo 10:SorterSort 11:SorterData 12:Column 13:Column 14:ResultRow 15:SorterNext 16:Halt 17:Transaction 18:Goto
# ->   ids returned: 5 3 1 2 4
# ->   rows returned=5, orders inserted meanwhile=3, sort operations=1
# ->   after: count(*)=8, max(id)=8
# -> === journal_mode=WAL ===
# -> [SELECT id, amount FROM orders ORDER BY id]
# ->   plan: SCAN orders
# ->   bytecode: 0:Init 1:Noop 2:OpenRead 3:Rewind 4:Rowid 5:Column 6:ResultRow 7:Next 8:Halt 9:Transaction 10:Goto
# ->   ids returned: 1 2 3 4 5 6 7 8
# ->   rows returned=8, orders inserted meanwhile=3, sort operations=0
# ->   after: count(*)=8, max(id)=8
# -> [SELECT id, amount FROM orders ORDER BY amount]
# ->   plan: SCAN orders
# ->   plan: USE TEMP B-TREE FOR ORDER BY
# ->   bytecode: 0:Init 1:SorterOpen 2:OpenRead 3:Rewind 4:Rowid 5:Column 6:MakeRecord 7:SorterInsert 8:Next 9:OpenPseudo 10:SorterSort 11:SorterData 12:Column 13:Column 14:ResultRow 15:SorterNext 16:Halt 17:Transaction 18:Goto
# ->   ids returned: 5 3 1 2 4
# ->   rows returned=5, orders inserted meanwhile=3, sort operations=1
# ->   after: count(*)=8, max(id)=8
```

</details>

- **`ORDER BY id`: 8 dòng, gồm 3 dòng vừa chèn.** Bảng là B-tree theo rowid, nên thứ tự quét đã đúng thứ tự `ORDER BY`. SQLite đổi lệnh mở sorter thành `Noop` ([`select.c` dòng 8307-8322](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/select.c#L8307-L8322)), là `1:Noop` trong bytecode. Vòng `3:Rewind` tới `7:Next` đọc thẳng B-tree đang bị sửa. Trước khi chèn, B-tree lưu vị trí của các cursor khác theo khoá ([`btree.c` dòng 9438-9441](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9438-L9441)). Lần `Next` sau, cursor tìm lại khoá đó rồi đi tiếp sang rowid lớn hơn ([`btree.c` dòng 6330-6345](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6330-L6345)), gồm cả id 6, 7, 8 vừa chèn.
- **`ORDER BY amount`: 5 dòng.** Plan có thêm `USE TEMP B-TREE FOR ORDER BY`. Vòng `3:Rewind` tới `8:Next` đưa mọi dòng vào sorter (`7:SorterInsert`) trước dòng kết quả đầu tiên (`14:ResultRow`). Mọi câu `INSERT` chạy sau khi sorter đã đầy, nên `SELECT` trả đúng 5 dòng theo `amount`, id `5 3 1 2 4`. `sort operations=1` là bộ đếm tăng ở `OP_SorterSort` ([`vdbe.c` dòng 6347-6353](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L6347-L6353)).
- **`after: count(*)=8, max(id)=8` ở cả bốn lần**: mọi dòng đều đã vào bảng. Chỉ khác ở chỗ `SELECT` có thấy chúng hay không.
- **Hai journal mode cho cùng Output.** Hai câu lệnh dùng chung một B-tree và một page cache. Journal mode chỉ quyết định page đi xuống đĩa thế nào và connection khác thấy gì.
- **Một md5 cho 5 lần chạy.** Lab chỉ cho thấy hai query plan của bản 3.53.4 trên bảng 5 dòng, không suy ra được quy tắc chung.

> Đừng sửa bảng trong lúc đang bước qua một `SELECT` trên chính bảng đó cùng connection. Đọc hết kết quả trước, hay ghi vào bảng tạm, rồi mới sửa.

### 6.3. read_uncommitted và shared cache

[pragma.html](https://www.sqlite.org/pragma.html#pragma_read_uncommitted) viết rằng với `read_uncommitted`, *"SERIALIZABLE will still be used except between connections that share a common page and schema cache"*. Chương trình dưới đây chạy trong một process. B mở `shop.db` với `cache=shared` và chèn một order chưa commit. A đọc bảng `orders` qua một connection cũng `cache=shared`, rồi qua một connection có cache riêng. Mỗi connection đọc với `read_uncommitted` bằng 1 rồi bằng 0. Không có busy handler.

<details>
<summary>Code</summary>

```c
/* uncommitted.c: PRAGMA read_uncommitted only matters between connections
 * that share one page cache. In one process, B opens shop.db with
 * cache=shared and inserts a 'draft' order without committing. A reads the
 * orders table through a second shared-cache connection and through a
 * connection with its own cache, each with read_uncommitted=1 and =0.
 * Runs in journal_mode=DELETE and WAL. No busy handler (busy timeout 0).
 *
 * Build, run 5 times and compare the outputs:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall uncommitted.c sqlite3.o -lpthread -lm -o uncommitted
 *   for i in 1 2 3 4 5; do ./uncommitted > uncommitted-$i.txt; done
 *   md5sum uncommitted-*.txt
 */
#include <stdio.h>
#include <unistd.h>
#include "sqlite3.h"

#define DB "shop.db"

static void step(sqlite3 *db, const char *who, const char *sql) {
  sqlite3_stmt *st;
  char val[32] = "-";
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (rc == SQLITE_OK) {
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
      snprintf(val, sizeof val, "%s", (const char *)sqlite3_column_text(st, 0));
  }
  printf("  %-8s %-55s -> %-2s rc=%-3d ext=%d\n", who, sql, val, rc,
         sqlite3_extended_errcode(db));
  sqlite3_finalize(st);
}

static void setup(const char *mode) {
  sqlite3 *db;
  char sql[64];
  unlink(DB);
  unlink(DB "-journal");
  unlink(DB "-wal");
  unlink(DB "-shm");
  sqlite3_open(DB, &db);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  sqlite3_exec(db, sql, 0, 0, 0);
  sqlite3_exec(db,
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, status TEXT,"
               " amount INTEGER);"
               "INSERT INTO orders(status, amount) VALUES ('new', 120),"
               " ('paid', 250), ('new', 75), ('shipped', 300), ('new', 40);",
               0, 0, 0);
  sqlite3_close(db);
}

static sqlite3 *open_uri(const char *uri) {
  sqlite3 *db;
  sqlite3_open_v2(uri, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_URI, 0);
  return db;
}

static void read_both(sqlite3 *db, const char *who) {
  step(db, who, "PRAGMA read_uncommitted = 1");
  step(db, who, "SELECT count(*) FROM orders");
  step(db, who, "PRAGMA read_uncommitted = 0");
  step(db, who, "SELECT count(*) FROM orders");
}

int main(void) {
  const char *modes[] = {"DELETE", "WAL"};
  printf("rc = sqlite3_step(), ext = sqlite3_extended_errcode():"
         " 6 SQLITE_LOCKED, 101 SQLITE_DONE, 262 SQLITE_LOCKED_SHAREDCACHE\n");
  for (int m = 0; m < 2; m++) {
    printf("=== journal_mode=%s ===\n", modes[m]);
    setup(modes[m]);
    sqlite3 *b = open_uri("file:" DB "?cache=shared");
    sqlite3 *a_shared = open_uri("file:" DB "?cache=shared");
    sqlite3 *a_own = open_uri("file:" DB "?cache=private");
    step(b, "B shared", "BEGIN");
    step(b, "B shared",
         "INSERT INTO orders(status, amount) VALUES ('draft', 99)");
    step(b, "B shared", "SELECT count(*) FROM orders");
    read_both(a_shared, "A shared");
    read_both(a_own, "A own");
    step(b, "B shared", "ROLLBACK");
    step(a_shared, "A shared", "PRAGMA read_uncommitted = 1");
    step(a_shared, "A shared", "SELECT count(*) FROM orders");
    sqlite3_close(a_own);
    sqlite3_close(a_shared);
    sqlite3_close(b);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall uncommitted.c sqlite3.o -lpthread -lm -o uncommitted
for i in 1 2 3 4 5; do ./uncommitted > uncommitted-$i.txt; done
md5sum uncommitted-*.txt
# -> 3956560d3d315ce9e8ee184cbded1405  uncommitted-1.txt
# -> 3956560d3d315ce9e8ee184cbded1405  uncommitted-2.txt
# -> 3956560d3d315ce9e8ee184cbded1405  uncommitted-3.txt
# -> 3956560d3d315ce9e8ee184cbded1405  uncommitted-4.txt
# -> 3956560d3d315ce9e8ee184cbded1405  uncommitted-5.txt
cat uncommitted-1.txt
# -> rc = sqlite3_step(), ext = sqlite3_extended_errcode(): 6 SQLITE_LOCKED, 101 SQLITE_DONE, 262 SQLITE_LOCKED_SHAREDCACHE
# -> === journal_mode=DELETE ===
# ->   B shared BEGIN                                                   -> -  rc=101 ext=101
# ->   B shared INSERT INTO orders(status, amount) VALUES ('draft', 99) -> -  rc=101 ext=101
# ->   B shared SELECT count(*) FROM orders                             -> 6  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> 6  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 0                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> -  rc=6   ext=262
# ->   A own    PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A own    SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
# ->   A own    PRAGMA read_uncommitted = 0                             -> -  rc=101 ext=101
# ->   A own    SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
# ->   B shared ROLLBACK                                                -> -  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
# -> === journal_mode=WAL ===
# ->   B shared BEGIN                                                   -> -  rc=101 ext=101
# ->   B shared INSERT INTO orders(status, amount) VALUES ('draft', 99) -> -  rc=101 ext=101
# ->   B shared SELECT count(*) FROM orders                             -> 6  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> 6  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 0                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> -  rc=6   ext=262
# ->   A own    PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A own    SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
# ->   A own    PRAGMA read_uncommitted = 0                             -> -  rc=101 ext=101
# ->   A own    SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
# ->   B shared ROLLBACK                                                -> -  rc=101 ext=101
# ->   A shared PRAGMA read_uncommitted = 1                             -> -  rc=101 ext=101
# ->   A shared SELECT count(*) FROM orders                             -> 5  rc=101 ext=101
```

</details>

- **`A shared`, `read_uncommitted = 1`: đếm 6**, gồm dòng chưa commit. Hai connection chung shared cache dùng chung một B-tree và một page cache, nên page B vừa sửa chính là page A đọc. Chỉ table lock của shared cache ngăn A, và lock đọc được bỏ qua khi bật `read_uncommitted` ([`vdbe.c` dòng 8264-8267](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L8264-L8267)).
- **`A shared`, `read_uncommitted = 0`: `rc=6 ext=262`**, `SQLITE_LOCKED_SHAREDCACHE`. B giữ lock ghi trên bảng `orders` ([`btree.c` dòng 369-377](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L369-L377)). Mã chính là `SQLITE_LOCKED`, không phải `SQLITE_BUSY`: xung đột nằm trong một cache, không phải lock trên file.
- **`A own`: đếm 5 với cả hai giá trị.** Với cache riêng, SQLite không sinh opcode lock bảng nào ([`build.c` dòng 86-95](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L86-L95)), nên `read_uncommitted` không có chỗ tác động. A đọc qua pager riêng như mục 6.1.
- **Sau `ROLLBACK`, `A shared` đếm lại 5**: dòng A từng thấy chưa bao giờ được commit, đúng định nghĩa P1.
- **Hai journal mode cho cùng kết quả.** `A shared` đọc qua page cache chung với B, không qua file. `A own` chỉ thấy bản đã commit ở cả hai mode, như mục 6.1.

> `read_uncommitted` chỉ có tác dụng giữa các connection chung shared cache. Shared cache bị [sharedcache.html mục 1.1](https://www.sqlite.org/sharedcache.html#use_of_shared_cache_is_discouraged) khuyên không dùng, nên ở ứng dụng thông thường mọi transaction giữa các connection là SERIALIZABLE.

### 6.4. So sánh với snapshot isolation

WAL mode cho reader snapshot giống snapshot isolation (SI) của Berenson và cộng sự. Khác biệt nằm ở writer. SI dùng *"First-committer-wins"*: transaction chỉ bị huỷ khi một transaction khác đã commit ghi đúng dữ liệu nó cũng ghi. Vì vậy hai transaction ghi hai dòng khác nhau cùng commit được, và write skew xảy ra. SQLite cho mỗi lúc một writer, và writer phải có snapshot mới nhất, nên lab [5] bị chặn. Bảng dưới lấy hàng SI và hàng SERIALIZABLE từ Table 4 của Berenson và cộng sự, rồi thêm hàng SQLite theo lab ở mục 6.1.

<div align="center">

| Mức | P0 dirty write | P1 dirty read | P4 lost update | P2 non-repeatable read | P3 phantom | A5B write skew |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|
| SI (Berenson 1995) | Không | Không | Không | Không | Đôi khi | Có thể |
| ANSI SERIALIZABLE | Không | Không | Không | Không | Không | Không |
| SQLite, cả hai mode, lab mục 6.1 | Không | Không | Không | Không | Không | Không |

</div>

Ô "Đôi khi" dịch *"Sometimes Possible"* của Berenson: SI chặn phantom theo định nghĩa của ANSI, tức đọc lại một điều kiện trong cùng transaction vẫn thấy tập dòng cũ, nhưng không chặn mọi lịch sử P3. Ô "Có thể" dịch *"Possible"*: SI cho phép write skew.

Hàng SQLite là kết quả của các lịch sử đã chạy ở mục 6.1, trừ P0, không phải chứng minh cho mọi lịch sử. P0 không được đo riêng: mỗi lúc chỉ có một writer, nên hai transaction không thể cùng có thay đổi chưa commit trên một file. [isolation.html](https://www.sqlite.org/isolation.html) bảo đảm SERIALIZABLE giữa các connection, trừ hai connection chung shared cache khi bật `read_uncommitted`, và ở đó P1 xảy ra (mục 6.3). PostgreSQL 16 cài mức Repeatable Read bằng SI, và mức Serializable bằng *"Serializable Snapshot Isolation"*: SI cộng thêm bước phát hiện các lịch sử không tuần tự hoá được (serialization anomaly) và huỷ một transaction ([PostgreSQL 16, mục 13.2](https://www.postgresql.org/docs/16/transaction-iso.html)). SQLite không cần bước kiểm đó, nhưng trả giá bằng việc mỗi lúc chỉ một transaction ghi.

## 7. Ứng dụng trong MDD

**Bài toán.** Với diff scan, MetaDefender Drive dùng lại kết quả của lần scan trước cho file có cùng SHA-256, thay vì gửi file đi quét lại. Trong một lần scan, các thread scan ghi kết quả của từng file, còn các thread của mdproxy, process của MDD băm từng file và gửi file chưa có kết quả đi quét, tra kết quả cũ theo hash, cùng lúc. Cuối scan, kết quả mới phải được gộp vào database mà lần scan sau sẽ tra. Có ba yêu cầu. Tra không được chờ ghi. Reader phải thấy trọn bản cũ hay trọn bản mới, không bao giờ thấy bản gộp dở. Scan bị ngắt giữa chừng không được làm hỏng bản đã publish.

**Cách làm.** MDD tách hai file theo vai trò. Trong lúc scan, thread scan chỉ ghi `hash_cache/workflow.db3`, còn mdproxy chỉ đọc `hash_cache/<id>.db3`, database tra cứu chung của workflow có id `<id>`, bản đã publish. Không file nào vừa có reader vừa có writer, nên các ca chờ của mục 3 và 4 không xảy ra. Cuối scan, `AtomicMergeFromFile()` gộp hai file vào một file tạm, rồi `rename()` file tạm đè lên `<id>.db3`. Hình dưới vẽ hai file trong lúc scan, và ba bước chính của publish: chép, gộp, `rename()`. Mục 7.3 liệt kê đủ sáu bước, kể cả các bước dọn file.

<p align="center">
  <img src="images/publish.svg" alt="Trong lúc scan: các thread scan gọi InsertHash() trên một connection chung có mutex, ghi vào workflow.db3 ở journal_mode MEMORY và locking_mode EXCLUSIVE; các thread mdproxy gọi LookupFileHash(), mỗi thread một connection OPEN_READONLY tới id.db3 ở journal_mode DELETE, inode A. Lúc DoneScan: chép id.db3 sang id.db3.tmp, inode B, gộp workflow.db3 vào trong một transaction, rồi rename tmp đè lên id.db3; reader cũ vẫn đọc inode A, connection mới thấy inode B">
</p>

### 7.1. Ghi trong lúc scan

Mọi thread scan ghi qua một connection, mở ở [`database.cpp` dòng 3820](../storage/code/mdd/database.cpp#L3820). `InsertHash()` lấy mutex `_lockDatabaseTransaction` ([`database.h` dòng 238](../storage/code/mdd/database.h#L238)) trước khi đụng tới connection ([`database.cpp` dòng 3932](../storage/code/mdd/database.cpp#L3932)). Đây là mutex của ứng dụng mà mục 5.2 đòi hỏi, vì transaction là của connection chứ không của thread.

- **Một transaction cho tới 512 dòng.** `InsertBatch` giữ một transaction mở qua nhiều lời gọi ([`database.h` dòng 37-97](../storage/code/mdd/database.h#L37-L97)), và commit khi đủ 512 dòng ([`database.cpp` dòng 3788](../storage/code/mdd/database.cpp#L3788)). Mọi thread cùng ghi vào transaction chung đó.
- **Một savepoint cho mỗi lời gọi.** Ở mục 5.2, một `ROLLBACK` huỷ cả row của thread khác. `SavePoint` bọc mỗi lời gọi bằng `SAVEPOINT`, và lỗi chỉ `ROLLBACK TO` savepoint đó ([`database.h` dòng 107-140](../storage/code/mdd/database.h#L107-L140), dùng ở [`database.cpp` dòng 3940](../storage/code/mdd/database.cpp#L3940)). Mutex bảo đảm mọi câu từ `SAVEPOINT` tới `ROLLBACK TO` là của cùng một lời gọi, nên lỗi chỉ bỏ row của lời gọi đó.
- **`locking_mode=EXCLUSIVE`** ([`database.cpp` dòng 3847](../storage/code/mdd/database.cpp#L3847)): connection lấy lock file một lần và giữ tới khi đóng ([locking.md mục 5.4](locking/locking.md#54-locking_modeexclusive)). Connection khác không đọc được file này trong lúc scan, và comment ở [dòng 3934-3938](../storage/code/mdd/database.cpp#L3934-L3938) ghi rằng không ai cần đọc nó. `journal_mode=MEMORY` và `synchronous=OFF` ([dòng 3843-3844](../storage/code/mdd/database.cpp#L3843-L3844)) được giải thích ở [recovery.md mục 5.2](../recovery/recovery.md#52-journal-mode-cho-hash-cache-theo-từng-scan).

Suy luận từ mục 2, MDD không đo: chia mỗi thread scan một connection ghi cũng không làm ghi nhanh hơn. File chỉ cho một writer tại một thời điểm, nên các thread vẫn ghi lần lượt, chỉ là chờ lock file thay vì chờ mutex.

### 7.2. Tra trong lúc scan

Mỗi thread mdproxy mở một connection `OPEN_READONLY` riêng tới `<id>.db3` và prepare câu tra một lần ([`client/infection/database.cpp` dòng 55-75](code/mdd/xplat/client/infection/database.cpp#L55-L75)). Mỗi lần tra chỉ reset, bind và step statement đó ([dòng 101-107](code/mdd/xplat/client/infection/database.cpp#L101-L107)). Đây là cách chia của cấu hình (b) ở mục 5.3: không có `db->mutex` chung, và không prepare lại.

File được publish ở `journal_mode=DELETE` (mục 7.3), nên mỗi lần tra là một transaction đọc ở rollback journal, như cấu hình (d) của mục 5.3. Transaction đọc lấy SHARED, và trong lúc scan không ai ghi `<id>.db3`: comment ở [dòng 38-40](code/mdd/xplat/client/infection/database.cpp#L38-L40) ghi rằng writer chỉ publish lúc `DoneScan`. Suy luận từ code, MDD không đo: SHARED của reader không xung đột với lock nào, nên lần tra không gọi busy handler.

### 7.3. Publish bằng rename()

`AtomicMergeFromFile()` publish theo sáu bước ([`database.cpp` dòng 4327-4507](../storage/code/mdd/database.cpp#L4327-L4507)):

1. Xoá file tạm và file phụ của nó còn sót từ lần chạy hỏng trước ([dòng 4342-4344](../storage/code/mdd/database.cpp#L4342-L4344)).
2. Chép `<id>.db3` sang `<id>.db3.tmp` ([dòng 4349-4357](../storage/code/mdd/database.cpp#L4349-L4357)).
3. Mở file tạm, đặt `journal_mode=DELETE` và `synchronous=NORMAL` ([dòng 4361-4366](../storage/code/mdd/database.cpp#L4361-L4366)).
4. Mở `workflow.db3` bằng `OPEN_READONLY` ([dòng 4403](../storage/code/mdd/database.cpp#L4403)), rồi gộp mọi row vào file tạm trong một transaction ([dòng 4410](../storage/code/mdd/database.cpp#L4410), commit ở [dòng 4476](../storage/code/mdd/database.cpp#L4476)). Khi trùng hash, row có timestamp mới hơn thắng ([dòng 4415-4419](../storage/code/mdd/database.cpp#L4415-L4419)).
5. `rename(tmp, <id>.db3)` ([dòng 4488](../storage/code/mdd/database.cpp#L4488)).
6. Xoá `-wal`, `-shm`, `-journal` của tên đích, nếu có ([dòng 4499-4501](../storage/code/mdd/database.cpp#L4499-L4501)).

Hai chương trình dưới đây kiểm cách publish đó. Chương trình đầu tạo `lookup.db3` ở `DELETE` với 1000 hash. Reader R, process chính, mở và giữ connection. Publisher P, process con, chép file sang `lookup.db3.tmp`, chèn 500 hash vào bản chép trong một transaction, rồi `rename()` đè lên `lookup.db3`. Lúc transaction của P còn mở, R đọc trong transaction của mình, và chương trình in `/proc/locks` của hai inode. Sau `rename()`, chương trình in những gì R thấy, inode sau file descriptor của R, kết quả một `INSERT` trên R, rồi những gì một connection mới R2 thấy.

<details>
<summary>Code</summary>

```c
/* publish.c: publish a new lookup database by copy + rename() while a reader
 * keeps a connection open on the old file (SQLite 3.53.4, journal_mode=DELETE).
 *
 * lookup.db3 holds 1000 hashes. Reader R (this process) opens it and keeps the
 * connection. Publisher P (a child process) copies lookup.db3 to
 * lookup.db3.tmp, opens the copy with journal_mode=DELETE, inserts 500 hashes
 * in one transaction, closes it and rename()s the copy over lookup.db3.
 * While P's transaction is open, R reads inside its own transaction and the
 * program prints /proc/locks for the two inodes (PIDs replaced by role names).
 * After the rename the program prints what R still sees, the inode behind R's
 * file descriptor (from SQLITE_FCNTL_FILE_POINTER) and behind the name, what an
 * INSERT on R returns, what a new connection R2 sees, and what R sees after
 * close and reopen. sqlite3_log() messages are printed with the directory
 * part of file names removed. Pipes order the steps between the processes.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -Wall publish.c -lpthread -lm -o publish && ./publish
 */
#include "sqlite3.c"
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DB "lookup.db3"
#define TMP "lookup.db3.tmp"
#define P_BYTE 0x40000000UL /* PENDING_BYTE */

static char cwd[512];
static pid_t pid_r, pid_p;
static unsigned long ino_old, ino_tmp;

static void log_cb(void *arg, int code, const char *msg) {
  char out[512];
  const char *s = msg;
  size_t n = strlen(cwd), k = 0;
  while (*s && k + 1 < sizeof(out)) {
    if (strncmp(s, cwd, n) == 0 && s[n] == '/') {
      s += n + 1;
      continue;
    }
    out[k++] = *s++;
  }
  out[k] = 0;
  printf("   sqlite3_log(%d): %s\n", code, out);
  fflush(stdout);
}

static void make_hash(int i, unsigned char out[32]) {
  uint64_t x = (uint64_t)i * 0x9E3779B97F4A7C15ULL;
  for (int k = 0; k < 4; k++) {
    uint64_t z = (x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    memcpy(out + 8 * k, &z, 8);
  }
}

static void must(sqlite3 *db, int rc, const char *what) {
  if (rc != SQLITE_OK && rc != SQLITE_DONE && rc != SQLITE_ROW) {
    printf("%s: rc=%d %s\n", what, rc, sqlite3_errmsg(db));
    exit(1);
  }
}

static void exec(sqlite3 *db, const char *sql) {
  must(db, sqlite3_exec(db, sql, 0, 0, 0), sql);
}

static void insert_range(sqlite3 *db, int first, int n) {
  sqlite3_stmt *st;
  unsigned char h[32];
  must(db, sqlite3_prepare_v2(db, "INSERT INTO hashes VALUES(?1, ?2)", -1, &st, 0),
       "prepare insert");
  for (int i = first; i < first + n; i++) {
    make_hash(i, h);
    sqlite3_bind_blob(st, 1, h, 32, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, i % 7);
    must(db, sqlite3_step(st), "insert");
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
}

static int count(sqlite3 *db) {
  sqlite3_stmt *st;
  must(db, sqlite3_prepare_v2(db, "SELECT count(*) FROM hashes", -1, &st, 0),
       "prepare count");
  must(db, sqlite3_step(st), "count");
  int n = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return n;
}

static const char *pragma_text(sqlite3 *db, const char *sql) {
  static char buf[64];
  sqlite3_stmt *st;
  must(db, sqlite3_prepare_v2(db, sql, -1, &st, 0), sql);
  buf[0] = 0;
  if (sqlite3_step(st) == SQLITE_ROW)
    snprintf(buf, sizeof(buf), "%s", (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  return buf;
}

static unsigned long ino_of(const char *path) {
  struct stat sb;
  return stat(path, &sb) == 0 ? (unsigned long)sb.st_ino : 0;
}

static int db_fd(sqlite3 *db) {
  sqlite3_file *f = 0;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &f);
  return ((unixFile *)f)->h;
}

static const char *range_name(unsigned long a, unsigned long b) {
  static char buf[64];
  if (a == P_BYTE && b == P_BYTE) return "PENDING byte";
  if (a == P_BYTE + 1 && b == P_BYTE + 1) return "RESERVED byte";
  if (a == P_BYTE + 2 && b == P_BYTE + 511) return "SHARED range";
  snprintf(buf, sizeof(buf), "%lu-%lu", a, b);
  return buf;
}

/* /proc/locks lists locks in no fixed order; sort the printed lines. */
static int cmp_line(const void *x, const void *y) {
  return strcmp((const char *)x, (const char *)y);
}

static void print_locks(void) {
  FILE *f = fopen("/proc/locks", "r");
  char line[256], kind[16], mode[16], type[16], s_start[32], s_end[32];
  int pid;
  unsigned int maj, min;
  unsigned long ino;
  char out[16][160];
  int found = 0;
  while (fgets(line, sizeof(line), f) && found < 16) {
    if (sscanf(line, "%*d: %15s %15s %15s %d %x:%x:%lu %31s %31s", kind, mode,
               type, &pid, &maj, &min, &ino, s_start, s_end) != 9)
      continue;
    if (ino != ino_old && ino != ino_tmp) continue;
    const char *role = pid == pid_r ? "R" : pid == pid_p ? "P" : "?";
    const char *file = ino == ino_old ? "old lookup.db3" : "lookup.db3.tmp";
    snprintf(out[found++], sizeof(out[0]), "   %s %-5s %-13s on ino=%lu (%s)", role,
             type, range_name(strtoul(s_start, 0, 10), strtoul(s_end, 0, 10)), ino,
             file);
  }
  fclose(f);
  qsort(out, found, sizeof(out[0]), cmp_line);
  for (int i = 0; i < found; i++) printf("%s\n", out[i]);
  if (!found) printf("   (no locks)\n");
}

static void copy_file(const char *from, const char *to) {
  char buf[65536];
  int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  ssize_t n;
  while ((n = read(in, buf, sizeof(buf))) > 0)
    if (write(out, buf, n) != n) exit(1);
  fsync(out);
  close(in);
  close(out);
}

static void send_byte(int fd) {
  char c = 'x';
  if (write(fd, &c, 1) != 1) exit(1);
}

static void wait_byte(int fd) {
  char c;
  if (read(fd, &c, 1) != 1) exit(1);
}

static void publisher(int cmd_r, int ack_w) {
  sqlite3 *db;
  wait_byte(cmd_r);
  copy_file(DB, TMP);
  must(db, sqlite3_open(TMP, &db), "open tmp");
  printf("P: copied, opened " TMP ", journal_mode=%s\n",
         pragma_text(db, "PRAGMA journal_mode=DELETE"));
  exec(db, "BEGIN IMMEDIATE");
  insert_range(db, 1000, 500);
  printf("P: 500 hashes inserted, transaction still open\n");
  fflush(stdout);
  send_byte(ack_w);
  wait_byte(cmd_r);
  exec(db, "COMMIT");
  printf("P: COMMIT, %d hashes in " TMP "\n", count(db));
  sqlite3_close(db);
  printf("P: rename(\"" TMP "\", \"" DB "\") = %d\n", rename(TMP, DB));
  fflush(stdout);
  send_byte(ack_w);
  _exit(0);
}

int main(void) {
  sqlite3 *db, *r, *r2;
  int to_p[2], from_p[2];
  struct stat sb;

  if (!getcwd(cwd, sizeof(cwd))) return 1;
  sqlite3_config(SQLITE_CONFIG_LOG, log_cb, (void *)0);
  unlink(DB);
  unlink(TMP);
  unlink(DB "-journal");
  unlink(TMP "-journal");

  must(0, sqlite3_open(DB, &db), "open");
  exec(db, "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER) WITHOUT ROWID");
  exec(db, "BEGIN");
  insert_range(db, 0, 1000);
  exec(db, "COMMIT");
  printf("setup: " DB " journal_mode=%s, %d hashes\n",
         pragma_text(db, "PRAGMA journal_mode"), count(db));
  sqlite3_close(db);
  fflush(stdout);

  if (pipe(to_p) || pipe(from_p)) return 1;
  pid_r = getpid();
  pid_p = fork();
  if (pid_p == 0) {
    close(to_p[1]);
    close(from_p[0]);
    publisher(to_p[0], from_p[1]);
  }
  close(to_p[0]);
  close(from_p[1]);

  must(0, sqlite3_open(DB, &r), "open R");
  printf("R: opened " DB ", count=%d\n", count(r));
  ino_old = ino_of(DB);
  printf("R: fd inode ino=%lu, " DB " ino=%lu\n",
         (fstat(db_fd(r), &sb), (unsigned long)sb.st_ino), ino_old);
  fflush(stdout);

  send_byte(to_p[1]);
  wait_byte(from_p[0]);
  ino_tmp = ino_of(TMP);
  exec(r, "BEGIN");
  printf("R: BEGIN, count=%d while P writes " TMP " (ino=%lu)\n", count(r), ino_tmp);
  printf("R: /proc/locks for the two inodes:\n");
  print_locks();
  exec(r, "COMMIT");
  fflush(stdout);

  send_byte(to_p[1]);
  wait_byte(from_p[0]);
  waitpid(pid_p, 0, 0);

  exec(r, "BEGIN");
  printf("R: new read transaction on the old connection, count=%d\n", count(r));
  exec(r, "COMMIT");
  fstat(db_fd(r), &sb);
  printf("R: fd inode ino=%lu nlink=%lu; " DB " now ino=%lu (old ino=%lu, tmp ino=%lu)\n",
         (unsigned long)sb.st_ino, (unsigned long)sb.st_nlink, ino_of(DB), ino_old,
         ino_tmp);
  printf("R: fd inode is old inode: %s; name points to tmp inode: %s\n",
         sb.st_ino == ino_old ? "yes" : "no", ino_of(DB) == ino_tmp ? "yes" : "no");
  int moved = -1;
  sqlite3_file_control(r, "main", SQLITE_FCNTL_HAS_MOVED, &moved);
  printf("R: SQLITE_FCNTL_HAS_MOVED=%d\n", moved);
  fflush(stdout);

  unsigned char h[32];
  sqlite3_stmt *st;
  make_hash(5000, h);
  must(r, sqlite3_prepare_v2(r, "INSERT INTO hashes VALUES(?1, 1)", -1, &st, 0),
       "prepare R insert");
  sqlite3_bind_blob(st, 1, h, 32, SQLITE_STATIC);
  int rc = sqlite3_step(st);
  printf("R: INSERT rc=%d extended=%d \"%s\", autocommit=%d\n", rc,
         sqlite3_extended_errcode(r), sqlite3_errmsg(r), sqlite3_get_autocommit(r));
  sqlite3_finalize(st);
  must(r, sqlite3_prepare_v2(r, "EXPLAIN INSERT INTO hashes VALUES(?1, 1)", -1, &st, 0),
       "prepare explain");
  printf("R: EXPLAIN INSERT:");
  while (sqlite3_step(st) == SQLITE_ROW)
    printf(" %d=%s", sqlite3_column_int(st, 0), sqlite3_column_text(st, 1));
  printf("\n");
  sqlite3_finalize(st);
  printf("R: count after failed INSERT=%d, " DB "-journal exists: %s\n", count(r),
         access(DB "-journal", F_OK) == 0 ? "yes" : "no");
  fflush(stdout);

  must(0, sqlite3_open(DB, &r2), "open R2");
  printf("R2: new connection, count=%d\n", count(r2));
  sqlite3_close(r2);
  fflush(stdout);

  printf("R: close\n");
  fflush(stdout);
  sqlite3_close(r);
  must(0, sqlite3_open(DB, &r), "reopen R");
  fstat(db_fd(r), &sb);
  printf("R: reopened, count=%d, fd ino=%lu nlink=%lu\n", count(r),
         (unsigned long)sb.st_ino, (unsigned long)sb.st_nlink);
  sqlite3_close(r);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -Wall publish.c -lpthread -lm -o publish && ./publish
# -> setup: lookup.db3 journal_mode=delete, 1000 hashes
# -> R: opened lookup.db3, count=1000
# -> R: fd inode ino=3108570, lookup.db3 ino=3108570
# -> P: copied, opened lookup.db3.tmp, journal_mode=delete
# -> P: 500 hashes inserted, transaction still open
# -> R: BEGIN, count=1000 while P writes lookup.db3.tmp (ino=3111196)
# -> R: /proc/locks for the two inodes:
# ->    P READ  SHARED range  on ino=3111196 (lookup.db3.tmp)
# ->    P WRITE RESERVED byte on ino=3111196 (lookup.db3.tmp)
# ->    R READ  SHARED range  on ino=3108570 (old lookup.db3)
# -> P: COMMIT, 1500 hashes in lookup.db3.tmp
# -> P: rename("lookup.db3.tmp", "lookup.db3") = 0
# -> R: new read transaction on the old connection, count=1000
# -> R: fd inode ino=3108570 nlink=0; lookup.db3 now ino=3111196 (old ino=3108570, tmp ino=3111196)
# -> R: fd inode is old inode: yes; name points to tmp inode: yes
# -> R: SQLITE_FCNTL_HAS_MOVED=1
# ->    sqlite3_log(1032): statement aborts at 12: attempt to write a readonly database; [INSERT INTO hashes VALUES(?1, 1)]
# -> R: INSERT rc=8 extended=1032 "attempt to write a readonly database", autocommit=1
# -> R: EXPLAIN INSERT: 0=Init 1=OpenWrite 2=Variable 3=Integer 4=Null 5=HaltIfNull 6=Affinity 7=SCopy 8=SCopy 9=MakeRecord 10=NoConflict 11=Halt 12=IdxInsert 13=Halt 14=Transaction 15=Goto
# -> R: count after failed INSERT=1000, lookup.db3-journal exists: no
# -> R2: new connection, count=1500
# -> R: close
# ->    sqlite3_log(28): file unlinked while open: lookup.db3
# -> R: reopened, count=1500, fd ino=3111196 nlink=1
grep -n "define SQLITE_READONLY \|define SQLITE_READONLY_DBMOVED\|define SQLITE_WARNING " sqlite3.h
# -> 458:#define SQLITE_READONLY     8   /* Attempt to write a readonly database */
# -> 478:#define SQLITE_WARNING     28   /* Warnings from sqlite3_log() */
# -> 559:#define SQLITE_READONLY_DBMOVED        (SQLITE_READONLY | (4<<8))
echo $((8 + 4*256))
# -> 1032
for i in 1 2 3 4 5; do ./publish | sed -E "s/ino=[0-9]+/ino=N/g" | md5sum; done | uniq -c
# ->       5 438944a71cfa4e58bb48141fa899e46b  -
```

</details>

- **R đếm 1000 trong lúc P ghi.** P giữ SHARED và RESERVED trên inode của file tạm, R giữ SHARED trên inode cũ. Hai lock nằm trên hai inode nên không xung đột.
- **Sau `rename()`, transaction đọc mới của R vẫn đếm 1000.** `rename()` thay tên đích một cách nguyên tử ([rename(2)](https://manpages.ubuntu.com/manpages/jammy/man2/rename.2.html#description)). File descriptor của R vẫn trỏ tới inode cũ, giờ không còn tên nào (`nlink=0`). Đầu mỗi transaction đọc, pager đọc file change counter qua chính file descriptor đó ([`pager.c` dòng 5436-5464](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5436-L5464)). Inode cũ không đổi, nên R giữ cache và đếm 1000.
- **`SQLITE_FCNTL_HAS_MOVED=1`.** Unix VFS so inode của tên file với inode đã ghi lúc mở ([`os_unix.c` dòng 1620-1632](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1620-L1632)).
- **`INSERT rc=8 extended=1032`.** Trước khi tạo journal, pager kiểm file đã bị dời chưa ([`pager.c` dòng 5913-5919](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5913-L5919)), và trả `SQLITE_READONLY_DBMOVED` ([dòng 4188-4205](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4188-L4205)). Lệnh `echo` trong Output tính 1032 = 8 + 4 × 256 theo định nghĩa ở `sqlite3.h`. Mã chính là 8 vì kết quả của `sqlite3_step()` đi qua mặt nạ `0xff` khi không bật extended result code ([`malloc.c` dòng 866-873](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c#L866-L873)). Log ghi `statement aborts at 12`, địa chỉ của `IdxInsert` trong dòng `EXPLAIN`: lần ghi page đầu tiên. Journal không được tạo.
- **R2 mở mới thì đếm 1500**, vì mở theo tên. R đóng thì SQLite ghi cảnh báo 28, `file unlinked while open` ([`os_unix.c` dòng 1656-1659](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1656-L1659)), chỉ ghi log chứ không trả lỗi. R mở lại thì đếm 1500.
- **Một md5 cho 5 lần chạy**, sau khi thay số inode bằng `N`, vì inode đổi mỗi lần chạy.

Chương trình thứ hai kiểm một database WAL, gồm ba file. Writer W tạo `workflow.db3` ở WAL mode với autocheckpoint tắt, commit 100 hash, checkpoint chúng bằng `wal_checkpoint(TRUNCATE)`, commit thêm hai lần 100 hash, rồi bị `SIGKILL`. 200 hash cuối chỉ nằm trong `-wal`. Từ trạng thái đó chương trình chạy bốn ca. Ca (a) chỉ `rename()` file chính. Ca (b) tạo `workflow.db3` mới cạnh `-wal` và `-shm` mồ côi. Ca (c) mở, checkpoint, chuyển `journal_mode=DELETE`, đóng, rồi mới `rename()`. Ca (d) làm như (c) trong lúc process O còn giữ một connection đã đọc một lần.

<details>
<summary>Code</summary>

```c
/* walfiles.c: a WAL database is three files; publishing it by rename() of the
 * main file alone loses committed transactions (SQLite 3.53.4).
 *
 * A writer process creates workflow.db3 in WAL mode with wal_autocheckpoint=0,
 * commits 100 hashes, checkpoints them into the main file
 * (wal_checkpoint(TRUNCATE)), commits 2 x 100 more hashes, then is killed
 * with SIGKILL, so the last 200 hashes live only in workflow.db3-wal.
 * Cases (a), (c) and (d) start from that crash state:
 *  (a) rename("workflow.db3", "1234.db3") only, then open 1234.db3;
 *  (b) right after (a), the next scan creates a new workflow.db3 next to the
 *      orphaned workflow.db3-wal and -shm;
 *  (c) open workflow.db3, wal_checkpoint(TRUNCATE), journal_mode=DELETE,
 *      close, then rename;
 *  (d) as (c), but another process O keeps a connection that has read once.
 * The program prints file names and sizes, header bytes 18-19, row counts,
 * integrity_check, the result of each PRAGMA, how often the busy handler was
 * called, /proc/locks for the files of case (d) (PIDs replaced by role
 * names), and in case (d) every fcntl() lock call P makes while switching to
 * journal_mode=DELETE (recorded by replacing the "fcntl" system call of the
 * unix VFS). sqlite3_log() messages are printed without the directory part of
 * file names. Pipes order the steps between the processes.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall walfiles.c sqlite3.o -lpthread -lm -o walfiles && ./walfiles
 */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

#define P_BYTE 0x40000000UL /* PENDING_BYTE */

static char cwd[512];
static pid_t pid_main, pid_o;
static int busy_calls;
static int recording;
static int (*real_fcntl)(int, int, ...);

/* Replaces the fcntl() of the unix VFS; while recording, prints every lock
 * call this process makes, with the file name, range and result. */
static int rec_fcntl(int fd, int cmd, ...) {
  va_list ap;
  va_start(ap, cmd);
  void *arg = va_arg(ap, void *);
  va_end(ap);
  struct flock *l = arg, before = {0};
  if (l && (cmd == F_SETLK || cmd == F_GETLK)) before = *l;
  int rc = real_fcntl(fd, cmd, arg);
  if (recording && getpid() == pid_main && (cmd == F_SETLK || cmd == F_GETLK)) {
    char link[64], path[512];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof(path) - 1);
    path[n > 0 ? n : 0] = 0;
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    const char *ty[] = {"RD", "WR", "UN"};
    printf("   fcntl(%s, %s, %s %ld+%ld)", name, cmd == F_SETLK ? "F_SETLK" : "F_GETLK",
           ty[before.l_type], (long)before.l_start, (long)before.l_len);
    if (cmd == F_GETLK)
      printf(" -> %s%s\n", ty[l->l_type],
             l->l_type == F_UNLCK ? "" : l->l_pid == pid_o ? " held by O" : " held by ?");
    else
      printf(" -> %d\n", rc);
  }
  return rc;
}

static void log_cb(void *arg, int code, const char *msg) {
  char out[512];
  const char *s = msg;
  size_t n = strlen(cwd), k = 0;
  while (*s && k + 1 < sizeof(out)) {
    if (strncmp(s, cwd, n) == 0 && s[n] == '/') {
      s += n + 1;
      continue;
    }
    out[k++] = *s++;
  }
  out[k] = 0;
  printf("   sqlite3_log(%d): %s\n", code, out);
  fflush(stdout);
}

static void make_hash(int i, unsigned char out[32]) {
  uint64_t x = (uint64_t)i * 0x9E3779B97F4A7C15ULL;
  for (int k = 0; k < 4; k++) {
    uint64_t z = (x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    memcpy(out + 8 * k, &z, 8);
  }
}

static void must(sqlite3 *db, int rc, const char *what) {
  if (rc != SQLITE_OK && rc != SQLITE_DONE && rc != SQLITE_ROW) {
    printf("%s: rc=%d %s\n", what, rc, sqlite3_errmsg(db));
    exit(1);
  }
}

static void exec(sqlite3 *db, const char *sql) {
  must(db, sqlite3_exec(db, sql, 0, 0, 0), sql);
}

static void insert_range(sqlite3 *db, int first, int n) {
  sqlite3_stmt *st;
  unsigned char h[32];
  must(db, sqlite3_prepare_v2(db, "INSERT INTO hashes VALUES(?1, ?2)", -1, &st, 0),
       "prepare insert");
  for (int i = first; i < first + n; i++) {
    make_hash(i, h);
    sqlite3_bind_blob(st, 1, h, 32, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, i % 7);
    must(db, sqlite3_step(st), "insert");
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
}

/* Runs one statement and prints its rc and every column of every row. */
static int run(sqlite3 *db, const char *who, const char *sql) {
  sqlite3_stmt *st;
  char res[256] = "";
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (rc != SQLITE_OK) {
    printf("%s: %s -> prepare rc=%d \"%s\"\n", who, sql, rc, sqlite3_errmsg(db));
    return rc;
  }
  while ((rc = sqlite3_step(st)) == SQLITE_ROW)
    for (int i = 0; i < sqlite3_column_count(st); i++) {
      size_t k = strlen(res);
      snprintf(res + k, sizeof(res) - k, "%s%s", i ? "|" : " ",
               (const char *)sqlite3_column_text(st, i));
    }
  if (rc == SQLITE_DONE)
    printf("%s: %s ->%s (done)\n", who, sql, res);
  else
    printf("%s: %s ->%s rc=%d extended=%d \"%s\"\n", who, sql, res, rc,
           sqlite3_extended_errcode(db), sqlite3_errmsg(db));
  sqlite3_finalize(st);
  fflush(stdout);
  return rc;
}

static void list_files(const char *when) {
  static const char *names[] = {"1234.db3", "1234.db3-journal", "1234.db3-shm",
                                "1234.db3-wal", "workflow.db3",
                                "workflow.db3-journal", "workflow.db3-shm",
                                "workflow.db3-wal"};
  struct stat sb;
  printf("files %s:", when);
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    if (stat(names[i], &sb) == 0) printf(" %s=%ld", names[i], (long)sb.st_size);
  printf(" (bytes)\n");
  fflush(stdout);
}

static void header_18_19(const char *path) {
  unsigned char b[2] = {0, 0};
  int fd = open(path, O_RDONLY);
  if (fd < 0 || pread(fd, b, 2, 18) != 2)
    printf("%s: no header\n", path);
  else
    printf("%s: header byte 18=%d byte 19=%d\n", path, b[0], b[1]);
  if (fd >= 0) close(fd);
  fflush(stdout);
}

static uint32_t be32(const unsigned char *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Prints the page number of every WAL frame; a commit frame also carries the
 * database size in pages after that commit. */
static void wal_frames(const char *path) {
  unsigned char hdr[32], fh[24];
  int fd = open(path, O_RDONLY), n = 0;
  if (fd < 0 || pread(fd, hdr, 32, 0) != 32) {
    printf("%s: no WAL header\n", path);
    if (fd >= 0) close(fd);
    return;
  }
  uint32_t psz = be32(hdr + 8);
  printf("%s: page size %u, frames:", path, psz);
  for (off_t off = 32; pread(fd, fh, 24, off) == 24; off += 24 + psz, n++) {
    printf(" pg%u", be32(fh));
    if (be32(fh + 4)) printf("(commit, %u pages)", be32(fh + 4));
  }
  printf(" = %d frames\n", n);
  close(fd);
  fflush(stdout);
}

static void clean(void) {
  static const char *names[] = {"1234.db3", "1234.db3-journal", "1234.db3-shm",
                                "1234.db3-wal", "workflow.db3",
                                "workflow.db3-journal", "workflow.db3-shm",
                                "workflow.db3-wal"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) unlink(names[i]);
}

static void send_byte(int fd) {
  char c = 'x';
  if (write(fd, &c, 1) != 1) exit(1);
}

static void wait_byte(int fd) {
  char c;
  if (read(fd, &c, 1) != 1) exit(1);
}

/* Builds workflow.db3 with 100 checkpointed and 200 WAL-only hashes, then
 * kills the writer with SIGKILL. */
static void crash_writer(void) {
  int ack[2];
  clean();
  fflush(stdout);
  if (pipe(ack)) exit(1);
  pid_t pid = fork();
  if (pid == 0) {
    sqlite3 *db;
    close(ack[0]);
    must(0, sqlite3_open("workflow.db3", &db), "open writer");
    run(db, "W", "PRAGMA journal_mode=WAL");
    exec(db, "PRAGMA wal_autocheckpoint=0");
    exec(db, "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER) WITHOUT ROWID");
    exec(db, "BEGIN");
    insert_range(db, 0, 100);
    exec(db, "COMMIT");
    run(db, "W", "PRAGMA wal_checkpoint(TRUNCATE)");
    for (int t = 1; t <= 2; t++) {
      exec(db, "BEGIN");
      insert_range(db, 100 * t, 100);
      exec(db, "COMMIT");
    }
    run(db, "W", "SELECT count(*) FROM hashes");
    send_byte(ack[1]);
    pause();
    _exit(0);
  }
  close(ack[1]);
  wait_byte(ack[0]);
  kill(pid, SIGKILL);
  int st;
  waitpid(pid, &st, 0);
  printf("W: killed by signal %d\n", WIFSIGNALED(st) ? WTERMSIG(st) : 0);
  close(ack[0]);
  list_files("after crash");
  header_18_19("workflow.db3");
}

static void check_db(const char *path, const char *who) {
  sqlite3 *db;
  must(0, sqlite3_open(path, &db), "open check");
  run(db, who, "SELECT count(*) FROM hashes");
  run(db, who, "PRAGMA page_count");
  run(db, who, "PRAGMA integrity_check");
  run(db, who, "PRAGMA journal_mode");
  list_files("while open");
  sqlite3_close(db);
  list_files("after close");
}

static int on_busy(void *arg, int n) {
  busy_calls++;
  return 0;
}

static void demote(sqlite3 *db, int rec) {
  busy_calls = 0;
  sqlite3_busy_handler(db, on_busy, 0);
  run(db, "P", "PRAGMA wal_checkpoint(TRUNCATE)");
  recording = rec;
  run(db, "P", "PRAGMA journal_mode=DELETE");
  recording = 0;
  printf("P: busy handler calls=%d\n", busy_calls);
  run(db, "P", "PRAGMA journal_mode");
}

static void explain_ops(sqlite3 *db, const char *who, const char *sql) {
  sqlite3_stmt *st;
  char q[128];
  snprintf(q, sizeof(q), "EXPLAIN %s", sql);
  must(db, sqlite3_prepare_v2(db, q, -1, &st, 0), q);
  printf("%s: %s:", who, q);
  while (sqlite3_step(st) == SQLITE_ROW)
    printf(" %d=%s", sqlite3_column_int(st, 0), sqlite3_column_text(st, 1));
  printf("\n");
  sqlite3_finalize(st);
  fflush(stdout);
}

/* /proc/locks lists locks in no fixed order; sort the printed lines. */
static int cmp_line(const void *x, const void *y) {
  return strcmp((const char *)x, (const char *)y);
}

static void print_locks(unsigned long ino_db, unsigned long ino_shm) {
  FILE *f = fopen("/proc/locks", "r");
  char line[256], kind[16], mode[16], type[16];
  int pid;
  unsigned int maj, min;
  unsigned long ino, a, b;
  char out[16][160];
  int found = 0;
  while (fgets(line, sizeof(line), f) && found < 16) {
    if (sscanf(line, "%*d: %15s %15s %15s %d %x:%x:%lu %lu %lu", kind, mode, type,
               &pid, &maj, &min, &ino, &a, &b) != 9)
      continue;
    if (ino != ino_db && ino != ino_shm) continue;
    const char *role = pid == pid_main ? "P" : pid == pid_o ? "O" : "?";
    char range[48];
    if (ino == ino_db && a == P_BYTE + 2 && b == P_BYTE + 511)
      snprintf(range, sizeof(range), "SHARED range");
    else
      snprintf(range, sizeof(range), "bytes %lu-%lu", a, b);
    snprintf(out[found++], sizeof(out[0]), "   %s %-5s %-14s on %s", role, type,
             range, ino == ino_db ? "workflow.db3" : "workflow.db3-shm");
  }
  fclose(f);
  qsort(out, found, sizeof(out[0]), cmp_line);
  for (int i = 0; i < found; i++) printf("%s\n", out[i]);
  fflush(stdout);
}

static unsigned long ino_of(const char *path) {
  struct stat sb;
  return stat(path, &sb) == 0 ? (unsigned long)sb.st_ino : 0;
}

int main(void) {
  sqlite3 *db;

  if (!getcwd(cwd, sizeof(cwd))) return 1;
  sqlite3_config(SQLITE_CONFIG_LOG, log_cb, (void *)0);
  pid_main = getpid();
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  real_fcntl = (int (*)(int, int, ...))vfs->xGetSystemCall(vfs, "fcntl");
  vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)rec_fcntl);

  printf("== (a) rename the main file only\n");
  crash_writer();
  wal_frames("workflow.db3-wal");
  printf("rename(\"workflow.db3\", \"1234.db3\") = %d\n",
         rename("workflow.db3", "1234.db3"));
  list_files("after rename");
  header_18_19("1234.db3");
  check_db("1234.db3", "A");

  printf("== (b) next scan creates a new workflow.db3 next to the orphans\n");
  must(0, sqlite3_open("workflow.db3", &db), "open new");
  list_files("after sqlite3_open");
  run(db, "B", "SELECT count(*) FROM sqlite_schema");
  list_files("after first read");
  run(db, "B", "PRAGMA journal_mode=WAL");
  exec(db, "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER) WITHOUT ROWID");
  run(db, "B", "SELECT count(*) FROM hashes");
  run(db, "B", "PRAGMA integrity_check");
  list_files("after CREATE TABLE");
  header_18_19("workflow.db3");
  wal_frames("workflow.db3-wal");
  sqlite3_close(db);

  printf("== (c) checkpoint, leave WAL mode, close, then rename\n");
  crash_writer();
  must(0, sqlite3_open("workflow.db3", &db), "open P");
  run(db, "P", "SELECT count(*) FROM hashes");
  demote(db, 0);
  sqlite3_close(db);
  list_files("after close");
  header_18_19("workflow.db3");
  printf("rename(\"workflow.db3\", \"1234.db3\") = %d\n",
         rename("workflow.db3", "1234.db3"));
  check_db("1234.db3", "C");

  printf("== (d) leave WAL mode while O has the database open\n");
  crash_writer();
  int to_o[2], from_o[2];
  if (pipe(to_o) || pipe(from_o)) return 1;
  fflush(stdout);
  pid_o = fork();
  if (pid_o == 0) {
    sqlite3 *o;
    close(to_o[1]);
    close(from_o[0]);
    must(0, sqlite3_open("workflow.db3", &o), "open O");
    run(o, "O", "SELECT count(*) FROM hashes");
    send_byte(from_o[1]);
    wait_byte(to_o[0]);
    sqlite3_close(o);
    printf("O: closed\n");
    fflush(stdout);
    send_byte(from_o[1]);
    _exit(0);
  }
  close(to_o[0]);
  close(from_o[1]);
  wait_byte(from_o[0]);
  must(0, sqlite3_open("workflow.db3", &db), "open P");
  run(db, "P", "SELECT count(*) FROM hashes");
  demote(db, 1);
  explain_ops(db, "P", "PRAGMA journal_mode=DELETE");
  printf("P: /proc/locks for workflow.db3 and workflow.db3-shm:\n");
  print_locks(ino_of("workflow.db3"), ino_of("workflow.db3-shm"));
  list_files("after the failed switch");
  send_byte(to_o[1]);
  wait_byte(from_o[0]);
  waitpid(pid_o, 0, 0);
  run(db, "P", "PRAGMA journal_mode=DELETE");
  sqlite3_close(db);
  list_files("after P closes");
  header_18_19("workflow.db3");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall walfiles.c sqlite3.o -lpthread -lm -o walfiles && ./walfiles
# -> == (a) rename the main file only
# -> W: PRAGMA journal_mode=WAL -> wal (done)
# -> W: PRAGMA wal_checkpoint(TRUNCATE) -> 0|0|0 (done)
# -> W: SELECT count(*) FROM hashes -> 300 (done)
# -> W: killed by signal 9
# -> files after crash: workflow.db3=8192 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> workflow.db3: header byte 18=2 byte 19=2
# -> workflow.db3-wal: page size 4096, frames: pg1 pg2 pg3 pg4(commit, 4 pages) pg1 pg2 pg3 pg4 pg5(commit, 5 pages) = 9 frames
# -> rename("workflow.db3", "1234.db3") = 0
# -> files after rename: 1234.db3=8192 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> 1234.db3: header byte 18=2 byte 19=2
# -> A: SELECT count(*) FROM hashes -> 100 (done)
# -> A: PRAGMA page_count -> 2 (done)
# -> A: PRAGMA integrity_check -> ok (done)
# -> A: PRAGMA journal_mode -> wal (done)
# -> files while open: 1234.db3=8192 1234.db3-shm=32768 1234.db3-wal=0 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> files after close: 1234.db3=8192 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> == (b) next scan creates a new workflow.db3 next to the orphans
# -> files after sqlite3_open: 1234.db3=8192 workflow.db3=0 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> B: SELECT count(*) FROM sqlite_schema -> 0 (done)
# -> files after first read: 1234.db3=8192 workflow.db3=0 workflow.db3-shm=32768 (bytes)
# -> B: PRAGMA journal_mode=WAL -> wal (done)
# -> B: SELECT count(*) FROM hashes -> 0 (done)
# -> B: PRAGMA integrity_check -> ok (done)
# -> files after CREATE TABLE: 1234.db3=8192 workflow.db3=4096 workflow.db3-shm=32768 workflow.db3-wal=8272 (bytes)
# -> workflow.db3: header byte 18=2 byte 19=2
# -> workflow.db3-wal: page size 4096, frames: pg1 pg2(commit, 2 pages) = 2 frames
# -> == (c) checkpoint, leave WAL mode, close, then rename
# -> W: PRAGMA journal_mode=WAL -> wal (done)
# -> W: PRAGMA wal_checkpoint(TRUNCATE) -> 0|0|0 (done)
# -> W: SELECT count(*) FROM hashes -> 300 (done)
# -> W: killed by signal 9
# -> files after crash: workflow.db3=8192 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> workflow.db3: header byte 18=2 byte 19=2
# ->    sqlite3_log(283): recovered 9 frames from WAL file workflow.db3-wal
# -> P: SELECT count(*) FROM hashes -> 300 (done)
# -> P: PRAGMA wal_checkpoint(TRUNCATE) -> 0|0|0 (done)
# -> P: PRAGMA journal_mode=DELETE -> delete (done)
# -> P: busy handler calls=0
# -> P: PRAGMA journal_mode -> delete (done)
# -> files after close: workflow.db3=20480 (bytes)
# -> workflow.db3: header byte 18=1 byte 19=1
# -> rename("workflow.db3", "1234.db3") = 0
# -> C: SELECT count(*) FROM hashes -> 300 (done)
# -> C: PRAGMA page_count -> 5 (done)
# -> C: PRAGMA integrity_check -> ok (done)
# -> C: PRAGMA journal_mode -> delete (done)
# -> files while open: 1234.db3=20480 (bytes)
# -> files after close: 1234.db3=20480 (bytes)
# -> == (d) leave WAL mode while O has the database open
# -> W: PRAGMA journal_mode=WAL -> wal (done)
# -> W: PRAGMA wal_checkpoint(TRUNCATE) -> 0|0|0 (done)
# -> W: SELECT count(*) FROM hashes -> 300 (done)
# -> W: killed by signal 9
# -> files after crash: workflow.db3=8192 workflow.db3-shm=32768 workflow.db3-wal=37112 (bytes)
# -> workflow.db3: header byte 18=2 byte 19=2
# ->    sqlite3_log(283): recovered 9 frames from WAL file workflow.db3-wal
# -> O: SELECT count(*) FROM hashes -> 300 (done)
# -> P: SELECT count(*) FROM hashes -> 300 (done)
# -> P: PRAGMA wal_checkpoint(TRUNCATE) -> 0|0|0 (done)
# ->    fcntl(workflow.db3-shm, F_GETLK, WR 128+1) -> RD held by O
# ->    sqlite3_log(5): statement aborts at 2: database is locked; [PRAGMA journal_mode=DELETE]
# -> P: PRAGMA journal_mode=DELETE -> rc=5 extended=5 "database is locked"
# -> P: busy handler calls=0
# -> P: PRAGMA journal_mode -> wal (done)
# -> P: EXPLAIN PRAGMA journal_mode=DELETE: 0=Init 1=Expire 2=JournalMode 3=ResultRow 4=Halt 5=Goto
# -> P: /proc/locks for workflow.db3 and workflow.db3-shm:
# ->    O READ  SHARED range   on workflow.db3
# ->    O READ  bytes 128-128  on workflow.db3-shm
# ->    P READ  SHARED range   on workflow.db3
# ->    P READ  bytes 128-128  on workflow.db3-shm
# -> files after the failed switch: workflow.db3=20480 workflow.db3-shm=32768 workflow.db3-wal=0 (bytes)
# -> O: closed
# -> P: PRAGMA journal_mode=DELETE -> delete (done)
# -> files after P closes: workflow.db3=20480 (bytes)
# -> workflow.db3: header byte 18=1 byte 19=1
grep -n "define SQLITE_BUSY \|define SQLITE_NOTICE \|define SQLITE_NOTICE_RECOVER_WAL" sqlite3.h
# -> 455:#define SQLITE_BUSY         5   /* The database file is locked */
# -> 477:#define SQLITE_NOTICE      27   /* Notifications from sqlite3_log() */
# -> 575:#define SQLITE_NOTICE_RECOVER_WAL      (SQLITE_NOTICE | (1<<8))
echo $((27 + 1*256)) $((32 + 9*(24 + 4096))) $((32 + 2*(24 + 4096))) $((2*4096)) $((5*4096))
# -> 283 37112 8272 8192 20480
echo $((2*8192 + 4096*4)) $(((22 + 8)*4 + 8)) $((0x40000000 + 2))
# -> 32768 128 1073741826
for i in 1 2 3 4 5; do ./walfiles | md5sum; done | uniq -c
# ->       5 9b30253f4392010aac077170a4d1a2da  -
```

</details>

- **Trạng thái sau crash.** File chính 8192 byte là 2 page, bản sau checkpoint đầu. `-wal` 37112 byte là header 32 byte cộng 9 frame 4120 byte: commit 2 ghi page 1 tới 4, commit 3 ghi page 1 tới 5. `-shm` 32768 byte là một trang wal-index. Byte 18 và 19 của header bằng 2 nghĩa là WAL ([fileformat2.html mục 1.3.3](https://www.sqlite.org/fileformat2.html#file_format_version_numbers)).
- **(a) Chỉ rename file chính: đếm 100.** File WAL được tìm theo tên database cộng `-wal` ([`pager.c` dòng 4971-4976](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4971-L4976)), tức `1234.db3-wal`. File đó chưa có nên SQLite tạo mới, rỗng. 200 hash đã commit bị mất, mà `integrity_check` vẫn `ok`, vì file chính tự nó là một ảnh nhất quán. [wal.html mục 4](https://www.sqlite.org/wal.html#the_wal_file) cảnh báo đúng điều này: *"If a database file is separated from its WAL file, then transactions that were previously committed to the database might be lost, or the database file might become corrupted"*. Hai file mồ côi vẫn còn.
- **(b) File mới cạnh `-wal` mồ côi: đếm 0.** Lần đọc đầu thấy `-wal` có sẵn mà file database 0 page, nên xoá `-wal` thay vì mở nó ([`pager.c` dòng 3396-3406](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3396-L3406)). `-wal` 8272 byte sau `CREATE TABLE` là 2 frame của file mới.
- **(c) Checkpoint, rời WAL, đóng, rồi rename: đếm 300.** Connection đầu sau crash dựng lại wal-index từ 9 frame và ghi notice 283 ([`wal.c` dòng 1598-1606](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1598-L1606)). `journal_mode=DELETE` lấy EXCLUSIVE, checkpoint, xoá `-wal` và `-shm` ([`pager.c` dòng 7716-7752](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7716-L7752)), rồi ghi header về 1/1 ([`vdbe.c` dòng 8129](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L8129)). Chỉ còn một file 20480 byte, 5 page.
- **(d) Rời WAL khi O còn mở database: `rc=5`, 0 lần gọi busy handler.** Lời gọi lock duy nhất của P là `F_GETLK` trên byte 128 của `-shm`, và O đang giữ read lock trên byte đó. Trước khi lấy EXCLUSIVE, unix VFS hỏi xem process khác có đang dùng `-shm` không, và trả `SQLITE_BUSY` ngay ([`os_unix.c` dòng 2034-2041](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2034-L2041), [dòng 4679-4695](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4679-L4695)). Bước lấy lock này không đi qua vòng chờ có busy handler ([`pager.c` dòng 7605-7619](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7605-L7619)), nên busy timeout không giúp. Câu `PRAGMA` trả lỗi và không trả dòng nào ([`vdbe.c` dòng 8135](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L8135), [dòng 8143](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L8143)). Mode vẫn là `wal`, `-wal` còn với 0 byte. O đóng rồi thì P chuyển được.
- **Byte 128 và 1073741826** trong Output là DMS của `-shm` và byte đầu của dải SHARED trên file database, tính lại bằng lệnh `echo` cuối Output ([locking.md mục 8.1](locking/locking.md#81-các-byte-lock-trong--shm), [mục 3.1](locking/locking.md#31-vị-trí-byte-lock-và-lock-byte-page)). O đã đọc xong mà vẫn giữ SHARED, vì ở WAL mode connection giữ SHARED tới khi đóng ([locking.md mục 8.2](locking/locking.md#82-lock-trên-file-database)).
- **Một md5 cho 5 lần chạy.**

Đối chiếu với các bước của MDD:

- **File tạm ở `DELETE`** (bước 3). Comment ở [dòng 4362-4363](../storage/code/mdd/database.cpp#L4362-L4363) ghi lý do: file publish không có `-wal`, `-shm`, nên reader mở `OPEN_READONLY` được. Sau commit và đóng, file tạm là một file, như kết quả của ca (c).
- **Reader đang mở file cũ** tiếp tục đọc inode cũ tới khi mở lại, như R ở chương trình đầu. [`database.h` dòng 566-569](../storage/code/mdd/database.h#L566-L569) ghi đúng điều đó.
- **Xoá file phụ của tên đích** (bước 6). Comment ở [dòng 4496-4498](../storage/code/mdd/database.cpp#L4496-L4498) nói các file đó có thể còn từ một thế hệ ở WAL mode của file đích, như hai file mồ côi của ca (a).
- **`CreateWorkFlow` cũng publish bằng `rename()`**, khi đổi tên `workflow.db3` thành `<id>.db3`. Trước khi đổi tên, nó chạy `wal_checkpoint(TRUNCATE)` rồi `journal_mode=DELETE` ([`WorkFlowApi_impl.h` dòng 104-107](code/mdd/WorkFlowApi_impl.h#L104-L107)), các bước của ca (c), để một file ở WAL mode thành một file trước khi đổi tên. Sau đó nó xoá file phụ ở cả tên đích lẫn tên nguồn ([dòng 118-120](code/mdd/WorkFlowApi_impl.h#L118-L120), [dòng 131-133](code/mdd/WorkFlowApi_impl.h#L131-L133)).

> Publish bằng `rename()` là nguyên tử với reader mở file sau đó, và không chặn reader đang mở file cũ. Điều kiện là database được publish chỉ gồm một file, không kèm `-wal`, `-shm` hay `-journal`: ở rollback journal mode và không có transaction dở. File ở WAL mode phải checkpoint và rời WAL trước, và bước rời WAL trả `SQLITE_BUSY` ngay khi process khác còn connection, busy timeout không giúp.

## 8. Sai lầm thường gặp

- **Dùng `journal_mode=DELETE` khi một writer ghi liên tục và reader cần đọc.** Reader chỉ lọt vào khe giữa hai commit, và gần như lần nào cũng gặp PENDING hay EXCLUSIVE. Ở lab, một câu đọc chờ 1.43 s qua 341 commit (mục 3.3).
- **Tin rằng busy handler xếp hàng reader.** Busy handler chỉ ngủ theo một lịch cố định rồi thử lại. Reader không có chỗ trong hàng nào, nên writer ghi liên tục bỏ đói được reader (mục 3.3). PENDING chỉ chống bỏ đói writer (mục 3.2).
- **Bỏ mặc `COMMIT` trả `SQLITE_BUSY`.** Transaction vẫn mở và writer vẫn giữ PENDING, nên mọi reader mới bị chặn. Phải `COMMIT` lại tới khi thành công, hay `ROLLBACK` (mục 3.2).
- **Quên một transaction đọc ở WAL mode.** Checkpoint không chép qua read mark của nó, nên `-wal` lớn theo số commit: 83.4 MiB sau 20000 commit ở lab. File không nhỏ lại khi reader xong, trừ khi đặt `journal_size_limit` hay chạy `wal_checkpoint(TRUNCATE)` (mục 4.3).
- **Chạy checkpoint `FULL`, `RESTART`, `TRUNCATE` định kỳ bên cạnh writer.** Ba mode này giữ lock `WRITE` trong lúc chờ reader. Ở lab, writer chờ 634.6 ms vì một checkpoint chờ reader (mục 4.4). Checkpoint định kỳ thì dùng `PASSIVE`.
- **Đọc cột `busy` để biết checkpoint đã chép hết.** Checkpoint bị reader chặn vẫn trả `busy` bằng 0. Phải so `checkpointed` với `log` (mục 4.3).
- **Mở transaction trên connection dùng chung giữa nhiều thread mà không có mutex của ứng dụng.** Câu autocommit của thread khác rơi vào transaction đó, và `ROLLBACK` huỷ cả row của nó (mục 5.2).
- **Dùng chung một connection cho nhiều thread để tra song song.** Mọi lời gọi đi qua `db->mutex`: 8 thread tra chậm hơn 1 thread (mục 5.3).
- **Đọc rồi ghi bằng hai câu autocommit.** Hai transaction riêng không được cô lập với nhau, và một lần trừ bị mất (mục 6.1). Đọc và ghi trong một transaction mở bằng `BEGIN IMMEDIATE`, hay gộp thành một câu `UPDATE`.
- **Thử lại câu lỗi `SQLITE_BUSY_SNAPSHOT` trong cùng transaction.** Snapshot cũ vẫn cũ. Phải `ROLLBACK` rồi chạy lại cả transaction (mục 6.1).
- **Sửa bảng trong lúc bước qua `SELECT` trên chính bảng đó cùng connection.** Kết quả tuỳ query plan: cùng bảng, `ORDER BY id` thấy dòng mới, `ORDER BY amount` thì không (mục 6.2).
- **`rename()` riêng file chính của một database WAL.** Transaction chỉ nằm trong `-wal` bị mất, và `integrity_check` vẫn `ok` (mục 7.3).

## 9. Tóm tắt nhanh (cheat sheet)

- **Một writer mỗi file** ở cả hai journal mode: RESERVED ở rollback journal, lock `WRITE` byte 120 của `-shm` ở WAL. Writer thứ hai chờ theo lịch ngủ của busy handler (mục 2).
- **Rollback journal**: reader chặn commit, commit chặn reader. Writer lấy PENDING rồi chờ reader cũ, PENDING chặn reader mới. Với một writer ghi liên tục ở `FULL`, writer giữ PENDING hay EXCLUSIVE 96% thời gian và reader đọc được trung vị 4 câu mỗi giây (mục 3).
- **WAL mode**: reader đọc snapshot tới `mxFrame` lúc bắt đầu và không chờ writer. Ở lab, WAL + `FULL` đạt 818 commit và 189606 câu đọc mỗi giây, so với 246 và 4 ở `DELETE`. Checkpoint chỉ chép tới read mark nhỏ nhất, nên reader giữ snapshot làm `-wal` lớn mãi (mục 4).
- **Checkpoint**: `PASSIVE` không chờ ai. `FULL`, `RESTART`, `TRUNCATE` giữ lock `WRITE` trong lúc chờ reader. Autocheckpoint chạy khi `-wal` có từ 1000 frame (mục 4.2, 4.4).
- **Thread**: cờ `SQLITE_OPEN_NOMUTEX` cho multi-thread, `SQLITE_OPEN_FULLMUTEX` cho serialized. Transaction là của connection. Mỗi thread một connection và một statement đã prepare thì thông lượng tăng theo số thread (mục 5).
- **Cô lập**: SERIALIZABLE giữa các connection. Rollback journal chặn anomaly bằng lock, WAL bằng snapshot cộng quy tắc writer phải có snapshot mới nhất (`SQLITE_BUSY_SNAPSHOT`, 517). Không có cô lập trong một connection. `read_uncommitted` chỉ có tác dụng với shared cache (mục 6).
- **Publish**: chép, ghi file tạm ở `DELETE`, `rename()` đè. Reader đang mở file cũ đọc tiếp inode cũ, connection mới thấy file mới. Database WAL phải checkpoint và rời WAL trước khi rename (mục 7.3).

## 10. Nguồn tham khảo

- SQLite, *Write-Ahead Logging*, truy cập 2026-12-08, mục 2.2 và 2.3 về reader chạy cùng writer và giá kiểm WAL, mục 3.2 về mode checkpoint, mục 4 về file WAL, mục 6 về checkpoint starvation, mục 9 về `SQLITE_BUSY`. [sqlite.org](https://www.sqlite.org/wal.html)
- SQLite, *File Locking And Concurrency In SQLite Version 3*, truy cập 2026-12-08, mục 5.1 về writer starvation và PENDING. [sqlite.org](https://www.sqlite.org/lockingv3.html#writer_starvation)
- SQLite, *Isolation In SQLite*, truy cập 2026-12-15, về SERIALIZABLE, cô lập ở rollback journal và WAL mode, `SQLITE_BUSY_SNAPSHOT`, và việc không có cô lập trong một connection. [sqlite.org](https://www.sqlite.org/isolation.html)
- SQLite, *Using SQLite In Multi-Threaded Applications*, truy cập 2026-12-15, mục 1 về ba threading mode. [sqlite.org](https://www.sqlite.org/threadsafe.html)
- SQLite, *Error Codes And Messages*, truy cập 2026-12-15, về lỗi gần nhất của connection ở serialized mode. [sqlite.org](https://www.sqlite.org/c3ref/errcode.html)
- SQLite, *Compile-time Options*, truy cập 2026-12-15, mục 2 về `SQLITE_DEFAULT_MEMSTATUS=0`. [sqlite.org](https://www.sqlite.org/compile.html#recommended_compile_time_options)
- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, mục `read_uncommitted`. [sqlite.org](https://www.sqlite.org/pragma.html#pragma_read_uncommitted)
- SQLite, *SQLite Shared-Cache Mode*, truy cập 2026-12-08, mục 1.1 về việc không khuyến khích shared cache. [sqlite.org](https://www.sqlite.org/sharedcache.html)
- SQLite, *Database File Format*, truy cập 2026-12-08, mục 1.3.3 về byte 18 và 19 của header. [sqlite.org](https://www.sqlite.org/fileformat2.html)
- SQLite, *SQLite: Begin Concurrent*, truy cập 2026-12-15, tài liệu của nhánh `begin-concurrent` tại check-in `4d70c58142`, về nhiều writer với xung đột theo page. [sqlite.org](https://sqlite.org/src/doc/4d70c58142d87645/doc/begin_concurrent.md)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c): byte lock, `unixLock()`, `posixUnlock()`, lock và memory barrier của `-shm`, kiểm DMS, kiểm file bị dời.
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c) và [`pager.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.h): `pager_wait_on_lock()`, kiểm hot journal và file change counter, spill, mở và đóng WAL, `databaseIsUnmoved()`, giá trị mặc định của `journal_size_limit`.
  - [`wal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c) và [`wal.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.h): read mark, snapshot, lock `WRITE`, `walFindFrame()`, checkpoint, ghi lại log, `SQLITE_BUSY_SNAPSHOT`.
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c) và [`btreeInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h): vòng busy handler của `sqlite3BtreeBeginTrans()`, `balance_quick()`, khôi phục cursor, table lock của shared cache.
  - [`main.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c), [`global.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c), [`mutex.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex.h), [`mutex.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex.c), [`mutex_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/mutex_unix.c) và [`malloc.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/malloc.c): busy handler của `sqlite3_busy_timeout()`, `sqlite3_config()`, chọn mutex cho connection, `mem0.mutex`, wal hook mặc định.
  - [`vdbe.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c), [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c), [`vdbeapi.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c), [`legacy.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/legacy.c), [`build.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c), [`select.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/select.c), [`insert.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c), [`parse.y`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/parse.y) và [`sqliteLimit.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteLimit.h): opcode của `BEGIN`, `COMMIT` và `PRAGMA journal_mode`, commit khi câu lệnh xong, mutex quanh lời gọi API, sorter, chuỗi affinity của index, kiểu transaction trong grammar, ngưỡng autocheckpoint.
- Linux kernel, *mã nguồn v6.8*, 2024: [`fs/locks.c`](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c), gộp hai POSIX lock kề nhau cùng loại; [`init/init_task.c`](https://github.com/torvalds/linux/blob/v6.8/init/init_task.c), timer slack mặc định của thread.
- Ubuntu manpages, *rename, renameat, renameat2 - change the name or location of a file*, Ubuntu 22.04 (jammy), truy cập 2026-11-30, mục DESCRIPTION về việc thay tên đích nguyên tử. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/man2/rename.2.html#description)
- H. Berenson, P. Bernstein, J. Gray, J. Melton, E. O'Neil, P. O'Neil, *A Critique of ANSI SQL Isolation Levels*, SIGMOD 1995, mục 2.2 và 3 về P0 tới P3, mục 4.1 về lost update, mục 4.2 về snapshot isolation, first-committer-wins và write skew, Table 4. [doi.org](https://doi.org/10.1145/223784.223785), bản MSR-TR-95-51 tại [arxiv.org](https://arxiv.org/abs/cs/0701157)
- PostgreSQL, *13.2. Transaction Isolation*, PostgreSQL 16, truy cập 2026-12-15, mục 13.2.2 về Repeatable Read cài bằng snapshot isolation, mục 13.2.3 về Serializable Snapshot Isolation. [postgresql.org](https://www.postgresql.org/docs/16/transaction-iso.html)
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026: submodule `mdd-drive-backend` commit `870dd727` (2026-10-19), `database/database.cpp` và `database/database.h` phần hash cache, chép nguyên văn trong [`../storage/code/mdd/`](../storage/code/mdd/), và `MddCoreApi/WorkFlowApi_impl.h`, chép trong [`code/mdd/`](code/mdd/); submodule `xplat` commit `b693e860` (2026-12-11), `client/infection/database.cpp`, chép trong [`code/mdd/xplat/`](code/mdd/xplat/).
