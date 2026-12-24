# B-tree (SQLite)

> Note này đọc sau [storage.md](../storage/storage.md), phần page, cell, record và varint. Ở đây các page ghép thành cây: tìm một khoá đọc những page nào, chèn và xoá giữ cây cân bằng ra sao, và cây hỏng thì lộ ra ở đâu.
>
> Điều đáng ngạc nhiên nhất: chèn khoá ngẫu nhiên vẫn giữ page lá đầy khoảng 89%. B-tree trong sách tách page tràn thành hai page, mỗi page đầy khoảng một nửa ngay sau lần tách. SQLite thì chia lại cell của page tràn và hai page anh em, và chỉ thêm page thứ tư khi ba page không còn đủ chỗ (mục 6.4 và mục 7).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, Intel Core Ultra 7 165H, gcc 11.4, Python 3.10 và strace. `sqlite3` là CLI 3.53.4 dựng từ tag `version-3.53.4` bằng `./configure --enable-dbstat --disable-tcl && make sqlite3`. `sqlite3-trace` dựng từ cùng amalgamation 3.53.4, bật các dòng TRACE của `btree.c`, với các tuỳ chọn ở mục 6.2. Lab ở mục 7.4 cho thấy hai CLI tạo ra file giống hệt nhau. Lệnh trong note gọi hai CLI này theo tên, nên cần đặt chúng vào PATH. Page dài 4096 byte nếu không ghi khác. Code MDD là bản chép nguyên văn trong [`../storage/code/mdd/`](../storage/code/mdd/).

## 1. Ý chính cần nắm

> Mỗi bảng và mỗi index của SQLite là một B-tree riêng trong cùng một file, nhận diện bằng số page gốc. Bảng có rowid giữ row ở page lá, còn page nhánh chỉ giữ rowid để chỉ đường. Index và bảng `WITHOUT ROWID` giữ cả record ở mọi tầng. Mọi page lá nằm cùng độ sâu, vì cây chỉ cao thêm hay thấp đi ở page gốc. Chèn giữ page gần đầy bằng cách chia lại cell giữa tối đa ba page anh em. Xoá chỉ cân bằng page còn chưa tới một phần ba đầy.

- **Là gì**: cây mà mỗi node là một page. Page nhánh giữ các khoá chia (divider) và số page con, page lá giữ dữ liệu.
- **Để làm gì**: tìm, chèn hay xoá một khoá chỉ đọc một page ở mỗi tầng. Bảng 1 triệu row sâu 3 tầng, nên tìm một rowid đọc 3 page (mục 5.1).
- **Vì sao cần hiểu**: thứ tự chèn quyết định page lá đầy 99%, 89% hay chỉ 51%, và tạo index trước hay sau khi nạp chênh khoảng 5 lần thời gian (mục 7). Kiểu bảng quyết định một lần tra đi một cây hay hai cây (mục 5.2 và mục 10). Lúc đọc, SQLite không so khoá, nên cây hỏng có thể trả kết quả sai mà không báo lỗi (mục 9).

## 2. Một file, nhiều B-tree

Mỗi bảng và mỗi index có một B-tree riêng. Số page gốc của cây nằm ở cột `rootpage` của `sqlite_schema`. SQLite có hai loại B-tree. [Đặc tả](https://www.sqlite.org/fileformat2.html#b_tree_pages) viết: *"Table b-trees" use a 64-bit signed integer key and store all data in the leaves. "Index b-trees" use arbitrary keys and store no data at all.*

<div align="center">

| Đối tượng | Loại cây | Khoá | Dữ liệu |
|:---|:---|:---|:---|
| Bảng có rowid | Table B-tree | Rowid, số nguyên 64 bit có dấu | Chỉ ở page lá |
| Index | Index B-tree | Record: các cột được index, rồi rowid | Không có phần dữ liệu riêng |
| Bảng `WITHOUT ROWID` | Index B-tree | Record: các cột primary key, rồi các cột còn lại | Không có phần dữ liệu riêng |

</div>

Hàng cuối theo [đặc tả](https://www.sqlite.org/fileformat2.html#representation_of_without_rowid_tables): cả row nằm trong khoá, nên bảng `WITHOUT ROWID` là một index B-tree mang toàn bộ row. Tài liệu về `WITHOUT ROWID` mô tả bảng có rowid như sau: *"rowid tables are implemented as B\*-Trees where all content is stored in the leaves of the tree"* ([WITHOUT ROWID](https://www.sqlite.org/withoutrowid.html#when_to_use_without_rowid)). Sách về cơ sở dữ liệu thường gọi kiểu cây giữ dữ liệu ở page lá này là B+tree.

Byte đầu tiên của page cho biết page thuộc loại cây nào, và là page lá hay page nhánh. Chương trình dưới đây tạo bốn đối tượng trong một file: bảng `a` khai `id INTEGER PRIMARY KEY`, bảng `b` khai `id INT PRIMARY KEY`, index `a_v` và bảng `w` kiểu `WITHOUT ROWID`. Nó in `sqlite_schema`, rồi byte flag của từng page gốc khi mỗi bảng có 3 row và khi có 3000 row. Cuối cùng nó chèn rowid 10 và 20 vào hai bảng `a` và `b`. Cột `pagetype` lấy từ [`dbstat`](https://www.sqlite.org/dbstat.html), bảng ảo của SQLite mà mỗi row mô tả một page của một cây. Row đó gồm số page, loại page (`leaf` hay `internal`), số cell, số byte trống và đường đi từ page gốc (`path`). Các lab sau đếm page và cell bằng bảng này.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# One database file holds one B-tree per table and per index. The flag byte at
# the start of each root page tells the tree kind and whether the page is a leaf.
# Defaults: page_size 4096, journal_mode delete. Run with PATH set to the SQLite build:
#   bash tree_kinds.sh
set -e

sqlite3 kinds.db "
CREATE TABLE a(id INTEGER PRIMARY KEY, v TEXT);
CREATE TABLE b(id INT PRIMARY KEY, v TEXT);
CREATE INDEX a_v ON a(v);
CREATE TABLE w(k TEXT PRIMARY KEY, v TEXT) WITHOUT ROWID;"

echo "== sqlite_schema: every table and index has its own root page"
sqlite3 -header kinds.db "SELECT type, name, tbl_name, rootpage FROM sqlite_schema"

# Flag byte of page p: page 1 starts its B-tree header at offset 100 (after the
# file header), every other page at offset (p-1)*page_size.
page_size=$(sqlite3 kinds.db "PRAGMA page_size")
flag_of() {
  local p=$1 off
  if [ "$p" -eq 1 ]; then off=100; else off=$(( (p - 1) * page_size )); fi
  od -An -tu1 -j "$off" -N1 kinds.db | tr -d ' '
}

trees="sqlite_schema a b sqlite_autoindex_b_1 a_v w"
snapshot() {
  for t in $trees; do
    if [ "$t" = sqlite_schema ]; then root=1
    else root=$(sqlite3 kinds.db "SELECT rootpage FROM sqlite_schema WHERE name='$t'"); fi
    f=$(flag_of "$root")
    kind=$(sqlite3 kinds.db "SELECT pagetype FROM dbstat WHERE name='$t' AND path='/'")
    printf '%s %s 0x%02x %s %s\n' "$t" "$root" "$f" "$f" "$kind"
  done
}

# A few rows: every root still fits on one page, so each root is a leaf.
sqlite3 kinds.db "
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<3)
INSERT INTO a SELECT i, printf('%08x', (i*2654435761)%4294967291) FROM n;
INSERT INTO b SELECT id, v FROM a;
INSERT INTO w SELECT v, id FROM a;"
snapshot > small.txt

# 3000 rows per table: every root splits and becomes an interior page.
sqlite3 kinds.db "
WITH RECURSIVE n(i) AS (SELECT 4 UNION ALL SELECT i+1 FROM n WHERE i<3000)
INSERT INTO a SELECT i, printf('%08x', (i*2654435761)%4294967291) FROM n;
INSERT INTO b SELECT id, v FROM a WHERE id>3;
INSERT INTO w SELECT v, id FROM a WHERE id>3;"
snapshot > big.txt

echo "== root flag bytes: 3 rows per table vs 3000 rows per table"
printf '%-20s %4s | %-4s %3s %-8s | %4s %-4s %3s %s\n' \
  tree root flag dec pagetype root flag dec pagetype
paste -d' ' small.txt big.txt | while read -r t r1 h1 d1 k1 t2 r2 h2 d2 k2; do
  printf '%-20s %4s | %-4s %3s %-8s | %4s %-4s %3s %s\n' \
    "$t" "$r1" "$h1" "$d1" "$k1" "$r2" "$h2" "$d2" "$k2"
done

echo "== flag bits: intkey=1 zerodata=2 leafdata=4 leaf=8"
for f in 13 5 10 2; do
  printf '0x%02x = %2d : intkey=%d zerodata=%d leafdata=%d leaf=%d\n' \
    "$f" "$f" $((f & 1)) $(((f >> 1) & 1)) $(((f >> 2) & 1)) $(((f >> 3) & 1))
done

echo "== rowid alias: INTEGER PRIMARY KEY vs INT PRIMARY KEY"
sqlite3 alias.db "
CREATE TABLE a(id INTEGER PRIMARY KEY, v TEXT);
CREATE TABLE b(id INT PRIMARY KEY, v TEXT);
INSERT INTO a VALUES (10,'x'), (20,'y');
INSERT INTO b VALUES (10,'x'), (20,'y');
SELECT 'a', rowid, id FROM a;
SELECT 'b', rowid, id FROM b;
SELECT 'indexes on b: ' || count(*) FROM sqlite_schema WHERE type='index' AND tbl_name='b';
SELECT 'indexes on a: ' || count(*) FROM sqlite_schema WHERE type='index' AND tbl_name='a';"
```

</details>

<details>
<summary>Output</summary>

```bash
bash tree_kinds.sh
# -> == sqlite_schema: every table and index has its own root page
# -> type|name|tbl_name|rootpage
# -> table|a|a|2
# -> table|b|b|3
# -> index|sqlite_autoindex_b_1|b|4
# -> index|a_v|a|5
# -> table|w|w|6
# -> == root flag bytes: 3 rows per table vs 3000 rows per table
# -> tree                 root | flag dec pagetype | root flag dec pagetype
# -> sqlite_schema           1 | 0x0d  13 leaf     |    1 0x0d  13 leaf
# -> a                       2 | 0x0d  13 leaf     |    2 0x05   5 internal
# -> b                       3 | 0x0d  13 leaf     |    3 0x05   5 internal
# -> sqlite_autoindex_b_1    4 | 0x0a  10 leaf     |    4 0x02   2 internal
# -> a_v                     5 | 0x0a  10 leaf     |    5 0x02   2 internal
# -> w                       6 | 0x0a  10 leaf     |    6 0x02   2 internal
# -> == flag bits: intkey=1 zerodata=2 leafdata=4 leaf=8
# -> 0x0d = 13 : intkey=1 zerodata=0 leafdata=1 leaf=1
# -> 0x05 =  5 : intkey=1 zerodata=0 leafdata=1 leaf=0
# -> 0x0a = 10 : intkey=0 zerodata=1 leafdata=0 leaf=1
# -> 0x02 =  2 : intkey=0 zerodata=1 leafdata=0 leaf=0
# -> == rowid alias: INTEGER PRIMARY KEY vs INT PRIMARY KEY
# -> a|10|10
# -> a|20|20
# -> b|1|10
# -> b|2|20
# -> indexes on b: 1
# -> indexes on a: 0
```

</details>

Output cho thấy bốn điều:

- **Mỗi đối tượng một page gốc.** Các page gốc 2 tới 6 được cấp theo thứ tự lệnh `CREATE`. Page 1 luôn là gốc của `sqlite_schema`, và byte flag của nó nằm ở offset 100 vì 100 byte đầu file là file header ([storage.md](../storage/storage.md) mục 3).
- **Byte flag nói loại page.** Byte này là tổ hợp bốn bit: intkey 1, zerodata 2, leafdata 4 và leaf 8 ([`btreeInt.h` dòng 252-259](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L252-L259)). Chỉ bốn giá trị hợp lệ: 13 và 5 là page lá và page nhánh của table B-tree, 10 và 2 là của index B-tree ([`btree.c` dòng 2020-2027](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2020-L2027)). Giá trị khác làm page bị coi là hỏng (mục 9.3).
- **Page gốc không đổi số.** Với 3 row, page gốc cũng là page lá duy nhất, flag 13 hay 10. Với 3000 row, page gốc thành page nhánh, flag 5 hay 2, nhưng cột `root` vẫn giữ nguyên. Cây cao thêm bằng cách chép nội dung page gốc xuống một page con mới, còn page gốc ở yên tại chỗ (mục 6.5).
- **Chỉ đúng tên kiểu `INTEGER` mới là alias của rowid.** Ở bảng `a`, rowid 10 và 20 chính là `id`. Ở bảng `b`, rowid 1 và 2 do SQLite tự cấp, còn `id` là một cột thường kèm một unique index (`indexes on b: 1`).

Quy tắc ở điểm cuối nằm trong [tài liệu CREATE TABLE](https://www.sqlite.org/lang_createtable.html#rowids_and_the_integer_primary_key): *"A PRIMARY KEY column only becomes an integer primary key if the declared type name is exactly "INTEGER""*. Tài liệu đó còn một ngoại lệ: `INTEGER PRIMARY KEY DESC` cũng không phải alias. Cột alias nằm trong record dưới dạng NULL, còn giá trị thật là khoá của table B-tree ([đặc tả](https://www.sqlite.org/fileformat2.html#representation_of_sql_tables)). Bảng `w` không có autoindex, vì chính nó là một index B-tree xếp theo primary key.

## 3. Page nhánh và fanout

Page nhánh chia khoảng khoá của nó thành các khoảng con, mỗi khoảng là một page con. Mục này mổ một page nhánh của table B-tree tới từng byte. Sau đó nó tính một page lá và một page nhánh chứa được bao nhiêu cell, và từ đó cây sâu bao nhiêu tầng.

### 3.1. Page nhánh của table B-tree

Một page nhánh có $N$ khoá chia và $N + 1$ page con. SQLite ghép mỗi khoá với page con nằm bên trái nó thành một cell: 4 byte số page con, rồi khoá dạng varint ([đặc tả, Cell Format](https://www.sqlite.org/fileformat2.html#cellformat)). Đặc tả quy định khoảng khoá của từng page con: *"For any key X, pointers to the left of a X refer to b-tree pages on which all keys are less than or equal to X. Pointers to the right of X refer to pages where all keys are greater than X"*.

Page con phải nhất chứa các khoá lớn hơn khoá chia cuối cùng, nên không có khoá nào để ghép thành cell. SQLite đặt số page của nó vào 4 byte cuối page header. Vì vậy header của page nhánh dài 12 byte, còn header của page lá chỉ 8 byte. [Đặc tả](https://www.sqlite.org/fileformat2.html#b_tree_pages) viết: *"The four-byte page number at offset 8 is the right-most pointer. This value appears in the header of interior b-tree pages only and is omitted from all other pages"*.

Hình dưới lấy page gốc thật của bảng 1000 row `(i, i)`, đặt các byte trên đĩa cạnh cách đọc chúng như một node B-tree:

<p align="center">
  <img src="images/interior_page.svg" alt="Page 2 trên đĩa gồm header 12 byte, trong đó 4 byte cuối là số page con phải nhất, page 5, rồi hai con trỏ cell và hai cell (page 4, rowid 842) và (page 3, rowid 434). Đọc như một node B-tree: page 3, khoá 434, page 4, khoá 842, page 5, ứng với rowid 1 tới 434, 435 tới 842 và 843 tới 1000">
</p>

Chương trình dưới đây dựng bảng đó, in các byte của page 2 và 8 byte đầu của page lá 3. Một bộ parse nhỏ bằng Python giải mã từng trường của page 2, rồi in khoảng rowid của ba page lá.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Bytes of the interior root page of a small table B-tree, decoded field by field,
# and the rowid ranges of its three leaf children.
# Defaults: page_size 4096, journal_mode delete. Run with PATH set to the SQLite build:
#   bash interior_page.sh
set -e

sqlite3 bt.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, i FROM n;"

echo "== page 2 (root): header + cell pointer array, then the last 12 bytes"
xxd -s 4096 -l 16 bt.db
xxd -s $((2 * 4096 - 12)) -l 12 bt.db
echo "== page 3 (leaf): first 8 bytes"
xxd -s $((2 * 4096)) -l 8 bt.db

python3 - <<'PY'
page_size = 4096

def page(pgno):
    with open("bt.db", "rb") as f:
        f.seek((pgno - 1) * page_size)
        return f.read(page_size)

def be(b):
    return int.from_bytes(b, "big")

def hexs(b):
    return " ".join("%02x" % x for x in b)

def varint(buf, off):
    v = 0
    for i in range(9):
        x = buf[off + i]
        if i == 8:
            return (v << 8) | x, 9
        v = (v << 7) | (x & 0x7f)
        if x < 0x80:
            return v, i + 1

print("== page 2 decoded")
pg = page(2)
fields = [("flag", 0, 1), ("first_freeblock", 1, 2), ("cell_count", 3, 2),
          ("content_start", 5, 2), ("frag_bytes", 7, 1), ("right_child", 8, 4)]
for name, off, n in fields:
    raw = pg[off:off + n]
    print("%-15s off=%-2d len=%d raw=%-11s value=%d" % (name, off, n, hexs(raw), be(raw)))

ncell = be(pg[3:5])
children = []
keys = []
for i in range(ncell):
    p_off = 12 + 2 * i
    ptr = be(pg[p_off:p_off + 2])
    child = be(pg[ptr:ptr + 4])
    key, klen = varint(pg, ptr + 4)
    kb = pg[ptr + 4:ptr + 4 + klen]
    if klen == 1:
        how = "%d" % kb[0]
    else:
        how = "%d*128+%d" % (kb[0] & 0x7f, kb[1])
    print("cell %d: pointer at off=%d raw=%s = %d" % (i, p_off, hexs(pg[p_off:p_off + 2]), ptr))
    print("        child raw=%s = page %d; rowid varint raw=%s = %s = %d"
          % (hexs(pg[ptr:ptr + 4]), child, hexs(kb), how, key))
    children.append(child)
    keys.append(key)
children.append(be(pg[8:12]))

print("== leaf children in key order")
for i, c in enumerate(children):
    lp = page(c)
    n = be(lp[3:5])
    rowids = []
    for j in (0, n - 1):
        ptr = be(lp[8 + 2 * j:10 + 2 * j])
        _, plen = varint(lp, ptr)
        rowid, _ = varint(lp, ptr + plen)
        rowids.append(rowid)
    if i < len(keys):
        rule = "rowid <= %d (key of cell %d)" % (keys[i], i)
    else:
        rule = "rowid > %d (right-most child)" % keys[-1]
    print("page %d: flag=0x%02x ncell=%d content_start=%d rowid %d..%d  %s"
          % (c, lp[0], n, be(lp[5:7]), rowids[0], rowids[1], rule))
PY

echo "== dbstat cross-check"
sqlite3 bt.db "SELECT pageno, pagetype, ncell FROM dbstat WHERE name='t' ORDER BY pageno"
```

</details>

<details>
<summary>Output</summary>

```bash
bash interior_page.sh
# -> == page 2 (root): header + cell pointer array, then the last 12 bytes
# -> 00001000: 0500 0000 020f f400 0000 0005 0ffa 0ff4  ................
# -> 00001ff4: 0000 0004 864a 0000 0003 8332            .....J.....2
# -> == page 3 (leaf): first 8 bytes
# -> 00002000: 0d00 0001 b203 6f00                      ......o.
# -> == page 2 decoded
# -> flag            off=0  len=1 raw=05          value=5
# -> first_freeblock off=1  len=2 raw=00 00       value=0
# -> cell_count      off=3  len=2 raw=00 02       value=2
# -> content_start   off=5  len=2 raw=0f f4       value=4084
# -> frag_bytes      off=7  len=1 raw=00          value=0
# -> right_child     off=8  len=4 raw=00 00 00 05 value=5
# -> cell 0: pointer at off=12 raw=0f fa = 4090
# ->         child raw=00 00 00 03 = page 3; rowid varint raw=83 32 = 3*128+50 = 434
# -> cell 1: pointer at off=14 raw=0f f4 = 4084
# ->         child raw=00 00 00 04 = page 4; rowid varint raw=86 4a = 6*128+74 = 842
# -> == leaf children in key order
# -> page 3: flag=0x0d ncell=434 content_start=879 rowid 1..434  rowid <= 434 (key of cell 0)
# -> page 4: flag=0x0d ncell=408 content_start=832 rowid 435..842  rowid <= 842 (key of cell 1)
# -> page 5: flag=0x0d ncell=158 content_start=2832 rowid 843..1000  rowid > 842 (right-most child)
# -> == dbstat cross-check
# -> 2|internal|2
# -> 3|leaf|434
# -> 4|leaf|408
# -> 5|leaf|158
```

</details>

SQLite đọc cây qua cursor, con trỏ của SQLite vào một cây. Cursor nhớ page gốc, page đang đứng, vị trí cell trên page đó, và ngăn xếp các page cha đã đi qua (mục 5.1). Bảng dưới gom các trường của page 2, kèm lúc SQLite kiểm trường đó. Cột cuối dùng năm thời điểm kiểm của mục 9.1: khi nạp page, khi cursor đi xuống page con, khi cursor về page gốc, trước khi sửa page, và chỉ trong `PRAGMA integrity_check`.

<div align="center">

| Offset | Byte | Giá trị | Nghĩa | SQLite kiểm |
|---:|:---|:---|:---|:---|
| 0 | `05` | 5 | Flag: page nhánh của table B-tree | Khi nạp page: 2, 5, 10 hay 13. Khi về page gốc: đúng loại cây |
| 1 | `0000` | 0 | Freeblock đầu tiên, 0 là không có | Trước khi sửa: freeblock tăng dần, nằm trong page |
| 3 | `0002` | 2 | Số cell | Khi nạp page: không quá 681 |
| 5 | `0ff4` | 4084 | Đầu vùng nội dung cell | Trước khi sửa: sau mảng con trỏ, trong page |
| 7 | `00` | 0 | Số byte phân mảnh (fragment) | Trước khi sửa: tổng chỗ trống không vượt page |
| 8 | `0000 0005` | 5 | Page con phải nhất | Khi đi xuống: page con có cell, cùng loại cây |
| 12 | `0ffa` | 4090 | Con trỏ tới cell 0 | Khi nạp page, chỉ khi bật `cell_size_check` |
| 14 | `0ff4` | 4084 | Con trỏ tới cell 1 | Khi nạp page, chỉ khi bật `cell_size_check` |
| 4084 | `0000 0004 864a` | 4, 842 | Cell 1: page con 4, khoá 842 | `integrity_check`: khoá nằm trong khoảng của cha |
| 4090 | `0000 0003 8332` | 3, 434 | Cell 0: page con 3, khoá 434 | `integrity_check`: như trên |

</div>

Các kiểm tra trong bảng nằm ở sáu chỗ trong `btree.c`:

- Flag được `decodeFlags()` kiểm ở mỗi lần `btreeInitPage()` nạp page ([dòng 2234-2236](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2234-L2236)).
- Số cell không được vượt `MX_CELL` ([dòng 2247-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2247-L2250)). Với page 4096 byte, giới hạn là $\lfloor (4096 - 8) / 6 \rfloor = 681$ ([`btreeInt.h` dòng 229](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L229)).
- Con trỏ cell chỉ được `btreeCellSizeCheck()` kiểm khi bật `PRAGMA cell_size_check` ([dòng 2174-2206](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2174-L2206)).
- Page con được `moveToChild()` kiểm: phải có ít nhất một cell và cùng loại table hay index với cây ([dòng 5469-5475](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5469-L5475)).
- Page gốc được `moveToRoot()` kiểm: phải cùng loại table hay index với cursor ([dòng 5598-5611](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5598-L5611)).
- Freeblock, đầu vùng nội dung và tổng chỗ trống được `btreeComputeFreeSpace()` kiểm ([dòng 2128-2168](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2128-L2168)). Hàm này chỉ chạy khi chèn, xoá hay cân bằng một page, và trong `integrity_check`, không chạy khi chỉ đọc.

Mục 9.1 gom các phép kiểm này theo thời điểm. Mục 9.3 cho mỗi phép kiểm một ca lỗi chạy thật.

Khoá của cell là varint ([storage.md](../storage/storage.md) mục 7). Byte `83` có bit cao bằng 1 nên varint còn byte sau, và 7 bit thấp của nó là 3. Byte `32` có bit cao bằng 0 nên kết thúc varint. Khoá là $3 \cdot 128 + 50 = 434$. Cell 0 nằm ở 4090, cao hơn cell 1 ở 4084, vì vùng nội dung mọc từ cuối page lên và cell 0 được ghi trước. Mảng con trỏ thì luôn xếp theo khoá. [Đặc tả](https://www.sqlite.org/fileformat2.html#b_tree_pages) viết: *"The cell pointers are arranged in key order with left-most cell (the cell with the smallest key) first"*.

Page lá 3 có header 8 byte `0d00 0001 b203 6f00`: flag 13, không có freeblock, 434 cell, vùng nội dung bắt đầu ở 879. Header không có số page con phải nhất, cũng không có con trỏ tới page lá kế bên. Duyệt tuần tự vì thế phải leo lại page cha (mục 5.3). Ba page lá giữ đúng khoảng mà khoá chia quy định: page 3 giữ rowid tới 434, page 4 giữ 435 tới 842, page 5 giữ phần lớn hơn 842.

### 3.2. Sức chứa của page lá

Page 3 chứa 434 row, page 4 chứa 408 row. Hai con số này tính được từ định dạng cell. Cell của page lá trong table B-tree gồm varint độ dài payload, varint rowid, rồi record ([storage.md](../storage/storage.md) mục 5). Mỗi cell còn tốn 2 byte con trỏ. Page lá có 4096 - 8 = 4088 byte cho cell và con trỏ, vì file không dành byte dự trữ (reserved) nào ở cuối page ([đặc tả](https://www.sqlite.org/fileformat2.html#usable_size)).

Record của row `(i, i)` gồm header 3 byte và phần thân của `v`. Header gồm byte độ dài header, serial type 0 của cột alias lưu dạng NULL, và serial type của `v` ([storage.md](../storage/storage.md) mục 6). Kích thước cell vì vậy chỉ có ba mức:

<div align="center">

| Rowid | Varint rowid (byte) | Serial type của `v` | Record (byte) | Cell (byte) | Cell và con trỏ (byte) |
|:---|---:|:---|---:|---:|---:|
| 1 | 1 | 9: hằng số 1, không có thân | 3 | 5 | 7 |
| 2 tới 127 | 1 | 1: số nguyên 1 byte | 4 | 6 | 8 |
| 128 tới 1000 | 2 | 2: số nguyên 2 byte | 5 | 8 | 10 |

</div>

Serial type 9 chỉ có từ schema format 4, và byte 44-47 của file header cho biết format đó ([đặc tả](https://www.sqlite.org/fileformat2.html#schema_format_number): *"Format 4 also adds two new boolean record type values (serial types 8 and 9)"*). Chương trình dưới đây xếp từng row vào page theo bảng trên, cho tới khi row kế tiếp không vừa. Nó so dự đoán với `dbstat`, rồi nạp lại bằng `sqlite3-trace` để thấy page được tách ở đâu.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why leaf pages of t hold 434, 408 and 158 rows: predict each page from the cell
# format, compare with dbstat, and show the split path in the TRACE build.
# Defaults: page_size 4096, journal_mode delete. Run with PATH set to the SQLite build:
#   bash leaf_fill.sh
set -e

sql="CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, i FROM n;"
sqlite3 bt.db "$sql"

echo "== dbstat for t"
sqlite3 -header bt.db "SELECT pageno, pagetype, ncell, payload, unused
  FROM dbstat WHERE name='t' ORDER BY pageno"
sqlite3 -separator ' ' bt.db "SELECT pageno, ncell, payload, unused FROM dbstat
  WHERE name='t' AND pagetype='leaf' ORDER BY pageno" > leaf_stat.txt

echo "== header"
echo "PRAGMA page_size = $(sqlite3 bt.db 'PRAGMA page_size')"
echo "reserved bytes (header byte 20) = $(od -An -tu1 -j 20 -N1 bt.db | tr -d ' ')"
echo "schema format (header bytes 44..47) = $((16#$(xxd -s 44 -l 4 -p bt.db)))"

python3 - <<'PY'
with open("bt.db", "rb") as f:
    hdr = f.read(100)
page_size = int.from_bytes(hdr[16:18], "big")
reserved = hdr[20]
schema_format = int.from_bytes(hdr[44:48], "big")
usable = page_size - reserved
leaf_room = usable - 8

def varint_len(n):
    k = 1
    while n >= 128 and k < 9:
        n >>= 7
        k += 1
    return k

def int_serial(v):
    if v in (0, 1) and schema_format >= 4:
        return 8 + v, 0
    for st, nb in ((1, 1), (2, 2), (3, 3), (4, 4), (5, 6), (6, 8)):
        if -(1 << (8 * nb - 1)) <= v < (1 << (8 * nb - 1)):
            return st, nb

def cell_size(rowid, v):
    st, body = int_serial(v)
    hdr_len = 1 + varint_len(0) + varint_len(st)
    record = hdr_len + body
    return varint_len(record) + varint_len(rowid) + record, st, record

print("== cell size per row class (plus 2-byte pointer each)")
classes = {}
for i in range(1, 1001):
    sz, st, rec = cell_size(i, i)
    key = (varint_len(i), st, rec, sz)
    lo, hi = classes.get(key, (i, i))
    classes[key] = (min(lo, i), max(hi, i))
for (rl, st, rec, sz), (lo, hi) in sorted(classes.items(), key=lambda x: x[1]):
    print("rowid %4d..%4d: rowid varint %d B, v serial type %d, record %d B, cell %d B"
          % (lo, hi, rl, st, rec, sz))

print("== predicted leaf pages (room per leaf = %d - 8 = %d bytes)" % (usable, leaf_room))
pages = []
cur = None
for i in range(1, 1001):
    need = cell_size(i, i)[0] + 2
    if cur is None or cur["used"] + need > leaf_room:
        cur = {"first": i, "last": i, "rows": 0, "used": 0, "payload": 0}
        pages.append(cur)
    cur["last"] = i
    cur["rows"] += 1
    cur["used"] += need
    cur["payload"] += cell_size(i, i)[2]

stat = [tuple(map(int, line.split())) for line in open("leaf_stat.txt")]
for p, (pgno, ncell, payload, unused) in zip(pages, stat):
    free = leaf_room - p["used"]
    pred = (p["rows"], p["payload"], free)
    ok = "match" if pred == (ncell, payload, unused) else "MISMATCH"
    print("page %d: rowid %d..%d" % (pgno, p["first"], p["last"]))
    print("  predicted rows=%d payload=%d used=%d free=%d" % (p["rows"], p["payload"], p["used"], free))
    print("  dbstat    ncell=%d payload=%d unused=%d: %s" % (ncell, payload, unused, ok))

dividers = [4 + varint_len(p["last"]) for p in pages[:-1]]
root_free = usable - 12 - 2 * len(dividers) - sum(dividers)
print("root: %d - 12 header - 2*%d pointers - (%s) cells = %d unused"
      % (usable, len(dividers), "+".join(map(str, dividers)), root_free))
PY

echo "== split path (TRACE build, rows of table root 2 only)"
sqlite3-trace tr.db "$sql" | grep -E '^(ALLOCATE|BALANCE)|table=2 nkey=(434|435|842|843) '
```

</details>

<details>
<summary>Output</summary>

```bash
bash leaf_fill.sh
# -> == dbstat for t
# -> pageno|pagetype|ncell|payload|unused
# -> 2|internal|2|0|4068
# -> 3|leaf|434|2042|3
# -> 4|leaf|408|2040|8
# -> 5|leaf|158|790|2508
# -> == header
# -> PRAGMA page_size = 4096
# -> reserved bytes (header byte 20) = 0
# -> schema format (header bytes 44..47) = 4
# -> == cell size per row class (plus 2-byte pointer each)
# -> rowid    1..   1: rowid varint 1 B, v serial type 9, record 3 B, cell 5 B
# -> rowid    2.. 127: rowid varint 1 B, v serial type 1, record 4 B, cell 6 B
# -> rowid  128..1000: rowid varint 2 B, v serial type 2, record 5 B, cell 8 B
# -> == predicted leaf pages (room per leaf = 4096 - 8 = 4088 bytes)
# -> page 3: rowid 1..434
# ->   predicted rows=434 payload=2042 used=4085 free=3
# ->   dbstat    ncell=434 payload=2042 unused=3: match
# -> page 4: rowid 435..842
# ->   predicted rows=408 payload=2040 used=4080 free=8
# ->   dbstat    ncell=408 payload=2040 unused=8: match
# -> page 5: rowid 843..1000
# ->   predicted rows=158 payload=790 used=1580 free=2508
# ->   dbstat    ncell=158 payload=790 unused=2508: match
# -> root: 4096 - 12 header - 2*2 pointers - (6+6) cells = 4068 unused
# -> == split path (TRACE build, rows of table root 2 only)
# -> ALLOCATE: 2 from end of file
# -> INSERT: table=2 nkey=434 ndata=5 page=2 new entry
# -> INSERT: table=2 nkey=435 ndata=5 page=2 new entry
# -> ALLOCATE: 3 from end of file
# -> BALANCE: copy root 2 into 3
# -> ALLOCATE: 4 from end of file
# -> INSERT: table=2 nkey=842 ndata=5 page=4 new entry
# -> INSERT: table=2 nkey=843 ndata=5 page=4 new entry
# -> ALLOCATE: 5 from end of file
```

</details>

Page 3 dùng $7 + 126 \cdot 8 + 307 \cdot 10 = 4085$ byte và còn 3 byte, trong khi row 435 cần 10 byte. Page 4 dùng $408 \cdot 10 = 4080$ byte và còn 8 byte, cũng không đủ cho row 843. Page 5 nhận 158 row còn lại. Cột `unused` của `dbstat` khớp dự đoán tới từng byte.

Page đầy tới row cuối cùng vừa vì hai quy tắc. Khi chèn, cell được ghi vào page nếu cell cộng 2 byte con trỏ không vượt chỗ trống (mục 6.1). Khi page lá phải nhất tràn lúc rowid tăng dần, `balance_quick()` để nguyên page đầy và mở một page mới chỉ chứa row vừa chèn (mục 6.3). TRACE cho thấy đúng hai bước đó. Row 435 làm page gốc tràn, và `copy root 2 into 3` chép page gốc xuống page 3 (mục 6.5). Rồi `ALLOCATE: 4` mở page mới mà không có dòng `BALANCE:` nào. Row 843 lặp lại cách tách đó với page 5.

### 3.3. Sức chứa của page nhánh

Mỗi page con tốn một cell, gồm 4 byte số page và varint khoá, cộng 2 byte con trỏ. Page nhánh còn 4096 - 12 = 4084 byte sau header. Page con phải nhất nằm trong header nên không tốn cell, và số con tối đa bằng số cell tối đa cộng 1. Độ dài varint của rowid quyết định phần còn lại ([đặc tả](https://www.sqlite.org/fileformat2.html#varint)). Mỗi byte trong 8 byte đầu của varint mang 7 bit, nên rowid tới 127 cần 1 byte, tới 16383 cần 2 byte.

Chương trình dưới đây tính số con tối đa cho từng độ dài varint. Rồi nó lấp một page gốc thật bằng rowid 2 byte cho tới khi page đó tràn.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Maximum number of children of a table interior page, by rowid varint length,
# and one check against a real root page with 2-byte rowids.
# Defaults: page_size 4096, journal_mode delete. Run with PATH set to the SQLite build:
#   bash interior_fanout.sh
set -e

python3 - <<'PY'
page_size = 4096
reserved = 0
usable = page_size - reserved
room = usable - 12
print("usable = %d - %d = %d; room after 12-byte interior header = %d" % (page_size, reserved, usable, room))
print("varint  rowid range                                    bytes/child  max cells  max children  leftover")
ranges = {1: (0, 2**7 - 1), 2: (2**7, 2**14 - 1), 3: (2**14, 2**21 - 1),
          4: (2**21, 2**28 - 1), 9: (2**56, 2**63 - 1)}
for n, (lo, hi) in ranges.items():
    per = 4 + n + 2
    cells = room // per
    span = "%d..%d" % (lo, hi)
    if n == 9:
        span += " or <0"
    print("%d B     %-46s 4+%d+2 = %-3d  %-9d  %-12d  %d" % (n, span, n, per, cells, cells + 1, room - cells * per))
PY

# One row per leaf: a 2100-byte row fits a 4088-byte leaf alone, two do not.
# Rowids 128.. have 2-byte varints, so every divider cell on the root is 4+2 bytes.
sqlite3 fan.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v BLOB)"
check() {
  sqlite3 fan.db "
WITH RECURSIVE n(i) AS (SELECT $1 UNION ALL SELECT i+1 FROM n WHERE i<$2)
INSERT INTO t SELECT i, zeroblob(2100) FROM n;
SELECT 'rows=' || (SELECT count(*) FROM t) || ' max rowid=' || (SELECT max(id) FROM t)
  || ': root ncell=' || ncell || ' children=' || (ncell + 1) || ' unused=' || unused
  || ' depth=' || (SELECT max(length(path) - length(replace(path, '/', ''))) FROM dbstat WHERE name='t')
  FROM dbstat WHERE name='t' AND path='/';"
}
echo "== real root page, 2-byte rowids"
check 128 638
sqlite3 fan.db "SELECT 'leaf pages=' || count(*) || ' ncell min..max=' || min(ncell) || '..' || max(ncell)
  || ' payload per row=' || max(payload) FROM dbstat WHERE name='t' AND pagetype='leaf'"
check 639 639
sqlite3 fan.db "SELECT 'interior ' || path || ' page ' || pageno || ': ncell=' || ncell
  FROM dbstat WHERE name='t' AND pagetype='internal' ORDER BY path"
```

</details>

<details>
<summary>Output</summary>

```bash
bash interior_fanout.sh
# -> usable = 4096 - 0 = 4096; room after 12-byte interior header = 4084
# -> varint  rowid range                                    bytes/child  max cells  max children  leftover
# -> 1 B     0..127                                         4+1+2 = 7    583        584           3
# -> 2 B     128..16383                                     4+2+2 = 8    510        511           4
# -> 3 B     16384..2097151                                 4+3+2 = 9    453        454           7
# -> 4 B     2097152..268435455                             4+4+2 = 10   408        409           4
# -> 9 B     72057594037927936..9223372036854775807 or <0   4+9+2 = 15   272        273           4
# -> == real root page, 2-byte rowids
# -> rows=511 max rowid=638: root ncell=510 children=511 unused=4 depth=2
# -> leaf pages=511 ncell min..max=1..1 payload per row=2104
# -> rows=512 max rowid=639: root ncell=1 children=2 unused=4076 depth=3
# -> interior / page 2: ncell=1
# -> interior /000/ page 515: ncell=255
# -> interior /001/ page 516: ncell=255
```

</details>

Page gốc thật chứa đúng 511 con với rowid 2 byte, như bảng tính trước, và còn 4 byte trống. Lab dùng row 2104 byte, nên mỗi page lá chỉ chứa một row và mỗi row thêm một con cho page gốc. Page con thứ 512 cần thêm một cell 8 byte nên page gốc tràn. Cây cao thêm một tầng: 511 khoá chia thành hai page nhánh 255 cell, cộng 1 khoá ở page gốc (mục 6.4). Bảng 1 triệu row ở mục 3.4 dùng rowid 3 byte, tức từ 16384 tới 2097151, nên page nhánh của nó có tối đa 454 con.

### 3.4. Độ sâu và fanout

Fanout là số con trung bình của một page nhánh. Mọi page trừ page gốc có đúng một page cha. Vì vậy với $L$ page lá và $I$ page nhánh, fanout là:

$$f = \frac{L + I - 1}{I}$$

Độ sâu $d$, tính cả tầng lá, xấp xỉ $1 + \lceil \log_{f} L \rceil$. Chương trình dưới đây đo hai loại cây ở 1000 tới 1 triệu row. Loại thứ nhất là bảng rowid với row nhỏ `(i, i)`. Loại thứ hai là index trên khoá 32 byte giả ngẫu nhiên `sha3(i, 256)`, tạo sau khi nạp. Độ sâu là số dấu `/` lớn nhất trong cột `path` của `dbstat` ([dbstat](https://www.sqlite.org/dbstat.html#the_path_column_of_the_dbstat_virtual_table)).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Depth and fanout of a rowid table and of an index on 32-byte keys,
# from 10^3 to 10^6 rows. Defaults: page_size 4096, journal_mode delete,
# auto_vacuum none. Rows come from generate_series (built into the CLI).
# Run with PATH set to the SQLite build:
#   bash depth_table.sh
set -e

measure() {  # $1 = db file, $2 = tree name, $3 = N
  sqlite3 "$1" "
    WITH p AS (
      SELECT pagetype, length(path) - length(replace(path, '/', '')) AS d
      FROM dbstat WHERE name = '$2'),
    s AS (
      SELECT sum(pagetype = 'leaf') AS leaf,
             sum(pagetype = 'internal') AS interior,
             max(d) AS depth,
             min(CASE WHEN pagetype = 'leaf' THEN d END) AS leaf_min,
             max(CASE WHEN pagetype = 'leaf' THEN d END) AS leaf_max
      FROM p),
    f AS (SELECT *, (leaf + interior - 1) * 1.0 / interior AS fanout FROM s)
    SELECT printf('%8d  %-4s %6d %8d %5d %4d-%-4d %7.1f %8d',
                  $3, '$2', leaf, interior, depth, leaf_min, leaf_max,
                  fanout, 1 + ceil(ln(leaf) / ln(fanout)))
    FROM f;"
}

printf '%8s  %-4s %6s %8s %5s %9s %7s %8s\n' \
  N tree leaf interior depth leaf_dep fanout formula
for n in 1000 10000 100000 1000000; do
  sqlite3 "t_$n.db" "
    CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
    INSERT INTO t SELECT value, value FROM generate_series(1, $n);"
  sqlite3 "k_$n.db" "
    CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
    INSERT INTO k SELECT value, sha3(value, 256) FROM generate_series(1, $n);
    CREATE INDEX k_h ON k(h);"
  measure "t_$n.db" t "$n"
  measure "k_$n.db" k_h "$n"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash depth_table.sh
# ->        N  tree   leaf interior depth  leaf_dep  fanout  formula
# ->     1000  t         3        1     2    2-2        3.0        2
# ->     1000  k_h      10        1     2    2-2       10.0        2
# ->    10000  t        25        1     2    2-2       25.0        2
# ->    10000  k_h      98        3     3    3-3       33.3        3
# ->   100000  t       282        1     2    2-2      282.0        2
# ->   100000  k_h     991       12     3    3-3       83.5        3
# ->  1000000  t      2930        8     3    3-3      367.1        3
# ->  1000000  k_h   10001      113     4    4-4       89.5        4
```

</details>

Ở 1 triệu row, bảng sâu 3 tầng với 367.1 con mỗi page nhánh. Con số này tính trung bình cả page gốc, vốn chỉ có 7 con. Bảy page nhánh tầng 2 có trung bình 418.6 con (lab ngay sau). Khác bảng, cell nhánh của index chứa nguyên record của entry, không chỉ một rowid (mục 4.2). Với khoá 32 byte, index vì thế chỉ có 89.5 con mỗi page nhánh và cần tới 4 tầng. Công thức cho đúng độ sâu đo được ở cả 8 dòng. Cột `leaf_dep` cho thấy mọi page lá của một cây nằm cùng độ sâu.

Hình dưới vẽ bảng 1 triệu row: tìm một rowid đi qua đúng ba page, page gốc, một page nhánh và một page lá.

<p align="center">
  <img src="images/tree_shape.svg" alt="B+tree ba tầng của bảng rowid 1 triệu row: một page gốc, bảy page nhánh và 2930 page lá. Đường tìm một rowid đi qua đúng ba page">
</p>

Chương trình dưới đây đọc bảng đó theo từng tầng, rồi tính số cell tối đa của page nhánh và page lá khi mọi rowid dài 3 byte.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The 1M-row rowid table level by level from dbstat: the root, the level-2
# interior pages and the leaves, then the most cells an interior page and
# a leaf can hold when every rowid takes 3 varint bytes.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash levels.sh
set -e
sqlite3 t.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
INSERT INTO t SELECT value, value FROM generate_series(1, 1000000);"

echo "== tree from dbstat"
sqlite3 t.db "
  SELECT printf('root     page %4d  cells %3d  children %3d',
                pageno, ncell, ncell + 1)
  FROM dbstat WHERE name = 't' AND path = '/';
  SELECT printf('level 2  page %4d  cells %3d  children %3d  path %s',
                pageno, ncell, ncell + 1, path)
  FROM dbstat WHERE name = 't' AND pagetype = 'internal' AND path <> '/'
  ORDER BY path;
  SELECT printf('level 2  children sum %d  avg %.1f',
                sum(ncell + 1), avg(ncell + 1))
  FROM dbstat WHERE name = 't' AND pagetype = 'internal' AND path <> '/';
  SELECT printf('leaves   %d pages  rows min %d max %d avg %.1f',
                count(*), min(ncell), max(ncell), avg(ncell))
  FROM dbstat WHERE name = 't' AND pagetype = 'leaf';
  SELECT printf('leaves   %d pages hold %d rows (most common)', count(*), ncell)
  FROM dbstat WHERE name = 't' AND pagetype = 'leaf'
  GROUP BY ncell ORDER BY count(*) DESC LIMIT 1;"

echo "== max cells per page for rowids of 3 varint bytes"
usable=$((4096 - 12))
cell=$((4 + 3 + 2))
echo "interior: usable $usable / (child 4 + rowid 3 + pointer 2 = $cell)" \
     "= $((usable / cell)) cells"
usable=$((4096 - 8))
cell=$((1 + 3 + 6 + 2))
echo "leaf:     usable $usable / (size 1 + rowid 3 + record 6 + pointer 2 = $cell)" \
     "= $((usable / cell)) cells"
```

</details>

<details>
<summary>Output</summary>

```bash
bash levels.sh
# -> == tree from dbstat
# -> root     page    2  cells   6  children   7
# -> level 2  page  463  cells 402  children 403  path /000/
# -> level 2  page  464  cells 397  children 398  path /001/
# -> level 2  page  919  cells 397  children 398  path /002/
# -> level 2  page 1374  cells 397  children 398  path /003/
# -> level 2  page 1773  cells 443  children 444  path /004/
# -> level 2  page 2172  cells 443  children 444  path /005/
# -> level 2  page 2571  cells 444  children 445  path /006/
# -> level 2  children sum 2930  avg 418.6
# -> leaves   2930 pages  rows min 18 max 434 avg 341.3
# -> leaves   2844 pages hold 340 rows (most common)
# -> == max cells per page for rowids of 3 varint bytes
# -> interior: usable 4084 / (child 4 + rowid 3 + pointer 2 = 9) = 453 cells
# -> leaf:     usable 4088 / (size 1 + rowid 3 + record 6 + pointer 2 = 12) = 340 cells
```

</details>

Page gốc có 6 cell, tức 7 con. Bảy page nhánh tầng 2 có 398 tới 445 con, trung bình 418.6, chưa tới mức tối đa 454. Page lá thì gần đầy hẳn: 2844 trong 2930 page lá chứa đúng 340 row, mức tối đa với cell 12 byte. Hai tầng đầy khác nhau vì khi rowid tăng dần, page lá được tách bằng `balance_quick()`, còn page nhánh bằng `balance_nonroot()` (mục 6). Mục 7.4 giải thích số cell của từng page nhánh.

Cell nhánh của index thì dài hơn nhiều. Chương trình dưới đây đo index 1 triệu khoá theo từng tầng, và tính số cell tối đa từ kích thước cell:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Fanout of an index on 32-byte keys, 1M rows: per-level cell counts, the
# interior cell size from dbstat and the maximum cells per page it allows.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash index_fanout.sh
set -e
sqlite3 k.db "
  CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
  INSERT INTO k SELECT value, sha3(value, 256) FROM generate_series(1, 1000000);
  CREATE INDEX k_h ON k(h);"

sqlite3 k.db "
  SELECT printf('%-5s %-8s %5s %6s %3s %3s %9s %11s',
                'level', 'type', 'pages', 'cells', 'min', 'max',
                'avg_cells', 'avg_payload');
  SELECT printf('%-5d %-8s %5d %6d %3d %3d %9.1f %11.2f',
                level, pagetype, count(*), sum(ncell), min(ncell),
                max(ncell), avg(ncell), sum(payload) * 1.0 / sum(ncell))
  FROM (SELECT length(path) - length(replace(path, '/', '')) AS level, *
        FROM dbstat WHERE name = 'k_h')
  GROUP BY level, pagetype ORDER BY level;
  SELECT printf('keys in leaf + interior cells: %d', sum(ncell))
  FROM dbstat WHERE name = 'k_h';
  SELECT printf('record size over all rows: header 3 + blob 32 + rowid %.3f = %.3f',
                avg(n), 35 + avg(n))
  FROM (SELECT CASE WHEN id < 128 THEN 1 WHEN id < 32768 THEN 2 ELSE 3 END AS n
        FROM k);"

payload=$(sqlite3 k.db "
  SELECT sum(payload) * 1.0 / sum(ncell) FROM dbstat
  WHERE name = 'k_h' AND pagetype = 'internal';")
python3 - "$payload" <<'PY'
import sys
payload = float(sys.argv[1])
cell = 4 + 1 + payload + 2
max_cells = int((4096 - 12) // cell)
print(f"interior cell: child 4 + size 1 + payload {payload:.2f} + pointer 2"
      f" = {cell:.2f} bytes")
print(f"interior max: 4084 // {cell:.2f} = {max_cells} cells,"
      f" {max_cells + 1} children")
leaf = 1 + payload + 2
print(f"leaf max:     4088 // (size 1 + payload + pointer 2 = {leaf:.2f})"
      f" = {int(4088 // leaf)} cells")
PY
sqlite3 k.db "
  SELECT printf('measured children per interior page: %.1f',
                (sum(pagetype = 'leaf') + sum(pagetype = 'internal') - 1) * 1.0
                / sum(pagetype = 'internal'))
  FROM dbstat WHERE name = 'k_h';"
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_fanout.sh
# -> level type     pages  cells min max avg_cells avg_payload
# -> 1     internal     1      1   1   1       1.0       38.00
# -> 2     internal     2    108  18  90      54.0       37.99
# -> 3     internal   110   9891  81  90      89.9       37.97
# -> 4     leaf     10001 990000   1  99      99.0       37.97
# -> keys in leaf + interior cells: 1000000
# -> record size over all rows: header 3 + blob 32 + rowid 2.967 = 37.967
# -> interior cell: child 4 + size 1 + payload 37.97 + pointer 2 = 44.97 bytes
# -> interior max: 4084 // 44.97 = 90 cells, 91 children
# -> leaf max:     4088 // (size 1 + payload + pointer 2 = 40.97) = 99 cells
# -> measured children per interior page: 89.5
```

</details>

Một cell nhánh của index tốn 44.97 byte kể cả con trỏ, nên page nhánh chứa tối đa 90 cell, tức 91 con. Page nhánh tầng 3 đạt trung bình 89.9 cell, gần đầy hẳn, vì `CREATE INDEX` nạp khoá đã sắp xếp với cờ bulk load (mục 7.2).

## 4. Index trên cột thường

Index trên một cột thường là một B-tree riêng, có đúng một entry cho mỗi row của bảng. Theo [đặc tả](https://www.sqlite.org/fileformat2.html#representation_of_sql_indices), khoá của index là một record: *"The key to an index b-tree is a record composed of the columns that are being indexed followed by the key of the corresponding table row"*. Với bảng có rowid, khoá của row là rowid. Với bảng `WITHOUT ROWID`, phần đuôi là các cột primary key, trừ cột đã có trong index ([đặc tả](https://www.sqlite.org/fileformat2.html#suppression_of_redundant_columns_in_without_rowid_secondary_indexes_), [`build.c` dòng 4274-4296](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L4274-L4296)). Index không chép các cột còn lại. Muốn đọc chúng, SQLite dùng rowid ở cuối entry để tìm row trong bảng (mục 5.2).

Ví dụ của mục này là bảng 1000 row `t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER)`. Row thứ $i$ có `name` gồm chữ `user` và 4 chữ số của $(7919 \cdot i) \bmod 1000$, còn `v` bằng $10 \cdot i$. Vì 7919 nguyên tố cùng nhau với 1000, phép nhân với 7919 rồi lấy dư cho 1000 hoán vị các số 0 tới 999. Mỗi tên vì thế xuất hiện đúng một lần, và thứ tự tên bị xáo trộn so với rowid. Index `t_name` được tạo sau khi nạp dữ liệu.

Chương trình dưới đây in số page gốc, plan của một câu `ORDER BY name`, vài entry đầu và entry cuối của index theo thứ tự, và các row mà chúng trỏ tới.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Entries of the index t_name next to the rows of table t.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash index_entries.sh
sqlite3 ix.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
echo "-- schema: type|name|rootpage"
sqlite3 ix.db "SELECT type, name, rootpage FROM sqlite_schema;"
echo "-- plan of: SELECT name, id FROM t ORDER BY name"
sqlite3 ix.db "EXPLAIN QUERY PLAN SELECT name, id FROM t ORDER BY name;" \
  | grep -v '^QUERY PLAN'
echo "-- index t_name, first 4 entries: name|rowid"
sqlite3 ix.db "SELECT name, id FROM t ORDER BY name LIMIT 4;"
echo "-- index t_name, last entry: name|rowid"
sqlite3 ix.db "SELECT name, id FROM t ORDER BY name DESC LIMIT 1;"
echo "-- table t, rows by rowid: id|name|v"
sqlite3 ix.db "SELECT id, name, v FROM t WHERE id IN (1, 2, 3, 37, 358, 679, 1000);"
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_entries.sh
# -> -- schema: type|name|rootpage
# -> table|t|2
# -> index|t_name|8
# -> -- plan of: SELECT name, id FROM t ORDER BY name
# -> `--SCAN t USING COVERING INDEX t_name
# -> -- index t_name, first 4 entries: name|rowid
# -> user0000|1000
# -> user0001|679
# -> user0002|358
# -> user0003|37
# -> -- index t_name, last entry: name|rowid
# -> user0999|321
# -> -- table t, rows by rowid: id|name|v
# -> 1|user0919|10
# -> 2|user0838|20
# -> 3|user0757|30
# -> 37|user0003|370
# -> 358|user0002|3580
# -> 679|user0001|6790
# -> 1000|user0000|10000
```

</details>

Hình dưới đặt các entry đó cạnh các row mà chúng trỏ tới:

<p align="center">
  <img src="images/index_entries.svg" alt="Bên trái là index t_name với các entry (user0000, 1000), (user0001, 679), (user0002, 358), (user0003, 37), xếp theo name. Bên phải là bảng t, xếp theo rowid. Rowid trong mỗi entry trỏ về row 1000, 679, 358 và 37 của bảng. Entry không chứa cột v">
</p>

Plan của `SELECT name, id FROM t ORDER BY name` không có dòng `USE TEMP B-TREE FOR ORDER BY`. Row đi ra từ index đã theo thứ tự `name`, nên SQLite không phải sắp xếp. Plan ghi `COVERING INDEX` vì entry chứa cả `name` lẫn rowid, mà `id` chính là rowid.

### 4.1. Thứ tự entry

Hai entry được so sánh từng cột, từ trái sang phải. Cột đầu tiên khác nhau quyết định thứ tự ([đặc tả, Record Sort Order](https://www.sqlite.org/fileformat2.html#record_sort_order)). Trong một cột, đặc tả xếp giá trị theo kiểu như sau:

<div align="center">

| Kiểu giá trị | Vị trí |
|:---|:---|
| NULL | Đứng đầu |
| Số nguyên và số thực | Sau NULL, theo giá trị số, hai kiểu xếp lẫn với nhau |
| Text | Sau số, theo collation của cột |
| BLOB | Cuối cùng, theo `memcmp()` |

</div>

Code của quy tắc này là `sqlite3MemCompare()` ([`vdbeaux.c` dòng 4571-4577](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L4571-L4577)). Hàm so record là `sqlite3VdbeRecordCompareWithSkip()`. Nó so text bằng collation của cột trong index ([dòng 4855-4862](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L4855-L4862)), và đảo dấu kết quả của cột khai `DESC` ([dòng 4912-4921](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L4912-L4921)).

Hai entry cùng `name` được phân thứ tự bằng cột cuối, tức rowid. Rowid không trùng nhau, nên mọi entry của index đều khác nhau. Đặc tả viết: *"Because every row in the table has a unique row key, all keys in an index are unique"*.

Collation không nằm trong record mà nằm trong schema. Theo đặc tả, index mặc định dùng collation của cột, và `CREATE INDEX` đổi được nó bằng mệnh đề `COLLATE`. Chương trình dưới đây đặt 10 giá trị đủ kiểu vào một cột không khai kiểu. Rồi nó tạo hai index chỉ khác nhau ở collation: `BINARY` mặc định và `NOCASE`. Nó đọc entry thẳng từ page lá của từng index theo thứ tự con trỏ cell, và đối chiếu với thứ tự mà SQL đọc qua index.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Comparison rule of index entries: NULL < numbers < text < blob, text by
# the index collation, equal keys ordered by the trailing rowid. Same rows,
# two indexes that differ only in collation (BINARY vs NOCASE); the entries
# are read straight from each index leaf page in cell pointer order.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash collation_order.sh
sqlite3 m.db <<'SQL'
CREATE TABLE m(id INTEGER PRIMARY KEY, x);
INSERT INTO m(x) VALUES ('b'), ('B'), ('a'), (2), (10), (1.5), (NULL), (x'00'), ('A'), ('b');
CREATE INDEX m_bin ON m(x);
CREATE INDEX m_nocase ON m(x COLLATE NOCASE);
SQL
echo "-- schema: name|rootpage|sql"
sqlite3 m.db "SELECT name, rootpage, sql FROM sqlite_schema;"
roots=$(sqlite3 m.db "SELECT rootpage FROM sqlite_schema
                      WHERE name IN ('m_bin', 'm_nocase') ORDER BY name;")
python3 - $roots <<'PY'
import struct, sys
with open("m.db", "rb") as f:
    data = f.read()

def varint(buf, pos):
    val = 0
    for n in range(9):
        b = buf[pos + n]
        val = (val << 7) | (b & 0x7f)
        if b < 0x80:
            return val, pos + n + 1

def column(t, raw):
    if t == 0:
        return "null", "NULL"
    if t in (8, 9):
        return "integer", str(t - 8)
    if t <= 6:
        return "integer", str(int.from_bytes(raw, "big", signed=True))
    if t == 7:
        return "real", repr(struct.unpack(">d", raw)[0])
    if t % 2 == 0:
        return "blob", "X'%s'" % raw.hex().upper()
    return "text", "'%s'" % raw.decode()

def type_len(t):
    if t >= 12:
        return (t - 12) // 2 if t % 2 == 0 else (t - 13) // 2
    return [0, 1, 2, 3, 4, 6, 8, 8, 0, 0][t]

def leaf(pgno):
    page = data[(pgno - 1) * 4096:pgno * 4096]
    assert page[0] == 10
    rows = []
    for i in range(int.from_bytes(page[3:5], "big")):
        ptr = int.from_bytes(page[8 + 2 * i:10 + 2 * i], "big")
        size, pos = varint(page, ptr)
        cell = page[ptr:pos + size]
        hdr, p = varint(page, pos)
        types = []
        while p < pos + hdr:
            t, p = varint(page, p)
            types.append(t)
        vals = []
        for t in types:
            vals.append(column(t, page[p:p + type_len(t)]))
            p += type_len(t)
        rowid = int(vals[1][1])
        rows.append((rowid, vals[0][0], vals[0][1], cell))
    return rows

bin_rows, nocase_rows = leaf(int(sys.argv[1])), leaf(int(sys.argv[2]))
print("-- leaf entries in cell pointer order: id|typeof(x)|quote(x)")
print("pos  %-22s %s" % ("m_bin (BINARY)", "m_nocase (NOCASE)"))
for i, (a, b) in enumerate(zip(bin_rows, nocase_rows)):
    print("%3d  %-22s %s" % (i, "%d|%s|%s" % a[:3], "%d|%s|%s" % b[:3]))
with open("bin_ids.txt", "w") as f:
    f.write(",".join(str(r[0]) for r in bin_rows) + "\n")
with open("nocase_ids.txt", "w") as f:
    f.write(",".join(str(r[0]) for r in nocase_rows) + "\n")
print("-- leaf cell of row id 9 ('A') in each index")
cell_bin = [r[3] for r in bin_rows if r[0] == 9][0]
cell_nocase = [r[3] for r in nocase_rows if r[0] == 9][0]
print("m_bin:    %s" % cell_bin.hex(" "))
print("m_nocase: %s" % cell_nocase.hex(" "))
print("same bytes: %s" % ("yes" if cell_bin == cell_nocase else "no"))
PY
echo "-- SQL reads through each index, no temp B-tree for the ORDER BY"
sqlite3 m.db "EXPLAIN QUERY PLAN SELECT id FROM m ORDER BY x;" | grep -v '^QUERY PLAN'
sqlite3 m.db "EXPLAIN QUERY PLAN SELECT id FROM m ORDER BY x COLLATE NOCASE;" \
  | grep -v '^QUERY PLAN'
sql_bin=$(sqlite3 m.db "SELECT group_concat(id) FROM (SELECT id FROM m ORDER BY x);")
sql_nocase=$(sqlite3 m.db "SELECT group_concat(id)
                           FROM (SELECT id FROM m ORDER BY x COLLATE NOCASE);")
echo "m_bin    page order: $(cat bin_ids.txt)  SQL order: $sql_bin"
echo "m_nocase page order: $(cat nocase_ids.txt)  SQL order: $sql_nocase"
```

</details>

<details>
<summary>Output</summary>

```bash
bash collation_order.sh
# -> -- schema: name|rootpage|sql
# -> m|2|CREATE TABLE m(id INTEGER PRIMARY KEY, x)
# -> m_bin|3|CREATE INDEX m_bin ON m(x)
# -> m_nocase|4|CREATE INDEX m_nocase ON m(x COLLATE NOCASE)
# -> -- leaf entries in cell pointer order: id|typeof(x)|quote(x)
# -> pos  m_bin (BINARY)         m_nocase (NOCASE)
# ->   0  7|null|NULL            7|null|NULL
# ->   1  6|real|1.5             6|real|1.5
# ->   2  4|integer|2            4|integer|2
# ->   3  5|integer|10           5|integer|10
# ->   4  9|text|'A'             3|text|'a'
# ->   5  2|text|'B'             9|text|'A'
# ->   6  3|text|'a'             1|text|'b'
# ->   7  1|text|'b'             2|text|'B'
# ->   8  10|text|'b'            10|text|'b'
# ->   9  8|blob|X'00'           8|blob|X'00'
# -> -- leaf cell of row id 9 ('A') in each index
# -> m_bin:    05 03 0f 01 41 09
# -> m_nocase: 05 03 0f 01 41 09
# -> same bytes: yes
# -> -- SQL reads through each index, no temp B-tree for the ORDER BY
# -> `--SCAN m USING COVERING INDEX m_bin
# -> `--SCAN m USING COVERING INDEX m_nocase
# -> m_bin    page order: 7,6,4,5,9,2,3,1,10,8  SQL order: 7,6,4,5,9,2,3,1,10,8
# -> m_nocase page order: 7,6,4,5,3,9,1,2,10,8  SQL order: 7,6,4,5,3,9,1,2,10,8
```

</details>

Bốn vị trí đầu giống nhau ở hai index: NULL, rồi 1.5, 2 và 10 theo giá trị số, số thực xếp lẫn với số nguyên. BLOB `X'00'` đứng cuối. Chỉ các vị trí 4 tới 8, phần text, là khác:

- **`BINARY`** so từng byte: `'A'` là 0x41, `'B'` là 0x42, `'a'` là 0x61, `'b'` là 0x62. Hai row `'b'` bằng nhau, nên rowid 1 đứng trước rowid 10.
- **`NOCASE`** coi chữ hoa và chữ thường là một. `'a'` bằng `'A'`, nên rowid 3 đứng trước rowid 9. Ba row `'b'`, `'B'`, `'b'` bằng nhau và xếp theo rowid 1, 2, 10.

Cell của row 9 là `05 03 0f 01 41 09` ở cả hai index. Đó là payload 5 byte, header 3 byte, serial type 15 của text 1 byte, serial type 1 của số nguyên 1 byte, rồi `'A'` và rowid 9. Byte giống hệt nhau mà thứ tự khác nhau. Collation đi vào phép so qua schema của index, không qua record.

Thứ tự này có hai hệ quả. Đọc entry từ trái sang phải là đọc row theo thứ tự `name`, nên planner bỏ bước sắp xếp cho `ORDER BY name` ([query_planner.md](../query_planner/query_planner.md) mục 5). Đổi lại, mỗi lần chèn, xoá một row hay sửa `name`, SQLite phải sửa thêm cây này. Mục 7 đo cái giá đó khi nạp nhiều row.

### 4.2. Page của index

Index B-tree giữ entry ở mọi tầng. Record vừa là khoá vừa là toàn bộ nội dung, nên không có phần dữ liệu nào phải dồn xuống page lá. Entry ở page nhánh là entry thật, và không có mặt lần nữa ở page lá. Khoá ở page nhánh của bảng thì khác: đó chỉ là bản sao của rowid, còn row nằm ở page lá.

Chương trình dưới đây đếm page và cell của hai cây trong bảng ví dụ bằng `dbstat`:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Pages of the table tree t and the index tree t_name, read from dbstat.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash tree_pages.sh
sqlite3 ix.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
echo "-- every page: tree|pgno|type|cells|payload|unused"
sqlite3 ix.db "SELECT name, pageno, pagetype, ncell, payload, unused
               FROM dbstat WHERE name IN ('t', 't_name') ORDER BY pageno;"
echo "-- per tree: tree|leaf_pages|leaf_cells|interior_cells|all_cells"
sqlite3 ix.db "SELECT name,
                 sum(pagetype = 'leaf'),
                 sum(CASE WHEN pagetype = 'leaf' THEN ncell END),
                 sum(CASE WHEN pagetype = 'internal' THEN ncell END),
                 sum(ncell)
               FROM dbstat WHERE name IN ('t', 't_name') GROUP BY name;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash tree_pages.sh
# -> -- every page: tree|pgno|type|cells|payload|unused
# -> t|2|internal|4|0|4052
# -> t|3|leaf|222|3096|9
# -> t|4|leaf|215|3010|3
# -> t|5|leaf|215|3010|3
# -> t|6|leaf|215|3010|3
# -> t|7|leaf|133|1862|1561
# -> t_name|8|internal|3|39|4024
# -> t_name|9|leaf|257|3308|9
# -> t_name|10|leaf|257|3310|7
# -> t_name|11|leaf|256|3294|26
# -> t_name|12|leaf|227|2921|486
# -> -- per tree: tree|leaf_pages|leaf_cells|interior_cells|all_cells
# -> t|5|1000|4|1004
# -> t_name|4|997|3|1000
```

</details>

Ở bảng, cả 1000 row nằm ở page lá, còn 4 rowid ở page gốc chỉ để chỉ đường, tổng 1004 cell. Ở index, 997 entry ở page lá cộng 3 entry ở page gốc là vừa đủ 1000.

Chương trình dưới đây dump page gốc của index, page 8, rồi giải mã từng trường và ba cell:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Bytes of the index root page 8 (interior index page) and a parse of its
# header, cell pointers and the 3 cells.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash index_root.sh
sqlite3 ix.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
root=$(sqlite3 ix.db "SELECT rootpage FROM sqlite_schema WHERE name = 't_name';")
base=$(( (root - 1) * 4096 ))
echo "-- page $root: header (12 bytes) + 3 cell pointers, offsets inside the page"
xxd -s $base -l 18 -o $(( -base )) ix.db
content=$(( 0x$(xxd -s $(( base + 5 )) -l 2 -p ix.db) ))
echo "-- page $root: cell content area, bytes $content-4095 ($(( 4096 - content )) bytes)"
xxd -s $(( base + content )) -l $(( 4096 - content )) -o $(( -base )) ix.db
echo "-- parse"
python3 - "$root" <<'PY'
import sys
root = int(sys.argv[1])
with open("ix.db", "rb") as f:
    f.seek((root - 1) * 4096)
    page = f.read(4096)

def varint(buf, pos):
    val = 0
    for n in range(9):
        b = buf[pos + n]
        if n == 8:
            return (val << 8) | b, pos + 9
        val = (val << 7) | (b & 0x7f)
        if b < 0x80:
            return val, pos + n + 1

def type_name(t):
    if t >= 13 and t % 2 == 1:
        return "text of (%d-13)/2 = %d bytes" % (t, (t - 13) // 2)
    if t >= 12 and t % 2 == 0:
        return "blob of (%d-12)/2 = %d bytes" % (t, (t - 12) // 2)
    return {0: "NULL", 1: "1-byte int", 2: "2-byte int", 3: "3-byte int",
            4: "4-byte int", 6: "8-byte int", 7: "8-byte float",
            8: "int 0", 9: "int 1"}[t]

def type_len(t):
    if t >= 12:
        return (t - 12) // 2
    return [0, 1, 2, 3, 4, 6, 8, 8, 0, 0][t]

page_type = page[0]
first_free = int.from_bytes(page[1:3], "big")
n_cells = int.from_bytes(page[3:5], "big")
content = int.from_bytes(page[5:7], "big")
frag = page[7]
right = int.from_bytes(page[8:12], "big")
print("byte 0     page type     = 0x%02x (interior index page)" % page_type)
print("bytes 1-2  first freeblk = %d" % first_free)
print("bytes 3-4  cells         = %d" % n_cells)
print("bytes 5-6  content start = 0x%04x = %d" % (content, content))
print("byte 7     fragmented    = %d" % frag)
print("bytes 8-11 right child   = %d" % right)
for i in range(n_cells):
    ptr = int.from_bytes(page[12 + 2 * i:14 + 2 * i], "big")
    child = int.from_bytes(page[ptr:ptr + 4], "big")
    size, pos = varint(page, ptr + 4)
    start = pos
    hdr_size, pos = varint(page, pos)
    types = []
    while pos < start + hdr_size:
        t, pos = varint(page, pos)
        types.append(t)
    vals = []
    for t in types:
        raw = page[pos:pos + type_len(t)]
        pos += type_len(t)
        if t >= 13:
            vals.append(raw.decode())
        else:
            vals.append(int.from_bytes(raw, "big", signed=True))
    cell_len = pos - ptr
    print("cell %d at 0x%04x: child=%d payload=%d cell_len=%d" % (
        i, ptr, child, size, cell_len))
    print("  header size %d, serial types %s" % (hdr_size, types))
    for t in types:
        print("    %d = %s" % (t, type_name(t)))
    print("  key: name=%s rowid=%d" % (vals[0], vals[1]))
print("right-most child = %d" % right)
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_root.sh
# -> -- page 8: header (12 bytes) + 3 cell pointers, offsets inside the page
# -> 00000000: 0200 0000 030f ca00 0000 000c 0fee 0fdc  ................
# -> 00000010: 0fca                                     ..
# -> -- page 8: cell content area, bytes 4042-4095 (54 bytes)
# -> 00000fca: 0000 000b 0d03 1d02 7573 6572 3037 3732  ........user0772
# -> 00000fda: 00bc 0000 000a 0d03 1d02 7573 6572 3035  ..........user05
# -> 00000fea: 3135 02ad 0000 0009 0d03 1d02 7573 6572  15..........user
# -> 00000ffa: 3032 3537 01f7                           0257..
# -> -- parse
# -> byte 0     page type     = 0x02 (interior index page)
# -> bytes 1-2  first freeblk = 0
# -> bytes 3-4  cells         = 3
# -> bytes 5-6  content start = 0x0fca = 4042
# -> byte 7     fragmented    = 0
# -> bytes 8-11 right child   = 12
# -> cell 0 at 0x0fee: child=9 payload=13 cell_len=18
# ->   header size 3, serial types [29, 2]
# ->     29 = text of (29-13)/2 = 8 bytes
# ->     2 = 2-byte int
# ->   key: name=user0257 rowid=503
# -> cell 1 at 0x0fdc: child=10 payload=13 cell_len=18
# ->   header size 3, serial types [29, 2]
# ->     29 = text of (29-13)/2 = 8 bytes
# ->     2 = 2-byte int
# ->   key: name=user0515 rowid=685
# -> cell 2 at 0x0fca: child=11 payload=13 cell_len=18
# ->   header size 3, serial types [29, 2]
# ->     29 = text of (29-13)/2 = 8 bytes
# ->     2 = 2-byte int
# ->   key: name=user0772 rowid=188
# -> right-most child = 12
```

</details>

Cell nhánh của index là cell lá của index có thêm 4 byte page con ở đầu. Cell 0 gồm các trường sau:

<div align="center">

| Offset trong cell | Byte | Giá trị | Nghĩa |
|---:|:---|:---|:---|
| 0 | `0000 0009` | 9 | Page con bên trái |
| 4 | `0d` | 13 | Độ dài payload, varint |
| 5 | `03` | 3 | Độ dài header của record |
| 6 | `1d` | 29 | Serial type: text dài $(29 - 13) / 2 = 8$ byte |
| 7 | `02` | 2 | Serial type: số nguyên 2 byte |
| 8 | `7573 6572 3032 3537` | `user0257` | Cột `name` |
| 16 | `01f7` | 503 | Rowid |

</div>

Record có đúng format ở [storage.md](../storage/storage.md) mục 6. Header page giống page nhánh của bảng ở mục 3.1: flag 2, ba cell, page con phải nhất là page 12. Chương trình dưới đây đi hai cây theo thứ tự khoá, in khoảng khoá của từng page lá và các khoá chia nằm giữa chúng:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Walk both trees in key order from the raw pages: key range of every leaf
# page and the divider keys on the interior page between them. Then check
# that index dividers are stored only once (not on a leaf) while table
# dividers are copies of rowids that also live on a leaf.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash leaf_ranges.sh
sqlite3 ix.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
roots=$(sqlite3 ix.db "SELECT rootpage FROM sqlite_schema
                       WHERE name IN ('t', 't_name') ORDER BY type DESC;")
python3 - $roots <<'PY'
import sys
t_root, ix_root = int(sys.argv[1]), int(sys.argv[2])
with open("ix.db", "rb") as f:
    data = f.read()

def page_of(pgno):
    return data[(pgno - 1) * 4096:pgno * 4096]

def varint(buf, pos):
    val = 0
    for n in range(9):
        b = buf[pos + n]
        if n == 8:
            return (val << 8) | b, pos + 9
        val = (val << 7) | (b & 0x7f)
        if b < 0x80:
            return val, pos + n + 1

def record(buf, pos):
    start = pos
    hdr_size, pos = varint(buf, pos)
    types = []
    while pos < start + hdr_size:
        t, pos = varint(buf, pos)
        types.append(t)
    vals = []
    for t in types:
        if t >= 13:
            n = (t - 13) // 2
            vals.append(buf[pos:pos + n].decode())
        elif t in (8, 9):
            n = 0
            vals.append(t - 8)
        else:
            n = [0, 1, 2, 3, 4, 6, 8, 8, 0, 0][t]
            vals.append(int.from_bytes(buf[pos:pos + n], "big", signed=True))
        pos += n
    return vals

def cells(page):
    kind = page[0]
    hdr = 12 if kind in (2, 5) else 8
    n_cells = int.from_bytes(page[3:5], "big")
    for i in range(n_cells):
        ptr = int.from_bytes(page[hdr + 2 * i:hdr + 2 * i + 2], "big")
        if kind == 5:
            child = int.from_bytes(page[ptr:ptr + 4], "big")
            key, _ = varint(page, ptr + 4)
            yield child, key
        elif kind == 13:
            _, pos = varint(page, ptr)
            key, _ = varint(page, pos)
            yield None, key
        elif kind == 2:
            child = int.from_bytes(page[ptr:ptr + 4], "big")
            _, pos = varint(page, ptr + 4)
            yield child, tuple(record(page, pos))
        else:
            _, pos = varint(page, ptr)
            yield None, tuple(record(page, pos))

def walk(pgno, leaves, dividers):
    page = page_of(pgno)
    if page[0] in (10, 13):
        leaves.append((pgno, [key for _, key in cells(page)]))
        return
    for child, key in cells(page):
        walk(child, leaves, dividers)
        dividers.append((pgno, key, len(leaves)))
    walk(int.from_bytes(page[8:12], "big"), leaves, dividers)

def show(title, root, fmt):
    leaves, dividers = [], []
    walk(root, leaves, dividers)
    print("-- %s, root page %d, in key order" % (title, root))
    for i, (pgno, keys) in enumerate(leaves):
        print("leaf %2d: %s .. %s (%d)" % (pgno, fmt(keys[0]), fmt(keys[-1]),
                                         len(keys)))
        for d_pgno, key, after in dividers:
            if after == i + 1:
                print("  divider on page %d: %s" % (d_pgno, fmt(key)))
    return leaves, dividers

t_leaves, t_div = show("table t", t_root, str)
ix_leaves, ix_div = show("index t_name", ix_root, lambda k: "%s/%d" % k)

t_leaf_keys = {k for _, keys in t_leaves for k in keys}
t_div_keys = {k for _, k, _ in t_div}
ix_leaf_keys = {k for _, keys in ix_leaves for k in keys}
ix_div_keys = {k for _, k, _ in ix_div}
print("-- checks")
print("table: leaf rows=%d dividers=%d dividers also on a leaf=%d" % (
    len(t_leaf_keys), len(t_div_keys), len(t_div_keys & t_leaf_keys)))
print("index: leaf entries=%d dividers=%d dividers also on a leaf=%d" % (
    len(ix_leaf_keys), len(ix_div_keys), len(ix_div_keys & ix_leaf_keys)))
print("index: leaf entries + dividers = %d + %d = %d" % (
    len(ix_leaf_keys), len(ix_div_keys), len(ix_leaf_keys | ix_div_keys)))
PY
echo "-- rows in table t:"
sqlite3 ix.db "SELECT count(*) FROM t;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash leaf_ranges.sh
# -> -- table t, root page 2, in key order
# -> leaf  3: 1 .. 222 (222)
# ->   divider on page 2: 222
# -> leaf  4: 223 .. 437 (215)
# ->   divider on page 2: 437
# -> leaf  5: 438 .. 652 (215)
# ->   divider on page 2: 652
# -> leaf  6: 653 .. 867 (215)
# ->   divider on page 2: 867
# -> leaf  7: 868 .. 1000 (133)
# -> -- index t_name, root page 8, in key order
# -> leaf  9: user0000/1000 .. user0256/824 (257)
# ->   divider on page 8: user0257/503
# -> leaf 10: user0258/182 .. user0514/6 (257)
# ->   divider on page 8: user0515/685
# -> leaf 11: user0516/364 .. user0771/509 (256)
# ->   divider on page 8: user0772/188
# -> leaf 12: user0773/867 .. user0999/321 (227)
# -> -- checks
# -> table: leaf rows=1000 dividers=4 dividers also on a leaf=4
# -> index: leaf entries=997 dividers=3 dividers also on a leaf=0
# -> index: leaf entries + dividers = 997 + 3 = 1000
# -> -- rows in table t:
# -> 1000
```

</details>

Cách chia khoảng giống mục 3.1, nhưng khoá chia đóng vai khác ở hai cây. Ở bảng, khoá chia 222 là bản sao rowid của row cuối page 3, nên cả 4 khoá chia đều có mặt ở page lá. Ở index, khoá chia `(user0257, 503)` là entry thật nằm giữa page 9 và page 10, và không page lá nào chứa nó.

Hình dưới so cell nhánh của index với cell nhánh của bảng ở mục 3.1: rowid 434 có mặt cả ở page gốc lẫn page lá 3, còn entry `(user0257, 503)` chỉ có ở page gốc.

<p align="center">
  <img src="images/index_page.svg" alt="Cell nhánh của bảng dài 6 byte, gồm page con 3 và rowid 434. Cell nhánh của index dài 18 byte, gồm page con 9, độ dài record 13 và record của entry (user0257, 503). Rowid 434 có mặt ở cả page gốc lẫn page 3, còn entry (user0257, 503) chỉ có mặt ở page gốc: page 9 chứa user0000 tới user0256, page 10 chứa user0258 tới user0514">
</p>

Số row mỗi page lá tính được như ở mục 3.2. Chương trình dưới đây tính kích thước từng cell lá bằng công thức, so với byte thật trên page, rồi cộng cell, con trỏ và header của từng page:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why the leaf pages hold the counts they hold: cell sizes from the formula,
# checked against the bytes on each leaf page, summed with the 2-byte cell
# pointers and the 8-byte leaf header, against page size 4096; plus the
# size of the next key in order, which did not go onto that page.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash index_leaf_fill.sh
sqlite3 ix.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
sqlite3 ix.db "SELECT pageno, unused FROM dbstat WHERE pagetype = 'leaf'
               AND name IN ('t', 't_name') ORDER BY pageno;" > unused.txt
sqlite3 ix.db "SELECT id FROM t ORDER BY id;" > table_order.txt
sqlite3 ix.db "SELECT id FROM t ORDER BY name;" > index_order.txt
python3 - <<'PY'
with open("ix.db", "rb") as f:
    data = f.read()
unused = dict(tuple(map(int, line.split("|"))) for line in open("unused.txt"))
order = {13: [int(x) for x in open("table_order.txt")],
         10: [int(x) for x in open("index_order.txt")]}

def varint(buf, pos):
    val = 0
    for n in range(9):
        b = buf[pos + n]
        val = (val << 7) | (b & 0x7f)
        if b < 0x80:
            return val, pos + n + 1

def int_len(x):
    # serial types 8 and 9 store 0 and 1 with no body bytes,
    # type 1 holds -128..127, type 2 holds -32768..32767
    if x in (0, 1):
        return 0
    return 1 if -128 <= x <= 127 else 2

def varint_len(x):
    return 1 if x <= 127 else 2

def table_cell(rowid):
    payload = 4 + 8 + int_len(10 * rowid)   # header: size, NULL, text, int
    return varint_len(payload) + varint_len(rowid) + payload

def index_cell(rowid):
    payload = 3 + 8 + int_len(rowid)        # header: size, text, int
    return varint_len(payload) + payload

def leaf_cells(pgno):
    page = data[(pgno - 1) * 4096:pgno * 4096]
    n_cells = int.from_bytes(page[3:5], "big")
    out = []
    for i in range(n_cells):
        ptr = int.from_bytes(page[8 + 2 * i:10 + 2 * i], "big")
        size, pos = varint(page, ptr)
        if page[0] == 13:
            rowid, pos = varint(page, pos)
        else:
            hdr, _ = varint(page, pos)
            serial = page[pos + 2]
            body = page[pos + hdr:pos + size]
            if serial in (8, 9):
                rowid = serial - 8
            else:
                rowid = int.from_bytes(body[8:], "big", signed=True)
        out.append((rowid, pos + size - ptr))
    return page[0], out

print("page kind  cells sizes(bytes x count) cells+ptrs+hdr  free dbstat next")
for pgno in sorted(unused):
    kind, cells = leaf_cells(pgno)
    formula = table_cell if kind == 13 else index_cell
    assert all(formula(r) == size for r, size in cells)
    hist = {}
    for _, size in cells:
        hist[size] = hist.get(size, 0) + 1
    sizes = " ".join("%dx%d" % (s, hist[s]) for s in sorted(hist))
    cell_bytes = sum(size for _, size in cells)
    used = cell_bytes + 2 * len(cells) + 8
    keys = order[kind]
    at = keys.index(cells[-1][0]) + 1
    if at < len(keys):
        need = "%d+2=%d" % (formula(keys[at]), formula(keys[at]) + 2)
    else:
        need = "-"
    print("%4d %-5s %5d %-19s %4d+%3d+8=%4d %5d %6d %s" % (
        pgno, "table" if kind == 13 else "index", len(cells), sizes,
        cell_bytes, 2 * len(cells), used, 4096 - used, unused[pgno], need))
print("formula sizes equal the bytes on every leaf cell: yes")
for r in (1, 13, 128):
    print("table cell rowid %3d: %d+%d+(4+8+%d) = %d bytes" % (
        r, varint_len(4 + 8 + int_len(10 * r)), varint_len(r),
        int_len(10 * r), table_cell(r)))
for r in (1, 127, 128):
    print("index cell rowid %3d: 1+(3+8+%d) = %d bytes" % (
        r, int_len(r), index_cell(r)))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_leaf_fill.sh
# -> page kind  cells sizes(bytes x count) cells+ptrs+hdr  free dbstat next
# ->    3 table   222 15x12 16x115 17x95  3635+444+8=4087     9      9 17+2=19
# ->    4 table   215 17x215              3655+430+8=4093     3      3 17+2=19
# ->    5 table   215 17x215              3655+430+8=4093     3      3 17+2=19
# ->    6 table   215 17x215              3655+430+8=4093     3      3 17+2=19
# ->    7 table   133 17x133              2261+266+8=2535  1561   1561 -
# ->    9 index   257 13x33 14x224        3565+514+8=4087     9      9 14+2=16
# ->   10 index   257 13x31 14x226        3567+514+8=4089     7      7 14+2=16
# ->   11 index   256 13x34 14x222        3550+512+8=4070    26     26 14+2=16
# ->   12 index   227 12x1 13x28 14x198   3148+454+8=3610   486    486 -
# -> formula sizes equal the bytes on every leaf cell: yes
# -> table cell rowid   1: 1+1+(4+8+1) = 15 bytes
# -> table cell rowid  13: 1+1+(4+8+2) = 16 bytes
# -> table cell rowid 128: 1+2+(4+8+2) = 17 bytes
# -> index cell rowid   1: 1+(3+8+0) = 12 bytes
# -> index cell rowid 127: 1+(3+8+1) = 13 bytes
# -> index cell rowid 128: 1+(3+8+2) = 14 bytes
```

</details>

Cell lá của bảng dài 15 tới 17 byte, tuỳ độ dài varint của rowid và của `v`. Page 4, 5 và 6 chứa 215 cell 17 byte và còn 3 byte, không đủ cho cell kế tiếp cần 19 byte. Page 3 chứa 222 row vì các row đầu có cell nhỏ hơn. Cell lá của index dài 12 tới 14 byte. Page 9 và page 10 còn 9 và 7 byte, không đủ cho entry kế tiếp cần 16 byte. Page 11 còn 26 byte mà vẫn dừng ở 256 entry, do cách `CREATE INDEX` tách page (mục 7.2).

Cell nhánh của index mang nguyên record, nên page nhánh của index chứa ít con hơn page nhánh của bảng. Chương trình dưới đây dựng lại bảng ví dụ với 1 triệu row và tên 11 byte, rồi đo fanout của hai cây:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Fanout of the table tree and the index tree at 1,000,000 rows with
# 11-byte names, from dbstat.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000,
# auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash fanout.sh
python3 -c "import math; print('gcd(7919, 1000000) =', math.gcd(7919, 1000000))"
sqlite3 big.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000000)
INSERT INTO t SELECT i, printf('user%07d', (i * 7919) % 1000000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);
SQL
echo "-- rows|distinct names|min name|max name"
sqlite3 big.db "SELECT count(*), count(DISTINCT name), min(name), max(name) FROM t;"
echo "-- tree|leaf|interior|depth|children_per_interior|avg_interior_cell|max_cells"
sqlite3 big.db <<'SQL'
WITH s AS (
  SELECT name,
         sum(pagetype = 'leaf') AS leaf,
         sum(pagetype = 'internal') AS interior,
         max(length(path) - length(replace(path, '/', ''))) AS depth,
         sum(CASE WHEN pagetype = 'internal'
             THEN pgsize - unused - 12 - 2 * ncell END) * 1.0
           / sum(CASE WHEN pagetype = 'internal' THEN ncell END) AS cell
  FROM dbstat WHERE name IN ('t', 't_name') GROUP BY name)
SELECT name, leaf, interior, depth,
       printf('%.1f', (leaf + interior - 1) * 1.0 / interior),
       printf('%.2f', cell),
       CAST((4096 - 12) / (cell + 2) AS INTEGER)
FROM s;
SQL
echo "-- interior pages per level: tree|level|pages|cells|cells_per_page"
sqlite3 big.db <<'SQL'
SELECT name, length(path) - length(replace(path, '/', '')) AS level,
       count(*), sum(ncell), printf('%.1f', sum(ncell) * 1.0 / count(*))
FROM dbstat WHERE name IN ('t', 't_name') AND pagetype = 'internal'
GROUP BY name, level ORDER BY name, level;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash fanout.sh
# -> gcd(7919, 1000000) = 1
# -> -- rows|distinct names|min name|max name
# -> 1000000|1000000|user0000000|user0999999
# -> -- tree|leaf|interior|depth|children_per_interior|avg_interior_cell|max_cells
# -> t|5919|16|3|370.9|6.98|454
# -> t_name|4879|30|3|163.6|21.97|170
# -> -- interior pages per level: tree|level|pages|cells|cells_per_page
# -> t|1|1|14|14.0
# -> t|2|15|5904|393.6
# -> t_name|1|1|28|28.0
# -> t_name|2|29|4850|167.2
```

</details>

Cell nhánh của bảng trung bình 6.98 byte, của index 21.97 byte. Tính trung bình trên mọi page nhánh, kể cả page gốc, page nhánh của bảng vì thế có 370.9 con, của index chỉ 163.6 con. Cả hai cây vẫn sâu 3 tầng ở 1 triệu row. Page nhánh của index đầy hơn: 167.2 trên tối đa 170 cell, so với 393.6 trên 454 ở bảng, vì `CREATE INDEX` dùng cờ bulk load (mục 7.2).

### 4.3. Index nhiều cột

Index trên nhiều cột theo đúng quy tắc ở mục 4.1. Entry của `t_ab(a, b)` là `(a, b, rowid)`, xếp theo `a`, rồi `b`, rồi rowid. Các entry cùng `a` nằm liền nhau, còn các entry cùng `b` rải khắp cây. Index này giúp điều kiện trên `a`, hay trên cả `a` và `b`, nhưng không giúp điều kiện chỉ trên `b`.

Hình dưới vẽ index này trên một bảng 100000 row, `a` có 10 giá trị và `b` có 1000 giá trị. Mỗi dòng tô các entry mà một điều kiện cần:

<p align="center">
  <img src="images/multi_column.svg" alt="Index t_ab chia thành 10 nhóm theo a, mỗi nhóm 10000 entry. Các entry khớp a = 3 là một đoạn liền. Các entry khớp a = 3 AND b = 500 là 10 entry liền nhau trong nhóm a = 3. Điều kiện a > 3 AND b = 500 phải đọc cả 6 nhóm từ a = 4 để giữ 60 entry. Các entry khớp b = 500 nằm rải ở cả 10 nhóm nên SQLite quét bảng. Phóng to nhóm a = 3 cho thấy các entry cùng a và b xếp theo rowid">
</p>

Chương trình dưới đây dựng index đó và in plan của ba câu truy vấn. Nó đo số entry mỗi plan đi qua bằng số lệnh VDBE đã chạy, dòng `Virtual Machine Steps` của `.stats on`:

$$\texttt{steps} = \texttt{once} + \texttt{visited} \cdot \texttt{per\_entry} + \texttt{rows} \cdot \texttt{per\_row} - \texttt{seek\_eq}$$

Ở đây `once` là số lệnh chạy một lần, `per_entry` là số lệnh cho mỗi entry đi qua, `per_row` là số lệnh thêm cho mỗi row giữ lại, và `rows` là số row trả về. Chương trình đếm `once`, `per_entry` và `per_row` trong bytecode của chính câu truy vấn, rồi giải ra `visited`. `seek_eq` bằng 1 khi cursor của index mở với cờ tìm bằng, `p5 = 2` của lệnh `OpenRead`. Khi đó `SeekGE` dừng ở entry khớp rồi bỏ qua lệnh `IdxGT` ngay sau nó một lần, nên vòng lặp chạy thiếu một lệnh ([`vdbe.c` dòng 4923-4924](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4923-L4924), [5017-5019](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L5017-L5019)). `SeekGE` đi index tới entry đầu tiên không nhỏ hơn khoá, còn `IdxGT` kết thúc vòng khi entry vượt khoá. Bảng lệnh đầy đủ ở mục 5.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Plans of three WHERE clauses on index t_ab(a, b) before ANALYZE, the rows
# each keeps, and the index entries each plan walks. The walk is derived from
# the CLI counter "Virtual Machine Steps" and the loop shape in the bytecode.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000.
# Run with PATH set to the SQLite build:
#   bash plan_walk.sh
sqlite3 ab.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER, v INTEGER);
CREATE INDEX t_ab ON t(a, b);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO t SELECT i, i % 10, (i / 10) % 1000, i FROM n;
SQL
python3 - <<'PY'
import subprocess

def cli(sql):
    return subprocess.run(['sqlite3', 'ab.db'], input=sql, text=True,
                          capture_output=True, check=True).stdout

def plan(sql):
    return cli('EXPLAIN QUERY PLAN ' + sql + ';').splitlines()[-1].lstrip('`-')

def run(sql):
    rows = steps = full = 0
    for line in cli('.stats on\n' + sql + ';\n').splitlines():
        if line.startswith('Virtual Machine Steps:'):
            steps = int(line.split()[-1])
        elif line.startswith('Fullscan Steps:'):
            full = int(line.split()[-1])
        elif ':' not in line:
            rows += 1
    return rows, steps, full

# Ops that reject the current entry: jump to Next (skip it) or out (stop).
reject = {'IdxGT', 'IdxGE', 'IdxLT', 'IdxLE', 'Ne', 'Eq', 'Lt', 'Le', 'Gt', 'Ge'}

def shape(sql):
    out = cli("SELECT addr, opcode, p2, p5 FROM bytecode('" + sql + "');")
    ops = []
    for line in out.splitlines():
        addr, op, p2, p5 = line.split('|')
        ops.append((int(addr), op, int(p2), int(p5)))
    nxt = next(o for o in ops if o[1] == 'Next')
    body = [o for o in ops if nxt[2] <= o[0] <= nxt[0]]
    once = len(ops) - len(body)
    rej = next(o for o in body if o[1] in reject)
    per_entry = rej[0] - nxt[2] + 1 + (1 if rej[2] == nxt[0] else 0)
    per_row = len(body) - per_entry
    seek_eq = 1 if any(o[1] == 'OpenRead' and o[3] & 2 for o in ops) else 0
    return once, per_entry, per_row, seek_eq

queries = [('a = 3 AND b = 500', 'a = 3 AND b = 500'),
           ('a > 3 AND b = 500', 'a > 3'),
           ('b = 500', 'true')]
for where, rng in queries:
    sql = 'SELECT v FROM t WHERE ' + where
    rows, steps, full = run(sql)
    once, per_entry, per_row, seek_eq = shape(sql)
    num = steps - once - rows * per_row + seek_eq
    visited = num // per_entry
    exact = 'exact' if num % per_entry == 0 else 'NOT exact'
    rcount = int(cli('SELECT count(*) FROM t WHERE ' + rng + ';'))
    print(where)
    print('  plan: ' + plan(sql))
    print(f'  rows={rows} vm_steps={steps} fullscan_steps={full}')
    print(f'  loop: once={once} per_entry={per_entry} per_row={per_row} '
          f'seek_eq={seek_eq}')
    print(f'  visited=({steps}-{once}-{rows}*{per_row}+{seek_eq})/{per_entry}'
          f'={visited} ({exact}) count(*) where {rng}: {rcount}')

walk = 'SELECT a, b, id FROM t INDEXED BY t_ab WHERE a = 3 AND b BETWEEN 499 AND 501'
print('entries of group a = 3 around b = 500, in walk order (a|b|rowid)')
print('  plan: ' + plan(walk))
lines = cli(walk + ';').splitlines()
b499 = [l for l in lines if l.split('|')[1] == '499']
b500 = [l for l in lines if l.split('|')[1] == '500']
b501 = [l for l in lines if l.split('|')[1] == '501']
for l in [b499[-1]] + b500 + [b501[0]]:
    print('  ' + l)
print(f'  b=499: {len(b499)} entries, b=500: {len(b500)}, b=501: {len(b501)}')
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash plan_walk.sh
# -> a = 3 AND b = 500
# ->   plan: SEARCH t USING INDEX t_ab (a=? AND b=?)
# ->   rows=10 vm_steps=59 fullscan_steps=0
# ->   loop: once=9 per_entry=1 per_row=4 seek_eq=1
# ->   visited=(59-9-10*4+1)/1=11 (exact) count(*) where a = 3 AND b = 500: 10
# -> a > 3 AND b = 500
# ->   plan: SEARCH t USING INDEX t_ab (a>?)
# ->   rows=60 vm_steps=240129 fullscan_steps=0
# ->   loop: once=9 per_entry=4 per_row=2 seek_eq=0
# ->   visited=(240129-9-60*2+0)/4=60000 (exact) count(*) where a > 3: 60000
# -> b = 500
# ->   plan: SCAN t
# ->   rows=100 vm_steps=300207 fullscan_steps=99999
# ->   loop: once=7 per_entry=3 per_row=2 seek_eq=0
# ->   visited=(300207-7-100*2+0)/3=100000 (exact) count(*) where true: 100000
# -> entries of group a = 3 around b = 500, in walk order (a|b|rowid)
# ->   plan: SEARCH t USING COVERING INDEX t_ab (a=? AND b>? AND b<?)
# ->   3|499|94993
# ->   3|500|5003
# ->   3|500|15003
# ->   3|500|25003
# ->   3|500|35003
# ->   3|500|45003
# ->   3|500|55003
# ->   3|500|65003
# ->   3|500|75003
# ->   3|500|85003
# ->   3|500|95003
# ->   3|501|5013
# ->   b=499: 10 entries, b=500: 10, b=501: 10
```

</details>

Plan khớp với hình. `a = 3 AND b = 500` đi qua 11 entry: 10 entry khớp và entry `(3, 501, 5013)` ngay sau chúng, nơi `IdxGT` kết thúc vòng lặp. `a > 3 AND b = 500` tìm tới entry đầu của nhóm `a = 4`, rồi đi hết index tới cuối. Trong đoạn đó `b` không còn theo thứ tự, nên `b = 500` chỉ là phép lọc trên từng entry. Plan vì thế chỉ ghi `a>?`, và câu đi qua 60000 entry để giữ 60. `b = 500` không dùng index nào và quét cả 100000 row của bảng. Dòng `fullscan_steps=99999` kiểm lại con số đó theo một cách độc lập. Bộ đếm này chỉ tăng khi `Next` sang được row kế tiếp ([`vdbe.c` dòng 6525-6530](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L6525-L6530)), nên 100000 row cho 99999 lần.

Ngoại lệ là skip-scan: SQLite tìm `b = 500` trong từng nhóm `a`, rồi nhảy sang nhóm kế tiếp. Planner chỉ chọn cách này sau `ANALYZE`, khi mỗi giá trị `a` lặp lại khoảng 18 lần trở lên. [Tài liệu planner](https://www.sqlite.org/optoverview.html#the_skip_scan_optimization) viết: *"Skip-scan only becomes profitable (it only gets to be faster than a full table scan) when the number of duplicates is about 18 or more. Hence, a skip-scan is never used on a database that has not been analyzed"*. Thống kê mà `ANALYZE` ghi thuộc về [query_planner.md](../query_planner/query_planner.md) mục 7. Chương trình dưới đây chạy `ANALYZE` trên cùng bảng và đo lại câu `b = 500`:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# WHERE b = 500 on index t_ab(a, b) before and after ANALYZE: SCAN without
# statistics, skip-scan with them, and the work of the skip-scan derived from
# "Virtual Machine Steps" and the two nested loops in the bytecode.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000.
# Run with PATH set to the SQLite build:
#   bash skip_scan.sh
sqlite3 ab.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER, v INTEGER);
CREATE INDEX t_ab ON t(a, b);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO t SELECT i, i % 10, (i / 10) % 1000, i FROM n;
SQL
python3 - <<'PY'
import subprocess

def cli(sql):
    return subprocess.run(['sqlite3', 'ab.db'], input=sql, text=True,
                          capture_output=True, check=True).stdout

def plan(sql):
    return cli('EXPLAIN QUERY PLAN ' + sql + ';').splitlines()[-1].lstrip('`-')

def run(sql):
    rows = steps = 0
    for line in cli('.stats on\n' + sql + ';\n').splitlines():
        if line.startswith('Virtual Machine Steps:'):
            steps = int(line.split()[-1])
        elif ':' not in line:
            rows += 1
    return rows, steps

sql = 'SELECT v FROM t WHERE b = 500'
rows, steps = run(sql)
print('before ANALYZE')
print('  sqlite_stat1 tables: ' + cli('SELECT count(*) FROM sqlite_schema '
                                      "WHERE name = 'sqlite_stat1';").strip())
print('  plan: ' + plan(sql))
print(f'  rows={rows} vm_steps={steps}')

cli('ANALYZE;')
print('after ANALYZE')
print('  stat1 t_ab: ' + cli("SELECT stat FROM sqlite_stat1 "
                              "WHERE idx = 't_ab';").strip())
print('  plan: ' + plan(sql))
rows, steps = run(sql)
print(f'  rows={rows} vm_steps={steps}')

ops = []
for line in cli("SELECT addr, opcode, p2 FROM bytecode('" + sql + "');").splitlines():
    addr, op, p2 = line.split('|')
    ops.append((int(addr), op, int(p2)))
# Inner loop: Next jumps back to its top. Outer loop: Goto jumps back.
nxt = next(o for o in ops if o[1] == 'Next')
back = next(o for o in ops if o[1] == 'Goto' and o[2] < o[0])
inner = [o for o in ops if nxt[2] <= o[0] <= nxt[0]]
outer = [o for o in ops if back[2] <= o[0] <= back[0]]
print('  outer: ' + ' '.join(f'{o[0]}:{o[1]}' for o in outer))
print('  inner: ' + ' '.join(f'{o[0]}:{o[1]}' for o in inner))
once = len(ops) - len(outer)
row_ops = len(inner)
group_ops = len(outer) - len(inner) + 1
groups = (steps - once - rows * row_ops) // group_ops
exact = 'exact' if (steps - once - rows * row_ops) % group_ops == 0 else 'NOT exact'
ndist = int(cli('SELECT count(DISTINCT a) FROM t;'))
print(f'  loop: once={once} row_ops={row_ops} group_ops={group_ops}')
print(f'  groups=({steps}-{once}-{rows}*{row_ops})/{group_ops}={groups} '
      f'({exact}) count(DISTINCT a)={ndist}')
seeks = 1 + groups + groups
entries = groups + rows + groups
print(f'  seeks=1+{groups}+{groups}={seeks} (Rewind, SeekGT, SeekGE)')
print(f'  entries_read={groups}+{rows}+{groups}={entries} '
      f'(group heads, kept, first past b = 500)')
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash skip_scan.sh
# -> before ANALYZE
# ->   sqlite_stat1 tables: 0
# ->   plan: SCAN t
# ->   rows=100 vm_steps=300207
# -> after ANALYZE
# ->   stat1 t_ab: 100000 10000 10
# ->   plan: SEARCH t USING INDEX t_ab (ANY(a) AND b=?)
# ->   rows=100 vm_steps=579
# ->   outer: 6:SeekGT 7:Column 8:Integer 9:Affinity 10:SeekGE 11:IdxGT 12:DeferredSeek 13:Column 14:ResultRow 15:Next 16:Goto
# ->   inner: 11:IdxGT 12:DeferredSeek 13:Column 14:ResultRow 15:Next
# ->   loop: once=9 row_ops=5 group_ops=7
# ->   groups=(579-9-100*5)/7=10 (exact) count(DISTINCT a)=10
# ->   seeks=1+10+10=21 (Rewind, SeekGT, SeekGE)
# ->   entries_read=10+100+10=120 (group heads, kept, first past b = 500)
```

</details>

Sau `ANALYZE`, `sqlite_stat1` ghi `100000 10000 10`: 100000 entry, trung bình 10000 entry mỗi giá trị `a`, và 10 entry mỗi cặp `(a, b)`. Plan đổi thành `ANY(a) AND b=?`. Câu chỉ chạy 579 lệnh thay vì 300207 lệnh: 21 lần tìm trên cây, và 120 entry được đọc. `Rewind` đặt cursor ở entry đầu index. Với mỗi nhóm, `Column` đọc `a` của entry đầu nhóm, `SeekGE` đi cây tới `(a, 500)`, và vòng trong đọc các entry khớp cho tới khi `IdxGT` gặp entry đầu tiên vượt `b = 500`. Rồi `SeekGT` đi cây tới entry đầu của nhóm `a` kế tiếp. Lần `SeekGT` thứ 10 không còn nhóm nào và kết thúc câu. Số lần tìm vì thế là 1 `Rewind`, 10 `SeekGE` và 10 `SeekGT`. Số entry đọc là 10 entry đầu nhóm, 100 entry khớp, và 10 entry ngay sau mỗi đoạn `b = 500`.

## 5. Tìm kiếm

Tìm theo rowid đi một cây. Tìm theo một cột có index đi hai cây: index trước, rồi tới bảng. Các lab của mục này đếm page bằng `strace`. Mỗi câu truy vấn chạy trong một process `sqlite3` mới, nên page cache rỗng. Một page đọc từ đĩa là một lệnh `pread64` dài 4096 byte, và số page bằng offset chia 4096 cộng 1. Memory-mapped I/O tắt theo mặc định, `SQLITE_DEFAULT_MMAP_SIZE` là 0 ([`sqliteInt.h` dòng 1113-1115](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h#L1113-L1115)), nên mọi page đi qua `pread64`.

### 5.1. Tìm theo rowid

`sqlite3BtreeTableMoveto()` tìm một rowid theo các bước sau:

1. **Về page gốc.** `moveToRoot()` nạp page gốc nếu cursor chưa giữ nó, và kiểm page gốc đúng loại table hay index mà cursor cần ([`btree.c` dòng 5598-5611](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5598-L5611)).
2. **Tìm nhị phân trong page.** Cursor giữ hai chỉ số `lwr` và `upr` trên mảng con trỏ cell, vốn đã xếp theo khoá ([dòng 5885-5923](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5885-L5923)). Khoá của cell nhỏ hơn rowid cần tìm thì `lwr = idx + 1`, lớn hơn thì `upr = idx - 1`.
3. **Gặp khoá bằng nhau.** Ở page lá thì tìm thấy. Ở page nhánh thì đi xuống page con bên trái của cell đó, vì page con đó chứa các khoá nhỏ hơn hoặc bằng khoá chia.
4. **Chọn page con.** Hết vòng tìm, `lwr` là cell đầu tiên có khoá lớn hơn rowid cần tìm, và cursor đi xuống page con trái của cell đó. Nếu `lwr` bằng số cell, cursor đi xuống page con phải nhất ghi trong header ([dòng 5932-5939](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5932-L5939)).
5. **Đi xuống một tầng.** `moveToChild()` cất page hiện tại và vị trí cell vào ngăn xếp `apPage[]` và `aiIdx[]` của cursor, rồi nạp page con. Ngăn xếp sâu tối đa 20 tầng (`BTCURSOR_MAX_DEPTH`). Đi sâu hơn là lỗi `SQLITE_CORRUPT` ([dòng 5459-5461](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5459-L5461)). Vòng lặp quay lại bước 2 cho tới page lá.

Hàm còn ba lối tắt khi cursor đã đứng sẵn trên một row ([dòng 5821-5848](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5821-L5848)). Đúng rowid cần tìm thì trả về ngay. Đứng ở row cuối bảng và rowid cần tìm lớn hơn thì hàm giữ cursor tại chỗ và báo row hiện tại nhỏ hơn khoá, không đi cây. Đây là trường hợp chèn ở cuối bảng. Rowid cần tìm bằng rowid hiện tại cộng 1 thì thử `sqlite3BtreeNext()` trước.

Chương trình dưới đây dựng bảng 1000 row của mục 3.1 và in mọi lần process `sqlite3` chạm vào file khi tra `id = 613`. Rồi nó tra sáu rowid quanh hai khoá chia 434 và 842, và in các page mỗi lần tra đọc.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Pages read by a rowid lookup, and the divider rule of the table descent.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000, mmap_size 0.
# Run with PATH set to the SQLite build:
#   bash rowid_descent.sh
set -e

# pages db sql: run sql in a fresh sqlite3 process under strace and print
# each page-sized pread64 of the db file made by the connection that runs sql
pages() {
  local db=$1 sql=$2 pgsz
  pgsz=$(sqlite3 "$db" 'PRAGMA page_size')
  sqlite3 "$db" 'SELECT pageno, name, pagetype, path FROM dbstat' > map.txt
  strace -f -e trace=openat,close,pread64 -o trace.txt sqlite3 "$db" "$sql" > /dev/null
  sed 's/^[0-9]* *//' trace.txt | awk -v db="$db" -v pgsz="$pgsz" '
    FILENAME == "map.txt" { split($0, m, "|"); label[m[1]] = m[3] " " m[4]; next }
    /^openat\(/ && index($0, "/" db "\"") && /O_RDWR/ { fd = $NF; next }
    /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) fd = ""; next }
    /^pread64\(/ {
      f = $0; sub(/^pread64\(/, "", f); sub(/,.*/, "", f)
      n = split($0, a, ", "); size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
      if (f == fd && size == pgsz) {
        pg = off / pgsz + 1
        if (pg == 1) print "page 1 (sqlite_schema, schema load)"
        else print "page " pg " (" label[pg] ")"
      }
    }' map.txt -
}

sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < 1000)
  INSERT INTO t SELECT i, i FROM c;"

echo "== tree of t (dbstat) and mmap_size"
sqlite3 bt.db "SELECT 'page ' || pageno || ': ' || pagetype || ' ' || path || ' ncell=' || ncell
  FROM dbstat WHERE name = 't' ORDER BY pageno; PRAGMA mmap_size;"

echo "== root page 2: cells (child, key) and right-most child"
python3 - <<'PY'
d = open('bt.db', 'rb').read()[4096:8192]
def varint(b, i):
    v = 0
    for k in range(9):
        if k == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
n_cell = int.from_bytes(d[3:5], 'big')
print('flag=0x%02x ncell=%d right_child=%d' % (d[0], n_cell, int.from_bytes(d[8:12], 'big')))
for k in range(n_cell):
    off = int.from_bytes(d[12 + 2 * k:14 + 2 * k], 'big')
    key, _ = varint(d, off + 4)
    print('cell %d: child=%d key=%d' % (k, int.from_bytes(d[off:off + 4], 'big'), key))
PY

echo "== every access to bt.db for: SELECT v FROM t WHERE id = 613"
strace -f -e trace=openat,close,pread64,read,mmap -o raw.txt sqlite3 bt.db 'SELECT v FROM t WHERE id = 613' > /dev/null
sed 's/^[0-9]* *//' raw.txt | awk '
  /^openat\(/ && /(\/|")bt\.db"/ {
    fd = $NF; n_open++; mode = ($0 ~ /O_RDWR/) ? "O_RDWR" : "O_RDONLY"
    print "open #" n_open " " mode; next }
  fd == "" { next }
  /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) { print "  close"; fd = "" }; next }
  /^mmap\(/ { n = split($0, a, ", "); if (a[n-1] == fd) n_mmap++; next }
  /^(pread64|read)\(/ {
    f = $0; sub(/^[a-z0-9]*\(/, "", f); sub(/,.*/, "", f)
    if (f != fd) next
    n = split($0, a, ", ")
    if ($0 ~ /^read/) { r = a[n]; sub(/\).*/, "", r); print "  read    " r " bytes"; next }
    size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
    what = "page " (off / 4096 + 1)
    if (size == 100) what = "file header"
    if (size == 16) what = "bytes 24..39, change-counter check"
    printf "  pread64 %4d bytes at %5d  %s\n", size, off, what
  }
  END { print "mmap calls on bt.db: " n_mmap + 0 }'

echo "== pages read per lookup (query connection only)"
for id in 613 434 435 842 843 1000; do
  pages bt.db "SELECT v FROM t WHERE id = $id" | awk -v id="$id" '
    { s = s (NR > 1 ? ", " : "") $0 } END { printf "id=%-4d %s\n", id, s }'
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash rowid_descent.sh
# -> == tree of t (dbstat) and mmap_size
# -> page 2: internal / ncell=2
# -> page 3: leaf /000/ ncell=434
# -> page 4: leaf /001/ ncell=408
# -> page 5: leaf /002/ ncell=158
# -> 0
# -> == root page 2: cells (child, key) and right-most child
# -> flag=0x05 ncell=2 right_child=5
# -> cell 0: child=3 key=434
# -> cell 1: child=4 key=842
# -> == every access to bt.db for: SELECT v FROM t WHERE id = 613
# -> open #1 O_RDONLY
# ->   pread64  100 bytes at     0  file header
# ->   pread64 4096 bytes at     0  page 1
# ->   pread64   16 bytes at    24  bytes 24..39, change-counter check
# ->   close
# -> open #2 O_RDONLY
# ->   read    8192 bytes
# ->   close
# -> open #3 O_RDWR
# ->   pread64  100 bytes at     0  file header
# ->   pread64 4096 bytes at     0  page 1
# ->   pread64   16 bytes at    24  bytes 24..39, change-counter check
# ->   pread64 4096 bytes at  4096  page 2
# ->   pread64 4096 bytes at 12288  page 4
# ->   close
# -> mmap calls on bt.db: 0
# -> == pages read per lookup (query connection only)
# -> id=613  page 1 (sqlite_schema, schema load), page 2 (internal /), page 4 (leaf /001/)
# -> id=434  page 1 (sqlite_schema, schema load), page 2 (internal /), page 3 (leaf /000/)
# -> id=435  page 1 (sqlite_schema, schema load), page 2 (internal /), page 4 (leaf /001/)
# -> id=842  page 1 (sqlite_schema, schema load), page 2 (internal /), page 4 (leaf /001/)
# -> id=843  page 1 (sqlite_schema, schema load), page 2 (internal /), page 5 (leaf /002/)
# -> id=1000 page 1 (sqlite_schema, schema load), page 2 (internal /), page 5 (leaf /002/)
```

</details>

Một process `sqlite3` mở file ba lần. Hai lần đầu là CLI tự kiểm tham số dòng lệnh. `isScriptFile()` gọi `isDatabaseFile()`, hàm này mở một connection chỉ đọc và đếm row của `sqlite_schema`, nên đọc page 1 ([`shell.c.in` dòng 4229-4247](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4229-L4247), [4313-4323](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4313-L4323)). `deduceDatabaseType()` mở file bằng stdio và gọi `fread()` lấy 16 byte đầu ([dòng 4268-4270](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in#L4268-L4270)). `fread()` đi qua bộ đệm của stdio, nên strace thấy một lệnh `read` 8192 byte nạp cả bộ đệm, không phải 16 byte. Lần mở thứ ba là connection chạy câu truy vấn. Nó đọc 100 byte file header và page 1 để nạp schema, rồi đọc 16 byte ở offset 24 để kiểm file change counter. Hai page còn lại mới là lần tìm: page gốc 2 và page lá 4.

Sáu lần tra cho thấy quy tắc ở bước 3 và bước 4. Rowid 434 bằng khoá chia của cell 0, nên đi xuống page con trái, page 3. Rowid 435 lớn hơn 434 và không lớn hơn 842, nên vào page 4. Rowid 842 bằng khoá của cell 1, nên cũng vào page 4. Rowid 843 và 1000 lớn hơn mọi khoá chia, nên vào page con phải nhất, page 5.

Chương trình dưới đây làm lại việc tra trên bảng 1 triệu row, sâu 3 tầng:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# A rowid lookup in a 3-level table reads one page per level: root, interior, leaf.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000, mmap_size 0.
# Run with PATH set to the SQLite build:
#   bash depth3_lookup.sh
set -e

# pages db sql: run sql in a fresh sqlite3 process under strace and print
# each page-sized pread64 of the db file made by the connection that runs sql
pages() {
  local db=$1 sql=$2 pgsz
  pgsz=$(sqlite3 "$db" 'PRAGMA page_size')
  sqlite3 "$db" 'SELECT pageno, name, pagetype, path FROM dbstat' > map.txt
  strace -f -e trace=openat,close,pread64 -o trace.txt sqlite3 "$db" "$sql" > /dev/null
  sed 's/^[0-9]* *//' trace.txt | awk -v db="$db" -v pgsz="$pgsz" '
    FILENAME == "map.txt" { split($0, m, "|"); label[m[1]] = m[3] " " m[4]; next }
    /^openat\(/ && index($0, "/" db "\"") && /O_RDWR/ { fd = $NF; next }
    /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) fd = ""; next }
    /^pread64\(/ {
      f = $0; sub(/^pread64\(/, "", f); sub(/,.*/, "", f)
      n = split($0, a, ", "); size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
      if (f == fd && size == pgsz) {
        pg = off / pgsz + 1
        if (pg == 1) print "page 1 (sqlite_schema, schema load)"
        else print "page " pg " (" label[pg] ")"
      }
    }' map.txt -
}

sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < 1000000)
  INSERT INTO t SELECT i, i FROM c;"

echo "== pages of t per level (dbstat path: / root, /xxx/ interior, /xxx/yyy/ leaf)"
sqlite3 bt.db "SELECT 'level ' || lvl || ': ' || count(*) || ' pages, ' || pagetype
  FROM (SELECT (length(path) - 1) / 4 + 1 AS lvl, pagetype FROM dbstat WHERE name = 't')
  GROUP BY lvl ORDER BY lvl;
  SELECT 'depth = ' || max((length(path) - 1) / 4 + 1) FROM dbstat WHERE name = 't';"

echo "== root page 2: child index, child page, divider key"
python3 - <<'PY'
d = open('bt.db', 'rb').read()[4096:8192]
def varint(b, i):
    v = 0
    for k in range(9):
        if k == 8:
            return (v << 8) | b[i]
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v
n_cell = int.from_bytes(d[3:5], 'big')
for k in range(n_cell):
    off = int.from_bytes(d[12 + 2 * k:14 + 2 * k], 'big')
    print('child %d: page %d, key <= %d' % (k, int.from_bytes(d[off:off + 4], 'big'), varint(d, off + 4)))
print('child %d: page %d, right-most child' % (n_cell, int.from_bytes(d[8:12], 'big')))
PY

echo "== pages read per lookup (query connection only)"
for id in 1 500000 1000000; do
  pages bt.db "SELECT v FROM t WHERE id = $id" > reads.txt
  echo "id=$id: $(grep -vc '^page 1 ' reads.txt) tree pages"
  sed 's/^/  /' reads.txt
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash depth3_lookup.sh
# -> == pages of t per level (dbstat path: / root, /xxx/ interior, /xxx/yyy/ leaf)
# -> level 1: 1 pages, internal
# -> level 2: 7 pages, internal
# -> level 3: 2930 pages, leaf
# -> depth = 3
# -> == root page 2: child index, child page, divider key
# -> child 0: page 463, key <= 141142
# -> child 1: page 464, key <= 276462
# -> child 2: page 919, key <= 411782
# -> child 3: page 1374, key <= 547102
# -> child 4: page 1773, key <= 698062
# -> child 5: page 2172, key <= 849022
# -> child 6: page 2571, right-most child
# -> == pages read per lookup (query connection only)
# -> id=1: 3 tree pages
# ->   page 1 (sqlite_schema, schema load)
# ->   page 2 (internal /)
# ->   page 463 (internal /000/)
# ->   page 3 (leaf /000/000/)
# -> id=500000: 3 tree pages
# ->   page 1 (sqlite_schema, schema load)
# ->   page 2 (internal /)
# ->   page 1374 (internal /003/)
# ->   page 1465 (leaf /003/103/)
# -> id=1000000: 3 tree pages
# ->   page 1 (sqlite_schema, schema load)
# ->   page 2 (internal /)
# ->   page 2571 (internal /006/)
# ->   page 2939 (leaf /006/1bc/)
```

</details>

Mỗi lần tra đọc đúng 3 page của cây: page gốc, một page nhánh và một page lá. Rowid 500000 lớn hơn khoá chia 411782 và không lớn hơn 547102, nên đi vào page con thứ 4 của page gốc, page 1374. Trong một connection chạy lâu, page gốc và page nhánh tầng trên được mọi lần tìm dùng lại, nên chúng thường có sẵn trong page cache ([page_cache.md](../page_cache/page_cache.md) mục 4).

### 5.2. Tìm qua index

Trong index, SQLite đi cây theo đúng cách trên, nhưng so record từng cột như mục 4.1 thay vì so rowid. Hình dưới vẽ cả hai cây của bảng ví dụ ở mục 4, cùng đường đi khi tìm `name = 'user0347'`:

<p align="center">
  <img src="images/index_lookup.svg" alt="Index t_name có page gốc 8 chứa ba entry (user0257, 503), (user0515, 685), (user0772, 188) và bốn page lá 9 tới 12. Tìm user0347 đọc page 8, rồi page lá 10, lấy rowid 613 trong entry, rồi đọc page gốc 2 của bảng và page lá 5 chứa row 613">
</p>

Chương trình dưới đây chạy năm câu tra trên bảng ví dụ, mỗi câu trong một process mới, và in các page mà câu đó đọc. Câu thứ tư chạy trên bản sao của bảng với `UNIQUE` index.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Pages read by a lookup through an index, one fresh sqlite3 process per
# query (its page cache starts empty), traced with strace. Run with PATH set to the
# SQLite 3.53.4 build:
#   bash lookup_index.sh
# Defaults relied on: page_size 4096, cache_size -2000, mmap_size 0 (every
# page read is a pread64), journal_mode delete, auto_vacuum none.
set -e
psz=4096

make_db() {  # make_db file index_kind
  sqlite3 "$1" "
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE $2 t_name ON t(name);"
}

# cells db pgno: decode the cells of a table interior page (child|rowid),
# an index interior page (child|key) or an index leaf page (key), read
# through sqlite_dbpage. Never page 1, so the page header is at offset 0.
cells() {
  sqlite3 "$1" "SELECT hex(data) FROM sqlite_dbpage WHERE pgno=$2" > page.hex
  python3 - page.hex "$2" <<'PY'
import sys
pg = bytes.fromhex(open(sys.argv[1]).read().strip())
pgno = int(sys.argv[2])
def varint(b, i):
    v = 0
    for k in range(9):
        if k == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
kind = pg[0]
ncell = int.from_bytes(pg[3:5], 'big')
inner = kind in (2, 5)
ptrs = 12 if inner else 8
out = []
for c in range(ncell):
    p = int.from_bytes(pg[ptrs + 2 * c:ptrs + 2 * c + 2], 'big')
    child = None
    if inner:
        child = int.from_bytes(pg[p:p + 4], 'big')
        p += 4
    if kind == 5:
        key, _ = varint(pg, p)
        out.append(f"{child}|{key}")
        continue
    n, p = varint(pg, p)
    hsz, q = varint(pg, p)
    types = []
    while q < p + hsz:
        st, q = varint(pg, q)
        types.append(st)
    body = p + hsz
    vals = []
    for st in types:
        if st >= 13 and st % 2:
            ln = (st - 13) // 2
            vals.append(pg[body:body + ln].decode())
            body += ln
        else:
            ln = {1: 1, 2: 2, 3: 3, 4: 4, 5: 6, 6: 8}[st]
            vals.append(str(int.from_bytes(pg[body:body + ln], 'big')))
            body += ln
    key = ",".join(vals)
    out.append(f"{child}|{key}" if inner else key)
if inner:
    out.append("right " + str(int.from_bytes(pg[8:12], 'big')))
    print(f"page {pgno} interior: " + " ".join(out))
else:
    print("\n".join(out))
PY
}

# pages db sql: run sql in a fresh process under strace and print the reads
# of the database file. probe = reads before the last open of the file (the
# CLI checks its file argument with a connection of its own), open = header
# and schema load of the real connection up to the change-counter check
# that starts the query's read transaction, query = the reads after it.
pages() {
  local db=$1 sql=$2
  sqlite3 "$db" "SELECT pageno, name, pagetype FROM dbstat" > map.txt
  strace -f -y -s 0 -e trace=openat,pread64,read -o trace.txt \
    sqlite3 "$db" "$sql" > result.txt
  echo "$db: $sql"
  echo "  result $(paste -sd' ' result.txt)"
  awk -F'|' -v db="/$db>" -v psz=$psz '
    FNR == NR { m[$1] = $2 " " $3; next }
    index($0, db) { n++; line[n] = $0; if ($0 ~ /openat\(/) last = n }
    END {
      for (i = 1; i <= n; i++) {
        s = line[i]
        if (s ~ /openat\(/) continue
        if (s ~ /pread64\(/) {
          split(s, f, ", "); size = f[3]; off = f[4]; sub(/\).*/, "", off)
          if (size == psz) { pg = off / psz + 1; t = pg "(" m[pg] ")" }
          else if (size == 100) t = "hdr100"
          else if (size == 16) t = "chk16"
          else t = "pread" size "@" off
        } else { split(s, f, ", "); sub(/\).*/, "", f[3]); t = "read" f[3] }
        if (i < last) probe = probe " " t
        else if (!seen) { open = open " " t; if (t == "chk16") seen = 1 }
        else { query = query " " t; if (t ~ /^[0-9]/) np++ }
      }
      print "  before probe:" probe " | open:" open
      print "  query " query "  [" np " tree pages]"
    }' map.txt trace.txt
}

make_db ix.db INDEX
make_db ixu.db "UNIQUE INDEX"

echo "== layout: pageno/pagetype/ncell of each tree (dbstat)"
for db in ix.db ixu.db; do
  sqlite3 "$db" "SELECT '$db ' || name || ': ' || group_concat(pageno || '/' ||
    pagetype || '/' || ncell, ' ') FROM dbstat GROUP BY name ORDER BY min(pageno)" |
    grep -v sqlite_schema
done
echo "ix.db $(cells ix.db 2)"
echo "ix.db $(cells ix.db 8)"
echo "ixu.db $(cells ixu.db 8)"

echo "== where user0347 sits on leaf 10"
cells ix.db 10 > leaf10.txt
awk -F, -v n=$(wc -l < leaf10.txt) \
  '$1 == "user0347" { print "entry " NR " of " n " on page 10: " $0 }' leaf10.txt
echo "first $(head -1 leaf10.txt)  last $(tail -1 leaf10.txt)"

echo "== query plans"
for q in "SELECT v FROM t WHERE name = 'user0347'" \
         "SELECT id FROM t WHERE name = 'user0347'"; do
  sqlite3 ix.db "EXPLAIN QUERY PLAN $q" | grep SEARCH | sed "s/^.--/$q -> /"
done

echo "== reads"
pages ix.db "SELECT v FROM t WHERE name = 'user0347'"
pages ix.db "SELECT id FROM t WHERE name = 'user0347'"
pages ix.db "SELECT v FROM t WHERE name = 'user0257'"
pages ixu.db "SELECT v FROM t WHERE name = 'user0257'"
pages ix.db "SELECT v FROM t WHERE id = 613"
```

</details>

<details>
<summary>Output</summary>

```bash
bash lookup_index.sh
# -> == layout: pageno/pagetype/ncell of each tree (dbstat)
# -> ix.db t: 2/internal/4 3/leaf/222 4/leaf/215 5/leaf/215 6/leaf/215 7/leaf/133
# -> ix.db t_name: 8/internal/3 9/leaf/257 10/leaf/257 11/leaf/256 12/leaf/227
# -> ixu.db t: 2/internal/4 3/leaf/222 4/leaf/215 5/leaf/215 6/leaf/215 7/leaf/133
# -> ixu.db t_name: 8/internal/3 9/leaf/257 10/leaf/257 11/leaf/256 12/leaf/227
# -> ix.db page 2 interior: 3|222 4|437 5|652 6|867 right 7
# -> ix.db page 8 interior: 9|user0257,503 10|user0515,685 11|user0772,188 right 12
# -> ixu.db page 8 interior: 9|user0257,503 10|user0515,685 11|user0772,188 right 12
# -> == where user0347 sits on leaf 10
# -> entry 90 of 257 on page 10: user0347,613
# -> first user0258,182  last user0514,6
# -> == query plans
# -> SELECT v FROM t WHERE name = 'user0347' -> SEARCH t USING INDEX t_name (name=?)
# -> SELECT id FROM t WHERE name = 'user0347' -> SEARCH t USING COVERING INDEX t_name (name=?)
# -> == reads
# -> ix.db: SELECT v FROM t WHERE name = 'user0347'
# ->   result 6130
# ->   before probe: hdr100 1(sqlite_schema leaf) chk16 read8192 | open: hdr100 1(sqlite_schema leaf) chk16
# ->   query  8(t_name internal) 10(t_name leaf) 2(t internal) 5(t leaf)  [4 tree pages]
# -> ix.db: SELECT id FROM t WHERE name = 'user0347'
# ->   result 613
# ->   before probe: hdr100 1(sqlite_schema leaf) chk16 read8192 | open: hdr100 1(sqlite_schema leaf) chk16
# ->   query  8(t_name internal) 10(t_name leaf)  [2 tree pages]
# -> ix.db: SELECT v FROM t WHERE name = 'user0257'
# ->   result 5030
# ->   before probe: hdr100 1(sqlite_schema leaf) chk16 read8192 | open: hdr100 1(sqlite_schema leaf) chk16
# ->   query  8(t_name internal) 9(t_name leaf) 2(t internal) 5(t leaf) 10(t_name leaf)  [5 tree pages]
# -> ixu.db: SELECT v FROM t WHERE name = 'user0257'
# ->   result 5030
# ->   before probe: hdr100 1(sqlite_schema leaf) chk16 read8192 | open: hdr100 1(sqlite_schema leaf) chk16
# ->   query  8(t_name internal) 9(t_name leaf) 2(t internal) 5(t leaf)  [4 tree pages]
# -> ix.db: SELECT v FROM t WHERE id = 613
# ->   result 6130
# ->   before probe: hdr100 1(sqlite_schema leaf) chk16 read8192 | open: hdr100 1(sqlite_schema leaf) chk16
# ->   query  2(t internal) 5(t leaf)  [2 tree pages]
```

</details>

Tra `user0347` đọc 4 page: page gốc 8 và page lá 10 của index, rồi page gốc 2 và page lá 5 của bảng. Câu chỉ cần `id`, mà rowid đã nằm sẵn trong entry, nên SQLite không đọc bảng nữa và plan ghi `COVERING INDEX`. Cách đưa thêm cột khác vào index để được covering nằm ở [query_planner.md](../query_planner/query_planner.md) mục 4. Tra theo rowid chỉ đọc 2 page của bảng.

`EXPLAIN` cho thấy các bước trên là những lệnh nào ([vdbe.md](../vdbe/vdbe.md) mục 3). Chương trình dưới đây in bytecode của câu tra qua index thường và qua `UNIQUE` index:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Bytecode of an index lookup: first with a plain index, then with a
# UNIQUE index on the same column of the same table. Run with PATH set to the SQLite 3.53.4 build:
#   bash lookup_bytecode.sh
set -e

make_db() {  # make_db file index_kind
  sqlite3 "$1" "
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE $2 t_name ON t(name);"
}

# code db: addr opcode p1 p2 p3 p4 p5 of EXPLAIN, one row per opcode.
code() {
  { echo "addr|opcode|p1|p2|p3|p4|p5"
    printf '.explain off\n.mode list\nEXPLAIN SELECT v FROM t WHERE name = ?1;\n' |
      sqlite3 "$1"; } |
    awk -F'|' '{ printf "%-4s %-12s %2s %2s %2s %-6s %s\n", $1, $2, $3, $4, $5, $6, $7 }'
}

make_db ix.db INDEX
make_db ixu.db "UNIQUE INDEX"
for db in ix.db ixu.db; do
  echo "== $db: $(sqlite3 $db "SELECT sql FROM sqlite_schema WHERE name='t_name'")"
  code $db
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash lookup_bytecode.sh
# -> == ix.db: CREATE INDEX t_name ON t(name)
# -> addr opcode       p1 p2 p3 p4     p5
# -> 0    Init          0 13  0        0
# -> 1    OpenRead      0  2  0 3      0
# -> 2    OpenRead      1  8  0 k(2,,) 2
# -> 3    Variable      1  1  0        0
# -> 4    IsNull        1 12  0        0
# -> 5    Affinity      1  1  0 B      0
# -> 6    SeekGE        1 12  1 1      0
# -> 7    IdxGT         1 12  1 1      0
# -> 8    DeferredSeek  1  0  0        0
# -> 9    Column        0  2  2        0
# -> 10   ResultRow     2  1  0        0
# -> 11   Next          1  7  1        0
# -> 12   Halt          0  0  0        0
# -> 13   Transaction   0  0  2 0      1
# -> 14   Goto          0  1  0        0
# -> == ixu.db: CREATE UNIQUE INDEX t_name ON t(name)
# -> addr opcode       p1 p2 p3 p4     p5
# -> 0    Init          0 12  0        0
# -> 1    OpenRead      0  2  0 3      0
# -> 2    OpenRead      1  8  0 k(2,,) 2
# -> 3    Variable      1  1  0        0
# -> 4    IsNull        1 11  0        0
# -> 5    Affinity      1  1  0 B      0
# -> 6    SeekGE        1 11  1 1      0
# -> 7    IdxGT         1 11  1 1      0
# -> 8    DeferredSeek  1  0  0        0
# -> 9    Column        0  2  2        0
# -> 10   ResultRow     2  1  0        0
# -> 11   Halt          0  0  0        0
# -> 12   Transaction   0  0  2 0      1
# -> 13   Goto          0  1  0        0
```

</details>

Năm lệnh làm nên vòng lặp, theo [tài liệu bytecode](https://www.sqlite.org/opcode.html#SeekGE):

<div align="center">

| Lệnh | Việc làm |
|:---|:---|
| `SeekGE` | Đi index từ gốc xuống, tới entry nhỏ nhất không nhỏ hơn khoá cần tìm |
| `IdxGT` | Nhảy ra khỏi vòng nếu `name` của entry đã lớn hơn khoá, bỏ qua cột rowid ở cuối |
| `DeferredSeek` | Ghi nhớ rowid của entry, hoãn việc tìm trong bảng tới khi cần một cột của row |
| `Column` | Tìm row theo rowid như mục 5.1, rồi đọc cột `v` |
| `Next` | Sang entry kế tiếp và quay lại `IdxGT`, vì nhiều row có thể cùng `name` |

</div>

Bản `UNIQUE` không có lệnh `Next`. Với `UNIQUE` index và điều kiện bằng trên mọi cột của nó, planner đánh dấu vòng lặp là một row (`WHERE_ONEROW`, [`where.c` dòng 6392-6406](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c#L6392-L6406)). Vòng một row kết thúc bằng `Noop` thay vì `Next` ([`wherecode.c` dòng 2207-2216](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wherecode.c#L2207-L2216)).

Khác với B-tree trong sách, tra `user0257` không dừng ở page nhánh 8, dù entry `(user0257, 503)` nằm ngay ở đó. Câu này đọc 5 page theo chuỗi sau:

1. `SeekGE` dựng khoá tìm chỉ gồm cột `name`, với `default_rc = +1` ([`vdbe.c` dòng 4941-4951](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4941-L4951)). `default_rc` là kết quả trả về khi mọi cột của khoá bằng entry ([`vdbeaux.c` dòng 4944-4952](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L4944-L4952)). Entry `(user0257, 503)` vì thế được coi là lớn hơn khoá.
2. Tìm nhị phân trên page 8 không bao giờ gặp entry bằng khoá, nên đoạn code dừng tìm ở page nhánh không chạy ([`btree.c` dòng 6203-6213](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6203-L6213)). Cursor đi xuống page con trái của entry đó, page lá 9.
3. Mọi entry của page 9 nhỏ hơn khoá, nên cursor dừng ở entry cuối page 9, và phép so báo entry đó nhỏ hơn khoá. `SeekGE` thấy vậy và gọi `sqlite3BtreeNext()` một lần ([`vdbe.c` dòng 4977-4980](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4977-L4980)).
4. `btreeNext()` leo lên page 8 và dừng ở entry `(user0257, 503)`, vì với index B-tree, entry ở page cha chính là entry kế tiếp ([`btree.c` dòng 6358-6382](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6358-L6382)). Page 8 vẫn nằm trong ngăn xếp của cursor, nên không bị đọc lại.
5. `IdxGT` thấy `name` bằng khoá nên không nhảy, và `Column` đọc page 2 và page 5 của bảng. `Next` đi từ entry ở page 8 xuống page con kế tiếp, nên đọc page 10. Entry đầu page 10 là `user0258`, và `IdxGT` kết thúc vòng.

Với `UNIQUE` index, vòng lặp không có `Next`, nên cùng lần tra chỉ đọc 4 page. Tra `user0347` không chịu thêm page nào, vì entry kế tiếp nằm cùng page lá 10.

Chương trình dưới đây làm lại ba kiểu tra trên bảng 1 triệu row với tên 11 byte:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Lookups at 1M rows: tree depths and the tree pages each lookup reads, one
# fresh sqlite3 process per query, traced with strace. Run with PATH set to
# the SQLite 3.53.4 build:
#   bash lookup_1m.sh
# Defaults relied on: page_size 4096, cache_size -2000, mmap_size 0.
set -e
psz=4096

sqlite3 big.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000000)
INSERT INTO t SELECT i, printf('user%07d', (i * 7919) % 1000000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);"

# pages db sql: run sql in a fresh process under strace and print the reads
# of the database file. probe = reads before the last open of the file (the
# CLI checks its file argument with a connection of its own), open = header
# and schema load up to the change-counter check, then one line per tree
# page read by the query with its dbstat path (root /, child /xxx/, ...).
pages() {
  local db=$1 sql=$2
  strace -f -y -s 0 -e trace=openat,pread64,read -o trace.txt \
    sqlite3 "$db" "$sql" > result.txt
  echo "$sql"
  echo "  result $(paste -sd' ' result.txt)"
  awk -F'|' -v db="/$db>" -v psz=$psz '
    FNR == NR { m[$1] = sprintf("%-7s %-8s %s", $2, $3, $4); next }
    index($0, db) { n++; line[n] = $0; if ($0 ~ /openat\(/) last = n }
    END {
      for (i = 1; i <= n; i++) {
        s = line[i]
        if (s ~ /openat\(/) continue
        split(s, f, ", ")
        if (s ~ /pread64\(/) {
          size = f[3]; off = f[4]; sub(/\).*/, "", off)
          if (size == psz) { pg = off / psz + 1; t = pg }
          else if (size == 100) t = "hdr100"
          else if (size == 16) t = "chk16"
          else t = "pread" size "@" off
        } else { sub(/\).*/, "", f[3]); t = "read" f[3] }
        if (i < last) probe = probe " " t
        else if (!seen) { open = open " " t; if (t == "chk16") seen = 1 }
        else if (t ~ /^[0-9]/) { np++; q = q sprintf("  page %-6s %s\n", t, m[t]) }
        else q = q "  other " t "\n"
      }
      print "  before probe:" probe " | open:" open
      printf "%s", q
      print "  tree pages read: " np
    }' map.txt trace.txt
}

sqlite3 big.db "SELECT pageno, name, pagetype, path FROM dbstat" > map.txt
echo "rows $(sqlite3 big.db "SELECT count(*) || ', distinct names ' ||
  count(DISTINCT name) FROM t")"
awk -F'|' '
  { d = gsub("/", "/", $4); if (d > depth[$2]) depth[$2] = d; cnt[$2 " " $3]++ }
  END {
    for (t in depth) printf "%s depth %d: internal %d, leaf %d\n", t,
      depth[t], cnt[t " internal"], cnt[t " leaf"]
  }' map.txt | grep -v sqlite_schema | LC_ALL=C sort
dt=$(awk -F'|' '$2 == "t" { d = gsub("/", "/", $4); if (d > x) x = d } END { print x }' map.txt)
di=$(awk -F'|' '$2 == "t_name" { d = gsub("/", "/", $4); if (d > x) x = d } END { print x }' map.txt)
echo "depth(t_name) + depth(t) = $di + $dt = $((di + dt))"

id=613613
name=$(sqlite3 big.db "SELECT printf('user%07d', ($id * 7919) % 1000000)")
pages big.db "SELECT v FROM t WHERE id = $id"
pages big.db "SELECT v FROM t WHERE name = '$name'"
pages big.db "SELECT id FROM t WHERE name = '$name'"
```

</details>

<details>
<summary>Output</summary>

```bash
bash lookup_1m.sh
# -> rows 1000000, distinct names 1000000
# -> t depth 3: internal 16, leaf 5919
# -> t_name depth 3: internal 30, leaf 4879
# -> depth(t_name) + depth(t) = 3 + 3 = 6
# -> SELECT v FROM t WHERE id = 613613
# ->   result 6136130
# ->   before probe: hdr100 1 chk16 read8192 | open: hdr100 1 chk16
# ->   page 2      t       internal /
# ->   page 3773   t       internal /009/
# ->   page 3616   t       leaf     /009/00c/
# ->   tree pages read: 3
# -> SELECT v FROM t WHERE name = 'user0201347'
# ->   result 6136130
# ->   before probe: hdr100 1 chk16 read8192 | open: hdr100 1 chk16
# ->   page 5937   t_name  internal /
# ->   page 6799   t_name  internal /005/
# ->   page 6926   t_name  leaf     /005/07f/
# ->   page 2      t       internal /
# ->   page 3773   t       internal /009/
# ->   page 3616   t       leaf     /009/00c/
# ->   tree pages read: 6
# -> SELECT id FROM t WHERE name = 'user0201347'
# ->   result 613613
# ->   before probe: hdr100 1 chk16 read8192 | open: hdr100 1 chk16
# ->   page 5937   t_name  internal /
# ->   page 6799   t_name  internal /005/
# ->   page 6926   t_name  leaf     /005/07f/
# ->   tree pages read: 3
```

</details>

Ở 1 triệu row, cả hai cây đều sâu 3 tầng. Tra theo rowid đọc 3 page. Tra qua index đọc 3 page của index rồi đúng 3 page mà lần tra theo rowid đã đọc, tổng 6 page. Tra covering chỉ đọc 3 page của index.

> Một lần tra qua index đọc độ sâu của index cộng độ sâu của bảng. Index covering bỏ được phần của bảng.

### 5.3. Duyệt tuần tự

Page lá của SQLite không có con trỏ tới page lá kế bên: header của nó chỉ có 8 byte (mục 3.1). Cursor đi sang row kế tiếp bằng ngăn xếp page của nó ([`btree.c` dòng 6358-6402](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6358-L6402)):

1. Còn cell trong page lá thì chỉ tăng chỉ số cell, không đọc gì.
2. Hết cell thì `moveToParent()` bỏ page lá khỏi ngăn xếp và về page cha. Lặp lại cho tới page có cell kế tiếp.
3. Ở table B-tree, cursor đi xuống page con kế tiếp bằng `moveToChild()`, rồi `moveToLeftmost()` đi tiếp tới page lá đầu tiên của nhánh đó. Ở index B-tree, cursor dừng ngay ở entry của page cha, vì entry đó là entry kế tiếp.

Page cha nằm trong ngăn xếp suốt lúc cursor ở dưới nó, nên không bao giờ bị đọc lại. Hình dưới vẽ đường đi của cursor khi quét một bảng ba tầng:

<p align="center">
  <img src="images/next_path.svg" alt="Bảng ba tầng với page gốc 2, ba page nhánh 67, 68 và 132, và 160 page lá. Cursor đọc page 2, page 67, 56 page lá của page 67 từ trái sang phải, rồi leo về page 2 qua ngăn xếp, đọc page 68 và 55 page lá của nó, rồi page 132 và 49 page lá. Mỗi page được đọc đúng một lần">
</p>

Chương trình dưới đây dựng bảng 8000 row với page 512 byte để cây có 3 tầng mà vẫn ít page. Nó quét cả bảng và in thứ tự page được đọc, gộp các page lá liền nhau dưới cùng một page cha.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# A full table scan reads every page of the tree once, depth first, and leaf
# pages have no next-leaf pointer. page_size 512 keeps a 3-level tree small.
# Defaults otherwise: journal_mode delete, cache_size -2000, mmap_size 0.
# Run with PATH set to the SQLite build:
#   bash full_scan.sh
set -e

# pages db sql: run sql in a fresh sqlite3 process under strace and print
# each page-sized pread64 of the db file made by the connection that runs sql
pages() {
  local db=$1 sql=$2 pgsz
  pgsz=$(sqlite3 "$db" 'PRAGMA page_size')
  sqlite3 "$db" 'SELECT pageno, name, pagetype, path FROM dbstat' > map.txt
  strace -f -e trace=openat,close,pread64 -o trace.txt sqlite3 "$db" "$sql" > /dev/null
  sed 's/^[0-9]* *//' trace.txt | awk -v db="$db" -v pgsz="$pgsz" '
    FILENAME == "map.txt" { split($0, m, "|"); label[m[1]] = m[3] " " m[4]; next }
    /^openat\(/ && index($0, "/" db "\"") && /O_RDWR/ { fd = $NF; next }
    /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) fd = ""; next }
    /^pread64\(/ {
      f = $0; sub(/^pread64\(/, "", f); sub(/,.*/, "", f)
      n = split($0, a, ", "); size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
      if (f == fd && size == pgsz) {
        pg = off / pgsz + 1
        if (pg == 1) print "page 1 (sqlite_schema, schema load)"
        else print "page " pg " (" label[pg] ")"
      }
    }' map.txt -
}

sqlite3 bt.db "PRAGMA page_size = 512;
  CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < 8000)
  INSERT INTO t SELECT i, i FROM c;"

echo "== tree of t (dbstat)"
sqlite3 bt.db "SELECT 'level ' || lvl || ': ' || count(*) || ' ' || pagetype || ' pages, '
    || sum(ncell) || ' cells'
    || CASE pagetype WHEN 'internal' THEN ', children = cells + pages = ' || (sum(ncell) + count(*)) ELSE '' END
  FROM (SELECT (length(path) - 1) / 4 + 1 AS lvl, pagetype, ncell FROM dbstat WHERE name = 't')
  GROUP BY lvl ORDER BY lvl;
  SELECT 'tree pages = ' || count(*) FROM dbstat WHERE name = 't';
  EXPLAIN QUERY PLAN SELECT sum(v) FROM t;" | sed 's/^QUERY PLAN/plan:/; s/^`--/ /'

echo "== read order of: SELECT sum(v) FROM t (runs of leaves under one parent folded)"
pages bt.db 'SELECT sum(v) FROM t' > reads.txt
grep -v '^page 1 ' reads.txt | tr -d '()' | awk '
  function flush() {
    if (n_leaf) printf "reads %d-%d: %d leaves %s .. %s\n", first, NR - 1, n_leaf, p_first, p_last
    n_leaf = 0
  }
  $3 == "leaf" { if (!n_leaf) { first = NR; p_first = $4 }; n_leaf++; p_last = $4; next }
  { flush(); printf "read %d: page %d %s %s\n", NR, $2, $3, $4 }
  END { NR++; flush() }'
sqlite3 bt.db "SELECT path FROM dbstat WHERE name = 't'" > preorder.txt
grep -v '^page 1 ' reads.txt | tr -d '()' | awk '{ print $4 }' > read_paths.txt
echo "reads = $(wc -l < read_paths.txt), distinct pages = $(sort -u read_paths.txt | wc -l)"
if cmp -s read_paths.txt preorder.txt; then echo "read order == dbstat pre-order: yes"
else echo "read order == dbstat pre-order: no"; fi

echo "== page headers: first leaf and first interior page"
leaf=$(sqlite3 bt.db "SELECT pageno FROM dbstat WHERE name = 't' AND path = '/000/000/'")
inner=$(sqlite3 bt.db "SELECT pageno FROM dbstat WHERE name = 't' AND path = '/000/'")
python3 - "$leaf" "$inner" <<'PY'
import sys
data = open('bt.db', 'rb').read()
for pgno in map(int, sys.argv[1:]):
    p = data[(pgno - 1) * 512:pgno * 512]
    n_hdr = 8 if p[0] == 0x0d else 12
    print('page %d header (%d bytes): %s' % (pgno, n_hdr, p[:n_hdr].hex(' ')))
    fields = 'flag=0x%02x freeblock=%d ncell=%d content=%d frag=%d' % (
        p[0], int.from_bytes(p[1:3], 'big'), int.from_bytes(p[3:5], 'big'),
        int.from_bytes(p[5:7], 'big'), p[7])
    if n_hdr == 12:
        fields += ' right_child=%d' % int.from_bytes(p[8:12], 'big')
    print('  ' + fields)
PY
right=$(python3 -c "d = open('bt.db', 'rb').read(); o = ($inner - 1) * 512 + 8; print(int.from_bytes(d[o:o + 4], 'big'))")
sqlite3 bt.db "SELECT 'right_child page ' || pageno || ' is ' || pagetype || ' ' || path
  FROM dbstat WHERE name = 't' AND pageno = $right"
```

</details>

<details>
<summary>Output</summary>

```bash
bash full_scan.sh
# -> == tree of t (dbstat)
# -> level 1: 1 internal pages, 2 cells, children = cells + pages = 3
# -> level 2: 3 internal pages, 157 cells, children = cells + pages = 160
# -> level 3: 160 leaf pages, 8000 cells
# -> tree pages = 164
# -> plan:
# ->  SCAN t
# -> == read order of: SELECT sum(v) FROM t (runs of leaves under one parent folded)
# -> read 1: page 2 internal /
# -> read 2: page 67 internal /000/
# -> reads 3-58: 56 leaves /000/000/ .. /000/037/
# -> read 59: page 68 internal /001/
# -> reads 60-114: 55 leaves /001/000/ .. /001/036/
# -> read 115: page 132 internal /002/
# -> reads 116-164: 49 leaves /002/000/ .. /002/030/
# -> reads = 164, distinct pages = 164
# -> read order == dbstat pre-order: yes
# -> == page headers: first leaf and first interior page
# -> page 3 header (8 bytes): 0d 00 00 00 3f 00 87 00
# ->   flag=0x0d freeblock=0 ncell=63 content=135 frag=0
# -> page 67 header (12 bytes): 05 00 00 00 37 00 b8 00 00 00 00 3a
# ->   flag=0x05 freeblock=0 ncell=55 content=184 frag=0 right_child=58
# -> right_child page 58 is leaf /000/037/
```

</details>

Cây có 164 page, và lần quét đọc đúng 164 lần, mỗi page một lần. Thứ tự đọc trùng với thứ tự duyệt cây theo chiều sâu (pre-order) mà `dbstat` in. Page nhánh `/001/` được đọc ngay sau page lá cuối của `/000/`, đúng lúc cursor leo về page gốc rồi đi xuống nhánh kế tiếp. Header page lá 3 chỉ có 8 byte, không có con trỏ ngang. Header page nhánh 67 có thêm đúng 4 byte, và 4 byte đó trỏ xuống page con phải nhất 58, không trỏ sang ngang.

`ORDER BY id DESC` đi ngược cùng cây bằng `Last` và `Prev` ([`btree.c` dòng 5769](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5769)). Chương trình dưới đây in thứ tự đọc của lần quét ngược:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# A descending scan (OP_Last + OP_Prev) reads the tree in mirror order:
# root, right-most interior page, its leaves right to left, and so on.
# page_size 512; otherwise journal_mode delete, cache_size -2000, mmap_size 0.
# Run with PATH set to the SQLite build:
#   bash reverse_scan.sh
set -e

# pages db sql: run sql in a fresh sqlite3 process under strace and print
# each page-sized pread64 of the db file made by the connection that runs sql
pages() {
  local db=$1 sql=$2 pgsz
  pgsz=$(sqlite3 "$db" 'PRAGMA page_size')
  sqlite3 "$db" 'SELECT pageno, name, pagetype, path FROM dbstat' > map.txt
  strace -f -e trace=openat,close,pread64 -o trace.txt sqlite3 "$db" "$sql" > /dev/null
  sed 's/^[0-9]* *//' trace.txt | awk -v db="$db" -v pgsz="$pgsz" '
    FILENAME == "map.txt" { split($0, m, "|"); label[m[1]] = m[3] " " m[4]; next }
    /^openat\(/ && index($0, "/" db "\"") && /O_RDWR/ { fd = $NF; next }
    /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) fd = ""; next }
    /^pread64\(/ {
      f = $0; sub(/^pread64\(/, "", f); sub(/,.*/, "", f)
      n = split($0, a, ", "); size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
      if (f == fd && size == pgsz) {
        pg = off / pgsz + 1
        if (pg == 1) print "page 1 (sqlite_schema, schema load)"
        else print "page " pg " (" label[pg] ")"
      }
    }' map.txt -
}

sqlite3 bt.db "PRAGMA page_size = 512;
  CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < 8000)
  INSERT INTO t SELECT i, i FROM c;"

sql='SELECT v FROM t ORDER BY id DESC'
echo "== cursor opcodes of: $sql"
sqlite3 bt.db "EXPLAIN $sql" | awk '$2 ~ /^(Rewind|Last|Next|Prev|Sort)/ { print "  " $1 " " $2 }'

echo "== read order (runs of leaves under one parent folded)"
pages bt.db "$sql" > reads.txt
grep -v '^page 1 ' reads.txt | tr -d '()' | awk '
  function flush() {
    if (n_leaf) printf "reads %d-%d: %d leaves %s .. %s\n", first, NR - 1, n_leaf, p_first, p_last
    n_leaf = 0
  }
  $3 == "leaf" { if (!n_leaf) { first = NR; p_first = $4 }; n_leaf++; p_last = $4; next }
  { flush(); printf "read %d: page %d %s %s\n", NR, $2, $3, $4 }
  END { NR++; flush() }'
grep -v '^page 1 ' reads.txt | tr -d '()' | awk '{ print $4 }' > read_paths.txt
sqlite3 bt.db "SELECT path FROM dbstat WHERE name = 't'" | python3 -c '
import sys
paths = sys.stdin.read().split()
mirror = lambda p: [0xfff - int(c, 16) for c in p.strip("/").split("/") if c]
print("\n".join(sorted(paths, key=mirror)))' > mirror.txt
echo "reads = $(wc -l < read_paths.txt), distinct pages = $(sort -u read_paths.txt | wc -l)"
if cmp -s read_paths.txt mirror.txt; then echo "read order == mirror pre-order: yes"
else echo "read order == mirror pre-order: no"; fi
```

</details>

<details>
<summary>Output</summary>

```bash
bash reverse_scan.sh
# -> == cursor opcodes of: SELECT v FROM t ORDER BY id DESC
# ->   3 Last
# ->   6 Prev
# -> == read order (runs of leaves under one parent folded)
# -> read 1: page 2 internal /
# -> read 2: page 132 internal /002/
# -> reads 3-51: 49 leaves /002/030/ .. /002/000/
# -> read 52: page 68 internal /001/
# -> reads 53-107: 55 leaves /001/036/ .. /001/000/
# -> read 108: page 67 internal /000/
# -> reads 109-164: 56 leaves /000/037/ .. /000/000/
# -> reads = 164, distinct pages = 164
# -> read order == mirror pre-order: yes
```

</details>

Thứ tự là ảnh gương của lần quét xuôi: page gốc, page nhánh phải nhất, các page lá của nó từ phải sang trái, rồi tới page nhánh kế bên trái. Bytecode không có lệnh sắp xếp nào.

Page cha không bị đọc lại vì cursor giữ nó, không phải vì page cache còn giữ nó. Chương trình dưới đây kiểm điều đó bằng cách đổi đúng một đầu vào: `cache_size` mặc định, hay chỉ 1 page. Mỗi trường hợp quét một lần và quét hai lần trong cùng process:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The scan does not re-read parent pages because the cursor keeps them in its
# page stack, not because the page cache is large: one input changed,
# cache_size -2000 (default) vs cache_size 1. page_size 512, mmap_size 0.
# Run with PATH set to the SQLite build:
#   bash scan_cache.sh
set -e

# pages db sql: run sql in a fresh sqlite3 process under strace and print
# each page-sized pread64 of the db file made by the connection that runs sql
pages() {
  local db=$1 sql=$2 pgsz
  pgsz=$(sqlite3 "$db" 'PRAGMA page_size')
  sqlite3 "$db" 'SELECT pageno, name, pagetype, path FROM dbstat' > map.txt
  strace -f -e trace=openat,close,pread64 -o trace.txt sqlite3 "$db" "$sql" > /dev/null
  sed 's/^[0-9]* *//' trace.txt | awk -v db="$db" -v pgsz="$pgsz" '
    FILENAME == "map.txt" { split($0, m, "|"); label[m[1]] = m[3] " " m[4]; next }
    /^openat\(/ && index($0, "/" db "\"") && /O_RDWR/ { fd = $NF; next }
    /^close\(/ { c = $0; sub(/^close\(/, "", c); sub(/\).*/, "", c); if (c == fd) fd = ""; next }
    /^pread64\(/ {
      f = $0; sub(/^pread64\(/, "", f); sub(/,.*/, "", f)
      n = split($0, a, ", "); size = a[n-1]; off = a[n]; sub(/\).*/, "", off)
      if (f == fd && size == pgsz) {
        pg = off / pgsz + 1
        if (pg == 1) print "page 1 (sqlite_schema, schema load)"
        else print "page " pg " (" label[pg] ")"
      }
    }' map.txt -
}

sqlite3 bt.db "PRAGMA page_size = 512;
  CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < 8000)
  INSERT INTO t SELECT i, i FROM c;"
echo "tree pages of t = $(sqlite3 bt.db "SELECT count(*) FROM dbstat WHERE name = 't'")"

scan='SELECT sum(v) FROM t;'
for cache in 'cache_size = -2000' 'cache_size = 1'; do
  for n_scan in 1 2; do
    sql="PRAGMA $cache; $scan"
    [ "$n_scan" = 2 ] && sql="$sql $scan"
    pages bt.db "$sql" | grep -v '^page 1 ' > reads.txt
    printf '%-18s %d scan(s): reads = %3d, distinct = %3d, internal-page reads = %d, max reads of one page = %d\n' \
      "$cache" "$n_scan" "$(wc -l < reads.txt)" "$(sort -u reads.txt | wc -l)" \
      "$(grep -c internal reads.txt)" "$(sort reads.txt | uniq -c | sort -n | tail -1 | awk '{ print $1 }')"
  done
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash scan_cache.sh
# -> tree pages of t = 164
# -> cache_size = -2000 1 scan(s): reads = 164, distinct = 164, internal-page reads = 4, max reads of one page = 1
# -> cache_size = -2000 2 scan(s): reads = 164, distinct = 164, internal-page reads = 4, max reads of one page = 1
# -> cache_size = 1     1 scan(s): reads = 164, distinct = 164, internal-page reads = 4, max reads of one page = 1
# -> cache_size = 1     2 scan(s): reads = 328, distinct = 164, internal-page reads = 8, max reads of one page = 2
```

</details>

Với cache 1 page, một lần quét vẫn đọc mỗi page đúng một lần. Cursor giữ tham chiếu tới mọi page trong ngăn xếp, và chỉ bỏ tham chiếu tới page lá khi leo về page cha ([`btree.c` dòng 5513-5531](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5513-L5531)). Page đang được giữ là page "pinned", và page cache không thu hồi nó ([`pcache1.c` dòng 130-131](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c#L130-L131)): *"A page is pinned if it is not on the LRU list. To be "pinned" means that the page is in active use and must not be deallocated"*. Lần quét thứ hai thì đọc lại cả 164 page, vì cache 1 page không giữ được gì giữa hai câu truy vấn. Với cache mặc định 2000 KiB, lần quét thứ hai không đọc page nào.

## 6. Chèn và cân bằng

Chèn một row có hai bước. SQLite đi cây tới page lá mà khoá mới thuộc về (mục 5.1), rồi chèn cell vào đó theo thứ tự khoá. Nếu page không còn đủ chỗ, `balance()` sửa cây. Mục này đi theo đúng thứ tự trong source: cell tràn (6.1), vòng lặp `balance()` (6.2), rồi ba cách cân bằng (6.3 tới 6.5).

### 6.1. Cell tràn

`insertCellFast()` so kích thước cell cộng 2 byte con trỏ với chỗ trống `nFree` của page ([`btree.c` dòng 7448-7455](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L7448-L7455)). Đủ chỗ thì cell được ghi vào page. Thiếu chỗ thì page không bị sửa gì. Page chỉ nhớ con trỏ tới cell trong `apOvfl[]` và vị trí cell trong `aiOvfl[]`. Cell như vậy gọi là cell tràn (overflow cell). Đừng lẫn nó với overflow page ở [storage.md](../storage/storage.md) mục 8, nơi chứa phần cuối của một payload quá lớn. Page có cell tràn thì `sqlite3BtreeInsert()` gọi `balance()` ngay ([dòng 9656-9683](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9656-L9683)).

Chương trình dưới đây chèn các row `(i, i)` vào một bảng mới, lúc page gốc 2 còn là page lá duy nhất. Nó in chỗ trống của page 2 trước row 434 và row 435, cùng các dòng TRACE của hai lần chèn đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The insert that overflows the root leaf of a table, and depth 1 -> 2.
# Rows (i, i) fill page 2 until the next 10-byte cell no longer fits; that
# insert runs balance_deeper (copy root 2 into 3) and then balance_quick on
# page 3 (new right sibling 4). Defaults: page_size 4096, journal_mode delete,
# auto_vacuum none. Run with PATH set to the SQLite build:
#   bash root_split.sh
set -e
db=t.db
leaf() {
  sqlite3 $db "SELECT printf('  page %d %s ncell=%d unused=%d', pageno, pagetype, ncell, unused)
               FROM dbstat WHERE name='t' ORDER BY pageno;"
}
varint_len() {
  local n=$1 len=1
  while [ $n -gt 127 ]; do n=$((n >> 7)); len=$((len + 1)); done
  echo $len
}
int_size() {
  local n=$1
  if [ $n -le 1 ]; then echo 0
  elif [ $n -le 127 ]; then echo 1
  elif [ $n -le 32767 ]; then echo 2
  else echo 3; fi
}
sqlite3 $db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<433)
  INSERT INTO t SELECT i, i FROM c;"
echo "page_size $(sqlite3 $db 'PRAGMA page_size;')"
echo "433 rows:"; leaf
echo "insert row 434:"
sqlite3-trace $db "INSERT INTO t VALUES(434, 434);" | sed 's/^/  /'
leaf
n=435
payload=$((3 + $(int_size $n)))
cell=$(( $(varint_len $payload) + $(varint_len $n) + payload ))
free=$(sqlite3 $db "SELECT unused FROM dbstat WHERE name='t' AND pageno=2;")
echo "row $n: payload=$payload cell=$cell cell+pointer=$((cell + 2)) free=$free"
if [ $((cell + 2)) -gt $free ]; then echo "  $((cell + 2)) > $free: overflow cell"; fi
echo "insert row $n:"
sqlite3-trace $db "INSERT INTO t VALUES($n, $n);" | sed 's/^/  /'
leaf
python3 - <<'PY'
import struct
page = open('t.db', 'rb').read()[4096:8192]
flag = page[0]
ncell, content = struct.unpack('>HH', page[3:7])
right = struct.unpack('>I', page[8:12])[0]
print('page 2 header: %s' % page[:12].hex(' '))
print('  flag=0x%02x ncell=%d content=%d right_child=%d' % (flag, ncell, content, right))
ptr = struct.unpack('>H', page[12:14])[0]
key, i = 0, ptr + 4
while True:
    key = (key << 7) | (page[i] & 0x7f)
    i += 1
    if page[i - 1] < 0x80:
        break
cell = page[ptr:i]
print('cell at %d: %s' % (ptr, cell.hex(' ')))
print('  left_child=%d key=%d' % (struct.unpack('>I', cell[:4])[0], key))
PY
echo "rootpage of t: $(sqlite3 $db "SELECT rootpage FROM sqlite_schema WHERE name='t';")"
```

</details>

<details>
<summary>Output</summary>

```bash
bash root_split.sh
# -> page_size 4096
# -> 433 rows:
# ->   page 2 leaf ncell=433 unused=13
# -> insert row 434:
# ->   INSERT: table=2 nkey=434 ndata=5 page=2 new entry
# ->   page 2 leaf ncell=434 unused=3
# -> row 435: payload=5 cell=8 cell+pointer=10 free=3
# ->   10 > 3: overflow cell
# -> insert row 435:
# ->   INSERT: table=2 nkey=435 ndata=5 page=2 new entry
# ->   ALLOCATE: 3 from end of file
# ->   BALANCE: copy root 2 into 3
# ->   ALLOCATE: 4 from end of file
# ->   page 2 internal ncell=1 unused=4076
# ->   page 3 leaf ncell=434 unused=3
# ->   page 4 leaf ncell=1 unused=4078
# -> page 2 header: 05 00 00 00 01 0f fa 00 00 00 00 04
# ->   flag=0x05 ncell=1 content=4090 right_child=4
# -> cell at 4090: 00 00 00 03 83 32
# ->   left_child=3 key=434
# -> rootpage of t: 2
```

</details>

Row 434 cần 10 byte và page còn 13 byte, nên chỉ có một dòng `INSERT`. Sau đó page còn 3 byte. Row 435 cũng cần 10 byte, nên thành cell tràn, và vòng lặp `balance()` chạy ba lượt:

1. Page 2 là page gốc và có cell tràn, nên `balance_deeper()` chép nó sang page mới 3 (`ALLOCATE: 3`, `copy root 2 into 3`). Page 2 thành page nhánh rỗng, page con phải nhất là page 3 (mục 6.5).
2. Page 3 là page con duy nhất, tức page con phải nhất, của page 2, và cell tràn là cell cuối. `balance_quick()` mở page 4 chỉ chứa row 435 (`ALLOCATE: 4`) và không in dòng `BALANCE:` nào (mục 6.3).
3. Vòng lặp lên page 2. Page gốc không có cell tràn nên vòng lặp dừng, dù page 2 gần rỗng.

Page 2 sau đó có một cell, `(3, 434)`, và page con phải nhất là page 4. Số page gốc trong `sqlite_schema` vẫn là 2.

Khoá đã có trong cây thì `sqlite3BtreeInsert()` ghi đè cell cũ thay vì thêm cell mới. `UPDATE` không đổi rowid và `INSERT OR REPLACE` đều đi đường này, theo một trong ba cách:

1. Payload mới dài bằng payload cũ, và cursor đã giải mã cell của chính row đó. `btreeOverwriteCell()` chép payload mới đè lên payload cũ rồi trả về ngay, trước dòng TRACE ([dòng 9497-9505](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9497-L9505)).
2. Các lần ghi đè khác in dòng TRACE `overwrite` ([dòng 9577](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9577)). Cell mới dài bằng cell cũ thì được chép đè lên cell cũ tại chỗ ([dòng 9608-9645](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9608-L9645)).
3. Cell mới dài khác cell cũ thì `dropCell()` bỏ cell cũ, rồi `insertCellFast()` chèn cell mới như một lần chèn thường ([dòng 9647](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9647), [9656](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9656)). `balance()` chỉ chạy khi cell mới không vừa page và thành cell tràn ([dòng 9680-9683](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9680-L9683)).

Vì `balance()` chỉ chạy khi có cell tràn, ghi đè làm row ngắn đi không bao giờ gộp page, kể cả khi page còn chưa tới một phần ba đầy. Chương trình dưới đây chạy bốn lần ghi đè, mỗi lần trên một bản sao. Lần 1a `UPDATE` id 300 thành giá trị cùng kích thước, lần 1b `INSERT OR REPLACE` cùng row đó. Lần 2 `UPDATE` id 300 thành text 100 byte trên page lá 3 đang đầy. Lần 3 `UPDATE` mọi row của một page lá thành `NULL`. Các dòng `BALANCE:` được giải nghĩa ở mục 6.2.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Writing a key that already exists: UPDATE and INSERT OR REPLACE keep the
# rowid, so the row goes to sqlite3BtreeInsert() on the same key. Same size:
# rewritten in place (UPDATE returns before the TRACE line, REPLACE prints
# "overwrite"). Longer: dropCell + insertCellFast, balance() only because the
# new cell overflows. Shorter: no balance() at all, even below one third full.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash overwrite.sh
set -e
filt() { grep -E '^(INSERT: table=2 |BALANCE|ALLOCATE|FREE-PAGE)' | sed 's/^/  /' || true; }
leaves() {
  sqlite3 $1 "SELECT group_concat(pageno || '(' || ncell || ')', ' ')
    FROM (SELECT pageno, ncell FROM dbstat WHERE name = 't' AND pagetype = 'leaf' ORDER BY path);"
}
page_info() {
  sqlite3 -separator ' ' $1 "SELECT ncell, unused FROM dbstat WHERE name = 't' AND pageno = $2;"
}
# cell <db> <page> <index>: pointer, bytes and size of one cell of a table leaf
cell() {
  python3 - "$@" <<'PY'
import sys, struct
db, pg, ix = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
page = open(db, 'rb').read()[(pg - 1) * 4096:pg * 4096]
ptr = struct.unpack('>H', page[8 + 2 * ix:10 + 2 * ix])[0]
def varint(i):
    v = 0
    while True:
        v = (v << 7) | (page[i] & 0x7f)
        i += 1
        if page[i - 1] < 0x80:
            return v, i
n, i = varint(ptr)
key, i = varint(i)
size = i - ptr + n
print('%d %d %d %s' % (ptr, size, key, page[ptr:ptr + size].hex(' ')))
PY
}

sqlite3 base.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"
echo "1000 rows (i, i), leaves in key order: $(leaves base.db)"

# same_size <copy> <statement>: one same-size write of id 300 on a fresh copy
same_size() {
  cp base.db $1
  read n u <<< "$(page_info $1 3)"; read p s k b <<< "$(cell $1 3 299)"
  echo "  before: page 3 ncell=$n unused=$u, id $k cell at $p size $s: $b"
  out=$(sqlite3-trace $1 "$2")
  echo "  trace lines: $(grep -c . <<< "$out" || true)"
  filt <<< "$out"
  read n u <<< "$(page_info $1 3)"; read p s k b <<< "$(cell $1 3 299)"
  echo "  after:  page 3 ncell=$n unused=$u, id $k cell at $p size $s: $b"
}
echo "case 1a: UPDATE t SET v = 30000 WHERE id = 300 (300 and 30000: serial type 2, 2 bytes)"
same_size c1a.db "UPDATE t SET v = 30000 WHERE id = 300;"
echo "case 1b: INSERT OR REPLACE INTO t VALUES(300, 30000)"
same_size c1b.db "INSERT OR REPLACE INTO t VALUES(300, 30000);"

echo "case 2: UPDATE t SET v = printf('v%099d', 300) WHERE id = 300 (100-byte text)"
cp base.db c2.db
read n u <<< "$(page_info c2.db 3)"; read p s k b <<< "$(cell c2.db 3 299)"
# new record: header 1 (length) + 1 (id NULL) + 2 (serial type 2*100+13=213) + 100 body
payload=$((1 + 1 + 2 + 100))
new_cell=$((1 + 2 + payload))
free=$((u + s + 2))
echo "  page 3: unused $u + old cell $s + pointer 2 = $free free after dropCell"
echo "  new cell = 1 + 2 + payload $payload = $new_cell, + pointer 2 = $((new_cell + 2)) > $free: overflow cell"
sqlite3-trace c2.db "UPDATE t SET v = printf('v%099d', 300) WHERE id = 300;" | filt
echo "  leaves after (page cells used_bytes): $(sqlite3 c2.db "SELECT group_concat(pageno || ' ' || ncell || ' ' || (4096 - 8 - unused), ', ')
  FROM (SELECT * FROM dbstat WHERE name = 't' AND pagetype = 'leaf' ORDER BY path);")"
echo "  page_count $(sqlite3 base.db 'PRAGMA page_count;') -> $(sqlite3 c2.db 'PRAGMA page_count;')"

echo "case 3: 200 rows (i, 100-byte text), UPDATE every row of leaf P to v = NULL"
sqlite3 c3.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<200)
  INSERT INTO t SELECT i, printf('%0100d', i) FROM c;"
cp c3.db c3_delete.db
read pg first n u <<< "$(sqlite3 -separator ' ' c3.db "
  SELECT pageno, 1 + (SELECT sum(ncell) FROM dbstat d2 WHERE d2.name = 't'
    AND d2.pagetype = 'leaf' AND d2.path < d1.path), ncell, unused
  FROM dbstat d1 WHERE name = 't' AND path = '/002/';")"
last=$((first + n - 1))
pages=$(sqlite3 c3.db 'PRAGMA page_count;')
echo "  leaves: $(leaves c3.db); P = page $pg ids $first..$last ncell=$n unused=$u"
trace=$(sqlite3-trace c3.db "UPDATE t SET v = NULL WHERE id BETWEEN $first AND $last;")
ow=$(grep -c '^INSERT: table=2 .* overwrite$' <<< "$trace" || true)
ne=$(grep -c '^INSERT: table=2 .* new entry$' <<< "$trace" || true)
bal=$(grep -c '^BALANCE' <<< "$trace" || true)
echo "  UPDATE trace: overwrite lines=$ow, new entry lines=$ne, BALANCE lines=$bal"
read n u <<< "$(page_info c3.db $pg)"; read p s k b <<< "$(cell c3.db $pg 0)"
echo "  P after: ncell=$n unused=$u; id $k cell size $s: $b; 4096 - 8 - $n * ($s + 2) = $((4096 - 8 - n * (s + 2)))"
if [ $((3 * u)) -gt 8192 ]; then over=true; else over=false; fi
echo "  3 * unused = $((3 * u)) > 8192: $over"
echo "  page_count before $pages after $(sqlite3 c3.db 'PRAGMA page_count;')"
trace=$(sqlite3-trace c3_delete.db "DELETE FROM t WHERE id BETWEEN $first AND $last;")
bal=$(grep -c '^BALANCE' <<< "$trace" || true)
fin=$(grep -c '^BALANCE: finished' <<< "$trace" || true)
echo "  DELETE of the same rows on a copy: BALANCE lines=$bal (finished=$fin), leaves after: $(leaves c3_delete.db)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash overwrite.sh
# -> 1000 rows (i, i), leaves in key order: 3(434) 4(408) 5(158)
# -> case 1a: UPDATE t SET v = 30000 WHERE id = 300 (300 and 30000: serial type 2, 2 bytes)
# ->   before: page 3 ncell=434 unused=3, id 300 cell at 1951 size 8: 05 82 2c 03 00 02 01 2c
# ->   trace lines: 0
# ->   after:  page 3 ncell=434 unused=3, id 300 cell at 1951 size 8: 05 82 2c 03 00 02 75 30
# -> case 1b: INSERT OR REPLACE INTO t VALUES(300, 30000)
# ->   before: page 3 ncell=434 unused=3, id 300 cell at 1951 size 8: 05 82 2c 03 00 02 01 2c
# ->   trace lines: 1
# ->   INSERT: table=2 nkey=300 ndata=5 page=3 overwrite
# ->   after:  page 3 ncell=434 unused=3, id 300 cell at 1951 size 8: 05 82 2c 03 00 02 75 30
# -> case 2: UPDATE t SET v = printf('v%099d', 300) WHERE id = 300 (100-byte text)
# ->   page 3: unused 3 + old cell 8 + pointer 2 = 13 free after dropCell
# ->   new cell = 1 + 2 + payload 104 = 107, + pointer 2 = 109 > 13: overflow cell
# ->   INSERT: table=2 nkey=300 ndata=104 page=3 overwrite
# ->   BALANCE: old: 3(nc=433) 4(nc=408) 5(nc=158)
# ->   BALANCE: new: 3(3484 nc=364) 4(3480 nc=348) 5(2880 nc=288) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=3 new=3 cells=1000
# ->   leaves after (page cells used_bytes): 3 364 3484, 4 348 3480, 5 288 2880
# ->   page_count 5 -> 5
# -> case 3: 200 rows (i, 100-byte text), UPDATE every row of leaf P to v = NULL
# ->   leaves: 3(37) 4(37) 5(37) 6(37) 7(37) 8(15); P = page 5 ids 75..111 ncell=37 unused=92
# ->   UPDATE trace: overwrite lines=37, new entry lines=0, BALANCE lines=0
# ->   P after: ncell=37 unused=3829; id 75 cell size 5: 03 4b 03 00 00; 4096 - 8 - 37 * (5 + 2) = 3829
# ->   3 * unused = 11487 > 8192: true
# ->   page_count before 8 after 8
# ->   DELETE of the same rows on a copy: BALANCE lines=3 (finished=1), leaves after: 3(37) 4(31) 5(19) 6(24) 7(37) 8(15)
```

</details>

Lần 1a không có dòng TRACE nào. Cell của id 300 vẫn ở offset 1951, chỉ hai byte cuối đổi từ `01 2c` (300) thành `75 30` (30000). `UPDATE` vì thế đi cách 1. Lần 1b in `overwrite` và cho ra đúng cùng các byte đó theo cách 2.

Ở lần 2, page 3 chỉ còn 3 byte trống. Bỏ cell cũ trả lại 8 byte cell và 2 byte con trỏ, tổng 13 byte, trong khi cell mới cần 109 byte. Theo cách 3, cell mới thành cell tràn, và `balance_nonroot()` chia lại cả ba page lá: 433 + 408 + 158 cell cũ cộng 1 cell tràn là 1000 cell. Page 3 là con đầu, nên nhóm page anh em là con 0, 1 và 2 (mục 6.4).

Ở lần 3, mỗi cell của page P còn 5 byte, và P còn 3829 byte trống. $3 \cdot 3829 = 11487 > 8192$, tức P chưa tới một phần ba đầy, mà không có lần cân bằng nào và số page giữ nguyên 8. Xoá chính 37 row đó trên một bản sao thì `balance()` chạy, như ở mục 8.1.

### 6.2. Vòng lặp balance()

`balance()` là một vòng lặp, đi từ page của cursor lên dần page gốc ([`btree.c` dòng 9130-9258](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9130-L9258)). Một page cần cân bằng khi nó có cell tràn, hay khi chỗ trống vượt hai phần ba vùng dùng được, tức page còn chưa tới một phần ba đầy:

$$\texttt{rebalance} \iff \texttt{nOverflow} > 0 \ \lor\ 3 \cdot \texttt{nFree} > 2U$$

Ở đây $U$ là usable size, 4096 byte trong note này. Mỗi lượt của vòng lặp chọn việc làm theo page đang xét:

<div align="center">

| Page đang xét | Việc làm | Dòng trong `btree.c` |
|:---|:---|:---|
| Không cần cân bằng | Dừng vòng lặp | [9143-9148](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9143-L9148) |
| Page gốc, có cell tràn | `balance_deeper()`, rồi xét page con mới ở lượt sau | [9149-9166](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9149-L9166) |
| Page gốc, không có cell tràn | Dừng: page gốc thiếu cell không được cân bằng ở đây | [9167-9169](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9167-L9169) |
| Page khác, đủ năm điều kiện dưới đây | `balance_quick()` | [9185-9206](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9185-L9206) |
| Page khác, các trường hợp còn lại | `balance_nonroot()` trên page đó và tối đa hai page anh em | [9228-9229](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9228-L9229) |

</div>

Năm điều kiện của `balance_quick()` là:

1. Page là page lá của table B-tree (`intKeyLeaf`).
2. Page có đúng một cell tràn.
3. Cell tràn đứng sau cell cuối của page (`aiOvfl[0] == nCell`), tức khoá mới lớn hơn mọi khoá trên page.
4. Page cha không phải page 1.
5. Page là page con phải nhất của page cha (`pParent->nCell == iIdx`).

Sau `balance_quick()` hay `balance_nonroot()`, vòng lặp lên page cha ([dòng 9245-9253](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9245-L9253)). Lý do là cân bằng page con thêm hay bớt khoá chia ở page cha, nên page cha có thể tràn hay thiếu. Cây chỉ cao thêm khi vòng lặp xử lý page gốc (`balance_deeper()`), nên mọi page lá luôn cùng độ sâu. Hình dưới vẽ vòng lặp đó:

<p align="center">
  <img src="images/balance_loop.svg" alt="Sơ đồ vòng lặp balance(): xét page của cursor; không có cell tràn và chỗ trống không quá hai phần ba thì dừng; page gốc có cell tràn thì balance_deeper rồi xét page con mới; page gốc không tràn thì dừng; page khác đủ năm điều kiện thì balance_quick, còn lại thì balance_nonroot; sau đó lên page cha và lặp lại">
</p>

Các quyết định này không hiện ra ở CLI thường. `btree.c` có sẵn lệnh `TRACE` ở từng bước, nhưng chúng bị tắt bằng `#if 0` ([dòng 28-33](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L28-L33)). Chương trình dưới đây đổi đúng dòng đó trong amalgamation thành `#if 1` và dựng `sqlite3-trace`. Các lab dùng TRACE trong note đều chạy bằng CLI này.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Build sqlite3-trace: the 3.53.4 CLI with the TRACE() lines of btree.c
# turned on. btree.c guards its trace switch with "#if 0"; this script flips
# that one guard in a copy of the amalgamation and compiles the CLI from it.
# Run in a directory that holds the 3.53.4 amalgamation (sqlite3.c, sqlite3.h
# and shell.c, as made by "make sqlite3.c sqlite3"):
#   bash build_trace.sh
set -e
python3 - <<'PY'
src = open('sqlite3.c').read()
old = '#if 0\nint sqlite3BtreeTrace=1;'
assert src.count(old) == 1
open('sqlite3-trace.c', 'w').write(src.replace(old, '#if 1\nint sqlite3BtreeTrace=1;'))
PY
diff sqlite3.c sqlite3-trace.c || true
gcc -O2 -DSQLITE_THREADSAFE=0 -DSQLITE_ENABLE_DBSTAT_VTAB shell.c sqlite3-trace.c -lm -o sqlite3-trace
./sqlite3-trace --version | cut -c1-30
# Every b-tree insert now prints a line: the schema row goes to table 1
# (sqlite_schema), the row of t to table 2 (the root page of t).
./sqlite3-trace :memory: "CREATE TABLE t(id INTEGER PRIMARY KEY, v); INSERT INTO t VALUES(1, 'a');"
```

</details>

<details>
<summary>Output</summary>

```bash
bash build_trace.sh
# -> 73253c73253
# -> < #if 0
# -> ---
# -> > #if 1
# -> 3.53.4 2026-07-24 19:02:57 bf7
# -> ALLOCATE: 2 from end of file
# -> INSERT: table=1 nkey=1 ndata=6 page=1 new entry
# -> INSERT: table=1 nkey=1 ndata=55 page=1 overwrite
# -> INSERT: table=2 nkey=1 ndata=4 page=2 new entry
```

</details>

`ALLOCATE: 2` là page gốc mới của bảng `t`. Mỗi lần chèn vào một B-tree in một dòng `INSERT` ([dòng 9577](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9577)) với bốn trường và một chữ cuối:

<div align="center">

| Trường | Nghĩa |
|:---|:---|
| `table` | Page gốc của cây |
| `nkey` | Rowid với table B-tree, độ dài record với index B-tree |
| `ndata` | Độ dài record với table B-tree. Không mang nghĩa với index B-tree |
| `page` | Page lá mà cursor đang đứng |
| `new entry`, `overwrite` | Khoá mới, hay khoá đã có bị ghi đè (mục 6.1) |

</div>

Với index B-tree, `OP_IdxInsert` không gán trường `nData` mà TRACE in ra ([`vdbe.c` dòng 6570-6590](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L6570-L6590)), nên số sau `ndata=` là giá trị rác. Độ dài record của index B-tree là `nkey`. Ở đây row của `sqlite_schema` được chèn hai lần. `sqlite3StartTable()` ghi một bản giữ chỗ 6 byte ([`build.c` dòng 1357](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L1357)), rồi bản cuối 55 byte ghi đè lên (`overwrite`). Row `(1, 'a')` của bảng `t` có record 4 byte.

Các dòng TRACE còn lại cho thấy việc cân bằng và việc cấp page:

<div align="center">

| Dòng | Nghĩa | Dòng trong `btree.c` |
|:---|:---|:---|
| `BALANCE: old: P(nc=N) ...` | Ba ô: page anh em đầu vào và số cell trước khi cân bằng, không tính cell tràn. `0(nc=0)` là ô bỏ trống | [8656](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8656) |
| `BALANCE: new: P(S nc=N) ...` | Năm ô: page đầu ra, S byte cell và con trỏ cell, N cell. `0(0 nc=0)` là ô bỏ trống | [8740](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8740) |
| `BALANCE: finished: old=a new=b cells=c` | Số page vào, số page ra, và số cell đem chia, kể cả cell tràn và khoá chia lấy từ page cha (mục 6.4) | [8994](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8994) |
| `BALANCE: copy root X into Y` | `balance_deeper()` chép page gốc X sang page con mới Y (mục 6.5) | [9079](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9079) |
| `ALLOCATE: P from end of file` | Page P được cấp ở cuối file, vì freelist rỗng | [6540-6541](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6540-L6541), [6811](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6811) |
| `FREE-PAGE: P ...` | Page P vào freelist, làm trunk page hay leaf page của freelist ([storage.md](../storage/storage.md) mục 10) | [6939](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6939), [6960](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L6960) |

</div>

Một lần chèn có thể kéo vòng lặp qua nhiều tầng. Khi bảng `(i, i)` có hơn 434 row, page gốc đã là page nhánh. Chương trình dưới đây nạp bảng đó tới khi page gốc chỉ còn thiếu một khoá chia là tràn. Rồi nó chèn row kế tiếp và in các dòng TRACE của đúng lần chèn đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Depth 2 -> 3: ascending rows (i, i) until the root interior page 2 is full.
# The next insert overflows a leaf (balance_quick), the new divider overflows
# the root (balance_deeper: copy root 2 into a new page), and that copy is
# split by balance_nonroot, all inside one call of balance().
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash root_interior_split.sh
set -e
db=t.db
n=160183
shape() {
  sqlite3 $db "SELECT printf('  depth %d, pages %d, root ncell %d unused %d, rootpage %d',
      (SELECT max(length(path) - length(replace(path, '/', ''))) FROM dbstat WHERE name='t'),
      (SELECT count(*) FROM dbstat WHERE name='t'),
      ncell, unused, (SELECT rootpage FROM sqlite_schema WHERE name='t'))
    FROM dbstat WHERE name='t' AND pageno=2;"
}
sqlite3 $db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<$((n - 1)))
  INSERT INTO t SELECT i, i FROM c;"
echo "rows 1..$((n - 1)):"; shape
sqlite3 $db "SELECT max(id) FROM t;" > last_key
python3 - <<'PY'
import struct
page = open('t.db', 'rb').read()[4096:8192]
ncell = struct.unpack('>H', page[3:5])[0]
count = {}
for k in range(ncell):
    ptr = struct.unpack('>H', page[12 + 2 * k:14 + 2 * k])[0]
    i = ptr + 4
    while page[i] & 0x80:
        i += 1
    v = i + 1 - (ptr + 4)
    count[v] = count.get(v, 0) + 1
used = 0
for v in sorted(count):
    size = 4 + v + 2
    used += count[v] * size
    print('  dividers with %d-byte key: %d x (4 + %d + 2) = %d bytes' % (v, count[v], v, count[v] * size))
usable = 4096 - 12
key = int(open('last_key').read())
v = 1
while key >> (7 * v):
    v += 1
need = 4 + v + 2
print('  next divider: key %d (%d-byte varint) needs 4 + %d + 2 = %d bytes' % (key, v, v, need))
print('  used %d of %d, free %d; it fits: %s' % (used, usable, usable - used, usable - used >= need))
print('  all 9-byte: %d / 9 = %d cells, all 8-byte: %d / 8 = %d cells' % (usable, usable // 9, usable, usable // 8))
PY
echo "insert row $n:"
sqlite3-trace $db "INSERT INTO t VALUES($n, $n);" | sed 's/^/  /'
shape
sqlite3 $db "SELECT printf('  page %d %s ncell %d', pageno, pagetype, ncell)
             FROM dbstat WHERE name='t' AND pageno IN (2, 461, 462, 463, 464) ORDER BY pageno;"
sqlite3 $db "SELECT '  cells in pages 2, 463, 464: ' || sum(ncell)
             FROM dbstat WHERE name='t' AND pageno IN (2, 463, 464);"
python3 - <<'PY'
page = open('t.db', 'rb').read()[4096:8192]
print('  page 2 flag byte 0x%02x' % page[0])
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash root_interior_split.sh
# -> rows 1..160182:
# ->   depth 2, pages 460, root ncell 458 unused 2, rootpage 2
# ->   dividers with 2-byte key: 40 x (4 + 2 + 2) = 320 bytes
# ->   dividers with 3-byte key: 418 x (4 + 3 + 2) = 3762 bytes
# ->   next divider: key 160182 (3-byte varint) needs 4 + 3 + 2 = 9 bytes
# ->   used 4082 of 4084, free 2; it fits: False
# ->   all 9-byte: 4084 / 9 = 453 cells, all 8-byte: 4084 / 8 = 510 cells
# -> insert row 160183:
# ->   INSERT: table=2 nkey=160183 ndata=6 page=461 new entry
# ->   ALLOCATE: 462 from end of file
# ->   ALLOCATE: 463 from end of file
# ->   BALANCE: copy root 2 into 463
# ->   BALANCE: old: 463(nc=458) 0(nc=0) 0(nc=0)
# ->   ALLOCATE: 464 from end of file
# ->   BALANCE: new: 463(2048 nc=232) 464(2034 nc=226) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=1 new=2 cells=459
# ->   depth 3, pages 463, root ncell 1 unused 4075, rootpage 2
# ->   page 2 internal ncell 1
# ->   page 461 leaf ncell 340
# ->   page 462 leaf ncell 1
# ->   page 463 internal ncell 232
# ->   page 464 internal ncell 226
# ->   cells in pages 2, 463, 464: 459
# ->   page 2 flag byte 0x05
```

</details>

Page gốc đang giữ 458 khoá chia: 40 khoá 2 byte và 418 khoá 3 byte, dùng 4082 trong 4084 byte. Row 160183 chạy một lần `balance()` qua bốn lượt:

1. Page lá 461 đầy và khoá mới lớn nhất, nên `balance_quick()` mở page lá 462. Khoá chia mới cần 9 byte nhưng page gốc chỉ còn 2 byte, nên nó thành cell tràn của page gốc.
2. Page gốc có cell tràn, nên `balance_deeper()` chép page gốc sang page 463.
3. Page 463 là page nhánh, không phải page lá của table B-tree, nên không đủ điều kiện quick. `balance_nonroot()` chia 459 cell thành page 463 với 232 cell, page 464 với 226 cell, và 1 khoá chia đưa lên page gốc.
4. Page gốc còn một cell và không tràn, nên vòng lặp dừng.

Cây từ 2 tầng thành 3 tầng, và page gốc vẫn là page 2.

### 6.3. balance_quick

`balance_quick()` xử lý việc chèn khoá lớn nhất vào cuối cây ([`btree.c` dòng 7985-7999](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L7985-L7999)). Đây là trường hợp của các `INSERT` để SQLite tự cấp rowid: rowid tự cấp là rowid lớn nhất đang có cộng 1, trừ khi rowid đó đã là số nguyên dương lớn nhất ([`vdbe.c` dòng 5612-5615](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L5612-L5615)). Comment trong source nói rõ ý đồ: *"Instead of trying to balance the 3 right-most leaf pages, just add a new page to the right-hand side and put the one new entry in that page. This leaves the right side of the tree somewhat unbalanced. But odds are that we will be inserting new entries at the end soon afterwards so the nearly empty page will quickly fill up"*.

Hàm ghi ba thứ:

1. Một page lá mới chỉ chứa cell tràn ([dòng 8025-8045](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8025-L8045)).
2. Một khoá chia mới bằng rowid lớn nhất của page cũ, chèn vào cuối page cha, với page con trái là page cũ ([dòng 8068-8091](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8068-L8091)).
3. Số page con phải nhất trong header của page cha, đổi sang page mới ([dòng 8093-8094](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8093-L8094)).

Page cũ không bị đụng tới, nên vẫn đầy. Hình dưới so một lần append với một lần chèn chỉ khác đúng một điều kiện, lấy số từ lab ngay sau:

<p align="center">
  <img src="images/quick_vs_nonroot.svg" alt="Bốn page lá 3, 4, 5, 6 với 421, 408, 408, 408 cell. Chèn id 3292, lớn nhất, đi balance_quick: page 6 giữ 408 cell, page mới 7 nhận 1 cell. Chèn id 3289, cũng vào page 6 nhưng không phải lớn nhất, đi balance_nonroot: page 4, 5, 6 và page mới 7 còn 358, 357, 306 và 204 cell">
</p>

Chương trình dưới đây dựng bảng 1645 row với id chẵn từ 2 tới 3290, nên có bốn page lá đầy. Rồi nó thử ba lần chèn, mỗi lần trên một bản sao: id 3292 ở cuối bảng, id 3289 cũng rơi vào page lá cuối nhưng không phải lớn nhất, và id 1001 ở giữa bảng.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# balance_quick versus balance_nonroot on a table B-tree. The table holds even
# ids 2..3290 only, so every leaf except the first is full and odd ids are
# gaps. Three inserts run on copies of the same file:
#   append  id 3292: largest key, lands on the full right-most leaf
#   A       id 3289: same leaf, but not the largest key
#   B       id 1001: a full leaf in the middle of the tree
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash quick_or_nonroot.sh
set -e
leaves() {
  sqlite3 $1 "SELECT '  leaves ' || group_concat(pageno || ':' || ncell || '/' || unused, ' ')
              FROM (SELECT pageno, ncell, unused FROM dbstat
                    WHERE name='t' AND pagetype='leaf' ORDER BY pageno);"
}
sqlite3 base.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1645)
  INSERT INTO t SELECT 2*i, 2*i FROM c;"
echo "leaves are page:ncell/unused; a new row needs 8 + 2 = 10 bytes"
for c in append:3292 A:3289 B:1001; do
  name=${c%%:*}; id=${c##*:}
  cp base.db $name.db
  echo "case $name: insert id $id"
  sqlite3 $name.db "SELECT '  keys larger than $id: ' || count(*) FROM t WHERE id > $id;"
  leaves $name.db
  sqlite3-trace $name.db "INSERT INTO t VALUES($id, $id);" | grep -E '^(INSERT|ALLOCATE|BALANCE)' | sed 's/^/  /'
  leaves $name.db
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash quick_or_nonroot.sh
# -> leaves are page:ncell/unused; a new row needs 8 + 2 = 10 bytes
# -> case append: insert id 3292
# ->   keys larger than 3292: 0
# ->   leaves 3:421/4 4:408/8 5:408/8 6:408/8
# ->   INSERT: table=2 nkey=3292 ndata=5 page=6 new entry
# ->   ALLOCATE: 7 from end of file
# ->   leaves 3:421/4 4:408/8 5:408/8 6:408/8 7:1/4078
# -> case A: insert id 3289
# ->   keys larger than 3289: 1
# ->   leaves 3:421/4 4:408/8 5:408/8 6:408/8
# ->   INSERT: table=2 nkey=3289 ndata=5 page=6 new entry
# ->   BALANCE: old: 4(nc=408) 5(nc=408) 6(nc=408)
# ->   ALLOCATE: 7 from end of file
# ->   BALANCE: new: 4(3580 nc=358) 5(3570 nc=357) 6(3060 nc=306) 7(2040 nc=204) 0(0 nc=0)
# ->   BALANCE: finished: old=3 new=4 cells=1225
# ->   leaves 3:421/4 4:358/508 5:357/518 6:306/1028 7:204/2048
# -> case B: insert id 1001
# ->   keys larger than 1001: 1145
# ->   leaves 3:421/4 4:408/8 5:408/8 6:408/8
# ->   INSERT: table=2 nkey=1001 ndata=5 page=4 new entry
# ->   BALANCE: old: 3(nc=421) 4(nc=408) 5(nc=408)
# ->   ALLOCATE: 7 from end of file
# ->   BALANCE: new: 3(3584 nc=371) 4(3570 nc=357) 5(3060 nc=306) 7(2040 nc=204) 0(0 nc=0)
# ->   BALANCE: finished: old=3 new=4 cells=1238
# ->   leaves 3:371/504 4:357/518 5:306/1028 6:408/8 7:204/2048
```

</details>

Id 3292 đủ năm điều kiện. TRACE chỉ có `ALLOCATE: 7`, page 6 giữ nguyên 408 cell, và page 7 nhận đúng 1 cell. Id 3289 rơi vào cùng page 6, nhưng còn khoá 3290 lớn hơn nó, nên cell tràn ở vị trí 407 chứ không ở cuối. Điều kiện 3 sai, và `balance_nonroot()` chia lại 1225 cell của page 4, 5, 6 thành bốn page. Id 1001 rơi vào page 4, không phải con phải nhất, nên sai cả điều kiện 3 lẫn điều kiện 5.

Điều kiện 1 loại mọi index B-tree, kể cả bảng `WITHOUT ROWID`. Chương trình dưới đây chèn cùng các row `(k, k)` tăng dần vào một bảng `WITHOUT ROWID`:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Ascending appends into a WITHOUT ROWID table (an index B-tree). balance()
# never takes balance_quick here (pPage->intKeyLeaf is 0), so every overflow of
# the right-most leaf goes to balance_nonroot. Rows are (k, k).
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build:
#   bash index_append.sh
set -e
db=w.db
pages() {
  sqlite3 $db "SELECT '  ' || group_concat(pageno || ':' || pagetype || ':' || ncell, ' ')
               || ' (cells ' || sum(ncell) || ', rows ' || (SELECT count(*) FROM w) || ')'
               FROM (SELECT pageno, pagetype, ncell FROM dbstat WHERE name='w' ORDER BY pageno);"
}
stage() {
  sqlite3-trace $db "WITH RECURSIVE c(i) AS (SELECT $1 UNION ALL SELECT i+1 FROM c WHERE i<$2)
                     INSERT INTO w SELECT i, i FROM c;" > stage.trace
  echo "rows $1..$2: $(grep -c '^BALANCE: finished' stage.trace || true) balance_nonroot," \
       "$(grep -c '^ALLOCATE' stage.trace || true) ALLOCATE"
}
one() {
  echo "insert row $1:"
  sqlite3-trace $db "INSERT INTO w VALUES($1, $1);" | grep -v '^INSERT' | sed 's/^/  /'
  pages
}
sqlite3 $db "CREATE TABLE w(k INTEGER PRIMARY KEY, v INTEGER) WITHOUT ROWID;"
stage 1 434
pages
one 435
stage 436 639
pages
one 640
stage 641 843
pages
one 844
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_append.sh
# -> rows 1..434: 0 balance_nonroot, 0 ALLOCATE
# ->   2:leaf:434 (cells 434, rows 434)
# -> insert row 435:
# ->   ALLOCATE: 3 from end of file
# ->   BALANCE: copy root 2 into 3
# ->   BALANCE: old: 3(nc=434) 0(nc=0) 0(nc=0)
# ->   ALLOCATE: 4 from end of file
# ->   BALANCE: new: 3(2044 nc=230) 4(2040 nc=204) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=1 new=2 cells=435
# ->   2:internal:1 3:leaf:230 4:leaf:204 (cells 435, rows 435)
# -> rows 436..639: 0 balance_nonroot, 0 ALLOCATE
# ->   2:internal:1 3:leaf:230 4:leaf:408 (cells 639, rows 639)
# -> insert row 640:
# ->   BALANCE: old: 3(nc=230) 4(nc=408) 0(nc=0)
# ->   BALANCE: new: 3(3074 nc=333) 4(3060 nc=306) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=2 new=2 cells=640
# ->   2:internal:1 3:leaf:333 4:leaf:306 (cells 640, rows 640)
# -> rows 641..843: 6 balance_nonroot, 0 ALLOCATE
# ->   2:internal:1 3:leaf:434 4:leaf:408 (cells 843, rows 843)
# -> insert row 844:
# ->   BALANCE: old: 3(nc=434) 4(nc=408) 0(nc=0)
# ->   ALLOCATE: 5 from end of file
# ->   BALANCE: new: 3(3064 nc=332) 4(3060 nc=306) 5(2040 nc=204) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=2 new=3 cells=844
# ->   2:internal:2 3:leaf:332 4:leaf:306 5:leaf:204 (cells 844, rows 844)
```

</details>

Ngay lần tràn đầu tiên, page lá đã bị chia đôi: 230 và 204 entry, chứ không phải 434 và 1. `cells=435` là 434 entry cũ cộng 1 entry tràn. Sau khi chia, 230 + 204 = 434 entry nằm ở hai page lá, và 1 entry lên page gốc làm khoá chia. Ở index B-tree, khoá chia là entry thật (mục 4.2 và mục 6.4). Khi page phải đầy lại, `balance_nonroot()` dồn entry sang page trái mà không thêm page nào. Page mới chỉ xuất hiện khi hai page đều đầy, ở row 844. Mọi `ALLOCATE` đều nằm giữa `BALANCE: old` và `BALANCE: new`, không có lần nào đứng riêng như ở bảng có rowid.

> `balance_quick()` chỉ dành cho page lá của table B-tree. Index và bảng `WITHOUT ROWID` không bao giờ đi đường này, kể cả khi khoá tăng dần.

### 6.4. balance_nonroot

`balance_nonroot()` xử lý mọi trường hợp còn lại ([`btree.c` dòng 8206-8216](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8206-L8216)): *"This routine redistributes cells on the iParentIdx'th child of pParent (hereafter "the page") and up to 2 siblings so that all pages have about the same amount of free space"*. Comment còn viết: *"The number of siblings of the page might be increased or decreased by one or two in an effort to keep pages nearly full but not over full"*. Số page anh em mỗi bên và tổng số page tham gia là hai hằng số `NN = 1` và `NB = 3` ([dòng 7519-7520](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L7519-L7520)).

Hàm làm theo bảy bước:

<div align="center">

| Bước | Việc làm | Dòng trong `btree.c` |
|:---|:---|:---|
| 1. Chọn page anh em | Cha có dưới 2 cell: lấy mọi page con. Page là con đầu: con 0, 1, 2. Page là con cuối: ba con cuối. Còn lại: con trước, chính page, con sau. Với cờ `bBulk`: hai page thay vì ba (mục 7.2) | [8311-8325](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8311-L8325) |
| 2. Gom cell | Mọi cell của các page anh em theo thứ tự khoá, kể cả cell tràn. Khoá chia giữa chúng bị gỡ khỏi page cha. Index B-tree và page nhánh: khoá chia cũng vào mảng cell, giữa cell của hai page | [8326-8530](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8326-L8530) |
| 3. Dồn trái | Page đầu nhận cell cho tới khi đầy, phần thừa đẩy sang page sau. Page cuối còn thừa thì mở page mới | [8540-8602](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8540-L8602) |
| 4. Chỉnh từ phải sang trái | Mỗi cặp page kề nhau, từ cặp phải nhất, chuyển cell cuối của page trái sang page phải theo điều kiện dưới đây | [8603-8646](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8603-L8646) |
| 5. Cấp page | Dùng lại page cũ theo thứ tự. Page thêm lấy từ freelist, hết thì nối cuối file. Rồi sắp lại số page tăng dần | [8662-8738](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8662-L8738) |
| 6. Ghi khoá chia | Page lá của table B-tree: chép rowid của cell cuối page trái lên cha. Index B-tree và page nhánh: cell nằm giữa hai page trong mảng cell lên cha, không ở lại page nào | [8829-8887](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8829-L8887) |
| 7. Ghi page và dọn | Ghi cell vào từng page. Page cũ không dùng tới vào freelist | [8890-9001](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8890-L9001) |

</div>

Ở bước 3, mỗi page lá có 4088 byte cho cell và con trỏ, như ở mục 3.2. Code tính con số này là 4096 - 12 + 4: lấy header 12 byte của page nhánh, rồi cộng lại 4 byte số page con phải nhất mà page lá không có ([dòng 8540](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8540)). Bước dồn trái để page trái đầy và page phải nhất gần rỗng. Comment ở bước 4 nói vì sao phải chỉnh lại: *"The packing computed by the previous block is biased toward the siblings on the left side (siblings with smaller keys). The left siblings are always nearly full, while the right-most sibling might be nearly empty"*. Và: *"This adjustment is more than an optimization"*.

Bước 4 xét từng cặp page kề nhau một lần, từ phải sang trái. Nói gọn, nó chuyển cell cuối của page trái sang page phải chừng nào page phải, sau khi nhận cell, vẫn không lớn hơn page trái. Page phải còn rỗng thì luôn nhận. Gọi $L$ và $R$ là số byte cell và con trỏ của page trái và page phải, $c$ là kích thước cell cuối của page trái. Với page lá của table B-tree, cell cuối của page trái được chuyển sang page phải khi:

$$R = 0 \ \lor\ \left(\lnot \texttt{bBulk} \land R + c + 2 \le L - c - e\right)$$

Trong đó $e = 0$ với cặp phải nhất và $e = 2$ với các cặp khác ([dòng 8630-8631](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8630-L8631)). Chuyển xong thì $R$ tăng và $L$ giảm $c + 2$ byte, nên điều kiện nói rằng $R$ sau khi chuyển không vượt $L$ sau khi chuyển cộng $2 - e$. Với $e = 2$, page phải không được lớn hơn page trái. Ở cặp phải nhất, $e = 0$ cho page phải lớn hơn page trái tối đa 2 byte. Rồi bước 4 xét cell cuối mới của page trái. Cờ `bBulk` chỉ bật khi SQLite biết khoá tới theo thứ tự, như ở `CREATE INDEX` (mục 7.2).

Với index B-tree và page nhánh, biến `leafData` bằng 0, và khoá chia là cell thật chứ không phải bản sao ([dòng 8426-8427](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8426-L8427)). Bước 2 tới bước 6 vì thế xử lý thêm các khoá chia:

- Bước 2 đặt mỗi khoá chia vào mảng cell, ngay sau cell của page trái ([dòng 8490-8521](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8490-L8521)). Ở page lá, khoá chia bỏ 4 byte số page con. Ở page nhánh, số page con phải nhất của page trái thành page con trái của khoá chia.
- Bước 3 và bước 4 luôn đổi hai cell khác nhau ([dòng 8559-8602](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8559-L8602), [8614-8646](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8614-L8646)). Cell cuối $r$ của page trái rời page và thành khoá chia mới, còn khoá chia cũ $d = r + 1$ xuống đầu page phải.
- Bước 6 đưa cell nằm giữa hai page mới lên page cha. Cell đó không ở lại page nào, nên $k$ page mới giữ mọi cell trừ $k - 1$ khoá chia.

Điều kiện của bước 4 vì thế dùng hai kích thước, $c_d$ của khoá chia cũ và $c_r$ của cell $r$:

$$R = 0 \ \lor\ \left(\lnot \texttt{bBulk} \land R + c_d + 2 \le L - c_r - e\right)$$

Với page lá của table B-tree, code đặt $d = r$, nên $c_d = c_r = c$ và điều kiện trở về công thức trên ([dòng 8622](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8622)).

Số `cells=` trong dòng `BALANCE: finished` vì thế bằng tổng `nc` của dòng `old`, cộng cell tràn, cộng các khoá chia lấy xuống. Nó cũng bằng tổng `nc` của dòng `new` cộng các khoá chia đẩy lên. Ví dụ ở mục 6.3, 434 entry cũ cộng 1 entry tràn là 435, và 230 + 204 entry cộng 1 khoá chia lên page gốc cũng là 435.

Chương trình dưới đây dựng bảng 561 row với id chẵn và text dài 20 tới 79 ký tự, nên cell có nhiều kích thước khác nhau. Bảng có 8 page lá đầy dưới page gốc 2. Rồi nó chèn một id lẻ với text 79 ký tự vào page lá đầu, page lá giữa và page lá cuối, mỗi lần trên một bản sao.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# balance_nonroot seen from SQLite's own TRACE: one odd id overflows a full
# table leaf at three positions under the root (child 0, a middle child, the
# last child). Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash lh_positions.sh
set -e

# 561 rows, ids 2,4,...,1122, text of 20..79 digits: 8 full leaves under root 2
sqlite3 base.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<561)
INSERT INTO t SELECT 2*i, substr(printf('%080d', i), 1, 20 + (i*37)%60) FROM s;
SQL

# leaves in tree order, as page:cells
leaves() {
  sqlite3 "$1" "SELECT group_concat(pageno||':'||ncell, ' ') FROM
    (SELECT pageno, ncell FROM dbstat WHERE name='t' AND path LIKE '/0%'
     ORDER BY path);"
}

echo "pages=$(sqlite3 base.db 'PRAGMA page_count;')" \
     "freelist=$(sqlite3 base.db 'PRAGMA freelist_count;')" \
     "root_cells=$(sqlite3 base.db "SELECT ncell FROM dbstat WHERE name='t' AND path='/';")"
sqlite3 base.db "SELECT 'child '||(row_number() OVER (ORDER BY path)-1)||
  ': page '||pageno||' cells '||ncell||' unused '||unused
  FROM dbstat WHERE name='t' AND path LIKE '/0%' ORDER BY path;"

run() {
  local name=$1 id=$2
  cp base.db "$name.db"
  echo "== $name: insert id $id, v = 79 digits"
  echo "before: $(leaves "$name.db")"
  sqlite3-trace "$name.db" \
    "INSERT INTO t VALUES($id, printf('%079d', $id));" \
    | grep -E '^(INSERT|BALANCE|ALLOCATE)'
  echo "after:  $(leaves "$name.db")"
}

run first 51
run middle 601
run last 1051
```

</details>

<details>
<summary>Output</summary>

```bash
bash lh_positions.sh
# -> pages=10 freelist=0 root_cells=7
# -> child 0: page 3 cells 71 unused 25
# -> child 1: page 4 cells 70 unused 47
# -> child 2: page 5 cells 70 unused 68
# -> child 3: page 6 cells 70 unused 27
# -> child 4: page 7 cells 69 unused 42
# -> child 5: page 8 cells 71 unused 13
# -> child 6: page 9 cells 70 unused 27
# -> child 7: page 10 cells 70 unused 47
# -> == first: insert id 51, v = 79 digits
# -> before: 3:71 4:70 5:70 6:70 7:69 8:71 9:70 10:70
# -> INSERT: table=2 nkey=51 ndata=83 page=3 new entry
# -> BALANCE: old: 3(nc=71) 4(nc=70) 5(nc=70)
# -> ALLOCATE: 11 from end of file
# -> BALANCE: new: 3(3604 nc=63) 4(3551 nc=61) 5(3034 nc=52) 11(2022 nc=36) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=4 cells=212
# -> after:  3:63 4:61 5:52 11:36 6:70 7:69 8:71 9:70 10:70
# -> == middle: insert id 601, v = 79 digits
# -> before: 3:71 4:70 5:70 6:70 7:69 8:71 9:70 10:70
# -> INSERT: table=2 nkey=601 ndata=83 page=7 new entry
# -> BALANCE: old: 6(nc=70) 7(nc=69) 8(nc=71)
# -> ALLOCATE: 11 from end of file
# -> BALANCE: new: 6(3594 nc=62) 7(3560 nc=61) 8(3063 nc=53) 11(2053 nc=35) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=4 cells=211
# -> after:  3:71 4:70 5:70 6:62 7:61 8:53 11:35 9:70 10:70
# -> == last: insert id 1051, v = 79 digits
# -> before: 3:71 4:70 5:70 6:70 7:69 8:71 9:70 10:70
# -> INSERT: table=2 nkey=1051 ndata=83 page=10 new entry
# -> BALANCE: old: 8(nc=71) 9(nc=70) 10(nc=70)
# -> ALLOCATE: 11 from end of file
# -> BALANCE: new: 8(3629 nc=63) 9(3602 nc=62) 10(3001 nc=52) 11(2033 nc=35) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=4 cells=212
# -> after:  3:71 4:70 5:70 6:70 7:69 8:63 9:62 10:52 11:35
```

</details>

Ba lần chèn lấy ba nhóm page anh em khác nhau, đúng quy tắc ở bước 1. Id 51 vào con 0, nên nhóm là page 3, 4, 5. Id 601 vào con 4, page 7, nên nhóm là con 3, 4, 5, tức page 6, 7, 8. Id 1051 vào con phải nhất, page 10, nên nhóm là ba con cuối: page 8, 9, 10. Cả ba lần đều thêm page 11 lấy từ cuối file, vì freelist rỗng.

Để kiểm mô tả trên, chương trình dưới đây cài lại bước 1 tới bước 6 bằng Python, khoảng 300 dòng, cho page lá của cả table B-tree lẫn index B-tree. Chương trình chỉ đọc byte của file database trước lần chèn, không hỏi SQLite và không đọc TRACE. Nó tự tìm page lá bằng quy tắc ở mục 5.1 và 5.2, tự tính kích thước từng cell từ byte trên page, tự dựng cell mới từ row sắp chèn, rồi in dòng `BALANCE:` mà nó dự đoán. Cuối cùng nó so với dòng TRACE thật.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# An independent model of balance_nonroot for table leaves (leafData = 1) and
# index leaves (leafData = 0). A Python program reads the database file (no
# SQLite, no TRACE), descends to the target leaf, picks the siblings, packs
# the cells left, adjusts right-to-left and prints the BALANCE old/new lines
# it expects. The script then runs the INSERT with the TRACE build and
# compares. The index case is a WITHOUT ROWID table with the same 561 rows;
# the model first fills the three siblings of key 601 to nFree = 0 with odd
# ids (79-digit texts, then one shorter text), then the next odd id in the
# middle leaf overflows it. Defaults: page_size 4096, journal_mode
# delete, auto_vacuum none. Run with PATH set to the SQLite build and the
# TRACE build:
#   bash lh_model.sh
set -e

# 561 rows, ids 2,4,...,1122, text of 20..79 digits: 8 full leaves under root 2
sqlite3 base.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<561)
INSERT INTO t SELECT 2*i, substr(printf('%080d', i), 1, 20 + (i*37)%60) FROM s;
SQL

# the same rows WITHOUT ROWID: an index B-tree, 9 leaves under root 2
sqlite3 wbase.db <<'SQL'
CREATE TABLE w(id INTEGER PRIMARY KEY, v TEXT) WITHOUT ROWID;
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<561)
INSERT INTO w SELECT 2*i, substr(printf('%080d', i), 1, 20 + (i*37)%60) FROM s;
SQL

cat > model.py <<'PY'
import sys

# model.py <db> <table> <id> <text>: predict the INSERT's BALANCE lines
# model.py <db> <table> root: print the root's divider keys
# model.py <db> <table> fill <id>: write fill.sql and next.txt (see below)
db, table = sys.argv[1], sys.argv[2]
data = open(db, 'rb').read()
page_size = int.from_bytes(data[16:18], 'big')
usable = page_size - data[20]
page_count = int.from_bytes(data[28:32], 'big')
freelist = int.from_bytes(data[36:40], 'big')

def varint(b, i):
    v = 0
    for n in range(8):
        c = b[i + n]
        v = (v << 7) | (c & 0x7f)
        if c < 0x80:
            return v, i + n + 1
    return (v << 8) | b[i + 8], i + 9

def varint_len(v):
    n = 1
    while v > 0x7f and n < 9:
        v >>= 7
        n += 1
    return n

def page(pgno):
    raw = data[(pgno - 1) * page_size: pgno * page_size]
    h = 100 if pgno == 1 else 0
    kind = raw[h]
    n_cell = int.from_bytes(raw[h + 3:h + 5], 'big')
    content = int.from_bytes(raw[h + 5:h + 7], 'big') or 65536
    hdr = 8 if kind in (10, 13) else 12
    ptrs = [int.from_bytes(raw[h + hdr + 2 * j:h + hdr + 2 * j + 2], 'big')
            for j in range(n_cell)]
    # nFree = gap + freeblocks + fragmented bytes (btreeComputeFreeSpace)
    n_free = content - (h + hdr + 2 * n_cell) + raw[h + 7]
    fb = int.from_bytes(raw[h + 1:h + 3], 'big')
    while fb:
        n_free += int.from_bytes(raw[fb + 2:fb + 4], 'big')
        fb = int.from_bytes(raw[fb:fb + 2], 'big')
    right = int.from_bytes(raw[h + 8:h + 12], 'big') if hdr == 12 else 0
    return raw, kind, ptrs, n_free, right

sizes = {0: 0, 1: 1, 2: 2, 3: 3, 4: 4, 5: 6, 6: 8, 7: 8, 8: 0, 9: 0}

def column(raw, rec, col):
    # decode one column of the record that starts at offset rec
    hdr_len, j = varint(raw, rec)
    body, types = rec + hdr_len, []
    while j < rec + hdr_len:
        t, j = varint(raw, j)
        types.append(t)
    for t in types[:col]:
        body += sizes[t] if t < 12 else (t - 12) // 2
    t = types[col]
    if t >= 13:
        return raw[body:body + (t - 13) // 2].decode()
    return int.from_bytes(raw[body:body + sizes[t]], 'big', signed=True)

def cells(pgno):
    # (key, size, record offset, child) per cell, size as cellSizePtr counts
    # it; table leaf 13, table interior 5, index leaf 10, index interior 2
    raw, kind, ptrs, _, _ = page(pgno)
    out = []
    for p in ptrs:
        child = int.from_bytes(raw[p:p + 4], 'big') if kind in (2, 5) else 0
        i = p + (4 if child else 0)
        if kind == 5:
            key, i = varint(raw, i)
            out.append((key, i - p, 0, child))
            continue
        n_pay, i = varint(raw, i)
        if kind == 13:
            key, i = varint(raw, i)
        else:
            key = column(raw, i, 0)
        # no overflow pages in this lab: maxLeaf (table), maxLocal (index)
        assert n_pay <= (usable - 35 if kind == 13
                         else (usable - 12) * 64 // 255 - 23)
        out.append((key, i - p + n_pay, i, child))
    return out

# root page of the table from sqlite_schema (page 1)
raw1 = page(1)[0]
root = next(column(raw1, rec, 3) for _, _, rec, _ in cells(1)
            if column(raw1, rec, 1) == table)

# descend like sqlite3BtreeTableMoveto / IndexMoveto: first divider > key,
# else right-most
raw, kind, ptrs, _, right = page(root)
assert kind in (2, 5)
leaf_data = 1 if kind == 5 else 0
dividers = [(c, key, sz) for key, sz, _, c in cells(root)]
children = [c for c, _, _ in dividers] + [right]
if sys.argv[3] == 'root':
    print('root dividers: ' + ' '.join(str(r) for _, r, _ in dividers))
    sys.exit()

def cell_size(key, value):
    # table leaf: size, rowid, record (NULL for the rowid alias, text)
    # index leaf: size, record (integer id, text)
    text_type = 13 + 2 * len(value)
    if leaf_data:
        n_pay = 1 + varint_len(0) + varint_len(text_type) + len(value)
        return varint_len(n_pay) + varint_len(key) + n_pay, n_pay
    int_type = next(t for t in (1, 2, 3, 4, 5, 6)
                    if -(1 << 8 * sizes[t] - 1) <= key < 1 << 8 * sizes[t] - 1)
    n_pay = 1 + 1 + varint_len(text_type) + sizes[int_type] + len(value)
    return varint_len(n_pay) + n_pay, n_pay

fill = sys.argv[3] == 'fill'
key = int(sys.argv[4] if fill else sys.argv[3])
idx = next((j for j, (_, r, _) in enumerate(dividers) if key <= r),
           len(dividers))
target = children[idx]

# sibling choice, btree.c 8311-8330 (bBulk = 0, parent has no overflow)
n = len(dividers)
if n < 2:
    nx_div, n_old = 0, n + 1
else:
    if idx == 0:
        nx_div = 0
    elif idx == n:
        nx_div = n - 2
    else:
        nx_div = idx - 1
    n_old = 3
old = children[nx_div:nx_div + n_old]

if fill:
    # fill every sibling from the low end of its key range with odd ids:
    # 79-digit texts while one more row fits (insertCell: sz + 2 <= nFree),
    # then one shorter text that leaves nFree = 0; the next odd id of the
    # target leaf is the INSERT that overflows it
    rows = []
    for j, pg in enumerate(old):
        lo = dividers[nx_div + j - 1][1] if nx_div + j > 0 else 0
        free = page(pg)[3]
        sz = cell_size(lo + 1, '9' * 79)[0]
        cnt = free // (sz + 2)
        rest = free - cnt * (sz + 2)
        last = next(n for n in range(79, 0, -1)
                    if cell_size(lo + 1, '9' * n)[0] + 2 == rest)
        ids = [lo + 1 + 2 * m for m in range(cnt + 2)]
        rows += [(r, 79) for r in ids[:cnt]] + [(ids[cnt], last)]
        print(f'fill page {pg}: nFree {free} = {cnt} * ({sz} + 2) +'
              f' ({rest - 2} + 2), ids {ids[0]}..{ids[cnt]},'
              f' last text {last} digits')
        if pg == target:
            nxt = ids[cnt + 1]
    assert nxt < dividers[idx][1]
    with open('fill.sql', 'w') as f:
        f.write(f'INSERT INTO {table} VALUES' + ','.join(
            f"({r}, printf('%0{n}d', {r}))" for r, n in rows) + ';\n')
    with open('next.txt', 'w') as f:
        f.write(f'{nxt}\n')
    sys.exit()

value = sys.argv[4]
new_size, n_pay = cell_size(key, value)
print(f'root {root}: {n} dividers, key {key} -> child {idx} (page {target}),'
      f' new cell {new_size} bytes (payload {n_pay})')
print(f'siblings: nxDiv={nx_div} nOld={n_old} pages'
      f' {" ".join(map(str, old))},'
      f' page_count={page_count} freelist={freelist}')

# gather cells (overflow cell at its index), szNew from nFree, 8425-8559;
# leafData = 0: the divider between two siblings follows the left one's
# cells, without its 4-byte child pointer (8486-8518)
leaf_corr = 4
usable_space = usable - 12 + leaf_corr
cell, keys, sz_new, cnt_new, old_nc, div_at = [], [], [0] * 6, [0] * 6, [], []
for i, pg in enumerate(old):
    pcells = cells(pg)
    old_nc.append(len(pcells))
    psizes = [s for _, s, _, _ in pcells]
    pkeys = [r for r, _, _, _ in pcells]
    n_free = page(pg)[3]
    sz_new[i] = usable_space - n_free
    assert sz_new[i] == sum(2 + s for s in psizes)
    if pg == target:
        pos = sum(1 for r in pkeys if r < key)
        psizes.insert(pos, new_size)
        pkeys.insert(pos, key)
        sz_new[i] += 2 + new_size
    cell += psizes
    keys += pkeys
    cnt_new[i] = len(cell)
    if i < n_old - 1 and not leaf_data:
        _, dkey, dsz = dividers[nx_div + i]
        div_at.append(f'[{len(cell)}] key {dkey} {dsz} - {leaf_corr}'
                      f' = {dsz - leaf_corr}')
        cell.append(dsz - leaf_corr)
        keys.append(dkey)
n_cell = len(cell)
if not leaf_data:
    print('dividers pulled down: ' + ', '.join(div_at))

# left packing, 8560-8602; leafData = 0: the cell that leaves page i
# becomes the divider and the old divider enters page i+1
k = n_old
i = 0
while i < k:
    while sz_new[i] > usable_space:
        if i + 1 >= k:
            k = i + 2
            sz_new[k - 1] = 0
            cnt_new[k - 1] = n_cell
        sz = 2 + cell[cnt_new[i] - 1]
        sz_new[i] -= sz
        if not leaf_data:
            sz = 2 + cell[cnt_new[i]] if cnt_new[i] < n_cell else 0
        sz_new[i + 1] += sz
        cnt_new[i] -= 1
    while cnt_new[i] < n_cell:
        sz = 2 + cell[cnt_new[i]]
        if sz_new[i] + sz > usable_space:
            break
        sz_new[i] += sz
        cnt_new[i] += 1
        if not leaf_data:
            sz = 2 + cell[cnt_new[i]] if cnt_new[i] < n_cell else 0
        sz_new[i + 1] -= sz
    if cnt_new[i] >= n_cell:
        k = i + 1
    i += 1

# page numbers: old pages reused in order, then end of file (empty
# freelist), then sorted ascending, 8662-8738
pgnos = sorted(old[:k] + [page_count + 1 + j for j in range(k - len(old))])

def new_line(label):
    # nc of page j > 0 is cntNew[j] - cntNew[j-1] - !leafData, 8740-8750
    parts, prev = [], 0
    for j in range(5):
        if j < k:
            nc = cnt_new[j] - prev - (1 - leaf_data if j else 0)
            parts.append(f'{pgnos[j]}({sz_new[j]} nc={nc})')
            prev = cnt_new[j]
        else:
            parts.append('0(0 nc=0)')
    return f'{label}: ' + ' '.join(parts)

print(new_line('left-packed'))

# right-to-left adjustment, 8614-8646: d = r + 1 - leafData; cell r leaves
# the left page, cell d (the divider if leafData = 0) enters the right page
steps, stops = [], []
for i in range(k - 1, 0, -1):
    sz_right, sz_left = sz_new[i], sz_new[i - 1]
    r = cnt_new[i - 1] - 1
    d = r + 1 - leaf_data
    moved = 0
    while True:
        sz_r, sz_d = cell[r], cell[d]
        extra = 0 if i == k - 1 else 2
        if sz_right != 0 and \
           sz_right + sz_d + 2 > sz_left - (sz_r + extra):
            stops.append(f'{pgnos[i - 1]}|{pgnos[i]} moved {moved}, stop'
                         f' r={r} d={d}: {sz_right}+{sz_d}+2 ='
                         f' {sz_right + sz_d + 2} > {sz_left}-({sz_r}+{extra})'
                         f' = {sz_left - sz_r - extra}')
            break
        sz_right += sz_d + 2
        sz_left -= sz_r + 2
        cnt_new[i - 1] = r
        moved += 1
        r -= 1
        d -= 1
        if r < 0:
            break
    sz_new[i], sz_new[i - 1] = sz_right, sz_left
    steps.append(f'{pgnos[i - 1]}|{pgnos[i]} -> {sz_left}|{sz_right}')
print('adjust: ' + ', '.join(steps))
if not leaf_data:
    for s in stops:
        print('  ' + s)

slots = [f'{pg}(nc={nc})' for pg, nc in zip(old, old_nc)]
slots += ['0(nc=0)'] * (3 - len(slots))
# divider of a table leaf = rowid of the last cell on the left page,
# 8845-8857; of an index leaf = the cell cntNew[i] itself with a child
# pointer again, 8858-8885; they replace the old dividers between siblings
new_div = [keys[cnt_new[j] - leaf_data] for j in range(k - 1)]
if not leaf_data:
    new_nc = [cnt_new[j] - (cnt_new[j - 1] + 1 if j else 0)
              for j in range(k)]
    print(f'cells: old {"+".join(map(str, old_nc))} + overflow 1'
          f' + dividers down {n_old - 1} = {sum(old_nc) + 1 + n_old - 1}'
          f' (array {n_cell})')
    print(f'cells: new {"+".join(map(str, new_nc))} + dividers up {k - 1}'
          f' = {sum(new_nc) + k - 1}, pushed up: '
          + ' '.join(f'[{cnt_new[j]}] key {keys[cnt_new[j]]}'
                     for j in range(k - 1)))
with open('predicted.txt', 'w') as f:
    f.write('BALANCE: old: ' + ' '.join(slots) + '\n')
    f.write(new_line('BALANCE: new') + '\n')
    if not leaf_data:
        f.write(f'BALANCE: finished: old={n_old} new={k} cells={n_cell}\n')
    div = [r for _, r, _ in dividers]
    div[nx_div:nx_div + n_old - 1] = new_div
    f.write('root dividers: ' + ' '.join(map(str, div)) + '\n')
PY

check() {
  local name=$1 table=$2 id=$3 lines=${4:-old|new}
  local v
  v=$(printf '%079d' "$id")
  echo "== $name: insert id $id"
  python3 model.py "$name.db" "$table" "$id" "$v"
  sed 's/^/predicted /' predicted.txt
  sqlite3-trace "$name.db" "INSERT INTO $table VALUES($id, '$v');" \
    | grep -E "^BALANCE: ($lines):" > actual.txt
  python3 model.py "$name.db" "$table" root >> actual.txt
  # the root line of actual.txt is compared but not printed again
  head -n -1 actual.txt | sed 's/^/actual    /'
  if cmp -s predicted.txt actual.txt; then echo match; else echo MISMATCH; fi
}

echo "PRAGMA freelist_count: $(sqlite3 base.db 'PRAGMA freelist_count;')"
cp base.db first.db
check first t 51
cp base.db middle.db
check middle t 601
cp base.db last.db
check last t 1051
# the same insert after three rows left the right neighbour (page 8)
cp base.db gap.db
sqlite3 gap.db 'DELETE FROM t WHERE id IN (710, 720, 730);'
check gap t 601

# index B-tree (leafData = 0): fill the siblings of key 601, then overflow
cp wbase.db index.db
echo "== index: fill the siblings of key 601"
python3 model.py index.db w fill 601
sqlite3 index.db < fill.sql
check index w "$(cat next.txt)" 'old|new|finished'
```

</details>

<details>
<summary>Output</summary>

```bash
bash lh_model.sh
# -> PRAGMA freelist_count: 0
# -> == first: insert id 51
# -> root 2: 7 dividers, key 51 -> child 0 (page 3), new cell 85 bytes (payload 83)
# -> siblings: nxDiv=0 nOld=3 pages 3 4 5, page_count=10 freelist=0
# -> left-packed: 3(4074 nc=71) 4(4031 nc=70) 5(4071 nc=70) 11(35 nc=1) 0(0 nc=0)
# -> adjust: 5|11 -> 2084|2022, 4|5 -> 3081|3034, 3|4 -> 3604|3551
# -> predicted BALANCE: old: 3(nc=71) 4(nc=70) 5(nc=70)
# -> predicted BALANCE: new: 3(3604 nc=63) 4(3551 nc=61) 5(3034 nc=52) 11(2022 nc=36) 0(0 nc=0)
# -> predicted root dividers: 124 246 350 422 562 700 842 982
# -> actual    BALANCE: old: 3(nc=71) 4(nc=70) 5(nc=70)
# -> actual    BALANCE: new: 3(3604 nc=63) 4(3551 nc=61) 5(3034 nc=52) 11(2022 nc=36) 0(0 nc=0)
# -> match
# -> == middle: insert id 601
# -> root 2: 7 dividers, key 601 -> child 4 (page 7), new cell 86 bytes (payload 83)
# -> siblings: nxDiv=3 nOld=3 pages 6 7 8, page_count=10 freelist=0
# -> left-packed: 6(4061 nc=70) 7(4055 nc=69) 8(4061 nc=70) 11(93 nc=2) 0(0 nc=0)
# -> adjust: 8|11 -> 2101|2053, 7|8 -> 3093|3063, 6|7 -> 3594|3560
# -> predicted BALANCE: old: 6(nc=70) 7(nc=69) 8(nc=71)
# -> predicted BALANCE: new: 6(3594 nc=62) 7(3560 nc=61) 8(3063 nc=53) 11(2053 nc=35) 0(0 nc=0)
# -> predicted root dividers: 142 282 422 546 666 772 842 982
# -> actual    BALANCE: old: 6(nc=70) 7(nc=69) 8(nc=71)
# -> actual    BALANCE: new: 6(3594 nc=62) 7(3560 nc=61) 8(3063 nc=53) 11(2053 nc=35) 0(0 nc=0)
# -> match
# -> == last: insert id 1051
# -> root 2: 7 dividers, key 1051 -> child 7 (page 10), new cell 86 bytes (payload 83)
# -> siblings: nxDiv=5 nOld=3 pages 8 9 10, page_count=10 freelist=0
# -> left-packed: 8(4075 nc=71) 9(4061 nc=70) 10(4043 nc=70) 11(86 nc=1) 0(0 nc=0)
# -> adjust: 10|11 -> 2096|2033, 9|10 -> 3156|3001, 8|9 -> 3629|3602
# -> predicted BALANCE: old: 8(nc=71) 9(nc=70) 10(nc=70)
# -> predicted BALANCE: new: 8(3629 nc=63) 9(3602 nc=62) 10(3001 nc=52) 11(2033 nc=35) 0(0 nc=0)
# -> predicted root dividers: 142 282 422 562 700 826 950 1052
# -> actual    BALANCE: old: 8(nc=71) 9(nc=70) 10(nc=70)
# -> actual    BALANCE: new: 8(3629 nc=63) 9(3602 nc=62) 10(3001 nc=52) 11(2033 nc=35) 0(0 nc=0)
# -> match
# -> == gap: insert id 601
# -> root 2: 7 dividers, key 601 -> child 4 (page 7), new cell 86 bytes (payload 83)
# -> siblings: nxDiv=3 nOld=3 pages 6 7 8, page_count=10 freelist=0
# -> left-packed: 6(4061 nc=70) 7(4055 nc=69) 8(4009 nc=69) 0(0 nc=0) 0(0 nc=0)
# -> adjust: 7|8 -> 4055|4009, 6|7 -> 4061|4055
# -> predicted BALANCE: old: 6(nc=70) 7(nc=69) 8(nc=68)
# -> predicted BALANCE: new: 6(4061 nc=70) 7(4055 nc=69) 8(4009 nc=69) 0(0 nc=0) 0(0 nc=0)
# -> predicted root dividers: 142 282 422 562 698 842 982
# -> actual    BALANCE: old: 6(nc=70) 7(nc=69) 8(nc=68)
# -> actual    BALANCE: new: 6(4061 nc=70) 7(4055 nc=69) 8(4009 nc=69) 0(0 nc=0) 0(0 nc=0)
# -> match
# -> == index: fill the siblings of key 601
# -> fill page 6: nFree 468 = 5 * (86 + 2) + (26 + 2), ids 383..393, last text 20 digits
# -> fill page 7: nFree 478 = 5 * (86 + 2) + (36 + 2), ids 511..521, last text 30 digits
# -> fill page 8: nFree 496 = 5 * (86 + 2) + (54 + 2), ids 637..647, last text 48 digits
# -> == index: insert id 523
# -> root 2: 8 dividers, key 523 -> child 4 (page 7), new cell 86 bytes (payload 85)
# -> siblings: nxDiv=3 nOld=3 pages 6 7 8, page_count=11 freelist=0
# -> dividers pulled down: [69] key 510 45 - 4 = 41, [139] key 636 36 - 4 = 32
# -> left-packed: 6(4088 nc=69) 7(4038 nc=67) 8(4059 nc=68) 12(48 nc=1) 0(0 nc=0)
# -> adjust: 8|12 -> 2072|2071, 7|8 -> 3114|3026, 6|7 -> 3633|3565
# ->   8|12 moved 35, stop r=170 d=171: 2071+34+2 = 2107 > 2072-(57+0) = 2015
# ->   7|8 moved 17, stop r=119 d=120: 3026+49+2 = 3077 > 3114-(73+2) = 3039
# ->   6|7 moved 8, stop r=60 d=61: 3565+45+2 = 3612 > 3633-(69+2) = 3562
# -> cells: old 69+68+68 + overflow 1 + dividers down 2 = 208 (array 208)
# -> cells: new 61+58+50+36 + dividers up 3 = 208, pushed up: [61] key 494 [120] key 598 [171] key 688
# -> predicted BALANCE: old: 6(nc=69) 7(nc=68) 8(nc=68)
# -> predicted BALANCE: new: 6(3633 nc=61) 7(3565 nc=58) 8(3026 nc=50) 12(2071 nc=36) 0(0 nc=0)
# -> predicted BALANCE: finished: old=3 new=4 cells=208
# -> predicted root dividers: 128 256 382 494 598 688 762 886 994
# -> actual    BALANCE: old: 6(nc=69) 7(nc=68) 8(nc=68)
# -> actual    BALANCE: new: 6(3633 nc=61) 7(3565 nc=58) 8(3026 nc=50) 12(2071 nc=36) 0(0 nc=0)
# -> actual    BALANCE: finished: old=3 new=4 cells=208
# -> match
```

</details>

Dự đoán khớp TRACE ở cả năm trường hợp, kể cả dãy khoá chia mới của page gốc. Dòng `left-packed` là trạng thái sau bước 3, và dòng `adjust` là từng cặp page ở bước 4.

Trường hợp `index` dùng bảng `WITHOUT ROWID` với cùng 561 row, tức page lá của index B-tree. Chương trình chèn thêm 18 row id lẻ vào page 6, 7 và 8 cho tới khi ba page vừa hết chỗ (ba dòng `fill`), rồi chèn id 523 vào page 7. Dòng `dividers pulled down` là hai khoá chia 510 và 636 đi vào mảng cell ở vị trí 69 và 139, mỗi khoá bỏ 4 byte số page con. Ba dòng `stop` là phép so của bước 4 ở lần chuyển không thành. Ở cặp 8 và 12, lần chuyển kế tiếp sẽ đưa khoá chia hiện tại, 34 byte, xuống page 12, và đưa cell cuối của page 8, 57 byte, lên làm khoá chia. Điều kiện $2071 + 34 + 2 \le 2072 - (57 + 0)$ sai, nên cặp này dừng. Hai dòng `cells` là phép cộng ở trên. 69 + 68 + 68 cell cũ, 1 cell tràn và 2 khoá chia lấy xuống là 208. 61 + 58 + 50 + 36 cell mới cộng 3 khoá chia đẩy lên cũng là 208. Ba khoá chia 494, 598 và 688 thay hai khoá 510 và 636 ở page gốc.

Hình dưới vẽ trường hợp `middle`, page lá giữa của bảng có rowid, theo đúng các con số trên:

<p align="center">
  <img src="images/nonroot.svg" alt="balance_nonroot trên page 6, 7, 8 khi chèn id 601: trước khi chèn ba page dùng 4061, 4046 và 4075 byte. Sau bước dồn trái: 4061, 4055, 4061 và page mới 11 với 93 byte. Bước chỉnh từ phải sang trái: cặp 8 và 11 thành 2101 và 2053, cặp 7 và 8 thành 3093 và 3063, cặp 6 và 7 thành 3594 và 3560. Kết quả 62, 61, 53 và 35 cell">
</p>

Bước 4 đi từ phải sang trái và xét mỗi cặp đúng một lần. Cặp 8 và 11 chia lại cell của một page đầy và page mới, nên page 11 chỉ lên khoảng nửa page, 2053 byte. Cặp 7 và 8 chia lại cell của một page đầy và page 8 vừa bị lấy bớt, nên mỗi page được khoảng ba phần tư, 3093 và 3063 byte. Cặp 6 và 7 làm tương tự với page 7 đó, được 3594 và 3560 byte. Không cặp nào xét lại page 11, nên độ đầy giảm dần từ trái sang phải: 3594, 3560, 3063 rồi 2053 byte.

`balance_nonroot()` chỉ thêm page khi ba page không chứa nổi mọi cell. Chương trình dưới đây đổi đúng một đầu vào: xoá trước ba row của page 8, rồi chèn lại id 601 như trên.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# One-input change: the same INSERT into the middle leaf, with and without
# three rows deleted first from its right neighbour. The free space decides
# whether balance_nonroot needs a fourth page. The DELETE's own TRACE lines
# come from the ephemeral index that holds its IN list. Defaults: page_size
# 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash lh_free_space.sh
set -e

# 561 rows, ids 2,4,...,1122, text of 20..79 digits: 8 full leaves under root 2
sqlite3 base.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<561)
INSERT INTO t SELECT 2*i, substr(printf('%080d', i), 1, 20 + (i*37)%60) FROM s;
SQL

insert="INSERT INTO t VALUES(601, printf('%079d', 601));"

# pages 6 7 8: left sibling, target leaf (ids 564..700), right neighbour
leaves() {
  sqlite3 "$1" "SELECT group_concat(pageno||':'||ncell||' cells, unused '||
    unused, '; ') FROM dbstat WHERE name='t' AND pageno IN (6, 7, 8);"
}

# bytes of cells + pointers on the given pages, and their capacity
used() {
  sqlite3 "$1" "SELECT sum(4088 - unused)||' bytes on '||count(*)||
    ' pages, capacity of 3 pages '||(3*4088) FROM dbstat
    WHERE name='t' AND path LIKE '/0%' AND pageno IN ($2);"
}

cp base.db plain.db
echo "== no delete"
echo "before: $(leaves plain.db)"
sqlite3-trace plain.db "$insert" | grep -E '^BALANCE: (new|finished)'
echo "after insert: $(used plain.db 6,7,8,11)," \
     "page_count $(sqlite3 plain.db 'PRAGMA page_count;')"

cp base.db gap.db
echo "== delete ids 710 720 730 (page 8) first"
sqlite3-trace gap.db 'DELETE FROM t WHERE id IN (710, 720, 730);' > del.txt
echo "delete trace: $(wc -l < del.txt) lines," \
     "BALANCE lines $(grep -c '^BALANCE' del.txt || true)"
sed 's/^/  /' del.txt
# where those lines come from: the IN list is put into an ephemeral index
sqlite3 gap.db "SELECT '  bytecode '||addr||' '||opcode||' p1='||p1||
  ' p2='||p2||' p4='||p4||' ('||comment||')' FROM bytecode(
  'DELETE FROM t WHERE id IN (710, 720, 730)')
  WHERE opcode IN ('OpenEphemeral', 'IdxInsert');"
echo "  gap.db: root of t = $(sqlite3 gap.db \
  "SELECT rootpage FROM sqlite_schema WHERE name='t';"), page_count" \
  "$(sqlite3 gap.db 'PRAGMA page_count;'), so ALLOCATE: 2 is page 2 of the" \
  "ephemeral temp database"
python3 - <<'PY'
# the index record of key 710: header (size, serial type), then the integer
key = 710
n = next(n for n in (1, 2, 3, 4, 6, 8)
         if -(1 << (8 * n - 1)) <= key < 1 << (8 * n - 1))
serial = {1: 1, 2: 2, 3: 3, 4: 4, 6: 5, 8: 6}[n]
hdr = bytes([2, serial])
body = key.to_bytes(n, 'big', signed=True)
print(f'  key {key} as record: header {hdr.hex(" ")} (size 2, serial type'
      f' {serial}), body {body.hex(" ")}: {len(hdr)} + {len(body)} ='
      f' {len(hdr) + len(body)} bytes = nkey')
PY
echo "before: $(leaves gap.db)"
sqlite3 gap.db "SELECT 'page 8: nFree*3 = '||(unused*3)||' <= 2*4096 = '||(2*4096)||': '||
  iif(unused*3 <= 2*4096, 'no balance', 'balance') FROM dbstat
  WHERE name='t' AND pageno=8;"
sqlite3-trace gap.db "$insert" | grep -E '^BALANCE: (new|finished)'
echo "after insert: $(used gap.db 6,7,8)," \
     "page_count $(sqlite3 gap.db 'PRAGMA page_count;')"
```

</details>

<details>
<summary>Output</summary>

```bash
bash lh_free_space.sh
# -> == no delete
# -> before: 6:70 cells, unused 27; 7:69 cells, unused 42; 8:71 cells, unused 13
# -> BALANCE: new: 6(3594 nc=62) 7(3560 nc=61) 8(3063 nc=53) 11(2053 nc=35) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=4 cells=211
# -> after insert: 12270 bytes on 4 pages, capacity of 3 pages 12264, page_count 11
# -> == delete ids 710 720 730 (page 8) first
# -> delete trace: 4 lines, BALANCE lines 0
# ->   ALLOCATE: 2 from end of file
# ->   INSERT: table=2 nkey=4 ndata=0 page=2 new entry
# ->   INSERT: table=2 nkey=4 ndata=0 page=2 new entry
# ->   INSERT: table=2 nkey=4 ndata=0 page=2 new entry
# ->   bytecode 5 OpenEphemeral p1=1 p2=1 p4=k(1,) (nColumn=1; RHS of IN operator)
# ->   bytecode 8 IdxInsert p1=1 p2=5 p4=1 (key=r[5])
# ->   bytecode 11 IdxInsert p1=1 p2=5 p4=1 (key=r[5])
# ->   bytecode 14 IdxInsert p1=1 p2=5 p4=1 (key=r[5])
# ->   gap.db: root of t = 2, page_count 10, so ALLOCATE: 2 is page 2 of the ephemeral temp database
# ->   key 710 as record: header 02 02 (size 2, serial type 2), body 02 c6: 2 + 2 = 4 bytes = nkey
# -> before: 6:70 cells, unused 27; 7:69 cells, unused 42; 8:68 cells, unused 158
# -> page 8: nFree*3 = 474 <= 2*4096 = 8192: no balance
# -> BALANCE: new: 6(4061 nc=70) 7(4055 nc=69) 8(4009 nc=69) 0(0 nc=0) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=3 cells=208
# -> after insert: 12125 bytes on 3 pages, capacity of 3 pages 12264, page_count 10
```

</details>

Không xoá thì 211 cell cần 12270 byte, hơn ba page cộng lại là 12264 byte, nên phải mở page thứ tư. Xoá ba row giải phóng 145 byte trên page 8. Lần xoá đó không gây cân bằng vì $3 \cdot 158 = 474$, nhỏ hơn 8192. Lần chèn sau chỉ cần 12125 byte, nên bước dồn trái xếp vừa ba page, và TRACE ghi `old=3 new=3`. Tổng byte chỉ là điều kiện cần. Cell không chia nhỏ được, nên bước dồn trái mới là phép kiểm thật. Bốn dòng `ALLOCATE` và `INSERT` của lần xoá thuộc về một index B-tree tạm (ephemeral) giữ danh sách `IN (...)`, mở bằng lệnh `OpenEphemeral` ([`expr.c` dòng 3685](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/expr.c#L3685)). Bốn dòng `bytecode` cho thấy lệnh đó và ba lệnh `IdxInsert`, mỗi giá trị một lệnh. Cây tạm là một B-tree riêng, mở bằng `sqlite3BtreeOpen()` với tên file rỗng và không thuộc file database ([`vdbe.c` dòng 4577-4593](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4577-L4593)). `ALLOCATE: 2` vì thế là page gốc 2 của cây tạm, không phải page gốc 2 của `t`. Mỗi khoá là record 4 byte, đúng `nkey=4`, còn `ndata` không mang nghĩa với index B-tree (mục 6.2).

Chương trình dưới đây in số liệu của trường hợp page lá giữa ở dạng bảng, và độ đầy trước và sau:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Numbers for the balance_nonroot figure: the middle leaf overflows, its two
# neighbours join it, three full pages become four. Bytes are cells plus
# 2-byte pointers (4088 minus dbstat unused); fill is that over 4088.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash lh_figure.sh
set -e

# 561 rows, ids 2,4,...,1122, text of 20..79 digits: 8 full leaves under root 2
sqlite3 before.db <<'SQL'
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<561)
INSERT INTO t SELECT 2*i, substr(printf('%080d', i), 1, 20 + (i*37)%60) FROM s;
SQL

cp before.db after.db
# the new sibling pages, in order, from the BALANCE: new line
pages=$(sqlite3-trace after.db "INSERT INTO t VALUES(601, printf('%079d', 601));" \
  | grep '^BALANCE: new:' | grep -o '[0-9]*(' | tr -d '(' | grep -v '^0$' \
  | paste -sd, -)
echo "siblings after: $pages"

sqlite3 before.db <<SQL
ATTACH 'after.db' AS a;
.mode column
.headers on
WITH
b AS (SELECT pageno, ncell, 4088 - unused AS used
      FROM dbstat('main') WHERE name='t' AND path LIKE '/0%'),
x AS (SELECT pageno, ncell, 4088 - unused AS used
      FROM dbstat('a') WHERE name='t' AND path LIKE '/0%')
SELECT x.pageno AS page, coalesce(b.ncell, '-') AS cells_before,
       coalesce(b.used, '-') AS bytes_before,
       iif(b.used IS NULL, '-', printf('%.1f', 100.0 * b.used / 4088))
         AS fill_before,
       x.ncell AS cells_after, x.used AS bytes_after,
       printf('%.1f', 100.0 * x.used / 4088) AS fill_after
FROM x LEFT JOIN b USING (pageno) WHERE x.pageno IN ($pages)
ORDER BY x.pageno;
.headers off
.mode list
WITH
b AS (SELECT count(*) AS n, sum(4088 - unused) AS used
      FROM dbstat('main') WHERE name='t' AND pageno IN ($pages)),
x AS (SELECT count(*) AS n, sum(4088 - unused) AS used
      FROM dbstat('a') WHERE name='t' AND pageno IN ($pages))
SELECT 'before: ' || used || ' bytes on ' || n || ' pages, fill ' ||
       printf('%.1f%%', 100.0 * used / (n * 4088)) FROM b
UNION ALL
SELECT 'after:  ' || used || ' bytes on ' || n || ' pages, fill ' ||
       printf('%.1f%%', 100.0 * used / (n * 4088)) FROM x
UNION ALL
SELECT 'after - before: ' || (x.used - b.used) || ' bytes' FROM b, x
UNION ALL
SELECT 'before fill * ' || b.n || '/' || x.n || ' = ' ||
       printf('%.1f%%', 100.0 * b.used / (b.n * 4088) * b.n / x.n) FROM b, x;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash lh_figure.sh
# -> siblings after: 6,7,8,11
# -> page  cells_before  bytes_before  fill_before  cells_after  bytes_after  fill_after
# -> ----  ------------  ------------  -----------  -----------  -----------  ----------
# ->    6            70          4061  99.3                  62         3594  87.9
# ->    7            69          4046  99.0                  61         3560  87.1
# ->    8            71          4075  99.7                  53         3063  74.9
# ->   11  -             -             -                     35         2053  50.2
# -> before: 12182 bytes on 3 pages, fill 99.3%
# -> after:  12270 bytes on 4 pages, fill 75.0%
# -> after - before: 88 bytes
# -> before fill * 3/4 = 74.5%
```

</details>

Ba page gần đầy, 99.3%, thành bốn page đầy trung bình 75.0%. Bốn page không đầy đều nhau: 87.9%, 87.1%, 74.9% và 50.2%. Mục 7.1 cho thấy kiểu chia này quyết định độ đầy của cả cây khi chèn khoá ngẫu nhiên.

### 6.5. balance_deeper

Page gốc không có page anh em để chia cell. Khi page gốc tràn, `balance_deeper()` cho cây cao thêm một tầng ([`btree.c` dòng 9031-9037](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9031-L9037)): *"A new child page is allocated and the contents of the current root page, including overflow cells, are copied into the child. The root page is then overwritten to make it an empty page with the right-child pointer pointing to the new page"*. Page gốc mới cùng loại cây với page cũ, chỉ bỏ bit leaf ([dòng 9088-9090](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9088-L9090)). Lượt sau của vòng lặp cân bằng page con mới theo cách ở mục 6.3 hay 6.4.

Hình dưới vẽ lần cây từ 2 tầng thành 3 tầng ở mục 6.2:

<p align="center">
  <img src="images/deeper.svg" alt="Page gốc 2 có 458 khoá chia và một khoá chia tràn. balance_deeper chép nội dung page 2 sang page mới 463, page 2 thành page nhánh rỗng có page con phải nhất là 463. balance_nonroot chia page 463 thành page 463 với 232 cell và page 464 với 226 cell, đưa một khoá chia lên page 2. Cây từ 2 tầng thành 3 tầng, số page gốc vẫn là 2">
</p>

Cây chỉ cao thêm ở đúng chỗ này, và cao thêm từ gốc, nên mọi page lá luôn cùng độ sâu. Page gốc được ghi đè tại chỗ, nên số page gốc trong `sqlite_schema.rootpage` không đổi. Lab ở mục 6.1 cho thấy lần cao thêm từ 1 lên 2 tầng (`copy root 2 into 3`). Lab ở mục 6.2 cho thấy lần từ 2 lên 3 tầng (`copy root 2 into 463`).

## 7. Độ đầy page theo thứ tự chèn

Ba cách cân bằng ở mục 6 cho ra độ đầy page lá rất khác nhau, tuỳ thứ tự chèn. Độ đầy của một page là số byte đã dùng, gồm header, con trỏ và cell, chia cho 4096. Độ đầy của cả cây tính trên tổng các page lá:

$$\texttt{fill} = 100 \cdot \frac{\sum (\texttt{pgsize} - \texttt{unused})}{\sum \texttt{pgsize}}$$

Chương trình dưới đây nạp 100000 row vào bảy cây, mỗi cây trong một file mới. Row của bảng có rowid mang text 100 byte. Khoá của index và bảng `WITHOUT ROWID` là `sha3(i, 256)`, 32 byte giả ngẫu nhiên. Trường hợp 7 nạp đúng các row của trường hợp 1, nhưng theo rowid giảm dần. Cột `leaf` và `int` là số page lá và page nhánh, `/leaf` là số cell trung bình mỗi page lá, `cell` là số byte mỗi cell kể cả con trỏ. Cột `fill` là độ đầy của cả cây, `min` và `max` là độ đầy của page lá vơi nhất và đầy nhất, `last` là độ đầy của page lá phải nhất. Với các cây chèn ngẫu nhiên và trường hợp 7, chương trình in thêm phân bố độ đầy theo từng khoảng 5 điểm phần trăm.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Leaf fill of seven B-trees after loading 100000 rows, each in a fresh
# database with the defaults page_size 4096, journal_mode delete,
# cache_size -2000, auto_vacuum none. One INSERT ... SELECT per load.
# Leaf fill = 100 * sum(pgsize - unused) / sum(pgsize) over the leaf pages
# of the tree, from dbstat (pgsize - unused counts the page header, the cell
# pointer array and the cells). cell = bytes per leaf cell including its
# 2-byte pointer = sum(pgsize - unused - 8) / sum(ncell), 8 = leaf header.
# last = fill of the right-most leaf (largest dbstat path).
# Run with PATH set to the SQLite build:
#   bash fill_by_order.sh
n=100000
gen="generate_series(1,$n)"

load() {  # load <db> <sql>
  sqlite3 "$1" "$2"
}

load c1.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  INSERT INTO t SELECT value, printf('%0100d', value) FROM $gen;"
load c2.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  INSERT INTO t SELECT (value*2654435761)%4294967291,
    printf('%0100d', value) FROM $gen;"
load c3.db "CREATE TABLE w(k BLOB PRIMARY KEY, v INTEGER) WITHOUT ROWID;
  INSERT INTO w SELECT sha3(value,256), value FROM $gen;"
load c4.db "CREATE TABLE w(k BLOB PRIMARY KEY, v INTEGER) WITHOUT ROWID;
  INSERT INTO w SELECT sha3(value,256), value FROM $gen ORDER BY 1;"
load c5.db "CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
  CREATE INDEX k_h ON k(h);
  INSERT INTO k SELECT value, sha3(value,256) FROM $gen;"
load c6.db "CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
  INSERT INTO k SELECT value, sha3(value,256) FROM $gen;
  CREATE INDEX k_h ON k(h);"
load c7.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  INSERT INTO t SELECT value, printf('%0100d', value) FROM $gen
    ORDER BY value DESC;"

summary() {  # summary <case> <db> <tree> <label>
  sqlite3 "$2" "SELECT printf('%-2s %-21s %4d %3d '
      || '%5.1f %5.1f %5.1f %5.1f %5.1f %5.1f',
      '$1', '$4',
      sum(pagetype='leaf'), sum(pagetype='internal'),
      1.0*sum(iif(pagetype='leaf',ncell,0))/sum(pagetype='leaf'),
      1.0*sum(iif(pagetype='leaf',pgsize-unused-8,0))
         /sum(iif(pagetype='leaf',ncell,0)),
      100.0*sum(iif(pagetype='leaf',pgsize-unused,0))
           /sum(iif(pagetype='leaf',pgsize,0)),
      min(iif(pagetype='leaf',100.0*(pgsize-unused)/pgsize,NULL)),
      max(iif(pagetype='leaf',100.0*(pgsize-unused)/pgsize,NULL)),
      (SELECT 100.0*(pgsize-unused)/pgsize FROM dbstat
        WHERE name='$3' AND pagetype='leaf' ORDER BY path DESC LIMIT 1))
    FROM dbstat WHERE name='$3';"
}

hist() {  # hist <case> <db> <tree>: leaves per 5-point fill bucket
  sqlite3 "$2" "SELECT '$1 ' || group_concat(b || ':' || c, ' ')
      || ' n=' || sum(c)
      || printf(' ge75=%.1f%%', 100.0*sum(iif(b>=75,c,0))/sum(c)) FROM (
      SELECT CAST(100.0*(pgsize-unused)/pgsize/5 AS INT)*5 AS b,
             count(*) AS c
      FROM dbstat WHERE name='$3' AND pagetype='leaf'
      GROUP BY b ORDER BY b);"
}

echo "case tree                leaf int /leaf  cell  fill   min   max  last"
summary 1 c1.db t "rowid ascending"
summary 2 c2.db t "rowid random"
summary 3 c3.db w "without rowid random"
summary 4 c4.db w "without rowid sorted"
summary 5 c5.db k_h "index before load"
summary 6 c6.db k_h "index CREATE INDEX"
summary 7 c7.db t "rowid descending"
echo "histogram: bucket:leaves, bucket b = fill in [b, b+5)"
echo "n = leaves, ge75 = share of leaves with fill >= 75"
hist 2 c2.db t
hist 3 c3.db w
hist 5 c5.db k_h
hist 7 c7.db t
```

</details>

<details>
<summary>Output</summary>

```bash
bash fill_by_order.sh
# -> case tree                leaf int /leaf  cell  fill   min   max  last
# -> 1  rowid ascending       2703   8  37.0 109.8  99.4  70.0  99.6  70.0
# -> 2  rowid random          3075  10  32.5 111.9  89.1  49.0  98.6  85.0
# -> 3  without rowid random  1099  15  90.0  40.7  89.6  48.9  99.8  89.6
# -> 4  without rowid sorted  1120  15  88.3  40.7  87.9  87.3  98.4  96.5
# -> 5  index before load     1099  15  90.0  40.7  89.6  48.9  99.8  89.6
# -> 6  index CREATE INDEX     991  12  99.9  40.7  99.4  11.1  99.8  11.1
# -> 7  rowid descending      5261  21  19.0 109.8  51.2  47.9  97.8  51.2
# -> histogram: bucket:leaves, bucket b = fill in [b, b+5)
# -> n = leaves, ge75 = share of leaves with fill >= 75
# -> 2 45:53 50:64 55:15 60:7 65:5 70:117 75:293 80:232 85:324 90:764 95:1201 n=3075 ge75=91.5%
# -> 3 45:18 50:24 55:4 60:4 65:1 70:36 75:96 80:64 85:167 90:262 95:423 n=1099 ge75=92.1%
# -> 5 45:18 50:24 55:4 60:4 65:1 70:36 75:96 80:64 85:167 90:262 95:423 n=1099 ge75=92.1%
# -> 7 45:3 50:5255 75:1 85:1 95:1 n=5261 ge75=0.1%
```

</details>

Sáu điều đọc được từ bảng:

- **Rowid tăng dần đầy 99.4%.** Mọi lần tràn đi `balance_quick()`, nên mọi page lá trừ page cuối giữ nguyên lúc đầy, 37 cell. Page cuối còn đang nạp, nên min và last đều là 70.0%.
- **Khoá ngẫu nhiên đầy khoảng 89%**, ở bảng rowid, bảng `WITHOUT ROWID` hay index tạo trước khi nạp. Hơn 91% page lá đầy từ 75% trở lên. Mục 7.1 giải thích con số này.
- **Bảng `WITHOUT ROWID` và index tạo trước khi nạp cho ra cùng một cây.** Record `(k, v)` với `v = i` có cùng byte với entry `(h, rowid)` với rowid là `i`, và khoá tới theo cùng thứ tự.
- **Khoá tăng dần vào index B-tree chỉ đầy 87.9%.** Index B-tree không có `balance_quick()`. Mỗi lần tách, page trái nhất trong bốn page mới đầy khoảng 88% và không còn nằm trong ba page cuối, nên không bao giờ được chạm lại (mục 7.2).
- **`CREATE INDEX` sau khi nạp đầy 99.4%** nhờ cờ bulk load (mục 7.2). Page lá cuối mới đầy 11.1%.
- **Rowid giảm dần chỉ đầy 51.2%**, nên cần 5261 page lá thay vì 2703 như rowid tăng dần. Row mới luôn vào page lá đầu, nên `balance_quick()` không chạy lần nào. 5255 trong 5261 page lá dừng ở khoảng nửa page (mục 7.3).

### 7.1. Chèn ngẫu nhiên

Với khoá ngẫu nhiên, khoá mới hiếm khi lớn hơn mọi khoá đã có, nên lần tràn gần như luôn đi `balance_nonroot()`. Lab dưới đây không có lần `balance_quick()` nào. Chương trình dưới đây nạp 20000 rowid ngẫu nhiên bằng `sqlite3-trace`, rồi gom mọi dòng `BALANCE:` của page lá theo số page vào và số page ra.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# How full the leaf pages are right after balance_nonroot() under random
# inserts: 20000 rows (100-byte text) into a rowid table in pseudo-random
# rowid order, traced with btree.c's BALANCE lines. Each call prints
#   BALANCE: old: P(nc=N) ...          the 1-3 sibling pages it takes
#   BALANCE: new: P(S nc=N) ...        the pages it leaves, S = szNew
#   BALANCE: finished: old=a new=b ...
# S counts cells and cell pointers; a leaf has 4096 - 8 = 4088 bytes for
# them (usableSpace in btree.c), so S / 4088 is the leaf fill right after
# the call. Leaf cells are about 112 bytes and interior cells 11 bytes, so a
# call with more than 50 bytes per cell is a leaf-level call.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000.
# Run with PATH set to the SQLite build:
#   bash split_fill.sh
export LC_ALL=C
sqlite3-trace rand.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  INSERT INTO t SELECT (value*2654435761)%4294967291,
    printf('%0100d', value) FROM generate_series(1,20000);" > rand.log
grep '^INSERT' rand.log | awk '{print $2}' | sort | uniq -c |
  awk '{printf "%s%s: %d", sep, $2, $1; sep = ", "} END {print ""}' |
  sed 's/^/INSERT lines by tree root: /'
grep '^BALANCE: \(new\|finished\)' rand.log > balance.txt

python3 - <<'PY'
import re
calls = []
new = None
for line in open('balance.txt'):
    if line.startswith('BALANCE: new:'):
        new = [(int(s), int(n)) for p, s, n in
               re.findall(r'(\d+)\((\d+) nc=(\d+)\)', line) if p != '0']
    else:
        old, cnt = re.search(r'old=(\d+) new=(\d+)', line).groups()
        calls.append((int(old), int(cnt), new))

leaf = [c for c in calls
        if sum(s for s, n in c[2]) / sum(n for s, n in c[2]) > 50]
print('balance_nonroot calls: %d, leaf level %d, interior level %d'
      % (len(calls), len(leaf), len(calls) - len(leaf)))
kinds = {}
for old, cnt, pages in leaf:
    kinds[(old, cnt)] = kinds.get((old, cnt), 0) + 1
print('leaf calls by (old, new):')
for k, v in sorted(kinds.items()):
    print('  old=%d new=%d: %d' % (k[0], k[1], v))

def show(old, cnt):
    sel = [p for o, c, p in leaf if o == old and c == cnt]
    fill = [100.0 * s / 4088 for p in sel for s, n in p]
    print('old=%d new=%d: %d calls, %d new pages, S/4088 avg %.1f, '
          'min %.1f, max %.1f' % (old, cnt, len(sel), len(fill),
          sum(fill) / len(fill), min(fill), max(fill)))
    for i in range(cnt):
        col = [100.0 * p[i][0] / 4088 for p in sel]
        print('  page %d of %d: avg %.1f, min %.1f, max %.1f'
              % (i + 1, cnt, sum(col) / len(col), min(col), max(col)))
    need = [100.0 * sum(s for s, n in p) / (3 * 4088) for p in sel]
    print('  sum of S / (3 * 4088): avg %.1f, min %.1f, max %.1f'
          % (sum(need) / len(need), min(need), max(need)))

show(3, 4)
show(3, 3)
added = sum(c - o for o, c, p in leaf)
print('leaf pages added by leaf calls: %d, leaves expected 1 + %d = %d'
      % (added, added, 1 + added))
PY
sqlite3 rand.db "SELECT printf('final: %d leaves, fill %.1f',
    count(*), 100.0*sum(pgsize-unused)/sum(pgsize))
  FROM dbstat WHERE name='t' AND pagetype='leaf';"
```

</details>

<details>
<summary>Output</summary>

```bash
bash split_fill.sh
# -> INSERT lines by tree root: table=1: 2, table=2: 20000
# -> balance_nonroot calls: 3826, leaf level 3825, interior level 1
# -> leaf calls by (old, new):
# ->   old=1 new=2: 1
# ->   old=2 new=2: 1
# ->   old=2 new=3: 1
# ->   old=3 new=3: 3208
# ->   old=3 new=4: 614
# -> old=3 new=4: 614 calls, 2456 new pages, S/4088 avg 74.6, min 48.9, max 90.2
# ->   page 1 of 4: avg 87.7, min 86.9, max 90.2
# ->   page 2 of 4: avg 87.5, min 84.2, max 87.7
# ->   page 3 of 4: avg 73.9, min 73.3, max 74.0
# ->   page 4 of 4: avg 49.3, min 48.9, max 49.3
# ->   sum of S / (3 * 4088): avg 99.5, min 98.6, max 99.5
# -> old=3 new=3: 3208 calls, 9624 new pages, S/4088 avg 93.4, min 63.0, max 98.6
# ->   page 1 of 3: avg 95.5, min 82.2, max 98.6
# ->   page 2 of 3: avg 94.5, min 79.5, max 98.6
# ->   page 3 of 3: avg 90.2, min 63.0, max 98.6
# ->   sum of S / (3 * 4088): avg 93.4, min 74.9, max 98.6
# -> leaf pages added by leaf calls: 616, leaves expected 1 + 616 = 617
# -> final: 617 leaves, fill 88.8
```

</details>

Phần lớn lần tràn không thêm page nào. 3208 lần `old=3 new=3` chỉ chia lại cell của ba page anh em, và sau đó ba page đầy trung bình 93.4%. Page mới chỉ xuất hiện khi ba page không còn chứa nổi mọi cell: 614 lần `old=3 new=4`, lúc ba page cộng lại đã đầy 98.6% tới 99.5%. Bốn page sau lần chia đó đầy 87.7%, 87.5%, 73.9% và 49.3%, trung bình 74.6%. Page bên phải nhất đầy khoảng một nửa: cặp phải nhất chia lại cell của một page đầy và page mới, rồi không cặp nào xét lại page mới (mục 6.4). Các lần chèn sau lấp dần các page đó trước lần chia tiếp theo, nên độ đầy của cả cây ở quanh 89%. Số page lá 617 bằng 1 cộng 616 page mà các lần `balance_nonroot()` thêm vào, nên `balance_quick()` không chạy lần nào.

B-tree trong sách tách page tràn thành hai page, mỗi page đầy khoảng một nửa ngay sau lần tách. SQLite chỉ thêm page khi ba page đã đầy, và bốn page sau lần tách bắt đầu từ trung bình 74.6%.

### 7.2. Cờ bulk load

`CREATE INDEX` không chèn từng row theo thứ tự của bảng. Nó đưa mọi khoá vào một bộ sắp xếp (sorter), rồi chèn khoá đã sắp xếp vào index qua cursor mở bằng cờ `OPFLAG_BULKCSR` ([`build.c` dòng 3807-3829](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L3807-L3829)). Cờ này tới B-tree thành gợi ý `BTREE_BULKLOAD` ([`vdbe.c` dòng 4461-4467](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4461-L4467)). `balance()` chuyển nó cho `balance_nonroot()` dưới tên `bBulk` ([`btree.c` dòng 9228-9229](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9228-L9229)). Với `bBulk`, `balance_nonroot()` đổi hai chỗ:

- Nhóm page anh em chỉ gồm hai page thay vì ba, ở mọi vị trí. Page tràn là con cuối thì nhóm là hai con cuối ([dòng 8311-8325](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8311-L8325)).
- Bước chỉnh từ phải sang trái dừng ngay khi page phải không rỗng ([dòng 8630-8631](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8630-L8631)), nên page trái giữ nguyên lúc đầy.

Khi đủ điều kiện của xfer optimization ([`insert.c` dòng 3012](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c#L3012)), lệnh `INSERT INTO t2 SELECT * FROM t1` chép nguyên record từ bảng này sang bảng kia, và cũng mở index với cờ này ([dòng 3332-3334](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c#L3332-L3334)). `VACUUM` chép từng bảng bằng chính lệnh đó ([`vacuum.c` dòng 313-315](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vacuum.c#L313-L315)). Chương trình dưới đây nạp cùng 3000 khoá đã sắp xếp vào hai index: một index tạo bằng `CREATE INDEX` sau khi nạp, một index có sẵn trước khi nạp. Nó in vài lần `balance_nonroot()` của mỗi bên.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# One-input change: the same 3000 index entries (h, rowid), h = sha3(i,256),
# reach the index k_h in ascending h order in both runs. Run "bulk" builds
# the index with CREATE INDEX after the load (cursor hint BTREE_BULKLOAD).
# Run "nobulk" creates the index first and inserts the rows ORDER BY h
# (plain cursor, no hint). The script prints btree.c's BALANCE lines of the
# index tree only (those that follow an INSERT into the index root), the
# count of balance_nonroot calls by (old, new) pages, and the final leaf fill.
# For "nobulk" it also prints the fill range of the left page over all
# old=3 new=4 calls.
# In "new: P(S nc=N)" S is szNew, the bytes of cells and cell pointers; a
# leaf page also holds an 8-byte header, so its fill is (S + 8) / 4096.
# Defaults: page_size 4096, journal_mode delete, cache_size -2000.
# Run with PATH set to the SQLite build:
#   bash bulk_flag.sh
export LC_ALL=C
gen="generate_series(1,3000)"

sqlite3-trace bulk.db "CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
  INSERT INTO k SELECT value, sha3(value,256) FROM $gen;
  CREATE INDEX k_h ON k(h);" > bulk.log
sqlite3-trace nobulk.db "CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);
  CREATE INDEX k_h ON k(h);
  INSERT INTO k SELECT value, sha3(value,256) FROM $gen ORDER BY 2;" \
  > nobulk.log

index_balance() {  # index_balance <db> <log>: BALANCE lines of k_h only
  root=$(sqlite3 "$1" "SELECT rootpage FROM sqlite_schema WHERE name='k_h'")
  awk -v t="table=$root" '/^INSERT/ {cur = $2}
    /^BALANCE: (old|new|finished)/ && cur == t' "$2" |
    sed 's/ 0(0 nc=0)//g; s/ 0(nc=0)//g'
}

groups() {  # groups <file> <n...>: print the lines of the listed calls
  awk -v want=" $* " '/^BALANCE: old/ {n++} index(want, " " n " ")' "$1"
}

counts() {  # counts <file>: balance_nonroot calls by (old, new)
  grep '^BALANCE: finished' "$1" | awk '{print $3, $4}' | sort | uniq -c |
    awk '{printf "%s%s %s: %d", sep, $2, $3, $1; sep = ", "} END {print ""}'
}

fill() {  # fill <db>: leaf pages and leaf fill of k_h
  sqlite3 "$1" "SELECT printf('k_h leaves %d, entries/leaf %.1f, fill %.1f',
      count(*), 1.0*sum(ncell)/count(*),
      100.0*sum(pgsize-unused)/sum(pgsize))
    FROM dbstat WHERE name='k_h' AND pagetype='leaf';"
}

left_fill() {  # left_fill <file> <call>: fill of the left page a call leaves
  awk -v c="$2" '/^BALANCE: old/ {n++}
    /^BALANCE: new/ && n == c {
      split($3, a, "("); sz = a[2] + 0
      printf "call %d left page: %d + 8 = %d bytes, fill %.1f\n",
        c, sz, sz + 8, 100 * (sz + 8) / 4096 }' "$1"
}

left_range() {  # left_range <file>: left page over all old=3 new=4 calls
  awk '/^BALANCE: new/ { split($3, a, "("); sz = a[2] + 0
      sub(/^nc=/, "", $4); nc = $4 + 0 }
    /old=3 new=4/ { n++
      if (n == 1 || sz < lo) lo = sz; if (n == 1 || sz > hi) hi = sz
      if (n == 1 || nc < clo) clo = nc; if (n == 1 || nc > chi) chi = nc }
    END { printf "left page over all %d old=3 new=4 calls: nc %d-%d, " \
            "%d-%d bytes, fill min %.1f max %.1f\n", n, clo, chi, lo, hi,
            100 * (lo + 8) / 4096, 100 * (hi + 8) / 4096 }' "$1"
}

index_balance bulk.db bulk.log > bulk.txt
index_balance nobulk.db nobulk.log > nobulk.txt
split4=$(grep '^BALANCE: \(old\|finished\)' nobulk.txt |
  awk '/^BALANCE: old/ {n++} /old=3 new=4/ {print n; exit}')

echo "== bulk: CREATE INDEX after the load, calls 1, 2, 3"
groups bulk.txt 1 2 3
left_fill bulk.txt 3
counts bulk.txt
fill bulk.db
echo "== nobulk: index before the load, calls 1, $split4, $((split4+1))"
groups nobulk.txt 1 "$split4" $((split4+1))
left_fill nobulk.txt "$split4"
left_range nobulk.txt
counts nobulk.txt
fill nobulk.db
```

</details>

<details>
<summary>Output</summary>

```bash
bash bulk_flag.sh
# -> == bulk: CREATE INDEX after the load, calls 1, 2, 3
# -> BALANCE: old: 34(nc=102)
# -> BALANCE: new: 34(4033 nc=101) 35(40 nc=1)
# -> BALANCE: finished: old=1 new=2 cells=103
# -> BALANCE: old: 34(nc=101) 35(nc=102)
# -> BALANCE: new: 34(4073 nc=102) 35(4078 nc=102)
# -> BALANCE: finished: old=2 new=2 cells=205
# -> BALANCE: old: 34(nc=102) 35(nc=102)
# -> BALANCE: new: 34(4073 nc=102) 35(4038 nc=101) 36(40 nc=1)
# -> BALANCE: finished: old=2 new=3 cells=206
# -> call 3 left page: 4073 + 8 = 4081 bytes, fill 99.6
# -> old=1 new=2: 1, old=2 new=2: 28, old=2 new=3: 28
# -> k_h leaves 30, entries/leaf 99.0, fill 96.8
# -> == nobulk: index before the load, calls 1, 13, 14
# -> BALANCE: old: 4(nc=102)
# -> BALANCE: new: 4(2036 nc=51) 5(2037 nc=51)
# -> BALANCE: finished: old=1 new=2 cells=103
# -> BALANCE: old: 4(nc=102) 5(nc=102) 9(nc=102)
# -> BALANCE: new: 4(3593 nc=90) 5(3558 nc=89) 9(3039 nc=76) 11(2040 nc=51)
# -> BALANCE: finished: old=3 new=4 cells=309
# -> BALANCE: old: 5(nc=89) 9(nc=76) 11(nc=102)
# -> BALANCE: new: 5(3718 nc=93) 9(3679 nc=92) 11(3317 nc=83)
# -> BALANCE: finished: old=3 new=3 cells=270
# -> call 13 left page: 3593 + 8 = 3601 bytes, fill 87.9
# -> left page over all 30 old=3 new=4 calls: nc 90-90, 3592-3599 bytes, fill min 87.9 max 88.1
# -> old=1 new=2: 1, old=2 new=2: 5, old=2 new=3: 1, old=3 new=3: 147, old=3 new=4: 30
# -> k_h leaves 33, entries/leaf 89.9, fill 87.9
```

</details>

Hai bên giống nhau ở lần đầu, nhưng khác ở bước chỉnh. Với cờ bulk, 103 cell chia thành 101 và 1, cộng 1 cell lên page cha làm khoá chia. Không có cờ, chúng chia thành 51 và 51, cũng cộng 1 khoá chia. Từ lần thứ hai, bản bulk chỉ lấy hai page cuối: lần này lấp page trái lên 102 cell, lần sau mở page mới với 1 cell. Page trái dừng ở 99.6% và không còn nằm trong hai page cuối. Bản không có cờ giữ ba page cuối luôn gần đầy bằng 147 lần `old=3 new=3`. Cả 30 lần `old=3 new=4` đều để lại page trái nhất với 90 entry, đầy 87.9% tới 88.1%. Khoá chỉ tăng, nên page đó không bao giờ được chạm lại. Đó chính là con số 87.9% của trường hợp 4 ở bảng đầu mục 7.

Bảng ví dụ ở mục 4 cho thấy cùng cơ chế ở quy mô nhỏ. Chương trình dưới đây in các dòng TRACE khi nạp bảng 1000 row, và khi `CREATE INDEX` tạo `t_name`. Rồi nó tạo cùng index trước khi nạp để so độ đầy.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# How the two trees were built, from btree.c TRACE lines: the table filled by
# rowid-ordered INSERTs (balance_deeper once, then balance_quick, which has no
# TRACE line and shows as a bare ALLOCATE), the index by CREATE INDEX (bulk
# load hint, balance_nonroot keeps the left sibling full). Then the one-input
# change: the same index created before the INSERT instead of after it.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash index_build_trace.sh
fill="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;"
echo "-- after.db: table fill, TRACE lines other than INSERT"
sqlite3-trace after.db "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
$fill" > fill.log
grep -v '^INSERT' fill.log
echo "INSERT lines into table=2: $(grep -c "^INSERT: table=2 " fill.log)"
echo "-- after.db: CREATE INDEX t_name ON t(name), TRACE lines other than INSERT"
sqlite3-trace after.db "CREATE INDEX t_name ON t(name);" > index.log
grep -v '^INSERT' index.log | sed 's/ 0(0 nc=0)//g; s/ 0(nc=0)//g'
echo "INSERT lines into table=8: $(grep -c "^INSERT: table=8 " index.log)"
echo "-- before.db: same rows, index created before the fill"
sqlite3 before.db "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
CREATE INDEX t_name ON t(name);
$fill"
echo "-- t_name: db|leaf_pages|leaf_entries|interior_entries|leaf_unused|leaf_fill_pct"
for db in after before; do
  sqlite3 $db.db "SELECT '$db', count(*), sum(ncell),
                    (SELECT sum(ncell) FROM dbstat
                     WHERE name = 't_name' AND pagetype = 'internal'),
                    sum(unused),
                    printf('%.1f', 100.0 * (count(*) * 4088 - sum(unused))
                                         / (count(*) * 4088))
                  FROM dbstat WHERE name = 't_name' AND pagetype = 'leaf';"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash index_build_trace.sh
# -> -- after.db: table fill, TRACE lines other than INSERT
# -> ALLOCATE: 2 from end of file
# -> ALLOCATE: 3 from end of file
# -> BALANCE: copy root 2 into 3
# -> ALLOCATE: 4 from end of file
# -> ALLOCATE: 5 from end of file
# -> ALLOCATE: 6 from end of file
# -> ALLOCATE: 7 from end of file
# -> INSERT lines into table=2: 1000
# -> -- after.db: CREATE INDEX t_name ON t(name), TRACE lines other than INSERT
# -> ALLOCATE: 8 from end of file
# -> ALLOCATE: 9 from end of file
# -> BALANCE: copy root 8 into 9
# -> BALANCE: old: 9(nc=257)
# -> ALLOCATE: 10 from end of file
# -> BALANCE: new: 9(4063 nc=256) 10(16 nc=1)
# -> BALANCE: finished: old=1 new=2 cells=258
# -> BALANCE: old: 9(nc=256) 10(nc=257)
# -> BALANCE: new: 9(4079 nc=257) 10(4081 nc=257)
# -> BALANCE: finished: old=2 new=2 cells=515
# -> BALANCE: old: 9(nc=257) 10(nc=257)
# -> ALLOCATE: 11 from end of file
# -> BALANCE: new: 9(4079 nc=257) 10(4066 nc=256) 11(16 nc=1)
# -> BALANCE: finished: old=2 new=3 cells=516
# -> BALANCE: old: 10(nc=256) 11(nc=257)
# -> BALANCE: new: 10(4081 nc=257) 11(4078 nc=257)
# -> BALANCE: finished: old=2 new=2 cells=515
# -> BALANCE: old: 10(nc=257) 11(nc=257)
# -> ALLOCATE: 12 from end of file
# -> BALANCE: new: 10(4081 nc=257) 11(4062 nc=256) 12(16 nc=1)
# -> BALANCE: finished: old=2 new=3 cells=516
# -> INSERT lines into table=8: 1000
# -> -- before.db: same rows, index created before the fill
# -> -- t_name: db|leaf_pages|leaf_entries|interior_entries|leaf_unused|leaf_fill_pct
# -> after|4|997|3|528|96.8
# -> before|5|996|4|4632|77.3
```

</details>

Bảng được nạp bằng một lần `balance_deeper()` rồi chỉ toàn `balance_quick()`, nên chỉ có các dòng `ALLOCATE`. Index thì đi `balance_nonroot()` với cờ bulk. Mỗi lần tràn đầu tiên của một page, page đó còn 256 entry và page mới nhận 1 entry. Lần tràn kế tiếp lấp page trái lên lại 257 entry. Lần chia cuối để page 11 ở 256 entry, và page 12 chỉ nhận thêm 226 entry trước khi hết dữ liệu. Vì thế page 11 dừng ở 256 entry với 26 byte trống (mục 4.2). Tạo cùng index trước khi nạp cho 5 page lá đầy 77.3%, thay vì 4 page lá đầy 96.8%.

### 7.3. Rowid giảm dần

Rowid giảm dần cho cây vơi nhất trong bảy trường hợp, dù khoá tới theo đúng thứ tự. Mỗi row mới nhỏ hơn mọi row đã có, nên luôn vào page lá đầu, con 0 của page cha. Cell tràn đứng ở đầu page chứ không ở cuối, nên điều kiện 3 và 5 của `balance_quick()` đều sai (mục 6.2), và mọi lần tràn đi `balance_nonroot()`. Chương trình dưới đây nạp lại trường hợp 7 bằng `sqlite3-trace`. Nó đếm các lần `balance_nonroot()` theo tầng và theo số page vào, ra, in một lần `old=3 new=4` điển hình, rồi chạy lại bước 3 và bước 4 của mục 6.4 trên 112 cell 110 byte.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why a rowid table loaded in descending rowid order ends with half-full
# leaves. The same 100000 rows as case 7 of fill_by_order.sh (rowid i,
# 100-byte text) are loaded with the TRACE build, largest rowid first.
# The script prints which leaf each INSERT lands on, the balance_nonroot
# calls by level and (old, new) pages, the old pages the leaf calls take,
# one typical old=3 new=4 call next to a model of its steps 3 and 4, and
# the leaf cell counts at the end. A call with more than 50 bytes per cell
# in its "new:" line is a leaf call (leaf cells 110 bytes, interior 9).
# Defaults: page_size 4096, journal_mode delete, cache_size -2000.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash descending_split.sh
export LC_ALL=C
sqlite3-trace d.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
  INSERT INTO t SELECT value, printf('%0100d', value)
    FROM generate_series(1,100000) ORDER BY value DESC;" > d.log

grep '^INSERT: table=2' d.log | awk '{print $5}' | sort | uniq -c |
  awk '{printf "%s%s: %d", sep, $2, $1; sep = ", "} END {print ""}' |
  sed 's/^/INSERT lines into t by page: /'
sqlite3 d.db "SELECT printf('page 3 is the left-most leaf: path %s', path)
  FROM dbstat WHERE name='t' AND pageno=3;"
grep '^BALANCE: \(old\|new\|finished\)' d.log |
  sed 's/ 0(0 nc=0)//g; s/ 0(nc=0)//g' > balance.txt

python3 - <<'PY'
import re
calls = []
for line in open('balance.txt'):
    if line.startswith('BALANCE: old:'):
        old = re.findall(r'(\d+)\(nc=(\d+)\)', line)
        text = [line.rstrip()]
    elif line.startswith('BALANCE: new:'):
        new = [(int(p), int(s), int(n)) for p, s, n in
               re.findall(r'(\d+)\((\d+) nc=(\d+)\)', line)]
        text.append(line.rstrip())
    else:
        text.append(line.rstrip())
        o, n = re.search(r'old=(\d+) new=(\d+)', line).groups()
        per_cell = sum(s for p, s, c in new) / sum(c for p, s, c in new)
        calls.append((int(o), int(n), per_cell > 50, old, new, text))

print('balance_nonroot calls by level and (old, new):')
kinds = {}
for o, n, leaf, old, new, text in calls:
    key = ('leaf' if leaf else 'interior', o, n)
    kinds[key] = kinds.get(key, 0) + 1
for k in sorted(kinds, key=lambda k: (k[0] != 'leaf', k[1], k[2])):
    print('  %-8s old=%d new=%d: %d' % (k[0], k[1], k[2], kinds[k]))

leaf = [c for c in calls if c[2]]
lists = {}
for o, n, l, old, new, text in leaf:
    key = ' '.join(p for p, c in old)
    lists[key] = lists.get(key, 0) + 1
print('leaf calls by old pages: ' + ', '.join(
    '%s: %d' % (k, v) for k, v in sorted(lists.items())))
fourth = set(new[3][0] for o, n, l, old, new, text in leaf if n == 4)
seen = set(int(p) for o, n, l, old, new, text in leaf for p, c in old)
print('4th pages made by leaf old=3 new=4 calls: %d, later taken as old: %d'
      % (len(fourth), len(fourth & seen)))

split = [c for c in leaf if c[0] == 3 and c[1] == 4]
shapes = {}
for o, n, l, old, new, text in split:
    key = ' '.join(str(c) for p, s, c in new)
    shapes[key] = shapes.get(key, 0) + 1
print('leaf old=3 new=4 cells per new page: ' + ', '.join(
    '%s: %d' % (k, v) for k, v in
    sorted(shapes.items(), key=lambda kv: -kv[1])))
typical = max(shapes, key=shapes.get)
first = next(c for c in split
             if ' '.join(str(x[2]) for x in c[4]) == typical)
print('first call with the common shape (leaf call %d):'
      % (leaf.index(first) + 1))
for t in first[5]:
    print('  ' + t)
s = first[4][3][1]
print('  4th page: %d + 8 = %d bytes, fill %.1f'
      % (s, s + 8, 100 * (s + 8) / 4096))
kept = sum(x[2] for x in first[4][:3])
print('  pages 3 4 5 keep %d cells, next split at 3 * 37 + 1 = 112 cells, '
      'after %d inserts' % (kept, 112 - kept))
print('  leaf old=3 new=3 calls per old=3 new=4 call: %d / %d = %.1f'
      % (kinds[('leaf', 3, 3)], len(split),
         kinds[('leaf', 3, 3)] / len(split)))

# Steps 3 and 4 of balance_nonroot (btree.c 8559-8602, 8614-8646) on
# 112 leaf cells of 108 bytes + 2-byte pointer: page 0 holds 37 + the
# overflow cell, pages 1 and 2 hold 37. usable = 4096 - 12 + 4 (8540).
usable, cell = 4096 - 12 + 4, 108 + 2
pages = [38, 37, 37]
for i in range(len(pages)):
    while pages[i] * cell > usable:
        if i + 1 >= len(pages):
            pages.append(0)
        pages[i] -= 1
        pages[i + 1] += 1
    while i + 1 < len(pages) and pages[i + 1] > 0 \
            and (pages[i] + 1) * cell <= usable:
        pages[i] += 1
        pages[i + 1] -= 1
print('model, %d cells of %d bytes, usable %d:' % (sum(pages), cell, usable))
print('  step 3 left packing: ' + ' '.join(map(str, pages)))
k = len(pages)
for i in range(k - 1, 0, -1):
    left, right = pages[i - 1], pages[i]
    while not (pages[i] != 0 and (pages[i] + 1) * cell >
               pages[i - 1] * cell - (cell - 2 + (0 if i == k - 1 else 2))):
        pages[i] += 1
        pages[i - 1] -= 1
    print('  step 4, pages %d and %d: %d + %d = %d cells -> %d and %d'
          % (i - 1, i, left, right, left + right, pages[i - 1], pages[i]))
print('  result: ' + ' '.join(map(str, pages)))
PY

echo "leaf cell counts at the end (cells: leaves, first rowid-last rowid):"
sqlite3 d.db "WITH l AS (
    SELECT ncell, sum(ncell) OVER (ORDER BY path) AS hi
    FROM dbstat WHERE name='t' AND pagetype='leaf')
  SELECT printf('  %d: %d', ncell, count(*))
    || iif(count(*) <= 3, ' (' || group_concat((hi-ncell+1) || '-' || hi,
           ', ') || ')', '')
  FROM l GROUP BY ncell ORDER BY ncell;"
sqlite3 d.db "SELECT printf('leaves %d, rows %d, fill %.1f',
    count(*), sum(ncell), 100.0*sum(pgsize-unused)/sum(pgsize))
  FROM dbstat WHERE name='t' AND pagetype='leaf';"
```

</details>

<details>
<summary>Output</summary>

```bash
bash descending_split.sh
# -> INSERT lines into t by page: page=2: 38, page=3: 99962
# -> page 3 is the left-most leaf: path /000/000/
# -> balance_nonroot calls by level and (old, new):
# ->   leaf     old=1 new=2: 1
# ->   leaf     old=2 new=2: 5
# ->   leaf     old=2 new=3: 1
# ->   leaf     old=3 new=3: 36831
# ->   leaf     old=3 new=4: 5258
# ->   interior old=1 new=2: 1
# ->   interior old=2 new=2: 8
# ->   interior old=2 new=3: 1
# ->   interior old=3 new=3: 279
# ->   interior old=3 new=4: 17
# -> leaf calls by old pages: 3: 1, 3 4: 6, 3 4 5: 42089
# -> 4th pages made by leaf old=3 new=4 calls: 5258, later taken as old: 0
# -> leaf old=3 new=4 cells per new page: 33 32 28 19: 5250, 34 32 27 19: 4, 33 33 28 18: 3, 33 33 27 19: 1
# -> first call with the common shape (leaf call 18):
# ->   BALANCE: old: 3(nc=37) 4(nc=37) 5(nc=37)
# ->   BALANCE: new: 3(3630 nc=33) 4(3520 nc=32) 5(3080 nc=28) 6(2090 nc=19)
# ->   BALANCE: finished: old=3 new=4 cells=112
# ->   4th page: 2090 + 8 = 2098 bytes, fill 51.2
# ->   pages 3 4 5 keep 93 cells, next split at 3 * 37 + 1 = 112 cells, after 19 inserts
# ->   leaf old=3 new=3 calls per old=3 new=4 call: 36831 / 5258 = 7.0
# -> model, 112 cells of 110 bytes, usable 4088:
# ->   step 3 left packing: 37 37 37 1
# ->   step 4, pages 2 and 3: 37 + 1 = 38 cells -> 19 and 19
# ->   step 4, pages 1 and 2: 37 + 19 = 56 cells -> 28 and 28
# ->   step 4, pages 0 and 1: 37 + 28 = 65 cells -> 33 and 32
# ->   result: 33 32 28 19
# -> leaf cell counts at the end (cells: leaves, first rowid-last rowid):
# ->   18: 3 (121-138, 139-156, 16383-16400)
# ->   19: 5255
# ->   30: 1 (72-101)
# ->   34: 1 (38-71)
# ->   37: 1 (1-37)
# -> leaves 5261, rows 100000, fill 51.2
```

</details>

Sau 38 row đầu, mọi row đều vào page 3, page lá đầu (`/000/000/`). 42089 lần cân bằng ở tầng lá lấy page 3, 4 và 5, đúng quy tắc của bước 1 cho con 0. Một lần `old=3 new=4` diễn ra như sau:

1. Ba page 3, 4, 5 đều đầy 37 cell, và page 3 có thêm 1 cell tràn, tổng 112 cell.
2. Bước 3 dồn trái thành 37, 37, 37 cell, và đẩy 1 cell thừa sang page mới ở bên phải.
3. Bước 4 chỉnh từ phải sang trái. Cặp cuối chia 37 + 1 = 38 cell thành 19 và 19. Cặp giữa chia 37 + 19 = 56 cell thành 28 và 28. Cặp đầu chia 37 + 28 = 65 cell thành 33 và 32.
4. Page mới với 19 cell thành con 3. Lần tràn sau lại lấy con 0, 1 và 2, nên không lần nào chạm lại page đó (`later taken as old: 0`).

Sau mỗi lần như vậy, page 3, 4, 5 giữ 93 cell, và lần `old=3 new=4` kế tiếp đến sau 19 lần chèn, khi ba page có lại 112 cell. Ở giữa, trung bình 7 lần `old=3 new=3` chia lại cell của ba page đó. Mỗi chu kỳ để lại một page 19 cell, đầy 51.2%, nên 5255 trong 5261 page lá dừng ở 19 row. Rowid tăng dần không gặp chuyện này, vì mỗi lần tràn ở cuối cây đi `balance_quick()` và để nguyên page đầy (mục 6.3).

### 7.4. Page nhánh khi rowid tăng dần

Ở bảng rowid tăng dần, page lá đầy 99.4% nhờ `balance_quick()`. Mục 3.4 lại cho thấy bảy page nhánh tầng 2 của bảng 1 triệu row chỉ có 397 tới 444 cell, dưới mức tối đa 453. Page nhánh của table B-tree không bao giờ đi `balance_quick()`, vì điều kiện 1 đòi page lá (`intKeyLeaf`, mục 6.2). Mỗi khoá chia mà `balance_quick()` đưa lên được chèn vào cuối page nhánh phải nhất. Tầng nhánh vì thế nhận khoá tăng dần qua `balance_nonroot()`, giống index không có cờ bulk ở mục 7.2. Chương trình dưới đây nạp lại bảng đó bằng cả hai CLI, rồi lọc các dòng TRACE của tầng nhánh.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The interior pages of a rowid table loaded in ascending rowid order:
# 1M rows (i, i) loaded once with sqlite3 and once with the TRACE build.
# Leaves split by balance_quick() (no BALANCE line), so every
# balance_nonroot call in the trace works on level-2 interior pages.
# The script prints the key sizes of interior page 463, the root copies,
# the calls that add a page, the calls by (old, new), the cell arithmetic
# of the last call and the rows held by the leaves allocated after it.
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Run with PATH set to the SQLite build and the TRACE build:
#   bash interior_splits.sh
set -e
export LC_ALL=C
load="CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
INSERT INTO t SELECT value, value FROM generate_series(1, 1000000);"
sqlite3 t.db "$load"
sqlite3-trace t_trace.db "$load" > trace.log
cmp -s t.db t_trace.db && echo "t.db and t_trace.db identical: yes"

echo "== key varint sizes in the cells of page 463"
python3 - <<'PY'
page = open('t.db', 'rb').read()[462 * 4096:463 * 4096]
ncell = int.from_bytes(page[3:5], 'big')
sizes = {}
for i in range(ncell):
    off = int.from_bytes(page[12 + 2 * i:14 + 2 * i], 'big')
    n = 1
    while page[off + 4 + n - 1] & 0x80:
        n += 1
    sizes[n] = sizes.get(n, 0) + 1
used = sum((4 + n + 2) * c for n, c in sizes.items())
for n in sorted(sizes):
    print(f"{sizes[n]} cells with a {n}-byte key ({4 + n + 2} bytes each)")
print(f"bytes used {used} of {4096 - 12}")
PY

echo "== trace: root copies and balance_nonroot calls that add a page"
echo "   (old page:cells -> new page:cells/bytes)"
awk '
  /^INSERT:/ { split($3, a, "="); key = a[2] }
  /copy root/ { print "row " key ": " substr($0, 10) }
  /^BALANCE: old:/ {
    o = ""
    for (i = 3; i <= NF; i++) if ($i !~ /^0\(/) o = o " " $i
    gsub(/\(nc=/, ":", o); gsub(/\)/, "", o)
  }
  /^BALANCE: new:/ {
    n = ""
    for (i = 3; i <= NF; i += 2)
      if ($i != "0(0") {
        split($i, p, "("); c = $(i + 1); gsub(/[^0-9]/, "", c)
        n = n " " p[1] ":" c "/" p[2]
      }
  }
  /^ALLOCATE:/ { after++ }
  /^BALANCE: finished:/ {
    calls++; after = 0
    last = "row " key ":" o " ->" n " (" substr($5, 7) " cells)"
    if ($3 != "old=" substr($4, 5)) { splits++; print last }
  }
  END {
    print "last call: " last
    print "balance_nonroot calls " calls ", calls that added a page " splits
    print "pages allocated after the last call: " after
  }' trace.log

echo "== all balance_nonroot calls by (old, new)"
grep '^BALANCE: finished' trace.log | awk '{print $3, $4}' | sort | uniq -c |
  awk '{ split($2, a, "="); split($3, b, "=")
    printf "%s %s: %d\n", $2, $3, $1
    if (b[2] > a[2]) { add += $1; addsum = addsum s1 $1; s1 = " + " }
    else { keep += $1; keepsum = keepsum s2 $1; s2 = " + " } }
  END { printf "add a page: %s = %d, keep the count: %s = %d, total %d\n",
          addsum, add, keepsum, keep, add + keep }'
grep '^BALANCE: old:' trace.log |
  awk '{ for (i = 3; i <= NF; i++) { split($i, p, "("); if (p[1]) print p[1] } }' |
  sort -un > old_pages.txt
sqlite3 t.db "SELECT printf('old pages of all calls: %d distinct, %d of them '
    || 'interior pages in dbstat', count(*), sum(pagetype = 'internal'))
  FROM dbstat WHERE name = 't' AND pageno IN ($(paste -sd, old_pages.txt));"

echo "== cell arithmetic of the last call (k pages have k - 1 dividers)"
grep '^BALANCE: \(old\|new\)' trace.log | tail -2 |
  sed 's/ 0(0 nc=0)//g; s/ 0(nc=0)//g' | tr '()=' '   ' |
  awk '/old:/ { for (i = 3; i <= NF; i++) if ($(i - 1) == "nc") {
                  o += $i; ko++; os = os s $i; s = " + " } }
       /new:/ { s = ""; for (i = 3; i <= NF; i++) if ($(i - 1) == "nc") {
                  n += $i; kn++; ns = ns s $i; s = " + " } }
       END { printf "old: %s + 1 overflow + %d dividers pulled down: cells=%d\n",
               os, ko - 1, o + 1 + ko - 1
             printf "new: %s + %d dividers pushed up: cells=%d\n",
               ns, kn - 1, n + kn - 1 }'

echo "== leaves allocated after the last call"
row=$(awk '/^INSERT:/ { split($3, a, "="); k = a[2] }
  /^BALANCE: finished/ { r = k } END { print r }' trace.log)
after=$(awk '/^BALANCE: finished/ { a = 0 } /^ALLOCATE:/ { a++ }
  END { print a }' trace.log)
read -r page nc <<< "$(grep '^BALANCE: new' trace.log | tail -1 |
  sed 's/ 0(0 nc=0)//g' |
  awk '{ split($(NF - 1), p, "("); gsub(/[^0-9]/, "", $NF); print p[1], $NF }')"
cap=$(( (4096 - 8) / (1 + 3 + 6 + 2) ))
sqlite3 t.db "CREATE TEMP VIEW l AS
    SELECT pageno, ncell, sum(ncell) OVER (ORDER BY path) AS hi
    FROM dbstat WHERE name = 't' AND pagetype = 'leaf';
  CREATE TEMP VIEW o AS SELECT * FROM l WHERE hi - ncell + 1 = $row;
  SELECT printf('leaf opened at row $row: page %d, rows %d-%d (%d)',
                pageno, hi - ncell + 1, hi, ncell) FROM o;
  SELECT printf('rows after it: 1000000 - %d = %d = %d * $cap + %d'
                || ' -> %d + 1 = %d leaves',
                hi, 1000000 - hi, (1000000 - hi) / $cap, (1000000 - hi) % $cap,
                (1000000 - hi) / $cap, (1000000 - hi) / $cap + 1) FROM o;
  SELECT printf('leaves after it in dbstat: %d (%d of $cap rows, %d of %d), '
                || 'pages %d-%d', count(*), sum(l.ncell = $cap),
                sum(l.ncell <> $cap), min(l.ncell), min(l.pageno),
                max(l.pageno))
  FROM l, o WHERE l.hi > o.hi;
  SELECT printf('page $page: $nc cells after the last call + $after dividers '
                || '(one per quick balance) = %d, dbstat cells %d',
                $nc + $after, ncell)
  FROM dbstat WHERE name = 't' AND pageno = $page;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash interior_splits.sh
# -> t.db and t_trace.db identical: yes
# -> == key varint sizes in the cells of page 463
# -> 40 cells with a 2-byte key (8 bytes each)
# -> 362 cells with a 3-byte key (9 bytes each)
# -> bytes used 3578 of 4084
# -> == trace: root copies and balance_nonroot calls that add a page
# ->    (old page:cells -> new page:cells/bytes)
# -> row 435: copy root 2 into 3
# -> row 160183: copy root 2 into 463
# -> row 160183: 463:458 -> 463:232/2048 464:226/2034 (459 cells)
# -> row 314543: 463:458 464:453 -> 463:345/3065 464:340/3060 919:226/2034 (913 cells)
# -> row 468903: 463:458 464:453 919:453 -> 463:402/3578 464:396/3564 919:340/3060 1374:226/2034 (1367 cells)
# -> row 604223: 464:453 919:453 1374:453 -> 464:397/3573 919:396/3564 1374:340/3060 1773:226/2034 (1362 cells)
# -> row 739543: 919:453 1374:453 1773:453 -> 919:397/3573 1374:396/3564 1773:340/3060 2172:226/2034 (1362 cells)
# -> row 874863: 1374:453 1773:453 2172:453 -> 1374:397/3573 1773:396/3564 2172:340/3060 2571:226/2034 (1362 cells)
# -> last call: row 996243: 1773:433 2172:432 2571:453 -> 1773:443/3987 2172:443/3987 2571:433/3897 (1321 cells)
# -> balance_nonroot calls 44, calls that added a page 6
# -> pages allocated after the last call: 11
# -> == all balance_nonroot calls by (old, new)
# -> old=1 new=2: 1
# -> old=2 new=2: 7
# -> old=2 new=3: 1
# -> old=3 new=3: 31
# -> old=3 new=4: 4
# -> add a page: 1 + 1 + 4 = 6, keep the count: 7 + 31 = 38, total 44
# -> old pages of all calls: 7 distinct, 7 of them interior pages in dbstat
# -> == cell arithmetic of the last call (k pages have k - 1 dividers)
# -> old: 433 + 432 + 453 + 1 overflow + 2 dividers pulled down: cells=1321
# -> new: 443 + 443 + 433 + 2 dividers pushed up: cells=1321
# -> == leaves allocated after the last call
# -> leaf opened at row 996243: page 2928, rows 996243-996582 (340)
# -> rows after it: 1000000 - 996582 = 3418 = 10 * 340 + 18 -> 10 + 1 = 11 leaves
# -> leaves after it in dbstat: 11 (10 of 340 rows, 1 of 18), pages 2929-2939
# -> page 2571: 433 cells after the last call + 11 dividers (one per quick balance) = 444, dbstat cells 444
```

</details>

Hai CLI cho ra file giống hệt nhau, nên TRACE không đổi cách SQLite xếp page. Row 435 làm page gốc tràn lần đầu, và cây lên 2 tầng như ở mục 6.1. Ở row 160183, page gốc đã là page nhánh với 458 khoá chia, và khoá chia mới làm nó tràn. Cây lên 3 tầng như ở mục 6.2. Từ đó, mỗi lần page nhánh phải nhất tràn, `balance_nonroot()` chia lại tối đa ba page nhánh cuối theo quy tắc cho page nhánh ở mục 6.4:

- Ba lần thêm page đầu tiên lấy một, hai rồi ba page, vì tầng 2 lúc đó mới có một, hai rồi ba page. Page 463 chứa tới 458 cell, và sau lần thứ ba còn 402 cell thay vì 397, vì 40 trong 402 khoá chia của nó chỉ dài 2 byte.
- Từ lần thứ tư, ba page nhánh cuối đều có 453 cell. 453 · 3 cell cũ, 1 cell tràn và 2 khoá chia lấy xuống là 1362 cell. `balance_nonroot()` chia chúng thành bốn page 397, 396, 340 và 226 cell, cộng 3 khoá chia đẩy lên.
- Page trái nhất trong bốn page mới, 397 cell, không còn nằm trong ba page cuối. Các lần tràn sau chỉ chia lại ba page cuối, nên page này giữ nguyên 397 cell. Đó là page 464, 919 và 1374 ở mục 3.4.

44 lần gọi gồm 6 lần thêm page và 38 lần không thêm: 7 lần `old=2 new=2` và 31 lần `old=3 new=3`. Ở 38 lần đó, page nhánh phải nhất tràn nhưng các page anh em vẫn đủ chỗ cho mọi cell, nên `balance_nonroot()` chỉ chia lại cell. Lần gọi cuối là một ví dụ: 433 + 432 + 453 cell cũ, 1 cell tràn và 2 khoá chia là 1321 cell, chia thành 443, 443 và 433 cell cộng 2 khoá chia. Page lá mở ở row 996243 chứa row 996243 tới 996582. 3418 row còn lại cần 10 page lá 340 row và 1 page 18 row, tức 11 page cấp sau lần gọi cuối. Mỗi page lá mới thêm một khoá chia vào page 2571, nên page này lên 433 + 11 = 444 cell, đúng số ở mục 3.4.

### 7.5. Thứ tự tạo index và nạp dữ liệu

Tạo index trước hay sau khi nạp còn quyết định thời gian nạp. Lab đo thời gian ở dưới ghim mọi process vào CPU 2. Chương trình ngay dưới đây in loại core của CPU 2, của CPU 1, và của một E-core để so sánh:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The CPU the timing lab pins to (taskset -c 2): its core, its maximum
# clock next to an E-core, and the CPUs of each core type on this hybrid
# Intel CPU (cpu_core = P-cores, cpu_atom = E-cores in sysfs).
# Run with:
#   bash cpu_info.sh
export LC_ALL=C
lscpu -e=CPU,CORE,MAXMHZ | awk 'NR == 1 || $1 == 1 || $1 == 2 || $1 == 12'
echo "P-core CPUs: $(cat /sys/devices/cpu_core/cpus)"
echo "E-core CPUs: $(cat /sys/devices/cpu_atom/cpus)"
echo "CPU 2 shares its core with CPUs: $(cat /sys/devices/system/cpu/cpu2/topology/thread_siblings_list)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash cpu_info.sh
# -> CPU CORE    MAXMHZ
# ->   1    1 5000.0000
# ->   2    1 5000.0000
# ->  12    6 3800.0000
# -> P-core CPUs: 0-11
# -> E-core CPUs: 12-21
# -> CPU 2 shares its core with CPUs: 1-2
```

</details>

CPU 1 và CPU 2 là hai luồng của cùng core 1, MAXMHZ 5000, còn E-core CPU 12 chỉ có 3800, nên CPU 2 là một luồng của P-core. Máy đo có tải nền từ các process khác trên các CPU còn lại, kể cả CPU 1, nên CPU 2 có thể chia core với tải đó.

Chương trình dưới đây nạp 1 triệu khoá 32 byte giả ngẫu nhiên theo hai cách: tạo index trước rồi nạp, hay nạp rồi mới `CREATE INDEX`. Mỗi cách chạy 7 lần, xen kẽ nhau, mỗi lần trong một file mới. Chương trình in thời gian thực (wall), thời gian CPU, và hiệu của hai thời gian đó là thời gian chờ.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Index before the load vs CREATE INDEX after the load. One million rows
# (i, sha3(i,256)) into k(id INTEGER PRIMARY KEY, h BLOB) with index k_h on h.
# Each run uses a fresh database file and one sqlite3 process pinned to CPU 2
# (a P-core thread); the "after" run times the load and CREATE INDEX together.
# Run with PATH set to the SQLite build:
#   bash load_timing.sh
set -e
export LC_ALL=C
n=1000000
runs=7

make_table="CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);"
make_index="CREATE INDEX k_h ON k(h);"
load="WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<$n)
INSERT INTO k SELECT i, sha3(i,256) FROM s;"
sql_before="$make_table $make_index $load"
sql_after="$make_table $load $make_index"

echo "== defaults of a new database file"
for p in page_size journal_mode synchronous cache_size auto_vacuum; do
  echo "$p $(sqlite3 probe.db "PRAGMA $p")"
done
rm -f probe.db

# Layout of the final file: size, page count, k_h leaf and interior pages,
# leaf fill = 100 * sum(pgsize - unused) / sum(pgsize) over k_h leaves,
# and a hash of the index content in index order.
shape_of() {
  local db=$1
  local size
  size=$(stat -c %s "$db")
  echo "size=$size ($(awk -v s="$size" 'BEGIN { printf "%.1f MiB", s / 1048576 }')) $(sqlite3 "$db" "
SELECT 'pages=' || (SELECT page_count FROM pragma_page_count)
  || ' leaf=' || sum(pagetype = 'leaf')
  || ' interior=' || sum(pagetype = 'internal')
  || ' fill=' || printf('%.1f%%', 100.0 * sum(CASE WHEN pagetype = 'leaf'
       THEN pgsize - unused END) / sum(CASE WHEN pagetype = 'leaf' THEN pgsize END))
  || ' content=' || substr(hex(sha3_query('SELECT h, id FROM k ORDER BY h')), 1, 16)
FROM dbstat WHERE name = 'k_h';")"
}

one_run() {
  local variant=$1 r=$2 sql db wall usr sys
  if [ "$variant" = before ]; then sql=$sql_before; else sql=$sql_after; fi
  db=${variant}_$r.db
  local TIMEFORMAT='%R %U %S'
  { time taskset -c 2 sqlite3 "$db" "$sql"; } 2> time_one.txt
  read -r wall usr sys < time_one.txt
  awk -v v="$variant" -v r="$r" -v w="$wall" -v u="$usr" -v s="$sys" \
    'BEGIN { printf "%s %d %.3f %.3f %.3f\n", v, r, w, u + s, w - u - s }' >> times.txt
  shape_of "$db" >> "shape_$variant.txt"
  rm -f "$db"
}

# wall = elapsed time, cpu = user + system time of the process, wait = wall - cpu
echo "== time per run (s), variants alternate"
for r in $(seq 1 $runs); do
  one_run before "$r"
  one_run after "$r"
done
printf '%3s  %13s %6s %6s %12s %5s %5s\n' run "before wall" cpu wait "after wall" cpu wait
paste -d' ' <(awk '$1 == "before" { print $2, $3, $4, $5 }' times.txt) \
            <(awk '$1 == "after" { print $3, $4, $5 }' times.txt) |
  awk '{ printf "%3d  %13.3f %6.3f %6.3f %12.3f %5.3f %5.3f\n", $1, $2, $3, $4, $5, $6, $7 }'

echo "== median and min-max per variant"
for v in before after; do
  for col in 3:wall 4:cpu; do
    awk -v v="$v" -v c="${col%%:*}" '$1 == v { print $c }' times.txt | sort -n |
      awk -v v="$v" -v name="${col#*:}" '{ t[NR] = $1 } END {
        m = (NR % 2) ? t[(NR + 1) / 2] : (t[NR / 2] + t[NR / 2 + 1]) / 2
        printf "%-6s %-4s runs=%d median=%.3f min=%.3f max=%.3f\n", v, name, NR, m, t[1], t[NR] }'
  done
done | tee medians.txt
awk '{ split($4, a, "="); m[$1 " " $2] = a[2] } END {
  printf "ratio of medians before/after: wall %.2f cpu %.2f\n",
    m["before wall"] / m["after wall"], m["before cpu"] / m["after cpu"] }' medians.txt

echo "== final file and index k_h (identical across runs?)"
for v in before after; do
  distinct=$(sort -u "shape_$v.txt" | wc -l)
  echo "$v distinct_layouts=$distinct $(head -1 "shape_$v.txt")"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash load_timing.sh
# -> == defaults of a new database file
# -> page_size 4096
# -> journal_mode delete
# -> synchronous 2
# -> cache_size -2000
# -> auto_vacuum 0
# -> == time per run (s), variants alternate
# -> run    before wall    cpu   wait   after wall   cpu  wait
# ->   1          8.907  8.712  0.195        1.752 1.636 0.116
# ->   2          9.250  8.827  0.423        1.797 1.645 0.152
# ->   3          8.632  8.481  0.151        1.705 1.607 0.098
# ->   4          8.947  8.608  0.339        1.760 1.623 0.137
# ->   5          9.223  8.678  0.545        1.797 1.635 0.162
# ->   6          8.695  8.438  0.257        1.716 1.595 0.121
# ->   7          9.229  8.764  0.465        2.061 1.595 0.466
# -> == median and min-max per variant
# -> before wall runs=7 median=8.947 min=8.632 max=9.250
# -> before cpu  runs=7 median=8.678 min=8.438 max=8.827
# -> after  wall runs=7 median=1.760 min=1.705 max=2.061
# -> after  cpu  runs=7 median=1.623 min=1.595 max=1.645
# -> ratio of medians before/after: wall 5.08 cpu 5.35
# -> == final file and index k_h (identical across runs?)
# -> before distinct_layouts=1 size=87531520 (83.5 MiB) pages=21370 leaf=11110 interior=136 fill=89.2% content=6C314E396D3F380B
# -> after distinct_layouts=1 size=82894848 (79.1 MiB) pages=20238 leaf=10001 interior=113 fill=99.2% content=6C314E396D3F380B
```

</details>

Tạo index trước tốn trung vị 8.9 giây, khoảng 8.6 tới 9.3 giây. Tạo index sau tốn trung vị 1.76 giây, khoảng 1.71 tới 2.06 giây. Trung vị chênh khoảng 5.1 lần theo thời gian thực và 5.3 lần theo thời gian CPU. Thời gian chờ dưới 0.6 giây ở mọi lần chạy, nên phần chênh nằm ở việc process tự làm, không nằm ở chờ `fsync`. Hai cách cho cùng nội dung index, nhưng cách tạo trước cần 11110 page lá đầy 89.2%, cách tạo sau chỉ cần 10001 page lá đầy 99.2%.

Chương trình dưới đây chạy mỗi cách thêm một lần dưới `strace`, ngoài vòng đo giờ, và đếm số page đọc ghi trên từng file:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Where the time goes: one untimed run per variant under strace, counting the
# pwrite64/pread64 calls on the database file, the rollback journal and the
# temp files (the sorter), and the fsync/fdatasync calls.
# Same data as load_timing.sh: one million rows (i, sha3(i,256)), index k_h on h.
# Defaults: page_size 4096, journal_mode delete, synchronous full, cache_size -2000.
# Run with PATH set to the SQLite build:
#   bash write_counts.sh
set -e
export LC_ALL=C
n=1000000

make_table="CREATE TABLE k(id INTEGER PRIMARY KEY, h BLOB);"
make_index="CREATE INDEX k_h ON k(h);"
load="WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM s WHERE i<$n)
INSERT INTO k SELECT i, sha3(i,256) FROM s;"

# Page cache limit: cache_size -N means N KiB, and each cached page costs its
# 4096 bytes plus a header, so the limit is below N*1024/4096 pages
# (page_cache.md section 3.1). PRAGMA cache_spill without an argument reports
# that limit in pages while spill is on, which is the default.
cache_kib=$(sqlite3 probe.db "PRAGMA cache_size" | tr -d -)
cache_pages=$(sqlite3 probe.db "PRAGMA cache_spill")
rm -f probe.db
echo "cache_size -$cache_kib: $cache_kib KiB -> cache limit $cache_pages pages of 4096 bytes"

count_run() {
  local variant=$1 sql=$2 db=$1.db
  strace -f -y -s 0 -o "trace_$variant.txt" \
    -e trace=pwrite64,pread64,write,read,fsync,fdatasync \
    taskset -c 2 sqlite3 "$db" "$sql"
  local pages tree_pages index_pages
  pages=$(sqlite3 "$db" "PRAGMA page_count")
  tree_pages=$(sqlite3 "$db" "SELECT group_concat(name || '=' || n, ' ') FROM
    (SELECT name, count(*) AS n FROM dbstat GROUP BY name ORDER BY name)")
  index_pages=$(sqlite3 "$db" "SELECT count(*) FROM dbstat WHERE name = 'k_h'")
  # strace -y prints each fd as 3</path/to/file>; classify by the file name:
  # the database, its journal, temp files (etilqs_*, the sorter) and the directory.
  awk -v v="$variant" -v pages="$pages" -v trees="$tree_pages" \
      -v ip="$index_pages" -v cp="$cache_pages" \
      -v rows="$n" -v db="$db" -v dir="$PWD" '
    /^[0-9]+ +(pwrite64|pread64|write|read|fsync|fdatasync)\(/ {
      call = $2; sub(/\(.*/, "", call)
      file = $0; sub(/^[^<]*</, "", file); sub(/>.*/, "", file)
      if (file == dir "/" db) f = "db"
      else if (file == dir "/" db "-journal") f = "journal"
      else if (file ~ /\/etilqs_/) f = "temp"
      else if (file == dir) f = "dir"
      else next
      res = $NF
      if (call == "fsync" || call == "fdatasync") { sync[f]++; next }
      if (res !~ /^[0-9]+$/) next
      if (res != 4096) short[f]++
      if (call ~ /write/) { nw[f]++; bw[f] += res; if (res == 4096) pw[f]++ }
      else { nr[f]++; br[f] += res; if (res == 4096) pr[f]++ }
    }
    END {
      printf "== %s: final file %d pages (%s)\n", v, pages, trees
      split("db journal temp", fs, " ")
      for (i = 1; i <= 3; i++) {
        f = fs[i]
        printf "%-7s writes=%7d (%6.1f MiB) reads=%7d (%6.1f MiB) not_4096=%d syncs=%d\n",
          f, nw[f], bw[f] / 1048576, nr[f], br[f] / 1048576, short[f] + 0, sync[f]
      }
      printf "dir     syncs=%d\n", sync["dir"]
      printf "db 4096-byte writes = %d = %.2f x final pages = %.2f per row\n",
        pw["db"], pw["db"] / pages, pw["db"] / rows
      printf "db 4096-byte reads  = %d = %.2f per row\n", pr["db"], pr["db"] / rows
      printf "k_h pages / cache pages = %d / %d = %.1f\n", ip, cp, ip / cp
    }' "trace_$variant.txt"
  rm -f "trace_$variant.txt" "$db"
}

count_run before "$make_table $make_index $load"
count_run after "$make_table $load $make_index"
```

</details>

<details>
<summary>Output</summary>

```bash
bash write_counts.sh
# -> cache_size -2000: 2000 KiB -> cache limit 483 pages of 4096 bytes
# -> == before: final file 21370 pages (k=10123 k_h=11246 sqlite_schema=1)
# -> db      writes=1043884 (4077.7 MiB) reads=1125981 (4398.3 MiB) not_4096=4 syncs=3
# -> journal writes=     20 (   0.0 MiB) reads=      4 (   0.0 MiB) not_4096=20 syncs=8
# -> temp    writes=      0 (   0.0 MiB) reads=      0 (   0.0 MiB) not_4096=0 syncs=0
# -> dir     syncs=3
# -> db 4096-byte writes = 1043884 = 48.85 x final pages = 1.04 per row
# -> db 4096-byte reads  = 1125977 = 1.13 per row
# -> k_h pages / cache pages = 11246 / 483 = 23.3
# -> == after: final file 20238 pages (k=10123 k_h=10114 sqlite_schema=1)
# -> db      writes=  20241 (  79.1 MiB) reads=  10126 (  39.5 MiB) not_4096=4 syncs=3
# -> journal writes=     19 (   0.0 MiB) reads=      5 (   0.0 MiB) not_4096=21 syncs=10
# -> temp    writes=  19056 (  74.3 MiB) reads=  19056 (  74.3 MiB) not_4096=186 syncs=0
# -> dir     syncs=3
# -> db 4096-byte writes = 20241 = 1.00 x final pages = 0.02 per row
# -> db 4096-byte reads  = 10122 = 0.01 per row
# -> k_h pages / cache pages = 10114 / 483 = 20.9
```

</details>

Tạo index trước, process ghi 1043884 page xuống file database, khoảng 1.04 page cho mỗi row, và đọc lại 1.13 page cho mỗi row. Index `k_h` có 11246 page, gấp 23.3 lần giới hạn của page cache mặc định. Giới hạn đó là 483 page, ít hơn 2000 KiB chia cho page 4 KiB, vì mỗi page trong cache còn kèm 136 byte trạng thái mà B-tree gắn vào page ([page_cache.md](../page_cache/page_cache.md) mục 3.1). Mỗi khoá rơi vào một page lá ngẫu nhiên của index, nên phần lớn lần chèn gặp page đã bị đẩy khỏi cache, và cache phải ghi một page bẩn ra file để lấy chỗ. Cơ chế spill này và lần đo với cache đủ lớn nằm ở [page_cache.md](../page_cache/page_cache.md) mục 6. Tạo index sau, mỗi page của file chỉ được ghi một lần, cộng 74.3 MiB của bộ sắp xếp ghi ra file tạm rồi đọc lại một lần.

## 8. Xoá và gộp page

Xoá một row đi ngược con đường của chèn ([`btree.c` dòng 9841-10120](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9841-L10120)):

1. Cursor tìm tới cell cần xoá như mục 5.1, rồi `dropCell()` bỏ cell khỏi page ([dòng 9948](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9948)). Chỗ cũ của cell thành freeblock hay fragment ([storage.md](../storage/storage.md) mục 9).
2. Chỉ ở index B-tree, cell cần xoá có thể nằm ở page nhánh. Khi đó cell lớn nhất của cây con bên trái nó được chuyển lên thay chỗ ([dòng 9916-9983](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9916-L9983)). Cell đó là cell cuối của một page lá.
3. `balance()` chỉ chạy khi page còn chưa tới một phần ba đầy, theo đúng công thức ở mục 6.2 ([dòng 10002-10008](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10002-L10008)). Nếu cell bị xoá nằm ở page nhánh, `balance()` còn chạy lần nữa cho chính page nhánh đó, sau page lá. Lý do là cell thay chỗ có thể dài hơn cell bị xoá và làm page nhánh tràn ([dòng 10009-10017](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10009-L10017)).

`DELETE` không có `WHERE` không đi đường này. Nó xoá cả cây bằng một lệnh `Clear` ([`delete.c` dòng 471-483](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/delete.c#L471-L483)), nên mọi lab dưới đây xoá có `WHERE`.

### 8.1. Ngưỡng một phần ba

Theo công thức ở mục 6.2, page 4096 byte được cân bằng khi $3 \cdot \texttt{nFree} > 8192$, tức chỗ trống từ 2731 byte trở lên. Chương trình dưới đây dựng bảng 200 row, mỗi row mang text 100 byte, nên mỗi page lá chứa 37 row. Nó chọn page lá thứ ba, gọi là P, và xoá từng row của P bằng một lệnh `DELETE` riêng qua `sqlite3-trace`. Sau mỗi lần xoá, nó in chỗ trống của P, so ba lần chỗ trống với 8192, và đếm các dòng `BALANCE:`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Delete the rows of one middle leaf one statement at a time and find the
# first delete that makes btree.c call balance(): 3*free > 2*4096.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash one_third.sh
sqlite3 t.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<200)
INSERT INTO t SELECT i, printf('%0100d', i) FROM n;"
sqlite3 t.db "SELECT 'page_size=' || page_size FROM pragma_page_size;"
sqlite3 t.db "SELECT 'leaves: ' || group_concat(pageno || '(' || ncell || ')', ' ')
  FROM dbstat WHERE name = 't' AND pagetype = 'leaf';"
# P is the third leaf; ids are 1..200 in key order, so P holds the ids
# after the cells of the leaves to its left.
read p first n unused <<< "$(sqlite3 -separator ' ' t.db "
  SELECT pageno, 1 + (SELECT sum(ncell) FROM dbstat d2 WHERE d2.name = 't'
    AND d2.pagetype = 'leaf' AND d2.path < d1.path), ncell, unused
  FROM dbstat d1 WHERE name = 't' AND path = '/002/';")"
cell=$(( (4096 - 8 - unused) / n ))
echo "P=page $p ids $first..$((first + n - 1)) rows=$n free=$unused"
echo "cell size with pointer = (4096 - 8 - $unused) / $n = $cell"
echo "k id rows_left free_after_drop 3*free >8192 dbstat_unused_after balance"
quiet=0
diff=0
for k in $(seq 1 25); do
  id=$((first + k - 1))
  drop=$((unused + cell))
  trace=$(sqlite3-trace t.db "DELETE FROM t WHERE id = $id;")
  bal=$(grep -c '^BALANCE' <<< "$trace")
  if [ $((3 * drop)) -gt 8192 ]; then over=yes; else over=no; fi
  after=$(sqlite3 t.db "SELECT unused FROM dbstat WHERE name = 't' AND pageno = $p;")
  if [ "$k" -le 19 ]; then
    quiet=$((quiet + bal))
    [ "$after" -ne "$drop" ] && diff=$((diff + 1))
  else
    echo "$k $id $((n - k)) $drop $((3 * drop)) $over $after $bal"
  fi
  [ "$k" -eq 19 ] && echo "deletes 1..19: BALANCE lines = $quiet, free_after_drop != dbstat: $diff"
  unused=$after
done
echo "trace of delete 25:"
echo "$trace"
echo "threshold: smallest free with 3*free > 8192 = $(( 8192 / 3 + 1 ))"
```

</details>

<details>
<summary>Output</summary>

```bash
bash one_third.sh
# -> page_size=4096
# -> leaves: 3(37) 4(37) 5(37) 6(37) 7(37) 8(15)
# -> P=page 5 ids 75..111 rows=37 free=92
# -> cell size with pointer = (4096 - 8 - 92) / 37 = 108
# -> k id rows_left free_after_drop 3*free >8192 dbstat_unused_after balance
# -> deletes 1..19: BALANCE lines = 0, free_after_drop != dbstat: 0
# -> 20 94 17 2252 6756 no 2252 0
# -> 21 95 16 2360 7080 no 2360 0
# -> 22 96 15 2468 7404 no 2468 0
# -> 23 97 14 2576 7728 no 2576 0
# -> 24 98 13 2684 8052 no 2684 0
# -> 25 99 12 2792 8376 yes 740 3
# -> trace of delete 25:
# -> BALANCE: old: 4(nc=37) 5(nc=12) 6(nc=37)
# -> BALANCE: new: 4(3348 nc=31) 5(3348 nc=31) 6(2613 nc=24) 0(0 nc=0) 0(0 nc=0)
# -> BALANCE: finished: old=3 new=3 cells=86
# -> threshold: smallest free with 3*free > 8192 = 2731
```

</details>

Mỗi cell của P dài 108 byte kể cả con trỏ, và P bắt đầu với 92 byte trống. Sau lần xoá thứ 24, P còn 2684 byte trống, và $3 \cdot 2684 = 8052$ chưa vượt 8192, nên không có cân bằng. Lần xoá thứ 25 đưa chỗ trống lên 2792 byte, $3 \cdot 2792 = 8376$, và `balance()` chạy ngay. `dbstat` tính `unused` theo cùng công thức với `nFree`: khoảng trống giữa mảng con trỏ và vùng nội dung, cộng byte phân mảnh, cộng các freeblock ([`dbstat.c` dòng 421-432](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/dbstat.c#L421-L432)). Cột `dbstat_unused` khớp chỗ trống mà lab tính ở 24 lần xoá đầu, và ngưỡng rơi đúng vào lần xoá thứ 25. Lần cân bằng này chỉ chia lại cell: 86 cell của page 4, 5 và 6 vẫn cần ba page, nên kết quả là 31, 31 và 24 cell.

### 8.2. Gộp page

Hình dưới vẽ hai cách cây co lại: ba page lá gộp thành hai (mục này), và page gốc nhận nội dung của page con duy nhất (mục 8.3):

<p align="center">
  <img src="images/merge.svg" alt="Bên trái: page lá 4, 5, 6 với 31, 12 và 24 cell gộp thành page 4 với 34 cell và page 5 với 33 cell, page 6 vào freelist. Bên phải: page gốc 2 với hai page lá 3 và 4 chứa 12 và 23 cell; 35 cell vừa một page nên page gốc nhận nội dung đó và thành page lá, page 3 và page 4 vào freelist, cây từ 2 tầng còn 1 tầng">
</p>

Chương trình dưới đây làm lại lần xoá thứ 25 ở mục 8.1, rồi xoá tiếp các row của P cho tới khi một lần cân bằng kết thúc với ít page hơn.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Keep deleting the ids of one middle leaf until a delete-triggered balance
# ends with fewer pages: three siblings become two and one page is freed.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash merge.sh
sqlite3 t.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<200)
INSERT INTO t SELECT i, printf('%0100d', i) FROM n;"
sqlite3 t.db "SELECT 'page_size=' || page_size || ' auto_vacuum=' || auto_vacuum
  FROM pragma_page_size, pragma_auto_vacuum;"
state() {
  sqlite3 t.db "SELECT 'leaves: ' || group_concat(pageno || '(' || ncell || ')', ' ')
    || ' | freelist=' || (SELECT freelist_count FROM pragma_freelist_count)
    || ' size=' || (SELECT page_count * page_size FROM pragma_page_count, pragma_page_size)
    FROM dbstat WHERE name = 't' AND pagetype = 'leaf';"
}
state
# Ids 75..111 sit on leaf page 5; delete them and keep going to the right.
for id in $(seq 75 118); do
  trace=$(sqlite3-trace t.db "DELETE FROM t WHERE id = $id;")
  if [ -n "$trace" ]; then
    echo "delete id=$id:"
    sed 's/^/  /' <<< "$trace"
    state
    pages=$(grep '^BALANCE: new' <<< "$trace" | grep -o ' [1-9][0-9]*(' | tr -d ' (' | paste -sd,)
    sqlite3 t.db "SELECT '  used bytes on new pages ' || group_concat(4088 - unused, '+')
      || ' = ' || sum(4088 - unused) || CASE WHEN sum(4088 - unused) <= 2 * 4088
      THEN ' <= ' ELSE ' > ' END || '2 * 4088 = ' || (2 * 4088)
      FROM dbstat WHERE name = 't' AND pageno IN ($pages);"
  fi
done
# Left packing and right shift of the merge, recomputed from the real cell
# sizes of the two new leaves (btree.c 8560-8645, leafData=1, bBulk=0).
sqlite3 t.db "SELECT hex(data) FROM sqlite_dbpage WHERE pgno IN (4, 5) ORDER BY pgno;" > leaves.hex
python3 - leaves.hex <<'PY'
import sys
def varint(b, i):
    v = 0
    for j in range(9):
        c = b[i + j]
        if j == 8:
            return (v << 8) | c, 9
        v = (v << 7) | (c & 0x7f)
        if c < 0x80:
            return v, j + 1
sizes = []
for line in open(sys.argv[1]):
    b = bytes.fromhex(line.strip())
    n = int.from_bytes(b[3:5], 'big')
    ptrs = [int.from_bytes(b[8 + 2 * i:10 + 2 * i], 'big') for i in range(n)]
    for off in ptrs:
        plen, a = varint(b, off)
        _, r = varint(b, off + a)
        sizes.append(a + r + plen)
space = 4088
cnt = 0
used = 0
while cnt < len(sizes) and used + sizes[cnt] + 2 <= space:
    used += sizes[cnt] + 2
    cnt += 1
left_n, left_b = cnt, used
right_n, right_b = len(sizes) - cnt, sum(s + 2 for s in sizes[cnt:])
print(f"cells={len(sizes)}: {sizes.count(106)} x 106 bytes, {sizes.count(107)} x 107 bytes, "
      f"each +2 for its pointer")
print(f"left packing: page A {left_n} cells {left_b} bytes, page B {right_n} cells {right_b} bytes")
r = left_n - 1
while r >= 0:
    sz = sizes[r]
    if right_b + sz + 2 > left_b - sz:
        break
    right_b += sz + 2
    left_b -= sz + 2
    left_n -= 1
    right_n += 1
    r -= 1
print(f"right shift: page A {left_n} cells {left_b} bytes, page B {right_n} cells {right_b} bytes")
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash merge.sh
# -> page_size=4096 auto_vacuum=0
# -> leaves: 3(37) 4(37) 5(37) 6(37) 7(37) 8(15) | freelist=0 size=32768
# -> delete id=99:
# ->   BALANCE: old: 4(nc=37) 5(nc=12) 6(nc=37)
# ->   BALANCE: new: 4(3348 nc=31) 5(3348 nc=31) 6(2613 nc=24) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=3 new=3 cells=86
# -> leaves: 3(37) 4(31) 5(31) 6(24) 7(37) 8(15) | freelist=0 size=32768
# ->   used bytes on new pages 3348+3348+2613 = 9309 > 2 * 4088 = 8176
# -> delete id=118:
# ->   BALANCE: old: 4(nc=31) 5(nc=12) 6(nc=24)
# ->   BALANCE: new: 4(3672 nc=34) 5(3585 nc=33) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0)
# ->   BALANCE: finished: old=3 new=2 cells=67
# ->   FREE-PAGE: 6 new trunk page replacing 0
# -> leaves: 3(37) 4(34) 5(33) 7(37) 8(15) | freelist=1 size=32768
# ->   used bytes on new pages 3672+3585 = 7257 <= 2 * 4088 = 8176
# -> cells=67: 46 x 106 bytes, 21 x 107 bytes, each +2 for its pointer
# -> left packing: page A 37 cells 3996 bytes, page B 30 cells 3261 bytes
# -> right shift: page A 34 cells 3672 bytes, page B 33 cells 3585 bytes
```

</details>

Lần xoá `id = 118` cân bằng page 4, 5 và 6 với $31 + 12 + 24 = 67$ cell, tổng 7257 byte. Con số này không quá hai page, $2 \cdot 4088 = 8176$ byte, nên bước dồn trái ở mục 6.4 xếp vừa hai page: 37 cell và 30 cell. Bước chỉnh từ phải sang trái chuyển 3 cell sang phải, còn 34 và 33 cell, đúng dòng TRACE. Page 6 không còn dùng tới nên vào freelist (`FREE-PAGE: 6 new trunk page replacing 0`). `freelist_count` tăng từ 0 lên 1, còn file giữ nguyên 32768 byte.

### 8.3. Giảm độ sâu ở page gốc

Cây chỉ thấp đi ở page gốc, theo chiều ngược với mục 6.5 ([`btree.c` dòng 8957-8982](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L8957-L8982)): *"The root page of the b-tree now contains no cells. The only sibling page is the right-child of the parent. Copy the contents of the child page into the parent, decreasing the overall height of the b-tree structure by one"*. Comment gọi bước này là "balance-shallower". Chương trình dưới đây dựng bảng 60 row: page gốc 2 với một khoá chia, page lá 3 với 37 row, và page lá 4 với 23 row. Rồi nó xoá các row của page 3 cho tới khi page 3 được cân bằng.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# A root interior page with two leaves. Delete rows of the left leaf until
# balance merges both leaves into one; the root is then left with no cells
# and btree.c copies the only child into the root: depth 2 becomes 1.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash collapse.sh
sqlite3 t.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<60)
INSERT INTO t SELECT i, printf('%0100d', i) FROM n;"
sqlite3 t.db "SELECT 'page_size=' || page_size || ' auto_vacuum=' || auto_vacuum
  FROM pragma_page_size, pragma_auto_vacuum;"
state() {
  sqlite3 t.db "
  SELECT '  ' || group_concat(pageno || ' ' || pagetype || ' path=' || path
    || ' ncell=' || ncell, ', ') FROM dbstat WHERE name = 't';
  SELECT '  depth=' || (SELECT max(length(path) - length(replace(path, '/', '')))
      FROM dbstat WHERE name = 't')
    || ' pages=' || (SELECT count(*) FROM dbstat WHERE name = 't')
    || ' rootpage=' || (SELECT rootpage FROM sqlite_schema WHERE name = 't')
    || ' flag=' || (SELECT hex(substr(data, 1, 1)) FROM sqlite_dbpage
      WHERE pgno = (SELECT rootpage FROM sqlite_schema WHERE name = 't'))
    || ' freelist=' || (SELECT freelist_count FROM pragma_freelist_count)
    || ' size=' || (SELECT page_count * page_size FROM pragma_page_count, pragma_page_size);"
}
echo "before:"
state
quiet=0
for id in $(seq 1 25); do
  trace=$(sqlite3-trace t.db "DELETE FROM t WHERE id = $id;")
  if [ -z "$trace" ]; then
    quiet=$((quiet + 1))
  else
    echo "deletes id=1..$((id - 1)) printed no TRACE line: $quiet"
    echo "delete id=$id:"
    sed 's/^/  /' <<< "$trace"
  fi
done
echo "after:"
state
sqlite3 t.db "SELECT '  rows=' || count(*) || ' min(id)=' || min(id) || ' max(id)=' || max(id)
  || ' integrity=' || (SELECT integrity_check FROM pragma_integrity_check) FROM t;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash collapse.sh
# -> page_size=4096 auto_vacuum=0
# -> before:
# ->   2 internal path=/ ncell=1, 3 leaf path=/000/ ncell=37, 4 leaf path=/001/ ncell=23
# ->   depth=2 pages=3 rootpage=2 flag=05 freelist=0 size=16384
# -> deletes id=1..24 printed no TRACE line: 24
# -> delete id=25:
# ->   BALANCE: old: 3(nc=12) 4(nc=23) 0(nc=0)
# ->   BALANCE: new: 3(3780 nc=35) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0) 0(0 nc=0)
# ->   FREE-PAGE: 3 new trunk page replacing 0
# ->   BALANCE: finished: old=2 new=1 cells=35
# ->   FREE-PAGE: 4 leaf on trunk page 3
# -> after:
# ->   2 leaf path=/ ncell=35
# ->   depth=1 pages=1 rootpage=2 flag=0D freelist=2 size=16384
# ->   rows=35 min(id)=26 max(id)=60 integrity=ok
```

</details>

Lần xoá thứ 25 đưa page 3 xuống 12 row và gọi `balance_nonroot()`. Page gốc chỉ có một cell, nên nhóm page anh em là cả hai page con. $12 + 23 = 35$ cell, 3780 byte, vừa một page. Page gốc mất khoá chia cuối cùng, nên nhận nội dung của page con duy nhất và thành page lá: flag từ `05` sang `0D`. Page 3 và page 4 vào freelist. Cây từ 2 tầng còn 1 tầng, số page gốc vẫn là 2, và file vẫn dài 16384 byte.

### 8.4. Xoá entry ở page nhánh

Ở index B-tree, entry ở page nhánh là entry thật (mục 4.2), nên xoá row có thể phải xoá một entry ở page nhánh. Comment của `sqlite3BtreeDelete()` nói entry thay chỗ được chọn thế nào ([dòng 9916-9922](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L9916-L9922)): *"move the cursor to the largest entry in the tree that is smaller than the entry being deleted. This cell will replace the cell being deleted from the internal node"*. Chương trình dưới đây xoá row có `name = 'user0257'` khỏi bảng ví dụ của mục 4. Entry của row này nằm ở page gốc 8 của index.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Delete an index entry that lives on the interior root page of the index.
# btree.c removes it, then moves the largest entry of the left subtree (the
# last cell of the leaf to its left) up into the interior page.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash interior_delete.sh
sqlite3 ix.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000)
INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM n;
CREATE INDEX t_name ON t(name);"
cat > cells.py <<'PY'
# Print the cells of an index page given as hex on stdin: interior pages
# (flag 02) show child page and key, leaf pages (flag 0a) the last key.
import sys
b = bytes.fromhex(sys.stdin.read().strip())
def varint(i):
    v = 0
    for j in range(9):
        c = b[i + j]
        if j == 8:
            return (v << 8) | c, i + 9
        v = (v << 7) | (c & 0x7f)
        if c < 0x80:
            return v, i + j + 1
def record(i):
    hdr, p = varint(i)
    end = i + hdr
    data = end
    out = []
    while p < end:
        st, p = varint(p)
        if 1 <= st <= 6:
            n = [0, 1, 2, 3, 4, 6, 8][st]
            out.append(int.from_bytes(b[data:data + n], 'big', signed=True))
            data += n
        elif st >= 13 and st % 2 == 1:
            n = (st - 13) // 2
            out.append(b[data:data + n].decode())
            data += n
        else:
            out.append(st)
    return out
flag = b[0]
n = int.from_bytes(b[3:5], 'big')
hdr = 12 if flag == 2 else 8
ptrs = [int.from_bytes(b[hdr + 2 * i:hdr + 2 * i + 2], 'big') for i in range(n)]
if flag == 2:
    for k, off in enumerate(ptrs):
        child = int.from_bytes(b[off:off + 4], 'big')
        size, p = varint(off + 4)
        print(f"  cell {k}: child={child} key={tuple(record(p))} cell_size={p - off + size}")
    print(f"  right child={int.from_bytes(b[8:12], 'big')}")
else:
    size, p = varint(ptrs[-1])
    print(f"  ncell={n} last key={tuple(record(p))} cell_size={p - ptrs[-1] + size}")
PY
show() {
  echo "page 8 (flag $(sqlite3 ix.db "SELECT hex(substr(data, 1, 1)) FROM sqlite_dbpage WHERE pgno = 8;")):"
  sqlite3 ix.db "SELECT hex(data) FROM sqlite_dbpage WHERE pgno = 8;" | python3 cells.py
  echo "leaf 9:"
  sqlite3 ix.db "SELECT hex(data) FROM sqlite_dbpage WHERE pgno = 9;" | python3 cells.py
  sqlite3 ix.db "SELECT '  dbstat: ' || group_concat(pageno || '(' || ncell || ' cells, ' || unused || ' free)', ' ')
    FROM dbstat WHERE name = 't_name';"
}
sqlite3 ix.db "SELECT 'rootpage of t_name = ' || rootpage FROM sqlite_schema WHERE name = 't_name';"
sqlite3 ix.db "SELECT 'rows named user0256/user0257: ' || group_concat(name || '=' || id, ' ')
  FROM (SELECT name, id FROM t WHERE name IN ('user0256', 'user0257') ORDER BY name);"
echo "before:"
show
trace=$(sqlite3-trace ix.db "DELETE FROM t WHERE name = 'user0257';")
echo "TRACE lines of the delete: $(grep -c . <<< "$trace")"
echo "after:"
show
sqlite3 ix.db "SELECT 'integrity=' || integrity_check FROM pragma_integrity_check;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash interior_delete.sh
# -> rootpage of t_name = 8
# -> rows named user0256/user0257: user0256=824 user0257=503
# -> before:
# -> page 8 (flag 02):
# ->   cell 0: child=9 key=('user0257', 503) cell_size=18
# ->   cell 1: child=10 key=('user0515', 685) cell_size=18
# ->   cell 2: child=11 key=('user0772', 188) cell_size=18
# ->   right child=12
# -> leaf 9:
# ->   ncell=257 last key=('user0256', 824) cell_size=14
# ->   dbstat: 8(3 cells, 4024 free) 9(257 cells, 9 free) 10(257 cells, 7 free) 11(256 cells, 26 free) 12(227 cells, 486 free)
# -> TRACE lines of the delete: 0
# -> after:
# -> page 8 (flag 02):
# ->   cell 0: child=9 key=('user0256', 824) cell_size=18
# ->   cell 1: child=10 key=('user0515', 685) cell_size=18
# ->   cell 2: child=11 key=('user0772', 188) cell_size=18
# ->   right child=12
# -> leaf 9:
# ->   ncell=256 last key=('user0255', 145) cell_size=14
# ->   dbstat: 8(3 cells, 4024 free) 9(256 cells, 25 free) 10(257 cells, 7 free) 11(256 cells, 26 free) 12(227 cells, 486 free)
# -> integrity=ok
```

</details>

Entry đứng ngay trước `(user0257, 503)` là `(user0256, 824)`, cell cuối của page lá 9. Nó được chuyển lên page 8, với page con trái vẫn là 9. Page 9 còn 256 entry, chỗ trống tăng từ 9 lên 25 byte, đúng một cell 14 byte cộng con trỏ. Page 8 giữ nguyên 4024 byte trống vì cell mới cũng dài 18 byte. Page lá 9 không được cân bằng, vì $3 \cdot 25$ còn xa 8192. Lượt `balance()` thứ hai chạy cho page 8. Page 8 còn 4024 byte trống, và $3 \cdot 4024$ vượt 8192, nhưng nó là page gốc không có cell tràn, nên vòng lặp dừng ngay (mục 6.2). TRACE vì thế không có dòng nào.

### 8.5. Xoá nhiều row

Chương trình dưới đây nạp 100000 row tăng dần, mỗi row mang text 100 byte. Rồi nó thử hai kiểu xoá, mỗi kiểu trên một bản sao: xoá một nửa số row (`id % 2 = 0`), và xoá ba phần tư (`id % 4 != 0`).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Delete half of the rows, and in a fresh copy three rows of every four.
# Half-empty leaves stay below the one-third rule; quarter-full leaves merge,
# and the freed pages go to the freelist while the file keeps its size.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash bulk_delete.sh
sqlite3 a.db "
CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<100000)
INSERT INTO t SELECT i, printf('%0100d', i) FROM n;"
cp a.db b.db
sqlite3 a.db "SELECT 'page_size=' || page_size || ' auto_vacuum=' || auto_vacuum
  || ' journal_mode=' || (SELECT journal_mode FROM pragma_journal_mode)
  FROM pragma_page_size, pragma_auto_vacuum;"
echo "state rows depth leaf_pages interior_pages leaf_fill_pct max_leaf_free freelist file_bytes"
state() {
  sqlite3 -separator ' ' "$2" "
  SELECT '$1', (SELECT count(*) FROM t),
    max(length(path) - length(replace(path, '/', ''))),
    sum(pagetype = 'leaf'), sum(pagetype = 'internal'),
    printf('%.1f', 100.0 * sum(CASE WHEN pagetype = 'leaf' THEN pgsize - unused END)
      / sum(CASE WHEN pagetype = 'leaf' THEN pgsize END)),
    max(CASE WHEN pagetype = 'leaf' THEN unused END),
    (SELECT freelist_count FROM pragma_freelist_count),
    (SELECT page_count * page_size FROM pragma_page_count, pragma_page_size)
  FROM dbstat WHERE name = 't';"
}
pages() {
  sqlite3 -separator ' ' "$1" "SELECT count(*), sum(pagetype = 'leaf'), sum(pagetype = 'internal')
    FROM dbstat WHERE name = 't';"
}
state all a.db
read all_b leaf_b int_b <<< "$(pages a.db)"
sqlite3-trace a.db "DELETE FROM t WHERE id % 2 = 0;" > half.trace
state half a.db
sqlite3 a.db "SELECT 'half: last leaf ' || ncell || ' cells, ' || unused || ' free; other leaves '
  || (SELECT min(ncell) || '-' || max(ncell) || ' cells, ' || min(unused) || '-' || max(unused)
  || ' free' FROM dbstat WHERE name = 't' AND pagetype = 'leaf' AND path < d.path)
  FROM dbstat d WHERE name = 't' AND pagetype = 'leaf' ORDER BY path DESC LIMIT 1;"
sqlite3-trace b.db "DELETE FROM t WHERE id % 4 != 0;" > quarter.trace
state 3/4 b.db
echo "threshold: a leaf is balanced when 3*free > 8192, free >= $(( 8192 / 3 + 1 ))"
echo "half: TRACE lines = $(grep -c . half.trace)"
echo "3/4: balances by outcome:"
grep -o 'finished: old=[0-9]* new=[0-9]*' quarter.trace | sort | uniq -c |
  awk '{ printf "  %s %s: %d\n", $3, $4, $1 }'
echo "3/4: FREE-PAGE lines = $(grep -c '^FREE-PAGE' quarter.trace)," \
  "ALLOCATE lines = $(grep -c '^ALLOCATE' quarter.trace)"
read all_a leaf_a int_a <<< "$(pages b.db)"
echo "3/4: pages of t before - after = $all_b - $all_a = $((all_b - all_a))" \
  "(leaf $leaf_b - $leaf_a = $((leaf_b - leaf_a)), interior $int_b - $int_a = $((int_b - int_a)))"
```

</details>

<details>
<summary>Output</summary>

```bash
bash bulk_delete.sh
# -> page_size=4096 auto_vacuum=0 journal_mode=delete
# -> state rows depth leaf_pages interior_pages leaf_fill_pct max_leaf_free freelist file_bytes
# -> all 100000 3 2703 8 99.4 1228 0 11108352
# -> half 50000 3 2703 8 49.8 2658 0 11108352
# -> half: last leaf 13 cells, 2658 free; other leaves 18-19 cells, 1998-2144 free
# -> 3/4 25000 3 835 3 80.5 1668 1873 11108352
# -> threshold: a leaf is balanced when 3*free > 8192, free >= 2731
# -> half: TRACE lines = 0
# -> 3/4: balances by outcome:
# ->   old=3 new=2: 1873
# ->   old=3 new=3: 837
# -> 3/4: FREE-PAGE lines = 1873, ALLOCATE lines = 0
# -> 3/4: pages of t before - after = 2711 - 838 = 1873 (leaf 2703 - 835 = 1868, interior 8 - 3 = 5)
```

</details>

Xoá một nửa để mọi page lá còn khoảng 50% đầy. Chỗ trống lớn nhất là 2658 byte, dưới ngưỡng 2731, nên không page nào được cân bằng. Cây giữ nguyên 2703 page lá, chỉ có chỗ trống trong page tăng lên. Xoá ba phần tư làm chỗ trống của page vượt ngưỡng 2731 byte, tức page còn chưa tới một phần ba đầy: 2710 lần cân bằng, trong đó 1873 lần gộp ba page thành hai. Cây còn 835 page lá đầy 80.5%. 1873 page được giải phóng nằm trong freelist, và file vẫn dài 11108352 byte, vì lab dùng `auto_vacuum=0` (dòng đầu của output). Trả dung lượng đó cho hệ điều hành cần `VACUUM` ([storage.md](../storage/storage.md) mục 10).

> Với `auto_vacuum` mặc định là `NONE`, xoá row không làm file nhỏ lại. Page được giải phóng nằm trong freelist, chờ lần chèn sau hay `VACUUM`. Khi bật `auto_vacuum`, SQLite dùng pointer-map page để dời page và thu gọn file ([storage.md](../storage/storage.md) mục 10).

## 9. Kiểm tra và lỗi cấu trúc

File hỏng không phải lúc nào cũng làm câu truy vấn báo lỗi. SQLite chỉ kiểm vài trường lúc đọc page. Phần lớn ràng buộc của cây, như thứ tự khoá giữa các tầng hay mỗi page chỉ có một page cha, chỉ được kiểm khi chạy `PRAGMA integrity_check`. Mục này liệt kê từng mức kiểm, rồi chạy mười ca hỏng.

> Lúc đọc, SQLite không so khoá. Khoá sai thứ tự hay khoá chia sai làm câu truy vấn trả về sai mà không báo lỗi.

### 9.1. Kiểm tra khi đọc và khi ghi

SQLite kiểm page ở năm thời điểm: khi nạp page, khi cursor đi xuống page con, khi cursor về page gốc, trước khi sửa page, và trong `PRAGMA integrity_check` (mục 9.2). Bảng dưới gom các phép kiểm của bốn thời điểm đầu:

<div align="center">

| Lúc | Hàm | Kiểm gì | Dòng trong `btree.c` |
|:---|:---|:---|:---|
| Khi nạp page | `decodeFlags()` | Flag là 2, 5, 10 hay 13 | [2020-2027](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2020-L2027), [2234-2236](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2234-L2236) |
| Khi nạp page | `btreeInitPage()` | Số cell không quá 681 với page 4096 byte | [2247-2250](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2247-L2250) |
| Khi nạp page, nếu bật `cell_size_check` | `btreeCellSizeCheck()` | Con trỏ cell nằm sau mảng con trỏ và trước `usableSize - 4`, cell không vượt cuối page | [2174-2206](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2174-L2206), [2261-2263](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2261-L2263) |
| Khi cursor đi xuống page con | `moveToChild()` | Page con có cell, cùng loại cây, ngăn xếp dưới 20 tầng | [5459-5461](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5459-L5461), [5469-5475](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5469-L5475) |
| Khi cursor về page gốc | `moveToRoot()` | Page gốc đúng loại table hay index | [5598-5611](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L5598-L5611) |
| Trước khi sửa page | `btreeComputeFreeSpace()` | Freeblock tăng dần, ít nhất 4 byte, nằm trong page. Tổng chỗ trống hợp lệ | [2128-2168](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2128-L2168) |

</div>

`cell_size_check` tắt theo mặc định. [Tài liệu PRAGMA](https://www.sqlite.org/pragma.html#pragma_cell_size_check) viết: *"With cell size checking enabled, database corruption is detected earlier and is less likely to "spread". However, there is a small performance hit for doing the extra checks and so cell size checking is turned off by default"*. Không bước nào ở trên đọc khoá của cell. Khoá sai thứ tự hay khoá chia sai vì thế qua được mọi lần đọc.

### 9.2. PRAGMA integrity_check

`PRAGMA integrity_check` đi hết mọi cây và kiểm cả những gì lúc đọc bỏ qua. Theo [tài liệu](https://www.sqlite.org/pragma.html#pragma_integrity_check), lệnh này tìm bảy loại lỗi:

- Entry của bảng hay index sai thứ tự.
- Record sai định dạng.
- Page bị thiếu.
- Entry của index bị thiếu hay thừa.
- Lỗi ràng buộc `UNIQUE`, `CHECK` và `NOT NULL`.
- Freelist hỏng.
- Vùng của file được dùng hai lần, hay không được dùng.

Phần B-tree nằm ở `checkTreePage()` trong `btree.c`. Nó đi từng cây theo chiều sâu, và truyền khoảng khoá hợp lệ từ page cha xuống page con. Phần so index với bảng nằm ở `pragma.c`. Các thông báo gặp trong mục này:

<div align="center">

| Thông báo | Nghĩa | Dòng |
|:---|:---|:---|
| `btreeInitPage() returns error code 11` | Page không nạp được | [`btree.c` 10910-10911](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10910-L10911) |
| `Offset X out of range A..B` | Con trỏ cell nằm ngoài vùng nội dung | [`btree.c` 10970-10971](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10970-L10971) |
| `Rowid K out of order` | Khoá của table B-tree sai thứ tự, kể cả so với khoá chia của page cha | [`btree.c` 10986](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10986) |
| `2nd reference to page P` | Một page được tham chiếu hai lần trong cây | [`btree.c` 10678](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10678) |
| `Page P: never used` | Page không thuộc cây nào, cũng không thuộc freelist | [`btree.c` 11269](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11269) |
| `free space corruption` | `btreeComputeFreeSpace()` từ chối page | [`btree.c` 10914-10917](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10914-L10917) |
| `row N missing from index I` | Row không có entry tương ứng trong index | [`pragma.c` 2084-2087](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L2084-L2087) |
| `row not in PRIMARY KEY order for T` | Primary key của bảng `WITHOUT ROWID` sai thứ tự | [`pragma.c` 1883-1898](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L1883-L1898) |

</div>

`checkTreePage()` còn các thông báo `Extends off end of page`, `Child page depth differs`, `Multiple uses for byte` và `Fragmentation of ... bytes` ([dòng 10978](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10978), [11018](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11018), [11091](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11091), [11106](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L11106)). `pragma.c` còn `wrong # of entries in index` và `non-unique entry in index` ([dòng 1794](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L1794), [2147](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L2147)). `checkTreePage()` chỉ so thứ tự khoá ở table B-tree ([dòng 10984-10989](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10984-L10989)). Với bảng `WITHOUT ROWID`, `pragma.c` quét bảng và so từng primary key với key trước nó ([dòng 1883-1898](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c#L1883-L1898)). Index thường chỉ được kiểm gián tiếp, khi `pragma.c` tìm entry của từng row.

### 9.3. Các ca hỏng

Mỗi chương trình dưới đây dựng lại một bảng, chép ra một bản, rồi sửa vài byte bằng Python. Bảng là bảng 1000 row `(i, i)` của mục 3.1, bảng ví dụ của mục 4, hay một bảng `WITHOUT ROWID` 1000 row. Lệnh `.log stdout` in log lỗi nội bộ của SQLite, có số dòng trong amalgamation `sqlite3.c`. `btree.c` chiếm các dòng 73226 tới 84815 của amalgamation và không bị chèn hay bớt dòng nào. Một dòng log trong khoảng đó vì thế ứng với dòng trong `btree.c` bằng dòng log trừ 73225. Dòng log ngoài khoảng đó thuộc file khác.

Ca thứ nhất đổi flag của page lá 4 từ `0x0d` thành `0x07`, một giá trị không hợp lệ:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 1: an invalid page-type flag byte on a table leaf. The loader rejects
# the page every time it is read. Run with PATH set to the SQLite build:
#   bash bad_flag.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = table interior, leaves 3 (ids 1..434), 4 (435..842),
# 5 (843..1000).
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp bt.db c1.db
echo "flag 0x0d = LEAFDATA|INTKEY|LEAF (table leaf); 0x07 = LEAFDATA|ZERODATA|INTKEY"
poke c1.db 4 0 07
echo "-- query, one connection"
run c1.db <<'SQL'
SELECT v FROM t WHERE id = 1;
SELECT v FROM t WHERE id = 500;
SELECT v FROM t WHERE id = 500;
SQL
echo "-- integrity_check, new connection"
run c1.db <<'SQL'
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_flag.sh
# -> flag 0x0d = LEAFDATA|INTKEY|LEAF (table leaf); 0x07 = LEAFDATA|ZERODATA|INTKEY
# -> page 4 offset 0 (file offset 12288): 0d -> 07
# -> -- query, one connection
# -> SELECT v FROM t WHERE id = 1;
# -> 1
# -> SELECT v FROM t WHERE id = 500;
# -> (11) database corruption at line 75306 of [bf7c7f3003]
# -> (11) database corruption at line 75460 of [bf7c7f3003]
# -> Error near line 2: database disk image is malformed
# -> SELECT v FROM t WHERE id = 500;
# -> (11) database corruption at line 75306 of [bf7c7f3003]
# -> (11) database corruption at line 75460 of [bf7c7f3003]
# -> Error near line 3: database disk image is malformed
# -> -- integrity_check, new connection
# -> PRAGMA integrity_check;
# -> (11) database corruption at line 75306 of [bf7c7f3003]
# -> (11) database corruption at line 75460 of [bf7c7f3003]
# -> *** in database main ***
# -> Tree 2 page 4: btreeInitPage() returns error code 11
# -> (11) database corruption at line 75306 of [bf7c7f3003]
# -> (11) database corruption at line 75460 of [bf7c7f3003]
# -> Error near line 1: database disk image is malformed
```

</details>

Dòng log 75306 là `btree.c` dòng 2081, nơi `decodeFlags()` từ chối flag. Dòng 75460 là dòng 2235 trong `btreeInitPage()`. Mỗi lần đọc page 4 đều báo lỗi, kể cả lần thứ hai, vì page hỏng không bao giờ được đánh dấu là đã nạp. Câu `id = 1` vẫn đúng vì không đi qua page 4.

Ca thứ hai sửa loại page và số cell, mỗi biến thể trên một bản sao. Biến thể a đổi flag page lá 4 từ `0x0d` thành `0x0a`, flag hợp lệ của page lá index B-tree. Biến thể b đổi số cell của page 4 thành 0, biến thể c thành 682. Biến thể d đổi flag page gốc 2 từ `0x05` thành `0x02`, flag của page nhánh index B-tree. Mỗi biến thể chạy một lần tìm `id = 500`, đi qua page gốc 2 rồi page 4, và `integrity_check`. Chương trình in dòng `btree.c` của mỗi dòng log, tính bằng phép trừ ở trên:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 2: the kind and the cell count of a page. Four one-field changes,
# each on its own copy, each read by a lookup and by integrity_check in new
# connections. Every corruption log line is mapped to its btree.c line.
# Run with PATH set to the SQLite build:
#   bash kind_checks.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = table interior, leaves 3 (ids 1..434), 4 (435..842),
# 5 (843..1000).
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run LABEL FILE: one connection, SQL from stdin, every output line prefixed
# with LABEL; the corruption log (sqlite3_log) goes to stdout, errors to
# stderr. btree.c starts after line 73225 of the amalgamation and runs to
# line 84816 unchanged, so a log line L in that range is btree.c L - 73225.
run() {
  sqlite3 -cmd '.log stdout' "$2" 2>&1 | grep -v 'statement aborts' |
  awk -v label="$1" '{ print label $0 }
       /database corruption at line/ {
         n = $6
         if (n > 73225 && n <= 84816) print label "   = btree.c line " n - 73225
         else print label "   = not in btree.c" }'
}
# check FILE: the lookup, then integrity_check, each in a new connection
check() {
  echo 'SELECT v FROM t WHERE id = 500;' | run 'lookup: ' "$1"
  echo 'PRAGMA integrity_check;' | run 'check:  ' "$1"
}

# cell bytes of leaf 4 read as table cells (size varint, rowid varint,
# payload) and as index cells (size varint, payload)
python3 - bt.db <<'PY'
import sys
page = open(sys.argv[1], 'rb').read()[3 * 4096:4 * 4096]
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
n = int.from_bytes(page[3:5], 'big')
as_table = as_index = 0
for idx in range(n):
    pc = int.from_bytes(page[8 + 2 * idx:10 + 2 * idx], 'big')
    size, i = varint(page, pc)
    _, j = varint(page, i)
    as_table += j - pc + size
    as_index += i - pc + size
print(f"leaf 4: {n} cells, {as_table} bytes as table cells,"
      f" {as_index} as index cells ({as_table - as_index} less)")
PY
echo "== a: leaf 4 flag 0x0d (table leaf) -> 0x0a (index leaf)"
cp bt.db ka.db
poke ka.db 4 0 0a
check ka.db
echo "== b: leaf 4 cell count 408 -> 0"
cp bt.db kb.db
poke kb.db 4 3 0000
check kb.db
echo "== c: leaf 4 cell count 408 -> MX_CELL + 1 = (4096 - 8) / 6 + 1 = $(( (4096 - 8) / 6 + 1 ))"
cp bt.db kc.db
poke kc.db 4 3 $(printf '%04x' $(( (4096 - 8) / 6 + 1 )))
check kc.db
echo "== d: root page 2 flag 0x05 (table interior) -> 0x02 (index interior)"
cp bt.db kd.db
poke kd.db 2 0 02
check kd.db
```

</details>

<details>
<summary>Output</summary>

```bash
bash kind_checks.sh
# -> leaf 4: 408 cells, 3264 bytes as table cells, 2448 as index cells (816 less)
# -> == a: leaf 4 flag 0x0d (table leaf) -> 0x0a (index leaf)
# -> page 4 offset 0 (file offset 12288): 0d -> 0a
# -> lookup: (11) database corruption at line 78700 of [bf7c7f3003]
# -> lookup:    = btree.c line 5475
# -> lookup: Error near line 1: database disk image is malformed
# -> check:  *** in database main ***
# -> check:  Fragmentation of 816 bytes reported as 0 on page 4
# -> check:  (11) database corruption at line 78700 of [bf7c7f3003]
# -> check:     = btree.c line 5475
# -> check:  Error near line 1: database disk image is malformed
# -> == b: leaf 4 cell count 408 -> 0
# -> page 4 offset 3 (file offset 12291): 0198 -> 0000
# -> lookup: (11) database corruption at line 78700 of [bf7c7f3003]
# -> lookup:    = btree.c line 5475
# -> lookup: Error near line 1: database disk image is malformed
# -> check:  *** in database main ***
# -> check:  Fragmentation of 3264 bytes reported as 0 on page 4
# -> check:  (11) database corruption at line 78700 of [bf7c7f3003]
# -> check:     = btree.c line 5475
# -> check:  Error near line 1: database disk image is malformed
# -> == c: leaf 4 cell count 408 -> MX_CELL + 1 = (4096 - 8) / 6 + 1 = 682
# -> page 4 offset 3 (file offset 12291): 0198 -> 02aa
# -> lookup: (11) database corruption at line 75474 of [bf7c7f3003]
# -> lookup:    = btree.c line 2249
# -> lookup: Error near line 1: database disk image is malformed
# -> check:  (11) database corruption at line 75474 of [bf7c7f3003]
# -> check:     = btree.c line 2249
# -> check:  *** in database main ***
# -> check:  Tree 2 page 4: btreeInitPage() returns error code 11
# -> check:  (11) database corruption at line 75474 of [bf7c7f3003]
# -> check:     = btree.c line 2249
# -> check:  Error near line 1: database disk image is malformed
# -> == d: root page 2 flag 0x05 (table interior) -> 0x02 (index interior)
# -> page 2 offset 0 (file offset 4096): 05 -> 02
# -> lookup: (11) database corruption at line 78835 of [bf7c7f3003]
# -> lookup:    = btree.c line 5610
# -> lookup: Error near line 1: database disk image is malformed
# -> check:  *** in database main ***
# -> check:  Tree 2 page 2 cell 1: Extends off end of page
# -> check:  Tree 2 page 2 cell 0: Extends off end of page
# -> check:  Page 3: never used
# -> check:  Page 4: never used
# -> check:  (11) database corruption at line 78835 of [bf7c7f3003]
# -> check:     = btree.c line 5610
# -> check:  Error near line 1: database disk image is malformed
```

</details>

Mỗi biến thể bị một phép kiểm khác chặn lại:

<div align="center">

| Biến thể | Phép kiểm từ chối | Dòng trong `btree.c` |
|:---|:---|---:|
| a. Page 4 thành page lá của index | `moveToChild()`: page con khác loại cây với cursor | 5475 |
| b. Page 4 có 0 cell | `moveToChild()`: page con không có cell | 5475 |
| c. Page 4 có 682 cell | `btreeInitPage()`: quá `MX_CELL` là 681 | 2249 |
| d. Page gốc thành page nhánh của index | `moveToRoot()`: page gốc khác loại cây với cursor | 5610 |

</div>

Ở biến thể a, `decodeFlags()` nhận flag `0x0a` vì đó là flag hợp lệ. Chỉ `moveToChild()` thấy page con thuộc index B-tree, trong khi cursor đi một table B-tree. `integrity_check` không so loại page con với page cha. Nó đọc page 4 như page lá của index, mỗi cell 6 byte thay vì 8 byte. 816 byte của vùng nội dung vì thế không thuộc cell nào, và nó báo `Fragmentation of 816 bytes reported as 0`. Biến thể b cho cùng thông báo với cả 3264 byte. Phần quét bảng của `integrity_check` sau đó đi xuống page 4 và dừng ở cùng lỗi 5475. Ở biến thể d, `integrity_check` đọc page 2 như page nhánh của index. Varint khoá 434 và 842 bị hiểu thành độ dài payload, nên hai cell `Extends off end of page`, và page 3 và page 4 thành `never used`.

Ca thứ ba trỏ con trỏ cell đầu tiên của page lá 3 vào offset 16, giữa mảng con trỏ. Chương trình chạy cùng file với `cell_size_check` tắt rồi bật:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 3: the first cell pointer of leaf page 3 points into the cell pointer
# array (offset 16). Shows what a lookup does with PRAGMA cell_size_check OFF
# (default) and ON. Run with PATH set to the SQLite build:
#   bash bad_pointer.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = table interior, leaves 3 (ids 1..434), 4, 5.
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# probe FILE PAGE ID...: replay the leaf binary search of btree.c 5885-5921
# on the page as it is now, print idx:key for every probe
probe() {
  python3 - "$@" <<'PY'
import sys
path, pgno = sys.argv[1], int(sys.argv[2])
page = open(path, 'rb').read()[(pgno - 1) * 4096:pgno * 4096]
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
def key(idx):
    pc = int.from_bytes(page[8 + 2 * idx:10 + 2 * idx], 'big')
    _, i = varint(page, pc)
    return varint(page, i)[0]
n = int.from_bytes(page[3:5], 'big')
for want in map(int, sys.argv[3:]):
    lwr, upr, path = 0, n - 1, []
    idx = upr >> 1
    while True:
        k = key(idx)
        path.append(f"{idx}:{k}")
        if k < want:
            lwr = idx + 1
            if lwr > upr: res = "not found"; break
        elif k > want:
            upr = idx - 1
            if lwr > upr: res = "not found"; break
        else:
            res = "found"; break
        idx = (lwr + upr) >> 1
    print(f"id {want}: {' '.join(path)} -> {res}")
PY
}
# run FILE [ARGS]: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { f=$1; shift; sqlite3 -cmd '.log stdout' "$@" -echo "$f" 2>&1 | grep -v 'statement aborts'; }

cp bt.db c2.db
poke c2.db 3 8 0010
python3 - c2.db <<'PY'
import sys
page = open(sys.argv[1], 'rb').read()[2 * 4096:3 * 4096]
print(f"pointer array ends at {8 + 2 * int.from_bytes(page[3:5], 'big')}, content area starts at {int.from_bytes(page[5:7], 'big')}")
print(f"bytes at 16: {page[16:22].hex()}")
# read those bytes as a table-leaf cell: payload size, rowid, then the
# record header size that OP_Column checks against the payload size
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
size, i = varint(page, 16)
rowid, j = varint(page, i)
hdr, k = varint(page, j)
print(f"as a table-leaf cell: payload size {page[16:i].hex()} = {size},"
      f" rowid {page[i:j].hex()} = {rowid}, record header size {page[j:k].hex()} = {hdr}")
print(f"header size {hdr} > payload size {size}: {'yes' if hdr > size else 'no'}")
PY
probe c2.db 3 1 2 3
echo "-- cell_size_check OFF (default), new connection"
run c2.db <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
SELECT coalesce((SELECT v FROM t WHERE id = 2), 'no row');
SELECT coalesce((SELECT v FROM t WHERE id = 3), 'no row');
SELECT count(*), sum(v) FROM t;
SQL
echo "-- cell_size_check ON, new connection"
run c2.db -cmd 'PRAGMA cell_size_check = ON' <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
SQL
echo "-- integrity_check, new connection"
run c2.db <<'SQL'
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_pointer.sh
# -> page 3 offset 8 (file offset 8200): 0ffb -> 0010
# -> pointer array ends at 876, content area starts at 879
# -> bytes at 16: 0fe30fdd0fd7
# -> as a table-leaf cell: payload size 0f = 15, rowid e30f = 12687, record header size dd0f = 11919
# -> header size 11919 > payload size 15: yes
# -> id 1: 216:217 107:108 53:54 26:27 12:13 5:6 2:3 0:12687 -> not found
# -> id 2: 216:217 107:108 53:54 26:27 12:13 5:6 2:3 0:12687 -> not found
# -> id 3: 216:217 107:108 53:54 26:27 12:13 5:6 2:3 -> found
# -> -- cell_size_check OFF (default), new connection
# -> SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
# -> no row
# -> SELECT coalesce((SELECT v FROM t WHERE id = 2), 'no row');
# -> no row
# -> SELECT coalesce((SELECT v FROM t WHERE id = 3), 'no row');
# -> 3
# -> SELECT count(*), sum(v) FROM t;
# -> (11) database corruption at line 99871 of [bf7c7f3003]
# -> Error near line 4: database disk image is malformed
# -> -- cell_size_check ON, new connection
# -> SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
# -> (11) database corruption at line 75423 of [bf7c7f3003]
# -> Error near line 1: database disk image is malformed
# -> SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
# -> no row
# -> -- integrity_check, new connection
# -> PRAGMA integrity_check;
# -> *** in database main ***
# -> Tree 2 page 3 cell 0: Offset 16 out of range 879..4092
# -> database disk image is malformed
```

</details>

Khi tắt, SQLite đọc cell rác ở offset 16 mà không báo gì: tìm nhị phân đọc ra khoá 12687 ở vị trí 0, nên id 1 và id 2 trả về không có row. Chỉ câu phải giải mã mọi record mới báo lỗi. Dòng log 99871 nằm ngoài khoảng của `btree.c`: đó là dòng `rc = SQLITE_CORRUPT_BKPT` sau nhãn `op_column_corrupt` của lệnh `Column` trong `vdbe.c` ([dòng 3260-3266](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L3260-L3266)). Hai dòng ngay sau dòng `bytes at 16` giải mã cell rác: payload chỉ dài 15 byte, nhưng varint đầu record khai header dài 11919 byte. `Column` thấy header dài hơn payload khi đọc cột `v` và từ chối record ([dòng 3072-3073](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L3072-L3073)). Khi bật, lần đọc đầu tiên báo lỗi ở `btree.c` dòng 2198. Lần đọc thứ hai trong cùng connection lại trả về không có row mà không báo lỗi. Page đã được đánh dấu là đã nạp trước khi kiểm ([dòng 2260](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2260)), nên phép kiểm chỉ chạy một lần mỗi lần nạp page. Hai phép kiểm dùng hai giới hạn dưới khác nhau. `btreeCellSizeCheck()` so con trỏ với cuối mảng con trỏ, offset 876 ([dòng 2187](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2187), [2197-2198](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2197-L2198)). `integrity_check` so với đầu vùng nội dung, offset 879 ([dòng 10969-10971](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10969-L10971)).

Ca thứ tư cho cell 0 của page gốc trỏ về chính page gốc, tạo một vòng:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 4: the left child of cell 0 in root page 2 changed from 3 to 2, so the
# root is its own child. A search that takes that branch descends into page
# 2 again and again until the cursor depth limit. Run with PATH set to the
# SQLite build:
#   bash self_child.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = cells (3, 434), (4, 842), right child 5.
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp bt.db c7.db
# cell 0 of page 2 is at 4090: 4-byte left child, then key 434
poke c7.db 2 4090 00000002
run c7.db <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 900), 'no row');
SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
SELECT count(*) FROM t;
SQL
# the failing INSERT alone, with the file hashed before and after it
before=$(sha256sum c7.db | cut -c1-16)
run c7.db <<'SQL'
INSERT INTO t VALUES(0, 0);
SQL
after=$(sha256sum c7.db | cut -c1-16)
echo "sha256 before $before, after $after, equal: $([ "$before" = "$after" ] && echo yes || echo no)"
ls c7.db-journal 2>/dev/null || echo "no c7.db-journal left"
run c7.db <<'SQL'
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash self_child.sh
# -> page 2 offset 4090 (file offset 8186): 00000003 -> 00000002
# -> SELECT coalesce((SELECT v FROM t WHERE id = 900), 'no row');
# -> 900
# -> SELECT coalesce((SELECT v FROM t WHERE id = 1), 'no row');
# -> (11) database corruption at line 78686 of [bf7c7f3003]
# -> Error near line 2: database disk image is malformed
# -> SELECT count(*) FROM t;
# -> (11) database corruption at line 78686 of [bf7c7f3003]
# -> Error near line 3: database disk image is malformed
# -> INSERT INTO t VALUES(0, 0);
# -> (11) database corruption at line 78686 of [bf7c7f3003]
# -> Error near line 1: database disk image is malformed
# -> sha256 before e17f546495e12996, after e17f546495e12996, equal: yes
# -> no c7.db-journal left
# -> PRAGMA integrity_check;
# -> *** in database main ***
# -> Tree 2 page 2 cell 0: 2nd reference to page 2
# -> Page 3: never used
# -> (11) database corruption at line 78686 of [bf7c7f3003]
# -> Error near line 1: database disk image is malformed
```

</details>

Lần tìm đi qua cell 0 cứ quay lại page 2 cho tới khi ngăn xếp của cursor đủ 20 tầng, và `moveToChild()` báo lỗi ở dòng 5461. Lần tìm `id = 900` đi nhánh khác nên vẫn đúng. `INSERT` cũng dừng ở cùng chỗ khi tìm vị trí chèn. Hash SHA-256 của file trước và sau `INSERT` bằng nhau, và không còn file journal, nên lần chèn hỏng không ghi gì vào file.

Ca thứ năm làm hỏng một freeblock. Chương trình xoá row 500 để page lá 4 có một freeblock thật, rồi sửa trường độ dài của freeblock cho nó vượt cuối page. Sau đó nó chạy hai câu đọc, một `INSERT` và một `DELETE` vào page 4, và `integrity_check`, mỗi câu trong một connection mới:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 5: a freeblock whose size field runs past the end of the page. Only
# the write paths and integrity_check compute the free space of a page, so
# reads keep working while INSERT and DELETE on that page fail. Run with PATH
# set to the SQLite build:
#   bash bad_freeblock.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = table interior, leaves 3 (ids 1..434), 4 (435..842),
# 5 (843..1000).
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr. btree.c starts after line
# 73225 of the amalgamation and runs to line 84816 unchanged, so a log line
# L in that range is btree.c line L - 73225.
run() {
  sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts' |
  awk '{ print }
       /database corruption at line/ {
         n = $6
         if (n > 73225 && n <= 84816) print "   = btree.c line " n - 73225
         else print "   = not in btree.c" }'
}

cp bt.db c8.db
sqlite3 c8.db "DELETE FROM t WHERE id = 500;"
# page 4 header: bytes 1-2 = first freeblock; a freeblock starts with
# 2 bytes next-freeblock offset and 2 bytes size
pc=$(python3 - c8.db <<'PY'
import sys
page = open(sys.argv[1], 'rb').read()[3 * 4096:4 * 4096]
pc = int.from_bytes(page[1:3], 'big')
nxt, size = int.from_bytes(page[pc:pc + 2], 'big'), int.from_bytes(page[pc + 2:pc + 4], 'big')
print(f"page 4 after DELETE id 500: first freeblock {pc}, next {nxt}, size {size},"
      f" cells {int.from_bytes(page[3:5], 'big')}", file=sys.stderr)
print(pc)
PY
)
size=$(( 4096 - pc + 1 ))
echo "new size 4096 - $pc + 1 = $size: freeblock ends at $pc + $size = $(( pc + size )) > 4096"
poke c8.db 4 $(( pc + 2 )) $(printf '%04x' $size)
for sql in 'SELECT v FROM t WHERE id = 501;' 'SELECT count(*), sum(v) FROM t;' \
           'INSERT INTO t VALUES(500, 500);' 'DELETE FROM t WHERE id = 501;' \
           'PRAGMA integrity_check;'; do
  echo "$sql" | run c8.db
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_freeblock.sh
# -> page 4 after DELETE id 500: first freeblock 3568, next 0, size 8, cells 407
# -> new size 4096 - 3568 + 1 = 529: freeblock ends at 3568 + 529 = 4097 > 4096
# -> page 4 offset 3570 (file offset 15858): 0008 -> 0211
# -> SELECT v FROM t WHERE id = 501;
# -> 501
# -> SELECT count(*), sum(v) FROM t;
# -> 999|500000
# -> INSERT INTO t VALUES(500, 500);
# -> (11) database corruption at line 75380 of [bf7c7f3003]
# ->    = btree.c line 2155
# -> Error near line 1: database disk image is malformed
# -> DELETE FROM t WHERE id = 501;
# -> (11) database corruption at line 75380 of [bf7c7f3003]
# ->    = btree.c line 2155
# -> (11) database corruption at line 83103 of [bf7c7f3003]
# ->    = btree.c line 9878
# -> Error near line 1: database disk image is malformed
# -> PRAGMA integrity_check;
# -> (11) database corruption at line 75380 of [bf7c7f3003]
# ->    = btree.c line 2155
# -> *** in database main ***
# -> Tree 2 page 4: free space corruption
```

</details>

Freeblock nằm ở offset 3568, chỗ cũ của row 500. Độ dài mới 529 đưa nó tới 4097, quá cuối page 4096 byte. Hai câu đọc vẫn đúng, vì `btreeInitPage()` chỉ đặt `nFree = -1` ([dòng 2259](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2259)) và không lần đọc nào tính chỗ trống. `INSERT` và `DELETE` vào page 4 phải tính chỗ trống trước khi sửa page. `btreeComputeFreeSpace()` từ chối freeblock ở dòng log 75380, tức `btree.c` dòng 2155, phép kiểm freeblock cuối không được vượt cuối page ([dòng 2153-2155](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2153-L2155)). `DELETE` báo thêm dòng log 83103, tức `btree.c` dòng 9878, khi `sqlite3BtreeDelete()` trả lỗi. `integrity_check` gọi cùng hàm đó cho từng page và báo `free space corruption`.

Ca thứ sáu đổi chỗ hai con trỏ cell 99 và 100 của page 3. Page vẫn hợp lệ với mọi phép kiểm lúc đọc:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 6: two adjacent cell pointers of leaf page 3 swapped, so keys 100 and
# 101 are out of order. Lookups fail silently, a scan returns rows out of
# order, only integrity_check reports it. Run with PATH set to the SQLite build:
#   bash swap_cells.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = table interior, leaves 3 (ids 1..434), 4, 5.
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# probe FILE PAGE ID...: replay the leaf binary search of btree.c 5885-5921
# on the page as it is now, print idx:key for every probe
probe() {
  python3 - "$@" <<'PY'
import sys
path, pgno = sys.argv[1], int(sys.argv[2])
page = open(path, 'rb').read()[(pgno - 1) * 4096:pgno * 4096]
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
def key(idx):
    pc = int.from_bytes(page[8 + 2 * idx:10 + 2 * idx], 'big')
    _, i = varint(page, pc)
    return varint(page, i)[0]
n = int.from_bytes(page[3:5], 'big')
for want in map(int, sys.argv[3:]):
    lwr, upr, path = 0, n - 1, []
    idx = upr >> 1
    while True:
        k = key(idx)
        path.append(f"{idx}:{k}")
        if k < want:
            lwr = idx + 1
            if lwr > upr: res = "not found"; break
        elif k > want:
            upr = idx - 1
            if lwr > upr: res = "not found"; break
        else:
            res = "found"; break
        idx = (lwr + upr) >> 1
    print(f"id {want}: {' '.join(path)} -> {res}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp bt.db c3.db
python3 - c3.db 99 100 <<'PY'
import sys
path, a, b = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
base = 2 * 4096 + 8          # cell pointer array of page 3
with open(path, 'r+b') as f:
    f.seek(base + 2 * a); x = f.read(2)
    f.seek(base + 2 * b); y = f.read(2)
    f.seek(base + 2 * a); f.write(y)
    f.seek(base + 2 * b); f.write(x)
print(f"page 3 pointer {a} (offset {8 + 2 * a}): {x.hex()} -> {y.hex()}")
print(f"page 3 pointer {b} (offset {8 + 2 * b}): {y.hex()} -> {x.hex()}")
PY
probe c3.db 3 100 101
run c3.db <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 100), 'no row');
SELECT coalesce((SELECT v FROM t WHERE id = 101), 'no row');
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
SELECT group_concat(i) AS missing FROM c
WHERE NOT EXISTS (SELECT 1 FROM t WHERE id = c.i);
SELECT group_concat(id) FROM (SELECT id FROM t LIMIT 4 OFFSET 97);
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash swap_cells.sh
# -> page 3 pointer 99 (offset 206): 0da9 -> 0da3
# -> page 3 pointer 100 (offset 208): 0da3 -> 0da9
# -> id 100: 216:217 107:108 53:54 80:81 93:94 100:100 -> found
# -> id 101: 216:217 107:108 53:54 80:81 93:94 100:100 103:104 101:102 -> not found
# -> SELECT coalesce((SELECT v FROM t WHERE id = 100), 'no row');
# -> 100
# -> SELECT coalesce((SELECT v FROM t WHERE id = 101), 'no row');
# -> no row
# -> WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
# -> SELECT group_concat(i) AS missing FROM c
# -> WHERE NOT EXISTS (SELECT 1 FROM t WHERE id = c.i);
# -> 101
# -> SELECT group_concat(id) FROM (SELECT id FROM t LIMIT 4 OFFSET 97);
# -> 98,99,101,100
# -> PRAGMA integrity_check;
# -> *** in database main ***
# -> Tree 2 page 3 cell 99: Rowid 101 out of order
```

</details>

Tìm nhị phân giả định khoá tăng dần. Khoá 101 giờ nằm ở vị trí 99, vùng mà lần tìm đã loại, nên id 101 không tìm thấy. Lần quét thì đi theo thứ tự con trỏ và trả về 98, 99, 101, 100, vì quét không so khoá. Chỉ `integrity_check` thấy lỗi.

Ca thứ bảy làm đúng việc của ca thứ sáu trên một bảng `WITHOUT ROWID`, `w(k INTEGER PRIMARY KEY, v INTEGER)` với 1000 row `(i, i)`. Chương trình đổi chỗ hai con trỏ cell của khoá 100 và 101 trên page lá 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 7: two adjacent cell pointers swapped on a leaf of a WITHOUT ROWID
# table (an index B-tree), so keys 100 and 101 are out of order. Shows what lookups and
# a scan return and what integrity_check reports. Run with PATH set to the
# SQLite build:
#   bash swap_without_rowid.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
set -u
sqlite3 wr.db "CREATE TABLE w(k INTEGER PRIMARY KEY, v INTEGER) WITHOUT ROWID;
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO w SELECT i, i FROM c;"
sqlite3 wr.db "SELECT 'page ' || pageno || ': ' || pagetype || ', ' || ncell || ' cells'
  FROM dbstat WHERE name = 'w' ORDER BY pageno;"

# probe FILE PAGE K...: replay the leaf binary search of btree.c 6128-6226
# for OP_SeekGE on an equality lookup (vdbe.c 4924-4980): a cell equal to K
# counts as greater (default_rc = +1) and only marks eqSeen, so the search
# ends with lwr > upr; a last result c < 0 steps to the next cell; no equal
# cell seen means no row
probe() {
  python3 - "$@" <<'PY'
import sys
path, pgno = sys.argv[1], int(sys.argv[2])
page = open(path, 'rb').read()[(pgno - 1) * 4096:pgno * 4096]
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
def key(idx):
    pc = int.from_bytes(page[8 + 2 * idx:10 + 2 * idx], 'big')
    _, i = varint(page, pc)
    hdr, j = varint(page, i)
    stype, _ = varint(page, j)
    if stype in (8, 9):
        return stype - 8
    width = {1: 1, 2: 2, 3: 3, 4: 4, 5: 6, 6: 8}[stype]
    return int.from_bytes(page[i + hdr:i + hdr + width], 'big', signed=True)
n = int.from_bytes(page[3:5], 'big')
for want in map(int, sys.argv[3:]):
    lwr, upr, path, eq_seen = 0, n - 1, [], False
    idx = upr >> 1
    while True:
        k = key(idx)
        path.append(f"{idx}:{k}")
        if k == want:
            eq_seen = True
        c = -1 if k < want else 1
        if c < 0:
            lwr = idx + 1
        else:
            upr = idx - 1
        if lwr > upr:
            break
        idx = (lwr + upr) >> 1
    if not eq_seen:
        res = "no equal cell -> no row"
    else:
        if c < 0:
            idx += 1
        res = f"equal seen, cursor at {idx}:{key(idx)} -> {'row' if key(idx) == want else 'no row'}"
    print(f"k {want}: {' '.join(path)} -> {res}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp wr.db c9.db
# find the leaf whose cells i and i + 1 hold k = 100 and 101, then swap
# their two cell pointers
pgno=$(python3 - c9.db 100 101 <<'PY'
import sys
path, a, b = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
data = bytearray(open(path, 'rb').read())
def varint(b, i):
    v = 0
    for n in range(9):
        if n == 8:
            return (v << 8) | b[i], i + 1
        v = (v << 7) | (b[i] & 0x7f)
        i += 1
        if b[i - 1] < 0x80:
            return v, i
for pgno in range(2, len(data) // 4096 + 1):
    page = data[(pgno - 1) * 4096:pgno * 4096]
    if page[0] == 0x02:
        # index interior: 4-byte left child, payload size, record (k, v)
        cells = []
        for idx in range(int.from_bytes(page[3:5], 'big')):
            pc = int.from_bytes(page[12 + 2 * idx:14 + 2 * idx], 'big')
            _, i = varint(page, pc + 4)
            hdr, j = varint(page, i)
            stype, _ = varint(page, j)
            # serial types 1..4 are 1..4 bytes wide
            k = int.from_bytes(page[i + hdr:i + hdr + stype], 'big')
            cells.append(f"({int.from_bytes(page[pc:pc + 4], 'big')}, k {k})")
        print(f"page {pgno} cells {' '.join(cells)}, right child"
              f" {int.from_bytes(page[8:12], 'big')}", file=sys.stderr)
    if page[0] != 0x0a:
        continue
    keys = []
    for idx in range(int.from_bytes(page[3:5], 'big')):
        pc = int.from_bytes(page[8 + 2 * idx:10 + 2 * idx], 'big')
        _, i = varint(page, pc)
        hdr, j = varint(page, i)
        stype, _ = varint(page, j)
        if stype in (8, 9):
            keys.append(stype - 8)
            continue
        width = {1: 1, 2: 2, 3: 3, 4: 4, 5: 6, 6: 8}[stype]
        keys.append(int.from_bytes(page[i + hdr:i + hdr + width], 'big', signed=True))
    if a in keys and keys.index(a) + 1 < len(keys) and keys[keys.index(a) + 1] == b:
        ia = keys.index(a)
        base = (pgno - 1) * 4096 + 8
        x = bytes(data[base + 2 * ia:base + 2 * ia + 2])
        y = bytes(data[base + 2 * ia + 2:base + 2 * ia + 4])
        with open(path, 'r+b') as f:
            f.seek(base + 2 * ia); f.write(y + x)
        print(f"page {pgno} pointer {ia} (offset {8 + 2 * ia}): {x.hex()} -> {y.hex()}", file=sys.stderr)
        print(f"page {pgno} pointer {ia + 1} (offset {10 + 2 * ia}): {y.hex()} -> {x.hex()}", file=sys.stderr)
        print(pgno)
        break
PY
)
probe c9.db "$pgno" 100 101
run c9.db <<'SQL'
SELECT coalesce((SELECT v FROM w WHERE k = 100), 'no row');
SELECT coalesce((SELECT v FROM w WHERE k = 101), 'no row');
SELECT group_concat(k) FROM (SELECT k FROM w LIMIT 4 OFFSET 97);
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash swap_without_rowid.sh
# -> page 2: internal, 2 cells
# -> page 3: leaf, 332 cells
# -> page 4: leaf, 306 cells
# -> page 5: leaf, 360 cells
# -> page 2 cells (3, k 333) (4, k 640), right child 5
# -> page 3 pointer 99 (offset 206): 0daa -> 0da4
# -> page 3 pointer 100 (offset 208): 0da4 -> 0daa
# -> k 100: 165:166 82:83 123:124 102:103 92:93 97:98 99:101 98:99 -> no equal cell -> no row
# -> k 101: 165:166 82:83 123:124 102:103 92:93 97:98 99:101 98:99 -> equal seen, cursor at 99:101 -> row
# -> SELECT coalesce((SELECT v FROM w WHERE k = 100), 'no row');
# -> no row
# -> SELECT coalesce((SELECT v FROM w WHERE k = 101), 'no row');
# -> 101
# -> SELECT group_concat(k) FROM (SELECT k FROM w LIMIT 4 OFFSET 97);
# -> 98,99,101,100
# -> PRAGMA integrity_check;
# -> row not in PRIMARY KEY order for w
```

</details>

Lần tìm `k = 101` lại thấy row, còn `k = 100` thì không, ngược với ca thứ sáu. Ở index B-tree, `SeekGE` coi entry bằng khoá là lớn hơn khoá (mục 5.2), nên tìm nhị phân không dừng ở entry bằng. Tìm 101 gặp khoá 101 ở vị trí 99, đi tiếp sang trái tới vị trí 98, rồi `SeekGE` gọi `Next` sang lại vị trí 99. Tìm 100 không gặp entry nào bằng 100 trên đường đi, và cursor mở với cờ tìm bằng nên `SeekGE` kết luận không có ([`vdbe.c` dòng 4969-4972](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L4969-L4972)). Phần B-tree của `integrity_check` không báo gì, vì `checkTreePage()` chỉ so khoá ở table B-tree. Phần quét bảng của `pragma.c` so từng primary key với key trước nó, thấy 100 đứng sau 101, và báo `row not in PRIMARY KEY order for w`.

Ca thứ tám sửa khoá chia 434 ở page gốc thành 400, cùng độ dài varint:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 8: the divider key 434 in root page 2 rewritten as 400 (same 2-byte
# varint). Keys 401..434 stay on leaf 3 but searches now go to leaf 4:
# silent wrong answers, one integrity_check line. Run with PATH set to the
# SQLite build:
#   bash bad_divider.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = cells (3, 434), (4, 842), right child 5.
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp bt.db c4.db
# cell 0 of page 2 starts at the offset in pointer 0 (bytes 12-13):
# 4-byte child page number, then the key varint
python3 - c4.db <<'PY'
import sys
page = open(sys.argv[1], 'rb').read()[4096:8192]
pc = int.from_bytes(page[12:14], 'big')
key = ((page[pc + 4] & 0x7f) << 7) | page[pc + 5]
print(f"cell 0 at {pc}: child {int.from_bytes(page[pc:pc + 4], 'big')}, key bytes {page[pc + 4:pc + 6].hex()} = {key}")
print(f"400 as varint: {bytes([0x80 | (400 >> 7), 400 & 0x7f]).hex()}")
PY
poke c4.db 2 4094 8310
run c4.db <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 420), 'no row');
SELECT group_concat(id) FROM (SELECT id FROM t WHERE id >= 419 LIMIT 3);
WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
SELECT count(*) AS missing, min(i), max(i) FROM c
WHERE NOT EXISTS (SELECT 1 FROM t WHERE id = c.i);
SELECT count(*) FROM t;
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_divider.sh
# -> cell 0 at 4090: child 3, key bytes 8332 = 434
# -> 400 as varint: 8310
# -> page 2 offset 4094 (file offset 8190): 8332 -> 8310
# -> SELECT coalesce((SELECT v FROM t WHERE id = 420), 'no row');
# -> no row
# -> SELECT group_concat(id) FROM (SELECT id FROM t WHERE id >= 419 LIMIT 3);
# -> 435,436,437
# -> WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
# -> SELECT count(*) AS missing, min(i), max(i) FROM c
# -> WHERE NOT EXISTS (SELECT 1 FROM t WHERE id = c.i);
# -> 34|401|434
# -> SELECT count(*) FROM t;
# -> 1000
# -> PRAGMA integrity_check;
# -> *** in database main ***
# -> Tree 2 page 3 cell 433: Rowid 434 out of order
```

</details>

34 row từ 401 tới 434 vẫn nằm ở page 3, nhưng lần tìm theo rowid đi vào page 4 và không thấy. `count(*)` vẫn ra 1000 vì `sqlite3BtreeCount()` cộng số cell của các page lá mà không đọc khoá ([dòng 10504-10528](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10504-L10528)). `integrity_check` truyền khoảng khoá từ page cha xuống, và in đúng một dòng cho cả 34 khoá. `checkTreePage()` xét cell từ cuối page về đầu, và sau mỗi cell thì giới hạn trên thành khoá của cell đó ([dòng 10961](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10961), [10984-10989](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L10984-L10989)). Chỉ cell 433, khoá 434, được so với khoá chia 400 và bị báo. Các khoá 401 tới 433 sau đó chỉ được so với khoá liền sau, nên không bị báo.

Ca thứ chín đổi số page con phải nhất trong header của page gốc từ 5 thành 4:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 9: the right-child pointer of root page 2 changed from 5 to 4. Leaf 4
# is now reachable twice and leaf 5 not at all. Run with PATH set to the
# SQLite build:
#   bash bad_right_child.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Tree: root page 2 = cells (3, 434), (4, 842), right child 5.
set -u
sqlite3 bt.db "CREATE TABLE t(id INTEGER PRIMARY KEY, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, i FROM c;"

# poke FILE PAGE OFFSET HEX: overwrite bytes at OFFSET inside PAGE
poke() {
  python3 - "$@" <<'PY'
import sys
path, page, off, new = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), bytes.fromhex(sys.argv[4])
pos = (page - 1) * 4096 + off
with open(path, 'r+b') as f:
    f.seek(pos); old = f.read(len(new))
    f.seek(pos); f.write(new)
print(f"page {page} offset {off} (file offset {pos}): {old.hex()} -> {new.hex()}")
PY
}
# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

sqlite3 bt.db "SELECT 'rows if leaf 4 is read twice: ' ||
  (SELECT count(*) FROM t WHERE id <= 434) || ' + 2 * ' ||
  (SELECT count(*) FROM t WHERE id BETWEEN 435 AND 842) || ' = ' ||
  ((SELECT count(*) FROM t WHERE id <= 434) +
   2 * (SELECT count(*) FROM t WHERE id BETWEEN 435 AND 842))"
cp bt.db c5.db
# the right-child page number is the 4 bytes at offset 8 of an interior page
poke c5.db 2 8 00000004
run c5.db <<'SQL'
SELECT coalesce((SELECT v FROM t WHERE id = 900), 'no row');
SELECT group_concat(id) FROM (SELECT id FROM t WHERE id > 840 LIMIT 4);
SELECT count(*) FROM t;
PRAGMA integrity_check;
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_right_child.sh
# -> rows if leaf 4 is read twice: 434 + 2 * 408 = 1250
# -> page 2 offset 8 (file offset 4104): 00000005 -> 00000004
# -> SELECT coalesce((SELECT v FROM t WHERE id = 900), 'no row');
# -> no row
# -> SELECT group_concat(id) FROM (SELECT id FROM t WHERE id > 840 LIMIT 4);
# -> 841,842,435,436
# -> SELECT count(*) FROM t;
# -> 1250
# -> PRAGMA integrity_check;
# -> *** in database main ***
# -> Tree 2 page 2 cell 1: Rowid 842 out of order
# -> Tree 2 page 2 cell 1: 2nd reference to page 4
# -> Page 5: never used
```

</details>

Page 2 giờ trỏ tới page 4 hai lần, qua cell 1 và qua số page con phải nhất, còn page 5 với 158 row không còn page nào trỏ tới. Lần tìm `id = 900` không thấy row, `count(*)` đếm page 4 hai lần và ra $434 + 2 \cdot 408 = 1250$. `integrity_check` báo cả ba triệu chứng: khoá sai thứ tự, page bị tham chiếu hai lần, và page không thuộc cây nào.

Ca cuối sửa rowid trong entry `(user0347, 613)` của index thành 612. Entry vẫn đúng thứ tự trong index:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Case 10: the index entry (user0347, 613) on index leaf 10 rewritten as
# (user0347, 612). The lookup through the index returns another row; only
# the index-versus-table pass of integrity_check notices. Run with PATH set
# to the SQLite build:
#   bash bad_index_rowid.sh
# Defaults: page_size 4096, journal_mode delete, auto_vacuum none.
# Index t_name: root page 8, leaves 9..12.
set -u
sqlite3 ix.db "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, v INTEGER);
  WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<1000)
  INSERT INTO t SELECT i, printf('user%04d', (i * 7919) % 1000), i * 10 FROM c;
  CREATE INDEX t_name ON t(name);"

# run FILE: one connection, SQL from stdin echoed; the corruption log
# (sqlite3_log) goes to stdout, errors to stderr
run() { sqlite3 -cmd '.log stdout' -echo "$1" 2>&1 | grep -v 'statement aborts'; }

cp ix.db c6.db
# find the cell on page 10 whose record holds 'user0347' and rewrite the
# rowid, the last field of the index record (2-byte int, serial type 2)
python3 - c6.db <<'PY'
import sys
path = sys.argv[1]
base = 9 * 4096
with open(path, 'r+b') as f:
    f.seek(base); page = f.read(4096)
    n = int.from_bytes(page[3:5], 'big')
    for i in range(n):
        pc = int.from_bytes(page[8 + 2 * i:10 + 2 * i], 'big')
        if page[pc + 4:pc + 12] == b'user0347':
            print(f"page 10 cell {i} at {pc}: {page[pc:pc + 14].hex()}")
            print(f"  payload {page[pc]}, header {page[pc + 1]}, types {page[pc + 2]}"
                  f" (text, ({page[pc + 2]}-13)/2 = {(page[pc + 2] - 13) // 2} bytes)"
                  f" {page[pc + 3]} (2-byte integer)")
            off = pc + 12
            old = page[off:off + 2]
            new = (int.from_bytes(old, 'big') - 1).to_bytes(2, 'big')
            f.seek(base + off); f.write(new)
            print(f"page 10 offset {off} (file offset {base + off}): {old.hex()} -> {new.hex()}"
                  f" (rowid {int.from_bytes(old, 'big')} -> {int.from_bytes(new, 'big')})")
PY
run c6.db <<'SQL'
EXPLAIN QUERY PLAN SELECT v FROM t WHERE name = 'user0347';
SELECT v FROM t WHERE name = 'user0347';
SELECT id, name, v FROM t WHERE id IN (612, 613);
SELECT v FROM t NOT INDEXED WHERE name = 'user0347';
PRAGMA integrity_check;
REINDEX t_name;
PRAGMA integrity_check;
SELECT v FROM t WHERE name = 'user0347';
SQL
```

</details>

<details>
<summary>Output</summary>

```bash
bash bad_index_rowid.sh
# -> page 10 cell 89 at 2832: 0d031d0275736572303334370265
# ->   payload 13, header 3, types 29 (text, (29-13)/2 = 8 bytes) 2 (2-byte integer)
# -> page 10 offset 2844 (file offset 39708): 0265 -> 0264 (rowid 613 -> 612)
# -> EXPLAIN QUERY PLAN SELECT v FROM t WHERE name = 'user0347';
# -> QUERY PLAN
# -> `--SEARCH t USING INDEX t_name (name=?)
# -> SELECT v FROM t WHERE name = 'user0347';
# -> 6120
# -> SELECT id, name, v FROM t WHERE id IN (612, 613);
# -> 612|user0428|6120
# -> 613|user0347|6130
# -> SELECT v FROM t NOT INDEXED WHERE name = 'user0347';
# -> 6130
# -> PRAGMA integrity_check;
# -> row 613 missing from index t_name
# -> REINDEX t_name;
# -> PRAGMA integrity_check;
# -> ok
# -> SELECT v FROM t WHERE name = 'user0347';
# -> 6130
```

</details>

Câu tra qua index trả về `v` của row 612, giá trị 6120, mà không báo lỗi. Cùng câu với `NOT INDEXED` quét bảng và trả về đúng 6130. Phần B-tree của `integrity_check` không thấy gì, vì cây index vẫn đúng cấu trúc. Chỉ phần so index với bảng thấy row 613 không có entry. `REINDEX` dựng lại index từ bảng và sửa được lỗi.

Bảng dưới gom mười ca:

<div align="center">

| Ca | Báo lỗi lúc đọc | `integrity_check` báo | Câu truy vấn sai mà không báo lỗi |
|:---|:---|:---|:---|
| Flag không hợp lệ | Có, mỗi lần đọc page đó | `btreeInitPage() returns error code 11` | Không |
| Loại page hay số cell sai | Có, khi nạp page, khi đi xuống hay khi về page gốc | Tuỳ biến thể: `btreeInitPage()`, `Fragmentation`, `Extends off end of page` | Không |
| Con trỏ cell trỏ vào mảng con trỏ | Chỉ khi bật `cell_size_check`, một lần mỗi lần nạp page | `Offset 16 out of range 879..4092` | Id 1 và 2 không thấy row |
| Page là con của chính nó | Có, khi đi qua vòng | `2nd reference to page 2`, `Page 3: never used` | Không |
| Freeblock hỏng | Không. Chỉ lần ghi vào page đó báo lỗi | `free space corruption` | Không |
| Hai cell đổi chỗ | Không | `Rowid 101 out of order` | Id 101 không thấy, quét sai thứ tự |
| Hai cell đổi chỗ ở bảng `WITHOUT ROWID` | Không | `row not in PRIMARY KEY order for w` | Khoá 100 không thấy, quét sai thứ tự |
| Khoá chia sai | Không | `Rowid 434 out of order` | 34 row không tìm được |
| Số page con phải nhất sai | Không | Ba dòng: thứ tự, tham chiếu hai lần, page bỏ rơi | Id 900 không thấy, `count(*)` ra 1250 |
| Rowid trong index sai | Không | `row 613 missing from index t_name` | Tra qua index trả về row khác |

</div>

## 10. Ứng dụng trong MDD

**Bài toán.** Hash cache của MDD tra kết quả scan theo digest SHA-256 32 byte của file. Mỗi file quét xong thêm một kết quả vào cache. Digest phân bố ngẫu nhiên, nên khoá được chèn vào những vị trí ngẫu nhiên trong cây. Lần scan sau tra cache theo digest, mỗi file một lần.

**Cách làm.** Hai bảng, mỗi bảng chọn đúng kiểu B-tree cho cách nó được dùng ([`database.cpp` dòng 3763-3764](../storage/code/mdd/database.cpp#L3763-L3764)):

- `hashes` là bảng `WITHOUT ROWID` với khoá là digest. Một lần tra chỉ đi một cây. Nếu dùng bảng có rowid kèm `UNIQUE` cho cột digest, mỗi lần tra phải đi hai cây: index để lấy rowid, rồi bảng để lấy row (mục 5.2).
- `hash_values` dùng `id INTEGER PRIMARY KEY`, tức alias của rowid. Mỗi kết quả mới nhận rowid lớn nhất, nên mọi lần chèn là append ở cuối cây và đi đường `balance_quick()` (mục 6.3).

Mỗi file quét xong vì thế ghi vào ba cây ([`database.cpp` dòng 3945-3963](../storage/code/mdd/database.cpp#L3945-L3963)):

- Append một row vào `hash_values`.
- Chèn một row nhỏ vào vị trí ngẫu nhiên của `hashes`, bằng `INSERT OR REPLACE` ([`database.h` dòng 487](../storage/code/mdd/database.h#L487)). Digest đã có thì row mới thay row cũ cùng khoá, nên `hashes` không thêm khoá.
- Chèn một entry vào `hashes_timestamp_idx`, index trên cột `timestamp` của `hashes` ([`database.cpp` dòng 3770](../storage/code/mdd/database.cpp#L3770)). `hashes` là bảng `WITHOUT ROWID` với primary key `hash`, nên entry là `(timestamp, hash)` (mục 4).

Mọi row của một lần scan có cùng `timestamp` ([`database.cpp` dòng 3961-3962](../storage/code/mdd/database.cpp#L3961-L3962)). Entry mới của index vì thế nằm trong nhóm `timestamp` của lần scan hiện tại, và rơi ngẫu nhiên trong nhóm đó theo `hash` (mục 4.1). Lần tra đi `hashes` để lấy `value_id`, rồi đi `hash_values` theo rowid ([`database.cpp` dòng 4001-4004](../storage/code/mdd/database.cpp#L4001-L4004)).

Chương trình dưới đây so hai thiết kế cho phần tra theo digest, với 1 triệu digest giả ngẫu nhiên và page 16384 byte như MDD ([`database.h` dòng 513](../storage/code/mdd/database.h#L513), [`database.cpp` dòng 3822](../storage/code/mdd/database.cpp#L3822)). Thiết kế A là bảng có rowid kèm cột digest `UNIQUE`. Thiết kế B là bảng `hashes` của MDD. Index `hashes_timestamp_idx` của MDD không có trong mô hình, vì lần tra theo digest không dùng tới nó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Two designs for a 32-byte digest lookup, 1M rows, page_size 16384:
# A = rowid table + UNIQUE (two B-trees), B = MDD's WITHOUT ROWID table (one).
# Keys are sha3(i,256): random order, like file digests. One INSERT ... SELECT
# per design; other defaults (journal_mode delete, cache_size -2000,
# auto_vacuum none) are left as they are. Run with PATH set to the SQLite build:
#   bash hash_designs.sh
set -e
n=1000000
load="WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < $n)"

sqlite3 a.db <<SQL
PRAGMA page_size=16384;
CREATE TABLE h(id INTEGER PRIMARY KEY, hash BLOB UNIQUE, value_id INTEGER, timestamp INTEGER);
$load INSERT INTO h(hash, value_id, timestamp) SELECT sha3(i,256), i, 1765000000 FROM c;
SQL

sqlite3 b.db <<SQL
PRAGMA page_size=16384;
CREATE TABLE hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID;
$load INSERT INTO hashes SELECT sha3(i,256), i, 1765000000 FROM c;
SQL

# depth = number of '/' in the deepest dbstat path ('/' root, '/000/000/' leaf)
stats="SELECT printf('%-20s pages=%-4d leaf=%-4d int=%-2d depth=%d cells/leaf=%.1f payload/cell=%.2f leaf_fill=%.1f%%',
  name, count(*), sum(pagetype='leaf'), sum(pagetype='internal'),
  max(length(path) - length(replace(path,'/',''))),
  1.0*sum(CASE WHEN pagetype='leaf' THEN ncell END) / sum(pagetype='leaf'),
  1.0*sum(CASE WHEN pagetype='leaf' THEN payload END) / sum(CASE WHEN pagetype='leaf' THEN ncell END),
  100.0*sum(CASE WHEN pagetype='leaf' THEN pgsize-unused END) / sum(CASE WHEN pagetype='leaf' THEN pgsize END))
FROM dbstat WHERE name <> 'sqlite_schema' GROUP BY name ORDER BY name;"

for db in a.db b.db; do
  echo "== $db: page_size=$(sqlite3 $db 'PRAGMA page_size') page_count=$(sqlite3 $db 'PRAGMA page_count') file_bytes=$(stat -c %s $db)"
  sqlite3 $db "$stats"
done

python3 - $n $(stat -c %s a.db) $(stat -c %s b.db) <<'PY'
import sys
n, a, b = map(int, sys.argv[1:])
# bytes of an integer 1..n in a record: serial type 1, 2 or 3
int_bytes = sum(1 if i < 128 else 2 if i < 32768 else 3 for i in range(1, n + 1)) / n
# header bytes: size byte + one serial-type byte per column; hash 32, timestamp 4
print(f"expected payload/cell: h={1+4+0+32+int_bytes+4:.2f}"
      f" autoindex={1+2+32+int_bytes:.2f} hashes={1+3+32+int_bytes+4:.2f}")
print(f"file_bytes a/b = {a/b:.3f}, a-b = {(a-b)/1048576:.1f} MiB")
PY

echo "== plans"
sqlite3 a.db "EXPLAIN QUERY PLAN SELECT value_id FROM h WHERE hash = ?1;"
sqlite3 b.db "EXPLAIN QUERY PLAN SELECT value_id FROM hashes WHERE hash = ?1;"
```

</details>

<details>
<summary>Output</summary>

```bash
bash hash_designs.sh
# -> == a.db: page_size=16384 page_count=5804 file_bytes=95092736
# -> h                    pages=3058 leaf=3055 int=3  depth=3 cells/leaf=327.3 payload/cell=43.97 leaf_fill=99.8%
# -> sqlite_autoindex_h_1 pages=2745 leaf=2736 int=9  depth=3 cells/leaf=364.5 payload/cell=37.97 leaf_fill=91.2%
# -> == b.db: page_size=16384 page_count=3081 file_bytes=50479104
# -> hashes               pages=3080 leaf=3069 int=11 depth=3 cells/leaf=324.8 payload/cell=42.97 leaf_fill=91.2%
# -> expected payload/cell: h=43.97 autoindex=37.97 hashes=42.97
# -> file_bytes a/b = 1.884, a-b = 42.5 MiB
# -> == plans
# -> QUERY PLAN
# -> `--SEARCH h USING INDEX sqlite_autoindex_h_1 (hash=?)
# -> QUERY PLAN
# -> `--SEARCH hashes USING PRIMARY KEY (hash=?)
```

</details>

Thiết kế B dùng 3081 page, thiết kế A dùng 5804 page, gấp 1.884 lần. Record của `hashes` dài 42.97 byte, chỉ ngắn hơn row của bảng `h` một byte. Phần lớn chênh lệch là cả cây index của thiết kế A, 2745 page, mà thiết kế B không cần. Chương trình dưới đây tra cùng một digest trên hai file, mỗi lần trong một process mới, và in các page được đọc:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Pages read by one digest lookup in each design (1M rows, page_size 16384):
# A = rowid table + UNIQUE index, B = MDD's WITHOUT ROWID table.
# Each query runs in a fresh sqlite3 process (empty page cache) under strace;
# mmap_size is 0 by default, so every page comes from pread64.
# Run with PATH set to the SQLite build:
#   bash hash_lookup_pages.sh
set -e
n=1000000
load="WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < $n)"
sqlite3 a.db <<SQL
PRAGMA page_size=16384;
CREATE TABLE h(id INTEGER PRIMARY KEY, hash BLOB UNIQUE, value_id INTEGER, timestamp INTEGER);
$load INSERT INTO h(hash, value_id, timestamp) SELECT sha3(i,256), i, 1765000000 FROM c;
SQL
sqlite3 b.db <<SQL
PRAGMA page_size=16384;
CREATE TABLE hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID;
$load INSERT INTO hashes SELECT sha3(i,256), i, 1765000000 FROM c;
SQL

pages() {  # usage: pages <db> <sql>
  local db=$1 sql=$2
  strace -f -y -e trace=openat,pread64,read -o trace.txt sqlite3 "$db" "$sql" > result.txt
  echo "== $db: $sql"
  echo "result: $(cat result.txt), mmap_size=$(sqlite3 "$db" 'PRAGMA mmap_size')"
  # one line per open of the database file: "open <k>" then "<size>@<offset>"
  # ("<size>@-" for read(), which has no offset)
  grep -E "openat\(.*[\"/]$db\"|(pread64|read)\([0-9]+<[^>]*/$db>" trace.txt |
    sed -E -e 's/.*openat.*/open/' \
      -e 's/.*pread64\(.*, ([0-9]+), ([0-9]+)\) += [0-9]+$/\1@\2/' \
      -e 's/.*read\(.*, ([0-9]+)\) += [0-9]+$/\1@-/' > reads.txt
  awk '/^open/ { if (k) print line; k++; line = "open " k ":" ; next }
       { line = line " " $0 } END { print line }' reads.txt
  # page numbers read by the last open, the connection that runs the query
  awk '/^open/ { delete p; m = 0; next } { split($0, a, "@") }
       a[1] == 16384 { p[++m] = a[2] / 16384 + 1 }
       END { for (i = 1; i <= m; i++) print p[i] }' reads.txt > pgnos.txt
  local list
  list=$(paste -sd, pgnos.txt)
  sqlite3 "$db" "SELECT pageno, name, pagetype, path FROM dbstat WHERE pageno IN ($list);" > info.txt
  while read -r p; do
    awk -F'|' -v p="$p" '$1 == p { printf "page %-5d %-20s %-8s %s\n", $1, $2, $3, $4 }' info.txt
  done < pgnos.txt
  local total tree distinct
  total=$(wc -l < pgnos.txt)
  distinct=$(sort -u pgnos.txt | wc -l)
  tree=$(grep -vcx 1 pgnos.txt)
  echo "last open: page reads=$total distinct=$distinct pages other than page 1=$tree"
}

depth="SELECT name, max(length(path) - length(replace(path,'/',''))) FROM dbstat WHERE name <> 'sqlite_schema' GROUP BY name ORDER BY name;"
pages a.db "SELECT value_id FROM h WHERE hash = sha3(500000,256);"
sqlite3 a.db "$depth" | awk -F'|' '{ printf "depth %s=%d\n", $1, $2; s += $2 } END { printf "sum of depths=%d\n", s }'
pages b.db "SELECT value_id FROM hashes WHERE hash = sha3(500000,256);"
sqlite3 b.db "$depth" | awk -F'|' '{ printf "depth %s=%d\n", $1, $2 }'
```

</details>

<details>
<summary>Output</summary>

```bash
bash hash_lookup_pages.sh
# -> == a.db: SELECT value_id FROM h WHERE hash = sha3(500000,256);
# -> result: 500000, mmap_size=0
# -> open 1: 100@0 16384@0 16@24
# -> open 2: 8192@-
# -> open 3: 100@0 16384@0 16@24 16384@32768 16384@25460736 16384@38125568 16384@16384 16384@56770560 16384@47644672
# -> page 1     sqlite_schema        leaf     /
# -> page 3     sqlite_autoindex_h_1 internal /
# -> page 1555  sqlite_autoindex_h_1 internal /002/
# -> page 2328  sqlite_autoindex_h_1 leaf     /002/0f6/
# -> page 2     h                    internal /
# -> page 3466  h                    internal /001/
# -> page 2909  h                    leaf     /001/099/
# -> last open: page reads=7 distinct=7 pages other than page 1=6
# -> depth h=3
# -> depth sqlite_autoindex_h_1=3
# -> sum of depths=6
# -> == b.db: SELECT value_id FROM hashes WHERE hash = sha3(500000,256);
# -> result: 500000, mmap_size=0
# -> open 1: 100@0 16384@0 16@24
# -> open 2: 8192@-
# -> open 3: 100@0 16384@0 16@24 16384@16384 16384@16269312 16384@18694144
# -> page 1     sqlite_schema        leaf     /
# -> page 2     hashes               internal /
# -> page 994   hashes               internal /003/
# -> page 1142  hashes               leaf     /003/040/
# -> last open: page reads=4 distinct=4 pages other than page 1=3
# -> depth hashes=3
```

</details>

Thiết kế A đọc 3 page của index để lấy rowid, rồi 3 page của bảng, tổng 6 page. Thiết kế B đọc 3 page và lấy `value_id` ngay trong cell của page lá. Lần tra thật của MDD đi tiếp sang `hash_values` theo rowid ở cả hai thiết kế, nên phần đó không đổi.

Chương trình dưới đây dùng `sqlite3-trace` để xem hai bảng lớn lên thế nào. `hash_values` nhận 300 row với `json_blob` 3000 byte, rowid do SQLite cấp. `hashes` nhận khoá ngẫu nhiên, trước là 300 row, sau là 20000 row.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# hash_values gets rowids from SQLite, so every new row lands at the right
# edge of the table B-tree and each full leaf is split by balance_quick()
# (an ALLOCATE with no BALANCE line). hashes gets random 32-byte keys and
# splits through balance_nonroot() (BALANCE old/new/finished lines).
# page_size 16384 as in MDD; each load is one INSERT ... SELECT.
# Run with PATH set to the SQLite build and the trace CLI:
#   bash append_quick.sh
set -e
schema="PRAGMA page_size=16384;
CREATE TABLE hash_values(id INTEGER PRIMARY KEY, codec INTEGER NOT NULL, original_size INTEGER NOT NULL, json_blob BLOB NOT NULL);
CREATE TABLE hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID;"
rows() { echo "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i < $1)"; }
blob="CAST(printf('{\"i\":%08d,\"pad\":\"%.2977c\"}', i, 'x') AS BLOB)"

counts() {  # usage: counts <trace file> <root page of the loaded tree>
  printf 'INSERT(table=%d)=%d INSERT(other)=%d ALLOCATE=%d copy_root=%d BALANCE_old=%d BALANCE_new=%d BALANCE_finished=%d\n' \
    "$2" "$(grep -c "^INSERT: table=$2 " "$1")" "$(grep '^INSERT:' "$1" | grep -vc "table=$2 ")" \
    "$(grep -c '^ALLOCATE:' "$1")" "$(grep -c '^BALANCE: copy root' "$1")" \
    "$(grep -c '^BALANCE: old:' "$1")" "$(grep -c '^BALANCE: new:' "$1")" \
    "$(grep -c '^BALANCE: finished:' "$1")"
}
root() { sqlite3 "$1" "SELECT rootpage FROM sqlite_schema WHERE name = '$2';"; }
leaves() {  # usage: leaves <db> <tree name>
  sqlite3 "$1" "SELECT printf('%s: leaf=%d interior=%d cells/leaf=%.1f leaf_fill=%.1f%%', name,
    sum(pagetype='leaf'), sum(pagetype='internal'),
    1.0*sum(CASE WHEN pagetype='leaf' THEN ncell END) / sum(pagetype='leaf'),
    100.0*sum(CASE WHEN pagetype='leaf' THEN pgsize-unused END) / sum(CASE WHEN pagetype='leaf' THEN pgsize END))
    FROM dbstat WHERE name = '$2' GROUP BY name;"
}

echo "== hash_values: 300 rows, one INSERT ... SELECT, rowid chosen by SQLite"
sqlite3 hv.db "$schema"
sqlite3-trace hv.db "$(rows 300) INSERT INTO hash_values(codec, original_size, json_blob) SELECT 0, 3000, $blob FROM c;" > hv_trace.txt
sqlite3 hv.db "SELECT 'json_blob bytes: min=' || min(length(json_blob)) || ' max=' || max(length(json_blob)) FROM hash_values;"
counts hv_trace.txt "$(root hv.db hash_values)"
echo "first split (lines of the CTE queue, table=1, left out):"
grep -v '^INSERT: table=1 ' hv_trace.txt | grep -m 1 -B 1 -A 3 '^ALLOCATE'
leaves hv.db hash_values
python3 - <<'PY'
# record: header (size byte, NULL id, codec 0, original_size, blob type) + body
header = 1 + 1 + 1 + 1 + 2      # serial type 6012 of a 3000-byte blob is a 2-byte varint
record = header + 0 + 0 + 2 + 3000
cell = 2 + 2 + record           # payload-size varint + rowid varint (rowid 128..300)
print(f"record={record} bytes, cell+pointer={cell + 2} bytes,"
      f" cells per 16384-byte leaf={(16384 - 8) // (cell + 2)}")
PY

for n in 300 20000; do
  echo "== hashes: $n rows with random keys sha3(i,256), one INSERT ... SELECT"
  sqlite3 hs_$n.db "$schema"
  sqlite3-trace hs_$n.db "$(rows $n) INSERT INTO hashes SELECT sha3(i,256), i, 1765000000 FROM c;" > hs_trace_$n.txt
  counts hs_trace_$n.txt "$(root hs_$n.db hashes)"
  leaves hs_$n.db hashes
done
echo "hashes 20000: balance_nonroot calls by pages in and pages out"
sed -n 's/^BALANCE: finished: old=\([0-9]*\) new=\([0-9]*\) .*/old=\1 new=\2/p' hs_trace_20000.txt |
  LC_ALL=C sort | uniq -c | awk '{ printf "  %-12s calls=%d\n", $2 " " $3, $1 }'
echo "first 3 -> 4 call:"
grep -m 1 -B 3 'finished: old=3 new=4' hs_trace_20000.txt | grep '^BALANCE' |
  sed 's/ 0(0 nc=0)//g' > split.txt
cat split.txt
# index B-tree: the cells counted by "finished" include the overflow cell and
# the dividers taken down from the parent (one between each pair of pages)
awk '/old:|new:/ { s = 0; c = 0
       for (i = 3; i <= NF; i++) if ($i ~ /nc=/) { v = $i; gsub(/.*nc=|\)/, "", v); s += v; c++ } }
     /old:/ { printf "old: %d cells + 1 overflow + %d dividers = %d\n", s, c - 1, s + 1 + c - 1 }
     /new:/ { printf "new: %d cells + %d dividers = %d\n", s, c - 1, s + c - 1 }' split.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash append_quick.sh
# -> == hash_values: 300 rows, one INSERT ... SELECT, rowid chosen by SQLite
# -> json_blob bytes: min=3000 max=3000
# -> INSERT(table=2)=300 INSERT(other)=300 ALLOCATE=60 copy_root=1 BALANCE_old=0 BALANCE_new=0 BALANCE_finished=0
# -> first split (lines of the CTE queue, table=1, left out):
# -> INSERT: table=2 nkey=6 ndata=3008 page=2 new entry
# -> ALLOCATE: 4 from end of file
# -> BALANCE: copy root 2 into 4
# -> ALLOCATE: 5 from end of file
# -> INSERT: table=2 nkey=7 ndata=3008 page=5 new entry
# -> hash_values: leaf=60 interior=1 cells/leaf=5.0 leaf_fill=92.0%
# -> record=3008 bytes, cell+pointer=3014 bytes, cells per 16384-byte leaf=5
# -> == hashes: 300 rows with random keys sha3(i,256), one INSERT ... SELECT
# -> INSERT(table=3)=300 INSERT(other)=300 ALLOCATE=0 copy_root=0 BALANCE_old=0 BALANCE_new=0 BALANCE_finished=0
# -> hashes: leaf=1 interior=0 cells/leaf=300.0 leaf_fill=81.7%
# -> == hashes: 20000 rows with random keys sha3(i,256), one INSERT ... SELECT
# -> INSERT(table=3)=20000 INSERT(other)=20000 ALLOCATE=61 copy_root=1 BALANCE_old=691 BALANCE_new=691 BALANCE_finished=691
# -> hashes: leaf=61 interior=1 cells/leaf=326.9 leaf_fill=89.8%
# -> hashes 20000: balance_nonroot calls by pages in and pages out
# ->   old=1 new=2  calls=1
# ->   old=2 new=2  calls=2
# ->   old=2 new=3  calls=1
# ->   old=3 new=3  calls=629
# ->   old=3 new=4  calls=58
# -> first 3 -> 4 call:
# -> BALANCE: old: 4(nc=364) 5(nc=365) 6(nc=364)
# -> BALANCE: new: 4(14366 nc=320) 5(14311 nc=319) 6(12252 nc=273) 7(8128 nc=181)
# -> BALANCE: finished: old=3 new=4 cells=1096
# -> old: 1093 cells + 1 overflow + 2 dividers = 1096
# -> new: 1093 cells + 3 dividers = 1096
```

</details>

`hash_values` có 60 dòng `ALLOCATE` mà không có dòng `BALANCE: old` nào: một lần `balance_deeper()`, còn lại toàn `balance_quick()`. Mỗi page lá chứa 5 row và được giữ nguyên khi đầy. `hashes` với 20000 khoá ngẫu nhiên gọi `balance_nonroot()` 691 lần, trong đó 629 lần chỉ chia lại cell giữa ba page.

Lựa chọn `WITHOUT ROWID` cho `hashes` đúng vì row của nó nhỏ. [Tài liệu SQLite](https://www.sqlite.org/withoutrowid.html#when_to_use_without_rowid) khuyên: *"the average size of a single row in a WITHOUT ROWID table should be less than about 1/20th the size of a database page"*. Với page 16384 byte, mức đó là $16384 / 20 \approx 819$ byte, trong khi row của `hashes` dưới 50 byte. JSON lớn vì thế nằm ở `hash_values`, không nằm ở `hashes`.

## 11. Sai lầm thường gặp

- **Khai `INT PRIMARY KEY` thay vì `INTEGER PRIMARY KEY`.** Chỉ đúng tên kiểu `INTEGER` mới là alias của rowid. Tên khác tạo thêm một unique index, tức thêm một B-tree phải ghi ở mỗi lần chèn và thêm một lần đi cây ở mỗi lần tra (mục 2). `INTEGER PRIMARY KEY DESC` cũng không phải alias.
- **Tạo index `(a, b)` rồi lọc chỉ theo `b`.** Entry xếp theo `a` trước, nên các entry cùng `b` rải khắp index và SQLite quét cả bảng. Skip-scan chỉ giúp khi đã chạy `ANALYZE` và mỗi giá trị `a` lặp lại từ 18 lần trở lên (mục 4.3).
- **Thêm cột rowid vào index.** Với `id INTEGER PRIMARY KEY`, entry của index trên `name` đã chứa rowid, nên `SELECT id FROM t WHERE name = ?` đã là covering (mục 5.2). Index `t(name, id)` chỉ lưu rowid hai lần.
- **Tạo index trước khi nạp một lượng lớn dữ liệu.** Với 1 triệu khoá ngẫu nhiên, nạp rồi mới `CREATE INDEX` nhanh hơn khoảng 5 lần, và index cần 10001 thay vì 11110 page lá (mục 7.5).
- **Dùng khoá ngẫu nhiên cho bảng chèn nhiều.** Rowid ngẫu nhiên để page lá đầy 89.1% thay vì 99.4%, tức 3075 thay vì 2703 page lá cho 100000 row (mục 7). Mỗi lần chèn cũng rơi vào một page lá ngẫu nhiên thay vì page cuối.
- **Nạp dữ liệu theo rowid giảm dần.** Mỗi lần cây thêm page lá, page mới chỉ đầy khoảng một nửa và không bao giờ được lấp thêm, nên 100000 row cần 5261 thay vì 2703 page lá (mục 7.3).
- **Tưởng xoá row làm cây nhỏ lại.** Page chỉ được cân bằng khi còn chưa tới một phần ba đầy. Xoá một nửa số row không bớt được page nào. Với `auto_vacuum` mặc định, page được giải phóng chỉ vào freelist, và file không nhỏ đi (mục 8.5).
- **Dùng `WITHOUT ROWID` cho row lớn.** Tài liệu SQLite khuyên row dưới khoảng 1/20 page (mục 10). Cell của index B-tree còn bị giới hạn phần lưu tại chỗ, phần thừa tràn sang overflow page ([storage.md](../storage/storage.md) mục 8).
- **Tin kết quả truy vấn trên file có thể đã hỏng.** Khoá chia sai hay rowid sai trong index làm câu truy vấn trả về sai mà không báo lỗi, và `count(*)` vẫn có thể ra đúng (mục 9.3). Chạy `PRAGMA integrity_check` khi nghi ngờ.

## 12. Tóm tắt nhanh (cheat sheet)

- **Mỗi bảng, mỗi index** là một B-tree riêng trong cùng file. Số page gốc nằm ở `sqlite_schema.rootpage` và không đổi khi cây cao thêm hay thấp đi.
- **Byte flag** ở đầu page: 13 và 5 là page lá và page nhánh của table B-tree, 10 và 2 là của index B-tree. Giá trị khác là page hỏng.
- **Bảng có rowid**: page nhánh chỉ giữ rowid và số page con, row nằm ở page lá. **Index** và **`WITHOUT ROWID`**: record nằm ở mọi tầng và không lặp lại.
- **Page nhánh**: header 12 byte, 4 byte cuối là số page con phải nhất. Cell gồm 4 byte page con trái và khoá. Page con trái của khoá K chứa các khoá không lớn hơn K.
- **Sức chứa** ở page 4096 byte: page nhánh của bảng tối đa 454 con với rowid 3 byte. Page nhánh của index khoá 32 byte tối đa 91 con.
- **Độ sâu** $d \approx 1 + \lceil \log_{f} L \rceil$. Bảng 1 triệu row sâu 3 tầng, index khoá 32 byte sâu 4 tầng.
- **Tìm** đọc một page mỗi tầng: 3 page cho rowid ở bảng 1 triệu row. Tìm qua index đọc độ sâu của index cộng độ sâu của bảng, trừ khi index là covering.
- **Entry của index** xếp theo từng cột: NULL, số, text theo collation, BLOB, rồi rowid. Collation nằm trong schema, không nằm trong record.
- **Duyệt tuần tự** không dùng con trỏ ngang: cursor leo lên page cha trong ngăn xếp của nó. Mỗi page được đọc một lần.
- **Cân bằng** khi page có cell tràn, hay khi $3 \cdot \texttt{nFree} > 2U$. Append ở cuối dùng `balance_quick()`. Các trường hợp khác dùng `balance_nonroot()` trên tối đa ba page anh em. Page gốc tràn dùng `balance_deeper()`.
- **`balance_nonroot()`**: dồn trái, rồi chỉnh từng cặp từ phải sang trái. Thêm page chỉ khi ba page không chứa nổi mọi cell. Ở index B-tree và page nhánh, khoá chia cũng vào mảng cell và được chọn lại.
- **Độ đầy page lá**: rowid tăng dần 99.4%, khoá ngẫu nhiên khoảng 89%, khoá tăng dần vào index B-tree 87.9%, `CREATE INDEX` 99.4%, rowid giảm dần 51.2%.
- **Nạp dữ liệu trước, tạo index sau**: nhanh hơn khoảng 5 lần với 1 triệu khoá ngẫu nhiên.
- **Xoá** chỉ cân bằng khi page còn dưới một phần ba đầy. Ghi đè làm row ngắn đi thì không cân bằng. Với `auto_vacuum` mặc định, page giải phóng vào freelist và file không nhỏ lại.
- **Lúc đọc** SQLite chỉ kiểm flag, số cell, loại page con và page gốc, và độ sâu của đường đi xuống. Chỗ trống của page chỉ được kiểm trước khi ghi. Thứ tự khoá chỉ được kiểm bởi `PRAGMA integrity_check`.

## 13. Nguồn tham khảo

- SQLite, *Database File Format*, truy cập 2026-12-08, mục 1.3 về file header, mục 1.6 về B-tree page, cell và varint, mục 2.2 tới 2.5 về thứ tự record và cách lưu bảng, bảng `WITHOUT ROWID` và index. [sqlite.org](https://www.sqlite.org/fileformat2.html)
- SQLite, *CREATE TABLE*, truy cập 2026-12-08, mục ROWIDs and the INTEGER PRIMARY KEY. [sqlite.org](https://www.sqlite.org/lang_createtable.html#rowids_and_the_integer_primary_key)
- SQLite, *Clustered Indexes and the WITHOUT ROWID Optimization*, truy cập 2026-12-08, mục When to use WITHOUT ROWID. [sqlite.org](https://www.sqlite.org/withoutrowid.html#when_to_use_without_rowid)
- SQLite, *The SQLite Query Optimizer Overview*, truy cập 2026-12-08, mục The Skip-Scan Optimization. [sqlite.org](https://www.sqlite.org/optoverview.html#the_skip_scan_optimization)
- SQLite, *The DBSTAT Virtual Table*, truy cập 2026-12-08, về các cột `path`, `pagetype`, `ncell`, `payload` và `unused`. [sqlite.org](https://www.sqlite.org/dbstat.html)
- SQLite, *Pragma statements supported by SQLite*, truy cập 2026-12-08, các mục `integrity_check` và `cell_size_check`. [sqlite.org](https://www.sqlite.org/pragma.html)
- SQLite, *The SQLite Bytecode Engine*, truy cập 2026-12-08, các lệnh `SeekGE`, `IdxGT`, `DeferredSeek` và `Next`. [sqlite.org](https://www.sqlite.org/opcode.html)
- SQLite 3.53.4, 2026-07-24, mã nguồn tại tag `version-3.53.4`:
  - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c): tìm kiếm, chèn, cân bằng, xoá và `integrity_check`.
  - [`btreeInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h): flag page và `MX_CELL`.
  - [`vdbe.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c): `SeekGE`, `Column`, `IdxInsert`, `NewRowid` và bộ đếm của `Next`.
  - [`vdbeaux.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c): phép so record.
  - [`build.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c): cờ bulk load, row giữ chỗ trong `sqlite_schema` và cột của index trên bảng `WITHOUT ROWID`.
  - [`insert.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/insert.c) và [`vacuum.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vacuum.c): xfer optimization và `VACUUM`.
  - [`delete.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/delete.c): `DELETE` không có `WHERE`.
  - [`expr.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/expr.c): cây tạm của `IN (...)`.
  - [`pragma.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pragma.c): phần kiểm index và primary key của `integrity_check`.
  - [`where.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c) và [`wherecode.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/wherecode.c): vòng lặp một row.
  - [`sqliteInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h): `SQLITE_DEFAULT_MMAP_SIZE`.
  - [`pcache1.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/pcache1.c): page pinned.
  - [`dbstat.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/dbstat.c): cột `unused`.
  - [`shell.c.in`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/shell.c.in): các lần CLI mở file lúc khởi động.
- R. Bayer, E. McCreight, *Organization and maintenance of large ordered indexes*, Acta Informatica 1(3), trang 173-189, 1972, bài báo gốc về B-tree. [doi.org](https://doi.org/10.1007/BF00288683)
- MDD, `mdd-drive-backend` commit `870dd727`, 2026-10-19, `database/database.cpp` và `database/database.h`, phần hash cache. Bản chép nguyên văn nằm trong [`../storage/code/mdd/`](../storage/code/mdd/).
