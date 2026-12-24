# Rollback journal (SQLite)

> Note này đọc sau mục 1 và 2 của [recovery.md](../recovery.md), phần giới thiệu hai cơ chế, và sau [page_cache.md mục 5](../../page_cache/page_cache.md#5-page-bẩn-và-spill), phần page bẩn và spill. Ở đây là rollback journal, cơ chế mặc định của SQLite: định dạng file `-journal`, các bước của một commit, các journal mode kết thúc journal theo cách khác nhau, cách lần mở sau crash khôi phục database từ file `-journal`, và điều mất đi khi `MEMORY` hay `OFF` bỏ journal trên đĩa.
>
> Điều đáng ngạc nhiên nhất: ở mode mặc định `DELETE`, điểm commit là lệnh `unlink()` xoá file `-journal` (mục 2.3). Ở `synchronous` mặc định, magic, 8 byte đánh dấu journal dùng được, chỉ được ghi vào header sau khi các bản gốc đã sync, và trước khi file database bị ghi (mục 2.2). Crash sau lúc đó mà trước `unlink()` thì journal là hot journal, và lần mở sau dùng nó để rollback (mục 4). Crash sớm hơn thì file database chưa bị ghi, và lần mở sau bỏ qua journal đó (mục 4.1).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, gcc 11.4, Python 3.10, strace 5.16 và gdb 12.1. Filesystem gốc của máy đo là ZFS (OpenZFS 2.2.2) trên NVMe. `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. Lệnh trong note gọi CLI này theo tên, nên cần đặt nó vào PATH. Các chương trình C biên dịch thẳng amalgamation `sqlite3.c` của cùng phiên bản, với `HAVE_FDATASYNC=1` như bản CLI, nên mọi lần sync là `fdatasync()`. Nhiều chương trình `#include "sqlite3.c"` để đọc trực tiếp trạng thái bên trong pager. Page dài 4096 byte nếu không ghi khác.

## 1. Ý chính cần nắm

> Rollback journal là undo log. Trước khi ghi đè một page của file database, SQLite chép bản gốc của page đó vào file `-journal`. Trước khi ghi file database, nó ghi magic, 8 byte đánh dấu journal dùng được, vào header của journal và sync journal. Commit là lúc journal hết hiệu lực, ở mode mặc định `DELETE` là lúc file bị xoá. Crash trước lúc đó mà journal đã mang magic thì journal còn lại là hot journal (mục 4.1). Lần đọc đầu tiên sau đó, từ một connection ghi được file, thấy hot journal và chép các bản gốc trở lại. Crash trước khi magic được ghi thì file database chưa bị ghi. Cả hai trường hợp, database về đúng trạng thái trước transaction.

- **Là gì**: file `-journal` gồm một hay nhiều segment. Mỗi segment có một header dài một sector và các record. Mỗi record gồm số page, bản gốc của page và checksum lấy mẫu 20 byte của page 4096 byte (mục 2.1, 2.4).
- **Để làm gì**: cho phép ghi page mới thẳng vào file database trong commit, hay sớm hơn khi spill, mà vẫn huỷ được khi crash (mục 2.2, 2.4 và 4). Cùng các bản gốc đó phục vụ `ROLLBACK` trong process (mục 5.1).
- **Vì sao tốn sync**: mỗi ràng buộc thứ tự là một lần sync. Record phải nằm trên đĩa trước khi magic và `nRec` đánh dấu journal là dùng được. Header đó phải nằm trên đĩa trước khi file database bị ghi đè. Mục nhập (directory entry) của journal mới tạo trong thư mục phải nằm trên đĩa. File database phải nằm trên đĩa trước khi journal bị xoá. Vì vậy commit một row ở `DELETE` + `FULL` sync 4 lần: journal hai lần, thư mục một lần, file database một lần (mục 2.2). Số sync ở các mức `synchronous` khác nằm ở [recovery.md mục 3.1](../recovery.md#31-điểm-sync-theo-mức-synchronous).

## 2. Atomic commit với rollback journal

Mục này đi theo một commit ở journal mode mặc định `DELETE`. Mục 2.1 là định dạng file `<tên database>-journal`. Mục 2.2 là thứ tự ghi và sync ở `FULL`: record vào journal, sync, magic cùng `nRec`, sync, rồi mới tới file database. Mục 2.3 chỉ ra điểm commit, và mục 2.4 là journal nhiều segment khi spill. Pager là tầng của SQLite làm các việc này: đọc và ghi page, giữ page cache ([page_cache.md](../../page_cache/page_cache.md)) và journal.

Thứ tự ghi trong mọi trace của mục này do hai lời gọi hệ thống quyết định: `pwrite64()` và `fdatasync()`, gọi tắt là sync, như ở [recovery.md mục 2](../recovery.md#2-rollback-journal-và-wal). Process chết sau `pwrite64()` thì process sau vẫn đọc được dữ liệu đó, vì kernel còn giữ nó (mục 2.3). Mất điện thì phần chưa sync có thể mất ([recovery.md mục 3.4](../recovery.md#34-crash-ứng-dụng-và-mất-điện)).

### 2.1. Cấu trúc file journal

File journal gồm một header chiếm trọn một sector, rồi tới các bản ghi page (page record) xếp liền nhau. Mỗi record giữ số page, nội dung gốc của page và một checksum. Hình dưới là journal mà lab ngay sau đây để lại lúc commit, ngay trước khi journal bị xoá:

<p align="center">
  <img src="images/journal_layout.svg" alt="File journal 12824 byte: header 512 byte gồm magic, nRec, nonce, số page ban đầu, sector size, page size và phần đệm bằng 0, rồi ba record 4104 byte của page 3, page 5 và page 1. Mỗi record gồm 4 byte số page, 4096 byte nội dung gốc và 4 byte checksum">
</p>

Chương trình dưới đây tạo một database 5 page chứa 36 row, rồi chạy một transaction sửa row 2 và row 30. Giữa transaction, nó chép journal ra file `mid.jnl` bằng hàm `writefile()` của CLI. Lúc commit, `strace` giết process ngay trước lời gọi `unlink()` xoá journal, nên journal ở lại đúng như lúc commit sắp xong. Tuỳ chọn `-e inject=unlink:signal=KILL:when=1` gửi SIGKILL khi process đi vào lời gọi `unlink()` đầu tiên, và lời gọi đó không chạy. Nonce của checksum lấy từ bộ sinh số ngẫu nhiên (PRNG) của SQLite. Lệnh `.testctrl prng_seed 7` cố định PRNG, nên lần chạy nào cũng ra cùng byte. Một bộ decode viết bằng Python đọc hai file journal, so từng nội dung gốc với bản chụp database trước transaction, rồi tự tính lại mọi checksum. Cuối cùng chương trình chạy lại cùng transaction trên `file:p.db?psow=0` để so.

<details>
<summary>Code</summary>

```bash
# Shows the byte layout of a SQLite 3.53.4 rollback journal (journal_mode=DELETE,
# synchronous=FULL, page_size 4096, PRNG seed 7) at two moments of one transaction:
# (a) copied mid-transaction, before COMMIT, (b) left on disk by a SIGKILL on entry
# to the unlink() of the journal at COMMIT. A separate Python decoder parses both
# files, checks every page image against a copy of the database taken before the
# transaction and recomputes every checksum as pager_cksum() does. Then the same
# transaction runs on file:p.db?psow=0 (no POWERSAFE_OVERWRITE) and the two
# journals are compared.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash jfmt-layout.sh

cat > jdec.py <<'PY'
import builtins, os, re, struct, sys

QUIET = [False]

def print(*a, **k):
    if not QUIET[0]:
        builtins.print(*a, **k)

MAGIC = bytes.fromhex("d9d505f920a163d7")
PGSZ = 4096
RECSZ = 4 + PGSZ + 4

def cksum_offsets(page_size):
    # pager.c pager_cksum(): i = pageSize-200, then i -= 200 while i > 0
    out, i = [], page_size - 200
    while i > 0:
        out.append(i)
        i -= 200
    return out

OFFS = cksum_offsets(PGSZ)

def cksum(nonce, img):
    return (nonce + sum(img[i] for i in OFFS)) & 0xFFFFFFFF

def varint(b, i):
    v = 0
    for k in range(9):
        c = b[i + k]
        if k == 8:
            return (v << 8) | c, i + 9
        v = (v << 7) | (c & 0x7F)
        if c < 0x80:
            return v, i + k + 1

def btree(img, hoff):
    # b-tree page header (fileformat2 1.6): type, ncell at +3, cell pointers at +8/+12
    t = img[hoff]
    ncell = struct.unpack(">H", img[hoff + 3:hoff + 5])[0]
    ptrs = hoff + (12 if t in (0x02, 0x05) else 8)
    cells = [struct.unpack(">H", img[ptrs + 2 * k:ptrs + 2 * k + 2])[0] for k in range(ncell)]
    if t == 0x0D:
        ids = []
        for c in cells:
            _, j = varint(img, c)
            ids.append(varint(img, j)[0])
        return "table leaf (0x0d), ncell %d, rowids %d..%d" % (ncell, min(ids), max(ids))
    if t == 0x05:
        kids = ["%d (rowid <= %d)" % (struct.unpack(">I", img[c:c + 4])[0], varint(img, c + 4)[0])
                for c in cells]
        if len(kids) > 4:
            kids = kids[:2] + ["..."] + kids[-1:]
        right = struct.unpack(">I", img[hoff + 8:hoff + 12])[0]
        return "table interior (0x05), children %s, right child %d" % (", ".join(kids), right)
    return "type 0x%02x" % t

def page_map(db):
    b = open(db, "rb").read()
    for p in range(len(b) // PGSZ):
        img = b[p * PGSZ:(p + 1) * PGSZ]
        extra = "100-byte database header + sqlite_schema " if p == 0 else ""
        print("  page %d: %s%s" % (p + 1, extra, btree(img, 100 if p == 0 else 0)))

def describe(pg, img):
    return btree(img, 100 if pg == 1 else 0)

def header(b, off, sector_hint):
    h = b[off:off + 28]
    nrec, nonce, dbsz, sec, psz = struct.unpack(">5I", h[8:28])
    print("  header at offset %d, 28 bytes: %s" % (off, h.hex(" ")))
    print("    off len field       bytes                    value")
    mg = "journal magic" if h[:8] == MAGIC else ("all zero" if h[:8] == bytes(8) else "other")
    print("    0   8   magic       %-24s %s" % (h[0:8].hex(" "), mg))
    print("    8   4   nRec        %-24s %d" % (h[8:12].hex(" "), nrec))
    print("    12  4   nonce       %-24s 0x%08x" % (h[12:16].hex(" "), nonce))
    print("    16  4   dbOrigSize  %-24s %d pages" % (h[16:20].hex(" "), dbsz))
    print("    20  4   sectorSize  %-24s %d" % (h[20:24].hex(" "), sec))
    print("    24  4   pageSize    %-24s %d" % (h[24:28].hex(" "), psz))
    sz = sector_hint or sec
    rest = b[off + 28:off + sz]
    print("  bytes %d..%d of the header sector (%d bytes): all 0x00: %s"
          % (off + 28, off + sz - 1, len(rest), "yes" if rest == bytes(len(rest)) else "no"))
    return h[:8] == MAGIC, nrec, nonce, dbsz, sec

def records(b, off, n, nonce, before, brief=False):
    out = []
    for k in range(n):
        pg = struct.unpack(">I", b[off:off + 4])[0]
        img = b[off + 4:off + 4 + PGSZ]
        stored = struct.unpack(">I", b[off + 4 + PGSZ:off + RECSZ])[0]
        comp = cksum(nonce, img)
        same = img == before[(pg - 1) * PGSZ:pg * PGSZ]
        out.append((pg, img, stored))
        if brief:
            print("  record %d at offset %d: pgno=%d, image == before.db page: %s, checksum 0x%08x match: %s"
                  % (k + 1, off, pg, "yes" if same else "no", stored, "yes" if stored == comp else "no"))
            off += RECSZ
            continue
        print("  record %d at offset %d: pgno=%d, image[0:8]=%s" % (k + 1, off, pg, img[:8].hex(" ")))
        print("    image is a %s" % describe(pg, img))
        print("    image == page %d of before.db: %s" % (pg, "yes" if same else "no"))
        print("    checksum stored 0x%08x, computed 0x%08x = nonce 0x%08x + byte sum %d, match: %s"
              % (stored, comp, nonce, sum(img[i] for i in OFFS), "yes" if stored == comp else "no"))
        off += RECSZ
    return out

def decode(path, before_db, finished, brief=False):
    b = open(path, "rb").read()
    before = open(before_db, "rb").read()
    ok, nrec, nonce, dbsz, sec = header(b, 0, None)
    if finished:
        n = nrec
        print("  records per nRec: %d" % n)
    else:
        n = (len(b) - sec) // RECSZ
        print("  records present: (file size %d - header sector %d) / %d = %d, remainder %d"
              % (len(b), sec, RECSZ, n, (len(b) - sec) % RECSZ))
    recs = records(b, sec, n, nonce, before, brief)
    print("  size check: %d + %d * (4 + %d + 4) = %d, file size %d, equal: %s"
          % (sec, n, PGSZ, sec + n * RECSZ, len(b), "yes" if sec + n * RECSZ == len(b) else "no"))
    return dict(sec=sec, nonce=nonce, dbsz=dbsz, nrec=nrec, first=sec, size=len(b), recs=recs)

def walk(path, before_db):
    b = open(path, "rb").read()
    before = open(before_db, "rb").read()
    sec = struct.unpack(">I", b[20:24])[0]
    off, segs = 0, []
    print("  journal size %d bytes, sector size from the first header %d" % (len(b), sec))
    while True:
        hoff = -(-off // sec) * sec
        if hoff + sec > len(b):
            print("  next header offset %d = ceil(%d / %d) * %d: %d + %d > file size %d, end"
                  % (hoff, off, sec, sec, hoff, sec, len(b)))
            break
        if hoff > off:
            gap = b[off:hoff]
            print("  gap %d..%d (%d bytes) up to the next sector boundary, all 0x00: %s"
                  % (off, hoff - 1, len(gap), "yes" if gap == bytes(len(gap)) else "no"))
        h = b[hoff:hoff + 28]
        if h[:8] != MAGIC:
            print("  next header offset %d: magic does not match, end" % hoff)
            break
        nrec, nonce, dbsz, s2, psz = struct.unpack(">5I", h[8:28])
        print("  header %d at offset %d: %s" % (len(segs) + 1, hoff, h.hex(" ")))
        print("    nRec %d, nonce 0x%08x, dbOrigSize %d, sectorSize %d, pageSize %d"
              % (nrec, nonce, dbsz, s2, psz))
        rest = b[hoff + 28:hoff + sec]
        print("    bytes %d..%d all 0x00: %s" % (hoff + 28, hoff + sec - 1,
                                               "yes" if rest == bytes(len(rest)) else "no"))
        recs = records(b, hoff + sec, nrec, nonce, before, brief=True)
        segs.append((hoff, nrec, nonce, recs))
        off = hoff + sec + nrec * RECSZ
    return segs

def unhex(s):
    # strace -xx prints every string and path as \xHH escapes
    return bytes.fromhex(s.replace("\\x", ""))

def name(s):
    p = unhex(s).decode()
    cwd = os.getcwd()
    return "." if p == cwd else (p[len(cwd) + 1:] if p.startswith(cwd + "/") else p)

def events(path, jname):
    ev, started = [], False
    for l in open(path).read().splitlines():
        l = re.sub(r"^\d+ ", "", l)
        m = re.match(r'openat\(AT_FDCWD<[^>]*>, "([^"]*)", ([A-Z_|]+)', l)
        if m and name(m.group(1)) == jname and "O_CREAT" in m.group(2):
            started = True
        if not started:
            continue
        if m:
            ev.append(dict(op="openat", f=name(m.group(1)), flags=m.group(2)))
            continue
        m = re.match(r'(pwrite64|pread64)\(\d+<([^>]*)>, "([^"]*)"(\.\.\.)?, (\d+), (\d+)\) = (\S+)', l)
        if m:
            op, f, data, more, n, off, r = m.groups()
            ev.append(dict(op=op, f=name(f), data=unhex(data), n=int(n), off=int(off), r=r))
            continue
        m = re.match(r'(fdatasync|fsync)\(\d+<([^>]*)>\) = (\S+)', l)
        if m:
            ev.append(dict(op=m.group(1), f=name(m.group(2)), r=m.group(3)))
            continue
        m = re.match(r'unlink\("([^"]*)"\) = (\S+)', l)
        if m:
            ev.append(dict(op="unlink", f=name(m.group(1)), r=m.group(2)))
            continue
        if l.startswith("+++"):
            ev.append(dict(op="end", text=l))
    return ev

def fmt(e):
    if e["op"] == "end":
        return e["text"]
    if e["op"] == "openat":
        return "openat    %-13s %s" % (e["f"], e["flags"])
    if e["op"] == "pwrite64":
        shown = e["data"].hex(" ") if e["n"] <= 12 else e["data"][:8].hex(" ") + " ..."
        return "pwrite64  %-13s off=%-6d len=%-4d %s" % (e["f"], e["off"], e["n"], shown)
    if e["op"] == "pread64":
        return "pread64   %-13s off=%-6d len=%-4d = %s" % (e["f"], e["off"], e["n"], e["r"])
    return "%-9s %-13s = %s" % (e["op"], e["f"], e["r"])

def trace(path, jname, mode):
    dbname = jname[:-len("-journal")]
    ev = events(path, jname)
    i = 0
    while i < len(ev):
        e = ev[i]
        w3 = ev[i:i + 3]
        if (mode == "compact" and len(w3) == 3
                and all(x["op"] == "pwrite64" and x["f"] == jname for x in w3)
                and [x["n"] for x in w3] == [4, PGSZ, 4]):
            print("  pwrite64  %-13s off=%-6d 4+4096+4  record pgno=%d, checksum %s"
                  % (jname, e["off"], struct.unpack(">I", e["data"])[0], w3[2]["data"].hex()))
            i += 3
            continue
        i += 1
        if mode == "jwrites" and not (e["op"] == "pwrite64" and e["f"] == jname):
            continue
        line = fmt(e)
        if e["op"] in ("pwrite64", "pread64") and e["f"] == dbname and e["n"] == PGSZ:
            line += "  page %d" % (e["off"] // PGSZ + 1)
        print("  " + line)

if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "pagemap":
        page_map(sys.argv[2])
    elif cmd == "trace":
        trace(sys.argv[2], sys.argv[3], sys.argv[4])
PY

# One table over three leaf pages; every row says which row it is.
sqlite3 t.db <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c WHERE i<36)
INSERT INTO t SELECT i, printf('row %04d ', i) || hex(zeroblob(145)) FROM c;
SQL
cp t.db before.db
cp t.db p.db
cp t.db count.db
echo "SQLite $(sqlite3 :memory: 'SELECT sqlite_version()')"
echo "== database before the transaction (before.db, $(stat -c %s before.db) bytes)"
python3 jdec.py pagemap before.db

# The transaction. writefile(readfile()) copies the journal while the
# transaction is still open, before COMMIT. Used unchanged for all three runs.
txn() {
cat > "$3" <<SQL
.testctrl prng_seed 7
PRAGMA journal_mode=DELETE;
PRAGMA synchronous;
PRAGMA page_size;
BEGIN;
UPDATE t SET v=upper(v) WHERE id IN (2,30);
SELECT writefile('$2', readfile('$1-journal'));
COMMIT;
SQL
}

echo "== uninjected run on count.db: unlink() calls"
txn count.db count-mid.jnl count.sql
strace -f -o trace-count.txt -e trace=unlink sqlite3 count.db < count.sql > /dev/null
grep -c 'unlink(' trace-count.txt | sed 's/^/  count: /'
grep -o 'unlink("[^"]*")' trace-count.txt | sed "s#$PWD/##" | sed 's/^/  /'

echo "== run on t.db, SIGKILL on entry to unlink() call 1"
txn t.db mid.jnl t.sql
(strace -f -y -xx -o trace.txt \
  -e trace=openat,pread64,pwrite64,fdatasync,fsync,unlink \
  -e inject=unlink:signal=KILL:when=1 stdbuf -oL sqlite3 t.db < t.sql > out.txt 2>&1
 echo $? > rc.txt) 2> /dev/null
echo "  exit status $(cat rc.txt) (128 + 9 = SIGKILL)"
echo "  CLI output: journal_mode=$(sed -n 1p out.txt), synchronous=$(sed -n 2p out.txt) (2 = FULL), page_size=$(sed -n 3p out.txt), writefile() bytes=$(sed -n 4p out.txt)"
echo "  t.db-journal still on disk: $(test -f t.db-journal && echo yes), $(stat -c %s t.db-journal) bytes"
echo "  journal and database I/O from the journal open to the kill:"
python3 jdec.py trace trace.txt t.db-journal all

echo "== (a) journal copied mid-transaction (mid.jnl)"
python3 - <<'PY'
import jdec
jdec.decode("mid.jnl", "before.db", finished=False)
PY

echo "== (b) journal left at the unlink (t.db-journal)"
python3 - <<'PY'
import jdec
print("  checksum covers %d of %d bytes, offsets: %s"
      % (len(jdec.OFFS), jdec.PGSZ, " ".join(map(str, jdec.OFFS))))
jdec.decode("t.db-journal", "before.db", finished=True)
a, b = open("mid.jnl", "rb").read(), open("t.db-journal", "rb").read()
diff = [i for i in range(len(a)) if a[i] != b[i]]
print("  mid.jnl vs t.db-journal over the first %d bytes: differing offsets %d..%d (%d bytes)"
      % (len(a), min(diff), max(diff), len(diff)))
PY

echo "== (c) same transaction on file:p.db?psow=0, SIGKILL at unlink() call 1"
txn p.db p-mid.jnl p.sql
(strace -f -y -xx -o trace-p.txt -e trace=openat,pwrite64,unlink \
  -e inject=unlink:signal=KILL:when=1 stdbuf -oL sqlite3 'file:p.db?psow=0' < p.sql > out-p.txt 2>&1
 echo $? > rc-p.txt) 2> /dev/null
echo "  exit status $(cat rc-p.txt), journal_mode=$(sed -n 1p out-p.txt), synchronous=$(sed -n 2p out-p.txt), page_size=$(sed -n 3p out-p.txt), writefile() bytes=$(sed -n 4p out-p.txt)"
echo "  p.db-journal still on disk: $(test -f p.db-journal && echo yes), $(stat -c %s p.db-journal) bytes"
echo "  journal writes:"
python3 jdec.py trace trace-p.txt p.db-journal jwrites
python3 - <<'PY'
import jdec
jdec.QUIET[0] = True
a = jdec.decode("t.db-journal", "before.db", finished=True)
jdec.QUIET[0] = False
b = jdec.decode("p.db-journal", "before.db", finished=True, brief=True)
print("  compare               psow=1 (t.db)   psow=0 (p.db)")
for k, label in (("sec", "sectorSize field"), ("first", "first record offset"),
                 ("size", "journal size"), ("nrec", "nRec"), ("nonce", "nonce"),
                 ("dbsz", "dbOrigSize")):
    f = "0x%08x" if k == "nonce" else "%d"
    print("  %-21s %-15s %s" % (label, f % a[k], f % b[k]))
same = [(p, i, c) for p, i, c in a["recs"]] == [(p, i, c) for p, i, c in b["recs"]]
print("  page records (pgno, image, checksum) identical in both journals: %s"
      % ("yes" if same else "no"))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash jfmt-layout.sh
# -> SQLite 3.53.4
# -> == database before the transaction (before.db, 20480 bytes)
# ->   page 1: 100-byte database header + sqlite_schema table leaf (0x0d), ncell 1, rowids 1..1
# ->   page 2: table interior (0x05), children 3 (rowid <= 13), 4 (rowid <= 26), right child 5
# ->   page 3: table leaf (0x0d), ncell 13, rowids 1..13
# ->   page 4: table leaf (0x0d), ncell 13, rowids 14..26
# ->   page 5: table leaf (0x0d), ncell 10, rowids 27..36
# -> == uninjected run on count.db: unlink() calls
# ->   count: 1
# ->   unlink("count.db-journal")
# -> == run on t.db, SIGKILL on entry to unlink() call 1
# ->   exit status 137 (128 + 9 = SIGKILL)
# ->   CLI output: journal_mode=delete, synchronous=2 (2 = FULL), page_size=4096, writefile() bytes=8720
# ->   t.db-journal still on disk: yes, 12824 bytes
# ->   journal and database I/O from the journal open to the kill:
# ->   openat    t.db-journal  O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# ->   pwrite64  t.db-journal  off=0      len=512  00 00 00 00 00 00 00 00 ...
# ->   pwrite64  t.db-journal  off=512    len=4    00 00 00 03
# ->   pwrite64  t.db-journal  off=516    len=4096 0d 00 00 00 0d 00 76 00 ...
# ->   pwrite64  t.db-journal  off=4612   len=4    4a 6f b2 33
# ->   pread64   t.db          off=16384  len=4096 = 4096  page 5
# ->   pwrite64  t.db-journal  off=4616   len=4    00 00 00 05
# ->   pwrite64  t.db-journal  off=4620   len=4096 0d 00 00 00 0a 04 0c 00 ...
# ->   pwrite64  t.db-journal  off=8716   len=4    4a 6f b1 73
# ->   openat    t.db-journal  O_RDONLY
# ->   openat    mid.jnl       O_WRONLY|O_CREAT|O_TRUNC
# ->   pwrite64  t.db-journal  off=8720   len=4    00 00 00 01
# ->   pwrite64  t.db-journal  off=8724   len=4096 53 51 4c 69 74 65 20 66 ...
# ->   pwrite64  t.db-journal  off=12820  len=4    4a 6f ae a3
# ->   pread64   t.db-journal  off=13312  len=8    = 0
# ->   fdatasync t.db-journal  = 0
# ->   openat    .             O_RDONLY|O_CLOEXEC
# ->   fdatasync .             = 0
# ->   pwrite64  t.db-journal  off=0      len=12   d9 d5 05 f9 20 a1 63 d7 00 00 00 03
# ->   fdatasync t.db-journal  = 0
# ->   pwrite64  t.db          off=0      len=4096 53 51 4c 69 74 65 20 66 ...  page 1
# ->   pwrite64  t.db          off=8192   len=4096 0d 00 00 00 0d 00 76 00 ...  page 3
# ->   pwrite64  t.db          off=16384  len=4096 0d 00 00 00 0a 04 0c 00 ...  page 5
# ->   fdatasync t.db          = 0
# ->   unlink    t.db-journal  = ?
# ->   +++ killed by SIGKILL +++
# -> == (a) journal copied mid-transaction (mid.jnl)
# ->   header at offset 0, 28 bytes: 00 00 00 00 00 00 00 00 00 00 00 00 4a 6f ae a3 00 00 00 05 00 00 02 00 00 00 10 00
# ->     off len field       bytes                    value
# ->     0   8   magic       00 00 00 00 00 00 00 00  all zero
# ->     8   4   nRec        00 00 00 00              0
# ->     12  4   nonce       4a 6f ae a3              0x4a6faea3
# ->     16  4   dbOrigSize  00 00 00 05              5 pages
# ->     20  4   sectorSize  00 00 02 00              512
# ->     24  4   pageSize    00 00 10 00              4096
# ->   bytes 28..511 of the header sector (484 bytes): all 0x00: yes
# ->   records present: (file size 8720 - header sector 512) / 4104 = 2, remainder 0
# ->   record 1 at offset 512: pgno=3, image[0:8]=0d 00 00 00 0d 00 76 00
# ->     image is a table leaf (0x0d), ncell 13, rowids 1..13
# ->     image == page 3 of before.db: yes
# ->     checksum stored 0x4a6fb233, computed 0x4a6fb233 = nonce 0x4a6faea3 + byte sum 912, match: yes
# ->   record 2 at offset 4616: pgno=5, image[0:8]=0d 00 00 00 0a 04 0c 00
# ->     image is a table leaf (0x0d), ncell 10, rowids 27..36
# ->     image == page 5 of before.db: yes
# ->     checksum stored 0x4a6fb173, computed 0x4a6fb173 = nonce 0x4a6faea3 + byte sum 720, match: yes
# ->   size check: 512 + 2 * (4 + 4096 + 4) = 8720, file size 8720, equal: yes
# -> == (b) journal left at the unlink (t.db-journal)
# ->   checksum covers 20 of 4096 bytes, offsets: 3896 3696 3496 3296 3096 2896 2696 2496 2296 2096 1896 1696 1496 1296 1096 896 696 496 296 96
# ->   header at offset 0, 28 bytes: d9 d5 05 f9 20 a1 63 d7 00 00 00 03 4a 6f ae a3 00 00 00 05 00 00 02 00 00 00 10 00
# ->     off len field       bytes                    value
# ->     0   8   magic       d9 d5 05 f9 20 a1 63 d7  journal magic
# ->     8   4   nRec        00 00 00 03              3
# ->     12  4   nonce       4a 6f ae a3              0x4a6faea3
# ->     16  4   dbOrigSize  00 00 00 05              5 pages
# ->     20  4   sectorSize  00 00 02 00              512
# ->     24  4   pageSize    00 00 10 00              4096
# ->   bytes 28..511 of the header sector (484 bytes): all 0x00: yes
# ->   records per nRec: 3
# ->   record 1 at offset 512: pgno=3, image[0:8]=0d 00 00 00 0d 00 76 00
# ->     image is a table leaf (0x0d), ncell 13, rowids 1..13
# ->     image == page 3 of before.db: yes
# ->     checksum stored 0x4a6fb233, computed 0x4a6fb233 = nonce 0x4a6faea3 + byte sum 912, match: yes
# ->   record 2 at offset 4616: pgno=5, image[0:8]=0d 00 00 00 0a 04 0c 00
# ->     image is a table leaf (0x0d), ncell 10, rowids 27..36
# ->     image == page 5 of before.db: yes
# ->     checksum stored 0x4a6fb173, computed 0x4a6fb173 = nonce 0x4a6faea3 + byte sum 720, match: yes
# ->   record 3 at offset 8720: pgno=1, image[0:8]=53 51 4c 69 74 65 20 66
# ->     image is a table leaf (0x0d), ncell 1, rowids 1..1
# ->     image == page 1 of before.db: yes
# ->     checksum stored 0x4a6faea3, computed 0x4a6faea3 = nonce 0x4a6faea3 + byte sum 0, match: yes
# ->   size check: 512 + 3 * (4 + 4096 + 4) = 12824, file size 12824, equal: yes
# ->   mid.jnl vs t.db-journal over the first 8720 bytes: differing offsets 0..11 (9 bytes)
# -> == (c) same transaction on file:p.db?psow=0, SIGKILL at unlink() call 1
# ->   exit status 137, journal_mode=delete, synchronous=2, page_size=4096, writefile() bytes=12304
# ->   p.db-journal still on disk: yes, 16408 bytes
# ->   journal writes:
# ->   pwrite64  p.db-journal  off=0      len=4096 00 00 00 00 00 00 00 00 ...
# ->   pwrite64  p.db-journal  off=4096   len=4    00 00 00 03
# ->   pwrite64  p.db-journal  off=4100   len=4096 0d 00 00 00 0d 00 76 00 ...
# ->   pwrite64  p.db-journal  off=8196   len=4    4a 6f b2 33
# ->   pwrite64  p.db-journal  off=8200   len=4    00 00 00 05
# ->   pwrite64  p.db-journal  off=8204   len=4096 0d 00 00 00 0a 04 0c 00 ...
# ->   pwrite64  p.db-journal  off=12300  len=4    4a 6f b1 73
# ->   pwrite64  p.db-journal  off=12304  len=4    00 00 00 01
# ->   pwrite64  p.db-journal  off=12308  len=4096 53 51 4c 69 74 65 20 66 ...
# ->   pwrite64  p.db-journal  off=16404  len=4    4a 6f ae a3
# ->   pwrite64  p.db-journal  off=0      len=12   d9 d5 05 f9 20 a1 63 d7 00 00 00 03
# ->   header at offset 0, 28 bytes: d9 d5 05 f9 20 a1 63 d7 00 00 00 03 4a 6f ae a3 00 00 00 05 00 00 10 00 00 00 10 00
# ->     off len field       bytes                    value
# ->     0   8   magic       d9 d5 05 f9 20 a1 63 d7  journal magic
# ->     8   4   nRec        00 00 00 03              3
# ->     12  4   nonce       4a 6f ae a3              0x4a6faea3
# ->     16  4   dbOrigSize  00 00 00 05              5 pages
# ->     20  4   sectorSize  00 00 10 00              4096
# ->     24  4   pageSize    00 00 10 00              4096
# ->   bytes 28..4095 of the header sector (4068 bytes): all 0x00: yes
# ->   records per nRec: 3
# ->   record 1 at offset 4096: pgno=3, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 2 at offset 8200: pgno=5, image == before.db page: yes, checksum 0x4a6fb173 match: yes
# ->   record 3 at offset 12304: pgno=1, image == before.db page: yes, checksum 0x4a6faea3 match: yes
# ->   size check: 4096 + 3 * (4 + 4096 + 4) = 16408, file size 16408, equal: yes
# ->   compare               psow=1 (t.db)   psow=0 (p.db)
# ->   sectorSize field      512             4096
# ->   first record offset   512             4096
# ->   journal size          12824           16408
# ->   nRec                  3               3
# ->   nonce                 0x4a6faea3      0x4a6faea3
# ->   dbOrigSize            5               5
# ->   page records (pgno, image, checksum) identical in both journals: yes
```

</details>

Database trước transaction có 5 page: page 1 là header 100 byte cộng bảng `sqlite_schema`, page 2 là page nhánh gốc của bảng `t`, page 3, 4, 5 là ba page lá chứa row 1-13, 14-26 và 27-36. Row 2 nằm ở page 3, row 30 ở page 5. Journal lúc commit, phần `(b)`, có ba record: page 3, page 5, rồi page 1. Page 1 vào journal cuối cùng vì lệnh `UPDATE` không đụng tới nó. Chỉ lúc commit, SQLite mới sửa page 1 để tăng bộ đếm thay đổi (file change counter) ở offset 24 của header database ([`pager.c` dòng 6404-6409](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6404-L6409)). Connection khác đọc bộ đếm này để biết file đã đổi ([đặc tả, mục 1.3.6](https://www.sqlite.org/fileformat2.html#file_change_counter)).

Mọi số nguyên trong journal là big-endian: header ghi bằng `put32bits()` ([`pager.c` dòng 1528-1536](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1528-L1536)), record bằng `write32bits()` ([dòng 6062-6066](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6062-L6066)). Bảng dưới đọc từng trường của header ở phần `(b)`. Cột cuối là điều bên đọc journal kiểm khi rollback, mục 4.3 chạy từng ca lỗi:

<div align="center">

| Offset | Độ dài | Byte | Giá trị | Ý nghĩa | Bên đọc kiểm |
|---:|---:|:---|:---|:---|:---|
| 0 | 8 | `d9 d5 05 f9 20 a1 63 d7` | magic | Đánh dấu header hợp lệ | Sai magic thì dừng đọc journal |
| 8 | 4 | `00 00 00 03` | 3 | Số record của segment, `nRec` | `0xffffffff` nghĩa là record kéo tới cuối file |
| 12 | 4 | `4a 6f ae a3` | nonce | Giá trị khởi đầu của checksum | Record sai checksum thì dừng |
| 16 | 4 | `00 00 00 05` | 5 page | Số page của database lúc transaction bắt đầu | Cắt file database về đúng số page này |
| 20 | 4 | `00 00 02 00` | 512 | Sector size, cũng là độ dài header | Lũy thừa của 2 từ 32 tới 65536 |
| 24 | 4 | `00 00 10 00` | 4096 | Page size | Lũy thừa của 2 từ 512 tới 65536 |
| 28 | 484 | toàn `00` | | Phần đệm tới hết sector | Không kiểm |

</div>

Header luôn chiếm cả sector: hàm `writeJournalHdr()` điền 0 vào phần sau byte 28 rồi ghi đủ `sectorSize` byte ([`pager.c` dòng 1543-1544](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1543-L1544), [dòng 1563-1568](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1563-L1568)). Header được ghi đè lúc commit (mục 2.2). [Tài liệu atomic commit, mục 6.2](https://www.sqlite.org/atomiccommit.html#_dealing_with_garbage_written_into_journal_files) giải thích vì sao nó phải nằm riêng một sector: *"so that it can be overwritten and flushed without risking damage to a data page if a power outage occurs"*. Hai trường cuối chỉ được kiểm ở header đầu tiên ([`pager.c` dòng 1639-1673](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1639-L1673)).

Mỗi record dài $4 + 4096 + 4 = 4104$ byte. Record không căn theo sector: record thứ $k$ bắt đầu ở $512 + 4104 \cdot (k - 1)$, tức 512, 4616 và 8720 trong lab. Kích thước file vì vậy là $512 + 3 \cdot 4104 = 12824$ byte, đúng dòng `size check`.

<div align="center">

| Offset trong record | Độ dài | Ví dụ ở record 1 | Ý nghĩa |
|---:|---:|:---|:---|
| 0 | 4 | `00 00 00 03` | Số page |
| 4 | 4096 | `0d 00 00 00 0d 00 76 00 ...` | Nội dung page trước transaction |
| 4100 | 4 | `4a 6f b2 33` | Checksum |

</div>

Một page chỉ vào journal một lần trong một transaction. `pager_write()` giữ một bitvec các page đã có trong journal, và chỉ ghi record cho page có số page không vượt quá số page lúc transaction bắt đầu ([`pager.c` dòng 6135-6140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6135-L6140)). Page nằm ngoài kích thước gốc không cần bản gốc, vì rollback chỉ cần cắt file về kích thước cũ.

Checksum không phải hash của cả page. `pager_cksum()` cộng nonce với các byte ở offset $s - 200$, $s - 400$, ... khi offset còn lớn hơn 0, với $s$ là page size ([`pager.c` dòng 2251-2259](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2251-L2259)):

$$c = \Big(n + \sum_{k=1}^{\lfloor (s-1)/200 \rfloor} b_{\,s - 200k}\Big) \bmod 2^{32}$$

Trong đó $c$ là checksum, $n$ là nonce ở offset 12 của header, và $b_i$ là byte thứ $i$ của nội dung gốc. Với page 4096 byte, tổng gồm 20 byte ở offset 3896, 3696, ..., 96, đúng danh sách in ở dòng `checksum covers 20 of 4096 bytes`. Bộ decode tính lại và khớp cả ba record. Record 1 có checksum `0x4a6fb233`, bằng nonce `0x4a6faea3` cộng tổng 912 của 20 byte đó. Record của page 1 có checksum bằng đúng nonce, vì 20 byte được lấy mẫu của page 1 đều bằng 0.

> Checksum này chỉ bắt được record bị ghi dở. Comment của `pager_cksum()` viết rằng sau mất điện, lỗi hay gặp nhất là một đầu của record bị đổi, nên chỉ cần lấy mẫu ([`pager.c` dòng 2245-2249](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2245-L2249)). Hai page có 20 byte lấy mẫu giống nhau thì có cùng checksum, dù phần còn lại khác. Ở lab này, page 3 và page 5 khác checksum vì tổng 20 byte khác nhau: 912 và 720. Ở lab mục 2.4, bảy page lá đầy từ page 3 tới page 9 có chung checksum `0x4a6fb233`.

Nonce đổi ở mỗi header mới. Theo [đặc tả, mục 3](https://www.sqlite.org/fileformat2.html#the_rollback_journal), dữ liệu cũ còn sót trên đĩa từ journal trước sẽ cho checksum sai với nonce mới, nên không bị chép nhầm vào database.

Phần `(a)` là journal giữa transaction. Header khi đó có 8 byte magic và 4 byte `nRec` đều bằng 0, còn bốn trường sau đã mang giá trị cuối. `writeJournalHdr()` ghi header như vậy khi `synchronous` khác `OFF`, journal không nằm trong RAM, và thiết bị không báo `SAFE_APPEND` ([recovery.md mục 3.3](../recovery.md#33-đặc-tính-thiết-bị-iocap)) ([`pager.c` dòng 1495-1502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1502)). Magic thật và `nRec` chỉ được ghi lúc commit, sau khi các record đã được sync (mục 2.2). Byte đầu của `mid.jnl` bằng 0, nên nếu process chết lúc đó, journal không được coi là cần rollback (mục 4.1). Dòng `differing offsets 0..11 (9 bytes)` cho thấy từ `(a)` sang `(b)` chỉ 12 byte đầu được ghi lại: 8 byte magic và byte cuối của `nRec`. Ba byte đầu của `nRec` bằng 0 ở cả hai bản.

Phần `(c)` tắt cờ `POWERSAFE_OVERWRITE` (PSOW) bằng tham số `psow=0`. Thiết bị có PSOW thì khi ghi một vùng byte, không byte nào ngoài vùng đó bị đổi, kể cả khi mất điện ngay lúc ghi ([tài liệu PSOW](https://www.sqlite.org/psow.html)). Với PSOW, pager dùng sector 512 byte, bất kể VFS báo sector bao nhiêu ([`pager.c` dòng 2791-2805](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2791-L2805)). Không có PSOW, pager dùng sector của VFS, là 4096 byte ở unix VFS. Trường sector size đổi từ 512 thành 4096, header dài 4096 byte, và record đầu dời từ offset 512 tới 4096. Ba record giữ nguyên từng byte.

### 2.2. Các bước của một commit

Một commit ở `DELETE` mode với `synchronous=FULL` đi qua bảy bước. Bản gốc được ghi rồi sync trước, file database bị ghi đè sau, và journal bị xoá cuối cùng:

<p align="center">
  <img src="images/commit_steps.svg" alt="Bảy bước của một commit ở journal mode DELETE với synchronous FULL: lấy RESERVED lock rồi ghi header journal có magic và nRec bằng 0, ghi bản gốc của page bị sửa, lấy EXCLUSIVE lock rồi ghi bản gốc page 1, sync journal và thư mục, ghi magic cùng nRec rồi sync journal lần nữa, ghi page mới vào file database rồi sync, xoá journal. Xoá journal là điểm commit. Bên trái là trạng thái của pager lúc chạy mỗi bước, bên phải là các lời gọi sync">
</p>

Pager theo dõi transaction bằng một state machine bảy trạng thái, khai báo ở [`pager.c` dòng 351-357](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L351-L357). Bảng dưới tóm tắt comment mô tả từng trạng thái ([dòng 172-300](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L172-L300)):

<div align="center">

| `eState` | Trạng thái | Điều đang đúng |
|---:|:---|:---|
| 0 | `OPEN` | Chưa có transaction, chưa biết kích thước database |
| 1 | `READER` | Có SHARED lock, đọc được database |
| 2 | `WRITER_LOCKED` | Đã có lock để ghi, chưa sửa page nào, chưa ghi gì vào journal |
| 3 | `WRITER_CACHEMOD` | Đã sửa page trong cache, header journal đã ghi nhưng chưa sync |
| 4 | `WRITER_DBMOD` | Journal đã sync, file database có thể đã bị ghi |
| 5 | `WRITER_FINISHED` | Mọi page đã ghi và sync, chỉ còn kết thúc journal |
| 6 | `ERROR` | Lỗi I/O làm cache không còn đáng tin |

</div>

Lock ở đây là lock trên cả file database. Unix VFS dựng năm mức lock từ POSIX lock `fcntl()` trên vài byte ở offset 1 GiB của file ([`os.h` dòng 160-166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h#L160-L166)). SHARED cho phép đọc, và nhiều connection giữ cùng lúc được. RESERVED báo connection sắp ghi. Chỉ một connection giữ được nó, nhưng connection khác vẫn lấy SHARED được. PENDING chặn SHARED mới trong lúc chờ reader cũ xong. EXCLUSIVE là lock duy nhất trên file, cần có để ghi file database ([tài liệu locking, mục 3.0](https://www.sqlite.org/lockingv3.html#locking)). Các byte lock nằm ở [locking.md mục 3](../../concurrency/locking/locking.md#3-byte-lock-trên-file-database), và cách các connection chờ nhau nằm ở [mục 6](../../concurrency/locking/locking.md#6-sqlite_busy-và-busy-handler).

Chương trình dưới đây chạy một lệnh `INSERT` một row ở `DELETE` mode, `synchronous=FULL`, và in mọi lời gọi hệ thống trên file của lệnh đó. Nó `#include "sqlite3.c"` và đăng ký một VFS shim làm VFS mặc định. Shim chuyển mọi lời gọi xuống unix VFS, và trước mỗi lời gọi nó in `Pager.eState`, `Pager.eLock` cùng nội dung byte sắp ghi. Bản build bật `SQLITE_ENABLE_IOTRACE`, nên pager tự in các sự kiện I/O của nó. `strace` ghi lời gọi hệ thống, rồi chương trình ghép ba nguồn thành một bảng. `gdb` in call stack của hai lời gọi lock.

<details>
<summary>Code</summary>

```bash
# Shows every file syscall of one autocommit single-row INSERT in
# journal_mode=DELETE, synchronous=FULL (SQLite 3.53.4, unix VFS), with the
# pager state and lock level at the moment of each syscall.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash jseq-commit.sh
#
# Method: a C program that includes sqlite3.c (built with SQLITE_ENABLE_IOTRACE
# and HAVE_FDATASYNC=1, as the configure build of the CLI) registers a
# pass-through VFS shim as the default VFS. Before each VFS call the shim prints
# one line to unbuffered stdout: the method, the file, a decode of the bytes
# written (from the buffer and the pager's journalOff/journalHdr), and
# Pager.eState / Pager.eLock of the main database. sqlite3IoTrace prints the
# pager's own IOTRACE events. strace traces the file syscalls plus write(1), so
# hook lines and syscalls interleave in program order. A second run without the
# shim checks that the shim does not change the syscall sequence.
set -e
cat > commit.c <<'EOF'
#include "sqlite3.c"
#include <stdarg.h>

static Pager *gp;     /* pager of the main database */
static int on;        /* print only inside the measured statement */
static u32 lastPgno;  /* page number of the journal record being written */
static sqlite3_vfs *real;
static sqlite3_vfs shim_vfs;
static const char *stname[] = {"OPEN","READER","WRITER_LOCKED",
  "WRITER_CACHEMOD","WRITER_DBMOD","WRITER_FINISHED","ERROR"};
static const char *lkname[] = {"NO_LOCK","SHARED","RESERVED","PENDING",
  "EXCLUSIVE","UNKNOWN"};

static void out(const char *tag, const char *body){
  printf("%s %s | %s %s\n", tag, body, stname[gp->eState], lkname[gp->eLock]);
}

/* IOTRACE hook: drop pointer arguments, keep event name and numbers. */
static void iot(const char *fmt, ...){
  char b[300], o[300] = "", *tok, *save; va_list ap;
  if( !on ) return;
  va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
  b[strcspn(b, "\n")] = 0;
  for(tok = strtok_r(b, " ", &save); tok; tok = strtok_r(0, " ", &save)){
    if( strncmp(tok, "0x", 2)==0 ) continue;
    if( o[0] ) strcat(o, " ");
    strcat(o, tok);
  }
  out("@T", o);
}

static void vline(const char *fmt, ...){
  char b[300]; va_list ap;
  if( !on ) return;
  va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
  out("@V", b);
}

static u32 get4(const u8 *p){ return ((u32)p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3]; }

typedef struct ShimFile { sqlite3_file base; const char *kind; sqlite3_file *r; } ShimFile;
#define R(f) (((ShimFile*)(f))->r)
#define K(f) (((ShimFile*)(f))->kind)
#define ISJ(f) (strcmp(K(f), "journal")==0)

static int xClose(sqlite3_file *f){
  vline("xClose %s", K(f));
  return R(f)->pMethods->xClose(R(f));
}
static int xRead(sqlite3_file *f, void *p, int n, sqlite3_int64 off){
  if( ISJ(f) && n==8 ) vline("xRead %s: next-header magic (stale header?)", K(f));
  else if( !ISJ(f) && off==24 && n==16 ) vline("xRead %s: bytes 24..39 (change counter...)", K(f));
  else vline("xRead %s", K(f));
  return R(f)->pMethods->xRead(R(f), p, n, off);
}
static int xWrite(sqlite3_file *f, const void *p, int n, sqlite3_int64 off){
  const u8 *a = p;
  if( ISJ(f) && n==12 && off==gp->journalHdr ){
    vline("xWrite %s: header: magic %08x.., nRec %u", K(f), get4(a), get4(a+8));
  }else if( ISJ(f) && n>=28 && off==gp->journalHdr ){
    vline("xWrite %s: header: magic %08x.., nRec %08x, nonce %08x, dbsize %u, sector %u, page %u",
          K(f), get4(a), get4(a+8), get4(a+12), get4(a+16), get4(a+20), get4(a+24));
  }else if( ISJ(f) && n==4 && off==gp->journalOff ){
    lastPgno = get4(a);
    vline("xWrite %s: record: pgno %u", K(f), lastPgno);
  }else if( ISJ(f) && n==gp->pageSize && off==gp->journalOff+4 ){
    if( lastPgno==1 ) vline("xWrite %s: record: image of page 1 (counter %u)", K(f), get4(a+24));
    else vline("xWrite %s: record: image of page %u", K(f), lastPgno);
  }else if( ISJ(f) && n==4 && off==gp->journalOff+4+gp->pageSize ){
    vline("xWrite %s: record: checksum %08x", K(f), get4(a));
  }else if( !ISJ(f) && n==gp->pageSize && off==0 ){
    vline("xWrite %s: page 1 (counter %u)", K(f), get4(a+24));
  }else if( !ISJ(f) && n==gp->pageSize ){
    vline("xWrite %s: page %lld", K(f), off/n+1);
  }else{
    vline("xWrite %s", K(f));
  }
  return R(f)->pMethods->xWrite(R(f), p, n, off);
}
static int xTruncate(sqlite3_file *f, sqlite3_int64 sz){
  vline("xTruncate %s %lld", K(f), sz);
  return R(f)->pMethods->xTruncate(R(f), sz);
}
static int xSync(sqlite3_file *f, int fl){
  vline("xSync %s", K(f));
  return R(f)->pMethods->xSync(R(f), fl);
}
static int xFileSize(sqlite3_file *f, sqlite3_int64 *p){
  vline("xFileSize %s", K(f));
  return R(f)->pMethods->xFileSize(R(f), p);
}
static int xLock(sqlite3_file *f, int l){
  vline("xLock %s %s", K(f), lkname[l]);
  return R(f)->pMethods->xLock(R(f), l);
}
static int xUnlock(sqlite3_file *f, int l){
  vline("xUnlock %s %s", K(f), lkname[l]);
  return R(f)->pMethods->xUnlock(R(f), l);
}
static int xCheckReservedLock(sqlite3_file *f, int *p){
  vline("xCheckReservedLock %s", K(f));
  return R(f)->pMethods->xCheckReservedLock(R(f), p);
}
static int xFileControl(sqlite3_file *f, int op, void *p){
  if( op==SQLITE_FCNTL_HAS_MOVED ) vline("xFileControl %s HAS_MOVED", K(f));
  else vline("xFileControl %s op=%d", K(f), op);
  return R(f)->pMethods->xFileControl(R(f), op, p);
}
static int xSectorSize(sqlite3_file *f){ return R(f)->pMethods->xSectorSize(R(f)); }
static int xDeviceCharacteristics(sqlite3_file *f){ return R(f)->pMethods->xDeviceCharacteristics(R(f)); }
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
  if( fl & SQLITE_OPEN_MAIN_DB ) s->kind = "db";
  else if( fl & SQLITE_OPEN_MAIN_JOURNAL ) s->kind = "journal";
  else s->kind = "other";
  if( gp ) vline("xOpen %s", s->kind);
  rc = real->xOpen(real, z, s->r, fl, o);
  s->base.pMethods = s->r->pMethods ? &shim_io : 0;
  return rc;
}
static int vDelete(sqlite3_vfs *v, const char *z, int ds){
  (void)v; vline("xDelete journal: dirSync %d", ds);
  return real->xDelete(real, z, ds);
}
static int vAccess(sqlite3_vfs *v, const char *z, int fl, int *o){
  (void)v; vline("xAccess %s", strrchr(z, '-') ? strrchr(z, '-')+1 : "?");
  return real->xAccess(real, z, fl, o);
}
static int vFull(sqlite3_vfs *v, const char *z, int n, char *o){ (void)v; return real->xFullPathname(real, z, n, o); }
static int vRand(sqlite3_vfs *v, int n, char *o){ (void)v; return real->xRandomness(real, n, o); }
static int vSleep(sqlite3_vfs *v, int n){ (void)v; return real->xSleep(real, n); }
static int vTime(sqlite3_vfs *v, double *o){ (void)v; return real->xCurrentTime(real, o); }
static int vErr(sqlite3_vfs *v, int n, char *o){ (void)v; return real->xGetLastError(real, n, o); }
static int vTime64(sqlite3_vfs *v, sqlite3_int64 *o){ (void)v; return real->xCurrentTimeInt64(real, o); }

static void ex(sqlite3 *db, const char *sql){
  char *err = 0;
  if( sqlite3_exec(db, sql, 0, 0, &err)!=SQLITE_OK ){ printf("error: %s\n", err); exit(1); }
}
static void show(sqlite3 *db, const char *sql){
  sqlite3_stmt *st;
  sqlite3_prepare_v2(db, sql, -1, &st, 0);
  while( sqlite3_step(st)==SQLITE_ROW ) printf("%s -> %s\n", sql, sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
}

int main(int argc, char **argv){
  sqlite3 *db;
  setvbuf(stdout, 0, _IONBF, 0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  if( argc>1 && strcmp(argv[1], "shim")==0 ){
    real = sqlite3_vfs_find(0);
    shim_vfs = *real;
    shim_vfs.szOsFile = (int)sizeof(ShimFile) + real->szOsFile;
    shim_vfs.zName = "shim";
    shim_vfs.pNext = 0;
    shim_vfs.xOpen = vOpen; shim_vfs.xDelete = vDelete; shim_vfs.xAccess = vAccess;
    shim_vfs.xFullPathname = vFull; shim_vfs.xRandomness = vRand; shim_vfs.xSleep = vSleep;
    shim_vfs.xCurrentTime = vTime; shim_vfs.xGetLastError = vErr;
    shim_vfs.xCurrentTimeInt64 = vTime64;
    sqlite3_vfs_register(&shim_vfs, 1);
  }
  sqlite3IoTrace = iot;
  sqlite3_open("t.db", &db);
  gp = sqlite3BtreePager(db->aDb[0].pBt);
  ex(db, "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL;");
  show(db, "PRAGMA journal_mode");
  show(db, "PRAGMA synchronous");
  ex(db, "CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT);"
         "INSERT INTO t VALUES(1, 'one');");
  printf("page size %lld, pager sectorSize %d, IOCAP 0x%x\n", (long long)gp->pageSize,
         gp->sectorSize, sqlite3OsDeviceCharacteristics(gp->fd));
  printf("@BEGIN\n");
  on = 1;
  ex(db, "INSERT INTO t VALUES(2, 'two')");
  on = 0;
  printf("@END\n");
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DSQLITE_ENABLE_IOTRACE -DHAVE_FDATASYNC=1 commit.c -lm -o commit
TRACE=openat,close,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl,newfstatat,write
for mode in shim noshim; do
  mkdir run-$mode
  (cd run-$mode && strace -y -s 400 -o trace.txt -e trace=$TRACE ../commit $mode > stdout.txt)
done
grep -v '^@' run-shim/stdout.txt

python3 - <<'PY'
import os, re

def parse(d):
    cwd = os.path.abspath(d)
    def base(p):
        p = os.path.normpath(p)
        return '.' if p == cwd else os.path.basename(p)
    rows, on = [], False
    for line in open(os.path.join(d, 'trace.txt')):
        line = line.rstrip('\n')
        m = re.match(r'write\(1<[^>]*>, "(.*)", \d+\) += \d+$', line)
        if m:
            s = m.group(1).replace('\\n', '')
            if s == '@BEGIN': on = True
            elif s == '@END': on = False
            elif on and s.startswith('@'): rows.append(('hook', s))
            continue
        if not on or line.startswith('+++'):
            continue
        name = line.split('(', 1)[0]
        fdm = re.match(r'\w+\((\d+|AT_FDCWD)<([^>]*)>', line)
        strs = re.findall(r'"([^"]*)"', line)
        if name in ('openat', 'unlink') or (name == 'newfstatat' and strs and strs[0]):
            f = base(strs[0])
        else:
            f = base(fdm.group(2))
        arg = ''
        if name in ('pread64', 'pwrite64'):
            n, off, ret = re.search(r', (\d+), (\d+)\) += (-?\d+)', line).groups()
            arg = 'off=%s len=%s' % (off, n) + ('' if ret == n else ' ret=%s' % ret)
        elif name == 'fcntl':
            t, st, ln = re.search(r'l_type=(\w+).*l_start=(\d+), l_len=(\d+)', line).groups()
            st, ln = int(st), int(ln)
            what = {(0x40000000, 1): 'PENDING', (0x40000001, 1): 'RESERVED',
                    (0x40000002, 510): 'SHARED range', (0x40000000, 2): 'PENDING+RESERVED',
                    (0, 0): 'whole file'}[(st, ln)]
            arg = '%s %s' % (t, what)
        elif name == 'newfstatat':
            arg = 'ENOENT' if 'ENOENT' in line else 'exists'
        rows.append(('sys', name, f, arg))
    return rows

shim, noshim = parse('run-shim'), parse('run-noshim')
seq = lambda rows: [r for r in rows if r[0] == 'sys']
print('syscalls in the INSERT: %d; same sequence without the shim: %s'
      % (len(seq(shim)), 'yes' if seq(shim) == seq(noshim) else 'NO'))

# Events printed before their I/O attach to the next syscall row, events printed
# after their I/O (pager.c prints them after the call) attach to the previous row.
AFTER = ('LOCK', 'UNLOCK', 'JOUT', 'PGOUT', 'DBSYNC')
table, pend, vfs, state = [], [], '', ''
for r in shim:
    if r[0] == 'hook':
        body, st = r[1].rsplit(' | ', 1)
        tag, body = body.split(' ', 1)
        if tag == '@T':
            if body.split()[0] in AFTER and table: table[-1][4].append(body)
            else: pend.append(body)
        else:
            vfs, state, newcall = body, st, True
        continue
    table.append([r[1], r[2], r[3], vfs if newcall else '"', pend, state])
    pend, newcall = [], False

print('%-2s %-10s %-12s %-24s %-26s %-22s %-18s %s' % ('#', 'syscall', 'file', 'args',
      'eState eLock (before)', 'VFS call', 'IOTRACE', 'content (shim decode)'))
for i, (name, f, arg, v, ev, st) in enumerate(table, 1):
    call, _, what = v.partition(': ')
    print(('%-2d %-10s %-12s %-24s %-26s %-22s %-18s %s' % (i, name, f, arg, st, call,
          ', '.join(ev), what)).rstrip())
PY

# Who takes EXCLUSIVE and who drops the last lock: a -O0 -g build under gdb,
# breakpoints active only inside the measured INSERT (on==1).
gcc -O0 -g -DSQLITE_ENABLE_IOTRACE -DHAVE_FDATASYNC=1 commit.c -lm -o commit_g
mkdir run-gdb
(cd run-gdb && gdb -q -batch -ex 'break unixLock if eFileLock==4 && on==1' \
  -ex 'break syncJournal if on==1' -ex 'break unixUnlock if eFileLock==0 && on==1' \
  -ex run -ex 'bt 6' -ex continue -ex 'print pPager->eLock' -ex continue \
  -ex 'bt 12' -ex continue --args ../commit_g noshim > gdb.txt 2>&1)
python3 - <<'PY'
import re
txt = open('run-gdb/gdb.txt').read()
hits = re.split(r'^Breakpoint (\d+), ', txt, flags=re.M)
for n, body in zip(hits[1::2], hits[2::2]):
    frames = re.findall(r'^#\d+ +(?:0x[0-9a-f]+ in )?(\w+) \(', body, re.M)
    if n == '1':
        print('gdb: unixLock(EXCLUSIVE) called from: ' + ' <- '.join(frames[1:]))
    if n == '2':
        print('gdb: Pager.eLock on entry to syncJournal(): %s (4 = EXCLUSIVE_LOCK)'
              % re.search(r'^\$1 = (\d+)', body, re.M).group(1))
    if n == '3':
        print('gdb: unixUnlock(NO_LOCK) called from: ' + ' <- '.join(frames[1:]))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash jseq-commit.sh
# -> PRAGMA journal_mode -> delete
# -> PRAGMA synchronous -> 2
# -> page size 4096, pager sectorSize 512, IOCAP 0x9000
# -> syscalls in the INSERT: 36; same sequence without the shim: yes
# -> #  syscall    file         args                     eState eLock (before)      VFS call               IOTRACE            content (shim decode)
# -> 1  fcntl      t.db         F_RDLCK PENDING          OPEN NO_LOCK               xLock db SHARED
# -> 2  fcntl      t.db         F_RDLCK SHARED range     OPEN NO_LOCK               "
# -> 3  fcntl      t.db         F_UNLCK PENDING          OPEN NO_LOCK               "                      LOCK 1
# -> 4  newfstatat t.db-journal ENOENT                   OPEN SHARED                xAccess journal
# -> 5  pread64    t.db         off=24 len=16            OPEN SHARED                xRead db               CKVERS 16          bytes 24..39 (change counter...)
# -> 6  newfstatat t.db-wal     ENOENT                   OPEN SHARED                xAccess wal
# -> 7  newfstatat t.db         exists                   OPEN SHARED                xFileSize db
# -> 8  fcntl      t.db         F_WRLCK RESERVED         READER SHARED              xLock db RESERVED      LOCK 2
# -> 9  newfstatat t.db         exists                   WRITER_LOCKED RESERVED     xFileControl db HAS_MOVED
# -> 10 newfstatat t.db         exists                   WRITER_LOCKED RESERVED     xOpen journal
# -> 11 openat     t.db-journal                          WRITER_LOCKED RESERVED     "
# -> 12 newfstatat t.db-journal exists                   WRITER_LOCKED RESERVED     "
# -> 13 pwrite64   t.db-journal off=0 len=512            WRITER_LOCKED RESERVED     xWrite journal         JHDR 0 512         header: magic 00000000.., nRec 00000000, nonce 56534155, dbsize 2, sector 512, page 4096
# -> 14 pwrite64   t.db-journal off=512 len=4            WRITER_CACHEMOD RESERVED   xWrite journal                            record: pgno 2
# -> 15 pwrite64   t.db-journal off=516 len=4096         WRITER_CACHEMOD RESERVED   xWrite journal                            record: image of page 2
# -> 16 pwrite64   t.db-journal off=4612 len=4           WRITER_CACHEMOD RESERVED   xWrite journal         JOUT 2 512 4096    record: checksum 56534155
# -> 17 fcntl      t.db         F_WRLCK PENDING          WRITER_CACHEMOD RESERVED   xLock db EXCLUSIVE
# -> 18 fcntl      t.db         F_WRLCK SHARED range     WRITER_CACHEMOD RESERVED   "                      LOCK 4
# -> 19 pwrite64   t.db-journal off=4616 len=4           WRITER_CACHEMOD EXCLUSIVE  xWrite journal                            record: pgno 1
# -> 20 pwrite64   t.db-journal off=4620 len=4096        WRITER_CACHEMOD EXCLUSIVE  xWrite journal                            record: image of page 1 (counter 2)
# -> 21 pwrite64   t.db-journal off=8716 len=4           WRITER_CACHEMOD EXCLUSIVE  xWrite journal         JOUT 1 4616 4096   record: checksum 56534155
# -> 22 pread64    t.db-journal off=9216 len=8 ret=0     WRITER_CACHEMOD EXCLUSIVE  xRead journal                             next-header magic (stale header?)
# -> 23 fdatasync  t.db-journal                          WRITER_CACHEMOD EXCLUSIVE  xSync journal          JSYNC
# -> 24 openat     .                                     WRITER_CACHEMOD EXCLUSIVE  "
# -> 25 fdatasync  .                                     WRITER_CACHEMOD EXCLUSIVE  "
# -> 26 close      .                                     WRITER_CACHEMOD EXCLUSIVE  "
# -> 27 pwrite64   t.db-journal off=0 len=12             WRITER_CACHEMOD EXCLUSIVE  xWrite journal         JHDR 0             header: magic d9d505f9.., nRec 2
# -> 28 fdatasync  t.db-journal                          WRITER_CACHEMOD EXCLUSIVE  xSync journal          JSYNC
# -> 29 pwrite64   t.db         off=0 len=4096           WRITER_DBMOD EXCLUSIVE     xWrite db              PGOUT 1            page 1 (counter 3)
# -> 30 pwrite64   t.db         off=4096 len=4096        WRITER_DBMOD EXCLUSIVE     xWrite db              PGOUT 2            page 2
# -> 31 fdatasync  t.db                                  WRITER_DBMOD EXCLUSIVE     xSync db               DBSYNC
# -> 32 close      t.db-journal                          WRITER_FINISHED EXCLUSIVE  xClose journal
# -> 33 unlink     t.db-journal                          WRITER_FINISHED EXCLUSIVE  xDelete journal                           dirSync 0
# -> 34 fcntl      t.db         F_RDLCK SHARED range     WRITER_FINISHED EXCLUSIVE  xUnlock db SHARED
# -> 35 fcntl      t.db         F_UNLCK PENDING+RESERVED WRITER_FINISHED EXCLUSIVE  "                      UNLOCK 1
# -> 36 fcntl      t.db         F_UNLCK whole file       READER SHARED              xUnlock db NO_LOCK     UNLOCK 0
# -> gdb: unixLock(EXCLUSIVE) called from: sqlite3OsLock <- pagerLockDb <- pager_wait_on_lock <- sqlite3PagerExclusiveLock <- vdbeCommit
# -> gdb: Pager.eLock on entry to syncJournal(): 4 (4 = EXCLUSIVE_LOCK)
# -> gdb: unixUnlock(NO_LOCK) called from: sqlite3OsUnlock <- pagerUnlockDb <- pager_unlock <- pagerUnlockAndRollback <- pagerUnlockIfUnused <- sqlite3PagerUnrefPageOne <- releasePageOne <- unlockBtreeIfUnused <- btreeEndTransaction <- sqlite3BtreeCommitPhaseTwo <- vdbeCommit
```

</details>

Các cột của bảng:

<div align="center">

| Cột | Nghĩa |
|:---|:---|
| `#` | Thứ tự lời gọi hệ thống trong lệnh `INSERT` |
| `syscall`, `file`, `args` | Lời gọi, file, và đối số chính: offset và độ dài, hay vùng byte bị lock |
| `eState eLock (before)` | Trạng thái pager và mức lock ngay trước lời gọi VFS |
| `VFS call` | Phương thức VFS sinh ra lời gọi. Dấu `"` là cùng lời gọi VFS với dòng trên |
| `IOTRACE` | Sự kiện pager tự in: `LOCK`/`UNLOCK` kèm mức mới, `JHDR` ghi header, `JOUT` ghi record, `JSYNC`, `PGOUT` ghi page database, `DBSYNC`, `CKVERS` đọc bộ đếm thay đổi |
| `content` | Shim giải mã byte được ghi: trường header, hay phần của record |

</div>

Dòng `same sequence without the shim: yes` cho thấy shim không đổi lời gọi nào. Bảng dưới gom 36 lời gọi thành các bước, kèm chỗ trong source:

<div align="center">

| Dòng | Việc | Source |
|---:|:---|:---|
| 1-7 | Lấy SHARED, kiểm hot journal, đọc 16 byte từ offset 24 để biết file có đổi không, tìm file `-wal`, lấy kích thước file. Pager sang `READER` | [`pager.c` dòng 5455-5456](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5455-L5456), [dòng 5503](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5503) |
| 8 | Lấy RESERVED: write lock trên byte `0x40000001`. Pager sang `WRITER_LOCKED` | [`pager.c` dòng 6002](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6002), [dòng 6018](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6018) |
| 9-12 | Kiểm file database chưa bị đổi tên, mở journal với `O_CREAT` | [`pager.c` dòng 5901-5917](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5901-L5917) |
| 13 | Ghi header 512 byte, magic và `nRec` đều bằng 0. Pager sang `WRITER_CACHEMOD` | [`pager.c` dòng 1495-1502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1502), [dòng 5945](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5945) |
| 14-16 | Record page 2, page lá chứa row mới: số page, nội dung gốc, checksum | [`pager.c` dòng 6062-6066](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6062-L6066) |
| 17-18 | Lấy EXCLUSIVE: write lock trên PENDING rồi trên vùng SHARED | [`vdbeaux.c` dòng 2973](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2973) |
| 19-21 | Record page 1, trước khi tăng bộ đếm thay đổi | [`pager.c` dòng 6636](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6636) |
| 22 | Đọc 8 byte ở offset 9216 tìm header cũ còn sót, không có gì | [`pager.c` dòng 4380-4388](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4380-L4388) |
| 23 | Sync journal lần 1, chỉ khi `synchronous` từ `FULL` trở lên | [`pager.c` dòng 4401-4406](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401-L4406) |
| 24-26 | Sync thư mục chứa journal, bên trong lần sync đầu của journal mới tạo | [`os_unix.c` dòng 3941-3953](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3941-L3953) |
| 27 | Ghi 12 byte đầu header: magic thật và `nRec` bằng 2 | [`pager.c` dòng 4407-4410](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4407-L4410) |
| 28 | Sync journal lần 2. Pager sang `WRITER_DBMOD` | [`pager.c` dòng 4413-4419](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4413-L4419), [dòng 4438](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4438) |
| 29-30 | Ghi page 1 và page 2 vào file database, theo thứ tự số page | [`pager.c` dòng 6696](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6696) |
| 31 | Sync file database. Pager sang `WRITER_FINISHED` | [`pager.c` dòng 6446-6456](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6446-L6456), [dòng 6727](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6727) |
| 32-33 | Đóng và xoá journal | [`pager.c` dòng 2118-2120](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2118-L2120) |
| 34-36 | Về SHARED, rồi bỏ mọi lock. Pager về `READER` rồi `OPEN` | [`pager.c` dòng 2170-2176](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2170-L2176) |

</div>

Ba quy tắc làm nên thứ tự này:

- **Journal sync xong mới ghi file database.** `syncJournal()` chạy trước khi `pager_write_pagelist()` ghi page nào vào file database ([`pager.c` dòng 6658](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6658), [dòng 6696](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6696)). Mất điện khi file database mới ghi được một nửa thì bản gốc đã nằm sẵn trên đĩa.
- **`nRec` được ghi sau lần sync đầu.** Comment trong `syncJournal()` giải thích: sync trước *"ensures that all data has really hit the disk before nRec is updated to mark it as a candidate for rollback"* ([`pager.c` dòng 4390-4393](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4390-L4393)). Nếu `nRec` lên đĩa trước record, rollback sau mất điện có thể chép rác vào database. `synchronous=NORMAL` bỏ lần sync này. Khi đó checksum là lớp bảo vệ duy nhất trước record ghi dở ([tài liệu atomic commit, mục 6.2](https://www.sqlite.org/atomiccommit.html#_dealing_with_garbage_written_into_journal_files)).
- **Thư mục được sync một lần cho mỗi journal mới tạo.** Unix VFS đặt cờ `UNIXFILE_DIRSYNC` khi mở journal với `O_CREAT` ([`os_unix.c` dòng 6569-6573](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6569-L6573)). Lần sync đầu của file đó sync luôn thư mục rồi xoá cờ (dòng 24-26). Không có bước này, sau mất điện, file journal có thể không còn trong thư mục, và không có gì để rollback.

Thời điểm lấy EXCLUSIVE thì là thứ tự code đi theo, source không ghi lý do. [Tài liệu atomic commit, mục 3.8](https://www.sqlite.org/atomiccommit.html#_obtaining_an_exclusive_lock) chỉ đòi EXCLUSIVE trước khi ghi vào file database. `vdbeCommit()` lấy nó sớm hơn: nó xin EXCLUSIVE cho mọi database có transaction ghi, trước commit hook và trước `sqlite3BtreeCommitPhaseOne()`, tức trước khi page 1 vào journal ([`vdbeaux.c` dòng 2948-2979](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2948-L2979)). Không lấy được lock thì hàm trả lỗi ngay ở [dòng 2977-2979](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L2977-L2979), trước hai bước đó. Dòng `gdb:` đầu in call stack của lần lock này. Dòng thứ hai cho thấy `Pager.eLock` đã là 4 khi vào `syncJournal()`, nên lời gọi `sqlite3PagerExclusiveLock()` ở [`pager.c` dòng 4341](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4341) không làm gì. `syncJournal()` chỉ tự lấy EXCLUSIVE khi nó chạy sớm hơn, lúc spill page giữa transaction ([page_cache.md mục 5.3](../../page_cache/page_cache.md#53-spill-ở-rollback-journal-và-wal)).

Mọi lần sync trong trace là `fdatasync()`, kể cả sync thư mục. Bản build định nghĩa `HAVE_FDATASYNC`, như bản build của CLI bằng `configure`. Thiếu macro này, `os_unix.c` thay `fdatasync` bằng `fsync` ([dòng 3738-3740](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L3738-L3740)).

### 2.3. Điểm commit

Ở `DELETE` mode, transaction được commit đúng lúc `unlink()` xoá journal. [Tài liệu atomic commit, mục 3.11](https://www.sqlite.org/atomiccommit.html#deleting_the_rollback_journal) viết: *"the rollback journal file is deleted. This is the instant where the transaction commits"*. Process chết trước lời gọi đó thì lần mở sau rollback. Chết sau lời gọi đó thì thay đổi còn nguyên.

Chương trình dưới đây kiểm điều đó ở từng bước. Database có một row với giá trị `before`, và lệnh `UPDATE` đổi giá trị đó thành `after`. Chương trình chạy lệnh này một lần không bị giết để lấy trace và hai bản chụp: `pre.db` trước transaction, `post.db` sau commit. Rồi với mỗi lời gọi đáng chú ý, nó chạy lại từ đầu trên bản sao mới và để `strace` giết process khi đi vào lời gọi đó. Ký hiệu `#n` là lần gọi thứ n của syscall đó kể từ khi process bắt đầu, và chính là giá trị `when=` truyền cho `strace`. Sau mỗi lần giết, một process `sqlite3` mới mở lại database, đọc giá trị, và chạy `integrity_check`. Chương trình in trạng thái file trước và sau khi mở lại. Bộ đếm `#n` tính cả các lời gọi của CLI lúc khởi động, nên chương trình tính nó từ trace không bị giết.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Kills the sqlite3 CLI with SIGKILL at each step of one DELETE-mode commit
# (strace crash injection), then reopens the database in a fresh process and
# shows whether the transaction survived or was rolled back.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash jcrash-commit.sh
set -u
export LC_ALL=C
W=$PWD
TS=openat,close,pread64,pwrite64,fdatasync,ftruncate,unlink,fcntl

cat > jc.py <<'PY'
import sys, re, os, hashlib
LOCKS = {(0x40000000, 1): 'PENDING', (0x40000001, 1): 'RESERVED',
         (0x40000002, 510): 'SHARED range', (0x40000000, 2): 'PENDING+RESERVED',
         (0, 0): 'whole file'}
def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()
def parse(path, d):
    # (syscall, args, return value) per line, run directory removed from paths
    out = []
    for ln in open(path):
        ln = ln.rstrip('\n').replace(d + '/', '').replace(d, '.')
        m = re.match(r'(\w+)\((.*)\)\s+= (.*)$', ln)
        if m:
            out.append((m.group(1), m.group(2), m.group(3)))
    return out
def short(name, args, ret):
    fd = re.match(r'(\d+)<([^>]*)>', args)
    f = fd.group(2) if fd else ''
    if name in ('pwrite64', 'pread64'):
        n, off = args.rsplit(', ', 2)[1:]
        s = '%-12s %4s bytes at %s' % (f, n, off)
        if int(n) <= 12 and (name == 'pwrite64' or ret.strip() == n):
            data = re.search(r'"(.*)"', args).group(1)
            b = data.encode('latin1').decode('unicode_escape').encode('latin1')
            s += ' [' + b.hex() + ']'
        return s
    if name == 'fcntl':
        c = 'GETLK ' if 'F_GETLK' in args else ''
        t = c + re.search(r'l_type=(\w+)', args).group(1)
        st = int(re.search(r'l_start=(\d+)', args).group(1))
        ln = int(re.search(r'l_len=(\d+)', args).group(1))
        return '%-12s %-13s %s' % (f, t, LOCKS.get((st, ln), '%x+%d' % (st, ln)))
    if name == 'openat':
        p = re.search(r'"([^"]*)"', args).group(1)
        mode = 'create' if 'O_CREAT' in args else 'rdwr' if 'O_RDWR' in args else 'rdonly'
        return '%-12s %s' % (p, mode)
    if name == 'unlink':
        return re.search(r'"([^"]*)"', args).group(1)
    if name == 'ftruncate':
        return '%-12s to %s' % (f, args.rsplit(', ', 1)[1])
    return f
def steps(path, d, first):
    # syscalls from the first one whose line contains `first`, numbered;
    # each also gets its ordinal among calls of the same syscall since the
    # process started (the n of strace's inject=...:when=n)
    seen, k, out = {}, 0, []
    for n, a, r in parse(path, d):
        seen[n] = seen.get(n, 0) + 1
        if k == 0 and n == 'openat' and first in a:
            k = 1
        if k:
            out.append((k, n, seen[n], short(n, a, r), r))
            k += 1
    return out
cmd, args = sys.argv[1], sys.argv[2:]
if cmd == 'list':          # list TRACE DIR FIRST all|key|db
    for k, n, o, s, r in steps(args[0], args[1], args[2]):
        key = n in ('fdatasync', 'unlink') or (n == 'pwrite64' and s.endswith(']') and ' at 0 ' in s)
        if args[3] == 'all' or (args[3] == 'key' and key):
            print('%2d %-9s #%-2d %s' % (k, n, o, s))
        elif args[3] == 'db' and s.startswith('t.db'):
            print('%2d %-9s %s' % (k, n, s))
            if n == 'unlink':
                break
elif cmd == 'after':       # after TRACE DIR SYSCALL: syscall and ordinal of the call after SYSCALL
    st = steps(args[0], args[1], 't.db-journal", O_RDWR|O_CREAT')
    i = [x[1] for x in st].index(args[2])
    print('%s:%d' % (st[i + 1][1], st[i + 1][2]))
elif cmd == 'died':        # died TRACE DIR: the step the process entered when killed
    k, n, o, s, r = steps(args[0], args[1], 't.db-journal", O_RDWR|O_CREAT')[-1]
    print('step %d %s #%d %s = %s' % (k, n, o, ' '.join(s.split(' [')[0].split()), r))
elif cmd == 'state':       # state PRE POST: journal size, byte 0, nRec; db vs pre/post
    if os.path.exists('t.db-journal'):
        j = open('t.db-journal', 'rb').read()
        js = 'journal %d B, byte0=%s, nRec=%s' % (len(j), j[:1].hex() or '--',
             int.from_bytes(j[8:12], 'big') if len(j) >= 12 else '-')
    else:
        js = 'journal gone'
    h = sha('t.db')
    who = 'pre' if h == sha(args[0]) else 'post' if h == sha(args[1]) else 'other'
    print('%s | db sha256 %s.. = %s' % (js, h[:12], who))
PY

mkdir base && cd base
sqlite3 t.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT); INSERT INTO t VALUES(1,'before');"
cd $W

run() {  # $1 = synchronous level, rest = extra strace arguments
    local s=$1; shift
    strace -y -x -s 16 -o trace.txt -e trace=$TS "$@" sqlite3 t.db ".testctrl prng_seed 7" \
        "PRAGMA journal_mode=DELETE" "PRAGMA synchronous=$s" \
        "SELECT 'in effect: journal_mode=' || (SELECT * FROM pragma_journal_mode) || ' synchronous=' || (SELECT * FROM pragma_synchronous)" \
        "UPDATE t SET v='after' WHERE id=1"
}
reopen() {  # fresh process: log of SQLITE_NOTICE_RECOVER_ROLLBACK (539), value, integrity
    strace -y -x -s 16 -o retrace.txt -e trace=$TS sqlite3 t.db ".log stdout" \
        "SELECT 'value=' || v FROM t" \
        "SELECT 'integrity_check=' || integrity_check FROM pragma_integrity_check" \
        | sed -e "s#$PWD/##" | paste -sd' '
}

for S in FULL NORMAL; do
    echo "=== synchronous=$S"
    mkdir $W/$S && cd $W/$S && cp $W/base/t.db t.db && cp t.db pre.db
    echo "PRAGMA journal_mode=DELETE returned: $(run $S | paste -sd' ' | sed 's/ in effect/; in effect/')"
    cp t.db post.db
    echo "pre.db  sha256 $(sha256sum pre.db | cut -c1-12).. value before (copy taken before the transaction)"
    echo "post.db sha256 $(sha256sum post.db | cut -c1-12).. value after  (copy taken after the uninjected commit)"
    if [ $S = FULL ]; then
        echo "uninjected commit, journal open to exit (#n = n-th call of that syscall in the process):"
        python3 -I ../jc.py list trace.txt $PWD 't.db-journal", O_RDWR|O_CREAT' all
    else
        echo "uninjected commit, header write, syncs and unlink only:"
        python3 -I ../jc.py list trace.txt $PWD 't.db-journal", O_RDWR|O_CREAT' key
    fi
    AFT=$(python3 -I ../jc.py after trace.txt $PWD unlink)
    echo "fdatasync calls: $(grep -c '^fdatasync' trace.txt); unlink calls: $(grep -c '^unlink' trace.txt); next traced call after unlink: ${AFT/:/ #}"
    cp pre.db u.db
    strace -o full.txt sqlite3 u.db ".testctrl prng_seed 7" "PRAGMA synchronous=$S" \
        "UPDATE t SET v='after' WHERE id=1"
    echo "next call after unlink in an unfiltered trace: $(grep -A1 '^unlink' full.txt | tail -1 | cut -d'(' -f1)"
    POINTS="fdatasync:1 fdatasync:2 fdatasync:3"
    [ $S = FULL ] && POINTS="pwrite64:8 $POINTS fdatasync:4"
    for P in $POINTS unlink:1 $AFT; do
        mkdir $W/$S-${P/:/-} && cd $W/$S-${P/:/-} && cp $W/base/t.db t.db
        ( run $S -e inject=${P%:*}:signal=KILL:when=${P#*:} >/dev/null ) 2>/dev/null
        echo "-- inject=${P%:*}:signal=KILL:when=${P#*:}, $(tail -1 trace.txt), $(python3 -I ../jc.py died trace.txt $PWD)"
        echo "   left:   $(python3 -I ../jc.py state $W/$S/pre.db $W/$S/post.db)"
        R=$(reopen)
        echo "   reopen: $R"
        echo "   after:  $(python3 -I ../jc.py state $W/$S/pre.db $W/$S/post.db)"
        if [ $S-$P = FULL-fdatasync:4 ]; then
            echo "   reopening process, calls on t.db and t.db-journal up to the unlink:"
            python3 -I ../jc.py list retrace.txt $PWD '"t.db"' db | sed 's/^/   /'
        fi
    done
    cd $W
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash jcrash-commit.sh
# -> === synchronous=FULL
# -> PRAGMA journal_mode=DELETE returned: delete; in effect: journal_mode=delete synchronous=2
# -> pre.db  sha256 fd4ed843e142.. value before (copy taken before the transaction)
# -> post.db sha256 a9b83570e96f.. value after  (copy taken after the uninjected commit)
# -> uninjected commit, journal open to exit (#n = n-th call of that syscall in the process):
# ->  1 openat    #23 t.db-journal create
# ->  2 pwrite64  #1  t.db-journal  512 bytes at 0
# ->  3 pwrite64  #2  t.db-journal    4 bytes at 512 [00000002]
# ->  4 pwrite64  #3  t.db-journal 4096 bytes at 516
# ->  5 pwrite64  #4  t.db-journal    4 bytes at 4612 [4a6faea3]
# ->  6 fcntl     #21 t.db         F_WRLCK       PENDING
# ->  7 fcntl     #22 t.db         F_WRLCK       SHARED range
# ->  8 pwrite64  #5  t.db-journal    4 bytes at 4616 [00000001]
# ->  9 pwrite64  #6  t.db-journal 4096 bytes at 4620
# -> 10 pwrite64  #7  t.db-journal    4 bytes at 8716 [4a6faea3]
# -> 11 pread64   #13 t.db-journal    8 bytes at 9216
# -> 12 fdatasync #1  t.db-journal
# -> 13 openat    #24 .            rdonly
# -> 14 fdatasync #2  .
# -> 15 close     #11 .
# -> 16 pwrite64  #8  t.db-journal   12 bytes at 0 [d9d505f920a163d700000002]
# -> 17 fdatasync #3  t.db-journal
# -> 18 pwrite64  #9  t.db         4096 bytes at 0
# -> 19 pwrite64  #10 t.db         4096 bytes at 4096
# -> 20 fdatasync #4  t.db
# -> 21 close     #12 t.db-journal
# -> 22 unlink    #1  t.db-journal
# -> 23 fcntl     #23 t.db         F_RDLCK       SHARED range
# -> 24 fcntl     #24 t.db         F_UNLCK       PENDING+RESERVED
# -> 25 fcntl     #25 t.db         F_UNLCK       whole file
# -> 26 close     #13 t.db
# -> fdatasync calls: 4; unlink calls: 1; next traced call after unlink: fcntl #23
# -> next call after unlink in an unfiltered trace: fcntl
# -> -- inject=pwrite64:signal=KILL:when=8, +++ killed by SIGKILL +++, step 16 pwrite64 #8 t.db-journal 12 bytes at 0 = ?
# ->    left:   journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# ->    reopen: value=before integrity_check=ok
# ->    after:  journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=1, +++ killed by SIGKILL +++, step 12 fdatasync #1 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# ->    reopen: value=before integrity_check=ok
# ->    after:  journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=2, +++ killed by SIGKILL +++, step 14 fdatasync #2 . = ?
# ->    left:   journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# ->    reopen: value=before integrity_check=ok
# ->    after:  journal 8720 B, byte0=00, nRec=0 | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=3, +++ killed by SIGKILL +++, step 17 fdatasync #3 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 fd4ed843e142.. = pre
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=4, +++ killed by SIGKILL +++, step 20 fdatasync #4 t.db = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# ->    reopening process, calls on t.db and t.db-journal up to the unlink:
# ->     1 openat    t.db         rdonly
# ->     2 pread64   t.db          100 bytes at 0
# ->     3 fcntl     t.db         F_RDLCK       PENDING
# ->     4 fcntl     t.db         F_RDLCK       SHARED range
# ->     5 fcntl     t.db         F_UNLCK       PENDING
# ->     6 fcntl     t.db         GETLK F_UNLCK RESERVED
# ->     7 openat    t.db-journal rdonly
# ->     8 pread64   t.db-journal    1 bytes at 0 [d9]
# ->     9 close     t.db-journal
# ->    10 fcntl     t.db         F_UNLCK       whole file
# ->    11 close     t.db
# ->    12 openat    t.db         rdonly
# ->    13 close     t.db
# ->    14 openat    t.db         create
# ->    15 pread64   t.db          100 bytes at 0
# ->    23 fcntl     t.db         F_RDLCK       PENDING
# ->    24 fcntl     t.db         F_RDLCK       SHARED range
# ->    25 fcntl     t.db         F_UNLCK       PENDING
# ->    26 fcntl     t.db         GETLK F_UNLCK RESERVED
# ->    27 openat    t.db-journal rdonly
# ->    28 pread64   t.db-journal    1 bytes at 0 [d9]
# ->    29 close     t.db-journal
# ->    30 fcntl     t.db         F_WRLCK       SHARED range
# ->    31 openat    t.db-journal rdwr
# ->    32 fdatasync t.db-journal
# ->    33 pread64   t.db-journal    4 bytes at 8704 [4b45592c]
# ->    34 pread64   t.db-journal    8 bytes at 0 [d9d505f920a163d7]
# ->    35 pread64   t.db-journal    4 bytes at 8 [00000002]
# ->    36 pread64   t.db-journal    4 bytes at 12 [4a6faea3]
# ->    37 pread64   t.db-journal    4 bytes at 16 [00000002]
# ->    38 pread64   t.db-journal    4 bytes at 20 [00000200]
# ->    39 pread64   t.db-journal    4 bytes at 24 [00001000]
# ->    40 pread64   t.db-journal    4 bytes at 512 [00000002]
# ->    41 pread64   t.db-journal 4096 bytes at 516
# ->    42 pread64   t.db-journal    4 bytes at 4612 [4a6faea3]
# ->    43 pwrite64  t.db         4096 bytes at 4096
# ->    44 pread64   t.db-journal    4 bytes at 4616 [00000001]
# ->    45 pread64   t.db-journal 4096 bytes at 4620
# ->    46 pread64   t.db-journal    4 bytes at 8716 [4a6faea3]
# ->    47 pwrite64  t.db         4096 bytes at 0
# ->    48 fdatasync t.db
# ->    49 close     t.db-journal
# ->    50 unlink    t.db-journal
# -> -- inject=unlink:signal=KILL:when=1, +++ killed by SIGKILL +++, step 22 unlink #1 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fcntl:signal=KILL:when=23, +++ killed by SIGKILL +++, step 23 fcntl #23 t.db F_RDLCK SHARED range = ?
# ->    left:   journal gone | db sha256 a9b83570e96f.. = post
# ->    reopen: value=after integrity_check=ok
# ->    after:  journal gone | db sha256 a9b83570e96f.. = post
# -> === synchronous=NORMAL
# -> PRAGMA journal_mode=DELETE returned: delete; in effect: journal_mode=delete synchronous=1
# -> pre.db  sha256 fd4ed843e142.. value before (copy taken before the transaction)
# -> post.db sha256 a9b83570e96f.. value after  (copy taken after the uninjected commit)
# -> uninjected commit, header write, syncs and unlink only:
# -> 12 pwrite64  #8  t.db-journal   12 bytes at 0 [d9d505f920a163d700000002]
# -> 13 fdatasync #1  t.db-journal
# -> 15 fdatasync #2  .
# -> 19 fdatasync #3  t.db
# -> 21 unlink    #1  t.db-journal
# -> fdatasync calls: 3; unlink calls: 1; next traced call after unlink: fcntl #23
# -> next call after unlink in an unfiltered trace: fcntl
# -> -- inject=fdatasync:signal=KILL:when=1, +++ killed by SIGKILL +++, step 13 fdatasync #1 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 fd4ed843e142.. = pre
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=2, +++ killed by SIGKILL +++, step 15 fdatasync #2 . = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 fd4ed843e142.. = pre
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=3, +++ killed by SIGKILL +++, step 19 fdatasync #3 t.db = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=unlink:signal=KILL:when=1, +++ killed by SIGKILL +++, step 21 unlink #1 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fcntl:signal=KILL:when=23, +++ killed by SIGKILL +++, step 22 fcntl #23 t.db F_RDLCK SHARED range = ?
# ->    left:   journal gone | db sha256 a9b83570e96f.. = post
# ->    reopen: value=after integrity_check=ok
# ->    after:  journal gone | db sha256 a9b83570e96f.. = post
```

</details>

Mỗi khối `--` là một điểm giết. Dòng `left` là trạng thái file ngay sau khi process chết: kích thước journal, byte 0, `nRec`, và SHA-256 của file database so với `pre.db` và `post.db`. Dòng `reopen` là giá trị process mới đọc được, kèm thông báo `(539) recovered 2 pages` khi nó rollback. Mã 539 là `SQLITE_NOTICE_RECOVER_ROLLBACK`, tức 27 cộng `2 << 8` ([`sqlite.h.in` dòng 576](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L576)). Dòng `after` là trạng thái file sau khi mở lại.

Kết quả chia làm ba nhóm. Hình dưới xếp các điểm giết theo thứ tự trong commit:

<p align="center">
  <img src="images/crash_points.svg" alt="Các điểm giết trong một commit DELETE với synchronous FULL. Giết trước khi ghi magic: journal có byte đầu bằng 0, không được rollback, database chưa bị ghi. Giết từ sau khi ghi magic tới trước unlink: journal là hot, lần mở sau rollback về bản trước transaction. Giết sau unlink: không còn journal, database giữ bản sau commit">
</p>

- **Trước khi ghi magic** (`pwrite64 #8`, `fdatasync #1`, `fdatasync #2` ở `FULL`). Journal còn đó nhưng byte 0 bằng `00`. Process mới không coi nó là journal cần rollback (mục 4.1). File database chưa bị ghi, nên vẫn bằng `pre.db`, và giá trị đọc được là `before`. Journal cũ ở lại trên đĩa sau khi mở lại. Dòng `pwrite64 #8` cũng chứng minh lời gọi bị chặn không chạy: nếu nó đã chạy, byte 0 phải là `d9`.
- **Từ sau khi ghi magic tới trước `unlink()`** (`fdatasync #3`, `#4` và `unlink #1` ở `FULL`). Journal có magic và `nRec=2`, nên lần mở sau rollback 2 page rồi xoá journal. Ở `fdatasync #4` và `unlink #1`, file database đã là bản sau commit (`= post`). Rollback đưa nó về giống từng byte `pre.db`. Journal còn nguyên 8720 byte ở dòng `unlink #1`, nên `unlink()` đúng là chưa chạy.
- **Sau `unlink()`** (`fcntl #23`, lời gọi ngay sau `unlink()` theo trace không lọc). Journal đã mất, database là bản sau commit, và process mới đọc `after` mà không rollback.

Ở `NORMAL`, header đầu tiên cũng có magic và `nRec` bằng 0, nhưng magic thật và `nRec` được ghi trước lần sync duy nhất. Đó là vì `NORMAL` bỏ lần sync đứng trước lệnh ghi `nRec` ([`pager.c` dòng 4401-4410](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4401-L4410)). Vì vậy giết ở lần sync nào cũng để lại journal có magic, và lần mở sau đều rollback. Điểm commit vẫn là `unlink()`. `integrity_check` trả `ok` ở mọi dòng.

> Các lần giết này là crash của process, không phải mất điện. Mọi `pwrite64()` chạy trước lúc giết đều còn trong page cache của kernel, dù đã sync hay chưa. Vì vậy hai điểm `fdatasync #1` và `#2` cho cùng kết quả. Lab chỉ cho thấy commit dừng ở bước nào thì để lại gì. Điều đĩa giữ được sau mất điện là chuyện của [recovery.md mục 3.4](../recovery.md#34-crash-ứng-dụng-và-mất-điện).

Phần cuối Output là trace của process mở lại sau khi bị giết ở `fdatasync #4`. Mục 4.2 đọc từng dòng của nó.

### 2.4. Journal nhiều segment sau spill

Khi transaction sửa nhiều page hơn page cache chứa được, pager ghi bớt page bẩn vào file database ngay giữa transaction. Việc đó gọi là spill ([page_cache.md mục 5.3](../../page_cache/page_cache.md#53-spill-ở-rollback-journal-và-wal)). Trước khi ghi page đầu tiên vào file database, pager phải sync journal và ghi `nRec`, như lúc commit. Sau đó nó mở một header mới ở sector kế tiếp, với nonce mới ([`pager.c` dòng 4422-4427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4422-L4427)). Journal khi đó có nhiều segment, mỗi segment là một header cùng các record theo sau nó.

Chương trình dưới đây dùng database 22 page, 260 row trong 20 page lá. Với `cache_size=10`, nó sửa row 1 tới 130, tức 10 page lá. Process bị giết ngay trước `unlink()` lúc commit. Bộ decode đi qua journal như hàm đọc header của SQLite, kiểm từng record bằng nonce của segment chứa nó, và kiểm lại phép cộng kích thước. Sau đó một chương trình C nhỏ, dựng ngay trong script với `#include "sqlite3.c"`, chạy lại cùng transaction trên bản sao database. Page cache gọi hàm `xStress` khi cần pager spill một page, và ở pager hàm đó là `pagerStress()`. Chương trình thay nó bằng một hàm bọc, in trạng thái cache ở lần gọi đầu, rồi gọi hàm gốc. Lần chạy cuối sửa cả 260 row với `cache_size=10`, để xem các segment sau segment thứ hai.

<details>
<summary>Code</summary>

```bash
# Shows a SQLite 3.53.4 rollback journal with two headers (journal_mode=DELETE,
# synchronous=FULL, page_size 4096, PRNG seed 7): with cache_size=10 the UPDATE
# dirties more pages than the cache holds, the pager spills a dirty page to the
# database file mid-transaction, and the spill syncs the journal and starts a new
# header at the next sector boundary. The process is killed on entry to the
# unlink() of the journal at COMMIT; a separate Python decoder walks the headers
# as readJournalHdr() does and verifies every record with its own segment's nonce.
# A C helper built from the amalgamation wraps the page cache's xStress callback
# and prints the pcache1 counters and every pinned page (nRef, flags, which
# b-tree object holds it) at the first spill, for cache_size=10 and 20; for an
# UPDATE of all rows with cache_size=10 it counts the spills that had to sync.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash jfmt-spill.sh

cat > jdec.py <<'PY'
import builtins, os, re, struct, sys

QUIET = [False]

def print(*a, **k):
    if not QUIET[0]:
        builtins.print(*a, **k)

MAGIC = bytes.fromhex("d9d505f920a163d7")
PGSZ = 4096
RECSZ = 4 + PGSZ + 4

def cksum_offsets(page_size):
    # pager.c pager_cksum(): i = pageSize-200, then i -= 200 while i > 0
    out, i = [], page_size - 200
    while i > 0:
        out.append(i)
        i -= 200
    return out

OFFS = cksum_offsets(PGSZ)

def cksum(nonce, img):
    return (nonce + sum(img[i] for i in OFFS)) & 0xFFFFFFFF

def varint(b, i):
    v = 0
    for k in range(9):
        c = b[i + k]
        if k == 8:
            return (v << 8) | c, i + 9
        v = (v << 7) | (c & 0x7F)
        if c < 0x80:
            return v, i + k + 1

def btree(img, hoff):
    # b-tree page header (fileformat2 1.6): type, ncell at +3, cell pointers at +8/+12
    t = img[hoff]
    ncell = struct.unpack(">H", img[hoff + 3:hoff + 5])[0]
    ptrs = hoff + (12 if t in (0x02, 0x05) else 8)
    cells = [struct.unpack(">H", img[ptrs + 2 * k:ptrs + 2 * k + 2])[0] for k in range(ncell)]
    if t == 0x0D:
        ids = []
        for c in cells:
            _, j = varint(img, c)
            ids.append(varint(img, j)[0])
        return "table leaf (0x0d), ncell %d, rowids %d..%d" % (ncell, min(ids), max(ids))
    if t == 0x05:
        kids = ["%d (rowid <= %d)" % (struct.unpack(">I", img[c:c + 4])[0], varint(img, c + 4)[0])
                for c in cells]
        if len(kids) > 4:
            kids = kids[:2] + ["..."] + kids[-1:]
        right = struct.unpack(">I", img[hoff + 8:hoff + 12])[0]
        return "table interior (0x05), children %s, right child %d" % (", ".join(kids), right)
    return "type 0x%02x" % t

def page_map(db):
    b = open(db, "rb").read()
    for p in range(len(b) // PGSZ):
        img = b[p * PGSZ:(p + 1) * PGSZ]
        extra = "100-byte database header + sqlite_schema " if p == 0 else ""
        print("  page %d: %s%s" % (p + 1, extra, btree(img, 100 if p == 0 else 0)))

def describe(pg, img):
    return btree(img, 100 if pg == 1 else 0)

def header(b, off, sector_hint):
    h = b[off:off + 28]
    nrec, nonce, dbsz, sec, psz = struct.unpack(">5I", h[8:28])
    print("  header at offset %d, 28 bytes: %s" % (off, h.hex(" ")))
    print("    off len field       bytes                    value")
    mg = "journal magic" if h[:8] == MAGIC else ("all zero" if h[:8] == bytes(8) else "other")
    print("    0   8   magic       %-24s %s" % (h[0:8].hex(" "), mg))
    print("    8   4   nRec        %-24s %d" % (h[8:12].hex(" "), nrec))
    print("    12  4   nonce       %-24s 0x%08x" % (h[12:16].hex(" "), nonce))
    print("    16  4   dbOrigSize  %-24s %d pages" % (h[16:20].hex(" "), dbsz))
    print("    20  4   sectorSize  %-24s %d" % (h[20:24].hex(" "), sec))
    print("    24  4   pageSize    %-24s %d" % (h[24:28].hex(" "), psz))
    sz = sector_hint or sec
    rest = b[off + 28:off + sz]
    print("  bytes %d..%d of the header sector (%d bytes): all 0x00: %s"
          % (off + 28, off + sz - 1, len(rest), "yes" if rest == bytes(len(rest)) else "no"))
    return h[:8] == MAGIC, nrec, nonce, dbsz, sec

def records(b, off, n, nonce, before, brief=False):
    out = []
    for k in range(n):
        pg = struct.unpack(">I", b[off:off + 4])[0]
        img = b[off + 4:off + 4 + PGSZ]
        stored = struct.unpack(">I", b[off + 4 + PGSZ:off + RECSZ])[0]
        comp = cksum(nonce, img)
        same = img == before[(pg - 1) * PGSZ:pg * PGSZ]
        out.append((pg, img, stored))
        if brief:
            print("  record %d at offset %d: pgno=%d, image == before.db page: %s, checksum 0x%08x match: %s"
                  % (k + 1, off, pg, "yes" if same else "no", stored, "yes" if stored == comp else "no"))
            off += RECSZ
            continue
        print("  record %d at offset %d: pgno=%d, image[0:8]=%s" % (k + 1, off, pg, img[:8].hex(" ")))
        print("    image is a %s" % describe(pg, img))
        print("    image == page %d of before.db: %s" % (pg, "yes" if same else "no"))
        print("    checksum stored 0x%08x, computed 0x%08x = nonce 0x%08x + byte sum %d, match: %s"
              % (stored, comp, nonce, sum(img[i] for i in OFFS), "yes" if stored == comp else "no"))
        off += RECSZ
    return out

def decode(path, before_db, finished, brief=False):
    b = open(path, "rb").read()
    before = open(before_db, "rb").read()
    ok, nrec, nonce, dbsz, sec = header(b, 0, None)
    if finished:
        n = nrec
        print("  records per nRec: %d" % n)
    else:
        n = (len(b) - sec) // RECSZ
        print("  records present: (file size %d - header sector %d) / %d = %d, remainder %d"
              % (len(b), sec, RECSZ, n, (len(b) - sec) % RECSZ))
    recs = records(b, sec, n, nonce, before, brief)
    print("  size check: %d + %d * (4 + %d + 4) = %d, file size %d, equal: %s"
          % (sec, n, PGSZ, sec + n * RECSZ, len(b), "yes" if sec + n * RECSZ == len(b) else "no"))
    return dict(sec=sec, nonce=nonce, dbsz=dbsz, nrec=nrec, first=sec, size=len(b), recs=recs)

def walk(path, before_db):
    b = open(path, "rb").read()
    before = open(before_db, "rb").read()
    sec = struct.unpack(">I", b[20:24])[0]
    off, segs = 0, []
    print("  journal size %d bytes, sector size from the first header %d" % (len(b), sec))
    while True:
        hoff = -(-off // sec) * sec
        if hoff + sec > len(b):
            print("  next header offset %d = ceil(%d / %d) * %d: %d + %d > file size %d, end"
                  % (hoff, off, sec, sec, hoff, sec, len(b)))
            break
        if hoff > off:
            gap = b[off:hoff]
            print("  gap %d..%d (%d bytes) up to the next sector boundary, all 0x00: %s"
                  % (off, hoff - 1, len(gap), "yes" if gap == bytes(len(gap)) else "no"))
        h = b[hoff:hoff + 28]
        if h[:8] != MAGIC:
            print("  next header offset %d: magic does not match, end" % hoff)
            break
        nrec, nonce, dbsz, s2, psz = struct.unpack(">5I", h[8:28])
        print("  header %d at offset %d: %s" % (len(segs) + 1, hoff, h.hex(" ")))
        print("    nRec %d, nonce 0x%08x, dbOrigSize %d, sectorSize %d, pageSize %d"
              % (nrec, nonce, dbsz, s2, psz))
        rest = b[hoff + 28:hoff + sec]
        print("    bytes %d..%d all 0x00: %s" % (hoff + 28, hoff + sec - 1,
                                               "yes" if rest == bytes(len(rest)) else "no"))
        recs = records(b, hoff + sec, nrec, nonce, before, brief=True)
        segs.append((hoff, nrec, nonce, recs))
        off = hoff + sec + nrec * RECSZ
    return segs

def unhex(s):
    # strace -xx prints every string and path as \xHH escapes
    return bytes.fromhex(s.replace("\\x", ""))

def name(s):
    p = unhex(s).decode()
    cwd = os.getcwd()
    return "." if p == cwd else (p[len(cwd) + 1:] if p.startswith(cwd + "/") else p)

def events(path, jname):
    ev, started = [], False
    for l in open(path).read().splitlines():
        l = re.sub(r"^\d+ ", "", l)
        m = re.match(r'openat\(AT_FDCWD<[^>]*>, "([^"]*)", ([A-Z_|]+)', l)
        if m and name(m.group(1)) == jname and "O_CREAT" in m.group(2):
            started = True
        if not started:
            continue
        if m:
            ev.append(dict(op="openat", f=name(m.group(1)), flags=m.group(2)))
            continue
        m = re.match(r'(pwrite64|pread64)\(\d+<([^>]*)>, "([^"]*)"(\.\.\.)?, (\d+), (\d+)\) = (\S+)', l)
        if m:
            op, f, data, more, n, off, r = m.groups()
            ev.append(dict(op=op, f=name(f), data=unhex(data), n=int(n), off=int(off), r=r))
            continue
        m = re.match(r'(fdatasync|fsync)\(\d+<([^>]*)>\) = (\S+)', l)
        if m:
            ev.append(dict(op=m.group(1), f=name(m.group(2)), r=m.group(3)))
            continue
        m = re.match(r'unlink\("([^"]*)"\) = (\S+)', l)
        if m:
            ev.append(dict(op="unlink", f=name(m.group(1)), r=m.group(2)))
            continue
        if l.startswith("+++"):
            ev.append(dict(op="end", text=l))
    return ev

def fmt(e):
    if e["op"] == "end":
        return e["text"]
    if e["op"] == "openat":
        return "openat    %-13s %s" % (e["f"], e["flags"])
    if e["op"] == "pwrite64":
        shown = e["data"].hex(" ") if e["n"] <= 12 else e["data"][:8].hex(" ") + " ..."
        return "pwrite64  %-13s off=%-6d len=%-4d %s" % (e["f"], e["off"], e["n"], shown)
    if e["op"] == "pread64":
        return "pread64   %-13s off=%-6d len=%-4d = %s" % (e["f"], e["off"], e["n"], e["r"])
    return "%-9s %-13s = %s" % (e["op"], e["f"], e["r"])

def trace(path, jname, mode):
    dbname = jname[:-len("-journal")]
    ev = events(path, jname)
    i = 0
    while i < len(ev):
        e = ev[i]
        w3 = ev[i:i + 3]
        if (mode == "compact" and len(w3) == 3
                and all(x["op"] == "pwrite64" and x["f"] == jname for x in w3)
                and [x["n"] for x in w3] == [4, PGSZ, 4]):
            print("  pwrite64  %-13s off=%-6d 4+4096+4  record pgno=%d, checksum %s"
                  % (jname, e["off"], struct.unpack(">I", e["data"])[0], w3[2]["data"].hex()))
            i += 3
            continue
        i += 1
        if mode == "jwrites" and not (e["op"] == "pwrite64" and e["f"] == jname):
            continue
        line = fmt(e)
        if e["op"] in ("pwrite64", "pread64") and e["f"] == dbname and e["n"] == PGSZ:
            line += "  page %d" % (e["off"] // PGSZ + 1)
        print("  " + line)

if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "pagemap":
        page_map(sys.argv[2])
    elif cmd == "trace":
        trace(sys.argv[2], sys.argv[3], sys.argv[4])
PY

# 260 rows over 20 leaf pages; the transaction changes rows 1..130 (10 leaves).
sqlite3 s.db <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c WHERE i<260)
INSERT INTO t SELECT i, printf('row %04d ', i) || hex(zeroblob(145)) FROM c;
SQL
cp s.db before.db
cp s.db c20.db
echo "SQLite $(sqlite3 :memory: 'SELECT sqlite_version()')"
echo "== database before the transaction (before.db, $(stat -c %s before.db) bytes)"
python3 jdec.py pagemap before.db | sed -n '1,4p;$p'
echo "  ... ($(python3 jdec.py pagemap before.db | grep -c 'table leaf (0x0d), ncell 13') leaves hold 13 rows each)"

txn() {
cat > "$3" <<SQL
.testctrl prng_seed 7
PRAGMA journal_mode=DELETE;
PRAGMA synchronous;
PRAGMA cache_size=$2;
PRAGMA cache_size;
BEGIN;
UPDATE t SET v=upper(v) WHERE id<=$4;
COMMIT;
SQL
}

echo "== uninjected run on a copy: unlink() calls"
cp s.db count.db
txn count.db 10 count.sql 130
strace -f -o trace-count.txt -e trace=unlink sqlite3 count.db < count.sql > /dev/null
grep -c 'unlink(' trace-count.txt | sed 's/^/  count: /'

echo "== cache_size=10, UPDATE rows 1..130, SIGKILL on entry to unlink() call 1"
txn s.db 10 s.sql 130
(strace -f -y -xx -o trace.txt \
  -e trace=openat,pread64,pwrite64,fdatasync,fsync,unlink \
  -e inject=unlink:signal=KILL:when=1 stdbuf -oL sqlite3 s.db < s.sql > out.txt 2>&1
 echo $? > rc.txt) 2> /dev/null
echo "  exit status $(cat rc.txt), journal_mode=$(sed -n 1p out.txt), synchronous=$(sed -n 2p out.txt), cache_size=$(sed -n 3p out.txt)"
echo "  s.db-journal still on disk: $(test -f s.db-journal && echo yes), $(stat -c %s s.db-journal) bytes"
echo "  journal and database I/O (one line per 3-write page record):"
python3 jdec.py trace trace.txt s.db-journal compact

echo "== headers and records found by walking the journal"
python3 - <<'PY'
import jdec
segs = jdec.walk("s.db-journal", "before.db")
print("  headers found: %d, records per header: %s"
      % (len(segs), ", ".join(str(n) for _, n, _, _ in segs)))
for k, (hoff, n, nonce, recs) in enumerate(segs):
    other = segs[1 - k][2]
    ok = sum(jdec.cksum(nonce, img) == c for _, img, c in recs)
    bad = sum(jdec.cksum(other, img) == c for _, img, c in recs)
    print("  segment %d: %d of %d checksums match with its nonce 0x%08x, %d of %d with nonce 0x%08x"
          % (k + 1, ok, n, nonce, bad, n, other))
h1, n1 = segs[0][0], segs[0][1]
end1 = h1 + 512 + n1 * jdec.RECSZ
h2 = -(-end1 // 512) * 512
n2 = segs[1][1]
size = open("s.db-journal", "rb").read()
print("  arithmetic: segment 1 ends at 512 + %d * 4104 = %d; next header at ceil(%d / 512) * 512 = %d"
      % (n1, end1, end1, h2))
print("              segment 2 ends at %d + 512 + %d * 4104 = %d; file size %d; equal: %s"
      % (h2, n2, h2 + 512 + n2 * 4104, len(size), "yes" if h2 + 512 + n2 * 4104 == len(size) else "no"))
PY

echo "== same UPDATE on all 260 rows with cache_size=20 (first-segment size check)"
txn c20.db 20 c20.sql 260
(strace -f -o trace-c20.txt -e trace=unlink -e inject=unlink:signal=KILL:when=1 \
  sqlite3 c20.db < c20.sql > /dev/null 2>&1
 echo $? > rc-c20.txt) 2> /dev/null
python3 - <<'PY'
import jdec
jdec.QUIET[0] = True
segs = jdec.walk("c20.db-journal", "before.db")
jdec.QUIET[0] = False
print("  cache_size=20: exit status %s, headers %d, records per header: %s"
      % (open("rc-c20.txt").read().strip(), len(segs), ", ".join(str(n) for _, n, _, _ in segs)))
print("  first segment vs cache_size*9/10 - 2: 10 -> %d, 20 -> %d" % (10 * 9 // 10 - 2, 20 * 9 // 10 - 2))
PY

# C helper: wraps PCache.xStress (pagerStress) and reads pcache1/pager/btree state.
cat > spillpc.c <<'C'
#include "sqlite3.c"

static int (*orig_stress)(void *, PgHdr *);
static sqlite3 *gdb;
static const char *mode;
static char prag[128];
static int ncall, nsync, ncachemod;
static int sync_call[16], sync_pgno[16], sync_free[16], cachemod_call[16];
static long long hdr_after[16];
static int spilled[64];
static char after[160], summary[2048];

static const char *flagstr(u16 f) {
  static char b[128];
  static const char *nm[] = {"CLEAN", "DIRTY", "WRITEABLE", "NEED_SYNC", "DONT_WRITE", "MMAP", "WAL_APPEND"};
  b[0] = 0;
  for (int i = 0; i < 7; i++)
    if (f & (1 << i)) {
      if (b[0]) strcat(b, "|");
      strcat(b, nm[i]);
    }
  return b;
}

static const char *statename(int s) {
  static const char *nm[] = {"PAGER_OPEN", "PAGER_READER", "PAGER_WRITER_LOCKED", "PAGER_WRITER_CACHEMOD",
                             "PAGER_WRITER_DBMOD", "PAGER_WRITER_FINISHED", "PAGER_ERROR"};
  return s >= 0 && s <= 6 ? nm[s] : "?";
}

static Pgno child_pgno(MemPage *p, int i) {
  if (i == p->nCell) return get4byte(&p->aData[p->hdrOffset + 8]);
  return get4byte(findCell(p, i));
}

/* Names every reference to pg held by BtShared.pPage1 or by a cursor of this BtShared. */
static int holders(BtShared *pBt, PgHdr *pg, char *out) {
  int n = 0;
  out[0] = 0;
  if (pBt->pPage1 && pBt->pPage1->pDbPage == pg) {
    strcat(out, "BtShared.pPage1");
    n++;
  }
  for (BtCursor *c = pBt->pCursor; c; c = c->pNext) {
    if (c->iPage < 0 || c->pPage == 0) continue;
    for (int d = 0; d <= c->iPage; d++) {
      MemPage *m = d < c->iPage ? c->apPage[d] : c->pPage;
      /* moveToChild() has already done iPage++ but pPage still points at the parent */
      if (d == c->iPage && d > 0 && m == c->apPage[d - 1]) continue;
      if (m->pDbPage != pg) continue;
      char t[160];
      if (d == c->iPage - 1 && c->pPage == m)
        sprintf(t, "cursor on root %u at depth %d, descending to page %u (cell index %d of nCell %d)",
                c->pgnoRoot, d, child_pgno(m, c->aiIdx[d]), c->aiIdx[d], m->nCell);
      else
        sprintf(t, "cursor on root %u at depth %d", c->pgnoRoot, d);
      if (out[0]) strcat(out, " + ");
      strcat(out, t);
      n++;
    }
  }
  return n;
}

static int cmp_pg(const void *a, const void *b) {
  Pgno x = (*(PgHdr *const *)a)->pgno, y = (*(PgHdr *const *)b)->pgno;
  return (x > y) - (x < y);
}

/* A pcache1 page is pinned when it is not on the LRU list (PAGE_IS_PINNED). */
static int pinned(PCache1 *c1, PgHdr **out) {
  int n = 0;
  for (unsigned h = 0; h < c1->nHash; h++)
    for (PgHdr1 *p = c1->apHash[h]; p; p = p->pNext)
      if (PAGE_IS_PINNED(p)) out[n++] = (PgHdr *)p->page.pExtra;
  qsort(out, n, sizeof(out[0]), cmp_pg);
  return n;
}

static void ranges(const int *v, int n, char *out) {
  out[0] = 0;
  for (int i = 0; i < n;) {
    int j = i;
    while (j + 1 < n && v[j + 1] == v[j] + 1) j++;
    char t[32];
    if (j > i) sprintf(t, "%s%d..%d", out[0] ? ", " : "", v[i], v[j]);
    else sprintf(t, "%s%d", out[0] ? ", " : "", v[i]);
    strcat(out, t);
    i = j + 1;
  }
}

static void first_call(Pager *pPager, PgHdr *pPg) {
  PCache1 *c1 = (PCache1 *)pPager->pPCache->pCache;
  BtShared *pBt = gdb->aDb[0].pBt->pBt;
  unsigned np = c1->nPage - c1->nRecyclable;
  PgHdr *v[256];
  int dirty[256], nd = 0, nclean = 0, n = pinned(c1, v);
  char who[512], rg[256], clean[1024] = "";
  for (int i = 0; i < n; i++) {
    if (v[i]->flags & PGHDR_DIRTY) dirty[nd++] = v[i]->pgno;
    else nclean++;
  }
  ranges(dirty, nd, rg);
  if (strcmp(mode, "first") == 0) {
    printf("  pcache1: nMax %u, n90pct = nMax*9/10 = %u*9/10 = %u, mxPinned %u, nPage %u, nRecyclable %u,"
           " nPinned = %u - %u = %u\n", c1->nMax, c1->nMax, c1->n90pct, c1->pGroup->mxPinned, c1->nPage,
           c1->nRecyclable, c1->nPage, c1->nRecyclable, np);
    printf("  createFlag 1 refused if: nPinned >= mxPinned: %s, nPinned >= n90pct: %s, memory pressure: %s\n",
           np >= c1->pGroup->mxPinned ? "yes" : "no", np >= c1->n90pct ? "yes" : "no",
           pcache1UnderMemoryPressure(c1) ? "yes" : "no");
    printf("  xStress handed page %u: nRef %lld, %s; %s, Pager.nRec %d\n", pPg->pgno, (long long)pPg->nRef,
           flagstr(pPg->flags), statename(pPager->eState), pPager->nRec);
    printf("  pinned pages in the hash: %d = %d clean + %d dirty (pages %s)\n", n, nclean, nd, rg);
    for (int i = 0; i < n; i++) {
      int k = v[i]->nRef > 0 ? holders(pBt, v[i], who) : 0;
      printf("    page %u: nRef %lld, %s", v[i]->pgno, (long long)v[i]->nRef, flagstr(v[i]->flags));
      if (v[i]->nRef > 0) printf(", held by %s", k ? who : "(no holder found)");
      if (k != v[i]->nRef) printf(" [holders found: %d]", k);
      printf("\n");
    }
    return;
  }
  for (int i = 0; i < n; i++) {
    if (v[i]->flags & PGHDR_DIRTY) continue;
    int k = holders(pBt, v[i], who);
    char t[640];
    sprintf(t, "%s    page %u: nRef %lld, %s, held by %s%s", clean[0] ? "\n" : "", v[i]->pgno,
            (long long)v[i]->nRef, flagstr(v[i]->flags), k ? who : "(no holder found)",
            k != v[i]->nRef ? " [holder count differs from nRef]" : "");
    strcat(clean, t);
  }
  sprintf(summary, "  %s: n90pct %u, nPinned %u = %d clean + %d dirty (pages %s), Pager.nRec %d\n%s", prag,
         c1->n90pct, np, nclean, nd, rg, pPager->nRec, clean);
}

static int stress_wrap(void *p, PgHdr *pPg) {
  Pager *pPager = (Pager *)p;
  int count = strcmp(mode, "count") == 0;
  int need = (pPg->flags & PGHDR_NEED_SYNC) != 0;
  ncall++;
  if (ncall == 1 && !count) first_call(pPager, pPg);
  if (count) {
    spilled[ncall - 1] = pPg->pgno;
    if (pPager->eState == PAGER_WRITER_CACHEMOD) cachemod_call[ncachemod++] = ncall;
    if (need) {
      int free = 0;
      for (PgHdr *d = pPager->pPCache->pDirty; d; d = d->pDirtyNext)
        if (d->nRef == 0 && !(d->flags & PGHDR_NEED_SYNC)) free++;
      sync_call[nsync] = ncall;
      sync_pgno[nsync] = pPg->pgno;
      sync_free[nsync] = free;
    }
  }
  int rc = orig_stress(p, pPg);
  if (count && need) hdr_after[nsync++] = pPager->journalHdr;
  if (ncall == 1 && !count)
    sprintf(after, "after the call: page %u %s, Pager.journalHdr %lld, Pager.nRec %d", pPg->pgno,
            flagstr(pPg->flags), (long long)pPager->journalHdr, pPager->nRec);
  return rc;
}

static void pragma(const char *sql, char *out) {
  sqlite3_stmt *st;
  sqlite3_prepare_v2(gdb, sql, -1, &st, 0);
  if (sqlite3_step(st) == SQLITE_ROW) strcat(out, (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
}

int main(int argc, char **argv) {
  char sql[128], list[256];
  if (argc != 5) return 2;
  mode = argv[4];
  if (sqlite3_open(argv[1], &gdb) != SQLITE_OK) return 1;
  Pager *pPager = sqlite3BtreePager(gdb->aDb[0].pBt);
  strcpy(prag, "journal_mode=");
  pragma("PRAGMA journal_mode=DELETE", prag);
  strcat(prag, ", synchronous=");
  pragma("PRAGMA synchronous", prag);
  sprintf(sql, "PRAGMA cache_size=%s", argv[2]);
  sqlite3_exec(gdb, sql, 0, 0, 0);
  strcat(prag, ", cache_size=");
  pragma("PRAGMA cache_size", prag);
  sprintf(prag + strlen(prag), ", UPDATE rows 1..%s", argv[3]);
  if (strcmp(mode, "first") == 0) printf("  %s\n", prag);
  orig_stress = pPager->pPCache->xStress;
  pPager->pPCache->xStress = stress_wrap;
  sprintf(sql, "BEGIN; UPDATE t SET v=upper(v) WHERE id<=%s;", argv[3]);
  int rc = sqlite3_exec(gdb, sql, 0, 0, 0);
  int rc2 = sqlite3_exec(gdb, "COMMIT", 0, 0, 0);
  if (strcmp(mode, "first") == 0) printf("  %s; then UPDATE rc %d, COMMIT rc %d\n", after, rc, rc2);
  else if (strcmp(mode, "summary") == 0) printf("%s; UPDATE rc %d, COMMIT rc %d\n", summary, rc, rc2);
  else {
    ranges(spilled, ncall, list);
    printf("  helper (%s): xStress calls %d, pages handed: %s\n", prag, ncall, list);
    printf("    with NEED_SYNC: %d (", nsync);
    for (int i = 0; i < nsync; i++) printf("%scall %d page %d", i ? ", " : "", sync_call[i], sync_pgno[i]);
    printf("); unreferenced dirty pages without NEED_SYNC at those calls:");
    for (int i = 0; i < nsync; i++) printf("%s %d", i ? "," : "", sync_free[i]);
    printf("\n    Pager.journalHdr after those calls:");
    for (int i = 0; i < nsync; i++) printf("%s %lld", i ? "," : "", hdr_after[i]);
    printf("; calls in PAGER_WRITER_CACHEMOD:");
    for (int i = 0; i < ncachemod; i++) printf("%s %d", i ? "," : "", cachemod_call[i]);
    printf("; UPDATE rc %d, COMMIT rc %d\n", rc, rc2);
  }
  sqlite3_close(gdb);
  return 0;
}
C
gcc -O2 -Wall -DHAVE_FDATASYNC=1 spillpc.c -lm -o spillpc
echo "== page cache at the first xStress call (C helper spillpc.c on copies of before.db)"
cp before.db h10.db
./spillpc h10.db 10 130 first
cp before.db h20.db
./spillpc h20.db 20 260 summary

echo "== cache_size=10, UPDATE of all 260 rows (segments after the second sync)"
cp before.db a10.db
txn a10.db 10 a10.sql 260
(strace -f -o trace-a10.txt -e trace=unlink -e inject=unlink:signal=KILL:when=1 \
  sqlite3 a10.db < a10.sql > /dev/null 2>&1
 echo $? > rc-a10.txt) 2> /dev/null
if grep -q 'unlink(".*a10\.db-journal") = ?' trace-a10.txt; then echo yes > kill-a10.txt; else echo no > kill-a10.txt; fi
python3 - <<'PY'
import jdec
jdec.QUIET[0] = True
segs = jdec.walk("a10.db-journal", "before.db")
jdec.QUIET[0] = False
print("  CLI: exit status %s, killed at unlink of a10.db-journal: %s, headers %d at offsets %s"
      % (open("rc-a10.txt").read().strip(), open("kill-a10.txt").read().strip(), len(segs),
         ", ".join(str(h) for h, _, _, _ in segs)))
print("  records per header: %s; pages: %s" % (", ".join(str(n) for _, n, _, _ in segs),
      "; ".join(",".join(str(p) for p, _, _ in r) for _, _, _, r in segs)))
PY
cp before.db ha10.db
./spillpc ha10.db 10 260 count
```

</details>

<details>
<summary>Output</summary>

```bash
bash jfmt-spill.sh
# -> SQLite 3.53.4
# -> == database before the transaction (before.db, 90112 bytes)
# ->   page 1: 100-byte database header + sqlite_schema table leaf (0x0d), ncell 1, rowids 1..1
# ->   page 2: table interior (0x05), children 3 (rowid <= 13), 4 (rowid <= 26), ..., 21 (rowid <= 247), right child 22
# ->   page 3: table leaf (0x0d), ncell 13, rowids 1..13
# ->   page 4: table leaf (0x0d), ncell 13, rowids 14..26
# ->   page 22: table leaf (0x0d), ncell 13, rowids 248..260
# ->   ... (20 leaves hold 13 rows each)
# -> == uninjected run on a copy: unlink() calls
# ->   count: 1
# -> == cache_size=10, UPDATE rows 1..130, SIGKILL on entry to unlink() call 1
# ->   exit status 137, journal_mode=delete, synchronous=2, cache_size=10
# ->   s.db-journal still on disk: yes, 46624 bytes
# ->   journal and database I/O (one line per 3-write page record):
# ->   openat    s.db-journal  O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC
# ->   pwrite64  s.db-journal  off=0      len=512  00 00 00 00 00 00 00 00 ...
# ->   pwrite64  s.db-journal  off=512    4+4096+4  record pgno=3, checksum 4a6fb233
# ->   pread64   s.db          off=12288  len=4096 = 4096  page 4
# ->   pwrite64  s.db-journal  off=4616   4+4096+4  record pgno=4, checksum 4a6fb233
# ->   pread64   s.db          off=16384  len=4096 = 4096  page 5
# ->   pwrite64  s.db-journal  off=8720   4+4096+4  record pgno=5, checksum 4a6fb233
# ->   pread64   s.db          off=20480  len=4096 = 4096  page 6
# ->   pwrite64  s.db-journal  off=12824  4+4096+4  record pgno=6, checksum 4a6fb233
# ->   pread64   s.db          off=24576  len=4096 = 4096  page 7
# ->   pwrite64  s.db-journal  off=16928  4+4096+4  record pgno=7, checksum 4a6fb233
# ->   pread64   s.db          off=28672  len=4096 = 4096  page 8
# ->   pwrite64  s.db-journal  off=21032  4+4096+4  record pgno=8, checksum 4a6fb233
# ->   pread64   s.db          off=32768  len=4096 = 4096  page 9
# ->   pwrite64  s.db-journal  off=25136  4+4096+4  record pgno=9, checksum 4a6fb233
# ->   pread64   s.db-journal  off=29696  len=8    = 0
# ->   fdatasync s.db-journal  = 0
# ->   openat    .             O_RDONLY|O_CLOEXEC
# ->   fdatasync .             = 0
# ->   pwrite64  s.db-journal  off=0      len=12   d9 d5 05 f9 20 a1 63 d7 00 00 00 07
# ->   fdatasync s.db-journal  = 0
# ->   pwrite64  s.db-journal  off=29696  len=512  00 00 00 00 00 00 00 00 ...
# ->   pwrite64  s.db          off=8192   len=4096 0d 00 00 00 0d 00 76 00 ...  page 3
# ->   pread64   s.db          off=36864  len=4096 = 4096  page 10
# ->   pwrite64  s.db-journal  off=30208  4+4096+4  record pgno=10, checksum f1690736
# ->   pwrite64  s.db          off=12288  len=4096 0d 00 00 00 0d 00 76 00 ...  page 4
# ->   pread64   s.db          off=40960  len=4096 = 4096  page 11
# ->   pwrite64  s.db-journal  off=34312  4+4096+4  record pgno=11, checksum f1690737
# ->   pwrite64  s.db          off=16384  len=4096 0d 00 00 00 0d 00 76 00 ...  page 5
# ->   pread64   s.db          off=45056  len=4096 = 4096  page 12
# ->   pwrite64  s.db-journal  off=38416  4+4096+4  record pgno=12, checksum f1690737
# ->   pwrite64  s.db          off=20480  len=4096 0d 00 00 00 0d 00 76 00 ...  page 6
# ->   pread64   s.db          off=49152  len=4096 = 4096  page 13
# ->   pwrite64  s.db-journal  off=42520  4+4096+4  record pgno=1, checksum f16903a6
# ->   pread64   s.db-journal  off=47104  len=8    = 0
# ->   fdatasync s.db-journal  = 0
# ->   pwrite64  s.db-journal  off=29696  len=12   d9 d5 05 f9 20 a1 63 d7 00 00 00 04
# ->   fdatasync s.db-journal  = 0
# ->   pwrite64  s.db          off=0      len=4096 53 51 4c 69 74 65 20 66 ...  page 1
# ->   pwrite64  s.db          off=24576  len=4096 0d 00 00 00 0d 00 76 00 ...  page 7
# ->   pwrite64  s.db          off=28672  len=4096 0d 00 00 00 0d 00 76 00 ...  page 8
# ->   pwrite64  s.db          off=32768  len=4096 0d 00 00 00 0d 00 76 00 ...  page 9
# ->   pwrite64  s.db          off=36864  len=4096 0d 00 00 00 0d 00 76 00 ...  page 10
# ->   pwrite64  s.db          off=40960  len=4096 0d 00 00 00 0d 00 76 00 ...  page 11
# ->   pwrite64  s.db          off=45056  len=4096 0d 00 00 00 0d 00 73 00 ...  page 12
# ->   fdatasync s.db          = 0
# ->   unlink    s.db-journal  = ?
# ->   +++ killed by SIGKILL +++
# -> == headers and records found by walking the journal
# ->   journal size 46624 bytes, sector size from the first header 512
# ->   header 1 at offset 0: d9 d5 05 f9 20 a1 63 d7 00 00 00 07 4a 6f ae a3 00 00 00 16 00 00 02 00 00 00 10 00
# ->     nRec 7, nonce 0x4a6faea3, dbOrigSize 22, sectorSize 512, pageSize 4096
# ->     bytes 28..511 all 0x00: yes
# ->   record 1 at offset 512: pgno=3, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 2 at offset 4616: pgno=4, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 3 at offset 8720: pgno=5, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 4 at offset 12824: pgno=6, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 5 at offset 16928: pgno=7, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 6 at offset 21032: pgno=8, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   record 7 at offset 25136: pgno=9, image == before.db page: yes, checksum 0x4a6fb233 match: yes
# ->   gap 29240..29695 (456 bytes) up to the next sector boundary, all 0x00: yes
# ->   header 2 at offset 29696: d9 d5 05 f9 20 a1 63 d7 00 00 00 04 f1 69 03 a6 00 00 00 16 00 00 02 00 00 00 10 00
# ->     nRec 4, nonce 0xf16903a6, dbOrigSize 22, sectorSize 512, pageSize 4096
# ->     bytes 29724..30207 all 0x00: yes
# ->   record 1 at offset 30208: pgno=10, image == before.db page: yes, checksum 0xf1690736 match: yes
# ->   record 2 at offset 34312: pgno=11, image == before.db page: yes, checksum 0xf1690737 match: yes
# ->   record 3 at offset 38416: pgno=12, image == before.db page: yes, checksum 0xf1690737 match: yes
# ->   record 4 at offset 42520: pgno=1, image == before.db page: yes, checksum 0xf16903a6 match: yes
# ->   next header offset 47104 = ceil(46624 / 512) * 512: 47104 + 512 > file size 46624, end
# ->   headers found: 2, records per header: 7, 4
# ->   segment 1: 7 of 7 checksums match with its nonce 0x4a6faea3, 0 of 7 with nonce 0xf16903a6
# ->   segment 2: 4 of 4 checksums match with its nonce 0xf16903a6, 0 of 4 with nonce 0x4a6faea3
# ->   arithmetic: segment 1 ends at 512 + 7 * 4104 = 29240; next header at ceil(29240 / 512) * 512 = 29696
# ->               segment 2 ends at 29696 + 512 + 4 * 4104 = 46624; file size 46624; equal: yes
# -> == same UPDATE on all 260 rows with cache_size=20 (first-segment size check)
# ->   cache_size=20: exit status 137, headers 2, records per header: 16, 5
# ->   first segment vs cache_size*9/10 - 2: 10 -> 7, 20 -> 16
# -> == page cache at the first xStress call (C helper spillpc.c on copies of before.db)
# ->   journal_mode=delete, synchronous=2, cache_size=10, UPDATE rows 1..130
# ->   pcache1: nMax 10, n90pct = nMax*9/10 = 10*9/10 = 9, mxPinned 10, nPage 9, nRecyclable 0, nPinned = 9 - 0 = 9
# ->   createFlag 1 refused if: nPinned >= mxPinned: no, nPinned >= n90pct: yes, memory pressure: no
# ->   xStress handed page 3: nRef 0, DIRTY|WRITEABLE|NEED_SYNC; PAGER_WRITER_CACHEMOD, Pager.nRec 7
# ->   pinned pages in the hash: 9 = 2 clean + 7 dirty (pages 3..9)
# ->     page 1: nRef 1, CLEAN, held by BtShared.pPage1
# ->     page 2: nRef 1, CLEAN, held by cursor on root 2 at depth 0, descending to page 10 (cell index 7 of nCell 19)
# ->     page 3: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 4: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 5: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 6: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 7: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 8: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->     page 9: nRef 0, DIRTY|WRITEABLE|NEED_SYNC
# ->   after the call: page 3 CLEAN, Pager.journalHdr 29696, Pager.nRec 0; then UPDATE rc 0, COMMIT rc 0
# ->   journal_mode=delete, synchronous=2, cache_size=20, UPDATE rows 1..260: n90pct 18, nPinned 18 = 2 clean + 16 dirty (pages 3..18), Pager.nRec 16
# ->     page 1: nRef 1, CLEAN, held by BtShared.pPage1
# ->     page 2: nRef 1, CLEAN, held by cursor on root 2 at depth 0, descending to page 19 (cell index 16 of nCell 19); UPDATE rc 0, COMMIT rc 0
# -> == cache_size=10, UPDATE of all 260 rows (segments after the second sync)
# ->   CLI: exit status 137, killed at unlink of a10.db-journal: yes, headers 3 at offsets 0, 29696, 59392
# ->   records per header: 7, 7, 7; pages: 3,4,5,6,7,8,9; 10,11,12,13,14,15,16; 17,18,19,20,21,22,1
# ->   helper (journal_mode=delete, synchronous=2, cache_size=10, UPDATE rows 1..260): xStress calls 13, pages handed: 3..15
# ->     with NEED_SYNC: 2 (call 1 page 3, call 8 page 10); unreferenced dirty pages without NEED_SYNC at those calls: 0, 0
# ->     Pager.journalHdr after those calls: 29696, 59392; calls in PAGER_WRITER_CACHEMOD: 1; UPDATE rc 0, COMMIT rc 0
```

</details>

Trace cho thấy spill đi đúng thứ tự trên. Sau 7 record (page 3 tới 9), pager cần chỗ cho page 10 mà không còn slot trống. Nó sync journal, sync thư mục, ghi magic cùng `nRec=7`, sync lần nữa, rồi ghi header 512 byte thứ hai ở offset 29696. Chỉ sau đó page 3 mới được ghi vào `s.db`. Ba lần spill sau (page 4, 5, 6) không sync gì thêm. Lần sync đầu đã xoá cờ `NEED_SYNC` trên mọi page trong cache ([`pager.c` dòng 4437](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4437)), nên các page sau được ghi ngay. Lúc commit, pager ghi `nRec=4` vào header thứ hai, tức header đang mở ở offset 29696, không phải header đầu.

Header thứ hai nằm ở biên sector kế tiếp sau record cuối của segment một:

$$512 + 7 \cdot 4104 = 29240, \qquad \lceil 29240 / 512 \rceil \cdot 512 = 29696$$

456 byte từ 29240 tới 29695 chưa từng được ghi, và đọc ra toàn 0. Segment hai kết thúc ở $29696 + 512 + 4 \cdot 4104 = 46624$, đúng kích thước file. Hai segment có nonce khác nhau: `0x4a6faea3` và `0xf16903a6`. Mỗi record chỉ khớp checksum với nonce của segment chứa nó (dòng `7 of 7 ... 0 of 7`). Khi rollback, hàm đọc header nạp lại nonce từ từng header ([`pager.c` dòng 1632-1634](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1632-L1634)). Trường số page ban đầu bằng 22 ở cả hai header. Chỉ giá trị ở header đầu được dùng để cắt file (mục 4.3).

Segment đầu chứa 7 record với `cache_size=10`, và 16 record với `cache_size=20`. Cả hai bằng $\lfloor 9n/10 \rfloor - 2$ với $n$ là `cache_size`. Phần `page cache at the first xStress call` của Output cho thấy vì sao. Lần spill đầu xảy ra khi pager xin page 10 mà pcache1 từ chối cấp page mới. Trong ba điều kiện từ chối, chỉ `nPinned >= n90pct` đúng ([`pcache1.c` dòng 885-893](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L885-L893)). `nPinned` bằng 9 và đạt `n90pct` $= \lfloor 9 \cdot 10 / 10 \rfloor = 9$ ([page_cache.md mục 5.2](../../page_cache/page_cache.md#52-ngưỡng-spill)). Page bị ghim là page không nằm trong danh sách LRU của pcache1, gồm page bẩn và page đang dùng, tức có `nRef` lớn hơn 0 ([page_cache.md mục 4.1](../../page_cache/page_cache.md#41-cấu-trúc-dữ-liệu)).

Chín page bị ghim là page 1 và page 2, sạch và đang dùng, cùng 7 page lá bẩn từ 3 tới 9. Page 1 do `BtShared.pPage1` giữ từ đầu tới hết transaction ([`btree.c` dòng 3451](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3451), [dòng 3493-3502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3493-L3502)). Page 2 là page gốc mà cursor của `UPDATE` giữ ở độ sâu 0 trong lúc đi xuống page lá 10 ([`btree.c` dòng 5465-5469](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5465-L5469)). Page 9, page lá cursor vừa rời, có `nRef` bằng 0 nhưng vẫn bị ghim vì còn bẩn. Cache đưa page 3, page bẩn cũ nhất, cho `pagerStress()`. Sau lời gọi đó page 3 đã sạch, và header mới bắt đầu ở offset 29696 với `nRec` bằng 0. Với `cache_size=20` cũng vậy: $18 = 2 + 16$. Vì vậy segment đầu dài bằng `n90pct` trừ số page sạch đang dùng, và số này là 2 với cây hai tầng của lab. Theo cách cursor giữ page, cây sâu thêm một tầng thì cursor giữ thêm một page nhánh, nên segment đầu ngắn đi một record. Lab không chạy cây sâu hơn.

Lần chạy sửa cả 260 row cho journal ba header ở offset 0, 29696 và 59392, mỗi segment 7 record. Hai quy tắc quyết định lần spill nào phải sync. Cache chọn trước page bẩn không ai dùng và không mang cờ `NEED_SYNC`, và chỉ lấy page mang cờ khi không còn page như vậy ([`pcache.c` dòng 463-470](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L463-L470)). `pagerStress()` gọi `syncJournal()` khi page được chọn mang cờ, hoặc khi pager còn ở `WRITER_CACHEMOD` ([`pager.c` dòng 4707-4710](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4707-L4710)). Ở lời gọi 1, page 3 mang cờ và pager còn ở `WRITER_CACHEMOD`, nên spill sync. Lời gọi 2 tới 7 nhận page 4 tới 9, đã mất cờ sau lần sync đó, nên không sync. Page 10 tới 16 vào journal sau lần sync, nên mang cờ ([`pager.c` dòng 6060](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6060)). Tới lời gọi 8, không còn page bẩn nào không mang cờ. Cache đưa page 10, và spill sync lần hai, mở header thứ ba. Vì vậy mọi segment của `UPDATE` này dài 7 record, không chỉ segment đầu. Segment cuối cũng có 7 record, vì 6 page lá còn lại cộng page 1 lúc commit là 7.

## 3. Các journal mode

`PRAGMA journal_mode` chọn journal nằm ở đâu và commit kết thúc nó thế nào. `DELETE`, `TRUNCATE` và `PERSIST` dùng cùng file `-journal` và cùng các bước ở mục 2.2. Chúng chỉ khác ở bước cuối: làm cho journal hết hiệu lực. `MEMORY` giữ journal trong RAM của process. `OFF` không có journal. `WAL` dùng một file khác hẳn ([wal.md](../wal/wal.md)).

### 3.1. Cách kết thúc journal

Bước cuối nằm trong `pager_end_transaction()` ([`pager.c` dòng 2082-2122](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2082-L2122)). Hàm này chọn nhánh theo thứ tự: journal trong RAM thì chỉ đóng, `TRUNCATE` thì cắt về 0 byte, `PERSIST` thì ghi 0 lên header, còn lại thì đóng và xoá file. Theo [tài liệu atomic commit, mục 3.11](https://www.sqlite.org/atomiccommit.html#deleting_the_rollback_journal), `TRUNCATE` và `PERSIST` có vì *"The act of deleting a file is expensive on many systems"*.

Chương trình dưới đây chạy cùng một lệnh `UPDATE` ở từng mode, mỗi mode trên một database 2 page mới. Nó in giá trị `PRAGMA journal_mode` trả về, các lời gọi hệ thống sau lần sync file database của commit, các file còn lại khi connection còn mở và sau khi đóng. Với `PERSIST`, nó đọc lại các byte của journal còn lại. Hai dòng cuối là `DELETE` với `locking_mode=EXCLUSIVE`, và `PERSIST` với `journal_size_limit=0`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows what each journal mode leaves on disk after one committed UPDATE:
# the calls that finalize the commit, the files while the connection is open
# and after it closes, and the bytes of a PERSIST journal.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash jcrash-modes.sh
set -u
export LC_ALL=C
W=$PWD
TS=openat,close,pwrite64,fdatasync,ftruncate,unlink,wait4

cat > jm.py <<'PY'
import sys, re
def parse(path, d):
    out = []
    for ln in open(path):
        ln = ln.rstrip('\n').replace(d + '/', '').replace(d, '.')
        m = re.match(r'(\w+)\((.*)\)\s+= (.*)$', ln)
        if m:
            out.append((m.group(1), m.group(2), m.group(3)))
    return out
def short(n, a):
    fd = re.match(r'(\d+)<([^>]*)>', a)
    f = fd.group(2) if fd else ''
    if n == 'pwrite64':
        ln, off = a.rsplit(', ', 2)[1:]
        data = re.search(r'"(.*)"', a).group(1)
        b = data.encode('latin1').decode('unicode_escape').encode('latin1')
        z = ' (all zero)' if int(ln) <= 32 and not any(b) else ''
        return '%s(%s, %s bytes at %s%s)' % (n, f, ln, off, z)
    if n == 'ftruncate':
        return '%s(%s, %s)' % (n, f, a.rsplit(', ', 1)[1])
    if n in ('openat', 'unlink'):
        return '%s(%s%s)' % (n, re.search(r'"([^"]*)"', a).group(1),
                             ', O_CREAT' if 'O_CREAT' in a else '')
    return '%s(%s)' % (n, f)
ev = parse(sys.argv[1], sys.argv[2])
# two .shell commands bracket the UPDATE; each shows up as a wait4() call
tx, op = [i for i, (n, a, r) in enumerate(ev) if n == 'wait4']
part = sys.argv[3]
if part == 'commit':
    # calls after the database fdatasync of the commit (journal finalization);
    # without one (WAL), the calls on the -wal file and the directory sync
    seg = ev[tx + 1:op]
    syncs = [i for i, (n, a, r) in enumerate(seg) if n == 'fdatasync' and a.startswith(tuple('0123456789')) and '<t.db>' in a]
    if syncs:
        seg = seg[syncs[-1] + 1:]
        print('  after fdatasync(t.db):', ', '.join(short(n, a) for n, a, r in seg) or 'nothing')
    else:
        print('  commit:', ', '.join(short(n, a) for n, a, r in seg
                                     if 't.db-wal' in a or (n == 'fdatasync' and '<.>' in a)))
else:
    seg = [short(n, a) for n, a, r in ev[op + 1:] if 't.db' in a]
    print('  at close:', ', '.join(seg) or 'nothing')
PY

cat > persist.py <<'PY'
import sys
j = open('open-journal', 'rb').read()   # copy taken while the connection was open
pre = open(sys.argv[1], 'rb').read()
post = open(sys.argv[2], 'rb').read()
ps = 4096
print('  journal bytes 0-31: ' + j[:32].hex())
print('  nonzero bytes in 0-511 (header sector): %d' % sum(1 for x in j[:512] if x))
off = 512
for k in range(2):
    pg = int.from_bytes(j[off:off + 4], 'big')
    img = j[off + 4:off + 4 + ps]
    a = (pg - 1) * ps
    print('  record %d at %d: page %d, image == pre-transaction page %d: %s, == committed page %d: %s'
          % (k + 1, off, pg, pg, 'yes' if img == pre[a:a + ps] else 'no',
             pg, 'yes' if img == post[a:a + ps] else 'no'))
    off += 4 + ps + 4
PY

mkdir base && cd base
sqlite3 t.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT); INSERT INTO t VALUES(1,'before');"
cp t.db post.db && sqlite3 post.db "UPDATE t SET v='after' WHERE id=1"
cd $W

cat > files.sh <<'SH'
stat -c '%n=%s' t.db* | paste -sd' '
SH
files() { bash $W/files.sh; }

cat > snap.sh <<'SH'
bash ../files.sh > open.txt
if [ -f t.db-journal ]; then cp t.db-journal open-journal; fi
SH

mode() {  # $1 = label, $2 = journal_mode, rest = settings applied before it
    local label=$1 m=$2 a; shift 2
    mkdir $W/$label && cd $W/$label && cp $W/base/t.db t.db
    [ $m = WAL ] && sqlite3 t.db "PRAGMA journal_mode=WAL" >/dev/null
    echo "=== $label"
    echo "  before: $(files)"
    set -- "$@" "PRAGMA journal_mode=$m" "PRAGMA synchronous=FULL"
    local args=()
    for a in "$@"; do args+=(".print [$a] returned:" "$a"); done
    strace -y -x -s 32 -o trace.txt -e trace=$TS sqlite3 t.db ".testctrl prng_seed 7" "${args[@]}" \
        "SELECT 'in effect: journal_mode=' || (SELECT * FROM pragma_journal_mode)
           || ' synchronous=' || (SELECT * FROM pragma_synchronous)
           || ' locking_mode=' || (SELECT * FROM pragma_locking_mode)
           || ' journal_size_limit=' || (SELECT * FROM pragma_journal_size_limit)" \
        ".shell true" "UPDATE t SET v='after' WHERE id=1" ".shell bash ../snap.sh" > out.txt
    sed -e 's/^ *//' out.txt | paste -d' ' - - | grep -v '^\[PRAGMA synchronous' | sed 's/^/  /'
    grep 'in effect' out.txt | sed 's/^/  /'
    echo "  open:   $(cat open.txt)"
    python3 -I ../jm.py trace.txt $PWD commit
    python3 -I ../jm.py trace.txt $PWD close
    echo "  closed: $(files)"
    echo "  fresh process reads: $(sqlite3 t.db "SELECT v FROM t")"
    cd $W
}

mode DELETE DELETE
mode TRUNCATE TRUNCATE
mode PERSIST PERSIST
cd $W/PERSIST && python3 -I ../persist.py $W/base/t.db $W/base/post.db && cd $W
mode MEMORY MEMORY
mode WAL WAL
mode OFF-defensive-on OFF
mode OFF OFF ".dbconfig defensive off"
mode DELETE-exclusive DELETE "PRAGMA locking_mode=EXCLUSIVE"
cd $W/DELETE-exclusive && python3 -I ../persist.py $W/base/t.db $W/base/post.db && cd $W
mode PERSIST-limit0 PERSIST "PRAGMA journal_size_limit=0"
```

</details>

<details>
<summary>Output</summary>

```bash
bash jcrash-modes.sh
# -> === DELETE
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=DELETE] returned: delete
# ->   in effect: journal_mode=delete synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192
# ->   after fdatasync(t.db): close(t.db-journal), unlink(t.db-journal)
# ->   at close: close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# -> === TRUNCATE
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=TRUNCATE] returned: truncate
# ->   in effect: journal_mode=truncate synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192 t.db-journal=0
# ->   after fdatasync(t.db): ftruncate(t.db-journal, 0), fdatasync(t.db-journal), close(t.db-journal)
# ->   at close: close(t.db)
# ->   closed: t.db=8192 t.db-journal=0
# ->   fresh process reads: after
# -> === PERSIST
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=PERSIST] returned: persist
# ->   in effect: journal_mode=persist synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192 t.db-journal=8720
# ->   after fdatasync(t.db): pwrite64(t.db-journal, 28 bytes at 0 (all zero)), fdatasync(t.db-journal), close(t.db-journal)
# ->   at close: close(t.db)
# ->   closed: t.db=8192 t.db-journal=8720
# ->   fresh process reads: after
# ->   journal bytes 0-31: 0000000000000000000000000000000000000000000000000000000000000000
# ->   nonzero bytes in 0-511 (header sector): 0
# ->   record 1 at 512: page 2, image == pre-transaction page 2: yes, == committed page 2: no
# ->   record 2 at 4616: page 1, image == pre-transaction page 1: yes, == committed page 1: no
# -> === MEMORY
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=MEMORY] returned: memory
# ->   in effect: journal_mode=memory synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192
# ->   after fdatasync(t.db): nothing
# ->   at close: close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# -> === WAL
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=WAL] returned: wal
# ->   in effect: journal_mode=wal synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192 t.db-shm=32768 t.db-wal=4152
# ->   commit: pwrite64(t.db-wal, 32 bytes at 0), fdatasync(t.db-wal), fdatasync(.), pwrite64(t.db-wal, 24 bytes at 32), pwrite64(t.db-wal, 4096 bytes at 56), fdatasync(t.db-wal)
# ->   at close: fdatasync(t.db-wal), pwrite64(t.db, 4096 bytes at 4096), ftruncate(t.db, 8192), fdatasync(t.db), unlink(t.db-shm), close(t.db-shm (deleted)), close(t.db-wal), unlink(t.db-wal), close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# -> === OFF-defensive-on
# ->   before: t.db=8192
# ->   [PRAGMA journal_mode=OFF] returned: delete
# ->   in effect: journal_mode=delete synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192
# ->   after fdatasync(t.db): close(t.db-journal), unlink(t.db-journal)
# ->   at close: close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# -> === OFF
# ->   before: t.db=8192
# ->   [.dbconfig defensive off] returned: defensive off
# ->   [PRAGMA journal_mode=OFF] returned: off
# ->   in effect: journal_mode=off synchronous=2 locking_mode=normal journal_size_limit=-1
# ->   open:   t.db=8192
# ->   after fdatasync(t.db): nothing
# ->   at close: close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# -> === DELETE-exclusive
# ->   before: t.db=8192
# ->   [PRAGMA locking_mode=EXCLUSIVE] returned: exclusive
# ->   [PRAGMA journal_mode=DELETE] returned: delete
# ->   in effect: journal_mode=delete synchronous=2 locking_mode=exclusive journal_size_limit=-1
# ->   open:   t.db=8192 t.db-journal=8720
# ->   after fdatasync(t.db): pwrite64(t.db-journal, 28 bytes at 0 (all zero)), fdatasync(t.db-journal)
# ->   at close: fdatasync(t.db-journal), close(t.db-journal), unlink(t.db-journal), close(t.db)
# ->   closed: t.db=8192
# ->   fresh process reads: after
# ->   journal bytes 0-31: 0000000000000000000000000000000000000000000000000000000000000000
# ->   nonzero bytes in 0-511 (header sector): 0
# ->   record 1 at 512: page 2, image == pre-transaction page 2: yes, == committed page 2: no
# ->   record 2 at 4616: page 1, image == pre-transaction page 1: yes, == committed page 1: no
# -> === PERSIST-limit0
# ->   before: t.db=8192
# ->   [PRAGMA journal_size_limit=0] returned: 0
# ->   [PRAGMA journal_mode=PERSIST] returned: persist
# ->   in effect: journal_mode=persist synchronous=2 locking_mode=normal journal_size_limit=0
# ->   open:   t.db=8192 t.db-journal=0
# ->   after fdatasync(t.db): ftruncate(t.db-journal, 0), fdatasync(t.db-journal), close(t.db-journal)
# ->   at close: close(t.db)
# ->   closed: t.db=8192 t.db-journal=0
# ->   fresh process reads: after
```

</details>

<div align="center">

| Mode | Lời gọi sau khi sync file database | Journal khi còn mở | Journal sau khi đóng | Source |
|:---|:---|:---|:---|:---|
| `DELETE` | `close`, `unlink` | Không có | Không có | [`pager.c` dòng 2118-2120](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2118-L2120) |
| `TRUNCATE` | `ftruncate` về 0, `fdatasync` | 0 byte | 0 byte | [`pager.c` dòng 2086-2099](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2086-L2099) |
| `PERSIST` | Ghi 28 byte 0 ở offset 0, `fdatasync` | 8720 byte | 8720 byte | [`pager.c` dòng 1407-1415](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1407-L1415) |
| `MEMORY` | Không có | Không có file | Không có file | [`pager.c` dòng 2083-2085](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2083-L2085) |
| `OFF` | Không có | Không có file | Không có file | [`pager.c` dòng 5890](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5890) |
| `DELETE` + `EXCLUSIVE` | Ghi 28 byte 0, `fdatasync` | 8720 byte | Không có | [`pager.c` dòng 2101-2104](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2101-L2104) |
| `PERSIST` + `journal_size_limit=0` | `ftruncate` về 0, `fdatasync` | 0 byte | 0 byte | [`pager.c` dòng 1407-1408](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1407-L1408) |

</div>

Mọi mode đều đọc ra `after` từ một process mới. Năm điều trong Output cần giải thích:

- **`TRUNCATE` sync lại journal sau khi cắt.** Lần sync này chỉ chạy khi `synchronous` từ `FULL` trở lên. Comment ở đó viết lý do: *"Otherwise the journal might resurrect following a power loss and cause the last transaction to roll back"* ([`pager.c` dòng 2091-2096](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2091-L2096)). Lab không mô phỏng mất điện, nên chỉ ghi lại quy tắc này từ source.
- **Journal `PERSIST` vẫn giữ bản gốc của transaction đã commit.** Byte 0 tới 31 toàn 0, cả sector header không có byte nào khác 0. Lệnh ghi chỉ ghi 28 byte, từ magic tới page size. Byte 28 tới 511 vốn là phần đệm bằng 0. Hai record phía sau vẫn là page 2 và page 1 trước transaction, không phải bản đã commit. Journal không còn magic nên không bao giờ được dùng để rollback (mục 4.1).
- **`journal_mode=OFF` bị từ chối lần đầu.** CLI 3.53.4 bật chế độ defensive, và chế độ này biến lệnh đặt `OFF` thành lệnh đọc mode hiện tại (mục 5.2). Lệnh trả về `delete`, và commit chạy y như `DELETE`. Sau `.dbconfig defensive off`, lệnh trả về `off` và không có journal nào được mở.
- **`locking_mode=EXCLUSIVE` đổi cách kết thúc của `DELETE`.** Connection giữ lock suốt đời, nên journal được giữ mở và ghi 0 lên header như `PERSIST` (điều kiện `exclusiveMode && journalMode<WAL` ở [`pager.c` dòng 2101-2102](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2101-L2102)). Lúc đóng connection, `sqlite3PagerClose()` tắt `exclusiveMode` ([dòng 4230](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4230)), sync journal, rồi kết thúc lần nữa theo nhánh `DELETE`. Dòng `at close` cho thấy `fdatasync`, `close`, rồi `unlink`.
- **`journal_size_limit=0` biến `PERSIST` thành `TRUNCATE`.** `zeroJournalHdr()` cắt file thay vì ghi 0 khi giới hạn bằng 0 ([`pager.c` dòng 1407-1408](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1407-L1408)).

`WAL` không đi qua nhánh nào ở trên. Commit ở `WAL` ghi một frame vào file `-wal` rồi sync nó. Frame là một bản mới của một page, nối vào cuối `-wal` cùng một header 24 byte ([wal.md mục 2.2](../wal/wal.md#22-frame-và-checksum)). Lúc connection cuối đóng, nó checkpoint, tức chép page về file database, rồi xoá `-wal` và `-shm`. [wal.md](../wal/wal.md) đi vào từng bước.

### 3.2. Điểm commit của TRUNCATE và PERSIST

Ở `TRUNCATE` và `PERSIST`, journal không bị xoá, nên điểm commit không phải `unlink()`. Theo [tài liệu atomic commit, mục 3.11](https://www.sqlite.org/atomiccommit.html#deleting_the_rollback_journal), cắt file về 0 byte được coi là nguyên tử với process. Ghi 0 lên header thì không, nhưng journal hết hiệu lực ngay khi header không còn hợp lệ: *"Typically this happens as soon as the first byte of the header is zeroed"*.

Chương trình dưới đây giết process ngay trước và ngay sau lời gọi kết thúc journal: `ftruncate()` ở `TRUNCATE`, lệnh ghi 28 byte ở `PERSIST`. "Ngay sau" là đi vào lời gọi kế tiếp, `fdatasync #5`. Cách giết, ký hiệu `#n` và các dòng `left`, `reopen`, `after` giống mục 2.3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Kills the sqlite3 CLI with SIGKILL just before and just after the call that
# finalizes a TRUNCATE journal (ftruncate) and a PERSIST journal (the 28-byte
# zero write), then reopens the database in a fresh process.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash jcrash-finalize.sh
set -u
export LC_ALL=C
W=$PWD
TS=openat,close,pread64,pwrite64,fdatasync,ftruncate,unlink,fcntl

cat > jf.py <<'PY'
import sys, re, os, hashlib
def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()
def steps(path, d):
    # syscalls from the journal open on, numbered; o = n-th call of that
    # syscall since the process started (the n of inject=...:when=n)
    seen, k, out = {}, 0, []
    for ln in open(path):
        ln = ln.rstrip('\n').replace(d + '/', '').replace(d, '.')
        m = re.match(r'(\w+)\((.*)\)\s+= (.*)$', ln)
        if not m:
            continue
        n, a, r = m.groups()
        seen[n] = seen.get(n, 0) + 1
        if k == 0 and n == 'openat' and 't.db-journal", O_RDWR|O_CREAT' in a:
            k = 1
        if k:
            fd = re.match(r'(\d+)<([^>]*)>', a)
            f = fd.group(2) if fd else re.search(r'"([^"]*)"', a).group(1)
            x = ''
            if n in ('pwrite64', 'pread64'):
                x = ' %s bytes at %s' % tuple(a.rsplit(', ', 2)[1:])
            elif n == 'ftruncate':
                x = ' to ' + a.rsplit(', ', 1)[1]
            out.append((k, n, seen[n], f + x, r))
            k += 1
    return out
cmd, args = sys.argv[1], sys.argv[2:]
if cmd == 'list':          # finalization-relevant calls of an uninjected commit
    for k, n, o, s, r in steps(args[0], args[1]):
        if n in ('fdatasync', 'ftruncate', 'unlink') or (n == 'pwrite64' and s.endswith(' at 0')):
            print('  %2d %-9s #%-2d %s' % (k, n, o, s))
elif cmd == 'point':       # point TRACE DIR SYSCALL SIZEFILTER: ordinal of the finalize call and of the next call
    st = steps(args[0], args[1])
    i = [j for j, x in enumerate(st) if x[1] == args[2] and args[3] in x[3]][-1]
    print('%s:%d %s:%d' % (st[i][1], st[i][2], st[i + 1][1], st[i + 1][2]))
elif cmd == 'died':
    k, n, o, s, r = steps(args[0], args[1])[-1]
    print('step %d %s #%d %s = %s' % (k, n, o, s, r))
elif cmd == 'state':
    if os.path.exists('t.db-journal'):
        j = open('t.db-journal', 'rb').read()
        js = 'journal %d B, byte0=%s, nRec=%s' % (len(j), j[:1].hex() or '--',
             int.from_bytes(j[8:12], 'big') if len(j) >= 12 else '-')
    else:
        js = 'journal gone'
    h = sha('t.db')
    who = 'pre' if h == sha(args[0]) else 'post' if h == sha(args[1]) else 'other'
    print('%s | db sha256 %s.. = %s' % (js, h[:12], who))
elif cmd == 'header':      # the 28 header bytes that PERSIST zeroes, by field
    j = open('t.db-journal', 'rb').read(32)
    names = ['magic', 'nRec', 'nonce', 'db pages', 'sector', 'page size', 'padding']
    lens = [8, 4, 4, 4, 4, 4, 4]
    off, parts = 0, []
    for nm, l in zip(names, lens):
        v = j[off:off + l]
        parts.append('%s=%s' % (nm, v.hex() if l == 8 or nm in ('nonce', 'padding') else int.from_bytes(v, 'big')))
        off += l
    print('   bytes 0-31: ' + ' '.join(parts))
PY

mkdir base && cd base
sqlite3 t.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT); INSERT INTO t VALUES(1,'before');"
cd $W

run() {  # $1 = journal mode, rest = extra strace arguments
    local m=$1; shift
    strace -y -x -s 16 -o trace.txt -e trace=$TS "$@" sqlite3 t.db ".testctrl prng_seed 7" \
        "PRAGMA journal_mode=$m" "PRAGMA synchronous=FULL" \
        "SELECT 'journal_mode=' || (SELECT * FROM pragma_journal_mode) || ' synchronous=' || (SELECT * FROM pragma_synchronous)" \
        "UPDATE t SET v='after' WHERE id=1"
}
reopen() {
    sqlite3 t.db ".log stdout" "SELECT 'value=' || v FROM t" \
        "SELECT 'integrity_check=' || integrity_check FROM pragma_integrity_check" \
        | sed -e "s#$PWD/##" | paste -sd' '
}

for M in TRUNCATE PERSIST; do
    echo "=== journal_mode=$M"
    mkdir $W/$M && cd $W/$M && cp $W/base/t.db t.db && cp t.db pre.db
    echo "in effect: $(run $M | tail -1)"
    cp t.db post.db
    echo "pre.db sha256 $(sha256sum pre.db | cut -c1-12).. post.db sha256 $(sha256sum post.db | cut -c1-12).."
    echo "uninjected commit, header writes, syncs and finalization:"
    python3 -I ../jf.py list trace.txt $PWD
    if [ $M = TRUNCATE ]; then
        PTS=$(python3 -I ../jf.py point trace.txt $PWD ftruncate 't.db-journal to 0')
    else
        PTS=$(python3 -I ../jf.py point trace.txt $PWD pwrite64 't.db-journal 28 bytes at 0')
    fi
    cp pre.db u.db
    strace -y -o full.txt sqlite3 u.db ".testctrl prng_seed 7" "PRAGMA journal_mode=$M" \
        "PRAGMA synchronous=FULL" "UPDATE t SET v='after' WHERE id=1" >/dev/null
    echo "next call after the finalizing call in an unfiltered trace: $(grep -A1 -E '^(ftruncate\(.*journal|pwrite64\(.*, 28, 0\))' full.txt | tail -1 | cut -d'(' -f1)"
    echo "kill points (syscall:n-th call): $PTS"
    for P in $PTS; do
        mkdir $W/$M-${P/:/-} && cd $W/$M-${P/:/-} && cp $W/base/t.db t.db
        ( run $M -e inject=${P%:*}:signal=KILL:when=${P#*:} >/dev/null ) 2>/dev/null
        echo "-- inject=${P%:*}:signal=KILL:when=${P#*:}, $(tail -1 trace.txt), $(python3 -I ../jf.py died trace.txt $PWD)"
        echo "   left:   $(python3 -I ../jf.py state $W/$M/pre.db $W/$M/post.db)"
        [ $M = PERSIST ] && python3 -I ../jf.py header
        echo "   reopen: $(reopen)"
        echo "   after:  $(python3 -I ../jf.py state $W/$M/pre.db $W/$M/post.db)"
    done
    cd $W
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash jcrash-finalize.sh
# -> === journal_mode=TRUNCATE
# -> in effect: journal_mode=truncate synchronous=2
# -> pre.db sha256 fd4ed843e142.. post.db sha256 a9b83570e96f..
# -> uninjected commit, header writes, syncs and finalization:
# ->    2 pwrite64  #1  t.db-journal 512 bytes at 0
# ->   12 fdatasync #1  t.db-journal
# ->   14 fdatasync #2  .
# ->   16 pwrite64  #8  t.db-journal 12 bytes at 0
# ->   17 fdatasync #3  t.db-journal
# ->   18 pwrite64  #9  t.db 4096 bytes at 0
# ->   20 fdatasync #4  t.db
# ->   21 ftruncate #1  t.db-journal to 0
# ->   22 fdatasync #5  t.db-journal
# -> next call after the finalizing call in an unfiltered trace: fdatasync
# -> kill points (syscall:n-th call): ftruncate:1 fdatasync:5
# -> -- inject=ftruncate:signal=KILL:when=1, +++ killed by SIGKILL +++, step 21 ftruncate #1 t.db-journal to 0 = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=5, +++ killed by SIGKILL +++, step 22 fdatasync #5 t.db-journal = ?
# ->    left:   journal 0 B, byte0=--, nRec=- | db sha256 a9b83570e96f.. = post
# ->    reopen: value=after integrity_check=ok
# ->    after:  journal 0 B, byte0=--, nRec=- | db sha256 a9b83570e96f.. = post
# -> === journal_mode=PERSIST
# -> in effect: journal_mode=persist synchronous=2
# -> pre.db sha256 fd4ed843e142.. post.db sha256 a9b83570e96f..
# -> uninjected commit, header writes, syncs and finalization:
# ->    2 pwrite64  #1  t.db-journal 512 bytes at 0
# ->   12 fdatasync #1  t.db-journal
# ->   14 fdatasync #2  .
# ->   16 pwrite64  #8  t.db-journal 12 bytes at 0
# ->   17 fdatasync #3  t.db-journal
# ->   18 pwrite64  #9  t.db 4096 bytes at 0
# ->   20 fdatasync #4  t.db
# ->   21 pwrite64  #11 t.db-journal 28 bytes at 0
# ->   22 fdatasync #5  t.db-journal
# -> next call after the finalizing call in an unfiltered trace: fdatasync
# -> kill points (syscall:n-th call): pwrite64:11 fdatasync:5
# -> -- inject=pwrite64:signal=KILL:when=11, +++ killed by SIGKILL +++, step 21 pwrite64 #11 t.db-journal 28 bytes at 0 = ?
# ->    left:   journal 8720 B, byte0=d9, nRec=2 | db sha256 a9b83570e96f.. = post
# ->    bytes 0-31: magic=d9d505f920a163d7 nRec=2 nonce=4a6faea3 db pages=2 sector=512 page size=4096 padding=00000000
# ->    reopen: (539) recovered 2 pages from t.db-journal value=before integrity_check=ok
# ->    after:  journal gone | db sha256 fd4ed843e142.. = pre
# -> -- inject=fdatasync:signal=KILL:when=5, +++ killed by SIGKILL +++, step 22 fdatasync #5 t.db-journal = ?
# ->    left:   journal 8720 B, byte0=00, nRec=0 | db sha256 a9b83570e96f.. = post
# ->    bytes 0-31: magic=0000000000000000 nRec=0 nonce=00000000 db pages=0 sector=0 page size=0 padding=00000000
# ->    reopen: value=after integrity_check=ok
# ->    after:  journal 8720 B, byte0=00, nRec=0 | db sha256 a9b83570e96f.. = post
```

</details>

Ở cả hai mode, trạng thái ngay trước lời gọi kết thúc thì rollback, ngay sau thì đã commit:

- **`TRUNCATE`.** Giết trước `ftruncate()` thì journal còn 8720 byte với magic, và lần mở sau rollback về `pre.db`. Giết sau đó thì journal dài 0 byte. Unix VFS coi journal rỗng như không tồn tại, nên journal không hot (mục 4.1). Giá trị là `after`, và file 0 byte ở lại.
- **`PERSIST`.** Giết trước lệnh ghi 28 byte thì header còn nguyên từng trường, và lần mở sau rollback. Giết sau đó thì 32 byte đầu toàn 0, journal không hot, và giá trị là `after`.

Điểm commit vì vậy là `ftruncate()` ở `TRUNCATE` và lệnh ghi 28 byte ở `PERSIST`. Lab chỉ giết process. Tài liệu nói ghi 0 lên header không nguyên tử khi mất điện, và điều đó không được kiểm ở đây.

## 4. Khôi phục sau crash

Ở rollback journal mode, SQLite không có bước khôi phục riêng lúc khởi động. Mỗi connection tự kiểm ở đầu mỗi transaction đọc, ngay sau khi lấy SHARED lock. Thứ nó tìm là hot journal: journal mà một writer bỏ lại khi chết giữa transaction, lúc file database có thể đã bị ghi một phần. Connection nào gặp hot journal trước thì chép các bản gốc trong đó về file database, rồi mới đọc. Hình dưới là đường đi của một connection từ lúc lấy SHARED tới lúc đọc được database:

<p align="center">
  <img src="images/hot_journal.svg" alt="Lưu đồ khôi phục: sau khi lấy SHARED, connection kiểm bốn điều kiện theo thứ tự: journal tồn tại và khác rỗng, không ai giữ RESERVED, file database lớn hơn 0 page, byte 0 của journal khác 0. Một điều kiện sai thì đọc database như bình thường, riêng database 0 page thì xoá journal. Đủ bốn điều kiện là hot journal: connection chỉ đọc trả lỗi SQLITE_READONLY_ROLLBACK, connection ghi được thì lấy EXCLUSIVE, sync journal, cắt file database về kích thước cũ, chép lại các record, sync file database, kết thúc journal rồi về SHARED">
</p>

### 4.1. Điều kiện của hot journal

`sqlite3PagerSharedLock()` gọi `hasHotJournal()` ngay sau khi lấy SHARED, khi database không ở WAL mode và connection chưa giữ lock nào cao hơn SHARED ([`pager.c` dòng 5312-5329](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5312-L5329)). Hàm này xét bốn điều kiện theo thứ tự, và dừng ở điều kiện đầu tiên không thoả ([`pager.c` dòng 5180-5266](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5180-L5266)):

<div align="center">

| Thứ tự | Điều kiện | Cách kiểm | Không thoả thì | Source |
|---:|:---|:---|:---|:---|
| 1 | Journal tồn tại và dài hơn 0 byte | `stat()` | Không hot | [`pager.c` dòng 5195-5198](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5195-L5198), [`os_unix.c` dòng 6895-6898](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L6895-L6898) |
| 2 | Không process nào giữ RESERVED hay cao hơn | `fcntl(F_GETLK)` trên byte RESERVED | Không hot | [`pager.c` dòng 5209-5210](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5209-L5210), [`os_unix.c` dòng 1698-1707](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1698-L1707) |
| 3 | File database lớn hơn 0 page | `fstat()` | Xoá journal dưới RESERVED lock, không hot | [`pager.c` dòng 5214](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5214), [dòng 5224-5229](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5224-L5229) |
| 4 | Byte 0 của journal khác 0 | Mở journal chỉ đọc, đọc 1 byte | Không hot | [`pager.c` dòng 5238-5251](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5238-L5251) |

</div>

Hai quy tắc nằm ngoài bảng. Không mở được journal để đọc byte 0 thì journal được coi là hot ([`pager.c` dòng 5252-5263](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5252-L5263)). Comment ở đó giải thích: lỗi này có thể chỉ là race với một writer vừa xoá journal, và việc kiểm lại dưới EXCLUSIVE lock thì không còn race. Connection chỉ đọc gặp hot journal thì trả lỗi `SQLITE_READONLY_ROLLBACK`, vì nó không được ghi file database ([`pager.c` dòng 5333-5336](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5333-L5336)).

[Tài liệu atomic commit, mục 4.2](https://www.sqlite.org/atomiccommit.html#_hot_rollback_journals) còn đòi header *"well-formed"*. Code ở bước này chỉ xem byte 0. Header hỏng ở chỗ khác chỉ bị phát hiện lúc playback, và hậu quả khác hẳn (mục 4.3).

Chương trình dưới đây tạo một trạng thái crash thật, rồi đổi từng đầu vào một. Database có 2000 row, một index `tx` trên cột `x`, page 4096 byte. Một writer với `cache_size=10` chạy `UPDATE` trên cả bảng và `INSERT` 200 row mà không `COMMIT`. Cache nhỏ buộc pager spill, nên writer đã ghi page mới vào file database (mục 2.4). Writer in trạng thái pager của nó, rồi bị `kill -9`. Mỗi ca chạy trên một bản sao của trạng thái này, đổi đúng một đầu vào, rồi mở database bằng chương trình `hj` dưới `strace`. `hj` là một connection trong một process. CLI không dùng được ở đây vì nó mở database hai lần lúc khởi động (mục 4.2). Mọi connection dùng `journal_mode=DELETE` và `synchronous=FULL`, trừ writer của ca 3b.

<details>
<summary>Code</summary>

```bash
# Shows the decision rule of hasHotJournal() (src/pager.c), one condition at
# a time, with SQLite 3.53.4, journal_mode=DELETE, synchronous=FULL.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash hot-rule.sh
set -u
export LC_ALL=C

# hj: one SQLite connection in one process. "rw" and "ro" open the database
# read-write or read-only and run each SQL argument, printing its rows as
# "sN: ..." and sqlite3_log() messages as "log sN (code): ...". "hold" also
# prints the pager state and "ready", then waits for a line on stdin before
# it closes the connection.
cat > hj.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"
#include <unistd.h>
static char cwd[4096];
static int nStmt;
static void say(const char *s){  /* print s without the cwd prefix, newlines
                                    and trailing blanks */
  char o[1200]; size_t n = strlen(cwd), k = 0;
  while( *s && k < sizeof o - 4 ){
    if( n && strncmp(s, cwd, n)==0 && s[n]=='/' ){ s += n+1; continue; }
    if( *s=='\n' ){ memcpy(o+k, " / ", 3); k += 3; s++; continue; }
    o[k++] = *s++;
  }
  while( k && o[k-1]==' ' ) k--;
  o[k] = 0; puts(o);
}
static void logcb(void *u, int code, const char *msg){
  char b[600]; (void)u;
  snprintf(b, sizeof b, "  log s%d (%d): %s", nStmt, code, msg); say(b);
}
static int row(void *u, int n, char **v, char **c){
  char b[600]; int i, k = 0; (void)u; (void)c;
  k += snprintf(b+k, sizeof b-k, "  s%d: ", nStmt);
  for(i=0; i<n; i++) k += snprintf(b+k, sizeof b-k, "%s%s", i?"|":"", v[i]?v[i]:"NULL");
  say(b); return 0;
}
static const char *stName[] = {"OPEN","READER","WRITER_LOCKED","WRITER_CACHEMOD",
  "WRITER_DBMOD","WRITER_FINISHED","ERROR"};
static const char *lkName[] = {"NO_LOCK","SHARED","RESERVED","PENDING","EXCLUSIVE"};
int main(int argc, char **argv){
  sqlite3 *db; int rc, i; char *err; char b[600];
  int ro = strcmp(argv[1], "ro")==0, hold = strcmp(argv[1], "hold")==0;
  setvbuf(stdout, 0, _IONBF, 0);
  if( !getcwd(cwd, sizeof cwd) ) cwd[0] = 0;
  sqlite3_config(SQLITE_CONFIG_LOG, logcb, (void*)0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  rc = sqlite3_open_v2(argv[2], &db,
         ro ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
  if( rc ){ printf("  open: %d\n", rc); return 1; }
  sqlite3_extended_result_codes(db, 1);
  for(i=3; i<argc; i++){
    nStmt = i-2; err = 0;
    rc = sqlite3_exec(db, argv[i], row, 0, &err);
    if( rc ){
      snprintf(b, sizeof b, "  s%d: error %d: %s", nStmt, sqlite3_extended_errcode(db), err);
      say(b); sqlite3_free(err);
    }
  }
  if( hold ){
    Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
    printf("  pager: eState=%d (%s) eLock=%d (%s) dbOrigSize=%u dbSize=%u "
           "dbFileSize=%u journalHdr=%lld journalOff=%lld\n",
           p->eState, stName[p->eState], p->eLock, lkName[p->eLock],
           p->dbOrigSize, p->dbSize, p->dbFileSize,
           (long long)p->journalHdr, (long long)p->journalOff);
    printf("ready\n");
    if( fgets(b, sizeof b, stdin)==0 ) b[0] = 0;
  }
  sqlite3_close_v2(db);
  if( hold ) printf("closed\n");
  return 0;
}
EOF

# sum.py TRACE OUT JBEFORE JAFTER SAME [all]: condense one strace of hj into
# the inputs of hasHotJournal() and what the connection did, up to its first
# full unlock (end of the first read; "all": whole trace), then print the row.
cat > sum.py <<'EOF'
import re, sys
tr, out, jb, ja, same = sys.argv[1:6]
whole = sys.argv[6:] == ['all']
LOCK = {0x40000000: 'PENDING', 0x40000001: 'RESERVED', 0x40000002: 'EXCLUSIVE'}
ev, inp, nw = [], {}, 0
for l in open(tr):
    l = re.sub(r'</[^>]*/([^/>]+)>', r'<\1>', l)          # fd paths -> base names
    l = re.sub(r'"/[^"]*/([^/"]+)"', r'"\1"', l)
    lk = re.search(r'F_SETLK, \{l_type=(\w+), l_whence=SEEK_SET, l_start=(\d+), l_len=(\d+)\}\) = (.*)', l)
    if lk and lk.group(1) == 'F_UNLCK' and lk.group(2) == '0' and not whole:
        break
    if l.startswith('newfstatat(AT_FDCWD') and '"t.db-journal"' in l:
        m = re.search(r'st_size=(\d+)', l)
        ev.append('stat(j)=' + (m.group(1) if m else 'ENOENT'))
        inp.setdefault('j', (m.group(1) + ' B') if m else 'ENOENT')
    elif 'F_GETLK' in l:
        t = re.search(r'l_type=(\w+)', l).group(1)
        ev.append('GETLK(RESERVED)=' + t)
        inp['res'] = 'free' if t == 'F_UNLCK' else 'held'
    elif l.startswith('newfstatat(3<t.db>') and ev and ev[-1].startswith('GETLK'):
        sz = int(re.search(r'st_size=(\d+)', l).group(1))
        ev.append('fstat(db)=%d' % sz)
        inp['pg'] = '%d pages' % ((sz + 4095) // 4096)
    elif l.startswith('openat') and '"t.db-journal"' in l:
        mode = 'rw,creat' if 'O_CREAT' in l else ('rw' if 'O_RDWR' in l else 'ro')
        m = re.search(r'= -1 (\w+)', l)
        ev.append('open(j,%s)=%s' % (mode, m.group(1) if m else 'ok'))
    elif l.startswith('pread64(4<t.db-journal>') and re.search(r', 1, 0\) = 1', l):
        b = re.search(r'"\\x(..)"', l).group(1)
        ev.append('read(j,1@0)=0x' + b)
        inp['b0'] = '0x' + b
    elif lk and lk.group(1) == 'F_WRLCK':
        r = lk.group(4)
        ev.append('lock(%s)=%s' % (LOCK[int(lk.group(2))], 'ok' if r == '0' else r.split()[1]))
    elif l.startswith(('fdatasync', 'fsync')):
        f = re.search(r'\(\d+<([^>]+)>', l).group(1)
        ev.append('sync(%s)' % {'t.db': 'db', 't.db-journal': 'j'}.get(f, 'dir'))
    elif l.startswith('pwrite64(4<t.db-journal>'):
        m = re.search(r', (\d+), (\d+)\) = ', l)
        ev.append('pwrite(j,%s@%s)' % (m.group(1), m.group(2)))
    elif l.startswith('pwrite64(3<t.db>'):
        nw += 1
        if ev and ev[-1].startswith('pwrite(db)x'):
            ev[-1] = 'pwrite(db)x%d' % (int(ev[-1][11:]) + 1)
        else:
            ev.append('pwrite(db)x1')
    elif l.startswith('ftruncate(3<t.db>'):
        ev.append('ftruncate(db,%s)' % re.search(r', (\d+)\)', l).group(1))
    elif l.startswith('unlink') and '"t.db-journal"' in l:
        ev.append('unlink(j)')
# a journal record is written as pgno (4 B), page (4096 B), checksum (4 B)
i = 0
while i + 2 < len(ev):
    m = [re.match(r'pwrite\(j,(\d+)@(\d+)\)', e) for e in ev[i:i+3]]
    if all(m) and [x.group(1) for x in m] == ['4', '4096', '4']:
        ev[i:i+3] = ['rec(j@%s)' % m[0].group(2)]
    i += 1
print('  trace: ' + ' '.join(ev))
if whole:
    sys.exit(0)
o = open(out).read().splitlines()
s1 = [x[6:] for x in o if x.startswith('  s1: ')]
s2 = [x[6:] for x in o if x.startswith('  s2: ')]
excl = 'lock(EXCLUSIVE)=ok' in ev
if nw and excl:
    dec = 'hot: rolled back'
elif 'unlink(j)' in ev and not excl:
    dec = 'journal deleted, no playback'
elif excl:
    dec = 'assumed hot, EXCLUSIVE taken, then error'
elif s1 and s1[0].startswith('error 776'):
    dec = 'hot, read-only: refused'
else:
    dec = 'not hot'
integ = s2[0] if len(s2) == 1 else '%d rows, first: %s' % (len(s2), s2[0])
print('  row: inputs j=%s RESERVED=%s db=%s byte0=%s | %s | read: %s | journal %s -> %s | db == before-txn: %s | integrity_check: %s'
      % (inp.get('j', '-'), inp.get('res', '-'), inp.get('pg', '-'), inp.get('b0', '-'),
         dec, s1[0] if s1 else '-', jb, ja, same, integ))
EOF

gcc -O2 -Wall hj.c -lm -o hj || exit 1
HJ=$PWD/hj

st() { if [ -e "$1" ]; then stat -c %s "$1"; else echo absent; fi; }
same() { [ "$(sha256sum < "$1")" = "$(sha256sum < "$2")" ] && echo yes || echo no; }
Q1="SELECT (SELECT x FROM t WHERE id=1), sum(x), count(*) FROM t"
Q2="PRAGMA integrity_check(100000)"
STRACE="strace -y -x -e signal=none -o tr.txt -e trace=newfstatat,openat,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl"

# start_hold DIR SQL: start "hj hold" in DIR on two FIFOs, wait for "ready"
start_hold() {
  ( cd "$1" && mkfifo h.in h.out )
  ( cd "$1" && exec "$HJ" hold t.db "$2" < h.in > h.out ) &
  hpid=$!
  exec 7>"$1/h.in" 8<"$1/h.out"
  while IFS= read -r line <&8; do echo "$line"; [ "$line" = ready ] && break; done
}
# end_hold close|kill: let the holder close its connection, or SIGKILL it
end_hold() {
  if [ "$1" = kill ]; then kill -9 $hpid; else echo end >&7; fi
  while IFS= read -r line <&8; do echo "$line"; done
  wait $hpid 2>/dev/null; echo "  holder exit status $?"
  exec 7>&- 8<&-
}
# opener DIR MODE: run hj in DIR under strace with Q1 and Q2, print a row
opener() {
  ( cd "$1" && jb=$(st t.db-journal) && $STRACE ../hj $2 t.db "$Q1" "$Q2" > out.txt
    grep '^  log s1' out.txt | grep -v ' in "'
    python3 ../sum.py tr.txt out.txt "$jb" "$(st t.db-journal)" "$(same t.db ../before.db)" )
}

echo "== setup"
./hj rw t.db "PRAGMA journal_mode=DELETE" \
  "CREATE TABLE t(id INTEGER PRIMARY KEY, x INTEGER, pad TEXT)" \
  "CREATE INDEX tx ON t(x)" \
  "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<2000)
   INSERT INTO t SELECT i, i, printf('%0100d', i) FROM c" \
  "PRAGMA synchronous" "PRAGMA page_size" "PRAGMA page_count" "$Q1"
cp t.db before.db

echo "== crash: a writer with cache_size=10 spills, then gets SIGKILL before COMMIT"
mkdir crash; cp t.db crash/t.db
start_hold crash "PRAGMA cache_size=10; BEGIN; UPDATE t SET x = x + 1000000;
  INSERT INTO t SELECT id+2000, x, pad FROM t WHERE id<=200;"
echo "  mid-transaction: db $(st crash/t.db) B, journal $(st crash/t.db-journal) B, db == before-txn: $(same crash/t.db before.db)"
end_hold kill
echo "  journal byte 0 = $(od -A n -t x1 -N 1 crash/t.db-journal | tr -d ' ')"

echo "== case 1: all four conditions hold"
mkdir c1; cp crash/t.db crash/t.db-journal c1/
opener c1 rw

echo "== case 2: journal moved away"
mkdir c2; cp crash/t.db c2/; cp crash/t.db-journal c2/moved-journal
opener c2 rw
( cd c2 && ../hj rw t.db "EXPLAIN QUERY PLAN $Q1" | sed 's/^  s1:/  plan:/' )

echo "== case 2b: journal is an empty file"
mkdir c2b; cp crash/t.db c2b/; : > c2b/t.db-journal
opener c2b rw

echo "== case 3: another process holds RESERVED (journal put back after its BEGIN IMMEDIATE)"
mkdir c3; cp crash/t.db c3/; cp crash/t.db-journal c3/moved-journal
start_hold c3 "BEGIN IMMEDIATE"
mv c3/moved-journal c3/t.db-journal
opener c3 rw
end_hold close
echo "  next opener after the holder ended:"
opener c3 rw

echo "== case 3b: a live writer with synchronous=OFF holds RESERVED and its own journal"
mkdir c3b; cp before.db c3b/t.db
start_hold c3b "PRAGMA synchronous=OFF; BEGIN; UPDATE t SET x = x + 1000000 WHERE id=1;"
echo "  journal byte 0 = $(od -A n -t x1 -N 1 c3b/t.db-journal | tr -d ' ')"
opener c3b rw
end_hold close
echo "  journal after the writer closed: $(st c3b/t.db-journal)"

echo "== case 4: database file has 0 pages"
mkdir c4; cp crash/t.db-journal c4/; : > c4/t.db
opener c4 rw

echo "== case 5: journal byte 0 is 0x00 (writer killed before its first journal sync)"
mkdir c5; cp before.db c5/t.db
start_hold c5 "BEGIN; UPDATE t SET x = x + 1000000 WHERE id<=100;"
end_hold kill
echo "  journal bytes 0-27: $(od -A n -t x1 -N 28 c5/t.db-journal | tr -s ' \n' ' ' | sed 's/^ //; s/ $//')"
opener c5 rw
echo "  next write transaction (UPDATE t SET x = 7 WHERE id=1):"
( cd c5 && jb=$(st t.db-journal) && $STRACE ../hj rw t.db "UPDATE t SET x = 7 WHERE id=1" > out.txt
  python3 ../sum.py tr.txt out.txt "$jb" "$(st t.db-journal)" "$(same t.db ../before.db)" all
  ../hj rw t.db "$Q1" | sed 's/^  s1:/  read:/' )

echo "== case 6: journal cannot be opened (mode 000)"
mkdir c6; cp crash/t.db crash/t.db-journal c6/; chmod 000 c6/t.db-journal
opener c6 rw
chmod 644 c6/t.db-journal
echo "  next opener after chmod 644:"
opener c6 rw

echo "== case 7: read-only connection"
mkdir c7; cp crash/t.db crash/t.db-journal c7/
opener c7 ro
```

</details>

<details>
<summary>Output</summary>

```bash
bash hot-rule.sh
# -> == setup
# ->   s1: delete
# ->   s5: 2
# ->   s6: 4096
# ->   s7: 65
# ->   s8: 1|2001000|2000
# -> == crash: a writer with cache_size=10 spills, then gets SIGKILL before COMMIT
# ->   pager: eState=4 (WRITER_DBMOD) eLock=4 (EXCLUSIVE) dbOrigSize=65 dbSize=73 dbFileSize=70 journalHdr=280576 journalOff=281088
# -> ready
# ->   mid-transaction: db 286720 B, journal 281088 B, db == before-txn: no
# ->   holder exit status 137
# ->   journal byte 0 = d9
# -> == case 1: all four conditions hold
# ->   log s1 (539): recovered 65 pages from t.db-journal
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=286720 open(j,ro)=ok read(j,1@0)=0xd9 lock(EXCLUSIVE)=ok stat(j)=281088 open(j,rw)=ok sync(j) ftruncate(db,266240) pwrite(db)x65 sync(db) unlink(j)
# ->   row: inputs j=281088 B RESERVED=free db=70 pages byte0=0xd9 | hot: rolled back | read: 1|2001000|2000 | journal 281088 -> absent | db == before-txn: yes | integrity_check: ok
# -> == case 2: journal moved away
# ->   trace: stat(j)=ENOENT
# ->   row: inputs j=ENOENT RESERVED=- db=- byte0=- | not hot | read: 1000001|1677676670|1740 | journal absent -> absent | db == before-txn: no | integrity_check: 1724 rows, first: *** in database main *** / Tree 2 page 2 cell 1: Rowid 74 out of order / Tree 2 page 2 cell 0: Rowid 37 out of order
# ->   plan: 3|0|210|SCAN t USING COVERING INDEX tx
# ->   plan: 13|0|0|SCALAR SUBQUERY 1
# ->   plan: 17|13|33|SEARCH t USING INTEGER PRIMARY KEY (rowid=?)
# -> == case 2b: journal is an empty file
# ->   trace: stat(j)=0
# ->   row: inputs j=0 B RESERVED=- db=- byte0=- | not hot | read: 1000001|1677676670|1740 | journal 0 -> 0 | db == before-txn: no | integrity_check: 1724 rows, first: *** in database main *** / Tree 2 page 2 cell 1: Rowid 74 out of order / Tree 2 page 2 cell 0: Rowid 37 out of order
# -> == case 3: another process holds RESERVED (journal put back after its BEGIN IMMEDIATE)
# ->   pager: eState=2 (WRITER_LOCKED) eLock=2 (RESERVED) dbOrigSize=70 dbSize=70 dbFileSize=70 journalHdr=0 journalOff=0
# -> ready
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_WRLCK fstat(db)=286720
# ->   row: inputs j=281088 B RESERVED=held db=70 pages byte0=- | not hot | read: 1000001|1677676670|1740 | journal 281088 -> 281088 | db == before-txn: no | integrity_check: 1724 rows, first: *** in database main *** / Tree 2 page 2 cell 1: Rowid 74 out of order / Tree 2 page 2 cell 0: Rowid 37 out of order
# -> closed
# ->   holder exit status 0
# ->   next opener after the holder ended:
# ->   log s1 (539): recovered 65 pages from t.db-journal
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=286720 open(j,ro)=ok read(j,1@0)=0xd9 lock(EXCLUSIVE)=ok stat(j)=281088 open(j,rw)=ok sync(j) ftruncate(db,266240) pwrite(db)x65 sync(db) unlink(j)
# ->   row: inputs j=281088 B RESERVED=free db=70 pages byte0=0xd9 | hot: rolled back | read: 1|2001000|2000 | journal 281088 -> absent | db == before-txn: yes | integrity_check: ok
# -> == case 3b: a live writer with synchronous=OFF holds RESERVED and its own journal
# ->   pager: eState=3 (WRITER_CACHEMOD) eLock=2 (RESERVED) dbOrigSize=65 dbSize=65 dbFileSize=65 journalHdr=0 journalOff=12824
# -> ready
# ->   journal byte 0 = d9
# ->   trace: stat(j)=12824 GETLK(RESERVED)=F_WRLCK fstat(db)=266240
# ->   row: inputs j=12824 B RESERVED=held db=65 pages byte0=- | not hot | read: 1|2001000|2000 | journal 12824 -> 12824 | db == before-txn: yes | integrity_check: ok
# -> closed
# ->   holder exit status 0
# ->   journal after the writer closed: absent
# -> == case 4: database file has 0 pages
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=0 lock(RESERVED)=ok unlink(j)
# ->   row: inputs j=281088 B RESERVED=free db=0 pages byte0=- | journal deleted, no playback | read: error 1: no such table: t | journal 281088 -> absent | db == before-txn: no | integrity_check: ok
# -> == case 5: journal byte 0 is 0x00 (writer killed before its first journal sync)
# ->   pager: eState=3 (WRITER_CACHEMOD) eLock=2 (RESERVED) dbOrigSize=65 dbSize=66 dbFileSize=65 journalHdr=0 journalOff=29240
# -> ready
# ->   holder exit status 137
# ->   journal bytes 0-27: 00 00 00 00 00 00 00 00 00 00 00 00 4a 6f ae a3 00 00 00 41 00 00 02 00 00 00 10 00
# ->   trace: stat(j)=29240 GETLK(RESERVED)=F_UNLCK fstat(db)=266240 open(j,ro)=ok read(j,1@0)=0x00
# ->   row: inputs j=29240 B RESERVED=free db=65 pages byte0=0x00 | not hot | read: 1|2001000|2000 | journal 29240 -> 29240 | db == before-txn: yes | integrity_check: ok
# ->   next write transaction (UPDATE t SET x = 7 WHERE id=1):
# ->   trace: stat(j)=29240 GETLK(RESERVED)=F_UNLCK fstat(db)=266240 open(j,ro)=ok read(j,1@0)=0x00 stat(j)=29240 GETLK(RESERVED)=F_UNLCK fstat(db)=266240 open(j,ro)=ok read(j,1@0)=0x00 lock(RESERVED)=ok open(j,rw,creat)=ok pwrite(j,512@0) rec(j@512) rec(j@4616) lock(PENDING)=ok lock(EXCLUSIVE)=ok rec(j@8720) sync(j) sync(dir) pwrite(j,12@0) sync(j) pwrite(db)x3 sync(db) unlink(j)
# ->   read: 7|2001006|2000
# -> == case 6: journal cannot be opened (mode 000)
# ->   log s1 (14): cannot open file at line 46904 of [bf7c7f3003]
# ->   log s1 (14): os_unix.c:46904: (13) open(t.db-journal) -
# ->   log s1 (14): cannot open file at line 46904 of [bf7c7f3003]
# ->   log s1 (14): os_unix.c:46904: (13) open(t.db-journal) -
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=286720 open(j,ro)=EACCES lock(EXCLUSIVE)=ok stat(j)=281088 open(j,rw)=EACCES stat(j)=281088 open(j,ro)=EACCES
# ->   row: inputs j=281088 B RESERVED=free db=70 pages byte0=- | assumed hot, EXCLUSIVE taken, then error | read: error 14: unable to open database file | journal 281088 -> 281088 | db == before-txn: no | integrity_check: error 14: unable to open database file
# ->   next opener after chmod 644:
# ->   log s1 (539): recovered 65 pages from t.db-journal
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=286720 open(j,ro)=ok read(j,1@0)=0xd9 lock(EXCLUSIVE)=ok stat(j)=281088 open(j,rw)=ok sync(j) ftruncate(db,266240) pwrite(db)x65 sync(db) unlink(j)
# ->   row: inputs j=281088 B RESERVED=free db=70 pages byte0=0xd9 | hot: rolled back | read: 1|2001000|2000 | journal 281088 -> absent | db == before-txn: yes | integrity_check: ok
# -> == case 7: read-only connection
# ->   trace: stat(j)=281088 GETLK(RESERVED)=F_UNLCK fstat(db)=286720 open(j,ro)=ok read(j,1@0)=0xd9
# ->   row: inputs j=281088 B RESERVED=free db=70 pages byte0=0xd9 | hot, read-only: refused | read: error 776: attempt to write a readonly database | journal 281088 -> 281088 | db == before-txn: no | integrity_check: error 776: attempt to write a readonly database
```

</details>

Các dòng của Output:

<div align="center">

| Dòng hay trường | Nghĩa |
|:---|:---|
| `s5: 2` ... `s8:` | `synchronous` (2 là `FULL`), page size, số page, rồi giá trị đọc được |
| `read:`, `s8:` | Ba số: `x` của row 1, tổng cột `x`, số row |
| `pager:` | Trạng thái pager của writer ngay trước khi bị giết |
| `trace:` | Lời gọi hệ thống của connection mở database, tới hết lần đọc đầu tiên. `j` là journal, `db` là file database |
| `inputs` | Bốn đầu vào của `hasHotJournal()`. Dấu `-` là đầu vào không được xét, vì một điều kiện trước đó đã không thoả |
| Ô kế `inputs` | Việc connection đã làm, chương trình suy ra từ lời gọi quan sát được và mã lỗi |
| `journal A -> B` | Kích thước journal trước và sau khi mở |
| `db == before-txn` | SHA-256 của file database có bằng bản chụp trước transaction không |

</div>

Dòng `pager:` của writer cho thấy trạng thái nó để lại. Writer ở `WRITER_DBMOD` và giữ EXCLUSIVE, vì spill đã ghi page vào file database. Transaction bắt đầu ở 65 page (`dbOrigSize`), nay file có 70 page (`dbFileSize`), tức $70 \cdot 4096 = 286720$ byte như dòng `mid-transaction`. Transaction có tất cả 73 page (`dbSize`), tính cả các page chỉ nằm trong cache. `journalHdr` là offset của header cuối cùng, được ghi sau lần sync cuối, nên magic của nó vẫn bằng 0. `journalOff` bằng `journalHdr` cộng 512, tức chưa có record nào sau header đó. Byte 0 của journal là `d9`, được ghi ở lần spill đầu.

Từng ca đổi một đầu vào:

- **Ca 1: đủ bốn điều kiện.** Connection lấy EXCLUSIVE, cắt file về 65 page, chép lại 65 page, rồi xoá journal. Log 539 là `SQLITE_NOTICE_RECOVER_ROLLBACK` (mục 2.3). File database giống từng byte bản trước transaction, và `integrity_check` trả `ok`. Mục 4.2 đi qua từng lời gọi của ca này.
- **Ca 2 và 2b: không thấy journal.** Ca 2 đổi tên journal, ca 2b cắt nó về 0 byte. Unix VFS coi file thường dài 0 byte là không tồn tại, nên hai ca cho cùng kết quả. Connection đọc thẳng file ghi dở. Row 1 đã mang giá trị mới `1000001`, còn `count(*)` ra 1740, không phải 2000 hay 2200. Dòng `plan:` cho thấy `count(*)` đọc index `tx`, mà index cũng mới ghi được một phần. `integrity_check` trả 1724 dòng: dòng đầu `*** in database main ***`, rồi 1723 lỗi.
- **Ca 3: một process khác giữ RESERVED.** Process đó mở database lúc journal đang bị đổi tên, chạy `BEGIN IMMEDIATE`, rồi journal được trả về chỗ cũ. Connection mở sau dừng ở điều kiện 2, không đọc byte 0, và đọc file ghi dở như ca 2. Nó tin rằng journal thuộc về process đang giữ RESERVED. Khi process đó đóng, connection mở kế tiếp rollback đủ 65 page.
- **Ca 3b: lý do có điều kiện 2.** Writer với `synchronous=OFF` ghi magic ngay lần ghi header đầu tiên ([`pager.c` dòng 1495-1499](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1499)). Journal của nó bắt đầu bằng `d9` khi nó mới giữ RESERVED và chưa ghi file database. Đó là journal của một transaction đang chạy. Điều kiện 2 làm connection kia bỏ qua journal này và đọc dữ liệu đã commit. Ở `synchronous=FULL`, journal ở giai đoạn này có byte 0 bằng 0, nên điều kiện 4 đã đủ loại nó. Điều kiện 2 cần cho `synchronous=OFF` và cho thiết bị báo `SAFE_APPEND`, hai trường hợp ghi magic ngay từ đầu.
- **Ca 4: file database 0 page.** Connection lấy RESERVED, xoá journal, không playback. Comment ở [`pager.c` dòng 5216-5223](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5216-L5223) nêu hai khả năng: journal sót lại của một database cũ cùng tên, hay transaction đầu tiên của database mới bị huỷ. Trường hợp nào cũng không có gì để chép lại.
- **Ca 5: byte 0 bằng 0.** Một writer khác bị giết khi còn ở `WRITER_CACHEMOD`, trước lần sync journal đầu tiên. Magic và `nRec` trong header đều bằng 0, còn các trường sau đã mang giá trị thật: `00 00 00 41` là 65 page. File database chưa bị ghi, nên journal không hot và ở lại trên đĩa.
- **Ca 6: không mở được journal.** Journal có quyền 000, nên `open()` trả `EACCES`. Connection coi journal là hot, lấy EXCLUSIVE, không mở được journal để ghi, rồi trả lỗi 14 (`SQLITE_CANTOPEN`) và bỏ lock. Không byte nào bị ghi. Hai cặp dòng `log` là lỗi `open` mà unix VFS ghi ra, và "line 46904" là số dòng trong amalgamation. Sau `chmod 644`, connection kế tiếp rollback bình thường.
- **Ca 7: connection chỉ đọc.** `hasHotJournal()` đi hết bốn điều kiện, rồi connection trả 776 trước khi xin thêm lock nào. 776 là `SQLITE_READONLY_ROLLBACK`, tức 8 cộng `3 << 8` ([`sqlite.h.in` dòng 558](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in#L558)). Journal và database giữ nguyên.

Journal của ca 5 ở lại trên đĩa, nên transaction ghi kế tiếp mở lại file với `O_CREAT`, không cắt nó, và ghi header mới đè lên từ offset 0. Byte cũ phía sau record cuối của journal mới không được dùng, trừ một chỗ. Sau `nRec` record, playback tìm header kế tiếp ở biên sector ngay sau record cuối, và byte cũ ở đó có thể trông như một header hợp lệ. Vì vậy `syncJournal()` đọc 8 byte ở chỗ đó, và xoá byte đầu nếu chúng là magic ([`pager.c` dòng 4380-4385](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4380-L4385)). Đó là lần đọc ở dòng 22 của trace mục 2.2.

> Ca 2 là cách phổ biến để làm hỏng database SQLite: sau crash, ai đó xoá hay đổi tên file `-journal` vì nghĩ nó là rác. [Tài liệu howtocorrupt, mục 1.3](https://www.sqlite.org/howtocorrupt.html#_deleting_a_hot_journal) viết: *"If the hot journal files are moved, deleted, or renamed after a crash or power failure, then automatic recovery will not work and the database may go corrupt"*. Hot journal phải nằm cạnh file database, đúng tên, cho tới khi một connection mở lại database.

### 4.2. Các bước rollback

Connection gặp hot journal làm sáu việc: lấy EXCLUSIVE, sync journal, cắt file database về kích thước cũ, chép từng bản gốc về chỗ cũ, sync file database, rồi kết thúc journal. Chương trình dưới đây dùng lại trạng thái crash và ca 1 ở mục 4.1. Nó in từng lời gọi hệ thống của connection mở lại, kèm dòng source sinh ra lời gọi đó. Phần cuối chạy cùng việc mở với một bản build có `synchronous=OFF` làm mặc định.

<details>
<summary>Code</summary>

```bash
# Shows, step by step, what a connection does when it finds a hot journal
# (the crash and case 1 of the decision-rule lab): the syscalls of hasHotJournal(),
# sqlite3PagerSharedLock(), pager_playback() and pager_end_transaction()
# in src/pager.c. SQLite 3.53.4, journal_mode=DELETE, synchronous=FULL.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash hot-steps.sh
set -u
export LC_ALL=C

# hj: one SQLite connection in one process. "rw" and "ro" open the database
# read-write or read-only and run each SQL argument, printing its rows as
# "sN: ..." and sqlite3_log() messages as "log sN (code): ...". "hold" also
# prints the pager state and "ready", then waits for a line on stdin before
# it closes the connection.
cat > hj.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"
#include <unistd.h>
static char cwd[4096];
static int nStmt;
static void say(const char *s){  /* print s without the cwd prefix, newlines
                                    and trailing blanks */
  char o[1200]; size_t n = strlen(cwd), k = 0;
  while( *s && k < sizeof o - 4 ){
    if( n && strncmp(s, cwd, n)==0 && s[n]=='/' ){ s += n+1; continue; }
    if( *s=='\n' ){ memcpy(o+k, " / ", 3); k += 3; s++; continue; }
    o[k++] = *s++;
  }
  while( k && o[k-1]==' ' ) k--;
  o[k] = 0; puts(o);
}
static void logcb(void *u, int code, const char *msg){
  char b[600]; (void)u;
  snprintf(b, sizeof b, "  log s%d (%d): %s", nStmt, code, msg); say(b);
}
static int row(void *u, int n, char **v, char **c){
  char b[600]; int i, k = 0; (void)u; (void)c;
  k += snprintf(b+k, sizeof b-k, "  s%d: ", nStmt);
  for(i=0; i<n; i++) k += snprintf(b+k, sizeof b-k, "%s%s", i?"|":"", v[i]?v[i]:"NULL");
  say(b); return 0;
}
static const char *stName[] = {"OPEN","READER","WRITER_LOCKED","WRITER_CACHEMOD",
  "WRITER_DBMOD","WRITER_FINISHED","ERROR"};
static const char *lkName[] = {"NO_LOCK","SHARED","RESERVED","PENDING","EXCLUSIVE"};
int main(int argc, char **argv){
  sqlite3 *db; int rc, i; char *err; char b[600];
  int ro = strcmp(argv[1], "ro")==0, hold = strcmp(argv[1], "hold")==0;
  setvbuf(stdout, 0, _IONBF, 0);
  if( !getcwd(cwd, sizeof cwd) ) cwd[0] = 0;
  sqlite3_config(SQLITE_CONFIG_LOG, logcb, (void*)0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  rc = sqlite3_open_v2(argv[2], &db,
         ro ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
  if( rc ){ printf("  open: %d\n", rc); return 1; }
  sqlite3_extended_result_codes(db, 1);
  for(i=3; i<argc; i++){
    nStmt = i-2; err = 0;
    rc = sqlite3_exec(db, argv[i], row, 0, &err);
    if( rc ){
      snprintf(b, sizeof b, "  s%d: error %d: %s", nStmt, sqlite3_extended_errcode(db), err);
      say(b); sqlite3_free(err);
    }
  }
  if( hold ){
    Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
    printf("  pager: eState=%d (%s) eLock=%d (%s) dbOrigSize=%u dbSize=%u "
           "dbFileSize=%u journalHdr=%lld journalOff=%lld\n",
           p->eState, stName[p->eState], p->eLock, lkName[p->eLock],
           p->dbOrigSize, p->dbSize, p->dbFileSize,
           (long long)p->journalHdr, (long long)p->journalOff);
    printf("ready\n");
    if( fgets(b, sizeof b, stdin)==0 ) b[0] = 0;
  }
  sqlite3_close_v2(db);
  if( hold ) printf("closed\n");
  return 0;
}
EOF

# steps.py TRACE: print the opener's syscalls up to the end of its first
# read, condensed, each with the step of src/pager.c that issues it.
cat > steps.py <<'EOF'
import re, sys
L = []
for l in open(sys.argv[1]):
    l = re.sub(r'</[^>]*/([^/>]+)>', r'<\1>', l.rstrip('\n'))
    l = re.sub(r'"/[^"]*/([^/"]+)"', r'"\1"', l)
    L.append(l)
def data(l):                     # bytes of the string strace -x printed
    s = re.search(r'"((?:[^"\\]|\\.)*)"', l).group(1)
    b, i = bytearray(), 0
    while i < len(s):
        if s[i] == '\\':
            if s[i+1] == 'x':
                b.append(int(s[i+2:i+4], 16)); i += 4; continue
            b.append(ord({'n': '\n', 't': '\t', 'r': '\r', 'v': '\v', 'f': '\f'}.get(s[i+1], s[i+1]))); i += 2
            continue
        b.append(ord(s[i])); i += 1
    return bytes(b)
def u32(l):                      # value of a 4-byte big-endian pread
    return int.from_bytes(data(l), 'big')
def off(l):
    return int(re.search(r', (\d+)\) = \d+$', l).group(1))
LK = {'1073741824': 'PENDING', '1073741825': 'RESERVED', '1073741826': 'SHARED(510)'}
def lock(l):
    m = re.search(r'(F_SETLK|F_GETLK), \{l_type=(\w+), l_whence=SEEK_SET, l_start=(\d+), l_len=(\d+)', l)
    name = LK.get(m.group(3), 'all' if m.group(3) == '0' else m.group(3))
    if m.group(3) == '1073741824' and m.group(4) == '2':
        name = 'PENDING+RESERVED'
    return '%s %s %s' % (m.group(1), m.group(2), name)
out = []
def say(s, src):
    out.append('%-58s %s' % (s, src))
i, n = 0, len(L)
while i < n and 'F_SETLK' not in L[i]:
    i += 1
phase = 'shared'
seg, allpg = 0, []
while i < n:
    l = L[i]
    if 'F_SETLK' in l or 'F_GETLK' in l:
        d = lock(l)
        if d == 'F_SETLK F_UNLCK all':
            say('fcntl ' + d, 'end of the first read: pager_unlock 1902')
            break
        src = {'F_SETLK F_RDLCK PENDING': 'SHARED: pager_wait_on_lock(SHARED) 5318',
               'F_SETLK F_RDLCK SHARED(510)': '',
               'F_SETLK F_UNLCK PENDING': '',
               'F_GETLK F_UNLCK RESERVED': 'hasHotJournal: sqlite3OsCheckReservedLock 5209',
               'F_SETLK F_WRLCK SHARED(510)': 'EXCLUSIVE from SHARED: pagerLockDb 5354',
               'F_SETLK F_UNLCK PENDING+RESERVED': ''}.get(d, '')
        if d == 'F_SETLK F_RDLCK SHARED(510)' and phase == 'done':
            src = 'back to SHARED: pagerUnlockDb(SHARED) 2174'
        say('fcntl ' + d, src)
    elif l.startswith('newfstatat(AT_FDCWD') and '"t.db-journal"' in l:
        sz = re.search(r'st_size=(\d+)', l).group(1)
        say('stat t.db-journal: %s B' % sz,
            'hasHotJournal: sqlite3OsAccess 5196' if phase == 'shared'
            else 'journal still there? sqlite3OsAccess 5375')
    elif l.startswith('newfstatat(3<t.db>') and 'GETLK' in L[i-1]:
        sz = int(re.search(r'st_size=(\d+)', l).group(1))
        say('fstat t.db: %d B = %d pages' % (sz, sz // 4096), 'hasHotJournal: pagerPagecount 5214')
    elif l.startswith('openat') and '"t.db-journal"' in l:
        if 'O_RDWR' in l:
            say('open t.db-journal O_RDWR', 'sqlite3OsOpen 5381')
        else:
            say('open t.db-journal O_RDONLY', 'hasHotJournal: sqlite3OsOpen 5240')
    elif l.startswith('pread64(4<t.db-journal>') and re.search(r', 1, 0\) = 1$', l):
        say('pread t.db-journal 1 B @0 = 0x%s' % data(l).hex(), 'hasHotJournal: sqlite3OsRead 5244')
        phase = 'excl'
    elif l.startswith('fdatasync(4<t.db-journal>'):
        say('fdatasync t.db-journal', 'pagerSyncHotJournal 4097')
        k = i + 1
        while L[k].startswith('newfstatat(4<t.db-journal>'):
            k += 1
        say('fstat t.db-journal x%d' % (k - i - 1), 'pagerSyncHotJournal 4100, pager_playback 2881, readSuperJournal 1312')
        i = k
        continue
    elif l.startswith('pread64(4<t.db-journal>') and ', 4, ' in l and phase == 'excl':
        say('pread 4 B @%d (size-16) = %d' % (off(l), u32(l)), 'readSuperJournal 1314: length 0, no super-journal')
        phase = 'play'
    elif l.startswith('pread64(4<t.db-journal>') and ', 8, ' in l:
        o = off(l)
        magic = data(l).hex()
        if magic != 'd9d505f920a163d7':
            say('pread 8 B @%d = %s' % (o, magic), 'readJournalHdr 1619-1624: bad magic, SQLITE_DONE')
            i += 1
            continue
        f = []
        k = i + 1
        while L[k].startswith('pread64(4<t.db-journal>') and re.search(r', 4, %d\) = 4$' % (o + 8 + 4 * len(f)), L[k]):
            f.append(u32(L[k]))
            k += 1
        seg += 1
        hdr = 'hdr @%d: magic ok nRec=%d dbSize=%d' % (o, f[0], f[2])
        if len(f) == 5:
            hdr += ' sector=%d page=%d' % (f[3], f[4])
        say(hdr, 'readJournalHdr 1619, 1631-1633' + (', 1644-1645' if len(f) == 5 else ''))
        i = k
        if L[i].startswith('newfstatat(3<t.db>') and L[i+1].startswith('ftruncate'):
            say('fstat t.db, ftruncate t.db to %s B' % re.search(r', (\d+)\) = 0', L[i+1]).group(1),
                'pager_truncate(mxPg) 2952 -> 2732, 2736')
            i += 2
        pg, ok = [], True
        while (i + 3 < n and L[i].startswith('pread64(4<t.db-journal>') and ', 4, ' in L[i]
               and ', 4096, ' in L[i+1] and L[i+3].startswith('pwrite64(3<t.db>')):
            p = u32(L[i])
            pg.append(p)
            ok = ok and off(L[i+3]) == (p - 1) * 4096
            i += 4
        say('  %d records pgno %s, pwrite t.db at (pgno-1)*4096: %s'
            % (len(pg), ','.join(map(str, pg)), 'yes' if ok else 'NO'),
            'pager_playback_one_page')
        allpg += pg
        continue
    elif l.startswith('fdatasync(3<t.db>'):
        say('fdatasync t.db', 'pager_playback: sqlite3PagerSync 3026')
    elif l.startswith('unlink') and '"t.db-journal"' in l:
        say('unlink t.db-journal', 'pager_end_transaction: sqlite3OsDelete 2120')
        phase = 'done'
    elif 'F_UNLCK PENDING+RESERVED' in out[-1]:
        k = i
        while k < n and not re.search(r'F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0', L[k]):
            k += 1
        say('... %d syscalls: rest of the first read (page 1)' % (k - i), '')
        i = k
        continue
    i += 1
for s in out:
    print(s.rstrip())
print('pages restored: %d, distinct: %d, equal to 1..%d: %s'
      % (len(allpg), len(set(allpg)), max(allpg), sorted(allpg) == list(range(1, max(allpg) + 1))))
EOF

gcc -O2 -Wall hj.c -lm -o hj || exit 1
HJ=$PWD/hj
gcc -O2 -Wall -DSQLITE_DEFAULT_SYNCHRONOUS=0 hj.c -lm -o hj-off || exit 1

st() { if [ -e "$1" ]; then stat -c %s "$1"; else echo absent; fi; }
same() { [ "$(sha256sum < "$1")" = "$(sha256sum < "$2")" ] && echo yes || echo no; }
Q1="SELECT (SELECT x FROM t WHERE id=1), sum(x), count(*) FROM t"
Q2="PRAGMA integrity_check(100000)"
STRACE="strace -y -x -e signal=none -o tr.txt -e trace=newfstatat,openat,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl"

# start_hold DIR SQL: start "hj hold" in DIR on two FIFOs, wait for "ready"
start_hold() {
  ( cd "$1" && mkfifo h.in h.out )
  ( cd "$1" && exec "$HJ" hold t.db "$2" < h.in > h.out ) &
  hpid=$!
  exec 7>"$1/h.in" 8<"$1/h.out"
  while IFS= read -r line <&8; do echo "$line"; [ "$line" = ready ] && break; done
}
# end_hold close|kill: let the holder close its connection, or SIGKILL it
end_hold() {
  if [ "$1" = kill ]; then kill -9 $hpid; else echo end >&7; fi
  while IFS= read -r line <&8; do echo "$line"; done
  wait $hpid 2>/dev/null; echo "  holder exit status $?"
  exec 7>&- 8<&-
}
echo "== setup"
./hj rw t.db "PRAGMA journal_mode=DELETE" \
  "CREATE TABLE t(id INTEGER PRIMARY KEY, x INTEGER, pad TEXT)" \
  "CREATE INDEX tx ON t(x)" \
  "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<2000)
   INSERT INTO t SELECT i, i, printf('%0100d', i) FROM c" \
  "PRAGMA synchronous" "PRAGMA page_size" "PRAGMA page_count" "$Q1"
cp t.db before.db

echo "== crash: a writer with cache_size=10 spills, then gets SIGKILL before COMMIT"
mkdir crash; cp t.db crash/t.db
start_hold crash "PRAGMA cache_size=10; BEGIN; UPDATE t SET x = x + 1000000;
  INSERT INTO t SELECT id+2000, x, pad FROM t WHERE id<=200;"
end_hold kill
echo "  crashed: db $(st crash/t.db) B, journal $(st crash/t.db-journal) B"

echo "== opener under strace (newfstatat/openat calls inside the VFS omitted)"
mkdir c1; cp crash/t.db crash/t.db-journal c1/
( cd c1 && $STRACE ../hj rw t.db "$Q1" && python3 ../steps.py tr.txt
  echo "  journal after: $(st t.db-journal), db $(st t.db) B, db == before-txn: $(same t.db ../before.db)" )

echo "== same opener built with -DSQLITE_DEFAULT_SYNCHRONOUS=0 (synchronous=OFF)"
mkdir c2; cp crash/t.db crash/t.db-journal c2/
( cd c2 && $STRACE ../hj-off rw t.db "PRAGMA synchronous" "$Q1"
  echo "  fdatasync/fsync calls: $(grep -c -E '^(fdatasync|fsync)' tr.txt), unlink(j): $(grep -c '^unlink' tr.txt), db == before-txn: $(same t.db ../before.db)" )
```

</details>

<details>
<summary>Output</summary>

```bash
bash hot-steps.sh
# -> == setup
# ->   s1: delete
# ->   s5: 2
# ->   s6: 4096
# ->   s7: 65
# ->   s8: 1|2001000|2000
# -> == crash: a writer with cache_size=10 spills, then gets SIGKILL before COMMIT
# ->   pager: eState=4 (WRITER_DBMOD) eLock=4 (EXCLUSIVE) dbOrigSize=65 dbSize=73 dbFileSize=70 journalHdr=280576 journalOff=281088
# -> ready
# ->   holder exit status 137
# ->   crashed: db 286720 B, journal 281088 B
# -> == opener under strace (newfstatat/openat calls inside the VFS omitted)
# ->   log s1 (539): recovered 65 pages from t.db-journal
# ->   s1: 1|2001000|2000
# -> fcntl F_SETLK F_RDLCK PENDING                              SHARED: pager_wait_on_lock(SHARED) 5318
# -> fcntl F_SETLK F_RDLCK SHARED(510)
# -> fcntl F_SETLK F_UNLCK PENDING
# -> stat t.db-journal: 281088 B                                hasHotJournal: sqlite3OsAccess 5196
# -> fcntl F_GETLK F_UNLCK RESERVED                             hasHotJournal: sqlite3OsCheckReservedLock 5209
# -> fstat t.db: 286720 B = 70 pages                            hasHotJournal: pagerPagecount 5214
# -> open t.db-journal O_RDONLY                                 hasHotJournal: sqlite3OsOpen 5240
# -> pread t.db-journal 1 B @0 = 0xd9                           hasHotJournal: sqlite3OsRead 5244
# -> fcntl F_SETLK F_WRLCK SHARED(510)                          EXCLUSIVE from SHARED: pagerLockDb 5354
# -> stat t.db-journal: 281088 B                                journal still there? sqlite3OsAccess 5375
# -> open t.db-journal O_RDWR                                   sqlite3OsOpen 5381
# -> fdatasync t.db-journal                                     pagerSyncHotJournal 4097
# -> fstat t.db-journal x3                                      pagerSyncHotJournal 4100, pager_playback 2881, readSuperJournal 1312
# -> pread 4 B @281072 (size-16) = 0                            readSuperJournal 1314: length 0, no super-journal
# -> hdr @0: magic ok nRec=7 dbSize=65 sector=512 page=4096     readJournalHdr 1619, 1631-1633, 1644-1645
# -> fstat t.db, ftruncate t.db to 266240 B                     pager_truncate(mxPg) 2952 -> 2732, 2736
# ->   7 records pgno 16,64,4,2,5,6,1, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @29696: magic ok nRec=6 dbSize=65                      readJournalHdr 1619, 1631-1633
# ->   6 records pgno 7,8,3,42,53,9, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @55296: magic ok nRec=4 dbSize=65                      readJournalHdr 1619, 1631-1633
# ->   4 records pgno 10,17,30,11, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @72704: magic ok nRec=4 dbSize=65                      readJournalHdr 1619, 1631-1633
# ->   4 records pgno 12,13,14,15, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @90112: magic ok nRec=4 dbSize=65                      readJournalHdr 1619, 1631-1633
# ->   4 records pgno 18,19,20,21, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @107520: magic ok nRec=5 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   5 records pgno 22,23,24,25,26, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @129024: magic ok nRec=4 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   4 records pgno 27,28,29,31, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @146432: magic ok nRec=5 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   5 records pgno 32,33,34,35,36, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @167936: magic ok nRec=4 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   4 records pgno 37,38,39,40, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @185344: magic ok nRec=4 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   4 records pgno 41,43,44,45, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @202752: magic ok nRec=5 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   5 records pgno 46,47,48,49,50, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @224256: magic ok nRec=5 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   5 records pgno 51,52,54,55,56, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @245760: magic ok nRec=4 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   4 records pgno 57,58,59,60, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> hdr @263168: magic ok nRec=4 dbSize=65                     readJournalHdr 1619, 1631-1633
# ->   4 records pgno 61,62,63,65, pwrite t.db at (pgno-1)*4096: yes pager_playback_one_page
# -> pread 8 B @280576 = 0000000000000000                       readJournalHdr 1619-1624: bad magic, SQLITE_DONE
# -> fdatasync t.db                                             pager_playback: sqlite3PagerSync 3026
# -> unlink t.db-journal                                        pager_end_transaction: sqlite3OsDelete 2120
# -> fcntl F_SETLK F_RDLCK SHARED(510)                          back to SHARED: pagerUnlockDb(SHARED) 2174
# -> fcntl F_SETLK F_UNLCK PENDING+RESERVED
# -> ... 3 syscalls: rest of the first read (page 1)
# -> fcntl F_SETLK F_UNLCK all                                  end of the first read: pager_unlock 1902
# -> pages restored: 65, distinct: 65, equal to 1..65: True
# ->   journal after: absent, db 266240 B, db == before-txn: yes
# -> == same opener built with -DSQLITE_DEFAULT_SYNCHRONOUS=0 (synchronous=OFF)
# ->   log s1 (539): recovered 65 pages from t.db-journal
# ->   s1: 0
# ->   s2: 1|2001000|2000
# ->   fdatasync/fsync calls: 0, unlink(j): 1, db == before-txn: yes
```

</details>

Các nhóm lời gọi, theo thứ tự trong trace:

<div align="center">

| Lời gọi | Việc | Source |
|:---|:---|:---|
| 3 lời gọi `fcntl` đầu | Lấy SHARED: read lock trên PENDING làm cửa chặn, read lock trên vùng SHARED, rồi bỏ PENDING | [`pager.c` dòng 5318](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5318), [`os_unix.c` dòng 1975-1980](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1980) |
| `stat` tới `pread` 1 byte | Bốn điều kiện của mục 4.1 | [`pager.c` dòng 5196-5244](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5196-L5244) |
| `F_WRLCK SHARED(510)` | Lên thẳng EXCLUSIVE từ SHARED | [`pager.c` dòng 5354](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5354) |
| `stat`, `open O_RDWR` | Kiểm journal còn đó, mở lại để ghi | [`pager.c` dòng 5372-5387](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5372-L5387) |
| `fdatasync t.db-journal` | Sync journal trước khi dùng nó | [`pager.c` dòng 4094-4103](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4094-L4103) |
| `pread 4 B @281072` | Đọc độ dài tên super-journal ở 16 byte cuối, được 0 | [`pager.c` dòng 1312-1317](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1312-L1317) |
| `hdr @0` | Đọc header đầu: magic, `nRec`, nonce, số page ban đầu, sector size, page size | [`pager.c` dòng 1618-1648](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1618-L1648) |
| `ftruncate t.db to 266240 B` | Cắt file về 65 page, trước khi ghi page nào | [`pager.c` dòng 2951-2960](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2951-L2960) |
| Các dòng `records pgno` | Mỗi record: đọc số page, nội dung, checksum, rồi ghi page vào offset $(p - 1) \cdot 4096$ | [`pager.c` dòng 2337-2361](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2337-L2361), [dòng 2441](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2441) |
| `pread 8 B @280576` | Header kế tiếp có magic bằng 0, playback dừng và coi là thành công | [`pager.c` dòng 1623-1624](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1623-L1624), [dòng 2911-2916](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2911-L2916) |
| `fdatasync t.db`, `unlink` | Sync file database, rồi kết thúc journal | [`pager.c` dòng 3023-3031](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3023-L3031) |
| Hai `fcntl` sau `unlink` | Về SHARED, bỏ PENDING và RESERVED | [`pager.c` dòng 2174](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2174) |

</div>

Mỗi bước có lý do riêng:

- **EXCLUSIVE không đi qua RESERVED.** Comment ở [`pager.c` dòng 5339-5349](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5339-L5349) giải thích lý do. Nếu lấy RESERVED trên đường lên EXCLUSIVE, một process khác sẽ thấy RESERVED và bỏ qua journal theo điều kiện 2 của mục 4.1. Process đó sẽ đọc database trong lúc rollback còn đang chạy. Không có RESERVED, process khác đi tới đúng bước này rồi không lấy được EXCLUSIVE. Khi lên EXCLUSIVE, unix VFS chỉ lấy PENDING nếu lock hiện tại là RESERVED ([`os_unix.c` dòng 1975-1976](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c#L1975-L1976)), nên trace không có lock PENDING ở bước này.
- **Journal được sync trước khi dùng.** Theo comment ở [`pager.c` dòng 4086-4089](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4086-L4089), nếu mất điện giữa lúc rollback, process khôi phục sau đó phải thấy đúng journal mà process này đã thấy. Hàm này cũng đặt `journalHdr` bằng kích thước journal, nên mọi record đều được coi là đã sync.
- **Super-journal.** Một transaction ghi nhiều database gắn bằng `ATTACH` dùng thêm một file super-journal ([tài liệu atomic commit, mục 5.2](https://www.sqlite.org/atomiccommit.html#_the_super_journal_file)). Tên file đó được nối vào cuối mỗi journal, và 16 byte cuối gồm độ dài tên, checksum và magic. Transaction một database không có tên đó. Độ dài đọc được là 0, nên playback đi tiếp như journal thường. Note này không đi sâu vào super-journal.
- **Cắt file trước, chép page sau.** Header đầu mang số page lúc transaction bắt đầu. Pager cắt file database về đúng kích thước đó trước record đầu tiên, nên 5 page mà transaction thêm vào bị bỏ, và không cần record nào cho chúng.
- **Header thứ hai trở đi.** Mỗi header nằm ở biên sector đầu tiên sau segment trước (mục 2.4). Ví dụ segment đầu có 7 record, kết thúc ở $512 + 7 \cdot 4104 = 29240$, và header kế tiếp ở 29696. Journal có 14 header hợp lệ.
- **Điểm dừng.** Header ở 280576 là header cuối của writer, được ghi sau lần sync cuối nên magic còn bằng 0. Playback gặp nó thì dừng.
- **File database được sync trước khi xoá journal.** Thứ tự này giống commit (mục 2.2): mất điện sau `unlink()` mà file database chưa sync thì không còn bản gốc nào để rollback lại.

Dòng `pages restored: 65, distinct: 65, equal to 1..65: True` cho thấy cả 65 page đều có record trong journal, và mỗi page được chép lại đúng một lần.

Bước cuối theo journal mode của connection đang khôi phục, không theo writer đã chết. Journal mode của rollback không lưu trong file database, nên connection mở lại dùng `DELETE` mặc định và xoá journal. Theo source, connection ở `TRUNCATE` hay `PERSIST` sẽ cắt journal hay ghi 0 lên header thay vì xoá ([`pager.c` dòng 2086-2105](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2086-L2105)). Lab không chạy hai nhánh này. Số lần sync cũng theo connection đang khôi phục. Phần cuối Output dùng một bản build có `synchronous=OFF` làm mặc định: không còn lời gọi sync nào, nhưng journal vẫn bị xoá và file database vẫn giống từng byte bản trước transaction. Cả hai lần sync chỉ kiểm `noSync` của connection này ([`pager.c` dòng 4096](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4096), [dòng 6451](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6451)).

Trace ở cuối mục 2.3 là cùng việc rollback, nhưng connection mở lại là CLI `sqlite3`. Dòng 1-11 của trace đó thuộc một connection chỉ đọc. CLI mở nó trước để đoán file là database hay script SQL ([`shell.c.in` dòng 4313-4323](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4313-L4323)). Connection này đọc byte 0 của journal, gặp hot journal, rồi dừng như ca 7 của mục 4.1. Dòng 14-50 là connection chính, đi đúng các bước trên. Trace đó không có `ftruncate`, vì file database đã đúng 2 page. `pager_truncate()` chỉ đổi file khi kích thước khác ([`pager.c` dòng 2732-2736](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2732-L2736)).

Chương trình dưới đây kiểm rollback trên một transaction lớn hơn. Database có 10000 row, 531 page. Writer với `cache_size=10` đổi dấu cột `x` của mọi row và thêm 2000 row, không `COMMIT`. Nó bị giết khi file đã lên 630 page. Một bộ đọc journal viết bằng Python đi qua các header như `readJournalHdr()`, rồi so file sau crash với bản trước transaction từng page một.

<details>
<summary>Code</summary>

```bash
# Shows that kill -9 in the middle of a write transaction that already
# wrote pages into the database file, and grew it, is undone byte for byte
# by the next opener. SQLite 3.53.4, journal_mode=DELETE, synchronous=FULL.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash hot-kill9.sh
set -u
export LC_ALL=C

# hj: one SQLite connection in one process. "rw" and "ro" open the database
# read-write or read-only and run each SQL argument, printing its rows as
# "sN: ..." and sqlite3_log() messages as "log sN (code): ...". "hold" also
# prints the pager state and "ready", then waits for a line on stdin before
# it closes the connection.
cat > hj.c <<'EOF'
#define HAVE_FDATASYNC 1     /* as in the configure build of the CLI */
#include "sqlite3.c"
#include <unistd.h>
static char cwd[4096];
static int nStmt;
static void say(const char *s){  /* print s without the cwd prefix, newlines
                                    and trailing blanks */
  char o[1200]; size_t n = strlen(cwd), k = 0;
  while( *s && k < sizeof o - 4 ){
    if( n && strncmp(s, cwd, n)==0 && s[n]=='/' ){ s += n+1; continue; }
    if( *s=='\n' ){ memcpy(o+k, " / ", 3); k += 3; s++; continue; }
    o[k++] = *s++;
  }
  while( k && o[k-1]==' ' ) k--;
  o[k] = 0; puts(o);
}
static void logcb(void *u, int code, const char *msg){
  char b[600]; (void)u;
  snprintf(b, sizeof b, "  log s%d (%d): %s", nStmt, code, msg); say(b);
}
static int row(void *u, int n, char **v, char **c){
  char b[600]; int i, k = 0; (void)u; (void)c;
  k += snprintf(b+k, sizeof b-k, "  s%d: ", nStmt);
  for(i=0; i<n; i++) k += snprintf(b+k, sizeof b-k, "%s%s", i?"|":"", v[i]?v[i]:"NULL");
  say(b); return 0;
}
static const char *stName[] = {"OPEN","READER","WRITER_LOCKED","WRITER_CACHEMOD",
  "WRITER_DBMOD","WRITER_FINISHED","ERROR"};
static const char *lkName[] = {"NO_LOCK","SHARED","RESERVED","PENDING","EXCLUSIVE"};
int main(int argc, char **argv){
  sqlite3 *db; int rc, i; char *err; char b[600];
  int ro = strcmp(argv[1], "ro")==0, hold = strcmp(argv[1], "hold")==0;
  setvbuf(stdout, 0, _IONBF, 0);
  if( !getcwd(cwd, sizeof cwd) ) cwd[0] = 0;
  sqlite3_config(SQLITE_CONFIG_LOG, logcb, (void*)0);
  sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, 7, (sqlite3*)0);
  rc = sqlite3_open_v2(argv[2], &db,
         ro ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
  if( rc ){ printf("  open: %d\n", rc); return 1; }
  sqlite3_extended_result_codes(db, 1);
  for(i=3; i<argc; i++){
    nStmt = i-2; err = 0;
    rc = sqlite3_exec(db, argv[i], row, 0, &err);
    if( rc ){
      snprintf(b, sizeof b, "  s%d: error %d: %s", nStmt, sqlite3_extended_errcode(db), err);
      say(b); sqlite3_free(err);
    }
  }
  if( hold ){
    Pager *p = sqlite3BtreePager(db->aDb[0].pBt);
    printf("  pager: eState=%d (%s) eLock=%d (%s) dbOrigSize=%u dbSize=%u "
           "dbFileSize=%u journalHdr=%lld journalOff=%lld\n",
           p->eState, stName[p->eState], p->eLock, lkName[p->eLock],
           p->dbOrigSize, p->dbSize, p->dbFileSize,
           (long long)p->journalHdr, (long long)p->journalOff);
    printf("ready\n");
    if( fgets(b, sizeof b, stdin)==0 ) b[0] = 0;
  }
  sqlite3_close_v2(db);
  if( hold ) printf("closed\n");
  return 0;
}
EOF

# jhdr.py JOURNAL DB BEFORE: walk the journal headers as readJournalHdr()
# does for a hot journal (src/pager.c 1603-1626): a header starts at a
# multiple of the sector size, must fit in the file and start with the
# magic; nRec records of 4+4096+4 bytes follow it. Then compare the pages
# of the crashed DB with BEFORE.
cat > jhdr.py <<'EOF'
import struct, sys
j = open(sys.argv[1], 'rb').read()
db, before = open(sys.argv[2], 'rb').read(), open(sys.argv[3], 'rb').read()
MAGIC = bytes.fromhex('d9d505f920a163d7')
off, segs, synced, sector, page = 0, 0, [], 512, 4096
while True:
    off = (off + sector - 1) // sector * sector
    if off + sector > len(j) or j[off:off+8] != MAGIC:
        break
    nrec, nonce, dbsize = struct.unpack('>III', j[off+8:off+20])
    if segs == 0:
        sector, page = struct.unpack('>II', j[off+20:off+28])
        orig = dbsize
        print('  first header: nRec=%d dbSize=%d pages sector=%d page=%d' % (nrec, dbsize, sector, page))
    segs += 1
    for r in range(nrec):
        synced.append(struct.unpack('>I', j[off+sector+r*(page+8):][:4])[0])
    off += sector + nrec * (page + 8)
tail = [struct.unpack('>I', j[p:p+4])[0] for p in range(off + sector, len(j) - page - 7, page + 8)]
print('  valid headers: %d, records to play back: %d, next header slot @%d: %s'
      % (segs, len(synced), off, j[off:off+8].hex()))
print('  records after that slot (not synced, not played back): %d, pgno %s' % (len(tail), tail))
diff = [p for p in range(1, orig + 1) if db[(p-1)*page:p*page] != before[(p-1)*page:p*page]]
print('  pages 1..%d of the crashed file that differ from before: %d, all among the %d records: %s'
      % (orig, len(diff), len(synced), 'yes' if set(diff) <= set(synced) else 'no'))
print('  original pages with no synced record: %s' % sorted(set(range(1, orig + 1)) - set(synced)))
EOF

gcc -O2 -Wall hj.c -lm -o hj || exit 1
HJ=$PWD/hj

st() { if [ -e "$1" ]; then stat -c %s "$1"; else echo absent; fi; }
same() { [ "$(sha256sum < "$1")" = "$(sha256sum < "$2")" ] && echo yes || echo no; }
Q1="SELECT (SELECT x FROM t WHERE id=1), sum(x), count(*) FROM t"
Q2="PRAGMA integrity_check(100000)"
STRACE="strace -y -x -e signal=none -o tr.txt -e trace=newfstatat,openat,pread64,pwrite64,fdatasync,fsync,ftruncate,unlink,fcntl"

# start_hold DIR SQL: start "hj hold" in DIR on two FIFOs, wait for "ready"
start_hold() {
  ( cd "$1" && mkfifo h.in h.out )
  ( cd "$1" && exec "$HJ" hold t.db "$2" < h.in > h.out ) &
  hpid=$!
  exec 7>"$1/h.in" 8<"$1/h.out"
  while IFS= read -r line <&8; do echo "$line"; [ "$line" = ready ] && break; done
}
# end_hold close|kill: let the holder close its connection, or SIGKILL it
end_hold() {
  if [ "$1" = kill ]; then kill -9 $hpid; else echo end >&7; fi
  while IFS= read -r line <&8; do echo "$line"; done
  wait $hpid 2>/dev/null; echo "  holder exit status $?"
  exec 7>&- 8<&-
}
Q1="SELECT sum(x), count(*), total(length(pad)) FROM t"

echo "== setup: 10000 rows"
./hj rw t.db "PRAGMA journal_mode=DELETE" \
  "CREATE TABLE t(id INTEGER PRIMARY KEY, x INTEGER, pad TEXT)" \
  "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<10000)
   INSERT INTO t SELECT i, i, printf('%0200d', i) FROM c" \
  "PRAGMA synchronous" "PRAGMA page_size" "PRAGMA page_count" "$Q1"
cp t.db before.db
echo "  before: $(st t.db) B ($(( $(st t.db) / 4096 )) pages), sha256 $(sha256sum < t.db | cut -c1-16)"

echo "== writer: cache_size=10, UPDATE every row, INSERT 2000 rows, no COMMIT"
start_hold . "PRAGMA cache_size=10; BEGIN; UPDATE t SET x = -x;
  INSERT INTO t SELECT id+10000, x, pad FROM t WHERE id<=2000;"
echo "  mid-transaction: db $(st t.db) B ($(( $(st t.db) / 4096 )) pages), sha256 $(sha256sum < t.db | cut -c1-16)"
echo "  mid-transaction: size == before: $( [ $(st t.db) = $(st before.db) ] && echo yes || echo no), sha256 == before: $(same t.db before.db), journal $(st t.db-journal) B"
end_hold kill
echo "  after kill -9: db $(st t.db) B, journal $(st t.db-journal) B"
python3 jhdr.py t.db-journal t.db before.db
cp t.db crashed.db

echo "== fresh process opens the database"
$STRACE ./hj rw t.db "$Q1" "PRAGMA integrity_check" | tee out.txt
echo "  ftruncate calls: $(grep '^ftruncate(3' tr.txt | sed -E 's/^ftruncate\(3<[^>]*>, ([0-9]+)\).*/\1/')"
echo "  pwrite calls to t.db: $(grep -c '^pwrite64(3' tr.txt)"
echo "  journal after: $(st t.db-journal)"
echo "  size: $(st t.db) B, == before: $( [ $(st t.db) = $(st before.db) ] && echo yes || echo no)"
echo "  sha256: $(sha256sum < t.db | cut -c1-16), == before: $(same t.db before.db)"
echo "  content of before.db: $(./hj ro before.db "$Q1" | sed 's/^  s1: //'), == reopened t.db: $( [ "$(./hj ro before.db "$Q1")" = "$(grep '^  s1' out.txt)" ] && echo yes || echo no)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash hot-kill9.sh
# -> == setup: 10000 rows
# ->   s1: delete
# ->   s4: 2
# ->   s5: 4096
# ->   s6: 531
# ->   s7: 50005000|10000|2000000.0
# ->   before: 2174976 B (531 pages), sha256 192f3cd98c2e0152
# -> == writer: cache_size=10, UPDATE every row, INSERT 2000 rows, no COMMIT
# ->   pager: eState=4 (WRITER_DBMOD) eLock=4 (EXCLUSIVE) dbOrigSize=531 dbSize=636 dbFileSize=630 journalHdr=2248704 journalOff=2257424
# -> ready
# ->   mid-transaction: db 2580480 B (630 pages), sha256 11f76ec8a9752cb4
# ->   mid-transaction: size == before: no, sha256 == before: no, journal 2257424 B
# ->   holder exit status 137
# ->   after kill -9: db 2580480 B, journal 2257424 B
# ->   first header: nRec=6 dbSize=531 pages sector=512 page=4096
# ->   valid headers: 88, records to play back: 527, next header slot @2248704: 0000000000000000
# ->   records after that slot (not synced, not played back): 2, pgno [517, 1]
# ->   pages 1..531 of the crashed file that differ from before: 527, all among the 527 records: yes
# ->   original pages with no synced record: [1, 2, 516, 517]
# -> == fresh process opens the database
# ->   log s1 (539): recovered 527 pages from t.db-journal
# ->   s1: 50005000|10000|2000000.0
# ->   s2: ok
# ->   ftruncate calls: 2174976
# ->   pwrite calls to t.db: 527
# ->   journal after: absent
# ->   size: 2174976 B, == before: yes
# ->   sha256: 192f3cd98c2e0152, == before: yes
# ->   content of before.db: 50005000|10000|2000000.0, == reopened t.db: yes
```

</details>

Mọi page được giải thích:

- **527 page có record đã sync.** Bộ đọc journal thấy 88 header hợp lệ và 527 record. Có đúng 527 page trong số page 1 tới 531 của file sau crash khác bản gốc, và cả 527 page đều có record. Mỗi page writer đã ghi vào file đều có bản gốc đã sync trong journal, vì pager sync journal trước khi ghi file database (mục 2.2).
- **4 page không có record đã sync.** Page 1 và 517 có record nằm sau header cuối, header có magic bằng 0, nên không được chép lại. Nội dung mới của hai page này chỉ nằm trong cache của writer, chưa từng tới file. Page 2 và 516 không bị transaction sửa.
- **Kết quả.** Lần mở sau ghi đúng 527 page, cắt file về $531 \cdot 4096 = 2174976$ byte, và xoá journal. Kích thước, SHA-256 và nội dung đều bằng bản trước transaction.

### 4.3. Kiểm tra khi playback

Playback tin journal cho tới record hỏng đầu tiên, rồi dừng. Việc dừng đó được coi là thành công: file database được sync và journal vẫn bị kết thúc. Comment của `pager_playback()` nói rõ điều này: *"all pages up to the first corrupted page are rolled back (or no pages if the journal header is corrupted). The journal file is then deleted and SQLITE_OK returned, just as if no corruption had been encountered"* ([`pager.c` dòng 2848-2852](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2848-L2852)). Bảng dưới là mọi bước kiểm, theo thứ tự chúng chạy:

<div align="center">

| Bước kiểm | Không thoả thì | Source |
|:---|:---|:---|
| Header nằm trọn trong file | Dừng | [`pager.c` dòng 1607-1610](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1607-L1610) |
| 8 byte magic đúng | Dừng | [`pager.c` dòng 1618-1626](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1618-L1626) |
| Page size và sector size là lũy thừa của 2 trong khoảng cho phép, chỉ ở header đầu | Dừng | [`pager.c` dòng 1663-1672](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1663-L1672) |
| `nRec` bằng `0xffffffff` | Tính số record từ kích thước file | [`pager.c` dòng 2924-2927](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2924-L2927) |
| Header đầu tiên | Cắt file database về số page ban đầu | [`pager.c` dòng 2951-2960](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2951-L2960) |
| Đọc đủ 4 + 4096 byte của record | Dừng | [`pager.c` dòng 2977-2984](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2977-L2984) |
| Số page khác 0 và khác page chứa lock byte | Dừng | [`pager.c` dòng 2348-2351](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2348-L2351) |
| Số page không vượt số page ban đầu | Bỏ qua record này, đi tiếp | [`pager.c` dòng 2352-2354](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2352-L2354) |
| Checksum khớp | Dừng | [`pager.c` dòng 2355-2361](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2355-L2361) |

</div>

Bước kiểm page size còn hai nhánh không dừng. Page size bằng 0 được thay bằng page size hiện tại của pager, vì SQLite trước 3.5.8 ghi 0 vào trường này ([`pager.c` dòng 1650-1656](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1650-L1656)). Page size hợp lệ mà khác page size của database thì pager đổi sang page size của journal trước khi playback ([`pager.c` dòng 1679](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1679)). Record khi đó được đọc và ghi theo page size của journal. Lab không chạy hai nhánh này.

"Dừng" ở header nghĩa là không đọc header nào nữa. "Dừng" ở record thì đặt offset đọc về cuối file, nên các header sau cũng bị bỏ ([`pager.c` dòng 2974-2976](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2974-L2976)). Page chứa lock byte là page bao offset 1 GiB, nơi unix VFS đặt các byte lock (mục 2.2). Với page 4096 byte, đó là page $2^{30} / 4096 + 1 = 262145$ ([`pager.c` dòng 3858](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3858)). SQLite không bao giờ đọc hay ghi page này ([đặc tả, mục 1.4](https://www.sqlite.org/fileformat2.html#the_lock_byte_page)), nên journal hợp lệ không có record nào của nó.

Chương trình dưới đây tạo database A có 12 page: page 1 là schema, page 2 là page gốc của bảng, page 3 tới 12 là 10 page lá. Mỗi page lá chứa một row 3000 chữ cái giống nhau, từ `A` tới `J`. Transaction đổi row 2, 4, 6, 8 sang chữ thường và thêm hai row `K`, `L` ở page 13, 14. Writer bị giết khi đi vào `unlink()` của journal, như mục 2.3. Kết quả là database B đã commit trên file và một hot journal 6 record. Bộ decode tính lại checksum của từng record. Rồi mỗi biến thể sửa đúng một trường hay một byte của journal, và mở database bằng một process `sqlite3` mới dưới `strace`.

<details>
<summary>Code</summary>

```bash
# Hot-journal playback checks in SQLite 3.53.4 (journal_mode=DELETE, synchronous=FULL).
# A writer is killed (strace SIGKILL injection) on entry to the unlink() of the
# rollback journal, so the database holds the new pages and the journal is hot.
# Each variant changes one field or byte of that journal, opens the database in a
# fresh sqlite3 process (strace records the recovery's file syscalls) and compares
# every page with the pre-transaction copy A and the as-killed copy B.
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory:
#   bash play-checks.sh
set -e
export LC_ALL=C
mkdir setup && cd setup

# Database A: page 1 schema, page 2 root of t, one 3000-byte row per leaf page.
# Row i is the letter char(64+i) repeated 3000 times.
sqlite3 t.db "PRAGMA page_size=4096; PRAGMA journal_mode=DELETE;
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<10)
INSERT INTO t SELECT i, replace(printf('%3000s',''),' ',char(64+i)) FROM c;" >/dev/null
cp t.db A.db

# The transaction: 4 rows rewritten in place (lower case), 2 rows appended.
cat > tx.sql <<'EOF'
.testctrl prng_seed 7
.print PRAGMA journal_mode=DELETE returns:
PRAGMA journal_mode=DELETE;
PRAGMA synchronous=FULL;
SELECT 'journal_mode=' || journal_mode FROM pragma_journal_mode;
SELECT 'synchronous=' || synchronous || ' (2 = FULL)' FROM pragma_synchronous;
BEGIN;
UPDATE t SET v=lower(v) WHERE id IN (2,4,6,8);
INSERT INTO t SELECT i, replace(printf('%3000s',''),' ',char(64+i)) FROM (SELECT 11 AS i UNION ALL SELECT 12);
COMMIT;
EOF

# Uninjected run on a copy: count unlink() calls of the transaction.
mkdir count && cp A.db count/t.db
(cd count && strace -f -o ../count.txt -e trace=unlink sqlite3 t.db < ../tx.sql >/dev/null)
echo "uninjected run: unlink calls = $(grep -c 'unlink(' count.txt)," \
     "target = $(grep -o 'unlink("[^"]*")' count.txt | sed 's#.*/##; s#")##')"

# Injected run: SIGKILL on entry to the 1st unlink(). The subshell reports the
# exit status (128 + 9 = SIGKILL); its stderr hides the shell's job message.
( strace -f -y -o kill.txt -e trace=pwrite64,fdatasync,unlink \
    -e inject=unlink:signal=KILL:when=1 sqlite3 t.db < tx.sql ||
  echo "writer exit status: $?" ) 2>/dev/null
sed "s#$PWD/##g; s/^[0-9]* //" kill.txt | tail -3 | cut -c1-60 | sed 's/^/writer trace: /'
cp t.db B.db; cp t.db-journal B.db-journal
sqlite3 A.db "SELECT 'A: page_count=' || page_count FROM pragma_page_count;"
echo "B: db size=$(stat -c %s B.db) bytes, journal size=$(stat -c %s B.db-journal) bytes"
cd ..

python3 - <<'PY'
import os, struct, subprocess, re

SEED = os.path.abspath('setup')
A = open(f'{SEED}/A.db', 'rb').read()
B = open(f'{SEED}/B.db', 'rb').read()
J = open(f'{SEED}/B.db-journal', 'rb').read()
PS = 4096
NA = len(A) // PS
NB = len(B) // PS
HDR = 512                      # journal header size = sectorSize field
REC = PS + 8                   # 4-byte pgno + page image + 4-byte checksum

def page(buf, n):
    return buf[(n - 1) * PS:n * PS]

def role(buf, n):
    p = page(buf, n)
    if n == 1:
        return 'schema'
    if p[0] == 0x05:
        return 'root'
    return 'leaf ' + chr(p[PS - 1])

def cksum(nonce, data):
    # pager_cksum(): nonce + data[i] for i = PS-200, PS-400, ... while i > 0
    s, i = nonce, PS - 200
    while i > 0:
        s += data[i]
        i -= 200
    return s & 0xffffffff

# Journal decoder: header fields, then every record.
magic, nrec, nonce, dbsz, sector, psize = struct.unpack('>8sIIIII', J[:28])
print(f'journal header: magic={magic.hex()} nRec={nrec} nonce={nonce:08x} '
      f'dbOrigSize={dbsz} sectorSize={sector} pageSize={psize}; '
      f'bytes 28..511 zero: {J[28:HDR] == bytes(HDR - 28)}')
recs = []
off = HDR
while off + REC <= len(J):
    pgno = struct.unpack('>I', J[off:off + 4])[0]
    data = J[off + 4:off + 4 + PS]
    ck = struct.unpack('>I', J[off + 4 + PS:off + REC])[0]
    ok = 'ok' if ck == cksum(nonce, data) else 'BAD'
    same = 'yes' if data == page(A, pgno) else 'no'
    recs.append((off, pgno))
    print(f'record {len(recs)}: offset={off:5d} pgno={pgno:2d} ({role(A, pgno)}) '
          f'cksum={ck:08x} = nonce + {(ck - nonce) & 0xffffffff}, '
          f'recomputed {ok}, image==A: {same}')
    off += REC
print(f'records from file size: ({len(J)}-{HDR})/{REC} = {(len(J) - HDR) // REC}, '
      f'remainder {(len(J) - HDR) % REC}')
print('page roles in A: ' + ', '.join(f'{n}={role(A, n)}' for n in range(1, NA + 1)))
print(f'B: {NB} pages; pages that differ A vs B: '
      + ' '.join(str(n) for n in range(1, NA + 1) if page(A, n) != page(B, n))
      + '; appended: ' + ', '.join(f'{n}={role(B, n)}' for n in range(NA + 1, NB + 1)))
print(f'page 1 header database size (offset 28): A={struct.unpack(">I", A[28:32])[0]} '
      f'B={struct.unpack(">I", B[28:32])[0]}')

K = 4                          # record k in the middle (1-based)
RK, PK = recs[K - 1]
print(f'k={K}: record offset {RK}, page {PK} ({role(A, PK)}); checksum samples page '
      f'offsets {PS % 200}, {PS % 200 + 200}, ..., {PS - 200}')

def put32(buf, off, v):
    buf[off:off + 4] = struct.pack('>I', v & 0xffffffff)

def v_none(j): pass
def v_cksum(j): put32(j, RK + 4 + PS, struct.unpack('>I', j[RK + 4 + PS:RK + REC])[0] + 1)
def v_byte(o):
    def f(j): j[RK + 4 + o] = ord('#')
    return f
def v_field(o, v):
    def f(j): put32(j, o, v)
    return f
def v_magic1(j): j[1] ^= 0x01
def v_magic0(j): j[0] = 0
def v_trunc(j): del j[RK + 4 + PS // 2:]
def v_pgno(n):
    def f(j): put32(j, RK, n)
    return f

LCK = 0x40000000 // PS + 1     # PAGER_SJ_PGNO: page holding PENDING_BYTE 0x40000000
variants = [
    ('1',   'unchanged',                   v_none),
    ('2',   f'cksum of rec {K} +1',        v_cksum),
    ('3',   f'rec {K} byte 3896 -> #',     v_byte(3896)),
    ('4a',  f'rec {K} byte 100 -> #',      v_byte(100)),
    ('4b',  f'rec {K} byte 2000 -> #',     v_byte(2000)),
    ('5a',  'nRec = 2',                    v_field(8, 2)),
    ('5b',  'nRec = 0',                    v_field(8, 0)),
    ('6',   'nRec = 0xffffffff',           v_field(8, 0xffffffff)),
    ('7a',  'pageSize = 1000',             v_field(24, 1000)),
    ('7b',  'sectorSize = 1000',           v_field(20, 1000)),
    ('8a',  'magic byte 1 ^= 0x01',        v_magic1),
    ('8b',  'magic byte 0 = 0x00',         v_magic0),
    ('9',   f'cut in middle of rec {K}',   v_trunc),
    ('10a', f'pgno of rec {K} = 0',        v_pgno(0)),
    ('10b', f'pgno of rec {K} = {NA + 1}', v_pgno(NA + 1)),
    ('10c', f'pgno of rec {K} = {LCK}',    v_pgno(LCK)),
    ('11',  'nonce +1',                    v_field(12, nonce + 1)),
    ('12',  f'dbOrigSize = {NB}',          v_field(16, NB)),
]

def cli(db, q, stdin=None):
    args = ['sqlite3', db] + ([q] if q else [])
    r = subprocess.run(args, input=stdin, capture_output=True, text=True)
    return (r.stdout + r.stderr).strip().splitlines()

ROWQ = ("SELECT id, CASE WHEN v = replace(printf('%3000s',''),' ',substr(v,1,1)) "
        "THEN substr(v,1,1) ELSE '?' END FROM t ORDER BY id")
def rows_of(db):
    out = cli(db, ROWQ)
    if any('|' not in l for l in out):
        return None
    m = dict(l.split('|') for l in out)
    return ''.join(m.get(str(i), '.') for i in range(1, NB + 1))

def opener(d):
    # Fresh process; its first read of the schema finds the hot journal.
    r = subprocess.run(['strace', '-f', '-y', '-o', f'{d}/tr.txt', '-e',
                        'trace=openat,pread64,pwrite64,ftruncate,fdatasync,unlink',
                        'sqlite3', 't.db', 'SELECT count(*) FROM sqlite_schema;'],
                       cwd=d, capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip().splitlines()
    tr = [re.sub(r'^\d+ ', '', l.replace(d + '/', '').replace(d, '.'))
          for l in open(f'{d}/tr.txt').read().splitlines()]
    return out, [l for l in tr if 't.db' in l]

# B is read through a copy without its journal; opening B.db next to
# B.db-journal would roll it back.
os.mkdir('bonly')
open('bonly/t.db', 'wb').write(B)
rowsA = rows_of(f'{SEED}/A.db')
rowsB = rows_of('bonly/t.db')
print(f'rows of A: {rowsA}   rows of B: {rowsB}')
print('pages: page 1..%d after open; A = equals A, B = equals B, = page the '
      'transaction did not change, x = neither' % NA)
print('size: file pages after open; trunc: ftruncate target (pages); wr: pages written')
print('short: short journal read; last: last journal read (len@offset); '
      'jrnl: journal after open (del = unlinked)')
print(f'{"var":4} {"change":22} {"pages":12} {"size":>4} {"trunc":>5} {"wr":>2} '
      f'{"short":5} {"last":10} {"jrnl":4} {"open":7} {"integrity":9} {"rows":14} state')
details = []
trace1 = None
for vid, what, fn in variants:
    d = os.path.abspath(f'v{vid}')
    os.mkdir(d)
    open(f'{d}/t.db', 'wb').write(B)
    j = bytearray(J)
    fn(j)
    open(f'{d}/t.db-journal', 'wb').write(j)
    out, tr = opener(d)
    if vid == '1':
        trace1 = tr
    wr = sum(1 for l in tr if l.startswith('pwrite64(') and '<t.db>' in l)
    tr_t = [int(m.group(1)) // PS for l in tr
            for m in [re.search(r'ftruncate\(\d+<t.db>, (\d+)\)', l)] if m]
    unl = any(l.startswith('unlink("t.db-journal")') for l in tr)
    short = None
    last = '-'
    for l in tr:
        m = re.search(r'pread64\(\d+<t.db-journal>, .*, (\d+), (\d+)\) = (\d+)', l)
        if m:
            last = f'{m.group(1)}@{m.group(2)}'
        if m and int(m.group(3)) < int(m.group(1)) and short is None:
            short = f'pread64 at {m.group(2)} returned {m.group(3)} of {m.group(1)} bytes'
    db = open(f'{d}/t.db', 'rb').read()
    st = ''
    for n in range(1, NA + 1):
        pa, pb, pd = page(A, n), page(B, n), page(db, n)
        if pa == pb:
            st += '=' if pd == pa else 'x'
        else:
            st += 'A' if pd == pa else ('B' if pd == pb else 'x')
    jr = 'kept' if os.path.exists(f'{d}/t.db-journal') else ('del' if unl else 'gone')
    op = 'ok' if out == ['1'] else ('CORRUPT' if 'malformed' in out[-1] else out[-1][:7])
    ic = cli(f'{d}/t.db', 'PRAGMA integrity_check;')
    if ic == ['ok']:
        ics = 'ok'
    elif 'malformed' in ic[-1]:
        ics = 'CORRUPT'
    else:
        ics = f'{len(ic)} errors'
    rows = rows_of(f'{d}/t.db')
    if rows is None:
        state = 'unreadable'
    elif rows == rowsA and ics == 'ok':
        state = 'A' if len(db) == len(A) else f'A rows, {len(db) // PS} pages'
    elif rows == rowsB and ics == 'ok':
        state = 'B (txn kept)'
    else:
        state = 'mixed'
    print(f'{vid:4} {what:22} {st:12} {len(db) // PS:4d} '
          f'{(str(tr_t[0]) if tr_t else "-"):>5} {wr:2d} {("yes" if short else "no"):5} '
          f'{last:10} {jr:4} {op:7} {ics:9} {(rows or "-"):14} {state}')
    if vid == '2':
        details.append(f'{vid}: sqlite3 prints: {out[-1]}')
    if short:
        details.append(f'{vid}: {short}')
    if ics == 'CORRUPT' and vid in ('2', '5b'):
        # writable_schema lets lockBtree() use the file size instead of failing;
        # the CLI turns DEFENSIVE on, which disables writable_schema.
        w = cli(f'{d}/t.db', None, '.dbconfig defensive off\n'
                'PRAGMA writable_schema=ON;\nPRAGMA integrity_check;\n')
        w = [l for l in w if not l.strip().startswith('defensive')]
        details.append(f'{vid}: writable_schema=ON integrity_check: {len(w)} lines')
        for l in w[:4]:
            details.append(f'{vid}:   {l[:72]}')
    if vid.startswith('4'):
        o = int(what.split()[3])
        details.append(f'{vid}: db page {PK} byte {o} = {db[(PK - 1) * PS + o]:#04x}, '
                       f'A has {A[(PK - 1) * PS + o]:#04x}; {o} % 200 = {o % 200} '
                       f'(sampled only if {PS % 200})')
    if jr == 'kept':
        details.append(f'{vid}: journal after open == journal written before open: '
                       f'{open(f"{d}/t.db-journal", "rb").read() == bytes(j)}')
    if vid == '12':
        details.append(f'{vid}: page 1 header database size after open = '
                       f'{struct.unpack(">I", db[28:32])[0]}, file = {len(db) // PS} pages')
for l in details:
    print(l)

# Syscalls of variant 1 on t.db and t.db-journal, with the journal field each
# read covers (offsets from the decoder above).
def field(off, n):
    if off == 0 and n == 1:
        return 'first byte (hot test)'
    if off == len(J) - 16:
        return 'super-journal name length'
    hdr = {0: 'magic', 8: 'nRec', 12: 'nonce', 16: 'dbOrigSize', 20: 'sectorSize',
           24: 'pageSize'}
    if off in hdr:
        return 'header ' + hdr[off]
    r, o = divmod(off - HDR, REC)
    return f'record {r + 1} ' + {0: 'pgno', 4: 'page image', PS + 4: 'checksum'}[o]

STR = r'"((?:[^"\\]|\\.)*)"(?:\.\.\.)?'
print('variant 1 opener syscalls on t.db and t.db-journal:')
skip = 0
for l in trace1:
    l = re.sub(r'AT_FDCWD<[^>]*>, ', '', l)
    m = re.match(r'pread64\((\d+<[^>]*>), ' + STR + r', (\d+), (\d+)\) = (\d+)', l)
    if m and m.group(1).endswith('<t.db>'):
        skip += 1              # page reads of the database itself
        continue
    if m:
        n, off = int(m.group(3)), int(m.group(4))
        l = f'pread64({m.group(1)}, len={n}, off={off}) = {m.group(5)}'
        if n <= 8:
            raw = m.group(2).encode('latin-1').decode('unicode_escape').encode('latin-1')
            l += ' ' + raw.hex()
        l = f'{l:58} {field(off, n)}'
    m = re.match(r'pwrite64\((\d+<[^>]*>), ' + STR + r', (\d+), (\d+)\) = (\d+)', l)
    if m:
        l = (f'pwrite64({m.group(1)}, len={m.group(3)}, off={m.group(4)}) = {m.group(5)}')
        l = f'{l:58} page {int(m.group(4)) // PS + 1}'
    print('  ' + l)
print(f'  ({skip} pread64 calls on t.db omitted)')
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash play-checks.sh
# -> uninjected run: unlink calls = 1, target = t.db-journal
# -> PRAGMA journal_mode=DELETE returns:
# -> delete
# -> journal_mode=delete
# -> synchronous=2 (2 = FULL)
# -> writer exit status: 137
# -> writer trace: fdatasync(3<t.db>) = 0
# -> writer trace: unlink("t.db-journal") = ?
# -> writer trace: +++ killed by SIGKILL +++
# -> A: page_count=12
# -> B: db size=57344 bytes, journal size=25136 bytes
# -> journal header: magic=d9d505f920a163d7 nRec=6 nonce=4a6faea3 dbOrigSize=12 sectorSize=512 pageSize=4096; bytes 28..511 zero: True
# -> record 1: offset=  512 pgno= 4 (leaf B) cksum=4a6fb281 = nonce + 990, recomputed ok, image==A: yes
# -> record 2: offset= 4616 pgno= 6 (leaf D) cksum=4a6fb29f = nonce + 1020, recomputed ok, image==A: yes
# -> record 3: offset= 8720 pgno= 8 (leaf F) cksum=4a6fb2bd = nonce + 1050, recomputed ok, image==A: yes
# -> record 4: offset=12824 pgno=10 (leaf H) cksum=4a6fb2db = nonce + 1080, recomputed ok, image==A: yes
# -> record 5: offset=16928 pgno= 2 (root) cksum=4a6fb272 = nonce + 975, recomputed ok, image==A: yes
# -> record 6: offset=21032 pgno= 1 (schema) cksum=4a6faea3 = nonce + 0, recomputed ok, image==A: yes
# -> records from file size: (25136-512)/4104 = 6, remainder 0
# -> page roles in A: 1=schema, 2=root, 3=leaf A, 4=leaf B, 5=leaf C, 6=leaf D, 7=leaf E, 8=leaf F, 9=leaf G, 10=leaf H, 11=leaf I, 12=leaf J
# -> B: 14 pages; pages that differ A vs B: 1 2 4 6 8 10; appended: 13=leaf K, 14=leaf L
# -> page 1 header database size (offset 28): A=12 B=14
# -> k=4: record offset 12824, page 10 (leaf H); checksum samples page offsets 96, 296, ..., 3896
# -> rows of A: ABCDEFGHIJ....   rows of B: AbCdEfGhIJKL..
# -> pages: page 1..12 after open; A = equals A, B = equals B, = page the transaction did not change, x = neither
# -> size: file pages after open; trunc: ftruncate target (pages); wr: pages written
# -> short: short journal read; last: last journal read (len@offset); jrnl: journal after open (del = unlinked)
# -> var  change                 pages        size trunc wr short last       jrnl open    integrity rows           state
# -> 1    unchanged              AA=A=A=A=A==   12    12  6 no    4@25132    del  ok      ok        ABCDEFGHIJ.... A
# -> 2    cksum of rec 4 +1      BB=A=A=A=B==   12    12  3 no    4@16924    del  CORRUPT CORRUPT   -              unreadable
# -> 3    rec 4 byte 3896 -> #   BB=A=A=A=B==   12    12  3 no    4@16924    del  CORRUPT CORRUPT   -              unreadable
# -> 4a   rec 4 byte 100 -> #    AA=A=A=A=x==   12    12  6 no    4@25132    del  ok      ok        ABCDEFGHIJ.... A
# -> 4b   rec 4 byte 2000 -> #   AA=A=A=A=x==   12    12  6 no    4@25132    del  ok      ok        ABCDEFG?IJ.... mixed
# -> 5a   nRec = 2               BB=A=A=B=B==   12    12  2 no    8@9216     del  CORRUPT CORRUPT   -              unreadable
# -> 5b   nRec = 0               BB=B=B=B=B==   12    12  0 no    8@512      del  CORRUPT CORRUPT   -              unreadable
# -> 6    nRec = 0xffffffff      AA=A=A=A=A==   12    12  6 no    4@25132    del  ok      ok        ABCDEFGHIJ.... A
# -> 7a   pageSize = 1000        BB=B=B=B=B==   14     -  0 no    4@24       del  ok      ok        AbCdEfGhIJKL.. B (txn kept)
# -> 7b   sectorSize = 1000      BB=B=B=B=B==   14     -  0 no    4@24       del  ok      ok        AbCdEfGhIJKL.. B (txn kept)
# -> 8a   magic byte 1 ^= 0x01   BB=B=B=B=B==   14     -  0 no    8@0        del  ok      ok        AbCdEfGhIJKL.. B (txn kept)
# -> 8b   magic byte 0 = 0x00    BB=B=B=B=B==   14     -  0 no    1@0        kept ok      ok        AbCdEfGhIJKL.. B (txn kept)
# -> 9    cut in middle of rec 4 BB=A=A=A=B==   12    12  3 yes   2048@14876 del  CORRUPT CORRUPT   -              unreadable
# -> 10a  pgno of rec 4 = 0      BB=A=A=A=B==   12    12  3 no    4096@12828 del  CORRUPT CORRUPT   -              unreadable
# -> 10b  pgno of rec 4 = 13     AA=A=A=A=B==   12    12  5 no    4@25132    del  ok      ok        ABCDEFGhIJ.... mixed
# -> 10c  pgno of rec 4 = 262145 BB=A=A=A=B==   12    12  3 no    4096@12828 del  CORRUPT CORRUPT   -              unreadable
# -> 11   nonce +1               BB=B=B=B=B==   12    12  0 no    4@4612     del  CORRUPT CORRUPT   -              unreadable
# -> 12   dbOrigSize = 14        AA=A=A=A=A==   14     -  6 no    4@25132    del  ok      ok        ABCDEFGHIJ.... A rows, 14 pages
# -> 2: sqlite3 prints: Parse error in 2nd command line argument: database disk image is malformed (11)
# -> 2: writable_schema=ON integrity_check: 4 lines
# -> 2:   *** in database main ***
# -> 2:   Tree 2 page 2 cell 0: invalid page number 14
# -> 2:   Tree 2 page 2 cell 10: invalid page number 13
# -> 2:   Error near line 3: database disk image is malformed
# -> 4a: db page 10 byte 100 = 0x23, A has 0x00; 100 % 200 = 100 (sampled only if 96)
# -> 4b: db page 10 byte 2000 = 0x23, A has 0x48; 2000 % 200 = 0 (sampled only if 96)
# -> 5b: writable_schema=ON integrity_check: 4 lines
# -> 5b:   *** in database main ***
# -> 5b:   Tree 2 page 2 cell 0: invalid page number 14
# -> 5b:   Tree 2 page 2 cell 10: invalid page number 13
# -> 5b:   Error near line 3: database disk image is malformed
# -> 8b: journal after open == journal written before open: True
# -> 9: pread64 at 12828 returned 2048 of 4096 bytes
# -> 12: page 1 header database size after open = 12, file = 14 pages
# -> variant 1 opener syscalls on t.db and t.db-journal:
# ->   openat("t.db", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 3<t.db>
# ->   openat("t.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 4<t.db-journal>
# ->   pread64(4<t.db-journal>, len=1, off=0) = 1 d9              first byte (hot test)
# ->   openat("t.db", O_RDONLY) = 3<t.db>
# ->   openat("t.db", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0644) = 3<t.db>
# ->   openat("t.db-journal", O_RDONLY|O_NOFOLLOW|O_CLOEXEC) = 4<t.db-journal>
# ->   pread64(4<t.db-journal>, len=1, off=0) = 1 d9              first byte (hot test)
# ->   openat("t.db-journal", O_RDWR|O_NOFOLLOW|O_CLOEXEC) = 4<t.db-journal>
# ->   fdatasync(4<t.db-journal>) = 0
# ->   pread64(4<t.db-journal>, len=4, off=25120) = 4 4b45592c    super-journal name length
# ->   pread64(4<t.db-journal>, len=8, off=0) = 8 d9d505f920a163d7 header magic
# ->   pread64(4<t.db-journal>, len=4, off=8) = 4 00000006        header nRec
# ->   pread64(4<t.db-journal>, len=4, off=12) = 4 4a6faea3       header nonce
# ->   pread64(4<t.db-journal>, len=4, off=16) = 4 0000000c       header dbOrigSize
# ->   pread64(4<t.db-journal>, len=4, off=20) = 4 00000200       header sectorSize
# ->   pread64(4<t.db-journal>, len=4, off=24) = 4 00001000       header pageSize
# ->   ftruncate(3<t.db>, 49152) = 0
# ->   pread64(4<t.db-journal>, len=4, off=512) = 4 00000004      record 1 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=516) = 4096         record 1 page image
# ->   pread64(4<t.db-journal>, len=4, off=4612) = 4 4a6fb281     record 1 checksum
# ->   pwrite64(3<t.db>, len=4096, off=12288) = 4096              page 4
# ->   pread64(4<t.db-journal>, len=4, off=4616) = 4 00000006     record 2 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=4620) = 4096        record 2 page image
# ->   pread64(4<t.db-journal>, len=4, off=8716) = 4 4a6fb29f     record 2 checksum
# ->   pwrite64(3<t.db>, len=4096, off=20480) = 4096              page 6
# ->   pread64(4<t.db-journal>, len=4, off=8720) = 4 00000008     record 3 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=8724) = 4096        record 3 page image
# ->   pread64(4<t.db-journal>, len=4, off=12820) = 4 4a6fb2bd    record 3 checksum
# ->   pwrite64(3<t.db>, len=4096, off=28672) = 4096              page 8
# ->   pread64(4<t.db-journal>, len=4, off=12824) = 4 0000000a    record 4 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=12828) = 4096       record 4 page image
# ->   pread64(4<t.db-journal>, len=4, off=16924) = 4 4a6fb2db    record 4 checksum
# ->   pwrite64(3<t.db>, len=4096, off=36864) = 4096              page 10
# ->   pread64(4<t.db-journal>, len=4, off=16928) = 4 00000002    record 5 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=16932) = 4096       record 5 page image
# ->   pread64(4<t.db-journal>, len=4, off=21028) = 4 4a6fb272    record 5 checksum
# ->   pwrite64(3<t.db>, len=4096, off=4096) = 4096               page 2
# ->   pread64(4<t.db-journal>, len=4, off=21032) = 4 00000001    record 6 pgno
# ->   pread64(4<t.db-journal>, len=4096, off=21036) = 4096       record 6 page image
# ->   pread64(4<t.db-journal>, len=4, off=25132) = 4 4a6faea3    record 6 checksum
# ->   pwrite64(3<t.db>, len=4096, off=0) = 4096                  page 1
# ->   fdatasync(3<t.db>) = 0
# ->   unlink("t.db-journal") = 0
# ->   (4 pread64 calls on t.db omitted)
```

</details>

Các cột của bảng biến thể:

<div align="center">

| Cột | Nghĩa |
|:---|:---|
| `pages` | Mỗi ký tự là một page từ 1 tới 12 sau khi mở: `A` bằng bản A, `B` bằng bản B, `=` là page transaction không sửa, `x` là khác cả hai |
| `size`, `trunc`, `wr` | Số page của file sau khi mở, kích thước `ftruncate` nhắm tới, số page được ghi lại |
| `short`, `last` | Có lần đọc journal nào bị thiếu không, và lần đọc journal cuối: độ dài @ offset |
| `jrnl` | Journal sau khi mở: `del` là đã xoá, `kept` là còn nguyên |
| `open`, `integrity` | Kết quả một câu `SELECT` trên `sqlite_schema`, và `integrity_check` ở một process khác |
| `rows`, `state` | Chữ cái của row 1 tới 14, `?` là row không còn đồng nhất, `.` là không có row. Cột cuối là kết luận theo row |

</div>

Biến thể 1 không sửa gì: playback chép lại 6 page, cắt file về 12 page, và database trở về A. Trace của nó ở cuối Output khớp từng bước với mục 4.2. Các biến thể còn lại chia thành sáu nhóm:

- **Dừng giữa chừng: database không mở được** (2, 3, 5a, 9, 10a, 10c, 11). Record trước chỗ hỏng được chép lại, từ chỗ hỏng trở đi thì không. Biến thể 2 sửa checksum của record 4. Biến thể 3 sửa byte 3896 của record 4, một byte được lấy mẫu vì $3896 \bmod 200 = 96$. Biến thể 9 cắt journal giữa record 4, biến thể 10a và 10c đổi số page của record 4 thành 0 và 262145. Biến thể 11 cộng 1 vào nonce, nên ngay record 1 đã sai checksum. Biến thể 5a đặt `nRec` bằng 2. Sau 2 record, header kế tiếp được tìm ở 9216, chỗ đó là nội dung page chứ không phải magic, nên playback dừng.
- **`nRec` bằng 0** (5b). Với hot journal, giá trị này nghĩa là không có record nào. Quy tắc tính số record từ kích thước file chỉ dành cho rollback của chính transaction đang chạy ([`pager.c` dòng 2943-2946](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2943-L2946)). Lệnh cắt file vẫn chạy, nên file còn 12 page mang nội dung của B.
- **`nRec` bằng `0xffffffff`** (6). Số record được tính lại từ kích thước journal, 25136 byte: $(25136 - 512) / 4104 = 6$. Kết quả giống biến thể 1. Lần đọc journal cuối là 4 byte ở offset 25132, checksum của record 6, và không có lần đọc nào ở offset 25136, cuối journal. Vậy playback không coi `0xffffffff` là 4294967295 record. Nếu coi như vậy, nó sẽ đọc record thứ 7 ở 25136 và gặp lần đọc thiếu, như biến thể 9.
- **Header sai trước khi cắt file** (7a, 7b, 8a). Page size 1000, sector size 1000 hay một bit của magic sai làm playback dừng ngay ở header đầu. Không page nào được chép lại, nhưng journal vẫn bị xoá. Transaction bị ngắt vì vậy thành transaction đã commit. Kết quả nhất quán ở đây chỉ vì B đã được ghi và sync đầy đủ.
- **Byte 0 bằng 0** (8b). Journal không hot (mục 4.1). Playback không chạy, và journal còn nguyên từng byte.
- **Hỏng mà không bị phát hiện** (4a, 4b, 10b, 12). Byte 100 và byte 2000 không được lấy mẫu, nên checksum vẫn khớp và byte sai đi thẳng vào database. Byte 100 rơi vào vùng trống của page lá nên không ảnh hưởng gì. Byte 2000 nằm giữa text của row 8, nên row 8 sai một chữ mà `integrity_check` vẫn trả `ok`. Biến thể 10b đổi số page của record 4 thành 13, lớn hơn số page ban đầu, nên record bị bỏ qua: row 8 giữ giá trị mới `h`, các row khác về A. Biến thể 12 đặt số page ban đầu bằng 14, nên file không bị cắt và hai page lá `K`, `L` ở lại cuối file mà không gì báo.

Nhóm đầu không mở được vì thứ tự record. Page 1 là record cuối, nên khi playback dừng sớm, page 1 vẫn là bản B với kích thước 14 page ở offset 28 của header. File thì đã bị cắt còn 12 page. Hai trường khác của header quyết định btree có tin kích thước ở offset 28 không: bộ đếm thay đổi ở offset 24, và trường version-valid-for ở offset 92. Trường này là giá trị của bộ đếm lúc phiên bản SQLite ở offset 96 được ghi. Khi kích thước ở offset 28 khác 0 và hai trường bằng nhau, btree tin kích thước đó. Nếu không, btree dùng kích thước file ([`btree.c` dòng 3298-3302](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3298-L3302), [đặc tả, mục 1.3.7](https://www.sqlite.org/fileformat2.html#in_header_database_size)). Khi commit, pager ghi cùng một giá trị vào cả hai trường ([`pager.c` dòng 3134-3142](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3134-L3142)), nên ở page 1 của B chúng bằng nhau, và btree tin kích thước 14 page. Kích thước đó lớn hơn file, nên btree trả `SQLITE_CORRUPT` ([`btree.c` dòng 3405-3408](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3405-L3408)). Mã lỗi in ra là 11, `database disk image is malformed`. Sau khi tắt defensive và bật `writable_schema`, btree dùng kích thước file ([`btree.c` dòng 3409-3411](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3409-L3411)). Khi đó `integrity_check` cho thấy lỗi kế tiếp: page gốc của B vẫn trỏ tới page 13 và 14, hai page đã bị cắt.

Playback dừng thay vì bỏ qua record hỏng vì thứ tự ghi của SQLite. Pager chỉ ghi đè một page database sau khi các record đã ghi tới lúc đó được sync (mục 2.2). Một record hỏng vì vậy chỉ có thể thuộc phần đuôi journal còn đang ghi lúc process hay nguồn điện tắt, và chưa page database nào của phần đuôi đó bị ghi đè. Từ record hỏng trở đi không còn gì để khôi phục. Comment ở nhánh đọc thiếu nói đúng ý này: *"the database should have never been written in the first place so it is OK to simply abandon the rollback"* ([`pager.c` dòng 2978-2982](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2978-L2982)). Bỏ qua record hỏng rồi đọc tiếp thì nguy hiểm: các record sau cũng không đáng tin, và một số page rác trông hợp lệ sẽ ghi rác đè lên một page tốt.

> Các biến thể của lab làm hỏng một journal đã sync, sau khi page mới đã nằm trong database. Thứ tự ghi của SQLite không tự tạo ra trạng thái này. Nó chỉ xảy ra khi đĩa hay một công cụ bên ngoài làm hỏng journal. Khi đó các bước kiểm không cứu được database: playback vẫn báo thành công, journal bị xoá, và không còn gì để thử lại.

## 5. Journal mode MEMORY và OFF

`MEMORY` giữ journal trong heap của process. `OFF` không giữ bản gốc của page nào. Trong cùng process, `ROLLBACK` ở `MEMORY` khôi phục đủ như ở `DELETE`. Ở `OFF`, kết quả của `ROLLBACK` tùy page nào đã bị spill, còn `ROLLBACK TO` không làm gì. Khi process chết giữa transaction, hai mode như nhau: page đã spill ở lại trong file, và không có journal nào để rollback. [Tài liệu pragma](https://www.sqlite.org/pragma.html#pragma_journal_mode) cảnh báo cả hai điều. Về `MEMORY`: *"If the application using SQLite crashes in the middle of a transaction when the MEMORY journaling mode is set, then the database file will very likely go corrupt"*. Về `OFF`: *"The ROLLBACK command no longer works; it behaves in an undefined way"*.

Hai mode rẽ khỏi đường thường ngay lúc mở journal ([`pager.c` dòng 5890-5899](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5890-L5899)). `OFF` bỏ qua cả khối mở journal. `MEMORY` mở journal bằng `sqlite3MemJournalOpen()` với ngưỡng spill âm, nghĩa là nội dung luôn nằm trong RAM ([`memjournal.c` dòng 344-347](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c#L344-L347), [dòng 391-393](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c#L391-L393)). Nội dung đó là một chuỗi chunk 1024 byte cấp bằng `sqlite3_malloc()` ([dòng 47](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c#L47), [dòng 230](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c#L230)), nên mất cùng process. Ở `OFF`, `pager_write()` không ghi page nào vào journal, vì nó chỉ ghi khi `pInJournal` khác 0 ([`pager.c` dòng 6135-6140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6135-L6140)).

### 5.1. ROLLBACK và ROLLBACK TO

`ROLLBACK` huỷ cả transaction. `ROLLBACK TO s` chỉ huỷ phần thay đổi từ lúc `SAVEPOINT s`, và transaction vẫn tiếp tục. Để làm việc này, pager nhớ offset của main journal lúc savepoint bắt đầu. Page đã nằm trong main journal từ trước savepoint thì được chép thêm vào sub-journal ở lần sửa đầu tiên sau savepoint. `ROLLBACK TO` chạy lại main journal từ offset đã nhớ, rồi tới sub-journal ([`pager.c` dòng 3422-3438](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L3422-L3438)).

Chương trình dưới đây tạo bảng `t` 100000 row, 464 page: page 1, một page nhánh gốc và 462 page lá. Trong một transaction, nó sửa mọi row mà giữ nguyên độ dài, nên cả 462 page lá đổi và không page nào tách. Mỗi ca dùng một database mới, và chọn một trong ba mode `MEMORY`, `OFF`, `DELETE`, một trong hai lệnh `ROLLBACK`, `ROLLBACK TO`, một trong hai cỡ cache. Cache 2000 page chứa cả bảng nên không spill. Cache 10 page thì phải spill. Chương trình in số lần spill, số page bẩn còn trong cache, trạng thái pager, và số page của file database khác bản chụp trước `BEGIN`. Ở các ca `ROLLBACK`, chương trình mở một statement đọc `sqlite_schema` trên cùng connection, và để nó chưa chạy xong trong lúc `ROLLBACK`. Nhờ vậy pager không bị unlock ngay, và chương trình đọc được trạng thái mà `ROLLBACK` để lại.

<details>
<summary>Code</summary>

```c
// ROLLBACK and ROLLBACK TO under journal_mode=MEMORY and OFF, with DELETE as
// the control, each with a cache that holds the whole table (2000 pages, no
// spill) and with a 10-page cache (spill). SQLite 3.53.4, synchronous=FULL.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall nojrnl-rollback.c -lm -o nojrnl-rollback && ./nojrnl-rollback
#define HAVE_FDATASYNC 1              /* as in the configure build of the CLI */
#define SQLITE_ENABLE_DBSTAT_VTAB 1   /* as in the CLI build (--enable-dbstat) */
#include "sqlite3.c"
#include <unistd.h>

#define NROW 100000
static const char *stName[] = {"OPEN","READER","WRITER_LOCKED","WRITER_CACHEMOD",
  "WRITER_DBMOD","WRITER_FINISHED","ERROR"};
static char summary[12][512];

static int one_row(void *u, int n, char **v, char **c){
  (void)n; (void)c;
  snprintf((char*)u, 200, "%s", v[0] ? v[0] : "NULL");
  return 0;
}
/* Run sql; out gets the first column of the last row, or the error. */
static int q(sqlite3 *db, const char *sql, char *out){
  char *err = 0; int rc;
  out[0] = 0;
  rc = sqlite3_exec(db, sql, one_row, out, &err);
  if( rc ) snprintf(out, 200, "error %d: %s", rc, err ? err : "");
  sqlite3_free(err);
  return rc;
}
/* Run a statement; print its result code and message if show is set or the
** statement failed. */
static int step(sqlite3 *db, const char *sql, int show){
  char *err = 0;
  int rc = sqlite3_exec(db, sql, 0, 0, &err);
  if( show || rc ){
    printf("  %s: rc=%d (%s)%s%s\n", sql, rc, sqlite3_errstr(rc),
           err ? " message: " : "", err ? err : "");
  }
  sqlite3_free(err);
  return rc;
}
static unsigned char *slurp(const char *f, long *n){
  FILE *fp = fopen(f, "rb"); unsigned char *b;
  fseek(fp, 0, SEEK_END); *n = ftell(fp); fseek(fp, 0, SEEK_SET);
  b = malloc(*n); if( fread(b, 1, *n, fp)!=(size_t)*n ) exit(1);
  fclose(fp); return b;
}
/* Count the 4096-byte pages of file f that differ from the snapshot taken
** before BEGIN, and say whether page 1 is one of them. */
static int differing(const char *f, const unsigned char *snap, long nsnap,
                     int *p1){
  long n, i; int d = 0; unsigned char *b = slurp(f, &n);
  *p1 = 0;
  for(i=0; i<n || i<nsnap; i+=4096){
    if( i>=n || i>=nsnap || memcmp(b+i, snap+i, 4096) ){ d++; if( i==0 ) *p1 = 1; }
  }
  free(b); return d;
}

/* Number of journal headers in a journal file: the 8-byte magic
** d9 d5 05 f9 20 a1 63 d7 at an offset that is a multiple of the sector
** size, 512 here as printed (src/pager.c, aJournalMagic, journalHdrOffset()). */
static int journal_headers(const char *f){
  static const unsigned char magic[8] = {0xd9,0xd5,0x05,0xf9,0x20,0xa1,0x63,0xd7};
  long n, i; int k = 0; unsigned char *b;
  if( access(f, F_OK) ) return 0;
  b = slurp(f, &n);
  for(i=0; i+8<=n; i+=512) if( memcmp(b+i, magic, 8)==0 ) k++;
  free(b); return k;
}

/* Number of dirty pages in the pager cache (PCache.pDirty list). */
static int dirty_pages(Pager *p){
  PgHdr *pg; int k = 0;
  for(pg=p->pPCache->pDirty; pg; pg=pg->pDirtyNext) k++;
  return k;
}

static void run_case(const char *mode, int savepoint, int cache, int n){
  char db_name[64], jname[80], sql[200], out[200], ic[200];
  sqlite3 *db; Pager *p; long nsnap; unsigned char *snap;
  int spill, hi, d, p1, rc;
  snprintf(db_name, sizeof db_name, "a%02d.db", n);
  snprintf(jname, sizeof jname, "%s-journal", db_name);
  if( access(db_name, F_OK)==0 ){
    printf("%s exists: run in an empty directory\n", db_name); exit(1);
  }

  sqlite3_open(db_name, &db);
  sqlite3_exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
    "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<100000)"
    " INSERT INTO t SELECT i, 'old-'||printf('%06d', i) FROM c;", 0, 0, 0);
  if( n==1 ){
    q(db, "PRAGMA page_count", out);
    printf("page_count=%s, page types (dbstat): ", out);
    q(db, "SELECT group_concat(n, ', ') FROM (SELECT pagetype||' '||count(*)"
          " AS n FROM dbstat GROUP BY pagetype ORDER BY pagetype)", out);
    printf("%s (page 1 is the sqlite_schema leaf)\n", out);
  }
  sqlite3_close(db);
  snap = slurp(db_name, &nsnap);

  sqlite3_open(db_name, &db);
  sqlite3_extended_result_codes(db, 1);
  p = sqlite3BtreePager(db->aDb[0].pBt);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  q(db, sql, out);
  printf("%s, %s, cache_size=%d pages: journal_mode=%s", mode,
         savepoint ? "ROLLBACK TO" : "ROLLBACK", cache, out);
  q(db, "PRAGMA synchronous", out);
  printf(" synchronous=%s\n", out);
  if( n==1 ) printf("  Pager.sectorSize=%d (journal header size)\n", p->sectorSize);
  snprintf(sql, sizeof sql, "PRAGMA cache_size=%d", cache);
  q(db, sql, out);

  step(db, "BEGIN", 0);
  if( savepoint ) step(db, "SAVEPOINT s", 0);
  step(db, "UPDATE t SET v='new-'||substr(v,5)", 0);
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &spill, &hi, 0);
  d = differing(db_name, snap, nsnap, &p1);
  printf("  after UPDATE: pages spilled=%d dirty in cache=%d eState=%s journal=%s nRec=%d"
         " journalOff=%lld, journal file on disk=%s (headers %d);"
         " db pages changed on disk=%d (page 1: %s)\n",
         spill, dirty_pages(p), stName[p->eState],
         !isOpen(p->jfd) ? "not open"
           : sqlite3JournalIsInMemory(p->jfd) ? "in memory" : "file",
         p->nRec, (long long)p->journalOff,
         access(jname, F_OK)==0 ? "yes" : "no", journal_headers(jname),
         d, p1 ? "yes" : "no");
  if( savepoint ){
    rc = step(db, "ROLLBACK TO s", 1);
    step(db, "COMMIT", 1);
  }else{
    /* A reader of the same connection stays active across the ROLLBACK.
    ** While it runs, ROLLBACK only downgrades the connection to a read
    ** transaction, which keeps its reference to page 1, so the pager is not
    ** unlocked: the state that ROLLBACK leaves behind can be read before
    ** anything clears it. The reader reads sqlite_schema (page 1, always in
    ** the cache during a write transaction), so it causes no spill. */
    sqlite3_stmt *r; int rr;
    sqlite3_prepare_v2(db, "SELECT name FROM sqlite_schema", -1, &r, 0);
    rr = sqlite3_step(r);
    printf("  reader SELECT name FROM sqlite_schema started: rc=%d name=%s\n",
           rr, sqlite3_column_text(r, 0));
    rc = step(db, "ROLLBACK", 1);
    printf("  reader still active: eState=%s errCode=%d pages in cache=%d;",
           stName[p->eState], p->errCode, sqlite3PcachePagecount(p->pPCache));
    rr = sqlite3_step(r);
    printf(" reader next step rc=%d (%s);", rr, sqlite3_errstr(rr));
    sqlite3_finalize(r);
    printf(" reader ended: eState=%s errCode=%d pages in cache=%d\n",
           stName[p->eState], p->errCode, sqlite3PcachePagecount(p->pPCache));
  }
  q(db, "SELECT count(*) FROM t WHERE v LIKE 'new-%'", out);
  q(db, "PRAGMA integrity_check", ic);
  d = differing(db_name, snap, nsnap, &p1);
  printf("  result: rows new=%s of %d, integrity_check=%s,"
         " db pages changed on disk=%d (page 1: %s)\n",
         out, NROW, ic, d, p1 ? "yes" : "no");
  snprintf(summary[n-1], sizeof summary[0], "%-7s %-12s %5d %7d %3d %8s %9s",
           mode, savepoint ? "ROLLBACK TO" : "ROLLBACK", cache, spill, rc,
           out, ic);
  sqlite3_close(db);
  free(snap);
}

int main(void){
  static const char *modes[] = {"MEMORY", "OFF", "DELETE"};
  int m, sp, c, n = 0;
  setvbuf(stdout, 0, _IONBF, 0);
  printf("SQLite %s, page_size 4096 (default), %d rows\n",
         sqlite3_libversion(), NROW);
  for(m=0; m<3; m++)
    for(sp=0; sp<2; sp++)
      for(c=0; c<2; c++)
        run_case(modes[m], sp, c ? 10 : 2000, ++n);
  printf("summary (rc = result code of ROLLBACK or ROLLBACK TO):\n"
         "%-7s %-12s %5s %7s %3s %8s %9s\n", "mode", "statement",
         "cache", "spilled", "rc", "rows new", "integrity");
  for(n=0; n<12; n++) printf("%s\n", summary[n]);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall nojrnl-rollback.c -lm -o nojrnl-rollback && ./nojrnl-rollback
# -> SQLite 3.53.4, page_size 4096 (default), 100000 rows
# -> page_count=464, page types (dbstat): internal 1, leaf 463 (page 1 is the sqlite_schema leaf)
# -> MEMORY, ROLLBACK, cache_size=2000 pages: journal_mode=memory synchronous=2
# ->   Pager.sectorSize=512 (journal header size)
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=in memory nRec=462 journalOff=1896560, journal file on disk=no (headers 0); db pages changed on disk=0 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=READER errCode=0 pages in cache=464; reader next step rc=101 (no more rows available); reader ended: eState=OPEN errCode=0 pages in cache=464
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=0 (page 1: no)
# -> MEMORY, ROLLBACK, cache_size=10 pages: journal_mode=memory synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=in memory nRec=462 journalOff=1896560, journal file on disk=no (headers 0); db pages changed on disk=455 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=READER errCode=0 pages in cache=9; reader next step rc=101 (no more rows available); reader ended: eState=OPEN errCode=0 pages in cache=9
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=0 (page 1: no)
# -> MEMORY, ROLLBACK TO, cache_size=2000 pages: journal_mode=memory synchronous=2
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=in memory nRec=462 journalOff=1896560, journal file on disk=no (headers 0); db pages changed on disk=0 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=1 (page 1: yes)
# -> MEMORY, ROLLBACK TO, cache_size=10 pages: journal_mode=memory synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=in memory nRec=462 journalOff=1896560, journal file on disk=no (headers 0); db pages changed on disk=455 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=1 (page 1: yes)
# -> OFF, ROLLBACK, cache_size=2000 pages: journal_mode=off synchronous=2
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=not open nRec=0 journalOff=0, journal file on disk=no (headers 0); db pages changed on disk=0 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=ERROR errCode=4 pages in cache=464; reader next step rc=4 (query aborted); reader ended: eState=OPEN errCode=0 pages in cache=0
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=0 (page 1: no)
# -> OFF, ROLLBACK, cache_size=10 pages: journal_mode=off synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=not open nRec=0 journalOff=0, journal file on disk=no (headers 0); db pages changed on disk=455 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=ERROR errCode=4 pages in cache=9; reader next step rc=4 (query aborted); reader ended: eState=OPEN errCode=0 pages in cache=0
# ->   result: rows new=98697 of 100000, integrity_check=ok, db pages changed on disk=455 (page 1: no)
# -> OFF, ROLLBACK TO, cache_size=2000 pages: journal_mode=off synchronous=2
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=not open nRec=0 journalOff=0, journal file on disk=no (headers 0); db pages changed on disk=0 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=100000 of 100000, integrity_check=ok, db pages changed on disk=463 (page 1: yes)
# -> OFF, ROLLBACK TO, cache_size=10 pages: journal_mode=off synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=not open nRec=0 journalOff=0, journal file on disk=no (headers 0); db pages changed on disk=455 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=100000 of 100000, integrity_check=ok, db pages changed on disk=463 (page 1: yes)
# -> DELETE, ROLLBACK, cache_size=2000 pages: journal_mode=delete synchronous=2
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=file nRec=462 journalOff=1896560, journal file on disk=yes (headers 0); db pages changed on disk=0 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=READER errCode=0 pages in cache=464; reader next step rc=101 (no more rows available); reader ended: eState=OPEN errCode=0 pages in cache=464
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=0 (page 1: no)
# -> DELETE, ROLLBACK, cache_size=10 pages: journal_mode=delete synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=file nRec=7 journalOff=1959480, journal file on disk=yes (headers 65); db pages changed on disk=455 (page 1: no)
# ->   reader SELECT name FROM sqlite_schema started: rc=100 name=t
# ->   ROLLBACK: rc=0 (not an error)
# ->   reader still active: eState=READER errCode=0 pages in cache=9; reader next step rc=101 (no more rows available); reader ended: eState=OPEN errCode=0 pages in cache=9
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=0 (page 1: no)
# -> DELETE, ROLLBACK TO, cache_size=2000 pages: journal_mode=delete synchronous=2
# ->   after UPDATE: pages spilled=0 dirty in cache=462 eState=WRITER_CACHEMOD journal=file nRec=462 journalOff=1896560, journal file on disk=yes (headers 0); db pages changed on disk=0 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=1 (page 1: yes)
# -> DELETE, ROLLBACK TO, cache_size=10 pages: journal_mode=delete synchronous=2
# ->   after UPDATE: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD journal=file nRec=7 journalOff=1959480, journal file on disk=yes (headers 65); db pages changed on disk=455 (page 1: no)
# ->   ROLLBACK TO s: rc=0 (not an error)
# ->   COMMIT: rc=0 (not an error)
# ->   result: rows new=0 of 100000, integrity_check=ok, db pages changed on disk=1 (page 1: yes)
# -> summary (rc = result code of ROLLBACK or ROLLBACK TO):
# -> mode    statement    cache spilled  rc rows new integrity
# -> MEMORY  ROLLBACK      2000       0   0        0        ok
# -> MEMORY  ROLLBACK        10     455   0        0        ok
# -> MEMORY  ROLLBACK TO   2000       0   0        0        ok
# -> MEMORY  ROLLBACK TO     10     455   0        0        ok
# -> OFF     ROLLBACK      2000       0   0        0        ok
# -> OFF     ROLLBACK        10     455   0    98697        ok
# -> OFF     ROLLBACK TO   2000       0   0   100000        ok
# -> OFF     ROLLBACK TO     10     455   0   100000        ok
# -> DELETE  ROLLBACK      2000       0   0        0        ok
# -> DELETE  ROLLBACK        10     455   0        0        ok
# -> DELETE  ROLLBACK TO   2000       0   0        0        ok
# -> DELETE  ROLLBACK TO     10     455   0        0        ok
```

</details>

Bảng dưới gom kết quả theo nhánh mà pager đi:

<div align="center">

| Mode | Lệnh | Không spill | Có spill | Nhánh trong source |
|:---|:---|:---|:---|:---|
| `MEMORY`, `DELETE` | `ROLLBACK` | 0 row mới | 0 row mới, 455 page được ghi lại vào file | `pager_playback()`, [`pager.c` dòng 6844-6846](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6844-L6846) |
| `MEMORY`, `DELETE` | `ROLLBACK TO` | 0 row mới | 0 row mới | `pagerPlaybackSavepoint()`, [`pager.c` dòng 7096-7100](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7096-L7100) |
| `OFF` | `ROLLBACK` | 0 row mới | 98697 row mới | Bỏ cache, pager sang `ERROR`, [`pager.c` dòng 6831-6843](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6831-L6843) |
| `OFF` | `ROLLBACK TO` | 100000 row mới | 100000 row mới | Không làm gì, [`pager.c` dòng 7096-7100](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7096-L7100) |

</div>

Mọi ca đều trả `rc=0`, và `integrity_check` đều báo `ok`. Chỉ số row mới cho biết rollback có đúng không.

Dòng `after UPDATE` cho thấy journal của `MEMORY` chỉ có một segment. `nRec=462` và `journalOff=1896560` giống nhau khi có và không có spill: $512 + 462 \cdot 4104 = 1896560$, tức một header cộng 462 record (mục 2.1). Trước lần spill đầu, pager vẫn gọi `syncJournal()`. Với `MEMORY`, hàm này không ghi gì mà chỉ dời `journalHdr` tới cuối journal ([`pager.c` dòng 4346](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4346), [dòng 4428-4430](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4428-L4430)).

Journal `DELETE` khi spill thì có nhiều segment như ở mục 2.4. Chương trình đếm được 65 header có magic. Segment thứ 66 đang mở, và header của nó chưa có magic ([`pager.c` dòng 1495-1502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1495-L1502)). `nRec=7` là số record của segment này, nên 65 segment đã đóng chứa $462 - 7 = 455$ record. Một segment $k$ record chiếm $512 + 4104k$ byte làm tròn lên bội của 512, tức $512(8k + 2)$ byte khi $k < 64$. Kích thước khớp:

$$512 \cdot (8 \cdot 455 + 2 \cdot 65) + 512 + 7 \cdot 4104 = 1930240 + 29240 = 1959480$$

Từng nhánh trong bảng:

- **`ROLLBACK` ở `MEMORY` ghi lại cả page trong file.** Journal trong RAM cũng được tính là đang mở, nên `sqlite3PagerRollback()` gọi `pager_playback()` như ở `DELETE`. Playback chép từng record vào page trong cache ([`pager.c` dòng 2482-2484](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2482-L2484)). Khi pager đã ở `WRITER_DBMOD` và record nằm trước `journalHdr`, nó ghi record xuống cả file database ([dòng 2422-2441](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2422-L2441)). Page nào đã spill thì record của nó nằm trước `journalHdr`, vì pager gọi `syncJournal()` trước khi ghi một page có cờ `NEED_SYNC` ([dòng 4707-4710](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4707-L4710)). Vì vậy 455 page đã spill được ghi lại, và dòng `result` báo 0 page khác bản chụp.
- **`ROLLBACK` ở `OFF` chỉ bỏ cache.** Journal không mở, nên `sqlite3PagerRollback()` đi nhánh `!isOpen(pPager->jfd)` ([`pager.c` dòng 6831-6843](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6831-L6843)). Nhánh này gọi `pager_end_transaction()`, hàm đánh dấu mọi page trong cache là sạch ([dòng 2139-2141](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L2139-L2141)). Nội dung các page đó vẫn là bản mới. Vì pager đã quá `WRITER_LOCKED`, nó đặt `errCode` bằng `SQLITE_ABORT` và chuyển sang `ERROR`. Comment ở đó viết *"the contents of the cache may not be trusted"*. Lệnh `ROLLBACK` vẫn trả mã của `pager_end_transaction()`, tức `SQLITE_OK`.
- **Lỗi chỉ hiện với statement khác đang chạy.** Ở trạng thái `ERROR`, mọi lần lấy page đi qua `getPageError()`, và hàm này chỉ trả `errCode` ([`pager.c` dòng 1045-1047](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1045-L1047), [dòng 5756-5766](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L5756-L5766)). Reader đang chạy dở thấy `eState=ERROR errCode=4`, và bước kế tiếp của nó trả `rc=4`, tức `SQLITE_ABORT`. Khi reader kết thúc, pager unlock. Thấy `errCode` khác 0, pager gọi `pager_reset()` để bỏ cả cache rồi về `OPEN` ([dòng 1915-1926](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1915-L1926)), nên dòng `reader ended` báo `pages in cache=0`. Không có reader thì btree unlock pager ngay cuối lệnh `ROLLBACK` ([`btree.c` dòng 4354-4370](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L4354-L4370)), thay vì hạ connection về transaction đọc ([dòng 4348-4353](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L4348-L4353)). Khi đó cache bị bỏ trong chính lệnh `ROLLBACK`, và ứng dụng không thấy lỗi nào.
- **Kết quả `ROLLBACK` ở `OFF` tùy spill.** Không spill thì không page nào tới được file. Cache bị bỏ, lần đọc sau đọc lại file cũ, và `ROLLBACK` trông như chạy đúng. Có spill thì 455 page lá đã spill ở lại trong file với nội dung mới, còn 7 page bẩn trong cache bị bỏ. Cache 10 page spill khi đã có 9 page bị ghim, và 2 trong số đó là page 1 và page gốc, hai page sạch đang dùng, nên còn 7 page bẩn (mục 2.4). Kết quả là 98697 row mới và $100000 - 98697 = 1303$ row cũ. 1303 row cũ nằm trên 7 page chưa spill: một page lá chỉ bị spill khi cursor của `UPDATE` đã rời nó, tức khi mọi row của nó đã đổi. `integrity_check` vẫn báo `ok`, vì mỗi page là một bản ghi đè hợp lệ.
- **`ROLLBACK TO` ở `OFF` không làm gì.** `sqlite3PagerSavepoint()` chỉ chạy playback khi dùng WAL hoặc journal đang mở ([`pager.c` dòng 7096-7100](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7096-L7100)). Ở `OFF` không điều kiện nào đúng. Sub-journal cũng rỗng, vì `subjournalPage()` bỏ qua lệnh ghi khi mode là `OFF` ([dòng 4595](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L4595)). Lệnh trả `rc=0`, rồi `COMMIT` giữ mọi thay đổi. Dòng `result` báo 100000 row mới và 463 page khác bản chụp: 462 page lá cùng page 1, page mà `COMMIT` tăng change counter. Nhánh đặt lỗi cho trường hợp này chỉ có khi build với `SQLITE_ENABLE_ZIPVFS` ([dòng 7102-7115](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L7102-L7115)).
- **`ROLLBACK TO` ở `MEMORY` và `DELETE` khôi phục đủ.** Savepoint bắt đầu trước khi journal được mở, nên offset đã nhớ là ngay sau header đầu ([`pager.c` dòng 6991-6994](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6991-L6994)). Mỗi page ghi vào main journal cũng được đánh dấu trong bitvec của savepoint ([dòng 6082](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6082)), và page đã đánh dấu thì không vào sub-journal ([dòng 1066-1081](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L1066-L1081)). Sub-journal vì vậy rỗng, và main journal chứa đủ 462 page. Page được khôi phục vẫn bẩn, và `COMMIT` ghi chúng lại với nội dung cũ. Page duy nhất khác bản chụp là page 1, vì `COMMIT` tăng change counter.

> Ở `OFF`, `ROLLBACK` và `ROLLBACK TO` đều trả `SQLITE_OK`. Ứng dụng không có cách nào biết thay đổi đã bị huỷ, bị giữ lại, hay chỉ bị huỷ một phần.

### 5.2. OFF và chế độ defensive

Khi connection bật `SQLITE_DBCONFIG_DEFENSIVE`, lệnh `PRAGMA journal_mode=OFF` không đổi gì và không báo lỗi. Pragma biến yêu cầu đặt `OFF` thành yêu cầu đọc mode hiện tại ([`pragma.c` dòng 753-757](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L753-L757)). Comment ở đó nêu lý do: *"the database can become corrupted using ordinary SQL when the journal is off"*. [Tài liệu `SQLITE_DBCONFIG_DEFENSIVE`](https://www.sqlite.org/c3ref/c_dbconfig_defensive.html#sqlitedbconfigdefensive) liệt kê *"The PRAGMA journal_mode=OFF statement"* trong các tính năng bị tắt.

CLI và C API có mặc định khác nhau. CLI 3.53.4 bật defensive mỗi lần mở database, trừ khi chạy với `--unsafe-testing` ([`shell.c.in` dòng 4544-4549](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4544-L4549)). Qua C API, defensive tắt sau `sqlite3_open()`, trừ khi build với `SQLITE_DEFAULT_DEFENSIVE` ([`main.c` dòng 3529-3531](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c#L3529-L3531)). Chương trình dưới đây đặt `OFF` từ CLI ba lần: với mặc định, sau `.dbconfig defensive off`, và với `--unsafe-testing`. Rồi nó làm lại qua C API, bật và tắt `SQLITE_DBCONFIG_DEFENSIVE` trên cùng một connection.

<details>
<summary>Code</summary>

```bash
# Shows that SQLITE_DBCONFIG_DEFENSIVE turns PRAGMA journal_mode=OFF into a
# query that returns the current mode, in the sqlite3 3.53.4 CLI (DEFENSIVE
# on by default) and through the C API (DEFENSIVE off by default).
# Run with PATH set to the SQLite 3.53.4 build, in an empty directory that
# holds the amalgamation (sqlite3.c, sqlite3.h):
#   bash nojrnl-defensive.sh
set -u
export LC_ALL=C
echo "CLI: sqlite3 $(sqlite3 --version | cut -d' ' -f1)"

# cli LABEL ARGS...: one CLI process; prints each output line after the label.
cli() {
    local label=$1; shift
    sqlite3 "$@" | sed -e 's/^ *//' -e "s/^/$label: /"
}
cli "default       " b1.db ".dbconfig defensive" "PRAGMA journal_mode=OFF;" \
    "PRAGMA journal_mode;" "PRAGMA synchronous;"
cli "defensive off " b1.db ".dbconfig defensive off" "PRAGMA journal_mode=OFF;" \
    "PRAGMA journal_mode;" "PRAGMA synchronous;"
cli "unsafe-testing" --unsafe-testing b1.db ".dbconfig defensive" \
    "PRAGMA journal_mode=OFF;" "PRAGMA journal_mode;"

cat > defensive.c <<'EOF'
#include "sqlite3.h"
#include <stdio.h>
static int show(void *label, int n, char **v, char **c){
  (void)n; (void)c;
  printf("%s %s\n", (const char*)label, v[0]);
  return 0;
}
int main(void){
  sqlite3 *db; int on, rc; char *err = 0;
  sqlite3_open("b2.db", &db);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, -1, &on);
  printf("C API: DEFENSIVE after sqlite3_open(): %d\n", on);
  sqlite3_exec(db, "PRAGMA synchronous", show, "C API: synchronous =", 0);
  rc = sqlite3_exec(db, "PRAGMA journal_mode=OFF", show,
                    "C API: DEFENSIVE 0, PRAGMA journal_mode=OFF returns", &err);
  printf("C API: rc=%d\n", rc);
  sqlite3_exec(db, "PRAGMA journal_mode=DELETE", 0, 0, 0);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, &on);
  printf("C API: sqlite3_db_config(SQLITE_DBCONFIG_DEFENSIVE, 1) -> %d\n", on);
  rc = sqlite3_exec(db, "PRAGMA journal_mode=OFF", show,
                    "C API: DEFENSIVE 1, PRAGMA journal_mode=OFF returns", &err);
  printf("C API: rc=%d errmsg=%s\n", rc, sqlite3_errmsg(db));
  sqlite3_exec(db, "PRAGMA journal_mode", show,
               "C API: DEFENSIVE 1, PRAGMA journal_mode returns", 0);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, &on);
  printf("C API: sqlite3_db_config(SQLITE_DBCONFIG_DEFENSIVE, 0) -> %d\n", on);
  sqlite3_exec(db, "PRAGMA journal_mode=OFF", show,
               "C API: DEFENSIVE 0, PRAGMA journal_mode=OFF returns", 0);
  sqlite3_close(db);
  return 0;
}
EOF
gcc -O2 -Wall -DHAVE_FDATASYNC=1 defensive.c sqlite3.c -lm -o defensive
./defensive
```

</details>

<details>
<summary>Output</summary>

```bash
bash nojrnl-defensive.sh
# -> CLI: sqlite3 3.53.4
# -> default       : defensive on
# -> default       : delete
# -> default       : delete
# -> default       : 2
# -> defensive off : defensive off
# -> defensive off : off
# -> defensive off : off
# -> defensive off : 2
# -> unsafe-testing: defensive off
# -> unsafe-testing: off
# -> unsafe-testing: off
# -> C API: DEFENSIVE after sqlite3_open(): 0
# -> C API: synchronous = 2
# -> C API: DEFENSIVE 0, PRAGMA journal_mode=OFF returns off
# -> C API: rc=0
# -> C API: sqlite3_db_config(SQLITE_DBCONFIG_DEFENSIVE, 1) -> 1
# -> C API: DEFENSIVE 1, PRAGMA journal_mode=OFF returns delete
# -> C API: rc=0 errmsg=not an error
# -> C API: DEFENSIVE 1, PRAGMA journal_mode returns delete
# -> C API: sqlite3_db_config(SQLITE_DBCONFIG_DEFENSIVE, 0) -> 0
# -> C API: DEFENSIVE 0, PRAGMA journal_mode=OFF returns off
```

</details>

Khi defensive bật, pragma trả `delete` thay vì `off`, với `rc=0` và thông báo `not an error`. Lệnh `PRAGMA journal_mode` ngay sau đó xác nhận mode vẫn là `delete`. Cách duy nhất để biết `OFF` không có hiệu lực là đọc giá trị pragma trả về. Lab ở mục 3.1 gặp đúng trường hợp này. Các chương trình C ở mục 5.1 và 5.3 mở database qua C API, nơi defensive tắt sẵn, và Output của chúng in `journal_mode=off`. `synchronous` bằng 2 ở mọi dòng, tức `FULL`, mức mặc định ([recovery.md mục 3.1](../recovery.md#31-điểm-sync-theo-mức-synchronous)).

### 5.3. Crash giữa transaction

Ở `MEMORY` và `OFF`, process chết giữa transaction thì lần mở sau không có journal nào để đọc. File database giữ nguyên mọi page đã spill. Lab cho thấy hai kết quả, tùy transaction có đổi cấu trúc B-tree hay không. `UPDATE` ghi đè tại chỗ để lại database hợp lệ, nhưng chứa một transaction ghi dở. `INSERT` làm tách page để lại database hỏng. `DELETE` khôi phục được cả hai bằng hot journal (mục 4).

Chương trình dưới đây chạy writer trong một process con. Writer đặt journal mode và `cache_size=10`, chạy `BEGIN` và workload mà không `COMMIT`, in trạng thái pager, rồi chờ. Process cha gửi `SIGKILL` bằng `kill(2)`, như lệnh `kill -9`, rồi đọc lại file. Sau đó một process kiểm tra mở database bằng connection mới, với mode mặc định `delete`. Workload `update` là lệnh `UPDATE` của mục 5.1. Workload `insert` bắt đầu với 100000 key chẵn từ 2 tới 200000, rồi chèn từng key lẻ từ 1 tới 199999, mỗi key một lệnh `INSERT`. Mọi page lá vì vậy đều tách, và file lớn ra. Dòng `page 1 header` in ba trường của header database mà quy tắc ở mục 4.3 dùng: change counter ở offset 24, kích thước database ở offset 28, và version-valid-for ở offset 92.

<details>
<summary>Code</summary>

```c
// Kill -9 of a writer in the middle of a transaction, after cache spills have
// written changed pages to the database file, with journal_mode=MEMORY, OFF
// and DELETE (control). Workload "update": an in-place UPDATE of every row of
// a 100000-row table. Workload "insert": 100000 INSERTs of keys between the
// existing keys, which split pages and grow the file. A fresh process then
// opens the database and checks it. SQLite 3.53.4, synchronous=FULL. For the
// insert workload, the files left by the killed MEMORY and OFF writers and the
// checker's integrity_check texts are then compared.
// Build in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h):
//   gcc -O2 -Wall nojrnl-crash.c -lm -o nojrnl-crash && ./nojrnl-crash
#define HAVE_FDATASYNC 1              /* as in the configure build of the CLI */
#include "sqlite3.c"
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <ctype.h>

static const char *stName[] = {"OPEN","READER","WRITER_LOCKED","WRITER_CACHEMOD",
  "WRITER_DBMOD","WRITER_FINISHED","ERROR"};

static int one_row(void *u, int n, char **v, char **c){
  (void)n; (void)c;
  snprintf((char*)u, 200, "%s", v[0] ? v[0] : "NULL");
  return 0;
}
static int q(sqlite3 *db, const char *sql, char *out){
  char *err = 0; int rc;
  out[0] = 0;
  rc = sqlite3_exec(db, sql, one_row, out, &err);
  if( rc ) snprintf(out, 200, "error %d: %s", rc, err ? err : "");
  sqlite3_free(err);
  return rc;
}
static unsigned char *slurp(const char *f, long *n){
  FILE *fp = fopen(f, "rb"); unsigned char *b;
  fseek(fp, 0, SEEK_END); *n = ftell(fp); fseek(fp, 0, SEEK_SET);
  b = malloc(*n > 0 ? *n : 1); if( fread(b, 1, *n, fp)!=(size_t)*n ) exit(1);
  fclose(fp); return b;
}
static unsigned get4(const unsigned char *p){
  return ((unsigned)p[0]<<24) | (p[1]<<16) | (p[2]<<8) | p[3];
}
/* File size in pages; how many of the pages that existed before BEGIN now
** differ from their old content, and how many pages were appended; and the
** page 1 header fields that decide how many pages a reader believes exist:
** offset 24 file change counter, 28 in-header database size, 92
** version-valid-for (src/btree.c lockBtree()). */
static void file_state(const char *label, const char *f,
                       const unsigned char *snap, long nsnap){
  long n, i; int d = 0; unsigned char *b = slurp(f, &n);
  for(i=0; i<n && i<nsnap; i+=4096){
    if( memcmp(b+i, snap+i, 4096) ) d++;
  }
  printf("  %s: file %ld pages (%ld before), old pages changed %d, pages"
         " appended %ld; page 1 header: change counter %u, in-header size %u,"
         " version-valid-for %u\n", label, n/4096, nsnap/4096, d,
         n>nsnap ? (n-nsnap)/4096 : 0, get4(b+24), get4(b+28), get4(b+92));
  free(b);
}

/* Number of dirty pages in the pager cache (PCache.pDirty list). */
static int dirty_pages(Pager *p){
  PgHdr *pg; int k = 0;
  for(pg=p->pPCache->pDirty; pg; pg=pg->pDirtyNext) k++;
  return k;
}

/* The writer: runs in its own process, never returns. */
static void writer(const char *dbf, const char *mode, int insert,
                   int fd_ready, int fd_block){
  sqlite3 *db; Pager *p; char sql[200], out[200], c; int rc, spill, hi, i;
  sqlite3_open(dbf, &db);
  p = sqlite3BtreePager(db->aDb[0].pBt);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 0, (int*)0);
  snprintf(sql, sizeof sql, "PRAGMA journal_mode=%s", mode);
  q(db, sql, out);
  printf("  writer: journal_mode=%s", out);
  q(db, "PRAGMA synchronous", out);
  printf(" synchronous=%s cache_size=10 pages\n", out);
  q(db, "PRAGMA cache_size=10", out);
  rc = sqlite3_exec(db, "BEGIN", 0, 0, 0);
  if( insert ){
    sqlite3_stmt *st;
    sqlite3_prepare_v2(db, "INSERT INTO t VALUES(?1, 'new-'||printf('%06d', ?1))",
                       -1, &st, 0);
    for(i=1; i<200000 && rc==SQLITE_OK; i+=2){
      sqlite3_bind_int(st, 1, i);
      rc = sqlite3_step(st)==SQLITE_DONE ? SQLITE_OK : sqlite3_errcode(db);
      sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    printf("  writer: 100000 INSERTs of odd keys 1..199999, rc=%d\n", rc);
  }else{
    rc = sqlite3_exec(db, "UPDATE t SET v='new-'||substr(v,5)", 0, 0, 0);
    printf("  writer: UPDATE t SET v='new-'||substr(v,5), rc=%d\n", rc);
  }
  sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_SPILL, &spill, &hi, 0);
  printf("  writer: pages spilled=%d dirty in cache=%d eState=%s dbSize=%u dbOrigSize=%u"
         " journal=%s; waiting to be killed, no COMMIT\n",
         spill, dirty_pages(p), stName[p->eState], p->dbSize, p->dbOrigSize,
         !isOpen(p->jfd) ? "not open"
           : sqlite3JournalIsInMemory(p->jfd) ? "in memory" : "file");
  if( write(fd_ready, "r", 1)!=1 ) _exit(1);
  while( read(fd_block, &c, 1)!=0 ){}
  _exit(0);
}

/* The checker: a fresh process opens the database (default journal mode,
** DELETE) and reads it. */
static void checker(const char *dbf, int insert, const char *icf){
  sqlite3 *db; sqlite3_stmt *st; int rc, n = 0;
  char out[200];
  sqlite3_open(dbf, &db);
  q(db, "PRAGMA journal_mode", out);
  printf("  checker: journal_mode=%s", out);
  q(db, "PRAGMA synchronous", out);
  printf(" synchronous=%s", out);
  q(db, "PRAGMA page_count", out);
  printf(" page_count=%s\n", out);
  /* integrity_check(N) reports up to N errors (default 100), as one row with
  ** one error per line here. Print the first two lines, the line count and
  ** the count of each error kind (the line with every digit run made "#"). */
  sqlite3_prepare_v2(db, "PRAGMA integrity_check(1000000)", -1, &st, 0);
  rc = sqlite3_step(st);
  if( icf ){                    /* one '\n' before and after every line */
    FILE *f = fopen(icf, "w");
    fprintf(f, "\n%s\n", rc==SQLITE_ROW ? (const char*)sqlite3_column_text(st, 0) : "");
    fclose(f);
  }
  if( rc==SQLITE_ROW && strcmp((const char*)sqlite3_column_text(st, 0), "ok")==0 ){
    printf("  checker: integrity_check: ok\n");
  }else if( rc==SQLITE_ROW ){
    const char *t = (const char*)sqlite3_column_text(st, 0);
    char kind[16][120]; int cnt[16], nk = 0, k;
    while( *t ){
      const char *e = strchr(t, '\n'); int len = e ? (int)(e-t) : (int)strlen(t);
      char line[200], pat[120]; int a = 0, b = 0;
      snprintf(line, sizeof line, "%.*s", len, t);
      if( n<2 ) printf("  checker: integrity_check line %d: %s\n", n+1, line);
      while( line[a] && b<(int)sizeof pat-1 ){
        if( isdigit((unsigned char)line[a]) ){
          pat[b++] = '#'; while( isdigit((unsigned char)line[a]) ) a++;
        }else pat[b++] = line[a++];
      }
      pat[b] = 0;
      for(k=0; k<nk && strcmp(kind[k], pat); k++){}
      if( k==nk && nk<16 ){ strcpy(kind[nk], pat); cnt[nk++] = 0; }
      if( k<nk ) cnt[k]++;
      n++;
      t += len + (e ? 1 : 0);
    }
    printf("  checker: integrity_check lines=%d\n", n);
    for(k=0; k<nk; k++) printf("  checker:   %6d x \"%s\"\n", cnt[k], kind[k]);
  }else{
    printf("  checker: integrity_check rc=%d (%s)\n", rc, sqlite3_errmsg(db));
  }
  sqlite3_finalize(st);
  q(db, insert
    ? "SELECT count(*)||' rows: '||sum(id%2=0)||' old (even keys), '"
      "||sum(id%2=1)||' new (odd keys)' FROM t"
    : "SELECT count(*)||' rows: '||sum(v LIKE 'old-%')||' old, '"
      "||sum(v LIKE 'new-%')||' new' FROM t", out);
  printf("  checker: %s\n", out);
  q(db, "SELECT count(*) FROM t WHERE substr(v,5)+0<>id", out);
  printf("  checker: rows whose v does not match their key: %s\n", out);
  sqlite3_close(db);
}

/* Kept for the MEMORY (0) and OFF (1) insert cases: the database file right
** after the kill, its content before BEGIN, and the name of the file that
** holds the checker's whole integrity_check text. */
static unsigned char *kept[2], *keptSnap[2];
static long nKept[2], nKeptSnap[2];
static char icName[2][48];

static void run_case(const char *mode, int insert, int n, int keep){
  char dbf[32], jf[48], out[200];
  sqlite3 *db; long nsnap; unsigned char *snap; int ready[2], block[2], st;
  pid_t pid; char c;
  snprintf(dbf, sizeof dbf, "c%d.db", n);
  snprintf(jf, sizeof jf, "%s-journal", dbf);
  if( access(dbf, F_OK)==0 ){
    printf("%s exists: run in an empty directory\n", dbf); exit(1);
  }
  printf("%s, %s workload:\n", mode, insert ? "insert" : "update");
  sqlite3_open(dbf, &db);
  sqlite3_exec(db, insert
    ? "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
      "WITH RECURSIVE c(i) AS (SELECT 2 UNION ALL SELECT i+2 FROM c WHERE i<200000)"
      " INSERT INTO t SELECT i, 'old-'||printf('%06d', i) FROM c;"
    : "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);"
      "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<100000)"
      " INSERT INTO t SELECT i, 'old-'||printf('%06d', i) FROM c;", 0, 0, 0);
  q(db, "SELECT count(*) FROM t", out);
  sqlite3_close(db);
  snap = slurp(dbf, &nsnap);
  printf("  before BEGIN: %s rows, all old\n", out);
  file_state("before BEGIN", dbf, snap, nsnap);

  if( pipe(ready) || pipe(block) ) exit(1);
  pid = fork();
  if( pid==0 ){
    close(ready[0]); close(block[1]);
    writer(dbf, mode, insert, ready[1], block[0]);
  }
  close(ready[1]); close(block[0]);
  if( read(ready[0], &c, 1)!=1 ) exit(1);
  file_state("writer alive", dbf, snap, nsnap);
  kill(pid, SIGKILL);
  waitpid(pid, &st, 0);
  if( keep>=0 ) kept[keep] = slurp(dbf, &nKept[keep]);
  close(ready[0]); close(block[1]);
  printf("  writer killed: signal %d; journal file on disk=%s",
         WIFSIGNALED(st) ? WTERMSIG(st) : 0,
         access(jf, F_OK)==0 ? "yes" : "no");
  if( access(jf, F_OK)==0 ){
    long jn; unsigned char *jb = slurp(jf, &jn);
    printf(" (%ld bytes)", jn); free(jb);
  }
  printf("\n");

  pid = fork();
  if( keep>=0 ) snprintf(icName[keep], sizeof icName[keep], "%s.ic", dbf);
  if( pid==0 ){
    checker(dbf, insert, keep>=0 ? icName[keep] : 0); fflush(stdout); _exit(0);
  }
  waitpid(pid, &st, 0);
  file_state("after check", dbf, snap, nsnap);
  printf("  journal file on disk after check=%s\n",
         access(jf, F_OK)==0 ? "yes" : "no");
  if( keep>=0 ){
    keptSnap[keep] = snap; nKeptSnap[keep] = nsnap;
  }else{
    free(snap);
  }
}

/* Page type from the b-tree page header (byte 100 on page 1). */
static const char *page_kind(const unsigned char *b, long n, unsigned pg){
  int t;
  if( (long)pg*4096>n ) return "not in file";
  t = b[(long)(pg-1)*4096 + (pg==1 ? 100 : 0)];
  if( t==13 ) return "table leaf";
  if( t==5 ) return "table interior";
  return "other";
}
static const char *page_age(const unsigned char *b, long n,
                            const unsigned char *snap, long nsnap, unsigned pg){
  long o = (long)(pg-1)*4096;
  if( o+4096>n ) return "";
  if( o+4096>nsnap ) return " (appended)";
  if( memcmp(b+o, snap+o, 4096) ) return " (changed)";
  return " (as before BEGIN)";
}
static int count_lines(const char *t){
  int k = -1;
  for(; *t; t++) if( *t=='\n' ) k++;
  return k;
}
static char *read_text(const char *f){
  long n; unsigned char *b = slurp(f, &n);
  b = realloc(b, n+1); b[n] = 0;
  return (char*)b;
}

/* Page-by-page comparison of the two files left by the killed writers. The
** checker (integrity_check) reads a page only after checkRef() accepts its
** number: at most the in-header size, and not yet referenced. */
static void compare_kept(void){
  static const char *nm[2] = {"MEMORY", "OFF"};
  long nmax = nKept[0]>nKept[1] ? nKept[0] : nKept[1], o;
  unsigned hdr = get4(kept[0]+28), pg, diff[8];
  int nd = 0, lo = 0, k, i;
  char *ic[2], never[48];
  for(pg=1, o=0; o<nmax; pg++, o+=4096){
    if( o+4096>nKept[0] || o+4096>nKept[1] || memcmp(kept[0]+o, kept[1]+o, 4096) ){
      if( nd<8 ) diff[nd] = pg;
      nd++;
      if( pg<=hdr ) lo++;
    }
  }
  printf("MEMORY vs OFF, insert workload: files left by the killed writers"
         " (%ld and %ld pages) differ in %d pages: %d within the in-header"
         " size %u, %d above it\n", nKept[0]/4096, nKept[1]/4096, nd, lo,
         hdr, nd-lo);
  for(i=0; i<2; i++) ic[i] = read_text(icName[i]);
  for(k=0; k<nd && nd<=8; k++){
    pg = diff[k];
    printf("  page %u:", pg);
    for(i=0; i<2; i++){
      printf(" %s %s%s%s", nm[i], page_kind(kept[i], nKept[i], pg),
             page_age(kept[i], nKept[i], keptSnap[i], nKeptSnap[i], pg),
             i==0 ? "," : ";");
    }
    if( pg>hdr ){
      printf(" above %u, integrity_check never reads it\n", hdr);
    }else{
      snprintf(never, sizeof never, "\nPage %u: never used\n", pg);
      printf(" integrity_check reaches it: MEMORY %s, OFF %s\n",
             strstr(ic[0], never) ? "no (never used)" : "yes",
             strstr(ic[1], never) ? "no (never used)" : "yes");
    }
  }
  printf("  checker integrity_check text, MEMORY vs OFF: %s line for line"
         " (%d and %d lines)\n", strcmp(ic[0], ic[1]) ? "not identical" : "identical",
         count_lines(ic[0]), count_lines(ic[1]));
  for(i=0; i<2; i++){ free(ic[i]); free(kept[i]); free(keptSnap[i]); }
}

int main(void){
  static const char *modes[] = {"MEMORY", "OFF", "DELETE"};
  int m, w, n = 0;
  setvbuf(stdout, 0, _IONBF, 0);
  printf("SQLite %s, page_size 4096 (default)\n", sqlite3_libversion());
  for(w=0; w<2; w++){
    for(m=0; m<3; m++){
      run_case(modes[m], w, ++n, w==1 && m<2 ? m : -1);
      if( w==1 && m==1 ) compare_kept();
    }
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall nojrnl-crash.c -lm -o nojrnl-crash && ./nojrnl-crash
# -> SQLite 3.53.4, page_size 4096 (default)
# -> MEMORY, update workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 464 pages (464 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer: journal_mode=memory synchronous=2 cache_size=10 pages
# ->   writer: UPDATE t SET v='new-'||substr(v,5), rc=0
# ->   writer: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD dbSize=464 dbOrigSize=464 journal=in memory; waiting to be killed, no COMMIT
# ->   writer alive: file 464 pages (464 before), old pages changed 455, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=no
# ->   checker: journal_mode=delete synchronous=2 page_count=464
# ->   checker: integrity_check: ok
# ->   checker: 100000 rows: 1303 old, 98697 new
# ->   checker: rows whose v does not match their key: 0
# ->   after check: file 464 pages (464 before), old pages changed 455, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   journal file on disk after check=no
# -> OFF, update workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 464 pages (464 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer: journal_mode=off synchronous=2 cache_size=10 pages
# ->   writer: UPDATE t SET v='new-'||substr(v,5), rc=0
# ->   writer: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD dbSize=464 dbOrigSize=464 journal=not open; waiting to be killed, no COMMIT
# ->   writer alive: file 464 pages (464 before), old pages changed 455, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=no
# ->   checker: journal_mode=delete synchronous=2 page_count=464
# ->   checker: integrity_check: ok
# ->   checker: 100000 rows: 1303 old, 98697 new
# ->   checker: rows whose v does not match their key: 0
# ->   after check: file 464 pages (464 before), old pages changed 455, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   journal file on disk after check=no
# -> DELETE, update workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 464 pages (464 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer: journal_mode=delete synchronous=2 cache_size=10 pages
# ->   writer: UPDATE t SET v='new-'||substr(v,5), rc=0
# ->   writer: pages spilled=455 dirty in cache=7 eState=WRITER_DBMOD dbSize=464 dbOrigSize=464 journal=file; waiting to be killed, no COMMIT
# ->   writer alive: file 464 pages (464 before), old pages changed 455, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=yes (1959480 bytes)
# ->   checker: journal_mode=delete synchronous=2 page_count=464
# ->   checker: integrity_check: ok
# ->   checker: 100000 rows: 100000 old, 0 new
# ->   checker: rows whose v does not match their key: 0
# ->   after check: file 464 pages (464 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 464, version-valid-for 2
# ->   journal file on disk after check=no
# -> MEMORY, insert workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 468 pages (468 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer: journal_mode=memory synchronous=2 cache_size=10 pages
# ->   writer: 100000 INSERTs of odd keys 1..199999, rc=0
# ->   writer: pages spilled=932 dirty in cache=9 eState=WRITER_DBMOD dbSize=932 dbOrigSize=468 journal=in memory; waiting to be killed, no COMMIT
# ->   writer alive: file 929 pages (468 before), old pages changed 463, pages appended 461; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=no
# ->   checker: journal_mode=delete synchronous=2 page_count=468
# ->   checker: integrity_check line 1: *** in database main ***
# ->   checker: integrity_check line 2: Tree 2 page 463 cell 339: invalid page number 811
# ->   checker: integrity_check lines=462
# ->   checker:        1 x "*** in database main ***"
# ->   checker:      343 x "Tree # page # cell #: invalid page number #"
# ->   checker:        1 x "Tree # page # cell #: Rowid # out of order"
# ->   checker:      117 x "Page #: never used"
# ->   checker: error 11: database disk image is malformed
# ->   checker: rows whose v does not match their key: error 11: database disk image is malformed
# ->   after check: file 929 pages (468 before), old pages changed 463, pages appended 461; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   journal file on disk after check=no
# -> OFF, insert workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 468 pages (468 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer: journal_mode=off synchronous=2 cache_size=10 pages
# ->   writer: 100000 INSERTs of odd keys 1..199999, rc=0
# ->   writer: pages spilled=930 dirty in cache=9 eState=WRITER_DBMOD dbSize=932 dbOrigSize=468 journal=not open; waiting to be killed, no COMMIT
# ->   writer alive: file 928 pages (468 before), old pages changed 464, pages appended 460; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=no
# ->   checker: journal_mode=delete synchronous=2 page_count=468
# ->   checker: integrity_check line 1: *** in database main ***
# ->   checker: integrity_check line 2: Tree 2 page 463 cell 339: invalid page number 811
# ->   checker: integrity_check lines=462
# ->   checker:        1 x "*** in database main ***"
# ->   checker:      343 x "Tree # page # cell #: invalid page number #"
# ->   checker:        1 x "Tree # page # cell #: Rowid # out of order"
# ->   checker:      117 x "Page #: never used"
# ->   checker: error 11: database disk image is malformed
# ->   checker: rows whose v does not match their key: error 11: database disk image is malformed
# ->   after check: file 928 pages (468 before), old pages changed 464, pages appended 460; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   journal file on disk after check=no
# -> MEMORY vs OFF, insert workload: files left by the killed writers (929 and 928 pages) differ in 2 pages: 1 within the in-header size 468, 1 above it
# ->   page 466: MEMORY table leaf (as before BEGIN), OFF table leaf (changed); integrity_check reaches it: MEMORY no (never used), OFF no (never used)
# ->   page 929: MEMORY table leaf (appended), OFF not in file; above 468, integrity_check never reads it
# ->   checker integrity_check text, MEMORY vs OFF: identical line for line (462 and 462 lines)
# -> DELETE, insert workload:
# ->   before BEGIN: 100000 rows, all old
# ->   before BEGIN: file 468 pages (468 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer: journal_mode=delete synchronous=2 cache_size=10 pages
# ->   writer: 100000 INSERTs of odd keys 1..199999, rc=0
# ->   writer: pages spilled=932 dirty in cache=9 eState=WRITER_DBMOD dbSize=932 dbOrigSize=468 journal=file; waiting to be killed, no COMMIT
# ->   writer alive: file 929 pages (468 before), old pages changed 463, pages appended 461; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   writer killed: signal 9; journal file on disk=yes (2036224 bytes)
# ->   checker: journal_mode=delete synchronous=2 page_count=468
# ->   checker: integrity_check: ok
# ->   checker: 100000 rows: 100000 old (even keys), 0 new (odd keys)
# ->   checker: rows whose v does not match their key: 0
# ->   after check: file 468 pages (468 before), old pages changed 0, pages appended 0; page 1 header: change counter 2, in-header size 468, version-valid-for 2
# ->   journal file on disk after check=no
```

</details>

Từng kết quả trong Output:

- **`update`: transaction ghi dở mà `integrity_check` vẫn báo `ok`.** Writer spill 455 page như ở mục 5.1. Sau khi writer chết, `MEMORY` và `OFF` không để lại journal nào. Process kiểm tra thấy 1303 row cũ và 98697 row mới, giống `ROLLBACK` ở `OFF` có spill. Không row nào bị ghi dở: giá trị của mỗi row vẫn khớp key của nó. `DELETE` để lại journal 1959480 byte, cùng kích thước với ca `DELETE` có spill ở mục 5.1. Process kiểm tra rollback từ journal đó và thấy 100000 row cũ.
- **`insert`: file lớn ra nhưng header vẫn ghi kích thước cũ.** Writer có `dbSize=932` page, so với `dbOrigSize=468` lúc bắt đầu. Khi writer còn sống, file đã có 929 page, gồm 468 page cũ và 461 page mới. 3 page mới còn lại chỉ nằm trong cache. Số lần spill 932 lớn hơn số page đã ghi, vì một page có thể bị spill, đọc lại, sửa tiếp rồi spill lần nữa. Page 1 trên đĩa vẫn ghi kích thước 468. Btree ghi kích thước mới vào bản trong cache của page 1 mỗi lần cấp page ([`btree.c` dòng 6800](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6800)). Nhưng btree giữ page 1 suốt transaction ([dòng 3493-3502](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3493-L3502)), và cache chỉ spill page không ai giữ ([`pcache.c` dòng 463-469](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L463-L469)). Page 1 vì vậy không bao giờ bị spill trước `COMMIT`.
- **`insert`: process kiểm tra chỉ thấy 468 page.** Kích thước trong header khác 0, và change counter bằng version-valid-for, nên theo quy tắc ở mục 4.3, btree tin kích thước này hơn kích thước file. `page_count` bằng 468, và 461 page mới không thấy được. Chương trình chạy `integrity_check(1000000)`, vì giới hạn mặc định là 100 lỗi ([`pragma.c` dòng 1666-1667](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L1666-L1667), [dòng 1718](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L1718)). 343 dòng `invalid page number` là con trỏ tới page có số lớn hơn 468 ([`btree.c` dòng 10673-10674](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10673-L10674)). 117 dòng `never used` là page trong 468 page đầu mà không cây nào còn trỏ tới ([dòng 11267-11269](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11267-L11269)). Thêm một dòng `Rowid out of order` ([dòng 10986](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10986)) và dòng đầu `*** in database main ***`, tổng là $1 + 343 + 1 + 117 = 462$ dòng. Truy vấn trả lỗi 11, tức `SQLITE_CORRUPT`.
- **`OFF` lệch vài page so với `MEMORY`.** Ở `OFF`, file có 928 page và số lần spill là 930. Hai file mà writer bị giết để lại khác nhau đúng 2 page. Page 466, trong 468 page đầu, ở `MEMORY` vẫn như trước `BEGIN`, còn ở `OFF` đã đổi. Page 929, trên 468, chỉ có trong file của `MEMORY`. Một nguyên nhân có thể là thứ tự spill. Ở `MEMORY`, page đã ghi vào journal mang cờ `NEED_SYNC` ([`pager.c` dòng 6060](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6060)), và cache ưu tiên spill page không có cờ này ([`pcache.c` dòng 463-466](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c#L463-L466)). Ở `OFF` không page nào có cờ. Lab không lần theo thứ tự spill, nên nguyên nhân này chưa được kiểm.
- **Kết quả kiểm tra của hai mode giống hệt nhau, tới từng dòng `integrity_check`.** `integrity_check` chỉ đọc page mà một cây hay freelist, danh sách page đã giải phóng ([storage.md mục 10](../../storage/storage.md#10-bốn-loại-page)), trỏ tới, và chỉ khi số page không vượt kích thước trong header, 468 ([`btree.c` dòng 10672-10682](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10672-L10682), [dòng 10894-10897](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10894-L10897), [dòng 11181](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11181)). Page 929 nằm trên 468, nên không bao giờ được đọc. Ở cả hai mode, không gì trỏ tới page 466, nên nó chỉ hiện trong một dòng `never used`. Mọi page được đọc đều giống nhau từng byte, nên kết quả giống nhau.
- **`DELETE` khôi phục cả `insert`.** Journal chứa bản gốc của các page cũ đã đổi. Page mới, có số lớn hơn `dbOrigSize`, không được ghi vào journal ([`pager.c` dòng 6139-6151](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c#L6139-L6151)). Rollback bỏ chúng bằng cách cắt file về 468 page, kích thước ghi trong header journal (mục 4.2). Process kiểm tra thấy file 468 page, `integrity_check` báo `ok`, và chỉ có 100000 key chẵn.

> `MEMORY` chỉ bảo vệ `ROLLBACK` trong cùng process. Khi process chết, nó không hơn gì `OFF`, và `integrity_check` không phát hiện được transaction ghi dở. Chỉ dùng hai mode này cho database dựng lại được từ nguồn khác ([recovery.md mục 5.2](../recovery.md#52-journal-mode-cho-hash-cache-theo-từng-scan)).

## 6. Sai lầm thường gặp

- **Xoá file `-journal` cho gọn sau crash.** Journal còn magic là bản gốc duy nhất của các page mà transaction bị ngắt đã ghi đè. Xoá nó thì database giữ transaction ghi dở (mục 4.1).
- **Chép riêng file database khi có transaction đang chạy.** Sau spill, hay trong lúc commit ghi file database, file database chứa page chưa commit, còn bản gốc nằm trong journal (mục 2.2, 2.4). Bản chép không kèm journal mang cả nội dung cũ lẫn mới, như ca 2 của mục 4.1. [Tài liệu howtocorrupt, mục 1.2](https://www.sqlite.org/howtocorrupt.html#_backup_or_restore_while_a_transaction_is_active) nêu cách chép an toàn: `VACUUM INTO`, backup API, hay chép khi không có transaction nào đang chạy, kèm cả `-journal` nếu transaction trước bị ngắt.
- **Tin rằng `PRAGMA journal_mode=OFF` đã có hiệu lực.** Khi defensive bật, như mặc định của CLI, pragma chỉ trả mode hiện tại mà không báo lỗi (mục 5.2). Luôn đọc giá trị pragma trả về.
- **Dùng `OFF` mà vẫn dựa vào `ROLLBACK` hay `SAVEPOINT`.** `ROLLBACK` chỉ huỷ được page chưa spill, còn `ROLLBACK TO` không làm gì. Cả hai đều trả `SQLITE_OK` (mục 5.1).
- **Dùng `MEMORY` cho dữ liệu phải sống qua crash.** Journal trong RAM mất cùng process. Crash giữa transaction để lại transaction ghi dở hay database hỏng, như `OFF` (mục 5.3).
- **Mở database vừa crash bằng connection chỉ đọc.** Connection chỉ đọc không rollback được hot journal, nên trả `SQLITE_READONLY_ROLLBACK` (776) cho tới khi một connection ghi được file mở database (mục 4.1).
- **Dùng `integrity_check` để kết luận database không mất gì.** Transaction ghi dở mà mỗi page vẫn hợp lệ thì `integrity_check` báo `ok` (mục 5.1, 5.3). Byte hỏng trong journal nằm ngoài 20 byte mà checksum lấy mẫu cũng đi thẳng vào database mà `integrity_check` không thấy (mục 4.3).

## 7. Tóm tắt nhanh (cheat sheet)

- **Header journal** chiếm một sector, 512 byte khi có PSOW: magic `d9d505f920a163d7`, `nRec`, nonce, số page ban đầu, sector size, page size. **Record** dài page size cộng 8: số page, bản gốc, checksum.
- **Checksum của record** bằng nonce cộng các byte ở offset $s - 200$, $s - 400$, ..., với $s$ là page size. Nó chỉ phủ 20 byte của page 4096 byte: bắt được record ghi dở và dữ liệu cũ còn sót, không bắt được byte hỏng ngoài 20 byte đó.
- **Commit `DELETE` + `FULL`**: ghi record, sync journal và thư mục, ghi magic cùng `nRec`, sync journal, ghi file database, sync file database, xoá journal. 4 lần sync, trung vị khoảng 3.7 ms một commit trên ZFS ở máy đo ([recovery.md mục 3.2](../recovery.md#32-thời-gian-một-commit)).
- **Điểm commit**: `unlink()` ở `DELETE`, `ftruncate()` ở `TRUNCATE`, lệnh ghi 28 byte 0 lên header ở `PERSIST`.
- **Spill**: lần spill đầu của transaction sync journal, và mọi lần spill chọn phải page còn mang `NEED_SYNC` cũng sync. Sau mỗi lần sync đó, pager mở một segment mới với nonce mới. Page mới thêm sau kích thước ban đầu không có record, rollback cắt file để bỏ chúng.
- **Hot journal** khi cả bốn điều kiện đúng: journal tồn tại và dài hơn 0, không process nào giữ RESERVED hay lock cao hơn, database lớn hơn 0 page, byte đầu của journal khác 0. Rollback chạy dưới EXCLUSIVE lock và đưa file về giống từng byte bản trước transaction. Connection chỉ đọc gặp hot journal thì trả `SQLITE_READONLY_ROLLBACK` (776).
- **Playback** dừng ở header hay record hỏng đầu tiên, vì phần ghi dở khi crash chỉ có thể là đuôi journal. Dừng như vậy vẫn được coi là thành công: file database được sync và journal bị xoá, nên không còn gì để thử lại.
- **`MEMORY`** rollback đúng trong process, nhưng crash giữa transaction thì như `OFF`. **`OFF`**: `ROLLBACK` chỉ huỷ page chưa spill, `ROLLBACK TO` không làm gì, và cả hai đều trả `SQLITE_OK`. Defensive biến `journal_mode=OFF` thành lệnh đọc mode mà không báo lỗi.

## 8. Nguồn tham khảo

- SQLite, *Atomic Commit In SQLite*, truy cập 2026-12-08, mục 3.8 về EXCLUSIVE lock trước khi ghi file database, mục 3.11 về xoá journal là điểm commit, mục 4.2 về hot journal, mục 5.2 về super-journal, mục 6.2 về dữ liệu rác trong journal. [sqlite.org](https://www.sqlite.org/atomiccommit.html)
- SQLite, *Database File Format*, truy cập 2026-12-08, mục 1.3.6 về file change counter, mục 1.3.7 về kích thước database trong header, mục 1.4 về lock-byte page, mục 3 về rollback journal. [sqlite.org](https://www.sqlite.org/fileformat2.html)
- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, mục `journal_mode`. [sqlite.org](https://www.sqlite.org/pragma.html)
- SQLite, *How To Corrupt An SQLite Database File*, truy cập 2026-12-08, mục 1.2 về sao lưu khi có transaction đang chạy, mục 1.3 về xoá hot journal. [sqlite.org](https://www.sqlite.org/howtocorrupt.html)
- SQLite, *File Locking And Concurrency In SQLite Version 3*, truy cập 2026-12-08, mục 3.0 về các mức lock. [sqlite.org](https://www.sqlite.org/lockingv3.html)
- SQLite, *Powersafe Overwrite*, truy cập 2026-12-08, về cờ PSOW và sector size của journal. [sqlite.org](https://www.sqlite.org/psow.html)
- SQLite, *Database Connection Configuration Options*, truy cập 2026-12-08, mục `SQLITE_DBCONFIG_DEFENSIVE`. [sqlite.org](https://www.sqlite.org/c3ref/c_dbconfig_defensive.html#sqlitedbconfigdefensive)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`pager.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pager.c): state machine của pager, ghi journal, commit, kết thúc journal, spill, hot journal, playback, `ROLLBACK` và savepoint.
  - [`os_unix.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os_unix.c) và [`os.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/os.h): byte lock trên file database, lock `fcntl`, sync thư mục, kiểm tra hot journal.
  - [`memjournal.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/memjournal.c): journal trong RAM.
  - [`pcache.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache.c) và [`pcache1.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c): chọn page để spill, ngưỡng `n90pct` của page bị ghim.
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c): kích thước database trong header, page 1 và page gốc bị giữ trong transaction, kết thúc transaction sau `ROLLBACK`, `integrity_check`.
  - [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c): EXCLUSIVE lock trước commit.
  - [`pragma.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c), [`main.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/main.c) và [`shell.c.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in): `journal_mode=OFF` khi defensive bật, giới hạn của `integrity_check`, các lần CLI đọc file lúc mở.
  - [`sqlite.h.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqlite.h.in): mã kết quả.
