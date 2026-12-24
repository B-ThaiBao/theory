# Locking (SQLite)

> Note này đọc sau mục 1 và 2 của [recovery.md](../../recovery/recovery.md), phần giới thiệu rollback journal và WAL. Mục 3.2, 5.2 và 5.3 dùng thêm [journal.md](../../recovery/journal/journal.md) mục 2 tới 4 và [page_cache.md](../../page_cache/page_cache.md) mục 5. Mục 8 cần thêm [wal.md](../../recovery/wal/wal.md) mục 2.3 và 3, phần wal-index và read mark. Ở đây là lock của SQLite trên Linux: năm mức lock, byte lock trên file database, lock của nhiều connection trong một process, lock theo từng câu SQL, `SQLITE_BUSY` và busy handler, deadlock, và lock ở WAL mode. Reader và writer chạy chồng nhau thế nào ở từng journal mode nằm ở note hub [concurrency.md](../concurrency.md), đọc sau note này.
>
> Điều đáng ngạc nhiên nhất: busy timeout không cứu được transaction đọc rồi mới ghi. Hai transaction `BEGIN` cùng đọc rồi cùng ghi thì câu ghi của bên sau nhận `SQLITE_BUSY` ngay, không gọi busy handler lần nào. `COMMIT` của bên trước chờ trọn 2000 ms rồi cũng thất bại (mục 7). Thêm nữa, một lần `open()` rồi `close()` file database ngoài SQLite xoá mọi lock của process mà SQLite không biết. Ở mục 4.3, điều đó đủ để mất một lần ghi đã commit trong khi `integrity_check` vẫn báo `ok`.
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, gcc 11.4, glibc 2.35, Python 3.10, strace 5.16 và gdb 12.1. Thư mục lab nằm trên ZFS (OpenZFS 2.2.2) trên NVMe, máy có 22 CPU và không rảnh lúc đo. `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Các chương trình C biên dịch thẳng amalgamation `sqlite3.c` của cùng phiên bản, với `-DHAVE_FDATASYNC=1` như bản CLI. Nhiều chương trình `#include "sqlite3.c"` để đọc trực tiếp trạng thái bên trong. Mỗi lab chạy trong một thư mục mới có sẵn `sqlite3.c` và `sqlite3.h`. Bản build không bật `SQLITE_ENABLE_SETLK_TIMEOUT`, nên mọi lời gọi lấy lock là `F_SETLK` không chờ. Page dài 4096 byte nếu không ghi khác.

## 1. Ý chính cần nắm

> Trên Linux, lock của SQLite là POSIX advisory lock đặt bằng `fcntl()` lên vài byte quanh offset 1 GiB của file database. Lời gọi không chờ: kernel từ chối thì SQLite trả `SQLITE_BUSY` ngay (mục 2.1). Chờ rồi thử lại là việc của busy handler. Busy handler chỉ được hỏi khi câu lệnh mở transaction mới, và khi pager xin SHARED hay xin EXCLUSIVE từ RESERVED (mục 6.1). Ở WAL mode, phần lớn lock chuyển sang các byte của file `-shm`.

- **Là gì**: năm mức lock UNLOCKED, SHARED, RESERVED, PENDING, EXCLUSIVE của một connection trên một file database (mục 2). Mỗi mức là một tổ hợp read lock và write lock trên ba vùng byte (mục 3). Ở WAL mode, connection giữ SHARED trên file database, cộng các lock trên 9 byte của `-shm` (mục 8).
- **Để làm gì**: nhiều reader cùng đọc, một writer chuẩn bị ghi trong lúc reader còn đọc, và file database chỉ bị ghi khi không còn reader nào (mục 2.1). PENDING chặn reader mới để writer không bị bỏ đói (mục 2.1). Ở WAL mode, reader và writer không chặn nhau (mục 8.1).
- **Vì sao dễ dùng sai**: lock POSIX thuộc về process, nên `close()` bất kỳ fd nào tới file cũng xoá lock (mục 4). Busy handler không được hỏi khi câu ghi xin RESERVED giữa một transaction đọc. Vì vậy khi hai `BEGIN` cùng đọc rồi cùng ghi, câu ghi của bên sau nhận `SQLITE_BUSY` ngay, còn `COMMIT` của bên trước chờ hết timeout rồi cũng nhận `SQLITE_BUSY`. Không bên nào tự rollback (mục 6, 7). Ở WAL mode, transaction đọc rồi ghi có thể nhận `SQLITE_BUSY_SNAPSHOT`, lỗi mà chờ không giúp được (mục 8.3).

## 2. Năm mức lock

Mục 2 tới 7 nói về rollback journal, tức mọi journal mode trừ `WAL`. Lock ở WAL mode nằm ở mục 8.

Ở rollback journal mode, mỗi connection tới một file database ở một trong năm mức lock. Tài liệu locking định nghĩa năm mức như bảng dưới ([lockingv3 mục 3.0](https://www.sqlite.org/lockingv3.html#locking)). Cột hằng số là giá trị trong API, như `SQLITE_LOCK_SHARED` bằng 1 ([`sqlite.h.in` dòng 699-703](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L699-L703)).

<div align="center">

| Mức | Hằng số | Connection giữ mức này | Connection khác |
|:---|---:|:---|:---|
| UNLOCKED | 0 | Không đọc, không ghi | Đọc, ghi tuỳ lock của chính chúng |
| SHARED | 1 | Đọc, không ghi | Nhiều connection cùng giữ SHARED được. Không ai được ghi file database |
| RESERVED | 2 | Định ghi về sau, lúc này chỉ đọc | Chỉ một RESERVED tại một thời điểm. SHARED mới vẫn lấy được |
| PENDING | 3 | Chờ các SHARED hiện có xong để lên EXCLUSIVE | SHARED mới bị từ chối, SHARED cũ đọc tiếp |
| EXCLUSIVE | 4 | Ghi file database | Không lock nào khác cùng tồn tại |

</div>

Năm mức là trạng thái của một connection trên một file, không phải của cả file. Kernel không biết gì về năm mức này. Unix VFS, tầng của SQLite gọi hệ điều hành, dựng mỗi mức từ POSIX advisory lock trên ba vùng byte của file database. Mục 3 chỉ ra vị trí và từng lời gọi `fcntl()`. Phần dưới chỉ cần ba tên và bốn quy tắc, theo comment đầu hàm `unixLock()` ([`os_unix.c` dòng 1867-1906](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1867-L1906)):

- **P** là pending byte, **R** là reserved byte, **S** là vùng shared 510 byte nằm ngay sau R.
- SHARED là read lock trên S. Muốn lấy nó, connection phải lấy được read lock trên P trước, rồi unlock P ngay: *"To obtain a SHARED lock, a read-lock is obtained on the 'pending byte'. If this is successful, 'shared byte range' is read-locked and the lock on the 'pending byte' released."*
- RESERVED thêm write lock trên R. PENDING thêm write lock trên P, nên SHARED mới không lấy được read lock trên P nữa.
- EXCLUSIVE là write lock trên cả S: *"Since all other locks require a read-lock on one of the bytes within this range, this ensures that no other locks are held on the database."*

Mức lock hiện tại của một connection đọc được bằng `sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &level)`. Lời gọi này trả trường `eFileLock` của `unixFile`, struct mà unix VFS giữ cho mỗi file đang mở ([`os_unix.c` dòng 4164-4167](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4164-L4167)). Mọi lab trong note dùng cách này.

SQLite xử lý một câu lệnh qua bốn tầng. Từ trên xuống, VDBE chạy câu SQL đã dịch thành opcode ([vdbe.md](../../vdbe/vdbe.md)), btree quản lý transaction trên từng file ([btree.md](../../btree/btree.md)), pager quản lý page cache, journal và lock ([page_cache.md](../../page_cache/page_cache.md)), còn VFS gọi hệ điều hành. Pager chỉ theo dõi bốn mức: *"The pager module only tracks four of the five locking states. A PENDING lock is always just a temporary stepping stone on the path to an EXCLUSIVE lock and so the pager module does not track PENDING locks."* ([lockingv3 mục 3.0](https://www.sqlite.org/lockingv3.html#locking)). Vì vậy `Pager.eLock` không bao giờ là PENDING, còn `unixFile.eFileLock` thì có.

### 2.1. Bảng tương thích

Bảng tương thích cho biết một connection xin được mức nào khi connection khác đang giữ một mức. Chương trình dưới đây đo bảng đó bằng các lệnh SQL thật. Process A lên một mức, process B xin một mức với busy timeout 0, nên B nhận `SQLITE_BUSY` ngay khi lock bị từ chối. A lên các mức như sau:

- UNLOCKED: mở connection, không làm gì.
- SHARED: `BEGIN; SELECT ...` và để transaction mở.
- RESERVED: `BEGIN; UPDATE ...`.
- PENDING: process thứ ba C mở một transaction đọc trước. A chạy `BEGIN; UPDATE ...; COMMIT`, và `COMMIT` trả `SQLITE_BUSY` vì C còn đọc. A ở lại PENDING.
- EXCLUSIVE: `BEGIN EXCLUSIVE`.

B xin SHARED bằng `SELECT count(*) FROM orders`, xin RESERVED bằng `BEGIN IMMEDIATE`, xin EXCLUSIVE bằng `BEGIN EXCLUSIVE`. Mỗi ô chạy 5 lần, mỗi lần một `shop.db` mới và các process mới, thứ tự giữa các process do pipe quyết định. Chương trình đọc mức lock bằng `SQLITE_FCNTL_LOCKSTATE` và đọc lock trong kernel từ `/proc/locks`. Nó ghi lại mọi lời gọi `fcntl()` của SQLite bằng cách thay system call `"fcntl"` của unix VFS qua `xSetSystemCall`. Với lời gọi bị từ chối, nó hỏi kernel bằng `F_GETLK` xem process nào giữ lock xung đột.

Trong Output, `RD`, `WR`, `UN` là `F_RDLCK`, `F_WRLCK`, `F_UNLCK`. `P+R` là 2 byte bắt đầu từ P, `whole file` là cả file (`l_start=0`, `l_len=0`). `WR S=EAGAIN (held by A RD)` nghĩa là write lock trên S bị từ chối với `EAGAIN`, và kernel báo A đang giữ read lock xung đột.

<details>
<summary>Code</summary>

```c
/* compat.c: which SQLite lock level a second process can get, given the
 * level a first process holds (SQLite 3.53.4, journal_mode=DELETE).
 *
 * Process A reaches UNLOCKED, SHARED, RESERVED, PENDING or EXCLUSIVE through
 * SQL. Process B (busy timeout 0) then asks for SHARED (a SELECT), RESERVED
 * (BEGIN IMMEDIATE) or EXCLUSIVE (BEGIN EXCLUSIVE). For the PENDING row a
 * third process C holds SHARED in an open read transaction. Each cell runs
 * RUNS times, every run on a fresh shop.db in fresh processes.
 * Per cell the program prints B's result, B's and A's lock level after the
 * attempt (SQLITE_FCNTL_LOCKSTATE), and every fcntl() lock call B made during
 * the attempt (and A while taking its level), recorded by replacing the
 * "fcntl" system call of the unix VFS. For a refused fcntl(F_SETLK) the
 * recorder asks the kernel (F_GETLK) which role holds the conflicting lock.
 * P, R, S name SQLite's PENDING byte, RESERVED byte and SHARED range.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall compat.c sqlite3.o -lm -o compat && ./compat
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

#define RUNS 5
#define DB "shop.db"
#define P_BYTE 0x40000000L /* PENDING_BYTE */
#define R_BYTE (P_BYTE + 1) /* RESERVED_BYTE */
#define S_FIRST (P_BYTE + 2) /* SHARED_FIRST */
#define S_SIZE 510L /* SHARED_SIZE */

enum { ROW_UNLOCKED, ROW_SHARED, ROW_RESERVED, ROW_PENDING, ROW_EXCLUSIVE };
static const char *row_name[] = {"UNLOCKED", "SHARED", "RESERVED", "PENDING",
                                 "EXCLUSIVE"};
static const char *col_name[] = {"SHARED", "RESERVED", "EXCLUSIVE"};
static const char *col_sql[] = {"SELECT count(*) FROM orders",
                                "BEGIN IMMEDIATE", "BEGIN EXCLUSIVE"};
static const char *lvl_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                 "EXCLUSIVE"};

struct reply {
  int rc, ext, lvl, ac;
  char msg[64];
  char text[400];
};

struct chan {
  pid_t pid;
  int cmd_w, ack_r;
};

static pid_t pid_a, pid_c; /* fork order C, A, B: A knows C, B knows both */

/* ---------- small helpers ---------- */

static int lock_state(sqlite3 *db) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  return lvl;
}

static const char *role_of(pid_t pid) {
  if (pid == pid_a) return "A";
  if (pid == pid_c) return "C";
  return "?";
}

static const char *range_name(long start, long len) {
  static char buf[48];
  if (start == P_BYTE && len == 1) return "P";
  if (start == R_BYTE && len == 1) return "R";
  if (start == S_FIRST && len == S_SIZE) return "S";
  if (start == P_BYTE && len == 2) return "P+R";
  if (start == 0 && len == 0) return "whole file";
  snprintf(buf, sizeof buf, "%ld+%ld", start, len);
  return buf;
}

static const char *type_name(int type) {
  if (type == F_RDLCK) return "RD";
  if (type == F_WRLCK) return "WR";
  return "UN";
}

/* ---------- fcntl recorder installed in B ---------- */

static sqlite3_syscall_ptr real_fcntl;
static int rec_on;
static char rec_buf[400];

static void rec_add(const char *s) {
  size_t n = strlen(rec_buf);
  snprintf(rec_buf + n, sizeof rec_buf - n, "%s%s", n ? ", " : "", s);
}

/* Every osFcntl() call in os_unix.c passes exactly one extra argument (a
 * struct flock pointer, or an int for F_GETFD/F_SETFD); on x86-64 both travel
 * in one register, so reading it as a pointer passes it on unchanged. */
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
  char tok[96];
  struct flock *got = arg;
  if (cmd == F_GETLK) {
    snprintf(tok, sizeof tok, "GETLK %s %s: %s%s",
             type_name(want.l_type), range_name(want.l_start, want.l_len),
             got->l_type == F_UNLCK ? "free" : role_of(got->l_pid),
             got->l_type == F_UNLCK ? "" : (got->l_type == F_WRLCK ? " WR"
                                                                   : " RD"));
  } else if (rc == 0) {
    snprintf(tok, sizeof tok, "%s %s", type_name(want.l_type),
             range_name(want.l_start, want.l_len));
  } else {
    struct flock q = want;
    f(fd, F_GETLK, &q);
    snprintf(tok, sizeof tok, "%s %s=%s (held by %s %s)",
             type_name(want.l_type), range_name(want.l_start, want.l_len),
             err == EAGAIN ? "EAGAIN" : strerror(err), role_of(q.l_pid),
             type_name(q.l_type));
  }
  rec_add(tok);
  errno = err;
  return rc;
}

static void install_recorder(void) {
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  real_fcntl = vfs->xGetSystemCall(vfs, "fcntl");
  vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)rec_fcntl);
}

/* ---------- pipes between parent and roles ---------- */

static char get_cmd(int fd) {
  char c = 'x';
  if (read(fd, &c, 1) != 1) c = 'x';
  return c;
}

static void put_reply(int fd, const struct reply *r) {
  if (write(fd, r, sizeof *r) != (ssize_t)sizeof *r) _exit(2);
}

static struct reply ask(struct chan *ch, char cmd) {
  struct reply r;
  if (write(ch->cmd_w, &cmd, 1) != 1) exit(2);
  if (read(ch->ack_r, &r, sizeof r) != (ssize_t)sizeof r) exit(2);
  return r;
}

static void fill(struct reply *r, sqlite3 *db, int rc) {
  r->rc = rc;
  r->ext = sqlite3_extended_errcode(db);
  snprintf(r->msg, sizeof r->msg, "%s", sqlite3_errmsg(db));
  r->lvl = lock_state(db);
  r->ac = sqlite3_get_autocommit(db);
}

static sqlite3 *open_db(void) {
  sqlite3 *db;
  if (sqlite3_open(DB, &db) != SQLITE_OK) _exit(3);
  sqlite3_busy_timeout(db, 0);
  return db;
}

static void close_db(sqlite3 *db) {
  if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", 0, 0, 0);
  sqlite3_close(db);
}

static int sum_cb(void *p, int n, char **v, char **names) {
  snprintf(p, 32, "%s", v[0] ? v[0] : "NULL");
  return 0;
}

/* ---------- roles ---------- */

static void role_a(int row, int in, int out) {
  install_recorder();
  sqlite3 *db = open_db();
  static const char *sql[] = {
      NULL,
      "BEGIN; SELECT count(*) FROM orders;",
      "BEGIN; UPDATE orders SET amount = amount + 1 WHERE id = 1;",
      "BEGIN; UPDATE orders SET amount = amount + 1 WHERE id = 1; COMMIT;",
      "BEGIN EXCLUSIVE;"};
  for (;;) {
    char c = get_cmd(in);
    struct reply r = {0};
    int rc = SQLITE_OK;
    if (c == 'g' && sql[row]) {
      rec_buf[0] = 0;
      rec_on = 1;
      rc = sqlite3_exec(db, sql[row], 0, 0, 0);
      rec_on = 0;
      snprintf(r.text, sizeof r.text, "%s", rec_buf);
    }
    fill(&r, db, rc);
    put_reply(out, &r);
    if (c == 'x') break;
  }
  close_db(db);
  _exit(0);
}

static void role_c(int in, int out) {
  sqlite3 *db = open_db();
  for (;;) {
    char c = get_cmd(in);
    struct reply r = {0};
    int rc = SQLITE_OK;
    if (c == 'g')
      rc = sqlite3_exec(db, "BEGIN; SELECT sum(amount) FROM orders;", sum_cb,
                        r.text, 0);
    if (c == 'r')
      rc = sqlite3_exec(db, "SELECT sum(amount) FROM orders;", sum_cb, r.text,
                        0);
    fill(&r, db, rc);
    put_reply(out, &r);
    if (c == 'x') break;
  }
  close_db(db);
  _exit(0);
}

static void role_b(int col, int in, int out) {
  install_recorder();
  sqlite3 *db = open_db();
  sqlite3_stmt *st = NULL;
  for (;;) {
    char c = get_cmd(in);
    struct reply r = {0};
    int rc = SQLITE_OK;
    if (c == 'p') rc = sqlite3_prepare_v2(db, col_sql[col], -1, &st, 0);
    if (c == 't') {
      rec_buf[0] = 0;
      rec_on = 1;
      rc = sqlite3_step(st);
      rec_on = 0;
      snprintf(r.text, sizeof r.text, "%s", rec_buf);
    }
    fill(&r, db, rc);
    put_reply(out, &r);
    if (c == 'x') break;
  }
  sqlite3_finalize(st);
  close_db(db);
  _exit(0);
}

static struct chan spawn(int role, int row, int col) {
  int cmd[2], ack[2];
  if (pipe(cmd) || pipe(ack)) exit(2);
  struct chan ch;
  ch.pid = fork();
  if (ch.pid == 0) {
    close(cmd[1]);
    close(ack[0]);
    if (role == 'A') role_a(row, cmd[0], ack[1]);
    if (role == 'B') role_b(col, cmd[0], ack[1]);
    role_c(cmd[0], ack[1]);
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
  sqlite3 *db;
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               "PRAGMA journal_mode=DELETE;"
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
               " amount INTEGER);"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
               " WHERE i<300)"
               " INSERT INTO orders(customer, amount)"
               " SELECT printf('customer-%03d', i % 40), 10 + (i * 37) % 490"
               " FROM n;",
               0, 0, 0);
  sqlite3_close(db);
}

/* ---------- /proc/locks lines of shop.db, roles instead of PIDs ---------- */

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

static void print_proc_locks(void) {
  struct stat sb;
  stat(DB, &sb);
  FILE *f = fopen("/proc/locks", "r");
  char line[256];
  struct plock pl[16];
  int n = 0;
  while (f && fgets(line, sizeof line, f) && n < 16) {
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
  printf("  /proc/locks:");
  if (n == 0) printf(" none");
  for (int i = 0; i < n; i++)
    printf("%s %s %s %ld-%s", i ? ";" : "", pl[i].role, pl[i].type,
           pl[i].start, pl[i].end);
  printf("\n");
}

/* ---------- outcome counting ---------- */

struct tally {
  int n;
  char key[RUNS * 3][1024];
  int cnt[RUNS * 3];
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

static const char *lvl_str(int lvl) {
  static char buf[4][24];
  static int k;
  k = (k + 1) % 4;
  snprintf(buf[k], sizeof buf[k], "%d %s", lvl,
           lvl >= 0 && lvl <= 4 ? lvl_name[lvl] : "?");
  return buf[k];
}

int main(void) {
  printf("shop.db: 300 orders, journal_mode=DELETE, busy timeout 0 ms, "
         "%d runs per cell\n",
         RUNS);
  printf("lock bytes: P=%ld (PENDING), R=%ld (RESERVED), S=%ld-%ld (SHARED)\n",
         P_BYTE, R_BYTE, S_FIRST, S_FIRST + S_SIZE - 1);
  for (int row = 0; row < 5; row++) {
    struct tally a_tal = {0}, b_pre = {0}, c_tal = {0};
    struct tally cell[3];
    memset(cell, 0, sizeof cell);
    int printed_locks = 0;
    for (int col = 0; col < 3; col++) {
      for (int run = 0; run < RUNS; run++) {
        make_db();
        struct chan c = {0};
        pid_c = -1;
        if (row == ROW_PENDING) {
          c = spawn('C', row, col);
          pid_c = c.pid;
        }
        struct chan a = spawn('A', row, col);
        pid_a = a.pid;
        struct chan b = spawn('B', row, col);
        char key[1024];

        struct reply rb = ask(&b, 'p');
        snprintf(key, sizeof key, "%s", lvl_str(rb.lvl));
        count(&b_pre, key);

        struct reply rc1 = {0};
        if (row == ROW_PENDING) rc1 = ask(&c, 'g');
        struct reply ra = ask(&a, 'g');
        snprintf(key, sizeof key,
                 "A LOCKSTATE %s, autocommit %d, journal %s, rc %d",
                 lvl_str(ra.lvl), ra.ac,
                 access(DB "-journal", F_OK) == 0 ? "yes" : "no", ra.rc);
        if (ra.rc) {
          size_t m = strlen(key);
          snprintf(key + m, sizeof key - m, " \"%s\"", ra.msg);
        }
        if (row == ROW_PENDING) {
          size_t m = strlen(key);
          snprintf(key + m, sizeof key - m, "; C LOCKSTATE %s",
                   lvl_str(rc1.lvl));
        }
        if (ra.text[0]) {
          size_t m = strlen(key);
          snprintf(key + m, sizeof key - m, "\n      A fcntl: %s", ra.text);
        }
        count(&a_tal, key);
        if (!printed_locks) {
          printf("A holds %s:\n", row_name[row]);
          print_proc_locks();
          printed_locks = 1;
        }

        rb = ask(&b, 't');
        struct reply ra2 = ask(&a, 'q');
        snprintf(key, sizeof key,
                 "rc %d ext %d \"%s\", B %s, A %s\n      B fcntl: %s", rb.rc,
                 rb.ext, rb.msg, lvl_str(rb.lvl), lvl_str(ra2.lvl), rb.text);
        count(&cell[col], key);

        if (row == ROW_PENDING) {
          struct reply rc2 = ask(&c, 'r');
          snprintf(key, sizeof key,
                   "C SELECT sum(amount) again: rc %d, sum %s (first read %s),"
                   " C %s, autocommit %d",
                   rc2.rc, rc2.text, rc1.text, lvl_str(rc2.lvl), rc2.ac);
          count(&c_tal, key);
        }
        finish(&b);
        if (row == ROW_PENDING) finish(&c);
        finish(&a);
      }
    }
    for (int i = 0; i < a_tal.n; i++)
      printf("  %s  [%d/%d]\n", a_tal.key[i], a_tal.cnt[i], 3 * RUNS);
    for (int i = 0; i < b_pre.n; i++)
      printf("  B LOCKSTATE after prepare: %s  [%d/%d]\n", b_pre.key[i],
             b_pre.cnt[i], 3 * RUNS);
    for (int col = 0; col < 3; col++)
      for (int i = 0; i < cell[col].n; i++)
        printf("  B %-9s [%d/%d] %s\n", col_name[col], cell[col].cnt[i], RUNS,
               cell[col].key[i]);
    for (int i = 0; i < c_tal.n; i++)
      printf("  %s  [%d/%d]\n", c_tal.key[i], c_tal.cnt[i], 3 * RUNS);
  }
  unlink(DB);
  unlink(DB "-journal");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall compat.c sqlite3.o -lm -o compat && ./compat
# -> shop.db: 300 orders, journal_mode=DELETE, busy timeout 0 ms, 5 runs per cell
# -> lock bytes: P=1073741824 (PENDING), R=1073741825 (RESERVED), S=1073741826-1073742335 (SHARED)
# -> A holds UNLOCKED:
# ->   /proc/locks: none
# ->   A LOCKSTATE 0 NONE, autocommit 1, journal no, rc 0  [15/15]
# ->   B LOCKSTATE after prepare: 0 NONE  [15/15]
# ->   B SHARED    [5/5] rc 100 ext 100 "another row available", B 1 SHARED, A 0 NONE
# ->       B fcntl: RD P, RD S, UN P
# ->   B RESERVED  [5/5] rc 101 ext 101 "no more rows available", B 2 RESERVED, A 0 NONE
# ->       B fcntl: RD P, RD S, UN P, WR R
# ->   B EXCLUSIVE [5/5] rc 101 ext 101 "no more rows available", B 4 EXCLUSIVE, A 0 NONE
# ->       B fcntl: RD P, RD S, UN P, WR R, WR P, WR S
# -> A holds SHARED:
# ->   /proc/locks: A READ 1073741826-1073742335
# ->   A LOCKSTATE 1 SHARED, autocommit 0, journal no, rc 0
# ->       A fcntl: RD P, RD S, UN P, UN whole file, RD P, RD S, UN P  [15/15]
# ->   B LOCKSTATE after prepare: 0 NONE  [15/15]
# ->   B SHARED    [5/5] rc 100 ext 100 "another row available", B 1 SHARED, A 1 SHARED
# ->       B fcntl: RD P, RD S, UN P
# ->   B RESERVED  [5/5] rc 101 ext 101 "no more rows available", B 2 RESERVED, A 1 SHARED
# ->       B fcntl: RD P, RD S, UN P, WR R
# ->   B EXCLUSIVE [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 1 SHARED
# ->       B fcntl: RD P, RD S, UN P, WR R, WR P, WR S=EAGAIN (held by A RD), RD S, UN P+R, UN whole file
# -> A holds RESERVED:
# ->   /proc/locks: A WRITE 1073741825-1073741825; A READ 1073741826-1073742335
# ->   A LOCKSTATE 2 RESERVED, autocommit 0, journal yes, rc 0
# ->       A fcntl: RD P, RD S, UN P, UN whole file, RD P, RD S, UN P, WR R  [15/15]
# ->   B LOCKSTATE after prepare: 0 NONE  [15/15]
# ->   B SHARED    [5/5] rc 100 ext 100 "another row available", B 1 SHARED, A 2 RESERVED
# ->       B fcntl: RD P, RD S, UN P, GETLK WR R: A WR
# ->   B RESERVED  [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 2 RESERVED
# ->       B fcntl: RD P, RD S, UN P, GETLK WR R: A WR, WR R=EAGAIN (held by A WR), UN whole file
# ->   B EXCLUSIVE [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 2 RESERVED
# ->       B fcntl: RD P, RD S, UN P, GETLK WR R: A WR, WR R=EAGAIN (held by A WR), UN whole file
# -> A holds PENDING:
# ->   /proc/locks: A WRITE 1073741824-1073741825; A READ 1073741826-1073742335; C READ 1073741826-1073742335
# ->   A LOCKSTATE 3 PENDING, autocommit 0, journal yes, rc 5 "database is locked"; C LOCKSTATE 1 SHARED
# ->       A fcntl: RD P, RD S, UN P, UN whole file, RD P, RD S, UN P, WR R, WR P, WR S=EAGAIN (held by C RD)  [15/15]
# ->   B LOCKSTATE after prepare: 0 NONE  [15/15]
# ->   B SHARED    [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 3 PENDING
# ->       B fcntl: RD P=EAGAIN (held by A WR)
# ->   B RESERVED  [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 3 PENDING
# ->       B fcntl: RD P=EAGAIN (held by A WR)
# ->   B EXCLUSIVE [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 3 PENDING
# ->       B fcntl: RD P=EAGAIN (held by A WR)
# ->   C SELECT sum(amount) again: rc 0, sum 75660 (first read 75660), C 1 SHARED, autocommit 0  [15/15]
# -> A holds EXCLUSIVE:
# ->   /proc/locks: A WRITE 1073741824-1073742335
# ->   A LOCKSTATE 4 EXCLUSIVE, autocommit 0, journal no, rc 0
# ->       A fcntl: RD P, RD S, UN P, WR R, WR P, WR S  [15/15]
# ->   B LOCKSTATE after prepare: 0 NONE  [15/15]
# ->   B SHARED    [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 4 EXCLUSIVE
# ->       B fcntl: RD P=EAGAIN (held by A WR)
# ->   B RESERVED  [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 4 EXCLUSIVE
# ->       B fcntl: RD P=EAGAIN (held by A WR)
# ->   B EXCLUSIVE [5/5] rc 5 ext 5 "database is locked", B 0 NONE, A 4 EXCLUSIVE
# ->       B fcntl: RD P=EAGAIN (held by A WR)
```

</details>

Cả 15 ô ra cùng một kết quả ở 5 trên 5 lần chạy. Kết quả không ngẫu nhiên: unix VFS lấy lock bằng `F_SETLK`, lời gọi không chờ ([`os_unix.c` dòng 1731-1735](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1731-L1735)), và thứ tự giữa các process đã cố định. Gộp lại thành bảng, mỗi ô ghi kết quả và lời gọi `fcntl()` đầu tiên bị từ chối:

<div align="center">

| A giữ | B xin SHARED | B xin RESERVED | B xin EXCLUSIVE |
|:---|:---:|:---:|:---:|
| UNLOCKED | ok | ok | ok |
| SHARED | ok | ok | `SQLITE_BUSY` ở `WR S` |
| RESERVED | ok | `SQLITE_BUSY` ở `WR R` | `SQLITE_BUSY` ở `WR R` |
| PENDING | `SQLITE_BUSY` ở `RD P` | `SQLITE_BUSY` ở `RD P` | `SQLITE_BUSY` ở `RD P` |
| EXCLUSIVE | `SQLITE_BUSY` ở `RD P` | `SQLITE_BUSY` ở `RD P` | `SQLITE_BUSY` ở `RD P` |

</div>

Mỗi ô `SQLITE_BUSY` đi kèm một lời gọi `fcntl()` bị từ chối, và lời gọi đó giải thích ô:

- **A giữ SHARED.** B đọc và lên RESERVED được, vì hai read lock không xung đột và R nằm ngoài S. `BEGIN EXCLUSIVE` của B lấy được write lock trên R và P, rồi hỏng ở write lock trên S, vì A giữ read lock trên S. Reader chặn writer ghi file database, nhưng không chặn writer chuẩn bị ghi.
- **A giữ RESERVED.** B vẫn đọc được. Trace của B có thêm `GETLK WR R: A WR`: file `-journal` của A đang tồn tại, nên B hỏi kernel ai giữ write lock trên R để biết journal có phải hot journal không (mục 5.2). A giữ, nên journal không hot. `BEGIN IMMEDIATE` và `BEGIN EXCLUSIVE` của B hỏng ở cùng lời gọi `WR R`, vì đường lên EXCLUSIVE phải qua RESERVED ([`pager.c` dòng 6002-6005](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002-L6005)).
- **A giữ PENDING hay EXCLUSIVE.** Mọi yêu cầu của B hỏng ngay ở lời gọi đầu tiên, read lock trên P, vì A giữ write lock trên P. Ở hàng PENDING, bên từ chối B là A, không phải C: B không bao giờ đi tới S, nơi duy nhất C giữ lock. C đã có SHARED từ trước, nên lần đọc thứ hai trong transaction của C vẫn chạy và ra cùng tổng 75660. Đó là cách PENDING chống writer bị bỏ đói (writer starvation): *"The PENDING lock allows existing readers to continue but prevents new readers from connecting to the database."* ([lockingv3 mục 5.1](https://www.sqlite.org/lockingv3.html#writer_starvation)).

> Yêu cầu bị từ chối không để lại lock nào. Sau mọi ô `SQLITE_BUSY`, B về UNLOCKED (`B 0 NONE`), kể cả `BEGIN EXCLUSIVE` đã đi qua PENDING trong chốc lát. Ngược lại, A với `COMMIT` bị từ chối ở lại PENDING, và mọi reader mới bị chặn cho tới khi A `COMMIT` lại hay `ROLLBACK`.

Hai kết cục khác nhau vì B chưa có transaction nào, còn A đang ở giữa transaction ghi. Khi `BEGIN` hỏng, btree gọi `unlockBtreeIfUnused()` ([`btree.c` dòng 3729-3732](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3729-L3732)), và pager bỏ lock của B. Các lời gọi unlock in sau lời gọi bị từ chối cho thấy B đã lên tới mức nào. Ở hàng SHARED, B đã có RESERVED, nên pager hạ về SHARED trước bằng `RD S, UN P+R` ([`pager.c` dòng 2174](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2174)), rồi unlock cả file bằng `UN whole file` ([`pager.c` dòng 1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1902)). Ở hàng RESERVED, B mới có SHARED, nên chỉ còn `UN whole file`. Ở hàng PENDING và EXCLUSIVE, B chưa giữ byte nào, nên không có lời gọi unlock nào.

Với A, `COMMIT` là một statement chỉ đọc, nên `sqlite3VdbeHalt()` trả `SQLITE_BUSY` mà không rollback ([`vdbeaux.c` dòng 3423-3425](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3423-L3425)). Opcode `OP_AutoCommit` đặt lại cờ autocommit như trước `COMMIT` ([`vdbe.c` dòng 4042-4046](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4042-L4046)), nên output in `autocommit 0`. Tài liệu gọi PENDING là *"temporary stepping stone"*, nhưng mức này chỉ tạm khi ứng dụng gọi lại `COMMIT` hay `ROLLBACK`.

Các dòng `/proc/locks` cho thấy lock mà kernel thật sự giữ ở mỗi mức. Các lab in mỗi dòng ở dạng gọn: tên process thay cho PID, loại lock (`READ` hay `WRITE`) và khoảng byte. Cách đọc mọi cột của một dòng `/proc/locks` có ở [named_mutex.md mục 4.1](../../../../multithread/mutex/types/named_mutex/named_mutex.md#41-tên-trong-devshm-và-trên-file). SHARED là một read lock 1073741826-1073742335, đúng vùng S. RESERVED thêm write lock 1073741825, tức R. Ở PENDING, write lock trên P và R hiện thành một dòng 1073741824-1073741825. Ở EXCLUSIVE, cả 512 byte hiện thành một dòng write lock. Kernel gộp các vùng kề nhau cùng loại của một process, mục 3.2 chỉ ra quy tắc đó.

### 2.2. Các bước chuyển

Không phải cặp mức nào cũng chuyển được cho nhau. Hình dưới là các bước chuyển mà `unixLock()` và `posixUnlock()` cho phép, cùng POSIX lock của mỗi mức:

<p align="center">
  <img src="images/lock_states.svg" alt="Năm mức UNLOCKED, SHARED, RESERVED, PENDING, EXCLUSIVE xếp hàng ngang. Mũi tên liền đi lên: đọc lần đầu, ghi lần đầu, commit hay spill, reader cũ đã xong. Một cung từ SHARED thẳng tới EXCLUSIVE cho rollback hot journal. Mũi tên đứt từ RESERVED, PENDING, EXCLUSIVE hạ về SHARED, rồi từ SHARED về UNLOCKED">
</p>

Comment đầu `unixLock()` liệt kê đúng năm bước đi lên, với PENDING trong ngoặc vì nó là bước chen giữa ([`os_unix.c` dòng 1854-1861](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1854-L1861)):

```c
**    UNLOCKED -> SHARED
**    SHARED -> RESERVED
**    SHARED -> EXCLUSIVE
**    RESERVED -> (PENDING) -> EXCLUSIVE
**    PENDING -> EXCLUSIVE
```

Ba assert ngay sau đó buộc thứ tự này ([`os_unix.c` dòng 1929-1936](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1929-L1936)):

```c
  /* Make sure the locking sequence is correct.
  **  (1) We never move from unlocked to anything higher than shared lock.
  **  (2) SQLite never explicitly requests a pending lock.
  **  (3) A shared lock is always held when a reserve lock is requested.
  */
```

Từ chart và assert, rút ra năm quy tắc:

1. **UNLOCKED chỉ lên SHARED.** Mọi transaction, kể cả `BEGIN EXCLUSIVE`, bắt đầu bằng SHARED. Đó là lý do mọi ô của hàng PENDING và EXCLUSIVE ở mục 2.1 hỏng ngay ở `RD P`.
2. **Không ai xin PENDING trực tiếp.** PENDING chỉ xuất hiện khi connection đang RESERVED xin EXCLUSIVE. `unixLock()` lấy write lock trên P, ghi `eFileLock = PENDING_LOCK`, rồi mới xin write lock trên S ([`os_unix.c` dòng 1975-1990](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1990)). Xin S thất bại thì connection ở lại PENDING.
3. **RESERVED chỉ xin được khi đang SHARED.** Btree lấy SHARED rồi đọc page 1 mỗi khi mở transaction, kể cả transaction ghi ([`btree.c` dòng 3290-3292](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3290-L3292)).
4. **SHARED lên thẳng EXCLUSIVE chỉ khi rollback hot journal.** Pager tránh RESERVED trên đường này, vì process khác thấy RESERVED sẽ tưởng journal không còn hot ([`pager.c` dòng 5339-5354](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5339-L5354)). Đường này cũng không qua PENDING, vì `unixLock()` chỉ lấy P khi xin SHARED hay khi xin EXCLUSIVE từ RESERVED ([`os_unix.c` dòng 1975-1977](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1977)). Tài liệu locking mục 4.1 ghi *"Acquire a PENDING lock then an EXCLUSIVE lock"*, nhưng trace ở mục 3.2 không có lời gọi nào trên P.
5. **Hạ mức chỉ về SHARED hay UNLOCKED.** `posixUnlock()` chỉ nhận hai mức đích này ([`os_unix.c` dòng 2112-2113](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2112-L2113)). Transaction ghi ở rollback journal kết thúc bằng hai bước: pager hạ về SHARED ([`pager.c` dòng 2174](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2174)), rồi về UNLOCKED khi connection không còn transaction ([`pager.c` dòng 1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1902)).

Bước nào được chờ bằng busy handler, bước nào trả `SQLITE_BUSY` ngay, nằm ở mục 6.1.

## 3. Byte lock trên file database

### 3.1. Vị trí byte lock và lock-byte page

Ba vùng P, R, S nằm ở offset cố định quanh 1 GiB của file database ([`os.h` dòng 159-166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h#L159-L166)):

```c
#ifdef SQLITE_OMIT_WSD
# define PENDING_BYTE     (0x40000000)
#else
# define PENDING_BYTE      sqlite3PendingByte
#endif
#define RESERVED_BYTE     (PENDING_BYTE+1)
#define SHARED_FIRST      (PENDING_BYTE+2)
#define SHARED_SIZE       510
```

Bản build thường đọc biến `sqlite3PendingByte`, khởi tạo bằng `0x40000000` ([`global.c` dòng 350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L350)). Biến này chỉ để test dời byte lock xuống thấp, và comment bên trên cảnh báo: *"Changing the pending byte to any value other than 0x40000000 results in an incompatible database file format!"* ([`global.c` dòng 344-345](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c#L344-L345)). Vậy P là byte $\text{0x40000000} = 1073741824$, R là byte 1073741825, S là các byte 1073741826 tới $1073741826 + 510 - 1 = 1073742335$. Cả ba vùng chiếm $2 + 510 = 512$ byte.

Vị trí này đến từ Windows. Comment trong `os.h` giải thích ([`os.h` dòng 143-146](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h#L143-L146)): *"Locking in windows is manditory. For this reason, we cannot store actual data in the bytes used for locking. The pager never allocates the pages involved in locking therefore. SHARED_SIZE is selected so that all locks will fit on a single page even at the minimum page size."* Trên Windows, byte đang bị lock thì process khác không đọc ghi được, nên byte lock không thể chứa dữ liệu. 512 byte vừa đúng page size nhỏ nhất, nên mọi byte lock luôn nằm gọn trong một page. Trang đó gọi là lock-byte page. Trên Linux, lock của `fcntl()` là advisory: *"Advisory locks are not enforced and are useful only between cooperating processes."* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html)). Nhưng file format chung cho mọi hệ điều hành, nên lock-byte page vẫn còn: *"the lock-byte page is not really needed any more, but is retained for backwards compatibility"* ([fileformat2 mục 1.4](https://www.sqlite.org/fileformat2.html#the_lock_byte_page)).

Số page của lock-byte page là `PENDING_BYTE_PAGE` ([`btreeInt.h` dòng 606-609](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L606-L609)):

```c
/* 
** The database page the PENDING_BYTE occupies. This page is never used.
*/
#define PENDING_BYTE_PAGE(pBt)  ((Pgno)((PENDING_BYTE/((pBt)->pageSize))+1))
```

Với page size 4096, đó là page $1073741824 / 4096 + 1 = 262145$. Với page size 65536, đó là page $1073741824 / 65536 + 1 = 16385$. File không lớn hơn 1073741824 byte thì không có page này: *"A database file that is less than or equal to 1073741824 bytes in size contains no lock-byte page."* ([fileformat2 mục 1.4](https://www.sqlite.org/fileformat2.html#the_lock_byte_page)). Khi đó P, R, S nằm sau cuối file, và lock vẫn đặt được. POSIX lock khoá một khoảng offset, không cần byte tồn tại: *"Bytes past the end of the file may be locked, but not bytes before the start of the file."* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html#Advisory_record_locking)). Ở lab của mục 3.2, `shop.db` chỉ có 16384 byte, và mọi lock vẫn nằm ở offset 1 GiB.

Script dưới đây kiểm rằng SQLite thật sự bỏ trống lock-byte page. Nó nạp 1100 dòng, mỗi dòng một blob ngẫu nhiên 1 MiB, vào bảng `files` của `archive.db` bằng CLI `sqlite3`, và ghi mọi lời gọi `pwrite64` bằng `strace`. Sau đó nó đo bằng bốn cách: `PRAGMA page_count` và kích thước file, virtual table `dbstat` (mỗi page thuộc b-tree hay chuỗi overflow nào), `PRAGMA integrity_check`, và đọc thẳng byte của file bằng Python. Script chạy hai lần, với page size 4096 rồi 65536.

<details>
<summary>Code</summary>

```bash
#!/usr/bin/env bash
# Shows that SQLite 3.53.4 never stores anything in the lock-byte page
# (file offsets 1073741824..1073742335) of a database larger than 1 GiB:
# no b-tree, overflow or freelist page has that number, the overflow chain
# that runs across it jumps over it, and the bytes there stay zero.
# Every pwrite64 of the CLI is logged with strace while the data goes in.
# Needs the sqlite3 CLI 3.53.4 (built with --enable-dbstat) first on PATH.
# Run: bash lockpage.sh 4096    (or 65536 for 64 KiB pages)
set -eu
ps=$1
db=archive.db
rm -f "$db" writes.log

echo "sqlite3 $(sqlite3 -version | cut -d' ' -f1), filesystem $(stat -f -c %T .)"
lock=$(( 1073741824 / ps + 1 ))
echo "lock-byte page = 1073741824 / $ps + 1 = $lock"
echo "lock bytes (os.h): PENDING_BYTE $((0x40000000)), RESERVED_BYTE $((0x40000000 + 1)), SHARED_FIRST $((0x40000000 + 2)) .. $((0x40000000 + 2 + 510 - 1))"
echo "page $lock covers bytes $(( (lock - 1) * ps )) .. $(( lock * ps - 1 ))"

# 1100 files of 1 MiB random data, about 1.08 GiB of payload;
# every pwrite64 of the CLI is logged to writes.log
strace -e trace=pwrite64 -s 0 -o writes.log sqlite3 "$db" >/dev/null <<SQL
.dbconfig defensive off
PRAGMA page_size=$ps;
PRAGMA journal_mode=OFF;
PRAGMA synchronous=OFF;
CREATE TABLE files(id INTEGER PRIMARY KEY, name TEXT, content BLOB);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1100)
INSERT INTO files(name, content)
  SELECT printf('scan_%04d.bin', i), randomblob(1048576) FROM n;
SQL

echo "--- size"
sqlite3 "$db" <<SQL
.mode line
SELECT (SELECT page_size FROM pragma_page_size) AS page_size,
       (SELECT page_count FROM pragma_page_count) AS page_count,
       (SELECT freelist_count FROM pragma_freelist_count) AS freelist_count,
       (SELECT page_size FROM pragma_page_size)
         * (SELECT page_count FROM pragma_page_count) AS size_by_header;
SQL
echo "file size = $(stat -c %s "$db")"

echo "--- pwrite64 calls while filling the database"
python3 -I - "$ps" "$lock" <<'PY'
import re, sys
from collections import Counter
ps, lock = int(sys.argv[1]), int(sys.argv[2])
lo, hi = (lock - 1) * ps, lock * ps
calls = []
for line in open("writes.log"):
    m = re.search(r"^pwrite64\(\d+, .*, (\d+), (\d+)\)\s+= \d+$", line)
    if m:
        calls.append((int(m[1]), int(m[2])))
sizes = Counter(size for size, _ in calls)
pages = Counter(off // ps + 1 for _, off in calls)
hit = sum(off < hi and off + size > lo for size, off in calls)
print(f"pwrite64 calls: {len(calls)}, sizes: {dict(sizes)}")
print(f"distinct pages written: {len(pages)}, highest: {max(pages)}, "
      f"written more than once: {sorted(p for p, k in pages.items() if k > 1)}")
print(f"calls overlapping bytes {lo}..{hi - 1}: {hit}")
print(f"page {lock - 1} written: {pages[lock - 1]}, page {lock}: {pages[lock]}, "
      f"page {lock + 1}: {pages[lock + 1]}")
PY

echo "--- dbstat around the lock-byte page"
# overflow chain prefix of the page just before the lock-byte page
chain=$(sqlite3 "$db" "SELECT substr(path, 1, instr(path, '+'))
  FROM dbstat WHERE pageno = $lock - 1")
sqlite3 "$db" <<SQL
.mode list
.headers on
SELECT pageno, name, pagetype, path FROM dbstat
 WHERE pageno BETWEEN $lock - 1 AND $lock + 1 ORDER BY pageno;
.headers off
SELECT 'chain ' || '$chain' || '*: ' || count(*) || ' pages, pageno '
       || min(pageno) || '..' || max(pageno) || ' (span '
       || (max(pageno) - min(pageno) + 1) || ')'
  FROM dbstat WHERE substr(path, 1, length('$chain')) = '$chain';
SELECT 'pages by type: ' || group_concat(t, ', ') FROM
  (SELECT pagetype || ' ' || count(*) AS t FROM dbstat
    GROUP BY pagetype ORDER BY pagetype);
SELECT 'dbstat rows = ' || count(*) || ', distinct pages = '
       || count(DISTINCT pageno) FROM dbstat;
SELECT 'pages in 1..page_count not in dbstat:';
WITH RECURSIVE p(n) AS (
  SELECT 1 UNION ALL SELECT n + 1 FROM p
   WHERE n < (SELECT page_count FROM pragma_page_count))
SELECT '  ' || n FROM p WHERE n NOT IN (SELECT pageno FROM dbstat);
SELECT 'integrity_check: ' || integrity_check FROM pragma_integrity_check;
SQL

echo "--- raw bytes"
python3 -I - "$db" "$ps" "$lock" <<'PY'
import os, sys
db, ps, lock = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
fd = os.open(db, os.O_RDONLY)
def page(n):
    return os.pread(fd, ps, (n - 1) * ps)
for n in (lock - 1, lock, lock + 1):
    b = page(n)
    nz = sum(1 for x in b if x)
    print(f"page {n}: first 4 bytes {b[:4].hex()} "
          f"(as next-overflow pgno {int.from_bytes(b[:4], 'big')}), "
          f"nonzero bytes {nz} of {len(b)}")
off = (lock - 1) * ps
print(f"lseek(SEEK_DATA, {off}) = {os.lseek(fd, off, os.SEEK_DATA)}")
print(f"lseek(SEEK_HOLE, {off}) = {os.lseek(fd, off, os.SEEK_HOLE)}")
print(f"file size              = {os.fstat(fd).st_size}")
os.close(fd)
PY

rm -f "$db" writes.log
echo "--- removed $db and writes.log"
```

</details>

<details>
<summary>Output</summary>

```bash
bash lockpage.sh 4096
# -> sqlite3 3.53.4, filesystem zfs
# -> lock-byte page = 1073741824 / 4096 + 1 = 262145
# -> lock bytes (os.h): PENDING_BYTE 1073741824, RESERVED_BYTE 1073741825, SHARED_FIRST 1073741826 .. 1073742335
# -> page 262145 covers bytes 1073741824 .. 1073745919
# -> --- size
# ->      page_size: 4096
# ->     page_count: 281970
# -> freelist_count: 0
# -> size_by_header: 1154949120
# -> file size = 1154949120
# -> --- pwrite64 calls while filling the database
# -> pwrite64 calls: 281971, sizes: {4096: 281971}
# -> distinct pages written: 281969, highest: 281970, written more than once: [1, 2]
# -> calls overlapping bytes 1073741824..1073745919: 0
# -> page 262144 written: 1, page 262145: 0, page 262146: 1
# -> --- dbstat around the lock-byte page
# -> pageno|name|pagetype|path
# -> 262144|files|overflow|/154/002+0000a8
# -> 262146|files|overflow|/154/002+0000a9
# -> chain /154/002+*: 256 pages, pageno 261976..262232 (span 257)
# -> pages by type: internal 1, leaf 368, overflow 281600
# -> dbstat rows = 281969, distinct pages = 281969
# -> pages in 1..page_count not in dbstat:
# ->   262145
# -> integrity_check: ok
# -> --- raw bytes
# -> page 262144: first 4 bytes 00040002 (as next-overflow pgno 262146), nonzero bytes 4076 of 4096
# -> page 262145: first 4 bytes 00000000 (as next-overflow pgno 0), nonzero bytes 0 of 4096
# -> page 262146: first 4 bytes 00040003 (as next-overflow pgno 262147), nonzero bytes 4079 of 4096
# -> lseek(SEEK_DATA, 1073741824) = 1073741824
# -> lseek(SEEK_HOLE, 1073741824) = 1154949120
# -> file size              = 1154949120
# -> --- removed archive.db and writes.log
bash lockpage.sh 65536
# -> sqlite3 3.53.4, filesystem zfs
# -> lock-byte page = 1073741824 / 65536 + 1 = 16385
# -> lock bytes (os.h): PENDING_BYTE 1073741824, RESERVED_BYTE 1073741825, SHARED_FIRST 1073741826 .. 1073742335
# -> page 16385 covers bytes 1073741824 .. 1073807359
# -> --- size
# ->      page_size: 65536
# ->     page_count: 17761
# -> freelist_count: 0
# -> size_by_header: 1163984896
# -> file size = 1163984896
# -> --- pwrite64 calls while filling the database
# -> pwrite64 calls: 17762, sizes: {65536: 17762}
# -> distinct pages written: 17760, highest: 17761, written more than once: [1, 2]
# -> calls overlapping bytes 1073741824..1073807359: 0
# -> page 16384 written: 1, page 16385: 0, page 16386: 1
# -> --- dbstat around the lock-byte page
# -> pageno|name|pagetype|path
# -> 16384|files|overflow|/090/006+00000c
# -> 16386|files|overflow|/090/006+00000d
# -> chain /090/006+*: 16 pages, pageno 16372..16388 (span 17)
# -> pages by type: internal 1, leaf 159, overflow 17600
# -> dbstat rows = 17760, distinct pages = 17760
# -> pages in 1..page_count not in dbstat:
# ->   16385
# -> integrity_check: ok
# -> --- raw bytes
# -> page 16384: first 4 bytes 00004002 (as next-overflow pgno 16386), nonzero bytes 65313 of 65536
# -> page 16385: first 4 bytes 00000000 (as next-overflow pgno 0), nonzero bytes 0 of 65536
# -> page 16386: first 4 bytes 00004003 (as next-overflow pgno 16387), nonzero bytes 65292 of 65536
# -> lseek(SEEK_DATA, 1073741824) = 1073741824
# -> lseek(SEEK_HOLE, 1073741824) = 1163984896
# -> file size              = 1163984896
# -> --- removed archive.db and writes.log
```

</details>

Ở page size 4096, mọi cách đo cùng chỉ ra page 262145:

- **Header đếm cả page này.** `page_count` là 281970, và $281970 \times 4096 = 1154949120$, đúng kích thước file. SQLite không đánh số lại các page sau lock-byte page, chỉ không dùng số đó.
- **Không lệnh ghi nào chạm vào nó.** 281971 lệnh `pwrite64` ghi 281969 page khác nhau, tức $281970 - 1$, thiếu đúng một page. Dòng `calls overlapping bytes 1073741824..1073745919: 0` cho biết page thiếu là 262145. Hai lệnh dư, $281971 - 281969 = 2$, là page 1 và 2, mỗi page ghi hai lần vì `CREATE TABLE` và `INSERT` là hai transaction.
- **Chuỗi overflow nhảy qua nó.** Page 262144 và 262146 là hai phần tử liên tiếp `+0000a8` và `+0000a9` của cùng một chuỗi overflow. Chuỗi có 256 page trải trên 257 số page liên tiếp, nên thiếu đúng một số. Bốn byte đầu của page 262144 là `00040002`. Theo fileformat2, đó là số page kế tiếp trong chuỗi: *"The first four bytes of each overflow page are a big-endian integer which is the page number of the next page in the chain"* ([fileformat2 mục 1.7](https://www.sqlite.org/fileformat2.html#cell_payload_overflow_pages)). $\text{0x00040002} = 262146$.
- **Không b-tree nào giữ nó.** Mọi số page từ 1 tới 281970 đều có trong `dbstat`, trừ 262145. Freelist rỗng, nên page này cũng không nằm trên freelist.
- **`integrity_check` vẫn `ok`.** Bình thường, page không ai tham chiếu bị báo `Page %u: never used`. Trước khi duyệt, `integrity_check` đánh dấu sẵn lock-byte page là đã dùng ([`btree.c` dòng 11203-11204](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11203-L11204)).
- **Toàn byte 0.** SQLite không ghi page này, nên đọc ra 4096 byte 0. Filesystem lưu vùng đó thế nào là việc của filesystem. Trên ZFS của lab, `SEEK_HOLE` từ offset 1073741824 trả cuối file, tức vùng này được báo là dữ liệu, không phải lỗ.

Page size 65536 cho cùng kết quả ở page 16385. Cú nhảy nằm trong `allocateBtreePage()`. Khi freelist rỗng, hàm này cấp page mới ở cuối file và bỏ qua lock-byte page ([`btree.c` dòng 6778-6779](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6778-L6779)):

```c
    pBt->nPage++;
    if( pBt->nPage==PENDING_BYTE_PAGE(pBt) ) pBt->nPage++;
```

Hình dưới gộp kết quả của lab. Unix VFS chỉ đặt POSIX lock lên khoảng offset của 512 byte đầu page 262145. Nó không đọc ghi byte nào của page: *"The unix and win32 VFS implementations that come built into SQLite do not write to the lock-byte page"* ([fileformat2 mục 1.4](https://www.sqlite.org/fileformat2.html#the_lock_byte_page)).

<p align="center">
  <img src="images/lock_byte_page.svg" alt="Năm page 262143 tới 262147 quanh offset 1 GiB. Page 262145 là lock-byte page, phủ byte 1073741824 tới 1073745919, và chuỗi overflow nhảy từ page 262144 sang 262146. Phóng to page 262145: byte P, byte R, vùng S 510 byte, rồi 3584 byte không dùng">
</p>

### 3.2. Lời gọi fcntl cho từng bước chuyển

Chương trình dưới đây cho ba process W, R, X lần lượt chạy SQL trên cùng `shop.db` (bảng `orders`, 200 dòng, `journal_mode=DELETE`). Thứ tự giữa các process do pipe quyết định, không dùng sleep. Chương trình đi qua ba tình huống:

- W một mình chạy `SELECT`, `UPDATE`, `COMMIT`.
- W `COMMIT` lúc R đang mở transaction đọc, rồi X đọc lúc W bị chặn.
- W chạy `BEGIN EXCLUSIVE`.

Sau mỗi bước, process in mức lock từ `SQLITE_FCNTL_LOCKSTATE` và các dòng `/proc/locks` của `shop.db`, PID đổi thành tên process. Chương trình chạy dưới `strace`. Mỗi bước in một dòng `>> ` trước, nên mỗi lời gọi `fcntl()` gắn được vào bước của nó.

<details>
<summary>Code</summary>

```c
/* Which POSIX locks SQLite's unix VFS takes for each lock level, and what
 * the kernel then holds in /proc/locks.
 *
 * Mode 1 (no argument): the parent P creates shop.db and forks the roles
 * W (writer), R (reader) and X (late reader). P sends each role one SQL
 * line at a time over a pipe and waits for the reply, so the steps run in
 * a fixed order. Before each step the role writes a ">> " marker line, so
 * an strace of write+fcntl ties every lock call to its step. After each
 * step the role prints its lock level (SQLITE_FCNTL_LOCKSTATE) and P
 * prints the /proc/locks lines of shop.db, sorted by role and start.
 *
 * Mode 2 ("hot"): one connection H runs one SELECT on shop.db, which
 * must find and roll back a hot journal first.
 *
 * Build and run:
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall bytes.c sqlite3.o -lm -o bytes
 *   ./bytes        (mode 1)
 *   ./bytes hot    (mode 2)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

static const char *lock_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                  "EXCLUSIVE"};

/* One write(2) per line, so lines of different processes never mix. */
static void say(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (write(1, buf, n) != n) _exit(1);
}

static int print_row(void *role, int n, char **val, char **col) {
    char line[200] = "";
    for (int i = 0; i < n; i++) {
        strcat(line, i ? "|" : "");
        strcat(line, val[i] ? val[i] : "NULL");
    }
    say("   %s row: %s\n", (const char *)role, line);
    return 0;
}

static void run(sqlite3 *db, const char *role, const char *sql) {
    say(">> %s %s\n", role, sql);
    int rc = sqlite3_exec(db, sql, print_row, (void *)role, NULL);
    int lvl = -1;
    sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
    say("   %s rc=%d (%s), lock state %d %s\n", role, rc, sqlite3_errstr(rc),
        lvl, lvl >= 0 && lvl <= 4 ? lock_name[lvl] : "?");
}

/* A role: open shop.db, then run each SQL line from cmd_fd; reply one
 * byte on ack_fd after the open and after each line. */
static void role_loop(const char *role, int cmd_fd, int ack_fd) {
    sqlite3 *db;
    say(">> %s open shop.db\n", role);
    sqlite3_open("shop.db", &db);
    if (write(ack_fd, "k", 1) != 1) _exit(1);
    FILE *in = fdopen(cmd_fd, "r");
    char sql[200];
    while (fgets(sql, sizeof sql, in) && strcmp(sql, "quit\n") != 0) {
        sql[strcspn(sql, "\n")] = 0;
        run(db, role, sql);
        if (write(ack_fd, "k", 1) != 1) _exit(1);
    }
    sqlite3_close(db);
    _exit(0);
}

struct role { const char *name; pid_t pid; int cmd_fd, ack_fd; };
static struct role roles[3] = {{"W"}, {"R"}, {"X"}};

static void start_role(struct role *r) {
    int cmd[2], ack[2];
    if (pipe(cmd) || pipe(ack)) exit(1);
    r->pid = fork();
    if (r->pid == 0) {
        close(cmd[1]);
        close(ack[0]);
        role_loop(r->name, cmd[0], ack[1]);
    }
    close(cmd[0]);
    close(ack[1]);
    r->cmd_fd = cmd[1];
    r->ack_fd = ack[0];
    char ok;
    if (read(r->ack_fd, &ok, 1) != 1) exit(1);
}

struct held { char role[4], rw[8]; long long start; char end[24]; };

static int by_role_start(const void *a, const void *b) {
    const struct held *x = a, *y = b;
    int c = strcmp(x->role, y->role);
    if (c) return c;
    return (x->start > y->start) - (x->start < y->start);
}

/* Print the /proc/locks lines whose inode is shop.db, PIDs as roles. */
static void show_locks(ino_t ino) {
    FILE *f = fopen("/proc/locks", "r");
    char line[256];
    struct held h[16];
    int n = 0;
    while (f && fgets(line, sizeof line, f) && n < 16) {
        char cls[16], rw[8], start[24], end[24];
        int pid;
        unsigned long i;
        if (strstr(line, "->")) continue;
        if (sscanf(line, "%*[^:]: %15s %*s %7s %d %*x:%*x:%lu %23s %23s", cls,
                   rw, &pid, &i, start, end) != 6 || i != ino)
            continue;
        const char *who = "?";
        for (int k = 0; k < 3; k++)
            if (roles[k].pid == pid) who = roles[k].name;
        snprintf(h[n].role, sizeof h[n].role, "%s", who);
        snprintf(h[n].rw, sizeof h[n].rw, "%s", rw);
        h[n].start = atoll(start);
        snprintf(h[n].end, sizeof h[n].end, "%s", end);
        n++;
    }
    if (f) fclose(f);
    qsort(h, n, sizeof h[0], by_role_start);
    if (n == 0) say("   /proc/locks: (none)\n");
    for (int k = 0; k < n; k++)
        say("   /proc/locks: %s POSIX %-5s %lld %s\n", h[k].role, h[k].rw,
            h[k].start, h[k].end);
}

static void step(ino_t ino, int k, const char *sql) {
    char line[200], ack;
    int n = snprintf(line, sizeof line, "%s\n", sql);
    if (write(roles[k].cmd_fd, line, n) != n) exit(1);
    if (read(roles[k].ack_fd, &ack, 1) != 1) exit(1);
    show_locks(ino);
}

static int hot(void) {
    sqlite3 *db;
    say(">> H open shop.db\n");
    sqlite3_open("shop.db", &db);
    run(db, "H", "SELECT count(*), sum(amount) FROM orders");
    say(">> H close\n");
    sqlite3_close(db);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "hot") == 0) return hot();

    unlink("shop.db");
    sqlite3 *db;
    say(">> P create shop.db\n");
    sqlite3_open("shop.db", &db);
    sqlite3_exec(db,
        "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
        " amount INTEGER);"
        "WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c"
        " WHERE i<200)"
        "INSERT INTO orders(customer, amount)"
        " SELECT printf('customer-%03d', i % 40), (i * 37) % 1000 FROM c;",
        NULL, NULL, NULL);
    sqlite3_close(db);
    struct stat st;
    if (stat("shop.db", &st)) return 1;
    say("   P shop.db is %lld bytes, journal_mode=DELETE (default)\n",
        (long long)st.st_size);

    for (int k = 0; k < 3; k++) start_role(&roles[k]);
    enum { W, R, X };

    /* 1. One writer alone: NONE -> SHARED -> RESERVED -> EXCLUSIVE -> NONE */
    step(st.st_ino, W, "BEGIN; SELECT count(*), sum(amount) FROM orders;");
    step(st.st_ino, W, "UPDATE orders SET amount = amount + 5 WHERE id = 7;");
    step(st.st_ino, W, "COMMIT;");

    /* 2. The writer's COMMIT while reader R holds SHARED */
    step(st.st_ino, R, "BEGIN; SELECT count(*) FROM orders;");
    step(st.st_ino, W, "BEGIN; UPDATE orders SET amount = amount + 5 WHERE id = 8;");
    step(st.st_ino, W, "COMMIT;");
    step(st.st_ino, X, "SELECT count(*) FROM orders;");
    step(st.st_ino, R, "COMMIT;");
    step(st.st_ino, W, "COMMIT;");

    /* 3. A stable EXCLUSIVE lock */
    step(st.st_ino, W, "BEGIN EXCLUSIVE;");
    step(st.st_ino, W, "COMMIT;");

    for (int k = 0; k < 3; k++) {
        if (write(roles[k].cmd_fd, "quit\n", 5) != 5) return 1;
        waitpid(roles[k].pid, NULL, 0);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall bytes.c sqlite3.o -lm -o bytes
strace -f -y -s 80 -o trace.txt -e trace=write,fcntl,fdatasync,unlink ./bytes > out.txt
cat out.txt
# -> >> P create shop.db
# ->    P shop.db is 16384 bytes, journal_mode=DELETE (default)
# -> >> W open shop.db
# -> >> R open shop.db
# -> >> X open shop.db
# -> >> W BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->    W row: 200|99700
# ->    W rc=0 (not an error), lock state 1 SHARED
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> W UPDATE orders SET amount = amount + 5 WHERE id = 7;
# ->    W rc=0 (not an error), lock state 2 RESERVED
# ->    /proc/locks: W POSIX WRITE 1073741825 1073741825
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> W COMMIT;
# ->    W rc=0 (not an error), lock state 0 NONE
# ->    /proc/locks: (none)
# -> >> R BEGIN; SELECT count(*) FROM orders;
# ->    R row: 200
# ->    R rc=0 (not an error), lock state 1 SHARED
# ->    /proc/locks: R POSIX READ  1073741826 1073742335
# -> >> W BEGIN; UPDATE orders SET amount = amount + 5 WHERE id = 8;
# ->    W rc=0 (not an error), lock state 2 RESERVED
# ->    /proc/locks: R POSIX READ  1073741826 1073742335
# ->    /proc/locks: W POSIX WRITE 1073741825 1073741825
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> W COMMIT;
# ->    W rc=5 (database is locked), lock state 3 PENDING
# ->    /proc/locks: R POSIX READ  1073741826 1073742335
# ->    /proc/locks: W POSIX WRITE 1073741824 1073741825
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> X SELECT count(*) FROM orders;
# ->    X rc=5 (database is locked), lock state 0 NONE
# ->    /proc/locks: R POSIX READ  1073741826 1073742335
# ->    /proc/locks: W POSIX WRITE 1073741824 1073741825
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> R COMMIT;
# ->    R rc=0 (not an error), lock state 0 NONE
# ->    /proc/locks: W POSIX WRITE 1073741824 1073741825
# ->    /proc/locks: W POSIX READ  1073741826 1073742335
# -> >> W COMMIT;
# ->    W rc=0 (not an error), lock state 0 NONE
# ->    /proc/locks: (none)
# -> >> W BEGIN EXCLUSIVE;
# ->    W rc=0 (not an error), lock state 4 EXCLUSIVE
# ->    /proc/locks: W POSIX WRITE 1073741824 1073742335
# -> >> W COMMIT;
# ->    W rc=0 (not an error), lock state 0 NONE
# ->    /proc/locks: (none)
awk '/, ">> / { role[$1] = substr($0, index($0, ">> ") + 3, 1) }
     ($1 in role) && role[$1] != "P" && /, ">> |F_SETLK|F_GETLK|fdatasync|unlink/ {
         sub(/^[0-9]+/, role[$1]); print }' trace.txt | sed "s#$PWD#.#g"
# -> W write(1<./out.txt>, ">> W open shop.db\n", 18) = 18
# -> R write(1<./out.txt>, ">> R open shop.db\n", 18) = 18
# -> X write(1<./out.txt>, ">> X open shop.db\n", 18) = 18
# -> W write(1<./out.txt>, ">> W BEGIN; SELECT count(*), sum(amount) FROM orders;\n", 54) = 54
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W write(1<./out.txt>, ">> W UPDATE orders SET amount = amount + 5 WHERE id = 7;\n", 57) = 57
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> W write(1<./out.txt>, ">> W COMMIT;\n", 13) = 13
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fdatasync(5<./shop.db-journal>) = 0
# -> W fdatasync(7<.>)    = 0
# -> W fdatasync(5<./shop.db-journal>) = 0
# -> W fdatasync(4<./shop.db>) = 0
# -> W unlink("./shop.db-journal") = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> R write(1<./out.txt>, ">> R BEGIN; SELECT count(*) FROM orders;\n", 41) = 41
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W write(1<./out.txt>, ">> W BEGIN; UPDATE orders SET amount = amount + 5 WHERE id = 8;\n", 64) = 64
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> W write(1<./out.txt>, ">> W COMMIT;\n", 13) = 13
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN (Resource temporarily unavailable)
# -> X write(1<./out.txt>, ">> X SELECT count(*) FROM orders;\n", 34) = 34
# -> X fcntl(8<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable)
# -> R write(1<./out.txt>, ">> R COMMIT;\n", 13) = 13
# -> R fcntl(6<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> W write(1<./out.txt>, ">> W COMMIT;\n", 13) = 13
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fdatasync(5<./shop.db-journal>) = 0
# -> W fdatasync(7<.>)    = 0
# -> W fdatasync(5<./shop.db-journal>) = 0
# -> W fdatasync(4<./shop.db>) = 0
# -> W unlink("./shop.db-journal") = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> W write(1<./out.txt>, ">> W BEGIN EXCLUSIVE;\n", 22) = 22
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W write(1<./out.txt>, ">> W COMMIT;\n", 13) = 13
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> W fcntl(4<./shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
grep -o 'l_start=[0-9]*, l_len=[0-9]*' trace.txt | LC_ALL=C sort -u |
  awk -F'[=,]' '{ s = $2; n = $4; p = 1073741824
    if (n == 0) printf "l_start=%s l_len=%s -> whole file, 0 .. EOF\n", s, n
    else printf "l_start=%s l_len=%s -> bytes %d .. %d = PENDING_BYTE%+d .. PENDING_BYTE%+d\n", s, n, s, s + n - 1, s - p, s + n - 1 - p }'
# -> l_start=0 l_len=0 -> whole file, 0 .. EOF
# -> l_start=1073741824 l_len=1 -> bytes 1073741824 .. 1073741824 = PENDING_BYTE+0 .. PENDING_BYTE+0
# -> l_start=1073741824 l_len=2 -> bytes 1073741824 .. 1073741825 = PENDING_BYTE+0 .. PENDING_BYTE+1
# -> l_start=1073741825 l_len=1 -> bytes 1073741825 .. 1073741825 = PENDING_BYTE+1 .. PENDING_BYTE+1
# -> l_start=1073741826 l_len=510 -> bytes 1073741826 .. 1073742335 = PENDING_BYTE+2 .. PENDING_BYTE+511
printf 'PENDING_BYTE 0x40000000 = %d\n' 0x40000000
# -> PENDING_BYTE 0x40000000 = 1073741824
```

</details>

Gom trace theo bước chuyển, mỗi bước chuyển luôn là cùng một dãy lời gọi:

<div align="center">

| Bước chuyển | Lời gọi `fcntl(F_SETLK)` | Code trong `os_unix.c` |
|:---|:---|:---|
| UNLOCKED → SHARED | `RD P`, `RD S`, `UN P` | [dòng 1975-2014](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L2014) |
| SHARED → RESERVED | `WR R` | [dòng 2048-2053](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2048-L2053) |
| RESERVED → PENDING → EXCLUSIVE | `WR P`, `WR S` | [dòng 1975-1990](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1990), [dòng 2054-2059](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2054-L2059) |
| PENDING → EXCLUSIVE | `WR S` | [dòng 2054-2059](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2054-L2059) |
| RESERVED, PENDING hay EXCLUSIVE → SHARED | `RD S`, `UN P+R` | [dòng 2211-2232](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2211-L2232) |
| SHARED → UNLOCKED | `UN whole file` | [dòng 2240-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2240-L2250) |

</div>

Các dòng trong output giải thích như sau:

- **Câu lệnh đầu tiên lấy SHARED hai lần.** `SELECT` đầu tiên của W có 7 lời gọi: bộ ba SHARED, `UN whole file`, rồi bộ ba SHARED nữa. Bộ ba đầu là của `sqlite3_prepare()`, khi connection nạp schema trong một transaction đọc riêng ([`prepare.c` dòng 260-268](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c#L260-L268)) rồi đóng nó ([`prepare.c` dòng 412-415](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c#L412-L415)). Bộ ba sau là của chính câu `SELECT`, giữ lại vì đang trong `BEGIN`. Lần `BEGIN; UPDATE` sau của W chỉ có một bộ ba, vì schema đã nạp.
- **Read lock tạm trên P là cửa vào của reader.** Lúc W ở PENDING, X chạy `SELECT` và lời gọi đầu tiên `RD P` trả `-1 EAGAIN`, vì W giữ write lock trên P. `unixLock()` dừng ngay, X về `lock state 0 NONE` và nhận `rc=5`. `F_SETLK` không chờ: có lock xung đột thì *"this call returns -1 and sets errno to EACCES or EAGAIN"* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html#F_SETLK)), và SQLite đổi `EAGAIN` thành `SQLITE_BUSY` ([`os_unix.c` dòng 1029-1038](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1029-L1038)). R đã có SHARED từ trước nên không bị ảnh hưởng.
- **`COMMIT` lấy EXCLUSIVE trước mọi lần sync.** Ở `COMMIT` đầu tiên, `WR P` và `WR S` đứng trước bốn lời gọi `fdatasync` (journal, thư mục, journal, database) và `unlink` journal, tức điểm commit ([journal.md mục 2.3](../../recovery/journal/journal.md#23-điểm-commit)). Pager xin EXCLUSIVE ở đầu `syncJournal()` ([`pager.c` dòng 4341](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341)), trước khi ghi page nào vào file database, vì *"An EXCLUSIVE lock is needed in order to write to the database file."* ([lockingv3 mục 3.0](https://www.sqlite.org/lockingv3.html#locking)).
- **Reader chặn `COMMIT` ở `WR S`.** `COMMIT` thứ hai lấy được P nhưng `WR S` trả `EAGAIN`, vì R giữ read lock trên S. W ở lại `lock state 3 PENDING`. Sau khi R `COMMIT`, W chạy lại `COMMIT` và lần này chỉ có một lời gọi `WR S`: W đã giữ P, và `unixLock()` chỉ lấy P khi đi từ RESERVED ([`os_unix.c` dòng 1975-1977](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1977)).
- **Hạ về SHARED không hở S.** Đường xuống bắt đầu bằng `RD S` trên vùng đang giữ write lock. Kernel đổi lock cũ thành read lock trong cùng lời gọi: *"if a new lock is applied to an already-locked region, then the existing lock is converted to the new lock type"* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html#Advisory_record_locking)). Sau đó `UN P+R` unlock P và R bằng một lời gọi 2 byte. Theo lockingv3, unlock R ở đây không bắt buộc: *"In the current implementation, the RESERVED lock is also released, but that is not essential for correct operation."* ([lockingv3 mục 5.0](https://www.sqlite.org/lockingv3.html#writing)).

`/proc/locks` in lock theo cách kernel lưu, không theo từng lời gọi. Kernel gộp hai lock kề nhau hay chồng nhau của cùng một process nếu cùng loại ([`fs/locks.c` dòng 1190-1222](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L1190-L1222)). Vì vậy ở RESERVED, `WRITE 1073741825` và `READ 1073741826 1073742335` là hai dòng dù kề nhau. Ở PENDING, P và R cùng là write lock nên hiện thành một dòng `WRITE 1073741824 1073741825`. Ở EXCLUSIVE, `WR S` thay read lock của chính W trên S, rồi gộp với P và R thành một dòng `WRITE 1073741824 1073742335`. Read lock của W không chặn write lock của W, vì *"POSIX locks owned by the same process do not conflict with each other."* ([`fs/locks.c` dòng 857-861](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L857-L861)). Quy tắc "cùng process" này quan trọng ở mục 4.

Bước chuyển còn lại ở mục 2.2, quy tắc 4, là SHARED lên thẳng EXCLUSIVE khi rollback hot journal. Script dưới đây để lại một hot journal bằng cách của [journal.md mục 2.1](../../recovery/journal/journal.md#21-cấu-trúc-file-journal): `strace` giết CLI đúng lúc CLI gọi `unlink()` để xoá journal khi commit. Sau đó connection mới H chạy một `SELECT` dưới `strace`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Leave a hot journal next to shop.db, then trace the first SELECT of a new
# connection H, which must roll the journal back. Run after ./bytes, in the
# same directory, with the SQLite 3.53.4 CLI first on PATH:
#   bash hot.sh
echo "== before: $(sqlite3 shop.db 'SELECT count(*), sum(amount) FROM orders')"

# SIGKILL the CLI on entry to its first unlink(), the journal delete of the
# commit; that call does not run, so shop.db-journal stays on disk.
(strace -o crash.txt -e trace=unlink -e inject=unlink:signal=KILL:when=1 \
   sqlite3 shop.db 'BEGIN; UPDATE orders SET amount = amount * 2; COMMIT;'
 echo "== committing CLI exit status $?") 2> /dev/null
sed "s#$PWD#.#g" crash.txt
echo "== files: $(ls shop.db* | tr '\n' ' ')"
echo "== shop.db-journal is $(stat -c %s shop.db-journal) bytes, header:"
od -A d -t x1 -N 28 shop.db-journal

echo "== reader H, first SELECT"
strace -s 16 -o hot.txt \
  -e trace=write,newfstatat,openat,close,pread64,pwrite64,fcntl,fdatasync,unlink \
  ./bytes hot
echo "== strace of H from the SELECT marker to the close marker, fstat calls dropped"
awk '/">> H SELECT/ { on = 1 } on && !/newfstatat\([0-9]+, ""/ { print } /">> H close/ { on = 0 }' \
  hot.txt | sed "s#$PWD#.#g"
echo "== after: $(sqlite3 shop.db 'SELECT count(*), sum(amount) FROM orders')," \
     "files: $(ls shop.db* | tr '\n' ' ')"
```

</details>

<details>
<summary>Output</summary>

```bash
sqlite3 -version
# -> 3.53.4 2026-07-24 19:02:57 bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc (64-bit)
bash hot.sh
# -> == before: 200|99710
# -> == committing CLI exit status 137
# -> unlink("./shop.db-journal") = ?
# -> +++ killed by SIGKILL +++
# -> == files: shop.db shop.db-journal 
# -> == shop.db-journal is 16928 bytes, header:
# -> 0000000 d9 d5 05 f9 20 a1 63 d7 00 00 00 04 05 22 28 74
# -> 0000016 00 00 00 04 00 00 02 00 00 00 10 00
# -> 0000028
# -> == reader H, first SELECT
# -> >> H open shop.db
# -> >> H SELECT count(*), sum(amount) FROM orders
# ->    H row: 200|99710
# ->    H rc=0 (not an error), lock state 0 NONE
# -> >> H close
# -> == strace of H from the SELECT marker to the close marker, fstat calls dropped
# -> write(1, ">> H SELECT coun"..., 46)     = 46
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=16928, ...}, 0) = 0
# -> fcntl(3, F_GETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=0}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=16384, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 4
# -> pread64(4, "\331", 1, 0)                = 1
# -> close(4)                                = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=16928, ...}, 0) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=16384, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDWR|O_NOFOLLOW|O_CLOEXEC) = 4
# -> fdatasync(4)                            = 0
# -> pread64(4, "unt ", 4, 16912)            = 4
# -> pread64(4, "\331\325\5\371 \241c\327", 8, 0) = 8
# -> pread64(4, "\0\0\0\4", 4, 8)            = 4
# -> pread64(4, "\5\"(t", 4, 12)             = 4
# -> pread64(4, "\0\0\0\4", 4, 16)           = 4
# -> pread64(4, "\0\0\2\0", 4, 20)           = 4
# -> pread64(4, "\0\0\20\0", 4, 24)          = 4
# -> pread64(4, "\0\0\0\3", 4, 512)          = 4
# -> pread64(4, "\r\0\0\0\270\1|\0\17\355\17\332\17\307\17\263"..., 4096, 516) = 4096
# -> pread64(4, "\5\"-\202", 4, 4612)        = 4
# -> pwrite64(3, "\r\0\0\0\270\1|\0\17\355\17\332\17\307\17\263"..., 4096, 8192) = 4096
# -> pread64(4, "\0\0\0\2", 4, 4616)         = 4
# -> pread64(4, "\5\0\0\0\1\17\372\0\0\0\0\4\17\372\17\263"..., 4096, 4620) = 4096
# -> pread64(4, "\5\"-\202", 4, 8716)        = 4
# -> pwrite64(3, "\5\0\0\0\1\17\372\0\0\0\0\4\17\372\17\263"..., 4096, 4096) = 4096
# -> pread64(4, "\0\0\0\4", 4, 8720)         = 4
# -> pread64(4, "\r\0\0\0\20\16\263\0\17\353\17\326\17\301\17\254"..., 4096, 8724) = 4096
# -> pread64(4, "\5\"(\327", 4, 12820)       = 4
# -> pwrite64(3, "\r\0\0\0\20\16\263\0\17\353\17\326\17\301\17\254"..., 4096, 12288) = 4096
# -> pread64(4, "\0\0\0\1", 4, 12824)        = 4
# -> pread64(4, "SQLite format 3\0"..., 4096, 12828) = 4096
# -> pread64(4, "\5\"(t", 4, 16924)          = 4
# -> pwrite64(3, "SQLite format 3\0"..., 4096, 0) = 4096
# -> fdatasync(3)                            = 0
# -> close(4)                                = 0
# -> unlink("./shop.db-journal") = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-wal", 0x7ffceeeffa80, 0) = -1 ENOENT (No such file or directory)
# -> pread64(3, "SQLite format 3\0"..., 4096, 0) = 4096
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", 0x7ffceef00270, 0) = -1 ENOENT (No such file or directory)
# -> pread64(3, "\0\0\0\4\0\0\0\4\0\0\0\0\0\0\0\0", 16, 24) = 16
# -> newfstatat(AT_FDCWD, "./shop.db-wal", 0x7ffceef00270, 0) = -1 ENOENT (No such file or directory)
# -> pread64(3, "\5\0\0\0\1\17\372\0\0\0\0\4\17\372\17\263"..., 4096, 4096) = 4096
# -> pread64(3, "\r\0\0\0\270\1|\0\17\355\17\332\17\307\17\263"..., 4096, 8192) = 4096
# -> pread64(3, "\r\0\0\0\20\16\263\0\17\353\17\326\17\301\17\254"..., 4096, 12288) = 4096
# -> write(1, "   H row: 200|99"..., 20)     = 20
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> write(1, "   H rc=0 (not a"..., 44)     = 44
# -> write(1, ">> H close\n", 11)            = 11
# -> == after: 200|99710, files: shop.db 
echo "journal records end at $((512 + 4 * (4 + 4096 + 4))), super-journal length read at $((16928 - 16)), = byte $((16912 - 12828)) of the page 1 copy"
# -> journal records end at 16928, super-journal length read at 16912, = byte 4084 of the page 1 copy
for pg in 3 2 4 1; do echo "page $pg -> shop.db offset $(( (pg - 1) * 4096 ))"; done
# -> page 3 -> shop.db offset 8192
# -> page 2 -> shop.db offset 4096
# -> page 4 -> shop.db offset 12288
# -> page 1 -> shop.db offset 0
od -A d -c -j 4084 -N 4 shop.db
# -> 0004084   u   n   t    
# -> 0004088
```

</details>

Trace của H đọc từ trên xuống:

- **Lấy SHARED rồi kiểm journal.** Sau bộ ba SHARED, `newfstatat` thấy `shop.db-journal` có 16928 byte. `F_GETLK` trên R trả `l_type=F_UNLCK`, tức không process nào giữ RESERVED. H mở journal, đọc 1 byte ở offset 0 được `\331`, tức `0xd9`, khác 0. Journal tồn tại, không ai giữ RESERVED, byte đầu khác 0, và file database không rỗng: đủ các điều kiện của `hasHotJournal()` ([`pager.c` dòng 5180-5251](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5180-L5251)). Mục 5.2 nói thêm về bước kiểm này.
- **Một lời gọi duy nhất lên EXCLUSIVE.** Lời gọi tiếp theo là `F_WRLCK l_start=1073741826 l_len=510`, tức `WR S`. Không có write lock nào trên P (`l_start=1073741824`) và không có `WR R`. H giữ SHARED, nên điều kiện lấy P ở [`os_unix.c` dòng 1975-1977](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1977) sai, và `unixLock()` đi thẳng tới write lock trên S.
- **Rollback rồi hạ mức.** Trước khi chép page, H sync journal, vì process đã chết có thể chưa sync nó ([`pager.c` dòng 5389-5402](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5389-L5402)). H cũng đọc 4 byte ở offset $16928 - 16 = 16912$ để tìm tên super-journal ([`pager.c` dòng 1312-1316](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1312-L1316)). Bốn byte đó là `unt ` trong bản sao page 1, như lệnh `od` cho thấy, nên độ dài đọc ra quá lớn và H coi như không có super-journal. Sau đó H ghi 4 page từ journal về file database, `fdatasync` file database, xoá journal, rồi `RD S`, `UN P+R` về SHARED. Lời gọi `UN P+R` chạy dù H chưa từng khoá P và R trên đường này. Kernel trả 0, vì `F_UNLCK` trên vùng không có lock thì kết thúc với `error = 0` ([`fs/locks.c` dòng 1280-1286](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L1280-L1286)).
- **Tất cả xảy ra trong `sqlite3_prepare()`.** Rollback nằm trong transaction nạp schema. Sau `UN whole file`, câu `SELECT` lấy SHARED lần nữa, không thấy journal, và đọc ra tổng 99710 như trước transaction bị giết.

Tài liệu locking mô tả bước này khác: *"Acquire a PENDING lock then an EXCLUSIVE lock on the database file. (Note: Do not acquire a RESERVED lock because that would make other processes think the journal was no longer hot.)"* ([lockingv3 mục 4.1](https://www.sqlite.org/lockingv3.html#hot_journals)). Phần không lấy RESERVED khớp với trace và với comment trong pager ([`pager.c` dòng 5339-5354](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5339-L5354)). Phần lấy PENDING thì không: unix VFS của 3.53.4 lên EXCLUSIVE mà không đụng tới P.

## 4. Nhiều connection trong một process

### 4.1. Chủ sở hữu của lock POSIX

Lock lấy bằng `fcntl(F_SETLK)` thuộc về process, không thuộc về fd: *"The record locks described above are associated with the process (unlike the open file description locks described below)."* ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html#Advisory_record_locking)). Kernel ghi chủ của mỗi lock là bảng fd của process, `fl->fl_owner = current->files;` ([`fs/locks.c` dòng 491](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L491)), và hai lock cùng chủ không bao giờ xung đột (mục 3.2). Man page nêu hai hệ quả:

- *"If a process closes any file descriptor referring to a file, then all of the process's locks on that file are released, regardless of the file descriptor(s) on which the locks were obtained."*
- *"The threads in a process share locks. In other words, a multithreaded program can't use record locking to ensure that threads don't simultaneously access the same region of a file."*

Chương trình dưới đây kiểm hai hệ quả này bằng syscall thô, không qua SQLite. Process P1 mở `shop.db` ba lần thành fd1, fd2, fd3, và process P2 mở một lần. Các lock đặt trên đúng vùng S mà SQLite dùng. Sau mỗi bước, chương trình in kết quả `fcntl()`, kết quả `F_GETLK` và các dòng `/proc/locks` của file.

<details>
<summary>Code</summary>

```c
// Shows that a POSIX record lock belongs to the process, not to the fd:
// a second open() of the same file upgrades the lock without conflict,
// another process gets EAGAIN, close() of the second fd drops the lock,
// and so does close() of a third fd that never took any lock. Build and run:
//   gcc -O2 -Wall rawlock.c -o rawlock && ./rawlock
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// The byte range SQLite uses for SHARED locks: PENDING_BYTE + 2, 510 bytes.
#define FIRST 1073741826L
#define SIZE 510L

static pid_t p1_pid, p2_pid;
static ino_t lab_ino;
static int cmd_pipe[2], ack_pipe[2];

static void put(int fd, char c)
{
    if (write(fd, &c, 1) != 1) _exit(1);
}

static char get(int fd)
{
    char c;
    if (read(fd, &c, 1) != 1) _exit(1);
    return c;
}

static const char *role(long pid)
{
    if (pid == p1_pid) return "P1";
    if (pid == p2_pid) return "P2";
    return "other";
}

static const char *type_name(int t)
{
    if (t == F_RDLCK) return "F_RDLCK";
    if (t == F_WRLCK) return "F_WRLCK";
    return "F_UNLCK";
}

// Print the /proc/locks lines of the lab file: role, class, type, start, end.
static void show_locks(void)
{
    FILE *f = fopen("/proc/locks", "r");
    char line[256], cls[16], mode[16], type[16], start[32], end[32];
    long pid;
    unsigned maj, min;
    unsigned long ino;
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%*d: %15s %15s %15s %ld %x:%x:%lu %31s %31s",
                   cls, mode, type, &pid, &maj, &min, &ino, start, end) != 9)
            continue;
        if (ino != lab_ino) continue;
        printf("     /proc/locks: %s %s %s %s %s\n", role(pid), cls, type, start, end);
        n++;
    }
    if (n == 0) printf("     /proc/locks: no lock on shop.db\n");
    fclose(f);
}

static int set_lock(int fd, short type)
{
    struct flock fl = {.l_type = type, .l_whence = SEEK_SET, .l_start = FIRST, .l_len = SIZE};
    return fcntl(fd, F_SETLK, &fl);
}

static void report(const char *who, const char *what, int rc)
{
    if (rc == 0)
        printf("%s %s -> 0\n", who, what);
    else
        printf("%s %s -> -1 %s\n", who, what, strerrorname_np(errno));
}

// Ask the lock owner of the range for a write lock, as F_GETLK sees it.
static void probe(const char *who, int fd)
{
    struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = FIRST, .l_len = SIZE};
    fcntl(fd, F_GETLK, &fl);
    if (fl.l_type == F_UNLCK)
        printf("%s F_GETLK(F_WRLCK) -> l_type=F_UNLCK (nothing blocks it)\n", who);
    else
        printf("%s F_GETLK(F_WRLCK) -> l_type=%s held by %s\n", who, type_name(fl.l_type),
               role(fl.l_pid));
}

static void child(void)
{
    int fd = open("shop.db", O_RDWR);
    printf("P2 fd = open(shop.db) -> %d\n", fd);
    put(ack_pipe[1], 'k');
    char c;
    while ((c = get(cmd_pipe[0])) != 'q') {
        if (c == 'w') {
            report("P2", "fcntl(fd, F_SETLK, F_WRLCK)", set_lock(fd, F_WRLCK));
            probe("P2", fd);
        } else {
            report("P2", "fcntl(fd, F_SETLK, F_UNLCK)", set_lock(fd, F_UNLCK));
        }
        put(ack_pipe[1], 'k');
    }
}

static void ask_child(char c)
{
    put(cmd_pipe[1], c);
    get(ack_pipe[0]);
}

int main(void)
{
    struct stat st;
    setvbuf(stdout, NULL, _IONBF, 0);
    close(open("shop.db", O_RDWR | O_CREAT | O_TRUNC, 0644));
    stat("shop.db", &st);
    lab_ino = st.st_ino;
    printf("range: start=%ld len=%ld (end=%ld)\n", FIRST, SIZE, FIRST + SIZE - 1);

    if (pipe(cmd_pipe) || pipe(ack_pipe)) return 1;
    p1_pid = getpid();
    p2_pid = fork();
    if (p2_pid == 0) {
        p2_pid = getpid();
        child();
        return 0;
    }
    get(ack_pipe[0]);

    printf("step 1\n");
    int fd1 = open("shop.db", O_RDWR);
    printf("P1 fd1 = open(shop.db) -> %d\n", fd1);
    report("P1", "fcntl(fd1, F_SETLK, F_RDLCK)", set_lock(fd1, F_RDLCK));
    show_locks();

    printf("step 2\n");
    int fd2 = open("shop.db", O_RDWR);
    printf("P1 fd2 = open(shop.db) -> %d\n", fd2);
    probe("P1", fd2);
    report("P1", "fcntl(fd2, F_SETLK, F_WRLCK)", set_lock(fd2, F_WRLCK));
    show_locks();

    printf("step 3\n");
    ask_child('w');
    show_locks();

    printf("step 4\n");
    report("P1", "close(fd2)", close(fd2));
    report("P1", "fstat(fd1)", fstat(fd1, &st));
    show_locks();

    printf("step 5\n");
    ask_child('w');
    show_locks();

    printf("step 6\n");
    ask_child('u');
    report("P1", "fcntl(fd1, F_SETLK, F_RDLCK)", set_lock(fd1, F_RDLCK));
    show_locks();

    printf("step 7\n");
    int fd3 = open("shop.db", O_RDWR);
    printf("P1 fd3 = open(shop.db) -> %d\n", fd3);
    report("P1", "close(fd3)", close(fd3));
    report("P1", "fstat(fd1)", fstat(fd1, &st));
    show_locks();

    put(cmd_pipe[1], 'q');
    waitpid(p2_pid, NULL, 0);
    close(fd1);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall rawlock.c -o rawlock && ./rawlock
# -> range: start=1073741826 len=510 (end=1073742335)
# -> P2 fd = open(shop.db) -> 7
# -> step 1
# -> P1 fd1 = open(shop.db) -> 7
# -> P1 fcntl(fd1, F_SETLK, F_RDLCK) -> 0
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> step 2
# -> P1 fd2 = open(shop.db) -> 8
# -> P1 F_GETLK(F_WRLCK) -> l_type=F_UNLCK (nothing blocks it)
# -> P1 fcntl(fd2, F_SETLK, F_WRLCK) -> 0
# ->      /proc/locks: P1 POSIX WRITE 1073741826 1073742335
# -> step 3
# -> P2 fcntl(fd, F_SETLK, F_WRLCK) -> -1 EAGAIN
# -> P2 F_GETLK(F_WRLCK) -> l_type=F_WRLCK held by P1
# ->      /proc/locks: P1 POSIX WRITE 1073741826 1073742335
# -> step 4
# -> P1 close(fd2) -> 0
# -> P1 fstat(fd1) -> 0
# ->      /proc/locks: no lock on shop.db
# -> step 5
# -> P2 fcntl(fd, F_SETLK, F_WRLCK) -> 0
# -> P2 F_GETLK(F_WRLCK) -> l_type=F_UNLCK (nothing blocks it)
# ->      /proc/locks: P2 POSIX WRITE 1073741826 1073742335
# -> step 6
# -> P2 fcntl(fd, F_SETLK, F_UNLCK) -> 0
# -> P1 fcntl(fd1, F_SETLK, F_RDLCK) -> 0
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> step 7
# -> P1 fd3 = open(shop.db) -> 8
# -> P1 close(fd3) -> 0
# -> P1 fstat(fd1) -> 0
# ->      /proc/locks: no lock on shop.db
```

</details>

Từng bước cho thấy kernel chỉ phân biệt process:

- **Bước 2.** fd2 xin write lock trên vùng mà fd1 đang giữ read lock. `F_GETLK` báo không có gì chặn, `F_SETLK` trả 0, và `/proc/locks` chỉ còn một dòng `WRITE`. Read lock cũ bị đổi thành write lock, vì cả hai cùng chủ P1.
- **Bước 3.** P2 xin cùng write lock thì nhận `EAGAIN`, và `F_GETLK` báo P1 đang giữ. Kernel chỉ biết process nào giữ lock, không biết lock lấy qua fd nào.
- **Bước 4.** `close(fd2)` xoá lock, dù fd1 vẫn mở (`fstat(fd1) -> 0`). Bước này chưa tách được "lock của P1" với "lock của fd2", vì lock duy nhất lúc đó vừa được tạo qua fd2.
- **Bước 6-7.** P1 lấy lại read lock qua fd1. fd3 mở rồi đóng, chưa từng gọi `fcntl()`, vậy mà `close(fd3)` xoá read lock của fd1. Syscall `close()` gọi `locks_remove_posix()`, hàm này bỏ mọi lock của chủ `current->files` trên file, từ byte 0 tới cuối ([`fs/locks.c` dòng 2536-2569](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c#L2536-L2569)).

Comment đầu phần POSIX của `os_unix.c` gọi điều này là *"POSIX advisory locks are broken by design"*, và rút ra: *"This means that we cannot use POSIX locks to synchronize file access among competing threads of the same process. POSIX locks will work fine to synchronize access for threads in separate processes, but not threads within the same process."* ([`os_unix.c` dòng 1191-1213](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1191-L1213)). Hai connection SQLite tới cùng file trong một process, dù chạy trên một thread hay nhiều thread, cũng là hai bên mà kernel không tách ra được.

Linux còn một loại lock khác là open file description lock (`F_OFD_SETLK`), gắn với open file description thay vì process. Unix VFS của SQLite 3.53.4 không dùng loại này. Note về lock file trong `filesystem/file_lock/` sẽ so sánh các loại lock.

### 4.2. Trạng thái lock dùng chung trong process

SQLite tự giữ trạng thái lock của mỗi file trong process: *"To work around the problem, SQLite has to manage file locks internally on its own."* ([`os_unix.c` dòng 1215-1222](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1215-L1222)). Mỗi inode đang mở có một `struct unixInodeInfo`, tìm theo cặp `(st_dev, st_ino)`. Mọi connection mở cùng file trong process trỏ tới cùng struct đó ([`os_unix.c` dòng 1323-1342](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1323-L1342)):

```c
struct unixInodeInfo {
  struct unixFileId fileId;       /* The lookup key */
  sqlite3_mutex *pLockMutex;      /* Hold this mutex for... */
  int nShared;                      /* Number of SHARED locks held */
  int nLock;                        /* Number of outstanding file locks */
  unsigned char eFileLock;          /* One of SHARED_LOCK, RESERVED_LOCK etc. */
  unsigned char bProcessLock;       /* An exclusive process lock is held */
  UnixUnusedFd *pUnused;            /* Unused file descriptors to close */
  int nRef;                       /* Number of pointers to this structure */
```

Mỗi connection vẫn có `unixFile.eFileLock` riêng, còn `unixInodeInfo.eFileLock` là mức cao nhất của cả process. `nShared` đếm số connection đang giữ ít nhất SHARED. `unixLock()` hỏi struct này trước khi gọi kernel: *"The fcntl() system call is only invoked to set a POSIX lock if the internal lock structure transitions between a locked and an unlocked state."* ([`os_unix.c` dòng 1239-1242](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1239-L1242)). Có ba nhánh quyết định mà không cần kernel:

1. **Connection khác trong process giữ mức chặn yêu cầu.** Điều kiện có hai vế ([`os_unix.c` dòng 1943-1951](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1943-L1951)). Vế đầu: mức connection đang giữ (`unixFile.eFileLock`) khác mức của process trên file (`unixInodeInfo.eFileLock`), tức một connection khác trong process đang giữ mức cao hơn. Vế sau: process đã ở PENDING trở lên, hay connection xin mức cao hơn SHARED. Đủ hai vế thì `unixLock()` trả `SQLITE_BUSY` ngay.
2. **Xin SHARED khi process đã có SHARED hay RESERVED.** `unixLock()` chỉ tăng `nShared` và `nLock` ([`os_unix.c` dòng 1953-1966](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1953-L1966)).
3. **Xin EXCLUSIVE khi connection khác trong process còn SHARED.** *"We are trying for an exclusive lock but another thread in this same process is still holding a shared lock."* ([`os_unix.c` dòng 2030-2033](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2030-L2033)). Kernel không giúp được ở đây, vì read lock của connection kia cũng là của process này.

Khi unlock, `posixUnlock()` chỉ gọi `F_UNLCK` cả file khi `nShared` về 0 ([`os_unix.c` dòng 2240-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2240-L2250)).

Chương trình dưới đây chạy cùng 7 bước trên hai connection `c1`, `c2` tới `shop.db`, không đặt busy timeout: `c1` đọc, `c2` đọc, `c1` `UPDATE`, `c2` thử `UPDATE`, `c1` `COMMIT`, `c2` `COMMIT`, `c1` `COMMIT` lần nữa. Đầu vào duy nhất thay đổi là vị trí của `c2`: cùng process P1 với `c1` (`same`), hay ở process P2 (`fork`). Sau mỗi bước, chương trình đọc thẳng `unixFile.eFileLock` của từng connection và các trường của `unixInodeInfo` (nhờ `#include "sqlite3.c"`), rồi in `/proc/locks`. `strace` ghi mọi lời gọi `fcntl()` thật.

<details>
<summary>Code</summary>

```c
// Two SQLite connections c1 and c2 on shop.db, either in one process
// ("same") or in two processes ("fork"). After every step it prints each
// connection's unixFile.eFileLock, the process's unixInodeInfo counters and
// the /proc/locks lines of shop.db. Every printed line is one write(1), so
// under strace the fcntl() calls of a step sit between its lines. Build and
// run (the awk filter that merges the trace is in the Output block):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 inproc.c -lm -o inproc
//   strace -f -s 200 -e trace=fcntl,write -o same.trace ./inproc same > same.out
//   strace -f -s 200 -e trace=fcntl,write -o fork.trace ./inproc fork > fork.out
// For the gdb check of which line returns SQLITE_BUSY, build with -g -O0:
//   gcc -g -O0 -DHAVE_FDATASYNC=1 inproc.c -lm -o inproc_g
#include "sqlite3.c"
#include <sys/wait.h>

static pid_t p1_pid, p2_pid;
static unsigned long lab_ino;
static int cmd_pipe[2], ack_pipe[2];
static int fork_mode;
static sqlite3 *c1, *c2;

static const char *step_sql[] = {
    "",
    "BEGIN; SELECT count(*), sum(amount) FROM orders;",
    "BEGIN; SELECT count(*), sum(amount) FROM orders;",
    "UPDATE orders SET amount = amount + 100 WHERE id = 1;",
    "UPDATE orders SET amount = amount + 5 WHERE id = 2;",
    "COMMIT;",
    "COMMIT;",
    "COMMIT;",
};
static const int step_conn[] = {0, 1, 2, 1, 2, 1, 2, 1};
#define N_STEPS 7

static void say(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (write(1, buf, n) != n) _exit(1);
}

static void put(int fd, char c)
{
    if (write(fd, &c, 1) != 1) _exit(1);
}

static char get(int fd)
{
    char c;
    if (read(fd, &c, 1) != 1) _exit(1);
    return c;
}

static const char *role(long pid)
{
    if (pid == p1_pid) return "P1";
    if (pid == p2_pid) return "P2";
    return "other";
}

static const char *me(void)
{
    return role(getpid());
}

static const char *lock_name(int e)
{
    static const char *names[] = {"NONE", "SHARED", "RESERVED", "PENDING", "EXCLUSIVE"};
    return names[e];
}

static const char *rc_name(int rc)
{
    if (rc == SQLITE_OK) return "SQLITE_OK";
    if (rc == SQLITE_BUSY) return "SQLITE_BUSY";
    return "other";
}

static unixFile *file_of(sqlite3 *db)
{
    sqlite3_file *fp = 0;
    sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &fp);
    return (unixFile *)fp;
}

static int unused_count(unixInodeInfo *in)
{
    int n = 0;
    for (UnixUnusedFd *p = in->pUnused; p; p = p->pNext) n++;
    return n;
}

// One line: the connections this process holds, then its unixInodeInfo.
static void show_state(void)
{
    char conns[128] = "";
    unixInodeInfo *in = 0;
    if (c1) {
        unixFile *f = file_of(c1);
        snprintf(conns + strlen(conns), 64, "c1=%s ", lock_name(f->eFileLock));
        in = f->pInode;
    }
    if (c2) {
        unixFile *f = file_of(c2);
        snprintf(conns + strlen(conns), 64, "c2=%s ", lock_name(f->eFileLock));
        in = f->pInode;
    }
    say("%s   %s| inode nShared=%d nLock=%d eFileLock=%s pUnused=%d\n", me(), conns,
        in->nShared, in->nLock, lock_name(in->eFileLock), unused_count(in));
}

struct lock_row {
    long long start;
    char text[128];
};

static int by_start(const void *a, const void *b)
{
    const struct lock_row *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return strcmp(x->text, y->text);
}

// The /proc/locks lines of shop.db as role, class, type, start, end,
// sorted by start offset (the kernel's order depends on the CPU).
static void show_locks(void)
{
    FILE *f = fopen("/proc/locks", "r");
    char line[256], cls[16], mode[16], type[16], start[32], end[32];
    struct lock_row rows[16];
    long pid;
    unsigned maj, min;
    unsigned long ino;
    int n = 0;
    while (fgets(line, sizeof line, f) && n < 16) {
        if (sscanf(line, "%*d: %15s %15s %15s %ld %x:%x:%lu %31s %31s",
                   cls, mode, type, &pid, &maj, &min, &ino, start, end) != 9)
            continue;
        if (ino != lab_ino) continue;
        rows[n].start = atoll(start);
        snprintf(rows[n].text, sizeof rows[n].text, "%s %s %s %s %s",
                 role(pid), cls, type, start, end);
        n++;
    }
    fclose(f);
    qsort(rows, n, sizeof rows[0], by_start);
    for (int k = 0; k < n; k++) say("%s   /proc/locks: %s\n", me(), rows[k].text);
    if (n == 0) say("%s   /proc/locks: no lock on shop.db\n", me());
}

static void do_step(int i)
{
    sqlite3 *db = step_conn[i] == 1 ? c1 : c2;
    say("%s step %d: c%d %s\n", me(), i, step_conn[i], step_sql[i]);
    int rc = sqlite3_exec(db, step_sql[i], 0, 0, 0);
    say("%s   -> %s\n", me(), rc_name(rc));
}

static sqlite3 *open_conn(const char *name)
{
    sqlite3 *db;
    sqlite3_open("shop.db", &db);
    say("%s %s = sqlite3_open(shop.db), fd %d\n", me(), name, file_of(db)->h);
    return db;
}

static void make_db(void)
{
    sqlite3 *db;
    unlink("shop.db");
    sqlite3_open("shop.db", &db);
    sqlite3_exec(db,
                 "PRAGMA journal_mode=DELETE;"
                 "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT, amount INTEGER);"
                 "INSERT INTO orders VALUES (1, 'alice', 120), (2, 'bob', 75), (3, 'carol', 300);",
                 0, 0, 0);
    sqlite3_close(db);
}

static void child(void)
{
    char c;
    c2 = open_conn("c2");
    put(ack_pipe[1], 'k');
    while ((c = get(cmd_pipe[0])) != 'q') {
        if (c == 's')
            show_state();
        else
            do_step(c - '0');
        put(ack_pipe[1], 'k');
    }
    sqlite3_close(c2);
}

static void ask_child(char c)
{
    put(cmd_pipe[1], c);
    get(ack_pipe[0]);
}

int main(int argc, char **argv)
{
    struct stat st;
    fork_mode = argc > 1 && strcmp(argv[1], "fork") == 0;
    make_db();
    stat("shop.db", &st);
    lab_ino = st.st_ino;
    p1_pid = getpid();
    say("P1 mode %s: shop.db ready, 3 orders, journal_mode=delete\n",
        fork_mode ? "fork (c1 in P1, c2 in P2)" : "same (c1 and c2 in P1)");

    if (fork_mode) {
        if (pipe(cmd_pipe) || pipe(ack_pipe)) return 1;
        p2_pid = fork();
        if (p2_pid == 0) {
            p2_pid = getpid();
            child();
            return 0;
        }
        get(ack_pipe[0]);
        c1 = open_conn("c1");
    } else {
        c1 = open_conn("c1");
        c2 = open_conn("c2");
    }

    for (int i = 1; i <= N_STEPS; i++) {
        if (step_conn[i] == 2 && fork_mode)
            ask_child('0' + i);
        else
            do_step(i);
        if (fork_mode) ask_child('s');
        show_state();
        show_locks();
    }

    if (fork_mode) {
        put(cmd_pipe[1], 'q');
        waitpid(p2_pid, NULL, 0);
    } else {
        sqlite3_close(c2);
    }
    sqlite3_close(c1);
    say("P1 verify with a new connection\n");
    sqlite3_open("shop.db", &c1);
    sqlite3_stmt *q;
    sqlite3_prepare_v2(c1, "SELECT group_concat(id || ':' || amount, ' ') FROM orders", -1, &q, 0);
    sqlite3_step(q);
    say("P1 final orders: %s\n", sqlite3_column_text(q, 0));
    sqlite3_finalize(q);
    sqlite3_close(c1);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 inproc.c -lm -o inproc
strace -f -s 200 -e trace=fcntl,write -o same.trace ./inproc same > same.out
strace -f -s 200 -e trace=fcntl,write -o fork.trace ./inproc fork > fork.out
VIEW='NR == FNR { if ($2 ~ /^write\(1,/) role[$1] = substr($3, 2, 2); next }
$2 ~ /^write\(1,/ { s = $0; sub(/^[^"]*"/, "", s); sub(/\\n", [0-9]+\) += [0-9]+$/, "", s)
                    print s; if (s ~ /verify/) off = 1; on = !off; next }
on && $2 ~ /^fcntl\(/ { s = $0; sub(/^[0-9]+ +/, "", s); print "      " role[$1] " " s }'
awk "$VIEW" same.trace same.trace
# -> P1 mode same (c1 and c2 in P1): shop.db ready, 3 orders, journal_mode=delete
# -> P1 c1 = sqlite3_open(shop.db), fd 3
# -> P1 c2 = sqlite3_open(shop.db), fd 4
# -> P1 step 1: c1 BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->       P1 fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> P1   -> SQLITE_OK
# -> P1   c1=SHARED c2=NONE | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 2: c2 BEGIN; SELECT count(*), sum(amount) FROM orders;
# -> P1   -> SQLITE_OK
# -> P1   c1=SHARED c2=SHARED | inode nShared=2 nLock=2 eFileLock=SHARED pUnused=0
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 3: c1 UPDATE orders SET amount = amount + 100 WHERE id = 1;
# ->       P1 fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> P1   -> SQLITE_OK
# -> P1   c1=RESERVED c2=SHARED | inode nShared=2 nLock=2 eFileLock=RESERVED pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 4: c2 UPDATE orders SET amount = amount + 5 WHERE id = 2;
# -> P1   -> SQLITE_BUSY
# -> P1   c1=RESERVED c2=SHARED | inode nShared=2 nLock=2 eFileLock=RESERVED pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 5: c1 COMMIT;
# ->       P1 fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> P1   -> SQLITE_BUSY
# -> P1   c1=PENDING c2=SHARED | inode nShared=2 nLock=2 eFileLock=PENDING pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741824 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 6: c2 COMMIT;
# -> P1   -> SQLITE_OK
# -> P1   c1=PENDING c2=NONE | inode nShared=1 nLock=1 eFileLock=PENDING pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741824 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 7: c1 COMMIT;
# ->       P1 fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# ->       P1 fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1   -> SQLITE_OK
# -> P1   c1=NONE c2=NONE | inode nShared=0 nLock=0 eFileLock=NONE pUnused=0
# -> P1   /proc/locks: no lock on shop.db
# -> P1 verify with a new connection
# -> P1 final orders: 1:220 2:75 3:300
awk "$VIEW" fork.trace fork.trace
# -> P1 mode fork (c1 in P1, c2 in P2): shop.db ready, 3 orders, journal_mode=delete
# -> P2 c2 = sqlite3_open(shop.db), fd 7
# -> P1 c1 = sqlite3_open(shop.db), fd 7
# -> P1 step 1: c1 BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->       P1 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> P1   -> SQLITE_OK
# -> P2   c2=NONE | inode nShared=0 nLock=0 eFileLock=NONE pUnused=0
# -> P1   c1=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P2 step 2: c2 BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->       P2 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P2 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> P2   -> SQLITE_OK
# -> P2   c2=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   c1=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1   /proc/locks: P2 POSIX READ 1073741826 1073742335
# -> P1 step 3: c1 UPDATE orders SET amount = amount + 100 WHERE id = 1;
# ->       P1 fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> P1   -> SQLITE_OK
# -> P2   c2=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   c1=RESERVED | inode nShared=1 nLock=1 eFileLock=RESERVED pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1   /proc/locks: P2 POSIX READ 1073741826 1073742335
# -> P2 step 4: c2 UPDATE orders SET amount = amount + 5 WHERE id = 2;
# ->       P2 fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable)
# -> P2   -> SQLITE_BUSY
# -> P2   c2=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   c1=RESERVED | inode nShared=1 nLock=1 eFileLock=RESERVED pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1   /proc/locks: P2 POSIX READ 1073741826 1073742335
# -> P1 step 5: c1 COMMIT;
# ->       P1 fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN (Resource temporarily unavailable)
# -> P1   -> SQLITE_BUSY
# -> P2   c2=SHARED | inode nShared=1 nLock=1 eFileLock=SHARED pUnused=0
# -> P1   c1=PENDING | inode nShared=1 nLock=1 eFileLock=PENDING pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741824 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1   /proc/locks: P2 POSIX READ 1073741826 1073742335
# -> P2 step 6: c2 COMMIT;
# ->       P2 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P2   -> SQLITE_OK
# -> P2   c2=NONE | inode nShared=0 nLock=0 eFileLock=NONE pUnused=0
# -> P1   c1=PENDING | inode nShared=1 nLock=1 eFileLock=PENDING pUnused=0
# -> P1   /proc/locks: P1 POSIX WRITE 1073741824 1073741825
# -> P1   /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> P1 step 7: c1 COMMIT;
# ->       P1 fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# ->       P1 fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1   -> SQLITE_OK
# -> P2   c2=NONE | inode nShared=0 nLock=0 eFileLock=NONE pUnused=0
# -> P1   c1=NONE | inode nShared=0 nLock=0 eFileLock=NONE pUnused=0
# -> P1   /proc/locks: no lock on shop.db
# -> P1 verify with a new connection
# -> P1 final orders: 1:220 2:75 3:300
```

</details>

Hai chế độ cho cùng kết quả SQL ở mọi bước (`OK, OK, OK, BUSY, BUSY, OK, OK`) và cùng dữ liệu cuối `1:220 2:75 3:300`. Khác nhau ở chỗ quyết định:

- **`c2` đọc (bước 2).** Ở `same`, không có lời gọi `fcntl()` nào: `c2` đi nhánh 2, `nShared` lên 2, và `/proc/locks` vẫn chỉ một dòng `READ` của P1. Kernel thấy một reader dù có hai. Ở `fork`, P2 có `unixInodeInfo` riêng với `nShared=0`, nên gọi đủ 7 lời gọi như `c1`, và `/proc/locks` có hai dòng `READ`.
- **`c2` thử `UPDATE` (bước 4).** Ở `same`, `SQLITE_BUSY` đến mà không có `fcntl()` nào: `c2` ở SHARED, process ở RESERVED, nên nhánh 1 chặn. Ở `fork`, P2 gọi `WR R` và kernel trả `EAGAIN`.
- **`c1` `COMMIT` (bước 5).** Ở `same`, `c1` lấy được `WR P` rồi dừng ở nhánh 3, vì `nShared` là 2. Không có lời gọi nào trên S. Ở `fork`, `WR S` trả `EAGAIN` vì read lock của P2. Cả hai chế độ để `c1` ở PENDING.

Đếm lời gọi `fcntl()` theo từng bước: chế độ `same` có $7 + 0 + 1 + 0 + 1 + 0 + 4 = 13$ lời gọi, không lời gọi nào hỏng. Chế độ `fork` có $7 + 7 + 1 + 1 + 2 + 1 + 4 = 23$ lời gọi, hai lời gọi trả `EAGAIN`. Vì vậy `strace` và `/proc/locks` không đủ để giải thích `SQLITE_BUSY` giữa hai connection trong cùng process. Lần chạy dưới đây xác nhận hai `SQLITE_BUSY` của chế độ `same` đến từ đúng nhánh 1 và nhánh 3. Nó dùng lại chương trình trên, build với `-g -O0`, và đặt `dprintf` của gdb ở hai dòng `rc = SQLITE_BUSY;` trong `unixLock()`. Amalgamation không có chỉ thị `#line`, nên điểm dừng đặt theo số dòng của `sqlite3.c`. Lệnh `sed` đầu tiên in các dòng đó để thấy chúng trùng với [`os_unix.c` dòng 1946-1949](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1946-L1949) và [dòng 2030-2033](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2030-L2033).

<details>
<summary>Output</summary>

```bash
gcc -g -O0 -DHAVE_FDATASYNC=1 inproc.c -lm -o inproc_g
sed -n '42143,42146p;42227,42230p' sqlite3.c
# ->   if( (pFile->eFileLock!=pInode->eFileLock &&
# ->           (pInode->eFileLock>=PENDING_LOCK || eFileLock>SHARED_LOCK))
# ->   ){
# ->     rc = SQLITE_BUSY;
# ->   }else if( eFileLock==EXCLUSIVE_LOCK && pInode->nShared>1 ){
# ->     /* We are trying for an exclusive lock but another thread in this
# ->     ** same process is still holding a shared lock. */
# ->     rc = SQLITE_BUSY;
gdb -q -batch -ex 'dprintf sqlite3.c:42146,"  [gdb] os_unix.c:1949 BUSY: pFile->eFileLock=%d pInode->eFileLock=%d eFileLock=%d\n",pFile->eFileLock,pInode->eFileLock,eFileLock' -ex 'dprintf sqlite3.c:42230,"  [gdb] os_unix.c:2033 BUSY: pInode->nShared=%d eFileLock=%d\n",pInode->nShared,eFileLock' -ex 'run same' ./inproc_g 2>&1 | grep -E 'step|->|gdb'
# -> P1 step 1: c1 BEGIN; SELECT count(*), sum(amount) FROM orders;
# -> P1   -> SQLITE_OK
# -> P1 step 2: c2 BEGIN; SELECT count(*), sum(amount) FROM orders;
# -> P1   -> SQLITE_OK
# -> P1 step 3: c1 UPDATE orders SET amount = amount + 100 WHERE id = 1;
# -> P1   -> SQLITE_OK
# -> P1 step 4: c2 UPDATE orders SET amount = amount + 5 WHERE id = 2;
# ->   [gdb] os_unix.c:1949 BUSY: pFile->eFileLock=1 pInode->eFileLock=2 eFileLock=2
# -> P1   -> SQLITE_BUSY
# -> P1 step 5: c1 COMMIT;
# ->   [gdb] os_unix.c:2033 BUSY: pInode->nShared=2 eFileLock=4
# -> P1   -> SQLITE_BUSY
# -> P1 step 6: c2 COMMIT;
# -> P1   -> SQLITE_OK
# -> P1 step 7: c1 COMMIT;
# -> P1   -> SQLITE_OK
```

</details>

Dòng `[gdb] os_unix.c:1949 BUSY: pFile->eFileLock=1 pInode->eFileLock=2 eFileLock=2` là bước 4: `c2` ở SHARED (1), process ở RESERVED (2), `c2` xin RESERVED (2). Dòng `[gdb] os_unix.c:2033 BUSY: pInode->nShared=2 eFileLock=4` là bước 5: hai connection còn SHARED, `c1` xin EXCLUSIVE (4).

`unixInodeInfo` chỉ chung trong một bản SQLite của một process. Tài liệu nêu thêm hai hệ quả mà lab không đo. Nếu một chương trình link hai bản SQLite, mỗi bản có danh sách riêng và *"will be unable to work around the POSIX advisory locking quirks"* ([howtocorrupt mục 2.3](https://www.sqlite.org/howtocorrupt.html#multiple_copies_of_sqlite_linked_into_the_same_application)). Connection mở trước `fork()` thì mang theo struct của process cha: *"Do not open an SQLite database connection, then fork(), then try to use that database connection in the child process."* ([howtocorrupt mục 2.7](https://www.sqlite.org/howtocorrupt.html#fork)). Chương trình trên đóng mọi connection trước `fork()` vì lý do này.

### 4.3. close() và lock của process

Hệ quả thứ nhất ở mục 4.1 chạm tới ngay `sqlite3_close()`. Đóng fd của một connection sẽ xoá lock của mọi connection khác tới cùng file trong process. SQLite tránh bằng cách hoãn `close()`. Khi còn `unixFile` khác trên cùng inode đang giữ lock, *"the call to close() the file descriptor is deferred until all of the locks clear"* ([`os_unix.c` dòng 1246-1255](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1246-L1255)). Trong `unixClose()`, nếu `nLock` của inode khác 0 thì fd được đưa vào danh sách `pUnused` thay vì đóng ([`os_unix.c` dòng 2357-2364](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2357-L2364)).

Chương trình dưới đây mở `c1`, `c2` trong một process. `c1` mở transaction đọc, `c2` gọi `sqlite3_close()`, rồi `c1` `COMMIT`. Vòng thứ hai lặp lại, rồi mở thêm `c3` trong lúc `c1` còn đọc. `strace` ghi `openat`, `fcntl` và `close` trên `shop.db`.

<details>
<summary>Code</summary>

```c
// Shows SQLite's deferred close: while c1 holds a lock on shop.db, closing
// c2 does not close() its fd (that would drop c1's POSIX lock); the fd goes
// to unixInodeInfo.pUnused and is closed when c1's last lock is released.
// A later open of the same file reuses a parked fd instead of openat().
// Every printed line is one write(1), so under strace the syscalls of a
// step sit between its lines. Build and run (the awk filter is in the
// Output block):
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 deferclose.c -lm -o deferclose
//   strace -s 200 -e trace=openat,fcntl,close,write -o defer.trace ./deferclose > defer.out
#include "sqlite3.c"

static unsigned long lab_ino;
static unixInodeInfo *inode;
static sqlite3 *c1;

static void say(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (write(1, buf, n) != n) _exit(1);
}

static const char *lock_name(int e)
{
    static const char *names[] = {"NONE", "SHARED", "RESERVED", "PENDING", "EXCLUSIVE"};
    return names[e];
}

static const char *rc_name(int rc)
{
    if (rc == SQLITE_OK) return "SQLITE_OK";
    if (rc == SQLITE_BUSY) return "SQLITE_BUSY";
    return "other";
}

static unixFile *file_of(sqlite3 *db)
{
    sqlite3_file *fp = 0;
    sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &fp);
    return (unixFile *)fp;
}

// c1's lock level, then the shared unixInodeInfo with the fds in pUnused.
static void show_state(void)
{
    char fds[64] = "";
    for (UnixUnusedFd *p = inode->pUnused; p; p = p->pNext)
        snprintf(fds + strlen(fds), 16, "%s%d", fds[0] ? "," : "", p->fd);
    say("   c1=%s | inode nRef=%d nShared=%d nLock=%d eFileLock=%s pUnused=[%s]\n",
        lock_name(file_of(c1)->eFileLock), inode->nRef, inode->nShared, inode->nLock,
        lock_name(inode->eFileLock), fds);
}

struct lock_row {
    long long start;
    char text[128];
};

static int by_start(const void *a, const void *b)
{
    const struct lock_row *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return strcmp(x->text, y->text);
}

// The /proc/locks lines of shop.db as role, class, type, start, end,
// sorted by start offset (the kernel's order depends on the CPU).
static void show_locks(void)
{
    FILE *f = fopen("/proc/locks", "r");
    char line[256], cls[16], mode[16], type[16], start[32], end[32];
    struct lock_row rows[16];
    long pid;
    unsigned maj, min;
    unsigned long ino;
    int n = 0;
    while (fgets(line, sizeof line, f) && n < 16) {
        if (sscanf(line, "%*d: %15s %15s %15s %ld %x:%x:%lu %31s %31s",
                   cls, mode, type, &pid, &maj, &min, &ino, start, end) != 9)
            continue;
        if (ino != lab_ino) continue;
        rows[n].start = atoll(start);
        snprintf(rows[n].text, sizeof rows[n].text, "%s %s %s %s %s",
                 pid == getpid() ? "P1" : "other", cls, type, start, end);
        n++;
    }
    fclose(f);
    qsort(rows, n, sizeof rows[0], by_start);
    for (int k = 0; k < n; k++) say("   /proc/locks: %s\n", rows[k].text);
    if (n == 0) say("   /proc/locks: no lock on shop.db\n");
}

static void exec_step(const char *label, sqlite3 *db, const char *sql)
{
    say("%s %s\n", label, sql);
    say("   -> %s\n", rc_name(sqlite3_exec(db, sql, 0, 0, 0)));
}

static sqlite3 *open_step(const char *label, const char *name)
{
    sqlite3 *db;
    say("%s %s = sqlite3_open(shop.db)\n", label, name);
    sqlite3_open("shop.db", &db);
    say("   %s uses fd %d\n", name, file_of(db)->h);
    return db;
}

static void close_step(const char *label, const char *name, sqlite3 *db)
{
    say("%s sqlite3_close(%s), fd %d\n", label, name, file_of(db)->h);
    say("   -> %s\n", rc_name(sqlite3_close(db)));
}

static void make_db(void)
{
    sqlite3 *db;
    unlink("shop.db");
    sqlite3_open("shop.db", &db);
    sqlite3_exec(db,
                 "PRAGMA journal_mode=DELETE;"
                 "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT, amount INTEGER);"
                 "INSERT INTO orders VALUES (1, 'alice', 120), (2, 'bob', 75), (3, 'carol', 300);",
                 0, 0, 0);
    sqlite3_close(db);
}

int main(void)
{
    struct stat st;
    sqlite3 *c2, *c3;
    make_db();
    stat("shop.db", &st);
    lab_ino = st.st_ino;
    say("start: shop.db ready, 3 orders, journal_mode=delete\n");

    c1 = open_step("step 0:", "c1");
    inode = file_of(c1)->pInode;
    c2 = open_step("step 0:", "c2");
    show_state();

    exec_step("step 1: c1", c1, "BEGIN; SELECT count(*), sum(amount) FROM orders;");
    show_state();
    show_locks();

    close_step("step 2:", "c2", c2);
    show_state();
    show_locks();

    exec_step("step 3: c1", c1, "COMMIT;");
    show_state();
    show_locks();

    exec_step("step 4: c1", c1, "BEGIN; SELECT count(*), sum(amount) FROM orders;");
    c2 = open_step("step 5:", "c2");
    close_step("step 6:", "c2", c2);
    show_state();

    c3 = open_step("step 7:", "c3");
    show_state();

    exec_step("step 8: c1", c1, "COMMIT;");
    show_state();

    close_step("step 9:", "c3", c3);
    close_step("step 10:", "c1", c1);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 deferclose.c -lm -o deferclose
strace -s 200 -e trace=openat,fcntl,close,write -o defer.trace ./deferclose > defer.out
awk '/^openat\(.*\/shop\.db"/ { db[$NF] = 1; if (on) { s = $0; sub(/"\/[^"]*\//, "\".../", s); print "      " s } next }
/^write\(1,/ { s = $0; sub(/^[^"]*"/, "", s); sub(/\\n", [0-9]+\) += [0-9]+$/, "", s); print s; on = 1; next }
on && /^close\(/ { fd = $1; gsub(/[^0-9]/, "", fd); if (fd in db) { delete db[fd]; print "      " $0 } next }
on && /^fcntl\(/ { print "      " $0 }' defer.trace
# -> start: shop.db ready, 3 orders, journal_mode=delete
# -> step 0: c1 = sqlite3_open(shop.db)
# ->       openat(AT_FDCWD, ".../shop.db", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 3
# ->    c1 uses fd 3
# -> step 0: c2 = sqlite3_open(shop.db)
# ->       openat(AT_FDCWD, ".../shop.db", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 4
# ->    c2 uses fd 4
# ->    c1=NONE | inode nRef=2 nShared=0 nLock=0 eFileLock=NONE pUnused=[]
# -> step 1: c1 BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->    -> SQLITE_OK
# ->    c1=SHARED | inode nRef=2 nShared=1 nLock=1 eFileLock=SHARED pUnused=[]
# ->    /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> step 2: sqlite3_close(c2), fd 4
# ->    -> SQLITE_OK
# ->    c1=SHARED | inode nRef=1 nShared=1 nLock=1 eFileLock=SHARED pUnused=[4]
# ->    /proc/locks: P1 POSIX READ 1073741826 1073742335
# -> step 3: c1 COMMIT;
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->       close(4)                                = 0
# ->    -> SQLITE_OK
# ->    c1=NONE | inode nRef=1 nShared=0 nLock=0 eFileLock=NONE pUnused=[]
# ->    /proc/locks: no lock on shop.db
# -> step 4: c1 BEGIN; SELECT count(*), sum(amount) FROM orders;
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# ->    -> SQLITE_OK
# -> step 5: c2 = sqlite3_open(shop.db)
# ->       openat(AT_FDCWD, ".../shop.db", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 4
# ->    c2 uses fd 4
# -> step 6: sqlite3_close(c2), fd 4
# ->    -> SQLITE_OK
# ->    c1=SHARED | inode nRef=1 nShared=1 nLock=1 eFileLock=SHARED pUnused=[4]
# -> step 7: c3 = sqlite3_open(shop.db)
# ->    c3 uses fd 4
# ->    c1=SHARED | inode nRef=2 nShared=1 nLock=1 eFileLock=SHARED pUnused=[]
# -> step 8: c1 COMMIT;
# ->       fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# ->    -> SQLITE_OK
# ->    c1=NONE | inode nRef=2 nShared=0 nLock=0 eFileLock=NONE pUnused=[]
# -> step 9: sqlite3_close(c3), fd 4
# ->       close(4)                                = 0
# ->    -> SQLITE_OK
# -> step 10: sqlite3_close(c1), fd 3
# ->       close(3)                                = 0
# ->    -> SQLITE_OK
```

</details>

- **Bước 2.** `sqlite3_close(c2)` trả `SQLITE_OK` nhưng không có `close(4)`. fd 4 nằm trong `pUnused=[4]`, và read lock của `c1` vẫn trong `/proc/locks`.
- **Bước 3.** `COMMIT` của `c1` đưa `nShared` và `nLock` về 0. Thứ tự trong trace là `F_UNLCK` cả file trước, rồi `close(4)`: lúc fd 4 đóng, process không còn lock nào để mất ([`os_unix.c` dòng 2260-2266](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2260-L2266)).
- **Bước 7.** `c3` mở `shop.db` mà không có `openat`: `unixOpen()` lấy lại fd 4 từ `pUnused` qua `findReusableFd()` ([`os_unix.c` dòng 6629-6640](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6629-L6640)).

Cách hoãn này chỉ che được fd do SQLite mở. Tài liệu về cách làm hỏng database tả đúng trường hợp còn lại: một thread *"does an open(), a read() and then a close(). One would think this would be harmless. But the close() system call caused the locks held on the database by all the other threads to be dropped."* ([howtocorrupt mục 2.2](https://www.sqlite.org/howtocorrupt.html#posix_close_bug)). Chương trình dưới đây làm đúng việc đó trong process P1 đang giữ lock: mở `shop.db` bằng `open()`, đọc 15 byte đầu, đóng. Phần dưới gọi lời gọi đó là `close()` ngoài SQLite. Process P2 sau đó thử lấy lock. Có hai kịch bản: P1 là reader giữ SHARED (A), hoặc P1 là writer có `UPDATE` chưa commit và giữ RESERVED (B). Mỗi kịch bản có một lần chạy đối chứng không có `close()` ngoài SQLite. Ở A, P1 đặt `cache_size = 10`, nên lần đọc thứ hai phải đọc lại phần lớn page từ file. Ở B, P2 chèn 1 dòng hay 3000 dòng. `shop.db` có 20000 dòng trong 116 page. Mỗi ca chạy 5 lần.

<details>
<summary>Code</summary>

```c
/* closebug.c: a process that holds SQLite locks on shop.db runs
 * close(open("shop.db")) outside SQLite. The kernel drops every POSIX lock
 * of that process on the file, SQLite still believes it holds them, and a
 * second process gets locks that should have been refused.
 * P1 and P2 are separate processes made with fork(); the parent sends each
 * one command at a time over a pipe and waits for the reply, so every step
 * happens in a fixed order. Scenario A: P1 is a reader. Scenario B: P1 is a
 * writer with an uncommitted UPDATE. Each scenario also runs without the
 * stray close as a control. Every case runs RUNS times.
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall closebug.c sqlite3.o -lm -o closebug && ./closebug
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"

#define DB "shop.db"
#define RUNS 5

struct role {
  const char *name;
  pid_t pid;
  FILE *cmd;
  FILE *rep;
};

static struct role p1 = {"P1"}, p2 = {"P2"};
static const char *lock_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                  "EXCLUSIVE"};
static int verbose;
static char reply[512];

static void rc_text(sqlite3 *db, int rc, char *out, size_t n) {
  if (rc == SQLITE_OK)
    snprintf(out, n, "SQLITE_OK");
  else if (rc == SQLITE_BUSY)
    snprintf(out, n, "SQLITE_BUSY");
  else
    snprintf(out, n, "error %d (%s)", rc, sqlite3_errmsg(db));
}

/* Run sql and join column 0 of every row with "; ". */
static void query(sqlite3 *db, const char *sql, char *out, size_t n) {
  sqlite3_stmt *st;
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
  out[0] = 0;
  if (rc != SQLITE_OK) {
    rc_text(db, rc, out, n);
    return;
  }
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    size_t len = strlen(out);
    snprintf(out + len, n - len, "%s%s", len ? "; " : "",
             (const char *)sqlite3_column_text(st, 0));
    for (char *c = out + len; *c; c++)
      if (*c == '\n') *c = ' ';
  }
  if (rc != SQLITE_DONE) rc_text(db, rc, out, n);
  sqlite3_finalize(st);
}

static void child(int in_fd, int out_fd) {
  FILE *in = fdopen(in_fd, "r"), *out = fdopen(out_fd, "w");
  char line[512], res[512];
  sqlite3 *db = NULL;
  while (fgets(line, sizeof line, in)) {
    line[strcspn(line, "\n")] = 0;
    if (!strcmp(line, "open")) {
      rc_text(db, sqlite3_open(DB, &db), res, sizeof res);
      sqlite3_extended_result_codes(db, 1);
    } else if (!strncmp(line, "exec ", 5)) {
      rc_text(db, sqlite3_exec(db, line + 5, NULL, NULL, NULL), res,
              sizeof res);
    } else if (!strncmp(line, "query ", 6)) {
      query(db, line + 6, res, sizeof res);
    } else if (!strcmp(line, "lvl")) {
      int lvl = -1;
      sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
      snprintf(res, sizeof res, "%d (%s)", lvl, lock_name[lvl]);
    } else if (!strcmp(line, "stray")) {
      /* what a backup or file-type check would do: open, read, close */
      char hdr[16] = {0};
      int fd = open(DB, O_RDONLY);
      ssize_t got = read(fd, hdr, 15);
      close(fd);
      snprintf(res, sizeof res, "read %zd bytes \"%s\", closed the fd", got,
               hdr);
    } else {
      sqlite3_close(db);
      break;
    }
    fprintf(out, "%s\n", res);
    fflush(out);
  }
  _exit(0);
}

static void spawn(struct role *r, struct role *other) {
  int c[2], p[2];
  if (pipe(c) || pipe(p)) exit(1);
  fflush(stdout);
  r->pid = fork();
  if (r->pid == 0) {
    close(c[1]);
    close(p[0]);
    if (other->cmd) {
      close(fileno(other->cmd));
      close(fileno(other->rep));
    }
    child(c[0], p[1]);
  }
  close(c[0]);
  close(p[1]);
  r->cmd = fdopen(c[1], "w");
  r->rep = fdopen(p[0], "r");
}

static void finish(struct role *r) {
  fprintf(r->cmd, "quit\n");
  fclose(r->cmd);
  fclose(r->rep);
  waitpid(r->pid, NULL, 0);
  r->cmd = r->rep = NULL;
}

/* Send one command, wait for the reply, print it when verbose. */
static const char *ask(struct role *r, const char *label, const char *fmt,
                       ...) {
  char cmd[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(cmd, sizeof cmd, fmt, ap);
  va_end(ap);
  fprintf(r->cmd, "%s\n", cmd);
  fflush(r->cmd);
  if (!fgets(reply, sizeof reply, r->rep)) {
    fprintf(stderr, "%s died\n", r->name);
    exit(1);
  }
  reply[strcspn(reply, "\n")] = 0;
  if (verbose) printf("  %s %-44s -> %s\n", r->name, label, reply);
  return reply;
}

static const char *exec(struct role *r, const char *sql) {
  return ask(r, sql, "exec %s", sql);
}

static const char *lvl(struct role *r) {
  return ask(r, "LOCKSTATE (unixFile.eFileLock)", "lvl");
}

/* Print the POSIX locks on shop.db from /proc/locks, by role. */
static void show_locks(void) {
  struct stat sb;
  char line[256];
  int found = 0;
  FILE *f = fopen("/proc/locks", "r");
  if (!verbose) {
    fclose(f);
    return;
  }
  stat(DB, &sb);
  while (fgets(line, sizeof line, f)) {
    char type[16], adv[16], rw[16], start[32], end[32];
    unsigned maj, min;
    unsigned long ino;
    int pid;
    char *s = strchr(line, ':') + 1;
    while (*s == ' ' || *s == '-' || *s == '>') s++;
    if (sscanf(s, "%15s %15s %15s %d %x:%x:%lu %31s %31s", type, adv, rw,
               &pid, &maj, &min, &ino, start, end) != 9)
      continue;
    if (ino != sb.st_ino) continue;
    printf("     /proc/locks: %s %s %s %s %s\n",
           pid == p1.pid ? "P1" : pid == p2.pid ? "P2" : "other", type, rw,
           start, end);
    found = 1;
  }
  if (!found) printf("     /proc/locks: no lock on shop.db\n");
  fclose(f);
}

static unsigned be32(const unsigned char *b) {
  return (unsigned)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

/* Read the shop.db header and the journal start with plain read(); the
 * parent holds no lock, so its close() cannot drop anybody's lock. */
static void show_files(void) {
  unsigned char hdr[100], jr[8];
  struct stat sb;
  int fd;
  if (!verbose) return;
  fd = open(DB, O_RDONLY);
  if (pread(fd, hdr, sizeof hdr, 0) != sizeof hdr)
    memset(hdr, 0, sizeof hdr);
  close(fd);
  printf("     shop.db header: change counter %u, page count %u,"
         " version-valid-for %u\n",
         be32(hdr + 24), be32(hdr + 28), be32(hdr + 92));
  if (stat(DB "-journal", &sb)) {
    printf("     shop.db-journal: absent\n");
    return;
  }
  fd = open(DB "-journal", O_RDONLY);
  if (pread(fd, jr, sizeof jr, 0) != sizeof jr) memset(jr, 0, sizeof jr);
  close(fd);
  printf("     shop.db-journal: %lld bytes, first 8 bytes"
         " %02x%02x%02x%02x%02x%02x%02x%02x\n",
         (long long)sb.st_size, jr[0], jr[1], jr[2], jr[3], jr[4], jr[5],
         jr[6], jr[7]);
}

static void make_db(void) {
  sqlite3 *db;
  unlink(DB);
  unlink(DB "-journal");
  sqlite3_open(DB, &db);
  sqlite3_exec(db,
               "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
               " amount INTEGER);"
               "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
               " WHERE i < 20000)"
               " INSERT INTO orders SELECT i,"
               " printf('customer-%03d', i % 500),"
               " (i * 37) % 1000 FROM n;",
               NULL, NULL, NULL);
  sqlite3_close(db);
}

static void start_roles(void) {
  make_db();
  spawn(&p1, &p2);
  spawn(&p2, &p1);
  ask(&p1, "sqlite3_open(\"shop.db\")", "open");
  ask(&p2, "sqlite3_open(\"shop.db\")", "open");
}

static void stray_close(void) {
  ask(&p1, "close(open(\"shop.db\", O_RDONLY))", "stray");
  lvl(&p1);
  show_locks();
}

static void scenario_a(int stray, char *outcome, size_t n) {
  char rc2[64];
  long long s0, s1;
  start_roles();
  exec(&p1, "PRAGMA cache_size = 10");
  exec(&p1, "BEGIN");
  s0 = atoll(ask(&p1, "SELECT sum(amount) FROM orders", "query SELECT"
                 " sum(amount) FROM orders"));
  lvl(&p1);
  show_locks();
  if (stray) stray_close();
  snprintf(rc2, sizeof rc2, "%s", exec(&p2, "BEGIN EXCLUSIVE"));
  lvl(&p2);
  show_locks();
  if (!strcmp(rc2, "SQLITE_OK")) {
    exec(&p2, "UPDATE orders SET amount = amount + 1 WHERE id <= 1000");
    exec(&p2, "COMMIT");
  }
  s1 = atoll(ask(&p1, "SELECT sum(amount) FROM orders (same txn)",
                 "query SELECT sum(amount) FROM orders"));
  exec(&p1, "COMMIT");
  finish(&p1);
  finish(&p2);
  snprintf(outcome, n,
           "P2 BEGIN EXCLUSIVE %s; P1 sum inside one read txn: %lld then"
           " %lld (diff %lld)",
           rc2, s0, s1, s1 - s0);
}

static void scenario_b(int stray, int p2_rows, char *outcome, size_t n) {
  char rc2[64] = "-", c2[64] = "-", c1[96], view2[64], amt[96], late[96],
       total[96], integ[256];
  sqlite3 *db;
  start_roles();
  exec(&p1, "BEGIN");
  exec(&p1, "UPDATE orders SET amount = amount + 100 WHERE id = 1");
  lvl(&p1);
  show_locks();
  show_files();
  if (stray) stray_close();
  snprintf(rc2, sizeof rc2, "%s", exec(&p2, "BEGIN IMMEDIATE"));
  lvl(&p2);
  if (!strcmp(rc2, "SQLITE_OK")) {
    char ins[256];
    snprintf(ins, sizeof ins,
             "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
             " WHERE i < %d) INSERT INTO orders(customer, amount)"
             " SELECT 'late-order', 777 FROM n",
             p2_rows);
    exec(&p2, "UPDATE orders SET amount = amount + 1 WHERE id = 1");
    ask(&p2, p2_rows == 1 ? "INSERT 1 'late-order' row"
                          : "INSERT 3000 'late-order' rows",
        "exec %s", ins);
    show_locks();
    show_files();
    snprintf(c2, sizeof c2, "%s", exec(&p2, "COMMIT"));
    show_files();
  }
  snprintf(c1, sizeof c1, "%s", exec(&p1, "COMMIT"));
  lvl(&p1);
  show_files();
  snprintf(view2, sizeof view2, "%s",
           ask(&p2, "SELECT amount FROM orders WHERE id = 1",
               "query SELECT amount FROM orders WHERE id = 1"));
  finish(&p1);
  finish(&p2);

  /* fresh connection in the parent, after both roles have exited */
  sqlite3_open(DB, &db);
  query(db, "SELECT amount FROM orders WHERE id = 1", amt, sizeof amt);
  query(db, "SELECT count(*) FROM orders WHERE customer = 'late-order'", late,
        sizeof late);
  query(db, "SELECT count(*) FROM orders", total, sizeof total);
  query(db, "PRAGMA integrity_check(3)", integ, sizeof integ);
  sqlite3_close(db);
  if (verbose) {
    printf("  fresh connection: id=1 amount %s, late-order rows %s,"
           " count(*) %s\n", amt, late, total);
    printf("  fresh connection: PRAGMA integrity_check -> %s\n", integ);
  }
  snprintf(outcome, n,
           "P2 BEGIN IMMEDIATE %s, P2 COMMIT %s, P1 COMMIT %s; P2 view of"
           " id=1: %s; fresh: id=1 amount %s, late-order rows %s,"
           " integrity %s",
           rc2, c2, c1, view2, amt, late, integ);
}

static void tally(const char *title, char out[RUNS][1024]) {
  int done[RUNS] = {0};
  printf("%s: outcomes of %d runs\n", title, RUNS);
  for (int i = 0; i < RUNS; i++) {
    int cnt = 0;
    if (done[i]) continue;
    for (int j = i; j < RUNS; j++)
      if (!strcmp(out[i], out[j])) {
        done[j] = 1;
        cnt++;
      }
    printf("  %d x %s\n", cnt, out[i]);
  }
}

int main(void) {
  char out[RUNS][1024];
  char pages[64];
  sqlite3 *db;
  make_db();
  sqlite3_open(DB, &db);
  query(db, "SELECT count(*) || ' rows, ' || (SELECT page_count FROM"
            " pragma_page_count) || ' pages of ' || (SELECT page_size FROM"
            " pragma_page_size) || ' bytes' FROM orders",
        pages, sizeof pages);
  sqlite3_close(db);
  printf("SQLite %s, shop.db orders: %s\n", sqlite3_libversion(), pages);

  struct {
    const char *title;
    char kind;
    int stray, rows;
  } cases[] = {
      {"A control (no stray close)", 'A', 0, 0},
      {"A reader + stray close", 'A', 1, 0},
      {"B control (no stray close)", 'B', 0, 1},
      {"B writer + stray close, P2 inserts 1 row", 'B', 1, 1},
      {"B writer + stray close, P2 inserts 3000 rows", 'B', 1, 3000},
  };
  for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
    printf("\n== %s: run 1 trace\n", cases[c].title);
    for (int r = 0; r < RUNS; r++) {
      verbose = (r == 0);
      if (cases[c].kind == 'A')
        scenario_a(cases[c].stray, out[r], sizeof out[r]);
      else
        scenario_b(cases[c].stray, cases[c].rows, out[r], sizeof out[r]);
    }
    tally(cases[c].title, out);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall closebug.c sqlite3.o -lm -o closebug && ./closebug
# -> SQLite 3.53.4, shop.db orders: 20000 rows, 116 pages of 4096 bytes
# ->
# -> == A control (no stray close): run 1 trace
# ->   P1 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P2 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P1 PRAGMA cache_size = 10                       -> SQLITE_OK
# ->   P1 BEGIN                                        -> SQLITE_OK
# ->   P1 SELECT sum(amount) FROM orders               -> 9990000
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 1 (SHARED)
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->   P2 BEGIN EXCLUSIVE                              -> SQLITE_BUSY
# ->   P2 LOCKSTATE (unixFile.eFileLock)               -> 0 (NONE)
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->   P1 SELECT sum(amount) FROM orders (same txn)    -> 9990000
# ->   P1 COMMIT                                       -> SQLITE_OK
# -> A control (no stray close): outcomes of 5 runs
# ->   5 x P2 BEGIN EXCLUSIVE SQLITE_BUSY; P1 sum inside one read txn: 9990000 then 9990000 (diff 0)
# ->
# -> == A reader + stray close: run 1 trace
# ->   P1 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P2 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P1 PRAGMA cache_size = 10                       -> SQLITE_OK
# ->   P1 BEGIN                                        -> SQLITE_OK
# ->   P1 SELECT sum(amount) FROM orders               -> 9990000
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 1 (SHARED)
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->   P1 close(open("shop.db", O_RDONLY))             -> read 15 bytes "SQLite format 3", closed the fd
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 1 (SHARED)
# ->      /proc/locks: no lock on shop.db
# ->   P2 BEGIN EXCLUSIVE                              -> SQLITE_OK
# ->   P2 LOCKSTATE (unixFile.eFileLock)               -> 4 (EXCLUSIVE)
# ->      /proc/locks: P2 POSIX WRITE 1073741824 1073742335
# ->   P2 UPDATE orders SET amount = amount + 1 WHERE id <= 1000 -> SQLITE_OK
# ->   P2 COMMIT                                       -> SQLITE_OK
# ->   P1 SELECT sum(amount) FROM orders (same txn)    -> 9991000
# ->   P1 COMMIT                                       -> SQLITE_OK
# -> A reader + stray close: outcomes of 5 runs
# ->   5 x P2 BEGIN EXCLUSIVE SQLITE_OK; P1 sum inside one read txn: 9990000 then 9991000 (diff 1000)
# ->
# -> == B control (no stray close): run 1 trace
# ->   P1 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P2 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P1 BEGIN                                        -> SQLITE_OK
# ->   P1 UPDATE orders SET amount = amount + 100 WHERE id = 1 -> SQLITE_OK
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->      /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->      shop.db header: change counter 2, page count 116, version-valid-for 2
# ->      shop.db-journal: 4616 bytes, first 8 bytes 0000000000000000
# ->   P2 BEGIN IMMEDIATE                              -> SQLITE_BUSY
# ->   P2 LOCKSTATE (unixFile.eFileLock)               -> 0 (NONE)
# ->   P1 COMMIT                                       -> SQLITE_OK
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 0 (NONE)
# ->      shop.db header: change counter 3, page count 116, version-valid-for 3
# ->      shop.db-journal: absent
# ->   P2 SELECT amount FROM orders WHERE id = 1       -> 137
# ->   fresh connection: id=1 amount 137, late-order rows 0, count(*) 20000
# ->   fresh connection: PRAGMA integrity_check -> ok
# -> B control (no stray close): outcomes of 5 runs
# ->   5 x P2 BEGIN IMMEDIATE SQLITE_BUSY, P2 COMMIT -, P1 COMMIT SQLITE_OK; P2 view of id=1: 137; fresh: id=1 amount 137, late-order rows 0, integrity ok
# ->
# -> == B writer + stray close, P2 inserts 1 row: run 1 trace
# ->   P1 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P2 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P1 BEGIN                                        -> SQLITE_OK
# ->   P1 UPDATE orders SET amount = amount + 100 WHERE id = 1 -> SQLITE_OK
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->      /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->      shop.db header: change counter 2, page count 116, version-valid-for 2
# ->      shop.db-journal: 4616 bytes, first 8 bytes 0000000000000000
# ->   P1 close(open("shop.db", O_RDONLY))             -> read 15 bytes "SQLite format 3", closed the fd
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->      /proc/locks: no lock on shop.db
# ->   P2 BEGIN IMMEDIATE                              -> SQLITE_OK
# ->   P2 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->   P2 UPDATE orders SET amount = amount + 1 WHERE id = 1 -> SQLITE_OK
# ->   P2 INSERT 1 'late-order' row                    -> SQLITE_OK
# ->      /proc/locks: P2 POSIX WRITE 1073741825 1073741825
# ->      /proc/locks: P2 POSIX READ 1073741826 1073742335
# ->      shop.db header: change counter 2, page count 116, version-valid-for 2
# ->      shop.db-journal: 8720 bytes, first 8 bytes 0000000000000000
# ->   P2 COMMIT                                       -> SQLITE_OK
# ->      shop.db header: change counter 3, page count 116, version-valid-for 3
# ->      shop.db-journal: absent
# ->   P1 COMMIT                                       -> error 5898 (disk I/O error)
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 0 (NONE)
# ->      shop.db header: change counter 3, page count 116, version-valid-for 3
# ->      shop.db-journal: absent
# ->   P2 SELECT amount FROM orders WHERE id = 1       -> 38
# ->   fresh connection: id=1 amount 137, late-order rows 1, count(*) 20001
# ->   fresh connection: PRAGMA integrity_check -> ok
# -> B writer + stray close, P2 inserts 1 row: outcomes of 5 runs
# ->   5 x P2 BEGIN IMMEDIATE SQLITE_OK, P2 COMMIT SQLITE_OK, P1 COMMIT error 5898 (disk I/O error); P2 view of id=1: 38; fresh: id=1 amount 137, late-order rows 1, integrity ok
# ->
# -> == B writer + stray close, P2 inserts 3000 rows: run 1 trace
# ->   P1 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P2 sqlite3_open("shop.db")                      -> SQLITE_OK
# ->   P1 BEGIN                                        -> SQLITE_OK
# ->   P1 UPDATE orders SET amount = amount + 100 WHERE id = 1 -> SQLITE_OK
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->      /proc/locks: P1 POSIX WRITE 1073741825 1073741825
# ->      /proc/locks: P1 POSIX READ 1073741826 1073742335
# ->      shop.db header: change counter 2, page count 116, version-valid-for 2
# ->      shop.db-journal: 4616 bytes, first 8 bytes 0000000000000000
# ->   P1 close(open("shop.db", O_RDONLY))             -> read 15 bytes "SQLite format 3", closed the fd
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->      /proc/locks: no lock on shop.db
# ->   P2 BEGIN IMMEDIATE                              -> SQLITE_OK
# ->   P2 LOCKSTATE (unixFile.eFileLock)               -> 2 (RESERVED)
# ->   P2 UPDATE orders SET amount = amount + 1 WHERE id = 1 -> SQLITE_OK
# ->   P2 INSERT 3000 'late-order' rows                -> SQLITE_OK
# ->      /proc/locks: P2 POSIX WRITE 1073741825 1073741825
# ->      /proc/locks: P2 POSIX READ 1073741826 1073742335
# ->      shop.db header: change counter 2, page count 116, version-valid-for 2
# ->      shop.db-journal: 16928 bytes, first 8 bytes 0000000000000000
# ->   P2 COMMIT                                       -> SQLITE_OK
# ->      shop.db header: change counter 3, page count 132, version-valid-for 3
# ->      shop.db-journal: absent
# ->   P1 COMMIT                                       -> error 5898 (disk I/O error)
# ->   P1 LOCKSTATE (unixFile.eFileLock)               -> 0 (NONE)
# ->      shop.db header: change counter 3, page count 116, version-valid-for 3
# ->      shop.db-journal: absent
# ->   P2 SELECT amount FROM orders WHERE id = 1       -> 137
# ->   fresh connection: id=1 amount 137, late-order rows error 11 (database disk image is malformed), count(*) error 11 (database disk image is malformed)
# ->   fresh connection: PRAGMA integrity_check -> *** in database main *** Tree 2 page 2 cell 0: invalid page number 132 Tree 2 page 2 cell 128: invalid page number 131 Tree 2 page 2 cell 127: invalid page number 130
# -> B writer + stray close, P2 inserts 3000 rows: outcomes of 5 runs
# ->   5 x P2 BEGIN IMMEDIATE SQLITE_OK, P2 COMMIT SQLITE_OK, P1 COMMIT error 5898 (disk I/O error); P2 view of id=1: 137; fresh: id=1 amount 137, late-order rows error 11 (database disk image is malformed), integrity *** in database main *** Tree 2 page 2 cell 0: invalid page number 132 Tree 2 page 2 cell 128: invalid page number 131 Tree 2 page 2 cell 127: invalid page number 130
```

</details>

Mọi ca ra cùng một kết quả ở 5 trên 5 lần chạy. Sau `close()` ngoài SQLite, `LOCKSTATE` của P1 không đổi, nhưng `/proc/locks` không còn lock nào. SQLite chỉ đổi `eFileLock` khi chính nó gọi `unixLock()` hay `unixUnlock()`, nên không biết lock đã mất.

- **Kịch bản A.** Ở lần chạy đối chứng, `BEGIN EXCLUSIVE` của P2 nhận `SQLITE_BUSY`. Sau `close()` ngoài SQLite, P2 lấy được EXCLUSIVE, cộng 1 vào 1000 dòng và commit. P1 đọc `sum(amount)` hai lần trong cùng một transaction đọc và thấy 9990000 rồi 9991000. Pager chỉ kiểm file có đổi không ở đầu transaction đọc ([`pager.c` dòng 5312](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5312)). Giữa transaction, nó tin SHARED giữ file đứng yên, nên page nào không có trong cache 10 page thì đọc thẳng từ file.
- **Kịch bản B, P2 chèn 1 dòng.** P2 `BEGIN IMMEDIATE` thành công, nên hai connection cùng tin mình giữ RESERVED. P2 cộng 1 vào dòng `id = 1`, chèn một dòng, commit và xoá journal. `COMMIT` của P1 lấy được EXCLUSIVE, vì P2 đã bỏ lock. P1 ghi các page của mình vào file, rồi xoá journal theo tên và nhận `ENOENT`, vì P2 đã xoá file đó ([`os_unix.c` dòng 6841-6847](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6841-L6847)). Lỗi 5898 là `SQLITE_IOERR_DELETE_NOENT`, định nghĩa là `(SQLITE_IOERR | (23<<8))` với `SQLITE_IOERR` bằng 10 ([`sqlite.h.in` dòng 460](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L460), [dòng 528](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L528)), tức $10 + 23 \times 256 = 5898$. Lúc đó các page của P1 đã nằm trong file. Connection mới đọc ra `id = 1` bằng 137, giống lần chạy đối chứng chỉ có `+ 100` của P1. Nếu cả hai transaction cùng có hiệu lực thì phải là 138. Lần cộng 1 của P2 đã mất, còn dòng P2 chèn vẫn còn. Transaction đã commit của P2 chỉ còn một nửa, và `integrity_check` vẫn báo `ok`.
- **Kịch bản B, P2 chèn 3000 dòng.** P2 làm file lớn từ 116 lên 132 page. P1 ghi lại page 1 của nó, trong đó số page vẫn là 116, trong khi b-tree của P2 trỏ tới các page mới. Connection mới nhận `database disk image is malformed`, và `integrity_check` báo `invalid page number 132`.
- **P2 không coi journal của P1 là hot journal.** Ở cả hai ca B, lúc P2 `BEGIN IMMEDIATE`, journal của P1 còn trên đĩa và không process nào giữ RESERVED. Nhưng 8 byte đầu của journal vẫn là 0, như dòng `first 8 bytes 0000000000000000`. Ở `synchronous` mặc định, pager ghi 0 vào chỗ magic khi tạo journal, và chỉ ghi magic thật khi sync journal ([`pager.c` dòng 1495-1502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1502)). Journal chỉ là hot khi byte đầu tiên khác 0 ([`pager.c` dòng 5251](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5251)), nên P2 bỏ qua journal đó và ghi journal của mình đè lên cùng file.
- **P2 đọc ra giá trị khác connection mới.** Sau hai commit, `SELECT` của P2 ra 38 ở ca 1 dòng, nhưng 137 ở ca 3000 dòng. Ở đầu mỗi transaction đọc, pager đọc 16 byte ở offset 24 của file, bắt đầu bằng bộ đếm thay đổi và số page, và chỉ bỏ cache khi chúng khác bản đã nhớ ([`pager.c` dòng 5456-5465](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5456-L5465)). Bản nhớ được cập nhật mỗi lần chính connection đó ghi page 1 ([`pager.c` dòng 4529-4535](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4529-L4535)). Ở ca 1 dòng, sau commit của P1, file có bộ đếm 3 và 116 page, trùng bản P2 nhớ từ commit của chính nó. P2 giữ cache và đọc ra 38, giá trị nó tự commit. Ở ca 3000 dòng, P2 nhớ 132 page còn file ghi 116, nên P2 bỏ cache và đọc ra 137 từ file.

> Một lần `close()` ngoài SQLite trên file database bỏ mọi lock của process, và SQLite không biết. Ở các lần chạy trên, hậu quả đi từ một transaction đọc thấy hai tổng khác nhau, tới một lần ghi đã commit bị mất mà `integrity_check` vẫn báo `ok`, tới một database hỏng.

Lý do howtocorrupt khuyên: *"developers should be careful to never use close() on an SQLite database file while one or more database connections are open, even in other threads."* ([howtocorrupt mục 2.2](https://www.sqlite.org/howtocorrupt.html#posix_close_bug)). Từ 3.51.0, SQLite có thêm một lớp phòng thủ cho WAL mode, mục 8.2 chỉ ra nó trong trace.

## 5. Lock trong một transaction

Mục 2 tới 4 xét từng bước chuyển. Mục này xét từ phía câu lệnh SQL: câu nào lấy mức nào, và giữ tới khi nào.

### 5.1. Autocommit và ba kiểu BEGIN

SQLite chỉ đọc ghi file database bên trong một transaction: *"No reads or writes occur except within a transaction. Any command that accesses the database (basically, any SQL command, except a few PRAGMA statements) will automatically start a transaction if one is not already in effect. Automatically started transactions are committed when the last SQL statement finishes."* ([lang_transaction mục 2](https://www.sqlite.org/lang_transaction.html#transactions)). `BEGIN` tắt chế độ tự commit đó, và có ba kiểu ([lang_transaction mục 2.2](https://www.sqlite.org/lang_transaction.html#deferred_immediate_and_exclusive_transactions)):

- **DEFERRED**, kiểu mặc định: *"DEFERRED means that the transaction does not actually start until the database is first accessed."*
- **IMMEDIATE**: *"IMMEDIATE causes the database connection to start a new write immediately, without waiting for a write statement."*
- **EXCLUSIVE**: *"EXCLUSIVE is similar to IMMEDIATE in that a write transaction is started immediately. EXCLUSIVE and IMMEDIATE are the same in WAL mode, but in other journaling modes, EXCLUSIVE prevents other database connections from reading the database while the transaction is underway."*

Chương trình dưới đây chạy bảy kịch bản trên một connection tới `shop.db` (`journal_mode=DELETE`). Không có connection nào khác, nên mọi lời gọi lock thành công ngay. Kịch bản 1 và 2 là `SELECT` và `INSERT` ở autocommit. Kịch bản 3, 4, 5 mở transaction bằng `BEGIN`, `BEGIN IMMEDIATE` và `BEGIN EXCLUSIVE`. Kịch bản 6 là `BEGIN; COMMIT` rỗng, kịch bản 7 là `BEGIN; INSERT; ROLLBACK`. Chương trình in mỗi lời gọi `fcntl()` ngay dưới câu lệnh gây ra nó, bằng cách thay system call như ở mục 2.1. Sau mỗi câu lệnh, nó in `LOCKSTATE` và `sqlite3_txn_state()`, tức trạng thái transaction ở tầng btree. Cùng chương trình chạy lại dưới `strace`, và số lời gọi đếm từ trace của mỗi kịch bản phải bằng số chương trình tự đếm.

<details>
<summary>Code</summary>

```c
/* Which POSIX lock each SQL statement takes and releases in SQLite 3.53.4
 * (rollback journal). The unix VFS fcntl() is replaced through
 * xSetSystemCall("fcntl"), so every lock request is printed next to the
 * statement that made it, followed by SQLITE_FCNTL_LOCKSTATE
 * (unixFile.eFileLock) and sqlite3_txn_state(). "P+n" is the lock offset
 * minus PENDING_BYTE (0x40000000).
 *   ./txn      seven flows in journal_mode=DELETE
 *   ./txn hot  first read of a transaction in DELETE, then in PERSIST
 *              (run under strace; markers are written to stdout)
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 txn.c -lm -o txn && ./txn
 */
#include "sqlite3.c"
#include <stdarg.h>

static sqlite3_syscall_ptr real_fcntl;
static int tracing;      /* count and print lock calls only inside a statement */
static int verbose = 1;  /* print each lock call */
static int n_calls;

static const char *lock_names[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                   "EXCLUSIVE"};
static const char *txn_names[] = {"NONE", "READ", "WRITE"};

static const char *type_name(int t) {
  if (t == F_RDLCK) return "F_RDLCK";
  if (t == F_WRLCK) return "F_WRLCK";
  if (t == F_UNLCK) return "F_UNLCK";
  return "?";
}

static const char *region(off_t start, off_t len) {
  if (start == 0 && len == 0) return "whole file";
  if (start == PENDING_BYTE && len == 1) return "PENDING byte";
  if (start == RESERVED_BYTE && len == 1) return "RESERVED byte";
  if (start == PENDING_BYTE && len == 2) return "PENDING+RESERVED bytes";
  if (start == SHARED_FIRST && len == SHARED_SIZE) return "SHARED range";
  return "other";
}

static int hook_fcntl(int fd, int op, ...) {
  int (*f)(int, int, ...) = (int (*)(int, int, ...))real_fcntl;
  va_list ap;
  va_start(ap, op);
  if (op != F_SETLK && op != F_GETLK) {
    long v = va_arg(ap, long);
    va_end(ap);
    return f(fd, op, v);
  }
  struct flock *lk = va_arg(ap, struct flock *);
  va_end(ap);
  int req_type = lk->l_type;
  off_t start = lk->l_start, len = lk->l_len;
  int rc = f(fd, op, lk);
  if (tracing) {
    n_calls++;
    if (verbose) {
      char rel[32] = "";
      if (start >= PENDING_BYTE)
        snprintf(rel, sizeof rel, " (P+%lld)",
                 (long long)(start - PENDING_BYTE));
      printf("      fcntl(%s, %s) start=0x%llx%s len=%lld  %s",
             op == F_SETLK ? "F_SETLK" : "F_GETLK", type_name(req_type),
             (long long)start, rel, (long long)len, region(start, len));
      if (op == F_GETLK)
        printf(" -> l_type=%s\n", type_name(lk->l_type));
      else
        printf(" -> %d\n", rc);
    }
  }
  return rc;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

static void print_state(sqlite3 *db, const char *when, int calls) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  int txn = sqlite3_txn_state(db, "main");
  printf("      %s: LOCKSTATE=%d %s, txn_state=%s", when, lvl, lock_names[lvl],
         txn_names[txn]);
  if (calls >= 0) printf(", lock calls=%d", calls);
  printf("\n");
}

/* Prepare, step to the end, finalize; return number of lock calls made. */
static int run(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int rc, first = 1, before = n_calls;
  if (verbose) printf("    %s\n", sql);
  tracing = 1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    if (first && verbose) print_state(db, "at first ROW", -1);
    first = 0;
  }
  if (rc != SQLITE_DONE) die(db, sql);
  sqlite3_finalize(st);
  tracing = 0;
  if (verbose) print_state(db, "after", n_calls - before);
  return n_calls - before;
}

static void flow(sqlite3 *db, int no, const char *title, const char **sqls) {
  int total = 0;
  printf("== flow %d: %s\n", no, title);
  for (int i = 0; sqls[i]; i++) total += run(db, sqls[i]);
  printf("   flow %d total: %d lock calls\n", no, total);
}

static sqlite3 *open_shop(void) {
  sqlite3 *db;
  unlink("shop.db");
  unlink("shop.db-journal");
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "open");
  if (sqlite3_exec(db,
                   "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
                   " amount INTEGER);"
                   "INSERT INTO orders(customer, amount) VALUES"
                   " ('Minh', 250), ('Hoa', 90), ('Tuan', 410);",
                   0, 0, 0) != SQLITE_OK)
    die(db, "setup");
  return db;
}

#define INS "INSERT INTO orders(customer, amount) VALUES ('Lan', 120)"
#define SEL "SELECT count(*) FROM orders"

static void flows(void) {
  sqlite3 *db = open_shop();
  printf("PENDING_BYTE=0x%x RESERVED_BYTE=0x%x SHARED_FIRST=0x%x "
         "SHARED_SIZE=%d\n",
         PENDING_BYTE, RESERVED_BYTE, SHARED_FIRST, SHARED_SIZE);
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &st, 0);
  sqlite3_step(st);
  printf("journal_mode=%s\n", sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  print_state(db, "start", -1);

  const char *f1[] = {SEL, 0};
  const char *f2[] = {INS, 0};
  const char *f3[] = {"BEGIN", SEL, INS, "COMMIT", 0};
  const char *f4[] = {"BEGIN IMMEDIATE", SEL, INS, "COMMIT", 0};
  const char *f5[] = {"BEGIN EXCLUSIVE", SEL, "COMMIT", 0};
  const char *f6[] = {"BEGIN", "COMMIT", 0};
  const char *f7[] = {"BEGIN", INS, "ROLLBACK", 0};
  flow(db, 1, "autocommit SELECT", f1);
  flow(db, 2, "autocommit INSERT", f2);
  flow(db, 3, "BEGIN (DEFERRED); SELECT; INSERT; COMMIT", f3);
  flow(db, 4, "BEGIN IMMEDIATE; SELECT; INSERT; COMMIT", f4);
  flow(db, 5, "BEGIN EXCLUSIVE; SELECT; COMMIT", f5);
  flow(db, 6, "BEGIN; COMMIT", f6);
  flow(db, 7, "BEGIN; INSERT; ROLLBACK", f7);
  sqlite3_close(db);
}

static void marker(const char *text) {
  printf("== %s\n", text);
}

static void hot(void) {
  sqlite3 *db = open_shop();
  struct stat sb;
  verbose = 0;
  marker("DELETE: SELECT");
  run(db, SEL);
  marker("set PERSIST");
  sqlite3_exec(db, "PRAGMA journal_mode=PERSIST", 0, 0, 0);
  marker("PERSIST: INSERT");
  run(db, INS);
  marker("PERSIST: SELECT #1");
  run(db, SEL);
  marker("PERSIST: SELECT #2");
  run(db, SEL);
  marker("end");
  if (stat("shop.db-journal", &sb) == 0)
    printf("shop.db-journal kept, %lld bytes\n", (long long)sb.st_size);
  sqlite3_close(db);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  real_fcntl = vfs->xGetSystemCall(vfs, "fcntl");
  vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)hook_fcntl);
  if (argc > 1 && strcmp(argv[1], "hot") == 0)
    hot();
  else
    flows();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 txn.c -lm -o txn && ./txn
# -> PENDING_BYTE=0x40000000 RESERVED_BYTE=0x40000001 SHARED_FIRST=0x40000002 SHARED_SIZE=510
# -> journal_mode=delete
# ->       start: LOCKSTATE=0 NONE, txn_state=NONE
# -> == flow 1: autocommit SELECT
# ->     SELECT count(*) FROM orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       at first ROW: LOCKSTATE=1 SHARED, txn_state=READ
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=4
# ->    flow 1 total: 4 lock calls
# -> == flow 2: autocommit INSERT
# ->     INSERT INTO orders(customer, amount) VALUES ('Lan', 120)
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 (P+1) len=1  RESERVED byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=2  PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=9
# ->    flow 2 total: 9 lock calls
# -> == flow 3: BEGIN (DEFERRED); SELECT; INSERT; COMMIT
# ->     BEGIN
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=0
# ->     SELECT count(*) FROM orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       at first ROW: LOCKSTATE=1 SHARED, txn_state=READ
# ->       after: LOCKSTATE=1 SHARED, txn_state=READ, lock calls=3
# ->     INSERT INTO orders(customer, amount) VALUES ('Lan', 120)
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 (P+1) len=1  RESERVED byte -> 0
# ->       after: LOCKSTATE=2 RESERVED, txn_state=WRITE, lock calls=1
# ->     COMMIT
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=2  PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=5
# ->    flow 3 total: 9 lock calls
# -> == flow 4: BEGIN IMMEDIATE; SELECT; INSERT; COMMIT
# ->     BEGIN IMMEDIATE
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 (P+1) len=1  RESERVED byte -> 0
# ->       after: LOCKSTATE=2 RESERVED, txn_state=WRITE, lock calls=4
# ->     SELECT count(*) FROM orders
# ->       at first ROW: LOCKSTATE=2 RESERVED, txn_state=WRITE
# ->       after: LOCKSTATE=2 RESERVED, txn_state=WRITE, lock calls=0
# ->     INSERT INTO orders(customer, amount) VALUES ('Lan', 120)
# ->       after: LOCKSTATE=2 RESERVED, txn_state=WRITE, lock calls=0
# ->     COMMIT
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=2  PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=5
# ->    flow 4 total: 9 lock calls
# -> == flow 5: BEGIN EXCLUSIVE; SELECT; COMMIT
# ->     BEGIN EXCLUSIVE
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 (P+1) len=1  RESERVED byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       after: LOCKSTATE=4 EXCLUSIVE, txn_state=WRITE, lock calls=6
# ->     SELECT count(*) FROM orders
# ->       at first ROW: LOCKSTATE=4 EXCLUSIVE, txn_state=WRITE
# ->       after: LOCKSTATE=4 EXCLUSIVE, txn_state=WRITE, lock calls=0
# ->     COMMIT
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=2  PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=3
# ->    flow 5 total: 9 lock calls
# -> == flow 6: BEGIN; COMMIT
# ->     BEGIN
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=0
# ->     COMMIT
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=0
# ->    flow 6 total: 0 lock calls
# -> == flow 7: BEGIN; INSERT; ROLLBACK
# ->     BEGIN
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=0
# ->     INSERT INTO orders(customer, amount) VALUES ('Lan', 120)
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=1  PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 (P+1) len=1  RESERVED byte -> 0
# ->       after: LOCKSTATE=2 RESERVED, txn_state=WRITE, lock calls=4
# ->     ROLLBACK
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 (P+2) len=510  SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 (P+0) len=2  PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0  whole file -> 0
# ->       after: LOCKSTATE=0 NONE, txn_state=NONE, lock calls=3
# ->    flow 7 total: 7 lock calls
strace -o flows.trace -e trace=write,fcntl ./txn > /dev/null
awk '/^write\(1, "== flow/ {split($0, a, "flow "); n = a[2] + 0} /^write\(1, "   flow/ {n = 0} n && /^fcntl\(.*F_(SETLK|GETLK)/ {c[n]++} END {for (i = 1; i <= 7; i++) printf "flow %d: %d fcntl lock syscalls\n", i, c[i] + 0}' flows.trace
# -> flow 1: 4 fcntl lock syscalls
# -> flow 2: 9 fcntl lock syscalls
# -> flow 3: 9 fcntl lock syscalls
# -> flow 4: 9 fcntl lock syscalls
# -> flow 5: 9 fcntl lock syscalls
# -> flow 6: 0 fcntl lock syscalls
# -> flow 7: 7 fcntl lock syscalls
awk '/^write\(1, "== flow 2/ {p = 1} /^write\(1, "   flow 2/ {p = 0} p && /^fcntl/' flows.trace
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
printf '%#x %#x %#x\n' 1073741824 1073741825 1073741826
# -> 0x40000000 0x40000001 0x40000002
```

</details>

Hai cách đếm ra cùng dãy 4, 9, 9, 9, 9, 0, 7. Gom theo câu lệnh:

<div align="center">

| Kịch bản | Câu lệnh | Lời gọi `fcntl()` theo câu | Mức lock sau từng câu | Tổng |
|---:|:---|:---|:---|---:|
| 1 | `SELECT` | 4 | UNLOCKED | 4 |
| 2 | `INSERT` | 9 | UNLOCKED | 9 |
| 3 | `BEGIN`, `SELECT`, `INSERT`, `COMMIT` | 0, 3, 1, 5 | UNLOCKED, SHARED, RESERVED, UNLOCKED | 9 |
| 4 | `BEGIN IMMEDIATE`, `SELECT`, `INSERT`, `COMMIT` | 4, 0, 0, 5 | RESERVED, RESERVED, RESERVED, UNLOCKED | 9 |
| 5 | `BEGIN EXCLUSIVE`, `SELECT`, `COMMIT` | 6, 0, 3 | EXCLUSIVE, EXCLUSIVE, UNLOCKED | 9 |
| 6 | `BEGIN`, `COMMIT` | 0, 0 | UNLOCKED, UNLOCKED | 0 |
| 7 | `BEGIN`, `INSERT`, `ROLLBACK` | 0, 4, 3 | UNLOCKED, RESERVED, UNLOCKED | 7 |

</div>

Từ bảng:

- **Kiểu `BEGIN` chỉ dời lời gọi lock sang câu khác.** Mọi transaction ghi có commit, ở kịch bản 2 tới 4, đều tốn 9 lời gọi. Đó là các dãy ở bảng mục 3.2: SHARED 3, RESERVED 1, EXCLUSIVE 2, hạ về SHARED 2, về UNLOCKED 1, tức $3 + 1 + 2 + 2 + 1 = 9$. Kịch bản 5 không có câu ghi nào mà cũng tốn 9, vì `BEGIN EXCLUSIVE` đã lấy EXCLUSIVE từ đầu.
- **`BEGIN` không lấy lock, còn `BEGIN IMMEDIATE` và `BEGIN EXCLUSIVE` thì có.** Mọi kiểu `BEGIN` sinh opcode `OP_AutoCommit` để tắt autocommit. Chỉ hai kiểu sau sinh thêm `OP_Transaction`, với tham số 1 cho IMMEDIATE và 2 cho EXCLUSIVE ([`build.c` dòng 5258-5273](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L5258-L5273)). Tham số này đi xuống btree rồi pager. Với 1, pager dừng ở RESERVED. Với 2, pager lên tiếp EXCLUSIVE ([`pager.c` dòng 6002-6005](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002-L6005)). Vì vậy câu `BEGIN IMMEDIATE` có 4 lời gọi, câu `BEGIN EXCLUSIVE` có 6.
- **Câu đầu tiên cần đọc file mới lấy SHARED.** Ở kịch bản 7, câu đó là `INSERT`, nên một mình nó lấy cả SHARED lẫn RESERVED. Tài liệu locking chỉ tả trường hợp câu đầu là `SELECT`: *"Note that the BEGIN command does not acquire any locks on the database. After a BEGIN command, a SHARED lock will be acquired when the first SELECT statement is executed. A RESERVED lock will be acquired when the first INSERT, UPDATE, or DELETE statement is executed."* ([lockingv3 mục 7.0](https://www.sqlite.org/lockingv3.html#transaction_control)). Câu đầu của đoạn trích chỉ đúng với `BEGIN` (DEFERRED). Mục 7.0 không nhắc tới `BEGIN IMMEDIATE` và `BEGIN EXCLUSIVE`, hai kiểu lấy lock ngay ở `BEGIN` (kịch bản 4 và 5).
- **Commit chạy trong câu `COMMIT`.** Ở kịch bản 3 và 4, `INSERT` chỉ lên tới RESERVED. Câu `COMMIT` lấy EXCLUSIVE, hạ về SHARED, rồi về UNLOCKED, tổng 5 lời gọi. Opcode `OP_AutoCommit` của `COMMIT` bật lại autocommit rồi gọi `sqlite3VdbeHalt()`, hàm commit transaction ([`vdbe.c` dòng 4040-4042](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4040-L4042)). Tài liệu viết: *"The SQL command "COMMIT" does not actually commit the changes to disk. It just turns autocommit back on."* ([lockingv3 mục 7.0](https://www.sqlite.org/lockingv3.html#transaction_control)).
- **Hai tầng cùng unlock.** Mỗi transaction ghi kết thúc bằng 3 lời gọi, không phải 1. Pager hạ về SHARED khi transaction ghi kết thúc ([`pager.c` dòng 2174](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2174)). Btree unlock hẳn khi connection không còn transaction nào ([`pager.c` dòng 1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1902)).
- **`ROLLBACK` không cần EXCLUSIVE.** Kịch bản 7 không có lời gọi nào trên P hay write lock trên S. Chưa page nào được ghi vào file database, nên rollback chỉ khôi phục page trong cache. Khi rollback, pager chỉ ghi vào file database nếu đã ở trạng thái `WRITER_DBMOD` trở lên ([`pager.c` dòng 2426-2429](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2426-L2429)). Lời gọi `RD S` khi hạ về SHARED không đổi gì trong kernel, vì S vẫn đang là read lock.
- **Transaction rỗng không chạm file.** Ở kịch bản 6, `COMMIT` chỉ commit các btree đang có transaction ([`vdbeaux.c` dòng 3000-3022](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3000-L3022)), mà chưa btree nào có.
- **`txn_state` không cho biết mức lock.** Sau `BEGIN IMMEDIATE`, `txn_state` đã là `WRITE`, còn `LOCKSTATE` mới là RESERVED. `sqlite3_txn_state()` trả `Btree.inTrans` ([`btree.c` dòng 11327-11330](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11327-L11330)), trạng thái của tầng btree, không phải lock trên file.

### 5.2. Kiểm hot journal sau mỗi lần lấy SHARED

Mỗi lần lên SHARED từ UNLOCKED, pager kiểm có hot journal cần rollback không, trước khi đọc page nào ([`pager.c` dòng 5312-5329](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5312-L5329)). Bước kiểm đi qua bốn điều kiện ở [journal.md mục 4.1](../../recovery/journal/journal.md#41-điều-kiện-của-hot-journal), và dừng ở điều kiện đầu tiên không thoả. Ở journal mode `DELETE`, journal bị xoá khi commit, nên bước kiểm dừng ngay ở điều kiện đầu. Ở `PERSIST`, journal còn trên đĩa với header đã ghi 0 ([journal.md mục 3.1](../../recovery/journal/journal.md#31-cách-kết-thúc-journal)), nên bước kiểm đi xa hơn.

Chế độ `hot` của chương trình ở mục 5.1 đo cái giá của bước kiểm. Nó chạy một `SELECT` ở `DELETE`, đổi sang `PERSIST`, chạy một `INSERT`, rồi hai `SELECT`. Chương trình chạy dưới `strace` với các syscall về file và lock. Trước mỗi câu lệnh, nó in một dòng `== `, và các lệnh `awk` cắt trace theo dòng đó.

<details>
<summary>Output</summary>

```bash
strace -o hot.trace -e trace=write,fcntl,access,faccessat,faccessat2,newfstatat,openat,pread64,close ./txn hot
# -> == DELETE: SELECT
# -> == set PERSIST
# -> == PERSIST: INSERT
# -> == PERSIST: SELECT #1
# -> == PERSIST: SELECT #2
# -> == end
# -> shop.db-journal kept, 8720 bytes
sed "s|$PWD|.|g" hot.trace | awk '/^write\(1, "== / {p = /SELECT/} p'
# -> write(1, "== DELETE: SELECT\n", 18)     = 18
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", 0x7fffcf64c390, 0) = -1 ENOENT (No such file or directory)
# -> pread64(3, "\0\0\0\2\0\0\0\2\0\0\0\0\0\0\0\0", 16, 24) = 16
# -> newfstatat(AT_FDCWD, "./shop.db-wal", 0x7fffcf64c390, 0) = -1 ENOENT (No such file or directory)
# -> newfstatat(3, "", {st_mode=S_IFREG|0644, st_size=8192, ...}, AT_EMPTY_PATH) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> write(1, "== PERSIST: SELECT #1\n", 22) = 22
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=8720, ...}, 0) = 0
# -> fcntl(3, F_GETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=0}) = 0
# -> newfstatat(3, "", {st_mode=S_IFREG|0644, st_size=8192, ...}, AT_EMPTY_PATH) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=8192, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 4
# -> newfstatat(4, "", {st_mode=S_IFREG|0644, st_size=8720, ...}, AT_EMPTY_PATH) = 0
# -> pread64(4, "\0", 1, 0)                  = 1
# -> close(4)                                = 0
# -> pread64(3, "\0\0\0\3\0\0\0\2\0\0\0\0\0\0\0\0", 16, 24) = 16
# -> newfstatat(AT_FDCWD, "./shop.db-wal", 0x7fffcf64c390, 0) = -1 ENOENT (No such file or directory)
# -> newfstatat(3, "", {st_mode=S_IFREG|0644, st_size=8192, ...}, AT_EMPTY_PATH) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> write(1, "== PERSIST: SELECT #2\n", 22) = 22
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=8720, ...}, 0) = 0
# -> fcntl(3, F_GETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=0}) = 0
# -> newfstatat(3, "", {st_mode=S_IFREG|0644, st_size=8192, ...}, AT_EMPTY_PATH) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=8192, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 4
# -> newfstatat(4, "", {st_mode=S_IFREG|0644, st_size=8720, ...}, AT_EMPTY_PATH) = 0
# -> pread64(4, "\0", 1, 0)                  = 1
# -> close(4)                                = 0
# -> pread64(3, "\0\0\0\3\0\0\0\2\0\0\0\0\0\0\0\0", 16, 24) = 16
# -> newfstatat(AT_FDCWD, "./shop.db-wal", 0x7fffcf64c390, 0) = -1 ENOENT (No such file or directory)
# -> newfstatat(3, "", {st_mode=S_IFREG|0644, st_size=8192, ...}, AT_EMPTY_PATH) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
sed "s|$PWD|.|g" hot.trace | awk '/^write\(1, "== / {p = /INSERT/} p && /^(write|fcntl|openat|close)/'
# -> write(1, "== PERSIST: INSERT\n", 19)    = 19
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 4
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> openat(AT_FDCWD, ".", O_RDONLY|O_CLOEXEC) = 5
# -> close(5)                                = 0
# -> fcntl(3, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> close(4)                                = 0
# -> fcntl(3, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
awk '/^write\(1, "== / {if (s ~ /SELECT/) print s ": " n " syscalls"; match($0, /"== [^\\]*/); s = substr($0, RSTART + 4, RLENGTH - 4); n = 0; next} {n++}' hot.trace
# -> DELETE: SELECT: 8 syscalls
# -> PERSIST: SELECT #1: 15 syscalls
# -> PERSIST: SELECT #2: 15 syscalls
awk '/^write\(1, "== / {p = 1} p' hot.trace | grep -c -E '^(access|faccessat)'
# -> 0
echo $((512 + 2 * (4 + 4096 + 4)))
# -> 8720
```

</details>

Một câu `SELECT` ở `PERSIST` có 15 syscall. Bảng dưới gắn từng dòng với code. Ở `DELETE`, dòng `newfstatat` trên journal trả `ENOENT`, và 7 dòng từ `F_GETLK` tới `close(4)` không có, nên chỉ còn $15 - 7 = 8$ syscall.

<div align="center">

| Dòng trong trace | Việc | Code |
|:---|:---|:---|
| Ba lời gọi `fcntl` đầu | Lên SHARED | mục 3.2 |
| `newfstatat` trên `shop.db-journal`, `st_size=8720` | Điều kiện 1: journal tồn tại và dài hơn 0 byte | [`pager.c` dòng 5195-5198](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5195-L5198) |
| `fcntl(3, F_GETLK, ...)` trên R, trả `l_type=F_UNLCK` | Điều kiện 2: không process nào giữ RESERVED | [`os_unix.c` dòng 1696-1705](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1696-L1705) |
| `newfstatat(3, "")`, `st_size=8192` | Điều kiện 3: file database khác rỗng | [`pager.c` dòng 5214](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5214) |
| `newfstatat` trên `shop.db` | `unixOpen()` lấy quyền của file database cho journal | [`os_unix.c` dòng 6427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6427) |
| `openat` journal `O_RDONLY`, `newfstatat(4, "")` | Mở journal chỉ đọc | [`pager.c` dòng 5238-5241](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5238-L5241), [`os_unix.c` dòng 858-860](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L858-L860) |
| `pread64(4, "\0", 1, 0)`, `close(4)` | Điều kiện 4: byte đầu bằng 0, journal không hot | [`pager.c` dòng 5244-5251](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5244-L5251) |
| `pread64(3, ..., 16, 24)` | Đọc bộ đếm thay đổi, để biết cache còn dùng được không | [`pager.c` dòng 5456](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5456) |
| `newfstatat` trên `shop.db-wal`, `ENOENT` | Kiểm file WAL | [`pager.c` dòng 3392-3394](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3392-L3394) |
| `newfstatat(3, "")` | Lấy kích thước file database | [`pager.c` dòng 5494](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5494) |
| `fcntl` `F_UNLCK` cả file | Về UNLOCKED cuối câu lệnh | [`pager.c` dòng 1902](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1902) |

</div>

Các dòng còn lại của output:

- **Không có `access()`.** Lệnh `grep -c` cuối đếm 0 lời gọi `access` hay `faccessat`. Unix VFS kiểm file tồn tại bằng `stat()`, và coi file rỗng là không tồn tại ([`os_unix.c` dòng 6895-6898](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6895-L6898)):

```c
  if( flags==SQLITE_ACCESS_EXISTS ){
    struct stat buf;
    *pResOut = 0==osStat(zPath, &buf) &&
                (!S_ISREG(buf.st_mode) || buf.st_size>0);
```

- **Hai `SELECT` ở `PERSIST` giống hệt nhau.** Pager không giữ fd của journal giữa các transaction. `pager_unlock()` đóng journal trước khi unlock, trừ khi VFS báo cờ `SQLITE_IOCAP_UNDELETABLE_WHEN_OPEN` và journal mode là `TRUNCATE` hay `PERSIST` ([`pager.c` dòng 1891-1894](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1891-L1894)). `os_unix.c` không đặt cờ này ở đâu, chỉ `os_win.c` trả nó ([`os_win.c` dòng 3804](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_win.c#L3804)). Trên Linux, mỗi transaction đọc ở `PERSIST` vì thế mở và đóng journal lại từ đầu.
- **`INSERT` ở `PERSIST`.** Journal chưa tồn tại, nên bước kiểm không có `F_GETLK`. Journal được tạo bằng `O_RDWR|O_CREAT` sau `WR R`. Lời gọi `close(4)` của journal nằm sau `RD S`, `UN P+R` và trước `UN whole file`: pager đóng journal ngay trước bước về UNLOCKED. Journal còn lại 8720 byte, gồm header 512 byte và 2 bản ghi page. Mỗi bản ghi có số page 4 byte, page 4096 byte và checksum 4 byte, như lệnh `echo` cuối tính.
- **Câu trả lời của `F_GETLK` có thể đã cũ.** Kernel trả lời cho thời điểm hỏi và không giữ lock nào. Comment ngay trước lời gọi tả một race: process khác có thể giữ RESERVED lúc `stat()`, rồi xoá journal và unlock trước lúc `F_GETLK`. Khi đó hàm tưởng có hot journal dù không có, và comment kết luận: *"This results in a false-positive which will be dealt with by the playback routine."* ([`pager.c` dòng 5201-5208](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5201-L5208)).

### 5.3. Spill giữa transaction

Ở kịch bản 3 của mục 5.1, writer giữ RESERVED tới tận `COMMIT`, nên reader đọc được suốt transaction. Điều đó chỉ đúng khi page bẩn còn vừa cache. Khi cache đầy, pager phải ghi bớt page bẩn vào file database giữa transaction, gọi là spill ([page_cache.md mục 5.3](../../page_cache/page_cache.md#53-spill-ở-rollback-journal-và-wal)). Ghi file database cần EXCLUSIVE. Tài liệu locking nói lock này được giữ tới khi commit ([lockingv3 mục 5.0](https://www.sqlite.org/lockingv3.html#writing)): *"Note also that the EXCLUSIVE lock that the writer obtained in order to write to the database initially must be held until all changes are committed. That means that no other processes are able to access the database from the time the memory cache first spills to disk until the transaction commits."*

Chương trình dưới đây cho writer W đặt `cache_size=10`, mở `BEGIN`, rồi chèn từng lô 40 order. Sau mỗi câu, nó in mức lock của W, số lần spill cộng dồn từ `SQLITE_DBSTATUS_CACHE_SPILL`, số page bị ghim và các page bẩn. Nó cũng in kết quả `SELECT count(*)` của reader R ở process khác, với busy timeout 0. Chạy với đối số `held` thì process thứ ba H mở một transaction đọc trước câu 4, và giữ nó tới sau lần `COMMIT` đầu của W. `strace -y` ghi các syscall trên file của W.

<details>
<summary>Code</summary>

```c
/* A cache spill in the middle of a rollback-journal transaction takes the
 * EXCLUSIVE lock (SQLite 3.53.4, journal_mode=DELETE). Writer W uses a
 * 10-page cache, runs BEGIN, then INSERTs batches of 40 orders one statement
 * at a time. W's fcntl() lock calls are printed inside each statement (the
 * unix VFS fcntl is replaced through xSetSystemCall). After each statement:
 * W's SQLITE_FCNTL_LOCKSTATE, the cumulative SQLITE_DBSTATUS_CACHE_SPILL,
 * the pinned pages and the dirty page numbers of W's cache, and what reader
 * process R gets for SELECT count(*) with busy timeout 0 (the default).
 * Lines starting with "== " are markers for cutting an strace log of W.
 *   ./spill        R only probes between statements
 *   ./spill held   a second reader H runs BEGIN; SELECT before statement 4
 *                  and keeps that read transaction open until W's first
 *                  COMMIT has failed
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 spill.c -lm -o spill && ./spill
 */
#include "sqlite3.c"
#include <stdarg.h>
#include <sys/wait.h>

static sqlite3_syscall_ptr real_fcntl;
static int tracing;
static const char *lock_names[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                   "EXCLUSIVE"};

static const char *type_name(int t) {
  if (t == F_RDLCK) return "F_RDLCK";
  if (t == F_WRLCK) return "F_WRLCK";
  if (t == F_UNLCK) return "F_UNLCK";
  return "?";
}

static const char *region(off_t start, off_t len) {
  if (start == 0 && len == 0) return "whole file";
  if (start == PENDING_BYTE && len == 1) return "PENDING byte";
  if (start == RESERVED_BYTE && len == 1) return "RESERVED byte";
  if (start == PENDING_BYTE && len == 2) return "PENDING+RESERVED bytes";
  if (start == SHARED_FIRST && len == SHARED_SIZE) return "SHARED range";
  return "other";
}

static int hook_fcntl(int fd, int op, ...) {
  int (*f)(int, int, ...) = (int (*)(int, int, ...))real_fcntl;
  va_list ap;
  va_start(ap, op);
  if (op != F_SETLK) {
    long v = va_arg(ap, long);
    va_end(ap);
    return f(fd, op, v);
  }
  struct flock *lk = va_arg(ap, struct flock *);
  va_end(ap);
  int type = lk->l_type;
  off_t start = lk->l_start, len = lk->l_len;
  int rc = f(fd, op, lk);
  if (tracing)
    printf("      fcntl(F_SETLK, %s) start=0x%llx len=%lld %s -> %d\n",
           type_name(type), (long long)start, (long long)len,
           region(start, len), rc);
  return rc;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

static void exec(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(db, sql);
}

static int one_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, 0) != SQLITE_OK) die(db, sql);
  if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

/* 40 orders per statement, each row about 200 bytes. */
static void insert_sql(char *buf, size_t n, int first, int count) {
  snprintf(buf, n,
           "WITH RECURSIVE s(i) AS (SELECT %d UNION ALL SELECT i+1 FROM s"
           " WHERE i<%d) INSERT INTO orders(customer, amount, note)"
           " SELECT CASE i%%4 WHEN 0 THEN 'Minh' WHEN 1 THEN 'Hoa'"
           " WHEN 2 THEN 'Tuan' ELSE 'Lan' END, 100+(i*37)%%900,"
           " printf('Order %%d: leave the parcel at the front desk, call the"
           " customer ten minutes before delivery and keep the receipt in"
           " the box. Gift wrap requested, fragile items inside.', i)"
           " FROM s",
           first, first + count - 1);
}

/* Reader process (R or H): one connection, busy timeout 0 (the default).
   Commands: 'p' run SELECT count(*), 'b' BEGIN then the same SELECT (the
   read transaction stays open), 'e' COMMIT, 'q' quit. */
static void reader(int in, int out) {
  sqlite3 *db;
  char cmd;
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "reader open");
  while (read(in, &cmd, 1) == 1 && cmd != 'q') {
    char reply[64];
    sqlite3_stmt *st;
    int rc;
    if (cmd == 'e') {
      rc = sqlite3_exec(db, "COMMIT", 0, 0, 0);
      snprintf(reply, sizeof reply, "COMMIT %s", rc ? "failed" : "OK");
      if (write(out, reply, sizeof reply) != sizeof reply) exit(1);
      continue;
    }
    if (cmd == 'b') sqlite3_exec(db, "BEGIN", 0, 0, 0);
    rc = sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &st, 0);
    if (rc == SQLITE_OK) {
      rc = sqlite3_step(st);
      if (rc == SQLITE_ROW)
        snprintf(reply, sizeof reply, "OK count=%d", sqlite3_column_int(st, 0));
      sqlite3_finalize(st);
    }
    if (rc == SQLITE_BUSY)
      snprintf(reply, sizeof reply, "SQLITE_BUSY");
    else if (rc != SQLITE_ROW)
      snprintf(reply, sizeof reply, "error %d", rc);
    if (write(out, reply, sizeof reply) != sizeof reply) exit(1);
  }
  sqlite3_close(db);
  exit(0);
}

struct proc {
  int to[2], from[2];
  pid_t pid;
};

static struct proc r_proc, h_proc;

static void start(struct proc *p) {
  if (pipe(p->to) || pipe(p->from)) exit(1);
  p->pid = fork();
  if (p->pid == 0) reader(p->to[0], p->from[1]);
}

static const char *ask(struct proc *p, char cmd) {
  static char reply[64];
  if (write(p->to[1], &cmd, 1) != 1) exit(1);
  if (read(p->from[0], reply, sizeof reply) != sizeof reply) exit(1);
  return reply;
}

static void stop(struct proc *p) {
  if (write(p->to[1], "q", 1) != 1) exit(1);
  waitpid(p->pid, 0, 0);
}

static int lockstate(sqlite3 *db) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  return lvl;
}

static int spills(sqlite3 *db) {
  int cur = 0, hi = 0;
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &cur, &hi, 0);
  return cur;
}

static PCache *cache_of(sqlite3 *db) {
  return sqlite3BtreePager(db->aDb[0].pBt)->pPCache;
}

/* Dirty pages as a sorted list of page numbers. */
static const char *dirty_pages(sqlite3 *db) {
  static char buf[256];
  int on[64] = {0}, n = 0;
  for (PgHdr *p = cache_of(db)->pDirty; p; p = p->pDirtyNext)
    if (p->pgno < 64) on[p->pgno] = 1;
  buf[0] = 0;
  for (int i = 1; i < 64; i++)
    if (on[i]) n += snprintf(buf + n, sizeof buf - n, "%s%d", n ? "," : "", i);
  return n ? buf : "-";
}

static int pinned_pages(sqlite3 *db) {
  PCache1 *c = (PCache1 *)cache_of(db)->pCache;
  return (int)(c->nPage - c->nRecyclable);
}

/* Run one statement of W with its lock calls printed, then the probes. */
static void step(sqlite3 *db, const char *label, const char *sql) {
  printf("== %s\n", label);
  tracing = 1;
  int rc = sqlite3_exec(db, sql, 0, 0, 0);
  tracing = 0;
  int lvl = lockstate(db);
  if (rc == SQLITE_BUSY)
    printf("   W rc=SQLITE_BUSY\n");
  else if (rc != SQLITE_OK)
    die(db, sql);
  printf("   W LOCKSTATE=%d %-9s spills=%d pinned=%d dirty=%s | R: %s\n", lvl,
         lock_names[lvl], spills(db), pinned_pages(db), dirty_pages(db),
         ask(&r_proc, 'p'));
}

int main(int argc, char **argv) {
  char sql[1024];
  sqlite3 *db;
  int held = argc > 1 && strcmp(argv[1], "held") == 0;
  setvbuf(stdout, NULL, _IOLBF, 0);
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  real_fcntl = vfs->xGetSystemCall(vfs, "fcntl");
  vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)hook_fcntl);

  unlink("shop.db");
  unlink("shop.db-journal");
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "setup open");
  exec(db, "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, note TEXT)");
  insert_sql(sql, sizeof sql, 1, 100);
  exec(db, sql);
  sqlite3_close(db);

  start(&r_proc);
  if (held) start(&h_proc);

  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "W open");
  exec(db, "PRAGMA cache_size=10");
  printf("journal_mode=DELETE synchronous=%d page_size=%d page_count=%d\n",
         one_int(db, "PRAGMA synchronous"), one_int(db, "PRAGMA page_size"),
         one_int(db, "PRAGMA page_count"));
  PCache1 *c = (PCache1 *)cache_of(db)->pCache;
  printf("cache_size=%d nMax=%u n90pct=%u szSpill=%d\n",
         one_int(db, "PRAGMA cache_size"), c->nMax, c->n90pct,
         cache_of(db)->szSpill);
  printf("   W LOCKSTATE=%d before BEGIN | R: %s\n", lockstate(db),
         ask(&r_proc, 'p'));

  step(db, "BEGIN", "BEGIN");
  for (int k = 1; k <= 6; k++) {
    char label[32];
    if (held && k == 4) printf("H: BEGIN; SELECT -> %s\n", ask(&h_proc, 'b'));
    insert_sql(sql, sizeof sql, 100 + 40 * (k - 1) + 1, 40);
    snprintf(label, sizeof label, "stmt %d: INSERT 40 orders", k);
    step(db, label, sql);
  }
  if (held) {
    step(db, "COMMIT (first try)", "COMMIT");
    printf("H: COMMIT -> %s\n", ask(&h_proc, 'e'));
    stop(&h_proc);
  }
  step(db, "COMMIT", "COMMIT");
  printf("== end\n");

  stop(&r_proc);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 spill.c -lm -o spill && ./spill
# -> journal_mode=DELETE synchronous=2 page_size=4096 page_count=7
# -> cache_size=10 nMax=10 n90pct=9 szSpill=1
# ->    W LOCKSTATE=0 before BEGIN | R: OK count=100
# -> == BEGIN
# ->    W LOCKSTATE=0 NONE      spills=0 pinned=0 dirty=- | R: OK count=100
# -> == stmt 1: INSERT 40 orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 len=1 RESERVED byte -> 0
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=5 dirty=1,2,7,8,9 | R: OK count=100
# -> == stmt 2: INSERT 40 orders
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=7 dirty=1,2,7,8,9,10,11 | R: OK count=100
# -> == stmt 3: INSERT 40 orders
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=8 dirty=1,2,7,8,9,10,11,12 | R: OK count=100
# -> == stmt 4: INSERT 40 orders
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> 0
# ->    W LOCKSTATE=4 EXCLUSIVE spills=1 pinned=9 dirty=1,2,8,9,10,11,12,13,14 | R: SQLITE_BUSY
# -> == stmt 5: INSERT 40 orders
# ->    W LOCKSTATE=4 EXCLUSIVE spills=3 pinned=9 dirty=1,2,10,11,12,13,14,15,16 | R: SQLITE_BUSY
# -> == stmt 6: INSERT 40 orders
# ->    W LOCKSTATE=4 EXCLUSIVE spills=5 pinned=9 dirty=1,2,12,13,14,15,16,17,18 | R: SQLITE_BUSY
# -> == COMMIT
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=2 PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    W LOCKSTATE=0 NONE      spills=5 pinned=0 dirty=- | R: OK count=340
# -> == end
strace -o spill.trace -y -s 40 -e trace=write,fcntl,pread64,pwrite64,fdatasync,openat,close,unlink,newfstatat ./spill > spill.out && cmp spill.out <(./spill) && echo "same output under strace"
# -> same output under strace
sed "s|$PWD/||g; s|$PWD|.|g" spill.trace | sed -n "/\"== stmt 4/,/\"== stmt 6/p" | grep -v -e "^write(1<spill.out>, \"  " -e "pipe:"
# -> write(1<spill.out>, "== stmt 4: INSERT 40 orders\n", 28) = 28
# -> fcntl(7<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(7<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> pread64(8<shop.db-journal>, "", 8, 13312) = 0
# -> fdatasync(8<shop.db-journal>) = 0
# -> openat(AT_FDCWD<.>, ".", O_RDONLY|O_CLOEXEC) = 9<.>
# -> fdatasync(9<.>) = 0
# -> close(9<.>)    = 0
# -> pwrite64(8<shop.db-journal>, "\331\325\5\371 \241c\327\0\0\0\3", 12, 0) = 12
# -> fdatasync(8<shop.db-journal>) = 0
# -> pwrite64(8<shop.db-journal>, "\0\0\0\0\0\0\0\0\0\0\0\0u\213'\247\0\0\0\7\0\0\2\0\0\0\20\0\0\0\0\0\0\0\0\0\0\0\0\0"..., 512, 13312) = 512
# -> pwrite64(7<shop.db>, "\r\0\0\0\26\0]\0\17K\16\225\r\340\r*\fu\v\277\v\n\nT\t\237\10\352\0105\7~\6\310\6\21\5[\4\244"..., 4096, 24576) = 4096
# -> write(1<spill.out>, "== stmt 5: INSERT 40 orders\n", 28) = 28
# -> pwrite64(7<shop.db>, "\r\0\0\0\26\0M\0\17J\16\223\r\335\r&\fp\v\271\v\3\nL\t\226\10\337\10)\7s\6\275\6\6\5P\4\231"..., 4096, 28672) = 4096
# -> pwrite64(7<shop.db>, "\r\0\0\0\26\0<\0\17I\16\221\r\332\r\"\fk\v\263\n\374\nD\t\215\10\325\10\36\7f\6\257\5\370\5A\4\211"..., 4096, 32768) = 4096
# -> write(1<spill.out>, "== stmt 6: INSERT 40 orders\n", 28) = 28
./spill held
# -> journal_mode=DELETE synchronous=2 page_size=4096 page_count=7
# -> cache_size=10 nMax=10 n90pct=9 szSpill=1
# ->    W LOCKSTATE=0 before BEGIN | R: OK count=100
# -> == BEGIN
# ->    W LOCKSTATE=0 NONE      spills=0 pinned=0 dirty=- | R: OK count=100
# -> == stmt 1: INSERT 40 orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 len=1 RESERVED byte -> 0
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=5 dirty=1,2,7,8,9 | R: OK count=100
# -> == stmt 2: INSERT 40 orders
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=7 dirty=1,2,7,8,9,10,11 | R: OK count=100
# -> == stmt 3: INSERT 40 orders
# ->    W LOCKSTATE=2 RESERVED  spills=0 pinned=8 dirty=1,2,7,8,9,10,11,12 | R: OK count=100
# -> H: BEGIN; SELECT -> OK count=100
# -> == stmt 4: INSERT 40 orders
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->    W LOCKSTATE=3 PENDING   spills=1 pinned=10 dirty=1,2,7,8,9,10,11,12,13,14 | R: SQLITE_BUSY
# -> == stmt 5: INSERT 40 orders
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->    W LOCKSTATE=3 PENDING   spills=3 pinned=12 dirty=1,2,7,8,9,10,11,12,13,14,15,16 | R: SQLITE_BUSY
# -> == stmt 6: INSERT 40 orders
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->    W LOCKSTATE=3 PENDING   spills=5 pinned=14 dirty=1,2,7,8,9,10,11,12,13,14,15,16,17,18 | R: SQLITE_BUSY
# -> == COMMIT (first try)
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> -1
# ->    W rc=SQLITE_BUSY
# ->    W LOCKSTATE=3 PENDING   spills=5 pinned=14 dirty=1,2,7,8,9,10,11,12,13,14,15,16,17,18 | R: SQLITE_BUSY
# -> H: COMMIT -> COMMIT OK
# -> == COMMIT
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=2 PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    W LOCKSTATE=0 NONE      spills=5 pinned=0 dirty=- | R: OK count=340
# -> == end
strace -o held.trace -y -s 40 -e trace=write,fcntl,pread64,pwrite64,fdatasync,openat,close,unlink,newfstatat ./spill held > held.out && cmp held.out <(./spill held) && echo "same output under strace"
# -> same output under strace
sed "s|$PWD/||g; s|$PWD|.|g" held.trace | sed -n "/\"== stmt 4/,/\"== stmt 5/p" | grep -v -e "^write(1<held.out>, \"  " -e "pipe:"
# -> write(1<held.out>, "== stmt 4: INSERT 40 orders\n", 28) = 28
# -> fcntl(11<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(11<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN (Resource temporarily unavailable)
# -> write(1<held.out>, "== stmt 5: INSERT 40 orders\n", 28) = 28
sed -n "/\"== BEGIN/,/\"== COMMIT (first try)/p" held.trace | grep -c -e "^pwrite64(.*shop.db>" -e "^fdatasync"
# -> 0
```

</details>

Lần chạy không có H khớp với tài liệu. Câu 1 lấy SHARED rồi RESERVED, câu 2 và 3 không có lời gọi nào, và R vẫn đọc được 100 order. Trong câu 4, số page bị ghim chạm ngưỡng `n90pct=9`, và page cache gọi `pagerStress()` để spill ([page_cache.md mục 5.2](../../page_cache/page_cache.md#52-ngưỡng-spill)). Page được chọn có cờ `NEED_SYNC`, tức journal phải được sync trước khi page đó được ghi vào file database ([`pcache.h` dòng 54-55](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.h#L54-L55)). Vì vậy `pagerStress()` gọi `syncJournal()` ([`pager.c` dòng 4707-4711](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4707-L4711)). Trace của câu 4 đi theo đúng thứ tự trong `syncJournal()`:

<div align="center">

| Dòng trong trace câu 4 | Việc | Code |
|:---|:---|:---|
| `fcntl` `WR P`, rồi `WR S` | Lên EXCLUSIVE | [`pager.c` dòng 4341](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341) |
| `pread64` journal, 8 byte ở offset 13312 | Kiểm chỗ header kế tiếp sẽ nằm, trả 0 byte vì hết file | [`pager.c` dòng 4380-4381](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4380-L4381) |
| `fdatasync` journal | Sync các bản ghi page | [`pager.c` dòng 4401-4405](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401-L4405) |
| `openat(".")`, `fdatasync(.)`, `close` | Sync thư mục, một lần cho journal mới tạo | [`os_unix.c` dòng 3941-3953](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3941-L3953) |
| `pwrite64` journal, 12 byte ở offset 0 | Ghi magic 8 byte và `nRec = 3` vào header | [`pager.c` dòng 4408-4410](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4408-L4410) |
| `fdatasync` journal | Sync header | [`pager.c` dòng 4413-4416](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4413-L4416) |
| `pwrite64` journal, 512 byte ở offset 13312 | Header của segment journal mới | [`pager.c` dòng 4423-4425](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4423-L4425) |
| `pwrite64` `shop.db`, 4096 byte ở offset 24576 | Spill page 7 | [`pager.c` dòng 4517-4527](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4517-L4527) |

</div>

Các số trong bảng:

- **`nRec = 3`.** Ba page có từ trước transaction đã bẩn: page 1, 2 và 7, vì `shop.db` có 7 page (`page_count=7`). Page 8 trở đi là page mới, không có bản ghi trong journal ([`pager.c` dòng 6139](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6139)).
- **Offset 13312.** Ba bản ghi, mỗi bản ghi 4 byte số page, 4096 byte page và 4 byte checksum, nằm sau header 512 byte, nên journal dài $512 + 3 \cdot (4 + 4096 + 4) = 12824$ byte. Header kế tiếp nằm ở bội số 512 đầu tiên từ đó trở lên ([`pager.c` dòng 1370](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1370)), tức $26 \cdot 512 = 13312$. Journal nhiều segment được tả ở [journal.md mục 2.4](../../recovery/journal/journal.md#24-journal-nhiều-segment-sau-spill).
- **Offset 24576.** Page 7 nằm ở $(7 - 1) \cdot 4096 = 24576$.

Từ câu 4, R nhận `SQLITE_BUSY`, vì R cần read lock trên P mà W giữ write lock trên P. Trace của câu 5 chỉ có hai `pwrite64` vào `shop.db`, ở offset $(8 - 1) \cdot 4096 = 28672$ và $(9 - 1) \cdot 4096 = 32768$, tức page 8 và 9. Không có `fcntl` hay `fdatasync`: W đã ở EXCLUSIVE, và `syncJournal()` đã xoá `NEED_SYNC` của mọi page ([`pager.c` dòng 4437-4438](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4437-L4438)). `COMMIT` chỉ có 3 lời gọi hạ mức, rồi R đọc $100 + 6 \cdot 40 = 340$ order.

Lần chạy với H thì khác tài liệu. W không lên được EXCLUSIVE, và spill bị bỏ qua:

- **Câu 4 dừng ở PENDING.** `WR P` thành công, `WR S` trả `EAGAIN` vì H giữ read lock trên S. W ở lại PENDING, và `pagerStress()` trả `SQLITE_BUSY`. Page cache bỏ qua đúng mã lỗi này, rồi cấp page mới mà không xét ngưỡng ([`pcache.c` dòng 481-488](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L481-L488)). Câu `INSERT` vẫn thành công.
- **Cache vượt `cache_size`.** Số page bị ghim lên 10, 12, rồi 14, trong khi `nMax=10`. Ở câu 5 và 6, mỗi page mới là một lần thử spill và một lời gọi `WR S` hỏng. W đã giữ P, nên `unixLock()` chỉ còn xin S.
- **Không page nào được ghi.** `spills` lên 5. Nhưng lệnh `grep -c` cuối, từ `BEGIN` tới lần `COMMIT` đầu, đếm được 0 lời gọi `pwrite64` vào `shop.db` hay `fdatasync`. Bộ đếm tăng trước khi thử lock ([`pager.c` dòng 4689](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4689)), nên nó đếm số lần thử. Tài liệu lại tả nó là *"the number of dirty cache entries that have been written to disk in the middle of a transaction due to the page cache overflowing"* ([`sqlite.h.in` dòng 9169-9171](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L9169-L9171)).
- **R bị chặn dù W chưa ghi gì vào file database.** PENDING chặn mọi SHARED mới (mục 2.1). Lần `COMMIT` đầu của W trả `SQLITE_BUSY`, và transaction vẫn mở. Sau khi H commit, lần `COMMIT` sau của W lấy được S bằng một lời gọi `WR S`, rồi hạ mức như lần chạy trên.

Lab chạy với busy timeout 0. Với busy handler, lời gọi lock trong spill đi qua `pager_wait_on_lock()`, hàm gọi busy handler giữa các lần thử ([`pager.c` dòng 4005-4007](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4005-L4007)). Lab không đo trường hợp đó.

### 5.4. locking_mode=EXCLUSIVE

`PRAGMA locking_mode` quyết định connection có unlock sau mỗi transaction không ([pragma locking_mode](https://www.sqlite.org/pragma.html#pragma_locking_mode)): *"In NORMAL locking-mode (the default unless overridden at compile-time using SQLITE_DEFAULT_LOCKING_MODE), a database connection unlocks the database file at the conclusion of each read or write transaction. When the locking-mode is set to EXCLUSIVE, the database connection never releases file-locks. The first time the database is read in EXCLUSIVE mode, a shared lock is obtained and held. The first time the database is written, an exclusive lock is obtained and held."* Trong pager, cờ `exclusiveMode` bỏ qua cả hai bước unlock của mục 5.1. Đó là bước hạ về SHARED ([`pager.c` dòng 2171-2175](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2171-L2175)) và bước về UNLOCKED ([`pager.c` dòng 1876](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1876)).

Chương trình dưới đây cho connection X đi qua `PRAGMA locking_mode=EXCLUSIVE`, `SELECT`, `INSERT`, `PRAGMA locking_mode=NORMAL`, rồi `SELECT`. Phần sau chạy `BEGIN EXCLUSIVE; INSERT; COMMIT` hai lần, dưới `NORMAL` rồi dưới `EXCLUSIVE`, mỗi lần một connection X mới. Sau mỗi bước, chương trình in lời gọi lock của X, `LOCKSTATE`, file journal còn không và `/proc/locks`. Nó cũng in việc process Y làm được với busy timeout 0.

<details>
<summary>Code</summary>

```c
/* What PRAGMA locking_mode=EXCLUSIVE does to the locks of a connection
 * (SQLite 3.53.4, journal_mode=DELETE). Connection X runs in this process,
 * Y in a child process; steps are ordered with pipes. After each step of X:
 * X's fcntl() lock calls during the step (unix VFS fcntl replaced through
 * xSetSystemCall), X's SQLITE_FCNTL_LOCKSTATE, whether shop.db-journal
 * exists, the POSIX locks on shop.db from /proc/locks (role, type, start,
 * end, sorted by start), and what Y gets with busy timeout 0 for:
 * SELECT count(*); BEGIN IMMEDIATE (then ROLLBACK); BEGIN, INSERT, COMMIT
 * (ROLLBACK at the first failure).
 *   part b1: locking_mode=EXCLUSIVE, first read, first write, back to NORMAL
 *   part b3: BEGIN EXCLUSIVE; INSERT; COMMIT under NORMAL, then EXCLUSIVE
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 lockmode.c -lm -o lockmode && ./lockmode
 */
#include "sqlite3.c"
#include <stdarg.h>
#include <sys/wait.h>

static sqlite3_syscall_ptr real_fcntl;
static int tracing;
static const char *lock_names[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                   "EXCLUSIVE"};

static const char *type_name(int t) {
  if (t == F_RDLCK) return "F_RDLCK";
  if (t == F_WRLCK) return "F_WRLCK";
  if (t == F_UNLCK) return "F_UNLCK";
  return "?";
}

static const char *region(long long start, long long len) {
  if (start == 0 && len == 0) return "whole file";
  if (start == PENDING_BYTE && len == 1) return "PENDING byte";
  if (start == RESERVED_BYTE && len == 1) return "RESERVED byte";
  if (start == PENDING_BYTE && len == 2) return "PENDING+RESERVED bytes";
  if (start == SHARED_FIRST && len == SHARED_SIZE) return "SHARED range";
  return "other";
}

static int hook_fcntl(int fd, int op, ...) {
  int (*f)(int, int, ...) = (int (*)(int, int, ...))real_fcntl;
  va_list ap;
  va_start(ap, op);
  if (op != F_SETLK) {
    long v = va_arg(ap, long);
    va_end(ap);
    return f(fd, op, v);
  }
  struct flock *lk = va_arg(ap, struct flock *);
  va_end(ap);
  int type = lk->l_type;
  long long start = lk->l_start, len = lk->l_len;
  int rc = f(fd, op, lk);
  if (tracing)
    printf("      fcntl(F_SETLK, %s) start=0x%llx len=%lld %s -> %d\n",
           type_name(type), start, len, region(start, len), rc);
  return rc;
}

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

/* Run all statements in sql; return the first error code or SQLITE_OK. */
static int run(sqlite3 *db, const char *sql, char *out, size_t n) {
  sqlite3_stmt *st;
  const char *tail = sql;
  if (out) out[0] = 0;
  while (*tail) {
    int rc = sqlite3_prepare_v2(db, tail, -1, &st, &tail);
    if (rc != SQLITE_OK) return rc;
    if (!st) break;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
      if (out) snprintf(out, n, "%s", (const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return rc;
  }
  return SQLITE_OK;
}

static const char *code(int rc) {
  if (rc == SQLITE_OK) return "OK";
  if (rc == SQLITE_BUSY) return "SQLITE_BUSY";
  return "error";
}

#define COUNT "SELECT count(*) FROM orders"
#define INS_Y "INSERT INTO orders(customer, amount, note) " \
              "VALUES ('Hoa', 75, 'order placed by Y')"

/* Process Y: one connection, busy timeout 0 (the default). */
static int to_y[2], from_y[2];

static void process_y(void) {
  sqlite3 *db;
  char cmd;
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "Y open");
  while (read(to_y[0], &cmd, 1) == 1 && cmd != 'q') {
    char reply[160], val[32];
    int rc = run(db, COUNT, val, sizeof val);
    int n = snprintf(reply, sizeof reply, "SELECT %s", code(rc));
    if (rc == SQLITE_OK) n += snprintf(reply + n, sizeof reply - n, " (%s)", val);
    if (cmd == 'a') {
      rc = run(db, "BEGIN IMMEDIATE", 0, 0);
      n += snprintf(reply + n, sizeof reply - n, "; BEGIN IMMEDIATE %s", code(rc));
      if (rc == SQLITE_OK) run(db, "ROLLBACK", 0, 0);
      const char *steps[] = {"BEGIN", INS_Y, "COMMIT"};
      const char *names[] = {"BEGIN", "INSERT", "COMMIT"};
      int i;
      for (i = 0; i < 3; i++)
        if ((rc = run(db, steps[i], 0, 0)) != SQLITE_OK) break;
      if (i == 3)
        n += snprintf(reply + n, sizeof reply - n, "; write committed");
      else
        n += snprintf(reply + n, sizeof reply - n, "; write: %s %s", names[i],
                      code(rc));
      if (sqlite3_get_autocommit(db) == 0) run(db, "ROLLBACK", 0, 0);
    }
    if (write(from_y[1], reply, sizeof reply) != sizeof reply) exit(1);
  }
  sqlite3_close(db);
  exit(0);
}

static const char *ask_y(char cmd) {
  static char reply[160];
  if (write(to_y[1], &cmd, 1) != 1) exit(1);
  if (read(from_y[0], reply, sizeof reply) != sizeof reply) exit(1);
  return reply;
}

static pid_t pid_y;
static ino_t db_ino;

struct plock {
  const char *role, *type;
  long long start, end;
};

static int by_start(const void *a, const void *b) {
  const struct plock *x = a, *y = b;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  return strcmp(x->role, y->role);
}

/* POSIX locks on shop.db from /proc/locks, sorted by start offset. */
static void show_locks(void) {
  FILE *f = fopen("/proc/locks", "r");
  char line[256], kind[16], adv[16], type[16], dev[64], end[32];
  struct plock v[16];
  int n = 0;
  while (n < 16 && fgets(line, sizeof line, f)) {
    int pid;
    long long start;
    if (strstr(line, "->")) continue;
    if (sscanf(line, "%*s %15s %15s %15s %d %63s %lld %31s", kind, adv, type,
               &pid, dev, &start, end) != 7)
      continue;
    char *ino = strrchr(dev, ':');
    if (strcmp(kind, "POSIX") || !ino || strtoull(ino + 1, 0, 10) != db_ino)
      continue;
    v[n].role = pid == getpid() ? "X" : pid == pid_y ? "Y" : "other";
    v[n].type = strcmp(type, "READ") ? "WRITE" : "READ";
    v[n].start = start;
    v[n].end = strcmp(end, "EOF") ? atoll(end) : -1;
    n++;
  }
  fclose(f);
  qsort(v, n, sizeof v[0], by_start);
  if (n == 0) printf("   /proc/locks: none\n");
  for (int i = 0; i < n; i++) {
    printf("   /proc/locks: %s %-5s %lld ", v[i].role, v[i].type, v[i].start);
    if (v[i].end < 0)
      printf("EOF\n");
    else
      printf("%lld\n", v[i].end);
  }
}

static int lockstate(sqlite3 *db) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  return lvl;
}

/* One step of X: run sql with lock calls printed, then the observations.
   probes: 's' = Y runs only the SELECT, 'a' = all three probes. */
static void step(sqlite3 *db, const char *sql, char probes) {
  char val[32];
  printf("X: %s\n", sql);
  tracing = 1;
  int rc = run(db, sql, val, sizeof val);
  tracing = 0;
  if (rc != SQLITE_OK) die(db, sql);
  int lvl = lockstate(db);
  printf("   X result=%s LOCKSTATE=%d %s journal=%s\n", val[0] ? val : "-",
         lvl, lock_names[lvl], access("shop.db-journal", F_OK) ? "no" : "yes");
  show_locks();
  printf("   Y: %s\n", ask_y(probes));
}

static sqlite3 *open_x(void) {
  sqlite3 *db;
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "X open");
  return db;
}

int main(void) {
  sqlite3 *db;
  struct stat sb;
  setvbuf(stdout, NULL, _IOLBF, 0);
  sqlite3_vfs *vfs = sqlite3_vfs_find(0);
  real_fcntl = vfs->xGetSystemCall(vfs, "fcntl");
  vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)hook_fcntl);

  unlink("shop.db");
  unlink("shop.db-journal");
  db = open_x();
  if (run(db,
          "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
          " amount INTEGER, note TEXT);"
          "INSERT INTO orders(customer, amount, note) VALUES"
          " ('Minh', 250, 'deliver after 5 pm'), ('Lan', 90, 'gift wrap'),"
          " ('Tuan', 410, 'call before delivery');",
          0, 0) != SQLITE_OK)
    die(db, "setup");
  sqlite3_close(db);
  stat("shop.db", &sb);
  db_ino = sb.st_ino;

  if (pipe(to_y) || pipe(from_y)) return 1;
  pid_y = fork();
  if (pid_y == 0) process_y();

  printf("== b1: locking_mode=EXCLUSIVE\n");
  db = open_x();
  step(db, "PRAGMA locking_mode=EXCLUSIVE", 's');
  step(db, COUNT, 'a');
  step(db, "INSERT INTO orders(customer, amount, note)"
           " VALUES ('Mai', 120, 'order placed by X')", 'a');
  step(db, "PRAGMA locking_mode=NORMAL", 's');
  step(db, COUNT, 'a');
  sqlite3_close(db);

  printf("== b3: BEGIN EXCLUSIVE under locking_mode=NORMAL\n");
  db = open_x();
  step(db, COUNT, 's');
  step(db, "BEGIN EXCLUSIVE", 's');
  step(db, "INSERT INTO orders(customer, amount, note)"
           " VALUES ('Duc', 300, 'order placed by X')", 's');
  step(db, "COMMIT", 's');
  sqlite3_close(db);

  printf("== b3: BEGIN EXCLUSIVE under locking_mode=EXCLUSIVE\n");
  db = open_x();
  step(db, "PRAGMA locking_mode=EXCLUSIVE", 's');
  step(db, "BEGIN EXCLUSIVE", 's');
  step(db, "INSERT INTO orders(customer, amount, note)"
           " VALUES ('Thao', 180, 'order placed by X')", 's');
  step(db, "COMMIT", 's');
  printf("X: sqlite3_close\n");
  tracing = 1;
  sqlite3_close(db);
  tracing = 0;
  printf("   journal=%s\n", access("shop.db-journal", F_OK) ? "no" : "yes");
  show_locks();
  printf("   Y: %s\n", ask_y('s'));

  if (write(to_y[1], "q", 1) != 1) return 1;
  waitpid(pid_y, 0, 0);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 lockmode.c -lm -o lockmode && ./lockmode
# -> == b1: locking_mode=EXCLUSIVE
# -> X: PRAGMA locking_mode=EXCLUSIVE
# ->    X result=exclusive LOCKSTATE=0 NONE journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (3)
# -> X: SELECT count(*) FROM orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->    X result=3 LOCKSTATE=1 SHARED journal=no
# ->    /proc/locks: X READ  1073741826 1073742335
# ->    Y: SELECT OK (3); BEGIN IMMEDIATE OK; write: COMMIT SQLITE_BUSY
# -> X: INSERT INTO orders(customer, amount, note) VALUES ('Mai', 120, 'order placed by X')
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 len=1 RESERVED byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> 0
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=yes
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY; BEGIN IMMEDIATE SQLITE_BUSY; write: INSERT SQLITE_BUSY
# -> X: PRAGMA locking_mode=NORMAL
# ->    X result=normal LOCKSTATE=4 EXCLUSIVE journal=yes
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: SELECT count(*) FROM orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=2 PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    X result=4 LOCKSTATE=0 NONE journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (4); BEGIN IMMEDIATE OK; write committed
# -> == b3: BEGIN EXCLUSIVE under locking_mode=NORMAL
# -> X: SELECT count(*) FROM orders
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    X result=5 LOCKSTATE=0 NONE journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (5)
# -> X: BEGIN EXCLUSIVE
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 len=1 RESERVED byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> 0
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=no
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: INSERT INTO orders(customer, amount, note) VALUES ('Duc', 300, 'order placed by X')
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=yes
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: COMMIT
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=2 PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    X result=- LOCKSTATE=0 NONE journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (6)
# -> == b3: BEGIN EXCLUSIVE under locking_mode=EXCLUSIVE
# -> X: PRAGMA locking_mode=EXCLUSIVE
# ->    X result=exclusive LOCKSTATE=0 NONE journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (6)
# -> X: BEGIN EXCLUSIVE
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000001 len=1 RESERVED byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000000 len=1 PENDING byte -> 0
# ->       fcntl(F_SETLK, F_WRLCK) start=0x40000002 len=510 SHARED range -> 0
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=no
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: INSERT INTO orders(customer, amount, note) VALUES ('Thao', 180, 'order placed by X')
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=yes
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: COMMIT
# ->    X result=- LOCKSTATE=4 EXCLUSIVE journal=yes
# ->    /proc/locks: X WRITE 1073741824 1073742335
# ->    Y: SELECT SQLITE_BUSY
# -> X: sqlite3_close
# ->       fcntl(F_SETLK, F_RDLCK) start=0x40000002 len=510 SHARED range -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x40000000 len=2 PENDING+RESERVED bytes -> 0
# ->       fcntl(F_SETLK, F_UNLCK) start=0x0 len=0 whole file -> 0
# ->    journal=no
# ->    /proc/locks: none
# ->    Y: SELECT OK (7)
```

</details>

Phần đầu khớp từng câu của tài liệu:

- **Pragma không đụng file.** Sau `PRAGMA locking_mode=EXCLUSIVE`, `LOCKSTATE` vẫn là 0 và không có lời gọi nào. Pragma chỉ đổi cờ ([`pager.c` dòng 7381-7382](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7381-L7382)).
- **Đọc lần đầu giữ SHARED.** `SELECT` lấy SHARED và giữ sau câu lệnh, và `/proc/locks` có read lock của X trên S. Câu này là câu đầu tiên của connection, mà chỉ có một bộ ba SHARED. Ở `NORMAL`, câu đầu tiên có 8 lời gọi, như phần `b3` cho thấy: SHARED của lần nạp schema được unlock rồi lấy lại (mục 3.2). Ở `EXCLUSIVE`, SHARED đó được giữ luôn. Y vẫn đọc được và `BEGIN IMMEDIATE` được. Nhưng `COMMIT` của Y nhận `SQLITE_BUSY`, vì Y cần write lock trên S, nơi X giữ read lock.
- **Ghi lần đầu giữ EXCLUSIVE.** `INSERT` có 3 lời gọi `WR R`, `WR P`, `WR S`, và không có lời gọi hạ mức. Y không còn đọc được. File journal còn lại sau commit, vì ở locking mode này pager kết thúc journal `DELETE` như `PERSIST`, chỉ ghi 0 lên header ([`pager.c` dòng 2101-2104](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2101-L2104)).
- **Về `NORMAL` chưa unlock.** Sau `PRAGMA locking_mode=NORMAL`, `LOCKSTATE` vẫn là 4 và Y vẫn nhận `SQLITE_BUSY`. Tài liệu viết: *"Simply setting the locking-mode to NORMAL is not enough - locks are not released until the next time the database file is accessed."* ([pragma locking_mode](https://www.sqlite.org/pragma.html#pragma_locking_mode)). Câu `SELECT` sau đó có 3 lời gọi hạ mức, journal bị xoá, và Y làm được cả ba việc. Comment của `pager_end_transaction()` nêu đúng trường hợp này ([`pager.c` dòng 2064-2067](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2064-L2067)).

Phần sau cho thấy `BEGIN EXCLUSIVE` khác `locking_mode=EXCLUSIVE` ở đâu. Dưới cả hai locking mode, `BEGIN EXCLUSIVE` có cùng 6 lời gọi và Y không đọc được nữa. Dưới `NORMAL`, `COMMIT` có 3 lời gọi hạ mức, journal bị xoá, và Y đọc được ngay. Dưới `EXCLUSIVE`, `COMMIT` không có lời gọi nào, `LOCKSTATE` vẫn là 4, journal còn, và Y vẫn nhận `SQLITE_BUSY`. Chỉ `sqlite3_close()` mới unlock, vì `sqlite3PagerClose()` đặt `exclusiveMode` về 0 trước khi unlock ([`pager.c` dòng 4230](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4230), [dòng 4264](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4264)). Vậy `BEGIN EXCLUSIVE` chặn connection khác trong một transaction. `locking_mode=EXCLUSIVE` chặn từ lần ghi đầu tới khi đóng connection, hay tới lần truy cập đầu tiên sau khi về `NORMAL`.

Tài liệu nêu lợi ích thứ hai của `EXCLUSIVE`: *"The number of system calls for filesystem operations is reduced, possibly resulting in a small performance increase."* Chương trình dưới đây đo lợi ích đó. Nó chạy 1000 `INSERT` autocommit trên `shop.db` mới, dưới hai locking mode nhân hai mức `synchronous`, `OFF` và `FULL`. Trước vòng lặp, nó đặt hai pragma và chạy một `SELECT`. Chế độ `trace` chạy một cấu hình dưới `strace -y`, với dòng đánh dấu quanh vòng lặp và trước transaction 500, 501. Chế độ `time` đo thời gian bằng `CLOCK_MONOTONIC` qua 7 vòng, mỗi vòng chạy lần lượt bốn cấu hình. Theo sau là hai script awk. Script thứ nhất đếm syscall theo tên và theo file rồi chia cho 1000. Script thứ hai tính trung vị thời gian `fdatasync` đo bằng `strace -T`.

<details>
<summary>Code</summary>

```c
/* Cost of one autocommit INSERT in locking_mode=NORMAL vs EXCLUSIVE
 * (SQLite 3.53.4, journal_mode=DELETE). Each run makes a fresh shop.db with
 * 100 orders, opens a connection, sets locking_mode and synchronous, reads
 * once, then times N=1000 autocommit INSERTs of one order each (one prepared
 * statement, bound and reset in the loop).
 *   ./cost trace <normal|exclusive> <off|full>
 *       one run; writes "== loop start" / "== loop end" to stdout around the
 *       loop, and "== txn 500" / "== txn 501" before those transactions, so
 *       an strace log can be cut there
 *   ./cost time <runs>
 *       <runs> rounds; each round runs the four configurations in turn and
 *       prints microseconds per transaction; then median and min-max
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 cost.c -lm -o cost && ./cost time 7
 */
#include "sqlite3.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define N 1000
#define MAX_RUNS 32

static void die(sqlite3 *db, const char *what) {
  fprintf(stderr, "%s: %s\n", what, sqlite3_errmsg(db));
  exit(1);
}

static void exec(sqlite3 *db, const char *sql) {
  if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) die(db, sql);
}

static double now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

/* One run; returns microseconds per transaction. */
static double one_run(const char *mode, const char *sync, int markers) {
  sqlite3 *db;
  sqlite3_stmt *ins;
  char sql[128];
  unlink("shop.db");
  unlink("shop.db-journal");
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) die(db, "open");
  exec(db, "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
           " amount INTEGER, note TEXT);"
           "WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s"
           " WHERE i<100) INSERT INTO orders(customer, amount, note)"
           " SELECT 'Minh', 100+i, 'deliver after 5 pm' FROM s");
  snprintf(sql, sizeof sql, "PRAGMA locking_mode=%s; PRAGMA synchronous=%s",
           mode, sync);
  exec(db, sql);
  exec(db, "SELECT count(*) FROM orders");
  if (sqlite3_prepare_v2(db,
                         "INSERT INTO orders(customer, amount, note)"
                         " VALUES ('Lan', ?1, 'gift wrap')",
                         -1, &ins, 0) != SQLITE_OK)
    die(db, "prepare");
  if (markers) printf("== loop start\n");
  double t0 = now_us();
  for (int i = 0; i < N; i++) {
    if (markers && (i == 500 || i == 501)) printf("== txn %d\n", i);
    sqlite3_bind_int(ins, 1, 100 + i % 900);
    if (sqlite3_step(ins) != SQLITE_DONE) die(db, "insert");
    sqlite3_reset(ins);
  }
  double t1 = now_us();
  if (markers) printf("== loop end\n");
  sqlite3_finalize(ins);
  sqlite3_close(db);
  return (t1 - t0) / N;
}

static int cmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc == 4 && strcmp(argv[1], "trace") == 0) {
    one_run(argv[2], argv[3], 1);
    return 0;
  }
  if (argc != 3 || strcmp(argv[1], "time") != 0) return 1;
  int runs = atoi(argv[2]);
  if (runs < 1 || runs > MAX_RUNS) return 1;
  const char *modes[] = {"normal", "exclusive", "normal", "exclusive"};
  const char *syncs[] = {"off", "off", "full", "full"};
  double us[4][MAX_RUNS];
  for (int r = 0; r < runs; r++) {
    printf("round %d:", r + 1);
    for (int c = 0; c < 4; c++) {
      us[c][r] = one_run(modes[c], syncs[c], 0);
      printf(" %s/%s %.1f", modes[c], syncs[c], us[c][r]);
    }
    printf("  (us per txn)\n");
  }
  for (int c = 0; c < 4; c++) {
    qsort(us[c], runs, sizeof us[c][0], cmp);
    double med = runs % 2 ? us[c][runs / 2]
                          : (us[c][runs / 2 - 1] + us[c][runs / 2]) / 2;
    printf("%-9s synchronous=%-4s runs=%d median=%.1f min=%.1f max=%.1f"
           " us per txn\n",
           modes[c], syncs[c], runs, med, us[c][0], us[c][runs - 1]);
  }
  return 0;
}
```

</details>

<details>
<summary>Code</summary>

```bash
# count.awk: counts system calls between the loop markers of each strace
# log, per system call and per file, divided by the 1000 transactions.
cat > count.awk <<'EOF'
FNR == 1 { cfg = FILENAME; sub(/\.trace$/, "", cfg);
           cfgs[++ncfg] = cfg; on = 0 }
/== loop start/ { on = 1; next }
/== loop end/ { on = 0 }
/^write\(1</ { next }
on {
  name = $0; sub(/\(.*/, "", name)
  if ($0 ~ /shop\.db-journal/) f = "journal"
  else if ($0 ~ /shop\.db-wal/) f = "wal"
  else if ($0 ~ /shop\.db/) f = "db"
  else if ($0 ~ /<\.>|"\."/) f = "dir"
  else f = "-"
  k = name " " f; keys[k] = 1; c[cfg, k]++
  if (name == "fcntl") fc[cfg]++; else if (f != "-") fo[cfg]++
}
END {
  printf "%-22s", "per txn"
  for (i = 1; i <= ncfg; i++) printf " %15s", cfgs[i]
  printf "\n"
  for (k in keys) {
    printf "%-22s", k
    for (i = 1; i <= ncfg; i++) printf " %15.3f", c[cfgs[i], k] / 1000
    printf "\n"
  }
  printf "%-22s", "fcntl total"
  for (i = 1; i <= ncfg; i++) printf " %15.3f", fc[cfgs[i]] / 1000
  printf "\n%-22s", "other file calls"
  for (i = 1; i <= ncfg; i++) printf " %15.3f", fo[cfgs[i]] / 1000
  printf "\n"
}
EOF
```

</details>

<details>
<summary>Code</summary>

```bash
# median.awk: reads "<file> <seconds>" lines sorted by file, then by
# seconds, and prints per file the number of calls, median, min and max
# in microseconds.
cat > median.awk <<'EOF'
function flush(  med) {
  if (n == 0) return
  if (n % 2) med = v[(n + 1) / 2]
  else med = (v[n / 2] + v[n / 2 + 1]) / 2
  printf "  %-16s n=%d median=%.0f min=%.0f max=%.0f us\n", f, n, 1e6 * med,
         1e6 * v[1], 1e6 * v[n]
}
$1 != f { flush(); f = $1; n = 0 }
{ v[++n] = $2 }
END { flush() }
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 5.69, 5.16, 4.85
# -> 22
gcc -O2 -Wall -DHAVE_FDATASYNC=1 cost.c -lm -o cost
for m in normal exclusive; do for s in off full; do strace -o $m-$s.trace -y -s 16 ./cost trace $m $s > /dev/null && sed -i "s|$PWD/||g; s|$PWD|.|g" $m-$s.trace; done; done
LC_ALL=C awk -f count.awk normal-off.trace exclusive-off.trace normal-full.trace exclusive-full.trace | { read -r h; echo "$h"; LC_ALL=C sort; }
# -> per txn                     normal-off   exclusive-off     normal-full  exclusive-full
# -> close dir                        0.000           0.000           1.000           0.001
# -> close journal                    1.000           0.000           1.000           0.000
# -> fcntl db                         9.000           0.003           9.000           0.003
# -> fcntl total                      9.000           0.003           9.000           0.003
# -> fdatasync db                     0.000           0.000           1.000           1.000
# -> fdatasync dir                    0.000           0.000           1.000           0.001
# -> fdatasync journal                0.000           0.000           2.000           3.000
# -> geteuid -                        1.000           0.001           1.000           0.001
# -> getpid -                         1.000           0.001           1.000           0.001
# -> newfstatat db                    3.000           0.002           3.000           0.002
# -> newfstatat journal               2.000           0.001           2.000           0.001
# -> newfstatat wal                   1.000           0.000           1.000           0.000
# -> openat dir                       0.000           0.000           1.000           0.001
# -> openat journal                   1.000           0.001           1.000           0.001
# -> other file calls                19.007           6.039          27.007          12.042
# -> pread64 db                       1.000           0.000           1.000           0.000
# -> pread64 journal                  0.000           0.000           1.000           1.000
# -> pwrite64 db                      2.007           1.014           2.007           1.014
# -> pwrite64 journal                 7.000           5.021           8.000           6.021
# -> unlink journal                   1.000           0.000           1.000           0.000
sed -n "/== txn 500/,/== txn 501/p" normal-full.trace | grep -v -e getpid -e geteuid
# -> write(1</dev/null>, "== txn 500\n", 11) = 11
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD<.>, "shop.db-journal", 0x7ffc020a0af0, 0) = -1 ENOENT (No such file or directory)
# -> pread64(3<shop.db>, "\0\0\1\366\0\0\0\6\0\0\0\0\0\0\0\0", 16, 24) = 16
# -> newfstatat(AT_FDCWD<.>, "shop.db-wal", 0x7ffc020a0af0, 0) = -1 ENOENT (No such file or directory)
# -> newfstatat(3<shop.db>, "", {st_mode=S_IFREG|0644, st_size=24576, ...}, AT_EMPTY_PATH) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = 0
# -> newfstatat(AT_FDCWD<.>, "shop.db", {st_mode=S_IFREG|0644, st_size=24576, ...}, 0) = 0
# -> newfstatat(AT_FDCWD<.>, "shop.db", {st_mode=S_IFREG|0644, st_size=24576, ...}, 0) = 0
# -> openat(AT_FDCWD<.>, "shop.db-journal", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 4<shop.db-journal>
# -> newfstatat(4<shop.db-journal>, "", {st_mode=S_IFREG|0644, st_size=0, ...}, AT_EMPTY_PATH) = 0
# -> pwrite64(4<shop.db-journal>, "\0\0\0\0\0\0\0\0\0\0\0\0s\220CH"..., 512, 0) = 512
# -> pwrite64(4<shop.db-journal>, "\0\0\0\6", 4, 512) = 4
# -> pwrite64(4<shop.db-journal>, "\r\0\0\0|\5X\0\17\352\17\324\17\276\17\250"..., 4096, 516) = 4096
# -> pwrite64(4<shop.db-journal>, "s\220F\360", 4, 4612) = 4
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> pwrite64(4<shop.db-journal>, "\0\0\0\1", 4, 4616) = 4
# -> pwrite64(4<shop.db-journal>, "SQLite format 3\0"..., 4096, 4620) = 4096
# -> pwrite64(4<shop.db-journal>, "s\220CH", 4, 8716) = 4
# -> pread64(4<shop.db-journal>, "", 8, 9216) = 0
# -> fdatasync(4<shop.db-journal>) = 0
# -> openat(AT_FDCWD<.>, ".", O_RDONLY|O_CLOEXEC) = 5<.>
# -> fdatasync(5<.>) = 0
# -> close(5<.>)    = 0
# -> pwrite64(4<shop.db-journal>, "\331\325\5\371 \241c\327\0\0\0\2", 12, 0) = 12
# -> fdatasync(4<shop.db-journal>) = 0
# -> pwrite64(3<shop.db>, "SQLite format 3\0"..., 4096, 0) = 4096
# -> pwrite64(3<shop.db>, "\r\0\0\0}\5B\0\17\352\17\324\17\276\17\250"..., 4096, 20480) = 4096
# -> fdatasync(3<shop.db>) = 0
# -> close(4<shop.db-journal>) = 0
# -> unlink("shop.db-journal") = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=2}) = 0
# -> fcntl(3<shop.db>, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> write(1</dev/null>, "== txn 501\n", 11) = 11
sed -n "/== txn 500/,/== txn 501/p" exclusive-full.trace
# -> write(1</dev/null>, "== txn 500\n", 11) = 11
# -> pwrite64(4<shop.db-journal>, "\0\0\0\0\0\0\0\0\0\0\0\0\\\244\273\247"..., 512, 0) = 512
# -> pwrite64(4<shop.db-journal>, "\0\0\0\6", 4, 512) = 4
# -> pwrite64(4<shop.db-journal>, "\r\0\0\0|\5X\0\17\352\17\324\17\276\17\250"..., 4096, 516) = 4096
# -> pwrite64(4<shop.db-journal>, "\\\244\277O", 4, 4612) = 4
# -> pread64(4<shop.db-journal>, "\0\0\0\0\0\0\0\0", 8, 5120) = 8
# -> fdatasync(4<shop.db-journal>) = 0
# -> pwrite64(4<shop.db-journal>, "\331\325\5\371 \241c\327\0\0\0\1", 12, 0) = 12
# -> fdatasync(4<shop.db-journal>) = 0
# -> pwrite64(3<shop.db>, "\r\0\0\0}\5B\0\17\352\17\324\17\276\17\250"..., 4096, 20480) = 4096
# -> fdatasync(3<shop.db>) = 0
# -> pwrite64(4<shop.db-journal>, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"..., 28, 0) = 28
# -> fdatasync(4<shop.db-journal>) = 0
# -> write(1</dev/null>, "== txn 501\n", 11) = 11
./cost time 7
# -> round 1: normal/off 121.7 exclusive/off 17.7 normal/full 3617.4 exclusive/full 4514.2  (us per txn)
# -> round 2: normal/off 128.7 exclusive/off 19.5 normal/full 3844.2 exclusive/full 4482.5  (us per txn)
# -> round 3: normal/off 123.4 exclusive/off 13.0 normal/full 3586.7 exclusive/full 4866.4  (us per txn)
# -> round 4: normal/off 113.3 exclusive/off 23.9 normal/full 3545.3 exclusive/full 4533.5  (us per txn)
# -> round 5: normal/off 111.4 exclusive/off 15.7 normal/full 3567.5 exclusive/full 4505.4  (us per txn)
# -> round 6: normal/off 99.2 exclusive/off 19.4 normal/full 3603.5 exclusive/full 4485.4  (us per txn)
# -> round 7: normal/off 121.3 exclusive/off 16.7 normal/full 3645.5 exclusive/full 4615.5  (us per txn)
# -> normal    synchronous=off  runs=7 median=121.3 min=99.2 max=128.7 us per txn
# -> exclusive synchronous=off  runs=7 median=17.7 min=13.0 max=23.9 us per txn
# -> normal    synchronous=full runs=7 median=3603.5 min=3545.3 max=3844.2 us per txn
# -> exclusive synchronous=full runs=7 median=4514.2 min=4482.5 max=4866.4 us per txn
for m in normal exclusive; do strace -o T-$m.trace -T -y -e trace=fdatasync,write ./cost trace $m full > /dev/null && sed -i "s|$PWD/||g; s|$PWD|.|g" T-$m.trace; done
for m in normal exclusive; do echo "$m, synchronous=full, fdatasync time under strace -T:"; sed -n "/== loop start/,/== loop end/p" T-$m.trace | grep "^fdatasync" | sed -E "s/^fdatasync\([0-9]+<([^>]*)>\).*<([0-9.]+)>$/\1 \2/" | LC_ALL=C sort -k1,1 -k2,2g | LC_ALL=C awk -f median.awk; done
# -> normal, synchronous=full, fdatasync time under strace -T:
# ->   .                n=1000 median=11 min=8 max=1260 us
# ->   shop.db          n=1000 median=1104 min=958 max=1983 us
# ->   shop.db-journal  n=2000 median=1123 min=942 max=2604 us
# -> exclusive, synchronous=full, fdatasync time under strace -T:
# ->   .                n=1 median=1090 min=1090 max=1090 us
# ->   shop.db          n=1000 median=1098 min=944 max=4233 us
# ->   shop.db-journal  n=3000 median=1100 min=920 max=2028 us
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 5.35, 5.11, 4.86
# -> 22
for f in normal-full exclusive-full; do printf "%s: " $f; sed -n "/== loop start/,/== loop end/p" $f.trace | grep "^pwrite64(3<shop.db>" | sed -E "s/.*, ([0-9]+)\) = .*/\1/" | LC_ALL=C sort -n | uniq -c | LC_ALL=C awk "{ printf \"page%d=%d \", \$2/4096+1, \$1 } END { print \"\" }"; done
# -> normal-full: page1=1000 page2=42 page3=1 page4=170 page5=170 page6=170 page7=170 page8=170 page9=114 
# -> exclusive-full: page1=7 page2=42 page3=1 page4=170 page5=170 page6=170 page7=170 page8=170 page9=114 
sed -n "/== loop start/,/== loop end/p" normal-full.trace | grep "^newfstatat(3<shop.db>" | grep -o "st_size=[0-9]*" | LC_ALL=C sort -t= -k2,2n -u | tr "\n" " "; echo
# -> st_size=8192 st_size=16384 st_size=20480 st_size=24576 st_size=28672 st_size=32768 st_size=36864 
```

</details>

Gom lại theo cấu hình, mỗi số đếm là số lời gọi chia cho 1000 transaction:

<div align="center">

| Cấu hình | `fcntl` | Syscall file khác | `fdatasync` | Thời gian một transaction, trung vị (min-max) |
|:---|---:|---:|---:|---:|
| `NORMAL`, `synchronous=OFF` | 9 | 19.007 | 0 | 121 µs (99-129) |
| `EXCLUSIVE`, `synchronous=OFF` | 0.003 | 6.039 | 0 | 18 µs (13-24) |
| `NORMAL`, `synchronous=FULL` | 9 | 27.007 | 4 | 3604 µs (3545-3844) |
| `EXCLUSIVE`, `synchronous=FULL` | 0.003 | 12.042 | 4.001 | 4514 µs (4483-4866) |

</div>

Cột `fdatasync` cộng ba dòng `fdatasync` của bảng đếm. Các số giải thích như sau:

- **`fcntl`: 9 xuống 0.003.** Ở `NORMAL`, mỗi transaction đi đủ 9 lời gọi của mục 5.1, như log của transaction 500. Ở `EXCLUSIVE`, cả vòng lặp chỉ có $0.003 \cdot 1000 = 3$ lời gọi. SHARED đã có từ câu `SELECT` trước vòng lặp, nên chỉ còn `WR R`, `WR P`, `WR S` của transaction đầu, như phần b1.
- **Syscall file khác ở `OFF`: 19.007 xuống 6.039.** Ở `NORMAL`, mỗi transaction có bước kiểm của mục 5.2 (`newfstatat` journal, wal, db và `pread64 db`). Nó còn `stat` file database hai lần trước khi tạo journal: một lần trong `fileHasMoved()` ([`os_unix.c` dòng 1629](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1629)), mà `databaseIsUnmoved()` gọi qua `SQLITE_FCNTL_HAS_MOVED` ([`pager.c` dòng 4195](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4195)), một lần để lấy quyền file ([`os_unix.c` dòng 6427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6427)). Sau đó là `openat` journal, `fstat` journal, 7 lời gọi `pwrite64` journal, khoảng 2 lời gọi `pwrite64` vào `shop.db`, rồi `close` và `unlink` journal. Tổng là $1 + 3 + 2 + 1 + 1 + 1 + 2.007 + 7 + 1 = 19.007$. Ở `EXCLUSIVE`, pager không về trạng thái `PAGER_OPEN`, mà bước kiểm và bước đọc kích thước file chỉ chạy ở trạng thái đó ([`pager.c` dòng 5312](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5312), [dòng 5493](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5493)). Journal cũng mở một lần rồi giữ fd. Còn lại $1.014 + 5.021 + 0.002 + 0.001 + 0.001 = 6.039$.
- **`pwrite64 journal`: 7 ở `NORMAL`, 5.021 ở `EXCLUSIVE`.** `NORMAL` ghi header 512 byte, rồi 3 lời gọi cho mỗi bản ghi của page 1 và page lá, tức $1 + 2 \cdot 3 = 7$. `EXCLUSIVE` ghi header, 3 lời gọi cho bản ghi page lá, và 28 byte 0 lên header khi commit ([`pager.c` dòng 1410-1411](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1410-L1411)), tức $1 + 3 + 1 = 5$. Phần lẻ 0.021 là 7 transaction có thêm bản ghi page 1, $7 \cdot 3 = 21$ lời gọi. `getpid` và `geteuid` đi kèm mỗi lần mở journal ([`os_unix.c` dòng 6618](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6618), [dòng 719](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L719)), và không tính vào syscall file.
- **Page 1 chỉ được ghi khi cần.** Hai lệnh cuối đếm lần ghi theo page. Ngoài page 1, hai mode ghi cùng số lần, $42 + 1 + 5 \cdot 170 + 114 = 1007$. Page 1 được ghi 1000 lần ở `NORMAL` nhưng 7 lần ở `EXCLUSIVE`, nên `pwrite64 db` là 2.007 và 1.014. Ở `NORMAL`, mỗi transaction tăng bộ đếm thay đổi ở offset 24 của page 1. Ở `EXCLUSIVE`, *"a connection need only update the change-counter once, for the first transaction committed"* ([`pager.c` dòng 488-490](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L488-L490)). Sáu lần còn lại là lúc file dài thêm, vì header page 1 giữ kích thước database ([`btree.c` dòng 6776](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6776), [dòng 6800](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6800)). Lệnh cuối, chạy trên log của `NORMAL`, cho thấy 7 kích thước file khác nhau, tức 6 lần dài thêm. Hai mode chèn cùng dữ liệu và ghi cùng các page 2 tới 9, nên file dài thêm cùng số lần.
- **Ở `FULL`, mỗi cột thêm lời gọi sync và ghi `nRec`.** `NORMAL` thêm $27.007 - 19.007 = 8$ lời gọi. Đó là 2 lần sync journal, sync thư mục cùng `openat` và `close` thư mục, sync database, `pread64` journal ở chỗ header kế tiếp, và `pwrite64` ghi `nRec`. `EXCLUSIVE` thêm $12.042 - 6.039 = 6.003$ lời gọi. Đó là 3 lần sync journal, sync database, `pread64` journal, `pwrite64` ghi `nRec`, và 0.003 cho lần sync thư mục duy nhất.
- **`OFF`: `EXCLUSIVE` nhanh hơn $121.3 / 17.7 \approx 6.9$ lần.** Không còn sync, phần còn lại là lock và việc quản lý journal. Hai khoảng min-max không chồng nhau.
- **`FULL`: `EXCLUSIVE` chậm hơn $4514.2 / 3603.5 \approx 1.25$ lần.** Cả hai đều 4 lần `fdatasync` mỗi transaction, nhưng không cùng loại. `NORMAL` sync thư mục mỗi lần tạo journal, và lần sync này có trung vị 11 µs. `EXCLUSIVE` không tạo journal mới, nhưng sync thêm journal sau khi ghi 0 lên header ([`pager.c` dòng 1413-1414](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1413-L1414)). Lần sync đó tốn như sync dữ liệu, khoảng 1.1 ms. Cộng các trung vị: `NORMAL` $2 \cdot 1123 + 1104 + 11 = 3361$ µs trên 3604 µs đo được, `EXCLUSIVE` $3 \cdot 1100 + 1098 = 4398$ µs trên 4514 µs. Thời gian dưới `strace -T` có cộng phần chậm do `strace`.

Kết quả `FULL` gắn với filesystem của lab, ZFS trên NVMe, nơi sync thư mục có trung vị 11 µs còn sync file khoảng 1.1 ms. Lab không đo filesystem khác, nên không rút ra được quy tắc chung rằng `EXCLUSIVE` chậm hơn. Máy đo cũng không rảnh: load average là 5.69 lúc đầu và 5.35 lúc cuối, trên 22 CPU. Điều chắc chắn là số lời gọi `fcntl` và số syscall trên file giảm, như tài liệu nói. Thời gian thì tuỳ giá của từng lần sync.

## 6. SQLITE_BUSY và busy handler

`SQLITE_BUSY` (mã 5) là kết quả của một lần xin lock bị từ chối mà SQLite không chờ thêm. Tài liệu định nghĩa mã này như sau. *"The SQLITE_BUSY result code indicates that the database file could not be written (or in some cases read) because of concurrent activity by some other database connection, usually a database connection in a separate process."* ([rescode](https://www.sqlite.org/rescode.html#busy)). Chờ hay không do busy handler quyết định. Đó là hàm ứng dụng cài cho connection, và SQLite gọi nó giữa các lần thử lại. Mục 6.1 chỉ ra bước chuyển nào được chờ, mục 6.2 cho thấy busy handler nhận gì, mục 6.3 đo lịch ngủ của busy handler mà `sqlite3_busy_timeout()` cài.

### 6.1. Chỗ trả SQLITE_BUSY

Mỗi lần kernel từ chối một lời gọi `fcntl()`, `unixLock()` trả `SQLITE_BUSY` ngay (mục 3.2). Thử lại hay không là việc của hai vòng lặp ở tầng trên. Vòng thứ nhất là `pager_wait_on_lock()` trong pager ([`pager.c` dòng 4005-4007](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4005-L4007)):

```c
  do {
    rc = pagerLockDb(pPager, locktype);
  }while( rc==SQLITE_BUSY && pPager->xBusyHandler(pPager->pBusyHandlerArg) );
```

Pager chỉ dùng vòng này cho hai trong bốn bước đi lên. Comment trên `sqlite3PagerSetBusyHandler()` liệt kê cả bốn ([`pager.c` dòng 3758-3763](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3758-L3763)):

```c
**   Transition                        | Invokes xBusyHandler
**   --------------------------------------------------------
**   NO_LOCK       -> SHARED_LOCK      | Yes
**   SHARED_LOCK   -> RESERVED_LOCK    | No
**   SHARED_LOCK   -> EXCLUSIVE_LOCK   | No
**   RESERVED_LOCK -> EXCLUSIVE_LOCK   | Yes
```

Hai bước `No` gọi `pagerLockDb()` đúng một lần: RESERVED trong `sqlite3PagerBegin()` ([`pager.c` dòng 6002](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002)), EXCLUSIVE khi rollback hot journal ([`pager.c` dòng 5354](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5354)). Bước `Yes` đầu tiên là SHARED ở đầu mỗi transaction ([`pager.c` dòng 5318](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5318)). Bước thứ hai là EXCLUSIVE, xin qua `sqlite3PagerExclusiveLock()` ([`pager.c` dòng 6479](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6479)). `COMMIT` gọi hàm này từ `vdbeCommit()` ([`vdbeaux.c` dòng 2973](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2973)), spill gọi nó từ `syncJournal()` ([`pager.c` dòng 4341](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341)).

Vòng thứ hai bọc cả lần mở transaction trong `btreeBeginTrans()`. Mỗi vòng lấy SHARED nếu chưa có, kể cả rollback hot journal nếu có, rồi RESERVED nếu câu lệnh cần ghi. Vòng chỉ lặp lại khi connection chưa có transaction nào trước câu lệnh, tức `inTransaction==TRANS_NONE` ([`btree.c` dòng 3740-3741](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3740-L3741)):

```c
  }while( (rc&0xFF)==SQLITE_BUSY && pBt->inTransaction==TRANS_NONE &&
          btreeInvokeBusyHandler(pBt) );
```

Trong trường hợp đó, `unlockBtreeIfUnused()` bỏ mọi lock vừa lấy trước khi hỏi busy handler ([`btree.c` dòng 3729-3732](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3729-L3732)). Connection ngủ mà không giữ lock nào. Nếu connection đã có transaction đọc, vòng không lặp và `SQLITE_BUSY` về thẳng ứng dụng. Comment trên hàm nói lý do: *"But if there was previously a read-lock, do not invoke the busy handler - just return SQLITE_BUSY. SQLITE_BUSY is returned when there is already a read-lock in order to avoid a deadlock."* ([`btree.c` dòng 3586-3588](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3586-L3588)). Mục 7 chạy đúng tình huống deadlock đó.

> Busy handler chỉ cứu được câu lệnh mở transaction và bước từ RESERVED lên EXCLUSIVE. Câu ghi đầu tiên bên trong một transaction đọc nhận `SQLITE_BUSY` ngay khi RESERVED bị từ chối, dù busy timeout dài bao nhiêu.

Ghép hai vòng lại, mỗi bước đi lên của một câu SQL thuộc một hàng của bảng dưới. Cột cuối là chỗ note đo hàng đó.

<div align="center">

| Bước chuyển | Câu SQL gây ra | Vòng gọi busy handler | Đo ở |
|:---|:---|:---|:---|
| UNLOCKED → SHARED | câu đầu tiên đọc file trong transaction | `pager_wait_on_lock()`, nằm trong vòng của `btreeBeginTrans()` | mục 6.2 |
| SHARED → RESERVED, chưa có transaction | `BEGIN IMMEDIATE`, `BEGIN EXCLUSIVE`, câu ghi ở autocommit | vòng của `btreeBeginTrans()` | mục 6.2 và 7, với `BEGIN IMMEDIATE` |
| SHARED → RESERVED, đã có transaction đọc | câu ghi đầu tiên sau `SELECT` trong `BEGIN` | không, `SQLITE_BUSY` ngay | mục 7 |
| RESERVED → EXCLUSIVE | `COMMIT`, spill, `BEGIN EXCLUSIVE` | `pager_wait_on_lock()` | mục 7, với `COMMIT` |
| SHARED → EXCLUSIVE | rollback hot journal, ở câu đầu tiên của transaction | vòng của `btreeBeginTrans()`, pager không gọi | cuối mục 6.1 |

</div>

Không cài busy handler thì mọi hàng trả `SQLITE_BUSY` ở lần từ chối đầu tiên, và đó là mặc định. Tài liệu viết: *"If the busy callback is NULL, then SQLITE_BUSY is returned immediately upon encountering the lock."* và *"The default busy callback is NULL."* ([c3ref/busy_handler](https://www.sqlite.org/c3ref/busy_handler.html)). Bảng tương thích ở mục 2.1 đo ở đúng chế độ này.

Mọi `SQLITE_BUSY` ở rollback journal trong note này có extended code cũng là 5, như cột `ext=5` ở mục 7. Ba mã mở rộng của nó thuộc WAL hay blocking lock ([`sqlite.h.in` dòng 544-546](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L544-L546)). `SQLITE_BUSY_RECOVERY` là $5 + 1 \cdot 256 = 261$, `SQLITE_BUSY_SNAPSHOT` là $5 + 2 \cdot 256 = 517$ (mục 8.3), `SQLITE_BUSY_TIMEOUT` là $5 + 3 \cdot 256 = 773$. Byte thấp của cả ba vẫn là 5, nên vòng của btree ở trên so `(rc&0xFF)==SQLITE_BUSY`.

`SQLITE_BUSY` cũng khác `SQLITE_LOCKED` (mã 6): *"SQLITE_BUSY indicates a conflict with a separate database connection, probably in a separate process, whereas SQLITE_LOCKED indicates a conflict within the same database connection (or sometimes a database connection with a shared cache)."* ([rescode](https://www.sqlite.org/rescode.html#busy)). Hai connection trong cùng process vẫn nhận `SQLITE_BUSY` (mục 4.2).

Hàng cuối của bảng dễ đọc sai. Pager xin EXCLUSIVE để rollback hot journal đúng một lần, không qua `pager_wait_on_lock()`. Nhưng lỗi của lời xin đó trả về `lockBtree()`, rồi về vòng của `btreeBeginTrans()`. Lúc đó connection chưa có transaction, nên vòng này gọi busy handler và thử lại.

Chương trình dưới đây đo bước này. Trước mỗi lần chạy, script dựng lại hot journal cạnh `shop.db` bằng cách của mục 3.2. Process G không dùng SQLite. G mở `shop.db` bằng `open(2)` và giữ read lock trên vùng S bằng `fcntl(F_SETLK, F_RDLCK)`. Read lock này để process khác lấy được SHARED, nhưng chặn `WR S`, tức chặn EXCLUSIVE. Một connection mới chạy `SELECT count(*), sum(amount) FROM orders` với busy timeout 0, 300 và 1000 ms, mỗi giá trị 5 lần. Sau đó là 5 lần với timeout 2000 ms, trong lúc G thả lock sau 500 ms.

Chương trình đếm hai thứ mà không cần `strace`. Thứ nhất là số lời xin `WR S` và số lời bị từ chối với `EAGAIN`. Nó đếm bằng cách thay system call `"fcntl"` của unix VFS qua `xSetSystemCall`. Thứ hai là số lần ngủ và tổng thời gian ngủ đã xin, đếm bằng cách bọc `xSleep` của VFS. Thời gian của lệnh đo bằng `CLOCK_MONOTONIC`. Một lần chạy thêm dưới `strace` cho thấy các lời gọi của một vòng thử, và `gdb` cho thấy hàm nào gọi busy handler.

<details>
<summary>Code</summary>

```c
/* Does the busy timeout still help when a new connection must go from
 * SHARED straight to EXCLUSIVE to roll back a hot journal?
 *
 * shop.db must already have a hot journal next to it (see hotbusy.sh).
 * The parent forks a guard process G that opens shop.db with open(2), not
 * with SQLite, and takes a POSIX read lock on the SHARED range
 * (offset 1073741826, 510 bytes) with fcntl(F_SETLK, F_RDLCK). That read
 * lock lets other processes take SHARED but refuses the write lock on the
 * same range that EXCLUSIVE needs. G keeps the lock for hold_ms, or, with
 * hold_ms = -1, until the parent is done.
 *
 * The parent then opens shop.db with SQLite, sets sqlite3_busy_timeout(),
 * and runs SELECT count(*), sum(amount) FROM orders. It counts, without
 * strace, two things inside SQLite's unix VFS:
 *   - every fcntl() call, through xSetSystemCall("fcntl"): how many write
 *     locks on the SHARED range were asked for and how many failed with
 *     EAGAIN;
 *   - every xSleep() call of the VFS, which is how the default busy
 *     handler sleeps: how many, and the requested total in ms.
 *
 * Usage: ./hotbusy timeout_ms hold_ms [locks]
 *   "locks" also prints G's lines from /proc/locks before the SELECT.
 *
 * Build (hotbusy_g only for the gdb backtrace):
 *   gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
 *   gcc -O2 -Wall hotbusy.c sqlite3.o -lm -o hotbusy
 *   gcc -O0 -g -DHAVE_FDATASYNC=1 hotbusy.c sqlite3.c -lm -o hotbusy_g
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sqlite3.h"

#define SHARED_FIRST 1073741826
#define SHARED_SIZE 510

static int (*real_fcntl)(int, int, ...);
static int (*real_sleep)(sqlite3_vfs *, int);
static int wr_s_asked, wr_s_denied, sleeps;
static long slept_us;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* Replaces the "fcntl" system call of the unix VFS. */
static int count_fcntl(int fd, int op, ...) {
    va_list ap;
    va_start(ap, op);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    int rc = real_fcntl(fd, op, arg);
    struct flock *fl = arg;
    if (op == F_SETLK && fl->l_type == F_WRLCK &&
        fl->l_start == SHARED_FIRST && fl->l_len == SHARED_SIZE) {
        wr_s_asked++;
        if (rc == -1 && errno == EAGAIN) wr_s_denied++;
    }
    return rc;
}

/* Replaces xSleep of the unix VFS; the default busy handler calls it. */
static int count_sleep(sqlite3_vfs *vfs, int us) {
    sleeps++;
    slept_us += us;
    return real_sleep(vfs, us);
}

/* G: read-lock the SHARED range, report, hold, release, report the time. */
static void guard(int hold_ms, int ack_fd, int ctl_fd) {
    int fd = open("shop.db", O_RDONLY);
    struct flock fl = {.l_type = F_RDLCK, .l_whence = SEEK_SET,
                       .l_start = SHARED_FIRST, .l_len = SHARED_SIZE};
    if (fd < 0 || fcntl(fd, F_SETLK, &fl) != 0) _exit(1);
    if (write(ack_fd, "L", 1) != 1) _exit(1);
    struct pollfd p = {.fd = ctl_fd, .events = POLLIN};
    poll(&p, 1, hold_ms); /* timeout -1: until the parent closes ctl_fd */
    close(fd);            /* closing the fd releases the POSIX lock */
    double t_rel = now_ms();
    if (write(ack_fd, &t_rel, sizeof t_rel) != sizeof t_rel) _exit(1);
    _exit(0);
}

static void print_proc_locks(ino_t ino, pid_t g) {
    char line[256], tail[64], pid_str[16];
    snprintf(tail, sizeof tail, ":%lu ", (unsigned long)ino);
    snprintf(pid_str, sizeof pid_str, " %d ", (int)g);
    FILE *f = fopen("/proc/locks", "r");
    while (f && fgets(line, sizeof line, f)) {
        if (!strstr(line, tail)) continue;
        char *at = strstr(line, pid_str);
        if (at) { /* replace the PID with the role name */
            printf("   /proc/locks: %.*s G %s", (int)(at - line), line,
                   at + strlen(pid_str));
        } else {
            printf("   /proc/locks: %s", line);
        }
    }
    if (f) fclose(f);
}

static int print_row(void *buf, int n, char **val, char **col) {
    snprintf(buf, 64, "%s|%s", val[0], val[1]);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int timeout_ms = atoi(argv[1]), hold_ms = atoi(argv[2]);
    struct stat st;
    if (stat("shop.db", &st) || access("shop.db-journal", F_OK)) {
        printf("need shop.db and a hot shop.db-journal\n");
        return 1;
    }

    int ack[2], ctl[2];
    if (pipe(ack) || pipe(ctl)) return 1;
    pid_t g = fork();
    if (g == 0) {
        close(ack[0]);
        close(ctl[1]);
        guard(hold_ms, ack[1], ctl[0]);
    }
    close(ack[1]);
    close(ctl[0]);
    char c;
    if (read(ack[0], &c, 1) != 1) return 1;
    if (argc > 3) print_proc_locks(st.st_ino, g);

    sqlite3_vfs *vfs = sqlite3_vfs_find(0);
    real_fcntl = (int (*)(int, int, ...))vfs->xGetSystemCall(vfs, "fcntl");
    vfs->xSetSystemCall(vfs, "fcntl", (sqlite3_syscall_ptr)count_fcntl);
    real_sleep = vfs->xSleep;
    vfs->xSleep = count_sleep;

    sqlite3 *db;
    sqlite3_open("shop.db", &db);
    sqlite3_busy_timeout(db, timeout_ms);
    char row[64] = "";
    double t0 = now_ms();
    int rc = sqlite3_exec(db, "SELECT count(*), sum(amount) FROM orders",
                          print_row, row, NULL);
    double t1 = now_ms();

    close(ctl[1]); /* G releases now if it still holds */
    double t_rel;
    if (read(ack[0], &t_rel, sizeof t_rel) != sizeof t_rel) return 1;
    waitpid(g, NULL, 0);

    printf("timeout %4d ms", timeout_ms);
    if (hold_ms >= 0) printf(", G releases at +%.1f ms", t_rel - t0);
    printf(": rc=%d (%s) after %.1f ms, sleeps %d (%ld ms), "
           "WR S asked %d denied %d, %s%s%s\n",
           rc, sqlite3_errstr(rc), t1 - t0, sleeps, slept_us / 1000,
           wr_s_asked, wr_s_denied,
           access("shop.db-journal", F_OK) ? "journal gone" : "journal kept",
           rc == SQLITE_OK ? ", row " : "", row);
    sqlite3_close(db);
    return 0;
}
```

</details>

Script dưới đây dựng `shop.db`, tạo hot journal trước mỗi lần chạy, gọi chương trình trên và tóm tắt kết quả.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Time how long a new connection waits before SQLITE_BUSY when it finds a
# hot journal but cannot get EXCLUSIVE, for busy timeouts 0, 300, 1000 ms,
# then a case where the lock goes away after 500 ms. Run in the directory
# of ./hotbusy and ./hotbusy_g (see hotbusy.c), with the SQLite 3.53.4 CLI
# first on PATH:
#   bash hotbusy.sh
make_base() {
  rm -f base.db
  sqlite3 base.db "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,
      amount INTEGER);
    WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c WHERE i<200)
    INSERT INTO orders(customer, amount)
      SELECT printf('customer-%03d', i % 40), (i * 37) % 1000 FROM c;"
}

# Fresh shop.db, then SIGKILL the CLI on entry to the unlink() that would
# delete the journal at COMMIT: shop.db-journal stays, hot.
make_hot() {
  rm -f shop.db shop.db-journal
  cp base.db shop.db
  (strace -o crash.txt -e trace=unlink -e inject=unlink:signal=KILL:when=1 \
     sqlite3 shop.db 'BEGIN; UPDATE orders SET amount = amount * 2; COMMIT;'
   true) 2> /dev/null
  [ -f shop.db-journal ] || { echo "no hot journal"; exit 1; }
}

# Median and min-max of the time, and the distinct sleep and EAGAIN counts,
# per timeout (and per release time, if any). LC_ALL=C keeps "." as the
# decimal point whatever the locale, or mawk reads 301.7 as 301.
summary() {
  LC_ALL=C awk '{ k = $2 ($4 == "G" ? " ms, G releases at +500" : "")
         t = $0; sub(/.* after /, "", t); sub(/ ms.*/, "", t)
         s = $0; sub(/.* sleeps /, "", s); sub(/ .*/, "", s)
         d = $0; sub(/.* denied /, "", d); sub(/,.*/, "", d)
         r = $0; sub(/.*rc=/, "", r); sub(/ .*/, "", r)
         n[k]++; tm[k, n[k]] = t; rcs[k] = rcs[k] " " r
         if (index(" " sl[k] " ", " " s " ") == 0) sl[k] = sl[k] " " s
         if (index(" " de[k] " ", " " d " ") == 0) de[k] = de[k] " " d
         if (!(k in seen)) { seen[k] = 1; order[++m] = k } }
       END { for (i = 1; i <= m; i++) { k = order[i]
               for (a = 1; a <= n[k]; a++) for (b = a + 1; b <= n[k]; b++)
                 if (tm[k, b] + 0 < tm[k, a] + 0) {
                   x = tm[k, a]; tm[k, a] = tm[k, b]; tm[k, b] = x }
               printf "timeout %s ms: %d runs, rc%s, time median %s ms" \
                      " (min %s, max %s), sleeps%s, WR S denied%s\n",
                      k, n[k], rcs[k], tm[k, int((n[k] + 1) / 2)],
                      tm[k, 1], tm[k, n[k]], sl[k], de[k] } }' runs.txt
}

make_base
SUM='SELECT count(*), sum(amount) FROM orders'
echo "== base.db: journal_mode $(sqlite3 base.db "PRAGMA journal_mode")," \
     "$SUM: $(sqlite3 base.db "$SUM")"
make_hot
echo "== hot journal: files $(ls shop.db* | tr '\n' ' '), crash.txt:"
sed "s#$PWD#.#g" crash.txt
echo "== shop.db as the killed COMMIT left it (immutable=1, no rollback):" \
     "$(sqlite3 'file:shop.db?immutable=1' "$SUM")"

echo "== load: $(LC_ALL=C uptime | sed 's/.*load/load/'), nproc $(nproc)"
: > runs.txt
for t in 0 300 1000; do
  for i in 1 2 3 4 5; do make_hot; ./hotbusy "$t" -1 | tee -a runs.txt; done
done
for i in 1 2 3 4 5; do make_hot; ./hotbusy 2000 500 | tee -a runs.txt; done
echo "== load: $(LC_ALL=C uptime | sed 's/.*load/load/'), nproc $(nproc)"
echo "== summary"
summary

echo "== one more run, timeout 300 ms, under strace (only the SQLite process)"
make_hot
strace -o trace.txt \
  -e trace=fcntl,newfstatat,openat,pread64,close,clock_nanosleep \
  ./hotbusy 300 -1 locks
echo "== trace from the first lock call to the second sleep," \
     "fstat calls dropped"
awk '/l_start=1073741824/ { on = 1 } on && !/newfstatat\([0-9]+, ""/ { print }
     on && /clock_nanosleep/ && ++z == 2 { exit }' trace.txt | sed "s#$PWD#.#g"
WR_S='F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN'
UN_ALL='F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0'
echo "== in trace.txt: clock_nanosleep $(grep -c clock_nanosleep trace.txt)," \
     "WR S -1 EAGAIN $(grep -c "$WR_S" trace.txt)," \
     "unlock whole file $(grep -c "$UN_ALL" trace.txt)"

echo "== who calls the busy handler: gdb on the -O0 -g build, first call"
make_hot
gdb -q -batch -ex 'set print frame-arguments none' \
  -ex 'break sqliteDefaultBusyCallback' -ex run -ex 'bt 6' \
  --args ./hotbusy_g 300 -1 2>&1 | grep '^#'
```

</details>

<details>
<summary>Output</summary>

```bash
sqlite3 -version
# -> 3.53.4 2026-07-24 19:02:57 bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc (64-bit)
gcc -O2 -DHAVE_FDATASYNC=1 -c sqlite3.c
gcc -O2 -Wall hotbusy.c sqlite3.o -lm -o hotbusy
gcc -O0 -g -DHAVE_FDATASYNC=1 hotbusy.c sqlite3.c -lm -o hotbusy_g
bash hotbusy.sh
# -> == base.db: journal_mode delete, SELECT count(*), sum(amount) FROM orders: 200|99700
# -> == hot journal: files shop.db shop.db-journal , crash.txt:
# -> unlink("./shop.db-journal") = ?
# -> +++ killed by SIGKILL +++
# -> == shop.db as the killed COMMIT left it (immutable=1, no rollback): 200|199400
# -> == load: load average: 2.86, 2.72, 2.75, nproc 22
# -> timeout    0 ms: rc=5 (database is locked) after 0.2 ms, sleeps 0 (0 ms), WR S asked 1 denied 1, journal kept
# -> timeout    0 ms: rc=5 (database is locked) after 0.1 ms, sleeps 0 (0 ms), WR S asked 1 denied 1, journal kept
# -> timeout    0 ms: rc=5 (database is locked) after 0.1 ms, sleeps 0 (0 ms), WR S asked 1 denied 1, journal kept
# -> timeout    0 ms: rc=5 (database is locked) after 0.1 ms, sleeps 0 (0 ms), WR S asked 1 denied 1, journal kept
# -> timeout    0 ms: rc=5 (database is locked) after 0.1 ms, sleeps 0 (0 ms), WR S asked 1 denied 1, journal kept
# -> timeout  300 ms: rc=5 (database is locked) after 301.5 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> timeout  300 ms: rc=5 (database is locked) after 301.2 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> timeout  300 ms: rc=5 (database is locked) after 301.9 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> timeout  300 ms: rc=5 (database is locked) after 301.3 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> timeout  300 ms: rc=5 (database is locked) after 301.7 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> timeout 1000 ms: rc=5 (database is locked) after 1003.3 ms, sleeps 19 (1000 ms), WR S asked 20 denied 20, journal kept
# -> timeout 1000 ms: rc=5 (database is locked) after 1003.5 ms, sleeps 19 (1000 ms), WR S asked 20 denied 20, journal kept
# -> timeout 1000 ms: rc=5 (database is locked) after 1003.7 ms, sleeps 19 (1000 ms), WR S asked 20 denied 20, journal kept
# -> timeout 1000 ms: rc=5 (database is locked) after 1003.7 ms, sleeps 19 (1000 ms), WR S asked 20 denied 20, journal kept
# -> timeout 1000 ms: rc=5 (database is locked) after 1002.2 ms, sleeps 19 (1000 ms), WR S asked 20 denied 20, journal kept
# -> timeout 2000 ms, G releases at +500.4 ms: rc=0 (not an error) after 536.6 ms, sleeps 14 (528 ms), WR S asked 15 denied 14, journal gone, row 200|99700
# -> timeout 2000 ms, G releases at +500.3 ms: rc=0 (not an error) after 534.3 ms, sleeps 14 (528 ms), WR S asked 15 denied 14, journal gone, row 200|99700
# -> timeout 2000 ms, G releases at +500.7 ms: rc=0 (not an error) after 534.6 ms, sleeps 14 (528 ms), WR S asked 15 denied 14, journal gone, row 200|99700
# -> timeout 2000 ms, G releases at +500.4 ms: rc=0 (not an error) after 533.9 ms, sleeps 14 (528 ms), WR S asked 15 denied 14, journal gone, row 200|99700
# -> timeout 2000 ms, G releases at +500.3 ms: rc=0 (not an error) after 533.7 ms, sleeps 14 (528 ms), WR S asked 15 denied 14, journal gone, row 200|99700
# -> == load: load average: 2.73, 2.70, 2.74, nproc 22
# -> == summary
# -> timeout 0 ms: 5 runs, rc 5 5 5 5 5, time median 0.1 ms (min 0.1, max 0.2), sleeps 0, WR S denied 1
# -> timeout 300 ms: 5 runs, rc 5 5 5 5 5, time median 301.5 ms (min 301.2, max 301.9), sleeps 12, WR S denied 13
# -> timeout 1000 ms: 5 runs, rc 5 5 5 5 5, time median 1003.5 ms (min 1002.2, max 1003.7), sleeps 19, WR S denied 20
# -> timeout 2000 ms, G releases at +500 ms: 5 runs, rc 0 0 0 0 0, time median 534.3 ms (min 533.7, max 536.6), sleeps 14, WR S denied 14
# -> == one more run, timeout 300 ms, under strace (only the SQLite process)
# ->    /proc/locks: 34: POSIX  ADVISORY  READ G 00:1c:3029560 1073741826 1073742335
# -> timeout  300 ms: rc=5 (database is locked) after 313.9 ms, sleeps 12 (300 ms), WR S asked 13 denied 13, journal kept
# -> == trace from the first lock call to the second sleep, fstat calls dropped
# -> fcntl(4, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(4, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=16928, ...}, 0) = 0
# -> fcntl(4, F_GETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=0}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=16384, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 5
# -> pread64(5, "\331", 1, 0)                = 1
# -> close(5)                                = 0
# -> fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN (Resource temporarily unavailable)
# -> fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=1000000}, NULL) = 0
# -> fcntl(4, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> fcntl(4, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0
# -> fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db-journal", {st_mode=S_IFREG|0644, st_size=16928, ...}, 0) = 0
# -> fcntl(4, F_GETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=0}) = 0
# -> newfstatat(AT_FDCWD, "./shop.db", {st_mode=S_IFREG|0644, st_size=16384, ...}, 0) = 0
# -> openat(AT_FDCWD, "./shop.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 5
# -> pread64(5, "\331", 1, 0)                = 1
# -> close(5)                                = 0
# -> fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = -1 EAGAIN (Resource temporarily unavailable)
# -> fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=2000000}, NULL) = 0
# -> == in trace.txt: clock_nanosleep 12, WR S -1 EAGAIN 13, unlock whole file 13
# -> == who calls the busy handler: gdb on the -O0 -g build, first call
# -> #0  sqliteDefaultBusyCallback (ptr=..., count=...) at sqlite3.c:189113
# -> #1  0x0000555555646adb in sqlite3InvokeBusyHandler (p=...) at sqlite3.c:189156
# -> #2  0x000055555558ae97 in btreeInvokeBusyHandler (pArg=...) at sqlite3.c:75733
# -> #3  0x000055555558cb83 in btreeBeginTrans (p=..., wrflag=..., pSchemaVersion=...) at sqlite3.c:76966
# -> #4  0x000055555558cd91 in sqlite3BtreeBeginTrans (p=..., wrflag=..., pSchemaVersion=...) at sqlite3.c:77036
# -> #5  0x00005555555ff70b in sqlite3InitOne (db=..., iDb=..., pzErrMsg=..., mFlags=...) at sqlite3.c:148168
awk 'function plan(tmout, stop_at,   c, delay, prior, n, slept) {
    for (c = 0; slept < stop_at; c++) {
      if (c < 12) { delay = delays[c + 1]; prior = totals[c + 1] }
      else { delay = 100; prior = 228 + 100 * (c - 11) }
      if (prior + delay > tmout) { delay = tmout - prior; if (delay <= 0) break }
      n++; slept += delay
    }
    return n " sleeps, " slept " ms slept"
  }
  BEGIN {
    split("1 2 5 10 15 20 25 25 25 50 50 100", delays, " ")
    split("0 1 3 8 18 33 53 78 103 128 178 228", totals, " ")
    print "timeout 300 ms: " plan(300, 301) ", then BUSY"
    print "timeout 1000 ms: " plan(1000, 1001) ", then BUSY"
    print "timeout 2000 ms, lock gone at 500 ms: " plan(2000, 500)
  }'
# -> timeout 300 ms: 12 sleeps, 300 ms slept, then BUSY
# -> timeout 1000 ms: 19 sleeps, 1000 ms slept, then BUSY
# -> timeout 2000 ms, lock gone at 500 ms: 14 sleeps, 528 ms slept
```

</details>

Output cho thấy:

- **Hot journal có thật trước mỗi lần chạy.** `crash.txt` cho thấy CLI bị giết ở `unlink("./shop.db-journal")`, nên journal còn trên đĩa. Đọc `shop.db` với URI `immutable=1` ra tổng 199400, gấp đôi 99700 của `base.db`. File database đã mang các page của transaction bị giết. Với `immutable=1`, pager coi như đã giữ lock và bỏ qua bước kiểm hot journal ([`pager.c` dòng 5034-5056](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5034-L5056)), nên lần đọc này không rollback. Mỗi lần chạy gọi lại `make_hot`, và mọi lần trả `rc=5` đều in `journal kept`.
- **G chỉ giữ read lock trên S.** Dòng `/proc/locks` của `shop.db` là `READ G ... 1073741826 1073742335`, tức $1073742335 - 1073741826 + 1 = 510$ byte của vùng S. G không dùng SQLite, nên không có connection nào khác rollback journal hộ.
- **Timeout 0 cho một lời xin và không ngủ.** Cả 5 lần trả `rc=5` sau 0.1 ms (trung vị, min 0.1, max 0.2), với `WR S asked 1 denied 1` và `sleeps 0`. `sqlite3_busy_timeout(db, 0)` gỡ busy handler ([`main.c` dòng 1860-1869](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1860-L1869)), nên `sqlite3InvokeBusyHandler()` trả 0 ngay ([`main.c` dòng 1782-1784](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1782-L1784)).
- **Một vòng thử trong trace.** Một vòng đi từ dòng `F_RDLCK l_start=1073741824` tới `clock_nanosleep` đầu tiên. Phần đầu của vòng giống hệt trace của H ở mục 3.2. Đó là bộ ba SHARED, `newfstatat` trên journal, `F_GETLK` trên R và lần đọc 1 byte `\331` của journal. Lời gọi tiếp theo là `WR S`, và ở đây nó trả `-1 EAGAIN`. Pager gọi `pagerLockDb(pPager, EXCLUSIVE_LOCK)` một lần, hỏng thì nhảy tới nhãn `failed` ([`pager.c` dòng 5339-5357](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5339-L5357)). Ở đó `pager_unlock()` đưa connection về UNLOCKED ([`pager.c` dòng 5497-5500](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5497-L5500)), nên lời gọi kế tiếp là `UN` cả file. Sau đó mới có `clock_nanosleep` 1 ms. Vòng thứ hai lặp lại đủ dãy, kể cả lấy SHARED và kiểm journal, rồi ngủ 2 ms.
- **Ai gọi busy handler.** Ở lần dừng đầu tiên tại `sqliteDefaultBusyCallback`, frame #3 là `btreeBeginTrans` ở `sqlite3.c:76966`. Dòng đó của amalgamation là điều kiện của vòng ở [`btree.c` dòng 3740-3741](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3740-L3741). Thân vòng gọi lại `lockBtree()` ([`btree.c` dòng 3711](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3711)), và `lockBtree()` gọi `sqlite3PagerSharedLock()` ([`btree.c` dòng 3290](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3290)). Vì vậy mỗi vòng thử bắt đầu lại từ SHARED, như trong trace. Không có frame `pager_wait_on_lock()`. Ở bước này vòng của pager chỉ bọc lời xin SHARED, và lời xin đó luôn thành công. Frame #5 là `sqlite3InitOne` ở `sqlite3.c:148168`, tức lời gọi `sqlite3BtreeBeginTrans()` ở [`prepare.c` dòng 262](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c#L262). Như ở mục 3.2, lần thử và lần chờ xảy ra khi `sqlite3_prepare()` nạp schema, trước khi câu `SELECT` chạy.
- **Số lần ngủ khớp lịch của busy timeout.** Timeout 300 ms cho 12 lần ngủ, tổng 300 ms, và cả 13 lời xin `WR S` bị từ chối. Timeout 1000 ms cho 19 lần ngủ, tổng 1000 ms, và 20 lời bị từ chối. Cả 5 lần chạy của mỗi timeout cho cùng các số này. Lần chạy dưới `strace` đếm độc lập được 12 `clock_nanosleep`, 13 `WR S` trả `EAGAIN` và 13 lần `UN` cả file. Lệnh `awk` cuối Output tính trước các số này từ lịch ngủ của `sqliteDefaultBusyCallback()`, lịch mà mục 6.3 đo riêng. Với 300 ms, 11 lần ngủ đầu cộng lại 228 ms. Lần thứ 12 bị cắt còn $300 - 228 = 72$ ms, và lần gọi sau đó trả 0. Số lời xin luôn bằng số lần ngủ cộng 1, gồm lời đầu và một lời sau mỗi lần ngủ.
- **Thời gian tới `SQLITE_BUSY`.** Trung vị của 5 lần là 0.1 ms ở timeout 0 (min 0.1, max 0.2), 301.5 ms ở 300 ms (301.2 tới 301.9) và 1003.5 ms ở 1000 ms (1002.2 tới 1003.7). Phần dư so với tổng thời gian ngủ đã xin là khoảng 1.5 ms và 3.5 ms. Nó gồm phần mỗi lần ngủ dài hơn yêu cầu và công của 13 hay 20 vòng thử, và lab không tách hai phần này. Lần chạy dưới `strace` mất 313.9 ms. `strace` làm chậm mỗi system call, nên lần đó không dùng để đo thời gian.
- **Lock mất thì lời xin kế tiếp rollback.** G thả lock ở +500.3 tới +500.7 ms. Cả 5 lần trả `rc=0`, in `row 200|99700` và `journal gone`. Tổng 99700 là của `base.db`, không phải 199400, nên connection đã rollback journal rồi mới đọc. Mỗi lần có 14 lần ngủ, tổng 528 ms, và `WR S asked 15 denied 14`. Sau 13 lần ngủ, tổng mới là 428 ms và G còn giữ lock, nên lời xin thứ 14 bị từ chối. Lần ngủ thứ 14 dài 100 ms, và lời xin thứ 15 ở khoảng 528 ms thành công. Lệnh `awk` cũng tính ra 14 lần ngủ và 528 ms. Lệnh mất 534.3 ms (trung vị, 533.7 tới 536.6), gồm 528 ms ngủ và phần rollback như trace ở mục 3.2. Lock đã rảnh từ khoảng 500 ms, nhưng connection chỉ thấy ở lời xin sau lần ngủ 100 ms, nên chờ dư khoảng 28 ms.
- **Tải máy.** Load average 1 phút là 2.86 lúc đầu và 2.73 lúc cuối phần đo thời gian, trên 22 CPU.

Lab này chạy với unix VFS và `journal_mode=DELETE`, và gặp hot journal lúc `sqlite3_prepare()` nạp schema. Trong phạm vi đó, lời xin EXCLUSIVE để rollback hot journal không có vòng chờ riêng trong pager. Nhưng `SQLITE_BUSY` của nó về tới vòng của `btreeBeginTrans()`. Vòng này gọi busy handler rồi làm lại cả ba bước, gồm lấy SHARED, kiểm journal và xin EXCLUSIVE. Vì vậy busy timeout vẫn kéo dài lần chờ tới đúng giá trị đặt, theo cùng lịch ngủ như ở các bước khác. Lab không chạy ca connection đã nạp schema rồi mới gặp hot journal. Ca đó đi qua `sqlite3BtreeBeginTrans()` từ `OP_Transaction` ([`vdbe.c` dòng 4128](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4128)), cùng vòng trên, nên có lẽ giống hệt, nhưng chưa đo.

### 6.2. Busy handler

`sqlite3_busy_handler(db, fn, arg)` cài cho connection một hàm `int fn(void *arg, int count)`. Tài liệu mô tả đối số thứ hai và giá trị trả về: *"The second argument to the busy handler callback is the number of times that the busy handler has been invoked previously for the same locking event. If the busy callback returns 0, then no additional attempts are made to access the database and SQLITE_BUSY is returned to the application. If the callback returns non-zero, then another attempt is made to access the database and the cycle repeats."* ([c3ref/busy_handler](https://www.sqlite.org/c3ref/busy_handler.html)).

Cả hai vòng ở mục 6.1 gọi handler qua cùng một hàm ([`main.c` dòng 1782-1792](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1782-L1792)):

```c
int sqlite3InvokeBusyHandler(BusyHandler *p){
  int rc;
  if( p->xBusyHandler==0 || p->nBusy<0 ) return 0;
  rc = p->xBusyHandler(p->pBusyArg, p->nBusy);
  if( rc==0 ){
    p->nBusy = -1;
  }else{
    p->nBusy++;
  }
  return rc;
}
```

`count` là bộ đếm `nBusy` của connection. Handler trả khác 0 thì `nBusy` tăng 1. Handler trả 0 thì `nBusy` thành -1, và mọi lần hỏi sau đó trả 0 mà không gọi handler. `nBusy` về 0 ở ba chỗ: đầu mỗi lần `sqlite3_step()` chạy VDBE ([`vdbe.c` dòng 901](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L901)), cuối mỗi lần prepare ([`prepare.c` dòng 871](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c#L871)), và khi cài handler mới ([`main.c` dòng 1809](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1809)). Vì vậy *"the same locking event"* của tài liệu thực chất là cả một lần `sqlite3_step()`, gồm mọi lần chờ lock trong đó.

Chương trình dưới đây kiểm các quy tắc đó. Process H giữ lock trên `shop.db`, rồi `COMMIT` ở `t0 + 150 ms`. Process W chạy hai câu cùng loại, mỗi câu với một busy handler tự viết. Handler ghi `count` và thời điểm gọi, tính từ lúc W bắt đầu câu, rồi ngủ bằng `nanosleep()` và trả 1. Ở câu 1, handler trả 0 ngay khi `count` bằng 5. Ở câu 2, handler không bỏ cuộc. Đầu vào thay đổi giữa các lần chạy là câu của W (`select` hay `immediate`), lock của H (`exclusive` hay `reserved`) và thời gian ngủ của handler (10 ms hay 0). Chế độ `coldmix` cho W chạy `BEGIN IMMEDIATE` rồi `SELECT` khi chưa nạp schema. Trước mọi câu, W đặt `PRAGMA busy_timeout = 1500`, gọi `sqlite3_busy_handler()`, rồi đọc lại pragma.

<details>
<summary>Code</summary>

```c
// busy_custom.c: what a custom busy handler sees, call by call.
// H (child process) takes a lock on shop.db and COMMITs 150 ms after the
// common start t0. W (parent process) runs two statements of the same kind:
// statement 1 with a handler that gives up at count 5, statement 2 with a
// handler that keeps going. The handler records count and the time since W
// started the statement; at the limit it returns 0 (stop) at once, otherwise
// it sleeps sleep_ms and returns 1 (retry). -g is only for the gdb run.
//   argv[1]  W requests: select    (stmt 1 and 2 = SELECT)
//                        immediate (stmt 1 and 2 = BEGIN IMMEDIATE)
//                        coldselect: as select, schema not loaded yet
//                        coldmix: stmt 1 = BEGIN IMMEDIATE, stmt 2 = SELECT,
//                        schema not loaded yet
//   argv[2]  H lock:    exclusive (BEGIN EXCLUSIVE)
//                       reserved  (BEGIN IMMEDIATE + UPDATE, no COMMIT yet)
//   argv[3]  handler sleep in ms
// Build and run:
//   gcc -O2 -g -Wall -DHAVE_FDATASYNC=1 busy_custom.c sqlite3.c -lm -o busy_custom
//   ./busy_custom select exclusive 10
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include "sqlite3.h"

#define T_REL_MS 150.0
#define MAX_REC (1 << 20)

struct rec {
  int count;
  double t_ms;
};

struct busy_state {
  int limit;
  int sleep_ms;
  double t_stmt;
  int n;
  struct rec recs[MAX_REC];
};

static struct busy_state st;

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void sleep_until_ms(double t) {
  struct timespec ts;
  ts.tv_sec = (time_t)(t / 1e3);
  ts.tv_nsec = (long)((t - ts.tv_sec * 1e3) * 1e6);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) != 0) {
  }
}

static const char *rc_name(int rc) {
  switch (rc) {
    case SQLITE_OK: return "SQLITE_OK";
    case SQLITE_BUSY: return "SQLITE_BUSY";
    case SQLITE_ROW: return "SQLITE_ROW";
    case SQLITE_DONE: return "SQLITE_DONE";
    default: return sqlite3_errstr(rc);
  }
}

static void exec_or_die(sqlite3 *db, const char *sql) {
  char *err = NULL;
  if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
    fprintf(stderr, "%s: %s\n", sql, err);
    exit(1);
  }
}

static int read_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *stmt;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  if (sqlite3_step(stmt) == SQLITE_ROW) v = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  return v;
}

static int log_busy(void *arg, int count) {
  struct busy_state *s = arg;
  if (s->n < MAX_REC) {
    s->recs[s->n].count = count;
    s->recs[s->n].t_ms = now_ms() - s->t_stmt;
    s->n++;
  }
  if (count >= s->limit) return 0;
  if (s->sleep_ms > 0) {
    struct timespec ts = {0, s->sleep_ms * 1000000L};
    nanosleep(&ts, NULL);
  }
  return 1;
}

static void make_db(void) {
  sqlite3 *db;
  unlink("shop.db");
  unlink("shop.db-journal");
  sqlite3_open("shop.db", &db);
  exec_or_die(db,
              "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
              " amount INTEGER);"
              "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
              " WHERE i < 100)"
              "INSERT INTO orders(customer, amount)"
              " SELECT 'customer-' || i, i * 10 FROM n;");
  sqlite3_close(db);
}

static void run_holder(const char *h_lock, int cmd_fd, int rep_fd) {
  sqlite3 *db;
  char c;
  double t0;
  sqlite3_open("shop.db", &db);
  sqlite3_busy_timeout(db, 5000);
  if (read(cmd_fd, &c, 1) != 1) _exit(1);
  if (strcmp(h_lock, "reserved") == 0) {
    exec_or_die(db, "BEGIN IMMEDIATE;"
                    "UPDATE orders SET amount = amount + 1 WHERE id = 1");
  } else {
    exec_or_die(db, "BEGIN EXCLUSIVE");
  }
  if (write(rep_fd, "L", 1) != 1) _exit(1);
  if (read(cmd_fd, &t0, sizeof t0) != sizeof t0) _exit(1);
  sleep_until_ms(t0 + T_REL_MS);
  exec_or_die(db, "COMMIT");
  double t_commit = now_ms() - t0;
  if (write(rep_fd, &t_commit, sizeof t_commit) != sizeof t_commit) _exit(1);
  sqlite3_close(db);
  _exit(0);
}

static void print_calls(void) {
  for (int i = 0; i < st.n; i++) {
    if (st.n > 14 && i == 6) {
      printf("    ... %d calls in total ...\n", st.n);
      i = st.n - 2;
    }
    double gap = i > 0 ? st.recs[i].t_ms - st.recs[i - 1].t_ms : 0.0;
    printf("    call %2d: count=%d  t=%8.3f ms  gap=%7.3f ms\n", i + 1,
           st.recs[i].count, st.recs[i].t_ms, gap);
  }
}

static int run_stmt(sqlite3 *db, const char *sql, int limit, double t0,
                    int no) {
  sqlite3_stmt *stmt = NULL;
  st.limit = limit;
  st.n = 0;
  st.t_stmt = now_ms();
  printf("W stmt %d at t0+%.3f ms, handler returns 0 at count %d\n", no,
         st.t_stmt - t0, limit);
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  int n_prep = st.n;
  if (rc == SQLITE_OK) rc = sqlite3_step(stmt);
  double t_end = now_ms() - st.t_stmt;
  print_calls();
  if (n_prep > 0 || stmt == NULL)
    printf("    (%d of these calls came from sqlite3_prepare_v2)\n", n_prep);
  printf("    %s -> %s after %.3f ms\n",
         stmt == NULL ? "sqlite3_prepare_v2" : "sqlite3_step", rc_name(rc),
         t_end);
  sqlite3_finalize(stmt);
  return rc;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: %s select|immediate|coldselect|coldmix"
                    " exclusive|reserved sleep_ms\n", argv[0]);
    return 2;
  }
  const char *w_req = argv[1];
  const char *h_lock = argv[2];
  st.sleep_ms = atoi(argv[3]);
  const char *sel = "SELECT count(*), sum(amount) FROM orders";
  const char *sql1 = sel, *sql2 = sel;
  if (strcmp(w_req, "immediate") == 0) sql1 = sql2 = "BEGIN IMMEDIATE";
  if (strcmp(w_req, "coldmix") == 0) sql1 = "BEGIN IMMEDIATE";
  int cold = strncmp(w_req, "cold", 4) == 0;
  make_db();

  int cmd[2], rep[2];
  if (pipe(cmd) != 0 || pipe(rep) != 0) return 1;
  pid_t h = fork();
  if (h == 0) run_holder(h_lock, cmd[0], rep[1]);

  sqlite3 *db;
  sqlite3_open("shop.db", &db);
  exec_or_die(db, "PRAGMA busy_timeout = 1500");
  printf("W: PRAGMA busy_timeout = 1500, reads back %d\n",
         read_int(db, "PRAGMA busy_timeout"));
  sqlite3_busy_handler(db, log_busy, &st);
  printf("W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads %d\n",
         read_int(db, "PRAGMA busy_timeout"));
  if (!cold) {
    printf("W: schema loaded, %d orders\n",
           read_int(db, "SELECT count(*) FROM orders"));
  }

  char c;
  if (write(cmd[1], "L", 1) != 1 || read(rep[0], &c, 1) != 1) return 1;
  printf("H: %s lock held, COMMIT at t0+%.0f ms; handler sleep %d ms\n",
         strcmp(h_lock, "reserved") == 0 ? "RESERVED" : "EXCLUSIVE",
         T_REL_MS, st.sleep_ms);
  printf("W: stmt 1 = %s; stmt 2 = %s\n", sql1, sql2);
  double t0 = now_ms();
  if (write(cmd[1], &t0, sizeof t0) != sizeof t0) return 1;

  run_stmt(db, sql1, 5, t0, 1);
  int rc = run_stmt(db, sql2, MAX_REC - 2, t0, 2);
  if (rc == SQLITE_DONE && sql2[0] == 'B') exec_or_die(db, "COMMIT");

  double t_commit;
  if (read(rep[0], &t_commit, sizeof t_commit) != sizeof t_commit) return 1;
  printf("H: COMMIT returned at t0+%.3f ms\n", t_commit);
  waitpid(h, NULL, 0);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -g -Wall -DHAVE_FDATASYNC=1 busy_custom.c sqlite3.c -lm -o busy_custom
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 4.98, 4.67, 5.42
# -> 22
./busy_custom select exclusive 10
# -> W: PRAGMA busy_timeout = 1500, reads back 1500
# -> W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads 0
# -> W: schema loaded, 100 orders
# -> H: EXCLUSIVE lock held, COMMIT at t0+150 ms; handler sleep 10 ms
# -> W: stmt 1 = SELECT count(*), sum(amount) FROM orders; stmt 2 = SELECT count(*), sum(amount) FROM orders
# -> W stmt 1 at t0+0.009 ms, handler returns 0 at count 5
# ->     call  1: count=0  t=   0.068 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.143 ms  gap= 10.075 ms
# ->     call  3: count=2  t=  20.203 ms  gap= 10.060 ms
# ->     call  4: count=3  t=  30.270 ms  gap= 10.067 ms
# ->     call  5: count=4  t=  40.383 ms  gap= 10.113 ms
# ->     call  6: count=5  t=  50.460 ms  gap= 10.078 ms
# ->     sqlite3_step -> SQLITE_BUSY after 50.467 ms
# -> W stmt 2 at t0+50.499 ms, handler returns 0 at count 1048574
# ->     call  1: count=0  t=   0.060 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.148 ms  gap= 10.088 ms
# ->     call  3: count=2  t=  20.259 ms  gap= 10.111 ms
# ->     call  4: count=3  t=  30.334 ms  gap= 10.075 ms
# ->     call  5: count=4  t=  40.406 ms  gap= 10.073 ms
# ->     call  6: count=5  t=  50.466 ms  gap= 10.060 ms
# ->     call  7: count=6  t=  60.537 ms  gap= 10.071 ms
# ->     call  8: count=7  t=  70.602 ms  gap= 10.065 ms
# ->     call  9: count=8  t=  80.667 ms  gap= 10.065 ms
# ->     call 10: count=9  t=  90.742 ms  gap= 10.075 ms
# ->     sqlite3_step -> SQLITE_ROW after 100.863 ms
# -> H: COMMIT returned at t0+150.107 ms
./busy_custom immediate exclusive 10
# -> W: PRAGMA busy_timeout = 1500, reads back 1500
# -> W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads 0
# -> W: schema loaded, 100 orders
# -> H: EXCLUSIVE lock held, COMMIT at t0+150 ms; handler sleep 10 ms
# -> W: stmt 1 = BEGIN IMMEDIATE; stmt 2 = BEGIN IMMEDIATE
# -> W stmt 1 at t0+0.005 ms, handler returns 0 at count 5
# ->     call  1: count=0  t=   0.006 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.067 ms  gap= 10.062 ms
# ->     call  3: count=2  t=  20.124 ms  gap= 10.056 ms
# ->     call  4: count=3  t=  30.185 ms  gap= 10.062 ms
# ->     call  5: count=4  t=  40.242 ms  gap= 10.056 ms
# ->     call  6: count=5  t=  50.299 ms  gap= 10.057 ms
# ->     sqlite3_step -> SQLITE_BUSY after 50.303 ms
# -> W stmt 2 at t0+50.327 ms, handler returns 0 at count 1048574
# ->     call  1: count=0  t=   0.013 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.073 ms  gap= 10.060 ms
# ->     call  3: count=2  t=  20.133 ms  gap= 10.060 ms
# ->     call  4: count=3  t=  30.189 ms  gap= 10.056 ms
# ->     call  5: count=4  t=  40.245 ms  gap= 10.056 ms
# ->     call  6: count=5  t=  50.314 ms  gap= 10.070 ms
# ->     call  7: count=6  t=  60.383 ms  gap= 10.068 ms
# ->     call  8: count=7  t=  70.445 ms  gap= 10.062 ms
# ->     call  9: count=8  t=  80.513 ms  gap= 10.068 ms
# ->     call 10: count=9  t=  90.586 ms  gap= 10.073 ms
# ->     sqlite3_step -> SQLITE_DONE after 100.678 ms
# -> H: COMMIT returned at t0+150.109 ms
./busy_custom immediate reserved 10
# -> W: PRAGMA busy_timeout = 1500, reads back 1500
# -> W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads 0
# -> W: schema loaded, 100 orders
# -> H: RESERVED lock held, COMMIT at t0+150 ms; handler sleep 10 ms
# -> W: stmt 1 = BEGIN IMMEDIATE; stmt 2 = BEGIN IMMEDIATE
# -> W stmt 1 at t0+0.012 ms, handler returns 0 at count 5
# ->     call  1: count=0  t=   0.045 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.138 ms  gap= 10.094 ms
# ->     call  3: count=2  t=  20.260 ms  gap= 10.122 ms
# ->     call  4: count=3  t=  30.397 ms  gap= 10.137 ms
# ->     call  5: count=4  t=  40.504 ms  gap= 10.107 ms
# ->     call  6: count=5  t=  50.686 ms  gap= 10.183 ms
# ->     sqlite3_step -> SQLITE_BUSY after 50.689 ms
# -> W stmt 2 at t0+50.721 ms, handler returns 0 at count 1048574
# ->     call  1: count=0  t=   0.027 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.146 ms  gap= 10.120 ms
# ->     call  3: count=2  t=  20.300 ms  gap= 10.154 ms
# ->     call  4: count=3  t=  30.412 ms  gap= 10.112 ms
# ->     call  5: count=4  t=  40.529 ms  gap= 10.117 ms
# ->     call  6: count=5  t=  50.654 ms  gap= 10.125 ms
# ->     call  7: count=6  t=  60.756 ms  gap= 10.102 ms
# ->     call  8: count=7  t=  70.892 ms  gap= 10.136 ms
# ->     call  9: count=8  t=  80.999 ms  gap= 10.108 ms
# ->     call 10: count=9  t=  91.124 ms  gap= 10.125 ms
# ->     call 11: count=10  t= 101.211 ms  gap= 10.086 ms
# ->     sqlite3_step -> SQLITE_DONE after 111.318 ms
# -> H: COMMIT returned at t0+155.420 ms
./busy_custom select exclusive 0
# -> W: PRAGMA busy_timeout = 1500, reads back 1500
# -> W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads 0
# -> W: schema loaded, 100 orders
# -> H: EXCLUSIVE lock held, COMMIT at t0+150 ms; handler sleep 0 ms
# -> W: stmt 1 = SELECT count(*), sum(amount) FROM orders; stmt 2 = SELECT count(*), sum(amount) FROM orders
# -> W stmt 1 at t0+0.012 ms, handler returns 0 at count 5
# ->     call  1: count=0  t=   0.033 ms  gap=  0.000 ms
# ->     call  2: count=1  t=   0.033 ms  gap=  0.001 ms
# ->     call  3: count=2  t=   0.034 ms  gap=  0.001 ms
# ->     call  4: count=3  t=   0.035 ms  gap=  0.001 ms
# ->     call  5: count=4  t=   0.035 ms  gap=  0.001 ms
# ->     call  6: count=5  t=   0.036 ms  gap=  0.001 ms
# ->     sqlite3_step -> SQLITE_BUSY after 0.037 ms
# -> W stmt 2 at t0+0.058 ms, handler returns 0 at count 1048574
# ->     call  1: count=0  t=   0.021 ms  gap=  0.000 ms
# ->     call  2: count=1  t=   0.022 ms  gap=  0.001 ms
# ->     call  3: count=2  t=   0.022 ms  gap=  0.001 ms
# ->     call  4: count=3  t=   0.023 ms  gap=  0.001 ms
# ->     call  5: count=4  t=   0.024 ms  gap=  0.001 ms
# ->     call  6: count=5  t=   0.024 ms  gap=  0.001 ms
# ->     ... 477728 calls in total ...
# ->     call 477727: count=477726  t= 150.035 ms  gap=  0.000 ms
# ->     call 477728: count=477727  t= 150.035 ms  gap=  0.000 ms
# ->     sqlite3_step -> SQLITE_ROW after 150.084 ms
# -> H: COMMIT returned at t0+150.117 ms
./busy_custom coldmix exclusive 10
# -> W: PRAGMA busy_timeout = 1500, reads back 1500
# -> W: after sqlite3_busy_handler(), PRAGMA busy_timeout reads 0
# -> H: EXCLUSIVE lock held, COMMIT at t0+150 ms; handler sleep 10 ms
# -> W: stmt 1 = BEGIN IMMEDIATE; stmt 2 = SELECT count(*), sum(amount) FROM orders
# -> W stmt 1 at t0+0.005 ms, handler returns 0 at count 5
# ->     call  1: count=0  t=   0.006 ms  gap=  0.000 ms
# ->     call  2: count=1  t=  10.071 ms  gap= 10.065 ms
# ->     call  3: count=2  t=  20.136 ms  gap= 10.065 ms
# ->     call  4: count=3  t=  30.202 ms  gap= 10.066 ms
# ->     call  5: count=4  t=  40.268 ms  gap= 10.066 ms
# ->     call  6: count=5  t=  50.333 ms  gap= 10.065 ms
# ->     sqlite3_step -> SQLITE_BUSY after 50.337 ms
# -> W stmt 2 at t0+50.357 ms, handler returns 0 at count 1048574
# ->     (0 of these calls came from sqlite3_prepare_v2)
# ->     sqlite3_prepare_v2 -> SQLITE_BUSY after 0.032 ms
# -> H: COMMIT returned at t0+150.102 ms
for i in 1 2 3 4 5; do for m in select immediate; do ./busy_custom $m exclusive 10; done; ./busy_custom immediate reserved 10; done > x5.txt
grep -o 'call *[0-9]*: count=[0-9]*' x5.txt | awk -F'[ :=]+' '{ if ($2 - 1 != $4) bad++ } END { print NR " calls, " bad + 0 " with count != call number - 1" }'
# -> 245 calls, 0 with count != call number - 1
grep -o 'sqlite3_step -> [A-Z_]*' x5.txt | sort | uniq -c
# ->      15 sqlite3_step -> SQLITE_BUSY
# ->      10 sqlite3_step -> SQLITE_DONE
# ->       5 sqlite3_step -> SQLITE_ROW
grep -o 'gap= *[0-9.]*' x5.txt | LC_ALL=C awk -F'= *' '$2 > 0 { print $2 }' | sort -n | LC_ALL=C awk '{ a[NR] = $1 } END { m = NR % 2 ? a[(NR + 1) / 2] : (a[NR / 2] + a[NR / 2 + 1]) / 2; printf "%d gaps: median %.3f ms, min-max %.3f-%.3f ms\n", NR, m, a[1], a[NR] }'
# -> 215 gaps: median 10.074 ms, min-max 10.014-10.218 ms
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 4.98, 4.67, 5.42
# -> 22
LC_ALL=C uptime | sed "s/.*load/load/"
# -> load average: 3.19, 2.78, 2.79
for i in 1 2 3 4 5; do ./busy_custom select exclusive 0; done > x0.txt
grep -E 'calls in total|SQLITE_ROW after' x0.txt | awk '/calls in total/ { n = $2 } /SQLITE_ROW/ { printf "%d calls in %s ms, %.0f ns per call\n", n, $5, $5 * 1e6 / n }' > x0.sum; cat x0.sum
# -> 621735 calls in 150.119 ms, 241 ns per call
# -> 634060 calls in 150.097 ms, 237 ns per call
# -> 608045 calls in 150.093 ms, 247 ns per call
# -> 613971 calls in 150.115 ms, 244 ns per call
# -> 617281 calls in 150.091 ms, 243 ns per call
sort -n -k1,1 x0.sum | awk '{ a[NR] = $1 } END { printf "calls: median %d, min-max %d-%d (%d runs)\n", a[(NR + 1) / 2], a[1], a[NR], NR }'
# -> calls: median 617281, min-max 608045-634060 (5 runs)
sort -n -k6,6 x0.sum | awk '{ a[NR] = $6 } END { printf "ns per call: median %d, min-max %d-%d\n", a[(NR + 1) / 2], a[1], a[NR] }'
# -> ns per call: median 243, min-max 237-247
LC_ALL=C uptime | sed "s/.*load/load/"
# -> load average: 3.19, 2.78, 2.79
```

</details>

Output khớp từng quy tắc ở trên:

- **`count` bắt đầu từ 0 và tăng 1.** Câu 1 có `count=0` tới `count=5`, câu 2 lại bắt đầu từ `count=0`. Trên 15 lần chạy, lệnh kiểm in `245 calls, 0 with count != call number - 1`.
- **Trả 0 là dừng.** Câu 1 trả `SQLITE_BUSY` sau 50.467, 50.303 và 50.689 ms ở ba cấu hình đầu. Đó là 5 lần ngủ 10 ms, vì lần `count=5` trả 0 mà không ngủ. Không có lần gọi thứ bảy. Trên 15 lần chạy có đúng 15 dòng `SQLITE_BUSY`, tức mọi câu 1.
- **W lấy được lock ở lần thử đầu tiên sau khi H commit.** Ở `select exclusive 10`, câu 2 bắt đầu ở `t0+50.499 ms`. Lần gọi thứ 10 ở 90.742 ms sau đó, tức $50.499 + 90.742 = 141.241$ ms sau `t0`, lúc H chưa commit. Lần thử sau giấc ngủ đó thành công ở $50.499 + 100.863 = 151.362$ ms, ngay sau mốc `COMMIT returned at t0+150.107 ms` của H.
- **Mỗi connection chỉ có một busy handler.** Pragma đọc ra 1500 ngay sau khi đặt, nhưng đọc ra 0 sau `sqlite3_busy_handler()`. Hàm này ghi đè handler cũ và đặt `busyTimeout` về 0 ([`main.c` dòng 1807-1810](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1807-L1810)).
- **Handler không ngủ thì W quay CPU.** Với `select exclusive 0`, câu 2 gọi handler liên tục tới khi H commit, 477728 lần trong 150 ms ở lần chạy trên. Năm lần chạy ở cuối Output cho trung vị 617281 lần (min-max 608045-634060), tức 243 ns mỗi vòng (min-max 237-247 ns). Số lần gọi tuỳ tốc độ CPU và tải máy, nên chỉ nên nhớ bậc độ lớn: hàng trăm nghìn lần trong 150 ms. SQLite không tự ngủ giữa hai lần thử, nên nhịp chờ hoàn toàn do handler.
- **Prepare ngay sau một `SQLITE_BUSY` không được chờ.** Ở `coldmix`, câu 1 hết lượt và để lại `nBusy = -1`. Câu 2 là `SELECT`, nên `sqlite3_prepare_v2()` phải lấy SHARED để đọc schema. Lần đó trả `SQLITE_BUSY` sau 0.032 ms, với 0 lần gọi handler, vì `nBusy` chỉ về 0 ở cuối prepare. Lab chỉ chạy ca này với handler tự viết. Theo source, busy timeout cũng bị như vậy: `sqlite3InvokeBusyHandler()` trả 0 ngay khi `nBusy` âm, với mọi handler ([`main.c` dòng 1782-1792](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1782-L1792)).

`strace` của W cho thấy mỗi lần gọi handler ứng với đúng một lời gọi `fcntl()` bị từ chối. Lệnh đầu in 14 dòng từ lần từ chối đầu tiên của câu 1. Lệnh thứ hai đếm syscall khi handler ngủ 0 ms. Lệnh thứ ba in một vòng thử của `BEGIN IMMEDIATE` khi H giữ RESERVED, với `l_pid` của H thay bằng `(H)`.

<details>
<summary>Output</summary>

```bash
strace -o sel10.strace -T -e trace=fcntl,clock_nanosleep ./busy_custom select exclusive 10 > /dev/null
n=$(grep -m1 -n EAGAIN sel10.strace | cut -d: -f1); sed -n "${n},$((n+13))p" sel10.strace
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000008>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010087>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000010>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010078>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000012>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010088>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000017>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010091>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000014>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010089>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000011>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000009>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010071>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000008>
strace -o sel0.strace -e trace=fcntl,clock_nanosleep ./busy_custom select exclusive 0 > sel0.out
grep -c clock_nanosleep sel0.strace; grep -c EAGAIN sel0.strace; grep "calls in total" sel0.out
# -> 0
# -> 4816
# ->     ... 4810 calls in total ...
strace -o res10.strace -T -e trace=fcntl,clock_nanosleep ./busy_custom immediate reserved 10 > /dev/null
n=$(grep -m1 -n EAGAIN res10.strace | cut -d: -f1); sed -n "$((n-4)),$((n+2))p" res10.strace | sed "s/l_pid=[0-9]*/l_pid=(H)/"
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0 <0.000010>
# -> fcntl(7, F_SETLK, {l_type=F_RDLCK, l_whence=SEEK_SET, l_start=1073741826, l_len=510}) = 0 <0.000007>
# -> fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=1073741824, l_len=1}) = 0 <0.000007>
# -> fcntl(7, F_GETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1, l_pid=(H)}) = 0 <0.000010>
# -> fcntl(7, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=1073741825, l_len=1}) = -1 EAGAIN (Resource temporarily unavailable) <0.000010>
# -> fcntl(7, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0 <0.000010>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010086>
```

</details>

- **Khi H giữ EXCLUSIVE, mỗi lần thử là một `RD P`.** Read lock trên P bị từ chối với `EAGAIN`, vì H giữ write lock trên P. Dòng `clock_nanosleep` theo sau là `nanosleep()` 10 ms của handler. Hai dòng `fcntl` liền nhau, không có giấc ngủ ở giữa, là lần thử cuối của câu 1 nối với lần thử đầu của câu 2.
- **Handler ngủ 0 ms thì không có giấc ngủ nào.** Trace có `0` dòng `clock_nanosleep` và `4816` dòng `EAGAIN`, bằng $6 + 4810$ lần gọi của hai câu. `strace` làm mỗi syscall chậm đi, nên số vòng giảm từ 477728 xuống 4810.
- **Khi H giữ RESERVED, mỗi vòng bắt đầu lại từ UNLOCKED.** Ba lời gọi đầu là bộ ba lấy SHARED (mục 3.2). `F_GETLK` trên R là bước kiểm hot journal, vì file journal của H đang tồn tại (mục 5.2). Kernel báo H giữ R, nên journal không hot. Sau đó `WR R` bị từ chối, và `UN` cả file đưa W về UNLOCKED trước khi handler ngủ.

Dưới `gdb`, breakpoint ở `sqlite3InvokeBusyHandler()` in `nBusy` lúc vào hàm và vòng nào đang gọi: `pager_wait_on_lock()` hay vòng của `btreeBeginTrans()`. Lệnh cuối in 5 frame của lần gọi có `nBusy` bằng -1.

<details>
<summary>Output</summary>

```bash
cat > hits.gdb <<'EOF'
set print frame-arguments none
break sqlite3InvokeBusyHandler
commands
silent
if $_any_caller_matches("^pager_wait_on_lock$", 4)
printf "sqlite3InvokeBusyHandler nBusy=%2d  via pager_wait_on_lock\n", p->nBusy
else
printf "sqlite3InvokeBusyHandler nBusy=%2d  via btreeBeginTrans loop\n", p->nBusy
end
continue
end
EOF
for m in "select exclusive" "immediate reserved"; do echo "== $m"; gdb -batch -x hits.gdb -ex "run $m 10 > w.out" ./busy_custom 2>&1 | grep "^sqlite3Invoke"; grep -c "call " w.out; done
# -> == select exclusive
# -> sqlite3InvokeBusyHandler nBusy= 0  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 1  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 2  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 3  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 4  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 5  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy=-1  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 0  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 1  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 2  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 3  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 4  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 5  via pager_wait_on_lock
# -> sqlite3InvokeBusyHandler nBusy= 6  via pager_wait_on_lock
# -> 13
# -> == immediate reserved
# -> sqlite3InvokeBusyHandler nBusy= 0  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 1  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 2  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 3  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 4  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 5  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 0  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 1  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 2  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 3  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 4  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 5  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 6  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 7  via btreeBeginTrans loop
# -> sqlite3InvokeBusyHandler nBusy= 8  via pager_wait_on_lock
# -> 15
gdb -batch -ex "set print frame-arguments none" -ex "set print address off" -ex "break sqlite3InvokeBusyHandler if p->nBusy == -1" -ex "run select exclusive 10 > w.out" -ex "bt 5" ./busy_custom 2>&1 | grep "^#" | sed "s/ at sqlite3.c:[0-9]*//"
# -> #0  sqlite3InvokeBusyHandler (p=...)
# -> #1  btreeInvokeBusyHandler (pArg=...)
# -> #2  btreeBeginTrans (p=..., wrflag=..., pSchemaVersion=...)
# -> #3  sqlite3VdbeExec (p=...)
# -> #4  sqlite3Step (p=...)
```

</details>

- **H giữ EXCLUSIVE: hai vòng lồng nhau.** Ở câu 1, `nBusy` từ 0 tới 5 đều đi qua `pager_wait_on_lock()`, vì W kẹt ở bước UNLOCKED → SHARED. Handler trả 0 ở lần thứ sáu, và vòng của pager trả `SQLITE_BUSY` lên `btreeBeginTrans()`. Vòng ngoài hỏi thêm một lần, thấy `nBusy=-1` và trả 0 mà không gọi handler. Backtrace của lần hỏi đó đi qua `btreeBeginTrans`. Đó là lý do có giá trị -1: handler đã trả 0 thì vòng ngoài không được hỏi lại nó.
- **H giữ RESERVED: chỉ vòng ngoài.** W lấy được SHARED, còn RESERVED hỏng ở `pagerLockDb()` mà không lặp. Mọi lần gọi đều qua vòng của `btreeBeginTrans()`.
- **Một câu có thể đi qua cả hai vòng.** Lần gọi cuối của câu 2, `nBusy= 8`, đi qua `pager_wait_on_lock()`, tức W bị từ chối ngay ở bước lấy SHARED. Khi H chỉ giữ RESERVED, bước này chỉ hỏng nếu H đã lấy P để `COMMIT` (mục 3.2). Lab không in lock của H lúc đó, nên điều này suy ra từ cách lấy SHARED, không phải số đo. `nBusy` dùng chung cho hai vòng, nên vẫn tăng liên tục, 7 rồi 8.

Ở `select exclusive`, `gdb` thấy 7 lần vào hàm trong câu 1, nhưng handler chỉ chạy 6 lần. Câu 2 có 7 lần gọi, từ `nBusy= 0` tới `nBusy= 6`. Tổng $6 + 7 = 13$ khớp số dòng `call` mà `grep -c` in ra.

### 6.3. Busy handler của sqlite3_busy_timeout()

`sqlite3_busy_timeout(db, ms)` cài busy handler có sẵn của SQLite. *"The handler will sleep multiple times until at least "ms" milliseconds of sleeping have accumulated. After at least "ms" milliseconds of sleeping, the handler returns 0 which causes sqlite3_step() to return SQLITE_BUSY."* ([c3ref/busy_timeout](https://www.sqlite.org/c3ref/busy_timeout.html)). `PRAGMA busy_timeout = N` gọi thẳng hàm này ([`pragma.c` dòng 2651-2658](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L2651-L2658)). Giá trị từ 0 trở xuống gỡ handler ([`main.c` dòng 1860-1869](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1860-L1869)).

Handler đó là `sqliteDefaultBusyCallback()`. Nó tính độ dài mỗi lần ngủ từ `count` bằng hai mảng hằng ([`main.c` dòng 1737-1759](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1737-L1759)):

```c
  static const u8 delays[] =
     { 1, 2, 5, 10, 15, 20, 25, 25,  25,  50,  50, 100 };
  static const u8 totals[] =
     { 0, 1, 3,  8, 18, 33, 53, 78, 103, 128, 178, 228 };
  ...
  if( count < NDELAY ){
    delay = delays[count];
    prior = totals[count];
  }else{
    delay = delays[NDELAY-1];
    prior = totals[NDELAY-1] + delay*(count-(NDELAY-1));
  }
  if( prior + delay > tmout ){
    delay = tmout - prior;
    if( delay<=0 ) return 0;
  }
  sqlite3OsSleep(db->pVfs, delay*1000);
  return 1;
```

`delay` là số mili giây sẽ ngủ lần này, `prior` là tổng các lần ngủ trước, `tmout` là timeout. `totals[i]` là tổng của `delays[0]` tới `delays[i-1]`, và chương trình dưới kiểm điều đó. Từ `count` bằng 11 trở đi, mỗi lần ngủ 100 ms. Lần ngủ cuối bị cắt để tổng bằng đúng `tmout`, và lần gọi sau đó trả 0. Handler không đọc đồng hồ, nó chỉ cộng các lần ngủ đã xin. Nhánh này được biên dịch khi `SQLITE_OS_WIN || !defined(HAVE_NANOSLEEP) || HAVE_NANOSLEEP` đúng ([`main.c` dòng 1734](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1734)). Biên dịch `sqlite3.c` không define gì thì `HAVE_NANOSLEEP` chưa có, nên điều kiện đúng.

Chương trình mô phỏng dưới đây chép hai mảng và các nhánh của hàm sang Python. Nó in thời điểm các lần thử lại, tức tổng cộng dồn của các lần ngủ. Với mỗi thời điểm H unlock (`t_rel`), nó tìm lần thử lại đầu tiên từ lúc đó trở đi. Đó là thời điểm W lấy được lock theo source. Nó cũng tính số lần ngủ khi lock không bao giờ được trả.

<details>
<summary>Code</summary>

```bash
# schedule.py: the sleeps sqliteDefaultBusyCallback (main.c, SQLite 3.53.4)
# requests, the retry times they give, and when the handler gives up.
cat > schedule.py <<'EOF'
# Run: python3 schedule.py
delays = [1, 2, 5, 10, 15, 20, 25, 25, 25, 50, 50, 100]
totals = [0, 1, 3, 8, 18, 33, 53, 78, 103, 128, 178, 228]


def sleep_for(count, tmout):
    # same branches as the nanosleep case of sqliteDefaultBusyCallback
    if count < len(delays):
        delay, prior = delays[count], totals[count]
    else:
        delay = delays[-1]
        prior = totals[-1] + delay * (count - (len(delays) - 1))
    if prior + delay > tmout:
        delay = tmout - prior
        if delay <= 0:
            return 0
    return delay


def sleep_for_whole_seconds(count, tmout):
    # the HAVE_NANOSLEEP=0 case: 1000 ms per call
    return 0 if (count + 1) * 1000 > tmout else 1000


def schedule(tmout, fn=sleep_for):
    sleeps, count = [], 0
    while (d := fn(count, tmout)) > 0:
        sleeps.append(d)
        count += 1
    return sleeps


def retry_times(sleeps):
    t, out = 0, []
    for d in sleeps:
        t += d
        out.append(t)
    return out


def first_retry_after(t_rel, sleeps):
    for i, t in enumerate(retry_times(sleeps)):
        if t >= t_rel:
            return t, i + 1
    return None, len(sleeps)


print("totals == prefix sums of delays:",
      totals == [sum(delays[:i]) for i in range(len(delays))])
s2000 = schedule(2000)
print("tmout 2000: retry times (ms):", retry_times(s2000)[:16], "...")
print("t_rel_ms  predicted_t_acq_ms  sleeps")
for t_rel in [0.5, 2, 5, 10, 20, 40, 60, 90, 110, 150, 200, 250, 300, 400]:
    t, n = first_retry_after(t_rel, s2000)
    print(f"{t_rel:8g}  {t:18d}  {n:6d}")
for tmout in (500, 1500, 2000):
    s = schedule(tmout)
    print(f"expiry tmout {tmout}: {len(s)} sleeps, sum {sum(s)} ms,"
          f" handler calls {len(s) + 1}, last sleeps {s[-3:]}")
s = schedule(3000, sleep_for_whole_seconds)
print(f"HAVE_NANOSLEEP=0, tmout 3000: sleeps {s};"
      f" t_rel 100 -> t_acq {first_retry_after(100, s)[0]} ms")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
python3 schedule.py
# -> totals == prefix sums of delays: True
# -> tmout 2000: retry times (ms): [1, 3, 8, 18, 33, 53, 78, 103, 128, 178, 228, 328, 428, 528, 628, 728] ...
# -> t_rel_ms  predicted_t_acq_ms  sleeps
# ->      0.5                   1       1
# ->        2                   3       2
# ->        5                   8       3
# ->       10                  18       4
# ->       20                  33       5
# ->       40                  53       6
# ->       60                  78       7
# ->       90                 103       8
# ->      110                 128       9
# ->      150                 178      10
# ->      200                 228      11
# ->      250                 328      12
# ->      300                 328      12
# ->      400                 428      13
# -> expiry tmout 500: 14 sleeps, sum 500 ms, handler calls 15, last sleeps [100, 100, 72]
# -> expiry tmout 1500: 24 sleeps, sum 1500 ms, handler calls 25, last sleeps [100, 100, 72]
# -> expiry tmout 2000: 29 sleeps, sum 2000 ms, handler calls 30, last sleeps [100, 100, 72]
# -> HAVE_NANOSLEEP=0, tmout 3000: sleeps [1000, 1000, 1000]; t_rel 100 -> t_acq 1000 ms
```

</details>

Chương trình tiếp theo đo các con số đó. H giữ `BEGIN EXCLUSIVE` và `COMMIT` ở `t0 + t_rel`, hay không bao giờ (`-1`). W đặt timeout bằng `sqlite3_busy_timeout()` (`api`) hay `PRAGMA busy_timeout` (`pragma`), chạy `BEGIN IMMEDIATE` ở `t0`, và đo `t_acq`, lúc `sqlite3_step()` trả về. Một VFS shim bọc `xSleep` để ghi mọi lần ngủ mà SQLite xin. Mỗi `t_rel` nằm giữa hai lần thử lại liên tiếp theo lịch, không trùng lần thử nào. Mỗi giá trị chạy 7 lần, và chương trình in trung vị cùng min-max.

<details>
<summary>Code</summary>

```c
// busy_timeout.c: when does the default busy handler retry?
// H (child process) holds BEGIN EXCLUSIVE on shop.db and COMMITs t_rel ms
// after the common start t0 (t_rel = -1: never, H waits until W gives up).
// W (parent process) sets the timeout with sqlite3_busy_timeout() ("api") or
// PRAGMA busy_timeout ("pragma"), then runs BEGIN IMMEDIATE at t0 and
// measures t_acq, the time sqlite3_step() returns. A VFS shim around xSleep
// records every sleep SQLite requests. Each t_rel runs `runs` times; the
// program prints the number of runs, median and min-max.
//   argv: api|pragma timeout_ms runs t_rel_ms...
// Build and run:
//   gcc -O2 -Wall -DHAVE_FDATASYNC=1 busy_timeout.c sqlite3.c -lm -o busy_timeout
//   ./busy_timeout api 2000 7 0.5 2 5 10 20 40 60 90 110 150 200 250 300 400
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include "sqlite3.h"

#define MAX_RUNS 64
#define MAX_SLEEPS 256

enum { CMD_LOCK = 1, CMD_GO, CMD_RELEASE, CMD_QUIT };

struct cmd {
  int op;
  double t0;
  double t_rel;
};

static sqlite3_vfs shim;
static sqlite3_vfs *base;
static int n_sleep;
static int sleep_us[MAX_SLEEPS];

static int shim_sleep(sqlite3_vfs *vfs, int us) {
  if (n_sleep < MAX_SLEEPS) sleep_us[n_sleep] = us;
  n_sleep++;
  return base->xSleep(base, us);
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void sleep_until_ms(double t) {
  struct timespec ts;
  ts.tv_sec = (time_t)(t / 1e3);
  ts.tv_nsec = (long)((t - ts.tv_sec * 1e3) * 1e6);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) != 0) {
  }
}

static void exec_or_die(sqlite3 *db, const char *sql) {
  char *err = NULL;
  if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
    fprintf(stderr, "%s: %s\n", sql, err);
    exit(1);
  }
}

static int read_int(sqlite3 *db, const char *sql) {
  sqlite3_stmt *stmt;
  int v = -1;
  sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  if (sqlite3_step(stmt) == SQLITE_ROW) v = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  return v;
}

static int cmp_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// median of n values (mean of the two middle ones when n is even)
static void stats(const double *v, int n, double *med, double *lo,
                  double *hi) {
  double s[MAX_RUNS];
  memcpy(s, v, n * sizeof *v);
  qsort(s, n, sizeof *s, cmp_double);
  *med = n % 2 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
  *lo = s[0];
  *hi = s[n - 1];
}

static void make_db(void) {
  sqlite3 *db;
  unlink("shop.db");
  unlink("shop.db-journal");
  sqlite3_open("shop.db", &db);
  exec_or_die(db,
              "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
              " amount INTEGER);"
              "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
              " WHERE i < 100)"
              "INSERT INTO orders(customer, amount)"
              " SELECT 'customer-' || i, i * 10 FROM n;");
  sqlite3_close(db);
}

static void run_holder(int cmd_fd, int rep_fd) {
  sqlite3 *db;
  struct cmd c;
  sqlite3_open("shop.db", &db);
  while (read(cmd_fd, &c, sizeof c) == sizeof c) {
    if (c.op == CMD_LOCK) {
      exec_or_die(db, "BEGIN EXCLUSIVE");
      if (write(rep_fd, "L", 1) != 1) break;
    } else if (c.op == CMD_GO || c.op == CMD_RELEASE) {
      if (c.op == CMD_GO && c.t_rel < 0) continue;
      if (c.op == CMD_GO) sleep_until_ms(c.t0 + c.t_rel);
      exec_or_die(db, "COMMIT");
      double t_commit = now_ms() - c.t0;
      if (write(rep_fd, &t_commit, sizeof t_commit) != sizeof t_commit) break;
    } else {
      break;
    }
  }
  sqlite3_close(db);
  _exit(0);
}

int main(int argc, char **argv) {
  if (argc < 5) {
    fprintf(stderr, "usage: %s api|pragma timeout_ms runs t_rel_ms...\n",
            argv[0]);
    return 2;
  }
  int use_pragma = strcmp(argv[1], "pragma") == 0;
  int tmout = atoi(argv[2]);
  int runs = atoi(argv[3]);
  if (runs < 1 || runs > MAX_RUNS) return 2;

  base = sqlite3_vfs_find(NULL);
  shim = *base;
  shim.zName = "sleep_shim";
  shim.xSleep = shim_sleep;
  sqlite3_vfs_register(&shim, 1);

  make_db();
  int cmd_p[2], rep_p[2];
  if (pipe(cmd_p) != 0 || pipe(rep_p) != 0) return 1;
  pid_t h = fork();
  if (h == 0) run_holder(cmd_p[0], rep_p[1]);

  sqlite3 *db;
  sqlite3_open("shop.db", &db);
  if (use_pragma) {
    char sql[64];
    snprintf(sql, sizeof sql, "PRAGMA busy_timeout = %d", tmout);
    exec_or_die(db, sql);
    printf("W: %s\n", sql);
  } else {
    sqlite3_busy_timeout(db, tmout);
    printf("W: sqlite3_busy_timeout(db, %d)\n", tmout);
  }
  printf("W: PRAGMA busy_timeout reads %d; schema loaded, %d orders\n",
         read_int(db, "PRAGMA busy_timeout"),
         read_int(db, "SELECT count(*) FROM orders"));
  printf("%7s %4s %5s %-14s %-24s %-24s %s\n", "t_rel", "runs", "busy",
         "n_sleep", "t_acq ms", "t_acq - t_rel ms", "H COMMIT done ms");

  for (int a = 4; a < argc; a++) {
    double t_rel = atof(argv[a]);
    double acq[MAX_RUNS], wait[MAX_RUNS], nsl[MAX_RUNS], hc[MAX_RUNS];
    int n_busy = 0;
    int first_sleeps[MAX_SLEEPS];
    int first_n = 0;
    for (int r = 0; r < runs; r++) {
      struct cmd c = {CMD_LOCK, 0, t_rel};
      char ack;
      if (write(cmd_p[1], &c, sizeof c) != sizeof c) return 1;
      if (read(rep_p[0], &ack, 1) != 1) return 1;
      sqlite3_stmt *stmt;
      sqlite3_prepare_v2(db, "BEGIN IMMEDIATE", -1, &stmt, NULL);
      n_sleep = 0;
      c.op = CMD_GO;
      c.t0 = now_ms();
      if (write(cmd_p[1], &c, sizeof c) != sizeof c) return 1;
      int rc = sqlite3_step(stmt);
      double t_end = now_ms() - c.t0;
      sqlite3_finalize(stmt);
      if (rc == SQLITE_DONE) {
        exec_or_die(db, "COMMIT");
      } else if (rc == SQLITE_BUSY) {
        n_busy++;
        c.op = CMD_RELEASE;
        if (t_rel < 0 && write(cmd_p[1], &c, sizeof c) != sizeof c) return 1;
      } else {
        fprintf(stderr, "step: %s\n", sqlite3_errstr(rc));
        return 1;
      }
      if (read(rep_p[0], &hc[r], sizeof hc[r]) != sizeof hc[r]) return 1;
      acq[r] = t_end;
      wait[r] = t_end - t_rel;
      nsl[r] = n_sleep;
      if (r == 0) {
        first_n = n_sleep < MAX_SLEEPS ? n_sleep : MAX_SLEEPS;
        memcpy(first_sleeps, sleep_us, first_n * sizeof(int));
      }
    }
    double m1, l1, h1, m2, l2, h2, m3, l3, h3, m4, l4, h4;
    char b1[32], b2[32], b3[32];
    stats(acq, runs, &m1, &l1, &h1);
    stats(wait, runs, &m2, &l2, &h2);
    stats(nsl, runs, &m3, &l3, &h3);
    stats(hc, runs, &m4, &l4, &h4);
    snprintf(b1, sizeof b1, "%.0f [%.0f-%.0f]", m3, l3, h3);
    snprintf(b2, sizeof b2, "%.2f [%.2f-%.2f]", m1, l1, h1);
    snprintf(b3, sizeof b3, "%.2f [%.2f-%.2f]", m2, l2, h2);
    if (t_rel < 0) {
      printf("%7s %4d %5d %-14s %-24s %-24s %s\n", "never", runs, n_busy,
             b1, b2, "-", "(after W gave up)");
    } else {
      printf("%7.1f %4d %5d %-14s %-24s %-24s %.2f [%.2f-%.2f]\n", t_rel,
             runs, n_busy, b1, b2, b3, m4, l4, h4);
    }
    int sum = 0;
    printf("        run 1 sleeps (ms):");
    for (int i = 0; i < first_n; i++) {
      printf(" %g", first_sleeps[i] / 1000.0);
      sum += first_sleeps[i];
    }
    printf("  sum %g\n", sum / 1000.0);
  }

  struct cmd q = {CMD_QUIT, 0, 0};
  if (write(cmd_p[1], &q, sizeof q) != sizeof q) return 1;
  waitpid(h, NULL, 0);
  sqlite3_close(db);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 busy_timeout.c sqlite3.c -lm -o busy_timeout
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 5.12, 4.73, 5.42
# -> 22
./busy_timeout api 2000 7 0.5 2 5 10 20 40 60 90 110 150 200 250 300 400
# -> W: sqlite3_busy_timeout(db, 2000)
# -> W: PRAGMA busy_timeout reads 2000; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->     0.5    7     0 1 [1-1]        1.09 [1.08-1.11]         0.59 [0.58-0.61]         0.57 [0.56-0.59]
# ->         run 1 sleeps (ms): 1  sum 1
# ->     2.0    7     0 2 [2-2]        3.15 [3.13-3.15]         1.15 [1.13-1.15]         2.07 [2.06-2.08]
# ->         run 1 sleeps (ms): 1 2  sum 3
# ->     5.0    7     0 3 [3-3]        8.20 [8.19-8.24]         3.20 [3.19-3.24]         5.07 [5.03-5.09]
# ->         run 1 sleeps (ms): 1 2 5  sum 8
# ->    10.0    7     0 4 [4-4]        18.31 [18.27-18.41]      8.31 [8.27-8.41]         10.08 [10.07-10.10]
# ->         run 1 sleeps (ms): 1 2 5 10  sum 18
# ->    20.0    7     0 5 [5-5]        33.34 [33.32-33.53]      13.34 [13.32-13.53]      20.08 [20.08-20.14]
# ->         run 1 sleeps (ms): 1 2 5 10 15  sum 33
# ->    40.0    7     0 6 [6-6]        53.47 [53.37-53.56]      13.47 [13.37-13.56]      40.08 [40.08-40.11]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20  sum 53
# ->    60.0    7     0 7 [7-7]        78.54 [78.48-78.69]      18.54 [18.48-18.69]      60.09 [60.08-60.10]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25  sum 78
# ->    90.0    7     0 8 [8-8]        103.65 [103.50-103.90]   13.65 [13.50-13.90]      90.09 [90.09-90.12]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25  sum 103
# ->   110.0    7     0 9 [9-9]        128.87 [128.76-129.07]   18.87 [18.76-19.07]      110.11 [110.10-110.11]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25  sum 128
# ->   150.0    7     0 10 [10-10]     178.86 [178.79-178.97]   28.86 [28.79-28.97]      150.11 [150.09-150.12]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50  sum 178
# ->   200.0    7     0 11 [11-11]     228.75 [228.68-228.85]   28.75 [28.68-28.85]      200.09 [200.08-200.19]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50  sum 228
# ->   250.0    7     0 12 [12-12]     328.86 [328.75-329.17]   78.86 [78.75-79.17]      250.10 [250.09-250.11]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100  sum 328
# ->   300.0    7     0 12 [12-12]     329.06 [328.93-329.12]   29.06 [28.93-29.12]      300.10 [300.08-300.13]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100  sum 328
# ->   400.0    7     0 13 [13-13]     429.09 [429.03-429.38]   29.09 [29.03-29.38]      400.12 [400.10-400.14]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100 100  sum 428
./busy_timeout api 500 5 -1
# -> W: sqlite3_busy_timeout(db, 500)
# -> W: PRAGMA busy_timeout reads 500; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->   never    5     5 14 [14-14]     501.27 [501.22-501.33]   -                        (after W gave up)
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100 100 72  sum 500
./busy_timeout api 2000 5 -1
# -> W: sqlite3_busy_timeout(db, 2000)
# -> W: PRAGMA busy_timeout reads 2000; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->   never    5     5 29 [29-29]     2002.68 [2002.34-2002.81] -                        (after W gave up)
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100 100 100 100 100 100 100 100 100 100 100 100 100 100 100 100 100 72  sum 2000
./busy_timeout pragma 1500 5 150 -1
# -> W: PRAGMA busy_timeout = 1500
# -> W: PRAGMA busy_timeout reads 1500; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->   150.0    5     0 10 [10-10]     178.86 [178.81-178.92]   28.86 [28.81-28.92]      150.11 [150.10-150.18]
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50  sum 178
# ->   never    5     5 24 [24-24]     1502.00 [1501.91-1502.19] -                        (after W gave up)
# ->         run 1 sleeps (ms): 1 2 5 10 15 20 25 25 25 50 50 100 100 100 100 100 100 100 100 100 100 100 100 72  sum 1500
strace -T -e trace=clock_nanosleep -o w250.strace ./busy_timeout api 2000 1 250 > /dev/null; grep "^clock_nanosleep" w250.strace
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=1000000}, NULL) = 0 <0.001077>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=2000000}, NULL) = 0 <0.002080>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=5000000}, NULL) = 0 <0.005082>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=10000000}, NULL) = 0 <0.010101>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=15000000}, NULL) = 0 <0.015097>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=20000000}, NULL) = 0 <0.020196>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=25000000}, NULL) = 0 <0.025097>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=25000000}, NULL) = 0 <0.025084>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=25000000}, NULL) = 0 <0.025166>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=50000000}, NULL) = 0 <0.050239>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=50000000}, NULL) = 0 <0.050214>
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=100000000}, NULL) = 0 <0.100201>
strace -e trace=clock_nanosleep -o w500.strace ./busy_timeout api 500 1 -1 > /dev/null; grep -c "^clock_nanosleep" w500.strace; grep "^clock_nanosleep" w500.strace | tail -3
# -> 14
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=100000000}, NULL) = 0
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=100000000}, NULL) = 0
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=72000000}, NULL) = 0
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 5.15, 4.75, 5.40
# -> 22
```

</details>

Bảng dưới đặt số đo cạnh dự đoán của chương trình mô phỏng, mọi cột tính bằng ms:

<div align="center">

| `t_rel` | Lần thử lại dự đoán | `t_acq`, trung vị (min-max) | `t_acq - t_rel` |
|---:|---:|---:|---:|
| 0.5 | 1 | 1.09 (1.08-1.11) | 0.59 |
| 2 | 3 | 3.15 (3.13-3.15) | 1.15 |
| 5 | 8 | 8.20 (8.19-8.24) | 3.20 |
| 10 | 18 | 18.31 (18.27-18.41) | 8.31 |
| 20 | 33 | 33.34 (33.32-33.53) | 13.34 |
| 40 | 53 | 53.47 (53.37-53.56) | 13.47 |
| 60 | 78 | 78.54 (78.48-78.69) | 18.54 |
| 90 | 103 | 103.65 (103.50-103.90) | 13.65 |
| 110 | 128 | 128.87 (128.76-129.07) | 18.87 |
| 150 | 178 | 178.86 (178.79-178.97) | 28.86 |
| 200 | 228 | 228.75 (228.68-228.85) | 28.75 |
| 250 | 328 | 328.86 (328.75-329.17) | 78.86 |
| 300 | 328 | 329.06 (328.93-329.12) | 29.06 |
| 400 | 428 | 429.09 (429.03-429.38) | 29.09 |

</div>

Phần chênh giữa `t_acq` đo được và lần thử lại dự đoán được tính bằng chương trình dưới đây. Số trong `rows` chép từ hai Output trên, riêng hàng hết hạn 3000 ms lấy từ Output của build `-DHAVE_NANOSLEEP=0` ở cuối mục này.

<details>
<summary>Code</summary>

```bash
# derive.py: compare the measured medians with schedule.py.
cat > derive.py <<'EOF'
# rows: (t_rel ms, n_sleep, median t_acq ms, predicted t_acq ms)
rows = [(0.5, 1, 1.09, 1), (2, 2, 3.15, 3), (5, 3, 8.20, 8),
        (10, 4, 18.31, 18), (20, 5, 33.34, 33), (40, 6, 53.47, 53),
        (60, 7, 78.54, 78), (90, 8, 103.65, 103), (110, 9, 128.87, 128),
        (150, 10, 178.86, 178), (200, 11, 228.75, 228),
        (250, 12, 328.86, 328), (300, 12, 329.06, 328),
        (400, 13, 429.09, 428)]
print("t_rel  predicted  measured  extra_ms  extra_per_sleep_ms")
for t_rel, n, acq, pred in rows:
    print(f"{t_rel:5g}  {pred:9d}  {acq:8.2f}  {acq - pred:8.2f}  {(acq - pred) / n:18.3f}")
# expiry rows: (timeout ms, n_sleep, median elapsed ms)
for tmout, n, el in [(500, 14, 501.27), (1500, 24, 1502.00),
                     (2000, 29, 2002.68), (3000, 3, 3000.52)]:
    print(f"expiry {tmout}: extra {el - tmout:.2f} ms over {n} sleeps,"
          f" {(el - tmout) / n:.3f} ms per sleep")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
python3 derive.py
# -> t_rel  predicted  measured  extra_ms  extra_per_sleep_ms
# ->   0.5          1      1.09      0.09               0.090
# ->     2          3      3.15      0.15               0.075
# ->     5          8      8.20      0.20               0.067
# ->    10         18     18.31      0.31               0.077
# ->    20         33     33.34      0.34               0.068
# ->    40         53     53.47      0.47               0.078
# ->    60         78     78.54      0.54               0.077
# ->    90        103    103.65      0.65               0.081
# ->   110        128    128.87      0.87               0.097
# ->   150        178    178.86      0.86               0.086
# ->   200        228    228.75      0.75               0.068
# ->   250        328    328.86      0.86               0.072
# ->   300        328    329.06      1.06               0.088
# ->   400        428    429.09      1.09               0.084
# -> expiry 500: extra 1.27 ms over 14 sleeps, 0.091 ms per sleep
# -> expiry 1500: extra 2.00 ms over 24 sleeps, 0.083 ms per sleep
# -> expiry 2000: extra 2.68 ms over 29 sleeps, 0.092 ms per sleep
# -> expiry 3000: extra 0.52 ms over 3 sleeps, 0.173 ms per sleep
```

</details>

- **W chỉ lấy được lock ở các mốc của lịch.** Ở mọi hàng, `n_sleep` và tổng các lần ngủ bằng đúng dự đoán. `t_rel` 250 và 300 cùng rơi vào khoảng 228-328 ms, nên `t_acq` như nhau, 328.86 và 329.06 ms.
- **Lock đã rảnh mà W vẫn có thể chờ thêm gần 100 ms.** Ở `t_rel` 250, W chờ thêm 78.86 ms, vì lần thử trước ở 228 ms và lần sau ở 328 ms. H unlock đúng hẹn, vì cột `H COMMIT done ms` chỉ trễ hơn `t_rel` khoảng 0.1 ms.
- **Mỗi lần ngủ dài hơn yêu cầu khoảng 0.07-0.10 ms.** Chương trình tính phần chênh chia nó cho số lần ngủ, ra 0.067 tới 0.097 ms. `strace -T` ở `t_rel` 250 cho thấy thời gian thật của từng giấc ngủ: 1 ms đo được `<0.001077>` giây, 100 ms đo được `<0.100201>` giây. Phần chênh gồm độ trễ đánh thức của `nanosleep()` và thời gian các lần thử lock. Load average của máy đo là 5.12 lúc đầu và 5.15 lúc cuối, trên 22 CPU, nên con số này phụ thuộc tải.
- **Hết hạn sau đúng `timeout` ms ngủ.** Với 500 ms, W ngủ 14 lần, ba lần cuối là 100, 100 và 72 ms. Lần thứ 14 có `count` 13 và `prior` $228 + 2 \cdot 100 = 428$, nên bị cắt còn $500 - 428 = 72$ ms. Lần gọi thứ 15 có `prior` 528, nên `delay` âm và handler trả 0. `sqlite3_step()` trả `SQLITE_BUSY` sau 501.27 ms. Với 2000 ms, W ngủ 29 lần và nhận `SQLITE_BUSY` sau 2002.68 ms.
- **`PRAGMA busy_timeout` cho cùng lịch.** `pragma 1500` với `t_rel` 150 cho `t_acq` 178.86 ms, bằng hàng 150 của `api 2000`. Không unlock thì W ngủ 24 lần, tổng 1500 ms, như chương trình mô phỏng dự đoán.

Build với `-DHAVE_NANOSLEEP=0` thì điều kiện ở [`main.c` dòng 1734](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1734) sai, và handler dùng nhánh ngủ cả giây ([`main.c` dòng 1761-1769](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L1761-L1769)):

```c
  /* This case for unix systems that lack usleep() support.  Sleeping
  ** must be done in increments of whole seconds */
  sqlite3 *db = (sqlite3 *)ptr;
  int tmout = ((sqlite3 *)ptr)->busyTimeout;
  if( (count+1)*1000 > tmout ){
    return 0;
  }
  sqlite3OsSleep(db->pVfs, 1000000);
  return 1;
```

Comment nói tới `usleep()`, nhưng điều kiện chọn nhánh là `HAVE_NANOSLEEP`. Chương trình trên được build lại với `-DHAVE_NANOSLEEP=0`, và với `-DHAVE_NANOSLEEP=0 -DHAVE_USLEEP=1`. `strace -k` in call stack của từng syscall, và `nm -D` liệt kê hàm ngủ mà mỗi binary lấy từ glibc.

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 -DHAVE_NANOSLEEP=0 busy_timeout.c sqlite3.c -lm -o busy_timeout_ns0
gcc -O2 -Wall -DHAVE_FDATASYNC=1 -DHAVE_NANOSLEEP=0 -DHAVE_USLEEP=1 busy_timeout.c sqlite3.c -lm -o busy_timeout_us
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 5.43, 4.92, 5.42
# -> 22
./busy_timeout_ns0 api 3000 5 100 -1
# -> W: sqlite3_busy_timeout(db, 3000)
# -> W: PRAGMA busy_timeout reads 3000; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->   100.0    5     0 1 [1-1]        1000.15 [1000.13-1000.20] 900.15 [900.13-900.20]   100.10 [100.09-100.14]
# ->         run 1 sleeps (ms): 1000  sum 1000
# ->   never    5     5 3 [3-3]        3000.52 [3000.47-3000.61] -                        (after W gave up)
# ->         run 1 sleeps (ms): 1000 1000 1000  sum 3000
./busy_timeout_us api 3000 5 100
# -> W: sqlite3_busy_timeout(db, 3000)
# -> W: PRAGMA busy_timeout reads 3000; schema loaded, 100 orders
# ->   t_rel runs  busy n_sleep        t_acq ms                 t_acq - t_rel ms         H COMMIT done ms
# ->   100.0    5     0 1 [1-1]        1000.13 [1000.12-1000.18] 900.13 [900.12-900.18]   100.10 [100.09-100.25]
# ->         run 1 sleeps (ms): 1000  sum 1000
for b in busy_timeout busy_timeout_ns0 busy_timeout_us; do strace -k -T -e trace=clock_nanosleep -o k.strace ./$b api 3000 1 100 > /dev/null; echo "== $b"; grep -m1 -A4 "^clock_nanosleep" k.strace | sed "s/ > .*(\([A-Za-z_0-9]*\)+.*/ > \1/"; done
# -> == busy_timeout
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=1000000}, NULL) = 0 <0.001076>
# ->  > clock_nanosleep
# ->  > __nanosleep
# ->  > unixSleep
# ->  > sqliteDefaultBusyCallback
# -> == busy_timeout_ns0
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=1, tv_nsec=0}, 0x7ffce46986b0) = 0 <1.000188>
# ->  > clock_nanosleep
# ->  > __nanosleep
# ->  > sleep
# ->  > unixSleep
# -> == busy_timeout_us
# -> clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=1, tv_nsec=0}, 0x7ffdcd3446b0) = 0 <1.000165>
# ->  > clock_nanosleep
# ->  > __nanosleep
# ->  > sleep
# ->  > unixSleep
nm -D busy_timeout busy_timeout_ns0 busy_timeout_us | grep -E "^busy|sleep"
# -> busy_timeout:
# ->                  U clock_nanosleep@GLIBC_2.17
# ->                  U nanosleep@GLIBC_2.2.5
# -> busy_timeout_ns0:
# ->                  U clock_nanosleep@GLIBC_2.17
# ->                  U sleep@GLIBC_2.2.5
# -> busy_timeout_us:
# ->                  U clock_nanosleep@GLIBC_2.17
# ->                  U sleep@GLIBC_2.2.5
# ->                  U usleep@GLIBC_2.2.5
LC_ALL=C uptime | sed "s/.*load/load/"; nproc
# -> load average: 4.59, 4.76, 5.35
# -> 22
```

</details>

- **Mỗi lần chờ là 1 giây.** H unlock ở 100.10 ms, nhưng W lấy được lock ở 1000.15 ms, tức chờ thêm 900.15 ms. Không unlock thì W ngủ 3 lần 1000 ms với timeout 3000 ms, rồi nhận `SQLITE_BUSY` sau 3000.52 ms.
- **`HAVE_USLEEP` không đổi gì với handler này.** Handler luôn xin 1000000 µs, nên `unixSleep()` gọi `sleep(1)` và không còn phần lẻ cho `usleep()` ([`os_unix.c` dòng 7161-7171](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L7161-L7171)). `t_acq` là 1000.13 ms, như build không có cờ này.
- **Ba build kết thúc ở cùng một syscall.** Ba binary import `nanosleep`, `sleep`, hay `sleep` và `usleep`. Trên glibc 2.35, cả ba đều đi tới `clock_nanosleep(CLOCK_REALTIME, ...)`, như stack `clock_nanosleep`, `__nanosleep`, `sleep`, `unixSleep` cho thấy.

Mọi lab trong note dùng build mặc định, không có `SQLITE_ENABLE_SETLK_TIMEOUT`. Khi đó mọi lần lấy lock là một lời gọi `F_SETLK` không chờ ([`os_unix.c` dòng 1731-1735](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1731-L1735)), và mọi khoảng chờ là giấc ngủ của busy handler.

## 7. Deadlock

> Hai transaction `BEGIN` (DEFERRED) cùng đọc rồi cùng ghi một database thì chờ lẫn nhau. SQLite phá vòng chờ bằng cách trả `SQLITE_BUSY` ngay cho bên đang giữ SHARED. Nhưng nó không rollback bên đó. Ứng dụng phải tự `ROLLBACK`, nếu không bên kia vẫn chờ tới hết timeout.

Vòng chờ hình thành như sau. A đã đọc rồi ghi, nên giữ RESERVED và cần EXCLUSIVE để commit. B đã đọc, nên giữ SHARED và cần RESERVED để ghi. EXCLUSIVE của A phải chờ B bỏ SHARED (mục 2.1). RESERVED của B phải chờ A bỏ RESERVED, vì mỗi lúc chỉ một connection giữ được RESERVED. Nếu cả hai cùng chờ bằng busy handler thì không bên nào đi tiếp. Tài liệu nêu đúng nguy cơ này: *"If SQLite determines that invoking the busy handler could result in a deadlock, it will go ahead and return SQLITE_BUSY to the application instead of invoking the busy handler."* ([c3ref/busy_handler](https://www.sqlite.org/c3ref/busy_handler.html)). Bên nhận lỗi là bên đang giữ read lock và xin RESERVED, với hy vọng nó sẽ bỏ read lock (*"hoping that this will induce the first process to release its read lock"*). Quy tắc thực thi điều đó là điều kiện `inTransaction==TRANS_NONE` ở mục 6.1. B đã có transaction đọc, nên vòng của `btreeBeginTrans()` không gọi busy handler.

Hình dưới tóm tắt kịch bản s1 của lab ở dưới. Mỗi khối là một bước, màu khối là mức lock sau bước đó:

<p align="center">
  <img src="images/deadlock.svg" alt="Hai process A và B cùng BEGIN, SELECT rồi UPDATE. UPDATE của B nhận SQLITE_BUSY ngay vì A giữ RESERVED, và B vẫn giữ SHARED. COMMIT của A ở lại PENDING, chờ B tới hết timeout 2000 ms rồi nhận SQLITE_BUSY. B ROLLBACK, COMMIT lần sau của A thành công">
</p>

Chương trình dưới đây chạy tình huống đó trên `bank.db`, bảng `accounts` có `alice` 1000 và `bob` 500. A chuyển 100 từ `alice` sang `bob`, B chuyển 200. Mỗi bên chạy `BEGIN`, đọc số dư của `alice`, ghi số dư mới tính từ số vừa đọc cùng số dư mới của `bob`, rồi `COMMIT`. A và B là hai process tạo bằng `fork()`, thứ tự các bước do hai pipe quyết định. Cả hai cài busy handler chép lịch `delays`, `totals` của mục 6.3 với timeout 2000 ms, và ghi lại `count` cùng thời điểm của từng lần gọi. Sau mỗi bước, chương trình in mã trả về, thời gian bước, số lần gọi handler trong bước (`calls`), `sqlite3_txn_state()` (`txn`), `sqlite3_get_autocommit()` (`autocommit`) và mức lock đọc bằng `SQLITE_FCNTL_LOCKSTATE` (`lock`). Có bốn kịch bản:

- s1: như hình.
- s2: như s1, nhưng B `ROLLBACK` 300 ms sau khi A bắt đầu `COMMIT`.
- s3: cả hai mở transaction bằng `BEGIN IMMEDIATE`.
- s4: như s1, nhưng A và B là hai connection trong cùng một process.

Mỗi kịch bản chạy 5 lần. Lần đầu in từng bước, các lần sau in một dòng tóm tắt.

<details>
<summary>Code</summary>

```c
/*
 * Deadlock between two SQLite 3.53.4 connections in rollback-journal mode.
 * Roles A and B run bank transfers on bank.db: read alice's balance,
 * then write alice's new balance and credit bob. Scenarios:
 *   s1  BEGIN (deferred) on both sides: both stuck, both get SQLITE_BUSY
 *   s2  as s1, but B runs ROLLBACK 300 ms after A starts COMMIT
 *   s3  BEGIN IMMEDIATE on both sides: B waits, then both transfers apply
 *   s4  as s1, but A and B are two connections in one process
 * In s1-s3, A and B are separate processes (fork), ordered with pipes.
 * Both use a busy handler with the schedule of sqliteDefaultBusyCallback
 * (main.c, timeout 2000 ms) that also records each call.
 * Each scenario runs 5 times; run 1 prints every step.
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 deadlock.c -lm -o deadlock && ./deadlock
 */
#include "sqlite3.c"
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RUNS 5
#define TIMEOUT_MS 2000
#define MAX_CALLS 64

struct role {
  const char *name;
  sqlite3 *db;
  double t0;
  int calls;
  int count_arg[MAX_CALLS];
  double at_ms[MAX_CALLS];
};

struct res {
  int rc, ext, calls, txn, autoc, lock;
  double ms;
};

struct out {
  struct res b_upd, a_commit, a_retry, b_begin, b_state;
  double b_rb_ms;
  long long alice, bob;
};

struct ctx {
  int fork_mode, vb;
  char me;
  int a2b[2], b2a[2];
  struct role a, b;
  struct out *o;
  const char *tag;
};

static const char *lock_name[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                  "EXCLUSIVE"};
static const char *txn_name[] = {"NONE", "READ", "WRITE"};

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void sleep_until(double t_ms) {
  struct timespec ts;
  ts.tv_sec = (time_t)(t_ms / 1e3);
  ts.tv_nsec = (long)((t_ms - ts.tv_sec * 1e3) * 1e6);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) != 0) {
  }
}

/* Same delays and timeout logic as sqliteDefaultBusyCallback, plus a log. */
static int busy_cb(void *arg, int count) {
  static const unsigned char delays[] = {1,  2,  5,  10, 15, 20,
                                         25, 25, 25, 50, 50, 100};
  static const unsigned char totals[] = {0,  1,   3,   8,   18,  33,
                                         53, 78, 103, 128, 178, 228};
  const int ndelay = (int)sizeof(delays);
  struct role *r = arg;
  int delay, prior;
  if (r->calls < MAX_CALLS) {
    r->count_arg[r->calls] = count;
    r->at_ms[r->calls] = now_ms() - r->t0;
  }
  r->calls++;
  if (count < ndelay) {
    delay = delays[count];
    prior = totals[count];
  } else {
    delay = delays[ndelay - 1];
    prior = totals[ndelay - 1] + delay * (count - (ndelay - 1));
  }
  if (prior + delay > TIMEOUT_MS) {
    delay = TIMEOUT_MS - prior;
    if (delay <= 0) return 0;
  }
  sqlite3_sleep(delay);
  return 1;
}

/* Run every statement in sql; keep the last first-column value read. */
static struct res do_step(struct role *r, const char *sql, long long *val) {
  struct res s = {0};
  const char *tail = sql;
  sqlite3_stmt *st;
  r->calls = 0;
  r->t0 = now_ms();
  while (tail && *tail && s.rc == SQLITE_OK) {
    s.rc = sqlite3_prepare_v2(r->db, tail, -1, &st, &tail);
    if (s.rc != SQLITE_OK || st == NULL) break;
    while ((s.rc = sqlite3_step(st)) == SQLITE_ROW)
      if (val) *val = sqlite3_column_int64(st, 0);
    if (s.rc == SQLITE_DONE) s.rc = SQLITE_OK;
    else s.ext = sqlite3_extended_errcode(r->db);
    sqlite3_finalize(st);
  }
  s.ms = now_ms() - r->t0;
  s.calls = r->calls;
  s.txn = sqlite3_txn_state(r->db, "main");
  s.autoc = sqlite3_get_autocommit(r->db);
  sqlite3_file_control(r->db, "main", SQLITE_FCNTL_LOCKSTATE, &s.lock);
  return s;
}

static const char *rc_name(int rc) {
  if (rc == SQLITE_OK) return "SQLITE_OK";
  if (rc == SQLITE_BUSY) return "SQLITE_BUSY";
  return "other";
}

static void show(struct ctx *c, struct role *r, const char *label,
                 struct res s) {
  if (!c->vb) return;
  printf("%s %s %-26s rc=%d %-11s ext=%d %7.1f ms calls=%-2d txn=%-5s "
         "autocommit=%d lock=%s\n",
         c->tag, r->name, label, s.rc, rc_name(s.rc), s.ext, s.ms, s.calls,
         txn_name[s.txn], s.autoc, lock_name[s.lock]);
}

static void show_calls(struct ctx *c, struct role *r) {
  int i, n = r->calls < MAX_CALLS ? r->calls : MAX_CALLS;
  if (!c->vb) return;
  printf("%s %s   busy calls (count@ms since step start):\n", c->tag,
         r->name);
  for (i = 0; i < n; i++)
    printf("%s%2d@%.1f%s", i % 8 == 0 ? "      " : " ", r->count_arg[i],
           r->at_ms[i], i % 8 == 7 || i == n - 1 ? "\n" : "");
}

static int mine(struct ctx *c, char who) {
  return !c->fork_mode || c->me == who;
}

/* Hand the turn to role "to": the other role signals, "to" waits. */
static void pass(struct ctx *c, char to) {
  char x = 0;
  if (!c->fork_mode) return;
  if (c->me == to) {
    if (read(to == 'A' ? c->b2a[0] : c->a2b[0], &x, 1) != 1) _exit(2);
  } else {
    if (write(to == 'B' ? c->a2b[1] : c->b2a[1], &x, 1) != 1) _exit(2);
  }
}

static void transfer_sql(char *buf, size_t n, long long alice, int amount) {
  snprintf(buf, n,
           "UPDATE accounts SET balance=%lld WHERE id=1;"
           "UPDATE accounts SET balance=balance+%d WHERE id=2",
           alice - amount, amount);
}

static void read_final(struct ctx *c, struct role *r) {
  do_step(r, "SELECT balance FROM accounts WHERE id=1", &c->o->alice);
  do_step(r, "SELECT balance FROM accounts WHERE id=2", &c->o->bob);
  if (c->vb)
    printf("%s %s final balances: alice=%lld bob=%lld\n", c->tag, r->name,
           c->o->alice, c->o->bob);
}

static const char *read_alice = "SELECT balance FROM accounts WHERE id=1";

/* s1 and s4: A sends 100 to bob, B sends 200; deferred BEGIN. */
static void script_deadlock(struct ctx *c) {
  struct role *a = &c->a, *b = &c->b;
  long long bal_a = 0, bal_b = 0;
  char sql[160];
  struct res s;
  if (mine(c, 'A')) {
    s = do_step(a, "BEGIN", NULL);
    show(c, a, "BEGIN", s);
    s = do_step(a, read_alice, &bal_a);
    show(c, a, "SELECT alice", s);
  }
  pass(c, 'B');
  if (mine(c, 'B')) {
    s = do_step(b, "BEGIN", NULL);
    show(c, b, "BEGIN", s);
    s = do_step(b, read_alice, &bal_b);
    show(c, b, "SELECT alice", s);
  }
  pass(c, 'A');
  if (mine(c, 'A')) {
    transfer_sql(sql, sizeof sql, bal_a, 100);
    s = do_step(a, sql, NULL);
    show(c, a, "UPDATE alice-100 bob+100", s);
  }
  pass(c, 'B');
  if (mine(c, 'B')) {
    transfer_sql(sql, sizeof sql, bal_b, 200);
    c->o->b_upd = do_step(b, sql, NULL);
    show(c, b, "UPDATE alice-200 bob+200", c->o->b_upd);
  }
  pass(c, 'A');
  if (mine(c, 'A')) {
    c->o->a_commit = do_step(a, "COMMIT", NULL);
    show(c, a, "COMMIT", c->o->a_commit);
    show_calls(c, a);
  }
  pass(c, 'B');
  if (mine(c, 'B')) {
    c->o->b_state = do_step(b, NULL, NULL);
    show(c, b, "(no SQL, state only)", c->o->b_state);
    s = do_step(b, "ROLLBACK", NULL);
    show(c, b, "ROLLBACK", s);
  }
  pass(c, 'A');
  if (mine(c, 'A')) {
    c->o->a_retry = do_step(a, "COMMIT", NULL);
    show(c, a, "COMMIT (retry)", c->o->a_retry);
    read_final(c, a);
  }
}

/* s2: as s1, but B rolls back 300 ms after A starts COMMIT. */
static void script_rollback(struct ctx *c) {
  struct role *a = &c->a, *b = &c->b;
  long long bal_a = 0, bal_b = 0;
  char sql[160];
  struct res s;
  double t_sig;
  if (mine(c, 'A')) {
    s = do_step(a, "BEGIN", NULL);
    show(c, a, "BEGIN", s);
    s = do_step(a, read_alice, &bal_a);
    show(c, a, "SELECT alice", s);
  }
  pass(c, 'B');
  if (mine(c, 'B')) {
    s = do_step(b, "BEGIN", NULL);
    show(c, b, "BEGIN", s);
    s = do_step(b, read_alice, &bal_b);
    show(c, b, "SELECT alice", s);
  }
  pass(c, 'A');
  if (mine(c, 'A')) {
    transfer_sql(sql, sizeof sql, bal_a, 100);
    s = do_step(a, sql, NULL);
    show(c, a, "UPDATE alice-100 bob+100", s);
  }
  pass(c, 'B');
  if (mine(c, 'B')) {
    transfer_sql(sql, sizeof sql, bal_b, 200);
    c->o->b_upd = do_step(b, sql, NULL);
    show(c, b, "UPDATE alice-200 bob+200", c->o->b_upd);
  }
  pass(c, 'A');
  pass(c, 'B');
  if (mine(c, 'A')) {
    c->o->a_commit = do_step(a, "COMMIT", NULL);
    show(c, a, "COMMIT", c->o->a_commit);
    show_calls(c, a);
  }
  if (mine(c, 'B')) {
    t_sig = now_ms();
    sleep_until(t_sig + 300);
    s = do_step(b, "ROLLBACK", NULL);
    c->o->b_rb_ms = now_ms() - t_sig;
    if (c->vb)
      printf("%s B ROLLBACK done %.1f ms after A started COMMIT\n", c->tag,
             c->o->b_rb_ms);
  }
  pass(c, 'A');
  if (mine(c, 'A')) read_final(c, a);
}

/* s3: BEGIN IMMEDIATE on both sides; A commits 200 ms after B starts. */
static void script_immediate(struct ctx *c) {
  struct role *a = &c->a, *b = &c->b;
  long long bal_a = 0, bal_b = 0;
  char sql[160];
  struct res s;
  double t_sig;
  if (mine(c, 'A')) {
    s = do_step(a, "BEGIN IMMEDIATE", NULL);
    show(c, a, "BEGIN IMMEDIATE", s);
    s = do_step(a, read_alice, &bal_a);
    show(c, a, "SELECT alice", s);
  }
  pass(c, 'B');
  pass(c, 'A');
  if (mine(c, 'B')) {
    c->o->b_begin = do_step(b, "BEGIN IMMEDIATE", NULL);
    show(c, b, "BEGIN IMMEDIATE", c->o->b_begin);
    show_calls(c, b);
    s = do_step(b, read_alice, &bal_b);
    show(c, b, "SELECT alice", s);
    transfer_sql(sql, sizeof sql, bal_b, 200);
    s = do_step(b, sql, NULL);
    show(c, b, "UPDATE alice-200 bob+200", s);
    s = do_step(b, "COMMIT", NULL);
    show(c, b, "COMMIT", s);
  }
  if (mine(c, 'A')) {
    t_sig = now_ms();
    sleep_until(t_sig + 200);
    transfer_sql(sql, sizeof sql, bal_a, 100);
    s = do_step(a, sql, NULL);
    show(c, a, "UPDATE alice-100 bob+100", s);
    c->o->a_commit = do_step(a, "COMMIT", NULL);
    show(c, a, "COMMIT", c->o->a_commit);
  }
  pass(c, 'A');
  if (mine(c, 'A')) read_final(c, a);
}

static void fresh_db(void) {
  sqlite3 *db;
  unlink("bank.db");
  unlink("bank.db-journal");
  sqlite3_open("bank.db", &db);
  sqlite3_exec(db,
               "CREATE TABLE accounts(id INTEGER PRIMARY KEY, owner TEXT,"
               " balance INTEGER);"
               "INSERT INTO accounts VALUES(1,'alice',1000),(2,'bob',500);",
               NULL, NULL, NULL);
  sqlite3_close(db);
}

static void open_role(struct role *r, const char *name) {
  r->name = name;
  sqlite3_open("bank.db", &r->db);
  sqlite3_busy_handler(r->db, busy_cb, r);
}

static void run_scenario(const char *tag, void (*fn)(struct ctx *),
                         int fork_mode, int vb, struct out *o) {
  struct ctx c;
  pid_t pid[2];
  int i;
  memset(&c, 0, sizeof c);
  memset(o, 0, sizeof *o);
  c.fork_mode = fork_mode;
  c.vb = vb;
  c.o = o;
  c.tag = tag;
  fresh_db();
  if (!fork_mode) {
    open_role(&c.a, "A");
    open_role(&c.b, "B");
    fn(&c);
    sqlite3_close(c.a.db);
    sqlite3_close(c.b.db);
    return;
  }
  if (pipe(c.a2b) || pipe(c.b2a)) exit(1);
  fflush(stdout);
  for (i = 0; i < 2; i++) {
    pid[i] = fork();
    if (pid[i] == 0) {
      c.me = i == 0 ? 'A' : 'B';
      if (c.me == 'A') open_role(&c.a, "A");
      else open_role(&c.b, "B");
      fn(&c);
      sqlite3_close(c.me == 'A' ? c.a.db : c.b.db);
      fflush(stdout);
      _exit(0);
    }
  }
  close(c.a2b[0]);
  close(c.a2b[1]);
  close(c.b2a[0]);
  close(c.b2a[1]);
  for (i = 0; i < 2; i++) waitpid(pid[i], NULL, 0);
}

static int cmp_double(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}

static void stat_line(const char *tag, const char *what, double *v, int n,
                      int dec) {
  qsort(v, n, sizeof *v, cmp_double);
  printf("%s %-28s median %.*f  min %.*f  max %.*f  (%d runs)\n", tag, what,
         dec, v[n / 2], dec, v[0], dec, v[n - 1], n);
}

static void env_line(const char *when) {
  double l1 = 0, l5 = 0, l15 = 0;
  cpu_set_t set;
  FILE *f = fopen("/proc/loadavg", "r");
  if (f) {
    if (fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) != 3) l1 = l5 = l15 = -1;
    fclose(f);
  }
  sched_getaffinity(0, sizeof set, &set);
  printf("%s: load average %.2f %.2f %.2f, nproc %d\n", when, l1, l5, l15,
         CPU_COUNT(&set));
}

int main(void) {
  struct out *o = mmap(NULL, sizeof *o * RUNS, PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  double v1[RUNS], v2[RUNS], v3[RUNS];
  char tag[16];
  int i;
  setvbuf(stdout, NULL, _IOLBF, 0);
  printf("SQLite %s, journal_mode=delete, busy timeout %d ms\n",
         sqlite3_libversion(), TIMEOUT_MS);
  env_line("start");

  printf("== s1: deferred BEGIN, two processes ==\n");
  for (i = 0; i < RUNS; i++) {
    snprintf(tag, sizeof tag, "s1.%d", i + 1);
    run_scenario(tag, script_deadlock, 1, i == 0, &o[i]);
  }
  for (i = 0; i < RUNS; i++) {
    struct out *r = &o[i];
    printf("s1.%d B UPDATE rc=%d calls=%d lock=%s | A COMMIT rc=%d calls=%d"
           " lock=%s | B after: txn=%s lock=%s | A retry rc=%d | alice=%lld"
           " bob=%lld\n",
           i + 1, r->b_upd.rc, r->b_upd.calls, lock_name[r->b_upd.lock],
           r->a_commit.rc, r->a_commit.calls, lock_name[r->a_commit.lock],
           txn_name[r->b_state.txn], lock_name[r->b_state.lock],
           r->a_retry.rc, r->alice, r->bob);
    v1[i] = r->a_commit.ms;
    v2[i] = r->b_upd.ms;
    v3[i] = r->a_commit.calls;
  }
  stat_line("s1", "A COMMIT wait (ms)", v1, RUNS, 1);
  stat_line("s1", "A COMMIT busy calls", v3, RUNS, 0);
  stat_line("s1", "B UPDATE time (ms)", v2, RUNS, 1);

  printf("== s2: as s1, B rolls back 300 ms after A starts COMMIT ==\n");
  for (i = 0; i < RUNS; i++) {
    snprintf(tag, sizeof tag, "s2.%d", i + 1);
    run_scenario(tag, script_rollback, 1, i == 0, &o[i]);
  }
  for (i = 0; i < RUNS; i++) {
    struct out *r = &o[i];
    printf("s2.%d B UPDATE rc=%d calls=%d | B ROLLBACK at %.1f ms |"
           " A COMMIT rc=%d calls=%d %.1f ms | alice=%lld bob=%lld\n",
           i + 1, r->b_upd.rc, r->b_upd.calls, r->b_rb_ms, r->a_commit.rc,
           r->a_commit.calls, r->a_commit.ms, r->alice, r->bob);
    v1[i] = r->a_commit.ms;
    v2[i] = r->b_rb_ms;
    v3[i] = r->a_commit.calls;
  }
  stat_line("s2", "A COMMIT wait (ms)", v1, RUNS, 1);
  stat_line("s2", "A COMMIT busy calls", v3, RUNS, 0);
  stat_line("s2", "B ROLLBACK done at (ms)", v2, RUNS, 1);

  printf("== s3: BEGIN IMMEDIATE, two processes ==\n");
  for (i = 0; i < RUNS; i++) {
    snprintf(tag, sizeof tag, "s3.%d", i + 1);
    run_scenario(tag, script_immediate, 1, i == 0, &o[i]);
  }
  for (i = 0; i < RUNS; i++) {
    struct out *r = &o[i];
    printf("s3.%d B BEGIN IMMEDIATE rc=%d calls=%d %.1f ms | A COMMIT rc=%d"
           " calls=%d | alice=%lld bob=%lld\n",
           i + 1, r->b_begin.rc, r->b_begin.calls, r->b_begin.ms,
           r->a_commit.rc, r->a_commit.calls, r->alice, r->bob);
    v1[i] = r->b_begin.ms;
    v3[i] = r->b_begin.calls;
    v2[i] = r->a_commit.calls;
  }
  stat_line("s3", "B BEGIN IMMEDIATE wait (ms)", v1, RUNS, 1);
  stat_line("s3", "B BEGIN IMMEDIATE calls", v3, RUNS, 0);
  stat_line("s3", "A COMMIT busy calls", v2, RUNS, 0);

  printf("== s4: as s1, two connections in one process ==\n");
  for (i = 0; i < RUNS; i++) {
    snprintf(tag, sizeof tag, "s4.%d", i + 1);
    run_scenario(tag, script_deadlock, 0, i == 0, &o[i]);
  }
  for (i = 0; i < RUNS; i++) {
    struct out *r = &o[i];
    printf("s4.%d B UPDATE rc=%d calls=%d lock=%s | A COMMIT rc=%d calls=%d"
           " lock=%s | B after: txn=%s lock=%s | A retry rc=%d | alice=%lld"
           " bob=%lld\n",
           i + 1, r->b_upd.rc, r->b_upd.calls, lock_name[r->b_upd.lock],
           r->a_commit.rc, r->a_commit.calls, lock_name[r->a_commit.lock],
           txn_name[r->b_state.txn], lock_name[r->b_state.lock],
           r->a_retry.rc, r->alice, r->bob);
    v1[i] = r->a_commit.ms;
    v3[i] = r->a_commit.calls;
  }
  stat_line("s4", "A COMMIT wait (ms)", v1, RUNS, 1);
  stat_line("s4", "A COMMIT busy calls", v3, RUNS, 0);
  env_line("end");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 deadlock.c -lm -o deadlock && ./deadlock
# -> SQLite 3.53.4, journal_mode=delete, busy timeout 2000 ms
# -> start: load average 7.10 6.70 6.62, nproc 22
# -> == s1: deferred BEGIN, two processes ==
# -> s1.1 A BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s1.1 A SELECT alice               rc=0 SQLITE_OK   ext=0     0.1 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s1.1 B BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s1.1 B SELECT alice               rc=0 SQLITE_OK   ext=0     0.3 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s1.1 A UPDATE alice-100 bob+100   rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s1.1 B UPDATE alice-200 bob+200   rc=5 SQLITE_BUSY ext=5     0.0 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s1.1 A COMMIT                     rc=5 SQLITE_BUSY ext=5  2002.5 ms calls=30 txn=WRITE autocommit=0 lock=PENDING
# -> s1.1 A   busy calls (count@ms since step start):
# ->        0@0.0  1@1.1  2@3.1  3@8.2  4@18.2  5@33.3  6@53.4  7@78.5
# ->        8@103.6  9@128.7 10@178.8 11@228.9 12@329.0 13@429.1 14@529.2 15@629.2
# ->       16@729.4 17@829.5 18@929.5 19@1029.6 20@1129.7 21@1229.8 22@1329.9 23@1430.0
# ->       24@1530.1 25@1630.2 26@1730.2 27@1830.4 28@1930.4 29@2002.5
# -> s1.1 B (no SQL, state only)       rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s1.1 B ROLLBACK                   rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s1.1 A COMMIT (retry)             rc=0 SQLITE_OK   ext=0     6.1 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s1.1 A final balances: alice=900 bob=600
# -> s1.1 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s1.2 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s1.3 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s1.4 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s1.5 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s1 A COMMIT wait (ms)           median 2002.5  min 2002.1  max 2002.5  (5 runs)
# -> s1 A COMMIT busy calls          median 30  min 30  max 30  (5 runs)
# -> s1 B UPDATE time (ms)           median 0.0  min 0.0  max 0.0  (5 runs)
# -> == s2: as s1, B rolls back 300 ms after A starts COMMIT ==
# -> s2.1 A BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s2.1 A SELECT alice               rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s2.1 B BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s2.1 B SELECT alice               rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s2.1 A UPDATE alice-100 bob+100   rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s2.1 B UPDATE alice-200 bob+200   rc=5 SQLITE_BUSY ext=5     0.0 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s2.1 B ROLLBACK done 300.1 ms after A started COMMIT
# -> s2.1 A COMMIT                     rc=0 SQLITE_OK   ext=0   334.4 ms calls=12 txn=NONE  autocommit=1 lock=NONE
# -> s2.1 A   busy calls (count@ms since step start):
# ->        0@0.0  1@1.1  2@3.1  3@8.2  4@18.3  5@33.3  6@53.4  7@78.5
# ->        8@103.6  9@128.7 10@178.7 11@228.8
# -> s2.1 A final balances: alice=900 bob=600
# -> s2.1 B UPDATE rc=5 calls=0 | B ROLLBACK at 300.1 ms | A COMMIT rc=0 calls=12 334.4 ms | alice=900 bob=600
# -> s2.2 B UPDATE rc=5 calls=0 | B ROLLBACK at 300.1 ms | A COMMIT rc=0 calls=12 334.8 ms | alice=900 bob=600
# -> s2.3 B UPDATE rc=5 calls=0 | B ROLLBACK at 300.1 ms | A COMMIT rc=0 calls=12 334.4 ms | alice=900 bob=600
# -> s2.4 B UPDATE rc=5 calls=0 | B ROLLBACK at 300.1 ms | A COMMIT rc=0 calls=12 335.1 ms | alice=900 bob=600
# -> s2.5 B UPDATE rc=5 calls=0 | B ROLLBACK at 300.1 ms | A COMMIT rc=0 calls=12 334.3 ms | alice=900 bob=600
# -> s2 A COMMIT wait (ms)           median 334.4  min 334.3  max 335.1  (5 runs)
# -> s2 A COMMIT busy calls          median 12  min 12  max 12  (5 runs)
# -> s2 B ROLLBACK done at (ms)      median 300.1  min 300.1  max 300.1  (5 runs)
# -> == s3: BEGIN IMMEDIATE, two processes ==
# -> s3.1 A BEGIN IMMEDIATE            rc=0 SQLITE_OK   ext=0     0.1 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 A SELECT alice               rc=0 SQLITE_OK   ext=0     0.1 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 A UPDATE alice-100 bob+100   rc=0 SQLITE_OK   ext=0     0.3 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 A COMMIT                     rc=0 SQLITE_OK   ext=0     6.5 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s3.1 B BEGIN IMMEDIATE            rc=0 SQLITE_OK   ext=0   229.3 ms calls=11 txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 B   busy calls (count@ms since step start):
# ->        0@0.1  1@1.1  2@3.2  3@8.3  4@18.4  5@33.5  6@53.7  7@78.8
# ->        8@103.9  9@129.0 10@179.2
# -> s3.1 B SELECT alice               rc=0 SQLITE_OK   ext=0     0.1 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 B UPDATE alice-200 bob+200   rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s3.1 B COMMIT                     rc=0 SQLITE_OK   ext=0     5.3 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s3.1 A final balances: alice=700 bob=800
# -> s3.1 B BEGIN IMMEDIATE rc=0 calls=11 229.3 ms | A COMMIT rc=0 calls=0 | alice=700 bob=800
# -> s3.2 B BEGIN IMMEDIATE rc=0 calls=11 229.3 ms | A COMMIT rc=0 calls=0 | alice=700 bob=800
# -> s3.3 B BEGIN IMMEDIATE rc=0 calls=11 232.1 ms | A COMMIT rc=0 calls=0 | alice=700 bob=800
# -> s3.4 B BEGIN IMMEDIATE rc=0 calls=11 229.4 ms | A COMMIT rc=0 calls=0 | alice=700 bob=800
# -> s3.5 B BEGIN IMMEDIATE rc=0 calls=11 229.4 ms | A COMMIT rc=0 calls=0 | alice=700 bob=800
# -> s3 B BEGIN IMMEDIATE wait (ms)  median 229.4  min 229.3  max 232.1  (5 runs)
# -> s3 B BEGIN IMMEDIATE calls      median 11  min 11  max 11  (5 runs)
# -> s3 A COMMIT busy calls          median 0  min 0  max 0  (5 runs)
# -> == s4: as s1, two connections in one process ==
# -> s4.1 A BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s4.1 A SELECT alice               rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s4.1 B BEGIN                      rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=0 lock=NONE
# -> s4.1 B SELECT alice               rc=0 SQLITE_OK   ext=0     0.1 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s4.1 A UPDATE alice-100 bob+100   rc=0 SQLITE_OK   ext=0     0.2 ms calls=0  txn=WRITE autocommit=0 lock=RESERVED
# -> s4.1 B UPDATE alice-200 bob+200   rc=5 SQLITE_BUSY ext=5     0.0 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s4.1 A COMMIT                     rc=5 SQLITE_BUSY ext=5  2002.1 ms calls=30 txn=WRITE autocommit=0 lock=PENDING
# -> s4.1 A   busy calls (count@ms since step start):
# ->        0@0.0  1@1.1  2@3.1  3@8.2  4@18.3  5@33.3  6@53.4  7@78.4
# ->        8@103.5  9@128.6 10@178.6 11@228.7 12@328.8 13@428.8 14@528.9 15@629.0
# ->       16@729.1 17@829.1 18@929.3 19@1029.4 20@1129.4 21@1229.5 22@1329.6 23@1429.6
# ->       24@1529.7 25@1629.8 26@1729.9 27@1829.9 28@1930.0 29@2002.1
# -> s4.1 B (no SQL, state only)       rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=READ  autocommit=0 lock=SHARED
# -> s4.1 B ROLLBACK                   rc=0 SQLITE_OK   ext=0     0.0 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s4.1 A COMMIT (retry)             rc=0 SQLITE_OK   ext=0     4.5 ms calls=0  txn=NONE  autocommit=1 lock=NONE
# -> s4.1 A final balances: alice=900 bob=600
# -> s4.1 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s4.2 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s4.3 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s4.4 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s4.5 B UPDATE rc=5 calls=0 lock=SHARED | A COMMIT rc=5 calls=30 lock=PENDING | B after: txn=READ lock=SHARED | A retry rc=0 | alice=900 bob=600
# -> s4 A COMMIT wait (ms)           median 2002.2  min 2002.1  max 2002.5  (5 runs)
# -> s4 A COMMIT busy calls          median 30  min 30  max 30  (5 runs)
# -> end: load average 7.13 6.74 6.64, nproc 22
```

</details>

Kịch bản s1 cho thấy SQLite phá vòng chờ ở đâu, và phần nào còn lại cho ứng dụng:

- **B nhận `SQLITE_BUSY` ngay, không qua busy handler.** `UPDATE` của B mất dưới 0.05 ms (`0.0 ms`), với `calls=0`. B đang ở `txn=READ`, nên vòng của `btreeBeginTrans()` không lặp. `ext=5` là `SQLITE_BUSY` thường, không có mã mở rộng.
- **B vẫn giữ SHARED và vẫn ở trong transaction.** Sau lỗi, B có `txn=READ autocommit=0 lock=SHARED`. `unlockBtreeIfUnused()` chỉ bỏ lock khi connection chưa có transaction ([`btree.c` dòng 3496](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3496)). VDBE chỉ rollback câu lệnh: với lỗi thường và `errorAction` mặc định `OE_Abort`, `sqlite3VdbeHalt()` chọn `SAVEPOINT_ROLLBACK` cho câu lệnh ([`vdbeaux.c` dòng 3444-3448](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3444-L3448)).
- **`COMMIT` của A chờ tới hết timeout.** `COMMIT` xin EXCLUSIVE qua `pager_wait_on_lock()` (mục 6.1). Lần thử đầu lấy được P, nên A lên PENDING, rồi `WR S` bị từ chối vì B còn read lock trên S. Busy handler được gọi 30 lần, `count` từ 0 tới 29.
- **Thời điểm các lần gọi bám lịch của mục 6.3.** Lần `12@329.0` ứng với mốc 328 ms của lịch dự đoán ở mục 6.3, lần `28@1930.4` ứng với mốc 1928 ms. Lần `count` 28 ngủ $2000 - 1928 = 72$ ms. Lần `count` 29 trả 0 ở 2002.5 ms, đúng dòng `expiry tmout 2000: 29 sleeps, sum 2000 ms, handler calls 30`. Phần dư $(2002.5 - 2000) / 29 \approx 0.086$ ms mỗi lần ngủ, cùng bậc với mục 6.3.
- **Transaction của A vẫn mở, ở PENDING.** Sau lỗi, A có `txn=WRITE autocommit=0 lock=PENDING`. VDBE của câu `COMMIT` chỉ có `OP_AutoCommit`, không có `OP_Transaction` ghi, nên được coi là chỉ đọc (`readOnly`). `SQLITE_BUSY` lúc commit của VDBE chỉ đọc được trả lên mà không rollback ([`vdbeaux.c` dòng 3423-3425](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3423-L3425)). PENDING ở lại vì `unixLock()` giữ P khi xin S thất bại (mục 2.2, quy tắc 2), và transaction còn mở nên không có lời gọi unlock nào.
- **PENDING không đuổi SHARED đã có.** Bước `B (no SQL, state only)` vẫn thấy B ở `txn=READ lock=SHARED`. Vòng chờ chỉ hết khi B tự bỏ SHARED.
- **B `ROLLBACK`, rồi A `COMMIT` lại thành công.** `COMMIT (retry)` của A xong sau 6.1 ms với 0 lần gọi handler. A đã giữ P nên chỉ cần `WR S` (mục 3.2). Không có lần chờ lock nào, nên 6.1 ms là thời gian của chính việc commit.
- **Giao dịch của B mất.** Số dư cuối là `alice=900 bob=600`, chỉ 100 của A được chuyển. B phải chạy lại cả giao dịch từ `BEGIN`, kể cả câu `SELECT`, vì số dư 1000 mà B đã đọc không còn đúng.

Cả 5 lần chạy s1 ra cùng kết quả: B `UPDATE` với 0 lần gọi, A `COMMIT` với 30 lần gọi và chờ trung vị 2002.5 ms (min 2002.1, max 2002.5).

`COMMIT` để transaction mở là nhờ `OP_AutoCommit` đặt autocommit về giá trị cũ khi commit trả `SQLITE_BUSY` ([`vdbe.c` dòng 4042-4046](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4042-L4046)):

```c
    if( sqlite3VdbeHalt(p)==SQLITE_BUSY ){
      p->pc = (int)(pOp - aOp);
      db->autoCommit = (u8)(1-desiredAutoCommit);
      p->rc = rc = SQLITE_BUSY;
      goto vdbe_return;
    }
```

Tài liệu tả đúng kết quả đó: *"When COMMIT fails in this way, the transaction remains active and the COMMIT can be retried later after the reader has had a chance to clear."* ([lang_transaction mục 2.3](https://www.sqlite.org/lang_transaction.html#implicit_versus_explicit_transactions)). Lỗi của B cũng khớp tài liệu, vì khi connection khác đang sửa database thì câu ghi trong transaction đọc *"will fail with SQLITE_BUSY"* ([lang_transaction mục 2.1](https://www.sqlite.org/lang_transaction.html#read_transactions_versus_write_transactions)).

Ba kịch bản còn lại đổi một đầu vào mỗi lần:

- **s2, B `ROLLBACK` lúc 300 ms.** `COMMIT` của A thành công ở 334.4 ms với 12 lần gọi. Lần gọi cuối, `count` 11 ở 228.8 ms, ngủ 100 ms tới khoảng 328.8 ms. Đó là hàng `t_rel` 300 của bảng dự đoán ở mục 6.3: lần thử ở 328 ms, sau 12 lần ngủ. Lock rảnh từ 300.1 ms, nhưng A chỉ thấy ở lần thử sau đó. Phần còn lại, $334.4 - 328.8 = 5.6$ ms, cùng bậc với 6.1 ms của lần commit ở s1. 5 lần chạy cho trung vị 334.4 ms (min 334.3, max 335.1).
- **s3, cả hai dùng `BEGIN IMMEDIATE`.** A lấy RESERVED ngay ở `BEGIN`. B báo cho A qua pipe ngay trước khi gọi `BEGIN IMMEDIATE`, và A chờ 200 ms rồi mới `UPDATE` và `COMMIT`. Trong lúc đó, B chưa có transaction, nên vòng của `btreeBeginTrans()` gọi busy handler. Mỗi lần thử, B bỏ hết lock trước khi ngủ (mục 6.2). Vì vậy `COMMIT` của A lấy được EXCLUSIVE ngay lần đầu, với 0 lần gọi. A xong vào khoảng $200 + 0.3 + 6.5 = 206.8$ ms sau khi B bắt đầu, nằm giữa hai lần thử 178 và 228 ms của B. B lấy được RESERVED ở 229.3 ms, sau 11 lần gọi, như hàng `t_rel` 200 của bảng dự đoán ở mục 6.3. B đọc số dư sau khi A commit, nên cả hai giao dịch có hiệu lực: `alice=700 bob=800`, tức $1000 - 100 - 200$ và $500 + 100 + 200$. 5 lần chạy cho trung vị 229.4 ms (min 229.3, max 232.1). Trong Output, các dòng của A đứng trước dòng `BEGIN IMMEDIATE` của B, vì mỗi dòng chỉ in khi bước của nó xong.
- **s4, hai connection trong một process.** Kết quả giống s1 ở mọi dòng: B nhận `SQLITE_BUSY` ngay với 0 lần gọi, `COMMIT` của A chờ trung vị 2002.2 ms với 30 lần gọi rồi ở lại PENDING. Chỗ phát hiện xung đột thì khác. Mục 4.2 đã đo cơ chế này: bộ đếm trong `unixInodeInfo` chặn cả hai yêu cầu mà không cần `fcntl()` nào bị từ chối. Lab ở đây không trace đường đi bên trong. Process chỉ có một thread, nên khi A ngủ trong busy handler thì không đoạn code nào của B chạy được, và lần chờ không thể kết thúc nhờ B.

Cách tránh deadlock này là mở transaction sẽ ghi bằng `BEGIN IMMEDIATE`, như s3. Tài liệu khuyên đúng như vậy: *"To avoid encountering SQLITE_BUSY errors in the middle of a transaction, the application can use BEGIN IMMEDIATE instead of just BEGIN to start a transaction."* ([rescode](https://www.sqlite.org/rescode.html#busy)). Câu sau đó hứa thêm: *"The BEGIN IMMEDIATE command might itself return SQLITE_BUSY, but if it succeeds, then SQLite guarantees that no subsequent operations on the same database through the next COMMIT will return SQLITE_BUSY."* (cùng trang).

Ở rollback journal, lời hứa *"no subsequent operations on the same database through the next COMMIT will return SQLITE_BUSY"* không đúng nguyên văn. `COMMIT` vẫn phải lên EXCLUSIVE, nên reader đang giữ SHARED vẫn làm nó trả `SQLITE_BUSY`. Mục 5.4 đo đúng ca đó: `BEGIN IMMEDIATE` của Y thành công, nhưng `COMMIT` của Y nhận `SQLITE_BUSY` vì X giữ SHARED. `BEGIN IMMEDIATE` bỏ được loại `SQLITE_BUSY` không chờ được, tức lúc xin RESERVED giữa transaction đọc. `COMMIT` chờ reader thì đi qua busy handler, nên transaction mở bằng `BEGIN IMMEDIATE` vẫn cần busy timeout.

## 8. Lock ở WAL mode

Ở WAL mode, writer ghi frame vào `-wal`, còn file database chỉ bị ghi khi checkpoint ([wal.md mục 4](../../recovery/wal/wal.md#4-checkpoint)). Lock vì thế nằm ở hai nơi. Lock trên file database vẫn đi qua `xLock` và `xUnlock`, trên các byte của mục 3. Lock mới nằm trong file `-shm`, qua method `xShmLock` của VFS. Trong năm mức của mục 2, WAL mode chỉ dùng hai: *"Only SQLITE_LOCK_SHARED and SQLITE_LOCK_EXCLUSIVE are factors for WAL-mode databases."* ([walformat mục 2.3](https://www.sqlite.org/walformat.html#locking_matrix)).

Mục này chỉ theo dõi lock. Cách reader chọn read mark nằm ở [wal.md mục 3](../../recovery/wal/wal.md#3-reader-và-read-mark). Thuật toán checkpoint nằm ở [mục 4](../../recovery/wal/wal.md#4-checkpoint), recovery ở [mục 6](../../recovery/wal/wal.md#6-khôi-phục-sau-crash) của cùng note.

Mọi số đo trong mục này lấy từ một chương trình. Hai process W và R chạy SQL trên `shop.db` ở `journal_mode=WAL`, bảng `orders` 200 dòng, page 4096 byte. Process cha P gửi từng lệnh qua pipe và chờ trả lời, nên thứ tự cố định mà không cần `sleep`. Mỗi process có hai đầu dò. Đầu dò thứ nhất là một VFS chồng lên VFS `unix`. Nó chuyển tiếp mọi method và in các lời gọi `xLock`, `xUnlock`, `xShmMap`, `xShmLock`, `xShmUnmap`, `xClose` mà SQLite gửi xuống. Đầu dò thứ hai thay `fcntl`, `open`, `ftruncate`, `unlink` của VFS `unix` bằng `xSetSystemCall`. Nó in lời gọi hệ thống thật, thụt lề dưới method đã gây ra nó. Sau mỗi câu lệnh, process in `LOCKSTATE` (mục 2). P in các dòng `/proc/locks` của `shop.db` và `shop.db-shm`, cùng kích thước các file. Tham số của chương trình chọn một trong năm chế độ: `steady`, `begin_excl`, `close`, `snapshot`, `lockmode`.

### 8.1. Các byte lock trong -shm

Vị trí các byte này trong header của `-shm` đã có ở [wal.md mục 2.3](../../recovery/wal/wal.md#23-header-của-wal-index). Unix VFS đặt lock `fcntl` lên byte 120 tới 127, mỗi byte cho một lock của `wal.c`, và lên byte 128, gọi là DMS ([`os_unix.c` dòng 8552-8565](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L8552-L8565)). `xShmLock` có hai kiểu, SHARED và EXCLUSIVE. Unix VFS đổi kiểu SHARED thành read lock ([`os_unix.c` dòng 5422](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5422)) và kiểu EXCLUSIVE thành write lock ([dòng 5450](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5450)), đều bằng `F_SETLK` trên đúng các byte đó. Lời gọi bị từ chối thì `xShmLock` trả `SQLITE_BUSY` ([`os_unix.c` dòng 4747-4758](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4747-L4758)).

Bảng dưới gom việc dùng từng byte, theo walformat mục 2.3.1 và trace của lab. Tên lấy theo Output của lab, `READ0` là `WAL_READ_LOCK(0)` trong `wal.c`.

<div align="center">

| Byte | Lock | Read lock | Write lock |
|---:|:---|:---|:---|
| 120 | `WRITE` | Không bao giờ | Writer, từ lúc bắt đầu transaction ghi tới commit hay rollback; recovery, suốt lần chạy |
| 121 | `CKPT` | Không bao giờ | Checkpoint hay recovery, suốt lần chạy |
| 122 | `RECOVER` | Không bao giờ | Recovery, suốt lần chạy |
| 123 | `READ0` | Reader chỉ đọc file database, suốt transaction đọc | Checkpoint, trong lúc chép frame vào file database |
| 124-127 | `READ1` tới `READ4` | Reader có dùng `-wal`, suốt transaction đọc | Connection đổi read mark, trong chốc lát |
| 128 | DMS | Mọi connection đang mở `-shm` | Connection đầu tiên mở `-shm`, lúc cắt file |

</div>

Cột read lock của ba hàng đầu lấy từ tài liệu, ví dụ: *"The WAL_WRITE_LOCK is only locked exclusively."* ([walformat mục 2.3.1](https://www.sqlite.org/walformat.html#how_the_various_locks_are_used)). Hàng `WRITE` là lý do chỉ có một writer: *"Hence, only a single process at a time can append content to the WAL."* (cùng mục).

Chế độ `steady` đi qua các bước: W mở `shop.db` và đọc lần đầu, R cũng vậy, W chạy một `INSERT` autocommit. Rồi R mở transaction đọc, W chạy `BEGIN IMMEDIATE`, `INSERT`, `COMMIT`, và hai lần `PRAGMA wal_checkpoint(PASSIVE)`, trước và sau khi R kết thúc. Chế độ `begin_excl` thay `BEGIN IMMEDIATE` bằng `BEGIN EXCLUSIVE`, và R đọc trong lúc W giữ transaction đó.

<details>
<summary>Code</summary>

```c
/* wal.c: which locks SQLite 3.53.4 takes in WAL mode on Linux, on the
 * database file (xLock/xUnlock) and in the -shm file (xShmLock), and what
 * a second process sees (SQLITE_BUSY, SQLITE_BUSY_SNAPSHOT).
 * W (writer) and R (reader) are separate processes made with fork(); the
 * parent P sends each one command at a time over a pipe and waits for the
 * reply, so every step happens in a fixed order (no sleeps).
 * Two probes, both inside W and R:
 *   - a VFS shim "shim" on top of "unix" forwards every method and logs
 *     xLock, xUnlock, xShmMap, xShmLock, xShmUnmap, xClose as SQLite asks;
 *   - the unix VFS system calls fcntl, open, ftruncate, unlink are replaced
 *     through xSetSystemCall, so the real lock calls (byte offsets) are
 *     printed indented under the VFS call that made them.
 * After each statement the role prints SQLITE_FCNTL_LOCKSTATE
 * (unixFile.eFileLock). P prints the /proc/locks lines of shop.db and
 * shop.db-shm with the PID replaced by the role.
 * Modes:
 *   ./wal steady      open, idle, read txn, BEGIN IMMEDIATE, COMMIT, checkpoint
 *   ./wal begin_excl  BEGIN EXCLUSIVE in WAL mode while R reads
 *   ./wal close       R closes then W closes; then W closes while R is open
 *   ./wal snapshot    SQLITE_BUSY_SNAPSHOT vs SQLITE_BUSY, 5 runs per case
 *   ./wal lockmode    locking_mode=EXCLUSIVE with WAL
 * Build and run:
 *   gcc -O2 -Wall -DHAVE_FDATASYNC=1 wal.c -lm -o wal && ./wal steady
 */
#include "sqlite3.c"
#include <dirent.h>
#include <stdarg.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>

/* ---------- logging inside a role ---------- */
static char me = 'P';      /* role letter of this process */
static int tracing;        /* print VFS and system calls */
static int depth;          /* >0 while inside a logged VFS method */
static char held[16384];   /* system-call lines made inside that method */
static size_t held_len;

static void out(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  printf("%c ", me);
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
}

/* A system-call line: printed right away, or held until the VFS method
 * that made it has returned, so it appears under that method's line. */
static void sys_line(const char *fmt, ...) {
  char line[256];
  va_list ap;
  if (!tracing) return;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (depth > 0) {
    held_len += snprintf(held + held_len, sizeof held - held_len,
                         "%c         %s\n", me, line);
  } else {
    out("      %s", line);
  }
}

static void vfs_enter(void) {
  if (depth++ == 0) held_len = 0;
}

static void vfs_leave(const char *fmt, ...) {
  va_list ap;
  if (--depth > 0) return;
  if (!tracing) return;
  printf("%c     ", me);
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
  printf("\n%s", held);
  held_len = 0;
  held[0] = 0;
}

/* ---------- system-call hooks (unix VFS syscall table) ---------- */
static sqlite3_syscall_ptr real_fcntl, real_open, real_ftruncate, real_unlink;

static const char *base_name(const char *path) {
  const char *s = strrchr(path, '/');
  return s ? s + 1 : path;
}

static const char *fd_tag(int fd) {
  static char path[512];
  char link[64];
  snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, path, sizeof path - 1);
  if (n < 0) return "?";
  path[n] = 0;
  const char *b = base_name(path);
  if (strcmp(b, "shop.db") == 0) return "db";
  if (strcmp(b, "shop.db-shm") == 0) return "shm";
  if (strcmp(b, "shop.db-wal") == 0) return "wal";
  return "other";
}

static const char *lk_name(int t) {
  if (t == F_RDLCK) return "RDLCK";
  if (t == F_WRLCK) return "WRLCK";
  if (t == F_UNLCK) return "UNLCK";
  return "?";
}

static const char *slot_names[] = {"WRITE", "CKPT", "RECOVER", "READ0",
                                   "READ1", "READ2", "READ3", "READ4"};

/* What a byte range means: lock bytes of the db file, slots of the -shm. */
static void range_name(const char *tag, off_t start, off_t len, char *buf,
                       size_t sz) {
  buf[0] = 0;
  if (strcmp(tag, "db") == 0) {
    if (start == 0 && len == 0) snprintf(buf, sz, "whole file");
    else if (start == PENDING_BYTE && len == 1) snprintf(buf, sz, "PENDING");
    else if (start == PENDING_BYTE && len == 2)
      snprintf(buf, sz, "PENDING+RESERVED");
    else if (start == RESERVED_BYTE && len == 1) snprintf(buf, sz, "RESERVED");
    else if (start == SHARED_FIRST && len == SHARED_SIZE)
      snprintf(buf, sz, "SHARED range");
    else snprintf(buf, sz, "?");
    return;
  }
  if (strcmp(tag, "shm") != 0) return;
  for (off_t b = start; b < start + len; b++) {
    const char *n = "?";
    if (b >= 120 && b < 128) n = slot_names[b - 120];
    if (b == 128) n = "DMS";
    size_t l = strlen(buf);
    snprintf(buf + l, sz - l, "%s%s", l ? "+" : "", n);
  }
}

static int hook_fcntl(int fd, int op, ...) {
  int (*f)(int, int, ...) = (int (*)(int, int, ...))real_fcntl;
  va_list ap;
  va_start(ap, op);
  if (op != F_SETLK && op != F_GETLK) {
    long v = va_arg(ap, long);
    va_end(ap);
    return f(fd, op, v);
  }
  struct flock *lk = va_arg(ap, struct flock *);
  va_end(ap);
  int want = lk->l_type;
  off_t start = lk->l_start, len = lk->l_len;
  int rc = f(fd, op, lk);
  int err = errno;
  const char *tag = fd_tag(fd);
  char what[96];
  range_name(tag, start, len, what, sizeof what);
  char shown[32];
  if (strcmp(tag, "db") == 0 && start != 0)
    snprintf(shown, sizeof shown, "0x%llx", (long long)start);
  else
    snprintf(shown, sizeof shown, "%lld", (long long)start);
  if (op == F_GETLK)
    sys_line("fcntl(%s, F_GETLK, %s, %s, %lld) -> l_type=%s  [%s]", tag,
             lk_name(want), shown, (long long)len, lk_name(lk->l_type), what);
  else if (rc == 0)
    sys_line("fcntl(%s, F_SETLK, %s, %s, %lld) = 0  [%s]", tag, lk_name(want),
             shown, (long long)len, what);
  else
    sys_line("fcntl(%s, F_SETLK, %s, %s, %lld) = -1 %s  [%s]", tag,
             lk_name(want), shown, (long long)len,
             err == EAGAIN ? "EAGAIN" : err == EACCES ? "EACCES" : "other",
             what);
  errno = err;
  return rc;
}

static int hook_open(const char *path, int flags, int mode) {
  int exists = access(path, F_OK) == 0;
  int fd = ((int (*)(const char *, int, int))real_open)(path, flags, mode);
  const char *b = base_name(path);
  if (strncmp(b, "shop.db", 7) == 0)
    sys_line("open(%s)%s", b, exists ? "" : " created the file");
  return fd;
}

static int hook_ftruncate(int fd, off_t size) {
  int rc = ((int (*)(int, off_t))real_ftruncate)(fd, size);
  sys_line("ftruncate(%s, %lld) = %d", fd_tag(fd), (long long)size, rc);
  return rc;
}

static int hook_unlink(const char *path) {
  int rc = ((int (*)(const char *))real_unlink)(path);
  sys_line("unlink(%s) = %d", base_name(path), rc);
  return rc;
}

/* ---------- VFS shim "shim" over "unix" ---------- */
typedef struct shim_file {
  sqlite3_file base;
  sqlite3_file *real;
  const char *tag;
} shim_file;

static sqlite3_vfs *unix_vfs;
static sqlite3_vfs shim_vfs;
static sqlite3_io_methods shim_io;
#define REAL(f) (((shim_file *)(f))->real)
#define TAG(f) (((shim_file *)(f))->tag)

static const char *lock_names[] = {"NONE", "SHARED", "RESERVED", "PENDING",
                                   "EXCLUSIVE"};

static const char *rc_name(int rc) {
  switch (rc) {
    case SQLITE_OK: return "OK";
    case SQLITE_BUSY: return "SQLITE_BUSY";
    case SQLITE_BUSY_SNAPSHOT: return "SQLITE_BUSY_SNAPSHOT";
    case SQLITE_BUSY_RECOVERY: return "SQLITE_BUSY_RECOVERY";
    case SQLITE_LOCKED: return "SQLITE_LOCKED";
    default: return "other";
  }
}

static int s_close(sqlite3_file *f) {
  vfs_enter();
  int rc = REAL(f)->pMethods->xClose(REAL(f));
  vfs_leave("xClose(%s) = %d", TAG(f), rc);
  return rc;
}
static int s_read(sqlite3_file *f, void *b, int n, sqlite3_int64 o) {
  return REAL(f)->pMethods->xRead(REAL(f), b, n, o);
}
static int s_write(sqlite3_file *f, const void *b, int n, sqlite3_int64 o) {
  return REAL(f)->pMethods->xWrite(REAL(f), b, n, o);
}
static int s_truncate(sqlite3_file *f, sqlite3_int64 s) {
  return REAL(f)->pMethods->xTruncate(REAL(f), s);
}
static int s_sync(sqlite3_file *f, int fl) {
  return REAL(f)->pMethods->xSync(REAL(f), fl);
}
static int s_size(sqlite3_file *f, sqlite3_int64 *s) {
  return REAL(f)->pMethods->xFileSize(REAL(f), s);
}
static int s_lock(sqlite3_file *f, int lvl) {
  vfs_enter();
  int rc = REAL(f)->pMethods->xLock(REAL(f), lvl);
  vfs_leave("xLock(%s, %s) = %d %s", TAG(f), lock_names[lvl], rc, rc_name(rc));
  return rc;
}
static int s_unlock(sqlite3_file *f, int lvl) {
  vfs_enter();
  int rc = REAL(f)->pMethods->xUnlock(REAL(f), lvl);
  vfs_leave("xUnlock(%s, %s) = %d", TAG(f), lock_names[lvl], rc);
  return rc;
}
static int s_check(sqlite3_file *f, int *r) {
  return REAL(f)->pMethods->xCheckReservedLock(REAL(f), r);
}
static int s_fcntl(sqlite3_file *f, int op, void *a) {
  return REAL(f)->pMethods->xFileControl(REAL(f), op, a);
}
static int s_sector(sqlite3_file *f) {
  return REAL(f)->pMethods->xSectorSize(REAL(f));
}
static int s_dev(sqlite3_file *f) {
  return REAL(f)->pMethods->xDeviceCharacteristics(REAL(f));
}
static int s_shm_map(sqlite3_file *f, int pg, int sz, int ext,
                     void volatile **pp) {
  vfs_enter();
  int rc = REAL(f)->pMethods->xShmMap(REAL(f), pg, sz, ext, pp);
  vfs_leave("xShmMap(region %d, extend=%d) = %d", pg, ext, rc);
  return rc;
}
static int s_shm_lock(sqlite3_file *f, int ofst, int n, int flags) {
  char slots[96] = "";
  for (int i = ofst; i < ofst + n; i++) {
    size_t l = strlen(slots);
    snprintf(slots + l, sizeof slots - l, "%s%s", l ? "+" : "",
             slot_names[i]);
  }
  vfs_enter();
  int rc = REAL(f)->pMethods->xShmLock(REAL(f), ofst, n, flags);
  vfs_leave("xShmLock(%s, %s %s) = %d %s", slots,
            (flags & SQLITE_SHM_LOCK) ? "LOCK" : "UNLOCK",
            (flags & SQLITE_SHM_EXCLUSIVE) ? "EXCLUSIVE" : "SHARED", rc,
            rc_name(rc));
  return rc;
}
static void s_shm_barrier(sqlite3_file *f) {
  REAL(f)->pMethods->xShmBarrier(REAL(f));
}
static int s_shm_unmap(sqlite3_file *f, int del) {
  vfs_enter();
  int rc = REAL(f)->pMethods->xShmUnmap(REAL(f), del);
  vfs_leave("xShmUnmap(delete=%d) = %d", del, rc);
  return rc;
}
static int s_fetch(sqlite3_file *f, sqlite3_int64 o, int n, void **pp) {
  return REAL(f)->pMethods->xFetch(REAL(f), o, n, pp);
}
static int s_unfetch(sqlite3_file *f, sqlite3_int64 o, void *p) {
  return REAL(f)->pMethods->xUnfetch(REAL(f), o, p);
}

static int s_open(sqlite3_vfs *v, sqlite3_filename name, sqlite3_file *f,
                  int flags, int *out_flags) {
  shim_file *p = (shim_file *)f;
  p->real = (sqlite3_file *)&p[1];
  p->tag = (flags & SQLITE_OPEN_MAIN_DB) ? "db"
           : (flags & SQLITE_OPEN_WAL)   ? "wal"
                                         : "other";
  int rc = unix_vfs->xOpen(unix_vfs, name, p->real, flags, out_flags);
  p->base.pMethods = p->real->pMethods ? &shim_io : 0;
  return rc;
}

static void install_probes(void) {
  unix_vfs = sqlite3_vfs_find("unix");
  real_fcntl = unix_vfs->xGetSystemCall(unix_vfs, "fcntl");
  real_open = unix_vfs->xGetSystemCall(unix_vfs, "open");
  real_ftruncate = unix_vfs->xGetSystemCall(unix_vfs, "ftruncate");
  real_unlink = unix_vfs->xGetSystemCall(unix_vfs, "unlink");
  unix_vfs->xSetSystemCall(unix_vfs, "fcntl", (sqlite3_syscall_ptr)hook_fcntl);
  unix_vfs->xSetSystemCall(unix_vfs, "open", (sqlite3_syscall_ptr)hook_open);
  unix_vfs->xSetSystemCall(unix_vfs, "ftruncate",
                           (sqlite3_syscall_ptr)hook_ftruncate);
  unix_vfs->xSetSystemCall(unix_vfs, "unlink",
                           (sqlite3_syscall_ptr)hook_unlink);
  shim_io = (sqlite3_io_methods){3, s_close, s_read, s_write, s_truncate,
                                 s_sync, s_size, s_lock, s_unlock, s_check,
                                 s_fcntl, s_sector, s_dev, s_shm_map,
                                 s_shm_lock, s_shm_barrier, s_shm_unmap,
                                 s_fetch, s_unfetch};
  shim_vfs = *unix_vfs;
  shim_vfs.zName = "shim";
  shim_vfs.pNext = 0;
  shim_vfs.szOsFile = sizeof(shim_file) + unix_vfs->szOsFile;
  shim_vfs.xOpen = s_open;
  sqlite3_vfs_register(&shim_vfs, 0);
}

/* ---------- a role process: W or R ---------- */
typedef struct reply {
  char kind;  /* 'D' statement done, 'B' busy handler called once */
  int rc, ext, calls;
  double ms;
} reply;

static int rep_fd;           /* role -> parent */
static int n_busy;           /* busy handler calls in this statement */
static int notify_busy;      /* send 'B' on the first busy handler call */

/* The default busy handler (main.c), counted. */
static int count_busy(void *arg, int count) {
  n_busy++;
  if (notify_busy && count == 0) {
    reply r = {'B', 0, 0, 0, 0};
    fflush(stdout);
    if (write(rep_fd, &r, sizeof r) != sizeof r) exit(2);
  }
  return sqliteDefaultBusyCallback(arg, count);
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int lock_state(sqlite3 *db) {
  int lvl = -1;
  sqlite3_file_control(db, "main", SQLITE_FCNTL_LOCKSTATE, &lvl);
  return lvl;
}

static reply run_sql(sqlite3 *db, const char *sql) {
  int verbose = tracing;
  reply r = {'D', 0, 0, 0, 0};
  sqlite3_stmt *st = 0;
  char rows[256] = "";
  n_busy = 0;
  if (verbose) out("> %s", sql);
  double t0 = now_ms();
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, 0);
  if (rc == SQLITE_OK) {
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
      size_t l = strlen(rows);
      snprintf(rows + l, sizeof rows - l, "%s", l ? "; " : "");
      for (int i = 0; i < sqlite3_column_count(st); i++) {
        l = strlen(rows);
        snprintf(rows + l, sizeof rows - l, "%s%s", i ? "|" : "",
                 (const char *)sqlite3_column_text(st, i));
      }
    }
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
  }
  r.ext = sqlite3_extended_errcode(db);
  sqlite3_finalize(st);
  r.ms = now_ms() - t0;
  r.rc = rc;
  r.calls = n_busy;
  if (rc == SQLITE_OK) r.ext = 0;
  if (verbose) {
    int lvl = lock_state(db);
    out("< rc=%d %s ext=%d %s, LOCKSTATE=%d %s%s%s", rc, rc_name(rc), r.ext,
        rc_name(r.ext), lvl, lock_names[lvl], rows[0] ? ", rows: " : "",
        rows);
  }
  return r;
}

/* Commands: "O" open, "S<sql>" run, "A<sql>" run and report the first busy
 * handler call, "H<ms>" busy timeout, "C" close, "T1"/"T0" trace on/off,
 * "Q" quit. One command per line. */
static void role_loop(char name, int cmd_fd, int out_fd, int trace_on) {
  sqlite3 *db = 0;
  char line[512];
  me = name;
  rep_fd = out_fd;
  tracing = trace_on;
  for (;;) {
    size_t n = 0;
    char c;
    while (read(cmd_fd, &c, 1) == 1 && c != '\n')
      if (n < sizeof line - 1) line[n++] = c;
    line[n] = 0;
    reply r = {'D', 0, 0, 0, 0};
    if (n == 0 || line[0] == 'Q') break;
    if (line[0] == 'O') {
      if (tracing) out("> sqlite3_open_v2(shop.db)");
      r.rc = sqlite3_open_v2("shop.db", &db, SQLITE_OPEN_READWRITE, "shim");
      sqlite3_busy_handler(db, count_busy, db);
      db->busyTimeout = 2000;  /* the schedule of sqlite3_busy_timeout(2000) */
      if (tracing) out("< rc=%d", r.rc);
    } else if (line[0] == 'S' || line[0] == 'A') {
      notify_busy = line[0] == 'A';
      r = run_sql(db, line + 1);
      notify_busy = 0;
    } else if (line[0] == 'H') {
      db->busyTimeout = atoi(line + 1);
    } else if (line[0] == 'T') {
      tracing = line[1] == '1';
    } else if (line[0] == 'C') {
      if (tracing) out("> sqlite3_close()");
      r.rc = sqlite3_close(db);
      if (tracing) out("< rc=%d", r.rc);
      db = 0;
    }
    fflush(stdout);
    if (write(out_fd, &r, sizeof r) != sizeof r) exit(2);
  }
  fflush(stdout);
  _exit(0);
}

typedef struct role {
  char name;
  pid_t pid;
  int cmd, rep;
} role;

static role spawn(char name, int trace_on) {
  int c[2], r[2];
  role ro = {name, 0, 0, 0};
  if (pipe(c) || pipe(r)) exit(1);
  fflush(stdout);
  ro.pid = fork();
  if (ro.pid == 0) {
    close(c[1]);
    close(r[0]);
    role_loop(name, c[0], r[1], trace_on);
  }
  close(c[0]);
  close(r[1]);
  ro.cmd = c[1];
  ro.rep = r[0];
  return ro;
}

static void post(role *ro, const char *cmd) {
  char buf[600];
  int n = snprintf(buf, sizeof buf, "%s\n", cmd);
  if (write(ro->cmd, buf, n) != n) exit(1);
}

static reply wait_reply(role *ro) {
  reply r;
  if (read(ro->rep, &r, sizeof r) != sizeof r) exit(1);
  return r;
}

static reply ask(role *ro, const char *cmd) {
  post(ro, cmd);
  return wait_reply(ro);
}

static void finish(role *ro) {
  post(ro, "Q");
  waitpid(ro->pid, 0, 0);
  close(ro->cmd);
  close(ro->rep);
}

/* ---------- parent: setup, /proc/locks, ls ---------- */
static role *all_roles[4];
static int n_roles;

static void setup(void) {
  sqlite3 *db;
  unlink("shop.db");
  unlink("shop.db-wal");
  unlink("shop.db-shm");
  if (sqlite3_open("shop.db", &db) != SQLITE_OK) exit(1);
  int rc = sqlite3_exec(
      db,
      "PRAGMA journal_mode=WAL;"
      "CREATE TABLE orders(id INTEGER PRIMARY KEY, customer TEXT,"
      " amount INTEGER);"
      "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n"
      " WHERE i<200)"
      " INSERT INTO orders(customer, amount)"
      " SELECT CASE i%4 WHEN 0 THEN 'Minh' WHEN 1 THEN 'Hoa'"
      " WHEN 2 THEN 'Tuan' ELSE 'Lan' END, 10+(i*37)%490 FROM n;",
      0, 0, 0);
  if (rc != SQLITE_OK) exit(1);
  sqlite3_close(db);
}

static char role_of(int pid) {
  for (int i = 0; i < n_roles; i++)
    if (all_roles[i]->pid == pid) return all_roles[i]->name;
  return '?';
}

typedef struct lk_row {
  char who;
  const char *file;
  char type[16];
  long long start;
  char end[24];
} lk_row;

static int cmp_lk(const void *a, const void *b) {
  const lk_row *x = a, *y = b;
  int c = strcmp(x->file, y->file);
  if (c) return c;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  return x->who - y->who;
}

static void show_locks(const char *label) {
  struct stat sd, ss;
  int have_db = stat("shop.db", &sd) == 0;
  int have_shm = stat("shop.db-shm", &ss) == 0;
  FILE *f = fopen("/proc/locks", "r");
  char line[256];
  lk_row rows[64];
  int n = 0;
  printf("P == /proc/locks: %s\n", label);
  while (f && fgets(line, sizeof line, f) && n < 64) {
    char kind[16], adv[16], type[16], end[24];
    unsigned maj, mnr;
    unsigned long ino;
    long long start;
    int pid;
    if (strstr(line, "->")) continue;
    if (sscanf(line, "%*d: %15s %15s %15s %d %x:%x:%lu %lld %23s", kind, adv,
               type, &pid, &maj, &mnr, &ino, &start, end) != 9)
      continue;
    const char *file = 0;
    if (have_db && ino == sd.st_ino && maj == major(sd.st_dev) &&
        mnr == minor(sd.st_dev))
      file = "db";
    if (have_shm && ino == ss.st_ino && maj == major(ss.st_dev) &&
        mnr == minor(ss.st_dev))
      file = "shm";
    if (!file) continue;
    lk_row *r = &rows[n++];
    r->who = role_of(pid);
    r->file = file;
    snprintf(r->type, sizeof r->type, "%s", type);
    r->start = start;
    snprintf(r->end, sizeof r->end, "%s", end);
  }
  if (f) fclose(f);
  qsort(rows, n, sizeof rows[0], cmp_lk);
  for (int i = 0; i < n; i++)
    printf("P    %c %-3s %-5s %lld-%s\n", rows[i].who, rows[i].file,
           rows[i].type, rows[i].start, rows[i].end);
  if (n == 0) printf("P    (none)\n");
}

static int cmp_str(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static void show_files(const char *label) {
  DIR *d = opendir(".");
  struct dirent *e;
  char *names[16];
  int n = 0;
  while (d && (e = readdir(d)) && n < 16)
    if (strncmp(e->d_name, "shop.db", 7) == 0) names[n++] = strdup(e->d_name);
  if (d) closedir(d);
  qsort(names, n, sizeof names[0], cmp_str);
  printf("P == files: %s:", label);
  for (int i = 0; i < n; i++) {
    struct stat st;
    stat(names[i], &st);
    printf(" %s (%lld B)", names[i], (long long)st.st_size);
    free(names[i]);
  }
  printf("\n");
}

/* A new connection in P reads the table after the last close. */
static void count_rows(void) {
  sqlite3 *db;
  sqlite3_stmt *st;
  sqlite3_open("shop.db", &db);
  sqlite3_prepare_v2(db, "SELECT count(*) FROM orders", -1, &st, 0);
  sqlite3_step(st);
  printf("P == rows in orders, read by a new connection: %d\n",
         sqlite3_column_int(st, 0));
  sqlite3_finalize(st);
  sqlite3_close(db);
}

static void step(const char *text) {
  printf("P == %s\n", text);
  fflush(stdout);
}

static void start_roles(role *w, role *r, int trace_on) {
  *w = spawn('W', trace_on);
  *r = spawn('R', trace_on);
  n_roles = 0;
  all_roles[n_roles++] = w;
  all_roles[n_roles++] = r;
}

/* ---------- the experiments ---------- */
#define SEL "SELECT count(*), sum(amount) FROM orders"
#define INS "INSERT INTO orders(customer, amount) VALUES ('Minh', 250)"
#define UPD "UPDATE orders SET amount = amount + 10 WHERE id = 7"

static void steady(void) {
  role w, r;
  setup();
  show_files("after setup (the setup connection closed)");
  start_roles(&w, &r, 1);
  step("W opens and reads for the first time");
  ask(&w, "O");
  ask(&w, "S" SEL);
  step("R opens and reads for the first time");
  ask(&r, "O");
  ask(&r, "S" SEL);
  show_files("both open");
  show_locks("W and R idle");
  step("W autocommit INSERT (puts frames in the WAL)");
  ask(&w, "S" INS);
  step("R starts a read transaction");
  ask(&r, "SBEGIN");
  ask(&r, "S" SEL);
  show_locks("R inside its read transaction");
  step("W BEGIN IMMEDIATE");
  ask(&w, "SBEGIN IMMEDIATE");
  show_locks("W holds the write lock, R still reading");
  step("W INSERT and COMMIT");
  ask(&w, "S" INS);
  ask(&w, "SCOMMIT");
  show_locks("after W COMMIT");
  step("W checkpoints while R keeps its old snapshot");
  ask(&w, "SPRAGMA wal_checkpoint(PASSIVE)");
  show_files("after the first checkpoint");
  step("R ends its read transaction, W checkpoints again");
  ask(&r, "SCOMMIT");
  ask(&w, "SPRAGMA wal_checkpoint(PASSIVE)");
  show_locks("W and R idle again");
  finish(&w);
  finish(&r);
}

static void begin_excl(void) {
  role w, r;
  setup();
  start_roles(&w, &r, 0);
  step("W and R open and read once (not traced)");
  ask(&w, "O");
  ask(&r, "O");
  ask(&w, "S" SEL);
  ask(&r, "S" SEL);
  ask(&w, "T1");
  ask(&r, "T1");
  step("W BEGIN EXCLUSIVE");
  ask(&w, "SBEGIN EXCLUSIVE");
  show_locks("W inside BEGIN EXCLUSIVE");
  step("R reads while W is inside BEGIN EXCLUSIVE");
  ask(&r, "S" SEL);
  step("W INSERT and COMMIT");
  ask(&w, "S" INS);
  ask(&w, "SCOMMIT");
  finish(&w);
  finish(&r);
}

static void close_case(int writer_last) {
  role w, r;
  setup();
  start_roles(&w, &r, 0);
  step("W and R open and read, W inserts one row (not traced)");
  ask(&w, "O");
  ask(&r, "O");
  ask(&w, "S" SEL);
  ask(&r, "S" SEL);
  ask(&w, "S" INS);
  ask(&w, "T1");
  ask(&r, "T1");
  show_files("W and R open, one transaction in the WAL");
  if (writer_last) {
    step("R closes first");
    ask(&r, "C");
    show_files("after R closed");
    step("W closes last");
    ask(&w, "C");
    show_files("after W closed");
    count_rows();
  } else {
    step("W closes while R is still open");
    ask(&w, "C");
    show_files("after W closed");
    show_locks("only R open");
    step("R closes last");
    ask(&r, "C");
    show_files("after R closed");
    count_rows();
  }
  finish(&w);
  finish(&r);
}

static void close_runs(void) {
  printf("P ==== run A: R closes, then W closes\n");
  close_case(1);
  printf("P ==== run B: W closes while R is open, then R closes\n");
  close_case(0);
}

static int cmp_dbl(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

static void summary(const char *what, double *ms, int n) {
  qsort(ms, n, sizeof ms[0], cmp_dbl);
  printf("P    %s: median %.2f ms, min %.2f ms, max %.2f ms (%d runs)\n", what,
         ms[n / 2], ms[0], ms[n - 1], n);
}

#define RUNS 5

static void snapshot(void) {
  double ms[RUNS];
  role w, r;
  reply x, y;

  printf("P ==== case i: R BEGIN; SELECT. W autocommit INSERT. R UPDATE\n");
  for (int i = 0; i < RUNS; i++) {
    setup();
    start_roles(&w, &r, 0);
    ask(&w, "O");
    ask(&r, "O");
    ask(&w, "S" SEL);
    ask(&r, "SBEGIN");
    ask(&r, "S" SEL);
    ask(&w, "S" INS);
    if (i == 0) ask(&r, "T1");  /* trace R's UPDATE in run 1 */
    x = ask(&r, "S" UPD);
    ask(&r, "T0");
    ask(&r, "SROLLBACK");
    y = ask(&r, "S" UPD);
    printf("P    run %d: R UPDATE rc=%d ext=%d %s, busy handler calls=%d,"
           " %.2f ms; after ROLLBACK, retry rc=%d\n",
           i + 1, x.rc, x.ext, rc_name(x.ext), x.calls, x.ms, y.rc);
    ms[i] = x.ms;
    finish(&w);
    finish(&r);
  }
  summary("case i UPDATE time", ms, RUNS);

  printf("P ==== case ii: R BEGIN; SELECT. W BEGIN IMMEDIATE. R UPDATE\n");
  for (int i = 0; i < RUNS; i++) {
    setup();
    start_roles(&w, &r, 0);
    ask(&w, "O");
    ask(&r, "O");
    ask(&w, "S" SEL);
    ask(&r, "SBEGIN");
    ask(&r, "S" SEL);
    ask(&w, "SBEGIN IMMEDIATE");
    if (i == 0) ask(&r, "T1");
    x = ask(&r, "S" UPD);
    ask(&r, "T0");
    ask(&w, "SCOMMIT");
    y = ask(&r, "S" UPD);
    printf("P    run %d: R UPDATE rc=%d ext=%d %s, busy handler calls=%d,"
           " %.2f ms; after W COMMIT, same txn retry rc=%d ext=%d\n",
           i + 1, x.rc, x.ext, rc_name(x.ext), x.calls, x.ms, y.rc, y.ext);
    ms[i] = x.ms;
    ask(&r, "SROLLBACK");
    finish(&w);
    finish(&r);
  }
  summary("case ii UPDATE time", ms, RUNS);

  printf("P ==== case iii: W BEGIN IMMEDIATE; INSERT. R autocommit UPDATE;"
         " W COMMITs after R's first busy handler call\n");
  for (int i = 0; i < RUNS; i++) {
    setup();
    start_roles(&w, &r, 0);
    ask(&w, "O");
    ask(&r, "O");
    ask(&w, "S" SEL);
    ask(&r, "S" SEL);
    ask(&w, "SBEGIN IMMEDIATE");
    ask(&w, "S" INS);
    if (i == 0) ask(&r, "T1");
    post(&r, "A" UPD);
    x = wait_reply(&r);
    char first = x.kind;
    reply c = ask(&w, "SCOMMIT");
    if (first == 'B') x = wait_reply(&r);
    ask(&r, "T0");
    printf("P    run %d: first reply from R '%c'; W COMMIT %.2f ms; R UPDATE"
           " rc=%d ext=%d, busy handler calls=%d, %.2f ms\n",
           i + 1, first, c.ms, x.rc, x.ext, x.calls, x.ms);
    ms[i] = x.ms;
    finish(&w);
    finish(&r);
  }
  summary("case iii UPDATE time", ms, RUNS);
}

static void lockmode(void) {
  role w, r;
  double ms[RUNS];
  setup();
  start_roles(&w, &r, 1);
  step("W sets locking_mode=EXCLUSIVE before the first access, then reads");
  ask(&w, "O");
  ask(&w, "SPRAGMA locking_mode=EXCLUSIVE");
  ask(&w, "S" SEL);
  ask(&w, "S" INS);
  show_files("W open in exclusive locking mode");
  show_locks("W idle");
  step("R opens and reads once with busy timeout 0 (traced)");
  ask(&r, "O");
  ask(&r, "H0");
  reply z = ask(&r, "S" SEL);
  printf("P    R SELECT: rc=%d %s, busy handler calls=%d\n", z.rc,
         rc_name(z.rc), z.calls);
  step("R reads 5 times with busy timeout 2000 ms (not traced)");
  ask(&r, "T0");
  ask(&r, "H2000");
  for (int i = 0; i < RUNS; i++) {
    reply x = ask(&r, "S" SEL);
    ms[i] = x.ms;
    printf("P    R SELECT %d: rc=%d %s, busy handler calls=%d, %.1f ms\n",
           i + 1, x.rc, rc_name(x.rc), x.calls, x.ms);
  }
  summary("R SELECT time", ms, RUNS);
  step("W closes");
  ask(&w, "C");
  show_files("after W closed");
  count_rows();
  finish(&w);
  finish(&r);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  install_probes();
  const char *mode = argc > 1 ? argv[1] : "";
  if (strcmp(mode, "steady") == 0) steady();
  else if (strcmp(mode, "begin_excl") == 0) begin_excl();
  else if (strcmp(mode, "close") == 0) close_runs();
  else if (strcmp(mode, "snapshot") == 0) snapshot();
  else if (strcmp(mode, "lockmode") == 0) lockmode();
  else {
    fprintf(stderr, "usage: ./wal steady|begin_excl|close|snapshot|lockmode\n");
    return 1;
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 wal.c -lm -o wal && ./wal steady
# -> P == files: after setup (the setup connection closed): shop.db (8192 B)
# -> P == W opens and reads for the first time
# -> W > sqlite3_open_v2(shop.db)
# -> W       open(shop.db)
# -> W < rc=0
# -> W > SELECT count(*), sum(amount) FROM orders
# -> W     xLock(db, SHARED) = 0 OK
# -> W         fcntl(db, F_SETLK, RDLCK, 0x40000000, 1) = 0  [PENDING]
# -> W         fcntl(db, F_SETLK, RDLCK, 0x40000002, 510) = 0  [SHARED range]
# -> W         fcntl(db, F_SETLK, UNLCK, 0x40000000, 1) = 0  [PENDING]
# -> W       open(shop.db-wal) created the file
# -> W     xShmMap(region 0, extend=0) = 0
# -> W         open(shop.db-shm) created the file
# -> W         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=UNLCK  [DMS]
# -> W         fcntl(shm, F_SETLK, WRLCK, 128, 1) = 0  [DMS]
# -> W         ftruncate(shm, 3) = 0
# -> W         fcntl(shm, F_SETLK, RDLCK, 128, 1) = 0  [DMS]
# -> W     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> W     xShmMap(region 0, extend=2) = 0
# -> W     xShmLock(CKPT+RECOVER, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 121, 2) = 0  [CKPT+RECOVER]
# -> W     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ2, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 125, 1) = 0  [READ2]
# -> W     xShmLock(READ2, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 125, 1) = 0  [READ2]
# -> W     xShmLock(READ3, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 126, 1) = 0  [READ3]
# -> W     xShmLock(READ3, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 126, 1) = 0  [READ3]
# -> W     xShmLock(READ4, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 127, 1) = 0  [READ4]
# -> W     xShmLock(READ4, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 127, 1) = 0  [READ4]
# -> W     xShmLock(CKPT+RECOVER, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 121, 2) = 0  [CKPT+RECOVER]
# -> W     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> W     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 200|50390
# -> P == R opens and reads for the first time
# -> R > sqlite3_open_v2(shop.db)
# -> R       open(shop.db)
# -> R < rc=0
# -> R > SELECT count(*), sum(amount) FROM orders
# -> R     xLock(db, SHARED) = 0 OK
# -> R         fcntl(db, F_SETLK, RDLCK, 0x40000000, 1) = 0  [PENDING]
# -> R         fcntl(db, F_SETLK, RDLCK, 0x40000002, 510) = 0  [SHARED range]
# -> R         fcntl(db, F_SETLK, UNLCK, 0x40000000, 1) = 0  [PENDING]
# -> R       open(shop.db-wal)
# -> R     xShmMap(region 0, extend=0) = 0
# -> R         open(shop.db-shm)
# -> R         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=RDLCK  [DMS]
# -> R         fcntl(shm, F_SETLK, RDLCK, 128, 1) = 0  [DMS]
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 200|50390
# -> P == files: both open: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (0 B)
# -> P == /proc/locks: W and R idle
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
# -> P == W autocommit INSERT (puts frames in the WAL)
# -> W > INSERT INTO orders(customer, amount) VALUES ('Minh', 250)
# -> W     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> W     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> W     xShmLock(READ1, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> P == R starts a read transaction
# -> R > BEGIN
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> R > SELECT count(*), sum(amount) FROM orders
# -> R     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> R     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> R     xShmLock(READ1, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 124, 1) = 0  [READ1]
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 201|50640
# -> P == /proc/locks: R inside its read transaction
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    R shm READ  124-124
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
# -> P == W BEGIN IMMEDIATE
# -> W > BEGIN IMMEDIATE
# -> W     xShmLock(READ1, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> P == /proc/locks: W holds the write lock, R still reading
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    W shm WRITE 120-120
# -> P    R shm READ  124-124
# -> P    W shm READ  124-124
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
# -> P == W INSERT and COMMIT
# -> W > INSERT INTO orders(customer, amount) VALUES ('Minh', 250)
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> W > COMMIT
# -> W     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> W     xShmLock(READ1, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> P == /proc/locks: after W COMMIT
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    R shm READ  124-124
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
# -> P == W checkpoints while R keeps its old snapshot
# -> W > PRAGMA wal_checkpoint(PASSIVE)
# -> W     xShmLock(CKPT, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 121, 1) = 0  [CKPT]
# -> W     xShmLock(READ1, LOCK EXCLUSIVE) = 5 SQLITE_BUSY
# -> W         fcntl(shm, F_SETLK, WRLCK, 124, 1) = -1 EAGAIN  [READ1]
# -> W     xShmLock(READ0, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ0, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(CKPT, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 121, 1) = 0  [CKPT]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 0|2|1
# -> P == files: after the first checkpoint: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (8272 B)
# -> P == R ends its read transaction, W checkpoints again
# -> R > COMMIT
# -> R     xShmLock(READ1, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> W > PRAGMA wal_checkpoint(PASSIVE)
# -> W     xShmLock(CKPT, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 121, 1) = 0  [CKPT]
# -> W     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ0, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 123, 1) = 0  [READ0]
# -> W       ftruncate(db, 8192) = 0
# -> W     xShmLock(READ0, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(CKPT, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 121, 1) = 0  [CKPT]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 0|2|2
# -> P == /proc/locks: W and R idle again
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
for i in 1 2 3 4 5; do ./wal steady | md5sum; done | sort | uniq -c
# ->       5 c9d1ba83484f84ff14d6f8bfbbfab4ed  -
./wal begin_excl
# -> P == W and R open and read once (not traced)
# -> P == W BEGIN EXCLUSIVE
# -> W > BEGIN EXCLUSIVE
# -> W     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> P == /proc/locks: W inside BEGIN EXCLUSIVE
# -> P    R db  READ  1073741826-1073742335
# -> P    W db  READ  1073741826-1073742335
# -> P    W shm WRITE 120-120
# -> P    W shm READ  123-123
# -> P    R shm READ  128-128
# -> P    W shm READ  128-128
# -> P == R reads while W is inside BEGIN EXCLUSIVE
# -> R > SELECT count(*), sum(amount) FROM orders
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED, rows: 200|50390
# -> P == W INSERT and COMMIT
# -> W > INSERT INTO orders(customer, amount) VALUES ('Minh', 250)
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> W > COMMIT
# -> W     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> W     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(READ1, LOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, RDLCK, 124, 1) = 0  [READ1]
# -> W     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> W     xShmLock(READ1, UNLOCK SHARED) = 0 OK
# -> W         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
for i in 1 2 3 4 5; do ./wal begin_excl | md5sum; done | sort | uniq -c
# ->       5 7cfc464dc09d8ddb3310c4c4e0f7315d  -
```

</details>

Các số suy ra (khoảng byte, kích thước file, tổng tiền, lịch của busy handler) được tính bằng chương trình dưới đây. Hằng số chép từ source 3.53.4.

<details>
<summary>Code</summary>

```bash
# Derived numbers for lab wal (SQLite 3.53.4 constants copied from the source)
cat > calc.py <<'EOF'
PENDING_BYTE, SHARED_SIZE, PAGE = 0x40000000, 510, 4096
print("SHARED range:", PENDING_BYTE + 2, "-", PENDING_BYTE + 2 + SHARED_SIZE - 1)
print("UNIX_SHM_BASE = (22+8)*4 =", (22 + 8) * 4, "; UNIX_SHM_DMS =", (22 + 8) * 4 + 8)
print("WALINDEX_PGSZ = 2*8192 + 4096*4 =", 2 * 8192 + 4096 * 4)
for f in (1, 2):
    print("WAL with", f, "frame(s) = 32 + %d*(24+4096) =" % f, 32 + f * (24 + PAGE))
print("db with 2 pages =", 2 * PAGE)
s = sum(10 + (i * 37) % 490 for i in range(1, 201))
print("sum(amount) of 200 rows =", s, "; after one INSERT of 250 =", s + 250)
delays = [1, 2, 5, 10, 15, 20, 25, 25, 25, 50, 50, 100]
totals = [0, 1, 3, 8, 18, 33, 53, 78, 103, 128, 178, 228]
def schedule(tmout):
    calls = slept = 0
    for c in range(100000):
        calls += 1
        if c < 12:
            delay, prior = delays[c], totals[c]
        else:
            delay, prior = delays[11], totals[11] + delays[11] * (c - 11)
        if prior + delay > tmout:
            delay = tmout - prior
            if delay <= 0:
                return calls, slept
        slept += delay
for t in (0, 2000):
    print("busy timeout %d ms: handler calls = %d, total sleep = %d ms" % ((t,) + schedule(t)))
print("sleep before the 4th attempt = 1+2+5 =", 1 + 2 + 5, "ms")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
python3 calc.py
# -> SHARED range: 1073741826 - 1073742335
# -> UNIX_SHM_BASE = (22+8)*4 = 120 ; UNIX_SHM_DMS = 128
# -> WALINDEX_PGSZ = 2*8192 + 4096*4 = 32768
# -> WAL with 1 frame(s) = 32 + 1*(24+4096) = 4152
# -> WAL with 2 frame(s) = 32 + 2*(24+4096) = 8272
# -> db with 2 pages = 8192
# -> sum(amount) of 200 rows = 50390 ; after one INSERT of 250 = 50640
# -> busy timeout 0 ms: handler calls = 1, total sleep = 0 ms
# -> busy timeout 2000 ms: handler calls = 30, total sleep = 2000 ms
# -> sleep before the 4th attempt = 1+2+5 = 8 ms
```

</details>

Trace đọc theo từng bước:

- **W mở và đọc lần đầu.** Mở connection chưa lấy lock nào. `SELECT` lấy SHARED trên file database bằng đúng ba lời gọi của mục 3.2. Lúc này pager chưa biết database ở WAL mode, nên đi nhánh của rollback journal ([`pager.c` dòng 5312-5318](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5312-L5318)). Btree đọc page 1, thấy byte 19 bằng 2, rồi mới mở WAL ([`btree.c` dòng 3341-3343](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3341-L3343)).
- **Byte DMS.** `-shm` vừa được tạo. `F_GETLK` trên byte 128 trả `UNLCK`, tức không process nào khác đang dùng `-shm`. W lấy write lock trên byte đó, cắt `-shm` còn 3 byte, rồi hạ về read lock ([`os_unix.c` dòng 4876-4913](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4876-L4913)). [wal.md mục 6](../../recovery/wal/wal.md#6-khôi-phục-sau-crash) giải thích bước cắt này.
- **Recovery.** Header wal-index toàn số 0, nên W dựng lại nó. W lấy write lock trên `WRITE`, rồi trên `CKPT` và `RECOVER` bằng một lời gọi dài 2 byte ([`wal.c` dòng 1406-1407](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1406-L1407)). Rồi nó lock và unlock lần lượt `READ1` tới `READ4` để ghi read mark ([`wal.c` dòng 1582-1591](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1582-L1591)). Tài liệu viết *"Read locks 1 through 4 are held exclusively when running recovery."* ([walformat mục 2.3.1](https://www.sqlite.org/walformat.html#how_the_various_locks_are_used)). Trace cho thấy bốn byte đó không bao giờ bị giữ cùng lúc.
- **Hai cặp `READ0`.** Cặp đầu là transaction đọc schema trong `sqlite3_prepare`, cặp sau là của chính `SELECT`. WAL đang rỗng, nên reader chọn `READ0` và chỉ đọc file database ([wal.md mục 3](../../recovery/wal/wal.md#3-reader-và-read-mark), bước 2). SHARED trên file database thì chỉ lấy một lần.
- **R mở và đọc lần đầu.** Cũng ba lời gọi SHARED trên file database. `F_GETLK` trên byte 128 trả `RDLCK`, vì W đang giữ. R chỉ lấy read lock trên DMS, không cắt file, không chạy recovery.
- **Lúc rảnh.** Mỗi process giữ đúng hai lock: read lock trên vùng S của `shop.db`, và read lock trên byte 128 của `-shm`. Câu lệnh kết thúc mà không có `xUnlock` nào trên file database. Nhánh WAL của `pager_unlock()` chỉ kết thúc transaction đọc trên WAL ([`pager.c` dòng 1863-1876](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1863-L1876)). `pagerUnlockDb()` còn có assert cấm về UNLOCKED ở WAL mode ([`pager.c` dòng 1138](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1138)).
- **W `INSERT` autocommit.** W lấy read lock trên `READ0` cho transaction đọc, rồi write lock trên `WRITE` ([`wal.c` dòng 3724](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3724)). Không có `xLock` nào trên file database. Nhánh WAL của `sqlite3PagerBegin()` chỉ xin lock `WRITE`, thay cho RESERVED của rollback journal ([`pager.c` dòng 5978-5995](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5978-L5995)). Trước khi ghi frame, `walRestartLog()` chuyển transaction đọc của W từ `READ0` sang `READ1` ([`wal.c` dòng 3902-3908](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3902-L3908), [wal.md mục 5](../../recovery/wal/wal.md#5-ghi-lại-log-từ-đầu)). Commit unlock `WRITE` rồi `READ1`. `LOCKSTATE` vẫn là 1 từ đầu tới cuối.
- **R mở transaction đọc.** `BEGIN` không lấy lock nào. `SELECT` thấy `mxFrame` là 1 mà mark của `READ1` vẫn là 0. R lấy write lock trên `READ1` để nâng mark lên 1, unlock, rồi lấy read lock ([`wal.c` dòng 3190-3212](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3190-L3212)). `/proc/locks` có thêm đúng một dòng `R shm READ  124-124`, giữ tới hết transaction.
- **W `BEGIN IMMEDIATE` khi R đang đọc.** W lấy read lock trên `READ1`, cùng byte với R, rồi write lock trên `WRITE`. `/proc/locks` có cả hai dòng `READ  124-124` của R và W cùng lúc. Hai dòng của `shop.db` không đổi, `LOCKSTATE` vẫn là 1. `INSERT` không có lời gọi lock nào. `COMMIT` chỉ unlock `WRITE` và `READ1`, và thành công trong lúc R còn giữ transaction đọc.
- **`BEGIN EXCLUSIVE`.** Chế độ `begin_excl` cho đúng các lời gọi của `BEGIN IMMEDIATE`: read lock trên `READ0` (WAL rỗng), write lock trên `WRITE`, `LOCKSTATE` 1. R vẫn đọc được trong lúc đó, và thấy 200 dòng. Nhánh WAL của `sqlite3PagerBegin()` không dùng tham số `exFlag`, khác nhánh rollback ở [`pager.c` dòng 6002-6005](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002-L6005). Tài liệu viết: *"EXCLUSIVE and IMMEDIATE are the same in WAL mode, but in other journaling modes, EXCLUSIVE prevents other database connections from reading the database while the transaction is underway."* ([lang_transaction mục 2.2](https://www.sqlite.org/lang_transaction.html#deferred_immediate_and_exclusive_transactions)).

Hai lần checkpoint `PASSIVE` cho thấy lock của checkpoint:

- **Lần 1, R còn đọc với mark 1, WAL có 2 frame.** W lấy write lock trên `CKPT` ([`wal.c` dòng 4342](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4342)). Mode `PASSIVE` không lấy `WRITE` ([`wal.c` dòng 4357-4358](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L4357-L4358)) và không gọi busy handler ([`wal.c` dòng 2224-2226](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2224-L2226)). Write lock trên `READ1` nhận `EAGAIN`, vì R đang đọc snapshot tới frame 1. Checkpoint vì thế chỉ chép tới frame 1 ([wal.md mục 4](../../recovery/wal/wal.md#4-checkpoint)).
- **Write lock trên `READ0`.** Checkpoint giữ nó trong lúc chép frame vào file database, rồi unlock ([`wal.c` dòng 2259-2260](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2259-L2260), [dòng 2342-2343](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2342-L2343)). Theo tài liệu, connection giữ read lock trên `READ0` *"expects to be able to ignore the WAL and read any content it wants from the main database"* ([walformat mục 2.3.1](https://www.sqlite.org/walformat.html#how_the_various_locks_are_used)). Checkpoint sắp đổi nội dung file database, nên phải chắc không còn reader như vậy. R đang ở `READ1`, nên lock này thành công.
- **Kết quả `0|2|1`.** `PRAGMA wal_checkpoint` trả ba cột. `busy` chỉ là 1 khi checkpoint `RESTART`, `FULL` hay `TRUNCATE` bị chặn. `log` là số page đã ghi vào `-wal`, còn `checkpointed` là số page đã chép về file database ([pragma](https://www.sqlite.org/pragma.html#pragma_wal_checkpoint)). Ở đây WAL có 2 page mà mới chép 1, nhưng `busy` vẫn là 0. Comment trong source nói rõ: *"Reset the return code so as not to report a checkpoint failure just because there are active readers."* ([`wal.c` dòng 2346-2350](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2346-L2350)). `-wal` vẫn dài 8272 byte, tức $32 + 2 \cdot (24 + 4096)$, hai frame.
- **Lần 2, sau khi R `COMMIT`.** R unlock `READ1`. Lần này write lock trên `READ1` thành công, rồi đến `READ0`. Checkpoint chép hết WAL, nên có thêm `ftruncate(db, 8192)` ([`wal.c` dòng 2328-2331](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2328-L2331)). Kết quả `0|2|2`, và `/proc/locks` về lại trạng thái rảnh.

Chạy thêm 5 lần, mỗi chế độ cho output giống nhau từng byte (md5 ở cuối Output).

Lab này có một connection trong mỗi process, nên mỗi `xShmLock` ra đúng một lời gọi `fcntl`. Nhiều connection trong một process thì dùng chung mảng đếm `aLock[]`, giống `unixInodeInfo` ở mục 4.2. Khi đó chỉ read lock đầu tiên trên một byte mới gọi `fcntl` ([`os_unix.c` dòng 5418-5423](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L5418-L5423)). Lab không đo ca này.

### 8.2. Lock trên file database

Mục 8.1 cho thấy SHARED trên file database được lấy một lần, ở lần đọc đầu, và giữ tới khi đóng connection. Tài liệu viết: *"All connections hold SQLITE_LOCK_SHARED continuously while attached to a WAL-mode database."* và *"This is different from rollback mode, where the SQLITE_LOCK_SHARED is released at the end of each transaction."* ([walformat mục 2.3.1](https://www.sqlite.org/walformat.html#how_the_various_locks_are_used)).

Theo cùng mục, EXCLUSIVE trên file database có hai việc: đổi journal mode vào hay ra khỏi WAL, và đóng connection. Lúc đóng, lấy được EXCLUSIVE nghĩa là *"it is the only connection to the database"*, nên connection đó checkpoint rồi xoá `-wal` và `-shm` (cùng mục). Lab chỉ đo việc thứ hai, với chế độ `close`. Ở run A, R đóng trước, W đóng sau cùng. Run B làm ngược lại. Sau connection cuối, P mở một connection mới để đếm số dòng.

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 wal.c -lm -o wal && ./wal close
# -> P ==== run A: R closes, then W closes
# -> P == W and R open and read, W inserts one row (not traced)
# -> P == files: W and R open, one transaction in the WAL: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (4152 B)
# -> P == R closes first
# -> R > sqlite3_close()
# -> R     xLock(db, EXCLUSIVE) = 5 SQLITE_BUSY
# -> R         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=RDLCK  [DMS]
# -> R     xShmUnmap(delete=0) = 0
# -> R     xClose(wal) = 0
# -> R     xUnlock(db, NONE) = 0
# -> R         fcntl(db, F_SETLK, UNLCK, 0, 0) = 0  [whole file]
# -> R     xClose(db) = 0
# -> R < rc=0
# -> P == files: after R closed: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (4152 B)
# -> P == W closes last
# -> W > sqlite3_close()
# -> W     xLock(db, EXCLUSIVE) = 0 OK
# -> W         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=UNLCK  [DMS]
# -> W         fcntl(db, F_SETLK, WRLCK, 0x40000002, 510) = 0  [SHARED range]
# -> W       ftruncate(db, 8192) = 0
# -> W     xShmUnmap(delete=1) = 0
# -> W         unlink(shop.db-shm) = 0
# -> W     xClose(wal) = 0
# -> W       unlink(shop.db-wal) = 0
# -> W     xUnlock(db, NONE) = 0
# -> W         fcntl(db, F_SETLK, UNLCK, 0x40000000, 2) = 0  [PENDING+RESERVED]
# -> W         fcntl(db, F_SETLK, UNLCK, 0, 0) = 0  [whole file]
# -> W     xClose(db) = 0
# -> W < rc=0
# -> P == files: after W closed: shop.db (8192 B)
# -> P == rows in orders, read by a new connection: 201
# -> P ==== run B: W closes while R is open, then R closes
# -> P == W and R open and read, W inserts one row (not traced)
# -> P == files: W and R open, one transaction in the WAL: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (4152 B)
# -> P == W closes while R is still open
# -> W > sqlite3_close()
# -> W     xLock(db, EXCLUSIVE) = 5 SQLITE_BUSY
# -> W         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=RDLCK  [DMS]
# -> W     xShmUnmap(delete=0) = 0
# -> W     xClose(wal) = 0
# -> W     xUnlock(db, NONE) = 0
# -> W         fcntl(db, F_SETLK, UNLCK, 0, 0) = 0  [whole file]
# -> W     xClose(db) = 0
# -> W < rc=0
# -> P == files: after W closed: shop.db (8192 B) shop.db-shm (32768 B) shop.db-wal (4152 B)
# -> P == /proc/locks: only R open
# -> P    R db  READ  1073741826-1073742335
# -> P    R shm READ  128-128
# -> P == R closes last
# -> R > sqlite3_close()
# -> R     xLock(db, EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_GETLK, WRLCK, 128, 1) -> l_type=UNLCK  [DMS]
# -> R         fcntl(db, F_SETLK, WRLCK, 0x40000002, 510) = 0  [SHARED range]
# -> R       ftruncate(db, 8192) = 0
# -> R     xShmUnmap(delete=1) = 0
# -> R         unlink(shop.db-shm) = 0
# -> R     xClose(wal) = 0
# -> R       unlink(shop.db-wal) = 0
# -> R     xUnlock(db, NONE) = 0
# -> R         fcntl(db, F_SETLK, UNLCK, 0x40000000, 2) = 0  [PENDING+RESERVED]
# -> R         fcntl(db, F_SETLK, UNLCK, 0, 0) = 0  [whole file]
# -> R     xClose(db) = 0
# -> R < rc=0
# -> P == files: after R closed: shop.db (8192 B)
# -> P == rows in orders, read by a new connection: 201
for i in 1 2 3 4 5; do ./wal close | md5sum; done | sort | uniq -c
# ->       5 736fcdab1d2b64ac15c73e4d1cb9a142  -
```

</details>

`sqlite3WalClose()` gọi thẳng `sqlite3OsLock()` để xin EXCLUSIVE, không qua busy handler ([`wal.c` dòng 2520-2536](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2520-L2536)). Output cho thấy hai đường:

- **Không phải connection cuối.** Ở run A, `xLock(db, EXCLUSIVE)` của R trả `SQLITE_BUSY`. Bên dưới chỉ có một `F_GETLK` trên byte DMS của `-shm`, trả `RDLCK`, và không có lời gọi nào trên `shop.db`. R bỏ map `-shm` với `delete=0`, đóng `-wal`, rồi unlock cả file database. Hai file `-wal` và `-shm` còn nguyên. `sqlite3_close()` vẫn trả 0, vì pager bỏ qua mã trả về của `sqlite3WalClose()` ([`pager.c` dòng 4240](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4240)).
- **Connection cuối.** W đóng sau R. `F_GETLK` trên DMS trả `UNLCK`, rồi một write lock trên vùng S. Không có pending byte, vì đây là đường SHARED lên thẳng EXCLUSIVE. Ở rollback journal, đường này chỉ dùng khi rollback hot journal (mục 2.2). Ở WAL mode, nó còn dùng lúc đóng connection và với `locking_mode=EXCLUSIVE` ở dưới. Checkpoint chạy mà không có `xShmLock` nào. `sqlite3WalClose()` đã chuyển WAL sang `WAL_EXCLUSIVE_MODE` ([`wal.c` dòng 2531-2532](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L2531-L2532)), và ở mode đó các hàm lock của WAL trả OK mà không gọi VFS ([`wal.c` dòng 1087](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1087), [dòng 1109](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1109)). Trong trace, dấu vết duy nhất của checkpoint là `ftruncate(db, 8192)`, vì đầu dò không in lời gọi ghi. Rồi W xoá `-shm`, xoá `-wal`, và sau cùng mới unlock file database.
- **Thứ tự unlock.** Tài liệu yêu cầu đúng thứ tự đó: *"The SQLITE_LOCK_EXCLUSIVE is not released until after both the WAL and WAL-index files have been deleted."* ([walformat mục 2.3.2](https://www.sqlite.org/walformat.html#operations_that_require_locks_and_which_locks_those_operations_use)). Connection mới đếm được 201 dòng, nên dòng W thêm đã được checkpoint vào file database trước khi `-wal` bị xoá.
- **Run B.** W đóng khi R còn mở thì đi đúng đường của R ở run A, và R đóng sau cùng thì đi đường của W. Sau khi W đóng, `/proc/locks` chỉ còn hai lock của R. Read lock của W trên DMS mất khi fd của `-shm` đóng, không cần `fcntl` unlock (mục 4.1).

Phép kiểm DMS nằm trong `unixLock()`, trước lời gọi `fcntl` trên vùng S ([`os_unix.c` dòng 2030-2041](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L2030-L2041)):

```c
  }else if( eFileLock==EXCLUSIVE_LOCK && pInode->nShared>1 ){
    /* We are trying for an exclusive lock but another thread in this
    ** same process is still holding a shared lock. */
    rc = SQLITE_BUSY;
  }else if( unixIsSharingShmNode(pFile) ){
    /* We are in WAL mode and attempting to delete the SHM and WAL
    ** files due to closing the connection or changing out of WAL mode,
    ** but another process still holds locks on the SHM file, thus
    ** indicating that database locks have been broken, perhaps due
    ** to a rogue close(open(dbFile)) or similar.
    */
    rc = SQLITE_BUSY;
```

`unixIsSharingShmNode()` hỏi kernel bằng `F_GETLK` trên byte 128, và trả true nếu process khác đang giữ lock trên đó ([`os_unix.c` dòng 4682-4694](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4682-L4694)). Comment của hàm nêu mục đích: nó *"adds extra robustness in cases where database file locks have been erroneously deleted in a WAL-mode database by doing close(open(DATABASE_PATHNAME)) or similar."* ([`os_unix.c` dòng 4667-4669](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L4667-L4669)). Hàm này có từ 3.51.0: [`os_unix.c` của 3.50.4](https://github.com/sqlite/sqlite/blob/version-3.50.4/src/os_unix.c) chưa có tên hàm, [bản 3.51.0](https://github.com/sqlite/sqlite/blob/version-3.51.0/src/os_unix.c) đã có. Đó là lớp phòng thủ mà mục 4.3 nhắc tới. Theo howtocorrupt, từ 3.51.0 SQLite *"implements additional defenses to try to avoid problems caused by locks that are broken by close()"* ([howtocorrupt mục 2.2](https://www.sqlite.org/howtocorrupt.html#posix_close_bug)).

Ở run A, phép kiểm này thừa. W còn read lock trên vùng S, nên write lock của R cũng sẽ bị từ chối. Phép kiểm có ích khi read lock của W đã mất do một `close()` ngoài SQLite như ở mục 4.3. Lời gọi `close()` đó chỉ bỏ lock trên `shop.db`, còn read lock của W trên DMS nằm ở file `-shm`. Không có phép kiểm, write lock của R sẽ thành công, và R sẽ checkpoint rồi xoá `-wal`, `-shm` trong lúc W còn dùng. Lab không chạy ca `close()` ngoài SQLite ở WAL mode. Nó chỉ cho thấy phép kiểm chạy trước mọi lời gọi trên `shop.db`.

`locking_mode=EXCLUSIVE` đổi hẳn cách dùng lock ở WAL mode. Tài liệu viết: *"If EXCLUSIVE locking mode is set prior to the first WAL-mode database access, then SQLite never attempts to call any of the shared-memory methods and hence no shared-memory wal-index is ever created."* ([wal.html mục 8](https://www.sqlite.org/wal.html#use_of_wal_without_shared_memory)). Trong chế độ `lockmode`, W đặt pragma trước lần truy cập đầu, đọc, rồi thêm một dòng. R đọc một lần với busy timeout 0, rồi 5 lần với busy timeout 2000 ms.

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 wal.c -lm -o wal && ./wal lockmode
# -> P == W sets locking_mode=EXCLUSIVE before the first access, then reads
# -> W > sqlite3_open_v2(shop.db)
# -> W       open(shop.db)
# -> W < rc=0
# -> W > PRAGMA locking_mode=EXCLUSIVE
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=0 NONE, rows: exclusive
# -> W > SELECT count(*), sum(amount) FROM orders
# -> W     xLock(db, SHARED) = 0 OK
# -> W         fcntl(db, F_SETLK, RDLCK, 0x40000000, 1) = 0  [PENDING]
# -> W         fcntl(db, F_SETLK, RDLCK, 0x40000002, 510) = 0  [SHARED range]
# -> W         fcntl(db, F_SETLK, UNLCK, 0x40000000, 1) = 0  [PENDING]
# -> W     xLock(db, EXCLUSIVE) = 0 OK
# -> W         fcntl(db, F_SETLK, WRLCK, 0x40000002, 510) = 0  [SHARED range]
# -> W       open(shop.db-wal) created the file
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=4 EXCLUSIVE, rows: 200|50390
# -> W > INSERT INTO orders(customer, amount) VALUES ('Minh', 250)
# -> W < rc=0 OK ext=0 OK, LOCKSTATE=4 EXCLUSIVE
# -> P == files: W open in exclusive locking mode: shop.db (8192 B) shop.db-wal (4152 B)
# -> P == /proc/locks: W idle
# -> P    W db  WRITE 1073741826-1073742335
# -> P == R opens and reads once with busy timeout 0 (traced)
# -> R > sqlite3_open_v2(shop.db)
# -> R       open(shop.db)
# -> R < rc=0
# -> R > SELECT count(*), sum(amount) FROM orders
# -> R     xLock(db, SHARED) = 5 SQLITE_BUSY
# -> R         fcntl(db, F_SETLK, RDLCK, 0x40000000, 1) = 0  [PENDING]
# -> R         fcntl(db, F_SETLK, RDLCK, 0x40000002, 510) = -1 EAGAIN  [SHARED range]
# -> R         fcntl(db, F_SETLK, UNLCK, 0x40000000, 1) = 0  [PENDING]
# -> R     xUnlock(db, NONE) = 0
# -> R < rc=5 SQLITE_BUSY ext=5 SQLITE_BUSY, LOCKSTATE=0 NONE
# -> P    R SELECT: rc=5 SQLITE_BUSY, busy handler calls=1
# -> P == R reads 5 times with busy timeout 2000 ms (not traced)
# -> P    R SELECT 1: rc=5 SQLITE_BUSY, busy handler calls=30, 2003.4 ms
# -> P    R SELECT 2: rc=5 SQLITE_BUSY, busy handler calls=30, 2003.5 ms
# -> P    R SELECT 3: rc=5 SQLITE_BUSY, busy handler calls=30, 2003.3 ms
# -> P    R SELECT 4: rc=5 SQLITE_BUSY, busy handler calls=30, 2002.9 ms
# -> P    R SELECT 5: rc=5 SQLITE_BUSY, busy handler calls=30, 2003.9 ms
# -> P    R SELECT time: median 2003.37 ms, min 2002.85 ms, max 2003.94 ms (5 runs)
# -> P == W closes
# -> W > sqlite3_close()
# -> W     xLock(db, EXCLUSIVE) = 0 OK
# -> W       ftruncate(db, 8192) = 0
# -> W     xClose(wal) = 0
# -> W       unlink(shop.db-wal) = 0
# -> W     xUnlock(db, NONE) = 0
# -> W         fcntl(db, F_SETLK, UNLCK, 0x40000000, 2) = 0  [PENDING+RESERVED]
# -> W         fcntl(db, F_SETLK, UNLCK, 0, 0) = 0  [whole file]
# -> W     xClose(db) = 0
# -> W < rc=0
# -> P == files: after W closed: shop.db (8192 B)
# -> P == rows in orders, read by a new connection: 201
```

</details>

- **Pragma không đụng file.** Sau `PRAGMA locking_mode=EXCLUSIVE`, `LOCKSTATE` là 0 và không có lời gọi lock nào, như ở mục 5.4.
- **Đọc lần đầu đã lấy EXCLUSIVE.** `SELECT` lấy SHARED bằng ba lời gọi, rồi lên EXCLUSIVE bằng một write lock trên vùng S, trước khi mở `-wal`. Comment trong `pagerOpenWal()` nêu lý do: *"Take the exclusive lock now, before opening the WAL file, to make sure this is safe."* ([`pager.c` dòng 7633-7640](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7633-L7640)). Ở rollback journal, mục 5.4 đo được rằng lần đọc đầu chỉ giữ SHARED, và EXCLUSIVE chỉ đến ở lần ghi đầu.
- **Không có `-shm`.** Không có `xShmMap` hay `xShmLock` nào, và thư mục chỉ có `shop.db` cùng `shop.db-wal`. Wal-index nằm trong heap của process ([`wal.c` dòng 780-781](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L780-L781)). Comment trên các hàm lock của WAL viết: *"In locking_mode=EXCLUSIVE, all of these routines become no-ops."* ([`wal.c` dòng 1083](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L1083)). `/proc/locks` chỉ có một dòng, write lock của W trên vùng S.
- **R không đọc được.** `xLock(db, SHARED)` của R lấy được read lock trên pending byte, vì W không giữ byte đó. Read lock trên vùng S thì nhận `EAGAIN`. Với busy timeout 2000 ms, mỗi `SELECT` gọi busy handler 30 lần rồi trả `SQLITE_BUSY`, sau trung vị 2003.37 ms (min 2002.85, max 2003.94). Đó là lịch 30 lần gọi, 29 lần ngủ tổng 2000 ms của mục 6.3. Tài liệu viết: *"If another database connection has the database mode open in exclusive locking mode then all queries against the database will return SQLITE_BUSY."* ([wal.html mục 9](https://www.sqlite.org/wal.html#sometimes_queries_return_sqlite_busy_in_wal_mode)).
- **Đóng.** `xLock(db, EXCLUSIVE)` không có `fcntl`, vì W đã giữ EXCLUSIVE. Checkpoint để lại `ftruncate(db, 8192)`, rồi W xoá `-wal` và unlock. Connection mới đếm được 201 dòng.

### 8.3. Writer và SQLITE_BUSY_SNAPSHOT

Writer ở WAL mode cần hai điều kiện. Nó phải lấy được write lock trên `WRITE`, và snapshot của transaction đọc phải còn là bản mới nhất. `sqlite3WalBeginWriteTransaction()` kiểm hai điều đó theo thứ tự ([`wal.c` dòng 3721-3745](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3721-L3745)):

```c
  /* Only one writer allowed at a time.  Get the write lock.  Return
  ** SQLITE_BUSY if unable.
  */
  rc = walLockExclusive(pWal, WAL_WRITE_LOCK, 1);
  if( rc ){
    return rc;
  }
  pWal->writeLock = 1;

  /* If another connection has written to the database file since the
  ** time the read transaction on this connection was started, then
  ** the write is disallowed.
  */
  SEH_TRY {
    if( memcmp(&pWal->hdr, (void *)walIndexHdr(pWal), sizeof(WalIndexHdr))!=0 ){
      rc = SQLITE_BUSY_SNAPSHOT;
    }
  }
  SEH_EXCEPT( rc = SQLITE_IOERR_IN_PAGE; )

  if( rc!=SQLITE_OK ){
    walUnlockExclusive(pWal, WAL_WRITE_LOCK, 1);
    pWal->writeLock = 0;
  }
  return rc;
```

`pWal->hdr` là bản header wal-index mà connection chép lúc bắt đầu transaction đọc. `walIndexHdr(pWal)` là header hiện tại trong `-shm`. Khác nhau nghĩa là connection khác đã commit sau khi snapshot được chọn. Mã 517 là `SQLITE_BUSY_SNAPSHOT` (mục 6.1). Tài liệu gọi đây là lúc connection *"tries to promote a read transaction into a write transaction but finds that another database connection has already written to the database"* ([rescode](https://www.sqlite.org/rescode.html#busy_snapshot)).

Chế độ `snapshot` cho R chạy `UPDATE` trong ba ca. Busy handler của R là handler của `sqlite3_busy_timeout()` với timeout 2000 ms, bọc thêm một bộ đếm số lần gọi:

- **Ca i.** R `BEGIN` rồi `SELECT`. W chạy một `INSERT` autocommit. Rồi R `UPDATE`.
- **Ca ii.** R `BEGIN` rồi `SELECT`. W `BEGIN IMMEDIATE` và giữ `WRITE`. Rồi R `UPDATE`.
- **Ca iii.** W `BEGIN IMMEDIATE` rồi `INSERT`. R chạy `UPDATE` autocommit. Ở lần gọi busy handler đầu tiên, R báo cho P qua pipe, rồi P cho W `COMMIT`.

Vòng 1 của mỗi ca in trace của `UPDATE`. Lần chạy hiển thị có 5 vòng mỗi ca, rồi 5 lần chạy nữa được ghi ra file và đếm bằng `grep`.

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -DHAVE_FDATASYNC=1 wal.c -lm -o wal && cut -d" " -f1-3 /proc/loadavg && ./wal snapshot
# -> 5.46 5.13 4.87
# -> P ==== case i: R BEGIN; SELECT. W autocommit INSERT. R UPDATE
# -> R > UPDATE orders SET amount = amount + 10 WHERE id = 7
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> R     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> R < rc=5 SQLITE_BUSY ext=517 SQLITE_BUSY_SNAPSHOT, LOCKSTATE=1 SHARED
# -> P    run 1: R UPDATE rc=5 ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0, 0.06 ms; after ROLLBACK, retry rc=0
# -> P    run 2: R UPDATE rc=5 ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0, 0.03 ms; after ROLLBACK, retry rc=0
# -> P    run 3: R UPDATE rc=5 ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0, 0.04 ms; after ROLLBACK, retry rc=0
# -> P    run 4: R UPDATE rc=5 ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0, 0.02 ms; after ROLLBACK, retry rc=0
# -> P    run 5: R UPDATE rc=5 ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0, 0.04 ms; after ROLLBACK, retry rc=0
# -> P    case i UPDATE time: median 0.04 ms, min 0.02 ms, max 0.06 ms (5 runs)
# -> P ==== case ii: R BEGIN; SELECT. W BEGIN IMMEDIATE. R UPDATE
# -> R > UPDATE orders SET amount = amount + 10 WHERE id = 7
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 5 SQLITE_BUSY
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = -1 EAGAIN  [WRITE]
# -> R < rc=5 SQLITE_BUSY ext=5 SQLITE_BUSY, LOCKSTATE=1 SHARED
# -> P    run 1: R UPDATE rc=5 ext=5 SQLITE_BUSY, busy handler calls=0, 0.04 ms; after W COMMIT, same txn retry rc=0 ext=0
# -> P    run 2: R UPDATE rc=5 ext=5 SQLITE_BUSY, busy handler calls=0, 0.02 ms; after W COMMIT, same txn retry rc=0 ext=0
# -> P    run 3: R UPDATE rc=5 ext=5 SQLITE_BUSY, busy handler calls=0, 0.02 ms; after W COMMIT, same txn retry rc=0 ext=0
# -> P    run 4: R UPDATE rc=5 ext=5 SQLITE_BUSY, busy handler calls=0, 0.02 ms; after W COMMIT, same txn retry rc=0 ext=0
# -> P    run 5: R UPDATE rc=5 ext=5 SQLITE_BUSY, busy handler calls=0, 0.02 ms; after W COMMIT, same txn retry rc=0 ext=0
# -> P    case ii UPDATE time: median 0.02 ms, min 0.02 ms, max 0.04 ms (5 runs)
# -> P ==== case iii: W BEGIN IMMEDIATE; INSERT. R autocommit UPDATE; W COMMITs after R's first busy handler call
# -> R > UPDATE orders SET amount = amount + 10 WHERE id = 7
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 5 SQLITE_BUSY
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = -1 EAGAIN  [WRITE]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 5 SQLITE_BUSY
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = -1 EAGAIN  [WRITE]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ0, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 5 SQLITE_BUSY
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = -1 EAGAIN  [WRITE]
# -> R     xShmLock(READ0, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 123, 1) = 0  [READ0]
# -> R     xShmLock(READ1, LOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, WRLCK, 124, 1) = 0  [READ1]
# -> R     xShmLock(READ1, UNLOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> R     xShmLock(READ1, LOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, RDLCK, 124, 1) = 0  [READ1]
# -> R     xShmLock(WRITE, LOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, WRLCK, 120, 1) = 0  [WRITE]
# -> R     xShmLock(WRITE, UNLOCK EXCLUSIVE) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 120, 1) = 0  [WRITE]
# -> R     xShmLock(READ1, UNLOCK SHARED) = 0 OK
# -> R         fcntl(shm, F_SETLK, UNLCK, 124, 1) = 0  [READ1]
# -> R < rc=0 OK ext=0 OK, LOCKSTATE=1 SHARED
# -> P    run 1: first reply from R 'B'; W COMMIT 3.42 ms; R UPDATE rc=0 ext=0, busy handler calls=3, 12.28 ms
# -> P    run 2: first reply from R 'B'; W COMMIT 3.45 ms; R UPDATE rc=0 ext=0, busy handler calls=3, 10.35 ms
# -> P    run 3: first reply from R 'B'; W COMMIT 3.46 ms; R UPDATE rc=0 ext=0, busy handler calls=3, 9.43 ms
# -> P    run 4: first reply from R 'B'; W COMMIT 3.71 ms; R UPDATE rc=0 ext=0, busy handler calls=3, 10.41 ms
# -> P    run 5: first reply from R 'B'; W COMMIT 3.86 ms; R UPDATE rc=0 ext=0, busy handler calls=3, 10.73 ms
# -> P    case iii UPDATE time: median 10.41 ms, min 9.43 ms, max 12.28 ms (5 runs)
for k in 1 2 3 4 5; do ./wal snapshot; done > rep.txt; cut -d" " -f1-3 /proc/loadavg
# -> 5.46 5.13 4.87
grep -c "ext=517 SQLITE_BUSY_SNAPSHOT, busy handler calls=0,.*retry rc=0" rep.txt
# -> 25
grep -c "ext=5 SQLITE_BUSY, busy handler calls=0,.*retry rc=0 ext=0" rep.txt
# -> 25
grep "first reply from R .B.; W COMMIT.*rc=0 ext=0" rep.txt | sed "s/.*W COMMIT \([0-9.]*\) ms.*calls=\([0-9]*\), \([0-9.]*\) ms/calls=\2 commit_ms=\1 update_ms=\3/" | sort -t= -k2,2n -k3,3n
# -> calls=3 commit_ms=3.34 update_ms=11.27
# -> calls=3 commit_ms=3.39 update_ms=9.43
# -> calls=3 commit_ms=3.41 update_ms=11.27
# -> calls=3 commit_ms=3.41 update_ms=11.29
# -> calls=3 commit_ms=3.44 update_ms=9.71
# -> calls=3 commit_ms=3.46 update_ms=10.39
# -> calls=3 commit_ms=3.47 update_ms=10.36
# -> calls=3 commit_ms=3.47 update_ms=11.21
# -> calls=3 commit_ms=3.48 update_ms=9.61
# -> calls=3 commit_ms=3.49 update_ms=10.40
# -> calls=3 commit_ms=3.50 update_ms=10.33
# -> calls=3 commit_ms=3.53 update_ms=11.27
# -> calls=3 commit_ms=3.53 update_ms=9.49
# -> calls=3 commit_ms=3.54 update_ms=10.38
# -> calls=3 commit_ms=3.55 update_ms=9.69
# -> calls=3 commit_ms=3.57 update_ms=10.48
# -> calls=3 commit_ms=3.59 update_ms=10.35
# -> calls=3 commit_ms=3.59 update_ms=10.38
# -> calls=3 commit_ms=3.60 update_ms=10.32
# -> calls=3 commit_ms=3.62 update_ms=10.35
# -> calls=3 commit_ms=3.66 update_ms=10.40
# -> calls=3 commit_ms=3.66 update_ms=10.56
# -> calls=3 commit_ms=3.67 update_ms=10.38
# -> calls=3 commit_ms=3.68 update_ms=10.38
# -> calls=3 commit_ms=3.95 update_ms=10.59
```

</details>

- **Ca i: `SQLITE_BUSY_SNAPSHOT` ngay.** R lấy được write lock trên `WRITE`, rồi unlock ngay. `sqlite3_step()` trả 5, còn `sqlite3_extended_errcode()` trả 517. Busy handler không được gọi lần nào, và `UPDATE` trả lỗi sau trung vị 0.04 ms (min 0.02, max 0.06). R đang ở trong transaction đọc, nên btree giữ nguyên mã 517 ([`btree.c` dòng 3720-3725](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3720-L3725)) và vòng của nó không gọi busy handler (mục 6.1). Sau `ROLLBACK`, `UPDATE` chạy lại thành công trên snapshot mới. Cả 25 vòng của 5 lần chạy thêm cho đúng kết quả này.
- **Ca ii: `SQLITE_BUSY` ngay.** Write lock trên `WRITE` nhận `EAGAIN`, vì W đang giữ byte 120. Mã mở rộng là 5, tức `SQLITE_BUSY` thường. Busy handler cũng không được gọi lần nào, dù busy timeout là 2000 ms, và lỗi trả về sau trung vị 0.02 ms. Sau khi W `COMMIT`, R thử lại trong cùng transaction và thành công. W không ghi gì, nên header wal-index không đổi và phép so `memcmp` bằng nhau. 25 trên 25 vòng.
- **Ca iii: chờ rồi thành công.** R chưa có transaction, nên btree gọi busy handler sau mỗi lần thất bại. Mỗi lần thử thất bại có ba lời gọi `xShmLock`: read lock `READ0`, write lock `WRITE` nhận `EAGAIN`, unlock `READ0`. Btree bỏ transaction đọc trước khi gọi busy handler ([`btree.c` dòng 3729-3731](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3729-L3731)). Lần thử thành công thấy frame W vừa commit, nên nâng mark của `READ1` lên rồi mới lấy `WRITE`. Ở cả 30 vòng, busy handler được gọi 3 lần, ngủ $1 + 2 + 5 = 8$ ms. `COMMIT` của W mất 3.34 tới 3.95 ms, dài hơn $1 + 2 = 3$ ms ngủ của hai lần gọi đầu. Vì vậy lần thử thứ ba vẫn thất bại. Con số 3 do thời gian commit của W quyết định. Nếu W commit xong trước lần thử ở khoảng 3 ms, hai lần gọi là đủ. `UPDATE` mất trung vị 10.41 ms (min 9.43, max 12.28) ở 5 vòng hiển thị, và 9.43 tới 11.29 ms ở 25 vòng của 5 lần chạy thêm. Phần ngoài 8 ms ngủ gồm bốn lần thử và commit của chính `UPDATE`, lab không đo riêng từng phần.

> Ở WAL mode, busy handler chỉ giúp được câu lệnh mở transaction mới. Trong một transaction đọc, cả `SQLITE_BUSY_SNAPSHOT` lẫn `SQLITE_BUSY` đều trả về ngay.

Với `SQLITE_BUSY_SNAPSHOT`, chờ trong cùng transaction không giúp được. Snapshot cố định suốt transaction đọc: *"for any particular reader, the end mark is unchanged for the duration of the transaction"* ([wal.html mục 2.2](https://www.sqlite.org/wal.html#concurrency)). Bản header R chép giữ nguyên tới hết transaction, còn header trong `-shm` đã mang commit của W, nên phép so `memcmp` ở [`wal.c` dòng 3735-3736](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c#L3735-L3736) vẫn khác. Ứng dụng phải `ROLLBACK` rồi chạy lại cả transaction, như ca i.

Cách tránh vẫn là `BEGIN IMMEDIATE` cho transaction sẽ ghi. Ở WAL mode, lệnh này lấy `WRITE` ngay ở `BEGIN` (mục 8.1), lúc connection chưa có transaction. Vòng của btree ([`btree.c` dòng 3740-3741](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3740-L3741)) vì thế còn gọi busy handler, như ca iii. Khi đã giữ `WRITE`, không connection nào khác commit được, nên snapshot không thể cũ đi. Khác rollback journal, `COMMIT` cũng không cần lock trên file database. Mục 8.1 đo được `COMMIT` của W thành công trong lúc R giữ transaction đọc, trong khi mục 5.4 đo được `COMMIT` của Y nhận `SQLITE_BUSY` vì X giữ SHARED.

## 9. Sai lầm thường gặp

- **Không đặt busy timeout.** Mặc định không có busy handler, nên mọi lần lock bị từ chối trả `SQLITE_BUSY` ngay, như mọi ô bị chặn của bảng tương thích ở mục 2.1 (mục 6.1).
- **Tin rằng busy timeout chặn được mọi `SQLITE_BUSY`.** Busy handler chỉ được hỏi khi câu lệnh mở transaction mới, hay khi pager chờ SHARED hoặc EXCLUSIVE (mục 6.1). Khi connection khác giữ RESERVED, câu ghi đầu tiên sau `SELECT` trong `BEGIN` nhận `SQLITE_BUSY` ngay, với 0 lần gọi handler dù timeout là 2000 ms (mục 7). Ở WAL mode, câu ghi trong transaction đọc cũng vậy (mục 8.3).
- **Thử lại câu lỗi mà không `ROLLBACK`.** Ở mục 7, `SQLITE_BUSY` của `UPDATE` chỉ rollback câu lệnh. Transaction vẫn mở, connection vẫn giữ SHARED, và `COMMIT` của bên kia chờ tới hết timeout rồi ở lại PENDING. Với `SQLITE_BUSY_SNAPSHOT`, thử lại trong cùng transaction vẫn so với header cũ, nên phải `ROLLBACK` (mục 8.3).
- **Mở transaction sẽ ghi bằng `BEGIN`.** Hai transaction như vậy cùng đọc rồi cùng ghi thì một bên phải `ROLLBACK` (mục 7). `BEGIN IMMEDIATE` lấy RESERVED, hay `WRITE` ở WAL mode, ngay ở `BEGIN`, lúc busy handler còn được gọi.
- **Bỏ busy timeout vì đã dùng `BEGIN IMMEDIATE`.** Ở rollback journal, `COMMIT` vẫn phải chờ reader bỏ SHARED, và chỉ chờ được qua busy handler (mục 5.4, 7).
- **Đọc file database bằng `open()`, `read()`, `close()` trong process đang có connection.** `close()` bỏ mọi lock của process trên file, và SQLite không biết. Ở lab, kết quả là một lần cộng đã commit bị mất mà `integrity_check` vẫn báo `ok`, hay một database hỏng (mục 4.3). Phép kiểm DMS có từ 3.51.0 chỉ chặn connection đang đóng hay đang rời WAL mode xoá `-wal` và `-shm` (mục 8.2).
- **Viết busy handler không ngủ.** Handler trả 1 ngay thì connection quay CPU, hàng trăm nghìn lần gọi trong 150 ms (mục 6.2).
- **Gọi `sqlite3_busy_handler()` sau `PRAGMA busy_timeout`.** Mỗi connection chỉ có một busy handler. Hàm này ghi đè handler cũ, và pragma đọc ra 0 (mục 6.2).
- **Dùng `BEGIN EXCLUSIVE` để chặn reader ở WAL mode.** Ở WAL mode, nó giống `BEGIN IMMEDIATE`, và reader vẫn đọc được (mục 8.1). Ngược lại, `locking_mode=EXCLUSIVE` ở WAL mode chặn mọi connection khác từ lần đọc đầu. Mỗi `SELECT` của chúng chờ trọn busy timeout rồi mới nhận `SQLITE_BUSY` (mục 8.2).
- **Chỉ xem mã chính của `sqlite3_step()`.** `SQLITE_BUSY_SNAPSHOT` đến tay ứng dụng là 5, như `SQLITE_BUSY` thường. Phải gọi `sqlite3_extended_errcode()` mới thấy 517, mà hai lỗi này cần xử lý khác nhau (mục 8.3).
- **Đọc cột `busy` của `wal_checkpoint(PASSIVE)` để biết checkpoint đã xong.** `PASSIVE` bị reader chặn một phần vẫn trả `busy` bằng 0. Phải so `checkpointed` với `log`, như kết quả `0|2|1` ở mục 8.1.
- **Tin rằng `PRAGMA locking_mode=NORMAL` unlock ngay.** Lock chỉ được bỏ ở lần truy cập file kế tiếp (mục 5.4).

## 10. Tóm tắt nhanh (cheat sheet)

- **Năm mức** của một connection trên một file database, ở rollback journal: UNLOCKED 0, SHARED 1, RESERVED 2, PENDING 3, EXCLUSIVE 4. Nhiều SHARED cùng lúc được. Một RESERVED đi cùng các SHARED được. PENDING chặn SHARED mới, để SHARED cũ đọc tiếp. EXCLUSIVE đứng một mình. Connection chưa có transaction mà bị từ chối thì về UNLOCKED, còn `COMMIT` bị từ chối thì ở lại PENDING (mục 2.1).
- **Byte lock**: P là byte 1073741824 (`0x40000000`), R là P + 1, S là 510 byte từ P + 2. SHARED là `RD P`, `RD S`, `UN P`. RESERVED là `WR R`. EXCLUSIVE từ RESERVED là `WR P`, `WR S`. Rollback hot journal đi thẳng từ SHARED bằng `WR S`. Hạ về SHARED là `RD S`, `UN P+R`, về UNLOCKED là `UN` cả file. Mọi lời gọi lấy lock là `F_SETLK`, không chờ (mục 2.1, 3.2). Lock-byte page, page 262145 khi page dài 4096 byte, không chứa dữ liệu (mục 3.1).
- **Trong một process**: lock POSIX thuộc về process, không thuộc về fd. SQLite giữ bộ đếm chung trong `unixInodeInfo` và trả `SQLITE_BUSY` mà không cần `fcntl()`. `close()` bất kỳ fd nào tới file bỏ mọi lock của process, nên SQLite hoãn đóng fd (mục 4).
- **Theo câu lệnh**: `BEGIN` không lấy lock. Câu đầu tiên cần đọc lấy SHARED, câu ghi đầu tiên lấy RESERVED, `COMMIT` hay spill lấy EXCLUSIVE. `BEGIN IMMEDIATE` lấy tới RESERVED, `BEGIN EXCLUSIVE` lấy tới EXCLUSIVE ngay ở `BEGIN`. Hết transaction thì về UNLOCKED, và mỗi transaction ghi có commit tốn 9 lời gọi `fcntl()` (mục 5.1). `locking_mode=EXCLUSIVE` giữ lock tới khi đóng connection (mục 5.4).
- **Busy handler** chỉ được hỏi ở hai vòng: `pager_wait_on_lock()` cho UNLOCKED → SHARED và RESERVED → EXCLUSIVE, và vòng của `btreeBeginTrans()` khi connection chưa có transaction (mục 6.1). `count` bắt đầu từ 0, handler trả 0 là bỏ cuộc (mục 6.2). Busy timeout ngủ 1, 2, 5, 10, 15, 20, 25, 25, 25, 50, 50, 100 ms, rồi 100 ms mỗi lần, lần cuối cắt cho vừa timeout. Với 2000 ms, đó là 30 lần gọi và 29 lần ngủ (mục 6.3).
- **Deadlock**: hai `BEGIN` cùng đọc rồi cùng ghi. Bên giữ SHARED nhận `SQLITE_BUSY` ngay khi ghi và phải `ROLLBACK`. Bên giữ RESERVED chờ tới hết timeout ở `COMMIT` rồi ở lại PENDING. Transaction sẽ ghi thì mở bằng `BEGIN IMMEDIATE` (mục 7).
- **WAL mode**: mỗi connection giữ SHARED trên file database tới khi đóng. Trong `-shm`, byte 120 là `WRITE`, 121 `CKPT`, 122 `RECOVER`, 123 tới 127 là `READ0` tới `READ4`, 128 là DMS (mục 8.1). Writer giữ read lock trên một byte `READ` và write lock trên `WRITE`, không lock gì thêm trên file database. Reader và writer không chặn nhau, và `BEGIN EXCLUSIVE` giống `BEGIN IMMEDIATE` (mục 8.1). Connection đóng sau cùng lấy được EXCLUSIVE, checkpoint, rồi xoá `-wal` và `-shm` (mục 8.2). Transaction đọc có snapshot cũ mà xin ghi thì nhận `SQLITE_BUSY_SNAPSHOT` (517) ngay, không qua busy handler (mục 8.3).

## 11. Nguồn tham khảo

- SQLite, *File Locking And Concurrency In SQLite Version 3*, truy cập 2026-12-08, mục 3.0 về năm mức lock, mục 4.1 về hot journal, mục 5.0 và 5.1 về ghi file database và writer starvation, mục 7.0 về `BEGIN` và `COMMIT`. [sqlite.org](https://www.sqlite.org/lockingv3.html)
- SQLite, *Transaction*, truy cập 2026-12-15, mục 2 về transaction tự động, mục 2.1 về transaction đọc và ghi, mục 2.2 về `DEFERRED`, `IMMEDIATE`, `EXCLUSIVE`, mục 2.3 về `COMMIT` gặp `SQLITE_BUSY`. [sqlite.org](https://www.sqlite.org/lang_transaction.html)
- SQLite, *Register A Callback To Handle SQLITE_BUSY Errors*, truy cập 2026-12-15, về đối số `count`, giá trị trả về và deadlock. [sqlite.org](https://www.sqlite.org/c3ref/busy_handler.html)
- SQLite, *Set A Busy Timeout*, truy cập 2026-12-15, về lịch ngủ cộng dồn tới timeout và giá trị trả về. [sqlite.org](https://www.sqlite.org/c3ref/busy_timeout.html)
- SQLite, *Result and Error Codes*, truy cập 2026-12-15, mục `SQLITE_BUSY` và `SQLITE_BUSY_SNAPSHOT`. [sqlite.org](https://www.sqlite.org/rescode.html)
- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, mục `locking_mode` và `wal_checkpoint`. [sqlite.org](https://www.sqlite.org/pragma.html#pragma_locking_mode)
- SQLite, *Database File Format*, truy cập 2026-12-08, mục 1.4 về lock-byte page, mục 1.7 về overflow page. [sqlite.org](https://www.sqlite.org/fileformat2.html)
- SQLite, *How To Corrupt An SQLite Database File*, truy cập 2026-12-08, mục 2.2 về `close()` bỏ lock, mục 2.3 về hai bản SQLite trong một chương trình, mục 2.7 về `fork()`. [sqlite.org](https://www.sqlite.org/howtocorrupt.html)
- SQLite, *Write-Ahead Logging*, truy cập 2026-12-08, mục 2.2 về snapshot của reader, mục 8 về WAL không có shared memory, mục 9 về `SQLITE_BUSY` ở WAL mode. [sqlite.org](https://www.sqlite.org/wal.html)
- SQLite, *WAL-mode File Format*, truy cập 2026-12-08, mục 2.3 về hai loại lock ở WAL mode, mục 2.3.1 về từng lock, mục 2.3.2 về lock lúc đóng connection. [sqlite.org](https://www.sqlite.org/walformat.html)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c), [`os.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h) và [`global.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/global.c): byte lock, `unixLock()`, `posixUnlock()`, `unixInodeInfo`, hoãn `close()`, lock trong `-shm`, `unixIsSharingShmNode()`, `unixSleep()`.
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c): lock theo trạng thái pager, `pager_wait_on_lock()`, kiểm hot journal, spill, `locking_mode`, nhánh WAL.
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c) và [`btreeInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h): vòng busy handler của `btreeBeginTrans()`, `PENDING_BYTE_PAGE`.
  - [`wal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wal.c): lock trong `-shm`, recovery, checkpoint, `sqlite3WalBeginWriteTransaction()`, `sqlite3WalClose()`.
  - [`main.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c), [`pragma.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c), [`vdbe.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c), [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c), [`build.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c), [`prepare.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c), [`pcache.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c), [`pcache.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.h), [`os_win.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_win.c) và [`sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in): busy handler mặc định, `PRAGMA busy_timeout`, bộ đếm `nBusy`, commit và rollback câu lệnh, opcode của `BEGIN`, nạp schema, spill bị từ chối, cờ `NEED_SYNC`, cờ của VFS Windows, mã kết quả.
- SQLite 3.50.4 và 3.51.0, mã nguồn [`os_unix.c` 3.50.4](https://github.com/sqlite/sqlite/blob/version-3.50.4/src/os_unix.c) và [`os_unix.c` 3.51.0](https://github.com/sqlite/sqlite/blob/version-3.51.0/src/os_unix.c): phiên bản đầu tiên có `unixIsSharingShmNode()`.
- Linux kernel, *mã nguồn v6.8*, 2024: [`fs/locks.c`](https://github.com/torvalds/linux/blob/v6.8/fs/locks.c), chủ của POSIX lock, gộp vùng kề nhau, `F_UNLCK` trên vùng không có lock, `locks_remove_posix()` khi `close()`.
- Ubuntu manpages, *fcntl(2)*, Ubuntu 22.04 (jammy), truy cập 2026-11-23, mục Advisory record locking và `F_SETLK`. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/en/man2/fcntl.2.html)
