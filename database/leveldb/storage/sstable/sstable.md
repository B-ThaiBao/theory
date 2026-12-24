# SSTable (Sorted String Table)

> Note này đọc sau [storage.md](../storage.md), note về cách LevelDB đặt dữ liệu lên đĩa, sau [lsm.md](../../lsm/lsm.md), note về cấu trúc LSM-tree của LevelDB, và sau [memtable.md](../memtable/memtable.md). Cần nắm trước varint và số fixed-width ([storage.md mục 4.1](../storage.md#41-fixed-width-và-varint)), internal key và thứ tự của nó ([storage.md mục 4.2](../storage.md#42-internal-key) và [4.3](../storage.md#43-thứ-tự-của-internal-key)), và lần flush ghi memtable thành table ([lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)). Ở đây là định dạng file table của LevelDB 1.23 tới từng byte: data block, index block, filter block, metaindex block và footer. Note cũng đi qua cách `TableBuilder` ghi một table, cách `Table` đọc lại nó, và hai cache phía trên: table cache và block cache. Lý thuyết Bloom filter nói chung chỉ có công thức cần dùng, phần còn lại sẽ viết ở `ds/bloom-filter/`. Thuật toán CRC32C nằm ở [storage.md mục 5.2](../storage.md#52-ghi-log-và-chèn-memtable).
>
> Điều đáng ngạc nhiên nhất: mỗi block có CRC32C, nhưng mặc định không ai kiểm CRC của data block khi đọc. Lật một byte của value thì `Get` trả giá trị sai mà không báo lỗi, kể cả khi bật `paranoid_checks`. Khi `paranoid_checks` tắt, như mặc định, compaction sau đó còn chép giá trị sai sang file mới, kèm CRC mới hợp lệ (mục 5.2). Thêm nữa, block cache 8 MiB mặc định không giữ block không nén nào đọc qua mmap. Trên Linux 64 bit, LevelDB mặc định đọc tới 1000 file table cùng lúc qua mmap (mục 10.3).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, g++ 11.4, cmake 3.25.2, Python 3.10 và glibc 2.35. LevelDB là source ở tag `1.23`, build bằng cmake bản Release, tắt test và benchmark, không có thư viện crc32c (lệnh build ở mục 2). Mỗi mục chạy lab trong một thư mục riêng; mục 2 và 3 dùng chung một thư mục, mục 7 và 8 cũng vậy. Thư mục đó chứa source `leveldb-1.23/` với thư mục build cmake `leveldb-1.23/build/`, và lệnh build trong các khối Output dùng đường dẫn tương đối tới đó. Mục 4.2 và mục 9 dùng thêm bản Debug để thấy `assert`, build từ cùng source vào thư mục `dbg/` (lệnh ở mục 4.2). Mục 5 và mục 10.3 dùng thêm bản build có snappy 1.1.10, trong thư mục con `snappy/` (lệnh ở mục 5.1). Riêng mục 5 đặt bản Release trong thư mục con `plain/`, cạnh `snappy/`. Lab chỉ đếm byte, lần đọc và lần so sánh, không đo thời gian. Mọi lab chạy 5 lần cho cùng một output.

## 1. Ý chính cần nắm

> **Table là file bất biến chứa các entry đã sắp theo internal key, chia thành các data block cỡ 4 KiB.** Cuối file có index block, mỗi data block một entry, và footer 48 byte trỏ tới index block. Tra một key đọc nhiều nhất một data block: tìm trong index đã giữ trong bộ nhớ, hỏi Bloom filter nếu có, rồi tìm trong block đó. Mỗi block có 5 byte trailer: một byte cho biết block có nén không, và CRC32C. CRC chỉ được kiểm khi bật `verify_checksums` hay `paranoid_checks`, tuỳ loại block, và mặc định cả hai đều tắt.

- **Là gì:** file `<số>.ldb` trong thư mục database. Tên SSTable (Sorted String Table) đến từ Bigtable. Header của LevelDB định nghĩa: "A Table is a sorted map from strings to strings. Tables are immutable and persistent." ([`include/leveldb/table.h` dòng 23-25](https://github.com/google/leveldb/blob/1.23/include/leveldb/table.h#L23-L25)). File gồm các data block, rồi filter block nếu có `filter_policy`, metaindex block, index block và footer (mục 2).
- **Để làm gì:** giữ dữ liệu lâu dài sau khi dữ liệu rời memtable. Flush ghi một memtable thành một table ([lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)), compaction gộp nhiều table thành table mới ([lsm.md mục 7](../../lsm/lsm.md#7-compaction)). Table không bị sửa sau khi ghi xong. Cùng header nói nhiều thread đọc chung một `Table` mà không cần đồng bộ thêm.
- **Vì sao chia block:** đọc, nén, kiểm CRC và cache đều theo từng block, nên tra một key không phải đọc hay giải nén cả file. Bigtable nêu đúng lý do này cho việc nén từng block: "small portions of an SSTable can be read without decompressing the entire file" ([Chang và cộng sự, 2006](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data), mục 6). Trong block, mỗi key chỉ ghi phần khác key đứng trước, và cứ 16 entry có một restart point để tìm nhị phân (mục 4).
- **Kiểm lỗi:** mặc định không kiểm CRC nào. Data block, index, filter hay thứ tự key hỏng đều có thể cho kết quả sai mà không báo lỗi (mục 5.2, 6, 7.1, 8, 9).
- **Hai cache:** table cache giữ table đang mở cùng index và filter của nó, đếm theo số table. Block cache giữ data block, đếm theo byte (mục 10.3).

## 2. Bố cục file

> **Table là các block nối nhau, và bên đọc đi từ cuối file lên.** 48 byte cuối là footer, trỏ tới index block và metaindex block. Index block trỏ tới từng data block, metaindex block trỏ tới filter block. Đầu file không có header: muốn đọc table phải biết cỡ file để tìm footer.

Thứ tự các vùng theo [`doc/table_format.md` dòng 4-15](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L4-L15): các data block, các meta block, metaindex block, index block, rồi footer. LevelDB 1.23 chỉ ghi một loại meta block là filter block, và chỉ khi `Options::filter_policy` khác null ([`table/table_builder.cc` dòng 206-210](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L206-L210)). Các loại meta block khác mới là dự định: dòng 224 của file đó chỉ là một TODO.

Vị trí một block được ghi bằng một handle, tức cặp (offset, size) mã hoá thành hai varint (mục 3). Mỗi block được theo sau bởi 5 byte trailer: một byte type cho biết block có nén không, và 4 byte CRC32C (mục 5). Size trong handle chưa tính trailer, nên block có handle (offset, size) chiếm `size + 5` byte trong file. Footer không có trailer.

Hình dưới vẽ table 11647 byte tạo ở cuối mục này, theo đúng offset trong file. Mũi tên là các handle: index block trỏ tới ba data block, metaindex trỏ tới filter block, footer trỏ tới metaindex và index.

<p align="center">
  <img src="images/table_layout.svg" alt="Bố cục table 11647 byte: ba data block, filter block, metaindex block, index block và footer, cùng các handle trỏ giữa chúng">
</p>

Bảng dưới tóm tắt năm loại vùng. Cột "Ghi trong" là hàm của `TableBuilder` ghi vùng đó ra file.

<div align="center">

| Vùng | Số lượng | Ghi trong | Được trỏ bởi | Nội dung |
|:---|:---|:---|:---|:---|
| Data block | một hay nhiều | `Flush`, block cuối trong `Finish` | Index block | Các entry key và value đã sắp xếp (mục 4) |
| Filter block | 0 hay 1 | `Finish` | Metaindex block | Bloom filter cho từng khoảng 2 KiB offset data (mục 7) |
| Metaindex block | 1 | `Finish` | Footer | Tên filter và handle của filter block (mục 8) |
| Index block | 1 | `Finish` | Footer | Separator key và handle của từng data block (mục 6) |
| Footer | 1, đúng 48 byte | `Finish` | Không ai, nằm ở 48 byte cuối | Handle của metaindex và index, magic number (mục 3) |

</div>

`TableBuilder` ghi một data block ra file ngay khi block đủ lớn, trong `Flush` ([`table/table_builder.cc` dòng 125-139](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L125-L139)). Mọi phần còn lại chỉ được ghi trong `Finish` ([dòng 198-253](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L198-L253)): data block cuối, filter block, metaindex, index và footer.

Các lab của note dùng LevelDB bản Release, build bằng hai lệnh dưới đây trong thư mục lab chứa source `leveldb-1.23/`. Lệnh `g++` trong các khối Output link thư viện `leveldb-1.23/build/libleveldb.a` mà hai lệnh này tạo ra.

```bash
cmake -S leveldb-1.23 -B leveldb-1.23/build -DCMAKE_BUILD_TYPE=Release -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF
cmake --build leveldb-1.23/build -j8
```

Chương trình dưới đây tạo một database mới, `Put` các key ở dòng lệnh với value `v`, rồi flush memtable thành một table bằng `DBImpl::TEST_CompactMemTable()` ([`db/db_impl.cc` dòng 638-651](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L638-L651)). Database đặt `kNoCompression` và không có filter, nên byte trong file là byte gốc. Lần chạy thứ hai ghi hai key khác vào `db2`.

<details>
<summary>Code</summary>

```cpp
// Create a fresh database, Put the given keys (sequence 1, 2, ...), flush
// the memtable into one table file, and print the table name and size.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     tiny_table.cpp leveldb-1.23/build/libleveldb.a -o tiny_table
//   rm -rf db db2 && ./tiny_table db c00 c09 && ./tiny_table db2 c05 c15
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s dir key...\n", argv[0]);
    return 2;
  }
  std::string dir = argv[1];
  leveldb::Options options;
  options.create_if_missing = true;
  options.error_if_exists = true;
  options.compression = leveldb::kNoCompression;  // no filter_policy
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  for (int i = 2; i < argc; i++) {
    s = db->Put(leveldb::WriteOptions(), argv[i], "v");
    if (!s.ok()) std::printf("put: %s\n", s.ToString().c_str());
  }
  // Flush the memtable into a table file
  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("flush: %s\n", s.ToString().c_str());
  delete db;

  leveldb::Env* env = leveldb::Env::Default();
  std::vector<std::string> names;
  env->GetChildren(dir, &names);
  std::sort(names.begin(), names.end());
  for (const std::string& name : names) {
    if (name.size() < 4 || name.compare(name.size() - 4, 4, ".ldb") != 0) continue;
    uint64_t size = 0;
    env->GetFileSize(dir + "/" + name, &size);
    std::printf("%s/%s %llu bytes\n", dir.c_str(), name.c_str(),
                static_cast<unsigned long long>(size));
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  tiny_table.cpp leveldb-1.23/build/libleveldb.a -o tiny_table
rm -rf db db2 && ./tiny_table db c00 c09 && ./tiny_table db2 c05 c15
# -> flush: OK
# -> db/000005.ldb 129 bytes
# -> flush: OK
# -> db2/000005.ldb 130 bytes
xxd -g1 db/000005.ldb
# -> 00000000: 00 0b 01 63 30 30 01 01 00 00 00 00 00 00 76 02  ...c00........v.
# -> 00000010: 09 01 39 01 02 00 00 00 00 00 00 76 00 00 00 00  ..9........v....
# -> 00000020: 01 00 00 00 00 f9 a3 66 40 00 00 00 00 01 00 00  .......f@.......
# -> 00000030: 00 00 c0 f2 a1 b0 00 09 02 64 01 ff ff ff ff ff  .........d......
# -> 00000040: ff ff 00 24 00 00 00 00 01 00 00 00 00 53 1d 17  ...$.........S..
# -> 00000050: 49 29 08 36 16 00 00 00 00 00 00 00 00 00 00 00  I).6............
# -> 00000060: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  ................
# -> 00000070: 00 00 00 00 00 00 00 00 00 57 fb 80 8b 24 75 47  .........W...$uG
# -> 00000080: db                                               .
```

</details>

Table hai entry dài 129 byte và có đủ bốn vùng bắt buộc. Bảng dưới đánh dấu ranh giới các vùng trên dãy byte `xxd` ở trên. Từng trường bên trong được giải ở mục 3 (footer), mục 4.1 (entry), mục 5 (trailer), mục 6 (index) và mục 8 (metaindex).

<div align="center">

| Offset | Cỡ nội dung (byte) | Trailer (byte) | Vùng | Nội dung |
|---:|---:|---:|:---|:---|
| 0 | 36 | 5 | Data block | Entry `c00` và `c09`, mảng restart |
| 41 | 8 | 5 | Metaindex block | Không có entry, vì không có filter |
| 54 | 22 | 5 | Index block | Một entry: key `d`, handle (0, 36) |
| 81 | 48 | 0 | Footer | Handle (41, 8) của metaindex, handle (54, 22) của index, magic |

</div>

Đọc output:

- **`db/000005.ldb 129 bytes`:** 129 = (36 + 5) + (8 + 5) + (22 + 5) + 48. Các vùng nối nhau không hở. Số 5 trong tên file là số database cấp cho table này từ bộ đếm chung với log và MANIFEST ([storage.md mục 3.1](../storage.md#31-tên-file-và-số-file)).
- **Data block 36 byte:** hai entry 15 và 13 byte, rồi 8 byte mảng restart. Entry thứ hai ngắn hơn vì chỉ ghi phần key khác key trước (mục 4.1).
- **Metaindex 8 byte:** block không có entry vẫn có mảng restart `[0]` và số restart 1 (mục 8).
- **`db2/000005.ldb 130 bytes`:** `c05` và `c15` chỉ chung một byte đầu, còn `c00` và `c09` chung hai byte. Data block dài thêm 1 byte và mọi vùng sau lùi 1 byte.

Các phép tính ở trên:

```bash
python3 -I - <<'PY'
# tiny table c00/c09: block sizes from the entry format, then region ends
e1 = 3 + 11 + 1        # 3 one-byte varints, key "c00"+8-byte tag, value "v"
e2 = 3 + 9 + 1         # shared 2 ("c0"), non_shared "9"+tag, value "v"
data = e1 + e2 + 4 + 4 # one restart offset + num_restarts
meta = 0 + 4 + 4       # no entry, restart array [0], num_restarts 1
idx = (3 + 9 + 2) + 4 + 4  # key "d"+tag, value handle varints (0, 36)
print("entry1", e1, "entry2", e2, "data", data, "metaindex", meta, "index", idx)
ends = []
off = 0
for size in (data, meta, idx):
    off += size + 5
    ends.append(off)
print("ends with trailer", ends, "file", off + 48)
print("db2: entry2 shared 1 ('c'), data", e1 + (3 + 10 + 1) + 8, "file", off + 1 + 48)
print("kMaxSequenceNumber", (1 << 56) - 1)
PY
# -> entry1 15 entry2 13 data 36 metaindex 8 index 22
# -> ends with trailer [41, 54, 81] file 129
# -> db2: entry2 shared 1 ('c'), data 37 file 130
# -> kMaxSequenceNumber 72057594037927935
```

Script dưới đây tính lại CRC32C của data block từ 37 byte đầu file, tức 36 byte nội dung cộng byte type, và ra đúng 4 byte lưu ở offset 37. Mục 5.2 giải thích phép tính đó.

<details>
<summary>Code</summary>

```python
# tiny_crc.py: recompute the trailer of the c00/c09 data block in
# db/000005.ldb: masked CRC32C over the 36 content bytes + the type byte,
# printed next to the 4 bytes stored after the type byte.
# Run: python3 -I tiny_crc.py
f = open("db/000005.ldb", "rb").read()
t = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0x82f63b78 if c & 1 else c >> 1
    t.append(c)
def crc32c(b):
    c = 0xffffffff
    for x in b:
        c = t[(c ^ x) & 0xff] ^ (c >> 8)
    return c ^ 0xffffffff
print("crc32c('123456789') = %#010x" % crc32c(b"123456789"))
crc = crc32c(f[0:37])
masked = (((crc >> 15) | (crc << 17)) + 0xa282ead8) & 0xffffffff
print("crc = %#010x  masked = %#010x  little-endian = %s  stored = %s" % (
    crc, masked, masked.to_bytes(4, "little").hex(" "), f[37:41].hex(" ")))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I tiny_crc.py
# -> crc32c('123456789') = 0xe3069283
# -> crc = 0xdc90cef1  masked = 0x4066a3f9  little-endian = f9 a3 66 40  stored = f9 a3 66 40
```

</details>

Bộ parse độc lập dưới đây đọc table chỉ dựa vào định dạng. Nó đọc theo đúng thứ tự bên đọc của LevelDB: footer, index block, từng data block, rồi metaindex và filter block. Nó kiểm các vùng nối nhau không hở và tổng bằng cỡ file, kiểm CRC từng block, và in entry theo định dạng của `leveldbutil dump` để so từng dòng. Script không giải nén: gặp block có type khác 0 thì dừng.

<details>
<summary>Code</summary>

```python
# sst_parse.py: parse a LevelDB 1.23 table file without LevelDB code.
# Run: python3 -I sst_parse.py --map FILE   (region map, checks sizes and CRCs)
#      python3 -I sst_parse.py --dump FILE  (entries in leveldbutil dump format)
import struct
import sys

MAGIC = 0xdb4775248b80fb57
FOOTER_LEN = 48          # 2 handles x 20 bytes max + 8 bytes magic
TRAILER_LEN = 5          # 1 byte type + 4 bytes masked crc32c

# CRC32C (Castagnoli), reflected polynomial 0x82f63b78
CRC_TABLE = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0x82f63b78 if c & 1 else c >> 1
    CRC_TABLE.append(c)

def crc32c(data):
    c = 0xffffffff
    for b in data:
        c = CRC_TABLE[(c ^ b) & 0xff] ^ (c >> 8)
    return c ^ 0xffffffff

def mask(crc):
    # rotate right by 15 bits, then add a constant, modulo 2^32
    return (((crc >> 15) | (crc << 17)) + 0xa282ead8) & 0xffffffff

assert crc32c(b"123456789") == 0xe3069283

def varint(buf, pos):
    # returns (value, new_pos); same encoding for varint32 and varint64
    val = shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7f) << shift
        if b < 0x80:
            return val, pos
        shift += 7

def read_block(f, off, size):
    blk = f[off:off + size + TRAILER_LEN]
    if len(blk) != size + TRAILER_LEN:
        sys.exit("block (%d,%d) + trailer runs past end of file (%d bytes)"
                 % (off, size, len(f)))
    data, btype = blk[:size], blk[size]
    if btype != 0:
        sys.exit("block at %d: type %d, only 0 (no compression) is parsed"
                 % (off, btype))
    stored = struct.unpack_from("<I", blk, size + 1)[0]
    return data, btype, mask(crc32c(blk[:size + 1])) == stored

def block_entries(data):
    # entry: shared varint32, non_shared varint32, value_length varint32,
    # key delta, value; then restart array fixed32[n], num_restarts fixed32
    n = struct.unpack_from("<I", data, len(data) - 4)[0]
    end = len(data) - 4 * (n + 1)
    pos, key, out = 0, b"", []
    while pos < end:
        shared, pos = varint(data, pos)
        non_shared, pos = varint(data, pos)
        vlen, pos = varint(data, pos)
        key = key[:shared] + data[pos:pos + non_shared]
        pos += non_shared
        out.append((key, data[pos:pos + vlen]))
        pos += vlen
    return out

def handle(buf, pos=0):
    off, pos = varint(buf, pos)
    size, pos = varint(buf, pos)
    return off, size, pos

def esc(b):
    return "".join(chr(c) if 0x20 <= c <= 0x7e else "\\x%02x" % c for c in b)

def ikey(k):
    # internal key = user key + fixed64 (sequence << 8 | type)
    tag = struct.unpack_from("<Q", k, len(k) - 8)[0]
    return k[:-8], tag >> 8, tag & 0xff

def parse(path):
    f = open(path, "rb").read()
    if len(f) < FOOTER_LEN:
        sys.exit("file too short: %d bytes" % len(f))
    foot = f[-FOOTER_LEN:]
    if struct.unpack_from("<Q", foot, 40)[0] != MAGIC:
        sys.exit("bad magic number")
    meta_off, meta_size, pos = handle(foot)
    idx_off, idx_size, pos = handle(foot, pos)
    regions = []  # (name, offset, size, type, crc_ok, entries)
    idx, t, ok = read_block(f, idx_off, idx_size)
    idx_entries = block_entries(idx)
    for i, (_, h) in enumerate(idx_entries):
        off, size, _ = handle(h)
        data, t2, ok2 = read_block(f, off, size)
        regions.append(("data[%d]" % i, off, size, t2, ok2, block_entries(data)))
    meta, t3, ok3 = read_block(f, meta_off, meta_size)
    meta_entries = block_entries(meta)
    for name, h in meta_entries:
        off, size, _ = handle(h)
        data, t4, ok4 = read_block(f, off, size)
        regions.append((esc(name), off, size, t4, ok4, None))
    regions.append(("metaindex", meta_off, meta_size, t3, ok3, meta_entries))
    regions.append(("index", idx_off, idx_size, t, ok, idx_entries))
    return f, sorted(regions, key=lambda r: r[1]), (meta_off, meta_size, idx_off, idx_size)

def show_key(k):
    user, seq, typ = ikey(k)
    return "'%s' @ %d : %d" % (esc(user), seq, typ)

def print_map(path):
    f, regions, (mo, ms, io, isz) = parse(path)
    pos = 0
    for name, off, size, t, ok, ents in regions:
        gap = "" if off == pos else " GAP"
        line = "%-34s off=%-6d size=%-5d end=%-6d type=%d crc=%s%s" % (
            name, off, size, off + size + TRAILER_LEN, t, "ok" if ok else "BAD", gap)
        if name.startswith("data") and ents:
            line += " entries=%d first=%s last=%s" % (
                len(ents), esc(ikey(ents[0][0])[0]), esc(ikey(ents[-1][0])[0]))
        elif ents is not None:
            line += " entries=%d" % len(ents)
        print(line)
        pos = off + size + TRAILER_LEN
    print("%-34s off=%-6d size=%-5d end=%-6d metaindex=(%d,%d) index=(%d,%d) magic=ok" % (
        "footer", pos, FOOTER_LEN, pos + FOOTER_LEN, mo, ms, io, isz))
    total = pos + FOOTER_LEN
    print("sum of regions=%d file size=%d %s" % (
        total, len(f), "equal" if total == len(f) else "DIFFERENT"))
    for name, off, size, t, ok, ents in regions:
        if name in ("metaindex", "index"):
            for k, v in ents:
                ho, hs, _ = handle(v)
                key = show_key(k) if name == "index" else "'%s'" % esc(k)
                print("  %s entry: %s => handle(%d,%d)" % (name, key, ho, hs))

def print_dump(path):
    _, regions, _ = parse(path)
    for name, _, _, _, _, ents in regions:
        if not name.startswith("data"):
            continue
        for k, v in ents:
            user, seq, typ = ikey(k)
            kind = {0: "del", 1: "val"}.get(typ, str(typ))
            print("'%s' @ %d : %s => '%s'" % (esc(user), seq, kind, esc(v)))

if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("--map", "--dump"):
        sys.exit("usage: sst_parse.py --map|--dump FILE")
    (print_map if sys.argv[1] == "--map" else print_dump)(sys.argv[2])
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I sst_parse.py --map db/000005.ldb
# -> data[0]                            off=0      size=36    end=41     type=0 crc=ok entries=2 first=c00 last=c09
# -> metaindex                          off=41     size=8     end=54     type=0 crc=ok entries=0
# -> index                              off=54     size=22    end=81     type=0 crc=ok entries=1
# -> footer                             off=81     size=48    end=129    metaindex=(41,8) index=(54,22) magic=ok
# -> sum of regions=129 file size=129 equal
# ->   index entry: 'd' @ 72057594037927935 : 1 => handle(0,36)
python3 -I sst_parse.py --map db2/000005.ldb
# -> data[0]                            off=0      size=37    end=42     type=0 crc=ok entries=2 first=c05 last=c15
# -> metaindex                          off=42     size=8     end=55     type=0 crc=ok entries=0
# -> index                              off=55     size=22    end=82     type=0 crc=ok entries=1
# -> footer                             off=82     size=48    end=130    metaindex=(42,8) index=(55,22) magic=ok
# -> sum of regions=130 file size=130 equal
# ->   index entry: 'd' @ 72057594037927935 : 1 => handle(0,37)
for d in db db2; do python3 -I sst_parse.py --dump $d/000005.ldb > $d.parse.txt; leveldb-1.23/build/leveldbutil dump $d/000005.ldb > $d.util.txt; cat $d.util.txt; diff $d.parse.txt $d.util.txt && echo "$d: no difference"; done
# -> 'c00' @ 1 : val => 'v'
# -> 'c09' @ 2 : val => 'v'
# -> db: no difference
# -> 'c05' @ 1 : val => 'v'
# -> 'c15' @ 2 : val => 'v'
# -> db2: no difference
```

</details>

Đọc output:

- **Thứ tự đọc** của script giống `Table::Open`: đọc 48 byte cuối, kiểm magic, giải hai handle, rồi đọc index block ([`table/table.cc` dòng 38-80](https://github.com/google/leveldb/blob/1.23/table/table.cc#L38-L80)). Sau đó script đi theo từng handle trong index, như iterator của table ([dòng 208-212](https://github.com/google/leveldb/blob/1.23/table/table.cc#L208-L212)). Metaindex được đọc riêng như `Table::ReadMeta` ([dòng 82-109](https://github.com/google/leveldb/blob/1.23/table/table.cc#L82-L109)).
- **Cột `off`, `size`** lấy từ handle. `end = off + size + 5` là offset kết thúc kể cả trailer. `type=0` là byte ngay sau nội dung block. `crc=ok` nghĩa là CRC tính lại, sau khi mask, khớp với 4 byte lưu trong trailer.
- **`sum of regions=129 file size=129 equal`:** footer bắt đầu đúng ở `end` của index block, và kết thúc đúng ở cuối file. Không dòng nào có chữ `GAP`.
- **`index entry: 'd' @ 72057594037927935 : 1 => handle(0,36)`:** key của index entry là internal key gồm user key `d`, sequence $2^{56} - 1$ và type 1. Mục 6 giải thích vì sao key là `d` chứ không phải `c09`.
- **Dòng `'c00' @ 1 : val => 'v'`** là định dạng của `DumpTable`: user key, sequence, `val` hay `del`, rồi value ([`db/dumpfile.cc` dòng 183-198](https://github.com/google/leveldb/blob/1.23/db/dumpfile.cc#L183-L198)). `diff` không in gì, nên script và `leveldbutil` cho ra cùng các entry.

Chương trình dưới đây tạo table có đủ năm loại vùng: 100 key `key000` tới `key099`, value 100 byte là một chữ cái lặp lại, và Bloom filter 10 bit mỗi key. Table này là table vẽ ở hình đầu mục.

<details>
<summary>Code</summary>

```cpp
// Create database db3 with a Bloom filter (10 bits per key), Put 100 keys
// key000..key099 with deterministic 100-byte values, flush the memtable into
// one table file, and print the table name and size. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     medium_table.cpp leveldb-1.23/build/libleveldb.a -o medium_table
//   rm -rf db3 && ./medium_table
#include <cstdio>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"

int main() {
  const std::string dir = "db3";
  const leveldb::FilterPolicy* policy = leveldb::NewBloomFilterPolicy(10);
  leveldb::Options options;
  options.create_if_missing = true;
  options.error_if_exists = true;
  options.compression = leveldb::kNoCompression;
  options.filter_policy = policy;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  for (int i = 0; i < 100; i++) {
    char key[16];
    std::snprintf(key, sizeof(key), "key%03d", i);
    // value: one letter repeated 100 times, letter = 'a' + i % 26
    std::string value(100, static_cast<char>('a' + i % 26));
    s = db->Put(leveldb::WriteOptions(), key, value);
    if (!s.ok()) std::printf("put: %s\n", s.ToString().c_str());
  }
  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("flush: %s\n", s.ToString().c_str());
  delete db;
  delete policy;

  leveldb::Env* env = leveldb::Env::Default();
  std::vector<std::string> names;
  env->GetChildren(dir, &names);
  for (const std::string& name : names) {
    if (name.size() < 4 || name.compare(name.size() - 4, 4, ".ldb") != 0) continue;
    uint64_t size = 0;
    env->GetFileSize(dir + "/" + name, &size);
    std::printf("%s/%s %llu bytes\n", dir.c_str(), name.c_str(),
                static_cast<unsigned long long>(size));
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  medium_table.cpp leveldb-1.23/build/libleveldb.a -o medium_table
rm -rf db3 && ./medium_table
# -> flush: OK
# -> db3/000005.ldb 11647 bytes
python3 -I sst_parse.py --map db3/000005.ldb
# -> data[0]                            off=0      size=4178  end=4183   type=0 crc=ok entries=37 first=key000 last=key036
# -> data[1]                            off=4183   size=4179  end=8367   type=0 crc=ok entries=37 first=key037 last=key073
# -> data[2]                            off=8367   size=2935  end=11307  type=0 crc=ok entries=26 first=key074 last=key099
# -> filter.leveldb.BuiltinBloomFilter2 off=11307  size=155   end=11467  type=0 crc=ok
# -> metaindex                          off=11467  size=49    end=11521  type=0 crc=ok entries=1
# -> index                              off=11521  size=73    end=11599  type=0 crc=ok entries=3
# -> footer                             off=11599  size=48    end=11647  metaindex=(11467,49) index=(11521,73) magic=ok
# -> sum of regions=11647 file size=11647 equal
# ->   metaindex entry: 'filter.leveldb.BuiltinBloomFilter2' => handle(11307,155)
# ->   index entry: 'key036' @ 37 : 1 => handle(0,4178)
# ->   index entry: 'key073' @ 74 : 1 => handle(4183,4179)
# ->   index entry: 'l' @ 72057594037927935 : 1 => handle(8367,2935)
python3 -I sst_parse.py --dump db3/000005.ldb > db3.parse.txt; leveldb-1.23/build/leveldbutil dump db3/000005.ldb > db3.util.txt; diff db3.parse.txt db3.util.txt && echo "db3: no difference, $(wc -l < db3.util.txt) lines"
# -> db3: no difference, 100 lines
sed -n '1p;37,38p;74,75p;100p' db3.util.txt | cut -c1-40
# -> 'key000' @ 1 : val => 'aaaaaaaaaaaaaaaaa
# -> 'key036' @ 37 : val => 'kkkkkkkkkkkkkkkk
# -> 'key037' @ 38 : val => 'llllllllllllllll
# -> 'key073' @ 74 : val => 'vvvvvvvvvvvvvvvv
# -> 'key074' @ 75 : val => 'wwwwwwwwwwwwwwww
# -> 'key099' @ 100 : val => 'vvvvvvvvvvvvvvv
```

</details>

Bảng dưới là bản đồ của table 11647 byte, lấy từ output `--map` ở trên. Cột "Kết thúc" tính cả trailer 5 byte.

<div align="center">

| Vùng | Bắt đầu | Cỡ nội dung (byte) | Kết thúc | Số entry | Key đầu | Key cuối |
|:---|---:|---:|---:|---:|:---|:---|
| Data block 0 | 0 | 4178 | 4183 | 37 | `key000` | `key036` |
| Data block 1 | 4183 | 4179 | 8367 | 37 | `key037` | `key073` |
| Data block 2 | 8367 | 2935 | 11307 | 26 | `key074` | `key099` |
| Filter block | 11307 | 155 | 11467 | | | |
| Metaindex block | 11467 | 49 | 11521 | 1 | `filter.leveldb.BuiltinBloomFilter2` | |
| Index block | 11521 | 73 | 11599 | 3 | `key036` @ 37 | `l` @ $2^{56} - 1$ |
| Footer | 11599 | 48 | 11647 | | | |

</div>

Đọc output:

- **Thứ tự vùng** là thứ tự ghi trong `Finish`: data block cuối, filter block, metaindex, index, footer. Filter block có type 0 dù database bật nén hay không: `Finish` ghi nó bằng `WriteRawBlock(..., kNoCompression, ...)` ([`table/table_builder.cc` dòng 207-209](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L207-L209)). Câu "Each meta block is again formatted using `block_builder.cc` and then optionally compressed" ở [`doc/table_format.md` dòng 32-35](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L32-L35) không đúng với filter block: nó không qua `BlockBuilder` và không bao giờ bị nén.
- **Ba data block 37, 37 và 26 entry, hai block đầu dài hơn 4096 byte:** `Add` thêm entry trước rồi mới so cỡ ước lượng với `block_size` = 4096. Entry làm vượt ngưỡng vẫn nằm trong block cũ (mục 4.4).
- **4178 và 4179:** block 1 có bốn key tận cùng bằng `0` không nằm ở restart point (`key040`, `key050`, `key060`, `key070`), block 0 chỉ có ba (`key010`, `key020`, `key030`). Mỗi key như vậy chỉ chung 4 byte với key trước thay vì 5, nên entry dài thêm 1 byte (mục 4.1).
- **Filter block 155 byte, metaindex 49 byte, index 73 byte:** mục 7.1, 8 và 6 lần lượt giải thích các cỡ này.
- **`db3: no difference, 100 lines`:** bộ parse và `leveldbutil dump` cho cùng 100 entry. Dòng `sed` in entry đầu và cuối mỗi block. Value của `key036` là chữ `k` vì 36 mod 26 = 10.

Các phép tính ở trên:

```bash
python3 -I - <<'PY'
# Replay BlockBuilder::Add + TableBuilder::Add flush rule for key000..key099
import struct
def vlen(n):
    if n < 128:
        return 1
    if n < 16384:
        return 2
    return 3
keys = [b"key%03d" % i + struct.pack("<Q", ((i + 1) << 8) | 1) for i in range(100)]
blocks, buf, restarts, last, counter, est = [], 0, [0], b"", 0, 0
for i, k in enumerate(keys):
    shared = 0
    if counter < 16:
        while shared < min(len(last), len(k)) and last[shared] == k[shared]:
            shared += 1
    else:
        restarts.append(buf); counter = 0
    buf += vlen(shared) + vlen(len(k) - shared) + vlen(100) + len(k) - shared + 100
    last, counter = k, counter + 1
    prev, est = est if i else 0, buf + 4 * len(restarts) + 4
    if est >= 4096 or i == 99:
        blocks.append((i, est, len(restarts)))
        if i < 99:
            print("after key%03d: estimate %d < 4096; after key%03d: %d >= 4096 -> flush"
                  % (i - 1, prev, i, est))
        buf, restarts, last, counter = 0, [0], b"", 0
print("blocks (last key index, size, restarts):", blocks)
sizes = [b[1] for b in blocks]
offs = [0, sizes[0] + 5, sizes[0] + 5 + sizes[1] + 5]
print("data block offsets", offs, "end of data", offs[2] + sizes[2] + 5)
PY
python3 -I - <<'PY'
# entry size in block 0: restart entries, plain entries, entries at key0x0
print("restart entry", 3 + 14 + 100, "shared 5", 3 + 9 + 100, "shared 4", 3 + 10 + 100)
print("block 0 = 3 x 117 + 3 x 113 + 31 x 112 + 3 x 4 + 4 =",
      3 * 117 + 3 * 113 + 31 * 112 + 3 * 4 + 4)
# filter block: one filter per data block, filter index = block offset >> 11
for off in (4183, 8367):
    print("StartBlock(%d) -> filter index %d" % (off, off >> 11))
f = [(n * 10 + 7) // 8 + 1 for n in (37, 37, 26)]   # bytes + 1 byte k
print("filters", f, "sum", sum(f), "5 offsets", 5 * 4, "array offset 4, base_lg 1",
      "total", sum(f) + 5 * 4 + 4 + 1)
# metaindex: one entry "filter.leveldb.BuiltinBloomFilter2" -> handle(11307,155)
name = len("filter.leveldb.BuiltinBloomFilter2")
print("name", name, "metaindex", 3 + name + (2 + 2) + 4 + 4)
# index: restart interval 1, 3 entries
print("index", (3 + 14 + 1 + 2) + (3 + 14 + 2 + 2) + (3 + 9 + 2 + 2) + 3 * 4 + 4)
# region ends
e = 11307
for name, size in (("filter", 155), ("metaindex", 49), ("index", 73)):
    print(name, "start", e, "end", e + size + 5); e += size + 5
print("footer start", e, "end", e + 48)
print("letters", chr(ord('a') + 36 % 26), chr(ord('a') + 37 % 26),
      chr(ord('a') + 73 % 26), chr(ord('a') + 74 % 26), chr(ord('a') + 99 % 26))
PY
# -> after key035: estimate 4066 < 4096; after key036: 4178 >= 4096 -> flush
# -> after key072: estimate 4067 < 4096; after key073: 4179 >= 4096 -> flush
# -> blocks (last key index, size, restarts): [(36, 4178, 3), (73, 4179, 3), (99, 2935, 2)]
# -> data block offsets [0, 4183, 8367] end of data 11307
# -> restart entry 117 shared 5 112 shared 4 113
# -> block 0 = 3 x 117 + 3 x 113 + 31 x 112 + 3 x 4 + 4 = 4178
# -> StartBlock(4183) -> filter index 2
# -> StartBlock(8367) -> filter index 4
# -> filters [48, 48, 34] sum 130 5 offsets 20 array offset 4, base_lg 1 total 155
# -> name 34 metaindex 49
# -> index 73
# -> filter start 11307 end 11467
# -> metaindex start 11467 end 11521
# -> index start 11521 end 11599
# -> footer start 11599 end 11647
# -> letters k l v w v
```

Khối tính thứ nhất chạy lại quy tắc cắt block của `TableBuilder::Add` trên 100 key và ra đúng ba block 4178, 4179, 2935 byte. Khối thứ hai dựng lại cỡ entry, filter block, metaindex, index và offset từng vùng từ định dạng.

## 3. Block handle và footer

> **Footer luôn dài đúng 48 byte ở cuối file: hai block handle, byte 0 đệm cho đủ 40 byte, rồi 8 byte magic.** Bên đọc kiểm cỡ file trước, rồi magic, rồi mới giải hai handle. Bên đọc không so handle với cỡ file: handle trỏ ra ngoài file vẫn giải được, và lỗi chỉ xuất hiện khi đọc block đó.

`BlockHandle` là con trỏ tới một vùng trong file: offset của block và size của nội dung block ([`table/format.h` dòng 21-44](https://github.com/google/leveldb/blob/1.23/table/format.h#L21-L44)). `EncodeTo` ghi hai số đó thành hai varint64, offset trước ([`table/format.cc` dòng 15-21](https://github.com/google/leveldb/blob/1.23/table/format.cc#L15-L21)). Varint dùng 7 bit mỗi byte, bit cao báo còn byte sau ([storage.md mục 4.1](../storage.md#41-fixed-width-và-varint)). Một varint64 vì vậy dài 1 tới 10 byte, và handle dài tối đa 20 byte: `kMaxEncodedLength = 10 + 10` ([`table/format.h` dòng 26](https://github.com/google/leveldb/blob/1.23/table/format.h#L26)).

Footer chứa handle của metaindex block, handle của index block, và magic number ([`doc/table_format.md` dòng 46-53](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L46-L53)). Cỡ của nó là `kEncodedLength = 2 * BlockHandle::kMaxEncodedLength + 8` = 48 byte ([`table/format.h` dòng 50-53](https://github.com/google/leveldb/blob/1.23/table/format.h#L50-L53)). `Footer::EncodeTo` ghi hai handle, `resize` chuỗi tới 40 byte, rồi ghi magic bằng hai `PutFixed32`, nửa thấp trước ([`table/format.cc` dòng 31-40](https://github.com/google/leveldb/blob/1.23/table/format.cc#L31-L40)). Handle ngắn thì phần đệm dài ra, nên magic luôn nằm ở byte 40 tới 47 của footer.

Bảng dưới là các trường của footer và bước kiểm của bên đọc ở từng trường. $p$ và $q$ là độ dài đã mã hoá của hai handle, mỗi số từ 2 tới 20 byte.

<div align="center">

| Offset trong footer | Độ dài (byte) | Trường | Bên đọc kiểm | Lỗi khi sai |
|---:|---:|:---|:---|:---|
| (cả file) | | Cỡ file | Cỡ file ≥ 48 | `Corruption: file is too short to be an sstable` |
| 0 | $p$ | Handle của metaindex block | Giải được hai varint64 | `Corruption: bad block handle` |
| $p$ | $q$ | Handle của index block | Giải được hai varint64 | `Corruption: bad block handle` |
| $p + q$ | $40 - p - q$ | Đệm, byte 0 | Không kiểm | |
| 40 | 8 | Magic, fixed64 little-endian | Bằng `0xdb4775248b80fb57`, kiểm trước hai handle | `Corruption: not an sstable (bad magic number)` |

</div>

Thứ tự kiểm nằm ở `Table::Open` và `Footer::DecodeFrom`. `Table::Open` từ chối file ngắn hơn 48 byte trước khi đọc gì, rồi đọc 48 byte cuối file ([`table/table.cc` dòng 41-53](https://github.com/google/leveldb/blob/1.23/table/table.cc#L41-L53)). `DecodeFrom` so magic trước, rồi giải hai handle, rồi bỏ qua phần còn lại mà không kiểm byte đệm ([`table/format.cc` dòng 42-62](https://github.com/google/leveldb/blob/1.23/table/format.cc#L42-L62)). Hai handle chỉ cần giải được: không bước nào so chúng với cỡ file.

Lệnh dưới in 48 byte cuối của table 11647 byte ở mục 2, và tính lại magic theo comment ở [`table/format.h` dòng 73-76](https://github.com/google/leveldb/blob/1.23/table/format.h#L73-L76): "kTableMagicNumber was picked by running echo http://code.google.com/p/leveldb/ | sha1sum and taking the leading 64 bits."

<details>
<summary>Output</summary>

```bash
xxd -g1 -s -48 db3/000005.ldb
# -> 00002d4f: cb 59 31 81 5a 49 00 00 00 00 00 00 00 00 00 00  .Y1.ZI..........
# -> 00002d5f: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  ................
# -> 00002d6f: 00 00 00 00 00 00 00 00 57 fb 80 8b 24 75 47 db  ........W...$uG.
echo http://code.google.com/p/leveldb/ | sha1sum
# -> db4775248b80fb57d0ce0768d85bcee39c230b61  -
```

</details>

Bảng dưới giải từng trường của footer trên.

<div align="center">

| Offset | Độ dài (byte) | Trường | Byte | Giá trị |
|---:|---:|:---|:---|:---|
| 11599 (`0x2d4f`) | 2 | Offset của metaindex, varint64 | `cb 59` | 11467 |
| 11601 | 1 | Size của metaindex, varint64 | `31` | 49 |
| 11602 | 2 | Offset của index, varint64 | `81 5a` | 11521 |
| 11604 | 1 | Size của index, varint64 | `49` | 73 |
| 11605 | 34 | Đệm | `00` x 34 | 40 - 6 byte handle |
| 11639 (`0x2d77`) | 8 | Magic, fixed64 little-endian | `57 fb 80 8b 24 75 47 db` | `0xdb4775248b80fb57` |

</div>

Đọc output:

- **`xxd -s -48`** bắt đầu ở offset `0x2d4f` = 11599 = 11647 - 48. Hai handle ở đây chiếm 6 byte. Ở table 129 byte của mục 2, chúng chỉ chiếm 4 byte `29 08 36 16`, tức (41, 8) và (54, 22), nên phần đệm dài 36 byte.
- **`cb 59` là 11467:** byte `cb` có bit cao bật, nên varint còn byte sau. 7 bit thấp của `cb` là 75, cộng `0x59` = 89 nhân 128, ra 11467. Hai handle khớp với bản đồ ở mục 2: metaindex (11467, 49), index (11521, 73).
- **`sha1sum`** in `db4775248b80fb57...`: 16 chữ số hex đầu đúng bằng magic. `echo` thêm ký tự xuống dòng vào cuối URL, và giá trị khớp hằng số, nên comment trong source đã tính cả ký tự đó.
- **Byte magic trên đĩa là `57 fb 80 8b 24 75 47 db`:** `PutFixed32` ghi nửa thấp `0x8b80fb57` trước, mỗi nửa little-endian. Kết quả giống hệt một fixed64 little-endian.

Các phép tính ở trên:

```bash
python3 -I - <<'PY'
# footer of db3: decode the varints, then the padding and magic positions
def varint(b):
    v = 0
    for i, x in enumerate(b):
        v |= (x & 0x7f) << (7 * i)
        if x < 0x80:
            return v, i + 1
foot = bytes.fromhex("cb5931815a49")
pos = 0
for name in ("metaindex.offset", "metaindex.size", "index.offset", "index.size"):
    v, n = varint(foot[pos:])
    print("%-16s bytes %-6s -> %d" % (name, foot[pos:pos + n].hex(" "), v))
    pos += n
print("handles", pos, "bytes, padding", 40 - pos, "bytes, magic at footer+40")
print("footer start", 11647 - 48, "= 0x%x, magic start 0x%x" % (11647 - 48, 11647 - 8))
sha = "db4775248b80fb57d0ce0768d85bcee39c230b61"
magic = int(sha[:16], 16)
print("magic 0x%016x little-endian %s" % (magic, magic.to_bytes(8, "little").hex(" ")))
print("Footer::kEncodedLength", 2 * (10 + 10) + 8)
PY
# -> metaindex.offset bytes cb 59  -> 11467
# -> metaindex.size   bytes 31     -> 49
# -> index.offset     bytes 81 5a  -> 11521
# -> index.size       bytes 49     -> 73
# -> handles 6 bytes, padding 34 bytes, magic at footer+40
# -> footer start 11599 = 0x2d4f, magic start 0x2d77
# -> magic 0xdb4775248b80fb57 little-endian 57 fb 80 8b 24 75 47 db
# -> Footer::kEncodedLength 48
```

Các ca lỗi dưới đây sửa bản sao của table 129 byte ở mục 2, mỗi ca phạm một bước kiểm. Chương trình dưới đây mở một file table bằng `Table::Open` với `Options()` mặc định, rồi duyệt hết entry. Cờ `--no-mmap` buộc Env POSIX đọc file bằng `pread` thay vì mmap. Trên table nguyên vẹn của mục 2, cả hai cách đọc đều mở được table và thấy đủ 2 entry.

<details>
<summary>Code</summary>

```cpp
// Open one table file with Table::Open through Env::Default() and print the
// Status; on success iterate all entries and print the count and the
// iterator status. --no-mmap makes the POSIX Env read with pread instead of
// mmap. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     open_table.cpp leveldb-1.23/build/libleveldb.a -o open_table
//   ./open_table [--no-mmap] FILE
#include <cstdio>
#include <cstring>
#include <string>

#include "leveldb/env.h"
#include "leveldb/iterator.h"
#include "leveldb/options.h"
#include "leveldb/table.h"
// SetReadOnlyMMapLimit is a private static member: open it up to call it.
#define private public
#include "util/env_posix_test_helper.h"
#undef private

int main(int argc, char** argv) {
  bool no_mmap = argc == 3 && std::strcmp(argv[1], "--no-mmap") == 0;
  std::string fname = argv[argc - 1];
  // Must run before the first Env::Default() call
  if (no_mmap) leveldb::EnvPosixTestHelper::SetReadOnlyMMapLimit(0);
  leveldb::Env* env = leveldb::Env::Default();

  uint64_t size = 0;
  leveldb::Status s = env->GetFileSize(fname, &size);
  leveldb::RandomAccessFile* file = nullptr;
  if (s.ok()) s = env->NewRandomAccessFile(fname, &file);
  leveldb::Table* table = nullptr;
  if (s.ok()) s = leveldb::Table::Open(leveldb::Options(), file, size, &table);
  std::printf("%s size=%llu Table::Open: %s\n", no_mmap ? "pread" : "mmap",
              static_cast<unsigned long long>(size), s.ToString().c_str());
  if (s.ok()) {
    leveldb::Iterator* it = table->NewIterator(leveldb::ReadOptions());
    int n = 0;
    for (it->SeekToFirst(); it->Valid(); it->Next()) n++;
    std::printf("entries=%d iterator: %s\n", n, it->status().ToString().c_str());
    delete it;
  }
  delete table;
  delete file;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  open_table.cpp leveldb-1.23/build/libleveldb.a -o open_table
./open_table db/000005.ldb
# -> mmap size=129 Table::Open: OK
# -> entries=2 iterator: OK
./open_table --no-mmap db/000005.ldb
# -> pread size=129 Table::Open: OK
# -> entries=2 iterator: OK
```

</details>

Chương trình dưới đây mở cả database rồi `Get` hai key, để thấy lỗi của table hiện ra ở tầng database lúc nào. Khối Output chạy nó trên database nguyên vẹn `db` của mục 2.

<details>
<summary>Code</summary>

```cpp
// Open an existing database (default options, no filter), print the open
// Status and the table list, then Get two keys and print each Status.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23/include db_get.cpp leveldb-1.23/build/libleveldb.a -o db_get
//   ./db_get DIR
#include <cstdio>
#include <string>

#include "leveldb/db.h"

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  leveldb::Options options;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, argv[1], &db);
  std::printf("DB::Open: %s\n", s.ToString().c_str());
  if (!s.ok()) return 1;
  std::string prop;
  db->GetProperty("leveldb.sstables", &prop);
  std::printf("leveldb.sstables:\n%s", prop.c_str());
  for (const char* key : {"c00", "c99"}) {
    std::string value;
    s = db->Get(leveldb::ReadOptions(), key, &value);
    std::printf("Get(%s): %s%s\n", key, s.ToString().c_str(),
                s.ok() ? (" value=" + value).c_str() : "");
  }
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23/include \
  db_get.cpp leveldb-1.23/build/libleveldb.a -o db_get
./db_get db
# -> DB::Open: OK
# -> leveldb.sstables:
# -> --- level 0 ---
# -> --- level 1 ---
# -> --- level 2 ---
# ->  5:129['c00' @ 1 : 1 .. 'c09' @ 2 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
# -> Get(c00): OK value=v
# -> Get(c99): NotFound: 
```

</details>

Đọc output:

- **`DB::Open: OK`:** `DB::Open` đọc MANIFEST và log. Với table, nó chỉ kiểm tên file của mọi table còn dùng có trong thư mục ([`db/db_impl.cc` dòng 344-361](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L344-L361)), không mở table nào. Table chỉ được mở trong `TableCache::FindTable` khi một lần đọc cần tới nó ([`db/table_cache.cc` dòng 41-76](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L41-L76)).
- **` 5:129['c00' @ 1 : 1 .. 'c09' @ 2 : 1]`** là số file, cỡ file và khoảng key ghi trong MANIFEST. Table nằm ở level 2 vì flush đẩy table mới xuống level sâu hơn khi nó không chồng key với level nào ([lsm.md mục 4.2](../../lsm/lsm.md#42-chọn-level-cho-file-mới)).
- **`Get(c00)`** cần file 5, vì `c00` nằm trong khoảng key của file. Lần `Get` này mở table và đọc ra value `v`.
- **`Get(c99)`** trả `NotFound` mà không mở file 5. `c99` lớn hơn key lớn nhất `c09` của file, nên tìm nhị phân trên level 2 không chọn file nào ([`db/version_set.cc` dòng 305-321](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L305-L321)).

Script dưới đây tạo năm bản hỏng, mỗi bản một thư mục, rồi mở từng bản bằng chương trình mở table ở trên (mmap và pread) và `leveldbutil dump`. Lệnh thứ hai của khối Output chạy bộ parse của mục 2 trên năm bản đó.

<details>
<summary>Code</summary>

```bash
# make_cases.sh: five damaged copies of db/000005.ldb (129 bytes), one per
# directory, then open each with Table::Open (mmap and pread) and leveldbutil.
# Run: bash make_cases.sh
cases="magic short47 cut1 index_past_end data_crc"
rm -rf cases
for c in $cases; do mkdir -p cases/$c; done
src=db/000005.ldb
# 1. flip every bit of the first magic byte (offset 121: 0x57 -> 0xa8)
cp $src cases/magic/000005.ldb
printf '\xa8' | dd of=cases/magic/000005.ldb bs=1 seek=121 conv=notrunc status=none
# 2. keep only the first 47 bytes
head -c 47 $src > cases/short47/000005.ldb
# 3. drop the last byte (128 bytes left)
head -c 128 $src > cases/cut1/000005.ldb
# 4. index handle offset 54 (one byte 36) -> 200 (two bytes c8 01);
#    footer starts at 81, index handle at 83: 36 16 -> c8 01 16
cp $src cases/index_past_end/000005.ldb
printf '\xc8\x01\x16' | dd of=cases/index_past_end/000005.ldb bs=1 seek=83 conv=notrunc status=none
# 5. value byte of the first entry (offset 14: 'v' -> 'w'), trailer unchanged
cp $src cases/data_crc/000005.ldb
printf 'w' | dd of=cases/data_crc/000005.ldb bs=1 seek=14 conv=notrunc status=none
for c in $cases; do
  f=cases/$c/000005.ldb
  echo "== $c: $(wc -c < $f) bytes"
  case $c in
    magic|cut1) xxd -g1 -s -8 $f ;;          # the 8 bytes read as magic
    index_past_end) xxd -g1 -s 81 -l 8 $f ;;  # start of the footer
    data_crc) xxd -g1 -l 16 $f ;;             # first 16 bytes
  esac
  ./open_table $f
  ./open_table --no-mmap $f
  leveldb-1.23/build/leveldbutil dump $f 2>&1
  echo "leveldbutil rc=$?"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash make_cases.sh
# -> == magic: 129 bytes
# -> 00000079: a8 fb 80 8b 24 75 47 db                          ....$uG.
# -> mmap size=129 Table::Open: Corruption: not an sstable (bad magic number)
# -> pread size=129 Table::Open: Corruption: not an sstable (bad magic number)
# -> Corruption: not an sstable (bad magic number)
# -> leveldbutil rc=1
# -> == short47: 47 bytes
# -> mmap size=47 Table::Open: Corruption: file is too short to be an sstable
# -> pread size=47 Table::Open: Corruption: file is too short to be an sstable
# -> Corruption: file is too short to be an sstable
# -> leveldbutil rc=1
# -> == cut1: 128 bytes
# -> 00000078: 00 57 fb 80 8b 24 75 47                          .W...$uG
# -> mmap size=128 Table::Open: Corruption: not an sstable (bad magic number)
# -> pread size=128 Table::Open: Corruption: not an sstable (bad magic number)
# -> Corruption: not an sstable (bad magic number)
# -> leveldbutil rc=1
# -> == index_past_end: 129 bytes
# -> 00000051: 29 08 c8 01 16 00 00 00                          ).......
# -> mmap size=129 Table::Open: IO error: cases/index_past_end/000005.ldb: Invalid argument
# -> pread size=129 Table::Open: Corruption: truncated block read
# -> IO error: cases/index_past_end/000005.ldb: Invalid argument
# -> leveldbutil rc=1
# -> == data_crc: 129 bytes
# -> 00000000: 00 0b 01 63 30 30 01 01 00 00 00 00 00 00 77 02  ...c00........w.
# -> mmap size=129 Table::Open: OK
# -> entries=2 iterator: OK
# -> pread size=129 Table::Open: OK
# -> entries=2 iterator: OK
# -> 'c00' @ 1 : val => 'w'
# -> 'c09' @ 2 : val => 'v'
# -> leveldbutil rc=0
for c in magic short47 cut1 index_past_end data_crc; do echo "== $c"; python3 -I sst_parse.py --map cases/$c/000005.ldb 2>&1 | head -1; done
# -> == magic
# -> bad magic number
# -> == short47
# -> file too short: 47 bytes
# -> == cut1
# -> bad magic number
# -> == index_past_end
# -> block (200,22) + trailer runs past end of file (129 bytes)
# -> == data_crc
# -> data[0]                            off=0      size=36    end=41     type=0 crc=BAD entries=2 first=c00 last=c09
```

</details>

Ca thứ sáu phạm bước giải handle: 10 byte đầu footer đều là `ff`.

<details>
<summary>Output</summary>

```bash
mkdir -p cases/bad_handle && cp db/000005.ldb cases/bad_handle/000005.ldb
printf '\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff' | dd of=cases/bad_handle/000005.ldb bs=1 seek=81 conv=notrunc status=none
xxd -g1 -s 81 -l 16 cases/bad_handle/000005.ldb
# -> 00000051: ff ff ff ff ff ff ff ff ff ff 00 00 00 00 00 00  ................
./open_table cases/bad_handle/000005.ldb
# -> mmap size=129 Table::Open: Corruption: bad block handle
./open_table --no-mmap cases/bad_handle/000005.ldb
# -> pread size=129 Table::Open: Corruption: bad block handle
leveldb-1.23/build/leveldbutil dump cases/bad_handle/000005.ldb; echo "leveldbutil rc=$?"
# -> Corruption: bad block handle
# -> leveldbutil rc=1
```

</details>

Script dưới đây làm hỏng hai bản sao của database `db`, rồi mở từng bản bằng chương trình `Get` ở trên. Bản `db_magic` thay table bằng bản sai magic. Bản `db_cut` bỏ byte cuối của table, nên file trên đĩa ngắn hơn cỡ mà MANIFEST ghi.

<details>
<summary>Code</summary>

```bash
# db_case.sh: two damaged copies of database db; open each one and Get two
# keys with db_get.
#   db_magic: the table replaced by the bad-magic copy (129 bytes, as the
#             MANIFEST records)
#   db_cut:   the table cut by its last byte (128 bytes on disk, the
#             MANIFEST still records 129)
# Run: bash db_case.sh
rm -rf db_magic && cp -r db db_magic
cp cases/magic/000005.ldb db_magic/000005.ldb
./db_get db_magic
rm -rf db_cut && cp -r db db_cut
truncate -s -1 db_cut/000005.ldb
stat -c '%n %s' db_cut/000005.ldb
./db_get db_cut
```

</details>

<details>
<summary>Output</summary>

```bash
bash db_case.sh
# -> DB::Open: OK
# -> leveldb.sstables:
# -> --- level 0 ---
# -> --- level 1 ---
# -> --- level 2 ---
# ->  5:129['c00' @ 1 : 1 .. 'c09' @ 2 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
# -> Get(c00): Corruption: not an sstable (bad magic number)
# -> Get(c99): NotFound: 
# -> db_cut/000005.ldb 128
# -> DB::Open: OK
# -> leveldb.sstables:
# -> --- level 0 ---
# -> --- level 1 ---
# -> --- level 2 ---
# ->  5:129['c00' @ 1 : 1 .. 'c09' @ 2 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
# -> Get(c00): IO error: db_cut/000005.ldb: Invalid argument
# -> Get(c99): NotFound: 
```

</details>

Bảng dưới gom bảy ca. Ca `db_cut` mở table qua `DB::Get`, các ca khác mở thẳng file. Ca cuối không phạm bước kiểm nào ở footer, để so.

<div align="center">

| Ca | Sửa gì | Bước bắt lỗi | Kết quả của `Table::Open` |
|:---|:---|:---|:---|
| `magic` | Byte 121 từ `57` thành `a8` | So magic | `Corruption: not an sstable (bad magic number)` |
| `short47` | Giữ 47 byte đầu | Cỡ file ≥ 48 | `Corruption: file is too short to be an sstable` |
| `cut1` | Bỏ byte cuối | So magic, đọc lệch 1 byte | `Corruption: not an sstable (bad magic number)` |
| `db_cut` | Bỏ byte cuối, MANIFEST vẫn ghi 129 byte | Đọc footer | mmap: `IO error: ...: Invalid argument` |
| `bad_handle` | 10 byte `ff` ở offset 81 | Giải handle | `Corruption: bad block handle` |
| `index_past_end` | Handle index thành (200, 22) | Đọc index block | mmap: `IO error: ...: Invalid argument`; pread: `Corruption: truncated block read` |
| `data_crc` | Byte 14 từ `v` thành `w` | Không bước nào | `OK`, đọc ra value `w` |

</div>

Đọc output:

- **mmap và pread:** `NewRandomAccessFile` của Env POSIX mmap cả file khi chưa dùng hết giới hạn 1000 vùng mmap, và dùng `pread` khi đã dùng hết ([`util/env_posix.cc` dòng 512-543](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L512-L543)). Giới hạn này là 1000 trên máy 64 bit ([dòng 45-46](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L45-L46)). `SetReadOnlyMMapLimit(0)` đặt nó về 0 ([dòng 883-886](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L883-L886)).
- **`magic` và `cut1`:** `cut1` còn 128 byte, vẫn đủ 48 byte, nên `Table::Open` đọc footer từ offset 80. Magic đọc được là byte 120 tới 127 của file gốc: một byte đệm `00` và 7 byte đầu của magic thật. Footer không ghi độ dài hay vị trí của chính nó, nên file mất một byte cuối cho lỗi magic chứ không cho lỗi file cụt.
- **`bad_handle`:** magic đúng, nhưng varint64 đầu tiên không kết thúc. `GetVarint64Ptr` đọc tối đa 10 byte, ở các shift 0, 7, ..., 63, và trả null khi cả 10 byte đều bật bit cao ([`util/coding.cc` dòng 116-131](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L116-L131)). `BlockHandle::DecodeFrom` đổi null thành `bad block handle` ([`table/format.cc` dòng 23-29](https://github.com/google/leveldb/blob/1.23/table/format.cc#L23-L29)).
- **`index_past_end`:** footer thành `29 08 c8 01 16`. Varint `c8 01` = 200 đè lên byte đệm, và `DecodeFrom` không kiểm byte đệm. Lỗi chỉ đến khi `ReadBlock` đọc `n + 5` = 27 byte từ offset 200 ([`table/format.cc` dòng 72-83](https://github.com/google/leveldb/blob/1.23/table/format.cc#L72-L83)). Với mmap, `Read` thấy 200 + 27 > 129 và trả `EINVAL` ([`util/env_posix.cc` dòng 231-236](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L231-L236)). Với pread, `pread` ở offset sau cuối file trả 0 byte mà không lỗi, nên `ReadBlock` báo `truncated block read`. Cùng một file, hai thông báo khác nhau tuỳ cách Env đọc.
- **`data_crc`:** `Table::Open` vẫn `OK`, iterator đọc đủ 2 entry, và `leveldbutil` in value `w` với exit code 0. Mặc định không ai kiểm CRC của data block (mục 5.2). Bộ parse ở mục 2 luôn kiểm CRC nên in `crc=BAD`.
- **`db_magic`:** `DB::Open` vẫn `OK`, và version vẫn ghi file 5 cỡ 129 byte, như trên database nguyên vẹn. `Get(c00)` mở table, `Table::Open` thất bại, và lỗi đi thẳng lên `Get` ([`db/version_set.cc` dòng 354-360](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L354-L360)). Lỗi không được cache: comment ở [`db/table_cache.cc` dòng 66-67](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L66-L67) nói làm vậy để lỗi tạm thời, hay file đã được sửa, tự hết ở lần đọc sau. `Get(c99)` vẫn `NotFound`: table hỏng chỉ gây lỗi cho những lần đọc cần tới nó.
- **`db_cut 128`:** file trên đĩa còn 128 byte, nhưng version vẫn ghi cỡ 129 lấy từ MANIFEST. `Version::Get` truyền cỡ đó xuống `TableCache::Get` ([`db/version_set.cc` dòng 354-356](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L354-L356)), nên `Table::Open` đọc footer ở offset 129 - 48 = 81. Env mmap đúng 128 byte của file thật, nên `Read` thấy 81 + 48 > 128 và trả `EINVAL` ([`util/env_posix.cc` dòng 231-236](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L231-L236)).
- **`db_cut` so với `cut1`:** cùng một file 128 byte. Chương trình mở table truyền cỡ thật 128, nên footer đọc ở offset 80 và lỗi là bad magic. Ở tầng database, cỡ đến từ MANIFEST, nên lỗi là `IO error`. Lab không chạy ca `db_cut` bằng pread. Theo source, `pread` trả 47 byte mà không báo lỗi, còn `Footer::DecodeFrom` vẫn đọc magic ở byte 40 tới 47 của buffer mà không xét số byte đã đọc ([`table/table.cc` dòng 45-52](https://github.com/google/leveldb/blob/1.23/table/table.cc#L45-L52), [`table/format.cc` dòng 42-47](https://github.com/google/leveldb/blob/1.23/table/format.cc#L42-L47)). Byte cuối của magic khi đó là byte chưa khởi tạo trên stack, nên kết quả không xác định.

Các phép tính ở trên:

```bash
python3 -I - <<'PY'
# longest varint64: 64 bits in groups of 7 bits
print("varint64 max bytes", -(-64 // 7))
print("BlockHandle::kMaxEncodedLength", 10 + 10, "Footer::kEncodedLength", 2 * (10 + 10) + 8)
# GetVarint64Ptr reads at shift 0, 7, ..., 63 before it gives up
print("bytes read before giving up", len(range(0, 64, 7)))
# 0xcb 0x59 as a varint: low 7 bits first
print("cb 59 -> low", 0xcb & 0x7f, "high", 0x59, "->", (0xcb & 0x7f) + 0x59 * 128)
# tiny table footer: handles 29 08 36 16, then padding up to byte 40
print("tiny footer padding", 40 - 4)
PY
# -> varint64 max bytes 10
# -> BlockHandle::kMaxEncodedLength 20 Footer::kEncodedLength 48
# -> bytes read before giving up 10
# -> cb 59 -> low 75 high 89 -> 11467
# -> tiny footer padding 36
```

```bash
python3 -I - <<'PY'
# error cases on the 129-byte table
print("cut1: size 128, footer read at", 128 - 48, "magic bytes at", 128 - 8, "..", 127)
print("index_past_end: c8 01 ->", (0xc8 & 0x7f) | (0x01 << 7),
      "; read", 200, "+", 22, "+ 5 =", 200 + 22 + 5, "> 129")
print("data_crc: offset 14 = entry1 header 3 + key 11 ->", 3 + 11)
print("db_cut: MANIFEST size 129, footer read at", 129 - 48,
      "; read", 129 - 48, "+", 48, "=", 129 - 48 + 48, "> 128 bytes on disk")
PY
# -> cut1: size 128, footer read at 80 magic bytes at 120 .. 127
# -> index_past_end: c8 01 -> 200 ; read 200 + 22 + 5 = 227 > 129
# -> data_crc: offset 14 = entry1 header 3 + key 11 -> 14
# -> db_cut: MANIFEST size 129, footer read at 81 ; read 81 + 48 = 129 > 128 bytes on disk
```

## 4. Data block

> **Data block là dãy entry đã sắp theo key, theo sau là mảng restart.** Mỗi entry chỉ ghi phần key khác key đứng trước. Cứ 16 entry có một restart point ghi trọn key, và mảng restart ở cuối block giữ offset của các restart point. Tìm một key trong block là tìm nhị phân trên các restart point, rồi quét tuyến tính trong một nhóm.

Định dạng block nằm ở comment đầu [`table/block_builder.cc` dòng 5-27](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L5-L27). Bảng dưới liệt kê các trường. Năm dòng đầu lặp lại cho mỗi entry, hai dòng cuối có một lần ở cuối block. Index block và metaindex block dùng cùng định dạng (mục 6 và 8). Filter block thì không (mục 7.1).

<div align="center">

| Trường | Kiểu | Ý nghĩa |
|:---|:---|:---|
| `shared` | varint32 | Số byte đầu của key giống key đứng trước, bằng 0 ở restart point |
| `non_shared` | varint32 | Số byte còn lại của key |
| `value_length` | varint32 | Độ dài value |
| Key delta | `non_shared` byte | Phần key sau `shared` byte đầu |
| Value | `value_length` byte | Value, ghi nguyên vẹn |
| `restarts` | fixed32 x `num_restarts` | Offset của từng restart point, tính từ đầu block |
| `num_restarts` | fixed32 | Số restart point |

</div>

Hình dưới vẽ block 40 entry `key000` tới `key039`, value `v`, của lab ở mục 4.2. Block này dựng thẳng bằng `BlockBuilder` với user key, không có 8 byte tag như trong table thật, để byte dễ đọc. Ba nhóm restart bắt đầu ở offset 0, 86 và 173. Mảng restart nằm ở offset 218, số restart ở offset 230. Hai khung phóng to là byte của hai entry đầu và 16 byte cuối block.

<p align="center">
  <img src="images/data_block.svg" alt="Data block 234 byte: ba nhóm restart, mảng restart, num_restarts, và byte của hai entry đầu">
</p>

### 4.1. Entry và prefix compression

> **Entry ghi ba varint32 (`shared`, `non_shared`, `value_length`), rồi phần key khác key đứng trước, rồi value.** Phần chung được tính trên cả internal key, kể cả 8 byte tag. Phép so không biết đâu là ranh giới giữa user key và tag.

Entry trong memtable chứa trọn internal key, không nén ([memtable.md mục 3](../memtable/memtable.md#3-định-dạng-entry)). Lúc flush, `BuildTable` đưa từng internal key mà iterator của memtable trả về vào `TableBuilder::Add` ([`db/builder.cc` dòng 31-37](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L31-L37)). Key chỉ được nén khi `BlockBuilder::Add` ghi nó vào block ([`table/block_builder.cc` dòng 71-105](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L71-L105)):

1. Chưa tới restart point thì đếm số byte đầu giống nhau giữa key mới và key trước. Vòng `while` so từng byte, dừng ở byte khác đầu tiên hay ở cuối key ngắn hơn (dòng 78-83).
2. Ghi `shared`, `non_shared = key.size() - shared` và `value.size()` bằng `PutVarint32` (dòng 89-94).
3. Ghi phần key từ byte thứ `shared` trở đi, rồi value (dòng 96-98).
4. Giữ key mới làm key trước cho entry sau (dòng 100-104).

Value không được nén ở bước này. Comment ở dòng 13-14 nói: "Values are stored as-is (without compression) immediately following the corresponding key." Nén cả block, nếu có, làm sau (mục 5.1).

Chương trình dưới đây tạo bốn database, mỗi database một table: một key `abc`; hai key `c00` và `c09`; hai key `c05` và `c15`; và bốn `Put` trong đó `user:1000:email` được ghi hai lần. Khối Output in cỡ từng file table, rồi in bằng `xxd` các byte mà các bảng dưới giải.

<details>
<summary>Code</summary>

```cpp
// Build four tiny tables with DB::Put + TEST_CompactMemTable and print the
// name and size of each table file. Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   entry_bytes.cpp leveldb-1.23/build/libleveldb.a -o entry_bytes && ./entry_bytes
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

using kv_list = std::vector<std::pair<std::string, std::string>>;

static void make_table(const std::string& dir, const kv_list& kvs) {
  leveldb::Env* env = leveldb::Env::Default();
  leveldb::DestroyDB(dir, leveldb::Options());
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;  // no filter_policy either
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, dir, &db);
  if (!s.ok()) { std::printf("open: %s\n", s.ToString().c_str()); return; }
  for (const auto& kv : kvs) db->Put(leveldb::WriteOptions(), kv.first, kv.second);
  // flush the memtable into one level-0 table
  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  std::vector<std::string> names;
  env->GetChildren(dir, &names);
  std::sort(names.begin(), names.end());
  for (const auto& n : names) {
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".ldb") == 0) {
      uint64_t size = 0;
      env->GetFileSize(dir + "/" + n, &size);
      std::printf("%s/%s size=%llu puts=%zu flush=%s\n", dir.c_str(), n.c_str(),
                  (unsigned long long)size, kvs.size(), s.ToString().c_str());
    }
  }
  delete db;
}

int main() {
  make_table("db_abc", {{"abc", "v"}});
  make_table("db_c00", {{"c00", "v"}, {"c09", "v"}});
  make_table("db_c05", {{"c05", "v"}, {"c15", "v"}});
  // the same user key twice: two internal keys, seq 1 and seq 4
  make_table("db_user", {{"user:1000:email", "a"},
                         {"user:1000:name", "b"},
                         {"user:1001:email", "c"},
                         {"user:1000:email", "d"}});
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include entry_bytes.cpp leveldb-1.23/build/libleveldb.a -o entry_bytes && ./entry_bytes
# -> db_abc/000005.ldb size=116 puts=1 flush=OK
# -> db_c00/000005.ldb size=129 puts=2 flush=OK
# -> db_c05/000005.ldb size=130 puts=2 flush=OK
# -> db_user/000005.ldb size=174 puts=4 flush=OK
xxd -g1 -l 8 db_abc/000005.ldb
# -> 00000000: 00 0b 01 61 62 63 01 01                          ...abc..
xxd -g1 -l 36 db_c00/000005.ldb
# -> 00000000: 00 0b 01 63 30 30 01 01 00 00 00 00 00 00 76 02  ...c00........v.
# -> 00000010: 09 01 39 01 02 00 00 00 00 00 00 76 00 00 00 00  ..9........v....
# -> 00000020: 01 00 00 00                                      ....
xxd -g1 -l 37 db_c05/000005.ldb
# -> 00000000: 00 0b 01 63 30 35 01 01 00 00 00 00 00 00 76 01  ...c05........v.
# -> 00000010: 0a 01 31 35 01 02 00 00 00 00 00 00 76 00 00 00  ..15........v...
# -> 00000020: 00 01 00 00 00                                   .....
xxd -g1 -s 41 -l 8 db_c00/000005.ldb
# -> 00000029: 00 00 00 00 01 00 00 00                          ........
xxd -g1 -s 54 -l 22 db_c00/000005.ldb
# -> 00000036: 00 09 02 64 01 ff ff ff ff ff ff ff 00 24 00 00  ...d.........$..
# -> 00000046: 00 00 01 00 00 00                                ......
```

</details>

Bộ parse dưới đây giải data block chỉ từ byte trong file, không dùng code LevelDB, và in từng entry kèm byte của nó. Mục 4.4 dùng lại bộ parse này để kiểm quy tắc cắt block.

<details>
<summary>Code</summary>

```python
# ldb_parse.py: decode a LevelDB 1.23 table file without LevelDB code.
# Run: python3 -I ldb_parse.py entries FILE   (every entry of every data block)
#      python3 -I ldb_parse.py blocks FILE BLOCK_SIZE   (block cut check)
import struct
import sys

MAGIC = 0xdb4775248b80fb57

def varint(buf, pos):
    result, shift = 0, 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def parse_block(blk):
    num = struct.unpack_from('<I', blk, len(blk) - 4)[0]
    start = len(blk) - 4 - 4 * num
    restarts = [struct.unpack_from('<I', blk, start + 4 * i)[0] for i in range(num)]
    entries, pos, key = [], 0, b''
    while pos < start:
        off = pos
        shared, pos = varint(blk, pos)
        non_shared, pos = varint(blk, pos)
        vlen, pos = varint(blk, pos)
        delta = blk[pos:pos + non_shared]
        pos += non_shared
        value = blk[pos:pos + vlen]
        pos += vlen
        key = key[:shared] + delta
        entries.append(dict(off=off, end=pos, shared=shared, non_shared=non_shared,
                            vlen=vlen, delta=delta, value=value, key=key))
    return restarts, start, entries

def show(b):
    if all(32 <= c < 127 for c in b):
        return b.decode()
    return b.hex(' ')

def show_ikey(k):
    if len(k) < 8:
        return show(k)
    tag = struct.unpack('<Q', k[-8:])[0]
    return '%s@%d/type%d' % (show(k[:-8]), tag >> 8, tag & 0xff)

def read_table(path):
    data = open(path, 'rb').read()
    foot = data[-48:]
    assert struct.unpack('<Q', foot[40:])[0] == MAGIC
    p = 0
    meta_off, p = varint(foot, p)
    meta_size, p = varint(foot, p)
    idx_off, p = varint(foot, p)
    idx_size, p = varint(foot, p)
    _, _, idx = parse_block(data[idx_off:idx_off + idx_size])
    handles = []
    for e in idx:
        off, q = varint(e['value'], 0)
        size, q = varint(e['value'], q)
        handles.append((off, size, e['key']))
    return data, (meta_off, meta_size), (idx_off, idx_size), handles

def cmd_entries(path):
    data, meta, idx, handles = read_table(path)
    print('file=%d meta=%d+%d index=%d+%d footer=48' % (len(data), meta[0], meta[1], idx[0], idx[1]))
    for n, (off, size, ikey) in enumerate(handles):
        blk = data[off:off + size]
        restarts, rstart, entries = parse_block(blk)
        print('data%d off=%d size=%d trailer_type=%d restarts=%s num_restarts=%d entries_end=%d index_key=%s'
              % (n, off, size, data[off + size], restarts, len(restarts), rstart, show_ikey(ikey)))
        for i, e in enumerate(entries):
            print('  e%d off=%d len=%d shared=%d non_shared=%d value_length=%d key=%s value=%s'
                  % (i, e['off'], e['end'] - e['off'], e['shared'], e['non_shared'], e['vlen'],
                     show_ikey(e['key']), show(e['value'])))
            print('    bytes: %s' % blk[e['off']:e['end']].hex(' '))

def cmd_blocks(path, block_size):
    data, meta, idx, handles = read_table(path)
    total, rules = 0, {}
    for n, (off, size, ikey) in enumerate(handles):
        restarts, rstart, entries = parse_block(data[off:off + size])
        last = entries[-1]
        last_bytes = last['end'] - last['off']
        assert last['end'] == rstart  # last entry ends where the restart array starts
        total += len(entries)
        last_restart = 4 if last['off'] in restarts else 0
        before = size - last_bytes - last_restart
        if before < block_size <= size:
            kind, rule = 'cut', 'cut: before_last=%d < %d <= %d' % (before, block_size, size)
        elif size < block_size and n == len(handles) - 1:
            kind, rule = 'final', 'final: %d < %d' % (size, block_size)
        else:
            kind, rule = 'broken', 'RULE BROKEN'
        rules[kind] = rules.get(kind, 0) + 1
        print('data%d off=%d size=%d entries=%d restarts=%d last_entry=%d+%d over=%d %s'
              % (n, off, size, len(entries), len(restarts), last_bytes, last_restart,
                 size - block_size, rule))
    print('data_blocks=%d entries_total=%d %s' % (len(handles), total,
          ' '.join('%s=%d' % kv for kv in sorted(rules.items()))))

if sys.argv[1] == 'entries':
    cmd_entries(sys.argv[2])
else:
    cmd_blocks(sys.argv[2], int(sys.argv[3]))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I ldb_parse.py entries db_abc/000005.ldb
# -> file=116 meta=28+8 index=41+22 footer=48
# -> data0 off=0 size=23 trailer_type=0 restarts=[0] num_restarts=1 entries_end=15 index_key=b@72057594037927935/type1
# ->   e0 off=0 len=15 shared=0 non_shared=11 value_length=1 key=abc@1/type1 value=v
# ->     bytes: 00 0b 01 61 62 63 01 01 00 00 00 00 00 00 76
python3 -I ldb_parse.py entries db_c00/000005.ldb
# -> file=129 meta=41+8 index=54+22 footer=48
# -> data0 off=0 size=36 trailer_type=0 restarts=[0] num_restarts=1 entries_end=28 index_key=d@72057594037927935/type1
# ->   e0 off=0 len=15 shared=0 non_shared=11 value_length=1 key=c00@1/type1 value=v
# ->     bytes: 00 0b 01 63 30 30 01 01 00 00 00 00 00 00 76
# ->   e1 off=15 len=13 shared=2 non_shared=9 value_length=1 key=c09@2/type1 value=v
# ->     bytes: 02 09 01 39 01 02 00 00 00 00 00 00 76
python3 -I ldb_parse.py entries db_c05/000005.ldb
# -> file=130 meta=42+8 index=55+22 footer=48
# -> data0 off=0 size=37 trailer_type=0 restarts=[0] num_restarts=1 entries_end=29 index_key=d@72057594037927935/type1
# ->   e0 off=0 len=15 shared=0 non_shared=11 value_length=1 key=c05@1/type1 value=v
# ->     bytes: 00 0b 01 63 30 35 01 01 00 00 00 00 00 00 76
# ->   e1 off=15 len=14 shared=1 non_shared=10 value_length=1 key=c15@2/type1 value=v
# ->     bytes: 01 0a 01 31 35 01 02 00 00 00 00 00 00 76
python3 -I ldb_parse.py entries db_user/000005.ldb
# -> file=174 meta=86+8 index=99+22 footer=48
# -> data0 off=0 size=81 trailer_type=0 restarts=[0] num_restarts=1 entries_end=73 index_key=v@72057594037927935/type1
# ->   e0 off=0 len=27 shared=0 non_shared=23 value_length=1 key=user:1000:email@4/type1 value=d
# ->     bytes: 00 17 01 75 73 65 72 3a 31 30 30 30 3a 65 6d 61 69 6c 01 04 00 00 00 00 00 00 64
# ->   e1 off=27 len=11 shared=16 non_shared=7 value_length=1 key=user:1000:email@1/type1 value=a
# ->     bytes: 10 07 01 01 00 00 00 00 00 00 61
# ->   e2 off=38 len=16 shared=10 non_shared=12 value_length=1 key=user:1000:name@2/type1 value=b
# ->     bytes: 0a 0c 01 6e 61 6d 65 01 02 00 00 00 00 00 00 62
# ->   e3 off=54 len=19 shared=8 non_shared=15 value_length=1 key=user:1001:email@3/type1 value=c
# ->     bytes: 08 0f 01 31 3a 65 6d 61 69 6c 01 03 00 00 00 00 00 00 63
```

</details>

Bảng dưới giải entry 15 byte của table `abc`. 8 byte đầu của nó, `00 0b 01 61 62 63 01 01`, là 8 byte mà [storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key) in ra.

<div align="center">

| Offset | Độ dài (byte) | Byte | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|:---|
| 0 | 1 | `00` | 0 | `shared`: entry đầu block là restart point |
| 1 | 1 | `0b` | 11 | `non_shared`: cả internal key, 3 byte `abc` và 8 byte tag |
| 2 | 1 | `01` | 1 | `value_length` |
| 3 | 3 | `61 62 63` | `abc` | Key delta, phần user key |
| 6 | 1 | `01` | 1 | Byte thấp nhất của tag fixed64 little-endian, tức type `kTypeValue` |
| 7 | 7 | `01 00 00 00 00 00 00` | 1 | 7 byte cao của tag, tức sequence 1 |
| 14 | 1 | `76` | `v` | Value |

</div>

Tag là `(sequence << 8) | type`, ghi bằng `PutFixed64` ngay sau user key ([`db/dbformat.cc` dòng 15-24](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L15-L24); [storage.md mục 4.2](../storage.md#42-internal-key)). Vì little-endian, byte type đứng trước 7 byte sequence. Cả ba varint32 đều nhỏ hơn 128 nên mỗi số chiếm một byte.

Bảng dưới giải trọn data block 36 byte của table `c00`/`c09`.

<div align="center">

| Offset | Độ dài (byte) | Byte | Giá trị | Ý nghĩa |
|---:|---:|:---|:---|:---|
| 0 | 3 | `00 0b 01` | 0, 11, 1 | Entry 0: `shared`, `non_shared`, `value_length` |
| 3 | 11 | `63 30 30 01 01 00 00 00 00 00 00` | `c00`, sequence 1, type 1 | Key delta là cả internal key |
| 14 | 1 | `76` | `v` | Value |
| 15 | 3 | `02 09 01` | 2, 9, 1 | Entry 1: dùng lại 2 byte `c0` của key trước |
| 18 | 9 | `39 01 02 00 00 00 00 00 00` | `9`, sequence 2, type 1 | Key delta: 1 byte user key và 8 byte tag |
| 27 | 1 | `76` | `v` | Value |
| 28 | 4 | `00 00 00 00` | 0 | `restarts[0]`: restart point duy nhất ở offset 0 |
| 32 | 4 | `01 00 00 00` | 1 | `num_restarts` |

</div>

Đọc output:

- **129 và 130 byte:** `c09` chung 2 byte `c0` với `c00`, còn `c15` chỉ chung 1 byte `c` với `c05`. Entry thứ hai của `c05`/`c15` là `01 0a 01` và key delta `31 35` cùng tag, dài 14 byte thay vì 13. Data block dài 37 byte thay vì 36, nên table dài 130 byte thay vì 129. Đây là phép đếm mà [lsm.md mục 4.2](../../lsm/lsm.md#42-chọn-level-cho-file-mới) dùng.
- **116 và 174 byte:** cùng phép cộng (data block + 5) + (8 + 5) + (22 + 5) + 48, với data block 23 byte cho `abc` và 81 byte cho `user`.
- **`index_key=d@72057594037927935/type1`:** key của index entry duy nhất, gồm user key `d` và tag lớn nhất. `d` là một chuỗi ngắn lớn hơn key cuối `c09` của block, do `FindShortSuccessor` tính (mục 6). Với `c15` nó cũng là `d`, với `abc` là `b`, với `user:1001:email` là `v`.
- **Table `user`:** bốn entry theo thứ tự internal key: user key tăng dần, cùng user key thì sequence lớn đứng trước ([storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key)). Bảng dưới đếm phần chung của từng entry.

<div align="center">

| Entry | Internal key | `shared` | `non_shared` | Phần chung với key trước |
|:---|:---|---:|---:|:---|
| e0 | `user:1000:email` @ 4 | 0 | 23 | Restart point: 15 byte user key và 8 byte tag |
| e1 | `user:1000:email` @ 1 | 16 | 7 | 15 byte user key và byte type `01` của tag |
| e2 | `user:1000:name` @ 2 | 10 | 12 | `user:1000:` |
| e3 | `user:1001:email` @ 3 | 8 | 15 | `user:100` |

</div>

Entry e1 chỉ dài 11 byte: `10 07 01`, 7 byte sequence, rồi value `a`. Phiên bản thứ hai của cùng một user key chỉ tốn thêm 7 byte key, vì phần chung chạy qua hết user key và tiếp vào byte type của tag. Byte thứ 17 là byte thấp của sequence, `04` ở e0 và `01` ở e1, nên phần chung dừng ở đó.

Các phép tính ở trên:

```bash
python3 -c '
tag = (1 << 8) | 1
print("tag(seq=1,type=1) =", tag, "->", tag.to_bytes(8, "little").hex(" "))
print("abc entry =", 3 + (3 + 8) + 1)
print("c00 e1 non_shared =", 1 + 8, " entry =", 3 + 9 + 1, " block =", 15 + 13 + 4 + 4)
print("c05 e1 non_shared =", 2 + 8, " entry =", 3 + 10 + 1, " block =", 15 + 14 + 4 + 4)
print("index block =", 3 + 9 + 2 + 4 + 4, " metaindex block =", 4 + 4)
for name, data in (("abc", 15 + 8), ("c00", 36), ("c05", 37), ("user", 81)):
    meta = data + 5; idx = meta + 8 + 5
    print(name, "meta_off =", meta, "index_off =", idx, "file =", idx + 22 + 5 + 48)
print("kMaxSequenceNumber =", (1 << 56) - 1)
print("user e0 non_shared =", len("user:1000:email") + 8, " e1 shared =", len("user:1000:email") + 1,
      " e1 non_shared =", 23 - 16)
print("user e2 shared =", len("user:1000:"), " non_shared =", len("name") + 8,
      " e3 shared =", len("user:100"), " non_shared =", len("1:email") + 8)
print("user block =", 27 + 11 + 16 + 19 + 4 + 4)
'
# -> tag(seq=1,type=1) = 257 -> 01 01 00 00 00 00 00 00
# -> abc entry = 15
# -> c00 e1 non_shared = 9  entry = 13  block = 36
# -> c05 e1 non_shared = 10  entry = 14  block = 37
# -> index block = 22  metaindex block = 8
# -> abc meta_off = 28 index_off = 41 file = 116
# -> c00 meta_off = 41 index_off = 54 file = 129
# -> c05 meta_off = 42 index_off = 55 file = 130
# -> user meta_off = 86 index_off = 99 file = 174
# -> kMaxSequenceNumber = 72057594037927935
# -> user e0 non_shared = 23  e1 shared = 16  e1 non_shared = 7
# -> user e2 shared = 10  non_shared = 12  e3 shared = 8  non_shared = 15
# -> user block = 81
```

### 4.2. Restart point

> **Cứ 16 entry, `BlockBuilder` ghi trọn key một lần và ghi offset của entry đó vào mảng restart ở cuối block.** Entry đó gọi là restart point. Giải một restart point không cần entry nào đứng trước, nên bên đọc tìm nhị phân được trên các restart point.

Không có restart point thì muốn biết key thứ i phải giải lần lượt từ entry đầu block, vì mỗi entry chỉ ghi phần khác key trước. `BlockBuilder` giữ `counter_`, số entry kể từ restart point gần nhất. Khi `counter_` bằng `block_restart_interval`, `Add` không tính phần chung mà đẩy `buffer_.size()` vào `restarts_` và đặt `counter_ = 0` ([`table/block_builder.cc` dòng 84-88](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L84-L88)). Restart point đầu tiên ở offset 0 có sẵn từ constructor ([dòng 40-44](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L40-L44)). `Finish` ghi từng offset bằng `PutFixed32` rồi ghi số phần tử ([dòng 61-69](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L61-L69)). `block_restart_interval` mặc định là 16 ([`include/leveldb/options.h` dòng 102-105](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L102-L105)). Index block dùng 1 (mục 6).

Lab dưới đây chạy cả bản Release lẫn bản Debug của LevelDB. Bản Debug build từ cùng source vào thư mục `dbg/` bằng hai lệnh dưới đây, chạy trong thư mục lab, và mục 9 dùng lại bản này. Cờ `-fmacro-prefix-map` bỏ đường dẫn của thư mục lab khỏi `__FILE__`, nên dòng `assert` in đường dẫn tương đối.

```bash
cmake -S leveldb-1.23 -B dbg -DCMAKE_BUILD_TYPE=Debug -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF "-DCMAKE_CXX_FLAGS=-fmacro-prefix-map=$PWD/="
cmake --build dbg -j8
```

Chương trình dưới đây có hai phần. Phần 1 dựng block 40 key `key000` tới `key039` với khoảng restart 16, ghi block ra file và in mảng restart. Phần 2 dựng block 1000 key `user000000` tới `user000999` với khoảng restart từ 1 tới 128, rồi in số restart, cỡ block và số lần gọi `Compare` trong lúc `Add`. Chương trình dùng thẳng `BlockBuilder` với user key, không qua table. Khối Output chạy nó với bản Release, rồi với bản Debug và chỉ in phần 2.

<details>
<summary>Code</summary>

```cpp
// Part 1: build one block of 40 entries key000..key039 with
// block_restart_interval = 16, write it to restart.blk, print the restart
// array and the first varint (shared) of the entry at each restart offset.
// Part 2: 1000 keys user000000..user000999 in one block for several
// block_restart_interval values: block size, and Compare calls made by
// BlockBuilder::Add (an assert, so 0 in Release and 999 in Debug).
// Build and run, Release library (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG
//   -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//   -I leveldb-1.23/build/include restart_dump.cpp
//   leveldb-1.23/build/libleveldb.a -o restart_dump && ./restart_dump
// Debug library built in dbg/ (one line, no -DNDEBUG):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//   -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//   -I dbg/include restart_dump.cpp dbg/libleveldb.a -o restart_dump_dbg
//   && ./restart_dump_dbg
#include <cstdio>
#include <string>
#include <vector>

#include "leveldb/comparator.h"
#include "leveldb/options.h"
#include "table/block_builder.h"
#include "util/coding.h"

// Bytewise order, counts every Compare call.
class counting_cmp : public leveldb::Comparator {
 public:
  mutable long n = 0;
  int Compare(const leveldb::Slice& a, const leveldb::Slice& b) const override {
    ++n;
    return leveldb::BytewiseComparator()->Compare(a, b);
  }
  const char* Name() const override { return "leveldb.BytewiseComparator"; }
  void FindShortestSeparator(std::string*, const leveldb::Slice&) const override {}
  void FindShortSuccessor(std::string*) const override {}
};

static std::string build(const std::vector<std::string>& keys, int interval,
                         const leveldb::Comparator* cmp) {
  leveldb::Options opt;
  opt.comparator = cmp;
  opt.block_restart_interval = interval;
  leveldb::BlockBuilder b(&opt);
  for (const auto& k : keys) b.Add(k, "v");
  return b.Finish().ToString();
}

static void part1() {
  std::vector<std::string> keys;
  char buf[16];
  for (int i = 0; i < 40; i++) {
    std::snprintf(buf, sizeof(buf), "key%03d", i);
    keys.push_back(buf);
  }
  counting_cmp cmp;
  std::string blk = build(keys, 16, &cmp);
  FILE* f = std::fopen("restart.blk", "wb");
  std::fwrite(blk.data(), 1, blk.size(), f);
  std::fclose(f);
  uint32_t num = leveldb::DecodeFixed32(blk.data() + blk.size() - 4);
  size_t arr = blk.size() - 4 - 4 * num;
  std::printf("block size=%zu num_restarts=%u restart_array_offset=%zu\n",
              blk.size(), num, arr);
  for (uint32_t i = 0; i < num; i++) {
    uint32_t off = leveldb::DecodeFixed32(blk.data() + arr + 4 * i);
    uint32_t shared = 0, non_shared = 0;
    const char* p = blk.data() + off;
    p = leveldb::GetVarint32Ptr(p, blk.data() + arr, &shared);
    p = leveldb::GetVarint32Ptr(p, blk.data() + arr, &non_shared);
    std::printf("restart[%u] offset=%u shared=%u non_shared=%u key_delta=%.*s\n",
                i, off, shared, non_shared, (int)non_shared, p + 1);
  }
}

static void part2() {
  std::vector<std::string> keys;
  char buf[16];
  for (int i = 0; i < 1000; i++) {
    std::snprintf(buf, sizeof(buf), "user%06d", i);
    keys.push_back(buf);
  }
  std::printf("interval restarts size build_cmps\n");
  for (int interval : {1, 2, 4, 8, 16, 32, 64, 128}) {
    counting_cmp cmp;
    std::string blk = build(keys, interval, &cmp);
    std::printf("%8d %8u %5zu %10ld\n", interval,
                leveldb::DecodeFixed32(blk.data() + blk.size() - 4),
                blk.size(), cmp.n);
  }
}

int main() {
  part1();
  part2();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include restart_dump.cpp leveldb-1.23/build/libleveldb.a -o restart_dump && ./restart_dump
# -> block size=234 num_restarts=3 restart_array_offset=218
# -> restart[0] offset=0 shared=0 non_shared=6 key_delta=key000
# -> restart[1] offset=86 shared=0 non_shared=6 key_delta=key016
# -> restart[2] offset=173 shared=0 non_shared=6 key_delta=key032
# -> interval restarts size build_cmps
# ->        1     1000 18004          0
# ->        2      500 11504          0
# ->        4      250  8304          0
# ->        8      125  6709          0
# ->       16       63  5917          0
# ->       32       32  5521          0
# ->       64       16  5317          0
# ->      128        8  5215          0
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I dbg/include restart_dump.cpp dbg/libleveldb.a -o restart_dump_dbg && ./restart_dump_dbg | sed -n '5,$p'
# -> interval restarts size build_cmps
# ->        1     1000 18004        999
# ->        2      500 11504        999
# ->        4      250  8304        999
# ->        8      125  6709        999
# ->       16       63  5917        999
# ->       32       32  5521        999
# ->       64       16  5317        999
# ->      128        8  5215        999
xxd -g1 -l 16 restart.blk
# -> 00000000: 00 06 01 6b 65 79 30 30 30 76 05 01 01 31 76 05  ...key000v...1v.
xxd -g1 -s 80 -l 16 restart.blk
# -> 00000050: 76 05 01 01 35 76 00 06 01 6b 65 79 30 31 36 76  v...5v...key016v
xxd -g1 -s 208 restart.blk
# -> 000000d0: 05 01 01 38 76 05 01 01 39 76 00 00 00 00 56 00  ...8v...9v....V.
# -> 000000e0: 00 00 ad 00 00 00 03 00 00 00                    ..........
```

</details>

Đọc output:

- **`block size=234 num_restarts=3 restart_array_offset=218`:** 218 byte entry, 3 offset fixed32 và 4 byte số restart. Ba restart point ở offset 0, 86 và 173 là `key000`, `key016` và `key032`, mỗi entry có `shared=0` và key delta là cả key 6 byte.
- **Dòng `xxd` đầu:** entry `key000` là `00 06 01`, `key000`, `76`, tổng 10 byte. Entry `key001` là `05 01 01 31 76`: chung 5 byte `key00`, chỉ ghi `1`.
- **Dòng `xxd` thứ hai:** ở offset 86, entry `key016` là `00 06 01` và cả key. Phần chung `key01` với `key015` có sẵn nhưng không được dùng, vì đây là restart point.
- **Dòng `xxd` cuối:** hai entry cuối `key038`, `key039`, rồi mảng restart `00 00 00 00` (0), `56 00 00 00` (86), `ad 00 00 00` (173), rồi `03 00 00 00` (3).
- **Offset 86** = 10 byte của `key000`, 9 entry 5 byte (`key001` tới `key009`), 6 byte của `key010`, 5 entry 5 byte (`key011` tới `key015`). `key010` chỉ chung 4 byte `key0` với `key009`.
- **Cột `size` của phần 2:** khoảng restart 1 thì mọi entry là restart point, mỗi entry 14 byte cộng 4 byte offset: 18004 byte. Khoảng restart 16 cho 5917 byte, khoảng 128 cho 5215 byte. Khoảng restart càng nhỏ thì càng nhiều entry ghi trọn key 10 byte và càng nhiều offset 4 byte.
- **`build_cmps`:** bản Release in 0, bản Debug in 999. Đó là `assert` kiểm key tăng dần ở mỗi `Add` trừ lần đầu ([`table/block_builder.cc` dòng 75-76](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L75-L76)). `assert` này nằm trong `libleveldb.a`, nên bản thư viện quyết định nó có chạy hay không. Bản Release không kiểm thứ tự key, mục 9 cho thấy hậu quả. Lệnh `sed` bỏ 4 dòng của phần 1 ở bản Debug, vì chúng giống bản Release.

Mô hình Python dưới đây tính lại số restart và cỡ block từ quy tắc mã hoá entry, không dùng code LevelDB.

<details>
<summary>Code</summary>

```python
# size_model.py: block size and number of restart points for 1000 keys
# user000000..user000999 (value "v"), recomputed without LevelDB code.
# Run: python3 -I size_model.py

def vlen(n):
    return 1 if n < 128 else 2

def block_size(keys, k):
    size, prev, restarts = 0, b'', 0
    for i, key in enumerate(keys):
        if i % k == 0:
            shared, restarts = 0, restarts + 1
        else:
            shared = 0
            while shared < min(len(prev), len(key)) and prev[shared] == key[shared]:
                shared += 1
        non_shared = len(key) - shared
        size += vlen(shared) + vlen(non_shared) + vlen(1) + non_shared + 1
        prev = key
    return size + 4 * restarts + 4, restarts

keys = [b'user%06d' % i for i in range(1000)]
print('interval restarts size')
for k in (1, 2, 4, 8, 16, 32, 64, 128):
    size, r = block_size(keys, k)
    print('%8d %8d %5d' % (k, r, size))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I size_model.py
# -> interval restarts size
# ->        1     1000 18004
# ->        2      500 11504
# ->        4      250  8304
# ->        8      125  6709
# ->       16       63  5917
# ->       32       32  5521
# ->       64       16  5317
# ->      128        8  5215
```

</details>

Ba cột khớp từng số với chương trình C++ ở cả 8 dòng.

Các phép tính ở trên:

```bash
python3 -c '
import math
keys = ["key%03d" % i for i in range(40)]
off, offs, prev = 0, [], ""
for i, k in enumerate(keys):
    s = 0
    if i % 16:
        while prev[s] == k[s]: s += 1
    offs.append(off); off += 3 + (6 - s) + 1; prev = k
print("offsets of key001, key016, key017, key032, key033, key039 =", offs[1], offs[16], offs[17], offs[32], offs[33], offs[39])
print("num_restarts = ceil(40/16) =", math.ceil(40 / 16), " restart_array_offset =", off, " block =", off + 4 * 3 + 4)
print("interval 1 block =", 1000 * (3 + 10 + 1) + 4 * 1000 + 4, " 18004/5917 = %.2f" % (18004 / 5917), " 5917-5215 =", 5917 - 5215)
'
# -> offsets of key001, key016, key017, key032, key033, key039 = 10 86 96 173 183 213
# -> num_restarts = ceil(40/16) = 3  restart_array_offset = 218  block = 234
# -> interval 1 block = 18004  18004/5917 = 3.04  5917-5215 = 702
```

### 4.3. Tìm kiếm trong block

> **`Seek` tìm nhị phân trên các restart point, rồi quét tuyến tính trong một đoạn restart.** Tìm nhị phân lấy restart point cuối cùng có key nhỏ hơn hẳn target. Quét đi từ đó tới key đầu tiên lớn hơn hay bằng target. Với $R$ restart point và khoảng restart $k$, một lần `Seek` trên iterator mới tốn tối đa $\lceil \log_2 R \rceil + k + 1$ lần so sánh. Iterator đang trỏ vào một entry thì so thêm key hiện tại, và lab đo được một lần `Seek` vượt cận đó một lần so sánh.

`Block::Iter::Seek` ([`table/block.cc` dòng 164-227](https://github.com/google/leveldb/blob/1.23/table/block.cc#L164-L227)) chạy hai pha. Iterator mới chưa trỏ vào entry nào, nên đi thẳng vào hai pha:

1. **Pha nhị phân** (dòng 187-208): `left = 0`, `right = R - 1`. Mỗi vòng lấy `mid = (left + right + 1) / 2`, giải entry ở restart point `mid` và so key của nó với target. Key nhỏ hơn target thì `left = mid`, ngược lại `right = mid - 1`. Vòng lặp dừng khi `left == right`.
2. **Pha tuyến tính** (dòng 215-226): `SeekToRestartPoint(left)`, rồi giải từng entry bằng `ParseNextKey` và dừng ở key đầu tiên có `Compare(key, target) >= 0`.

Phép so ở pha nhị phân là nhỏ hơn hẳn (dòng 199). Target bằng đúng key của một restart point thì restart point đó không được chọn làm `left`. Pha tuyến tính khi đó bắt đầu từ restart point trước, đi qua cả k entry của nhóm trước rồi mới gặp target, tốn k + 1 lần so sánh.

Iterator đang trỏ vào một entry thì `Seek` so key hiện tại với target trước ([dòng 171-185](https://github.com/google/leveldb/blob/1.23/table/block.cc#L171-L185)). Bằng thì trả về ngay. Key hiện tại nhỏ hơn target thì pha nhị phân bắt đầu với `left = restart_index_`, restart point của nhóm chứa entry hiện tại. Lớn hơn thì `right = restart_index_`. Sau pha nhị phân, nếu `left` vẫn bằng `restart_index_` và key hiện tại nhỏ hơn target, `Seek` bỏ `SeekToRestartPoint(left)` và quét tiếp từ entry hiện tại (`skip_seek`, [dòng 210-217](https://github.com/google/leveldb/blob/1.23/table/block.cc#L210-L217)). Lần so key hiện tại cộng thêm vào tổng, nên theo source cận của iterator này là $\lceil \log_2 R \rceil + k + 2$.

Chương trình dưới đây ghi lại mọi lần gọi `Compare` trong `Seek` trên block 40 key ở mục 4.2. Nó đọc ba restart key từ mảng restart, rồi chạy lại vòng nhị phân trên danh sách lời gọi `Compare` đã ghi để in `left`, `right` và `mid` sau từng lần so. Lần so nào ở pha nhị phân mà không phải key của restart point `mid` thì chương trình in `(not restart key ...)`. Ba lần `Seek` đầu dùng iterator mới. Hai lần sau dùng iterator đã `Seek` tới `key005` và `key020`, và chỉ in các lần so của lần `Seek` thứ hai. Phần sau sửa một trường của block rồi `Seek` lại, để thấy các bước kiểm của bên đọc. Block được dựng thẳng bằng `Block`, không qua `ReadBlock`, nên không có CRC chặn trước.

<details>
<summary>Code</summary>

```cpp
// Trace Block::Iter::Seek on the 40-entry block (key000..key039, value "v",
// block_restart_interval = 16): every Compare call, the binary search state
// replayed from it, Seek on an iterator that already points at an entry,
// then Seek on blocks with one patched field.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG
//   -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//   -I leveldb-1.23/build/include seek_trace.cpp
//   leveldb-1.23/build/libleveldb.a -o seek_trace && ./seek_trace
#include <cstdio>
#include <string>
#include <vector>

#include "leveldb/comparator.h"
#include "leveldb/options.h"
#include "table/block.h"
#include "table/block_builder.h"
#include "table/format.h"
#include "util/coding.h"

struct cmp_call {
  std::string a, b;
  int r;
};

// Bytewise order, records every Compare call.
class logging_cmp : public leveldb::Comparator {
 public:
  mutable std::vector<cmp_call> log;
  int Compare(const leveldb::Slice& a, const leveldb::Slice& b) const override {
    int r = leveldb::BytewiseComparator()->Compare(a, b);
    log.push_back({a.ToString(), b.ToString(), r});
    return r;
  }
  const char* Name() const override { return "leveldb.BytewiseComparator"; }
  void FindShortestSeparator(std::string*, const leveldb::Slice&) const override {}
  void FindShortSuccessor(std::string*) const override {}
};

static const char* sign(int r) {
  if (r < 0) return "<";
  if (r > 0) return ">";
  return "=";
}

static std::string build_block() {
  leveldb::Options opt;
  opt.block_restart_interval = 16;
  leveldb::BlockBuilder b(&opt);
  char buf[16];
  for (int i = 0; i < 40; i++) {
    std::snprintf(buf, sizeof(buf), "key%03d", i);
    b.Add(buf, "v");
  }
  return b.Finish().ToString();
}

// Offsets of all entries, walked with the varint header of each entry.
static std::vector<uint32_t> entry_offsets(const std::string& blk) {
  uint32_t num = leveldb::DecodeFixed32(blk.data() + blk.size() - 4);
  const char* limit = blk.data() + blk.size() - 4 - 4 * num;
  std::vector<uint32_t> offs;
  const char* p = blk.data();
  while (p < limit) {
    offs.push_back(p - blk.data());
    uint32_t shared, non_shared, vlen;
    p = leveldb::GetVarint32Ptr(p, limit, &shared);
    p = leveldb::GetVarint32Ptr(p, limit, &non_shared);
    p = leveldb::GetVarint32Ptr(p, limit, &vlen);
    p += non_shared + vlen;
  }
  return offs;
}

// Full key stored at each restart point (shared = 0 there).
static std::vector<std::string> restart_keys(const std::string& blk) {
  uint32_t num = leveldb::DecodeFixed32(blk.data() + blk.size() - 4);
  size_t arr = blk.size() - 4 - 4 * num;
  std::vector<std::string> keys;
  for (uint32_t i = 0; i < num; i++) {
    const char* p = blk.data() + leveldb::DecodeFixed32(blk.data() + arr + 4 * i);
    keys.push_back(std::string(p + 3, (unsigned char)p[1]));
  }
  return keys;
}

// Replay the local state of Block::Iter::Seek (table/block.cc:164-227) from
// the logged Compare calls. cur < 0: a new iterator. Otherwise the iterator
// was Valid in restart group cur, and the first Compare is its current key
// against the target (171-185).
static void replay(const std::vector<cmp_call>& log,
                   const std::vector<std::string>& rk, int cur) {
  uint32_t left = 0, right = rk.size() - 1;
  int cur_cmp = 0;
  size_t i = 0;
  if (cur >= 0 && !log.empty()) {
    const cmp_call& c = log[0];
    cur_cmp = c.r;
    if (c.r < 0) {
      left = cur;
    } else if (c.r > 0) {
      right = cur;
    }
    std::printf("  current in restart %d  %s %s %s  -> left=%u right=%u\n", cur,
                c.a.c_str(), sign(c.r), c.b.c_str(), left, right);
    i = 1;
  }
  for (; i < log.size(); i++) {
    const cmp_call& c = log[i];
    if (left < right) {
      uint32_t mid = (left + right + 1) / 2;
      std::printf("  bin  left=%u right=%u mid=%u  %s %s %s", left, right, mid,
                  c.a.c_str(), sign(c.r), c.b.c_str());
      if (c.a != rk[mid]) std::printf("  (not restart key %u)", mid);
      if (c.r < 0) left = mid; else right = mid - 1;
      std::printf("  -> left=%u right=%u\n", left, right);
    } else if (cur >= 0 && (int)left == cur && cur_cmp < 0) {
      // skip_seek (210-217): scan goes on from the current entry
      std::printf("  scan from current %s  %s %s %s\n", log[0].a.c_str(),
                  c.a.c_str(), sign(c.r), c.b.c_str());
    } else {
      std::printf("  scan from restart %u  %s %s %s\n", left, c.a.c_str(),
                  sign(c.r), c.b.c_str());
    }
  }
}

static void print_end(const logging_cmp& cmp, leveldb::Iterator* it) {
  std::printf("  compares=%zu valid=%d key=%s status=%s\n", cmp.log.size(),
              it->Valid(), it->Valid() ? it->key().ToString().c_str() : "-",
              it->status().ToString().c_str());
}

static void trace(const std::string& blk, const std::string& target,
                  bool replay_log) {
  logging_cmp cmp;
  leveldb::BlockContents contents{leveldb::Slice(blk), false, false};
  leveldb::Block block(contents);
  leveldb::Iterator* it = block.NewIterator(&cmp);
  it->Seek(target);
  std::printf("Seek(\"%s\")\n", target.c_str());
  if (replay_log) {
    replay(cmp.log, restart_keys(blk), -1);
  } else {
    for (const auto& c : cmp.log) {
      std::printf("  %s %s %s\n", c.a.c_str(), sign(c.r), c.b.c_str());
    }
  }
  print_end(cmp, it);
  delete it;
}

// Seek(first), clear the log, then Seek(target) on the same iterator.
static void trace_reuse(const std::string& blk, const std::string& first,
                        const std::string& target) {
  logging_cmp cmp;
  leveldb::BlockContents contents{leveldb::Slice(blk), false, false};
  leveldb::Block block(contents);
  leveldb::Iterator* it = block.NewIterator(&cmp);
  it->Seek(first);
  std::vector<std::string> rk = restart_keys(blk);
  // restart group of the current entry: last restart key <= current key
  int cur = 0;
  for (size_t i = 0; i < rk.size(); i++) {
    if (rk[i] <= it->key().ToString()) cur = i;
  }
  cmp.log.clear();
  it->Seek(target);
  std::printf("Seek(\"%s\"), then Seek(\"%s\") on the same iterator\n",
              first.c_str(), target.c_str());
  replay(cmp.log, rk, cur);
  print_end(cmp, it);
  delete it;
}

static std::string patch32(std::string blk, size_t off, uint32_t v) {
  std::printf("patch fixed32 at %zu: %u -> %u\n", off,
              leveldb::DecodeFixed32(blk.data() + off), v);
  leveldb::EncodeFixed32(&blk[off], v);
  return blk;
}

int main() {
  const std::string blk = build_block();
  const size_t arr = blk.size() - 4 - 4 * 3;
  std::vector<uint32_t> offs = entry_offsets(blk);
  std::printf("block size=%zu entries=%zu restart_array_offset=%zu\n",
              blk.size(), offs.size(), arr);
  trace(blk, "key025", true);
  trace(blk, "key0255", true);
  trace(blk, "a", true);
  trace_reuse(blk, "key005", "key032");
  trace_reuse(blk, "key020", "key025");

  std::printf("\n(a1) restart[1] points to key017 (shared != 0)\n");
  std::string bad = patch32(blk, arr + 4, offs[17]);
  trace(bad, "key025", false);
  std::printf("(a2) restart[0] points to key001 (shared != 0)\n");
  bad = patch32(blk, arr, offs[1]);
  trace(bad, "a", false);
  std::printf("(a3) restart[2] points to key033, Seek never reads it\n");
  bad = patch32(blk, arr + 8, offs[33]);
  trace(bad, "key005", false);

  const uint32_t max_allowed = (blk.size() - 4) / 4;
  std::printf("\n(b) max_restarts_allowed=%u\n", max_allowed);
  bad = patch32(blk, blk.size() - 4, max_allowed + 1);
  trace(bad, "key025", false);
  bad = patch32(blk, blk.size() - 4, max_allowed);
  trace(bad, "key025", false);

  std::printf("\n(c) non_shared of key039 (entry at %u) set to 127\n", offs[39]);
  bad = blk;
  std::printf("patch byte at %u: %u -> 127\n", offs[39] + 1,
              (unsigned char)bad[offs[39] + 1]);
  bad[offs[39] + 1] = 127;
  trace(bad, "key039", false);

  std::printf("\n(d) num_restarts set to 0\n");
  bad = patch32(blk, blk.size() - 4, 0);
  trace(bad, "key025", false);

  std::printf("\n(e) block cut to its first 3 bytes\n");
  trace(blk.substr(0, 3), "key025", false);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include seek_trace.cpp leveldb-1.23/build/libleveldb.a -o seek_trace && ./seek_trace
# -> block size=234 entries=40 restart_array_offset=218
# -> Seek("key025")
# ->   bin  left=0 right=2 mid=1  key016 < key025  -> left=1 right=2
# ->   bin  left=1 right=2 mid=2  key032 > key025  -> left=1 right=1
# ->   scan from restart 1  key016 < key025
# ->   scan from restart 1  key017 < key025
# ->   scan from restart 1  key018 < key025
# ->   scan from restart 1  key019 < key025
# ->   scan from restart 1  key020 < key025
# ->   scan from restart 1  key021 < key025
# ->   scan from restart 1  key022 < key025
# ->   scan from restart 1  key023 < key025
# ->   scan from restart 1  key024 < key025
# ->   scan from restart 1  key025 = key025
# ->   compares=12 valid=1 key=key025 status=OK
# -> Seek("key0255")
# ->   bin  left=0 right=2 mid=1  key016 < key0255  -> left=1 right=2
# ->   bin  left=1 right=2 mid=2  key032 > key0255  -> left=1 right=1
# ->   scan from restart 1  key016 < key0255
# ->   scan from restart 1  key017 < key0255
# ->   scan from restart 1  key018 < key0255
# ->   scan from restart 1  key019 < key0255
# ->   scan from restart 1  key020 < key0255
# ->   scan from restart 1  key021 < key0255
# ->   scan from restart 1  key022 < key0255
# ->   scan from restart 1  key023 < key0255
# ->   scan from restart 1  key024 < key0255
# ->   scan from restart 1  key025 < key0255
# ->   scan from restart 1  key026 > key0255
# ->   compares=13 valid=1 key=key026 status=OK
# -> Seek("a")
# ->   bin  left=0 right=2 mid=1  key016 > a  -> left=0 right=0
# ->   scan from restart 0  key000 > a
# ->   compares=2 valid=1 key=key000 status=OK
# -> Seek("key005"), then Seek("key032") on the same iterator
# ->   current in restart 0  key005 < key032  -> left=0 right=2
# ->   bin  left=0 right=2 mid=1  key016 < key032  -> left=1 right=2
# ->   bin  left=1 right=2 mid=2  key032 = key032  -> left=1 right=1
# ->   scan from restart 1  key016 < key032
# ->   scan from restart 1  key017 < key032
# ->   scan from restart 1  key018 < key032
# ->   scan from restart 1  key019 < key032
# ->   scan from restart 1  key020 < key032
# ->   scan from restart 1  key021 < key032
# ->   scan from restart 1  key022 < key032
# ->   scan from restart 1  key023 < key032
# ->   scan from restart 1  key024 < key032
# ->   scan from restart 1  key025 < key032
# ->   scan from restart 1  key026 < key032
# ->   scan from restart 1  key027 < key032
# ->   scan from restart 1  key028 < key032
# ->   scan from restart 1  key029 < key032
# ->   scan from restart 1  key030 < key032
# ->   scan from restart 1  key031 < key032
# ->   scan from restart 1  key032 = key032
# ->   compares=20 valid=1 key=key032 status=OK
# -> Seek("key020"), then Seek("key025") on the same iterator
# ->   current in restart 1  key020 < key025  -> left=1 right=2
# ->   bin  left=1 right=2 mid=2  key032 > key025  -> left=1 right=1
# ->   scan from current key020  key021 < key025
# ->   scan from current key020  key022 < key025
# ->   scan from current key020  key023 < key025
# ->   scan from current key020  key024 < key025
# ->   scan from current key020  key025 = key025
# ->   compares=7 valid=1 key=key025 status=OK
# ->
# -> (a1) restart[1] points to key017 (shared != 0)
# -> patch fixed32 at 222: 86 -> 96
# -> Seek("key025")
# ->   compares=0 valid=0 key=- status=Corruption: bad entry in block
# -> (a2) restart[0] points to key001 (shared != 0)
# -> patch fixed32 at 218: 0 -> 10
# -> Seek("a")
# ->   key016 > a
# ->   compares=1 valid=0 key=- status=Corruption: bad entry in block
# -> (a3) restart[2] points to key033, Seek never reads it
# -> patch fixed32 at 226: 173 -> 183
# -> Seek("key005")
# ->   key016 > key005
# ->   key000 < key005
# ->   key001 < key005
# ->   key002 < key005
# ->   key003 < key005
# ->   key004 < key005
# ->   key005 = key005
# ->   compares=7 valid=1 key=key005 status=OK
# ->
# -> (b) max_restarts_allowed=57
# -> patch fixed32 at 230: 3 -> 58
# -> Seek("key025")
# ->   compares=0 valid=0 key=- status=Corruption: bad block contents
# -> patch fixed32 at 230: 3 -> 57
# -> Seek("key025")
# ->   compares=0 valid=0 key=- status=Corruption: bad entry in block
# ->
# -> (c) non_shared of key039 (entry at 213) set to 127
# -> patch byte at 214: 1 -> 127
# -> Seek("key039")
# ->   key016 < key039
# ->   key032 < key039
# ->   key032 < key039
# ->   key033 < key039
# ->   key034 < key039
# ->   key035 < key039
# ->   key036 < key039
# ->   key037 < key039
# ->   key038 < key039
# ->   compares=9 valid=0 key=- status=Corruption: bad entry in block
# ->
# -> (d) num_restarts set to 0
# -> patch fixed32 at 230: 3 -> 0
# -> Seek("key025")
# ->   compares=0 valid=0 key=- status=OK
# ->
# -> (e) block cut to its first 3 bytes
# -> Seek("key025")
# ->   compares=0 valid=0 key=- status=Corruption: bad block contents
```

</details>

Đọc output, năm lần `Seek` trên block đúng:

- **`Seek("key025")`:** $R = 3$, `left = 0`, `right = 2`. Vòng 1 lấy `mid = 1`, `key016 < key025` nên `left = 1`. Vòng 2 lấy `mid = 2`, `key032 > key025` nên `right = 1`. Pha tuyến tính quét `key016` tới `key025`, 10 lần, dừng ở dấu `=`. Tổng 12 lần.
- **`Seek("key0255")`:** cùng hai vòng nhị phân, quét `key016` tới `key026`, 11 lần, dừng ở `key026` vì nó lớn hơn target. Iterator trỏ vào `key026`, key nhỏ nhất ≥ target. Tổng 13 lần.
- **`Seek("a")`:** vòng 1 thấy `key016 > a` nên `right = 0`. Quét từ restart point 0, `key000 > a` thì dừng. Tổng 2 lần. Restart point 0 không bao giờ được so ở pha nhị phân, vì `mid` luôn ≥ 1.
- **`Seek("key032")` từ `key005`:** lần so đầu là key hiện tại với target. `key005 < key032` nên `left = 0`, restart point của `key005`, và khoảng tìm không hẹp lại. Hai vòng nhị phân cho `left = 1`, khác `restart_index_` = 0, nên pha tuyến tính quét lại từ restart point 1: `key016` tới `key032`, 17 lần. Tổng 1 + 2 + 17 = 20 lần, hơn cận 19 của iterator mới và bằng cận $\lceil \log_2 3 \rceil + 16 + 2$.
- **`Seek("key025")` từ `key020`:** `key020 < key025` nên `left = 1`. Một vòng nhị phân cho `right = 1`. `left` bằng `restart_index_` và key hiện tại nhỏ hơn target, nên pha tuyến tính quét tiếp từ `key021`, không quay về `key016`. Tổng 1 + 1 + 5 = 7 lần, so với 12 lần của cùng target trên iterator mới.
- Không dòng nào có `(not restart key ...)`, nên danh sách lời gọi khớp với vòng nhị phân ở dòng 187-208.

Các ca sửa block cho thấy bên đọc kiểm gì. Bảng dưới gom các bước kiểm của `block.cc`.

<div align="center">

| Bước kiểm | Nơi kiểm | Lỗi khi sai | Ca trong lab |
|:---|:---|:---|:---|
| Cỡ block ≥ 4 byte | Constructor của `Block`, rồi `NewIterator` | `Corruption: bad block contents` | (e) |
| `num_restarts` ≤ (cỡ block - 4) / 4 | Constructor của `Block`, rồi `NewIterator` | `Corruption: bad block contents` | (b) 58 |
| `num_restarts` khác 0 | `NewIterator`, dòng 284-286 | Không báo lỗi: iterator rỗng, status `OK` | (d) |
| Đầu entry có ít nhất 3 byte, varint giải được, key delta và value nằm trong vùng entry | `DecodeEntry` | `Corruption: bad entry in block` | (b) 57, (c) |
| Restart point đọc ở pha nhị phân có `shared` = 0 | `Seek`, dòng 194-197 | `Corruption: bad entry in block` | (a1) |
| `shared` không lớn hơn độ dài key trước | `ParseNextKey`, dòng 264-266 | `Corruption: bad entry in block` | (a2) |

</div>

Đọc output, các ca lỗi:

- **(a1)** `restarts[1]` đổi từ 86 thành 96, offset của `key017` có `shared` = 5. Vòng nhị phân đầu tiên đọc restart point 1, thấy `shared` khác 0 và dừng trước khi gọi `Compare`. Chuỗi lỗi ở [dòng 242-248](https://github.com/google/leveldb/blob/1.23/table/block.cc#L242-L248).
- **(a2)** `restarts[0]` đổi thành 10, offset của `key001`. `Seek("a")` chỉ đọc restart point 1 ở pha nhị phân. Lỗi đến ở pha tuyến tính: `SeekToRestartPoint(0)` xoá key hiện tại, rồi `ParseNextKey` gặp `shared` = 5, lớn hơn độ dài 0 của key trước vừa bị xoá.
- **(a3)** `restarts[2]` đổi thành 183, offset của `key033`. `Seek("key005")` không đọc restart point 2 nên vẫn tìm đúng, status `OK`. Không bước nào kiểm cả mảng restart lúc tạo block hay iterator. Constructor chỉ kiểm cỡ block và `num_restarts` ([dòng 25-40](https://github.com/google/leveldb/blob/1.23/table/block.cc#L25-L40)).
- **(b)** Giới hạn là (234 - 4) / 4 = 57. Với 58, constructor đặt `size_ = 0` và `NewIterator` trả iterator lỗi `bad block contents` ([dòng 280-283](https://github.com/google/leveldb/blob/1.23/table/block.cc#L280-L283)). Với 57, block qua được constructor, nhưng vùng entry chỉ còn 2 byte. Mọi `DecodeEntry` thấy ít hơn 3 byte ([dòng 58](https://github.com/google/leveldb/blob/1.23/table/block.cc#L58)), nên ra `bad entry in block`.
- **(c)** Byte `non_shared` của `key039` đổi từ 1 thành 127. `DecodeEntry` thấy chỉ còn 2 byte tới cuối vùng entry mà `non_shared + value_length` = 128 ([dòng 71-73](https://github.com/google/leveldb/blob/1.23/table/block.cc#L71-L73)). `Seek("key039")` quét tới `key038` rồi gặp lỗi ở entry kế tiếp, sau 9 lần so sánh.
- **(d)** `num_restarts` đổi từ 3 thành 0. Constructor nhận block, vì 0 ≤ 57. `NewIterator` thấy 0 restart point và trả iterator rỗng ([dòng 284-286](https://github.com/google/leveldb/blob/1.23/table/block.cc#L284-L286)). Không key nào đọc được, dù 218 byte entry của 40 key vẫn nằm trong block, và status vẫn `OK`.
- **(e)** Block chỉ còn 3 byte đầu, ngắn hơn trường `num_restarts` 4 byte. Constructor đặt `size_ = 0` mà không đọc `num_restarts` ([dòng 29-30](https://github.com/google/leveldb/blob/1.23/table/block.cc#L29-L30)). `NewIterator` trả iterator lỗi `bad block contents`, như ca (b) 58.

Ba loại lỗi trong entry cho cùng chuỗi `bad entry in block`. Chuỗi riêng `bad block contents` chỉ đến từ block ngắn hơn 4 byte hay `num_restarts` quá lớn so với cỡ block. `num_restarts` bằng 0 thì không báo lỗi gì: block đọc như block rỗng.

Chương trình dưới đây đo số lần so sánh mỗi `Seek` theo khoảng restart, trên block 1000 key `user000000` tới `user000999` của mục 4.2. Nó `Seek` mọi key có mặt và 1000 key vắng, mỗi lần một iterator mới, và đếm số lần gọi `Compare`. Key vắng thứ i là key thứ i nối thêm chữ `5`, nằm giữa key i và key i + 1. Cột `wrong` đếm số lần `Seek` dừng sai chỗ hay trả status lỗi.

<details>
<summary>Code</summary>

```cpp
// 1000 keys user000000..user000999 (value "v") in one block for several
// block_restart_interval values. Seek every present key and 1000 absent keys
// (key i + "5", between key i and key i+1), a new iterator for each Seek,
// and count Compare calls per Seek.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG
//   -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//   -I leveldb-1.23/build/include seek_cost.cpp
//   leveldb-1.23/build/libleveldb.a -o seek_cost && ./seek_cost
#include <cstdio>
#include <string>
#include <vector>

#include "leveldb/comparator.h"
#include "leveldb/options.h"
#include "table/block.h"
#include "table/block_builder.h"
#include "table/format.h"
#include "util/coding.h"

// Bytewise order, counts every Compare call.
class counting_cmp : public leveldb::Comparator {
 public:
  mutable long n = 0;
  int Compare(const leveldb::Slice& a, const leveldb::Slice& b) const override {
    ++n;
    return leveldb::BytewiseComparator()->Compare(a, b);
  }
  const char* Name() const override { return "leveldb.BytewiseComparator"; }
  void FindShortestSeparator(std::string*, const leveldb::Slice&) const override {}
  void FindShortSuccessor(std::string*) const override {}
};

static std::string build(const std::vector<std::string>& keys, int interval,
                         const leveldb::Comparator* cmp) {
  leveldb::Options opt;
  opt.comparator = cmp;
  opt.block_restart_interval = interval;
  leveldb::BlockBuilder b(&opt);
  for (const auto& k : keys) b.Add(k, "v");
  return b.Finish().ToString();
}

int main() {
  std::vector<std::string> keys, absent;
  char buf[16];
  for (int i = 0; i < 1000; i++) {
    std::snprintf(buf, sizeof(buf), "user%06d", i);
    keys.push_back(buf);
    absent.push_back(std::string(buf) + "5");  // between key i and key i+1
  }
  std::printf("interval restarts present_mean present_max absent_mean "
              "absent_max wrong\n");
  for (int interval : {1, 2, 4, 8, 16, 32, 64, 128}) {
    counting_cmp cmp;
    std::string blk = build(keys, interval, &cmp);
    leveldb::BlockContents contents{leveldb::Slice(blk), false, false};
    leveldb::Block block(contents);
    long sum[2] = {0, 0}, max[2] = {0, 0}, bad = 0;
    for (int set = 0; set < 2; set++) {
      for (int i = 0; i < 1000; i++) {
        const std::string& target = set == 0 ? keys[i] : absent[i];
        leveldb::Iterator* it = block.NewIterator(&cmp);
        cmp.n = 0;
        it->Seek(target);
        long c = cmp.n;
        // expected position: the key itself, or the next key, or end
        bool ok;
        if (set == 0) {
          ok = it->Valid() && it->key() == target;
        } else if (i < 999) {
          ok = it->Valid() && it->key() == keys[i + 1];
        } else {
          ok = !it->Valid();
        }
        if (!ok || !it->status().ok()) bad++;
        sum[set] += c;
        if (c > max[set]) max[set] = c;
        delete it;
      }
    }
    std::printf("%8d %8u %12.3f %11ld %11.3f %10ld %5ld\n", interval,
                leveldb::DecodeFixed32(blk.data() + blk.size() - 4),
                sum[0] / 1000.0, max[0], sum[1] / 1000.0, max[1], bad);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include seek_cost.cpp leveldb-1.23/build/libleveldb.a -o seek_cost && ./seek_cost
# -> interval restarts present_mean present_max absent_mean absent_max wrong
# ->        1     1000       11.974          12      11.975         12     0
# ->        2      500       11.473          12      11.475         12     0
# ->        4      250       11.471          13      11.475         13     0
# ->        8      125       12.467          16      12.475         16     0
# ->       16       63       15.443          23      15.451         23     0
# ->       32       32       22.396          38      22.403         38     0
# ->       64       16       36.980          69      37.019         69     0
# ->      128        8       67.148         132      67.251        132     0
```

</details>

Mô hình Python dưới đây mô phỏng đúng hai pha trên danh sách key, không dùng code LevelDB. Ngoài các cột của bản C++, nó in số vòng nhị phân ít nhất và nhiều nhất (`bin_min`, `bin_max`), số lần quét nhiều nhất (`lin_max`), và hai ước lượng `est_mean`, `est_max`.

<details>
<summary>Code</summary>

```python
# seek_model.py: Compare calls of Block::Iter::Seek with a new iterator, for
# 1000 keys user000000..user000999 and 1000 absent keys (key + "5"),
# recomputed without LevelDB code.
# Run: python3 -I seek_model.py
import math

def seek(keys, k, target):
    # binary search over restart keys for the last one < target, then scan
    rkeys = keys[::k]
    left, right, nbin = 0, len(rkeys) - 1, 0
    while left < right:
        mid = (left + right + 1) // 2
        nbin += 1
        if rkeys[mid] < target:
            left = mid
        else:
            right = mid - 1
    nlin = 0
    for key in keys[left * k:]:
        nlin += 1
        if key >= target:
            break
    return nbin, nlin

keys = [b'user%06d' % i for i in range(1000)]
absent = [key + b'5' for key in keys]
print('interval restarts present_mean present_max absent_mean absent_max'
      ' bin_min bin_max lin_max est_mean est_max')
for k in (1, 2, 4, 8, 16, 32, 64, 128):
    r = math.ceil(len(keys) / k)
    res = {}
    for name, targets in (('p', keys), ('a', absent)):
        res[name] = [seek(keys, k, t) for t in targets]
    tot = {n: [b + l for b, l in c] for n, c in res.items()}
    allc = res['p'] + res['a']
    est = math.ceil(math.log2(r))
    print('%8d %8d %12.3f %11d %11.3f %10d %7d %7d %7d %8.1f %7d'
          % (k, r, sum(tot['p']) / 1000, max(tot['p']), sum(tot['a']) / 1000,
             max(tot['a']), min(b for b, _ in allc), max(b for b, _ in allc),
             max(l for _, l in allc), est + (k + 3) / 2, est + k + 1))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I seek_model.py
# -> interval restarts present_mean present_max absent_mean absent_max bin_min bin_max lin_max est_mean est_max
# ->        1     1000       11.974          12      11.975         12       9      10       2     12.0      12
# ->        2      500       11.473          12      11.475         12       8       9       3     11.5      12
# ->        4      250       11.471          13      11.475         13       7       8       5     11.5      13
# ->        8      125       12.467          16      12.475         16       6       7       9     12.5      16
# ->       16       63       15.443          23      15.451         23       5       6      17     15.5      23
# ->       32       32       22.396          38      22.403         38       5       5      33     22.5      38
# ->       64       16       36.980          69      37.019         69       4       4      65     37.5      69
# ->      128        8       67.148         132      67.251        132       3       3     129     68.5     132
```

</details>

Sáu cột đầu khớp từng số với bản C++. Bảng dưới ghép số lần so sánh với cỡ block ở mục 4.2: số lần so sánh trung bình và lớn nhất trong một lần `Seek` key có mặt, và cột `est_max`.

<div align="center">

| Khoảng restart k | Số restart R | Cỡ block (byte) | So sánh trung bình | So sánh lớn nhất | ⌈log₂ R⌉ + k + 1 |
|---:|---:|---:|---:|---:|---:|
| 1 | 1000 | 18004 | 11.974 | 12 | 12 |
| 2 | 500 | 11504 | 11.473 | 12 | 12 |
| 4 | 250 | 8304 | 11.471 | 13 | 13 |
| 8 | 125 | 6709 | 12.467 | 16 | 16 |
| 16 | 63 | 5917 | 15.443 | 23 | 23 |
| 32 | 32 | 5521 | 22.396 | 38 | 38 |
| 64 | 16 | 5317 | 36.980 | 69 | 69 |
| 128 | 8 | 5215 | 67.148 | 132 | 132 |

</div>

Đọc bảng:

- **Số lần so sánh lớn nhất** đúng bằng $\lceil \log_2 R \rceil + k + 1$ ở cả 8 dòng. Pha nhị phân tốn $\lfloor \log_2 R \rfloor$ hay $\lceil \log_2 R \rceil$ vòng tuỳ target (cột `bin_min`, `bin_max` của mô hình Python). Pha tuyến tính tốn tối đa $k + 1$ lần, ở ca target bằng key của một restart point.
- **Số lần trung bình** gần $\lceil \log_2 R \rceil + (k+3)/2$ (cột `est_mean`). Key có mặt ở vị trí $j \geq 1$ trong nhóm tốn $j + 1$ lần quét, key ở restart point tốn $k + 1$ lần. Trung bình trên một nhóm đủ k key là $(k+3)/2$. Ở $k = 128$ ước lượng lệch nhiều nhất (68.5 so với 67.148), vì nhóm cuối chỉ có 104 key chứ không đủ 128.
- **Key vắng** tốn gần như bằng key có mặt (cột `absent_mean`, `absent_max` của bản C++): quét qua các key nhỏ hơn rồi dừng ở key kế tiếp.
- **Đánh đổi:** khoảng 16 cho block 5917 byte và 15.4 lần so sánh trung bình. Khoảng 1 cho block gấp 3.04 lần mà chỉ bớt còn 12 lần. Khoảng 128 tiết kiệm thêm 702 byte nhưng tốn 67 lần.

Các phép tính ở trên:

```bash
python3 -c '
print("Seek(key025) =", 2, "+", 25 - 16 + 1, "=", 2 + 25 - 16 + 1)
print("Seek(key0255) =", 2, "+", 26 - 16 + 1, "=", 2 + 26 - 16 + 1)
print("Seek(a) =", 1, "+", 1, "=", 2)
print("max_restarts_allowed = (234-4)/4 =", (234 - 4) // 4, " restart_offset with 57 =", 234 - (1 + 57) * 4)
print("(c) limit-p =", 218 - (213 + 3), "< non_shared+value_length =", 127 + 1, " compares =", 2 + (38 - 32 + 1))
'
# -> Seek(key025) = 2 + 10 = 12
# -> Seek(key0255) = 2 + 11 = 13
# -> Seek(a) = 1 + 1 = 2
# -> max_restarts_allowed = (234-4)/4 = 57  restart_offset with 57 = 2
# -> (c) limit-p = 2 < non_shared+value_length = 128  compares = 9
python3 -c '
import math
print("key005 then key032 =", 1, "+", 2, "+", 32 - 16 + 1, "=", 1 + 2 + 32 - 16 + 1, " new iterator bound ceil(log2 3)+16+1 =", math.ceil(math.log2(3)) + 16 + 1)
print("key020 then key025 =", 1, "+", 1, "+", 25 - 20, "=", 1 + 1 + 25 - 20)
print("(d) num_restarts 0 <= 57:", 0 <= 57, " (e) block size 3 < 4:", 3 < 4)
'
# -> key005 then key032 = 1 + 2 + 17 = 20  new iterator bound ceil(log2 3)+16+1 = 19
# -> key020 then key025 = 1 + 1 + 5 = 7
# -> (d) num_restarts 0 <= 57: True  (e) block size 3 < 4: True
python3 -c '
import math
for k in (1, 2, 4, 8, 16, 32, 64, 128):
    r = math.ceil(1000 / k)
    lin = (k + 1 + sum(j + 1 for j in range(1, k))) / k
    print("k=%d R=%d log2(R)=%.2f ceil=%d (k+3)/2=%.1f direct_mean=%.1f last_group=%d" % (k, r, math.log2(r), math.ceil(math.log2(r)), (k + 3) / 2, lin, 1000 - (r - 1) * k))
'
# -> k=1 R=1000 log2(R)=9.97 ceil=10 (k+3)/2=2.0 direct_mean=2.0 last_group=1
# -> k=2 R=500 log2(R)=8.97 ceil=9 (k+3)/2=2.5 direct_mean=2.5 last_group=2
# -> k=4 R=250 log2(R)=7.97 ceil=8 (k+3)/2=3.5 direct_mean=3.5 last_group=4
# -> k=8 R=125 log2(R)=6.97 ceil=7 (k+3)/2=5.5 direct_mean=5.5 last_group=8
# -> k=16 R=63 log2(R)=5.98 ceil=6 (k+3)/2=9.5 direct_mean=9.5 last_group=8
# -> k=32 R=32 log2(R)=5.00 ceil=5 (k+3)/2=17.5 direct_mean=17.5 last_group=8
# -> k=64 R=16 log2(R)=4.00 ceil=4 (k+3)/2=33.5 direct_mean=33.5 last_group=40
# -> k=128 R=8 log2(R)=3.00 ceil=3 (k+3)/2=65.5 direct_mean=65.5 last_group=104
```

Lệnh đầu dựng lại số lần so sánh của ba `Seek` trên iterator mới và của ca (b), (c). Offset 96, 10, 183, 213 và 218 ở các ca lỗi là offset của `key017`, `key001`, `key033`, `key039` và cuối vùng entry, tính ở khối tính cuối mục 4.2. Lệnh thứ hai dựng lại 20 và 7 lần so sánh của hai `Seek` trên iterator dùng lại, và điều kiện của ca (d), (e). Lệnh cuối tính $R$, $\log_2 R$, $\lceil \log_2 R \rceil$ và $(k+3)/2$ cho từng k. Cột `direct_mean` cộng trực tiếp số lần quét của từng vị trí trong một nhóm rồi chia cho k, để kiểm công thức $(k+3)/2$. Cột `last_group` là số key của nhóm restart cuối.

### 4.4. Kích thước block

> **`TableBuilder` cắt data block ngay sau entry làm cỡ ước lượng đạt `block_size`. Vì vậy mọi block trừ block cuối dài ít nhất `block_size` byte, và vượt ít hơn cỡ entry cuối cộng 4 byte.** Entry không bao giờ bị chia qua hai block. Một entry lớn hơn `block_size` vẫn nằm trọn trong một block, và block bị cắt ngay sau entry đó.

`TableBuilder::Add` thêm entry vào block trước, rồi mới so `CurrentSizeEstimate()` với `block_size` và gọi `Flush` khi lớn hơn hay bằng ([`table/table_builder.cc` dòng 117-122](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L117-L122)). `CurrentSizeEstimate()` là số byte entry cộng 4 byte mỗi restart point cộng 4 ([`table/block_builder.cc` dòng 55-59](https://github.com/google/leveldb/blob/1.23/table/block_builder.cc#L55-L59)), đúng bằng cỡ mà `Finish` sẽ ghi. Vì vậy block vượt `block_size` ít hơn cỡ entry cuối cộng 4 byte. `block_size` mặc định 4096 và tính trên dữ liệu chưa nén ([`include/leveldb/options.h` dòng 96-100](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L96-L100)): "Note that the block size specified here corresponds to uncompressed data."

Database không dùng nguyên `block_size` người dùng đặt. `SanitizeOptions` kẹp nó vào khoảng 1 KiB tới 4 MiB ([`db/db_impl.cc` dòng 104](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L104)). `TableBuilder` dùng trực tiếp thì không bị kẹp.

Chương trình dưới đây ghi table bằng `TableBuilder` trực tiếp, user key `k00000` trở đi, `block_size` 4096: 100 value 100 byte; 30 value 1000 byte; và 100 value 100 byte trừ value của `k00050` dài 10000 byte. Hai table sau dùng `block_size` 100: một qua `TableBuilder`, một qua database có flush. Lệnh `blocks` của bộ parse ở mục 4.1 giải từng data block và phân loại nó. `cut` là block bị cắt đúng quy tắc trên. `final` là block cuối do `Finish` ghi, nhỏ hơn ngưỡng. Block không thuộc hai loại đó được đếm vào `broken`.

<details>
<summary>Code</summary>

```cpp
// Write tables with TableBuilder (user keys k00000.., no compression, no
// filter) for several value sizes and block_size values, plus one table
// flushed by a DB opened with block_size = 100.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   block_size.cpp leveldb-1.23/build/libleveldb.a -o block_size && ./block_size
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/table_builder.h"
// expose DBImpl::options_ (the sanitized copy) to read it directly
#define private public
#include "db/db_impl.h"
#undef private

static std::string key(int i) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "k%05d", i);
  return buf;
}

static void write_table(const char* name, size_t block_size,
                        const std::vector<size_t>& value_sizes) {
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;
  opt.block_size = block_size;
  leveldb::WritableFile* file = nullptr;
  leveldb::Env::Default()->NewWritableFile(name, &file);
  leveldb::TableBuilder tb(opt, file);
  for (size_t i = 0; i < value_sizes.size(); i++)
    tb.Add(key(i), std::string(value_sizes[i], 'x'));
  leveldb::Status s = tb.Finish();
  file->Close();
  delete file;
  std::printf("%s block_size=%zu entries=%zu status=%s\n", name, block_size,
              value_sizes.size(), s.ToString().c_str());
}

static void db_table(const char* dir, size_t block_size, int n, size_t vsize) {
  leveldb::DestroyDB(dir, leveldb::Options());
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.block_size = block_size;
  leveldb::DB* db = nullptr;
  leveldb::DB::Open(opt, dir, &db);
  for (int i = 0; i < n; i++)
    db->Put(leveldb::WriteOptions(), key(i), std::string(vsize, 'x'));
  auto* impl = static_cast<leveldb::DBImpl*>(db);
  leveldb::Status s = impl->TEST_CompactMemTable();
  std::printf("%s requested block_size=%zu DBImpl::options_.block_size=%zu "
              "entries=%d flush=%s\n", dir, block_size, impl->options_.block_size,
              n, s.ToString().c_str());
  delete db;
}

int main() {
  write_table("tb_100.ldb", 4096, std::vector<size_t>(100, 100));
  write_table("tb_1000.ldb", 4096, std::vector<size_t>(30, 1000));
  std::vector<size_t> mixed(100, 100);
  mixed[50] = 10000;  // one large value in the middle
  write_table("tb_mixed.ldb", 4096, mixed);
  write_table("tb_bs100.ldb", 100, std::vector<size_t>(100, 20));
  db_table("db_bs100", 100, 100, 20);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include block_size.cpp leveldb-1.23/build/libleveldb.a -o block_size && ./block_size
# -> tb_100.ldb block_size=4096 entries=100 status=OK
# -> tb_1000.ldb block_size=4096 entries=30 status=OK
# -> tb_mixed.ldb block_size=4096 entries=100 status=OK
# -> tb_bs100.ldb block_size=100 entries=100 status=OK
# -> db_bs100 requested block_size=100 DBImpl::options_.block_size=1024 entries=100 flush=OK
python3 -I ldb_parse.py blocks tb_100.ldb 4096
# -> data0 off=0 size=4194 entries=40 restarts=3 last_entry=104+0 over=98 cut: before_last=4090 < 4096 <= 4194
# -> data1 off=4199 size=4194 entries=40 restarts=3 last_entry=104+0 over=98 cut: before_last=4090 < 4096 <= 4194
# -> data2 off=8398 size=2103 entries=20 restarts=2 last_entry=104+0 over=-1993 final: 2103 < 4096
# -> data_blocks=3 entries_total=100 cut=2 final=1
python3 -I ldb_parse.py blocks tb_1000.ldb 4096
# -> data0 off=0 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data1 off=5043 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data2 off=10086 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data3 off=15129 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data4 off=20172 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data5 off=25215 size=5038 entries=5 restarts=1 last_entry=1005+0 over=942 cut: before_last=4033 < 4096 <= 5038
# -> data_blocks=6 entries_total=30 cut=6
python3 -I ldb_parse.py blocks tb_mixed.ldb 4096
# -> data0 off=0 size=4194 entries=40 restarts=3 last_entry=104+0 over=98 cut: before_last=4090 < 4096 <= 4194
# -> data1 off=4199 size=11059 entries=11 restarts=1 last_entry=10006+0 over=6963 cut: before_last=1053 < 4096 <= 11059
# -> data2 off=15263 size=4195 entries=40 restarts=3 last_entry=105+0 over=99 cut: before_last=4090 < 4096 <= 4195
# -> data3 off=19463 size=949 entries=9 restarts=1 last_entry=104+0 over=-3147 final: 949 < 4096
# -> data_blocks=4 entries_total=100 cut=3 final=1
python3 -I ldb_parse.py blocks tb_bs100.ldb 100 | sed -n '1,3p;$p'
# -> data0 off=0 size=109 entries=4 restarts=1 last_entry=24+0 over=9 cut: before_last=85 < 100 <= 109
# -> data1 off=114 size=109 entries=4 restarts=1 last_entry=24+0 over=9 cut: before_last=85 < 100 <= 109
# -> data2 off=228 size=110 entries=4 restarts=1 last_entry=24+0 over=10 cut: before_last=86 < 100 <= 110
# -> data_blocks=25 entries_total=100 cut=25
python3 -I ldb_parse.py blocks db_bs100/000005.ldb 1024
# -> data0 off=0 size=1049 entries=32 restarts=2 last_entry=32+0 over=25 cut: before_last=1017 < 1024 <= 1049
# -> data1 off=1054 size=1049 entries=32 restarts=2 last_entry=32+0 over=25 cut: before_last=1017 < 1024 <= 1049
# -> data2 off=2108 size=1048 entries=32 restarts=2 last_entry=32+0 over=24 cut: before_last=1016 < 1024 <= 1048
# -> data3 off=3161 size=141 entries=4 restarts=1 last_entry=32+0 over=-883 final: 141 < 1024
# -> data_blocks=4 entries_total=100 cut=3 final=1
python3 -I ldb_parse.py blocks db_bs100/000005.ldb 100 | tail -1
# -> data_blocks=4 entries_total=100 broken=4
```

</details>

Cột `last_entry=X+Y` là cỡ entry cuối X, và Y = 4 nếu entry cuối mở một restart point mới. `before_last = size - X - Y` là cỡ ước lượng ngay trước entry cuối. `cut` nghĩa là `before_last < block_size <= size`.

Đọc output:

- **`tb_100`:** entry restart point dài 3 + 6 + 100 = 109 byte, entry thường 104 byte. 39 entry cho ước lượng 4090 < 4096, entry thứ 40 đẩy lên 4194 nên block bị cắt, vượt 98 byte. `off=4199` = 4194 + 5 byte trailer.
- **`tb_1000`:** value 1000 byte cần varint 2 byte, entry thường dài 1005 byte. 4 entry cho 4033 byte, entry thứ năm đẩy lên 5038. Mỗi block đúng 5 entry và vượt 942 byte, gần trọn một entry. 30 chia hết cho 5, nên entry cuối cắt block thứ sáu ngay trong `Add`. `Finish` gặp block rỗng và không ghi gì thêm ([`table/table_builder.cc` dòng 129](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L129)).
- **`tb_mixed`:** block 1 có 10 entry nhỏ (ước lượng 1053 byte) rồi entry `k00050` dài 10006 byte. Block dài 11059 byte, vượt 6963 byte. `block_size` không phải giới hạn trên.
- **`tb_bs100`:** `TableBuilder` dùng nguyên `block_size` 100. 3 entry cho 85 byte, entry thứ tư đẩy lên 109, nên có 25 block 4 entry.
- **`db_bs100`:** database đổi 100 thành 1024. Block dài 1049, 1049, 1048 và 141 byte. Kiểm với ngưỡng 1024 thì có 3 block `cut` và 1 block `final`. Kiểm với ngưỡng 100 thì cả 4 block đều `broken`.
- **`entries_total`** bằng số entry đã thêm ở mọi table, và bộ parse `assert` entry cuối mỗi block kết thúc đúng ở đầu mảng restart. Không entry nào bị cắt ngang.

Các phép tính ở trên:

```bash
python3 -c '
def vl(n): return 1 if n < 128 else 2
def block(keys, vsizes, interval=16, tag=0):
    size, prev, r, last = 0, b"", 0, 0
    for i, (k, v) in enumerate(zip(keys, vsizes)):
        k = k + bytes(tag)
        s = 0
        if i % interval:
            while prev[s] == k[s]: s += 1
        else:
            r += 1
        last = vl(s) + vl(len(k) - s) + vl(v) + len(k) - s + v
        size += last; prev = k
    return size + 4 * r + 4, last
K = lambda a, b: [b"k%05d" % i for i in range(a, b)]
print("tb_100 data0 (size, last) =", block(K(0, 40), [100] * 40), " 39 entries =", block(K(0, 39), [100] * 39)[0])
print("tb_1000 data0 =", block(K(0, 5), [1000] * 5), " 4 entries =", block(K(0, 4), [1000] * 4)[0])
print("tb_100 data2 =", block(K(80, 100), [100] * 20))
print("tb_mixed data1 =", block(K(40, 51), [100] * 10 + [10000]), " data2 =", block(K(51, 91), [100] * 40), " data3 =", block(K(91, 100), [100] * 9))
print("tb_bs100 data0 =", block(K(0, 4), [20] * 4), " data2 =", block(K(8, 12), [20] * 4))
print("db_bs100 data0 =", block(K(0, 32), [20] * 32, tag=8), " data2 =", block(K(64, 96), [20] * 32, tag=8), " data3 =", block(K(96, 100), [20] * 4, tag=8))
print("next block offset = 4194 + 5 =", 4194 + 5, "; 5038 + 5 =", 5038 + 5)
for name, over, last in (("tb_100", 98, 104), ("tb_1000", 942, 1005), ("mixed", 6963, 10006), ("bs100", 9, 24), ("db", 25, 32)):
    print(name, "over =", over, "< last_entry + 4 =", last + 4, over < last + 4)
print("blocks: tb_1000 30/5 =", 30 // 5, " tb_bs100 100/4 =", 100 // 4, " db 100-3*32 =", 100 - 3 * 32)
'
# -> tb_100 data0 (size, last) = (4194, 104)  39 entries = 4090
# -> tb_1000 data0 = (5038, 1005)  4 entries = 4033
# -> tb_100 data2 = (2103, 104)
# -> tb_mixed data1 = (11059, 10006)  data2 = (4195, 105)  data3 = (949, 104)
# -> tb_bs100 data0 = (109, 24)  data2 = (110, 24)
# -> db_bs100 data0 = (1049, 32)  data2 = (1048, 32)  data3 = (141, 32)
# -> next block offset = 4194 + 5 = 4199 ; 5038 + 5 = 5043
# -> tb_100 over = 98 < last_entry + 4 = 108 True
# -> tb_1000 over = 942 < last_entry + 4 = 1009 True
# -> mixed over = 6963 < last_entry + 4 = 10010 True
# -> bs100 over = 9 < last_entry + 4 = 28 True
# -> db over = 25 < last_entry + 4 = 36 True
# -> blocks: tb_1000 30/5 = 6  tb_bs100 100/4 = 25  db 100-3*32 = 4
```

Hàm `block` trong khối tính tính cỡ block từ quy tắc mã hoá entry. Với `tag=8` nó nối 8 byte 0 vào key, chỉ để đúng độ dài internal key: các user key khác nhau nên phần chung không bao giờ chạy vào tag.

## 5. Block trailer

> **Sau mỗi block trong file là 5 byte trailer: 1 byte type và 4 byte CRC32C có mask.** Type cho biết block được lưu nguyên (`0x0`) hay nén bằng Snappy (`0x1`). CRC phủ nội dung block như lưu trên đĩa cộng byte type. CRC chỉ được kiểm khi bật `verify_checksums` hay `paranoid_checks`, tuỳ loại block, và mặc định cả hai đều tắt (mục 5.2).

`doc/table_format.md` chỉ nói block "optionally compressed" và không mô tả trailer. Định dạng trailer nằm ở comment của `WriteBlock` ([`table/table_builder.cc` dòng 141-145](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L141-L145)) và ở `kBlockTrailerSize = 5` ([`table/format.h` dòng 78-79](https://github.com/google/leveldb/blob/1.23/table/format.h#L78-L79)). `WriteRawBlock` ghi nội dung block, rồi ghi trailer ([dòng 177-194](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L177-L194)):

```cpp
// table/table_builder.cc, TableBuilder::WriteRawBlock
char trailer[kBlockTrailerSize];
trailer[0] = type;
uint32_t crc = crc32c::Value(block_contents.data(), block_contents.size());
crc = crc32c::Extend(crc, trailer, 1);  // Extend crc to cover block type
EncodeFixed32(trailer + 1, crc32c::Mask(crc));
r->status = r->file->Append(Slice(trailer, kBlockTrailerSize));
```

Bên đọc là `ReadBlock` ([`table/format.cc` dòng 64-139](https://github.com/google/leveldb/blob/1.23/table/format.cc#L64-L139)). Nó đọc `size + 5` byte từ offset của handle, kiểm CRC nếu được yêu cầu, rồi xét byte type. Bảng dưới là hai trường của trailer và bước kiểm ở từng trường.

<div align="center">

| Offset sau nội dung block | Độ dài (byte) | Trường | Giá trị | Bên đọc kiểm | Lỗi khi sai |
|---:|---:|:---|:---|:---|:---|
| 0 | 1 | Type | `0x0` không nén, `0x1` Snappy | Là 0 hay 1 | `Corruption: bad block type` |
| 1 | 4 | CRC, fixed32 | `Mask(crc32c(nội dung ‖ type))` | Chỉ khi `verify_checksums` | `Corruption: block checksum mismatch` |

</div>

Ký hiệu ‖ là nối hai dãy byte. Đọc thiếu byte thì `ReadBlock` báo `truncated block read`, như ca `index_past_end` ở mục 3.

### 5.1. Nén block

> **`WriteBlock` chỉ giữ bản nén khi nó tiết kiệm hơn 12.5% so với bản gốc, tức nhỏ hơn hẳn `raw - raw/8`, không thì ghi bản gốc với type `0x0`.** Index block và metaindex block theo cùng quy tắc. Filter block không bao giờ được nén. Bản build không có Snappy cũng ghi type `0x0`, không báo lỗi và không ghi log.

Quy tắc nằm ở [`table/table_builder.cc` dòng 158-170](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L158-L170):

```cpp
// table/table_builder.cc, TableBuilder::WriteBlock
case kSnappyCompression: {
  std::string* compressed = &r->compressed_output;
  if (port::Snappy_Compress(raw.data(), raw.size(), compressed) &&
      compressed->size() < raw.size() - (raw.size() / 8u)) {
    block_contents = *compressed;
  } else {
    // Snappy not supported, or compressed less than 12.5%, so just
    // store uncompressed form
    block_contents = raw;
    type = kNoCompression;
  }
  break;
}
```

Ngưỡng là `raw - raw / 8` với phép chia nguyên, và phép so là nhỏ hơn hẳn. `compression` mặc định là `kSnappyCompression` ([`include/leveldb/options.h` dòng 131](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L131)). Giá trị `0x0` và `0x1` là một phần của định dạng trên đĩa, comment ở [dòng 25-30](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L25-L30) cấm đổi chúng. `port::Snappy_Compress` trả `false` khi LevelDB build không có Snappy ([`port/port_stdcxx.h` dòng 86-102](https://github.com/google/leveldb/blob/1.23/port/port_stdcxx.h#L86-L102)), và điều kiện trên rơi vào nhánh ghi bản gốc. LevelDB sau bản 1.23 thêm type `0x2` cho nén zstd ([`include/leveldb/options.h` ở commit thêm zstd](https://github.com/google/leveldb/blob/1d6e8d64ee8489a85ce939b819d106d2b54abb15/include/leveldb/options.h#L25-L31)), và Chromium dùng bản đó ([lsm.md mục 8](../../lsm/lsm.md#8-ứng-dụng-trong-chromium)). Note này giữ bản 1.23.

Định dạng Snappy sẽ viết ở `compression/snappy/`. Ở đây chỉ cần ba điều để đọc các con số của lab. Snappy là thuật toán nén họ LZ77 ([`format_description.txt` dòng 9](https://github.com/google/snappy/blob/1.1.10/format_description.txt#L9)). Luồng nén gồm các literal (byte chép nguyên) và các copy (chép lại một đoạn đã có, theo offset và độ dài). Mỗi phần tử mở đầu bằng một byte tag Snappy cho biết loại và độ dài của nó ([dòng 28-43](https://github.com/google/snappy/blob/1.1.10/format_description.txt#L28-L43)). Luồng bắt đầu bằng độ dài chưa nén, ghi thành varint ([dòng 18-25](https://github.com/google/snappy/blob/1.1.10/format_description.txt#L18-L25)).

Lab của mục này cần hai bản LevelDB: bản ở các mục trước, không có Snappy, và bản có Snappy 1.1.10. Hai bản cùng tên thư mục `leveldb-1.23`, nên mỗi bản nằm trong một thư mục con, `plain/` và `snappy/`. Source của chương trình nằm ở thư mục cha, và mỗi khối Output bắt đầu bằng `cd` vào thư mục con. Bản có Snappy build như sau, trong thư mục `snappy/` có sẵn source `snappy-1.1.10/` và `leveldb-1.23/`:

```bash
cmake -S snappy-1.1.10 -B snappy-1.1.10/build -DCMAKE_BUILD_TYPE=Release \
  -DSNAPPY_BUILD_TESTS=OFF -DSNAPPY_BUILD_BENCHMARKS=OFF
cmake --build snappy-1.1.10/build -j8
export CPATH="$PWD/snappy-1.1.10:$PWD/snappy-1.1.10/build" LIBRARY_PATH="$PWD/snappy-1.1.10/build"
cmake -S leveldb-1.23 -B leveldb-1.23/build -DCMAKE_BUILD_TYPE=Release \
  -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF -DHAVE_SNAPPY=ON
cmake --build leveldb-1.23/build -j8
```

Chương trình build với bản này thêm `-I snappy-1.1.10 -I snappy-1.1.10/build` và link thêm `libsnappy.a`.

Cờ `-DHAVE_SNAPPY=ON` là bắt buộc. Không có cờ này, cmake dò Snappy bằng `check_library_exists` ([`CMakeLists.txt` dòng 42](https://github.com/google/leveldb/blob/1.23/CMakeLists.txt#L42)). Phép dò link một chương trình C nhỏ với `-lsnappy` bằng trình biên dịch C. `libsnappy.a` có hàm `snappy_compress`, nhưng hàm đó cần thư viện C++, nên link thất bại. cmake chỉ in `not found`, và LevelDB build không có Snappy mà không báo lỗi.

Khối dưới cho thấy điều đó. Nó chạy trong thư mục con `probe/`, có source `snappy-1.1.10/` đã build bằng hai lệnh đầu ở trên và source `leveldb-1.23/` chưa build. Lệnh cmake của LevelDB giống lệnh ở trên nhưng không có `-DHAVE_SNAPPY=ON`. Hai lệnh cuối đọc log phép dò ở `CMakeFiles/CMakeError.log`, file mà cmake 3.25 còn ghi; từ cmake 3.26 log này nằm ở `CMakeConfigureLog.yaml`.

<details>
<summary>Output</summary>

```bash
cd probe
export CPATH="$PWD/snappy-1.1.10:$PWD/snappy-1.1.10/build" LIBRARY_PATH="$PWD/snappy-1.1.10/build"
cmake -S leveldb-1.23 -B leveldb-1.23/build -DCMAKE_BUILD_TYPE=Release \
  -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF | grep snappy
# -> -- Looking for snappy_compress in snappy
# -> -- Looking for snappy_compress in snappy - not found
grep "define HAVE_SNAPPY" leveldb-1.23/build/include/port/port_config.h
# -> #define HAVE_SNAPPY 0
nm snappy-1.1.10/build/libsnappy.a | grep -w snappy_compress
# -> 0000000000000000 T snappy_compress
awk '/-lsnappy/ {print $1, $2, $NF}' leveldb-1.23/build/CMakeFiles/CMakeError.log
# -> /usr/bin/cc -DCHECK_FUNCTION_EXISTS=snappy_compress -lsnappy
grep -m1 -B1 "undefined reference" leveldb-1.23/build/CMakeFiles/CMakeError.log | sed "s|$PWD/||g"
# -> /usr/bin/ld: snappy-1.1.10/build/libsnappy.a(snappy.cc.o): in function `snappy::internal::WorkingMemory::WorkingMemory(unsigned long)':
# -> snappy.cc:(.text+0x151): undefined reference to `operator new(unsigned long)'
```

</details>

Đọc output:

- **`Looking for snappy_compress in snappy - not found`** và **`#define HAVE_SNAPPY 0`:** phép dò thất bại, và LevelDB build với `HAVE_SNAPPY` bằng 0.
- **`T snappy_compress`:** `nm` thấy hàm có trong `libsnappy.a`. Đó là API C của Snappy. Phép dò không thất bại vì thiếu hàm.
- **`/usr/bin/cc ... -lsnappy`:** dòng link của phép dò, lấy trường đầu và trường cuối. Chương trình thử là một file C, link bằng `cc`, nên không có thư viện C++.
- **`undefined reference to 'operator new(unsigned long)'`:** lỗi link đầu tiên. Code C++ của Snappy cần `operator new` của `libstdc++`, mà `cc` không link thư viện này.

Chương trình dưới đây ghi ba table với `compression` để mặc định và Bloom filter 10 bit mỗi key. Table a có 3 value là văn bản lặp, table b có 3 value là byte ngẫu nhiên. Table c có 10 value trộn: mỗi đoạn 128 byte gồm `r` byte ngẫu nhiên rồi văn bản, với `r` tăng dần để có block nén vừa dưới và vừa trên ngưỡng `raw - raw/8`. Mỗi value dài 4100 byte, nên mỗi data block chứa đúng một entry. Sau đó chương trình đọc lại từng block, giải nén nếu type là 1, nén lại bản gốc bằng đúng hàm `WriteBlock` gọi, và kiểm quy tắc trên.

<details>
<summary>Code</summary>

```cpp
// Builds three tables with kSnappyCompression and checks, for every block,
// the rule of TableBuilder::WriteBlock: type 1 iff snappy < raw - raw/8.
// Build and run from snappy/ (one command line, split here for width):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     -I snappy-1.1.10 -I snappy-1.1.10/build ../compress_rule.cpp
//     leveldb-1.23/build/libleveldb.a snappy-1.1.10/build/libsnappy.a
//     -o compress_rule && ./compress_rule
// The same source built against plain/ (no snappy) is called no_snappy.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "port/port.h"
#include "table/block.h"
#include "table/format.h"

using namespace leveldb;

static const size_t value_len = 4100;  // one entry per 4 KiB block

static std::string text(size_t n) {
  static const std::string unit = "the quick brown fox jumps over the lazy dog. ";
  std::string s;
  while (s.size() < n) s += unit;
  s.resize(n);
  return s;
}

// each 128-byte unit: r random bytes, then 128 - r bytes of text;
// the first k units take one more random byte
static std::string mixed(std::mt19937& rng, size_t r, size_t k) {
  std::string s;
  for (size_t u = 0; s.size() < value_len; u++) {
    size_t n = r + (u < k ? 1 : 0);
    for (size_t i = 0; i < n; i++) s.push_back(char(rng() & 0xff));
    s += text(128 - n);
  }
  s.resize(value_len);
  return s;
}

struct raw_block {
  uint64_t offset, size;  // handle: size of stored contents (no trailer)
  int type;
  std::string stored;  // bytes on disk, without trailer
  std::string raw;     // uncompressed contents
};

static raw_block read_block(RandomAccessFile* f, const BlockHandle& h) {
  raw_block b;
  b.offset = h.offset();
  b.size = h.size();
  std::string buf(h.size() + kBlockTrailerSize, '\0');
  Slice in;
  f->Read(h.offset(), buf.size(), &in, &buf[0]);
  b.stored.assign(in.data(), h.size());
  b.type = (unsigned char)in[h.size()];
  b.raw = b.stored;
  if (b.type == kSnappyCompression) {
    size_t ulen = 0;
    port::Snappy_GetUncompressedLength(b.stored.data(), b.stored.size(), &ulen);
    b.raw.resize(ulen);
    port::Snappy_Uncompress(b.stored.data(), b.stored.size(), &b.raw[0]);
  }
  return b;
}

static int checked = 0, bad_rule = 0, type1 = 0, type1_same = 0;

// Prints one block and checks the WriteBlock rule against it
static void report(const char* tag, int idx, const raw_block& b, bool rule) {
  std::string c;
  bool ok = port::Snappy_Compress(b.raw.data(), b.raw.size(), &c);
  size_t limit = b.raw.size() - b.raw.size() / 8;
  bool want1 = ok && c.size() < limit;
  char snappy[16];
  if (ok) {
    snprintf(snappy, sizeof snappy, "%zu", c.size());
  } else {
    snprintf(snappy, sizeof snappy, "n/a");
  }
  const char* verdict = "";
  if (rule) {
    checked++;
    if (want1 == (b.type == 1)) {
      verdict = " rule_ok";
    } else {
      verdict = " RULE_BROKEN";
      bad_rule++;
    }
  }
  if (b.type == 1) {
    type1++;
    if (c == b.stored) type1_same++;
  }
  printf("%-8s %2d off=%6llu raw=%4zu snappy=%4s limit=%4zu type=%d stored=%4llu%s\n",
         tag, idx, (unsigned long long)b.offset, b.raw.size(), snappy, limit,
         b.type, (unsigned long long)b.size, verdict);
}

static void scan_table(Env* env, const std::string& path, const char* tag,
                       std::vector<std::pair<long, raw_block>>* near) {
  uint64_t fsize = 0;
  env->GetFileSize(path, &fsize);
  RandomAccessFile* f = nullptr;
  env->NewRandomAccessFile(path, &f);
  char fbuf[Footer::kEncodedLength];
  Slice fin;
  f->Read(fsize - Footer::kEncodedLength, Footer::kEncodedLength, &fin, fbuf);
  Footer footer;
  footer.DecodeFrom(&fin);

  printf("table %s (%s) size=%llu\n", tag, path.c_str(), (unsigned long long)fsize);
  raw_block idx = read_block(f, footer.index_handle());
  BlockContents ic{Slice(idx.raw), false, false};
  Block index(ic);
  Iterator* it = index.NewIterator(BytewiseComparator());
  int n = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    raw_block b = read_block(f, h);
    report("data", n++, b, true);
    std::string c;
    if (port::Snappy_Compress(b.raw.data(), b.raw.size(), &c)) {
      long limit = long(b.raw.size() - b.raw.size() / 8);
      near->push_back({long(c.size()) - limit, b});
    }
  }
  delete it;

  raw_block meta = read_block(f, footer.metaindex_handle());
  BlockContents mc{Slice(meta.raw), false, false};
  Block mblock(mc);
  Iterator* mit = mblock.NewIterator(BytewiseComparator());
  for (mit->SeekToFirst(); mit->Valid(); mit->Next()) {
    Slice v = mit->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    report("filter", 0, read_block(f, h), false);
  }
  delete mit;
  report("metaidx", 0, meta, true);
  report("index", 0, idx, true);
  delete f;
}

int main() {
  Env* env = Env::Default();
  const FilterPolicy* bloom = NewBloomFilterPolicy(10);
  Options opt;
  opt.create_if_missing = true;
  opt.error_if_exists = true;
  opt.filter_policy = bloom;
  // opt.compression left at its default, kSnappyCompression
  DB* db = nullptr;
  Status s = DB::Open(opt, "db", &db);
  if (!s.ok()) {
    printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  printf("HAVE_SNAPPY=%d compression=%d block_size=%zu\n", HAVE_SNAPPY,
         int(opt.compression), opt.block_size);

  std::mt19937 rng(20231216);
  char key[16];
  // (a) repeated text
  for (int i = 0; i < 3; i++) {
    snprintf(key, sizeof key, "a%03d", i);
    db->Put(WriteOptions(), key, text(value_len));
  }
  static_cast<DBImpl*>(db)->TEST_CompactMemTable();
  // (b) random bytes
  for (int i = 0; i < 3; i++) {
    snprintf(key, sizeof key, "b%03d", i);
    db->Put(WriteOptions(), key, mixed(rng, 128, 0));
  }
  static_cast<DBImpl*>(db)->TEST_CompactMemTable();
  // (c) random prefix + repeated text, sweeping the random length
  std::vector<std::pair<size_t, size_t>> mix = {{0, 0}, {32, 0}, {64, 0}, {96, 0}};
  for (size_t k = 0; k <= 4; k++) mix.push_back({106, k});
  mix.push_back({128, 0});
  for (int i = 0; i < int(mix.size()); i++) {
    snprintf(key, sizeof key, "c%03d", i);
    db->Put(WriteOptions(), key, mixed(rng, mix[i].first, mix[i].second));
  }
  static_cast<DBImpl*>(db)->TEST_CompactMemTable();
  delete db;

  std::vector<std::string> names;
  env->GetChildren("db", &names);
  std::sort(names.begin(), names.end());
  std::vector<std::pair<long, raw_block>> near;
  const char* tags[] = {"a", "b", "c"};
  int t = 0;
  for (const std::string& name : names) {
    if (name.size() < 4 || name.substr(name.size() - 4) != ".ldb") continue;
    scan_table(env, "db/" + name, tags[t++], &near);
  }

  printf("blocks with type=1: %d, stored == Snappy_Compress(raw): %d\n", type1, type1_same);
  printf("blocks checked against the rule: %d, violations: %d\n", checked, bad_rule);
  // nearest data blocks on each side of the limit (snappy - limit)
  long below = -1000000, above = 1000000;
  for (auto& p : near) {
    if (p.first < 0) below = std::max(below, p.first);
    if (p.first >= 0) above = std::min(above, p.first);
  }
  bool shown_below = false, shown_above = false;
  for (auto& p : near) {
    bool show = false;
    if (p.first == below && !shown_below) show = shown_below = true;
    if (p.first == above && !shown_above) show = shown_above = true;
    if (show) {
      printf("near limit: off=%llu raw=%zu snappy-limit=%+ld type=%d\n",
             (unsigned long long)p.second.offset, p.second.raw.size(), p.first,
             p.second.type);
    }
  }
  delete bloom;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  -I snappy-1.1.10 -I snappy-1.1.10/build ../compress_rule.cpp \
  leveldb-1.23/build/libleveldb.a snappy-1.1.10/build/libsnappy.a -o compress_rule && rm -rf db && ./compress_rule
# -> HAVE_SNAPPY=1 compression=1 block_size=4096
# -> table a (db/000005.ldb) size=993
# -> data      0 off=     0 raw=4124 snappy= 263 limit=3609 type=1 stored= 263 rule_ok
# -> data      1 off=   268 raw=4124 snappy= 263 limit=3609 type=1 stored= 263 rule_ok
# -> data      2 off=   536 raw=4124 snappy= 263 limit=3609 type=1 stored= 263 rule_ok
# -> filter    0 off=   804 raw=  18 snappy=  20 limit=  16 type=0 stored=  18
# -> metaidx   0 off=   827 raw=  48 snappy=  49 limit=  42 type=0 stored=  48 rule_ok
# -> index     0 off=   880 raw=  69 snappy=  60 limit=  61 type=1 stored=  60 rule_ok
# -> table b (db/000007.ldb) size=12623
# -> data      0 off=     0 raw=4124 snappy=4127 limit=3609 type=0 stored=4124 rule_ok
# -> data      1 off=  4129 raw=4124 snappy=4127 limit=3609 type=0 stored=4124 rule_ok
# -> data      2 off=  8258 raw=4124 snappy=4127 limit=3609 type=0 stored=4124 rule_ok
# -> filter    0 off= 12387 raw=  56 snappy=  39 limit=  49 type=0 stored=  56
# -> metaidx   0 off= 12448 raw=  48 snappy=  49 limit=  42 type=0 stored=  48 rule_ok
# -> index     0 off= 12501 raw=  69 snappy=  61 limit=  61 type=0 stored=  69 rule_ok
# -> table c (db/000009.ldb) size=31969
# -> data      0 off=     0 raw=4124 snappy= 270 limit=3609 type=1 stored= 270 rule_ok
# -> data      1 off=   275 raw=4124 snappy=1322 limit=3609 type=1 stored=1322 rule_ok
# -> data      2 off=  1602 raw=4124 snappy=2320 limit=3609 type=1 stored=2320 rule_ok
# -> data      3 off=  3927 raw=4124 snappy=3352 limit=3609 type=1 stored=3352 rule_ok
# -> data      4 off=  7284 raw=4124 snappy=3602 limit=3609 type=1 stored=3602 rule_ok
# -> data      5 off= 10891 raw=4124 snappy=3631 limit=3609 type=0 stored=4124 rule_ok
# -> data      6 off= 15020 raw=4124 snappy=3623 limit=3609 type=0 stored=4124 rule_ok
# -> data      7 off= 19149 raw=4124 snappy=3627 limit=3609 type=0 stored=4124 rule_ok
# -> data      8 off= 23278 raw=4124 snappy=3631 limit=3609 type=0 stored=4124 rule_ok
# -> data      9 off= 27407 raw=4124 snappy=4127 limit=3609 type=0 stored=4124 rule_ok
# -> filter    0 off= 31536 raw= 137 snappy=  68 limit= 120 type=0 stored= 137
# -> metaidx   0 off= 31678 raw=  50 snappy=  51 limit=  44 type=0 stored=  50 rule_ok
# -> index     0 off= 31733 raw= 233 snappy= 183 limit= 204 type=1 stored= 183 rule_ok
# -> blocks with type=1: 10, stored == Snappy_Compress(raw): 10
# -> blocks checked against the rule: 22, violations: 0
# -> near limit: off=7284 raw=4124 snappy-limit=-7 type=1
# -> near limit: off=15020 raw=4124 snappy-limit=+14 type=0
xxd -g1 -l 16 db/000005.ldb
# -> 00000000: 9c 20 28 00 0c 84 20 61 30 30 30 01 01 00 05 01  . (... a000.....
xxd -g1 -s 263 -l 5 db/000005.ldb
# -> 00000107: 01 47 25 90 ba                                   .G%..
```

</details>

Cột `raw` là cỡ block chưa nén, `snappy` là cỡ bản nén, `limit` là ngưỡng `raw - raw/8`, `stored` là size trong handle. Đọc output:

- **`raw=4124`, `limit=3609`:** mỗi data block là một entry 4116 byte, một restart point 4 byte và `num_restarts` 4 byte. 4124 / 8 = 515.5, chia nguyên còn 515, nên ngưỡng là 3609.
- **Table a:** văn bản lặp nén còn 263 byte, type 1. Data block sau bắt đầu ở 0 + 263 + 5 = 268.
- **Table b:** byte ngẫu nhiên nén ra 4127 byte, dài hơn bản gốc 3 byte, nên type 0. Chương trình tiếp theo cho thấy 3 byte đó từ đâu.
- **Table c:** block ở offset 7284 nén còn 3602 byte, thiếu 7 byte tới ngưỡng, type 1. Block ở offset 15020 nén còn 3623 byte, vượt ngưỡng 14 byte, type 0. Cỡ bản nén không tăng đều theo số byte ngẫu nhiên. Table c chỉ dùng để có block ở cả hai phía ngưỡng, không để đo tỉ lệ nén.
- **Index block** sát ngưỡng nhất: index của table a nén còn 60 byte, nhỏ hơn ngưỡng 61, type 1. Index của table b nén còn đúng 61 byte, bằng ngưỡng, type 0. Phép so nhỏ hơn hẳn quyết định ở đây.
- **Metaindex** 48 byte nén ra 49 byte, type 0 ở cả ba table.
- **Filter block** luôn type 0, kể cả khi nén được nhiều: filter của table b nén còn 39 byte, ngưỡng 49. `Finish` ghi filter block bằng `WriteRawBlock` với `kNoCompression` ([`table/table_builder.cc` dòng 207-209](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L207-L209)), không qua `WriteBlock`. Chương trình không gắn `rule_ok` cho nó.
- **`blocks with type=1: 10, stored == Snappy_Compress(raw): 10`:** nén lại bản gốc ra đúng từng byte đã lưu ở cả 10 block type 1. **`violations: 0`:** quy tắc đúng ở cả 22 block được kiểm (16 data block, 3 metaindex, 3 index).
- **`xxd` đầu file:** `9c 20` là varint độ dài chưa nén, 4124. Sau đó `28` là byte tag Snappy của một literal 11 byte. 11 byte đó là đầu entry chưa nén: `00 0c 84 20`, key `a000`, và 3 byte đầu của tag internal key.
- **`xxd -s 263 -l 5`:** trailer của data block 0. `01` là type Snappy, `47 25 90 ba` là CRC có mask `0xba902547`, mục 5.2 tính lại giá trị này.

Các phép tính ở trên:

```bash
python3 -c '
def vlen(x):
    n = 1
    while x >= 128:
        x >>= 7
        n += 1
    return n
raw = 1 + 1 + 2 + (4 + 8) + 4100 + 4 + 4
print("raw data block =", raw, " raw/8 =", raw / 8, " limit =", raw - raw // 8)
for name, raw_, snap in [("index a", 69, 60), ("index b", 69, 61), ("index c", 233, 183),
                         ("metaidx a", 48, 49), ("filter b", 56, 39), ("filter c", 137, 68)]:
    lim = raw_ - raw_ // 8
    print("%-9s raw %3d limit %3d snappy %3d  snappy < limit: %s" % (name, raw_, lim, snap, snap < lim))
print("near limit c:", 3602 - 3609, 3623 - 3609)
print("next offsets:", 0 + 263 + 5, 0 + 4124 + 5, 7284 + 3602 + 5)
print("table a size:", 804 + 18 + 5 + 48 + 5 + 60 + 5 + 48)
def meta_raw(off, size):
    return 1 + 1 + 1 + len("filter.leveldb.BuiltinBloomFilter2") + vlen(off) + vlen(size) + 4 + 4
print("metaidx raw a, b, c:", meta_raw(804, 18), meta_raw(12387, 56), meta_raw(31536, 137))
def index_raw(handles):
    keys = [12] * (len(handles) - 1) + [1 + 8]
    body = sum(3 + k + vlen(o) + vlen(s) for k, (o, s) in zip(keys, handles))
    return body + 4 * len(handles) + 4
print("index raw a:", index_raw([(0, 263), (268, 263), (536, 263)]))
print("index raw b:", index_raw([(0, 4124), (4129, 4124), (8258, 4124)]))
print("index raw c:", index_raw([(0, 270), (275, 1322), (1602, 2320), (3927, 3352), (7284, 3602),
                                  (10891, 4124), (15020, 4124), (19149, 4124), (23278, 4124), (27407, 4124)]))
print("index raw c plain:", index_raw([(4129 * i, 4124) for i in range(10)]))
print("varint 9c 20 =", (0x9c & 0x7f) | (0x20 << 7), " value_len 84 20 =", (0x84 & 0x7f) | (0x20 << 7))
print("tag 28: literal len", (0x28 >> 2) + 1, " tag 05: copy len", ((0x05 >> 2) & 7) + 4, "offset", 0x01)
print("compressed b/data0 =", 2 + (1 + 11) + 2 + (3 + 4108), " raw =", 11 + 5 + 4108)
'
# -> raw data block = 4124  raw/8 = 515.5  limit = 3609
# -> index a   raw  69 limit  61 snappy  60  snappy < limit: True
# -> index b   raw  69 limit  61 snappy  61  snappy < limit: False
# -> index c   raw 233 limit 204 snappy 183  snappy < limit: True
# -> metaidx a raw  48 limit  42 snappy  49  snappy < limit: False
# -> filter b  raw  56 limit  49 snappy  39  snappy < limit: True
# -> filter c  raw 137 limit 120 snappy  68  snappy < limit: True
# -> near limit c: -7 14
# -> next offsets: 268 4129 10891
# -> table a size: 993
# -> metaidx raw a, b, c: 48 48 50
# -> index raw a: 69
# -> index raw b: 69
# -> index raw c: 233
# -> index raw c plain: 236
# -> varint 9c 20 = 4124  value_len 84 20 = 4100
# -> tag 28: literal len 11  tag 05: copy len 5 offset 1
# -> compressed b/data0 = 4127  raw = 4124
```

Chương trình dưới đây nén lại 4124 byte của data block 0 trong table b bằng `snappy::RawCompress`, hàm mà `port::Snappy_Compress` gọi, và ghi luồng nén ra file. Nó chỉ dùng Snappy, không dùng LevelDB.

<details>
<summary>Code</summary>

```cpp
// Compresses bytes [off, off+len) of a file with snappy::RawCompress and writes the
// result to stdout. Build and run from snappy/:
//   g++ -std=c++17 -O2 -Wall -Wextra -I snappy-1.1.10 -I snappy-1.1.10/build
//     ../snappy_raw.cpp snappy-1.1.10/build/libsnappy.a -o snappy_raw
//   ./snappy_raw db/000007.ldb 0 4124 > b0.snp
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include <snappy.h>

int main(int argc, char** argv) {
  if (argc != 4) return 2;
  std::ifstream f(argv[1], std::ios::binary);
  std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::string raw = d.substr(atol(argv[2]), atol(argv[3]));
  // the call port::Snappy_Compress makes (port/port_stdcxx.h)
  std::string out(snappy::MaxCompressedLength(raw.size()), '\0');
  size_t outlen = 0;
  snappy::RawCompress(raw.data(), raw.size(), &out[0], &outlen);
  fwrite(out.data(), 1, outlen, stdout);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
g++ -std=c++17 -O2 -Wall -Wextra -I snappy-1.1.10 -I snappy-1.1.10/build \
  ../snappy_raw.cpp snappy-1.1.10/build/libsnappy.a -o snappy_raw && ./snappy_raw db/000007.ldb 0 4124 > b0.snp
stat -c '%n %s' b0.snp
# -> b0.snp 4127
xxd -g1 -l 20 db/000007.ldb
# -> 00000000: 00 0c 84 20 62 30 30 30 01 04 00 00 00 00 00 00  ... b000........
# -> 00000010: ab 46 8c f5                                      .F..
```

</details>

Script dưới đây liệt kê các phần tử của một luồng Snappy: loại, độ dài, offset `at` của byte tag Snappy trong luồng, và offset `out` trong bản giải nén. Tham số thứ hai ghi bản giải nén ra file.

<details>
<summary>Code</summary>

```python
# snappy_ops.py: list the elements of a raw snappy stream with their cost,
# at = offset of the element's tag in the stream, out = offset of its first
# byte in the uncompressed data. With a second file name, also writes the
# uncompressed data there.
# Run: python3 -I snappy_ops.py <file.snp> [<file.raw>]
import sys

b = open(sys.argv[1], "rb").read()
n = shift = p = 0
while True:
    x = b[p]
    p += 1
    n |= (x & 0x7F) << shift
    shift += 7
    if x < 0x80:
        break
print("stream %d bytes, length varint %d bytes = %d" % (len(b), p, n))
out = bytearray()
while p < len(b):
    tag = b[p]
    kind = tag & 3
    if kind == 0:
        ln = tag >> 2
        hdr = 1
        if ln >= 60:
            hdr += ln - 59
            ln = int.from_bytes(b[p + 1:p + hdr], "little")
        ln += 1
        print("at=%d out=%d literal len=%d header=%d" % (p, len(out), ln, hdr))
        out += b[p + hdr:p + hdr + ln]
        p += hdr + ln
        continue
    if kind == 1:
        ln, off, hdr = ((tag >> 2) & 7) + 4, ((tag >> 5) << 8) | b[p + 1], 2
    elif kind == 2:
        ln, off, hdr = (tag >> 2) + 1, int.from_bytes(b[p + 1:p + 3], "little"), 3
    else:
        ln, off, hdr = (tag >> 2) + 1, int.from_bytes(b[p + 1:p + 5], "little"), 5
    print("at=%d out=%d copy len=%d offset=%d header=%d" % (p, len(out), ln, off, hdr))
    for _ in range(ln):
        out.append(out[-off])
    p += hdr
print("uncompressed %d bytes" % len(out))
if len(sys.argv) > 2:
    open(sys.argv[2], "wb").write(out)
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
python3 -I ../snappy_ops.py b0.snp b0.raw
# -> stream 4127 bytes, length varint 2 bytes = 4124
# -> at=2 out=0 literal len=11 header=1
# -> at=14 out=11 copy len=5 offset=1 header=2
# -> at=16 out=16 literal len=4108 header=3
# -> uncompressed 4124 bytes
cmp -n 4124 b0.raw db/000007.ldb && echo identical
# -> identical
xxd -g1 -l 20 b0.snp
# -> 00000000: 9c 20 28 00 0c 84 20 62 30 30 30 01 04 00 05 01  . (... b000.....
# -> 00000010: f4 0b 10 ab                                      ....
```

</details>

Luồng 4127 byte gồm varint độ dài 2 byte, một literal 11 byte với 1 byte tag Snappy, một copy 5 byte tốn 2 byte, và một literal 4108 byte với 3 byte tag Snappy. Literal đầu là đầu entry: `00 0c 84 20`, key `b000` và 3 byte đầu của tag internal key. 5 byte 0 còn lại của tag internal key thành một copy offset 1. 4108 byte cuối là 4100 byte value ngẫu nhiên và 8 byte mảng restart. Copy chỉ tiết kiệm 3 byte, không bù được 6 byte tốn thêm cho varint và tag Snappy của hai literal, nên bản nén dài hơn bản gốc 3 byte. `cmp` cho thấy bản giải nén trùng 4124 byte gốc, và `xxd` cho thấy các byte tag Snappy nằm đúng ở offset `at` mà script in. Khối tính của chương trình ghi ba table cũng cộng lại phép tính này (`compressed b/data0 = 4127`).

Các phép tính ở trên:

```bash
python3 -c '
print("at: 2 + 1 + 11 =", 2 + 1 + 11, " 14 + 2 =", 14 + 2, " end 16 + 3 + 4108 =", 16 + 3 + 4108)
print("out: 0 + 11 =", 11, " 11 + 5 =", 16, " 16 + 4108 =", 16 + 4108)
print("tag 28: kind", 0x28 & 3, "len", (0x28 >> 2) + 1)
print("tag 05: kind", 0x05 & 3, "len", ((0x05 >> 2) & 7) + 4, "offset", ((0x05 >> 5) << 8) | 0x01)
print("tag f4: kind", 0xf4 & 3, "upper six bits", 0xf4 >> 2, "-> length bytes", (0xf4 >> 2) - 59, " 0b 10 =", 0x100b, "-> len", 0x100b + 1)
'
# -> at: 2 + 1 + 11 = 14  14 + 2 = 16  end 16 + 3 + 4108 = 4127
# -> out: 0 + 11 = 11  11 + 5 = 16  16 + 4108 = 4124
# -> tag 28: kind 0 len 11
# -> tag 05: kind 1 len 5 offset 1
# -> tag f4: kind 0 upper six bits 61 -> length bytes 2  0b 10 = 4107 -> len 4108
```

Chương trình ghi ba table ở đầu mục, build với bản không Snappy, cho thấy tuỳ chọn nén bị bỏ qua mà không ai báo. Lệnh `leveldbutil` của bản này sau đó đọc các table của bản Snappy.

<details>
<summary>Output</summary>

```bash
cd plain
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  ../compress_rule.cpp leveldb-1.23/build/libleveldb.a -o no_snappy && rm -rf db && ./no_snappy; echo "rc=$?"
# -> HAVE_SNAPPY=0 compression=1 block_size=4096
# -> table a (db/000005.ldb) size=12623
# -> data      0 off=     0 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      1 off=  4129 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      2 off=  8258 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> filter    0 off= 12387 raw=  56 snappy= n/a limit=  49 type=0 stored=  56
# -> metaidx   0 off= 12448 raw=  48 snappy= n/a limit=  42 type=0 stored=  48 rule_ok
# -> index     0 off= 12501 raw=  69 snappy= n/a limit=  61 type=0 stored=  69 rule_ok
# -> table b (db/000007.ldb) size=12623
# -> data      0 off=     0 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      1 off=  4129 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      2 off=  8258 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> filter    0 off= 12387 raw=  56 snappy= n/a limit=  49 type=0 stored=  56
# -> metaidx   0 off= 12448 raw=  48 snappy= n/a limit=  42 type=0 stored=  48 rule_ok
# -> index     0 off= 12501 raw=  69 snappy= n/a limit=  61 type=0 stored=  69 rule_ok
# -> table c (db/000009.ldb) size=41814
# -> data      0 off=     0 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      1 off=  4129 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      2 off=  8258 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      3 off= 12387 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      4 off= 16516 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      5 off= 20645 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      6 off= 24774 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      7 off= 28903 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      8 off= 33032 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> data      9 off= 37161 raw=4124 snappy= n/a limit=3609 type=0 stored=4124 rule_ok
# -> filter    0 off= 41290 raw= 175 snappy= n/a limit= 154 type=0 stored= 175
# -> metaidx   0 off= 41470 raw=  50 snappy= n/a limit=  44 type=0 stored=  50 rule_ok
# -> index     0 off= 41525 raw= 236 snappy= n/a limit= 207 type=0 stored= 236 rule_ok
# -> blocks with type=1: 0, stored == Snappy_Compress(raw): 0
# -> blocks checked against the rule: 22, violations: 0
# -> rc=0
grep -ci compress db/LOG
# -> 0
leveldb-1.23/build/leveldbutil dump ../snappy/db/000005.ldb; echo "rc=$?"
# -> Corruption: corrupted compressed block contents
# -> rc=1
leveldb-1.23/build/leveldbutil dump ../snappy/db/000009.ldb; echo "rc=$?"
# -> Corruption: corrupted compressed block contents
# -> rc=1
leveldb-1.23/build/leveldbutil dump ../snappy/db/000007.ldb | cut -c1-24
# -> 'b000' @ 4 : val => '\xa
# -> 'b001' @ 5 : val => 'MM\
# -> 'b002' @ 6 : val => ',\x
```

</details>

Đọc output:

- **`HAVE_SNAPPY=0 compression=1`:** tuỳ chọn vẫn là Snappy. `port::Snappy_Compress` trả `false`, nên cả 22 block đều type 0 và vẫn `rule_ok`. `rc=0`: `DB::Open`, `Put` và flush đều `OK`.
- **`grep -ci compress db/LOG` ra 0:** LOG không có dòng nào nhắc tới nén.
- **`leveldbutil dump ../snappy/db/000005.ldb`:** `Corruption: corrupted compressed block contents`. Index block của table a là type 1. `ReadBlock` gọi `port::Snappy_GetUncompressedLength`, hàm này trả `false` ở bản không Snappy, và `ReadBlock` báo lỗi ([`table/format.cc` dòng 115-120](https://github.com/google/leveldb/blob/1.23/table/format.cc#L115-L120)). Lỗi xảy ra ngay trong `Table::Open`, trước khi đọc data block nào.
- **Table b của bản Snappy** đọc được bình thường, vì mọi block của nó là type 0.
- Thông báo lỗi giống hệt thông báo khi block nén bị hỏng thật (ca d2 ở mục 5.2). Bản không Snappy không phân biệt được thiếu thư viện với dữ liệu hỏng.

Filter block sinh một filter cho mỗi 2 KiB offset data (mục 7.1), nên cỡ của nó phụ thuộc offset của các data block. Data block nén làm offset nhỏ đi và ít khoảng 2 KiB hơn, nên filter block của bản Snappy nhỏ hơn của bản không Snappy: 18 so với 56 byte ở table a. Khối tính dưới đây mô phỏng cách sinh filter và ra đúng các cỡ đó.

```bash
python3 -c '
def filter_size(starts, end, base=2048, bits_per_key=10):
    filters, pending = [], 0
    def start_block(o):
        nonlocal pending
        while o // base > len(filters):
            filters.append(pending)
            pending = 0
    for o in starts:
        start_block(o)
        pending += 1
    start_block(end)
    if pending:
        filters.append(pending)
    body = sum((max(n * bits_per_key, 64) + 7) // 8 + 1 for n in filters if n)
    return len(filters), body + 4 * len(filters) + 4 + 1
print("snappy a:", filter_size([0, 268, 536], 804))
print("snappy b:", filter_size([0, 4129, 8258], 12387))
print("snappy c:", filter_size([0, 275, 1602, 3927, 7284, 10891, 15020, 19149, 23278, 27407], 31536))
print("plain  c:", filter_size([i * 4129 for i in range(10)], 41290))
'
# -> snappy a: (1, 18)
# -> snappy b: (6, 56)
# -> snappy c: (15, 137)
# -> plain  c: (20, 175)
```

### 5.2. CRC32C có mask

> **4 byte cuối trailer là `Mask(crc32c(nội dung ‖ type))`, ghi little-endian.** CRC tính trên nội dung như lưu trên đĩa, tức trên bản nén nếu block được nén. Mặc định không lần đọc nào kiểm CRC của data block, vì `ReadOptions::verify_checksums` mặc định là `false`.

CRC32C là CRC 32 bit với đa thức Castagnoli. Thuật toán và một hàm Python tính nó nằm ở [storage.md mục 5.2](../storage.md#52-ghi-log-và-chèn-memtable), nơi cùng phép tính bảo vệ record của log. `TableBuilder` tính CRC trên nội dung block rồi mở rộng thêm một byte type ([`table/table_builder.cc` dòng 186-187](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L186-L187)). Sau đó nó mask giá trị trước khi ghi ([`util/crc32c.h` dòng 22-32](https://github.com/google/leveldb/blob/1.23/util/crc32c.h#L22-L32)):

$$
\text{mask}(c) = \big( (c \gg 15) \mid (c \ll 17) \big) + \texttt{0xa282ead8} \pmod{2^{32}}
$$

Ở đây $c$ là CRC 32 bit, $\gg$ và $\ll$ là phép dịch bit, và hai phép dịch cùng nhau là xoay phải 15 bit. `ReadBlock` làm ngược lại: `Unmask` 4 byte lưu, tính CRC trên `n + 1` byte (nội dung và type), rồi so ([`table/format.cc` dòng 87-95](https://github.com/google/leveldb/blob/1.23/table/format.cc#L87-L95)). Comment ở [`util/crc32c.h` dòng 26-28](https://github.com/google/leveldb/blob/1.23/util/crc32c.h#L26-L28) nêu lý do phải mask: "it is problematic to compute the CRC of a string that contains embedded CRCs."

Script dưới đây tính lại CRC có mask của mọi block trong ba table ở mục 5.1, không dùng code LevelDB. Nó kiểm bảng CRC bằng hai vector chuẩn trước, rồi đi footer, index, từng data block, metaindex và filter block. Để đọc được handle trong index nén, script có một bộ giải nén Snappy tối thiểu.

<details>
<summary>Code</summary>

```python
# crc_check.py: recompute the masked CRC32C of every block in .ldb files
# without LevelDB code. Run: python3 -I crc_check.py <file.ldb>...
import struct
import sys

POLY = 0x82F63B78  # CRC32C (Castagnoli), reflected
TABLE = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ POLY if c & 1 else c >> 1
    TABLE.append(c)

def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c = TABLE[(c ^ b) & 0xFF] ^ (c >> 8)
    return c ^ 0xFFFFFFFF

def mask(crc):
    rot = ((crc >> 15) | (crc << 17)) & 0xFFFFFFFF
    return (rot + 0xA282EAD8) & 0xFFFFFFFF

def varint(b, p):
    v = shift = 0
    while True:
        x = b[p]
        p += 1
        v |= (x & 0x7F) << shift
        shift += 7
        if x < 0x80:
            return v, p

def snappy_decompress(b):
    n, p = varint(b, 0)
    out = bytearray()
    while p < len(b):
        tag = b[p]
        p += 1
        kind = tag & 3
        if kind == 0:  # literal
            ln = tag >> 2
            if ln >= 60:
                nb = ln - 59
                ln = int.from_bytes(b[p:p + nb], "little")
                p += nb
            ln += 1
            out += b[p:p + ln]
            p += ln
            continue
        if kind == 1:
            ln = ((tag >> 2) & 7) + 4
            off = ((tag >> 5) << 8) | b[p]
            p += 1
        elif kind == 2:
            ln = (tag >> 2) + 1
            off = int.from_bytes(b[p:p + 2], "little")
            p += 2
        else:
            ln = (tag >> 2) + 1
            off = int.from_bytes(b[p:p + 4], "little")
            p += 4
        for _ in range(ln):
            out.append(out[-off])
    assert len(out) == n
    return bytes(out)

def entries(block):
    nres = struct.unpack_from("<I", block, len(block) - 4)[0]
    end = len(block) - 4 - 4 * nres
    p, key = 0, b""
    while p < end:
        shared, p = varint(block, p)
        nonshared, p = varint(block, p)
        vlen, p = varint(block, p)
        key = key[:shared] + block[p:p + nonshared]
        p += nonshared
        yield key, block[p:p + vlen]
        p += vlen

def handle(b):
    off, p = varint(b, 0)
    size, _ = varint(b, p)
    return off, size

ok = bad = 0

def check(f, name, off, size):
    global ok, bad
    f.seek(off)
    raw = f.read(size + 5)
    contents, btype = raw[:size], raw[size]
    stored = struct.unpack_from("<I", raw, size + 1)[0]
    calc = mask(crc32c(contents + bytes([btype])))
    if calc == stored:
        ok += 1
    else:
        bad += 1
    print("%-8s off=%6d size=%4d type=%d stored=%08x calc=%08x %s"
          % (name, off, size, btype, stored, calc,
             "match" if calc == stored else "MISMATCH"))
    if btype == 1:
        return snappy_decompress(contents)
    return contents

print("crc32c('123456789') = %08x" % crc32c(b"123456789"))
print("crc32c(32 zero bytes) = %08x" % crc32c(bytes(32)))
for path in sys.argv[1:]:
    with open(path, "rb") as f:
        f.seek(-48, 2)
        footer = f.read(48)
        assert footer[40:] == struct.pack("<Q", 0xDB4775248B80FB57)
        meta_off, p = varint(footer, 0)
        meta_size, p = varint(footer, p)
        idx_off, p = varint(footer, p)
        idx_size, p = varint(footer, p)
        print(path)
        index = check(f, "index", idx_off, idx_size)
        for i, (_, v) in enumerate(entries(index)):
            check(f, "data%d" % i, *handle(v))
        meta = check(f, "metaidx", meta_off, meta_size)
        for k, v in entries(meta):
            check(f, "filter", *handle(v))
print("blocks: %d match, %d mismatch" % (ok, bad))
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
python3 -I ../crc_check.py db/000005.ldb db/000007.ldb db/000009.ldb
# -> crc32c('123456789') = e3069283
# -> crc32c(32 zero bytes) = 8a9136aa
# -> db/000005.ldb
# -> index    off=   880 size=  60 type=1 stored=446a1314 calc=446a1314 match
# -> data0    off=     0 size= 263 type=1 stored=ba902547 calc=ba902547 match
# -> data1    off=   268 size= 263 type=1 stored=ad3cc11f calc=ad3cc11f match
# -> data2    off=   536 size= 263 type=1 stored=204f2de2 calc=204f2de2 match
# -> metaidx  off=   827 size=  48 type=0 stored=79b2ff9e calc=79b2ff9e match
# -> filter   off=   804 size=  18 type=0 stored=d4458780 calc=d4458780 match
# -> db/000007.ldb
# -> index    off= 12501 size=  69 type=0 stored=53292017 calc=53292017 match
# -> data0    off=     0 size=4124 type=0 stored=041f5033 calc=041f5033 match
# -> data1    off=  4129 size=4124 type=0 stored=e072efd2 calc=e072efd2 match
# -> data2    off=  8258 size=4124 type=0 stored=b3e9596a calc=b3e9596a match
# -> metaidx  off= 12448 size=  48 type=0 stored=2cd7f6ff calc=2cd7f6ff match
# -> filter   off= 12387 size=  56 type=0 stored=a37b4b20 calc=a37b4b20 match
# -> db/000009.ldb
# -> index    off= 31733 size= 183 type=1 stored=67cff6bb calc=67cff6bb match
# -> data0    off=     0 size= 270 type=1 stored=eb5ba53b calc=eb5ba53b match
# -> data1    off=   275 size=1322 type=1 stored=9e53b409 calc=9e53b409 match
# -> data2    off=  1602 size=2320 type=1 stored=dd7769d4 calc=dd7769d4 match
# -> data3    off=  3927 size=3352 type=1 stored=bc66273a calc=bc66273a match
# -> data4    off=  7284 size=3602 type=1 stored=9eb7b60a calc=9eb7b60a match
# -> data5    off= 10891 size=4124 type=0 stored=5f0096f4 calc=5f0096f4 match
# -> data6    off= 15020 size=4124 type=0 stored=32cbec15 calc=32cbec15 match
# -> data7    off= 19149 size=4124 type=0 stored=343670c0 calc=343670c0 match
# -> data8    off= 23278 size=4124 type=0 stored=276ab7a5 calc=276ab7a5 match
# -> data9    off= 27407 size=4124 type=0 stored=2b9041c0 calc=2b9041c0 match
# -> metaidx  off= 31678 size=  50 type=0 stored=bfa08d0d calc=bfa08d0d match
# -> filter   off= 31536 size= 137 type=0 stored=60878862 calc=60878862 match
# -> blocks: 25 match, 0 mismatch
```

</details>

Đọc output:

- **`crc32c('123456789') = e3069283`** là giá trị kiểm chuẩn của CRC-32C. **`crc32c(32 zero bytes) = 8a9136aa`** là vector đầu tiên trong test của LevelDB ([`util/crc32c_test.cc` dòng 16-17](https://github.com/google/leveldb/blob/1.23/util/crc32c_test.cc#L16-L17)).
- **`stored`** là 4 byte cuối trailer đọc little-endian, **`calc`** là `mask(crc32c(nội dung + type))`. 25 block khớp: 3 index, 3 metaindex, 3 filter và 16 data block, trong đó 10 block type 1 có CRC tính trên byte nén.

Script dưới đây làm lại từng bước cho data block 0 của table a: CRC32C trên nội dung và byte type, xoay phải 15 bit, cộng hằng số, rồi so với 5 byte trailer trong file. Tham số là file và handle (offset, size) của block.

<details>
<summary>Code</summary>

```python
# crc_mask.py: recompute the masked CRC32C of one block step by step and
# compare it with the trailer on disk.
# Run: python3 -I crc_mask.py <file.ldb> <block offset> <block size>
import sys

POLY = 0x82F63B78  # CRC32C (Castagnoli), reflected
TABLE = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ POLY if c & 1 else c >> 1
    TABLE.append(c)

def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c = TABLE[(c ^ b) & 0xFF] ^ (c >> 8)
    return c ^ 0xFFFFFFFF

d = open(sys.argv[1], "rb").read()
off, size = int(sys.argv[2]), int(sys.argv[3])
end = off + size  # the type byte, first byte of the trailer
crc = crc32c(d[off:end + 1])
rot = ((crc >> 15) | (crc << 17)) & 0xFFFFFFFF
print("crc32c(contents + type) = %08x" % crc)
print("rotate right 15         = %08x" % rot)
print("+ 0xa282ead8            = %08x" % ((rot + 0xA282EAD8) & 0xFFFFFFFF))
print("trailer bytes %d..%d  = %s -> %08x"
      % (end, end + 4, d[end:end + 5].hex(" "), int.from_bytes(d[end + 1:end + 5], "little")))
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
python3 -I ../crc_mask.py db/000005.ldb 0 263
# -> crc32c(contents + type) = 9d378c06
# -> rotate right 15         = 180d3a6f
# -> + 0xa282ead8            = ba902547
# -> trailer bytes 263..267  = 01 47 25 90 ba -> ba902547
```

</details>

Mặc định không lần đọc nào kiểm CRC của data block. Bảng dưới là các nơi gọi `ReadBlock` và điều kiện bật kiểm CRC ở mỗi nơi.

<div align="center">

| Block | Đọc lúc | CRC được kiểm khi | Nguồn |
|:---|:---|:---|:---|
| Data block | Mỗi `Get` hay iterator cần tới block | `ReadOptions::verify_checksums` của chính lần đọc đó, mặc định `false` | [`table/table.cc` dòng 153-191](https://github.com/google/leveldb/blob/1.23/table/table.cc#L153-L191) |
| Index block | `Table::Open` | `Options::paranoid_checks`, mặc định `false` | [`table/table.cc` dòng 55-61](https://github.com/google/leveldb/blob/1.23/table/table.cc#L55-L61) |
| Metaindex và filter block | `Table::Open`, chỉ khi có `filter_policy` | `Options::paranoid_checks` | [`table/table.cc` dòng 82-132](https://github.com/google/leveldb/blob/1.23/table/table.cc#L82-L132) |
| Data block trong compaction | Compaction | `Options::paranoid_checks` | [`db/version_set.cc` dòng 1220-1223](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1220-L1223) |

</div>

`verify_checksums` của một lần `Get` không áp lên index block, vì index block đã được đọc một lần lúc mở table. Comment của tuỳ chọn này nói "all data read from underlying storage will be verified" ([`include/leveldb/options.h` dòng 149-151](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L149-L151)), nhưng index block không theo nó. Lỗi khi đọc metaindex hay filter block bị bỏ qua kể cả khi `paranoid_checks` bật: table chỉ mất filter (mục 8).

Chương trình dưới đây dựng database 120 key `k0000` tới `k0119`, value 100 byte, không filter, gồm một table level 0 với 4 data block. Nó cũng mở một database rồi `Get` một key, với `verify_checksums` và `paranoid_checks` cho ở dòng lệnh, và chạy `CompactRange`. Khối Output build nó với cả hai bản LevelDB, rồi chạy trên database nguyên vẹn: `Get(k0042)` trả đúng value khi tắt cũng như khi bật hai tuỳ chọn.

<details>
<summary>Code</summary>

```cpp
// Builds a one-table database, then reads damaged copies of it with
// verify_checksums and paranoid_checks on and off. Build (plain/):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     ../corrupt_cases.cpp leveldb-1.23/build/libleveldb.a -o corrupt_cases
// Modes:
//   make <db> <none|snappy>             120 keys k0000..k0119, one L0 table
//   get <db> <key> <verify> <paranoid>  DB::Get, prints Status and value
//   compact <db> <paranoid>             CompactRange, then Put and Get k0042
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "leveldb/db.h"

using namespace leveldb;

static std::string value_of(int i) {
  char head[16];
  snprintf(head, sizeof head, "value-%04d-", i);
  std::string v = head;
  while (v.size() < 100) v += "the quick brown fox ";
  v.resize(100);
  return v;
}

static DB* open_db(const char* path, bool paranoid, CompressionType c,
                   bool create) {
  Options opt;
  opt.create_if_missing = create;
  opt.paranoid_checks = paranoid;
  opt.compression = c;
  DB* db = nullptr;
  Status s = DB::Open(opt, path, &db);
  printf("open paranoid_checks=%d: %s\n", int(paranoid), s.ToString().c_str());
  return db;
}

static void print_get(DB* db, const char* key, bool verify) {
  ReadOptions ro;
  ro.verify_checksums = verify;
  std::string v;
  Status s = db->Get(ro, key, &v);
  printf("Get(%s) verify_checksums=%d: %s", key, int(verify), s.ToString().c_str());
  if (s.ok()) printf(" value=%.24s...", v.c_str());
  printf("\n");
}

// prints the file lines of leveldb.sstables, prefixed by their level
static void print_tables(DB* db) {
  std::string p, level;
  db->GetProperty("leveldb.sstables", &p);
  size_t pos = 0;
  while (pos < p.size()) {
    size_t end = p.find('\n', pos);
    std::string line = p.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("--- level ", 0) == 0) {
      level = line.substr(10, 1);
    } else {
      printf("level %s:%s\n", level.c_str(), line.c_str());
    }
  }
}

int main(int argc, char** argv) {
  if (argc >= 4 && strcmp(argv[1], "make") == 0) {
    CompressionType c = kNoCompression;
    if (strcmp(argv[3], "snappy") == 0) c = kSnappyCompression;
    DB* db = open_db(argv[2], false, c, true);
    char key[16];
    for (int i = 0; i < 120; i++) {
      snprintf(key, sizeof key, "k%04d", i);
      db->Put(WriteOptions(), key, value_of(i));
    }
    delete db;
    // reopening turns the log into a level-0 table
    db = open_db(argv[2], false, c, false);
    print_tables(db);
    delete db;
    return 0;
  }
  if (argc >= 6 && strcmp(argv[1], "get") == 0) {
    DB* db = open_db(argv[2], atoi(argv[5]) != 0, kNoCompression, false);
    if (db == nullptr) return 1;
    print_get(db, argv[3], atoi(argv[4]) != 0);
    delete db;
    return 0;
  }
  if (argc >= 4 && strcmp(argv[1], "compact") == 0) {
    DB* db = open_db(argv[2], atoi(argv[3]) != 0, kNoCompression, false);
    if (db == nullptr) return 1;
    db->CompactRange(nullptr, nullptr);
    print_tables(db);
    Status s = db->Put(WriteOptions(), "k9999", "new");
    printf("Put(k9999): %s\n", s.ToString().c_str());
    print_get(db, "k0042", true);
    delete db;
    return 0;
  }
  fprintf(stderr, "bad arguments\n");
  return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cd plain
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  ../corrupt_cases.cpp leveldb-1.23/build/libleveldb.a -o corrupt_cases
rm -rf demo && ./corrupt_cases make demo none
# -> open paranoid_checks=0: OK
# -> open paranoid_checks=0: OK
# -> level 0: 5:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
./corrupt_cases get demo k0042 0 0
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: OK value=value-0042-the quick bro...
./corrupt_cases get demo k0042 1 1
# -> open paranoid_checks=1: OK
# -> Get(k0042) verify_checksums=1: OK value=value-0042-the quick bro...
cd ../snappy
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  ../corrupt_cases.cpp leveldb-1.23/build/libleveldb.a snappy-1.1.10/build/libsnappy.a \
  -o corrupt_cases
```

</details>

Script dưới đây chạy các ca hỏng. Mỗi ca chép database sang một thư mục riêng, đổi đúng một byte, rồi `Get` trong một process mới với `verify_checksums` và `paranoid_checks` bật và tắt. Ca e chạy `CompactRange` trên bản hỏng. Ca d dùng database cùng dữ liệu của bản Snappy, mọi data block type 1. Script chạy bộ kiểm CRC ở trên trên database gốc và trên các bản hỏng.

<details>
<summary>Code</summary>

```bash
# cases.sh: damage copies of one database byte by byte and read them back.
# Run from the lab directory: bash cases.sh > cases.out 2>&1
set -u
# flip <file> <offset> <xor>: xor one byte in place
flip() {
  python3 -I -c 'import sys
f = open(sys.argv[1], "r+b")
off = int(sys.argv[2])
f.seek(off)
b = f.read(1)[0]
f.seek(off)
f.write(bytes([b ^ int(sys.argv[3], 0)]))' "$1" "$2" "$3"
}
t=000005.ldb

cd plain
rm -rf base case_a case_b case_c case_e0 case_e1
echo "== base (plain, kNoCompression)"
./corrupt_cases make base none
python3 -I ../crc_check.py base/$t

echo "== (a) value of k0042: byte 4765 '4' -> '5'"
cp -r base case_a
xxd -g1 -s 4757 -l 16 case_a/$t
flip case_a/$t 4765 0x01
xxd -g1 -s 4757 -l 16 case_a/$t
python3 -I ../crc_check.py case_a/$t | grep -v " match$"
./corrupt_cases get case_a k0042 0 0
./corrupt_cases get case_a k0042 1 0
./corrupt_cases get case_a k0042 0 1

echo "== (b) index key k0036 -> k0037: byte 13587"
cp -r base case_b
xxd -g1 -s 13580 -l 16 case_b/$t
flip case_b/$t 13587 0x01
xxd -g1 -s 13580 -l 16 case_b/$t
./corrupt_cases get case_b k0037 0 0
./corrupt_cases get case_b k0037 1 0
./corrupt_cases get case_b k0037 0 1

echo "== (c) type byte of data block 1: byte 8356 0x00 -> 0x02"
cp -r base case_c
xxd -g1 -s 8352 -l 9 case_c/$t
flip case_c/$t 8356 0x02
xxd -g1 -s 8352 -l 9 case_c/$t
./corrupt_cases get case_c k0042 0 0
./corrupt_cases get case_c k0042 1 0

echo "== (e) CompactRange over the damage of (a)"
for p in 0 1; do
  cp -r base case_e$p
  flip case_e$p/$t 4765 0x01
  ./corrupt_cases compact case_e$p $p
  ls case_e$p | grep ldb
  grep -E "table #|Compacting|Compacted|error|type=2" case_e$p/LOG | cut -d" " -f3-
done
xxd -g1 -s 4757 -l 16 case_e0/000011.ldb
python3 -I ../crc_check.py case_e0/000011.ldb
./corrupt_cases get case_e1 k0042 0 0
ls case_e1 | grep ldb
grep "type=2" case_e1/LOG | cut -d" " -f3-

cd ../snappy
rm -rf base case_d1 case_d2
echo "== base (snappy, kSnappyCompression)"
./corrupt_cases make base snappy
python3 -I ../crc_check.py base/$t

echo "== (d1) literal '2' of value-0042 in data block 1: byte 673"
cp -r base case_d1
xxd -g1 -s 665 -l 16 case_d1/$t
flip case_d1/$t 673 0x01
xxd -g1 -s 665 -l 16 case_d1/$t
./corrupt_cases get case_d1 k0042 0 0
./corrupt_cases get case_d1 k0042 1 0

echo "== (d2) length varint of data block 1: byte 541 0xd0 -> 0xd1"
cp -r base case_d2
xxd -g1 -s 541 -l 4 case_d2/$t
flip case_d2/$t 541 0x01
xxd -g1 -s 541 -l 4 case_d2/$t
./corrupt_cases get case_d2 k0042 0 0
./corrupt_cases get case_d2 k0042 1 0
```

</details>

<details>
<summary>Output</summary>

```bash
bash cases.sh > cases.out 2>&1; cat cases.out
# -> == base (plain, kNoCompression)
# -> open paranoid_checks=0: OK
# -> open paranoid_checks=0: OK
# -> level 0: 5:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> crc32c('123456789') = e3069283
# -> crc32c(32 zero bytes) = 8a9136aa
# -> base/000005.ldb
# -> index    off= 13580 size=  95 type=0 stored=b09af552 calc=b09af552 match
# -> data0    off=     0 size=4175 type=0 stored=03d3642a calc=03d3642a match
# -> data1    off=  4180 size=4176 type=0 stored=146ebefe calc=146ebefe match
# -> data2    off=  8361 size=4176 type=0 stored=b172564e calc=b172564e match
# -> data3    off= 12542 size=1020 type=0 stored=3c48ee0e calc=3c48ee0e match
# -> metaidx  off= 13567 size=   8 type=0 stored=b0a1f2c0 calc=b0a1f2c0 match
# -> blocks: 6 match, 0 mismatch
# -> == (a) value of k0042: byte 4765 '4' -> '5'
# -> 00001295: 76 61 6c 75 65 2d 30 30 34 32 2d 74 68 65 20 71  value-0042-the q
# -> 00001295: 76 61 6c 75 65 2d 30 30 35 32 2d 74 68 65 20 71  value-0052-the q
# -> crc32c('123456789') = e3069283
# -> crc32c(32 zero bytes) = 8a9136aa
# -> case_a/000005.ldb
# -> data1    off=  4180 size=4176 type=0 stored=146ebefe calc=80abd19c MISMATCH
# -> blocks: 5 match, 1 mismatch
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: OK value=value-0052-the quick bro...
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=1: Corruption: block checksum mismatch
# -> open paranoid_checks=1: OK
# -> Get(k0042) verify_checksums=0: OK value=value-0052-the quick bro...
# -> == (b) index key k0036 -> k0037: byte 13587
# -> 0000350c: 00 0d 03 6b 30 30 33 36 01 25 00 00 00 00 00 00  ...k0036.%......
# -> 0000350c: 00 0d 03 6b 30 30 33 37 01 25 00 00 00 00 00 00  ...k0037.%......
# -> open paranoid_checks=0: OK
# -> Get(k0037) verify_checksums=0: NotFound: 
# -> open paranoid_checks=0: OK
# -> Get(k0037) verify_checksums=1: NotFound: 
# -> open paranoid_checks=1: OK
# -> Get(k0037) verify_checksums=0: Corruption: block checksum mismatch
# -> == (c) type byte of data block 1: byte 8356 0x00 -> 0x02
# -> 000020a0: 03 00 00 00 00 fe be 6e 14                       .......n.
# -> 000020a0: 03 00 00 00 02 fe be 6e 14                       .......n.
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: Corruption: bad block type
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=1: Corruption: block checksum mismatch
# -> == (e) CompactRange over the damage of (a)
# -> open paranoid_checks=0: OK
# -> level 1: 11:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> Put(k9999): OK
# -> Get(k0042) verify_checksums=1: OK value=value-0052-the quick bro...
# -> 000011.ldb
# -> Level-0 table #10: started
# -> Level-0 table #10: 0 bytes OK
# -> Compacting 1@0 + 0@1 files
# -> Generated table #11@0: 120 keys, 13728 bytes
# -> Compacted 1@0 + 0@1 files => 13728 bytes
# -> Delete type=2 #5
# -> open paranoid_checks=1: OK
# -> level 0: 5:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> Put(k9999): Corruption: block checksum mismatch
# -> Get(k0042) verify_checksums=1: Corruption: block checksum mismatch
# -> 000005.ldb
# -> 000011.ldb
# -> Level-0 table #10: started
# -> Level-0 table #10: 0 bytes OK
# -> Compacting 1@0 + 0@1 files
# -> Compaction error: Corruption: block checksum mismatch
# -> 00001295: 76 61 6c 75 65 2d 30 30 35 32 2d 74 68 65 20 71  value-0052-the q
# -> crc32c('123456789') = e3069283
# -> crc32c(32 zero bytes) = 8a9136aa
# -> case_e0/000011.ldb
# -> index    off= 13580 size=  95 type=0 stored=b09af552 calc=b09af552 match
# -> data0    off=     0 size=4175 type=0 stored=03d3642a calc=03d3642a match
# -> data1    off=  4180 size=4176 type=0 stored=80abd19c calc=80abd19c match
# -> data2    off=  8361 size=4176 type=0 stored=b172564e calc=b172564e match
# -> data3    off= 12542 size=1020 type=0 stored=3c48ee0e calc=3c48ee0e match
# -> metaidx  off= 13567 size=   8 type=0 stored=b0a1f2c0 calc=b0a1f2c0 match
# -> blocks: 6 match, 0 mismatch
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: OK value=value-0052-the quick bro...
# -> 000005.ldb
# -> Delete type=2 #11
# -> == base (snappy, kSnappyCompression)
# -> open paranoid_checks=0: OK
# -> open paranoid_checks=0: OK
# -> level 0: 5:1978['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> crc32c('123456789') = e3069283
# -> crc32c(32 zero bytes) = 8a9136aa
# -> base/000005.ldb
# -> index    off=  1843 size=  82 type=1 stored=40bf59f0 calc=40bf59f0 match
# -> data0    off=     0 size= 536 type=1 stored=eac0a72a calc=eac0a72a match
# -> data1    off=   541 size= 543 type=1 stored=3b51d661 calc=3b51d661 match
# -> data2    off=  1089 size= 544 type=1 stored=545f0630 calc=545f0630 match
# -> data3    off=  1638 size= 187 type=1 stored=a6254bec calc=a6254bec match
# -> metaidx  off=  1830 size=   8 type=0 stored=b0a1f2c0 calc=b0a1f2c0 match
# -> blocks: 6 match, 0 mismatch
# -> == (d1) literal '2' of value-0042 in data block 1: byte 673
# -> 00000299: 08 32 01 2b 3a 70 00 00 32 fe 70 00 72 70 00 08  .2.+:p..2.p.rp..
# -> 00000299: 08 32 01 2b 3a 70 00 00 33 fe 70 00 72 70 00 08  .2.+:p..3.p.rp..
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: OK value=value-0043-the quick bro...
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=1: Corruption: block checksum mismatch
# -> == (d2) length varint of data block 1: byte 541 0xd0 -> 0xd1
# -> 0000021d: d0 20 28 00                                      . (.
# -> 0000021d: d1 20 28 00                                      . (.
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=0: Corruption: corrupted compressed block contents
# -> open paranoid_checks=0: OK
# -> Get(k0042) verify_checksums=1: Corruption: block checksum mismatch
```

</details>

Bảng dưới gom kết quả. Cột `verify_checksums` là tuỳ chọn của lần `Get`.

<div align="center">

| Ca | Byte hỏng | `verify_checksums` | `paranoid_checks` | Kết quả |
|:---|:---|:---:|:---:|:---|
| a | Value trong data block | 0 | 0 | `OK`, value sai (`value-0052`) |
| a | Value trong data block | 1 | 0 | `Corruption: block checksum mismatch` |
| a | Value trong data block | 0 | 1 | `OK`, value sai |
| b | Key trong index block | 0 hay 1 | 0 | `NotFound` cho key có thật |
| b | Key trong index block | 0 | 1 | `Corruption: block checksum mismatch` |
| c | Byte type `0x00` thành `0x02` | 0 | 0 | `Corruption: bad block type` |
| c | Byte type `0x00` thành `0x02` | 1 | 0 | `Corruption: block checksum mismatch` |
| d1 | Một byte literal trong block Snappy | 0 | 0 | `OK`, value sai (`value-0043`) |
| d1 | Một byte literal trong block Snappy | 1 | 0 | `Corruption: block checksum mismatch` |
| d2 | Varint độ dài của block Snappy | 0 | 0 | `Corruption: corrupted compressed block contents` |
| d2 | Varint độ dài của block Snappy | 1 | 0 | `Corruption: block checksum mismatch` |
| e | Như a, rồi `CompactRange` | | 0 | Thành công, value sai được ghi lại với CRC mới hợp lệ |
| e | Như a, rồi `CompactRange` | | 1 | `Compaction error`, mọi `Put` sau đó trả lỗi |

</div>

Đọc output:

- **Database gốc:** file 5, 13728 byte, 4 data block, metaindex rỗng 8 byte và index 95 byte. Bộ kiểm CRC thấy 6 block khớp.
- **Ca a:** byte `4` của `value-0042` thành `5`. Bộ kiểm CRC báo data block 1 `MISMATCH`: CRC lưu vẫn là CRC của nội dung cũ. Không kiểm thì `Get` trả `value-0052` mà không báo gì. Bật `paranoid_checks` cũng không đổi điều đó: `Get` dùng `ReadOptions` của người gọi cho data block, suốt từ `DBImpl::Get` tới `ReadBlock`. `Version::Get` truyền nguyên `ReadOptions` đó xuống `TableCache::Get` ([`db/version_set.cc` dòng 354-360](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L354-L360)), rồi `Table::InternalGet` ([`db/table_cache.cc` dòng 100-112](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L100-L112)), và `paranoid_checks` không chen vào đường này.
- **Ca b:** index key `k0036` thành `k0037`. `Get(k0037)` trả `NotFound` dù `k0037` có trong data block 1, kể cả khi `verify_checksums` bật. Index block hỏng nói data block 0 chứa mọi key tới `k0037`, nên `InternalGet` tìm trong data block 0 và không thấy (mục 6). Chỉ `paranoid_checks` bắt được lỗi này, lúc `Table::Open` đọc index block. `DB::Open` vẫn `OK`, vì table chỉ được mở ở lần `Get` đầu (mục 3).
- **Ca c:** byte type thành `0x02`. Không kiểm CRC thì `ReadBlock` rơi vào nhánh `default` của `switch` và báo `bad block type` ([`table/format.cc` dòng 133-135](https://github.com/google/leveldb/blob/1.23/table/format.cc#L133-L135)). Có kiểm thì lỗi bị bắt ở bước CRC trước, vì CRC phủ cả byte type.
- **Ca d1:** byte 673 của file, chữ số cuối của `value-0042` trong luồng Snappy, thành `3`. Byte đó là dữ liệu của một literal 1 byte (khối Output ngay sau danh sách này), nên luồng vẫn đúng cấu trúc, giải nén thành công, và `Get` trả `value-0043` mà không báo gì. CRC tính trên bản nén nên `verify_checksums` bắt được.
- **Ca d2:** varint độ dài `d0 20` (4176) thành `d1 20` (4177). Snappy hết luồng khi mới ghi 4176 byte, nên giải nén thất bại: `corrupted compressed block contents` ([`table/format.cc` dòng 121-126](https://github.com/google/leveldb/blob/1.23/table/format.cc#L121-L126)).
- **Ca e, `paranoid_checks=0`:** compaction đọc data block 1 mà không kiểm CRC, rồi `TableBuilder` tính CRC mới trên nội dung sai. Table mới `000011.ldb` ở level 1 có data block 1 với CRC `80abd19c`, đúng bằng `calc` của ca a, và bộ kiểm CRC thấy 6 block khớp. `Get` có `verify_checksums=1` giờ trả `value-0052` với status `OK`. Từ đây không bước kiểm nào còn phát hiện được hỏng này.
- **Ca e, `paranoid_checks=1`:** compaction đọc input với `verify_checksums = paranoid_checks` ([`db/version_set.cc` dòng 1220-1223](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1220-L1223)), nên gặp lỗi CRC ở data block 1. Nó không dừng ngay mà đọc tiếp các block sau, và chỉ xét lỗi khi đóng file output (mục 10.4 đo điều này). LOG ghi `Compaction error: Corruption: block checksum mismatch` ([`db/db_impl.cc` dòng 765](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L765)). Lỗi thành lỗi nền của database ([dòng 654-660](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L654-L660)), và mọi lần ghi sau đó trả lỗi này ([dòng 1331-1334](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1331-L1334)). File output dở `000011.ldb` không bị xoá, vì `RemoveObsoleteFiles` không chạy khi có lỗi nền ([dòng 228-232](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L228-L232)). Lần mở database sau xoá nó (`Delete type=2 #11`).

Lệnh dưới đây cắt luồng nén của data block 1 trong table Snappy (handle offset 541, size 543), rồi liệt kê các phần tử của nó bằng script liệt kê phần tử ở mục 5.1. `awk` chỉ giữ các phần tử có byte tag Snappy ở byte 124 tới 139 của luồng, tức byte 665 tới 680 của file, và in thêm offset trong file.

<details>
<summary>Output</summary>

```bash
cd snappy
dd if=base/000005.ldb of=d1.snp bs=1 skip=541 count=543 status=none
python3 -I ../snappy_ops.py d1.snp d1.raw > d1.ops
sed -n '1p;$p' d1.ops
# -> stream 543 bytes, length varint 2 bytes = 4176
# -> uncompressed 4176 bytes
awk -F'[= ]' '$1 == "at" && $2 >= 124 && $2 <= 139 {print "file=" 541 + $2, $0}' d1.ops
# -> file=665 at=124 out=568 literal len=3 header=1
# -> file=669 at=128 out=571 copy len=15 offset=112 header=3
# -> file=672 at=131 out=586 literal len=1 header=1
# -> file=674 at=133 out=587 copy len=64 offset=112 header=3
# -> file=677 at=136 out=651 copy len=29 offset=112 header=3
# -> file=680 at=139 out=680 literal len=3 header=1
xxd -g1 -s 565 -l 22 d1.raw
# -> 00000235: 04 09 64 32 01 2b 00 00 00 00 00 00 76 61 6c 75  ..d2.+......valu
# -> 00000245: 65 2d 30 30 34 32                                e-0042
xxd -g1 -s 672 -l 11 d1.raw
# -> 000002a0: 71 75 69 63 6b 04 09 64 33 01 2c                 quick..d3.,
```

</details>

Đọc output:

- **Sáu phần tử** là ranh giới thật của dòng `xxd` ở offset `0x299` = 665 của ca d1. Đó là các byte tag Snappy `08` (literal 3 byte), `3a` (copy 15 byte, offset 112), `00` (literal 1 byte), `fe` (copy 64 byte), `72` (copy 29 byte), rồi `08` của entry kế tiếp ([`format_description.txt` dòng 46-104](https://github.com/google/snappy/blob/1.1.10/format_description.txt#L46-L104)).
- **`literal len=3` ở 665:** `32 01 2b` là chữ số cuối `2` của key `k0042` và 2 byte đầu của tag internal key (type 1, sequence 43). **`copy len=15 offset=112`:** 6 byte 0 còn lại của tag và `value-004`, chép từ entry `k0041` đứng trước đúng 112 byte, cỡ một entry.
- **`literal len=1` ở 672:** byte dữ liệu của nó ở 673 là `32`, chữ số `2` của `value-0042`. Ca d1 đổi đúng byte này. Đổi byte dữ liệu của literal không đổi cấu trúc luồng.
- **`copy len=64` và `copy len=29`:** một copy với offset 2 byte dài tối đa 64 byte, nên đoạn 93 byte tách làm hai. Hai dòng `xxd` của bản giải nén cho thấy 93 byte đó là 90 byte cuối của value `k0042` và 3 byte header `04 09 64` của `k0043`. Phần tử kế tiếp bắt đầu đúng ở `out=680`.

> **Muốn phát hiện hỏng dữ liệu thì phải bật cả hai tuỳ chọn.** `verify_checksums` cho từng lần đọc bắt hỏng ở data block. `paranoid_checks` bắt hỏng ở index block lúc mở table, và chặn compaction chép dữ liệu hỏng sang file mới với CRC mới.

Các phép tính ở trên:

```bash
python3 -c '
print("value-0042 at", 0x1295, "-> digit 4 at", 0x1295 + 8)
print("index block at", 0x350c, "-> last char of k0036 at", 0x350c + 7)
print("index value 00 cf 20: offset", 0, "size", (0xcf & 0x7f) | (0x20 << 7))
print("data1 trailer type byte at", 4180 + 4176, " xxd start", 0x20a0)
print("keys in data1: k0037..k0073 =", 73 - 37 + 1)
print("snappy data1 at", 0x21d, " varint d0 20 =", (0xd0 & 0x7f) | (0x20 << 7), " d1 20 =", (0xd1 & 0x7f) | (0x20 << 7))
print("xxd 0x299 =", 0x299, " literal byte at", 0x299 + 8)
print("plain table size:", 13580 + 95 + 5 + 48, " snappy table size:", 1843 + 82 + 5 + 48)
print("restarts in data1: 37 entries, interval 16 ->", (37 + 15) // 16)
'
# -> value-0042 at 4757 -> digit 4 at 4765
# -> index block at 13580 -> last char of k0036 at 13587
# -> index value 00 cf 20: offset 0 size 4175
# -> data1 trailer type byte at 8356  xxd start 8352
# -> keys in data1: k0037..k0073 = 37
# -> snappy data1 at 541  varint d0 20 = 4176  d1 20 = 4177
# -> xxd 0x299 = 665  literal byte at 673
# -> plain table size: 13728  snappy table size: 1978
# -> restarts in data1: 37 entries, interval 16 -> 3
```

```bash
python3 -c '
print("stream at 124..139 -> file", 541 + 124, "..", 541 + 139)
print("data byte of the 1-byte literal: file", 672 + 1, " out", 586)
print("entry size: header 3 + key 9 + value 100 =", 3 + 9 + 100)
print("value of k0042: out", 571 + 6, "..", 571 + 6 + 100 - 1, " digit at", 571 + 6 + 9)
print("value bytes after the digit:", 677 - 587)
print("copy 64 + copy 29 =", 64 + 29, "= 90 + 3 header bytes of k0043; next element at out", 587 + 64 + 29)
print("stream bytes per entry:", 139 - 124, "=", (1 + 3) + 3 + (1 + 1) + 3 + 3)
'
# -> stream at 124..139 -> file 665 .. 680
# -> data byte of the 1-byte literal: file 673  out 586
# -> entry size: header 3 + key 9 + value 100 = 112
# -> value of k0042: out 577 .. 676  digit at 586
# -> value bytes after the digit: 90
# -> copy 64 + copy 29 = 93 = 90 + 3 header bytes of k0043; next element at out 680
# -> stream bytes per entry: 15 = 15
```

## 6. Index block

> **Index block có đúng một entry cho mỗi data block. Key của entry lớn hơn hay bằng mọi key trong block và nhỏ hơn key đầu của block sau.** Value là block handle của block. Key được rút ngắn khi byte khác đầu tiên của hai key cách nhau ít nhất 2; khi đó nó không phải key nào có trong file. Entry của một block chỉ được ghi khi builder đã thấy key đầu của block sau.

`doc/table_format.md` định nghĩa index block như sau ([dòng 41-44](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L41-L44)): "This block contains one entry per data block, where the key is a string >= last key in that data block and before the first key in the successive data block. The value is the BlockHandle for the data block." Để tra một key `k`, `Table::InternalGet` gọi `Seek(k)` trên index block và lấy entry đầu tiên có key lớn hơn hay bằng `k` ([`table/table.cc` dòng 214-242](https://github.com/google/leveldb/blob/1.23/table/table.cc#L214-L242)). Block mà entry đó trỏ tới là block duy nhất có thể chứa `k` (mục 10.2).

Key của entry được gọi là separator. Dùng ngay key cuối của block cũng đúng định nghĩa, nhưng một chuỗi ngắn hơn cũng đủ. Comment trong `TableBuilder` nêu ví dụ ([`table/table_builder.cc` dòng 50-56](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L50-L56)): giữa `"the quick brown fox"` và `"the who"` có thể dùng `"the r"`. Index block được đọc một lần lúc mở table và được giữ tới khi table đóng ([`table/table.cc` dòng 38-80](https://github.com/google/leveldb/blob/1.23/table/table.cc#L38-L80)). Separator ngắn làm index block nhỏ đi. File nhỏ hơn, và bộ nhớ giữ index của mỗi table đang mở cũng nhỏ hơn.

Các quy tắc dựng index block:

- **Separator, `FindShortestSeparator(start, limit)`** ([`util/comparator.cc` dòng 31-52](https://github.com/google/leveldb/blob/1.23/util/comparator.cc#L31-L52)). `start` là key cuối của block, `limit` là key đầu của block sau. Hàm tìm byte khác nhau đầu tiên, ở vị trí `i`. Nếu một chuỗi là prefix của chuỗi kia thì giữ nguyên. Nếu `start[i] < 0xff` và `start[i] + 1 < limit[i]` thì tăng `start[i]` lên 1 và cắt chuỗi sau vị trí `i`. Ngược lại giữ nguyên.
- **Successor cho block cuối, `FindShortSuccessor(key)`** ([dòng 54-66](https://github.com/google/leveldb/blob/1.23/util/comparator.cc#L54-L66)). Block cuối không có block sau, nên chỉ cần một chuỗi lớn hơn hay bằng key cuối. Hàm tăng byte đầu tiên khác `0xff` lên 1 và cắt chuỗi sau byte đó. Chuỗi toàn `0xff` giữ nguyên.
- **Bản cho internal key** ([`db/dbformat.cc` dòng 65-97](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L65-L97)). Table lưu internal key, gồm user key và 8 byte tag ([storage.md mục 4.2](../storage.md#42-internal-key)). `InternalKeyComparator` chỉ rút phần user key. Nếu user key sau khi rút ngắn hơn và lớn hơn user key của `start`, `InternalKeyComparator` gắn cho nó tag lớn nhất, `PackSequenceAndType(kMaxSequenceNumber, kValueTypeForSeek)`. Nếu không, separator là nguyên internal key `start`, kể cả tag thật.
- **Restart interval 1** ([`table/table_builder.cc` dòng 35](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L35)). Mọi entry của index block là một restart point, nên `shared` luôn là 0 và key lưu đầy đủ (mục 4.2).
- **Entry chờ key đầu của block sau** ([dòng 102-109](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L102-L109)). Khi một data block được ghi, builder chỉ giữ handle của nó và bật `pending_index_entry`. `Add` của key kế tiếp mới tính separator và thêm entry. Entry của block cuối được thêm trong `Finish`, bằng `FindShortSuccessor` ([dòng 228-238](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L228-L238)).

Hai hàm rút key được phép không làm gì. Comment ở [`include/leveldb/comparator.h` dòng 45-54](https://github.com/google/leveldb/blob/1.23/include/leveldb/comparator.h#L45-L54) nói "an implementation of this method that does nothing is correct". Điều bắt buộc chỉ là kết quả nằm trong `[start, limit)` theo thứ tự của chính comparator đó.

Chương trình dưới đây gọi thẳng hai hàm của comparator bytewise và của `InternalKeyComparator` trên vài cặp key, rồi in kết quả dạng hex. Phần cuối so tag lớn nhất với bốn tag khác của cùng user key `"the r"`.

<details>
<summary>Code</summary>

```cpp
// Calls FindShortestSeparator / FindShortSuccessor of the bytewise and the
// internal key comparator directly and prints the results in hex.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     separator_cases.cpp leveldb-1.23/build/libleveldb.a -o separator_cases
//   ./separator_cases
#include <cstdio>
#include <string>

#include "db/dbformat.h"
#include "leveldb/comparator.h"

using namespace leveldb;

static std::string hex(const std::string& s) {
  std::string out;
  char buf[4];
  for (unsigned char c : s) {
    std::snprintf(buf, sizeof(buf), "%02x ", c);
    out += buf;
  }
  if (!out.empty()) out.pop_back();
  return out;
}

static void sep(const std::string& start, const std::string& limit) {
  std::string s = start;
  BytewiseComparator()->FindShortestSeparator(&s, limit);
  std::printf("sep  start=[%s] limit=[%s]\n  -> [%s] (%zu -> %zu bytes)\n",
              hex(start).c_str(), hex(limit).c_str(), hex(s).c_str(),
              start.size(), s.size());
}

static void succ(const std::string& key) {
  std::string s = key;
  BytewiseComparator()->FindShortSuccessor(&s);
  std::printf("succ key=[%s]\n  -> [%s] (%zu -> %zu bytes)\n",
              hex(key).c_str(), hex(s).c_str(), key.size(), s.size());
}

static int sgn(int r) { return (r > 0) - (r < 0); }

static std::string ikey(const std::string& user, SequenceNumber seq,
                        ValueType t) {
  std::string r;
  AppendInternalKey(&r, ParsedInternalKey(user, seq, t));
  return r;
}

static void show_ikey(const char* label, const std::string& k) {
  ParsedInternalKey p;
  ParseInternalKey(k, &p);
  std::printf("  %s [%s]\n    user=[%s] tag=[%s] seq=%llu type=%d\n", label,
              hex(k).c_str(), hex(p.user_key.ToString()).c_str(),
              hex(k.substr(k.size() - 8)).c_str(),
              (unsigned long long)p.sequence, (int)p.type);
}

int main() {
  std::printf("== bytewise ==\n");
  sep("the quick brown fox", "the who");
  sep("abc1", "abc2");
  sep("abc", "abcd");
  sep(std::string("ab\xff\x01", 4), "ac");
  succ("key099");
  succ(std::string("\xff\xff", 2));

  InternalKeyComparator icmp(BytewiseComparator());
  std::printf("== internal: separator ==\n");
  struct sep_case {
    std::string start, limit;
  } cases[] = {
      {ikey("the quick brown fox", 5, kTypeValue), ikey("the who", 3, kTypeValue)},
      {ikey("abc1", 7, kTypeValue), ikey("abc2", 2, kTypeValue)},
      {ikey("k", 9, kTypeValue), ikey("k", 4, kTypeDeletion)},
  };
  for (const sep_case& c : cases) {
    std::string s = c.start;
    icmp.FindShortestSeparator(&s, c.limit);
    show_ikey("start", c.start);
    show_ikey("limit", c.limit);
    show_ikey("sep  ", s);
    std::printf("    cmp(start,sep)=%d cmp(sep,limit)=%d\n",
                sgn(icmp.Compare(c.start, s)), sgn(icmp.Compare(s, c.limit)));
  }

  std::printf("== internal: successor ==\n");
  std::string keys[] = {ikey("key099", 5, kTypeValue),
                        ikey(std::string("\xff\xff", 2), 5, kTypeValue)};
  for (const std::string& k : keys) {
    std::string s = k;
    icmp.FindShortSuccessor(&s);
    show_ikey("key  ", k);
    show_ikey("succ ", s);
    std::printf("    cmp(key,succ)=%d\n", sgn(icmp.Compare(k, s)));
  }

  std::printf("== max tag vs other tags of user key \"the r\" ==\n");
  std::string top = ikey("the r", kMaxSequenceNumber, kValueTypeForSeek);
  std::printf("  max tag [%s]\n", hex(top.substr(5)).c_str());
  struct other_tag {
    SequenceNumber seq;
    ValueType t;
  } others[] = {{kMaxSequenceNumber, kTypeDeletion},
                {kMaxSequenceNumber - 1, kTypeValue},
                {5, kTypeValue},
                {0, kTypeDeletion}};
  for (const other_tag& o : others) {
    std::string k = ikey("the r", o.seq, o.t);
    std::printf("  seq=%llu type=%d tag=[%s] cmp(max,this)=%d\n",
                (unsigned long long)o.seq, (int)o.t,
                hex(k.substr(5)).c_str(), sgn(icmp.Compare(top, k)));
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include separator_cases.cpp leveldb-1.23/build/libleveldb.a -o separator_cases && ./separator_cases
# -> == bytewise ==
# -> sep  start=[74 68 65 20 71 75 69 63 6b 20 62 72 6f 77 6e 20 66 6f 78] limit=[74 68 65 20 77 68 6f]
# ->   -> [74 68 65 20 72] (19 -> 5 bytes)
# -> sep  start=[61 62 63 31] limit=[61 62 63 32]
# ->   -> [61 62 63 31] (4 -> 4 bytes)
# -> sep  start=[61 62 63] limit=[61 62 63 64]
# ->   -> [61 62 63] (3 -> 3 bytes)
# -> sep  start=[61 62 ff 01] limit=[61 63]
# ->   -> [61 62 ff 01] (4 -> 4 bytes)
# -> succ key=[6b 65 79 30 39 39]
# ->   -> [6c] (6 -> 1 bytes)
# -> succ key=[ff ff]
# ->   -> [ff ff] (2 -> 2 bytes)
# -> == internal: separator ==
# ->   start [74 68 65 20 71 75 69 63 6b 20 62 72 6f 77 6e 20 66 6f 78 01 05 00 00 00 00 00 00]
# ->     user=[74 68 65 20 71 75 69 63 6b 20 62 72 6f 77 6e 20 66 6f 78] tag=[01 05 00 00 00 00 00 00] seq=5 type=1
# ->   limit [74 68 65 20 77 68 6f 01 03 00 00 00 00 00 00]
# ->     user=[74 68 65 20 77 68 6f] tag=[01 03 00 00 00 00 00 00] seq=3 type=1
# ->   sep   [74 68 65 20 72 01 ff ff ff ff ff ff ff]
# ->     user=[74 68 65 20 72] tag=[01 ff ff ff ff ff ff ff] seq=72057594037927935 type=1
# ->     cmp(start,sep)=-1 cmp(sep,limit)=-1
# ->   start [61 62 63 31 01 07 00 00 00 00 00 00]
# ->     user=[61 62 63 31] tag=[01 07 00 00 00 00 00 00] seq=7 type=1
# ->   limit [61 62 63 32 01 02 00 00 00 00 00 00]
# ->     user=[61 62 63 32] tag=[01 02 00 00 00 00 00 00] seq=2 type=1
# ->   sep   [61 62 63 31 01 07 00 00 00 00 00 00]
# ->     user=[61 62 63 31] tag=[01 07 00 00 00 00 00 00] seq=7 type=1
# ->     cmp(start,sep)=0 cmp(sep,limit)=-1
# ->   start [6b 01 09 00 00 00 00 00 00]
# ->     user=[6b] tag=[01 09 00 00 00 00 00 00] seq=9 type=1
# ->   limit [6b 00 04 00 00 00 00 00 00]
# ->     user=[6b] tag=[00 04 00 00 00 00 00 00] seq=4 type=0
# ->   sep   [6b 01 09 00 00 00 00 00 00]
# ->     user=[6b] tag=[01 09 00 00 00 00 00 00] seq=9 type=1
# ->     cmp(start,sep)=0 cmp(sep,limit)=-1
# -> == internal: successor ==
# ->   key   [6b 65 79 30 39 39 01 05 00 00 00 00 00 00]
# ->     user=[6b 65 79 30 39 39] tag=[01 05 00 00 00 00 00 00] seq=5 type=1
# ->   succ  [6c 01 ff ff ff ff ff ff ff]
# ->     user=[6c] tag=[01 ff ff ff ff ff ff ff] seq=72057594037927935 type=1
# ->     cmp(key,succ)=-1
# ->   key   [ff ff 01 05 00 00 00 00 00 00]
# ->     user=[ff ff] tag=[01 05 00 00 00 00 00 00] seq=5 type=1
# ->   succ  [ff ff 01 05 00 00 00 00 00 00]
# ->     user=[ff ff] tag=[01 05 00 00 00 00 00 00] seq=5 type=1
# ->     cmp(key,succ)=0
# -> == max tag vs other tags of user key "the r" ==
# ->   max tag [01 ff ff ff ff ff ff ff]
# ->   seq=72057594037927935 type=0 tag=[00 ff ff ff ff ff ff ff] cmp(max,this)=-1
# ->   seq=72057594037927934 type=1 tag=[01 fe ff ff ff ff ff ff] cmp(max,this)=-1
# ->   seq=5 type=1 tag=[01 05 00 00 00 00 00 00] cmp(max,this)=-1
# ->   seq=0 type=0 tag=[00 00 00 00 00 00 00 00] cmp(max,this)=-1
```

</details>

Bảng dưới tóm tắt bốn ca separator bytewise ở đầu output.

<div align="center">

| `start` | `limit` | Byte khác đầu tiên | `start[i] + 1 < limit[i]` | Kết quả |
|:---|:---|:---|:---:|:---|
| `the quick brown fox` | `the who` | `i = 4`, `q` (`0x71`) và `w` (`0x77`) | đúng | `the r`, 19 còn 5 byte |
| `abc1` | `abc2` | `i = 3`, `1` (`0x31`) và `2` (`0x32`) | sai | giữ nguyên |
| `abc` | `abcd` | không có, `abc` là prefix của `abcd` | | giữ nguyên |
| `ab\xff\x01` | `ac` | `i = 1`, `b` (`0x62`) và `c` (`0x63`) | sai | giữ nguyên |

</div>

Đọc output:

- **`abc1` và `abc2`:** tăng `1` lên thì ra `abc2`, bằng `limit`, không còn nhỏ hơn nó. Vì thế điều kiện là nhỏ hơn hẳn.
- **`ab\xff\x01` và `ac`:** hàm chỉ xét byte ở vị trí khác đầu tiên. Byte `0xff` phía sau không được xét.
- **Successor:** `key099` thành `l`, vì byte đầu `k` (`0x6b`) tăng thành `0x6c`. `\xff\xff` giữ nguyên.
- **Internal, ca 1:** user key rút thành `the r` và nhận tag `01 ff ff ff ff ff ff ff`. Đây là `(kMaxSequenceNumber << 8) | 1` ghi little-endian, với `kMaxSequenceNumber` = $2^{56} - 1$ = 72057594037927935 ([`db/dbformat.h` dòng 54-67](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L54-L67), [`db/dbformat.cc` dòng 15-19](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L15-L19)). `cmp(start,sep)=-1 cmp(sep,limit)=-1`: separator nằm giữa hai key.
- **Internal, ca 2:** `abc1` không rút được, nên separator là nguyên internal key `start`, với tag thật seq 7.
- **Internal, ca 3:** cùng user key `k` nằm ở cuối block này và đầu block sau, seq 9 và seq 4. Hai user key bằng nhau nên không rút được, separator là `start`. `cmp(sep,limit)=-1` vì cùng user key thì seq lớn hơn đứng trước ([storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key)).
- **Successor internal:** `key099` thành `l` cộng tag lớn nhất. `\xff\xff` giữ nguyên cả tag thật.
- **Bốn dòng cuối:** tag lớn nhất đứng trước mọi internal key khác cùng user key, kể cả key seq lớn nhất type 0 và key seq `kMaxSequenceNumber - 1`. Cùng user key thì internal key so số 64 bit `(seq << 8) | type` theo thứ tự giảm dần ([`db/dbformat.cc` dòng 47-63](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L47-L63)). `0xffffffffffffff01` là giá trị lớn nhất với seq và type hợp lệ (seq ≤ `kMaxSequenceNumber`, type ≤ `kValueTypeForSeek`). Hai `assert` của `PackSequenceAndType` chỉ kiểm điều này ở bản Debug. Vì vậy separator rút gọn là internal key nhỏ nhất có user key đó.

Separator chỉ được rút khi user key mới nằm hẳn giữa user key của `start` và của `limit`. Cộng với thứ tự tag ở dòng trên, separator rút gọn luôn nằm giữa `start` và `limit`, bất kể tag. Lab chỉ kiểm điều đó trên ba ca internal, trong đó một ca có rút gọn.

Các phép tính ở trên:

```bash
python3 - <<'PY'
mx = (1 << 56) - 1
tag = (mx << 8) | 1
print(mx, hex(tag), tag.to_bytes(8, "little").hex(" "))
print(hex(ord("q")), hex(ord("r")), hex(ord("w")), 0x71 + 1 < 0x77)
print(0x31 + 1 < 0x32, 0x62 + 1 < 0x63)
print(hex(ord("u")), hex(ord("v")), hex(ord("k")), hex(ord("l")))
PY
# -> 72057594037927935 0xffffffffffffff01 01 ff ff ff ff ff ff ff
# -> 0x71 0x72 0x77 True
# -> False False
# -> 0x75 0x76 0x6b 0x6c
```

Chương trình dưới đây ghi 90 key `user%06d_profile` vào một database mới, value 200 byte, không nén, không filter, rồi flush memtable thành một table. Số trong key là `i * step`: `step = 1` cho key liền nhau, `step = 7` cho key cách nhau 7. Lệnh `get` của nó mở database và `Get` một key, với `paranoid_checks` cho ở dòng lệnh. Khối Output ghi database `step = 1`.

<details>
<summary>Code</summary>

```cpp
// Writes keys user%06d_profile (i*step, value 200 bytes) into a new database
// "db" without compression and without filter, flushes the memtable to one
// table, and prints the table file. "get" mode reads one key back.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     index_dump.cpp leveldb-1.23/build/libleveldb.a -o index_dump
//   ./index_dump write <count> <step>
//   ./index_dump get <dir> <key> <paranoid 0|1>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "db/db_impl.h"
#include "leveldb/db.h"

using namespace leveldb;

static int do_write(int count, int step) {
  Options opt;
  opt.create_if_missing = true;
  opt.error_if_exists = true;
  opt.compression = kNoCompression;
  DB* db;
  Status s = DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::string value(200, 'v');
  char key[32];
  for (int i = 0; i < count; i++) {
    std::snprintf(key, sizeof(key), "user%06d_profile", i * step);
    db->Put(WriteOptions(), key, value);
  }
  s = static_cast<DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("TEST_CompactMemTable: %s\n", s.ToString().c_str());
  std::string prop;
  db->GetProperty("leveldb.sstables", &prop);
  // Print only the file lines, prefixed with their level header.
  std::string level;
  size_t pos = 0;
  while (pos < prop.size()) {
    size_t end = prop.find('\n', pos);
    std::string line = prop.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("--- ", 0) == 0) {
      level = line;
    } else if (!line.empty()) {
      std::printf("%s%s\n", level.c_str(), line.c_str());
    }
  }
  delete db;
  return 0;
}

static int do_get(const char* dir, const char* key, bool paranoid) {
  Options opt;
  opt.paranoid_checks = paranoid;
  DB* db;
  Status s = DB::Open(opt, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::string value;
  s = db->Get(ReadOptions(), key, &value);
  std::printf("paranoid_checks=%d Get(%s): %s value_size=%zu\n", paranoid, key,
              s.ToString().c_str(), value.size());
  delete db;
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 4 && std::strcmp(argv[1], "write") == 0) {
    return do_write(std::atoi(argv[2]), std::atoi(argv[3]));
  }
  if (argc == 5 && std::strcmp(argv[1], "get") == 0) {
    return do_get(argv[2], argv[3], std::atoi(argv[4]) != 0);
  }
  std::printf("usage: index_dump write <count> <step> | get <dir> <key> <0|1>\n");
  return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include index_dump.cpp leveldb-1.23/build/libleveldb.a -o index_dump
rm -rf db db_bad && ./index_dump write 90 1
# -> TEST_CompactMemTable: OK
# -> --- level 2 --- 5:20298['user000000_profile' @ 1 : 1 .. 'user000089_profile' @ 90 : 1]
```

</details>

Bộ parse dưới đây đọc file không dùng code LevelDB: footer, index block, từng data block. Nó kiểm `key cuối của block <= separator < key đầu của block sau` theo thứ tự internal key. Khối Output chạy nó trên database `step = 1`, rồi ghi lại database với `step = 7` và chạy nó lần nữa.

<details>
<summary>Code</summary>

```python
# parse_index.py: parse a LevelDB 1.23 table file without LevelDB code, print
# the index block entries and check last_key <= separator < next_first_key.
# Run: python3 -I parse_index.py db/000005.ldb
#      python3 -I parse_index.py db_bad/000005.ldb --patch   (lower 1 byte)
import struct
import sys

MAGIC = 0xdb4775248b80fb57

def varint(buf, pos):
    shift = 0
    result = 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def entries(block):
    # Yield (entry_offset, shared, non_shared, key, value) of one block.
    n_restarts = struct.unpack_from('<I', block, len(block) - 4)[0]
    limit = len(block) - 4 - 4 * n_restarts
    pos = 0
    key = b''
    while pos < limit:
        start = pos
        shared, pos = varint(block, pos)
        non_shared, pos = varint(block, pos)
        vlen, pos = varint(block, pos)
        key = key[:shared] + block[pos:pos + non_shared]
        pos += non_shared
        value = block[pos:pos + vlen]
        pos += vlen
        yield start, shared, non_shared, key, value

def restarts(block):
    n = struct.unpack_from('<I', block, len(block) - 4)[0]
    base = len(block) - 4 - 4 * n
    return [struct.unpack_from('<I', block, base + 4 * i)[0] for i in range(n)]

def handle(buf, pos=0):
    off, pos = varint(buf, pos)
    size, pos = varint(buf, pos)
    return off, size, pos

def split_ikey(k):
    tag = struct.unpack('<Q', k[-8:])[0]
    return k[:-8], tag >> 8, tag & 0xff, tag

def order(k):
    # Internal key order: user key ascending, then tag descending.
    user, _, _, tag = split_ikey(k)
    return (user, -tag)

def show(k):
    user, seq, typ, _ = split_ikey(k)
    return "'%s' @ %d : %d" % (user.decode('latin-1'), seq, typ)

def main():
    path = sys.argv[1]
    data = bytearray(open(path, 'rb').read())
    footer = data[-48:]
    assert struct.unpack('<Q', footer[40:48])[0] == MAGIC
    _, _, p = handle(footer)
    ix_off, ix_size, _ = handle(footer, p)
    index = bytes(data[ix_off:ix_off + ix_size])
    ents = list(entries(index))
    print('file %d bytes, index block offset %d size %d, %d entries'
          % (len(data), ix_off, ix_size, len(ents)))

    blocks = []
    for _, _, _, sep, val in ents:
        off, size, _ = handle(val)
        keys = [k for _, _, _, k, _ in entries(bytes(data[off:off + size]))]
        blocks.append((off, size, keys))

    if '--patch' in sys.argv:
        for i, (start, _, non_shared, sep, val) in enumerate(ents):
            user = split_ikey(sep)[0]
            last_user = split_ikey(blocks[i][2][-1])[0]
            if len(user) < len(last_user):
                # Last byte of the shortened user key, minus 1.
                at = ix_off + start + 3 + len(user) - 1
                print('patch entry %d file offset %d: %02x -> %02x'
                      % (i, at, data[at], data[at] - 1))
                data[at] -= 1
                open(path, 'wb').write(data)
                return
        print('no shortened separator to patch')
        return

    full_size = 0
    for i, (start, shared, non_shared, sep, val) in enumerate(ents):
        off, size, keys = blocks[i]
        last = keys[-1]
        nxt = blocks[i + 1][2][0] if i + 1 < len(blocks) else None
        ok = order(last) <= order(sep) and (nxt is None or order(sep) < order(nxt))
        print('entry %d @%d shared=%d non_shared=%d value_len=%d'
              % (i, start, shared, non_shared, len(val)))
        print('  separator %s  [%s]' % (show(sep), sep.hex(' ')))
        print('  handle offset=%d size=%d  data block keys=%d' % (off, size, len(keys)))
        print('  last key  %s' % show(last))
        print('  next first %s' % (show(nxt) if nxt else '-'))
        print('  check last <= separator < next_first: %s' % ('ok' if ok else 'FAIL'))
        full_size += 3 + len(last) + len(val)
    rs = restarts(index)
    print('restarts %s count=%d' % (rs, len(rs)))
    print('restarts == entry offsets: %s' % (rs == [e[0] for e in ents]))
    full_size += 4 * len(ents) + 4
    print('index block size with separators %d, with full last keys %d'
          % (ix_size, full_size))

main()
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I parse_index.py db/000005.ldb | grep -E 'separator|size with'
# ->   separator 'user000018_profile' @ 19 : 1  [75 73 65 72 30 30 30 30 31 38 5f 70 72 6f 66 69 6c 65 01 13 00 00 00 00 00 00]
# ->   check last <= separator < next_first: ok
# ->   separator 'user000037_profile' @ 38 : 1  [75 73 65 72 30 30 30 30 33 37 5f 70 72 6f 66 69 6c 65 01 26 00 00 00 00 00 00]
# ->   check last <= separator < next_first: ok
# ->   separator 'user000056_profile' @ 57 : 1  [75 73 65 72 30 30 30 30 35 36 5f 70 72 6f 66 69 6c 65 01 39 00 00 00 00 00 00]
# ->   check last <= separator < next_first: ok
# ->   separator 'user000075_profile' @ 76 : 1  [75 73 65 72 30 30 30 30 37 35 5f 70 72 6f 66 69 6c 65 01 4c 00 00 00 00 00 00]
# ->   check last <= separator < next_first: ok
# ->   separator 'v' @ 72057594037927935 : 1  [76 01 ff ff ff ff ff ff ff]
# ->   check last <= separator < next_first: ok
# -> index block size with separators 172, with full last keys 189
rm -rf db && ./index_dump write 90 7
# -> TEST_CompactMemTable: OK
# -> --- level 2 --- 5:20344['user000000_profile' @ 1 : 1 .. 'user000623_profile' @ 90 : 1]
python3 -I parse_index.py db/000005.ldb
# -> file 20344 bytes, index block offset 20127 size 164, 5 entries
# -> entry 0 @0 shared=0 non_shared=26 value_len=3
# ->   separator 'user000126_profile' @ 19 : 1  [75 73 65 72 30 30 30 31 32 36 5f 70 72 6f 66 69 6c 65 01 13 00 00 00 00 00 00]
# ->   handle offset=0 size=4241  data block keys=19
# ->   last key  'user000126_profile' @ 19 : 1
# ->   next first 'user000133_profile' @ 20 : 1
# ->   check last <= separator < next_first: ok
# -> entry 1 @32 shared=0 non_shared=26 value_len=4
# ->   separator 'user000259_profile' @ 38 : 1  [75 73 65 72 30 30 30 32 35 39 5f 70 72 6f 66 69 6c 65 01 26 00 00 00 00 00 00]
# ->   handle offset=4246 size=4241  data block keys=19
# ->   last key  'user000259_profile' @ 38 : 1
# ->   next first 'user000266_profile' @ 39 : 1
# ->   check last <= separator < next_first: ok
# -> entry 2 @65 shared=0 non_shared=18 value_len=4
# ->   separator 'user000393' @ 72057594037927935 : 1  [75 73 65 72 30 30 30 33 39 33 01 ff ff ff ff ff ff ff]
# ->   handle offset=8492 size=4243  data block keys=19
# ->   last key  'user000392_profile' @ 57 : 1
# ->   next first 'user000399_profile' @ 58 : 1
# ->   check last <= separator < next_first: ok
# -> entry 3 @90 shared=0 non_shared=26 value_len=4
# ->   separator 'user000525_profile' @ 76 : 1  [75 73 65 72 30 30 30 35 32 35 5f 70 72 6f 66 69 6c 65 01 4c 00 00 00 00 00 00]
# ->   handle offset=12740 size=4243  data block keys=19
# ->   last key  'user000525_profile' @ 76 : 1
# ->   next first 'user000532_profile' @ 77 : 1
# ->   check last <= separator < next_first: ok
# -> entry 4 @123 shared=0 non_shared=9 value_len=5
# ->   separator 'v' @ 72057594037927935 : 1  [76 01 ff ff ff ff ff ff ff]
# ->   handle offset=16988 size=3121  data block keys=14
# ->   last key  'user000623_profile' @ 90 : 1
# ->   next first -
# ->   check last <= separator < next_first: ok
# -> restarts [0, 32, 65, 90, 123] count=5
# -> restarts == entry offsets: True
# -> index block size with separators 164, with full last keys 189
xxd -g1 -s 20127 -l 169 db/000005.ldb
# -> 00004e9f: 00 1a 03 75 73 65 72 30 30 30 31 32 36 5f 70 72  ...user000126_pr
# -> 00004eaf: 6f 66 69 6c 65 01 13 00 00 00 00 00 00 00 91 21  ofile..........!
# -> 00004ebf: 00 1a 04 75 73 65 72 30 30 30 32 35 39 5f 70 72  ...user000259_pr
# -> 00004ecf: 6f 66 69 6c 65 01 26 00 00 00 00 00 00 96 21 91  ofile.&.......!.
# -> 00004edf: 21 00 12 04 75 73 65 72 30 30 30 33 39 33 01 ff  !...user000393..
# -> 00004eef: ff ff ff ff ff ff ac 42 93 21 00 1a 04 75 73 65  .......B.!...use
# -> 00004eff: 72 30 30 30 35 32 35 5f 70 72 6f 66 69 6c 65 01  r000525_profile.
# -> 00004f0f: 4c 00 00 00 00 00 00 c4 63 93 21 00 09 05 76 01  L.......c.!...v.
# -> 00004f1f: ff ff ff ff ff ff ff dc 84 01 b1 18 00 00 00 00  ................
# -> 00004f2f: 20 00 00 00 41 00 00 00 5a 00 00 00 7b 00 00 00   ...A...Z...{...
# -> 00004f3f: 05 00 00 00 00 33 32 d3 fd                       .....32..
```

</details>

Đọc output:

- **`step = 1`:** bốn separator đầu là chính key cuối của block, với tag thật (`01 13 ...` là seq 19). Hai key liền nhau ở ranh giới block chỉ khác 1 ở byte khác đầu tiên, như `user000018` và `user000019` (`0x38` và `0x39`), nên không rút được. Chỉ entry cuối rút được, thành `v` với tag lớn nhất. Index block 172 byte, so với 189 byte nếu entry nào cũng dùng key cuối đầy đủ.
- **`step = 7`, `file 20344 bytes, index block offset 20127 size 164, 5 entries`:** bộ parse lấy vị trí index block từ handle thứ hai của footer (mục 3). 5 entry ứng với 5 data block 19, 19, 19, 19 và 14 key.
- **Separator của `step = 7`:** entry 0, 1 và 3 không rút được, vì byte khác đầu tiên chỉ hơn nhau 1 (`user000126` và `user000133` khác ở `0x32` và `0x33`). Entry 2 nằm giữa `user000392` và `user000399`, byte khác là `0x32` và `0x39`. Byte `0x32` tăng thành `0x33` vẫn nhỏ hơn `0x39`, nên separator là `user000393`, 10 byte, cộng tag lớn nhất. Entry 4 là successor `v` của `user000623_profile`.
- **`value_len=3`, `4`, `4`, `4`, `5`:** độ dài handle, tức hai varint64. Offset 0 tốn 1 byte, offset 4246, 8492, 12740 tốn 2 byte, offset 16988 lớn hơn $2^{14} - 1$ nên tốn 3 byte. Size nào cũng tốn 2 byte.
- **`shared=0` ở mọi entry** dù các separator chung prefix `user000`, và **`restarts == entry offsets: True`:** restart interval 1.
- **`with separators 164, with full last keys 189`:** chỉ entry 2 (ngắn hơn 8 byte) và entry 4 (ngắn hơn 17 byte) khác key cuối. Separator tiết kiệm 13.2% cỡ index block.
- **`check last <= separator < next_first: ok`:** điều kiện là `<=` vì entry không rút có separator bằng đúng key cuối.

Bảng dưới chú thích 169 byte `xxd` in ra: 164 byte index block và 5 byte trailer.

<div align="center">

| Offset trong file | Byte | Ý nghĩa |
|---:|:---|:---|
| 20127 | `00 1a 03` | Entry 0: shared 0, non_shared 26, value_len 3 |
| 20130 | `75 73 ... 65` `01 13 00 00 00 00 00 00` | Key `user000126_profile`, tag seq 19 type 1 |
| 20156 | `00 91 21` | Handle: offset 0, size 4241 |
| 20159 | `00 1a 04` ... `96 21 91 21` | Entry 1: `user000259_profile` seq 38, handle offset 4246 size 4241 |
| 20192 | `00 12 04` ... `01 ff ff ff ff ff ff ff` `ac 42 93 21` | Entry 2: non_shared 18, `user000393` và tag lớn nhất, handle offset 8492 size 4243 |
| 20217 | `00 1a 04` ... `c4 63 93 21` | Entry 3: `user000525_profile` seq 76, handle offset 12740 size 4243 |
| 20250 | `00 09 05` `76` `01 ff ff ff ff ff ff ff` `dc 84 01 b1 18` | Entry 4: `v` và tag lớn nhất, handle offset 16988 size 3121 |
| 20267 | `00 00 00 00` `20 00 00 00` ... `7b 00 00 00` | Mảng restart: 0, 32, 65, 90, 123 |
| 20287 | `05 00 00 00` | `num_restarts` = 5 |
| 20291 | `00` | Trailer: type 0 |
| 20292 | `33 32 d3 fd` | Trailer: CRC có mask `0xfdd33233` |

</div>

Bên đọc không kiểm separator có nằm đúng giữa hai block không. Nó chỉ giải entry và handle như mọi block (mục 4.3, mục 3), và kiểm CRC của cả block khi `paranoid_checks` bật (mục 5.2). Ca lỗi dưới đây chép database sang `db_bad`, rồi lệnh `--patch` của bộ parse sửa byte cuối của separator rút gọn: `user000393` thành `user000392`. Độ dài giữ nguyên, CRC không sửa. Separator mới nhỏ hơn key cuối `user000392_profile` của block 2, vì nó là prefix của key đó.

<details>
<summary>Output</summary>

```bash
cp -r db db_bad && python3 -I parse_index.py db_bad/000005.ldb --patch
# -> file 20344 bytes, index block offset 20127 size 164, 5 entries
# -> patch entry 2 file offset 20204: 33 -> 32
python3 -I parse_index.py db_bad/000005.ldb | sed -n '/^entry 2/,/check/p'
# -> entry 2 @65 shared=0 non_shared=18 value_len=4
# ->   separator 'user000392' @ 72057594037927935 : 1  [75 73 65 72 30 30 30 33 39 32 01 ff ff ff ff ff ff ff]
# ->   handle offset=8492 size=4243  data block keys=19
# ->   last key  'user000392_profile' @ 57 : 1
# ->   next first 'user000399_profile' @ 58 : 1
# ->   check last <= separator < next_first: FAIL
for k in user000385_profile user000392_profile user000399_profile; do ./index_dump get db $k 0; ./index_dump get db_bad $k 0; done
# -> paranoid_checks=0 Get(user000385_profile): OK value_size=200
# -> paranoid_checks=0 Get(user000385_profile): OK value_size=200
# -> paranoid_checks=0 Get(user000392_profile): OK value_size=200
# -> paranoid_checks=0 Get(user000392_profile): NotFound:  value_size=0
# -> paranoid_checks=0 Get(user000399_profile): OK value_size=200
# -> paranoid_checks=0 Get(user000399_profile): OK value_size=200
./index_dump get db_bad user000392_profile 1
# -> paranoid_checks=1 Get(user000392_profile): Corruption: block checksum mismatch value_size=0
```

</details>

Đọc output:

- **`patch entry 2 file offset 20204: 33 -> 32`:** 20127 (index block) + 65 (entry 2) + 3 (header) + 10 (user key) - 1.
- **`check ... FAIL`:** bộ kiểm độc lập thấy key cuối `user000392_profile` lớn hơn separator `user000392`.
- **`Get` với `paranoid_checks=0`:** `user000385_profile` và `user000399_profile` vẫn `OK`. Riêng `user000392_profile` thành `NotFound`, dù key vẫn nằm nguyên trong data block 2. `Seek` trên index bỏ qua entry 2, vì separator của nó giờ nhỏ hơn key cần tìm, và dừng ở entry 3. Block 3 bắt đầu bằng `user000399_profile`, user key khác, nên `Get` trả `NotFound` ([`db/version_set.cc` dòng 399](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L399)).
- **`paranoid_checks=1`:** `Table::Open` đọc index block có kiểm CRC và trả `Corruption: block checksum mismatch` ([`table/table.cc` dòng 55-61](https://github.com/google/leveldb/blob/1.23/table/table.cc#L55-L61)). Lỗi xảy ra lúc mở table, nên mọi key của file đều lỗi theo.

Script dưới đây tính lại CRC có mask của index block từ byte trong file, không dùng code LevelDB, và so với 4 byte lưu trong trailer. Tham số là file và handle (offset, size) của index block.

<details>
<summary>Code</summary>

```python
# crc_index.py: masked CRC32C of the index block + type byte vs the trailer.
# Run: python3 -I crc_index.py db/000005.ldb 20127 164
import struct
import sys

POLY = 0x82f63b78

def crc32c(data):
    crc = 0xffffffff
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (POLY if crc & 1 else 0)
    return crc ^ 0xffffffff

def mask(crc):
    return (((crc >> 15) | (crc << 17)) + 0xa282ead8) & 0xffffffff

path, off, size = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
data = open(path, 'rb').read()
block, trailer = data[off:off + size], data[off + size:off + size + 5]
stored = struct.unpack('<I', trailer[1:])[0]
calc = mask(crc32c(block + trailer[:1]))
print('%s type=%d stored=%08x computed=%08x %s'
      % (path, trailer[0], stored, calc, 'match' if stored == calc else 'MISMATCH'))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I crc_index.py db/000005.ldb 20127 164 && python3 -I crc_index.py db_bad/000005.ldb 20127 164
# -> db/000005.ldb type=0 stored=fdd33233 computed=fdd33233 match
# -> db_bad/000005.ldb type=0 stored=fdd33233 computed=6a793448 MISMATCH
```

</details>

CRC tính lại của file gốc là `fdd33233`, khớp 4 byte `33 32 d3 fd` của trailer. File đã sửa cho `6a793448`, khác giá trị lưu, nên `paranoid_checks` bắt được lỗi.

Các phép tính ở trên:

```bash
python3 - <<'PY'
def v(bs):
    return sum((b & 0x7f) << (7 * i) for i, b in enumerate(bs))
print([v(bytes.fromhex(h)) for h in
       ["91 21", "96 21", "ac 42", "93 21", "c4 63", "dc 84 01", "b1 18"]])
print(0x13, 0x26, 0x39, 0x4c, "|", 0x1a, 0x12, 0x09, 18 + 8, 10 + 8, 1 + 8,
      "|", 0x20, 0x41, 0x5a, 0x7b)
d = [4241, 4241, 4243, 4243, 3121]
offs = [sum(d[:i]) + 5 * i for i in range(5)]
ix = offs[-1] + d[-1] + 5 + 8 + 5
print(offs, ix, ix + 164 + 5 + 48, 164 + 5)
e = [3 + 26 + 3, 3 + 26 + 4, 3 + 18 + 4, 3 + 26 + 4, 3 + 9 + 5]
print(e, sum(e), sum(e) + 4 * 5 + 4)
print(164 + (26 - 18) + (26 - 9), 189 - (26 - 9), round(1 - 164 / 189, 3))
print(20127 + 65 + 3 + 10 - 1, [20127 + x for x in (32, 65, 90, 123, 140, 160, 164)], hex(20127))
PY
# -> [4241, 4246, 8492, 4243, 12740, 16988, 3121]
# -> 19 38 57 76 | 26 18 9 26 18 9 | 32 65 90 123
# -> [0, 4246, 8492, 12740, 16988] 20127 20344 169
# -> [32, 33, 25, 33, 17] 140 164
# -> 189 172 0.132
# -> 20204 [20159, 20192, 20217, 20250, 20267, 20287, 20291] 0x4e9f
```

Dòng 1 giải varint các handle trong bảng hex. Dòng 2 là seq của bốn separator không rút, `non_shared` (user key cộng 8 byte tag) và mảng restart. Dòng 3 là offset các data block, offset index block, cỡ file và số byte `xxd` in. Dòng 4 là cỡ năm entry, tổng của chúng và cỡ index block. Dòng 5 là cỡ index block khi dùng key đầy đủ, cỡ của lần `step = 1` và phần tiết kiệm. Dòng 6 là offset byte bị sửa và offset từng phần trong bảng hex.

Chương trình cuối dùng thẳng `TableBuilder`, với một comparator và một `WritableFile` in ra mỗi lời gọi, để thấy lúc nào entry index được tính. Key là `user%06d_profile` với số `i * 11`, chỉ là user key, không có tag. Tham số `unsorted` thêm một key sai thứ tự; mục 9 xét ca đó bằng lab riêng.

<details>
<summary>Code</summary>

```cpp
// Drives TableBuilder directly with a logging comparator and a logging
// WritableFile, to show when each index entry is computed. Keys are
// user%06d_profile (i*step), value 200 bytes, no compression, no filter.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include pending_trace.cpp
//     leveldb-1.23/build/libleveldb.a -o pending_trace
//   ./pending_trace <count> <step> [unsorted]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "leveldb/comparator.h"
#include "leveldb/env.h"
#include "leveldb/options.h"
#include "leveldb/table_builder.h"
#include "table/block.h"
#include "table/format.h"

using namespace leveldb;

static std::string esc(const Slice& s) {
  std::string out;
  char buf[8];
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = s[i];
    if (c >= 0x20 && c < 0x7f) {
      out += static_cast<char>(c);
    } else {
      std::snprintf(buf, sizeof(buf), "\\x%02x", c);
      out += buf;
    }
  }
  return out;
}

class log_cmp : public Comparator {
 public:
  const char* Name() const override { return "lab.LogBytewise"; }
  int Compare(const Slice& a, const Slice& b) const override {
    return BytewiseComparator()->Compare(a, b);
  }
  void FindShortestSeparator(std::string* start,
                             const Slice& limit) const override {
    std::string in = *start;
    BytewiseComparator()->FindShortestSeparator(start, limit);
    std::printf("  FindShortestSeparator(%s, %s) -> %s\n", esc(in).c_str(),
                esc(limit).c_str(), esc(*start).c_str());
  }
  void FindShortSuccessor(std::string* key) const override {
    std::string in = *key;
    BytewiseComparator()->FindShortSuccessor(key);
    std::printf("  FindShortSuccessor(%s) -> %s\n", esc(in).c_str(),
                esc(*key).c_str());
  }
};

class log_file : public WritableFile {
 public:
  std::string data;
  Status Append(const Slice& s) override {
    std::printf("  Append(%zu) at offset %zu\n", s.size(), data.size());
    data.append(s.data(), s.size());
    return Status::OK();
  }
  Status Close() override { return Status::OK(); }
  Status Flush() override {
    std::printf("  Flush\n");
    return Status::OK();
  }
  Status Sync() override { return Status::OK(); }
};

static void print_index(const std::string& file) {
  Slice footer_input(file.data() + file.size() - Footer::kEncodedLength,
                     Footer::kEncodedLength);
  Footer footer;
  Status s = footer.DecodeFrom(&footer_input);
  if (!s.ok()) {
    std::printf("footer: %s\n", s.ToString().c_str());
    return;
  }
  const BlockHandle& ih = footer.index_handle();
  std::printf("index block: offset %llu size %llu\n",
              (unsigned long long)ih.offset(), (unsigned long long)ih.size());
  BlockContents contents;
  contents.data = Slice(file.data() + ih.offset(), ih.size());
  contents.cachable = false;
  contents.heap_allocated = false;
  Block block(contents);
  Iterator* it = block.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    std::printf("  %-20s -> offset %llu size %llu\n", esc(it->key()).c_str(),
                (unsigned long long)h.offset(), (unsigned long long)h.size());
  }
  delete it;
}

int main(int argc, char** argv) {
  if (argc < 3) {
    std::printf("usage: pending_trace <count> <step> [unsorted]\n");
    return 2;
  }
  int count = std::atoi(argv[1]);
  int step = std::atoi(argv[2]);
  bool unsorted = argc > 3 && std::strcmp(argv[3], "unsorted") == 0;
  log_cmp cmp;
  log_file file;
  Options opt;
  opt.comparator = &cmp;
  opt.compression = kNoCompression;
  TableBuilder builder(opt, &file);
  std::string value(200, 'v');
  char key[32];
  for (int i = 0; i < count; i++) {
    int n = i * step;
    if (unsorted && i == count - 1) n = 0;
    std::snprintf(key, sizeof(key), "user%06d_profile", n);
    std::printf("Add #%d %s\n", i, key);
    builder.Add(key, value);
  }
  std::printf("Finish\n");
  Status s = builder.Finish();
  std::printf("Finish: %s, file size %llu\n", s.ToString().c_str(),
              (unsigned long long)builder.FileSize());
  print_index(file.data);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include pending_trace.cpp leveldb-1.23/build/libleveldb.a -o pending_trace
./pending_trace 65 11
# -> Add #0 user000000_profile
# -> Add #1 user000011_profile
# -> Add #2 user000022_profile
# -> Add #3 user000033_profile
# -> Add #4 user000044_profile
# -> Add #5 user000055_profile
# -> Add #6 user000066_profile
# -> Add #7 user000077_profile
# -> Add #8 user000088_profile
# -> Add #9 user000099_profile
# -> Add #10 user000110_profile
# -> Add #11 user000121_profile
# -> Add #12 user000132_profile
# -> Add #13 user000143_profile
# -> Add #14 user000154_profile
# -> Add #15 user000165_profile
# -> Add #16 user000176_profile
# -> Add #17 user000187_profile
# -> Add #18 user000198_profile
# -> Add #19 user000209_profile
# ->   Append(4310) at offset 0
# ->   Append(5) at offset 4310
# ->   Flush
# -> Add #20 user000220_profile
# ->   FindShortestSeparator(user000209_profile, user000220_profile) -> user00021
# -> Add #21 user000231_profile
# -> Add #22 user000242_profile
# -> Add #23 user000253_profile
# -> Add #24 user000264_profile
# -> Add #25 user000275_profile
# -> Add #26 user000286_profile
# -> Add #27 user000297_profile
# -> Add #28 user000308_profile
# -> Add #29 user000319_profile
# -> Add #30 user000330_profile
# -> Add #31 user000341_profile
# -> Add #32 user000352_profile
# -> Add #33 user000363_profile
# -> Add #34 user000374_profile
# -> Add #35 user000385_profile
# -> Add #36 user000396_profile
# -> Add #37 user000407_profile
# -> Add #38 user000418_profile
# ->   Append(4096) at offset 4315
# ->   Append(5) at offset 8411
# ->   Flush
# -> Add #39 user000429_profile
# ->   FindShortestSeparator(user000418_profile, user000429_profile) -> user000418_profile
# -> Add #40 user000440_profile
# -> Add #41 user000451_profile
# -> Add #42 user000462_profile
# -> Add #43 user000473_profile
# -> Add #44 user000484_profile
# -> Add #45 user000495_profile
# -> Add #46 user000506_profile
# -> Add #47 user000517_profile
# -> Add #48 user000528_profile
# -> Add #49 user000539_profile
# -> Add #50 user000550_profile
# -> Add #51 user000561_profile
# -> Add #52 user000572_profile
# -> Add #53 user000583_profile
# -> Add #54 user000594_profile
# -> Add #55 user000605_profile
# -> Add #56 user000616_profile
# -> Add #57 user000627_profile
# -> Add #58 user000638_profile
# ->   Append(4309) at offset 8416
# ->   Append(5) at offset 12725
# ->   Flush
# -> Add #59 user000649_profile
# ->   FindShortestSeparator(user000638_profile, user000649_profile) -> user000638_profile
# -> Add #60 user000660_profile
# -> Add #61 user000671_profile
# -> Add #62 user000682_profile
# -> Add #63 user000693_profile
# -> Add #64 user000704_profile
# -> Finish
# ->   Append(1301) at offset 12730
# ->   Append(5) at offset 14031
# ->   Flush
# ->   Append(8) at offset 14036
# ->   Append(5) at offset 14044
# ->   FindShortSuccessor(user000704_profile) -> v
# ->   Append(93) at offset 14049
# ->   Append(5) at offset 14142
# ->   Append(48) at offset 14147
# -> Finish: OK, file size 14195
# -> index block: offset 14049 size 93
# ->   user00021            -> offset 0 size 4310
# ->   user000418_profile   -> offset 4315 size 4096
# ->   user000638_profile   -> offset 8416 size 4309
# ->   v                    -> offset 12730 size 1301
```

</details>

Đọc output:

- **`Append(4310) at offset 0`, `Append(5)`, `Flush` nằm sau `Add #19`:** key thứ 20 làm ước lượng cỡ block chạm 4096 byte, nên `Add` gọi `Flush` (mục 4.4). `Flush` ghi nội dung block và trailer bằng hai `Append`, giữ handle trong `pending_handle`, rồi gọi `file->Flush()` ([`table/table_builder.cc` dòng 125-139](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L125-L139)). Lúc này chưa có entry index nào.
- **`FindShortestSeparator(user000209_profile, user000220_profile) -> user00021`** nằm ngay sau `Add #20`: separator chỉ được tính khi `Add` nhận key đầu của block sau. `user000209` và `user000220` khác ở byte `0x30` và `0x32`, nên rút còn 9 byte.
- **Block 1 và block 2:** separator tính trong `Add #39` và `Add #59`. Cả hai không rút được, vì `user000418` và `user000429`, `user000638` và `user000649` chỉ hơn nhau 1 ở byte khác đầu tiên.
- **`Finish`:** ghi data block cuối, rồi metaindex rỗng 8 byte, rồi tính `FindShortSuccessor(user000704_profile) -> v`, rồi ghi index block 93 byte và footer 48 byte.
- **Index block đọc lại:** 4 entry, key và handle khớp từng dòng chương trình in khi ghi. Offset và size trong handle là offset và độ dài của các `Append` nội dung data block.
- **Block 1 dài đúng 4096 byte:** cỡ nội dung một block bằng ước lượng lúc cắt (mục 4.4), và ở block này ước lượng chạm đúng 4096 sau `Add #38`, key thứ 19 của block.

Các phép tính ở trên:

```bash
python3 - <<'PY'
d = [4310, 4096, 4309, 1301]
o = 0
for s in d:
    print(o, o + s, o + s + 5)
    o += s + 5
ix = o + 8 + 5
print(o, o + 8, ix, ix + 93, ix + 98, ix + 98 + 48)
e = [3 + 9 + 3, 3 + 18 + 4, 3 + 18 + 4, 3 + 1 + 4]
print(e, sum(e) + 4 * 4 + 4)
PY
# -> 0 4310 4315
# -> 4315 8411 8416
# -> 8416 12725 12730
# -> 12730 14031 14036
# -> 14036 14044 14049 14142 14147 14195
# -> [15, 25, 25, 8] 93
```

Bốn dòng đầu là offset bắt đầu, offset trailer và offset block kế của bốn data block. Dòng 5 là offset metaindex, trailer của nó, index block, trailer của index, footer và cỡ file. Dòng 6 là cỡ bốn entry index (3 byte header, key, handle) và cỡ index block.

## 7. Filter block

> **Filter block cho `Get` biết một key chắc chắn không có trong một data block, mà không phải đọc block đó.** Table chỉ có filter block khi `Options::filter_policy` được đặt, và mặc định nó là `nullptr`. Filter được phép trả "có thể có" cho key vắng (dương tính giả), nhưng phải trả "có thể có" cho mọi key đã thêm.

Hợp đồng của `FilterPolicy::KeyMayMatch` nói rõ hai chiều đó: "This method must return true if the key was in the list of keys passed to CreateFilter(). This method may return true or false if the key was not on the list" ([`include/leveldb/filter_policy.h` dòng 46-51](https://github.com/google/leveldb/blob/1.23/include/leveldb/filter_policy.h#L46-L51)). `Table::InternalGet` hỏi filter sau khi seek index block và trước khi đọc data block. Filter trả "không có" thì `Get` bỏ qua table này mà không đọc gì thêm ([`table/table.cc` dòng 222-226](https://github.com/google/leveldb/blob/1.23/table/table.cc#L222-L226)). `filter_policy` mặc định là `nullptr` ([`include/leveldb/options.h` dòng 139-142](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L139-L142)), và [lsm.md mục 6.1](../../lsm/lsm.md#61-get) đo số lần đọc của `Get` khi có và không có filter.

### 7.1. Bố cục filter block

> **Filter block gồm các filter nối liền nhau, mảng offset của chúng, offset của mảng, và byte `base_lg` = 11.** Filter thứ `i` phủ các data block có offset trong khoảng `[i × 2048, (i + 1) × 2048)`. `FilterBlockReader` chọn filter bằng `block_offset >> base_lg`, không tìm kiếm gì.

`doc/table_format.md` mô tả bố cục này ([dòng 63-90](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L63-L90)): filter `i` chứa output của `FilterPolicy::CreateFilter()` trên mọi key của các block có offset trong `[ i*base ... (i+1)*base-1 ]`, "Currently, "base" is 2KB". Code đặt `kFilterBaseLg = 11` ([`table/filter_block.cc` dòng 14-16](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L14-L16)). Bảng dưới là các trường và bước kiểm của `FilterBlockReader` ([dòng 77-104](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L77-L104)). Ở đây $n$ là cỡ filter block.

<div align="center">

| Trường | Độ dài (byte) | Nội dung | Bên đọc kiểm | Khi sai |
|:---|---:|:---|:---|:---|
| Filter 0 tới N-1 | tuỳ filter | Output của `CreateFilter`, có thể rỗng | Không kiểm | |
| Offset filter `i` | 4 mỗi filter | Vị trí đầu filter `i` trong block, fixed32 | `start <= limit`, và `limit` không vượt offset của mảng | Trả `true`, trừ khi `start == limit`: khi đó trả `false` |
| Offset của mảng | 4 | Vị trí đầu mảng offset, fixed32 | $n \ge 5$ và giá trị $\le n - 5$ | Bỏ cả filter block, mọi key coi là có thể có |
| `base_lg` | 1 | `0x0b` = 11 | Không kiểm | Key được hỏi ở filter sai |

</div>

Ca `start == limit` mà `limit` vượt offset của mảng vẫn bị coi là filter rỗng (ca `db_eq` bên dưới). Filter cuối không có phần tử sau nó trong mảng. `FilterBlockReader` đọc 4 byte ngay sau phần tử cuối làm `limit`, và đó chính là trường offset của mảng ([dòng 93-94](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L93-L94)). Chỉ số filter lớn hơn hay bằng số filter thì `FilterBlockReader` trả `true`, với comment "Errors are treated as potential matches" ([dòng 103](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L103)).

`FilterBlockBuilder` dựng block theo các lời gọi của `TableBuilder`:

- **`StartBlock(offset)`** được gọi với offset 0 trong constructor, và sau mỗi `Flush` với offset của data block kế tiếp ([`table/table_builder.cc` dòng 67-69](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L67-L69), [dòng 136-138](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L136-L138)). Nó gọi `GenerateFilter` cho tới khi số filter bằng `offset / 2048` ([`table/filter_block.cc` dòng 21-27](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L21-L27)).
- **`AddKey(key)`** được gọi với mọi key mà `TableBuilder::Add` nhận ([`table/table_builder.cc` dòng 111-113](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L111-L113)).
- **`GenerateFilter`** ghi offset hiện tại vào mảng. Nếu đã có key từ lần trước, nó gọi `CreateFilter` trên các key đó. Nếu chưa có key nào, filter là rỗng và chỉ tốn 4 byte trong mảng ([`table/filter_block.cc` dòng 51-75](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L51-L75)).
- **`Finish`** sinh filter cho key còn lại, rồi ghi mảng offset, offset của mảng và byte `base_lg` ([dòng 35-49](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L35-L49)). `TableBuilder` ghi block này bằng `WriteRawBlock` với `kNoCompression` (mục 5.1).

Chương trình dưới đây ghi 100 key `key000` tới `key099`, value 100 byte, vào database mới với Bloom filter 10 bit mỗi key và không nén, rồi flush thành một table. Sau đó nó tự đọc footer, index và metaindex, in bảng filter, và hỏi `FilterBlockReader` trực tiếp. Filter được dựng trên user key (mục 7.3), nên chương trình hỏi bằng user key và policy Bloom gốc. Dòng cuối là ca lỗi: trường offset của mảng được sửa thành 155, lớn hơn $n - 5$.

<details>
<summary>Code</summary>

```cpp
// filter_layout.cpp: build a table with a Bloom filter (10 bits/key), then
// print the data blocks, the filter block layout (filters, offset array,
// array offset, base_lg) and which data block each filter covers.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     filter_layout.cpp leveldb-1.23/build/libleveldb.a -o filter_layout
//   ./filter_layout
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/filter_policy.h"
#include "table/block.h"
#include "table/filter_block.h"
#include "table/format.h"
#include "util/coding.h"

using namespace leveldb;

static std::string read_file(const std::string& name) {
  std::ifstream in(name, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static Slice block_at(const std::string& file, const BlockHandle& h) {
  return Slice(file.data() + h.offset(), h.size());
}

int main() {
  const FilterPolicy* bloom = NewBloomFilterPolicy(10);
  Options options;
  options.create_if_missing = true;
  options.compression = kNoCompression;
  options.filter_policy = bloom;
  DestroyDB("db", options);
  DB* db;
  Status s = DB::Open(options, "db", &db);
  if (!s.ok()) { printf("open: %s\n", s.ToString().c_str()); return 1; }
  for (int i = 0; i < 100; i++) {
    char key[16];
    snprintf(key, sizeof(key), "key%03d", i);
    db->Put(WriteOptions(), key, std::string(100, 'a' + i % 26));
  }
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  delete db;

  std::vector<std::string> children;
  Env::Default()->GetChildren("db", &children);
  std::string name;
  for (const auto& c : children)
    if (c.size() > 4 && c.substr(c.size() - 4) == ".ldb") name = "db/" + c;
  std::string file = read_file(name);
  printf("table %s size %zu\n", name.c_str(), file.size());

  Footer footer;
  Slice fin(file.data() + file.size() - Footer::kEncodedLength,
            Footer::kEncodedLength);
  footer.DecodeFrom(&fin);

  // Data blocks from the index block.
  BlockContents ic{block_at(file, footer.index_handle()), false, false};
  Block index(ic);
  Iterator* it = index.NewIterator(BytewiseComparator());
  std::vector<BlockHandle> data;
  std::vector<int> nkeys;
  printf("data blocks:\n");
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    BlockContents dc{block_at(file, h), false, false};
    Block b(dc);
    Iterator* bi = b.NewIterator(BytewiseComparator());
    int n = 0;
    std::string first, last;
    for (bi->SeekToFirst(); bi->Valid(); bi->Next()) {
      Slice uk(bi->key().data(), bi->key().size() - 8);
      if (n == 0) first = uk.ToString();
      last = uk.ToString();
      n++;
    }
    delete bi;
    printf("  block %zu offset %llu size %llu end %llu offset>>11 %llu keys %d"
           " %s..%s\n", data.size(), (unsigned long long)h.offset(),
           (unsigned long long)h.size(),
           (unsigned long long)(h.offset() + h.size() + 5),
           (unsigned long long)(h.offset() >> 11), n, first.c_str(),
           last.c_str());
    data.push_back(h);
    nkeys.push_back(n);
  }
  delete it;

  // Filter handle from the metaindex block.
  BlockContents mc{block_at(file, footer.metaindex_handle()), false, false};
  Block meta(mc);
  it = meta.NewIterator(BytewiseComparator());
  BlockHandle fh;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    fh.DecodeFrom(&v);
    printf("metaindex: '%s' -> filter offset %llu size %llu\n",
           it->key().ToString().c_str(), (unsigned long long)fh.offset(),
           (unsigned long long)fh.size());
  }
  delete it;

  // Filter block layout.
  Slice fb = block_at(file, fh);
  size_t n = fb.size();
  uint32_t array_offset = DecodeFixed32(fb.data() + n - 5);
  int base_lg = fb[n - 1];
  size_t num = (n - 5 - array_offset) / 4;
  printf("filter block: size %zu array_offset %u num_filters %zu base_lg %d\n",
         n, array_offset, num, base_lg);
  std::map<uint64_t, int> block_of;
  for (size_t b = 0; b < data.size(); b++)
    block_of[data[b].offset() >> base_lg] = (int)b;
  printf("  i  start limit size  covers block offsets     data block  keys  k\n");
  for (size_t i = 0; i < num; i++) {
    uint32_t start = DecodeFixed32(fb.data() + array_offset + 4 * i);
    uint32_t limit = (i + 1 < num)
                         ? DecodeFixed32(fb.data() + array_offset + 4 * i + 4)
                         : array_offset;
    char db_col[32] = "-";
    char keys_col[16] = "-";
    char k_col[8] = "-";
    auto f = block_of.find(i);
    if (f != block_of.end()) {
      snprintf(db_col, sizeof(db_col), "%d", f->second);
      snprintf(keys_col, sizeof(keys_col), "%d", nkeys[f->second]);
    }
    if (limit > start) snprintf(k_col, sizeof(k_col), "%d", fb[limit - 1]);
    printf("  %zu  %5u %5u %4u  [%5zu, %5zu)  %10s  %4s  %s\n", i, start, limit,
           limit - start, i << base_lg, (i + 1) << base_lg, db_col, keys_col,
           k_col);
  }

  // Query the filter block through FilterBlockReader (user keys, so use the
  // Bloom policy directly).
  FilterBlockReader reader(bloom, fb);
  struct query { uint64_t off; const char* key; };
  std::vector<query> qs;
  qs.push_back({data[0].offset(), "key000"});
  qs.push_back({data[0].offset(), "key050"});
  qs.push_back({data[1].offset(), "key050"});
  qs.push_back({2048, "key000"});
  qs.push_back({2048, "key050"});
  qs.push_back({data[2].offset(), "key099"});
  qs.push_back({100000, "key000"});
  for (const auto& q : qs)
    printf("KeyMayMatch(block_offset %llu -> filter %llu, %s) = %d\n",
           (unsigned long long)q.off, (unsigned long long)(q.off >> base_lg),
           q.key, reader.KeyMayMatch(q.off, q.key));

  // No false negatives: every key matches the filter of its own block.
  int miss = 0;
  for (int i = 0; i < 100; i++) {
    char key[16];
    snprintf(key, sizeof(key), "key%03d", i);
    int b = 0;
    int acc = 0;
    while (i >= acc + nkeys[b]) acc += nkeys[b++];
    if (!reader.KeyMayMatch(data[b].offset(), key)) miss++;
  }
  printf("present keys not matched by their block filter: %d of 100\n", miss);

  // Error case: array offset points past the block -> reader has no filters,
  // every lookup is treated as a potential match.
  std::string bad = fb.ToString();
  EncodeFixed32(&bad[n - 5], (uint32_t)n);
  FilterBlockReader bad_reader(bloom, bad);
  printf("corrupt array_offset=%zu: KeyMayMatch(0, key050) = %d,"
         " KeyMayMatch(2048, key050) = %d\n", n,
         bad_reader.KeyMayMatch(0, "key050"),
         bad_reader.KeyMayMatch(2048, "key050"));
  delete bloom;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  filter_layout.cpp leveldb-1.23/build/libleveldb.a -o filter_layout
./filter_layout
# -> table db/000005.ldb size 11647
# -> data blocks:
# ->   block 0 offset 0 size 4178 end 4183 offset>>11 0 keys 37 key000..key036
# ->   block 1 offset 4183 size 4179 end 8367 offset>>11 2 keys 37 key037..key073
# ->   block 2 offset 8367 size 2935 end 11307 offset>>11 4 keys 26 key074..key099
# -> metaindex: 'filter.leveldb.BuiltinBloomFilter2' -> filter offset 11307 size 155
# -> filter block: size 155 array_offset 130 num_filters 5 base_lg 11
# ->   i  start limit size  covers block offsets     data block  keys  k
# ->   0      0    48   48  [    0,  2048)           0    37  6
# ->   1     48    48    0  [ 2048,  4096)           -     -  -
# ->   2     48    96   48  [ 4096,  6144)           1    37  6
# ->   3     96    96    0  [ 6144,  8192)           -     -  -
# ->   4     96   130   34  [ 8192, 10240)           2    26  6
# -> KeyMayMatch(block_offset 0 -> filter 0, key000) = 1
# -> KeyMayMatch(block_offset 0 -> filter 0, key050) = 0
# -> KeyMayMatch(block_offset 4183 -> filter 2, key050) = 1
# -> KeyMayMatch(block_offset 2048 -> filter 1, key000) = 0
# -> KeyMayMatch(block_offset 2048 -> filter 1, key050) = 0
# -> KeyMayMatch(block_offset 8367 -> filter 4, key099) = 1
# -> KeyMayMatch(block_offset 100000 -> filter 48, key000) = 1
# -> present keys not matched by their block filter: 0 of 100
# -> corrupt array_offset=155: KeyMayMatch(0, key050) = 1, KeyMayMatch(2048, key050) = 1
xxd -g1 -d -s 11307 -l 160 db/000005.ldb
# -> 00011307: 33 22 15 ad 0c 12 b7 7d 46 5e 38 6e a9 10 13 11  3".....}F^8n....
# -> 00011323: d9 42 1c 42 8d 1c 30 61 6a b4 2e 0d e1 7c 59 04  .B.B..0aj....|Y.
# -> 00011339: cc a2 20 ce 61 9a 2d a0 a4 fe 08 b7 bc ca 98 06  .. .a.-.........
# -> 00011355: db 91 11 90 83 62 cb 7e 24 eb 90 13 21 51 aa 86  .....b.~$...!Q..
# -> 00011371: 66 0a bf 18 72 09 47 d9 22 32 96 5a 94 48 19 d9  f...r.G."2.Z.H..
# -> 00011387: 28 a1 c3 f8 40 a8 4b 31 3e 29 a6 a0 26 76 17 06  (...@.K1>)..&v..
# -> 00011403: bc c0 f6 85 8b 4c 63 04 69 fa c3 97 54 e8 13 4a  .....Lc.i...T..J
# -> 00011419: 49 31 72 d6 24 4d 51 a1 c0 54 4a 49 e1 16 e5 b5  I1r.$MQ..TJI....
# -> 00011435: 94 06 00 00 00 00 30 00 00 00 30 00 00 00 60 00  ......0...0...`.
# -> 00011451: 00 00 60 00 00 00 82 00 00 00 0b 00 6f 7d c1 d8  ..`.........o}..
```

</details>

Đọc output:

- **Ba data block 37, 37 và 26 key.** Cột `end` là offset + size + 5 byte trailer, cũng là offset của vùng kế tiếp. Cột `offset>>11` là chỉ số filter mà `FilterBlockReader` dùng cho block đó: 0, 2 và 4.
- **`metaindex: 'filter.leveldb.BuiltinBloomFilter2' -> filter offset 11307 size 155`:** filter block nằm ngay sau data block cuối. Entry metaindex này là chủ đề của mục 8.
- **`array_offset 130 num_filters 5 base_lg 11`:** số filter suy từ cỡ block, $(155 - 5 - 130) / 4 = 5$ ([`table/filter_block.cc` dòng 80-87](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L80-L87)).
- **Bảng filter:** filter 0, 2 và 4 dài 48, 48 và 34 byte. 37 key × 10 bit = 370 bit, làm tròn lên 47 byte, cộng 1 byte k là 48. Filter 1 và 3 rỗng, `start == limit`. Cột `k` là byte cuối của mỗi filter, 6 (mục 7.2).
- **`KeyMayMatch(... 0, key050) = 0`:** `key050` nằm ở block 1, nên filter 0 trả "chắc chắn không có". `(4183, key050) = 1` vì 4183 >> 11 = 2, filter 2 chứa key của block 1.
- **`(2048, ...) = 0`:** filter 1 rỗng. `FilterBlockReader` đưa filter 0 byte cho Bloom, và Bloom trả `false` khi filter ngắn hơn 2 byte ([`util/bloom.cc` dòng 57-58](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L57-L58)). Không data block nào bắt đầu trong `[2048, 4096)`, nên `Get` không bao giờ hỏi filter 1. Chỉ lời gọi trực tiếp mới chạm tới nó.
- **`(100000, key000) = 1`:** chỉ số 48 vượt số filter là 5, nên `FilterBlockReader` trả `true`.
- **`present keys not matched by their block filter: 0 of 100`:** không có âm tính giả.
- **`corrupt array_offset=155`:** 155 lớn hơn $n - 5 = 150$, nên `FilterBlockReader` bỏ filter ngay trong constructor, và mọi truy vấn trả 1, kể cả hai truy vấn trước đó trả 0. Filter mất tác dụng lọc, nhưng `Get` vẫn đúng.

Bảng dưới là trình tự lời gọi sinh ra 5 filter, đọc từ source và khớp với output. Block 0 và block 1 dài 4178 và 4179 byte, hơn 4096, nên offset đầu của block sau tăng 2 chỉ số filter. Chỉ số thứ nhất nhận key của block vừa ghi, chỉ số thứ hai không có block nào bắt đầu trong đó nên rỗng.

<div align="center">

| Lúc gọi | Lời gọi | `offset / 2048` | Filter sinh ra |
|:---|:---|---:|:---|
| Constructor của `TableBuilder` | `StartBlock(0)` | 0 | Không có |
| `Flush` block 0 | `StartBlock(4183)` | 2 | Filter 0 với 37 key, filter 1 rỗng |
| `Flush` block 1 | `StartBlock(8367)` | 4 | Filter 2 với 37 key, filter 3 rỗng |
| `Finish` gọi `Flush` block 2 | `StartBlock(11307)` | 5 | Filter 4 với 26 key |
| `FilterBlockBuilder::Finish` | | | Không còn key; ghi 5 offset, 130 và `0x0b` |

</div>

Bảng dưới chú thích 160 byte `xxd` in ra: 155 byte filter block và 5 byte trailer.

<div align="center">

| Offset trong file | Offset trong block | Độ dài (byte) | Byte | Ý nghĩa |
|---:|---:|---:|:---|:---|
| 11307 | 0 | 47 | `33 22 15 ... ca 98` | Mảng bit của filter 0, 376 bit |
| 11354 | 47 | 1 | `06` | k của filter 0 |
| 11355 | 48 | 47 | `db 91 11 ... 76 17` | Mảng bit của filter 2 |
| 11402 | 95 | 1 | `06` | k của filter 2 |
| 11403 | 96 | 33 | `bc c0 f6 ... b5 94` | Mảng bit của filter 4, 264 bit |
| 11436 | 129 | 1 | `06` | k của filter 4 |
| 11437 | 130 | 20 | `00 00 00 00` `30 00 00 00` `30 00 00 00` `60 00 00 00` `60 00 00 00` | Offset filter 0 tới 4: 0, 48, 48, 96, 96 |
| 11457 | 150 | 4 | `82 00 00 00` | Offset của mảng: 130 |
| 11461 | 154 | 1 | `0b` | `base_lg` = 11 |
| 11462 | | 1 | `00` | Trailer: type 0 |
| 11463 | | 4 | `6f 7d c1 d8` | Trailer: CRC có mask |

</div>

Các phép tính ở trên:

```bash
python3 -c "print(4178 + 5, 4183 + 4179 + 5, 8367 + 2935 + 5)"
# -> 4183 8367 11307
python3 -c "print(4183 >> 11, 8367 >> 11, 11307 >> 11)"
# -> 2 4 5
python3 -c "print([(n, n * 10, (n * 10 + 7) // 8, (n * 10 + 7) // 8 + 1) for n in (37, 26)])"
# -> [(37, 370, 47, 48), (26, 260, 33, 34)]
python3 -c "print(48 + 0 + 48 + 0 + 34, 130 + 5 * 4 + 4 + 1)"
# -> 130 155
python3 -c "print(11307 + 47, 11307 + 95, 11307 + 129, 11307 + 130, 11307 + 150, 11307 + 154, 11307 + 155)"
# -> 11354 11402 11436 11437 11457 11461 11462
python3 -c "print(0x30, 0x60, 0x82, 0x0b, (155 - 5 - 130) // 4)"
# -> 48 96 130 11 5
```

Ca `corrupt array_offset` ở trên gọi thẳng `FilterBlockReader`. Ba ca dưới đây sửa file của database rồi `Get` thật. Mỗi ca chép database của chương trình trên sang một thư mục riêng và sửa byte trong filter block. `db_lg` đổi `base_lg` từ `0x0b` thành `0x0c`. `db_off` đổi offset của filter 2 từ 48 thành 255, lớn hơn `limit` 96. `db_eq` đổi cả offset của filter 2 và filter 3 thành 255, nên `start == limit` nhưng nằm ngoài vùng filter. Chương trình `Get` 100 key, chỉ dùng API công khai của LevelDB.

<details>
<summary>Code</summary>

```cpp
// filter_corrupt.cpp: Get key000..key099 from a database with a 10 bits/key
// Bloom filter, and print which keys are not found.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     filter_corrupt.cpp leveldb-1.23/build/libleveldb.a -o filter_corrupt
//   ./filter_corrupt <dir> <paranoid_checks 0|1>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/filter_policy.h"

using namespace leveldb;

int main(int argc, char** argv) {
  if (argc != 3) {
    std::printf("usage: filter_corrupt <dir> <paranoid_checks 0|1>\n");
    return 2;
  }
  const FilterPolicy* bloom = NewBloomFilterPolicy(10);
  Options options;
  options.filter_policy = bloom;
  options.paranoid_checks = std::atoi(argv[2]) != 0;
  DB* db;
  Status s = DB::Open(options, argv[1], &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::map<std::string, int> count;
  std::vector<int> missing;
  for (int i = 0; i < 100; i++) {
    char key[16];
    std::snprintf(key, sizeof(key), "key%03d", i);
    std::string value;
    Status g = db->Get(ReadOptions(), key, &value);
    count[g.ToString()]++;
    if (g.IsNotFound()) missing.push_back(i);
  }
  std::printf("%s paranoid_checks=%s:", argv[1], argv[2]);
  for (const auto& e : count) std::printf(" '%s' x%d", e.first.c_str(), e.second);
  std::printf("\n  not found:");
  size_t i = 0;
  while (i < missing.size()) {
    size_t j = i;
    while (j + 1 < missing.size() && missing[j + 1] == missing[j] + 1) j++;
    if (j == i) {
      std::printf(" key%03d", missing[i]);
    } else {
      std::printf(" key%03d..key%03d", missing[i], missing[j]);
    }
    i = j + 1;
  }
  std::printf("\n");
  delete db;
  delete bloom;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  filter_corrupt.cpp leveldb-1.23/build/libleveldb.a -o filter_corrupt
rm -rf db_lg db_off db_eq && cp -r db db_lg && cp -r db db_off && cp -r db db_eq
printf '\x0c' | dd of=db_lg/000005.ldb bs=1 seek=11461 conv=notrunc status=none
printf '\xff' | dd of=db_off/000005.ldb bs=1 seek=11445 conv=notrunc status=none
printf '\xff' | dd of=db_eq/000005.ldb bs=1 seek=11445 conv=notrunc status=none
printf '\xff' | dd of=db_eq/000005.ldb bs=1 seek=11449 conv=notrunc status=none
for d in db db_lg db_off db_eq; do echo $d; xxd -g1 -d -s 11437 -l 25 $d/000005.ldb; done
# -> db
# -> 00011437: 00 00 00 00 30 00 00 00 30 00 00 00 60 00 00 00  ....0...0...`...
# -> 00011453: 60 00 00 00 82 00 00 00 0b                       `........
# -> db_lg
# -> 00011437: 00 00 00 00 30 00 00 00 30 00 00 00 60 00 00 00  ....0...0...`...
# -> 00011453: 60 00 00 00 82 00 00 00 0c                       `........
# -> db_off
# -> 00011437: 00 00 00 00 30 00 00 00 ff 00 00 00 60 00 00 00  ....0.......`...
# -> 00011453: 60 00 00 00 82 00 00 00 0b                       `........
# -> db_eq
# -> 00011437: 00 00 00 00 30 00 00 00 ff 00 00 00 ff 00 00 00  ....0...........
# -> 00011453: 60 00 00 00 82 00 00 00 0b                       `........
./filter_corrupt db 0
# -> db paranoid_checks=0: 'OK' x100
# ->   not found:
./filter_corrupt db_lg 0
# -> db_lg paranoid_checks=0: 'NotFound: ' x63 'OK' x37
# ->   not found: key037..key099
./filter_corrupt db_lg 1
# -> db_lg paranoid_checks=1: 'OK' x100
# ->   not found:
./filter_corrupt db_off 0
# -> db_off paranoid_checks=0: 'OK' x100
# ->   not found:
./filter_corrupt db_eq 0
# -> db_eq paranoid_checks=0: 'NotFound: ' x37 'OK' x63
# ->   not found: key037..key073
```

</details>

Đọc output:

- **Database gốc:** đủ 100 key.
- **`db_lg`, `paranoid_checks=0`:** 63 key `key037` tới `key099` thành `NotFound`, không có lỗi nào. Với `base_lg` = 12, ba data block ở offset 0, 4183 và 8367 được hỏi ở filter 0, 1 và 2 thay vì 0, 2 và 4. Block 0 vẫn đúng filter. Key của block 1 được hỏi ở filter 1, filter rỗng nên trả "không có". Key của block 2 được hỏi ở filter 2, tức filter của block 1. Trong lần chạy này không key nào của block 2 lọt qua filter 2 như một dương tính giả.
- **`db_lg`, `paranoid_checks=1`:** đủ 100 key. `Table::ReadFilter` kiểm CRC của filter block, thấy sai, và bỏ filter mà không báo lỗi ([`table/table.cc` dòng 120-127](https://github.com/google/leveldb/blob/1.23/table/table.cc#L120-L127)). Mọi `Get` khi đó đọc data block như table không có filter.
- **`db_off`:** đủ 100 key. Filter 2 có `start` = 255 lớn hơn `limit` = 96, `FilterBlockReader` coi đó là lỗi và trả `true`, nên key của block 1 vẫn được tìm trong data block.
- **`db_eq`:** 37 key của block 1, `key037` tới `key073`, thành `NotFound`. `start` = `limit` = 255 vượt offset của mảng 130, nên điều kiện `start <= limit && limit <= static_cast<size_t>(offset_ - data_)` ở [dòng 95](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L95) có giá trị false. Ở đây `offset_ - data_` là offset của mảng. Nhánh `start == limit` ở dòng 98-100 coi filter là rỗng và trả `false`.

> **Filter block hỏng mà vẫn được dùng có thể làm key có thật thành `NotFound` mà không báo lỗi, khi `paranoid_checks` tắt.** Comment "Errors are treated as potential matches" không phủ hai ca trên. `base_lg` không được kiểm, và filter "rỗng" nằm ngoài vùng hợp lệ vẫn bị coi là rỗng.

Các phép tính ở trên:

```bash
python3 -c "print([o >> 11 for o in (0, 4183, 8367)], [o >> 12 for o in (0, 4183, 8367)], 0x0b, 0x0c, 11307 + 154, 99 - 37 + 1)"
# -> [0, 2, 4] [0, 1, 2] 11 12 11461 63
python3 -c "print(11307 + 138, 11307 + 142, 0xff, 0x30, 0x60, 0x82, 73 - 37 + 1)"
# -> 11445 11449 255 48 96 130 37
```

### 7.2. Bloom filter của LevelDB

> **Policy có sẵn của LevelDB là Bloom filter: mỗi key bật $k$ bit, tính từ một hash 32 bit bằng double hashing.** Với 10 bit mỗi key, $k = 6$ và tỉ lệ dương tính giả là 0.88%. Tỉ lệ đo được này bằng 1.048 lần công thức cho $k$ vị trí độc lập. Phần chênh đi theo vòng double hashing: thay bằng $k$ hash độc lập thì tỉ lệ về đúng công thức. Byte cuối của mỗi filter lưu $k$, nên bên đọc không cần biết `bits_per_key` lúc dựng.

Lý thuyết Bloom filter nói chung sẽ viết ở `ds/bloom-filter/`. Mục này chỉ cần một công thức. Filter có $m$ bit, chứa $n$ key, mỗi key đặt $k$ bit. Coi $k$ vị trí là độc lập và ngẫu nhiên đều, xác suất một key vắng được báo "có thể có" xấp xỉ:

$$
p \approx \left(1 - e^{-kn/m}\right)^{k}
$$

Công thức lấy từ Kirsch và Mitzenmacher (bản tạp chí, mục 2, tr. 189). $p$ nhỏ nhất khi $k = \ln 2 \cdot m/n$. Bloom đề xuất cấu trúc này năm 1970 (mục Nguồn tham khảo).

`util/bloom.cc` cài policy này ([dòng 13-90](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L13-L90)):

- **Số vị trí:** $k$ = `bits_per_key × 0.69`, làm tròn xuống, kẹp trong 1 tới 30 ([dòng 19-24](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L19-L24)). 0.69 xấp xỉ $\ln 2$.
- **Cỡ mảng bit:** $m$ = `n × bits_per_key`, tối thiểu 64 bit, làm tròn lên bội của 8. Sau mảng bit là 1 byte lưu $k$ ([dòng 30-41](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L30-L41)).
- **Hash:** `Hash(key, seed 0xbc9f1d34)` ([dòng 13-15](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L13-L15)), một hàm 32 bit kiểu murmur hash, đọc từng 4 byte little-endian ([`util/hash.cc` dòng 22-53](https://github.com/google/leveldb/blob/1.23/util/hash.cc#L22-L53)).
- **Vị trí bit:** `delta` là `h` xoay phải 17 bit. Mỗi vòng đặt bit `h % m`, rồi cộng `h += delta` trên 32 bit. Bit `p` là bit `p % 8` của byte `p / 8`, bit thấp trước.
- **Tra cứu:** filter ngắn hơn 2 byte thì trả `false`. Byte $k$ lớn hơn 30 thì trả `true`, vì giá trị đó dành cho encoding khác. Ngược lại tính lại $k$ vị trí, gặp bit 0 thì trả `false` ([dòng 56-80](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L56-L80)).

Vòng đặt bit trong `CreateFilter`:

```cpp
// util/bloom.cc, BloomFilterPolicy::CreateFilter
for (int i = 0; i < n; i++) {
  // Use double-hashing to generate a sequence of hash values.
  // See analysis in [Kirsch,Mitzenmacher 2006].
  uint32_t h = BloomHash(keys[i]);
  const uint32_t delta = (h >> 17) | (h << 15);  // Rotate right 17 bits
  for (size_t j = 0; j < k_; j++) {
    const uint32_t bitpos = h % bits;
    array[bitpos / 8] |= (1 << (bitpos % 8));
    h += delta;
  }
}
```

Script dưới đây cài lại `Hash` và `CreateFilter` bằng Python, không dùng code LevelDB. Nó đọc table của mục 7.1, gom key của các data block theo filter như `StartBlock`, dựng lại từng filter rồi so từng byte với file. Lần dựng thứ hai dùng internal key, giữ nguyên 8 byte tag. Cuối cùng script in $k$ vị trí bit của `key042`.

<details>
<summary>Code</summary>

```python
# bloom_check.py: rebuild every Bloom filter of a LevelDB 1.23 table from the
# keys of its data blocks, without LevelDB code, and compare byte by byte.
# Run: python3 -I bloom_check.py db/000005.ldb
import sys

M32 = 0xffffffff

def varint(buf, pos):
    result, shift = 0, 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def handle(buf, pos):
    off, pos = varint(buf, pos)
    size, pos = varint(buf, pos)
    return off, size, pos

def entries(block):
    # Block = entries, restart array (fixed32 each), num_restarts (fixed32).
    num_restarts = int.from_bytes(block[-4:], 'little')
    end = len(block) - 4 - 4 * num_restarts
    pos, key = 0, b''
    while pos < end:
        shared, pos = varint(block, pos)
        non_shared, pos = varint(block, pos)
        vlen, pos = varint(block, pos)
        key = key[:shared] + block[pos:pos + non_shared]
        pos += non_shared
        yield key, block[pos:pos + vlen]
        pos += vlen

def leveldb_hash(data, seed):
    # util/hash.cc: Hash(data, n, seed)
    m, r = 0xc6a4a793, 24
    h = (seed ^ (len(data) * m)) & M32
    i = 0
    while i + 4 <= len(data):
        w = int.from_bytes(data[i:i + 4], 'little')
        h = ((h + w) * m) & M32
        h ^= h >> 16
        i += 4
    rest = len(data) - i
    if rest == 3:
        h = (h + (data[i + 2] << 16)) & M32
    if rest >= 2:
        h = (h + (data[i + 1] << 8)) & M32
    if rest >= 1:
        h = ((h + data[i]) * m) & M32
        h ^= h >> r
    return h

def probes(key, bits, k):
    # util/bloom.cc: double hashing, delta = h rotated right by 17 bits
    h = leveldb_hash(key, 0xbc9f1d34)
    delta = ((h >> 17) | (h << 15)) & M32
    out = []
    for _ in range(k):
        out.append(h % bits)
        h = (h + delta) & M32
    return out

def create_filter(keys, bits_per_key):
    k = max(1, min(30, int(bits_per_key * 0.69)))
    bits = max(64, len(keys) * bits_per_key)
    nbytes = (bits + 7) // 8
    bits = nbytes * 8
    arr = bytearray(nbytes)
    for key in keys:
        for pos in probes(key, bits, k):
            arr[pos // 8] |= 1 << (pos % 8)
    return bytes(arr) + bytes([k])

data = open(sys.argv[1], 'rb').read()
footer = data[-48:]
assert footer[40:] == bytes.fromhex('57fb808b247547db')
meta_off, meta_size, p = handle(footer, 0)
index_off, index_size, p = handle(footer, p)

blocks = []  # (offset, [internal keys])
for sep, value in entries(data[index_off:index_off + index_size]):
    off, size, _ = handle(value, 0)
    keys = [k for k, _ in entries(data[off:off + size])]
    blocks.append((off, keys))

name = None
for key, value in entries(data[meta_off:meta_off + meta_size]):
    name = key.decode()
    f_off, f_size, _ = handle(value, 0)
print('metaindex key', name, 'filter at', f_off, 'size', f_size)
fblock = data[f_off:f_off + f_size]
array_offset = int.from_bytes(fblock[-5:-1], 'little')
base_lg = fblock[-1]
num = (len(fblock) - 5 - array_offset) // 4
starts = [int.from_bytes(fblock[array_offset + 4 * i:array_offset + 4 * i + 4],
                         'little') for i in range(num + 1)]
filters = [fblock[starts[i]:starts[i + 1]] for i in range(num)]

for mode in ('user key', 'internal key'):
    same = total = 0
    print('rebuild from', mode)
    for i in range(num):
        keys = []
        for off, bkeys in blocks:
            if off >> base_lg == i:
                keys += bkeys
        if mode == 'user key':
            keys = [k[:-8] for k in keys]
        rebuilt = create_filter(keys, 10) if keys else b''
        diff = sum(a != b for a, b in zip(rebuilt, filters[i]))
        ok = rebuilt == filters[i]
        same += ok
        total += 1
        print('  filter %d: keys %2d, file %2d bytes, rebuilt %2d bytes,'
              ' bytes differing %2d, equal %s' % (i, len(keys), len(filters[i]),
                                                  len(rebuilt), diff, ok))
    print('  equal filters: %d of %d' % (same, total))

# The k probes of one key in its filter.
key = b'key042'
fi = [off >> base_lg for off, bkeys in blocks
      if any(k[:-8] == key for k in bkeys)][0]
f = filters[fi]
bits, k = (len(f) - 1) * 8, f[-1]
h = leveldb_hash(key, 0xbc9f1d34)
print('key %s -> filter %d, bits %d, k %d, h 0x%08x, delta 0x%08x' %
      (key.decode(), fi, bits, k, h, ((h >> 17) | (h << 15)) & M32))
for j, pos in enumerate(probes(key, bits, k)):
    byte = f[pos // 8]
    print('  probe %d: bitpos %3d -> byte %2d (file offset %d) bit %d,'
          ' byte 0x%02x, bit set %d' % (j, pos, pos // 8,
                                        f_off + starts[fi] + pos // 8,
                                        pos % 8, byte, (byte >> (pos % 8)) & 1))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I bloom_check.py db/000005.ldb
# -> metaindex key filter.leveldb.BuiltinBloomFilter2 filter at 11307 size 155
# -> rebuild from user key
# ->   filter 0: keys 37, file 48 bytes, rebuilt 48 bytes, bytes differing  0, equal True
# ->   filter 1: keys  0, file  0 bytes, rebuilt  0 bytes, bytes differing  0, equal True
# ->   filter 2: keys 37, file 48 bytes, rebuilt 48 bytes, bytes differing  0, equal True
# ->   filter 3: keys  0, file  0 bytes, rebuilt  0 bytes, bytes differing  0, equal True
# ->   filter 4: keys 26, file 34 bytes, rebuilt 34 bytes, bytes differing  0, equal True
# ->   equal filters: 5 of 5
# -> rebuild from internal key
# ->   filter 0: keys 37, file 48 bytes, rebuilt 48 bytes, bytes differing 47, equal False
# ->   filter 1: keys  0, file  0 bytes, rebuilt  0 bytes, bytes differing  0, equal True
# ->   filter 2: keys 37, file 48 bytes, rebuilt 48 bytes, bytes differing 47, equal False
# ->   filter 3: keys  0, file  0 bytes, rebuilt  0 bytes, bytes differing  0, equal True
# ->   filter 4: keys 26, file 34 bytes, rebuilt 34 bytes, bytes differing 33, equal False
# ->   equal filters: 2 of 5
# -> key key042 -> filter 2, bits 376, k 6, h 0xe7db2039, delta 0x901cf3ed
# ->   probe 0: bitpos  57 -> byte  7 (file offset 11362) bit 1, byte 0x7e, bit set 1
# ->   probe 1: bitpos 366 -> byte 45 (file offset 11400) bit 6, byte 0x76, bit set 1
# ->   probe 2: bitpos 299 -> byte 37 (file offset 11392) bit 3, byte 0xa8, bit set 1
# ->   probe 3: bitpos 368 -> byte 46 (file offset 11401) bit 0, byte 0x17, bit set 1
# ->   probe 4: bitpos 301 -> byte 37 (file offset 11392) bit 5, byte 0xa8, bit set 1
# ->   probe 5: bitpos 370 -> byte 46 (file offset 11401) bit 2, byte 0x17, bit set 1
```

</details>

Đọc output:

- **`rebuild from user key`:** 5 trên 5 filter bằng file từng byte, kể cả hai filter rỗng.
- **`rebuild from internal key`:** filter 0, 2 và 4 khác 47, 47 và 33 byte, tức mọi byte của mảng bit. Chỉ byte $k$ giống. Mục 7.3 giải thích vì sao filter dựng trên user key.
- **`key key042 -> filter 2, bits 376, k 6`:** `key042` nằm ở block 1, block này bắt đầu ở 4183, và 4183 >> 11 = 2. Filter 2 có 47 byte mảng bit, tức 376 bit. `delta 0x901cf3ed` là `h` xoay phải 17 bit.
- **Sáu dòng `probe`:** vị trí thứ $j$ là $\big((h + j \cdot \text{delta}) \bmod 2^{32}\big) \bmod 376$. Phép cộng tràn ở $2^{32}$ trước khi lấy dư cho 376, nên dãy vị trí không cách đều. Ví dụ $57 + 69 = 126$, nhưng vị trí thứ hai là 366, vì `h + delta` tràn 32 bit.
- **Byte và bit:** probe 0 là bit 57, tức bit 1 của byte 7, ở offset 11307 + 48 + 7 = 11362 trong file. Byte đó là `0x7e`, khớp với dòng `00011355` của hex dump ở mục 7.1. Cả 6 bit đều là 1, nên `KeyMayMatch` trả `true`.

Các phép tính ở trên:

```bash
python3 -c "print(int(10 * 0.69), 37 * 10, (37 * 10 + 7) // 8 * 8, 48 - 1)"
# -> 6 370 376 47
python3 -c "h = 0xe7db2039; print(hex(((h >> 17) | (h << 15)) & 0xffffffff))"
# -> 0x901cf3ed
python3 -c "h = 0xe7db2039; d = 0x901cf3ed; print([((h + j * d) % 2**32) % 376 for j in range(6)])"
# -> [57, 366, 299, 368, 301, 370]
python3 -c "h = 0xe7db2039; d = 0x901cf3ed; print(h % 376, d % 376, (h % 376 + d % 376) % 376, (h + d) % 2**32 % 376, 2**32 % 376)"
# -> 57 69 126 366 136
python3 -c "print([(p, p // 8, p % 8, 11307 + 48 + p // 8) for p in (57, 366, 299, 368, 301, 370)])"
# -> [(57, 7, 1, 11362), (366, 45, 6, 11400), (299, 37, 3, 11392), (368, 46, 0, 11401), (301, 37, 5, 11392), (370, 46, 2, 11401)]
python3 -c "print(bin(0x7e), bin(0x76), bin(0xa8), bin(0x17))"
# -> 0b1111110 0b1110110 0b10101000 0b10111
```

Chương trình tiếp theo đo tỉ lệ dương tính giả theo ba cách. (a) Dựng filter bằng `NewBloomFilterPolicy(b)` từ 10000 key, rồi thử 1000000 key vắng, với b = 5, 10, 15 và 20. (b) Đếm số lần đọc data block của 10000 lần `Get` key vắng trên hai database, có và không có filter. Một `EnvWrapper` ghi offset và độ dài của mọi lần `Read` trên file table, và chương trình gán mỗi lần đọc cho vùng có handle khớp. (c) In cỡ filter khi $n$ nhỏ, và thử `KeyMayMatch` trên filter suy biến.

<details>
<summary>Code</summary>

```cpp
// fp_rate.cpp: Bloom false positive rate of LevelDB 1.23.
// (a) NewBloomFilterPolicy(b) used directly: 10000 keys, 1000000 absent keys.
// (b) In a database: Get 10000 absent keys after reopening, count data block
//     reads through an EnvWrapper (default mmap reads), with and without filter.
// (c) Filter size for tiny n, and KeyMayMatch on degenerate filters.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -fno-rtti -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include fp_rate.cpp leveldb-1.23/build/libleveldb.a
//     -o fp_rate
//   ./fp_rate
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "table/block.h"
#include "table/format.h"
#include "util/coding.h"

using namespace leveldb;

static std::string key_of(const char* fmt, int i) {
  char buf[32];
  snprintf(buf, sizeof(buf), fmt, i);
  return buf;
}

static double theory(double k, double n, double m) {
  return std::pow(1.0 - std::exp(-k * n / m), k);
}

// Records every Read on .ldb files.
using read_log = std::vector<std::pair<uint64_t, size_t>>;

class counting_file : public RandomAccessFile {
 public:
  counting_file(RandomAccessFile* f, read_log* log) : f_(f), log_(log) {}
  ~counting_file() override { delete f_; }
  Status Read(uint64_t offset, size_t n, Slice* result,
              char* scratch) const override {
    log_->push_back({offset, n});
    return f_->Read(offset, n, result, scratch);
  }

 private:
  RandomAccessFile* f_;
  read_log* log_;
};

class counting_env : public EnvWrapper {
 public:
  counting_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f,
                             RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && f.size() > 4 && f.substr(f.size() - 4) == ".ldb")
      *r = new counting_file(*r, &log);
    return s;
  }
  read_log log;
};

// Layout of the only table of a database, parsed from the file bytes.
struct layout {
  uint64_t size = 0;
  BlockHandle meta, index, filter;
  std::vector<BlockHandle> data;
  std::vector<int> nkeys;
  std::string file;
};

static layout parse_table(const std::string& dir) {
  layout t;
  std::vector<std::string> children;
  Env::Default()->GetChildren(dir, &children);
  for (const auto& c : children)
    if (c.size() > 4 && c.substr(c.size() - 4) == ".ldb") {
      std::ifstream in(dir + "/" + c, std::ios::binary);
      std::stringstream ss;
      ss << in.rdbuf();
      t.file = ss.str();
    }
  t.size = t.file.size();
  Footer footer;
  Slice fin(t.file.data() + t.size - 48, 48);
  footer.DecodeFrom(&fin);
  t.meta = footer.metaindex_handle();
  t.index = footer.index_handle();
  auto contents = [&](const BlockHandle& h) {
    return BlockContents{Slice(t.file.data() + h.offset(), h.size()), false,
                         false};
  };
  Block index(contents(t.index));
  Iterator* it = index.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    Block b(contents(h));
    Iterator* bi = b.NewIterator(BytewiseComparator());
    int n = 0;
    for (bi->SeekToFirst(); bi->Valid(); bi->Next()) n++;
    delete bi;
    t.data.push_back(h);
    t.nkeys.push_back(n);
  }
  delete it;
  Block meta(contents(t.meta));
  it = meta.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    t.filter.DecodeFrom(&v);
  }
  delete it;
  return t;
}

static std::string region(const layout& t, uint64_t off, size_t n) {
  if (off == t.size - 48 && n == 48) return "footer";
  if (off == t.index.offset() && n == t.index.size() + 5) return "index";
  if (off == t.meta.offset() && n == t.meta.size() + 5) return "metaindex";
  if (t.filter.size() > 0 && off == t.filter.offset() &&
      n == t.filter.size() + 5)
    return "filter";
  for (const auto& h : t.data)
    if (off == h.offset() && n == h.size() + 5) return "data";
  return "other";
}

static void db_case(bool with_filter) {
  const char* dir = with_filter ? "db_f" : "db_nf";
  const FilterPolicy* bloom = NewBloomFilterPolicy(10);
  Options options;
  options.create_if_missing = true;
  options.compression = kNoCompression;
  options.filter_policy = with_filter ? bloom : nullptr;
  DestroyDB(dir, options);
  DB* db;
  DB::Open(options, dir, &db);
  for (int i = 1; i <= 10000; i++)
    db->Put(WriteOptions(), key_of("k%06d", 2 * i), std::string(100, 'v'));
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  delete db;

  layout t = parse_table(dir);
  counting_env env;
  options.env = &env;
  DB::Open(options, dir, &db);
  int level = -1;
  for (int l = 0; l < 7; l++) {
    std::string v;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(l), &v);
    if (v == "1") level = l;
  }
  int not_found = 0;
  std::string value;
  for (int i = 0; i < 10000; i++)
    if (db->Get(ReadOptions(), key_of("k%06d", 2 * i + 1), &value)
            .IsNotFound())
      not_found++;
  std::map<std::string, int> count;
  for (const auto& r : env.log) count[region(t, r.first, r.second)]++;
  printf("(b) %s: table at level %d, keys k000002..k020000, %llu bytes,"
         " %zu data blocks, Get NotFound %d of 10000\n",
         with_filter ? "filter 10 bits/key" : "no filter", level,
         (unsigned long long)t.size, t.data.size(), not_found);
  printf("    reads: footer %d index %d metaindex %d filter %d data %d other %d"
         " total %zu\n", count["footer"], count["index"], count["metaindex"],
         count["filter"], count["data"], count["other"], env.log.size());

  if (with_filter) {
    // Expected data block reads: k000001 is below the smallest key of the file
    // and never reaches the table. Every other absent key goes to one data
    // block (index seek with the lookup key at the last sequence 10000), and
    // passes that block's filter with probability (1 - e^{-kn/m})^k.
    InternalKeyComparator icmp(BytewiseComparator());
    BlockContents ic{Slice(t.file.data() + t.index.offset(), t.index.size()),
                     false, false};
    Block index(ic);
    Iterator* it = index.NewIterator(&icmp);
    const char* fb = t.file.data() + t.filter.offset();
    size_t fn = t.filter.size();
    uint32_t array_offset = DecodeFixed32(fb + fn - 5);
    double expected = 0;
    for (int i = 1; i < 10000; i++) {
      LookupKey lk(key_of("k%06d", 2 * i + 1), 10000);
      it->Seek(lk.internal_key());
      Slice v = it->value();
      BlockHandle h;
      h.DecodeFrom(&v);
      size_t b = 0;
      while (t.data[b].offset() != h.offset()) b++;
      uint64_t fi = h.offset() >> 11;
      uint32_t start = DecodeFixed32(fb + array_offset + 4 * fi);
      uint32_t limit = DecodeFixed32(fb + array_offset + 4 * fi + 4);
      double m = (limit - start - 1) * 8.0;
      expected += theory(6, t.nkeys[b], m);
    }
    delete it;
    printf("    expected data reads from (1-e^{-kn/m})^k per block: %.1f\n",
           expected);
  }
  delete db;
  delete bloom;
}

int main() {
  // (a) The policy used directly on user keys.
  std::vector<std::string> keys;
  for (int i = 0; i < 10000; i++) keys.push_back(key_of("key%08d", i));
  std::vector<Slice> slices(keys.begin(), keys.end());
  for (int b : {5, 10, 15, 20}) {
    const FilterPolicy* p = NewBloomFilterPolicy(b);
    std::string filter;
    p->CreateFilter(slices.data(), (int)slices.size(), &filter);
    int k = filter.back();
    double m = (filter.size() - 1) * 8.0;
    int fn = 0;
    for (const auto& s : slices) fn += !p->KeyMayMatch(s, filter);
    int fp = 0;
    const int trials = 1000000;
    for (int i = 10000; i < 10000 + trials; i++)
      fp += p->KeyMayMatch(key_of("key%08d", i), filter);
    printf("(a) bits_per_key %2d: k %2d, filter %6zu bytes, m %6.0f bits,"
           " false negatives %d, false positives %5d of %d = %.4f%%,"
           " theory %.4f%%\n", b, k, filter.size(), m, fn, fp, trials,
           100.0 * fp / trials, 100.0 * theory(k, 10000, m));
    delete p;
  }

  db_case(true);
  db_case(false);

  // (c) Minimum filter length and degenerate filters.
  const FilterPolicy* p = NewBloomFilterPolicy(10);
  for (int n : {1, 6, 7}) {
    std::string filter;
    p->CreateFilter(slices.data(), n, &filter);
    printf("(c) n %d: n*10 = %d bits -> filter %zu bytes (%zu bits + k byte %d)\n",
           n, n * 10, filter.size(), (filter.size() - 1) * 8, filter.back());
  }
  std::string one_byte("\x06", 1);
  std::string zeros(8, '\0');
  zeros.push_back(6);
  std::string k31(8, '\0');
  k31.push_back(31);
  printf("(c) KeyMayMatch(key00000000): 1-byte filter %d, 8 zero bytes k=6 %d,"
         " 8 zero bytes k=31 %d\n", p->KeyMayMatch(slices[0], one_byte),
         p->KeyMayMatch(slices[0], zeros), p->KeyMayMatch(slices[0], k31));
  delete p;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  fp_rate.cpp leveldb-1.23/build/libleveldb.a -o fp_rate
./fp_rate
# -> (a) bits_per_key  5: k  3, filter   6251 bytes, m  50000 bits, false negatives 0, false positives 91645 of 1000000 = 9.1645%, theory 9.1849%
# -> (a) bits_per_key 10: k  6, filter  12501 bytes, m 100000 bits, false negatives 0, false positives  8842 of 1000000 = 0.8842%, theory 0.8436%
# -> (a) bits_per_key 15: k 10, filter  18751 bytes, m 150000 bits, false negatives 0, false positives   831 of 1000000 = 0.0831%, theory 0.0744%
# -> (a) bits_per_key 20: k 13, filter  25001 bytes, m 200000 bits, false negatives 0, false positives    68 of 1000000 = 0.0068%, theory 0.0068%
# -> (b) filter 10 bits/key: table at level 2, keys k000002..k020000, 1155206 bytes, 271 data blocks, Get NotFound 10000 of 10000
# ->     reads: footer 1 index 1 metaindex 1 filter 1 data 82 other 0 total 86
# ->     expected data reads from (1-e^{-kn/m})^k per block: 78.6
# -> (b) no filter: table at level 2, keys k000002..k020000, 1139968 bytes, 271 data blocks, Get NotFound 10000 of 10000
# ->     reads: footer 1 index 1 metaindex 0 filter 0 data 9999 other 0 total 10001
# -> (c) n 1: n*10 = 10 bits -> filter 9 bytes (64 bits + k byte 6)
# -> (c) n 6: n*10 = 60 bits -> filter 9 bytes (64 bits + k byte 6)
# -> (c) n 7: n*10 = 70 bits -> filter 10 bytes (72 bits + k byte 6)
# -> (c) KeyMayMatch(key00000000): 1-byte filter 0, 8 zero bytes k=6 0, 8 zero bytes k=31 1
```

</details>

Bảng dưới gom phần (a). Cột "Lệch" coi mỗi lần thử là một phép thử Bernoulli độc lập với xác suất bằng công thức.

<div align="center">

| `bits_per_key` | $k$ | Cỡ filter (byte) | Dương tính giả đo được | Theo công thức | Lệch (độ lệch chuẩn) |
|---:|---:|---:|---:|---:|---:|
| 5 | 3 | 6251 | 9.1645% | 9.1849% | -0.7 |
| 10 | 6 | 12501 | 0.8842% | 0.8436% | +4.4 |
| 15 | 10 | 18751 | 0.0831% | 0.0744% | +3.2 |
| 20 | 13 | 25001 | 0.0068% | 0.0068% | +0.0 |

</div>

Đọc output:

- **Không có âm tính giả** ở mọi cỡ. Với cùng tập key, mỗi lần chạy ra đúng cùng số dương tính giả, vì hash không có phần ngẫu nhiên.
- **b = 5 và b = 20 khớp công thức.** b = 10 đo được cao hơn công thức 4.8% (0.8842% so với 0.8436%), b = 15 cao hơn 11.7% (0.0831% so với 0.0744%). Cả hai lệch quá 3 độ lệch chuẩn.
- **(b) có filter:** 10000 lần `Get` đọc footer, index, metaindex và filter mỗi thứ 1 lần, lúc `Get` đầu tiên mở table (mục 10.1). Data block chỉ bị đọc 82 lần. Table đọc qua mmap và không nén, nên block không vào block cache (mục 10.3), và mỗi dương tính giả là một lần đọc: 82 key vắng lọt qua filter.
- **Vì sao 9999 chứ không phải 10000:** `k000001` nhỏ hơn key nhỏ nhất `k000002` của file, nên `Version::Get` bỏ qua file mà không mở table ([`db/version_set.cc` dòng 305-321](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L305-L321)).
- **`expected data reads ... 78.6`:** tổng xác suất theo công thức của từng block, với $n$ và $m$ thật của filter tương ứng. Đo được 82, lệch +0.4 độ lệch chuẩn. Một filter 37 key có $m$ = 376 bit, nhiều hơn 370 bit vì làm tròn lên bội của 8, nên xác suất mỗi block là 0.786%.
- **(b) không filter:** `Table::ReadMeta` trả về ngay khi không có `filter_policy` ([`table/table.cc` dòng 83-85](https://github.com/google/leveldb/blob/1.23/table/table.cc#L83-L85)), nên metaindex và filter không bị đọc. Mỗi key vắng đọc đúng một data block: 9999 lần.
- **(c) cỡ filter khi $n$ nhỏ:** $n$ = 1 và 6 cho 10 và 60 bit, dưới mức tối thiểu 64, nên mảng bit là 8 byte. $n$ = 7 cho 70 bit, làm tròn lên 72 bit, tức 9 byte.
- **(c) filter suy biến:** filter 1 byte trả 0. Filter 8 byte 0 với $k$ = 6 trả 0, vì vị trí đầu tiên gặp bit 0. Filter 8 byte 0 với $k$ = 31 trả 1, vì $k > 30$ được coi là khớp ([`util/bloom.cc` dòng 66-70](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L66-L70)).

Phần chênh ở b = 10 và 15 có thể đến từ hai chỗ code khác giả định của công thức. Hai key trùng `h` 32 bit thì trùng cả $k$ vị trí. Và $k$ vị trí của một key không độc lập, vì vòng double hashing sinh chúng từ cùng một `h`. Script dưới đây tách hai nguồn đó mà không dùng code LevelDB. Nó dùng đúng 10000 key có mặt và 1000000 key vắng của phần (a), cùng $m$ và $k$, rồi đếm dương tính giả theo ba cách sinh $k$ vị trí và đếm số lần trùng `h`:

- **(i):** `Hash` và vòng double hashing của LevelDB, cài lại bằng Python.
- **(ii):** $k$ hash độc lập, là $k$ word 32 bit của một digest `blake2b` 64 byte, chạy với 5 salt.
- **(iii):** số cặp key có mặt trùng `h`, và số key vắng trùng `h` với một key có mặt.
- **(iv):** vòng double hashing của LevelDB trên một `h` phân bố đều, là 4 byte cuối của cùng digest `blake2b`, chạy với 5 salt.

Script chạy khoảng 2 phút.

<details>
<summary>Code</summary>

```python
# fp_model.py: test why LevelDB's Bloom false positive rate is above
# (1 - e^(-kn/m))^k, without LevelDB code. Same keys and the same m and k as
# part (a) of fp_rate.cpp: 10000 present keys key00000000..key00009999 and
# 1000000 absent keys key00010000..key01009999, bits_per_key b = 5, 10, 15, 20.
#   (i)   LevelDB: Hash() seed 0xbc9f1d34 (util/hash.cc) and the double
#         hashing loop of util/bloom.cc.
#   (ii)  k positions from k independent hash values: k 32-bit words of one
#         blake2b digest, 5 salts.
#   (iii) collisions of the 32-bit LevelDB hash.
#   (iv)  the double hashing loop of util/bloom.cc on a uniform 32-bit h
#         (last 4 bytes of the same blake2b digest), 5 salts.
# Run: python3 -I fp_model.py
import hashlib
from collections import Counter
from math import exp

M32 = 0xffffffff
N, TRIALS, SALTS = 10000, 1000000, 5

def ldb_hash(data, seed=0xbc9f1d34):
    # util/hash.cc:22-53
    m = 0xc6a4a793
    n = len(data)
    h = (seed ^ (n * m)) & M32
    i = 0
    while i + 4 <= n:
        h = (h + int.from_bytes(data[i:i + 4], 'little')) & M32
        h = (h * m) & M32
        h ^= h >> 16
        i += 4
    rest = n - i
    if rest == 3:
        h = (h + (data[i + 2] << 16)) & M32
    if rest >= 2:
        h = (h + (data[i + 1] << 8)) & M32
    if rest >= 1:
        h = (h + data[i]) & M32
        h = (h * m) & M32
        h ^= h >> 24
    return h

def params(b):
    # util/bloom.cc:19-23 and 30-37
    bits = max(64, N * b)
    bits = (bits + 7) // 8 * 8
    k = min(30, max(1, int(b * 0.69)))
    return bits, k

def double_hashing(h, k, m):
    # util/bloom.cc:46-52: delta = h rotated right 17 bits, h += delta.
    delta = ((h >> 17) | (h << 15)) & M32
    out = []
    for _ in range(k):
        out.append(h % m)
        h = (h + delta) & M32
    return out

def independent(digest, k, m):
    return [int.from_bytes(digest[4 * j:4 * j + 4], 'little') % m
            for j in range(k)]

def digest(key, salt):
    return hashlib.blake2b(key, digest_size=64, salt=b'%d' % salt).digest()

def models(key):
    # Positions of one key under every model, for every b.
    h = ldb_hash(key)
    pos = {}
    for b in BITS:
        m, k = PARAMS[b]
        pos[('i', 0, b)] = double_hashing(h, k, m)
    for s in range(SALTS):
        d = digest(key, s)
        hu = int.from_bytes(d[60:64], 'little')
        for b in BITS:
            m, k = PARAMS[b]
            pos[('ii', s, b)] = independent(d, k, m)
            pos[('iv', s, b)] = double_hashing(hu, k, m)
    return pos

BITS = (5, 10, 15, 20)
PARAMS = {b: params(b) for b in BITS}
present = [b'key%08d' % i for i in range(N)]
absent = [b'key%08d' % i for i in range(N, N + TRIALS)]

filters = {}
for key in present:
    for name, ps in models(key).items():
        arr = filters.setdefault(name, bytearray(PARAMS[name[2]][0] // 8))
        for p in ps:
            arr[p >> 3] |= 1 << (p & 7)

fp = Counter()
for key in absent:
    for name, ps in models(key).items():
        arr = filters[name]
        if all(arr[p >> 3] >> (p & 7) & 1 for p in ps):
            fp[name] += 1

def bits_set(name):
    return sum(bin(c).count('1') for c in filters[name])

hp = Counter(ldb_hash(key) for key in present)
print('(iii) present keys %d, distinct h %d, pairs with equal h %d' %
      (N, len(hp), sum(c * (c - 1) // 2 for c in hp.values())))
print('(iii) absent keys whose h equals the h of a present key: %d' %
      sum(1 for key in absent if ldb_hash(key) in hp))
for b in BITS:
    m, k = PARAMS[b]
    p = (1 - exp(-k * N / m)) ** k
    print('b %2d: m %6d, k %2d, formula %.4f%% = %.1f of %d' %
          (b, m, k, 100 * p, p * TRIALS, TRIALS))
    print('  (i)  LevelDB Hash + double hashing: false positives %d,'
          ' bits set %d' % (fp[('i', 0, b)], bits_set(('i', 0, b))))
    for tag, label in (('ii', 'k independent hashes'),
                       ('iv', 'double hashing, blake2b h')):
        counts = [fp[(tag, s, b)] for s in range(SALTS)]
        bits = [bits_set((tag, s, b)) for s in range(SALTS)]
        print('  (%s) %s: false positives %s, mean %.1f; bits set mean %.1f' %
              (tag, label, ' '.join(map(str, counts)), sum(counts) / SALTS,
               sum(bits) / SALTS))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I fp_model.py
# -> (iii) present keys 10000, distinct h 10000, pairs with equal h 0
# -> (iii) absent keys whose h equals the h of a present key: 0
# -> b  5: m  50000, k  3, formula 9.1849% = 91848.8 of 1000000
# ->   (i)  LevelDB Hash + double hashing: false positives 91645, bits set 22478
# ->   (ii) k independent hashes: false positives 91331 92434 91210 91891 91831, mean 91739.4; bits set mean 22560.0
# ->   (iv) double hashing, blake2b h: false positives 92720 92665 92827 93949 92285, mean 92889.2; bits set mean 22568.4
# -> b 10: m 100000, k  6, formula 0.8436% = 8436.2 of 1000000
# ->   (i)  LevelDB Hash + double hashing: false positives 8842, bits set 44764
# ->   (ii) k independent hashes: false positives 8433 8745 8352 8442 8397, mean 8473.8; bits set mean 45162.6
# ->   (iv) double hashing, blake2b h: false positives 8954 9080 8890 9129 8800, mean 8970.6; bits set mean 44867.8
# -> b 15: m 150000, k 10, formula 0.0744% = 744.0 of 1000000
# ->   (i)  LevelDB Hash + double hashing: false positives 831, bits set 72431
# ->   (ii) k independent hashes: false positives 780 691 746 767 725, mean 741.8; bits set mean 72994.2
# ->   (iv) double hashing, blake2b h: false positives 849 891 812 827 812, mean 838.2; bits set mean 72495.2
# -> b 20: m 200000, k 13, formula 0.0068% = 67.9 of 1000000
# ->   (i)  LevelDB Hash + double hashing: false positives 68, bits set 95260
# ->   (ii) k independent hashes: false positives 63 72 71 77 80, mean 72.6; bits set mean 95703.6
# ->   (iv) double hashing, blake2b h: false positives 86 71 74 77 56, mean 72.8; bits set mean 95366.4
```

</details>

Đọc output:

- **(i) bằng đúng số của phần (a):** 91645, 8842, 831 và 68. Bản cài lại bằng Python khớp LevelDB.
- **(iii) không có lần trùng `h` nào:** 10000 key có mặt cho 10000 giá trị `h` khác nhau, và không key vắng nào trùng `h` với key có mặt. Nếu `h` phân bố đều, kỳ vọng là 0.0116 cặp và 2.33 key vắng. Trên tập key này, việc trùng `h` không sinh dương tính giả nào, nên không giải thích được khoảng 406 dương tính giả dư ở b = 10.
- **(ii) về đúng công thức:** trung bình 5 salt là 8473.8 ở b = 10 và 741.8 ở b = 15, tức 1.004 và 0.997 lần công thức. Độ lệch chuẩn giữa 5 salt là 155.7 và 35.3.
- **(iv) giữ phần chênh:** trung bình 8970.6 và 838.2, tức 1.063 và 1.127 lần công thức, cùng cỡ với 1.048 và 1.117 của LevelDB. Số của (i) nằm ở -1.0 và -0.2 độ lệch chuẩn của 5 salt (iv).
- **`bits set`:** ở b = 10, mảng bit của (i) có 44764 bit 1, ít hơn trung bình 45162.6 của (ii). Với mảng bit của (i), một key vắng có $k$ vị trí độc lập sẽ lọt với xác suất $(44764/100000)^6$, tức 8045.9 lần trên 1000000, thấp hơn 8842 đo được. Vậy phần chênh không do mảng có nhiều bit 1 hơn, mà do $k$ vị trí của key vắng rơi vào bit 1 thường hơn $k$ vị trí độc lập. Lab không đo cơ chế bên trong của tương quan này.
- **b = 5:** (ii) khớp công thức. (iv) cao hơn công thức 1.1%, lệch +3.7 độ lệch chuẩn của trung bình 5 salt, còn (i) khớp công thức. (i) chỉ có một lần dựng, nên lab không kết luận được LevelDB khác (iv) ở b = 5 hay đó chỉ là dao động.
- **b = 20:** trung bình (ii) là 72.6 so với 67.9 của công thức, lệch +1.3 độ lệch chuẩn của trung bình 5 salt, nằm trong dao động.

Kết quả: phần chênh còn khi giữ vòng double hashing của LevelDB trên một hash đều, và mất khi thay bằng $k$ hash độc lập. Nó không phụ thuộc hàm `Hash` của LevelDB hay việc trùng `h`. Đây là số đo trên một tập key và 5 salt, không phải chứng minh tổng quát. Comment ở `bloom.cc` dẫn bài của Kirsch và Mitzenmacher về double hashing ([`util/bloom.cc` dòng 44-45](https://github.com/google/leveldb/blob/1.23/util/bloom.cc#L44-L45)). Định lý trong bài giả định hai hàm hash độc lập và ngẫu nhiên hoàn toàn, còn `delta` của LevelDB lấy từ chính `h`, nên định lý không áp trực tiếp cho code này.

Script dưới đây đọc table của `db_f` mà không dùng code LevelDB: footer, index, mọi data block, metaindex và filter block. `db_f` là database có filter mà chương trình phần (b) tạo ra. Mục 8 chạy lại script này trên một database khác.

<details>
<summary>Code</summary>

```python
# filter_count.py: read the index, the data blocks, the metaindex and the
# filter block of the only table of a database, from the file bytes, without
# LevelDB code.
# Run: python3 -I filter_count.py db_f
import os
import sys
from collections import Counter

def varint(buf, pos):
    result, shift = 0, 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def entries(block):
    # Block = entries, restart array (fixed32 each), num_restarts (fixed32).
    num_restarts = int.from_bytes(block[-4:], 'little')
    end = len(block) - 4 - 4 * num_restarts
    pos, key = 0, b''
    while pos < end:
        shared, pos = varint(block, pos)
        non_shared, pos = varint(block, pos)
        value_length, pos = varint(block, pos)
        key = key[:shared] + block[pos:pos + non_shared]
        pos += non_shared
        yield key, block[pos:pos + value_length]
        pos += value_length

dbdir = sys.argv[1]
name = [f for f in os.listdir(dbdir) if f.endswith('.ldb')][0]
data = open(os.path.join(dbdir, name), 'rb').read()
footer = data[-48:]
meta_offset, pos = varint(footer, 0)
meta_size, pos = varint(footer, pos)
index_offset, pos = varint(footer, pos)
index_size, pos = varint(footer, pos)
blocks = []
for _, value in entries(data[index_offset:index_offset + index_size]):
    offset, p = varint(value, 0)
    size, p = varint(value, p)
    blocks.append((offset, len(list(entries(data[offset:offset + size])))))
counts = Counter(n for _, n in blocks)
meta = list(entries(data[meta_offset:meta_offset + meta_size]))
key, value = meta[0]
filter_offset, pos = varint(value, 0)
filter_size, pos = varint(value, pos)
fb = data[filter_offset:filter_offset + filter_size]
array_offset = int.from_bytes(fb[-5:-1], 'little')
num = (filter_size - 5 - array_offset) // 4
starts = [int.from_bytes(fb[array_offset + 4 * i:array_offset + 4 * i + 4],
                         'little') for i in range(num)] + [array_offset]
print('file %s size %d' % (name, len(data)))
print('data blocks %d, entries per block %s, total %d, last block offset %d'
      % (len(blocks), ' '.join('%d x%d' % (n, c) for n, c in
                               sorted(counts.items(), reverse=True)),
         sum(n for _, n in blocks), blocks[-1][0]))
print('metaindex offset %d size %d, entries %d, key %s' %
      (meta_offset, meta_size, len(meta), key.decode()))
print('filter block offset %d size %d, base_lg %d' %
      (filter_offset, filter_size, fb[-1]))
print('filters %d, non-empty %d, filter data %d bytes (array offset)' %
      (num, sum(starts[i + 1] > starts[i] for i in range(num)), array_offset))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I filter_count.py db_f
# -> file 000005.ldb size 1155206
# -> data blocks 271, entries per block 37 x270 10 x1, total 10000, last block offset 1131448
# -> metaindex offset 1147788 size 50, entries 1, key filter.leveldb.BuiltinBloomFilter2
# -> filter block offset 1132592 size 15191, base_lg 11
# -> filters 553, non-empty 271, filter data 12974 bytes (array offset)
```

</details>

Đọc output:

- **`data blocks 271, entries per block 37 x270 10 x1`:** 270 block đầy 37 entry và block cuối 10 entry, tổng 10000 key.
- **`last block offset 1131448`:** 1131448 >> 11 = 552. Offset ngay sau block cuối là 1132592, và 1132592 >> 11 = 553. `StartBlock(1132592)` sinh filter 552 cho block cuối, như table của mục 7.1.
- **`filters 553, non-empty 271`:** (15191 - 5 - 12974) / 4 = 553 filter, trong đó 271 filter khác rỗng, mỗi data block một filter, và 282 filter rỗng. Phần filter dài 12974 byte, bằng offset của mảng.
- **Cỡ file 1155206 và 1139968 byte**, có và không có filter: chênh 15238 byte, gồm filter block 15191 byte, trailer 5 byte, và 42 byte metaindex tăng thêm (mục 8). Metaindex có một entry dài 50 byte, metaindex rỗng dài 8 byte.

Các phép tính ở trên:

```bash
python3 -c "print([(b, int(b * 0.69), b * 10000, b * 10000 // 8 + 1) for b in (5, 10, 15, 20)])"
# -> [(5, 3, 50000, 6251), (10, 6, 100000, 12501), (15, 10, 150000, 18751), (20, 13, 200000, 25001)]
python3 - <<'PY'
from math import exp, sqrt
for k, m, fp in ((3, 50000, 91645), (6, 100000, 8842), (10, 150000, 831), (13, 200000, 68)):
    p = (1 - exp(-k * 10000 / m)) ** k
    mu = p * 1e6
    sd = sqrt(1e6 * p * (1 - p))
    print(k, m, '%.4f%%' % (100 * p), 'expected %.1f' % mu, 'sd %.1f' % sd,
          'measured %+.1f sd' % ((fp - mu) / sd), 'ratio %.3f' % (fp / mu))
PY
# -> 3 50000 9.1849% expected 91848.8 sd 288.8 measured -0.7 sd ratio 0.998
# -> 6 100000 0.8436% expected 8436.2 sd 91.5 measured +4.4 sd ratio 1.048
# -> 10 150000 0.0744% expected 744.0 sd 27.3 measured +3.2 sd ratio 1.117
# -> 13 200000 0.0068% expected 67.9 sd 8.2 measured +0.0 sd ratio 1.001
python3 -c "print('%.4f' % (10000 * 9999 / 2 / 2**32), '%.2f' % (10000 * 1000000 / 2**32))"
# -> 0.0116 2.33
python3 - <<'PY'
from math import exp
from statistics import mean, stdev
rows = ((5, 3, 50000, 91645, 22478, (91331, 92434, 91210, 91891, 91831),
         (92720, 92665, 92827, 93949, 92285)),
        (10, 6, 100000, 8842, 44764, (8433, 8745, 8352, 8442, 8397),
         (8954, 9080, 8890, 9129, 8800)),
        (15, 10, 150000, 831, 72431, (780, 691, 746, 767, 725),
         (849, 891, 812, 827, 812)),
        (20, 13, 200000, 68, 95260, (63, 72, 71, 77, 80),
         (86, 71, 74, 77, 56)))
for b, k, m, fp, bits, ii, iv in rows:
    f = (1 - exp(-k * 10000 / m)) ** k * 1e6
    print('b %2d' % b, 'ratio (i) %.3f (ii) %.3f (iv) %.3f' %
          (fp / f, mean(ii) / f, mean(iv) / f),
          'sd (ii) %.1f (iv) %.1f' % (stdev(ii), stdev(iv)),
          '(i) vs (iv) %+.1f sd' % ((fp - mean(iv)) / stdev(iv)),
          'bits expected %.1f' % (m * (1 - exp(-k * 10000 / m))),
          '(i) (bits/m)^k %.1f' % ((bits / m) ** k * 1e6))
PY
# -> b  5 ratio (i) 0.998 (ii) 0.999 (iv) 1.011 sd (ii) 490.1 (iv) 626.7 (i) vs (iv) -2.0 sd bits expected 22559.4 (i) (bits/m)^k 90858.0
# -> b 10 ratio (i) 1.048 (ii) 1.004 (iv) 1.063 sd (ii) 155.7 (iv) 135.0 (i) vs (iv) -1.0 sd bits expected 45118.8 (i) (bits/m)^k 8045.9
# -> b 15 ratio (i) 1.117 (ii) 0.997 (iv) 1.127 sd (ii) 35.3 (iv) 33.2 (i) vs (iv) -0.2 sd bits expected 72987.4 (i) (bits/m)^k 689.2
# -> b 20 ratio (i) 1.001 (ii) 1.069 (iv) 1.072 sd (ii) 6.5 (iv) 10.9 (i) vs (iv) -0.4 sd bits expected 95590.8 (i) (bits/m)^k 64.9
python3 -c "from math import sqrt; print('%+.1f' % ((72.6 - 67.9) / (8.2 / sqrt(5))), '%+.1f' % ((92889.2 - 91848.8) / (626.7 / sqrt(5))))"
# -> +1.3 +3.7
python3 -c "from math import exp, sqrt; p = (1 - exp(-6 * 37 / 376)) ** 6; print('%.5f' % p, '%.1f' % (9999 * p), '%.1f' % sqrt(78.6), '%+.1f' % ((82 - 78.6) / sqrt(78.6)))"
# -> 0.00786 78.6 8.9 +0.4
python3 -c "print(10000 - 1, 1 + 1 + 1 + 1 + 82, 1 + 1 + 9999, round(82 / 9999 * 100, 2))"
# -> 9999 86 10001 0.82
python3 -c "print(270 * 37 + 10, 1131448 >> 11, 1132592 >> 11, 1132592 + 15191 + 5, (15191 - 5 - 12974) // 4)"
# -> 10000 552 553 1147788 553
python3 -c "print((15191 + 5) + (50 - 8), 1155206 - 1139968)"
# -> 15238 15238
python3 -c "print([(n, n * 10, max(64, n * 10), (max(64, n * 10) + 7) // 8, (max(64, n * 10) + 7) // 8 + 1) for n in (1, 6, 7)])"
# -> [(1, 10, 64, 8, 9), (6, 60, 64, 8, 9), (7, 70, 70, 9, 10)]
```

Khối Python thứ nhất tính xác suất theo công thức, kỳ vọng, độ lệch chuẩn và tỉ số đo được trên kỳ vọng cho phần (a). Dòng `0.0116 2.33` là số cặp key có mặt trùng `h` và số key vắng trùng `h` với một key có mặt, khi `h` phân bố đều. Khối Python thứ hai lấy số từ output của script so ba cách sinh vị trí. Nó in tỉ số trên công thức của (i), (ii) và (iv), độ lệch chuẩn giữa 5 salt, và $10^6 \cdot (s/m)^k$ với $s$ là số bit 1 trong mảng bit của (i). Dòng `+1.3 +3.7` là độ lệch của trung bình 5 salt, tính bằng độ lệch chuẩn chia cho $\sqrt{5}$. Với (ii) ở b = 20, độ lệch chuẩn là 8.2 của công thức. Với (iv) ở b = 5, đó là độ lệch chuẩn 626.7 giữa 5 salt.

### 7.3. Filter trên user key

> **Database dựng filter trên user key, không trên internal key.** `DBImpl` bọc policy của người dùng trong `InternalFilterPolicy`, lớp này cắt 8 byte tag của mỗi key trước khi gọi policy. Nhờ vậy `Get` với bất kỳ sequence number nào cũng hỏi filter bằng cùng một user key.

`SanitizeOptions` thay `filter_policy` của người dùng bằng `InternalFilterPolicy` khi người dùng có đặt policy ([`db/db_impl.cc` dòng 100](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L100)). `CreateFilter` của lớp này sửa tại chỗ từng key thành user key bằng `ExtractUserKey`, rồi gọi policy gốc. `KeyMayMatch` cắt tag của key tra cứu theo cùng cách ([`db/dbformat.cc` dòng 99-115](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L99-L115), [`db/dbformat.h` dòng 95-98](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L95-L98)). `Name()` trả tên của policy gốc, nên metaindex ghi `filter.leveldb.BuiltinBloomFilter2` (mục 8).

Phần `rebuild from internal key` của script ở mục 7.2 là bằng chứng: dựng lại từ internal key thì mọi byte mảng bit đều sai. Key tra cứu của `Get` là internal key mang sequence của snapshot ([storage.md mục 4.4](../storage.md#44-sequence-number-và-snapshot)). Nếu filter giữ cả tag, key tra cứu sẽ không bao giờ khớp key đã thêm, trừ khi trùng sequence.

Hai hệ quả theo source:

- **Nhiều phiên bản của một user key trong cùng block cho ra key trùng nhau trong `CreateFilter`.** Code không khử trùng, comment ghi "TODO(sanjay): Suppress dups?" ([`db/dbformat.cc` dòng 108](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L108)). Cỡ filter tính theo số entry, không theo số user key khác nhau.
- **Comparator bỏ qua một phần key thì filter cũng phải bỏ qua phần đó.** Comment của `NewBloomFilterPolicy` cảnh báo: comparator bỏ khoảng trắng cuối mà dùng Bloom filter có sẵn là sai ([`include/leveldb/filter_policy.h` dòng 61-67](https://github.com/google/leveldb/blob/1.23/include/leveldb/filter_policy.h#L61-L67)). Hai key mà comparator coi là bằng nhau có thể có hash khác nhau, và filter sẽ trả "không có" cho key đang có.

## 8. Metaindex block

> **Metaindex block là một block thường, ánh xạ tên của mỗi meta block tới handle của nó. Trong LevelDB 1.23, entry duy nhất có thể có là `filter.<tên policy>`, trỏ tới filter block.** Tên là thứ duy nhất được so. Policy khác tên làm table mất filter, mà không có lỗi nào tới người gọi. Khi bật `paranoid_checks`, metaindex hỏng cũng làm table mất filter, vì CRC sai. Khi tắt, handle hỏng mà vẫn trỏ vào trong file có thể cho một filter dựng trên byte khác, và `Get` trả `NotFound` cho key có thật (ca f).

`doc/table_format.md` định nghĩa metaindex ([dòng 37-39](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L37-L39)): "It contains one entry for every other meta block where the key is the name of the meta block and the value is a BlockHandle pointing to that meta block". Với filter, tên là `filter.<N>`, trong đó `<N>` là chuỗi mà `Name()` của policy trả về ([dòng 55-61](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L55-L61)). Meta block "stats" trong doc chưa được cài: `Finish` chỉ có comment "TODO(postrelease): Add stats and other meta blocks" ([`table/table_builder.cc` dòng 212-226](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L212-L226)).

Phía ghi, `Finish` dựng metaindex bằng `BlockBuilder` với cùng `Options` như data block, rồi ghi bằng `WriteBlock`. Vì vậy metaindex có cùng định dạng entry và restart point như data block (mục 4), và theo cùng quy tắc nén (mục 5.1). Table không có filter vẫn có metaindex, là block rỗng 8 byte: một restart 0 và `num_restarts` = 1 (mục 2).

Phía đọc, `Table::ReadMeta` chạy trong `Table::Open` ([`table/table.cc` dòng 82-109](https://github.com/google/leveldb/blob/1.23/table/table.cc#L82-L109)):

1. Không có `filter_policy` thì trả về ngay, không đọc metaindex.
2. Đọc metaindex, kiểm CRC nếu `paranoid_checks` bật. Đọc lỗi thì trả về, với comment "Do not propagate errors since meta info is not needed for operation".
3. Duyệt block bằng `BytewiseComparator()`, `Seek("filter." + Name())`. Entry tìm được phải có key bằng đúng chuỗi đó.
4. `ReadFilter` giải handle, đọc filter block, kiểm CRC nếu `paranoid_checks` bật. Giải handle lỗi hay đọc lỗi thì trả về mà không có filter ([dòng 111-132](https://github.com/google/leveldb/blob/1.23/table/table.cc#L111-L132)).

Tên trong metaindex đóng vai số phiên bản của định dạng filter. Comment của `FilterPolicy::Name()` yêu cầu đổi tên khi encoding của filter đổi theo cách không tương thích ([`include/leveldb/filter_policy.h` dòng 31-35](https://github.com/google/leveldb/blob/1.23/include/leveldb/filter_policy.h#L31-L35)). Bên đọc không có cách nào khác để biết filter trong file được dựng theo thuật toán nào.

Chương trình dưới đây ghi 1001 key chẵn `k000000` tới `k002000`, value 100 byte, vào database `mdb` với Bloom filter 10 bit mỗi key, rồi flush. Mỗi ca mở lại database với table cache rỗng, rồi `Get` 1000 key lẻ `k000001` tới `k001999`, đều vắng và nằm trong dải key của table. Một `EnvWrapper` đếm số lần đọc từng vùng của file như ở mục 7.2. Các ca: (a) đúng policy. (b) `renamed_bloom`, một policy bọc Bloom 10 bit nhưng `Name()` là `my.RenamedBloom`. (c) không có policy. (d) lật một byte trong key của entry metaindex. (e) lật một byte trong offset của handle. Ca d và e chạy trên bản sao, với `paranoid_checks` tắt và bật. Chúng còn gọi `ReadBlock` trên metaindex hỏng để in `Status` mà `ReadMeta` nhận rồi bỏ đi.

<details>
<summary>Code</summary>

```cpp
// metaindex.cpp: the metaindex block maps "filter.<policy name>" to the filter
// block handle. Reopen one database with the right policy, a policy with
// another Name(), no policy, and with a corrupted metaindex; count the reads
// of each table region (default mmap reads, counted by an EnvWrapper) for
// 1000 Get of absent keys.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -fno-rtti -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include metaindex.cpp leveldb-1.23/build/libleveldb.a
//     -o metaindex
//   ./metaindex
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "table/block.h"
#include "table/format.h"

using namespace leveldb;
namespace fs = std::filesystem;

static std::string key_of(int i) {
  char buf[32];
  snprintf(buf, sizeof(buf), "k%06d", i);
  return buf;
}

using read_log = std::vector<std::pair<uint64_t, size_t>>;

class counting_file : public RandomAccessFile {
 public:
  counting_file(RandomAccessFile* f, read_log* log) : f_(f), log_(log) {}
  ~counting_file() override { delete f_; }
  Status Read(uint64_t offset, size_t n, Slice* result,
              char* scratch) const override {
    log_->push_back({offset, n});
    Status s = f_->Read(offset, n, result, scratch);
    if (!s.ok())
      printf("  Read(%llu, %zu) failed: %s\n", (unsigned long long)offset, n,
             s.ToString().c_str());
    return s;
  }

 private:
  RandomAccessFile* f_;
  read_log* log_;
};

class counting_env : public EnvWrapper {
 public:
  counting_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f,
                             RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && f.size() > 4 && f.substr(f.size() - 4) == ".ldb")
      *r = new counting_file(*r, &log);
    return s;
  }
  read_log log;
};

// Bloom filter with another name: same bits, different metaindex key.
class renamed_bloom : public FilterPolicy {
 public:
  renamed_bloom() : bloom_(NewBloomFilterPolicy(10)) {}
  ~renamed_bloom() override { delete bloom_; }
  const char* Name() const override { return "my.RenamedBloom"; }
  void CreateFilter(const Slice* keys, int n, std::string* dst) const override {
    bloom_->CreateFilter(keys, n, dst);
  }
  bool KeyMayMatch(const Slice& key, const Slice& filter) const override {
    return bloom_->KeyMayMatch(key, filter);
  }

 private:
  const FilterPolicy* bloom_;
};

struct layout {
  std::string name;
  uint64_t size = 0;
  BlockHandle meta, index, filter;
  std::vector<BlockHandle> data;
};

static layout parse_table(const std::string& dir) {
  layout t;
  std::string file;
  for (const auto& e : fs::directory_iterator(dir))
    if (e.path().extension() == ".ldb") {
      t.name = e.path().filename().string();
      std::ifstream in(e.path(), std::ios::binary);
      std::stringstream ss;
      ss << in.rdbuf();
      file = ss.str();
    }
  t.size = file.size();
  Footer footer;
  Slice fin(file.data() + t.size - 48, 48);
  footer.DecodeFrom(&fin);
  t.meta = footer.metaindex_handle();
  t.index = footer.index_handle();
  auto contents = [&](const BlockHandle& h) {
    return BlockContents{Slice(file.data() + h.offset(), h.size()), false,
                         false};
  };
  Block index(contents(t.index));
  Iterator* it = index.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    t.data.push_back(h);
  }
  delete it;
  Block meta(contents(t.meta));
  it = meta.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    t.filter.DecodeFrom(&v);
  }
  delete it;
  return t;
}

static std::string region(const layout& t, uint64_t off, size_t n) {
  if (off == t.size - 48 && n == 48) return "footer";
  if (off == t.index.offset() && n == t.index.size() + 5) return "index";
  if (off == t.meta.offset() && n == t.meta.size() + 5) return "metaindex";
  if (off == t.filter.offset() && n == t.filter.size() + 5) return "filter";
  for (const auto& h : t.data)
    if (off == h.offset() && n == h.size() + 5) return "data";
  return "other";
}

static void run(const char* label, const std::string& dir, const layout& t,
                const FilterPolicy* policy, bool paranoid) {
  printf("%s\n", label);
  counting_env env;
  Options options;
  options.compression = kNoCompression;
  options.filter_policy = policy;
  options.paranoid_checks = paranoid;
  options.env = &env;
  DB* db;
  Status s = DB::Open(options, dir, &db);
  std::map<std::string, int> count;
  std::map<std::string, int> status;
  std::string value;
  for (int i = 0; i < 1000; i++) {
    Status g = db->Get(ReadOptions(), key_of(2 * i + 1), &value);
    status[g.ToString()]++;
  }
  for (const auto& r : env.log) count[region(t, r.first, r.second)]++;
  printf("  Open: %s; Get:", s.ToString().c_str());
  for (const auto& e : status) printf(" '%s' x%d", e.first.c_str(), e.second);
  printf("\n  reads: footer %d index %d metaindex %d filter %d data %d"
         " other %d\n", count["footer"], count["index"], count["metaindex"],
         count["filter"], count["data"], count["other"]);
  for (const auto& r : env.log)
    if (region(t, r.first, r.second) == "other")
      printf("  other read: offset %llu length %zu\n",
             (unsigned long long)r.first, r.second);
  delete db;
}

static void flip(const std::string& dir, const layout& t, uint64_t off) {
  std::fstream f(dir + "/" + t.name,
                 std::ios::in | std::ios::out | std::ios::binary);
  f.seekg(off);
  char c;
  f.get(c);
  char d = c ^ 0x20;
  f.seekp(off);
  f.put(d);
  printf("flip byte at file offset %llu (metaindex +%llu): 0x%02x -> 0x%02x\n",
         (unsigned long long)off, (unsigned long long)(off - t.meta.offset()),
         (unsigned char)c, (unsigned char)d);
}

// What ReadMeta gets from ReadBlock on the metaindex, before it drops it.
static void read_meta(const std::string& dir, const layout& t) {
  RandomAccessFile* file;
  Env::Default()->NewRandomAccessFile(dir + "/" + t.name, &file);
  for (bool verify : {false, true}) {
    ReadOptions opt;
    opt.verify_checksums = verify;
    BlockContents contents;
    Status s = ReadBlock(file, opt, t.meta, &contents);
    printf("  ReadBlock(metaindex, verify_checksums=%d): %s\n", verify,
           s.ToString().c_str());
  }
  delete file;
}

static void copy_db(const std::string& from, const std::string& to) {
  fs::remove_all(to);
  fs::copy(from, to);
}

int main() {
  const FilterPolicy* bloom = NewBloomFilterPolicy(10);
  Options options;
  options.create_if_missing = true;
  options.compression = kNoCompression;
  options.filter_policy = bloom;
  DestroyDB("mdb", options);
  DB* db;
  DB::Open(options, "mdb", &db);
  for (int i = 0; i <= 1000; i++)
    db->Put(WriteOptions(), key_of(2 * i), std::string(100, 'v'));
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  delete db;

  layout t = parse_table("mdb");
  printf("table mdb/%s size %llu, %zu data blocks\n", t.name.c_str(),
         (unsigned long long)t.size, t.data.size());
  printf("metaindex offset %llu size %llu, filter offset %llu size %llu,"
         " index offset %llu size %llu\n",
         (unsigned long long)t.meta.offset(), (unsigned long long)t.meta.size(),
         (unsigned long long)t.filter.offset(),
         (unsigned long long)t.filter.size(),
         (unsigned long long)t.index.offset(),
         (unsigned long long)t.index.size());

  renamed_bloom renamed;
  run("(a) BuiltinBloomFilter2", "mdb", t, bloom, false);
  run("(b) my.RenamedBloom", "mdb", t, &renamed, false);
  run("(c) no filter_policy", "mdb", t, nullptr, false);

  // (d) flip a byte of the key "filter.leveldb..." (the 'l' after "filter.").
  uint64_t name_byte = t.meta.offset() + 3 + 7;
  copy_db("mdb", "mdb_d");
  flip("mdb_d", t, name_byte);
  read_meta("mdb_d", t);
  run("(d) key byte flipped, paranoid_checks=false", "mdb_d", t, bloom, false);
  run("(d) key byte flipped, paranoid_checks=true", "mdb_d", t, bloom, true);

  // (e) flip a byte of the filter handle (last byte of the offset varint).
  uint64_t offset_byte = t.meta.offset() + 3 + 34 + 2;
  copy_db("mdb", "mdb_e");
  flip("mdb_e", t, offset_byte);
  read_meta("mdb_e", t);
  run("(e) handle byte flipped, paranoid_checks=false", "mdb_e", t, bloom,
      false);
  run("(e) handle byte flipped, paranoid_checks=true", "mdb_e", t, bloom,
      true);
  delete bloom;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  metaindex.cpp leveldb-1.23/build/libleveldb.a -o metaindex
./metaindex
# -> table mdb/000005.ldb size 115786, 28 data blocks
# -> metaindex offset 114929 size 50, filter offset 113390 size 1534, index offset 114984 size 749
# -> (a) BuiltinBloomFilter2
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 1 data 11 other 0
# -> (b) my.RenamedBloom
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 0 data 1000 other 0
# -> (c) no filter_policy
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 0 filter 0 data 1000 other 0
# -> flip byte at file offset 114939 (metaindex +10): 0x6c -> 0x4c
# ->   ReadBlock(metaindex, verify_checksums=0): OK
# ->   ReadBlock(metaindex, verify_checksums=1): Corruption: block checksum mismatch
# -> (d) key byte flipped, paranoid_checks=false
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 0 data 1000 other 0
# -> (d) key byte flipped, paranoid_checks=true
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 0 data 1000 other 0
# -> flip byte at file offset 114968 (metaindex +39): 0x06 -> 0x26
# ->   ReadBlock(metaindex, verify_checksums=0): OK
# ->   ReadBlock(metaindex, verify_checksums=1): Corruption: block checksum mismatch
# -> (e) handle byte flipped, paranoid_checks=false
# ->   Read(637678, 1539) failed: IO error: mdb_e/000005.ldb: Invalid argument
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 0 data 1000 other 1
# ->   other read: offset 637678 length 1539
# -> (e) handle byte flipped, paranoid_checks=true
# ->   Open: OK; Get: 'NotFound: ' x1000
# ->   reads: footer 1 index 1 metaindex 1 filter 0 data 1000 other 0
xxd -g1 -d -s 114929 -l 55 mdb/000005.ldb
# -> 00114929: 00 22 05 66 69 6c 74 65 72 2e 6c 65 76 65 6c 64  .".filter.leveld
# -> 00114945: 62 2e 42 75 69 6c 74 69 6e 42 6c 6f 6f 6d 46 69  b.BuiltinBloomFi
# -> 00114961: 6c 74 65 72 32 ee f5 06 fe 0b 00 00 00 00 01 00  lter2...........
# -> 00114977: 00 00 00 26 d6 76 1c                             ...&.v.
```

</details>

Bảng dưới chú thích 55 byte `xxd` in ra: 50 byte metaindex và 5 byte trailer.

<div align="center">

| Offset trong file | Độ dài (byte) | Byte | Ý nghĩa |
|---:|---:|:---|:---|
| 114929 | 1 | `00` | shared = 0 |
| 114930 | 1 | `22` | non_shared = 34 |
| 114931 | 1 | `05` | value_length = 5 |
| 114932 | 34 | `66 69 6c ... 72 32` | Key `filter.leveldb.BuiltinBloomFilter2` |
| 114966 | 3 | `ee f5 06` | Varint64 offset của filter block: 113390 |
| 114969 | 2 | `fe 0b` | Varint64 size của filter block: 1534 |
| 114971 | 4 | `00 00 00 00` | restart[0] = 0 |
| 114975 | 4 | `01 00 00 00` | `num_restarts` = 1 |
| 114979 | 1 | `00` | Trailer: type 0 |
| 114980 | 4 | `26 d6 76 1c` | Trailer: CRC có mask |

</div>

Script đọc table của mục 7.2 chạy lại trên `mdb` cho cùng các vùng, đọc từ chính file, kèm số entry của mỗi data block và số filter:

<details>
<summary>Output</summary>

```bash
python3 -I filter_count.py mdb
# -> file 000005.ldb size 115786
# -> data blocks 28, entries per block 37 x27 2 x1, total 1001, last block offset 113144
# -> metaindex offset 114929 size 50, entries 1, key filter.leveldb.BuiltinBloomFilter2
# -> filter block offset 113390 size 1534, base_lg 11
# -> filters 56, non-empty 28, filter data 1305 bytes (array offset)
```

</details>

Bảng dưới gom số lần đọc của 1000 lần `Get` ở mỗi ca. Mọi ca đọc footer 1 lần và index block 1 lần, lúc `Get` đầu tiên mở table. Mọi ca đều có `Open: OK` và 1000 lần `NotFound`.

<div align="center">

| Ca | Thay đổi | `paranoid_checks` | Metaindex | Filter | Data block |
|:---|:---|:---:|---:|---:|---:|
| a | Đúng policy | 0 | 1 | 1 | 11 |
| b | Policy tên `my.RenamedBloom` | 0 | 1 | 0 | 1000 |
| c | Không có policy | 0 | 0 | 0 | 1000 |
| d | Lật một byte trong key | 0 | 1 | 0 | 1000 |
| d | Lật một byte trong key | 1 | 1 | 0 | 1000 |
| e | Lật một byte trong offset của handle | 0 | 1 | 0 | 1000 |
| e | Lật một byte trong offset của handle | 1 | 1 | 0 | 1000 |

</div>

Đọc output:

- **Bố cục:** table 115786 byte, 28 data block: 27 block đầy 37 entry và block cuối 2 entry. Filter, metaindex, index và footer nối tiếp nhau theo thứ tự `Finish` ghi (mục 2): 113390 + 1534 + 5 = 114929, rồi 114929 + 50 + 5 = 114984.
- **Filter block có 56 filter, trong đó 28 filter khác rỗng, mỗi data block một filter.** Data block cuối bắt đầu ở 113144, và 113144 >> 11 = 55. Offset sau block cuối là 113390, 113390 >> 11 cũng là 55, nên `StartBlock(113390)` không sinh filter nào. Filter 55 được sinh trong `FilterBlockBuilder::Finish`, vì lúc đó vẫn còn key chưa vào filter ([`table/filter_block.cc` dòng 36-38](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L36-L38)). Ở table của mục 7.1, filter cuối được sinh trong `StartBlock`.
- **Ca a:** data 11. Table đọc qua mmap và không nén, nên block không vào block cache (mục 10.3), và mỗi dương tính giả là một lần đọc data block: 11 trong 1000 key vắng lọt qua filter. Theo công thức với 37 key và 376 bit mỗi filter, kỳ vọng là 7.9, độ lệch chuẩn 2.8. Ước lượng này bỏ qua block cuối chỉ có 2 key.
- **Ca b:** `ReadMeta` đọc metaindex rồi seek `filter.my.RenamedBloom`. Entry duy nhất là `filter.leveldb.BuiltinBloomFilter2`, không bằng, nên không có filter: data 1000. Bit của filter trong file giống hệt bit mà `renamed_bloom` sẽ dựng, nhưng bên đọc chỉ so tên.
- **Ca c:** không có policy thì metaindex cũng không được đọc.
- **Ca d, `flip byte at file offset 114939`:** byte thứ 10 của metaindex là chữ `l` đầu tiên của `leveldb`, sau 3 byte header và 7 byte `filter.`. Lật bit `0x20` biến nó thành `L`. `ReadBlock` không kiểm CRC trả `OK`, có kiểm thì trả `Corruption: block checksum mismatch`.
  - `paranoid_checks=false`: metaindex vẫn parse được, nhưng key giờ là `filter.Leveldb.BuiltinBloomFilter2`, nên seek không ra entry bằng tên. Không có filter.
  - `paranoid_checks=true`: `ReadMeta` kiểm CRC, nhận lỗi và bỏ lỗi đó. `Open` vẫn `OK`, `Get` vẫn `NotFound`. `paranoid_checks` chỉ đổi chỗ filter bị bỏ, không đưa lỗi tới người gọi.
- **Ca e, `flip byte at file offset 114968`:** byte thứ ba của varint offset đổi từ `06` thành `26`, nên offset thành 637678, quá cuối file 115786.
  - `paranoid_checks=false`: `ReadFilter` gọi `Read(637678, 1539)`, tức 1534 byte và trailer. Bản mmap của `Read` trả `EINVAL` khi đọc quá cuối file ([`util/env_posix.cc` dòng 231-236](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L231-L236)). Dòng `Read(...) failed` do `counting_file` của chương trình in, LevelDB không in gì. Dòng này đứng trước dòng `Open:` vì chương trình in trạng thái `Open` sau 1000 lần `Get`, còn filter được đọc ở `Get` đầu tiên.
  - `paranoid_checks=true`: CRC của metaindex sai nên `ReadMeta` dừng trước khi đọc filter: không có lần đọc ngoài file nào.

Hai ca hỏng ở trên đều dừng ở chỗ không có filter, nhưng khi `paranoid_checks` tắt thì source không bảo đảm điều đó. `ReadFilter` dựng filter trên bất kỳ vùng nào mà `ReadBlock` trả `OK` ([`table/table.cc` dòng 111-132](https://github.com/google/leveldb/blob/1.23/table/table.cc#L111-L132)). Khi không kiểm CRC, bản build không có Snappy chỉ cần byte type sau vùng bằng 0, tức `kNoCompression` ([`table/format.cc` dòng 87-135](https://github.com/google/leveldb/blob/1.23/table/format.cc#L87-L135)). `FilterBlockReader` chỉ kiểm vùng dài ít nhất 5 byte, và 4 byte trước `base_lg` là một offset nằm trong vùng ([`table/filter_block.cc` dòng 77-88](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L77-L88)).

Chương trình dưới đây làm ca f trên table `mdb`. Nó quét mọi offset `o` thay được cho 113390 trong handle của filter mà varint offset vẫn dài 3 byte, và giữ size 1534. Với mỗi `o`, nó kiểm hai điều kiện trên: byte type ở `o` + 1534 bằng 0, và fixed32 ở `o` + 1529 không lớn hơn 1529. Trên mỗi vùng qua được, nó dựng `FilterBlockReader` với Bloom 10 bit và hỏi 1001 key có mặt, mỗi key với offset data block thật của nó. Policy `probe_policy` bọc Bloom và ghi lại `FilterBlockReader` có gọi Bloom hay không. Rồi chương trình chọn `o` nhỏ nhất làm mất ít nhất một key, ghi `o` vào handle của bản sao `mdb_f`, và `Get` 1001 key với `paranoid_checks` tắt rồi bật. Chỉ 3 byte varint đổi, CRC của metaindex giữ giá trị cũ.

<details>
<summary>Code</summary>

```cpp
// moved_filter.cpp: case f of the metaindex lab. A filter handle that still
// points inside the file, read with paranoid_checks off, gives a filter built
// on other bytes. Scan every offset o that keeps the 3-byte varint of the
// handle in mdb, count the regions that ReadFilter accepts (type byte 0 and
// array offset <= size - 5), ask a FilterBlockReader on each region for every
// present key, then move the handle of a copy of mdb to the smallest o that
// rejects a present key and Get every present key.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -fno-rtti -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include moved_filter.cpp
//     leveldb-1.23/build/libleveldb.a -o moved_filter
//   ./moved_filter
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "leveldb/comparator.h"
#include "leveldb/db.h"
#include "leveldb/filter_policy.h"
#include "table/block.h"
#include "table/format.h"
#include "util/coding.h"
// Read num_ and base_lg_ of FilterBlockReader.
#define private public
#include "table/filter_block.h"
#undef private

using namespace leveldb;
namespace fs = std::filesystem;

// Bloom 10 bits/key that records whether FilterBlockReader called it.
class probe_policy : public FilterPolicy {
 public:
  probe_policy() : bloom_(NewBloomFilterPolicy(10)) {}
  ~probe_policy() override { delete bloom_; }
  const char* Name() const override { return bloom_->Name(); }
  void CreateFilter(const Slice* keys, int n, std::string* dst) const override {
    bloom_->CreateFilter(keys, n, dst);
  }
  bool KeyMayMatch(const Slice& key, const Slice& filter) const override {
    called = true;
    return bloom_->KeyMayMatch(key, filter);
  }
  mutable bool called = false;

 private:
  const FilterPolicy* bloom_;
};

struct present_key {
  std::string user_key;
  uint64_t block_offset;
};

static std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static BlockContents contents(const std::string& file, const BlockHandle& h) {
  return BlockContents{Slice(file.data() + h.offset(), h.size()), false, false};
}

// Present keys as ranges of consecutive entries: k000000..k000072 (37).
static void print_ranges(const char* label,
                         const std::vector<present_key>& keys,
                         const std::vector<size_t>& ids) {
  printf("%s %zu:", label, ids.size());
  for (size_t i = 0; i < ids.size();) {
    size_t j = i;
    while (j + 1 < ids.size() && ids[j + 1] == ids[j] + 1) j++;
    printf(" %s..%s (%zu)", keys[ids[i]].user_key.c_str(),
           keys[ids[j]].user_key.c_str(), j - i + 1);
    i = j + 1;
  }
  printf("\n");
}

int main() {
  std::string name;
  for (const auto& e : fs::directory_iterator("mdb"))
    if (e.path().extension() == ".ldb") name = e.path().filename().string();
  const std::string file = read_file(fs::path("mdb") / name);
  const uint64_t size = file.size();

  Footer footer;
  Slice fin(file.data() + size - 48, 48);
  footer.DecodeFrom(&fin);
  std::vector<present_key> keys;
  Block index(contents(file, footer.index_handle()));
  Iterator* it = index.NewIterator(BytewiseComparator());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    Slice v = it->value();
    BlockHandle h;
    h.DecodeFrom(&v);
    Block data(contents(file, h));
    Iterator* di = data.NewIterator(BytewiseComparator());
    for (di->SeekToFirst(); di->Valid(); di->Next())
      keys.push_back({std::string(di->key().data(), di->key().size() - 8),
                      h.offset()});
    delete di;
  }
  delete it;
  Block meta(contents(file, footer.metaindex_handle()));
  it = meta.NewIterator(BytewiseComparator());
  it->SeekToFirst();
  Slice v = it->value();
  const uint64_t value_pos = v.data() - file.data();
  BlockHandle filter;
  filter.DecodeFrom(&v);
  delete it;
  const uint64_t n = filter.size();
  printf("table mdb/%s size %llu, present keys %zu, filter handle at file"
         " offset %llu: offset %llu size %llu\n", name.c_str(),
         (unsigned long long)size, keys.size(), (unsigned long long)value_pos,
         (unsigned long long)filter.offset(), (unsigned long long)n);

  // Scan: o keeps a 3-byte varint (1 << 14 <= o < 1 << 21) and the block and
  // its 5-byte trailer stay inside the file.
  probe_policy probe;
  int scanned = 0, type0 = 0, accepted = 0, with_fn = 0, fn_bloom = 0,
      fn_empty = 0;
  uint64_t first = 0, first_bloom = 0;
  std::vector<size_t> first_fn;
  for (uint64_t o = 1 << 14; o < (1 << 21) && o + n + 5 <= size; o++) {
    scanned++;
    if (file[o + n] != 0) continue;  // ReadBlock: type byte kNoCompression
    type0++;
    if (DecodeFixed32(file.data() + o + n - 5) > n - 5) continue;
    accepted++;
    FilterBlockReader reader(&probe, Slice(file.data() + o, n));
    std::vector<size_t> fn;
    bool by_bloom = false, by_empty = false;
    for (size_t i = 0; i < keys.size(); i++) {
      probe.called = false;
      if (!reader.KeyMayMatch(keys[i].block_offset, keys[i].user_key)) {
        fn.push_back(i);
        if (probe.called) {
          by_bloom = true;
        } else {
          by_empty = true;
        }
      }
    }
    if (by_bloom && fn_bloom == 0) first_bloom = o;
    fn_bloom += by_bloom;
    fn_empty += by_empty;
    if (o == filter.offset())
      printf("o %llu (the real filter block): false negatives %zu\n",
             (unsigned long long)o, fn.size());
    if (!fn.empty()) {
      if (with_fn == 0) {
        first = o;
        first_fn = fn;
      }
      with_fn++;
    }
  }
  printf("offsets scanned %d, type byte 0: %d, accepted (array offset <= %llu):"
         " %d, with a false negative: %d\n", scanned, type0,
         (unsigned long long)(n - 5), accepted, with_fn);
  printf("  false negative from the Bloom bits: %d offsets (smallest %llu),"
         " from start == limit without a Bloom call: %d offsets\n", fn_bloom,
         (unsigned long long)first_bloom, fn_empty);

  FilterBlockReader reader(&probe, Slice(file.data() + first, n));
  printf("smallest o with a false negative: %llu, base_lg_ %zu, array offset"
         " %llu, num_ %zu\n", (unsigned long long)first, reader.base_lg_,
         (unsigned long long)(reader.offset_ - reader.data_), reader.num_);
  print_ranges("  FilterBlockReader false", keys, first_fn);
  std::vector<uint64_t> blocks;
  for (size_t i : first_fn)
    if (blocks.empty() || blocks.back() != keys[i].block_offset)
      blocks.push_back(keys[i].block_offset);
  for (uint64_t off : blocks) {
    uint64_t i = off >> reader.base_lg_;
    printf("  data block offset %llu: index %llu, start %u, limit %u\n",
           (unsigned long long)off, (unsigned long long)i,
           DecodeFixed32(reader.offset_ + 4 * i),
           DecodeFixed32(reader.offset_ + 4 * i + 4));
  }

  // Move the handle of a copy: rewrite the 3 varint bytes of the offset only.
  fs::remove_all("mdb_f");
  fs::copy("mdb", "mdb_f");
  std::string patched = file;
  char* p = &patched[value_pos];
  printf("mdb_f: varint at %llu: %02x %02x %02x ->",
         (unsigned long long)value_pos, (unsigned char)p[0],
         (unsigned char)p[1], (unsigned char)p[2]);
  EncodeVarint64(p, first);
  printf(" %02x %02x %02x\n", (unsigned char)p[0], (unsigned char)p[1],
         (unsigned char)p[2]);
  std::ofstream(fs::path("mdb_f") / name, std::ios::binary) << patched;

  for (bool paranoid : {false, true}) {
    Options options;
    options.compression = kNoCompression;
    options.filter_policy = &probe;
    options.paranoid_checks = paranoid;
    DB* db;
    Status s = DB::Open(options, "mdb_f", &db);
    std::map<std::string, int> status;
    std::vector<size_t> not_found;
    std::string value;
    for (size_t i = 0; i < keys.size(); i++) {
      Status g = db->Get(ReadOptions(), keys[i].user_key, &value);
      status[g.ToString()]++;
      if (g.IsNotFound()) not_found.push_back(i);
    }
    printf("(f) paranoid_checks=%s: Open: %s; Get:",
           paranoid ? "true" : "false", s.ToString().c_str());
    for (const auto& e : status) printf(" '%s' x%d", e.first.c_str(), e.second);
    printf("\n");
    print_ranges("  NotFound", keys, not_found);
    delete db;
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG -fno-rtti \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  moved_filter.cpp leveldb-1.23/build/libleveldb.a -o moved_filter
./moved_filter
# -> table mdb/000005.ldb size 115786, present keys 1001, filter handle at file offset 114966: offset 113390 size 1534
# -> o 113390 (the real filter block): false negatives 0
# -> offsets scanned 97864, type byte 0: 5088, accepted (array offset <= 1529): 1820, with a false negative: 1525
# ->   false negative from the Bloom bits: 1 offsets (smallest 114120), from start == limit without a Bloom call: 1525 offsets
# -> smallest o with a false negative: 16480, base_lg_ 0, array offset 0, num_ 382
# ->   FilterBlockReader false 37: k000000..k000072 (37)
# ->   data block offset 0: index 0, start 1987475062, limit 1987475062
# -> mdb_f: varint at 114966: ee f5 06 -> e0 80 01
# -> (f) paranoid_checks=false: Open: OK; Get: 'NotFound: ' x37 'OK' x964
# ->   NotFound 37: k000000..k000072 (37)
# -> (f) paranoid_checks=true: Open: OK; Get: 'OK' x1001
# ->   NotFound 0:
xxd -g1 -d -s 16480 -l 16 mdb/000005.ldb
# -> 00016480: 76 76 76 76 76 76 76 76 76 76 76 76 76 76 76 76  vvvvvvvvvvvvvvvv
xxd -g1 -d -s 18003 -l 12 mdb/000005.ldb
# -> 00018003: 06 09 64 38 01 a0 00 00 00 00 00 00              ..d8........
xxd -g1 -d -s 115649 -l 6 mdb/000005.ldb
# -> 00115649: b3 00 00 00 ca 00                                ......
```

</details>

Đọc output:

- **`o 113390 (the real filter block): false negatives 0`:** vùng thật được nhận và không làm mất key nào. Đây là đối chứng cho phép quét.
- **`offsets scanned 97864`:** `o` chạy từ $2^{14}$ = 16384, varint 3 byte nhỏ nhất, tới 115786 - 1539 = 114247. Giữ varint 3 byte thì entry metaindex không đổi độ dài.
- **`type byte 0: 5088`, `accepted (array offset <= 1529): 1820`:** 5088 vị trí có byte type 0, và 1820 trong số đó qua được constructor của `FilterBlockReader`. Vùng không qua constructor có `num_` = 0, nên `KeyMayMatch` luôn trả `true` và không làm mất key.
- **`with a false negative: 1525`:** 1525 trong 1820 vùng được nhận trả "không có" cho ít nhất một key có mặt. Cả 1525 vùng đều mất key qua nhánh `start == limit`, không gọi Bloom. Chỉ vùng ở 114120 còn mất key qua bit Bloom.
- **`smallest o with a false negative: 16480`, `base_lg_ 0, array offset 0, num_ 382`:** 5 byte từ `o` + 1529 tới `o` + 1533 đều là 0. Vì vậy offset của mảng là 0, `base_lg` là 0, và `num_` = (1534 - 5) / 4 = 382. Dòng `xxd -s 18003` cho thấy các byte 0 này là byte cao của tag `01 a0 00 00 00 00 00 00` trong một entry data block: sequence 160, type 1.
- **`data block offset 0: index 0, start 1987475062, limit 1987475062`:** với `base_lg` 0, data block ở offset 0 dùng filter 0. `start` và `limit` là 8 byte đầu vùng, `76 76 76 76 76 76 76 76` ở dòng `xxd -s 16480`, phần value `v` của một entry. `limit` vượt offset của mảng 0, nên điều kiện ở dòng 95 có giá trị false. `start == limit`, nên `FilterBlockReader` trả `false` như với filter rỗng.
- **Chỉ block 0 mất key:** mọi data block khác bắt đầu ở offset lớn hơn 382, nên chỉ số filter của chúng vượt `num_` và `FilterBlockReader` trả `true`.
- **`mdb_f: varint at 114966: ee f5 06 -> e0 80 01`:** `e0 80 01` là varint của 16480.
- **`(f) paranoid_checks=false`:** 37 key có thật của block 0, `k000000` tới `k000072`, thành `NotFound`, không có `Status` lỗi nào. `Table::InternalGet` hỏi filter trước khi đọc data block, filter trả "không có", nên `Get` bỏ qua table ([`table/table.cc` dòng 222-226](https://github.com/google/leveldb/blob/1.23/table/table.cc#L222-L226)). Đó đúng là 37 key mà `FilterBlockReader` trả `false` khi được hỏi trực tiếp.
- **`(f) paranoid_checks=true`:** `ReadMeta` kiểm CRC của metaindex. CRC sai vì 3 byte đã đổi, nên table không có filter, và cả 1001 key đều `OK`.
- **Vùng 114120:** dòng `xxd -s 115649` in 4 byte offset của mảng `b3 00 00 00`, tức 179, byte `base_lg` `ca` và byte type `00`. Theo source, `base_lg_` kiểu `size_t` được gán từ một `char` ([`table/filter_block.cc` dòng 82](https://github.com/google/leveldb/blob/1.23/table/filter_block.cc#L82)). `char` có dấu trên x86-64, nên `0xca` thành $2^{64} - 54$, và phép dịch `block_offset >> base_lg_` ở dòng 91 có hành vi không xác định trong C++. Lab không in giá trị `base_lg_` của vùng này.

> **Table mất hẳn filter không làm `Get` sai, chỉ làm `Get` đọc nhiều hơn.** Ở cả sáu lần chạy không có filter, kết quả `Get` giống ca a và không có `Status` lỗi nào. Khác biệt duy nhất đo được là số lần đọc data block: 1000 so với 11. Đổi tên policy trên database đang có cũng gây đúng hiệu ứng này cho mọi table cũ. Filter hỏng mà vẫn được dùng thì khác: ca f ở trên, và ca `db_lg`, `db_eq` ở mục 7.1, trả `NotFound` cho key có thật.

Các phép tính ở trên:

```bash
python3 -c "print(len('filter.leveldb.BuiltinBloomFilter2'), 1 + 1 + 1 + 34 + 5, 42 + 4 + 4)"
# -> 34 42 50
python3 -c "print(0x6e + (0x75 << 7) + (0x06 << 14), 0x7e + (0x0b << 7), 0x6e + (0x75 << 7) + (0x26 << 14))"
# -> 113390 1534 637678
python3 -c "print(113390 + 1534 + 5, 114929 + 50 + 5, 114984 + 749 + 5, 115786 - 48)"
# -> 114929 114984 115738 115738
python3 -c "print(114929 + 3 + 7, 114929 + 3 + 34 + 2, chr(0x6c), chr(0x6c ^ 0x20), 637678 + 1534 + 5, 115786)"
# -> 114939 114968 l L 639217 115786
python3 -c "print(27 * 37 + 2, 113144 >> 11, 113390 >> 11, (1534 - 5 - 1305) // 4)"
# -> 1001 55 55 56
python3 -c "from math import exp, sqrt; p = (1 - exp(-6 * 37 / 376)) ** 6; print('%.1f' % (1000 * p), '%.1f' % sqrt(1000 * p), '%+.1f' % ((11 - 1000 * p) / sqrt(1000 * p)))"
# -> 7.9 2.8 +1.1
```

Dòng 1 là độ dài key metaindex, cỡ entry và cỡ block. Dòng 2 giải ba varint: offset và size của filter block, và offset sau khi lật byte. Dòng 3 cộng offset các vùng theo thứ tự ghi. Dòng 4 là offset hai byte bị lật, ký tự trước và sau khi lật, và vị trí cuối của lần đọc lỗi. Dòng 5 kiểm output của script đọc table: số entry, chỉ số filter của data block cuối và của offset ngay sau nó, và số filter. Dòng cuối là kỳ vọng của ca a.

Các phép tính của ca f:

```bash
python3 -c "print(1 << 14, 115786 - 1534 - 5, 115786 - 1534 - 5 - (1 << 14) + 1, 1534 - 5)"
# -> 16384 114247 97864 1529
python3 -c "print(0x60 + (0x00 << 7) + (0x01 << 14), 0x76767676, (1529 - 0) // 4, 16480 + 1529, 16480 + 1533, 16480 + 1534)"
# -> 16480 1987475062 382 18009 18013 18014
python3 -c "print(0xa001 >> 8, 2 * (160 - 1), 2 * 36, 1001 - 37)"
# -> 160 318 72 964
python3 -c "print(114120 + 1529, 0xb3, 0xca, 0xca - 256, (2**64 - 54) % 64, 114120 + 1534)"
# -> 115649 179 202 -54 10 115654
```

Dòng 1 là $2^{14}$, offset lớn nhất, số offset quét và $n - 5$ với $n$ = 1534. Dòng 2 giải varint `e0 80 01`, rồi tính 0x76767676, `num_`, vị trí offset của mảng, vị trí `base_lg` và vị trí byte type của vùng 16480. Dòng 3 là sequence trong tag, số của key mang sequence đó (`k000318`), số của key cuối block 0, và số key `OK`. Dòng 4 ứng với vùng 114120: vị trí offset của mảng, giá trị 0xb3, byte `base_lg` 0xca đọc không dấu và có dấu, $2^{64} - 54$ lấy dư cho 64, và vị trí byte type. Số dư 10 là số bit được dịch nếu lệnh dịch chỉ dùng 6 bit thấp của số bit dịch, như lệnh `shr` 64 bit của x86-64.

## 9. Ghi một table

> **`TableBuilder` nhận key theo thứ tự tăng dần và ghi file tuần tự từ đầu tới cuối, không quay lại sửa byte nào đã ghi.** Mỗi khi data block đang dựng đạt 4 KiB, nó ghi block đó và trailer. `Finish` ghi data block cuối, filter block, metaindex, index và footer. `FileSize()` chỉ đếm byte đã giao cho file, nên trước `Finish` nó chưa tính block đang dựng, filter, index hay footer.

API nằm ở [`include/leveldb/table_builder.h` dòng 28-89](https://github.com/google/leveldb/blob/1.23/include/leveldb/table_builder.h#L28-L89). `Add` có điều kiện "REQUIRES: key is after any previously added key according to comparator." `Finish` ghi nốt phần còn lại, `Abandon` bỏ table đang ghi. Builder không đóng file: người gọi phải `Sync` và `Close` sau `Finish`. Flush gọi builder qua `BuildTable` ([`db/builder.cc` dòng 17-80](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L17-L80), [lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)), compaction gọi trực tiếp ([lsm.md mục 7.3](../../lsm/lsm.md#73-cắt-file-output)).

Trạng thái của builder nằm trong `TableBuilder::Rep` ([`table/table_builder.cc` dòng 21-63](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L21-L63)):

<div align="center">

| Trường | Ý nghĩa |
|:---|:---|
| `offset` | Số byte đã `Append` thành công, cũng là offset của block kế tiếp. `FileSize()` trả trường này |
| `data_block` | `BlockBuilder` của data block đang dựng, chỉ nằm trong bộ nhớ |
| `index_block` | `BlockBuilder` của index block, restart interval 1 |
| `last_key` | Key của lần `Add` gần nhất |
| `pending_index_entry`, `pending_handle` | Data block vừa ghi còn chờ entry index (mục 6) |
| `filter_block` | `FilterBlockBuilder`, là `nullptr` khi không có `filter_policy` |
| `status` | Lỗi đầu tiên gặp phải. Mọi bước sau kiểm `ok()` trước khi làm gì |

</div>

Các hàm đổi trạng thái đó như sau:

1. **`Add(key, value)`** ([dòng 94-123](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L94-L123)). Có lỗi trước đó thì trả về ngay. Bản Debug `assert` key lớn hơn hẳn `last_key`. Nếu có entry index đang chờ, tính separator và thêm vào `index_block`. Thêm key vào filter, gán `last_key`, tăng `num_entries`, thêm entry vào `data_block`. Ước lượng cỡ block đạt `block_size` thì gọi `Flush`.
2. **`Flush()`** ([dòng 125-139](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L125-L139)). Block rỗng thì không làm gì. Ngược lại gọi `WriteBlock`, bật `pending_index_entry`, gọi `file->Flush()`, rồi `filter_block->StartBlock(offset)`.
3. **`WriteBlock`** lấy nội dung từ `BlockBuilder::Finish` và quyết định nén (mục 5.1). **`WriteRawBlock`** `Append` nội dung, rồi `Append` trailer, và chỉ khi cả hai thành công mới cộng `size + 5` vào `offset` ([dòng 177-194](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L177-L194)).
4. **`Finish()`** ([dòng 198-253](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L198-L253)). Gọi `Flush` cho data block cuối, rồi ghi filter block bằng `WriteRawBlock`, metaindex và index bằng `WriteBlock`, và footer bằng một `Append`. Mỗi bước bọc trong `if (ok())`.

Chương trình dưới đây dùng thẳng `TableBuilder` để ghi 100 key `key000` tới `key099`, value 100 byte, không nén, có Bloom filter 10 bit mỗi key. File đi qua một `WritableFile` tự viết, in mọi lời gọi `Append`, `Flush`, `Sync` và `Close`. Sau mỗi `Add` có lời gọi file, chương trình in `FileSize()` và cỡ file trên đĩa theo `stat(2)`, ghi là "on disk". Các `Add` không gọi file được gộp thành một dòng. Tham số `fail` làm lần `Append` thứ 3 trả lỗi, dùng ở ca lỗi sau.

<details>
<summary>Code</summary>

```cpp
// builder_trace.cpp: log every file call that TableBuilder makes while it
// writes 100 keys, every change of FileSize(), and the size of the file on
// disk. Argument "fail" makes the 3rd Append return an IOError.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include builder_trace.cpp leveldb-1.23/build/libleveldb.a -o builder_trace && ./builder_trace
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "leveldb/options.h"
#include "leveldb/table_builder.h"

using leveldb::Slice;
using leveldb::Status;

// Header printed lazily, right before the first file call of an Add().
static std::string header;
static unsigned long long written = 0;
static int appends = 0;
static int fail_at = -1;

static void log_call(const std::string& line) {
  if (!header.empty()) {
    std::printf("%s", header.c_str());
    header.clear();
  }
  std::printf("  file %s\n", line.c_str());
}

static long long disk_size() {
  struct stat st;
  return ::stat("table.ldb", &st) == 0 ? (long long)st.st_size : -1;
}

// Forwards to a real file and logs each call.
class log_file : public leveldb::WritableFile {
 public:
  explicit log_file(leveldb::WritableFile* base) : base_(base) {}
  ~log_file() override { delete base_; }
  Status Append(const Slice& data) override {
    if (++appends == fail_at) {
      log_call("Append(" + std::to_string(data.size()) + ") -> injected error");
      return Status::IOError("table.ldb", "injected");
    }
    written += data.size();
    log_call("Append(" + std::to_string(data.size()) + "), bytes appended " +
             std::to_string(written));
    return base_->Append(data);
  }
  Status Flush() override {
    log_call("Flush");
    return base_->Flush();
  }
  Status Sync() override {
    log_call("Sync");
    return base_->Sync();
  }
  Status Close() override {
    log_call("Close");
    return base_->Close();
  }

 private:
  leveldb::WritableFile* base_;
};

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "fail") == 0) fail_at = 3;
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;
  opt.filter_policy = leveldb::NewBloomFilterPolicy(10);

  leveldb::WritableFile* real = nullptr;
  Status s = leveldb::Env::Default()->NewWritableFile("table.ldb", &real);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  log_file file(real);
  leveldb::TableBuilder builder(opt, &file);

  const std::string value(100, 'v');
  unsigned long long size = 0;
  int quiet = 0;  // first Add with no file call since the last one shown
  char key[16];
  for (int i = 0; i < 100; i++) {
    std::snprintf(key, sizeof(key), "key%03d", i);
    header.clear();
    if (quiet < i) {
      header = "Add #" + std::to_string(quiet) + "..#" + std::to_string(i - 1) +
               ": no file call, FileSize() = " + std::to_string(size) + "\n";
    }
    header += "Add #" + std::to_string(i) + " " + key + "\n";
    builder.Add(key, value);
    if (header.empty()) {
      quiet = i + 1;
      std::printf("  status() = %s\n", builder.status().ToString().c_str());
    }
    if (builder.FileSize() != size) {
      size = builder.FileSize();
      std::printf("  FileSize() = %llu, on disk %lld\n", size, disk_size());
    }
  }
  header.clear();
  std::printf("Add #%d..#99: no file call, FileSize() = %llu\n", quiet, size);
  std::printf("before Finish: NumEntries() = %llu, FileSize() = %llu, on disk %lld\n",
              (unsigned long long)builder.NumEntries(),
              (unsigned long long)builder.FileSize(), disk_size());
  std::printf("Finish\n");
  s = builder.Finish();
  std::printf("Finish() = %s, FileSize() = %llu, on disk %lld\n",
              s.ToString().c_str(), (unsigned long long)builder.FileSize(),
              disk_size());
  if (s.ok()) {
    s = file.Sync();
    std::printf("Sync() = %s, on disk %lld\n", s.ToString().c_str(), disk_size());
    s = file.Close();
    std::printf("Close() = %s, on disk %lld\n", s.ToString().c_str(), disk_size());
  }
  delete opt.filter_policy;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include builder_trace.cpp leveldb-1.23/build/libleveldb.a -o builder_trace
./builder_trace
# -> Add #0..#38: no file call, FileSize() = 0
# -> Add #39 key039
# ->   file Append(4194), bytes appended 4194
# ->   file Append(5), bytes appended 4199
# ->   file Flush
# ->   status() = OK
# ->   FileSize() = 4199, on disk 4199
# -> Add #40..#78: no file call, FileSize() = 4199
# -> Add #79 key079
# ->   file Append(4194), bytes appended 8393
# ->   file Append(5), bytes appended 8398
# ->   file Flush
# ->   status() = OK
# ->   FileSize() = 8398, on disk 8398
# -> Add #80..#99: no file call, FileSize() = 8398
# -> before Finish: NumEntries() = 100, FileSize() = 8398, on disk 8398
# -> Finish
# ->   file Append(2103), bytes appended 10501
# ->   file Append(5), bytes appended 10506
# ->   file Flush
# ->   file Append(153), bytes appended 10659
# ->   file Append(5), bytes appended 10664
# ->   file Append(49), bytes appended 10713
# ->   file Append(5), bytes appended 10718
# ->   file Append(49), bytes appended 10767
# ->   file Append(5), bytes appended 10772
# ->   file Append(48), bytes appended 10820
# -> Finish() = OK, FileSize() = 10820, on disk 10506
# ->   file Sync
# -> Sync() = OK, on disk 10820
# ->   file Close
# -> Close() = OK, on disk 10820
stat -c %s table.ldb
# -> 10820
```

</details>

Đọc output:

- **`Add #0..#38: no file call`:** 39 lần `Add` đầu chỉ ghi vào `data_block` và filter trong bộ nhớ. Sau `Add #38`, ước lượng cỡ block là 4090, nhỏ hơn 4096.
- **`Add #39`:** ước lượng lên 4194, nên chính lần `Add` này gọi `Flush`. Block 0 gồm 40 entry `key000` tới `key039`, kể cả entry vừa thêm. `Flush` gọi `Append` nội dung, `Append` 5 byte trailer, rồi `file->Flush()`.
- **`FileSize() = 4199, on disk 4199`:** `offset` chỉ tăng sau khi trailer được `Append`. Trên đĩa cũng 4199 vì `file->Flush()` của `PosixWritableFile` ghi buffer xuống file descriptor ([`util/env_posix.cc` dòng 304](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L304)).
- **`Add #40..#78`:** không có lời gọi file. Ở `Add #40`, builder thêm entry index của block 0, `key039`, vào `index_block` trong bộ nhớ. `key039` không rút được: byte khác nhau đầu tiên của `key039` và `key040` là `3` và `4`, và `3` + 1 không nhỏ hơn hẳn `4` (mục 6).
- **`before Finish: NumEntries() = 100, FileSize() = 8398`:** 20 entry cuối còn trong `data_block`. `FileSize()` chưa tính chúng, cũng chưa tính filter, metaindex, index và footer.
- **Khối `Finish`:** năm vùng được ghi theo đúng thứ tự trong source, như bảng dưới. Chỉ có một lời gọi `WritableFile::Flush`, do `TableBuilder::Flush` của data block cuối gọi. Filter, metaindex, index và footer được `Append` mà không ai gọi `file->Flush()`.
- **`Finish() = OK, FileSize() = 10820, on disk 10506`:** 314 byte cuối còn trong buffer 64 KiB của `PosixWritableFile` ([`util/env_posix.cc` dòng 58](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L58), [dòng 265-277](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L265-L277)). `FileSize()` là số byte đã giao cho `WritableFile::Append`, không phải số byte trên đĩa.
- **`Sync() = OK, on disk 10820`:** `Sync` ghi buffer rồi gọi `SyncFd` ([dòng 306-323](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L306-L323)), và `SyncFd` gọi `fdatasync` khi build có `HAVE_FDATASYNC` ([dòng 380-381](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L380-L381)). Chương trình gọi `Sync` rồi `Close` theo đúng thứ tự của `BuildTable`.

Bảng dưới là các vùng `Finish` ghi, theo thứ tự lời gọi trong output.

<div align="center">

| Thứ tự | Vùng | Lời gọi file | Offset | Cỡ (byte) | Ghi bởi |
|---:|:---|:---|---:|---:|:---|
| 1 | Data block 2, 20 entry | `Append(2103)`, `Append(5)`, `Flush` | 8398 | 2103 + 5 | `Flush`, rồi `WriteBlock` |
| 2 | Filter block, 5 filter | `Append(153)`, `Append(5)` | 10506 | 153 + 5 | `WriteRawBlock`, không nén |
| 3 | Metaindex, 1 entry | `Append(49)`, `Append(5)` | 10664 | 49 + 5 | `WriteBlock` |
| 4 | Index, 3 entry | `Append(49)`, `Append(5)` | 10718 | 49 + 5 | `WriteBlock` |
| 5 | Footer | `Append(48)` | 10772 | 48, không trailer | `file->Append` trực tiếp |

</div>

Script dưới đây đọc footer, metaindex và index của file table, không dùng code LevelDB. Các lab sau của mục này cũng dùng nó.

<details>
<summary>Code</summary>

```python
# table_index.py: print footer, metaindex and index of a LevelDB table file.
# Run: python3 -I table_index.py <file>
import struct
import sys

MAGIC = 0xdb4775248b80fb57

def varint(buf, pos):
    result = shift = 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def handle(buf, pos):
    off, pos = varint(buf, pos)
    size, pos = varint(buf, pos)
    return (off, size), pos

def entries(block):
    num = struct.unpack_from('<I', block, len(block) - 4)[0]
    limit = len(block) - 4 - 4 * num
    pos, key, out = 0, b'', []
    while pos < limit:
        shared, pos = varint(block, pos)
        non_shared, pos = varint(block, pos)
        vlen, pos = varint(block, pos)
        key = key[:shared] + block[pos:pos + non_shared]
        pos += non_shared
        out.append((key, block[pos:pos + vlen]))
        pos += vlen
    return out

def show(key):
    return ''.join(chr(c) if 0x20 < c < 0x7f else '\\x%02x' % c for c in key)

data = open(sys.argv[1], 'rb').read()
foot = data[-48:]
meta_h, pos = handle(foot, 0)
index_h, pos = handle(foot, pos)
magic = struct.unpack_from('<Q', foot, 40)[0]
print('file size %d, footer at %d' % (len(data), len(data) - 48))
print('magic ok' if magic == MAGIC else 'bad magic')
print('metaindex handle offset=%d size=%d' % meta_h)
print('index handle offset=%d size=%d' % index_h)
for name, (off, size) in (('metaindex', meta_h), ('index', index_h)):
    for key, val in entries(data[off:off + size]):
        h, _ = handle(val, 0)
        print('%s entry %s -> offset=%d size=%d' % (name, show(key), h[0], h[1]))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I table_index.py table.ldb
# -> file size 10820, footer at 10772
# -> magic ok
# -> metaindex handle offset=10664 size=49
# -> index handle offset=10718 size=49
# -> metaindex entry filter.leveldb.BuiltinBloomFilter2 -> offset=10506 size=153
# -> index entry key039 -> offset=0 size=4194
# -> index entry key079 -> offset=4199 size=4194
# -> index entry l -> offset=8398 size=2103
```

</details>

Handle của metaindex và index khớp hai cặp `Append(49)` ở trên. Entry metaindex trỏ tới filter block `(10506, 153)`. Ba entry index khớp ba data block, và key `l` của block cuối là `FindShortSuccessor("key099")`. Size trong handle không gồm 5 byte trailer.

Các phép tính ở trên:

```bash
python3 -c '
print("block key000..key039:", 3*109 + 34*104 + 3*105, "+", 3*4, "+", 4, "=", 3*109 + 34*104 + 3*105 + 3*4 + 4)
print("estimate after Add #38:", 3*109 + 33*104 + 3*105 + 3*4 + 4)
print("block key080..key099:", 2*109 + 17*104 + 1*105, "+", 2*4, "+", 4, "=", 2*109 + 17*104 + 105 + 2*4 + 4)
print("filter: 40 keys", (40*10 + 7)//8 + 1, ", 20 keys", (20*10 + 7)//8 + 1, ", block", 51 + 51 + 26 + 5*4 + 4 + 1)
print("metaindex:", len("filter.leveldb.BuiltinBloomFilter2"), "byte key, block", 3 + 34 + 2 + 2 + 4 + 4)
print("index:", (3+6+1+2) + (3+6+2+2) + (3+1+2+2) + 3*4 + 4, "; footer:", 2*20 + 8)
print("written by Finish:", 2103+5, "+", 153+5, "+", 49+5, "+", 49+5, "+", 48, "=", 2108 + 158 + 54 + 54 + 48)
print("FileSize before Finish + Finish:", 8398, "+", 2422, "=", 8398 + 2422)
print("left in the 64 KiB buffer after Finish:", 10820 - 10506, "=", 153+5, "+", 49+5, "+", 49+5, "+", 48)
print("fail run FileSize:", 4194 + 5)
'
# -> block key000..key039: 4178 + 12 + 4 = 4194
# -> estimate after Add #38: 4090
# -> block key080..key099: 2091 + 8 + 4 = 2103
# -> filter: 40 keys 51 , 20 keys 26 , block 153
# -> metaindex: 34 byte key, block 49
# -> index: 49 ; footer: 48
# -> written by Finish: 2108 + 158 + 54 + 54 + 48 = 2422
# -> FileSize before Finish + Finish: 8398 + 2422 = 10820
# -> left in the 64 KiB buffer after Finish: 314 = 158 + 54 + 54 + 48
# -> fail run FileSize: 4199
```

Hai dòng đầu dựng lại cỡ block 0 và ước lượng sau `Add #38` từ cỡ entry. Entry ở restart point dài 3 + 6 + 100 = 109 byte. Entry thường chung 5 byte với key trước, dài 104 byte. `key010`, `key020`, `key030` chỉ chung 4 byte, nên dài 105 byte. Filter 40 key dài 51 byte theo công thức ở mục 7.2.

> **Trước `Finish`, `FileSize()` thiếu cả block đang dựng lẫn mọi vùng cuối file.** Ở lab trên phần thiếu là 2422 byte trên 10820. Compaction đóng file output khi `FileSize()` đạt `max_file_size` sau một lần `Add` ([`db/db_impl.cc` dòng 1003-1010](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1003-L1010)), rồi `Finish` mới ghi index, filter và footer. Vì vậy file output dài hơn ngưỡng, như [lsm.md mục 7.3](../../lsm/lsm.md#73-cắt-file-output) đo.

Ca lỗi dưới đây chạy lại chương trình với tham số `fail`. Lần `Append` thứ 3, tức nội dung data block 1 ở `Add #79`, trả `IOError` và không ghi gì xuống file.

<details>
<summary>Output</summary>

```bash
./builder_trace fail && stat -c %s table.ldb
# -> Add #0..#38: no file call, FileSize() = 0
# -> Add #39 key039
# ->   file Append(4194), bytes appended 4194
# ->   file Append(5), bytes appended 4199
# ->   file Flush
# ->   status() = OK
# ->   FileSize() = 4199, on disk 4199
# -> Add #40..#78: no file call, FileSize() = 4199
# -> Add #79 key079
# ->   file Append(4194) -> injected error
# ->   status() = IO error: table.ldb: injected
# -> Add #80..#99: no file call, FileSize() = 4199
# -> before Finish: NumEntries() = 80, FileSize() = 4199, on disk 4199
# -> Finish
# -> Finish() = IO error: table.ldb: injected, FileSize() = 4199, on disk 4199
# -> 4199
```

</details>

Đọc output:

- **`file Append(4194) -> injected error`:** `WriteRawBlock` lưu lỗi vào `status`, bỏ qua trailer và không cộng `offset`. `Flush` thấy `!ok()` nên không bật `pending_index_entry` và không gọi `file->Flush()`.
- **`FileSize() = 4199` từ `Add #79` trở đi:** chỉ block 0 đã ghi thành công.
- **`NumEntries() = 80`:** `Add #80` tới `Add #99` trả về ở `if (!ok()) return;` trước khi tăng `num_entries`. `Add #79` đã được đếm vì lỗi xảy ra trong `Flush`, sau bước tăng. Comment của `NumEntries` nói "Number of calls to Add() so far", nhưng sau lỗi con số này nhỏ hơn số lần gọi.
- **`Finish` không có lời gọi file nào** và trả đúng lỗi đã lưu. File còn 4199 byte. `BuildTable` gặp lỗi thì xoá file ([`db/builder.cc` dòng 74-78](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L74-L78)). Chương trình lab không xoá, để in được cỡ.

Phép tính 4199 = 4194 + 5 là dòng cuối của khối tính ở trên.

Lần flush memtable ghi mọi entry mà iterator của memtable trả về, kể cả bản cũ và bản xoá ([`db/builder.cc` dòng 34-37](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L34-L37)). Bản cũ và bản xoá chỉ bị bỏ ở compaction ([lsm.md mục 7.2](../../lsm/lsm.md#72-bỏ-bản-cũ-và-bản-xoá)). Chương trình dưới đây ghi `k` hai lần, giữ một snapshot, xoá `k`, ghi `j`, rồi flush memtable. Sau đó nó đọc `k` không snapshot và với snapshot, và in data block của table.

<details>
<summary>Code</summary>

```cpp
// flush_entries.cpp: write two versions of "k", delete it, write "j", then
// flush the memtable into one table and read it back.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include flush_entries.cpp leveldb-1.23/build/libleveldb.a -o flush_entries && ./flush_entries
#include <cstdio>
#include <string>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/options.h"

static void get(leveldb::DB* db, const leveldb::ReadOptions& ro,
                const char* what) {
  std::string v;
  leveldb::Status s = db->Get(ro, "k", &v);
  std::printf("Get(\"k\") %s: [%s]%s\n", what, s.ToString().c_str(),
              s.ok() ? (" value=" + v).c_str() : "");
}

int main() {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;  // no filter_policy
  leveldb::DestroyDB("db", opt);
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  leveldb::WriteOptions wo;
  db->Put(wo, "k", "v1");                         // sequence 1
  db->Put(wo, "k", "v2");                         // sequence 2
  const leveldb::Snapshot* snap = db->GetSnapshot();  // sees sequence <= 2
  db->Delete(wo, "k");                            // sequence 3
  db->Put(wo, "j", "x");                          // sequence 4

  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("TEST_CompactMemTable: %s\n", s.ToString().c_str());
  std::string prop;
  db->GetProperty("leveldb.sstables", &prop);
  std::printf("%s", prop.c_str());

  leveldb::ReadOptions ro;
  get(db, ro, "latest");
  ro.snapshot = snap;
  get(db, ro, "at snapshot 2");
  db->ReleaseSnapshot(snap);
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include flush_entries.cpp leveldb-1.23/build/libleveldb.a -o flush_entries
./flush_entries && ls db
# -> TEST_CompactMemTable: OK
# -> --- level 0 ---
# -> --- level 1 ---
# -> --- level 2 ---
# ->  5:151['j' @ 4 : 1 .. 'k' @ 1 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
# -> Get("k") latest: [NotFound: ]
# -> Get("k") at snapshot 2: [OK] value=v2
# -> 000004.log
# -> 000005.ldb
# -> CURRENT
# -> LOCK
# -> LOG
# -> MANIFEST-000002
leveldb-1.23/build/leveldbutil dump db/000005.ldb
# -> 'j' @ 4 : val => 'x'
# -> 'k' @ 3 : del => ''
# -> 'k' @ 2 : val => 'v2'
# -> 'k' @ 1 : val => 'v1'
python3 -I table_index.py db/000005.ldb
# -> file size 151, footer at 103
# -> magic ok
# -> metaindex handle offset=63 size=8
# -> index handle offset=76 size=22
# -> index entry k\x01\x01\x00\x00\x00\x00\x00\x00 -> offset=0 size=58
xxd -g1 -l 63 db/000005.ldb
# -> 00000000: 00 09 01 6a 01 04 00 00 00 00 00 00 78 00 09 00  ...j........x...
# -> 00000010: 6b 00 03 00 00 00 00 00 00 01 08 02 01 02 00 00  k...............
# -> 00000020: 00 00 00 00 76 32 02 07 02 01 00 00 00 00 00 00  ....v2..........
# -> 00000030: 76 31 00 00 00 00 01 00 00 00 00 45 b6 49 55     v1.........E.IU
```

</details>

Đọc output:

- **`5:151['j' @ 4 : 1 .. 'k' @ 1 : 1]`:** table số 5, 151 byte. Key nhỏ nhất và lớn nhất ghi dạng `'user key' @ sequence : type`.
- **`Get("k") latest: [NotFound: ]`:** entry mới nhất của `k` là bản xoá, sequence 3.
- **`Get("k") at snapshot 2: [OK] value=v2`:** với snapshot, `Get` chỉ xét sequence nhỏ hơn hay bằng 2, và đọc `v2` từ chính table vừa flush. `BuildTable` không biết snapshot nào đang mở, nên nó không được bỏ bản cũ.
- **Bốn dòng `leveldbutil dump`:** đủ bốn lần ghi, theo thứ tự `j@4`, `k@3`, `k@2`, `k@1`: user key tăng dần, cùng user key thì sequence giảm dần ([storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key)). Bản xoá có value rỗng.
- **`metaindex handle offset=63 size=8`:** không có filter, nhưng metaindex rỗng 8 byte vẫn được ghi.
- **`index entry k\x01\x01...`:** key index là nguyên internal key `k@1`. Successor của `k` là `l`, không ngắn hơn `k`, nên `InternalKeyComparator` giữ key cũ kèm tag thật (mục 6).

Bảng dưới chú thích 63 byte `xxd` in ra: data block 58 byte và trailer 5 byte. Tag là `(sequence << 8) | type`, ghi fixed64 little-endian, nên byte đầu của tag là byte type.

<div align="center">

| Offset | Byte | Trường | Giá trị |
|---:|:---|:---|:---|
| 0 | `00 09 01` | shared, non_shared, value_length | 0, 9, 1 |
| 3 | `6a` `01 04 00 00 00 00 00 00` | Key `j`, tag | sequence 4, type 1 |
| 12 | `78` | Value | `x` |
| 13 | `00 09 00` | shared, non_shared, value_length | 0, 9, 0: value rỗng của bản xoá |
| 16 | `6b` `00 03 00 00 00 00 00 00` | Key `k`, tag | sequence 3, type 0 (xoá) |
| 25 | `01 08 02` | shared, non_shared, value_length | 1 (`k`), 8, 2 |
| 28 | `01 02 00 00 00 00 00 00` | Cả 8 byte tag là phần mới | sequence 2, type 1 |
| 36 | `76 32` | Value | `v2` |
| 38 | `02 07 02` | shared, non_shared, value_length | 2 (`k` và byte type `01`), 7, 2 |
| 41 | `01 00 00 00 00 00 00` | 7 byte cuối của tag | tag đủ `01 01 00 ...`: sequence 1, type 1 |
| 48 | `76 31` | Value | `v1` |
| 50 | `00 00 00 00` `01 00 00 00` | Mảng restart, `num_restarts` | `[0]`, 1 |
| 58 | `00` `45 b6 49 55` | Trailer | type 0, CRC có mask `0x5549b645` |

</div>

Bản xoá `k@3` và bản `k@2` chỉ chung 1 byte, vì byte type khác nhau (`00` và `01`). `k@2` và `k@1` chung 2 byte: `k` và byte type `01`. Đây là cách nén prefix của mục 4.1, áp lên internal key.

Script dưới đây tính lại CRC32C có mask của data block, không dùng code LevelDB. Nó tính CRC trên 58 byte block và byte type, rồi mask như mục 5.2.

<details>
<summary>Code</summary>

```python
# crc_block.py: masked CRC32C of the data block of db/000005.ldb.
# Run: python3 -I crc_block.py
import struct

def crc32c(data):
    crc = 0xffffffff
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82f63b78 if crc & 1 else 0)
    return crc ^ 0xffffffff

d = open('db/000005.ldb', 'rb').read()
c = crc32c(d[0:59])  # 58 bytes of block + type byte
m = (((c >> 15) | (c << 17)) + 0xa282ead8) & 0xffffffff
print('crc32c %08x, masked %08x, in file %08x' % (c, m, struct.unpack_from('<I', d, 59)[0]))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I crc_block.py
# -> crc32c 65b6d963, masked 5549b645, in file 5549b645
```

</details>

Giá trị tính lại bằng 4 byte trong file ở offset 59, `45 b6 49 55` đọc little-endian, nên block và trailer khớp nhau.

Các phép tính ở trên:

```bash
python3 -c '
print("tags (seq << 8 | type):", hex(4 << 8 | 1), hex(3 << 8 | 0), hex(2 << 8 | 1), hex(1 << 8 | 1))
print("entries:", 3+9+1, 3+9+0, 3+8+2, 3+7+2, "sum", 13+12+13+12, "+ 4 + 4 =", 50 + 8)
print("index block:", 3+9+2, "+ 4 + 4 =", 14 + 8)
print("table:", 58+5, "+", 8+5, "+", 22+5, "+", 48, "=", 63+13+27+48, "; offsets", 63, 63+13, 63+13+27)
'
# -> tags (seq << 8 | type): 0x401 0x300 0x201 0x101
# -> entries: 13 12 13 12 sum 50 + 4 + 4 = 58
# -> index block: 14 + 4 + 4 = 22
# -> table: 63 + 13 + 27 + 48 = 151 ; offsets 63 76 103
```

Điều kiện "key tăng dần" của `Add` chỉ được kiểm bằng `assert`, nên chỉ bản Debug kiểm. Chương trình dưới đây đưa cho `TableBuilder` key không tăng dần theo ba cách: `b`, `a`, `c`; `a` hai lần; và 120 key giảm dần `k119` tới `k000`, value 100 byte, đủ 3 data block. Sau đó nó đọc lại bằng `Table::Open` và `Table::NewIterator`, duyệt tuần tự và `Seek` từng key. Mỗi `Seek` dùng một iterator mới.

<details>
<summary>Code</summary>

```cpp
// out_of_order.cpp: give TableBuilder keys that are not increasing, then
// read the table back with Table::Open. Modes: bac (b, a, c), aa (a, a),
// multi (k119 down to k000, value 100 bytes, several 4 KiB blocks).
// Build and run (one line), release library:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include out_of_order.cpp leveldb-1.23/build/libleveldb.a -o out_of_order && ./out_of_order bac
// Debug library (asserts on): -I leveldb-1.23 -I leveldb-1.23/include
//   -I dbg/include, dbg/libleveldb.a and -o out_of_order_dbg
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "leveldb/env.h"
#include "leveldb/iterator.h"
#include "leveldb/options.h"
#include "leveldb/table.h"
#include "leveldb/table_builder.h"

using leveldb::Status;

static std::string seek(leveldb::Table* t, const std::string& target) {
  leveldb::Iterator* it = t->NewIterator(leveldb::ReadOptions());
  it->Seek(target);
  std::string r = it->Valid() ? it->key().ToString() : "(end)";
  delete it;
  return r;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep output before abort()
  const std::string mode = argc > 1 ? argv[1] : "bac";
  std::vector<std::string> keys;
  std::string value;
  if (mode == "bac") {
    keys = {"b", "a", "c"};
    value = "v";
  } else if (mode == "aa") {
    keys = {"a", "a"};
    value = "v";
  } else {
    char k[8];
    for (int i = 119; i >= 0; i--) {
      std::snprintf(k, sizeof(k), "k%03d", i);
      keys.push_back(k);
    }
    value.assign(100, 'v');
  }

  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;  // no filter_policy
  leveldb::Env* env = leveldb::Env::Default();
  const std::string fname = mode + ".ldb";
  leveldb::WritableFile* wf = nullptr;
  Status s = env->NewWritableFile(fname, &wf);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  leveldb::TableBuilder builder(opt, wf);
  for (const std::string& k : keys) {
    if (keys.size() < 10) std::printf("Add(\"%s\")\n", k.c_str());
    builder.Add(k, value);
  }
  s = builder.Finish();
  std::printf("Finish() = %s, NumEntries() = %llu, FileSize() = %llu\n",
              s.ToString().c_str(), (unsigned long long)builder.NumEntries(),
              (unsigned long long)builder.FileSize());
  if (s.ok()) s = wf->Close();
  delete wf;

  uint64_t size = 0;
  env->GetFileSize(fname, &size);
  leveldb::RandomAccessFile* rf = nullptr;
  env->NewRandomAccessFile(fname, &rf);
  leveldb::Table* table = nullptr;
  s = leveldb::Table::Open(opt, rf, size, &table);
  std::printf("Table::Open = %s\n", s.ToString().c_str());
  if (!s.ok()) return 1;

  leveldb::Iterator* it = table->NewIterator(leveldb::ReadOptions());
  std::string order;
  int n = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next(), n++) {
    if (keys.size() < 10) order += " " + it->key().ToString();
  }
  std::printf("iterator: %d keys%s, status %s\n", n, order.c_str(),
              it->status().ToString().c_str());
  delete it;

  if (keys.size() < 10) {
    for (const char* k : {"a", "b", "c"}) {
      std::printf("Seek(\"%s\") -> %s\n", k, seek(table, k).c_str());
    }
  } else {
    // One line per run of consecutive targets with the same result.
    int found = 0;
    std::string run_first, run_last, run_result;
    auto flush_run = [&]() {
      if (!run_first.empty())
        std::printf("Seek(%s..%s) -> %s\n", run_first.c_str(),
                    run_last.c_str(), run_result.c_str());
    };
    char k[8];
    for (int i = 0; i < 120; i++) {
      std::snprintf(k, sizeof(k), "k%03d", i);
      std::string r = seek(table, k);
      if (r == k) {
        found++;
        r = "itself";
      }
      if (r != run_result) {
        flush_run();
        run_first = k;
        run_result = r;
      }
      run_last = k;
    }
    flush_run();
    std::printf("found by Seek: %d of 120\n", found);
  }
  delete table;
  delete rf;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include out_of_order.cpp leveldb-1.23/build/libleveldb.a -o out_of_order
for m in bac aa multi; do ./out_of_order $m; done
# -> Add("b")
# -> Add("a")
# -> Add("c")
# -> Finish() = OK, NumEntries() = 3, FileSize() = 108
# -> Table::Open = OK
# -> iterator: 3 keys b a c, status OK
# -> Seek("a") -> b
# -> Seek("b") -> b
# -> Seek("c") -> c
# -> Add("a")
# -> Add("a")
# -> Finish() = OK, NumEntries() = 2, FileSize() = 102
# -> Table::Open = OK
# -> iterator: 2 keys a a, status OK
# -> Seek("a") -> a
# -> Seek("b") -> (end)
# -> Seek("c") -> (end)
# -> Finish() = OK, NumEntries() = 120, FileSize() = 12691
# -> Table::Open = OK
# -> iterator: 120 keys, status OK
# -> Seek(k000..k040) -> k119
# -> Seek(k041..k119) -> (end)
# -> found by Seek: 0 of 120
python3 -I table_index.py bac.ldb
# -> file size 108, footer at 60
# -> magic ok
# -> metaindex handle offset=28 size=8
# -> index handle offset=41 size=14
# -> index entry d -> offset=0 size=23
python3 -I table_index.py multi.ldb
# -> file size 12691, footer at 12643
# -> magic ok
# -> metaindex handle offset=12580 size=8
# -> index handle offset=12593 size=45
# -> index entry k080 -> offset=0 size=4189
# -> index entry k040 -> offset=4194 size=4188
# -> index entry l -> offset=8387 size=4188
xxd -g1 -l 17 aa.ldb
# -> 00000000: 00 01 01 61 76 01 00 01 76 00 00 00 00 01 00 00  ...av...v.......
# -> 00000010: 00                                               .
```

</details>

Đọc output, bản Release:

- **`bac`:** `Finish`, `Table::Open` và iterator đều `OK`. Iterator ra `b a c`, đúng thứ tự ghi, vì nó chỉ giải entry tuần tự. Không bước nào kiểm thứ tự.
- **`Seek("a") -> b`:** index có một entry `d`, nên `Seek` vào block 0. Block 3 entry chỉ có một restart point, nên `Seek` quét từ entry đầu và dừng ở key đầu tiên lớn hơn hay bằng `a`, tức `b` (mục 4.3). Entry `a` nằm sau `b` nên không bao giờ được xét.
- **`aa`:** dòng `xxd` in 17 byte data block. Entry thứ hai là `01 00 01 76`: `shared` 1, `non_shared` 0 và value `v`, nên nó chung cả byte `a` với key trước và không có byte key mới nào. `Seek("a") -> a`. Trong lab này key trùng không làm `Seek` hụt, chỉ sinh hai entry cùng key.
- **`multi`:** 120 key nằm trong 3 data block. Separator của mỗi block là key cuối của block đó, vì `start > limit` nên không rút được. Index block thành `k080`, `k040`, `l`, không còn sắp xếp.
- **`Seek(k000..k040) -> k119`:** tìm nhị phân trên index dừng ở entry `k080`, vào block 0, và key đầu `k119` đã lớn hơn target.
- **`Seek(k041..k119) -> (end)`:** tìm nhị phân trên index dừng ở entry `l`, vào block 2. Mọi key của block 2 nhỏ hơn target, và index không còn entry sau `l`.
- **`found by Seek: 0 of 120`:** duyệt tuần tự thấy đủ 120 key, nhưng không `Seek` nào ra đúng key.

`DB::Get` tìm trong mỗi table bằng `Table::InternalGet` ([`db/table_cache.cc` dòng 100-112](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L100-L112)). Hàm này `Seek` trên index, `Seek` trong đúng một data block, rồi đưa entry tìm được cho callback ([`table/table.cc` dòng 214-242](https://github.com/google/leveldb/blob/1.23/table/table.cc#L214-L242)). Callback của `DB::Get` là `SaveValue`, và nó so user key của entry với key cần tìm ([`db/version_set.cc` dòng 262-275](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L262-L275)). `InternalGet` là hàm private, nên chương trình dưới đây mở nó bằng `#define private public`, như mục 10.2. Nó gọi `InternalGet` cho mọi key của ba table trên, và đếm key mà callback nhận đúng key cần tìm.

<details>
<summary>Code</summary>

```cpp
// internal_get.cpp: look up every key of a table file with
// Table::InternalGet, the lookup that DB::Get runs on one table. A key is
// found when the entry handed to the callback has the same key, as SaveValue
// compares the user key.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include internal_get.cpp leveldb-1.23/build/libleveldb.a -o internal_get && ./internal_get bac.ldb
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "leveldb/env.h"
#include "leveldb/iterator.h"
#include "leveldb/options.h"
// Table::InternalGet is private; open it up to call the table-level lookup.
#define private public
#include "leveldb/table.h"
#undef private

struct result {
  bool called = false;
  std::string key;
};

// Records the key of the entry InternalGet hands over.
static void save_key(void* arg, const leveldb::Slice& k, const leveldb::Slice&) {
  result* r = static_cast<result*>(arg);
  r->called = true;
  r->key = k.ToString();
}

int main(int argc, char** argv) {
  const std::string fname = argc > 1 ? argv[1] : "bac.ldb";
  leveldb::Options opt;  // bytewise comparator, no filter_policy
  leveldb::Env* env = leveldb::Env::Default();
  uint64_t size = 0;
  env->GetFileSize(fname, &size);
  leveldb::RandomAccessFile* rf = nullptr;
  leveldb::Status s = env->NewRandomAccessFile(fname, &rf);
  leveldb::Table* table = nullptr;
  if (s.ok()) s = leveldb::Table::Open(opt, rf, size, &table);
  if (!s.ok()) {
    std::printf("%s: %s\n", fname.c_str(), s.ToString().c_str());
    return 1;
  }

  // Every key of the file, read by a full scan, then sorted.
  std::vector<std::string> keys;
  leveldb::Iterator* it = table->NewIterator(leveldb::ReadOptions());
  for (it->SeekToFirst(); it->Valid(); it->Next()) keys.push_back(it->key().ToString());
  delete it;
  std::sort(keys.begin(), keys.end());
  std::printf("%s: %zu keys\n", fname.c_str(), keys.size());

  int found = 0;
  leveldb::Status first_error;
  std::string run_first, run_last, run_result;
  auto flush_run = [&]() {
    if (!run_first.empty())
      std::printf("InternalGet(%s..%s) -> %s\n", run_first.c_str(),
                  run_last.c_str(), run_result.c_str());
  };
  for (const std::string& k : keys) {
    result r;
    s = table->InternalGet(leveldb::ReadOptions(), k, &r, save_key);
    if (!s.ok() && first_error.ok()) first_error = s;
    std::string shown = "(none)";
    if (r.called) shown = r.key;
    if (r.called && r.key == k) found++;
    if (keys.size() < 10) {
      std::printf("InternalGet(\"%s\") -> %s\n", k.c_str(), shown.c_str());
      continue;
    }
    // One line per run of consecutive keys with the same result.
    if (shown == k) shown = "itself";
    if (shown != run_result) {
      flush_run();
      run_first = k;
      run_result = shown;
    }
    run_last = k;
  }
  flush_run();
  std::printf("found: %d of %zu, status %s\n", found, keys.size(),
              first_error.ToString().c_str());
  delete table;
  delete rf;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23/include internal_get.cpp leveldb-1.23/build/libleveldb.a -o internal_get
for f in bac aa multi; do ./internal_get $f.ldb; done
# -> bac.ldb: 3 keys
# -> InternalGet("a") -> b
# -> InternalGet("b") -> b
# -> InternalGet("c") -> c
# -> found: 2 of 3, status OK
# -> aa.ldb: 2 keys
# -> InternalGet("a") -> a
# -> InternalGet("a") -> a
# -> found: 2 of 2, status OK
# -> multi.ldb: 120 keys
# -> InternalGet(k000..k040) -> k119
# -> InternalGet(k041..k119) -> (none)
# -> found: 0 of 120, status OK
```

</details>

Đọc output:

- **`bac`, 2 trên 3:** `InternalGet("a")` nhận `b`, cùng đường với `Seek("a") -> b` ở trên. `b` và `c` được tìm thấy.
- **`aa`, 2 trên 2:** mỗi lần gọi chỉ nhận entry đầu tiên có key lớn hơn hay bằng `a`, nên entry thứ hai không bao giờ được trả qua đường này. Key trùng không làm hụt lookup.
- **`multi`, 0 trên 120:** `k000` tới `k040` nhận `k119`, còn `k041` tới `k119` không gọi callback lần nào. Đó đúng là hai dải `Seek` ở trên, vì cả hai đường dùng cùng cặp `Seek` trên index rồi `Seek` trong block.
- **`status OK`:** không lần nào báo lỗi. Hụt key không đi kèm lỗi nào.

Theo source, không đo ở lab này: `SaveValue` thấy user key khác thì giữ trạng thái "không có", và `Version::Get` đi tiếp sang file khác ([`db/version_set.cc` dòng 354-363](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L354-L363)). Hết file thì `Get` trả `NotFound`. Lab dừng ở mức `InternalGet` vì table của lab chứa user key không có tag, và `SaveValue` thật sẽ báo `Corruption` cho key như vậy.

Bản Debug của cùng chương trình dừng ngay ở lần `Add` sai thứ tự đầu tiên. Khối dưới đây link chương trình với bản Debug trong `dbg/` của mục 4.2. Bản đó build với `-fmacro-prefix-map`, nên thông báo `assert` in đường dẫn tương đối. `ulimit -c 0` tắt file core. Chương trình chạy qua `| cat` để bash không in dòng `Aborted` kèm PID, và mã thoát lấy từ `PIPESTATUS[0]`.

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I dbg/include out_of_order.cpp dbg/libleveldb.a -o out_of_order_dbg
ulimit -c 0
for m in bac aa multi; do ./out_of_order_dbg $m 2>&1 | cat; echo "exit=${PIPESTATUS[0]}"; stat -c '%n %s' $m.ldb; done
# -> Add("b")
# -> Add("a")
# -> out_of_order_dbg: leveldb-1.23/table/table_builder.cc:99: void leveldb::TableBuilder::Add(const leveldb::Slice&, const leveldb::Slice&): Assertion `r->options.comparator->Compare(key, Slice(r->last_key)) > 0' failed.
# -> exit=134
# -> bac.ldb 0
# -> Add("a")
# -> Add("a")
# -> out_of_order_dbg: leveldb-1.23/table/table_builder.cc:99: void leveldb::TableBuilder::Add(const leveldb::Slice&, const leveldb::Slice&): Assertion `r->options.comparator->Compare(key, Slice(r->last_key)) > 0' failed.
# -> exit=134
# -> aa.ldb 0
# -> out_of_order_dbg: leveldb-1.23/table/table_builder.cc:99: void leveldb::TableBuilder::Add(const leveldb::Slice&, const leveldb::Slice&): Assertion `r->options.comparator->Compare(key, Slice(r->last_key)) > 0' failed.
# -> exit=134
# -> multi.ldb 0
```

</details>

Đọc output, bản Debug:

- **Dòng `Assertion ... failed.`:** `assert` ở [`table/table_builder.cc` dòng 98-100](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L98-L100) đòi `Compare(key, last_key) > 0` từ entry thứ hai.
- **`exit=134`:** 128 + 6, process chết bởi `SIGABRT` từ `abort()`.
- **`aa`:** cùng dòng `assert`, vì điều kiện là lớn hơn hẳn, nên key trùng cũng sai.
- **`bac.ldb 0`, `aa.ldb 0`, `multi.ldb 0`:** file đã được tạo nhưng rỗng. Chưa block nào đầy nên chưa có `Append` nào xuống file.

Các phép tính ở trên:

```bash
python3 -c '
print("bac data block:", 3*(3+1+1), "+ 4 + 4 =", 15 + 8, "; index:", 3+1+2, "+ 4 + 4 =", 6 + 8)
print("bac table:", 23+5, "+", 8+5, "+", 14+5, "+", 48, "=", 28+13+19+48)
print("aa data block:", (3+1+1) + (3+0+1), "+ 4 + 4 =", 9 + 8, "; table", 17+5 + 13 + 19 + 48)
print("multi index:", (3+4+1+2) + (3+4+2+2) + (3+1+2+2), "+", 3*4, "+ 4 =", 29 + 12 + 4)
print("multi table:", 4189+5, "+", 4188+5, "+", 4188+5, "+", 8+5, "+", 45+5, "+", 48, "=", 4194+4193+4193+13+50+48)
print("multi Seek runs:", 41, "+", 79, "=", 41 + 79)
print("exit 134 = 128 +", 134 - 128, "(SIGABRT)")
'
# -> bac data block: 15 + 4 + 4 = 23 ; index: 6 + 4 + 4 = 14
# -> bac table: 28 + 13 + 19 + 48 = 108
# -> aa data block: 9 + 4 + 4 = 17 ; table 102
# -> multi index: 29 + 12 + 4 = 45
# -> multi table: 4194 + 4193 + 4193 + 13 + 50 + 48 = 12691
# -> multi Seek runs: 41 + 79 = 120
# -> exit 134 = 128 + 6 (SIGABRT)
```

> **Bản Release ghi ra table sai thứ tự mà không báo lỗi gì, và table đó không tìm được key bằng `Seek`.** Người gọi `TableBuilder` trực tiếp phải tự bảo đảm key tăng dần, theo đúng comparator dùng lúc đọc. `BuildTable` và compaction bảo đảm điều này vì chúng lấy key từ iterator đã sắp.

## 10. Đọc một table

> **Đọc một table có hai pha: mở một lần, rồi tra nhiều lần.** Mở table đọc footer, index block, và thêm metaindex, filter block khi có `filter_policy`. Các block này ở lại trong bộ nhớ tới khi table bị đóng. Sau đó mỗi lần tra một key đọc thêm nhiều nhất một data block. Table cache giữ các table đang mở, block cache giữ data block đã đọc ra heap.

API đọc nằm ở [`include/leveldb/table.h` dòng 26-80](https://github.com/google/leveldb/blob/1.23/include/leveldb/table.h#L26-L80). `Table::Open` mở table trên một `RandomAccessFile` có sẵn, `NewIterator` trả iterator duyệt cả table. `InternalGet` tra một key. Hàm này là private, và chỉ `TableCache` gọi được vì nó là friend ([dòng 61-74](https://github.com/google/leveldb/blob/1.23/include/leveldb/table.h#L61-L74)). `Open` không nhận quyền sở hữu file: người gọi phải giữ file sống chừng nào còn dùng `Table` ([dòng 35-39](https://github.com/google/leveldb/blob/1.23/include/leveldb/table.h#L35-L39)). Trong database, table cache giữ cả hai trong cùng một entry (mục 10.3).

Các chương trình C++ của mục này đếm lời gọi file theo cùng một cách. Mỗi chương trình bọc `Env::Default()` trong một `EnvWrapper`. Với file tên kết thúc bằng `.ldb`, wrapper in hay đếm lời gọi `NewRandomAccessFile` và `Read(offset, n)`, tuỳ chương trình. Chương trình ở mục 10.4 còn in các lần ghi file `.ldb`. File log và MANIFEST không bị đếm. Các chương trình kế thừa lớp của LevelDB và include header nội bộ, nên build thêm `-fno-rtti -DNDEBUG`.

Chế độ mmap và pread là hai cách `NewRandomAccessFile` của Env POSIX mở file, như ở mục 3. Hai cách khác nhau ở chỗ byte đọc ra nằm đâu. Bản mmap của `Read` chỉ trả con trỏ vào vùng đã map, không chép byte nào và không gọi syscall ([`util/env_posix.cc` dòng 231-240](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L231-L240)). Bản pread đọc vào buffer `scratch` do người gọi cấp ([dòng 171-196](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L171-L196)). Offset và độ dài của mỗi `Read` không phụ thuộc chế độ, nhưng việc block có vào block cache hay không thì phụ thuộc (mục 10.3). `SetReadOnlyMMapLimit` là hàm private, nên chương trình nào chọn pread cũng include header của nó trong `#define private public`.

### 10.1. Mở table

> **`Table::Open` đọc footer, index block, và metaindex với filter block khi có `filter_policy`, nhưng không đọc data block nào.** Database chỉ mở table ở lần đầu một thao tác cần nó. Riêng flush mở table vừa ghi ngay, để kiểm table dùng được.

`Table::Open` ([`table/table.cc` dòng 38-80](https://github.com/google/leveldb/blob/1.23/table/table.cc#L38-L80)) chạy năm bước. Mục 3 đã chạy các ca lỗi của hai bước đầu.

1. File ngắn hơn 48 byte thì trả `Corruption: file is too short to be an sstable` ([dòng 41-43](https://github.com/google/leveldb/blob/1.23/table/table.cc#L41-L43)).
2. Đọc 48 byte cuối file và giải footer ([dòng 45-53](https://github.com/google/leveldb/blob/1.23/table/table.cc#L45-L53)). Magic sai thì trả `Corruption: not an sstable (bad magic number)` ([`table/format.cc` dòng 42-50](https://github.com/google/leveldb/blob/1.23/table/format.cc#L42-L50)).
3. Đọc index block bằng `ReadBlock`. CRC của nó chỉ được kiểm khi bật `paranoid_checks` ([dòng 55-61](https://github.com/google/leveldb/blob/1.23/table/table.cc#L55-L61)).
4. Tạo `Table::Rep` giữ options, file, handle của metaindex và index block ([dòng 63-75](https://github.com/google/leveldb/blob/1.23/table/table.cc#L63-L75)). Nếu có block cache, table lấy một `cache_id` mới bằng `NewId()`, dùng trong khoá của block cache (mục 10.3).
5. `ReadMeta` đọc metaindex rồi filter block, chỉ khi có `filter_policy` ([dòng 76](https://github.com/google/leveldb/blob/1.23/table/table.cc#L76), mục 8). Lỗi ở bước này không làm `Open` thất bại: table chạy tiếp mà không có filter.

`Open` không đọc data block nào. Index block và filter nằm trong `Table::Rep` tới khi `Table` bị xoá, không đi qua block cache.

Trong database, table được mở qua `TableCache::FindTable` ([`db/table_cache.cc` dòng 41-76](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L41-L76)):

- Tra table cache bằng khoá là số file. Trúng thì dùng table đã mở.
- Trượt thì mở `<số>.ldb`, lỗi thì thử tên cũ `<số>.sst` ([dòng 52-58](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L52-L58)). Sau đó gọi `Table::Open` với cỡ file mà version ghi, không phải cỡ file trên đĩa ([dòng 59-61](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L59-L61), [`db/version_set.cc` dòng 354-356](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L354-L356)). File ngắn hơn cỡ đó thì bản mmap của `Read` trả `Invalid argument` (ca `db_cut` ở mục 3).
- `Open` lỗi thì bỏ file object, và lỗi không được cache ([dòng 63-67](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L63-L67)). Lần đọc sau thử mở lại từ đầu.
- `Open` thành công thì chèn cặp file và `Table` vào table cache ([dòng 68-73](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L68-L73)).

Table được mở ở lần đầu một thao tác cần nó. Flush tạo thao tác đó ngay: `BuildTable` mở table vừa ghi qua table cache, kèm comment "Verify that the table is usable" ([`db/builder.cc` dòng 60-66](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L60-L66)). Sau khi mở lại database, table chỉ được mở khi `Get`, iterator hay compaction đầu tiên cần đọc nó.

Chương trình dưới đây ghi 100 key `key000` tới `key099`, value 100 byte, không nén, rồi flush một lần bằng `TEST_CompactMemTable`. Nó in mọi `NewRandomAccessFile` và `Read` trên file `.ldb`, kèm tên vùng mà `Read` trúng. Bản đồ vùng dựng từ footer và index block của chính file, in ở cuối. Chương trình `Get("key050")` một lần trước khi đóng database, rồi mở lại và `Get` hai lần. Ca lỗi đảo mọi bit của byte cuối file, tức byte cuối của magic, khi database đang đóng. Sau đó chương trình mở lại database và `Get` hai lần. Ba lần chạy đổi hai đầu vào: có hay không Bloom filter 10 bit mỗi key, và mmap hay pread.

<details>
<summary>Code</summary>

```cpp
// Log every RandomAccessFile call on .ldb files while a database flushes
// one table, serves Get, is reopened and serves Get again.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include open_reads.cpp
//     leveldb-1.23/build/libleveldb.a -o open_reads
//   ./open_reads nofilter mmap; ./open_reads filter mmap; ./open_reads filter pread
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "table/block.h"
#include "table/format.h"
// SetReadOnlyMMapLimit is private; open it up to switch reads to pread.
#define private public
#include "util/env_posix_test_helper.h"
#undef private

using namespace leveldb;

struct region {
  uint64_t off, size;
  std::string name;
};
static std::vector<region> regions;
static uint64_t ldb_size = 0;

static std::string name_of(uint64_t off, size_t n) {
  for (const region& r : regions)
    if (r.off == off) {
      if (r.name == "footer" && n == 48) return "footer";
      if (r.name != "footer" && n == r.size + 5) return r.name + " (+5 trailer)";
    }
  return "?";
}

static bool show = true;
static std::vector<std::pair<uint64_t, size_t>> reads;
static void map_regions(const std::string& fname);

class log_file : public RandomAccessFile {
 public:
  explicit log_file(RandomAccessFile* f) : base_(f) {}
  Status Read(uint64_t off, size_t n, Slice* res, char* scratch) const override {
    reads.push_back({off, n});
    if (show)
      std::printf("  Read(off=%5llu, n=%5zu)  %s\n", (unsigned long long)off, n,
                  name_of(off, n).c_str());
    return base_->Read(off, n, res, scratch);
  }

 private:
  std::unique_ptr<RandomAccessFile> base_;
};

class log_env : public EnvWrapper {
 public:
  log_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f, RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0) {
      if (show) std::printf("  NewRandomAccessFile(%s)\n", f.c_str());
      if (regions.empty()) map_regions(f);
      *r = new log_file(*r);
    }
    return s;
  }
};

// Build the region map of the table from its own footer and index block.
static void map_regions(const std::string& fname) {
  Env::Default()->GetFileSize(fname, &ldb_size);
  std::string all(ldb_size, '\0');
  FILE* fp = std::fopen(fname.c_str(), "rb");
  size_t got = std::fread(&all[0], 1, ldb_size, fp);
  std::fclose(fp);
  if (got != ldb_size) return;
  Slice in(all.data() + ldb_size - 48, 48);
  Footer footer;
  footer.DecodeFrom(&in);
  BlockContents bc;
  bc.data = Slice(all.data() + footer.index_handle().offset(),
                  footer.index_handle().size());
  bc.cachable = bc.heap_allocated = false;
  Block index(bc);
  Iterator* it = index.NewIterator(BytewiseComparator());
  int i = 0;
  uint64_t data_end = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next(), i++) {
    BlockHandle h;
    Slice v = it->value();
    h.DecodeFrom(&v);
    regions.push_back({h.offset(), h.size(), "data#" + std::to_string(i)});
    data_end = h.offset() + h.size() + 5;
  }
  delete it;
  uint64_t meta_off = footer.metaindex_handle().offset();
  if (data_end < meta_off)
    regions.push_back({data_end, meta_off - data_end - 5, "filter"});
  regions.push_back({meta_off, footer.metaindex_handle().size(), "metaindex"});
  regions.push_back({footer.index_handle().offset(), footer.index_handle().size(), "index"});
  regions.push_back({ldb_size - 48, 48, "footer"});
}

static void get(DB* db, const char* k) {
  std::string v;
  reads.clear();
  Status s = db->Get(ReadOptions(), k, &v);
  std::printf("  -> Get(%s): %s, value %zu bytes, %zu Read calls\n", k,
              s.ToString().c_str(), v.size(), reads.size());
}

int main(int argc, char** argv) {
  bool filter = argc > 1 && std::strcmp(argv[1], "filter") == 0;
  bool pread_mode = argc > 2 && std::strcmp(argv[2], "pread") == 0;
  if (pread_mode) EnvPosixTestHelper::SetReadOnlyMMapLimit(0);
  std::printf("mode: %s, filter: %s\n", pread_mode ? "pread" : "mmap",
              filter ? "bloom(10)" : "none");
  static log_env env;
  Options o;
  o.env = &env;
  o.create_if_missing = true;
  o.compression = kNoCompression;
  const FilterPolicy* fp = filter ? NewBloomFilterPolicy(10) : nullptr;
  o.filter_policy = fp;
  DestroyDB("db", o);
  DB* db;
  DB::Open(o, "db", &db);
  for (int i = 0; i < 100; i++) {
    char k[16];
    std::snprintf(k, sizeof(k), "key%03d", i);
    db->Put(WriteOptions(), k, std::string(100, 'a' + i % 26));
  }
  std::printf("== flush (BuildTable)\n");
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  std::string files, line, level;
  db->GetProperty("leveldb.sstables", &files);
  for (char c : files) {
    if (c != '\n') { line += c; continue; }
    if (line.compare(0, 3, "---") == 0)
      level = line.substr(4, 7);
    else
      std::printf("  sstables: %s:%s\n", level.c_str(), line.c_str());
    line.clear();
  }
  std::printf("== Get without reopen\n");
  get(db, "key050");
  delete db;
  std::printf("== reopen\n");
  reads.clear();
  DB::Open(o, "db", &db);
  std::printf("  -> %zu Read calls during DB::Open\n", reads.size());
  std::printf("== Get #1 after reopen\n");
  get(db, "key050");
  std::printf("== Get #2 after reopen\n");
  get(db, "key050");
  delete db;

  // Error case: flip the last magic byte while the database is closed.
  std::string ldb = "db/000005.ldb";
  FILE* f = std::fopen(ldb.c_str(), "r+b");
  std::fseek(f, -1, SEEK_END);
  int last = std::fgetc(f);
  std::fseek(f, -1, SEEK_END);
  std::fputc(last ^ 0xff, f);
  std::fclose(f);
  std::printf("== magic byte flipped, reopen\n");
  Status s = DB::Open(o, "db", &db);
  std::printf("  -> DB::Open: %s\n", s.ToString().c_str());
  std::printf("== Get #1 after flip\n");
  get(db, "key050");
  std::printf("== Get #2 after flip\n");
  get(db, "key050");
  delete db;

  std::printf("== region map: file %llu bytes\n", (unsigned long long)ldb_size);
  for (const region& r : regions)
    std::printf("  %-9s off=%5llu size=%5llu\n", r.name.c_str(),
                (unsigned long long)r.off, (unsigned long long)r.size);
  delete fp;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include open_reads.cpp leveldb-1.23/build/libleveldb.a -o open_reads
./open_reads nofilter mmap
# -> mode: mmap, filter: none
# -> == flush (BuildTable)
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11398, n=   48)  footer
# ->   Read(off=11320, n=   78)  index (+5 trailer)
# ->   sstables: level 2: 5:11446['key000' @ 1 : 1 .. 'key099' @ 100 : 1]
# -> == Get without reopen
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 1 Read calls
# -> == reopen
# ->   -> 0 Read calls during DB::Open
# -> == Get #1 after reopen
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11398, n=   48)  footer
# ->   Read(off=11320, n=   78)  index (+5 trailer)
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 3 Read calls
# -> == Get #2 after reopen
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 1 Read calls
# -> == magic byte flipped, reopen
# ->   -> DB::Open: OK
# -> == Get #1 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11398, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == Get #2 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11398, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == region map: file 11446 bytes
# ->   data#0    off=    0 size= 4178
# ->   data#1    off= 4183 size= 4179
# ->   data#2    off= 8367 size= 2935
# ->   metaindex off=11307 size=    8
# ->   index     off=11320 size=   73
# ->   footer    off=11398 size=   48
./open_reads filter mmap
# -> mode: mmap, filter: bloom(10)
# -> == flush (BuildTable)
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   Read(off=11521, n=   78)  index (+5 trailer)
# ->   Read(off=11467, n=   54)  metaindex (+5 trailer)
# ->   Read(off=11307, n=  160)  filter (+5 trailer)
# ->   sstables: level 2: 5:11647['key000' @ 1 : 1 .. 'key099' @ 100 : 1]
# -> == Get without reopen
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 1 Read calls
# -> == reopen
# ->   -> 0 Read calls during DB::Open
# -> == Get #1 after reopen
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   Read(off=11521, n=   78)  index (+5 trailer)
# ->   Read(off=11467, n=   54)  metaindex (+5 trailer)
# ->   Read(off=11307, n=  160)  filter (+5 trailer)
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 5 Read calls
# -> == Get #2 after reopen
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 1 Read calls
# -> == magic byte flipped, reopen
# ->   -> DB::Open: OK
# -> == Get #1 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == Get #2 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == region map: file 11647 bytes
# ->   data#0    off=    0 size= 4178
# ->   data#1    off= 4183 size= 4179
# ->   data#2    off= 8367 size= 2935
# ->   filter    off=11307 size=  155
# ->   metaindex off=11467 size=   49
# ->   index     off=11521 size=   73
# ->   footer    off=11599 size=   48
./open_reads filter pread
# -> mode: pread, filter: bloom(10)
# -> == flush (BuildTable)
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   Read(off=11521, n=   78)  index (+5 trailer)
# ->   Read(off=11467, n=   54)  metaindex (+5 trailer)
# ->   Read(off=11307, n=  160)  filter (+5 trailer)
# ->   sstables: level 2: 5:11647['key000' @ 1 : 1 .. 'key099' @ 100 : 1]
# -> == Get without reopen
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 1 Read calls
# -> == reopen
# ->   -> 0 Read calls during DB::Open
# -> == Get #1 after reopen
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   Read(off=11521, n=   78)  index (+5 trailer)
# ->   Read(off=11467, n=   54)  metaindex (+5 trailer)
# ->   Read(off=11307, n=  160)  filter (+5 trailer)
# ->   Read(off= 4183, n= 4184)  data#1 (+5 trailer)
# ->   -> Get(key050): OK, value 100 bytes, 5 Read calls
# -> == Get #2 after reopen
# ->   -> Get(key050): OK, value 100 bytes, 0 Read calls
# -> == magic byte flipped, reopen
# ->   -> DB::Open: OK
# -> == Get #1 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == Get #2 after flip
# ->   NewRandomAccessFile(db/000005.ldb)
# ->   Read(off=11599, n=   48)  footer
# ->   -> Get(key050): Corruption: not an sstable (bad magic number), value 0 bytes, 1 Read calls
# -> == region map: file 11647 bytes
# ->   data#0    off=    0 size= 4178
# ->   data#1    off= 4183 size= 4179
# ->   data#2    off= 8367 size= 2935
# ->   filter    off=11307 size=  155
# ->   metaindex off=11467 size=   49
# ->   index     off=11521 size=   73
# ->   footer    off=11599 size=   48
```

</details>

Đọc output:

- **`region map`:** file không filter dài 11446 byte, gồm 3 data block, metaindex rỗng 8 byte, index 73 byte và footer. File có filter dài 11647 byte, thêm filter block 155 byte, và metaindex 49 byte vì có một entry (mục 8). Mỗi vùng bắt đầu ở offset vùng trước cộng cỡ vùng trước cộng 5 byte trailer.
- **`== flush (BuildTable)`:** `NewRandomAccessFile` xảy ra ngay trong lúc flush, khi `BuildTable` kiểm table. Lần đọc đầu là footer 48 byte ở offset 11398, tức cỡ file trừ 48. Lần thứ hai là index block với `n = 73 + 5`, vì `ReadBlock` luôn đọc cả trailer ([`table/format.cc` dòng 72-75](https://github.com/google/leveldb/blob/1.23/table/format.cc#L72-L75)).
- **Hai `Read` khi không filter, bốn khi có filter:** không có `filter_policy` thì `ReadMeta` trả về ngay ([`table/table.cc` dòng 82-85](https://github.com/google/leveldb/blob/1.23/table/table.cc#L82-L85)). Có thì thêm metaindex `49 + 5` và filter `155 + 5`. Hai lần này đến sau index vì `ReadMeta` chạy sau khi index đã đọc xong.
- **`sstables: level 2: 5:11446[...]`:** table số 5, cỡ 11446 byte, key nhỏ nhất và lớn nhất ghi dạng `'user key' @ sequence : type`. Table ở level 2 vì flush đẩy nó xuống khi không chồng key ([lsm.md mục 4.2](../../lsm/lsm.md#42-chọn-level-cho-file-mới)). Level không đổi gì cho phép đọc trong table.
- **`== Get without reopen`:** 1 `Read`, đúng data#1, `n = 4179 + 5`. Table đã nằm trong table cache từ lúc flush, nên footer và index không bị đọc lại. Filter cũng đã nằm trong bộ nhớ.
- **`== reopen`:** `0 Read calls during DB::Open`, và không có `NewRandomAccessFile`. Lần mở này không đụng tới table: `DB::Open` chỉ so tên file trong thư mục với danh sách table của version ([`db/db_impl.cc` dòng 344-361](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L344-L361)).
- **`== Get #1 after reopen`:** table được mở trong chính lần `Get` này: footer, index, metaindex và filter nếu có, rồi data#1. Tổng là 3 `Read` khi không filter, 5 `Read` khi có filter. `Version::Get` gọi `TableCache::Get`, hàm này gọi `FindTable` rồi `Table::InternalGet` ([`db/table_cache.cc` dòng 100-112](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L100-L112)).
- **`== Get #2 after reopen`:** mmap lại `Read` data#1, pread không `Read` gì. Block đọc bằng pread nằm trên heap và vào block cache 8 MiB mặc định, còn block đọc qua mmap thì không (mục 10.3). Các `Read` của `Table::Open` giống hệt nhau ở hai chế độ.
- **Ca lỗi:** `DB::Open: OK`, vì mở database không đọc table. Cả hai lần `Get` đều mở file, đọc footer rồi dừng ở `Corruption: not an sstable (bad magic number)`. Lần thứ hai vẫn mở lại file và đọc lại footer, vì lỗi không được cache. Ca `db_magic` của mục 3 cũng sửa magic, nhưng chỉ `Get` một lần.

Các phép tính ở trên:

```bash
python3 -c '
print("nofilter: footer", 11446 - 48, "index n", 73 + 5, "data#1 n", 4179 + 5)
print("nofilter: data#1 off", 0 + 4178 + 5, "data#2 off", 4183 + 4179 + 5,
      "metaindex off", 8367 + 2935 + 5, "index off", 11307 + 8 + 5,
      "footer off", 11320 + 73 + 5, "end", 11398 + 48)
print("filter: footer", 11647 - 48, "index n", 73 + 5, "metaindex n", 49 + 5, "filter n", 155 + 5)
print("filter: filter off", 8367 + 2935 + 5, "metaindex off", 11307 + 155 + 5,
      "index off", 11467 + 49 + 5, "footer off", 11521 + 73 + 5, "end", 11599 + 48)
print("file size difference", 11647 - 11446, "=", (155 + 5) + (49 - 8))
'
# -> nofilter: footer 11398 index n 78 data#1 n 4184
# -> nofilter: data#1 off 4183 data#2 off 8367 metaindex off 11307 index off 11320 footer off 11398 end 11446
# -> filter: footer 11599 index n 78 metaindex n 54 filter n 160
# -> filter: filter off 11307 metaindex off 11467 index off 11521 footer off 11599 end 11647
# -> file size difference 201 = 201
```

> **Index và filter của mọi table đang mở nằm trong bộ nhớ, ngoài block cache.** Phần bộ nhớ này tăng theo số table trong table cache, không theo `block_cache`. `leveldb.approximate-memory-usage` cũng không tính nó: property này chỉ cộng block cache với memtable ([`db/db_impl.cc` dòng 1431-1438](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1431-L1438)).

### 10.2. Tra một key

> **Tra một key đọc nhiều nhất một data block: `Seek` trên index, hỏi filter, rồi `Seek` trong block.** Có filter thì key vắng chỉ tốn lần đọc đó khi filter trả nhầm "có thể có". Ở lab dưới đây, với 10 bit mỗi key, điều đó xảy ra ở khoảng 1% số lần tra.

`Table::InternalGet` ([`table/table.cc` dòng 214-242](https://github.com/google/leveldb/blob/1.23/table/table.cc#L214-L242)) tra key `k` qua bốn bước:

1. Tạo iterator trên index block và `Seek(k)` ([dòng 218-219](https://github.com/google/leveldb/blob/1.23/table/table.cc#L218-L219)). Iterator dừng ở entry đầu tiên có separator lớn hơn hay bằng `k` (mục 6). Không có entry như vậy thì hàm trả `OK` mà không đọc gì.
2. Có filter thì giải handle của entry đó và hỏi `KeyMayMatch(handle.offset(), k)` ([dòng 222-226](https://github.com/google/leveldb/blob/1.23/table/table.cc#L222-L226), mục 7). Filter trả `false` thì hàm trả `OK`, không đọc data block.
3. Còn lại thì `BlockReader` lấy data block từ block cache hay từ file ([dòng 228](https://github.com/google/leveldb/blob/1.23/table/table.cc#L228), mục 10.3), rồi `Seek(k)` trong block (mục 4.3).
4. Block iterator valid thì entry nó trỏ tới được đưa cho `handle_result` ([dòng 229-232](https://github.com/google/leveldb/blob/1.23/table/table.cc#L229-L232)). Lỗi khi đọc block, như CRC sai lúc bật `verify_checksums`, thành status trả về.

`InternalGet` không so key. Entry đưa cho `handle_result` là entry đầu tiên lớn hơn hay bằng `k`, có thể mang user key khác. Trong database, `handle_result` là `SaveValue`: hàm này so user key rồi đọc type ([`db/version_set.cc` dòng 262-275](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L262-L275), [lsm.md mục 6.1](../../lsm/lsm.md#61-get)). `Version::Get` còn chọn trước table nào được hỏi, theo key nhỏ nhất và lớn nhất ghi trong version ([dòng 281-322](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L281-L322)). Với `Get`, key nằm ngoài dải đó không bao giờ tới table.

Chương trình dưới đây đếm số `Read` của từng lần tra, trên cùng 100 key như mục 10.1, ở chế độ mmap. Phần (A) tra qua `DB::Get` trên database một table. Phần (B) dựng table bằng `TableBuilder` với user key, mở bằng `Table::Open`, rồi gọi thẳng `InternalGet`. Để gọi được hàm private này, chương trình include `leveldb/table.h` trong `#define private public`. Mỗi phần chạy không filter và có Bloom filter 10 bit mỗi key, với bốn tập key:

- 100 key có mặt, `key000` tới `key099`.
- 990 key vắng nằm trong dải: mỗi key `key000` tới `key098` nối thêm một chữ từ `a` tới `j`.
- 100 key `key100` tới `key199`, lớn hơn key cuối `key099` nhưng nhỏ hơn separator cuối `l`.
- 100 key `m000` tới `m099`, lớn hơn `l`.

<details>
<summary>Code</summary>

```cpp
// Count data block reads per Get, with and without a Bloom filter:
// (A) through DB::Get on a one-table database, (B) through
// Table::InternalGet on a table built with TableBuilder (user keys).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include get_reads.cpp
//     leveldb-1.23/build/libleveldb.a -o get_reads && ./get_reads
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

// Table::InternalGet is private; open it up to call the table-level lookup.
#define private public
#include "leveldb/table.h"
#undef private
#include "db/db_impl.h"
#include "leveldb/comparator.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "leveldb/table_builder.h"

using namespace leveldb;

static int reads = 0;

class count_file : public RandomAccessFile {
 public:
  explicit count_file(RandomAccessFile* f) : base_(f) {}
  Status Read(uint64_t off, size_t n, Slice* res, char* scratch) const override {
    reads++;
    return base_->Read(off, n, res, scratch);
  }

 private:
  std::unique_ptr<RandomAccessFile> base_;
};

class count_env : public EnvWrapper {
 public:
  count_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f, RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0)
      *r = new count_file(*r);
    return s;
  }
};

static std::string key(const char* fmt, int i, char c = 0) {
  char b[32];
  std::snprintf(b, sizeof(b), fmt, i, c);
  return b;
}

struct key_set {
  const char* name;
  std::vector<std::string> keys;
};

static std::vector<key_set> key_sets() {
  key_set present{"present key000..key099", {}};
  key_set absent{"absent key000a..key098j", {}};
  key_set past1{"past last key100..key199", {}};
  key_set past2{"past successor m000..m099", {}};
  for (int i = 0; i < 100; i++) {
    present.keys.push_back(key("key%03d", i));
    past1.keys.push_back(key("key%03d", 100 + i));
    past2.keys.push_back(key("m%03d", i));
  }
  for (int i = 0; i < 99; i++)
    for (char c = 'a'; c <= 'j'; c++) absent.keys.push_back(key("key%03d%c", i, c));
  return {present, absent, past1, past2};
}

static void report(const key_set& ks, const std::vector<int>& per_get, int found) {
  int total = 0, lo = 1 << 30, hi = 0, ones = 0;
  for (int r : per_get) {
    total += r;
    lo = r < lo ? r : lo;
    hi = r > hi ? r : hi;
    ones += r == 1;
  }
  std::printf("  %-26s gets=%4zu found=%3d reads=%4d min=%d max=%d gets_with_1_read=%d\n",
              ks.name, per_get.size(), found, total, lo, hi, ones);
}

static void db_level(bool filter) {
  static count_env env;
  Options o;
  o.env = &env;
  o.create_if_missing = true;
  o.compression = kNoCompression;
  const FilterPolicy* fp = filter ? NewBloomFilterPolicy(10) : nullptr;
  o.filter_policy = fp;
  DestroyDB("db", o);
  DB* db;
  DB::Open(o, "db", &db);
  for (int i = 0; i < 100; i++)
    db->Put(WriteOptions(), key("key%03d", i), std::string(100, 'a' + i % 26));
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("(A) DB::Get, filter %s\n", filter ? "bloom(10)" : "none");
  for (const key_set& ks : key_sets()) {
    std::vector<int> per_get;
    int found = 0;
    for (const std::string& k : ks.keys) {
      std::string v;
      reads = 0;
      found += db->Get(ReadOptions(), k, &v).ok();
      per_get.push_back(reads);
    }
    report(ks, per_get, found);
  }
  delete db;
  delete fp;
}

struct probe {
  Slice target;
  int found;
};

// InternalGet hands over the first entry >= target; count exact matches.
static void on_hit(void* arg, const Slice& k, const Slice&) {
  probe* p = static_cast<probe*>(arg);
  p->found += k == p->target;
}

static void table_level(bool filter) {
  static count_env env;
  Options o;
  o.compression = kNoCompression;
  const FilterPolicy* fp = filter ? NewBloomFilterPolicy(10) : nullptr;
  o.filter_policy = fp;
  WritableFile* wf;
  env.NewWritableFile("t.ldb", &wf);
  TableBuilder tb(o, wf);
  for (int i = 0; i < 100; i++) tb.Add(key("key%03d", i), std::string(100, 'a' + i % 26));
  tb.Finish();
  wf->Close();
  delete wf;
  uint64_t size;
  env.GetFileSize("t.ldb", &size);
  RandomAccessFile* rf;
  env.NewRandomAccessFile("t.ldb", &rf);
  Table* t;
  Table::Open(o, rf, size, &t);
  std::printf("(B) Table::InternalGet, filter %s\n", filter ? "bloom(10)" : "none");
  for (const key_set& ks : key_sets()) {
    std::vector<int> per_get;
    int found = 0;
    for (const std::string& k : ks.keys) {
      probe p{k, 0};
      reads = 0;
      t->InternalGet(ReadOptions(), k, &p, on_hit);
      per_get.push_back(reads);
      found += p.found;
    }
    report(ks, per_get, found);
  }
  delete t;
  delete rf;
  delete fp;
}

int main() {
  std::string succ = "key099";
  BytewiseComparator()->FindShortSuccessor(&succ);
  std::printf("mode: mmap; FindShortSuccessor(\"key099\") = \"%s\"\n", succ.c_str());
  db_level(false);
  db_level(true);
  table_level(false);
  table_level(true);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include get_reads.cpp leveldb-1.23/build/libleveldb.a -o get_reads
./get_reads
# -> mode: mmap; FindShortSuccessor("key099") = "l"
# -> (A) DB::Get, filter none
# ->   present key000..key099     gets= 100 found=100 reads= 100 min=1 max=1 gets_with_1_read=100
# ->   absent key000a..key098j    gets= 990 found=  0 reads= 990 min=1 max=1 gets_with_1_read=990
# ->   past last key100..key199   gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
# ->   past successor m000..m099  gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
# -> (A) DB::Get, filter bloom(10)
# ->   present key000..key099     gets= 100 found=100 reads= 100 min=1 max=1 gets_with_1_read=100
# ->   absent key000a..key098j    gets= 990 found=  0 reads=   9 min=0 max=1 gets_with_1_read=9
# ->   past last key100..key199   gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
# ->   past successor m000..m099  gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
# -> (B) Table::InternalGet, filter none
# ->   present key000..key099     gets= 100 found=100 reads= 100 min=1 max=1 gets_with_1_read=100
# ->   absent key000a..key098j    gets= 990 found=  0 reads= 990 min=1 max=1 gets_with_1_read=990
# ->   past last key100..key199   gets= 100 found=  0 reads= 100 min=1 max=1 gets_with_1_read=100
# ->   past successor m000..m099  gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
# -> (B) Table::InternalGet, filter bloom(10)
# ->   present key000..key099     gets= 100 found=100 reads= 100 min=1 max=1 gets_with_1_read=100
# ->   absent key000a..key098j    gets= 990 found=  0 reads=  11 min=0 max=1 gets_with_1_read=11
# ->   past last key100..key199   gets= 100 found=  0 reads=   1 min=0 max=1 gets_with_1_read=1
# ->   past successor m000..m099  gets= 100 found=  0 reads=   0 min=0 max=0 gets_with_1_read=0
```

</details>

Trong mỗi vòng đo, table đã được mở từ trước, nên mọi `Read` đều là data block. Block đọc qua mmap không vào block cache (mục 10.3), và table ở (B) mở không có block cache. Vì vậy mỗi lần đọc block là một `Read`, kể cả khi đọc lại cùng block. Cột `found` đếm key tìm thấy. Mọi dòng có `max=1`, nên `gets_with_1_read` bằng `reads`.

Đọc output:

- **`FindShortSuccessor("key099") = "l"`:** separator của block cuối, byte đầu `k` tăng thành `l` rồi cắt (mục 6). Ở (A), key là internal key, và separator là `l` kèm tag lớn nhất.
- **Key có mặt:** 100 lần tra, 100 `Read`, ở cả bốn cấu hình. Mỗi lần tra đọc đúng một data block, vì Bloom filter không có âm tính giả (mục 7.2). Index và filter đã nằm trong bộ nhớ.
- **Key vắng trong dải, không filter:** 990 lần tra, 990 `Read`. Index luôn chỉ ra một block, và block đó phải được đọc mới biết key không có.
- **Key vắng trong dải, có filter:** 9 `Read` ở (A) và 11 ở (B), trên 990 lần tra. Tỉ lệ 0.91% và 1.11% cùng bậc với 0.88% đo ở mục 7.2. Script ngay sau danh sách này cho thấy mỗi `Read` là một dương tính giả, và phần chênh giữa hai con số là dao động ngẫu nhiên.
- **`key100` tới `key199`:** (A) không `Read` lần nào, kể cả khi không có filter. Key lớn hơn key lớn nhất `key099` của table, nên `Version::Get` không chọn table ([`db/version_set.cc` dòng 305-321](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L305-L321)). (B) không filter thì có 100 `Read`: `key100` nhỏ hơn `l`, nên index dừng ở entry của block cuối, và block cuối bị đọc. (B) có filter thì 1 `Read`, một dương tính giả.
- **`m000` tới `m099`:** 0 `Read` ở cả bốn cấu hình. Ở (B), `m000` lớn hơn `l`, nên `Seek` trên index không valid và `InternalGet` trả về ngay ([`table/table.cc` dòng 219-220](https://github.com/google/leveldb/blob/1.23/table/table.cc#L219-L220)). Ở (A), table bị loại ở `Version` như trên.

Script dưới đây kiểm 9 và 11 `Read` đó mà không dùng code LevelDB. Nó đọc table có filter của (A) và (B) mà chương trình trên để lại: footer, index, số entry của từng data block, metaindex và filter block. Mỗi key vắng được đưa vào data block mà `Seek` trên index chọn, tức entry đầu tiên có separator lớn hơn hay bằng key, so theo user key. Rồi script kiểm bit Bloom của filter `offset >> base_lg` bằng `Hash` và vòng double hashing cài lại như mục 7.2. Nó in số lần tra và số lần Bloom trả "có thể có" của từng block, cùng kỳ vọng $\sum p$ với $p = (1 - e^{-kn/m})^k$ của filter đó.

<details>
<summary>Code</summary>

```python
# fp_expect.py: for the 990 absent keys key000a..key098j of get_reads.cpp,
# find the data block that the index sends each key to, test the Bloom bits
# of that block's filter, and compare the count of "may match" answers with
# the expected number of false positives sum(p), p = (1 - e^(-kn/m))^k.
# Reads the table file bytes, without LevelDB code.
# Run: python3 -I fp_expect.py db/000005.ldb internal
#      python3 -I fp_expect.py t.ldb user
import sys
from math import exp, sqrt

MAGIC = 0xdb4775248b80fb57
M32 = 0xffffffff
FILTER_NAME = b'filter.leveldb.BuiltinBloomFilter2'

def varint(buf, pos):
    result, shift = 0, 0
    while True:
        b = buf[pos]
        pos += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, pos
        shift += 7

def handle(buf, pos):
    offset, pos = varint(buf, pos)
    size, pos = varint(buf, pos)
    return offset, size, pos

def entries(block):
    # Block = entries, restart array (fixed32 each), num_restarts (fixed32).
    num_restarts = int.from_bytes(block[-4:], 'little')
    end = len(block) - 4 - 4 * num_restarts
    pos, key = 0, b''
    while pos < end:
        shared, pos = varint(block, pos)
        non_shared, pos = varint(block, pos)
        value_length, pos = varint(block, pos)
        key = key[:shared] + block[pos:pos + non_shared]
        pos += non_shared
        yield key, block[pos:pos + value_length]
        pos += value_length

def ldb_hash(data, seed=0xbc9f1d34):
    # util/hash.cc:22-53
    m = 0xc6a4a793
    n = len(data)
    h = (seed ^ (n * m)) & M32
    i = 0
    while i + 4 <= n:
        h = (h + int.from_bytes(data[i:i + 4], 'little')) & M32
        h = (h * m) & M32
        h ^= h >> 16
        i += 4
    rest = n - i
    if rest == 3:
        h = (h + (data[i + 2] << 16)) & M32
    if rest >= 2:
        h = (h + (data[i + 1] << 8)) & M32
    if rest >= 1:
        h = (h + data[i]) & M32
        h = (h * m) & M32
        h ^= h >> 24
    return h

def may_match(key, bloom):
    # util/bloom.cc:56-80
    if len(bloom) < 2:
        return False
    bits = (len(bloom) - 1) * 8
    k = bloom[-1]
    if k > 30:
        return True
    h = ldb_hash(key)
    delta = ((h >> 17) | (h << 15)) & M32
    for _ in range(k):
        pos = h % bits
        if not bloom[pos >> 3] >> (pos & 7) & 1:
            return False
        h = (h + delta) & M32
    return True

path, mode = sys.argv[1], sys.argv[2]
data = open(path, 'rb').read()
footer = data[-48:]
if int.from_bytes(footer[40:48], 'little') != MAGIC:
    sys.exit('bad magic')
meta_offset, meta_size, pos = handle(footer, 0)
index_offset, index_size, pos = handle(footer, pos)

def user_key(k):
    # Internal key = user key + 8 byte tag (sequence << 8 | type).
    if mode == 'internal':
        return k[:-8]
    return k

index = []
for sep, value in entries(data[index_offset:index_offset + index_size]):
    offset, size, _ = handle(value, 0)
    n = len(list(entries(data[offset:offset + size])))
    index.append((user_key(sep), offset, n))

fb = None
for name, value in entries(data[meta_offset:meta_offset + meta_size]):
    if name == FILTER_NAME:
        offset, size, _ = handle(value, 0)
        fb = data[offset:offset + size]
if fb is None:
    sys.exit('no filter')
base_lg = fb[-1]
array_offset = int.from_bytes(fb[-5:-1], 'little')
num = (len(fb) - 5 - array_offset) // 4
starts = [int.from_bytes(fb[array_offset + 4 * i:array_offset + 4 * i + 4],
                         'little') for i in range(num)] + [array_offset]

def route(key, absent):
    # First index entry whose separator is >= key, like Seek on the index.
    for i, (sep, _, _) in enumerate(index):
        if sep == key and absent:
            sys.exit('absent key %s equals a separator' % key.decode())
        if sep >= key:
            return i
    return None

def bloom_of(i):
    fi = index[i][1] >> base_lg
    return fi, fb[starts[fi]:starts[fi + 1]]

present = [b'key%03d' % i for i in range(100)]
absent = [b'key%03d%c' % (i, c) for i in range(99) for c in b'abcdefghij']
present_match = 0
for k in present:
    present_match += may_match(k, bloom_of(route(k, False))[1])
gets = [0] * len(index)
hits = [0] * len(index)
for k in absent:
    i = route(k, True)
    gets[i] += 1
    hits[i] += may_match(k, bloom_of(i)[1])

print('%s: %s keys, %d data blocks, base_lg %d, filters %d' %
      (path, mode, len(index), base_lg, num))
print('present keys %d, may match %d' % (len(present), present_match))
mean, var = 0.0, 0.0
for i, (sep, offset, n) in enumerate(index):
    fi, bloom = bloom_of(i)
    m, k = (len(bloom) - 1) * 8, bloom[-1]
    p = (1 - exp(-k * n / m)) ** k
    mean += gets[i] * p
    var += gets[i] * p * (1 - p)
    print('block %d offset %5d keys %d sep %s filter %d m %d k %d:'
          ' absent %d, may match %d, p %.6f' % (i, offset, n, sep.decode(),
                                                fi, m, k, gets[i], hits[i], p))
sd = sqrt(var)
print('absent %d, may match %d, expected %.2f, sd %.2f, (%d - %.2f) / %.2f'
      ' = %+.2f sd' % (len(absent), sum(hits), mean, sd, sum(hits), mean, sd,
                       (sum(hits) - mean) / sd))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I fp_expect.py db/000005.ldb internal
# -> db/000005.ldb: internal keys, 3 data blocks, base_lg 11, filters 5
# -> present keys 100, may match 100
# -> block 0 offset     0 keys 37 sep key036 filter 0 m 376 k 6: absent 360, may match 2, p 0.007861
# -> block 1 offset  4183 keys 37 sep key073 filter 2 m 376 k 6: absent 370, may match 5, p 0.007861
# -> block 2 offset  8367 keys 26 sep l filter 4 m 264 k 6: absent 260, may match 2, p 0.007889
# -> absent 990, may match 9, expected 7.79, sd 2.78, (9 - 7.79) / 2.78 = +0.44 sd
python3 -I fp_expect.py t.ldb user
# -> t.ldb: user keys, 3 data blocks, base_lg 11, filters 5
# -> present keys 100, may match 100
# -> block 0 offset     0 keys 40 sep key039 filter 0 m 400 k 6: absent 390, may match 8, p 0.008436
# -> block 1 offset  4199 keys 40 sep key079 filter 2 m 400 k 6: absent 400, may match 2, p 0.008436
# -> block 2 offset  8398 keys 20 sep l filter 4 m 200 k 6: absent 200, may match 1, p 0.008436
# -> absent 990, may match 11, expected 8.35, sd 2.88, (11 - 8.35) / 2.88 = +0.92 sd
```

</details>

Đọc output:

- **`present keys 100, may match 100`:** Bloom cài lại trả "có thể có" cho cả 100 key có mặt. Bloom không có âm tính giả, nên đây là phép kiểm bản cài lại.
- **`keys` và `m`:** (A) có 37, 37 và 26 key mỗi block, (B) có 40, 40 và 20, vì ở (A) mỗi entry dài thêm 8 byte tag. $m$ là $10n$ làm tròn lên bội của 8: 376 và 264 bit ở (A), 400 và 200 bit ở (B).
- **`sep` và `absent`:** separator của mỗi block đầy là chính key cuối của block. Ví dụ `key036` không rút được, vì key kế là `key037` (mục 6). `key036a` lớn hơn `key036`, nên nó vào block 1. Vì vậy (A) chia 990 lần tra thành 360, 370 và 260, còn (B) thành 390, 400 và 200.
- **`may match 9` và `may match 11`:** đúng bằng số `Read` của chương trình trên. Filter trả "có thể có" thì `InternalGet` mới đọc block ([`table/table.cc` dòng 222-228](https://github.com/google/leveldb/blob/1.23/table/table.cc#L222-L228)), nên mỗi `Read` là một dương tính giả.
- **`expected`, `sd`:** 7.79 ± 2.78 ở (A) và 8.35 ± 2.88 ở (B). Kỳ vọng của (A) thấp hơn, vì 37 key trên 376 bit là 10.16 bit mỗi key, còn (B) đúng 10 bit. Hai kỳ vọng chỉ chênh 0.56, và số đo lệch +0.44 và +0.92 độ lệch chuẩn. Phần chênh còn lại là dao động: hai table có ranh giới block khác nhau, nên mỗi filter chứa tập key khác.
- **Block 0 của (B):** 8 dương tính giả trên kỳ vọng 3.29. Xác suất để một block lệch tới mức đó là 0.019, và để ít nhất một trong 6 block lệch như vậy là khoảng 0.11. Lab không tìm ra nguyên nhân riêng nào cho block này.

Các phép tính ở trên:

```bash
python3 -c '
print("absent keys", 99 * 10)
for name, r, n in [("A filter absent", 9, 990), ("B filter absent", 11, 990), ("B filter key100..199", 1, 100)]:
    print("%s: %d/%d = %.4f reads per Get" % (name, r, n, r / n))
'
# -> absent keys 990
# -> A filter absent: 9/990 = 0.0091 reads per Get
# -> B filter absent: 11/990 = 0.0111 reads per Get
# -> B filter key100..199: 1/100 = 0.0100 reads per Get
```

```bash
python3 -c '
from math import exp
for n, m in ((37, 376), (26, 264), (40, 400), (20, 200)):
    print("n %d m %d k 6: bits per key %.2f, p %.6f" % (n, m, m / n, (1 - exp(-6 * n / m)) ** 6))
'
# -> n 37 m 376 k 6: bits per key 10.16, p 0.007861
# -> n 26 m 264 k 6: bits per key 10.15, p 0.007889
# -> n 40 m 400 k 6: bits per key 10.00, p 0.008436
# -> n 20 m 200 k 6: bits per key 10.00, p 0.008436
python3 -c '
print("A absent per block", 36 * 10, 37 * 10, 26 * 10, "sum", 360 + 370 + 260, "may match", 2 + 5 + 2)
print("B absent per block", 39 * 10, 40 * 10, 20 * 10, "sum", 390 + 400 + 200, "may match", 8 + 2 + 1)
'
# -> A absent per block 360 370 260 sum 990 may match 9
# -> B absent per block 390 400 200 sum 990 may match 11
python3 -c '
from math import sqrt
for name, rows in (("A", ((360, 0.007861), (370, 0.007861), (260, 0.007889))),
                   ("B", ((390, 0.008436), (400, 0.008436), (200, 0.008436)))):
    mean = sum(g * p for g, p in rows)
    sd = sqrt(sum(g * p * (1 - p) for g, p in rows))
    print("%s: expected %.2f, sd %.2f, rate %.4f" % (name, mean, sd, mean / 990))
'
# -> A: expected 7.79, sd 2.78, rate 0.0079
# -> B: expected 8.35, sd 2.88, rate 0.0084
python3 -c '
for name, rows, seen in (("A", ((360, 0.007861), (370, 0.007861), (260, 0.007889)), 9),
                         ("B", ((390, 0.008436), (400, 0.008436), (200, 0.008436)), 11)):
    dist = [1.0]
    for g, p in rows:
        for _ in range(g):
            nxt = [0.0] * (len(dist) + 1)
            for i, q in enumerate(dist):
                nxt[i] += q * (1 - p)
                nxt[i + 1] += q * p
            dist = nxt
    print("%s: P(X >= %d) = %.3f" % (name, seen, sum(dist[seen:])))
'
# -> A: P(X >= 9) = 0.378
# -> B: P(X >= 11) = 0.220
python3 -c '
r = 8842 / 8436.2
print("fp_model b 10 ratio %.3f; A %.2f, B %.2f" % (r, 7.79 * r, 8.35 * r))
'
# -> fp_model b 10 ratio 1.048; A 8.16, B 8.75
python3 -c '
from math import comb
for name, g, p, seen in (("A0", 360, 0.007861, 2), ("A1", 370, 0.007861, 5), ("A2", 260, 0.007889, 2),
                         ("B0", 390, 0.008436, 8), ("B1", 400, 0.008436, 2), ("B2", 200, 0.008436, 1)):
    tail = sum(comb(g, j) * p ** j * (1 - p) ** (g - j) for j in range(seen, g + 1))
    print("%s: expected %.2f, seen %d, P(X >= %d) = %.3f" % (name, g * p, seen, seen, tail))
'
# -> A0: expected 2.83, seen 2, P(X >= 2) = 0.775
# -> A1: expected 2.91, seen 5, P(X >= 5) = 0.169
# -> A2: expected 2.05, seen 2, P(X >= 2) = 0.609
# -> B0: expected 3.29, seen 8, P(X >= 8) = 0.019
# -> B1: expected 3.37, seen 2, P(X >= 2) = 0.851
# -> B2: expected 1.69, seen 1, P(X >= 1) = 0.816
python3 -c 'print("6 blocks, at least one with tail <= 0.019: %.3f" % (1 - (1 - 0.019) ** 6))'
# -> 6 blocks, at least one with tail <= 0.019: 0.109
```

Khối thứ hai tính lại $p$ cho bốn cặp $(n, m)$, số lần tra vắng mỗi block, rồi kỳ vọng và độ lệch chuẩn từ số đã in. Lệnh thứ tư tính chính xác $P(X \ge 9)$ và $P(X \ge 11)$, với $X$ là tổng 990 phép thử Bernoulli, mỗi phép thử có $p$ của filter mình. Lệnh thứ năm nhân kỳ vọng với tỉ số 1.048 đo ở mục 7.2, và kết luận không đổi. Hai lệnh cuối tính xác suất đuôi của từng block, và xác suất ít nhất một trong 6 block lệch như block 0 của (B).

> **`Table` không biết key lớn nhất của chính nó, chỉ biết separator.** Key nằm giữa key cuối và separator cuối vẫn làm `InternalGet` đọc một block. `DB::Get` tránh được lần đọc đó nhờ key nhỏ nhất và lớn nhất mà version ghi cho từng file.

### 10.3. Table cache và block cache

> **LevelDB có hai cache LRU, đếm theo hai đơn vị khác nhau.** Table cache đếm số table đang mở, mặc định giữ 990 table. Block cache đếm byte của data block, mặc định 8 MiB. Index và filter đi theo table trong table cache, không nằm trong block cache.

Bảng dưới so hai cache. Các dòng có nguồn ở phần tiếp theo.

<div align="center">

| Thuộc tính | Table cache | Block cache |
|:---|:---|:---|
| Khoá | Số file, fixed64, 8 byte | `cache_id` của table và offset của block, hai fixed64, 16 byte |
| Giá trị | File đang mở và `Table`, gồm index và filter | `Block` của một data block |
| Charge mỗi entry | 1 | `block->size()`: cỡ nội dung sau giải nén, không gồm trailer |
| Sức chứa mặc định | `max_open_files - 10`, tức 990 table | 8 MiB |
| Không giữ | Table mở lỗi | Block không nén đọc qua mmap, block đọc với `fill_cache = false`, block lỗi |
| Entry rời cache khi | LRU đuổi, hay file bị xoá | LRU đuổi |

</div>

LRU cache chia shard sẽ viết ở `ds/lru-cache/`. Mục này chỉ dùng bốn quy tắc dưới đây, đủ để giải các con số của lab. Cả hai cache đều là `NewLRUCache` ([`util/cache.cc` dòng 336-399](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L336-L399)):

- Cache chia 16 shard. Shard của một khoá là 4 bit cao của `Hash(key, size, 0)` ([dòng 345-349](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L345-L349)). Mỗi shard là một LRU riêng ([dòng 182-195](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L182-L195)), với sức chứa `(capacity + 15) / 16` ([dòng 353](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L353)).
- Mỗi shard có hai danh sách: in-use chứa entry đang có người giữ handle, LRU chứa entry không ai giữ ([dòng 22-39](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L22-L39)). `Lookup` trúng thì chuyển entry sang in-use. `Release` handle cuối thì đưa entry vào danh sách LRU, ở vị trí mới dùng nhất, tức bị đuổi sau cùng ([dòng 218-238](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L218-L238)).
- `Insert` đưa entry mới vào in-use và cộng charge vào `usage_`. Sau đó nó đuổi entry cũ nhất của danh sách LRU chừng nào `usage_` còn vượt sức chứa ([dòng 267-304](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L267-L304)). Entry in-use không bị đuổi, và `Release` không đuổi gì, nên `usage_` có thể vượt sức chứa.
- Sức chứa và việc đuổi tính theo từng shard, không theo tổng.

**Table cache.** `TableCache` tạo `NewLRUCache(entries)` ([`db/table_cache.cc` dòng 32-37](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L32-L37)). `entries` là `max_open_files` trừ `kNumNonTableCacheFiles = 10` ([`db/db_impl.cc` dòng 40](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L40), [dòng 121-124](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L121-L124)), với comment "Reserve ten files or so for other uses and give the rest to TableCache." `max_open_files` mặc định là 1000 ([`include/leveldb/options.h` dòng 84-87](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L84-L87)). Database kẹp nó vào khoảng `64 + kNumNonTableCacheFiles` tới 50000 ([`db/db_impl.cc` dòng 101](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L101)).

- Khoá là số file ghi bằng `EncodeFixed64`, 8 byte, và charge của mỗi entry là 1 ([`db/table_cache.cc` dòng 44-46](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L44-L46), [dòng 72](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L72)). Sức chứa vì thế đếm số table, không đếm byte của index hay filter.
- Entry bị LRU đuổi thì `DeleteEntry` xoá `Table` và file ([dòng 19-24](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L19-L24)). Xoá file mmap là `munmap`, xoá file pread là đóng fd ([`util/env_posix.cc` dòng 226-229](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L226-L229), [dòng 163-169](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L163-L169)). Lần đọc sau phải mở lại file và đọc lại footer, index và filter.
- File bị xoá sau compaction thì `RemoveObsoleteFiles` gọi `Evict` để bỏ entry của nó ([`db/db_impl.cc` dòng 274](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L274), [`db/table_cache.cc` dòng 114-118](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L114-L118)).
- `Get` giữ handle của table trong lúc `InternalGet` chạy ([dòng 100-112](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L100-L112)). Iterator giữ handle tới khi iterator bị xoá ([dòng 78-98](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L78-L98)).

Chương trình dưới đây đặt `max_open_files = 74`, nên table cache có 64 entry, 4 entry mỗi shard. Nó ghi 40 table có dải key rời nhau. Table thứ `t` có 10 key `tNN_k00` tới `tNN_k09`, với `NN` là `t` viết hai chữ số, value 100 byte, và được flush riêng. Sau đó chương trình đóng, mở lại database, rồi `Get` key `tNN_k05` của từng table, hai lượt theo thứ tự số file. Mỗi `NewRandomAccessFile` trên file `.ldb` là một lần mở table.

<details>
<summary>Code</summary>

```cpp
// Table cache with max_open_files = 74: 64 entries in 16 shards of 4.
// 40 tables with disjoint keys, reopen, Get one key per table twice and
// log which .ldb files are opened in each pass.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include table_cache.cpp
//     leveldb-1.23/build/libleveldb.a -o table_cache && ./table_cache
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "util/coding.h"
#include "util/hash.h"

using namespace leveldb;

static std::vector<int> opened;

class log_env : public EnvWrapper {
 public:
  log_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f, RandomAccessFile** r) override {
    if (f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0)
      opened.push_back(std::atoi(f.c_str() + f.rfind('/') + 1));
    return target()->NewRandomAccessFile(f, r);
  }
};

static std::string key(int t, int k) {
  char b[16];
  std::snprintf(b, sizeof(b), "t%02d_k%02d", t, k);
  return b;
}

static void print_list(const char* label, const std::vector<int>& v) {
  std::printf("%s (%zu):", label, v.size());
  for (int n : v) std::printf(" %d", n);
  std::printf("\n");
}

int main() {
  char fixed[8];
  EncodeFixed64(fixed, 5);
  std::printf("Hash(fixed64(5), 0) = 0x%08x\n", Hash(fixed, 8, 0));
  static log_env env;
  Options o;
  o.env = &env;
  o.create_if_missing = true;
  o.compression = kNoCompression;
  o.max_open_files = 74;
  DestroyDB("db", o);
  DB* db;
  DB::Open(o, "db", &db);
  for (int t = 0; t < 40; t++) {
    for (int k = 0; k < 10; k++) db->Put(WriteOptions(), key(t, k), std::string(100, 'v'));
    reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  }
  for (int level = 0; level < 3; level++) {
    std::string v;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(level), &v);
    std::printf("num-files-at-level%d = %s\n", level, v.c_str());
  }
  // Table number of each key range, in key order (= file number order here).
  std::string sst;
  db->GetProperty("leveldb.sstables", &sst);
  std::vector<int> tables;
  for (size_t p = 0; (p = sst.find('[', p)) != std::string::npos; p++) {
    size_t colon = sst.rfind(':', p);
    size_t start = sst.rfind(' ', colon) + 1;
    tables.push_back(std::atoi(sst.c_str() + start));
  }
  print_list("tables", tables);
  delete db;

  opened.clear();
  DB::Open(o, "db", &db);
  print_list("opened during DB::Open", opened);
  for (int pass = 1; pass <= 2; pass++) {
    opened.clear();
    int ok = 0;
    for (int t = 0; t < 40; t++) {
      std::string v;
      ok += db->Get(ReadOptions(), key(t, 5), &v).ok();
    }
    std::printf("pass %d: %d of 40 Get OK\n", pass, ok);
    print_list(pass == 1 ? "pass 1 opened" : "pass 2 opened", opened);
  }
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include table_cache.cpp leveldb-1.23/build/libleveldb.a -o table_cache
./table_cache | tee table_cache.out
# -> Hash(fixed64(5), 0) = 0xdc1894fd
# -> num-files-at-level0 = 0
# -> num-files-at-level1 = 0
# -> num-files-at-level2 = 40
# -> tables (40): 5 7 9 11 13 15 17 19 21 23 25 27 29 31 33 35 37 39 41 43 45 47 49 51 53 55 57 59 61 63 65 67 69 71 73 75 77 79 81 83
# -> opened during DB::Open (0):
# -> pass 1: 40 of 40 Get OK
# -> pass 1 opened (40): 5 7 9 11 13 15 17 19 21 23 25 27 29 31 33 35 37 39 41 43 45 47 49 51 53 55 57 59 61 63 65 67 69 71 73 75 77 79 81 83
# -> pass 2: 40 of 40 Get OK
# -> pass 2 opened (26): 9 11 13 17 21 27 29 33 35 37 41 43 45 47 49 51 55 59 61 63 65 67 69 71 73 81
```

</details>

Mô hình Python dưới đây không dùng code LevelDB. Nó đọc output của chương trình trên, cài lại `Hash` của [`util/hash.cc` dòng 22-53](https://github.com/google/leveldb/blob/1.23/util/hash.cc#L22-L53) để tính shard của từng số file, rồi mô phỏng LRU của từng shard với cache 64 entry và 990 entry.

<details>
<summary>Code</summary>

```python
# cache_sim.py: predict table cache reopens from file numbers alone.
# Run: python3 -I cache_sim.py table_cache.out
import struct, sys
from collections import OrderedDict

def leveldb_hash(data, seed):
    # util/hash.cc Hash(): murmur-like, 32-bit arithmetic
    m, r = 0xc6a4a793, 24
    h = (seed ^ (len(data) * m)) & 0xffffffff
    i = 0
    while i + 4 <= len(data):
        w = struct.unpack_from('<I', data, i)[0]
        i += 4
        h = (h + w) & 0xffffffff
        h = (h * m) & 0xffffffff
        h ^= h >> 16
    rest = data[i:]
    if rest:
        for j in range(len(rest) - 1, -1, -1):
            h = (h + (rest[j] << (8 * j))) & 0xffffffff
        h = (h * m) & 0xffffffff
        h ^= h >> r
    return h

def shard_of(number):
    # table_cache.cc: key = EncodeFixed64(file_number); cache.cc: Hash(key, 8, 0) >> 28
    return leveldb_hash(struct.pack('<Q', number), 0) >> 28

def simulate(numbers, entries, passes):
    per_shard = (entries + 15) // 16
    shards = [OrderedDict() for _ in range(16)]
    opened = []
    for _ in range(passes):
        opened.append([])
        for n in numbers:
            lru = shards[shard_of(n)]
            if n in lru:
                lru.move_to_end(n)
            else:
                opened[-1].append(n)
                lru[n] = True
                while len(lru) > per_shard:
                    lru.popitem(last=False)
    return per_shard, opened

lines = open(sys.argv[1]).read().splitlines()
def numbers_after(prefix):
    line = next(l for l in lines if l.startswith(prefix))
    return [int(x) for x in line.split(':', 1)[1].split()]

tables = numbers_after('tables')
measured = numbers_after('pass 2 opened')
groups = {}
for n in tables:
    groups.setdefault(shard_of(n), []).append(n)
print('hash check: Hash(fixed64(5), 0) = 0x%08x' % leveldb_hash(struct.pack('<Q', 5), 0))
for s in range(16):
    g = groups.get(s, [])
    print(('shard %2d: %2d tables %s' % (s, len(g), ' '.join(map(str, g)))).rstrip())
for entries in (64, 990):
    per_shard, opened = simulate(tables, entries, 2)
    print('entries=%d per_shard=%d: pass 1 opens %d, pass 2 opens %d'
          % (entries, per_shard, len(opened[0]), len(opened[1])))
    if entries == 64:
        print('  predicted pass 2:', ' '.join(map(str, opened[1])))
        print('  measured  pass 2:', ' '.join(map(str, measured)))
        print('  match:', opened[1] == measured)
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I cache_sim.py table_cache.out
# -> hash check: Hash(fixed64(5), 0) = 0xdc1894fd
# -> shard  0:  1 tables 31
# -> shard  1:  1 tables 53
# -> shard  2:  5 tables 13 17 45 59 63
# -> shard  3:  5 tables 33 35 49 55 69
# -> shard  4:  2 tables 15 83
# -> shard  5:  1 tables 19
# -> shard  6:  0 tables
# -> shard  7:  2 tables 25 79
# -> shard  8:  1 tables 75
# -> shard  9:  5 tables 11 41 51 61 67
# -> shard 10:  1 tables 57
# -> shard 11:  1 tables 77
# -> shard 12:  6 tables 9 27 43 47 73 81
# -> shard 13:  2 tables 5 7
# -> shard 14:  2 tables 23 39
# -> shard 15:  5 tables 21 29 37 65 71
# -> entries=64 per_shard=4: pass 1 opens 40, pass 2 opens 26
# ->   predicted pass 2: 9 11 13 17 21 27 29 33 35 37 41 43 45 47 49 51 55 59 61 63 65 67 69 71 73 81
# ->   measured  pass 2: 9 11 13 17 21 27 29 33 35 37 41 43 45 47 49 51 55 59 61 63 65 67 69 71 73 81
# ->   match: True
# -> entries=990 per_shard=62: pass 1 opens 40, pass 2 opens 0
```

</details>

Đọc output:

- **`Hash(fixed64(5), 0) = 0xdc1894fd`:** hash của khoá 8 byte của file 5, do `leveldb::Hash` tính. Dòng `hash check` của mô hình in cùng giá trị, nên hàm cài lại khớp. 4 bit cao là `0xd`, tức shard 13, và mô hình xếp file 5 vào shard 13.
- **`num-files-at-level`:** cả 40 table nằm ở level 2. Dải key của chúng tăng dần và rời nhau, nên flush đẩy mỗi table xuống level 2 ([lsm.md mục 4.2](../../lsm/lsm.md#42-chọn-level-cho-file-mới)). 40 table nhỏ xa giới hạn byte của level 2, nên không compaction nào gộp chúng.
- **`tables (40): 5 7 9 ... 83`:** số file theo thứ tự key, tăng 2 mỗi table. Mỗi lần flush lấy một số cho log mới ([`db/db_impl.cc` dòng 1363](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1363)) và một số cho table ([dòng 510](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L510)), từ cùng một bộ đếm ([storage.md mục 3.1](../storage.md#31-tên-file-và-số-file)). Các số nhỏ hơn 5 đã dùng cho MANIFEST và log.
- **`opened during DB::Open (0)`:** mở database không mở table nào.
- **`pass 1`:** cả 40 `Get` đều `OK`. Cache rỗng sau khi mở lại, nên mỗi `Get` mở table của nó. Mỗi `Get` chỉ chạm một table, vì các file ở level 2 không chồng dải.
- **`pass 2 opened (26)`:** lượt 2 cũng đủ 40 `Get` `OK`, nhưng 26 table bị mở lại, 14 table còn trong cache. Mô hình cho thấy lý do: shard 2, 3, 9 và 15 có 5 table, shard 12 có 6 table, các shard khác có không quá 2. Một shard có hơn 4 table bị đọc vòng tròn theo cùng thứ tự. Cuối lượt 1 nó giữ 4 table cuối, nên lượt 2 cần table đầu, đã bị đuổi. Mở lại table đó đuổi table cũ nhất, cũng là table cần kế tiếp, nên mọi `Get` của shard đó đều trượt.
- **`predicted` và `measured`:** danh sách 26 số file mà mô hình đoán trùng từng số với danh sách đo, nên `match: True`.
- **`entries=990 per_shard=62`:** chỉ tính, không chạy. Với `max_open_files` mặc định, mỗi shard giữ 62 table, shard đông nhất có 6, nên lượt 2 không mở lại table nào.

Các phép tính ở trên:

```bash
python3 -c '
print("TableCacheSize", 74 - 10, "per shard", (64 + 15) // 16)
print("default", 1000 - 10, "per shard", (990 + 15) // 16)
print("shard of file 5:", 0xdc1894fd >> 28)
print("reopened in pass 2:", 5 + 5 + 5 + 6 + 5, "(shards 2, 3, 9, 15 with 5 tables, 12 with 6)")
print("tables in shards with <= 4 tables:", 40 - 26)
'
# -> TableCacheSize 64 per shard 4
# -> default 990 per shard 62
# -> shard of file 5: 13
# -> reopened in pass 2: 26 (shards 2, 3, 9, 15 with 5 tables, 12 with 6)
# -> tables in shards with <= 4 tables: 14
```

> **Sức chứa của table cache tính theo từng shard.** 40 table với cache 64 entry vẫn phải mở lại 26 table, vì khoá dồn không đều vào các shard. Trên một shard, đọc vòng tròn nhiều table hơn sức chứa là ca xấu nhất của LRU: lần đọc nào cũng trượt.

**Block cache.** `Table::BlockReader` ([`table/table.cc` dòng 153-206](https://github.com/google/leveldb/blob/1.23/table/table.cc#L153-L206)) lấy data block mà một entry index trỏ tới:

1. Không có block cache thì đọc block bằng `ReadBlock`, và xoá block khi iterator của block bị xoá ([dòng 186-191](https://github.com/google/leveldb/blob/1.23/table/table.cc#L186-L191), [dòng 197-198](https://github.com/google/leveldb/blob/1.23/table/table.cc#L197-L198)).
2. Có block cache thì dựng khoá 16 byte: `cache_id` của table rồi offset của block, mỗi số một fixed64 ([dòng 168-172](https://github.com/google/leveldb/blob/1.23/table/table.cc#L168-L172)). `Lookup` trúng thì dùng block trong cache ([dòng 173-175](https://github.com/google/leveldb/blob/1.23/table/table.cc#L173-L175)).
3. Trượt thì đọc block bằng `ReadBlock`. Block chỉ được `Insert` khi `contents.cachable` và `options.fill_cache` cùng đúng, với charge `block->size()` ([dòng 176-184](https://github.com/google/leveldb/blob/1.23/table/table.cc#L176-L184)).
4. Block lấy từ cache hay vừa chèn được giữ bằng handle. Handle được `Release` khi iterator của block bị xoá ([dòng 199-201](https://github.com/google/leveldb/blob/1.23/table/table.cc#L199-L201)).

`ReadBlock` đặt `cachable` theo byte type và theo chỗ chứa byte đọc ra ([`table/format.cc` dòng 97-131](https://github.com/google/leveldb/blob/1.23/table/format.cc#L97-L131)):

<div align="center">

| Block | Byte nằm ở | `cachable` |
|:---|:---|:---:|
| Không nén, đọc qua mmap | Vùng map của file | `false` |
| Không nén, đọc bằng pread | Buffer mới cấp trên heap | `true` |
| Snappy, cả hai chế độ | Buffer giải nén mới cấp trên heap | `true` |

</div>

Với hàng đầu của bảng, comment trong source chỉ ghi "Do not double-cache" ([dòng 106](https://github.com/google/leveldb/blob/1.23/table/format.cc#L106)). Cách hiểu hợp lý: byte đã nằm trong vùng map của file, nên giữ thêm trong block cache là cache hai lần. Đây là suy luận từ comment. Giới hạn 1000 vùng mmap là của Env mặc định ([`util/env_posix.cc` dòng 45-46](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L45-L46), [dòng 748](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L748)), mà `Env::Default()` là một đối tượng tĩnh dùng chung cho cả process ([dòng 888-891](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L888-L891)). Table mở khi đã dùng hết giới hạn 1000 vùng mmap được đọc bằng pread, và block không nén của nó vào được block cache.

Charge là `block->size()`, tức `contents.data.size()` ([`table/block.cc` dòng 25-28](https://github.com/google/leveldb/blob/1.23/table/block.cc#L25-L28)): cỡ nội dung sau giải nén, không gồm trailer. `cache_id` được lấy một lần trong `Table::Open` ([`table/table.cc` dòng 72](https://github.com/google/leveldb/blob/1.23/table/table.cc#L72)), và `NewId` tăng một bộ đếm dưới mutex ([`util/cache.cc` dòng 379-382](https://github.com/google/leveldb/blob/1.23/util/cache.cc#L379-L382)). Header giải thích id này để nhiều client chia không gian khoá của một cache dùng chung ([`include/leveldb/cache.h` dòng 83-87](https://github.com/google/leveldb/blob/1.23/include/leveldb/cache.h#L83-L87)). Vì vậy table bị đuổi khỏi table cache rồi mở lại sẽ nhận `cache_id` mới, và không tra trúng block cũ của chính nó. Chương trình cuối mục này đo ca đó trong database.

`ReadOptions::fill_cache` mặc định là `true`, và comment gợi ý tắt nó cho "bulk scans" ([`include/leveldb/options.h` dòng 153-155](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L153-L155)). Tắt nó chỉ bỏ bước `Insert`: `Lookup` vẫn chạy trước, nên block đã có trong cache vẫn được dùng. Không truyền `block_cache` thì `SanitizeOptions` tạo `NewLRUCache(8 << 20)` riêng cho database ([`db/db_impl.cc` dòng 115-117](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L115-L117)). Chromium thay cache này bằng cache dùng chung, hay bằng cache không giữ gì ([lsm.md mục 8.2](../../lsm/lsm.md#82-giới-hạn-ram)).

Chương trình dưới đây tự tạo block cache bằng `NewLRUCache` và truyền vào `Options::block_cache`, để in được `TotalCharge()` và gọi `Lookup` trực tiếp. Mỗi chế độ chạy trong một process riêng, vì chế độ đọc phải đặt trước lần đầu dùng `Env::Default()`. Không chế độ nào có filter.

<div align="center">

| Chế độ | Đọc | Nén | Sức chứa | Dữ liệu |
|:---|:---|:---|---:|:---|
| `a` | mmap | `kNoCompression` | 1 MiB | Database 100 key như mục 10.1 |
| `b` | pread | `kNoCompression` | 1 MiB | Như `a`, thêm `fill_cache = false` và ca lỗi CRC |
| `c` | mmap | `kSnappyCompression` | 1 MiB | Như `a` |
| `d` | pread | `kNoCompression` | 1 MiB | Table 100 key dựng bằng `TableBuilder`, mở hai lần bằng `Table::Open` |
| `e` | pread | `kNoCompression` | 16 byte | Table 1000 key dựng bằng `TableBuilder` |

</div>

Chế độ `c` cần bản có Snappy. Như mục 5.1, bản đó nằm trong thư mục con `snappy/`. Khối Output thứ hai vì vậy bắt đầu bằng `cd snappy`, rồi build lại cùng chương trình từ thư mục cha.

<details>
<summary>Code</summary>

```cpp
// Block cache: which blocks enter it, key (cache_id, offset), charge, hits.
//   a: mmap, kNoCompression        b: pread, kNoCompression, fill_cache,
//                                     checksum error
//   c: mmap, kSnappyCompression    d: pread, one file opened twice
//   e: pread, capacity 16 (1 byte per shard), pinned block vs LRU eviction
// Build and run (c needs the snappy build, see the Output block):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include block_cache.cpp
//     leveldb-1.23/build/libleveldb.a -o block_cache && ./block_cache a
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/table.h"
#include "leveldb/table_builder.h"
#include "util/coding.h"
#include "util/hash.h"
// SetReadOnlyMMapLimit is private; open it up to switch reads to pread.
#define private public
#include "util/env_posix_test_helper.h"
#undef private

using namespace leveldb;

static bool show = false;
static int reads = 0;

class log_file : public RandomAccessFile {
 public:
  explicit log_file(RandomAccessFile* f) : base_(f) {}
  Status Read(uint64_t off, size_t n, Slice* res, char* scratch) const override {
    reads++;
    if (show) std::printf("    Read(off=%llu, n=%zu)\n", (unsigned long long)off, n);
    return base_->Read(off, n, res, scratch);
  }

 private:
  std::unique_ptr<RandomAccessFile> base_;
};

class log_env : public EnvWrapper {
 public:
  log_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f, RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0)
      *r = new log_file(*r);
    return s;
  }
};

static Cache* cache;

static std::string key(int i) {
  char b[16];
  std::snprintf(b, sizeof(b), "key%03d", i);
  return b;
}

static void db_get(DB* db, int i, bool fill, bool verify = false) {
  ReadOptions ro;
  ro.fill_cache = fill;
  ro.verify_checksums = verify;
  std::string v;
  reads = 0;
  std::printf("  Get(%s, fill_cache=%s%s)\n", key(i).c_str(), fill ? "true" : "false",
              verify ? ", verify_checksums=true" : "");
  Status s = db->Get(ro, key(i), &v);
  std::printf("    -> %s, %d Read, TotalCharge=%zu\n", s.ToString().c_str(), reads,
              cache->TotalCharge());
}

// Modes a, b, c: a one-table database with 100 keys of 100 bytes.
static void db_mode(char mode) {
  static log_env env;
  Options o;
  o.env = &env;
  o.create_if_missing = true;
  o.compression = mode == 'c' ? kSnappyCompression : kNoCompression;
  o.block_cache = cache;
  DestroyDB("db", o);
  DB* db;
  DB::Open(o, "db", &db);
  for (int i = 0; i < 100; i++)
    db->Put(WriteOptions(), key(i), std::string(100, 'a' + i % 26));
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("  after flush: TotalCharge=%zu\n", cache->TotalCharge());
  show = true;
  if (mode == 'a') {
    db_get(db, 50, true);
    db_get(db, 50, true);
    show = false;
    int total = 0;
    for (int i = 0; i < 100; i++) {
      std::string v;
      reads = 0;
      db->Get(ReadOptions(), key(i), &v);
      total += reads;
    }
    std::printf("  100 Get key000..key099: %d Read, TotalCharge=%zu\n", total,
                cache->TotalCharge());
  } else if (mode == 'b') {
    db_get(db, 50, true);
    db_get(db, 50, true);
    db_get(db, 51, true);
    db_get(db, 50, false);
    db_get(db, 10, false);
    db_get(db, 10, false);
    db_get(db, 10, true);
    db_get(db, 10, true);
    // Error case: corrupt one byte of the last data block on disk.
    std::string ldb = "db/000005.ldb";
    FILE* f = std::fopen(ldb.c_str(), "r+b");
    std::fseek(f, 9000, SEEK_SET);
    int c = std::fgetc(f);
    std::fseek(f, 9000, SEEK_SET);
    std::fputc(c ^ 0xff, f);
    std::fclose(f);
    std::printf("  flipped byte at offset 9000 of %s\n", ldb.c_str());
    db_get(db, 90, true, true);
    db_get(db, 90, true, true);
  } else {
    db_get(db, 50, true);
    db_get(db, 50, true);
    db_get(db, 10, true);
  }
  delete db;
}

// Modes d, e: a table built by TableBuilder with user keys.
static Table* open_table(Env* env, const char* fname, RandomAccessFile** rf) {
  Options o;
  o.block_cache = cache;
  uint64_t size;
  env->GetFileSize(fname, &size);
  env->NewRandomAccessFile(fname, rf);
  Table* t = nullptr;
  Status s = Table::Open(o, *rf, size, &t);
  std::printf("  Table::Open(%s): %s, %d Read\n", fname, s.ToString().c_str(), reads);
  reads = 0;
  return t;
}

static void build(Env* env, const char* fname, int n) {
  Options o;
  o.compression = kNoCompression;
  WritableFile* wf;
  env->NewWritableFile(fname, &wf);
  TableBuilder tb(o, wf);
  for (int i = 0; i < n; i++) tb.Add(key(i), std::string(100, 'a' + i % 26));
  tb.Finish();
  wf->Close();
  delete wf;
}

// Seek through a table iterator; returns the iterator (caller decides
// how long to keep it) and prints the data block reads it caused.
static Iterator* seek(Table* t, const char* who, int i) {
  reads = 0;
  Iterator* it = t->NewIterator(ReadOptions());
  it->Seek(key(i));
  std::printf("  %s Seek(%s): found=%d, %d Read, TotalCharge=%zu\n", who,
              key(i).c_str(), it->Valid() && it->key() == key(i), reads,
              cache->TotalCharge());
  return it;
}

static std::string cache_key(uint64_t id, uint64_t off) {
  char b[16];
  EncodeFixed64(b, id);
  EncodeFixed64(b + 8, off);
  return std::string(b, 16);
}

static void probe(uint64_t id, uint64_t off) {
  Cache::Handle* h = cache->Lookup(cache_key(id, off));
  std::printf("    Lookup(cache_id=%llu, offset=%llu): %s\n",
              (unsigned long long)id, (unsigned long long)off, h ? "hit" : "miss");
  if (h) cache->Release(h);
}

// Mode d: two Table::Open on one file share the block cache, not blocks.
static void same_file_twice() {
  static log_env env;
  build(&env, "t.ldb", 100);
  RandomAccessFile *f1, *f2;
  Table* t1 = open_table(&env, "t.ldb", &f1);
  Table* t2 = open_table(&env, "t.ldb", &f2);
  std::printf("  next NewId() = %llu\n", (unsigned long long)cache->NewId());
  show = true;
  delete seek(t1, "t1", 50);
  delete seek(t1, "t1", 50);
  delete seek(t2, "t2", 50);
  uint64_t off = t1->ApproximateOffsetOf(key(50));
  for (uint64_t id = 1; id <= 3; id++) probe(id, off);
  delete t1;
  delete t2;
  delete f1;
  delete f2;
}

// Mode e: per-shard capacity 1 byte, so every Insert overflows its shard.
// A block held by an iterator is in use and cannot be evicted.
static void pinned_block() {
  static log_env env;
  build(&env, "e.ldb", 1000);
  RandomAccessFile* f;
  Table* t = open_table(&env, "e.ldb", &f);
  // First key and offset of each data block, and the shard of its cache key.
  std::vector<std::pair<uint64_t, int>> blocks;
  for (int i = 0; i < 1000; i++) {
    uint64_t off = t->ApproximateOffsetOf(key(i));
    if (blocks.empty() || blocks.back().first != off) blocks.push_back({off, i});
  }
  std::vector<std::vector<int>> by_shard(16);
  for (size_t b = 0; b < blocks.size(); b++) {
    std::string k = cache_key(1, blocks[b].first);
    by_shard[Hash(k.data(), 16, 0) >> 28].push_back(b);
  }
  size_t s = 0;
  while (by_shard[s].size() < 3) s++;
  std::printf("  %zu data blocks; shard %zu holds %zu of them\n", blocks.size(), s,
              by_shard[s].size());
  const char* names[3] = {"A", "B", "C"};
  int first[3];
  uint64_t off[3];
  for (int j = 0; j < 3; j++) {
    off[j] = blocks[by_shard[s][j]].first;
    first[j] = blocks[by_shard[s][j]].second;
    std::printf("  block %s: offset %llu, first key %s\n", names[j],
                (unsigned long long)off[j], key(first[j]).c_str());
  }
  show = true;
  std::printf("  step 1: read B, release it\n");
  delete seek(t, "B", first[1]);
  std::printf("  step 2: read A and keep the iterator\n");
  Iterator* held = seek(t, "A", first[0]);
  probe(1, off[1]);
  probe(1, off[0]);
  std::printf("  step 3: read C, release it (A still held)\n");
  delete seek(t, "C", first[2]);
  std::printf("  step 4: release A\n");
  delete held;
  std::printf("    TotalCharge=%zu\n", cache->TotalCharge());
  std::printf("  step 5: read B again, release it\n");
  delete seek(t, "B", first[1]);
  for (int j = 0; j < 3; j++) probe(1, off[j]);
  delete t;
  delete f;
}

int main(int argc, char** argv) {
  char mode = argc > 1 ? argv[1][0] : 'a';
  bool pread_mode = mode == 'b' || mode == 'd' || mode == 'e';
  if (pread_mode) EnvPosixTestHelper::SetReadOnlyMMapLimit(0);
  size_t cap = mode == 'e' ? 16 : 1 << 20;
  cache = NewLRUCache(cap);
  std::printf("mode %c: %s, %s, NewLRUCache(%zu), per shard %zu\n", mode,
              pread_mode ? "pread" : "mmap",
              mode == 'c' ? "kSnappyCompression" : "kNoCompression", cap,
              (cap + 15) / 16);
  if (mode == 'a' || mode == 'b' || mode == 'c') {
    db_mode(mode);
  } else if (mode == 'd') {
    same_file_twice();
  } else {
    pinned_block();
  }
  delete cache;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include block_cache.cpp leveldb-1.23/build/libleveldb.a -o block_cache
./block_cache a
# -> mode a: mmap, kNoCompression, NewLRUCache(1048576), per shard 65536
# ->   after flush: TotalCharge=0
# ->   Get(key050, fill_cache=true)
# ->     Read(off=4183, n=4184)
# ->     -> OK, 1 Read, TotalCharge=0
# ->   Get(key050, fill_cache=true)
# ->     Read(off=4183, n=4184)
# ->     -> OK, 1 Read, TotalCharge=0
# ->   100 Get key000..key099: 100 Read, TotalCharge=0
./block_cache b
# -> mode b: pread, kNoCompression, NewLRUCache(1048576), per shard 65536
# ->   after flush: TotalCharge=0
# ->   Get(key050, fill_cache=true)
# ->     Read(off=4183, n=4184)
# ->     -> OK, 1 Read, TotalCharge=4179
# ->   Get(key050, fill_cache=true)
# ->     -> OK, 0 Read, TotalCharge=4179
# ->   Get(key051, fill_cache=true)
# ->     -> OK, 0 Read, TotalCharge=4179
# ->   Get(key050, fill_cache=false)
# ->     -> OK, 0 Read, TotalCharge=4179
# ->   Get(key010, fill_cache=false)
# ->     Read(off=0, n=4183)
# ->     -> OK, 1 Read, TotalCharge=4179
# ->   Get(key010, fill_cache=false)
# ->     Read(off=0, n=4183)
# ->     -> OK, 1 Read, TotalCharge=4179
# ->   Get(key010, fill_cache=true)
# ->     Read(off=0, n=4183)
# ->     -> OK, 1 Read, TotalCharge=8357
# ->   Get(key010, fill_cache=true)
# ->     -> OK, 0 Read, TotalCharge=8357
# ->   flipped byte at offset 9000 of db/000005.ldb
# ->   Get(key090, fill_cache=true, verify_checksums=true)
# ->     Read(off=8367, n=2940)
# ->     -> Corruption: block checksum mismatch, 1 Read, TotalCharge=8357
# ->   Get(key090, fill_cache=true, verify_checksums=true)
# ->     Read(off=8367, n=2940)
# ->     -> Corruption: block checksum mismatch, 1 Read, TotalCharge=8357
./block_cache d
# -> mode d: pread, kNoCompression, NewLRUCache(1048576), per shard 65536
# ->   Table::Open(t.ldb): OK, 2 Read
# ->   Table::Open(t.ldb): OK, 2 Read
# ->   next NewId() = 3
# ->     Read(off=4199, n=4199)
# ->   t1 Seek(key050): found=1, 1 Read, TotalCharge=4194
# ->   t1 Seek(key050): found=1, 0 Read, TotalCharge=4194
# ->     Read(off=4199, n=4199)
# ->   t2 Seek(key050): found=1, 1 Read, TotalCharge=8388
# ->     Lookup(cache_id=1, offset=4199): hit
# ->     Lookup(cache_id=2, offset=4199): hit
# ->     Lookup(cache_id=3, offset=4199): miss
./block_cache e
# -> mode e: pread, kNoCompression, NewLRUCache(16), per shard 1
# ->   Table::Open(e.ldb): OK, 2 Read
# ->   25 data blocks; shard 11 holds 3 of them
# ->   block A: offset 4199, first key key040
# ->   block B: offset 50390, first key key480
# ->   block C: offset 62988, first key key600
# ->   step 1: read B, release it
# ->     Read(off=50390, n=4200)
# ->   B Seek(key480): found=1, 1 Read, TotalCharge=4195
# ->   step 2: read A and keep the iterator
# ->     Read(off=4199, n=4199)
# ->   A Seek(key040): found=1, 1 Read, TotalCharge=4194
# ->     Lookup(cache_id=1, offset=50390): miss
# ->     Lookup(cache_id=1, offset=4199): hit
# ->   step 3: read C, release it (A still held)
# ->     Read(off=62988, n=4199)
# ->   C Seek(key600): found=1, 1 Read, TotalCharge=8388
# ->   step 4: release A
# ->     TotalCharge=8388
# ->   step 5: read B again, release it
# ->     Read(off=50390, n=4200)
# ->   B Seek(key480): found=1, 1 Read, TotalCharge=4195
# ->     Lookup(cache_id=1, offset=4199): miss
# ->     Lookup(cache_id=1, offset=50390): hit
# ->     Lookup(cache_id=1, offset=62988): miss
```

</details>

<details>
<summary>Output</summary>

```bash
cd snappy
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include -I snappy-1.1.10 -I snappy-1.1.10/build ../block_cache.cpp leveldb-1.23/build/libleveldb.a snappy-1.1.10/build/libsnappy.a -o block_cache
./block_cache c
# -> mode c: mmap, kSnappyCompression, NewLRUCache(1048576), per shard 65536
# ->   after flush: TotalCharge=0
# ->   Get(key050, fill_cache=true)
# ->     Read(off=602, n=606)
# ->     -> OK, 1 Read, TotalCharge=4179
# ->   Get(key050, fill_cache=true)
# ->     -> OK, 0 Read, TotalCharge=4179
# ->   Get(key010, fill_cache=true)
# ->     Read(off=0, n=602)
# ->     -> OK, 1 Read, TotalCharge=8357
```

</details>

Đọc output:

- **Dòng đầu:** `per shard` là `(capacity + 15) / 16`: 65536 với 1 MiB, 1 với 16 byte.
- **`after flush: TotalCharge=0`:** flush mở table và đọc footer, index, nhưng các block đó vào `Table::Rep`, không vào block cache.
- **(a) mmap, không nén:** mỗi `Get(key050)` đều có `Read(off=4183, n=4184)`, và 100 `Get` cho 100 `Read`. `TotalCharge` luôn là 0, vì `ReadBlock` trả `cachable = false` và không có `Insert` nào. Iterator xoá đối tượng `Block` bằng `DeleteBlock`, còn byte vẫn nằm trong vùng map.
- **(b) pread, không nén:**
  - `Get(key050)` đầu: `Read(off=4183, n=4184)` và `TotalCharge=4179`, tức 4184 byte đã đọc trừ 5 byte trailer.
  - `Get(key050)` lần hai và `Get(key051)`: 0 `Read`. Hai key nằm cùng data#1, cùng khoá `(cache_id, 4183)`, nên `Lookup` trúng.
  - `Get(key050, fill_cache=false)`: 0 `Read`. `fill_cache` chỉ chặn `Insert`, không chặn `Lookup`.
  - `Get(key010, fill_cache=false)` hai lần: mỗi lần một `Read(off=0, n=4183)`, tức data#0, và `TotalCharge` giữ 4179. Block không vào cache, nên bị xoá cùng iterator, và lần sau lại đọc file.
  - `Get(key010, fill_cache=true)`: `Read` thêm lần nữa, và `TotalCharge=8357` là tổng charge của data#0 và data#1. Lần kế không `Read` gì.
  - Ca lỗi: byte ở offset 9000 nằm trong data#2, vùng từ 8367 dài 2935 byte theo bản đồ vùng của mục 10.1. Hai lần `Get(key090, verify_checksums=true)` đều đọc lại data#2, `n = 2935 + 5`, và trả `Corruption: block checksum mismatch`. Block lỗi không được tạo, nên không có gì để `Insert`. Sửa file khi database đang mở có hiệu lực ngay, vì mỗi `Read` ở chế độ pread là một lần `pread`.
- **(c) mmap, Snappy:** `Get(key050)` có `Read(off=602, n=606)`, tức data#1 nén còn 601 byte, khoảng 14% của 4179. `TotalCharge=4179`, đúng cỡ sau giải nén. `ReadBlock` giải nén vào buffer mới trên heap và đặt `cachable = true`, nên block vào cache dù file đọc qua mmap. `Get(key010)` đọc data#0 nén còn 597 byte, và `TotalCharge=8357`, bằng đúng (b).
- **(d) cùng file mở hai lần:**
  - `Table::Open(t.ldb): OK, 2 Read` mỗi lần: footer và index, không filter. Mỗi lần `Open` lấy một id mới, 1 rồi 2, và `next NewId() = 3` xác nhận điều đó.
  - `t1 Seek(key050)`: `Read(off=4199, n=4199)` và `TotalCharge=4194`. Table này dùng user key, ngắn hơn internal key 8 byte, nên ranh giới block khác database ở (a), (b), (c). `key050` nằm ở block thứ hai, offset 4199, cỡ 4194.
  - `t1 Seek(key050)` lần hai: 0 `Read`.
  - `t2 Seek(key050)`: lại `Read(off=4199, n=4199)`, và `TotalCharge=8388` gồm hai bản của cùng một block. Cùng file, cùng offset, nhưng khoá khác vì 8 byte đầu là `cache_id`.
  - `Lookup` trực tiếp bằng khoá 16 byte dựng như `BlockReader`: `(1, 4199)` và `(2, 4199)` trúng, `(3, 4199)` trượt. Offset lấy từ `Table::ApproximateOffsetOf`, hàm trả offset của data block mà index chỉ ra cho key ([`table/table.cc` dòng 244-269](https://github.com/google/leveldb/blob/1.23/table/table.cc#L244-L269)).
- **(e) sức chứa 16 byte, 1 byte mỗi shard:**
  - `25 data blocks`: mỗi block 40 key. Chương trình tính shard của khoá `(1, offset)` của từng block, rồi chọn shard đầu tiên có ít nhất 3 block, ở đây là shard 11. Nhờ vậy A, B, C cùng vào một LRU, vì `Insert` chỉ đuổi trong shard của khoá.
  - A là block 1, B là block 12, C là block 15. B dài hơn A một byte: ở B, `key500` không đứng ở restart point và chỉ chung 3 byte `key` với `key499` (mục 4.1). Khối tính ở cuối mục dựng lại offset và cỡ của cả 25 block.
  - Bước 1, đọc B rồi xoá iterator: `TotalCharge=4195`, vượt sức chứa 1 byte. Lúc `Insert`, B nằm trong danh sách in-use, danh sách LRU rỗng, nên không gì bị đuổi. Xoá iterator thì `Release` chuyển B sang danh sách LRU, và B ở lại dù shard vượt sức chứa.
  - Bước 2, đọc A và giữ iterator: `TotalCharge=4194`. `Insert(A)` thấy `usage_` vượt sức chứa và đuổi B, entry duy nhất trong danh sách LRU. `Lookup` B trượt, A trúng. A còn bị giữ vì iterator hai tầng giữ block iterator tới khi chuyển block hay bị xoá ([`table/two_level_iterator.cc` dòng 141-161](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L141-L161)).
  - Bước 3, đọc C khi A vẫn bị giữ: `TotalCharge=8388`. A và C đều in-use, danh sách LRU rỗng, nên không gì bị đuổi.
  - Bước 4, xoá iterator giữ A: `TotalCharge` vẫn là 8388. A chuyển sang danh sách LRU, sau C.
  - Bước 5, đọc lại B: B đã bị đuổi ở bước 2 nên phải `Read`. `Insert(B)` đuổi C rồi A, cũ nhất trước, và `TotalCharge=4195`. `Lookup`: A trượt, B trúng, C trượt.

> **Block đang bị iterator giữ không bao giờ bị đuổi, và `Release` không đuổi gì.** Vì vậy `TotalCharge()` có thể vượt sức chứa: 8388 byte với sức chứa 16 byte ở bước 3 và 4. Phần vượt chỉ được trả ở lần `Insert` kế tiếp vào cùng shard.

Các phép tính ở trên:

```bash
python3 -c '
print("per shard", (1 << 20) // 16, (16 + 15) // 16)
print("b: data#1 charge", 4184 - 5, "data#0 n", 4178 + 5, "two blocks", 4179 + 4178)
print("c: compressed data#1", 606 - 5, "data#0", 602 - 5, "ratio %.3f %.3f" % (601 / 4179, 597 / 4178))
print("d: block", 4199 - 5, "twice", 2 * 4194)
print("e: A", 4199 - 5, "B", 4200 - 5, "C", 4199 - 5, "A+C", 4194 + 4194)
print("e: blocks", 1000 // 40, "A offset = block 0 size + 5:", 4194 + 5)
'
# -> per shard 65536 1
# -> b: data#1 charge 4179 data#0 n 4183 two blocks 8357
# -> c: compressed data#1 601 data#0 597 ratio 0.144 0.143
# -> d: block 4194 twice 8388
# -> e: A 4194 B 4195 C 4194 A+C 8388
# -> e: blocks 25 A offset = block 0 size + 5: 4199
```

Khối dưới dựng lại 25 data block của table ở ca `e` từ định dạng entry (mục 4.1) và quy tắc cắt block (mục 4.4), không dùng code LevelDB. Dòng đầu là số block và các block dài 4195 byte, ba dòng sau là block A, B, C. Lệnh cuối kiểm offset 9000 của ca lỗi (b) nằm trong data#2, và tính độ dài lần đọc data#2.

```bash
python3 - <<'PY'
# e.ldb: keys key000..key999, 100-byte values, no compression.
# Entry = 3 one-byte varints + non-shared key bytes + value (section 4.1);
# restart every 16 entries; cut once the estimate reaches 4096 (section 4.4).
def shared(a, b):
    n = 0
    while n < min(len(a), len(b)) and a[n] == b[n]:
        n += 1
    return n

sizes, firsts = [], []
buf, restarts, count, last = 0, 1, 0, ""
for i in range(1000):
    k = "key%03d" % i
    if buf == 0:
        firsts.append(k)
    if count == 16:
        restarts += 1
        count = 0
        last = ""
    buf += 3 + len(k) - shared(last, k) + 100
    last, count = k, count + 1
    if buf + 4 * restarts + 4 >= 4096:
        sizes.append(buf + 4 * restarts + 4)
        buf, restarts, count, last = 0, 1, 0, ""
if buf:
    sizes.append(buf + 4 * restarts + 4)
offs = [sum(s + 5 for s in sizes[:j]) for j in range(len(sizes))]
print(len(sizes), [j for j, s in enumerate(sizes) if s != 4194])
for j in (1, 12, 15):
    print(j, firsts[j], offs[j], sizes[j])
PY
# -> 25 [2, 7, 12, 17, 22]
# -> 1 key040 4199 4194
# -> 12 key480 50390 4195
# -> 15 key600 62988 4194
python3 -c "print(8367 + 2935, 8367 <= 9000 < 8367 + 2935, 2935 + 5)"
# -> 11302 True 2940
```

Block 2, 7, 12, 17 và 22 chứa `key100`, `key300`, `key500`, `key700` và `key900` ở vị trí không phải restart point, nên dài hơn một byte. Offset, cỡ và key đầu của block 1, 12 và 15 khớp block A, B và C mà chương trình in.

Chương trình dưới đây đo ca table bị đuổi khỏi table cache rồi mở lại, trong database. Nó đọc bằng pread, vì block không nén đọc qua mmap không vào block cache. Database có 40 table như chương trình table cache ở trên, và `max_open_files = 74`, nên mỗi shard của table cache giữ 4 table. Block cache 1 MiB được tạo sau khi ghi xong 40 table, nên mọi `cache_id` của nó đến từ các lần mở table sau khi mở lại database. Chương trình chọn shard đầu tiên của table cache có 5 table. Nó đọc table đầu của shard, gọi là T, rồi đọc 4 table còn lại để đuổi T, rồi đọc lại T. Cuối cùng nó `Lookup` trực tiếp khoá cũ, khoá mới và khoá với id kế tiếp của block cache.

<details>
<summary>Code</summary>

```cpp
// A table evicted from the table cache and opened again gets a new
// cache_id; its old data block stays in the block cache under the old key.
// pread mode (uncompressed blocks read through mmap never enter the block
// cache), kNoCompression, no filter, max_open_files = 74 (4 tables per
// table cache shard), block cache NewLRUCache(1 MiB).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include evict_reopen.cpp
//     leveldb-1.23/build/libleveldb.a -o evict_reopen && ./evict_reopen
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "util/coding.h"
#include "util/hash.h"
// SetReadOnlyMMapLimit is private; open it up to switch reads to pread.
#define private public
#include "util/env_posix_test_helper.h"
#undef private

using namespace leveldb;

static int reads = 0;
static uint64_t last_off = 0;

class log_file : public RandomAccessFile {
 public:
  explicit log_file(RandomAccessFile* f) : base_(f) {}
  Status Read(uint64_t off, size_t n, Slice* res, char* scratch) const override {
    reads++;
    last_off = off;
    std::printf("    Read(off=%llu, n=%zu)\n", (unsigned long long)off, n);
    return base_->Read(off, n, res, scratch);
  }

 private:
  std::unique_ptr<RandomAccessFile> base_;
};

class log_env : public EnvWrapper {
 public:
  log_env() : EnvWrapper(Env::Default()) {}
  bool show = false;
  int opens = 0;  // .ldb files opened since show was set
  Status NewRandomAccessFile(const std::string& f, RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (show && s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0) {
      opens++;
      std::printf("    NewRandomAccessFile(%s): open #%d\n", f.c_str(), opens);
      *r = new log_file(*r);
    }
    return s;
  }
};

static Cache* cache;

static std::string key(int t, int k) {
  char b[16];
  std::snprintf(b, sizeof(b), "t%02d_k%02d", t, k);
  return b;
}

static void db_get(DB* db, int t, int number) {
  std::string v;
  reads = 0;
  std::printf("  Get(%s), table %d\n", key(t, 5).c_str(), number);
  Status s = db->Get(ReadOptions(), key(t, 5), &v);
  std::printf("    -> %s, %d Read, TotalCharge=%zu\n", s.ToString().c_str(), reads,
              cache->TotalCharge());
}

static void probe(uint64_t id, uint64_t off) {
  char b[16];
  EncodeFixed64(b, id);
  EncodeFixed64(b + 8, off);
  Cache::Handle* h = cache->Lookup(Slice(b, 16));
  std::printf("    Lookup(cache_id=%llu, offset=%llu): %s\n",
              (unsigned long long)id, (unsigned long long)off, h ? "hit" : "miss");
  if (h) cache->Release(h);
}

// Table cache shard of a file number: db/table_cache.cc key, util/cache.cc Shard().
static int shard_of(int number) {
  char b[8];
  EncodeFixed64(b, number);
  return Hash(b, 8, 0) >> 28;
}

int main() {
  EnvPosixTestHelper::SetReadOnlyMMapLimit(0);
  static log_env env;
  Options o;
  o.env = &env;
  o.create_if_missing = true;
  o.compression = kNoCompression;
  o.max_open_files = 74;
  DestroyDB("db", o);
  DB* db;
  DB::Open(o, "db", &db);
  for (int t = 0; t < 40; t++) {
    for (int k = 0; k < 10; k++) db->Put(WriteOptions(), key(t, k), std::string(100, 'v'));
    reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  }
  std::string sst;
  db->GetProperty("leveldb.sstables", &sst);
  std::vector<int> tables;
  for (size_t p = 0; (p = sst.find('[', p)) != std::string::npos; p++) {
    size_t colon = sst.rfind(':', p);
    size_t start = sst.rfind(' ', colon) + 1;
    tables.push_back(std::atoi(sst.c_str() + start));
  }
  delete db;

  // First table cache shard holding 5 tables: T and four tables to evict it.
  std::vector<std::vector<int>> by_shard(16);
  for (size_t t = 0; t < tables.size(); t++) by_shard[shard_of(tables[t])].push_back(t);
  int s = 0;
  while (by_shard[s].size() < 5) s++;
  std::vector<int> group(by_shard[s].begin(), by_shard[s].begin() + 5);
  std::printf("pread, kNoCompression, max_open_files=74, block cache NewLRUCache(%d)\n",
              1 << 20);
  std::printf("%zu tables; table cache shard %d gets", tables.size(), s);
  for (int t : group) std::printf(" %d", tables[t]);
  std::printf("\n");

  // Each Table::Open on this cache takes the next id: id = open number.
  cache = NewLRUCache(1 << 20);
  o.block_cache = cache;
  env.show = true;
  DB::Open(o, "db", &db);
  std::printf("== reopen: %d .ldb opened\n", env.opens);
  std::printf("== read T = table %d, then the four other tables of its shard\n",
              tables[group[0]]);
  db_get(db, group[0], tables[group[0]]);
  uint64_t old_id = env.opens;
  uint64_t t_off = last_off;  // data block: the last Read of the Get
  for (int j = 1; j < 5; j++) db_get(db, group[j], tables[group[j]]);
  probe(old_id, t_off);
  std::printf("== read T again\n");
  db_get(db, group[0], tables[group[0]]);
  uint64_t new_id = env.opens;
  uint64_t next_id = cache->NewId();
  std::printf("  next NewId() = %llu\n", (unsigned long long)next_id);
  probe(old_id, t_off);
  probe(new_id, t_off);
  probe(next_id, t_off);
  delete db;
  delete cache;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -fno-rtti -DNDEBUG -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include evict_reopen.cpp leveldb-1.23/build/libleveldb.a -o evict_reopen
./evict_reopen
# -> pread, kNoCompression, max_open_files=74, block cache NewLRUCache(1048576)
# -> 40 tables; table cache shard 2 gets 13 17 45 59 63
# -> == reopen: 0 .ldb opened
# -> == read T = table 13, then the four other tables of its shard
# ->   Get(t04_k05), table 13
# ->     NewRandomAccessFile(db/000013.ldb): open #1
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=1134
# ->   Get(t06_k05), table 17
# ->     NewRandomAccessFile(db/000017.ldb): open #2
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=2268
# ->   Get(t20_k05), table 45
# ->     NewRandomAccessFile(db/000045.ldb): open #3
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=3402
# ->   Get(t27_k05), table 59
# ->     NewRandomAccessFile(db/000059.ldb): open #4
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=4536
# ->   Get(t29_k05), table 63
# ->     NewRandomAccessFile(db/000063.ldb): open #5
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=5670
# ->     Lookup(cache_id=1, offset=0): hit
# -> == read T again
# ->   Get(t04_k05), table 13
# ->     NewRandomAccessFile(db/000013.ldb): open #6
# ->     Read(off=1180, n=48)
# ->     Read(off=1152, n=28)
# ->     Read(off=0, n=1139)
# ->     -> OK, 3 Read, TotalCharge=6804
# ->   next NewId() = 7
# ->     Lookup(cache_id=1, offset=0): hit
# ->     Lookup(cache_id=6, offset=0): hit
# ->     Lookup(cache_id=7, offset=0): miss
```

</details>

Đọc output:

- **`table cache shard 2 gets 13 17 45 59 63`:** shard 2 có 5 table, giống dòng `shard  2` của mô hình Python ở trên. T là table 13.
- **Mỗi `Get` đầu tiên của một table:** `NewRandomAccessFile` rồi 3 `Read`: footer, index block 23 byte, và data block duy nhất 1134 byte, mỗi block cộng 5 byte trailer. Không có filter nên metaindex không được đọc. Mỗi table chèn một block charge 1134, nên `TotalCharge` tăng 1134 sau mỗi table.
- **`open #k`:** số thứ tự lần mở file `.ldb` từ khi mở lại database. Mỗi lần mở là một `Table::Open`, và mỗi `Table::Open` lấy một id bằng `NewId()`. Vì vậy table mở lần thứ k có `cache_id` = k.
- **`Lookup(cache_id=1, offset=0): hit` sau 5 table:** block của T vẫn nằm trong block cache dưới khoá cũ, dù T đã bị đuổi khỏi table cache. `DeleteEntry` của table cache chỉ xoá `Table` và file ([`db/table_cache.cc` dòng 19-24](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L19-L24)).
- **`== read T again`:** `open #6` cho thấy T đã bị đuổi, và table cache mở lại file. `Read(off=0, n=1139)` cho thấy `Lookup` khoá `(6, 0)` trượt, dù block cùng nội dung vẫn nằm ở khoá `(1, 0)`. `TotalCharge` tăng từ 5670 lên 6804, đúng một bản thứ hai 1134 byte.
- **`next NewId() = 7` và ba `Lookup` cuối:** đã có 6 id được cấp, khớp 6 lần `Table::Open`. Khoá `(1, 0)` và `(6, 0)` cùng trúng, tức hai bản của cùng một block. Khoá `(7, 0)` trượt, là đối chứng.

Theo source, không đo: `BlockReader` luôn dựng khoá từ `cache_id` hiện tại của table ([`table/table.cc` dòng 168-172](https://github.com/google/leveldb/blob/1.23/table/table.cc#L168-L172)), nên không lần đọc nào còn tra khoá `(1, 0)`. Bản cũ chỉ rời block cache khi LRU của shard chứa nó đuổi nó.

> **Table bị đuổi khỏi table cache rồi mở lại thì đọc lại block từ file, dù block cũ vẫn nằm trong block cache.** Block cache khi đó giữ hai bản của cùng một block, tới khi LRU đuổi bản cũ. Ở lab trên, mỗi bản dài 1134 byte.

Các phép tính ở trên:

```bash
python3 -c '
print("file size", 1180 + 48, "index end", 1152 + 28, "data end", 0 + 1139)
print("data block", 1139 - 5, "index block", 28 - 5, "between data and index", 1152 - 1139, "= metaindex 8 + trailer 5:", 8 + 5)
print("data block from entries", (3 + 15 + 100) + 9 * (3 + 9 + 100) + 4 + 4)
print("index block from entry", 3 + 9 + 3 + 4 + 4)
print("TotalCharge", [k * 1134 for k in range(1, 7)])
print("growth on re-read", 6804 - 5670)
print("table cache per shard", (74 - 10 + 15) // 16)
'
# -> file size 1228 index end 1180 data end 1139
# -> data block 1134 index block 23 between data and index 13 = metaindex 8 + trailer 5: 13
# -> data block from entries 1134
# -> index block from entry 23
# -> TotalCharge [1134, 2268, 3402, 4536, 5670, 6804]
# -> growth on re-read 1134
# -> table cache per shard 4
```

Hai dòng đầu dựng lại cỡ file và các vùng: khoảng 13 byte giữa data block và index là metaindex rỗng 8 byte cộng trailer. Hai dòng sau dựng cỡ data block và index block từ định dạng entry. Ba dòng cuối là `TotalCharge` sau mỗi lần chèn, phần tăng khi đọc lại T, và sức chứa mỗi shard của table cache.

### 10.4. Duyệt một table

> **`Table::NewIterator` là iterator hai tầng: một iterator trên index block, và một iterator trên data block mà entry index hiện tại trỏ tới.** Block đọc lỗi không dừng iterator. Nó bị bỏ qua như một block rỗng, và lỗi chỉ hiện ra ở `status()`. Vòng duyệt chỉ kiểm `Valid()` sẽ đi hết table và mất key của block hỏng mà không biết. Compaction cũng duyệt như vậy, nên nó đọc cả các block sau block hỏng rồi mới bỏ file output.

`Table::NewIterator` dựng một `TwoLevelIterator` từ iterator của index block và hàm `Table::BlockReader` ([`table/table.cc` dòng 208-212](https://github.com/google/leveldb/blob/1.23/table/table.cc#L208-L212)). Index block đã nằm trong bộ nhớ từ lúc mở table (mục 10.1). Mỗi khi index iterator chuyển sang entry khác, `BlockReader` lấy data block mà handle của entry đó trỏ tới (mục 10.3), và iterator của block đó thành tầng thứ hai. Các thao tác của `TwoLevelIterator` ([`table/two_level_iterator.cc`](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc)):

- **`Seek(target)`** seek index trước, dựng block iterator cho entry tìm được, seek trong block, rồi bỏ qua block rỗng ([dòng 82-87](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L82-L87)).
- **`InitDataBlock`** giữ nguyên block iterator hiện có nếu handle của entry index trùng handle đang giữ. Khác thì nó gọi `BlockReader` để dựng block iterator mới ([dòng 146-161](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L146-L161)).
- **`SkipEmptyDataBlocksForward`** lặp chừng nào block iterator rỗng hay không `Valid`: chuyển index sang entry kế, dựng block iterator mới và `SeekToFirst` ([dòng 115-126](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L115-L126)). `Next` cũng gọi nó khi đi hết một block.

Quy tắc lỗi gồm ba bước:

1. `BlockReader` đọc block lỗi, ví dụ CRC sai khi bật `verify_checksums`, thì trả một error iterator ([`table/table.cc` dòng 202-204](https://github.com/google/leveldb/blob/1.23/table/table.cc#L202-L204)). Iterator này luôn không `Valid` ([`table/iterator.cc` dòng 43-48](https://github.com/google/leveldb/blob/1.23/table/iterator.cc#L43-L48), [dòng 72-74](https://github.com/google/leveldb/blob/1.23/table/iterator.cc#L72-L74)), nên `SkipEmptyDataBlocksForward` bỏ qua nó như một block rỗng.
2. Khi block iterator bị thay, `SetDataIterator` lưu status của iterator cũ vào `status_`, và `SaveError` chỉ giữ lỗi đầu tiên ([dòng 52-54](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L52-L54), [dòng 141-144](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L141-L144)).
3. `status()` trả lỗi của index iterator, rồi lỗi của block iterator hiện tại, rồi `status_` ([dòng 40-49](https://github.com/google/leveldb/blob/1.23/table/two_level_iterator.cc#L40-L49)).

`DBIter::Next` cũng chỉ xét `Valid()` của iterator bên dưới, không xét `status()` ([`db/db_iter.cc` dòng 141-172](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L141-L172)). Vì vậy block lỗi không dừng việc duyệt database.

Chương trình dưới đây dựng lại database của mục 5.2: 120 key `k0000` tới `k0119`, value 100 byte, không nén, không filter, một table level 0 có 4 data block. Một `EnvWrapper` in mọi `Read` trên file `.ldb` kèm tên vùng, và mọi lần ghi file `.ldb`. Chương trình lật một byte trong data#1 như ca a của mục 5.2, rồi duyệt cả database bằng `DB::NewIterator` với `verify_checksums` tắt và bật. Nó in số key thấy được của từng data block và `status()` cuối. Env mặc định đọc qua mmap, nên block không vào block cache, và mỗi lần dựng block iterator là một `Read`.

<details>
<summary>Code</summary>

```cpp
// Traces every Read on .ldb files and every write on new .ldb files while a
// table is scanned, sought and compacted. Default Env (mmap reads), no
// compression, no filter. Build (plain LevelDB 1.23 in leveldb-1.23/):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -DNDEBUG -fno-rtti -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include table_iter.cpp
//     leveldb-1.23/build/libleveldb.a -o table_iter
// Modes:
//   make <db>              120 keys k0000..k0119, one level-0 table
//   scan <db> <verify>     DB iterator, SeekToFirst then Next to the end
//   seek <db>              one iterator, Seek k0040, k0050, k0080, k0041
//   compact <db> <para>    CompactRange(nullptr, nullptr)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "leveldb/comparator.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "table/block.h"
#include "table/format.h"

using namespace leveldb;

struct region {
  std::string name;
  uint64_t off;
  uint64_t len;  // bytes read for it: block plus 5-byte trailer, or footer
};

struct table_map {
  std::vector<region> regions;
  std::vector<std::string> last_keys;  // user key of each index entry
};

struct chunk {
  uint64_t off;
  uint64_t len;
};

static std::mutex mu;
static std::map<std::string, table_map> maps;               // by file name
static std::map<std::string, std::vector<chunk>> appended;  // by file name
static int reads = 0;

static std::string base_name(const std::string& f) {
  return f.substr(f.rfind('/') + 1);
}

static bool is_table(const std::string& f) {
  return f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0;
}

static Iterator* block_iter(RandomAccessFile* f, const BlockHandle& h,
                            bool verify, Block** out, Status* s) {
  ReadOptions ro;
  ro.verify_checksums = verify;
  BlockContents c;
  *s = ReadBlock(f, ro, h, &c);
  if (!s->ok()) return nullptr;
  *out = new Block(c);
  return (*out)->NewIterator(BytewiseComparator());
}

// Reads footer and index of a table with the untraced Env.
static table_map build_map(Env* env, const std::string& fname) {
  table_map m;
  uint64_t size = 0;
  env->GetFileSize(fname, &size);
  RandomAccessFile* f = nullptr;
  env->NewRandomAccessFile(fname, &f);
  char buf[Footer::kEncodedLength];
  Slice in;
  f->Read(size - Footer::kEncodedLength, Footer::kEncodedLength, &in, buf);
  Footer footer;
  footer.DecodeFrom(&in);
  Block* b = nullptr;
  Status s;
  Iterator* it = block_iter(f, footer.index_handle(), false, &b, &s);
  int i = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next(), i++) {
    BlockHandle h;
    Slice v = it->value();
    h.DecodeFrom(&v);
    m.regions.push_back({"data#" + std::to_string(i), h.offset(), h.size() + 5});
    Slice k = it->key();
    m.last_keys.push_back(std::string(k.data(), k.size() - 8));
  }
  delete it;
  delete b;
  const BlockHandle& mh = footer.metaindex_handle();
  const BlockHandle& ih = footer.index_handle();
  m.regions.push_back({"metaindex", mh.offset(), mh.size() + 5});
  m.regions.push_back({"index", ih.offset(), ih.size() + 5});
  m.regions.push_back({"footer", size - Footer::kEncodedLength,
                       Footer::kEncodedLength});
  delete f;
  return m;
}

static std::string region_of(const std::string& name, uint64_t off) {
  for (const region& r : maps[name].regions) {
    if (off >= r.off && off < r.off + r.len) return r.name;
  }
  return "?";
}

class traced_read : public RandomAccessFile {
 public:
  traced_read(const std::string& name, RandomAccessFile* f)
      : name_(name), f_(f) {}
  ~traced_read() override { delete f_; }
  Status Read(uint64_t off, size_t n, Slice* result,
              char* scratch) const override {
    {
      std::lock_guard<std::mutex> l(mu);
      reads++;
      printf("  read %s %-9s off=%5llu n=%4zu\n", name_.c_str(),
             region_of(name_, off).c_str(), (unsigned long long)off, n);
    }
    return f_->Read(off, n, result, scratch);
  }

 private:
  std::string name_;
  RandomAccessFile* f_;
};

class traced_write : public WritableFile {
 public:
  traced_write(const std::string& name, WritableFile* f) : name_(name), f_(f) {}
  ~traced_write() override {
    printf("  drop %s writer\n", name_.c_str());
    delete f_;
  }
  Status Append(const Slice& d) override {
    std::lock_guard<std::mutex> l(mu);
    std::vector<chunk>& v = appended[name_];
    uint64_t off = 0;
    if (!v.empty()) off = v.back().off + v.back().len;
    v.push_back({off, d.size()});
    printf("  append %s off=%5llu n=%4zu\n", name_.c_str(),
           (unsigned long long)off, d.size());
    return f_->Append(d);
  }
  Status Flush() override {
    printf("  flush %s\n", name_.c_str());
    return f_->Flush();
  }
  Status Sync() override {
    printf("  sync %s\n", name_.c_str());
    return f_->Sync();
  }
  Status Close() override {
    printf("  close %s\n", name_.c_str());
    return f_->Close();
  }

 private:
  std::string name_;
  WritableFile* f_;
};

class trace_env : public EnvWrapper {
 public:
  trace_env() : EnvWrapper(Env::Default()) {}
  Status NewRandomAccessFile(const std::string& f,
                             RandomAccessFile** r) override {
    Status s = target()->NewRandomAccessFile(f, r);
    if (s.ok() && is_table(f)) {
      std::string name = base_name(f);
      {
        std::lock_guard<std::mutex> l(mu);
        maps[name] = build_map(target(), f);
      }
      *r = new traced_read(name, *r);
    }
    return s;
  }
  Status NewWritableFile(const std::string& f, WritableFile** r) override {
    Status s = target()->NewWritableFile(f, r);
    if (s.ok() && is_table(f)) {
      printf("  create %s\n", base_name(f).c_str());
      *r = new traced_write(base_name(f), *r);
    }
    return s;
  }
};

static trace_env env;

static std::string value_of(int i) {
  char head[16];
  snprintf(head, sizeof head, "value-%04d-", i);
  std::string v = head;
  while (v.size() < 100) v += "the quick brown fox ";
  v.resize(100);
  return v;
}

static DB* open_db(const char* path, bool paranoid, bool create) {
  Options opt;
  opt.env = &env;
  opt.create_if_missing = create;
  opt.paranoid_checks = paranoid;
  opt.compression = kNoCompression;
  DB* db = nullptr;
  Status s = DB::Open(opt, path, &db);
  printf("open paranoid_checks=%d: %s\n", int(paranoid), s.ToString().c_str());
  return db;
}

static void print_tables(DB* db) {
  std::string p, level;
  db->GetProperty("leveldb.sstables", &p);
  size_t pos = 0;
  while (pos < p.size()) {
    size_t end = p.find('\n', pos);
    std::string line = p.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("--- level ", 0) == 0) {
      level = line.substr(10, 1);
    } else {
      printf("level %s:%s\n", level.c_str(), line.c_str());
    }
  }
}

static void print_map(const std::string& name) {
  const table_map& m = maps[name];
  for (size_t i = 0; i < m.regions.size(); i++) {
    const region& r = m.regions[i];
    printf("map %s %-9s off=%5llu n=%4llu", name.c_str(), r.name.c_str(),
           (unsigned long long)r.off, (unsigned long long)r.len);
    if (i < m.last_keys.size()) printf(" index key=%s", m.last_keys[i].c_str());
    printf("\n");
  }
}

// index of the data block whose key range holds user key k
static size_t block_of(const std::string& name, const std::string& k) {
  const std::vector<std::string>& last = maps[name].last_keys;
  size_t i = 0;
  while (i + 1 < last.size() && k > last[i]) i++;
  return i;
}

static void do_scan(DB* db, bool verify) {
  ReadOptions ro;
  ro.verify_checksums = verify;
  printf("-- NewIterator verify_checksums=%d\n", int(verify));
  Iterator* it = db->NewIterator(ro);
  const std::string name = maps.begin()->first;
  std::vector<int> count(maps[name].last_keys.size(), 0);
  std::vector<std::string> first(count.size()), last(count.size());
  std::string st = it->status().ToString();
  printf("-- SeekToFirst\n");
  it->SeekToFirst();
  int total = 0;
  while (it->Valid()) {
    std::string k = it->key().ToString();
    size_t b = block_of(name, k);
    if (count[b] == 0) first[b] = k;
    last[b] = k;
    count[b]++;
    total++;
    if (k == "k0042") {
      printf("   key %s value=%.10s\n", k.c_str(), it->value().data());
    }
    it->Next();
    std::string now = it->status().ToString();
    if (now != st) {
      std::string at = "end";
      if (it->Valid()) at = it->key().ToString();
      printf("   Next %s -> %s, status now %s\n", k.c_str(), at.c_str(),
             now.c_str());
      st = now;
    }
  }
  printf("-- end\n");
  for (size_t i = 0; i < count.size(); i++) {
    printf("data#%zu keys=%2d", i, count[i]);
    if (count[i] > 0) printf(" %s..%s", first[i].c_str(), last[i].c_str());
    printf("\n");
  }
  printf("keys=%d reads=%d valid=%d status=%s\n", total, reads,
         int(it->Valid()), it->status().ToString().c_str());
  delete it;
}

static void do_seek(DB* db) {
  printf("-- NewIterator\n");
  Iterator* it = db->NewIterator(ReadOptions());
  printf("reads=%d\n", reads);
  const char* targets[] = {"k0040", "k0050", "k0080", "k0041"};
  for (const char* t : targets) {
    int before = reads;
    printf("-- Seek(%s)\n", t);
    it->Seek(t);
    printf("key=%s reads +%d\n", it->key().ToString().c_str(), reads - before);
  }
  delete it;
}

// Decodes the blocks a writer appended: each block is one Append of the
// contents followed by one 5-byte Append of the trailer.
static void print_written(const std::string& dir, const std::string& name) {
  std::string f = dir + "/" + name;
  uint64_t size = 0;
  env.target()->GetFileSize(f, &size);
  printf("file %s size=%llu\n", name.c_str(), (unsigned long long)size);
  RandomAccessFile* rf = nullptr;
  env.target()->NewRandomAccessFile(f, &rf);
  const std::vector<chunk>& v = appended[name];
  for (size_t i = 0; i + 1 < v.size(); i++) {
    if (v[i + 1].len != 5 || v[i + 1].off + 5 > size) continue;
    BlockHandle h;
    h.set_offset(v[i].off);
    h.set_size(v[i].len);
    Block* b = nullptr;
    Status s;
    Iterator* it = block_iter(rf, h, true, &b, &s);
    printf("  block off=%5llu size=%4llu crc: %s", (unsigned long long)v[i].off,
           (unsigned long long)v[i].len, s.ToString().c_str());
    if (it != nullptr) {
      int n = 0;
      std::string first, last;
      for (it->SeekToFirst(); it->Valid(); it->Next(), n++) {
        Slice k = it->key();
        last.assign(k.data(), k.size() - 8);
        if (n == 0) first = last;
      }
      printf(" entries=%d", n);
      if (n > 0) printf(" %s..%s", first.c_str(), last.c_str());
      delete it;
      delete b;
    }
    printf("\n");
    i++;
  }
  delete rf;
}

static void do_compact(DB* db, const char* dir) {
  printf("-- CompactRange\n");
  db->CompactRange(nullptr, nullptr);
  printf("-- after\n");
  print_tables(db);
  printf("reads=%d\n", reads);
  std::vector<std::string> kids;
  env.target()->GetChildren(dir, &kids);
  std::sort(kids.begin(), kids.end());
  for (const std::string& k : kids) {
    if (!is_table(k)) continue;
    if (appended.count(k) > 0) {
      print_written(dir, k);
    } else {
      uint64_t size = 0;
      env.target()->GetFileSize(std::string(dir) + "/" + k, &size);
      printf("file %s size=%llu\n", k.c_str(), (unsigned long long)size);
    }
  }
}

int main(int argc, char** argv) {
  if (argc >= 3 && strcmp(argv[1], "make") == 0) {
    DB* db = open_db(argv[2], false, true);
    char key[16];
    for (int i = 0; i < 120; i++) {
      snprintf(key, sizeof key, "k%04d", i);
      db->Put(WriteOptions(), key, value_of(i));
    }
    delete db;
    // reopening turns the log into a level-0 table
    db = open_db(argv[2], false, false);
    print_tables(db);
    print_map(maps.begin()->first);
    delete db;
    return 0;
  }
  if (argc >= 4 && strcmp(argv[1], "scan") == 0) {
    DB* db = open_db(argv[2], false, false);
    if (db == nullptr) return 1;
    do_scan(db, atoi(argv[3]) != 0);
    delete db;
    return 0;
  }
  if (argc >= 3 && strcmp(argv[1], "seek") == 0) {
    DB* db = open_db(argv[2], false, false);
    if (db == nullptr) return 1;
    do_seek(db);
    delete db;
    return 0;
  }
  if (argc >= 4 && strcmp(argv[1], "compact") == 0) {
    DB* db = open_db(argv[2], atoi(argv[3]) != 0, false);
    if (db == nullptr) return 1;
    do_compact(db, argv[2]);
    delete db;
    return 0;
  }
  fprintf(stderr, "bad arguments\n");
  return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -DNDEBUG -fno-rtti -I leveldb-1.23 -I leveldb-1.23/include \
  -I leveldb-1.23/build/include table_iter.cpp \
  leveldb-1.23/build/libleveldb.a -o table_iter
./table_iter make base
# -> open paranoid_checks=0: OK
# ->   create 000005.ldb
# ->   append 000005.ldb off=    0 n=4175
# ->   append 000005.ldb off= 4175 n=   5
# ->   flush 000005.ldb
# ->   append 000005.ldb off= 4180 n=4176
# ->   append 000005.ldb off= 8356 n=   5
# ->   flush 000005.ldb
# ->   append 000005.ldb off= 8361 n=4176
# ->   append 000005.ldb off=12537 n=   5
# ->   flush 000005.ldb
# ->   append 000005.ldb off=12542 n=1020
# ->   append 000005.ldb off=13562 n=   5
# ->   flush 000005.ldb
# ->   append 000005.ldb off=13567 n=   8
# ->   append 000005.ldb off=13575 n=   5
# ->   append 000005.ldb off=13580 n=  95
# ->   append 000005.ldb off=13675 n=   5
# ->   append 000005.ldb off=13680 n=  48
# ->   sync 000005.ldb
# ->   close 000005.ldb
# ->   drop 000005.ldb writer
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# -> open paranoid_checks=0: OK
# -> level 0: 5:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> map 000005.ldb data#0    off=    0 n=4180 index key=k0036
# -> map 000005.ldb data#1    off= 4180 n=4181 index key=k0073
# -> map 000005.ldb data#2    off= 8361 n=4181 index key=k0110
# -> map 000005.ldb data#3    off=12542 n=1025 index key=l
# -> map 000005.ldb metaindex off=13567 n=  13
# -> map 000005.ldb index     off=13580 n= 100
# -> map 000005.ldb footer    off=13680 n=  48
cp -r base bad
xxd -g1 -s 4757 -l 16 bad/000005.ldb
# -> 00001295: 76 61 6c 75 65 2d 30 30 34 32 2d 74 68 65 20 71  value-0042-the q
printf '5' | dd of=bad/000005.ldb bs=1 seek=4765 conv=notrunc status=none
xxd -g1 -s 4757 -l 16 bad/000005.ldb
# -> 00001295: 76 61 6c 75 65 2d 30 30 35 32 2d 74 68 65 20 71  value-0052-the q
cp -r bad s0
./table_iter scan s0 0
# -> open paranoid_checks=0: OK
# -> -- NewIterator verify_checksums=0
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# -> -- SeekToFirst
# ->   read 000005.ldb data#0    off=    0 n=4180
# ->   read 000005.ldb data#1    off= 4180 n=4181
# ->    key k0042 value=value-0052
# ->   read 000005.ldb data#2    off= 8361 n=4181
# ->   read 000005.ldb data#3    off=12542 n=1025
# -> -- end
# -> data#0 keys=37 k0000..k0036
# -> data#1 keys=37 k0037..k0073
# -> data#2 keys=37 k0074..k0110
# -> data#3 keys= 9 k0111..k0119
# -> keys=120 reads=6 valid=0 status=OK
cp -r bad s1
./table_iter scan s1 1
# -> open paranoid_checks=0: OK
# -> -- NewIterator verify_checksums=1
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# -> -- SeekToFirst
# ->   read 000005.ldb data#0    off=    0 n=4180
# ->   read 000005.ldb data#1    off= 4180 n=4181
# ->   read 000005.ldb data#2    off= 8361 n=4181
# ->    Next k0036 -> k0074, status now Corruption: block checksum mismatch
# ->   read 000005.ldb data#3    off=12542 n=1025
# -> -- end
# -> data#0 keys=37 k0000..k0036
# -> data#1 keys= 0
# -> data#2 keys=37 k0074..k0110
# -> data#3 keys= 9 k0111..k0119
# -> keys=83 reads=6 valid=0 status=Corruption: block checksum mismatch
```

</details>

Đọc output:

- **`make`:** table `000005.ldb` 13728 byte giống mục 5.2, với 4 data block ở offset 0, 4180, 8361 và 12542. Mỗi data block là hai lần `append`, nội dung rồi trailer, rồi một `flush`. Key index của ba block đầu là key cuối của block: `k0036`, `k0073` và `k0110`.
- **Lật byte 4765:** chữ số `4` của `value-0042` trong data#1 thành `5`.
- **`scan s0 0`:** đủ 120 key, `status=OK`, mỗi data block được đọc đúng một lần. Không kiểm CRC thì `k0042` trả `value-0052` mà không có lỗi nào, như `Get` ở ca a mục 5.2.
- **`scan s1 1`:** data#1 vẫn được đọc, nhưng CRC sai nên `BlockReader` trả error iterator. Trong cùng một lần `Next`, iterator bỏ qua data#1 và đọc luôn data#2. Dòng `Next k0036 -> k0074` cho thấy lần `Next` đó nhảy từ key cuối của block 0 sang key đầu của block 2.
- **`status now Corruption: block checksum mismatch`:** status đổi ngay trong lần `Next` đó, khi `SetDataIterator` lưu lỗi của error iterator. Iterator vẫn `Valid` qua block 2 và block 3.
- **`keys=83 reads=6 valid=0 status=Corruption: ...`:** vòng `for (SeekToFirst(); Valid(); Next())` đi hết table, thấy 83 key, và mất đúng 37 key `k0037` tới `k0073` của data#1. Chương trình chỉ biết có lỗi khi gọi `status()` sau vòng lặp. Số `Read` vẫn là 6, như khi không kiểm CRC.

Khối dưới đây dùng một iterator trên bản sao chưa hỏng của database. Nó `Seek` lần lượt `k0040`, `k0050`, `k0080` và `k0041`, và đếm `Read` của mỗi lần.

<details>
<summary>Output</summary>

```bash
cp -r base sk
./table_iter seek sk
# -> open paranoid_checks=0: OK
# -> -- NewIterator
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# -> reads=2
# -> -- Seek(k0040)
# ->   read 000005.ldb data#1    off= 4180 n=4181
# -> key=k0040 reads +1
# -> -- Seek(k0050)
# -> key=k0050 reads +0
# -> -- Seek(k0080)
# ->   read 000005.ldb data#2    off= 8361 n=4181
# -> key=k0080 reads +1
# -> -- Seek(k0041)
# ->   read 000005.ldb data#1    off= 4180 n=4181
# -> key=k0041 reads +1
```

</details>

Đọc output:

- **`Seek(k0040)`:** index dừng ở entry `k0073`, trỏ tới data#1, nên `BlockReader` đọc data#1: 1 `Read`.
- **`Seek(k0050)`:** index lại dừng ở entry `k0073`. Handle trùng handle đang giữ, nên `InitDataBlock` dùng lại block iterator: 0 `Read`.
- **`Seek(k0080)`:** index dừng ở entry `k0110`, trỏ tới data#2: 1 `Read`.
- **`Seek(k0041)`:** quay lại data#1 thì đọc lại: 1 `Read`. Block đọc qua mmap không vào block cache, nên lần `Seek(k0050)` không đọc là nhờ `InitDataBlock` giữ block iterator, không nhờ cache. Iterator chỉ nhớ một block.

Compaction đọc input bằng iterator, với `verify_checksums = paranoid_checks` và `fill_cache = false` ([`db/version_set.cc` dòng 1220-1223](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1220-L1223)). Vòng lặp chính chỉ kiểm `input->Valid()` ([`db/db_impl.cc` dòng 921](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L921)). `input->status()` chỉ được xét khi đóng file output, và lỗi thì `Abandon` thay cho `Finish` ([dòng 834-841](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L834-L841)). Nó được xét thêm một lần lúc kết thúc ([dòng 1019-1024](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1019-L1024)). Khối dưới đây chạy `CompactRange` trên hai bản sao của database đã lật byte, với `paranoid_checks` tắt rồi bật.

<details>
<summary>Output</summary>

```bash
cp -r bad c0
./table_iter compact c0 0
# -> open paranoid_checks=0: OK
# -> -- CompactRange
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# ->   read 000005.ldb data#0    off=    0 n=4180
# ->   create 000011.ldb
# ->   append 000011.ldb off=    0 n=4175
# ->   append 000011.ldb off= 4175 n=   5
# ->   flush 000011.ldb
# ->   read 000005.ldb data#1    off= 4180 n=4181
# ->   append 000011.ldb off= 4180 n=4176
# ->   append 000011.ldb off= 8356 n=   5
# ->   flush 000011.ldb
# ->   read 000005.ldb data#2    off= 8361 n=4181
# ->   append 000011.ldb off= 8361 n=4176
# ->   append 000011.ldb off=12537 n=   5
# ->   flush 000011.ldb
# ->   read 000005.ldb data#3    off=12542 n=1025
# ->   append 000011.ldb off=12542 n=1020
# ->   append 000011.ldb off=13562 n=   5
# ->   flush 000011.ldb
# ->   append 000011.ldb off=13567 n=   8
# ->   append 000011.ldb off=13575 n=   5
# ->   append 000011.ldb off=13580 n=  95
# ->   append 000011.ldb off=13675 n=   5
# ->   append 000011.ldb off=13680 n=  48
# ->   sync 000011.ldb
# ->   close 000011.ldb
# ->   drop 000011.ldb writer
# ->   read 000011.ldb footer    off=13680 n=  48
# ->   read 000011.ldb index     off=13580 n= 100
# -> -- after
# -> level 1: 11:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> reads=8
# -> file 000011.ldb size=13728
# ->   block off=    0 size=4175 crc: OK entries=37 k0000..k0036
# ->   block off= 4180 size=4176 crc: OK entries=37 k0037..k0073
# ->   block off= 8361 size=4176 crc: OK entries=37 k0074..k0110
# ->   block off=12542 size=1020 crc: OK entries=9 k0111..k0119
# ->   block off=13567 size=   8 crc: OK entries=0
# ->   block off=13580 size=  95 crc: OK entries=4 k0036..l
grep -E 'Compact|Generated|type=2' c0/LOG | cut -d' ' -f3-
# -> Compacting 1@0 + 0@1 files
# -> Generated table #11@0: 120 keys, 13728 bytes
# -> Compacted 1@0 + 0@1 files => 13728 bytes
# -> Delete type=2 #5
cmp -l c0/000011.ldb bad/000005.ldb
# ->  8358 234 376
# ->  8359 321 276
# ->  8360 253 156
# ->  8361 200  24
cp -r bad c1
./table_iter compact c1 1
# -> open paranoid_checks=1: OK
# -> -- CompactRange
# ->   read 000005.ldb footer    off=13680 n=  48
# ->   read 000005.ldb index     off=13580 n= 100
# ->   read 000005.ldb data#0    off=    0 n=4180
# ->   create 000011.ldb
# ->   append 000011.ldb off=    0 n=4175
# ->   append 000011.ldb off= 4175 n=   5
# ->   flush 000011.ldb
# ->   read 000005.ldb data#1    off= 4180 n=4181
# ->   read 000005.ldb data#2    off= 8361 n=4181
# ->   append 000011.ldb off= 4180 n=4176
# ->   append 000011.ldb off= 8356 n=   5
# ->   flush 000011.ldb
# ->   read 000005.ldb data#3    off=12542 n=1025
# ->   drop 000011.ldb writer
# -> -- after
# -> level 0: 5:13728['k0000' @ 1 : 1 .. 'k0119' @ 120 : 1]
# -> reads=6
# -> file 000005.ldb size=13728
# -> file 000011.ldb size=8361
# ->   block off=    0 size=4175 crc: OK entries=37 k0000..k0036
# ->   block off= 4180 size=4176 crc: OK entries=37 k0074..k0110
grep -E 'Compact|Generated|type=2' c1/LOG | cut -d' ' -f3-
# -> Compacting 1@0 + 0@1 files
# -> Compaction error: Corruption: block checksum mismatch
cmp -n 4180 c1/000011.ldb bad/000005.ldb && echo equal
# -> equal
cmp -i 4180:8361 -n 4181 c1/000011.ldb bad/000005.ldb && echo equal
# -> equal
```

</details>

Đọc output:

- **`compact c0 0`:** compaction đọc data#0 tới data#3 không kiểm CRC, rồi ghi `000011.ldb` 13728 byte. Mỗi data block của output được ghi ngay sau khi đọc data block tương ứng của input. `cmp -l` cho thấy output khác input đúng 4 byte, ở offset 8357 tới 8360 đếm từ 0. Đó là CRC của data#1, tính lại trên nội dung đã hỏng, nên chữ số sai được chép nguyên vào table mới với CRC đúng, như ca e mục 5.2.
- **`compact c1 1`:** compaction đọc data#0, data#1 lỗi CRC, rồi data#2 và data#3: nó đọc cả các block sau block hỏng. Data#0 và data#2 được ghi ra `000011.ldb`, mỗi block kèm một `flush`. 9 key của data#3 còn trong block đang dựng khi input hết.
- **Kết thúc `compact c1 1`:** `input->status()` lỗi nên `FinishCompactionOutputFile` gọi `Abandon`. Block cuối, metaindex, index và footer không được ghi, và file không được `sync`. File dở `000011.ldb` dài 8361 byte, gồm data#0 và data#2 của input chép nguyên, như hai lệnh `cmp` cho thấy.
- **Sau `compact c1 1`:** version không đổi, file 5 vẫn ở level 0, và LOG ghi `Compaction error: Corruption: block checksum mismatch`. Lỗi này thành lỗi nền, nên file dở chưa bị xoá. Mục 5.2 đo lần mở sau xoá nó.

Các phép tính ở trên:

```bash
python3 -c '
print("footer off:", 13728 - 48)
print("region n = size + 5:", 4175 + 5, 4176 + 5, 1020 + 5, 8 + 5, 95 + 5)
print("region offsets:", 0 + 4180, 4180 + 4181, 8361 + 4181, 12542 + 1025, 13567 + 13, 13580 + 100)
print("byte 4765 in data#1:", 4180 <= 4765 < 4180 + 4181)
print("keys scan 0:", 37 + 37 + 37 + 9, " scan 1:", 37 + 0 + 37 + 9, " lost:", 120 - 83)
print("reads scan:", 2 + 4, " compact 0:", 2 + 4 + 2, " compact 1:", 2 + 4)
print("compact 1 file size:", 4175 + 5 + 4176 + 5)
print("cmp offsets 1-based -> 0-based:", [o - 1 for o in (8358, 8359, 8360, 8361)], " type byte at", 4180 + 4176)
print("c0 crc bytes:", " ".join("%02x" % int(x, 8) for x in "234 321 253 200".split()))
print("bad crc bytes:", " ".join("%02x" % int(x, 8) for x in "376 276 156 24".split()))
'
# -> footer off: 13680
# -> region n = size + 5: 4180 4181 1025 13 100
# -> region offsets: 4180 8361 12542 13567 13580 13680
# -> byte 4765 in data#1: True
# -> keys scan 0: 120  scan 1: 83  lost: 37
# -> reads scan: 6  compact 0: 8  compact 1: 6
# -> compact 1 file size: 8361
# -> cmp offsets 1-based -> 0-based: [8357, 8358, 8359, 8360]  type byte at 8356
# -> c0 crc bytes: 9c d1 ab 80
# -> bad crc bytes: fe be 6e 14
```

Dòng 1 tới 3 là offset footer, độ dài mỗi vùng bằng cỡ block cộng 5 byte trailer, và offset các vùng. Dòng 4 tới 7 kiểm byte 4765 nằm trong data#1, rồi tính số key của hai lần duyệt, số `Read` và cỡ file dở. Dòng 8 đổi offset của `cmp -l` sang đếm từ 0. Hai dòng cuối đổi 4 byte CRC mà `cmp -l` in ở hệ 8 sang hex: `80abd19c` trong output của `compact c0`, và `146ebefe` trong input.

## 11. Sai lầm thường gặp

- **Nghĩ CRC trong trailer được kiểm ở mỗi lần đọc.** `ReadOptions::verify_checksums` mặc định tắt, và `paranoid_checks` không áp lên data block mà `Get` đọc. Lật một byte của value thì `Get` trả value sai mà không báo lỗi. Compaction với `paranoid_checks` tắt còn chép value sai sang file mới, kèm CRC mới hợp lệ (mục 5.2).
- **Bật `verify_checksums` rồi nghĩ index block cũng được kiểm.** Index block chỉ được đọc một lần lúc mở table, và chỉ được kiểm khi bật `paranoid_checks`. Một byte hỏng trong separator làm `Get` trả `NotFound` cho key có thật, kể cả khi bật `verify_checksums` (mục 5.2 ca b, mục 6).
- **Nghĩ filter block hỏng chỉ làm đọc chậm.** Điều đó chỉ đúng khi table mất hẳn filter. Filter hỏng mà vẫn được dùng thì trả sai. Byte `base_lg` không được kiểm: đổi nó từ 11 thành 12 làm 63 trong 100 key có thật thành `NotFound` khi `paranoid_checks` tắt (mục 7.1). Handle filter hỏng mà vẫn trỏ vào trong file cũng vậy: ở ca f mục 8, 37 key có thật thành `NotFound`.
- **Đổi `Name()` của `FilterPolicy` trên database đang có.** Bên đọc chỉ tìm entry `filter.<Name()>` trong metaindex. Table cũ mất filter mà không báo lỗi: 1000 lần tra key vắng đọc 1000 data block thay vì 11 (mục 8).
- **Dùng comparator bỏ qua một phần key cùng Bloom filter có sẵn.** Filter hash mọi byte của user key. Hai key mà comparator coi là bằng nhau có thể có hash khác nhau, và filter trả "không có" cho key đang có. Header của `NewBloomFilterPolicy` cảnh báo đúng ca này (mục 7.3).
- **Gọi `TableBuilder::Add` với key không tăng dần.** Chỉ bản Debug kiểm, bằng `assert`. Bản Release ghi xong table và `Finish` trả `OK`, nhưng với 120 key giảm dần thì không `Seek` nào ra đúng key (mục 9).
- **Viết comparator có `FindShortestSeparator` trả chuỗi ngoài khoảng `[start, limit)`.** Bên đọc không kiểm separator. Lab ở mục 6 sửa một separator cho nhỏ hơn key cuối của block, và key đó thành `NotFound`.
- **Dùng `FileSize()` làm cỡ file trên đĩa.** `FileSize()` đếm byte đã giao cho `Append`. Trước `Finish` nó chưa tính block đang dựng, filter, metaindex, index và footer. Sau `Finish`, file trên đĩa ở lab mục 9 còn thiếu 314 byte cuối: chúng nằm trong buffer của `PosixWritableFile` tới lần `Flush`, `Sync` hay `Close` kế tiếp.
- **Nghĩ block cache giữ block của mọi table.** Block không nén đọc qua mmap không vào block cache, và Env POSIX mmap mọi table mở ra tới khi dùng hết giới hạn 1000 vùng mmap. Ở mục 10.3, 100 `Get` cho 100 lần đọc block và `TotalCharge` bằng 0. Cỡ `block_cache` không đổi gì cho table như vậy.
- **Nghĩ `fill_cache = false` làm mỗi lần đọc đi xuống file.** Nó chỉ bỏ bước chèn vào cache. Block đã có trong cache vẫn được dùng: `Get(key050, fill_cache=false)` không đọc file lần nào (mục 10.3).
- **Coi `max_open_files` là số table giữ được.** Table cache chỉ có `max_open_files - 10` entry, chia 16 shard có LRU riêng. Với 64 entry, 40 table đọc vòng tròn vẫn phải mở lại 26 table ở lượt hai (mục 10.3).
- **Đặt table cache nhỏ cạnh block cache lớn.** Table bị đuổi rồi mở lại nhận `cache_id` mới, nên block cũ của nó trong block cache không còn ai tra tới. Ở mục 10.3, đọc lại table đã bị đuổi phải đọc data block từ file, và `TotalCharge` tăng từ 5670 lên 6804: block cache giữ hai bản 1134 byte của cùng một block. Bản cũ chỉ rời cache khi LRU đuổi nó.
- **Duyệt bằng iterator mà chỉ kiểm `Valid()`.** Block đọc lỗi bị bỏ qua như một block rỗng, và iterator đi tiếp sang block sau. Ở mục 10.4, duyệt database có một data block hỏng với `verify_checksums` bật thấy 83 trong 120 key, và `Valid()` không báo gì. Chỉ `status()` gọi sau vòng lặp trả `Corruption`.
- **Gọi `Table` trực tiếp và nghĩ key lớn hơn key cuối không tốn lần đọc.** `Table` chỉ biết separator: `key100` tới `key199` làm `InternalGet` đọc block cuối 100 lần. `DB::Get` không gặp ca này vì version lọc theo key lớn nhất của file (mục 10.2).

## 12. Tóm tắt nhanh (cheat sheet)

- **Bố cục**: data block, filter block khi có `filter_policy`, metaindex, index, rồi footer 48 byte. Mỗi block có trailer 5 byte. Đầu file không có header: bên đọc đi từ footer lên, nên phải biết cỡ file.
- **Handle và footer**: handle là hai varint64, offset và size không gồm trailer, tối đa 20 byte. Footer gồm handle của metaindex, handle của index, byte 0 đệm tới 40 byte, rồi magic `0xdb4775248b80fb57` little-endian. Bên đọc kiểm cỡ file, rồi magic, rồi giải handle.
- **Trailer**: byte type (`0x0` không nén, `0x1` Snappy) và `Mask(crc32c(nội dung ‖ type))`. Bản nén chỉ được giữ khi tiết kiệm hơn 12.5% so với bản gốc. Filter block không bao giờ được nén.
- **Kiểm CRC**: data block khi lần đọc bật `verify_checksums`. Index, metaindex và filter khi bật `paranoid_checks`, lúc mở table. Data block trong compaction khi bật `paranoid_checks`. Mặc định không kiểm gì.
- **Data block**: entry gồm `shared`, `non_shared`, `value_length` (ba varint32), phần key khác key trước, rồi value. Phần chung tính trên cả internal key, kể cả tag. Mỗi 16 entry có một restart point. Mảng restart fixed32 và `num_restarts` nằm ở cuối block. `Seek` tìm nhị phân trên restart point rồi quét tuyến tính.
- **Cỡ block**: block bị cắt ngay sau entry làm ước lượng đạt `block_size`, mặc định 4096 byte chưa nén. Entry không bị chia qua hai block.
- **Index block**: mỗi data block một entry, key là separator, value là handle, restart interval 1. Separator lớn hơn hay bằng key cuối của block, nhỏ hơn key đầu của block sau, và được rút ngắn khi có thể. Block cuối dùng `FindShortSuccessor`. Separator rút gọn trên internal key mang tag lớn nhất.
- **Filter block**: các filter, rồi mảng offset fixed32, offset của mảng, byte `base_lg = 11`. Filter thứ `i` phủ data block có offset trong `[i × 2048, (i + 1) × 2048)`. Database dựng filter trên user key. Byte `base_lg` không được kiểm, và filter hỏng mà vẫn được dùng có thể trả "không có" cho key có thật (mục 7.1, mục 8).
- **Bloom**: $k$ là `bits_per_key * 0.69` bỏ phần lẻ, kẹp trong 1 tới 30. Mảng bit ít nhất 64 bit, byte cuối lưu $k$. Hash 32 bit với seed `0xbc9f1d34`, các vị trí sinh bằng double hashing với `delta = (h >> 17) | (h << 15)`. 10 bit mỗi key cho $k = 6$ và 0.88% dương tính giả đo được, bằng 1.048 lần công thức. Phần chênh đi theo vòng double hashing.
- **Metaindex**: block thường, entry `filter.<Name()>` trỏ tới filter block. Tên khác làm table mất filter mà không báo lỗi. Khi bật `paranoid_checks`, metaindex hỏng cũng làm table mất filter. Khi tắt, handle hỏng mà vẫn trỏ vào trong file có thể cho filter dựng trên byte khác, và `Get` trả `NotFound` cho key có thật (ca f, mục 8).
- **Ghi**: `Add` đòi key tăng hẳn, chỉ kiểm bằng `assert`. Block đầy thì `Flush` ghi block và trailer. `Finish` ghi block cuối, filter, metaindex, index và footer. `FileSize()` là số byte đã `Append`. Builder không `Sync` và không đóng file.
- **Mở**: footer, index, rồi metaindex và filter khi có `filter_policy`, không data block nào. Database mở table lười qua table cache, với cỡ file mà version ghi, còn flush mở ngay table mới để kiểm. Lỗi mở không được cache.
- **Tra**: `Seek` trên index, hỏi filter, đọc một data block, `Seek` trong block. `InternalGet` không so key, `SaveValue` của `Version::Get` so user key.
- **Table cache**: khoá là số file 8 byte, charge 1, `max_open_files - 10` entry, mặc định 990. 16 shard, mỗi shard một LRU riêng.
- **Block cache**: khoá là `cache_id` và offset, 16 byte. Charge là cỡ nội dung sau giải nén, sức chứa mặc định 8 MiB, 16 shard. Block không nén đọc qua mmap không vào cache. `fill_cache = false` vẫn tra cache. Block đang bị iterator giữ không bị đuổi. Table mở lại sau khi bị đuổi khỏi table cache nhận `cache_id` mới, nên đọc lại block từ file, còn bản cũ nằm trong block cache tới khi LRU đuổi nó.
- **Duyệt**: `Table::NewIterator` là iterator hai tầng, trên index block rồi trên data block. Block đọc lỗi bị bỏ qua như block rỗng, và lỗi chỉ hiện ở `status()`. Compaction đọc hết input như vậy, rồi bỏ file output khi `status()` lỗi.

## 13. Nguồn tham khảo

- F. Chang, J. Dean, S. Ghemawat và cộng sự, *Bigtable: A Distributed Storage System for Structured Data*, OSDI 2006, mục 4 (trang 207-208) về SSTable, block index và một lần seek, mục 6 (trang 211) về nén từng block, Block Cache và Bloom filter. [usenix.org](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data)
- B. H. Bloom, *Space/Time Trade-offs in Hash Coding with Allowable Errors*, Communications of the ACM 13(7), 1970, trang 422-426, "method 2" ở trang 423 và phân tích tỉ lệ lỗi ở trang 425. [doi.org](https://doi.org/10.1145/362686.362692)
- A. Kirsch, M. Mitzenmacher, *Less Hashing, Same Performance: Building a Better Bloom Filter*, ESA 2006, LNCS 4168, trang 456-467, ý chính ở trang 456 và định lý cho double hashing ở trang 463-464. [doi.org](https://doi.org/10.1007/11841036_42)
- A. Kirsch, M. Mitzenmacher, *Less Hashing, Same Performance: Building a Better Bloom Filter*, Random Structures & Algorithms tập 33, 2008, trang 187-218, mục 2 (trang 189) về công thức tỉ lệ dương tính giả. [doi.org](https://doi.org/10.1002/rsa.20208)
- Google, *LevelDB*, mã nguồn tag `1.23` (commit `99b3c03b`), 2021. Dùng nhiều nhất: `table/` (`table_builder.cc`, `table.cc`, `block_builder.cc`, `block.cc`, `format.cc`, `filter_block.cc`), `util/` (`bloom.cc`, `cache.cc`, `env_posix.cc`), `db/` (`table_cache.cc`, `builder.cc`, `dbformat.cc`, `version_set.cc`, `db_impl.cc`) và `include/leveldb/` (`options.h`, `table.h`, `table_builder.h`, `filter_policy.h`). [github.com](https://github.com/google/leveldb/tree/1.23)
- Google, *leveldb File format* (`doc/table_format.md`), bản ở tag `1.23`, 2021, toàn bộ: bố cục file, meta block cho filter, metaindex, index và footer. [table_format.md](https://github.com/google/leveldb/blob/1.23/doc/table_format.md)
- Google, *LevelDB*, commit `1d6e8d64` "Add support for Zstd-based compression in LevelDB.", 2023, `include/leveldb/options.h` về type `0x2`. [github.com](https://github.com/google/leveldb/commit/1d6e8d64ee8489a85ce939b819d106d2b54abb15)
- Google, *Snappy*, `format_description.txt` ở tag `1.1.10`, 2023, đoạn mở đầu, mục 1 "Preamble" và mục 2 "The compressed stream itself". [format_description.txt](https://github.com/google/snappy/blob/1.1.10/format_description.txt)
